// The modules the app loads by hand and the resolver of their imports: xbox/app/modules.h.
#include "modules.h"
#include "gamepad_keys.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

namespace longshot_xbox::modules {

namespace {

// ---- system functions, looked up at run time (the UWP import library lacks some of them) ----

using LoadPackagedLibrary_t = HMODULE(WINAPI*)(LPCWSTR, DWORD);
using LoadLibraryExW_t = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);
using GetModuleHandleExW_t = BOOL(WINAPI*)(DWORD, LPCWSTR, HMODULE*);
using GetModuleFileNameW_t = DWORD(WINAPI*)(HMODULE, LPWSTR, DWORD);
using FreeLibrary_t = BOOL(WINAPI*)(HMODULE);
using AddVeh_t = PVOID(WINAPI*)(ULONG, PVOID);

FARPROC find_sys(const char* name) {
    for (const wchar_t* dll : {L"kernelbase.dll", L"kernel32.dll"}) {
        HMODULE h = GetModuleHandleW(dll);
        if (FARPROC p = h ? GetProcAddress(h, name) : nullptr) return p;
    }
    return nullptr;
}

struct Sys {
    LoadPackagedLibrary_t load_packaged = (LoadPackagedLibrary_t)find_sys("LoadPackagedLibrary");
    LoadLibraryExW_t load_ex = (LoadLibraryExW_t)find_sys("LoadLibraryExW");
    GetModuleHandleExW_t handle_ex = (GetModuleHandleExW_t)find_sys("GetModuleHandleExW");
    GetModuleFileNameW_t file_name = (GetModuleFileNameW_t)find_sys("GetModuleFileNameW");
    FreeLibrary_t free_library = (FreeLibrary_t)find_sys("FreeLibrary");
    AddVeh_t add_veh = (AddVeh_t)find_sys("AddVectoredExceptionHandler");
};
Sys& sys() {
    static Sys s;
    return s;
}

std::wstring widen(const char* s) {
    if (!s || !*s) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

std::string narrow(const wchar_t* w) {
    if (!w || !*w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// "C:\x\DXGI.DLL" -> "dxgi.dll"; "d3d12" -> "d3d12.dll" (LoadLibrary's rule: no extension, .dll)
std::string base_name(const std::string& name) {
    size_t slash = name.find_last_of("\\/");
    std::string b = slash == std::string::npos ? name : name.substr(slash + 1);
    for (char& c : b) c = char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    if (b.find('.') == std::string::npos) b += ".dll";
    return b;
}

bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

// ---- the set ----

struct Virtual {
    std::string name;
    Lookup lookup;
};

struct Mapped {
    std::string name;   // (as asked for: vulkan-1.dll)
    std::wstring path;
    pel_module* m = nullptr;
    std::map<std::string, std::string> alias;
};

std::recursive_mutex g_mu;
Config g_cfg;
Lookup g_win32 = nullptr;
Motors g_motors = nullptr;
std::vector<std::unique_ptr<Virtual>> g_virtuals;   // (a virtual DLL's HMODULE is its entry's address)
std::vector<std::unique_ptr<Mapped>> g_mapped;      // (a mapped one's is its image base, as Windows'),
std::set<std::string> g_logged;
pel_tls_slot g_slot{};
bool g_slot_tried = false;

struct CrashModule {
    const void* base = nullptr;
    size_t size = 0;
    char name[64]{};
};
constexpr int kMaxCrashModules = 16;
CrashModule g_crash_mods[kMaxCrashModules]{};
std::atomic<int> g_crash_nmods{0};

void record_crash_module(const void* base, size_t size, const std::string& name) {
    if (!base || !size) return;
    const int n = g_crash_nmods.load(std::memory_order_relaxed);
    if (n >= kMaxCrashModules) return;
    CrashModule& slot = g_crash_mods[n];
    slot.base = base;
    slot.size = size;
    const size_t len = name.size() < sizeof(slot.name) - 1 ? name.size() : sizeof(slot.name) - 1;
    std::memcpy(slot.name, name.data(), len);
    slot.name[len] = '\0';
    g_crash_nmods.store(n + 1, std::memory_order_release);
}

void log(const std::string& s) {
    if (g_cfg.log) g_cfg.log("modules: " + s);
}

Virtual* virtual_of(HMODULE h) {
    for (auto& v : g_virtuals)
        if ((HMODULE)v.get() == h) return v.get();
    return nullptr;
}
Virtual* virtual_named(const std::string& b) {
    for (auto& v : g_virtuals)
        if (v->name == b) return v.get();
    return nullptr;
}
Mapped* mapped_of(HMODULE h) {
    for (auto& m : g_mapped)
        if ((HMODULE)pel_base(m->m) == h) return m.get();
    return nullptr;
}
Mapped* mapped_named(const std::string& b) {
    for (auto& m : g_mapped)
        if (m->name == b) return m.get();
    return nullptr;
}
Mapped* mapped_at(const void* p) {
    for (auto& m : g_mapped) {
        auto* base = static_cast<const char*>(pel_base(m->m));
        if (p >= base && p < base + pel_size(m->m)) return m.get();
    }
    return nullptr;
}

std::wstring in_folder(const char* file) {
    std::wstring f = g_cfg.folder;
    if (!f.empty() && f.back() != L'\\' && f.back() != L'/') f += L'\\';
    return f + widen(file);
}

// Mesa Dozen imports two desktop-only helpers that an Xbox AppContainer does not provide. Its swap chain is
// already redirected through dcomp_shim.cpp; keep its cache in the app's writable LocalState folder and make the
// optional version probe fail cleanly instead of binding a generic zero-return stub.
HRESULT WINAPI uwp_get_folder_path_a(HWND, int csidl, HANDLE, DWORD, LPSTR out) {
    if (!out || g_cfg.local_state.empty() || (csidl & 0xff) != 0x1c) return E_NOTIMPL; // CSIDL_LOCAL_APPDATA
    const int n = WideCharToMultiByte(CP_ACP, 0, g_cfg.local_state.c_str(), -1, out, MAX_PATH, nullptr, nullptr);
    return n ? S_OK : E_FAIL;
}
DWORD WINAPI uwp_version_size_a(LPCSTR, LPDWORD handle) {
    if (handle) *handle = 0;
    SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND);
    return 0;
}
DWORD WINAPI uwp_version_size_w(LPCWSTR, LPDWORD handle) {
    if (handle) *handle = 0;
    SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND);
    return 0;
}
BOOL WINAPI uwp_version_info_a(LPCSTR, DWORD, DWORD, LPVOID) { SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND); return FALSE; }
BOOL WINAPI uwp_version_info_w(LPCWSTR, DWORD, DWORD, LPVOID) { SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND); return FALSE; }
BOOL WINAPI uwp_version_query_a(LPCVOID, LPCSTR, LPVOID* value, PUINT size) {
    if (value) *value = nullptr;
    if (size) *size = 0;
    return FALSE;
}
BOOL WINAPI uwp_version_query_w(LPCVOID, LPCWSTR, LPVOID* value, PUINT size) {
    if (value) *value = nullptr;
    if (size) *size = 0;
    return FALSE;
}

