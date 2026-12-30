// (longshot) d3d_crumbs.h's buffer, report and file: which draw or dispatch the GPU stopped in, where DRED has no breadcrumbs
#include "d3d_crumbs.h"

#include "d3d_cachefile.h"
#include "d3d_internal.h"
#include "d3d_pressure.h"

#include <mutex>

const char* mkwvk_version();   // (gpu/vk/vk_version.cpp)

namespace d3d {

bool crumbs_on = false;

namespace {

const char* const kHungFile = "d3d12_hung_programs.txt";
const char* const kEndlessFile = "d3d12_endless_programs.txt";
const char* const kSlowFile = "d3d12_slow_programs.txt";
const char* const kDiaryFile = "d3d12_gpu_last.txt";   // (xbox/app/launcher.cpp reads it for a crash's report)
const char* const kStoppedFile = "d3d12_stopped_shaders.txt";   // (by the driver, not the build: shaders_mark)
constexpr uint64_t kBytes = 64 << 10, kArgsAt = 4096, kArgsBytes = 256 * 24;   // (d3d_draw.cpp's ring of indirect arguments)

std::mutex mu;   // (the ring: the replay writes it, whichever thread finds the device lost reads it)
CrumbRing ring;
GpuDiary diary;
Ref<ID3D12Resource> buf;                    // (a readback buffer: [0] the operation begun last, [1] the last done)
const volatile uint32_t* seen = nullptr;    // (its memory, mapped for good)
uint32_t kept_began = 0, kept_done = 0;     // (mu) as they were read last: the memory may go with the device
bool draws_marked = false, skip_hung = false;
const char* what_now = "a pass of the renderer's own";
uint64_t key_now = 0;
HungPrograms hung;   // (set as the device is made, then read by the replay alone)

std::string read_file(const std::string& path) {
    std::string t;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        char b[4096];
        for (size_t n; t.size() < 65536 && (n = fread(b, 1, sizeof b, f)) > 0;) t.append(b, n);
        fclose(f);
    }
    return t;
}

template <class Programs>
bool write_programs(const char* file, const Programs& p, const std::string& by = HungPrograms::build_word(mkwvk_version())) {
    FILE* f = fopen(cache_file(file).c_str(), "wb");
    if (!f) return false;
    const std::string t = p.text(by);
    const bool ok = fwrite(t.data(), 1, t.size(), f) == t.size();
    return fclose(f) == 0 && ok;
}

std::mutex endless_mu;
HungPrograms killers;   // (endless_mu) those the driver stopped in this run
/// (endless_mu) read from the file at its first use; empty and never written without RX_D3D12_SKIP_HUNG
struct Endless {
    const bool on = env_int("RX_D3D12_SKIP_HUNG", 0) > 0;
    HungPrograms p;
    SlowPrograms slow;
    HungPrograms stopped;   // (the marks of the shaders this driver stopped in, in any build)
    const std::string driver = HungPrograms::build_word(("driver:" + dev.driver).c_str());
    HungPrograms known;   // (RX_D3D12_LEAVE_OUT: what the files forget with each new build, whose first run then lost the device again)
    Endless() {
        known.read_keys(getenv("RX_D3D12_LEAVE_OUT"));
        if (known.size())
            logf("d3d12: %zu programs stop this driver whatever the build and are never given to it: something may be missing from the picture "
                 "(RX_D3D12_LEAVE_OUT, empty: tries them)", known.size());
        const std::string build = HungPrograms::build_word(mkwvk_version());
        if (on) p.read(read_file(cache_file(kEndlessFile)), build), slow.read(read_file(cache_file(kSlowFile)), build),
                stopped.read(read_file(cache_file(kStoppedFile)), driver);
        if (p.size())
            logf("d3d12: the driver did not finish the pipelines of %zu programs in earlier runs: they are left out, and something may be "
                 "missing from the picture (%s; RX_D3D12_SKIP_HUNG=0 tries them again)", p.size(), kEndlessFile);
    }
};
Endless& endless() {
    static Endless e;
    return e;
}

void look() {   // (mu)
    const uint32_t done = seen[1], began = seen[0];   // (done first: it is never past began)
    if (ring.sane(began, done)) kept_began = began, kept_done = done;
}

std::string said(const Crumb& c) {
    char b[240];
    const bool draw = c.op == CrumbOp::draw;
    char how[120];
    if (c.args >= 0 && (uint64_t)c.args + 16 <= kArgsBytes) {
        const volatile uint32_t* a = seen + (kArgsAt + (uint64_t)c.args) / 4;
        snprintf(how, sizeof how, "indirect, its arguments %u %u %u %u", a[0], a[1], a[2], a[3]);
    } else {
        snprintf(how, sizeof how, draw ? "%u vertices, %u instances" : "%ux%ux%u groups", c.n[0], c.n[1], c.n[2]);
    }
    if (c.key)
        snprintf(b, sizeof b, "%s of program %016llx (%s)", c.what, (unsigned long long)c.key, how);
    else
        snprintf(b, sizeof b, "%s: a %s (%s)", c.what, draw ? "draw" : "dispatch", how);
    return b;
}

}  // namespace

