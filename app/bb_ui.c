/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA panel and screen. Replaces the groovebox UI (screen.c): the
 * library calls groove_screen_init once and groove_screen_control on every
 * control tick.
 *
 * Drive the tank over the breakbeats; you hear the hill you are on:
 *   OCT- / OCT+ steer, GLO drives, REC reverses (let go to stop),
 *   KNOB1..4 an effect each side of centre, EDIT centres them all,
 *   PRESETS tempo (a MIDI clock takes over: it also starts and stops), ALGORITHM blend with the neighbours, SELECT colour,
 *   PLAY starts, and stops back at the title, HOME a random beat,
 *   white keys: 16 FX while held (the last pressed wins),
 *   FX button: a random one while held,
 *   black keys: jump to one of 11 spots, mid-bar and in time,
 *   SAVE, then a black key: save where you are there (SAVE again: never mind).
 *   Holding SAVE while switching on puts the original 11 back.
 * The screen is the 3D view with line drawings that act out the FX; plain text only while
 * the beats are missing or being uploaded. */
#include "bb.h"
#include "bb_fx.h"
#include "bb_spots.h"
#include "bb_view.h"
#include "instrument.h"
#include "fm1_engine_control.h"
#include <string.h>

enum { OCT_DOWN, OCT_UP, FX, SCL, ENV, LFO, EDIT, GLO, HOME, SAVE, ARP, SEQ, PLAY, REC };
#define BUTTON(b) (1U << (b))
enum { KNOB_SELECT = 0, KNOB_ALGORITHM = 1, KNOB1 = 2, KNOB2 = 3, KNOB3 = 4, KNOB4 = 5, KNOB_PRESETS = 6 };
enum { BACK = 0x0000, GREEN = 0x678f, AMBER = 0xfd20 };
enum { ROWS = 15, ROW_H = 16,  FM1_NENC_BB = 7 };
static const float MAX_SPEED = 7.0f, BACK_SHARE = 0.5f;   /* map units per second; share of it backwards */
static const float TURN = 105.0f;                      /* degrees per second */
#define STEER_LEFT BUTTON(OCT_DOWN)
#define STEER_RIGHT BUTTON(OCT_UP)
#define GAS BUTTON(GLO)
#define BACKWARD BUTTON(REC)
enum { RESET_MS = 700 };                         /* SAVE down this soon after start-up: held since power-on */
enum { SELECT_MS = 10000 };                      /* how long SAVE waits for a slot */
enum { KNOB_DEAD = 10, ROLL_DEAD = 2, KNOB_REST_MS = 350 };     /* the knobs' stop at centre: width each side (ROLL is there at once), and pause */

/* Keys of the F3..G5 strip (bits 0..26): 16 white (presets), 11 black (spots); also MIDI notes. */
#define white_keys bb_white_keys
#define black_keys bb_black_keys
_Static_assert(BB_PRESETS == BB_WHITE_KEYS && BB_SPOTS == BB_BLACK_KEYS, "one key each");

static struct bb_pack pack;
/* A word on its way in, up, or on its way out. */
struct word { const char *text; enum bb_sign sign; int amount; uint32_t start, until; };
static struct {
    int have_pack, playing, rebind, started;     /* started: past the title */
    int placed;                                  /* the first place is settled: see controls */
    int closing;                                 /* the title is coming back, since title_ms */
    float x, y, heading, speed, turn;            /* heading in degrees, 0 = north; speed and turn -1..1 */
    unsigned bpm, blend;
    uint32_t last_ms, prev_buttons, prev_keys, prev_leds, rng, title_ms, start_ms, ready_ms;
    uint32_t turned_ms[FM1_NENC_BB], centred_ms[BB_KNOBS];
    unsigned synced;                             /* the MIDI clock's tempo, 0: none */
    unsigned moves, spot_turn;                   /* spots played by MIDI notes so far; the next spot to prepare */
    int jumped;                                  /* moved in one go: the sound follows at once */
    int spot_count, preset, random_preset, shown_preset;
    int drew_3d, frame_done;                     /* the 3D view drew last (the text cache is stale) */
    unsigned theme;
    float pitch, roll;
    float spacing;                               /* map units per beat */
    int fx_amount[BB_KNOBS], fx_turn[BB_KNOBS];  /* -100..100; how far the knob is, the dead zone included */
    struct bb_spot spots[BB_SPOTS];
    int saving;                                  /* SAVE pressed: the next black key is the slot ... */
    uint32_t saving_ms;                          /* ... since then */
    char shown[ROWS][21];
    uint16_t shown_color[ROWS];
    struct word word, place;
    int near;                                    /* the named beat last announced, or -1 */
    char tempo[8], name[13];
} ui;

