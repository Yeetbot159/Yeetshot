"""Exercise the actual generic upscale fallback without Vulkan or a GPU.

Also Skip Upscaler Wait (HOS_FRAME_SKIP_TAIL) where the gameplay upscale's network does not translate (a GPU without
cooperative matrices): the temporal upscaler or FSR 3.1 draws it here, and upscale_stub notes its program for the frame
limiter's part, as dispatch does for the networks that translated; not with the row off or no program bound, and never
for a blit, a typed fallback or a movie's upscale. Before this, it was never noted there: the row did nothing.

python tests/test_upscale_fallback.py [--source gpu/vk/vk_draw.cpp] [--cxx clang++]
Use --cxx g++ on Linux, or --cxx cl in a configured Visual Studio compiler shell. No SDK needed.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = next(p for p in Path(__file__).resolve().parents if (p / 'gpu/vk/vk_draw.cpp').is_file())

PREFIX = r'''
#define _CRT_SECURE_NO_WARNINGS

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// Only the Vulkan declarations used by upscale_stub; no Vulkan SDK or runtime.
using VkCommandBuffer = uintptr_t;
using VkImage = uintptr_t;
using VkImageView = uintptr_t;
using VkPhysicalDevice = uintptr_t;
using VkFormat = uint32_t;
using VkFormatFeatureFlags = uint32_t;
using VkImageAspectFlags = uint32_t;
using VkImageType = uint32_t;
using VkImageViewType = uint32_t;
constexpr uint32_t VK_IMAGE_VIEW_TYPE_2D = 1;
using VkSampleCountFlagBits = uint32_t;
using VkImageLayout = uint32_t;
using VkFilter = uint32_t;
constexpr uint32_t VK_FORMAT_UNDEFINED = 0, VK_FORMAT_B10G11R11_UFLOAT_PACK32 = 122,
                   VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 = 123, VK_FORMAT_R8G8B8A8_UNORM = 37,
                   VK_FORMAT_R16G16B16A16_SFLOAT = 97;
constexpr uint32_t VK_IMAGE_TYPE_2D = 1, VK_IMAGE_ASPECT_COLOR_BIT = 1, VK_SAMPLE_COUNT_1_BIT = 1,
                   VK_IMAGE_LAYOUT_GENERAL = 1, VK_FILTER_LINEAR = 1;
constexpr uint32_t VK_FORMAT_FEATURE_BLIT_SRC_BIT = 1, VK_FORMAT_FEATURE_BLIT_DST_BIT = 2,
                   VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT = 4,
                   VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT = 8, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT = 16;
struct VkFormatProperties {
    VkFormatFeatureFlags optimalTilingFeatures{};
};
struct Subresource {
    uint32_t aspectMask{}, mipLevel{}, baseArrayLayer{}, layerCount{};
};
struct Offset {
    int32_t x{}, y{}, z{};
};
struct VkImageBlit {
    Subresource srcSubresource;
    Offset srcOffsets[2];
    Subresource dstSubresource;
    Offset dstOffsets[2];
};
constexpr int NVN_FORMAT_RGB9E5F = 64, NVN_FORMAT_R11G11B10F = 63;
constexpr unsigned NVN_TEXTURE_SWIZZLE_R = 2, NVN_TEXTURE_SWIZZLE_G = 3, NVN_TEXTURE_SWIZZLE_B = 4;
struct Desc {
    int target = 2, format = 64;
    unsigned width = 64, height = 32, depth = 1;
    unsigned swizzle_r = 2, swizzle_g = 3, swizzle_b = 4;
};
struct nvn_tex {
    Desc d;
    uint64_t gpu = 10, serial = 99;
};
struct nvn_view {};
struct NvnState {
    uint64_t tex[6][128]{}, img[6][32]{};
    struct { uint64_t serial = 7; struct { uint64_t data = 9; } sd[6]; } prog;   // (the bound program: rx_nvn.h nvn_prog's two fields read)
    bool has_prog = true;
};
struct Texture {
    VkImage image = (VkImage)11;
    VkFormat format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    unsigned width = 64, height = 32, depth = 1, layers = 1, levels = 1, skip = 0;
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    bool bc = false;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
};
Texture src, dst;
nvn_tex source, destination;
bool override_view = false, movie = false, pipeline_ok = true;
bool psycho = false;
bool missing_storage = false, missing_sample = false, missing_linear = false;
bool missing_input_view = false, missing_output_view = false;
unsigned blits = 0, typed_calls = 0, views = 0, movie_calls = 0, writes = 0, gameplay_logs = 0, gameplay_warnings = 0;
unsigned full_size_logs = 0;
struct {
    VkPhysicalDevice physical{};
} dev;
void cs_slot_counts(const NvnState &, uint32_t *t, uint32_t *i) { *t = *i = 1; }
bool texture_of(int h, nvn_tex *t, nvn_view *v, bool *hv) {
    assert(h == 1 || h == 2);
    *t = h == 1 ? source : destination;
    *v = {};
    *hv = override_view;
    return true;
}
Texture *texture_get(const nvn_tex *t, bool) { return t->gpu == 10 ? &src : &dst; }
void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice, VkFormat format, VkFormatProperties *p) {
    p->optimalTilingFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                               VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                               VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    if (missing_storage && (format == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || format == VK_FORMAT_R16G16B16A16_SFLOAT))
        p->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    if (missing_sample && format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)
        p->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (missing_linear && format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)
        p->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
}
void end_pass(VkCommandBuffer) {}
// (the temporal upscaler, off here but in the stand-in cases: upscale_stub offers it the frame first, vk_draw.cpp
// temporal_rejected_network, which then draws the gameplay upscale in place of a network that did not translate)
bool temporal_draws = false;
bool temporal_wanted() { return temporal_draws; }
bool temporal_spatial() { return false; }
bool scene_rgba16f() { return psycho; }
namespace fsr3_inputs { bool wanted() { return false; } }   // (FSR 3.1, off here too)
// (the mods' World roots' depth test: wanted only in the world-depth case, given the pass's scene and picture)
bool world_depth = false;
unsigned world_depth_calls = 0;
bool world_depth_wanted() { return world_depth; }
void temporal_world_depth(VkCommandBuffer, bool known, const Texture *in, const Texture *out, uint32_t out_level) {
    assert(!known && in == &src && out == &dst && out_level == 0);
    world_depth_calls++;
}
static bool temporal_rejected_network(VkCommandBuffer, uint64_t, Texture *, const nvn_tex *, Texture *, const nvn_tex *) {
    return temporal_draws;
}
// (HOS_FRAME_SKIP_TAIL, vk_replay.cpp: the row, and the gameplay upscale's program noted for the frame limiter's part)
bool row_on = true;
unsigned notes = 0;
uint64_t noted_serial = 0, noted_code = 0;
bool skip_tail_on() { return row_on; }
void skip_tail_note_upscale(uint64_t serial, uint64_t code) { notes++, noted_serial = serial, noted_code = code; }
thread_local Texture *stub_picture = nullptr;   // (vk_draw.cpp: the output upscale_stub notes for frame generation's HUD mark)
thread_local Texture *stub_input = nullptr;     // (and its input, for the Sharpness row's depth)
static bool sharpen_depth_wanted() { return false; }   // (vk_sharpen.h)
static bool scene_takers_no_engine() { return false; }   // (vk_draw.cpp: the picture noted for them, test_gfx_world.py)
static bool temporal_sharpen_pair(VkFormat, VkFormat) { return false; }
static void temporal_note_picture(const Texture *, uint32_t) {}
void full_barrier(VkCommandBuffer) {}
bool dump_on() { return false; }
void logf(const char *format, ...) {
    if (std::strstr(format, "gameplay RGB9E5 upscale uses the typed fallback"))
        gameplay_logs++;
    if (std::strstr(format, "gameplay RGB9E5 upscale unavailable"))
        gameplay_warnings++;
    if (std::strstr(format, "full-size network 9dc98871eb7fc101 is drawn by the typed fallback"))
        full_size_logs++;
}
void texture_written(Texture *t) {
    assert(t == &dst);
    writes++;
}
void dump_image(VkCommandBuffer, Texture *, unsigned, unsigned, const char *) {}
bool movie_upscale(VkCommandBuffer, uint64_t, uint64_t, Texture *) {
    movie_calls++;
    return movie;
}
bool gameplay_network(uint64_t key) {
    return key == 0xfd029a317a9a4b94ull || key == 0x9dc98871eb7fc101ull;
}
enum class ViewUse { Sample, Storage };
VkImageView texture_view(Texture *t, const nvn_tex *, const nvn_view *v, VkImageViewType type,
                         ViewUse use, VkFormat *f, VkFormat forced = VK_FORMAT_UNDEFINED) {
    assert(!v && type == VK_IMAGE_VIEW_TYPE_2D);
    views++;
    if (t == &src) {
        assert(use == ViewUse::Sample && forced == (psycho ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_UNDEFINED));
        *f = psycho ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
        return missing_input_view ? 0 : (VkImageView)101;
    }
    assert(t == &dst && use == ViewUse::Storage && forced == (psycho ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_B10G11R11_UFLOAT_PACK32));
    *f = psycho ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    return missing_output_view ? 0 : (VkImageView)102;
}
static bool typed_upscale(VkCommandBuffer, VkImageView input, VkImageView output, Texture *t,
                          uint32_t level, uint64_t, const char *, bool temporal) {
    assert(input == (VkImageView)101 && output == (VkImageView)102 && t == &dst && level == 0 &&
           temporal == psycho);
    typed_calls++;
    return pipeline_ok;
}
// (a fixed share's network left out: vk_draw.cpp fixed_share_upscale, FSR 1 EASU; false gives it to typed_upscale)
unsigned aa_calls = 0;
bool aa_ok = true;
static bool fixed_share_upscale(VkCommandBuffer, VkImageView input, VkImageView output, const Texture *in, Texture *out) {
    assert(input == (VkImageView)101 && output == (VkImageView)102 && in == &src && out == &dst && !psycho);
    aa_calls++;
    return aa_ok;
}
void vkCmdBlitImage(VkCommandBuffer, VkImage a, VkImageLayout al, VkImage b, VkImageLayout bl,
                    uint32_t n, const VkImageBlit *r, VkFilter filter) {
    assert(a == src.image && b == dst.image && al == VK_IMAGE_LAYOUT_GENERAL &&
           bl == VK_IMAGE_LAYOUT_GENERAL && n == 1 && filter == VK_FILTER_LINEAR);
    assert(r->srcSubresource.mipLevel == 0 && r->srcSubresource.baseArrayLayer == 0 &&
           r->dstSubresource.mipLevel == 0 && r->dstSubresource.baseArrayLayer == 0);
    assert(r->srcOffsets[1].x == (int32_t)src.width && r->srcOffsets[1].y == (int32_t)src.height &&
           r->dstOffsets[1].x == (int32_t)dst.width && r->dstOffsets[1].y == (int32_t)dst.height);
    blits++;
}
// (the FPS counter footer's record, upscale_route.h: nobody reads it here, so nothing is published for it)
namespace upscale_route { enum class Route { Network, StandIn, Blit, Engine, Stretch }; }
namespace upscaler_rows { enum { GAME = 0 }; }
static void route_publish(upscale_route::Route, bool, const Texture *, const Texture *, uint32_t, int = 0, bool = false) {}
'''
SUFFIX = r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    const std::string mode = argv[1];
    uint64_t key = 0x0775215f8da720e6ull;
    destination.gpu = 20;
    destination.d.format = 63;
    destination.d.width = 128;
    destination.d.height = 64;
    dst.width = 128;
    dst.height = 64;
    dst.image = (VkImage)22;
    if (mode == "r11" || mode == "fd-r11")
        source.d.format = 63;
    if (mode == "movie") {
        dst.format = VK_FORMAT_R8G8B8A8_UNORM;
        movie = true;
    }
    if (mode == "view" || mode == "fd-view")
        override_view = true;
    if (mode == "world-depth")
        world_depth = true;
    if (mode == "skip")
        src.skip = 1;
    if (mode == "mip")
        src.levels = 2;
    if (mode == "swizzle")
        source.d.swizzle_r = 4;
    if (mode.compare(0, 2, "fd") == 0)
        key = 0xfd029a317a9a4b94ull;
    if (mode.compare(0, 3, "9dc") == 0)
        key = 0x9dc98871eb7fc101ull;
    // (an output of the input's size: the full-size pass at 100% Render resolution reads the 3D at the picture's own size;
    // "same" alone is another program's pass of that shape, which is no upscale)
    if (mode.find("same") != std::string::npos) {
        destination.d.width = dst.width = 64;
        destination.d.height = dst.height = 32;
    }
    if (mode == "same-fd")
        key = 0xfd029a317a9a4b94ull;
    if (mode == "9dc-same-r11")
        source.d.format = 63;
    if (mode == "9dc-smaller") {
        destination.d.width = dst.width = 32;
        destination.d.height = dst.height = 16;
    }
    if (mode == "pipeline-failure" || mode == "fd-pipeline-failure")
        pipeline_ok = false;
    if (mode == "pipeline-failure" || mode == "aa-failure")
        aa_ok = false;
    if (mode == "other")   // (a program that is no fixed share's network nor a gameplay one: the plain stretch)
        key = 0x0123456789abcdefull;
    // (each fixed share's key: 67%, 58%, 50%, and 33% as the default; and 50%'s with its last bit off: the plain stretch)
    if (mode == "k67")
        key = 0x6676619641320ba7ull;
    if (mode == "k58")
        key = 0xf10782f9e58b6a7cull;
    if (mode == "k50")
        key = 0x72ba090c70fe2614ull;
    if (mode == "near50")
        key = 0x72ba090c70fe2615ull;
    if (mode == "no-storage" || mode == "fd-no-storage" || mode == "9dc-same-no-storage")
        missing_storage = true;
    if (mode == "no-e5-sample" || mode == "fd-no-e5-sample")
        missing_sample = true;
    if (mode == "no-e5-linear" || mode == "fd-no-e5-linear")
        missing_linear = true;
    if (mode == "null-input-view" || mode == "fd-null-input-view")
        missing_input_view = true;
    if (mode == "null-output-view" || mode == "fd-null-output-view")
        missing_output_view = true;
    NvnState state;
    state.tex[5][0] = 1;
    state.img[5][0] = 2;
    // (the gameplay upscale drawn by the temporal upscaler or FSR 3.1 in place of a network that did not translate: noted for
    // Skip Upscaler Wait, with the bound program's serial and code, while the row is on and a program is bound)
    if (mode.rfind("stand-in", 0) == 0) {
        temporal_draws = true;
        row_on = mode != "stand-in-row-off";
        state.has_prog = mode != "stand-in-no-prog";
        assert(upscale_stub((VkCommandBuffer)5, state, key));
        assert(blits == 0 && typed_calls == 0 && movie_calls == 0);
        const unsigned want = mode == "stand-in" ? 1u : 0u;
        if (notes != want) {
            printf("RED: %s: the gameplay upscale drawn in place of its network is %snoted for Skip Upscaler Wait\n", mode.c_str(),
                   notes ? "" : "not ");
            return 9;
        }
        assert(!want || (noted_serial == 7 && noted_code == 9));
        printf("PASS: %s\n", mode.c_str());
        return 0;
    }
    if (mode.find("psycho") == 0) {
        psycho=true;key=0xfd029a317a9a4b94ull;
        src.format=dst.format=VK_FORMAT_R16G16B16A16_SFLOAT;
        if(mode=="psycho-mixed")src.format=VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        if(mode=="psycho-view")override_view=true;
        if(mode=="psycho-mip")src.levels=2;
        if(mode=="psycho-swizzle")source.d.swizzle_r=4;
        if(mode=="psycho-no-storage")missing_storage=true;
        if(mode=="psycho-pipeline-failure")pipeline_ok=false;
        if(mode=="psycho-null-input")missing_input_view=true;
        if(mode=="psycho-null-output")missing_output_view=true;
        const bool success=mode=="psycho";
        assert(upscale_stub((VkCommandBuffer)5,state,key)==success);
        assert(blits==0 && writes==(success?1u:0u));
        assert(typed_calls==((success || mode=="psycho-pipeline-failure")?1u:0u));
        assert(notes==0);
        printf("PASS: %s\n",mode.c_str());return 0;
    }
    if (mode == "same" || mode == "9dc-smaller") {   // (no upscale: left to the caller, nothing written)
        assert(!upscale_stub((VkCommandBuffer)5, state, key));
        assert(writes == 0 && blits == 0 && typed_calls == 0 && full_size_logs == 0);
        printf("PASS: %s\n", mode.c_str());
        return 0;
    }
    if (!upscale_stub((VkCommandBuffer)5, state, key)) {
        printf("RED: %s: upscale_stub turned the pass away, its output never written\n", mode.c_str());
        return 8;
    }
    assert(full_size_logs == (mode == "9dc" || mode == "9dc-same" ? 1u : 0u));
    assert(world_depth_calls == (mode == "world-depth" ? 1u : 0u));
    // (the default key, 0775215f8da720e6, is the 33% network's: a fixed share's, which fixed_share_upscale draws)
    const bool fixed_share_path = mode == "captured" || mode == "world-depth" || mode == "k67" || mode == "k58" ||
                                  mode == "k50" || mode == "aa-failure" || mode == "pipeline-failure";
    if (aa_calls != (fixed_share_path ? 1u : 0u)) {
        printf("RED: %s: fixed_share_upscale called %u times\n", mode.c_str(), aa_calls);
        return 9;
    }
    if (mode == "captured" || mode == "world-depth" || mode == "k67" || mode == "k58" || mode == "k50") {
        assert(typed_calls == 0 && views == 2 && blits == 0 && writes == 1 && gameplay_logs == 0 && gameplay_warnings == 0);
    } else if (mode == "aa-failure" || mode == "other" || mode == "near50" || mode == "fd" || mode == "9dc" || mode == "9dc-same" ||
               mode == "same-fd") {
        if (typed_calls != 1 || views != 2 || blits != 0) {
            puts("RED: RGB9E5 input still used physical-format blit");
            return 7;
        }
        assert(writes == 1);
        assert(gameplay_logs == (mode == "fd" || mode == "same-fd" ? 1u : 0u) && gameplay_warnings == 0);
    } else if (mode == "movie") {
        assert(movie_calls == 1 && typed_calls == 0 && blits == 0 && writes == 1);
    } else if (mode == "pipeline-failure" || mode == "fd-pipeline-failure") {
        assert(typed_calls == 1 && views == 2 && blits == 1 && writes == 1);
    } else if (missing_input_view || missing_output_view) {
        assert(typed_calls == 0 && views == 2 && blits == 1 && writes == 1);
    } else {
        assert(typed_calls == 0 && views == 0 && blits == 1 && writes == 1);
    }
    if (mode == "fd-view" || mode == "fd-pipeline-failure" || mode == "fd-no-storage" ||
        mode == "fd-no-e5-sample" || mode == "fd-no-e5-linear" ||
        mode == "fd-null-input-view" || mode == "fd-null-output-view" || mode == "9dc-same-no-storage")
        assert(gameplay_warnings == 1 && gameplay_logs == 0);
    if (mode == "fd-r11" || mode == "9dc" || mode == "9dc-same" || mode == "9dc-same-r11")
        assert(gameplay_warnings == 0 && gameplay_logs == 0);
    assert(notes == 0);   // (a blit, a typed fallback or a movie's upscale is no gameplay upscale of the row's)
    printf("PASS: %s\n", mode.c_str());
}
'''

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=ROOT / 'gpu/vk/vk_draw.cpp')
    parser.add_argument('--cxx', default='clang++')
    args = parser.parse_args()
    draw = args.source.read_text(encoding='utf-8')
    body = block(draw, 'bool upscale_stub(')
    if 'bool fixed_share_network(uint64_t key)' in draw:   # (which keys fixed_share_upscale takes, as the source says)
        body = block(draw, 'bool fixed_share_network(uint64_t key)') + '\n' + body
    env = os.environ.copy()
    with tempfile.TemporaryDirectory(prefix='upscale-fallback-') as tmp:
        tmp = Path(tmp)
        source = tmp / 'check.cpp'
        exe = tmp / ('check.exe' if os.name == 'nt' else 'check')
        source.write_text(PREFIX + body + SUFFIX, encoding='utf-8')
        if Path(args.cxx).name.lower() in ('cl', 'cl.exe', 'clang-cl', 'clang-cl.exe'):
            command = [args.cxx, '/nologo', '/std:c++20', "/FI" + ENV_ON_H, '/EHsc', '/UNDEBUG', str(source),
                       '/Fo' + str(tmp / 'check.obj'), '/Fe' + str(exe)]
            cwd = tmp
        else:
            command = [args.cxx, '-std=c++20', '-include', ENV_ON_H, '-UNDEBUG', str(source), '-o', str(exe)]
            cwd = None
        subprocess.run(command, cwd=cwd, env=env, check=True)
        cases = ('captured', 'world-depth', 'k67', 'k58', 'k50', 'near50', 'aa-failure', 'other', 'r11', 'movie', 'view', 'skip', 'mip', 'swizzle', 'fd', 'fd-r11',
                 'fd-view', 'fd-pipeline-failure', 'fd-no-storage', 'fd-no-e5-sample',
                 'fd-no-e5-linear', 'fd-null-input-view', 'fd-null-output-view', '9dc',
                 '9dc-same', '9dc-same-r11', '9dc-same-no-storage', '9dc-smaller', 'same-fd', 'same',
                 'pipeline-failure', 'no-storage', 'no-e5-sample', 'no-e5-linear',
                 'null-input-view', 'null-output-view', 'psycho', 'psycho-mixed', 'psycho-view', 'psycho-mip',
                 'psycho-swizzle', 'psycho-no-storage', 'psycho-pipeline-failure', 'psycho-null-input', 'psycho-null-output',
                 'stand-in', 'stand-in-row-off', 'stand-in-no-prog')
        for case in cases:
            subprocess.run([str(exe), case], env=env, check=True)

if __name__ == '__main__':
    main()
