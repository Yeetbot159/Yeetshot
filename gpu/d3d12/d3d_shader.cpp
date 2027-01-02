// (longshot) The Direct3D 12 back end's shaders (docs/d3d12.md, section 3): a bound NVN2 program read from guest memory and
// lowered to Maxwell as gpu/vk/vk_shader.cpp does it, translated by Eden's recompiler to SPIR-V with the D3D12 profile, its
// descriptors given registers that do not overlap (d3d_shader.h), then to DXIL by Mesa's spirv_to_dxil, loaded at run time, with
// the BYPASS hash in place of a signature (section 3.5: the OS's runtime takes it).
//
// What is the Vulkan back end's here, simplified for M2: the program reading and lowering, the environment the translator asks,
// the texture answers that make a program's variants. Mesh programs (NVN2's task and mesh stages) take Eden's compute fallback,
// as the Vulkan back end on a GPU without mesh shaders (translate_mesh_into). What translation makes is kept between runs
// (d3d_progcache.cpp, good for translator_stamp below).
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/mma_layout.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/exception.h"
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/program_address_map.h"
#include "shader_recompiler/frontend/ampere/program_capture.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/ir_opt/fragment_output_guard.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/program_header.h"

#include "d3d_shader.h"
#include "d3d_handle_table.h"   // stamp:
#include "d3d_dxil_hash.h"
#include "d3d_pointer_table.h"
#include "d3d_retry.h"
#include "d3d_file_id.h"   // stamp:
#include "d3d_ir_waiting.h"   // stamp:

#include "spirv_to_dxil.h"   // (third_party/mesa-spirv-to-dxil: the DLL's interface)
#include "d3d_stall.h"
#include "d3d_fragment_wrap.h"   // (longshot: the fragment-to-compute wrapper for the compute rasteriser)

// (collect_shader_info_pass.cpp: NVN2 compute's storage buffer table for the program translated on this thread, and where its c0
// layout ends; declared by hand as gpu/vk/vk_shader.cpp does, so no Eden header changes)
namespace Shader::Optimization {
extern thread_local uint32_t g_nvn2_compute_ssbo_base;
extern thread_local uint32_t g_nvn2_compute_ssbo_count;
extern thread_local uint32_t g_nvn2_compute_layout_end;
}  // namespace Shader::Optimization