/* ── Text (the stock 5x7 font, bb_font.c, at scale 2) ─────────────────────── */
#define band bb_band                              /* ROW_H rows, shared with the 3D view */
_Static_assert(ROW_H == BB_BAND_ROWS, "text rows use the shared band");

/* Draw one 16-pixel row of up to 20 characters, only when it changed. */
static void row(unsigned r, const char *text, uint16_t color)
{
    if (r >= ROWS) return;
    char padded[21];
    unsigned n = 0;
    for (; text[n] && n < 20; ++n) padded[n] = text[n];
    for (; n < 20; ++n) padded[n] = ' ';
    padded[20] = 0;
    if (!memcmp(ui.shown[r], padded, 21) && ui.shown_color[r] == color) return;
    memcpy(ui.shown[r], padded, 21);
    ui.shown_color[r] = color;
    for (unsigned i = 0; i < FM1_SCREEN_WIDTH * ROW_H; ++i) band[i] = BACK;
    for (unsigned c = 0; c < 20; ++c) {
        const uint8_t *g = bb_glyph(padded[c]);
        for (unsigned col = 0; col < 5; ++col)
            for (unsigned bit = 0; bit < 7; ++bit)
                if (g[col] >> bit & 1U)
                    for (unsigned dy = 0; dy < 2; ++dy)
                        for (unsigned dx = 0; dx < 2; ++dx)
                            band[(1 + bit * 2 + dy) * FM1_SCREEN_WIDTH + c * 12 + col * 2 + dx] = color;
    }
    (void)fm1_screen_blit(0, r * ROW_H, FM1_SCREEN_WIDTH, ROW_H, band, FM1_SCREEN_WIDTH * ROW_H);
}

/* Small formatting without printf. */
static char *put(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *put_int(char *p, int v)
{
    char tmp[12];
    unsigned n = 0, u = v < 0 ? (unsigned)-v : (unsigned)v;
    if (v < 0) *p++ = '-';
    do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n) *p++ = tmp[--n];
    *p = 0;
    return p;
}
/* ── Map ─────────────────────────────────────────────────────────────── */
static float wrap(float v, float lo, float hi)
{
    float w = hi - lo;
    while (v < lo) v += w;
    while (v >= hi) v -= w;
    return v;
}
static float wrap_dist(float d, float span)
{
    if (d < 0) d = -d;
    while (d > span) d -= span;
    return d > span - d ? span - d : d;
}
static float bound(unsigned i) { return pack.bounds[i] / 10.0f; }
/* Square root and sine/cosine without libm (not linked into the firmware). */
static float fsqrt(float v)
{
    if (v <= 0) return 0;
    union { float f; uint32_t u; } x = {v};
    x.u = 0x1fbd1df5U + (x.u >> 1);             /* first guess, then Newton */
    x.f = 0.5f * (x.f + v / x.f);
    x.f = 0.5f * (x.f + v / x.f);
    return 0.5f * (x.f + v / x.f);
}
static void sin_cos_deg(float deg, float *s, float *c)
{
    float a = wrap(deg, -180, 180) * 0.017453293f, a2 = a * a;
    *s = a * (1 - a2 / 6 * (1 - a2 / 20 * (1 - a2 / 42 * (1 - a2 / 72 * (1 - a2 / 110)))));
    *c = 1 - a2 / 2 * (1 - a2 / 12 * (1 - a2 / 30 * (1 - a2 / 56 * (1 - a2 / 90 * (1 - a2 / 132)))));
}
static float dist_from(float x, float y, unsigned i)
{
    float ax, ay;
    bb_anchor(&pack, i, &ax, &ay, NULL);
    float dx = wrap_dist(x - ax, bound(1) - bound(0)), dy = wrap_dist(y - ay, bound(3) - bound(2));
    return fsqrt(dx * dx + dy * dy);
}
static float dist(unsigned i) { return dist_from(ui.x, ui.y, i); }
static unsigned rnd(void)
{
    uint32_t r = ui.rng ? ui.rng : 0x9e3779b9U;
    r ^= r << 13; r ^= r >> 17; r ^= r << 5;
    return ui.rng = r;
}
/* The beats nearest a place, and how much of each to mix there. */
static unsigned mix_at(float x, float y, uint16_t ids[BB_MIX], uint32_t w[BB_MIX])
{
    float d[BB_MIX];
    unsigned n = 0;
    for (unsigned i = 0; i < pack.count; ++i) {
        float di = dist_from(x, y, i);
        unsigned k = n < BB_MIX ? n++ : BB_MIX;
        if (k == BB_MIX) { if (di >= d[BB_MIX - 1]) continue; k = BB_MIX - 1; }
        while (k > 0 && d[k - 1] > di) { d[k] = d[k - 1]; ids[k] = ids[k - 1]; --k; }
        d[k] = di; ids[k] = (uint16_t)i;
    }
    float width = ui.blend / 100.0f * 2.2f * ui.spacing, total = 0, f[BB_MIX];   /* blend 100: ~2 beats deep */
    for (unsigned k = 0; k < n; ++k) {
        float t = width > 0.01f ? 1.0f - (d[k] - d[0]) / width : (k ? 0.0f : 1.0f);
        f[k] = t > 0 ? t * t : 0;
        total += f[k];
    }
    for (unsigned k = 0; k < n; ++k) w[k] = (uint32_t)(f[k] / total * 65536.0f);
    return n;
}
static void post_weights(void)
{
    uint16_t ids[BB_MIX];
    uint32_t w[BB_MIX];
    unsigned n = mix_at(ui.x, ui.y, ids, w);
    bb_engine_weights(ids, w, n, ui.moves);
    /* and one spot's, in turn: a black MIDI note plays it without waiting for us */
    unsigned i = ui.spot_turn = (ui.spot_turn + 1U) % BB_SPOTS;
    n = (int)i < ui.spot_count ? mix_at(ui.spots[i].x / 10.0f, ui.spots[i].y / 10.0f, ids, w) : 0;
    bb_engine_spot(i, ids, w, n);
}
static void jump_to(unsigned anchor)
{
    bb_anchor(&pack, anchor, &ui.x, &ui.y, NULL);
}
static unsigned any_named(void)                 /* a random beat with a name (if none has one, any) */
{
    unsigned named = 0, at = rnd() % pack.count;
    for (unsigned i = 0; i < pack.count; ++i) {
        char name[13];
        float x, y;
        bb_anchor(&pack, i, &x, &y, name);
        if (name[0] && rnd() % ++named == 0) at = i;
    }
    return at;
}
static void jump_to_spot(const struct bb_spot *p)
{
    ui.x = wrap(p->x / 10.0f, bound(0), bound(1));
    ui.y = wrap(p->y / 10.0f, bound(2), bound(3));
    ui.heading = wrap(p->heading / 10.0f, 0, 360);
}

