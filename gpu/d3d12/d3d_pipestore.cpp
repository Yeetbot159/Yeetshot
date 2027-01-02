// (longshot) The Direct3D 12 back end's pipeline store (docs/d3d12.md section 3.7): longshot_d3d12_pipelines.bin in the game
// folder's cache/, the driver's blob of each pipeline made (GetCachedBlob), kept between runs by a key of what made it
// (d3d_draw.cpp pipe_key: its shaders' bytes and each field of its state). A pipeline the store has is made from its blob
// (CachedPSO): the driver compiles nothing. Intel's own cache of compiled shaders stops at 512 MB, which a few hours of play
// fill: past it, a pipeline made in an earlier run was compiled again, up to 10 s for one. The B580 draws slower with a
// graphics pipeline made from a blob (the scene pass 4.3 ms, not 3.1): d3d_draw.cpp makes each such one again from its
// shaders on the workers' idle lane and puts it in place at a present (remake_later, pipes_remade). Good for one adapter,
// driver and pair of root signatures (the stamp) and one layout (kFormat): a file made for another starts again, empty.
// RX_D3D12_NO_PIPELINE_STORE=1: off, as it is with RX_D3D12_DEBUG (a debug run makes each pipeline itself: GPU-based validation
// patches pipelines' shaders, and a blob of a patched one is no other run's).
// Off on the Xbox's driver, which lost the device with it (file_open); RX_D3D12_PIPELINE_STORE=1: on there too. =2, the console
// package's: once the launcher's Precompile tried it and the driver took it (pipestore_trial, d3d_storetrial.h), compute pipelines
// and those of draws each for themselves, and off for good from the third device lost with it on.
// RX_D3D12_PIPELINE_STORE_MB: how large the file may grow (4096 MB); past it nothing more is added.
//
// Where the store is off, RX_D3D12_WARM_COMPUTE=1 (the Xbox's) keeps the shaders and the state, not the driver's blobs, of the
// pipelines that took a quarter of a second or more: longshot_d3d12_slow_compute.bin, the same layout of file. The next run makes those again
// on the idle lane from its first pipeline on, two at a time, while the menus and the movies play. A Series S took 16 to 23 s for each of a
// few culling programs, at every start, as Kokiri Forest came in and the picture stood still (issue 30). The game gets the one
// made, or waits for the one being made (d3d_warm.h). Good for one translator too: with another its shaders are others. The launcher's
// Precompile (d3d_prepare.cpp) makes them, and more, before the game starts.
#include <io.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "d3d_cachefile.h"   // (cache_file, cache_lock: the game folder's cache/, one Longshot at a time)
#include "d3d_internal.h"
#include "d3d_shader.h"   // (translator_stamp)
#include "d3d_storetrial.h"
#include "d3d_pressure.h"   // (pressure_blames)
#include "d3d_warm.h"

namespace d3d {
namespace {

constexpr uint32_t kMagic = 0x5333444C;   // ("LD3S")
constexpr uint32_t kFormat = 1;           // the layout of the file and its records
constexpr int64_t kFileHead = 16;         // (magic, format, the stamp)
constexpr int64_t kRecordHead = 32;       // (the pipeline's key (two words), its blob's bytes, the blob's check)
constexpr uint64_t kBlobMost = 64ull << 20;   // (a larger size is no record's: the file is read no further)

/// A blob's check: its bytes hashed (FNV-1a, 8 bytes at a time), against a record damaged on the disk
uint64_t check_of(const uint8_t* p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t k;
        std::memcpy(&k, p, 8);
        h = (h ^ k) * 0x100000001b3ull;
    }
    for (; n; p++, n--) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

struct KeyHash {
    size_t operator()(const PipeKey& k) const { return (size_t)(k.a ^ k.b * 0x9e3779b97f4a7c15ull); }
};

/// The file: its records listed by key at the start (the last of a key wins), a record read each time its key is wanted, and
/// the new ones added after the last whole one, while the file stays within its size (no D3D12 here:
/// tests/test_d3d12_pipeline_store.py runs it)
struct PipeFile {
    struct Place {
        int64_t at;      // (the blob's first byte)
        uint64_t size;
        uint64_t check;
    };
    FILE* f = nullptr;
    int64_t end = 0;     // (where the next record goes)
    int64_t most = 0;    // (the file's size it stays within)
    std::unordered_map<PipeKey, Place, KeyHash> index;
    size_t kept = 0;          // (the pipelines listed at the start)
    uint64_t kept_bytes = 0;  // (their records' blobs, those a later record of the same key replaced too)
    bool started = false;     // (made again: there was none, or another stamp's or layout's)
    bool cut = false;         // (cut back to its last whole record: a run ended while writing one)
    bool full = false;        // (a record did not fit in most: nothing more is added)

