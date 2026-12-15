// The Vulkan back end's shared state (gpu/vk).
#pragma once

#include <cstdint>
#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "vk_loader.h"
#include "vk_api.h"
#ifndef LONGSHOT_ENV_H   // (env_on: the switches' one rule)
#include "compat/longshot_env.h"
#endif
#include "device_policy.h"
#include "gpu_choice.h"

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#define LONGSHOT_RDTSC() ((uint64_t)__rdtsc())
#define LONGSHOT_PAUSE() _mm_pause()
#elif defined(__x86_64__) || defined(__i386__)
#include <x86intrin.h>
#define LONGSHOT_RDTSC() ((uint64_t)__rdtsc())
#define LONGSHOT_PAUSE() _mm_pause()
#endif

typedef struct VmaAllocation_T* VmaAllocation;   // (vk_mem_alloc.h's handle)

namespace mkwvk {

extern std::vector<std::string> gpu_device_names;
extern std::vector<gpu_choice::Card> gpu_device_cards;   // (the same GPUs' models, for the row's saved card: gpu_choice.h)
extern const MkwVkHost* host;
void logf(const char* fmt, ...);
// (longshot) A line at another level than info, as host/hos.h's hos_log_at: "[trace] " leads its text, after the host's thread tag
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };
void logf_at(LogLevel level, const char* fmt, ...);
void new_refused();                       // (vk_main.cpp: the renderer's new_handler)
void new_refuse_test(int64_t presents);   // (vk_main.cpp: HOS_TEST_ALLOC_REFUSE's allocation, at the replay's present)
void queue_flush_locked();   // (vk_replay.cpp, batch_submits: held submits out; dev.present_mu held)
void queue_flush();          // (the same, taking dev.present_mu)
bool replay_flush_upload(VkCommandBuffer& cur);   // (vk_replay.cpp: submits the recording's upload command buffer chunk and advances cur)
void replay_upload_begin();                       // (vk_replay.cpp: lazily begins the recording's upload command buffer before its first command)
int part_adaptive_mode();                         // (vk_main.cpp, RX_VK_PART_ADAPTIVE: 0 off, 1 on, 2 check; HOS_AB-wired)
void part_adaptive_close();                       // (vk_replay.cpp: logs RX_VK_PART_ADAPTIVE=check summary at window close)
// (longshot) held submits out, then vkDeviceWaitIdle with the present queue's lock taken too (dev.present_mu held): the device's
// every queue is synchronized by the host around it
void device_wait_idle_locked();
bool device_idle_for_probe_locked();
// (longshot) why the swapchain is SDR though the Insert menu's HDR is on (Device::hdr_sdr_why): no VK_EXT_swapchain_colorspace;
// HDR off in Windows' display settings; HDR on there but the driver lists no HDR10 surface
// (docs/user/common-issues.md); the display lists none and the system's setting is not known (Linux, or a Windows that doesn't say);
// the Headset row on (vk_headset.h on: its picture is the SDR one).
// hdr_sdr_count: how many, for the log's and the menu's line for each
enum HdrSdrWhy : int { hdr_sdr_none, hdr_sdr_no_extension, hdr_sdr_os_off, hdr_sdr_driver, hdr_sdr_unknown, hdr_sdr_headset, hdr_sdr_count };

/// (longshot) What a queue's lock tells the recorder thread (vk_recorder.h queue_lock_event, installed by vk_replay.cpp; null:
/// nothing, as in the checks): 0 before the lock is taken (lock(), not try_lock()), 3 when it is held by another and the thread
/// blocks for it, 1 once it is taken, 2 before it is let go
inline void (*queue_lock_hook)(int phase, bool settles) = nullptr;
/// (longshot) A queue's lock: a std::mutex that says when it is taken and let go (queue_lock_hook). With RX_VK_RECORDER_PARTS the
/// recorder thread makes a part's submit under dev.present_mu itself: a thread about to take that lock first waits until the parts
/// handed to the recorder are submitted (settles: the queue's order), and a thread holding any queue lock never waits for a
/// recorder that waits for it (docs/dev/reference/threads.md, The hand-off by part)
struct QueueMutex {
    std::mutex m;
    const bool settles = true;
    QueueMutex() = default;
    explicit QueueMutex(bool s) : settles(s) {}
    void lock() {
        if (queue_lock_hook) queue_lock_hook(0, settles);
        if (!m.try_lock()) {
            if (queue_lock_hook) queue_lock_hook(3, settles);
            m.lock();
        }
        if (queue_lock_hook) queue_lock_hook(1, settles);
    }
    /// (no wait for the parts: a try is not to block. Its caller waits for them itself where the queue's order needs it:
    /// vk_dlssg.cpp dlssg_shutdown, before its tries)
    bool try_lock() {
        if (!m.try_lock()) return false;
        if (queue_lock_hook) queue_lock_hook(1, settles);
        return true;
    }
    void unlock() {
        if (queue_lock_hook) queue_lock_hook(2, settles);
        m.unlock();
    }
};