/* ── Signs ────────────────────────────────────────────────────────────── */
/* The drawing for each white key's FX and each knob FX, and how far it goes. */
static const struct { uint8_t sign, amount; } preset_signs[BB_PRESETS] = {
    {BB_SIGN_BRAKE, 0}, {BB_SIGN_STUTTER4, 0}, {BB_SIGN_STUTTER3, 0}, {BB_SIGN_STUTTER8, 0},
    {BB_SIGN_FALL, 0}, {BB_SIGN_RISE, 0}, {BB_SIGN_GATE, 0}, {BB_SIGN_CLOSE, 0}, {BB_SIGN_OPEN, 0}, {BB_SIGN_MANGLE, 100},
    {BB_SIGN_FLANGE, 25}, {BB_SIGN_FLANGE, 100}, {BB_SIGN_STRETCH, 40}, {BB_SIGN_CRUSH, 0}, {BB_SIGN_ECHO, 0}, {BB_SIGN_REVERSE, 0}};
static const uint8_t knob_signs[BB_KNOB_FX] = {
    BB_SIGN_FLANGE, BB_SIGN_LOPASS, BB_SIGN_HIPASS, BB_SIGN_STRETCH, BB_SIGN_MANGLE, BB_SIGN_ROLL, BB_SIGN_SIREN_SLOW, BB_SIGN_SIREN_FAST};

/* Put a word or drawing up, or keep it up if it is there already, for hold ms
 * more (and long enough to see if it was only just put up). */
static void show(struct word *w, const char *text, enum bb_sign sign, int amount, uint32_t now, uint32_t hold)
{
    if (!w->text || w->sign != sign || (sign == BB_SIGN_TEXT && w->text != text) || (int32_t)(now - w->until) >= 0) { w->start = now; w->until = now + 450U; }
    w->text = text; w->sign = sign; w->amount = amount;
    if ((int32_t)(now + hold - w->until) > 0) w->until = now + hold;
}
static void sign(enum bb_sign s, int amount, uint32_t now, uint32_t hold) { show(&ui.word, "", s, amount, now, hold); }
static struct bb_word word_now(struct word *w, uint32_t now)
{
    struct bb_word out = {w->text, w->sign, now - w->start, -1, w->amount};
    if (w->text && (int32_t)(now - w->until) >= 0) {
        out.out_ms = (int)(now - w->until);
        if (out.out_ms >= BB_WORD_OUT_MS) out.text = w->text = NULL;
    }
    return out;
}

