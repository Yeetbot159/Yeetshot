// (longshot) The Direct3D 12 back end's device: the adapter, the device, one direct queue and its timeline, the command lists.
// docs/d3d12.md, sections 6 and 10. The debug layer, DRED, markers and the capture tools are d3d_diag.cpp's.
#include "d3d_internal.h"
#include "d3d_recorder.h"

#include "../vk/perf_report.h"   // (a lost device's event: the performance summary's last)
#include "../vk/vk_fps.h"   // (the FPS counter's Breakdown: its GPU waits and GPU time)

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// (the DLL's entry, called before its static destructors run at a detach: when the process ends (lpvReserved not null),
// the Refs those destructors would release are left to the process's end, d3d_internal.h process_ending)
extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_DETACH && reserved) d3d::process_ending = true;
    return TRUE;
}

namespace d3d {

const MkwVkHost* host;
Device dev;
ViewHeap rtv_heap, dsv_heap;

void logf(const char* fmt, ...) {
    char b[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    if (host && host->log) host->log(b);
}
void log_long(const std::string& text) {
    // (the host cuts a line at 1 KB: a longer one goes in pieces of at most 960 bytes, cut after a "; ", the later ones marked)
    constexpr size_t kPiece = 960;
    size_t at = 0;
    bool first = true;
    while (at < text.size()) {
        size_t n = std::min(kPiece, text.size() - at);
        if (at + n < text.size()) {
            const size_t cut = text.rfind("; ", at + n - 1);
            if (cut != std::string::npos && cut > at) n = cut + 2 - at;
        }
        logf("%s%.*s", first ? "" : "d3d12:   ... ", (int)n, text.c_str() + at);
        at += n;
        first = false;
    }
}
bool env_on(const char* name) {
    const char* e = getenv(name);
    return e && *e && strcmp(e, "0") != 0;
}
/// (RX_D3D12_LEAN_MEMORY) The budget a memory-lean run gives a switch when the switch itself is not set: for a working set
/// held under HOS_WS_CAP_MB and a committed+VRAM total that a small machine (or a console's shared pool) can take. The
/// desktop defaults sizes are built for a 16 GB card with RAM to spare; on the Xbox package and for the 5 GB working-set
/// target they are too much. A switch set by hand still wins over these, and the mode is off unless asked for:
/// `RX_D3D12_LEAN_MEMORY=1` changes no other build's behaviour.
namespace {
struct LeanBudget {
    const char* name;
    int mb;
};
constexpr LeanBudget kLeanBudgets[] = {
    {"RX_D3D12_TEXTURE_BUDGET_MB", 3072},   // (the sampled textures held: 11000-ish by the card, measured 5.4 GB at Market)
    {"RX_D3D12_MIRROR_MB", 128},            // (GPU-visible copies of guest pools: 1,536 by default, ~600 MB at Market)
    {"RX_D3D12_TARGET_POOL_MB", 64},        // (render targets kept: 256 by default)
    {"RX_D3D12_PIPELINE_STORE_MB", 512},    // (the pipeline store: 4,096 by default)
    {"RX_D3D12_WS_TRIM_MB", 4000},          // (the working set kept under a ceiling: off by default; d3d_texture.cpp ws_trim_present)
    {"RX_D3D12_BOUNCE_HOMES", 64},          // (the bounce's homes: 256 by default; shadow buffer doubles it on discrete GPUs)
};
/// Whether RX_D3D12_LEAN_MEMORY is on.
bool lean_flag() {
    static const bool on = [] {
        const char* e = getenv("RX_D3D12_LEAN_MEMORY");
        const bool v = e && *e && strcmp(e, "0") != 0;
        if (v)
            logf("d3d12: lean memory (RX_D3D12_LEAN_MEMORY): the texture, mirror, target-pool, pipeline-store and "
                 "bounce-home budgets at the small-machine values, and the working set kept under 4,000 MB, unless a "
                 "switch of its own is set");
        return v;
    }();
    return on;
}
/// The lean or UMA mode's value for `name`, or -1 when neither applies or the name has no budget.
int lean_int(const char* name) {
    const bool lean = lean_flag();
    const bool uma = dev.caps.uma;
    if (!lean && !uma) return -1;
    // Never force RX_D3D12_TEXTURE_BUDGET_MB=3072 on UMA: let texture_rule::dedicated_bytes size from the real adapter budget.
    if (uma && !strcmp(name, "RX_D3D12_TEXTURE_BUDGET_MB")) return -1;
    // Never auto-enable working-set trimming on desktop UMA APUs unless RX_D3D12_LEAN_MEMORY=1 was requested.
    if (!lean && !strcmp(name, "RX_D3D12_WS_TRIM_MB")) return -1;
    if (uma && !strcmp(name, "RX_D3D12_TARGET_POOL_MB")) return 16;
    if (uma && !strcmp(name, "RX_D3D12_BOUNCE_HOMES")) return 16;
    for (const LeanBudget& b : kLeanBudgets) {
        if (!strcmp(b.name, name)) {
            if (!lean && uma) {
                static bool logged_uma = false;
                if (!logged_uma) {
                    logged_uma = true;
                    logf("d3d12: UMA adapter: using tight VRAM budgets (mirror 128 MB, target pool 16 MB, "
                         "pipeline store 512 MB, bounce homes 16 MB) unless a switch of its own is set");
                }
            }
            return b.mb;
        }
    }
    return -1;
}
}  // namespace
bool lean_memory_on() { return lean_flag(); }
int env_int(const char* name, int otherwise) {
    const char* e = getenv(name);
    if (e && *e) return atoi(e);
    const int lean = lean_int(name);
    return lean >= 0 ? lean : otherwise;
}
/// (d3d_texture.cpp textures_frame, whose texture budget read getenv itself) The lean mode's texture budget, or `otherwise`
int env_int_lean(const char* name, int otherwise) { return env_int(name, otherwise); }
void thread_named(const wchar_t* what) {
    SetThreadDescription(GetCurrentThread(), (std::wstring(L"mkw_vk d3d12 ") + what).c_str());
}
std::string narrow(const wchar_t* text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring widen(const char* text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring s((size_t)n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, s.data(), n);
    return s;
}

template <class T>
static void move_ref(Ref<T>& to, Ref<T>& from) {
    to.reset();
    to.p = from.p;
    from.p = nullptr;
}

bool device_ok(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) return true;
    const HRESULT why = dev.dev ? dev.dev->GetDeviceRemovedReason() : S_OK;
    if (FAILED(why)) {
        if (!dev.lost.exchange(true)) {
            logf("d3d12: device lost: %s failed (%#lx): the device was removed (%#lx). Nothing more is drawn", what,
                 (unsigned long)hr, (unsigned long)why);
            dred_report();
            if (host && host->log_flush) host->log_flush();
            // (the performance summary's last, with the lost device, once: nothing more is drawn, so nothing more is measured)
            mkwvk::perf_report_final(mkwvk::perf_report::kDeviceLost);
            mkwvk::perf_measure.store(false, std::memory_order_relaxed);
        }
        return false;
    }
    static std::atomic<int> logged{0};
    if (logged++ < 64) logf("d3d12: %s failed (%#lx)", what, (unsigned long)hr);
    return false;
}

bool ViewHeap::create(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT n) {
    D3D12_DESCRIPTOR_HEAP_DESC d{};
    d.Type = type;
    d.NumDescriptors = n;
    if (!device_ok(dev.dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(heap.put())), "CreateDescriptorHeap")) return false;
    step = dev.dev->GetDescriptorHandleIncrementSize(type);
    count = n;
    return true;
}
bool ViewHeap::alloc(D3D12_CPU_DESCRIPTOR_HANDLE* out) {
    UINT i;
    if (!free_slots.empty()) {
        i = free_slots.back();
        free_slots.pop_back();
    } else if (heap && next < count) {
        i = next++;
    } else {
        return false;
    }
    *out = cpu_start(heap.get());
    out->ptr += (SIZE_T)i * step;
    changes++;
    return true;
}
void ViewHeap::release(D3D12_CPU_DESCRIPTOR_HANDLE h) {
    if (!heap || !h.ptr) return;
    free_slots.push_back((UINT)((h.ptr - cpu_start(heap.get()).ptr) / step));
}

// ---- command lists: a pool, each with its own allocator, taken again once the GPU is past it ----
namespace {
struct Slot {
    Ref<ID3D12CommandAllocator> alloc;
    Ref<ID3D12GraphicsCommandList> list;
    ID3D12GraphicsCommandList* proxy = nullptr;   // (RX_D3D12_RECORDER: what packs its calls, made the first time it takes it)
    ID3D12GraphicsCommandList* now = nullptr;     // (open: what its calls go through, the proxy or the list)
    uint64_t done_at = 0;
    UINT index = 0;        // (its place in slots: its two timestamps', the GPU time's)
    bool timed = false;    // (a timestamp at its start and end: the Breakdown showed when it opened)
    bool unread = false;   // (they are resolved, not read yet)
    std::atomic<bool> reset_failed{false};   // (the recorder's Reset failed: skip Close/Execute for this list)
};
constexpr size_t kSlots = 64;   // (the most: all in flight, the oldest is waited for)

std::vector<std::unique_ptr<Slot>> slots;
Slot* open_slot;
std::atomic<int64_t> submitted_ns{0};   // (ExecuteCommandLists' time)
std::atomic<bool> reset_recover{false}; // (a recorder Reset failed: reset synchronously until one succeeds)
std::atomic<bool> signal_failed{false}; // (Queue::Signal failed while !dev.lost: cap gpu_wait at last_signal_ok)
std::atomic<uint64_t> last_signal_ok{0};

// The FPS counter's GPU time (vk_fps.cpp gpu_time_ns): a timestamp at each list's start and end while the Breakdown shows,
// resolved into a readback buffer as the list closes, two a slot, and read once the GPU is past the list (cmd, as it looks for
// a slot). The GPU runs the lists of its one queue in turn: their sum is its time, the gaps between them left out
Ref<ID3D12QueryHeap> gt_heap;
Ref<ID3D12Resource> gt_read;
const uint64_t* gt_map;
uint64_t gt_hz;
bool gt_tried;
std::atomic<int64_t> gt_ns{0};

bool gpu_time_ready() {
    if (gt_tried) return gt_map != nullptr;
    gt_tried = true;
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = 2 * (UINT)kSlots;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = 16ull * kSlots;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    const D3D12_RANGE all{0, (SIZE_T)rd.Width};
    if (!device_ok(dev.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(gt_heap.put())), "CreateQueryHeap (the FPS counter's GPU time)") ||
        !device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(gt_read.put())),
                   "CreateCommittedResource (the FPS counter's GPU time)") ||
        FAILED(gt_read->Map(0, &all, &p)) || FAILED(dev.queue->GetTimestampFrequency(&gt_hz)) || !gt_hz) {
        logf("d3d12: the FPS counter's GPU time: no timestamps on this queue, none shown");
        gt_heap.reset(), gt_read.reset();
        return false;
    }
    gt_map = static_cast<const uint64_t*>(p);
    name_object(gt_heap.get(), "the FPS counter's GPU time: timestamps");
    name_object(gt_read.get(), "the FPS counter's GPU time: their readback");
    return true;
}