/// (vk_draw.cpp) this thread is running a native mesh draw's compute fallback for the ray tracing scene's capture alone
/// (vk_rt.h scene_mesh_capture_wanted): the program pick takes the fallback variant whatever the run's mode
extern thread_local bool mesh_fallback_forced;
struct Device {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDeviceFeatures features{};
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    // extensions in use
    bool mesh_shader = false, mesh_queries = false, external_memory_host = false, external_memory_fd = false, dma_buf_import = false, pipeline_library = false,
         graphics_pipeline_library = false, custom_border_color = false, dynamic_state3 = false,
         depth_clip_control = false, null_descriptor = false, index_uint8 = false, push_descriptor = false,
         conditional_rendering = false, occlusion_precise = false, host_query_reset = false, provoking_vertex = false, vertex_divisor = false, stencil_export = false, memory_budget = false,
         checkpoints = false,   // (RX_VK_CHECKPOINTS: VK_NV_device_diagnostic_checkpoints)
         buffer_marker = false, // (RX_VK_CHECKPOINTS=1 without the NV extension: VK_AMD_buffer_marker, AMD and Intel)
         device_fault = false,  // (VK_EXT_device_fault: what a lost device faulted on)
         sparse_images = false, // (sparse resident 2D images on the queue: the terrain's huge arrays)
         sparse_buffers = false, // (sparse-bound buffers on the queue: a pool imported as several dma-bufs)
         view_2d_of_3d = false, // (VK_EXT_image_2d_view_of_3d: a 3D texture a 2D sample instruction reads)
         memory_priority = false, // (VK_EXT_memory_priority with its feature, asked for by RX_VK_MEMORY_PRIORITY: vk_vma.cpp)
         coop_matrix = false,   // (VK_KHR_cooperative_matrix with its feature)
         native_mma = false,    // (HMMA on it: the cooperative matrix test passed, vk_coopmat.cpp)
         // (longshot) VK_VALVE_shader_mixed_float_dot_product with shaderMixedFloatDotProductFloat16AccFloat32: the software
         // multiplies' Dot2 form (mma_software.h; v_dot2_f32_f16 on RADV, RDNA 2 and later)
         mixed_dot_f16 = false,
         maintenance5 = false;  // (VK_KHR_maintenance5 with A1B5G5R5 sampled and rendered to: NVN's RGB5A1 as is)
    bool float_atomic_add = false;   // (longshot) VK_EXT_shader_atomic_float's shaderBufferFloat32AtomicAdd: the translator's float adds
    bool eds3_polygon = false, eds3_clamp = false, eds3_blend = false, eds3_a2c = false;
    bool swapchain_colorspace = false;   // (longshot) VK_EXT_swapchain_colorspace: HDR10 surfaces are listed
    bool hdr = false;                    // (longshot) the swapchain is HDR10 (ST 2084, Rec. 2020): framegen_hdr writes it
    // (longshot) why it is SDR with HDR on, for the log and the menu's hint: written by create_swapchain and read by the menu on
    // the presenting thread both (record_overlays), as hdr is
    HdrSdrWhy hdr_sdr_why = hdr_sdr_none;
    bool mesh_fallback = false;   // (longshot) no VK_EXT_mesh_shader: task and mesh programs as compute shaders (vk_shader.cpp)
    bool task_mesh_fallback = false;
    bool mesh_only_fallback = false;   // (the Windows RDNA 2 workaround includes mesh-only programs)
    bool mesh_capable = false;    // (longshot) the card has task and mesh shaders, whatever the Mesh shaders mode this run uses
                                  // (mesh_shader): the Quality preset Auto (this PC)'s tier, vk_main.cpp auto_profile
    bool uses_mesh_fallback(bool has_task) const {
        return mesh_fallback || (task_mesh_fallback && (has_task || mesh_only_fallback)) || mesh_fallback_forced;
    }
    VkPhysicalDeviceVulkan12Features vk12{};
    VkPhysicalDeviceVulkan13Features vk13{};
    VkPhysicalDeviceFloatControlsProperties float_controls{};   // (the float execution modes shaders may declare: make_profile)
    VkShaderStageFlags subgroup_stages = 0;   // (subgroupSupportedStages: the stages subgroup operations may be used in)
    VkShaderStageFlags sg32_stages = 0;   // (stages that run at 32 lanes when asked: the size the translated programs assume)
    uint32_t subgroup_min = 0;            // (the fewest lanes a stage can be held to: fallback_lanes.h)
    uint32_t subgroup_size = 32, subgroup_max = 32;   // (the lanes a stage not pinned runs at, and the most it can have)
    uint32_t max_workgroup_subgroups = 0;   // (maxComputeWorkgroupSubgroups: a workgroup held to 32 lanes has at most 32 times this)
    uint32_t max_mesh_groups = UINT32_MAX;   // (the workgroups {x, 1, 1} a native mesh draw may ask for: sim_turf_max_records)
    VkDriverId driver_id{};
    bool radv_gcn = false;   // (longshot) RADV on a GCN 1-4 card (GFX6-8: RX 400/500, R9 2xx/3xx/Fury): fallback_size_policy.h
    // (longshot) what create_device learnt of this PC and the defaults it gets by it (device_policy.h); driver is what facts'
    // driver_info points into. Here and not in vk_state.h, which is part of the translator's stamp
    VkPhysicalDeviceDriverProperties driver{};
    DeviceFacts facts{};
    DevicePolicy policy{};
    uint32_t max_push_descriptors = 0;
    uint32_t max_vertex_divisor = 0;   // (maxVertexAttribDivisor, with dev.vertex_divisor)
    // no window (HOS_HEADLESS): presents go to an image of their own, which RX_VK_SHOTS can write out
    bool offscreen = false;
    // the window
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    uint64_t swapchain_generation = 0;   // (under the presentation lock)
    VkFormat swap_format = VK_FORMAT_UNDEFINED;
    VkExtent2D swap_extent{};
    std::vector<VkImage> swap_images;
    // (longshot) how many of its images may be held acquired at once with no acquire timeout: the count less the surface's
    // minImageCount (the Vulkan spec's limit). vk_framegen.cpp's present ahead holds two
    std::atomic<uint32_t> swap_spare{0};
    // (longshot) present_image's frame slots while frame generation runs, as create_swapchain made the chain for frame
    // generation's sets (present_slots_for: 3, or a slot per frame of two sets where the chain is made for two)
    std::atomic<uint32_t> swap_slots{3};
    std::vector<VkImageView> swap_views;   // (longshot) a view of each, for the painter's overlays (VK_NULL_HANDLE: none)
    VkFormat swap_view_format = VK_FORMAT_UNDEFINED;   // (their format: the UNORM one of an sRGB swapchain when it can be)
    bool swap_mutable = false;   // (VK_KHR_swapchain_mutable_format: an sRGB swapchain's images viewed as UNORM)
    std::vector<VkSemaphore> swap_rendered;   // present waits belong to acquired images, not frame slots
    QueueMutex present_mu;   // (the swapchain: presents and resizes; the replay's queue's submits)
    std::atomic<uint64_t> swap_resize{0};   // (a new window size, width << 32 | height: the next present makes the swapchain)
    // (longshot) the window is closing (mkwvk_close_asked, host/display.c, host/posix/display_sdl.c): the close retires the
    // swapchain itself and drains every presenter, so after that there is nothing to present to and present_image must not
    // make a new chain. Only a close sets this (a window closed by the compositor's own death takes the lost-surface path)
    std::atomic<bool> closing{false};
    // (longshot) a queue of a compute family for vkQueuePresentKHR alone (vk_main.cpp create_device).
    // VK_NULL_HANDLE: presents go on `queue` under present_mu. Its own lock: taken after present_mu, never before it
    VkQueue present_queue = VK_NULL_HANDLE;
    bool present_queue_supported = false;
    QueueMutex present_queue_mu{false};
    uint32_t present_family = 0;   // (present_queue's family, the swapchain's images shared with it)
    // (longshot) the presenter thread's use of the swapchain (vk_replay.cpp presenter_loop): held over its present call, which it
    // makes on the presents' own queue under that queue's lock (present_mu or present_queue_mu), so taken after both, never before
    QueueMutex presenter_queue_mu{false};
    bool present_wait = false;   // (VK_KHR_present_id + VK_KHR_present_wait enabled: the presenter waits for each present to be shown)
    VkPresentModeKHR swap_mode = VK_PRESENT_MODE_FIFO_KHR;   // (the swapchain's present mode, as made)
};
extern Device dev;

/// (longshot) Windows Intel's compiler (igvk64, UHD and Arc) faults when two threads hand it shaders at once (four compute
/// pipelines can freeze the PC; on a UHD, a read of address 0x170 inside igvk64 during the first scene's compiles, outside
/// guarded_graphics). One thread enters vkCreateShaderModule and vkCreate*Pipelines.
/// Other vendors, and Intel on other systems, are not held. The Intel shader compiles row's Side by side, its Auto on
/// the Arc B-series (intel_compiles.h: where side by side was measured): side by side.
/// ask: a create that compiles nothing (VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT), on the replay thread so a
/// draw or dispatch never waits for a compile. It never waits here either: while a worker holds the gate, busy is set and
/// the caller answers VK_PIPELINE_COMPILE_REQUIRED (cold) without asking the driver.
/// (The UHD's 0x170 read was the pipeline cache's data fetched beside builds, #252, which pcache_fetch_lock keeps apart
/// on its own: the preparation's graphics builds pass the gate on Auto from driver 101.9175, IntelPrepareLane below.)
bool intel_compiles_side_by_side();   // (gpu/vk/settings/: the row as this run started with it)
bool intel_quick_compute();   // (gpu/vk/settings/: the Intel quick compute builds row, as it is now: vk_draw.cpp compute_optimize)
inline bool intel_gate_on() {
#ifdef _WIN32
    static const bool on = [] {
        if (dev.props.vendorID == 0x8086 && intel_compiles_side_by_side())   // (said once: which it is shows in every log)
            logf("vk: Intel's compiler is entered side by side (Intel shader compiles row: Side by side, its Auto on the Arc "
                 "B-series)");
        return !intel_compiles_side_by_side() && dev.props.vendorID == 0x8086;
    }();
    return on;
#else
    return false;
#endif
}
/// (longshot) The shader preparation's threads (vk_draw.cpp prepare_run, precompile_warm, precompile_run) while they build:
/// where intel_prepare_open, their graphics pipelines and shader modules pass the gate side by side (intel_compiles.h
/// intel_prepare_side_by_side_chosen: on Auto from driver 101.9175, #1706, #2011). Their compute pipelines still take it
inline thread_local bool intel_prepare_lane_on = false;
struct IntelPrepareLane {
    bool was = intel_prepare_lane_on;
    explicit IntelPrepareLane(bool on = true) { intel_prepare_lane_on = was || on; }   // (on false: as it was)
    ~IntelPrepareLane() { intel_prepare_lane_on = was; }
    IntelPrepareLane(const IntelPrepareLane&) = delete;
    IntelPrepareLane& operator=(const IntelPrepareLane&) = delete;
};
bool intel_prepare_side_by_side();   // (settings/intel.cpp: the row as this run started with it, the GPU and its driver)
/// Whether the preparation's graphics builds pass a gate that is on (said once)
inline bool intel_prepare_open() {
    static const bool open = [] {
        const bool o = intel_gate_on() && intel_prepare_side_by_side();
        if (o)
            logf("vk: Intel's compiler is given the shader preparation's graphics pipelines side by side (Intel shader "
                 "compiles row: Auto, driver 101.9175 or newer); its compute pipelines and play one at a time");
        return o;
    }();
    return open;
}
struct IntelDriverGate {
    std::unique_lock<std::mutex> hold;
    bool busy = false;
    /// prepare_ok: a graphics pipeline or a shader module, which a preparation thread builds side by side where
    /// intel_prepare_open (never a compute pipeline)
    explicit IntelDriverGate(bool ask = false, bool prepare_ok = false) {
        if (!intel_gate_on()) return;
        if (prepare_ok && intel_prepare_lane_on && intel_prepare_open()) return;
        static std::mutex mu;
        static std::once_flag once;
        std::call_once(once, [] {
            logf("vk: Intel's compiler is entered by one thread (the Intel shader compiles row: Side by side)");
        });
        if (ask) {
            hold = std::unique_lock<std::mutex>(mu, std::try_to_lock);
            busy = !hold.owns_lock();
        } else {
            hold = std::unique_lock<std::mutex>(mu);
        }
    }
};

