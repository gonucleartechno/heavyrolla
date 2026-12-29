/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* The HEAVY ROLLA pack header (FM1/tools/build_pack.py, BBK2). */
#include "bb.h"
#include "fm1_device.h"
#include <string.h>

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int bb_pack_bind(struct bb_pack *pack)
{
    memset(pack, 0, sizeof *pack);
    uint32_t limit = fm1_flash_size();
    if (limit < 4096) return -1;
    const uint8_t *h = fm1_flash_map(0, limit);
    if (!h || memcmp(h, "BBK2", 4) || u16(h + 4) != 2) return -1;
    unsigned bits = h[6], count = u16(h + 10);
    uint32_t rate = u32(h + 12), frames = u32(h + 16), bar_bytes = u32(h + 20), bars = u32(h + 24);
    uint32_t superblocks = (frames + BB_SB_FRAMES - 1) / BB_SB_FRAMES;
    uint32_t sb_bytes = BB_SB_SEED + 2 * (320 * bits / 8 + 8);
    if (bits < 1 || bits > BB_MAX_BITS || !count || !frames || bar_bytes != superblocks * sb_bytes ||
        bars < 40 + 32U * (1U << bits) + 16U * count || bars + (uint64_t)count * bar_bytes > limit)
        return -1;
    pack->base = h;
    pack->size = bars + count * bar_bytes;
    pack->bits = (uint8_t)bits;
    pack->count = (uint16_t)count;
    pack->rate = rate; pack->frames = frames; pack->bar_bytes = bar_bytes; pack->bars_offset = bars;
    pack->bpm_x100 = u16(h + 28);
    for (unsigned i = 0; i < 4; ++i) pack->bounds[i] = (int16_t)u16(h + 32 + 2 * i);
    const uint8_t *q = h + 40;
    for (unsigned s = 0; s < 16; ++s)
        for (unsigned i = 0; i < (1U << bits); ++i, q += 2) pack->dqt[s][i] = (int16_t)u16(q);
    pack->anchors = q;
    return 0;
}

void bb_anchor(const struct bb_pack *pack, unsigned index, float *x, float *y, char name[13])
{
    const uint8_t *a = pack->anchors + 16U * index;
    *x = (int16_t)u16(a) / 10.0f;
    *y = (int16_t)u16(a + 2) / 10.0f;
    if (name) {
        memcpy(name, a + 4, 12);
        name[12] = 0;
    }
}

float bb_pack_spacing(const struct bb_pack *pack)
{
    float w = (pack->bounds[1] - pack->bounds[0]) / 10.0f, h = (pack->bounds[3] - pack->bounds[2]) / 10.0f;
    float area = w * h / (pack->count ? pack->count : 1), s = area > 1.0f ? area : 1.0f;
    for (int i = 0; i < 8; ++i) s = 0.5f * (s + area / s);      /* square root, no libm */
    return s;
}