/// (cmd) A slot's GPU time, the GPU past it
void gpu_time_read(Slot& s) {
    if (!s.unread) return;
    s.unread = false;
    const uint64_t a = gt_map[2 * s.index], b = gt_map[2 * s.index + 1];
    if (b > a) gt_ns.fetch_add((int64_t)((double)(b - a) * 1e9 / (double)gt_hz), std::memory_order_relaxed);
}
}  // namespace

int64_t gpu_time_total() { return gt_ns.load(std::memory_order_relaxed); }
int64_t submit_ns() { return submitted_ns.load(std::memory_order_relaxed); }

ID3D12GraphicsCommandList* cmd() {
    if (mesh_batch_pending) mesh_batch_emit();   // (first: what comes after its draws in the stream comes after them here)
    if (open_slot) return open_slot->now;
    if (dev.lost) return nullptr;
    const uint64_t done = dev.fence->GetCompletedValue();
    Slot* s = nullptr;
    for (auto& x : slots)
        if (x->done_at <= done) {
            gpu_time_read(*x);   // (the GPU past it: its time, if it was timed)
            if (!s) s = x.get();
        }
    if (!s && slots.size() >= kSlots) {   // (all in flight: the oldest, once the GPU is past it)
        s = slots[0].get();
        for (auto& x : slots)
            if (x->done_at < s->done_at) s = x.get();
        // (the frame trace's slot_wait_ms; the FPS counter's GPU wait, as the rings' waits: slot_wait_ns)
        const int64_t t0 = work_clock();
        gpu_wait(s->done_at, true);
        work_add(kWorkSlotWait, work_clock() - t0);
        gpu_time_read(*s);
    }
    if (!s) {
        auto n = std::make_unique<Slot>();
        n->index = (UINT)slots.size();
        if (!device_ok(dev.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(n->alloc.put())),
                       "CreateCommandAllocator") ||
            !device_ok(dev.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, n->alloc.get(), nullptr,
                                                  IID_PPV_ARGS(n->list.put())),
                       "CreateCommandList"))
            return nullptr;
        n->list->Close();
        name_object(n->alloc.get(), "replay list %zu's allocator", slots.size());
        name_object(n->list.get(), "replay list %zu", slots.size());
        diag_list_named(n->list.get(), ("replay list " + std::to_string(slots.size())).c_str());
        s = n.get();
        slots.push_back(std::move(n));
    }
    // (RX_D3D12_RECORDER: the recorder takes the list, its proxy packing the calls, the resets first; else they are made here)
    // After a recorder Reset() failure (e.g. transient E_OUTOFMEMORY), reset synchronously so we never record onto a closed list.
    bool rec = recorder_list_opens() && !reset_recover.load(std::memory_order_acquire);
    if (rec && !s->proxy && !(s->proxy = recorder_proxy(s->list.get()))) rec = recorder_list_opens();   // (it cannot: off)
    if (rec) {
        ID3D12CommandAllocator* a = s->alloc.get();
        ID3D12GraphicsCommandList* l = s->list.get();
        Slot* slot = s;
        slot->reset_failed.store(false, std::memory_order_release);
        rec::Pack(0).call([a, l, slot] {
            if (!device_ok(a->Reset(), "ID3D12CommandAllocator::Reset") ||
                !device_ok(l->Reset(a, nullptr), "ID3D12GraphicsCommandList::Reset")) {
                slot->reset_failed.store(true, std::memory_order_release);
                reset_recover.store(true, std::memory_order_release);
            }
        });
        recorder_memo_forget(s->proxy);   // (the list reset past the proxy: it holds nothing of what its memo knew)
        s->now = s->proxy;
    } else {
        if (reset_recover.load(std::memory_order_acquire)) rec::settle();
        if (!device_ok(s->alloc->Reset(), "ID3D12CommandAllocator::Reset") ||
            !device_ok(s->list->Reset(s->alloc.get(), nullptr), "ID3D12GraphicsCommandList::Reset")) {
            reset_recover.store(true, std::memory_order_release);
            return nullptr;
        }
        reset_recover.store(false, std::memory_order_release);
        s->now = s->list.get();
    }
    s->timed = mkwvk::fps_breakdown_on() && gpu_time_ready();   // (the FPS counter's GPU time: the list's start)
    if (s->timed) s->now->EndQuery(gt_heap.get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * s->index);
    open_slot = s;
    diag_list_opened(s->now);   // (the open pass's event and timer go on in it)
    return s->now;
}

