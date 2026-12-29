// (longshot) The game's texture and sampler registrations, and the NVN driver's constant banks c0 and c2 as a program reads
// them: the Vulkan back end's gpu/vk/vk_bank.cpp for the Direct3D 12 back end (docs/d3d12.md, M2), with the same layouts. Its
// comments there say where each layout comes from (measured on TOTK by the MIT-licensed reference layer; NVN2 compute's packed c0
// found from MKW's programs; the storage buffer tables of the task and mesh stages from the game's).
#include "d3d_internal.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <unordered_map>

namespace d3d {
namespace {

struct TexReg {
    nvn_tex t{};
    nvn_view v{};
    bool has_view = false, ok = false;
};
struct SampReg {
    nvn_samp_par p{};
    bool ok = false;
};
std::mutex reg_mu;
std::vector<TexReg> tex_regs;
std::vector<SampReg> samp_regs;
std::atomic<uint64_t> reg_gen{1};    // (bumped by every texture registration: what a handle resolves to may have changed)
std::atomic<uint64_t> samp_gen{1};   // (bumped when a sampler registration's contents change)
// (and a version an id, bumped (reg_mu) by each registration of it: a thread's copies of what ids resolve to are checked against
// theirs, so a lookup takes no lock while its id stays as it was; gpu/vk/vk_bank.cpp's slot_versions)
constexpr int kTexIds = 1 << 20, kSampIds = 1 << 12;
std::unique_ptr<std::atomic<uint32_t>[]> tex_versions{new std::atomic<uint32_t>[kTexIds]()};
std::unique_ptr<std::atomic<uint32_t>[]> samp_versions{new std::atomic<uint32_t>[kSampIds]()};

// NVN2 compute's c0: the workgroup counts at 0, its push constants (+0xa9: their size in words, the area rounded to 16 bytes),
// then the uniform buffer table, the storage buffer table, texture handles and image handles, as many slots of each as the
// control section says (+0xb1, +0xb2, +0xb3, +0xb6)
struct CsLayout {
    uint32_t ubo = 0, ssbo = 0, tex = 0, img = 0, push = 0;
    uint32_t ubo_at() const { return 0x10 + push; }
    uint32_t ssbo_at() const { return ubo_at() + 16 * ubo; }
    uint32_t tex_at() const { return ssbo_at() + 16 * ssbo; }
    uint32_t img_at() const { return tex_at() + 8 * tex; }
    uint32_t end() const { return img_at() + 8 * img; }
};
CsLayout cs_layout_of(const uint8_t* c) {   // (c: the control section from +0x58)
    CsLayout l;
    l.ubo = c[0xb1 - 0x58], l.ssbo = c[0xb2 - 0x58], l.tex = c[0xb3 - 0x58], l.img = c[0xb6 - 0x58];
    l.push = ((uint32_t)c[0xa9 - 0x58] * 4 + 15) & ~15u;
    return l;
}
// (d3d_shader.cpp prepare_program: a compute program of the shader list is translated with nothing bound, so its layout comes
// from its own control section, as play's from the bound program's. Translated with no layout, one would be kept with the
// right key and the wrong storage buffers: gpu/vk/vk_bank.cpp seed_cs_control)
thread_local const uint8_t* cs_assumed = nullptr;
CsLayout cs_layout(const State& s) {
    if (cs_assumed) return cs_layout_of(cs_assumed + 0x58);   // (before the thread's last program's: the blank state's serial is 0)
    // (a thread's last program's: a compute bank asks for each of its words, and the lock for each was 1 % of the replay's time)
    thread_local uint64_t last_serial = 0;
    thread_local CsLayout last;
    thread_local bool have_last = false;
    if (have_last && last_serial == s.prog.serial) return last;
    static std::mutex mu;
    static std::unordered_map<uint64_t, CsLayout> by_serial;
    std::lock_guard<std::mutex> lk(mu);
    if (auto it = by_serial.find(s.prog.serial); it != by_serial.end()) {
        last_serial = s.prog.serial, last = it->second, have_last = true;
        return it->second;
    }
    CsLayout l;
    for (uint32_t i = 0; i < s.prog.nstage && i < 6; i++) {
        uint8_t c[0x60];
        uint32_t magic = 0;
        uint16_t st = 0;
        if (!s.prog.sd[i].control || !host->gpu_read(s.prog.sd[i].control + 0x58, c, sizeof c)) continue;
        host->gpu_read(s.prog.sd[i].control, &magic, 4);
        host->gpu_read(s.prog.sd[i].control + 0x56, &st, 2);
        if (magic != 0x98761234 || st != 5) continue;
        l = cs_layout_of(c);
        break;
    }
    if (by_serial.size() > 4096) by_serial.clear();
    by_serial[s.prog.serial] = l;
    last_serial = s.prog.serial, last = l, have_last = true;
    return l;
}

// What task, mesh and compute programs read through pointers: the words of their small storage buffers that are GPU addresses
// outside every binding, gathered into up to three regions (vk_bank.cpp pointer_table, whose comments say why). c0 from 0x880
// gives them to the programs as a table of storage buffers (Eden's AddGlobalTables)
struct PointerEntry {
    uint64_t addr, size;
};
constexpr uint32_t kPointerTable = 0x880, kPointerEntries = 3;
constexpr uint64_t kMaxStorageRange = 512ull << 20;   // (a raw view's reach: 2^27 words)
const PointerEntry* pointer_table(const State& s, int stage) {
    thread_local PointerEntry e[kPointerEntries];
    thread_local uint64_t for_gen = ~0ull;
    thread_local const State* for_state = nullptr;
    thread_local int for_stage = -1;
    if (for_gen == s.bind_gen && for_state == &s && for_stage == stage) return e;
    for_gen = s.bind_gen, for_state = &s, for_stage = stage;
    std::memset(e, 0, sizeof e);
    uint64_t found[32];
    uint32_t n = 0;
    const auto bound = [&](uint64_t v) {
        for (const nvn_p_bind_buf& b : s.ssbo[stage])
            if (b.addr && v >= b.addr && v < b.addr + b.size) return true;
        return false;
    };
    for (const nvn_p_bind_buf& b : s.ssbo[stage]) {
        if (!b.addr || !b.size || b.size > 0x100) continue;
        uint64_t w[32]{};
        const uint32_t words = (uint32_t)std::min<uint64_t>(b.size / 8, 32);
        if (!host->gpu_read(b.addr, w, (uint64_t)words * 8)) continue;
        for (uint32_t i = 0; i < words && n < 32; i++) {
            const uint64_t v = w[i];
            if ((v & 3) || v < (1ull << 32) || v >= (1ull << 40) || !host->gpu_guest(v) || bound(v)) continue;
            bool have = false;
            for (uint32_t k = 0; k < n; k++) have |= found[k] == v;
            if (!have) found[n++] = v;
        }
    }
    std::sort(found, found + n);
    uint32_t regions = 0;
    if (stage == 5 || stage == 6 || stage == 7) {   // (compute, task and mesh: whole pools)
        for (uint32_t i = 0; i < n && regions < kPointerEntries; i++) {
            const uint64_t lo = pool_start(found[i]), hi = pool_end(found[i]);
            if (!hi || hi <= lo) continue;
            bool have = false;
            for (uint32_t k = 0; k < regions; k++) have |= e[k].addr == lo;
            if (have) continue;
            e[regions++] = {lo, std::min<uint64_t>(hi - lo, kMaxStorageRange)};
        }
        return e;
    }
    for (uint32_t i = 0; i < n && regions < kPointerEntries; regions++) {
        const uint64_t first = found[i], end = pool_end(first);
        if (!end) {
            i++, regions--;
            continue;
        }
        while (i + 1 < n && found[i + 1] < end && found[i + 1] - first < (64ull << 20)) i++;
        e[regions] = {first, std::min<uint64_t>(found[i] + (1ull << 20), end) - first};
        i++;
    }
    return e;
}

// (the storage buffer tables: 0x110 + 0x100 a hardware stage; NVN2's task and mesh stages at 0x670 and 0x770)
constexpr uint32_t kSsboTable[kNvnStages] = {0x110, 0x510, 0x410, 0x210, 0x310, 0, 0x670, 0x770};

}  // namespace

const void* descriptor_ok(const void* p, size_t n) {
    if (!p) return nullptr;
    const uintptr_t q = (uintptr_t)p, base = (uintptr_t)host->guest_base();
    if (q >= base && q + n <= base + host->guest_size()) return p;
    // (the host's own copies, made before the renderer started: a host pointer, never a GPU address)
    MEMORY_BASIC_INFORMATION mi{};
    if (VirtualQuery(p, &mi, sizeof mi) == sizeof mi && mi.State == MEM_COMMIT &&
        (mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY)) && !(mi.Protect & PAGE_GUARD) &&
        q + n <= (uintptr_t)mi.BaseAddress + mi.RegionSize)
        return p;
    static int logged;
    if (logged++ < 8) logf("d3d12: a descriptor outside guest memory: refused");
    return nullptr;
}

