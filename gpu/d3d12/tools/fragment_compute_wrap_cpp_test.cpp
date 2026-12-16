#include "d3d_fragment_wrap.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::printf("usage: %s in.spv out.spv\n", argv[0]);
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    in.seekg(0, std::ios::end);
    const size_t bytes = static_cast<size_t>(in.tellg());
    in.seekg(0);
    std::vector<uint32_t> words(bytes / 4);
    in.read(reinterpret_cast<char*>(words.data()), static_cast<std::streamsize>(words.size() * 4));
    std::string why;
    if (!d3d::wrap_fragment_compute(words, why)) {
        std::printf("wrap failed: %s\n", why.c_str());
        return 1;
    }
    std::ofstream out(argv[2], std::ios::binary);
    out.write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(words.size() * 4));
    std::printf("wrapped: %zu SPIR-V words\n", words.size());
    return out ? 0 : 1;
}