static void lights_out(void)
{
    for (unsigned key = 0; key < 41; ++key) fm1_led_set(key, 0);
    ui.prev_leds = 0;
}
/* The original spots: the named beats, a tour of the landmarks. */
static void factory_spots(void)
{
    char name[13];
    float x, y;
    ui.spot_count = 0;
    for (unsigned i = 0; i < pack.count && ui.spot_count < BB_SPOTS; ++i) {
        bb_anchor(&pack, i, &x, &y, name);
        if (!name[0]) continue;
        struct bb_spot spot = {(int16_t)(x * 10), (int16_t)(y * 10), 450};
        ui.spots[ui.spot_count++] = spot;
    }
}
static void bind_pack(void)
{
    ui.have_pack = !bb_pack_bind(&pack);
    bb_engine_bind(ui.have_pack ? &pack : NULL);
    ui.spacing = ui.have_pack ? bb_pack_spacing(&pack) : 1.0f;
    ui.playing = ui.started = ui.closing = ui.placed = 0;    /* back to the title */
    ui.ready_ms = 0;
    ui.spot_count = 0;
    ui.near = -1;
    ui.word.text = ui.place.text = NULL;
    ui.saving = 0;
    if (!ui.have_pack) return;
    factory_spots();
    ui.x = (bound(0) + bound(1)) / 2;
    ui.y = (bound(2) + bound(3)) / 2;
    bb_spots_load(&pack, ui.spots);
    if (ui.spot_count) jump_to_spot(&ui.spots[0]);
    bb_view_reset();                             /* drop any half-drawn frame first */
    bb_view_init(&pack);
}
void bb_ui_pack_changed(void) { ui.rebind = 1; }

void groove_screen_init(void)
{
    memset(&ui, 0, sizeof ui);
    memset(ui.shown, 0, sizeof ui.shown);
    ui.bpm = 160; ui.blend = 25; ui.heading = 45; ui.near = -1;
    ui.preset = ui.shown_preset = -1;
    ui.rng = fm1_millis() | 1U;
    unsigned spot;
    ui.moves = bb_engine_moves(&spot);               /* only notes from now on move the tank */
    bb_fx_init();
    fm1_controls_init();
    lights_out();
    fm1_screen_init();
    fm1_screen_fill(0, 0, FM1_SCREEN_WIDTH, FM1_SCREEN_HEIGHT, BACK);
    row(6, "    HEAVY ROLLA", GREEN);                 /* at once: the screen is never blank */
    bind_pack();
    bb_engine_tempo(ui.bpm);
    ui.last_ms = fm1_millis();
}

/* Knob acceleration: detents multiplied by 1, 2 or 4 depending on how fast
 * the knob turns (time since its previous detent, and detents this tick). */
static int accel(unsigned knob, int detents, uint32_t now)
{
    if (!detents) return 0;
    uint32_t gap = now - ui.turned_ms[knob];
    ui.turned_ms[knob] = now;
    int n = detents < 0 ? -detents : detents, mul = 1;
    if (n >= 3 || gap < 30U) mul = 4;
    else if (n == 2 || gap < 80U) mul = 2;
    return detents * mul;
}

enum { KNOB_SIREN = 3 };                         /* KNOB4: it plays on its own at the title too */
static int dead(unsigned k, int right) { return bb_knob_pairs[k][right] == BB_KNOB_ROLL ? ROLL_DEAD : KNOB_DEAD; }
/* One FX knob. Coming back to centre it rests there, off, and it takes a
 * little more turning to start the effect on the other side. */
static void fx_knob(unsigned k, int detents, uint32_t now)
{
    if (!detents) return;
    int by = 2 * accel(KNOB1 + k, detents, now), was = ui.fx_turn[k], to = was + by, left = dead(k, 0), right = dead(k, 1);
    if (now - ui.centred_ms[k] < KNOB_REST_MS) return;
    if ((was > right && to <= right) || (was < -left && to >= -left)) { to = 0; ui.centred_ms[k] = now; }
    ui.fx_turn[k] = to = to < -100 - left ? -100 - left : to > 100 + right ? 100 + right : to;
    int a = ui.fx_amount[k] = to > right ? to - right : to < -left ? to + left : 0;
    sign(a ? knob_signs[bb_knob_pairs[k][a > 0]] : BB_SIGN_OFF, a < 0 ? -a : a, now, 900U);
}

