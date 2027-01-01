/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA FX (see bb_fx.h). Samples are int32 in int16 units (32768 = full
 * scale). Everything in the audio interrupt is integer; curves come from
 * bb_fx_tables.inc (tools/bb_fx_tables.py).
 *
 * Capturing effects copy from the history: the dry engine output of the last
 * ~1.5 s, kept at 11 kHz (one sample per 4 output samples, averaged). They
 * take a beat-aligned slice that has already played, so they answer at once. */
#include "bb_fx.h"
#include <string.h>

#include "bb_fx_tables.inc"

/* Internal effects. Knob-style ones also run in a preset, at a fixed amount. */
enum { GATE, FLANGE, FILTER, ROLL, PITCH_UP, PITCH_DOWN, MANGLE, SIREN, KSTRETCH, FILTER_DOWN, HIPASS, FILTER_UP, CRUSH };
enum { REVERSE, ECHO, STRETCH, BRAKE, CAVE_UNUSED, STUT8, STUT16, STUT32, HALF, SPINBACK, STUT12 };   /* CAVE removed: on no key */

/* The knob FX: two per knob, one each side of centre (bb_knob_pairs). */
enum { K_FLANGER, K_LOPASS, K_HIPASS, K_STRETCH, K_MANGLE, K_ROLL, K_SIREN_SLOW, K_SIREN_FAST };
const char *const bb_knob_fx_names[BB_KNOB_FX] = {"FLANGER", "LO PASS", "HI PASS", "STRETCH", "MANGLE", "ROLL", "SIREN SLOW", "SIREN FAST"};
const uint8_t bb_knob_pairs[BB_KNOBS][2] = {
    {K_LOPASS, K_HIPASS}, {K_MANGLE, K_ROLL}, {K_STRETCH, K_FLANGER}, {K_SIREN_SLOW, K_SIREN_FAST}};
/* One capture buffer, flanger and stretch grain serve all four knobs, because
 * each effect is on one knob only. Keep that if the pairs change. */

/* The white-key presets: a punch effect (STRETCH's amount is its playback
 * speed %), a knob-style effect at a fixed amount, or MANGLE on a grid of
 * 16ths (or 8th triplets: the engine supports a 12 grid, no preset uses it
 * now). The FX button holds a random one. */
enum { P_PUNCH, P_KNOB, P_MANGLE };
struct preset { uint8_t kind, effect, amount; };
static const struct preset presets[BB_PRESETS] = {
    {P_PUNCH, BRAKE, 0}, {P_PUNCH, STUT16, 0}, {P_PUNCH, STUT12, 0}, {P_PUNCH, STUT32, 0},
    {P_KNOB, PITCH_DOWN, 100}, {P_KNOB, PITCH_UP, 100}, {P_KNOB, GATE, 100}, {P_KNOB, FILTER_DOWN, 100},
    {P_KNOB, FILTER_UP, 100}, {P_MANGLE, 16, 100}, {P_KNOB, FLANGE, 8}, {P_KNOB, FLANGE, 62},
    {P_PUNCH, STRETCH, 50}, {P_KNOB, CRUSH, 100}, {P_PUNCH, ECHO, 0}, {P_PUNCH, REVERSE, 0}};
/* STRETCH n%: stretched by n%, i.e. 50% plays at half speed, 75% at quarter speed. */
const char *const bb_preset_names[BB_PRESETS] = {
    "BRAKER", "STUTTER 16", "STUTTER 8 1/3", "STUTTER 32", "PITCH DOWN 16", "PITCH UP 16", "GATE 16",
    "FILTER ROLL DOWN", "FILTER ROLL HIPASS", "MANGLE 100%", "FLANGE 8", "FLANGE 62",
    "STRETCH 50%", "CRUSH", "ECHO", "REVERSE"};

enum {
    SR = FM1_SAMPLE_RATE,
    HIST = 16384, HIST_MASK = HIST - 1,          /* history: 11025 Hz, ~1.49 s */
    SLOT_CAP = 2048,                             /* knob capture per slot (11 kHz): a 16th down to ~80 BPM */
    PUNCH_BUF = 8192,                            /* punch capture / brake delay / stretch grain */
    SIREN_DEL = 8192,                            /* siren dotted-8th delay (11 kHz) */
    FLANGE_BUF = 512,
    GRAIN = 882, GRAIN_FADE = 64,                /* stretch: 20 ms grains */
    DECLICK = 96
};

/* Parameters from the panel, double buffered like the engine's weights. */
struct params { uint8_t type[BB_KNOBS], amount[BB_KNOBS]; int8_t preset; uint8_t bpm_index; };
static struct params par[2];
static volatile uint8_t par_act;
static volatile int8_t midi_preset = -1;
static FM1_AUDIO_CODE int held_preset(const struct params *p) { int m = midi_preset; return m >= 0 ? m : p->preset; }

