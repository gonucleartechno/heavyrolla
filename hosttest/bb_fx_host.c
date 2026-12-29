/* Host test of the HEAVY ROLLA FX through the real engine (not part of the firmware).
 *
 *   cc -O2 -DFM1_HOST_TEST -I app -I sdk/include hosttest/bb_fx_host.c -o /tmp/bb_fx_host
 *   /tmp/bb_fx_host pack.bin [wav_dir]
 *
 * Renders every knob FX at three amounts and every preset, and checks each
 * one makes sound, does not pin at full scale, and (for the speed FX) that
 * the engine snaps back onto the clock on release. With wav_dir, writes one
 * WAV per effect for listening. */
#include "../app/bb_engine.c"
#include "../app/bb_fx.c"
#include "../app/bb_pack.c"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static uint8_t flash[536576];
uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t o, size_t b) { return o + b <= sizeof flash ? flash + o : NULL; }

static const char *wav_dir;
static int failures;

static void put32(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put16(FILE *f, uint16_t v) { fwrite(&v, 2, 1, f); }

/* Render seconds of audio; returns rms, fills peak / clipped. */
static double render(double seconds, const char *name, int *peak, unsigned *clipped)
{
    static int32_t out[FM1_BLOCK_WORDS];
    unsigned blocks = (unsigned)(seconds * FM1_SAMPLE_RATE / FM1_BLOCK_FRAMES);
    FILE *wav = NULL;
    if (wav_dir && name) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s.wav", wav_dir, name);
        for (char *c = path + strlen(wav_dir) + 1; *c; ++c) if (*c == ' ' || *c == '+') *c = *c == '+' ? 'p' : '_';
        wav = fopen(path, "wb");
        uint32_t bytes = blocks * FM1_BLOCK_FRAMES * 2;
        fwrite("RIFF", 1, 4, wav); put32(wav, 36 + bytes); fwrite("WAVEfmt ", 1, 8, wav);
        put32(wav, 16); put16(wav, 1); put16(wav, 1); put32(wav, FM1_SAMPLE_RATE); put32(wav, FM1_SAMPLE_RATE * 2);
        put16(wav, 2); put16(wav, 16); fwrite("data", 1, 4, wav); put32(wav, bytes);
    }
    double sum = 0;
    *peak = 0; *clipped = 0;
    for (unsigned b = 0; b < blocks; ++b) {
        bb_render(out, FM1_BLOCK_FRAMES);
        for (unsigned i = 0; i < FM1_BLOCK_FRAMES; ++i) {
            int16_t s = (int16_t)(out[2 * i] / 256);
            int a = abs(s);
            if (a > *peak) *peak = a;
            if (a >= 32767) ++*clipped;
            sum += (double)s * s;
            if (wav) fwrite(&s, 2, 1, wav);
        }
    }
    if (wav) fclose(wav);
    return sqrt(sum / (blocks * FM1_BLOCK_FRAMES));
}

