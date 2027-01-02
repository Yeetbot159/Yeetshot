// (longshot) The draws' pipelines made before play (docs/d3d12.md section 3.9): Precompile's last step. Where the driver takes the pipeline
// store they are kept on the disk. Where it does not, as on every console that tried, those play asked for are held for the game that starts
// in this process, and none is guessed. A Series S made 2,184 in one session, 26 minutes of its driver's work, and what they draw was
// missing until then (issue 41). First those play asked for, in any run and with any build: each is noted by its program and its state
// (longshot_d3d12_draws.bin), and an update that changes the shaders costs only the time to make them again, not their being missed in
// play. Then those other players' consoles noted and they shared (d3d_drawshare.h), which come with the package: what they saw is made before
// it is seen here. Then, on the disk only, the draws of the lists players sent for Vulkan, with what those do not say taken from the draws noted (d3d_drawstates.h),
// where that gives enough of what play did ask for; for RX_D3D12_DRAWS_AHEAD minutes at a time, the next Precompile going on from there.
#include "d3d_drawlist.h"

#include <sys/stat.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "d3d_cachefile.h"
#include "d3d_crumbs.h"
#include "d3d_drawshare.h"
#include "d3d_internal.h"
#include "d3d_pipeline.h"
#include "d3d_prepare.h"
#include "d3d_prepare_journal.h"
#include "d3d_prepare_room.h"

namespace d3d {
namespace {

using Desc = D3D12_GRAPHICS_PIPELINE_STATE_DESC;
constexpr auto seen_walk = [](auto& d, auto&& f) { draw_seen(d, f); };
constexpr auto hidden_walk = [](auto& d, auto&& f) { draw_hidden(d, f); };

int draws_minutes() {
    static const int minutes = debug_level() > 0 ? 0 : std::max(env_int("RX_D3D12_DRAWS_AHEAD", 0), 0);
    return minutes;
}

std::mutex notes_mu;
DrawStates notes;           // (notes_mu)
bool notes_open = false;    // (notes_mu)

/// (notes_mu held) keep: their states too, for Precompile
bool notes_read(bool keep) {
    static const std::string path = cache_file("longshot_d3d12_draws.bin");
    static const bool ours = cache_lock(path) != 0;   // (another Longshot's otherwise)
    notes_open = true;
    if (ours && notes.open(path, keep)) return true;
    logf("d3d12: %s does not open: the draws' pipelines are not noted for Precompile", path.c_str());
    return false;
}

/// Which of a program's variants a pipeline was made with: its shaders' bytes
uint64_t code_of(const void* vs, size_t vs_bytes, const void* ps, size_t ps_bytes) { return draw_hash(ps, ps_bytes, draw_hash(vs, vs_bytes)); }

/// The pipelines other players shared (scripts/d3d12_pipelines.py merge), what most of them had first: beside this DLL
std::vector<DrawState> shared_read() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&shared_read), &self);
    wchar_t path[MAX_PATH];
    std::wstring at(path, GetModuleFileNameW(self, path, MAX_PATH));
    at = at.substr(0, at.find_last_of(L"\\/") + 1) + L"longshot_d3d12_pipelines.txt";
    std::string text;
    if (FILE* f = _wfopen(at.c_str(), L"rb")) {
        char some[65536];
        for (size_t n; text.size() < (16u << 20) && (n = fread(some, 1, sizeof some, f)) > 0;) text.append(some, n);
        fclose(f);
    }
    size_t bad = 0;
    std::vector<DrawState> all = drawshare::read_parts(text, DrawStates::kMost, &bad);
    if (bad) logf("d3d12: the preparation: %zu parts of the shared pipelines are damaged and left out", bad);
    return all;
}

// ---- the lists' draws

using Heads = std::unordered_map<uint64_t, StageHead>;

