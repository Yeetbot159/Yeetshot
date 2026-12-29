// (longshot) The Direct3D 12 back end's diagnostics. docs/d3d12-tools.md has the tools, how to set them up and how to use them.
//  - the debug layer and GPU-based validation (RX_D3D12_DEBUG=1 / 2, 3 for the draw log's frame alone): its messages logged as
//    they come
//  - DRED (RX_D3D12_DRED): a removed device logs the allocations at a page fault's address; the start after it (or =1) also
//    each unfinished command list's operations around the one that failed, and the pass it was in
//  - names on the device's objects, which DRED, the debug layer and the capture tools show
//  - the replay's passes as PIX events (RX_D3D12_MARKERS=1; 2 marks each draw and dispatch too; on at 1 when a capture tool is in
//    the process): PIX, RenderDoc and DRED show them
//  - the passes' GPU times (RX_D3D12_GPU_TIMES=<presents>): timestamps at their edges, a report every <presents> presents,
//    with the GPU's idle between command lists and how much of it was the GPU waiting for the replay's next list
//  - captures of the draw log's frame: PIX (RX_D3D12_PIX=<file.wpix>) and RenderDoc (RX_D3D12_RENDERDOC=<path template>)
// No tool is a dependency: each is loaded when a switch asks for it, and one that is missing is logged and left out.
#include "d3d_cachefile.h"   // (cache_file: the lost device's mark)
#include "d3d_internal.h"
#include "d3d_crumbs.h"
#include "d3d_recorder.h"
#include "../vk/vk_paths.h"   // (cache_path: the mark a lost device leaves)

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <unordered_map>

// (ID3D12InfoQueue::GetMessage is declared after windows.h's GetMessage macro, so under the macro's name: calls keep the macro)

namespace d3d {

int markers;
uint64_t marks_key;
bool pass_tracking;

int debug_level() {   // RX_D3D12_DEBUG: 1 the debug layer, 2 with GPU-based validation (Windows' Graphics Tools)
    static const int level = env_int("RX_D3D12_DEBUG", 0);
    return level;
}

namespace {

// (markers 2) each list's marks, in order, for its last few recordings (a list is recorded again while the GPU still runs what it
// recorded before). A removed device's report names the draw or dispatch that did not finish from them: the recording whose marks
// DRED's node holds as many SetMarker operations as, and the mark the operation followed (the B580's driver keeps no breadcrumb
// contexts, and no page fault's address)
std::mutex marks_mu;
std::unordered_map<const void*, std::deque<std::vector<std::string>>> marks_of;   // (marks_mu) by the list, the newest last
// (marks_mu) each list's name: under the debug layer, DRED's node holds the layer's own list, named "<ours> (debug layer
// indirect)", and not the one marked
std::unordered_map<const void*, std::string> list_names;

/// The marks kept of the list DRED's node names (marks_mu held): by its pointer, else by its name
const std::deque<std::vector<std::string>>* marks_for(const void* list, const std::string& name) {
    if (const auto it = marks_of.find(list); it != marks_of.end()) return &it->second;
    for (const auto& [l, ours] : list_names)
        if (name == ours || name.rfind(ours + " (", 0) == 0)
            if (const auto it = marks_of.find(l); it != marks_of.end()) return &it->second;
    return nullptr;
}

/// The newest folder under %ProgramFiles%\<sub>: PIX's are named for their versions (2610.28), so the greatest name is the newest
std::wstring newest_in_program_files(const wchar_t* sub) {
    wchar_t pf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH);
    const std::wstring root = std::wstring(pf, n > 0 && n < MAX_PATH ? n : 0) + L"\\" + sub + L"\\";
    std::wstring newest;
    WIN32_FIND_DATAW fd;
    if (HANDLE h = FindFirstFileW((root + L"*").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.' && newest < fd.cFileName)
                newest = fd.cFileName;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return newest.empty() ? std::wstring() : root + newest;
}

// ---------------------------------------------------------------- PIX's programmatic capture

// RX_D3D12_PIX=<file.wpix>: a PIX GPU capture of the frame the draw log takes (RX_D3D12_LOG_DRAWS or _BUSY), so that its
// draws and the log's lines are the same ones. PIX's capturer (the newest PIX installed in Program Files) is loaded before the
// device is made, as PIX asks; its programmatic capture (pix3_win.h's PIXBeginCapture2 and PIXEndCapture) brackets the frame:
// begun at the present before it, ended at the present that ends it
HMODULE pix_dll;
std::wstring pix_file;

void pix_load() {
    const char* file = getenv("RX_D3D12_PIX");
    if (!file || !*file) return;
    const std::wstring dir = newest_in_program_files(L"Microsoft PIX");
    if (!dir.empty()) pix_dll = LoadLibraryW((dir + L"\\WinPixGpuCapturer.dll").c_str());
    if (!pix_dll) {
        logf("d3d12: RX_D3D12_PIX: PIX's capturer did not load (PIX is not installed in Program Files): no capture");
        return;
    }
    pix_file = widen(file);
    logf("d3d12: RX_D3D12_PIX: PIX's capturer is loaded (%s): the draw log's frame is captured", narrow(dir.c_str()).c_str());
}

void pix_present(int64_t number, int64_t logged) {
    static int stage;   // (0 waiting for the frame, 1 capturing it, 2 done)
    if (!pix_dll || logged < 0 || stage == 2) return;
    rec::settle();   // (RX_D3D12_RECORDER: the lists before the capture's start or end executed)
    if (stage == 0 && number == logged) {
        // (PIXCaptureParameters: a union whose GPU member is the file's name, and whose timing member is larger)
        union {
            PCWSTR file;
            unsigned char size[128];
        } p{};
        p.file = pix_file.c_str();
        using Begin = HRESULT(WINAPI*)(const void*);
        const auto begin = (Begin)(void*)GetProcAddress(pix_dll, "BeginProgrammaticGpuCapture");
        const HRESULT hr = begin ? begin(&p) : E_NOINTERFACE;
        logf("d3d12: RX_D3D12_PIX: the capture of the frame after present %lld %s (%#lx)", (long long)number,
             SUCCEEDED(hr) ? "begins" : "did not begin", (unsigned long)hr);
        stage = SUCCEEDED(hr) ? 1 : 2;
    } else if (stage == 1 && number > logged) {
        using End = HRESULT(WINAPI*)(BOOL);
        const auto end = (End)(void*)GetProcAddress(pix_dll, "EndProgrammaticGpuCapture");
        const HRESULT hr = end ? end(FALSE) : E_NOINTERFACE;
        logf("d3d12: RX_D3D12_PIX: the capture ends at present %lld (%#lx)", (long long)number, (unsigned long)hr);
        stage = 2;
    }
}

// ---------------------------------------------------------------- RenderDoc's in-application capture

// RX_D3D12_RENDERDOC=<path template>: RenderDoc's capture of the draw log's frame, as RX_D3D12_PIX's. renderdoc.dll is loaded
// before the device is made, so that RenderDoc wraps it: RX_D3D12_RENDERDOC_DLL=<its path>, else the installer's (Program Files\
// RenderDoc), else the portable one docs/d3d12-tools.md puts in %LOCALAPPDATA%\Programs\RenderDoc. When RenderDoc launched the
// game its DLL is in the process already, and that one is used.
// (renderdoc_app.h's RENDERDOC_API_1_6_0, MIT: a table of functions in this order. Only the ones used are typed)
struct RdocApi {
    void* get_api_version;
    int(__cdecl* set_option_u32)(int option, uint32_t value);
    void *set_option_f32, *get_option_u32, *get_option_f32, *set_focus_keys, *set_capture_keys, *get_overlay_bits;
    void(__cdecl* mask_overlay_bits)(uint32_t and_mask, uint32_t or_mask);
    void *shutdown, *unload_crash_handler;
    void(__cdecl* set_capture_path_template)(const char* path);
    void* get_capture_path_template;
    uint32_t(__cdecl* get_num_captures)();
    uint32_t(__cdecl* get_capture)(uint32_t index, char* path, uint32_t* path_length, uint64_t* timestamp);
    void *trigger_capture, *is_target_control_connected, *launch_replay_ui, *set_active_window;
    void(__cdecl* start_frame_capture)(void* device, void* window);
    uint32_t(__cdecl* is_frame_capturing)();
    uint32_t(__cdecl* end_frame_capture)(void* device, void* window);
};
constexpr int kRdocApi160 = 10600;            // eRENDERDOC_API_Version_1_6_0
constexpr int kRdocOptionApiValidation = 2;   // eRENDERDOC_Option_APIValidation
RdocApi* rdoc;
bool rdoc_capture;   // (RX_D3D12_RENDERDOC set: the draw log's frame is captured)

void rdoc_load() {
    const char* file = getenv("RX_D3D12_RENDERDOC");
    HMODULE m = GetModuleHandleW(L"renderdoc.dll");
    const bool launched = m != nullptr;
    if (!m && file && *file && pix_dll) {   // (two capture tools wrapping one device: PIX's alone)
        logf("d3d12: RX_D3D12_RENDERDOC and RX_D3D12_PIX are both set: PIX captures, RenderDoc is not loaded");
        return;
    }
    if (!m && file && *file) {
        std::vector<std::wstring> paths;
        if (const char* dll = getenv("RX_D3D12_RENDERDOC_DLL"); dll && *dll) paths.push_back(widen(dll));
        wchar_t pf[MAX_PATH], la[MAX_PATH];
        if (DWORD n = GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH); n > 0 && n < MAX_PATH)
            paths.push_back(std::wstring(pf, n) + L"\\RenderDoc\\renderdoc.dll");
        if (DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH); n > 0 && n < MAX_PATH) {
            const std::wstring root = std::wstring(la, n) + L"\\Programs\\RenderDoc";
            WIN32_FIND_DATAW fd;   // (the portable zip's folder, RenderDoc_<version>_64: the greatest name)
            std::wstring newest;
            if (HANDLE h = FindFirstFileW((root + L"\\RenderDoc_*").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && newest < fd.cFileName) newest = fd.cFileName;
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            if (!newest.empty()) paths.push_back(root + L"\\" + newest + L"\\renderdoc.dll");
        }
        for (const std::wstring& p : paths)
            if ((m = LoadLibraryW(p.c_str()))) {
                logf("d3d12: RX_D3D12_RENDERDOC: RenderDoc is loaded from %s", narrow(p.c_str()).c_str());
                break;
            }
        if (!m) {
            logf("d3d12: RX_D3D12_RENDERDOC: renderdoc.dll did not load (RX_D3D12_RENDERDOC_DLL, Program Files, or "
                 "%%LOCALAPPDATA%%\\Programs\\RenderDoc): no capture");
            return;
        }
    }
    if (!m) return;
    using GetApi = int(__cdecl*)(int, void**);
    const auto get = (GetApi)(void*)GetProcAddress(m, "RENDERDOC_GetAPI");
    void* api = nullptr;
    if (!get || !get(kRdocApi160, &api) || !api) {
        logf("d3d12: RenderDoc is in the process, but gives no API 1.6: no in-application capture");
        return;
    }
    rdoc = static_cast<RdocApi*>(api);
    if (launched) logf("d3d12: RenderDoc launched the game: the passes are marked for it");
    if (file && *file) {
        rdoc_capture = true;
        rdoc->set_capture_path_template(file);
        rdoc->mask_overlay_bits(0, 0);   // (no overlay in the picture: shots stay the game's)
        rdoc->set_option_u32(kRdocOptionApiValidation, debug_level() > 0 ? 1 : 0);
        logf("d3d12: RX_D3D12_RENDERDOC: the draw log's frame is captured to %s*", file);
    }
}

void rdoc_present(int64_t number, int64_t logged) {
    static int stage;   // (0 waiting for the frame, 1 capturing it, 2 done)
    if (!rdoc || !rdoc_capture || logged < 0 || stage == 2) return;
    rec::settle();   // (RX_D3D12_RECORDER: the lists before the capture's start or end executed)
    if (stage == 0 && number == logged) {
        rdoc->start_frame_capture(dev.dev.get(), nullptr);
        logf("d3d12: RX_D3D12_RENDERDOC: the capture of the frame after present %lld begins", (long long)number);
        stage = 1;
    } else if (stage == 1 && number > logged) {
        const uint32_t ok = rdoc->end_frame_capture(dev.dev.get(), nullptr);
        char path[1024] = "";
        uint32_t len = sizeof path;
        const uint32_t n = rdoc->get_num_captures ? rdoc->get_num_captures() : 0;
        if (ok && n) rdoc->get_capture(n - 1, path, &len, nullptr);
        logf("d3d12: RX_D3D12_RENDERDOC: the capture ends at present %lld: %s%s", (long long)number, ok ? "written to " : "failed",
             ok ? path : "");
        stage = 2;
    }
}

// ---------------------------------------------------------------- the debug layer

void __stdcall message_logged(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, LPCSTR text, void*);

DWORD message_cookie;   // (the info queue's callback: messages are logged as they come)

void debug_layer_on() {
    const int level = debug_level();
    if (level <= 0) return;
    Ref<ID3D12Debug> d;
    if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(d.put())))) {
        logf("d3d12: RX_D3D12_DEBUG: there is no debug layer (Windows' Graphics Tools are not installed)");
        return;
    }
    d->EnableDebugLayer();
    Ref<ID3D12Debug1> d1;
    if (level >= 2 && SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(d1.put())))) d1->SetEnableGPUBasedValidation(TRUE);
    Ref<ID3D12Debug5> d5;   // (objects this back end leaves unnamed get the layer's names in its messages)
    if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(d5.put())))) d5->SetEnableAutoName(TRUE);
    logf("d3d12: the debug layer is on%s", level >= 3   ? ", with GPU-based validation of the draw log's frame"
                                            : level >= 2 ? ", with GPU-based validation"
                                                         : "");
}

