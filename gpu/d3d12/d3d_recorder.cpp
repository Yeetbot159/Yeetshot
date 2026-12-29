// (longshot) The recorder (d3d_recorder.h, RX_D3D12_RECORDER): its ring, its thread and the command list proxy that packs the
// replay's calls. The proxy's methods below QueryInterface are made from the D3D12 headers' interfaces, in their order: each
// call whose arguments are values or arrays is packed (the arrays copied); the few others (none the back end calls now) are made
// on the real list at once, the recorder settled first, and counted in the 5 s line
#include "d3d_recorder.h"

#include "d3d_crumbs.h"
#include "d3d_stall.h"

#include <immintrin.h>

#include <thread>

namespace d3d {

namespace rec {
Producer prod;
}

namespace {
using rec::kRingBytes;
using rec::prod;

// (the recorder's side, and what both read)
alignas(64) std::atomic<uint64_t> handed{0};   // the packets up to here are the recorder's to make (the producer's publish)
alignas(64) std::atomic<uint64_t> made{0};     // the recorder made the packets up to here
alignas(64) std::atomic<int> sleeping{0};      // the recorder sleeps on handed (the producer wakes it)
std::atomic<int64_t> busy_ns{0};               // the recorder's time making packets

using WaitOnAddressFn = BOOL(WINAPI*)(volatile VOID*, PVOID, SIZE_T, DWORD);
using WakeByAddressFn = VOID(WINAPI*)(PVOID);
WaitOnAddressFn wait_on_address;
WakeByAddressFn wake_by_address;

bool started, unusable;
std::mutex proxies_mu;   // (recorder_real may be asked on any thread: DRED's report)
std::vector<std::pair<ID3D12GraphicsCommandList*, ID3D12GraphicsCommandList*>> proxies;   // (proxy, real)

// (replay_mu) the 5 s line's counts
struct Counts {
    int64_t lists = 0, settles = 0, settle_ns = 0, wakes = 0, full = 0, full_ns = 0;
    struct AtOnce {
        const char* name;
        int64_t n;
    } at_once[24]{};
} st;

constexpr int64_t kSpinNs = 100'000;   // (the recorder looks for packets this long before it sleeps)

void backoff(unsigned i) {
    if (i < 2048 || !SwitchToThread()) _mm_pause();
}

/// (the recorder) No packets past r: looked for a while, then slept until the producer hands some over
void idle(uint64_t r) {
    const int64_t t0 = work_clock();
    for (unsigned i = 1;; i++) {
        _mm_pause();
        if (handed.load(std::memory_order_acquire) != r) return;
        if ((i & 255) == 0 && work_clock() - t0 > kSpinNs) break;
    }
    sleeping.store(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);   // (with publish's: one sees the other's store)
    if (handed.load(std::memory_order_relaxed) == r) {
        if (wait_on_address)
            wait_on_address(reinterpret_cast<volatile VOID*>(&handed), &r, sizeof r, 2);
        else
            Sleep(0);
    }
    sleeping.store(0, std::memory_order_relaxed);
}

void recorder_main() {
    thread_named(L"recorder");
    replay_thread_priority("recorder");
    uint64_t r = 0;
    for (;;) {
        const uint64_t w = handed.load(std::memory_order_acquire);
        if (w == r) {
            idle(r);
            continue;
        }
        const int64_t t0 = work_clock();
        const Waiting why("the recorder making the driver's calls");
        while (r != w) {
            const auto* p = reinterpret_cast<const rec::Packet*>(prod.base + (r & (kRingBytes - 1)));
            if (p->run) p->run(p);
            r += p->size;
        }
        // (the views it made are in the shader-visible heap, write-combined memory, whose stores a release store does not
        // order: in memory before settle's thread points the page table at them, which the GPU reads at once)
        _mm_sfence();
        made.store(r, std::memory_order_release);
        busy_ns.fetch_add(work_clock() - t0, std::memory_order_relaxed);
    }
}

/// (replay_mu) The ring and the thread, the first time a list wants them: false when the ring could not be had
bool start() {
    void* ring = VirtualAlloc(nullptr, kRingBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!ring) {
        unusable = true;
        logf("d3d12: the recorder: no %zu MB ring (%lu): the replay makes its calls itself", kRingBytes >> 20, GetLastError());
        return false;
    }
    if (HMODULE k = GetModuleHandleW(L"kernelbase.dll")) {
        wait_on_address = reinterpret_cast<WaitOnAddressFn>(reinterpret_cast<void*>(GetProcAddress(k, "WaitOnAddress")));
        wake_by_address = reinterpret_cast<WakeByAddressFn>(reinterpret_cast<void*>(GetProcAddress(k, "WakeByAddressSingle")));
        if (!wait_on_address || !wake_by_address) wait_on_address = nullptr, wake_by_address = nullptr;
    }
    prod.base = static_cast<uint8_t*>(ring);
    prod.room_to = kRingBytes;
    started = true;
    std::thread(recorder_main).detach();   // (Longshot ends in ExitProcess: nothing joins it)
    logf("d3d12: the recorder: the replay's command list calls and descriptor writes go to a thread of their own "
         "(RX_D3D12_RECORDER, a %zu MB ring)",
         kRingBytes >> 20);
    return true;
}

/// (replay_mu) A call the proxy does not pack: the recorder settled, so that it comes after everything before it; counted, and
/// logged the first time
void at_once(const char* name) {
    rec::settle();
    for (auto& a : st.at_once) {
        if (a.name == name) {
            a.n++;
            return;
        }
        if (!a.name) {
            a.name = name, a.n = 1;
            logf("d3d12: the recorder: %s is made on the replay's thread, the recorder settled first (not packed)", name);
            return;
        }
    }
}

/// (replay_mu, RX_D3D12_MEMOS & 32) What a proxy's list holds of the graphics roots' constants and tables and of the vertex and
/// index buffers, as the calls packed for it set them: a call that sets what the list holds is left out (docs/d3d12.md section
/// 4.3). It knows only the calls it saw, so it forgets wherever the list may hold something else: all of it when the list is
/// reset past the proxy (cmd) or handed out itself (cmd_direct; recorder_memo_forget), at ClearState, ExecuteBundle and
/// ExecuteIndirect (a bundle or a command signature may set any of it) and at every call the proxy makes at once (the real
/// list used past it); the root arguments at SetGraphicsRootSignature; the tables at SetDescriptorHeaps. With the bit off it
/// keeps track all the same: turned on within a list, it leaves out only what the list holds
struct ListMemo {
    static constexpr UINT kRoots = 64, kWords = 64;   // (a root signature's most parameters, and words)
    static constexpr UINT kSlots = D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;
    static inline int64_t asked = 0, left = 0;        // (recorder_line's: the calls it was asked about, left out)
    uint64_t words_known[kRoots]{};                   // (a root's constants: a bit a word, its value in words)
    uint32_t words[kRoots][kWords]{};
    uint64_t tables_known = 0;                        // (a bit a root parameter: its table in tables)
    UINT64 tables[kRoots]{};
    uint32_t slots_known = 0;                         // (a bit a vertex buffer slot: its view in slots)
    D3D12_VERTEX_BUFFER_VIEW slots[kSlots]{};
    bool index_known = false;
    D3D12_INDEX_BUFFER_VIEW index{};

