"""RX_VK_DRAW_OVERHEAD_LEAN (gpu/vk/draw_overhead_lean.h): lean draw/descriptor/pass guards and parity checks.

Compiles gpu/vk/draw_overhead_lean.h + gpu/vk/draw_key.h verbatim against Vulkan headers, with vk_draw.cpp's
bind_descriptors_lean(), bind_descriptors_ubo_delta() and lean_words_same_store() cut out of the source (srccut) and run
against a fake vkCmdPushDescriptorSetKHR that records each push's writes. Verifies:
- parse_mode("0"/"off"/"false"/"no"/"check"/"2"/unset)
- all draw() fast-skip predicates (stats_tick_needed, mesh_indirect_convert_needed, scene_draw_ubo_ready,
  temporal_note_scene_needed, fsr3_note_scene_needed, skin_check_needed, hidden_depth_draw_needed)
- image_unbindable / legacy_unbindable_image: bind_descriptors' refusal (no sampler; no view without null descriptors)
- words_same_store_lean vs draw_key.h::words_same_store across 2,000 randomized descriptor writes + bounds checks
- the production changed-write selection: bind_descriptors_lean pushes exactly the changed writes (changed_stack[64]
  and the >64 heap list), then nothing once they are kept; bind_descriptors_ubo_delta pushes the changed dirty writes;
  =check (mode 2) selects the same writes with no mismatch
- pass_targets_eq across n=0..8, depth, and dimensions
- source wiring across switches.def, test_hos_ab.py, vk_draw.cpp (draw() keeps the sampled PROF_HOT phases the
  periodic replay-time line reports), upscale_route.{h,cpp}
- MUST_FAIL broken variants of draw_overhead_lean.h and of the cut vk_draw.cpp functions (a changed write left out)

python -I -X utf8 -B tests/test_vk_draw_overhead_lean.py [--cxx clang++] [--headers <Vulkan headers>]
"""
import argparse
import glob
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]

# (label, where: "h" draw_overhead_lean.h or "cpp" the functions cut from vk_draw.cpp, anchor, replacement)
MUST_FAIL = [
    ("parse_mode_check_as_on", "h",
     'if (std::strcmp(e, "check") == 0 || std::strcmp(e, "2") == 0) return 2;',
     'if (false) return 2;'),
    ("parse_mode_off_as_on", "h",
     'if (std::strcmp(e, "0") == 0 || eq_ci(e, "off") || eq_ci(e, "false") || eq_ci(e, "no")) return 0;',
     '(void)eq_ci;\n    if (std::strcmp(e, "0") == 0) return 0;'),
    ("stats_tick_ignore_gp_table", "h",
     'return gp_table_loads != 0 && ((++tick_div & 4095u) == 0);',
     'return (void)gp_table_loads, (void)tick_div, false;'),
    ("mesh_convert_ignore_indirect", "h",
     'return mesh && indirect != 0;',
     'return (void)indirect, mesh;'),
    ("ubo_ready_wrong_size", "h",
     'return ubo0_addr != 0 && ubo0_size >= 0x230u;',
     'return ubo0_addr != 0 && ubo0_size >= 0x200u;'),
    ("temporal_ignore_reshade", "h",
     'return env_active || opts_dlss != 0 || opts_framegen != 0 || reshade_depth_req;',
     'return (void)reshade_depth_req, env_active || opts_dlss != 0 || opts_framegen != 0;'),
    ("fsr3_ignore_framegen", "h",
     'return env_fsr3_active || opts_dlss == fsr3_row_val || opts_framegen != 0;',
     'return (void)opts_framegen, env_fsr3_active || opts_dlss == fsr3_row_val;'),
    ("skin_check_ignore_framegen", "h",
     'return env_skin_active || (opts_dlss != 0 && opts_dlss != off_row_val && opts_dlss != mako_row_val) || opts_framegen != 0;',
     'return (void)opts_framegen, env_skin_active || (opts_dlss != 0 && opts_dlss != off_row_val && opts_dlss != mako_row_val);'),
    ("skin_check_ignore_mako", "h",   # (#3211: MAKO Scaler is spatial, as Off: it takes nothing from the skinned draws)
     'return env_skin_active || (opts_dlss != 0 && opts_dlss != off_row_val && opts_dlss != mako_row_val) || opts_framegen != 0;',
     'return (void)mako_row_val, env_skin_active || (opts_dlss != 0 && opts_dlss != off_row_val) || opts_framegen != 0;'),
    ("hidden_depth_ignore_tracker", "h",
     'return hidden_mode != 0 && (has_skinned_depth || tracker_active);',
     'return (void)tracker_active, hidden_mode != 0 && has_skinned_depth;'),
    ("image_unbindable_ignores_view", "h",
     'return !img.sampler || (!null_descriptor && !img.imageView);',
     'return (void)null_descriptor, !img.sampler;'),
    ("words_same_store_ignore_offset", "h",
     '            const uint64_t v1 = b[k].offset;\n'
     '            const uint64_t v2 = b[k].range;\n'
     '            if (p[0] != v0) { p[0] = v0; same = false; }\n'
     '            if (p[1] != v1) { p[1] = v1; same = false; }',
     '            const uint64_t v1 = b[k].offset;\n'
     '            const uint64_t v2 = b[k].range;\n'
     '            if (p[0] != v0) { p[0] = v0; same = false; }\n'
     '            (void)v1;'),
    ("words_same_store_ignore_bounds", "h",
     'if (static_cast<size_t>(end - o) != 1u + static_cast<size_t>(count) * 3u) return -1;',
     '(void)end;'),
    ("pass_targets_eq_ignore_color0", "h",
     'if (at_n == 1) return pass_color[0] == at_color[0];',
     'if (at_n == 1) return true;'),
    # (bind_descriptors_lean: the last changed write of a set that fits changed_stack[64] is left out of the push)
    ("bind_lean_drops_last_stack_write", "cpp",
     'if (use_stack) changed_stack[changed_n++] = wr.writes[i];',
     'if (use_stack && i + 1 < nw) changed_stack[changed_n++] = wr.writes[i];'),
    # (bind_descriptors_lean: the first changed write of a set past 64 writes is left out of the heap list)
    ("bind_lean_drops_heap_write", "cpp",
     'else changed_heap.push_back(wr.writes[i]);',
     'else if (i) changed_heap.push_back(wr.writes[i]);'),
    ("bind_lean_publishes_unbindable", "cpp",
     '} else if (wr.unbindable_image) {',
     '} else if (false) {'),
    # (bind_descriptors_ubo_delta: the last dirty write is left out of the push although it changed)
    ("ubo_delta_drops_last_dirty_write", "cpp",
     'if (!same) changed_stack[changed_n++] = wr.writes[wi];',
     'if (!same && wi != dirty_writes.back()) changed_stack[changed_n++] = wr.writes[wi];'),
]


