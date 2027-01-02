"""Builds longshot_d3d12.dll, the Direct3D 12 back end (docs/d3d12.md), with llvm-mingw: Windows only. Python's standard library
only. scripts/dev.py d3d12 runs it through the PC's job queue and checks the DLL's export.

    python -I gpu/d3d12/build.py --out DIR [--mingw DIR] [--cpm DIR] [--jobs N]

--mingw: the llvm-mingw folder (default LONGSHOT_MINGW, which scripts/dev.py's environment sets). --cpm: the CPM
packages, for the SPIR-V headers and Microsoft's D3D12 headers (default RX_CPM, set there too; LONGSHOT_DIRECTX_HEADERS
names the D3D12 headers' folder where the packages have none: directx_headers).

The DLL has the translator in it: Eden's shader recompiler with its SPIR-V back end and sirit (gpu/vk/eden, gpu/vk/sirit),
and suyu's unswizzle and ASTC decoder (gpu/third_party/suyu/video_core/textures), built as the Vulkan back end builds them
(nx2/build.py vk_sources, tp_vflags), to objects of their own in DIR/obj/tp. And the Insert menu whole, as the
Vulkan back end builds it (nx2/build.py): gpu/vk/vk_menu.cpp, its model and modules with their hooks, its translations, the
bug report, the gameplay upscale's route and the FPS counter's measurements (vk_fps.cpp) with the performance summary they
feed (perf_report.cpp, its curl sender perf_curl.cpp and perf_os_win.cpp: the launcher's Send performance statistics), with
this folder's files that answer what it asks (d3d_menu_stubs.cpp) and draw it (d3d_ui_game.cpp), in DIR/obj/menu (the
Vulkan and VMA headers from the CPM packages, for the types its headers name:
nothing of Vulkan's is called); Dear ImGui's core (third_party/imgui) in DIR/obj/imgui; zstd's decoder (third_party/zstd: the
game's own menu font, read from the player's files) in DIR/obj/zstd; the bundled fonts (nx2/ui_fonts.py), the logo's header
(nx2/logo_rgba.py) and the version (nx2/version.py, vk_version.cpp alone) in DIR/obj/gen. The back end's own objects go to
DIR/obj. An object is compiled again when its source, a header it may include or its flags are newer than it: a change to
this script that leaves the translator's flags alone does not compile its 165 files again. The linker's map goes beside the DLL
(longshot_d3d12.map), for the profilers (scripts/perf.py --maps), as longshot_vk.map does for the Vulkan back end.
"""
import argparse
import concurrent.futures
import hashlib
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
GPU = os.path.join(ROOT, "gpu")
VK = os.path.join(GPU, "vk")
NX2 = os.path.join(HERE, "tools")   # (nx2/'s helpers this build reads, carried: longshot-builder replaced nx2/)
IMGUI = os.path.join(ROOT, "third_party", "imgui")
ZSTD = os.path.join(ROOT, "third_party", "zstd", "lib")
DLL = "longshot_d3d12.dll"
TRIPLE = ["--target=x86_64-w64-mingw32"]
# (every compile's: the checkout's folder written as "." where an object keeps a source's path, __FILE__ in the
# translator's checks, so the DLL names no folder of the PC that built it, as longshot-builder's -ffile-prefix-map does)
# (-femulated-tls: the UWP loader gives one module its own thread-local slot and the game module takes it; the back end's
# thread_local data is emulated instead, so it needs no PE TLS directory and loads beside the game module)
TARGET = TRIPLE + ["-ffile-prefix-map=%s=." % ROOT, "-femulated-tls"]
# (Mesa's spirv_to_dxil interface: the DLL is loaded at run time, nothing of Mesa's is linked)
MESA_HEADERS = os.path.join(ROOT, "third_party", "mesa-spirv-to-dxil", "include")
# (Intel's MIT XeSS headers, for their types: d3d_xess.cpp loads the player's libxess.dll at run time, nothing of Intel's is
# linked)
XESS_HEADERS = os.path.join(ROOT, "third_party", "xess", "inc")
# (Intel's XeSS Frame Generation headers, which carry Intel's proprietary notice and are never in the repository: in the folder
# scripts/fetch.py xefg fetches them into, LONGSHOT_XEFG_SDK (dev.py's builds set it when the development folder's sdk/xefg
# has them). With them on the include path d3d_xefg.cpp is the frame generation (__has_include), without them it says there
# is none. Its libraries are loaded at run time, as XeSS's)
XEFG_HEADER = os.path.join("inc", "xess_fg", "xefg_swapchain_d3d12.h")


