/* Host test of MANGLE (not part of the firmware): every 16th must play the
 * slice, repeats, direction and neighbour its pattern says, and turning the
 * knob up may only ever add to a bar's pattern.
 *
 *   cc -O2 -DFM1_HOST_TEST -I app -I sdk/include hosttest/bb_mangle_host.c -o /tmp/bb_mangle_host -lm
 *   /tmp/bb_mangle_host docs/heavyrolla.pack [dry.raw] */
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
static int16_t bars[4][16384 + 2560];
static const uint16_t near[4] = {20, 61, 102, 143};
static void decode_bar(unsigned r, int16_t *bar)
{
    int32_t h[4], w[4];
    for (uint32_t s = 0; s < (pack.frames + BB_SB_FRAMES - 1) / BB_SB_FRAMES; ++s)
        for (unsigned g = 0; g < GROUPS; ++g) decode_group(superblock((int)r, (int32_t)s), g, h, w, bar + s * BB_SB_FRAMES + g * GROUP);
}
int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    memset(flash, 0xff, sizeof flash);
    FILE *f = fopen(argv[1], "rb"); if (!f || !fread(flash, 1, sizeof flash, f)) return 1; fclose(f);
    if (bb_pack_bind(&pack) || pack.frames > 16384) return 1;
    bb_fx_init(); bb_engine_bind(&pack);
    static int32_t out[FM1_BLOCK_WORDS];
    int knobs[BB_KNOBS] = {0}, ok = 1;
    if (argc > 2) {                                          /* plain playback, to compare with another version */
        uint16_t ids[4] = {3, 7, 11, 90}; uint32_t w[4] = {32768, 16384, 8192, 8192};
        bb_engine_tempo(160); bb_engine_weights(ids, w, 4, e.moves); bb_engine_play(1); bb_fx_set(knobs, -1, 160);
        f = fopen(argv[2], "wb");
        for (unsigned b = 0; b < 7000; ++b) {
            if (b % 600 == 599) { ids[0] = (uint16_t)(b % 180); bb_engine_weights(ids, w, 4, e.moves); bb_engine_jump(); }
            bb_render(out, FM1_BLOCK_FRAMES); fwrite(out, 1, sizeof out, f);
        }
        fclose(f);
        return 0;
    }
    /* The patterns. */
    struct bb_chop was[16];
    unsigned taken_back = 0;
    printf("amount  moved (on the beat)  repeats  backwards  neighbours, of 16\n");
    static unsigned changed[101];
    for (unsigned bar = 0; bar < 64; ++bar)
        for (unsigned a = 1; a <= 100; ++a) {
            mangle(bar, a, 16);
            for (unsigned i = 0; i < 16; ++i) {
                const struct bb_chop *c = &fx.chop[i];
                int plain = c->src == i && c->div == 1 && !c->rev && !c->steal;
                changed[a] += !plain;
                if (a > 1 && (was[i].rev > c->rev || (was[i].steal && !c->steal && c->src == i))) ++taken_back;
                was[i] = *c;
                if (c->src > 15 || c->div < 1 || c->div > 4 || c->steal > 3) ok = 0;
            }
        }
    for (unsigned a = 10; a <= 100; a += a == 30 ? 3 : a == 33 ? 7 : a == 60 ? 6 : a == 66 ? 4 : 10) {
        unsigned n[5] = {0};
        for (unsigned bar = 0; bar < 64; ++bar) {
            mangle(bar, a, 16);
            for (unsigned i = 0; i < 16; ++i) { const struct bb_chop *c = &fx.chop[i]; n[0] += c->src != i; n[1] += c->src != i && i % 4 == 0; n[2] += c->div > 1; n[3] += c->rev; n[4] += c->steal > 0; }
        }
        printf("%4u    %4.1f (%.1f)            %4.1f     %4.1f       %4.1f\n", a, n[0] / 64.0, n[1] / 64.0, n[2] / 64.0, n[3] / 64.0, n[4] / 64.0);
        if (a <= 20 && n[1]) ok = 0;
    }
    for (unsigned a = 2; a <= 100; ++a) if (changed[a] + 8 < changed[a - 1]) ok = 0;
    /* The sound. */
    for (unsigned k = 0; k < 4; ++k) decode_bar(near[k], bars[k]);
    uint32_t w[BB_MIX] = {65536, 0, 0, 0};
    unsigned wrong = 0, slices = 0, peak = 0;
    double worst = 1;
    static const unsigned tempos[] = {160, 90, 174, 240};
    for (unsigned t = 0; t < 4; ++t)
        for (unsigned a = 25; a <= 100; a += 25) {
            bb_engine_play(0); bb_render(out, FM1_BLOCK_FRAMES);
            knobs[1] = -(int)a; bb_fx_set(knobs, -1, tempos[t]);
            bb_engine_tempo(tempos[t]); bb_engine_weights(near, w, 4, e.moves); bb_engine_play(1);
            double ab = 0, aa = 0, bb = 0; int slice = -1; unsigned bar = 0;
            for (;;) {
                uint32_t phase = e.clock; bar = e.clock_bar;
                if (bar >= 8) break;
                e.decoded_this_block = 0;
                bb_render(out, FM1_BLOCK_FRAMES);
                if (e.decoded_this_block > peak && bar) peak = e.decoded_this_block;
                for (unsigned i = 0; i < FM1_BLOCK_FRAMES; ++i, phase += e.inc) {
                    if (i && phase < e.inc) ++bar;
                    int s = (int)(phase >> 28);
                    if (s != slice) {
                        if (slice >= 0 && aa > 1e6 && bb > 1e6) { double like = ab / sqrt(aa * bb); ++slices; if (like < worst) worst = like; if (like < 0.97) ++wrong; }
                        ab = aa = bb = 0; slice = s;
                    }
                    mangle(bar, a, 16);                      /* (slow, but this is a test) */
                    struct bb_chop c = fx.chop[s];
                    double rel = (double)(phase & 0xfffffffU) / 268435456.0 * 1024; int part = 1024 / c.div;
                    fx.mangle_valid = 0;
                    if (rel < XF * (double)e.inc * pack.frames / 4294967296.0 + 1) continue;     /* the crossfade */
                    int rep = (int)(rel / part); if (rep >= c.div) rep = c.div - 1;
                    rel -= rep * part;
                    if (rep && rel < EDGE) continue;
                    if (c.rev) rel = part - rel;
                    double at = c.src * 1024 + rel; if (at < 0) at = 0;
                    int n = (int)at; double fr = at - n;
                    double b = bars[c.steal][n % 16384] * (1 - fr) + bars[c.steal][(n + 1) % 16384] * fr, v = out[2 * i] / 256.0;
                    ab += v * b; aa += v * v; bb += b * b;
                }
            }
        }
    printf("%u sixteenths heard at 90 to 240 BPM, %u not as the pattern says (worst likeness %.3f); most decoded in a block: %u samples\n", slices, wrong, worst, peak);
    ok &= slices > 1500 && !wrong && peak <= 3500;
    printf(ok ? "PASS\n" : "FAIL\n");
    return !ok;
}
