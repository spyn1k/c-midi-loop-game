//////////////////////////////////////////////////////////////////
//
// Test για το state.h module
//
//////////////////////////////////////////////////////////////////

#include <stdlib.h>
#include <math.h>
#include <memory.h>
#include "acutest.h"			// Απλή βιβλιοθήκη για unit testing

#include "state.h"


///// Βοηθητικές συναρτήσεις ////////////////////////////////////////
//
// σύγκριση double
static bool double_equal(double a, double b) {
	return fabs(a-b) < 1e-6;
}

// αρχικοποίηση πλήκτρων (κανένα πατημένο)
static struct key_state empty_key_state() {
	struct key_state ks = { .space=false, .n=false };
	memset(ks.active_keys, 0, sizeof(ks.active_keys));
	memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
	return ks;
}
/////////////////////////////////////////////////////////////////////


void test_state_create() {
	State state = state_create("test.mid");
	TEST_ASSERT(state != NULL);

	StateInfo info = state_info(state);
	TEST_ASSERT(info != NULL);
	TEST_ASSERT(info->paused);
	TEST_ASSERT(!info->game_over);
	TEST_ASSERT(double_equal(info->time, 0.0));
	TEST_ASSERT(info->level == 1);

	state_destroy(state);
}

void test_state_basic_functions() {
	State state = state_create("test.mid");
	TEST_ASSERT(state != NULL);

	TEST_ASSERT(state_playing_channel(state) == 9);
	TEST_ASSERT(double_equal(state_measure_duration(state), 1.93548));
	TEST_ASSERT(double_equal(state_total_duration(state), 18.987));

	state_destroy(state);
}

// control-flow του παιχνιδιού (pause/resume, freeze + frame-step με n etc.)
void test_state_update() {
	State state = state_create("test.mid");
	TEST_ASSERT(state != NULL);

	struct key_state ks = empty_key_state();

	TEST_ASSERT(state_info(state)->paused);

	ks.space = true;
	state_update(state, &ks, 0.0);
	ks.space = false;
	TEST_ASSERT(!state_info(state)->paused);

	double t0 = state_info(state)->time;
	state_update(state, &ks, 0.1);
	TEST_ASSERT(state_info(state)->time > t0);

	ks.space = true;
	state_update(state, &ks, 0.0);
	ks.space = false;
	TEST_ASSERT(state_info(state)->paused);

	double t1 = state_info(state)->time;
	state_update(state, &ks, 0.1);
	TEST_ASSERT(double_equal(state_info(state)->time, t1));

	// Σε pause το n προχωράει ακριβώς ένα frame (frame-step)
	ks.n = true;
	state_update(state, &ks, 0.1);
	ks.n = false;
	TEST_ASSERT(state_info(state)->time > t1);

	state_destroy(state);
}

void test_state_displayed_notes_basic() {

State state = state_create("test.mid");
TEST_ASSERT(state != NULL);

struct key_state ks = empty_key_state();
ks.space = true;
state_update(state, &ks, 0.0);
ks.space = false;

state_update(state, &ks, 0.5);

double window = 2.0;
double now = state_info(state)->time;

List notes = state_displayed_notes(state, window);
TEST_ASSERT(notes != NULL);

for (ListNode node = list_first(notes); node != LIST_EOF; node = list_next(notes, node)) {
    MidiEvent ev = list_node_value(notes, node);
    TEST_ASSERT(ev->type == MIDI_NOTE);
    TEST_ASSERT(ev->time >= now);
    TEST_ASSERT(ev->time <= now + window);
}

list_destroy(notes);
state_destroy(state);

}

void test_state_playback_events_basic() {

State state = state_create("test.mid");
TEST_ASSERT(state != NULL);

struct key_state ks = empty_key_state();
ks.space = true;
state_update(state, &ks, 0.0);
ks.space = false;

state_update(state, &ks, 0.2);

double since = 1.0;
double now = state_info(state)->time;
double from = now - since;
if (from < 0) from = 0;

List events = state_playback_events(state, since);
TEST_ASSERT(events != NULL);

double last_time = -1.0;
for (ListNode node = list_first(events); node != LIST_EOF; node = list_next(events, node)) {
    MidiEvent ev = list_node_value(events, node);

    TEST_ASSERT(ev->time >= from);
    TEST_ASSERT(ev->time <= now);

    if (last_time >= 0)
        TEST_ASSERT(last_time <= ev->time);

    last_time = ev->time;
}

list_destroy(events);
state_destroy(state);
}