CrumbFor::CrumbFor(const char* what, uint64_t key) : what_(what_now), key_(key_now) { what_now = what, key_now = key; }
CrumbFor::~CrumbFor() { what_now = what_, key_now = key_; }

void crumbs_make(bool lost_last) {
    const int mode = env_int("RX_D3D12_CRUMBS", 0);   // (0 off; 1 the dispatches, and after a lost device the draws; 2 both)
    if (mode <= 0 || !dev.dev) return;
    if (!dev.caps.write_immediate) {
        logf("d3d12: no breadcrumbs: the driver has no WriteBufferImmediate to write them with");
        return;
    }
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kBytes;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* p = nullptr;
    const D3D12_RANGE all{0, (SIZE_T)kBytes};
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                    IID_PPV_ARGS(buf.put())),
                   "CreateCommittedResource (the breadcrumbs)") ||
        !device_ok(buf->Map(0, &all, &p), "ID3D12Resource::Map (the breadcrumbs)")) {
        buf.reset();
        return;
    }
    name_object(buf.get(), "the breadcrumbs");
    memset(p, 0, (size_t)kBytes);
    seen = static_cast<const volatile uint32_t*>(p);
    const std::string build = HungPrograms::build_word(mkwvk_version());
    const GpuDiary::Before before = GpuDiary::read(read_file(cache_file(kDiaryFile)), build);
    draws_marked = mode >= 2 || lost_last || before.stuck();
    ring = CrumbRing(draws_marked ? 32768 : 8192);   // (what is recorded ahead of a GPU that has stopped: 1.5 or 0.4 MB)
    crumbs_on = true;
    skip_hung = env_int("RX_D3D12_SKIP_HUNG", 0) > 0;
    logf("d3d12: breadcrumbs of our own: the GPU says which %s it is in (RX_D3D12_CRUMBS)%s",
         draws_marked ? "draw or dispatch" : "dispatch", lost_last ? "; the last run lost its device" : "");
    if (!skip_hung) return;
    hung.read(read_file(cache_file(kHungFile)), build);
    if (before.stuck()) {
        logf("d3d12: the run before ended with the GPU standing in one operation%s, and no lost device said so",
             before.key ? "" : ", or in a draw before it that has no number");
        if (before.key && hung.add(before.key)) write_programs(kHungFile, hung);
    }
    if (hung.size())
        logf("d3d12: %zu programs hung the GPU in earlier runs and are left out: something may be missing from the picture (%s; "
             "RX_D3D12_SKIP_HUNG=0 runs them)", hung.size(), kHungFile);
}

uint32_t crumb_put(CrumbOp op, uint32_t a, uint32_t b, uint32_t c, int32_t args) {
    if (!crumbs_on) return 0;
    if (op == CrumbOp::draw && !draws_marked) return ring.pass(), 0;   // (the replay's alone, but for a lost device's report)
    Crumb k;
    k.key = key_now, k.what = what_now, k.op = op, k.args = args;
    k.n[0] = a, k.n[1] = b, k.n[2] = c;
    std::lock_guard<std::mutex> g(mu);
    const uint32_t seq = ring.put(k);
    diary.used(k.key, k.what, seq);
    if ((seq & 63) == 0) look();
    return seq;
}

