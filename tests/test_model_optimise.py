"""The model optimiser's BFRES re-packer, checked on a synthetic BFRES v10 model (no game data).

`bfres_model` reads a model's geometry, re-packs its GPU region (index buffers, then vertex buffers),
patches every field that points at or sizes a buffer and the relocation table, and validates the
invariants the loader needs.  This check builds a small but complete model itself -- header, FMDL,
FVTXs, FSHPs, ResMesh descriptors, submesh ranges, buffer infos, dictionaries, two levels of detail,
a GPU region and a `_RLT` relocation table -- and verifies:

  * an unchanged re-pack is byte-identical to the input (the tool understands the format exactly);
  * keeping one level of detail drops the other one's vertex and index bytes, keeps the mesh count
    consistent and still validates;
  * welding vertices on a position grid collapses a LOD's vertices, drops the triangles that become
    degenerate, recomputes its submesh range and still validates;
  * the validator refuses damaged files (a buffer size that disagrees with its data, a relocation
    pointer that leaves its section, a stale file size), and `optimise_model.optimise_bytes` refuses
    to write a model whose input is unsound.

With LONGSHOT_MODEL_TEST_FILE=<a real .bfres> it also checks a retail model from the player's own
dump: full validation, byte-identical identity, and a reduction that still validates.  That path is
opt-in because the file is game data and never part of the repository.

python -I -B tests/test_model_optimise.py [--model PATH]
"""
import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts' / 'model-optimise'))
import bfres_model  # noqa: E402
import optimise_model  # noqa: E402

FAILURES = []


def check(condition, what):
    if condition:
        print('ok    %s' % what)
    else:
        FAILURES.append(what)
        print('FAIL  %s' % what)


def check_no_problems(model, what):
    problems = model.validate()
    check(not problems, what + ('' if not problems else ': ' + '; '.join(problems[:4])))


# ---------------------------------------------------------------------------------------------
# a synthetic BFRES v10 model


def nw(text):
    """A NintendoWare string: u16 length + bytes."""
    data = text.encode('utf-8')
    return struct.pack('<H', len(data)) + data