def xefg_headers():
    """The XeSS-FG headers' include folder (LONGSHOT_XEFG_SDK's inc/), or None when they are not there"""
    sdk = os.environ.get("LONGSHOT_XEFG_SDK", "")
    return os.path.join(sdk, "inc") if sdk and os.path.isfile(os.path.join(sdk, XEFG_HEADER)) else None

# (what Eden's code takes for granted, which newer C++ libraries bring in by themselves: nx2/build.py's vflags, issue 48)
FORCED = ["-include", "algorithm", "-include", "cstdio", "-include", "cstdlib", "-include", "cstring", "-include", "functional",
          "-include", "string", "-include", "vector"]


def translator_includes(spirv_headers):
    """The translator's include folders, in nx2/build.py's order (Eden's recompiler before suyu's root: suyu has its own
    shader_recompiler/ headers, of another layout)"""
    return [os.path.join(VK, "compat"), os.path.join(GPU, "compat"), os.path.join(VK, "eden"),
            os.path.join(GPU, "third_party", "suyu"), os.path.join(VK, "sirit", "include"), os.path.join(VK, "sirit", "src"),
            os.path.join(spirv_headers, "include"), os.path.join(spirv_headers, "include", "spirv", "unified1")]


def tp_flags(spirv_headers):
    """The translator's flags: the Vulkan back end's tp_vflags, without the Vulkan, VMA and back-end folders it does not read"""
    return TARGET + ["-march=x86-64-v3", "-ffp-contract=off"] + FORCED + [
        "-std=c++20", "-O2", "-g0", "-DNDEBUG", "-Wno-everything", "-DVK_NO_PROTOTYPES", "-DMKWVK_BUILDING", "-DMKWVK_INCLUDES=2"] + \
        ["-I" + d for d in translator_includes(spirv_headers)]


def own_flags(spirv_headers):
    """The back end's own flags: its warnings on, the headers it shares with the translator as system headers (theirs off), and
    the translator's stamp"""
    return TARGET + ["-isystem", os.path.join(DX_HEADERS, "directx"), "-isystem", DX_HEADERS, "-isystem", MESA_HEADERS,
                     "-isystem", XESS_HEADERS, "-isystem", VK, "-isystem", ZSTD] + \
        (["-isystem", xefg_headers()] if xefg_headers() else []) + \
        [f for d in translator_includes(spirv_headers) for f in ("-isystem", d)] + FORCED + [
        "-fms-extensions", "-D_CRT_SECURE_NO_WARNINGS", "-std=c++20", "-O2", "-g0", "-DNDEBUG", "-DMKWVK_BUILDING",
        "-DLONGSHOT_D3D12_SHADER_STAMP=0x%sull" % shader_stamp(),
        "-Wall", "-Wno-missing-field-initializers", "-Wno-unused-function"]


# (what drives the translator here, after nx2/translator_files.py's folders: the program cache's stamp. d3d_progcache.cpp too, which
# reads and writes the records: a record made by another build's code is not read)
STAMPED = ("d3d_shader.cpp", "d3d_shader.h", "d3d_code.h", "d3d_bank.cpp", "d3d_progcache.cpp", "d3d_pointer_table.h", "d3d_dxil_hash.h")


