#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "raylib.h"
#include "k08midi.h"
#include "state.h"
#include "interface.h"

static bool synth_ready = false;
static double last_song_time = 0.0;
static int ui_midi_map[12];
static int ui_map_channel = -1;
static bool ui_map_ready = false;

// Tιμές που επηρεάζουν μόνο εμφάνιση/feedback.
// Κρατάμε μεγαλύτερο lookahead για να μένει πιο σταθερό το mapping μέσα στο ίδιο phrase.
#define UI_MAP_LOOKAHEAD_SEC 2.0
#define NOTE_DISPLAY_WINDOW_SEC 4.0
#define HIT_ZONE_DISTANCE_PX 26.0f
#define FEEDBACK_ZONE_DISTANCE_PX 10.0f

static const int PC_KEYS[12] = {
    KEY_A, KEY_W, KEY_S, KEY_E, KEY_D, KEY_F,
    KEY_T, KEY_G, KEY_Y, KEY_H, KEY_U, KEY_J
};

static const char* PC_LABELS[12] = {
    "A", "W", "S", "E", "D", "F",
    "T", "G", "Y", "H", "U", "J"
};

static const char* PC_NOTE_NAMES[12] = {
    "C4", "C#4", "D4", "D#4", "E4", "F4",
    "F#4", "G4", "G#4", "A4", "A#4", "B4"
};

static float keyboard_top_y(int screen_h) {
    return (float)screen_h - 180.0f;
}

static void fill_default_midi_map_for_channel(int channel, int midi_map[12]) {
    // Ξεκινάμε πάντα από fallback map ώστε το παιχνίδι να έχει playable input
    // ακόμα κι όταν το ορατό μέρος του τραγουδιού δεν δίνει αρκετές νότες
    if (channel == 9) {
        const int drum_map[12] = {
            36, 38, 40, 41, 42, 43,
            45, 46, 47, 49, 51, 57
        };
        for (int i = 0; i < 12; i++)
            midi_map[i] = drum_map[i];
    } else {
        for (int i = 0; i < 12; i++)
            midi_map[i] = 60 + i;
    }
}

static void build_live_midi_map(State state, int midi_map[12]) {
    int channel = state_playing_channel(state);
    fill_default_midi_map_for_channel(channel, midi_map);

    // Mικρό lookahead για responsive mapping σε νότες που έρχονται άμεσα
    List shown = state_displayed_notes(state, UI_MAP_LOOKAHEAD_SEC);
    int used = 0;

    for (ListNode node = list_first(shown); node != LIST_EOF && used < 12; node = list_next(shown, node)) {
        MidiEvent event = list_node_value(shown, node);

        if (event->type != MIDI_NOTE || event->velocity == 0)
            continue;
        if (event->channel != channel)
            continue;

        bool already_in_map = false;
        for (int i = 0; i < used; i++) {
            if (midi_map[i] == event->key) {
                already_in_map = true;
                break;
            }
        }

        if (!already_in_map) {
            midi_map[used] = event->key;
            used++;
        }
    }

    list_destroy(shown);
}

static void update_ui_cached_map(State state) {
    int channel = state_playing_channel(state);

    // Αλλάζουμε το UI map μόνο όταν αλλάζει το channel για να μη μετακινούνται
    // οι lane-to-key αντιστοιχίες όσο ο παίκτης παίζει το ίδιο section
    if (!ui_map_ready || channel != ui_map_channel) {
        build_live_midi_map(state, ui_midi_map);
        ui_map_channel = channel;
        ui_map_ready = true;
    }
}

static int nearest_mapped_key(int key, int midi_map[12]) {
	// Κάνουμε snap στο κοντινότερο mapped key για πιο forgiving οπτικό feedback
    int best_key = midi_map[0];
    int best_diff = abs(key - best_key);

    for (int i = 1; i < 12; i++) {
        int diff = abs(key - midi_map[i]);
        if (diff < best_diff) {
            best_diff = diff;
            best_key = midi_map[i];
        }
    }

    return best_key;
}

static bool midi_is_black_key(int key) {
    int pitch_class = key % 12;
    return pitch_class == 1 || pitch_class == 3 || pitch_class == 6 || pitch_class == 8 || pitch_class == 10;
}