namespace d3d {
namespace {

constexpr uint32_t kControlMagic = 0x98761234;
constexpr uint32_t kControlSize = 0xd8;
constexpr uint32_t kAmpereHeader = 128;

uint64_t hash_bytes(const void* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

// ---------------------------------------------------------------- the game's programs (gpu/vk/vk_shader.cpp's Code)

/// A stage's package, read from guest memory and lowered to Maxwell
struct Code {
    int stage = -1;   // NVN stage: 0 vertex, 1 fragment, 5 compute, 6 task, 7 mesh
    uint64_t key = 0;
    std::vector<uint64_t> code;   // header (0x50 bytes, zeros for compute), Maxwell instructions, native address map
    std::vector<uint8_t> c1;
    uint32_t local[3]{};
    uint32_t shared_memory = 0, local_memory = 0;   // (compute: the control section's +0x64, +0x68)
    uint32_t texture_bound = ~0u;
    // (task / mesh: control section +0x58 threads 15:0, payload bytes 31:16; +0x60 max primitives 15:0, max vertices 31:16; +0x5f
    // the output topology, 1 points, 3 triangles)
    uint32_t mesh_threads = 0, payload_bytes = 0, max_vertices = 0, max_primitives = 0, topology = 0;
    bool header_only = false;   // (a graphics header and no code: NVN2's per-primitive output map of a mesh program)
    uint8_t sph[sizeof(Shader::ProgramHeader)]{};
    bool ok = false;
    std::string why;
};

bool control_end(const uint8_t* ctl, uint32_t* end_out) {
    uint32_t magic, len, c1o, end;
    uint16_t st;
    std::memcpy(&magic, ctl, 4);
    std::memcpy(&len, ctl + 0x38, 4);
    std::memcpy(&c1o, ctl + 0x40, 4);
    std::memcpy(&end, ctl + 0x44, 4);
    std::memcpy(&st, ctl + 0x56, 2);
    if (magic != kControlMagic || !len || end > (16u << 20) || c1o > end || len > end || st > 7) return false;
    return *end_out = end, true;
}

Code parse_code(const uint8_t* ctl, const std::vector<uint8_t>& area) {
    Code c;
    uint32_t len, c1o;
    uint16_t st;
    std::memcpy(&len, ctl + 0x38, 4);
    std::memcpy(&c1o, ctl + 0x40, 4);
    std::memcpy(&st, ctl + 0x56, 2);
    c.key = hash_bytes(area.data(), area.size(), hash_bytes(ctl, kControlSize));
    c.stage = st;
    if (st == 6 || st == 7) {
        uint32_t w58, w60;
        std::memcpy(&w58, ctl + 0x58, 4), std::memcpy(&w60, ctl + 0x60, 4);
        c.mesh_threads = w58 & 0xFFFF, c.payload_bytes = w58 >> 16;
        c.max_primitives = w60 & 0xFFFF, c.max_vertices = w60 >> 16;
        c.topology = ctl[0x5f];
    }
    const bool graphics = st != 5;
    const uint32_t hdr = graphics ? kAmpereHeader : 0;
    if (graphics) std::memcpy(c.sph, area.data(), std::min<size_t>(sizeof c.sph, area.size()));
    if (graphics && len <= hdr + 16) {   // (a header alone)
        c.header_only = true;
        c.ok = true;
        return c;
    }
    using Shader::Ampere::Instruction;
    std::vector<Instruction> native;
    Shader::Ampere::ProgramCaptureState capture;
    uint32_t outside = ~0u;   // (the word the capture read as a branch out of every program: the program ends before it)
    for (uint32_t i = 0; hdr + (i + 1) * sizeof(Instruction) <= len; i++) {
        Instruction& insn = native.emplace_back();
        std::memcpy(&insn, area.data() + hdr + i * sizeof(Instruction), sizeof insn);
        const auto r = capture.Observe(insn, i);
        if (r == Shader::Ampere::ProgramCaptureState::Result::InvalidTarget) {
            native.pop_back();
            outside = i;
            break;
        }
        if (r == Shader::Ampere::ProgramCaptureState::Result::Complete) break;
    }
    Shader::Ampere::native_matrix_multiply = false;   // (no cooperative matrices here: the exact expansion)
    const auto lowered = Shader::Ampere::LowerToMaxwell(native);
    if (!lowered) {
        char why[256];
        snprintf(why, sizeof why, "does not lower at +%#x: %s%s", lowered.error_offset, std::string(lowered.error).c_str(),
                 outside != ~0u ? " (and a branch leaves the program)" : "");
        c.why = why;
        return c;
    }
    c.texture_bound = lowered.required_texture_buffer;
    c.code.assign(sizeof(Shader::ProgramHeader) / 8, 0);
    if (graphics) std::memcpy(c.code.data(), area.data(), sizeof(Shader::ProgramHeader));
    for (const uint64_t instruction : lowered.instructions) {
        if (c.code.size() * 8 % 32 == 0) c.code.push_back(0);   // (the Maxwell scheduling word)
        c.code.push_back(instruction);
    }
    c.code.push_back(0);
    Shader::Ampere::AppendNativeAddressMap(c.code, lowered.source_instruction_offsets);
    c.c1.assign(area.begin() + c1o, area.end());
    if (!graphics) {
        std::memcpy(c.local, ctl + 0x58, 12);
        std::memcpy(&c.shared_memory, ctl + 0x64, 4);
        std::memcpy(&c.local_memory, ctl + 0x68, 4);
        uint32_t warp_local = 0;   // (+0x50: the same times 32; a size that does not match it is not trusted)
        std::memcpy(&warp_local, ctl + 0x50, 4);
        if (c.local_memory && (uint64_t{c.local_memory} * 32 != warp_local || c.local_memory > (64u << 10))) c.local_memory = 0;
    }
    c.ok = true;
    return c;
}

Code read_code(const nvn_stage_data& sd) {
    uint8_t ctl[kControlSize];
    uint32_t end = 0;
    if (!sd.control || !sd.data || !host->gpu_read(sd.control, ctl, sizeof ctl) || !control_end(ctl, &end)) return Code{};
    std::vector<uint8_t> area(end);
    if (!host->gpu_read(sd.data, area.data(), end)) return Code{};
    return parse_code(ctl, area);
}

const Shader::ProgramHeader& header_of(const Code& c) { return *reinterpret_cast<const Shader::ProgramHeader*>(c.sph); }

// ---------------------------------------------------------------- what the translator asks of the bound state

/// (gpu/vk/vk_shader.cpp handle_is_integer: the formats sampled as integers, a stencil view's among them)
bool format_is_integer(int nvn_format) {
    switch (nvn_format) {
    case NVN_FORMAT_R8UI: case NVN_FORMAT_R8I: case NVN_FORMAT_RG8UI: case NVN_FORMAT_RG8I: case NVN_FORMAT_RGBA8UI:
    case NVN_FORMAT_RGBA8I: case NVN_FORMAT_RGBX8UI: case NVN_FORMAT_RGBX8I: case NVN_FORMAT_R16UI: case NVN_FORMAT_R16I:
    case NVN_FORMAT_RG16UI: case NVN_FORMAT_RG16I: case NVN_FORMAT_RGBA16UI: case NVN_FORMAT_RGBA16I: case NVN_FORMAT_RGBX16UI:
    case NVN_FORMAT_RGBX16I: case NVN_FORMAT_R32UI: case NVN_FORMAT_R32I: case NVN_FORMAT_RG32UI: case NVN_FORMAT_RG32I:
    case NVN_FORMAT_RGBA32UI: case NVN_FORMAT_RGBA32I: case NVN_FORMAT_RGBX32UI: case NVN_FORMAT_RGBX32I:
    case NVN_FORMAT_RGB10A2UI: case NVN_FORMAT_STENCIL8:
        return true;
    default:
        return false;
    }
}
Shader::TextureType handle_texture_type(uint32_t handle) {
    nvn_tex t;
    nvn_view v;
    bool has_view = false;
    if (!handle || !texture_of((int)(handle & 0xFFFFF), &t, &v, &has_view)) return Shader::TextureType::Color2D;
    return texture_type_of(has_view && v.set_target ? v.target : t.d.target);
}
bool handle_is_integer(uint32_t handle) {
    nvn_tex t;
    nvn_view v;
    bool has_view = false;
    if (!handle || !texture_of((int)(handle & 0xFFFFF), &t, &v, &has_view)) return false;
    return format_is_integer(has_view && v.set_format ? v.format : t.d.format);
}
std::atomic<int64_t> st_answers_memo{0}, st_answers_asked{0};   // (RX_D3D12_MEMOS & 2: rings_line's window, memo_counts)
uint8_t texture_answer(uint32_t handle) {
    if (!handle) return 0xFF;
    const auto answer = [handle] {
        return (uint8_t)((uint8_t)handle_texture_type(handle) | (handle_is_integer(handle) ? 0x80 : 0));
    };
    if (!(memos_now.load(std::memory_order_relaxed) & 2) || lookups_locked()) return answer();
    // (RX_D3D12_MEMOS & 2) A thread's answers by texture id while the id's registration stays (texture_version): the answer is
    // its registration's (its target and format, or its view's), which texture_of copied out twice for each
    struct Seen {
        int id = -1;
        uint32_t version = 0;
        uint8_t answer = 0;
    };
    constexpr int kSeen = 4096;   // (direct-mapped by id)
    thread_local std::unique_ptr<Seen[]> seen;
    if (!seen) seen.reset(new Seen[kSeen]);
    const int id = (int)(handle & 0xFFFFF);
    const uint32_t version = texture_version(id);   // (read first: a registration after it makes the next look a miss)
    Seen& e = seen[id & (kSeen - 1)];
    st_answers_asked.fetch_add(1, std::memory_order_relaxed);
    if (e.id == id && e.version == version) {
        st_answers_memo.fetch_add(1, std::memory_order_relaxed);
        return e.answer;
    }
    e.id = id, e.version = version, e.answer = answer();
    return e.answer;
}

// (prepare_program's thread, while it translates a program of the shader list: nothing is bound, so what the state answers is
// answered as play would answer it, or the program is left to play)
thread_local bool blank_state = false;
thread_local int pointer_questions = 0;   // (asked whether a word holds a storage buffer's address, which only play answers)

class Env final : public Shader::Environment {
public:
    Env(const State& state, const Code& c, Shader::Stage st) : s{state}, nvn{c} {
        stage = st;
        start_address = st == Shader::Stage::Compute ? static_cast<u32>(sizeof(Shader::ProgramHeader)) : 0;
        if (st != Shader::Stage::Compute) {
            std::memcpy(&sph, reinterpret_cast<const uint8_t*>(nvn.code.data()), sizeof sph);
            local_memory = static_cast<uint32_t>(sph.LocalMemorySize()) + sph.common3.shader_local_memory_crs_size;
        } else {
            local_memory = nvn.local_memory;
        }
        is_proprietary_driver = true;
    }
    u64 ReadInstruction(u32 address) override { return address / 8 < nvn.code.size() ? nvn.code[address / 8] : 0; }
    u32 TranslateProgramAddress(u32 address) const override {
        if (const auto t = Shader::Ampere::NativeProgramAddress(nvn.code, address)) return *t;
        throw Shader::RuntimeError("indirect branch to native address {:#x}, not in the program", address);
    }
    u32 ReadCbufValue(u32 index, u32 offset) override {
        if (index == 1) {
            uint32_t v = 0;
            if ((size_t)offset + 4 <= nvn.c1.size()) std::memcpy(&v, nvn.c1.data() + offset, 4);
            return v;
        }
        if (index == 0 || index == 2) return driver_bank_word(s, (int)index, nvn.stage, offset);
        if (index >= 3 && index < 3 + 16) {
            const nvn_p_bind_buf& u = s.ubo[nvn.stage][index - 3];
            uint32_t v = 0;
            if (u.addr && (uint64_t)offset + 4 <= (uint64_t)u.size) host->gpu_read(u.addr + offset, &v, 4);
            return v;
        }
        return 0;
    }
    Shader::TextureType ReadTextureType(u32 handle) override {
        questions++;
        return handle_texture_type(handle);
    }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override { return Shader::TexturePixelFormat{}; }
    bool IsTexturePixelFormatInteger(u32 handle) override {
        questions++;
        return handle_is_integer(handle);
    }
    u32 ReadViewportTransformState() override { return 1; }
    u32 TextureBoundBuffer() const override {
        if (nvn.texture_bound != ~0u) return nvn.texture_bound;
        return stage == Shader::Stage::Compute ? 0 : 2;   // (NVN2 compute: handles in c0)
    }
    u32 LocalMemorySize() const override { return local_memory; }
    u32 SharedMemorySize() const override { return nvn.shared_memory; }
    std::array<u32, 3> WorkgroupSize() const override {
        return {std::max(1u, nvn.local[0]), std::max(1u, nvn.local[1]), std::max(1u, nvn.local[2])};
    }
    // (the draw's base vertex, base instance and draw index, which NVN's draw macros put in c0 at 0x640.. of the vertex stage)
    bool HasHLEMacroState() const override { return stage == Shader::Stage::VertexA || stage == Shader::Stage::VertexB; }
    bool HasNativeInstructions() const override { return true; }
    bool IsNativeProgram() const override { return true; }
    bool IsCbufStorageBufferPointer(u32 index, u32 offset) override {
        if (index == 1) return false;
        // (prepare_program: a compute stage's c0 buffer tables hold buffers' addresses in play, where its layout says, as the
        // Vulkan back end's seed answers them; any other word only a draw's state answers: the program is left to play)
        if (blank_state) {
            if (stage == Shader::Stage::Compute && index == 0 && cs_assumed_buffer_word(offset)) return true;
            pointer_questions++;
            return false;
        }
        const uint64_t key = (uint64_t)index << 32 | offset;
        if (const auto it = pointer_answers.find(key); it != pointer_answers.end()) return it->second;
        const uint64_t v = ReadCbufValue(index, offset) | (uint64_t)ReadCbufValue(index, offset + 4) << 32;
        const bool pointer = v && !(v & 3) && host->gpu_guest(v) && pool_end(v) > v;
        pointer_answers.emplace(key, pointer);
        return pointer;
    }
    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32 bank, u32 offset) override {
        if (bank != 0 || !HasHLEMacroState()) return std::nullopt;
        switch (offset) {
        case 0x640: return Shader::ReplaceConstant::BaseVertex;
        case 0x644: return Shader::ReplaceConstant::BaseInstance;
        case 0x648: return Shader::ReplaceConstant::DrawID;
        default: return std::nullopt;
        }
    }
    void Dump(u64, u64) override {}
    /// A task or mesh program's SET_MESH_SHADER_A / B and SET_MESH_INIT_SHADER, and (mesh) the header-only stage whose output map
    /// lists its per-primitive outputs (gpu/vk/vk_shader.cpp's)
    void set_mesh(const std::array<u32, 3>& registers, const uint8_t* primitive_sph) {
        mesh_registers = registers;
        if (primitive_sph) std::memcpy(&mesh_primitive_header, primitive_sph, sizeof mesh_primitive_header);
    }
    int questions = 0;

private:
    const State& s;
    const Code& nvn;
    uint32_t local_memory = 0;
    std::unordered_map<uint64_t, bool> pointer_answers;
};

// ---------------------------------------------------------------- the D3D12 profile

/// Whether a compute stage sums its subgroup's float adds to one storage buffer word before one invocation's compare-exchange
/// loop adds them (profile.combine_f32_adds, Eden's CombinedF32Add; tests/test_float_add_subgroup.py): unset, yes;
/// RX_D3D12_NO_WAVE_FADD=1 runs a loop for each invocation, as before. In translator_stamp
bool wave_fadd() {
    static const bool on = !env_on("RX_D3D12_NO_WAVE_FADD");
    return on;
}

/// Whether a compute stage whose float adds to storage buffers discard their results, and which returns inside no loop, adds
/// each workgroup's sum to a word once (profile.group_f32_adds, Eden's GroupF32Adds, which this tree's translator does not
/// have: the subgroup's sums alone): with wave_fadd, unless RX_D3D12_NO_GROUP_FADD=1. In translator_stamp
bool group_fadd() {
    static const bool on = wave_fadd() && !env_on("RX_D3D12_NO_GROUP_FADD");
    return on;
}

const Shader::Profile& profile() {
    static const Shader::Profile p = [] {
        Shader::Profile q{};
        q.supported_spirv = 0x00010600;
        q.unified_descriptor_binding = true;
        q.support_descriptor_aliasing = true;
        q.support_int64 = true;
        // (a value of 8 or 16 bits makes Mesa flag the DXIL "native 16-bit operations", an 8-bit one too, as DXIL has none; a
        // device without them, the Xbox's, refuses each pipeline with it: E_INVALIDARG. There the bytes and halves are taken
        // out of 32-bit words and put back by a compare-exchange. tests/test_d3d12_narrow_types.py)
        q.support_int8 = q.support_int16 = dev.caps.fp16;
        q.support_uniform_and_storage_buffer_8bit = q.support_storage_buffer_8bit = dev.caps.fp16;
        q.support_uniform_and_storage_buffer_16bit = q.support_storage_buffer_16bit = dev.caps.fp16;
        q.support_vertex_instance_id = false;
        q.support_float_controls = true;
        q.support_separate_denorm_behavior = q.support_separate_rounding_mode = true;
        q.support_fp32_denorm_preserve = q.support_fp32_denorm_flush = true;
        q.support_fp16_signed_zero_nan_preserve = q.support_fp32_signed_zero_nan_preserve = true;
        q.support_vote = true;
        q.supported_subgroup_stages = 0x7FFFFFFF;
        q.support_viewport_index_layer_non_geometry = dev.caps.vp_rt_index_any;
        q.support_typeless_image_loads = true;
        q.support_demote_to_helper_invocation = true;
        q.support_int64_atomics = dev.caps.int64_atomics;
        q.support_float32_atomic_add = false;   // (DXIL has no float atomic add: Eden's compare-exchange loop)
        q.combine_f32_adds = wave_fadd();        // (one loop for a subgroup's adds to a word)
        q.group_f32_adds = group_fadd();         // (asked for, but not in this tree's translator: group_fadd)
        q.no_subgroup_f32_cas = dev.caps.wave_min < 32 && wave16_renderer_selected();
        q.support_derivative_control = true;
        q.support_native_ndc = false;   // (the vertex stage converts NVN's -1..1 depth: RuntimeInfo::convert_depth_mode)
        q.support_scaled_attributes = false;
        q.support_multi_viewport = true;
        q.support_sampled_image_array_nonuniform_indexing = true;
        q.support_storage_image_array_nonuniform_indexing = true;
        q.support_uniform_texel_buffer_array_nonuniform_indexing = true;
        q.support_storage_texel_buffer_array_nonuniform_indexing = true;
        // (the guest's warps are 32 lanes. An adapter whose wave range can go wider has the shader lowered as partitioned
        // guest warps (Eden's warp abstraction: WarpExtract, HostThreadId, the ballots), so both a fixed 32-lane wave and a
        // 32-to-64 range are correct; a range that can go narrower is refused at startup, d3d_draw.cpp)
        q.warp_size_potentially_larger_than_guest = dev.caps.wave_max > 32;
        q.max_subgroup_size = dev.caps.wave_max > 32 ? dev.caps.wave_max : 32;
        if (env_on("RX_D3D12_WARP32")) {   // (diagnostic only: compile the guest's 32-lane subgroups directly)
            q.warp_size_potentially_larger_than_guest = false;
            q.max_subgroup_size = 32;
        }
        q.lower_left_origin_mode = false;
        q.need_declared_frag_colors = false;
        q.has_broken_spirv_fragment_shuffle = false;
        // (D3D12 draws a point as a pixel, with no sprite coordinate: Mesa's spirv_to_dxil makes PointCoord a varying the vertex
        // stage never writes, and the pipeline does not link. Its reads are the pixel's centre)
        q.has_no_point_coord = true;
        // (gathers nudged by 1/512 of a texel on AMD's and Intel's GPUs, as the Vulkan back end's vendor fixes have it)
        q.need_gather_subpixel_offset = dev.vendor == 0x8086 || dev.vendor == 0x1002;
        q.min_ssbo_alignment = 16;   // (D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT)
        return q;
    }();
    return p;
}

Shader::HostTranslateInfo host_info() {
    Shader::HostTranslateInfo h{};
    h.support_handle_table_arrays = true;
    h.support_float64 = dev.caps.fp64;
    h.support_float16 = dev.caps.fp16;
    h.support_int64 = dev.caps.int64;
    h.needs_demote_reorder = false;
    h.support_snorm_render_buffer = true;
    h.support_viewport_index_layer = dev.caps.vp_rt_index_any;
    h.min_ssbo_alignment = 16;
    h.support_geometry_shader_passthrough = false;
    h.support_conditional_barrier = true;
    return h;
}

/// How many floats nearer a pixel shader reads its own depth (Eden's frag_z_nudge, docs/d3d12.md section 8.6): 1 on Intel's GPUs,
/// whose pixel shaders' SV_Position.z is at some pixels one float past the depth their depth test stored; 0 on the rest.
/// RX_D3D12_FRAGZ_NUDGE=<n> gives n on any GPU, 0 off
uint32_t frag_z_nudge_for(uint32_t vendor) {
    const char* e = getenv("RX_D3D12_FRAGZ_NUDGE");
    if (e && *e) return (uint32_t)strtoul(e, nullptr, 10);
    return vendor == 0x8086 ? 1u : 0u;
}

/// Whether mesh and task fallback stages move subgroup ballots, votes and shuffles into workgroup memory across
/// all 32 guest lanes (Shader::Backend::SPIRV::mesh_fallback_shared_warp, emit_spirv_warp.cpp): on when the GPU
/// may run waves other than 32 lanes (Intel's 8/16..32 and AMD's 32..64), because the driver can split a guest
/// 32-lane fallback warp. RX_D3D12_MESH_SHARED_WARP=0 / off disables, =1 / on forces it on.
bool mesh_shared_warp_wanted(uint32_t wave_min, uint32_t wave_max, const char* env) {
    if (env && *env)
        return strcmp(env, "0") != 0 && strcmp(env, "off") != 0 && strcmp(env, "false") != 0 && strcmp(env, "no") != 0;
    return wave_min != 32 || wave_max != 32;
}

void translator_init_impl() {
    static std::once_flag once;
    std::call_once(once, [] {
        // (as gpu/vk/vk_coopmat.cpp coopmat_init: colour outputs NaN-guarded on every card, positions invariant off NVIDIA's.
        // Out-of-bounds texel fetches are zero in D3D12 itself)
        const char* e = getenv("RX_VK_NAN_GUARD");
        Shader::Backend::SPIRV::frag_nan_guard = !e || atoi(e) != 0;
        Shader::Backend::SPIRV::position_invariant = dev.vendor != 0x10DE;
        Shader::Backend::SPIRV::fetch_bounds = false;
        Shader::Backend::SPIRV::fetch_bounds_buffers = false;
        Shader::Backend::SPIRV::nan_bits = false;
        // (mma_layout.h global_table_loop: each storage buffer table searched in a loop, not written out entry by entry. Mesa
        // inlines every function, so the written-out search came at each global access: the game's culling stages up to 934 KB of
        // DXIL, one of 841 KB 16.6 s in Intel's driver, the save's first load one frame of 22.9 s. RX_D3D12_GM_LOOP=0: written
        // out, as before)
        Shader::Backend::SPIRV::global_table_loop = env_int("RX_D3D12_GM_LOOP", 1) != 0;
        // (mma_layout.h storage_search_loop: a stage's single storage buffers one descriptor array, so that the search over them
        // at each global access is a loop, as the tables' is, not each buffer's test written out: the largest compute stages
        // carried 13 of them at each of 49 accesses. Compute stages alone; registers as before (registers_of). Off until its GPU
        // A/B in the game but for the console, whose driver stopped in a culling program's 220 KB: RX_D3D12_SSBO_LOOP=1 turns it on)
        Shader::Backend::SPIRV::storage_search_loop = env_int("RX_D3D12_SSBO_LOOP", 0) != 0;
        // (mma_layout.h graphics_table_loads: a global load reads the guest page table alone, as the Vulkan back end's do on
        // this GPU, not after a search of the program's storage buffers and their tables. RX_D3D12_GP_TABLE=4:
        // two programs, the table alone (T) and the search (S), each draw's pipeline choosing, a mesh program's fallback
        // too, each emission's mode set for it (emit_spirv). =3, the default: each load both ways, the
        // draw's pushed word choosing (d3d_draw.cpp push_block, RX_D3D12_GP_TABLE_DRAWS), so only a draw whose bindings the
        // table does not give searches. =1: the table alone, a timing bound: a pointer into a range a stage binds while its
        // copy is live in VRAM (a home, §5.1) reads the pool, which is behind the copy; the search found the copy. =0, or
        // another value: the search in every draw, as before)
        const int gp_table = gp_table_mode();
        Shader::Backend::SPIRV::graphics_table_loads = gp_table == 4 ? 3 : gp_table;
        if (gp_table == 1)
            logf("d3d12: global loads read the guest page table alone (RX_D3D12_GP_TABLE=1, a timing bound: a pointer into "
                 "a range whose copy is live reads the pool behind it)");
        else if (gp_table == 3)
            logf("d3d12: global loads read the guest page table alone or search the storage buffers first, as each draw's "
                 "pushed word says (RX_D3D12_GP_TABLE=3)");
        else if (gp_table == 4)
            logf("d3d12: global loads read the guest page table alone or search the storage buffers first, each program "
                 "translated both ways and each draw's pipeline choosing (RX_D3D12_GP_TABLE=4)");
        else
            logf("d3d12: global loads search the storage buffers first in every draw (RX_D3D12_GP_TABLE=%d)", gp_table);
        if (compute_table_alone())
            logf("d3d12: compute programs' global loads read the guest page table alone (RX_D3D12_COMPUTE_TABLE_ALONE)");
        Shader::Backend::SPIRV::frag_z_nudge = frag_z_nudge_for(dev.vendor);
        const char* sw_env = getenv("RX_D3D12_MESH_SHARED_WARP");
        Shader::Backend::SPIRV::mesh_fallback_shared_warp =
            mesh_shared_warp_wanted(dev.caps.wave_min, dev.caps.wave_max, sw_env);
        logf("d3d12: mesh fallback %s (waves %u..%u, RX_D3D12_MESH_SHARED_WARP=%s)",
             Shader::Backend::SPIRV::mesh_fallback_shared_warp ? "uses workgroup shared warps" : "uses native wave ops",
             dev.caps.wave_min, dev.caps.wave_max, (sw_env && *sw_env) ? sw_env : "auto");
    });
}

// ---------------------------------------------------------------- translation (Eden)

// (each a chunk at a time: 100 KB at the least. Every stage of every program queued for a worker holds its own, and with
// Eden's 8192 (of 120 bytes) and 32 (of 8 KB) that was 1.25 MB however small the stage: some 280 MB for 63 programs at the console's memory limit, issue 33)
struct Pools {
    Shader::ObjectPool<Shader::IR::Inst> insts{512};   // stamp: Shader::ObjectPool<Shader::IR::Inst> insts{8192};
    Shader::ObjectPool<Shader::IR::Block> blocks{4};   // stamp: Shader::ObjectPool<Shader::IR::Block> blocks{32};
    Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_blocks{32};
};
struct Translation {
    Pools pools;
    Shader::IR::Program program;
};
/// What a waiting translation's IR takes (nullptr: nothing)
uint64_t ir_bytes(const std::unique_ptr<Translation>& t) {   // stamp:
    return !t ? 0 : t->pools.insts.Bytes() + t->pools.blocks.Bytes() + t->pools.flow_blocks.Bytes();   // stamp:
}   // stamp:

/// The back half of p's translation, whose IR takes `bytes`, queued for a worker, or made here at once when those waiting hold too much
/// (d3d_ir_waiting.h). Not Precompile's, which queues few, nor where there is no limit
JobRef queue_back(Program& p, uint64_t bytes, std::function<void()> make) {   // stamp:
    if (memory_limit_mb() && !p.prepared && ir_waiting.full(bytes, memory_level())) return job_here(std::move(make));   // stamp:
    ir_waiting.add(bytes);   // stamp:
    return job_push([bytes, make = std::move(make)] { ir_waiting.begun(bytes), make(); });   // stamp:
}   // stamp:

/// A part of a translation timed into its kind of work (work_report's line), however it ends
struct WorkTimer {
    Work kind;
    int64_t t0 = work_clock();
    ~WorkTimer() { work_add(kind, work_clock() - t0); }
};

/// (RX_D3D12_GP_TABLE=4) Each emission's global-load mode: the emitter reads one global (mma_layout.h graphics_table_loads), and
/// the workers emit side by side, so each sets it for its own under this lock. Emission is under 1 % of a translation
std::mutex emit_mu;

/// (RX_D3D12_GP_TABLE=4) emit's under emit_mu with graphics_table_loads `table` (-1: 3), put back after
template <class F>
std::vector<uint32_t> emit_as(int table, F&& emit) {
    if (gp_table_mode() != 4 && !compute_table_alone()) return emit();
    std::lock_guard<std::mutex> g(emit_mu);
    struct Back {
        ~Back() { Shader::Backend::SPIRV::graphics_table_loads = 3; }
    } back;
    Shader::Backend::SPIRV::graphics_table_loads = table < 0 ? 3 : table;
    return emit();
}

/// A stage's SPIR-V, timed (kWorkEmit). table: with RX_D3D12_GP_TABLE=4 or compute_table_alone, its global loads' mode (1 T, 0 S;
/// -1 as 3)
std::vector<uint32_t> emit_spirv(const Shader::RuntimeInfo& rt, Shader::IR::Program& program, Shader::Backend::Bindings& b,
                                 int table = -1) {
    const WorkTimer timed{kWorkEmit};
    return emit_as(table, [&] { return Shader::Backend::SPIRV::EmitSPIRV(profile(), rt, program, b); });
}

/// (one_exit: NVN2's task and mesh programs, whose counts are set at their one exit, as Eden's pipeline cache does)
std::unique_ptr<Translation> translate(Env& env, bool graphics, bool one_exit = false) {
    const WorkTimer timed{kWorkFront};
    auto t = std::make_unique<Translation>();
    Shader::Maxwell::Flow::CFG cfg{env, t->pools.flow_blocks,
                                   env.StartAddress() + (graphics ? static_cast<u32>(sizeof(Shader::ProgramHeader)) : 0u), one_exit};
    t->program = Shader::Maxwell::TranslateProgram(t->pools.insts, t->pools.blocks, env, cfg, host_info());
    return t;
}

/// The vertex stage's generic outputs the fragment stage does not read, left out of both: D3D12 links the stages' signatures by
/// their registers, and spirv_to_dxil packs each stage's own varyings, so the two have to declare the same ones
void trim_outputs(Shader::IR::Program& vs, const Shader::IR::Program* fs) {
    // (read or written by an index: any of them; spirv_emit_context.cpp DefineOutputs declares an output per stored generic)
    if (vs.info.stores_indexed_attributes || (fs && fs->info.loads_indexed_attributes)) return;
    std::bitset<32> drop;
    for (size_t i = 0; i < 32; i++)
        if (vs.info.stores.Generic(i) && !(fs && fs->info.loads.Generic(i))) drop.set(i);
    if (drop.none()) return;
    for (Shader::IR::Block* block : vs.blocks)
        for (Shader::IR::Inst& inst : block->Instructions()) {
            if (inst.GetOpcode() != Shader::IR::Opcode::SetAttribute || !inst.Arg(0).IsImmediate()) continue;
            const Shader::IR::Attribute a = inst.Arg(0).Attribute();
            if (Shader::IR::IsGeneric(a) && drop.test(Shader::IR::GenericAttributeIndex(a))) inst.Invalidate();
        }
    for (size_t i = 0; i < 32; i++)
        if (drop.test(i))
            for (size_t c = 0; c < 4; c++) vs.info.stores.Set((Shader::IR::Attribute)((size_t)Shader::IR::Attribute::Generic0X + i * 4 + c), false);
}

// ---------------------------------------------------------------- registers (SPIR-V's bindings rewritten)

/// What a descriptor's old binding (Eden's) became
struct Rebound {
    std::map<uint32_t, uint16_t> reg;   // old binding -> register (of the class its variables have)
    uint16_t count[kClasses]{};
};

/// Each descriptor variable's Binding rewritten to a register of its class, from 0, an array taking as many as it has elements,
/// and its DescriptorSet to the class's space (kClassSpace); variables of one binding (Eden's typed views of one buffer) keep
/// sharing one. A combined texture's sampler register is its texture register: textures take the first SRV registers, so both
/// count the same
bool rebind(std::vector<uint32_t>& w, Rebound& out, std::string& why) {
    enum : uint32_t {
        OpDecorate = 71, OpVariable = 59, OpTypePointer = 32, OpTypeArray = 28, OpTypeRuntimeArray = 29, OpConstant = 43,
        OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeSampler = 26, DecBinding = 33, DecDescriptorSet = 34,
        ScUniformConstant = 0, ScUniform = 2, ScStorageBuffer = 12,
    };
    if (w.size() < 5 || w[0] != 0x07230203) return why = "not SPIR-V", false;
    struct TypeInfo {
        uint32_t op = 0, a = 0, b = 0, c = 0;   // (pointer: storage class, pointee; array: element, length id; image: sampled)
    };
    std::unordered_map<uint32_t, TypeInfo> types;
    std::unordered_map<uint32_t, uint32_t> constants;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> vars;   // id -> pointer type, storage class
    std::vector<std::pair<uint32_t, size_t>> bindings;                  // (id, word index of the Binding literal)
    std::unordered_map<uint32_t, size_t> sets;                          // id -> word index of the DescriptorSet literal
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) return why = "SPIR-V cut short", false;
        switch (op) {
        case OpDecorate:
            if (n >= 4 && w[i + 2] == DecBinding) bindings.push_back({w[i + 1], i + 3});
            if (n >= 4 && w[i + 2] == DecDescriptorSet) sets[w[i + 1]] = i + 3;
            break;
        case OpVariable:
            if (n >= 4) vars[w[i + 2]] = {w[i + 1], w[i + 3]};
            break;
        case OpTypePointer:
            if (n >= 4) types[w[i + 1]] = {op, w[i + 2], w[i + 3]};
            break;
        case OpTypeArray:
            if (n >= 4) types[w[i + 1]] = {op, w[i + 2], w[i + 3]};
            break;
        case OpTypeRuntimeArray:
            if (n >= 3) types[w[i + 1]] = {op, w[i + 2]};
            break;
        case OpTypeImage:
            if (n >= 9) types[w[i + 1]] = {op, w[i + 3], w[i + 7]};   // (dim, sampled: 1 with a sampler, 2 storage)
            break;
        case OpTypeSampledImage: case OpTypeSampler:
            if (n >= 2) types[w[i + 1]] = {op};
            break;
        case OpConstant:
            if (n >= 4) constants[w[i + 2]] = w[i + 3];
            break;
        default:
            break;
        }
        i += n;
    }
    struct Desc {
        uint32_t old;
        uint8_t cls;      // kCbv, kSrv, kUav, kSampler; textures: kSrv with tex set
        bool tex;
        uint32_t count;
        size_t at;
        size_t set_at;    // (its DescriptorSet literal)
    };
    std::vector<Desc> descs;
    for (const auto& [id, at] : bindings) {
        const auto v = vars.find(id);
        if (v == vars.end()) continue;
        const auto p = types.find(v->second.first);
        if (p == types.end() || p->second.op != OpTypePointer) return why = "a descriptor's type is not a pointer", false;
        uint32_t t = p->second.b, count = 1;
        for (auto it = types.find(t); it != types.end() && (it->second.op == OpTypeArray || it->second.op == OpTypeRuntimeArray);
             it = types.find(t)) {
            if (it->second.op == OpTypeRuntimeArray) return why = "a descriptor array of no size", false;
            const auto len = constants.find(it->second.b);
            if (len == constants.end() || !len->second) return why = "a descriptor array's length is not a constant", false;
            count *= len->second;
            t = it->second.a;
        }
        const auto ti = types.find(t);
        const uint32_t sc = v->second.second;
        const auto set = sets.find(id);
        if (set == sets.end()) return why = "a descriptor has no DescriptorSet", false;
        Desc d{w[at], kCbv, false, count, at, set->second};
        if (sc == ScUniform) d.cls = kCbv;
        else if (sc == ScStorageBuffer) d.cls = kUav;
        else if (sc == ScUniformConstant && ti != types.end() && ti->second.op == OpTypeSampledImage) d.cls = kSrv, d.tex = true;
        else if (sc == ScUniformConstant && ti != types.end() && ti->second.op == OpTypeImage) d.cls = ti->second.b == 2 ? kUav : kSrv;
        else if (sc == ScUniformConstant && ti != types.end() && ti->second.op == OpTypeSampler) d.cls = kSampler;
        else return why = "a descriptor of a kind this back end does not bind", false;
        descs.push_back(d);
    }
    // (by old binding: Eden's order; textures first among the SRVs)
    std::stable_sort(descs.begin(), descs.end(), [](const Desc& a, const Desc& b) {
        if (a.tex != b.tex) return a.tex;
        return a.old < b.old;
    });
    std::map<uint32_t, uint32_t> size_of;   // (old binding -> its largest variable)
    for (const Desc& d : descs) size_of[d.old] = std::max(size_of[d.old], d.count);
    for (const Desc& d : descs) {
        auto it = out.reg.find(d.old);
        if (it == out.reg.end()) {
            uint16_t& next = out.count[d.cls];
            it = out.reg.emplace(d.old, next).first;
            next = (uint16_t)(next + size_of[d.old]);
            if (d.tex) out.count[kSampler] = out.count[kSrv];
        }
        w[d.at] = it->second;
        w[d.set_at] = kClassSpace[d.cls];
    }
    return true;
}

/// Each of Eden's descriptors' old binding, as its SPIR-V back end numbers them (spirv_emit_context.cpp: constant buffers,
/// storage buffers, texture buffers, image buffers, textures, images, one counter for all), and its register
void registers_of(const Shader::Info& info, const Rebound& rb, Stage& st) {
    const auto reg = [&](uint32_t old) {
        const auto it = rb.reg.find(old);
        return it == rb.reg.end() ? Stage::kNoReg : it->second;
    };
    // (DefineConstBuffers: a descriptor's binding after the counts before it; DefineConstantBuffers then moves on by the number
    // of descriptors. The same while every count is 1, as Eden's info collection makes them)
    uint32_t b = 0;
    for (const auto& d : info.constant_buffer_descriptors) st.cbuf_reg.push_back(reg(b)), b += d.count;
    b = (uint32_t)info.constant_buffer_descriptors.size();
    // (DefineSsbos: one binding a descriptor, a table's too. Under emit_spirv.h StorageArrayMode the singles, all before the
    // tables, are one array at the first one's binding: single j is that array's register + j, rebind having given the array
    // as many in a row)
    const bool arrayed = Shader::Backend::SPIRV::StorageArrayMode(info, st.nvn_stage == 5);
    const uint32_t first = b;
    for (const auto& d : info.storage_buffers_descriptors) {
        const bool element = arrayed && d.count == 1 && reg(first) != Stage::kNoReg;
        st.ssbo_reg.push_back(element ? (uint16_t)(reg(first) + (b - first)) : reg(b));
        b += d.count > 1 ? 1 : d.count;
    }
    for (size_t i = 0; i < info.texture_buffer_descriptors.size(); i++) st.texbuf_reg.push_back(reg(b++));
    for (size_t i = 0; i < info.image_buffer_descriptors.size(); i++) st.imgbuf_reg.push_back(reg(b++));
    for (size_t i = 0; i < info.texture_descriptors.size(); i++) st.tex_reg.push_back(reg(b++));
    for (size_t i = 0; i < info.image_descriptors.size(); i++) st.img_reg.push_back(reg(b++));
}

