"""The Xbox: the renderer starts and its picture reaches the swapchain, run for real with no game file. The package's own
longshot_d3d12.dll is loaded by the app's loader with the settings the launcher gives the game, started on the console's window
bridge and given a made-up game's frames; every buffer it presents is read back (xbox/app/test/test_renderer.cpp).

    python -I -B tests/test_xbox_renderer_start.py --renderer <longshot_d3d12.dll> --directx <DirectX-Headers> [--mingw <llvm-mingw>]

Built with Visual Studio's cl as the launcher is (its own C runtime inside, which is what decides whether a setting reaches the
modules), or with --mingw. --settings: only whether a setting and the controller reach them, which needs no
renderer. --wine <command>: run by it, with a swapchain of the test's own (Wine has
none for composition); d3d12.dll and d3d12core.dll (vkd3d-proton) are then taken from --d3d12 <folder>. On Mesa's software GPU set
LP_PERF=no_rast_linear in that command: its quicker rasterizer loses the alpha of a clear of some channels.
"""
import argparse
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

RUN_ALL_SKIP = {"linux": "runs Windows' software Direct3D 12 device with a built longshot_d3d12.dll",
                "windows": "needs a built longshot_d3d12.dll and the DirectX headers: the Xbox release workflow runs it"}
ROOT = Path(__file__).resolve().parents[1]
CPP = [ROOT / "xbox/app/test/test_renderer.cpp", ROOT / "xbox/app/modules.cpp", ROOT / "xbox/app/dcomp_shim.cpp"]
C = [ROOT / "host/nvn_layout.c", ROOT / "xbox/loader/pe_loader.c"]
EFFECTS = ["colour-vision/effects/correct.glsl.spv", *("crt/effects/%s.glsl.spv" % n for n in ("downsample", "lottes", "hyllian", "zfast"))]

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--renderer", type=Path)
p.add_argument("--directx", required=True, type=Path)
p.add_argument("--mingw", type=Path)
p.add_argument("--settings", action="store_true")
p.add_argument("--wine")
p.add_argument("--d3d12", type=Path)
a = p.parse_args()


def run(cmd, cwd):
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, capture_output=True, text=True, errors="replace")
    if r.returncode:
        raise SystemExit("%s\n%s%s" % (" ".join(str(c) for c in cmd), r.stdout, r.stderr))


with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
    d = Path(d)
    include = [a.directx / "include", ROOT / "gpu/render"]
    if a.mingw:
        cc, cxx = (shutil.which(n, path=str(a.mingw / "bin")) for n in ("clang", "clang++"))
        target = ["--target=x86_64-w64-mingw32", "-D_WIN32_WINNT=0x0A00", "-O1"]
        for f in C:
            run([cc, *target, "-c", f, "-o", d / (f.stem + ".o")], d)
        run([cxx, *target, "-std=c++20", "-static", "-fms-extensions", "-DLONGSHOT_UWP", *("-I%s" % i for i in include), *CPP,
             *(d / (f.stem + ".o") for f in C), "-o", d / "t.exe", "-ld3d12", "-ldxgi", "-ldxguid"], d)
    else:
        flags = ["/nologo", "/O2", "/MT", "/W3", "/utf-8", "/DLONGSHOT_UWP", "/DWIN32_LEAN_AND_MEAN", "/DNOMINMAX",
                 *("/I%s" % i for i in include)]
        run(["cl", *flags, "/std:c11", "/c", *C], d)
        run(["cl", *flags, "/std:c++20", "/EHsc", *CPP, *(f.stem + ".obj" for f in C), "/Fet.exe", "/link", "d3d12.lib",
             "dxgi.lib", "dxguid.lib"], d)
    program = [*shlex.split(a.wine or ""), "t.exe" if a.wine else str(d / "t.exe")]

    def test(args, what):
        r = subprocess.run(program + args, cwd=d, capture_output=True, text=True, errors="replace", timeout=400)
        print(r.stdout.strip())
        if (r.returncode & 0xF0000000) == 0xC0000000:   # (it crashed: once more, the GPU waited for after each pass, to name the one)
            again = subprocess.run(program + args, cwd=d, capture_output=True, text=True, errors="replace", timeout=400,
                                   env={**os.environ, "RX_D3D12_PASS_SYNC": "1", "RX_D3D12_RECORDER": "0"})
            print("---- once more, one pass at a time:\n" + "\n".join(again.stdout.strip().splitlines()[-60:]))
        if r.returncode or not r.stdout.strip().endswith("ok"):
            raise SystemExit("%s (exit code %#x) %s" % (what, r.returncode & 0xFFFFFFFF, r.stderr.strip()[-2000:]))

    test(["--settings"], "the launcher's settings, or the controller, do not reach the game")
    if a.settings:
        raise SystemExit(0)
    if not a.renderer or not a.renderer.is_file():
        raise SystemExit("no renderer: --renderer <longshot_d3d12.dll>")
    package = d / "package"
    package.mkdir()
    shutil.copy(a.renderer, package / "longshot_d3d12.dll")
    shutil.copy(ROOT / "third_party/mesa-spirv-to-dxil/bin/spirv_to_dxil.dll", package)
    # (the system mods' own output effects, as the builder compiles them: scripts/ci_shaders.sh, or gen-shaders)
    (package / "effects").mkdir()
    for f in EFFECTS:
        shutil.copy(ROOT / "gen/shaders/mods" / f, package / "effects")
    for f in ("d3d12.dll", "d3d12core.dll") if a.d3d12 else ():
        shutil.copy(a.d3d12 / f, d)
    test(["package"] + (["--own-swapchain"] if a.wine else []), "the renderer does not start and present as on the console")
print("the renderer starts by the app's loader with the launcher's settings, and each frame reaches the swapchain")
