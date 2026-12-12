![run-tests](../../workflows/run-tests/badge.svg)

# MIDI Piano-Roll & Looping Rhythm Game (C / raylib)

An interactive real-time MIDI rhythm and live-looping game written in C, featuring a vertical piano-roll UI (`raylib`), software MIDI synthesis (`k08midi`), auto-quantization/scoring, and indexed binary-search event lookup for smooth real-time performance.

**Author:** Spyridon Nikolakopoulos ([@spyn1k](https://github.com/spyn1k))

---

## Overview & Key Features

* **Real-Time MIDI Processing:** Parses standard `.mid` files, tracks `rec`/`play` section markers, and dispatches `MIDI_NOTE`, `MIDI_CONTROL_CHANGE`, and `MIDI_PROGRAM_CHANGE` events to a software synthesizer.
* **Clip Recording & Live Looping:** Players record song sections clip-by-clip; completed clips are automatically quantized and looped across their designated playback segments to build the full arrangement.
* **High-Performance Event Indexing:** Uses precomputed per-clip note indices (`Vector`) combined with binary search (`O(log M + K)`) to retrieve visible notes per frame without scanning the full song.
* **Playable Without External Hardware:** Includes custom 12-key PC keyboard-to-MIDI mapping per active channel in `game.c`, allowing immediate play without an external MIDI controller.
* **Clean Modular Architecture:** Strict information hiding separating game state/logic (`state.h` / `state.c`) from rendering and audio I/O (`interface.h` / `interface.c`).

---

## 1. Architecture & Separation of Concerns

The project strictly separates game state management from rendering and input handling:

* `modules/state.c`: Core gameplay logic, clip recording, looping, scoring, auto-correction, level progression, and optimized event scheduling (performance optimizations integrated directly into `state.c`).
* `programs/game/interface.c`: Graphical rendering (vertical piano roll, hit zone, virtual keyboard, HUD, `GOOD`/`MISS` feedback, pause/game-over overlays) and live/playback synth dispatch.
* `programs/game/game.c`: Main game loop, PC keyboard-to-MIDI input mapping, `KeyState` construction, and `state_update` / `interface_draw_frame` orchestration.
* `tests/state_test.c`: Unit and integration-style tests covering the public `state.h` API.

Because the interface interacts exclusively with `state.h`, internal data structures and optimizations remain completely encapsulated.

---

## 2. Data Structures & Design Rationale

### 2.1 Core Game State (`struct state`)
* `state_info info`: Tracks `paused`, `game_over`, `time`, `accuracy`, `score`, and `level`.
* `MidiFile midi_file`: Parsed MIDI track data.
* `List midi_events`: Chronologically ordered event stream for playback (control/program changes + generated loop notes).
* `Vector clips`: Dynamic array of song clips extracted from `rec` markers.
* `uint recording_index`: Index of the currently active recording clip.
* `Vector clip_note_index`: For each clip, a `Vector` storing pointers to the song's `note_on` events belonging to that clip.
* `space_was_down`, `n_was_down`: Edge-trigger flags for clean control input handling.

### 2.2 `Clip` & `ClipPlay`
* `Clip`: Stores clip name, MIDI channel, time interval, recorded events, play segments, and per-clip score/accuracy.
* `ClipPlay`: Stores `start` and `duration` for each looped playback segment.

**Rationale:** `Vector` provides `O(1)` random access for clips and per-clip binary search indexing, while `List` simplifies sequential event traversal and clean memory ownership/destruction.

---

## 3. Marker Parsing & Gameplay Flow

During initialization (`create_clips`), MIDI meta-events are scanned to structure the song:
* `rec,<name>,<channel>,<measures>` $\rightarrow$ Creates a new `Clip`.
* `play,<name>,<measures>` $\rightarrow$ Creates a `ClipPlay` segment linked to the matching `Clip`.

*Assumption:* Every `play` marker is preceded by a valid `rec` marker with the same name (verified via `assert`).

---

## 4. Core State API & Mechanics

### 4.1 Basic Accessors & Lifecycle
`state_info`, `state_playing_channel`, `state_total_duration`, and `state_destroy` provide controlled access to game state, derive the active live MIDI channel from `recording_index`, and perform leak-free cleanup of all lists, vectors, and parsed MIDI structures.

### 4.2 `state_displayed_notes` (Indexed Lookup)
Returns `note_on` events within the visible lookahead window `[now, now + time_window]`, clipped to the end of the active clip:
1. Queries the precomputed per-clip index (`clip_note_index`).
2. Locates the first visible note via binary search (`lower_bound_note_time`).
3. Performs a localized scan up to `search_end`.

**Complexity:** `O(log M + K)`, where $M$ is the number of notes in the clip and $K$ is the number of visible notes returned—eliminating full-song scans on every frame.

### 4.3 `state_playback_events`
Returns events within `[now - since, now]` (clamped at `0`). Events are inserted in order via `insert_event_sorted` to guarantee non-decreasing chronological output.

### 4.4 `state_update`
Handles the per-frame simulation step:
* Edge-triggered **Pause/Resume/Restart** (`SPACE`) and **Single-Frame Step** (`N` while paused).
* Time progression when active.
* Recording live `changed_keys` into the active clip.
* Automatic `note_off` injection for held keys when a clip ends (preventing stuck notes).
* Generating repeated loop events across all `clip->plays` segments.
* Advancing `recording_index` through the arrangement.

---

## 5. Implementation Notes & Assumptions

* `MIDI_CONTROL_CHANGE` and `MIDI_PROGRAM_CHANGE` events are copied into `midi_events` early so the synthesizer state is properly configured before notes trigger.
* Resetting for a new level or restart clears previous recordings and reloads control/program events for a consistent initial state.
* **Drums (Channel 9):** Evaluated solely on timing accuracy (note duration is ignored since percussion hits are instantaneous).
* **PC Keyboard Mapping:** Maps 12 PC keys stably to MIDI notes for the active channel so the game is fully playable without external MIDI gear.

---

## 6. Scoring Policy, Auto-Correction & Progression

Implemented in `modules/state.c` with explicit constants:
* `MATCH_WINDOW_SEC = 0.1`: A recorded `note_on` matches a song `note_on` if `|Δt| <= 0.1 s` on the same key and channel.
* `DIFF_SIGMA_SEC = 0.1`: Note score contribution is calculated as:
  $$\text{score} = \exp\left(-\left(\frac{\text{diff}}{0.1}\right)^2\right)$$

**Error Definition:**
* `timing_error = |played_on.time - song_on.time|`
* `duration_error = |played_duration - song_duration|` (non-drum channels only)
* `diff = timing_error + duration_error` (or `timing_error` only for channel 9 drums)

**Clip & Run Metrics:**
* `clip_score` = sum of note score contributions for all unique matches (matched song notes are removed from the candidate list to prevent double-matching).
* `clip_accuracy = clip_score / max(song_note_on_count, played_note_on_count)`
* `state->info.score` = total score across clips; `state->info.accuracy` = average accuracy across completed clips.

**Auto-Correction (Quantization):**
* For every matched note, the recorded `note_on`/`note_off` timestamps are snapped to the original song's timestamps so small human timing errors do not drift or compound across subsequent loops.

**Level Progression:**
* At song completion, the run accuracy is checked against the level threshold:
  $$\text{threshold} = \min(0.85,\ 0.55 + 0.03 \times (\text{level} - 1))$$
* Meeting the threshold advances the player to the next level (up to Level 10) and resets the arrangement; failing triggers Game Over.


> [!NOTE]
> Originally developed for the Data Structures & Programming Techniques course at the Department of Informatics and Telecommunications, NKUA.
