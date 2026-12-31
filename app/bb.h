/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA on the FM-1: shared declarations.
 *
 * The pack (FM1/tools/build_pack.py, layout "anchors", magic BBK2) lives at
 * offset 0 of the user flash and is read through the mapped pointer, also
 * from the audio interrupt. bb_upload.c writes it; bb_engine.c plays it;
 * bb_ui.c is the panel and screen (groove_screen_init/control). */
#ifndef BB_H
#define BB_H
#include "fm1.h"

enum { BB_STEPS = 16, BB_SB_FRAMES = 640, BB_SB_SEED = 16, BB_MAX_BITS = 4, BB_MIX = 4 };

struct bb_pack {
    const uint8_t *base;                 /* mapped user flash, NULL if no valid pack */
    uint32_t size;
    uint32_t rate, frames, bar_bytes, bars_offset;
    uint16_t count, bpm_x100;
    uint8_t bits;
    int16_t bounds[4];                   /* wrap bounds x0, x1, y0, y1 (x10) */
    const uint8_t *anchors;              /* count x 16 B: i16 x, i16 y (x10), char name[12] */
    int16_t dqt[16][1 << BB_MAX_BITS];
};

/* bb_pack.c (control task): validate the BBK2 header at the start of user flash. */
int bb_pack_bind(struct bb_pack *pack);
void bb_anchor(const struct bb_pack *pack, unsigned index, float *x, float *y, char name[13]);
/* Map units per beat: the square root of the map area per anchor. */
float bb_pack_spacing(const struct bb_pack *pack);

/* bb_engine.c. bind/params: control task; render: audio interrupt only. */
void bb_engine_bind(const struct bb_pack *pack);    /* NULL: silence */
void bb_engine_play(int on);
/* Beats mixed at the tank's position: ids and weights (sum 65536), strongest first. */
/* moves: bb_engine_moves when the place was read; ignored if a note has moved it since. */
void bb_engine_weights(const uint16_t ids[BB_MIX], const uint32_t weights[BB_MIX], unsigned n, unsigned moves);
void bb_engine_jump(void);                          /* after posting new weights: play them from the next 16th */
void bb_engine_tempo(unsigned bpm);
/* MIDI in. bb_sync_midi: routing task, every short message; returns 1 for the
 * ones it keeps: clock and transport, notes and the knobs' controllers. Start, Continue (with
 * Song Position) and Stop work the engine directly, so they land on the tick;
 * the panel task sees them through bb_engine_playing. */
/* Notes are the panel's keys (F3 = 53 .. G5 = 79), on any channel. A black one
 * plays its spot at once, on the 16th it arrived with; the panel task moves
 * the tank after it (bb_engine_moves counts them). bb_engine_spot: the beats
 * and weights of each spot, kept up to date by the panel task (n 0: empty). */
enum { BB_NOTE_FIRST = 53, BB_BLACK_KEYS = 11, BB_WHITE_KEYS = 16, BB_CC_FIRST = 20, BB_CCS = 5 };
extern const uint8_t bb_black_keys[BB_BLACK_KEYS], bb_white_keys[BB_WHITE_KEYS];   /* from F3 */
void bb_engine_spot(unsigned spot, const uint16_t ids[BB_MIX], const uint32_t weights[BB_MIX], unsigned n);
unsigned bb_engine_moves(unsigned *spot);
void bb_midi_release(void);                         /* let go of every MIDI note */
/* CC 20..23: the FX knobs (64 = off), 24: blend. A changed value once, else -1. */
int bb_midi_cc(unsigned which);
int bb_sync_midi(unsigned source, const uint8_t *message, size_t bytes);
unsigned bb_sync_bpm(void);                         /* the clock's tempo, rounded; 0: no clock */
int bb_engine_playing(void);
int bb_engine_playing_region(void);                 /* beat of the current 16th, -1 if stopped */
unsigned bb_engine_step(void);
/* For the ROLL FX (audio interrupt only): the snare, the 16th on beat 2, of the
 * beat playing here. start: its length in native samples, 0 if there is none.
 * more: decodes the next few into dst, which holds have of them; returns the new have. */
FM1_AUDIO_CODE uint32_t bb_engine_snare_start(void);
FM1_AUDIO_CODE uint32_t bb_engine_snare_more(int16_t *dst, uint32_t have, uint32_t max);
FM1_AUDIO_CODE uint32_t bb_engine_native_step(void);   /* native samples per output sample, Q20 */
FM1_AUDIO_CODE void bb_render(int32_t *output, unsigned frames);

/* bb_upload.c. sysex: routing task (queues only); poll: control task. */
int bb_sysex(const uint8_t *message, size_t bytes);  /* 1 if it was a HEAVY ROLLA frame */
enum { BB_UPLOAD_IDLE, BB_UPLOAD_RUNNING, BB_UPLOAD_DONE, BB_UPLOAD_FAILED };
/* Returns the state; *percent while running. Calls bb_ui_pack_changed() when done. */
int bb_upload_poll(unsigned *percent);
void bb_ui_pack_changed(void);

/* bb_view.c: one RGB565 band of screen rows, shared by the text screen and the 3D view. */
enum { BB_BAND_ROWS = 16 };
extern uint16_t bb_band[FM1_SCREEN_WIDTH * BB_BAND_ROWS];

/* bb_font.c: the 5x7 glyph of a character (five column bytes, bit 0 at the top). */
const uint8_t *bb_glyph(char c);

/* board/audio.c: average and peak audio-interrupt time since the last call,
 * in permille of one block. */
void fm1_audio_load(unsigned *average, unsigned *peak);

#endif