// RX_D3D12_DEBUG=3: GPU-based validation of the draw log's frame alone (RX_D3D12_LOG_DRAWS or _BUSY). The layer patches a
// pipeline's shaders for a list's mode when a list in that mode first binds it (SetPipelineState, on the replay's thread),
// unless the device's PipelineStateCreateFlags have them made with the pipeline. Every list validated (=2) ran the walk route
// at 0.1 fps from the save's loading on, one replay run taking 228 s. Here the other lists' shaders track resource states
// only, made with each pipeline on the workers that make it (patched when bound instead, the route stopped at the save's
// loading as under =2), and the frame's lists are validated as =2 validates every list. "3:none" leaves the other lists'
// shaders unpatched (the states their shaders change are then unknown to it). With the layer of OS build 29704 the route
// reaches play at 4 to 10 fps, and the layer crashes at the frame's first SetPipelineState. docs/d3d12-tools.md section 3.1
bool gbv_one_frame;
D3D12_GPU_BASED_VALIDATION_SHADER_PATCH_MODE gbv_others = D3D12_GPU_BASED_VALIDATION_SHADER_PATCH_MODE_STATE_TRACKING_ONLY;
int64_t gbv_presents, gbv_logged = -1;   // (diag_present's: the presents so far, and the draw log's frame)
int gbv_lists;                           // (the frame's lists validated)

void gbv_setup() {
    if (debug_level() < 3) return;
    const char* e = getenv("RX_D3D12_DEBUG");
    if (e && strstr(e, ":none")) gbv_others = D3D12_GPU_BASED_VALIDATION_SHADER_PATCH_MODE_NONE;
    D3D12_DEBUG_DEVICE_GPU_BASED_VALIDATION_SETTINGS s{};
    s.MaxMessagesPerCommandList = 256;
    s.DefaultShaderPatchMode = gbv_others;
    if (gbv_others == D3D12_GPU_BASED_VALIDATION_SHADER_PATCH_MODE_STATE_TRACKING_ONLY)
        s.PipelineStateCreateFlags = D3D12_GPU_BASED_VALIDATION_PIPELINE_STATE_CREATE_FLAG_FRONT_LOAD_CREATE_TRACKING_ONLY_SHADERS;
    Ref<ID3D12DebugDevice1> d;
    HRESULT hr = E_NOINTERFACE;
    if (SUCCEEDED(dev.dev->QueryInterface(IID_PPV_ARGS(d.put()))))
        hr = d->SetDebugParameter(D3D12_DEBUG_DEVICE_PARAMETER_GPU_BASED_VALIDATION_SETTINGS, &s, sizeof s);
    gbv_one_frame = SUCCEEDED(hr);
    logf("d3d12: GPU-based validation: %s (%#lx)",
         !gbv_one_frame ? "not limited to one frame: every list is validated"
         : gbv_others == D3D12_GPU_BASED_VALIDATION_SHADER_PATCH_MODE_NONE
             ? "the draw log's frame alone, the other lists' shaders unpatched"
             : "the draw log's frame alone, the other lists' shaders tracking resource states",
         (unsigned long)hr);
}

/// (RX_D3D12_DEBUG=3) a list opened: validated in the draw log's frame, else as the other lists are
void gbv_list_opened(ID3D12GraphicsCommandList* l) {
    if (!gbv_one_frame) return;
    Ref<ID3D12DebugCommandList1> d;
    if (FAILED(l->QueryInterface(IID_PPV_ARGS(d.put())))) return;
    const bool frame = gbv_logged >= 0 && gbv_presents == gbv_logged;
    D3D12_DEBUG_COMMAND_LIST_GPU_BASED_VALIDATION_SETTINGS s{};
    s.ShaderPatchMode = frame ? D3D12_GPU_BASED_VALIDATION_SHADER_PATCH_MODE_UNGUARDED_VALIDATION : gbv_others;
    const HRESULT hr = d->SetDebugParameter(D3D12_DEBUG_COMMAND_LIST_PARAMETER_GPU_BASED_VALIDATION_SETTINGS, &s, sizeof s);
    if (frame && !gbv_lists++)
        logf("d3d12: GPU-based validation: the frame after present %lld is validated (%#lx)", (long long)gbv_presents,
             (unsigned long)hr);
}

