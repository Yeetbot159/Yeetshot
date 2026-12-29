"""What makes the D3D12 program cache out of date: the translator's code, not its comments or a line marked `// stamp:` (no game/GPU).

gpu/d3d12/build.py stamps the DLL with a hash of the translator's sources, and the console drops every shader it has made when
the stamp is another. A change that alters no shader kept it only as a comment does, so an update that but waited for memory
had each player's shaders made again at the first load (issue 33).

python -I -B tests/test_d3d12_shader_stamp.py
"""
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "gpu/d3d12"))
import build  # noqa: E402


def need(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def main():
    need(build.as_stamped(b"a;\n  b{2};   // stamp: b{1};\n    now();  // stamp:\nc;\n") == b"a;\n b{1};\n\nc;\n",
         "a marked line does not count as what stood there")
    here = build.HERE
    with tempfile.TemporaryDirectory(prefix="shader-stamp-") as tmp:
        for name in build.STAMPED:
            shutil.copy(Path(here) / name, tmp)
        # (HERE names the stamped files; the paths hashed are relative to it, the same for every stamp made here)
        build.HERE = tmp
        try:
            file = Path(tmp) / "d3d_shader.cpp"
            text = file.read_text(encoding="utf-8")
            line = "    dump_key = p.key;   // (thread_local: this thread's)\n"
            need(text.count(line) >= 1, "d3d_shader.cpp: the line this check changes is gone: choose another")

            def stamp(new):
                file.write_text(text.replace(line, new, 1), encoding="utf-8", newline="\n")
                return build.shader_stamp()
            was = stamp(line)
            need(stamp("    // another comment\n" + line) == was, "a comment makes every shader again")
            need(stamp(line + "    wait_for_memory();   // stamp:\n") == was, "a marked new line makes every shader again")
            need(stamp("    dump_key = 0;   // stamp: dump_key = p.key;\n") == was, "a marked changed line makes every shader again")
            need(stamp("    dump_key = 0;\n") != was, "changed code keeps shaders made by the old code")
            need(stamp(line + "    wait_for_memory();\n") != was, "new code keeps shaders made by the old code")
        finally:
            build.HERE = here
    print("the D3D12 shader stamp: ok")


if __name__ == "__main__":
    main()
