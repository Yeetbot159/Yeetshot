// (longshot) The one-time preparation on the Direct3D 12 back end (docs/d3d12.md section 3.5): every program of the game's shader
// list translated ahead of play into the program cache (d3d_progcache.cpp), so that a draw finds its program kept instead of
// waiting for its translation. The list is longshot_shaders.bin beside the game, which the build writes from the game's
// archives (nx2/shader_census.py): each stage's control section and code area, and which stages make each program; the
// Vulkan back end's precompile reads the same file. RX_D3D12_PREPARE=1: on a thread of its own from the start of the run, the
// translations' back halves on the workers, while the game starts; its progress logged. A program kept already is only looked
// up, so a second run reads the list and translates what is new.
//
// Each program is translated for the state a draw has when nothing is bound (d3d_shader.cpp prepare_program): float vertex
// inputs and colour outputs, each texture as its stage reads it; a draw takes that variant while its textures answer the same
// (still_valid), else translates its own. The game's skinned models read their bone indices as unsigned integers from vertex
// attributes 6 and 7, and most of its models store attributes 1 and 2 as packed signed normalized 10:10:10:2: which of those a
// program is made with goes by what it reads, and by the draws known of it (d3d_prepare_variants.h). A
// compute stage's c0 is laid out from its own control section, its buffer tables holding buffers' addresses as in play. A
// mesh program is keyed as a draw of it with float colour outputs (no per-primitive map: the game's list has none), its two
// halves let go once both are made. Left to play: a program whose translation asks whether any other constant-buffer word
// holds a storage buffer's address (the bound state's answer, which a draw does not ask again), and one that fails here (a
// draw's state may translate it). Its progress shows over the game in a corner (vk_menu.cpp menu_shader_progress), short of
// 100 % until the last back halves are made, then "Shaders prepared" for a few seconds.
#include "d3d_prepare.h"

#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <thread>
#include <unordered_set>

#include "d3d_cachefile.h"
#include "d3d_internal.h"
#include "d3d_prepare_variants.h"
#include "d3d_seen_programs.h"
#include "d3d_shader.h"
#include "d3d_ui.h"   // (menu_prepare_progress: the note over the game)
#include "../vk/vk_paths.h"