static void check(const char *name, double rms, int peak, unsigned clipped, double min_rms)
{
    int ok = rms >= min_rms && clipped < 2000;
    printf("%-22s rms %6.0f  peak %5d  clipped %5u  %s\n", name, rms, peak, clipped, ok ? "ok" : "FAIL");
    if (!ok) ++failures;
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    wav_dir = argc > 2 ? argv[2] : NULL;
    memset(flash, 0xff, sizeof flash);
    FILE *f = fopen(argv[1], "rb"); fread(flash, 1, sizeof flash, f); fclose(f);
    static struct bb_pack pack;
    if (bb_pack_bind(&pack)) { printf("FAIL: pack\n"); return 1; }
    bb_fx_init();
    bb_engine_bind(&pack);
    uint16_t ids[BB_MIX] = {3, 7, 11};
    uint32_t w[BB_MIX] = {32768, 19661, 13107};
    bb_engine_weights(ids, w, 3, 0);
    bb_engine_tempo(160);
    int peak; unsigned clipped;
    int amount[BB_KNOBS] = {0};

    bb_fx_set(amount, -1, 160);
    bb_engine_play(1);
    double dry = render(2, "dry", &peak, &clipped);
    check("dry", dry, peak, clipped, 200);

    static const unsigned level[3] = {30, 80, 100};
    for (unsigned t = 0; t < BB_KNOB_FX; ++t)
        for (unsigned a = 0; a < 3; ++a) {
            memset(amount, 0, sizeof amount);
            for (unsigned k = 0; k < BB_KNOBS; ++k)
                for (unsigned side = 0; side < 2; ++side)
                    if (bb_knob_pairs[k][side] == t) amount[k] = side ? (int)level[a] : -(int)level[a];
            bb_fx_set(amount, -1, 160);
            char name[48];
            snprintf(name, sizeof name, "knob %s %u", bb_knob_fx_names[t], level[a]);
            double rms = render(2, name, &peak, &clipped);
            check(name, rms, peak, clipped, dry * 0.05);   /* ROLL fades to 20% at full, as on the Pi */
        }
    /* The STRETCH knob at 100 plays at 35% speed: the play position falls behind the clock. */
    memset(amount, 0, sizeof amount); amount[2] = -100;
    bb_fx_set(amount, -1, 160);
    render(0.1, NULL, &peak, &clipped);
    uint32_t lag0 = e.clock - e.phase;
    render(1, NULL, &peak, &clipped);
    double lag = (double)(uint32_t)(e.clock - e.phase - lag0) / e.inc / FM1_SAMPLE_RATE;
    printf("knob STRETCH 100: falls %.2f s behind per second (expected 0.65)\n", lag);
    if (lag < 0.6 || lag > 0.7) { printf("FAIL: stretch speed\n"); ++failures; }
    amount[2] = 0;
    bb_fx_set(amount, -1, 160);
    render(0.2, NULL, &peak, &clipped);
    if (e.phase != e.clock) { printf("FAIL: knob STRETCH did not snap back onto the clock\n"); ++failures; }

    /* Every knob at once, both sides. */
    for (int side = -1; side <= 1; side += 2) {
        for (unsigned k = 0; k < BB_KNOBS; ++k) amount[k] = side * 60;
        bb_fx_set(amount, -1, 160);
        double rms = render(2, side < 0 ? "all left" : "all right", &peak, &clipped);
        check(side < 0 ? "all knobs left" : "all knobs right", rms, peak, clipped, dry * 0.02);
    }
    memset(amount, 0, sizeof amount);
    bb_fx_set(amount, -1, 160);
    render(3, NULL, &peak, &clipped);

    for (int pr = 0; pr < BB_PRESETS; ++pr) {
        bb_fx_set(amount, pr, 160);
        char name[48];
        snprintf(name, sizeof name, "preset %s", bb_preset_names[pr]);
        double rms = render(1.5, name, &peak, &clipped);
        unsigned grid = e.grid;
        if (!strcmp(bb_preset_names[pr], "STRETCH 75%")) {
            uint32_t l0 = e.clock - e.phase;
            render(1, NULL, &peak, &clipped);
            double l = (double)(uint32_t)(e.clock - e.phase - l0) / e.inc / FM1_SAMPLE_RATE;
            printf("preset STRETCH 75%%: falls %.2f s behind per second (expected 0.75)\n", l);
            if (l < 0.7 || l > 0.8) { printf("FAIL: stretch 75%% speed\n"); ++failures; }
        }
        bb_fx_set(amount, -1, 160);
        check(name, rms, peak, clipped, dry * 0.05);
        if (!strcmp(bb_preset_names[pr], "MANGLE 1/3") && grid != 12) { printf("FAIL: MANGLE 1/3 grid %u\n", grid); ++failures; }
        render(0.5, NULL, &peak, &clipped);
        if (e.phase != e.clock) { printf("FAIL: %s did not snap back onto the clock\n", name); ++failures; }
        if (e.grid != 16) { printf("FAIL: grid stayed %u after %s\n", e.grid, name); ++failures; }
    }
    printf(failures ? "FAIL (%d)\n" : "PASS\n", failures);
    return failures != 0;
}
