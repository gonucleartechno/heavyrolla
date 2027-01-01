/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA FX: four knobs with an effect each side of centre, and 16 punch
 * FX presets on the white keys, in integer arithmetic and tables in the audio
 * interrupt. Effects that need a slice of the past capture it from a 1.5 s
 * history of what was just played (the bar is decoded a 16th at a time). */
#ifndef BB_FX_H
#define BB_FX_H
#include "bb.h"

enum { BB_ROLL_FAST = 16 };                      /* ROLL: 16ths up to this amount, 32nds above it */
enum { BB_PRESETS = 16, BB_KNOBS = 4, BB_KNOB_FX = 8, BB_KNOB_MANGLE = 4, BB_KNOB_ROLL = 5, BB_KNOB_SIREN_SLOW = 6, BB_KNOB_SIREN_FAST = 7 };
extern const char *const bb_preset_names[BB_PRESETS];
extern const char *const bb_knob_fx_names[BB_KNOB_FX];
extern const uint8_t bb_knob_pairs[BB_KNOBS][2];     /* the knob FX left and right of centre */

/* Control task. Knob amounts -100..100 (the sign picks the side's effect);
 * preset -1 (none) or 0..15 while held. */
void bb_fx_init(void);
/* A preset held by a MIDI note (-1: none), over the panel's. Any task; heard from the next block. */
void bb_fx_midi(int preset);
int bb_fx_midi_held(void);
void bb_fx_set(const int amount[BB_KNOBS], int preset, unsigned bpm);

/* The engine's master clock: bar phase (2^32 = one bar), per-sample step and bar count. */
struct bb_clock { uint32_t phase, inc, bar; };

/* Audio interrupt, called by the engine for every output sample. */
FM1_AUDIO_CODE int32_t bb_fx_process(int32_t dry, const struct bb_clock *c);
/* The same while the beats are stopped: the SIREN knob on its own. */
FM1_AUDIO_CODE int32_t bb_fx_idle(const struct bb_clock *c);
/* Playback speed the engine should use now (Q16, 65536 = normal, 0 = hold),
 * and 1 once when the engine should snap back onto the clock. */
FM1_AUDIO_CODE uint32_t bb_fx_speed(int *relock);
/* The slice grid of the bar: 16 (16ths), or 12 (8th triplets) while MANGLE 1/3 is held. */
FM1_AUDIO_CODE unsigned bb_fx_grid(void);
/* MANGLE: what slice `step` (of `grid`) of bar `bar` should play: slice `src` of
 * the bar, its first 1/div `div` times over, backwards if rev, and from the
 * steal-th nearest other beat (0: whichever beat is due). */
struct bb_chop { uint8_t src, div, rev, steal; };
FM1_AUDIO_CODE struct bb_chop bb_fx_chop(int step, unsigned grid, uint32_t bar);

#endif
