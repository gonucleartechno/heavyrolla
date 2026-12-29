/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include "fm_patch.h"

/* HEAVY ROLLA never plays the FM synth. The stock firmware unpacked all 128
 * factory voices into 16 KB of SRAM at startup; HEAVY ROLLA needs that RAM for
 * the 3D view, so every program reads as one blank voice kept in flash. */
static FM1_DSP_DATA const uint8_t blank_voice[128];   /* in SRAM like the old table: 128 B */

FM1_DSP_CODE const uint8_t *groove_fm_factory_raw(unsigned program)
{
    (void)program;
    return blank_voice;
}
FM1_DSP_CODE void groove_fm_factory(uint8_t p[156], unsigned program)
{
    groove_fm_unpack(p,groove_fm_factory_raw(program));
}