static int white_keys_before(int key) {
    int count = 0;

    for (int current = 21; current < key; current++) {
        if (!midi_is_black_key(current))
            count++;
    }

    return count;
}

static int total_white_keys(void) {
    int count = 0;

    for (int key = 21; key <= 108; key++) {
        if (!midi_is_black_key(key))
            count++;
    }

    return count;
}

static float piano_left_margin(void) {
    return 6.0f;
}

static float piano_right_margin(void) {
    return 6.0f;
}

static float white_key_width(int screen_w) {
    int white_count = total_white_keys();
    float usable = (float)screen_w - piano_left_margin() - piano_right_margin();

    if (usable < 100.0f)
        usable = 100.0f;

    return usable / (float)white_count;
}

static float note_key_to_x(int key, int screen_w) {
    int first_key = 21;
    int last_key = 108;

    if (key < first_key) key = first_key;
    if (key > last_key) key = last_key;

    float left = piano_left_margin();
    float w = white_key_width(screen_w);

    if (midi_is_black_key(key)) {
        int white_before = white_keys_before(key);
        return left + ((float)white_before + 1.0f) * w;
    }

    int white_before = white_keys_before(key);
    return left + ((float)white_before * w) + (w / 2.0f);
}


static float note_time_to_y(double event_time, double now, double window, float hit_y) {
    double dt = event_time - now;
    if (dt < 0) dt = 0;
    if (dt > window) dt = window;

    float top_y = 80.0f;
    float t = (float)(dt / window);

    return hit_y - t * (hit_y - top_y);
}

static void dispatch_event(MidiEvent event) {
    if (!synth_ready)
        return;

    switch (event->type) {
        case MIDI_NOTE:
            k08midi_synth_note(event->channel, event->key, event->velocity);
            break;
        case MIDI_CONTROL_CHANGE:
            k08midi_synth_set_control(event->channel, event->control, event->control_value);
            break;
        case MIDI_PROGRAM_CHANGE:
            k08midi_synth_set_program(event->channel, event->program, event->channel == 9);
            break;
        default:
            break;
    }
}

void interface_init(void) {
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(SCREEN_WIDTH, SCREEN_HEIGHT, "music game");
    SetTargetFPS(60);
    InitAudioDevice();

    last_song_time = 0.0;

    synth_ready = k08midi_synth_init("../midi/assets/GeneralUserGS.sf3");
    if (!synth_ready) {
        fprintf(stderr, "WARNING: MIDI synth init failed, running without audio.\n");
    }
}

void interface_close(void) {
    if (synth_ready) {
        k08midi_synth_note_off_all();
        k08midi_synth_close();
    }
    CloseAudioDevice();
    CloseWindow();
}

static bool pc_key_is_down(int key) {
    return IsKeyDown(key);
}

static bool note_is_mapped_to_pc(int midi_key, int midi_map[12], int* mapped_index_out) {
    for (int i = 0; i < 12; i++) {
        if (midi_map[i] == midi_key) {
            if (mapped_index_out != NULL)
                *mapped_index_out = i;
            return true;
        }
    }

    return false;
}