void info_queue_setup() {
    if (debug_level() <= 0 || FAILED(dev.dev->QueryInterface(IID_PPV_ARGS(dev.info.put())))) return;
    D3D12_MESSAGE_SEVERITY deny[] = {D3D12_MESSAGE_SEVERITY_INFO, D3D12_MESSAGE_SEVERITY_MESSAGE};
    // (989: CheckFeatureSupport is superseded by CheckFeatureSupport1, which takes an Agility SDK version: this back end runs on
    // the OS's runtime, so the capabilities it reports are the ones it has. 820, 821: a clear to another value than the target's
    // optimized clear value, which the game does at most clears: a hint about speed, over 1000 in the first two minutes. The
    // warnings below say what they do is well defined, and took the most of the first 1000 messages logged in a run of the
    // route, leaving none for what came before a removed device: 679, a pixel shader writing a target the pipeline has none
    // for (the writes are dropped); 245, an input element read as another type than its format (the format decides); 1361, a
    // comparison function on a sampler whose filter does not compare (it is not used); 1477, a depth format on a pipeline
    // that neither tests nor writes depth. 1361 and 1477 are newer than llvm-mingw's header, so by their numbers)
    D3D12_MESSAGE_ID ids[] = {D3D12_MESSAGE_ID_DEPRECATED_API, D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
                              D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE,
                              D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET,
                              D3D12_MESSAGE_ID_CREATEINPUTLAYOUT_TYPE_MISMATCH, (D3D12_MESSAGE_ID)1361, (D3D12_MESSAGE_ID)1477};
    D3D12_INFO_QUEUE_FILTER filter{};
    filter.DenyList.NumSeverities = 2;
    filter.DenyList.pSeverityList = deny;
    filter.DenyList.NumIDs = (UINT)(sizeof ids / sizeof ids[0]);
    filter.DenyList.pIDList = ids;
    dev.info->PushStorageFilter(&filter);
    // (the callback logs a message when it is made, so that it lands beside the draw log's line of the draw that made it; without
    // ID3D12InfoQueue1, debug_messages reads the stored ones at each flush)
    Ref<ID3D12InfoQueue1> q1;
    if (SUCCEEDED(dev.info->QueryInterface(IID_PPV_ARGS(q1.put()))) &&
        SUCCEEDED(q1->RegisterMessageCallback(message_logged, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &message_cookie)))
        logf("d3d12: the debug layer's messages are logged as they come");
}

std::atomic<int> messages_logged{0};

void log_message(D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, const char* text) {
    static const char* const severity_names[] = {"corruption", "error", "warning", "info", "message"};
    const int n = messages_logged++;
    if (n < 1000)
        logf("d3d12: debug layer: %s %d: %s", (unsigned)severity < 5 ? severity_names[severity] : "?", (int)id, text ? text : "");
    else if (n == 1000)
        logf("d3d12: debug layer: the messages after the first 1000 are not logged");
}

void __stdcall message_logged(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, LPCSTR text, void*) {
    log_message(severity, id, text);
}

// ---------------------------------------------------------------- DRED

// doc: docs/d3d12.md#11-finding-a-fault
// The breadcrumbs (a write after each operation of each command list) cost the B580 0.8 ms of GPU a frame standing in the
// market (10.7 against 9.9 ms); the page faults and the breadcrumbs' contexts nothing to be seen. So a run tracks the page
// faults alone, and the run after a lost device everything, once: a lost device leaves a mark in cache/ (dred_mark_lost), the
// next start takes it away and turns all on. RX_D3D12_DRED=1: all, always; =0: nothing
const char* const kDredMark = "d3d12_device_lost.mark";

/// 0: off (=0), 1: all (=1), 2: the page faults, all when the last run lost its device (unset, or another value)
int dred_mode() {
    static const int mode = [] {
        const char* e = getenv("RX_D3D12_DRED");
        return !e ? 2 : !strcmp(e, "0") ? 0 : !strcmp(e, "1") ? 1 : 2;
    }();
    return mode;
}

bool dred_on() { return dred_mode() != 0; }

/// (a lost device) the mark that turns all of DRED on at the next start
void dred_mark_lost() {
    if (!dred_on()) return;
    if (FILE* f = fopen(cache_file(kDredMark).c_str(), "wb")) fclose(f);
}

bool lost_last = false;   // (dred_settings) the last run lost its device: its mark was there

void dred_settings() {
    if (!dred_on()) {
        logf("d3d12: RX_D3D12_DRED=0: DRED is off (a removed device says only that it was)");
        return;
    }
    // (the breadcrumbs: each command list's operations and how far the GPU got through them; their contexts: the PIX events
    // around them, the passes when RX_D3D12_MARKERS is on; the page faults: the allocations at and near the address)
    const bool marked = dred_mode() == 2 && remove(cache_file(kDredMark).c_str()) == 0;   // (this start only)
    const bool all = dred_mode() == 1 || marked;
    lost_last = marked;
    const D3D12_DRED_ENABLEMENT crumbs = all ? D3D12_DRED_ENABLEMENT_FORCED_ON : D3D12_DRED_ENABLEMENT_FORCED_OFF;
    const char* const why = dred_mode() == 1 ? "RX_D3D12_DRED=1" : "the last run lost its device";
    Ref<ID3D12DeviceRemovedExtendedDataSettings1> s1;
    Ref<ID3D12DeviceRemovedExtendedDataSettings> s;
    const HRESULT h1 = D3D12GetDebugInterface(IID_PPV_ARGS(s1.put()));
    if (SUCCEEDED(h1)) {
        s1->SetAutoBreadcrumbsEnablement(crumbs);
        s1->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        s1->SetBreadcrumbContextEnablement(crumbs);
        if (all) logf("d3d12: DRED: breadcrumbs, their contexts and page faults forced on (%s)", why);
        else logf("d3d12: DRED: page faults on; breadcrumbs off (on at the start after a lost device, or RX_D3D12_DRED=1)");
    } else if (const HRESULT h = D3D12GetDebugInterface(IID_PPV_ARGS(s.put())); SUCCEEDED(h)) {
        s->SetAutoBreadcrumbsEnablement(crumbs);
        s->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        logf("d3d12: DRED: page faults on, breadcrumbs %s; no contexts (settings 1: %#lx)", all ? "on" : "off", (unsigned long)h1);
    } else {
        logf("d3d12: DRED: no settings (%#lx, %#lx): a removed device says what the runtime keeps by itself", (unsigned long)h1,
             (unsigned long)h);
    }
}

const char* op_name(D3D12_AUTO_BREADCRUMB_OP op) {
    static const char* const names[] = {"SetMarker", "BeginEvent", "EndEvent", "DrawInstanced", "DrawIndexedInstanced",
                                        "ExecuteIndirect", "Dispatch", "CopyBufferRegion", "CopyTextureRegion", "CopyResource",
                                        "CopyTiles", "ResolveSubresource", "ClearRenderTargetView", "ClearUnorderedAccessView",
                                        "ClearDepthStencilView", "ResourceBarrier", "ExecuteBundle", "Present", "ResolveQueryData",
                                        "BeginSubmission", "EndSubmission"};
    if ((unsigned)op < sizeof names / sizeof names[0]) return names[op];
    switch (op) {
    case D3D12_AUTO_BREADCRUMB_OP_WRITEBUFFERIMMEDIATE: return "WriteBufferImmediate";
    case D3D12_AUTO_BREADCRUMB_OP_SETPIPELINESTATE1: return "SetPipelineState1";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH: return "DispatchMesh";
    case D3D12_AUTO_BREADCRUMB_OP_BARRIER: return "Barrier";
    case D3D12_AUTO_BREADCRUMB_OP_BEGIN_COMMAND_LIST: return "BeginCommandList";
    default: return "?";
    }
}

const char* allocation_type(D3D12_DRED_ALLOCATION_TYPE t) {
    switch (t) {
    case D3D12_DRED_ALLOCATION_TYPE_RESOURCE: return "resource";
    case D3D12_DRED_ALLOCATION_TYPE_HEAP: return "heap";
    case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP: return "descriptor heap";
    case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP: return "query heap";
    case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE: return "pipeline";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_LIST: return "command list";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR: return "command allocator";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_SIGNATURE: return "command signature";
    default: return "other";
    }
}

std::string name_of(const char* a, const wchar_t* w) {
    if (a && *a) return a;
    if (w && *w) return narrow(w);
    return "(no name)";
}

void log_allocations(const char* what, const D3D12_DRED_ALLOCATION_NODE1* node) {
    int n = 0;
    for (; node && n < 12; node = node->pNext, n++)
        logf("d3d12: device lost:   %s: %s, %s", what, allocation_type(node->AllocationType),
             name_of(node->ObjectNameA, node->ObjectNameW).c_str());
    if (node) logf("d3d12: device lost:   %s: more", what);
}