void* uwp_shell_lookup(const char* name) {
    return name && !strcmp(name, "SHGetFolderPathA") ? (void*)uwp_get_folder_path_a : nullptr;
}
void* uwp_version_lookup(const char* name) {
    if (!name) return nullptr;
    if (!strcmp(name, "GetFileVersionInfoSizeA")) return (void*)uwp_version_size_a;
    if (!strcmp(name, "GetFileVersionInfoSizeW")) return (void*)uwp_version_size_w;
    if (!strcmp(name, "GetFileVersionInfoA")) return (void*)uwp_version_info_a;
    if (!strcmp(name, "GetFileVersionInfoW")) return (void*)uwp_version_info_w;
    if (!strcmp(name, "VerQueryValueA")) return (void*)uwp_version_query_a;
    if (!strcmp(name, "VerQueryValueW")) return (void*)uwp_version_query_w;
    return nullptr;
}

// A DLL of the package (libc++.dll, dxil.dll, longshot_tls.dll) or the system's, loaded by Windows
HMODULE open_windows(const std::string& b) {
    const std::wstring w = widen(b.c_str());
    if (HMODULE h = GetModuleHandleW(w.c_str())) return h;
    const std::wstring local = in_folder(b.c_str());
    const bool packaged = GetFileAttributesW(local.c_str()) != INVALID_FILE_ATTRIBUTES;
    HMODULE h = nullptr;
    if (packaged && sys().load_packaged) h = sys().load_packaged(w.c_str(), 0);
    if (!h && packaged && sys().load_ex) h = sys().load_ex(local.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);   // (a desktop's test)
    if (!h && !packaged && sys().load_ex) h = sys().load_ex(w.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return h;
}

// XInput as the game asks for it (host/nn_hid.c, by LoadLibrary): the app's reader (Windows.Gaming.Input, through the game's
// stand-in), which a UWP app is given on every console; a slot it has no controller in, the system's, where there is one
std::atomic<bool> g_from_system[4];   // (the slot's last reading was the system's: its vibration goes there too)
DWORD WINAPI xinput_state(DWORD user, void* state) {
    using get_t = DWORD(WINAPI*)(DWORD, void*);
    static const get_t app = g_win32 ? (get_t)g_win32("XInputGetState") : nullptr;
    static const get_t system = [] {
        HMODULE h = open_windows("xinput1_4.dll");
        return h ? (get_t)(void*)GetProcAddress(h, "XInputGetState") : nullptr;
    }();
    const DWORD r = app ? app(user, state) : DWORD(ERROR_DEVICE_NOT_CONNECTED);
    if (user >= 4 || !system || !state) return r;
    if (!r && !(user == 0 && g_gamepads.by_keys())) return g_from_system[user] = false, r;
    struct { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } x{};   // (XINPUT_STATE)
    const DWORD s = system(user, &x);
    const LongshotUwpGamepad g{x.buttons, x.lt, x.rt, x.lx, x.ly, x.rx, x.ry, 1};
    if (!r && !g_gamepads.system_wins(!s, g)) return g_from_system[user] = false, r;
    if (!s) std::memcpy(state, &x, sizeof x);
    g_from_system[user] = !s;
    return s;
}
DWORD WINAPI xinput_rumble(DWORD user, void* vibration) {
    using set_t = DWORD(WINAPI*)(DWORD, void*);
    static const set_t app = g_win32 ? (set_t)g_win32("XInputSetState") : nullptr;
    static const set_t system = [] {
        HMODULE h = open_windows("xinput1_4.dll");
        return h ? (set_t)(void*)GetProcAddress(h, "XInputSetState") : nullptr;
    }();
    const set_t f = user < 4 && g_from_system[user] ? system : app;
    return f ? f(user, vibration) : DWORD(ERROR_DEVICE_NOT_CONNECTED);
}
// Not XInput's: it has no word for the triggers' motors, Windows.Gaming.Input has. A slot whose last reading was the system's XInput
// says no, and the game turns its two grips above
DWORD WINAPI xinput_four(DWORD user, const uint16_t* m) {
    if (user >= 4 || !m) return ERROR_INVALID_PARAMETER;
    if (!g_motors || g_from_system[user]) return ERROR_NOT_SUPPORTED;
    g_motors(user, m[0], m[1], m[2], m[3]);
    return ERROR_SUCCESS;
}
void* xinput_lookup(const char* name) {
    if (name && !strcmp(name, "XInputGetState")) return (void*)xinput_state;
    if (name && !strcmp(name, "XInputSetState")) return (void*)xinput_rumble;
    if (name && !strcmp(name, "LongshotSetMotors")) return g_motors ? (void*)xinput_four : nullptr;
    if (void* f = g_win32 ? g_win32(name) : nullptr) return f;
    HMODULE h = open_windows("xinput1_4.dll");
    return h ? (void*)GetProcAddress(h, name) : nullptr;
}

pel_tls_slot* tls_slot() {
    if (!g_slot_tried) {
        g_slot_tried = true;
        HMODULE h = open_windows("longshot_tls.dll");
        using slot_fn = void (*)(ULONG*, void**, SIZE_T*);
        auto get = h ? (slot_fn)(void*)GetProcAddress(h, "longshot_tls_slot") : nullptr;
        if (get) {
            ULONG index = 0;
            void* data = nullptr;
            SIZE_T capacity = 0;
            get(&index, &data, &capacity);
            g_slot.index = index, g_slot.template_data = data, g_slot.capacity = capacity;
        } else {
            log("no longshot_tls.dll in the package: a module with thread-local data cannot load");
        }
    }
    return g_slot.template_data ? &g_slot : nullptr;
}

void* resolve(void* user, const char* dll, const char* name, unsigned ordinal);

Mapped* map(const std::string& as, const std::wstring& path, std::map<std::string, std::string> alias) {
    char err[512];
    pel_options opt{};
    opt.resolve = resolve;
    opt.tls = tls_slot();
    pel_module* m = pel_load_file(path.c_str(), &opt, err, sizeof err);
    if (!m) {
        log(as + " (" + narrow(path.c_str()) + ") did not load: " + err);
        return nullptr;
    }
    auto e = std::make_unique<Mapped>();
    e->name = as, e->path = path, e->m = m, e->alias = std::move(alias);
    g_mapped.push_back(std::move(e));
    record_crash_module(pel_base(m), pel_size(m), as);
    char line[160];
    snprintf(line, sizeof line, "%s loaded: %zu KB at %p", as.c_str(), pel_size(m) >> 10, pel_base(m));
    log(line);
    return g_mapped.back().get();
}

HMODULE open_module(const char* name) {
    if (!name) return nullptr;
    std::lock_guard lk(g_mu);
    const std::string b = base_name(name);
    if (Virtual* v = virtual_named(b)) return (HMODULE)v;
    if (Mapped* m = mapped_named(b)) return (HMODULE)pel_base(m->m);
    const bool xinput = (b == "xinput1_4.dll" || b == "xinput9_1_0.dll") && g_win32 && g_win32("XInputGetState");
    if (xinput || b == "shell32.dll" || b == "version.dll") {
        auto v = std::make_unique<Virtual>();
        v->name = b, v->lookup = xinput ? xinput_lookup : b == "shell32.dll" ? uwp_shell_lookup : uwp_version_lookup;
        Virtual* raw = v.get();
        g_virtuals.push_back(std::move(v));
        return (HMODULE)raw;
    }
    if (b == "vulkan-1.dll") {   // (Dozen, the Vulkan driver, in the loader's place)
        if (g_cfg.renderer == Renderer::d3d12) return nullptr;   // (the D3D12 back end does not import vulkan-1.dll)
        Mapped* m = map(b, in_folder("vulkan_dzn.dll"), {{"vkGetInstanceProcAddr", "vk_icdGetInstanceProcAddr"}});
        if (!m) return nullptr;
        if (auto negotiate = (int (*)(uint32_t*))pel_symbol(m->m, "vk_icdNegotiateLoaderICDInterfaceVersion")) {
            uint32_t version = 5;
            negotiate(&version);
        }
        return (HMODULE)pel_base(m->m);
    }
    if (b == "longshot_vk.dll") {
        // (the Xbox package carries the Direct3D 12 back end only: an older game module's Vulkan fallback asks for
        // longshot_vk.dll after D3D12 fails - there is no such file here, so answer null with no module-load error)
        if (GetFileAttributesW(in_folder("longshot_vk.dll").c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
        Mapped* m = map(b, in_folder("longshot_vk.dll"), {});
        return m ? (HMODULE)pel_base(m->m) : nullptr;
    }
    if (b == "longshot_d3d12.dll") {   // (the native Direct3D 12 back end, no Vulkan ICD)
        Mapped* m = map(b, in_folder("longshot_d3d12.dll"), {});
        return m ? (HMODULE)pel_base(m->m) : nullptr;
    }
    return open_windows(b);
}

// ---- the loader functions the modules import ----

HMODULE WINAPI my_LoadLibraryA(LPCSTR name) {
    HMODULE h = open_module(name);
    if (!h) SetLastError(ERROR_MOD_NOT_FOUND);
    return h;
}
HMODULE WINAPI my_LoadLibraryW(LPCWSTR name) { return my_LoadLibraryA(narrow(name).c_str()); }
HMODULE WINAPI my_LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags) {
    (void)file;
    if (flags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return nullptr;
    }
    return my_LoadLibraryA(name);
}
HMODULE WINAPI my_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags) { return my_LoadLibraryExA(narrow(name).c_str(), file, flags); }

FARPROC WINAPI my_GetProcAddress(HMODULE h, LPCSTR name) {
    const bool by_name = (ULONG_PTR)name > 0xFFFF;
    {
        std::lock_guard lk(g_mu);
        if (Virtual* v = virtual_of(h)) return by_name ? (FARPROC)v->lookup(name) : nullptr;
        if (Mapped* m = mapped_of(h)) {
            if (!by_name) return nullptr;
            auto a = m->alias.find(name);
            return (FARPROC)pel_symbol(m->m, a != m->alias.end() ? a->second.c_str() : name);
        }
    }
    return GetProcAddress(h, name);
}

BOOL WINAPI my_FreeLibrary(HMODULE h) {
    {
        std::lock_guard lk(g_mu);
        if (virtual_of(h) || mapped_of(h)) return TRUE;   // (they stay loaded until the app ends)
    }
    return sys().free_library ? sys().free_library(h) : FALSE;
}

HMODULE WINAPI my_GetModuleHandleA(LPCSTR name) {
    if (name) {
        std::lock_guard lk(g_mu);
        const std::string b = base_name(name);
        if (Virtual* v = virtual_named(b)) return (HMODULE)v;
        if (Mapped* m = mapped_named(b)) return (HMODULE)pel_base(m->m);
    }
    return GetModuleHandleW(name ? widen(name).c_str() : nullptr);
}
HMODULE WINAPI my_GetModuleHandleW(LPCWSTR name) {
    if (!name) return GetModuleHandleW(nullptr);
    return my_GetModuleHandleA(narrow(name).c_str());
}

BOOL WINAPI my_GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* out) {
    if (!out) return FALSE;
    {
        std::lock_guard lk(g_mu);
        if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
            if (Mapped* m = mapped_at(name)) return *out = (HMODULE)pel_base(m->m), TRUE;
        } else if (name) {
            const std::string b = base_name(narrow(name));
            if (Mapped* m = mapped_named(b)) return *out = (HMODULE)pel_base(m->m), TRUE;
            if (Virtual* v = virtual_named(b)) return *out = (HMODULE)v, TRUE;
        }
    }
    return sys().handle_ex ? sys().handle_ex(flags, name, out) : FALSE;
}
BOOL WINAPI my_GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* out) {
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) return my_GetModuleHandleExW(flags, (LPCWSTR)name, out);
    return my_GetModuleHandleExW(flags, name ? widen(name).c_str() : nullptr, out);
}

