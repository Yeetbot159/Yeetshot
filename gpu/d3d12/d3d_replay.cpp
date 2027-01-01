// (longshot) The Direct3D 12 back end's replay of the op stream (gpu/render/rx_nvn.h). M1 (docs/d3d12.md, section 10): what the
// CPU can see of it, as the Vulkan back end does it when it replays on the submitting thread (gpu/vk/vk_replay.cpp,
// RX_VK_ASYNC=0), and the clears.
//
//  - A submit is replayed on the thread that submits, under one lock with presents and the CPU's event signals.
//  - A NOP_WAIT_EVENT that does not hold stops its queue there (parked); the queue's later submits wait behind it. It goes on
//    when a submit or a CPU signal makes the wait hold, at a present (held for that first, RX_D3D12_HOLD_MS at most:
//    present_hold), after 3 ms of a fence wait that needs its work (wait_for), or after 50 ms stopped (held on while a thread
//    of the game's waits for the GPU: overdue).
//  - What the GPU's timeline writes to memory (event signals, buffer updates, copies and fills) is written once the GPU passed
//    the work before it, by the retire thread, in fence order; then the fence value counts as replayed. Counter reports and
//    render conditions are read and written in stream order, as the Vulkan back end does (the game gates clears with them).
#include "d3d_draw.h"
#include "d3d_occlusion.h"
#include "d3d_clear_rect.h"
#include "d3d_stall.h"

#include "../vk/hold_gpu.h"   // (the Vulkan back end's rule for queues stopped past hold_ms: overdue)
#include "../vk/vk_fps.h"     // (the FPS counter's Breakdown: the game's fence waits, a held present)

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <intrin.h>   // (__rdtsc: RunDetail)
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace d3d {

std::mutex replay_mu;

// doc: docs/d3d12.md#6-sync
// RX_D3D12_REPLAY_PIN=1: the replay on the core the host keeps from the game's threads (MkwVkHost.reserved_cpus,
// host/hos_thread.c: the last core of the fastest kind; none with HOS_RESERVE_CORE=0 or under 8 logical processors), whichever
// thread replays (a submitting thread of the game's, the watcher, the presenting thread, a fence wait's drain), and back to
// that thread's own processors after: the Vulkan back end's ReplayPin (vk_replay.cpp). Off unless set: a thread that moves
// itself to that core waits until it is free, and it often was not. At the save spot (2026-11-22, HOS_SAMPLE_ALL) the watcher
// or the presenting thread waited there 17 to 31 ms about 12 times a minute, replay_mu held, the present waiting as long; and
// the replay gained nothing pinned. (HOS_AB at each outermost pin)
namespace {
thread_local int pin_depth = 0;
thread_local DWORD_PTR pin_prev = 0;   // (the thread's processors before the pin: 0 when it was not pinned)
uint64_t pin_mask() {
    static const uint64_t m = [] {
        const uint64_t r = host->reserved_cpus ? host->reserved_cpus() : 0;
        if (r) logf("d3d12: the replay runs on logical processors %#llx while it replays (RX_D3D12_REPLAY_PIN)", (unsigned long long)r);
        return r;
    }();
    return m;
}
bool pin_on() {
    static const bool on = env_int("RX_D3D12_REPLAY_PIN", 0) != 0;
    const bool ab = host && host->ab_value;
    return ab ? host->ab_value("RX_D3D12_REPLAY_PIN", on) != 0 : on;
}
}  // namespace
ReplayPin::ReplayPin() {
    if (pin_depth++) return;   // (the outermost one: a present's drain of a stopped queue inside its own)
    if (!pin_on()) return;
    if (const uint64_t m = pin_mask()) pin_prev = SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)m);
}
ReplayPin::~ReplayPin() {
    if (--pin_depth) return;
    if (pin_prev) SetThreadAffinityMask(GetCurrentThread(), pin_prev), pin_prev = 0;
}