/// (a page fault's address) the back end's buffers at it, else the nearest on each side: DRED names the allocations at an
/// address, none past a buffer's end, and on the B580's driver none at all there (the pools opened in place among them)
void spans_around(uint64_t va) {
    std::vector<VaSpan> s;
    draw_spans(s);
    pool_spans(s);
    const VaSpan *below = nullptr, *above = nullptr;
    int at = 0;
    for (const VaSpan& x : s) {
        if (x.lo <= va && va < x.hi) {
            if (at++ < 4)
                logf("d3d12: device lost:   in %s (GPU %#llx-%#llx) at +%#llx", x.what.c_str(), (unsigned long long)x.lo,
                     (unsigned long long)x.hi, (unsigned long long)(va - x.lo));
        } else if (x.hi <= va) {
            if (!below || x.hi > below->hi) below = &x;
        } else if (!above || x.lo < above->lo) {
            above = &x;
        }
    }
    if (!at && below)
        logf("d3d12: device lost:   %#llx past the end of %s (GPU %#llx-%#llx)", (unsigned long long)(va - below->hi),
             below->what.c_str(), (unsigned long long)below->lo, (unsigned long long)below->hi);
    if (!at && above)
        logf("d3d12: device lost:   %#llx before the start of %s (GPU %#llx-%#llx)", (unsigned long long)(above->lo - va),
             above->what.c_str(), (unsigned long long)above->lo, (unsigned long long)above->hi);
    logf("d3d12: device lost:   (of the back end's %zu buffers it knows: its rings and the pools opened in place)", s.size());
}

}  // namespace

void dred_report() {
    crumbs_report();   // (our own breadcrumbs, whatever DRED is set to)
    if (!dev.dev || !dred_on()) return;
    dred_mark_lost();   // (the next start with the breadcrumbs, to say which operation)
    Ref<ID3D12DeviceRemovedExtendedData2> d2;
    Ref<ID3D12DeviceRemovedExtendedData1> d1;
    if (SUCCEEDED(dev.dev->QueryInterface(IID_PPV_ARGS(d2.put())))) {
        static const char* const states[] = {"unknown", "?", "?", "hung", "?", "?", "faulted", "page faulted"};
        const D3D12_DRED_DEVICE_STATE st = d2->GetDeviceState();
        logf("d3d12: device lost: DRED says the device %s", (unsigned)st < 8 ? states[st] : "?");
    }
    const D3D12_AUTO_BREADCRUMB_NODE1* head = nullptr;
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 crumbs{};
    if (SUCCEEDED(dev.dev->QueryInterface(IID_PPV_ARGS(d1.put()))) && SUCCEEDED(d1->GetAutoBreadcrumbsOutput1(&crumbs)))
        head = crumbs.pHeadAutoBreadcrumbNode;
    int lists = 0, unfinished = 0;
    for (const D3D12_AUTO_BREADCRUMB_NODE1* node = head; node && lists < 64; node = node->pNext, lists++) {
        const UINT done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
        if (done >= node->BreadcrumbCount || unfinished >= 4) continue;   // (finished; or enough said)
        unfinished++;
        logf("d3d12: device lost: %s on %s: %u of its %u operations done", name_of(node->pCommandListDebugNameA,
             node->pCommandListDebugNameW).c_str(), name_of(node->pCommandQueueDebugNameA, node->pCommandQueueDebugNameW).c_str(),
             done, node->BreadcrumbCount);
        // (the pass it was in: the last context at or before the operation that did not finish)
        const wchar_t* context = nullptr;
        UINT context_at = 0;
        for (UINT i = 0; i < node->BreadcrumbContextsCount; i++) {
            const D3D12_DRED_BREADCRUMB_CONTEXT& c = node->pBreadcrumbContexts[i];
            if (c.BreadcrumbIndex <= done && (!context || c.BreadcrumbIndex >= context_at)) context = c.pContextString, context_at = c.BreadcrumbIndex;
        }
        if (context) logf("d3d12: device lost:   in \"%s\" (operation %u)", narrow(context).c_str(), context_at);
        else logf("d3d12: device lost:   no context at or before it (%u kept in this list)", node->BreadcrumbContextsCount);
        std::string ops;
        // (a list the GPU had started: 12 operations before it, and what was left of it to its end when that is near, the
        // bounce's copies back to the pools among them; else 24)
        const UINT left = node->BreadcrumbCount - std::min(done, node->BreadcrumbCount);
        const UINT from = done > 12 ? done - 12 : 0;
        const UINT to = !done ? std::min(node->BreadcrumbCount, 4u) : left <= 48 ? node->BreadcrumbCount : done + 24;
        for (UINT i = from; node->pCommandHistory && i < to; i++) {
            ops += i == done ? " [" : " ";
            ops += op_name(node->pCommandHistory[i]);
            ops += i == done ? "]" : "";
        }
        log_long("d3d12: device lost:   operations " + std::to_string(from) + ".." + std::to_string(to ? to - 1 : 0) + ":" + ops +
                 " (the bracketed one did not finish)");
        if (markers >= 2 && node->pCommandHistory) {   // (the mark it followed: the SetMarkers before it, counted)
            UINT seen = 0, all = 0;
            for (UINT i = 0; i < node->BreadcrumbCount; i++)
                if (node->pCommandHistory[i] == D3D12_AUTO_BREADCRUMB_OP_SETMARKER) all++, seen += i < done;
            std::lock_guard<std::mutex> g(marks_mu);
            const auto* kept = marks_for(node->pCommandList, name_of(node->pCommandListDebugNameA, node->pCommandListDebugNameW));
            const std::vector<std::string>* marks = nullptr;
            std::string sizes;
            if (kept)
                for (auto r = kept->rbegin(); r != kept->rend(); ++r) {
                    sizes += " " + std::to_string(r->size());
                    if (!marks && r->size() == all) marks = &*r;
                }
            if (!marks) {
                logf("d3d12: device lost:   no recording of its %u marks kept (the newest first:%s)", all, sizes.c_str());
            } else if (!seen) {
                logf("d3d12: device lost:   before its first mark (of %u)", all);
            } else {   // (and the one before it; with RX_D3D12_MARKERS=3 each holds what its draw binds: long lines, in pieces)
                if (seen >= 2) log_long("d3d12: device lost:   mark " + std::to_string(seen - 1) + ": " + (*marks)[seen - 2]);
                log_long("d3d12: device lost:   after mark " + std::to_string(seen) + " of " + std::to_string(all) + ": " +
                         (*marks)[seen - 1]);
                // (and the marks after it, their first words: the GPU runs the draws after one together with it, and one of them
                // may be the one that faulted)
                for (UINT j = seen; j < all && j < seen + 12; j++) {
                    const std::string& m = (*marks)[j];
                    logf("d3d12: device lost:   then mark %u: %s", j + 1, m.substr(0, std::min<size_t>(m.find(';'), 160)).c_str());
                }
            }
        }
    }
    if (head && !unfinished) logf("d3d12: device lost: every command list DRED kept had finished");
    D3D12_DRED_PAGE_FAULT_OUTPUT2 f2{};
    D3D12_DRED_PAGE_FAULT_OUTPUT1 f1{};
    const HRESULT h2 = d2 ? d2->GetPageFaultAllocationOutput2(&f2) : E_NOINTERFACE;
    const HRESULT h1 = d1 ? d1->GetPageFaultAllocationOutput1(&f1) : E_NOINTERFACE;
    if (SUCCEEDED(h2) && f2.PageFaultVA) {
        logf("d3d12: device lost: a page fault at GPU address %#llx (flags %#x)", (unsigned long long)f2.PageFaultVA,
             (unsigned)f2.PageFaultFlags);
        log_allocations("there", f2.pHeadExistingAllocationNode);
        log_allocations("freed there lately", f2.pHeadRecentFreedAllocationNode);
        spans_around(f2.PageFaultVA);
    } else if (SUCCEEDED(h1) && f1.PageFaultVA) {
        logf("d3d12: device lost: a page fault at GPU address %#llx", (unsigned long long)f1.PageFaultVA);
        log_allocations("there", f1.pHeadExistingAllocationNode);
        log_allocations("freed there lately", f1.pHeadRecentFreedAllocationNode);
        spans_around(f1.PageFaultVA);
    } else {
        logf("d3d12: device lost: DRED gives no page fault's address (%#lx, %#lx)", (unsigned long)h2, (unsigned long)h1);
    }
}

void debug_messages() {
    if (!dev.info || message_cookie) return;   // (with the callback, each was logged when it came)
    const UINT64 n = dev.info->GetNumStoredMessages();
    for (UINT64 i = 0; i < n; i++) {
        SIZE_T len = 0;
        if (FAILED(dev.info->GetMessage(i, nullptr, &len)) || !len) continue;
        std::vector<uint64_t> m((len + 7) / 8);
        auto* msg = reinterpret_cast<D3D12_MESSAGE*>(m.data());
        if (FAILED(dev.info->GetMessage(i, msg, &len))) continue;
        log_message(msg->Severity, msg->ID, msg->pDescription);
    }
    dev.info->ClearStoredMessages();
}

void name_object(ID3D12Object* o, const char* fmt, ...) {
    if (!o) return;
    char b[256];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    o->SetName(widen(b).c_str());
}

// ---------------------------------------------------------------- passes: markers and GPU times