// ---------------------------------------------------------------- Mesa's spirv_to_dxil

typedef bool (*spirv_to_dxil_fn)(const uint32_t*, size_t, struct dxil_spirv_specialization*, unsigned, dxil_spirv_shader_stage,
                                 const char*, enum dxil_validator_version, const struct dxil_spirv_debug_options*,
                                 const struct dxil_spirv_runtime_conf*, const struct dxil_spirv_logger*,
                                 struct dxil_spirv_object*);
typedef void (*spirv_to_dxil_free_fn)(struct dxil_spirv_object*);
typedef uint64_t (*spirv_to_dxil_version_fn)(void);

struct Mesa {
    spirv_to_dxil_fn convert = nullptr;
    spirv_to_dxil_free_fn release = nullptr;
    std::string where;
    uint64_t version = 0;   // (spirv_to_dxil_get_version's, when it has one)
    uint64_t file = 0;      // (the DLL's bytes, file_bytes_id: translator_stamp holds it)
};

std::wstring own_folder() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&own_folder), &self);
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring p(path, n);
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

/// spirv_to_dxil.dll: RX_D3D12_MESA (a folder or the DLL), else beside this DLL, else the game's folder
const Mesa& mesa() {
    static const Mesa m = [] {
        Mesa r;
        std::vector<std::wstring> tries;
        const std::wstring folder = own_folder();
        if (const char* e = getenv("RX_D3D12_MESA"); e && *e) {
            std::wstring w = widen(e);
            if (w.size() < 4 || _wcsicmp(w.c_str() + w.size() - 4, L".dll")) w += L"\\spirv_to_dxil.dll";
            // (a relative path is under the renderer's folder, not the process's current directory)
            if (w.empty() || (w[0] != L'\\' && !(w.size() > 1 && w[1] == L':'))) w = folder + L"\\" + w;
            tries.push_back(w);
        }
        tries.push_back(folder + L"\\spirv_to_dxil.dll");
        for (const std::wstring& t : tries) {
            HMODULE h = LoadLibraryExW(t.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!h) continue;
            r.convert = (spirv_to_dxil_fn)(void*)GetProcAddress(h, "spirv_to_dxil");
            r.release = (spirv_to_dxil_free_fn)(void*)GetProcAddress(h, "spirv_to_dxil_free");
            const auto version = (spirv_to_dxil_version_fn)(void*)GetProcAddress(h, "spirv_to_dxil_get_version");
            if (!r.convert || !r.release) {
                FreeLibrary(h);
                r = Mesa{};
                continue;
            }
            r.where = narrow(t.c_str());
            r.version = version ? version() : 0;
            wchar_t loaded[32768];
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (const DWORD n = GetModuleFileNameW(h, loaded, (DWORD)(sizeof loaded / sizeof *loaded));
                n && n < (DWORD)(sizeof loaded / sizeof *loaded) && GetFileAttributesExW(loaded, GetFileExInfoStandard, &fa))
                // (by its bytes: an update of the app writes the same DLL anew, and by its time every shader was made again)
                if (r.file = file_bytes_id(_wfopen(loaded, L"rb")); !r.file)   // stamp: r.file = ((uint64_t)fa.nFileSizeHigh << 32 | fa.nFileSizeLow) * 1099511628211ull ^
                    r.file = (uint64_t)fa.nFileSizeHigh << 32 | fa.nFileSizeLow;   // stamp: ((uint64_t)fa.ftLastWriteTime.dwHighDateTime << 32 | fa.ftLastWriteTime.dwLowDateTime);
            logf("d3d12: shaders: Mesa's spirv_to_dxil from %s%s", r.where.c_str(),
                 version ? (" (version " + std::to_string(r.version) + ")").c_str() : "");
            break;
        }
        if (!r.convert) logf("d3d12: shaders: no spirv_to_dxil.dll (beside longshot_d3d12.dll, or RX_D3D12_MESA): nothing is drawn");
        return r;
    }();
    return m;
}

/// A DXIL container's part (fourcc), or null
const uint8_t* dxil_part(const std::vector<uint8_t>& c, const char fourcc[4], uint32_t* size) {
    if (c.size() < 32 || memcmp(c.data(), "DXBC", 4)) return nullptr;
    uint32_t parts;
    std::memcpy(&parts, c.data() + 28, 4);
    for (uint32_t i = 0; i < parts && 32 + 4 * (i + 1) <= c.size(); i++) {
        uint32_t at;
        std::memcpy(&at, c.data() + 32 + 4 * i, 4);
        if ((uint64_t)at + 8 > c.size()) continue;
        uint32_t n;
        std::memcpy(&n, c.data() + at + 4, 4);
        if ((uint64_t)at + 8 + n > c.size()) continue;
        if (!memcmp(c.data() + at, fourcc, 4)) return *size = n, c.data() + at + 8;
    }
    return nullptr;
}

/// The resources a DXIL container binds (its PSV0 part): {class, space, lower, upper}; false if it has no such part
struct BoundResource {
    uint8_t cls;
    uint32_t space, lower, upper;
};
bool dxil_resources(const std::vector<uint8_t>& c, std::vector<BoundResource>& out) {
    uint32_t n = 0;
    const uint8_t* p = dxil_part(c, "PSV0", &n);
    if (!p || n < 4) return false;
    uint32_t info_size, at = 0;
    std::memcpy(&info_size, p, 4);
    at = 4 + info_size;
    if (at + 4 > n) return false;
    uint32_t count;
    std::memcpy(&count, p + at, 4);
    at += 4;
    if (!count) return true;
    uint32_t stride;
    if (at + 4 > n) return false;
    std::memcpy(&stride, p + at, 4);
    at += 4;
    if (stride < 16) return false;
    for (uint32_t i = 0; i < count && at + stride <= n; i++, at += stride) {
        uint32_t f[4];
        std::memcpy(f, p + at, 16);
        // (PSVResourceType: 1 sampler, 2 CBV, 3-5 SRV, 6-9 UAV)
        const uint8_t cls = f[0] == 1 ? kSampler : f[0] == 2 ? kCbv : f[0] >= 3 && f[0] <= 5 ? kSrv : kUav;
        out.push_back({cls, f[1], f[2], f[3]});
    }
    return true;
}

/// The vertex stage's input locations (its ISG1 part: TEXCOORD<location>), a bit each
uint32_t dxil_vertex_inputs(const std::vector<uint8_t>& c) {
    uint32_t n = 0;
    const uint8_t* p = dxil_part(c, "ISG1", &n);
    if (!p || n < 8) return 0;
    uint32_t count, first;
    std::memcpy(&count, p, 4);
    std::memcpy(&first, p + 4, 4);
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count && first + 32 * (i + 1) <= n; i++) {
        uint32_t e[8];
        std::memcpy(e, p + first + 32 * i, 32);   // (stream, name offset, index, system value, component type, register, masks)
        if (e[1] < n && !strncmp((const char*)p + e[1], "TEXCOORD", n - e[1]) && e[3] == 0 && e[2] < 32) mask |= 1u << e[2];
    }
    return mask;
}

void mesa_log(void* priv, const char* msg) {
    std::string& s = *static_cast<std::string*>(priv);
    if (s.size() < 2000) s += msg;
}

bool dxil_binds_given(Stage& st, std::string& why);

// doc: docs/d3d12.md#36-workers
/// A stage's SPIR-V that Mesa converted in this run, or is converting, and the DXIL it made. Mesa's DXIL depends on the SPIR-V
/// and the stage alone (to_dxil's settings are the run's: the shader model is the device's), and programs share stages (a
/// fragment stage behind several vertex stages): a stage whose SPIR-V was converted takes that DXIL, and one being converted on
/// another thread (translate_ahead starts programs that share stages side by side) is waited for, not converted again
struct DxilMemo {
    std::vector<uint32_t> spirv;
    dxil_spirv_shader_stage stage = DXIL_SPIRV_SHADER_COMPUTE;
    SharedCode dxil;                 // (the BYPASS hash set)
    bool runtime_data = false;       // (Mesa's metadata's)
    bool done = false, ok = false;   // (memo_mu; dxil and runtime_data are written before done, and not after)
};
std::mutex memo_mu;
std::condition_variable memo_cv;
std::unordered_multimap<uint64_t, std::shared_ptr<DxilMemo>> memo;   // (memo_mu; by the SPIR-V's hash)
size_t memo_bytes = 0;                                                // (memo_mu: its SPIR-V's and DXIL's)
/// Past it the memo starts again: a load's stages fit in 96 MB. RX_D3D12_DXIL_MEMO_MB; 16 with RX_D3D12_LEAN_MEMORY, where a few
/// stages converted twice at a first start cost less than the memory, which nothing uses once the programs are made
size_t memo_most() {
    static const size_t n = (size_t)std::clamp(env_int("RX_D3D12_DXIL_MEMO_MB", 96), 1, 1024) << 20;
    return n;
}

/// (to_dxil) The memo's entry for this SPIR-V and stage once it is made (one being made waited for: *waited its time). Null
/// when there is none: *mine is then a new entry this thread converts for, which the others with this SPIR-V wait for. Null
/// also when the conversion waited for failed (no entry kept): this thread converts alone
std::shared_ptr<DxilMemo> memo_find(const std::vector<uint32_t>& spirv, dxil_spirv_shader_stage stage, uint64_t h,
                                    std::shared_ptr<DxilMemo>* mine, int64_t* waited) {
    std::unique_lock<std::mutex> g(memo_mu);
    for (auto [i, end] = memo.equal_range(h); i != end; ++i) {
        if (i->second->stage != stage || i->second->spirv != spirv) continue;
        const std::shared_ptr<DxilMemo> e = i->second;   // (the memo may change while this waits)
        if (!e->done) {
            const int64_t t0 = work_clock();
            memo_cv.wait(g, [&] { return e->done; });
            *waited = work_clock() - t0;
        }
        return e->ok ? e : nullptr;
    }
    if (memo_bytes > memo_most()) memo.clear(), memo_bytes = 0;
    *mine = std::make_shared<DxilMemo>();
    (*mine)->spirv = spirv;
    (*mine)->stage = stage;
    memo.emplace(h, *mine);
    memo_bytes += spirv.size() * 4;
    return nullptr;
}

/// (to_dxil, however it ends: a return or a throw) The entry this thread converted for, done: kept with the DXIL keep() had,
/// else (the conversion failed) out of the memo. The threads waiting for it go on
struct MemoFill {
    std::shared_ptr<DxilMemo> e;
    uint64_t h = 0;
    bool kept = false;
    void keep(const Stage& st) {
        if (!e) return;
        e->dxil = st.dxil;
        e->runtime_data = st.runtime_data;
        kept = true;
    }
    ~MemoFill() {
        if (!e) return;
        {
            std::lock_guard<std::mutex> g(memo_mu);
            e->done = true;
            e->ok = kept;
            for (auto [i, end] = memo.equal_range(h); i != end; ++i)   // (not there: the memo started again meanwhile)
                if (i->second == e) {
                    if (kept)
                        memo_bytes += e->dxil.size();
                    else
                        memo.erase(i), memo_bytes -= e->spirv.size() * 4;
                    break;
                }
        }
        memo_cv.notify_all();
    }
};

/// SPIR-V to DXIL, the hash set to the BYPASS value; the stage's register facts from the DXIL's own description. Mesa converts
/// each SPIR-V and stage once a run (the memo above; RX_D3D12_DXIL_MEMO=0: each time)
bool to_dxil(const std::vector<uint32_t>& spirv, dxil_spirv_shader_stage stage, Stage& st, std::string& why) {
    const Mesa& m = mesa();
    if (!m.convert) return why = "no spirv_to_dxil.dll", false;
    static const bool memo_on = env_int("RX_D3D12_DXIL_MEMO", 1) != 0;
    MemoFill fill;
    if (memo_on) {
        fill.h = hash_bytes(spirv.data(), spirv.size() * 4);
        int64_t waited = 0;
        if (const std::shared_ptr<DxilMemo> same = memo_find(spirv, stage, fill.h, &fill.e, &waited)) {
            st.dxil = same->dxil;
            st.runtime_data = same->runtime_data;
            work_add(kWorkDxilSame, waited, (int64_t)st.dxil.size());
            return dxil_binds_given(st, why);
        }
    }
    dxil_spirv_runtime_conf conf{};
    conf.runtime_data_cbv = {kRuntimeSpace, 0};
    conf.push_constant_cbv = {kPushSpace, 0};
    conf.first_vertex_and_base_instance_mode = DXIL_SPIRV_SYSVAL_TYPE_RUNTIME_DATA;
    conf.workgroup_id_mode = DXIL_SPIRV_SYSVAL_TYPE_NATIVE;
    conf.yz_flip.mode = DXIL_SPIRV_YZ_FLIP_NONE;
    conf.declared_read_only_images_as_srvs = false;   // (every storage image a UAV: the registers are given before Mesa runs)
    conf.inferred_read_only_images_as_srvs = false;
    conf.shader_model_max = (dxil_shader_model)std::min<uint32_t>(SHADER_MODEL_6_8, (uint32_t)SHADER_MODEL_6_0 + dev.caps.shader_model_minor);
    std::string log;
    dxil_spirv_logger logger{&log, mesa_log};
    dxil_spirv_debug_options dbg{};
    dxil_spirv_object obj{};
    std::vector<uint32_t> tabled;   // (below shader model 6.6: guest pointers through a table)
    if (!dev.caps.heap_indexed) {
        tabled = spirv;
        if (!pointers_to_table(tabled, why)) return false;
    }
    const std::vector<uint32_t>& in = dev.caps.heap_indexed ? spirv : tabled;
    const int64_t t0 = work_clock();
    // (Mesa does not outlive a refused malloc. Put off where the program is tried again; else tried all the same)
    if (!memory_there(kTranslateBytes, 2000) && t_may_run_out) throw std::bad_alloc();   // stamp:
    const bool converted = m.convert(in.data(), in.size(), nullptr, 0, stage, "main", NO_DXIL_VALIDATION, &dbg, &conf, &logger, &obj);
    work_add(kWorkDxil, work_clock() - t0);
    if (!converted) {
        why = "spirv_to_dxil: " + (log.empty() ? std::string("failed") : log.substr(0, 400));
        return false;
    }
    std::vector<uint8_t> dxil((const uint8_t*)obj.binary.buffer, (const uint8_t*)obj.binary.buffer + obj.binary.size);
    st.runtime_data = obj.metadata.requires_runtime_data;
    m.release(&obj);
    if (dxil.size() < 32 || memcmp(dxil.data(), "DXBC", 4)) return why = "spirv_to_dxil made no DXIL container", false;
    std::memset(dxil.data() + 4, 1, 16);   // (the BYPASS hash: docs/d3d12.md section 3.5)
    if (!dev.caps.heap_indexed) dxil_hash(dxil.data(), dxil.size());   // (a runtime older than it: the real one)
    st.dxil.set(std::move(dxil));
    fill.keep(st);
    return dxil_binds_given(st, why);
}

