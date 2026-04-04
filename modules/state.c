#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ADTList.h"
#include "ADTVector.h"
#include "k08midi.h"
#include "state.h"


// Οι ολοκληρωμένες πληροφορίες της κατάστασης του παιχνιδιού.
// Ο τύπος State είναι pointer σε αυτό το struct, αλλά το ίδιο το struct
// δεν είναι ορατό στον χρήστη.

struct state {
	struct state_info info;  // Γενικές πληροφορίες για την κατάσταση του παιχνιδιού
	MidiFile midi_file;      // Το .mid αρχείο που διαβάσαμε με τη k08midi_file_read
	List midi_events;        // MIDI events προς αναπαραγωγή
	Vector clips;            // Clip προς ηχογράφηση
	uint recording_index;    // index του τρέχοντος (ή επόμενου) clip
	bool space_was_down;	 // Για ανίχνευση rising edge του space
	bool n_was_down;		 // Για ανίχνευση rising edge του n
	int evaluated_clips;
	Vector clip_note_index;     // Για κάθε clip κρατάμε ξεχωριστό index με τα relevant note-on events
};

// Τμήμα του τραγουδιού στο οποίο υπάρχει marker "rec" και ο χρήστης πρέπει να
// ηχογραφήσει, παίζοντας τις νότες από το αντίστοιχο channel του τραγουδιού. Το
// ηχογραφημένο τμήμα αναπαράγεται σε loop στα σημεία που υπάρχουν οι
// αντίστοιχοι "play" markers.

typedef struct clip {
	String name;		// όνομα
	int channel;		// MIDI κανάλι
	double start;		// χρονικό σημείο έναρξης
	double duration;	// διάρκεια
	List recorded;  	// Ηχογραφημένα MIDI_NOTE events
	List plays;     	// Λίστα με τα σημεία αναπαραγωγής του clip (τύπος ClipPlay)
	double score;
	double accuracy;
	bool evaluated;
}* Clip;

// Τμήμα αναπαραγωγής ενός clip, που προκύπτει από τα "play" markers.

typedef struct clip_play {
	double start;		// χρονικό σημείο έναρξης
	double duration;	// διάρκεια
}* ClipPlay;

#define MATCH_WINDOW_SEC 0.1
#define DIFF_SIGMA_SEC 0.1

// Bοηθητικές συναρτήσεις /////////////////////////////////////////////////////////////////////////////////
//
// Δημιουργεί και επιστρέφει ένα σημείο αναπαραγωγής clip
static ClipPlay create_clip_play(double start, double duration) {
	ClipPlay play = malloc(sizeof(*play));
	assert(play != NULL);
	play->start = start;
	play->duration = duration;
	return play;
}

// Δημιουργεί και επιστρέφει ένα clip
static Clip create_clip(State state, String name, int channel, double start, double duration) {
	Clip clip = malloc(sizeof(*clip));
	assert(clip != NULL);
	clip->name = strdup(name);
	assert(clip->name != NULL);
	clip->channel = channel;
	clip->start = start;
	clip->duration = duration;
	clip->recorded = list_create(free);
	assert(clip->recorded != NULL);
	clip->plays = list_create(free);
	assert(clip->plays != NULL);
	clip->score = 0.0;
	clip->accuracy = 0.0;
	clip->evaluated = false;
	return clip;
}

// Καταστρέφει ένα clip
static void destroy_clip(Pointer value) {
	Clip clip = value;
	free(clip->name);
	list_destroy(clip->recorded);
	list_destroy(clip->plays);
	free(clip);
}

// Βρίσκει και επιστρέφει ένα clip με βάση το όνομά του, NULL αν δεν υπάρχει.
static Clip find_clip_by_name(State state, String clip_name) {
	for (int clip_index = 0; clip_index < vector_size(state->clips); clip_index++) {
		Clip clip = vector_get_at(state->clips, clip_index);
			if (strcmp(clip->name, clip_name) == 0)
			return clip;
	}
	return NULL;
}

// Forward declarations
static MidiEvent clone_midi_event(MidiEvent event);
static void update_state_accuracy(State state, Clip clip);
static void append_song_control_events(State state);

static MidiEvent clone_midi_event(MidiEvent event) {
	MidiEvent clone = malloc(sizeof(*clone));
	assert(clone != NULL);
	*clone = *event;
	return clone;
}