def as_stamped(text):
    """A STAMPED file's text (bytes) as its stamp reads it: a line that ends in `// stamp: <text>` counts as <text>, what stood
    there before (nothing: a line that was not). For a change that cannot alter a shader or how the cache keeps it, such as what
    a translation takes of memory: each new stamp has every player's console make all its shaders again, at the first load after
    the update, where its memory is tightest (issue 33). Taken out with the next change that does alter them"""
    return re.sub(rb"(?m)^.*//[ ]stamp:(.*)$", rb"\1", text)


def shader_stamp():
    """LONGSHOT_D3D12_SHADER_STAMP's 16 hex digits: the translator's sources (gpu/vk's eden, sirit and compat folders, as
    nx2/translator_files.py has them) and what drives it here (STAMPED). The program cache (d3d_progcache.cpp) is dropped whole
    when one changes, and translator_stamp (d3d_shader.cpp) adds what the translator is told of the GPU and the environment.
    A C or C++ file by its tokens, as the Vulkan back end's stamp reads it (translator_files.normal): a comment, a blank line
    or indentation leaves the stamp, as it leaves the compiled translator, and so does a line as_stamped reads as it was
    (tests/test_d3d12_shader_stamp.py)"""
    sys.path.insert(0, NX2)
    try:
        import translator_files
    finally:
        sys.path.remove(NX2)
    found = [os.path.join(d, f) for top in ("eden", "sirit", "compat") for d, _, fs in os.walk(os.path.join(VK, top)) for f in fs]
    h = hashlib.sha1(usedforsecurity=False)
    for f in sorted(found) + [os.path.join(HERE, n) for n in STAMPED]:
        rel = os.path.relpath(f, GPU).replace("\\", "/")
        with open(f, "rb") as src:
            h.update(rel.encode() + translator_files.normal(rel, as_stamped(src.read().replace(b"\r\n", b"\n"))))
    return h.hexdigest()[:16]


# (its C++ runtime inside, as the Vulkan back end's: no DLLs of the toolchain beside the game)
LINK = TRIPLE + ["-fuse-ld=lld", "-static", "-shared"]
LIBS = ["-ld3d12", "-ldxgi", "-ldxguid", "-luser32", "-lole32"]


# (the Insert menu's files of gpu/vk beside its modules: as the Vulkan back end builds them, less Vulkan; and the performance
# summary the FPS counter feeds, with its sender)
MENU_VK = ("vk_menu.cpp", "vk_menu_i18n.cpp", "menu_model.cpp", "vk_bug_report.cpp", "upscale_route.cpp", "vk_fps.cpp",
           "perf_report.cpp", "perf_curl.cpp", "perf_os_win.cpp")
# (main removed the Insert menu's C++ side (gpu/vk/menu + Dear ImGui): the back end stubs the menu (d3d_menu_stubs.cpp) and
# still reuses the Vulkan back end's measurement files that do not draw the menu. perf_report.cpp reads Vulkan device
# properties and main's perf senders moved to the Rust launcher, so the back end stubs those too (d3d_perf_stubs.cpp))
SHARED_VK = ("upscale_route.cpp", "vk_fps.cpp")
# (Dear ImGui's core: no backend of its own, d3d_ui_game.cpp draws its lists. As nx2/build.py builds it: no shell, no Win32
# clipboard or IME, no demo windows or debug tools)
IMGUI_SOURCES = ("imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp")
IMGUI_DEFINES = ["-DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS", "-DIMGUI_DISABLE_WIN32_FUNCTIONS", "-DIMGUI_DISABLE_DEMO_WINDOWS",
                 "-DIMGUI_DISABLE_DEBUG_TOOLS"]
# (zstd's decoder, as nx2/build.py zstd_jobs builds it)
ZSTD_SOURCES = ("common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c")


def own_sources():
    return sorted(os.path.join(HERE, f) for f in os.listdir(HERE) if f.endswith(".cpp"))


