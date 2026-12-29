// (longshot) The Direct3D 12 back end's program cache (docs/d3d12.md section 3.5): longshot_d3d12_programs.bin in the game
// folder's cache/, what translation made, kept between runs. A record is a program as d3d_shader.cpp translate_into and
// translate_mesh_into make it: each stage's DXIL, Eden's Shader::Info, its registers and own constants, and the texture answers
// its variant was made for. A program met for the first time stops the frame for its translation (at the save, 55 to 90 s of it
// after loading, in every run): program_for reads a key's records the first time a draw wants the key, and writes each program
// it translates. Good for one translator (translator_stamp, d3d_shader.cpp: its sources, what it is told of the GPU and the
// environment, Mesa's DLL) and one layout (kFormat): a file made by another starts again, empty. RX_D3D12_NO_PROGRAM_CACHE=1:
// off, as it is while a switch patches the translation or dumps it as it is made.
//
// A record is read only whole: its bytes and its key against its check (check_of, as the pipeline store's), so that one
// damaged on the disk is translated again, not read (its DXIL would go to the driver as it lies: its hash the BYPASS value,
// which nothing on the way checks); and its program's answers each one of its stages' descriptors (answers_fit), which
// canonical_answer and still_valid (d3d_shader.cpp) index by them.
//
// In the translator's stamp (gpu/d3d12/build.py STAMPED), as d3d_shader.h's Program and Stage and Eden's Shader::Info are: a
// build with another version of this file starts the file again. Shader::Info is written as it lies but for its containers
// (INFO_CONTAINERS; tests/test_d3d12_program_cache.py checks that its other members are plain data).
#include <io.h>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "d3d_cachefile.h"   // (cache_file, cache_lock: the game folder's cache/, one Longshot at a time)
#include "d3d_shader.h"