// (set in builtin_stage: a storage buffer may be read as a shader resource)
thread_local bool buffers_read = false;   // stamp:
/// What a stage's DXIL binds (its PSV0 part) against the registers it was given: each class in its space, below its count; the
/// push block and Mesa's runtime data noted
bool dxil_binds_given(Stage& st, std::string& why) {
    std::vector<BoundResource> res;
    if (!dxil_resources(st.dxil, res)) return why = "the DXIL has no resource description (PSV0)", false;
    for (const BoundResource& r : res) {
        if (r.space == kPushSpace && r.cls == kCbv) {
            st.push = true;
            continue;
        }
        if (r.space == kRuntimeSpace && r.cls == kCbv) {
            st.runtime_data = true;
            continue;
        }
        if (r.space == kPointerSpace && r.cls == kUav) continue;   // (guest pointers' table: the root signature's own)
        if (buffers_read && r.cls == kSrv && r.space == kClassSpace[kUav] && r.upper < st.count[kUav]) continue;   // stamp:
        if (r.space != kClassSpace[r.cls] || r.upper >= st.count[r.cls]) {
            char b[160];
            snprintf(b, sizeof b, "the DXIL binds class %u space %u registers %u..%u, past the %u given", r.cls, r.space, r.lower,
                     r.upper, st.count[r.cls]);
            return why = b, false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- programs

std::mutex shader_mu;
std::unordered_map<uint64_t, std::vector<Code>> codes;                          // by program serial
std::unordered_map<uint64_t, std::vector<std::unique_ptr<Program>>> programs;   // by key

// (a thread's: program_for, RX_D3D12_MEMOS & 1) The programs it asked for last, a slot each by the serial's hash: the key's
// variants, and what the key is made of beside the program's code: the vertex attributes' formats (a graphics program's: what
// graphics_key reads of them, not their offsets and streams, which differ from model to model of one program) and the colour
// targets' types (a graphics or a mesh program's), each compared whole. A serial is one program's for good (host new_serial)
// and `programs` keeps each key's vector (nothing is erased from it), so the same program asked again with the same formats
// and types skips its codes, its key and the map; its variants are asked as a miss asks them. 4,096 slots: the market draws
// with some 700 programs a frame, and 512 slots found 58 % of the asks
struct Asked {
    uint64_t serial = 0;
    std::vector<std::unique_ptr<Program>>* variants = nullptr;
    uint32_t vattr[16]{};
    uint8_t ct[8]{};
    uint8_t kind = 0;   // (1 compute, 2 mesh, 3 graphics)
};
constexpr size_t kAsked = 4096;
std::atomic<int64_t> st_programs_memo{0}, st_programs_asked{0};   // (rings_line's window, memo_counts)
Asked* asked_slot(uint64_t serial) {
    thread_local std::unique_ptr<Asked[]> asked;
    if (!asked) asked.reset(new Asked[kAsked]);
    return &asked[(serial * 0x9E3779B97F4A7C15ull) >> 52];
}
/// Whether two draws' vertex attributes have the same formats (nvn_va_st's fmt)
bool same_formats(const uint32_t a[16], const uint32_t b[16]) {
    for (int i = 0; i < 16; i++) {
        nvn_va_st x, y;
        std::memcpy(&x, &a[i], sizeof x), std::memcpy(&y, &b[i], sizeof y);
        if (x.fmt != y.fmt) return false;
    }
    return true;
}
bool asked_same(const Asked& a, const State& s, bool compute, const uint8_t ct[8]) {
    if (a.serial != s.prog.serial || !a.variants) return false;
    if (compute) return a.kind == 1;
    if (!ct || std::memcmp(a.ct, ct, sizeof a.ct)) return false;
    return a.kind == 2 || (a.kind == 3 && same_formats(a.vattr, s.vattr));
}
void asked_keep(Asked& a, const State& s, uint8_t kind, const uint8_t ct[8], std::vector<std::unique_ptr<Program>>* variants) {
    a.serial = s.prog.serial, a.variants = variants, a.kind = kind;
    std::memcpy(a.vattr, s.vattr, sizeof a.vattr);
    if (ct) std::memcpy(a.ct, ct, sizeof a.ct);
    else std::memset(a.ct, 0, sizeof a.ct), a.variants = kind == 1 ? variants : nullptr;
}
std::atomic<int64_t> st_translated{0}, st_failed{0}, st_translate_ns{0};
std::atomic<int64_t> st_search_failed{0};   // (RX_D3D12_GP_TABLE=4: programs whose S was given up)

/// (RX_D3D12_GP_TABLE=4) Whether S binds as T: the same registers by class, each descriptor's the same (its draws take T's
/// tables)
bool same_registers(const Stage& t, const Stage& s) {
    return std::memcmp(t.count, s.count, sizeof t.count) == 0 && t.cbuf_reg == s.cbuf_reg && t.ssbo_reg == s.ssbo_reg &&
           t.texbuf_reg == s.texbuf_reg && t.imgbuf_reg == s.imgbuf_reg && t.tex_reg == s.tex_reg && t.img_reg == s.img_reg;
}

/// (RX_D3D12_GP_TABLE=4) A stage for S's code: what the front end gave T's (its NVN stage, info and own constants); the rest is
/// finish_stage's. (Not written into T's: the replay reads those while the worker runs, d3d_shader.h Program::making)
Stage search_stage(const Stage& t) {
    Stage s;
    s.nvn_stage = t.nvn_stage;
    s.info = t.info;
    s.c1 = t.c1;
    return s;
}

const std::vector<Code>& codes_of(const State& s) {
    auto& v = codes[s.prog.serial];
    if (v.empty())
        for (uint32_t i = 0; i < s.prog.nstage && i < 6; i++) {
            Code c = read_code(s.prog.sd[i]);
            if (!c.ok && !c.why.empty()) {
                static std::atomic<int> told{0};
                if (told++ < 40) logf("d3d12: shaders: a stage (NVN stage %d) of program %llx: %s", c.stage,
                                      (unsigned long long)s.prog.serial, c.why.c_str());
            }
            if (c.ok) v.push_back(std::move(c));
        }
    return v;
}

/// The locations of the vertex attributes stored as NVN's RGB10A2SN (a bit each), which unpack_patch decodes
uint32_t snorm_packed_locations(const uint32_t vattr[16]) {
    uint32_t m = 0;
    for (int i = 0; i < 16; i++) {
        nvn_va_st a;
        std::memcpy(&a, &vattr[i], sizeof a);
        if (a.fmt == NVN_FORMAT_RGB10A2SN) m |= 1u << i;
    }
    return m;
}

uint64_t graphics_key(const Code& vs, const Code* fs, const uint32_t vattr[16], const uint8_t color_types[8]) {
    uint64_t key = vs.key ^ (fs ? fs->key * 31 : 0);
    const uint32_t packed = snorm_packed_locations(vattr);
    for (int i = 0; i < 16; i++) {
        const auto used = header_of(vs).vtg.InputGeneric((size_t)i);
        const bool read = used[0] || used[1] || used[2] || used[3];
        const uint64_t type = (uint64_t)(read ? attribute_type_of(vattr[i]) : Shader::AttributeType::Float) |
                              (read && ((packed >> i) & 1) ? 0x100u : 0u);   // (unpack_patch decodes it)
        key = key * 1099511628211ull ^ type << i;
    }
    uint8_t written[8];
    for (int i = 0; i < 8; i++) written[i] = fs && header_of(*fs).ps.HasOutputComponents(i) ? color_types[i] : 0;
    return hash_bytes(written, 8, key);
}

uint32_t descriptor_handle(const State& s, const Stage& st, const Shader::TextureDescriptor& d) {
    if (d.handle_program != ~0U) return stage_handle(s, st, d.handle_program, 0);
    if (d.handle_is_pointer_word) return 0;   // (a pointer, never a handle: no texture)
    // (nor this: it changes with the buffer, and a variant was translated anew for each type of texture its low bits named)
    if (st.nvn_stage == 1 && handle_is_storage_pointer(st.info, d, 0)) return 0;   // stamp:
    uint32_t h = stage_cbuf_word(s, st, d.cbuf_index, d.cbuf_offset);
    if (d.has_secondary)
        h = h << d.shift_left | stage_cbuf_word(s, st, d.secondary_cbuf_index, d.secondary_cbuf_offset) << d.secondary_shift_left;
    else if (d.shift_single_word) h <<= d.shift_left;   // stamp:
    return h;
}
uint32_t descriptor_handle(const State& s, const Stage& st, const Shader::ImageDescriptor& d) {
    if (d.handle_program != ~0U) return stage_handle(s, st, d.handle_program, 0);
    return stage_cbuf_word(s, st, d.cbuf_index, d.cbuf_offset);
}
uint8_t answer_of(uint32_t handle, bool image) {
    return image ? (uint8_t)(handle ? texture_answer(handle) & 0x80 : 0xFF) : texture_answer(handle);
}
/// Every stage of a program, a mesh program's compute stages after its graphics ones (how the texture answers number them)
size_t stage_total(const Program& p) { return p.stages.size() + p.mesh_cs.size(); }
const Stage& stage_at(const Program& p, size_t k) { return k < p.stages.size() ? p.stages[k] : p.mesh_cs[k - p.stages.size()]; }

/// A translation of p threw e: it failed, or ran out of memory, which says nothing of the program (d3d_retry.h)
void failed_by(Program& p, const std::exception& e) {
    p.failed = true;
    if (out_of_memory(e)) p.no_memory_at = work_clock();
}

/// Whether the program cache keeps p, translated: whole, or known not to translate. Not the preparation's failures (a draw's state
/// may translate them), nor one that ran out of memory
bool keep_program(const Program& p) { return !(p.failed && (p.prepared || p.no_memory_at)); }

/// (gpu/vk/vk_shader.cpp canonical_answer: only what changes the translation)
uint8_t canonical_answer(const Program& p, const Program::Answer& a, uint8_t type) {
    const auto& info = stage_at(p, a.stage).info;
    if (a.image) {
        const auto& d = info.image_descriptors[a.desc];
        if (d.is_integer)
            switch (d.format) {
            case Shader::ImageFormat::R8_UINT: case Shader::ImageFormat::R16_UINT: case Shader::ImageFormat::R32_UINT:
            case Shader::ImageFormat::R32G32_UINT: case Shader::ImageFormat::R32G32B32A32_UINT:
                return 0x80;
            default:
                break;
            }
    } else {
        const auto& d = info.texture_descriptors[a.desc];
        const uint8_t dim = type & 0x7f;
        if (d.type_fixed && dim != (uint8_t)Shader::TextureType::Color2DRect && dim != (uint8_t)Shader::TextureType::Buffer)
            type = (uint8_t)((type & 0x80) | (uint8_t)d.type);
        if (d.is_depth && !d.is_integer) return type & 0x7f;
    }
    return type;
}
void record_answers(Program& p, const State& s) {
    p.answers.clear();
    for (size_t k = 0; k < stage_total(p); k++) {
        const Stage& st = stage_at(p, k);
        const auto& info = st.info;
        for (size_t i = 0; i < info.texture_descriptors.size(); i++)
            if (info.texture_descriptors[i].count == 1) {
                const uint32_t h = descriptor_handle(s, st, info.texture_descriptors[i]);
                const uint8_t declared = (uint8_t)((uint8_t)info.texture_descriptors[i].type | (info.texture_descriptors[i].is_integer ? 0x80 : 0));
                p.answers.push_back({(uint16_t)k, (uint16_t)i, h ? texture_answer(h) : declared, false});
            }
        for (size_t i = 0; i < info.image_descriptors.size(); i++)
            if (info.image_descriptors[i].count == 1) {
                const uint32_t h = descriptor_handle(s, st, info.image_descriptors[i]);
                p.answers.push_back({(uint16_t)k, (uint16_t)i, h ? answer_of(h, true) : (uint8_t)(info.image_descriptors[i].is_integer ? 0x80 : 0), true});
            }
    }
    for (Program::Answer& a : p.answers) a.type = canonical_answer(p, a, a.type);
}
bool still_valid(const State& s, const Program& p) {
    for (const Program::Answer& a : p.answers) {
        const Stage& st = stage_at(p, a.stage);
        const uint32_t h = a.image ? descriptor_handle(s, st, st.info.image_descriptors[a.desc])
                                   : descriptor_handle(s, st, st.info.texture_descriptors[a.desc]);
        if (h && canonical_answer(p, a, answer_of(h, a.image)) != canonical_answer(p, a, a.type)) return false;
    }
    return true;
}

/// Whether the SPIR-V has an atomic instruction on a storage buffer: through a pointer of the StorageBuffer or
/// PhysicalStorageBuffer class (not shared memory's, not an image's). d3d_draw.cpp storage_view runs such a dispatch's written
/// storage buffers from GPU memory
bool storage_atomics(const std::vector<uint32_t>& w) {
    enum : uint32_t {
        OpTypePointer = 32, OpFunctionParameter = 55, OpVariable = 59, OpAccessChain = 65, OpInBoundsAccessChain = 66,
        OpPtrAccessChain = 67, OpInBoundsPtrAccessChain = 70, OpCopyObject = 83, OpSelect = 169, OpPhi = 245,
        OpAtomicStore = 228, OpAtomicXor = 242, OpAtomicFlagTestAndSet = 318, OpAtomicFlagClear = 319, OpAtomicFMinEXT = 5614,
        OpAtomicFMaxEXT = 5615, OpAtomicFAddEXT = 6035, ScStorageBuffer = 12, ScPhysicalStorageBuffer = 5349,
    };
    std::unordered_set<uint32_t> types, pointers;   // (pointer types of those classes; the values of them)
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) break;
        const uint32_t* a = &w[i + 1];
        switch (op) {
        case OpTypePointer:
            if (n >= 3 && (a[1] == ScStorageBuffer || a[1] == ScPhysicalStorageBuffer)) types.insert(a[0]);
            break;
        case OpFunctionParameter: case OpVariable: case OpAccessChain: case OpInBoundsAccessChain: case OpPtrAccessChain:
        case OpInBoundsPtrAccessChain: case OpCopyObject: case OpSelect: case OpPhi:
            if (n >= 3 && types.count(a[0])) pointers.insert(a[1]);
            break;
        default:
            if ((op >= OpAtomicStore && op <= OpAtomicXor) || op == OpAtomicFlagTestAndSet || op == OpAtomicFlagClear ||
                op == OpAtomicFMinEXT || op == OpAtomicFMaxEXT || op == OpAtomicFAddEXT) {
                // (the pointer: a store's or a flag clear's first operand, else the one after the result's type and id)
                const uint32_t at = op == OpAtomicStore || op == OpAtomicFlagClear ? 0 : 2;
                if (n > at + 1 && pointers.count(a[at])) return true;
            }
        }
        i += n;
    }
    return false;
}

std::mutex blocks_mu;
std::vector<uint32_t> blocks_labels_now;   // (RX_D3D12_BLOCKS: the patched program's, blocks_labels)
std::vector<Probe> blocks_probes_now;      // (RX_D3D12_PROBE: its probes, blocks_probes)

/// RX_D3D12_BLOCKS: each block of the entry point's function adds 1 to its own word of a buffer as a thread starts it, through a
/// pointer Mesa reads as its view (`base`, d3d_draw.cpp blocks_base: the k-th block's word at base + 4k, kBlocksCounted at most).
/// The counting goes after the block's label, its phis and the function's variables. And each thread adds 1 to the word of its
/// wave's width (SubgroupSize), kBlocksCounted + width: the widths the driver ran the program at. labels: the blocks' label ids,
/// in their words' order.
/// RX_D3D12_PROBE (probe_ids, kProbesMax at most): each of those 32-bit values (unsigned, signed, float or bool, as its bits; a
/// bool as 0 or 1) is stored as it is made, at probes_at + 4 * (its slot * kProbeThreads + the thread's index), the index being
/// the value index_id names (an unsigned one, made before them). probes: the slots, their ids and kinds (0: not placed: no such
/// value, not 32-bit, or made before the index). False (why): a module this does not patch, left as it was
bool blocks_patch(std::vector<uint32_t>& w, uint64_t base, uint64_t probes_at, uint32_t index_id,
                  const std::vector<uint32_t>& probe_ids, std::vector<uint32_t>& labels, std::vector<Probe>& probes,
                  std::string& why) {
    enum : uint32_t {
        OpLine = 8, OpMemoryModel = 14, OpEntryPoint = 15, OpCapability = 17, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22,
        OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpStore = 62,
        OpDecorate = 71, OpUConvert = 113, OpConvertUToPtr = 120, OpBitcast = 124, OpIAdd = 128, OpSelect = 169,
        OpShiftLeftLogical = 196, OpAtomicIAdd = 234, OpPhi = 245, OpLabel = 248, OpNoLine = 317, CapGroupNonUniform = 61,
        ScInput = 1, DecBuiltIn = 11, BuiltInSubgroupSize = 36, MaAligned = 2, AmPhysicalStorageBuffer64 = 5348,
        ScPhysicalStorageBuffer = 5349,
    };
    if (w.size() < 5) return why = "no module", false;
    uint32_t bound = w[3], t_uint = 0, t_ulong = 0, t_ptr = 0, t_in = 0, entry = 0, addressing = 0, width_var = 0;
    size_t functions = 0, entry_at = 0, annotations = 0;   // (word indices: the first OpFunction, the OpEntryPoint, the first
    bool group_cap = false;                                 // decoration or type, where a decoration may go)
    std::unordered_map<uint32_t, char> kinds;   // (the 32-bit scalar types and bool: 'u', 'i', 'f', 'b')
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) return why = "a malformed instruction", false;
        const uint32_t* a = &w[i + 1];
        if (op == OpCapability && n == 2 && a[0] == CapGroupNonUniform)
            group_cap = true;
        else if (op == OpMemoryModel && n >= 3)
            addressing = a[0];
        else if (op == OpEntryPoint && n >= 3 && !entry)
            entry = a[1], entry_at = i;
        else if (op == OpDecorate && n == 4 && a[1] == DecBuiltIn && a[2] == BuiltInSubgroupSize)
            width_var = a[0];
        else if (op == OpTypeBool && n == 2)
            kinds[a[0]] = 'b';
        else if (op == OpTypeFloat && n >= 3 && a[1] == 32)
            kinds[a[0]] = 'f';
        else if (op == OpTypeInt && n == 4 && a[1] == 32)
            kinds[a[0]] = a[2] ? 'i' : 'u', t_uint = a[2] ? t_uint : a[0];
        else if (op == OpTypeInt && n == 4 && a[1] == 64 && a[2] == 0)
            t_ulong = a[0];
        else if (op == OpTypePointer && n == 4 && t_uint && a[2] == t_uint && a[1] == ScPhysicalStorageBuffer)
            t_ptr = a[0];
        else if (op == OpTypePointer && n == 4 && t_uint && a[2] == t_uint && a[1] == ScInput)
            t_in = a[0];
        else if (op == OpFunction && !functions)
            functions = i;
        if (!annotations && (op == OpDecorate || (op >= 19 && op <= 39)))   // (a decoration, or a type: OpTypeVoid to OpTypePipe)
            annotations = i;
        i += n;
    }
    if (addressing != AmPhysicalStorageBuffer64) return why = "not PhysicalStorageBuffer64 addressing", false;
    if (!t_uint || !t_ulong || !entry || !functions || !annotations)
        return why = "no 32-bit or 64-bit unsigned integer type, or no entry point", false;
    auto inst = [](std::vector<uint32_t>& v, uint32_t op, std::initializer_list<uint32_t> args) {
        v.push_back(((uint32_t)args.size() + 1) << 16 | op);
        v.insert(v.end(), args.begin(), args.end());
    };
    std::vector<uint32_t> decls, body, decorations;
    if (!t_ptr) t_ptr = bound++, inst(decls, OpTypePointer, {t_ptr, ScPhysicalStorageBuffer, t_uint});
    const uint32_t c_zero = bound++, c_one = bound++, c_two = bound++, c_widths = bound++;
    inst(decls, OpConstant, {t_uint, c_zero, 0});
    inst(decls, OpConstant, {t_uint, c_one, 1});   // (1: also the Device scope)
    inst(decls, OpConstant, {t_uint, c_two, 2});
    const uint64_t widths_at = base + 4 * (uint64_t)kBlocksCounted;
    inst(decls, OpConstant, {t_ulong, c_widths, (uint32_t)widths_at, (uint32_t)(widths_at >> 32)});
    const bool new_width_var = !width_var;
    if (new_width_var) {   // (the SubgroupSize input, in the entry point's interface)
        if (!t_in) t_in = bound++, inst(decls, OpTypePointer, {t_in, ScInput, t_uint});
        width_var = bound++;
        inst(decls, OpVariable, {t_in, width_var, ScInput});
        inst(decorations, OpDecorate, {width_var, DecBuiltIn, BuiltInSubgroupSize});
    }
    probes.clear();
    if (probes_at && index_id)
        for (uint32_t id : probe_ids)
            if (probes.size() < kProbesMax) probes.push_back({id, 0});
    auto store_probe = [&](size_t slot) {
        uint32_t v = probes[slot].id;
        const char kind = probes[slot].kind;
        if (kind == 'f' || kind == 'i') {
            const uint32_t b = bound++;
            inst(body, OpBitcast, {t_uint, b, v});
            v = b;
        } else if (kind == 'b') {
            const uint32_t b = bound++;
            inst(body, OpSelect, {t_uint, b, v, c_one, c_zero});
            v = b;
        }
        const uint64_t at = probes_at + 4ull * slot * kProbeThreads;
        const uint32_t c_at = bound++, t64 = bound++, off = bound++, addr = bound++, ptr = bound++;
        inst(decls, OpConstant, {t_ulong, c_at, (uint32_t)at, (uint32_t)(at >> 32)});
        inst(body, OpUConvert, {t_ulong, t64, index_id});
        inst(body, OpShiftLeftLogical, {t_ulong, off, t64, c_two});
        inst(body, OpIAdd, {t_ulong, addr, c_at, off});
        inst(body, OpConvertUToPtr, {t_ptr, ptr, addr});
        inst(body, OpStore, {ptr, v, MaAligned, 4});
    };
    labels.clear();
    std::vector<size_t> after_phis;   // (probes the open block's phis make: stored after them)
    bool in_entry = false, first_block = false, block_open = false, index_made = false;
    uint32_t label = 0;
    for (size_t i = functions; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) return why = "a malformed instruction", false;
        if (op == OpFunction) in_entry = n >= 3 && w[i + 2] == entry, first_block = in_entry;
        if (in_entry && block_open && op != OpPhi && op != OpVariable && op != OpLine && op != OpNoLine) {
            block_open = false;   // (the block's count, after its label, phis and variables)
            const uint64_t at = base + 4 * labels.size();
            const uint32_t c_at = bound++, ptr = bound++, old = bound++;
            inst(decls, OpConstant, {t_ulong, c_at, (uint32_t)at, (uint32_t)(at >> 32)});
            inst(body, OpConvertUToPtr, {t_ptr, ptr, c_at});
            inst(body, OpAtomicIAdd, {t_uint, old, ptr, c_one, c_zero, c_one});
            labels.push_back(label);
            if (first_block) {   // (the wave's width: its word)
                first_block = false;
                const uint32_t v = bound++, v64 = bound++, off = bound++, addr = bound++, wptr = bound++, wold = bound++;
                inst(body, OpLoad, {t_uint, v, width_var});
                inst(body, OpUConvert, {t_ulong, v64, v});
                inst(body, OpShiftLeftLogical, {t_ulong, off, v64, c_two});
                inst(body, OpIAdd, {t_ulong, addr, c_widths, off});
                inst(body, OpConvertUToPtr, {t_ptr, wptr, addr});
                inst(body, OpAtomicIAdd, {t_uint, wold, wptr, c_one, c_zero, c_one});
            }
            for (size_t k : after_phis) store_probe(k);
            after_phis.clear();
        }
        body.insert(body.end(), w.begin() + i, w.begin() + i + n);
        const uint32_t* a = &w[i + 1];
        i += n;
        if (op == OpFunctionEnd) in_entry = false;
        if (!in_entry) continue;
        if (op == OpLabel) {
            if (labels.size() >= kBlocksCounted) return why = "more blocks than the buffer counts", false;
            label = a[0], block_open = true;
            continue;
        }
        if (n < 3) continue;
        const auto kind = kinds.find(a[0]);   // (a value of a probed kind: its result type, then its id)
        if (kind == kinds.end()) continue;
        if (a[1] == index_id) index_made = kind->second == 'u';
        for (size_t k = 0; k < probes.size(); k++) {
            if (probes[k].id != a[1] || probes[k].kind || !index_made) continue;
            probes[k].kind = kind->second;
            if (op == OpPhi)
                after_phis.push_back(k);
            else
                store_probe(k);
        }
    }
    if (labels.empty()) return why = "no blocks in the entry point", false;
    std::vector<uint32_t> out(w.begin(), w.begin() + 5);
    if (!group_cap) inst(out, OpCapability, {CapGroupNonUniform});
    for (size_t i = 5; i < functions;) {
        const uint32_t n = w[i] >> 16;
        if (i == annotations) out.insert(out.end(), decorations.begin(), decorations.end());
        if (i == entry_at && new_width_var) {   // (the interface lists the new input)
            out.push_back((n + 1) << 16 | OpEntryPoint);
            out.insert(out.end(), w.begin() + i + 1, w.begin() + i + n);
            out.push_back(width_var);
        } else {
            out.insert(out.end(), w.begin() + i, w.begin() + i + n);
        }
        i += n;
    }
    out.insert(out.end(), decls.begin(), decls.end());
    out.insert(out.end(), body.begin(), body.end());
    out[3] = bound;
    w = std::move(out);
    return true;
}