DWORD WINAPI my_GetModuleFileNameW(HMODULE h, LPWSTR out, DWORD size) {
    std::wstring path;
    {
        std::lock_guard lk(g_mu);
        if (Mapped* m = mapped_of(h)) path = m->path;
    }
    if (path.empty()) return sys().file_name ? sys().file_name(h, out, size) : 0;
    if (!size) return 0;
    const DWORD n = DWORD(path.size()) < size ? DWORD(path.size()) : size - 1;
    memcpy(out, path.c_str(), n * sizeof(wchar_t));
    out[n] = 0;
    if (n < path.size()) SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return n;
}
DWORD WINAPI my_GetModuleFileNameA(HMODULE h, LPSTR out, DWORD size) {
    wchar_t w[MAX_PATH * 2];
    DWORD n = my_GetModuleFileNameW(h, w, MAX_PATH * 2);
    if (!n || !size) return 0;
    w[n < MAX_PATH * 2 ? n : MAX_PATH * 2 - 1] = 0;
    const std::string s = narrow(w);
    const DWORD k = DWORD(s.size()) < size ? DWORD(s.size()) : size - 1;
    memcpy(out, s.c_str(), k);
    out[k] = 0;
    return k;
}

const struct {
    const char* name;
    void* fn;
} kLoader[] = {
    {"LoadLibraryA", (void*)my_LoadLibraryA},
    {"LoadLibraryW", (void*)my_LoadLibraryW},
    {"LoadLibraryExA", (void*)my_LoadLibraryExA},
    {"LoadLibraryExW", (void*)my_LoadLibraryExW},
    {"GetProcAddress", (void*)my_GetProcAddress},
    {"FreeLibrary", (void*)my_FreeLibrary},
    {"GetModuleHandleA", (void*)my_GetModuleHandleA},
    {"GetModuleHandleW", (void*)my_GetModuleHandleW},
    {"GetModuleHandleExA", (void*)my_GetModuleHandleExA},
    {"GetModuleHandleExW", (void*)my_GetModuleHandleExW},
    {"GetModuleFileNameA", (void*)my_GetModuleFileNameA},
    {"GetModuleFileNameW", (void*)my_GetModuleFileNameW},
};

