/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Pack upload over SysEx (USB or BLE MIDI), from FM1/packs/upload.html.
 *
 * Frames are F0 7D 42 42 <cmd> <payload> F7 (7D: non-commercial id, "BB").
 * Numbers are five 7-bit groups, least significant first; data bytes are
 * MIDI 7-in-8 packed (a byte of high bits, then up to seven low-7 bytes).
 *   host  1 BEGIN <length>             device 41 <status> <sectors>
 *   host  2 DATA  <offset> <256 bytes> device 42 <status> <sector> when a sector is complete
 *   host  3 END   <crc32>              device 43 <status> <crc32 seen>
 * The host sends one 4 KB sector, then waits for its acknowledgement (and
 * resends it on a timeout). Sector 0 (the header) is held in RAM and written
 * last, after the CRC over the whole pack matches: a pack is only valid once
 * complete, and BEGIN erases sector 0 first, so an interrupted upload leaves
 * no half pack behind. The last sector of the user flash is not used. */
#include "bb.h"
#include "fm1_device.h"
#include <string.h>

enum { SECTOR = FM1_FLASH_SECTOR_BYTES, CHUNK = 256, CHUNKS = SECTOR / CHUNK, SLOTS = 24, SLOT = 320,
       BEGIN = 1, DATA = 2, END = 3, TIMEOUT_MS = 15000 };

/* Filled by the routing task, drained by the control task. */
static uint8_t ring[SLOTS][SLOT];
static uint16_t ring_len[SLOTS];
static volatile uint8_t head, tail;

static struct {
    int state;
    uint32_t total, sectors, expected, crc, last_ms;
    uint32_t have;
    uint8_t sec[SECTOR], sec0[SECTOR];
    uint8_t reply[12];
    uint8_t reply_len;
} u;

int bb_sysex(const uint8_t *m, size_t n)
{
    if (n < 7 || m[0] != 0xf0 || m[1] != 0x7d || m[2] != 0x42 || m[3] != 0x42) return 0;
    uint8_t next = (uint8_t)((head + 1) % SLOTS);
    if (next == tail || n > SLOT) return 1;     /* dropped: the host resends the sector */
    memcpy(ring[head], m, n);
    ring_len[head] = (uint16_t)n;
    head = next;
    return 1;
}

static uint32_t num7(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 7 | (uint32_t)p[2] << 14 | (uint32_t)p[3] << 21 | (uint32_t)p[4] << 28;
}
static void reply(unsigned cmd, unsigned status, uint32_t value)
{
    uint8_t *r = u.reply;
    r[0] = 0xf0; r[1] = 0x7d; r[2] = 0x42; r[3] = 0x42; r[4] = (uint8_t)(0x40 | cmd); r[5] = (uint8_t)status;
    for (unsigned i = 0; i < 5; ++i) r[6 + i] = (uint8_t)((value >> (7 * i)) & 0x7f);
    r[11] = 0xf7;
    u.reply_len = 12;
}
static uint32_t crc32(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (unsigned k = 0; k < 8; ++k) crc = crc >> 1 ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}
static unsigned unpack7(const uint8_t *in, size_t n, uint8_t *out, unsigned max)
{
    unsigned o = 0;
    for (size_t i = 0; i < n && o < max;) {
        uint8_t high = in[i++];
        for (unsigned k = 0; k < 7 && i < n && o < max; ++k) out[o++] = (uint8_t)(in[i++] | ((high >> k) & 1U) << 7);
    }
    return o;
}
static uint32_t sector_bytes(uint32_t sector)
{
    uint32_t left = u.total - sector * SECTOR;
    return left < SECTOR ? left : SECTOR;
}
static int write_sector(uint32_t offset, const uint8_t *data)
{
    int r = fm1_flash_erase(offset);
    if (!r) r = fm1_flash_write(offset, data, SECTOR);
    return r;
}