/// The vertex stage's attributes at `locations` (a bit each) that the game stores as NVN's RGB10A2SN (a mesh's normals, often):
/// D3D12 has no signed normalized 10:10:10:2 format to read them with, so the input layout reads their four fields as unsigned
/// integers (DXGI_FORMAT_R10G10B10A2_UINT: d3d_pipeline.cpp vertex_format) and each load here becomes the number the format
/// holds, the field sign-extended (10 bits for x, y and z, 2 for w) over 2^(bits-1) - 1 and -1 at least (Vulkan's
/// A2B10G10R10_SNORM_PACK32, which the Vulkan back end reads them as). Eden reads a float attribute a component at a time, an
/// OpLoad (input_f32) of an OpAccessChain into in_attr<location> (its index a constant, or a dynamic one in the indexed load's
/// function): that variable becomes four unsigned integers, its access chains point at one, and each load an unsigned load and
/// the decode, its result id kept. Without it the attribute read (0, 0, 0, 1), and a normal of zeros made NaNs (black lit
/// surfaces). Locations the stage doesn't read are left alone. False (why): one read some other way, the module left as it was
bool unpack_patch(std::vector<uint32_t>& w, uint32_t locations, std::string& why) {
    enum : uint32_t {
        OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32,
        OpConstant = 43, OpFunction = 54, OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66,
        OpDecorate = 71, OpConvertSToF = 111, OpBitcast = 124, OpFDiv = 136, OpSelect = 169, OpULessThan = 176,
        OpSLessThan = 177, OpShiftRightArithmetic = 195, OpShiftLeftLogical = 196, DecLocation = 30, ScInput = 1,
    };
    if (w.size() < 5) return why = "no module", false;
    uint32_t bound = w[3], t_bool = 0, t_uint = 0, t_int = 0, t_float = 0, t_uvec4 = 0;
    size_t first_var = 0, functions = 0, last_type = 0;   // (last_type: the latest of the types above that is used)
    std::unordered_map<uint32_t, uint32_t> located;       // (ids decorated with a location asked for)
    std::unordered_map<uint32_t, uint32_t> constant;      // (one-word constants: their values)
    std::unordered_set<uint32_t> vars;                    // (the Input variables at those locations)
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) return why = "a malformed instruction", false;
        const uint32_t* a = &w[i + 1];
        if (op == OpFunction) {
            functions = i;
            break;
        }
        if (op == OpDecorate && n == 4 && a[1] == DecLocation && a[2] < 32 && ((locations >> a[2]) & 1)) located[a[0]] = a[2];
        else if (op == OpTypeBool && n == 2 && !t_bool) t_bool = a[0], last_type = i;
        else if (op == OpTypeInt && n == 4 && a[1] == 32 && a[2] == 0 && !t_uint) t_uint = a[0], last_type = i;
        else if (op == OpTypeInt && n == 4 && a[1] == 32 && a[2] == 1 && !t_int) t_int = a[0], last_type = i;
        else if (op == OpTypeFloat && n >= 3 && a[1] == 32 && !t_float) t_float = a[0], last_type = i;
        else if (op == OpTypeVector && n == 4 && t_uint && a[1] == t_uint && a[2] == 4 && !t_uvec4) t_uvec4 = a[0], last_type = i;
        else if (op == OpConstant && n == 4) constant[a[1]] = a[2];
        else if (op == OpVariable && n >= 4) {
            if (!first_var) first_var = i;
            if (a[2] == ScInput && located.count(a[1])) vars.insert(a[1]);
        }
        i += n;
    }
    if (vars.empty()) return true;   // (none of them read)
    if (!functions || !t_float) return why = "no functions, or no 32-bit float type", false;
    if (last_type > first_var) return why = "a type it needs declared after the first variable", false;
    // Whether operand k (from 0, the word after the opcode's) of an instruction in a function is a literal, or past one where no
    // operand is a pointer (memory and image operands, a switch's labels), in the instructions with literals Eden writes there.
    // A literal holds any number, an id's too: GLSL.std.450's Sqrt is instruction 31, and an attribute's variable can be id 31.
    // Read as an id, it refused the stage, which then read its normals as zeros: lit surfaces black
    auto literal = [](uint32_t op, uint32_t k) {
        switch (op) {
        case 8: return k >= 1;                     // (OpLine: its line and column)
        case 12: return k == 3;                    // (OpExtInst: the instruction's number; its operands are ids)
        case 54: case 59: return k == 2;           // (OpFunction's control, OpVariable's storage class)
        case 61: case 64: case 81: return k >= 3;  // (OpLoad's and OpCopyMemorySized's memory operands, OpCompositeExtract's indices)
        case 62: case 63: return k >= 2;           // (OpStore's and OpCopyMemory's memory operands)
        case 79: case 82: return k >= 4;           // (OpVectorShuffle's components, OpCompositeInsert's indices)
        case 87: case 88: case 91: case 92: case 95: case 98:   // (image operands: OpImageSample, Proj, Fetch, Read)
        case 305: case 306: case 309: case 310: case 313: case 320: return k >= 4;   // (and their sparse forms)
        case 89: case 90: case 93: case 94: case 96: case 97:   // (after a Dref or a component: Dref, Gather)
        case 307: case 308: case 311: case 312: case 314: case 315: return k >= 5;
        case 99: return k >= 3;                    // (OpImageWrite)
        case 246: case 251: return k >= 2;         // (OpLoopMerge's control, OpSwitch's cases and their labels)
        case 247: return k >= 1;                   // (OpSelectionMerge's control)
        case 250: return k >= 3;                   // (OpBranchConditional's weights)
        case 342: return k == 3;                   // (OpGroupNonUniformBallotBitCount's group operation)
        default: return op >= 349 && op <= 364 && k == 3;   // (the group operation of OpGroupNonUniformIAdd to LogicalXor)
        }
    };
    std::unordered_map<uint32_t, uint32_t> chains;   // (access chains into those variables: their index ids)
    for (size_t i = functions; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) return why = "a malformed instruction", false;
        const uint32_t* a = &w[i + 1];
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && n >= 4 && vars.count(a[2])) {
            if (n != 5) return why = "an access chain into the attribute with other than one index", false;
            chains[a[1]] = a[3];
        } else if (op == OpLoad && n >= 4 && chains.count(a[2])) {
            if (a[0] != t_float) return why = "a component loaded as other than a 32-bit float", false;
        } else {
            for (uint32_t k = 0; k + 1 < n; k++)
                if (!literal(op, k) && (vars.count(a[k]) || chains.count(a[k])))
                    return why = "the attribute read other than a component at a time (opcode " + std::to_string(op) + ")", false;
        }
        i += n;
    }
    auto inst = [](std::vector<uint32_t>& v, uint32_t op, std::initializer_list<uint32_t> args) {
        v.push_back(((uint32_t)args.size() + 1) << 16 | op);
        v.insert(v.end(), args.begin(), args.end());
    };
    std::vector<uint32_t> out(w.begin(), w.begin() + first_var);   // (the types and constants made: before every variable)
    if (!t_bool) t_bool = bound++, inst(out, OpTypeBool, {t_bool});
    if (!t_uint) t_uint = bound++, inst(out, OpTypeInt, {t_uint, 32, 0});
    if (!t_int) t_int = bound++, inst(out, OpTypeInt, {t_int, 32, 1});
    if (!t_uvec4) t_uvec4 = bound++, inst(out, OpTypeVector, {t_uvec4, t_uint, 4});
    const uint32_t p_vec = bound++, p_comp = bound++;
    inst(out, OpTypePointer, {p_vec, ScInput, t_uvec4});
    inst(out, OpTypePointer, {p_comp, ScInput, t_uint});
    const uint32_t c3 = bound++, c22 = bound++, c30 = bound++, cm511 = bound++, cm1 = bound++, f511 = bound++, f1 = bound++;
    inst(out, OpConstant, {t_uint, c3, 3});
    inst(out, OpConstant, {t_uint, c22, 22});
    inst(out, OpConstant, {t_uint, c30, 30});
    inst(out, OpConstant, {t_int, cm511, (uint32_t)-511});
    inst(out, OpConstant, {t_int, cm1, (uint32_t)-1});
    inst(out, OpConstant, {t_float, f511, 0x43FF8000u});   // (511.0)
    inst(out, OpConstant, {t_float, f1, 0x3F800000u});     // (1.0)
    for (size_t i = first_var; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        const size_t at = out.size();
        out.insert(out.end(), w.begin() + i, w.begin() + i + n);
        if (op == OpVariable && i < functions && vars.count(w[i + 2])) {
            out[at + 1] = p_vec;
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && vars.count(w[i + 3])) {
            out[at + 1] = p_comp;
        } else if (op == OpLoad && i >= functions && chains.count(w[i + 3])) {
            const uint32_t result = w[i + 2], index = chains[w[i + 3]], raw = bound++;
            out[at + 1] = t_uint, out[at + 2] = raw;
            uint32_t sh = c22, lo = cm511, den = f511;   // (x, y, z: 10 bits)
            if (const auto c = constant.find(index); c != constant.end()) {
                if (c->second >= 3) sh = c30, lo = cm1, den = f1;   // (w: 2 bits)
            } else {
                const uint32_t xyz = bound++;
                sh = bound++, lo = bound++, den = bound++;
                inst(out, OpULessThan, {t_bool, xyz, index, c3});
                inst(out, OpSelect, {t_uint, sh, xyz, c22, c30});
                inst(out, OpSelect, {t_int, lo, xyz, cm511, cm1});
                inst(out, OpSelect, {t_float, den, xyz, f511, f1});
            }
            const uint32_t s = bound++, up = bound++, ext = bound++, low = bound++, kept = bound++, f = bound++;
            inst(out, OpBitcast, {t_int, s, raw});
            inst(out, OpShiftLeftLogical, {t_int, up, s, sh});
            inst(out, OpShiftRightArithmetic, {t_int, ext, up, sh});
            inst(out, OpSLessThan, {t_bool, low, ext, lo});
            inst(out, OpSelect, {t_int, kept, low, lo, ext});
            inst(out, OpConvertSToF, {t_float, f, kept});
            inst(out, OpFDiv, {t_float, result, f, den});
        }
        i += n;
    }
    out[3] = bound;
    w = std::move(out);
    return true;
}

/// One stage's SPIR-V to a Stage: registers, DXIL
thread_local uint64_t dump_key;   // (RX_D3D12_DUMP_SPV: the key of the program being translated, the draw log's "key")

/// A comma/space-separated list of hex program keys; diagnostics only (RX_D3D12_DENY_WRAP_KEYS)
bool key_list_has(const char* s, uint64_t key) {
    while (s && *s) {
        while (*s == ',' || *s == ' ' || *s == '\t') s++;
        if (!*s) break;
        char* end = nullptr;
        const uint64_t v = strtoull(s, &end, 16);
        if (end == s) break;
        if (v == key) return true;
        s = end;
    }
    return false;
}

// (RX_D3D12_LOG_WAVE_USE=1: which shader stages use which subgroup operations, once per stage and combination. It
// tells whether a 16-lane host can run the graphics stages with wave16: a stage that uses no lane id, vote, shuffle
// or mask does not care about the host wave's width. The answer for this PC logged the combinations by stage.)
void note_wave_use(dxil_spirv_shader_stage stage, const Shader::Info& info) {
    static const bool on = env_on("RX_D3D12_LOG_WAVE_USE");
    if (!on) return;
    const uint32_t mask = (info.uses_subgroup_vote ? 1u : 0u) | (info.uses_subgroup_invocation_id ? 2u : 0u) |
                          (info.uses_subgroup_shuffles ? 4u : 0u) | (info.uses_subgroup_mask ? 8u : 0u);
    const int s = (int)stage;
    if (s < 0 || s >= 8) return;
    static std::atomic<uint64_t> total[8]{}, subgroup[8]{};
    const uint64_t n = total[s].fetch_add(1) + 1;
    if (mask) subgroup[s].fetch_add(1);
    if (n % 2000 == 0)
        logf("d3d12: wave use count: stage %d %llu subgroup of %llu translated stages", s,
             (unsigned long long)subgroup[s].load(), (unsigned long long)n);
    static std::mutex mu;
    static uint32_t seen[8]{};
    std::lock_guard lock(mu);
    if (seen[s] & (1u << mask)) return;
    seen[s] |= 1u << mask;
    logf("d3d12: wave use: key %016llx stage %d vote %d lane-id %d shuffle %d mask %d", (unsigned long long)dump_key, s,
         info.uses_subgroup_vote, info.uses_subgroup_invocation_id, info.uses_subgroup_shuffles, info.uses_subgroup_mask);
}

bool finish_stage(std::vector<uint32_t> spirv, dxil_spirv_shader_stage stage, const Shader::Info& info, Stage& st,
                  std::string& why, Stage* compute_out = nullptr) {
    note_wave_use(stage, info);
    Rebound rb;
    if (!rebind(spirv, rb, why)) return false;
    std::memcpy(st.count, rb.count, sizeof st.count);
    registers_of(info, rb, st);
    st.storage_atomics = storage_atomics(spirv);
    // (compile a fragment as compute through the wrapper: the separate wave16 renderer does it for a
    // guest-warp fragment, and RX_D3D12_WRAP_FRAGMENT=1 does it for a diagnostic run)
    const char* wrap_key = getenv("RX_D3D12_WRAP_KEY");
    const bool wrap_this = !wrap_key || strtoull(wrap_key, nullptr, 16) == dump_key;
    const char* only_wrap_keys = getenv("RX_D3D12_WRAP_ONLY_KEYS");
    const bool only_this = !only_wrap_keys || !*only_wrap_keys || key_list_has(only_wrap_keys, dump_key);
    const bool auto_wave16 = dev.caps.wave_min < 32 && wave16_renderer_selected();
    const bool guest_warps = info.uses_subgroup_vote || info.uses_subgroup_invocation_id ||
                             info.uses_subgroup_shuffles || info.uses_subgroup_mask;
    static const bool no_safe = env_on("RX_D3D12_NO_WAVE16_SAFE");
    if (stage == DXIL_SPIRV_SHADER_FRAGMENT && guest_warps && !no_safe) {
        st.wave16_safe = fragment_wave16_safe(spirv);
        if (auto_wave16) {
            static std::atomic<uint64_t> safe_count{0}, unsafe_count{0};
            if (st.wave16_safe) {
                const uint64_t n = safe_count.fetch_add(1) + 1;
                if (n <= 8 || env_on("RX_D3D12_LOG_WAVE_USE"))
                    logf("d3d12: fragment %016llx: wave16-safe (hardware graphics, #%llu)",
                         (unsigned long long)dump_key, (unsigned long long)n);
            } else {
                const uint64_t n = unsafe_count.fetch_add(1) + 1;
                logf("d3d12: fragment %016llx: needs 32-lane compute rasteriser (#%llu)",
                     (unsigned long long)dump_key, (unsigned long long)n);
            }
        }
    }
    if (stage == DXIL_SPIRV_SHADER_FRAGMENT && (env_on("RX_D3D12_WRAP_FRAGMENT") || (auto_wave16 && guest_warps && !st.wave16_safe)) &&
        wrap_this && only_this) {
        std::vector<uint32_t> wrapped = spirv;
        std::string wrap_why;
        const char* deny = getenv("RX_D3D12_DENY_WRAP_KEYS");
        const char* allow_group = getenv("RX_D3D12_ALLOW_GROUP_KEYS");
        const bool allow_group_this = allow_group && *allow_group && key_list_has(allow_group, dump_key);
        if (deny && *deny && key_list_has(deny, dump_key)) {
            logf("d3d12: wrapped fragment %016llx: not wrapped: denied by RX_D3D12_DENY_WRAP_KEYS",
                 (unsigned long long)dump_key);
        } else if (!wrap_fragment_compute(wrapped, wrap_why, allow_group_this)) {
            logf("d3d12: wrapped fragment %016llx: not wrapped: %s", (unsigned long long)dump_key, wrap_why.c_str());
        } else {
            const uint32_t added = bind_fragment_buffers(wrapped, rb.count[kUav]);
            Stage tmp = st;
            tmp.dxil.clear();
            tmp.count[kUav] = (uint16_t)(rb.count[kUav] + added);
            std::string dxil_why;
            if (const char* dir = getenv("RX_D3D12_DUMP_WRAP_PRE")) {
                char path[600];
                snprintf(path, sizeof path, "%s/%016llx_4_pre.spv", dir, (unsigned long long)dump_key);
                if (FILE* f = fopen(path, "wb")) fwrite(wrapped.data(), 4, wrapped.size(), f), fclose(f);
            }
            if (!to_dxil(wrapped, DXIL_SPIRV_SHADER_COMPUTE, tmp, dxil_why)) {
                logf("d3d12: wrapped fragment %016llx: compute DXIL failed: %s", (unsigned long long)dump_key,
                     dxil_why.c_str());
            } else {
                if (compute_out) *compute_out = tmp;
                if (const char* dir = getenv("RX_D3D12_DUMP_WRAP_SPV")) {
                    char path[600];
                    snprintf(path, sizeof path, "%s/%016llx_4.spv", dir, (unsigned long long)dump_key);
                    if (FILE* f = fopen(path, "wb")) fwrite(wrapped.data(), 4, wrapped.size(), f), fclose(f);
                }
                static std::atomic<int> wrapped_seen{0};
                if (wrapped_seen.fetch_add(1) < 8)
                    logf("d3d12: wrapped fragment %016llx: %u buffers at UAV %u..%u, %zu DXIL bytes",
                         (unsigned long long)dump_key, added, rb.count[kUav], rb.count[kUav] + added - 1,
                         tmp.dxil.size());
            }
        }
    }
    if (const char* dir = getenv("RX_D3D12_DUMP_SPV")) {   // (RX_D3D12_DUMP_SPV=<folder>: each stage's SPIR-V, registers given)
        const char* only_key = getenv("RX_D3D12_DUMP_KEY");     // (one program's stages)
        const char* only_stage = getenv("RX_D3D12_DUMP_STAGE"); // (one stage's program, or all fragment: 4)
        const bool want = (!only_key || strtoull(only_key, nullptr, 16) == dump_key) &&
                          (!only_stage || atoi(only_stage) == (int)stage);
        if (want) {
            char path[600];
            snprintf(path, sizeof path, "%s/%016llx_%d_%016llx.spv", dir, (unsigned long long)dump_key, (int)stage,
                     (unsigned long long)hash_bytes(spirv.data(), spirv.size() * 4));
            if (FILE* f = fopen(path, "wb")) fwrite(spirv.data(), 4, spirv.size(), f), fclose(f);
        }
    }
    if (const uint64_t base = blocks_base(); base && dump_key == blocks_key()) {   // (RX_D3D12_BLOCKS; after the dump: it is the
        std::vector<uint32_t> labels;                                              // shader as it was)
        std::vector<Probe> probes;
        std::string not_why;
        uint32_t index_id = 0;   // (RX_D3D12_PROBE=<index id>:<id>,<id>,...)
        std::vector<uint32_t> ids;
        if (const char* e = getenv("RX_D3D12_PROBE"); e && probe_base()) {
            char* end = nullptr;
            index_id = (uint32_t)strtoul(e, &end, 10);
            while (end && (*end == ':' || *end == ',')) {
                const char* q = end + 1;
                const uint32_t id = (uint32_t)strtoul(q, &end, 10);
                if (end == q) break;
                ids.push_back(id);
            }
        }
        if (blocks_patch(spirv, base, probe_base(), index_id, ids, labels, probes, not_why)) {
            std::string placed;
            for (const Probe& pr : probes) {
                char t[40];
                snprintf(t, sizeof t, " %u (%s)", pr.id, pr.kind == 'u' ? "unsigned" : pr.kind == 'i' ? "signed" :
                         pr.kind == 'f' ? "float" : pr.kind == 'b' ? "bool" : "not placed");
                placed += t;
            }
            logf("d3d12: shaders: RX_D3D12_BLOCKS: program %016llx's stage %d counts the threads that start each of its %zu blocks%s%s",
                 (unsigned long long)dump_key, (int)stage, labels.size(), probes.empty() ? "" : "; probes:", placed.c_str());
            std::lock_guard<std::mutex> g(blocks_mu);
            blocks_labels_now = std::move(labels);
            blocks_probes_now = std::move(probes);
        } else {
            logf("d3d12: shaders: RX_D3D12_BLOCKS: program %016llx's stage %d is not counted: %s", (unsigned long long)dump_key,
                 (int)stage, not_why.c_str());
        }
    }
    if (!to_dxil(spirv, stage, st, why)) return false;
    if (const char* dir = getenv("RX_D3D12_DUMP_DXIL")) {   // (RX_D3D12_DUMP_DXIL=<folder>: the DXIL, named as its SPIR-V's dump)
        char path[600];
        snprintf(path, sizeof path, "%s/%016llx_%d_%016llx.dxil", dir, (unsigned long long)dump_key, (int)stage,
                 (unsigned long long)hash_bytes(spirv.data(), spirv.size() * 4));
        if (FILE* f = fopen(path, "wb")) fwrite(st.dxil.data(), 1, st.dxil.size(), f), fclose(f);
    }
    return true;
}