// (the DLLs whose functions the console may lack: the game module's stand-ins first, then the system's, then nothing)
bool desktop_dll(const std::string& d) {
    for (const char* p : {"user32", "gdi32", "shell32", "version", "winmm", "dbghelp", "advapi32", "imm32", "comdlg32", "shlwapi"})
        if (starts(d, p) && d.size() > strlen(p) && d[strlen(p)] == '.') return true;
    return false;
}
bool kernel_dll(const std::string& d) {
    return starts(d, "kernel32.") || starts(d, "kernelbase.") || starts(d, "api-ms-win-core-libraryloader-");
}

INT_PTR WINAPI missing() { return 0; }

void* resolve(void* user, const char* dll, const char* name, unsigned ordinal) {
    (void)user, (void)ordinal;
    if (!dll || !name) return nullptr;
    const std::string d = base_name(dll);
    if (kernel_dll(d))
        for (const auto& f : kLoader)
            if (!strcmp(f.name, name)) return f.fn;
    std::lock_guard lk(g_mu);
    if (Virtual* v = virtual_named(d)) return v->lookup(name);
    if (d == "shell32.dll") return uwp_shell_lookup(name);
    if (d == "version.dll") return uwp_version_lookup(name);
    if (Mapped* m = mapped_named(d)) return pel_symbol(m->m, name);
    if (desktop_dll(d) && g_win32)
        if (void* f = g_win32(name)) return f;
    HMODULE h = open_windows(d);
    if (void* f = h ? (void*)GetProcAddress(h, name) : nullptr) return f;
    if (kernel_dll(d) && g_win32)
        if (void* f = g_win32(name)) return f;
    if (desktop_dll(d) || kernel_dll(d)) {
        if (g_logged.insert(d + "!" + name).second) log(d + "!" + name + " is not on this console: it returns 0");
        return (void*)missing;
    }
    return nullptr;   // (the loader's own lookup, then its error naming the import)
}

}  // namespace