    /// path opened for this stamp, its records listed, within most bytes. false: it does not open (nothing read or added)
    bool open(const char* path, uint64_t stamp, int64_t most_bytes) {
        most = most_bytes;
        f = fopen(path, "r+b");
        int64_t size = 0;
        if (f) {
            uint32_t h[2]{};
            uint64_t s = 0;
            if (_fseeki64(f, 0, SEEK_END) || (size = _ftelli64(f)) < kFileHead || _fseeki64(f, 0, SEEK_SET) ||
                fread(h, 4, 2, f) != 2 || fread(&s, 8, 1, f) != 1 || h[0] != kMagic || h[1] != kFormat || s != stamp)
                fclose(f), f = nullptr;
        }
        if (!f) {
            started = true;
            if (!(f = fopen(path, "w+b"))) return false;
            const uint32_t h[2] = {kMagic, kFormat};
            if (fwrite(h, 4, 2, f) != 2 || fwrite(&stamp, 8, 1, f) != 1 || fflush(f)) return close(), false;
            end = kFileHead;
            return true;
        }
        int64_t at = kFileHead;
        for (uint64_t rh[4]{}; at + kRecordHead <= size; at += kRecordHead + (int64_t)rh[2]) {
            if (_fseeki64(f, at, SEEK_SET) || fread(rh, 8, 4, f) != 4 || rh[2] > kBlobMost ||
                rh[2] > (uint64_t)(size - at - kRecordHead))
                break;
            const PipeKey key{rh[0], rh[1]};
            const auto [it, added] = index.insert_or_assign(key, Place{at + kRecordHead, rh[2], rh[3]});
            if (added) kept++;
            kept_bytes += rh[2];
        }
        if (at < size) {   // (what follows the last whole record is cut off, so that the records added follow it)
            cut = true;
            if (fflush(f) || _chsize_s(_fileno(f), at)) return close(), false;
        }
        end = at;
        return true;
    }
    /// key's blob, read now into out (whole, its check right). false: none (a record that does not read is forgotten)
    bool find(const PipeKey& key, std::vector<uint8_t>& out) {
        const auto it = index.find(key);
        if (it == index.end()) return false;
        const Place p = it->second;
        out.resize((size_t)p.size);
        if (!f || _fseeki64(f, p.at, SEEK_SET) || fread(out.data(), 1, out.size(), f) != out.size() ||
            check_of(out.data(), out.size()) != p.check) {
            index.erase(it);
            out.clear();
            return false;
        }
        return true;
    }
    /// A record added after the last, unless the store has key already (again: a blob the driver refused, whose record this
    /// one replaces) or the file would grow past its size. false: the file failed (closed: nothing more is read or added; a
    /// record written in part is cut at the next start)
    bool add(const PipeKey& key, const uint8_t* blob, size_t n, bool again = false) {
        if (!f || !n || n > kBlobMost || (!again && index.count(key))) return true;
        if (end + kRecordHead + (int64_t)n > most) {
            full = true;
            return true;
        }
        const uint64_t h[4] = {key.a, key.b, (uint64_t)n, check_of(blob, n)};
        if (_fseeki64(f, end, SEEK_SET) || fwrite(h, 8, 4, f) != 4 || fwrite(blob, 1, n, f) != n || fflush(f))
            return close(), false;
        index.insert_or_assign(key, Place{end + kRecordHead, (uint64_t)n, h[3]});
        end += kRecordHead + (int64_t)n;
        return true;
    }
    void close() {
        if (f) fclose(f), f = nullptr;
        index.clear();
    }
};

std::mutex store_mu;      // the file's: the workers find and add
PipeFile file;            // (store_mu)
bool file_tried = false;  // (store_mu)
bool told_full = false;   // (store_mu)
StoreTrial trial, trial_draws;   // (store_mu) the compute pipelines' and the draws'
bool trial_read = false;         // (store_mu)
StoreLoads loads;         // (store_mu)
std::atomic<bool> store_used{false}, store_used_draws{false};   // (this run gave the driver a blob, or asked it for one, on trial)

/// RX_D3D12_PIPELINE_STORE: 1 on, 2 on trial, 0 off
int store_mode() {
    static const int mode = env_on("RX_D3D12_NO_PIPELINE_STORE") ? 0 : env_int("RX_D3D12_PIPELINE_STORE", dev.name.rfind("SraKmd", 0) == 0 ? 0 : 1);
    return mode;
}

/// What a blob is good for: the adapter, its driver, the root signatures every pipeline is made with, and this layout
uint64_t store_stamp() {
    const uint64_t words[] = {kFormat, dev.vendor, dev.device_id, roots_hash()};
    uint64_t h = check_of((const uint8_t*)words, sizeof words);
    h ^= check_of((const uint8_t*)dev.driver.data(), dev.driver.size()) * 31;
    h ^= check_of((const uint8_t*)dev.name.data(), dev.name.size()) * 131;
    return h ? h : 1;
}

/// (store_mu held) What this driver's trials said, read once
void trials_read() {
    if (std::exchange(trial_read, true)) return;
    trial.open(cache_file("longshot_d3d12_store_trial.bin"), store_stamp());
    trial_draws.open(cache_file("longshot_d3d12_store_trial_draws.bin"), store_stamp());
}

/// (store_mu held) The file opened at the first pipeline made, once
void file_open() {
    if (file_tried) return;
    file_tried = true;
    if (file.f) return;   // (asked again after the draws' trial: this run has it open, and its own lock would refuse it)
    if (env_on("RX_D3D12_NO_PIPELINE_STORE")) return logf("d3d12: the pipeline store is off (RX_D3D12_NO_PIPELINE_STORE=1)");
    // (the Xbox's driver: the device was lost, "driver internal error", right after the first pipelines were made with the store
    // open, in every such run, and in none where the store's file did not open. RX_D3D12_PIPELINE_STORE=1 tries it there)
    if (!store_mode()) return logf("d3d12: the pipeline store is off (RX_D3D12_PIPELINE_STORE=1: on)");
    if (store_mode() == 2 && (trials_read(), !trial.on()))
        return logf("d3d12: the pipeline store is off: %s (RX_D3D12_PIPELINE_STORE=2)",
                    trial.state() == StoreTrial::kOff ? "this console's driver did not take it" : "Precompile has not tried it yet");
    if (debug_level() > 0) return logf("d3d12: the pipeline store is off while RX_D3D12_DEBUG is set");
    const int mb = std::max(env_int("RX_D3D12_PIPELINE_STORE_MB", 4096), 1);
    // (on trial another translator's file starts again: its shaders are asked for no more, and would keep the room from the new ones)
    const std::string path = cache_file("longshot_d3d12_pipelines.bin");
    static int lock = -2;
    if (lock != 1) lock = cache_lock(path);   // (once held: a second trial pass would be refused by its own lock)
    if (!lock) return logf("d3d12: the pipeline store: another Longshot uses %s (its lock is held): off for this run", path.c_str());
    if (lock < 0) logf("d3d12: the pipeline store: %s.lock does not open: the file is used without its lock", path.c_str());
    const int64_t t0 = work_clock();
    if (!file.open(path.c_str(), store_mode() == 2 ? store_stamp() ^ translator_stamp() * 31 : store_stamp(), (int64_t)mb << 20))
        return logf("d3d12: the pipeline store: %s does not open: off", path.c_str());
    logf("d3d12: the pipeline store: %s%zu pipelines kept, %.1f MB of %d MB%s, read in %.0f ms (%s)",
         file.started ? "made again, " : "", file.kept, (double)file.kept_bytes / 1048576.0, mb,
         file.cut ? ", the last record cut short and cut off" : "", (double)(work_clock() - t0) / 1e6, path.c_str());
}

/// (store_mu held) blob kept under key, and the log's lines when the file fails or fills
void add_blob(const PipeKey& key, ID3DBlob* blob, bool again) {
    if (file.f && !file.add(key, (const uint8_t*)blob->GetBufferPointer(), blob->GetBufferSize(), again))
        logf("d3d12: the pipeline store: a record was not written: off for this run");
    if (file.full && !told_full) {
        told_full = true;
        logf("d3d12: the pipeline store is full (RX_D3D12_PIPELINE_STORE_MB): no more pipelines are added this run");
    }
}

}  // namespace

bool pipestore_find(const PipeKey& key, std::vector<uint8_t>& blob, bool draw) {
    std::lock_guard<std::mutex> lk(store_mu);
    file_open();
    if (!file.find(key, blob)) return false;
    if (store_mode() == 2) (draw ? store_used_draws : store_used) = true;
    return true;
}

bool pipestore_on() {
    std::lock_guard<std::mutex> lk(store_mu);
    file_open();
    return file.f && !file.full;
}

bool pipestore_draws() {
    if (store_mode() != 2) return true;
    std::lock_guard<std::mutex> lk(store_mu);
    trials_read();
    return trial.on() && trial_draws.on();
}

bool pipestore_remakes() { return store_mode() != 2; }

bool pipestore_has(const PipeKey& key, bool draw) {
    if (draw && !pipestore_draws()) return false;   // (in the file from before they were put off: the game does not read it)
    std::lock_guard<std::mutex> lk(store_mu);
    file_open();
    return file.f && file.index.count(key) > 0;
}

bool pipestore_roomy() {
    std::lock_guard<std::mutex> lk(store_mu);
    file_open();
    return file.f && file.end < file.most / 4 * 3;
}

MadeAhead pipestore_make(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    if (pipestore_has(key, true)) return MadeAhead::kKept;
    if (!device_there()) return MadeAhead::kLost;
    Ref<ID3D12PipelineState> pso;
    const bool ok = SUCCEEDED(dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(pso.put()))) && pso;
    if (ok) pipestore_add(key, pso.get(), true);
    return !device_there() ? MadeAhead::kLost : ok ? MadeAhead::kMade : MadeAhead::kRefused;
}

