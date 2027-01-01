// (longshot) Texture packs on this back end (d3d_texture_packs.h; docs/d3d12.md section 8.16). The rules are the Vulkan back end's
// (docs/dev/reference/architecture.md#texture-packs-replace-at-upload, gpu/vk/texture_pack.h, gpu/vk/vk_texture.cpp pack_*): a texture is
// known by its bytes, in two stages; the pack's image is a texture of its own, for a draw that samples the whole of it, and the game's
// own stays what copies, passes and storage views use; the game's thread never waits for one.
//
// What differs here:
// - a texture is looked up when a draw takes it, not at its upload: there is no walk over all of them when the packs change;
// - the levels are made on the decode thread, as D3D12 has no blit, and the list only copies them;
// - on a console, where the game and the renderer share 5 GB, the images have a ceiling of their own (RX_D3D12_TEX_PACKS_MB, 96), their
//   sides are halved down to 1024, they are held in blocks, and one is decoded only while there is room for the decoding
//   (d3d_texture_packs_plan.h). What does not fit stays the game's own.
#include "d3d_texture_packs.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>

#include "d3d_recorder.h"
#include "d3d_retry.h"
#include "d3d_texture_packs_plan.h"

#include "../../game/game.h"
#include "../vk/texture_pack.h"

namespace d3d {

namespace tp = mkwvk::texture_pack;

namespace {
/// kGone: let go for the room under the ceiling, its textures still naming it: decoded again once one of them is drawn
enum { kQueued, kDecoding, kDecoded, kFailed, kReady, kGone };
constexpr uint64_t kDrawnLately = 120;       // (presents: an image no draw asked for in so many makes room for another)
constexpr int64_t kLookNs = 2'000'000;       // (a frame's time for looking textures up, one at least: a large one's hash takes some ms)
constexpr uint64_t kBandBytes = 4ull << 20;  // (given to the upload ring at once, which holds 8 MB at least)
}  // namespace

/// A pack's image, for every texture with the bytes it replaces
struct PackImage {
    uint32_t id = 0;              // (the game side's, of the replacement)
    int state = kQueued;          // (packs_mu)
    bool srgb = false;            // (its levels averaged as light)
    int channels = 4;             // (the format's it stands for)
    uint32_t side_from = 0;       // (packs_mu: refused at a smaller side for want of room: asked again at this one)
    const char* name = nullptr;   // (the game side's strings, good for the process)
    const char* mod = nullptr;
    packs::Chain chain;           // (decoded, until it is on the GPU)
    uint32_t level = 0, row = 0;  // (the next to copy)
    Ref<ID3D12Resource> res;
    SrvCache views;
    int users = 0;                // (packs_mu: the textures it stands for now)
    uint64_t asked = 0;           // (packs_mu: the presents counted when a draw last asked for it)
    uint64_t bytes = 0;           // (packs_mu: what it holds)
    uint64_t last_frame = 0;      // (the presents counted when a texture last let it go: the oldest goes first)
    uint64_t last_value = 0;      // (the timeline's value of the last list that reads it)
    bool busy() const { return state == kQueued || state == kDecoding; }
};

namespace {
std::mutex packs_mu;   // (the images, their queue and the counts: the decode thread's and the replay's)
std::condition_variable packs_cv;
tp::Images<PackImage> images;
std::deque<PackImage*> waiting;   // (to decode)
std::vector<PackImage*> decoded;  // (to give to the GPU)
uint64_t decoded_bytes = 0;       // (of those)
bool ceiling_met = false;         // (an image a draw asks for waits for room under the ceiling)
uint64_t frame = 0;               // (the presents counted)

// (replay_mu)
std::unique_ptr<const tp::Table> table;
uint64_t table_no = 0;            // (0: no pack has replaced a texture in this run)
uint64_t seen = 0;                // (the game side's generation the table is of)
int64_t looked_ns = 0;            // (this frame's)
int64_t room_at = 0;              // (an image the process had no room for: the next try)
tp::Counts counts;
int64_t st_stands = 0, st_ends = 0, st_given = 0;
struct Grave {
    Ref<ID3D12Resource> res;
    uint64_t value = 0;
};
std::vector<std::unique_ptr<Grave>> graves;   // (let go of, until the GPU is past the last list that reads them)

const packs::Most& most() {
    static const packs::Most m = packs::most_of(memory_limit_mb(), env_int("RX_D3D12_TEX_PACKS_MB", -1),
                                                std::min<uint32_t>(GAME_TEXTURE_PACK_MAX_SIDE, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION));
    return m;
}

/// (packs_mu) Whether a texture that is drawn has it
bool drawn_lately(const PackImage& i) { return i.users > 0 && i.asked + kDrawnLately >= frame; }

/// (packs_mu) The image to decode next, taken out of the queue, and the largest side it is decoded at; null: none now
PackImage* next_image(uint32_t* side) {
    if (decoded_bytes && decoded_bytes >= most().decoded) return nullptr;
    *side = packs::side_now(process_memory_mb(), memory_limit_mb(), GAME_TEXTURE_PACK_MAX_SIDE);
    if (!*side) return nullptr;
    if (!packs::one_more(images.bytes(), most())) {
        for (const PackImage* i : waiting) ceiling_met |= drawn_lately(*i);
        return nullptr;
    }
    for (auto it = waiting.begin(); it != waiting.end(); ++it) {
        PackImage* const i = *it;
        if (!drawn_lately(*i) || i->side_from > *side) continue;
        waiting.erase(it);
        return i;
    }
    return nullptr;
}

/// An image decoded by the game side and made into what the GPU takes: its levels, in blocks on a console
bool decode(PackImage& img, uint32_t side, packs::Chain* out, uint32_t size[2]) {
    uint32_t w = 0, h = 0;
    void* const px = host->game_texture_replacement_image(img.id, side, &w, &h);   // (the game side logs why not)
    bool ok = px && w && h;
    if (ok) {
        const MayRunOut may;
        try {
            *out = packs::chain_make((const uint8_t*)px, w, h, most().side, img.srgb);
        } catch (const std::bad_alloc&) {
            ok = false;
        }
    }
    if (px) host->game_texture_replacement_free(px);
    if (ok && most().blocks) {
        const MayRunOut may;
        try {
            if (const packs::Held held = packs::blocks_for(*out, img.channels); held != packs::Held::kRgba8) *out = packs::blocks_make(*out, held);
        } catch (const std::bad_alloc&) {   // (as it is, then)
        }
    }
    size[0] = w, size[1] = h;
    return ok;
}

/// The packs' decode thread, one image at a time
void decode_thread() {
    thread_named(L"lsmod-texdec");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        PackImage* img = nullptr;
        uint32_t side = 0;
        {
            std::unique_lock lk(packs_mu);
            packs_cv.wait(lk, [] { return !waiting.empty(); });
            img = next_image(&side);
            if (!img) {   // (no room now, or nothing uses those that wait: looked at again)
                packs_cv.wait_for(lk, std::chrono::milliseconds(100));
                continue;
            }
            img->state = kDecoding;
        }
        packs::Chain chain;
        uint32_t size[2]{};
        const bool ok = decode(*img, side, &chain, size);
        int said = 0;
        const packs::Chain::Level top = ok ? chain.levels[0] : packs::Chain::Level{};
        const uint64_t bytes = chain.px.size();
        const char *const name = img->name, *const mod = img->mod;   // (once it is decoded the replay may let it go: packs_frame)
        {
            std::lock_guard lk(packs_mu);
            if (ok) {
                static int told;
                said = ++told;
                img->chain = std::move(chain);
                img->bytes = bytes, decoded_bytes += bytes;
                img->state = kDecoded;
                decoded.push_back(img);
            } else if (side < std::min(packs::kConsoleSide, (uint32_t)GAME_TEXTURE_PACK_MAX_SIDE) && memory_limit_mb()) {
                img->side_from = packs::kConsoleSide;   // (it may be larger than there was room for: once more, with more)
                img->state = kQueued;
                waiting.push_back(img);
            } else {
                img->state = kFailed;
            }
        }
        if (said && (said <= 8 || said % 100 == 0))
            logf("d3d12: texture packs: %s from %s: %ux%u, held at %ux%u in %s: %.1f MB with its levels (%d so far)", name ? name : "?",
                 mod ? mod : "?", size[0], size[1], top.w, top.h, top.row == top.w * 4 ? "RGBA8" : "blocks", (double)bytes / 1048576.0, said);
    }
}

bool wanted() {
    static const bool on = [] {
        if (!host->game_texture_replacement || !host->game_texture_replacement_image || !host->game_texture_replacement_free ||
            !host->game_texture_replacements_generation)
            return false;
        if (env_int("RX_VK_TEX_PACKS", 1) == 0) {
            logf("d3d12: texture packs: off (RX_VK_TEX_PACKS=0): the game's own textures are drawn");
            return false;
        }
        return true;
    }();
    return on;
}

/// (replay_mu) The table of the packs on now, read from the game side when its generation moved; the decode thread starts with the
/// first replacement
void table_read() {
    static bool decoding = false;
    static int64_t again_at = 0;
    uint64_t generation = host->game_texture_replacements_generation();
    if (generation == seen || work_clock() < again_at) return;
    std::unique_ptr<tp::Table> made;
    uint64_t listed = 0;
    for (int tries = 0; tries < 4; tries++) {   // (the packs changed while they were listed: listed again)
        listed = generation;
        made = std::make_unique<tp::Table>();
        GameTextureReplacement r{};
        for (int i = 0; host->game_texture_replacement(i, &r); i++) made->add({r.hash, r.signature, r.size, (int)r.id, r.name, r.mod_id});
        generation = host->game_texture_replacements_generation();
        if (generation == listed) break;
    }
    if (!made->empty() && !decoding) {
        try {
            std::thread(decode_thread).detach();
        } catch (const std::system_error& e) {
            logf("d3d12: texture packs: no thread to decode their images (%s): tried again in 5 s", e.what());
            again_at = work_clock() + 5'000'000'000;
            return;
        }
        decoding = true;
    }
    seen = listed;
    if (made->empty() && !table_no) return;
    const packs::Most& m = most();
    logf("d3d12: texture packs: %zu textures are replaced when the game draws with them; their images: %s", made->size(),
         m.held ? (std::to_string(m.held >> 20) + " MB at most, no side over " + std::to_string(m.side)).c_str() : "in the textures' budget");
    table = std::move(made);
    table_no++;
    std::lock_guard lk(packs_mu);   // (one that could not be read is not remembered past the packs it failed in)
    images.drop([](const PackImage& i) { return i.state == kFailed; });
}

/// The bytes of a texture's storage, in place where they are in one piece
const uint8_t* storage_bytes(uint64_t gpu, uint64_t n, std::vector<uint8_t>& scratch) {
    uint64_t avail = 0;
    if (const uint8_t* p = host->gpu_ptr(gpu, &avail); p && avail >= n) return p;
    scratch.resize((size_t)n);
    for (uint64_t at = 0; at < n; at += 0x10000)
        if (!host->gpu_read(gpu + at, scratch.data() + at, std::min<uint64_t>(0x10000, n - at))) return nullptr;
    return scratch.data();
}

const tp::Wanted* look_up(const PackAsk& t) {
    const int64_t t0 = work_clock();
    std::vector<uint8_t> scratch;
    const auto read = [&](uint64_t at, uint8_t* to) {
        const uint8_t* const p = storage_bytes(t.gpu + at, 64, scratch);
        if (p) std::memcpy(to, p, 64);
        return p != nullptr;
    };
    const auto bytes = [&](uint64_t at, uint64_t n) { return storage_bytes(t.gpu + at, n, scratch); };
    const tp::Wanted* const w = tp::lookup(*table, t.size, 0, read, bytes, &counts);
    looked_ns += work_clock() - t0;
    return w;
}

void stand_for(PackUse& u, const PackAsk& t, const tp::Wanted& w) {
    std::lock_guard lk(packs_mu);
    PackImage* img = images.find((uint64_t)w.index);
    if (!img) {
        auto made = std::make_unique<PackImage>();
        made->id = (uint32_t)w.index, made->srgb = t.kind == 2, made->channels = t.channels, made->name = w.name, made->mod = w.mod;
        img = images.add((uint64_t)w.index, std::move(made));
        waiting.push_back(img);
    } else if (img->state == kFailed) {
        return;   // (the game's own, as the game side's log said)
    }
    tp::Images<PackImage>::attach(img);
    u.image = img;
    packs_cv.notify_one();
    if (++st_stands <= 8 || st_stands % 500 == 0)
        logf("d3d12: texture packs: texture %#llx %ux%u NVN %#x: %s from %s (%lld so far; %lld looked at, %lld signatures, %lld hashed)",
             (unsigned long long)t.gpu, t.width, t.height, (unsigned)t.format, w.name ? w.name : "?", w.mod ? w.mod : "?", (long long)st_stands,
             (long long)counts.looked, (long long)counts.signatures, (long long)counts.hashed);
}

/// The image's texture, its levels not copied yet. false: no room now
bool texture_made(PackImage& img) {
    if (img.res) return true;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = img.chain.levels[0].w, rd.Height = img.chain.levels[0].h;
    rd.DepthOrArraySize = 1, rd.MipLevels = (UINT16)img.chain.levels.size(), rd.SampleDesc.Count = 1;
    rd.Format = packs::made_format(img.chain.held);
    if (!memory_room(img.chain.px.size(), "a texture pack's image")) return false;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(img.res.put())),
                   "CreateCommittedResource (a texture pack's image)"))
        return false;
    name_object(img.res.get(), "a texture pack's image, %ux%u", img.chain.levels[0].w, img.chain.levels[0].h);
    return true;
}