ID3D12GraphicsCommandList* cmd_direct() {
    ID3D12GraphicsCommandList* l = cmd();
    if (!l || l == open_slot->list.get()) return l;
    rec::settle();   // (all the proxy packed made on it first)
    recorder_memo_forget(l);   // (what is recorded on the list itself, the proxy does not see)
    return open_slot->list.get();
}

ID3D12GraphicsCommandList* cmd_open() {
    if (mesh_batch_pending) mesh_batch_emit();   // (a batch waiting opens the list it is recorded on)
    return open_slot ? open_slot->now : nullptr;
}

uint64_t cmd_flush() {
    if (mesh_batch_pending) mesh_batch_emit();   // (on the list sent: its views and copies are that list's)
    if (Slot* s = open_slot) {
        const int64_t sent_at = work_clock();   // (the frame trace's lists and send_ms: the list closed, its copies back, sent)
        draws_list_closing(s->now);                    // (the bounce's live copies back to their pools)
        diag_list_closing(s->now, dev.signaled + 1);   // (its events end, its timestamps resolve)
        if (s->timed) {   // (the FPS counter's GPU time: the list's end, both resolved for cmd to read)
            s->now->EndQuery(gt_heap.get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * s->index + 1);
            s->now->ResolveQueryData(gt_heap.get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * s->index, 2, gt_read.get(), 16ull * s->index);
            s->unread = true;
        }
        open_slot = nullptr;
        if (s->now != s->list.get()) {
            // (the recorder's: closed, executed and signaled there, in turn, its value taken here; signaled whatever came of the
            // rest, so that no wait on the value is left forever)
            if (!dev.lost) {
                ID3D12GraphicsCommandList* l = s->list.get();
                Slot* slot = s;
                const uint64_t v = ++dev.signaled;
                rec::Pack(0).call([l, slot, v] {
                    if (!slot->reset_failed.exchange(false, std::memory_order_acq_rel) &&
                        device_ok(l->Close(), "ID3D12GraphicsCommandList::Close") && !dev.lost) {
                        ID3D12CommandList* lists[] = {l};
                        diag_list_executing(v);   // (RX_D3D12_GPU_TIMES: its submit, here)
                        const int64_t t0 = mkwvk::fps_clock();   // (the FPS counter's Dev line Submits)
                        dev.queue->ExecuteCommandLists(1, lists);
                        submitted_ns.fetch_add(mkwvk::fps_clock() - t0, std::memory_order_relaxed);
                    }
                    if (device_ok(dev.queue->Signal(dev.fence.get(), v), "ID3D12CommandQueue::Signal"))
                        last_signal_ok.store(v, std::memory_order_release);
                    else
                        signal_failed.store(true, std::memory_order_release);
                });
                rec::publish();
            }
        } else if (device_ok(s->list->Close(), "ID3D12GraphicsCommandList::Close") && !dev.lost) {
            ID3D12CommandList* lists[] = {s->list.get()};
            const int64_t t0 = mkwvk::fps_clock();   // (the FPS counter's Dev line Submits)
            dev.queue->ExecuteCommandLists(1, lists);
            submitted_ns.fetch_add(mkwvk::fps_clock() - t0, std::memory_order_relaxed);
            if (device_ok(dev.queue->Signal(dev.fence.get(), dev.signaled + 1), "ID3D12CommandQueue::Signal")) {
                dev.signaled++;
                last_signal_ok.store(dev.signaled, std::memory_order_release);
            } else {
                signal_failed.store(true, std::memory_order_release);
            }
        }
        s->done_at = dev.signaled;
        rings_flushed(dev.signaled);
        debug_messages();
        work_add(kWorkSend, work_clock() - sent_at);
    }
    return dev.signaled;
}