def menu_sources():
    """The Vulkan back end's files this back end reuses without the Insert menu (the FPS counter's measurements, the
    performance summary they feed, the gameplay upscale's route): gpu/vk/menu and Dear ImGui are gone from main, and the
    game side owns the menu, so the back end stubs its own (d3d_menu_stubs.cpp, in own_sources)"""
    return [os.path.join(VK, f) for f in SHARED_VK]


def menu_flags(spirv_headers, vulkan_headers, vma_headers):
    """The shared Vulkan back end files' flags: the back end's own (without the translator's stamp: no such file reads it),
    with gpu/vk on the include path and the Vulkan and VMA headers for the types they name"""
    return [f for f in own_flags(spirv_headers) if not f.startswith("-DLONGSHOT_D3D12_SHADER_STAMP")] + [
        "-I" + VK, "-isystem", os.path.join(vulkan_headers, "include"), "-isystem",
        os.path.join(vma_headers, "include"), "-Wno-unused-variable", "-Wno-unused-but-set-variable"]


def menu_headers(spirv_headers):
    """What the shared Vulkan back end files may include: gpu/vk's own headers and the back end's own"""
    out = [os.path.join(VK, f) for f in os.listdir(VK) if f.endswith(".h")]
    out += [os.path.join(VK, "compat", f) for f in ("longshot_env.h", "longshot_redact.h")]
    return out + own_headers(spirv_headers)


def imgui_flags():
    return TARGET + ["-march=x86-64-v3", "-std=c++20", "-O2", "-g0", "-DNDEBUG", "-Wno-everything", "-I" + IMGUI] + IMGUI_DEFINES


def zstd_flags():
    return TARGET + ["-march=x86-64-v3", "-O2", "-g0", "-DNDEBUG", "-Wno-everything", "-DZSTD_DISABLE_ASM",
                     "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0"]


def generated(gen_dir):
    """The build's own files in gen_dir: the bundled fonts (nx2/ui_fonts.py) and the logo's header (nx2/logo_rgba.py), each
    written only when it changes; and the version's define (nx2/version.py)"""
    sys.path.insert(0, NX2)
    try:
        import logo_rgba
        import ui_fonts
        import version
    finally:
        sys.path.remove(NX2)
    os.makedirs(gen_dir, exist_ok=True)
    fonts = os.path.join(gen_dir, "ui_fonts.cpp")
    ui_fonts.write(fonts)
    logo_rgba.write(os.path.join(gen_dir, "longshot_logo.h"))
    return fonts, version.define(ROOT)


SUYU_TEXTURES = os.path.join(GPU, "third_party", "suyu", "video_core", "textures")


def translator_sources():
    """The translator, and suyu's unswizzle and ASTC decoder (the textures' uploads), as nx2/build.py vk_sources has them"""
    out = []
    for sub in ("eden", os.path.join("sirit", "src")):
        for d, _, files in os.walk(os.path.join(VK, sub)):
            out += [os.path.join(d, f) for f in files if f.endswith(".cpp")]
    out += [os.path.join(SUYU_TEXTURES, f) for f in ("decoders.cpp", "astc.cpp")]
    return sorted(out)


def tp_name(src):
    """A translator object's name: its path under gpu/vk (suyu's, under gpu), with _ for the separators"""
    under = os.path.relpath(src, VK)
    return (under if not under.startswith("..") else os.path.relpath(src, GPU)).replace(os.sep, "_")


def tree(*roots, ends=(".h", ".hpp", ".inc", ".def")):
    return [os.path.join(d, f) for r in roots for d, _, fs in os.walk(r) for f in fs if f.endswith(ends)]


def translator_headers(spirv_headers):
    return tree(os.path.join(VK, "eden"), os.path.join(VK, "sirit"), os.path.join(VK, "compat"), os.path.join(GPU, "compat"),
                os.path.join(GPU, "third_party", "suyu", "common"), os.path.join(GPU, "third_party", "suyu", "shader_recompiler"),
                os.path.join(GPU, "third_party", "suyu", "video_core"), os.path.join(spirv_headers, "include"))


