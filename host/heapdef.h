/* (YeetShot) The game's own heap sizes (a HeapDef.byml of System/HeapSize), as it has just decoded them: the pool its
   textures made while it plays come from, DynamicTextureAllocatorMem, gets its shipped 305 MB back.

   Optimise ROMFS cut it to 112 MB (192 before 4.0.32). A scene with a camera of its own (a conversation) makes more
   pictures of 2560 x 1440, 15 MB each; with the pool full the game is given none and reads through the null pointer
   (issue 90: 0xa0 and 0x48 in ModuleSystemWorker5, the pool's 0x7000000 bytes in the crash record). The pool is address
   space: its pages are never written by the processor nor copied for the GPU, so the size costs no memory by itself.
   Done here so that a copy of the ROMFS made before needs no new one. hos_zstd.c calls it for every small decode; any
   other file is left after a look at its first bytes. tests/test_heapdef.py */
#ifndef HOS_HEAPDEF_H
#define HOS_HEAPDEF_H
#include <stdint.h>
#include <string.h>

#define HOS_HEAPDEF_POOL "DynamicTextureAllocatorMem"
#define HOS_HEAPDEF_KB (305u << 10)
#define HOS_HEAPDEF_MOST (256u << 10)   /* (the file is a few KB) */

static uint32_t heapdef_u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
/* the entries of the container of `kind` at `at`, `each` bytes apiece after its 4 bytes; -1 when it is none or not all there */
static int64_t heapdef_count(const uint8_t *b, size_t n, uint32_t at, uint8_t kind, size_t each) {
    if (at < 16 || at > n || n - at < 4 || b[at] != kind) return -1;
    const uint32_t count = heapdef_u32(b + at) >> 8;
    return count <= (n - at - 4) / each ? (int64_t)count : -1;
}
/* the value (its offset in the file) of `key` in the dictionary at `at`, of the wanted type; 0 none */
static uint32_t heapdef_find(const uint8_t *b, size_t n, uint32_t keys, uint32_t at, const char *key, uint8_t type) {
    const int64_t names = heapdef_count(b, n, keys, 0xC2, 4), count = heapdef_count(b, n, at, 0xC1, 8);
    const size_t len = strlen(key) + 1;   /* (with its 0) */
    for (int64_t i = 0; i < count; i++) {
        const uint32_t e = at + 4 + (uint32_t)i * 8, name = heapdef_u32(b + e) & 0xFFFFFF;
        if (b[e + 3] != type || (int64_t)name >= names) continue;
        const uint32_t s = heapdef_u32(b + keys + 4 + name * 4);
        if (s <= n - keys && n - keys - s >= len && !memcmp(b + keys + s, key, len)) return e + 4;
    }
    return 0;
}
/* What the pool had, in KB, when it was raised; 0 when nothing was changed. */
static uint32_t hos_heapdef_restore(uint8_t *b, size_t n) {
    if (n < 20 || n > HOS_HEAPDEF_MOST || b[0] != 'Y' || b[1] != 'B') return 0;
    const uint32_t keys = heapdef_u32(b + 4);
    uint32_t at = heapdef_find(b, n, keys, heapdef_u32(b + 12), "Heaps", 0xC1);
    if (at) at = heapdef_find(b, n, keys, heapdef_u32(b + at), HOS_HEAPDEF_POOL, 0xC1);
    if (at) at = heapdef_find(b, n, keys, heapdef_u32(b + at), "Size", 0xD1);
    if (!at) return 0;
    const uint32_t had = heapdef_u32(b + at);
    if (!had || had >= HOS_HEAPDEF_KB) return 0;
    for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(HOS_HEAPDEF_KB >> 8 * i);
    return had;
}
#endif