/// What a program's front end leaves its back half: each stage's IR and how its SPIR-V is made, in the program's stages' order.
/// Nothing in it reads the bound state or guest memory: what the front end took of them is in it
struct Back {
    struct One {
        std::unique_ptr<Translation> t;
        Shader::RuntimeInfo rt{};
        dxil_spirv_shader_stage stage = DXIL_SPIRV_SHADER_COMPUTE;
        uint32_t packed = 0;   // (a vertex stage: the RGB10A2SN locations unpack_patch decodes; the input layout reads them as unsigned)
        const char* name = "";   // (what a failure names: "", "vertex: ", "fragment: ")
        // (RX_D3D12_GP_TABLE=4, a stage with global memory) its IR again, from a second front end over the same code and state,
        // for S: the emitter writes into the IR it emits (a flag's pseudo-instructions spent), so one IR emits once
        std::unique_ptr<Translation> s;
    };
    std::vector<One> stages;
    int64_t front_ns = 0;   // (the front end's time: the program's translation time is both halves')
};

// doc: docs/d3d12.md#36-workers
/// The back half of a program's translation, on a worker (or where it is waited for first): each stage's SPIR-V, then Mesa's
/// DXIL and the registers, into the stages the front end made; then the program, whole, kept in the cache. It writes no stage's
/// info, nvn_stage or c1, which the replay reads meanwhile
void translate_back(Program& p, Back& b) {
    const int64_t t0 = work_clock();
    dump_key = p.key;   // (thread_local: this thread's)
    std::string why;
    try {
        const MayRunOut put_off;   // stamp:
        // (RX_D3D12_GP_TABLE=4: T emitted with the table alone, S with the search where a stage has its IR again; S kept where
        // its code differs, made into DXIL as T's is, and given up for the program when it fails or binds other registers)
        const bool two = gp_table_mode() == 4;
        std::vector<Stage> found;
        bool differs = false;
        std::string search_why;
        for (size_t k = 0; k < b.stages.size(); k++) {
            Back::One& o = b.stages[k];
            Shader::Backend::Bindings bindings{};
            std::vector<uint32_t> spirv = emit_spirv(o.rt, o.t->program, bindings,
                                                      two || (p.compute && compute_table_alone()) ? 1 : -1);
            if (const char* verdict = Shader::Backend::SPIRV::GroupF32Verdict()) {   // (a compute stage's float adds)
                static std::atomic<int> told{0};
                if (told++ < 40) logf("d3d12: program %016llx's float adds: %s", (unsigned long long)p.key, verdict);
            }
            o.t.reset();   // (the IR's pools: done with)
            std::vector<uint32_t> spirv_s;
            if (o.s) {
                Shader::Backend::Bindings bindings_s{};
                spirv_s = emit_spirv(o.rt, o.s->program, bindings_s, 0);
                o.s.reset();
            }
            if (o.packed) {
                std::string not_why;
                if (!unpack_patch(spirv, o.packed, not_why)) {
                    static std::atomic<int> told{0};
                    if (told++ < 20)
                        logf("d3d12: shaders: program %016llx's vertex stage reads its signed normalized 10:10:10:2 "
                             "attributes as zeros: %s", (unsigned long long)p.key, not_why.c_str());
                }
                if (!spirv_s.empty()) unpack_patch(spirv_s, o.packed, not_why);
            }
            const bool own_s = !spirv_s.empty() && spirv_s != spirv;
            if (o.stage == DXIL_SPIRV_SHADER_COMPUTE && dev.caps.wave_min < 32 && wave16_renderer_selected()) {
                std::string cw_why;
                bool ok = wrap_compute_warps(spirv, p.workgroup, cw_why);
                if (ok && own_s) ok = wrap_compute_warps(spirv_s, p.workgroup, cw_why);
                p.compute_emulated = ok;
                static std::atomic<int> told{0};
                if (told++ < 16)
                    logf("d3d12: compute warps: program %016llx %s (workgroup %ux%ux%u)", (unsigned long long)p.key,
                         ok ? "lowered to workgroup shared memory" : cw_why.c_str(), p.workgroup[0], p.workgroup[1],
                         p.workgroup[2]);
            }
            Stage& st = p.stages[k];
            if (!finish_stage(std::move(spirv), o.stage, st.info, st, why,
                              o.stage == DXIL_SPIRV_SHADER_FRAGMENT ? &p.compute_fragment : nullptr))
                throw std::runtime_error(o.name + why);
            if (own_s && search_why.empty()) {
                Stage ss = search_stage(st);
                std::string why_s;
                if (!finish_stage(std::move(spirv_s), o.stage, st.info, ss, why_s)) search_why = o.name + why_s;
                else if (!same_registers(st, ss)) search_why = std::string(o.name) + "its registers differ from the table's";
                else {
                    found.resize(b.stages.size());
                    found[k] = std::move(ss);
                    differs = true;
                }
            }
        }
        if (!p.compute && !p.stages.empty()) p.vertex_inputs = dxil_vertex_inputs(p.stages[0].dxil);
        if (differs && search_why.empty()) {
            for (size_t k = 0; k < found.size(); k++)
                if (found[k].dxil.empty()) found[k] = p.stages[k];   // (T's: its code is S's)
            if (!p.compute && dxil_vertex_inputs(found[0].dxil) != p.vertex_inputs)
                search_why = "its vertex inputs differ from the table's";
            else
                p.search = std::move(found);
        }
        if (!search_why.empty()) {
            p.search_failed = true;
            st_search_failed++;
            static std::atomic<int> told{0};
            if (told++ < 40)
                logf("d3d12: program %016llx's search (RX_D3D12_GP_TABLE=4) not made, its draws that must search left out: %s",
                     (unsigned long long)p.key, search_why.c_str());
        }
        if (!p.prepared) st_translated++;
    } catch (const std::exception& e) {
        failed_by(p, e);
        if (!p.prepared) {
            static std::atomic<int> told{0};
            if (told++ < 60) logf("d3d12: program %016llx not translated: %s", (unsigned long long)p.key, e.what());
            st_failed++;
        }
    }
    pipelines_early(p);   // (a compute program's pipeline, for its dispatch, before the program is kept)
    // (whole, failed or not, as the front end's failures are; the preparation's failures not: a draw's state may translate them)
    if (keep_program(p)) progcache_save(p);
    if (p.prepared) return;   // (its time is not the game's: the preparation logs its own)
    const int64_t ns = b.front_ns + (work_clock() - t0);
    st_translate_ns += ns;
    work_add(kWorkTranslate, ns);
    if (ns >= 250'000'000) {
        static std::atomic<int> told{0};
        if (told++ < 30)
            logf("d3d12: program %016llx (%s) took %.0f ms to translate (%.0f ms of it on the replay's thread)",
                 (unsigned long long)p.key, p.compute ? "compute" : "graphics", (double)ns / 1e6, (double)b.front_ns / 1e6);
    }
}

// doc: docs/d3d12.md#36-workers
/// A program's translation: its front end here (Eden's, which reads the bound state and guest memory as it asks), its stages'
/// info and the answers it was made for; the rest on a worker (translate_back, p.making). A front end that fails leaves p failed
/// and no back half
void translate_into(Program& p, const State& s, const Code* vsc, const Code* fsc, const Code* csc, const uint8_t color_types[8]) {
    const int64_t t0 = work_clock();
    dump_key = p.key;
    translator_init();
    auto back = std::make_shared<Back>();
    try {
        const MayRunOut put_off;   // stamp:
        if (memory_level() >= 3 && !memory_there(16u << 20, 0) && t_may_run_out) throw std::bad_alloc();   // stamp:
        int questions = 0;
        if (csc) {
            Env env{s, *csc, Shader::Stage::Compute};
            uint32_t count = 0, end = 0;
            const uint32_t base = compute_ssbo_table(s, &count, &end);
            Shader::Optimization::g_nvn2_compute_ssbo_base = count ? base : 0;
            Shader::Optimization::g_nvn2_compute_ssbo_count = count ? count : 16;
            Shader::Optimization::g_nvn2_compute_layout_end = count ? end : 0;
            struct Reset {
                ~Reset() {
                    Shader::Optimization::g_nvn2_compute_ssbo_base = 0, Shader::Optimization::g_nvn2_compute_ssbo_count = 16;
                    Shader::Optimization::g_nvn2_compute_layout_end = 0;
                }
            } reset;
            auto t = translate(env, false);
            questions += env.questions;
            if (t->program.info.uses_cooperative_matrix) throw std::runtime_error("a network on cooperative matrices (left out)");
            std::unique_ptr<Translation> ts;   // (RX_D3D12_GP_TABLE=4: S's IR, the same front end over the same code and state)
            if (gp_table_mode() == 4 && t->program.info.uses_global_memory) {
                Env env_s{s, *csc, Shader::Stage::Compute};
                ts = translate(env_s, false);
            }
            Stage st;
            st.nvn_stage = 5;
            st.info = t->program.info;
            st.c1 = csc->c1;
            p.workgroup[0] = t->program.workgroup_size[0];
            p.workgroup[1] = t->program.workgroup_size[1];
            p.workgroup[2] = t->program.workgroup_size[2];
            p.stages.push_back(std::move(st));
            back->stages.push_back({std::move(t), Shader::RuntimeInfo{}, DXIL_SPIRV_SHADER_COMPUTE, 0, "", std::move(ts)});
        } else {
            Env vs_env{s, *vsc, Shader::Stage::VertexB};
            auto vs = translate(vs_env, true);
            questions += vs_env.questions;
            std::unique_ptr<Translation> fs;
            if (fsc) {
                Env fs_env{s, *fsc, Shader::Stage::Fragment};
                fs = translate(fs_env, true);
                questions += fs_env.questions;
            }
            // (RX_D3D12_GP_TABLE=4: S's IR of a stage with global memory, the same front end over the same code and state, then
            // what is done to T's below)
            std::unique_ptr<Translation> vs_s, fs_s;
            if (gp_table_mode() == 4 && vs->program.info.uses_global_memory) {
                Env env_s{s, *vsc, Shader::Stage::VertexB};
                vs_s = translate(env_s, true);
                trim_outputs(vs_s->program, fs ? &fs->program : nullptr);
            }
            if (gp_table_mode() == 4 && fs && fs->program.info.uses_global_memory) {
                Env env_s{s, *fsc, Shader::Stage::Fragment};
                fs_s = translate(env_s, true);
            }
            trim_outputs(vs->program, fs ? &fs->program : nullptr);
            Shader::RuntimeInfo vrt{};
            Shader::RuntimeInfo frt{};
            if (!vs->program.info.stores[Shader::IR::Attribute::PointSize]) vrt.fixed_state_point_size = 1.0f;
            for (int i = 0; i < 16; i++) vrt.generic_input_types[i] = attribute_type_of(s.vattr[i]);
            vrt.previous_stage_stores.mask.set();
            vrt.convert_depth_mode = host->depth_minus_w() != 0;
            if (fs && !fs->program.info.loads_indexed_attributes) {   // (gpu/vk/vk_shader.cpp: noperspective varyings scaled by w)
                for (size_t i = 0; i < fs->program.info.interpolation.size(); ++i)
                    if (fs->program.info.interpolation[i] == Shader::Interpolation::NoPerspective) vrt.noperspective_outputs.set(i);
                frt.scaled_noperspective_inputs = vrt.noperspective_outputs.any();
            }
            if (fs) {
                frt.previous_stage_stores = vs->program.info.stores;
                for (int i = 0; i < 8; i++) frt.color_output_types[i] = static_cast<Shader::AttributeType>(color_types[i]);
                if (Shader::Backend::SPIRV::frag_nan_guard) {
                    uint32_t float_targets = 0;
                    for (int i = 0; i < 8; i++)
                        if (frt.color_output_types[i] == Shader::AttributeType::Float) float_targets |= 1u << i;
                    Shader::Optimization::GuardFragmentOutputs(fs->program, float_targets);
                    if (fs_s) Shader::Optimization::GuardFragmentOutputs(fs_s->program, float_targets);
                }
            }
            Stage v;
            v.nvn_stage = 0;
            v.info = vs->program.info;
            v.c1 = vsc->c1;
            p.stages.push_back(std::move(v));
            back->stages.push_back({std::move(vs), vrt, DXIL_SPIRV_SHADER_VERTEX, snorm_packed_locations(s.vattr), "vertex: ",
                                    std::move(vs_s)});
            if (fs) {
                Stage f;
                f.nvn_stage = 1;
                f.info = fs->program.info;
                f.c1 = fsc->c1;
                p.stages.push_back(std::move(f));
                back->stages.push_back({std::move(fs), frt, DXIL_SPIRV_SHADER_FRAGMENT, 0, "fragment: ", std::move(fs_s)});
            }
        }
        if (questions) record_answers(p, s);
    } catch (const std::exception& e) {
        failed_by(p, e);
        if (p.prepared) return;   // (prepare_program's: not the game's, and a draw's state may translate it)
        static std::atomic<int> told{0};
        if (told++ < 60) logf("d3d12: program %016llx not translated: %s", (unsigned long long)p.key, e.what());
        st_failed++;
        const int64_t ns = work_clock() - t0;
        st_translate_ns += ns;
        work_add(kWorkTranslate, ns);
        return;
    }
    if (p.prepared && pointer_questions) {   // (left to play, no back half: prepare_program says why)
        p.failed = true;
        return;
    }
    back->front_ns = work_clock() - t0;
    Program* pp = &p;   // (it stays where it is: programs keeps it for the run)
    uint64_t held = 0;   // stamp:
    for (const Back::One& o : back->stages) held += ir_bytes(o.t) + ir_bytes(o.s);   // stamp:
    p.making = queue_back(p, held, [pp, back] {   // stamp: p.making = job_push([pp, back] {
        const Waiting why("the translation of program", pp->key);
        translate_back(*pp, *back);
    });
}

// ---------------------------------------------------------------- mesh programs (Eden's compute fallback)

/// (gpu/vk/vk_shader.cpp mesh_registers_of) What SET_MESH_SHADER_A / B and SET_MESH_INIT_SHADER hold for a task and mesh pair,
/// from their control sections: the topology in GL's numbers (their 3 triangles, 1 points), the larger of the two counts for
/// both (the pair is not always vertices then primitives: the Vulkan back end's comment says which draws that cost), the
/// threads, and the payload's lines
std::array<u32, 3> mesh_registers_of(const Code* task, const Code& mesh) {
    const uint32_t topology = mesh.topology == 3 ? 4 : mesh.topology == 1 ? 0 : mesh.topology;
    const uint32_t lines = task ? (task->payload_bytes + 127) / 128 : 0;
    const uint32_t most = std::max(mesh.max_vertices, mesh.max_primitives);
    return {(topology & 0xF) | (std::min(most, 0x100u) << 4) | (std::min(most, 0x100u) << 13),
            std::min(mesh.mesh_threads, 0x3Fu) << 20,
            (task ? std::min(task->mesh_threads, 0x3Fu) : 0) | (std::min(lines, 0x1FFu) << 12) | (std::min(lines, 0x1FFu) << 22)};
}

uint64_t mesh_key(const Code* task, const Code& mesh, const Code* fs, const Code* prim, const uint8_t color_types[8]) {
    uint64_t key = hash_bytes("mesh", 4, mesh.key);
    if (task) key = key * 1099511628211ull ^ task->key;
    if (fs) key = key * 1099511628211ull ^ fs->key;
    if (prim) key = hash_bytes(prim->sph, sizeof prim->sph, key);
    uint8_t written[8];
    for (int i = 0; i < 8; i++) written[i] = fs && header_of(*fs).ps.HasOutputComponents(i) ? color_types[i] : 0;
    return hash_bytes(written, 8, key);
}

/// How the records lie, for the mesh stage that writes them and the vertex stage that reads them (MeshFallbackLayout): line after
/// line, the Vulkan back end's default
constexpr u32 kMeshLayout = static_cast<u32>(Shader::Backend::SPIRV::MeshFallbackLayout::Soa);

/// What a mesh program's front end leaves its back half (translate_mesh_back): the task (if any), mesh and fragment (if any)
/// stages' IR and how each stage's SPIR-V is made; the made vertex stage's is made from the mesh stage's IR once that stage's own
/// is. Nothing in it reads the bound state or guest memory: what the front end took of them is in it
struct MeshBack {
    std::unique_ptr<Translation> task, mesh, fs;
    std::unique_ptr<Translation> task_s, mesh_s, fs_s;   // (RX_D3D12_GP_TABLE=4: S's IR of a stage with global memory)
    Shader::RuntimeInfo task_rt{}, mesh_rt{}, vertex_rt{}, fs_rt{};
    Shader::VaryingState stores;   // (the made vertex stage's outputs)
    int64_t front_ns = 0;   // (the front end's time: the program's translation time is both halves')
};

// doc: docs/d3d12.md#36-workers
/// The back half of a mesh program's translation, on a worker (or where it is waited for first), as translate_back's: the task
/// and mesh stages' SPIR-V and DXIL, the made vertex stage's from the mesh stage's IR, then the fragment stage's, into the stages
/// the front end made; then the program kept in the cache, failed or not, as translate_back keeps one; the preparation's failures
/// not (a draw's state may translate them). It writes no stage's info, nvn_stage or c1, which the replay reads meanwhile
void translate_mesh_back(Program& p, MeshBack& b) {
    const int64_t t0 = work_clock();
    dump_key = p.key;   // (thread_local: this thread's)
    std::string why;
    try {
        const MayRunOut put_off;   // stamp:
        // (RX_D3D12_GP_TABLE=4: T emitted with the table alone, S with the search where the front end made a stage's IR again;
        // S kept where its code differs, made into DXIL as T's is, and given up for the program when it fails or binds other
        // registers, as translate_back's)
        // (compute_table_alone: the task and mesh stages are compute here, and read the table alone as a compute program does)
        const int table = gp_table_mode() == 4 ? 1 : -1, table_cs = compute_table_alone() ? 1 : table;
        std::vector<Stage> found_cs, found;
        std::string search_why;
        const auto emit_s = [&](const Shader::RuntimeInfo& rt, std::unique_ptr<Translation>& s, const std::vector<uint32_t>& t) {
            std::vector<uint32_t> spirv_s;
            if (!s) return spirv_s;
            Shader::Backend::Bindings bindings_s{};
            spirv_s = emit_spirv(rt, s->program, bindings_s, 0);
            s.reset();
            if (spirv_s == t) spirv_s.clear();   // (its code T's)
            return spirv_s;
        };
        const auto finish_s = [&](std::vector<uint32_t>& spirv_s, dxil_spirv_shader_stage stage, const Stage& st, const char* name,
                                  std::vector<Stage>& into, size_t at, size_t n) {
            if (spirv_s.empty() || !search_why.empty()) return;
            Stage ss = search_stage(st);
            std::string why_s;
            if (!finish_stage(std::move(spirv_s), stage, st.info, ss, why_s)) {
                search_why = name + why_s;
            } else if (!same_registers(st, ss)) {
                search_why = std::string(name) + "its registers differ from the table's";
            } else {
                into.resize(n);
                into[at] = std::move(ss);
            }
        };
        size_t k = 0;
        if (b.task) {
            Shader::Backend::Bindings bindings{};
            std::vector<uint32_t> spirv = emit_spirv(b.task_rt, b.task->program, bindings, table_cs);
            b.task.reset();   // (the IR's pools: done with)
            std::vector<uint32_t> spirv_s = emit_s(b.task_rt, b.task_s, spirv);
            Stage& st = p.mesh_cs[k];
            if (!finish_stage(std::move(spirv), DXIL_SPIRV_SHADER_COMPUTE, st.info, st, why))
                throw std::runtime_error("task: " + why);
            finish_s(spirv_s, DXIL_SPIRV_SHADER_COMPUTE, st, "task: ", found_cs, k, p.mesh_cs.size());
            k++;
        }
        {
            Shader::Backend::Bindings bindings{};
            std::vector<uint32_t> spirv = emit_spirv(b.mesh_rt, b.mesh->program, bindings, table_cs);
            std::vector<uint32_t> spirv_s = emit_s(b.mesh_rt, b.mesh_s, spirv);
            Stage& st = p.mesh_cs[k];
            if (!finish_stage(std::move(spirv), DXIL_SPIRV_SHADER_COMPUTE, st.info, st, why))
                throw std::runtime_error("mesh: " + why);
            finish_s(spirv_s, DXIL_SPIRV_SHADER_COMPUTE, st, "mesh: ", found_cs, k, p.mesh_cs.size());
        }
        {
            // (it has no descriptors: the records are its inputs. The mesh program as it is, its info only those outputs, its
            // stage a vertex stage's; the mesh stage's SPIR-V is made already)
            Shader::IR::Program& mp = b.mesh->program;
            mp.info = Shader::Info{};
            mp.info.stores = b.stores;
            mp.stage = Shader::Stage::VertexB;
            Shader::Backend::Bindings bindings{};
            std::vector<uint32_t> spirv = emit_spirv(b.vertex_rt, mp, bindings, table);   // (no global memory: S's is T's)
            b.mesh.reset();
            Stage& v = p.stages[0];
            if (!finish_stage(std::move(spirv), DXIL_SPIRV_SHADER_VERTEX, v.info, v, why))
                throw std::runtime_error("made vertex: " + why);
        }
        if (b.fs) {
            Shader::Backend::Bindings bindings{};
            std::vector<uint32_t> spirv = emit_spirv(b.fs_rt, b.fs->program, bindings, table);
            b.fs.reset();
            std::vector<uint32_t> spirv_s = emit_s(b.fs_rt, b.fs_s, spirv);
            Stage& f = p.stages[1];
            if (!finish_stage(std::move(spirv), DXIL_SPIRV_SHADER_FRAGMENT, f.info, f, why, &p.compute_fragment))
                throw std::runtime_error("fragment: " + why);
            finish_s(spirv_s, DXIL_SPIRV_SHADER_FRAGMENT, f, "fragment: ", found, 1, p.stages.size());
        }
        if (search_why.empty()) {   // (T's stage where S's code is T's: the made vertex stage's always)
            for (size_t i = 0; i < found_cs.size(); i++)
                if (found_cs[i].dxil.empty()) found_cs[i] = p.mesh_cs[i];
            for (size_t i = 0; i < found.size(); i++)
                if (found[i].dxil.empty()) found[i] = p.stages[i];
            p.mesh_cs_search = std::move(found_cs);
            p.search = std::move(found);
        } else {
            p.search_failed = true;
            st_search_failed++;
            static std::atomic<int> told{0};
            if (told++ < 40)
                logf("d3d12: mesh program %016llx's search (RX_D3D12_GP_TABLE=4) not made, its draws that must search left out: "
                     "%s", (unsigned long long)p.key, search_why.c_str());
        }
        if (!p.prepared) st_translated++;
    } catch (const std::exception& e) {
        failed_by(p, e);
        if (!p.prepared) {
            static std::atomic<int> told{0};
            if (told++ < 60) logf("d3d12: mesh program %016llx not translated: %s", (unsigned long long)p.key, e.what());
            st_failed++;
        }
    }
    pipelines_early(p);   // (its task and mesh stages' pipelines, as a compute program's, before the program is kept)
    if (keep_program(p)) progcache_save(p);   // (whole, failed or not, as translate_back keeps a program)
    if (p.prepared) return;   // (its time is not the game's: the preparation logs its own)
    const int64_t ns = b.front_ns + (work_clock() - t0);
    st_translate_ns += ns;
    work_add(kWorkTranslate, ns);
    if (ns >= 250'000'000) {
        static std::atomic<int> told{0};
        if (told++ < 30)
            logf("d3d12: mesh program %016llx took %.0f ms to translate (%.0f ms of it on the replay's thread)",
                 (unsigned long long)p.key, (double)ns / 1e6, (double)b.front_ns / 1e6);
    }
}