def own_headers(spirv_headers):
    """What the back end's objects depend on besides their sources: this folder's headers, the seam's and the shared ones they
    include, the vendored ones, and the translator's"""
    out = [os.path.join(HERE, f) for f in os.listdir(HERE) if f.endswith((".h", ".inc"))]
    out += tree(os.path.join(HERE, "shaders"))   # (back_diff_comp_spv.h)
    out += [os.path.join(VK, f) for f in ("vk_api.h", "vk_present_rect.h", "switches.h", "switches.def", "vk_paths.h",
                                          "hold_gpu.h", "page_table_census.h", "auto_settings.h", "xess_rules.h",
                                          "scene_camera.h", "dlss_math.h", "fsr3_math.h", "dlss_checks.h", "temporal_jitter.h",
                                          "vk_fps.h", "fps_stats.h", "perf_report.h", "perf_report_schema.h",
                                          "ui_draw.h", "vk_ui_keys.h", "vk_ui_fonts.h", "vk_game_font.h",
                                          "upscaler_rows.h", "upscale_route.h")]
    out += [os.path.join(VK, "settings", "fog_settings.h"), os.path.join(ROOT, "game", "game.h"),
            os.path.join(ROOT, "game", "phases.h"), os.path.join(ROOT, "game", "settings_abi.h"),
            os.path.join(ROOT, "game", "settings_caps.h")]   # (d3d_fog.cpp, d3d_settings.h: game.h and what it includes)
    out += tree(ZSTD) + tree(os.path.join(ROOT, "third_party", "stb"))
    out.append(os.path.join(VK, "shaders", "movie_upscale_comp_spv.h"))   # (d3d_draw.cpp's upscale stand-in)
    out += [os.path.join(VK, "shaders", f) for f in ("fixed_share_upscale_comp_spv.h", "sharpen_comp_spv.h")]   # (d3d_upscale.cpp's)
    out.append(os.path.join(VK, "shaders", "hdr_encode_comp_spv.h"))   # (d3d_hdr.cpp's)
    out += [os.path.join(VK, "shaders", f) for f in ("dlss_prep_comp_spv.h", "dlss_out_comp_spv.h")]   # (d3d_temporal.cpp's)
    out += [os.path.join(VK, "shaders", f) for f in os.listdir(os.path.join(VK, "shaders")) if f.startswith("fsr3_")]   # (d3d_fsr3.cpp's)
    out += [os.path.join(VK, f) for f in ("mod_world.h", "world_depth.h", "world_layer.h", "world_list.h", "world_models.h")]   # (d3d_world.cpp's)
    out += [os.path.join(VK, "shaders", f + "_spv.h") for f in ("world_vert", "world_frag", "model_vert", "model_frag")]
    out += [os.path.join(VK, f) for f in ("fx_list.h", "fx_depth.h", "fx_spirv.h", "mod_gfx.h", "world_depth.h")]   # (d3d_effects.cpp's)
    out += [os.path.join(VK, "shaders", f) for f in ("fx_copy_frag_spv.h", "fx_load_comp_spv.h", "fx_store_comp_spv.h")]
    out += [os.path.join(GPU, "render", f) for f in ("rx_nvn.h", "nvn_api.h")]
    xefg = [d for d in [xefg_headers()] if d]
    return out + tree(DX_HEADERS, MESA_HEADERS, XESS_HEADERS, *xefg) + translator_headers(spirv_headers)


def flags_stamp(path, flags):
    """A file with the flags in it, written again (so newer) only when they change: what the objects made with them depend on,
    in place of this script"""
    text = "\n".join(flags) + "\n"
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return os.path.getmtime(path)
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return os.path.getmtime(path)


