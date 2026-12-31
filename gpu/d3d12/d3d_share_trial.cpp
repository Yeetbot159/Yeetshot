// (longshot) Whether this driver opens the CPU's memory another way. An Xbox refuses it by its address (OpenExistingHeapFromAddress1,
// 0x80070057), so the game's pools have copies the GPU uses (d3d_copy_pools.h): some 550 MB of the console's 5 GB twice, and
// the CPU's time to keep them alike (https://github.com/yeetbot159/yeetshot/issues/44). Direct3D 12 also opens a file mapping, which
// was never tried there. RX_D3D12_SHARE_TRIAL=1 tries it once in the launcher's Precompile, where no game is lost with the device, and
// the log says what came of it. Nothing uses the answer yet. tests/test_d3d12_warp.py runs it on Windows' software device
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

#include "d3d_cachefile.h"
#include "d3d_internal.h"
#include "d3d_storetrial.h"

namespace d3d {
namespace {

constexpr uint64_t kBytes = 16ull << 20, kHalf = kBytes / 2;

/// The mapping: closed once the GPU is done with what was opened of it
struct Shared {
    HANDLE section = nullptr;
    uint8_t* view = nullptr;
    ~Shared() {
        if (view) UnmapViewOfFile(view);
        if (section) CloseHandle(section);
    }
};

/// The word at i of what the CPU writes: no two pages alike
constexpr uint32_t word_at(uint64_t i) { return (uint32_t)(i * 2654435761u) ^ 0x5bd1e995u; }

/// A buffer over the opened heap, the first half of it copied by the GPU into memory of its own and from there into the second: the CPU's
/// words seen by the GPU, and the GPU's by the CPU. "": they are. busy: the GPU may not be done with it, and all of it stays
std::string shared_copy(ID3D12Heap* heap, uint8_t* view, bool* busy) {
    char why[96];
    const auto failed = [&why](const char* what, HRESULT hr) {
        snprintf(why, sizeof why, "%s: %#lx", what, (unsigned long)hr);
        return std::string(why);
    };
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kBytes, rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    Ref<ID3D12Resource> shared, own;
    HRESULT hr = dev.dev->CreatePlacedResource(heap, 0, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(shared.put()));
    if (FAILED(hr)) return failed("no buffer over it", hr);
    rd.Width = kHalf, rd.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    hr = dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(own.put()));
    if (FAILED(hr)) return failed("no buffer beside it", hr);
    // (a queue of its own: the renderer's timeline knows nothing of this)
    Ref<ID3D12CommandQueue> queue;
    Ref<ID3D12CommandAllocator> room;
    Ref<ID3D12GraphicsCommandList> list;
    Ref<ID3D12Fence> fence;
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(hr = dev.dev->CreateCommandQueue(&qd, IID_PPV_ARGS(queue.put()))) ||
        FAILED(hr = dev.dev->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(room.put()))) ||
        FAILED(hr = dev.dev->CreateCommandList(0, qd.Type, room.get(), nullptr, IID_PPV_ARGS(list.put()))) ||
        FAILED(hr = dev.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.put()))))
        return failed("no queue for it", hr);
    for (uint64_t i = 0; i < kHalf / 4; i++) {
        const uint32_t w = word_at(i);
        std::memcpy(view + i * 4, &w, 4);
    }
    // (both are in COMMON, and take the state each copy asks for)
    list->CopyBufferRegion(own.get(), 0, shared.get(), 0, kHalf);
    D3D12_RESOURCE_BARRIER turn[2]{};
    turn[0].Type = turn[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    turn[0].Transition = {own.get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE};
    turn[1].Transition = {shared.get(), 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST};
    list->ResourceBarrier(2, turn);
    list->CopyBufferRegion(shared.get(), kHalf, own.get(), 0, kHalf);
    turn[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, turn[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    list->ResourceBarrier(1, turn + 1);
    if (FAILED(hr = list->Close())) return failed("its list does not close", hr);
    ID3D12CommandList* const lists[] = {list.get()};
    queue->ExecuteCommandLists(1, lists);
    if (FAILED(hr = queue->Signal(fence.get(), 1))) return failed("its queue takes no signal", hr);
    for (int i = 0; i < 500 && fence->GetCompletedValue() < 1; i++) Sleep(10);
    if (fence->GetCompletedValue() != 1) {   // (all its bits set: the device is lost)
        if (device_there()) {   // (the GPU may write there yet: nothing of it is let go)
            for (IUnknown* held : {(IUnknown*)heap, (IUnknown*)shared.get(), (IUnknown*)own.get(), (IUnknown*)queue.get(), (IUnknown*)room.get(), (IUnknown*)list.get(),
                                   (IUnknown*)fence.get()})
                held->AddRef();
            *busy = true;
            return "the GPU was not done with it in 5 s";
        }
        return "the device was lost with it";
    }
    uint64_t wrong = 0;
    for (uint64_t i = 0; i < kHalf / 4; i++) {
        uint32_t w;
        std::memcpy(&w, view + kHalf + i * 4, 4);
        wrong += w != word_at(i);
    }
    if (!wrong) return {};
    snprintf(why, sizeof why, "%llu of %llu words are not what was written", (unsigned long long)wrong, (unsigned long long)(kHalf / 4));
    return why;
}

uint64_t driver_stamp() {
    uint64_t h = 1469598103934665603ull ^ dev.vendor ^ (uint64_t)dev.device_id << 32;
    for (const std::string& s : {std::string(dev.driver), std::string(dev.name)})
        for (const char c : s) h = (h ^ (uint8_t)c) * 1099511628211ull;
    return h;
}

}  // namespace

bool share_trial() {
    if (!env_on("RX_D3D12_SHARE_TRIAL") || !dev.dev) return true;
    StoreTrial once;
    if (once.open(cache_file("longshot_d3d12_share_trial.bin"), driver_stamp()) != StoreTrial::kUntried) return true;
    if (!once.set(StoreTrial::kTrying)) return true;   // (an end in it would leave no word, and each Precompile would end in it)
    logf("d3d12: shared memory: whether this driver opens a file mapping is tried once (RX_D3D12_SHARE_TRIAL)");
    if (host && host->log_flush) host->log_flush();
    auto mem = std::make_unique<Shared>();
    bool busy = false;
    // (by name: a function an app's kernel does not have would keep the whole DLL from loading)
    const HMODULE kernel = GetModuleHandleW(L"kernelbase.dll");
    using Make = HANDLE(WINAPI*)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCWSTR);
    const auto make = kernel ? reinterpret_cast<Make>(reinterpret_cast<void*>(GetProcAddress(kernel, "CreateFileMappingW"))) : nullptr;
    if (make) mem->section = make(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)kBytes, nullptr);
    if (mem->section) mem->view = static_cast<uint8_t*>(MapViewOfFile(mem->section, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!mem->view) {
        logf("d3d12: shared memory: no file mapping here (error %lu)", GetLastError());
        once.set(StoreTrial::kOff);
        return true;
    }
    Ref<ID3D12Device3> dev3;
    bool works = false;
    if (FAILED(dev.dev->QueryInterface(IID_PPV_ARGS(dev3.put())))) {
        logf("d3d12: shared memory: this runtime has no ID3D12Device3");
    } else {
        for (const bool by_mapping : {true, false}) {
            Ref<ID3D12Heap> heap;
            const HRESULT hr = by_mapping ? dev3->OpenExistingHeapFromFileMapping(mem->section, IID_PPV_ARGS(heap.put()))
                                          : dev3->OpenExistingHeapFromAddress(mem->view, IID_PPV_ARGS(heap.put()));
            const char* const how = by_mapping ? "a file mapping" : "a mapping's address";
            if (FAILED(hr) || !heap) {
                logf("d3d12: shared memory: %s does not open: %#lx", how, (unsigned long)hr);
                if (!device_there()) return false;
                continue;
            }
            const std::string why = shared_copy(heap.get(), mem->view, &busy);
            logf("d3d12: shared memory: %s opens%s%s", how, why.empty() ? ", and the GPU and the CPU see each other's words: it could take the place of the pools' copies" : ", but ",
                 why.c_str());
            if (busy) mem.release();
            if (!device_there()) return false;
            works = why.empty();
            if (works || busy) break;
        }
    }
    once.set(works ? StoreTrial::kWorks : StoreTrial::kOff);
    if (host && host->log_flush) host->log_flush();
    return device_there();
}

}  // namespace d3d