/// (longshot) Whether a stage of this many invocations runs at 32 lanes (pin_subgroup, profile_pinned, profile_graphics): one
/// the GPU pins, and for a stage with a workgroup (compute, task, mesh) 32-lane subgroups that cover it, at most
/// requiredSubgroupSize * maxComputeWorkgroupSubgroups invocations (VUID-VkPipelineShaderStageCreateInfo-pNext-02756), a
/// limit the spec sets no minimum for. The default, 64: a task or mesh workgroup has 63 threads at most (a 6-bit count), and
/// the mesh fallback runs the same workgroups as compute shaders
inline bool pins_32(VkShaderStageFlags stage, uint64_t invocations = 64) {
    if (!(dev.sg32_stages & stage)) return false;
    const VkShaderStageFlags workgroup = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT;
    return !(stage & workgroup) || invocations <= 32ull * dev.max_workgroup_subgroups;
}

/// (longshot) Where a storage buffer binding starts: the address rounded down to this, the shaders' offsets counted from there
/// (vk_shader.cpp make_profile / host_info, the translator's ssbo_align_mask; vk_draw.cpp's descriptor writer). At least 16
/// bytes, whatever the device allows: the translator reads 8- and 16-byte accesses through vector views (offset >> 3, >> 4),
/// exact only while a binding starts on a 16-byte boundary. At AMD's 4 bytes an aligned access could start at any word of the
/// binding and the view read the vector before it: the game's light colours shifted (green lighting, cyan sky). Found for Lichii
/// (zortos293/Lichii#295, Fritchii 57ed438cd, from Matt Artist and sharkiix); NVIDIA's own alignment is 16 already
inline uint64_t storage_binding_align() {
    return dev.props.limits.minStorageBufferOffsetAlignment > 16 ? dev.props.limits.minStorageBufferOffsetAlignment : 16;
}

/// A range of guest memory as the GPU sees it: a buffer (an imported pool), the offset in it, and its device address
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0, size = 0;
    VkDeviceAddress address = 0;
    explicit operator bool() const {
        return buffer != VK_NULL_HANDLE;
    }
};
bool memory_init();                                   // vk_memory.cpp
/// (vk_memory.cpp memory_table_cover, RX_VK_GP_TABLE) a storage buffer's pages in the guest page table: they already gave its memory,
/// were made to, were made to over another binding's this submission, or cannot be: outside the table's windows (or no address),
/// or the binding reads a copy rather than a pool's memory or its mirror's
enum class TableCover : uint8_t { Held, Written, Conflict, Outside, Copy };
TableCover memory_table_cover(uint64_t gpu, uint64_t n, uint64_t address);
void page_table_check_close();   // (vk_draw.cpp: RX_VK_GP_TABLE's last line, the GPU waited for with =2)
void present_probe_close();   // (vk_replay.cpp: RX_VK_PRESENT_PROBE's lines queued written, its file closed; at the window's close)
bool present_probe_has_resources();  // (present_image_mu held, after close)
void present_probe_retire();  // (after probe close, with present_image_mu held and the device successfully idle)
void memory_cpu_owned(uint64_t guest, uint64_t size);   // (longshot: words the replay writes on the CPU, left out of write-backs)
int wb_cpu_words_fast_mode();                            // (vk_main.cpp: RX_VK_WB_CPU_WORDS_FAST, live via host->ab_value)
void cpu_words_fast_close();                             // (vk_memory.cpp: RX_VK_WB_CPU_WORDS_FAST=check close summary)
// (longshot) The replay's own CPU writes of guest memory, by GPU address: every one goes through guest_cpu_write (or, for a
// write made in pieces, host->gpu_write and then guest_cpu_wrote over the whole range), so that the write-back diff's shadows
// hear of it before this submission's write-back (vk_memory.cpp, "the write-back's diff"). tests/test_wb_diff_cpu_writes.py
int guest_cpu_write(uint64_t gpu, const void* src, uint64_t n);
void guest_cpu_wrote(uint64_t gpu, uint64_t n);
void memory_table_begin();                         // (longshot: a recording's page table changes held back for its upload commands)
bool memory_table_flush();
uint64_t memory_guest_pages();                        // (longshot: the device address of guest memory's page table, 0: none)
void page_table_census_log(const char* when);         // (longshot: the guest pools outside the page table's windows, page_table_census.h)
void import_stats_log(const char* when);              // (longshot, #859: guest-memory imports made, refused by the driver, held)
void memory_sync();                                   // (at each submit: pools the game made or let go)
extern std::atomic<int> native_zstd_default;          // (LsRendererStatus.native_zstd: 1 or 2 once the device's policy is made, 0 before)
extern std::atomic<int64_t> memsync_lock_wait_ns;     // (longshot, diagnostics: time memory_sync waited for its two locks; the slow-submit line)
extern std::atomic<int64_t> memsync_part_ns[3];       // (longshot, diagnostics: submit_memory_work's memory_sync, memory_take_capture, memory_collect_written)
BufferRef gpu_buffer(uint64_t gpu, uint64_t size);   // (empty when no pool holds the range)
/// A range as a binding of the replay sees it: the pool's VRAM mirror when it has one (vk_memory.cpp), else the
/// imported pool. written: the GPU may write it (copied back to guest memory at the submission's end).
BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written);
BufferRef stream_copy(const void* src, uint64_t n);   // vk_draw.cpp: bytes in the recording's stream, as a binding
/// Authored constants in the recording's stream: never recycled until its recording completes.
/// Fill mapped, then flush memory through binding.offset + binding.size before GPU use.
struct UniformUpload {
    BufferRef binding;
    uint8_t* mapped = nullptr;
    VmaAllocation memory = nullptr;
};
UniformUpload uniform_upload(uint64_t size);   // empty: no recording or no room; no history consumed
/// Changes when a read binding remembered earlier must be looked up again (a pool left, a mirror was made, a new submission)
uint64_t gpu_bind_stamp();
/// RX_VK_DESC_SPAN_FAST: per-recording toggle for 8-entry pool-span cache, non-wiping tex_desc_memo, and unchanged-UBO skip.
bool desc_span_fast_on();
/// Around each submission's recording: mirrors wanted since the last one are made (begin), what the GPU wrote into
/// mirrors goes back to guest memory (end, outside any pass, before the closing barrier)
void memory_begin_submission();
bool probe_on();                                // (longshot: vk_draw.cpp, RX_VK_PROBE)
void probe_dump_all(const char* why);
void probe_log(uint64_t frame);
void memory_end_submission(VkCommandBuffer cmd, uint64_t part = 0);   // (part: the recording cmd is, for the pages it writes back)
/// The game made a memory pool (gpu address, bytes): imported in the background, before it is used
/// RX_VK_CHECKPOINTS: the draws the GPU reached, logged once the device is lost (vk_draw.cpp)
void checkpoints_report();
/// The device is lost: that report once, then the process ends (vk_replay.cpp). why: the FATAL line, when it is not that the
/// driver returned VK_ERROR_DEVICE_LOST (a hang it never reported: gpu_hang_watch_start)
[[noreturn]] void device_lost(const char* why = nullptr);
/// The renderer cannot go on for a reason that is not the device's (vk_main.cpp: a C++ exception out of it): the FATAL
/// line why, the log written out and the process ended with exit code 3, as vk_replay.cpp's replay_fatal, which this is
[[noreturn]] void fatal_end(const char* why);
/// VK_AMD_buffer_marker's buffer, for RX_VK_CHECKPOINTS on a device without the NV checkpoints (vk_draw.cpp)
void buffer_markers_init();
void coopmat_init();   // vk_coopmat.cpp (once the device is made)
/// Whether create_device asks for VK_VALVE_shader_mixed_float_dot_product: where the software multiplies' Dot2 form can be tried,
/// by the same rules choose_software_form uses (vk_coopmat.cpp software_unroll_wanted, software_dot2_wanted: RX_VK_MMA_UNROLL,
/// RX_VK_MMA_DOT2), as whether they run in software is known only once the device is made
bool software_dot2_extension_wanted(VkDriverId driver, const VkPhysicalDeviceProperties& props);
/// A marker of another kind of GPU work (m: mirror sync, b: write-back, u: texture upload, g: GPU unswizzle; key: its
/// pool or texture; p, e, n, o: a temporal upscaler's input passes, evaluate, neural rendering and output pass, key the
/// network's program),
/// RX_VK_CHECKPOINTS
void checkpoint_mark(VkCommandBuffer cmd, uint64_t key, char kind);