namespace {

// A memory operation of the GPU's timeline, done on the CPU once the GPU passed the work before it
struct Deferred {
    enum Kind : uint8_t { write32, add32, write, copy, fill, count, touch, texels } kind;   // (touch: the GPU wrote it)
    uint32_t value;        // (count) the run's queries: how many, from src on; size is its report's time
    uint64_t dst, size;
    const uint8_t* data;   // (write) the record's bytes: alive until the value they belong to counts as replayed
    uint64_t src;          // (copy) the source's GPU address
};

struct Retire {
    uint64_t value = 0;   // the fence value it completes
    uint64_t gpu = 0;     // the GPU timeline value that ends its work and all work before it
    bool ready = false;   // (retire_mu) replayed to its end: one stopped at a wait is not
    std::vector<Deferred> ops;
    std::vector<std::shared_ptr<TexelsBack>> texels;   // (Deferred::texels' src: which of these)
    std::vector<std::function<void()>> after;   // (once the GPU got there and ops are done: shots)
};

struct Pending {   // a submit of one queue, replayed up to at / off
    uint64_t value = 0;
    std::vector<uint64_t> handles;
    size_t at = 0, off = 0;   // the recording, and the byte offset of its next record in it (0: its NOP_BEGIN)
    Retire* retire = nullptr;
};

struct Queue {
    std::deque<Pending> pending;
    bool parked = false;          // stopped at a NOP_WAIT_EVENT that does not hold
    int64_t parked_ns = 0;        // (the host's clock) since when
    int64_t held_at = 0;          // (overdue) the parked_ns of the stop it was last held on past 50 ms in
    int64_t stopped_at = 0;       // (diag_clock: RX_D3D12_GPU_TIMES' idle line) its stop's start
    bool render_enabled = true;   // NOP_RENDER_ENABLE, NOP_RENDER_COND: clears and draws are left out while false
    Attachment color[8] = {};     // NOP_SET_RT's, through the game's views of them
    Attachment depth;
    State s;                      // what its draws read: the bindings and the fixed-function state
    OccRun occ;                   // the draws the game counts now (RX_D3D12_OCC_QUERIES)
};

std::unordered_map<uint64_t, Queue> queues;      // (replay_mu) by the host's queue (its nvn_queue's address; 0: nvn_submit)
// (last_mu) each queue's last submit's fence value, set by submit: fence_of answers from here, not under replay_mu, so a game's
// thread asking it (the game's FenceSync) does not wait while the watcher replays what a CPU signal left it
std::mutex last_mu;
std::unordered_map<uint64_t, uint64_t> last_values;
std::unordered_map<uint64_t, uint32_t> events;   // (replay_mu) the replay's view of the events' values
std::atomic<uint64_t> pushed{0};                 // fence values handed out: one a submit, one a present
std::atomic<uint64_t> completed{0};              // the last value whose GPU work and memory writes are done
std::atomic<int> parked_count{0};
std::atomic<int64_t> draws{0};                   // draws recorded (the control bridge guesses the game's state from them)
std::atomic<int64_t> skipped{0};                 // draws and dispatches left out (M1 draws none)
std::atomic<int64_t> dispatched{0};              // dispatches recorded (the FPS counter's Dev line)
std::atomic<int64_t> forced_waits{0};
// (replay_mu) what makes a queue go past a wait that does not hold now (forced_by's index): a present, a fence wait that needs
// the stopped work, the time it stopped for (settle)
enum ForceWhy { why_present, why_wait, why_time, why_count };
int force_why = why_time;
std::atomic<int64_t> forced_by[why_count];
std::atomic<uint64_t> stopped_min{UINT64_MAX};   // (replay_mu writes) the oldest submit a queue is stopped in: its fence value
std::atomic<int> gpu_waiters{0};                 // the game's threads in a fence wait that needs none of the stopped work
std::atomic<int64_t> gpu_wait_seen{0};           // (host->now_ns) when such a wait last ended
std::atomic<int64_t> held_for_gpu{0}, held_for_gpu_forced{0};
std::condition_variable unparked_cv;   // (replay_mu) a parked queue went on
std::atomic<int64_t> held_presents{0}, held_forced{0}, held_ns{0};
uint64_t ts_anchor_ns;                           // (replay_mu) the last present's time: counter reports scale from it

std::mutex retire_mu;
std::condition_variable retire_cv;
std::deque<std::unique_ptr<Retire>> retire_q;    // (retire_mu) in fence order
std::mutex done_mu;
std::condition_variable done_cv;                 // (done_mu) completed moved
std::condition_variable_any watch_cv;            // (replay_mu) a queue parked: the watcher looks every millisecond
int64_t stop_sends, stop_drawn;                  // (replay_mu) open lists sent as a queue stopped at a wait, and their draws
bool signal_left;   // (replay_mu) a CPU signal left the replay it lets go on to the watcher (RX_D3D12_SIGNAL_THREAD): not done yet
int64_t signals_left, signals_caught;   // (replay_mu) such signals, and those whose replay a game's thread did first (catch_up)
// A texture or sampler registration made while a CPU signal's replay is left to the watcher: made once that replay is done
struct Held {
    int id;
    bool sampler, has_view;
    nvn_tex t;
    nvn_view v;
    nvn_samp_par p;
};
std::mutex held_mu;
bool holding;              // (held_mu) the registrations made now wait in held
std::vector<Held> held;    // (held_mu) in the order they came

template <class T>
const T* payload(const nvn_op_hdr* h) {
    return h->size >= sizeof(nvn_op_hdr) + sizeof(T) ? reinterpret_cast<const T*>(h + 1) : nullptr;
}
/// A record's payload as T: the bytes it has, the rest 0 (a state record may be shorter than its struct: the viewports, the
/// handles; gpu/vk/vk_replay.cpp payload)
template <class T>
T payload_or_zero(const nvn_op_hdr* h) {
    T v{};
    std::memcpy(&v, h + 1, std::min(sizeof v, (size_t)h->size - sizeof(nvn_op_hdr)));
    return v;
}

uint32_t read32(uint64_t gpu) {
    uint32_t v = 0;
    host->gpu_read(gpu, &v, 4);
    return v;
}
uint32_t event_value(uint64_t gpu) {
    const auto it = events.find(gpu);
    return it != events.end() ? it->second : read32(gpu);
}
bool wait_holds(const nvn_p_wait_event& w) {
    const uint32_t have = event_value(w.gpu);
    switch (w.mode) {
    case 0: return have == w.value;                      // (EQUAL)
    case 1: return (int32_t)(have - w.value) >= 0;       // (GEQUAL_WRAP)
    default: return true;
    }
}

void fill_memory(uint64_t dst, uint64_t size, uint32_t value) {
    std::vector<uint32_t> chunk((size_t)std::min<uint64_t>((size + 3) / 4, 16384), value);
    for (uint64_t done = 0; done < size;) {
        const uint64_t n = std::min<uint64_t>(size - done, chunk.size() * 4);
        host->gpu_write(dst + done, chunk.data(), n);
        done += n;
    }
}
void copy_memory(uint64_t dst, uint64_t src, uint64_t size) {
    std::vector<uint8_t> chunk((size_t)std::min<uint64_t>(size, 1u << 20));
    for (uint64_t done = 0; done < size;) {
        const uint64_t n = std::min<uint64_t>(size - done, chunk.size());
        host->gpu_read(src + done, chunk.data(), n);
        host->gpu_write(dst + done, chunk.data(), n);
        done += n;
    }
}

// A counter report: 16 bytes {counter, timestamp} in stream order, as the Vulkan back end writes them (vk_replay.cpp
// NOP_REPORT_COUNTER): SetRenderEnableConditional reads these words at replay time, and the game gates clears with them.
// doc: docs/dev/reference/architecture.md#rules-from-mkw (rule 4: GPU timestamps drive dynamic resolution)
// (the GPU's time as the game measures it: from the frame's present on, at a tenth of the real clock, as the Vulkan back end's
// default; in counter ticks, 19.2 MHz. Every samples-passed count is 4096: everything visible, until the GPU's own count is written
// over it: occ_count, RX_D3D12_OCC_QUERIES)
std::mutex occ_mu;   // (a report's slot: the replay's "visible" and the retire thread's count, one at a time)
struct OccStats {
    int64_t counts = 0, hidden = 0, unknown = 0, stale = 0, said_at = 0, every = 10'000'000'000;
} occ_stats;   // (occ_mu)
uint64_t report(const nvn_p_counter& c) {
    const bool flag_written = (c.type & NVN_COUNTER_WRITTEN) != 0;
    const bool samples = (uint32_t)c.type == NVN_COUNTER_TYPE_SAMPLES_PASSED;
    uint64_t ns = host->ticks() * 32;
    const uint64_t base = std::min(ns, ts_anchor_ns ? ts_anchor_ns : ns);
    ns = base + (ns - base) / 10;
    const uint64_t rec[2] = {samples ? 4096ull : 0ull, ns * 12 / 625};
    std::lock_guard<std::mutex> g(occ_mu);
    if (flag_written) host->gpu_write(c.addr + 8, rec + 1, 8);
    else host->gpu_write(c.addr, rec, sizeof rec);
    return rec[1];
}
/// A samples-passed report ends its queue's run: its count goes over the "visible" once the GPU passed the submit's work, in the
/// timeline's order and before the game hears that the submit is done (apply)
void occ_reported(Queue& q, Retire& r, const nvn_p_counter& c, uint64_t time) {
    if ((uint32_t)c.type != NVN_COUNTER_TYPE_SAMPLES_PASSED || !q.occ.open) return;
    if (q.occ.counted() && !(c.type & NVN_COUNTER_WRITTEN)) {
        r.ops.push_back({Deferred::count, q.occ.n, c.addr, time, nullptr, q.occ.first});
    } else if (q.occ.n || q.occ.unknown) {
        std::lock_guard<std::mutex> g(occ_mu);
        occ_stats.unknown++;
    }
    q.occ = {};
}
/// (the retire thread) a run's count into its report, unless the slot holds something newer; false when it was not written
bool occ_count(const Deferred& d) {
    uint64_t sum = 0, now[2] = {};
    const bool known = occ_sum(d.src, d.value, &sum);
    std::lock_guard<std::mutex> g(occ_mu);
    bool written = false;
    if (known) {
        host->gpu_read(d.dst, now, sizeof now);
        if ((written = occ_slot_waits(now, d.size))) host->gpu_write(d.dst, &sum, 8);
    }
    OccStats& st = occ_stats;
    (written ? st.counts : known ? st.stale : st.unknown)++;
    st.hidden += written && !sum;
    if (written) left_lately_note(sum ? "occlusion reports in view" : "occlusion reports hidden");   // (a black flash's line)
    const int64_t t = host->now_ns();
    if (!st.said_at) st.said_at = t;
    if (t - st.said_at >= st.every) {   // (after 10 s, then less and less often)
        logf("d3d12: occlusion queries: %lld reports counted, %lld of them hidden (0); %lld left visible, their count not known; %lld "
             "written anew before their count came",
             (long long)st.counts, (long long)st.hidden, (long long)st.unknown, (long long)st.stale);
        st = {.said_at = t, .every = std::min<int64_t>(st.every * 2, 300'000'000'000)};
    }
    return written;
}

/// The part of a bound target that the game's clear reaches: cut by the scissor, as its draws are (RX_D3D12_NO_CLEAR_SCISSOR: all of it)
ClearPart clear_cut(const Queue& q, const Attachment& a, D3D12_RECT& r) {
    static const bool off = env_on("RX_D3D12_NO_CLEAR_SCISSOR");
    const Target& t = *a.t;
    const uint32_t w = std::max(1u, (t.phys_w ? t.phys_w : (uint32_t)t.d.width) >> a.level);
    const uint32_t h = std::max(1u, (t.phys_h ? t.phys_h : (uint32_t)t.d.height) >> a.level);
    r = {0, 0, (LONG)w, (LONG)h};
    if (off) return ClearPart::whole;
    r = scissor_rect<D3D12_RECT>(q.s.scissor, t.scale_x, t.scale_y, w, h);
    return clear_part(r, w, h);
}

void clear_color(Queue& q, const nvn_p_clear_color& c) {
    if (!q.render_enabled || c.index < 0 || c.index >= 8) return;
    const Attachment& a = q.color[c.index];
    Target* t = a.t;
    if (!t || t->depth) return;
    D3D12_RECT r{};
    const ClearPart part = clear_cut(q, a, r);
    const int mask = c.mask & 15;
    if (part == ClearPart::none || !mask) return;
    if (mask != 15) {   // (a clear of some channels is a draw)
        static const bool off = env_on("RX_D3D12_NO_MASKED_CLEARS");
        if (!off) clear_color_masked(a, mask, c.rgba, r);
        return;
    }
    target_level_state(t, a.level, 1, D3D12_RESOURCE_STATE_RENDER_TARGET);
    t->e5 = false;
    target_rendered(t);
    const bool some = part == ClearPart::some;
    if (ID3D12GraphicsCommandList* l = cmd()) l->ClearRenderTargetView(a.view, c.rgba, some ? 1 : 0, some ? &r : nullptr);
}
void clear_ds(Queue& q, const nvn_p_clear_ds& c) {
    Target* t = q.depth.t;
    if (!q.render_enabled || !t || !t->depth) return;
    const int flags = (c.depth_mask ? D3D12_CLEAR_FLAG_DEPTH : 0) | (c.stencil_mask && t->stencil ? D3D12_CLEAR_FLAG_STENCIL : 0);
    D3D12_RECT r{};
    const ClearPart part = flags ? clear_cut(q, q.depth, r) : ClearPart::none;
    if (part == ClearPart::none) return;
    const bool some = part == ClearPart::some;
    target_level_state(t, q.depth.level, 1, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    target_rendered(t);
    if (ID3D12GraphicsCommandList* l = cmd())
        l->ClearDepthStencilView(q.depth.view, (D3D12_CLEAR_FLAGS)flags, std::clamp(c.depth, 0.0f, 1.0f), (UINT8)c.stencil,
                                 some ? 1 : 0, some ? &r : nullptr);
    if (some && (flags & D3D12_CLEAR_FLAG_DEPTH)) return compute_depth_written(t);   // (what the rest of it holds is not known here)
    if (flags & D3D12_CLEAR_FLAG_DEPTH) compute_depth_clear(t, q.depth.level, std::clamp(c.depth, 0.0f, 1.0f)), depth_cleared(c.depth);
}
void clear_tex(const nvn_p_clear_tex& c) {   // (not gated by the render condition: the Vulkan back end's either)
    clear_texture(c);   // (of some channels: cleared whole, as the Vulkan back end's)
}

uint64_t bind_clock = 0;   // (replay_mu) bind_gen's values: one clock for every queue's state (d3d_draw.cpp driver_bank)

// The op stream's bindings and fixed-function state into s (gpu/vk/vk_replay.cpp, the same ops; what is not state, nothing)
void bind(State& s, const nvn_op_hdr* h) {
    switch (h->op) {
    case NOP_VIEWPORTS: {
        const auto v = payload_or_zero<nvn_p_viewports>(h);
        for (int i = 0; i < v.n && i < 16 && v.first >= 0 && v.first + i < 16; i++) std::memcpy(s.viewport[v.first + i], v.v[i], 16);
        break;
    }
    case NOP_SCISSOR: {
        const auto c = payload_or_zero<nvn_p_scissor>(h);
        s.scissor[0] = c.x, s.scissor[1] = c.y, s.scissor[2] = c.w, s.scissor[3] = c.h;
        break;
    }
    case NOP_DEPTH_RANGE: {
        const auto d = payload_or_zero<nvn_p_depth_range>(h);
        s.depth_near = d.n, s.depth_far = d.f;
        break;
    }
    case NOP_BIND_PROGRAM: {
        const auto b = payload_or_zero<nvn_p_bind_program>(h);
        const bool same = b.prog && s.has_prog ? std::memcmp(&s.prog, b.prog, sizeof s.prog) == 0 : !b.prog && !s.has_prog;
        if (!same) s.bind_gen = ++bind_clock;
        if (b.prog) s.prog = *b.prog;
        s.has_prog = b.prog != nullptr && b.prog->nstage > 0;
        break;
    }
    case NOP_BIND_STATE: {
        const auto b = payload_or_zero<nvn_p_bind_state>(h);
        switch (b.kind) {
        case 0: {
            nvn_blend_st st;
            std::memcpy(&st, b.bytes, sizeof st);
            s.blend[st.target & 7] = st;
            break;
        }
        case 1: std::memcpy(&s.color, b.bytes, sizeof s.color); break;
        case 2: std::memcpy(&s.chmask, b.bytes, sizeof s.chmask); break;
        case 3: std::memcpy(&s.ms, b.bytes, sizeof s.ms); break;
        case 4: std::memcpy(&s.poly, b.bytes, sizeof s.poly); break;
        case 5: std::memcpy(&s.ds, b.bytes, sizeof s.ds); break;
        default: break;
        }
        break;
    }
    case NOP_BIND_VATTR: {
        const auto v = payload_or_zero<nvn_p_bind_vattr>(h);
        std::memset(s.vattr, 0, sizeof s.vattr);
        for (int i = 0; i < v.n && i < 16; i++) s.vattr[i] = v.st[i];
        s.nvattr = std::clamp(v.n, 0, 16);
        break;
    }
    case NOP_BIND_VSTREAM: {
        const auto v = payload_or_zero<nvn_p_bind_vstream>(h);
        for (int i = 0; i < v.n && i < 16; i++) s.vstream[i] = v.st[i];
        break;
    }
    case NOP_BIND_VBUF: {
        const auto v = payload_or_zero<nvn_p_bind_vbuf>(h);
        for (int i = 0; i < v.n && i < 16 && v.first >= 0 && v.first + i < 16; i++) s.vbuf[v.first + i] = v.r[i];
        break;
    }
    case NOP_BIND_BUFS: {
        const auto b = payload_or_zero<nvn_p_bind_bufs>(h);
        for (int i = 0; i < b.n && i < 16; i++) {
            const int index = b.first + i;
            if (b.stage < 0 || b.stage >= kNvnStages || index < 0 || index >= 16) continue;
            nvn_p_bind_buf& u = (b.ssbo ? s.ssbo : s.ubo)[b.stage][index];
            if (u.addr != b.r[i].address || u.size != b.r[i].size) {
                s.bind_gen = ++bind_clock;
                if (b.ssbo) s.ssbo_gen[b.stage] = s.bind_gen;
            }
            u.stage = b.stage, u.index = index, u.addr = b.r[i].address, u.size = b.r[i].size;
        }
        break;
    }
    case NOP_BIND_UBO: case NOP_BIND_SSBO: {
        const auto b = payload_or_zero<nvn_p_bind_buf>(h);
        if (b.stage < 0 || b.stage >= kNvnStages || b.index < 0 || b.index >= 16) break;
        nvn_p_bind_buf& u = (h->op == NOP_BIND_UBO ? s.ubo : s.ssbo)[b.stage][b.index];
        if (u.addr != b.addr || u.size != b.size) {
            s.bind_gen = ++bind_clock;
            if (h->op == NOP_BIND_SSBO) s.ssbo_gen[b.stage] = s.bind_gen;
        }
        u = b;
        break;
    }
    case NOP_BIND_TEX: case NOP_BIND_SAMP: case NOP_BIND_IMG: {
        const auto b = payload_or_zero<nvn_p_bind_handles>(h);
        if (b.stage < 0 || b.stage >= kNvnStages || b.first < 0) break;
        uint64_t* to = h->op == NOP_BIND_TEX ? s.tex[b.stage] : h->op == NOP_BIND_SAMP ? s.samp[b.stage] : s.img[b.stage];
        const int lim = h->op == NOP_BIND_IMG ? 32 : 128;
        const int n = std::max(0, std::min({b.n, 32, lim - b.first}));
        if (std::memcmp(to + b.first, b.h, (size_t)n * 8) != 0) s.bind_gen = ++bind_clock, s.tex_gen[b.stage] = s.bind_gen;
        std::memcpy(to + b.first, b.h, (size_t)n * 8);
        break;
    }
    case NOP_STENCIL: {
        const auto st = payload_or_zero<nvn_p_stencil>(h);
        for (int f = 0; f < 2; f++) {
            if (!(st.face & (1 << f))) continue;
            if (st.which == 0) s.stencil_value_mask[f] = (uint32_t)st.value_mask;
            else if (st.which == 1) s.stencil_mask[f] = (uint32_t)st.mask;
            else s.stencil_ref[f] = (uint32_t)st.ref;
        }
        break;
    }
    case NOP_POLY_OFFSET: {
        const auto o = payload_or_zero<nvn_p_poly_offset>(h);
        s.poly_offset[0] = o.factor, s.poly_offset[1] = o.units, s.poly_offset[2] = o.clamp;
        break;
    }
    case NOP_BLEND_COLOR: std::memcpy(s.blend_color, payload_or_zero<nvn_p_blend_color>(h).rgba, 16); break;
    case NOP_PRIMITIVE_RESTART: {
        const auto r = payload_or_zero<nvn_p_restart>(h);
        s.restart = r.enable != 0, s.restart_index = (uint32_t)r.index;
        break;
    }
    case NOP_DEPTH_CLAMP: s.depth_clamp = payload_or_zero<nvn_p_flag>(h).value != 0; break;
    case NOP_RASTER_DISCARD: s.raster_discard = payload_or_zero<nvn_p_flag>(h).value != 0; break;
    case NOP_SET_TEX_POOL: case NOP_SET_SAMP_POOL:   // (as the Vulkan back end's: every stage's c2 made again)
        s.bind_gen = ++bind_clock;
        for (int k = 0; k < kNvnStages; k++) s.tex_gen[k] = s.bind_gen;
        break;
    case NOP_PUSH_CONST: {   // (compute push constants: d3d_bank.cpp serves them from c0)
        const auto u = payload_or_zero<nvn_p_push_const>(h);
        const size_t avail = h->size - sizeof(nvn_op_hdr);
        if (u.size && avail >= sizeof u && u.size <= avail - sizeof u && (uint64_t)u.offset + u.size <= sizeof s.cs_push) {
            const uint8_t* src = reinterpret_cast<const uint8_t*>(h + 1) + sizeof u;
            std::memcpy(s.cs_push + u.offset, src, u.size);
            s.cs_push_n = std::max<uint32_t>(s.cs_push_n, u.offset + u.size);
            s.bind_gen = ++bind_clock;
        }
        break;
    }
    case NOP_COPY_STRIDE: s.copy_stride = payload_or_zero<nvn_p_copy_stride>(h).stride; break;
    default: break;
    }
}

// ---------------------------------------------------------------- where the replay's time goes (d3d_internal.h, Work)

enum OpKind { kOpDraw, kOpIndexed, kOpIndirect, kOpMesh, kOpDispatch, kOpDispatchIndirect, kOpMaskedClear, kOpLeftOut, kOpBufferGpu, kOpBufferLate, kOpKinds };

/// A run's start for the frame trace's detail (WorkTotals' runs, replay_cpu, replay_slow, replay_watcher; on once the trace is:
/// run_detail_on): the replaying thread's cycles and the time stamp counter then, whether the core it began on is of a kind slower
/// than the fastest, and whether it is the watcher. took: the thread's cycles and the counter's since (outside work_mu: a call
/// to the system)
struct RunDetail {
    struct Took {
        int64_t cycles = 0, tsc = 0;
    };
    bool on = false, slow = false, watcher = false;
    uint64_t cycles0 = 0, tsc0 = 0;
    RunDetail();
    Took took() const;
};

std::mutex work_mu;
struct WorkWindow {
    int64_t start = 0, replay = 0, runs = 0, longest_run = 0;
    int64_t ns[kWorkN]{}, n[kWorkN]{}, longest[kWorkN]{}, amount[kWorkN]{};
    int64_t ops[kOpKinds]{};   // (replay_mu) what the op stream asked for in the window
} work;   // (work_mu)
WorkTotals work_sums;   // (work_mu) since the start: work_totals, the frame trace's

void work_ran(int64_t ns, const RunDetail& d) {
    RunDetail::Took took;
    if (d.on) took = d.took();
    std::lock_guard<std::mutex> g(work_mu);
    work.replay += ns, work.runs++, work.longest_run = std::max(work.longest_run, ns);
    work_sums.replay += ns;
    if (!d.on) return;
    work_sums.runs++;
    if (took.tsc > 0) work_sums.replay_cpu += (int64_t)((double)took.cycles / (double)took.tsc * (double)ns);
    if (d.slow) work_sums.replay_slow += ns;
    if (d.watcher) work_sums.replay_watcher += ns;
}

/// The window's line once it is 5 s old: when it had new programs or pipelines, or a second of replay
void work_report() {
    const int64_t now = work_clock();
    inplace_flush();
    std::lock_guard<std::mutex> g(work_mu);
    if (!work.start) work.start = now;
    if (now - work.start < 5'000'000'000) return;
    const std::string rings = rings_line();   // (the window's, whether the line is logged or not)
    if (work.n[kWorkTranslate] || work.n[kWorkPipeline] || work.n[kWorkCompute] || work.n[kWorkCacheRead] ||
        work.n[kWorkWaitProgram] || work.n[kWorkWaitPipeline] || work.n[kWorkLeftPending] || work.n[kWorkLeftDispatch] ||
        work.n[kWorkLeftMesh] || work.n[kWorkStored] || work.n[kWorkRemade] || work.replay >= 1'000'000'000) {
        static const char* const names[kWorkN] = {"programs translated",  "pipelines made",    "compute pipelines made",
                                                  "waits for ring space", "storage snapshots", "storage buffers in place",
                                                  "texture uploads",      "ASTC decodes",
                                                  "ASTC textures for the GPU's decoder", "programs read from the cache",
                                                  "stages through Eden's front end", "SPIR-V emits", "DXIL conversions",
                                                  "waits for translations", "waits for pipelines",
                                                  "draws left out while their program or pipeline was made",
                                                  "dispatches left out while their pipeline was made",
                                                  "mesh draws left out while their pipelines were made",
                                                  "pipelines from the store", "pipelines made again from their shaders",
                                                  "waits for a command list's slot", "command lists sent",
                                                  "presents' waits for the replay's lock", "presents under the lock",
                                                  "menu frames", "presents' ends", "collections of the CPU's writes",
                                                  "pools opened in place", "looks ahead of a wait for a translation",
                                                  "programs found being translated ahead",
                                                  "stages that took the same SPIR-V's DXIL (waits for it)"};
        char line[2400];
        int n = snprintf(line, sizeof line, "d3d12: the replay's last %.1f s: %.0f ms in %lld runs (longest %.0f ms)",
                         (double)(now - work.start) / 1e9, (double)work.replay / 1e6, (long long)work.runs,
                         (double)work.longest_run / 1e6);
        for (int k = 0; k < kWorkN && n < (int)sizeof line - 400; k++) {
            if (!work.n[k]) continue;
            if (work_is_count(k)) {   // (a count: no time)
                n += snprintf(line + n, sizeof line - n, "; %lld %s", (long long)work.n[k], names[k]);
                continue;
            }
            n += snprintf(line + n, sizeof line - n, "; %lld %s %.0f ms (longest %.1f)", (long long)work.n[k], names[k],
                          (double)work.ns[k] / 1e6, (double)work.longest[k] / 1e6);
            if (work.amount[k]) n += snprintf(line + n, sizeof line - n, " %.1f MB", (double)work.amount[k] / 1048576.0);
        }
        const int64_t* o = work.ops;
        snprintf(line + n, sizeof line - n,
                 "; ops: %lld draws, %lld indexed, %lld indirect, %lld mesh, %lld dispatches, %lld indirect dispatches, "
                 "%lld masked clears; %lld draws and dispatches left out; %lld buffer copies and clears on the GPU, %lld that could not be",
                 (long long)o[kOpDraw], (long long)o[kOpIndexed], (long long)o[kOpIndirect], (long long)o[kOpMesh],
                 (long long)o[kOpDispatch], (long long)o[kOpDispatchIndirect], (long long)o[kOpMaskedClear],
                 (long long)o[kOpLeftOut], (long long)o[kOpBufferGpu], (long long)o[kOpBufferLate]);
        log_long(line + rings);   // (in pieces: the host cuts a line at 1 KB, and in a town the rings' part was cut off)
        uint64_t waits_program[5] = {};
        uint32_t waits_asked[5] = {};
        int64_t waits_ns[5] = {};
        size_t waits_bytes[5] = {};
        uint32_t waits_reasons[5] = {};
        int64_t waits_oldest_ms[5] = {};
        const size_t waits = pipeline_waits_take_details(waits_program, waits_asked, waits_ns, waits_bytes, 5,
                                                         waits_reasons, waits_oldest_ms);
        if (work.n[kWorkWaitPipeline] || work.n[kWorkLeftPending] || work.n[kWorkLeftDispatch] || work.n[kWorkLeftMesh])
            for (size_t i = 0; i < waits; i++)
                logf("d3d12: pipeline waits: program %016llx asked %u times, waited %.0f ms, oldest wait %.0f ms, reason %s, "
                     "%zu KB DXIL",
                     (unsigned long long)waits_program[i], (unsigned)waits_asked[i], (double)waits_ns[i] / 1e6,
                     (double)waits_oldest_ms[i], pipeline_wait_reason_name(waits_reasons[i]), waits_bytes[i] / 1024);
    }
    work = WorkWindow{};
    work.start = now;
}

const char* tex_name(const nvn_tex* t, char* b, size_t n) {   // (the draw log's: where a texture is, and its shape)
    if (!t) return "none";
    snprintf(b, n, "%#llx %ux%ux%u fmt %#x", (unsigned long long)t->gpu, t->d.width, t->d.height, t->d.depth, (unsigned)t->d.format);
    return b;
}

/// Whether an op only draws or runs a shader: nothing the game waits for or reads on the CPU
bool only_draws(uint32_t op) {
    switch (op) {
    case NOP_DRAW: case NOP_DRAW_IDX: case NOP_DRAW_MESH: case NOP_DRAW_INDIRECT: case NOP_DISPATCH: case NOP_DISPATCH_INDIRECT:
        return true;
    default:
        return false;
    }
}

buffer_copy::Late late;   // (replay_mu) the CPU's late reads and writes of the stream, but the uniform updates' (ub_late)
// (RX_D3D12_GPU_COPIES, asked once) the buffer copies and the larger clears on the GPU, in the stream's order
bool gpu_copies_on() {
    static const bool on = [] {
        const bool v = env_on("RX_D3D12_GPU_COPIES");
        if (v) logf("d3d12: RX_D3D12_GPU_COPIES: buffer copies, and clears past %llu bytes, are made on the GPU in the stream's order",
                    (unsigned long long)buffer_copy::kSmallClear);
        return v;
    }();
    return on;
}

// doc: docs/d3d12.md#53-buffer-copies-in-the-streams-order
// A copy (src) or clear (src 0: to value) of the stream: recorded on the GPU, or the CPU's once the GPU passed the submit
void buffer_op(Pending& p, uint64_t dst, uint64_t src, uint64_t n, uint32_t value) {
    if (gpu_copies_on() && (src || n > buffer_copy::kSmallClear)) {
        const uint64_t done = completed.load();
        const auto waits = [&](uint64_t lo) { return late.over(lo, n, done) || ub_late(lo, lo + n); };
        if (!waits(dst) && !(src && waits(src)) && (src ? buffer_copy_gpu(dst, src, n) : buffer_clear_gpu(dst, n, value))) {
            work.ops[kOpBufferGpu]++;
            p.retire->ops.push_back({Deferred::touch, 0, dst, n, nullptr, 0});
            return;
        }
        work.ops[kOpBufferLate]++;
    }
    p.retire->ops.push_back({src ? Deferred::copy : Deferred::fill, value, dst, n, nullptr, src});
    if (gpu_copies_on()) {
        late.add(p.value, dst, n);
        if (src) late.add(p.value, src, n);
    }
}

void op(Queue& q, Pending& p, const nvn_op_hdr* h) {
    struct Done {   // (however it ends: what it stored is settled by the next op or present that uses it, d3d_texture.cpp ints_settle)
        ~Done() { ops_done++; }
    } const done;
    // (a lost device draws nothing more, while the game goes on: each draw was still worked out up to its views, most of the replay's time)
    if (dev.lost && only_draws(h->op)) {
        skipped++, work.ops[kOpLeftOut]++;
        return;
    }
    switch (h->op) {
    case NOP_SIGNAL_EVENT:
        if (const auto* s = payload<nvn_p_signal>(h)) {   // (mode 0 WRITE, 1 ADD: the add is the GPU's, on memory, when it gets there)
            events[s->gpu] = s->mode == 1 ? event_value(s->gpu) + s->value : s->value;
            p.retire->ops.push_back({s->mode == 1 ? Deferred::add32 : Deferred::write32, s->value, s->gpu, 4, nullptr, 0});
            if (gpu_copies_on()) late.add(p.value, s->gpu, 4);
        }
        break;
    case NOP_REPORT_COUNTER:
        if (const auto* c = payload<nvn_p_counter>(h)) {
            homes_stream_write(c->addr, 16, "a counter's report");
            const size_t before = p.retire->ops.size();
            occ_reported(q, *p.retire, *c, report(*c));
            if (gpu_copies_on() && p.retire->ops.size() > before) late.add(p.value, c->addr, 8);   // (its count comes late)
        }
        break;
    case NOP_RESET_COUNTER:
        if (const auto* c = payload<nvn_p_counter>(h); c && c->type == NVN_COUNTER_TYPE_SAMPLES_PASSED && occ_on()) q.occ.reset();
        break;
    case NOP_COPY_B2B:
        if (const auto* c = payload<nvn_p_copy_bb>(h); c && c->size) {
            if (draw_log_on())
                logf("d3d12: buffer copy %#llx -> %#llx, %#llx bytes", (unsigned long long)c->src, (unsigned long long)c->dst,
                     (unsigned long long)c->size);
            homes_stream_write(c->dst, c->size, "a buffer copy (on the CPU, once the GPU passed the work before it)");
            buffer_op(p, c->dst, c->src, c->size, 0);
        }
        break;
    case NOP_UPDATE_UB:
        if (const auto* u = payload<nvn_p_update_ub>(h)) {
            const uint64_t room = h->size - sizeof(nvn_op_hdr) - sizeof(nvn_p_update_ub);
            if (draw_log_on())
                logf("d3d12: uniform update %#llx, %#llx bytes", (unsigned long long)u->dst, (unsigned long long)u->size);
            if (const uint64_t n = std::min<uint64_t>(u->size, room)) {
                homes_stream_write(u->dst, n, "a uniform update");
                p.retire->ops.push_back({Deferred::write, 0, u->dst, n, reinterpret_cast<const uint8_t*>(u + 1), 0});
                ub_update(p.value, u->dst, n, u + 1);   // (the draws after it read it, before the GPU's timeline wrote it)
            }
        }
        break;
    case NOP_CLEAR_BUF:
        if (const auto* c = payload<nvn_p_clear_buf>(h); c && c->size) {
            if (draw_log_on())
                logf("d3d12: buffer clear %#llx, %#llx bytes to %#x", (unsigned long long)c->dst, (unsigned long long)c->size, c->value);
            homes_stream_write(c->dst, c->size, c->size <= 256 ? "a buffer clear (on the CPU, now and once the GPU passed the work before it)"
                                                               : "a buffer clear (on the CPU, once the GPU passed the work before it)");
            if (c->size <= 256) fill_memory(c->dst, c->size, c->value);   // (as the Vulkan back end: small ones in stream order too)
            buffer_op(p, c->dst, 0, c->size, c->value);
        }
        break;
    case NOP_RENDER_ENABLE:
        if (const auto* f = payload<nvn_p_flag>(h)) q.render_enabled = f->value != 0;
        break;
    case NOP_RENDER_COND:
        if (const auto* r = payload<nvn_p_render_cond>(h)) {
            uint64_t x = r->x, y = r->y;
            if (!r->snapped) {
                host->gpu_read(r->addr, &x, 8);
                host->gpu_read(r->addr + 16, &y, 8);
            }
            q.render_enabled = r->mode == 0 ? x == y : x != y;
        }
        break;
    case NOP_SET_RT:
        if (const auto* s = payload<nvn_p_set_rt>(h)) {
            for (int i = 0; i < 8; i++)
                q.color[i] = i < s->n && s->color[i] ? attachment_for(s->color[i], s->has_cview[i] ? &s->cview[i] : nullptr)
                                                     : Attachment{};
            q.depth = s->depth ? target_view(target_for(s->depth), s->has_dview ? &s->dview : nullptr) : Attachment{};
            if (draw_log_on()) {
                std::string line = "d3d12: targets:";
                char b[160];
                for (int i = 0; i < 8 && i < s->n; i++)
                    if (s->color[i])
                        line += " c" + std::to_string(i) + " " + tex_name(s->color[i], b, sizeof b) + (q.color[i].t ? ";" : " (none);");
                if (s->depth) line += std::string(" ds ") + tex_name(s->depth, b, sizeof b) + (q.depth.t ? "" : " (none)");
                logf("%s", line.c_str());
            }
        }
        break;
    case NOP_CLEAR_COLOR:
        if (const auto* c = payload<nvn_p_clear_color>(h)) {
            if ((c->mask & 15) != 15) work.ops[kOpMaskedClear]++;
            if (draw_log_on())
                logf("d3d12: clear c%d to (%g %g %g %g) mask %#x%s", c->index, c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3],
                     (unsigned)c->mask, q.render_enabled ? "" : " (render condition: off)");
            diag_draws(q.color, q.depth);   // (a clear of the bound targets: the draws' pass)
            clear_color(q, *c);
        }
        break;
    case NOP_CLEAR_DS:
        if (const auto* c = payload<nvn_p_clear_ds>(h)) {
            if (draw_log_on())
                logf("d3d12: clear ds to %g / %d (masks %d %d)%s", c->depth, (int)c->stencil, (int)c->depth_mask,
                     (int)c->stencil_mask, q.render_enabled ? "" : " (render condition: off)");
            diag_draws(q.color, q.depth);
            clear_ds(q, *c);
        }
        break;
    case NOP_CLEAR_TEX:
        if (const auto* c = payload<nvn_p_clear_tex>(h)) {
            if ((c->mask & 15) != 15) work.ops[kOpMaskedClear]++;
            if (draw_log_on()) {
                char b[160];
                logf("d3d12: clear texture %s to (%g %g %g %g) mask %#x", tex_name(c->tex, b, sizeof b), c->c.f[0], c->c.f[1],
                     c->c.f[2], c->c.f[3], (unsigned)c->mask);
            }
            diag_pass(Pass::copies);
            clear_tex(*c);
        }
        break;
    case NOP_COPY_B2T:
        if (const auto* c = payload<nvn_p_copy_bt>(h)) {
            if (draw_log_on()) {
                char b[160];
                logf("d3d12: copy buffer %#llx -> texture %s", (unsigned long long)c->buf, tex_name(c->tex, b, sizeof b));
            }
            diag_pass(Pass::copies);
            copy_b2t(*c, q.s.copy_stride);
        }
        break;
    case NOP_COPY_T2B:
        if (const auto* c = payload<nvn_p_copy_bt>(h)) {
            if (draw_log_on()) {
                char b[160];
                logf("d3d12: copy texture %s -> buffer %#llx", tex_name(c->tex, b, sizeof b), (unsigned long long)c->buf);
            }
            diag_pass(Pass::copies);
            if (auto b = copy_t2b(*c, q.s.copy_stride)) {
                if (gpu_copies_on()) {   // (late too: no copy of the GPU's may overtake it)
                    uint64_t dst = 0, size = 0;
                    texels_range(*b, &dst, &size), late.add(p.value, dst, size);
                }
                p.retire->ops.push_back({Deferred::texels, 0, c->buf, 0, nullptr, p.retire->texels.size()});
                p.retire->texels.push_back(std::move(b));
            }
        }
        break;
    case NOP_COPY_T2T:
        if (const auto* c = payload<nvn_p_copy_tt>(h)) {
            if (draw_log_on()) {
                char a[160], b[160];
                logf("d3d12: copy texture %s (%dx%d) -> %s (%dx%d)", tex_name(c->src, a, sizeof a), (int)c->sr.width,
                     (int)c->sr.height, tex_name(c->dst, b, sizeof b), (int)c->dr.width, (int)c->dr.height);
            }
            diag_pass(Pass::copies);
            copy_t2t(*c);
        }
        break;
    case NOP_DRAW: {
        draws++;
        work.ops[kOpDraw]++;
        const auto d = payload_or_zero<nvn_p_draw>(h);
        if (!q.render_enabled || q.s.raster_discard) break;
        DrawArgs a;
        a.prim = d.prim, a.first = d.first, a.count = d.count, a.base_instance = d.base_instance, a.instances = d.instances;
        diag_draws(q.color, q.depth);
        occ_ask(q.occ, q.s.chmask.mask != 0, q.depth.t && q.depth.t->writes && !targets_refused_lately());
        if (!draw(q.s, q.color, q.depth, a)) skipped++, work.ops[kOpLeftOut]++;
        occ_asked();
        break;
    }
    case NOP_DRAW_IDX: {
        draws++;
        work.ops[kOpIndexed]++;
        const auto d = payload_or_zero<nvn_p_draw_idx>(h);
        if (!q.render_enabled || q.s.raster_discard) break;
        DrawArgs a;
        a.prim = d.prim, a.indexed = true, a.itype = d.itype, a.count = d.count, a.base_vertex = d.base_vertex;
        a.base_instance = d.base_instance, a.instances = d.instances, a.ibuf = d.ibuf;
        diag_draws(q.color, q.depth);
        occ_ask(q.occ, q.s.chmask.mask != 0, q.depth.t && q.depth.t->writes && !targets_refused_lately());
        if (!draw(q.s, q.color, q.depth, a)) skipped++, work.ops[kOpLeftOut]++;
        occ_asked();
        break;
    }
    case NOP_DRAW_MESH: {
        draws++;
        work.ops[kOpMesh]++;
        const auto d = payload_or_zero<nvn_p_draw_mesh>(h);
        if (!q.render_enabled || q.s.raster_discard) break;
        MeshArgs m;
        m.kind = d.kind, m.x = d.x, m.y = d.y, m.z = d.z, m.max = d.max, m.stride = d.stride;
        m.indirect = d.indirect, m.count_addr = d.count_addr;
        diag_draws(q.color, q.depth);
        q.occ.unknown = true;   // (a batch of passes, recorded later: none of them has a query)
        if (!draw_mesh(q.s, q.color, q.depth, m)) skipped++, work.ops[kOpLeftOut]++;
        break;
    }
    case NOP_DRAW_INDIRECT: {
        draws++;
        work.ops[kOpIndirect]++;
        const auto d = payload_or_zero<nvn_p_draw_indirect>(h);
        static int told = 0;   // (whether the game has any: nobody has seen one in a log yet)
        if (told < 8 && ++told)
            logf("d3d12: an indirect draw, program %llu: %s, primitive %d, at most %d, %d bytes apart%s", (unsigned long long)q.s.prog.serial,
                 d.indexed ? "indexed" : "arrays", d.prim, d.max, d.stride, d.count_addr ? ", with a count" : "");
        if (!q.render_enabled || q.s.raster_discard) break;
        q.occ.unknown = true;   // (how much it draws only the GPU knows: it has no query)
        DrawArgs a;
        a.prim = d.prim, a.indexed = d.indexed != 0, a.itype = d.itype, a.ibuf = d.ibuf, a.count = 1;
        a.indirect = d.indirect, a.count_addr = d.count_addr, a.max = d.max, a.stride = d.stride;
        diag_draws(q.color, q.depth);
        if (!d.indirect || !draw(q.s, q.color, q.depth, a)) skipped++, work.ops[kOpLeftOut]++;
        break;
    }
    case NOP_DISPATCH: {
        work.ops[kOpDispatch]++;
        const auto d = payload_or_zero<nvn_p_dispatch>(h);
        if (!q.render_enabled) break;
        q.s.grid[0] = (uint32_t)d.x, q.s.grid[1] = (uint32_t)d.y, q.s.grid[2] = (uint32_t)d.z;
        if (dispatch(q.s)) dispatched++;
        else skipped++, work.ops[kOpLeftOut]++;
        break;
    }
    case NOP_DISPATCH_INDIRECT: {
        work.ops[kOpDispatchIndirect]++;
        const auto d = payload_or_zero<nvn_p_dispatch_indirect>(h);
        if (!q.render_enabled) break;
        if (d.addr && dispatch_indirect(q.s, d.addr)) dispatched++;
        else skipped++, work.ops[kOpLeftOut]++;
        break;
    }
    case NOP_BARRIER:
        barrier();
        break;
    default:
        bind(q.s, h);
        break;
    }
}

// (replay_mu) The op the replay runs (set around op() in replay): its queue, its submit, the submit's recording and the offset of
// the op after it, where translate_ahead reads on from. No queue outside an op
struct ReplayAt {
    Queue* q = nullptr;
    const Pending* p = nullptr;
    size_t at = 0, next = 0;
} replay_at;

// A submit replayed from where it stopped; false when it stops at a wait that does not hold. force: the first wait goes by
bool replay(Queue& q, Pending& p, bool force) {
    for (; p.at < p.handles.size(); p.at++, p.off = 0) {
        const uint8_t* rec = reinterpret_cast<const uint8_t*>((uintptr_t)p.handles[p.at]);
        if (!rec) continue;
        for (size_t off = p.off;;) {
            const nvn_op_hdr* h = reinterpret_cast<const nvn_op_hdr*>(rec + off);
            if (h->op == NOP_END || h->size < sizeof(nvn_op_hdr)) break;
            if (h->op == NOP_WAIT_EVENT) {
                const auto* w = payload<nvn_p_wait_event>(h);
                if (w && !wait_holds(*w)) {
                    if (!force) {
                        p.off = off;
                        return false;
                    }
                    forced_by[force_why]++;
                    if (forced_waits++ < 20)
                        logf("d3d12: a queue's wait for an event (mode %u, %u) went on without it (%s)", w->mode, w->value,
                             force_why == why_present ? "at a present"
                             : force_why == why_wait  ? "a fence wait needed its work"
                                                      : "stopped too long");
                }
                force = false;
                // The queue stopped here goes on: what the CPU wrote while it was stopped (the data the event's signal says
                // is written) is collected before the work after the wait is recorded, as a submit's is: the bounce's homes
                // and the textures take what was written since (tests/test_d3d12_resume_collects.py)
                if (q.parked) memory_collect_written();
                if (q.parked) {   // (RX_D3D12_GPU_TIMES' idle line: the stop's span)
                    diag_stopped(q.stopped_at, diag_clock());
                    q.stopped_at = 0;
                }
            } else {
                replay_at = {&q, &p, p.at, off + h->size};
                op(q, p, h);
                replay_at = {};
                send_if_long();
            }
            off += h->size;
        }
    }
    return true;
}

void retired_ready(Retire* r, uint64_t gpu) {
    r->gpu = gpu;
    {
        std::lock_guard<std::mutex> g(retire_mu);
        r->ready = true;
    }
    retire_cv.notify_one();
}

// (replay_mu) stopped_min, after a queue stopped or went on
void stopped_update() {
    uint64_t m = UINT64_MAX;
    for (auto& [key, q] : queues)
        if (q.parked && !q.pending.empty()) m = std::min(m, q.pending.front().value);
    stopped_min = m;
}

// (replay_mu) a queue's submits replayed as far as they go; false when it stopped at a wait
// doc: docs/d3d12.md#6-sync
// (replay_mu) A queue that stops at a wait sends the open list: the GPU runs what was recorded before the wait while the queue
// waits for the event. Kept open, that work waited for the event's signal and for the next RX_D3D12_SEND_EVERY draws after it,
// the GPU idle meanwhile (RX_D3D12_GPU_TIMES' idle between lists). RX_D3D12_NO_SEND_AT_STOP=1: kept open, as before (asked of
// HOS_AB at each stop; nothing is kept between two)
void send_at_stop() {
    static const bool kept = env_on("RX_D3D12_NO_SEND_AT_STOP");
    const bool ab = host && host->ab_value;
    if ((ab ? host->ab_value("RX_D3D12_NO_SEND_AT_STOP", kept) != 0 : kept) || !cmd_open()) return;
    const int64_t n = ++stop_sends;
    stop_drawn += drawn_unsent();
    if (n <= 2 || n % 1200 == 0)
        logf("d3d12: open lists sent as a queue stopped at a wait: %lld so far, %.1f draws and dispatches in each on average",
             (long long)n, (double)stop_drawn / (double)n);
    cmd_flush();
}

bool run(Queue& q, bool force) {
    ReplayPin pin;
    struct Timed {
        int64_t t0 = work_clock(), c0 = diag_clock();
        RunDetail d;
        ~Timed() {
            work_ran(work_clock() - t0, d);
            diag_replay_ran(c0, diag_clock());   // (RX_D3D12_GPU_TIMES' idle line)
        }
    } timed;
    while (!q.pending.empty()) {
        Pending& p = q.pending.front();
        const size_t at = p.at, off = p.off;
        if (!replay(q, p, force)) {
            const bool moved = p.at != at || p.off != off;
            const bool stopped_now = !q.parked || moved;   // (at a wait it was not stopped at before: once a stop)
            if (!q.parked) {
                q.parked = true;
                parked_count++;
                stopped_update();
                watch_cv.notify_all();
            }
            if (!q.parked_ns || moved || force) q.parked_ns = host->now_ns();
            if (stopped_now) q.stopped_at = diag_clock();
            if (stopped_now) send_at_stop();
            return false;
        }
        force = false;
        if (q.parked) {
            q.parked = false;
            q.parked_ns = 0;
            parked_count--;
            stopped_update();
            unparked_cv.notify_all();
        }
        retired_ready(p.retire, cmd_flush());
        q.pending.pop_front();
    }
    return true;
}

// (replay_mu) whether a parked queue went on: its wait holds now, or (force) past it
bool step(Queue& q, bool force) {
    const size_t n = q.pending.size(), at = q.pending.front().at, off = q.pending.front().off;
    run(q, force);
    return !q.parked || q.pending.size() != n ||
           (!q.pending.empty() && (q.pending.front().at != at || q.pending.front().off != off));
}

// doc: docs/d3d12.md#6-sync
// (replay_mu) whether a queue stopped at a wait goes past it now: after 50 ms stopped (the Vulkan back end's hold_ms), but held
// on while a thread of the game's waits for the GPU on work that needs none of the stopped work, and for 50 ms after it,
// RX_D3D12_HOLD_GPU_MS (1000) at most since it stopped: the Vulkan back end's rule (gpu/vk/hold_gpu.h). The game's main thread waits
// once a frame for the frame before's last fence and signals the event the new frame's work waits for after that wait; with
// the GPU slower than 50 ms over that work, the new frame's work went on before the game wrote its data.
// RX_D3D12_HOLD_GPU_MS=0: on at 50 ms, as before (its most is then 50 ms)
bool overdue(Queue& q, int64_t now) {
    static const double most_ms = getenv("RX_D3D12_HOLD_GPU_MS") ? atof(getenv("RX_D3D12_HOLD_GPU_MS")) : 1000.0;
    const double held_ms = (now - q.parked_ns) / 1e6, since_ms = (now - std::max(q.parked_ns, gpu_wait_seen.load())) / 1e6;
    switch (mkwvk::hold_gpu::choose(gpu_waiters.load() > 0, held_ms, since_ms, 50.0, std::max(most_ms, 50.0))) {
    case mkwvk::hold_gpu::Choice::Wait: return false;
    case mkwvk::hold_gpu::Choice::Hold:
        if (q.held_at != q.parked_ns) {
            q.held_at = q.parked_ns;
            const int64_t n = ++held_for_gpu;
            if (n <= 8 || n % 50 == 0)
                logf("d3d12: queues stopped at a wait held on past 50 ms while a thread waits for the GPU: %lld times so far "
                     "(%lld of them made to go at %.0f ms)",
                     (long long)n, (long long)held_for_gpu_forced.load(), std::max(most_ms, 50.0));
        }
        return false;
    case mkwvk::hold_gpu::Choice::Force: break;
    }
    if (q.held_at == q.parked_ns) held_for_gpu_forced++;
    q.held_at = 0;
    return true;
}

// (replay_mu) the parked queues whose waits hold go on, and one overdue goes on past its wait
void settle() {
    for (bool progress = true; progress && parked_count > 0;) {
        progress = false;
        const int64_t now = host->now_ns();
        for (auto& [key, q] : queues) {
            if (!q.parked || q.pending.empty()) continue;
            const bool force = overdue(q, now);
            const int why = force_why;
            if (force) force_why = why_time;
            if (step(q, force)) progress = true;
            force_why = why;
        }
    }
}

// doc: docs/d3d12.md#6-sync
// (on unless RX_D3D12_SIGNAL_THREAD=0; HOS_AB at each signal) whether the CPU's signal leaves the replay it lets go on to the
// watcher
bool signal_thread() {
    static const bool on = env_int("RX_D3D12_SIGNAL_THREAD", 1) != 0;
    const bool ab = host && host->ab_value;
    return ab ? host->ab_value("RX_D3D12_SIGNAL_THREAD", on) != 0 : on;
}

// doc: docs/d3d12.md#6-sync
// (replay_mu) the replay a CPU signal left to the watcher (RX_D3D12_SIGNAL_THREAD), done now, before anything else the replay
// does: a submit, a present, a fence wait's drain or the next signal comes after it, in the order the game's threads made
// them. Then the registrations made since the signal are made, in the order they came: that replay looked textures and
// samplers up as they were registered at the signal, as when the signal's thread replayed it
void catch_up(bool watcher = false) {
    if (!signal_left) return;
    signal_left = false;
    if (!watcher) signals_caught++;
    if (parked_count > 0) settle();
    std::lock_guard<std::mutex> g(held_mu);
    for (const Held& h : held) {
        if (h.sampler) register_sampler(h.id, &h.p);
        else register_texture(h.id, &h.t, h.has_view ? &h.v : nullptr);
    }
    held.clear();
    holding = false;
}

// (replay_mu) every parked queue on, as the Vulkan back end's drain: those whose waits hold first; when all of them wait, the
// one with the oldest submit goes past its wait, and again, until none is parked (upto: none stopped in a submit up to that
// fence value)
void drain(uint64_t upto = UINT64_MAX) {
    catch_up();
    for (;;) {
        settle();
        Queue* oldest = nullptr;
        for (auto& [key, q] : queues)
            if (q.parked && !q.pending.empty() && (!oldest || q.pending.front().value < oldest->pending.front().value))
                oldest = &q;
        if (!oldest || oldest->pending.front().value > upto) return;
        run(*oldest, true);
    }
}

void apply(const Retire& r) {
    for (const Deferred& d : r.ops) {
        switch (d.kind) {
        case Deferred::write32: host->gpu_write(d.dst, &d.value, 4); break;
        case Deferred::add32: {
            uint64_t avail = 0;
            uint8_t* p = host->gpu_ptr && !copy_pools_on() ? host->gpu_ptr(d.dst, &avail) : nullptr;   // (a copy's too: written)
            if (p && avail >= 4 && ((uintptr_t)p & 3) == 0) {
                InterlockedAdd(reinterpret_cast<volatile LONG*>(p), (LONG)d.value);
            } else {
                const uint32_t v = read32(d.dst) + d.value;
                host->gpu_write(d.dst, &v, 4);
            }
            break;
        }
        case Deferred::write: host->gpu_write(d.dst, d.data, d.size); break;
        case Deferred::copy: copy_memory(d.dst, d.src, d.size); break;
        case Deferred::fill: fill_memory(d.dst, d.size, d.value); break;
        case Deferred::count:
            if (occ_count(d)) cbuf_retired_write(d.dst, 8);
            continue;   // (its size is no size)
        case Deferred::touch: memory_touch(d.dst, d.dst + d.size); break;
        case Deferred::texels: {
            uint64_t dst = 0, size = 0;
            texels_back(*r.texels[(size_t)d.src], &dst, &size);
            cbuf_retired_write(dst, size);
            continue;
        }
        }
        // (the draws recorded meanwhile read guest memory as it is: their lists' uniform copies over these bytes are made
        // again. Not a uniform update's: its overlay showed them its bytes since its op, until this write put them there)
        if (d.kind != Deferred::write)
            cbuf_retired_write(d.dst, d.kind == Deferred::write32 || d.kind == Deferred::add32 ? 4 : d.size);
    }
}

void retirer() {
    thread_named(L"retire");
    replay_thread_priority("retire");
    for (;;) {
        std::unique_ptr<Retire> r;
        {
            std::unique_lock<std::mutex> lk(retire_mu);
            retire_cv.wait(lk, [] { return !retire_q.empty() && retire_q.front()->ready; });
            r = std::move(retire_q.front());
            retire_q.pop_front();
        }
        gpu_wait(r->gpu);
        copy_pools_retired(r->gpu);   // (what shaders wrote, before the timeline's own writes and before the game hears of it)
        apply(*r);
        for (auto& f : r->after) f();
        {
            std::lock_guard<std::mutex> g(done_mu);
            completed.store(r->value);
        }
        done_cv.notify_all();
        copy_pools_idle();   // (off the draws' thread: up to 4 MB a present compared, about 0.4 ms)
    }
}

// The logical processors of the CPU's cores of the fastest kind (the highest EfficiencyClass: a hybrid CPU's performance cores;
// every core on a CPU of one kind) and of the others, in processor group 0, the one the game's threads start in (the Vulkan back
// end's fastest_kind_cpus, vk_replay.cpp, takes the calling thread's)
struct CoreKinds {
    uint64_t fastest = 0, slower = 0;
};
CoreKinds core_kinds() {
    static const CoreKinds k = [] {
        CoreKinds out;
        DWORD len = 0;
        GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
        if (!len) return out;
        std::vector<uint8_t> buf(len);
        auto* first = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)buf.data();
        if (!GetLogicalProcessorInformationEx(RelationProcessorCore, first, &len)) return out;
        const WORD group = 0;
        int best = -1;
        uint64_t all = 0;
        for (DWORD at = 0; at + sizeof(DWORD) * 2 <= len;) {
            const auto* e = (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(buf.data() + at);
            if (!e->Size) break;
            if (e->Relationship == RelationProcessorCore && e->Processor.GroupCount && e->Processor.GroupMask[0].Group == group) {
                const int cls = e->Processor.EfficiencyClass;
                const uint64_t m = (uint64_t)e->Processor.GroupMask[0].Mask;
                all |= m;
                if (cls > best) best = cls, out.fastest = m;
                else if (cls == best) out.fastest |= m;
            }
            at += e->Size;
        }
        out.slower = all & ~out.fastest;
        return out;
    }();
    return k;
}

std::atomic<bool> run_detail{false};
thread_local bool on_watcher = false;

// (replay_mu) Where translate_ahead read up to: the queue, the place of the next op it reads (its submit's value, the submit's
// recording, the offset in it) and the state the replay will have there. Read on from there while the replay is before it
struct Ahead {
    const Queue* q = nullptr;
    uint64_t value = 0;
    size_t at = 0, off = 0;
    State s;
    TargetFormats targets;   // (the draws' there)
    bool missed = false;     // (it went by a draw whose program was being translated, so its pipelines were not started)
    int64_t looked = 0;      // (work_clock: when it last read from the replay's own place)
};
std::unique_ptr<Ahead> ahead;   // (made at the first look: a State is 20 KB)

/// Whether a place in a queue's op stream (a submit's value, its recording, an offset) comes before another
bool before(uint64_t value, size_t at, size_t off, uint64_t value2, size_t at2, size_t off2) {
    return value != value2 ? value < value2 : at != at2 ? at < at2 : off < off2;
}

}  // namespace

bool pipes_ahead() {
    static const bool on = env_int("RX_D3D12_PIPES_AHEAD", 0) != 0;
    return on;
}

// doc: docs/d3d12.md#36-workers
// At a load whose targets hold no earlier picture, every draw waits for its program (d3d_draw.cpp may_leave_out), and each waited
// for its own in turn as the replay came to it: the save's first load with the program cache cold held one frame 15.9 s, 269
// waits for translations 12.1 s of it, with the workers' DXIL conversions one at a time. Read on here, the op stream's later
// draws' and dispatches' programs are started at the first wait, their front ends on this thread and their back halves queued
// in the order the replay wants them; the workers make them side by side while the replay waits for each in turn. The state is
// the replay's as it will be there (the bindings and fixed-function state, bind; the targets' formats): a program the op stream
// will not draw that way (a uniform update the look did not apply changed a texture's answer) is translated once more where the
// replay draws it, as before. A look stops after kAheadNs of this thread's time, and the next wait reads on from there. Near the
// memory limit it stops at kAheadNearLimit programs: the workers make one at a time there, and each one queued holds its IR.
// The pipelines were made each in its turn as well (RX_D3D12_PIPES_AHEAD): a Series S stood still for 90 s as Kokiri Forest loaded, 84
// of them waiting for 338 pipelines, 79 s of the driver's work with one worker of three at it (issue 36). Those of the programs that are
// translated are started here too, and a look that went by some that were not yet goes over the same ops again, kAgainNs later
void translate_ahead() {
    static const bool on = env_int("RX_D3D12_TRANSLATE_AHEAD", 1) != 0;
    if (!on || !replay_at.q || !replay_at.p) return;
    constexpr int64_t kAheadNs = 1'000'000'000;
    constexpr size_t kAheadNearLimit = 8;
    constexpr int64_t kAgainNs = 500'000'000;
    const bool pipes = pipes_ahead();
    const size_t most = memory_level() > 0 ? kAheadNearLimit : SIZE_MAX;
    Queue& q = *replay_at.q;
    const Pending& now = *replay_at.p;
    if (!ahead) ahead = std::make_unique<Ahead>();
    Ahead& a = *ahead;
    const int64_t t0 = work_clock();
    if (a.q != &q || !before(now.value, replay_at.at, replay_at.next, a.value, a.at, a.off) ||
        (pipes && a.missed && t0 - a.looked >= kAgainNs)) {   // (from here: the replay's)
        a.q = &q, a.value = now.value, a.at = replay_at.at, a.off = replay_at.next;
        a.s = q.s;
        target_formats(q.color, q.depth, &a.targets);
        a.missed = false, a.looked = t0;
    }
    int64_t ops = 0, wants = 0, begun = 0;
    std::unordered_set<const void*> making;
    bool stop = false;
    for (const Pending& p : q.pending) {
        if (p.value < a.value) continue;
        if (p.value > a.value) a.value = p.value, a.at = 0, a.off = 0;
        for (; a.at < p.handles.size(); a.at++, a.off = 0) {
            const uint8_t* rec = reinterpret_cast<const uint8_t*>((uintptr_t)p.handles[a.at]);
            if (!rec) continue;
            for (;;) {
                const nvn_op_hdr* h = reinterpret_cast<const nvn_op_hdr*>(rec + a.off);
                if (h->op == NOP_END || h->size < sizeof(nvn_op_hdr)) break;
                switch (h->op) {
                case NOP_SET_RT:
                    if (const auto* rt = payload<nvn_p_set_rt>(h)) target_formats_ahead(*rt, &a.targets);
                    break;
                case NOP_DRAW: case NOP_DRAW_IDX: case NOP_DRAW_MESH: case NOP_DRAW_INDIRECT:
                case NOP_DISPATCH: case NOP_DISPATCH_INDIRECT: {
                    AheadOp o;
                    if (h->op == NOP_DISPATCH || h->op == NOP_DISPATCH_INDIRECT) o.kind = AheadOp::kDispatch;
                    else if (h->op == NOP_DRAW_MESH) o.kind = AheadOp::kMesh;
                    else if (h->op == NOP_DRAW) {
                        const auto d = payload_or_zero<nvn_p_draw>(h);
                        o.draw.prim = d.prim, o.draw.count = d.count, o.draw.instances = d.instances;
                    } else if (h->op == NOP_DRAW_INDIRECT) {
                        const auto d = payload_or_zero<nvn_p_draw_indirect>(h);
                        o.draw.prim = d.prim, o.draw.count = 1, o.draw.indexed = d.indexed != 0, o.draw.itype = d.itype;
                    } else {
                        const auto d = payload_or_zero<nvn_p_draw_idx>(h);
                        o.draw.prim = d.prim, o.draw.count = d.count, o.draw.instances = d.instances;
                        o.draw.indexed = true, o.draw.itype = d.itype;
                    }
                    if (!a.s.has_prog || (o.kind != AheadOp::kDispatch && a.s.raster_discard)) break;
                    wants++;
                    if (const void* m = op_ahead(a.s, o, a.targets, pipes ? &begun : nullptr)) making.insert(m), a.missed = true;
                    stop = work_clock() - t0 >= kAheadNs || making.size() >= most;
                    break;
                }
                default:
                    bind(a.s, h);   // (the bindings and fixed-function state; what is not state, nothing)
                    break;
                }
                a.off += h->size;
                ops++;
                if (stop) break;
            }
            if (stop) break;
        }
        if (stop) break;
    }
    if (!ops) return;   // (nothing submitted since the look before: no look)
    const int64_t took = work_clock() - t0;
    work_add(kWorkAhead, took);
    work_add_n(kWorkAheadMaking, (int64_t)making.size(), 0, 0, 0);
    static int told = 0;
    if (told < 20 && (making.size() > 1 || begun > 1)) {
        told++;
        logf("d3d12: read on %lld ops past a wait: %lld draws and dispatches, %zu programs being translated, %lld pipelines begun "
             "(%.0f ms%s)", (long long)ops, (long long)wants, making.size(), (long long)begun, (double)took / 1e6, stop ? ", stopped there" : "");
    }
}

RunDetail::RunDetail() {
    if (!run_detail.load(std::memory_order_relaxed)) return;
    on = true, watcher = on_watcher;
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    cycles0 = c, tsc0 = __rdtsc();
    PROCESSOR_NUMBER pn{};
    GetCurrentProcessorNumberEx(&pn);   // (no call to the system: the processor's number is read in the thread)
    slow = pn.Group == 0 && pn.Number < 64 && ((core_kinds().slower >> pn.Number) & 1);
}
RunDetail::Took RunDetail::took() const {
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return {(int64_t)(c - cycles0), (int64_t)(__rdtsc() - tsc0)};
}
void run_detail_on() { run_detail.store(true); }

// doc: docs/d3d12.md#6-sync
// RX_D3D12_REPLAY_PRIORITY (experiment): 1, the watcher and the retire thread above normal priority, as the Vulkan back end's
// replay thread (vk_replay.cpp replay_thread_main); 2, that and kept to the cores of the fastest kind (a hybrid CPU's
// performance cores), the core the host keeps from the game's threads their ideal one (MkwVkHost.reserved_cpus); 0 (unset):
// the system's. Read at each thread's start
void replay_thread_priority(const char* what) {
    static const int level = env_int("RX_D3D12_REPLAY_PRIORITY", 0);
    if (level <= 0) return;
    const bool raised = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL) != 0;
    uint64_t kept = 0;
    if (level >= 2) {
        DWORD_PTR proc = 0, sys = 0;
        if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys)) proc = 0;
        const uint64_t fast = core_kinds().fastest & (uint64_t)proc;
        if (fast && core_kinds().slower && SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)fast)) {
            kept = fast;
            const uint64_t r = (host->reserved_cpus ? host->reserved_cpus() : 0) & fast;
            if (r) SetThreadIdealProcessor(GetCurrentThread(), (DWORD)__builtin_ctzll(r));
        }
    }
    if (kept)
        logf("d3d12: the %s thread runs %s normal priority, on logical processors %#llx (RX_D3D12_REPLAY_PRIORITY=%d)", what,
             raised ? "above" : "at", (unsigned long long)kept, level);
    else
        logf("d3d12: the %s thread runs %s normal priority (RX_D3D12_REPLAY_PRIORITY=%d)", what, raised ? "above" : "at", level);
}