void configure(const Config& c) {
    std::lock_guard lk(g_mu);
    g_cfg = c;
}
void set_renderer(Renderer r) {
    std::lock_guard lk(g_mu);
    g_cfg.renderer = r;
}

void add_virtual(const char* dll, Lookup lookup) {
    std::lock_guard lk(g_mu);
    auto v = std::make_unique<Virtual>();
    v->name = base_name(dll), v->lookup = lookup;
    g_virtuals.push_back(std::move(v));
}

void set_motors(Motors motors) {
    std::lock_guard lk(g_mu);
    g_motors = motors;
}

void set_win32(Lookup lookup) {
    std::lock_guard lk(g_mu);
    g_win32 = lookup;
}

// (the process's environment is not enough: getenv reads the C runtime's copy of it, made when that runtime starts. The app has
// one of its own inside (/MT); the game module and the renderer share ucrtbase.dll, which Windows' own DLLs loaded with the app.
// Their getenv answered none of the settings: the game ran with a desktop's sizes and budgets in the console's 5 GB)
void set_env(const wchar_t* name, const wchar_t* value) {
    SetEnvironmentVariableW(name, value);
    using start_t = int(__cdecl*)();
    using put_t = int(__cdecl*)(const wchar_t*, const wchar_t*);
    static const put_t put = [] {
        std::lock_guard lk(g_mu);
        HMODULE crt = open_windows("ucrtbase.dll");
        if (!crt) return put_t(nullptr);
        // (a copy no one asked for yet is made first, with all the process has: else it would hold these settings alone)
        if (auto start = (start_t)(void*)GetProcAddress(crt, "_initialize_narrow_environment")) start();
        return (put_t)(void*)GetProcAddress(crt, "_wputenv_s");
    }();
    if (put) put(name, value ? value : L"");   // ("": taken out)
}