void memory_pool_created(uint64_t gpu, uint64_t size);
/// Whether guest memory in [lo, hi) is in an imported pool, live or retired (the GPU may read or write it)
int memory_guest_imported(uint64_t lo, uint64_t hi);
void memory_stats(int64_t* mirrors, uint64_t* mirror_mb, int64_t* sync_bytes, int64_t* sync_copies, int64_t* wb_bytes);
// Page write generations (vk_memory.cpp, after totk-pc-recomp's vk_memory.c): at each submit the guest pages the CPU
// wrote since the last one (the soft write watch) are stamped with a new generation; a texture uploaded at
// generation g is stale when a page of its storage carries a newer one. GPU writes into guest memory that textures
// may be read from (storage buffers, buffer copies) are stamped the same way.
void memory_collect_written();
/// RX_VK_CAPTURE (on with the mirrors; =0 off): at a submit, on the submitting thread, the pages the CPU wrote since the
/// last one, and a copy of them as they are then; the replay stamps them and fills the mirrors from that copy
void memory_capture_submit();
void memory_capture_buffers_log();   // (longshot, RX_VK_CAP_READY: every 600 presents, the render thread)
/// The replay of the next submit: its capture (false: none, the pages are collected now as before)
bool memory_take_capture(uint64_t value, uint64_t completed);
int64_t memory_late_wait_ns();   // (longshot: RX_VK_FRAME_TRACE's late_wait_ms)
void take_shown_samples(double& sum_ms, int64_t& count);   // (present-to-shown confirmations since the last summary)
bool memory_capture_now(uint64_t value, uint64_t completed);   // (longshot: made and taken at once)
uint64_t memory_captures_begun();   // (longshot: how many captures have been begun so far; any thread)
// (RX_VK_MEM_CHECK=1, mem_check.h: off, each returns at once) the number of the capture this thread's last
// memory_capture_submit queued; the replay, before a take: the capture the submission's own submit made; a submission's
// memory work done
uint64_t memory_check_capture_seq();
void memory_check_expect_capture(uint64_t seq);
void memory_check_submit(uint64_t value);
void memory_check_writer(int kind, uint64_t key);   // (before a memory_stamp_gpu: what writes, mem_check::Writer, and a program's key)
/// The submission the replay records next (bindings note it: a pool's mirror is in use until it is done)
void memory_recording_value(uint64_t value, uint64_t completed);
// (longshot) The recording being made, as vk_replay.cpp numbers them (Recording::part), and the newest of them in which
// the GPU reads guest memory in place (a pool bound with no mirror, a mirror's dirty pages copied from guest memory, a
// mirror made): a CPU read of GPU results that returned before such a part let the game write what that part still reads
void memory_recording_part(uint64_t part);
uint64_t memory_in_place_part();
/// (longshot) The buffer pools have VRAM mirrors (vk_memory.cpp mirror_on): the GPU reads the copies the replay makes of guest
/// memory, not guest memory itself (but for a pool bound in place: memory_in_place_part)
bool memory_mirrors_on();
/// RX_VK_TEX_CAPTURE (on with the capture; =0 off): the storage of a texture uploaded from guest memory joins the
/// capture (its pool up to 256 MB, else its 2 MB regions), and what the capture took of it is kept for the uploads
void memory_note_texture_upload(uint64_t guest, uint64_t size);
/// Whether [guest, guest + n) has pages kept as a capture took them
bool memory_has_shadow(uint64_t guest, uint64_t n);
/// A read of guest memory by the replay as the submission being recorded had it: the pages a kept capture holds from
/// there (the game writes several submits ahead of the replay), the rest from guest memory. False when unreadable
bool memory_read_as_submitted(uint64_t gpu, void* dst, uint64_t n);
struct SubmittedRead { uint64_t gpu; void* dst; uint64_t n; };
void memory_read_as_submitted_many(const SubmittedRead* reads, size_t count);   // (pools_mu once for all of them)
bool pools_mirrored();   // (vk_memory.cpp mirror_on: the buffer pools have VRAM mirrors)
bool memory_sparse_wait(VkSemaphoreSubmitInfo* w);   // (vk_memory.cpp, RX_VK_MIRROR_SPARSE: a submission's wait for the sparse binds; dev.present_mu held)
uint64_t memory_capture_view();          // (bumped when a capture is published or any page is stamped)
uint64_t memory_page_stamp(uint64_t gpu); // (that address's page only)
uint64_t gpu_pool_end(uint64_t gpu);   // (longshot) where the memory pool holding that address ends, 0: in none (vk_memory.cpp)
uint64_t gpu_pool_start(uint64_t gpu); // (EvilOOT) and where it begins
uint64_t gpu_pool_piece(uint64_t gpu, uint64_t n, bool& in_pool);   // (longshot) how much of a range from gpu one import can hold (vk_memory.cpp)
bool create_buffer_cached(uint64_t size, VkBufferUsageFlags usage, VkBuffer& buffer, VmaAllocation& allocation,
                          void** mapped, bool dedicated = false);   // (vk_vma.cpp: cached host memory, mapped)
