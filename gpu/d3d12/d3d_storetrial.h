// (longshot) Whether a driver takes the pipeline store (docs/d3d12.md section 3.7; d3d_pipestore.cpp, RX_D3D12_PIPELINE_STORE=2): the
// console's lost the device in every early run that had it on, so it is tried once, in the launcher's Precompile, where no game is lost
// with it, and what came of it is kept in a small file. No D3D12 here: tests/test_d3d12_store_trial.py runs it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace d3d {

class StoreTrial {
public:
    enum State : uint32_t { kUntried = 0, kTrying = 1, kWorks = 2, kOff = 3, kLostOnce = 4, kLostTwice = 5 };   // (kLost*: on still)

    /// What the file at `path` says of the driver `stamp` names. A trial the app ended in is one that failed; another driver's says nothing
    State open(const std::string& path, uint64_t stamp) {
        at = path, of = stamp, now = kUntried;
        Kept k{};
        if (FILE* f = fopen(path.c_str(), "rb")) {
            const bool whole = fread(&k, sizeof k, 1, f) == 1;
            fclose(f);
            if (whole && k.magic == kMagic && k.stamp == stamp && k.state <= kLostTwice) now = k.state == kTrying ? kOff : (State)k.state;
        }
        return now;
    }
    /// Whether a trial's file, its first n bytes, says that the store is on, whichever driver it is of: for the launcher, which has no
    /// device yet (xbox/app/prepare_progress.h)
    static bool says_on(const void* bytes, size_t n) {
        Kept k{};
        if (n < sizeof k) return false;
        memcpy(&k, bytes, sizeof k);
        return k.magic == kMagic && (k.state == kWorks || k.state == kLostOnce || k.state == kLostTwice);
    }
    State state() const { return now; }
    bool on() const { return now == kWorks || now == kLostOnce || now == kLostTwice; }
    /// The device is lost in a run that used the store. In the trial that is the store's doing. Later any shader may have done it, as
    /// thousands of them are made: the third puts it off
    void lost() { set(now == kWorks ? kLostOnce : now == kLostOnce ? kLostTwice : kOff); }
    /// Kept on the disk before it returns. false: it could not be, and then nothing is tried: an end in it would leave no word
    bool set(State s) {
        now = s;
        const Kept k{kMagic, s, of};
        FILE* f = fopen(at.c_str(), "wb");
        const bool ok = f && fwrite(&k, sizeof k, 1, f) == 1 && !fflush(f);
        if (f) fclose(f);
        return ok;
    }

private:
    static constexpr uint32_t kMagic = 0x31545344;   // ("DST1")
    struct Kept {
        uint32_t magic, state;
        uint64_t stamp;
    };
    std::string at;
    uint64_t of = 0;
    State now = kUntried;
};

/// Whether the store is worth a trial with the adapter of this name. An Xbox Series' driver (SraKmd_arden, SraKmd_lockhart) lost the device at each:
/// three of three in players' logs, and two other projects' consoles at GetCachedBlob and at an empty ID3D12PipelineLibrary alike. A trial
/// there costs each player a restart. One that a console once passed still counts (StoreTrial::open)
inline bool store_tries(const std::string& adapter) { return adapter.rfind("SraKmd", 0) != 0; }

/// Whether pipelines from the driver's blobs are worth it, by what the same ones took to make and to load (ns): a third at most. What was
/// made in no time (a quarter of a second for them all) says nothing against it
inline bool store_worth(int64_t made, int64_t loaded) { return made < 250'000'000 || loaded <= made / 3; }

/// A driver may answer from its own memory in the run that made them: loads that take long in a later run say the blobs hold nothing
class StoreLoads {
public:
    static constexpr int64_t kLongNs = 2'000'000'000;
    static constexpr int kLongMost = 5;
    /// One was loaded in ns. true: that was the last of too many slow ones, said once
    bool loaded(int64_t ns) {
        n++, total += ns;
        if (ns > most) most = ns;
        return ns >= kLongNs && ++slow == kLongMost;
    }
    uint64_t n = 0;
    int64_t total = 0, most = 0;

private:
    int slow = 0;
};

}  // namespace d3d