static void clear_list(List list) {
	while (list_first(list) != LIST_EOF)
		list_remove_next(list, LIST_BOF);
}

static MidiEvent find_note_off_after(List events, MidiEvent note_on, double clip_end) {
	// Σταματάμε στο clip_end για να μη μαζεύουμε note_off από άλλο loop
	for (ListNode node = list_first(events); node != LIST_EOF; node = list_next(events, node)) {
		MidiEvent event = list_node_value(events, node);

		if (event->type != MIDI_NOTE)
			continue;
		if (event->time < note_on->time)
			continue;
		if (event->time > clip_end)
			break;
		if (event->channel == note_on->channel && event->key == note_on->key && event->velocity == 0)
			return event;
	}

	return NULL;
}

// Ξεχωριστός κανονας match για πιο καθαρο scoring loop
// Match οταν channel/key ειναι ιδια και |dt| <= MATCH_WINDOW_SEC
static bool notes_match_in_window(MidiEvent song_on, MidiEvent played_on) {
	if (song_on->channel != played_on->channel)
		return false;
	if (song_on->key != played_on->key)
		return false;

	return fabs(song_on->time - played_on->time) <= MATCH_WINDOW_SEC;
}

static bool find_first_song_match_node(List song_on_list, MidiEvent played_on, ListNode* prev_out, ListNode* node_out) {
	ListNode prev = LIST_BOF;

	for (ListNode node = list_first(song_on_list);
		 node != LIST_EOF;
		 node = list_next(song_on_list, node)) {
		MidiEvent song_on = list_node_value(song_on_list, node);

		if (notes_match_in_window(song_on, played_on)) {
			// Κρατάμε και prev/node ώστε αργότερα να αφαιρέσουμε το matched note
			// με list_remove_next σε O(1) χωρίς δεύτερη αναζήτηση
			*prev_out = prev;
			*node_out = node;
			return true;
		}

		prev = node;
	}

	return false;
}


static bool clip_has_recorded_events(Clip clip) {
	return list_first(clip->recorded) != LIST_EOF;
}

static void refresh_live_totals(State state) {
	// Κάνουμε live άθροιση για να ενημερώνεται άμεσα το HUD χωρίς να περιμένουμε το τέλος.
	double total_score = 0.0;
	double total_accuracy = 0.0;
	int clip_count = 0;

	for (int i = 0; i < vector_size(state->clips); i++) {
		Clip clip = vector_get_at(state->clips, i);

		if (i < (int)state->recording_index || clip_has_recorded_events(clip)) {
			total_score += clip->score;
			total_accuracy += clip->accuracy;
			clip_count++;
		}
	}

	state->info.score = total_score;
	if (clip_count > 0)
		state->info.accuracy = total_accuracy / clip_count;
	else
		state->info.accuracy = 0.0;
}

static double required_accuracy_for_level(int level) {
	// Το threshold ανεβαίνει σταδιακά για απλή δυσκολία ανά level
	// Βάζουμε cap για να παραμένει απαιτητικό αλλά εφικτό
	double threshold = 0.55 + 0.03 * (level - 1);
	if (threshold > 0.85)
		threshold = 0.85;
	return threshold;
}

static void reset_for_new_level(State state) {
	// Σε level up κρατάμε το ίδιο τραγούδι αλλά καθαρίζουμε όλη την πρόοδο του run
	// Έτσι το νέο level ξεκινά δίκαια από καθαρή κατάσταση
	state->info.time = 0.0;
	state->info.paused = true;
	state->info.game_over = false;
	state->info.accuracy = 0.0;
	state->info.score = 0.0;
	state->recording_index = 0;
	state->space_was_down = false;
	state->n_was_down = false;
	state->evaluated_clips = 0;

	for (int i = 0; i < vector_size(state->clips); i++) {
		Clip clip = vector_get_at(state->clips, i);
		clear_list(clip->recorded);
		clip->score = 0.0;
		clip->accuracy = 0.0;
		clip->evaluated = false;
	}

	// Πρέπει να ξαναμπούν μόνο τα control/program events ώστε το νέο run να ξεκινά με σωστό synth state
	clear_list(state->midi_events);
	append_song_control_events(state);
}