void pipestore_loaded(int64_t ns) {
    std::lock_guard<std::mutex> lk(store_mu);
    const bool slow = loads.loaded(ns);
    if (loads.n == 1 || loads.n == 100 || loads.n % 1000 == 0)
        logf("d3d12: the pipeline store: %llu pipelines loaded, %.1f ms each, %.0f ms the slowest", (unsigned long long)loads.n,
             (double)loads.total / 1e6 / (double)loads.n, (double)loads.most / 1e6);
    if (!slow || store_mode() != 2) return;
    trial.set(StoreTrial::kOff), file.close();
    logf("d3d12: the pipeline store: %d pipelines took over %d s each to load: it is off from now on, and Precompile holds pipelines in "
         "memory again", StoreLoads::kLongMost, (int)(StoreLoads::kLongNs / 1'000'000'000));
}

void pipestore_lost() {
    const bool compute = store_used.exchange(false), draws = store_used_draws.exchange(false);   // (once a run)
    if (!compute && !draws) return;
    std::lock_guard<std::mutex> lk(store_mu);
    StoreTrial& of = draws ? trial_draws : trial;   // (the draws' go first: the compute ones may be without fault)
    if (of.state() == StoreTrial::kOff) return;
    if (of.on() && pressure_blames(process_memory_mb(), memory_limit_mb())) return;   // (the memory ran out: that explains it)
    of.lost();
    logf("d3d12: device lost: made %s pipelines were kept on disk in this run (RX_D3D12_PIPELINE_STORE): %s", draws ? "draw" : "compute",
         of.on() ? "they are the next time too, but not after the third such loss" : "this driver may not take that, so it is off from the next start on");
    if (host && host->log_flush) host->log_flush();
}

void pipestore_add(const PipeKey& key, ID3D12PipelineState* pso, bool draw, bool again) {
    {
        std::lock_guard<std::mutex> lk(store_mu);
        file_open();
        if (!pso || !file.f || file.full || (!again && file.index.count(key))) return;   // (no blob asked of the driver)
    }
    Ref<ID3DBlob> blob;
    if (store_mode() == 2) (draw ? store_used_draws : store_used) = true;
    if (FAILED(pso->GetCachedBlob(blob.put())) || !blob) return;
    std::lock_guard<std::mutex> lk(store_mu);
    add_blob(key, blob.get(), again);
}

namespace {

/// Which of its pipelines this driver says it can keep (D3D12_FEATURE_SHADER_CACHE), told once: whether a pipeline library, or the runtime's own
/// cache, is worth a trial where a blob loses the device
void cache_support_told() {
    static bool told = false;
    if (std::exchange(told, true) || !dev.dev) return;
    D3D12_FEATURE_DATA_SHADER_CACHE c{};
    const HRESULT hr = dev.dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_CACHE, &c, sizeof c);
    if (FAILED(hr)) return logf("d3d12: the pipeline store: the driver does not say what it keeps: %#lx", (unsigned long)hr);
    const auto has = [&](D3D12_SHADER_CACHE_SUPPORT_FLAGS f) { return c.SupportFlags & f ? "yes" : "no"; };
    logf("d3d12: the pipeline store: the driver says: a pipeline's blob %s, a library of them %s, the runtime's own cache in memory %s and on the disk %s (%#x)",
         has(D3D12_SHADER_CACHE_SUPPORT_SINGLE_PSO), has(D3D12_SHADER_CACHE_SUPPORT_LIBRARY), has(D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_INPROC_CACHE),
         has(D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_DISK_CACHE), (unsigned)c.SupportFlags);
}

/// What a trial was at, for the log when the device goes in it
const char* tried_at = "";

enum class Tried { kWell, kNotMade, kRefused };
/// d made, its blob taken, and made again from that: the times add up in made and loaded. kNotMade: the driver wants no such pipeline at all
template <class Desc>
Tried trial_one(const Desc& d, int64_t* made, int64_t* loaded, size_t* bytes) {
    const auto create = [](const Desc& c, Ref<ID3D12PipelineState>& out, int64_t* ns) {
        const int64_t t0 = work_clock();
        HRESULT hr;
        if constexpr (std::is_same_v<Desc, D3D12_COMPUTE_PIPELINE_STATE_DESC>) hr = dev.dev->CreateComputePipelineState(&c, IID_PPV_ARGS(out.put()));
        else hr = dev.dev->CreateGraphicsPipelineState(&c, IID_PPV_ARGS(out.put()));
        if (FAILED(hr) || !out) return false;
        *ns += work_clock() - t0;
        return true;
    };
    Ref<ID3DBlob> blob;
    {
        Ref<ID3D12PipelineState> pso;
        tried_at = "a pipeline was made";
        if (!create(d, pso, made)) return Tried::kNotMade;
        if (!device_there()) return Tried::kRefused;
        tried_at = "its blob was asked for";
        if (FAILED(pso->GetCachedBlob(blob.put())) || !blob || !blob->GetBufferSize() || !device_there()) return Tried::kRefused;
    }
    const uint8_t* const at = (const uint8_t*)blob->GetBufferPointer();
    const std::vector<uint8_t> kept(at, at + blob->GetBufferSize());
    Desc c = d;
    c.CachedPSO = {kept.data(), kept.size()};
    Ref<ID3D12PipelineState> pso;
    tried_at = "one was made from its blob";
    if (!create(c, pso, loaded)) return Tried::kRefused;
    *bytes += kept.size();
    return device_there() ? Tried::kWell : Tried::kRefused;
}

/// The store tried with `some`, unless what came of that is known (of: the trial of their kind; used: set while it goes on)
template <class Desc>
void trial_kind(StoreTrial& of, std::atomic<bool>& used, const char* kind, const std::vector<Desc>& some) {
    {
        std::lock_guard<std::mutex> lk(store_mu);
        trials_read();
        if (some.empty() || of.state() != StoreTrial::kUntried) return;
        if (!store_tries(dev.name)) {
            of.set(StoreTrial::kOff);
            return logf("d3d12: the pipeline store is not tried: an Xbox's driver loses the device with it, so the pipelines are held in memory");
        }
        if (!of.set(StoreTrial::kTrying)) return logf("d3d12: the pipeline store is not tried: nothing can be written");
    }
    logf("d3d12: the pipeline store: %zu %s pipelines are made, kept and loaded, to see whether this driver takes it", some.size(), kind);
    if (host && host->log_flush) host->log_flush();
    used = true;
    int64_t made = 0, loaded = 0;
    size_t bytes = 0, n = 0;
    bool ok = true;
    for (const Desc& d : some) {
        const Tried came = trial_one(d, &made, &loaded, &bytes);
        n += came == Tried::kWell;
        if (!(ok = came != Tried::kRefused && device_there())) break;
    }
    if (ok) tried_at = "all were made, kept and loaded";
    for (int i = 0; i < 20 && ok; i++) Sleep(100), ok = device_there();   // (the console's driver said so right after)
    if (!device_there()) {
        logf("d3d12: the pipeline store: the device was lost in its trial (%#lx) as %s, after %zu of %zu", (unsigned long)dev.dev->GetDeviceRemovedReason(),
             tried_at, n, some.size());
        return pipestore_lost();
    }
    used = false;
    std::lock_guard<std::mutex> lk(store_mu);
    file_tried = false;   // (asked again with what the trial said)
    if (ok && !n) {
        of.set(StoreTrial::kUntried);
        return logf("d3d12: the pipeline store: not one of the %s pipelines could be made at all: it is not known yet", kind);
    }
    const bool works = ok && store_worth(made, loaded);
    const bool kept = of.set(works ? StoreTrial::kWorks : StoreTrial::kOff);
    logf("d3d12: the pipeline store: %zu of %zu %s pipelines made in %.0f ms, loaded in %.0f ms, %.1f KB each: %s", n, some.size(), kind,
         (double)made / 1e6, (double)loaded / 1e6, n ? (double)bytes / 1024.0 / (double)n : 0.0,
         !works ? ok ? "no faster, so it stays off" : "the driver refused one, so it stays off" : kept ? "it is on" : "it is on for this run");
}

}  // namespace

bool pipestore_trial(const std::vector<D3D12_COMPUTE_PIPELINE_STATE_DESC>& compute, const std::vector<D3D12_GRAPHICS_PIPELINE_STATE_DESC>& draws) {
    cache_support_told();
    if (store_mode() != 2 || debug_level() > 0) return device_there();
    trial_kind(trial, store_used, "compute", compute);
    if (!device_there()) return false;
    {
        std::lock_guard<std::mutex> lk(store_mu);
        trials_read();
        if (!trial.on()) return true;
    }
    trial_kind(trial_draws, store_used_draws, "draw", draws);
    return device_there();
}

namespace {

constexpr int64_t kWarmBytes = 48ll << 20;      // (their file)
std::mutex slow_mu;                             // the file's: the workers add
PipeFile slow_file;                             // (slow_mu)
WarmTable<PipeKey, KeyHash, ID3D12PipelineState*> warm;   // (each made held by a reference of its own, until warm_drop)
std::atomic<ID3D12RootSignature*> warm_root{nullptr}, warm_root_graphics{nullptr};   // what they are made with; null: off
std::vector<PipeKey> warm_keys;                 // (set once: warm_open)
std::mutex warm_lane_mu;                        // the idle lane's, two of them side by side:
size_t warm_at = 0, warm_made = 0, warm_had = 0;   // (warm_lane_mu) the next of warm_keys, those made, and those there already
std::vector<size_t> warm_after;                 // (warm_lane_mu) those that take longest, made once the others are begun
int warm_lanes = 0;                             // (warm_lane_mu)
int64_t warm_t0 = 0;                            // (set once: warm_begin)
constexpr int kWarmLanes = 2;

std::string slow_path() { return cache_file("longshot_d3d12_slow_compute.bin"); }

/// A graphics pipeline's record: its description as it is but for what its pointers point to, which follows (a compute one's record
/// is its shader alone: "DXBC")
constexpr uint32_t kGraphics = 0x3147534C;       // ("LSG1")
constexpr uint32_t kGraphicsLast = 0x3247534C;   // ("LSG2": the same, of one that is made last, warm_last)
struct GraphicsHead {
    uint32_t magic, vs, ps, elements;
    D3D12_BLEND_DESC blend;
    D3D12_RASTERIZER_DESC raster;
    D3D12_DEPTH_STENCIL_DESC depth;
    UINT sample_mask, targets;
    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut;
    D3D12_PRIMITIVE_TOPOLOGY_TYPE topology;
    DXGI_FORMAT rtv[8], dsv;
    DXGI_SAMPLE_DESC sample;
};
struct GraphicsElement {
    char name[16];
    UINT index, slot, offset, step;
    DXGI_FORMAT format;
    D3D12_INPUT_CLASSIFICATION kind;
};

/// d's record; empty when it has what a record has no room for (no pipeline of the game's draws)
std::vector<uint8_t> graphics_record(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, bool last) {
    std::vector<uint8_t> out;
    if (d.HS.BytecodeLength || d.DS.BytecodeLength || d.GS.BytecodeLength || d.StreamOutput.NumEntries || d.NodeMask || d.Flags) return out;
    const auto put = [&out](const void* p, size_t n) { out.insert(out.end(), (const uint8_t*)p, (const uint8_t*)p + n); };
    GraphicsHead h{};
    h.magic = last ? kGraphicsLast : kGraphics, h.vs = (uint32_t)d.VS.BytecodeLength, h.ps = (uint32_t)d.PS.BytecodeLength, h.elements = d.InputLayout.NumElements;
    h.blend = d.BlendState, h.raster = d.RasterizerState, h.depth = d.DepthStencilState;
    h.sample_mask = d.SampleMask, h.targets = d.NumRenderTargets, h.strip_cut = d.IBStripCutValue, h.topology = d.PrimitiveTopologyType;
    std::copy(std::begin(d.RTVFormats), std::end(d.RTVFormats), h.rtv);
    h.dsv = d.DSVFormat, h.sample = d.SampleDesc;
    put(&h, sizeof h);
    for (UINT i = 0; i < h.elements; i++) {
        const D3D12_INPUT_ELEMENT_DESC& e = d.InputLayout.pInputElementDescs[i];
        GraphicsElement g{};
        if (strlen(e.SemanticName) >= sizeof g.name) return {};
        memcpy(g.name, e.SemanticName, strlen(e.SemanticName));
        g.index = e.SemanticIndex, g.slot = e.InputSlot, g.offset = e.AlignedByteOffset, g.step = e.InstanceDataStepRate;
        g.format = e.Format, g.kind = e.InputSlotClass;
        put(&g, sizeof g);
    }
    put(d.VS.pShaderBytecode, h.vs), put(d.PS.pShaderBytecode, h.ps);
    return out;
}

uint32_t record_magic(const std::vector<uint8_t>& r) {
    uint32_t magic = 0;
    if (r.size() >= 4) memcpy(&magic, r.data(), 4);
    return magic;
}

/// The pipeline of a record made, with the root signatures the game's have. E_INVALIDARG: not a record of key's
HRESULT record_make(const PipeKey& key, const std::vector<uint8_t>& r, Ref<ID3D12PipelineState>& out) {
    const uint32_t magic = record_magic(r);
    if (magic != kGraphics && magic != kGraphicsLast) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = warm_root.load(std::memory_order_acquire);
        d.CS = {r.data(), r.size()};
        return dev.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(out.put()));
    }
    GraphicsHead h;
    if (r.size() < sizeof h) return E_INVALIDARG;
    memcpy(&h, r.data(), sizeof h);
    if (h.elements > 32 || r.size() != sizeof h + h.elements * sizeof(GraphicsElement) + (size_t)h.vs + h.ps) return E_INVALIDARG;
    std::vector<GraphicsElement> names(h.elements);
    std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
    if (h.elements) memcpy(names.data(), r.data() + sizeof h, h.elements * sizeof(GraphicsElement));
    for (GraphicsElement& g : names) {
        g.name[sizeof g.name - 1] = 0;
        elements.push_back({g.name, g.index, g.format, g.slot, g.offset, g.kind, g.step});
    }
    const uint8_t* const code = r.data() + r.size() - h.vs - h.ps;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = warm_root_graphics.load(std::memory_order_acquire);
    d.VS = {code, h.vs};
    if (h.ps) d.PS = {code + h.vs, h.ps};
    d.BlendState = h.blend, d.RasterizerState = h.raster, d.DepthStencilState = h.depth;
    d.SampleMask = h.sample_mask, d.NumRenderTargets = h.targets, d.IBStripCutValue = h.strip_cut, d.PrimitiveTopologyType = h.topology;
    std::copy(std::begin(h.rtv), std::end(h.rtv), d.RTVFormats);
    d.DSVFormat = h.dsv, d.SampleDesc = h.sample;
    d.InputLayout = {elements.data(), h.elements};
    if (!(pipe_key(d) == key)) return E_INVALIDARG;   // (it would be drawn with in another's place)
    return dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(out.put()));
}

