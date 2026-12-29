/* Host run of the whole HEAVY ROLLA app: panel script -> UI, engine and view
 * (not part of the firmware).
 *
 *   cc -O2 -DFM1_HOST_TEST -I app -I app/synth -I sdk/include hosttest/bb_ui_host.c -o /tmp/bb_ui_host
 *   /tmp/bb_ui_host pack.bin [out_dir]
 *
 * Presses buttons and turns knobs on a timeline, checks the tank and FX do
 * what they should, and writes the screen every 100 ms as PPM frames and the
 * sound as audio.raw (mono s16, 44.1 kHz). */
#include "../app/bb_view.c"
#undef fb
#undef band
#include "../app/bb_pack.c"
#include "../app/bb_engine.c"
#include "../app/bb_fx.c"
#include "../app/bb_font.c"
#include "../app/bb_spots.c"
#define wrap ui_wrap
#define rnd ui_rnd
#include "../app/bb_ui.c"
#include <stdio.h>
#include <stdlib.h>

static uint8_t flash[536576];
static uint16_t screen[240 * 240];
static uint32_t clock_ms;
static struct fm1_controls panel;
static uint32_t lights[2];
uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t o, size_t b) { return o + b <= sizeof flash ? flash + o : NULL; }
int fm1_flash_read(uint32_t o, void *d, size_t n) { memcpy(d, flash + o, n); return 0; }
static unsigned erases;
int fm1_flash_erase(uint32_t o) { memset(flash + o, 0xff, 4096); ++erases; return 0; }
int fm1_flash_write(uint32_t o, const void *d, size_t n)
{
    const uint8_t *p = d;
    for (size_t i = 0; i < n; ++i) if (p[i] & ~flash[o + i]) return FM1_FLASH_NEEDS_ERASE;
    memcpy(flash + o, d, n);
    return 0;
}
uint32_t fm1_millis(void) { return clock_ms; }
int fm1_screen_blit(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *p, size_t n)
{ (void)n; for (unsigned j = 0; j < h; ++j) memcpy(screen + (y + j) * 240 + x, p + j * w, w * 2); return 0; }
int fm1_screen_submit(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t *p, size_t n) { return fm1_screen_blit(x, y, w, h, p, n); }
int fm1_screen_pending(void) { return 0; }
void fm1_screen_init(void) {}
void fm1_screen_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t c) { for (unsigned j = y; j < y + h; ++j) for (unsigned i = x; i < x + w; ++i) screen[j * 240 + i] = c; }
void fm1_controls_init(void) {}
void fm1_controls_read(struct fm1_controls *c) { *c = panel; memset(panel.encoders, 0, sizeof panel.encoders); }
void fm1_led_set(unsigned k, int on) { if (on) lights[k / 32] |= 1U << (k % 32); else lights[k / 32] &= ~(1U << (k % 32)); }
int bb_upload_poll(unsigned *p) { *p = 0; return BB_UPLOAD_IDLE; }
int groove_master_update(unsigned v) { (void)v; return 0; }