namespace d3d {

bool seed_list_read(FILE* f, SeedList* out) {
    out->stages.clear(), out->programs.clear(), out->why.clear();
    char magic[8];
    uint32_t n[2];
    if (_fseeki64(f, 0, SEEK_SET) || fread(magic, 1, 8, f) != 8 || std::memcmp(magic, "HKSEED01", 8) || fread(n, 4, 2, f) != 2)
        return out->why = "not a shader list (no HKSEED01 head)", false;
    if (n[0] > (1u << 20) || n[1] > (1u << 20)) return out->why = "more programs or stages than a game has", false;
    out->stages.resize(n[1]);
    int64_t at = 16;
    for (SeedStage& s : out->stages) {
        uint8_t h[20];
        if (_fseeki64(f, at, SEEK_SET) || fread(h, 1, sizeof h, f) != sizeof h) return out->why = "its stages cut short", false;
        std::memcpy(&s.key, h, 8), std::memcpy(&s.stage, h + 8, 4);
        std::memcpy(&s.control_bytes, h + 12, 4), std::memcpy(&s.code_bytes, h + 16, 4);
        if (s.control_bytes > (1u << 16) || s.code_bytes > (16u << 20)) return out->why = "a stage larger than a game's", false;
        s.at = at + (int64_t)sizeof h;
        at = s.at + s.control_bytes + s.code_bytes;
    }
    if (_fseeki64(f, at, SEEK_SET)) return out->why = "its programs cut short", false;
    out->programs.resize(n[0]);
    for (std::vector<uint32_t>& p : out->programs) {
        uint32_t c = 0;
        if (fread(&c, 4, 1, f) != 1) return out->why = "its programs cut short", false;
        if (c == 0 || c > 8) return out->why = "a program of no stages, or of more than 8", false;
        p.resize(c);
        if (fread(p.data(), 4, c, f) != c) return out->why = "its programs cut short", false;
        for (const uint32_t i : p)
            if (i >= n[1]) return out->why = "a program's stage past the list's", false;
    }
    return true;
}

namespace {

/// The back halves in flight at the most: each holds a program's translation until its worker has made it (memory, not time:
/// the workers take them as they come)
constexpr size_t kFlight = 16;
static_assert(kVariantSnorm == kPrepareSnorm);

struct Counts {
    size_t looked = 0;            // programs of the list looked at
    size_t queued = 0, kept = 0;  // variants translated here; variants the cache (or this run) had already
    size_t made = 0, unmade = 0;  // back halves done: whole (kept), failed (not kept)
    size_t failed = 0, asks = 0, mesh = 0, odd = 0, bones = 0, snorm = 0;   // (mesh: mesh programs translated, of queued)
};

/// The variants of one program asked of prepare_program, `one(inputs, always)` each, by what its vertex stage reads
/// (d3d_prepare_variants.h). None after a first one left to play, or not one: so would they be. kNoCache ends it. What the first one
/// did, or kNoCache
template <class F>
Prepared prepare_variants(uint32_t reads, F one) {
    const PrepareVariants v = prepare_variants_of(reads);
    const Prepared first = one(v.of[0].inputs, true);
    for (size_t i = 1; i < v.n && (first == Prepared::kQueued || first == Prepared::kKept); i++)
        if (one(v.of[i].inputs, v.of[i].always) == Prepared::kNoCache) return Prepared::kNoCache;
    return first;
}

/// One program of the list, known by its stages: the same in every run of the same list
uint64_t name_of(const SeedList& list, const std::vector<uint32_t>& program) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const uint32_t i : program) h = (h ^ list.stages[i].key) * 0x100000001b3ull;
    return h ? h : 1;
}

using Clock = std::chrono::steady_clock;
double seconds_since(Clock::time_point t0) { return std::chrono::duration<double>(Clock::now() - t0).count(); }

/// The programs of the list, the compute ones first: a dispatch waits for its program's translation, where a draw whose program is
/// still being made may be left out meanwhile (RX_D3D12_PIPE_SKIP): theirs are the waits play feels most. Then the mesh programs,
/// each the longest to translate, its draws left out meanwhile. Last, one at a time, those an earlier run ended in
struct Item {
    uint32_t program = 0;
    int kind = 2;            // 0 compute, 1 mesh, 2 graphics, 3 one an earlier run ended in
    uint64_t name = 0, code = 0;   // (code: its stages' bytes)
};
std::vector<Item> in_order(const SeedList& list, PrepareJournal* journal, size_t* skipped) {
    std::vector<Item> all;
    all.reserve(list.programs.size());
    for (uint32_t i = 0; i < (uint32_t)list.programs.size(); i++) {
        Item it{i, 2, name_of(list, list.programs[i]), 0};
        for (const uint32_t k : list.programs[i]) {
            it.code += list.stages[k].code_bytes;
            if (list.stages[k].stage == 5) it.kind = 0;
            else if (list.stages[k].stage == 7 && it.kind) it.kind = 1;
        }
        const int ends = journal ? journal->ends(it.name) : 0;
        if (ends >= PrepareJournal::kSkip) {
            ++*skipped;
            continue;
        }
        if (ends) it.kind = 3;
        all.push_back(it);
    }
    std::stable_sort(all.begin(), all.end(), [](const Item& x, const Item& y) { return x.kind < y.kind; });
    return all;
}

