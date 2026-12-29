/* Host render of the HEAVY ROLLA view (not part of the firmware).
 *
 *   cc -O2 -DFM1_HOST_TEST -I app -I sdk/include hosttest/bb_view_host.c -o /tmp/bb_view_host
 *   /tmp/bb_view_host pack.bin out_dir
 *
 * Writes PPM frames of the title, every FX drawing and the driving view, as
 * they would be sent to the screen, at 100 ms steps. */
#include "../app/bb_view.c"
#include "../app/bb_pack.c"
#include <stdio.h>
#include <stdlib.h>

static uint8_t flash[536576];
static uint16_t screen[FM1_SCREEN_WIDTH * FM1_SCREEN_HEIGHT];
static uint32_t clock_ms;
uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t o, size_t b) { return o + b <= sizeof flash ? flash + o : NULL; }
uint32_t fm1_millis(void) { return clock_ms; }
int fm1_screen_blit(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *p, size_t n)
{
    (void)n;
    for (unsigned j = 0; j < h; ++j) memcpy(screen + (y + j) * FM1_SCREEN_WIDTH + x, p + j * w, w * 2);
    return 0;
}
int fm1_screen_submit(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t *p, size_t n) { return fm1_screen_blit(x, y, w, h, p, n); }
int fm1_screen_pending(void) { return 0; }

static const char *dir;
static void shot(const struct bb_view *v, const char *name, unsigned i)
{
    while (!bb_view_step(v, NULL)) {}
    char path[512];
    snprintf(path, sizeof path, "%s/%s_%02u.ppm", dir, name, i);
    FILE *out = fopen(path, "wb");
    fprintf(out, "P6\n%d %d\n255\n", FM1_SCREEN_WIDTH, FM1_SCREEN_HEIGHT);
    for (unsigned p = 0; p < FM1_SCREEN_WIDTH * FM1_SCREEN_HEIGHT; ++p) {
        uint16_t c = screen[p];
        uint8_t rgb[3] = {(uint8_t)((c >> 11) << 3), (uint8_t)(((c >> 5) & 63) << 2), (uint8_t)((c & 31) << 3)};
        fwrite(rgb, 1, 3, out);
    }
    fclose(out);
    clock_ms += 100;
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    dir = argv[2];
    memset(flash, 0xff, sizeof flash);
    FILE *f = fopen(argv[1], "rb");
    if (!f || !fread(flash, 1, sizeof flash, f)) return 1;
    fclose(f);
    static struct bb_pack pack;
    if (bb_pack_bind(&pack)) { printf("FAIL: pack\n"); return 1; }
    bb_view_init(&pack);
    while (bb_view_build(0) < 100) {}
    float x, y, s, c, heading = 120;
    bb_anchor(&pack, 12, &x, &y, NULL);
    sin_cos(heading * 0.017453293f, &s, &c);
    struct bb_view v = {x - s * 14, y - c * 14, heading, 0, 0, 0, {NULL, 0, 0, -1, 0}, {NULL, 0, 0, -1, 0}, {0}, 0, 0, -1};
    v.title = 1;
    for (unsigned i = 0; i < 44; ++i) {
        v.title_ms = i * 100; v.title_out_ms = i < 38 ? -1 : (int)(i - 38) * 100;
        v.x += s * 0.2f; v.y += c * 0.2f;
        shot(&v, "title", i);
    }
    v.title = 0;
    for (unsigned w = 0; w <= BB_SIGN_BLEND; ++w)
        for (unsigned i = 0; i < 14; ++i) {
            struct bb_word word = {w ? "" : "160", (enum bb_sign)w, i * 100 + 40, i < 12 ? -1 : (int)(i - 12) * 100 + 60, (int)i * 9};
            v.word = word;
            struct bb_word place = {w ? NULL : "SHAKE-A-CAN", BB_SIGN_TEXT, i * 100, -1, 0};
            v.place = place;
            char name[16];
            snprintf(name, sizeof name, "w%02u", w);
            shot(&v, name, i);
        }
    printf("PASS\n");
    return 0;
}