/* Returns 0 to keep the frame for a retry (Flash busy), 1 when consumed. */
static int handle(const uint8_t *m, size_t n)
{
    unsigned cmd = m[4];
    const uint8_t *p = m + 5;
    size_t len = n - 6;                         /* without header and F7 */
    if (cmd == BEGIN && len >= 5) {
        uint32_t total = num7(p), limit = fm1_flash_size() - SECTOR;
        if (fm1_flash_size() < 2 * SECTOR || total < SECTOR || total > limit) {
            u.state = BB_UPLOAD_FAILED; reply(BEGIN, 1, limit); return 1;
        }
        bb_engine_bind(NULL);                   /* stop reading the flash before writing it */
        int r = fm1_flash_erase(0);
        if (r == FM1_FLASH_BUSY) return 0;
        if (r) { u.state = BB_UPLOAD_FAILED; reply(BEGIN, 1, 0); return 1; }
        u.total = total;
        u.sectors = (total + SECTOR - 1) / SECTOR;
        u.expected = 0; u.have = 0;
        memset(u.sec, 0xff, SECTOR); memset(u.sec0, 0xff, SECTOR);
        u.state = BB_UPLOAD_RUNNING;
        bb_ui_pack_changed();
        reply(BEGIN, 0, u.sectors);
        return 1;
    }
    if (u.state != BB_UPLOAD_RUNNING) return 1;
    if (cmd == DATA && len > 5) {
        uint32_t offset = num7(p), sector = offset / SECTOR, at = offset % SECTOR;
        if (sector < u.expected) { reply(DATA, 0, sector); return 1; }   /* our ack was lost */
        if (sector != u.expected || at % CHUNK) return 1;
        uint8_t *dst = sector ? u.sec : u.sec0;
        unpack7(p + 5, len - 5, dst + at, CHUNK);
        u.have |= 1U << (at / CHUNK);
        unsigned need = (sector_bytes(sector) + CHUNK - 1) / CHUNK;
        if (u.have != (need >= 32 ? ~0U : (1U << need) - 1U)) return 1;
        if (sector) {
            int r = write_sector(sector * SECTOR, u.sec);
            if (r == FM1_FLASH_BUSY) { u.have &= ~(1U << (at / CHUNK)); return 0; }
            if (r) { u.state = BB_UPLOAD_FAILED; reply(DATA, 1, sector); return 1; }
            memset(u.sec, 0xff, SECTOR);
        }
        reply(DATA, 0, sector);
        u.expected = sector + 1;
        u.have = 0;
        return 1;
    }
    if (cmd == END && len >= 5) {
        uint32_t want = num7(p);
        if (u.expected != u.sectors) { reply(END, 1, 0); return 1; }
        const uint8_t *rest = u.total > SECTOR ? fm1_flash_map(SECTOR, u.total - SECTOR) : NULL;
        uint32_t crc = crc32(0, u.sec0, sector_bytes(0));
        if (rest) crc = crc32(crc, rest, u.total - SECTOR);
        if (crc != want) { u.state = BB_UPLOAD_FAILED; reply(END, 1, crc); return 1; }
        int r = write_sector(0, u.sec0);
        if (r == FM1_FLASH_BUSY) return 0;
        u.state = r ? BB_UPLOAD_FAILED : BB_UPLOAD_DONE;
        reply(END, r ? 1 : 0, crc);
        bb_ui_pack_changed();
        return 1;
    }
    return 1;
}

/* Send the pending reply; 0 while the port is busy (retried next tick). */
static int flush_reply(void)
{
    if (u.reply_len && fm1_midi_send(u.reply, u.reply_len) == -2) return 0;
    u.reply_len = 0;
    return 1;
}

int bb_upload_poll(unsigned *percent)
{
    uint32_t now = fm1_millis();
    while (flush_reply() && tail != head) {
        if (!handle(ring[tail], ring_len[tail])) break;
        tail = (uint8_t)((tail + 1) % SLOTS);
        u.last_ms = now;
    }
    flush_reply();
    if (u.state == BB_UPLOAD_RUNNING && now - u.last_ms > TIMEOUT_MS) {
        u.state = BB_UPLOAD_FAILED;
        bb_ui_pack_changed();
    }

    if (percent) *percent = u.sectors ? u.expected * 100U / u.sectors : 0;
    return u.state;
}
