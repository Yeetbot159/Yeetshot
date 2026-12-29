// (longshot) The Direct3D 12 back end's recorder (RX_D3D12_RECORDER, d3d_recorder.cpp; docs/d3d12.md section 6): the
// replay's command list calls and descriptor writes packed into a ring, made in turn on a thread of their own, which closes,
// executes and signals each list as the replay sent it. The replay spent a third of its time in the driver for them (the market,
// ~5 ms a frame): that goes to the recorder, side by side with the replay's own work. Vulkan's is gpu/vk/vk_recorder.h.
//
// The producer is whoever holds replay_mu. A list opened with the switch on (cmd) gives the replay its proxy, which packs every
// call; the descriptor writes go through view_* below while it is on (RTV and DSV slots are read as a list is recorded, the view
// cache's as it copies: their writes keep their place among the calls). A packet is a header, the arrays its pointers point to,
// copied, and the call's lambda, trivially copyable, capturing those copies and its arguments by value
#pragma once
#include "d3d_internal.h"

#include <cstring>
#include <new>
#include <type_traits>

namespace d3d::rec {

constexpr size_t kRingBytes = size_t(4) << 20;      // (~2-4 seconds of the market's calls; saves 12 MB on Series S)
constexpr size_t kMaxPacket = size_t(64) << 10;     // (a packet's room at most: a bigger call is made at once, settled first)
constexpr size_t kClosureMax = 96;                  // (a call's lambda at most)
constexpr size_t kMaxPuts = 4;                      // (a call's arrays at most: each starts 16-aligned)
constexpr size_t kPublishBytes = size_t(8) << 10;   // (handed to the recorder each time this much was packed, and at each send)

struct alignas(16) Packet {
    void (*run)(const Packet*);   // (null: the ring goes on at its start)
    uint32_t size;                // (the bytes to the next packet, 16-aligned)
    uint32_t closure;             // (the lambda's offset in it)
};
static_assert(sizeof(Packet) == 16, "a packet's header is 16 bytes");

/// (replay_mu) The producer's side of the ring
struct Producer {
    uint8_t* base = nullptr;
    uint64_t w = 0;           // packed so far, bytes
    uint64_t published = 0;   // w as last handed to the recorder
    uint64_t room_to = 0;     // w may go up to this without looking at the recorder's place again
    bool on = false;          // calls go to the recorder: the open list's switch, and the descriptor writes' until the next opens
    uint64_t packets = 0;     // packed so far
    uint64_t big = 0;         // calls too big to pack, made at once (settled first)
};
extern Producer prod;

void publish();                       // (replay_mu) what was packed handed to the recorder (it is woken when it sleeps)
void settle();                        // (replay_mu) until the recorder made everything packed (published first)
uint8_t* reserve_slow(size_t need);   // (replay_mu) room for a packet: past the ring's end, or the recorder waited for

inline size_t align16(size_t n) { return (n + 15) & ~size_t(15); }

/// (replay_mu) Room for a packet of up to need bytes, contiguous, at prod.w
inline uint8_t* reserve(size_t need) {
    const size_t at = (size_t)(prod.w & (kRingBytes - 1));
    if (at + need <= kRingBytes && prod.w + need <= prod.room_to) return prod.base + at;
    return reserve_slow(need);
}

template <class F>
void thunk(const Packet* p) {
    (*reinterpret_cast<const F*>(reinterpret_cast<const uint8_t*>(p) + p->closure))();
}

/// (replay_mu) One call: Pack k(the bytes of its arrays); each array copied in with k.put (its copy's address back); then
/// k.call(a lambda capturing the copies and the arguments by value). With the recorder off the arrays are not copied and the
/// lambda runs at once; a call too big for a packet runs at once with the recorder settled first
class Pack {
public:
    explicit Pack(size_t arrays) {
        if (!prod.on) {
            direct_ = true;
            return;
        }
        const size_t need = sizeof(Packet) + align16(arrays) + 16 * kMaxPuts + kClosureMax;
        if (need > kMaxPacket) {
            settle();
            prod.big++;
            direct_ = true;
            return;
        }
        p_ = reserve(need);
        used_ = sizeof(Packet);
    }
    Pack(const Pack&) = delete;
    Pack& operator=(const Pack&) = delete;

    template <class T>
    const T* put(const T* src, size_t n) {
        if (direct_) return src;
        if (!src || !n) return nullptr;
        T* d = reinterpret_cast<T*>(p_ + used_);
        std::memcpy(static_cast<void*>(d), src, n * sizeof(T));
        used_ += align16(n * sizeof(T));
        return d;
    }

    template <class F>
    void call(const F& f) {
        static_assert(std::is_trivially_copyable<F>::value && std::is_trivially_destructible<F>::value,
                      "a packed call captures by value");
        static_assert(sizeof(F) <= kClosureMax && alignof(F) <= 16, "a packed call's lambda fits its room");
        if (direct_) return f();
        auto* h = reinterpret_cast<Packet*>(p_);
        h->closure = (uint32_t)used_;
        ::new (static_cast<void*>(p_ + used_)) F(f);
        used_ += align16(sizeof(F));
        h->run = &thunk<F>;
        h->size = (uint32_t)used_;
        prod.w += used_;
        prod.packets++;
        if (prod.w - prod.published >= kPublishBytes) publish();
    }

private:
    uint8_t* p_ = nullptr;
    size_t used_ = 0;
    bool direct_ = false;
};

}  // namespace d3d::rec

