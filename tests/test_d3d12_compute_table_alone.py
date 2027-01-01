"""The console's compute programs read global memory through the guest page table alone (RX_D3D12_COMPUTE_TABLE_ALONE, issue 29).
With RX_D3D12_GP_TABLE=3 every global load carries the search of every storage buffer in front of its look in the table, and the
Xbox's driver never finished the pipelines of four of the game's culling programs, each of them holding a worker for good.
From the sources, with no GPU, driver or game file:
- the switch is the console's, with the worker that is replaced when one is stuck, and off elsewhere;
- a compute program's stage is emitted with the table alone, and the mesh fallback's task and mesh stages, a graphics stage as before;
- the emitter reads one global for its mode, and workers emit side by side: with the switch on every emission is under the lock;
- the program cache's stamp has the switch: programs kept without it are made again;
- a pipeline the driver never finished is not asked for again, on either path that makes one.

python -I -B tests/test_d3d12_compute_table_alone.py
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
shader = (ROOT / "gpu/d3d12/d3d_shader.cpp").read_text(encoding="utf-8")
draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
modules = (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8")


def need(ok, what):
    if not ok:
        raise SystemExit("compute programs through the page table alone: " + what)


def body(text, start):
    at = text.index(start)
    end = text.index("\n}\n", at)
    return text[at:end]


need('{"RX_D3D12_COMPUTE_TABLE_ALONE", "1"}' in modules and '{"RX_D3D12_STUCK_S", "15"}' in modules, "not the console's")
wanted = body(shader, "bool compute_table_alone() {")
need("gp_table_mode() == 3" in wanted and 'env_int("RX_D3D12_COMPUTE_TABLE_ALONE", 0)' in wanted, "on without the switch")
emit = body(shader, "std::vector<uint32_t> emit_as(")
need("gp_table_mode() != 4 && !compute_table_alone()) return emit();" in emit, "emissions side by side with the switch on")
need(emit.index("lock_guard") < emit.index("graphics_table_loads = table"), "the mode set outside the lock")
back = " ".join(body(shader, "void translate_back(").split())
need("two || (p.compute && compute_table_alone()) ? 1 : -1" in back, "a compute stage emitted with the search, or a graphics one without")
mesh = " ".join(body(shader, "void translate_mesh_back(").split())
need("table_cs = compute_table_alone() ? 1 : table;" in mesh and "b.task->program, bindings, table_cs)" in mesh
     and "b.mesh->program, bindings, table_cs)" in mesh, "the mesh fallback's stages, compute as well, emitted with the search")
need("b.fs->program, bindings, table)" in mesh and "mp, bindings, table)" in mesh, "a mesh program's draw emitted without the search")
need("compute_table_alone() << 11" in shader[shader.index("LONGSHOT_D3D12_SHADER_STAMP, m.version"):], "not in the program cache's stamp")
need("gp_table_mode() == 3 && !(p.compute && compute_table_alone())" in draw[draw.index("bool gp_per_draw("):][:200],
     "the search's bit pushed to a program without one, where it is a part of the table's address")
# (the fallback's stages take the draw's push block without the bit, which its fragment stage still reads)
cs_push = body(draw, "struct CsPush {")
need("if (compute_table_alone())" in cs_push and "&= 0xfe" in cs_push, "the search's bit left in what the mesh stages are pushed")
for start in ("void mesh_batch_emit() {", "static bool mesh_one("):
    at = draw.index(start)
    part = draw[at:draw.index("\n}\n", at)]
    need("CsPush(" in part and not re.search(r"SetComputeRoot32BitConstants\(0, kPushWords, (x\.)?push,", part), start + " pushes the bit")
for make in ("compute_pipe_make(", "Pipe* graphics_pipeline_keyed("):
    at = draw.index(make)
    part = draw[at:draw.index("job_push(pipe_job(pe, [pe, d", at)]
    need("program_endless(" in part, make + " asks for a pipeline the driver never finished")
need(len(re.findall(r"job_push\(pipe_job\(pe, \[pe, d", draw)) == 2, "another pipeline made on a worker: is it left out too?")
need(len(re.findall(r"if \(there && !device_there\(\)\)\s+pipeline_lost\(p?key, ns, shaders_mark\(", draw)) == 2,
     "a pipeline that took the driver with it is not named, nor left out at the next start")
# (their writes: the search of the single storage buffers in a loop, compute stages' alone, the registers told so as well)
need('{"RX_D3D12_SSBO_LOOP", "1"}' in modules, "each write's search written out buffer by buffer")
need("StorageArrayMode(info, st.nvn_stage == 5)" in shader and "(uint64_t)storage_search_loop << 9" in shader,
     "the registers of the array are not the emitter's, or it is not in the program cache's stamp")
emitter = (ROOT / "gpu/vk/eden/shader_recompiler/backend/spirv/spirv_emit_context.cpp").read_text(encoding="utf-8")
need("StorageArrayMode(info, stage == Stage::Compute && !mesh_fallback)" in emitter, "the emitter makes the array for other stages")
print("the console's compute programs read memory through the page table alone")
