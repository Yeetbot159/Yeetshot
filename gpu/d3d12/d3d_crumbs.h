// (longshot) Which draw or dispatch the GPU stopped in (RX_D3D12_CRUMBS), where DRED cannot say: the Xbox's driver answers
// DXGI_ERROR_UNSUPPORTED to its breadcrumbs. The GPU writes each marked operation's number as it begins it and once it is done
// with it, into memory the CPU reads after the device is gone. What it began and did not finish is what it stopped in.
// The program that hung it is written to a file, and the next start leaves that program out (RX_D3D12_SKIP_HUNG), so that the
// same scene does not hang the GPU again at each start. The file is one build's: a new one tries them all again.
// The part without Direct3D is here (tests/test_d3d12_crumbs.py); the buffer and the report are d3d_crumbs.cpp's.
#pragma once
#include <cctype>
#include <cstdlib>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

struct ID3D12GraphicsCommandList;
struct ID3D12Resource;

namespace d3d {

enum class CrumbOp : uint8_t { dispatch, indirect, draw };   // (indirect: a dispatch, or a mesh draw's last step)

struct Crumb {
    uint64_t key = 0;             // (the program, 0: a pass of the renderer's own)
    const char* what = "";        // (a literal: the kind of work)
    uint32_t seq = 0;             // (its number: 1 on)
    uint32_t loose = 0;           // (the operations recorded between the one before and this, which the GPU does not number)
    uint32_t n[3] = {};           // (groups, or {count, instances})
    int32_t args = -1;            // (an indirect one's arguments: their offset in the ring of them)
    CrumbOp op = CrumbOp::dispatch;
};

/// The last operations recorded that the GPU numbers, and what its two numbers say of them. The numbers go round after 2^32:
/// compared by their difference
class CrumbRing {
public:
    explicit CrumbRing(uint32_t keep = 0, uint32_t from = 0) : v(keep), last(from) {}   // (keep: a power of two)

    uint32_t put(Crumb c) {
        if (v.empty()) return 0;
        if (!++last) ++last, round = true;   // (0: none)
        c.seq = last, c.loose = loose, loose = 0;
        v[last % v.size()] = c;
        return last;
    }
    /// An operation the GPU does not number
    void pass() { loose++; }
    uint32_t newest() const { return last; }

    /// Whether they can be the two numbers: the one begun last, the one done last
    bool sane(uint32_t began, uint32_t done) const {
        if (!round && (began > last || done > last)) return false;   // (all ones: memory that went with the device)
        return last && !after(began, last) && !after(done, began) && last - done < v.size();   // (else the oldest are gone)
    }

    struct Stopped {
        std::vector<Crumb> in;   // (began and not finished, oldest first)
        uint32_t loose = 0;      // (operations with no number, after the last one done, that it may have stopped in instead)
        bool known = false;      // (the numbers make sense)
        /// The one it stopped in, when there is no doubt: the oldest it began and did not finish, nothing unnumbered before it
        const Crumb* culprit() const { return in.empty() || loose ? nullptr : &in.front(); }
    };
    Stopped stopped(uint32_t began, uint32_t done) const {
        Stopped s;
        if (!sane(began, done)) return s;
        s.known = true;
        s.loose = loose;   // (all done: those since)
        bool first = true;
        for (uint32_t q = done + 1; !after(q, last); q++) {
            const Crumb& c = v[q % v.size()];
            if (!q || c.seq != q) continue;
            if (first) s.loose = c.loose, first = false;
            if (after(q, began)) break;   // (the GPU has not come to it, nor to anything after it)
            s.in.push_back(c);
        }
        return s;
    }

private:
    static bool after(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
    std::vector<Crumb> v;
    uint32_t last = 0, loose = 0;
    bool round = false;   // (past 2^32 once)
};

/// What the GPU did last, kept in a small file through the run: the console may end the game with no lost device and no word (the Lost
/// Woods on a Series X and on a Series S, both seconds after the pipeline of 6977fe01e8c8b426 was made: issues 37 and 40). The next start
/// reads where it stood, and which programs it had run for the first time
class GpuDiary {
public:
    static constexpr size_t kNew = 8, kBytes = 1536;
    static constexpr int kStuck = 10;   // (looks in a row at one operation, ten a second: no dispatch of the game's takes a second)