/// (the idle lane, kWarmLanes of them) The next of them made, then the one after it put behind what the lane has. Those that take longest
/// come once the others are begun, one of the lanes at a time
void warm_next() {
    for (;;) {
        size_t i = 0;
        bool last = false;
        {
            std::lock_guard<std::mutex> g(warm_lane_mu);
            const size_t left = warm_keys.size() - warm_at + warm_after.size();
            if (left && memory_level() > 0) {   // (near the limit: the game's own first)
                logf("d3d12: %zu slow pipelines are not made ahead: memory is short", left);
                warm_at = warm_keys.size(), warm_after.clear();
            }
            if (warm_at < warm_keys.size()) {
                i = warm_at++;
            } else if (!warm_after.empty() && warm_lanes == 1) {
                i = warm_after.back(), warm_after.pop_back(), last = true;
            } else {
                if (--warm_lanes == 0)
                    logf("d3d12: %zu of %zu slow pipelines were made ahead, in %.1f s; %zu were there already (Precompile's, or on the disk)",
                         warm_made, warm_keys.size(), (double)(work_clock() - warm_t0) / 1e9, warm_had);
                return;
            }
        }
        bool later = false;
        const MadeAhead made = warm_make(i, last ? nullptr : &later);
        std::lock_guard<std::mutex> g(warm_lane_mu);
        if (later) warm_after.push_back(i);
        warm_had += !later && (made == MadeAhead::kHad || made == MadeAhead::kKept);
        if (made == MadeAhead::kHad || made == MadeAhead::kKept) continue;
        if (made == MadeAhead::kLost) {
            warm_at = warm_keys.size(), warm_after.clear(), warm_lanes--;
            return;
        }
        warm_made += made == MadeAhead::kMade;
        break;
    }
    job_push_idle(warm_next);
}

}  // namespace