// doc: docs/d3d12.md#36-workers
/// A mesh program's stages, as gpu/vk/vk_shader.cpp translate_mesh_into makes the fallback's: the task stage (if any) and the mesh
/// stage as compute shaders that write their outputs as records, a primitive corner each; a vertex stage made to read them back,
/// one a vertex; and the fragment stage. The made vertex stage writes only the generics the fragment stage reads, as trim_outputs
/// leaves a vertex stage's (D3D12 links the two by their registers). Here, as translate_into: Eden's front end, the stages' info
/// and the answers; the rest on a worker (translate_mesh_back, p.making). A
/// front end that fails leaves p failed and no back half; so does the preparation's program that asked a storage buffer
/// question (prepare_program: left to play), before anything is pushed
void translate_mesh_into(Program& p, const State& s, const Code* task, const Code& mesh, const Code* prim, const Code* fsc,
                         const uint8_t color_types[8]) {
    const int64_t t0 = work_clock();
    dump_key = p.key;
    translator_init();
    using Shader::Backend::SPIRV::MESH_FALLBACK_CAPACITY;
    auto back = std::make_shared<MeshBack>();
    try {
        const MayRunOut put_off;   // stamp:
        if (memory_level() >= 3 && !memory_there(16u << 20, 0) && t_may_run_out) throw std::bad_alloc();   // stamp:
        int questions = 0;
        const std::array<u32, 3> regs = mesh_registers_of(task, mesh);
        if (task) {
            Env env{s, *task, Shader::Stage::Task};
            env.set_mesh(regs, nullptr);
            back->task = translate(env, true, true);
            questions += env.questions;
            if (gp_table_mode() == 4 && back->task->program.info.uses_global_memory) {   // (S's IR: the same front end again)
                Env env_s{s, *task, Shader::Stage::Task};
                env_s.set_mesh(regs, nullptr);
                back->task_s = translate(env_s, true, true);
            }
            Shader::RuntimeInfo& rt = back->task_rt;
            rt.previous_stage_stores.mask.set();
            rt.mesh_fallback = true;
            rt.mesh_fallback_capacity = MESH_FALLBACK_CAPACITY;
            Stage st;
            st.nvn_stage = 6;
            st.info = back->task->program.info;
            st.c1 = task->c1;
            p.mesh_cs.push_back(std::move(st));
        }
        const Shader::IR::Program* task_ir = back->task ? &back->task->program : nullptr;
        Env menv{s, mesh, Shader::Stage::Mesh};
        menv.set_mesh(regs, prim ? prim->sph : nullptr);
        back->mesh = translate(menv, true, true);
        questions += menv.questions;
        if (gp_table_mode() == 4 && back->mesh->program.info.uses_global_memory) {
            Env menv_s{s, mesh, Shader::Stage::Mesh};
            menv_s.set_mesh(regs, prim ? prim->sph : nullptr);
            back->mesh_s = translate(menv_s, true, true);
        }
        const Shader::IR::Program& mesh_ir = back->mesh->program;
        Shader::RuntimeInfo& mrt = back->mesh_rt;
        if (task_ir) mrt.previous_stage_stores = task_ir->info.stores;
        else mrt.previous_stage_stores.mask.set();
        mrt.convert_depth_mode = host->depth_minus_w() != 0;
        mrt.mesh_fallback = true;
        mrt.mesh_fallback_capacity = MESH_FALLBACK_CAPACITY;
        mrt.mesh_fallback_task = task_ir != nullptr;
        mrt.mesh_fallback_task_threads = task_ir ? task_ir->workgroup_size[0] : 0;
        mrt.mesh_fallback_layout = kMeshLayout;
        {
            Stage st;
            st.nvn_stage = 7;
            st.info = mesh_ir.info;
            st.c1 = mesh.c1;
            p.mesh_cs.push_back(std::move(st));
        }
        const Shader::MeshInfo mi = mesh_ir.mesh;
        const Shader::VaryingState mesh_stores = mesh_ir.info.stores;
        if (fsc) {
            Env fenv{s, *fsc, Shader::Stage::Fragment};
            back->fs = translate(fenv, true);
            questions += fenv.questions;
            if (gp_table_mode() == 4 && back->fs->program.info.uses_global_memory) {
                Env fenv_s{s, *fsc, Shader::Stage::Fragment};
                back->fs_s = translate(fenv_s, true);
            }
        }
        Shader::IR::Program* fs_ir = back->fs ? &back->fs->program : nullptr;
        Shader::IR::Program* fs_ir_s = back->fs_s ? &back->fs_s->program : nullptr;   // (what is done to T's below, done to it)
        // (the made vertex stage's outputs: the mesh program's stores, of its generics those the fragment stage reads)
        Shader::VaryingState& stores = back->stores;
        stores = mesh_stores;
        if (!fs_ir || !fs_ir->info.loads_indexed_attributes)
            for (size_t i = 0; i < 32; i++)
                if (stores.Generic(i) && !(fs_ir && fs_ir->info.loads.Generic(i)))
                    for (size_t c = 0; c < 4; c++)
                        stores.Set((Shader::IR::Attribute)((size_t)Shader::IR::Attribute::Generic0X + i * 4 + c), false);
        {
            Shader::RuntimeInfo& vrt = back->vertex_rt;
            vrt.mesh_fallback = true;
            vrt.mesh_fallback_vertex = true;
            vrt.mesh_fallback_capacity = MESH_FALLBACK_CAPACITY;
            vrt.mesh_fallback_layout = kMeshLayout;
            vrt.convert_depth_mode = host->depth_minus_w() != 0;
            for (const u32 line : mi.primitive_lines) {
                const auto a = static_cast<Shader::IR::Attribute>(line);
                if (Shader::IR::IsGeneric(a)) vrt.per_primitive_generics.set(Shader::IR::GenericAttributeIndex(a));
            }
            Stage v;   // (its info: those outputs alone, as translate_mesh_back emits it)
            v.nvn_stage = 0;
            v.info.stores = stores;
            p.stages.push_back(std::move(v));
        }
        if (fs_ir) {
            Shader::RuntimeInfo& frt = back->fs_rt;
            frt.previous_stage_stores = stores;
            for (const u32 line : mi.primitive_lines) {   // (per primitive: Flat, the same at each corner, as the vertex stage writes them)
                const auto a = static_cast<Shader::IR::Attribute>(line);
                if (!Shader::IR::IsGeneric(a)) continue;
                fs_ir->info.interpolation[Shader::IR::GenericAttributeIndex(a)] = Shader::Interpolation::Flat;
                if (fs_ir_s) fs_ir_s->info.interpolation[Shader::IR::GenericAttributeIndex(a)] = Shader::Interpolation::Flat;
            }
            // (points: a generic the fragment program reads and the mesh program never writes is the point sprite's coordinate)
            if (mi.topology == 0)
                for (size_t i = 0; i < Shader::IR::NUM_GENERICS; i++)
                    if (fs_ir->info.loads.Generic(i) && !mesh_stores.Generic(i)) frt.point_coord_generics.set(i);
            for (int i = 0; i < 8; i++) frt.color_output_types[i] = static_cast<Shader::AttributeType>(color_types[i]);
            if (Shader::Backend::SPIRV::frag_nan_guard) {
                uint32_t float_targets = 0;
                for (int i = 0; i < 8; i++)
                    if (frt.color_output_types[i] == Shader::AttributeType::Float) float_targets |= 1u << i;
                Shader::Optimization::GuardFragmentOutputs(*fs_ir, float_targets);
                if (fs_ir_s) Shader::Optimization::GuardFragmentOutputs(*fs_ir_s, float_targets);
            }
            Stage f;
            f.nvn_stage = 1;
            f.info = fs_ir->info;
            f.c1 = fsc->c1;
            p.stages.push_back(std::move(f));
        }
        p.mesh = true;
        p.mesh_task = task_ir != nullptr;
        p.mesh_task_threads = task_ir ? std::max(1u, task_ir->workgroup_size[0]) : 1;
        p.mesh_payload_words = mi.payload_words;
        p.mesh_prim = (int)mi.topology;
        p.workgroup[0] = mesh_ir.workgroup_size[0];
        if (questions) record_answers(p, s);
        if (p.prepared && pointer_questions) {   // (left to play, nothing pushed: prepare_program says why)
            p.failed = true;
            return;
        }
        static std::atomic<int> told{0};
        if (!p.prepared && told++ < 40)
            logf("d3d12: mesh program %016llx: %s, %u threads, %u vertices and %u primitives at most (%s), %zu vertex and %zu "
                 "primitive lines, a payload of %u words",
                 (unsigned long long)p.key, task_ir ? "task and mesh" : "mesh alone", p.workgroup[0], mi.max_vertices,
                 mi.max_primitives, mi.topology == 0 ? "points" : mi.topology == 1 ? "lines" : "triangles", mi.vertex_lines.size(),
                 mi.primitive_lines.size(), mi.payload_words);
    } catch (const std::exception& e) {
        failed_by(p, e);
        if (p.prepared) return;   // (prepare_program's: not the game's, and a draw's state may translate it)
        static std::atomic<int> told{0};
        if (told++ < 60) logf("d3d12: mesh program %016llx not translated: %s", (unsigned long long)p.key, e.what());
        st_failed++;
        const int64_t ns = work_clock() - t0;
        st_translate_ns += ns;
        work_add(kWorkTranslate, ns);
        return;
    }
    back->front_ns = work_clock() - t0;
    Program* pp = &p;   // (it stays where it is: programs keeps it for the run)
    uint64_t held = 0;   // stamp:
    for (const auto* t : {&back->task, &back->mesh, &back->fs, &back->task_s, &back->mesh_s, &back->fs_s}) held += ir_bytes(*t);   // stamp:
    p.making = queue_back(p, held, [pp, back] {   // stamp: p.making = job_push([pp, back] {
        const Waiting why("the translation of mesh program", pp->key);
        translate_mesh_back(*pp, *back);
    });
}

}  // namespace

void translator_init() { translator_init_impl(); }

bool dxil_input_signature(const std::vector<uint8_t>& c, std::vector<InputSignature>& out) {
    out.clear();
    uint32_t n = 0;
    const uint8_t* p = dxil_part(c, "ISG1", &n);
    if (!p || n < 8) return false;
    uint32_t count, first;
    std::memcpy(&count, p, 4);
    std::memcpy(&first, p + 4, 4);
    for (uint32_t i = 0; i < count && first + 32 * (i + 1) <= n; i++) {
        uint32_t e[8];
        std::memcpy(e, p + first + 32 * i, 32);
        if (e[1] >= n) continue;
        const char* s = (const char*)p + e[1];
        size_t len = 0;
        while (e[1] + len < n && s[len]) len++;
        out.push_back({std::string(s, len), e[2], e[3], e[5]});
    }
    return true;
}

int gp_table_mode() {
    static const int mode = [] {
        // (3, not 4, since 2026-11-28: the game's market windows drew white with 4's table-alone program and right with 3's
        // table branch, both reading the same memory; tests/test_d3d12_gp_table_default.py)
        const int m = env_int("RX_D3D12_GP_TABLE", 3);
        return m == 1 || m == 3 || m == 4 ? m : 0;
    }();
    return mode;
}

/// (RX_D3D12_COMPUTE_TABLE_ALONE=1, with RX_D3D12_GP_TABLE=3; the console's) A compute program's global loads read the guest page
/// table alone. With the search written out in front of it at each of its loads, the console's driver did not finish the
/// pipelines of the game's culling programs (53caac5f, 3e6fe279, 7650519f, cb2e06dd) in minutes, and the picture stood still
/// (issue 29); of 711,690 draws and dispatches its logs count, 12 needed the search (a binding that was a snapshot). The mesh
/// fallback's task and mesh stages as well, which are compute: four mesh stages of the forest were 223 to 233 KB with it, more than
/// the driver's compiler gets through, and were left out in every run (issues 29 and 30)
bool compute_table_alone() {
    static const bool on = gp_table_mode() == 3 && env_int("RX_D3D12_COMPUTE_TABLE_ALONE", 0) != 0;
    return on;
}

Shader::TextureType texture_type_of(int target) {
    switch (target) {
    case NVN_TEXTURE_TARGET_1D: return Shader::TextureType::Color1D;
    case NVN_TEXTURE_TARGET_3D: return Shader::TextureType::Color3D;
    case NVN_TEXTURE_TARGET_1D_ARRAY: return Shader::TextureType::ColorArray1D;
    case NVN_TEXTURE_TARGET_2D_ARRAY: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: return Shader::TextureType::ColorArray2D;
    case NVN_TEXTURE_TARGET_RECTANGLE: return Shader::TextureType::Color2DRect;
    case NVN_TEXTURE_TARGET_CUBEMAP: return Shader::TextureType::ColorCube;
    case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: return Shader::TextureType::ColorArrayCube;
    case NVN_TEXTURE_TARGET_BUFFER: return Shader::TextureType::Buffer;
    default: return Shader::TextureType::Color2D;
    }
}

Shader::AttributeType attribute_type_of(uint32_t vattr) {
    // (NVN vertex formats: the integer ones read as integers, everything else as float: gpu/vk/vk_shader.cpp)
    nvn_va_st a;
    std::memcpy(&a, &vattr, sizeof a);
    switch (a.fmt) {
    case NVN_FORMAT_R8UI: case NVN_FORMAT_RG8UI: case NVN_FORMAT_RGB8UI: case NVN_FORMAT_RGBA8UI:
    case NVN_FORMAT_R16UI: case NVN_FORMAT_RG16UI: case NVN_FORMAT_RGB16UI: case NVN_FORMAT_RGBA16UI:
    case NVN_FORMAT_R32UI: case NVN_FORMAT_RG32UI: case NVN_FORMAT_RGB32UI: case NVN_FORMAT_RGBA32UI:
    case NVN_FORMAT_RGB10A2UI:
        return Shader::AttributeType::UnsignedInt;
    case NVN_FORMAT_R8I: case NVN_FORMAT_RG8I: case NVN_FORMAT_RGB8I: case NVN_FORMAT_RGBA8I: case NVN_FORMAT_R16I:
    case NVN_FORMAT_RG16I: case NVN_FORMAT_RGB16I: case NVN_FORMAT_RGBA16I: case NVN_FORMAT_R32I: case NVN_FORMAT_RG32I:
    case NVN_FORMAT_RGB32I: case NVN_FORMAT_RGBA32I: case NVN_FORMAT_RGB10A2I:
        return Shader::AttributeType::SignedInt;
    case NVN_FORMAT_RGB10A2_UI2F: return Shader::AttributeType::UnsignedScaled;
    case NVN_FORMAT_RGB10A2_I2F: return Shader::AttributeType::SignedScaled;
    default:
        if (a.fmt >= NVN_FORMAT_R8_UI2F && a.fmt <= NVN_FORMAT_RGBA32_I2F)
            return (a.fmt - NVN_FORMAT_R8_UI2F) & 1 ? Shader::AttributeType::SignedScaled : Shader::AttributeType::UnsignedScaled;
        return Shader::AttributeType::Float;
    }
}

bool builtin_program(const uint32_t* spirv, size_t words, Program& p, std::string& why, int nvn_stage) {   // stamp: bool builtin_program(const uint32_t* spirv, size_t words, Program& p, std::string& why) {
    std::vector<uint32_t> w(spirv, spirv + words);
    p = Program{};
    p.compute = nvn_stage == 5;   // stamp: p.compute = true;
    p.stages.resize(1);
    Stage& st = p.stages[0];
    st.nvn_stage = nvn_stage;   // stamp: st.nvn_stage = 5;
    Rebound rb;
    if (!rebind(w, rb, why)) return false;
    std::memcpy(st.count, rb.count, sizeof st.count);
    const dxil_spirv_shader_stage as = nvn_stage == 5 ? DXIL_SPIRV_SHADER_COMPUTE : nvn_stage == 0 ? DXIL_SPIRV_SHADER_VERTEX : DXIL_SPIRV_SHADER_FRAGMENT;   // stamp:
    return to_dxil(w, as, st, why);   // stamp: return to_dxil(w, DXIL_SPIRV_SHADER_COMPUTE, st, why);
}

bool builtin_stage(std::vector<uint32_t> w, bool vertex, Stage& st, std::string& why) {   // stamp:
    st.nvn_stage = vertex ? 0 : 1;   // stamp:
    Rebound rb;   // stamp:
    if (!rebind(w, rb, why)) return false;   // stamp:
    std::memcpy(st.count, rb.count, sizeof st.count);   // stamp:
    // (readonly storage buffers are shader resources in Mesa's DXIL: d3d_world.cpp binds them as those)
    buffers_read = true;   // stamp:
    const bool made = to_dxil(w, vertex ? DXIL_SPIRV_SHADER_VERTEX : DXIL_SPIRV_SHADER_FRAGMENT, st, why);   // stamp:
    buffers_read = false;   // stamp:
    return made;   // stamp:
}   // stamp:

uint32_t stage_cbuf_word(const State& s, const Stage& st, uint32_t index, uint32_t offset) {
    if (index == 1) {
        uint32_t v = 0;
        if ((size_t)offset + 4 <= st.c1.size()) std::memcpy(&v, st.c1.data() + offset, 4);
        return v;
    }
    if (index == 0 || index == 2) return driver_bank_word(s, (int)index, st.nvn_stage, offset);
    if (index >= 3 && index < 3 + 16 && st.nvn_stage >= 0 && st.nvn_stage < kNvnStages) {
        const nvn_p_bind_buf& u = s.ubo[st.nvn_stage][index - 3];
        uint32_t v = 0;
        if (u.addr && (!u.size || (uint64_t)offset + 4 <= (uint64_t)u.size)) ub_read(u.addr + offset, &v, 4);
        return v;
    }
    return 0;
}