struct slot {
    int choice;
    int32_t gate_env;
    int16_t *flange;                             /* FLANGE_BUF */
    unsigned flange_pos;
    int64_t z1, z2;                              /* biquad state */
    uint32_t lfo_n;                              /* samples since a filter roll started */
    int16_t *cap;                                /* SLOT_CAP */
    uint32_t cap_len, cap_pos, cap_have;         /* capture length (11 kHz samples), read position (Q8, ROLL Q20), filled so far */
    int32_t held;                                /* CRUSH: the sample it holds, and for how much longer */
    unsigned hold;
    int cap_on, pitch_dir, pitch_semi;
    uint32_t pitch_slot, pitch_n;                /* slot length and position (output samples) */
    unsigned grain_phase;
};

static struct {
    struct slot knob[BB_KNOBS], pslot;           /* KNOB1..4; a preset running a knob-style effect */
    int16_t flange_buf[2][FLANGE_BUF], cap_buf[2][SLOT_CAP];   /* the knobs', the preset's */
    int16_t grain[GRAIN];                        /* the STRETCH knob */
    int16_t hist[HIST];
    uint32_t hist_w;
    int32_t hist_acc;
    unsigned hist_phase;
    /* siren (shared by both slots) */
    int16_t siren_del[SIREN_DEL];
    unsigned siren_pos, siren_grain;
    int32_t siren_held, siren_acc;
    uint32_t siren_lfo, siren_toggle, wa, wb, ta, tb, siren_shared;
    int siren_running;
    /* mangle */
    uint32_t mangle_bar, mangle_amount, mangle_grid;
    struct bb_chop chop[BB_STEPS];
    int mangle_valid;
    /* punch */
    int held, choice;
    int16_t buf[PUNCH_BUF];
    uint32_t len, pos, n, back;
    int32_t gain_q15, held_out;
    uint32_t speed_q30, relock;
    unsigned stretch_pct;                        /* STRETCH: playback speed, % */
    int knob_stretching;
    unsigned grain_phase;
    unsigned ramp;
} fx;


/* ── Helpers ───────────────────────────────────────────────────────────── */
static FM1_AUDIO_CODE int32_t fx_clamp(int32_t v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }
/* tanh-like soft clip in int16 units (Pade 3/2), for the filter and siren. */
static FM1_AUDIO_CODE int32_t soft(int32_t x)
{
    if (x > 98304) return 32767;
    if (x < -98304) return -32767;
    int64_t xx = (int64_t)x * x, k = 27LL * 32768 * 32768;
    return (int32_t)((int64_t)x * (k + xx) / (k + 9 * xx));
}
static FM1_AUDIO_CODE int32_t sine(uint32_t phase)        /* Q15, phase 2^32 = one cycle */
{
    uint32_t i = phase >> 24, f = (phase >> 8) & 0xffffU;
    int32_t a = sine_q15[i], b = sine_q15[(i + 1) & 255U];
    return a + (int32_t)(((int64_t)(b - a) * f) >> 16);
}
/* History sample `back` 11 kHz samples before the newest (Q8 fraction), linear. */
static FM1_AUDIO_CODE int32_t hist_at(uint32_t back_q8)
{
    uint32_t newest = (fx.hist_w - 1U) << 8;
    if (back_q8 > ((HIST - 4U) << 8)) back_q8 = (HIST - 4U) << 8;
    uint32_t p = newest - back_q8, i = p >> 8, f = p & 255U;
    int32_t a = fx.hist[i & HIST_MASK], b = fx.hist[(i + 1U) & HIST_MASK];
    return a + (((b - a) * (int32_t)f) >> 8);
}
/* Output samples since the start of the current 1/division slice of the bar, and its length. */
static FM1_AUDIO_CODE uint32_t since_slice(const struct bb_clock *c, unsigned division, uint32_t *length)
{
    uint32_t slice = 0xffffffffU / division + 1U;
    *length = slice / c->inc;
    return (c->phase % slice) / c->inc;
}
#ifdef FM1_HOST_TEST
static unsigned captures;
#endif
/* Copy a 1/division slice from the history, starting on a beat (where the
 * kicks and snares are, as the Pi's FX captured): this beat's if the slice
 * is already complete, else the previous beat's. Returns its length (11 kHz samples). */