void gpu_wait(uint64_t value, bool slot) {
    if (!dev.fence || dev.fence->GetCompletedValue() >= value) return;
    if (signal_failed.load(std::memory_order_acquire)) {
        const uint64_t safe = last_signal_ok.load(std::memory_order_acquire);
        if (value > safe) {
            if (dev.fence->GetCompletedValue() >= safe) return;
            value = safe;
        }
    }
    const int64_t t0 = !slot && mkwvk::fps_breakdown_on() ? mkwvk::fps_clock() : 0;
    dev.fence->SetEventOnCompletion(value, nullptr);   // (no event: blocks until then; a removed device ends it)
    if (t0) mkwvk::fps_wait(mkwvk::fps_gpu_wait_kind(), mkwvk::fps_clock() - t0);   // (the FPS counter's Breakdown)
}

bool device_create() {
    diag_before_device();
    if (FAILED(CreateDXGIFactory2(debug_level() > 0 ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(dev.factory.put()))) &&
        FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(dev.factory.put())))) {
        logf("d3d12: no DXGI factory: this back end draws nothing");
        return false;
    }
    // (the adapter: the high-performance one first, the discrete card; RX_D3D12_ADAPTER=<text>: the first whose name has it)
    const char* want = getenv("RX_D3D12_ADAPTER");
    for (UINT i = 0;; i++) {
        Ref<IDXGIAdapter1> a;
        if (dev.factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(a.put())) ==
            DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 desc{};
        if (!a || FAILED(a->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        const std::string name = narrow(desc.Description);
        if (want && *want && name.find(want) == std::string::npos) continue;
        Ref<ID3D12Device> d;
        if (FAILED(D3D12CreateDevice(a.get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(d.put())))) {
            logf("d3d12: %s makes no Direct3D 12 device of feature level 12_0", name.c_str());
            continue;
        }
        move_ref(dev.adapter, a);
        move_ref(dev.dev, d);
        dev.name = name;
        dev.vendor = desc.VendorId;
        dev.device_id = desc.DeviceId;
        dev.caps.dedicated_vram_bytes = desc.DedicatedVideoMemory;
        LARGE_INTEGER umd{};
        if (SUCCEEDED(dev.adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
            char v[64];
            snprintf(v, sizeof v, "%u.%u.%u.%u", (unsigned)HIWORD(umd.HighPart), (unsigned)LOWORD(umd.HighPart),
                     (unsigned)HIWORD(umd.LowPart), (unsigned)LOWORD(umd.LowPart));
            dev.driver = v;
        }
        break;
    }
    if (!dev.dev) {
        logf("d3d12: no adapter%s%s makes a Direct3D 12 device: this back end draws nothing", want && *want ? " named " : "",
             want && *want ? want : "");
        return false;
    }
    D3D12_COMMAND_QUEUE_DESC q{};
    q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!device_ok(dev.dev->CreateCommandQueue(&q, IID_PPV_ARGS(dev.queue.put())), "CreateCommandQueue") ||
        !device_ok(dev.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(dev.fence.put())), "CreateFence") ||
        !rtv_heap.create(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4096) || !dsv_heap.create(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1024))
        return false;
    {
        Ref<IDXGIFactory5> f5;
        BOOL allow = FALSE;
        if (SUCCEEDED(dev.factory->QueryInterface(IID_PPV_ARGS(f5.put()))) &&
            SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof allow)))
            dev.tearing = allow != FALSE;
    }
    diag_device_made();
    // (what the later milestones need: the shader model, binding tier, wave sizes, mesh shaders, enhanced barriers)
    D3D12_FEATURE_DATA_SHADER_MODEL sm{(D3D_SHADER_MODEL)0x69};
    while (FAILED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm)) && sm.HighestShaderModel > 0x60)
        sm.HighestShaderModel = (D3D_SHADER_MODEL)(sm.HighestShaderModel - 1);
    D3D12_FEATURE_DATA_D3D12_OPTIONS o0{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 o7{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 o12{};
    dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o0, sizeof o0);
    dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof o1);
    dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &o7, sizeof o7);
    dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &o12, sizeof o12);
    D3D12_FEATURE_DATA_D3D12_OPTIONS4 o4{};
    dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &o4, sizeof o4);
    dev.caps.shader_model_minor = (uint32_t)sm.HighestShaderModel & 15;
    dev.caps.binding_tier = (int)o0.ResourceBindingTier;
    dev.caps.fp64 = o0.DoublePrecisionFloatShaderOps != FALSE;
    dev.caps.fp16 = o4.Native16BitShaderOpsSupported != FALSE;
    dev.caps.int64 = o1.Int64ShaderOps != FALSE;
    // (64-bit atomics on raw buffers, the storage buffers': shader model 6.6 has them wherever it has 64-bit integers)
    dev.caps.int64_atomics = dev.caps.int64 && dev.caps.shader_model_minor >= 6;
    dev.caps.vp_rt_index_any = o0.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation != FALSE;
    dev.caps.wave_min = o1.WaveLaneCountMin;
    dev.caps.wave_max = o1.WaveLaneCountMax;
    // (test: RX_D3D12_FAKE_WAVES=16 makes this GPU report 16-lane waves, so the wave-16 path can be exercised on a
    // 32-lane PC. Stages that use guest 32-lane warp operations are left out until the compute rasteriser covers them.)
    if (const char* fake_waves = getenv("RX_D3D12_FAKE_WAVES")) {
        const int lanes = atoi(fake_waves);
        if (lanes > 0) dev.caps.wave_min = dev.caps.wave_max = (uint32_t)lanes;
    }
    // (relaxed format casting: a texture also viewed in other formats of its bits per texel, listed when it is made. target_for's
    // R11G11B10F and RGBA8 render targets that take storage: a shader stores 32-bit integers over them. RX_D3D12_NO_CASTING=1: none)
    dev.caps.relaxed_casting = o12.RelaxedFormatCastingSupported != FALSE && !env_on("RX_D3D12_NO_CASTING") &&
                               SUCCEEDED(dev.dev->QueryInterface(IID_PPV_ARGS(dev.dev10.put())));
    // (variable rate shading: the start-up log's tier)
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 o6{};
    if (SUCCEEDED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &o6, sizeof o6))) {
        dev.caps.vrs_tier = (int)o6.VariableShadingRateTier;
        dev.caps.vrs_4x = o6.AdditionalShadingRatesSupported != FALSE;
    }
    // (mesh shaders, whose shader model is 6.5: told to Auto (this PC), d3d_menu.cpp; mesh programs are drawn by the
    // fallback either way, docs/d3d12.md section 7)
    dev.caps.mesh_shaders = o7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1 && dev.caps.shader_model_minor >= 5;
    D3D12_FEATURE_DATA_ARCHITECTURE arch{};
    if (SUCCEEDED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &arch, sizeof arch)))
        dev.caps.uma = arch.UMA != FALSE;
    logf("d3d12: shaders: fp64 %d, fp16 %d, int64 %d, int64 atomics %d, viewport and layer index from any stage %d, mesh shaders %d, uma %d (%llu MB dedicated)",
         dev.caps.fp64, dev.caps.fp16, dev.caps.int64, dev.caps.int64_atomics, dev.caps.vp_rt_index_any, dev.caps.mesh_shaders,
         dev.caps.uma ? 1 : 0, (unsigned long long)(dev.caps.dedicated_vram_bytes >> 20));
    logf("d3d12: %s (vendor %#x, device %#x), driver %s: shader model %d.%d, binding tier %d, waves of %u to %u lanes, mesh "
         "shader tier %d, variable shading rate tier %d%s, enhanced barriers %s, relaxed format casting %s, tearing %s",
         dev.name.c_str(), dev.vendor, dev.device_id, dev.driver.empty() ? "?" : dev.driver.c_str(), sm.HighestShaderModel >> 4,
         sm.HighestShaderModel & 15, (int)o0.ResourceBindingTier, dev.caps.wave_min, dev.caps.wave_max,
         (int)o7.MeshShaderTier, dev.caps.vrs_tier, dev.caps.vrs_4x ? " (4x4 too)" : "", o12.EnhancedBarriersSupported ? "yes" : "no",
         dev.caps.relaxed_casting ? "yes" : (o12.RelaxedFormatCastingSupported ? "off" : "no"), dev.tearing ? "yes" : "no");
    logf("report: gpu %s, Direct3D 12 driver %s", dev.name.c_str(), dev.driver.empty() ? "?" : dev.driver.c_str());
    return true;
}

}  // namespace d3d