    /// An operation of this program's is recorded, `seq` its number
    void used(uint64_t key, const char* what, uint32_t seq) {
        if (!key || !seq || key == last_key) return;
        last_key = key;
        if (!all.insert(key).second) return;
        fresh[n_fresh++ % kNew] = {key, what, seq};
    }
    /// The GPU's two numbers now. true when there is something to write: it moved, or stands in an operation (told for a minute)
    bool look(uint32_t now_began, uint32_t now_done) {
        const bool moved = now_began != began || now_done != done;
        still = moved || began == done ? 0 : still + 1;
        began = now_began, done = now_done;
        return moved || (still && still <= 600);
    }
    int stood() const { return still; }
    /// in: what it is in ("" for nothing, or not known), key: its program when there is no doubt
    std::string text(const std::string& build, const char* clock, uint64_t key, const std::string& in, uint32_t newest) const {
        char b[320];
        snprintf(b, sizeof b, "build %s\nat %s\nstill %d\nkey %016llx\nbegan %u done %u recorded %u\n", build.c_str(), clock, still,
                 (unsigned long long)key, began, done, newest);
        std::string t = b;
        if (!in.empty()) t += "in " + in + "\n";
        for (size_t i = n_fresh > kNew ? n_fresh - kNew : 0; i < n_fresh; i++) {   // (oldest first)
            const New& f = fresh[i % kNew];
            snprintf(b, sizeof b, "first %s of program %016llx: operation %u, %s\n", f.what, (unsigned long long)f.key, f.seq,
                     after(f.seq, began) ? "not begun" : after(f.seq, done) ? "begun and not finished" : "finished");
            t += b;
        }
        return t;
    }

    struct Before {
        int still = 0;       // (0: it went on to the end, or another build's)
        uint64_t key = 0;
        bool stuck() const { return still >= kStuck; }
    };
    static Before read(const std::string& text, const std::string& build) {
        Before r;
        if (text.rfind("build " + build + "\n", 0) != 0) return r;
        unsigned long long key = 0;
        const size_t s = text.find("\nstill "), k = text.find("\nkey ");
        if (s == std::string::npos || k == std::string::npos) return r;
        if (sscanf(text.c_str() + s, " still %d", &r.still) != 1 || sscanf(text.c_str() + k, " key %llx", &key) != 1) return {};
        r.key = key;
        return r;
    }

private:
    static bool after(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
    struct New {
        uint64_t key = 0;
        const char* what = "";
        uint32_t seq = 0;
    } fresh[kNew];
    size_t n_fresh = 0;
    std::unordered_set<uint64_t> all;
    uint64_t last_key = 0;
    uint32_t began = 0, done = 0;
    int still = 0;
};

/// Whether the driver stopped in making a pipeline: the device was there as it began, is gone as it failed, `ns` later, and the GPU
/// (`s`: what it stopped in) had finished what it was given. A Series S lost its device so at each start, 38 s into the same
/// compute program, which nothing named (issue 29). `s.loose` draws the GPU does not number may be the cause as well, but no
/// draw takes 10 s (20 until 78ccf147 took the driver with it after 19.0, issue 30: the draws are numbered only from the second loss
/// on, so it would have taken two); a pipeline refused in less than 5 s was refused because the device had gone
inline bool stopped_in_pipeline(bool there_before, bool gone_now, int64_t ns, const CrumbRing::Stopped& s) {
    constexpr int64_t kSecond = 1'000'000'000;
    return there_before && gone_now && ns >= 5 * kSecond && s.known && s.in.empty() && (!s.loose || ns >= 10 * kSecond);
}

/// Whether one more pipeline is blamed for the device's loss, `blamed` of this run being so already: the first to come back alone.
/// The others the driver was making fail with the device it took with it (two beside 78ccf147 on a Series S, issue 30), and each
/// left out is something less in the picture
inline bool pipeline_blamed(size_t blamed) { return blamed == 0; }

/// Whether a compute stage of so many bytes of DXIL is not given to the driver (RX_D3D12_COMPUTE_MOST_KB, 0: any is). On a Series
/// S the driver stopped in one of 308,020 bytes (4.0.45) and in one of 225,560 (4.0.46), and made one of 215,724 in 16 s. Some of
/// 181,504 and more took five minutes: such a one holds a worker, not the picture (d3d_jobs.cpp), and is not the limit's
inline bool compute_too_large(uint64_t bytes, int most_kb) { return most_kb > 0 && bytes > (uint64_t)most_kb * 1024; }

/// A mark of one shader's bytes, or of two (FNV-1a over both and their lengths; never 0)
inline uint64_t shaders_mark(const void* a, size_t an, const void* b = nullptr, size_t bn = 0) {
    uint64_t h = 0xcbf29ce484222325ull;
    const auto more = [&h](const void* p, size_t n) {
        for (size_t i = 0; i < n; i++) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 0x100000001b3ull;
    };
    const uint64_t lengths[2] = {an, bn};
    more(lengths, sizeof lengths), more(a, an), more(b, bn);
    return h ? h : 1;
}

/// The programs that hung the GPU, by the build they did it in: a line each, "<build> <key>", the build with no spaces
class HungPrograms {
public:
    static constexpr size_t kMost = 24;   // (more than this is no program's fault: none is added)