namespace {

int times_every;   // (RX_D3D12_GPU_TIMES) presents a report covers; 0: no timers
// (RX_D3D12_GPU_TIMES=<presents>,draws) each draw timed too, from the pass's timestamp before it (its first, or the last draw's)
// to one after it, summed by program and by where it reads: a report of its own. A timestamp waits for what came before it
// to finish, so each draw is timed with the pipeline drained: its time is more than its share of an untimed pass, and the
// draws' sum more than the passes'. Their names begin "draw: "; the passes' report leaves them out
bool draw_times;
int64_t draw_prev = -1;   // (the open pass's last timestamp on the open list; -1: none)
// (RX_D3D12_GPU_TIMES=<presents>,places) each list by its place in its frame (its first list 0, the frame by the presents
// before its recording): the time the replay took to record it since the list before was sent, the GPU's idle before it,
// whether the GPU began it as it was sent (it waited for the replay) or how long after (it was behind, busy with the lists
// before), its time on the GPU, and the pass it began with most often. Where the GPU waits, a faster replay shortens the
// frame; where it is behind, only less GPU work does
constexpr int kPlaces = 40;   // (the last holds every place from it on)
struct Place {
    uint64_t lists = 0, gap_ticks = 0, busy_ticks = 0, waited = 0;
    double behind_ms = 0, record_ms = 0;
    std::unordered_map<uint32_t, uint32_t> first;   // (the pass it began with: how often)
};
bool place_times;
std::vector<Place> places;
int64_t place_frame = -1;
int place_next = 0;

/// The pass the replay is in: draws to one set of targets, dispatches, copies, or the present's copy
struct PassNow {
    Pass kind = Pass::none;
    uint64_t key = 0;     // (draws: their targets' views)
    std::string text;     // its name
    uint32_t name = 0;    // (its name's id: the times are summed by it)
    std::wstring label;   // its event's text: its number in the frame and its name
    bool event_open = false;
    int64_t stamp = -1;   // its first timestamp in the open list (-1: none)
} now;
int frame_passes;   // (passes begun this frame)
// (diag_aside) the pass the aside interrupted, begun again after it
struct {
    bool on = false;
    Pass kind = Pass::none;
    uint64_t key = 0;
    std::string text;
} aside;

// the timers: a ring of timestamp queries, resolved into a readback buffer as each list closes, read once its fence value passed
constexpr uint32_t kQueries = 1u << 15;
Ref<ID3D12QueryHeap> query_heap;
Ref<ID3D12Resource> query_read;
const uint64_t* query_map;
uint64_t query_next;     // (the queries taken, ever: a query's index is this mod kQueries)
uint64_t query_unread;   // (the queries taken whose results were not read yet)
uint64_t ticks_per_s;
struct Span {
    uint32_t name;
    uint64_t q0, q1;
};
struct ListTimes {
    uint64_t value = 0;          // its fence value
    uint64_t first = 0, count = 0;   // its queries: [first, first + count)
    int64_t frame = 0;
    int64_t sent = 0;            // its submit on the CPU's clock (QueryPerformanceCounter), as it closed
    std::vector<Span> spans;     // its passes' (name 0: the list itself)
};
ListTimes open_list;
bool list_timed;
std::deque<ListTimes> waiting;
std::vector<std::string> names{"(command lists)"};
std::unordered_map<std::string, uint32_t> name_ids;
// the report's window
struct Sum {
    uint64_t ticks = 0, count = 0;
};
std::vector<Sum> sums;
int64_t window_frames, window_first = -1, window_last = -1, last_frame_seen = -1, dropped;
int64_t frame_now;   // (presents so far: the frame the replay records)
int64_t presents_in_window;
// The GPU's idle between two timed lists in a row (the gap from one's last timestamp to the next's first), on the CPU's clock
// through a calibration taken at each report: a list the GPU began within kWaitedMs of its submit found the GPU idle, waiting
// for it (the replay was still recording it); before one sent earlier the gap is the GPU's own, between two lists it held
constexpr double kWaitedMs = 0.25;
struct Idle {
    uint64_t prev_end = 0;      // (the last timed list's last timestamp; 0: none, or a list between went untimed)
    int64_t prev_sent = 0, prev_frame = -1;
    uint64_t cal_gpu = 0;       // (the calibration: the GPU's timestamp and the CPU's counter at one instant)
    int64_t cal_cpu = 0;
    double cpu_per_tick = 0;    // (counter ticks a timestamp tick)
    uint64_t gaps = 0, ticks = 0;                 // the window's
    uint64_t waited = 0, waited_ticks = 0;        // (before lists the GPU began as they were sent)
    double waited_record_ms = 0;                  // (those lists' time on the CPU since the list before was sent)
    uint64_t frame_first_ticks = 0;               // (before a frame's first list)
    std::vector<Sum> before;                      // waited gaps by the first pass of the list after them
    std::deque<std::pair<int64_t, int64_t>> stops;   // the queues' stops at a wait (from, to on the CPU's counter), the last 256
    double waited_stopped_ms = 0;                 // (the waited gaps' time while a queue was stopped)
    uint64_t waited_stopped = 0;                  // (the waited gaps a stop overlapped)
    uint64_t went_on = 0;                         // (the waited gaps a stopped queue went on in)
    std::deque<std::pair<int64_t, int64_t>> runs;   // the replay's runs of a queue's work (from, to), the last 4096
    double waited_running_ms = 0;                 // (the waited gaps' time the replay ran in)
    double went_on_before_ms = 0, went_on_after_ms = 0;   // (those gaps' time before the last such go and after it)
} idle;

/// (RX_D3D12_GPU_TIMES) the GPU's timestamps matched to the CPU's counter again (the gaps' report)
void idle_calibrate() {
    UINT64 g = 0, c = 0;
    LARGE_INTEGER hz{};
    if (!ticks_per_s || FAILED(dev.queue->GetClockCalibration(&g, &c)) || !QueryPerformanceFrequency(&hz)) {
        idle.cpu_per_tick = 0;
        return;
    }
    idle.cal_gpu = g, idle.cal_cpu = (int64_t)c;
    idle.cpu_per_tick = (double)hz.QuadPart / (double)ticks_per_s;
}

uint32_t name_id(const std::string& n) {
    if (const auto it = name_ids.find(n); it != name_ids.end()) return it->second;
    const uint32_t id = (uint32_t)names.size();
    names.push_back(n);
    name_ids.emplace(n, id);
    return id;
}

/// A timestamp on the list (its query's number ever; -1: none, the ring is full of unread ones)
int64_t stamp(ID3D12GraphicsCommandList* l) {
    if (!query_heap) return -1;
    if (query_unread >= kQueries - 8) {
        dropped++;
        return -1;
    }
    const uint64_t q = query_next++;
    query_unread++;
    l->EndQuery(query_heap.get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT)(q % kQueries));
    if (!open_list.count) open_list.first = q;
    open_list.count++;
    return (int64_t)q;
}

void event_begin(ID3D12GraphicsCommandList* l, const std::wstring& text) {
    // (PIX's unicode event, metadata 0: PIX, RenderDoc and DRED's breadcrumb contexts read it; no WinPixEventRuntime)
    l->BeginEvent(0, text.c_str(), (UINT)((text.size() + 1) * sizeof(wchar_t)));
}

void now_begin(ID3D12GraphicsCommandList* l) {
    if (markers) event_begin(l, now.label), now.event_open = true;
    if (times_every) now.stamp = stamp(l);
    draw_prev = now.stamp;
}

void now_end(ID3D12GraphicsCommandList* l) {
    draw_prev = -1;
    if (now.event_open) l->EndEvent(), now.event_open = false;
    if (now.stamp >= 0) {
        const int64_t q1 = stamp(l);
        if (q1 >= 0) open_list.spans.push_back({now.name, (uint64_t)now.stamp, (uint64_t)q1});
        now.stamp = -1;
    }
}

const char* format_name(DXGI_FORMAT f, char* b, size_t n) {
    switch (f) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return "RGBA32F";
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return "RGBA16F";
    case DXGI_FORMAT_R16G16B16A16_UNORM: return "RGBA16";
    case DXGI_FORMAT_R32G32_FLOAT: return "RG32F";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2";
    case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10F";
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "RGBA8_SRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM: return "BGRA8";
    case DXGI_FORMAT_R16G16_FLOAT: return "RG16F";
    case DXGI_FORMAT_R16G16_UNORM: return "RG16";
    case DXGI_FORMAT_R16G16_UINT: return "RG16UI";
    case DXGI_FORMAT_R32_FLOAT: return "R32F";
    case DXGI_FORMAT_R32_UINT: return "R32UI";
    case DXGI_FORMAT_R8G8_UNORM: return "RG8";
    case DXGI_FORMAT_R16_FLOAT: return "R16F";
    case DXGI_FORMAT_R16_UNORM: return "R16";
    case DXGI_FORMAT_R16_UINT: return "R16UI";
    case DXGI_FORMAT_R8_UNORM: return "R8";
    case DXGI_FORMAT_R8_UINT: return "R8UI";
    case DXGI_FORMAT_D32_FLOAT: return "D32F";
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return "D32F_S8";
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return "D24_S8";
    case DXGI_FORMAT_D16_UNORM: return "D16";
    default: snprintf(b, n, "DXGI %d", (int)f); return b;
    }
}

