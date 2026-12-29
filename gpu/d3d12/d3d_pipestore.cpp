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
// Off on the Xbox's driver, which loses the device with it (file_open); RX_D3D12_PIPELINE_STORE=1: on there too.
// RX_D3D12_PIPELINE_STORE_MB: how large the file may grow (4096 MB); past it nothing more is added.
//
// Where the store is off, RX_D3D12_WARM_COMPUTE=1 (the Xbox's) keeps the shaders, not the driver's blobs, of the compute
// pipelines that took a second or more: longshot_d3d12_slow_compute.bin, the same layout of file. The next run makes those again
// on the idle lane from its first pipeline on, one at a time, while the menus and the movies play. A Series S took 16 to 23 s for each of a
// few culling programs, at every start, as Kokiri Forest came in and the picture stood still (issue 30). The game gets the one
// made, or waits for the one being made (d3d_warm.h). Good for one translator too: with another its shaders are others.
#include <io.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "d3d_cachefile.h"   // (cache_file, cache_lock: the game folder's cache/, one Longshot at a time)
#include "d3d_internal.h"
#include "d3d_shader.h"   // (translator_stamp)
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

/// What a blob is good for: the adapter, its driver, the root signatures every pipeline is made with, and this layout
uint64_t store_stamp() {
    const uint64_t words[] = {kFormat, dev.vendor, dev.device_id, roots_hash()};
    uint64_t h = check_of((const uint8_t*)words, sizeof words);
    h ^= check_of((const uint8_t*)dev.driver.data(), dev.driver.size()) * 31;
    h ^= check_of((const uint8_t*)dev.name.data(), dev.name.size()) * 131;
    return h ? h : 1;
}

/// (store_mu held) The file opened at the first pipeline made, once
void file_open() {
    if (file_tried) return;
    file_tried = true;
    if (env_on("RX_D3D12_NO_PIPELINE_STORE")) return logf("d3d12: the pipeline store is off (RX_D3D12_NO_PIPELINE_STORE=1)");
    // (the Xbox's driver: the device was lost, "driver internal error", right after the first pipelines were made with the store
    // open, in every such run, and in none where the store's file did not open. RX_D3D12_PIPELINE_STORE=1 tries it there)
    if (dev.name.rfind("SraKmd", 0) == 0 && !env_on("RX_D3D12_PIPELINE_STORE"))
        return logf("d3d12: the pipeline store is off on the console's driver (RX_D3D12_PIPELINE_STORE=1: on)");
    if (debug_level() > 0) return logf("d3d12: the pipeline store is off while RX_D3D12_DEBUG is set");
    const int mb = std::max(env_int("RX_D3D12_PIPELINE_STORE_MB", 4096), 1);
    const std::string path = cache_file("longshot_d3d12_pipelines.bin");
    const int lock = cache_lock(path);
    if (!lock) return logf("d3d12: the pipeline store: another Longshot uses %s (its lock is held): off for this run", path.c_str());
    if (lock < 0) logf("d3d12: the pipeline store: %s.lock does not open: the file is used without its lock", path.c_str());
    const int64_t t0 = work_clock();
    if (!file.open(path.c_str(), store_stamp(), (int64_t)mb << 20))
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

bool pipestore_find(const PipeKey& key, std::vector<uint8_t>& blob) {
    std::lock_guard<std::mutex> lk(store_mu);
    file_open();
    return file.find(key, blob);
}

void pipestore_add(const PipeKey& key, ID3D12PipelineState* pso, bool again) {
    {
        std::lock_guard<std::mutex> lk(store_mu);
        file_open();
        if (!pso || !file.f || file.full || (!again && file.index.count(key))) return;   // (no blob asked of the driver)
    }
    Ref<ID3DBlob> blob;
    if (FAILED(pso->GetCachedBlob(blob.put())) || !blob) return;
    std::lock_guard<std::mutex> lk(store_mu);
    add_blob(key, blob.get(), again);
}

namespace {

constexpr size_t kWarmMost = 32;                // (pipelines kept to make ahead)
constexpr int64_t kWarmBytes = 8ll << 20;       // (their file)
std::mutex slow_mu;                             // the file's: the workers add
PipeFile slow_file;                             // (slow_mu)
WarmTable<PipeKey, KeyHash, ID3D12PipelineState*> warm;   // (each made held by a reference of its own, for good)
std::atomic<ID3D12RootSignature*> warm_root{nullptr};     // the root signature they are made with; null: off
std::vector<PipeKey> warm_keys;                 // (the idle lane's, one at a time)
size_t warm_at = 0, warm_made = 0;              // (as above)
int64_t warm_t0 = 0;                            // (as above)

std::string slow_path() { return cache_file("longshot_d3d12_slow_compute.bin"); }

/// (the idle lane) The next of them made, then the one after it put behind what the lane has
void warm_next() {
    for (; warm_at < warm_keys.size(); warm_at++) {
        if (memory_level() > 0) {   // (near the limit: the game's own first)
            logf("d3d12: %zu slow compute pipelines are not made ahead: memory is short", warm_keys.size() - warm_at);
            return;
        }
        const PipeKey key = warm_keys[warm_at];
        std::vector<uint8_t> dxil;
        {
            std::lock_guard<std::mutex> g(slow_mu);
            if (!slow_file.find(key, dxil)) continue;
        }
        if (!device_there() || !warm.begin(key, thread_handle())) continue;
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = warm_root.load(std::memory_order_acquire);
        d.CS = {dxil.data(), dxil.size()};
        Ref<ID3D12PipelineState> pso;
        const HRESULT hr = dev.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(pso.put()));
        if (SUCCEEDED(hr) && pso) warm_made++, pso->AddRef();
        warm.end(key, SUCCEEDED(hr) ? pso.get() : nullptr);
        if (!device_there()) {   // (whatever it was that stopped the driver: the next start does as one without the file)
            std::lock_guard<std::mutex> g(slow_mu);
            slow_file.close();
            remove(slow_path().c_str());
            return logf("d3d12: the device went while slow compute pipelines were made ahead (%#lx): none are at the next start",
                        (unsigned long)hr);
        }
        warm_at++;
        return job_push_idle(warm_next);
    }
    logf("d3d12: %zu of %zu slow compute pipelines were made ahead, in %.1f s", warm_made, warm_keys.size(),
         (double)(work_clock() - warm_t0) / 1e9);
}

}  // namespace