static void reset_for_restart(State state) {
	state->info.time = 0.0;
	state->info.paused = false;
	state->info.game_over = false;
	state->info.accuracy = 0.0;
	state->info.score = 0.0;
	state->recording_index = 0;
	state->space_was_down = false;
	state->n_was_down = false;
	state->evaluated_clips = 0;

	for (int i = 0; i < vector_size(state->clips); i++) {
		Clip clip = vector_get_at(state->clips, i);
		clear_list(clip->recorded);
		clip->score = 0.0;
		clip->accuracy = 0.0;
		clip->evaluated = false;
	}

	clear_list(state->midi_events);
	append_song_control_events(state);
}

// Επιστρέφει λιστα με τα note_on events του τραγουδιού που ανήκουν στο clip
static List clip_song_notes(State state, Clip clip){
	assert(state != NULL);
	assert(clip != NULL);

	double clip_start = clip->start;
	double clip_end = clip->start + clip->duration; // Υπολογίζουμε μία φορά το τέλος του clip για να μην το ξαναϋπολογίζουμε στο loop

	List result = list_create(free); //Δημιουργούμε νέα λίστα για να έχει ο caller ownership και να μπορεί να την καταστρέψει μόνος του
	assert(result != NULL);

	for (ListNode node = list_first(state->midi_file->events);
		 node != LIST_EOF;
		 node = list_next(state->midi_file->events, node)) {

		 MidiEvent event = list_node_value(state->midi_file->events, node);

		 // Κρατάμε μόνο NOTE γιατί τα υπόλοιπα events δεν εκφράζουν απόδοση παιξίματος
		 if (event->type != MIDI_NOTE) continue; //Για scoring ενδιαφέρουν μόνο νότες, όχι program/control/marker

		 if (event->velocity == 0) continue; // Αγνοούμε note_off events, γιατί για το scoring μετράμε μόνο note_on και όχι τη λήξη της νότας
											

		 if (event->channel != clip->channel) continue; //Κάθε clip αντιστοιχεί σε συγκεκριμένο MIDI channel άρα αγνοούμε τα υπόλοιπα

		 if (event->time < clip_start || event->time > clip_end) continue;

		 list_insert_next(result, list_last(result), clone_midi_event(event));
	}

	return result;	
}

// Scoring policy documented in README
static void update_state_accuracy(State state, Clip clip){
	// Κλωνοποιούμε τα song notes ώστε να τα διαγράφουμε όπως ταιριάζουμε (κάθε note μία φορά)
	List song_on_list = clip_song_notes(state, clip);
	int song_on_count = list_size(song_on_list);
	int played_on_count = 0;
	double clip_score = 0.0;
	double clip_end = clip->start + clip->duration;
	
	for (ListNode rnode = list_first(clip->recorded);
		 rnode != LIST_EOF;
		 rnode = list_next(clip->recorded, rnode)) {

			MidiEvent played_on = list_node_value(clip->recorded, rnode);

			if (played_on->type != MIDI_NOTE || played_on->velocity == 0)
				continue;

			played_on_count++;

			ListNode song_prev = LIST_BOF;
			ListNode song_node = LIST_EOF;

			// Find candidate match (same key/channel μέσα στο timing window)
			bool has_candidate_match = find_first_song_match_node(song_on_list, played_on, &song_prev, &song_node);
			if (!has_candidate_match)
				continue;

			MidiEvent song_on = list_node_value(song_on_list, song_node);
			MidiEvent song_off = find_note_off_after(state->midi_file->events, song_on, clip_end);
			MidiEvent played_off = find_note_off_after(clip->recorded, played_on, clip_end);


			double timing_error = fabs(played_on->time - song_on->time);

			double duration_error = 0.0;

			// Στα drums (channel 9) η διάρκεια δεν είναι μουσικά κρίσιμη
			if (clip->channel != 9 && song_off != NULL && played_off != NULL) {
				double song_duration = song_off->time - song_on->time;
				double played_duration = played_off->time - played_on->time;
				duration_error = fabs(played_duration - song_duration);
			}
			
			double total_error = timing_error + duration_error;

			double score_contribution = exp(-pow(total_error / DIFF_SIGMA_SEC, 2));
			clip_score += score_contribution;

			played_on->time = song_on->time;
			if (song_off != NULL && played_off != NULL)
				played_off->time = song_off->time;
			// Auto-correction για να μην πολλαπλασιάζονται μικρά λάθη στα loops

			list_remove_next(song_on_list, song_prev);
			// Κάθε note του τραγουδιού πρέπει να μετρήσει το πολύ μία φορά
		}

	// Χρησιμοποιούμε το μέγιστο των δύο για normalization
	int normalization_count = (song_on_count > played_on_count) ? song_on_count : played_on_count;
	clip->score = clip_score;
	clip->accuracy = (normalization_count > 0) ? clip_score / normalization_count : 0.0;
	refresh_live_totals(state);

	list_destroy(song_on_list);
}