std::string draws_name(const Attachment color[8], const Attachment& depth) {
    std::string s = "draws to";
    char b[96], f[24];
    for (int i = 0; i < 8; i++) {
        if (!color[i].t) continue;
        snprintf(b, sizeof b, " c%d %ux%u %s", i, std::max(1u, color[i].t->d.width >> color[i].level),
                 std::max(1u, color[i].t->d.height >> color[i].level), format_name(color[i].format, f, sizeof f));
        s += b;
    }
    if (depth.t) {
        snprintf(b, sizeof b, " ds %ux%u %s", std::max(1u, depth.t->d.width >> depth.level),
                 std::max(1u, depth.t->d.height >> depth.level), format_name(depth.format, f, sizeof f));
        s += b;
    }
    if (s.size() == 8) s += " nothing";
    return s;
}

void pass_begin(Pass kind, uint64_t key, const std::string& name) {
    ID3D12GraphicsCommandList* l = cmd_open();
    if (l && now.kind != Pass::none) now_end(l);
    now.kind = kind, now.key = key, now.text = name;
    now.name = times_every ? name_id(name) : 0;
    now.label = widen(("pass " + std::to_string(++frame_passes) + ": " + name).c_str());
    if (l) now_begin(l);
}

/// (place_times) a list's times by its place in its frame: a, b its first and last timestamps (before idle's prev_end and
/// prev_sent move on to it)
void place_note(const ListTimes& t, uint64_t a, uint64_t b) {
    if (t.frame != place_frame) place_frame = t.frame, place_next = 0;
    Place& p = places[std::min(place_next++, kPlaces - 1)];
    p.lists++;
    if (b >= a) p.busy_ticks += b - a;
    if (idle.prev_end && a >= idle.prev_end) p.gap_ticks += a - idle.prev_end;
    if (idle.cpu_per_tick > 0) {
        const double per_ms = idle.cpu_per_tick * (double)ticks_per_s / 1000.0;
        const double began_ms =
            ((double)idle.cal_cpu + ((double)a - (double)idle.cal_gpu) * idle.cpu_per_tick - (double)t.sent) / per_ms;
        if (began_ms < kWaitedMs) p.waited++;
        else p.behind_ms += began_ms;
        if (idle.prev_sent) p.record_ms += (double)(t.sent - idle.prev_sent) / per_ms;
    }
    p.first[t.spans.size() > 1 ? t.spans[1].name : 0]++;
}

// (RX_D3D12_RECORDER) Each list's ExecuteCommandLists, made on the recorder's thread after the replay closed the list: its
// time there by its fence value (the last 256 lists), the list's submit for the idle report. Written as a sequence: the value
// cleared, the time, the value; read back only when the value is the list's before and after the time.
struct ExecStamp {
    std::atomic<uint64_t> value{0};
    std::atomic<int64_t> qpc{0};
};
constexpr uint64_t kExecStamps = 256;
ExecStamp exec_stamps[kExecStamps];

/// (times_read) list `value`'s submit on the CPU's clock: the recorder's stamp for it, else `closed` (the replay's close, its
/// ExecuteCommandLists made at once)
int64_t list_executed_at(uint64_t value, int64_t closed) {
    const ExecStamp& e = exec_stamps[value % kExecStamps];
    if (e.value.load(std::memory_order_acquire) != value) return closed;
    const int64_t q = e.qpc.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    return e.value.load(std::memory_order_relaxed) == value ? q : closed;
}

/// The lists whose fence value passed: their times summed into the window
void times_read() {
    if (!query_map || waiting.empty()) return;
    const uint64_t done = dev.fence->GetCompletedValue();
    while (!waiting.empty() && waiting.front().value <= done) {
        ListTimes& t = waiting.front();
        t.sent = list_executed_at(t.value, t.sent);   // (RX_D3D12_RECORDER: sent where the recorder made it)
        if (t.frame != last_frame_seen) {
            last_frame_seen = t.frame, window_frames++;
            if (window_first < 0) window_first = t.frame;
            window_last = t.frame;
        }
        if (sums.size() < names.size()) sums.resize(names.size());
        for (const Span& s : t.spans) {
            const uint64_t a = query_map[s.q0 % kQueries], b = query_map[s.q1 % kQueries];
            if (b < a || s.name >= sums.size()) continue;
            sums[s.name].ticks += b - a, sums[s.name].count++;
        }
        // (the gap before it: the list's own span is its first)
        if (!t.spans.empty() && t.spans[0].name == 0) {
            const uint64_t a = query_map[t.spans[0].q0 % kQueries], b = query_map[t.spans[0].q1 % kQueries];
            if (place_times) place_note(t, a, b);
            if (idle.prev_end && a >= idle.prev_end && idle.cpu_per_tick > 0) {
                const uint64_t gap = a - idle.prev_end;
                const double began_ms = ((double)idle.cal_cpu + ((double)a - (double)idle.cal_gpu) * idle.cpu_per_tick -
                                         (double)t.sent) / (idle.cpu_per_tick * (double)ticks_per_s / 1000.0);
                idle.gaps++, idle.ticks += gap;
                if (t.frame != idle.prev_frame) idle.frame_first_ticks += gap;
                if (began_ms < kWaitedMs) {
                    idle.waited++, idle.waited_ticks += gap;
                    // (the part of the gap a queue was stopped at a wait in: the game had not signaled what the work after it
                    // waited for)
                    const double g0 = (double)idle.cal_cpu + ((double)idle.prev_end - (double)idle.cal_gpu) * idle.cpu_per_tick;
                    const double g1 = (double)idle.cal_cpu + ((double)a - (double)idle.cal_gpu) * idle.cpu_per_tick;
                    double in_stop = 0, last_go = 0;
                    for (const auto& [from, to] : idle.stops) {
                        in_stop += std::max(0.0, std::min(g1, (double)to) - std::max(g0, (double)from));
                        if ((double)to > g0 && (double)to <= g1) last_go = std::max(last_go, (double)to);
                    }
                    const double per_ms = idle.cpu_per_tick * (double)ticks_per_s / 1000.0;
                    double running = 0;   // (the replay recording in the gap: the GPU waited for its recording)
                    for (const auto& [from, to] : idle.runs)
                        running += std::max(0.0, std::min(g1, (double)to) - std::max(g0, (double)from));
                    idle.waited_running_ms += std::min(running, g1 - g0) / per_ms;
                    if (in_stop > 0) {
                        idle.waited_stopped++;
                        idle.waited_stopped_ms += std::min(in_stop, g1 - g0) / per_ms;
                    }
                    if (last_go > 0) {   // (a stopped queue went on in the gap: before it, the game had not signaled)
                        idle.went_on++;
                        idle.went_on_before_ms += (last_go - g0) / per_ms;
                        idle.went_on_after_ms += (g1 - last_go) / per_ms;
                    }
                    idle.waited_record_ms += (double)(t.sent - idle.prev_sent) / (idle.cpu_per_tick * (double)ticks_per_s / 1000.0);
                    const uint32_t first = t.spans.size() > 1 ? t.spans[1].name : 0;
                    if (idle.before.size() < names.size()) idle.before.resize(names.size());
                    idle.before[first].ticks += gap, idle.before[first].count++;
                }
            }
            idle.prev_end = b >= a ? b : 0, idle.prev_sent = t.sent, idle.prev_frame = t.frame;
        } else {
            idle.prev_end = 0;
        }
        query_unread -= t.count;
        waiting.pop_front();
    }
}

/// (draw_times) a span of one draw's, not a pass's
bool draw_name(uint32_t i) {
    return names[i].compare(0, 6, "draw: ") == 0;
}

/// (draw_times) a span of one step of a mesh batch's (diag_mesh_step), not a pass's
bool mesh_name(uint32_t i) {
    return names[i].compare(0, 6, "mesh: ") == 0;
}

/// (draw_times) the mesh batches' steps: their time by step and program
void mesh_times_report(std::vector<uint32_t>& steps, double f, double ms) {
    uint64_t all = 0;
    for (const uint32_t i : steps) all += sums[i].ticks;
    if (!all) return;
    std::sort(steps.begin(), steps.end(), [](uint32_t a, uint32_t b) { return sums[a].ticks > sums[b].ticks; });
    logf("d3d12: GPU times of the mesh batches' steps, each timed alone: %.2f ms a frame; the %zu longest of %zu:",
         (double)all * ms / f, std::min<size_t>(steps.size(), 24), steps.size());
    for (size_t k = 0; k < steps.size() && k < 24; k++) {
        const Sum& s = sums[steps[k]];
        logf("d3d12:   %7.3f ms %5.1f%%  x%-7.1f %7.1f us  %s", (double)s.ticks * ms / f, 100.0 * (double)s.ticks / (double)all,
             (double)s.count / f, (double)s.ticks * ms * 1000.0 / (double)s.count, names[steps[k]].c_str() + 6);
    }
}