namespace d3d {
namespace {

constexpr uint32_t kMagic = 0x5033444C;   // ("LD3P")
/// The layout of the file and its records (the stamp holds this file too: a file another layout made is started again either
/// way). 2: RX_D3D12_GP_TABLE=4's search stages after the others; 3: a mesh program's too; 4: each record's check; 5: the
/// search's stages right after a mesh program's task and mesh stages; 6: the wrapped fragment's 20-vec4 records;
/// 18: demote record-clear and compute-warp partial-warp/mask fixes; 19: workgroup-uniform empty-tile early-out;
/// 20: Stage::wave16_safe
constexpr uint32_t kFormat = 20;
constexpr int64_t kFileHead = 16;     // (magic, format, the translator's stamp)
constexpr int64_t kRecordHead = 24;   // (the program's key, its payload's bytes, their check)
constexpr uint64_t kPayloadMost = 64ull << 20;   // (a larger size is no record's: the file is read no further)
constexpr uint32_t kMaxDescriptorCount = 4096;   // (a descriptor array's count, at most: gpu/vk/vk_progcache.cpp's)
static_assert(sizeof(Program::Answer) == 6 && offsetof(Program::Answer, stage) == 0 && offsetof(Program::Answer, desc) == 2 &&
                  offsetof(Program::Answer, type) == 4 && offsetof(Program::Answer, image) == 5 &&
                  std::is_trivially_copyable_v<Program::Answer>,
              "Program::Answer is written as it lies: check record_of and program_of");
static_assert(std::is_same_v<decltype(Program::workgroup), uint32_t[3]> && std::is_same_v<decltype(Program::vertex_inputs), uint32_t> &&
                  std::is_same_v<decltype(Program::mesh_task_threads), uint32_t> &&
                  std::is_same_v<decltype(Program::mesh_payload_words), uint32_t> && std::is_same_v<decltype(Program::mesh_prim), int>,
              "program_of reads a record's head words as these types");
static_assert(std::is_same_v<decltype(Stage::count), uint16_t[kClasses]> && kClasses == 4 &&
                  std::is_same_v<decltype(Stage::nvn_stage), int> && std::is_same_v<decltype(Stage::dxil), SharedCode> &&
                  std::is_same_v<decltype(Stage::c1), std::vector<uint8_t>> &&
                  std::is_same_v<decltype(Stage::cbuf_reg), std::vector<uint16_t>>,
              "get_stage reads a stage's words as these types");

/// A record's check: its key and its payload's bytes hashed (FNV-1a, 8 bytes at a time, as d3d_pipestore.cpp's), against a
/// record damaged on the disk. One word changed (8 bytes, or the key) always changes it: each step is one to one
uint64_t check_of(uint64_t key, const uint8_t* p, size_t n) {
    uint64_t h = (0xcbf29ce484222325ull ^ key) * 0x100000001b3ull;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t k;
        std::memcpy(&k, p, 8);
        h = (h ^ k) * 0x100000001b3ull;
    }
    for (; n; p++, n--) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

/// A record's bytes, read within them (as gpu/vk/vk_progcache.h's): past their end `bad` is set, the gets give zeros, and the
/// record is left out
struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool bad = false;
    bool has(uint64_t n) {
        if (!bad && n > (uint64_t)(end - p)) bad = true;
        return !bad;
    }
    template <class T> T get() {
        static_assert(std::is_trivially_copyable_v<T>);
        T v{};
        if (has(sizeof(T))) std::memcpy((void*)&v, p, sizeof(T)), p += sizeof(T);
        return v;
    }
    /// A count of elements of `elem` bytes, no more than the bytes left hold (0 when bad)
    uint64_t count(size_t elem) {
        const uint64_t n = get<uint64_t>();
        if (!bad && n > (uint64_t)(end - p) / (elem ? elem : 1)) bad = true;
        return bad ? 0 : n;
    }
    template <class V> void list(V& v) {
        using T = typename V::value_type;
        static_assert(std::is_trivially_copyable_v<T>);
        const uint64_t n = count(sizeof(T));
        v.clear();
        v.resize((size_t)n);
        if (n) std::memcpy((void*)v.data(), p, (size_t)n * sizeof(T)), p += n * sizeof(T);
    }
};

void put_bytes(std::vector<uint8_t>& o, const void* d, size_t n) {
    if (n) o.insert(o.end(), (const uint8_t*)d, (const uint8_t*)d + n);
}
template <class T> void put(std::vector<uint8_t>& o, const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    put_bytes(o, &v, sizeof v);
}
template <class V> void put_list(std::vector<uint8_t>& o, const V& v) {
    static_assert(std::is_trivially_copyable_v<typename V::value_type>);
    put(o, (uint64_t)v.size());
    put_bytes(o, v.data(), v.size() * sizeof(typename V::value_type));
}

// (Shader::Info's members that are not plain data: written on their own, their bytes in the rest zeros, so that no address of
// this run is in the file; read back over a Shader::Info as constructed, whose own bytes for them stay)
#define INFO_CONTAINERS(X)                                                                                                         \
    X(constant_buffer_descriptors) X(storage_buffers_descriptors) X(texture_buffer_descriptors) X(image_buffer_descriptors)        \
    X(texture_descriptors) X(image_descriptors) X(legacy_stores_mapping) X(handle_programs)

void put_info(std::vector<uint8_t>& o, const Shader::Info& i) {
    const size_t at = o.size();
    put_bytes(o, (const void*)&i, sizeof i);
#define ZERO(m) std::memset(o.data() + at + ((const uint8_t*)&i.m - (const uint8_t*)&i), 0, sizeof i.m);
    INFO_CONTAINERS(ZERO)
#undef ZERO
    put_list(o, i.constant_buffer_descriptors);
    put_list(o, i.storage_buffers_descriptors);
    put_list(o, i.texture_buffer_descriptors);
    put_list(o, i.image_buffer_descriptors);
    put_list(o, i.texture_descriptors);
    put_list(o, i.image_descriptors);
    put(o, (uint64_t)i.legacy_stores_mapping.size());
    for (const auto& [from, to] : i.legacy_stores_mapping) put(o, from), put(o, to);
    put(o, (uint64_t)i.handle_programs.size());
    for (const auto& h : i.handle_programs) put_list(o, h);
}

/// Every descriptor array within kMaxDescriptorCount (a count of billions wraps a table's size)
bool counts_fit(const Shader::Info& i) {
    const auto fit = [](const auto& list) {
        for (const auto& d : list)
            if (d.count > kMaxDescriptorCount) return false;
        return true;
    };
    return fit(i.constant_buffer_descriptors) && fit(i.storage_buffers_descriptors) && fit(i.texture_buffer_descriptors) &&
           fit(i.image_buffer_descriptors) && fit(i.texture_descriptors) && fit(i.image_descriptors);
}

void get_info(Reader& r, Shader::Info& i) {   // (i as constructed)
    if (!r.has(sizeof i)) return;
    alignas(Shader::Info) uint8_t own[sizeof(Shader::Info)];
    std::memcpy(own, (const void*)&i, sizeof i);
    std::memcpy((void*)&i, r.p, sizeof i);
    r.p += sizeof i;
#define KEEP(m) std::memcpy((void*)&i.m, own + ((const uint8_t*)&i.m - (const uint8_t*)&i), sizeof i.m);
    INFO_CONTAINERS(KEEP)
#undef KEEP
    r.list(i.constant_buffer_descriptors);
    r.list(i.storage_buffers_descriptors);
    r.list(i.texture_buffer_descriptors);
    r.list(i.image_buffer_descriptors);
    r.list(i.texture_descriptors);
    r.list(i.image_descriptors);
    for (uint64_t n = r.count(2 * sizeof(Shader::IR::Attribute)); n && !r.bad; n--) {
        const auto from = r.get<Shader::IR::Attribute>();
        i.legacy_stores_mapping[from] = r.get<Shader::IR::Attribute>();
    }
    i.handle_programs.resize((size_t)r.count(sizeof(uint64_t)));   // (each at least its own count)
    for (auto& h : i.handle_programs) r.list(h);
    if (!counts_fit(i)) r.bad = true;
}

void put_stage(std::vector<uint8_t>& o, const Stage& st) {
    put(o, st.nvn_stage);
    put(o, (uint32_t)((st.push ? 1u : 0u) | (st.runtime_data ? 2u : 0u) | (st.storage_atomics ? 4u : 0u) |
                      (st.wave16_safe ? 8u : 0u)));
    put(o, st.count);
    put_list(o, st.c1);
    put_list(o, st.dxil);
    for (const std::vector<uint16_t>* regs : {&st.cbuf_reg, &st.ssbo_reg, &st.texbuf_reg, &st.imgbuf_reg, &st.tex_reg, &st.img_reg})
        put_list(o, *regs);
    put_info(o, st.info);
}

void get_stage(Reader& r, Stage& st) {   // (st as constructed)
    st.nvn_stage = r.get<int>();
    const uint32_t flags = r.get<uint32_t>();
    st.push = (flags & 1) != 0, st.runtime_data = (flags & 2) != 0, st.storage_atomics = (flags & 4) != 0,
    st.wave16_safe = (flags & 8) != 0;
    const auto count = r.get<std::array<uint16_t, kClasses>>();
    std::memcpy(st.count, count.data(), sizeof st.count);
    r.list(st.c1);
    std::vector<uint8_t> dxil;
    r.list(dxil);
    st.dxil.set(std::move(dxil));
    for (std::vector<uint16_t>* regs : {&st.cbuf_reg, &st.ssbo_reg, &st.texbuf_reg, &st.imgbuf_reg, &st.tex_reg, &st.img_reg})
        r.list(*regs);
    get_info(r, st.info);
}

/// A program's record (its key is the record's head)
std::vector<uint8_t> record_of(const Program& p) {
    std::vector<uint8_t> o;
    o.reserve(64 << 10);
    put(o, (uint32_t)((p.compute ? 1u : 0u) | (p.failed ? 2u : 0u) | (p.mesh ? 4u : 0u) | (p.mesh_task ? 8u : 0u) |
                      (p.search_failed ? 16u : 0u) | (p.compute_emulated ? 32u : 0u)));
    put(o, p.workgroup);
    put(o, p.vertex_inputs);
    put(o, p.mesh_task_threads);
    put(o, p.mesh_payload_words);
    put(o, p.mesh_prim);
    put_list(o, p.answers);
    for (const std::vector<Stage>* stages : {&p.stages, &p.mesh_cs, &p.search, &p.mesh_cs_search}) {
        put(o, (uint64_t)stages->size());
        for (const Stage& st : *stages) put_stage(o, st);
    }
    put(o, (uint32_t)(p.compute_fragment.dxil.empty() ? 0u : 1u));
    if (!p.compute_fragment.dxil.empty()) put_stage(o, p.compute_fragment);
    return o;
}

/// Each answer one of its program's stages' descriptors, as record_answers makes them: d3d_shader.cpp canonical_answer and
/// still_valid index the stages (a mesh program's mesh_cs after them, stage_at) and their descriptors by it
bool answers_fit(const Program& p) {
    for (const Program::Answer& a : p.answers) {
        if (a.stage >= p.stages.size() + p.mesh_cs.size()) return false;
        const Stage& st = a.stage < p.stages.size() ? p.stages[a.stage] : p.mesh_cs[a.stage - p.stages.size()];
        if (a.desc >= (a.image ? st.info.image_descriptors.size() : st.info.texture_descriptors.size())) return false;
    }
    return true;
}

/// A record's program, or null: its bytes do not read as one (cut short, counts past them, bytes left over, an answer that is
/// none of its stages' descriptors)
std::unique_ptr<Program> program_of(uint64_t key, const uint8_t* d, size_t n) {
    Reader r{d, d + n};
    auto p = std::make_unique<Program>();
    p->key = key;
    const uint32_t flags = r.get<uint32_t>();
    p->compute = (flags & 1) != 0, p->failed = (flags & 2) != 0, p->mesh = (flags & 4) != 0, p->mesh_task = (flags & 8) != 0;
    p->search_failed = (flags & 16) != 0;
    p->compute_emulated = (flags & 32) != 0;
    const auto workgroup = r.get<std::array<uint32_t, 3>>();
    std::memcpy(p->workgroup, workgroup.data(), sizeof p->workgroup);
    p->vertex_inputs = r.get<uint32_t>();
    p->mesh_task_threads = r.get<uint32_t>();
    p->mesh_payload_words = r.get<uint32_t>();
    p->mesh_prim = r.get<int>();
    r.list(p->answers);
    for (std::vector<Stage>* stages : {&p->stages, &p->mesh_cs, &p->search, &p->mesh_cs_search}) {
        stages->resize((size_t)r.count(sizeof(Shader::Info)));   // (each stage at least its Shader::Info's bytes)
        for (Stage& st : *stages) get_stage(r, st);
    }
    if (r.get<uint32_t>()) get_stage(r, p->compute_fragment);
    if (r.bad || r.p != r.end || !answers_fit(*p)) return nullptr;
    return p;
}

/// The file: its records listed by key at the start, each read once when its key is wanted, and the new ones added after the
/// last whole one (no D3D12 here: tests/test_d3d12_program_cache.py runs it)
struct ProgramFile {
    struct Place {
        int64_t at;       // (the payload's first byte)
        uint64_t size;
        uint64_t check;
    };
    FILE* f = nullptr;
    int64_t end = 0;   // (where the next record goes)
    std::unordered_map<uint64_t, std::vector<Place>> unread;   // (by key: each payload's)
    size_t kept = 0;          // (the records listed at the start)
    uint64_t kept_bytes = 0;
    size_t damaged = 0;       // (records read whose bytes or key were not their check's: left out)
    bool started = false;     // (made again: there was none, or another stamp's or layout's)
    bool cut = false;         // (cut back to its last whole record: a run ended while writing one)