static void clip_index_build(State state, Clip clip) {
	// Δεν κάνουμε destroy στα στοιχεία του inner vector γιατί δείχνουν σε events του midi_file
	// Χρησιμοποιούμε pointers για να εξοικονομήση μνήμης 
	// Το index φτιάχνεται μία φορά ώστε το render loop να μη σκανάρει όλο το midi κάθε frame
	Vector clip_notes = vector_create(0, NULL);
	assert(clip_notes != NULL);
	double clip_start = clip->start;
	double clip_end = clip_start + clip->duration;

	// Index ανά clip ώστε να αποφεύγουμε full scan σε κάθε frame.
	for (ListNode node = list_first(state->midi_file->events);
		 node != LIST_EOF;
		 node = list_next(state->midi_file->events, node)) {
		MidiEvent event = list_node_value(state->midi_file->events, node);

		if (event->type != MIDI_NOTE || event->velocity == 0)
			continue;
		if (event->channel != clip->channel)
			continue;
		if (event->time < clip_start || event->time > clip_end)
			continue;

		// Κρατάμε pointer (όχι clone) για να είναι φθηνό το index σε μνήμη
		vector_insert_last(clip_notes, event);
	}

	// Ένα inner vector ανά clip στην ίδια σειρά με το state->clips
	vector_insert_last(state->clip_note_index, clip_notes);
}

// Αντιγράφει στο state->midi_events όλα τα PROGRAM_CHANGE (αλλαγή οργάνου) και
// CONTROL_CHANGE (έλεγχος volume, modulation, sustain, κλπ), ώστε να είναι
// έτοιμα για αναπαραγωγή μαζί με τις ηχογραφημένες νότες. 
static void append_song_control_events(State state) {
	// Τα control/program events πρέπει να προηγηθούν ώστε το synth να είναι σωστά ρυθμισμένο πριν παίξουν οι νότες
	for (ListNode node = list_first(state->midi_file->events); node != LIST_EOF; node = list_next(state->midi_file->events, node)) {
		MidiEvent event = list_node_value(state->midi_file->events, node);
		if (event->type == MIDI_CONTROL_CHANGE || event->type == MIDI_PROGRAM_CHANGE) {
			MidiEvent clone = clone_midi_event(event);
			list_insert_next(state->midi_events, list_last(state->midi_events), clone);
		}
	}
}

// Καταστρέφει ένα inner vector χωρίς να αγγίζει τα στοιχεία (pointers είναι)
static void destroy_inner_vector(Pointer value) {
	Vector inner = (Vector)value;
	if (inner != NULL) {
		vector_set_destroy_value(inner, NULL);
		vector_destroy(inner);
	}
}

// Δημιουργεί clips και clip_plays με βάση τα markers του αρχείου MIDI
static void create_clips(State state) {
	state->clips = vector_create(0, destroy_clip);
	double measure_duration = state_measure_duration(state);

	for (ListNode node = list_first(state->midi_file->events); node != LIST_EOF; node = list_next(state->midi_file->events, node)) {
		MidiEvent event = list_node_value(state->midi_file->events, node);
		if (event->type != MIDI_MARKER)
			continue;

		int channel = 0;
		int measures = 0;
		char clip_name[51]; // στη sscanf διαβάζουμε το πολύ 50 χαρακτήρες για όνομα

		// rec και play markers
		if (sscanf(event->marker, "rec,%50[^,],%d,%d", clip_name, &channel, &measures) == 3) {
			// "rec,<name>,<channel>,<measures>" marker, ορίζει ένα clip προς ηχογράφηση
			Clip clip = create_clip(state, clip_name, channel, event->time, measures * measure_duration);
			vector_insert_last(state->clips, clip);

		} else if (sscanf(event->marker, "play,%50[^,],%d", clip_name, &measures) == 2) {
			// "play,<name>,<measures>" marker, ορίζει ένα σημείο αναπαραγωγής του clip
			Clip clip = find_clip_by_name(state, clip_name);
			assert(clip);	// το .mid αρχείο πρέπει να έχει φτιαχτεί σωστά, για κάθε play να προηγείται ένα rec
			list_insert_next(clip->plays, list_last(clip->plays), create_clip_play(event->time, measures * measure_duration));
		}
	}
}
/////////////////////////////////////////////////////////////////////////////////////////////////////