/// (draw_times) the draws' report: their time by where they read, then by program
void draw_times_report(const std::vector<uint32_t>& drawn, double f, double ms) {
    std::vector<uint32_t> where, programs;
    uint64_t all = 0, count = 0;
    for (const uint32_t i : drawn) {
        if (names[i].compare(0, 14, "draw: program ") == 0) programs.push_back(i), all += sums[i].ticks, count += sums[i].count;
        else where.push_back(i);
    }
    if (!count) return;
    const auto longest = [](uint32_t a, uint32_t b) { return sums[a].ticks > sums[b].ticks; };
    std::sort(where.begin(), where.end(), longest);
    std::sort(programs.begin(), programs.end(), longest);
    logf("d3d12: GPU times of the draws, each timed alone (the pipeline drained before it: more than its share of an untimed "
         "pass): %.2f ms a frame in %.1f draws, %.1f us a draw. By where they read:", (double)all * ms / f, (double)count / f,
         (double)all * ms * 1000.0 / (double)count);
    const auto row = [&](uint32_t i) {
        const Sum& s = sums[i];
        logf("d3d12:   %7.3f ms %5.1f%%  x%-7.1f %7.1f us  %s", (double)s.ticks * ms / f, 100.0 * (double)s.ticks / (double)all,
             (double)s.count / f, (double)s.ticks * ms * 1000.0 / (double)s.count, names[i].c_str() + 6);
    };
    for (const uint32_t i : where) row(i);
    logf("d3d12: GPU times of the draws by program, the %zu longest of %zu:", std::min<size_t>(programs.size(), 24),
         programs.size());
    for (size_t k = 0; k < programs.size() && k < 24; k++) row(programs[k]);
}

void times_report() {
    if (!window_frames || !ticks_per_s) return;
    const double f = (double)window_frames, ms = 1000.0 / (double)ticks_per_s;
    std::vector<uint32_t> order, drawn, meshed;
    uint64_t passes = 0, pass_count = 0;
    for (uint32_t i = 1; i < sums.size(); i++) {
        if (!sums[i].count) continue;
        if (draw_name(i)) drawn.push_back(i);
        else if (mesh_name(i)) meshed.push_back(i);
        else order.push_back(i), passes += sums[i].ticks, pass_count += sums[i].count;
    }
    std::sort(order.begin(), order.end(), [](uint32_t a, uint32_t b) { return sums[a].ticks > sums[b].ticks; });
    const Sum lists = sums.empty() ? Sum{} : sums[0];
    logf("d3d12: GPU times, frames %lld-%lld (%lld): %.2f ms a frame in command lists (%.1f lists), %.2f ms in passes (%.1f "
         "passes)%s", (long long)window_first, (long long)window_last, (long long)window_frames, (double)lists.ticks * ms / f,
         (double)lists.count / f, (double)passes * ms / f, (double)pass_count / f,
         dropped ? ", some passes not timed (the query ring was full)" : "");
    for (size_t i = 0; i < order.size() && i < 14; i++) {
        const Sum& s = sums[order[i]];
        logf("d3d12:   %7.3f ms %5.1f%%  x%-5.1f %s", (double)s.ticks * ms / f, passes ? 100.0 * (double)s.ticks / (double)passes : 0.0,
             (double)s.count / f, names[order[i]].c_str());
    }
    if (draw_times) draw_times_report(drawn, f, ms), mesh_times_report(meshed, f, ms);
    if (idle.gaps) {   // (the GPU's idle between the lists)
        std::vector<uint32_t> by;
        for (uint32_t i = 0; i < idle.before.size(); i++)
            if (idle.before[i].count) by.push_back(i);
        std::sort(by.begin(), by.end(), [](uint32_t a, uint32_t b) { return idle.before[a].ticks > idle.before[b].ticks; });
        std::string top;
        char b[200];
        for (size_t i = 0; i < by.size() && i < 6; i++) {
            snprintf(b, sizeof b, "%s %.2f ms (x%.1f) %s", i ? ";" : "", (double)idle.before[by[i]].ticks * ms / f,
                     (double)idle.before[by[i]].count / f, by[i] ? names[by[i]].c_str() : "(no pass)");
            top += b;
        }
        logf("d3d12: GPU idle between lists: %.2f ms a frame in %.1f gaps, %.2f ms of it before a frame's first list; %.2f ms "
             "(%.1f gaps) before lists the GPU began within %.2f ms of their submit, waiting for the replay (their recording "
             "%.2f ms on average since the list before was sent; %.2f ms of it, in %.1f gaps, while a queue was stopped at a "
             "wait for the game's signal; in %.1f gaps a stopped queue went on: %.2f ms before it went on, %.2f ms after; the "
             "replay ran in %.2f ms of them), %.2f ms before lists sent earlier. Waiting before:%s",
             (double)idle.ticks * ms / f, (double)idle.gaps / f, (double)idle.frame_first_ticks * ms / f,
             (double)idle.waited_ticks * ms / f, (double)idle.waited / f, kWaitedMs,
             idle.waited ? idle.waited_record_ms / (double)idle.waited : 0.0, idle.waited_stopped_ms / f,
             (double)idle.waited_stopped / f, (double)idle.went_on / f, idle.went_on_before_ms / f, idle.went_on_after_ms / f,
             idle.waited_running_ms / f, (double)(idle.ticks - idle.waited_ticks) * ms / f, top.empty() ? " none" : top.c_str());
    }
    idle.gaps = idle.ticks = idle.waited = idle.waited_ticks = idle.frame_first_ticks = idle.waited_stopped = idle.went_on = 0;
    idle.waited_record_ms = idle.waited_stopped_ms = idle.went_on_before_ms = idle.went_on_after_ms = idle.waited_running_ms = 0;
    std::fill(idle.before.begin(), idle.before.end(), Sum{});
    for (int i = 0; i < (int)places.size(); i++) {   // (place_times: each list by its place in its frame)
        Place& p = places[i];
        if (p.lists && p.lists * 2 >= (uint64_t)window_frames) {
            uint32_t top = 0, top_n = 0;
            for (const auto& [name, count] : p.first)
                if (count > top_n) top = name, top_n = count;
            const double n = (double)p.lists, behind = (double)(p.lists - p.waited);
            logf("d3d12: GPU times by place %d%s, in %.0f%% of frames: recorded in %.2f ms since the list before was sent; the "
                 "GPU idle %.2f ms before it; begun as sent in %.0f%%, else %.2f ms after (the GPU behind); %.2f ms on the GPU; "
                 "first %s (%.0f%%)", i, i == kPlaces - 1 ? "+" : "", 100.0 * n / f, p.record_ms / n, (double)p.gap_ticks * ms / n,
                 100.0 * (double)p.waited / n, behind > 0 ? p.behind_ms / behind : 0.0, (double)p.busy_ticks * ms / n,
                 top && top < names.size() ? names[top].c_str() : "(no pass)", 100.0 * (double)top_n / n);
        }
        p = Place{};
    }
    idle_calibrate();
    std::fill(sums.begin(), sums.end(), Sum{});
    window_frames = 0, window_first = window_last = -1, dropped = 0;
}

void timers_make() {
    times_every = std::max(0, env_int("RX_D3D12_GPU_TIMES", 0));
    if (!times_every) return;
    const char* e = getenv("RX_D3D12_GPU_TIMES");
    draw_times = e && strstr(e, ",draws");
    place_times = e && strstr(e, ",places");
    if (place_times) places.resize(kPlaces);
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = kQueries;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = (UINT64)kQueries * 8;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    const D3D12_RANGE all{0, (SIZE_T)rd.Width};
    if (!device_ok(dev.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(query_heap.put())), "CreateQueryHeap") ||
        !device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(query_read.put())),
                   "CreateCommittedResource (the timestamps' readback)") ||
        FAILED(query_read->Map(0, &all, &p)) || FAILED(dev.queue->GetTimestampFrequency(&ticks_per_s))) {
        logf("d3d12: RX_D3D12_GPU_TIMES: the timers could not be made: no GPU times");
        query_heap.reset(), times_every = 0;
        return;
    }
    query_map = static_cast<const uint64_t*>(p);
    name_object(query_heap.get(), "GPU times: timestamps");
    name_object(query_read.get(), "GPU times: their readback");
    logf("d3d12: RX_D3D12_GPU_TIMES: the passes are timed%s, a report every %d presents (timestamps at %llu Hz)",
         draw_times ? ", each draw too" : place_times ? ", each list by its place in its frame" : "", times_every,
         (unsigned long long)ticks_per_s);
    idle_calibrate();
}

}  // namespace

int64_t diag_clock() {
    if (!times_every) return 0;
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return (int64_t)c.QuadPart;
}

void diag_stopped(int64_t from, int64_t to) {
    if (!times_every || !from || to < from) return;
    idle.stops.emplace_back(from, to);
    if (idle.stops.size() > 256) idle.stops.pop_front();
}

void diag_replay_ran(int64_t from, int64_t to) {
    if (!times_every || !from || to < from) return;
    idle.runs.emplace_back(from, to);
    if (idle.runs.size() > 4096) idle.runs.pop_front();
}

void diag_before_device() {
    pix_load();
    rdoc_load();
    debug_layer_on();
    dred_settings();
}