void register_texture(int id, const nvn_tex* t, const nvn_view* v) {
    if (id < 0 || id >= kTexIds || !(t = (const nvn_tex*)descriptor_ok(t, sizeof(nvn_tex)))) return;
    v = (const nvn_view*)descriptor_ok(v, sizeof(nvn_view));   // (a bad view only loses the view)
    std::lock_guard<std::mutex> lk(reg_mu);
    if ((size_t)id >= tex_regs.size()) tex_regs.resize((size_t)id + 1024);
    TexReg& r = tex_regs[id];
    r.t = *t;
    r.has_view = v != nullptr;
    r.v = v ? *v : nvn_view{};
    r.ok = true;
    tex_versions[id].fetch_add(1, std::memory_order_release);
    reg_gen++;
}
void register_sampler(int id, const nvn_samp_par* p) {
    if (id < 0 || id >= kSampIds || !(p = (const nvn_samp_par*)descriptor_ok(p, sizeof(nvn_samp_par)))) return;
    std::lock_guard<std::mutex> lk(reg_mu);
    if ((size_t)id >= samp_regs.size()) samp_regs.resize((size_t)id + 256);
    const bool same = samp_regs[id].ok && !std::memcmp(&samp_regs[id].p, p, sizeof *p);
    samp_regs[id].p = *p;
    samp_regs[id].ok = true;
    if (!same) samp_versions[id].fetch_add(1, std::memory_order_release), samp_gen++;
}