pel_module* load(const std::wstring& path, char* err, size_t errlen) {
    std::lock_guard lk(g_mu);
    (void)sys();
    pel_options opt{};
    opt.resolve = resolve;
    opt.tls = tls_slot();   // (the game's Rust keeps real thread-locals, so the module takes the TLS slot as Dozen does)
    opt.demand_code = 16u << 20;   // (the game's code, 0.6 GB of the console's 5: only what runs is held)
    pel_module* m = pel_load_file(path.c_str(), &opt, err, errlen);
    if (m) record_crash_module(pel_base(m), pel_size(m), base_name(narrow(path.c_str())));
    return m;
}

void* load_library(const char* name) { return my_LoadLibraryA(name); }
void* loaded(const char* name) {
    std::lock_guard lk(g_mu);
    Mapped* m = mapped_named(base_name(name));
    return m ? pel_base(m->m) : nullptr;
}
void* proc_address(void* module, const char* name) { return (void*)my_GetProcAddress((HMODULE)module, name); }

bool module_at(const void* addr, char* name_out, size_t name_len, size_t* offset_out) {
    if (!addr || !name_out || !name_len || !offset_out) return false;
    const auto p = reinterpret_cast<uintptr_t>(addr);
    const int n = g_crash_nmods.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        const CrashModule& m = g_crash_mods[i];
        const auto base = reinterpret_cast<uintptr_t>(m.base);
        if (base && p >= base && p - base < m.size) {
            size_t len = 0;
            while (m.name[len] && len + 1 < name_len) name_out[len] = m.name[len], ++len;
            name_out[len] = '\0';
            *offset_out = static_cast<size_t>(p - base);
            return true;
        }
    }
    const Sys& s = sys();
    if (!s.handle_ex || !s.file_name) return false;
    HMODULE h = nullptr;
    if (!s.handle_ex(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(addr), &h) ||
        !h)
        return false;
    wchar_t wbuf[260]{};
    const DWORD got = s.file_name(h, wbuf, 260);
    if (!got) return false;
    DWORD start = 0;
    for (DWORD i = 0; i < got && wbuf[i]; ++i)
        if (wbuf[i] == L'\\' || wbuf[i] == L'/') start = i + 1;
    size_t len = 0;
    for (DWORD i = start; i < got && wbuf[i] && len + 1 < name_len; ++i)
        name_out[len++] = wbuf[i] < 128 ? static_cast<char>(wbuf[i]) : '?';
    name_out[len] = '\0';
    *offset_out = static_cast<size_t>(p - reinterpret_cast<uintptr_t>(h));
    return true;
}

void* add_veh(unsigned long first, void* handler) {
    return sys().add_veh && handler ? sys().add_veh(first, handler) : nullptr;
}

std::string where(const char* name) {
    std::lock_guard lk(g_mu);
    const std::string b = base_name(name ? name : "");
    if (virtual_named(b)) return "virtual";
    if (Mapped* m = mapped_named(b)) return "pel " + narrow(m->path.c_str());
    if (b == "vulkan-1.dll") return "pel " + narrow(in_folder("vulkan_dzn.dll").c_str());
    if (b == "longshot_vk.dll") return "pel " + narrow(in_folder("longshot_vk.dll").c_str());
    if (b == "longshot_d3d12.dll") return "pel " + narrow(in_folder("longshot_d3d12.dll").c_str());
    return GetFileAttributesW(in_folder(b.c_str()).c_str()) != INVALID_FILE_ATTRIBUTES ? "package" : "system";
}

}  // namespace longshot_xbox::modules