    static std::string build_word(const char* build) {
        std::string b = build && *build ? build : "unknown";
        for (char& c : b)
            if ((unsigned char)c <= ' ') c = '_';
        return b;
    }
    static std::string line(const std::string& build, uint64_t key) {
        char k[24];
        snprintf(k, sizeof k, " %016llx\n", (unsigned long long)key);
        return build + k;
    }
    /// The file's text; another build's lines, and what is no line, are passed over
    void read(const std::string& text, const std::string& build) {
        for (size_t at = 0; at < text.size();) {
            const size_t end = std::min(text.find('\n', at), text.size());
            const std::string l = text.substr(at, end - at);
            at = end + 1;
            const size_t sp = l.find(' ');
            unsigned long long k = 0;
            if (sp == std::string::npos || l.compare(0, sp, build) || sscanf(l.c_str() + sp, "%llx", &k) != 1) continue;
            add(k);
        }
    }
    /// Program keys in hex with anything between them, of no build (RX_D3D12_LEAVE_OUT)
    void read_keys(const char* text) {
        for (const char* p = text ? text : ""; *p;) {
            char* end = nullptr;
            const unsigned long long k = isxdigit((unsigned char)*p) ? strtoull(p, &end, 16) : 0;
            if (k) add(k);
            p = end && end != p ? end : p + 1;
        }
    }
    /// true when it is new
    bool add(uint64_t key) {
        if (!key || holds(key) || keys.size() >= kMost) return false;
        keys.push_back(key);
        return true;
    }
    /// true when it was there
    bool drop(uint64_t key) {
        const auto at = std::find(keys.begin(), keys.end(), key);
        if (at == keys.end()) return false;
        keys.erase(at);
        return true;
    }
    bool holds(uint64_t key) const { return std::find(keys.begin(), keys.end(), key) != keys.end(); }
    size_t size() const { return keys.size(); }
    std::string text(const std::string& build) const {
        std::string t;
        for (const uint64_t k : keys) t += line(build, k);
        return t;
    }

private:
    std::vector<uint64_t> keys;
};

/// The programs whose pipeline was not made after a minute, or as the memory ran out, once: tried again at the next start, and left out from the one after only
/// when it is not made then either. Slow is not endless: a Series S took five minutes for some, and one closed before that would have
/// had them missing from the picture for as long as it kept the build. One more try holds a worker, not the picture (d3d_jobs.cpp)
class SlowPrograms {
public:
    enum class Say { nothing, again, leave_out };
    void read(const std::string& text, const std::string& build) { before.read(text, build); }
    Say add(uint64_t key) {
        if (before.holds(key)) return Say::leave_out;
        return now.add(key) ? Say::again : Say::nothing;
    }
    /// It was made after all. true when it was there
    bool drop(uint64_t key) {
        const bool a = before.drop(key), b = now.drop(key);
        return a || b;
    }
    std::string text(const std::string& build) const { return before.text(build) + now.text(build); }

private:
    HungPrograms before, now;   // (of the runs before, of this one)
};

// ---- d3d_crumbs.cpp ----

extern bool crumbs_on;   // (set once, as the device is made)

/// (diag_device_made) The buffer, the switches and the programs left out. lost_last: the last run lost its device: the draws are
/// marked too, not the dispatches alone
void crumbs_make(bool lost_last);
/// (replay_mu) An operation about to be recorded: its number, 0 when the GPU is not to write it. args: an indirect one's slot
uint32_t crumb_put(CrumbOp op, uint32_t a, uint32_t b, uint32_t c, int32_t args = -1);
/// (on the real list) around the operation of this number
void crumb_begin(ID3D12GraphicsCommandList* l, uint32_t seq);
void crumb_end(ID3D12GraphicsCommandList* l, uint32_t seq);
/// (replay_mu) The arguments the GPU will read at `slot` of their ring, copied for the report too: src is a copy's source now
void crumb_args(ID3D12GraphicsCommandList* l, ID3D12Resource* src, uint64_t off, uint32_t bytes, uint64_t slot);
/// (a lost device) What the GPU was in, into the log, and the program that hung it into the file
void crumbs_report();
/// (d3d_stall.cpp: the GPU stands still, the device is not lost) What it is in, into the log
void crumbs_tell();
/// (a thread of its own, ten times a second) What the GPU does now, into its file (GpuDiary)
void crumbs_keep();
/// (replay_mu) This program hung the GPU in an earlier run of this build: it is left out
bool program_hung(uint64_t key);
/// (any thread) The driver's compiler did not finish this program's pipeline in an earlier run of this build, or in this one: it is
/// not asked for again, and what uses it is left out; nor is one of RX_D3D12_LEAVE_OUT's, in any build. add: it is not made after a minute, or the memory
/// ran out while it was made (how: which, for the log), which the second run it happens in writes down for the next ones (SlowPrograms;
/// RX_D3D12_SKIP_HUNG); drop: it did finish
bool program_endless(uint64_t key);
void endless_add(uint64_t key, const char* how);
void endless_drop(uint64_t key);
/// (any thread) This program's pipeline failed after ns, and the device that was there as it began is gone: when the driver stopped
/// in it, it is said and left out from the next start on, as an endless one is
/// shaders: their mark (shaders_mark). While the memory was not running out it is kept for every later build as well: the same bytes stop
/// the same driver again, and each update lost the device once more. A build that writes the shader otherwise tries it, as a new driver does
void pipeline_lost(uint64_t key, int64_t ns, uint64_t shaders);
/// (any thread) Shaders of these very bytes stopped this driver in an earlier run, of any build: they are not given to it
bool shaders_stopped(uint64_t key, const void* a, size_t an, const void* b = nullptr, size_t bn = 0);

/// (replay_mu) The operations recorded while it lives are this program's
struct CrumbFor {
    CrumbFor(const char* what, uint64_t key);
    ~CrumbFor();
    CrumbFor(const CrumbFor&) = delete;
    CrumbFor& operator=(const CrumbFor&) = delete;

private:
    const char* what_;
    uint64_t key_;
};

}  // namespace d3d
