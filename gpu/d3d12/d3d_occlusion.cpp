// (longshot) The game's occlusion queries on the GPU (RX_D3D12_OCC_QUERIES; d3d_occlusion.h): the query heap, a query around each
// draw that is asked about (d3d_draw.cpp draw_one), and the copy of their counts into memory the CPU reads as each list closes
// (d3d_device.cpp cmd_flush). The replay hands the counts to the game's memory once the GPU passed them (d3d_replay.cpp, count).
#include "d3d_internal.h"
#include "d3d_occlusion.h"

namespace d3d {
namespace {
constexpr uint64_t kOccQueries = 1 << 16;   // (the Market has some 1,500 reports a frame: many frames' worth)

Ref<ID3D12QueryHeap> heap;
Ref<ID3D12Resource> counts;
OccRing ring;
OccRun* asked;         // (replay_mu) the run the draw made now counts for, until it has its query
uint64_t open_query;   // (replay_mu) the query occ_draw_begin began, for occ_draw_end

bool start() {
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
    qd.Count = (UINT)kOccQueries;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kOccQueries * 8;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    const D3D12_RANGE all{0, (SIZE_T)rd.Width};
    if (!memory_room(rd.Width * 2, "the game's occlusion queries") ||
        !device_ok(dev.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(heap.put())), "CreateQueryHeap (the game's occlusion queries)") ||
        !device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(counts.put())),
                   "CreateCommittedResource (the game's occlusion queries)") ||
        FAILED(counts->Map(0, &all, &p))) {
        logf("d3d12: the game's occlusion queries: none could be made, every object stays visible");
        heap.reset(), counts.reset();
        return false;
    }
    name_object(heap.get(), "the game's occlusion queries");
    name_object(counts.get(), "the game's occlusion queries: their counts");
    ring.start(static_cast<volatile uint64_t*>(p), kOccQueries);
    logf("d3d12: the game's occlusion queries get the GPU's counts (RX_D3D12_OCC_QUERIES)");
    return true;
}
int wanted() {
    static const int v = env_int("RX_D3D12_OCC_QUERIES", 0);
    return v;
}
}  // namespace

bool occ_on() {
    static const bool on = wanted() > 0 && dev.dev && start();
    return on;
}

// (a run with a draw that writes colour is not counted, as the Vulkan back end's: a box is depth alone, and a query's end waits for
// its draw. RX_D3D12_OCC_QUERIES=2: counted too)
// (depth: there is a depth target, it was used since it was made, and no target was refused in the last pictures. Near a console's
// memory limit one is refused, its clear and its draws go nowhere, and the next one made begins empty: no box passes a test against
// that, and every object of the scene read as hidden for the pictures after it)
void occ_ask(OccRun& run, bool colour, bool depth) {
    asked = nullptr;
    if (!run.open || run.unknown) return;
    if (run.full() || !depth || (colour && wanted() < 2)) run.unknown = true;
    else asked = &run;
}
void occ_asked() {
    if (asked) asked->unknown = true;   // (left out, or drawn a way that has no query: its count is not known)
    asked = nullptr;
}

bool occ_draw_begin(ID3D12GraphicsCommandList* l) {
    if (!asked || !heap || !dev.fence || dev.lost || !ring.take([] { return dev.fence->GetCompletedValue(); }, &open_query)) return false;
    asked->took(open_query);
    asked = nullptr;
    l->BeginQuery(heap.get(), D3D12_QUERY_TYPE_OCCLUSION, (UINT)(open_query % kOccQueries));
    return true;
}
void occ_draw_end(ID3D12GraphicsCommandList* l) {
    l->EndQuery(heap.get(), D3D12_QUERY_TYPE_OCCLUSION, (UINT)(open_query % kOccQueries));
}

void occ_list_closing(ID3D12GraphicsCommandList* l, uint64_t value) {
    if (!heap || !counts || dev.lost) return;
    ring.list_ends(value, [&](uint64_t slot, uint64_t n) {
        l->ResolveQueryData(heap.get(), D3D12_QUERY_TYPE_OCCLUSION, (UINT)slot, (UINT)n, counts.get(), slot * 8);
    });
}

bool occ_sum(uint64_t first, uint64_t n, uint64_t* out) { return ring.sum(first, n, out); }

}  // namespace d3d
