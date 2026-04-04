#include <string.h>
#include "raylib.h"
#include "interface.h"

#define LIVE_MAP_LOOKAHEAD_SEC 120.0
#define DEFAULT_KEY_VELOCITY 100

static State g_state = NULL;
static struct key_state g_keys;
static char g_prev_active[128];
static int g_midi_map[12];
static int g_map_channel = -1;
static bool g_map_ready = false;

static const int PC_KEYS[12] = {
    KEY_A, KEY_W, KEY_S, KEY_E, KEY_D, KEY_F,
    KEY_T, KEY_G, KEY_Y, KEY_H, KEY_U, KEY_J 
};

// Κρατάμε fallback map ανά channel ώστε να δουλεύει το input
// ακόμη και πριν εμφανιστούν αρκετές νότες στο viewport
static void fill_default_midi_map_for_channel(int channel, int midi_map[12]) {
    if (channel == 9) {
        // Drums (General MIDI, συχνά χρήσιμα pads)
        const int drum_map[12] = {
            36, 38, 40, 41, 42, 43,
            45, 46, 47, 49, 51, 57
        };
        for (int i = 0; i < 12; i++)
            midi_map[i] = drum_map[i];
    } else {
        // C4..B4 (60..71)
        for (int i = 0; i < 12; i++)
            midi_map[i] = 60 + i;
    }
}

static void build_live_midi_map(int channel, int midi_map[12]) {
    fill_default_midi_map_for_channel(channel, midi_map);

    // Mεγάλο lookahead ώστε το mapping να είναι σταθερό σε ολόκληρο phrase
    List shown = state_displayed_notes(g_state, LIVE_MAP_LOOKAHEAD_SEC);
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

static void update_cached_midi_map(void) {
	// Ανανεώνουμε map μόνο όταν αλλάζει channel για σταθερό input και λιγότερο κόστος ανά frame
    int channel = state_playing_channel(g_state);

    if (!g_map_ready || channel != g_map_channel) {
        build_live_midi_map(channel, g_midi_map);
        g_map_channel = channel;
        g_map_ready = true;
    }
}

static void reset_key_state_frame(struct key_state* ks) {
    ks->space = IsKeyDown(KEY_SPACE);
    ks->n = IsKeyDown(KEY_N);

    for (int k = 0; k < 128; k++) {
        ks->active_keys[k] = 0; 
        ks->changed_keys[k] = -1;
    }

    char vel = DEFAULT_KEY_VELOCITY;

    update_cached_midi_map();

    for (int i = 0; i < 12; i++) {
        int midi_key = g_midi_map[i];
        ks->active_keys[midi_key] = IsKeyDown(PC_KEYS[i]) ? vel : 0;
    }
}


static void compute_key_changes(struct key_state* ks) {
	// Στέλνουμε μόνο αλλαγές ώστε το state να γράφει events μόνο όταν υπάρχει πραγματική μεταβολή
    for (int k = 0; k < 128; k++) {
        if (ks->active_keys[k] != g_prev_active[k]) {
            ks->changed_keys[k] = ks->active_keys[k];
            g_prev_active[k] = ks->active_keys[k];
        }
    }
}

static void update_and_draw(void) {
    double dt = GetFrameTime();

    reset_key_state_frame(&g_keys);
    compute_key_changes(&g_keys);
    state_update(g_state, &g_keys, dt);
    interface_draw_frame(g_state);
}

int main(void) {
    memset(&g_keys, 0, sizeof(g_keys));
    for (int i = 0; i < 128; i++) {
        g_keys.changed_keys[i] = -1;
        g_prev_active[i] = 0;
    }

    for (int i = 0; i < 12; i++) {
        g_midi_map[i] = 60 + i;
    }
    g_map_channel = -1;
    g_map_ready = false;

    g_state = state_create("../midi/assets/back-to-black.mid");
    interface_init();

    start_main_loop(update_and_draw);

    interface_close();
    state_destroy(g_state);

    return 0;
}