    void forget() {
        forget_roots();
        slots_known = 0;
        index_known = false;
    }
    void forget_roots() {
        std::memset(words_known, 0, sizeof words_known);
        tables_known = 0;
    }
    void forget_tables() { tables_known = 0; }

    static bool same(const D3D12_VERTEX_BUFFER_VIEW& a, const D3D12_VERTEX_BUFFER_VIEW& b) {
        return a.BufferLocation == b.BufferLocation && a.SizeInBytes == b.SizeInBytes && a.StrideInBytes == b.StrideInBytes;
    }
    static bool same(const D3D12_INDEX_BUFFER_VIEW& a, const D3D12_INDEX_BUFFER_VIEW& b) {
        return a.BufferLocation == b.BufferLocation && a.SizeInBytes == b.SizeInBytes && a.Format == b.Format;
    }
    /// Whether the call is left out: the list holds what it sets, and the bit is on
    static bool leave_out(bool held) {
        asked++;
        if (!held || !(memos_now.load(std::memory_order_relaxed) & 32)) return false;
        left++;
        return true;
    }
    bool constants(UINT root, UINT n, const void* src, UINT at) {
        if (root >= kRoots) return false;
        if (!src || !n || at >= kWords || n > kWords - at) {   // (none a root signature takes: made, and the root forgotten)
            words_known[root] = 0;
            return false;
        }
        const uint64_t bits = (n == 64 ? ~0ull : (1ull << n) - 1) << at;
        const bool held = (words_known[root] & bits) == bits && !std::memcmp(&words[root][at], src, n * 4u);
        if (!held) {
            std::memcpy(&words[root][at], src, n * 4u);
            words_known[root] |= bits;
        }
        return leave_out(held);
    }
    bool table(UINT root, UINT64 ptr) {
        if (root >= kRoots) return false;
        const bool held = (tables_known >> root & 1) && tables[root] == ptr;
        tables[root] = ptr;
        tables_known |= 1ull << root;
        return leave_out(held);
    }
    bool vertex_buffers(UINT first, UINT n, const D3D12_VERTEX_BUFFER_VIEW* v) {
        if (first >= kSlots || !n || n > kSlots - first) return false;
        const uint32_t bits = (uint32_t)(((1ull << n) - 1) << first);
        if (!v) {   // (the slots emptied: made, and not kept)
            slots_known &= ~bits;
            return false;
        }
        bool held = (slots_known & bits) == bits;
        for (UINT i = 0; held && i < n; i++) held = same(slots[first + i], v[i]);
        if (!held) {
            std::memcpy(&slots[first], v, n * sizeof *v);
            slots_known |= bits;
        }
        return leave_out(held);
    }
    bool index_buffer(const D3D12_INDEX_BUFFER_VIEW* v) {
        if (!v) {   // (emptied: made, and not kept)
            index_known = false;
            return false;
        }
        const bool held = index_known && same(index, *v);
        index = *v;
        index_known = true;
        return leave_out(held);
    }
};

/// The proxy of one slot's list (d3d_device.cpp's): it lives as long as the slot, as the list does
class ListProxy final : public ID3D12GraphicsCommandList6 {
public:
    explicit ListProxy(ID3D12GraphicsCommandList6* r) : real(r) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D12Object) || riid == __uuidof(ID3D12DeviceChild) ||
            riid == __uuidof(ID3D12CommandList) || riid == __uuidof(ID3D12GraphicsCommandList) ||
            riid == __uuidof(ID3D12GraphicsCommandList1) || riid == __uuidof(ID3D12GraphicsCommandList2) ||
            riid == __uuidof(ID3D12GraphicsCommandList3) || riid == __uuidof(ID3D12GraphicsCommandList4) ||
            riid == __uuidof(ID3D12GraphicsCommandList5) || riid == __uuidof(ID3D12GraphicsCommandList6)) {
            *out = static_cast<ID3D12GraphicsCommandList6*>(this);
            return S_OK;
        }
        at_once("QueryInterface");   // (another interface of the list, the debug layer's: the real list's, used at once)
        return real->QueryInterface(riid, out);
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }   // (the slot holds it)
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    ListMemo memo;   // (RX_D3D12_MEMOS & 32: what the list holds of what the calls below set; recorder_memo_forget)

    // ---- made from the headers (gpu/d3d12/recorder_proxy.py) ----
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT *pDataSize, void *pData) override {
        memo.forget();
        at_once("GetPrivateData");
        return real->GetPrivateData(guid, pDataSize, pData);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT DataSize, const void *pData) override {
        memo.forget();
        at_once("SetPrivateData");
        return real->SetPrivateData(guid, DataSize, pData);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown *pData) override {
        memo.forget();
        at_once("SetPrivateDataInterface");
        return real->SetPrivateDataInterface(guid, pData);
    }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR Name) override {
        memo.forget();
        at_once("SetName");
        return real->SetName(Name);
    }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void **ppvDevice) override {
        memo.forget();
        at_once("GetDevice");
        return real->GetDevice(riid, ppvDevice);
    }
    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override {
        memo.forget();
        at_once("GetType");
        return real->GetType();
    }
    HRESULT STDMETHODCALLTYPE Close() override {
        memo.forget();
        at_once("Close");
        return real->Close();
    }
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator *pAllocator, ID3D12PipelineState *pInitialState) override {
        memo.forget();
        at_once("Reset");
        return real->Reset(pAllocator, pInitialState);
    }
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState *pPipelineState) override {
        memo.forget();
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pPipelineState] { l->ClearState(pPipelineState); });
    }
    void STDMETHODCALLTYPE DrawInstanced(UINT VertexCountPerInstance, UINT InstanceCount, UINT StartVertexLocation, UINT StartInstanceLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        const uint32_t crumb = crumb_put(CrumbOp::draw, VertexCountPerInstance, InstanceCount, 0);
        Pack(0).call([l, crumb, VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation] { crumb_begin(l, crumb), l->DrawInstanced(VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation), crumb_end(l, crumb); });
    }
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT IndexCountPerInstance, UINT InstanceCount, UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        const uint32_t crumb = crumb_put(CrumbOp::draw, IndexCountPerInstance, InstanceCount, 0);
        Pack(0).call([l, crumb, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation] { crumb_begin(l, crumb), l->DrawIndexedInstanced(IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation), crumb_end(l, crumb); });
    }
    void STDMETHODCALLTYPE Dispatch(UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ) override {
        ID3D12GraphicsCommandList6* l = real;
        const uint32_t crumb = crumb_put(CrumbOp::dispatch, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
        Pack(0).call([l, crumb, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ] { crumb_begin(l, crumb), l->Dispatch(ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ), crumb_end(l, crumb); });
    }
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT64 NumBytes) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pDstBuffer, DstOffset, pSrcBuffer, SrcOffset, NumBytes] { l->CopyBufferRegion(pDstBuffer, DstOffset, pSrcBuffer, SrcOffset, NumBytes); });
    }
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION *pDst, UINT DstX, UINT DstY, UINT DstZ, const D3D12_TEXTURE_COPY_LOCATION *pSrc, const D3D12_BOX *pSrcBox) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(2 * sizeof(D3D12_TEXTURE_COPY_LOCATION) + sizeof(D3D12_BOX));
        const auto* d = k.put(pDst, 1);
        const auto* s = k.put(pSrc, 1);
        const auto* b = k.put(pSrcBox, 1);
        k.call([l, DstX, DstY, DstZ, b, d, s] { l->CopyTextureRegion(d, DstX, DstY, DstZ, s, b); });
    }
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource *pDstResource, ID3D12Resource *pSrcResource) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pDstResource, pSrcResource] { l->CopyResource(pDstResource, pSrcResource); });
    }
    void STDMETHODCALLTYPE CopyTiles(ID3D12Resource *pTiledResource, const D3D12_TILED_RESOURCE_COORDINATE *pTileRegionStartCoordinate, const D3D12_TILE_REGION_SIZE *pTileRegionSize, ID3D12Resource *pBuffer, UINT64 BufferStartOffsetInBytes, D3D12_TILE_COPY_FLAGS Flags) override {
        memo.forget();
        at_once("CopyTiles");
        return real->CopyTiles(pTiledResource, pTileRegionStartCoordinate, pTileRegionSize, pBuffer, BufferStartOffsetInBytes, Flags);
    }
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource *pDstResource, UINT DstSubresource, ID3D12Resource *pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pDstResource, DstSubresource, pSrcResource, SrcSubresource, Format] { l->ResolveSubresource(pDstResource, DstSubresource, pSrcResource, SrcSubresource, Format); });
    }
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY PrimitiveTopology) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, PrimitiveTopology] { l->IASetPrimitiveTopology(PrimitiveTopology); });
    }
    void STDMETHODCALLTYPE RSSetViewports(UINT NumViewports, const D3D12_VIEWPORT *pViewports) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(NumViewports * sizeof(D3D12_VIEWPORT));
        const auto* v = k.put(pViewports, NumViewports);
        k.call([l, NumViewports, v] { l->RSSetViewports(NumViewports, v); });
    }
    void STDMETHODCALLTYPE RSSetScissorRects(UINT NumRects, const D3D12_RECT *pRects) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(NumRects * sizeof(D3D12_RECT));
        const auto* r = k.put(pRects, NumRects);
        k.call([l, NumRects, r] { l->RSSetScissorRects(NumRects, r); });
    }
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT BlendFactor[ 4 ]) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(4 * sizeof(FLOAT));
        const FLOAT* f = k.put(BlendFactor, 4);
        k.call([l, f] { l->OMSetBlendFactor(f); });
    }
    void STDMETHODCALLTYPE OMSetStencilRef(UINT StencilRef) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, StencilRef] { l->OMSetStencilRef(StencilRef); });
    }
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState *pPipelineState) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pPipelineState] { l->SetPipelineState(pPipelineState); });
    }
    void STDMETHODCALLTYPE ResourceBarrier(UINT NumBarriers, const D3D12_RESOURCE_BARRIER *pBarriers) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(NumBarriers * sizeof(D3D12_RESOURCE_BARRIER));
        const auto* b = k.put(pBarriers, NumBarriers);
        k.call([l, NumBarriers, b] { l->ResourceBarrier(NumBarriers, b); });
    }
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList *pCommandList) override {
        memo.forget();
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pCommandList] { l->ExecuteBundle(pCommandList); });
    }
    void STDMETHODCALLTYPE SetDescriptorHeaps(UINT NumDescriptorHeaps, ID3D12DescriptorHeap *const *ppDescriptorHeaps) override {
        memo.forget_tables();
        ID3D12GraphicsCommandList6* l = real;
        Pack k(NumDescriptorHeaps * sizeof(ID3D12DescriptorHeap*));
        ID3D12DescriptorHeap* const* h = k.put(ppDescriptorHeaps, NumDescriptorHeaps);
        k.call([l, NumDescriptorHeaps, h] { l->SetDescriptorHeaps(NumDescriptorHeaps, h); });
    }
    void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature *pRootSignature) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pRootSignature] { l->SetComputeRootSignature(pRootSignature); });
    }
    void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature *pRootSignature) override {
        memo.forget_roots();
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pRootSignature] { l->SetGraphicsRootSignature(pRootSignature); });
    }
    void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BaseDescriptor] { l->SetComputeRootDescriptorTable(RootParameterIndex, BaseDescriptor); });
    }
    void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) override {
        if (memo.table(RootParameterIndex, BaseDescriptor.ptr)) return;
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BaseDescriptor] { l->SetGraphicsRootDescriptorTable(RootParameterIndex, BaseDescriptor); });
    }
    void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT RootParameterIndex, UINT SrcData, UINT DestOffsetIn32BitValues) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, SrcData, DestOffsetIn32BitValues] { l->SetComputeRoot32BitConstant(RootParameterIndex, SrcData, DestOffsetIn32BitValues); });
    }
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT RootParameterIndex, UINT SrcData, UINT DestOffsetIn32BitValues) override {
        if (memo.constants(RootParameterIndex, 1, &SrcData, DestOffsetIn32BitValues)) return;
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, SrcData, DestOffsetIn32BitValues] { l->SetGraphicsRoot32BitConstant(RootParameterIndex, SrcData, DestOffsetIn32BitValues); });
    }
    void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT RootParameterIndex, UINT Num32BitValuesToSet, const void *pSrcData, UINT DestOffsetIn32BitValues) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(Num32BitValuesToSet * 4u);
        const uint32_t* c = k.put(static_cast<const uint32_t*>(pSrcData), Num32BitValuesToSet);
        k.call([l, DestOffsetIn32BitValues, Num32BitValuesToSet, RootParameterIndex, c] { l->SetComputeRoot32BitConstants(RootParameterIndex, Num32BitValuesToSet, c, DestOffsetIn32BitValues); });
    }
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT RootParameterIndex, UINT Num32BitValuesToSet, const void *pSrcData, UINT DestOffsetIn32BitValues) override {
        if (memo.constants(RootParameterIndex, Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues)) return;
        ID3D12GraphicsCommandList6* l = real;
        Pack k(Num32BitValuesToSet * 4u);
        const uint32_t* c = k.put(static_cast<const uint32_t*>(pSrcData), Num32BitValuesToSet);
        k.call([l, DestOffsetIn32BitValues, Num32BitValuesToSet, RootParameterIndex, c] { l->SetGraphicsRoot32BitConstants(RootParameterIndex, Num32BitValuesToSet, c, DestOffsetIn32BitValues); });
    }
    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BufferLocation] { l->SetComputeRootConstantBufferView(RootParameterIndex, BufferLocation); });
    }
    void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BufferLocation] { l->SetGraphicsRootConstantBufferView(RootParameterIndex, BufferLocation); });
    }
    void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BufferLocation] { l->SetComputeRootShaderResourceView(RootParameterIndex, BufferLocation); });
    }
    void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BufferLocation] { l->SetGraphicsRootShaderResourceView(RootParameterIndex, BufferLocation); });
    }
    void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BufferLocation] { l->SetComputeRootUnorderedAccessView(RootParameterIndex, BufferLocation); });
    }
    void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, RootParameterIndex, BufferLocation] { l->SetGraphicsRootUnorderedAccessView(RootParameterIndex, BufferLocation); });
    }
    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW *pView) override {
        if (memo.index_buffer(pView)) return;
        ID3D12GraphicsCommandList6* l = real;
        Pack k(sizeof(D3D12_INDEX_BUFFER_VIEW));
        const auto* v = k.put(pView, 1);
        k.call([l, v] { l->IASetIndexBuffer(v); });
    }
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT StartSlot, UINT NumViews, const D3D12_VERTEX_BUFFER_VIEW *pViews) override {
        if (memo.vertex_buffers(StartSlot, NumViews, pViews)) return;
        ID3D12GraphicsCommandList6* l = real;
        Pack k(NumViews * sizeof(D3D12_VERTEX_BUFFER_VIEW));
        const auto* v = k.put(pViews, NumViews);
        k.call([l, NumViews, StartSlot, v] { l->IASetVertexBuffers(StartSlot, NumViews, v); });
    }
    void STDMETHODCALLTYPE SOSetTargets(UINT StartSlot, UINT NumViews, const D3D12_STREAM_OUTPUT_BUFFER_VIEW *pViews) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(NumViews && pViews ? NumViews * sizeof(D3D12_STREAM_OUTPUT_BUFFER_VIEW) : 0);
        const auto* v = NumViews && pViews ? k.put(pViews, NumViews) : nullptr;
        k.call([l, NumViews, StartSlot, v] { l->SOSetTargets(StartSlot, NumViews, v); });
    }
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT NumRenderTargetDescriptors, const D3D12_CPU_DESCRIPTOR_HANDLE *pRenderTargetDescriptors, BOOL RTsSingleHandleToDescriptorRange, const D3D12_CPU_DESCRIPTOR_HANDLE *pDepthStencilDescriptor) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k((NumRenderTargetDescriptors + 1) * sizeof(D3D12_CPU_DESCRIPTOR_HANDLE));
        const auto* r = k.put(pRenderTargetDescriptors, RTsSingleHandleToDescriptorRange ? (NumRenderTargetDescriptors ? 1u : 0u) : NumRenderTargetDescriptors);
        const auto* d = k.put(pDepthStencilDescriptor, 1);
        k.call([l, NumRenderTargetDescriptors, RTsSingleHandleToDescriptorRange, d, r] { l->OMSetRenderTargets(NumRenderTargetDescriptors, r, RTsSingleHandleToDescriptorRange, d); });
    }
    void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE DepthStencilView, D3D12_CLEAR_FLAGS ClearFlags, FLOAT Depth, UINT8 Stencil, UINT NumRects, const D3D12_RECT *pRects) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(NumRects * sizeof(D3D12_RECT));
        const auto* r = k.put(pRects, NumRects);
        k.call([l, ClearFlags, Depth, DepthStencilView, NumRects, Stencil, r] { l->ClearDepthStencilView(DepthStencilView, ClearFlags, Depth, Stencil, NumRects, r); });
    }
    void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE RenderTargetView, const FLOAT ColorRGBA[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(4 * sizeof(FLOAT) + NumRects * sizeof(D3D12_RECT));
        const FLOAT* c = k.put(ColorRGBA, 4);
        const auto* r = k.put(pRects, NumRects);
        k.call([l, NumRects, RenderTargetView, c, r] { l->ClearRenderTargetView(RenderTargetView, c, NumRects, r); });
    }
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource *pResource, const UINT Values[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(4 * sizeof(UINT) + NumRects * sizeof(D3D12_RECT));
        const UINT* v = k.put(Values, 4);
        const auto* r = k.put(pRects, NumRects);
        k.call([l, NumRects, ViewCPUHandle, ViewGPUHandleInCurrentHeap, pResource, r, v] { l->ClearUnorderedAccessViewUint(ViewGPUHandleInCurrentHeap, ViewCPUHandle, pResource, v, NumRects, r); });
    }
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource *pResource, const FLOAT Values[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(4 * sizeof(FLOAT) + NumRects * sizeof(D3D12_RECT));
        const FLOAT* v = k.put(Values, 4);
        const auto* r = k.put(pRects, NumRects);
        k.call([l, NumRects, ViewCPUHandle, ViewGPUHandleInCurrentHeap, pResource, r, v] { l->ClearUnorderedAccessViewFloat(ViewGPUHandleInCurrentHeap, ViewCPUHandle, pResource, v, NumRects, r); });
    }
    void STDMETHODCALLTYPE DiscardResource(ID3D12Resource *pResource, const D3D12_DISCARD_REGION *pRegion) override {
        memo.forget();
        at_once("DiscardResource");
        return real->DiscardResource(pResource, pRegion);
    }
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pQueryHeap, Type, Index] { l->BeginQuery(pQueryHeap, Type, Index); });
    }
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pQueryHeap, Type, Index] { l->EndQuery(pQueryHeap, Type, Index); });
    }
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT StartIndex, UINT NumQueries, ID3D12Resource *pDestinationBuffer, UINT64 AlignedDestinationBufferOffset) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pQueryHeap, Type, StartIndex, NumQueries, pDestinationBuffer, AlignedDestinationBufferOffset] { l->ResolveQueryData(pQueryHeap, Type, StartIndex, NumQueries, pDestinationBuffer, AlignedDestinationBufferOffset); });
    }
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource *pBuffer, UINT64 AlignedBufferOffset, D3D12_PREDICATION_OP Operation) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pBuffer, AlignedBufferOffset, Operation] { l->SetPredication(pBuffer, AlignedBufferOffset, Operation); });
    }
    void STDMETHODCALLTYPE SetMarker(UINT Metadata, const void *pData, UINT Size) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(Size);
        const uint8_t* d = k.put(static_cast<const uint8_t*>(pData), Size);
        k.call([l, Metadata, Size, d] { l->SetMarker(Metadata, d, Size); });
    }
    void STDMETHODCALLTYPE BeginEvent(UINT Metadata, const void *pData, UINT Size) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(Size);
        const uint8_t* d = k.put(static_cast<const uint8_t*>(pData), Size);
        k.call([l, Metadata, Size, d] { l->BeginEvent(Metadata, d, Size); });
    }
    void STDMETHODCALLTYPE EndEvent() override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l] { l->EndEvent(); });
    }
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature *pCommandSignature, UINT MaxCommandCount, ID3D12Resource *pArgumentBuffer, UINT64 ArgumentBufferOffset, ID3D12Resource *pCountBuffer, UINT64 CountBufferOffset) override {
        memo.forget();
        ID3D12GraphicsCommandList6* l = real;
        const uint32_t crumb = crumb_put(CrumbOp::indirect, 0, 0, 0, (int32_t)ArgumentBufferOffset);
        Pack(0).call([l, crumb, pCommandSignature, MaxCommandCount, pArgumentBuffer, ArgumentBufferOffset, pCountBuffer, CountBufferOffset] { crumb_begin(l, crumb), l->ExecuteIndirect(pCommandSignature, MaxCommandCount, pArgumentBuffer, ArgumentBufferOffset, pCountBuffer, CountBufferOffset), crumb_end(l, crumb); });
    }
    void STDMETHODCALLTYPE AtomicCopyBufferUINT(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT Dependencies, ID3D12Resource *const *ppDependentResources, const D3D12_SUBRESOURCE_RANGE_UINT64 *pDependentSubresourceRanges) override {
        memo.forget();
        at_once("AtomicCopyBufferUINT");
        return real->AtomicCopyBufferUINT(pDstBuffer, DstOffset, pSrcBuffer, SrcOffset, Dependencies, ppDependentResources, pDependentSubresourceRanges);
    }
    void STDMETHODCALLTYPE AtomicCopyBufferUINT64(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT Dependencies, ID3D12Resource *const *ppDependentResources, const D3D12_SUBRESOURCE_RANGE_UINT64 *pDependentSubresourceRanges) override {
        memo.forget();
        at_once("AtomicCopyBufferUINT64");
        return real->AtomicCopyBufferUINT64(pDstBuffer, DstOffset, pSrcBuffer, SrcOffset, Dependencies, ppDependentResources, pDependentSubresourceRanges);
    }
    void STDMETHODCALLTYPE OMSetDepthBounds(FLOAT Min, FLOAT Max) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, Min, Max] { l->OMSetDepthBounds(Min, Max); });
    }
    void STDMETHODCALLTYPE SetSamplePositions(UINT NumSamplesPerPixel, UINT NumPixels, D3D12_SAMPLE_POSITION *pSamplePositions) override {
        memo.forget();
        at_once("SetSamplePositions");
        return real->SetSamplePositions(NumSamplesPerPixel, NumPixels, pSamplePositions);
    }
    void STDMETHODCALLTYPE ResolveSubresourceRegion(ID3D12Resource *pDstResource, UINT DstSubresource, UINT DstX, UINT DstY, ID3D12Resource *pSrcResource, UINT SrcSubresource, D3D12_RECT *pSrcRect, DXGI_FORMAT Format, D3D12_RESOLVE_MODE ResolveMode) override {
        memo.forget();
        at_once("ResolveSubresourceRegion");
        return real->ResolveSubresourceRegion(pDstResource, DstSubresource, DstX, DstY, pSrcResource, SrcSubresource, pSrcRect, Format, ResolveMode);
    }
    void STDMETHODCALLTYPE SetViewInstanceMask(UINT Mask) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, Mask] { l->SetViewInstanceMask(Mask); });
    }
    void STDMETHODCALLTYPE WriteBufferImmediate(UINT Count, const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER *pParams, const D3D12_WRITEBUFFERIMMEDIATE_MODE *pModes) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(Count * (sizeof(D3D12_WRITEBUFFERIMMEDIATE_PARAMETER) + sizeof(D3D12_WRITEBUFFERIMMEDIATE_MODE)));
        const auto* p = k.put(pParams, Count);
        const auto* m = k.put(pModes, Count);
        k.call([l, Count, m, p] { l->WriteBufferImmediate(Count, p, m); });
    }
    void STDMETHODCALLTYPE SetProtectedResourceSession(ID3D12ProtectedResourceSession *pProtectedResourceSession) override {
        memo.forget();
        at_once("SetProtectedResourceSession");
        return real->SetProtectedResourceSession(pProtectedResourceSession);
    }
    void STDMETHODCALLTYPE BeginRenderPass(UINT NumRenderTargets, const D3D12_RENDER_PASS_RENDER_TARGET_DESC *pRenderTargets, const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC *pDepthStencil, D3D12_RENDER_PASS_FLAGS Flags) override {
        memo.forget();
        at_once("BeginRenderPass");
        return real->BeginRenderPass(NumRenderTargets, pRenderTargets, pDepthStencil, Flags);
    }
    void STDMETHODCALLTYPE EndRenderPass() override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l] { l->EndRenderPass(); });
    }
    void STDMETHODCALLTYPE InitializeMetaCommand(ID3D12MetaCommand *pMetaCommand, const void *pInitializationParametersData, SIZE_T InitializationParametersDataSizeInBytes) override {
        memo.forget();
        at_once("InitializeMetaCommand");
        return real->InitializeMetaCommand(pMetaCommand, pInitializationParametersData, InitializationParametersDataSizeInBytes);
    }
    void STDMETHODCALLTYPE ExecuteMetaCommand(ID3D12MetaCommand *pMetaCommand, const void *pExecutionParametersData, SIZE_T ExecutionParametersDataSizeInBytes) override {
        memo.forget();
        at_once("ExecuteMetaCommand");
        return real->ExecuteMetaCommand(pMetaCommand, pExecutionParametersData, ExecutionParametersDataSizeInBytes);
    }
    void STDMETHODCALLTYPE BuildRaytracingAccelerationStructure(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC *pDesc, UINT NumPostbuildInfoDescs, const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC *pPostbuildInfoDescs) override {
        memo.forget();
        at_once("BuildRaytracingAccelerationStructure");
        return real->BuildRaytracingAccelerationStructure(pDesc, NumPostbuildInfoDescs, pPostbuildInfoDescs);
    }
    void STDMETHODCALLTYPE EmitRaytracingAccelerationStructurePostbuildInfo(const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC *pDesc, UINT NumSourceAccelerationStructures, const D3D12_GPU_VIRTUAL_ADDRESS *pSourceAccelerationStructureData) override {
        memo.forget();
        at_once("EmitRaytracingAccelerationStructurePostbuildInfo");
        return real->EmitRaytracingAccelerationStructurePostbuildInfo(pDesc, NumSourceAccelerationStructures, pSourceAccelerationStructureData);
    }
    void STDMETHODCALLTYPE CopyRaytracingAccelerationStructure(D3D12_GPU_VIRTUAL_ADDRESS DestAccelerationStructureData, D3D12_GPU_VIRTUAL_ADDRESS SourceAccelerationStructureData, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE Mode) override {
        memo.forget();
        at_once("CopyRaytracingAccelerationStructure");
        return real->CopyRaytracingAccelerationStructure(DestAccelerationStructureData, SourceAccelerationStructureData, Mode);
    }
    void STDMETHODCALLTYPE SetPipelineState1(ID3D12StateObject *pStateObject) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, pStateObject] { l->SetPipelineState1(pStateObject); });
    }
    void STDMETHODCALLTYPE DispatchRays(const D3D12_DISPATCH_RAYS_DESC *pDesc) override {
        memo.forget();
        at_once("DispatchRays");
        return real->DispatchRays(pDesc);
    }
    void STDMETHODCALLTYPE RSSetShadingRate(D3D12_SHADING_RATE baseShadingRate, const D3D12_SHADING_RATE_COMBINER *combiners) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack k(2 * sizeof(D3D12_SHADING_RATE_COMBINER));
        const auto* c = k.put(combiners, 2);
        k.call([l, baseShadingRate, c] { l->RSSetShadingRate(baseShadingRate, c); });
    }
    void STDMETHODCALLTYPE RSSetShadingRateImage(ID3D12Resource *shadingRateImage) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, shadingRateImage] { l->RSSetShadingRateImage(shadingRateImage); });
    }
    void STDMETHODCALLTYPE DispatchMesh(UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ) override {
        ID3D12GraphicsCommandList6* l = real;
        Pack(0).call([l, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ] { l->DispatchMesh(ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ); });
    }
    // ---- end of the made part ----

