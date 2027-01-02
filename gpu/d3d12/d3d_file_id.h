// (longshot) What a file is by its bytes, for the stamp of what was made with it (d3d_shader.cpp translator_stamp). By its size and the time
// it was written, an update of the app, which writes the same Mesa DLL anew, dropped every shader the console had made
// (https://github.com/yeetbot159/yeetshot/issues/89; tests/test_d3d12_shader_waiting.py)
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace d3d {

/// f's bytes and their number hashed (FNV-1a, 8 bytes at a time: some 10 MB in a few ms); f is closed. 0: none, or it does not read
inline uint64_t file_bytes_id(FILE* f) {
    if (!f) return 0;
    std::vector<uint8_t> b(1 << 20);
    uint64_t h = 0xcbf29ce484222325ull, all = 0;
    for (size_t n; (n = fread(b.data(), 1, b.size(), f)) > 0; all += n) {
        std::memset(b.data() + n, 0, (8 - n % 8) % 8);   // (1 MB is a multiple of 8: there is room)
        for (size_t i = 0; i < n; i += 8) {
            uint64_t k;
            std::memcpy(&k, b.data() + i, 8);
            h = (h ^ k) * 0x100000001b3ull;
            h ^= h >> 32;   // (a multiplication takes a high bit nowhere)
        }
    }
    const bool bad = ferror(f) != 0;
    fclose(f);
    return bad || !all ? 0 : (h ^ all) * 0x100000001b3ull | 1;
}

}  // namespace d3d
