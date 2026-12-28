// (longshot) A word's two half floats as floats, for the SPIR-V back end's emitters: UnpackHalf2x16, or with 32-bit integers on
// a device without 16-bit ones (the Xbox's Direct3D). Mesa makes UnpackHalf2x16 a native 16-bit operation in the DXIL, and that
// device refuses each pipeline whose shaders have one: the scene's lit surfaces were left out
// (https://github.com/yeetbot159/yeetshot/issues/21)
#pragma once

#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/profile.h"

namespace Shader::Backend::SPIRV {

inline Id UnpackHalfPair(EmitContext& ctx, Id word) {
    if (ctx.profile.support_int16) {
        return ctx.OpUnpackHalf2x16(ctx.F32[2], word);
    }
    const auto one{[&](Id half) {   // (the half in bits 0 to 15, whatever is above them)
        const Id size{ctx.OpBitwiseAnd(ctx.U32[1], half, ctx.Const(0x7fffu))};
        const Id sign{ctx.OpShiftLeftLogical(ctx.U32[1], ctx.OpBitwiseAnd(ctx.U32[1], half, ctx.Const(0x8000u)), ctx.Const(16u))};
        const Id moved{ctx.OpShiftLeftLogical(ctx.U32[1], size, ctx.Const(13u))};
        // the exponent from its bias of 15 to one of 127; an infinity's or a NaN's to 255
        const Id normal{ctx.OpIAdd(ctx.U32[1], moved, ctx.Const(0x38000000u))};
        const Id endless{ctx.OpIAdd(ctx.U32[1], moved, ctx.Const(0x70000000u))};
        // below 2^-14: a count of 2^-24ths (each is a normal float)
        const Id tiny{ctx.OpBitcast(ctx.U32[1], ctx.OpFMul(ctx.F32[1], ctx.OpConvertUToF(ctx.F32[1], size),
                                                            ctx.Const(0x1p-24f)))};
        const Id large{ctx.OpSelect(ctx.U32[1], ctx.OpUGreaterThanEqual(ctx.U1, size, ctx.Const(0x7c00u)), endless, normal)};
        const Id value{ctx.OpSelect(ctx.U32[1], ctx.OpULessThan(ctx.U1, size, ctx.Const(0x400u)), tiny, large)};
        return ctx.OpBitcast(ctx.F32[1], ctx.OpBitwiseOr(ctx.U32[1], value, sign));
    }};
    const Id low{one(word)};
    return ctx.OpCompositeConstruct(ctx.F32[2], low, one(ctx.OpShiftRightLogical(ctx.U32[1], word, ctx.Const(16u))));
}

}  // namespace Shader::Backend::SPIRV