    /// path opened for this stamp and its records listed. false: it does not open (nothing read or added)
    bool open(const char* path, uint64_t stamp) {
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
        for (uint64_t rh[3]{}; at + kRecordHead <= size; at += kRecordHead + (int64_t)rh[1]) {
            if (_fseeki64(f, at, SEEK_SET) || fread(rh, 8, 3, f) != 3 || rh[1] > kPayloadMost ||
                rh[1] > (uint64_t)(size - at - kRecordHead))
                break;
            unread[rh[0]].push_back({at + kRecordHead, rh[1], rh[2]});
            kept++, kept_bytes += rh[1];
        }
        if (at < size) {   // (what follows the last whole record is cut off, so that the records added follow it)
            cut = true;
            if (fflush(f) || _chsize_s(_fileno(f), at)) return close(), false;
        }
        end = at;
        return true;
    }
    /// The payloads of key's records not read yet, read now (each once, unless peek); one whose bytes or key are not its check's is
    /// left out (damaged)
    std::vector<std::vector<uint8_t>> take(uint64_t key, bool peek = false) {
        std::vector<std::vector<uint8_t>> out;
        const auto it = unread.find(key);
        if (it == unread.end()) return out;
        for (const Place& p : it->second) {
            std::vector<uint8_t> b((size_t)p.size);
            if (!f || _fseeki64(f, p.at, SEEK_SET) || fread(b.data(), 1, b.size(), f) != b.size()) continue;
            if (check_of(key, b.data(), b.size()) != p.check) {
                damaged++;
                continue;
            }
            out.push_back(std::move(b));
        }
        if (!peek) unread.erase(it);
        return out;
    }
    /// A record added after the last. false: the file failed (closed: nothing more is read or added; a record written in part is
    /// cut at the next start)
    bool add(uint64_t key, const std::vector<uint8_t>& payload) {
        if (!f) return false;
        const uint64_t h[3] = {key, (uint64_t)payload.size(), check_of(key, payload.data(), payload.size())};
        if (_fseeki64(f, end, SEEK_SET) || fwrite(h, 8, 3, f) != 3 ||
            fwrite(payload.data(), 1, payload.size(), f) != payload.size() || fflush(f))
            return close(), false;
        // (listed as the start's records are: a key no draw has wanted yet, the prepare's (d3d_prepare.cpp), is read back by
        // its first draw in this run too, not translated again)
        unread[key].push_back({end + kRecordHead, (uint64_t)payload.size(), h[2]});
        end += kRecordHead + (int64_t)payload.size();
        return true;
    }
    void close() {
        if (f) fclose(f), f = nullptr;
        unread.clear();
    }
};

std::mutex cache_mu;   // the file's: progcache_load runs under shader_mu, progcache_save on the workers
ProgramFile file;     // (cache_mu)
bool file_tried = false;   // (cache_mu)

/// (cache_mu held) The file opened at the first program wanted, once
void file_open() {
    if (file_tried) return;
    file_tried = true;
    if (env_on("RX_D3D12_NO_PROGRAM_CACHE")) return logf("d3d12: the program cache is off (RX_D3D12_NO_PROGRAM_CACHE=1)");
    const uint64_t stamp = translator_stamp();
    if (!stamp) return logf("d3d12: the program cache is off: no Mesa, or a switch patches the translation or dumps it");
    // (RX_D3D12_PROGRAM_CACHE_FILE=<name>: another file in cache/, so that an A/B of a switch the stamp holds keeps a file for
    // each side, not one file made again at each change of side. A name only: one with a path in it is not taken)
    const char* name = getenv("RX_D3D12_PROGRAM_CACHE_FILE");
    if (name && (!*name || strpbrk(name, "/\\:"))) name = nullptr;
    const std::string path = cache_file(name ? name : "longshot_d3d12_programs.bin");
    const int lock = cache_lock(path);
    if (!lock) return logf("d3d12: the program cache: another Longshot uses %s (its lock is held): off for this run", path.c_str());
    if (lock < 0) logf("d3d12: the program cache: %s.lock does not open: the file is used without its lock", path.c_str());
    if (!file.open(path.c_str(), stamp)) return logf("d3d12: the program cache: %s does not open: off", path.c_str());
    logf("d3d12: the program cache: %s%zu programs kept, %.1f MB%s (%s)", file.started ? "made again, " : "", file.kept,
         (double)file.kept_bytes / 1048576.0, file.cut ? ", the last record cut short and cut off" : "", path.c_str());
}

}  // namespace

