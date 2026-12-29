/* Host test of following a MIDI clock (not part of the firmware).
 *
 *   cc -O2 -DFM1_HOST_TEST -I app -I sdk/include hosttest/bb_sync_host.c -lm -o /tmp/bb_sync_host
 *   /tmp/bb_sync_host pack.bin
 *
 * Plays a DAW: ticks at an exact tempo that arrive late by a random amount
 * and between audio blocks, as over USB. Checks how far the beat grid is from
 * where the DAW's bar really is, at several tempos, through a tempo change,
 * Start, Stop, Continue in the middle of a bar, PLAY on the FM-1, and a
 * clock that goes away. */
#include "../app/bb_engine.c"
#include "../app/bb_fx.c"
#include "../app/bb_pack.c"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
static uint8_t flash[536576];
uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t o, size_t b) { return o + b <= sizeof flash ? flash + o : NULL; }

static double daw_bpm, daw_ticks, jitter_ms;             /* where the DAW is, in ticks since Start */
static double due[64]; static int waiting;               /* ticks on their way: arrival time in blocks */
static double t; static int sending = 1, failures;
static double worst, sum2, bend; static unsigned long count;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)
static void midi(uint8_t s) { bb_sync_midi(1, &s, 1); }
static void run(double seconds, int measure)
{
    static int32_t out[FM1_BLOCK_WORDS];
    const double block = (double)FM1_BLOCK_FRAMES / FM1_SAMPLE_RATE;
    worst = sum2 = bend = 0; count = 0;
    double usual = 0;
    for (double end = t + seconds; t < end; t += block) {
        bb_render(out, FM1_BLOCK_FRAMES);
        double before = daw_ticks, per = daw_bpm * 24 / 60;
        daw_ticks += block * per;
        for (double k = floor(before) + 1; sending && k <= daw_ticks; ++k)
            due[waiting++] = t + (k - before) / per + jitter_ms / 1000 * rand() / RAND_MAX;
        for (int i = 0; i < waiting;)
            if (due[i] < t + block) { midi(0xf8); due[i] = due[--waiting]; } else ++i;
        if (measure && e.playing) {
            double d = fmod((double)e.clock / 4294967296.0 * 96 - daw_ticks + 96 * 1000 + 48, 96) - 48, ms = d / per * 1000;
            if (fabs(ms) > worst) worst = fabs(ms);
            sum2 += ms; ++count;
            if (!usual) usual = e.inc;
            double off = fabs(e.inc / (daw_bpm / 240 / FM1_SAMPLE_RATE * 4294967296.0) - 1) * 100;
            if (off > bend) bend = off;
        }
    }
}
static void start_daw(double bpm) { daw_bpm = bpm; daw_ticks = 1e-9; midi(0xfa); midi(0xf8); }

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    memset(flash, 0xff, sizeof flash);
    FILE *f = fopen(argv[1], "rb"); if (!f || !fread(flash, 1, sizeof flash, f)) return 1; fclose(f);
    static struct bb_pack pack; if (bb_pack_bind(&pack)) return 1;
    bb_fx_init(); bb_engine_bind(&pack); bb_engine_tempo(160);
    uint16_t ids[BB_MIX] = {3}; uint32_t w[BB_MIX] = {65536}; bb_engine_weights(ids, w, 1, 0);
    static const double tempos[] = {160, 174.3, 93.7, 60, 240};
    for (unsigned j = 0; j < 2; ++j) {
        jitter_ms = j ? 4 : 1;
        for (unsigned i = 0; i < 5; ++i) {
            waiting = 0;
            start_daw(tempos[i]);
            run(0.02, 0);
            CHECK(e.playing && e.clock < 90000000U /* 20 ms at 240 BPM */, "Start did not land on the downbeat");
            run(0.4, 1); double early = worst;
            run(6, 0); run(20, 1);
            printf("%5.1f BPM, %.0f ms jitter: first beat within %4.1f ms, then within %3.1f ms (average %+.1f), tempo within %.2f%%, shows %u\n",
                   tempos[i], jitter_ms, early, worst, sum2 / count, bend, bb_sync_bpm());
            CHECK(worst < 8 && bend < 1.5 && abs((int)bb_sync_bpm() - (int)lround(tempos[i])) <= 1, "not tight");
            CHECK(early < 35, "first beat");
            midi(0xfc); run(0.05, 0);
            CHECK(!bb_engine_playing(), "Stop");
        }
    }
    jitter_ms = 1; waiting = 0;
    start_daw(140); run(8, 0);
    for (double b = 140; b < 170; b += 0.5) { daw_bpm = b; run(0.1, 0); }     /* a ramp, up 30 BPM in 6 s */
    run(6, 0); run(5, 1);
    printf("after a ramp from 140 to 170: within %.1f ms\n", worst); CHECK(worst < 8, "ramp");
    /* PLAY on the FM-1: out and back in, at the DAW's place in the bar. */
    bb_engine_play(0); run(1.3, 0); CHECK(!bb_engine_playing(), "local stop");
    bb_engine_play(1); CHECK(bb_engine_playing(), "armed"); run(0.05, 0); run(3, 1);
    printf("PLAY pressed mid-song: within %.1f ms\n", worst); CHECK(worst < 12, "rejoin");
    /* Continue from the 7th 16th. */
    midi(0xfc); run(0.3, 0); waiting = 0;
    uint8_t spp[3] = {0xf2, 6, 1}; bb_sync_midi(1, spp, 3);
    daw_ticks = (128 + 6) * 6 + 1e-9; midi(0xfb); midi(0xf8); run(0.05, 0); run(3, 1);
    printf("Continue mid-bar: within %.1f ms\n", worst); CHECK(worst < 12, "continue");
    /* A second device's clock is ignored; the cable comes out: carry on. */
    { uint8_t c = 0xfc; bb_sync_midi(2, &c, 1); run(0.05, 0); CHECK(e.playing, "another source stopped us"); }
    sending = 0; run(1, 0);
    CHECK(e.playing && !bb_sync_bpm() && fabs(e.inc / (daw_bpm / 240 / FM1_SAMPLE_RATE * 4294967296.0) - 1) < 0.01, "clock lost");
    /* Back again without Start: tempo only, no jump. */
    sending = 1; waiting = 0; bb_engine_tempo(150); run(1, 0); daw_bpm = 152;
    uint32_t c0 = e.clock; double p0 = t; run(4, 0);
    double moved = fmod((double)(e.clock - c0) / 4294967296.0 + 10, 1), expect = fmod((t - p0) * 152 / 240 + 10, 1);
    CHECK(fabs(remainder(moved - expect, 1)) < 0.05, "joined with a jump: %.3f vs %.3f", moved, expect);
    CHECK(bb_sync_bpm() == 152, "tempo %u", bb_sync_bpm());
    /* Notes drawn on the grid: each break change is heard from its own 16th, and FX start in time. */
    for (unsigned i = 0; i < BB_BLACK_KEYS; ++i) { uint16_t id[BB_MIX] = {(uint16_t)(20 + i)}; uint32_t one[BB_MIX] = {65536}; bb_engine_spot(i, id, one, 1); }
    midi(0xfc); run(0.3, 0); waiting = 0; jitter_ms = 2; start_daw(160); run(4, 0);
    unsigned late = 0, changes = 0; double worst_change = 0;
    for (unsigned i = 0; i < 200; ++i) {
        double target = (floor(daw_ticks / 6) + 1 + i % 5) * 6;                 /* a 16th to come */
        double arrive = t + (target - daw_ticks) * 60 / 24 / daw_bpm + 0.002 * rand() / RAND_MAX;
        while (t < arrive) run(0.0029, 0);
        unsigned key = (i * 7) % BB_BLACK_KEYS;
        uint8_t on[3] = {0x90, (uint8_t)(BB_NOTE_FIRST + bb_black_keys[key]), 100}, off[3] = {0x80, on[1], 0};
        bb_sync_midi(1, on, 3); bb_sync_midi(1, off, 3);
        double asked = t; while (bb_engine_playing_region() != (int)(20 + key) && t < asked + 0.2) run(0.0029, 0);
        double took = (t - asked) * 1000; if (took > worst_change) worst_change = took;
        ++changes; if (took > 12) ++late;
    }
    printf("%u break changes drawn on the 16ths: heard within %.0f ms, %u late\n", changes, worst_change, late);
    CHECK(!late, "break changes are late");
    /* Every FX under a clock whose jitter keeps bending the tempo a little: it
     * takes its slice once and keeps to it. PITCH climbs a step each 16th. */
    jitter_ms = 4;
    for (unsigned i = 0; i < BB_PRESETS; ++i) {
        uint8_t on[3] = {0x90, (uint8_t)(BB_NOTE_FIRST + bb_white_keys[i]), 100}, off[3] = {0x80, on[1], 0};
        captures = 0; bb_sync_midi(1, on, 3); run(1.5, 0);
        CHECK(captures <= 1, "%s restarted %u times", bb_preset_names[i], captures);
        if (presets[i].effect == PITCH_UP || presets[i].effect == PITCH_DOWN)
            if (presets[i].kind == P_KNOB) { printf("%s: %d steps in 1.5 s (16 sixteenths), %u capture\n", bb_preset_names[i], fx.pslot.pitch_semi, captures); CHECK(fx.pslot.pitch_semi >= 15 && fx.pslot.pitch_semi <= 16, "pitch steps"); }
        bb_sync_midi(1, off, 3); run(0.3, 0);
        CHECK(e.phase == e.clock, "%s left the clock", bb_preset_names[i]);
    }
    for (unsigned k = 0; k < BB_KNOBS; ++k)
        for (int side = -80; side <= 80; side += 160) {
            int amount[BB_KNOBS] = {0}; amount[k] = side;
            captures = 0; bb_fx_set(amount, -1, 160); run(1.5, 0);
            CHECK(captures <= 1, "knob %u side %d restarted %u times", k + 1, side, captures);
            amount[k] = 0; bb_fx_set(amount, -1, 160); run(0.3, 0);
        }
    /* A chord of all 11 black notes costs no more than pressing PLAY. */
    unsigned most = 0;
    for (unsigned i = 0; i < 40; ++i) {
        for (unsigned k = 0; k < BB_BLACK_KEYS; ++k) { uint8_t on[3] = {0x90, (uint8_t)(BB_NOTE_FIRST + bb_black_keys[k]), 100}; bb_sync_midi(1, on, 3); }
        e.decoded_this_block = 0; run(0.0029, 0); if (e.decoded_this_block > most) most = e.decoded_this_block;
        run(0.013 * (i % 7), 0);
    }
    printf("chords: at most %u samples decoded in a block\n", most); CHECK(most <= 3500 && bb_engine_playing_region() == 30, "chord");
    uint8_t fxon[3] = {0x90, BB_NOTE_FIRST + 2, 90}, fxoff[3] = {0x90, BB_NOTE_FIRST + 2, 0}, fx2[3] = {0x91, BB_NOTE_FIRST + 26, 90}, fx2off[3] = {0x81, BB_NOTE_FIRST + 26, 0};
    bb_sync_midi(1, fxon, 3); run(0.004, 0); CHECK(fx.held == 1, "FX note");
    bb_sync_midi(1, fx2, 3); run(0.004, 0); CHECK(fx.held == 15, "the latest FX note wins");
    bb_sync_midi(1, fx2off, 3); run(0.004, 0); CHECK(fx.held == 1, "back to the one still held");
    bb_sync_midi(1, fxoff, 3); run(0.004, 0); CHECK(fx.held == -1, "FX note off");
    printf(failures ? "FAIL (%d)\n" : "PASS\n", failures);
    return failures != 0;
}
