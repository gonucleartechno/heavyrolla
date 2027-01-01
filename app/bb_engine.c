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
 * something else (struct bb_chop): another slice of the bar, a part of it
 * several times, backwards, or a neighbouring beat's.
 *
 * MIDI clock (24 ticks a beat) steers the beat grid when there is one: each
 * tick is stamped with the block it arrived in, and a loop nudges the tempo
 * until the grid sits on the ticks, so their jitter of a few ms is averaged
 * out instead of heard.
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
    EDGE = 16,                                   /* crossfade between MANGLE's repeats, in native samples (a power of two) */
    XF = 96,                                     /* crossfade into a new beat, in output samples */
    BUDGET = 8                                   /* groups decoded per block (a 16th needs <= 132) */
};

struct win {
    int16_t pcm[WIN], head[HEAD];
    int32_t first, count;                        /* decoded so far: native samples first.. */
    int32_t start, src0, part;                   /* native samples: this 16th, the slice it plays, and the part that repeats */
    unsigned div;                                /* how many times */
    int rev;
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
    /* Each spot's own beats, for the black MIDI notes; over: the spot being
     * played from here until the panel has moved there, or -1. */
    struct { uint16_t id[BB_MIX]; uint32_t cum[BB_MIX]; uint8_t n; } spot[BB_BLACK_KEYS];
    volatile int over, moved_to;
    volatile unsigned moves;
    uint32_t cut;                                /* how far into its slice the current beat came in */
    volatile int shown_region;
    volatile uint8_t shown_step;
    uint32_t now;                                /* output samples since power-on, at the start of this block */
    volatile uint8_t arm;                        /* PLAY pressed under a clock: start on the next tick */
#ifdef FM1_HOST_TEST
    unsigned decoded_this_block, decoded_peak;
#endif
} e;

/* MIDI clock: messages from the routing task to the interrupt, and the loop. */
enum { TICKS = 96, EVENTS = 64, LOST = FM1_SAMPLE_RATE / 2, LOCK = 2 };       /* ticks a bar; samples without one; ticks to trust it */
enum { TICK, START, CONTINUE, STOP, SPOT };      /* low 3 bits; above them a song position or a spot */
enum { GRACE = FM1_SAMPLE_RATE / 40 };           /* a spot this late (25 ms) still takes the 16th it was meant for */
static struct {
    volatile uint32_t read, write, stamp[EVENTS];
    volatile uint16_t what[EVENTS];              /* event | value << 3 */
    volatile unsigned from; volatile uint32_t heard; uint16_t song;            /* routing task: whose clock, when last, where */
    uint32_t last, first, seen;                  /* the interrupt: stamps of the latest and first tick, ticks since */
    volatile uint32_t inc;                       /* the clock's tempo, as e.inc; 0: no clock */
    int32_t nudge;                               /* added to it for now, to bring the grid onto the ticks */
    uint32_t at;                                 /* this tick's place in the bar, 0..95 */
    uint8_t counting, pending;                   /* at is known; begin on the next tick */
} sy;
static FM1_AUDIO_CODE void barrier(void)
{
#ifndef FM1_HOST_TEST
    __asm__ volatile("csync" ::: "memory");
#endif
}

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

static FM1_AUDIO_CODE unsigned rnd(void)
{
    uint32_t r = e.rng;
    r ^= r << 13; r ^= r >> 17; r ^= r << 5;
    return e.rng = r;
}
/* The beat for a 16th, by the weights here; steal 1..3: that nearest neighbour instead. */
static FM1_AUDIO_CODE int pick(unsigned steal)
{
    uint32_t r = rnd() & 0xffffU;
    int id = 0, over = e.over;
    unsigned b = e.wact, n = over >= 0 ? e.spot[over].n : e.wn[b];
    const uint32_t *cum = over >= 0 ? e.spot[over].cum : e.wcum[b];
    const uint16_t *ids = over >= 0 ? e.spot[over].id : e.wid[b];
    for (unsigned k = 0; k < n; ++k)
        if (r < cum[k] || k == n - 1) { id = ids[k]; break; }
    if (steal && steal < n) id = ids[steal];
    return id >= e.pack->count ? 0 : id;
}

/* Native samples for slice s, as MANGLE wants it in that bar (else itself):
 * the source's own, interpolation margins and the crossfade tail. */