namespace {

// The watcher: the replay a CPU signal left here (RX_D3D12_SIGNAL_THREAD) as soon as it is left, and every millisecond while a
// queue is parked, the queues stopped too long (settle, overdue)
void watcher() {
    thread_named(L"watcher");
    on_watcher = true;
    replay_thread_priority("watcher");
    std::unique_lock<std::mutex> lk(replay_mu);
    for (;;) {
        catch_up(true);
        if (parked_count <= 0) {
            watch_cv.wait(lk);
            continue;
        }
        watch_cv.wait_for(lk, std::chrono::milliseconds(1));
        if (!signal_left) settle();
    }
}

}  // namespace

void replay_start() {
    std::thread(retirer).detach();
    std::thread(watcher).detach();
    stall_start();
}

uint64_t push_value() { return pushed.fetch_add(1) + 1; }

void retire_add(uint64_t value, uint64_t gpu, std::function<void()> after) {
    auto r = std::make_unique<Retire>();
    r->value = value;
    r->gpu = gpu;
    r->ready = true;
    if (after) r->after.push_back(std::move(after));
    {
        std::lock_guard<std::mutex> g(retire_mu);
        retire_q.push_back(std::move(r));
    }
    retire_cv.notify_one();
}

void force_parked() {
    if (parked_count > 0) drain();
}