private:
    using Pack = rec::Pack;
    ID3D12GraphicsCommandList6* real;   // (the slot's list as its latest interface: the slot holds the list)
};
}  // namespace

void rec::publish() {
    if (prod.w == prod.published) return;
    prod.published = prod.w;
    handed.store(prod.w, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_seq_cst);   // (with idle's: one sees the other's store)
    if (sleeping.load(std::memory_order_relaxed) && wake_by_address) {
        wake_by_address(reinterpret_cast<PVOID>(&handed));
        st.wakes++;
    }
}

bool recorder_caught_up() {
    const uint64_t to = handed.load(std::memory_order_acquire);
    return made.load(std::memory_order_acquire) == to;
}

void rec::settle() {
    if (!started) return;
    publish();
    if (made.load(std::memory_order_acquire) == prod.w) return;
    const int64_t t0 = work_clock();
    for (unsigned i = 0; made.load(std::memory_order_acquire) != prod.w; i++) backoff(i);
    st.settles++, st.settle_ns += work_clock() - t0;
    prod.room_to = prod.w + kRingBytes;
}

uint8_t* rec::reserve_slow(size_t need) {
    size_t at = (size_t)(prod.w & (kRingBytes - 1));
    const size_t skip = at + need > kRingBytes ? kRingBytes - at : 0;   // (the ring's end left: a marker there)
    const uint64_t to = prod.w + skip + need;
    if (to > prod.room_to) prod.room_to = made.load(std::memory_order_acquire) + kRingBytes;
    if (to > prod.room_to) {   // (the ring is full: the recorder is waited for)
        publish();
        const int64_t t0 = work_clock();
        for (unsigned i = 0; to > (prod.room_to = made.load(std::memory_order_acquire) + kRingBytes); i++) backoff(i);
        st.full++, st.full_ns += work_clock() - t0;
    }
    if (skip) {
        auto* m = reinterpret_cast<Packet*>(prod.base + at);
        m->run = nullptr, m->size = (uint32_t)skip, m->closure = 0;
        prod.w += skip;
        at = 0;
    }
    return prod.base + at;
}