uint32_t stage_handle(const State& s, const Stage& st, uint32_t program, uint32_t element) {
    if (program >= st.info.handle_programs.size()) return 0;
    const auto storage_base = [&](uint32_t binding) -> uint64_t {
        if (binding >= st.info.storage_buffers_descriptors.size()) return 0;
        const auto& d = st.info.storage_buffers_descriptors[binding];
        return stage_cbuf_word(s, st, d.cbuf_index, d.cbuf_offset) |
               (uint64_t)stage_cbuf_word(s, st, d.cbuf_index, d.cbuf_offset + 4) << 32;
    };
    return Shader::EvaluateHandleProgram(
               st.info.handle_programs[program],
               [&](u32 index, u32 offset) -> u32 { return stage_cbuf_word(s, st, index, offset); },
               [&](u32 binding, u32 offset) -> u32 {
                   uint32_t v = 0;
                   if (const uint64_t base = storage_base(binding)) ub_read(base + offset, &v, 4);
                   return v;
               },
               element)
        .value_or(0U);
}

// ---------------------------------------------------------------- what the program cache is good for

uint64_t translator_stamp() {
#ifndef LONGSHOT_D3D12_SHADER_STAMP
    return 0;   // (a build that does not stamp the translator's sources)
#else
    const Mesa& m = mesa();
    if (!m.convert) return 0;
    // (switches that patch the translation or dump it as it is made)
    for (const char* e : {"RX_D3D12_BLOCKS", "RX_D3D12_PROBE", "RX_D3D12_DUMP_SPV", "RX_D3D12_DUMP_DXIL"})
        if (const char* v = getenv(e); v && *v) return 0;
    translator_init();
    uint64_t h = 0xcbf29ce484222325ull;
    const auto add = [&h](const void* d, size_t n) {
        for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t*)d)[i]) * 1099511628211ull;
    };
    using namespace Shader::Backend::SPIRV;
    const uint64_t words[] = {
        LONGSHOT_D3D12_SHADER_STAMP, m.version, m.file,
        // (what the translator is told of the GPU: profile, host_info, the shader model to_dxil lets Mesa use, and the
        //  wave range the profile's partitioned lowering is chosen by)
        dev.vendor, (uint64_t)dev.caps.shader_model_minor,
        (uint64_t)dev.caps.vp_rt_index_any | (uint64_t)dev.caps.int64_atomics << 1 | (uint64_t)dev.caps.fp64 << 2 |
            (uint64_t)dev.caps.fp16 << 3 | (uint64_t)dev.caps.int64 << 4 | (uint64_t)dev.caps.wave_min << 5 |
            (uint64_t)dev.caps.wave_max << 13,
        // (and of the environment: the depth mode, translator_init's settings)
        (uint64_t)(host->depth_minus_w() != 0),
        (uint64_t)frag_nan_guard | (uint64_t)position_invariant << 1 | (uint64_t)fetch_bounds << 2 |
            (uint64_t)fetch_bounds_buffers << 3 | (uint64_t)nan_bits << 4 | (uint64_t)global_table_loop << 5 |
            (uint64_t)gp_table_mode() << 6 |   // (RX_D3D12_GP_TABLE, which sets graphics_table_loads: =4 for each emission)
            (uint64_t)storage_search_loop << 9 | (uint64_t)mesh_fallback_shared_warp << 10 |
            (uint64_t)compute_table_alone() << 11,
        (uint64_t)frag_z_nudge,
        // (and the profile's own switches: RX_D3D12_NO_WAVE_FADD, RX_D3D12_NO_GROUP_FADD)
        (uint64_t)wave_fadd() | (uint64_t)group_fadd() << 1,
        // (the records keep Shader::Info and the descriptors as they lie: another C++ library's layouts are another file)
        sizeof(Shader::Info), sizeof(Program), sizeof(Stage), sizeof(std::vector<uint32_t>),
#if defined(_LIBCPP_VERSION)
        (uint64_t)_LIBCPP_VERSION,
#else
        0,
#endif
    };
    add(words, sizeof words);
    // (and the value of every switch of gpu/vk's the translation reads: the RX_VK_ and EDEN_ ones the translator's sources and the
    // stamped files read, named one by one as the Vulkan back end's stamp names them; tests/test_d3d12_program_cache.py checks the
    // list against the sources. Not every RX_VK_ one set: the DLL builds the menu, the FPS counter and the performance summary
    // from gpu/vk, which read 30 more, and a run with one of them (the frame trace, XeSS, RX_VK_PERF_INTERVAL) made the cache
    // again, then the next one without it again)
    static const char* const kTranslation[] = {
        "EDEN_F32_ADD_TRACK", "EDEN_NX2_GM_COMPETING", "EDEN_NX2_GM_INLINE", "EDEN_NX2_GM_LEGACY", "EDEN_NX2_GM_NATIVE",
        "EDEN_NX2_GM_SPLIT", "EDEN_NX2_LOCAL_ZERO", "EDEN_NX2_TENSOR", "EDEN_NX2_UNDEF_ZERO", "RX_VK_BLOCK_PROBE",
        "RX_VK_FOLLOW_STORES", "RX_VK_GP_TABLE", "RX_VK_GP_TEST", "RX_VK_LOG_BRX", "RX_VK_MARKERS_V205", "RX_VK_MESH_FIRST",
        "RX_VK_MISS_LOG", "RX_VK_NAN_GUARD", "RX_VK_PTR_DIAG"};
    for (const char* name : kTranslation)
        if (const char* v = getenv(name)) {
            const std::string told = std::string(name) + "=" + v;
            add(told.c_str(), told.size() + 1);
        }
    return h ? h : 1;
#endif
}

/// A program translated whole that failed (one a worker still makes is not asked: its answers and info are there)
static bool failed_whole(const Program& p) { return program_made(p) && p.failed; }
/// (given_up) It ran out of memory and was translated again since: another of its key's variants stands for it. It stays where it
/// is, as every program does, for the draws that hold it
static bool given_up(const Program& p) { return p.tried_again; }
/// Whether p, failed, is translated again now: only one that ran out of memory, and not at every draw (d3d_retry.h)
static bool try_again(Program& p, const std::vector<std::unique_ptr<Program>>& variants) {
    if (!p.no_memory_at) return false;
    size_t tries = 1;
    for (const auto& v : variants) tries += v->tried_again;   // (no_memory_at is a worker's while it makes one)
    if (!translate_again(tries, p.no_memory_at, work_clock())) return false;
    p.tried_again = true;
    static std::atomic<int> told{0};
    if (told++ < 60) logf("d3d12: program %016llx ran out of memory (%zu so far): translated again", (unsigned long long)p.key, tries);
    return true;
}

const Program* program_for(const State& s, bool compute, const uint8_t color_types[8], const Program** failed) {
    const auto none = [&](const Program& p) -> const Program* {
        if (failed) *failed = &p;
        return nullptr;
    };
    if (!s.has_prog) return nullptr;
    std::lock_guard<std::mutex> lk(shader_mu);
    Asked* const asked = memos_now.load(std::memory_order_relaxed) & 1 ? asked_slot(s.prog.serial) : nullptr;
    if (asked) {
        st_programs_asked.fetch_add(1, std::memory_order_relaxed);
        if (asked_same(*asked, s, compute, color_types)) {
            st_programs_memo.fetch_add(1, std::memory_order_relaxed);
            for (auto& p : *asked->variants) {
                if (given_up(*p)) continue;
                if (failed_whole(*p)) {
                    if (try_again(*p, *asked->variants)) continue;
                    return none(*p);
                }
                if (still_valid(s, *p)) return p.get();
            }
            // (none of them for this state: translated below, as a miss does)
        }
    }
    const std::vector<Code>& cs = codes_of(s);
    const Code* stage_code[8]{};
    const Code* prim = nullptr;   // (a mesh program's per-primitive output map)
    for (const Code& c : cs) {
        if (c.header_only) prim = &c;
        else if (c.stage >= 0 && c.stage < 8) stage_code[c.stage] = &c;
    }
    if (!compute && stage_code[7]) {   // (a mesh program: its draws are NOP_DRAW_MESH's)
        const uint64_t key = mesh_key(stage_code[6], *stage_code[7], stage_code[1], prim, color_types);
        auto& variants = programs[key];
        if (variants.empty()) progcache_load(key, variants);   // (the variants earlier runs translated, at the key's first want)
        if (asked) asked_keep(*asked, s, 2, color_types, &variants);
        for (auto& p : variants) {
            if (given_up(*p)) continue;
            if (failed_whole(*p)) {   // (one a worker still makes: its answers and info are there)
                if (try_again(*p, variants)) continue;
                return none(*p);
            }
            if (still_valid(s, *p)) return p.get();
        }
        auto p = std::make_unique<Program>();
        p->key = key;
        // (the front end here, the back half on a worker, which keeps the program in the cache: translate_mesh_back)
        translate_mesh_into(*p, s, stage_code[6], *stage_code[7], prim, stage_code[1], color_types);
        if (!p->making && keep_program(*p)) progcache_save(*p);   // (its front end failed: kept as failed, as a back half that fails is)
        variants.push_back(std::move(p));
        Program* made = variants.back().get();
        return made->making || !made->failed ? made : none(*made);
    }
    if (compute ? !stage_code[5] : !stage_code[0]) return nullptr;
    const uint64_t key = compute ? stage_code[5]->key : graphics_key(*stage_code[0], stage_code[1], s.vattr, color_types);
    auto& variants = programs[key];
    if (variants.empty()) progcache_load(key, variants);   // (the variants earlier runs translated, at the key's first want)
    if (asked) asked_keep(*asked, s, compute ? 1 : 3, color_types, &variants);
    for (auto& p : variants) {
        if (given_up(*p)) continue;
        if (failed_whole(*p)) {   // (one a worker still makes: its answers and info are there)
            if (try_again(*p, variants)) continue;
            return none(*p);
        }
        if (still_valid(s, *p)) return p.get();
    }
    auto p = std::make_unique<Program>();
    p->key = key;
    p->compute = compute;
    // (the front end here, the back half on a worker, which keeps the program in the cache once it is whole: translate_back)
    translate_into(*p, s, stage_code[0], stage_code[1], compute ? stage_code[5] : nullptr, color_types);
    if (!p->making && keep_program(*p)) progcache_save(*p);   // (its front end failed: kept as failed, as a back half that fails is)
    variants.push_back(std::move(p));
    // (failed is the worker's while it makes the back half: the callers look once program_made says so)
    Program* made = variants.back().get();
    return made->making || !made->failed ? made : none(*made);
}

void memo_counts(int64_t out[4]) {
    out[0] = st_programs_memo.exchange(0), out[1] = st_programs_asked.exchange(0);
    out[2] = st_answers_memo.exchange(0), out[3] = st_answers_asked.exchange(0);
}

// doc: docs/d3d12.md#35-signing-and-the-cache
/// The skinned models read their bone indices as unsigned integers from attribute 6, or 6 and 7 (inputs 1, 2: RGBA8UI, as the
/// Vulkan back end's seed_program); most of the game's models store attributes 1 and 2 as packed signed normalized 10:10:10:2
/// (kPrepareSnorm: RGB10A2SN, which graphics_key keys apart and unpack_patch decodes). Only the format is set: a draw's offset
/// and stream do not key its program
bool prepare_attributes(int inputs, uint32_t reads, uint32_t vattr[16]) {
    const int bones = inputs & 3;
    const bool snorm = (inputs & kPrepareSnorm) != 0;
    if ((bones >= 1 && !(reads >> 6 & 1)) || (bones >= 2 && !(reads >> 7 & 1)) || (snorm && !(reads & 6u))) return false;   // stamp:     if ((bones >= 1 && !(reads >> 6 & 1)) || (bones >= 2 && !(reads >> 7 & 1)) || (snorm && (reads & 6u) != 6u)) return false;
    for (int i = 0; i < 16; i++) vattr[i] = 0;
    nvn_va_st a{};
    static_assert(sizeof a == sizeof vattr[0], "a vertex attribute's word");
    if (bones) {
        a.fmt = NVN_FORMAT_RGBA8UI;
        std::memcpy(&vattr[6], &a, sizeof a);
        if (bones >= 2) vattr[7] = vattr[6];
    }
    if (snorm) {
        a.fmt = NVN_FORMAT_RGB10A2SN;
        std::memcpy(&vattr[1], &a, sizeof a);
        vattr[2] = vattr[1];
    }
    return true;
}

Prepared prepare_program(const PrepareStage* stages, size_t n, int inputs, std::unique_ptr<Program>* out, uint64_t* key_out, const std::unordered_set<uint64_t>* only) {   // stamp: Prepared prepare_program(const PrepareStage* stages, size_t n, int inputs, std::unique_ptr<Program>* out, uint64_t* key_out) {
    // (each stage by its NVN stage, its code area as far as its control section says: what read_code reads of a draw's)
    const PrepareStage* by[8]{};
    uint32_t ends[8]{};
    for (size_t i = 0; i < n; i++) {
        uint32_t end = 0;
        if (!control_end(stages[i].control, &end) || end > stages[i].code_bytes) return Prepared::kNotOne;
        uint16_t st = 0;   // (control_end: 7 at the most)
        std::memcpy(&st, stages[i].control + 0x56, 2);
        if (by[st]) return Prepared::kNotOne;
        by[st] = &stages[i], ends[st] = end;
    }
    const bool compute = by[5] != nullptr, mesh = by[7] != nullptr;   // (a mesh program: a mesh stage, a task stage if any)
    if (by[2] || by[3] || by[4] || (by[6] && !mesh) || (compute ? by[0] || by[1] || mesh : mesh ? by[0] != nullptr : !by[0]))
        return Prepared::kNotOne;
    const auto header_only = [&](int k) {   // (parse_code's: a graphics header and no code)
        uint32_t len = 0;
        std::memcpy(&len, by[k]->control + 0x38, 4);
        return len <= kAmpereHeader + 16;
    };
    if (mesh) {   // (a header alone is a mesh program's per-primitive map, which keys a draw's (program_for): the list has none)
        for (const int k : {1, 6, 7})
            if (by[k] && header_only(k)) return Prepared::kNotOne;
    } else {
        if (!compute && header_only(0)) return Prepared::kNotOne;
        if (by[1] && header_only(1)) by[1] = nullptr;   // (a draw takes no fragment stage of it either: program_for)
    }
    // (the key first, from the stages' heads, as a draw makes it: a program kept already is only looked up)
    Code head[8];
    for (const int k : {0, 1, 5, 6, 7})
        if (by[k]) {
            head[k].stage = k;
            head[k].key = hash_bytes(by[k]->code, ends[k], hash_bytes(by[k]->control, kControlSize));
            if (k != 5) std::memcpy(head[k].sph, by[k]->code, std::min<size_t>(sizeof head[k].sph, ends[k]));
        }
    uint32_t vattr[16]{};
    if (inputs) {   // (a variant only where it changes what the vertex stage reads: gpu/vk/vk_shader.cpp seed_program)
        if (compute || mesh) return Prepared::kNoVariant;
        uint32_t reads = 0;
        for (size_t g = 0; g < 16; g++) {
            const auto used = header_of(head[0]).vtg.InputGeneric(g);
            if (used[0] || used[1] || used[2] || used[3]) reads |= 1u << g;
        }
        if (!prepare_attributes(inputs, reads, vattr)) return Prepared::kNoVariant;
    }
    static const uint8_t float_outputs[8]{};   // (Shader::AttributeType::Float each)
    const Code* fs_head = by[1] ? &head[1] : nullptr;
    const uint64_t key = compute ? head[5].key
                         : mesh  ? mesh_key(by[6] ? &head[6] : nullptr, head[7], fs_head, nullptr, float_outputs)
                                 : graphics_key(head[0], fs_head, vattr, float_outputs);
    if (key_out) *key_out = key;
    if (only && !only->count(key)) return Prepared::kNoVariant;   // stamp:
    {
        std::lock_guard<std::mutex> lk(shader_mu);
        if (programs.count(key)) return Prepared::kKept;   // (this run's draws translated it, or read it in)
    }
    if (const int has = progcache_has(key)) return has > 0 ? Prepared::kKept : Prepared::kNoCache;
    // (parsed as codes_of parses a draw's)
    Code code[8];
    for (const int k : {0, 1, 5, 6, 7})
        if (by[k]) {
            code[k] = parse_code(by[k]->control, std::vector<uint8_t>(by[k]->code, by[k]->code + ends[k]));
            if (!code[k].ok || code[k].header_only) return Prepared::kFailed;
        }
    auto blank = std::make_unique<State>();
    blank->nvattr = 16;
    std::memcpy(blank->vattr, vattr, sizeof vattr);
    auto p = std::make_unique<Program>();
    p->key = key;
    p->compute = compute;
    p->prepared = true;
    struct Blank {   // (this thread's translation for no draw, while it lasts)
        explicit Blank(const uint8_t* cs) { blank_state = true, pointer_questions = 0, cs_layout_assume(cs); }
        ~Blank() { blank_state = false, pointer_questions = 0, cs_layout_assume(nullptr); }
    };
    bool asked = false;
    {
        const Blank b{compute ? by[5]->control : nullptr};
        if (mesh)
            translate_mesh_into(*p, *blank, by[6] ? &code[6] : nullptr, code[7], nullptr, by[1] ? &code[1] : nullptr,
                                float_outputs);
        else
            translate_into(*p, *blank, compute ? nullptr : &code[0], by[1] ? &code[1] : nullptr, compute ? &code[5] : nullptr,
                           float_outputs);
        asked = pointer_questions != 0;
    }
    if (!p->making) return asked ? Prepared::kAsksState : Prepared::kFailed;
    *out = std::move(p);
    return Prepared::kQueued;
}

uint32_t stage_reads(const PrepareStage& s) {   // stamp:
    Code c;   // stamp:
    if (s.code_bytes < sizeof c.sph) return 0;   // stamp:
    std::memcpy(c.sph, s.code, sizeof c.sph);   // stamp:
    uint32_t reads = 0;   // stamp:
    for (size_t g = 0; g < 16; g++) {   // stamp:
        const auto used = header_of(c).vtg.InputGeneric(g);   // stamp:
        if (used[0] || used[1] || used[2] || used[3]) reads |= 1u << g;   // stamp:
    }   // stamp:
    return reads;   // stamp:
}   // stamp:
bool stage_head(const PrepareStage& s, StageHead* out) {   // stamp:
    uint32_t end = 0, len = 0;   // stamp:
    uint16_t st = 0;   // stamp:
    if (!control_end(s.control, &end) || end > s.code_bytes) return false;   // stamp:
    std::memcpy(&len, s.control + 0x38, 4), std::memcpy(&st, s.control + 0x56, 2);   // stamp:
    *out = {};   // stamp:
    out->stage = len <= kAmpereHeader + 16 ? -1 : (int32_t)st;   // stamp:
    out->key = hash_bytes(s.code, end, hash_bytes(s.control, kControlSize));   // stamp:
    static_assert(sizeof out->sph == sizeof(Shader::ProgramHeader));   // stamp:
    std::memcpy(out->sph, s.code, std::min<size_t>(sizeof out->sph, end));   // stamp:
    return true;   // stamp:
}   // stamp:
uint64_t drawn_key(const StageHead& vs, const StageHead* fs, const uint32_t vattr[16], const uint8_t types[8]) {   // stamp:
    Code v, f;   // stamp:
    v.key = vs.key, std::memcpy(v.sph, vs.sph, sizeof v.sph);   // stamp:
    if (fs) f.key = fs->key, std::memcpy(f.sph, fs->sph, sizeof f.sph);   // stamp:
    return graphics_key(v, fs ? &f : nullptr, vattr, types);   // stamp:
}   // stamp:

bool program_made(const Program& p) {
    return job_done(p.making);
}

void program_wait(const Program& p) {
    if (job_done(p.making)) return;
    const int64_t t0 = work_clock();
    const Waiting why("the replay waits for the translation of program", p.key);
    job_wait(p.making);
    work_add(kWorkWaitProgram, work_clock() - t0);
}

bool program_has_code(const State& s, uint64_t key) {   // stamp:
    std::lock_guard<std::mutex> lk(shader_mu);   // stamp:
    const std::vector<Code>& of = codes_of(s);   // stamp:
    return std::any_of(of.begin(), of.end(), [key](const Code& c) { return c.key == key; });   // stamp:
}   // stamp:

void program_released(const nvn_prog* p) {
    if (!p) return;
    std::lock_guard<std::mutex> lk(shader_mu);
    codes.erase(p->serial);
}

void shader_stats(int64_t* translated, int64_t* failed) {
    if (translated) *translated = st_translated.load();
    if (failed) *failed = st_failed.load();
}

std::vector<uint32_t> blocks_labels() {
    std::lock_guard<std::mutex> g(blocks_mu);
    return blocks_labels_now;
}

std::vector<Probe> blocks_probes() {
    std::lock_guard<std::mutex> g(blocks_mu);
    return blocks_probes_now;
}

}  // namespace d3d