// doc: docs/d3d12.md#6-sync
// (the presenting thread, replay_mu held by lk) A present that comes while a queue is stopped at a wait is held until the
// stopped queues go on, RX_D3D12_HOLD_MS (50) at most, replay_mu let go meanwhile; then any still stopped go on past their waits.
// The game submits a frame's work behind a wait for an event it signals once the frame's data is all written (the scene buffer: its
// camera, its light grid), and presents before that signal about every other frame. Forced on at the present, that work was
// replayed without the data: the culling's camera at its default (0, 1.5, 3), nothing in the shadow maps, the frame dark. The
// Vulkan back end's held present (vk_replay.cpp). RX_D3D12_HOLD_MS=0: forced on at once, as before
void present_hold(std::unique_lock<std::mutex>& lk) {
    static const int hold_ms = getenv("RX_D3D12_HOLD_MS") ? std::max(0, atoi(getenv("RX_D3D12_HOLD_MS"))) : 50;
    static int64_t presents = 0;
    catch_up();
    if (++presents % 300 == 0) {
        logf("d3d12: waits for an event gone past without their signal: %lld at presents, %lld in fence waits that needed "
             "the stopped work, %lld stopped too long; queues held on past 50 ms while a thread waited for the GPU: %lld "
             "(%lld of them made to go at the bound)",
             (long long)forced_by[why_present].load(), (long long)forced_by[why_wait].load(),
             (long long)forced_by[why_time].load(), (long long)held_for_gpu.load(), (long long)held_for_gpu_forced.load());
        if (signals_left)
            logf("d3d12: CPU signals whose replay went to the watcher (RX_D3D12_SIGNAL_THREAD): %lld so far, %lld of them "
                 "replayed first by a thread of the game's",
                 (long long)signals_left, (long long)signals_caught);
    }
    if (parked_count > 0 && hold_ms > 0) {
        const auto t0 = std::chrono::steady_clock::now();
        bool went;
        {   // (the FPS counter's Breakdown: the game's main thread, whose signal the stopped queue waits for, as the Vulkan back
            // end's present after the CPU's signal)
            mkwvk::FpsWait main_wait(mkwvk::fps_stats::kWaitMain);
            went = unparked_cv.wait_for(lk, std::chrono::milliseconds(hold_ms), [] { return parked_count <= 0; });
        }
        const int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
        const int64_t n = ++held_presents;
        held_ns += ns;
        if (!went) held_forced++;
        if (n <= 4 || n % 600 == 0)
            logf("d3d12: presents held for a queue stopped at a wait: %lld so far, %.2f ms each on average, %lld of them past %d ms "
                 "(its queue then forced on)",
                 (long long)n, held_ns.load() / 1e6 / (double)n, (long long)held_forced.load(), hold_ms);
    }
    force_why = why_present;
    force_parked();
    force_why = why_time;
}
void present_anchor() { ts_anchor_ns = host->ticks() * 32; }
int64_t draws_skipped() { return skipped.load(); }
int64_t draws_recorded() { return draws.load(); }
int64_t dispatches_recorded() { return dispatched.load(); }
bool target_bound(const Target* t) {
    for (const auto& [id, q] : queues) {
        if (q.depth.t == t) return true;
        for (const Attachment& a : q.color)
            if (a.t == t) return true;
    }
    return false;
}

