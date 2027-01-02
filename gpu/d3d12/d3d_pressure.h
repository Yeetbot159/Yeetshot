// (longshot) What the renderer does as the process nears RX_D3D12_HARD_LIMIT_MB, the memory a console lets the app have (past it
// an allocation fails, and the graphics driver may stop): how near it is, and how many shaders are made at once then. No Windows
// call here: tests/test_d3d12_pressure.py runs it.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>

namespace d3d {

/// 0 normal, 1 soft (the limit less 400 MB), 2 hard (less 150 MB), 3 at the limit. No limit (0): always 0
inline int pressure_level(uint64_t used_mb, uint64_t limit_mb) {
    if (!limit_mb) return 0;
    if (used_mb >= limit_mb) return 3;
    if (limit_mb > 150 && used_mb >= limit_mb - 150) return 2;
    if (limit_mb > 400 && used_mb >= limit_mb - 400) return 1;
    return 0;
}

/// How many of `workers` threads may make a program's DXIL or a pipeline at once, by the room left: each takes tens of MB, a large
/// one two hundred and more, for as long as it does (kMakingMb), the `slow` ones that are stuck too. Three to five at once took the
/// last 800 MB in a player's two runs, from 4,200 MB on, where the level is still 0. Never none, as the replay waits for some
constexpr uint64_t kMakingMb = 250;
inline int pressure_workers(uint64_t used_mb, uint64_t limit_mb, int slow, int workers) {
    if (!limit_mb || workers <= 1) return workers;
    const uint64_t held = used_mb + 96 + kMakingMb * (uint64_t)(std::max)(slow, 0);
    return held >= limit_mb ? 1 : (int)std::clamp<uint64_t>((limit_mb - held) / kMakingMb, 1, (uint64_t)workers);
}

/// How many pipelines count against one more: those the game asked for (`making`), and those made ahead (`ahead`) when nothing else
/// is asked for. Near the limit the ones that take long do too (`slow`, not those known to never end), with less than 150 MB left all:
/// two large ones at once went past what the console allows, and it closes the app then
inline int pressure_making(int level, bool asked, int making, int ahead, int slow) {
    return making + (level >= 2 || !asked ? ahead : 0) + (level >= 1 ? slow : 0);
}

/// (bytes of DXIL) A pipeline this small takes a tenth of a large one's memory and time: the slowest compute one in the players' logs took
/// 1.5 s. It does not wait behind the large ones
constexpr size_t kSmallPipe = 32 * 1024;
constexpr uint64_t kSmallMb = 64;
/// Whether one more small pipeline is made beside the `large` and `small` ones: with room for all of what those may take yet, down to the
/// last 150 MB. Each counted as a large one: a Series S made one or two at a time from 4,400 MB on, with 141 waiting, most of them
/// small, and Kokiri Forest went at a picture in 10 s (https://github.com/yeetbot159/yeetshot/issues/36). Beside nothing but `stuck`
/// ones, which have most of their memory, one goes on all the same: nothing at all was made for 45 s each time a program took over a
/// minute, five times in one run, with up to 305 waiting (https://github.com/yeetbot159/yeetshot/issues/39)
inline bool pressure_small(int level, uint64_t used_mb, uint64_t limit_mb, int large, int small, int stuck = 0) {
    if (!limit_mb) return true;
    if (large > 0 || small > 0) large += (std::max)(stuck, 0);
    return level < 2 && used_mb + 96 + kMakingMb * (uint64_t)(std::max)(large, 0) + kSmallMb * (uint64_t)((std::max)(small, 0) + 1) <= limit_mb;
}

/// Whether no large pipeline begins now (RX_D3D12_LARGE_HOLD): with less than 150 MB left, or than 300 beside one that has been in the
/// driver's compiler for over a minute (`endless`), which holds its memory and takes more though it counts as made no longer. One at
/// least always began: in a Series X's log, at 4,935 MB of 5,024, the next large one did in the very second the one before was a minute
/// old, both took 180 MB in 8 s, and the console closed the game (https://github.com/yeetbot159/yeetshot/issues/46). It comes
/// down again as they end, some 400 to 600 MB each; the small ones and the translations go on.
/// Not without end, though: where the game and the picture alone fill the memory, nothing that ends gives any back, and what draws
/// with the large ones was never seen (a player's first visit to Hyrule Field, 4.8 GB in use all the way: an owl with eyes and no
/// body for its whole scene). From kStarved seconds on, `waited` without one, room is made for it (pressure_starved); after
/// kHeldMost the room beside an endless one is no longer asked for, and with none beside it one begins if what most take still fits
/// under what the console itself allows, 96 MB past the limit. What it takes goes by its size: counted as 200 MB each, some 500 waited
/// for forty minutes of a Series S's session at 4,933 to 4,949 MB in use, 13 MB short of the 4,920 where one may begin, and at 1,000
/// the picture had most of its things missing. And after one that had to wait so long the next one waits kNextWaits seconds, for the
/// memory to come back, not all of kHeldMost again: 500 of them would take three hours
constexpr int kStarved = 3, kHeldMost = 20, kNextWaits = 2;
constexpr uint64_t kPastLimitMb = 96, kLargeTakesMb = 200;
/// The memory one of `bytes` of DXIL (0: not known) is given while it is made: 1 MB for each KB, and 80. An estimate, with room in it: two
/// at once took 180 MB in a Series X's log. The log says what each took (jobs_tick)
inline uint64_t pressure_takes(size_t bytes) {
    if (!bytes) return kLargeTakesMb;
    return (std::min)(kLargeTakesMb, 80 + (uint64_t)bytes / 1024);
}
/// The seconds waited that the next one begins with, when one begins after `waited` of them
inline int pressure_waited_next(int waited) { return waited >= kHeldMost ? kHeldMost - kNextWaits : 0; }
inline bool pressure_starved(int waited) { return waited >= kStarved; }
inline bool pressure_holds(uint64_t used_mb, uint64_t limit_mb, int endless, int waited = 0, uint64_t takes_mb = kLargeTakesMb) {
    const bool long_enough = waited >= kHeldMost;
    if (pressure_level(used_mb + (endless > 0 && !long_enough ? 150 : 0), limit_mb) < 2) return false;
    return endless > 0 || !long_enough || used_mb + takes_mb > limit_mb + kPastLimitMb;
}

/// Whether another large pipeline may start beside `active_large` compiling or stuck (< 60 s) large ones. Large compute pipelines
/// take 400 to 600 MB each in XBSC_XS.dll: at 3,857 MB on Series S (v4.4.0.197), a 3rd beside a stuck one and a 2nd spiked +1,260 MB
/// in 9 s and crashed XBSC_XS.dll with write 0x0
constexpr uint64_t kLargeBesideMb = 550;
inline bool pressure_another_large(uint64_t used_mb, uint64_t limit_mb, int active_large) {
    if (!limit_mb || active_large <= 0) return true;
    return used_mb + kPastLimitMb + kLargeBesideMb * (uint64_t)(active_large + 1) <= limit_mb;
}

/// Whether even pipelines made ahead that are too large to be made again there go (d3d_warm.h warm_large): past where the picture's targets
/// may still go, with less than half of what the limit leaves to the console's end
constexpr uint64_t kLargeGoPastMb = 48;
inline bool pressure_large_go(uint64_t used_mb, uint64_t limit_mb) { return limit_mb && used_mb >= limit_mb + kLargeGoPastMb; }

/// What the renderer's own copies and textures leave free under the limit while a pipeline is made, whose memory it cannot count
/// ahead: they filled it to the last MB, and a large shader's 100 MB and more went past the 96 MB the limit keeps to the console's
constexpr uint64_t kCompilerMb = 96;
/// What textures and copies leave free for the render targets: a texture left out is a surface with none, a target left out is a black
/// picture (https://github.com/yeetbot159/yeetshot/issues/34)
constexpr uint64_t kTargetsMb = 32;
inline uint64_t pressure_limit_mb(uint64_t limit_mb, int making) {
    return making > 0 && limit_mb > 2 * kCompilerMb ? limit_mb - kCompilerMb : limit_mb;
}
/// How far what is made may go: textures and copies to pressure_limit_mb less the targets' part, a render target halfway into what the
/// compiler is left as well. Some 160,000 targets were refused in three minutes of a Series S's log, at 4,925 MB of 5,024, while one
/// pipeline after another was made: a black picture, with the game going on (https://github.com/yeetbot159/yeetshot/issues/41)
/// A target of kPictureTarget bytes at most goes kTargetsPastMb past the limit itself, a third of what it leaves to the console's own end.
/// The picture is black, or its light wrong, without one of them, and they are few: the screen's own take 4.0 MB each at 1280x720, all
/// together some 140. The memory stood at 5,005 to 5,051 MB for most of two players' sessions, with 4,976 or 5,024 allowed: 829,325 refused
/// in one, the scene black for a second at a time as its draws had no target, and every shade black without the ambient occlusion's 0.3
/// (https://github.com/yeetbot159/yeetshot/issues/83 and 90)
constexpr uint64_t kPictureTarget = 8 << 20, kTargetsPastMb = 32;
inline uint64_t pressure_room_mb(uint64_t limit_mb, int making, bool target, uint64_t bytes = ~0ull) {
    const uint64_t room = pressure_limit_mb(limit_mb, making);
    if (target && bytes <= kPictureTarget && limit_mb > 2 * kCompilerMb) return limit_mb + kTargetsPastMb;
    if (target) return room < limit_mb ? room + kCompilerMb / 2 : room;
    return room > 2 * kTargetsMb ? room - kTargetsMb : room;
}
/// How many bytes of dead targets' resources are kept for the next ones at a level, and for how many presents. At 2 and above none was:
/// each of the targets the game makes anew for every picture was let go and made again, some 250 a second, each counted as more
/// memory until the next count. What the last pictures used is taken again by the next one: its memory is in use either way
/// (at 1, where nothing is refused yet, 16 MB of them for as long as ever)
constexpr uint64_t kPoolPressedMb = 32, kPoolPressedPresents = 3;
inline uint64_t pressure_pool_keep(int level, uint64_t most) {
    return level >= 2 ? (std::min)(most, kPoolPressedMb << 20) : level == 1 ? (std::min)(most, (uint64_t)16 << 20) : most;
}
inline uint64_t pressure_pool_presents(int level, uint64_t presents) { return level >= 2 ? (std::min)(presents, kPoolPressedPresents) : presents; }
/// How many bytes of sampled textures go, those unused longest first, once something found no room: an eighth of them at each
/// look, until it fits. In that log 380 MB of them stayed, as they were under what the level lets them keep (384 MB)
inline uint64_t pressure_textures_go(uint64_t held, bool refused) { return refused ? held / 8 : 0; }

/// Whether another worker takes the place of one that is stuck in the driver's compiler: 8 at most. The `stuck` ones and the ones
/// that are not (`free`) may each take a large shader's memory yet, kLargeMb: one more only with room for them all, or the console,
/// past its limit, closes the app. When every worker is stuck one takes over all the same (pressure_making says when it may begin)
constexpr uint64_t kLargeMb = 150;
inline bool pressure_replaces(uint64_t used_mb, uint64_t limit_mb, int stuck, int free, int replaced) {
    if (replaced >= 8) return false;
    if (free <= 0) return true;
    return pressure_level(used_mb + kLargeMb * (uint64_t)((std::max)(stuck, 0) + free), limit_mb) < 1;
}

/// Whether a small pipeline the replay waits for is made beside the large ones that hold every worker (job_wait_most), one at a time:
/// while its own memory fits, and what the `large` ones that are not stuck may take yet, but for the one that may always run
/// (pressure_workers). It took a large one's room below the soft level, 4,474 MB of a Series S's 5,024: 43 of the 53 pipelines
/// a picture waited for in vain were small ones that had not begun (https://github.com/yeetbot159/yeetshot/issues/39)
inline bool pressure_apart(uint64_t used_mb, uint64_t limit_mb, int large) {
    return !limit_mb || used_mb + kSmallMb + kMakingMb * (uint64_t)(std::max)(large - 1, 0) <= limit_mb;
}

/// Whether a program stuck in the driver's compiler is written down for the next start (d3d_jobs.cpp, the one longest there): the
/// memory is about to run out. One that never ends takes more the longer it runs, some 600 MB in a Series X's log, and the console
/// closes the app with no last word (https://github.com/yeetbot159/yeetshot/issues/32). One that is made after all is taken out again
inline bool pressure_blames(uint64_t used_mb, uint64_t limit_mb) { return pressure_level(used_mb, limit_mb) >= 2; }

/// How long the replay waits for the pipelines it needs, all of a stretch together. Each had its own 20 s, then 8 s: a frame with 17 of
/// them stood still for 160 s in a Series S's log (https://github.com/yeetbot159/yeetshot/issues/31). Then a frame had 20 s, and one
/// more for each after it, with no end, and the next frame another 20: near the limit nothing is made while one is stuck in the
/// driver, so those seconds bought nothing (https://github.com/yeetbot159/yeetshot/issues/39: 60 s in one submit). Now the frames
/// have `most` between them and half as much again a second at a time, where a second that got its pipeline counts as a quarter: work
/// the game does once and never again is worth a wait that gets somewhere. A second comes back for every two that went by without
/// a wait. One thread (replay_mu)
class PipeWaits {
public:
    static constexpr int64_t kSecond = 1'000'000'000;
    /// The seconds to wait for the next one: 0 without end (most 0), -1 not at all
    int next(int most, int64_t now) {
        if (most <= 0) return 0;
        spent_ = (std::max<int64_t>)(0, spent_ - (now - since_) / 2), since_ = now;
        const int64_t left = most - spent_ / kSecond;
        over_ = left < 1;
        if (!over_) return (int)left;
        return spent_ < most * kSecond / 2 * 3 ? 1 : -1;
    }
    /// It was waited for from the last next() until now (made: and it is there)
    void waited(int64_t now, bool made) { spent_ += (now - since_) / (over_ && made ? 4 : 1), since_ = now; }

private:
    int64_t spent_ = 0, since_ = 0;
    bool over_ = false;   // (past `most`)
};

/// How much of the sampled textures stays at a level (those the last frames used stay whatever it says), in bytes. Above Market's
/// 280 MB, so that a load's peak does not start a round of dropping and making again; below it only while a large pipeline waits for
/// the room (`starved`): what is out of sight goes then, for what is in sight and not drawn
inline uint64_t pressure_textures_keep(int level, bool starved) {
    return (uint64_t)(starved ? 192 : level >= 3 ? 320 : level == 2 ? 384 : 512) << 20;
}

/// How long until the memory is counted again, in ms (a count takes some 50 ms): a scene's load takes some 400 MB in a few seconds
inline int pressure_count_ms(uint64_t used_mb, uint64_t limit_mb) {
    return limit_mb && used_mb + 900 >= limit_mb ? 500 : 2000;
}

/// The memory in use now, from two counts, each some time old: the process's own (its private memory, which takes some 50 ms) and
/// the console's, the one its limit is held to, which has the game's code in it too. What the renderer made since a count is
/// added to it, and the larger counts: three textures made between two counts went past the limit unseen. Any thread
class MemoryCount {
public:
    enum Of { kOwn, kConsole };
    /// A count, in bytes, by ask(). What was made before it is in it; what is made while it runs may be or not, and stays added. One at
    /// a time: two that took back the same bytes would have made it less than none. 0: it does not say, and the other count alone
    /// holds until it does. It stayed as it was, with all that was made since added and never taken back: 5,021 MB for as long as a
    /// Series X's player went on, with 4,159 in use, so no target was made any more (https://github.com/yeetbot159/yeetshot/issues/34)
    template <class Ask>
    void count(Of i, Ask&& ask) {
        Count& c = at_[i];
        std::lock_guard<std::mutex> one(c.counting);
        uint64_t before = 0;
        {
            std::lock_guard<std::mutex> g(c.mu);
            c.asked = before = c.made.load(std::memory_order_relaxed);
        }
        const uint64_t bytes = ask();
        std::lock_guard<std::mutex> g(c.mu);
        c.bytes.store(bytes, std::memory_order_relaxed);
        c.made.fetch_sub(before, std::memory_order_relaxed);
        c.asked = 0;
    }
    void add(uint64_t bytes) {
        for (Count& c : at_) {
            std::lock_guard<std::mutex> g(c.mu);
            c.made.fetch_add(bytes, std::memory_order_relaxed);
        }
    }
    /// So many bytes that were added are let go. Only what was made since the last count is taken back: a count never reads less than
    /// it last said, and what a count that runs now may have seen stays until it ends. Without it a picture's targets, let go and made
    /// again, were counted once more for each time: memory that is not in use refused the next ones until the next count, up to half a
    /// second of a black picture
    void gone(uint64_t bytes) {
        for (Count& c : at_) {
            std::lock_guard<std::mutex> g(c.mu);
            const uint64_t made = c.made.load(std::memory_order_relaxed), spare = made - (std::min)(made, c.asked);
            c.made.fetch_sub((std::min)(bytes, spare), std::memory_order_relaxed);
        }
    }
    uint64_t now() const { return (std::max)(of(kOwn), of(kConsole)); }
    /// One count with what was made since; 0 when it does not say
    uint64_t of(Of i) const { return sum(at_[i]); }
    /// Whether that many more stay within the limit (0: none is set)
    bool fits(uint64_t bytes, uint64_t limit) const { return !limit || now() + bytes <= limit; }

private:
    struct Count {
        std::atomic<uint64_t> bytes{0}, made{0};
        std::mutex counting, mu;   // (mu: made and asked together, held for a few instructions)
        uint64_t asked = 0;        // (mu) what a count that runs now takes back as it ends
    } at_[2];
    static uint64_t sum(const Count& c) {
        const uint64_t bytes = c.bytes.load(std::memory_order_relaxed);
        return bytes ? bytes + c.made.load(std::memory_order_relaxed) : 0;
    }
};

/// Whether pipelines made ahead that were slow to make go for a render target: not for a while after some went and the memory in use
/// stayed as it was. 32 times eight of them went in one run on a Series S, 4,950 to 4,985 MB in use after each: what Precompile and
/// the start had made was made again as it was drawn, seconds each (https://github.com/yeetbot159/yeetshot/issues/48). One thread at a time
class GiveHelps {
public:
    static constexpr int64_t kWaitNs = 60'000'000'000;
    static constexpr uint64_t kHelpsMb = 8;
    bool may(int64_t now) const { return now >= until_; }
    void gave(uint64_t before_mb, uint64_t after_mb, int64_t now) {
        if (after_mb + kHelpsMb > before_mb) until_ = now + kWaitNs;
    }

private:
    int64_t until_ = 0;
};

/// The ranges of memory [lo, hi) no copy could be made of for want of room, each tried again after a while, not at the next draw
/// that needs it: at the limit every one of some thousand draws a frame tried again, and each try asks the system for the range's
/// pages and gives the renderer's spare resources up. What needs less than was refused is tried at once. One thread at a time
class NoRoom {
public:
    static constexpr int64_t kWaitNs = 100'000'000;
    void refused(uint64_t lo, uint64_t hi, int64_t now) {
        if (at_.size() >= 1024) std::erase_if(at_, [now](const auto& r) { return now - r.second.at >= kWaitNs; });
        at_[lo] = {hi, now};
    }
    bool waits(uint64_t lo, uint64_t hi, int64_t now) {
        const auto it = at_.find(lo);
        if (it == at_.end()) return false;
        if (now - it->second.at < kWaitNs) return hi >= it->second.hi;
        at_.erase(it);
        return false;
    }

private:
    struct Refused {
        uint64_t hi;
        int64_t at;
    };
    std::map<uint64_t, Refused> at_;
};

}  // namespace d3d
