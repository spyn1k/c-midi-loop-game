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

// Λίστα με όλα τα tests προς εκτέλεση
TEST_LIST = {
	{ "test_state_create", test_state_create },
	{ "test_state_basic_functions", test_state_basic_functions },
	{ "test_state_update", test_state_update },
	{ "test_state_displayed_notes_basic", test_state_displayed_notes_basic },
	{ "test_state_playback_events_basic", test_state_playback_events_basic },
	{ NULL, NULL } // τερματίζουμε τη λίστα με NULL
};