static void draw_full_keyboard(int screen_w, int screen_h, int midi_map[12]) {
    float left = piano_left_margin();
    float key_w = white_key_width(screen_w);
    float white_h = 180.0f;
    float black_h = 120.0f;
    float keyboard_top = keyboard_top_y(screen_h);
    float black_w = key_w * 0.68f;

    DrawRectangle(0, (int)keyboard_top - 8, screen_w, (int)white_h + 8, Fade(LIGHTGRAY, 0.25f));

    // Το background δίνει ξεκάθαρο οπτικό διαχωρισμό ανάμεσα στα white και black keys
    for (int key = 21; key <= 108; key++) {
        if (midi_is_black_key(key))
            continue;

        float x = note_key_to_x(key, screen_w) - key_w / 2.0f;
        bool down = false;
        int mapped_index = -1;

        if (note_is_mapped_to_pc(key, midi_map, &mapped_index))
            down = pc_key_is_down(PC_KEYS[mapped_index]);

        Color fill = down ? SKYBLUE : RAYWHITE;
        DrawRectangle((int)(x - 1.0f), (int)keyboard_top, (int)key_w + 3, (int)white_h, fill);
        DrawRectangleLines((int)(x - 1.0f), (int)keyboard_top, (int)key_w + 3, (int)white_h, BLACK);

        if (mapped_index >= 0) {
            int label_size = (key_w > 20.0f) ? 30 : 22;
            int name_size = 18;
            int label_w = MeasureText(PC_LABELS[mapped_index], label_size);
            int name_w = MeasureText(PC_NOTE_NAMES[mapped_index], name_size);
            int center_x = (int)(x + key_w / 2.0f);
            int label_x = center_x - label_w / 2;
            int name_x = center_x - name_w / 2;
            int label_y = (int)(keyboard_top + white_h - 62);
            int name_y = (int)(keyboard_top + white_h - 30);

            DrawRectangle((int)x, (int)(keyboard_top + white_h - 72), (int)key_w + 1, 68, Fade(SKYBLUE, down ? 0.45f : 0.18f));
            DrawText(PC_LABELS[mapped_index], label_x, label_y, label_size, down ? DARKBLUE : BLACK);
            DrawText(PC_NOTE_NAMES[mapped_index], name_x, name_y, name_size, down ? DARKBLUE : DARKGRAY);
        }
    }

    for (int key = 21; key <= 108; key++) {
        if (!midi_is_black_key(key))
            continue;

        int white_before = white_keys_before(key);
        float x = left + ((float)white_before + 1.0f) * key_w - black_w / 2.0f;
        bool down = false;
        int mapped_index = -1;

        if (note_is_mapped_to_pc(key, midi_map, &mapped_index))
            down = pc_key_is_down(PC_KEYS[mapped_index]);

        Color fill = down ? ORANGE : BLACK;
        DrawRectangle((int)(x - 1.0f), (int)keyboard_top, (int)black_w + 2, (int)black_h, fill);
        DrawRectangleLines((int)(x - 1.0f), (int)keyboard_top, (int)black_w + 2, (int)black_h, BLACK);

        if (mapped_index >= 0) {
            // Τα black key labels είναι μικρότερα γιατί το διαθέσιμο ύψος είναι στενότερο
            int label_size = 18;
            int name_size = 13;
            int label_w = MeasureText(PC_LABELS[mapped_index], label_size);
            int name_w = MeasureText(PC_NOTE_NAMES[mapped_index], name_size);
            int center_x = (int)(x + black_w / 2.0f);
            int label_x = center_x - label_w / 2;
            int name_x = center_x - name_w / 2;
            int label_y = (int)(keyboard_top + black_h - 36);
            int name_y = (int)(keyboard_top + black_h - 18);

            DrawText(PC_LABELS[mapped_index], label_x, label_y, label_size, RAYWHITE);
            DrawText(PC_NOTE_NAMES[mapped_index], name_x, name_y, name_size, RAYWHITE);
        }
    }

    DrawRectangleLines(0, (int)keyboard_top, screen_w, (int)white_h, DARKGRAY);
}

static void draw_status_panel(StateInfo info, State state, int screen_w) {
    int panel_x = 18;
    int panel_y = 18;
    int panel_w = 320;
    int panel_h = 168;

    DrawRectangle(panel_x, panel_y, panel_w, panel_h, Fade(RAYWHITE, 0.92f));
    DrawRectangleLines(panel_x, panel_y, panel_w, panel_h, Fade(DARKGRAY, 0.8f));

    DrawText("Music Game", panel_x + 14, panel_y + 10, 26, DARKBLUE);
    DrawText(TextFormat("Level: %d", info->level), panel_x + 14, panel_y + 44, 22, DARKGRAY);
    DrawText(TextFormat("Time: %.2f / %.2f", info->time, state_total_duration(state)), panel_x + 14, panel_y + 70, 20, DARKGRAY);
    DrawText(TextFormat("Score: %.2f", info->score), panel_x + 14, panel_y + 96, 20, MAROON);
    DrawText(TextFormat("Accuracy: %.1f%%", info->accuracy * 100.0), panel_x + 14, panel_y + 122, 20, DARKGREEN);

    const char* mode = "Running";
    Color mode_color = GREEN;

    if (info->game_over) {
        mode = "Game Over";
        mode_color = RED;
    } else if (info->paused) {
        mode = (info->time == 0.0) ? "Ready" : "Paused";
        mode_color = ORANGE;
    }

    DrawText(mode, panel_x + 14, panel_y + 146, 18, mode_color);

    int progress_x = panel_x + panel_w + 16;
    int progress_w = screen_w - progress_x - 20;
    if (progress_w > 120) {
        DrawRectangle(progress_x, panel_y + 26, progress_w, 20, Fade(LIGHTGRAY, 0.9f));

        double total = state_total_duration(state);
        float progress = 0.0f;
        if (total > 0.0) {
            progress = (float)(info->time / total);
            if (progress < 0.0f) progress = 0.0f;
            if (progress > 1.0f) progress = 1.0f;
        }

        DrawRectangle(progress_x, panel_y + 26, (int)(progress_w * progress), 20, SKYBLUE);
        DrawRectangleLines(progress_x, panel_y + 26, progress_w, 20, DARKGRAY);
        DrawText("Song progress", progress_x, panel_y + 52, 18, DARKGRAY);

        int channel = state_playing_channel(state);
        if (channel == 9) {
            DrawText("Current input: drums", progress_x, panel_y + 80, 19, BROWN);
        } else {
            DrawText(TextFormat("Current input: channel %d", channel), progress_x, panel_y + 80, 19, BROWN);
        }

        DrawText("Pause to see detailed controls.", progress_x, panel_y + 110, 18, DARKGRAY);
        DrawText("Play when the notes reach the piano tiles.", progress_x, panel_y + 134, 18, DARKGRAY);
    }
}

