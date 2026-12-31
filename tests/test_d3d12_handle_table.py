# SPDX-License-Identifier: GPL-3.0-or-later
"""The Direct3D 12 renderer names no texture for a handle table's leftovers, nor for a buffer's address (gpu/d3d12/d3d_handle_table.h).

- The game's light table has as many records as the picture needs, a shader's array of it 64 elements. Those behind the table's
  count are leftovers, whose handles name slots given to other textures since. Each was looked up and moved to its sampled state for every
  lit draw, the picture drawn into and the depth buffer in use among them. The same tables as tests/test_handle_table_count.py,
  which checks the Vulkan renderer: those of another shape keep every element.
- A fragment stage's handle word where a storage buffer keeps its address is no handle (the game's water): no texture.
- A handle of one constant word shifted left (shift_single_word) names the shifted slot, in the draw and in the variant's check.

The header is compiled as it is, with the translator's shader_info.h cut to what it needs.
    python -I -B tests/test_d3d12_handle_table.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block
import test_handle_table_count as vulkan

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

INFO = r"""
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
using u32 = uint32_t; using s32 = int32_t; using u64 = uint64_t;
namespace Shader {
struct StorageBufferDescriptor { u32 cbuf_index, cbuf_offset, count = 1; };
struct TextureDescriptor {
 u32 handle_program = ~0U, cbuf_index = 3, cbuf_offset = 0, size_shift = 3, shift_left = 0;
 bool has_secondary = false, shift_single_word = false, handle_is_pointer_word = false;
 u32 secondary_cbuf_index = 3, secondary_cbuf_offset = 0, secondary_shift_left = 0;
};
struct Info {
 std::vector<StorageBufferDescriptor> storage_buffers_descriptors;
 std::vector<std::vector<u32>> handle_programs;
};
"""

# (the Vulkan check's calls, answered by the header's function)
GLUE = r"""
struct State {};
uint32_t stage_handle(const State&, const Stage&, uint32_t, uint32_t) { return 0xABC; }
static bool whole = false;
static uint32_t last_live = 0;
void stage_handles(const NvnState& s, const Stage& st, uint32_t program, uint32_t count, uint32_t* out) {
 last_live = d3d::table_handles(st.info, program, count, out, whole,
  [&](uint32_t index, uint32_t offset) { return stage_cbuf_word(s, st, index, offset); },
  [](uint64_t at, void* to, size_t n) { ub_read(at, to, n); });
}
uint32_t stage_cbuf_word(const State&, const Stage& st, uint32_t index, uint32_t offset) { return stage_cbuf_word(NvnState{}, st, index, offset); }
"""

MORE = r"""
int handles_main() {
 int failures = 0;
 auto eq = [&](u64 actual, u64 expected, const char* label) {
  if (actual != expected) std::cerr << label << ": " << actual << " != " << expected << "\n", ++failures;
 };
 const State s; Stage st; st.nvn_stage = 1;
 for (u32 i = 0; i < 64; i++) bank[i] = 0x100 + i;
 st.info.storage_buffers_descriptors = {{3, 0x20, 2}, {4, 0x60, 1}};
 Shader::TextureDescriptor d;
 const auto pointer = [&](u32 index, u32 offset, u32 k = 0) { d.cbuf_index = index, d.cbuf_offset = offset; return d3d::handle_is_storage_pointer(st.info, d, k); };
 eq(pointer(3, 0x20), 1, "a buffer's address, its low word");
 eq(pointer(3, 0x24), 1, "its high word");
 eq(pointer(3, 0x28), 0, "its size is not its address");
 eq(pointer(3, 0x30), 1, "the array's second buffer");
 eq(pointer(3, 0x40), 0, "past the array");
 eq(pointer(3, 0x60), 0, "another bank's buffer");
 eq(pointer(3, 0x18, 1), 1, "the second texture of an array, on it");
 eq(pointer(3, 0x18, 0), 0, "the first, before it");
 d.handle_is_pointer_word = true;
 eq(pointer(3, 0), 1, "a word the translation saw read through");
 d.handle_program = 0;
 eq(pointer(3, 0x20), 0, "a handle computed for the draw");
 // the variant's check and the draw read the same handle
 d = {}, d.cbuf_offset = 0x20;
 eq(descriptor_handle(s, st, d), 0, "a buffer's address has no texture type");
 st.nvn_stage = 0;
 eq(descriptor_handle(s, st, d), 0x108, "in another stage than the fragment one: as before");
 st.nvn_stage = 1, d.cbuf_offset = 0x40;
 eq(descriptor_handle(s, st, d), 0x110, "a plain handle");
 eq(handle_of(s, st, d, 0), 0x110, "a plain handle, drawn");
 d.shift_left = 4;
 eq(descriptor_handle(s, st, d), 0x110, "a shift of a pair's, with no pair, is not applied");
 d.shift_single_word = true;
 eq(descriptor_handle(s, st, d), 0x1100, "one word shifted");
 eq(handle_of(s, st, d, 0), 0x1100, "one word shifted, drawn");
 eq(handle_of(s, st, d, 1), 0x1120, "the next one shifted, drawn");
 return failures;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default=os.environ.get("CXX") or "c++")
    a = p.parse_args()
    info_h = (ROOT / "gpu/vk/eden/shader_recompiler/shader_info.h").read_text(encoding="utf-8")
    shader = (ROOT / "gpu/d3d12/d3d_shader.cpp").read_text(encoding="utf-8")
    shader_h = (ROOT / "gpu/d3d12/d3d_shader.h").read_text(encoding="utf-8")
    info = "\n".join([INFO, block(info_h, "enum class HandleOp : u32 {") + ";",
                      block(info_h, "template <typename ReadCbuf, typename ReadStorage>\nstd::optional<u32> EvaluateHandleProgram("), "}\n"])
    prelude = vulkan.PRELUDE
    prelude = prelude[:prelude.index("namespace Shader {")] + '#include "d3d_handle_table.h"\n' + prelude[prelude.index("struct NvnState"):]
    prelude = prelude.replace("struct Stage { Shader::Info info; };", "struct Stage { Shader::Info info; int nvn_stage = 1; };")
    checks = vulkan.CHECKS.replace(" int failures = 0;", " whole = !on; int failures = handles_main();", 1)
    checks = checks.replace(' for (u32 k = 0; k < 3; k++) eq(out[k], 0x200 + k, "a record',
                            ' eq(last_live, on ? 3 : 8, "the elements counted as the game\'s");\n for (u32 k = 0; k < 3; k++) eq(out[k], 0x200 + k, "a record', 1)
    assert "handles_main()" in checks and "last_live" in checks
    source = "\n".join([prelude, GLUE, "using namespace d3d;",
                        block(shader, "uint32_t descriptor_handle(const State& s, const Stage& st, const Shader::TextureDescriptor& d)"),
                        block(shader_h, "template <class D>\nuint32_t handle_of(const State& s, const Stage& st, const D& d, uint32_t k) {"), MORE, checks])
    with tempfile.TemporaryDirectory(prefix="longshot-d3d12-handle-table-") as tmp:
        folder = Path(tmp)
        (folder / "shader_recompiler").mkdir()
        (folder / "shader_recompiler/shader_info.h").write_text(info, encoding="utf-8")
        (folder / "check.cpp").write_text(source, encoding="utf-8")
        exe = folder / ("check.exe" if os.name == "nt" else "check")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I" + str(folder),
                        "-I" + str(ROOT / "gpu/d3d12"), str(folder / "check.cpp"), "-o", str(exe)], check=True, timeout=180)
        for mode in ("on", "off"):
            r = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=20)
            if r.returncode or r.stdout.strip() != "handle table count checks passed":
                raise SystemExit(f"FAIL ({mode}):\n{r.stdout}{r.stderr}")
    # (the draw's tables take their handles there)
    draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
    body = block(draw, "bool stage_tables(")
    for text in ("table_handles(", "is_table ? table[k]", "handle_is_storage_pointer(info, d, k)"):
        assert text in body, f"FAIL: stage_tables without {text}"
    print("PASS: a table's leftovers, a buffer's address and a shifted word name the right texture, or none")


if __name__ == "__main__":
    main()