class Builder:
    """Lays out a small model: header and structures in the file region, then the GPU region."""

    GPU_OFF = 0x1000
    STRIDE = 12

    def __init__(self):
        self.head = bytearray(self.GPU_OFF)
        self.gpu = bytearray()
        self.at = 0x180  # (the header runs to 0xf0, the FMDL sits at 0xf0 and the pool info at 0x168)
        self.pointers = []  # (slot offset, value): every pointer slot, for the relocation table
        self.strings = {}

    # -- allocation ---------------------------------------------------------------------------

    def alloc(self, size, align=8):
        while self.at % align:
            self.at += 1
        start = self.at
        self.at += size
        if self.at > self.GPU_OFF:
            raise SystemExit('the synthetic model outgrew its file region')
        return start

    def string(self, text):
        if text not in self.strings:
            off = self.alloc(len(nw(text)) + 2, 2)
            self.head[off:off + len(nw(text))] = nw(text)
            self.strings[text] = off
        return self.strings[text]

    def ptr(self, off, value):
        self.pointers.append((off, value))
        struct.pack_into('<Q', self.head, off, value)

    # -- GPU ----------------------------------------------------------------------------------

    def index_buffer(self, indices):
        while len(self.gpu) % 0x100:
            self.gpu.append(0)
        off = len(self.gpu)
        self.gpu += struct.pack('<%dH' % len(indices), *indices)
        return off

    def vertex_run(self, vertices):
        """Append one LOD's vertex records to the current vertex buffer (no alignment)."""
        for vertex in vertices:
            self.gpu += struct.pack('<3f', *vertex) + b'\0' * (self.STRIDE - 12)

    # -- structures ---------------------------------------------------------------------------

    def dictionary(self, keys):
        """An nn::util::ResDic naming `keys`."""
        off = self.alloc(0x18 + 0x10 * len(keys))
        struct.pack_into('<II', self.head, off, 0x4349445f, len(keys))
        struct.pack_into('<IHHQ', self.head, off + 8, 0xffffffff, 0, 0, self.string(''))
        for i, key in enumerate(keys):
            node = off + 0x18 + 0x10 * i
            struct.pack_into('<IHHQ', self.head, node, 0, 0, 0, self.string(key))
            self.ptr(node + 8, self.string(key))
        return off

    def vertex(self, gpu_off, count):
        """An FVTX with one R32G32B32_Float position attribute and a 12-byte stride."""
        off = self.alloc(0x58)
        attrs = self.alloc(0x10)
        buffer_info = self.alloc(0x10)
        strides = self.alloc(0x10)
        self.head[off:off + 4] = b'FVTX'
        self.ptr(off + 8, attrs)
        self.ptr(off + 0x30, buffer_info)
        self.ptr(off + 0x38, strides)
        self.ptr(off + 0x18, self.gpu_size_hint())  # runtime memory pool pointer (moves with the GPU)
        struct.pack_into('<I', self.head, off + 0x48, gpu_off)
        struct.pack_into('<BB', self.head, off + 0x4c, 1, 1)
        struct.pack_into('<I', self.head, off + 0x50, count)
        struct.pack_into('<I', self.head, buffer_info, count * self.STRIDE)
        struct.pack_into('<I', self.head, strides, self.STRIDE)
        self.ptr(attrs, self.string('_p0'))
        struct.pack_into('<IHBB', self.head, attrs + 8, 0x1805, 0, 0, 0)
        return off, buffer_info

    def gpu_size_hint(self):
        return 0  # (filled in once the GPU region is laid out: see build)

    def shape(self, name, vertex_off, mesh_array, meshes, material=0):
        off = self.alloc(0x60)
        self.head[off:off + 4] = b'FSHP'
        self.ptr(off + 8, self.string(name))
        self.ptr(off + 0x10, vertex_off)
        self.ptr(off + 0x18, mesh_array)
        struct.pack_into('<H', self.head, off + 0x52, material)
        struct.pack_into('<B', self.head, off + 0x5b, len(meshes))
        return off

    def mesh(self, index_off, index_count, base_vertex, submeshes):
        """A ResMesh and its ResSubMeshRange array."""
        off = self.alloc(0x38)
        ranges = self.alloc(8 * len(submeshes))
        info = self.alloc(0x10)
        self.ptr(off, ranges)
        self.ptr(off + 0x18, info)
        struct.pack_into('<I', self.head, off + 0x20, index_off)
        struct.pack_into('<III', self.head, off + 0x24, 3, 1, index_count)
        struct.pack_into('<I', self.head, off + 0x30, base_vertex)
        struct.pack_into('<H', self.head, off + 0x34, len(submeshes))
        for k, (byte_off, count) in enumerate(submeshes):
            struct.pack_into('<II', self.head, ranges + 8 * k, byte_off, count)
        struct.pack_into('<I', self.head, info, index_count * 2)
        return off, info

    def build(self):
        # GPU first (the file region's pointers name its offsets)
        lod_a0 = [0, 1, 2, 1, 3, 2]
        lod_a1 = [0, 1, 2]
        lod_b0 = [0, 1, 2]
        a0_verts = [(0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (1.0, 1.0, 0.0)]
        a1_verts = [(0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0)]
        b0_verts = [(5.0, 0.0, 0.0), (6.0, 0.0, 0.0), (5.0, 1.0, 0.0)]
        index_offsets = [self.index_buffer(lod_a0), self.index_buffer(lod_a1),
                         self.index_buffer(lod_b0)]
        while len(self.gpu) % 0x100:
            self.gpu.append(0)
        index_total = len(self.gpu)
        # (one vertex buffer per shape: its LODs' vertex runs are contiguous inside it)
        vertex_a = len(self.gpu)
        self.vertex_run(a0_verts)
        self.vertex_run(a1_verts)
        while len(self.gpu) % 0x100:
            self.gpu.append(0)
        vertex_b = len(self.gpu)
        self.vertex_run(b0_verts)
        while len(self.gpu) % 0x100:
            self.gpu.append(0)
        gpu_size = len(self.gpu)
        runtime_off = self.GPU_OFF + gpu_size
        # file-region structures
        fmdl = 0xf0  # (the header's own fields end here; the model and the pool info follow)
        self.head[fmdl:fmdl + 4] = b'FMDL'
        self.ptr(fmdl + 8, self.string('TestModel'))
        material = self.alloc(0xac)
        self.head[material:material + 4] = b'FMAT'
        self.ptr(material + 8, self.string('TestMaterial'))
        shape_array = self.alloc(2 * 0x60)
        mesh_array_a = self.alloc(2 * 0x38)
        mesh_array_b = self.alloc(0x38)
        vertex_a_off, info_a = self.vertex(vertex_a, len(a0_verts) + len(a1_verts))
        vertex_b_off, info_b = self.vertex(vertex_b, len(b0_verts))
        mesh_a0, _ = self.mesh(index_offsets[0], len(lod_a0), 0, [(0, len(lod_a0))])
        mesh_a1, _ = self.mesh(index_offsets[1], len(lod_a1), len(a0_verts), [(0, len(lod_a1))])
        mesh_b0, _ = self.mesh(index_offsets[2], len(lod_b0), 0, [(0, len(lod_b0))])
        # (the mesh builders allocate where they are called, so copy them into their shape's array)
        self.head[mesh_array_a:mesh_array_a + 0x38] = self.head[mesh_a0:mesh_a0 + 0x38]
        self.head[mesh_array_a + 0x38:mesh_array_a + 0x70] = self.head[mesh_a1:mesh_a1 + 0x38]
        self.head[mesh_array_b:mesh_array_b + 0x38] = self.head[mesh_b0:mesh_b0 + 0x38]
        shape_a = self.shape('ShapeA', vertex_a_off, mesh_array_a, [0, 0], 0)
        shape_b = self.shape('ShapeB', vertex_b_off, mesh_array_b, [0], 0)
        struct.pack_into('<Q', self.head, fmdl + 0x20, vertex_a_off)
        self.ptr(fmdl + 0x28, shape_array)
        struct.pack_into('<HHH', self.head, fmdl + 0x68, 2, 2, 1)
        self.head[shape_array:shape_array + 0x60] = self.head[shape_a:shape_a + 0x60]
        self.head[shape_array + 0x60:shape_array + 0xc0] = self.head[shape_b:shape_b + 0x60]
        # (the shapes above were built at scratch offsets, so their pointers are right but their
        # positions are in the scratch copy: copy them into the array and keep the array referenced)
        shape_dict = self.dictionary(['ShapeA', 'ShapeB'])
        material_dict = self.dictionary(['TestMaterial'])
        model_dict = self.dictionary(['TestModel'])
        self.ptr(fmdl + 0x30, shape_dict)
        self.ptr(fmdl + 0x38, material)
        self.ptr(fmdl + 0x40, material_dict)
        # header
        self.head[0:4] = b'FRES'
        struct.pack_into('<BBH', self.head, 8, 0, 2, 10)
        struct.pack_into('<H', self.head, 0xc, 0xfeff)
        self.head[0xe] = 12
        self.head[0xf] = 64
        self.ptr(0x20, self.string('TestModel'))
        struct.pack_into('<I', self.head, 0x10, self.string('TestModel'))
        self.ptr(0x28, fmdl)
        self.ptr(0x30, model_dict)
        self.ptr(0xa8, runtime_off)
        self.ptr(0xb0, 0x168)
        struct.pack_into('<H', self.head, 0xdc, 1)
        struct.pack_into('<IIQ', self.head, 0x168, 0x24, gpu_size, self.GPU_OFF)
        # runtime pointers already point at the runtime pool (0 == "filled in"); re-point them
        self.pointers = [(slot, runtime_off if value == 0 else value) for slot, value in self.pointers]
        for slot, value in self.pointers:
            struct.pack_into('<Q', self.head, slot, value)
        # relocation table after the runtime-pool block
        rlt_off = runtime_off + 0x120
        sections = [(0, self.GPU_OFF), (self.GPU_OFF, index_total),
                    (self.GPU_OFF + index_total, gpu_size - index_total),
                    (runtime_off, 0), (runtime_off, 0x120), (rlt_off, 0)]
        by_section = [[] for _ in sections]

        def section_of(value):
            for i, (off, size) in enumerate(sections[:5]):
                if value == 0:
                    return None
                if off <= value < off + size:
                    return i
            raise SystemExit('pointer 0x%x points nowhere' % value)
        for slot, value in self.pointers:
            which = section_of(value)
            if which is not None:
                by_section[which].append(slot)
        entries = [(slot, i) for i, slots in enumerate(by_section) for slot in slots]
        head = self.head
        struct.pack_into('<I', head, 0x18, rlt_off)
        body = bytearray()
        body += b'_RLT'
        body += struct.pack('<III', rlt_off, len(sections), 0)
        first = 0
        for i, (off, size) in enumerate(sections):
            body += struct.pack('<QIIII', 0, off, size, first, len(by_section[i]))
            first += len(by_section[i])
        for slot, _ in entries:
            body += struct.pack('<IHBB', slot, 1, 1, 0)
        out = bytearray(head) + self.gpu + b'\0' * 0x120 + bytes(body)
        struct.pack_into('<I', out, 0x1c, len(out))
        return bytes(out)


# ---------------------------------------------------------------------------------------------
# checks


def check_synthetic():
    data = Builder().build()
    model = bfres_model.Bfres(data)
    check_no_problems(model, 'the synthetic model validates')
    s = model.summary()
    check(s['shapes'] == 2 and s['meshes'] == 3 and s['vertices'] == 10,
          'the synthetic model has 2 shapes, 3 meshes, 10 vertices (%r)' % s)
    identity = model.rebuild(bfres_model.plan_reduce(model), identity=True)
    check(identity == data, 'an unchanged re-pack is byte-identical (%d bytes)' % len(identity))

    kept = bfres_model.Bfres(model.rebuild(bfres_model.plan_reduce(model, keep_lods=1)))
    check_no_problems(kept, 'keeping one level of detail validates')
    assert kept.shapes[0].mesh_count == 1
    check(kept.shapes[0].mesh_count == 1,
          'shape A keeps 1 of its 2 LODs (mesh count %d)' % kept.shapes[0].mesh_count)
    check(kept.vertex_buffers[0].count == 4,
          'shape A keeps its first LOD only (vertex count %d)' % kept.vertex_buffers[0].count)
    check(len(kept.data) < len(data), 'keeping one level of detail is smaller (%d < %d)'
          % (len(kept.data), len(data)))

    welded = bfres_model.Bfres(model.rebuild(bfres_model.plan_reduce(model, cell=2.0)))
    check_no_problems(welded, 'welding on a 2-unit grid validates')
    check(welded.vertex_buffers[0].count < model.vertex_buffers[0].count,
          'welding collapses shape A\'s vertices (%d -> %d)'
          % (model.vertex_buffers[0].count, welded.vertex_buffers[0].count))
    check(welded.index_buffers[0].count < model.index_buffers[0].count,
          'welding drops the triangles that become degenerate (%d -> %d indices)'
          % (model.index_buffers[0].count, welded.index_buffers[0].count))

    combined = bfres_model.Bfres(model.rebuild(bfres_model.plan_reduce(model, keep_lods=1, cell=2.0)))
    check_no_problems(combined, 'keeping one LOD and welding together validates')

    # (pool info at an offset other than 0x168: rebuild must patch that header, not 0x168)
    moved = bytearray(data)
    moved_off = 0x170
    moved[moved_off:moved_off + 16] = moved[0x168:0x178]
    moved[0x168:0x170] = b'\xAA' * 8
    struct.pack_into('<Q', moved, 0xb0, moved_off)
    moved_model = bfres_model.Bfres(bytes(moved))
    moved_kept = moved_model.rebuild(bfres_model.plan_reduce(moved_model, keep_lods=1))
    check(moved_kept[0x16c:0x170] == b'\xAA' * 4, 'rebuild does not overwrite 0x16c when pool info is elsewhere')
    check_no_problems(bfres_model.Bfres(moved_kept), 'rebuilding with pool info at 0x170 validates')
    check(struct.unpack_from('<I', moved_kept, moved_off + 4)[0] < model.gpu_size,
          'rebuild updates gpu_size at pool_info_off + 4')

    trunc = damaged(data, 0xb0, len(data) - 8, 8)
    try:
        bfres_model.Bfres(trunc)
    except bfres_model.BfresError:
        check(True, 'a truncated pool_info_off raises BfresError')
    except Exception as exc:
        check(False, 'a truncated pool_info_off raised %s instead of BfresError' % type(exc).__name__)
    else:
        check(False, 'a truncated pool_info_off was accepted')


def damaged(data, offset, value, size=4):
    out = bytearray(data)
    struct.pack_into({2: '<H', 4: '<I', 8: '<Q'}[size], out, offset, value)
    return bytes(out)


def check_validator_refuses():
    data = Builder().build()
    model = bfres_model.Bfres(data)
    mesh = model.shapes[0].meshes[0]
    info = struct.unpack_from('<Q', data, mesh.off + 0x18)[0]
    broken = damaged(data, info, mesh.index_count * 2 + 2)  # buffer size disagrees with the data
    problems = bfres_model.Bfres(broken).validate()
    check(any('buffer-info size' in p for p in problems), 'a wrong buffer size is reported')
    slot = next(slot for slot, _ in bfres_model.Bfres(data).rlt.slots()
                if struct.unpack_from('<Q', data, slot)[0])
    outside = struct.unpack_from('<Q', data, slot)[0] + 0x100000
    problems = bfres_model.Bfres(damaged(data, slot, outside, 8)).validate()
    check(any('outside its section' in p for p in problems),
          'a relocation pointer that leaves its section is reported')
    problems = bfres_model.Bfres(damaged(data, 0x1c, len(data) + 4)).validate()
    check(any('file size' in p for p in problems), 'a stale header file size is reported')
    try:
        optimise_model.optimise_bytes(broken)
    except bfres_model.BfresError as error:
        check('input' in str(error), 'optimise_bytes refuses an unsound input (%s)' % error)
    else:
        check(False, 'optimise_bytes refuses an unsound input')


def check_real(path):
    data = open(path, 'rb').read()
    model = bfres_model.Bfres(data)
    check_no_problems(model, 'the real model validates')
    identity = model.rebuild(bfres_model.plan_reduce(model), identity=True)
    check(identity == data, 'the real model re-packs byte-identically (%d bytes)' % len(data))
    kept = bfres_model.Bfres(model.rebuild(bfres_model.plan_reduce(model, keep_lods=4)))
    check_no_problems(kept, 'the real model\'s kept-LOD output validates')
    print('      real model: %d -> %d bytes (keep-lods 4)'
          % (len(data), len(kept.data)))


RUN_ALL_MODULES = []          # (only the opt-in path below would need zstandard: it does not)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--model', default='', help='a real .bfres to check too')
    args = parser.parse_args()
    check_synthetic()
    check_validator_refuses()
    path = args.model or __import__('os').environ.get('LONGSHOT_MODEL_TEST_FILE', '')
    if path:
        check_real(path)
    else:
        print('(no real model: set LONGSHOT_MODEL_TEST_FILE or --model to also check one)')
    if FAILURES:
        print('\n%d check(s) failed' % len(FAILURES))
        return 1
    print('\nall checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