namespace d3d {

/// (replay_mu, cmd) A list opens: whether the recorder takes it (RX_D3D12_RECORDER, read once a list so that HOS_AB may flip
/// it). Turned off, the recorder is settled first: what follows is made here, after what it was handed
bool recorder_list_opens();
/// (replay_mu, cmd) The proxy that packs a list's calls (made once a slot; null: the list cannot be proxied, the recorder stays
/// off). Its QueryInterface gives itself for the list's interfaces up to ID3D12GraphicsCommandList6, the real list's for others
/// (settled first)
ID3D12GraphicsCommandList* recorder_proxy(ID3D12GraphicsCommandList* real);
/// (replay_mu) What a proxy recorder_proxy made knows its list holds (RX_D3D12_MEMOS & 32, d3d_recorder.cpp ListMemo)
/// forgotten: the list was reset past the proxy (cmd), or is handed out itself (cmd_direct)
void recorder_memo_forget(ID3D12GraphicsCommandList* proxy);
/// The real list of a proxy recorder_proxy made, any other list itself: what the lists' marks are kept by (d3d_diag.cpp, DRED
/// reports the real list)
ID3D12GraphicsCommandList* recorder_real(ID3D12GraphicsCommandList* l);
/// (replay_mu) The recorder's line for the replay's 5 s report: empty while it took no list
std::string recorder_line();
/// (any thread) It made everything handed to it: the lists closed so far are on the queue
bool recorder_caught_up();

/// (replay_mu) The descriptor writes: packed while the recorder is on, else made at once
inline void view_cbv(const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ID3D12Device* x = dev.dev.get();
    const D3D12_CONSTANT_BUFFER_VIEW_DESC d = *desc;
    rec::Pack(0).call([x, d, h] { x->CreateConstantBufferView(&d, h); });
}
inline void view_srv(ID3D12Resource* r, const D3D12_SHADER_RESOURCE_VIEW_DESC* d, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ID3D12Device* x = dev.dev.get();
    if (!rec::prod.on) return x->CreateShaderResourceView(r, d, h);
    if (r) r->AddRef();   // (held until it is made: a resource let go meanwhile would be gone)
    const D3D12_SHADER_RESOURCE_VIEW_DESC c = d ? *d : D3D12_SHADER_RESOURCE_VIEW_DESC{};
    const bool has = d != nullptr;
    rec::Pack(0).call([x, r, c, has, h] {
        x->CreateShaderResourceView(r, has ? &c : nullptr, h);
        if (r) r->Release();
    });
}
inline void view_uav(ID3D12Resource* r, ID3D12Resource* counter, const D3D12_UNORDERED_ACCESS_VIEW_DESC* d,
                     D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ID3D12Device* x = dev.dev.get();
    if (!rec::prod.on) return x->CreateUnorderedAccessView(r, counter, d, h);
    if (r) r->AddRef();
    if (counter) counter->AddRef();
    const D3D12_UNORDERED_ACCESS_VIEW_DESC c = d ? *d : D3D12_UNORDERED_ACCESS_VIEW_DESC{};
    const bool has = d != nullptr;
    rec::Pack(0).call([x, r, counter, c, has, h] {
        x->CreateUnorderedAccessView(r, counter, has ? &c : nullptr, h);
        if (r) r->Release();
        if (counter) counter->Release();
    });
}
inline void view_rtv(ID3D12Resource* r, const D3D12_RENDER_TARGET_VIEW_DESC* d, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ID3D12Device* x = dev.dev.get();
    if (!rec::prod.on) return x->CreateRenderTargetView(r, d, h);
    if (r) r->AddRef();
    const D3D12_RENDER_TARGET_VIEW_DESC c = d ? *d : D3D12_RENDER_TARGET_VIEW_DESC{};
    const bool has = d != nullptr;
    rec::Pack(0).call([x, r, c, has, h] {
        x->CreateRenderTargetView(r, has ? &c : nullptr, h);
        if (r) r->Release();
    });
}
inline void view_dsv(ID3D12Resource* r, const D3D12_DEPTH_STENCIL_VIEW_DESC* d, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ID3D12Device* x = dev.dev.get();
    if (!rec::prod.on) return x->CreateDepthStencilView(r, d, h);
    if (r) r->AddRef();
    const D3D12_DEPTH_STENCIL_VIEW_DESC c = d ? *d : D3D12_DEPTH_STENCIL_VIEW_DESC{};
    const bool has = d != nullptr;
    rec::Pack(0).call([x, r, c, has, h] {
        x->CreateDepthStencilView(r, has ? &c : nullptr, h);
        if (r) r->Release();
    });
}
inline void view_sampler(const D3D12_SAMPLER_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE h) {
    ID3D12Device* x = dev.dev.get();
    const D3D12_SAMPLER_DESC d = *desc;
    rec::Pack(0).call([x, d, h] { x->CreateSampler(&d, h); });
}
/// n descriptors from src to dst (CopyDescriptorsSimple)
inline void view_copy(UINT n, D3D12_CPU_DESCRIPTOR_HANDLE dst, D3D12_CPU_DESCRIPTOR_HANDLE src, D3D12_DESCRIPTOR_HEAP_TYPE type) {
    ID3D12Device* x = dev.dev.get();
    rec::Pack(0).call([x, n, dst, src, type] { x->CopyDescriptorsSimple(n, dst, src, type); });
}

}  // namespace d3d
