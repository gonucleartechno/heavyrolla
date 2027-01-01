/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA 3D view: the wireframe tank on the topographic terrain, the FX
 * drawings and the title logo, for the FM-1's 240x240 screen. Control
 * task only. */
#ifndef BB_VIEW_H
#define BB_VIEW_H
#include "bb.h"

/* Line drawings that act out the FX, instead of words. */
enum bb_sign {
    BB_SIGN_TEXT,                                /* no drawing: the word itself (tempo, beat names) */
    BB_SIGN_BRAKE, BB_SIGN_STUTTER4, BB_SIGN_STUTTER3, BB_SIGN_STUTTER8, BB_SIGN_FALL, BB_SIGN_RISE, BB_SIGN_GATE,
    BB_SIGN_CLOSE, BB_SIGN_OPEN, BB_SIGN_ECHO, BB_SIGN_REVERSE, BB_SIGN_WARP, BB_SIGN_SAVE, BB_SIGN_OFF,
    /* these follow amount, 0..100 */
    BB_SIGN_LOPASS, BB_SIGN_HIPASS, BB_SIGN_MANGLE, BB_SIGN_ROLL, BB_SIGN_STRETCH, BB_SIGN_FLANGE,
    BB_SIGN_SIREN_SLOW, BB_SIGN_SIREN_FAST, BB_SIGN_CRUSH, BB_SIGN_BLEND
};
enum { BB_WORD_OUT_MS = 240, BB_TITLE_OUT_MS = 600 };
/* Something big in the sky, on black: a drawing, or a vector word (A-Z, 0-9, '-'). */
struct bb_word {
    const char *text;                            /* NULL: nothing (a drawing has "") */
    enum bb_sign sign;
    unsigned in_ms;                              /* time since it appeared */
    int out_ms;                                  /* -1 while it is up, else time since it was let go */
    int amount;                                  /* 0..100: how far the knob is turned */
};
struct bb_view {
    float x, y, heading, pitch, roll;            /* tank: map units, degrees, radians */
    unsigned theme;                              /* 0 green, 1 amber, 2 red, 3 putty, 4 blue */
    struct bb_word word, place;                  /* the FX or tempo; the name of the beat you reached */
    int knob[4];                                 /* FX knobs, -100..100: a small bar for each one in use */
    int title;                                   /* the title logo is up ... */
    unsigned title_ms;                           /* ... for this long */
    int title_out_ms;                            /* -1, or time since the player started */
};
struct bb_view_timing { unsigned render_ms, transfer_ms, max_step_ms, bands; };

/* Start building the terrain from the pack's anchors (a hill on each, the
 * named ones tallest); bb_view_build finishes it. Call after binding a pack. */
void bb_view_init(const struct bb_pack *pack);
/* Build the terrain for up to budget_ms; returns percent done (100 = ready). */
int bb_view_build(unsigned budget_ms);
/* Terrain height under a map position, in map units (for tilt and speed). */
float bb_view_height(float x, float y);
/* Draw a frame: the picture on the first call, then screen bands within a
 * time budget per call; returns 1 when a frame has been sent, with its
 * timing (t may be NULL). The view is read when a frame starts. */
int bb_view_step(const struct bb_view *v, struct bb_view_timing *t);
/* Wait for the view's last screen DMA: call before other screen drawing. */
void bb_view_idle(void);
/* The text screen draws over the view: forget what the view drew. */
void bb_view_reset(void);
enum { BB_VIEW_THEMES = 5 };

#endif
