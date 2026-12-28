/* (xbox) What the game is told is free for its resources (HOS_RESOURCE_BUDGET_MB, HOS_RESOURCE_ROOM_MB: hos_mem.c
   hos_used_memory). The game keeps the areas it left until it is told of less than 128 MB free, and then lets go of what
   nothing uses. It is told of the smaller of two:
   - the budget less what it has mapped: a scene takes some 1.6 GB, so 1856 keeps one and a little of the last. (The budget
     and its reason are from Oot-GonDog's notes on the same build of the game on a Switch 1, MIT: memory_game_budget_mib);
   - the room less what the whole process has committed: near the console's limit nothing is free, whatever the budget says.
   No Windows here: tests/test_resource_budget.py runs it. */
#ifndef HOS_RESOURCE_BUDGET_H
#define HOS_RESOURCE_BUDGET_H
#include <stdint.h>

/* `room` 0: the budget alone. `committed` 0, with a room: it could not be read, so nothing is free (the careful answer) */
static inline uint64_t resource_free(uint64_t budget, uint64_t mapped, uint64_t room, uint64_t committed) {
    uint64_t left = budget > mapped ? budget - mapped : 0;
    if (room) {
        const uint64_t there = committed && room > committed ? room - committed : 0;
        if (there < left) left = there;
    }
    return left;
}

/* the used memory the game is told of: `used`, raised until no more than `left` of `total` is free, never past `total` */
static inline uint64_t resource_used(uint64_t used, uint64_t total, uint64_t left) {
    const uint64_t least = total > left ? total - left : 0;
    if (used < least) used = least;
    return used < total ? used : total;
}
#endif