def fail(what):
    raise SystemExit("FAIL: " + what)


def find_vulkan_headers(explicit):
    if explicit:
        return Path(explicit)
    env = os.environ.get("LONGSHOT_VULKAN_HEADERS")
    if env and (Path(env) / "vulkan" / "vulkan_core.h").exists():
        return Path(env)
    for cpm in (os.environ.get("RX_CPM"), str(ROOT / "tools" / "cpm")):
        if not cpm:
            continue
        pattern = str(Path(cpm) / "vulkanheaders" / "*" / "include")
        for match in sorted(glob.glob(pattern), reverse=True):
            if (Path(match) / "vulkan" / "vulkan_core.h").exists():
                return Path(match)
    local = os.environ.get("LOCALAPPDATA")
    if local:
        pattern = str(Path(local) / "longshot-dev" / "tools-store" / "*" / "tools" / "cpm" / "vulkanheaders" / "*" / "include")
        for match in sorted(glob.glob(pattern), reverse=True):
            if (Path(match) / "vulkan" / "vulkan_core.h").exists():
                return Path(match)
    for p in ("/usr/include", "/usr/local/include"):
        if (Path(p) / "vulkan" / "vulkan_core.h").exists():
            return Path(p)
    return None


HARNESS = r"""
#define VK_NO_PROTOTYPES   // (vkCmdPushDescriptorSetKHR is the fake below)
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "draw_key.h"
#include "draw_overhead_lean.h"

namespace {
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL(%d): %s\n", __LINE__, #cond); ++g_fail; } } while (0)

template <typename T>
T fake_handle(uint64_t v) {
    return reinterpret_cast<T>(static_cast<uintptr_t>(v));
}
} // namespace

// (what vk_draw.cpp's bind_descriptors_lean / bind_descriptors_ubo_delta read, faked; their bodies are vk_draw.cpp's own)
namespace mkwvk {
struct Program {
    bool push = true;
    bool fallback = false;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};
struct DescWriter {
    std::vector<VkWriteDescriptorSet> writes;
    bool unbindable_image = false;
};
struct Dev {
    bool null_descriptor = true;
} dev;
@PUSHED@;
DescWriter g_dw;
std::array<Pushed, 2> g_pushed;
DescWriter& dw() { return g_dw; }
std::array<Pushed, 2>& pushed() { return g_pushed; }
int draw_overhead_lean_mode = 1;
bool g_fine = false;
enum { FC_PUSH_FULL, FC_PUSH_WRITES, FC_PUSH_DESCS, FC_PUSH_DELTA, FC_PUSH_NONE, FC_COUNT };
int64_t fine_n[FC_COUNT];
#define FINE_SCOPE(ph) ((void)0)
#define FINE_N(c, n) ((void)0)
bool env_on(const char*) { return false; }
bool ub_snapshot_wanted() { return false; }
int ub_snap_dedup_mode() { return 0; }
int g_lean_mismatches = 0;
void draw_lean_note_check(const char*, bool ok, bool = false, uint64_t = 0, uint64_t = 0) {
    if (!ok) ++g_lean_mismatches;
}
struct Push {
    VkCommandBuffer cmd;
    VkPipelineLayout layout;
    std::vector<VkWriteDescriptorSet> writes;
};
std::vector<Push> g_pushes;
int g_legacy_binds = 0;
void vkCmdPushDescriptorSetKHR(VkCommandBuffer cmd, VkPipelineBindPoint, VkPipelineLayout layout, uint32_t, uint32_t n,
                               const VkWriteDescriptorSet* w) {
    g_pushes.push_back({cmd, layout, std::vector<VkWriteDescriptorSet>(w, w + n)});
}
bool bind_descriptors(VkCommandBuffer, VkPipelineBindPoint, const Program&) {
    ++g_legacy_binds;
    return true;
}

@LEAN_WORDS@

@BIND_LEAN@

@BIND_UBO_DELTA@
} // namespace mkwvk

namespace {
static void test_parse_and_guards() {
    using namespace mkwvk::draw_overhead_lean;
    CHECK(parse_mode(nullptr) == 1);
    CHECK(parse_mode("") == 1);
    CHECK(parse_mode("1") == 1);
    CHECK(parse_mode("on") == 1);
    CHECK(parse_mode("true") == 1);
    CHECK(parse_mode("0") == 0);
    CHECK(parse_mode("off") == 0);
    CHECK(parse_mode("OFF") == 0);
    CHECK(parse_mode("false") == 0);
    CHECK(parse_mode("FALSE") == 0);
    CHECK(parse_mode("no") == 0);
    CHECK(parse_mode("NO") == 0);
    CHECK(parse_mode("check") == 2);
    CHECK(parse_mode("2") == 2);
    uint32_t div = 0;
    for (int i = 0; i < 8192; ++i) {
        CHECK(stats_tick_needed(true, 0, div));
        CHECK(!stats_tick_needed(false, 0, div));
    }
    div = 0;
    int ticks = 0;
    for (int i = 0; i < 8192; ++i) {
        if (stats_tick_needed(false, 1, div)) ++ticks;
    }
    CHECK(ticks == 2);

    CHECK(!mesh_indirect_convert_needed(false, 0));
    CHECK(!mesh_indirect_convert_needed(false, 0x1000));
    CHECK(!mesh_indirect_convert_needed(true, 0));
    CHECK(mesh_indirect_convert_needed(true, 0x1000));

    CHECK(!scene_draw_ubo_ready(0, 0x230));
    CHECK(!scene_draw_ubo_ready(0x1000, 0));
    CHECK(!scene_draw_ubo_ready(0x1000, 0x22f));
    CHECK(scene_draw_ubo_ready(0x1000, 0x230));

    for (int e = 0; e < 2; ++e) {
        for (int d : {0, 1, 6}) {
            for (int fg : {0, 1, 2}) {
                for (int r = 0; r < 2; ++r) {
                    const bool expect = (e != 0) || (d != 0) || (fg != 0) || (r != 0);
                    CHECK(temporal_note_scene_needed(e != 0, d, fg, r != 0) == expect);
                }
            }
        }
    }
    for (int e = 0; e < 2; ++e) {
        for (int d : {0, 1, 3, 6, 10}) {
            for (int fg : {0, 1, 2}) {
                const bool expect = (e != 0) || (d == 3) || (fg != 0);
                CHECK(fsr3_note_scene_needed(e != 0, d, fg, 3) == expect);
                const bool expect_skin = (e != 0) || (d != 0 && d != 6 && d != 10) || (fg != 0);   // (10: MAKO Scaler's row)
                CHECK(skin_check_needed(e != 0, d, fg, 6, 10) == expect_skin);
                CHECK(skin_check_needed(e != 0, d, fg, 6) == (expect_skin || (d == 10 && e == 0 && fg == 0)));
            }
        }
    }
    for (int m : {0, 1, 3}) {
        for (int sd = 0; sd < 2; ++sd) {
            for (int ta = 0; ta < 2; ++ta) {
                CHECK(hidden_depth_draw_needed(m, sd != 0, ta != 0) == (m != 0 && (sd != 0 || ta != 0)));
            }
        }
    }
}

static void test_unbindable_image() {
    using namespace mkwvk::draw_overhead_lean;
    CHECK(!legacy_unbindable_image(nullptr, 0, false));

    VkDescriptorImageInfo imgs[4] = {
        {fake_handle<VkSampler>(1), fake_handle<VkImageView>(10), VK_IMAGE_LAYOUT_GENERAL},
        {fake_handle<VkSampler>(2), fake_handle<VkImageView>(11), VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, fake_handle<VkImageView>(12), VK_IMAGE_LAYOUT_GENERAL},
        {fake_handle<VkSampler>(3), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL},
    };
    CHECK(!image_unbindable(imgs[0], false) && !image_unbindable(imgs[0], true));
    CHECK(image_unbindable(imgs[2], false) && image_unbindable(imgs[2], true));
    // (#3032: no view is a null descriptor where the device has them, and refused where it has not)
    CHECK(image_unbindable(imgs[3], false) && !image_unbindable(imgs[3], true));
    VkDescriptorBufferInfo bufs[1] = {{fake_handle<VkBuffer>(9), 0, 64}};

    VkWriteDescriptorSet writes[3]{};
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].descriptorCount = 1;
    writes[0].pBufferInfo = bufs;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].descriptorCount = 2;
    writes[1].pImageInfo = imgs;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[2].descriptorCount = 2;
    writes[2].pImageInfo = &imgs[2]; // Storage images have no sampler: never refused here.
    CHECK(!legacy_unbindable_image(writes, 3, false));

    writes[1].descriptorCount = 3; // Now imgs[2] is a combined image sampler with no sampler.
    CHECK(legacy_unbindable_image(writes, 3, true));
    writes[1].pImageInfo = &imgs[3]; // A combined image sampler with no view.
    writes[1].descriptorCount = 1;
    CHECK(legacy_unbindable_image(writes, 3, false));
    CHECK(!legacy_unbindable_image(writes, 3, true));
}

static void test_words_same_store_lean() {
    using namespace mkwvk;
    using namespace mkwvk::draw_overhead_lean;

    VkDescriptorBufferInfo b[4]{};
    VkDescriptorImageInfo img[4]{};
    VkBufferView tv[4]{};
    std::mt19937_64 rng(20261203ULL);

    for (int iter = 0; iter < 2000; ++iter) {
        const int kind = static_cast<int>(rng() % 4); // 0=buf, 1=img, 2=texel, 3=empty
        const uint32_t count = kind == 3 ? 0u : static_cast<uint32_t>(1u + (rng() % 4));
        VkWriteDescriptorSet w{};
        w.dstBinding = static_cast<uint32_t>(rng() % 32);
        if (kind == 0) {
            w.descriptorType = (rng() & 1) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.descriptorCount = count;
            w.pBufferInfo = b;
            for (uint32_t k = 0; k < count; ++k) {
                b[k] = {fake_handle<VkBuffer>(1 + (rng() % 8)), (rng() % 8) * 16ULL, 64ULL + (rng() % 4) * 64ULL};
            }
        } else if (kind == 1) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w.descriptorCount = count;
            w.pImageInfo = img;
            for (uint32_t k = 0; k < count; ++k) {
                img[k] = {fake_handle<VkSampler>(1 + (rng() % 6)), fake_handle<VkImageView>(100 + (rng() % 8)),
                          VK_IMAGE_LAYOUT_GENERAL};
            }
        } else if (kind == 2) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            w.descriptorCount = count;
            w.pTexelBufferView = tv;
            for (uint32_t k = 0; k < count; ++k) {
                tv[k] = fake_handle<VkBufferView>(200 + (rng() % 6));
            }
        } else {
            w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            w.descriptorCount = 0;
        }

        std::vector<uint64_t> w_leg, w_lean;
        if ((rng() % 5) == 0) {
            // Wrong length test: must return -1 and leave both buffers untouched.
            w_leg.assign(1 + count * 3 + 1, 0xDEADBEEFULL);
            w_lean = w_leg;
        } else if ((rng() % 3) == 0) {
            // Pre-seeded matching words: must return 1 and leave exact words.
            words_append(w, w_leg);
            w_lean = w_leg;
        } else {
            // Matching length with partially/fully differing words.
            words_append(w, w_leg);
            if (!w_leg.empty()) w_leg[rng() % w_leg.size()] ^= 1ULL;
            w_lean = w_leg;
        }

        const int r_leg = words_same_store(w, w_leg.data(), w_leg.data() + w_leg.size());
        const int r_lean = words_same_store_lean(w, w_lean.data(), w_lean.data() + w_lean.size());
        CHECK(r_leg == r_lean);
        CHECK(w_leg == w_lean);
    }
}

// (a program's writes: nw storage and uniform buffers, binding i on buffer i + 1, in the thread's DescWriter)
struct WriteSet {
    std::vector<VkDescriptorBufferInfo> bufs;
    explicit WriteSet(size_t nw) : bufs(nw) {
        std::vector<VkWriteDescriptorSet>& writes = mkwvk::dw().writes;
        writes.assign(nw, VkWriteDescriptorSet{});
        for (size_t i = 0; i < nw; ++i) {
            bufs[i] = {fake_handle<VkBuffer>(i + 1), i * 16ULL, 64};
            VkWriteDescriptorSet& w = writes[i];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.descriptorType = (i & 1) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.dstBinding = static_cast<uint32_t>(i);
            w.descriptorCount = 1;
            w.pBufferInfo = &bufs[i];
        }
        mkwvk::dw().unbindable_image = false;
    }
};

// (the push recorded at index at carries exactly the writes of these bindings, in order, as the DescWriter holds them)
static bool pushed_exactly(size_t at, const WriteSet& ws, const std::vector<uint32_t>& want) {
    if (mkwvk::g_pushes.size() <= at) return false;
    const std::vector<VkWriteDescriptorSet>& got = mkwvk::g_pushes[at].writes;
    if (got.size() != want.size()) return false;
    for (size_t j = 0; j < want.size(); ++j)
        if (got[j].dstBinding != want[j] || got[j].pBufferInfo != &ws.bufs[want[j]]) return false;
    return true;
}

static void test_bind_descriptors_lean() {
    using namespace mkwvk;
    const VkCommandBuffer cmd = fake_handle<VkCommandBuffer>(0x10);
    const VkPipelineBindPoint gfx = VK_PIPELINE_BIND_POINT_GRAPHICS;
    for (int mode : {1, 2}) {   // (=check selects with words_same_store's answer, and compares the two)
        draw_overhead_lean_mode = mode;
        g_lean_mismatches = 0;
        for (size_t nw : {size_t(1), size_t(12), size_t(64), size_t(72)}) {   // (72: past changed_stack[64], the heap list)
            pushed()[0] = Pushed{};
            g_pushes.clear();
            Program p;
            p.layout = fake_handle<VkPipelineLayout>(0x20);
            WriteSet ws(nw);
            std::vector<uint32_t> all;
            for (size_t i = 0; i < nw; ++i) all.push_back(static_cast<uint32_t>(i));
            CHECK(bind_descriptors_lean(cmd, gfx, p));   // (nothing pushed on this command buffer yet: the whole set)
            CHECK(g_pushes.size() == 1 && pushed_exactly(0, ws, all));
            CHECK(bind_descriptors_lean(cmd, gfx, p));   // (the same descriptors: no push)
            CHECK(g_pushes.size() == 1);

            std::vector<uint32_t> want;   // (every third write and the last one change: the first and the last kept slot)
            for (size_t i = 0; i < nw; ++i) {
                if (i % 3 == 0) ws.bufs[i].offset += 256, want.push_back(static_cast<uint32_t>(i));
                else if (i + 1 == nw) ws.bufs[i].range += 64, want.push_back(static_cast<uint32_t>(i));
            }
            CHECK(bind_descriptors_lean(cmd, gfx, p));
            CHECK(g_pushes.size() == 2 && pushed_exactly(1, ws, want));
            CHECK(bind_descriptors_lean(cmd, gfx, p));   // (what was pushed is kept: nothing again)
            CHECK(g_pushes.size() == 2);

            ws.bufs[nw / 2].buffer = fake_handle<VkBuffer>(0x777);   // (one handle changed: that write alone)
            CHECK(bind_descriptors_lean(cmd, gfx, p));
            CHECK(g_pushes.size() == 3 && pushed_exactly(2, ws, {static_cast<uint32_t>(nw / 2)}));

            p.layout = fake_handle<VkPipelineLayout>(0x21);   // (another layout: the whole set)
            CHECK(bind_descriptors_lean(cmd, gfx, p));
            CHECK(g_pushes.size() == 4 && pushed_exactly(3, ws, all) && g_pushes[3].layout == p.layout);
        }
        CHECK(g_lean_mismatches == 0);
    }
    draw_overhead_lean_mode = 1;

    // (an image bind_descriptors refuses: nothing pushed, and the pushed state left alone)
    pushed()[0] = Pushed{};
    g_pushes.clear();
    Program p;
    p.layout = fake_handle<VkPipelineLayout>(0x20);
    {
        WriteSet ws(4);
        dw().unbindable_image = true;
        CHECK(!bind_descriptors_lean(cmd, gfx, p));
        CHECK(g_pushes.empty() && pushed()[0].cmd == VK_NULL_HANDLE);
    }
    {   // (=check: the legacy scan decides, and a flag that missed it is a mismatch)
        WriteSet ws(2);
        VkDescriptorImageInfo img{fake_handle<VkSampler>(5), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
        dw().writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        dw().writes[1].pBufferInfo = nullptr;
        dw().writes[1].pImageInfo = &img;
        draw_overhead_lean_mode = 2;
        g_lean_mismatches = 0;
        dev.null_descriptor = false;
        CHECK(!bind_descriptors_lean(cmd, gfx, p));
        CHECK(g_lean_mismatches == 1 && g_pushes.empty());
        dev.null_descriptor = true;
        draw_overhead_lean_mode = 1;
    }
    {   // (a program bound through a set, not pushed: the legacy path)
        WriteSet ws(3);
        p.push = false;
        g_legacy_binds = 0;
        CHECK(bind_descriptors_lean(cmd, gfx, p));
        CHECK(g_legacy_binds == 1 && g_pushes.empty());
        p.push = true;
    }
}

static void test_bind_descriptors_ubo_delta() {
    using namespace mkwvk;
    const VkCommandBuffer cmd = fake_handle<VkCommandBuffer>(0x10);
    const VkPipelineBindPoint gfx = VK_PIPELINE_BIND_POINT_GRAPHICS;
    for (int mode : {1, 2}) {
        draw_overhead_lean_mode = mode;
        g_lean_mismatches = 0;
        pushed()[0] = Pushed{};
        g_pushes.clear();
        Program p;
        p.layout = fake_handle<VkPipelineLayout>(0x20);
        WriteSet ws(12);
        std::vector<uint32_t> all;
        for (uint32_t i = 0; i < 12; ++i) all.push_back(i);
        CHECK(bind_descriptors_ubo_delta(cmd, gfx, p, {}));   // (nothing pushed yet: the whole set, bind_descriptors_lean's)
        CHECK(g_pushes.size() == 1 && pushed_exactly(0, ws, all));
        ws.bufs[3].offset += 256;
        ws.bufs[7].range += 64;
        const std::vector<uint32_t> dirty{1, 3, 7};   // (1 named dirty but unchanged: left out)
        CHECK(bind_descriptors_ubo_delta(cmd, gfx, p, dirty));
        CHECK(g_pushes.size() == 2 && pushed_exactly(1, ws, {3, 7}));
        CHECK(bind_descriptors_ubo_delta(cmd, gfx, p, dirty));   // (kept: nothing again)
        CHECK(g_pushes.size() == 2);
        CHECK(g_lean_mismatches == 0);
    }
    draw_overhead_lean_mode = 1;
}

static void test_pass_eq() {
    using namespace mkwvk::draw_overhead_lean;

    // Pass target equality checks.
    VkImageView pc[8]{}, ac[8]{};
    for (int i = 0; i < 8; ++i) pc[i] = ac[i] = fake_handle<VkImageView>(100 + i);
    const VkImageView d = fake_handle<VkImageView>(900);
    CHECK(pass_targets_eq(pc, 0, d, 1280, 720, ac, 0, d, 1280, 720));
    CHECK(pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 720));
    CHECK(pass_targets_eq(pc, 4, d, 1280, 720, ac, 4, d, 1280, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, fake_handle<VkImageView>(901), 1280, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 2, d, 1280, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1920, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 1080));
    ac[0] = fake_handle<VkImageView>(999);
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 720));
    ac[0] = pc[0];
    ac[3] = fake_handle<VkImageView>(998);
    CHECK(pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 720));
    CHECK(!pass_targets_eq(pc, 4, d, 1280, 720, ac, 4, d, 1280, 720));
}

static void test_100k_check_summary() {
    mkwvk::draw_overhead_lean::CheckStats st{};
    int summaries = 0;
    char last_line[256]{};
    for (int i = 0; i < 100000; ++i) {
        st.checks++;
        if ((i & 1) == 0) st.fast_skips++;
        if (st.checks && st.checks % 100000 == 0) {
            std::snprintf(last_line, sizeof last_line,
                          "vk: draw_overhead_lean check: %llu checks, %llu fast_skips, %llu mismatches",
                          static_cast<unsigned long long>(st.checks),
                          static_cast<unsigned long long>(st.fast_skips),
                          static_cast<unsigned long long>(st.mismatches));
            ++summaries;
        }
    }
    CHECK(summaries == 1);
    CHECK(std::strcmp(last_line, "vk: draw_overhead_lean check: 100000 checks, 50000 fast_skips, 0 mismatches") == 0);
}
} // namespace

int main() {
    test_parse_and_guards();
    test_unbindable_image();
    test_words_same_store_lean();
    test_bind_descriptors_lean();
    test_bind_descriptors_ubo_delta();
    test_pass_eq();
    test_100k_check_summary();
    if (g_fail) {
        std::printf("FAILED (%d errors)\n", g_fail);
        return 1;
    }
    std::printf("PASS: draw_overhead_lean guards, unbindable images, words_same_store_lean, bind_descriptors_lean and "
                "bind_descriptors_ubo_delta pushes, pass_targets_eq, and 100k summary\n");
    return 0;
}
"""