static FM1_AUDIO_CODE uint32_t capture(const struct bb_clock *c, unsigned division, int16_t *dst, uint32_t max)
{
    uint32_t len_out, beat_out, since = since_slice(c, 4, &beat_out);
    (void)since_slice(c, division, &len_out);
    uint32_t start_back = since >= len_out ? since : since + beat_out;   /* output samples back to the slice start */
#ifdef FM1_HOST_TEST
    ++captures;
#endif
    uint32_t len = len_out / 4U, back = start_back / 4U;
    if (len > max) len = max;
    if (len < 4) len = 4;
    for (uint32_t i = 0; i < len; ++i) dst[i] = (int16_t)hist_at((back - i) << 8);
    return len;
}
/* Linear read of a capture at Q8 position (11 kHz samples). */
static FM1_AUDIO_CODE int32_t cap_at(const int16_t *buf, uint32_t len, uint32_t pos_q8)
{
    uint32_t i = pos_q8 >> 8, f = pos_q8 & 255U;
    if (i >= len) return 0;
    int32_t a = buf[i], b = i + 1 < len ? buf[i + 1] : a;
    return a + (((b - a) * (int32_t)f) >> 8);
}

/* ── Siren (dub siren with a dotted-8th delay at 11 kHz) ─────────────────── */
static FM1_AUDIO_CODE int32_t siren(unsigned amount, uint32_t bpm)
{
    fx.siren_running = 1;
    int32_t dry = 0;
    if (amount) {
        int32_t level = siren_level_q15[amount];
        fx.siren_lfo += siren_wail_inc[amount];
        uint32_t tri = fx.siren_lfo < 0x80000000U ? fx.siren_lfo : ~fx.siren_lfo;   /* 0..2^31 */
        int32_t freq = 450 + (int32_t)(((uint64_t)tri * (uint32_t)siren_depth_hz[amount]) >> 31);
        fx.siren_toggle += siren_toggle_inc[amount];
        int32_t two = fx.siren_toggle >= 0x80000000U ? 1033 : 430;
        /* The Pi restarted the oscillators from one shared phase every 256 samples: part of the buzz. */
        if (fx.siren_grain == 0) fx.wa = fx.wb = fx.ta = fx.tb = fx.siren_shared;
        fx.wa += (uint32_t)freq * 97391U; fx.wb += (uint32_t)freq * 98365U;          /* 2^32/44100, x1.01 */
        fx.ta += (uint32_t)two * 97391U;  fx.tb += (uint32_t)two * 98170U;           /* x1.008 */
        int32_t wail = soft(sine(fx.wa) + sine(fx.wb)), tone = soft(sine(fx.ta) + sine(fx.tb));
        int32_t xf = amount <= 50 ? 0 : amount >= 60 ? 32768 : (int32_t)(amount - 50) * 3277;
        dry = (int32_t)((((int64_t)wail * (32768 - xf) + (int64_t)tone * xf) >> 15) * level >> 15);
        if (++fx.siren_grain >= 256) { fx.siren_grain = 0; fx.siren_shared = amount >= 60 ? fx.ta : fx.wa; }
    }
    /* Delay line at 11 kHz: one write per 4 output samples, value held between. */
    fx.siren_acc += dry;
    if ((fx.hist_phase & 3U) == 3U) {
        uint32_t d = (uint32_t)((uint64_t)SR * 90U / bpm / 4U);         /* 60/bpm * 1.5 s, at 11 kHz */
        if (d >= SIREN_DEL) d = SIREN_DEL - 1;
        int32_t delayed = fx.siren_del[(fx.siren_pos - d) & (SIREN_DEL - 1U)];
        fx.siren_del[fx.siren_pos] = (int16_t)fx_clamp(fx.siren_acc / 4 + delayed * 35 / 100);
        fx.siren_pos = (fx.siren_pos + 1U) & (SIREN_DEL - 1U);
        fx.siren_held = delayed;
        fx.siren_acc = 0;
    }
    return dry + fx.siren_held;
}
static FM1_AUDIO_CODE void siren_clear(void)
{
    if (!fx.siren_running) return;
    memset(fx.siren_del, 0, sizeof fx.siren_del);
    fx.siren_held = fx.siren_acc = 0;
    fx.siren_running = 0;
}

/* ── Stretch ──────────────────────────────────────────────────────────────── */
/* Plays at pct % speed without changing pitch: each 20 ms grain plays live
 * (and is recorded), then replays from its start for (100 - pct) / pct of its
 * length while the engine holds (bb_fx_speed). 50%: every grain twice; 25%:
 * four times. */
static FM1_AUDIO_CODE unsigned fade(unsigned i, unsigned n)
{
    unsigned e = n / 3 < GRAIN_FADE ? n / 3 + 1 : GRAIN_FADE;
    return i < e ? i * 256U / e : i + e >= n ? (n - 1U - i) * 256U / e : 256U;
}
static FM1_AUDIO_CODE int32_t stretch(int16_t *grain, unsigned *phase, int32_t x, unsigned pct)
{
    unsigned replay = GRAIN * (100U - pct) / pct, i = *phase;
    int32_t v;
    unsigned g;
    if (i < GRAIN) { grain[i] = (int16_t)fx_clamp(x); v = x; g = fade(i, GRAIN); }
    else {                                           /* under 50%: the grain repeats, each repeat faded */
        unsigned j = i - GRAIN, k = j % GRAIN, left = replay - (j - k);
        v = grain[k];
        g = fade(k, left < GRAIN ? left : GRAIN);
    }
    if (++*phase >= GRAIN + replay) *phase = 0;
    return v * (int32_t)g >> 8;
}