void warm_begin(ID3D12RootSignature* root) {
    static const bool on = env_int("RX_D3D12_WARM_COMPUTE", 0) > 0 && debug_level() <= 0;
    static std::atomic<bool> begun{false};
    if (!on || !root || begun.load(std::memory_order_relaxed) || begun.exchange(true)) return;
    const std::string path = slow_path();
    {
        std::lock_guard<std::mutex> g(slow_mu);
        if (!cache_lock(path)) return logf("d3d12: another Longshot uses %s: no pipeline is made ahead", path.c_str());
        if (!slow_file.open(path.c_str(), store_stamp() ^ translator_stamp() * 31, kWarmBytes))
            return logf("d3d12: %s does not open: no pipeline is made ahead", path.c_str());
        for (const auto& [key, place] : slow_file.index) warm_keys.push_back(key), warm.add(key);
        std::sort(warm_keys.begin(), warm_keys.end(),   // (the order they were first asked for)
                  [](const PipeKey& a, const PipeKey& b) { return slow_file.index[a].at < slow_file.index[b].at; });
    }
    warm_root.store(root, std::memory_order_release);
    if (warm_keys.empty()) return;
    logf("d3d12: %zu compute pipelines earlier runs took long to make are made ahead, one at a time (RX_D3D12_WARM_COMPUTE)",
         warm_keys.size());
    warm_t0 = work_clock();
    job_push_idle(warm_next);
}

bool warm_take(const PipeKey& key, ID3D12RootSignature* root, Ref<ID3D12PipelineState>& out) {
    if (!root || warm_root.load(std::memory_order_acquire) != root) return false;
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
        logf("d3d12: a slow compute pipeline was made ahead: the game waited %.1f s for it", (double)(work_clock() - t0) / 1e9);
    return true;
}

void warm_add(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d, int64_t ns) {
    if (!worth_warming(ns) || !d.pRootSignature || warm_root.load(std::memory_order_acquire) != d.pRootSignature) return;
    std::lock_guard<std::mutex> g(slow_mu);
    if (!slow_file.f || slow_file.index.size() >= kWarmMost) return;
    if (!slow_file.add(key, (const uint8_t*)d.CS.pShaderBytecode, d.CS.BytecodeLength))
        logf("d3d12: a slow compute pipeline's shader was not written: none are kept from here on");
}

}  // namespace d3d