MadeAhead warm_make(size_t i, bool* later) {
    const PipeKey key = warm_keys[i];
    if (pipestore_has(key, true)) return MadeAhead::kKept;   // (made from its blob when the game asks, whichever kind it is)
    std::vector<uint8_t> record;
    {
        std::lock_guard<std::mutex> g(slow_mu);
        if (!slow_file.find(key, record)) return MadeAhead::kHad;
    }
    const uint32_t magic = record_magic(record);
    const bool draw = magic == kGraphics || magic == kGraphicsLast;
    if (pipestore_has(key, draw)) return MadeAhead::kKept;
    if (later && magic == kGraphicsLast) return *later = true, MadeAhead::kHad;
    if (!device_there() || !warm.begin(key, thread_handle())) return MadeAhead::kHad;
    Ref<ID3D12PipelineState> pso;
    const int64_t t0 = work_clock();
    const HRESULT hr = record_make(key, record, pso);
    const int64_t ns = work_clock() - t0;
    const bool ok = SUCCEEDED(hr) && pso;
    if (ok && (!draw || pipestore_draws())) pipestore_add(key, pso.get(), draw);
    const bool held = ok && !pipestore_has(key, draw);   // (one that is kept on the disk takes no memory until the game asks for it)
    if (held) pso->AddRef();
    warm.end(key, held ? pso.get() : nullptr, warm_slow(ns), warm_large(record.size()));
    if (device_there()) return ok ? MadeAhead::kMade : MadeAhead::kRefused;
    {   // (whatever it was that stopped the driver: the next start does as one without the file)
        std::lock_guard<std::mutex> g(slow_mu);
        slow_file.close();
        remove(slow_path().c_str());
    }
    logf("d3d12: the device went while slow pipelines were made ahead (%#lx): none are at the next start", (unsigned long)hr);
    return MadeAhead::kLost;
}

