/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* The 11 places on the black keys, and keeping the player's own ones over a
 * power-off. Control task only. */
#ifndef BB_SPOTS_H
#define BB_SPOTS_H
#include "bb.h"

enum { BB_SPOTS = 11 };
struct bb_spot { int16_t x, y, heading; };       /* map units and degrees, x10 */

/* Overwrite spots with the player's saved ones for this pack, if any. Also
 * tidies the storage, so call it before anything is playing. */
void bb_spots_load(const struct bb_pack *pack, struct bb_spot spots[BB_SPOTS]);
/* Keep all 11; returns 0 when they are stored. */
int bb_spots_save(const struct bb_pack *pack, const struct bb_spot spots[BB_SPOTS]);
/* Forget them: the originals are back at the next power-on too. */
void bb_spots_clear(void);

#endif
