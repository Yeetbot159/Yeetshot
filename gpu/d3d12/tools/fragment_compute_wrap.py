"""Turn a fragment SPIR-V module into a 32-thread compute module.

Compiler prototype; the production C++ port is gpu/d3d12/d3d_fragment_wrap.cpp. It supports:
- one vec4 output;
- vec4 fragment attributes at locations 0..15, FragCoord, and SubgroupLocalInvocationId;
- straight-line OpGroupNonUniformAny, OpGroupNonUniformAll, OpGroupNonUniformBallot and
  uint/float OpGroupNonUniformShuffle, lowered to Workgroup shared memory with OpControlBarrier
  (the workgroup owns the 32 guest lanes); unsupported subgroup operations are refused;
- implicit image samples: the coordinate is exchanged with the 2x2 quad neighbours and the
  sample becomes OpImageSampleExplicitLod with the resulting screen-space gradients;
- OpDemoteToHelperInvocation: the lane keeps running (so barriers stay legal) and its output is
  accompanied by a zero validity word in a third buffer.

Still unsupported: loops/divergent control flow around the barriers, other builtins, other
image operands, OpKill, more than one output, and other fragment-only operations.

The fragment entry becomes a regular function. A new compute entry (workgroup 32) loads each
input from a record buffer (row 20 x vec4 per invocation; attributes at their location,
FragCoord at slot 16, active at slot 17.x) and stores the output to a second buffer. The fragment input/output globals
become Private variables. New buffers live in descriptor set 3 so the game's sets 0/1/2 are free.
"""

import struct, sys
from pathlib import Path