void flush_mapped(VmaAllocation allocation, uint64_t size);
bool host_cached(VmaAllocation allocation);   // (its memory type has VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
bool host_coherent(VmaAllocation allocation);   // (its memory type has VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
void flush_mapped_range(VmaAllocation allocation, uint64_t offset, uint64_t size);
void invalidate_mapped(VmaAllocation allocation, uint64_t size);   // (the CPU is to read what the GPU wrote: a no-op in coherent memory)
bool flush_mapped_checked(VmaAllocation allocation, uint64_t size);
bool invalidate_mapped_checked(VmaAllocation allocation, uint64_t size);
void memory_stamp_gpu(uint64_t guest, uint64_t size);   // (a GPU write: memory_stamp, and the pages noted)
void memory_protect_gpu(uint64_t guest, uint64_t size);  // (RX_VK_PROTECT_BARE=1: pages a shader writes through a table pointer)
/// (vk_replay.cpp) guest memory as the stream's place sees it: as submitted, the stream's uniform updates before it over it
bool ub_read(uint64_t addr, void* dst, uint64_t n);
/// [guest, guest + n) as of the submit being replayed: live itself, or scratch holding it with the kept pages over it
const uint8_t* memory_as_submitted(uint64_t guest, const uint8_t* live, uint64_t n, std::vector<uint8_t>& scratch);
void memory_drop_shadow(uint64_t guest, uint64_t size);   // (a write the capture did not take: the copies go)
/// (EvilBoyce) the newest submission value whose write-back reaches into [guest, guest + size) (0: none ever); *ever set
/// when any write-back ever did
uint64_t memory_writeback_value(uint64_t guest, uint64_t size, bool* ever, uint64_t* part = nullptr, uint64_t* whole = nullptr);
bool memory_writeback_ever(uint64_t guest, uint64_t size);   // (longshot) its *ever without a lock: invalidate_quick
void memory_note_readback(uint64_t guest, uint64_t size);   // a CPU read of GPU results: see memory_rb_refresh
bool texture_storage_any(uint64_t gpu, uint64_t size);   // (vk_replay.cpp) a texture the game made has its storage there
bool replay_render_thread_on();   // (vk_replay.cpp) the replay runs on the render thread (RX_VK_ASYNC, Threaded rendering)
// (longshot, diagnostics) RX_VK_LOG_RB_WRITERS=1: what wrote the pages a readback waits for. The replay says what it is recording
// (memory_writer_note: the op, kRbWriterUb for the uniform updates written at a recording's end, a program's key for a storage
// buffer it writes) and counts its draws and dispatches (memory_count_work); every page a write-back is noted for keeps the
// first and the last such writer of its newest submission. memory_rb_writers: those of a range (false: none known)
constexpr uint32_t kRbWriterUb = 0x10000, kRbWriterWb = 0x10001;
struct RbWriter {
    uint64_t value = 0, part = 0, work = 0, key = 0;
    uint32_t what = 0;
};
bool rb_writers_on();
void memory_writer_note(uint32_t what, uint64_t key);
void memory_writer_key(uint64_t key);   // (the program of the draw or dispatch noted: its key)
void memory_count_work();
uint64_t memory_work_count();
bool memory_rb_writers(uint64_t guest, uint64_t size, RbWriter& first, RbWriter& last, int* pages);
// (longshot) RX_VK_READBACK_EARLY=1 (opt-in): a CPU read of pages the GPU wrote in place (no mirror: the Steam Deck) waits for the
// part their last writer was recorded in, not for the whole submission. The ranges whose reads waited are noted
// (memory_rb_waited); a GPU write in place to them keeps its part (early_in_place_write, note_direct_write's) and asks for that
// part to end right after it (memory_split_wanted; memory_rb_waited_range for a uniform update the stream makes).
// memory_in_place_writer_part: that part, when the newest write in place it knows is the range's newest (whole), else 0
bool readback_early_on();
/// (RX_VK_LOG_EARLY_CHECK, vk_replay.cpp: log only) a GPU write in place the replay records now (kind 0 a binding, a copy or clear;
/// 1 over 1 MiB; 2 a bare or wide storage range); the pages the soft write watch reported (full: memory_collect_written's, begun as
/// collection gen, from early_check_collect_begin: 0 when the check is off)
void early_check_gpu_write(uint64_t lo, uint64_t hi, uint64_t value, uint64_t part, int kind);
/// (longshot, vk_replay.cpp: frame overlap) a draw or a dispatch is recorded now (vk_draw.cpp push_constants); follows: a
/// dispatch, or a draw whose program follows pointers into the game's memory: its recording reads it at the GPU's time
void frame_overlap_op(bool follows);
/// (longshot, vk_memory.cpp, for vk_replay.cpp's frame ahead counters) the mirror syncs' dirty pages so far from the capture
/// taken last and from guest memory as it was at the replay; and the next capture to be taken, looked at: its pages and pools
void memory_sync_sources(int64_t* capture, int64_t* live);
void memory_capture_peek(int64_t* pages, int64_t* pools);
void early_check_cpu_pages(const uint32_t* pages, int64_t n, bool full, uint32_t gen);
uint32_t early_check_collect_begin();
void early_in_place_write(uint64_t lo, uint64_t hi, uint64_t value);
uint64_t memory_in_place_writer_part(uint64_t guest, uint64_t size, uint64_t whole);
void memory_rb_waited(uint64_t guest, uint64_t size);
bool memory_rb_waited_range(uint64_t guest, uint64_t size);
bool memory_split_wanted();
bool memory_readback_early_active();   // (a read of pages written in place has waited: the tracking is in use)
void memory_note_cpu_read(uint64_t guest, uint64_t size);   // (invalidate) a CPU read: a large binding over it keeps its write-back
void memory_note_cpu_access(uint64_t guest, uint64_t size, bool write);   // (and a CPU write a mirror sync copies: wb_learn.h)
bool memory_wb_followed(uint64_t lo, uint64_t hi);   // (whether a large binding wb_learn.h follows overlaps [lo, hi))
bool memory_rb_refresh(VkCommandBuffer up);
void memory_rb_recording_begun();   // (longshot) at a recording's start, on its thread: the submission it joins (memory_rb_refresh)
/// (longshot) a range a program may write in the mirror that is not bound as written (not copied back): memory_rb_refresh
void memory_note_gpu_write(uint64_t gpu, uint64_t size);
/// (longshot, ub_snapshot's guard, vk_memory.cpp) the GPU writes this thread's recordings have noted that guest memory
/// may not have yet: the submission being recorded's, in all its parts, and earlier submissions' until the GPU has done them.
/// Begun at a submission's start (not at a part's); asked by uniform_range for a uniform range (0 none, 1 in the submission
/// being recorded, 2 in an earlier one the GPU has not done)
void memory_gpu_writes_begin();
int memory_gpu_written(uint64_t guest, uint64_t size);
bool memory_gpu_writes_any();
/// (vk_draw.cpp) whether uniform buffers are copied into the stream as submitted (ub_snapshot; every Intel GPU)
bool uniform_snapshot_on();
/// (vk_replay.cpp) The GPU's progress on the recordings' timeline, and a wait for it to reach v
uint64_t vk_timeline_completed();
/// The highest timeline value a submission already sent signals (what the GPU is, at most, to finish)
uint64_t vk_timeline_sent();
/// A future submission completion covering images retired during replay; zero: no safe value.
uint64_t vk_retirement_value();
void vk_timeline_wait(uint64_t v);
/// (vk_replay.cpp) Waits (at most timeout_ns) for one part of a submission recorded so far (Recording::part, as memory_recording_part
/// gives it) to be done on the GPU: 1 when it is, 0 when the wait ran out, -1 when that part cannot be waited for (the recordings
/// have no timeline of their own, RX_VK_PER_QUEUE_FENCES=0, no part number, or the part is not known)
int vk_part_wait(uint64_t part, uint64_t timeout_ns);
/// (longshot) As vk_part_wait, but a part with no entry of its own (it wrote nothing back at its end) is waited for through the
/// first part submitted after it: the recordings run in order on the GPU, so that one's end is past it
int vk_part_or_next_wait(uint64_t part, uint64_t timeout_ns);
/// (longshot, RX_VK_LATE_BY_PART) The recordings' timeline's counter now, and a part's place on it (part_rec): the part is done
/// on the GPU once the counter is at or past its place. 0 from either: not known (no timeline of their own,
/// RX_VK_PER_QUEUE_FENCES=0, no part number, a part not submitted yet or older than the map keeps). vk_part_seq takes
/// rec_map_mu, which nothing that holds it waits on another lock but skip_tail_mu: it may be called with wb_pages_mu held
uint64_t vk_parts_reached();
uint64_t vk_part_seq(uint64_t part);
/// (longshot) HOS_FRAME_SKIP_TAIL=1 on a card with VRAM mirrors: the game's frame limiter waits for the frame before only up to its
/// gameplay upscale (vk_replay.cpp skip_tail_wait), and a capture's late pages for their writer's part (vk_memory.cpp)
bool skip_tail_on();
/// (vk_replay.cpp) the Skip Upscaler Wait row as the menu last applied it (settings/upscaler.cpp), for the threads that wait and
/// record: opts is the menu's own
extern std::atomic<int> skip_tail_want;
/// (vk_draw.cpp, a gameplay upscale's dispatch) Its program, as the game binds it: the replay ends a part right before the next
/// dispatch of it (vk_replay.cpp)
void skip_tail_note_upscale(uint64_t serial, uint64_t code);
/// (vk_replay.cpp, MkwVkRenderer::nvn_skip_tail_wait) the game's frame limiter's wait for the frame of fence f up to its upscale: 1
/// done, 0 not yet or out of time, -1 not for this frame (the old wait)
int skip_tail_wait(uint64_t f, uint64_t timeout_ns);
uint64_t memory_generation();
/// 1: a page of [guest, guest + size) was written after generation gen; 0: none was
bool memory_written_since(uint64_t guest, uint64_t size, uint64_t gen);
void memory_stamp(uint64_t guest, uint64_t size);   // a write the watch does not see (GPU writes, host writes)
/// The page runs of [guest, guest + size) written after gen, as byte ranges from guest (appended to out)
void memory_written_runs(uint64_t guest, uint64_t size, uint64_t gen, std::vector<std::pair<uint64_t, uint64_t>>& out);
uint64_t memory_pages_collected();                  // (statistics)