/* ── Knob FX ─────────────────────────────────────────────────────────────── */
static FM1_AUDIO_CODE int32_t biquad(struct slot *s, const int32_t *k, int32_t x)
{
    int64_t y = ((int64_t)k[0] * x + s->z1) >> 14;
    s->z1 = (int64_t)k[1] * x - (int64_t)k[3] * y + s->z2;
    s->z2 = (int64_t)k[2] * x - (int64_t)k[4] * y;
    return (int32_t)y;
}

static FM1_AUDIO_CODE int32_t knob(struct slot *s, int32_t x, unsigned amount, const struct bb_clock *c, uint32_t bpm)
{
    int eff = s->choice;
    if (eff != ROLL && eff != PITCH_UP && eff != PITCH_DOWN) s->cap_on = 0;
    if (eff != KSTRETCH || !amount) s->grain_phase = 0;
    if (eff == SIREN) return x + siren(amount, bpm);   /* runs at 0 so its delay tail drains */
    if (!amount || eff < 0) { s->cap_on = 0; return x; }   /* let go: next time it grabs afresh */
    switch (eff) {
    case GATE: {                                     /* full strength: 8ths up to 50, 16ths above */
        int32_t wet = 32768;
        unsigned steps = amount <= 50 ? 8U : 16U;
        int32_t g = (uint32_t)(c->phase * steps) < 0x80000000U ? 32768 : 0;
        x = (int32_t)(((int64_t)x * (32768 - wet + ((int64_t)g * wet >> 15))) >> 15);
        /* compressor: threshold 0.5, ratio 4, makeup 1 + 0.8 wet; attack 1 ms, release 100 ms */
        int32_t a = x < 0 ? -x : x, makeup = 32768 + wet * 4 / 5;
        s->gate_env = a > s->gate_env ? a + (int32_t)(((int64_t)(s->gate_env - a) * 32034) >> 15)
                                      : (int32_t)(((int64_t)s->gate_env * 32760) >> 15);
        int32_t gain = makeup;
        if (s->gate_env > 16384) {
            int32_t over = 16384 + (s->gate_env - 16384) / 4;
            gain = (int32_t)(((int64_t)over * makeup) / s->gate_env);
        }
        return (int32_t)(((int64_t)x * gain) >> 15);
    }
    case FLANGE: {
        unsigned delay = (2205U + amount * 331U) / 100U;            /* 0.5..8 ms */
        int32_t d = s->flange[(s->flange_pos - delay) & (FLANGE_BUF - 1U)];
        s->flange[s->flange_pos] = (int16_t)fx_clamp(x + d * 3 / 5);
        s->flange_pos = (s->flange_pos + 1U) & (FLANGE_BUF - 1U);
        return (x + d) * 9 / 10;                                       /* (x/2 + d/2) * 1.8 */
    }
    case FILTER:                                     /* low-pass, 8 kHz down to 200 Hz across the knob */
        return soft(biquad(s, filter_lp_q14 + 5 * (amount * 127U / 100U), x) * 7 / 10) * 10 / 7;
    case HIPASS:                                     /* high-pass, 200 Hz up to 8 kHz across the knob */
        return soft(biquad(s, filter_hp_q14 + 5 * (amount * 127U / 100U), x) * 7 / 10) * 10 / 7;
    case FILTER_UP: {                                /* high-pass opening 200 Hz -> 8 kHz over a bar */
        uint32_t bar_out = 0xffffffffU / c->inc, i = s->lfo_n < bar_out ? (uint32_t)((uint64_t)s->lfo_n * 127U / bar_out) : 127U;
        ++s->lfo_n;
        return soft(biquad(s, filter_hp_q14 + 5 * i, x) * 7 / 10) * 10 / 7;
    }
    case FILTER_DOWN: {                              /* low-pass closing 8 kHz -> 200 Hz over a bar */
        uint32_t bar_out = 0xffffffffU / c->inc, i = s->lfo_n < bar_out ? (uint32_t)((uint64_t)s->lfo_n * 127U / bar_out) : 127U;
        ++s->lfo_n;
        return soft(biquad(s, filter_lp_q14 + 5 * i, x) * 7 / 10) * 10 / 7;
    }
    case CRUSH: {                                    /* fewer and fewer samples and levels, over a bar: 9 kHz down to 900 Hz */
        uint32_t bar_out = 0xffffffffU / c->inc, i = s->lfo_n < bar_out ? (uint32_t)((uint64_t)s->lfo_n * 127U / bar_out) : 127U;
        ++s->lfo_n;
        /* The levels are shares of how loud the beat is just now (1/48 down to 1/5), so a quiet one is not swallowed. */
        int32_t a = x < 0 ? -x : x;
        s->gate_env = a > s->gate_env ? a : s->gate_env - (s->gate_env >> 12);
        if (!s->hold) {
            int32_t level = s->gate_env / (48 - (int32_t)(i * 43U / 127U)) + 16, half = x < 0 ? -level / 2 : level / 2;
            s->held = (x + half) / level * level;
            s->hold = 5U + i * i * 44U / 16129U;
        }
        --s->hold;
        return s->held;
    }
    case ROLL: {                                     /* loop this beat's snare, at its own tempo */
        if (!s->cap_on) {
            s->cap_len = bb_engine_snare_start();
            if (s->cap_len > SLOT_CAP) s->cap_len = SLOT_CAP;
            s->cap_have = 0; s->cap_pos = 0; s->cap_on = 1; s->pitch_dir = 0;
        }
        if (s->cap_len < 4) return x;
        /* 16ths, then 32nds a few clicks on; the rest of the knob fades those down to 20%. */
        uint32_t loop = amount <= BB_ROLL_FAST ? s->cap_len : s->cap_len / 2;
        int32_t vol = amount <= BB_ROLL_FAST ? 32768 : 32768 - (int32_t)(amount - BB_ROLL_FAST) * (26214 / (100 - BB_ROLL_FAST));
        while (s->cap_pos >= loop << 20) s->cap_pos -= loop << 20;     /* Q20 here: a loop is a 16th, exactly */
        while (s->cap_have < s->cap_len && s->cap_have < (s->cap_pos >> 20) + 2U)
            s->cap_have = bb_engine_snare_more(s->cap, s->cap_have, s->cap_len);
        int32_t v = cap_at(s->cap, loop, s->cap_pos >> 12);
        s->cap_pos += bb_engine_native_step();
        return (int32_t)(((int64_t)v * vol) >> 15);
    }
    case PITCH_UP: case PITCH_DOWN: {                                  /* the last 8th/16th, a semitone higher each time */
        int dir = eff == PITCH_UP ? 1 : -1;
        unsigned division = amount <= 50 ? 8U : 16U;
        uint32_t slot_out;
        (void)since_slice(c, division, &slot_out);
        /* A MIDI clock bends the tempo a hair all the time: follow that, and only start over on a real change. */
        uint32_t apart = s->pitch_slot > slot_out ? s->pitch_slot - slot_out : slot_out - s->pitch_slot;
        if (s->cap_on && s->pitch_dir == dir && apart < slot_out / 8U) s->pitch_slot = slot_out;
        else {
            s->cap_len = capture(c, division, s->cap, SLOT_CAP);
            s->cap_on = 1; s->pitch_dir = dir; s->pitch_slot = slot_out;
            s->pitch_n = 0; s->pitch_semi = 0;
        }
        uint32_t speed = dir > 0 ? pitch_up_q16[s->pitch_semi] : pitch_down_q16[s->pitch_semi];
        /* position in the capture: n output samples at `speed`, 11 kHz: n * speed / 4 (Q8) */
        uint32_t pos = (uint32_t)(((uint64_t)s->pitch_n * speed) >> 10);
        int32_t v = cap_at(s->cap, s->cap_len, pos);
        if (++s->pitch_n >= s->pitch_slot) { s->pitch_n = 0; if (s->pitch_semi < 96) ++s->pitch_semi; }
        return v;
    }
    case KSTRETCH:                                   /* amount is the playback speed, % */
        return stretch(fx.grain, &s->grain_phase, x, amount);
    default:                                                           /* MANGLE works in the engine */
        return x;
    }
}

