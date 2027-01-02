"""RX_VK_TEX_DESC_MEMO (gpu/vk/tex_desc_memo.h): per-thread 2-way sampled texture descriptor memo; no GPU or game data.

Cuts real driver_bank_word from gpu/vk/vk_bank.cpp and real handle_of from gpu/vk/vk_draw.cpp, compiles
gpu/vk/tex_desc_memo.h verbatim against stub runtime types, checks c2_handle_of equivalence across arrays and
has_secondary, zero/dummy handles, dynamic gpu_written flips, tex_epoch touch + eviction sync, generation
invalidations, a 3,000-op randomized A/B trace against a slow oracle, source wiring, and 6 broken variants.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
MUST_FAIL = (
    "ignore_view_type",
    "ignore_depth",
    "skip_reg_sync",
    "skip_destroy_sync",
    "skip_samp_sync",
    "skip_touch",
    "ignore_still_resolved",
    "ignore_ssbo_stamp",
    "broken_c2_handle",
)

VK_STATE_STUB = r"""#pragma once
#include <cstdint>
namespace mkwvk {
constexpr int kNvnStages = 8;
struct nvn_p_bind_buf { uint64_t addr = 0; uint64_t size = 0; };
struct NvnState {
    nvn_p_bind_buf ubo[kNvnStages][16]{};
    nvn_p_bind_buf ssbo[kNvnStages][16]{};
    uint64_t tex[kNvnStages][128]{};
    uint64_t samp[kNvnStages][128]{};
    uint64_t img[kNvnStages][32]{};
    uint32_t grid[4]{};
    uint8_t cs_push[256]{};
    uint32_t cs_push_n = 0;
};
}
"""

VK_INTERNAL_STUB = r"""#pragma once
#include <bit>
#include <cstdint>
using VkSampler = uint64_t;
using VkImageView = uint64_t;
using VkBuffer = uint64_t;
using VkDeviceAddress = uint64_t;
constexpr uint64_t VK_NULL_HANDLE = 0;
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0, size = 0;
    VkDeviceAddress address = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
enum VkImageViewType {
    VK_IMAGE_VIEW_TYPE_1D = 0,
    VK_IMAGE_VIEW_TYPE_2D = 1,
    VK_IMAGE_VIEW_TYPE_3D = 2,
    VK_IMAGE_VIEW_TYPE_CUBE = 3,
    VK_IMAGE_VIEW_TYPE_1D_ARRAY = 4,
    VK_IMAGE_VIEW_TYPE_2D_ARRAY = 5,
    VK_IMAGE_VIEW_TYPE_CUBE_ARRAY = 6,
};
enum VkImageLayout {
    VK_IMAGE_LAYOUT_GENERAL = 1,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4,
};
struct VkDescriptorImageInfo {
    VkSampler sampler;
    VkImageView imageView;
    VkImageLayout imageLayout;
};
"""

VK_SHADER_STUB = r"""#pragma once
#include <cstdint>
#include "vk_state.h"

namespace Shader {
struct TextureDescriptor {
    uint32_t handle_program = ~0U;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t size_shift = 2;
    bool has_secondary = false;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_shift_left = 0;
    bool is_depth = false;
    uint32_t count = 1;
    bool shift_single_word = false;
};
} // namespace Shader