/// Every program of the list at path translated into the program cache unless it is kept. follow: told how far it is, and asked whether
/// to stop; null: the game runs, and its corner says it. made: the compute and mesh programs' keys, for the pipelines. wanted: the
/// programs of the draws known, which are made whatever their vertex formats
PrepareEnd prepare_shaders(const std::string& path, PrepareFollow* follow, std::vector<PreparedProgram>* made, const std::unordered_set<uint64_t>& wanted) {
    const auto t0 = Clock::now();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        logf("d3d12: the preparation: no shader list at %s (the build writes it from the game: nx2/shader_census.py)", path.c_str());
        return PrepareEnd::kNoList;
    }
    SeedList list;
    if (!seed_list_read(f, &list)) {
        fclose(f);
        logf("d3d12: the preparation: %s does not read: %s", path.c_str(), list.why.c_str());
        return PrepareEnd::kNoList;
    }
    PrepareJournal journal;
    if (follow) journal.open(cache_file("longshot_d3d12_prepare_ends.bin"), translator_stamp());
    size_t skipped = 0;
    const std::vector<Item> order = in_order(list, follow ? &journal : nullptr, &skipped);
    logf("d3d12: the preparation: %zu programs of %zu stages in %s, each translated into the program cache unless it is kept "
         "already",
         list.programs.size(), list.stages.size(), path.c_str());
    if (skipped) logf("d3d12: the preparation: %zu programs are left to play: the app ended while they were being made, twice", skipped);
    const int64_t total = (int64_t)order.size();
    PrepareStep step{0, 0, (uint32_t)total, 0, 0};
    for (const Item& it : order) step.work_total += it.code;
    const auto tell = [&] {   // (true: stop)
        if (!follow) return menu_prepare_progress(std::min((int64_t)step.done, total - 1), total, false), false;   // (settle's wait still to come)
        return follow->at(step);
    };
    Counts c;
    struct InFlight {
        std::unique_ptr<Program> p;
        uint64_t name;
    };
    std::deque<InFlight> flight;
    bool stopped = tell(), no_cache = false;
    // (the back halves done let go, whichever end first; while more than most are in flight, a moment waited and they looked
    // at again. Not the oldest waited for: the first
    // run did, and a program a worker took seconds over held this thread while the other workers ran dry. job_wait_for, not
    // program_wait: this thread's waits are not the replay's)
    const auto settle = [&](size_t most) {
        for (;;) {
            for (auto it = flight.begin(); it != flight.end();)
                if (program_made(*it->p)) {
                    it->p->failed ? c.unmade++ : c.made++;
                    const uint64_t name = it->name;
                    it = flight.erase(it);
                    if (std::none_of(flight.begin(), flight.end(), [&](const InFlight& o) { return o.name == name; })) journal.done(name);
                } else {
                    ++it;
                }
            if (flight.size() <= most) return;
            if (follow && !stopped) stopped = tell();
            const Program& oldest = *flight.front().p;
            (void)job_wait_for(oldest.making, 2);
        }
    };
    std::vector<uint8_t> bytes[8];
    PrepareStage stages[8];
    double told_at = 0.0;
    for (const Item& item : order) {
        if (stopped) break;
        const std::vector<uint32_t>& prog = list.programs[item.program];
        bool read = true;
        for (size_t k = 0; k < prog.size() && read; k++) {
            const SeedStage& s = list.stages[prog[k]];
            bytes[k].resize((size_t)s.control_bytes + s.code_bytes);
            read = s.control_bytes >= 0xd8 && !_fseeki64(f, s.at, SEEK_SET) &&
                   fread(bytes[k].data(), 1, bytes[k].size(), f) == bytes[k].size();
            stages[k] = {bytes[k].data(), bytes[k].data() + s.control_bytes, s.code_bytes};
        }
        c.looked++;
        step.done++, step.work_done += item.code;
        if (!read) {
            c.odd++;
            continue;
        }
        uint64_t key = 0;
        uint32_t reads = 0;
        for (size_t k = 0; k < prog.size(); k++)
            if (list.stages[prog[k]].stage == 0) reads = stage_reads(stages[k]);
        const auto one = [&](int inputs, bool always) {
            if (!always && wanted.empty()) return Prepared::kNoVariant;
            std::unique_ptr<Program> p;
            uint64_t at = 0;
            journal.begin(item.name);
            const Prepared r = prepare_program(stages, prog.size(), inputs, &p, &at, always ? nullptr : &wanted);
            if (!inputs) key = at;
            switch (r) {
            case Prepared::kQueued:
                c.queued++, c.bones += (inputs & 3) != 0, c.snorm += (inputs & kPrepareSnorm) != 0, c.mesh += p->mesh;
                flight.push_back({std::move(p), item.name});
                settle(item.kind == 3 ? 0 : kFlight);
                break;
            case Prepared::kKept: c.kept++; break;
            case Prepared::kFailed: c.failed++; break;
            case Prepared::kAsksState: c.asks++; break;
            case Prepared::kNotOne: c.odd++; break;
            case Prepared::kNoCache: case Prepared::kNoVariant: break;
            }
            if (r != Prepared::kQueued && std::none_of(flight.begin(), flight.end(), [&](const InFlight& o) { return o.name == item.name; }))
                journal.done(item.name);
            return r;
        };
        const Prepared first = prepare_variants(reads, one);
        if (first == Prepared::kNoCache) {
            no_cache = true;
            break;
        }
        const bool pipelines = (first == Prepared::kQueued || first == Prepared::kKept) && key &&
                               std::any_of(prog.begin(), prog.end(), [&](uint32_t k) { return list.stages[k].stage == 5 || list.stages[k].stage == 7; });
        if (made && pipelines) made->push_back({key, item.code, item.kind == 0});
        stopped |= tell();
        if (seconds_since(t0) - told_at >= (follow ? 30.0 : 5.0)) {
            told_at = seconds_since(t0);
            logf("d3d12: the preparation: %zu of %zu programs looked at, %zu variants translated (%zu of them for bone "
                 "indices, %zu for packed attributes 1 and 2), %zu kept already, %zu left to play; %.0f s, %llu MB in use",
                 c.looked, list.programs.size(), c.queued, c.bones, c.snorm, c.kept, c.failed + c.asks, told_at,
                 (unsigned long long)process_memory_mb());
        }
    }
    settle(0);
    fclose(f);
    if (follow) follow->made = c.made, follow->kept = c.kept, follow->left = c.unmade + c.asks + c.failed + c.odd + skipped;
    if (no_cache) {
        if (!follow) menu_prepare_progress(0, 0, false);   // (nothing kept: the note goes)
        logf("d3d12: the preparation: the program cache is off (RX_D3D12_NO_PROGRAM_CACHE, or no Mesa): nothing to keep it in");
        return PrepareEnd::kNoCache;
    }
    if (!follow) menu_prepare_progress(total, total, true);
    logf("d3d12: the preparation: %s in %.0f s: of %zu programs, %zu variants translated into the program cache (%zu for "
         "bone indices, %zu for packed attributes 1 and 2, %zu mesh programs; %zu failed in their back half, not kept), %zu "
         "kept already; left to play: %zu that ask whether a constant-buffer word is a storage buffer's address, %zu that fail "
         "with nothing bound; %zu not as the game's",
         stopped ? "stopped" : "done", seconds_since(t0), list.programs.size(), c.made + c.unmade, c.bones, c.snorm, c.mesh, c.unmade, c.kept,
         c.asks, c.failed, c.odd);
    return stopped ? PrepareEnd::kStopped : PrepareEnd::kDone;
}

