"""Compile and run the VRAM compaction's rules (gpu/vk/vram_compact.h; no game/GPU required), and check that vk_texture.cpp and
vk_vma.cpp still use them: the textures in a pool of their own unless RX_VK_COMPACT=0, nothing of that pool freed while a pass is
open, and the budget holding the driver's count with the textures' free space alone taken off, with no texture floor once the
count is past the allowance (#939).

python -I -B tests/test_vram_compact.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def check_source():
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    vma = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    # (the compaction is on unless RX_VK_COMPACT=0: the rule is vram_compact::enabled, run below)
    need("vk_texture.cpp: compact_on()", block(tex, "bool compact_on()"), ['vram_compact::enabled(getenv("RX_VK_COMPACT"))'])
    # (a texture that is not a render target's goes to the textures' pool only when they are compacted, in a branch before the
    # render targets' pool and blocks, which stay as they are)
    make = block(tex, "Texture* create(const Key& key")
    own = "in_textures && create_image(ci, x.image, x.allocation, false, false, true)"
    need("vk_texture.cpp: create()", make,
         ["const bool in_textures = compact_on() && !x.sparse && !(as_target && !is_bc(x.format) && !is_astc(x.format));", own])
    if not make.index(own) < make.index("pool_take(pool_key, x.image, x.allocation, x.views)"):
        raise SystemExit("vk_texture.cpp: the textures' pool is no longer tried before the render targets' pool and blocks")
    # (while a pass is open nothing of the pool is freed: VMA holds the allocations it listed)
    frame = block(tex, "void texture_frame(uint64_t completed)")
    step_at, sweep = frame.index("compact_step(completed);"), frame.index("for (auto it = dead.begin(); it != dead.end();) {")
    if not step_at < sweep or "if (compact.in_pass) break;" not in frame[sweep:sweep + 400]:
        raise SystemExit("vk_texture.cpp: the dead list is no longer held while a compaction pass is open")
    need("vk_texture.cpp: texture_frame()", frame,
         ["vram_compact::reclaimable(block_free, pool_free)", "vram_compact::pressed(used, allowed)",
          "vram_compact::held_budget(budget, total_bytes, used, reclaim, allowed, pct, active_floor)", 'settings_start().compact_pct',
          # (the hold lets go of the excess alone, not of an eighth of the cache; the driver's limit still asks for 7/8)
          "if (held < budget) budget = evict_to = held;",
          # (the hold's pass: every dead render target, and live textures only for the excess left and only long unused ones;
          # it does not stop at the first texture past the excess, which kept it from the dead targets, the youngest)
          "const bool by_hold = evict_to != 0 && !sweep;",
          "if (shifted || drawn_over(tex)) hold_dead += tex->bytes + tex->pad;",
          "if (!sweep && !by_hold && (pending_bytes >= total_bytes || total_bytes - pending_bytes <= budget / 8 * 7))\n            break;",
          "const uint64_t to = vram_compact::hold_target(age, need_unused, rule_to, hold_to, evict_to);",
          # (the hold's waits by each texture's own time, RX_VK_EVICT_BY_PRESENTS=1 in presents; the eviction's own wait stays
          # in presents: the game samples some textures every so many of its frames)
          "const uint64_t age = ages.age(last, frame_no);", 'static const bool by_presents = env_on("RX_VK_EVICT_BY_PRESENTS");',
          "if (!by_presents)\n        ages.mark(frame_no,",
          # (and what the other rules ask on their own is kept from before the hold's lines, the 97% rule's with it, for the
          # pass's third tier: a texture unused for the eviction's own time goes for that part)
          "uint64_t rule_budget = budget;", "rule_budget = std::min(rule_budget, total_bytes > over ? total_bytes - over : 0);",
          "const uint64_t size_budget = budget;",
          "const uint64_t rule_to = vram_compact::rule_target(total_bytes, size_budget, rule_budget);",
          "if (to == UINT64_MAX || vram_compact::hold_met(total_bytes, hold_live, hold_dead, to)) continue;",
          # (the reserve: a lower line that sets the budget too, the hold's own line kept for the textures not long unused;
          # the driver's limit, when it asks for more, clears both)
          "hold_to = evict_to;", "vram_compact::reserve_pct(pct), active_floor);", "if (reserve < budget) budget = evict_to = reserve;",
          "if (budget < evict_to) evict_to = hold_to = 0;",
          "if (by_hold && !overwritten && !obsolete) hold_live += tex->bytes + tex->pad;",
          # (past the allowance no floor holds the textures: the 90% rule's and the hold's dynamic floor, the 97% rule's own)
          "const uint64_t active_floor = known ? vram_compact::floor_within(dynamic_floor, used, allowed) : 0;",
          "const uint64_t floor = vram_compact::count_line_floor(used, allowed);"])
    if "vram_compact::texture_min_floor(allowed)" in frame:
        raise SystemExit("vk_texture.cpp: texture_frame takes the fixed texture floor past the allowance (count_line_floor)")
    # (and a live texture is judged by the hold only once it is known whether a render target drew over it)
    # (the eviction's own wait, in presents, comes before the hold's pass judges a live texture by its age)
    by_presents_wait = "\n        if (frame_no - last < need_unused && !shifted) continue;   // (younger: only a dead transient target goes)"
    if by_presents_wait not in frame or not frame.index(by_presents_wait) < frame.index("vram_compact::hold_target(age"):
        raise SystemExit("vk_texture.cpp: the hold's pass takes a texture before the eviction's own wait in presents")
    if not frame.index("const bool overwritten = shifted || drawn_over(tex);") < frame.index("vram_compact::hold_target(age"):
        raise SystemExit("vk_texture.cpp: the hold's pass judges a texture before it knows whether it is a dead render target")
    need("vk_texture.cpp: compact_step()", block(tex, "void compact_step(uint64_t completed)"),
         ["if (!compact_on()) return;", "vram_compact::run_from(min_free, compact.pressed)", "vram_compact::rest(compact.pressed)",
          # (a moved texture's resolved views go stale: gone_note names it and moves destroy_gen, RX_VK_EXACT_STALE)
          "t != present_source", "image_compact_ignore(i);", "gone_note(t->id);"])
    need("vk_vma.cpp: create_image()", block(vma, "bool create_image(const VkImageCreateInfo& ci"),
         ["textures && textures_pool() ? textures_pool_for(ci, need ? need : &own_need)"])
    need("vk_vma.cpp: image_compact_begin()", block(vma, "bool image_compact_begin("), ["VmaPool target_pool = texture_pool;", "di.pool = target_pool;"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="vram-compact-") as tmp:
        exe = Path(tmp) / "vram-compact"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_vram_compact.cpp"), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