MadeAhead warm_make(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d) {
    if (!d.pRootSignature || warm_root.load(std::memory_order_acquire) != d.pRootSignature) return MadeAhead::kHad;
    if (pipestore_has(key, false)) return MadeAhead::kKept;
    if (!device_there() || !warm.begin_new(key, thread_handle())) return MadeAhead::kHad;
    Ref<ID3D12PipelineState> pso;
    const int64_t t0 = work_clock();
    const bool ok = SUCCEEDED(dev.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(pso.put()))) && pso;
    const int64_t ns = work_clock() - t0;
    if (ok) warm_add(key, d, ns), pipestore_add(key, pso.get(), false);
    const bool held = ok && !pipestore_has(key, false);
    if (held) pso->AddRef();
    warm.end(key, held ? pso.get() : nullptr, warm_slow(ns), warm_large(d.CS.BytecodeLength));
    return ok ? MadeAhead::kMade : device_there() ? MadeAhead::kRefused : MadeAhead::kLost;
}

MadeAhead warm_make(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    if (!d.pRootSignature || warm_root_graphics.load(std::memory_order_acquire) != d.pRootSignature) return MadeAhead::kHad;
    if (!device_there()) return MadeAhead::kLost;
    if (!warm.begin_new(key, thread_handle())) return MadeAhead::kHad;
    Ref<ID3D12PipelineState> pso;
    const int64_t t0 = work_clock();
    const bool ok = SUCCEEDED(dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(pso.put()))) && pso;
    const int64_t ns = work_clock() - t0;
    if (ok) warm_add(key, d, ns), pso->AddRef();
    warm.end(key, ok ? pso.get() : nullptr, warm_slow(ns), warm_large(d.VS.BytecodeLength + d.PS.BytecodeLength));
    return ok ? MadeAhead::kMade : device_there() ? MadeAhead::kRefused : MadeAhead::kLost;
}