void run() {
    thread_named(L"prepare");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    (void)prepare_shaders(mkwvk::game_folder_path() + "longshot_shaders.bin", nullptr, nullptr, draws_wanted());
}

// ---- the pipelines (docs/d3d12.md section 3.9) ----

/// The programs whose pipeline a console took longest over, in every log a player sent (seconds on a Series S and X), made first
constexpr uint64_t kSlowest[] = {
    0x7650519f88e59b19ull, 0xcb2e06ddfb9d7d27ull, 0x3e6fe279463b020eull, 0xa54f19e927d8faefull, 0x383a566958350efeull,
    0x44511d69b52282adull, 0x53caac5f38279735ull, 0x43ec86f35fd937b9ull, 0xd905f52b7517c681ull, 0x739acd678ae08655ull,
    0x51183fe750d5d0c8ull, 0xf0fed2bbccae7bdcull, 0x6344c53d07706e30ull, 0x102f5b0abb0f1e63ull, 0x4247f1b4c3ce6cf3ull,
    0xee7764a6b1ef459cull, 0x4b03b3040d7cf076ull, 0x8a8304edb7bdf4bfull, 0x3de6d86ec7e6720eull, 0x28dd2baa17ba10e1ull,
    0x7984161db3e053b5ull, 0x5b9ba94d1c822e80ull};