def check_source_wiring():
    switches = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    if 'SW(RX_VK_DRAW_OVERHEAD_LEAN,' not in switches:
        fail("gpu/vk/switches.def is missing RX_VK_DRAW_OVERHEAD_LEAN")

    hos_ab = (ROOT / "tests" / "test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_DRAW_OVERHEAD_LEAN": "gpu/vk/vk_draw.cpp"' not in hos_ab:
        fail("tests/test_hos_ab.py WIRED is missing RX_VK_DRAW_OVERHEAD_LEAN")

    vk_draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "draw_overhead_lean.h"' not in vk_draw:
        fail("gpu/vk/vk_draw.cpp does not include draw_overhead_lean.h")

    begin_rec = block(vk_draw, "void draw_begin_recording(")
    if "draw_overhead_lean_begin_recording();" not in begin_rec:
        fail("draw_begin_recording() does not call draw_overhead_lean_begin_recording()")

    lean_rec = block(vk_draw, "void draw_overhead_lean_begin_recording(")
    if 'host->ab_value("RX_VK_DRAW_OVERHEAD_LEAN", env)' not in lean_rec:
        fail("draw_overhead_lean_begin_recording() does not read RX_VK_DRAW_OVERHEAD_LEAN via host->ab_value")

    draw_fn = block(vk_draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    for needle in (
        "draw_overhead_lean::stats_tick_needed",
        "draw_overhead_lean::mesh_indirect_convert_needed",
        "draw_overhead_lean::scene_draw_ubo_ready",
        "draw_overhead_lean::temporal_note_scene_needed",
        "draw_overhead_lean::fsr3_note_scene_needed",
        "upscale_route::wanted_fast()",
        "draw_overhead_lean::skin_check_needed",
        "draw_overhead_lean::hidden_depth_draw_needed",
        "draw_overhead_lean::pass_targets_eq",
        "bind_descriptors_lean",
    ):
        if needle not in draw_fn:
            fail("draw() is missing " + needle)
    # (the regular "a frame's replay time" line, the slow-frame log, the frame trace and the performance summary read these
    # phases (vk_replay.cpp, perf_report.cpp): draw() keeps them sampled whatever the switch, never behind a gate)
    for phase in ("PROF_DRAW", "PROF_PROGRAM", "PROF_PIPE", "PROF_DESC", "PROF_CMDS"):
        if f"PROF_HOT({phase});" not in draw_fn:
            fail(f"draw() no longer times {phase} with PROF_HOT: the periodic replay-time line reports it")
    if "PROF_HOT_LEAN" in vk_draw:
        fail("vk_draw.cpp gates PROF_HOT (PROF_HOT_LEAN): the periodic replay-time line would report phases not measured")

    bind_lean = block(vk_draw, "bool bind_descriptors_lean(")
    for needle in ("wr.unbindable_image", "lean_words_same_store", "changed_stack[64]", "legacy_unbindable_image"):
        if needle not in bind_lean:
            fail("bind_descriptors_lean() is missing " + needle)
    # (the lean flag and the legacy scan refuse what bind_descriptors refuses: the same predicate, #3032's view rule too)
    legacy_bind = block(vk_draw, "bool bind_descriptors(VkCommandBuffer cmd, VkPipelineBindPoint bp, const Program& p) {")
    if "if (!w.pImageInfo[k].sampler || (!dev.null_descriptor && !w.pImageInfo[k].imageView)) return false;" not in legacy_bind:
        fail("bind_descriptors() refuses images differently: update draw_overhead_lean::image_unbindable to match")
    build = block(vk_draw, "void build_descriptors(const NvnState& s, const Program& p) {")
    if build.count("draw_overhead_lean::image_unbindable(") < 3:
        fail("build_descriptors() must mark DescWriter::unbindable_image at each combined image sampler it adds")

    route_h = (ROOT / "gpu" / "vk" / "upscale_route.h").read_text(encoding="utf-8")
    route_cpp = (ROOT / "gpu" / "vk" / "upscale_route.cpp").read_text(encoding="utf-8")
    if "inline std::atomic<int64_t> g_wanted_at" not in route_h or "wanted_fast()" not in route_h:
        fail("gpu/vk/upscale_route.h is missing g_wanted_at / wanted_fast()")
    if "g_wanted_at.store" not in route_cpp or "g_wanted_at.compare_exchange_weak" not in route_cpp:
        fail("gpu/vk/upscale_route.cpp does not maintain g_wanted_at")

    # Verify no LONGSHOT_SHADER_STAMP or protected header includes draw_overhead_lean.h or upscale_route.h.
    for rel in ("gpu/vk/vk_shader.cpp", "gpu/vk/vk_bank.cpp", "gpu/vk/vk_state.h", "gpu/vk/vk_internal.h", "gpu/vk/vk_api.h"):
        text = (ROOT / rel).read_text(encoding="utf-8")
        if "draw_overhead_lean.h" in text or "upscale_route.h" in text:
            fail(f"{rel} must not include draw_overhead_lean.h or upscale_route.h")


def cut_bind_functions():
    """vk_draw.cpp's own Pushed, lean_words_same_store, bind_descriptors_lean and bind_descriptors_ubo_delta, as the
    harness's @...@ pieces"""
    vk_draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    return {
        "@PUSHED@": block(vk_draw, "struct Pushed {"),
        "@LEAN_WORDS@": block(vk_draw, "inline int lean_words_same_store("),
        "@BIND_LEAN@": block(vk_draw, "bool bind_descriptors_lean("),
        "@BIND_UBO_DELTA@": block(vk_draw, "bool bind_descriptors_ubo_delta("),
    }


def harness_with(pieces):
    text = HARNESS
    for key, piece in pieces.items():
        text = text.replace(key, piece)
    return text


def compile_and_run(cxx, headers, hdr_dir, tmp_dir, name, harness):
    cpp = Path(tmp_dir) / f"{name}.cpp"
    exe = Path(tmp_dir) / (f"{name}.exe" if os.name == "nt" else name)
    cpp.write_text(harness, encoding="utf-8")
    cmd = [
        cxx,
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-missing-field-initializers",
        "-I",
        str(hdr_dir),
        "-I",
        str(ROOT / "gpu" / "vk"),
        "-I",
        str(headers),
        str(cpp),
        "-o",
        str(exe),
    ]
    c_res = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if c_res.returncode != 0:
        return "compile", f"compile failed ({cxx}):\n{c_res.stdout}\n{c_res.stderr}"
    r_res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    if r_res.returncode != 0:
        return "run", f"run failed ({cxx}):\n{r_res.stdout}\n{r_res.stderr}"
    return "pass", r_res.stdout.strip()


def run_for_compiler(cxx, headers):
    lean_src = (ROOT / "gpu" / "vk" / "draw_overhead_lean.h").read_text(encoding="utf-8")
    pieces = cut_bind_functions()
    with tempfile.TemporaryDirectory(prefix="vk-draw-overhead-lean-") as tmp:
        good_dir = Path(tmp) / "good_headers"   # (not "good": on Linux the program itself)
        good_dir.mkdir()
        (good_dir / "draw_overhead_lean.h").write_text(lean_src, encoding="utf-8")
        status, msg = compile_and_run(cxx, headers, good_dir, tmp, "good", harness_with(pieces))
        if status != "pass":
            fail(msg)
        print(f"[{cxx}] {msg}")

        for idx, (label, where, old, new) in enumerate(MUST_FAIL):
            mdir = Path(tmp) / f"mut_{idx}_headers"
            mdir.mkdir()
            hdr, mut_pieces = lean_src, dict(pieces)
            if where == "h":
                if lean_src.count(old) != 1:
                    fail(f"MUST_FAIL '{label}' anchor not found uniquely in gpu/vk/draw_overhead_lean.h")
                hdr = lean_src.replace(old, new, 1)
            else:
                holding = [key for key, piece in pieces.items() if old in piece]
                if len(holding) != 1 or pieces[holding[0]].count(old) != 1:
                    fail(f"MUST_FAIL '{label}' anchor not found uniquely in the functions cut from gpu/vk/vk_draw.cpp")
                mut_pieces[holding[0]] = pieces[holding[0]].replace(old, new, 1)
            (mdir / "draw_overhead_lean.h").write_text(hdr, encoding="utf-8")
            m_status, m_msg = compile_and_run(cxx, headers, mdir, tmp, f"mut_{idx}", harness_with(mut_pieces))
            if m_status == "pass":
                fail(f"MUST_FAIL '{label}' unexpectedly passed under {cxx}")
            if m_status == "compile":   # (a variant that does not build proves nothing about the checks: it must run and fail)
                fail(f"MUST_FAIL '{label}' does not compile, so no check caught it:\n{m_msg}")
        print(f"[{cxx}] all {len(MUST_FAIL)} MUST_FAIL variants caught")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--headers", type=Path, default=None)
    args = p.parse_args()
    headers = find_vulkan_headers(args.headers)
    if not headers:
        fail("Vulkan headers not found (pass --headers or set RX_CPM/LONGSHOT_VULKAN_HEADERS)")
    cxx = shutil.which(args.cxx) or args.cxx
    check_source_wiring()
    run_for_compiler(cxx, headers)
    print("PASS: RX_VK_DRAW_OVERHEAD_LEAN verified")


if __name__ == "__main__":
    main()