void submit(const uint64_t* handles, int n, uint64_t queue) {
    std::lock_guard<std::mutex> lk(replay_mu);
    catch_up();                 // (a CPU signal's replay left to the watcher: before this submit's, as the game made them)
    memory_collect_written();   // (what the CPU wrote before this submit: the textures its draws sample are uploaded again)
    Queue& q = queues[queue];
    auto r = std::make_unique<Retire>();
    r->value = push_value();
    Pending p;
    p.value = r->value;
    p.handles.assign(handles, handles + std::max(n, 0));
    p.retire = r.get();
    {
        std::lock_guard<std::mutex> g(retire_mu);
        retire_q.push_back(std::move(r));
    }
    {
        std::lock_guard<std::mutex> g(last_mu);
        last_values[queue] = p.value;
    }
    q.pending.push_back(std::move(p));
    const Waiting why("the replay of the game's submit");
    submit_waits.begin();
    if (q.pending.size() == 1) run(q, false);   // (a queue stopped at a wait keeps its later submits behind it)
    if (parked_count > 0) settle();       // (this submit's signals may be what another queue waits for)
    work_report();
}

int64_t work_clock() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void work_add(Work kind, int64_t ns, int64_t amount) {
    const bool in_place = pin_depth && !job_run_in_wait();   // (inside a run, not a job run in a wait: WorkTotals in_replay)
    std::lock_guard<std::mutex> g(work_mu);
    work.ns[kind] += ns, work.n[kind]++, work.amount[kind] += amount;
    work.longest[kind] = std::max(work.longest[kind], ns);
    work_sums.ns[kind] += ns, work_sums.n[kind]++, work_sums.amount[kind] += amount;
    if (in_place) work_sums.in_replay[kind] += ns;
}