static const char *dir;
static FILE *audio;
static unsigned frame;
static double samples;
static void run(unsigned ms)
{
    for (uint32_t end = clock_ms + ms; clock_ms < end;) {
        groove_screen_control();
        clock_ms += 25;
        for (samples += 25 * 44.1; samples >= FM1_BLOCK_FRAMES; samples -= FM1_BLOCK_FRAMES) {
            static int32_t out[FM1_BLOCK_WORDS];
            bb_render(out, FM1_BLOCK_FRAMES);
            for (unsigned i = 0; audio && i < FM1_BLOCK_FRAMES; ++i) { int16_t v = (int16_t)(out[2 * i] / 256); fwrite(&v, 2, 1, audio); }
        }
        if (dir && clock_ms % 100 == 0) {
            char path[512];
            snprintf(path, sizeof path, "%s/f%04u.ppm", dir, frame++);
            FILE *f = fopen(path, "wb");
            fprintf(f, "P6\n240 240\n255\n");
            for (unsigned p = 0; p < 240 * 240; ++p) {
                uint8_t rgb[3] = {(uint8_t)((screen[p] >> 11) << 3), (uint8_t)(((screen[p] >> 5) & 63) << 2), (uint8_t)((screen[p] & 31) << 3)};
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
        }
    }
}
static void turn(unsigned knob, int detents) { int s = detents < 0 ? -1 : 1; for (; detents; detents -= s) { panel.encoders[knob] = (int16_t)s; run(50); } }
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    dir = argc > 2 ? argv[2] : NULL;
    memset(flash, 0xff, sizeof flash);
    FILE *f = fopen(argv[1], "rb"); if (!f || !fread(flash, 1, sizeof flash, f)) return 1; fclose(f);
    if (dir) { char p[512]; snprintf(p, sizeof p, "%s/audio.raw", dir); audio = fopen(p, "wb"); }
    clock_ms = 1000;
    groove_screen_init();
    run(9500);
    CHECK(!ui.started && !ui.playing);
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(1200);
    CHECK(ui.started && ui.playing);
    CHECK(ui.speed == 0);

    float x = ui.x, y = ui.y, h = ui.heading;
    panel.buttons = BUTTON(GLO); run(1500);
    CHECK(ui.speed == 1 && (ui.x != x || ui.y != y) && ui.heading == h);
    panel.buttons = BUTTON(GLO) | BUTTON(OCT_UP); run(700);
    CHECK(ui_wrap(ui.heading - h, 0, 360) > 30 && ui_wrap(ui.heading - h, 0, 360) < 90);
    panel.buttons = BUTTON(OCT_DOWN); run(500);
    CHECK(ui.speed == 0);
    panel.buttons = 0; run(400);
    x = ui.x; y = ui.y; h = ui.heading; run(500);
    CHECK(ui.x == x && ui.y == y && ui.heading == h);         /* parked: stays on its beat */
    panel.buttons = BUTTON(REC); run(500);
    CHECK(ui.speed == -BACK_SHARE);
    panel.buttons = 0; run(400);

    static const unsigned tour[] = {0, 1, 2, 4, 5, 6, 7, 9, 10, 12, 14, 15};
    for (unsigned i = 0; i < sizeof tour / sizeof tour[0]; ++i) {
        panel.keys = 1U << white_keys[tour[i]]; run(1100);
        CHECK(ui.preset == (int)tour[i] && ui.word.sign == preset_signs[tour[i]].sign);
        panel.keys = 0; run(300);
        CHECK(ui.preset == -1);
    }
    for (unsigned k = 0; k < BB_KNOBS; ++k) {
        turn(KNOB1 + k, 14); CHECK(ui.fx_amount[k] > 20);
        turn(KNOB1 + k, -45); CHECK(ui.fx_amount[k] < 0);
        run(300);
    }
    panel.buttons = BUTTON(EDIT); run(100); panel.buttons = 0;
    for (unsigned k = 0; k < BB_KNOBS; ++k) CHECK(ui.fx_amount[k] == 0);
    turn(KNOB1, 14); CHECK(ui.fx_amount[0] > 0);
    while (ui.fx_amount[0]) turn(KNOB1, -1);
    turn(KNOB1, -4); CHECK(ui.fx_amount[0] == 0);           /* overshooting still lands on off */
    run(500);
    for (int i = 0; i < 4; ++i) { turn(KNOB1, -1); run(150); }
    CHECK(ui.fx_amount[0] == 0);                             /* and a nudge later does nothing */
    for (int i = 0; i < 6; ++i) { turn(KNOB1, -1); run(150); }
    CHECK(ui.fx_amount[0] < 0);
    panel.buttons = BUTTON(EDIT); run(100); panel.buttons = 0;
    run(1500);
    turn(KNOB_PRESETS, -10); CHECK(ui.bpm < 160); run(1000);
    panel.keys = 1U << black_keys[3]; run(100); panel.keys = 0; run(2500);
    CHECK(ui.pending_spot == -1 && ui.near >= 0 && ui.x == ui.spots[3].x / 10.0f);
    /* Drive off, SAVE and pick a slot, jump away and back. */
    panel.buttons = BUTTON(GLO); run(1200); panel.buttons = 0; run(500);
    x = ui.x; y = ui.y;
    memset(flash + sizeof flash - 4096, 0x5a, 4096);         /* another firmware's leftovers */
    panel.buttons = BUTTON(SAVE); run(100); panel.buttons = 0; run(300);
    CHECK(ui.saving && !strcmp(ui.word.text, "SELECT SLOT") && (lights[0] >> (14 + black_keys[2]) & 1U));
    panel.buttons = BUTTON(SAVE); run(100); panel.buttons = 0; run(300);
    CHECK(!ui.saving && !(lights[0] >> (14 + black_keys[2]) & 1U));      /* pressed again: never mind */
    panel.buttons = BUTTON(SAVE); run(100); panel.buttons = 0; run(1200);
    panel.keys = 1U << black_keys[5]; run(100); CHECK(ui.word.sign == BB_SIGN_SAVE && !ui.saving); panel.keys = 0; run(1200);
    CHECK(ui.pending_spot == -1 && ui.x == x && ui.y == y && erases == 1);
    panel.keys = 1U << black_keys[0]; run(100); panel.keys = 0; run(2000);
    CHECK(ui.x != x);
    panel.keys = 1U << black_keys[5]; run(100); panel.keys = 0; run(2000);
    CHECK(ui.x - x < 0.11f && x - ui.x < 0.11f && ui.y - y < 0.11f && y - ui.y < 0.11f);
    struct bb_spot kept = ui.spots[5];
    for (int i = 0; i < 45; ++i) { panel.buttons = BUTTON(SAVE); run(50); panel.buttons = 0; panel.keys = 1U << black_keys[6]; run(50); panel.keys = 0; run(50); }
    CHECK(erases == 1);                                      /* saving while playing never erases */
    panel.buttons = BUTTON(HOME); run(100); panel.buttons = 0; run(1500);
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(800);
    CHECK(!ui.playing && !ui.started && !lights[0] && !lights[1]);      /* back at the logo */
    run(4000);
    x = ui.x; y = ui.y; h = ui.heading;
    unsigned colour = ui.theme;
    turn(KNOB_SELECT, 1); CHECK(ui.theme != colour && !ui.started);
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(900);
    CHECK(ui.playing && ui.x == x && ui.y == y && ui.heading == h);     /* and on from where it was */
    colour = ui.theme;
    panel.buttons = BUTTON(HOME); run(100); panel.buttons = 0; run(1200);
    CHECK(ui.theme == colour);
    if (audio) fclose(audio);
    dir = NULL; audio = NULL;
    groove_screen_init();                                    /* power off and on */
    CHECK(!memcmp(&ui.spots[5], &kept, sizeof kept) && erases == 2);
    groove_screen_init();
    CHECK(!memcmp(&ui.spots[5], &kept, sizeof kept) && erases == 2);
    /* SAVE held while switching on: the originals are back, for good. */
    clock_ms += 26 - clock_ms % 2;                            /* an even millisecond, then an odd one below */
    panel.buttons = BUTTON(SAVE);
    groove_screen_init(); run(1500);
    CHECK(!ui.started && !strcmp(ui.word.text ? ui.word.text : "", "SLOTS RESET") && memcmp(&ui.spots[5], &kept, sizeof kept));
    panel.buttons = 0; run(3000);
    CHECK(!ui.started);
    struct bb_spot original = ui.spots[5];
    groove_screen_init(); run(3000);
    CHECK(!memcmp(&ui.spots[5], &original, sizeof original));
    panel.buttons = BUTTON(SAVE); run(100); panel.buttons = 0; run(100);
    CHECK(ui.started && ui.playing);                          /* later, SAVE just starts like any button */
    printf(failures ? "FAIL (%d)\n" : "PASS: %u frames\n", failures ? failures : frame);
    return failures != 0;
}
