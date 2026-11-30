// SPDX-License-Identifier: Apache-2.0
// Whose artwork each of the last requests is. See sched_asked.h.
#include "sched_asked.h"

void sched_asked_note(sched_asked_t *asked, uint32_t token, uint8_t source, uint32_t keep)
{
    if (token == 0) {
        return;
    }
    uint32_t slot = asked->next % SCHED_ASKED_SLOTS;
    if (keep != 0 && (uint32_t)(atomic_load(&asked->slots[slot]) >> 8) == keep) {
        slot = (slot + 1) % SCHED_ASKED_SLOTS;  // tokens are not repeated: the next slot is another's
    }
    atomic_store(&asked->slots[slot], (uint64_t)token << 8 | source);
    asked->next = slot + 1;
}

int sched_asked_source(sched_asked_t *asked, uint32_t token)
{
    if (token == 0) {
        return -1;
    }
    for (uint32_t i = 0; i < SCHED_ASKED_SLOTS; i++) {
        const uint64_t entry = atomic_load(&asked->slots[i]);
        if ((uint32_t)(entry >> 8) == token) {
            return (int)(entry & 0xFF);
        }
    }
    return -1;
}