static void draw_pause_help(int box_x, int box_y) {
    DrawText("Controls", box_x + 26, box_y + 168, 22, DARKBLUE);
    DrawText("A W S E D F T G Y H U J : play notes", box_x + 26, box_y + 196, 20, DARKGRAY);
    DrawText("SPACE: pause/resume", box_x + 26, box_y + 220, 20, DARKGRAY);
    DrawText("N: one frame step (while paused)", box_x + 26, box_y + 244, 20, DARKGRAY);
}

static void draw_center_message(StateInfo info, int screen_w, int screen_h) {
    if (!info->paused && !info->game_over)
        return;

    DrawRectangle(0, 0, screen_w, screen_h, Fade(BLACK, 0.38f));

    int box_w = 700;
    int box_h = 300;
    int box_x = (screen_w - box_w) / 2;
    int box_y = (screen_h - box_h) / 2;

    DrawRectangle(box_x, box_y, box_w, box_h, Fade(RAYWHITE, 0.96f));
    DrawRectangleLines(box_x, box_y, box_w, box_h, DARKGRAY);

    const char* title = "PAUSED";
    const char* subtitle = "Press SPACE to continue";
    const char* extra = "N steps one frame while paused";

    if (info->game_over) {
        title = "GAME OVER";
        subtitle = "Press SPACE to restart";
        extra = "Restarting goes back to the beginning of the song";
    } else if (info->time == 0.0) {
        title = "READY";
        subtitle = "Press SPACE to start";
        extra = "";
    }

    int title_size = 48;
    int subtitle_size = 26;
    int extra_size = 20;

    DrawText(title, box_x + (box_w - MeasureText(title, title_size)) / 2, box_y + 28, title_size, info->game_over ? RED : DARKBLUE);
    DrawText(subtitle, box_x + (box_w - MeasureText(subtitle, subtitle_size)) / 2, box_y + 96, subtitle_size, DARKGRAY);
    DrawText(extra, box_x + (box_w - MeasureText(extra, extra_size)) / 2, box_y + 140, extra_size, GRAY);
    draw_pause_help(box_x, box_y);
}