static void crumb_write(ID3D12GraphicsCommandList* l, uint32_t word, uint32_t seq, D3D12_WRITEBUFFERIMMEDIATE_MODE mode) {
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER w{buf->GetGPUVirtualAddress() + 4ull * word, seq};
    static_cast<ID3D12GraphicsCommandList6*>(l)->WriteBufferImmediate(1, &w, &mode);
}
void crumb_begin(ID3D12GraphicsCommandList* l, uint32_t seq) {
    if (seq) crumb_write(l, 0, seq, D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN);
}
void crumb_end(ID3D12GraphicsCommandList* l, uint32_t seq) {
    if (seq) crumb_write(l, 1, seq, D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT);
}

void crumb_args(ID3D12GraphicsCommandList* l, ID3D12Resource* src, uint64_t off, uint32_t bytes, uint64_t slot) {
    if (crumbs_on && slot + bytes <= kArgsBytes) l->CopyBufferRegion(buf.get(), kArgsAt + slot, src, off, bytes);
}

bool program_hung(uint64_t key) {
    if (!hung.size() || !hung.holds(key)) return false;
    static int told;
    if (told++ < 8) logf("d3d12: program %016llx is left out: it hung the GPU in an earlier run", (unsigned long long)key);
    return true;
}

bool program_endless(uint64_t key) {
    std::lock_guard<std::mutex> g(endless_mu);
    return endless().known.holds(key) || endless().p.holds(key);
}
void endless_add(uint64_t key, const char* how) {
    if (!device_there()) return;   // (a driver that is gone finishes nothing: 7650519f was left out for good so, issue 30)
    std::lock_guard<std::mutex> g(endless_mu);
    if (!endless().on) return;
    const SlowPrograms::Say say = endless().slow.add(key);
    if (say == SlowPrograms::Say::again && write_programs(kSlowFile, endless().slow))
        logf("d3d12: program %016llx's pipeline %s: it is tried once more at the next start", (unsigned long long)key, how);
    if (say == SlowPrograms::Say::leave_out && endless().p.add(key) && write_programs(kEndlessFile, endless().p))
        logf("d3d12: program %016llx's pipeline %s, in two runs: it is left out from the next start on", (unsigned long long)key, how);
}
void endless_drop(uint64_t key) {
    std::lock_guard<std::mutex> g(endless_mu);
    if (killers.holds(key)) return;   // (it ended with the device)
    if (endless().on && endless().slow.drop(key)) write_programs(kSlowFile, endless().slow);
    if (endless().on && endless().p.drop(key) && write_programs(kEndlessFile, endless().p))
        logf("d3d12: program %016llx's pipeline is made after all: it is not left out", (unsigned long long)key);
}

bool shaders_stopped(uint64_t key, const void* a, size_t an, const void* b, size_t bn) {
    {
        std::lock_guard<std::mutex> g(endless_mu);
        if (!endless().stopped.size()) return false;
    }
    const uint64_t mark = shaders_mark(a, an, b, bn);
    std::lock_guard<std::mutex> g(endless_mu);
    if (!endless().stopped.holds(mark)) return false;
    static int told;
    if (told++ < 24)
        logf("d3d12: program %016llx is left out: this driver stopped in the same shader in an earlier run (%s; RX_D3D12_SKIP_HUNG=0 tries it)",
             (unsigned long long)key, kStoppedFile);
    return true;
}

void pipeline_lost(uint64_t key, int64_t ns, uint64_t shaders) {
    if (!key || !crumbs_on) return;
    {
        std::lock_guard<std::mutex> g(mu);
        look();
        if (!stopped_in_pipeline(true, true, ns, ring.stopped(kept_began, kept_done))) return;
    }
    std::lock_guard<std::mutex> g(endless_mu);
    if (!pipeline_blamed(killers.size()) || !killers.add(key)) return;
    logf("d3d12: device lost: the driver stopped as it made the pipeline of program %016llx, after %.1f s", (unsigned long long)key,
         (double)ns / 1e9);
    if (endless().on && endless().p.add(key) && write_programs(kEndlessFile, endless().p))
        logf("d3d12: device lost: program %016llx is left out from the next start on, so that the game may go past it",
             (unsigned long long)key);
    // (as the memory ran out the driver may have stopped in any: each build tries that one again)
    if (endless().on && !pressure_blames(process_memory_mb(), memory_limit_mb()) && endless().stopped.add(shaders))
        write_programs(kStoppedFile, endless().stopped, endless().driver);
}

