// (longshot) Every guest operation on a byte or a half, translated for a device with 8 and 16-bit integers and for one
// without them, the Xbox's: the second module may hold no 8 or 16-bit type and ask for none of their capabilities. A DXIL
// shader with one is flagged "native 16-bit operations", and the console refuses every pipeline with it (a title screen
// without its text, compute passes left out). spirv-val checks the modules afterwards. Built by tests/narrow_types.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <spirv/unified1/spirv.hpp>
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/object_pool.h"

using namespace Shader;
using IR::Opcode;

struct TestEnvironment final : Environment {
    TestEnvironment() { stage = Stage::Compute; }
    u64 ReadInstruction(u32) override { return 0; }
    u32 ReadCbufValue(u32, u32) override { return 0; }
    TextureType ReadTextureType(u32) override { return TextureType::Color2D; }
    TexturePixelFormat ReadTexturePixelFormat(u32) override { return TexturePixelFormat::R8_UNORM; }
    bool IsTexturePixelFormatInteger(u32) override { return false; }
    u32 ReadViewportTransformState() override { return 0; }
    u32 TextureBoundBuffer() const override { return 0; }
    u32 LocalMemorySize() const override { return 0; }
    u32 SharedMemorySize() const override { return 64; }
    std::array<u32, 3> WorkgroupSize() const override { return {1, 1, 1}; }
    bool HasHLEMacroState() const override { return false; }
    std::optional<ReplaceConstant> GetReplaceConstBuffer(u32, u32) override { return std::nullopt; }
    void Dump(u64, u64) override {}
};

struct Case {
    const char* name;
    Opcode op;
    enum { kCbuf, kLoad, kStore, kSharedLoad, kSharedStore, kSelect16, kToInt16, kFromInt } kind;
};

static std::vector<u32> emit(const Case& c, bool narrow) {
    ObjectPool<IR::Inst> inst_pool;
    IR::Block block{inst_pool};
    IR::Program program;
    program.stage = Stage::Compute;
    program.workgroup_size = {1, 1, 1};
    program.shared_memory_size = 64;
    program.blocks.push_back(&block);
    program.post_order_blocks.push_back(&block);
    IR::AbstractSyntaxNode node{};
    node.type = IR::AbstractSyntaxNode::Type::Block;
    node.data.block = &block;
    program.syntax_list.push_back(node);
    node = {};
    node.type = IR::AbstractSyntaxNode::Type::Return;
    program.syntax_list.push_back(node);

    IR::IREmitter ir{block};
    const auto add = [&](Opcode op, std::initializer_list<IR::Value> args) {
        block.AppendNewInst(op, args);
        return IR::Value{&block.back()};
    };
    // (an offset that is not known: a byte or a half anywhere in its word)
    const IR::U32 offset{add(Opcode::LoadStorage32, {ir.Imm32(0), ir.Imm32(0)})};
    IR::Value result = offset;
    switch (c.kind) {
    case Case::kCbuf: result = add(c.op, {ir.Imm32(0), offset}); break;
    case Case::kLoad: result = add(c.op, {ir.Imm32(0), offset}); break;
    case Case::kStore: add(c.op, {ir.Imm32(0), offset, offset}); break;
    case Case::kSharedLoad: result = add(c.op, {offset}); break;
    case Case::kSharedStore: add(c.op, {offset, offset}); break;
    case Case::kSelect16: {
        const IR::Value a = add(Opcode::ConvertU16U32, {offset}), b = add(Opcode::ConvertU16U32, {ir.IAdd(offset, ir.Imm32(1))});
        result = add(Opcode::ConvertU32U16, {add(c.op, {ir.IEqual(offset, ir.Imm32(3)), a, b})});
        break;
    }
    case Case::kToInt16: result = add(c.op, {add(Opcode::BitCastF32U32, {offset})}); break;
    case Case::kFromInt: result = add(Opcode::BitCastU32F32, {add(c.op, {offset})}); break;
    }
    add(Opcode::WriteStorage32, {ir.Imm32(0), ir.Imm32(16), result});
    ir.Epilogue();

    TestEnvironment env;
    Optimization::CollectShaderInfoPass(env, program);
    program.info.storage_buffers_descriptors.push_back({0, 0, 1, true});

    Profile profile{};
    profile.supported_spirv = 0x00010600;
    profile.unified_descriptor_binding = true;
    profile.support_descriptor_aliasing = true;
    profile.support_int64 = true;
    profile.min_ssbo_alignment = 16;
    profile.support_int8 = profile.support_int16 = narrow;
    profile.support_uniform_and_storage_buffer_8bit = profile.support_storage_buffer_8bit = narrow;
    profile.support_uniform_and_storage_buffer_16bit = profile.support_storage_buffer_16bit = narrow;
    return Backend::SPIRV::EmitSPIRV(profile, program);
}

