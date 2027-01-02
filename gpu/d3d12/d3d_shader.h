// (longshot) The Direct3D 12 back end's programs (d3d_shader.cpp): an NVN2 program's stages translated by Eden's recompiler to
// SPIR-V with the D3D12 profile, then to DXIL by Mesa's spirv_to_dxil, and what the draws need of them (d3d_draw.cpp). The plan
// is docs/d3d12.md, sections 3 and 4.
//
// Registers: each stage's descriptors get registers of their own class, from 0 and none overlapping (Eden gives a Vulkan binding
// to an array as a whole, and spirv_to_dxil takes a binding for a register: the overlaps that failed 6 fragment stages in the
// measurements), each class in a register space of its own (kClassSpace). A combined texture's sampler takes the same number
// as its texture. The push block is b0 in space 30, Mesa's runtime data b0 in space 31 (the root signature's root constants).
#pragma once
#include <memory>
#include <string>
#include <unordered_set>   // stamp:
#include <vector>

// (Eden's headers before windows.h, whose macros name some of its identifiers)
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/shader_info.h"

#include "d3d_code.h"
#include "d3d_internal.h"

namespace d3d {

enum RegClass : uint8_t { kCbv, kSrv, kUav, kSampler, kClasses };
constexpr uint32_t kPushSpace = 30, kRuntimeSpace = 31;
/// Each class's register space: the descriptor set its variables get (spirv_to_dxil takes the set for the space). One space for
/// all crashed Mesa's spirv_to_dxil (mesa-26.2.6) on a vertex stage with a uniform buffer and a storage buffer at the same set
/// and binding, as registers of two classes from 0 are. A combined texture's sampler is in its texture's space
constexpr uint32_t kClassSpace[kClasses] = {0, 1, 2, 1};   // CBV, SRV, UAV, sampler
constexpr uint32_t kPushWords = 24;   // (Eden's push block: rescaling or render area, page table, mesh words; 88 bytes at most)

struct Stage {
    int nvn_stage = 0;           // 0 vertex, 1 fragment, 5 compute, 6 task, 7 mesh: what its banks are read for
    Shader::Info info;
    std::vector<uint8_t> c1;     // its own constants (the code area's tail)
    SharedCode dxil;             // the DXIL container, its hash the BYPASS value (kept once for the stages it is the same in)
    // each of Eden's descriptors' first register, in its lists' order (an array's elements follow it); kNoReg: Eden
    // declared nothing for it
    static constexpr uint16_t kNoReg = 0xFFFF;
    std::vector<uint16_t> cbuf_reg, ssbo_reg, texbuf_reg, imgbuf_reg, tex_reg, img_reg;
    uint16_t count[kClasses]{};   // registers used, by class: what its tables cover
    bool push = false;            // it reads the push block
    bool runtime_data = false;    // it reads Mesa's runtime data
    bool storage_atomics = false; // it has atomics on storage buffers (Eden's float adds among them: compare-and-swap loops)
    bool wave16_safe = false;     // fragment subgroup ops proven invariant between 16- and 32-lane hardware waves
};

/// One entry of a DXIL input signature (ISG1). system is the DXIL signature's system-value kind.
struct InputSignature {
    std::string name;
    uint32_t index = 0;
    uint32_t system = 0;
    uint32_t reg = 0;
};
/// The input signature of a stage's DXIL: semantic names, indices and system-value kinds.
bool dxil_input_signature(const std::vector<uint8_t>& dxil, std::vector<InputSignature>& out);

struct Program {
    uint64_t key = 0;
    bool compute = false, failed = false;
    std::vector<Stage> stages;   // compute: one; graphics: vertex, then fragment if any
    // (longshot, compute rasteriser) The fragment stage as a compute shader, when the wrapper compiled it.
    // Its info/registers are the graphics fragment's plus the wrapper's buffers; dxil is the compute module.
    Stage compute_fragment;
    uint32_t workgroup[3]{1, 1, 1};
    // (longshot) A compute stage whose guest 32-lane subgroup operations were lowered to
    // workgroup shared memory for the wave16 renderer (d3d_compute_warp.cpp).
    bool compute_emulated = false;
    // What the translator was told about the bound textures when it asked (most texture instructions carry their type): the
    // variant stands while the textures still answer the same
    struct Answer {
        uint16_t stage, desc;
        uint8_t type;   // Shader::TextureType | 0x80 when the format is integer
        bool image;
    };
    std::vector<Answer> answers;
    // (the vertex stage's input signature: per attribute location read, its register; from the DXIL, d3d_draw.cpp's input layout)
    uint32_t vertex_inputs = 0;   // a bit per location
    mutable void* pipelines = nullptr;   // (d3d_draw.cpp's, by state key)
    // A mesh program (NVN2's task and mesh stages): Eden's compute fallback (docs/d3d12.md section 7). mesh_cs: the task stage if
    // it has one, then the mesh stage, as compute shaders that write their outputs to a records buffer, a record a primitive
    // corner; stages: a vertex stage made to read one record a vertex, then the fragment stage if any
    bool mesh = false;
    std::vector<Stage> mesh_cs;
    bool mesh_task = false;            // (mesh_cs[0] is a task stage)
    uint32_t mesh_task_threads = 1;    // (its threads: task workgroup w starts the mesh slots w * threads + i)
    uint32_t mesh_payload_words = 0;   // (a task workgroup's payload)
    int mesh_prim = 4;                 // (the NVN primitive the records are drawn as: 0 points, 1 lines, 4 triangles)
    // (RX_D3D12_GP_TABLE=4) Its stages as the search translates their global loads (mode 0's code, S), beside stages as the
    // table alone does (mode 1's, T): one for each of stages, with S's DXIL where its code differs from T's and T's where not,
    // the registers T's (checked equal). Empty: no stage's code differs, T is S. A draw whose bindings the table does not give
    // draws with these (d3d_draw.cpp push_block says which). mesh_cs_search: the same for a mesh program's mesh_cs (its
    // fallback's task and mesh stages). search_failed: S does not translate, or binds other registers: such a draw is left out
    std::vector<Stage> search, mesh_cs_search;
    bool search_failed = false;
    // The back half of its translation (each stage's SPIR-V, then Mesa's DXIL) while a worker makes it (docs/d3d12.md section
    // 3.6). Until program_made, only what the front end made is read: key, compute, workgroup, answers, and its stages'
    // nvn_stage, info and c1, and a mesh program's mesh fields and its mesh_cs stages' nvn_stage, info and c1; the rest (DXIL,
    // registers, vertex_inputs, failed, search, mesh_cs_search) is the worker's. Null: one read from the cache, or one whose
    // front end failed
    JobRef making;
    // The preparation's (prepare_program): translated for no draw, with nothing bound. Kept when whole; a failure is neither
    // kept nor logged nor counted (a draw's state may translate it), nor is its time the game's
    bool prepared = false;
    // When its translation ran out of memory (work_clock; 0: it did not), and whether it has been translated again since
    // (d3d_retry.h). Not in the cache's records: such a failure is not kept
    int64_t no_memory_at = 0;
    bool tried_again = false;
};
/// RX_D3D12_GP_TABLE: how a global load is translated (docs/d3d12.md section 3.8). 0 the search in every draw; 1 the table
/// alone (a timing bound); 3 both ways in one program, the draw's pushed bit choosing; 4 two programs (T the table alone, S
/// the search: Program::search and mesh_cs_search), the draw's pipeline choosing
int gp_table_mode();
/// (RX_D3D12_COMPUTE_TABLE_ALONE) Whether compute programs' global loads read the guest page table alone, with no search
bool compute_table_alone();
/// Whether p's translation is whole: its DXIL and the rest can be read (failed among them)
bool program_made(const Program& p);
/// Done when it returns (its back half made here if no worker has started it): the replay's wait counted in kWorkWaitProgram
void program_wait(const Program& p);
/// (d3d_draw.cpp; translate_back and translate_mesh_back, as a program's translation ends, before program_made says so) A compute
/// program's pipeline started then, for the dispatch that asks for it later, and a mesh program's task and mesh stages' for its
/// mesh draws. RX_D3D12_COMPUTE_EARLY=0: those start them
void pipelines_early(const Program& p);
/// (d3d_draw.cpp; d3d_prepare.cpp, with no game running) The root signatures every pipeline is made with, made once
bool roots_ready();
/// How many pipelines earlier runs took long to make (warm_make's); the pipeline of st, a compute, task or mesh stage of p, made on a
/// worker for the game to take. null: left out, as the game's own would be
size_t pipelines_slow();
JobRef pipeline_ahead(std::shared_ptr<const Program> p, const Stage& st, const std::function<void(MadeAhead)>& made);
/// (a worker) The same, made here
MadeAhead stage_ahead(const Program& p, const Stage& st);

/// The program variant for the bound state, translated now if it is new (null: none bound, or it does not translate).
/// color_types: the render targets' Shader::AttributeType (Float, SignedInt, UnsignedInt), for the fragment outputs. failed: null
/// for a program that does not translate, that program is put there (what its front end found of it is whole)
const Program* program_for(const State& s, bool compute, const uint8_t color_types[8], const Program** failed = nullptr);
/// Whether the bound program has the stage whose code has this key (the Vulkan back end's program_code_keys)
bool program_has_code(const State& s, uint64_t key);   // stamp:
/// (rings_line) RX_D3D12_MEMOS' counts since the last call: programs found in the memo, asked; answers found, asked
void memo_counts(int64_t out[4]);
void program_released(const nvn_prog* p);
/// A compute program of the back end's own from its SPIR-V (gpu/vk/shaders): registers by class as the game's stages get them,
/// from 0 in each class's space (a combined texture's sampler at its texture's number), the push block as theirs
// (nvn_stage: 5; or 0 and 1, a vertex and a fragment stage of its own, each a program of one stage)
bool builtin_program(const uint32_t* spirv, size_t words, Program& p, std::string& why, int nvn_stage = 5);   // stamp: bool builtin_program(const uint32_t* spirv, size_t words, Program& p, std::string& why);
/// The same for a vertex or a fragment stage (d3d_effects.cpp): its DXIL and the registers it was given
bool builtin_stage(std::vector<uint32_t> spirv, bool vertex, Stage& st, std::string& why);   // stamp:
/// A word of a stage's constant bank: c0 / c2 the driver's banks, c1 its own constants, c3.. its uniform buffers
uint32_t stage_cbuf_word(const State& s, const Stage& st, uint32_t index, uint32_t offset);
/// The handle a texture or image descriptor names for element k: its constant words, or its handle program's
template <class D>
uint32_t handle_of(const State& s, const Stage& st, const D& d, uint32_t k);
uint32_t stage_handle(const State& s, const Stage& st, uint32_t program, uint32_t element);
Shader::TextureType texture_type_of(int nvn_target);
Shader::AttributeType attribute_type_of(uint32_t vattr);   // a vertex attribute's type as the vertex stage reads it
void shader_stats(int64_t* translated, int64_t* failed);
/// (d3d_shader.cpp) The translator's per-run settings (the profile's switches, the mesh fallback's shared-warp mode):
/// call before deciding a mesh fallback records buffer's size or reading the mesh shared-warp counters.
void translator_init();
/// What the program cache is good for: the translator's sources (LONGSHOT_D3D12_SHADER_STAMP, gpu/d3d12/build.py), what it is
/// told of the GPU and the environment, Mesa's DLL, the layouts the records keep as they lie. 0: no cache (no Mesa, or a switch
/// that patches the translation or dumps it as it is made)
uint64_t translator_stamp();
/// (d3d_progcache.cpp, shader_mu held) The kept variants of key not read in yet, read in to variants (each record once): the
/// programs earlier runs translated
void progcache_load(uint64_t key, std::vector<std::unique_ptr<Program>>& variants);
/// (any thread, the device there) The file opened and its records listed: tens of thousands once the whole list is prepared, seconds the
/// first draw would wait
void progcache_open();
/// A program just translated, whole, kept for the next runs (on a worker, as its translation's back half ends; the file has a
/// lock of its own)
void progcache_save(const Program& p);
/// (d3d_prepare.cpp) Whether the file has a record of key not read in yet (1), none (0), or there is no file to keep one (-1:
/// the cache off or not opened)
int progcache_has(uint64_t key);
/// (d3d_prepare.cpp) The kept variants of key, read for something else than a draw: the draw that wants them still finds them
std::vector<std::unique_ptr<Program>> progcache_peek(uint64_t key);

/// A stage of the game's shader list (d3d_prepare.cpp): its control section and its code area, as the list has them
struct PrepareStage {
    const uint8_t* control = nullptr;   // (kControlSize bytes)
    const uint8_t* code = nullptr;
    uint32_t code_bytes = 0;
};
/// (d3d_drawlist.cpp) What a draw's program key takes of a vertex or fragment stage of the shader list: its own key and its header.
/// stage -1: a header and no code. false: not a stage
struct StageHead {   // stamp:
    uint64_t key;   // stamp:
    int32_t stage, pad;   // stamp:
    uint8_t sph[80];   // stamp:
};   // stamp:
bool stage_head(const PrepareStage& s, StageHead* out);   // stamp:
/// graphics_key of a draw with these stages (fs null: none), vertex attributes and colour outputs (Shader::AttributeType)
uint64_t drawn_key(const StageHead& vs, const StageHead* fs, const uint32_t vattr[16], const uint8_t types[8]);   // stamp:
/// What prepare_program did with a program of the list
enum class Prepared {
    kQueued,      // translated: its back half on a worker (*out), kept in the program cache once whole
    kKept,        // the cache has its key, or this run's draws have it
    kNoVariant,   // the variant asked for reads nothing the plain one does not (no attribute 6, or 7, read; neither 1 nor 2
                  // for kPrepareSnorm; a compute or mesh program)
    kFailed,      // a stage does not parse, or its front end fails with nothing bound: left to play
    kAsksState,   // it asks whether a constant-buffer word holds a storage buffer's address, which only a draw's state answers
    kNotOne,      // not a program this back end draws: a stage cut short or twice, no vertex, compute or mesh stage, other
                  // stages; a mesh program with a per-primitive map (a header alone: a draw's key has it)
    kNoCache,     // the program cache is off or did not open: nothing to keep it in
};
/// prepare_program's `inputs` bit for vertex attributes 1 and 2 as RGB10A2SN (with 0 to 2, the bone indices' variants)
constexpr int kPrepareSnorm = 4;
/// prepare_program's vertex attributes (vattr: 0 each, read as float, but those the variant sets) for the variant `inputs` of
/// a vertex stage that reads the generic attributes `reads` (a bit each). False: it reads nothing its plain one does not
bool prepare_attributes(int inputs, uint32_t reads, uint32_t vattr[16]);
/// (d3d_prepare.cpp's thread) A program of the shader list (its n stages) translated as a draw with nothing bound would
/// translate it, unless the cache or this run has it: float colour outputs and vertex inputs, but for inputs 1 (attribute 6
/// as RGBA8UI) and 2 (6 and 7): the skinned models' bone indices, and with kPrepareSnorm attributes 1 and 2 as RGB10A2SN
/// (prepare_attributes); each texture as its stage reads it, which still_valid
/// checks at play; for a compute stage, c0's uniform and storage buffer tables as its control section lays them out, which
/// hold buffers' addresses in play; a mesh program with no per-primitive map, as the game's list has them. kQueued: *out's
/// back half is on a worker, kept in the cache once whole; let it go once program_made says so. *key: its key, when it has one.
/// only: kNoVariant for a key that is not among them
Prepared prepare_program(const PrepareStage* stages, size_t n, int inputs, std::unique_ptr<Program>* out, uint64_t* key = nullptr, const std::unordered_set<uint64_t>* only = nullptr);   // stamp: Prepared prepare_program(const PrepareStage* stages, size_t n, int inputs, std::unique_ptr<Program>* out, uint64_t* key = nullptr);
/// The generic vertex attributes a vertex stage reads, as its header says: a bit each
uint32_t stage_reads(const PrepareStage& s);   // stamp:

template <class D>
uint32_t handle_of(const State& s, const Stage& st, const D& d, uint32_t k) {
    if constexpr (requires { d.handle_program; }) {
        if (d.handle_program != ~0U) return stage_handle(s, st, d.handle_program, k);
    }
    const uint32_t step = 1u << d.size_shift;
    uint32_t h = stage_cbuf_word(s, st, d.cbuf_index, d.cbuf_offset + k * step);
    if constexpr (requires { d.has_secondary; }) {
        if (d.has_secondary)
            h = (h << d.shift_left) |
                (stage_cbuf_word(s, st, d.secondary_cbuf_index, d.secondary_cbuf_offset + k * step) << d.secondary_shift_left);
        else if (d.shift_single_word) h <<= d.shift_left;   // stamp:
    }
    return h;
}

}  // namespace d3d
