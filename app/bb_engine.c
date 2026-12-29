/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA audio engine: the slice-chopped bar (FM1/tools/engine.js), rendered
 * in the audio interrupt with integer arithmetic only, then through the FX
 * (bb_fx.c).
 *
 * The bar phase is a 32-bit fraction, so a bar wraps exactly at 2^32 and the
 * 16th is phase >> 28. The beat for each 16th is picked one 16th early, from
 * the weights the panel posts, and that 16th of its bar is decoded (fm1codec
 * superblocks of 640 samples, read through the mapped flash) a few 20-sample
 * groups per block while the current 16th plays, so the decoding cost is
 * spread evenly instead of landing in one block. A jump to another place
 * (bb_engine_jump) picks and decodes it again, so the switch lands on the
 * very next 16th, at the same point of the bar. Three windows rotate:
 * prev (kept for a short crossfade into a different beat), cur, next.
 * Samples are read with 4-point Hermite interpolation, which also follows
 * the tempo.
 *
 * Two phases run: the clock (the beat grid, always at tempo) and the play
 * position, which HALF / BRAKE / STRETCH slow down or hold and which snaps
 * back onto the clock when they are released. MANGLE makes a 16th play
 * another slice of the bar: its window is decoded from there, with a shift.
 *
 * The bar is chopped into a grid of 16 slices (16ths), or 12 (8th triplets)
 * while MANGLE 1/3 is held; the grid changes on a beat, where both line up. */
#include "bb.h"
#include "bb_fx.h"
#include <string.h>

enum {
    GROUP = 20, GROUPS = BB_SB_FRAMES / GROUP,  /* 20-sample groups, 32 per superblock */
    WIN_SB = 4, WIN = WIN_SB * BB_SB_FRAMES,     /* window: up to 4 superblocks */
    HEAD = 3 * GROUP,                            /* start of the bar, for the crossfade over the bar line */
    XF = 96,                                     /* crossfade into a new beat, in output samples */
    BUDGET = 8                                   /* groups decoded per block (a 16th needs <= 132) */
};

struct win {
    int16_t pcm[WIN], head[HEAD];
    int32_t first, count;                        /* decoded so far: native samples first.. */
    int32_t shift;                               /* MANGLE: source 16th minus this 16th, native samples */
    int region, step, wants_head, head_done;
    unsigned grid;
    int32_t sb, last_sb;                         /* incremental decoder: superblock and group next */
    unsigned group;
    int32_t h[4], w[4];
};

static struct {
    const struct bb_pack *pack;
    volatile uint8_t playing, jump;
    uint8_t hurry;                               /* the next 16th was picked again: decode it faster */
    uint32_t phase, inc;                         /* play position and per-sample step (2^32 = one bar) */
    uint32_t clock, clock_bar, play_bar;         /* the beat grid: phase and bar counts */
    volatile uint32_t next_inc;
    int step;
    unsigned grid, beat;                         /* slices per bar (16 or 12); beat of the last grid check */
    struct win win[3];
    struct win *prev, *cur, *next;
    uint32_t rng, sb_bytes;
    /* Weights posted by the panel, double buffered. The interrupt always
     * finishes before the panel task resumes, so it only has to read the
     * buffer wact points at; the panel writes the other one, then flips wact. */
    volatile uint8_t wact;
    uint16_t wid[2][BB_MIX];
    uint32_t wcum[2][BB_MIX];
    uint8_t wn[2];
    volatile int shown_region;
    volatile uint8_t shown_step;
#ifdef FM1_HOST_TEST
    unsigned decoded_this_block, decoded_peak;
#endif
} e;

