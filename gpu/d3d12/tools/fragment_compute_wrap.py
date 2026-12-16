"""Turn a small fragment SPIR-V module into a 32-thread compute module.

Compiler prototype, not yet wired into the D3D12 shader compiler. It supports exactly one vec4
input and one vec4 output, no builtins/images/derivatives, and straight-line
OpGroupNonUniformBallot / OpGroupNonUniformShuffle(float) operations. Subgroup operations are
lowered to a Workgroup shared array with OpControlBarrier, since the compute workgroup owns the
32 guest lanes.

The fragment entry becomes a regular function. A new compute entry (workgroup 32) loads the
input record at LocalInvocationIndex, calls the fragment function, and stores the output. The
fragment input/output globals become Private variables. The fragments' free variables (the
subgroup lane) are read from LocalInvocationIndex.
"""

import struct, sys
from pathlib import Path

src = Path(sys.argv[1]); dst = Path(sys.argv[2])
data = src.read_bytes()
w = list(struct.unpack('<%dI' % (len(data)//4), data))
assert w[0] == 0x07230203
header = w[:5]
insts = []
i = 5
while i < len(w):
    wc = w[i] >> 16
    insts.append(w[i:i+wc])
    i += wc
next_id = header[3]
def nid():
    global next_id
    r = next_id; next_id += 1; return r
def mk(op, *args):
    return [((len(args)+1) << 16) | op] + list(args)
def op(i): return i[0] & 0xffff

entry_i = next(i for i, x in enumerate(insts) if op(x) == 15)
entry = insts[entry_i]
frag_main = entry[2]
# name literal words (up to and including the null word) and interface ids
name = []
j = 3
while True:
    name.append(entry[j])
    if entry[j] == 0: break
    j += 1
iface = entry[j+1:]

ptr_type = {}
for ins in insts:
    if op(ins) == 32:
        ptr_type[ins[1]] = (ins[2], ins[3])
var_by_id = {}
first_fn = next(i for i, x in enumerate(insts) if op(x) == 54)
for ins in insts[:first_fn]:
    if op(ins) == 59:
        var_by_id[ins[2]] = ins
io_vars = []
for v in iface:
    ins = var_by_id.get(v)
    if ins is not None and ptr_type.get(ins[1], (None,))[0] in (1, 3):
        io_vars.append((v, ins[1], ins[3]))
assert len(io_vars) == 2, io_vars
input_var = next(v for v, t, sc in io_vars if sc == 1)
output_var = next(v for v, t, sc in io_vars if sc == 3)
v4 = None
for v, t, sc in io_vars:
    p = ptr_type[t][1]
    if v4 is None: v4 = p
    else: assert v4 == p
assert v4 is not None
# Every Input/Output pointer that the shader may access through an OpAccessChain needs a
# Private pointer type with the same pointee.
priv_ptr_by_pointee = {}
priv_map = {}
for orig_id, (sc, pointee) in ptr_type.items():
    if sc in (1, 3):
        if pointee not in priv_ptr_by_pointee:
            priv_ptr_by_pointee[pointee] = nid()
        priv_map[orig_id] = priv_ptr_by_pointee[pointee]
assert v4 in priv_ptr_by_pointee
priv_v4_ptr = priv_ptr_by_pointee[v4]
void = None; fn_type = None
for ins in insts:
    if op(ins) == 19: void = ins[1]
for ins in insts:
    if op(ins) == 54 and ins[2] == frag_main:
        fn_type = ins[4]
assert void is not None and fn_type is not None

uint = next((ins[1] for ins in insts if op(ins) == 21 and ins[2] == 32 and ins[3] == 0), None)
new_uint = uint is None
if new_uint: uint = nid()
float_type = next((ins[1] for ins in insts if op(ins) == 22 and ins[2] == 32), None)

# group sites
group_ops = [(i, ins) for i, ins in enumerate(insts) if op(ins) in (339, 345)]
fn_start = next(i for i, x in enumerate(insts) if op(x) == 54 and x[2] == frag_main)
fn_end = next(i for i in range(fn_start, len(insts)) if op(insts[i]) == 56)
for i, ins in group_ops:
    assert fn_start <= i < fn_end, 'group operation outside the fragment entry function'
has_ballot = any(op(ins) == 339 for _, ins in group_ops)
has_shuffle = any(op(ins) == 345 for _, ins in group_ops)
vec_types = {}
for ins in insts:
    if op(ins) == 23: vec_types[ins[1]] = (ins[2], ins[3])
for _, ins in group_ops:
    if op(ins) == 339:
        assert vec_types.get(ins[1]) == (uint, 4), 'ballot result is not a vector of four uint'
    else:
        assert float_type is not None and ins[1] == float_type, 'only float shuffles are supported'

# --- IDs for new types, constants and globals ---
uint_zero = nid()
uint_one = nid() if group_ops else None
uint_consts = [uint_zero]
if group_ops:
    uint_consts.append(uint_one)
    uint_consts.extend(nid() for _ in range(2, 32))
uint_32 = nid() if group_ops else None
uint_sem = nid() if group_ops else None
lane_id = nid() if group_ops else None
uarr = uarr_ptr = uint_wg_ptr = ballot_var = None
farr = farr_ptr = float_wg_ptr = shuffle_var = None
if has_ballot:
    uarr = nid(); uarr_ptr = nid(); uint_wg_ptr = nid(); ballot_var = nid()
if has_shuffle:
    farr = nid(); farr_ptr = nid(); float_wg_ptr = nid(); shuffle_var = nid()

rtarr = nid(); block = nid(); block_ptr = nid(); v4_sb_ptr = nid()
uint_in_ptr = nid(); records_var = nid(); outputs_var = nid(); local_index = nid()
compute_fn = nid(); entry_label = nid(); idx_val = nid(); rec_ptr = nid()
in_val = nid(); call_result = nid(); out_val = nid(); out_ptr = nid()

new_types = []
if new_uint:
    new_types.append(mk(21, uint, 32, 0))
new_types.append(mk(43, uint, uint_zero, 0))
if group_ops:
    new_types.append(mk(43, uint, uint_one, 1))
    for i in range(2, 32):
        new_types.append(mk(43, uint, uint_consts[i], i))
    new_types.append(mk(43, uint, uint_32, 32))
    new_types.append(mk(43, uint, uint_sem, 264))          # AcquireRelease | WorkgroupMemory
if has_ballot:
    new_types += [
        mk(28, uarr, uint, uint_32),
        mk(32, uarr_ptr, 4, uarr),
        mk(32, uint_wg_ptr, 4, uint),
    ]
if has_shuffle:
    new_types += [
        mk(28, farr, float_type, uint_32),
        mk(32, farr_ptr, 4, farr),
        mk(32, float_wg_ptr, 4, float_type),
    ]
new_types += [
    mk(29, rtarr, v4),
    mk(30, block, rtarr),
    mk(32, block_ptr, 12, block),
    mk(32, v4_sb_ptr, 12, v4),
    mk(32, uint_in_ptr, 1, uint),
]
for pointee, ptr in priv_ptr_by_pointee.items():
    new_types.append(mk(32, ptr, 6, pointee))
new_annotations = [
    mk(71, rtarr, 6, 16),
    mk(71, block, 2),
    mk(72, block, 0, 35, 0),
    mk(71, records_var, 34, 2), mk(71, records_var, 33, 0),
    mk(71, outputs_var, 34, 2), mk(71, outputs_var, 33, 1),
    mk(71, local_index, 11, 29),
]
new_globals = [
    mk(59, block_ptr, records_var, 12),
    mk(59, block_ptr, outputs_var, 12),
    mk(59, uint_in_ptr, local_index, 1),
]
if has_ballot:
    new_globals.append(mk(59, uarr_ptr, ballot_var, 4))
if has_shuffle:
    new_globals.append(mk(59, farr_ptr, shuffle_var, 4))

# The fresh uint constants need the same uint type the ballot result vector uses.
if group_ops:
    assert uint_consts[2] is not None

# --- lower group operations into Workgroup memory ---
# Find the insertion point after the entry block's local variables.
label_i = next(i for i in range(fn_start, fn_end) if op(insts[i]) == 248)
lane_insert = label_i + 1
while lane_insert < fn_end and op(insts[lane_insert]) == 59 and insts[lane_insert][3] == 7:
    lane_insert += 1

def lower_ballot(ins):
    res_type, res_id, pred = ins[1], ins[2], ins[4]
    out = []
    bit = nid(); sel = nid(); slot = nid()
    out += [
        mk(196, uint, bit, uint_one, lane_id),                    # 1u << lane
        mk(169, uint, sel, pred, bit, uint_zero),                 # pred ? bit : 0
        mk(65, uint_wg_ptr, slot, ballot_var, lane_id),
        mk(62, slot, sel),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
    ]
    acc = None
    for i in range(32):
        ptr = nid(); val = nid()
        out.append(mk(65, uint_wg_ptr, ptr, ballot_var, uint_consts[i]))
        out.append(mk(61, uint, val, ptr))
        if acc is None:
            acc = val
        else:
            nxt = nid(); out.append(mk(197, uint, nxt, acc, val)); acc = nxt
    out.append(mk(224, uint_consts[2], uint_consts[2], uint_sem))
    out.append(mk(80, res_type, res_id, acc, uint_zero, uint_zero, uint_zero))
    return out

def lower_shuffle(ins):
    res_type, res_id, value, index = ins[1], ins[2], ins[4], ins[5]
    out = []
    ptr = nid(); src_ptr = nid()
    out += [
        mk(65, float_wg_ptr, ptr, shuffle_var, lane_id),
        mk(62, ptr, value),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
        mk(65, float_wg_ptr, src_ptr, shuffle_var, index),
        mk(61, res_type, res_id, src_ptr),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
    ]
    return out

lowered = []
for idx, ins in enumerate(insts):
    if group_ops and idx == lane_insert:
        lowered.append(mk(61, uint, lane_id, local_index))
    if op(ins) in (339, 345):
        lowered.extend(lower_ballot(ins) if op(ins) == 339 else lower_shuffle(ins))
    else:
        lowered.append(ins)

# --- rewrite entry/interface/IO variables ---
new_insts = []
for ins in lowered:
    o = op(ins)
    if o in (15, 16):
        continue
    if o in (71, 72) and ins[1] in (input_var, output_var):
        continue
    if o == 65 and ins[1] in priv_map:
        ins = list(ins)
        ins[1] = priv_map[ins[1]]
    if o == 59 and ins[2] in (input_var, output_var):
        ins = list(ins)
        ins[1] = priv_v4_ptr
        ins[3] = 6
    new_insts.append(ins)

first_type = next(i for i, x in enumerate(new_insts) if 19 <= op(x) <= 39)
first_var = next(i for i, x in enumerate(new_insts) if op(x) == 59)
first_fn = next(i for i, x in enumerate(new_insts) if op(x) == 54)
new_entry = mk(15, 5, compute_fn, *name, local_index)
new_mode = mk(16, compute_fn, 17, 32, 1, 1)
mem_model = next(i for i, x in enumerate(new_insts) if op(x) == 14)
insert_at = mem_model + 1
out = []
out.extend(new_insts[:insert_at])
out.append(new_entry)
out.append(new_mode)
out.extend(new_insts[insert_at:first_type])
out.extend(new_annotations)
out.extend(new_insts[first_type:first_var])
out.extend(new_types)
out.extend(new_globals)
out.extend(new_insts[first_var:first_fn])
out.extend(new_insts[first_fn:])
out.append(mk(54, void, compute_fn, 0, fn_type))
out.append(mk(248, entry_label))
out.append(mk(61, uint, idx_val, local_index))
out.append(mk(65, v4_sb_ptr, rec_ptr, records_var, uint_zero, idx_val))
out.append(mk(61, v4, in_val, rec_ptr))
out.append(mk(62, input_var, in_val))
out.append(mk(57, void, call_result, frag_main))
out.append(mk(61, v4, out_val, output_var))
out.append(mk(65, v4_sb_ptr, out_ptr, outputs_var, uint_zero, idx_val))
out.append(mk(62, out_ptr, out_val))
out.append(mk(253))
out.append(mk(56))

header = list(header)
header[3] = next_id
words = header + [x for ins in out for x in ins]
dst.write_bytes(struct.pack('<%dI' % len(words), *words))
print(f'wrapped: {len(words)} SPIR-V words')