static FM1_AUDIO_CODE void start_fill(struct win *w, int s, uint32_t bar)
{
    struct bb_chop c = bb_fx_chop(s, e.grid, bar);
    int region = pick(c.steal), src = c.src;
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
    w->start = (int32_t)((uint32_t)s * frames / grid);
    w->src0 = (int32_t)((uint32_t)src * frames / grid);
    w->div = c.div; w->rev = c.rev;
    w->part = (int32_t)(frames / grid / c.div);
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
    int32_t ym1 = at(w, n - 1), y0 = at(w, n), y1 = at(w, n + 1), y2 = at(w, n + 2);
    int32_t c1 = y1 - ym1, c2 = 2 * ym1 - 5 * y0 + 4 * y1 - y2, c3 = (y2 - ym1) + 3 * (y0 - y1);
    int32_t v = ((((c3 * f) >> 11) + c2) * f >> 11) + c1;
    return ((v * f >> 11) + 2 * y0) >> 1;
}

/* rel + f/2048 native samples into the part a slice plays. */
static FM1_AUDIO_CODE int32_t part(const struct win *w, int32_t rel, int32_t f)
{
    if (w->rev) { rel = w->part - rel; if (f) { --rel; f = 2048 - f; } }
    return sample(w, w->src0 + rel, f);
}
/* What window w plays at position n + f/2048 of the bar. */
static FM1_AUDIO_CODE int32_t play(const struct win *w, int32_t n, int32_t f)
{
    int32_t rel = n - w->start;
    unsigned rep = 0;
    while (rep + 1U < w->div && rel >= w->part) { rel -= w->part; ++rep; }
    int32_t v = part(w, rel, f);
    if (rep && rel < EDGE) {                     /* from the end of the last repeat into this one */
        int32_t t = rel * 2048 + f, all = EDGE * 2048;
        v = (v * t + part(w, rel + w->part, f) * (all - t)) / all;
    }
    return v;
}
/* Do two windows carry straight on from one another? */
static FM1_AUDIO_CODE int joined(const struct win *a, const struct win *b)
{
    return a->region == b->region && a->src0 - a->start == b->src0 - b->start && a->div * b->div == 1U && !a->rev && !b->rev;
}

/* ── The snare, for ROLL ─────────────────────────────────────────────────
 * Decoded from the pack rather than copied from what has played: it is there
 * at once, and belongs to the beat under the tank even right after a jump. */
static struct { int region; int32_t sb, skip; unsigned group; int32_t h[4], w[4]; } sn;
FM1_AUDIO_CODE uint32_t bb_engine_snare_start(void)
{
    if (!e.pack) return 0;
    int over = e.over;
    unsigned b = e.wact, id = over >= 0 ? e.spot[over].id[0] : e.wid[b][0];      /* the strongest here */
    uint32_t from = e.pack->frames / 4U;
    sn.region = id < e.pack->count ? (int)id : 0;
    sn.sb = (int32_t)(from / BB_SB_FRAMES);
    sn.skip = (int32_t)(from % BB_SB_FRAMES);
    sn.group = 0;
    return e.pack->frames / BB_STEPS;
}
FM1_AUDIO_CODE uint32_t bb_engine_snare_more(int16_t *dst, uint32_t have, uint32_t max)
{
    int16_t out[GROUP];
    uint32_t before = have;
    while (have == before && have < max) {       /* a superblock decodes from its start: the first time skips to beat 2 */
        decode_group(superblock(sn.region, sn.sb), sn.group, sn.h, sn.w, out);
        if (++sn.group == GROUPS) { sn.group = 0; ++sn.sb; }
        for (unsigned i = 0; i < GROUP; ++i) {
            if (sn.skip) { --sn.skip; continue; }
            if (have < max) dst[have++] = out[i];
        }
#ifdef FM1_HOST_TEST
        e.decoded_this_block += GROUP;
#endif
    }
    return have;
}
FM1_AUDIO_CODE uint32_t bb_engine_native_step(void) { return (uint32_t)(((uint64_t)e.inc * e.pack->frames) >> 12); }

