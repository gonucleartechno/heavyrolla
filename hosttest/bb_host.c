/* Host test of the HEAVY ROLLA engine and pack code (not part of the firmware).
 *
 *   cc -O2 -DFM1_HOST_TEST -I app -I sdk/include hosttest/bb_host.c -o /tmp/bb_host
 *   /tmp/bb_host pack.bin bar0_reference.raw out.wav
 *
 * Checks that bar 0 decodes bit-exactly against fm1codec.py (the reference raw
 * int16 file), then renders 8 bars of slice-chopped playback to a WAV. */
#include "../app/bb_engine.c"
#include "../app/bb_fx.c"
#include "../app/bb_pack.c"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static uint8_t flash[536576];
uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t offset, size_t bytes)
{
    return offset + bytes <= sizeof flash ? flash + offset : NULL;
}

static void put32(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put16(FILE *f, uint16_t v) { fwrite(&v, 2, 1, f); }

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: bb_host pack.bin reference.raw out.wav\n"); return 2; }
    memset(flash, 0xff, sizeof flash);
    FILE *f = fopen(argv[1], "rb");
    size_t n = fread(flash, 1, sizeof flash, f);
    fclose(f);
    static struct bb_pack pack;
    if (bb_pack_bind(&pack)) { fprintf(stderr, "FAIL: pack does not bind (%zu bytes)\n", n); return 1; }
    printf("pack: %u beats, %u-bit, %u Hz, %u frames/bar, %u bytes/bar, %u bytes\n",
           pack.count, pack.bits, pack.rate, pack.frames, pack.bar_bytes, pack.size);
    char name[13];
    float x, y;
    bb_anchor(&pack, 0, &x, &y, name);
    printf("anchor 0: %s at %.1f, %.1f\n", name, x, y);

    /* 1. Decoder against fm1codec.py. */
    bb_fx_init();
    bb_engine_bind(&pack);
    static int16_t ref[65536], got[65536];
    f = fopen(argv[2], "rb");
    size_t refn = fread(ref, 2, 65536, f);
    fclose(f);
    uint32_t sbs = (pack.frames + BB_SB_FRAMES - 1) / BB_SB_FRAMES, sb_bytes = pack.bar_bytes / sbs;
    int32_t h[4], w4[4];
    for (uint32_t sb = 0; sb < sbs; ++sb)
        for (unsigned g = 0; g < GROUPS; ++g)
            decode_group(pack.base + pack.bars_offset + sb * sb_bytes, g, h, w4, got + sb * BB_SB_FRAMES + g * GROUP);
    for (size_t i = 0; i < refn; ++i)
        if (got[i] != ref[i]) { printf("FAIL: decode differs at %zu (%d vs %d)\n", i, got[i], ref[i]); return 1; }
    printf("decode: bar 0 bit-exact with fm1codec.py (%zu samples)\n", refn);

    /* 2. Render 8 bars at 160 BPM, chopping between three beats. */
    uint16_t ids[BB_MIX] = {3, 7, 11};
    uint32_t w[BB_MIX] = {32768, 19661, 13107};
    bb_engine_weights(ids, w, 3, 0);
    bb_engine_tempo(160);
    bb_engine_play(1);
    unsigned blocks = (unsigned)(8 * 240.0 / 160 * FM1_SAMPLE_RATE / FM1_BLOCK_FRAMES);
    static int32_t out[FM1_BLOCK_WORDS];
    FILE *wav = fopen(argv[3], "wb");
    uint32_t bytes = blocks * FM1_BLOCK_FRAMES * 2;
    fwrite("RIFF", 1, 4, wav); put32(wav, 36 + bytes); fwrite("WAVEfmt ", 1, 8, wav);
    put32(wav, 16); put16(wav, 1); put16(wav, 1); put32(wav, FM1_SAMPLE_RATE); put32(wav, FM1_SAMPLE_RATE * 2);
    put16(wav, 2); put16(wav, 16); fwrite("data", 1, 4, wav); put32(wav, bytes);
    int peak = 0, regions_seen[256] = {0}, distinct = 0;
    double sum = 0;
    for (unsigned b = 0; b < blocks; ++b) {
        bb_render(out, FM1_BLOCK_FRAMES);
        int r = bb_engine_playing_region();
        if (r >= 0 && r < 256 && !regions_seen[r]++) ++distinct;
        for (unsigned i = 0; i < FM1_BLOCK_FRAMES; ++i) {
            int16_t s = (int16_t)(out[2 * i] / 256);
            if (out[2 * i] != out[2 * i + 1]) { printf("FAIL: channels differ\n"); return 1; }
            peak = abs(s) > peak ? abs(s) : peak;
            sum += (double)s * s;
            fwrite(&s, 2, 1, wav);
        }
    }
    fclose(wav);
    printf("render: %u blocks, peak %d, rms %.0f, beats heard %d (expected 3)\n",
           blocks, peak, sqrt(sum / (blocks * FM1_BLOCK_FRAMES)), distinct);
    if (distinct != 3 || peak == 0) { printf("FAIL\n"); return 1; }
    printf("PASS\n");
    return 0;
}