size_t warm_open(ID3D12RootSignature* compute, ID3D12RootSignature* graphics) {
    static const bool on = env_int("RX_D3D12_WARM_COMPUTE", 0) > 0 && debug_level() <= 0;
    static std::mutex once;
    static bool tried = false;
    if (!on || !compute || !graphics) return 0;
    std::lock_guard<std::mutex> o(once);
    if (tried) return warm_keys.size();
    tried = true;
    const std::string path = slow_path();
    {
        std::lock_guard<std::mutex> g(slow_mu);
        if (!cache_lock(path)) return logf("d3d12: another Longshot uses %s: no pipeline is made ahead", path.c_str()), 0;
        if (!slow_file.open(path.c_str(), store_stamp() ^ translator_stamp() * 31, kWarmBytes))
            return logf("d3d12: %s does not open: no pipeline is made ahead", path.c_str()), 0;
        for (const auto& [key, place] : slow_file.index) warm_keys.push_back(key), warm.add(key);
        std::sort(warm_keys.begin(), warm_keys.end(),   // (the order they were first asked for)
                  [](const PipeKey& a, const PipeKey& b) { return slow_file.index[a].at < slow_file.index[b].at; });
    }
    warm_root_graphics.store(graphics, std::memory_order_release);
    warm_root.store(compute, std::memory_order_release);
    return warm_keys.size();
}