void crumbs_keep() {
    static FILE* f = nullptr;   // (held for the run: nothing closes it, the system has what is flushed)
    static bool failed = false;
    if (!crumbs_on || failed) return;
    std::string t;
    {
        std::lock_guard<std::mutex> g(mu);
        look();
        if (!ring.newest() || !diary.look(kept_began, kept_done)) return;
        const CrumbRing::Stopped s = ring.stopped(kept_began, kept_done);
        std::string in;
        if (!s.in.empty()) {
            in = said(s.in.front());
            if (s.loose) in += ", or one of " + std::to_string(s.loose) + " draws before it";
        }
        SYSTEMTIME now{};
        GetLocalTime(&now);
        char clock[16];
        snprintf(clock, sizeof clock, "%02u:%02u:%02u", now.wHour % 24u, now.wMinute % 60u, now.wSecond % 60u);
        t = diary.text(HungPrograms::build_word(mkwvk_version()), clock, s.culprit() ? s.culprit()->key : 0, in, ring.newest());
    }
    if (!f && !(f = fopen(cache_file(kDiaryFile).c_str(), "wb"))) {
        failed = true;
        return;
    }
    t.resize(GpuDiary::kBytes, '\n');   // (written over and over: nothing of a longer one stays)
    rewind(f);
    fwrite(t.data(), 1, t.size(), f);
    fflush(f);
}

void crumbs_tell() {
    if (!crumbs_on) return;
    std::lock_guard<std::mutex> g(mu);
    look();
    const CrumbRing::Stopped s = ring.stopped(kept_began, kept_done);
    const Crumb* const c = s.known ? s.culprit() : nullptr;
    logf("d3d12: standing still: the GPU began operation %u and finished %u, of %u recorded%s%s", kept_began, kept_done, ring.newest(),
         c ? "; it is in " : "", c ? said(*c).c_str() : "");
}

void crumbs_report() {
    if (!crumbs_on) return;
    std::lock_guard<std::mutex> g(mu);
    look();
    const CrumbRing::Stopped s = ring.stopped(kept_began, kept_done);
    logf("d3d12: device lost: the GPU began operation %u and finished %u, of %u recorded", kept_began, kept_done, ring.newest());
    if (!s.known) return;
    if (s.loose)
        logf("d3d12: device lost: it may have stopped in one of %u draws after operation %u, which are not numbered (they are at the "
             "next start)", s.loose, kept_done);
    else if (s.in.empty() && [] { std::lock_guard<std::mutex> e(endless_mu); return killers.size() > 0; }())
        logf("d3d12: device lost: no draw or dispatch was unfinished: it stopped in the pipeline named above");
    else if (s.in.empty())
        logf("d3d12: device lost: no draw or dispatch was unfinished: it stopped in something else, a copy or a clear");
    const Crumb* const c = s.culprit();
    int n = 0;
    for (const Crumb& x : s.in) {
        if (n++ >= 8) break;
        logf("d3d12: device lost: %s %s", n == 1 && c ? "it stopped in" : c ? "  begun after it:" : "or in",
             said(x).c_str());
    }
    if (s.in.size() > 8) logf("d3d12: device lost:   and %zu more", s.in.size() - 8);
    // (a file of this build's alone; not a run that only might have been the program's)
    if (!c || !skip_hung) return;
    HungPrograms now = hung;
    if (!now.add(c->key)) return;
    if (write_programs(kHungFile, now))
        logf("d3d12: device lost: program %016llx is left out from the next start on, so that the game may go past it",
             (unsigned long long)c->key);
}

}  // namespace d3d