/* ── Punch FX ──────────────────────────────────────────────────────────── */
static FM1_AUDIO_CODE void punch_start(int choice, const struct bb_clock *c)
{
    fx.choice = choice;
    fx.n = 0; fx.pos = 0;
    switch (choice) {
    case REVERSE: fx.back = 0; break;
    case SPINBACK: fx.back = 0; break;
    case ECHO: fx.len = capture(c, 16, fx.buf, PUNCH_BUF); fx.gain_q15 = 32768; break;
    case STUT8: fx.len = capture(c, 8, fx.buf, PUNCH_BUF); break;
    case STUT16: fx.len = capture(c, 16, fx.buf, PUNCH_BUF); break;
    case STUT12: fx.len = capture(c, 12, fx.buf, PUNCH_BUF); break;   /* 8th triplet */
    case STUT32: fx.len = capture(c, 32, fx.buf, PUNCH_BUF); break;
    case STRETCH: fx.grain_phase = 0; break;
    case BRAKE:
        fx.speed_q30 = 1U << 30;
        memset(fx.buf, 0, sizeof fx.buf);
        fx.held_out = 0; fx.siren_acc = 0;
        break;
    default: break;
    }
}

static FM1_AUDIO_CODE int32_t punch(int32_t dry, const struct bb_clock *c, uint32_t bpm)
{
    uint32_t beat_out = (0x40000000U / c->inc);
    switch (fx.choice) {
    case REVERSE:                                      /* the history, backwards */
        fx.back += 2U;                                 /* x 1/4: in 11 kHz samples, Q8 below */
        if (fx.back / 4U > HIST - 64U) fx.back = 0;
        return hist_at(fx.back << 6);
    case SPINBACK: {                                   /* rewind, speeding up and fading over a beat */
        uint32_t t = fx.n < beat_out ? (fx.n << 12) / beat_out : 4096U;
        fx.back += 2U + 3U * t / 4096U;
        ++fx.n;
        if (fx.back / 4U > HIST - 64U) return 0;
        return (int32_t)(((int64_t)hist_at(fx.back << 6) * (int32_t)(4096U - t)) >> 12);
    }
    case ECHO: {                                       /* 16th repeats of the last 16th, x0.75 each */
        int32_t v = cap_at(fx.buf, fx.len, fx.pos);
        fx.pos += 64;
        if ((fx.pos >> 8) >= fx.len) { fx.pos = 0; fx.gain_q15 = fx.gain_q15 * 3 / 4; }
        return (int32_t)(((int64_t)v * fx.gain_q15) >> 15);
    }
    case STUT8: case STUT12: case STUT16: case STUT32: {   /* loop a beat-aligned slice */
        uint32_t i = fx.pos >> 8, edge = fx.len < 32 ? fx.len / 4 + 1 : 8;
        int32_t v = cap_at(fx.buf, fx.len, fx.pos);
        uint32_t to_end = fx.len - 1U - (i < fx.len ? i : fx.len - 1U);
        uint32_t g = i < edge ? i * 256U / edge : to_end < edge ? to_end * 256U / edge : 256U;
        fx.pos += 64;
        if ((fx.pos >> 8) >= fx.len) fx.pos = 0;
        return (int32_t)((v * (int32_t)g) >> 8);
    }
    case STRETCH:
        return stretch(fx.buf, &fx.grain_phase, dry, fx.stretch_pct);
    case HALF:
        return dry;                                    /* the engine runs at half speed */
    case BRAKE: {                                      /* vinyl stop over half a bar, 8th-note delay */
        uint32_t idx = fx.speed_q30 >> 22;
        int32_t out = (int32_t)(((int64_t)dry * brake_gain_q14[idx > 256 ? 256 : idx]) >> 14);
        if (fx.speed_q30 > (1U << 30) / 100U)
            fx.speed_q30 = (uint32_t)(((uint64_t)fx.speed_q30 * brake_mult_q30[bpm - 40U]) >> 30);
        fx.siren_acc += out;                           /* reuse as the delay's 4-sample accumulator */
        if ((fx.hist_phase & 3U) == 3U) {
            uint32_t d = (uint32_t)((uint64_t)SR * 30U / bpm / 4U);   /* an 8th at 11 kHz */
            if (d >= PUNCH_BUF) d = PUNCH_BUF - 1;
            int32_t dl = fx.buf[(fx.pos - d) & (PUNCH_BUF - 1U)];
            fx.buf[fx.pos] = (int16_t)fx_clamp(fx.siren_acc / 4 + dl * 45 / 100);
            fx.pos = (fx.pos + 1U) & (PUNCH_BUF - 1U);
            fx.held_out = dl;
            fx.siren_acc = 0;
        }
        return out + fx.held_out / 10;
    }
    }
    return dry;
}