bool warm_on() { return warm_root.load(std::memory_order_acquire) != nullptr; }

void warm_begin(ID3D12RootSignature* compute, ID3D12RootSignature* graphics) {
    static std::atomic<bool> begun{false};
    if (!compute || begun.load(std::memory_order_relaxed) || begun.exchange(true)) return;
    const size_t n = warm_open(compute, graphics);
    if (!n) return;
    logf("d3d12: %zu pipelines earlier runs took long to make are made ahead, two at a time (RX_D3D12_WARM_COMPUTE)", n);
    warm_t0 = work_clock();
    warm_lanes = kWarmLanes;
    for (int k = 0; k < kWarmLanes; k++) job_push_idle(warm_next);
}

bool warm_take(const PipeKey& key, ID3D12RootSignature* root, Ref<ID3D12PipelineState>& out) {
    if (!root || (warm_root.load(std::memory_order_acquire) != root && warm_root_graphics.load(std::memory_order_acquire) != root)) return false;
    const int64_t t0 = work_clock();
    const auto made = warm.take(key, [](void* thread) {
        if (thread) SetThreadPriority(thread, THREAD_PRIORITY_NORMAL);   // (the lane's lowest until now; the worker sets it back)
    });
    if (!made) return false;
    (*made)->AddRef();
    out.reset();
    out.p = *made;
    static std::atomic<int> told{0};
    if (told++ < 32)
        logf("d3d12: a slow pipeline was made ahead: the game waited %.1f s for it", (double)(work_clock() - t0) / 1e9);
    return true;
}

bool warm_give() {
    const auto let_go = [](ID3D12PipelineState* p) { p->Release(); };
    size_t n = warm.drop(let_go);
    const bool slow = !n;
    static GiveHelps helps;   // (replay_mu)
    if (slow && !helps.may(work_clock())) return false;
    const uint64_t before = process_memory_mb();
    if (slow) n = warm.drop(let_go, true, 8);
    if (!n) return false;
    const uint64_t mb = memory_recount_mb();
    if (slow) helps.gave(before, mb, work_clock());
    static std::atomic<int> told{0};
    if (told++ < 32)
        logf("d3d12: %zu %spipelines made ahead that no draw asked for yet are let go for a render target (%llu MB in use after it)", n,
             slow ? "slow " : "", (unsigned long long)mb);
    return true;
}

void warm_drop(bool slow_too) {
    if (const size_t n = warm.drop([](ID3D12PipelineState* p) { p->Release(); }, slow_too))
        logf("d3d12: %zu pipelines made ahead that no draw asked for yet are let go%s: memory is short (%llu MB in use after it); %zu too large to be "
             "made again now are kept", n, slow_too ? ", the slow ones too" : "", (unsigned long long)memory_recount_mb(), warm.large_kept());
}

void warm_drop_large() {
    const size_t n = warm.drop_large([](ID3D12PipelineState* p) { p->Release(); }, 256);
    if (!n) return;
    static std::atomic<int> told{0};
    const uint64_t mb = memory_recount_mb();
    if (told++ < 32)
        logf("d3d12: %zu large pipelines made ahead that no draw asked for yet are let go: the console's own end is near (%llu MB in use after it); "
             "%zu are kept", n, (unsigned long long)mb, warm.large_kept());
}

namespace {
void warm_keep(const PipeKey& key, const uint8_t* record, size_t n, int64_t ns) {
    std::lock_guard<std::mutex> g(slow_mu);
    if (!slow_file.f || !warm_place(slow_file.index.size(), ns)) return;
    if (!slow_file.add(key, record, n)) logf("d3d12: a slow pipeline's shader was not written: none are kept from here on");
}
}  // namespace

void warm_add(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d, int64_t ns) {
    if (!worth_warming(ns, false) || !d.pRootSignature || warm_root.load(std::memory_order_acquire) != d.pRootSignature) return;
    warm_keep(key, (const uint8_t*)d.CS.pShaderBytecode, d.CS.BytecodeLength, ns);
}

void warm_add(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, int64_t ns) {
    if (!worth_warming(ns, true) || !d.pRootSignature || warm_root_graphics.load(std::memory_order_acquire) != d.pRootSignature) return;
    const std::vector<uint8_t> record = graphics_record(d, warm_last(ns));
    if (!record.empty()) warm_keep(key, record.data(), record.size(), ns);
}

}  // namespace d3d