State state_create(String midi_file) {
	State state = malloc(sizeof(*state));
	assert(state != NULL);

	state->info.paused = true;
	state->info.game_over = false;
	state->info.accuracy = 0.0;
	state->info.score = 0.0;
	state->info.time = 0.0;
	state->info.level = 1;
	state->space_was_down = false;
	state->n_was_down = false;
	state->evaluated_clips = 0;

	state->midi_file = NULL;
	state->midi_events = list_create(free);

	state->midi_file = k08midi_file_read(midi_file);
	assert(state->midi_file != NULL);

	create_clips(state);
	assert(vector_size(state->clips) > 0);
	state->recording_index = 0;

	// Φτιάχνουμε ένα index ανά clip ώστε αργότερα να βρίσκουμε άμεσα μόνο τα notes που μας ενδιαφέρουν
	state->clip_note_index = vector_create(0, destroy_inner_vector);
	for (int i = 0; i < vector_size(state->clips); i++) {
		Clip clip = vector_get_at(state->clips, i);
		clip_index_build(state, clip);
	}

	list_destroy(state->midi_events);
	state->midi_events = list_create(free);
	append_song_control_events(state);

	return state;
}

StateInfo state_info(State state) {
	assert(state);
	return &state->info; //επιστρέφει πρόσβαση στα δεδομένα
}

int state_playing_channel(State state) {
	// Το state->recording_index ξεκινάει από το 0 και δείχνει πάντα είτε στο
	// clip που ηχογραφείται τώρα, είτε (αν δεν υπάρχει ενεργή ηχογράφηση) στο
	// αμέσως επόμενο clip. Αφού ολοκληρωθούν όλες οι ηχογραφήσεις το
	// recording_index συνεχίζει να δείχνει το τελευταίο clip.
	//
	// Το κανάλι στο οποίο παίζει "live" ο χρήστης είναι το κανάλι του clip στο
	// οποίο δείχνει το recording_index.
	assert(state);
	Clip clip = vector_get_at(state->clips, state->recording_index);
	return clip -> channel; // Επιστρέφει το κανάλι του ενεργού clip
}

double state_measure_duration(State state) {
	assert(state != NULL);
	MidiFile midi = state->midi_file;
	assert(midi != NULL);
	assert(midi -> tempo > 0);
	assert(midi -> time_signature[1] > 0); // για να μην γίνει διαίρεση με το 0
	return midi->time_signature[0] * (60.0 / midi->tempo) * (4.0 / midi->time_signature[1]); // συνολικη διάρκεια ενός μουσικού μέτρου σε δευτερολεπτα
}

double state_total_duration(State state) {
	assert(state != NULL);
	assert(state -> midi_file != NULL);
	return state -> midi_file -> duration;
}

// Επιστρέφει το πρώτο index i ώστε notes[i]->time >= target_time
static int lower_bound_note_time(Vector notes, double target_time) {
	// Binary search για να βρίσκουμε γρήγορα την πρώτη ορατή νότα
	int left = 0;
	int right = vector_size(notes);

	while (left < right) {
		int middle_index = left + (right - left) / 2;  // Αποφεύγουμε integer overflow
		MidiEvent middle_event = vector_get_at(notes, middle_index);

		if (middle_event->time < target_time)
			left = middle_index + 1;
		else
			right = middle_index;
	}

	return left;
}

List state_displayed_notes(State state, double time_window) {
	assert(state != NULL);
	assert(time_window >= 0);
	double current_time = state -> info.time;
	double window_end = current_time + time_window;
	assert(state -> recording_index < vector_size(state -> clips));
	Clip active_clip = vector_get_at(state -> clips, state -> recording_index);
	double clip_end = active_clip->start + active_clip->duration;
	// Ερώτηση στο per-clip index αντί για full scan του midi_file - O(log M) για αναζήτηση + O(K) για σάρωση
	Vector clip_notes = vector_get_at(state->clip_note_index, state->recording_index);
	
	List result = list_create(free);
	assert(result != NULL);
	double search_end = window_end < clip_end ? window_end : clip_end;

	int first_visible_note_index = lower_bound_note_time(clip_notes, current_time);
	for (int visible_note_counter = first_visible_note_index; visible_note_counter < vector_size(clip_notes); visible_note_counter++) {
		MidiEvent event = vector_get_at(clip_notes, visible_note_counter);
		if (event->time > search_end)
			break;

		MidiEvent clone = malloc(sizeof(*clone));
		assert(clone != NULL);
		*clone = *event;
		list_insert_next(result, list_last(result), clone);
	}

	return result;
}