src = Path(sys.argv[1]); dst = Path(sys.argv[2])
data = src.read_bytes()
w = list(struct.unpack('<%dI' % (len(data)//4), data))
assert w[0] == 0x07230203
header = w[:5]
minor = (header[1] >> 8) & 0xff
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
name = []
j = 3
while True:
    name.append(entry[j])
    if entry[j] == 0: break
    j += 1
original_iface = entry[j+1:]

ptr_type = {}
for ins in insts:
    if op(ins) == 32:
        ptr_type[ins[1]] = (ins[2], ins[3])
var_by_id = {}
first_fn = next(i for i, x in enumerate(insts) if op(x) == 54)
for ins in insts[:first_fn]:
    if op(ins) == 59:
        var_by_id[ins[2]] = ins
decor = {}
for ins in insts:
    if op(ins) == 71:
        decor.setdefault(ins[1], []).append((ins[2], ins[3:]))

io_vars = []
for v in original_iface:
    ins = var_by_id.get(v)
    if ins is not None and ptr_type.get(ins[1], (None,))[0] in (1, 3):
        io_vars.append(v)
inputs, outputs = [], []
for v in io_vars:
    ins = var_by_id[v]
    (inputs if ins[3] == 1 else outputs).append(v)

# Find the common float-vec4 type and the uint type.
float_type = next((ins[1] for ins in insts if op(ins) == 22 and ins[2] == 32), None)
vec4 = None
for ins in insts:
    if op(ins) == 23 and ins[2] == float_type and ins[3] == 4:
        vec4 = ins[1]; break
uint = next((ins[1] for ins in insts if op(ins) == 21 and ins[2] == 32 and ins[3] == 0), None)
new_uint = uint is None
if new_uint: uint = nid()
vec_types = {}
for ins in insts:
    if op(ins) == 23:
        vec_types[ins[1]] = (ins[2], ins[3])
assert vec4 is not None and float_type is not None

def var_builtin(v):
    for d, args in decor.get(v, []):
        if d == 11: return args[0]
    return None
def var_location(v):
    for d, args in decor.get(v, []):
        if d == 30: return args[0]
    return None

input_plan = []     # (var id, kind, slot)
for v in inputs:
    ins = var_by_id[v]
    ty = ptr_type[ins[1]][1]
    builtin = var_builtin(v)
    loc = var_location(v)
    if builtin == 15:                       # FragCoord
        assert ty == vec4
        input_plan.append((v, 'fragcoord', 16))
    elif builtin in (29, 41):               # LocalInvocationIndex, SubgroupLocalInvocationId
        assert ty == uint
        input_plan.append((v, 'lane', None))
    elif loc is not None:
        assert ty == vec4, 'only vec4 fragment attributes are supported'
        assert 0 <= loc < 16, 'attribute locations 16 and above are outside the compute record'
        input_plan.append((v, 'attr', loc))
    else:
        raise SystemExit(f'unsupported fragment input {v}: builtin={builtin} location={loc}')
assert len(outputs) == 1, 'only one fragment output is supported'
out_var = outputs[0]
assert ptr_type[var_by_id[out_var][1]][1] == vec4, 'only a vec4 output is supported'

# Group operations.
def is_group_op(o):
    return 334 <= o <= 366 or o in (4431, 5110, 5111, 5296)

group_ops = [(i, ins) for i, ins in enumerate(insts) if op(ins) in (334, 335, 339, 345)]
fn_start = next(i for i, x in enumerate(insts) if op(x) == 54 and x[2] == frag_main)
fn_end = next(i for i in range(fn_start, len(insts)) if op(insts[i]) == 56)
for i, ins in group_ops:
    assert fn_start <= i < fn_end, 'group operation outside the fragment entry function'
for i, ins in enumerate(insts):
    assert not (is_group_op(op(ins)) and not (fn_start <= i < fn_end)), \
        'subgroup operation outside the fragment entry function'
    assert not (fn_start <= i < fn_end and is_group_op(op(ins)) and op(ins) not in (334, 335, 339, 345)), \
        'unsupported subgroup operation'
ballot = any(op(ins) == 339 for _, ins in group_ops)
any_all = any(op(ins) in (334, 335) for _, ins in group_ops)
has_active_mask = ballot or any_all
shuffle_types = set(ins[1] for _, ins in group_ops if op(ins) == 345)
assert shuffle_types <= {uint, float_type}, 'only uint and float shuffles are supported'
for _, ins in group_ops:
    if op(ins) == 339:
        assert vec_types.get(ins[1]) == (uint, 4), 'ballot result is not a vector of four uint'
uint_shared = ballot or any_all or uint in shuffle_types
float_shared = float_type in shuffle_types

# Implicit image samples. Each site exchanges its coordinate with the 2x2 quad neighbours
# (lane ^ 1 is x, lane ^ 2 is y) through a Workgroup array and samples with explicit gradients.
implicit_ops = [(i, ins) for i, ins in enumerate(insts) if op(ins) == 87]
for i, ins in implicit_ops:
    assert fn_start <= i < fn_end, 'implicit image sample outside the fragment entry function'
    assert len(ins) == 5, 'implicit image samples with extra image operands are not supported'
type_ids = {x[1] for x in insts if 19 <= op(x) <= 39}
def value_type_of(value_id, before):
    for ins in reversed(insts[:before]):
        if len(ins) > 2 and ins[2] == value_id and ins[1] in type_ids and not (19 <= op(ins) <= 39):
            return ins[1]
    raise SystemExit(f'cannot find the type of value {value_id}')
coord_type = None
for i, ins in implicit_ops:
    t = value_type_of(ins[4], i)
    assert vec_types.get(t) is not None and vec_types[t][0] == float_type, 'only float-vector image coordinates are supported'
    if coord_type is None:
        coord_type = t
    else:
        assert coord_type == t, 'all implicit samples must use the same coordinate type'

demote_ops = [i for i, ins in enumerate(insts) if op(ins) == 5380]
has_demote = bool(demote_ops)
active_var_needed = has_active_mask or has_demote
bool_type = next((ins[1] for ins in insts if op(ins) == 20), None)
new_bool = bool_type is None
if new_bool:
    bool_type = nid()
bool_true = bool_false = None
discard_ptr_type = discard_var = None
valid_rt = valid_block = valid_block_ptr = valid_var = uint_sb_ptr = None
if has_demote:
    bool_true = nid(); bool_false = nid()
    discard_ptr_type = nid(); discard_var = nid()
    valid_rt = nid(); valid_block = nid(); valid_block_ptr = nid(); valid_var = nid()
    uint_sb_ptr = nid()
active_ptr_type = active_var = float_zero = active_local = active_value = valid_final = None
if active_var_needed:
    active_ptr_type = nid(); active_var = nid(); float_zero = nid()
if has_active_mask:
    active_local = nid()
if has_demote:
    active_value = nid(); valid_final = nid()

# Allocate the private pointer types for every Input/Output pointer the shader may access.
priv_ptr_by_pointee = {}
priv_map = {}
for orig_id, (sc, pointee) in ptr_type.items():
    if sc in (1, 3):
        if pointee not in priv_ptr_by_pointee:
            priv_ptr_by_pointee[pointee] = nid()
        priv_map[orig_id] = priv_ptr_by_pointee[pointee]
assert vec4 in priv_ptr_by_pointee
if any(kind == 'lane' for _, kind, _slot in input_plan):
    assert uint in priv_ptr_by_pointee

# IDs.
uint_consts = [nid() for _ in range(32)]
uint_zero = uint_consts[0]
uint_one = uint_consts[1]
uint_32 = nid()
need_barrier = bool(group_ops) or bool(implicit_ops)
uint_sem = nid() if need_barrier else None
lane_id = nid() if need_barrier else None
uarr = uarr_ptr = uint_wg_ptr = uint_shared_var = None
farr = farr_ptr = float_wg_ptr = float_shared_var = None
if uint_shared:
    uarr = nid(); uarr_ptr = nid(); uint_wg_ptr = nid(); uint_shared_var = nid()
if float_shared:
    farr = nid(); farr_ptr = nid(); float_wg_ptr = nid(); float_shared_var = nid()
coord_arr = coord_arr_ptr = coord_wg_ptr = coord_shared_var = None
if implicit_ops:
    coord_arr = nid(); coord_arr_ptr = nid(); coord_wg_ptr = nid(); coord_shared_var = nid()
row8 = nid(); records_rt = nid(); records_block = nid(); records_block_ptr = nid()
rtarr = nid(); block = nid(); block_ptr = nid(); v4_sb_ptr = nid(); uint_in_ptr = nid()
records_var = nid(); outputs_var = nid(); local_index = nid()
uvec3 = nid(); uvec3_ptr = nid()
group_id = nid(); group_val = nid(); group_x = nid(); group_base = nid(); record_idx = nid()
compute_fn = nid(); entry_label = nid(); idx_val = nid(); rec_ptr = nid()
value = nid(); call_result = nid(); out_val = nid(); out_ptr = nid()
discarded_val = valid_val = valid_ptr = None
if has_demote:
    discarded_val = nid(); valid_val = nid(); valid_ptr = nid()

new_types = []
if new_uint:
    new_types.append(mk(21, uint, 32, 0))
if new_bool:
    new_types.append(mk(20, bool_type))
new_types.append(mk(23, uvec3, uint, 3))
new_types.append(mk(32, uvec3_ptr, 1, uvec3))
if active_var_needed:
    new_types.append(mk(43, float_type, float_zero, 0))
    new_types.append(mk(32, active_ptr_type, 6, bool_type))
for i in range(32):
    new_types.append(mk(43, uint, uint_consts[i], i))
new_types.append(mk(43, uint, uint_32, 32))
if need_barrier:
    new_types.append(mk(43, uint, uint_sem, 264))
if has_demote:
    new_types += [
        mk(41, bool_type, bool_true),
        mk(42, bool_type, bool_false),
        mk(32, discard_ptr_type, 6, bool_type),
        mk(29, valid_rt, uint),
        mk(30, valid_block, valid_rt),
        mk(32, valid_block_ptr, 12, valid_block),
        mk(32, uint_sb_ptr, 12, uint),
    ]
if uint_shared:
    new_types += [mk(28, uarr, uint, uint_32), mk(32, uarr_ptr, 4, uarr), mk(32, uint_wg_ptr, 4, uint)]
if float_shared:
    new_types += [mk(28, farr, float_type, uint_32), mk(32, farr_ptr, 4, farr),
                  mk(32, float_wg_ptr, 4, float_type)]
if implicit_ops:
    new_types += [mk(28, coord_arr, coord_type, uint_32), mk(32, coord_arr_ptr, 4, coord_arr),
                  mk(32, coord_wg_ptr, 4, coord_type)]
new_types += [
    mk(28, row8, vec4, uint_consts[20]),
    mk(29, records_rt, row8),
    mk(30, records_block, records_rt),
    mk(32, records_block_ptr, 12, records_block),
    mk(29, rtarr, vec4),
    mk(30, block, rtarr),
    mk(32, block_ptr, 12, block),
    mk(32, v4_sb_ptr, 12, vec4),
    mk(32, uint_in_ptr, 1, uint),
]
for pointee, ptr in priv_ptr_by_pointee.items():
    new_types.append(mk(32, ptr, 6, pointee))

new_annotations = [
    mk(71, row8, 6, 16),
    mk(71, records_rt, 6, 320),
    mk(71, records_block, 2),
    mk(72, records_block, 0, 35, 0),
    mk(71, rtarr, 6, 16),
    mk(71, block, 2),
    mk(72, block, 0, 35, 0),
    mk(71, records_var, 34, 3), mk(71, records_var, 33, 0),
    mk(71, outputs_var, 34, 3), mk(71, outputs_var, 33, 1),
    mk(71, local_index, 11, 29),
    mk(71, group_id, 11, 26),
]
if has_demote:
    new_annotations += [
        mk(71, valid_rt, 6, 4),
        mk(71, valid_block, 2),
        mk(72, valid_block, 0, 35, 0),
        mk(71, valid_var, 34, 3), mk(71, valid_var, 33, 2),
    ]
new_globals = [
    mk(59, records_block_ptr, records_var, 12),
    mk(59, block_ptr, outputs_var, 12),
    mk(59, uint_in_ptr, local_index, 1),
    mk(59, uvec3_ptr, group_id, 1),
]
if uint_shared:
    new_globals.append(mk(59, uarr_ptr, uint_shared_var, 4))
if float_shared:
    new_globals.append(mk(59, farr_ptr, float_shared_var, 4))
if implicit_ops:
    new_globals.append(mk(59, coord_arr_ptr, coord_shared_var, 4))
if has_demote:
    new_globals += [
        mk(59, discard_ptr_type, discard_var, 6, bool_false),
        mk(59, valid_block_ptr, valid_var, 12),
    ]
if active_var_needed:
    new_globals.append(mk(59, active_ptr_type, active_var, 6))

# Lower group operations into Workgroup memory.
group_i = next((i for i, x in enumerate(insts) if op(x) == 54 and x[2] == frag_main), None)
label_i = next(i for i in range(fn_start, fn_end) if op(insts[i]) == 248)
lane_insert = label_i + 1
while lane_insert < fn_end and op(insts[lane_insert]) == 59 and insts[lane_insert][3] == 7:
    lane_insert += 1

def make_mask(out, pred, invert):
    bit = nid(); sel = nid(); active_sel = nid(); slot = nid()
    out += [
        mk(196, uint, bit, uint_one, lane_id),
    ]
    if invert:
        out.append(mk(169, uint, sel, pred, uint_zero, bit))
    else:
        out.append(mk(169, uint, sel, pred, bit, uint_zero))
    out += [
        mk(169, uint, active_sel, active_local, sel, uint_zero),
        mk(65, uint_wg_ptr, slot, uint_shared_var, lane_id),
        mk(62, slot, active_sel),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
    ]
    acc = None
    for i in range(32):
        ptr = nid(); val = nid()
        out.append(mk(65, uint_wg_ptr, ptr, uint_shared_var, uint_consts[i]))
        out.append(mk(61, uint, val, ptr))
        if acc is None:
            acc = val
        else:
            nxt = nid(); out.append(mk(197, uint, nxt, acc, val)); acc = nxt
    out.append(mk(224, uint_consts[2], uint_consts[2], uint_sem))
    return acc

def lower_ballot(ins):
    res_type, res_id, pred = ins[1], ins[2], ins[4]
    out = []
    acc = make_mask(out, pred, False)
    out.append(mk(80, res_type, res_id, acc, uint_zero, uint_zero, uint_zero))
    return out

def lower_any(ins):
    res_type, res_id, pred = ins[1], ins[2], ins[4]
    out = []
    acc = make_mask(out, pred, False)
    out.append(mk(171, res_type, res_id, acc, uint_zero))
    return out

def lower_all(ins):
    res_type, res_id, pred = ins[1], ins[2], ins[4]
    out = []
    acc = make_mask(out, pred, True)
    out.append(mk(170, res_type, res_id, acc, uint_zero))
    return out

def lower_shuffle(ins):
    res_type, res_id, value_id, index = ins[1], ins[2], ins[4], ins[5]
    if res_type == uint:
        ptr_type_id, var, elem_ptr = uint_wg_ptr, uint_shared_var, uint_wg_ptr
    else:
        ptr_type_id, var, elem_ptr = float_wg_ptr, float_shared_var, float_wg_ptr
    out = []
    ptr = nid(); src_ptr = nid()
    out += [
        mk(65, elem_ptr, ptr, var, lane_id),
        mk(62, ptr, value_id),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
        mk(65, elem_ptr, src_ptr, var, index),
        mk(61, res_type, res_id, src_ptr),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
    ]
    return out

def lower_implicit(ins):
    # (OpImageSampleImplicitLod operands are result type, result id, image, coordinate)
    res_type, res_id, image, coord = ins[1], ins[2], ins[3], ins[4]
    out = []
    nbx = nid(); nby = nid(); stp = nid(); xp = nid(); yp = nid()
    xv = nid(); yv = nid(); dx = nid(); dy = nid()
    out += [
        mk(198, uint, nbx, lane_id, uint_consts[1]),
        mk(198, uint, nby, lane_id, uint_consts[2]),
        mk(65, coord_wg_ptr, stp, coord_shared_var, lane_id),
        mk(62, stp, coord),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
        mk(65, coord_wg_ptr, xp, coord_shared_var, nbx),
        mk(61, coord_type, xv, xp),
        mk(65, coord_wg_ptr, yp, coord_shared_var, nby),
        mk(61, coord_type, yv, yp),
        mk(131, coord_type, dx, xv, coord),
        mk(131, coord_type, dy, yv, coord),
        mk(224, uint_consts[2], uint_consts[2], uint_sem),
        mk(88, res_type, res_id, image, coord, 4, dx, dy),
    ]
    return out

lowered = []
for idx, ins in enumerate(insts):
    if need_barrier and idx == lane_insert:
        lowered.append(mk(61, uint, lane_id, local_index))
    if has_active_mask and idx == lane_insert:
        lowered.append(mk(61, bool_type, active_local, active_var))
    if op(ins) == 5380:
        lowered.append(mk(62, discard_var, bool_true))
    elif op(ins) == 87:
        lowered.extend(lower_implicit(ins))
    elif op(ins) in (339, 345):
        lowered.extend(lower_ballot(ins) if op(ins) == 339 else lower_shuffle(ins))
    elif op(ins) in (334, 335):
        lowered.extend(lower_all(ins) if op(ins) == 334 else lower_any(ins))
    else:
        lowered.append(ins)

new_insts = []
io_set = set(inputs) | set(outputs)
for ins in lowered:
    o = op(ins)
    if o in (15, 16):
        continue
    if o in (71, 72) and ins[1] in io_set:
        continue
    if o == 65 and ins[1] in priv_map:
        ins = list(ins); ins[1] = priv_map[ins[1]]
    if o == 59 and ins[2] in io_set:
        ins = list(ins); ins[1] = priv_map[ins[1]]; ins[3] = 6
    new_insts.append(ins)

first_fn_i = next(i for i, x in enumerate(new_insts) if op(x) == 54)
if minor < 4:
    new_entry_iface = [local_index, group_id]
else:
    new_entry_iface = []
    seen = set()
    for v in [local_index, group_id] + original_iface + [records_var, outputs_var] + (
            [uint_shared_var] if uint_shared else []) + ([float_shared_var] if float_shared else []) + (
            [coord_shared_var] if implicit_ops else []) + (
            [discard_var, valid_var] if has_demote else []) + (
            [active_var] if active_var_needed else []):
        if v not in seen:
            seen.add(v); new_entry_iface.append(v)
new_entry = mk(15, 5, compute_fn, *name, *new_entry_iface)
new_mode = mk(16, compute_fn, 17, 32, 1, 1)
global_part = new_insts[:first_fn_i]
body = new_insts[first_fn_i:]
other, type_consts, global_vars = [], [], []
for ins in global_part:
    o = op(ins)
    if o == 1 or 19 <= o <= 53:      # OpUndef, types and constants
        type_consts.append(ins)
    elif o == 59:
        global_vars.append(ins)
    else:
        other.append(ins)
mem_model = next(i for i, x in enumerate(other) if op(x) == 14)
insert_at = mem_model + 1
out = other[:insert_at] + [new_entry, new_mode] + other[insert_at:] + new_annotations + type_consts + new_types + new_globals + global_vars + body

# New compute entry.
fn_type = next(x[4] for x in insts if op(x) == 54 and x[2] == frag_main)
void = next(x[1] for x in insts if op(x) == 19)
out.append(mk(54, void, compute_fn, 0, fn_type))
out += [
    mk(248, entry_label),
    mk(61, uint, idx_val, local_index),
    mk(61, uvec3, group_val, group_id),
    mk(81, uint, group_x, group_val, 0),
    mk(132, uint, group_base, group_x, uint_32),
    mk(128, uint, record_idx, group_base, idx_val),
]
for v, kind, slot in input_plan:
    if kind == 'lane':
        out.append(mk(62, v, idx_val))
    else:
        ptr = nid(); val = nid()
        out += [
            mk(65, v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[slot]),
            mk(61, vec4, val, ptr),
            mk(62, v, val),
        ]
if active_var_needed:
    ptr = nid(); vec = nid(); comp = nid(); active = nid()
    out += [
        mk(65, v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[17]),
        mk(61, vec4, vec, ptr),
        mk(81, float_type, comp, vec, 0),
        mk(183, bool_type, active, comp, float_zero),
        mk(62, active_var, active),
    ]
out.append(mk(57, void, call_result, frag_main))
out += [
    mk(61, vec4, out_val, out_var),
    mk(65, v4_sb_ptr, out_ptr, outputs_var, uint_zero, record_idx),
    mk(62, out_ptr, out_val),
]
if has_demote:
    out += [
        mk(61, bool_type, discarded_val, discard_var),
        mk(61, bool_type, active_value, active_var),
        mk(169, uint, valid_val, active_value, uint_one, uint_zero),
        mk(169, uint, valid_final, discarded_val, uint_zero, valid_val),
        mk(65, uint_sb_ptr, valid_ptr, valid_var, uint_zero, record_idx),
        mk(62, valid_ptr, valid_final),
    ]
out += [mk(253), mk(56)]

header = list(header)
header[3] = next_id
words = header + [x for ins in out for x in ins]
dst.write_bytes(struct.pack('<%dI' % len(words), *words))
print(f'wrapped: {len(words)} SPIR-V words, inputs={len(input_plan)}, group_ops={len(group_ops)}')
