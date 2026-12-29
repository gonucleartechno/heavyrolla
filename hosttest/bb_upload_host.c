/* Host test of the pack upload (not part of the firmware).
 *
 *   node tools/upload_frames.js pack.bin frames.bin   (length-prefixed SysEx frames)
 *   cc -O2 -DFM1_HOST_TEST -I app -I sdk/include hosttest/bb_upload_host.c -o /tmp/bb_upload_host
 *   /tmp/bb_upload_host pack.bin frames.bin
 *
 * Feeds the frames through bb_sysex + bb_upload_poll with a simulated flash,
 * drops one DATA frame once (the host's resend path), and checks the flash
 * ends up holding the pack, that sector 0 was written last, and that
 * bb_pack_bind accepts it. */
#include "../app/bb_upload.c"
#include "../app/bb_pack.c"
#include <stdio.h>
#include <stdlib.h>

static uint8_t flash[536576];
static int writes_after_header, header_written, replies, last_cmd, last_ok;
static uint32_t now_ms, last_value;
uint32_t fm1_millis(void) { return now_ms; }
uint32_t fm1_flash_size(void) { return sizeof flash; }
const uint8_t *fm1_flash_map(uint32_t offset, size_t bytes) { return offset + bytes <= sizeof flash ? flash + offset : NULL; }
int fm1_flash_erase(uint32_t offset) { if (offset % 4096) return -1; memset(flash + offset, 0xff, 4096); return 0; }
int fm1_flash_write(uint32_t offset, const void *data, size_t bytes)
{
    if (header_written) ++writes_after_header;
    if (offset == 0) header_written = 1;
    memcpy(flash + offset, data, bytes);
    return 0;
}
int fm1_midi_send(const uint8_t *m, size_t n)
{
    (void)n;
    ++replies; last_cmd = m[4] & 0x3f; last_ok = m[5] == 0;
    last_value = m[6] | m[7] << 7 | m[8] << 14 | (uint32_t)m[9] << 21;
    return 0;
}
void bb_engine_bind(const struct bb_pack *pack) { (void)pack; }
void bb_ui_pack_changed(void) {}

static void send(const uint8_t *m, unsigned n)
{
    if (!bb_sysex(m, n)) { printf("FAIL: frame not accepted\n"); exit(1); }
    now_ms += 2;
    bb_upload_poll(NULL);
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    static uint8_t pack[536576], frames[2000000];
    FILE *f = fopen(argv[1], "rb"); size_t pn = fread(pack, 1, sizeof pack, f); fclose(f);
    f = fopen(argv[2], "rb"); size_t fn = fread(frames, 1, sizeof frames, f); fclose(f);
    memset(flash, 0x5a, sizeof flash);                      /* an old pack's leftovers */
    /* Index the frames: BEGIN, DATA by sector, END. */
    static const uint8_t *msg[4000];
    static unsigned len[4000];
    unsigned count = 0;
    for (size_t at = 0; at + 2 <= fn && count < 4000; ++count) {
        len[count] = frames[at] | frames[at + 1] << 8;
        msg[count] = frames + at + 2;
        at += 2 + len[count];
    }
    /* Behave like upload.html: BEGIN, then each sector until it is acknowledged, then END.
     * The first frame of sector 5 is lost on the first try. */
    send(msg[0], len[0]);
    if (last_cmd != 1 || !last_ok) { printf("FAIL: BEGIN not acknowledged\n"); return 1; }
    unsigned i = 1, tries_total = 0;
    while (i < count - 1) {
        uint32_t sector = (msg[i][5] | msg[i][6] << 7 | msg[i][7] << 14) / 4096;
        unsigned first = i;
        while (i < count - 1 && (uint32_t)(msg[i][5] | msg[i][6] << 7 | msg[i][7] << 14) / 4096 == sector) ++i;
        for (int attempt = 0; attempt < 3; ++attempt) {
            ++tries_total;
            for (unsigned k = first; k < i; ++k) {
                if (sector == 5 && attempt == 0 && k == first) continue;
                send(msg[k], len[k]);
            }
            if (last_cmd == 2 && last_ok && last_value == sector) break;
        }
        if (!(last_cmd == 2 && last_ok && last_value == sector)) { printf("FAIL: sector %u never acknowledged\n", sector); return 1; }
    }
    send(msg[count - 1], len[count - 1]);
    printf("frames %u, sector sends %u (one resend expected), ", count, tries_total);
    for (int i = 0; i < 4; ++i) bb_upload_poll(NULL);
    unsigned percent = 0;
    int state = bb_upload_poll(&percent);
    printf("replies %d, last reply cmd %d ok %d, state %d, %u%%\n", replies, last_cmd, last_ok, state, percent);
    if (state != BB_UPLOAD_DONE) { printf("FAIL: upload did not finish\n"); return 1; }
    if (memcmp(flash, pack, pn)) { printf("FAIL: flash differs from the pack\n"); return 1; }
    if (writes_after_header) { printf("FAIL: sector 0 was not written last\n"); return 1; }
    struct bb_pack bound;
    if (bb_pack_bind(&bound)) { printf("FAIL: uploaded pack does not bind\n"); return 1; }
    printf("PASS: %zu bytes uploaded, header written last, pack binds (%u beats)\n", pn, bound.count);
    return 0;
}