/// An NVN format as Vulkan stores it (vk_formats.cpp): ASTC is decoded to RGBA8, block_w x block_h
/// Bytes per block and block size of an NVN format (ASTC blocks are 16 bytes)
int nvn_block_size(int format, int* bw, int* bh);

struct VkFormatInfo {
    VkFormat format;
    bool astc;
    int block_w, block_h;
};
VkFormatInfo vk_format(int nvn_format);
bool is_depth_format(VkFormat f);
bool has_stencil(VkFormat f);

// device memory (vk_vma.cpp, Vulkan Memory Allocator)
bool vma_init(PFN_vkGetInstanceProcAddr gipa);
/// What an image of this create info needs (size, alignment, memory types), without making one; false where the driver
/// cannot say (vkGetDeviceImageMemoryRequirements, Vulkan 1.3) or the image must have memory of its own
bool image_requirements(const VkImageCreateInfo& ci, VkMemoryRequirements* mr);
/// An image's requirements, asked of the driver once however often they are read (create: the take by size, the size class and
/// create_image's check of the targets' pool's memory type)
struct ImageNeed {
    const VkImageCreateInfo* ci;
    VkMemoryRequirements mr{};
    int8_t asked = -1;
    const VkMemoryRequirements* get() {
        if (asked < 0) asked = image_requirements(*ci, &mr) ? 1 : 0;
        return asked > 0 ? &mr : nullptr;
    }
};
/// (textures: from the textures' own pool, the one image_compact_* moves allocations in: vk_texture.cpp's compaction; need: the
/// image's requirements where the caller asked already, read for the targets' pool's memory type)
bool create_image(const VkImageCreateInfo& ci, VkImage& image, VmaAllocation& allocation, bool dedicated = false, bool target = false,
                  bool textures = false, ImageNeed* need = nullptr);
// (longshot) the textures' pool compacted: VMA's defragmentation, a pass at a time (vk_texture.cpp's compact_step)
struct ImageMove {
    VmaAllocation src;   // (the allocation to move: it stays the texture's, and points at the new place once the pass ends)
};
/// The free space inside the textures' pool's blocks, what the blocks hold in all, and the size of those made at the start
/// (kept whatever is in them); false without the pool
bool textures_pool_usage(uint64_t* block_bytes, uint64_t* free_bytes, uint64_t* kept_bytes = nullptr);
bool image_compact_begin(uint64_t max_bytes_a_pass, uint32_t max_moves_a_pass);
bool image_compact_active();
/// A pass begun: the moves VMA asks for. False: nothing left to move, the compaction is over (then *freed_bytes and
/// *freed_blocks say what went back to the driver in all)
bool image_compact_pass(std::vector<ImageMove>& moves, uint64_t* freed_bytes, uint32_t* freed_blocks);
/// The new image of move i bound at its new place; false: not bound (the caller destroys the image and ignores the move)
bool image_compact_bind(size_t i, VkImage image);
void image_compact_ignore(size_t i);
/// The pass ended (its old images destroyed by the caller, nothing of the pool freed since it began). False: that was
/// the last one; then *freed_bytes and *freed_blocks say what went back to the driver in all
bool image_compact_pass_end(uint64_t* freed_bytes, uint32_t* freed_blocks);
void destroy_image(VkImage image, VmaAllocation allocation);
/// (longshot) An image nothing can use again destroyed on the reaper's thread (vk_vma.cpp), with its views, a buffer and memory
/// objects that go with it: a vmaDestroyImage is a kernel call of a millisecond and more on NVIDIA's Windows driver. Never while
/// the textures' compaction has a pass open. RX_VK_REAPER=0: at once, here
void destroy_image_later(VkImage image, VmaAllocation allocation, std::vector<VkImageView> views = {}, VkBuffer buffer = VK_NULL_HANDLE,
                         VmaAllocation buffer_alloc = nullptr, std::vector<VkDeviceMemory> memory = {});
size_t images_to_reap();    // (how many it has yet to: queued, and the frees in flight; 0 with RX_VK_REAPER=0)
/// (mem_account.h) What the reaper's queue and its frees in flight hold, by ledger ([0] VRAM, [1] system memory): the images'
/// allocations, and the buffers that go with them
void reaper_bytes(uint64_t images[2], uint64_t buffers[2]);
/// (the arbiter, near the VRAM allowance) Queued entries with something in that ledger destroyed now, on this thread, until what
/// they give back to the driver (their dedicated allocations) covers `want`; none while a compaction pass is open. Returns that:
/// a share of a block freed gives the driver nothing back, so the arbiter goes on asking the other pools
uint64_t reap_now(uint64_t want, bool vram);
/// What an allocation really takes (VkMemoryRequirements.size: padding, alignment, the driver's metadata), 0 for none
uint64_t allocation_size(VmaAllocation allocation);
/// A memory object of its own (VMA's dedicated memory), which its free gives back to the driver whole; false for a share of a
/// block, whose free leaves the block with VMA, and for none
bool allocation_dedicated(VmaAllocation allocation);
/// (mem_account.h) What the images create_image made and destroy_image has not destroyed take, by allocation_size: those in a
/// device-local heap, or those in system memory; whether an allocation's memory is in a device-local heap (false for none);
/// and whether the device has a heap that is not device-local (an integrated GPU with one heap has none: the driver counts all
/// the renderer holds as the device's)
uint64_t images_made_bytes(bool in_vram);
/// (and the same of every buffer made by create_buffer, create_buffer_cached and create_device_buffer, and of the sparse
/// mirrors' blocks. vk_memory.cpp: what its pools hold of those is added to known, by ledger ([0] VRAM, [1] system memory),
/// and the capture spares are looked at for it)
uint64_t buffers_made_bytes(bool in_vram);
void memory_account_sample(uint64_t known[2]);
void memory_capture_arena_pressure();
bool allocation_in_vram(VmaAllocation allocation);
bool system_heap_exists();
// (longshot, RX_VK_TARGET_REUSE_MEMORY) a render target's image on the memory of a pooled one: vk_texture.cpp's pool_take_memory
/// What target_pool::fits reads of an allocation: its size, its offset in its memory object, its memory type, and whether it
/// is to be taken as memory of its own (anything but a share of the render targets' blocks, which create_image tags); false for none
bool allocation_fit_info(VmaAllocation allocation, uint64_t* bytes, uint64_t* offset, uint32_t* memory_type, bool* dedicated);
/// The size of the render targets' pool's blocks: an image larger has memory of its own (target_images_pool)
uint64_t target_block_bytes();
/// The memory types in VRAM (DEVICE_LOCAL), as a mask
uint32_t device_local_types();
/// A render target's image of the pooled kind on an allocation of its size class (target_pool::class_bytes) in the targets'
/// blocks, so a later image of the class fits it; false where it cannot be (no pool, over a block, refused: create_image then)
bool create_image_in_class(ImageNeed& need, VkImage& image, VmaAllocation& allocation);
/// A new image bound at the start of an allocation another image held (vmaCreateAliasingImage); that one must be past its last
/// use. The allocation stays the caller's: destroy_image frees it with the new image
bool create_aliasing_image(const VkImageCreateInfo& ci, VmaAllocation allocation, VkImage& image);
/// (dedicated: its own memory object, not a share of a 64 MB block: for the 16 to 32 MB ones that fit two to a block and leave
/// the rest of it free) (min_align: demand this minimum alignment from the allocator, 0 = VMA's choice; the fallback records
/// demand 16 because the packed4 layout's vector accesses promise Aligned 16 to SPIR-V, #1477 CS-1)
bool create_buffer(uint64_t size, VkBufferUsageFlags usage, bool host_visible, VkBuffer& buffer,
                   VmaAllocation& allocation, void** mapped, bool dedicated = false, uint64_t min_align = 0);