void work_add_n(Work kind, int64_t n, int64_t ns, int64_t longest, int64_t amount) {
    const bool in_place = pin_depth && !job_run_in_wait();
    std::lock_guard<std::mutex> g(work_mu);
    work.ns[kind] += ns, work.n[kind] += n, work.amount[kind] += amount;
    work.longest[kind] = std::max(work.longest[kind], longest);
    work_sums.ns[kind] += ns, work_sums.n[kind] += n, work_sums.amount[kind] += amount;
    if (in_place) work_sums.in_replay[kind] += ns;
}

WorkTotals work_totals() {
    std::lock_guard<std::mutex> g(work_mu);
    return work_sums;
}

uint64_t fence_now() { return pushed.load(); }
uint64_t fence_of(uint64_t queue) {
    std::lock_guard<std::mutex> g(last_mu);   // (not replay_mu: last_values)
    const auto it = last_values.find(queue);
    return it != last_values.end() && it->second ? it->second : pushed.load();
}
uint64_t pushed_now() { return pushed.load(); }
uint64_t replayed_now() { return completed.load(); }

// doc: docs/d3d12.md#6-sync
// A thread of the game's waiting for a fence value. A queue stopped at a wait holds back the fence values after its stopped
// submit (one timeline, retired in order): a wait for one of them, one that needs the stopped work, makes the queues stopped in
// submits up to its fence go past their waits after 3 ms, as the Vulkan back end's (RX_VK_WAIT_HOLD_US). A wait that needs
// none of it just waits, counted in gpu_waiters (overdue holds the stopped queues meanwhile): the game's main thread waits for the
// frame before's last fence while the new frame's work is stopped for the signal it makes after that wait. Made to go there,
// that work was replayed before the game wrote its camera: the culling's camera at its default, the shadow maps empty, the
// frame dark
int wait_for(uint64_t fence, uint64_t timeout_ns) {
    if (fence == 0 || completed.load() >= fence) return 1;
    if (!timeout_ns) return 0;
    using clock = std::chrono::steady_clock;
    const auto start = clock::now();
    uint64_t forced_at = 0;
    struct Waiter {   // (in gpu_waiters while its fence needs none of the stopped work and it is not a poll)
        bool in = false;
        void set(bool v) {
            if (v == in) return;
            in = v;
            if (v) {
                gpu_waiters++;
            } else {
                gpu_wait_seen = host->now_ns();
                gpu_waiters--;
            }
        }
        ~Waiter() { set(false); }
    } waiter;
    // (the FPS counter's Breakdown, as the Vulkan back end's wait: the GPU's when this fence's work was replayed as it began,
    // the renderer's (behind) when it is stopped at a wait; the stopped work replayed in here is the renderer's time)
    mkwvk::FpsFenceWait fence_kind(stopped_min.load() > fence);
    mkwvk::FpsRender render;
    std::unique_lock<std::mutex> lk(done_mu);
    for (;;) {
        if (completed.load() >= fence) return 1;
        const uint64_t waited = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - start).count();
        if (waited >= timeout_ns) return 0;
        const bool needs = stopped_min.load() <= fence;
        waiter.set(!needs && timeout_ns > 1'000'000);
        if (needs && waited - forced_at >= 3'000'000) {
            lk.unlock();
            {
                std::lock_guard<std::mutex> g(replay_mu);
                force_why = why_wait;
                drain(fence);
                force_why = why_time;
            }
            forced_at = waited;
            lk.lock();
            continue;
        }
        mkwvk::FpsWait fw(mkwvk::fps_gpu_wait_kind());
        done_cv.wait_for(lk, std::chrono::nanoseconds(std::min<uint64_t>(timeout_ns - waited, 1'000'000)));
    }
}

