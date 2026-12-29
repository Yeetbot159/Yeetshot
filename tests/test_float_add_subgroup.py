"""Verify subgroup admission reduces CAS contention without combining operands.

Compute invocations take turns entering the CAS loop, which receives each original operand
and returns its own old value. The fixture checks RED and ATOM, subgroup support and fragment
fallback, and validates generated modules when spirv-val is available.

With profile.combine_f32_adds (the Direct3D 12 back end) a subgroup's adds to a word are one add of their sum. That module is
also run where the PC has a Vulkan driver (Mesa's lavapipe is enough): each word's sum and each invocation's old value.

    python -I -B tests/test_float_add_subgroup.py --headers <SPIRV-Headers/include> [--cxx g++] [--spirv-val spirv-val]
"""
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{spirv_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
SPIRV = VK / "eden" / "shader_recompiler" / "backend" / "spirv"


def block(text, marker, start=0):
    at = text.index(marker, start)
    end = text.index("{", at) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[at:end]


def between(text, start, end, what):
    if start not in text or end not in text[text.index(start):]:
        raise SystemExit("FAIL: %s: no '%s' ... '%s'" % (what, start, end))
    at = text.index(start)
    return text[at:text.index(end, at)]


def cut(text, marker, what):
    if marker not in text:
        raise SystemExit("FAIL: %s: no '%s'" % (what, marker))
    return block(text, marker)


FIXTURE = r"""
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>
#include <sirit/sirit.h>
#include "shader_recompiler/profile.h"
#include "shader_recompiler/stage.h"
using Sirit::Id;
using Shader::Stage;
struct NotImplementedException : std::runtime_error {
    template <typename... A> explicit NotImplementedException(const char* what, A&&...) : std::runtime_error(what) {}
};
static bool g_result_read = false;   // (the add's result read: ATOM; not read: RED)
namespace IR {
struct Value {   // (immediate binding and offset, or an id: what the fixture's adds use)
    u32 value;
    Id id{};
    bool IsImmediate() const { return !Sirit::ValidId(id); }
    u32 U32() const { return value; }
};
struct Inst {
    bool HasUses() const { return g_result_read; }
};
}
enum class Operation { Increment, Decrement, FPAdd, FPMin, FPMax };
struct StorageTypeDefinition { Id array{}; Id element{}; };
struct StorageTypes { StorageTypeDefinition U32, F32; };
struct StorageDefinitions { Id U32{}; Id F32{}; };
struct Info { bool uses_atomic_f32_add{}; };
struct EmitContext : Sirit::Module {
    using Sirit::Module::Module;
    Shader::Profile profile{};
    Stage stage{Stage::Compute};
    bool mesh_fallback{};
    Id U1{};
    std::array<Id, 5> U32{}, F32{};
    Id u32_zero_value{};
    bool uses_explicit_workgroup_layout{};
    Id shared_memory_u32{};
    StorageTypes storage_types{};
    std::array<StorageDefinitions, 1> ssbos{};
    Id Ssbo(size_t index, Id StorageDefinitions::*member, Id) { return ssbos[index].*member; }   // (no StorageArrayMode here)
    Id f32_add_cas{};
    Id f32_red_cas{};
    bool native_f32_add{};
    Id Const(u32 value) { return Constant(U32[1], value); }
    Id Def(const IR::Value& v) { return v.id; }
    void define_storage_buffers(const Info& info);
};
// (unpack_half.h: a pair of halves, which no add here holds)
static Id UnpackHalfPair(EmitContext& ctx, Id word) { return ctx.OpUnpackHalf2x16(ctx.F32[2], word); }
@@CAS@@
void EmitContext::define_storage_buffers(const Info& info) {
@@DECIDE@@
@@ADDS@@
}
@@ATOMIC@@
int main(int argc, char** argv) {
    // (output, stage, subgroup support, result read, mesh fallback, combine_f32_adds, a module to run)
    if (argc < 6) return 2;
    EmitContext ctx{0x00010600};
    ctx.stage = std::strcmp(argv[2], "fragment") ? Stage::Compute : Stage::Fragment;
    ctx.mesh_fallback = argv[5][0] == '1';
    ctx.profile.supported_spirv = 0x00010600;
    ctx.profile.support_descriptor_aliasing = true;
    ctx.profile.supported_subgroup_stages = argv[3][0] == '1' ? 0x7F : 0;
    g_result_read = argv[4][0] == '1';
    ctx.profile.combine_f32_adds = argc > 6 && argv[6][0] == '1';
    const bool to_run = argc > 7 && argv[7][0] == '1';
    ctx.AddCapability(spv::Capability::Shader);
    ctx.AddCapability(spv::Capability::VariablePointersStorageBuffer);   // (as DefineStorageBuffers for a program with a float add)
    ctx.AddExtension("SPV_KHR_storage_buffer_storage_class");
    ctx.SetMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const Id void_t{ctx.TypeVoid()};
    ctx.U1 = ctx.TypeBool();
    ctx.U32[1] = ctx.TypeInt(32, false);
    ctx.F32[1] = ctx.TypeFloat(32);
    ctx.F32[2] = ctx.TypeVector(ctx.F32[1], 2);
    ctx.u32_zero_value = ctx.Constant(ctx.U32[1], 0u);
    std::vector<Id> interfaces;
    {   // (the u32 view, as DefineSsbos)
        const Id array{ctx.TypeRuntimeArray(ctx.U32[1])};
        ctx.Decorate(array, spv::Decoration::ArrayStride, 4U);
        const Id block{ctx.TypeStruct(array)};
        ctx.Decorate(block, spv::Decoration::Block);
        ctx.MemberDecorate(block, 0, spv::Decoration::Offset, 0U);
        ctx.storage_types.U32.array = ctx.TypePointer(spv::StorageClass::StorageBuffer, block);
        ctx.storage_types.U32.element = ctx.TypePointer(spv::StorageClass::StorageBuffer, ctx.U32[1]);
        const Id var{ctx.AddGlobalVariable(ctx.storage_types.U32.array, spv::StorageClass::StorageBuffer)};
        ctx.Decorate(var, spv::Decoration::Binding, 0U);
        ctx.Decorate(var, spv::Decoration::DescriptorSet, 0U);
        ctx.ssbos[0].U32 = var;
        interfaces.push_back(var);
    }
    Id out_var{}, in_all{}, u32_in{};
    if (to_run) {   // (each invocation's old value goes to its word of a second buffer)
        const Id array{ctx.TypeRuntimeArray(ctx.F32[1])};
        ctx.Decorate(array, spv::Decoration::ArrayStride, 4U);
        const Id block{ctx.TypeStruct(array)};
        ctx.Decorate(block, spv::Decoration::Block);
        ctx.MemberDecorate(block, 0, spv::Decoration::Offset, 0U);
        out_var = ctx.AddGlobalVariable(ctx.TypePointer(spv::StorageClass::StorageBuffer, block), spv::StorageClass::StorageBuffer);
        ctx.Decorate(out_var, spv::Decoration::Binding, 1U);
        ctx.Decorate(out_var, spv::Decoration::DescriptorSet, 0U);
        const Id uvec3{ctx.TypeVector(ctx.U32[1], 3)};
        const Id uvec3_in{ctx.TypePointer(spv::StorageClass::Input, uvec3)};
        u32_in = ctx.TypePointer(spv::StorageClass::Input, ctx.U32[1]);
        in_all = ctx.AddGlobalVariable(uvec3_in, spv::StorageClass::Input);
        ctx.Decorate(in_all, spv::Decoration::BuiltIn, spv::BuiltIn::GlobalInvocationId);
        interfaces.push_back(out_var), interfaces.push_back(in_all);
    }
    Info info{true};
    ctx.define_storage_buffers(info);
    const Id main_id{ctx.OpFunction(void_t, spv::FunctionControlMask::MaskNone, ctx.TypeFunction(void_t))};
    ctx.AddLabel();
    IR::Inst add{};
    if (to_run) {   // (invocation n adds n % 7 + 1 to word (n * 5 >> 2) % 5: several words in a subgroup, in no order)
        const Id n{ctx.OpLoad(ctx.U32[1], ctx.OpAccessChain(u32_in, in_all, ctx.u32_zero_value))};
        const Id word{ctx.OpUMod(ctx.U32[1], ctx.OpShiftRightLogical(ctx.U32[1], ctx.OpIMul(ctx.U32[1], n, ctx.Const(5U)), ctx.Const(2U)), ctx.Const(5U))};
        const Id value{ctx.OpConvertUToF(ctx.F32[1], ctx.OpIAdd(ctx.U32[1], ctx.OpUMod(ctx.U32[1], n, ctx.Const(7U)), ctx.Const(1U)))};
        IR::Value offset{0, ctx.OpShiftLeftLogical(ctx.U32[1], word, ctx.Const(2U))};
        const Id old{Shader::Backend::SPIRV::EmitStorageAtomicAddF32(ctx, @@INST@@IR::Value{0}, offset, value)};
        const Id f32_out{ctx.TypePointer(spv::StorageClass::StorageBuffer, ctx.F32[1])};
        ctx.OpStore(ctx.OpAccessChain(f32_out, out_var, ctx.u32_zero_value, n), old);
    } else {
        Shader::Backend::SPIRV::EmitStorageAtomicAddF32(ctx, @@INST@@IR::Value{0}, IR::Value{8}, ctx.Constant(ctx.F32[1], 1.0f));
    }
    ctx.OpReturn();
    ctx.OpFunctionEnd();
    (void)add;
    // (a compute module whatever the stage the decision was told: the module is only for spirv-val)
    ctx.AddEntryPoint(spv::ExecutionModel::GLCompute, main_id, "main", interfaces);
    ctx.AddExecutionMode(main_id, spv::ExecutionMode::LocalSize, 64u, 1u, 1u);
    const std::vector<u32> code{ctx.Assemble()};
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) return 3;
    std::fwrite(code.data(), 4, code.size(), f);
    std::fclose(f);
    return 0;
}
"""

RUNNER = r"""
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#define OK(x) do { if ((x) != VK_SUCCESS) { std::printf("%s failed\n", #x); return 1; } } while (0)
int main(int, char** argv) {
    std::vector<uint32_t> code(1 << 16);
    FILE* f = std::fopen(argv[1], "rb");
    code.resize(std::fread(code.data(), 4, code.size(), f)), std::fclose(f);
    const uint32_t groups = std::atoi(argv[2]);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst)) return 77;
    uint32_t n = 16;
    VkPhysicalDevice gpus[16], gpu{};
    vkEnumeratePhysicalDevices(inst, &n, gpus);
    VkPhysicalDeviceSubgroupProperties sub{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sub};
    for (uint32_t i = 0; i < n && !gpu; i++) {
        vkGetPhysicalDeviceProperties2(gpus[i], &props);
        const VkSubgroupFeatureFlags want = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
        if ((sub.supportedOperations & want) == want && props.properties.apiVersion >= VK_API_VERSION_1_3) gpu = gpus[i];
    }
    if (!gpu) return 77;
    float one = 1;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueCount = 1, q.pQueuePriorities = &one;
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    f11.variablePointersStorageBuffer = 1;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f11};
    dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &q;
    VkDevice dev;
    if (vkCreateDevice(gpu, &dci, nullptr, &dev)) return 77;
    VkQueue queue;
    vkGetDeviceQueue(dev, 0, 0, &queue);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mp);
    const VkDeviceSize sizes[2] = {5 * 4, VkDeviceSize(groups) * 64 * 4};
    VkBuffer buf[2];
    void* at[2];
    for (int i = 0; i < 2; i++) {
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        b.size = sizes[i], b.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        OK(vkCreateBuffer(dev, &b, nullptr, &buf[i]));
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(dev, buf[i], &r);
        VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        a.allocationSize = r.size;
        for (uint32_t t = 0; t < mp.memoryTypeCount; t++)
            if ((r.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & 6) == 6) { a.memoryTypeIndex = t; break; }
        VkDeviceMemory m;
        OK(vkAllocateMemory(dev, &a, nullptr, &m));
        OK(vkBindBufferMemory(dev, buf[i], m, 0));
        OK(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, &at[i]));
        std::memset(at[i], 0, sizes[i]);
    }
    VkDescriptorSetLayoutBinding lb[2]{{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo lc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lc.bindingCount = 2, lc.pBindings = lb;
    VkDescriptorSetLayout dsl;
    OK(vkCreateDescriptorSetLayout(dev, &lc, nullptr, &dsl));
    VkPipelineLayoutCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pc.setLayoutCount = 1, pc.pSetLayouts = &dsl;
    VkPipelineLayout pl;
    OK(vkCreatePipelineLayout(dev, &pc, nullptr, &pl));
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.codeSize = code.size() * 4, sm.pCode = code.data();
    VkShaderModule mod;
    OK(vkCreateShaderModule(dev, &sm, nullptr, &mod));
    VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main"};
    cp.layout = pl;
    VkPipeline pipe;
    OK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &pipe));
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1, dp.poolSizeCount = 1, dp.pPoolSizes = &ps;
    VkDescriptorPool pool;
    OK(vkCreateDescriptorPool(dev, &dp, nullptr, &pool));
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1, &dsl};
    VkDescriptorSet set;
    OK(vkAllocateDescriptorSets(dev, &da, &set));
    for (uint32_t i = 0; i < 2; i++) {
        VkDescriptorBufferInfo bi{buf[i], 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, i, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi};
        vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
    }
    VkCommandPoolCreateInfo cc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool cpool;
    OK(vkCreateCommandPool(dev, &cc, nullptr, &cpool));
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    OK(vkAllocateCommandBuffers(dev, &ca, &cb));
    VkCommandBufferBeginInfo bg{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &bg);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(cb, groups, 1, 1);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1, si.pCommandBuffers = &cb;
    OK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(queue));
    f = std::fopen(argv[3], "wb");
    for (int i = 0; i < 2; i++) std::fwrite(at[i], 1, sizes[i], f);
    std::fclose(f);
    std::printf("%s, %u lanes", props.properties.deviceName, sub.subgroupSize);
    std::fflush(stdout), std::_Exit(0);
}
"""

OP_CAPABILITY, OP_ENTRY_POINT, OP_FUNCTION, OP_FUNCTION_END, OP_FUNCTION_CALL = 17, 15, 54, 56, 57
OP_ATOMIC_COMPARE_EXCHANGE, OP_ELECT, OP_BROADCAST_FIRST, OP_GROUP_FADD = 230, 333, 338, 350
CAP_GROUP_NON_UNIFORM, CAP_ARITHMETIC, CAP_BALLOT = 61, 63, 64
GROUP_OPS = (OP_ELECT, OP_BROADCAST_FIRST, OP_GROUP_FADD)


def instructions(words):
    i = 5
    while i < len(words):
        n = words[i] >> 16
        yield words[i] & 0xFFFF, words[i + 1:i + n]
        i += n


def functions(ops):
    """Each function's id, the ops in it and the functions it calls; and the entry point's id."""
    funcs, current, entry = {}, None, None
    for op, operands in ops:
        if op == OP_ENTRY_POINT:
            entry = operands[1]
        elif op == OP_FUNCTION:
            current = operands[1]
            funcs[current] = {"ops": [], "calls": []}
        elif op == OP_FUNCTION_END:
            current = None
        elif current is not None:
            funcs[current]["ops"].append((op, operands))
            if op == OP_FUNCTION_CALL:
                funcs[current]["calls"].append(operands[2])
    return funcs, entry


def check_combined(name, ops):
    """profile.combine_f32_adds: a round sums one word's adds, one invocation adds the sum, and the rounds are counted."""
    funcs, entry = functions(ops)
    caps = {operands[0] for op, operands in ops if op == OP_CAPABILITY}
    if not {CAP_GROUP_NON_UNIFORM, CAP_ARITHMETIC, CAP_BALLOT} <= caps:
        raise SystemExit("FAIL: %s: a group operation's capability is missing" % name)
    if sum(op == OP_ATOMIC_COMPARE_EXCHANGE for op, _ in ops) != 1:
        raise SystemExit("FAIL: %s: want the loop's one compare-exchange" % name)
    loop = [f for f, body in funcs.items() if any(op == OP_ATOMIC_COMPARE_EXCHANGE for op, _ in body["ops"])][0]
    sums = [f for f, body in funcs.items() if any(op == OP_GROUP_FADD for op, _ in body["ops"])]
    if len(sums) != 1 or funcs[entry]["calls"] != sums or funcs[sums[0]]["calls"] != [loop]:
        raise SystemExit("FAIL: %s: the add does not reach the compare-exchange loop through the subgroup's sum" % name)
    body = funcs[sums[0]]["ops"]
    made = {args[1]: (op, args) for op, args in body if len(args) > 1 and op not in (62, 246, 247, 249, 250)}
    reduce = [args for op, args in body if op == OP_GROUP_FADD and args[3] == 0]
    elect = [args[1] for op, args in body if op == OP_ELECT]
    call = [args for op, args in body if op == OP_FUNCTION_CALL]
    if len(reduce) != 1 or len(elect) != 1 or len(call) != 1 or call[0][4] != reduce[0][1]:
        raise SystemExit("FAIL: %s: the loop does not take the subgroup's sum" % name)
    # every group operation in a block each invocation runs: none in the elected one's
    label, at, branch = None, {}, {}
    for op, args in body:
        if op == 248:
            label = args[0]
        at.setdefault(label, []).append(op)
        if op == 250:
            branch[args[0]] = args[1:]
    if elect[0] not in branch or at[branch[elect[0]][0]].count(OP_FUNCTION_CALL) != 1:
        raise SystemExit("FAIL: %s: the add is not the elected invocation's alone" % name)
    if any(op in GROUP_OPS for op in at[branch[elect[0]][0]]):
        raise SystemExit("FAIL: %s: a group operation where only the elected invocation is" % name)
    # the loop's exit: this invocation's word was served, or the rounds ran out; never what the subgroup elects
    out = [made.get(cond) for cond in branch if cond != elect[0]]
    if len(out) != 1 or not out[0] or out[0][0] != 166:   # (OpLogicalOr)
        raise SystemExit("FAIL: %s: the loop has no exit of its own" % name)
    count = made.get(out[0][1][3])
    constants = {args[1]: args[2] for op, args in ops if op == 43 and len(args) == 3}
    if not count or count[0] != 174 or not 64 <= constants.get(count[1][3], 0) <= 1024:   # (OpUGreaterThanEqual)
        raise SystemExit("FAIL: %s: nothing bounds the rounds" % name)
    return "one add for each subgroup and word, its rounds counted"


def run_module(tmp, cxx, spv, invocations):
    """Runs the module on the PC's Vulkan driver (Mesa's lavapipe does) and checks each word and each old value, or None
    when there is no Vulkan to build with or no device that can."""
    exe, src, out = tmp / "runner.exe", tmp / "runner.cpp", tmp / "run.bin"
    if not exe.exists():
        src.write_text(RUNNER, encoding="utf-8")
        r = subprocess.run([cxx, "-std=c++20", "-O1", str(src), "-lvulkan", "-o", str(exe)], capture_output=True, text=True,
                           timeout=120)
        if r.returncode:
            return None
    r = subprocess.run([str(exe), str(spv), str(invocations // 64), str(out)], capture_output=True, text=True, timeout=120)
    if r.returncode == 77:
        return None
    if r.returncode:
        print(r.stdout + r.stderr)
        raise SystemExit("FAIL: the module did not run")
    data = struct.unpack("<%df" % (5 + invocations), out.read_bytes())
    words, old = data[:5], data[5:]
    for w in range(5):
        # (whole numbers below 2^24, so every sum is exact: the old values are one chain, each the one before plus its add)
        chain = sorted((old[n], n % 7 + 1) for n in range(invocations) if (n * 5 >> 2) % 5 == w)
        total = 0
        for before, add in chain:
            if before != total:
                raise SystemExit("FAIL: word %d: an add saw %r where %r stood" % (w, before, total))
            total += add
        if words[w] != total:
            raise SystemExit("FAIL: word %d is %r, not %r" % (w, words[w], total))
    return r.stdout.strip()


def check(name, ops, serialized):
    funcs, entry = functions(ops)
    caps = {operands[0] for op, operands in ops if op == OP_CAPABILITY}
    count = {op: sum(o == op for o, _ in ops) for op in GROUP_OPS + (OP_ATOMIC_COMPARE_EXCHANGE,)}
    if count[OP_ATOMIC_COMPARE_EXCHANGE] != 1:
        raise SystemExit("FAIL: %s: %d compare-exchanges (want the loop's one)" % (name, count[OP_ATOMIC_COMPARE_EXCHANGE]))
    loop = [f for f, body in funcs.items() if any(op == OP_ATOMIC_COMPARE_EXCHANGE for op, _ in body["ops"])][0]
    if serialized:
        if count[OP_ELECT] != 1 or count[OP_BROADCAST_FIRST] or count[OP_GROUP_FADD] or CAP_GROUP_NON_UNIFORM not in caps:
            raise SystemExit("FAIL: %s: expected subgroup election without a reduction" % name)
        wrappers = [f for f, body in funcs.items() if any(op == OP_ELECT for op, _ in body["ops"])]
        if len(wrappers) != 1 or funcs[entry]["calls"] != wrappers or funcs[wrappers[0]]["calls"] != [loop]:
            raise SystemExit("FAIL: %s: CAS loop is not reached through subgroup admission" % name)
        body = funcs[wrappers[0]]["ops"]
        params = [args[1] for op, args in body if op == 55]
        calls = [args for op, args in body if op == OP_FUNCTION_CALL]
        elect = [args[1] for op, args in body if op == OP_ELECT][0]
        branches = [args for op, args in body if op == 250 and args[0] == elect]
        if len(params) != 3 or len(calls) != 1 or calls[0][3:] != params or len(branches) != 2 or not any(op == 246 for op, _ in body):
            raise SystemExit("FAIL: %s: election must guard the CAS and loop exit, forwarding each operand" % name)
        label = None
        call_label = None
        for op, args in body:
            if op == 248:
                label = args[0]
            if op == OP_FUNCTION_CALL:
                call_label = label
        if branches[0][1] != call_label or branches[0][2] == call_label:
            raise SystemExit("FAIL: %s: CAS is not restricted to the elected invocation" % name)
        return "one CAS caller at a time per subgroup"
    if any(count[op] for op in GROUP_OPS) or caps & {CAP_GROUP_NON_UNIFORM, CAP_ARITHMETIC, CAP_BALLOT}:
        raise SystemExit("FAIL: %s: subgroup operations where the add must be the plain loop" % name)
    if funcs[entry]["calls"] != [loop] or any(op in (249, 250, 251) for op, _ in funcs[entry]["ops"]):
        raise SystemExit("FAIL: %s: the entry point does not call the loop unconditionally" % name)
    calls = [args for op, args in funcs[entry]["ops"] if op == OP_FUNCTION_CALL]
    # OpConstant operands are result type, result id, literal bits. The original 1.0 operand
    # must reach the loop directly, without a reduction or any other transformation.
    one = {args[1] for op, args in ops if op == 43 and len(args) == 3 and args[2] == 0x3f800000}
    if len(calls) != 1 or len(calls[0]) != 6 or calls[0][4] not in one:
        raise SystemExit("FAIL: %s: the original operand does not reach the CAS loop" % name)
    return "the plain loop"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--spirv-val", default=None)
    args = parser.parse_args()
    context = (SPIRV / "spirv_emit_context.cpp").read_text(encoding="utf-8")
    atomic = (SPIRV / "emit_spirv_atomic.cpp").read_text(encoding="utf-8")
    # (the CAS helpers, CasFunction to the descriptors' names, in the source's order; on main without SubgroupCasLoop)
    cas = between(context, "Id CasFunction(EmitContext& ctx, Operation operation, Id value_type)",
                  "template <typename Desc>\nstd::string NameOf", "spirv_emit_context.cpp")
    storage = cut(context, "void EmitContext::DefineStorageBuffers(", "spirv_emit_context.cpp")
    decide = storage[storage.index("    native_f32_add = "):storage.index("if (info.storage_buffers_descriptors.empty())")]
    adds = between(storage, "    if (info.uses_atomic_f32_add && !native_f32_add) {", "    if (info.uses_atomic_f16x2_add) {",
                   "DefineStorageBuffers")
    emit = cut(atomic, "Id EmitStorageAtomicAddF32(EmitContext& ctx", "emit_spirv_atomic.cpp")
    helpers = "\n".join(cut(atomic, marker, "emit_spirv_atomic.cpp") for marker in (
        "Id StorageIndex(EmitContext& ctx", "Id StoragePointer(EmitContext& ctx", "std::pair<Id, Id> AtomicArgs(EmitContext& ctx"))
    helpers = "namespace Shader::Backend::SPIRV {\n" + helpers + "\n" + emit + "\n}\n"
    # (main did not pass the instruction to the add emitter)
    takes_inst = "IR::Inst* inst" in emit[:emit.index("{")]
    fixture = (FIXTURE.replace("@@CAS@@", "namespace {\n" + cas + "\n}\n").replace("@@DECIDE@@", decide)
               .replace("@@ADDS@@", adds).replace("@@ATOMIC@@", helpers)
               .replace("@@INST@@", "&add, " if takes_inst else ""))
    sirit = VK / "sirit"
    with tempfile.TemporaryDirectory(prefix="float-add-subgroup-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        flags = []
        if os.name == "nt" and "clang" in Path(args.cxx).name.lower():
            # (the targets the builder gives clang, builder/crates/build-compile/src/toolchain.rs: llvm-mingw's when
            # LONGSHOT_MINGW names it, else the MSVC target)
            if os.environ.get("LONGSHOT_MINGW"):
                flags = ["--target=x86_64-w64-mingw32", "-fms-extensions", "-D_CRT_SECURE_NO_WARNINGS", "-fuse-ld=lld",
                         "-static"]
            else:
                flags = ["--target=x86_64-pc-windows-msvc", "-fms-extensions", "-D_CRT_SECURE_NO_WARNINGS"]
                here = str(Path(args.cxx).resolve().parent)
                link = shutil.which("lld-link", path=here) or shutil.which("lld-link")
                if not link:
                    lld = shutil.which("lld", path=here) or shutil.which("lld")
                    if lld:
                        link = str(tmp / "lld-link.exe")
                        shutil.copyfile(lld, link)
                if link:
                    flags += ["-fuse-ld=lld", "-B" + str(Path(link).parent), "-Wl,/nodefaultlib:oldnames"]
        r = subprocess.run([args.cxx, *flags, "-std=c++20", "-O1", "-I" + str(sirit / "include"), "-I" + str(sirit / "src"),
                            "-I" + str(args.headers), "-I" + str(VK / "eden"), "-I" + str(VK / "compat"), str(cpp),
                            *map(str, sorted((sirit / "src").rglob("*.cpp"))), "-o", str(exe)],
                           capture_output=True, text=True, timeout=600)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture did not build")
        # (name, stage, subgroup support, result read, mesh fallback)
        for name, stage, subgroup, read, mesh in (("RED", "compute", "1", "0", "0"),
                                                  ("ATOM", "compute", "1", "1", "0"),
                                                  ("RED, no subgroup", "compute", "0", "0", "0"),
                                                  ("RED in a fragment stage", "fragment", "1", "0", "0"),
                                                  ("RED mesh fallback", "compute", "1", "0", "1")):
            spv = tmp / ("%s.spv" % "".join(c if c.isalnum() else "_" for c in name))
            r = subprocess.run([str(exe), str(spv), stage, subgroup, read, mesh], capture_output=True, text=True, timeout=30)
            if r.returncode:
                print(r.stdout + r.stderr)
                raise SystemExit("FAIL: %s: the fixture stopped" % name)
            data = spv.read_bytes()
            ops = list(instructions(list(struct.unpack("<%dI" % (len(data) // 4), data))))
            what = check(name, ops, stage == "compute" and subgroup == "1" and mesh == "0")
            validator = args.spirv_val or shutil.which("spirv-val")
            if validator:
                r = subprocess.run([validator, "--target-env", "vulkan1.3", str(spv)], capture_output=True, text=True,
                                   timeout=60)
                if r.returncode:
                    print(r.stdout + r.stderr)
                    raise SystemExit("FAIL: %s: spirv-val" % name)
            print("%s: %s, %s" % (name, what, "spirv-val ok" if validator else "spirv-val unavailable"))
        for name, combine, to_run in (("the subgroup's sum", "1", "0"), ("the subgroup's sum, run", "1", "1"),
                                      ("one caller at a time, run", "0", "1")):
            spv = tmp / ("%s.spv" % "".join(c if c.isalnum() else "_" for c in name))
            r = subprocess.run([str(exe), str(spv), "compute", "1", "1", "0", combine, to_run], capture_output=True, text=True,
                               timeout=30)
            if r.returncode:
                print(r.stdout + r.stderr)
                raise SystemExit("FAIL: %s: the fixture stopped" % name)
            data = spv.read_bytes()
            ops = list(instructions(list(struct.unpack("<%dI" % (len(data) // 4), data))))
            what = check_combined(name, ops) if combine == "1" else "as before"
            validator = args.spirv_val or shutil.which("spirv-val")
            if validator:
                r = subprocess.run([validator, "--target-env", "vulkan1.3", str(spv)], capture_output=True, text=True, timeout=60)
                if r.returncode:
                    print(r.stdout + r.stderr)
                    raise SystemExit("FAIL: %s: spirv-val" % name)
            if to_run == "1":
                ran = run_module(tmp, args.cxx, spv, 64 * 64)
                what += ", every sum and old value right (%s)" % ran if ran else ", not run: no Vulkan here"
            print("%s: %s" % (name, what))
    print("PASS: subgroup admission preserves each operand and reduces CAS contention")


if __name__ == "__main__":
    main()