void destroy_buffer(VkBuffer buffer, VmaAllocation allocation);
// (longshot, RX_VK_CAP_ARENA_MB) the capture arena: `blocks` blocks of `block` bytes made, kept mapped and touched (stop: the exit);
// a capture buffer made inside it (false: not ready, or no room); whether an allocation is one of its; its size and what is used
bool cap_arena_make(uint64_t block, int blocks, VkBufferUsageFlags usage, const std::atomic<bool>* stop, double* touch_ms);
bool cap_arena_buffer(uint64_t size, VkBufferUsageFlags usage, VkBuffer& buffer, VmaAllocation& allocation, void** mapped);
bool cap_arena_owns(VmaAllocation allocation);
void cap_arena_usage(uint64_t* bytes, uint64_t* used, int* blocks);
uint64_t cap_arena_give_back();   // (longshot: under memory pressure, the arena's blocks that hold no capture's buffer)
/// A buffer in VRAM only (within the driver's budget), or false
bool create_device_buffer(uint64_t size, VkBufferUsageFlags usage, VkBuffer& buffer, VmaAllocation& allocation, bool dedicated = false);
// (vk_vma.cpp, RX_VK_MIRROR_SPARSE: a sparse-resident buffer, and its blocks' memory one at a time)
bool create_sparse_buffer(uint64_t size, VkBufferUsageFlags usage, VkBuffer& buffer, VkMemoryRequirements& req);
bool alloc_sparse_block(const VkMemoryRequirements& req, VmaAllocation& allocation, VkDeviceMemory& memory, uint64_t& offset);
void free_sparse_block(VmaAllocation allocation);
void destroy_sparse_buffer(VkBuffer buffer);
/// Device-local memory this process uses and what the driver allows it now (VK_EXT_memory_budget), summed over the
/// device-local heaps; false when unknown
bool vram_usage(uint64_t* used, uint64_t* budget, uint64_t* block_free = nullptr);
/// (vk_memory.cpp) the largest device-local heap's size: the card's video memory (0: none)
uint64_t device_vram_bytes();
/// (a test: RX_VK_TEST_VRAM_MB=<n> takes the card's VRAM as at most n MB wherever the renderer sizes something by it: the
/// texture pool's blocks at the start, the mirrors' budget, the texture budget's rule, the auto settings, and the driver's
/// allowance, at the start (the policy's small_vram_textures and the rest) and in play (vram_usage), which is never more than
/// the card has. So a large card plays a small one's whole policy; RX_VK_TEST_ALLOWED_MB lowers the allowance alone. Unset:
/// the card's own)
uint64_t test_vram_bytes(uint64_t heap);
/// vram_usage asked of the driver now (VMA asks again for a new frame index), for the status line; false when the driver
/// gives no budget (VK_EXT_memory_budget): used is then the game's own allocations
bool vram_usage_now(uint64_t* used, uint64_t* budget);
void vma_log_heaps();
void vma_log_image_blocks();   // (the image pools' blocks: what they hold, and their free ranges)
PFN_vkGetInstanceProcAddr instance_proc();   // vk_main.cpp
/// (longshot, the Insert menu's Bug report) The device the game runs on and its driver, as the issue form asks them: "NVIDIA
/// GeForce RTX 4090, NVIDIA 580.95.05" (vk_main.cpp; the log has only the driver's packed number)
std::string device_report_text();
/// (longshot, the Insert menu's Bug report: its picture) A PNG of the next present, as the control bridge's shots are taken
/// (vk_replay.cpp shot_ask: an image and a buffer of their own, copied from the game's frame, read back once the GPU is past it)
int shot_ask_next(const char* path, void (*done)(void* ctx, int64_t present, int ok), void* ctx);

bool create_swapchain(uint32_t width, uint32_t height);
bool present_thread_drain();   // (vk_replay.cpp: the presenter thread's present made, RX_VK_PRESENT_THREAD. true: the presenter is idle, nothing mid-flight; false: gave up after 5 s — the close must not destroy under a present still running)
bool swapchain_made_ready();   // (vk_replay.cpp: the same rule, factored: drain, and say whether the chain may be let go and made again now. The resize, out-of-date and startup-retry paths retire through create_swapchain, and retire clears the very vector the presenter thread reads — a present in the making keeps its chain)
extern std::mutex present_image_mu;   // (vk_replay.cpp: one present at a time, direct or made; held over acquire and present)
int swapchain_framegen();   // (vk_main.cpp: frame generation's fixed multiplier as the swapchain is made for it, 0 none)
/// (longshot) present_image's frame slots (vk_replay.cpp frames[]), at most; the painter keeps one more vertex buffer, and the
/// overlays keep what they let go one more present (vk_paint.cpp kRing, kFramesLater)
constexpr int kPresentSlotsMax = 8;
int present_slots_for(int framegen, bool two_sets);   // (vk_replay.cpp: the slots present_image uses; create_swapchain's)
bool swapchain_dlssg();     // (vk_main.cpp: and DLSS-G makes its sets: V-Sync Auto's FIFO)
void retire_swapchain();   // (dev.present_mu held)
bool invalidate_lost_surface(VkResult result);   // (dev.present_mu held)
bool replay_start();                          // vk_replay.cpp
bool sim_turf_pools_on();                      // vk_shader.cpp
bool precompile_wanted();                     // vk_draw.cpp
void precompile_run(void (*progress)(size_t done, size_t total));
void texture_pipelines_warm();                 // (vk_texture.cpp: the ASTC decoder, BC encoders and GPU unswizzle made before the game)
bool prepare_run(void (*progress)(size_t done, size_t total), bool background, bool refresh_states = false);
bool prepare_is_update();
void prepare_background();
void state_list_run();                        // (an update: the state list's pipelines noted before precompile_run)
/// (longshot) A prediction a start began and did not finish (closed, or ended in it): the next start runs it again
bool predict_pending();   // vk_draw.cpp
void predict_run(void (*progress)(size_t done, size_t total));   // (after a prepare_run that prepared: the notes' predictions)
/// (longshot) Compile shaders: whether a preparation builds the predicted pipelines too (All), or leaves them out (Most, the
/// default). RX_VK_COMPILE_SHADERS=all or most (the game's --compile-shaders), else compile_shaders= in longshot_options.ini
/// (1 All, 0 Most)
bool compile_all();   // vk_draw.cpp
/// (longshot) The CPUs this process may run on: its affinity mask (sched_getaffinity on Linux, through host/posix), not every CPU
/// the PC has. The prepare's pools are sized from it: a process limited to 12 of 24 CPUs ran 24 threads on them
unsigned usable_cpus();   // vk_progcache.cpp
/// (longshot) The physical cores among those CPUs, a core's SMT siblings counted once (usable_cpus where they cannot be read):
/// Threaded rendering's Auto counts by it (threaded_rendering.h)
unsigned usable_cores();   // vk_progcache.cpp
/// (longshot) Half the PC's CPUs (one a core where a core runs two threads: the translation's and the stage libraries' workers, at
/// below normal priority), and never more than usable_cpus: on 12 of 24 CPUs, 6 workers made the translation 40% slower than 12
unsigned half_cpus();   // vk_progcache.cpp
/// (longshot) The workers of the preparation's first part (prepare_run): half_cpus, or with the segment heap every usable CPU as far
/// as the free memory allows (gpu/vk/prepare_workers.h, where the measurements are)
unsigned prepare_cpus();   // vk_progcache.cpp
bool segment_heap();       // vk_progcache.cpp (the process heap is the segment heap: builder/crates/build-compile/src/generated/res.rs)
/// (longshot) The driver's shader cache folders' size, logged with when: at the start, after the prediction
void driver_cache_log(const char* when);   // vk_draw.cpp
void driver_env_note();   // vk_draw.cpp: (Linux) the environment the pipelines were built in, for later starts
/// (longshot) At the start after a preparation, behind the game: a sample of its predicted pipelines asked of the driver without
/// compiling, "the driver's shader cache kept N of M" (none: this driver keeps nothing the prediction builds)
void predicted_check();   // vk_draw.cpp
void prepare_guess(size_t out[3]);   // (the three parts' counts from the files, before they run: PrepareBar)
/// (longshot) The window was closed while the shaders were prepared: prepare_run and precompile_run take nothing more and return,
/// what is done kept (the program cache, the driver's) and not counted as a start that ended inside them
void prepare_stop();
bool prepare_stopped();
void prepare_compiled();   // (longshot, vk_main.cpp) a driver compile ended: the preparation's watchdog sees the driver answer
bool prepare_compiling();   // (longshot, vk_draw.cpp) a driver compile is under way: a slow one gets longer before a stop
/// (longshot, vk_main.cpp) The preparation's watchdog saw the process keep half a CPU or more busy: a compile under way is at
/// work, not stuck on a lock. False in a game start, which has no watchdog
bool prepare_compiler_busy();
/// (longshot, vk_draw.cpp) The driver's compiler takes minutes over one large program while it works (Mesa's Intel driver:
/// a 32-lane variant was not done after 15 minutes on an Iris Xe): the watchdog waits an hour for a compile at work, not 900 s
bool prepare_long_compiles();
/// (longshot, vk_draw.cpp) The pipeline cache is being written out before the game (precompile_warm, a GB and more): every
/// pipeline is counted by then, and the start-up screen says what it waits on
bool prepare_saving();
int driver_faults();   // (longshot, vk_draw.cpp) the driver faults the pipeline compiles caught so far (guarded_graphics, guarded_compute)
/// (longshot, vk_draw.cpp) the pipelines the driver refused for want of memory so far (VK_ERROR_OUT_OF_DEVICE_MEMORY or
/// _HOST_MEMORY): texture_frame gives textures up when it grows
extern std::atomic<int64_t> st_driver_out_of_memory;
/// (longshot, vk_draw.cpp) The --prepare-shaders run's journal (prepare_journal.h): an entry has been inside the driver for
/// longer than one gets, and its line is written: the run ends with prepare_journal::kExitEntryLimit (vk_main.cpp)
bool prepare_journal_overdue();
/// (longshot, vk_draw.cpp) A run the supervisor started again (--prepare-from): the run before is taken off the crash markers
void prepare_restart_forgive();
void prepare_left_workers_note();   // (longshot, vk_draw.cpp) predict_run or precompile_run left workers inside the driver
bool prepare_left_workers();
/// (longshot) RX_VK_WS_TRIM_MB: every RX_VK_WS_TRIM_PRESENTS presents (60) trim this process's working set with
/// K32EmptyWorkingSet when it is over the ceiling. Shader preparation happens before its first present and is not
/// capped; in play the game settles below the ceiling.
void vk_ws_trim_present(int64_t present);
void fill_replay_table(MkwVkRenderer& t);     // vk_replay.cpp
struct NvnState;
/// Per-stage uniform-buffer binding generation sidecar for NvnState (vk_replay.cpp), kept out of vk_state.h so NvnState layout stays unchanged.
const uint64_t* state_ubo_gen(const NvnState& s);
/// Runtime A/B switch RX_VK_CMD_FAST (read at draw_begin_recording): descriptor update templates, push-constant dedup, pass target serials, and vertex state slice.
bool cmd_fast_on();

} // namespace mkwvk