/// The vertex and fragment stages of the shader list, by the key the players' lists name them by: read through once (hundreds of MB), and
/// kept beside the caches for the next Precompile. told: asked now and then whether to stop
template <class Told>
Heads heads_of(const std::string& list, Told&& told) {
    struct {
        uint64_t magic = 0x3144414548533344ull, size = 0, time = 0, n = 0;   // ("D3SHEAD1")
    } want, have;
    struct _stat64 st{};
    if (!_stat64(list.c_str(), &st)) want.size = (uint64_t)st.st_size, want.time = (uint64_t)st.st_mtime;
    const std::string path = cache_file("longshot_d3d12_stage_heads.bin");
    std::vector<StageHead> all;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        if (fread(&have, sizeof have, 1, f) == 1 && have.magic == want.magic && have.size == want.size && have.time == want.time && have.n <= (1u << 20)) {
            all.resize((size_t)have.n);
            if (fread(all.data(), sizeof(StageHead), all.size(), f) != all.size()) all.clear();
        }
        fclose(f);
    }
    if (all.empty()) {
        FILE* f = fopen(list.c_str(), "rb");
        SeedList seeds;
        bool whole = f && seed_list_read(f, &seeds);
        std::vector<uint8_t> bytes;
        for (size_t i = 0; whole && i < seeds.stages.size(); i++) {
            const SeedStage& s = seeds.stages[i];
            if (i % 256 == 0 && told()) whole = false;
            if (s.stage > 1 || s.control_bytes < 0xd8) continue;   // (a vertex or a fragment stage's)
            bytes.resize((size_t)s.control_bytes + s.code_bytes);
            StageHead h{};
            if (!_fseeki64(f, s.at, SEEK_SET) && fread(bytes.data(), 1, bytes.size(), f) == bytes.size() &&
                stage_head({bytes.data(), bytes.data() + s.control_bytes, s.code_bytes}, &h) && h.stage >= 0)
                all.push_back(h);
        }
        if (f) fclose(f);
        if (!whole) return {};
        want.n = all.size();
        if (FILE* o = fopen(path.c_str(), "wb")) {
            const bool ok = fwrite(&want, sizeof want, 1, o) == 1 && fwrite(all.data(), sizeof(StageHead), all.size(), o) == all.size();
            if (fclose(o) || !ok) remove(path.c_str());
        }
    }
    Heads out;
    for (const StageHead& h : all) out.emplace(h.key, h);
    return out;
}

/// The bound state a draw of the lists had, as far as they say, and its pipeline's description but for the shaders and the inputs.
/// false: no draw of this back end's
bool listed_drawn(const ListedState& r, State& s, Desc& d) {
    static constexpr int prims[] = {NVN_DRAW_PRIMITIVE_POINTS, NVN_DRAW_PRIMITIVE_LINES, NVN_DRAW_PRIMITIVE_LINE_STRIP, NVN_DRAW_PRIMITIVE_TRIANGLES,
                                    NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP};   // (VkPrimitiveTopology's order)
    if (r.topology >= std::size(prims)) return false;
    s.nvattr = (int)r.nvattr;
    std::memcpy(s.vattr, r.vattr, sizeof s.vattr);
    for (int i = 0; i < 16; i++) {
        s.vstream[i].stride = (decltype(s.vstream[i].stride))r.stride[i], s.vstream[i].divisor = (decltype(s.vstream[i].divisor))r.divisor[i];
        s.vbuf[i].address = 1;   // (bound)
    }
    static_assert(sizeof s.blend[0] == 8, "a record's word");
    std::memcpy(s.blend, r.blend, sizeof s.blend);
    s.color.blend_en = (decltype(s.color.blend_en))r.blend_en, s.color.logic_op = NVN_LOGIC_OP_COPY;
    s.chmask.mask = r.chmask, s.poly.mode = (decltype(s.poly.mode))r.poly_mode, s.depth_clamp = r.depth_clamp != 0;
    s.ms.a2c = (decltype(s.ms.a2c))r.a2c;
    TargetFormats tg;
    target_formats_listed(r, &tg);
    if (!tg.nrt && tg.dsv == DXGI_FORMAT_UNKNOWN) return false;
    Fixed fx;
    fixed_state(s, prims[r.topology], -1, tg.rtv, tg.dsv, tg.samples, &fx);
    d = {};
    d.BlendState = fx.blend, d.SampleMask = fx.sample_mask, d.RasterizerState = fx.raster, d.DepthStencilState = fx.depth;
    d.PrimitiveTopologyType = fx.topology_type, d.NumRenderTargets = tg.nrt, d.DSVFormat = tg.dsv;
    for (UINT i = 0; i < tg.nrt; i++) d.RTVFormats[i] = tg.rtv[i];
    d.SampleDesc.Count = (UINT)std::max(tg.samples, 1);
    return true;
}