/// As much of the image's levels copied as `left` bytes allow. true: all of them are, and it may be sampled
bool levels_copied(PackImage& img, uint64_t* left) {
    const uint32_t tall = img.chain.held == packs::Held::kRgba8 ? 1 : 4;   // (a row's texels)
    while (img.level < img.chain.levels.size()) {
        const packs::Chain::Level& l = img.chain.levels[img.level];
        const uint64_t pitch = (l.row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(uint64_t)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        const uint32_t rows = (uint32_t)std::min<uint64_t>(l.rows - img.row, std::max<uint64_t>(1, std::min(kBandBytes, *left) / pitch));
        if (*left < pitch) return false;   // (the next frame's)
        ID3D12Resource* buf = nullptr;
        uint64_t off = 0;
        uint8_t* const p = ring_upload(pitch * rows, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &buf, &off);
        if (!p) return false;
        for (uint32_t y = 0; y < rows; y++) std::memcpy(p + y * pitch, img.chain.px.data() + l.at + (size_t)(img.row + y) * l.row, l.row);
        ID3D12GraphicsCommandList* const c = cmd();   // (after the ring's take, which may send the open one)
        if (!c) return false;
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = img.res.get(), dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, dst.SubresourceIndex = img.level;
        src.pResource = buf, src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Offset = off;
        src.PlacedFootprint.Footprint = {packs::view_format(img.chain.held, false), (l.w + tall - 1) / tall * tall, rows * tall, 1, (UINT)pitch};
        c->CopyTextureRegion(&dst, 0, img.row * tall, 0, &src, nullptr), list_copied();
        *left -= std::min(*left, pitch * rows);
        img.last_value = dev.signaled + 1;
        if ((img.row += rows) >= l.rows) img.level++, img.row = 0;
    }
    ID3D12GraphicsCommandList* const c = cmd();
    if (!c) return false;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = img.res.get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    c->ResourceBarrier(1, &b);
    img.last_value = dev.signaled + 1;
    return true;
}

/// (packs_mu) An image that goes is no longer one to give to the GPU
void undecoded(PackImage& i) {
    if (i.state != kDecoded) return;
    decoded.erase(std::find(decoded.begin(), decoded.end(), &i));
    decoded_bytes -= std::min<uint64_t>(decoded_bytes, i.chain.px.size());
}
/// (replay_mu) Its texture let go once the GPU is past the last list that reads it
void bury(PackImage& i) {
    if (!i.res) return;
    graves.push_back(std::make_unique<Grave>());
    graves.back()->value = i.last_value;
    graves.back()->res.p = i.res.p, i.res.p = nullptr;
}

/// (packs_mu not held) The decoded images given to the GPU, a frame's share
void give_to_the_gpu() {
    std::vector<PackImage*> list;
    {
        std::lock_guard lk(packs_mu);
        list = decoded;
    }
    uint64_t left = most().frame;
    for (PackImage* const i : list) {
        if (!i->res && work_clock() < room_at) continue;
        if (!texture_made(*i)) {
            room_at = work_clock() + 1'000'000'000;
            continue;
        }
        if (!levels_copied(*i, &left)) break;
        const D3D12_RESOURCE_DESC rd = desc_of(i->res.get());
        D3D12_RESOURCE_ALLOCATION_INFO ai{};
        dev.dev->GetResourceAllocationInfo(&ai, 0, 1, &rd);
        std::lock_guard lk(packs_mu);
        decoded_bytes -= std::min<uint64_t>(decoded_bytes, i->chain.px.size());
        if (ai.SizeInBytes != ~0ull) i->bytes = ai.SizeInBytes;
        i->chain.px = {};
        i->state = kReady;
        st_given++;
        decoded.erase(std::find(decoded.begin(), decoded.end(), i));
        packs_cv.notify_one();
    }
}
}  // namespace