/* ── Engine interface ─────────────────────────────────────────────────── */
static FM1_AUDIO_CODE void slot_reset(struct slot *s, int effect)
{
    s->choice = effect;
    s->cap_on = 0; s->lfo_n = 0; s->pitch_dir = 0; s->grain_phase = 0;
    s->z1 = s->z2 = 0; s->gate_env = 0; s->hold = 0;
}

/* A knob FX: map the knob's type and amount onto an internal effect. */
static FM1_AUDIO_CODE int32_t knob_fx(struct slot *s, unsigned type, unsigned a, int32_t x, const struct bb_clock *c, uint32_t bpm)
{
    unsigned amount = a;
    int effect = MANGLE;                                                               /* MANGLE: the engine */
    switch (type) {
    case K_FLANGER: effect = FLANGE; break;
    case K_LOPASS: effect = FILTER; break;
    case K_HIPASS: effect = HIPASS; break;
    case K_STRETCH: effect = KSTRETCH; amount = a ? 75U - a * 40U / 100U : 0; break;   /* 75% .. 35% speed */
    case K_ROLL: effect = ROLL; break;
    case K_SIREN_SLOW: effect = SIREN; amount = a / 2U; break;                       /* the wail */
    case K_SIREN_FAST: effect = SIREN; amount = a ? 60U + a * 40U / 100U : 0; break;  /* the two-tone */
    default: break;
    }
    if (s->choice != effect) slot_reset(s, effect);                                  /* turned through centre */
    if (effect == MANGLE) return x;
    return knob(s, x, amount, c, bpm);
}