def cpm_package(cpm, name):
    """The newest version of a CPM package (nx2/build.py cpm_package), or None"""
    d = os.path.join(cpm, name)
    return os.path.join(d, sorted(os.listdir(d))[-1]) if os.path.isdir(d) and os.listdir(d) else None


def directx_headers(cpm=""):
    """The include folder of Microsoft's D3D12 headers (DirectX-Headers at builder/tools/pins.sh's DX_HEADERS, MIT), which come
    with the build tools and are not in the repository: LONGSHOT_DIRECTX_HEADERS (the package or its include/), else the CPM
    packages' directx-headers (cpm, then RX_CPM, then the checkout's tools/cpm: mise run tools). None when none of them has
    directx/d3d12.h"""
    roots = [os.environ.get("LONGSHOT_DIRECTX_HEADERS", "")]
    roots += [cpm_package(c, "directx-headers") for c in (cpm, os.environ.get("RX_CPM", ""), os.path.join(ROOT, "tools", "cpm")) if c]
    for inc in [d for r in roots if r for d in (os.path.join(r, "include"), r)]:
        if os.path.isfile(os.path.join(inc, "directx", "d3d12.h")):
            return inc
    return None


# (Microsoft's D3D12 headers, before llvm-mingw's, which stop at ID3D12Device9; DXGI is llvm-mingw's. main() takes --cpm's;
# without any, a folder that is not there: the flags can still be read, tests/test_d3d12_build_paths.py)
DX_HEADERS = directx_headers() or os.path.join(ROOT, "tools", "cpm", "directx-headers", "include")


def compile_one(cxx, src, obj, flags):
    r = subprocess.run([cxx] + flags + ["-c", src, "-o", obj], capture_output=True, text=True, encoding="utf-8", errors="replace")
    return src, r.returncode, (r.stdout + r.stderr).strip()