/// What the pipeline store is tried with (d3d_storetrial.h): some a Series S takes 1 to 3 s for, so that a load tells itself apart
constexpr uint64_t kTried[] = {0x7984161db3e053b5ull, 0x5b9ba94d1c822e80ull, 0x8a8304edb7bdf4bfull, 0x4b03b3040d7cf076ull,
                               0x3de6d86ec7e6720eull, 0x4247f1b4c3ce6cf3ull};

constexpr size_t kTriedDraws = 8;
/// The pipeline store tried, once: with those of kTried the list has, or its first compute programs', and with the draws of the
/// first mesh programs. false: the device is gone
bool store_tried(const std::vector<PreparedProgram>& programs) {
    std::vector<std::shared_ptr<const Program>> some;
    for (const bool known : {true, false}) {
        for (const PreparedProgram& p : programs) {
            if (some.size() >= std::size(kTried)) break;
            if (!p.compute || (known && std::find(std::begin(kTried), std::end(kTried), p.key) == std::end(kTried))) continue;
            for (std::unique_ptr<Program>& kept : progcache_peek(p.key)) {
                some.push_back(std::move(kept));
                break;
            }
        }
        if (!some.empty()) break;
    }
    size_t draws = 0, looked = 0;
    for (const PreparedProgram& p : programs) {
        if (p.compute) continue;
        if (draws >= kTriedDraws || ++looked > 100) break;
        for (std::unique_ptr<Program>& kept : progcache_peek(p.key))
            if (kept->mesh && kept->stages.size() == 2) {
                some.push_back(std::move(kept)), draws++;
                break;
            }
    }
    return pipelines_trial(some);
}

}  // namespace

