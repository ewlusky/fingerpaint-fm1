/* dicebox: form. Which variation plays when: how long each is held, when an old one comes back, when the take
 * returns as it was played. Chance without form is noise; music repeats, and changes what it repeats.
 * SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
 *
 *   form_block(cycle, hold)     the block a cycle (a pass of a loop, a phrase) belongs to, each block `hold` cycles
 *   form_var(lane, block, ...)  the variation a block plays: 0 is the take itself, 1 and up are variations, and each
 *                               number is always the same variation (the dice of db_dice.h are asked with it)
 *
 * form_var gives every block a new variation, except that
 *   - every `home`-th block, starting with the first, the take is played as it was (A, A', A'', A''', A, ...): the
 *     player hears what they played first, and the music keeps coming back to it. home 0: never after the first.
 *   - with chance `dejavu` of 65536 a block does not get a new one but plays again the one `ring` blocks back, so the
 *     last `ring` variations go round. dejavu 0 is always something new, 65536 the same `ring` variations round and
 *     round, and between them the round slowly changes: the "deja vu" of Mutable Instruments' Marbles, by Emilie
 *     Gillet, a ring of values that new ones enter with a chance.
 * Like everything in dicebox it is worked out, not drawn: the same lane and block give the same variation, so a
 * song played again is the same song. */
#pragma once
#include <stdint.h>
#include "db_dice.h"

static inline uint32_t form_block(uint32_t cycle, uint32_t hold) { return dice_var(cycle, hold); }

static inline uint32_t form_var(uint32_t lane, uint32_t block, uint32_t home, uint32_t dejavu, uint32_t ring)
{
    if (block == 0 || (home > 1u && block % home == 0))
        return 0;
    if (ring < 1u)
        ring = 1u;
    for (uint32_t b = block, k = 0; b > 0 && k < 16u; k++, b = b > ring ? b - ring : 0)
        if (!dice_hit(lane ^ 0x444A5655u, 0, b, dejavu))
            return b;                   /* a new variation entered the ring here */
    return 1u + block % ring;           /* none for a long way back: the ring as it has always been */
}