def main():
    p = argparse.ArgumentParser(description="Builds longshot_d3d12.dll (docs/d3d12.md)")
    p.add_argument("--out", required=True, help="the folder for the DLL (its objects go to obj/ in it)")
    p.add_argument("--mingw", default=os.environ.get("LONGSHOT_MINGW", ""), help="the llvm-mingw folder")
    p.add_argument("--cpm", default=os.environ.get("RX_CPM", ""), help="the CPM packages (the SPIR-V and D3D12 headers)")
    p.add_argument("--jobs", type=int, default=0)
    a = p.parse_args()
    if not a.mingw:
        sys.exit("build.py: no llvm-mingw: --mingw <folder>, or LONGSHOT_MINGW (python -I scripts/dev.py env)")
    cxx = os.path.join(a.mingw, "bin", "clang++.exe" if os.name == "nt" else "clang++")
    if not os.path.isfile(cxx):
        sys.exit("build.py: %s not found" % cxx)
    spirv_headers = cpm_package(a.cpm, "spirv-headers") if a.cpm else None
    if not spirv_headers:
        sys.exit("build.py: no SPIR-V headers: --cpm <folder> with spirv-headers in it, or RX_CPM (python -I scripts/dev.py env)")
    vulkan_headers, vma_headers = cpm_package(a.cpm, "vulkanheaders"), cpm_package(a.cpm, "vulkanmemoryallocator")
    if not vulkan_headers or not vma_headers:
        sys.exit("build.py: no Vulkan or VMA headers (the types the Insert menu's headers name): --cpm <folder> with "
                 "vulkanheaders and vulkanmemoryallocator in it, or RX_CPM (python -I scripts/dev.py env)")
    global DX_HEADERS
    if not directx_headers(a.cpm):
        sys.exit("build.py: no D3D12 headers (Microsoft's DirectX-Headers): --cpm <folder> with directx-headers in it, or "
                 "LONGSHOT_DIRECTX_HEADERS=<its folder, or its include/> (docs/d3d12.md, section 10.1)")
    DX_HEADERS = directx_headers(a.cpm)
    obj_dir = os.path.join(a.out, "obj")
    tp_dir = os.path.join(obj_dir, "tp")
    menu_dir = os.path.join(obj_dir, "menu")
    imgui_dir = os.path.join(obj_dir, "imgui")
    zstd_dir = os.path.join(obj_dir, "zstd")
    gen_dir = os.path.join(obj_dir, "gen")
    version_dir = os.path.join(gen_dir, "version")
    for d in (tp_dir, menu_dir, imgui_dir, zstd_dir, gen_dir, version_dir):
        os.makedirs(d, exist_ok=True)
    fonts_cpp, version_define = generated(gen_dir)
    cc = os.path.join(a.mingw, "bin", "clang.exe" if os.name == "nt" else "clang")   # (zstd's C)
    base = os.path.basename
    jobs, objs = [], []
    sets = ((cxx, own_sources(), obj_dir, own_flags(spirv_headers), own_headers(spirv_headers), base),
            (cxx, translator_sources(), tp_dir, tp_flags(spirv_headers), translator_headers(spirv_headers), tp_name),
            (cxx, menu_sources(), menu_dir, menu_flags(spirv_headers, vulkan_headers, vma_headers),
             menu_headers(spirv_headers), base),
            # (zstd's decoder: the game's own menu font is read through it for the game side's UI)
            (cc, [os.path.join(ZSTD, *f.split("/")) for f in ZSTD_SOURCES], zstd_dir, zstd_flags(), tree(ZSTD), base),
            # (the fonts' bytes, compiled as they are; the version alone in vk_version.cpp: a new one compiles that file only)
            (cxx, [fonts_cpp], gen_dir, TARGET + ["-O0", "-g0", "-w"], [], base),
            (cxx, [os.path.join(VK, "vk_version.cpp")], version_dir, TARGET + ["-O2", "-g0", version_define], [], base))
    for compiler, srcs, d, flags, deps, name in sets:
        newest = max([os.path.getmtime(h) for h in deps if os.path.exists(h)] + [flags_stamp(os.path.join(d, "flags.txt"), flags)])
        for src in srcs:
            obj = os.path.join(d, os.path.splitext(name(src))[0] + ".o")
            objs.append(obj)
            if not os.path.exists(obj) or os.path.getmtime(obj) < max(os.path.getmtime(src), newest):
                jobs.append((compiler, src, obj, flags))
    t = time.time()
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs or os.cpu_count() or 4) as pool:
        for src, rc, text in pool.map(lambda j: compile_one(*j), jobs):
            if text:
                print(text, flush=True)
            if rc:
                failed += 1
                print("build.py: %s did not compile" % os.path.relpath(src, ROOT), flush=True)
    if failed:
        return 1
    dll = os.path.join(a.out, DLL)
    # (the objects in a response file: 170 paths are past what a Windows command line holds when the folder is deep)
    rsp = os.path.join(obj_dir, "objects.rsp")
    with open(rsp, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join('"%s"' % o.replace("\\", "/") for o in objs) + "\n")
    # (the map through lld's MinGW driver, as nx2/build.py links the Vulkan back end: -Xlinker keeps a comma in the path whole)
    link_map = ["-Xlinker", "-Xlink=/map:" + os.path.join(a.out, DLL[:-4] + ".map")]
    r = subprocess.run([cxx] + LINK + ["-o", dll + ".new"] + link_map + ["@" + rsp] + LIBS, capture_output=True, text=True,
                       encoding="utf-8", errors="replace")
    if r.returncode:
        print((r.stdout + r.stderr).strip()[-4000:], flush=True)
        print("build.py: %s did not link" % DLL, flush=True)
        return 1
    os.replace(dll + ".new", dll)
    print("build.py: %s (%d KB): %d of %d files compiled in %.1f s" % (dll, os.path.getsize(dll) >> 10, len(jobs), len(objs),
                                                                     time.time() - t), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