bool lookups_locked() {
    static const bool on = [] {
        const bool v = env_on("RX_D3D12_LOCKED_LOOKUPS");
        if (v) logf("d3d12: RX_D3D12_LOCKED_LOOKUPS: each texture, sampler and pool lookup takes its lock");
        return v;
    }();
    return on;
}

// doc: docs/d3d12.md#42-what-a-draw-looks-up
/// A texture id's registration: a thread's copy of it while the id's version stays (a draw looks up each texture it binds, and
/// reg_mu taken for each was about 6 % of the replay thread's time in Zora's River). A miss takes the lock and copies the
/// registration with the version it had then. RX_D3D12_LOCKED_LOOKUPS=1: each lookup under the lock, as before
bool texture_of(int id, nvn_tex* t, nvn_view* v, bool* has_view) {
    if (id < 0 || id >= kTexIds) return false;
    struct Seen {
        int id = -1;
        uint32_t version = 0;
        TexReg r;
    };
    constexpr int kSeen = 4096;   // (direct-mapped by id)
    thread_local std::unique_ptr<Seen[]> seen;
    if (!seen) seen.reset(new Seen[kSeen]);
    Seen& e = seen[id & (kSeen - 1)];
    if (e.id != id || e.version != tex_versions[id].load(std::memory_order_acquire) || lookups_locked()) {
        std::lock_guard<std::mutex> lk(reg_mu);
        e.id = id;
        e.version = tex_versions[id].load(std::memory_order_relaxed);   // (with the copy: a registration bumps it under reg_mu)
        e.r = (size_t)id < tex_regs.size() ? tex_regs[id] : TexReg{};
    }
    if (!e.r.ok) return false;
    *t = e.r.t, *v = e.r.v, *has_view = e.r.has_view;
    return true;
}
/// A sampler id's registration: the same, a thread's copy of every id's (an id never registered is version 0, no sampler)
bool sampler_of(int id, nvn_samp_par* p) {
    if (id < 0 || id >= kSampIds) return false;
    struct Seen {
        uint32_t version = 0;
        SampReg r;
    };
    thread_local std::unique_ptr<Seen[]> seen;
    if (!seen) seen.reset(new Seen[kSampIds]);
    Seen& e = seen[id];
    if (e.version != samp_versions[id].load(std::memory_order_acquire) || lookups_locked()) {
        std::lock_guard<std::mutex> lk(reg_mu);
        e.version = samp_versions[id].load(std::memory_order_relaxed);
        e.r = (size_t)id < samp_regs.size() ? samp_regs[id] : SampReg{};
    }
    if (!e.r.ok) return false;
    *p = e.r.p;
    return true;
}
uint64_t registrations_generation() { return reg_gen.load(); }
/// A texture id's registrations so far (0: never registered), as texture_of compares its copy's: what a memo of what the id
/// answers keeps beside it (RX_D3D12_MEMOS)
uint32_t texture_version(int id) {
    return id >= 0 && id < kTexIds ? tex_versions[id].load(std::memory_order_acquire) : 0;
}
uint64_t sampler_generation() { return samp_gen.load(); }

uint32_t compute_ssbo_table(const State& s, uint32_t* count, uint32_t* layout_end) {
    const CsLayout l = cs_layout(s);
    if (count) *count = l.ssbo;
    if (layout_end) *layout_end = l.end();
    return l.ssbo_at();
}

void cs_slot_counts(const State& s, uint32_t* tex, uint32_t* img) {
    const CsLayout l = cs_layout(s);
    *tex = l.tex, *img = l.img;
}