static void knobs_off(uint32_t now)
{
    memset(ui.fx_amount, 0, sizeof ui.fx_amount);
    memset(ui.fx_turn, 0, sizeof ui.fx_turn);
    sign(BB_SIGN_OFF, 0, now, 700U);
}

static float approach(float v, float to, float step) { return v < to ? (v + step > to ? to : v + step) : (v - step < to ? to : v - step); }

/* Move the tank: it tilts with the ground, uphill slows it, downhill speeds it up. */
static void drive(float gas, float steer, float dt)
{
    ui.turn = approach(ui.turn, steer, dt * (steer != 0 ? 5.0f : 12.0f));
    ui.speed = approach(ui.speed, gas, dt * (gas != 0 ? 3.0f : 5.0f));
    ui.heading = wrap(ui.heading + ui.turn * TURN * dt, 0, 360);
    float sn, co;
    sin_cos_deg(ui.heading, &sn, &co);
    float ahead = bb_view_height(ui.x + sn * 1.5f, ui.y + co * 1.5f), back = bb_view_height(ui.x - sn * 1.5f, ui.y - co * 1.5f);
    float left = bb_view_height(ui.x - co * 1.1f, ui.y + sn * 1.1f), right = bb_view_height(ui.x + co * 1.1f, ui.y - sn * 1.1f);
    float pitch = (ahead - back) / 3.0f, roll = (right - left) / 2.2f;
    pitch = pitch / (1 + 0.28f * pitch * pitch);                /* ~atan */
    roll = roll / (1 + 0.28f * roll * roll);
    float k = dt * 8 > 1 ? 1 : dt * 8;
    ui.pitch += (pitch - ui.pitch) * k;
    ui.roll += (roll - ui.roll) * k;
    float slope = (bb_view_height(ui.x + sn * 0.5f, ui.y + co * 0.5f) - bb_view_height(ui.x, ui.y)) / 0.5f;
    float pull = 1 - 0.8f * (ui.speed < 0 ? -slope : slope);
    float move = ui.speed * MAX_SPEED * (pull < 0.3f ? 0.3f : pull > 1.8f ? 1.8f : pull) * dt;
    ui.x = wrap(ui.x + sn * move, bound(0), bound(1));
    ui.y = wrap(ui.y + co * move, bound(2), bound(3));
}

static void start(uint32_t now)
{
    ui.playing = ui.started = ui.placed = 1; ui.closing = 0;
    ui.start_ms = now;
    bb_engine_play(1);
}
/* Back to the title; the tank waits where it is, with its FX as they are. */
static void stop(uint32_t now)
{
    ui.playing = ui.started = 0; ui.closing = 1;
    ui.title_ms = now;
    ui.speed = ui.turn = 0;
    ui.saving = 0; ui.preset = ui.shown_preset = ui.near = -1;
    ui.word.text = ui.place.text = NULL;
    bb_engine_play(0);
    bb_midi_release();
    lights_out();
}

/* A black MIDI note has already changed the sound: bring the tank there. */
static void follow_notes(uint32_t now)
{
    unsigned spot, moves = bb_engine_moves(&spot);
    if (moves != ui.moves && (int)spot < ui.spot_count) {
        jump_to_spot(&ui.spots[spot]);
        ui.placed = 1;
        ui.near = -1;
        if (ui.started) sign(BB_SIGN_WARP, 0, now, 400U);
    }
    ui.moves = moves;
    for (unsigned k = 0; k < BB_KNOBS; ++k) {    /* controllers turn the FX knobs: 64, or next to it, is off */
        int v = bb_midi_cc(k);
        if (v < 0) continue;
        int a = v < 62 ? (v - 62) * 100 / 62 : v > 66 ? (v - 66) * 100 / 61 : 0;
        if (a == ui.fx_amount[k]) continue;
        ui.fx_amount[k] = a;
        ui.fx_turn[k] = a > 0 ? a + dead(k, 1) : a < 0 ? a - dead(k, 0) : 0;
        if (ui.started || k == KNOB_SIREN) sign(a ? knob_signs[bb_knob_pairs[k][a > 0]] : BB_SIGN_OFF, a < 0 ? -a : a, now, 600U);
    }
    int blend = bb_midi_cc(BB_KNOBS);
    if (blend >= 0) {
        ui.blend = (unsigned)blend * 100U / 127U;
        if (ui.started) sign(BB_SIGN_BLEND, (int)ui.blend, now, 600U);
    }
}