// ---- what is made

struct Item {
    uint64_t name = 0, program = 0;
    const DrawState* play = nullptr;       // (one play asked for, here or, shared, on another player's console; else one of the lists:)
    bool shared = false;                   // (its `code` is drawshare::tag_of's, of a build that may be another)
    const ListedState* listed = nullptr;
    DrawHidden hidden{};
};
/// Shared with the workers: one the driver sticks in ends after Precompile has
struct Making {
    std::vector<DrawState> play, shared;
    std::vector<ListedState> listed;
    std::vector<Item> items;
    std::atomic<uint32_t> made{0}, kept{0}, refused{0};
    std::atomic<bool> lost{false};
    bool held = false;   // (in memory, for the game: nothing goes to the disk)
    std::mutex mu;
    DrawsMade done;      // (mu)
};

/// Whether the shaders whose hash is `code` are those the item was drawn with
bool drawn_with(const Item& i, uint64_t code) { return i.shared ? drawshare::tag_of(code) == i.play->code : code == i.play->code; }

/// w.shared put among the items after play's own, those play has left out
void shared_add(Making& w) {
    std::unordered_set<uint64_t> own;
    for (const DrawState& s : w.play) own.insert(drawshare::name_of(s));
    size_t before = 0;
    const size_t from = w.items.size();
    for (const DrawState& s : w.shared) {
        if (own.count(drawshare::name_of(s))) continue;
        Item it;
        it.name = draw_hash("shared", 6, draw_hash(&s, sizeof s)), it.program = s.program, it.play = &s, it.shared = true;
        if (!w.held && w.done.done(it.name, [](const DrawsMade::Key& k) { return pipestore_has({k.a, k.b}, true); })) before++;
        else w.items.push_back(it);
    }
    w.kept += (uint32_t)before;
    logf("d3d12: the preparation: other players shared %zu pipelines, %zu of them are new here and %zu more are kept from before", w.shared.size(), w.items.size() - from, before);
}

