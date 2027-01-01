/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA in a browser: the firmware's own controls, view and engine, with
 * the FM-1 around them made of memory. web/build.sh compiles it to WebAssembly;
 * docs/play/ is the page. The page writes the beats to hr_flash, calls hr_start,
 * then hr_run for every 128 samples; the panel ticks by itself in between. */
#include "../app/bb_view.c"
#undef fb
#undef band
#include "../app/bb_pack.c"
#include "../app/bb_engine.c"
#include "../app/bb_fx.c"
#include "../app/bb_font.c"
#include "../app/bb_spots.c"
#define wrap ui_wrap
#define rnd ui_rnd
#include "../app/bb_ui.c"
#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define EXPORT
#endif

enum { PANEL_TICK = 31 * FM1_SAMPLE_RATE / 1000 };     /* output samples between panel ticks, as on the FM-1 */
static uint8_t flash[536576];
static uint16_t screen[240 * 240], shown[240 * 240];
static float sound[FM1_BLOCK_FRAMES];
static uint32_t buttons, keys, tapped_buttons, tapped_keys, lights[2];
static int turned[7];
static uint64_t played;
static uint32_t due, ticks, frames, saves;
static int32_t state[16];

uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t o, size_t b) { return o + b <= sizeof flash ? flash + o : NULL; }
int fm1_flash_read(uint32_t o, void *d, size_t n) { memcpy(d, flash + o, n); return 0; }
int fm1_flash_erase(uint32_t o) { memset(flash + o, 0xff, FM1_FLASH_SECTOR_BYTES); ++saves; return 0; }
int fm1_flash_write(uint32_t o, const void *d, size_t n)
{
    const uint8_t *p = d;
    for (size_t i = 0; i < n; ++i) if (p[i] & ~flash[o + i]) return FM1_FLASH_NEEDS_ERASE;
    memcpy(flash + o, d, n); ++saves;
    return 0;
}
uint32_t fm1_millis(void) { return 1000U + (uint32_t)(played * 1000U / FM1_SAMPLE_RATE); }
int fm1_screen_blit(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *p, size_t n)
{
    (void)n;
    for (unsigned j = 0; j < h; ++j) memcpy(screen + (y + j) * 240 + x, p + j * w, w * 2);
    return 0;
}
int fm1_screen_submit(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t *p, size_t n) { return fm1_screen_blit(x, y, w, h, p, n); }
int fm1_screen_pending(void) { return 0; }
void fm1_screen_init(void) {}
void fm1_screen_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t c) { for (unsigned j = y; j < y + h; ++j) for (unsigned i = x; i < x + w; ++i) screen[j * 240 + i] = c; }
void fm1_controls_init(void) {}
void fm1_controls_read(struct fm1_controls *c)
{
    memset(c, 0, sizeof *c);
    c->buttons = buttons | tapped_buttons; c->keys = keys | tapped_keys;      /* a tap shorter than a tick still counts */
    tapped_buttons = tapped_keys = 0;
    for (unsigned k = 0; k < 7; ++k) { c->encoders[k] = (int16_t)turned[k]; turned[k] = 0; }
}
void fm1_led_set(unsigned k, int on) { if (on) lights[k / 32] |= 1U << (k % 32); else lights[k / 32] &= ~(1U << (k % 32)); }
int bb_upload_poll(unsigned *p) { *p = 0; return BB_UPLOAD_IDLE; }
int groove_master_update(unsigned v) { (void)v; return 0; }

EXPORT uint8_t *hr_flash(void) { return flash; }
EXPORT uint32_t hr_flash_size(void) { return sizeof flash; }
EXPORT uint16_t *hr_screen(void) { return shown; }
EXPORT float *hr_sound(void) { return sound; }
/* seed: any number, for the place it starts at. */
EXPORT void hr_start(uint32_t seed)
{
    groove_screen_init();
    ui.rng = seed | 1U;
    if (ui.have_pack) { jump_to(any_named()); ui.heading = (float)(rnd() % 360U); }     /* PLAY may come before the logo has shuffled */
    ui.ready_ms = (fm1_millis() - RESET_MS) | 1U;            /* nobody holds SAVE at power-on here: it must not clear the spots */
}
EXPORT void hr_hold(uint32_t b, uint32_t k) { tapped_buttons |= b & ~buttons; tapped_keys |= k & ~keys; buttons = b; keys = k; }
EXPORT void hr_turn(unsigned knob, int detents) { if (knob < 7) turned[knob] += detents; }
/* One block of sound into hr_sound. Returns how many pictures there have been. */
EXPORT uint32_t hr_run(void)
{
    static int32_t out[FM1_BLOCK_WORDS];
    if (played >= due) {
        due += PANEL_TICK;
        groove_screen_control();
        if (ticks++ & 1U) { memcpy(shown, screen, sizeof shown); ++frames; }   /* about 16 a second, like the FM-1 */
    }
    bb_render(out, FM1_BLOCK_FRAMES);
    for (unsigned i = 0; i < FM1_BLOCK_FRAMES; ++i) sound[i] = (float)out[2 * i] / 8388608.0f;
    played += FM1_BLOCK_FRAMES;
    return frames;
}
/* What the page shows round the screen: see docs/play/core.js. */
EXPORT int32_t *hr_state(void)
{
    for (unsigned k = 0; k < BB_KNOBS; ++k) state[k] = ui.fx_amount[k];
    state[4] = (int32_t)ui.bpm; state[5] = (int32_t)ui.blend; state[6] = (int32_t)ui.theme; state[7] = ui.playing;
    state[8] = (int32_t)lights[0]; state[9] = (int32_t)lights[1]; state[10] = (int32_t)saves; state[11] = ui.started;
    return state;
}
