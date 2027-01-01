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
static int flicker;                                      /* of the analogue readings */
void fm1_controls_read(struct fm1_controls *c) { *c = panel; if (flicker) { c->knob = (uint16_t)(500 + rand() % 3); c->battery = (uint16_t)(800 + rand() % 2); } memset(panel.encoders, 0, sizeof panel.encoders); }
void fm1_led_set(unsigned k, int on) { if (on) lights[k / 32] |= 1U << (k % 32); else lights[k / 32] &= ~(1U << (k % 32)); }
int bb_upload_poll(unsigned *p) { *p = 0; return BB_UPLOAD_IDLE; }
int groove_master_update(unsigned v) { (void)v; return 0; }

static const char *dir;
static FILE *audio;
static unsigned frame;
static int loudest;                                      /* of the last run() */
static double samples, daw, daw_bpm;                       /* a DAW sending MIDI clock, 0: none */
static void run(unsigned ms)
{
    loudest = 0;
    for (uint32_t end = clock_ms + ms; clock_ms < end;) {
        groove_screen_control();
        clock_ms += 25;
        for (samples += 25 * 44.1; samples >= FM1_BLOCK_FRAMES; samples -= FM1_BLOCK_FRAMES) {
            static int32_t out[FM1_BLOCK_WORDS];
            e.decoded_this_block = 0;
            bb_render(out, FM1_BLOCK_FRAMES);
            for (daw += daw_bpm * 24 / 60 * FM1_BLOCK_FRAMES / 44100; daw >= 1; --daw) { uint8_t tick = 0xf8; bb_sync_midi(1, &tick, 1); }
            if (e.decoded_this_block > e.decoded_peak) e.decoded_peak = e.decoded_this_block;
            for (unsigned i = 0; i < FM1_BLOCK_FRAMES; ++i) if (abs(out[2 * i] / 256) > loudest) loudest = abs(out[2 * i] / 256);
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
    const char *shots = dir = argc > 2 ? argv[2] : NULL;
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
    /* ROLL comes in on the second slow click and doubles within ten; back through centre it stops there. */
    int clicks = 0, on = 0, fast = 0;
    run(400);
    while (clicks < 80 && ui.fx_amount[1] < 100) { panel.encoders[KNOB2] = 1; run(150); ++clicks; if (!on && ui.fx_amount[1] > 0) on = clicks; if (!fast && ui.fx_amount[1] > BB_ROLL_FAST) fast = clicks; }
    printf("ROLL, turned slowly: on at click %d, 32nds at %d, all the way at %d\n", on, fast, clicks);
    CHECK(on == 2 && fast == 10 && ui.fx_amount[1] == 100);
    while (ui.fx_amount[1] > 0) { panel.encoders[KNOB2] = -1; run(50); }
    CHECK(ui.fx_amount[1] == 0 && ui.fx_turn[1] == 0);
    panel.encoders[KNOB2] = -4; run(50); CHECK(ui.fx_amount[1] == 0);     /* overshooting: still off, not MANGLE */
    run(500);
    clicks = 0; while (clicks < 20 && !ui.fx_amount[1]) { panel.encoders[KNOB2] = -1; run(150); ++clicks; }
    CHECK(clicks == 6 && ui.fx_amount[1] < 0);
    panel.buttons = BUTTON(EDIT); run(100); panel.buttons = 0;
    run(1500);
    turn(KNOB_PRESETS, -10); CHECK(ui.bpm < 160); run(1000);
    panel.keys = 1U << black_keys[3]; run(100); panel.keys = 0; run(2500);
    CHECK(ui.near >= 0 && ui.x == ui.spots[3].x / 10.0f);
    /* Juggling: a break starts on the next 16th, wherever the bar is, and the
     * bar carries on as if nothing had happened. */
    unsigned before = e.decoded_peak;                       /* at PLAY: a whole 16th at once */
    e.decoded_peak = 0;
    double worst = 0;
    for (unsigned i = 0; i < 40; ++i) {
        run(75 + 25 * (i % 7));
        unsigned key = (i * 5) % BB_SPOTS;
        uint32_t clock0 = e.clock, bar0 = e.clock_bar;
        uint32_t t0 = clock_ms;
        panel.keys = 1U << black_keys[key];
        int want = -1, waited = 0;
        for (; waited < 400; waited += 25) {
            run(25); panel.keys = 0;
            if (want < 0) {                                  /* the beat nearest the spot */
                float best = 1e9f;
                for (unsigned a = 0; a < pack.count; ++a) if (dist(a) < best) { best = dist(a); want = (int)a; }
            }
            if (bb_engine_playing_region() == want) break;
        }
        CHECK(waited < 150);
        if (waited + 25 > worst) worst = waited + 25;
        double bars = (e.clock_bar - bar0) + ((double)e.clock - clock0) / 4294967296.0, expected = (clock_ms - t0) / 1000.0 * ui.bpm / 240;
        CHECK(bars - expected < 0.01 && expected - bars < 0.01);
        CHECK(e.phase == e.clock);
    }
    printf("juggling: new break heard within %.0f ms at %u BPM (a 16th is %.0f ms); most decoded in a block: %u samples (starting to play: %u)\n",
           worst, ui.bpm, 15000.0 / ui.bpm, e.decoded_peak, before);
    CHECK(e.decoded_peak <= before);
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
    CHECK(ui.x == x && ui.y == y && erases == 1);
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
    /* A DAW: Start brings the title down, its tempo rules, Stop brings it back. */
    if (ui.playing) { panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; }
    run(1500); CHECK(!ui.started);
    uint8_t transport = 0xfa;
    daw_bpm = 174; daw = 0.999; bb_sync_midi(1, &transport, 1); run(2500);
    CHECK(ui.started && ui.playing && ui.bpm == 174 && ui.synced == 174);
    turn(KNOB_PRESETS, 5); CHECK(ui.bpm == 174 && !strcmp(ui.word.text, "SYNC"));
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(900); CHECK(!ui.playing && !ui.started);
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(900); CHECK(ui.playing && ui.started);
    /* Its notes are the keys, its controllers the knobs. */
    { uint8_t n1[3] = {0x90, BB_NOTE_FIRST + 8, 100}; bb_sync_midi(1, n1, 3); run(200);
      CHECK(ui.x == ui.spots[3].x / 10.0f && ui.y == ui.spots[3].y / 10.0f && ui.word.sign == BB_SIGN_WARP);
      float bd = 1e9f; int want = -1; for (unsigned q = 0; q < pack.count; ++q) if (dist(q) < bd) { bd = dist(q); want = (int)q; }
      CHECK(bb_engine_playing_region() == want);
      uint8_t f1[3] = {0x90, BB_NOTE_FIRST + 0, 100}, f0[3] = {0x80, BB_NOTE_FIRST + 0, 0};
      bb_sync_midi(1, f1, 3); run(300); CHECK(fx.held == 0 && ui.word.sign == BB_SIGN_BRAKE);
      bb_sync_midi(1, f0, 3); run(300); CHECK(fx.held == -1);
      static const uint8_t v[] = {0, 40, 61, 62, 64, 66, 67, 100, 127}; int was = -101;
      for (unsigned q = 0; q < sizeof v; ++q) { uint8_t c[3] = {0xb3, 21, v[q]}; bb_sync_midi(1, c, 3); run(50); CHECK(ui.fx_amount[1] >= was); was = ui.fx_amount[1]; if (!q) CHECK(was == -100); if (v[q] >= 62 && v[q] <= 66) CHECK(was == 0); }
      CHECK(was == 100); turn(KNOB2, -2); CHECK(ui.fx_amount[1] < 100 && ui.fx_amount[1] > 80);
      uint8_t c[3] = {0xb0, 21, 64}; bb_sync_midi(1, c, 3); run(50); CHECK(ui.fx_amount[1] == 0);
      uint8_t bl[3] = {0xb0, 24, 127}; bb_sync_midi(1, bl, 3); run(50); CHECK(ui.blend == 100); bl[2] = 32; bb_sync_midi(1, bl, 3); run(50); }
    transport = 0xfc; bb_sync_midi(1, &transport, 1); run(900); CHECK(!ui.playing && !ui.started);
    daw_bpm = 0; run(900); CHECK(!ui.synced && ui.bpm == 174);
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(900); CHECK(ui.playing);
    turn(KNOB_PRESETS, 1); CHECK(ui.bpm == 175);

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

    /* The siren on its own: KNOB4 sounds at the logo, and carries on through PLAY and stop. */
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(1200);
    CHECK(!ui.started); run(2000); CHECK(loudest == 0);
    if (shots) { dir = shots; frame = 9000; }
    turn(KNOB4, 20); run(300); CHECK(loudest > 2000 && !ui.started && !ui.playing && ui.fx_amount[3] > 0 && ui.word.sign == BB_SIGN_SIREN_FAST);
    int alone = loudest;
    run(2000); CHECK(loudest > alone / 2); dir = NULL;
    turn(KNOB1, 20); turn(KNOB2, 20); turn(KNOB3, 20); CHECK(!ui.fx_amount[0] && !ui.fx_amount[1] && !ui.fx_amount[2] && !ui.started);
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(600); CHECK(ui.playing && ui.fx_amount[3] > 0 && loudest > 2000);
    panel.buttons = BUTTON(PLAY); run(100); panel.buttons = 0; run(600); CHECK(!ui.playing); run(1500); CHECK(loudest > alone / 2);
    panel.buttons = BUTTON(EDIT); run(100); panel.buttons = 0; CHECK(!ui.started && !ui.fx_amount[3]);
    run(600); int echo = loudest; run(4000); run(500); printf("siren alone: %d, its echo after EDIT: %d, 5 s later: %d\n", alone, echo, loudest);
    CHECK(echo > 0 && echo < alone && loudest == 0);
    turn(KNOB4, -20); CHECK(ui.word.sign == BB_SIGN_SIREN_SLOW && ui.fx_amount[3] < 0); run(500); CHECK(loudest > 2000);
    while (ui.fx_amount[3]) turn(KNOB4, 1);
    run(4000); run(500); CHECK(loudest == 0 && !ui.started);
    { uint8_t c[3] = {0xb0, 23, 110}; bb_sync_midi(1, c, 3); run(300); CHECK(loudest > 800); run(1500); CHECK(loudest > 1500 && !ui.started);   /* at once, then its echo joins in */ c[2] = 64; bb_sync_midi(1, c, 3); run(4500); run(500); CHECK(loudest == 0); }
    panel.buttons = BUTTON(EDIT); run(100); panel.buttons = 0; CHECK(ui.started);     /* with no siren, EDIT starts like any button */

    /* Power-on: PLAY starts on any of the named beats, and later from where it stopped. */
    static unsigned times[256]; unsigned same_as_last = 0, different = 0, most = 0, ways = 0; int last = -1;
    flicker = 1;
    for (unsigned n = 0; n < 720; ++n) {
        bb_engine_play(0); clock_ms = 1000; groove_screen_init();
        run(3000); CHECK(!ui.started);
        int at = -1;
        panel.buttons = BUTTON(PLAY); run(25);
        for (unsigned i = 0; i < pack.count; ++i) if (dist(i) < 0.001f) at = (int)i;
        CHECK(ui.playing && at >= 0);
        if (at < 0) break;
        char called[13]; float nx, ny; bb_anchor(&pack, (unsigned)at, &nx, &ny, called); CHECK(called[0]);
        CHECK(bb_engine_playing_region() == at || ui.blend > 0);
        uint16_t ids[BB_MIX]; uint32_t w[BB_MIX]; unsigned k = mix_at(ui.x, ui.y, ids, w), known = 0;
        for (unsigned i = 0; i < k; ++i) known |= ids[i] == bb_engine_playing_region() && w[i];
        CHECK(known);                                        /* heard from the very first 16th */
        different += !times[at]++; same_as_last += at == last; last = at; ways |= 1U << (unsigned)(ui.heading / 45);
        if (times[at] > most) most = times[at];
        panel.buttons = 0; run(50);
    }
    printf("720 starts, PLAY always after 3 s: %u different named beats, one of them %u times; %u times the same twice running\n", different, most, same_as_last);
    unsigned named = 0; for (unsigned i = 0; i < pack.count; ++i) { char c[13]; float nx, ny; bb_anchor(&pack, i, &nx, &ny, c); named += c[0] != 0; }
    CHECK(named == 40 && different == named && most < 36 && ways == 255 && same_as_last < 36);
    panel.buttons = BUTTON(GLO); run(600); panel.buttons = 0; run(400); x = ui.x; y = ui.y;
    panel.buttons = BUTTON(PLAY); run(50); panel.buttons = 0; run(3000); panel.buttons = BUTTON(PLAY); run(50); panel.buttons = 0;
    CHECK(ui.playing && ui.x == x && ui.y == y);
    printf(failures ? "FAIL (%d)\n" : "PASS: %u frames\n", failures ? failures : frame);
    return failures != 0;
}