void test_state_clip_recording_looping_basic(){
State state = state_create("test.mid");
TEST_ASSERT(state != NULL);

struct key_state ks = empty_key_state();

int key = 36;
int first_channel = state_playing_channel(state);

ks.space = true;
state_update(state, &ks, 0.0);
ks.space = false;

bool note_on_sent = false;
bool note_off_sent = false;
bool channel_changed = false;

// Τρέχουμε simulation μέχρι να περάσει το πρώτο clip ώστε
// να επιβεβαιώσουμε recording και μετάβαση στο επόμενο clip
for (int step = 0; step < 800 && !state_info(state)->game_over; step++) {
    memset(ks.changed_keys, -1, sizeof(ks.changed_keys));

    if (state_playing_channel(state) == first_channel) {
        if (step % 20 == 0) {
            ks.changed_keys[key] = 100;
            ks.active_keys[key] = 100;
            note_on_sent = true;
        } else if (step % 20 == 10) {
            ks.changed_keys[key] = 0;
            ks.active_keys[key] = 0;
            note_off_sent = true;
        }
    }

    state_update(state, &ks, 0.05);

    if (state_playing_channel(state) != first_channel) {
        channel_changed = true;
        break;
    }
}

TEST_ASSERT(note_on_sent);
TEST_ASSERT(note_off_sent);
TEST_ASSERT(channel_changed || state_info(state)->game_over);

memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
memset(ks.active_keys, 0, sizeof(ks.active_keys));

// Τρέχουμε μέχρι game over ώστε να έχουν περάσει και τα play segments
for (int step = 0; step < 2000 && !state_info(state)->game_over; step++) {
    state_update(state, &ks, 0.05);
}

List events = state_playback_events(state, state_total_duration(state));
TEST_ASSERT(events != NULL);

int on_count = 0;
int off_count = 0;

for (ListNode node = list_first(events); node != LIST_EOF; node = list_next(events, node)) {
    MidiEvent ev = list_node_value(events, node);
    if (ev->type == MIDI_NOTE && ev->key == key) {
        if (ev->velocity == 0)
            off_count++;
        else
            on_count++;
    }
}

TEST_ASSERT(on_count > 0);
TEST_ASSERT(off_count > 0);

list_destroy(events);
state_destroy(state);
}

void test_state_no_play_results_in_zero_score() {
	State state = state_create("test.mid");
	TEST_ASSERT(state != NULL);

	struct key_state ks = empty_key_state();
	ks.space = true;
	state_update(state, &ks, 0.0);
	ks.space = false;

	for (int step = 0; step < 5000 && !state_info(state)->game_over; step++) {
		memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
		state_update(state, &ks, 0.01);
	}

	TEST_ASSERT(state_info(state)->game_over);
	TEST_ASSERT(double_equal(state_info(state)->score, 0.0));
	TEST_ASSERT(double_equal(state_info(state)->accuracy, 0.0));

	state_destroy(state);
}

void test_state_matching_note_increases_score() {
	State state = state_create("test.mid");
	TEST_ASSERT(state != NULL);

	struct key_state ks = empty_key_state();
	ks.space = true;
	state_update(state, &ks, 0.0);
	ks.space = false;

	List shown = state_displayed_notes(state, 10.0);
	TEST_ASSERT(shown != NULL);
	TEST_ASSERT(list_first(shown) != LIST_EOF);

	// Χρησιμοποιούμε πραγματική νότα που ζητά το παιχνίδι για να πετύχουμε predetermined match
	MidiEvent first = list_node_value(shown, list_first(shown));
	double target_time = first->time;
	uint8_t key = first->key;
	uint8_t velocity = first->velocity;
	list_destroy(shown);

	while (state_info(state)->time + 0.01 < target_time && !state_info(state)->game_over) {
		memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
		state_update(state, &ks, 0.01);
	}

	memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
	double dt = target_time - state_info(state)->time;
	if (dt < 0)
		dt = 0;
	ks.changed_keys[key] = (char)velocity;
	ks.active_keys[key] = (char)velocity;
	state_update(state, &ks, dt);

	TEST_ASSERT(state_info(state)->score > 0.0);
	TEST_ASSERT(state_info(state)->accuracy > 0.0);

	memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
	ks.changed_keys[key] = 0;
	ks.active_keys[key] = 0;
	state_update(state, &ks, 0.05);

	int initial_channel = state_playing_channel(state);
	for (int step = 0; step < 2000 && !state_info(state)->game_over; step++) {
		memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
		state_update(state, &ks, 0.01);
		if (state_playing_channel(state) != initial_channel)
			break;
	}

	TEST_ASSERT(state_info(state)->score > 0.0);
	TEST_ASSERT(state_info(state)->accuracy > 0.0);

	state_destroy(state);
}

void test_state_restart_from_game_over() {
	State state = state_create("test.mid");
	TEST_ASSERT(state != NULL);

	struct key_state ks = empty_key_state();
	ks.space = true;
	state_update(state, &ks, 0.0);
	ks.space = false;

	for (int step = 0; step < 6000 && !state_info(state)->game_over; step++) {
		memset(ks.changed_keys, -1, sizeof(ks.changed_keys));
		state_update(state, &ks, 0.01);
	}

	TEST_ASSERT(state_info(state)->game_over);

	ks.space = true;
	state_update(state, &ks, 0.0);
	ks.space = false;

	TEST_ASSERT(!state_info(state)->game_over);
	TEST_ASSERT(!state_info(state)->paused);
	TEST_ASSERT(double_equal(state_info(state)->time, 0.0));

	state_destroy(state);
}

// Λίστα με όλα τα tests προς εκτέλεση
TEST_LIST = {
	{ "test_state_create", test_state_create },
	{ "test_state_basic_functions", test_state_basic_functions },
	{ "test_state_update", test_state_update },
	{ "test_state_displayed_notes_basic", test_state_displayed_notes_basic },
	{ "test_state_playback_events_basic", test_state_playback_events_basic },
	{ "test_state_clip_recording_looping_basic", test_state_clip_recording_looping_basic },
	{ "test_state_no_play_results_in_zero_score", test_state_no_play_results_in_zero_score },
	{ "test_state_matching_note_increases_score", test_state_matching_note_increases_score },
	{ "test_state_restart_from_game_over", test_state_restart_from_game_over },
	{ NULL, NULL } // τερματίζουμε τη λίστα με NULL
};