/* A MIDI clock sets the tempo, and may have started or stopped the engine. */
static void follow_clock(uint32_t now)
{
    unsigned bpm = bb_sync_bpm();
    if (bpm && !ui.synced) show(&ui.word, "SYNC", BB_SIGN_TEXT, 0, now, 900U);
    if (bpm) ui.bpm = bpm < 40 ? 40 : bpm > 295 ? 295 : bpm;
    ui.synced = bpm;
    int on = bb_engine_playing();
    if (on && !ui.playing) start(now);
    else if (!on && ui.playing) stop(now);
}

/* Announce a named beat once when the tank reaches it. */
static void arrive(uint32_t now)
{
    int at = -1;
    float best = 1e9f;
    for (unsigned i = 0; i < pack.count; ++i) {
        float x, y, d;
        char name[13];
        bb_anchor(&pack, i, &x, &y, name);
        if (name[0] && (d = dist(i)) < best) { best = d; at = (int)i; }
    }
    if (best > 0.7f * ui.spacing) { if (best > 0.9f * ui.spacing) ui.near = -1; return; }
    if (at == ui.near) return;
    ui.near = at;
    float x, y;
    bb_anchor(&pack, (unsigned)at, &x, &y, ui.name);
    ui.place.text = NULL;                        /* the same buffer: slam in again */
    show(&ui.place, ui.name, BB_SIGN_TEXT, 0, now, 2200U);
}