PrepareEnd prepare_pipelines(const std::vector<PreparedProgram>& programs, PrepareFollow& follow, std::vector<PreparedProgram>* unseen) {
    const auto t0 = Clock::now();
    const size_t slow = unseen ? pipelines_slow() : 0;   // (the second call: they are made)
    if (!warm_on()) return logf("d3d12: the preparation: no pipelines are made ahead (RX_D3D12_WARM_COMPUTE is off)"), PrepareEnd::kDone;
    if (unseen && !store_tried(programs)) return PrepareEnd::kLost;
    const bool saved = follow.saved = pipestore_on();
    // (what earlier runs waited for, then the known slowest, then every other compute program: a dispatch waits for its pipeline, a
    // draw is left out meanwhile. The other mesh programs, thousands and most of them quick, come last and only where the disk keeps
    // what is made: in memory they would not fit)
    // What the driver was making as the app ended, or the device went, is made last and alone, and after two such ends left to play
    PrepareJournal journal;
    journal.open(cache_file("longshot_d3d12_prepare_pipes.bin"), translator_stamp());
    size_t skipped = 0;
    std::vector<const PreparedProgram*> order, again;
    SeenPrograms seen;
    seen.open(cache_file(kSeenFile), false);
    const bool split = !saved && unseen && seen.enough();
    const auto put = [&](const PreparedProgram& p) {
        if (split && p.compute && !seen.has(p.key)) return unseen->push_back(p);
        const int ends = journal.ends(p.key);
        if (ends >= PrepareJournal::kSkip) return void(skipped++);
        (ends ? again : order).push_back(&p);
    };
    for (const uint64_t k : kSlowest)
        for (const PreparedProgram& p : programs)
            if (p.key == k) put(p);
    const size_t known = order.size();
    for (const PreparedProgram& p : programs)
        if (p.compute && std::find(std::begin(kSlowest), std::end(kSlowest), p.key) == std::end(kSlowest)) put(p);
    const size_t compute = order.size();
    if (saved)
        for (const PreparedProgram& p : programs)
            if (!p.compute && std::find(std::begin(kSlowest), std::end(kSlowest), p.key) == std::end(kSlowest)) put(p);
    const size_t alone = slow + order.size();
    if (skipped || !again.empty())
        logf("d3d12: the preparation: %zu programs whose pipelines the app ended in are made last, one at a time, and %zu after two such ends left to play",
             again.size(), skipped);
    const size_t others = order.size() - compute;
    order.insert(order.end(), again.begin(), again.end());
    if (split) logf("d3d12: the preparation: %zu compute programs were met in play: the %zu others are made last, after the draws'", seen.size(), unseen->size());
    PrepareStep step{unseen ? 1 : 3, 0, (uint32_t)(slow + order.size()), 0, 0};
    // (the slow ones' share of the work: their time is not their size's. A pipeline of the rest takes a tenth of a second)
    constexpr uint64_t kSlowWork = 400'000;
    const auto work = [&](size_t i) { return i < slow + known ? kSlowWork : order[i - slow]->code; };
    const size_t items = slow + order.size();
    for (size_t i = 0; i < items; i++) step.work_total += work(i);
    logf("d3d12: the preparation: %zu slow pipelines of earlier runs, %zu of the known slowest and %zu more compute programs' and %zu mesh "
         "programs' are made %s; %llu MB in use",
         slow, known, compute - known, others, saved ? "and kept on the disk" : "for the game to take",
         (unsigned long long)process_memory_mb());
    if (!follow.from_mb) follow.from_mb = process_memory_mb();
    const uint64_t from_mb = follow.from_mb;
    struct Counted {   // (the workers': one left behind counts later than this function lives)
        std::atomic<uint32_t> made{0}, kept{0}, refused{0};
        std::atomic<bool> lost{false};
    };
    const auto n = std::make_shared<Counted>();
    const std::function<void(MadeAhead)> count = [n](MadeAhead a) {
        if (a == MadeAhead::kMade) n->made++;
        if (a == MadeAhead::kKept) n->kept++;
        if (a == MadeAhead::kRefused) n->refused++;
        if (a == MadeAhead::kLost) n->lost = true;
    };
    struct InFlight {
        JobRef job;
        Clock::time_point since;
        uint64_t work, key;   // (key: its program's, 0 for a slow one of earlier runs)
    };
    std::vector<InFlight> flight;
    size_t late = 0;
    bool stopped = false;
    const auto settle = [&](size_t most) {
        while (!stopped && !n->lost) {
            std::vector<uint64_t> ended;
            std::erase_if(flight, [&](const InFlight& f) {
                const bool done = job_done(f.job);
                if (!done && seconds_since(f.since) < kPipeMostS) return false;
                if (!done) late++;
                step.done++, step.work_done += f.work;
                if (f.key && !n->lost) ended.push_back(f.key);
                return true;
            });
            if (n->lost) return;   // (what was in the driver's hands stays in the journal)
            for (const uint64_t key : ended)
                if (std::none_of(flight.begin(), flight.end(), [&](const InFlight& f) { return f.key == key; })) journal.done(key);
            stopped = follow.at(step);
            if (flight.size() <= most) return;
            (void)job_wait_for(flight.front().job, 50);
        }
    };
    for (size_t i = 0; i < items && !stopped && !n->lost; i++) {
        // (what the driver takes only while it makes one is not what the pipelines hold: with the first, largest ones in it, it was over
        // from the seventh on, at every start, and 4,056 were left to the game, issue 36. So those are ended, and it is counted again)
        const auto over = [&](uint64_t mb) { return memory_level() > 0 || mb > from_mb + kPipesMostMb; };
        // (the known large ones are through: a Series X made the rest three at a time in 13 minutes, at every start)
        if (i == slow + known && follow.workers > 0) settle(0), job_workers_set(follow.workers);
        if (over(process_memory_mb()) || i >= alone) settle(0);
        if (stopped || n->lost) break;
        if (over(process_memory_mb()) && over(memory_recount_mb())) {
            follow.memory_short = true;
            logf("d3d12: the preparation: as many pipelines as fit beside the game are made, and the other %zu are made in play: %llu MB in use", items - i,
                 (unsigned long long)process_memory_mb());
            break;
        }
        if (saved && !pipestore_on()) {
            logf("d3d12: the preparation: the pipeline store takes no more (RX_D3D12_PIPELINE_STORE_MB): the other %zu are made in play", items - i);
            break;
        }
        const uint64_t key = i < slow ? 0 : order[i - slow]->key;
        std::vector<JobRef> jobs;
        if (!key) {
            jobs.push_back(job_push([i, count] { count(warm_make(i)); }));
        } else {
            journal.begin(key);
            for (std::unique_ptr<Program>& kept : progcache_peek(key)) {
                const std::shared_ptr<const Program> p = std::move(kept);
                for (const std::vector<Stage>* stages : {p->compute ? &p->stages : &p->mesh_cs})
                    for (const Stage& st : *stages)
                        if (JobRef j = pipeline_ahead(p, st, count)) jobs.push_back(std::move(j));
            }
        }
        if (jobs.empty()) {
            if (key) journal.done(key);
            step.done++, step.work_done += work(i);
            continue;
        }
        step.total += (uint32_t)jobs.size() - 1;
        for (size_t k = 0; k < jobs.size(); k++) flight.push_back({std::move(jobs[k]), Clock::now(), k ? 0 : work(i), key});
        settle(kPipesFlight);
    }
    settle(0);
    if (n->lost) pipestore_lost();
    else
        for (const InFlight& f : flight) journal.done(f.key);   // (stopped by the player: the app does not end in them)
    if (follow.workers > 0) job_workers_set(0);
    follow.pipelines += n->made, follow.pipelines_kept += n->kept;
    logf("d3d12: the preparation: %u pipelines made %s in %.0f s%s, %u kept from before (%u refused by the driver, %zu not made in %.0f s); "
         "%llu MB in use",
         n->made.load(), saved ? "and kept on the disk" : "for the game to take", seconds_since(t0), stopped ? ", stopped" : "", n->kept.load(), n->refused.load(), late, kPipeMostS,
         (unsigned long long)process_memory_mb());
    return n->lost ? PrepareEnd::kLost : stopped ? PrepareEnd::kStopped : PrepareEnd::kDone;
}