/// The guesses for the players' lists added to w.items after the `played` ones there. told: as heads_of's
template <class Told>
void guesses_add(const std::string& list, Making& w, Told&& told) {
    const std::string at = list.substr(0, list.find_last_of("\\/") + 1) + "longshot_pipeline_states_shipped.bin";
    std::vector<DrawState> known = w.play;   // (what other players' consoles had says as much of a draw as this one's)
    known.insert(known.end(), w.shared.begin(), w.shared.end());
    const auto stop_said = [&] { return logf("d3d12: the preparation: no draws of the players' lists are made: %zu that play asked for are too few to go by", known.size()); };
    if (!draws_worth(known.size(), known.size())) return stop_said();
    const Heads heads = heads_of(list, told);
    if (heads.empty()) return;
    std::vector<ListedDraw> draws;
    size_t all = 0, mesh = 0, unknown = 0, unmade = 0;
    auto s = std::make_unique<State>();
    const bool read = listed_read(at, [&](const ListedState& r) {
        const uint32_t place = (uint32_t)all++;
        if (r.mesh) return void(mesh++);   // (their programs are made with a stage the shader list has not)
        const auto vs = heads.find(r.code[0]), fs = heads.find(r.code[1]);
        if (vs == heads.end() || (r.code[1] && fs == heads.end())) return void(unknown++);
        TargetFormats tg;
        target_formats_listed(r, &tg);
        ListedDraw l;
        l.program = drawn_key(vs->second, r.code[1] ? &fs->second : nullptr, r.vattr, tg.types);
        l.vertex = r.code[0], l.fragment = r.code[1], l.at = place;
        if (progcache_has(l.program) <= 0) return void(unmade++);
        Desc d;
        *s = State{};
        if (listed_drawn(r, *s, d) && draw_words(l.seen, d, seen_walk)) draws.push_back(l);
    });
    if (!read) return logf("d3d12: the preparation: %s is not there: only the draws play asked for are made ahead", at.c_str());
    const DrawPicks p = draws_pick(known, draws);
    logf("d3d12: the preparation: the players' lists name %zu draws, %zu of them with shaders kept here (%zu mesh, %zu of no shader of this game "
         "file, %zu with shaders left to play); of %zu pipelines play asked for they name %zu, and the guess gives %zu: %s",
         all, draws.size(), mesh, unknown, unmade, p.tried, p.known, p.found,
         p.picks.empty() ? "not enough to go by, so none is made" : "enough to go by");
    if (p.picks.empty()) return;
    // (the records of those not made yet, as many as the minutes may do: read again, as all of them take 50 MB)
    const size_t most = (size_t)draws_minutes() * 200;
    std::unordered_map<uint32_t, std::vector<size_t>> wanted;   // (by place, the items)
    size_t before = 0;
    for (const DrawPick& k : p.picks) {
        const ListedDraw& l = draws[k.listed];
        Item it;
        it.program = l.program, it.hidden = k.hidden;
        it.name = draw_hash(k.hidden.data(), sizeof k.hidden, draw_hash(l.seen.data(), sizeof l.seen, l.program ^ l.at));
        if (w.done.done(it.name, [](const DrawsMade::Key& key) { return pipestore_has({key.a, key.b}, true); })) {
            before++;
            continue;
        }
        if (w.listed.size() >= most) continue;
        wanted[l.at].push_back(w.items.size()), w.items.push_back(it), w.listed.emplace_back();
    }
    size_t place = 0, n = 0;
    (void)listed_read(at, [&](const ListedState& r) {
        const auto it = wanted.find((uint32_t)place++);
        if (it == wanted.end()) return;
        for (const size_t i : it->second) w.listed[n] = r, w.items[i].listed = &w.listed[n], n++;
    });
    std::erase_if(w.items, [](const Item& i) { return !i.play && !i.listed; });
    w.kept += (uint32_t)before;
    logf("d3d12: the preparation: %zu guesses for them, %zu made by an earlier Precompile; %zu are for this one, the likeliest first, for %d minutes at most",
         p.picks.size(), before, n, draws_minutes());
}

/// (a worker) The item's pipelines, with each of these variants of its program
void item_make(const std::shared_ptr<Making>& w, const Item& item, const std::vector<std::shared_ptr<const Program>>& programs) {
    std::vector<DrawsMade::Key> keys;
    for (const std::shared_ptr<const Program>& p : programs) {
        Desc d{};
        InputLayout il;
        const std::vector<Stage>* stages = &p->stages;
        if (item.play) {
            draw_unwords(item.play->seen, d, seen_walk), draw_unwords(item.play->hidden, d, hidden_walk);
            il.n = item.play->elements;
            for (UINT i = 0; i < il.n; i++) {
                const uint32_t* const e = &item.play->element[i * kDrawElementWords];
                il.e[i] = {"TEXCOORD", e[0], (DXGI_FORMAT)e[1], e[2], e[3], (D3D12_INPUT_CLASSIFICATION)e[4], e[5]};
            }
            if (p->search.size() && drawn_with(item, code_of(p->search[0].dxil.data(), p->search[0].dxil.size(), p->search.size() > 1 ? p->search[1].dxil.data() : nullptr,
                                                             p->search.size() > 1 ? p->search[1].dxil.size() : 0)))
                stages = &p->search;
        } else {
            const auto s = std::make_unique<State>();
            if (!listed_drawn(*item.listed, *s, d)) return;
            draw_unwords(item.hidden, d, hidden_walk);
            input_layout(*s, p->vertex_inputs, &il);
        }
        d.InputLayout = {il.e, il.n};
        PipeKey key{};
        const MadeAhead a = draw_ahead(*p, *stages, d, &key);
        if (a == MadeAhead::kLost) return void(w->lost = true);
        if (a == MadeAhead::kMade) w->made++;
        if (a == MadeAhead::kKept) w->kept++;
        if (a == MadeAhead::kRefused) w->refused++, key = {};
        if (a != MadeAhead::kHad) keys.push_back({key.a, key.b});
        if (w->held)   // (a mesh draw's: its records come of compute stages, made with it as the game waits for all of them)
            for (const Stage& st : p->mesh_cs) {
                const MadeAhead s = stage_ahead(*p, st);
                if (s == MadeAhead::kLost) return void(w->lost = true);
                if (s == MadeAhead::kMade) w->made++;
            }
    }
    if (w->held) return;
    std::lock_guard<std::mutex> g(w->mu);
    w->done.add(item.name, keys);
}

