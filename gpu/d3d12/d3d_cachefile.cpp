// (longshot) The Direct3D 12 back end's cache files: its own folder and its locks (d3d_cachefile.h)
#include "d3d_cachefile.h"

#include <cstdlib>

#include "../vk/vk_paths.h"   // (game_sub_path: the game folder's own folders; windows.h)

namespace d3d {

std::string cache_file(const char* name) {
    static const std::string named = [] {
        const char* v = std::getenv("RX_D3D12_CACHE_DIR");
        std::string d = v ? v : "";
        if (!d.empty() && d.back() != '/' && d.back() != '\\') d += '/';
        return d;
    }();
    if (!named.empty()) return named + name;
    return mkwvk::game_sub_path("cache", name);
}

int cache_lock(const std::string& path) {
    // (shared for reading and writing, as another run opens it to try its lock; not for deleting: the lock file is not
    // deleted or renamed under the run that holds it, where the next run would make a new one and take that)
    const HANDLE h = CreateFileA((path + ".lock").c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1;
    OVERLAPPED at{};
    if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) return 1;   // (h kept: the lock is its)
    CloseHandle(h);
    return 0;
}

}  // namespace d3d