void progcache_open() {
    std::lock_guard<std::mutex> lk(cache_mu);
    file_open();
}

void progcache_load(uint64_t key, std::vector<std::unique_ptr<Program>>& variants) {
    std::lock_guard<std::mutex> lk(cache_mu);
    file_open();
    if (file.unread.empty()) return;
    const int64_t t0 = work_clock();
    const size_t damaged = file.damaged;
    const std::vector<std::vector<uint8_t>> payloads = file.take(key);
    if (file.damaged != damaged) {
        static int told;
        if (told++ < 8)
            logf("d3d12: the program cache: a record of program %016llx is damaged (not its check): translated again",
                 (unsigned long long)key);
    }
    if (payloads.empty()) return;
    int64_t bytes = 0;
    for (const std::vector<uint8_t>& b : payloads) {
        bytes += (int64_t)b.size();
        if (auto p = program_of(key, b.data(), b.size())) {
            variants.push_back(std::move(p));
        } else {
            static int told;
            if (told++ < 8) logf("d3d12: the program cache: a record of program %016llx does not read: translated again", (unsigned long long)key);
        }
    }
    work_add(kWorkCacheRead, work_clock() - t0, bytes);
}

std::vector<std::unique_ptr<Program>> progcache_peek(uint64_t key) {
    std::vector<std::vector<uint8_t>> payloads;
    {
        std::lock_guard<std::mutex> lk(cache_mu);
        file_open();
        payloads = file.take(key, true);
    }
    std::vector<std::unique_ptr<Program>> out;
    for (const std::vector<uint8_t>& b : payloads)
        if (auto p = program_of(key, b.data(), b.size())) out.push_back(std::move(p));
    return out;
}

void progcache_save(const Program& p) {
    std::lock_guard<std::mutex> lk(cache_mu);
    file_open();
    if (file.f && !file.add(p.key, record_of(p))) logf("d3d12: the program cache: a record was not written: off for this run");
}

int progcache_has(uint64_t key) {
    std::lock_guard<std::mutex> lk(cache_mu);
    file_open();
    if (!file.f) return -1;
    return file.unread.count(key) != 0;
}

}  // namespace d3d