bool packs_on() { return table_no != 0; }

PackUse::~PackUse() {
    if (!process_ending) pack_let_go(*this);
}

void pack_let_go(PackUse& u) {
    if (!u.image) return;
    std::lock_guard lk(packs_mu);
    tp::Images<PackImage>::detach(u.image, frame);
    u.image = nullptr;
    st_ends++;
}

ID3D12Resource* pack_image(PackUse& u, const PackAsk& t, SrvCache** views, int* blocks) {
    if (u.table != table_no || u.upload != t.upload) {
        // (a frame's time for it: one that waits is the game's own until its turn. Not one that has an image, whose bytes may be others now)
        if (!u.image && looked_ns >= kLookNs) return nullptr;
        const tp::Wanted* const w = t.kind && t.size ? look_up(t) : nullptr;
        u.table = table_no, u.upload = t.upload;
        if (!w || !u.image || u.image->id != (uint32_t)w->index) {
            pack_let_go(u);
            if (w) stand_for(u, t, *w);
        }
    }
    PackImage* const img = u.image;
    if (!img) return nullptr;
    {
        std::lock_guard lk(packs_mu);
        img->asked = frame;
        if (img->state == kGone) img->state = kQueued, waiting.push_back(img), packs_cv.notify_one();
        if (img->state != kReady) return nullptr;
    }
    img->last_value = dev.signaled + 1;
    *views = &img->views, *blocks = (int)img->chain.held;
    return img->res.get();
}