bool diag_maps_pools() {
    static const bool on = rdoc || GetModuleHandleW(L"renderdoc.dll");   // (loaded here, or by RenderDoc's launch)
    return on;
}

void diag_device_made() {
    info_queue_setup();
    gbv_setup();
    name_object(dev.queue.get(), "the replay's queue");
    name_object(dev.fence.get(), "the replay's timeline");
    // (markers: RX_D3D12_MARKERS, else on at 1 when a capture tool is in the process: PIX's capturer, loaded here or by PIX's
    // launch, or RenderDoc)
    const bool tool = pix_dll || rdoc || GetModuleHandleW(L"WinPixGpuCapturer.dll") || GetModuleHandleW(L"renderdoc.dll");
    markers = std::clamp(env_int("RX_D3D12_MARKERS", tool ? 1 : 0), 0, 3);
    // (3:<program key, hex>: what that program's draws bind, theirs alone. Every draw's text slowed the route's replay from ~30
    // to ~15 fps, and the crash it was for did not come)
    const char* key = getenv("RX_D3D12_MARKERS") ? strchr(getenv("RX_D3D12_MARKERS"), ':') : nullptr;
    if (markers >= 3 && key) marks_key = strtoull(key + 1, nullptr, 16);
    crumbs_make(lost_last);
    timers_make();
    pass_tracking = markers > 0 || times_every > 0;
    if (markers)
        logf("d3d12: the passes are marked as PIX events%s%s", markers >= 3   ? ", each draw and dispatch too, and what each draw binds kept "
                                                                                "for a removed device's report"
                                                               : markers >= 2 ? ", each draw and dispatch too"
                                                                              : "",
             marks_key ? " (the draws of one program alone)" : "");
}

void diag_draws(const Attachment color[8], const Attachment& depth) {
    if (!pass_tracking) return;
    uint64_t key = 0xcbf29ce484222325ull;
    for (int i = 0; i < 8; i++) key = (key ^ (uint64_t)color[i].view.ptr) * 0x100000001b3ull;
    key = (key ^ (uint64_t)depth.view.ptr) * 0x100000001b3ull;
    if (now.kind == Pass::draws && now.key == key) return;
    pass_begin(Pass::draws, key, draws_name(color, depth));
}

void diag_pass(Pass kind) {
    if (!pass_tracking || now.kind == kind) return;
    static const char* const text[] = {"", "draws", "dispatches", "copies", "the present's copy"};
    pass_begin(kind, 0, text[(int)kind]);
}

void diag_dispatch(const char* what, uint64_t key) {
    if (!pass_tracking) return;
    const uint64_t k = key ^ 0x9e3779b97f4a7c15ull;   // (not 0: diag_pass's dispatches)
    if (now.kind == Pass::dispatches && now.key == k) return;
    char b[96];
    snprintf(b, sizeof b, "dispatches: %s %016llx", what, (unsigned long long)key);
    pass_begin(Pass::dispatches, k, b);
}

bool diag_aside(const char* what) {
    if (!pass_tracking || aside.on) return false;
    aside.on = true, aside.kind = now.kind, aside.key = now.key, aside.text = now.text;
    uint64_t k = 0x6a09e667f3bcc909ull;   // (a key of its own: no other pass has it)
    for (const char* c = what; *c; c++) k = (k ^ (uint8_t)*c) * 0x100000001b3ull;
    pass_begin(Pass::copies, k, what);
    return true;
}

void diag_draw_done(ID3D12GraphicsCommandList* l, uint64_t key, bool copied, int64_t sysmem) {
    if (!draw_times || now.kind != Pass::draws || draw_prev < 0) return;
    const int64_t q = stamp(l);
    if (q < 0) {
        draw_prev = -1;   // (the ring full: none of this pass's later draws, which would take this one's time too)
        return;
    }
    char b[48];
    snprintf(b, sizeof b, "draw: program %016llx", (unsigned long long)key);
    const Span s{name_id(b), (uint64_t)draw_prev, (uint64_t)q};
    open_list.spans.push_back(s);
    static const uint32_t where[3] = {name_id("draw: geometry copied into the upload ring"),
                                      name_id("draw: geometry in place, each pool read through its VRAM mirror"),
                                      name_id("draw: geometry or a storage buffer read in a pool in system memory")};
    open_list.spans.push_back({where[sysmem > 0 ? 2 : copied ? 0 : 1], s.q0, s.q1});
    draw_prev = q;
}

void diag_mesh_step(ID3D12GraphicsCommandList* l, uint64_t key, const char* step) {
    if (!draw_times || !aside.on || draw_prev < 0) return;
    const int64_t q = stamp(l);
    if (q < 0) {
        draw_prev = -1;   // (the ring full: none of the batch's later steps)
        return;
    }
    char b[96];
    if (key) snprintf(b, sizeof b, "mesh: %s, program %016llx", step, (unsigned long long)key);
    else snprintf(b, sizeof b, "mesh: %s", step);
    open_list.spans.push_back({name_id(b), (uint64_t)draw_prev, (uint64_t)q});
    draw_prev = q;
}

void diag_aside_end() {
    if (!aside.on) return;
    aside.on = false;
    if (aside.kind != Pass::none) {
        pass_begin(aside.kind, aside.key, aside.text);
        return;
    }
    if (ID3D12GraphicsCommandList* l = cmd_open())   // (no pass before it: none after)
        if (now.kind != Pass::none) now_end(l);
    now.kind = Pass::none, now.key = 0;
}

void diag_mark(const char* text, const std::string* detail) {
    if (markers < 2) return;
    if (ID3D12GraphicsCommandList* l = cmd_open()) {
        const std::wstring w = widen(text);
        l->SetMarker(0, w.c_str(), (UINT)((w.size() + 1) * sizeof(wchar_t)));
        // (the report's: the mark, its pass, and the detail)
        std::string kept = text;
        if (!now.text.empty()) kept += " (in pass \"" + now.text + "\")";
        if (detail && !detail->empty()) kept += ";" + *detail;
        ID3D12GraphicsCommandList* real = recorder_real(l);   // (DRED names the real list, not the recorder's proxy)
        std::lock_guard<std::mutex> g(marks_mu);
        auto& recordings = marks_of[real];
        if (recordings.empty()) recordings.emplace_back();
        recordings.back().push_back(std::move(kept));
    }
}

void diag_list_named(ID3D12GraphicsCommandList* l, const char* name) {
    std::lock_guard<std::mutex> g(marks_mu);
    list_names[l] = name;
}

void diag_list_opened(ID3D12GraphicsCommandList* l) {
    gbv_list_opened(l);
    if (markers >= 2) {
        ID3D12GraphicsCommandList* real = recorder_real(l);
        std::lock_guard<std::mutex> g(marks_mu);
        auto& recordings = marks_of[real];
        recordings.emplace_back();
        while (recordings.size() > 16) recordings.pop_front();
    }
    if (!pass_tracking) return;
    open_list = ListTimes{};
    open_list.frame = frame_now;
    list_timed = false;
    if (times_every) {
        const int64_t q = stamp(l);
        if (q >= 0) open_list.spans.push_back({0, (uint64_t)q, (uint64_t)q}), list_timed = true;
    }
    if (now.kind != Pass::none) now_begin(l);
}

void diag_list_closing(ID3D12GraphicsCommandList* l, uint64_t value) {
    if (!pass_tracking) return;
    if (now.kind != Pass::none) now_end(l);
    if (!times_every || !open_list.count) return;
    if (list_timed) {   // (the list's own span: its first timestamp to its last)
        const int64_t q = stamp(l);
        if (q >= 0) open_list.spans[0].q1 = (uint64_t)q;
        else open_list.spans.erase(open_list.spans.begin());
    }
    // (the list's queries resolved where the ring has them: one range, or two when it wraps)
    const uint64_t first = open_list.first % kQueries, count = open_list.count;
    const uint64_t a = std::min<uint64_t>(count, kQueries - first);
    l->ResolveQueryData(query_heap.get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT)first, (UINT)a, query_read.get(), first * 8);
    if (a < count) l->ResolveQueryData(query_heap.get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, (UINT)(count - a), query_read.get(), 0);
    open_list.value = value;
    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    open_list.sent = (int64_t)now_qpc.QuadPart;   // (its ExecuteCommandLists follows at once: cmd_flush; or the recorder's)
    waiting.push_back(std::move(open_list));
    open_list = ListTimes{};
}

void diag_list_executing(uint64_t value) {
    if (!times_every) return;
    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    ExecStamp& e = exec_stamps[value % kExecStamps];
    e.value.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    e.qpc.store((int64_t)now_qpc.QuadPart, std::memory_order_relaxed);
    e.value.store(value, std::memory_order_release);
}

void diag_present(int64_t number, int64_t logged) {
    gbv_presents = number, gbv_logged = logged;
    if (pass_tracking) {
        now = PassNow{};   // (the present's list closed: its pass ended there)
        aside.on = false;
        frame_passes = 0;
        frame_now = number;
        if (times_every) {
            times_read();
            if (++presents_in_window >= times_every) times_report(), presents_in_window = 0;
        }
    }
    pix_present(number, logged);
    rdoc_present(number, logged);
}

}  // namespace d3d