static FM1_AUDIO_CODE void enter_step(int s)
{
    /* Normally the next 16th was picked and decoded during this one; after
     * a start, a tempo jump or a snap back onto the clock it is done here, at once. */
    if (e.next->step != s || e.next->grid != e.grid || e.next->region < 0)
        start_fill(e.next, s, e.play_bar);
    fill(e.next, ~0U);
    struct win *t = e.prev;
    e.prev = e.cur; e.cur = e.next; e.next = t;
    e.cut = 0;
    int n = (int)((unsigned)(s + 1) % e.grid);
    start_fill(e.next, n, e.play_bar + (n == 0));
    e.step = s;
    e.shown_region = e.cur->region;
    e.shown_step = (uint8_t)s;
}

/* A jump that came just after its 16th began: change over in the middle of it. */
static FM1_AUDIO_CODE void change_now(void)
{
    int s = e.step;
    uint32_t into = e.phase - (uint32_t)(((uint64_t)(uint32_t)s << 32) / e.grid);
    if (s < 0 || e.cur->region < 0 || into > GRACE * e.inc) return;
    struct win *t = e.prev;
    start_fill(t, s, e.play_bar);
    fill(t, ~0U);
    e.prev = e.cur; e.cur = t;
    e.cut = into;
    e.shown_region = t->region;
}

/* ── MIDI clock ────────────────────────────────────────────────────────── */
static FM1_AUDIO_CODE uint32_t tick_phase(uint32_t at) { return (uint32_t)(((uint64_t)(at % TICKS) << 32) / TICKS); }
/* Play from this phase of the bar. */
static FM1_AUDIO_CODE void begin(uint32_t phase)
{
    e.arm = 0;
    if (!e.pack) return;
    e.phase = e.clock = phase; e.step = -1;
    e.play_bar = e.clock_bar = 0;
    e.grid = BB_STEPS; e.beat = ~0U;
    for (unsigned k = 0; k < 3; ++k) { e.win[k].region = -1; e.win[k].step = -1; }
    e.playing = 1;
}
static FM1_AUDIO_CODE void tick(uint32_t stamp)
{
    if (!sy.seen) sy.first = stamp;
    ++sy.seen;
    sy.last = stamp;
    /* The first beat of ticks: the tempo is their average so far. */
    if (sy.seen >= LOCK && sy.seen <= 25 && stamp != sy.first)
        sy.inc = (uint32_t)(((uint64_t)(sy.seen - 1) << 32) / TICKS / (stamp - sy.first));
    if (sy.pending) { sy.pending = 0; sy.counting = 1; begin(tick_phase(sy.at)); return; }
    if (sy.counting) sy.at = (sy.at + 1) % TICKS;
    if (e.arm) {                                 /* PLAY: join a running song, else start the bar here */
        if (!sy.counting) { sy.counting = 1; sy.at = 0; }
        begin(tick_phase(sy.at));
        return;
    }
    if (!e.playing || !sy.inc) return;
    uint32_t then = e.clock - e.inc * (e.now - stamp);           /* where the grid was when the tick came */
    if (!sy.counting) {                          /* already playing on its own: take the nearest tick, no jump */
        sy.counting = 1;
        sy.at = (uint32_t)(((uint64_t)then * TICKS + 0x80000000U) >> 32) % TICKS;
    }
    int32_t off = (int32_t)(tick_phase(sy.at) - then);
    if (off > (1 << 28) || off < -(1 << 28)) { begin(tick_phase(sy.at)); return; }     /* a 16th out: start over there */
    /* Two parts: the nudge closes the gap, and the tempo itself learns from
     * it. Quick for the first bar and when far off, then slow and steady. */
    int32_t per_tick = (int32_t)((((uint64_t)1 << 32) / TICKS) / sy.inc);              /* samples */
    int far = off > (int32_t)sy.inc * 600 || off < -(int32_t)sy.inc * 600;             /* 14 ms */
    int quick = far || sy.seen < 2 * TICKS;
    sy.nudge = off / (sy.seen <= 25 ? 5 : quick ? 10 : 25) / per_tick;
    if (sy.seen > 25) {
        int32_t learn = off / (quick ? 250 : 1600) / per_tick;
        sy.inc = (uint32_t)((int32_t)sy.inc + learn);
    }
}
/* Start of a block: act on what arrived, and notice when the clock has gone. */
static FM1_AUDIO_CODE void follow(unsigned frames)
{
    int spot = -1;
    barrier();
    while (sy.read != sy.write) {
        unsigned i = sy.read % EVENTS, what = sy.what[i];
        uint32_t stamp = sy.stamp[i];
        switch (what & 7U) {
        case TICK: tick(stamp); break;
        /* maybe another song at another tempo: measure it afresh */
        case START: sy.at = 0; sy.pending = 1; sy.seen = 0; break;
        case CONTINUE: sy.at = (what >> 3) * 6U % TICKS; sy.pending = 1; sy.seen = 0; break;
        case SPOT:
            if (!e.spot[what >> 3].n) break;
            spot = (int)(what >> 3);             /* of a chord, only the last: each costs a decode */
            break;
        default: sy.pending = sy.counting = 0; e.arm = 0; e.playing = 0; e.shown_region = -1; break;
        }
        barrier();
        ++sy.read;
    }
    if (spot >= 0) {
        e.over = e.moved_to = spot;
        ++e.moves;
        if (e.playing) { change_now(); e.jump = 1; }
    }
    if (sy.seen && e.now - sy.last > LOST) {     /* unplugged: carry on at the same tempo */
        if (sy.inc) e.next_inc = sy.inc;
        sy.inc = 0; sy.nudge = 0; sy.seen = 0;
        sy.counting = sy.pending = 0;
        if (e.arm) begin(0);
    }
    e.now += frames;
    if (sy.inc) {
        uint32_t limit = sy.inc / (sy.seen <= 25 ? 5U : 12U);     /* how far it may bend the pitch to catch up */
        int32_t n = sy.nudge > (int32_t)limit ? (int32_t)limit : sy.nudge < -(int32_t)limit ? -(int32_t)limit : sy.nudge;
        e.inc = (uint32_t)((int32_t)sy.inc + n);
    } else e.inc = e.next_inc;
}