FM1_AUDIO_CODE int32_t bb_fx_process(int32_t dry, const struct bb_clock *c)
{
    const struct params *p = &par[par_act];
    uint32_t bpm = 40U + p->bpm_index;
    /* history of the dry signal, 11 kHz */
    fx.hist_acc += dry;
    if ((fx.hist_phase & 3U) == 3U) {
        fx.hist[fx.hist_w & HIST_MASK] = (int16_t)fx_clamp(fx.hist_acc / 4);
        ++fx.hist_w;
        fx.hist_acc = 0;
    }
    /* preset press / release */
    int now_held = held_preset(p);
    if (now_held != fx.held) {
        if (fx.choice == HALF || fx.choice == BRAKE || fx.choice == STRETCH) fx.relock = 1;
        fx.held = now_held;
        fx.choice = -1;
        fx.ramp = 0;
        if (fx.held >= 0) {
            const struct preset *q = &presets[fx.held];
            siren_clear();
            if (q->kind == P_KNOB) slot_reset(&fx.pslot, q->effect);
            else if (q->kind == P_PUNCH) { fx.stretch_pct = q->amount; punch_start(q->effect, c); }
        }
    }
    int32_t out = dry;
    if (fx.held >= 0) {
        const struct preset *q = &presets[fx.held];
        if (q->kind == P_KNOB) out = knob(&fx.pslot, dry, q->amount, c, bpm);
        else if (q->kind == P_PUNCH) out = punch(dry, c, bpm);   /* P_MANGLE: the engine */
    } else
        for (unsigned k = 0; k < BB_KNOBS; ++k) out = knob_fx(&fx.knob[k], p->type[k], p->amount[k], out, c, bpm);
    if (fx.ramp < DECLICK) { out = out * (int32_t)fx.ramp / DECLICK; ++fx.ramp; }
    ++fx.hist_phase;
    return fx_clamp(out);
}

FM1_AUDIO_CODE int32_t bb_fx_idle(const struct bb_clock *c)
{
    const struct params *p = &par[par_act];
    int32_t out = 0;
    for (unsigned k = 0; k < BB_KNOBS; ++k)          /* at 0 as well: its echoes die away */
        if (p->type[k] == K_SIREN_SLOW || p->type[k] == K_SIREN_FAST)
            out = knob_fx(&fx.knob[k], p->type[k], p->amount[k], out, c, 40U + p->bpm_index);
    ++fx.hist_phase;
    return fx_clamp(out);
}

FM1_AUDIO_CODE uint32_t bb_fx_speed(int *relock)
{
    const struct params *p = &par[par_act];
    *relock = 0;
    if (fx.relock) { fx.relock = 0; *relock = 1; }
    if (fx.held >= 0) {
        switch (fx.choice) {
        case HALF: return 32768U;
        case BRAKE: return fx.speed_q30 >> 14;
        case STRETCH: return fx.grain_phase >= GRAIN ? 0U : 65536U;
        default: return 65536U;
        }
    }
    /* the STRETCH knob holds the engine while grains replay */
    for (unsigned k = 0; k < BB_KNOBS; ++k)
        if (p->type[k] == K_STRETCH && p->amount[k]) {
            fx.knob_stretching = 1;
            return fx.knob[k].grain_phase >= GRAIN ? 0U : 65536U;
        }
    if (fx.knob_stretching) { fx.knob_stretching = 0; *relock = 1; }
    return 65536U;
}

FM1_AUDIO_CODE unsigned bb_fx_grid(void)
{
    const struct params *p = &par[par_act];
    int held = held_preset(p);
    return held >= 0 && presets[held].kind == P_MANGLE ? presets[held].effect : BB_STEPS;
}

/* MANGLE: a new pattern for every bar. Turning the knob up adds to it:
 *   up to a third   the beats stay put, and the hits between them move;
 *   then            the beats go too, with repeats inside a 16th and backwards hits;
 *   the last third  more and faster repeats, and hits of the beats next door in
 *                   their own places: no more moving about, so the groove holds.
 * The second half of every fourth bar is a fill: half as much again. The dice
 * fall the same way for a bar whatever the amount, so the knob only ever adds. */