bool recorder_list_opens() {
    static const bool env = env_int("RX_D3D12_RECORDER", 1) != 0;   // (on unless =0)
    const bool ab = host && host->ab_value;
    bool want = (ab ? host->ab_value("RX_D3D12_RECORDER", env) != 0 : env) && !unusable;
    if (want && !started) want = start();
    if (!want && prod.on) rec::settle();
    prod.on = want;
    st.lists += want;
    return want;
}

ID3D12GraphicsCommandList* recorder_proxy(ID3D12GraphicsCommandList* real) {
    ID3D12GraphicsCommandList6* l6 = nullptr;
    if (FAILED(real->QueryInterface(IID_PPV_ARGS(&l6))) || !l6) {
        if (!unusable) logf("d3d12: the recorder: the driver's lists have no ID3D12GraphicsCommandList6: the replay makes its calls itself");
        unusable = true;
        return nullptr;
    }
    auto* p = new ListProxy(l6);   // (kept with the slot, and the reference to the list with it)
    std::lock_guard<std::mutex> g(proxies_mu);
    proxies.push_back({p, real});
    return p;
}

void recorder_memo_forget(ID3D12GraphicsCommandList* proxy) {
    if (proxy) static_cast<ListProxy*>(proxy)->memo.forget();
}

ID3D12GraphicsCommandList* recorder_real(ID3D12GraphicsCommandList* l) {
    std::lock_guard<std::mutex> g(proxies_mu);
    for (const auto& [p, real] : proxies)
        if (p == l) return real;
    return l;
}

