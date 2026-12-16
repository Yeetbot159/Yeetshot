"""Turn a simple fragment SPIR-V module into a 32-thread compute module.

This is a compiler prototype, not yet wired into the D3D12 shader compiler. It supports exactly
one vec4 input and one vec4 output, no builtins, images, derivatives or subgroup operations. The
fragment entry becomes a regular function; a new compute entry (workgroup 32) loads the input
from a record buffer at LocalInvocationIndex, calls the fragment function, and stores the output
to a second buffer. The fragment input/output globals become Private variables.
"""

import struct, sys
from pathlib import Path

# minimal fragment -> compute wrapper: one vec4 input, one vec4 output, no textures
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
bound = header[3]
next_id = bound
def nid():
    global next_id
    r = next_id; next_id += 1; return r
def mk(op, *args):
    return [((len(args)+1) << 16) | op] + list(args)
def op(i): return i[0] & 0xffff

entry_i = next(i for i,x in enumerate(insts) if op(x)==15)
entry = insts[entry_i]
frag_model, frag_main = entry[1], entry[2]
# name literal words = up to and including the terminating zero word
name = []
j = 3
while True:
    name.append(entry[j])
    if entry[j] == 0: break
    j += 1
iface = entry[j+1:]
# pointer types
ptr_type = {}
for ins in insts:
    if op(ins)==32:
        ptr_type[ins[1]] = (ins[2], ins[3])
# globals
var_by_id = {}
first_fn = next(i for i,x in enumerate(insts) if op(x)==54)
globals_end = first_fn
for ins in insts[:globals_end]:
    if op(ins)==59:
        var_by_id[ins[2]] = ins
# input/output variables from the entry interface
io_vars = []
for v in iface:
    ins = var_by_id.get(v)
    if ins is not None and ptr_type.get(ins[1], (None,))[0] in (1,3):
        io_vars.append((v, ins[1], ins[3]))
assert len(io_vars) == 2, io_vars
input_var = next(v for v, t, sc in io_vars if sc == 1)
output_var = next(v for v, t, sc in io_vars if sc == 3)
# the common pointee (v4 float) of the IO pointer types
v4 = None
for v, t, sc in io_vars:
    p = ptr_type[t][1]
    if v4 is None: v4 = p
    else: assert v4 == p
assert v4 is not None
# void type and function type of the fragment main
void = None; fn_type = None
for ins in insts:
    if op(ins)==19: void = ins[1]
    if op(ins)==33 and ins[2] == void and len(ins) == 3: fn_type = ins[1]
# find function type used by frag main if needed
for ins in insts:
    if op(ins)==54 and ins[2] == frag_main:
        # OpFunction: result type, result id, control, function type
        fn_type = ins[4]
assert void is not None and fn_type is not None

# --- new types ---
uint = nid()
uint_zero = nid()
rtarr = nid()
block = nid()
block_ptr = nid()
v4_sb_ptr = nid()
priv_v4_ptr = nid()
uint_in_ptr = nid()
records_var = nid()
outputs_var = nid()
local_index = nid()
compute_fn = nid()
entry_label = nid()
idx_val = nid()
rec_ptr = nid()
in_val = nid()
call_result = nid()
out_val = nid()
out_ptr = nid()

new_types = [
    mk(21, uint, 32, 0),                     # uint
    mk(43, uint, uint_zero, 0),              # 0u
    mk(29, rtarr, v4),                       # runtime array of vec4
    mk(30, block, rtarr),                    # struct { vec4[] }
    mk(32, block_ptr, 12, block),            # ptr StorageBuffer block
    mk(32, v4_sb_ptr, 12, v4),               # ptr StorageBuffer vec4
    mk(32, priv_v4_ptr, 6, v4),              # ptr Private vec4
    mk(32, uint_in_ptr, 1, uint),            # ptr Input uint
]
new_annotations = [
    mk(71, rtarr, 6, 16),                    # ArrayStride 16
    mk(71, block, 2),                        # Block
    mk(72, block, 0, 35, 0),                 # Offset 0
    mk(71, records_var, 34, 2), mk(71, records_var, 33, 0),
    mk(71, outputs_var, 34, 2), mk(71, outputs_var, 33, 1),
    mk(71, local_index, 11, 29),             # BuiltIn LocalInvocationIndex
]
new_globals = [
    mk(59, block_ptr, records_var, 12),
    mk(59, block_ptr, outputs_var, 12),
    mk(59, uint_in_ptr, local_index, 1),
]
new_function = [
    mk(54, void, compute_fn, 0, fn_type),
    mk(248, entry_label),
    mk(61, uint, idx_val, local_index),
    mk(65, v4_sb_ptr, rec_ptr, records_var, uint_zero, idx_val),
    mk(61, v4, in_val, rec_ptr),
    mk(62, input_var, in_val),
    mk(57, void, call_result, frag_main),
    mk(61, v4, out_val, output_var),
    mk(65, v4_sb_ptr, out_ptr, outputs_var, uint_zero, idx_val),
    mk(62, out_ptr, out_val),
    mk(253),
    mk(56),
]

# --- rewrite ---
new_insts = []
for ins in insts:
    o = op(ins)
    if o in (15,16):                          # replace entry point / execution modes
        continue
    if o in (71,72) and ins[1] in (io_vars[0][0], io_vars[1][0]):
        continue
    if o == 59 and ins[2] in (io_vars[0][0], io_vars[1][0]):
        ins = list(ins)
        ins[1] = priv_v4_ptr
        ins[3] = 6
    new_insts.append(ins)
# insertion: annotations before first type; types before first global variable; globals before first function
first_type = next(i for i,x in enumerate(new_insts) if 19 <= op(x) <= 39)
first_var = next(i for i,x in enumerate(new_insts) if op(x)==59)
first_fn = next(i for i,x in enumerate(new_insts) if op(x)==54)
 
# EntryPoint and ExecutionMode come after MemoryModel and before debug/annotations.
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
out.extend(new_function)
# header: update bound
header = list(header)
header[3] = next_id
words = header + [x for ins in out for x in ins]
dst.write_bytes(struct.pack('<%dI' % len(words), *words))
print(f'wrapped: {len(words)} SPIR-V words')
