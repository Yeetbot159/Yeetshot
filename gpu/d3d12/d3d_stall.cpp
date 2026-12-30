// (longshot) d3d_stall.h's thread: once a second it tells the waits that last too long, and looks whether the GPU goes on. On the
// console a shader that never ends does not always end in a lost device: one run stood still for a minute with no word of why
// (issue 29). With RX_D3D12_STALL_S set, a GPU that did nothing for that many seconds is given up: the device is removed, which
// ends the waits, tells the draw or dispatch it stopped in and has its program left out from the next start on.
#include "d3d_stall.h"

#include "d3d_crumbs.h"
#include "d3d_internal.h"
#include "d3d_recorder.h"

#include <thread>

namespace d3d {

WaitTable waits;
SubmitWaits submit_waits;

namespace {

void watch() {
    thread_named(L"stall watch");
    const int give_up = env_int("RX_D3D12_STALL_S", 0);
    GpuStill gpu;
    for (;;) {
        Sleep(1000);
        waits.tick([](const char* what, uint64_t key, uint32_t s) {
            if (key) logf("d3d12: standing still: %u s now: %s %016llx", s, what, (unsigned long long)key);
            else logf("d3d12: standing still: %u s now: %s (the last submit's replay waited %d times for pipelines, %.1f s, and %d draws and "
                      "dispatches went on without; %zu jobs queued, %d being made, %llu MB in use)", s, what, submit_waits.n.load(),
                      (double)submit_waits.ns.load() / 1e9, submit_waits.gone.load(), jobs_waiting(), jobs_running(),
                      (unsigned long long)process_memory_mb());
        });
        jobs_tick();
        if (dev.lost || !dev.fence) continue;
        // (signaled read first: work sent after it only makes the GPU look less far behind)
        const uint64_t signaled = dev.signaled;
        const int still = gpu.look(dev.fence->GetCompletedValue(), signaled, recorder_caught_up());
        if (still == 5 || still == 20) {
            logf("d3d12: standing still: the GPU did nothing for %d s: it is at %llu of %llu", still,
                 (unsigned long long)dev.fence->GetCompletedValue(), (unsigned long long)signaled);
            crumbs_tell();
        }
        if (give_up <= 0 || still < give_up) continue;
        Ref<ID3D12Device5> d5;
        if (FAILED(dev.dev->QueryInterface(IID_PPV_ARGS(d5.put())))) continue;
        logf("d3d12: standing still: the GPU did nothing for %d s (RX_D3D12_STALL_S): the device is given up", still);
        d5->RemoveDevice();
        device_ok(dev.dev->GetDeviceRemovedReason(), "the wait for the GPU");
    }
}

}  // namespace

void stall_start() {
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    std::thread(watch).detach();
    if (crumbs_on)
        std::thread([] {   // (not the watch's: a file that hangs holds up nothing)
            thread_named(L"GPU diary");
            for (;; Sleep(100)) crumbs_keep();
        }).detach();
}

}  // namespace d3d