std::string recorder_line() {
    static int64_t last_busy, last_packets, last_bytes, last_lists;
    if (!started || st.lists == last_lists) return "";
    const int64_t busy = busy_ns.load(std::memory_order_relaxed);
    char b[400];
    snprintf(b, sizeof b,
             " recorder: %lld lists, %lld packets (%.1f MB), its time %.0f ms; %lld settles (%.1f ms waited), %lld wakes, %lld waits "
             "for room (%.1f ms), %lld calls too big made here",
             (long long)(st.lists - last_lists), (long long)(prod.packets - last_packets),
             (double)(prod.w - last_bytes) / 1048576.0, (double)(busy - last_busy) / 1e6, (long long)st.settles,
             (double)st.settle_ns / 1e6, (long long)st.wakes, (long long)st.full, (double)st.full_ns / 1e6, (long long)prod.big);
    std::string s = b;
    for (auto& a : st.at_once) {
        if (!a.name || !a.n) continue;
        snprintf(b, sizeof b, ", %s %lld", a.name, (long long)a.n);
        s += b;
        a.n = 0;
    }
    // (RX_D3D12_MEMOS & 32: the calls setting what their list held, of those the memo was asked about)
    snprintf(b, sizeof b, ", left out as the list held them %lld of %lld calls", (long long)ListMemo::left,
             (long long)ListMemo::asked);
    s += b;
    ListMemo::left = ListMemo::asked = 0;
    s += ",";
    last_busy = busy, last_packets = (int64_t)prod.packets, last_bytes = (int64_t)prod.w, last_lists = st.lists;
    st.settles = st.settle_ns = st.wakes = st.full = st.full_ns = 0;
    prod.big = 0;
    return s;
}

}  // namespace d3d