const uint8_t bb_white_keys[BB_WHITE_KEYS] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
const uint8_t bb_black_keys[BB_BLACK_KEYS] = {1, 3, 5, 8, 10, 13, 15, 17, 20, 22, 25};
static uint32_t notes;                           /* white MIDI notes held; routing task, and let go by the panel */
static volatile uint8_t cc[BB_CCS], cc_new[BB_CCS];

static int post(unsigned what)
{
    if (sy.write - sy.read >= EVENTS) return 1;  /* the audio is not running */
    unsigned i = sy.write % EVENTS;
    sy.stamp[i] = e.now; sy.what[i] = (uint16_t)what;
    barrier();
    ++sy.write;
    return 1;
}
static void note(unsigned key, int on)
{
    for (unsigned i = 0; on && i < BB_BLACK_KEYS; ++i)
        if (bb_black_keys[i] == key) { (void)post(SPOT | i << 3); return; }
    for (unsigned i = 0; i < BB_WHITE_KEYS; ++i) {
        if (bb_white_keys[i] != key) continue;
        notes = on ? notes | 1U << i : notes & ~(1U << i);
        if (on) bb_fx_midi((int)i);              /* the latest wins; letting it go returns to one still held */
        else if (bb_fx_midi_held() == (int)i) {
            int other = -1;
            for (unsigned k = 0; k < BB_WHITE_KEYS; ++k) if (notes >> k & 1U) other = (int)k;
            bb_fx_midi(other);
        }
    }
}
void bb_midi_release(void) { notes = 0; bb_fx_midi(-1); }
int bb_midi_cc(unsigned which)
{
    if (which >= BB_CCS || !cc_new[which]) return -1;
    cc_new[which] = 0;
    return cc[which];
}