/// How many 8 and 16-bit types the module makes and capabilities for them it asks for
static int narrow_uses(const std::vector<u32>& words) {
    int n = 0;
    for (size_t at = 5; at < words.size();) {
        const u32 count = words[at] >> 16, op = words[at] & 0xffff;
        if (!count) break;
        if ((op == spv::OpTypeInt || op == spv::OpTypeFloat) && words[at + 2] < 32) n++;
        if (op == spv::OpCapability) switch (words[at + 1]) {
            case spv::CapabilityInt8: case spv::CapabilityInt16: case spv::CapabilityFloat16:
            case spv::CapabilityStorageBuffer8BitAccess: case spv::CapabilityUniformAndStorageBuffer8BitAccess:
            case spv::CapabilityStorageBuffer16BitAccess: case spv::CapabilityUniformAndStorageBuffer16BitAccess:
                n++;
            }
        at += count;
    }
    return n;
}

int main(int argc, char** argv) {
    const std::filesystem::path out = argc > 1 ? argv[1] : "narrow-types-modules";
    std::filesystem::create_directories(out);
    static const Case cases[] = {
        {"cbuf_u8", Opcode::GetCbufU8, Case::kCbuf},          {"cbuf_s8", Opcode::GetCbufS8, Case::kCbuf},
        {"cbuf_u16", Opcode::GetCbufU16, Case::kCbuf},        {"cbuf_s16", Opcode::GetCbufS16, Case::kCbuf},
        {"load_u8", Opcode::LoadStorageU8, Case::kLoad},      {"load_s8", Opcode::LoadStorageS8, Case::kLoad},
        {"load_u16", Opcode::LoadStorageU16, Case::kLoad},    {"load_s16", Opcode::LoadStorageS16, Case::kLoad},
        {"store_u8", Opcode::WriteStorageU8, Case::kStore},   {"store_s8", Opcode::WriteStorageS8, Case::kStore},
        {"store_u16", Opcode::WriteStorageU16, Case::kStore}, {"store_s16", Opcode::WriteStorageS16, Case::kStore},
        {"shared_load_u8", Opcode::LoadSharedU8, Case::kSharedLoad},
        {"shared_load_s8", Opcode::LoadSharedS8, Case::kSharedLoad},
        {"shared_load_u16", Opcode::LoadSharedU16, Case::kSharedLoad},
        {"shared_load_s16", Opcode::LoadSharedS16, Case::kSharedLoad},
        {"shared_store_u8", Opcode::WriteSharedU8, Case::kSharedStore},
        {"shared_store_u16", Opcode::WriteSharedU16, Case::kSharedStore},
        {"select_u16", Opcode::SelectU16, Case::kSelect16},
        {"f32_to_u16", Opcode::ConvertU16F32, Case::kToInt16}, {"f32_to_s16", Opcode::ConvertS16F32, Case::kToInt16},
        {"u8_to_f32", Opcode::ConvertF32U8, Case::kFromInt},  {"s8_to_f32", Opcode::ConvertF32S8, Case::kFromInt},
        {"u16_to_f32", Opcode::ConvertF32U16, Case::kFromInt}, {"s16_to_f32", Opcode::ConvertF32S16, Case::kFromInt},
    };
    int bad = 0, seen = 0;
    for (const Case& c : cases) {
        for (const bool narrow : {true, false}) {
            const std::vector<u32> words = emit(c, narrow);
            std::ofstream f(out / (std::string(c.name) + (narrow ? "_native" : "_words") + ".spv"), std::ios::binary);
            f.write((const char*)words.data(), (std::streamsize)(words.size() * 4));
            const int n = narrow_uses(words);
            if (narrow) seen += n != 0;
            else if (n) bad++, std::printf("FAIL: %s: %d uses of 8 and 16-bit types on a device without them\n", c.name, n);
        }
    }
    if (!seen) bad++, std::printf("FAIL: no module uses a narrow type where it may: the check sees none\n");
    if (bad) return 1;
    std::printf("narrow types: ok, %zu operations\n", std::size(cases));
}