namespace mkwvk {
struct Stage {
    int nvn_stage = 0;
};
} // namespace mkwvk
"""

VK_TEXTURE_STUB = r"""#pragma once
#include <cstdint>
namespace mkwvk {
struct Texture {
    uint32_t id = 0;
    bool gpu_written = false;
    bool depth = false;
    uint32_t levels = 1;
    uint32_t touched_epoch = 0;
};
} // namespace mkwvk
"""

HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "vk_state.h"
#include "vk_internal.h"
#include "vk_shader.h"
#include "vk_texture.h"

namespace mkwvk {

struct PointerEntry { uint64_t addr, size; };
static PointerEntry g_ptrs[16]{};
const PointerEntry* pointer_table(const NvnState&, int) { return g_ptrs; }
constexpr uint32_t kPointerTable = 0x900;
constexpr uint32_t kPointerEntries = 8;
struct CsLayout {
    uint32_t ubo_at() const { return 0x80; }
    uint32_t ssbo_at() const { return 0x180; }
    uint32_t tex_at() const { return 0x280; }
    uint32_t img_at() const { return 0x680; }
    uint32_t end() const { return 0x780; }
};
CsLayout cs_layout(const NvnState&) { return {}; }

#include "real_bank.inc"

uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset) {
    if (index == 2) return driver_bank_word(s, 2, st.nvn_stage, offset);
    if (index >= 3) return (uint32_t)(s.ubo[st.nvn_stage][index - 3].addr & 0xFFFFFFFFu);
    return 0;
}
uint32_t stage_handle(const NvnState&, const Stage&, uint32_t, uint32_t) { return 0; }

#include "real_handle_of.inc"

} // namespace mkwvk

#include "tex_desc_memo.h"

namespace mkwvk {

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL(%d): %s\n", __LINE__, #cond); g_fail++; } } while (0)

static uint64_t g_reg_gen = 1;
static uint64_t g_destroy_gen = 1;
static uint64_t g_samp_gen = 1;
static uint32_t g_tex_epoch = 1;
static uint32_t g_slot_vers[256]{};
static Texture g_textures[256]{};
static int g_slot_tex_idx[256]{};
static int g_touch_evict_at = 0;
static int g_memo_touch_calls = 0;
static uint32_t g_gone_log[256]{};
static uint64_t g_tex_view_gen[256]{};

static void bump_destroy_gen(uint32_t gone_tex_id) {
    g_destroy_gen++;
    g_gone_log[g_destroy_gen & 255u] = gone_tex_id;
    if (gone_tex_id < 256u) g_tex_view_gen[gone_tex_id]++;
}

static bool fake_still_resolved(uint32_t id, uint64_t since, uint64_t now) {
    if (!id || now - since >= 128u) return false;
    for (uint64_t g = since + 1; g <= now; g++) {
        if (g_gone_log[g & 255u] == id) return false;
    }
    return true;
}

static uint32_t fake_slot_ver(int slot) {
    return (slot >= 0 && slot < 256) ? g_slot_vers[slot] : 1;
}

static VkSampler fake_sampler_for(int id, bool is_depth, bool one_level) {
    return (VkSampler)(0xA0000000ull + (uint64_t)g_samp_gen * 10000ull + (uint64_t)(id & 0xFFF) * 4ull +
                       (is_depth ? 2ull : 0ull) + (one_level ? 1ull : 0ull));
}

static VkSampler zero_sampler_cb(bool is_depth) {
    return fake_sampler_for(0, is_depth, false);
}

static void touch_cb(tex_desc_memo::State& st, tex_desc_memo::Entry& e, uint32_t build_epoch, bool defer_ok) {
    (void)defer_ok;
    g_memo_touch_calls++;
    e.tex->touched_epoch = build_epoch;
    if (g_touch_evict_at > 0 && --g_touch_evict_at == 0) {
        bump_destroy_gen(e.tex_id);
        e.destroy_gen = g_destroy_gen;
        (void)st;
    }
    e.tex_epoch = build_epoch;
}

struct OracleOut {
    VkDescriptorImageInfo img;
    bool has_sampled;
    Texture* sampled;
    bool has_depth;
    Texture* depth_tex;
    uint64_t fp_word;
    bool fp_dummy;
};

static OracleOut oracle_resolve(uint32_t handle, VkImageViewType vt, bool is_depth, VkImageView dummy_view) {
    OracleOut o{};
    const uint32_t slot = handle & 0xFFFFFu;
    o.fp_word = ((uint64_t)fake_slot_ver((int)slot) << 20) | slot;
    o.fp_dummy = (handle == 0);
    Texture* tex = nullptr;
    VkImageView raw_view = VK_NULL_HANDLE;
    if (handle != 0 && slot < 256 && g_slot_tex_idx[slot] > 0) {
        tex = &g_textures[g_slot_tex_idx[slot]];
        tex->touched_epoch = g_tex_epoch;
        raw_view = (VkImageView)(0xB0000000ull + (uint64_t)tex->id * 100ull + (uint64_t)vt * 10ull +
                                 (tex->id < 256u ? g_tex_view_gen[tex->id] : 0ull));
    }
    const bool depth_img = raw_view && tex && tex->depth;
    if (raw_view && tex && tex->gpu_written) o.has_sampled = true, o.sampled = tex;
    if (depth_img) o.has_depth = true, o.depth_tex = tex;
    const VkImageView view = raw_view ? raw_view : dummy_view;
    const VkSampler samp = fake_sampler_for((int)(handle >> 20), is_depth, tex && tex->levels <= 1);
    o.img = {samp, view, depth_img ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
    return o;
}

static uint32_t xorshift(uint32_t& rng) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

} // namespace mkwvk

int main() {
    using namespace mkwvk;
    auto memo = std::make_unique<tex_desc_memo::State>();
    std::memset(memo.get(), 0, sizeof(*memo));

    for (int i = 0; i < 256; i++) {
        g_slot_vers[i] = 1;
        g_slot_tex_idx[i] = (i % 8 == 0) ? 0 : i; // multiples of 8 simulate unregistered/missing slots
        g_textures[i].id = (uint32_t)i;
        g_textures[i].gpu_written = (i % 3 == 0);
        g_textures[i].depth = (i % 5 == 0);
        g_textures[i].levels = (i % 2 == 0) ? 1 : 4;
    }

    // 1. Check c2_handle_of == real handle_of AND c0_ssbo_read == real driver_bank_word(s, 0, ns, off)
    NvnState s{};
    for (int st = 0; st < kNvnStages; st++) {
        for (int i = 0; i < 128; i++) {
            s.tex[st][i] = 0x100 + st * 300 + i;
            s.samp[st][i] = 0x10 + ((st + i) & 15);
        }
        for (int i = 0; i < 32; i++) s.img[st][i] = 0x200 + i;
        for (int i = 0; i < 16; i++) {
            s.ssbo[st][i].addr = 0x8000000000ull + ((uint64_t)st << 24) + (uint64_t)i * 0x1000u;
            s.ssbo[st][i].size = 0x400u + (uint64_t)i * 64u;
        }
    }
    Shader::TextureDescriptor d_single{~0U, 2, 0x20, 3, false, 2, 0, 0, 0, false, 4};
    Shader::TextureDescriptor d_sec{~0U, 2, 0x168, 3, true, 2, 0x568, 0, 20, true, 4};
    for (int ns = 0; ns < kNvnStages; ns++) {
        Stage st{ns};
        CHECK(tex_desc_memo::c2_can_read(ns, d_single));
        CHECK(tex_desc_memo::c2_can_read(ns, d_sec));
        for (uint32_t k = 0; k < 4; k++) {
            CHECK(tex_desc_memo::c2_handle_of(s, ns, d_single, k) == handle_of(s, st, d_single, k));
            CHECK(tex_desc_memo::c2_handle_of(s, ns, d_sec, k) == handle_of(s, st, d_sec, k));
            // (one word the program shifts itself; a tracker's guessed shift of one word is not applied)
            Shader::TextureDescriptor d_shift = d_single;
            d_shift.shift_left = 1 + (uint32_t)(k % 4);
            CHECK(tex_desc_memo::c2_handle_of(s, ns, d_shift, k) == handle_of(s, st, d_shift, k));
            d_shift.shift_single_word = true;
            CHECK(tex_desc_memo::c2_handle_of(s, ns, d_shift, k) == handle_of(s, st, d_shift, k));
            CHECK(tex_desc_memo::c2_can_read(ns, d_shift));
            d_shift.shift_left = 32;   // (no shift C++ defines: left to handle_of)
            CHECK(!tex_desc_memo::c2_can_read(ns, d_shift));
        }
        for (uint32_t off = 0; off <= 0x800; off += 4) {
            if (tex_desc_memo::c0_ssbo_can_read(ns, 0, off)) {
                uint64_t addr = 0, size = 0;
                tex_desc_memo::c0_ssbo_read(s, ns, off, &addr, &size);
                const uint32_t lo = driver_bank_word(s, 0, ns, off);
                const uint32_t hi = driver_bank_word(s, 0, ns, off + 4);
                const uint32_t sz = driver_bank_word(s, 0, ns, off + 8);
                CHECK(addr == ((uint64_t)lo | ((uint64_t)hi << 32)));
                CHECK(size == sz);
            }
        }
    }

    // 2. Unit checks: handle == 0, non-zero dummy, key_flags, gpu_written, RX_VK_EXACT_STALE, generations, SSBO stamp
    const VkImageView kDummy2D = 0xDEAD0001ull;
    const VkImageView kDummyCube = 0xDEAD0003ull;
    tex_desc_memo::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);

    // Handle 0 fast path
    tex_desc_memo::HitResult hr0{};
    CHECK(tex_desc_memo::lookup(*memo, 0, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                kDummy2D, hr0, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(hr0.fp_dummy && !hr0.nonzero_dummy && hr0.fp_word == ((uint64_t)g_slot_vers[0] << 20));
    CHECK(hr0.img.imageView == kDummy2D && hr0.img.sampler == zero_sampler_cb(false));
    tex_desc_memo::HitResult hr0d{};
    CHECK(tex_desc_memo::lookup(*memo, 0, VK_IMAGE_VIEW_TYPE_CUBE, true, true, g_tex_epoch, g_destroy_gen, true,
                                kDummyCube, hr0d, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(hr0d.img.imageView == kDummyCube && hr0d.img.sampler == zero_sampler_cb(true));

    // Non-zero dummy handle (unregistered slot 8 -> raw_view=0, tex=nullptr)
    const uint32_t h_dum = (2u << 20) | 8u;
    VkSampler dum_samp = fake_sampler_for(2, false, false);
    tex_desc_memo::store(*memo, h_dum, VK_IMAGE_VIEW_TYPE_2D, false, true, dum_samp, VK_NULL_HANDLE, nullptr, false,
                         g_destroy_gen, g_slot_vers[8], g_tex_epoch);
    tex_desc_memo::HitResult hr_dum{};
    CHECK(tex_desc_memo::lookup(*memo, h_dum, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                kDummy2D, hr_dum, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(hr_dum.nonzero_dummy && !hr_dum.fp_dummy && hr_dum.img.imageView == kDummy2D && hr_dum.img.sampler == dum_samp);

    // View type and depth differentiation on same handle
    const uint32_t h1 = (1u << 20) | 3u; // slot 3 (gpu_written=true, tex_id=3)
    OracleOut o2d = oracle_resolve(h1, VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    tex_desc_memo::store(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, o2d.img.sampler, o2d.img.imageView,
                         &g_textures[3], false, g_destroy_gen, g_slot_vers[3], g_tex_epoch);
    tex_desc_memo::HitResult hr_miss{};
    CHECK(!tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D_ARRAY, false, true, g_tex_epoch, g_destroy_gen, true,
                                 kDummy2D, hr_miss, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(!tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, true, true, g_tex_epoch, g_destroy_gen, true,
                                 kDummy2D, hr_miss, fake_still_resolved, zero_sampler_cb, touch_cb));

    // Dynamic gpu_written flip must reflect on hit
    tex_desc_memo::HitResult hr_hit{};
    CHECK(tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                kDummy2D, hr_hit, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(hr_hit.sampled_tex == &g_textures[3]);
    g_textures[3].gpu_written = false;
    CHECK(tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                kDummy2D, hr_hit, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(hr_hit.sampled_tex == nullptr);
    g_textures[3].gpu_written = true;

    // RX_VK_EXACT_STALE: destroy_gen bump for UNRELATED tex_id=99 keeps h1 (and misses h_dum)
    bump_destroy_gen(99);
    CHECK(!tex_desc_memo::lookup(*memo, h_dum, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                 kDummy2D, hr_miss, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                kDummy2D, hr_hit, fake_still_resolved, zero_sampler_cb, touch_cb));
    // destroy_gen bump for tex_id=3 MUST miss h1
    bump_destroy_gen(3);
    CHECK(!tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                 kDummy2D, hr_miss, fake_still_resolved, zero_sampler_cb, touch_cb));

    // Generation invalidations: reg_gen and samp_gen must miss after sync
    o2d = oracle_resolve(h1, VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    tex_desc_memo::store(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, o2d.img.sampler, o2d.img.imageView,
                         &g_textures[3], false, g_destroy_gen, g_slot_vers[3], g_tex_epoch);
    g_reg_gen++;
    tex_desc_memo::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
    CHECK(!tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                 kDummy2D, hr_miss, fake_still_resolved, zero_sampler_cb, touch_cb));
    o2d = oracle_resolve(h1, VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    tex_desc_memo::store(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, o2d.img.sampler, o2d.img.imageView,
                         &g_textures[3], false, g_destroy_gen, g_slot_vers[3], g_tex_epoch);
    g_samp_gen++;
    tex_desc_memo::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
    CHECK(!tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                 kDummy2D, hr_miss, fake_still_resolved, zero_sampler_cb, touch_cb));

    // Touch callback on new tex_epoch
    o2d = oracle_resolve(h1, VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    tex_desc_memo::store(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, o2d.img.sampler, o2d.img.imageView,
                         &g_textures[3], false, g_destroy_gen, g_slot_vers[3], g_tex_epoch);
    g_tex_epoch++;
    g_touch_evict_at = 1;
    int prev_memo_touch = g_memo_touch_calls;
    CHECK(tex_desc_memo::lookup(*memo, h1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen, true,
                                kDummy2D, hr_hit, fake_still_resolved, zero_sampler_cb, touch_cb));
    CHECK(g_memo_touch_calls == prev_memo_touch + 1);
    CHECK(g_textures[3].touched_epoch == g_tex_epoch);

    // SSBO lookup / store stamp invalidation
    BufferRef sb_ref{0x50000001ull, 0x400, 0x200, 0};
    BufferRef sb_out{};
    tex_desc_memo::ssbo_store(*memo, 0x8000100000ull, 0x200, 10, sb_ref);
    CHECK(tex_desc_memo::ssbo_lookup(*memo, 0x8000100000ull, 0x200, 10, sb_out));
    CHECK(sb_out.buffer == sb_ref.buffer && sb_out.offset == sb_ref.offset);
    CHECK(!tex_desc_memo::ssbo_lookup(*memo, 0x8000100000ull, 0x200, 11, sb_out));
    CHECK(!tex_desc_memo::ssbo_lookup(*memo, 0x8000100000ull, 0x300, 10, sb_out));

    // Virtual addresses always go through the binder, even after remapping or unmapping.
    const uint64_t virtual_base = 1ull << 40;
    BufferRef mapping = sb_ref;
    auto bind_virtual = [&]() {
        BufferRef result{};
        if (!tex_desc_memo::ssbo_lookup(*memo, virtual_base, 0x200, 10, result)) {
            result = mapping; // The binder translates and validates the current mapping.
            tex_desc_memo::ssbo_store(*memo, virtual_base, 0x200, 10, result);
        }
        return result;
    };
    CHECK(bind_virtual().buffer == sb_ref.buffer);
    mapping = {0x50000002ull, 0x800, 0x200, 0};
    CHECK(bind_virtual().buffer == mapping.buffer && bind_virtual().offset == mapping.offset);
    mapping = {};
    CHECK(!bind_virtual().buffer);

    // 3. 3,000-op randomized A/B trace against oracle
    uint32_t rng = 0xBADC0FFE;
    for (int step = 0; step < 3000; step++) {
        if (step % 150 == 0) g_tex_epoch++;
        if (step % 410 == 0) {
            int sl = 1 + (int)(xorshift(rng) % 200);
            g_slot_vers[sl]++;
            g_slot_tex_idx[sl] = (sl + step) % 240;
            g_reg_gen++;
        }
        if (step % 520 == 0) {
            bump_destroy_gen((uint32_t)(1 + (xorshift(rng) % 240u)));
        }
        if (step % 630 == 0) g_samp_gen++;
        if (step % 90 == 0) {
            int ti = 1 + (int)(xorshift(rng) % 200);
            g_textures[ti].gpu_written = !g_textures[ti].gpu_written;
        }
        tex_desc_memo::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
        const uint32_t slot = (xorshift(rng) % 10 == 0) ? 0u : (1u + (xorshift(rng) % 180u));
        const uint32_t sid = slot ? (xorshift(rng) % 8u) : 0u;
        const uint32_t handle = slot ? ((sid << 20) | slot) : 0u;
        const VkImageViewType vt = (xorshift(rng) % 3 == 0) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        const bool is_depth = (xorshift(rng) % 4 == 0);
        const bool defer_ok = (xorshift(rng) % 5 != 0);
        const VkImageView dummy = (vt == VK_IMAGE_VIEW_TYPE_2D) ? kDummy2D : kDummyCube;
        const bool ab_on = ((step / 25) % 2) == 0;

        OracleOut want = oracle_resolve(handle, vt, is_depth, dummy);
        if (ab_on) {
            tex_desc_memo::HitResult hr{};
            if (tex_desc_memo::lookup(*memo, handle, vt, is_depth, defer_ok, g_tex_epoch, g_destroy_gen, true, dummy,
                                      hr, fake_still_resolved, zero_sampler_cb, touch_cb)) {
                CHECK(hr.img.sampler == want.img.sampler);
                CHECK(hr.img.imageView == want.img.imageView);
                CHECK(hr.img.imageLayout == want.img.imageLayout);
                CHECK(hr.sampled_tex == want.sampled);
                CHECK(hr.depth_tex == want.depth_tex);
                CHECK(hr.fp_word == want.fp_word);
                CHECK(hr.fp_dummy == want.fp_dummy);
                CHECK(hr.nonzero_dummy == (handle != 0 && want.img.imageView == dummy));
                if (handle && want.img.imageView != dummy) {
                    const uint32_t sl = handle & 0xFFFFFu;
                    CHECK(g_textures[g_slot_tex_idx[sl]].touched_epoch == g_tex_epoch);
                }
            } else if (handle) {
                const uint32_t sl = handle & 0xFFFFFu;
                const bool is_dum = (want.img.imageView == dummy);
                Texture* tex = is_dum ? nullptr : &g_textures[g_slot_tex_idx[sl]];
                VkImageView raw_view = is_dum ? VK_NULL_HANDLE : want.img.imageView;
                tex_desc_memo::store(*memo, handle, vt, is_depth, defer_ok, want.img.sampler, raw_view, tex,
                                     want.has_depth, g_destroy_gen, g_slot_vers[sl], g_tex_epoch);
            }
        }
    }

    if (g_fail) {
        std::printf("FAILED: %d checks\n", g_fail);
        return 1;
    }
    std::printf("OK: c2_handle_of, c0_ssbo_read, zero/dummy/array/secondary, exact-stale, ssbo, and 3000-op A/B trace matched oracle\n");
    return 0;
}
"""


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def mutate_header(src_text, variant):
    if variant is None:
        return src_text
    if variant == "ignore_view_type":
        old = "(uint8_t)(0x80u | ((uint8_t)vt & 7u) | (is_depth ? 8u : 0u) | (defer_ok ? 16u : 0u))"
        assert old in src_text
        return src_text.replace(old, "(uint8_t)(0x80u | ((void)vt, 0u) | (is_depth ? 8u : 0u) | (defer_ok ? 16u : 0u))", 1)
    if variant == "ignore_depth":
        old = "(uint8_t)(0x80u | ((uint8_t)vt & 7u) | (is_depth ? 8u : 0u) | (defer_ok ? 16u : 0u))"
        assert old in src_text
        return src_text.replace(old, "(uint8_t)(0x80u | ((uint8_t)vt & 7u) | ((void)is_depth, 0u) | (defer_ok ? 16u : 0u))", 1)
    if variant == "skip_reg_sync":
        old = "st.reg_gen != reg_gen ||"
        assert old in src_text
        return src_text.replace(old, "((void)reg_gen, false) ||", 1)
    if variant == "skip_destroy_sync":
        old = "            if (e.destroy_gen != cur_destroy_gen) {"
        assert old in src_text
        return src_text.replace(old, "            if (((void)cur_destroy_gen, (void)exact_stale, (void)still_resolved_fn, false)) {", 1)
    if variant == "skip_samp_sync":
        old = "st.samp_gen != samp_gen"
        assert old in src_text
        return src_text.replace(old, "((void)samp_gen, false)")   # (asked in both: whether to look, and whether to wipe)
    if variant == "skip_touch":
        old = "if (e.tex && e.tex_epoch != build_tex_epoch) touch_fn(st, e, build_tex_epoch, defer_ok);"
        assert old in src_text
        return src_text.replace(old, "(void)build_tex_epoch; (void)touch_fn;", 1)
    if variant == "ignore_still_resolved":
        old = "still_resolved_fn(e.tex_id, e.destroy_gen, cur_destroy_gen)"
        assert old in src_text
        return src_text.replace(old, "((void)still_resolved_fn, true)", 1)
    if variant == "ignore_ssbo_stamp":
        old = "&& e.stamp == stamp"
        assert old in src_text
        return src_text.replace(old, "&& ((void)stamp, true)", 1)
    if variant == "broken_c2_handle":
        old = "uint32_t h = c2_read_word(s, ns, d.cbuf_offset + k * step);"
        assert old in src_text
        return src_text.replace(old, "uint32_t h = c2_read_word(s, ns, d.cbuf_offset + k * step) ^ 1u;", 1)
    raise ValueError("unknown variant: " + variant)