/// The variants of the item's program to make it with: the one play had, where the shaders are as they were; else the two newest
std::vector<std::shared_ptr<const Program>> variants_of(const Item& item) {
    std::vector<std::shared_ptr<const Program>> out;
    for (std::unique_ptr<Program>& kept : progcache_peek(item.program)) {
        const auto had = [&](const std::vector<Stage>& v) {
            return !v.empty() && drawn_with(item, code_of(v[0].dxil.data(), v[0].dxil.size(), v.size() > 1 ? v[1].dxil.data() : nullptr, v.size() > 1 ? v[1].dxil.size() : 0));
        };
        const bool own = item.play && (had(kept->stages) || had(kept->search));
        if (own) out.clear();
        out.push_back(std::move(kept));
        if (own) return out;
    }
    if (out.size() > 2) out.erase(out.begin(), out.end() - 2);
    return out;
}

}  // namespace

void draw_note(uint64_t program, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    if (!draws_minutes() || d.InputLayout.NumElements > kDrawElements) return;
    DrawState s;
    s.program = program, s.code = code_of(d.VS.pShaderBytecode, d.VS.BytecodeLength, d.PS.pShaderBytecode, d.PS.BytecodeLength);
    if (!draw_words(s.seen, d, seen_walk) || !draw_words(s.hidden, d, hidden_walk)) return;
    s.elements = d.InputLayout.NumElements;
    for (UINT i = 0; i < s.elements; i++) {
        const D3D12_INPUT_ELEMENT_DESC& e = d.InputLayout.pInputElementDescs[i];
        const uint32_t w[kDrawElementWords] = {e.SemanticIndex, (uint32_t)e.Format, e.InputSlot, e.AlignedByteOffset, (uint32_t)e.InputSlotClass, e.InstanceDataStepRate};
        std::memcpy(&s.element[i * kDrawElementWords], w, sizeof w);
    }
    std::lock_guard<std::mutex> g(notes_mu);
    if (notes_open || notes_read(false)) notes.add(s);
}

std::unordered_set<uint64_t> draws_wanted() {
    std::unordered_set<uint64_t> out;
    if (!draws_minutes()) return out;
    for (const DrawState& s : shared_read()) out.insert(s.program);
    std::lock_guard<std::mutex> g(notes_mu);
    if (notes_read(true))
        for (const DrawState& s : notes.states()) out.insert(s.program);
    (void)notes_read(false);   // (their states are not kept: 14 MB)
    return out;
}

