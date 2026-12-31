/* Host test of the ROLL knob (not part of the firmware): on every beat, turned
 * on at any moment and any tempo, it loops that beat's own snare (the 16th on
 * beat 2) in time, and grabs afresh each time it is turned on.
 *
 *   cc -O2 -DFM1_HOST_TEST -I app -I sdk/include hosttest/bb_roll_host.c -o /tmp/bb_roll_host -lm
 *   /tmp/bb_roll_host docs/heavyrolla.pack */
#include "../app/bb_engine.c"
#include "../app/bb_fx.c"
#include "../app/bb_pack.c"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static uint8_t flash[536576];
uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t o, size_t b) { return o + b <= sizeof flash ? flash + o : NULL; }
static struct bb_pack pack;
static int16_t bar[200000], heard[44100 * 4];
static unsigned heard_n, peak_decoded;
static void run(unsigned blocks)
{
    static int32_t out[FM1_BLOCK_WORDS];
    while (blocks--) {
        e.decoded_this_block = 0;
        bb_render(out, FM1_BLOCK_FRAMES);
        if (e.decoded_this_block > peak_decoded) peak_decoded = e.decoded_this_block;
        for (unsigned i = 0; i < FM1_BLOCK_FRAMES && heard_n < sizeof heard / 2; ++i) heard[heard_n++] = (int16_t)(out[2 * i] / 256);
    }
}
static void place(unsigned beat) { uint16_t id[BB_MIX] = {(uint16_t)beat}; uint32_t w[BB_MIX] = {65536}; bb_engine_weights(id, w, 1, e.moves); }
static void roll(int amount, unsigned bpm) { int a[BB_KNOBS] = {0, amount, 0, 0}; bb_fx_set(a, -1, bpm); }
static void decode_bar(unsigned r)
{
    int32_t h[4], w[4];
    for (uint32_t s = 0; s < (pack.frames + BB_SB_FRAMES - 1) / BB_SB_FRAMES; ++s)
        for (unsigned g = 0; g < GROUPS; ++g) decode_group(superblock((int)r, (int32_t)s), g, h, w, bar + s * BB_SB_FRAMES + g * GROUP);
}
/* How alike what was heard is to native samples from.. of the bar (1: the same). */
static double like(uint32_t from, uint32_t length, unsigned loops)
{
    double ab = 0, aa = 0, bb = 0, step = pack.frames * (e.inc / 4294967296.0);
    for (unsigned i = DECLICK; i < heard_n && i * step < (double)length * loops; ++i) {
        double p = fmod(i * step, length); unsigned n = (unsigned)p; double f = p - n;
        double a = heard[i], b = bar[from + n] * (1 - f) + bar[from + (n + 1 < length ? n + 1 : n)] * f;
        ab += a * b; aa += a * a; bb += b * b;
    }
    return ab / sqrt(aa * bb + 1);
}
int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    memset(flash, 0xff, sizeof flash);
    FILE *f = fopen(argv[1], "rb"); if (!f || !fread(flash, 1, sizeof flash, f)) return 1; fclose(f);
    if (bb_pack_bind(&pack)) return 1;
    bb_fx_init(); bb_engine_bind(&pack);
    bb_engine_play(1);
    srand(3);
    unsigned good = 0, kick = 0, sixteenth = pack.frames / 16;
    double worst = 1;
    static const unsigned tempos[] = {60, 90, 128, 160, 174, 240};
    for (unsigned r = 0; r < pack.count; ++r) {
        unsigned bpm = tempos[r % 6];
        bb_engine_tempo(bpm); place(r); roll(0, bpm);
        heard_n = 0; run(2 + (unsigned)rand() % 700);        /* anywhere: maybe before this beat has played its snare */
        roll(1, bpm);
        heard_n = 0; run(400);
        decode_bar(r);
        double s = like(pack.frames / 4, sixteenth, 3), k = like(0, sixteenth, 3);
        if (s > 0.99) ++good; else if (k > 0.9) ++kick;
        if (s < worst) worst = s;
    }
    printf("ROLL plays its beat's own snare on %u of %u beats (worst likeness %.3f); a kick on %u; most decoded in a block %u samples\n", good, pack.count, worst, kick, peak_decoded);
    /* Turned off and on again on another beat: that one's snare, not the last one. */
    unsigned fresh = 0;
    for (unsigned r = 0; r < pack.count; ++r) {
        bb_engine_tempo(160); place(r); roll(1, 160); run(60);
        unsigned other = (r + 77) % pack.count;
        place(other); roll(0, 160); run(20);
        roll(1, 160); heard_n = 0; run(150); decode_bar(other);
        fresh += like(pack.frames / 4, sixteenth, 2) > 0.99;
    }
    printf("let go and turned on again on another beat: that beat's snare %u times of %u\n", fresh, pack.count);
    /* 16ths up to BB_ROLL_FAST at full level, then 32nds; quieter all the way up. */
    decode_bar(5); bb_engine_tempo(160); place(5);
    int halves = 1; double last = 1e30;
    for (int a = 1; a <= 100; ++a) {
        roll(0, 160); run(4); roll(a, 160); heard_n = 0; run(150);
        halves &= like(pack.frames / 4, a <= BB_ROLL_FAST ? sixteenth : sixteenth / 2, 2) > (a < 90 ? 0.99 : 0.98);
        double sum = 0; for (unsigned i = 0; i < 16537; ++i) sum += (double)heard[i] * heard[i];
        if (a > BB_ROLL_FAST) { halves &= sum < last; last = sum; }
    }
    printf("16ths to %d, 32nds above, fading down: %s\n", BB_ROLL_FAST, halves ? "ok" : "FAIL");
    int ok = halves && good == pack.count && fresh == pack.count && peak_decoded <= 3500;
    printf(ok ? "PASS\n" : "FAIL\n");
    return !ok;
}