int bb_sync_midi(unsigned source, const uint8_t *m, size_t n)
{
    if (!n) return 0;
    unsigned what, kind = m[0] & 0xf0U;
    if (n >= 3 && (kind == 0x80 || kind == 0x90)) {
        if (m[1] >= BB_NOTE_FIRST) note(m[1] - BB_NOTE_FIRST, kind == 0x90 && m[2]);
        return 1;
    }
    if (n >= 3 && kind == 0xb0) {
        if (m[1] >= BB_CC_FIRST && m[1] < BB_CC_FIRST + BB_CCS) { cc[m[1] - BB_CC_FIRST] = m[2]; barrier(); cc_new[m[1] - BB_CC_FIRST] = 1; }
        else if (m[1] == 120 || m[1] == 123) bb_midi_release();                    /* all sound / notes off */
        return 1;
    }
    switch (m[0]) {
    case 0xf8: what = TICK; break;
    case 0xfa: what = START; sy.song = 0; break;
    case 0xfb: what = CONTINUE | (unsigned)sy.song % BB_STEPS << 3; break;
    case 0xfc: what = STOP; break;
    case 0xf2: if (n >= 3) sy.song = (uint16_t)(m[1] | m[2] << 7); return 1;
    default: return 0;
    }
    /* One clock at a time: the first to speak, until it goes quiet. */
    uint32_t now = e.now;
    if (source != sy.from && sy.heard && now - sy.heard < LOST) return 1;
    sy.from = source; sy.heard = now | 1U;
    return post(what);
}
unsigned bb_sync_bpm(void)
{
    uint32_t inc = sy.inc;
    return inc ? (unsigned)(((uint64_t)inc * 240U * FM1_SAMPLE_RATE + 0x80000000U) >> 32) : 0;
}

FM1_AUDIO_CODE void bb_render(int32_t *output, unsigned frames)
{
    follow(frames);
    if (!e.pack || !e.playing) {
        struct bb_clock still = {e.clock, e.inc, e.clock_bar};
        for (unsigned i = 0; i < frames; ++i) output[2 * i] = output[2 * i + 1] = e.pack ? bb_fx_idle(&still) * 256 : 0;
        return;
    }
    if (e.jump) {
        e.jump = 0;
        if (e.step >= 0 && e.next->region >= 0) {
            int s = e.next->step;
            start_fill(e.next, s, e.play_bar + (s == 0));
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
        int32_t v = play(e.cur, n, f);
        uint32_t into = e.phase - (uint32_t)(((uint64_t)(uint32_t)s << 32) / e.grid);
        into -= e.cut;
        if (into < xf && e.prev->region >= 0 && !joined(e.prev, e.cur)) {
            int32_t t = (int32_t)(((uint64_t)into << 14) / xf);     /* Q14: products stay in 32 bits */
            /* the previous 16th carries on; over the bar line it carries on into its next bar */
            v = (v * t + play(e.prev, s == 0 && !e.cut ? n + (int32_t)nframes : n, f) * (16384 - t)) >> 14;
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
    e.over = -1;
    for (unsigned k = 0; k < BB_BLACK_KEYS; ++k) e.spot[k].n = 0;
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
    if (!on) e.arm = e.playing = 0;
    else if (!e.playing) { if (sy.inc) e.arm = 1; else begin(0); }
    if (!on) e.shown_region = -1;
}

void bb_engine_weights(const uint16_t ids[BB_MIX], const uint32_t weights[BB_MIX], unsigned n, unsigned moves)
{
    if (!n || moves != e.moves) return;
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
    if (moves == e.moves) e.over = -1;
}
void bb_engine_spot(unsigned spot, const uint16_t ids[BB_MIX], const uint32_t weights[BB_MIX], unsigned n)
{
    if (spot >= BB_BLACK_KEYS) return;
    uint32_t sum = 0;
    for (unsigned k = 0; k < n && k < BB_MIX; ++k) { sum += weights[k]; e.spot[spot].id[k] = ids[k]; e.spot[spot].cum[k] = sum > 65536U ? 65536U : sum; }
    e.spot[spot].n = (uint8_t)(n > BB_MIX ? BB_MIX : n);
}
unsigned bb_engine_moves(unsigned *spot) { *spot = (unsigned)e.moved_to; return e.moves; }

void bb_engine_jump(void) { e.jump = 1; }

void bb_engine_tempo(unsigned bpm)
{
    if (bpm < 40) bpm = 40;
    if (bpm > 300) bpm = 300;
    /* one bar = 4 beats = 240 / bpm seconds: inc = 2^32 / (240 / bpm * rate) */
    e.next_inc = (uint32_t)(((uint64_t)bpm << 32) / (240ULL * FM1_SAMPLE_RATE));
}

int bb_engine_playing(void) { return e.playing || e.arm; }
int bb_engine_playing_region(void) { return e.playing ? e.shown_region : -1; }
unsigned bb_engine_step(void) { return e.shown_step; }