PrepareEnd prepare_draws(const std::string& list, PrepareFollow& follow) {
    using Clock = std::chrono::steady_clock;
    const auto seconds_since = [](Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); };
    if (!draws_minutes() || follow.memory_short) return PrepareEnd::kDone;
    const auto w = std::make_shared<Making>();
    const bool held = w->held = !pipestore_on() || !pipestore_draws();
    {
        std::lock_guard<std::mutex> g(notes_mu);
        if (notes_read(true)) w->play = notes.states();
        (void)notes_read(false);   // (the game that starts in this process adds to them)
    }
    PrepareStep step{2, 0, 0, 0, 0};
    if (follow.at(step)) return PrepareEnd::kStopped;
    if (!held) (void)w->done.open(cache_file("longshot_d3d12_draws_made.bin"), translator_stamp());
    for (const DrawState& s : w->play) {
        Item it;
        it.name = draw_hash(&s, sizeof s), it.program = s.program, it.play = &s;
        if (!held && w->done.done(it.name, [](const DrawsMade::Key& k) { return pipestore_has({k.a, k.b}, true); })) w->kept++;
        else w->items.push_back(it);
    }
    size_t played = w->items.size();
    logf("d3d12: the preparation: %zu pipelines of draws were noted in play, %zu of them are to be made", w->play.size(), played);
    bool stopped = false;
    w->listed.reserve((size_t)draws_minutes() * 200);   // (the items point into it)
    w->shared = shared_read();
    if (!w->shared.empty()) shared_add(*w);
    if (!held) guesses_add(list, *w, [&] { return stopped = stopped || follow.at(step); });
    if (follow.workers > 0) job_workers_set(follow.workers);
    // (what the app ended in is made last and alone, and after two such ends left to play: prepare_pipelines')
    PrepareJournal journal;
    journal.open(cache_file("longshot_d3d12_prepare_draws.bin"), translator_stamp());
    std::vector<Item> again;
    size_t skipped = 0;
    const size_t own = played;
    std::vector<Item> order;
    for (size_t i = 0; i < w->items.size(); i++) {
        const int ends = journal.ends(w->items[i].name);
        if (ends >= PrepareJournal::kSkip) skipped++;
        else (ends ? again : order).push_back(w->items[i]);
        if (ends && i < own) played--;
    }
    if (skipped || !again.empty())
        logf("d3d12: the preparation: %zu draws whose pipelines the app ended in are made last, one at a time, and %zu after two such ends left to play", again.size(), skipped);
    const size_t alone = order.size();
    order.insert(order.end(), again.begin(), again.end());
    step.total = (uint32_t)order.size(), step.work_total = order.size();
    struct InFlight {
        JobRef job;
        Clock::time_point since;
        uint64_t name;
    };
    std::vector<InFlight> flight;
    const auto settle = [&](size_t most) {
        while (!stopped && !w->lost) {
            std::erase_if(flight, [&](const InFlight& f) {
                if (!job_done(f.job) && seconds_since(f.since) < kPipeMostS) return false;
                if (w->lost) return false;   // (what was in the driver's hands stays in the journal)
                step.done++, step.work_done++, journal.done(f.name);
                return true;
            });
            if (w->lost) return;
            stopped = follow.at(step);
            if (flight.size() <= most) return;
            (void)job_wait_for(flight.front().job, 50);
        }
    };
    const auto t0 = Clock::now();
    auto guessing = t0;
    PrepareRoom room(process_memory_mb(), held ? kDrawsHeldMb : kPipesMostMb);
    const auto over = [&] { return memory_level() > 0 || room.over(process_memory_mb()); };
    size_t without = 0;
    for (size_t i = 0; i < order.size() && !stopped && !w->lost; i++) {
        // (what is in use past the line while the made ones fit under it is the driver's, for those it is at: the others go on beside them)
        if (i >= alone || (over() && (memory_level() > 0 || flight.empty() || !room.goes_on()))) {
            settle(0);
            if (stopped || w->lost) break;
            if (over() && (memory_recount_mb(), over())) {
                follow.memory_short = true;
                logf("d3d12: the preparation: the other %zu draws' pipelines are made in play: %llu MB in use", order.size() - i, (unsigned long long)process_memory_mb());
                break;
            }
        }
        if (!over()) room.counted(process_memory_mb());
        const Item& item = order[i];
        if (i == played) guessing = Clock::now();
        // (what play did not ask for here is not worth the room of what it will)
        const bool other = item.listed || item.shared;
        if ((other && seconds_since(guessing) > draws_minutes() * 60.0) || (!held && (!pipestore_on() || (other && !pipestore_roomy())))) {
            logf("d3d12: the preparation: the other %zu draws' pipelines are left to the next Precompile, or to play: %s", order.size() - i,
                 !held && !pipestore_on() ? "the pipeline store is full" : held || pipestore_roomy() ? "the time for them is over" : "the pipeline store keeps its last quarter for play");
            break;
        }
        std::vector<std::shared_ptr<const Program>> programs = variants_of(item);
        if (programs.empty()) {   // (translated in play, for a state Precompile translates none for)
            without++, step.done++, step.work_done++;
            continue;
        }
        journal.begin(item.name);
        const uint64_t program = item.program;
        flight.push_back({job_push([w, item, programs = std::move(programs)] { item_make(w, item, programs); }, false, program), Clock::now(), item.name});
        room.began();
        settle(kDrawsFlight);
    }
    settle(0);
    if (w->lost) pipestore_lost();
    else
        for (const InFlight& f : flight) journal.done(f.name);   // (stopped by the player: the app does not end in them)
    if (follow.workers > 0) job_workers_set(0);
    follow.pipelines += w->made, follow.pipelines_kept += w->kept;
    logf("d3d12: the preparation: %u pipelines of draws made %s in %.0f s%s, %u kept from before (%u refused by the driver, %zu whose shaders are not made "
         "yet); %llu MB in use",
         w->made.load(), held ? "for the game to take" : "and kept on the disk", seconds_since(t0), stopped ? ", stopped" : "", w->kept.load(), w->refused.load(), without, (unsigned long long)process_memory_mb());
    if (w->lost) return PrepareEnd::kLost;
    if (stopped) return PrepareEnd::kStopped;
    step.done = step.total, step.work_done = step.work_total;
    (void)follow.at(step);
    return PrepareEnd::kDone;
}