static void controls(uint32_t now, float dt)
{
    struct fm1_controls c;
    fm1_controls_read(&c);
    /* The physical MASTER knob sets the output level in the library; without
     * this call the level stays 0 and the output is silent. */
    (void)groove_master_update(c.knob);
    uint32_t pressed = c.buttons & ~ui.prev_buttons, keys = c.keys & ~ui.prev_keys, changed = c.keys ^ ui.prev_keys;
    ui.prev_buttons = c.buttons; ui.prev_keys = c.keys;

    if (c.encoders[KNOB_SELECT]) ui.theme = (ui.theme + (c.encoders[KNOB_SELECT] > 0 ? 1U : BB_VIEW_THEMES - 1U)) % BB_VIEW_THEMES;
    if (!ui.started) {                           /* the title, until PLAY (or anything) */
        if (!ui.ready_ms) ui.ready_ms = now | 1U;
        if ((pressed & BUTTON(SAVE)) && (int32_t)(now - ui.ready_ms) < RESET_MS) {
            factory_spots();
            bb_spots_clear();
            show(&ui.word, "SLOTS RESET", BB_SIGN_TEXT, 0, now, 2500U);
            return;
        }
        fx_knob(KNOB_SIREN, c.encoders[KNOB4], now);
        if ((pressed & BUTTON(EDIT)) && ui.fx_amount[KNOB_SIREN]) { knobs_off(now); pressed &= ~BUTTON(EDIT); }
        bb_fx_set(ui.fx_amount, -1, ui.bpm);
        if (!(pressed | keys)) {
            /* The first time, start on any of the named beats, facing any way. They take turns at random
             * behind the logo, so it is when PLAY comes that picks one; the engine already knows it. The last
             * bits of the volume and battery readings flicker, and make every power-on another order. */
            ui.rng += c.knob + ((uint32_t)c.battery << 10);
            if (!ui.placed) { jump_to(any_named()); ui.heading = (float)(rnd() % 360U); }
            return;
        }
        start(now);
        pressed &= ~BUTTON(PLAY);
    }
    if (pressed & BUTTON(PLAY)) { stop(now); return; }

    if (c.encoders[KNOB_PRESETS] && ui.synced) show(&ui.word, "SYNC", BB_SIGN_TEXT, 0, now, 900U);
    else if (c.encoders[KNOB_PRESETS]) {
        int bpm = (int)ui.bpm + accel(KNOB_PRESETS, c.encoders[KNOB_PRESETS], now);
        ui.bpm = (unsigned)(bpm < 60 ? 60 : bpm > 240 ? 240 : bpm);
        bb_engine_tempo(ui.bpm);
        put_int(ui.tempo, (int)ui.bpm);
        show(&ui.word, ui.tempo, BB_SIGN_TEXT, 0, now, 900U);
    }
    if (c.encoders[KNOB_ALGORITHM]) {
        int b = (int)ui.blend + 2 * accel(KNOB_ALGORITHM, c.encoders[KNOB_ALGORITHM], now);
        ui.blend = (unsigned)(b < 0 ? 0 : b > 100 ? 100 : b);
        sign(BB_SIGN_BLEND, (int)ui.blend, now, 900U);
    }
    for (unsigned k = 0; k < BB_KNOBS; ++k) fx_knob(k, c.encoders[KNOB1 + k], now);
    if (pressed & BUTTON(EDIT)) knobs_off(now);

    /* Presets: the last white key pressed, while held; the FX button holds a random one. */
    for (unsigned i = 0; i < BB_PRESETS; ++i)
        if (keys >> white_keys[i] & 1U) ui.preset = (int)i;
    if (ui.preset >= 0 && !(c.keys >> white_keys[ui.preset] & 1U)) {
        ui.preset = -1;
        for (unsigned i = 0; i < BB_PRESETS; ++i)
            if (c.keys >> white_keys[i] & 1U) ui.preset = (int)i;
    }
    if (pressed & BUTTON(FX)) ui.random_preset = (int)(rnd() % BB_PRESETS);
    int preset = ui.preset >= 0 ? ui.preset : (c.buttons & BUTTON(FX)) ? ui.random_preset : -1;
    int panel_preset = preset;
    if (bb_fx_midi_held() >= 0) preset = bb_fx_midi_held();          /* heard already: just show it */
    if (preset != ui.shown_preset) { ui.shown_preset = preset; if (preset >= 0) ui.word.text = NULL; }   /* slam in anew */
    if (preset >= 0) sign(preset_signs[preset].sign, preset_signs[preset].amount, now, 60U);
    bb_fx_set(ui.fx_amount, panel_preset, ui.bpm);

    if (pressed & BUTTON(HOME)) {
        jump_to(rnd() % pack.count);
        ui.jumped = 1;
        sign(BB_SIGN_WARP, 0, now, 700U);
    }
    /* SAVE, then a black key, saves this place there. A black key alone jumps. */
    static const char select_slot[] = "SELECT SLOT";
    int was_saving = ui.saving;
    if (pressed & BUTTON(SAVE)) { ui.saving = !ui.saving; ui.saving_ms = now; }
    if (ui.saving && now - ui.saving_ms > SELECT_MS) ui.saving = 0;
    for (unsigned i = 0; i < BB_SPOTS; ++i) {
        if (!(keys >> black_keys[i] & 1U)) continue;
        if (ui.saving) {
            struct bb_spot here = {(int16_t)(ui.x * 10), (int16_t)(ui.y * 10), (int16_t)(ui.heading * 10)};
            ui.saving = 0;
            ui.spots[i] = here;
            if ((int)i >= ui.spot_count) ui.spot_count = (int)i + 1;
            sign(bb_spots_save(&pack, ui.spots) ? BB_SIGN_OFF : BB_SIGN_SAVE, 0, now, 1000U);
        } else if ((int)i < ui.spot_count) {
            jump_to_spot(&ui.spots[i]);
            ui.near = -1;
            ui.jumped = 1;
            sign(BB_SIGN_WARP, 0, now, 400U);
        }
    }
    if (ui.saving && (!ui.word.text || ui.word.text == select_slot)) show(&ui.word, select_slot, BB_SIGN_TEXT, 0, now, 100U);
    /* Lights: the keys and buttons in use, PLAY while playing, SAVE and the slots while choosing one. */
    uint32_t slot_keys = 0;
    for (unsigned i = 0; i < BB_SPOTS; ++i) slot_keys |= 1U << black_keys[i];
    for (unsigned k = 0; k < 27; ++k)
        if ((changed >> k & 1U) || was_saving != ui.saving) fm1_led_set(14 + k, ((c.keys >> k & 1U) || (ui.saving && slot_keys >> k & 1U)) != 0);
    uint32_t leds = (c.buttons & (STEER_LEFT | STEER_RIGHT | GAS | BACKWARD | BUTTON(FX) | BUTTON(HOME) | BUTTON(EDIT)))
                  | (ui.playing ? BUTTON(PLAY) : 0) | (ui.saving ? BUTTON(SAVE) : 0);
    for (unsigned b = 0; b < 14; ++b)
        if ((leds ^ ui.prev_leds) >> b & 1U) fm1_led_set(b, leds >> b & 1U);
    ui.prev_leds = leds;

    drive(c.buttons & GAS ? 1.0f : c.buttons & BACKWARD ? -BACK_SHARE : 0.0f,
          (c.buttons & STEER_RIGHT ? 1.0f : 0.0f) - (c.buttons & STEER_LEFT ? 1.0f : 0.0f), dt);
    if (now - ui.start_ms > BB_TITLE_OUT_MS) arrive(now);
}

/* Switching from the 3D view to text: clear the screen and the row cache. */
static void text_mode(void)
{
    bb_view_idle();                              /* the view's last band may still be on the wire */
    if (!ui.drew_3d) return;
    ui.drew_3d = 0;
    memset(ui.shown, 0, sizeof ui.shown);
    fm1_screen_fill(0, 0, FM1_SCREEN_WIDTH, FM1_SCREEN_HEIGHT, BACK);
}