void cs_layout_assume(const uint8_t* control) { cs_assumed = control; }

bool cs_assumed_buffer_word(uint32_t offset) {
    if (!cs_assumed || (offset & 15)) return false;
    const CsLayout l = cs_layout_of(cs_assumed + 0x58);
    const auto in = [offset](uint32_t at, uint32_t n) { return offset >= at && offset < at + 16 * std::min(n, 16u); };
    return in(l.ubo_at(), l.ubo) || in(l.ssbo_at(), l.ssbo);
}

uint32_t driver_bank_word(const State& s, int bank, int stage, uint32_t offset) {
    if (stage < 0 || stage >= kNvnStages || offset + 4 > kBankBytes || (offset & 3)) return 0;
    auto lo = [](uint64_t v) { return (uint32_t)v; };
    auto hi = [](uint64_t v) { return (uint32_t)(v >> 32); };
    if (bank == 2) {   // (handles' low words, 8 bytes a slot)
        if (offset & 7) return 0;
        if (offset >= 0x568 && offset < 0x568 + 8 * 128) return lo(s.samp[stage][(offset - 0x568) / 8]);
        if (offset >= 0x168 && offset < 0x168 + 8 * 128) return lo(s.tex[stage][(offset - 0x168) / 8]);
        if (offset >= 0x120 && offset < 0x120 + 8 * 9) return lo(s.img[stage][(offset - 0x120) / 8]);
        if (offset >= 0x20 && offset < 0x20 + 8 * 32) return lo(s.tex[stage][(offset - 0x20) / 8]);
        return 0;
    }
    if (bank != 0) return 0;
    auto entry = [&](const nvn_p_bind_buf& e, uint32_t in) -> uint32_t {
        return in == 0 ? lo(e.addr) : in == 4 ? hi(e.addr) : in == 8 ? (uint32_t)e.size : 0;
    };
    if (stage == 5) {
        const CsLayout l = cs_layout(s);
        if (offset < 0x10) return offset < sizeof s.grid ? s.grid[offset / 4] : 0;
        if (offset < l.ubo_at()) {   // (the push area)
            uint32_t v = 0;
            if (offset - 0x10 + 4 <= s.cs_push_n) std::memcpy(&v, s.cs_push + (offset - 0x10), 4);
            return v;
        }
        if (offset < l.ssbo_at())
            return (offset - l.ubo_at()) / 16 < 16 ? entry(s.ubo[5][(offset - l.ubo_at()) / 16], (offset - l.ubo_at()) % 16) : 0;
        if (offset < l.tex_at())
            return (offset - l.ssbo_at()) / 16 < 16 ? entry(s.ssbo[5][(offset - l.ssbo_at()) / 16], (offset - l.ssbo_at()) % 16) : 0;
        if (offset < l.img_at()) return (offset & 7) ? 0 : lo(s.tex[5][std::min<uint32_t>((offset - l.tex_at()) / 8, 127)]);
        if (offset < l.end()) return (offset & 7) ? 0 : lo(s.img[5][std::min<uint32_t>((offset - l.img_at()) / 8, 31)]);
        if (l.end() <= kPointerTable && offset >= kPointerTable && offset < kPointerTable + 16 * kPointerEntries) {
            const PointerEntry& e = pointer_table(s, 5)[(offset - kPointerTable) / 16];
            const uint32_t in = (offset - kPointerTable) % 16;
            return in == 0 ? lo(e.addr) : in == 4 ? hi(e.addr) : in == 8 ? (uint32_t)e.size : 0;
        }
        return 0;
    }
    const uint32_t base = kSsboTable[stage];
    if (base && offset >= base && offset < base + 16 * 16) return entry(s.ssbo[stage][(offset - base) / 16], (offset - base) % 16);
    if ((stage == 6 || stage == 7) && offset >= kPointerTable && offset < kPointerTable + 16 * kPointerEntries) {
        const PointerEntry& e = pointer_table(s, stage)[(offset - kPointerTable) / 16];
        const uint32_t in = (offset - kPointerTable) % 16;
        return in == 0 ? lo(e.addr) : in == 4 ? hi(e.addr) : in == 8 ? (uint32_t)e.size : 0;
    }
    if (stage == 0 && offset == 0x610) return std::bit_cast<uint32_t>(2047.9375f);
    return 0;
}

void driver_bank_fill(const State& s, int bank, int stage, uint8_t* d, uint32_t n) {
    for (uint32_t off = 0; off + 4 <= n; off += 4) {
        const uint32_t w = driver_bank_word(s, bank, stage, off);
        std::memcpy(d + off, &w, 4);
    }
    if (n & 3) std::memset(d + (n & ~3u), 0, n & 3);
}

}  // namespace d3d