def source_checks(src):
    sw = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_TEX_DESC_MEMO," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_TEX_DESC_MEMO, ...)")
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "tex_desc_memo.h"' not in draw:
        fail('gpu/vk/vk_draw.cpp does not #include "tex_desc_memo.h"')
    if "tex_desc_memo_begin_recording();" not in block(draw, "void draw_begin_recording("):
        fail("draw_begin_recording does not call tex_desc_memo_begin_recording()")
    bd = block(draw, "void build_descriptors(const NvnState& s, const Program& p) {")
    if ("tex_desc_memo::lookup(" not in bd or "tex_desc_memo::store(" not in bd or
            "tex_desc_memo::ssbo_lookup(" not in bd or "tex_desc_memo::ssbo_store(" not in bd):
        fail("build_descriptors does not wire tex_desc_memo texture and ssbo lookup/store")
    if ("fast_handle == handle && check_touched == touch_expected" not in bd or
            "check_lookup = tex_desc_memo::lookup(" not in bd or
            "peek_res.tex_epoch != tm_epoch" not in bd or
            "check_hit.img.imageView == actual_img.imageView" not in bd):
        fail("check mode does not compare fast decoding, touch, and descriptor state")
    ab_test = (src / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_TEX_DESC_MEMO": "gpu/vk/vk_draw.cpp"' not in ab_test:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_TEX_DESC_MEMO"')


def build_and_run(cxx, src, tmp, variant=None):
    vdir = tmp / (variant or "good")
    vdir.mkdir(parents=True, exist_ok=True)
    bank = (src / "gpu/vk/vk_bank.cpp").read_text(encoding="utf-8")
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    (vdir / "real_bank.inc").write_text(
        block(bank, "uint32_t driver_bank_word(const NvnState& s, int bank, int stage, uint32_t offset)") + "\n",
        encoding="utf-8",
    )
    (vdir / "real_handle_of.inc").write_text(
        block(draw, "template <class D>\nuint32_t handle_of(const NvnState& s, const Stage& st, const D& d, uint32_t k)") + "\n",
        encoding="utf-8",
    )
    (vdir / "vk_state.h").write_text(VK_STATE_STUB, encoding="utf-8")
    (vdir / "vk_internal.h").write_text(VK_INTERNAL_STUB, encoding="utf-8")
    (vdir / "vk_shader.h").write_text(VK_SHADER_STUB, encoding="utf-8")
    (vdir / "vk_texture.h").write_text(VK_TEXTURE_STUB, encoding="utf-8")
    memo_text = (src / "gpu/vk/tex_desc_memo.h").read_text(encoding="utf-8")
    (vdir / "tex_desc_memo.h").write_text(mutate_header(memo_text, variant), encoding="utf-8")
    cpp = vdir / "test.cpp"
    cpp.write_text(HARNESS, encoding="utf-8")
    exe = vdir / ("tex_desc_memo_test.exe" if os.name == "nt" else "tex_desc_memo_test")
    cmd = [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
           "-I" + str(vdir), str(cpp), "-o", str(exe)]
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180, creationflags=flags)
    if r.returncode:
        print(r.stdout + r.stderr)
        fail("compile failed for " + (variant or "good"))
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, creationflags=flags)
    return r.returncode, (r.stdout + r.stderr).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    src = args.source
    if not (src / "gpu/vk/tex_desc_memo.h").exists():
        fail("gpu/vk/tex_desc_memo.h is missing")
    source_checks(src)
    with tempfile.TemporaryDirectory(prefix="longshot-tex-desc-memo-") as folder:
        tmp = Path(folder)
        rc, out = build_and_run(cxx, src, tmp, None)
        print(out)
        if rc != 0:
            fail("tex_desc_memo verification failed")
        for v in MUST_FAIL:
            rc, out = build_and_run(cxx, src, tmp, v)
            if rc == 0:
                fail("broken variant %s was not caught" % v)
            print("caught broken variant %s: %s" % (v, out.splitlines()[0] if out else "nonzero exit"))
    print("PASS: gpu/vk/tex_desc_memo.h matches real driver_bank_word/handle_of/oracle, 3000-op A/B trace, "
          "source checks, and %d broken variants" % len(MUST_FAIL))


if __name__ == "__main__":
    main()