static void insert_event_sorted(List list, MidiEvent new_event) {
	ListNode previous_node = LIST_BOF;

	for (ListNode current_node = list_first(list);
		 current_node != LIST_EOF;
		 current_node = list_next(list, current_node)){

			MidiEvent current_event = list_node_value(list, current_node);
 
			if (current_event -> time > new_event -> time) break;
			previous_node = current_node;
		 }
		 //Εισαγωγή του νεου γεγονότος αμέσως μετα τον previous_node
		 list_insert_next(list, previous_node, new_event);		 
}

List state_playback_events(State state, double since) {
	assert(state != NULL);
	assert(since >= 0);
	double now = state->info.time;
	double from = now - since;

	// Δεν θέλουμε αρνητικό χρόνο στο timeline του τραγουδιου
	if(from < 0){
		from = 0;
	}

	List result = list_create(free);
	assert(result != NULL);

	// Φιλτράρουμε στο [from, now] ώστε να στείλουμε μόνο τα καινούρια events του frame
	// Τα βάζουμε πρώτα για να στηθεί σωστά ο ήχος πριν μπουν οι νότες
	for (ListNode node = list_first(state -> midi_events);
		 node != LIST_EOF;
		 node = list_next(state -> midi_events, node)){
		
		MidiEvent event = list_node_value(state -> midi_events, node);

		// Εδω κρατάμε μόνο οτι ακούγεται από το from μέχρι το now
		if (from <= event -> time && event -> time <= now){
			MidiEvent clone = malloc(sizeof(*clone)); // malloc γιατί το event πρέπει να μείνει μετα το return
			assert(clone != NULL);
			*clone = *event;
			insert_event_sorted(result, clone);  // Sorted insert για να μείνει η λίστα σε σωστή χρονική σειρά
		}
		}

	return result;
}

// Mικρός helper για να μένει καθαρό το state_update
// Για να ξεχωρίζει η ευθύνη "καταγραφή input" από τις υπόλοιπες μεταβάσεις state
static void record_changed_keys_for_clip(Clip active_clip, KeyState ks, double event_time) {
	for (int key = 0; key < 128; key++) {
		if (ks->changed_keys[key] < 0)
			continue;

		MidiEvent event = malloc(sizeof(*event));
		assert(event != NULL);
		event->type = MIDI_NOTE;
		event->time = event_time;
		event->channel = active_clip->channel;
		event->key = (uint8_t)key; // MIDI keys είναι 8-bit (0-127)
		event->velocity = (uint8_t)ks->changed_keys[key];

		list_insert_next(active_clip->recorded, list_last(active_clip->recorded), event);
	}
}

// Helper για "κλείσιμο" νότων στο clip end
// ωστε να εξηγείται καθαρά γιατί αποφεύγουμε κολλημένες νότες στα loops
static void emit_note_off_for_held_keys(Clip active_clip, KeyState ks, double note_off_time) {
	for (int note = 0; note < 128; note++) {
		if (ks->active_keys[note] <= 0)
			continue;

		MidiEvent off = malloc(sizeof(*off));
		assert(off != NULL);
		off->type = MIDI_NOTE;
		off->time = note_off_time;
		off->channel = active_clip->channel;
		off->key = (uint8_t)note;
		off->velocity = 0;

		list_insert_next(active_clip->recorded, list_last(active_clip->recorded), off);
	}
}