bool draw_share_export(const char* from, std::string* out_path, size_t* out_fresh) {
    if (out_path) out_path->clear();
    if (out_fresh) *out_fresh = 0;
    std::string noted_bytes;
    {
        std::lock_guard<std::mutex> g(notes_mu);
        const std::string src = cache_file("longshot_d3d12_draws.bin");
        if (FILE* f = fopen(src.c_str(), "rb")) {
            char buf[65536];
            for (size_t n; noted_bytes.size() < (32u << 20) && (n = fread(buf, 1, sizeof buf, f)) > 0;) noted_bytes.append(buf, n);
            fclose(f);
        }
    }
    std::unordered_set<uint64_t> there;
    for (const DrawState& s : shared_read()) there.insert(drawshare::name_of(s));
    std::vector<DrawState> fresh;
    for (const DrawState& s : drawshare::noted(noted_bytes))
        if (!there.count(drawshare::name_of(s))) fresh.push_back(s);
    if (fresh.empty()) {
        logf("d3d12: shared pipelines: no new pipelines to share yet");
        return false;
    }
    const std::string label = from && *from ? std::string(from) : std::string("D3D12");
    const std::string text = std::to_string(fresh.size()) + " pipelines of " + label + "\n" + drawshare::part(fresh.data(), fresh.size());
    std::string target;
    if (const char* dir = getenv("RX_D3D12_SHARE_DIR"); dir && *dir) {
        target = dir;
        if (!target.empty() && target.back() != '\\' && target.back() != '/') target += '\\';
        target += "pipelines_to_share.txt";
    } else {
        target = cache_file("pipelines_to_share.txt");
    }
    FILE* f = fopen(target.c_str(), "wb");
    if (!f) {
        logf("d3d12: shared pipelines: could not write %s", target.c_str());
        return false;
    }
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size() && !fflush(f);
    fclose(f);
    if (!ok) {
        logf("d3d12: shared pipelines: short write to %s", target.c_str());
        return false;
    }
    if (out_path) *out_path = target;
    if (out_fresh) *out_fresh = fresh.size();
    logf("d3d12: shared pipelines: wrote %zu pipelines to %s", fresh.size(), target.c_str());
    return true;
}

}  // namespace d3d