/* The 3D view: a frame is drawn over a few ticks (bb_view_step). */
static void draw3d(uint32_t now)
{
    static struct bb_view v;
    if (!ui.drew_3d) bb_view_reset();               /* text drew over it: redraw every band */
    if (!ui.drew_3d || ui.frame_done) {
        ui.frame_done = 0;
        v.x = ui.x; v.y = ui.y; v.heading = ui.heading; v.pitch = ui.pitch; v.roll = ui.roll; v.theme = ui.theme;
        v.word = word_now(&ui.word, now);
        v.place = word_now(&ui.place, now);
        if (v.word.text) v.place.text = NULL;            /* one thing at a time up there */
        for (unsigned k = 0; k < BB_KNOBS; ++k) v.knob[k] = ui.fx_amount[k];
        uint32_t since = now - (ui.started ? ui.start_ms : ui.title_ms);
        if (since > BB_TITLE_OUT_MS) { since = BB_TITLE_OUT_MS; ui.closing = 0; }
        /* The rows part when you start, and close again when you stop. */
        v.title_out_ms = ui.started ? (int)since : ui.closing ? (int)(BB_TITLE_OUT_MS - since) : -1;
        v.title = v.title_out_ms < BB_TITLE_OUT_MS;
        v.title_ms = now - ui.title_ms;
    }
    if (bb_view_step(&v, NULL)) ui.frame_done = 1;
    ui.drew_3d = 1;
}

/* Plain text while there are no beats to drive over. */
static void draw_empty(int upload, unsigned percent)
{
    char t[24], *p = put(t, "     LOADING ");
    text_mode();
    row(2, "    HEAVY ROLLA", GREEN);
    if (upload == BB_UPLOAD_RUNNING) {
        p = put_int(p, (int)percent); put(p, "%");
        row(6, t, AMBER);
        for (unsigned r = 8; r < 14; ++r) row(r, "", BACK);
        return;
    }
    row(6, upload == BB_UPLOAD_FAILED ? "  LOADING FAILED" : "  NO BEATS LOADED", AMBER);
    row(8, " OPEN THIS PAGE IN", GREEN);
    row(9, " CHROME TO ADD THEM:", GREEN);
    row(11, " GONUCLEARTECHNO", GREEN);
    row(12, " .GITHUB.IO", GREEN);
    row(13, " /HEAVYROLLA", GREEN);
}

void groove_screen_control(void)
{
    uint32_t now = fm1_millis();
    float dt = (now - ui.last_ms) / 1000.0f;
    if (dt > 0.1f) dt = 0.1f;
    ui.last_ms = now;

    static int failed;
    unsigned percent = 0;
    int upload = bb_upload_poll(&percent);
    if (upload == BB_UPLOAD_RUNNING) {
        failed = 0;
        ui.have_pack = 0;
        draw_empty(upload, percent);
        return;
    }
    if (upload == BB_UPLOAD_FAILED) failed = 1;
    if (ui.rebind) {
        ui.rebind = 0;
        text_mode();
        for (unsigned r = 0; r < ROWS; ++r) row(r, "", BACK);
        row(6, "    HEAVY ROLLA", GREEN);
        bind_pack();
    }
    if (!ui.have_pack) { draw_empty(failed ? BB_UPLOAD_FAILED : 0, 0); return; }
    if (bb_view_build(20) < 100) { ui.title_ms = now; return; }     /* a second or so, once */
    follow_clock(now);
    follow_notes(now);
    controls(now, dt);
    post_weights();
    if (ui.jumped) { ui.jumped = 0; bb_engine_jump(); }
    draw3d(now);
}

#ifndef FM1_HOST_TEST
/* The SDK's firmware check requires the Bluetooth API in the image. The stock
 * UI's BLE page was its only caller, so keep it linked. */
__attribute__((used)) static const void *const keep_bluetooth[] = {
    (const void *)fm1_ble_set_role, (const void *)fm1_ble_scan, (const void *)fm1_ble_connect,
    (const void *)fm1_ble_disconnect, (const void *)fm1_ble_forget_bonds, (const void *)fm1_ble_get_status,
    (const void *)fm1_ble_get_device, (const void *)fm1_bluetooth_configure, (const void *)fm1_bluetooth_get_status,
};
#endif

/* Hooks the rest of the app expects from the screen module. */
void groove_screen_mmc(unsigned command) { (void)command; }
void groove_screen_tap(uint32_t now) { (void)now; }
