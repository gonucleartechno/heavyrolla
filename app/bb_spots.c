/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Saved spots (see bb_spots.h), in the last sector of the user Flash, which
 * the beats never use. Erasing a sector takes long enough to hear, so a save
 * only appends a small record; the newest valid one counts. The sector is
 * erased when it is nearly full, at power-on, or at the first save ever. */
#include "bb_spots.h"
#include <stddef.h>
#include <string.h>

enum { MAGIC = 0x31504242, BLANK = -1 };         /* "BBP1" */
struct record { uint32_t magic, pack; struct bb_spot spot[BB_SPOTS]; uint16_t spare; uint32_t sum; };
_Static_assert(sizeof(struct record) == 80, "record size is part of the stored format");
enum { RECORDS = FM1_FLASH_SECTOR_BYTES / sizeof(struct record) };

static uint32_t mix(uint32_t h, const void *data, unsigned n)
{
    for (const uint8_t *p = data; n--;) h = (h ^ *p++) * 16777619U;
    return h;
}
/* Which map the spots are on: the same place means nothing on another one. */
static uint32_t pack_id(const struct bb_pack *pack)
{
    return mix(mix(2166136261U, pack->bounds, sizeof pack->bounds), pack->anchors, 16U * pack->count);
}
static uint32_t base(void) { return fm1_flash_size() - FM1_FLASH_SECTOR_BYTES; }
static uint32_t sum(const struct record *r) { return mix(2166136261U, r, offsetof(struct record, sum)); }

/* The newest valid record for this map; returns the first free slot, or RECORDS. */
static unsigned scan(uint32_t pack, struct record *newest, int *found)
{
    *found = 0;
    for (unsigned i = 0; i < RECORDS; ++i) {
        struct record r;
        if (fm1_flash_read(base() + i * sizeof r, &r, sizeof r)) return RECORDS;
        if (r.magic == (uint32_t)BLANK) return i;
        if (r.magic != MAGIC) return RECORDS;        /* another firmware's data */
        if (r.sum == sum(&r) && r.pack == pack) { *newest = r; *found = 1; }
    }
    return RECORDS;
}
static int store(unsigned at, const struct record *r)
{
    int e = at < RECORDS ? fm1_flash_write(base() + at * sizeof *r, r, sizeof *r) : FM1_FLASH_NEEDS_ERASE;
    if (e != FM1_FLASH_NEEDS_ERASE) return e;
    if ((e = fm1_flash_erase(base()))) return e;
    return fm1_flash_write(base(), r, sizeof *r);
}

void bb_spots_load(const struct bb_pack *pack, struct bb_spot spots[BB_SPOTS])
{
    if (fm1_flash_size() < 2 * FM1_FLASH_SECTOR_BYTES) return;
    struct record r;
    int found;
    unsigned next = scan(pack_id(pack), &r, &found);
    if (!found) return;
    memcpy(spots, r.spot, sizeof r.spot);
    if (next > RECORDS - 12) (void)store(RECORDS, &r);
}

int bb_spots_save(const struct bb_pack *pack, const struct bb_spot spots[BB_SPOTS])
{
    if (fm1_flash_size() < 2 * FM1_FLASH_SECTOR_BYTES) return -1;
    struct record old, r;
    int found;
    memset(&r, 0, sizeof r);
    r.magic = MAGIC;
    r.pack = pack_id(pack);
    memcpy(r.spot, spots, sizeof r.spot);
    r.sum = sum(&r);
    return store(scan(r.pack, &old, &found), &r);
}

void bb_spots_clear(void)
{
    uint32_t magic;
    if (fm1_flash_size() < 2 * FM1_FLASH_SECTOR_BYTES) return;
    if (!fm1_flash_read(base(), &magic, sizeof magic) && magic == MAGIC) (void)fm1_flash_erase(base());
}