void finish() { wait_for(pushed.load(), UINT64_MAX); }

// doc: docs/d3d12.md#6-sync
// The game's CPU signals an event: the queues stopped at a wait for it go on. That replay is left to the watcher (unless
// RX_D3D12_SIGNAL_THREAD=0), and the signal's thread goes on at once (the game's main thread replayed a frame's main pass here,
// 7.4 ms a frame in the market); the registrations made meanwhile wait for it (catch_up)
void event_signal(uint64_t gpu, uint32_t value) {
    std::lock_guard<std::mutex> lk(replay_mu);
    catch_up();            // (an earlier signal's replay first)
    events[gpu] = value;   // (the host wrote the memory already)
    if (parked_count <= 0) return;
    if (!signal_thread()) return settle();
    signal_left = true;
    signals_left++;
    {
        std::lock_guard<std::mutex> g(held_mu);
        holding = true;
    }
    watch_cv.notify_all();
}

// doc: docs/d3d12.md#6-sync
// The game's texture and sampler registrations: made at once, or, while a CPU signal's replay is left to the watcher
// (RX_D3D12_SIGNAL_THREAD), kept until it is done (catch_up). A kept one is copied now, checked as register_texture checks it
void texture_registration(int id, const nvn_tex* t, const nvn_view* v) {
    std::lock_guard<std::mutex> g(held_mu);
    if (!holding) return register_texture(id, t, v);
    if (!(t = (const nvn_tex*)descriptor_ok(t, sizeof(nvn_tex)))) return;
    v = (const nvn_view*)descriptor_ok(v, sizeof(nvn_view));   // (a bad view only loses the view)
    Held h{};
    h.id = id, h.t = *t, h.has_view = v != nullptr;
    if (v) h.v = *v;
    held.push_back(h);
}
void sampler_registration(int id, const nvn_samp_par* p) {
    std::lock_guard<std::mutex> g(held_mu);
    if (!holding) return register_sampler(id, p);
    if (!(p = (const nvn_samp_par*)descriptor_ok(p, sizeof(nvn_samp_par)))) return;
    Held h{};
    h.id = id, h.sampler = true, h.p = *p;
    held.push_back(h);
}

}  // namespace d3d