static FM1_AUDIO_CODE int16_t clamp16(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
static FM1_AUDIO_CODE int16_t rd16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

static FM1_AUDIO_CODE const uint8_t *superblock(int region, int32_t sb)
{
    return e.pack->base + e.pack->bars_offset + (uint32_t)region * e.pack->bar_bytes + (uint32_t)sb * e.sb_bytes;
}
/* Group g (0..31) of a superblock, continuing the predictor state h/w,
 * exactly as fm1codec.py decode(). group 0 loads the superblock's seed. */
static FM1_AUDIO_CODE void decode_group(const uint8_t *sb, unsigned g, int32_t h[4], int32_t w[4], int16_t *out)
{
    const struct bb_pack *p = e.pack;
    const unsigned bits = p->bits, mask = (1U << bits) - 1U, code_bytes = 320U * bits / 8U;
    if (g == 0)
        for (unsigned k = 0; k < 4; ++k) { h[k] = rd16(sb + 2 * k); w[k] = rd16(sb + 8 + 2 * k); }
    const uint8_t *base = sb + BB_SB_SEED + (g / 16U) * (code_bytes + 8U);
    unsigned gi = g % 16U, sc = base[code_bytes + gi / 2U], s = gi & 1U ? sc & 15U : sc >> 4;
    int32_t h0 = h[0], h1 = h[1], h2 = h[2], h3 = h[3], w0 = w[0], w1 = w[1], w2 = w[2], w3 = w[3];
    const int16_t *dq = p->dqt[s];
    for (unsigned j = gi * GROUP; j < gi * GROUP + GROUP; ++j) {
        unsigned bit = j * bits, at = bit >> 3;
        unsigned i = (((unsigned)base[at] << 8 | base[at + 1]) >> (16U - bits - (bit & 7U))) & mask;
        int32_t r = dq[i];
        int64_t acc = (int64_t)h0 * w0 + (int64_t)h1 * w1 + (int64_t)h2 * w2 + (int64_t)h3 * w3;
        int32_t y = clamp16((int32_t)(acc >> 13) + r), d = r >> 4;
        w0 = clamp16(h0 < 0 ? w0 - d : w0 + d); w1 = clamp16(h1 < 0 ? w1 - d : w1 + d);
        w2 = clamp16(h2 < 0 ? w2 - d : w2 + d); w3 = clamp16(h3 < 0 ? w3 - d : w3 + d);
        h0 = h1; h1 = h2; h2 = h3; h3 = y;
        *out++ = (int16_t)y;
    }
    h[0] = h0; h[1] = h1; h[2] = h2; h[3] = h3; w[0] = w0; w[1] = w1; w[2] = w2; w[3] = w3;
}

/* Native samples for slice s, played from source slice src (MANGLE, else src = s):
 * the source's own, interpolation margins and the crossfade tail. */
static FM1_AUDIO_CODE void start_fill(struct win *w, int region, int s, int src)
{
    uint32_t frames = e.pack->frames, grid = e.grid;
    uint32_t tail = (uint32_t)(((uint64_t)XF * e.inc * frames) >> 32) + 4U;
    int32_t n0 = (int32_t)((uint32_t)src * frames / grid) - 2;
    int32_t n1 = (int32_t)((uint32_t)(src + 1) * frames / grid + tail), last = (int32_t)frames - 1;
    if (n0 < 0) n0 = 0;
    if (n1 > last) n1 = last;
    w->sb = n0 / BB_SB_FRAMES;
    w->last_sb = n1 / BB_SB_FRAMES;
    if (w->last_sb - w->sb >= WIN_SB) w->last_sb = w->sb + WIN_SB - 1;
    w->first = w->sb * BB_SB_FRAMES;
    w->count = 0;
    w->group = 0;
    w->shift = (int32_t)((uint32_t)src * frames / grid) - (int32_t)((uint32_t)s * frames / grid);
    w->region = region;
    w->step = s;
    w->grid = grid;
    w->wants_head = (unsigned)src == grid - 1U;  /* its tail is over the bar line */
    w->head_done = 0;
}
/* Decode up to budget groups; returns the budget left. */
static FM1_AUDIO_CODE unsigned fill(struct win *w, unsigned budget)
{
    while (budget && w->sb <= w->last_sb) {
        decode_group(superblock(w->region, w->sb), w->group, w->h, w->w, w->pcm + w->count);
        w->count += GROUP;
        --budget;
#ifdef FM1_HOST_TEST
        e.decoded_this_block += GROUP;
#endif
        if (++w->group == GROUPS) { w->group = 0; ++w->sb; }
    }
    if (budget && w->wants_head && !w->head_done) {
        int32_t h[4], ww[4];
        for (unsigned g = 0; g < HEAD / GROUP; ++g) decode_group(superblock(w->region, 0), g, h, ww, w->head + g * GROUP);
        w->head_done = 1;
        budget = budget > HEAD / GROUP ? budget - HEAD / GROUP : 0;
#ifdef FM1_HOST_TEST
        e.decoded_this_block += HEAD;
#endif
    }
    return budget;
}
static FM1_AUDIO_CODE int filled(const struct win *w) { return w->sb > w->last_sb && (!w->wants_head || w->head_done); }

static FM1_AUDIO_CODE int32_t at(const struct win *w, int32_t n)
{
    int32_t frames = (int32_t)e.pack->frames;
    if (n >= frames) n -= frames;                /* past the bar line: the bar's start */
    if (n < 0) n += frames;
    int32_t i = n - w->first;
    if (i >= 0 && i < w->count) return w->pcm[i];
    if (w->head_done && n >= 0 && n < HEAD) return w->head[n];
    return w->pcm[i < 0 ? 0 : w->count - 1];
}
/* Hermite read at native position n + f/2048 (BarReader.h), in 32-bit integers:
 * coefficients are doubled so the halves stay exact; a Q11 fraction keeps every
 * product inside 32 bits. */
static FM1_AUDIO_CODE int32_t sample(const struct win *w, int32_t n, int32_t f)
{
    n += w->shift;
    int32_t ym1 = at(w, n - 1), y0 = at(w, n), y1 = at(w, n + 1), y2 = at(w, n + 2);
    int32_t c1 = y1 - ym1, c2 = 2 * ym1 - 5 * y0 + 4 * y1 - y2, c3 = (y2 - ym1) + 3 * (y0 - y1);
    int32_t v = ((((c3 * f) >> 11) + c2) * f >> 11) + c1;
    return ((v * f >> 11) + 2 * y0) >> 1;
}

static FM1_AUDIO_CODE unsigned rnd(void)
{
    uint32_t r = e.rng;
    r ^= r << 13; r ^= r >> 17; r ^= r << 5;
    return e.rng = r;
}
static FM1_AUDIO_CODE int pick(void)
{
    uint32_t r = rnd() & 0xffffU;
    unsigned b = e.wact, n = e.wn[b];
    int id = 0;
    for (unsigned k = 0; k < n; ++k)
        if (r < e.wcum[b][k] || k == n - 1) { id = e.wid[b][k]; break; }
    return id >= e.pack->count ? 0 : id;
}

static FM1_AUDIO_CODE void enter_step(int s)
{
    /* Normally the next 16th was picked and decoded during this one; after
     * a start, a tempo jump or a snap back onto the clock it is done here, at once. */
    if (e.next->step != s || e.next->grid != e.grid || e.next->region < 0)
        start_fill(e.next, pick(), s, bb_fx_source_step(s, e.grid, e.play_bar));
    fill(e.next, ~0U);
    struct win *t = e.prev;
    e.prev = e.cur; e.cur = e.next; e.next = t;
    int n = (int)((unsigned)(s + 1) % e.grid);
    start_fill(e.next, pick(), n, bb_fx_source_step(n, e.grid, e.play_bar + (n == 0)));
    e.step = s;
    e.shown_region = e.cur->region;
    e.shown_step = (uint8_t)s;
}

FM1_AUDIO_CODE void bb_render(int32_t *output, unsigned frames)
{
    if (!e.pack || !e.playing) {
        for (unsigned i = 0; i < frames * 2U; ++i) output[i] = 0;
        return;
    }
    e.inc = e.next_inc;
    if (e.jump) {
        e.jump = 0;
        if (e.step >= 0 && e.next->region >= 0) {
            int s = e.next->step;
            start_fill(e.next, pick(), s, bb_fx_source_step(s, e.grid, e.play_bar + (s == 0)));
            e.hurry = 1;
        }
    }
    uint32_t nframes = e.pack->frames, xf = (uint32_t)XF * e.inc;
    struct bb_clock clock;
    for (unsigned i = 0; i < frames; ++i) {
        int relock;
        uint32_t speed = bb_fx_speed(&relock);
        if (relock) { e.phase = e.clock; e.play_bar = e.clock_bar; }
        unsigned beat = e.phase >> 30;
        if (beat != e.beat) {                                    /* the grid may change on a beat */
            unsigned grid = bb_fx_grid();
            e.beat = beat;
            if (grid != e.grid) { e.grid = grid; e.step = -1; }
        }
        int s = (int)(((uint64_t)e.phase * e.grid) >> 32);
        if (s != e.step) enter_step(s);
        uint64_t x = (uint64_t)e.phase * nframes;               /* native position, 32.32 */
        int32_t n = (int32_t)(x >> 32), f = (int32_t)((x >> 21) & 0x7ffU);
        int32_t v = sample(e.cur, n, f);
        uint32_t into = e.phase - (uint32_t)(((uint64_t)(uint32_t)s << 32) / e.grid);
        if (into < xf && e.prev->region >= 0 && (e.prev->region != e.cur->region || e.prev->shift != e.cur->shift)) {
            int32_t t = (int32_t)(((uint64_t)into << 14) / xf);     /* Q14: products stay in 32 bits */
            /* the previous 16th carries on; over the bar line it carries on into its next bar */
            v = (v * t + sample(e.prev, s == 0 ? n + (int32_t)nframes : n, f) * (16384 - t)) >> 14;
        }
        clock.phase = e.clock; clock.inc = e.inc; clock.bar = e.clock_bar;
        int32_t q = bb_fx_process(clamp16(v), &clock) * 256;   /* Q23 */
        output[2 * i] = q;
        output[2 * i + 1] = q;
        uint32_t step = speed == 65536U ? e.inc : (uint32_t)(((uint64_t)e.inc * speed) >> 16);
        if (e.phase + step < e.phase) ++e.play_bar;
        e.phase += step;
        if (e.clock + e.inc < e.clock) ++e.clock_bar;
        e.clock += e.inc;
    }
    if (!filled(e.next)) fill(e.next, e.hurry ? 2 * BUDGET : BUDGET);   /* the next 16th, a slice per block */
    else e.hurry = 0;
}

void bb_engine_bind(const struct bb_pack *pack)
{
    e.playing = 0;
    e.pack = pack && pack->base ? pack : NULL;
    if (e.pack) e.sb_bytes = e.pack->bar_bytes / ((e.pack->frames + BB_SB_FRAMES - 1) / BB_SB_FRAMES);
    e.phase = e.clock = 0;
    e.play_bar = e.clock_bar = 0;
    e.step = -1;
    e.grid = BB_STEPS; e.beat = ~0U;
    e.prev = &e.win[0]; e.cur = &e.win[1]; e.next = &e.win[2];
    for (unsigned k = 0; k < 3; ++k) { e.win[k].region = -1; e.win[k].step = -1; }
    e.shown_region = -1;
    if (!e.rng) e.rng = 0x2545f491U;
    if (!e.next_inc) bb_engine_tempo(160);
}

void bb_engine_play(int on)
{
    if (on && !e.pack) return;
    if (!on) e.playing = 0;
    else if (!e.playing) {
        e.phase = e.clock = 0; e.step = -1;
        e.play_bar = e.clock_bar = 0;
        e.grid = BB_STEPS; e.beat = ~0U;
        for (unsigned k = 0; k < 3; ++k) { e.win[k].region = -1; e.win[k].step = -1; }
        e.playing = 1;
    }
    if (!on) e.shown_region = -1;
}

void bb_engine_weights(const uint16_t ids[BB_MIX], const uint32_t weights[BB_MIX], unsigned n)
{
    if (!n) return;
    if (n > BB_MIX) n = BB_MIX;
    unsigned b = e.wact ^ 1U;
    uint32_t sum = 0;
    for (unsigned k = 0; k < n; ++k) {
        sum += weights[k];
        e.wid[b][k] = ids[k];
        e.wcum[b][k] = sum > 65536U ? 65536U : sum;
    }
    e.wn[b] = (uint8_t)n;
    e.wact = (uint8_t)b;
}

void bb_engine_jump(void) { e.jump = 1; }

void bb_engine_tempo(unsigned bpm)
{
    if (bpm < 40) bpm = 40;
    if (bpm > 300) bpm = 300;
    /* one bar = 4 beats = 240 / bpm seconds: inc = 2^32 / (240 / bpm * rate) */
    e.next_inc = (uint32_t)(((uint64_t)bpm << 32) / (240ULL * FM1_SAMPLE_RATE));
}

int bb_engine_playing_region(void) { return e.playing ? e.shown_region : -1; }
unsigned bb_engine_step(void) { return e.shown_step; }