void packs_frame(int level) {
    if (!wanted() || dev.lost) return;
    table_read();
    if (!packs_on()) return;
    looked_ns = 0;
    give_to_the_gpu();
    std::vector<std::unique_ptr<PackImage>> gone;
    int evicted = 0;
    bool full = false;
    {
        std::lock_guard lk(packs_mu);
        frame++;
        const packs::Most& m = most();
        const bool short_of = level >= 2 || ceiling_met;
        // (what nothing uses is kept for the next that does, but near the console's limit, or while another waits for its room)
        gone = images.drop([&](const PackImage& i) { return i.state == kGone || (short_of && (i.state == kDecoded || i.state == kReady)); });
        for (auto& i : images.trim(m.held ? m.held : 256ull << 20)) gone.push_back(std::move(i));
        for (const auto& i : gone) undecoded(*i);
        // (then those of textures no draw asked for lately, the longest ago first: the game keeps an area's textures long after it)
        for (; level >= 2 || (ceiling_met && !packs::one_more(images.bytes(), m)); evicted++) {
            PackImage* oldest = nullptr;
            images.each([&](PackImage& i) {
                if ((i.state == kDecoded || i.state == kReady) && !drawn_lately(i) && (!oldest || i.asked < oldest->asked)) oldest = &i;
            });
            if (!oldest) {
                full = ceiling_met && gone.empty() && !evicted;
                break;
            }
            undecoded(*oldest);
            bury(*oldest);
            oldest->chain = {}, oldest->views = {}, oldest->level = oldest->row = 0;
            oldest->bytes = 0, oldest->state = kGone;
        }
        ceiling_met = false;
        if (!gone.empty() || evicted) packs_cv.notify_one();
    }
    for (auto& i : gone) bury(*i);
    static bool told = false;
    if (full && !told) {
        told = true;
        logf("d3d12: texture packs: their images take all of the %llu MB they may (RX_D3D12_TEX_PACKS_MB): the other textures stay the game's own "
             "until some are not drawn for a while", (unsigned long long)(most().held >> 20));
    }
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    std::erase_if(graves, [done](const std::unique_ptr<Grave>& g) { return g->value <= done; });
}

uint64_t packs_held() {
    if (!packs_on()) return 0;
    std::lock_guard lk(packs_mu);
    return images.bytes();
}

std::string packs_line() {
    if (!packs_on()) return {};
    std::lock_guard lk(packs_mu);
    char b[200];
    snprintf(b, sizeof b, "; texture packs: %zu images, %llu MB, %zu to decode, %lld on the GPU so far; %lld textures took one, %lld let go",
             images.count(), (unsigned long long)(images.bytes() >> 20), waiting.size(), (long long)st_given, (long long)st_stands, (long long)st_ends);
    return b;
}

}  // namespace d3d