void state_update(State state, KeyState ks, double elapsed_time) {
	assert(state);
	assert(ks);
	assert(elapsed_time >= 0);

	// Edge-trigger μόνο στο πάτημα και όχι όσο είναι κρατημένο
	bool space_pressed = ks->space && !state->space_was_down;
	bool n_pressed = ks->n && !state->n_was_down;

	state->space_was_down = ks->space;
	state->n_was_down = ks->n;

	//Το spacebar λειτουργεί σαν pause/resume και βγάζει από game over
	if (space_pressed) {
		if (state -> info.game_over) {
			reset_for_restart(state);
			state->space_was_down = true;
			return;
		} else if (state -> info.paused) {
			state -> info.paused = false;
		}
		else state -> info.paused = true;
	}

	// Το update τρέχει μόνο όταν το παιχνίδι μετράει χρόνο
	bool process_frame = !state -> info.paused && !state -> info.game_over;

	// Σε pause επιτρέπουμε ένα μόνο frame για step-by-step ενημέρωση
	if (state -> info.paused && n_pressed){
		process_frame = true;
	}

	if (!process_frame) return;

	// Κρατάμε τον προηγούμενο χρόνο για να πιάσουμε crossing στο clip_end
	double previous_time = state->info.time;
	
	state -> info.time += elapsed_time;

	// Κάνουμε clamp στη συνολική διάρκεια για να μη βγούμε εκτός timeline
	double total_duration = state_total_duration(state);
	if (state->info.time > total_duration)
		state->info.time = total_duration;

	Clip active_clip = vector_get_at(state -> clips, state -> recording_index);
	double clip_start = active_clip->start;
	double clip_end = clip_start + active_clip->duration;

	if (state->info.time >= clip_start && state->info.time <= clip_end){
		// Καταγραφή μόνο των πλήκτρων που άλλαξαν
		record_changed_keys_for_clip(active_clip, ks, state->info.time);

		update_state_accuracy(state, active_clip);
	}

	// Όταν κλείνει το clip
	// παράγουμε τα loop events ώστε το playback να έρχεται από τη midi_events
	if (previous_time < clip_end && state->info.time >= clip_end){

		// Κλείνουμε όσα πλήκτρα ειναι ακομα πατημενα για να μην μεινουν κολλημενες νότες
		emit_note_off_for_held_keys(active_clip, ks, clip_end);

		update_state_accuracy(state, active_clip);
		active_clip->evaluated = true;
		
		// Το loop χτίζεται από corrected events ώστε οι επαναλήψεις να μένουν μουσικά σταθερές
		// Πρώτα κάνουμε scoring/correction και μετά παράγουμε loop playback events
		if (active_clip->duration > 0){
			for(ListNode pnode = list_first(active_clip->plays);
				pnode != LIST_EOF;
				pnode = list_next(active_clip->plays, pnode)) {
				ClipPlay play = list_node_value(active_clip->plays, pnode);
				double play_end = play->start + play->duration;
				

				for(ListNode rnode = list_first(active_clip->recorded);
					rnode != LIST_EOF;
					rnode = list_next(active_clip->recorded, rnode)) {
						MidiEvent rec = list_node_value(active_clip->recorded, rnode);
						double relative_time = rec->time - clip_start;
					

					if (relative_time < 0 || relative_time > active_clip->duration) continue;

					for (double offset = 0;
						 offset < play->duration;
						 offset += active_clip->duration) {
						double t = play->start + relative_time + offset;
						if (t > play_end) break;

						MidiEvent clone = malloc(sizeof(*clone));
						assert(clone != NULL);
						*clone = *rec;
						clone->time = t;
						insert_event_sorted(state->midi_events, clone);
					}
				}
			}
		}
		if (state->recording_index < (uint)(vector_size(state->clips) - 1))
			state->recording_index++;
			
	}

	if (state->info.time >= total_duration) {
		state->info.time = total_duration;
		double required = required_accuracy_for_level(state->info.level);

		if (state->info.accuracy >= required) {
			// Επιτυχία στο level -> restart από αρχή με αυξημένη δυσκολία
			if (state->info.level < 10)
				state->info.level++;
			reset_for_new_level(state);
		} else {
			// Αποτυχία threshold -> game over
			state->info.game_over = true;
			state->info.paused = true;
		}
	}

}

// Καθαριζει οσα δεσμευει το state_create
void state_destroy(State state) {
    if (state == NULL)
        return; // δεν εχουμε κάτι να καθαρίσουμε

    if (state->midi_events != NULL) {
        list_destroy(state->midi_events);
	}

    if (state->clips != NULL){
        vector_destroy(state->clips);
	}

    if (state->clip_note_index != NULL){
        vector_destroy(state->clip_note_index);
	}

    if (state->midi_file != NULL) {
        k08midi_file_destroy(state->midi_file);
	}
	
	free(state);
}