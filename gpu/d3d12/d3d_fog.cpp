// (longshot) The Fog page of the game's settings on this back end: Disable volumetric fog, its presets and its two layers. The
// Vulkan back end's own code (gpu/vk/settings/fog_settings.h): it edits the fog the game keeps in its own memory, so no Vulkan
// is in it. The other settings of the snapshot are not read here.
#include <atomic>

#include "d3d_internal.h"
#include "../../game/settings_abi.h"

namespace {
// (looked up: a module that names a function the console lacks does not load at all, and there would be no picture.
// WriteProcessMemory is in no list of what the console has, xbox/probe/imports.inc. Without one, the settings do nothing)
template <typename Fn>
Fn* kernel_fn(const char* name) {
    HMODULE k = GetModuleHandleA("kernelbase.dll");
    if (!k) k = GetModuleHandleA("kernel32.dll");
    return k ? reinterpret_cast<Fn*>(reinterpret_cast<void*>(GetProcAddress(k, name))) : nullptr;
}
BOOL fog_read_memory(HANDLE process, const void* at, void* out, SIZE_T size, SIZE_T* got) {
    static const auto fn = kernel_fn<BOOL WINAPI(HANDLE, LPCVOID, LPVOID, SIZE_T, SIZE_T*)>("ReadProcessMemory");
    return fn && fn(process, at, out, size, got);
}
BOOL fog_write_memory(HANDLE process, void* at, const void* from, SIZE_T size, SIZE_T* wrote) {
    static const auto fn = kernel_fn<BOOL WINAPI(HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T*)>("WriteProcessMemory");
    return fn && fn(process, at, from, size, wrote);
}
}  // namespace

namespace mkwvk {
extern const MkwVkHost* host;   // (d3d_perf_stubs.cpp)
}
#define ReadProcessMemory fog_read_memory
#define WriteProcessMemory fog_write_memory
#include "../vk/settings/fog_settings.h"
#undef ReadProcessMemory
#undef WriteProcessMemory

namespace d3d {
namespace {
std::atomic<const LsSettings*> settings_at{nullptr};
}

int settings_taken(const LsSettings* now) {
    if (!now || now->size != sizeof(LsSettings) || now->layout != LS_SETTINGS_LAYOUT) return 0;
    settings_at.store(now, std::memory_order_release);   // (valid for the run: vk_api.h settings_apply)
    return 1;
}

void fog_present() {
    const LsSettings* s = settings_at.load(std::memory_order_acquire);
    if (!s || !host || !host->now_ns) return;
    static const LsSettings* consumed = nullptr;   // (the presenting thread's alone)
    if (s != consumed) {
        consumed = s;
        mkwvk::fog_settings::set_from(*s);
        static bool told;
        if (!told && mkwvk::fog_settings::overrides()) {
            told = true;
            const bool can = kernel_fn<void()>("ReadProcessMemory") && kernel_fn<void()>("WriteProcessMemory");
            logf("d3d12: the Fog page's settings are on%s%s", s->fog_volumetric_off ? ": no volumetric fog" : "",
                 can ? "" : ", but this console has no way to change the game's fog: they do nothing");
        }
    }
    mkwvk::fog_settings::tick(host->now_ns());
}

}  // namespace d3d