static FM1_AUDIO_CODE uint32_t dice(uint32_t *r)
{
    *r ^= *r << 13; *r ^= *r >> 17; *r ^= *r << 5;
    return *r >> 8;
}
static FM1_AUDIO_CODE void mangle(uint32_t bar, unsigned amount, unsigned grid)
{
    uint32_t r = (bar * 2654435761U) ^ 0x9e3779b9U;
    if (!r) r = 1;
    (void)dice(&r); (void)dice(&r);
    struct bb_chop last = {0, 1, 0, 0};
    for (unsigned i = 0; i < grid; ++i) {
        unsigned moved = dice(&r) % 100U, kind = dice(&r) % 100U, where = dice(&r), back = dice(&r) % 100U;
        unsigned again = dice(&r) % 100U, times = dice(&r) % 100U, steal = dice(&r), on_beat = i % 4U == 0;
        unsigned a = (bar & 3U) == 3U && i >= grid / 2U ? amount + amount / 2U : amount;
        if (a > 100U) a = 100U;
        unsigned deep = a > 33U ? a - 33U : 0, wild = a > 66U ? a - 66U : 0;
        if (wild) { a = 66U; deep = 33U; }
        struct bb_chop c = {(uint8_t)i, 1, 0, 0};
        if (moved < (on_beat ? deep * 2U / 3U : a * 9U / 10U)) {
            if (kind < 35U) { c.src = last.src; c.steal = last.steal; }           /* the last hit again */
            else if (kind < 50U) c.src = (uint8_t)((last.src + (where & 1U ? 1U : grid - 1U)) % grid);    /* or next to it */
            else if (where & 1U) c.src = (uint8_t)(((where >> 1) & 3U) * grid / 4U);   /* a beat: most likely a kick or a snare */
            else c.src = (uint8_t)((where >> 1) % grid);
        }
        if (!on_beat && back < deep * 3U / 10U) c.rev = 1;
        if (again < deep * 3U / 10U + wild / 2U) c.div = times < wild * 2U ? 4 : times & 1U ? 3 : 2;
        if (c.src == i && steal % 100U < wild) c.steal = (uint8_t)(1U + (steal >> 8) % 3U);
        fx.chop[i] = last = c;
    }
}
FM1_AUDIO_CODE struct bb_chop bb_fx_chop(int step, unsigned grid, uint32_t bar)
{
    const struct params *p = &par[par_act];
    const struct bb_chop plain = {(uint8_t)step, 1, 0, 0};
    unsigned amount = 0, want = BB_STEPS;
    int held = held_preset(p);
    if (held >= 0) {
        if (presets[held].kind != P_MANGLE) return plain;
        amount = presets[held].amount; want = presets[held].effect;
    } else
        for (unsigned k = 0; k < BB_KNOBS; ++k)
            if (p->type[k] == K_MANGLE && p->amount[k] > amount) amount = p->amount[k];
    if (!amount || want != grid) return plain;
    if (!fx.mangle_valid || fx.mangle_bar != bar || fx.mangle_amount != amount || fx.mangle_grid != grid) {
        mangle(bar, amount, grid);
        fx.mangle_valid = 1; fx.mangle_bar = bar; fx.mangle_amount = amount; fx.mangle_grid = grid;
    }
    return fx.chop[(unsigned)step % grid];
}

/* ── Control task ──────────────────────────────────────────────────────── */
void bb_fx_init(void)
{
    memset(&fx, 0, sizeof fx);
    fx.held = -1; fx.choice = -1; midi_preset = -1;
    for (unsigned k = 0; k < BB_KNOBS; ++k) { fx.knob[k].flange = fx.flange_buf[0]; fx.knob[k].cap = fx.cap_buf[0]; fx.knob[k].choice = -1; }
    fx.pslot.flange = fx.flange_buf[1]; fx.pslot.cap = fx.cap_buf[1];
    memset(par, 0, sizeof par);
    for (unsigned b = 0; b < 2; ++b) {
        par[b].preset = -1; par[b].bpm_index = 120;
        for (unsigned k = 0; k < BB_KNOBS; ++k) par[b].type[k] = bb_knob_pairs[k][0];
    }
}

void bb_fx_midi(int preset) { midi_preset = (int8_t)(preset < 0 || preset >= BB_PRESETS ? -1 : preset); }
int bb_fx_midi_held(void) { return midi_preset; }

void bb_fx_set(const int amount[BB_KNOBS], int preset, unsigned bpm)
{
    struct params next = par[par_act];
    for (unsigned k = 0; k < BB_KNOBS; ++k) {
        int a = amount[k] < -100 ? -100 : amount[k] > 100 ? 100 : amount[k];
        if (a) next.type[k] = bb_knob_pairs[k][a > 0];       /* at 0 keep the side: the siren's tail drains */
        next.amount[k] = (uint8_t)(a < 0 ? -a : a);
    }
    next.preset = (int8_t)(preset < 0 || preset >= BB_PRESETS ? -1 : preset);
    next.bpm_index = (uint8_t)((bpm < 40 ? 40 : bpm > 295 ? 295 : bpm) - 40);
    unsigned b = par_act ^ 1U;
    par[b] = next;
    par_act = (uint8_t)b;
}