// ---- a scoped timer per phase of the replay (logged per frame with the frame statistics) ----
namespace mkwvk {
enum ProfPhase { PROF_SUBMIT, PROF_PRESENT, PROF_DRAW, PROF_DESC, PROF_TEXGET, PROF_UPLOAD, PROF_PIPE, PROF_PROGRAM,
                 PROF_CMDS, PROF_DISPATCH, PROF_MEMSYNC, PROF_QSUBMIT, PROF_SLOTWAIT, PROF_COUNT };
extern int64_t prof_ns[PROF_COUNT];
/// Nanoseconds from a performance-counter reading. An integer number of nanoseconds per tick is a multiply, so a
/// reading past 2^53 does not lose its low bits the way the double divide does.
inline int64_t perf_ticks_to_ns(int64_t ticks, int64_t freq) {
    if (freq > 0 && 1000000000LL % freq == 0)
        return ticks * (1000000000LL / freq);
    if (freq <= 0) return 0;
    return (int64_t)((double)ticks * 1e9 / (double)freq);
}
// A cheap nanosecond clock for the per-phase replay timers. Ten QueryPerformanceCounter reads a draw were ~4% of
// the GPU thread (gpu/render/rx_internal.h). The hot path reads the invariant TSC; the counter calibrates the scale once.
inline int64_t prof_now() {
#if defined(LONGSHOT_RDTSC)
    struct Scale { double ns_per; bool ok; };
    static const Scale scale = [] {
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        const uint64_t c0 = LONGSHOT_RDTSC();
        QueryPerformanceCounter(&a);
        volatile int sink = 0;
        for (int i = 0; i < 400000; i++) { LONGSHOT_PAUSE(); sink += 1; }
        const uint64_t c1 = LONGSHOT_RDTSC();
        QueryPerformanceCounter(&b);
        const int64_t dns = perf_ticks_to_ns(b.QuadPart - a.QuadPart, f.QuadPart);
        Scale s;
        s.ok = c1 > c0 && dns > 0 && sink > 0;
        s.ns_per = s.ok ? (double)dns / (double)(c1 - c0) : 0.0;
        return s;
    }();
    if (scale.ok) return (int64_t)((double)LONGSHOT_RDTSC() * scale.ns_per);
#endif
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    static const int64_t freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    return perf_ticks_to_ns(t.QuadPart, freq);
}
// (longshot) The per-draw phases (PROF_HOT) run a few thousand times a frame, and each timer is two counter reads: ~25k
// reads a frame were ~2% of the replay thread. One draw in eight is timed, picked at random per thread, and counted eight
// times: the outermost PROF_HOT on the thread picks, and those nested in it follow, so a phase never reads more than the
// one around it. What is slow and rare inside (a program or pipeline made, a texture created or uploaded, a wait) is timed
// by PROF / PROF_EXACT and counted once as it is, sampled draw or not: the PROF_HOT scopes around it weigh only the rest.
// Every scope timed (prof_full): RX_VK_PROF_ALL=1, RX_VK_SLOW_LOG, and while RX_VK_BENCH replays its frame.
inline std::atomic<int> prof_full{env_on("RX_VK_PROF_ALL") || getenv("RX_VK_SLOW_LOG") ? 1 : 0};
struct ProfThread {
    uint32_t rng;    // (xorshift32, seeded at the thread's first pick)
    int open, k;     // (the PROF_HOT scopes open, and the outermost one's weight: 0 not timed)
    int64_t exact;   // (the nanoseconds PROF / PROF_EXACT timed on this thread so far)
};
inline constinit thread_local ProfThread prof_t{};
struct ProfScope {
    int phase;   // (-1: PROF_EXACT, no phase of its own)
    int64_t t0, x0;
    explicit ProfScope(int p) : phase(p), t0(prof_now()), x0(prof_t.exact) {}
    ~ProfScope() {
        const int64_t dt = prof_now() - t0;
        if (phase >= 0) prof_ns[phase] += dt;
        prof_t.exact = x0 + dt;   // (what was exact inside is part of dt: not counted twice)
    }
};
/// A thread's first state: splitmix64 of a counter, so the threads' sequences are unrelated; never 0, xorshift's fixed point
inline uint32_t prof_seed() {
    static std::atomic<uint64_t> threads{0};
    uint64_t z = (threads.fetch_add(1, std::memory_order_relaxed) + 1) * 0x9E3779B97F4A7C15ull;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return (uint32_t)((z ^ z >> 31) >> 32) | 1u;
}
inline int prof_pick(ProfThread& t) {   // (the weight: 8 one time in eight, else 0; 1 when every scope is timed)
    if (prof_full.load(std::memory_order_relaxed)) return 1;
    if (!t.rng) t.rng = prof_seed();
    t.rng ^= t.rng << 13, t.rng ^= t.rng >> 17, t.rng ^= t.rng << 5;
    return t.rng >> 29 ? 0 : 8;   // (the top bits: xorshift's low ones are its weakest)
}
struct ProfScopeHot {
    int phase, k;
    int64_t t0, x0;
    explicit ProfScopeHot(int p) : phase(p) {
        ProfThread& t = prof_t;
        if (!t.open++) t.k = prof_pick(t);
        k = t.k, x0 = t.exact, t0 = k ? prof_now() : 0;
    }
    ~ProfScopeHot() {
        ProfThread& t = prof_t;
        const int64_t x = t.exact - x0;   // (timed exactly inside: once, as it is)
        if (k) prof_ns[phase] += (prof_now() - t0 - x) * k + x;
        else if (x) prof_ns[phase] += x;
        t.open--;
    }
};
} // namespace mkwvk
#define PROF(phase) ::mkwvk::ProfScope prof_scope_##phase(::mkwvk::phase)
#define PROF_HOT(phase) ::mkwvk::ProfScopeHot prof_scope_##phase(::mkwvk::phase)   // (the per-draw phases: sampled, above)
#define PROF_EXACT() ::mkwvk::ProfScope prof_scope_exact(-1)   // (a slow, rare path inside them: timed exactly, above)