void interface_draw_frame(State state) {
    assert(state != NULL);

    StateInfo info = state_info(state);
    double now = info->time;
    bool time_restarted = now < last_song_time;
    if (time_restarted) {
        last_song_time = now;
        ui_map_ready = false;
    }

    double since = now - last_song_time;
    // Υπολογίζουμε delta song-time ώστε να μη χαθούν playback events όταν αλλάζει το frame rate
    if (since < 0)
        since = 0;
    last_song_time = now;

    int screen_w = GetScreenWidth();
    int screen_h = GetScreenHeight();

    update_ui_cached_map(state);

    List events = state_playback_events(state, since);
    for (ListNode node = list_first(events); node != LIST_EOF; node = list_next(events, node)) {
            MidiEvent ev = list_node_value(events, node);
            dispatch_event(ev);
         }
         list_destroy(events);

         double display_window = NOTE_DISPLAY_WINDOW_SEC; // sec μπροστα απτο now
         List notes = state_displayed_notes(state, display_window);

         BeginDrawing();
         ClearBackground(RAYWHITE);

        float hit_y = keyboard_top_y(screen_h) + 2.0f;

        // Lane guides για να φαίνεται καθαρά πού κατεβαίνει κάθε mapped πλήκτρο.
        float lane_key_w = white_key_width(screen_w);
        for (int i = 0; i < 12; i++) {
            int lane_key = ui_midi_map[i];
            float lane_x = note_key_to_x(lane_key, screen_w);
            float lane_w = midi_is_black_key(lane_key) ? lane_key_w * 0.56f : lane_key_w * 0.84f;
            Color lane_color = (i % 2 == 0) ? Fade(LIGHTGRAY, 0.18f) : Fade(LIGHTGRAY, 0.10f);
            DrawRectangle((int)(lane_x - lane_w / 2.0f), 80, (int)lane_w, (int)(hit_y - 80.0f), lane_color);
        }

        // Ευδιάκριτη «ζώνη χτυπήματος» πάνω από τα tiles.
        DrawRectangle(0, (int)hit_y - 8, screen_w, 16, Fade(GOLD, 0.12f));
        DrawLine(0, (int)hit_y, screen_w, (int)hit_y, BLACK);
        DrawLine(0, (int)hit_y + 1, screen_w, (int)hit_y + 1, Fade(RAYWHITE, 0.8f));

        for (ListNode node = list_first(notes); node != LIST_EOF; node = list_next(notes, node)) {
            MidiEvent note = list_node_value(notes, node);

            // Επειδή θέλουμε μόνο NOTE events
            if (note->type != MIDI_NOTE || note->velocity == 0) {
                continue;
            }

            int draw_key = nearest_mapped_key((int)note->key, ui_midi_map);
            int mapped_index = -1;
            note_is_mapped_to_pc(draw_key, ui_midi_map, &mapped_index);
            bool correct_key_down = (mapped_index >= 0) ? pc_key_is_down(PC_KEYS[mapped_index]) : false;
            float x = note_key_to_x(draw_key, screen_w);
            float y = note_time_to_y(note->time, info->time, display_window, hit_y);

            float key_w = white_key_width(screen_w);
            float note_w = midi_is_black_key(draw_key) ? key_w * 0.56f : key_w * 0.84f;
            float note_h = 28.0f;
            float distance = y - hit_y;
            if (distance < 0)
                distance = -distance;

            bool in_hit_zone = distance < HIT_ZONE_DISTANCE_PX;
            if (in_hit_zone) {
                note_w += 2.0f;
                note_h += 4.0f;
            }

            // Διαφορετικό χρώμα ανά target για πιο άμεση αναγνωσιμότητα
            Color c = midi_is_black_key(draw_key) ? ORANGE : BLUE;
            if (in_hit_zone)
                c = GOLD;

            int draw_x = (int)(x - note_w / 2.0f);
            int draw_y = (int)(y - note_h / 2.0f);

            DrawRectangle(draw_x, draw_y, (int)note_w, (int)note_h, c);
            DrawRectangleLines(draw_x, draw_y, (int)note_w, (int)note_h, BLACK);

            if (in_hit_zone && distance <= FEEDBACK_ZONE_DISTANCE_PX) {
                // Δείχνουμε feedback μόνο μέσα στο hit zone ώστε να μην εμφανίζεται
                // μήνυμα πολύ νωρίς πριν η νότα φτάσει στο σημείο χτυπήματος
                const char* feedback = correct_key_down ? "GOOD" : "MISS";
                int feedback_size = 18;
                int feedback_w = MeasureText(feedback, feedback_size);
                int feedback_x = (int)(x - feedback_w / 2.0f);
                int feedback_y = (int)hit_y - 26;

                DrawText(feedback, feedback_x, feedback_y, feedback_size, correct_key_down ? DARKGREEN : RED);
            }
    }

    list_destroy(notes);

    draw_status_panel(info, state, screen_w);
    draw_full_keyboard(screen_w, screen_h, ui_midi_map);
    draw_center_message(info, screen_w, screen_h);

    DrawFPS(screen_w - 90, 10);
    EndDrawing();
}