namespace {

/// What a whole preparation found, for the next one of the same list and translator: the list is hundreds of MB to read through again,
/// at every start, only to find each program kept
struct Whole {
    uint64_t magic = 0x324C4C4157445333ull, stamp = 0, size = 0, time = 0;   // (what it is good for)
    uint64_t n = 0, kept = 0;                                                  // (the programs that follow; the variants in the cache)
    uint64_t lacking = 0;   // (after those: the programs of the draws known that it could not make)
    bool same(const Whole& o) const { return magic == o.magic && stamp == o.stamp && size == o.size && time == o.time; }
};
std::string whole_path() { return cache_file("longshot_d3d12_prepared.bin"); }
Whole whole_of(const std::string& list) {
    Whole w;
    struct _stat64 st{};
    if (!_stat64(list.c_str(), &st)) w.size = (uint64_t)st.st_size, w.time = (uint64_t)st.st_mtime;
    w.stamp = translator_stamp();
    return w;
}
/// Those of wanted the cache has not
std::vector<uint64_t> lacking_of(const std::unordered_set<uint64_t>& wanted) {
    std::vector<uint64_t> out;
    for (const uint64_t k : wanted)
        if (progcache_has(k) <= 0) out.push_back(k);
    return out;
}
/// wanted: a program of theirs that is not kept, and that the last preparation did not know of, has the list read again
bool whole_read(const Whole& want, const std::unordered_set<uint64_t>& wanted, std::vector<PreparedProgram>& out, size_t* kept) {
    FILE* f = fopen(whole_path().c_str(), "rb");
    if (!f) return false;
    Whole w;
    bool ok = fread(&w, sizeof w, 1, f) == 1 && w.same(want) && want.stamp && want.size && w.n <= (1u << 20) && w.lacking <= (1u << 20);
    for (uint64_t i = 0; ok && i < w.n; i++) {
        uint64_t r[3];
        ok = fread(r, sizeof r, 1, f) == 1 && progcache_has(r[0]) > 0;   // (the cache may have been started again)
        if (ok) out.push_back({r[0], r[1], r[2] != 0});
    }
    std::vector<uint64_t> had(ok ? (size_t)w.lacking : 0);
    ok = ok && fread(had.data(), 8, had.size(), f) == had.size();
    fclose(f);
    const std::unordered_set<uint64_t> known(had.begin(), had.end());
    for (const uint64_t k : ok ? lacking_of(wanted) : std::vector<uint64_t>()) ok = ok && known.count(k);
    if (!ok) out.clear();
    *kept = ok ? (size_t)w.kept : 0;
    return ok;
}
void whole_write(Whole w, const std::vector<PreparedProgram>& all, const std::vector<uint64_t>& lacking) {
    FILE* f = fopen(whole_path().c_str(), "wb");
    if (!f) return;
    w.n = all.size(), w.lacking = lacking.size();
    bool ok = fwrite(&w, sizeof w, 1, f) == 1;
    for (const PreparedProgram& p : all) {
        const uint64_t r[3] = {p.key, p.code, p.compute};
        ok = ok && fwrite(r, sizeof r, 1, f) == 1;
    }
    ok = ok && fwrite(lacking.data(), 8, lacking.size(), f) == lacking.size();
    if (fclose(f) || !ok) remove(whole_path().c_str());
}

}  // namespace

PrepareEnd prepare_list(const std::string& path, PrepareFollow& follow, std::vector<PreparedProgram>& made) {
    Whole w = whole_of(path);
    const std::unordered_set<uint64_t> wanted = draws_wanted();
    if (whole_read(w, wanted, made, &follow.kept)) {
        logf("d3d12: the preparation: every shader of %s is kept from before", path.c_str());
        return PrepareEnd::kDone;
    }
    const PrepareEnd end = prepare_shaders(path, &follow, &made, wanted);
    w.kept = follow.made + follow.kept;
    if (end != PrepareEnd::kDone) return end;
    const std::vector<uint64_t> lacking = lacking_of(wanted);
    if (!wanted.empty())
        logf("d3d12: the preparation: %zu of the %zu programs of the draws noted and shared have no shaders yet: play makes them", lacking.size(), wanted.size());
    whole_write(w, made, lacking);
    return end;
}

void prepare_start() {
    std::thread(progcache_open).detach();
    if (!env_on("RX_D3D12_PREPARE")) return;
    std::thread(run).detach();   // (Longshot leaves through ExitProcess: a run cut short leaves its last record to be cut off)
}

}  // namespace d3d
