/* nn::os synchronization: mutexes, condition variables, events (light, normal, system, timer), semaphores,
   message queues, reader/writer locks, multi-wait.

   Every guest object is a host monitor (SRW lock + condition variable + state) found by the guest address of its
   nn::os struct; the guest struct itself is left alone, but for a mutex's object number kept in its MutexType
   (HOS_MUTEX_GUEST_ID, on unless set off: obj_by_word). An object the game never initialized (nn::os has static
   initializers) is created on first use. Mutexes are always recursive: relocking a non-recursive nn::os mutex
   would be a game bug on hardware anyway. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef _WIN32
#include <pthread.h>   /* (HOS_OBJ_CACHE=sets: a thread's cache freed as it ends) */
#endif
#ifdef TRACY_ENABLE
#define HT_WRAP_LOCKS   /* (LONGSHOT_TRACY: this file's locks that have to wait are zones) */
#include "hos_tracy.h"
/* (a blocked guest thread's zone: the object's guest address and the guest caller, which tell the game's waits apart) */
#define HT_GUEST_TEXT(z, key) HT_ZONE_TEXTF(z, "%#llx, lr %#llx", (unsigned long long)(key), \
                                            (unsigned long long)(hos_ctx() ? hos_ctx()->x[30] : 0))
#endif

enum { K_MUTEX = 1, K_COND, K_EVENT, K_SEMA, K_QUEUE, K_RWLOCK, K_MULTIWAIT, K_HOLDER, K_TIMER };
_Static_assert(K_TIMER < 16, "obj_ident keeps a kind in 4 bits (K_TIMER: the last kind)");

typedef struct Obj {
    uint64_t key;
    int kind;
    uint32_t id;   /* (longshot) its number (obj_new_locked, obj_of_id), 0 for none: HOS_OBJ_CACHE=sets keeps numbers */
    /* (longshot) the key and kind as one word (obj_ident), set with the kind (obj_kind_set) and read by obj_is in one load.
       Kept like life */
    uint64_t ident;
    SRWLOCK lk;
    CONDITION_VARIABLE cv;
    /* how many times the address was made again (obj_lookup), kept like lk and cv: a condition variable's waiter still
       in from an earlier one (a misuse) is told apart by it (cv_same_life) */
    unsigned life;
    /* mutex / rwlock */
    HosThread *owner;
    int count, readers;
    int mwait;   /* mutex or event: threads asleep on it (or about to be): unlock wakes only then */
    /* event / timer */
    int signaled, autoclear;
    int64_t due_ns, period_ns;
    /* semaphore */
    int sem, sem_max;
    /* queue */
    uint64_t *q;
    int qcap, qhead, qlen;
    /* condvar */
    uint64_t gen;
    /* (EvilOOT) Horizon's handoff: mutex: condition variable waiters a signal has woken that the mutex is owed to;
       condvar: its waiters, those a signal has given the mutex to and not yet out, the mutex they wait with
       (cv_mixed: waiters with more than one: no handoff); each owed mutex with the generation its signal was made at
       (cv_owed_gen: only a waiter that came in at that generation or before, one the signal woke, may take it) */
    int reserved;
    int cv_waiting, cv_in, cv_owed, cv_mixed;   /* (cv_waiting: counted before cv->lk, read by Signal without it; cv_in: under cv->lk) */
    struct Obj *cv_mutex, *cv_owed_mutex[8];
    uint64_t cv_owed_gen[8];
    /* multi-wait holder: its event; multi-wait: linked holders */
    uint64_t event;
    struct Obj **links;
    int nlinks, caplinks;
    struct Obj *mw;    /* holder -> the multi-wait it is linked to */
    int spin_misses, spin_waits;
    int64_t sig_ns;      /* (HOS_WAKE_LAT: when it was last signaled / sent to) */
    struct Obj *spare;   /* (on the spare list: see spares) */
} Obj;

/* (longshot) An object's key and kind as one word, which obj_is reads with one load: the kind in the top 4 bits over a key
   under 2^60 (a guest address: the Switch's are under 2^39); 0, which no lookup asks for, for kind 0 (a tombstone) or a
   larger key (such an object is left to the table's lock: never a cache hit) */
static inline uint64_t obj_ident(uint64_t key, int kind) { return kind && !(key >> 60) ? key | (uint64_t)kind << 60 : 0; }
/* (table_lock held) o's kind, and with it its identity word: every write of a kind comes here, after the key (release:
   the object as made is seen by a reader that sees the word) */
static inline void obj_kind_set(Obj *o, int kind) {
    __atomic_store_n(&o->kind, kind, __ATOMIC_RELEASE);
    __atomic_store_n(&o->ident, obj_ident(o->key, kind), __ATOMIC_RELEASE);
}

static int wake_lat_on(void);   /* (HOS_WAKE_LAT, below) */

/* ---- the object table: open addressing on the guest address --------------------------------------------- */
static SRWLOCK table_lock = SRWLOCK_INIT;
static Obj **table;
static uint64_t *table_keys;   /* each slot's object's key, beside it: a probe compares keys without visiting objects */
static uint64_t cap, used;
typedef struct Table {   /* (the slots, then the keys: cap of each) */
    uint64_t cap;
    Obj *slot[];
} Table;
static uint64_t *table_keys_of(const Table *t) { return (uint64_t *)(void *)(t->slot + t->cap); }
static Table *live;

static uint64_t slot_of(uint64_t key, uint64_t c) { return (key * 0x9E3779B97F4A7C15ULL >> 20) & (c - 1); }

static Obj *find_locked(uint64_t key) {
    if (!table) return NULL;
    for (uint64_t i = slot_of(key, cap);; i = (i + 1) & (cap - 1)) {
        if (!table[i]) return NULL;
        if (table_keys[i] == key && table[i]->kind) return table[i];
    }
}

/* An object finalized (or initialized again) is a tombstone (kind 0). The same address initialized again reuses it in
   place (obj): the game initializes and finalizes ~25 short-lived mutexes and events a frame, and a new object each
   time leaked 13 MB a minute in the browser build. A tombstone whose slot another address takes (or that a rehash
   drops) is freed 30 s later, unless it still links or is linked by a multi-wait (links, mw): freeing one still
   linked (after 10 s, 2026-10-16) hung most boots. */
static Obj **graves;
static int64_t *grave_times;
static size_t grave_head, grave_count, grave_cap;

/* Objects are not given back to the heap: a freed one goes to this list (under table_lock) and a new object takes it,
   so a pointer obj()'s per-thread caches hold always points to an object, which they check by its identity (obj_is). (A
   global count of frees that invalidated every cache missed nearly always: the game's ~25 short-lived objects a frame
   are freed 30 s later, each its own invalidation.) */
static Obj *spares;

static void bury_locked(Obj *o) {
    static int keep = -1;
    if (keep < 0) keep = env_on("HOS_KEEP_DEAD_OBJECTS");
    if (keep) return;
    const int64_t now = hos_now_ns();
    while (grave_count && now - grave_times[grave_head] > 30000000000LL) {
        Obj *d = graves[grave_head];
        grave_head = (grave_head + 1) % grave_cap;
        grave_count--;
        if (__atomic_load_n(&d->cv_waiting, __ATOMIC_SEQ_CST) > 0) {
            /* (a condition variable waiter still in, a misuse: its lock and condition variable are not made again under
               it; looked at again in 30 s) */
            graves[(grave_head + grave_count) % grave_cap] = d;
            grave_times[(grave_head + grave_count) % grave_cap] = now;
            grave_count++;
            continue;
        }
        if (!d->kind && !d->mw && !d->nlinks) {
            free(d->q);
            free(d->links);
            d->q = NULL;
            d->links = NULL;
            d->spare = spares;
            spares = d;
        }
    }
    if (grave_count == grave_cap) {
        const size_t ncap = grave_cap ? grave_cap * 2 : 1024;
        Obj **ng = (Obj **)malloc(ncap * sizeof *ng);
        int64_t *nt = (int64_t *)malloc(ncap * sizeof *nt);
        if (!ng || !nt) {
            free(ng);
            free(nt);
            return;
        }
        for (size_t i = 0; i < grave_count; i++) {
            ng[i] = graves[(grave_head + i) % grave_cap];
            nt[i] = grave_times[(grave_head + i) % grave_cap];
        }
        free(graves);
        free(grave_times);
        graves = ng;
        grave_times = nt;
        grave_cap = ncap;
        grave_head = 0;
    }
    graves[(grave_head + grave_count) % grave_cap] = o;
    grave_times[(grave_head + grave_count) % grave_cap] = now;
    grave_count++;
}

/* the tombstone of this address, if it still has its slot */
static Obj *find_dead_locked(uint64_t key) {
    if (!table) return NULL;
    for (uint64_t i = slot_of(key, cap);; i = (i + 1) & (cap - 1)) {
        if (!table[i]) return NULL;
        if (table_keys[i] == key && !table[i]->kind) return table[i];
    }
}

/* (longshot, HOS_SYNC_TABLE_COMPACT: on unless set off) Half the slots used, live objects and tombstones alike, with under a
   quarter of them live: the table is rehashed where it is, at its size. The game makes and finalizes objects at new heap
   addresses all the time, each leaving a tombstone; doubling at every half-full table (=0, as before) grew it, the objects
   a full table holds and the old tables (kept for find_unlocked's readers) for the whole session, about 7 MB a minute in
   a memory tour (tests/test_obj_table_bounded.py). In place, a lookup without the lock reads a slot emptied or refilled
   meanwhile: an object is never freed and obj_is checks its identity, so it either finds its object or misses, and the
   locked lookup answers a miss */
static int compact_on(void) {
    static int on = -1;
    if (on < 0) on = env_on_or("HOS_SYNC_TABLE_COMPACT", 1);
    return on;
}
/* (the table at its last resize or compaction, for the sync: object cache log line: written under table_lock, read by
   obj_cache_flush without it) */
static uint64_t table_log_cap, table_log_live, table_log_grown, table_log_compacted;
static int64_t table_log_compact_ns, table_log_hold_ns, table_log_compact_at;
static int64_t table_log_max_compact_ns, table_log_max_hold_ns;
static void table_log_locked(uint64_t live_n, int compacted) {
    __atomic_store_n(&table_log_cap, cap, __ATOMIC_RELAXED);
    __atomic_store_n(&table_log_live, live_n, __ATOMIC_RELAXED);
    if (compacted) __atomic_store_n(&table_log_compacted, table_log_compacted + 1, __ATOMIC_RELAXED);
    else __atomic_store_n(&table_log_grown, table_log_grown + 1, __ATOMIC_RELAXED);
}
static int compact_locked(void) {   /* 1: the tombstones buried and the live objects put back, the size kept */
    uint64_t live_n = 0;
    for (uint64_t i = 0; i < cap; i++) live_n += table[i] && table[i]->kind;
    if (live_n * 4 >= cap) return 0;
    Obj **keep = (Obj **)malloc((live_n ? live_n : 1) * sizeof *keep);
    if (!keep) return 0;
    uint64_t n = 0;
    for (uint64_t i = 0; i < cap; i++) {
        Obj *t = table[i];
        if (!t) continue;
        if (t->kind) keep[n++] = t;
        else bury_locked(t);
        __atomic_store_n(&table[i], (Obj *)NULL, __ATOMIC_RELEASE);
    }
    for (uint64_t k = 0; k < n; k++) {
        uint64_t i = slot_of(keep[k]->key, cap);
        while (table[i]) i = (i + 1) & (cap - 1);
        __atomic_store_n(&table_keys[i], keep[k]->key, __ATOMIC_RELAXED);   /* (before the object: see find_unlocked) */
        __atomic_store_n(&table[i], keep[k], __ATOMIC_RELEASE);
    }
    free(keep);
    used = n;
    table_log_locked(n, 1);
    return 1;
}

static void insert_locked(Obj *o, int64_t *compact_ns) {
    if (table && used * 2 >= cap && compact_on()) {
        const int64_t start = hos_now_ns();
        if (compact_locked()) *compact_ns = hos_now_ns() - start;
    }
    if (!table || used * 2 >= cap) {
        uint64_t ncap = cap ? cap * 2 : 1 << 16;
        Table *t = (Table *)calloc(1, sizeof(Table) + ncap * (sizeof(Obj *) + sizeof(uint64_t)));
        if (!t) hos_fatal(NULL, "os: out of memory for the sync object table");
        Obj **nt = t->slot;
        t->cap = ncap;
        uint64_t *nk = table_keys_of(t);
        for (uint64_t i = 0; i < cap; i++)
            if (table[i] && table[i]->kind) {
                uint64_t j = slot_of(table[i]->key, ncap);
                while (nt[j]) j = (j + 1) & (ncap - 1);
                nt[j] = table[i];
                nk[j] = table[i]->key;
            } else if (table[i]) {
                bury_locked(table[i]);
            }
        table = nt;
        table_keys = nk;
        cap = ncap;
        used = 0;
        for (uint64_t i = 0; i < cap; i++) used += table[i] != NULL;
        table_log_locked(used, 0);
        __atomic_store_n(&live, t, __ATOMIC_RELEASE);
    }
    uint64_t i = slot_of(o->key, cap);
    while (table[i] && table[i]->kind) i = (i + 1) & (cap - 1);
    if (!table[i]) used++;
    else bury_locked(table[i]);   /* (a tombstone of another address) */
    __atomic_store_n(&table_keys[i], o->key, __ATOMIC_RELAXED);   /* (before the object: see find_unlocked) */
    __atomic_store_n(&table[i], o, __ATOMIC_RELEASE);
}

/* Whether o is key's object of that kind, read without table_lock (the caches, find_unlocked): its key and kind as one
   identity, of one life, in one load of its identity word (obj_ident), so a kind of one identity never pairs with a key
   of another, whatever happened between (tests/test_obj_cache_size.py, reuse: a reassignment after each of a lookup's
   loads). An object is given another identity (a spare given to another address, a tombstone made again at its
   address) only as a tombstone, whose word is 0 (obj_kind_set), and gets the new word last, with release; a new object
   has 0 until then. What it returns was that address's object of that kind when it was read, and stays so until the
   guest drops it: an object is never freed, and a dropped one is reused only after 30 s in the graves, not while a
   condition variable waiter or a multi-wait holds it (bury_locked) */
static inline int obj_is(Obj *o, uint64_t key, int kind) {
    const uint64_t w = obj_ident(key, kind);
    return w && __atomic_load_n(&o->ident, __ATOMIC_ACQUIRE) == w;
}

static Obj *find_unlocked(uint64_t key, int kind) {
    const Table *t = __atomic_load_n(&live, __ATOMIC_ACQUIRE);
    if (!t || !obj_ident(key, kind)) return NULL;   /* (an identity no object has: the locked lookup answers. Once, not at each probe) */
    const uint64_t *keys = table_keys_of(t);
    for (uint64_t i = slot_of(key, t->cap), n = 0; n < t->cap; i = (i + 1) & (t->cap - 1), n++) {
        Obj *o = __atomic_load_n(&t->slot[i], __ATOMIC_ACQUIRE);
        if (!o) return NULL;
        /* (the key beside the slot first; a slot changing meanwhile gives a miss, and the locked lookup answers. Then the
           object's identity: see obj_is) */
        if (__atomic_load_n(&keys[i], __ATOMIC_RELAXED) == key && obj_is(o, key, kind))
            return o;
    }
    return NULL;
}

static Obj *obj_lookup(uint64_t key, int kind);
/* Every nn::os call looks its object up by the guest address (~1.6% of the game threads' time at the castle: a probe
   of the shared table and a cache miss on a scattered object). Game threads use a few objects over and over: a small
   direct-mapped cache per thread answers those. An entry holds while its object is still that address's and of the
   kind asked for (objects are reused, never freed: spares). HOS_NO_OBJ_CACHE=1: off. */
static Obj *obj_nockpt(uint64_t key, int kind);
static void obj_cache_flush(void);
static int obj_cache_due;   /* (HOS_OBJ_CACHE: a thread's counts are due in the log line: obj_cache_flush) */
static Obj *obj(uint64_t key, int kind) {
    hos_vcore_checkpoint();   /* (virtual cores: every nn::os call, where a better waiter takes the core) */
    Obj *o = obj_nockpt(key, kind);
    if (__atomic_load_n(&obj_cache_due, __ATOMIC_RELAXED)) obj_cache_flush();   /* (HOS_OBJ_CACHE only: below) */
    return o;
}
/* (longshot) obj for the hottest calls, LockMutex and UnlockMutex: with HOS_MUTEX_GUEST_ID (on unless set off) the
   mutex's number in its guest struct (obj_by_word, below); =0, obj's own lookup */
static Obj *obj_by_word(uint64_t key, int kind, int mode);
static int mutex_guest_id(void);   /* (HOS_MUTEX_GUEST_ID: 0 off, 1 or 2; below, with the caches' switches) */
static Obj *obj_mutex(uint64_t key, int kind) {
    hos_vcore_checkpoint();   /* (as obj: before the lookup) */
    const int g = mutex_guest_id();
    Obj *o = g ? obj_by_word(key, kind, g) : obj_nockpt(key, kind);
    if (__atomic_load_n(&obj_cache_due, __ATOMIC_RELAXED)) obj_cache_flush();
    return o;
}
/* obj without the checkpoint, for lookups under a host lock: a checkpoint there can give the core up and wait for one
   while the lock is held, and a thread that holds a core can then block on that lock (wait_any's scan under mw_lock vs
   poke_multiwait: a stall until the 250 ms vcore escape) */
/* (longshot) HOS_OBJ_CACHE=<entries> (16384 when unset): the per-thread cache with that many entries (256 to 65536,
   rounded up to a power of two), made on the heap at the thread's first lookup, instead of the fixed 1024; and a log
   line every 10 s with its lookups and misses. The game's f_80364080 (under the graphics front end's record pass,
   0x806602e0) searches a table whose every slot has its own mutex, locking and unlocking each slot it passes: a search
   over more slots than the cache holds misses at every step, and obj_lookup was ~80 % of that function's time on the
   main thread and 2 % of the main thread's samples in the Market (RTX 3090, 5900X). Four ways a set (a set is one
   64-byte line), the oldest way replaced, and the set chosen by a mixing hash: the fixed cache's multiply-and-shift
   sends mutexes at a power-of-two stride (an array of slots) to few entries, and even 16384 entries of it missed 1,880
   of a 4,000-slot walk at a 0x80 stride every pass (tests/test_obj_cache_size.py). Unset, empty or not a number: 16384;
   HOS_OBJ_CACHE=0: the fixed cache, as before. A thread that ends leaves its cache (entries x 16 bytes); the log line
   counts the caches made. What obj_nockpt reaches runs under mw_lock in WaitAny's scan (tests/test_multiwait_wake.py:
   only calls that keep the core): the counting is the thread's own there, and the sums and the log line are made by
   obj() (obj_cache_flush), which no lock holder calls. HOS_OBJ_CACHE=sets: OBJ_CACHE_SETS, the set-associative cache
   (obj_lookup_sets), read with the size, once (no string compare on the lookup's path) */
#define OBJ_CACHE_SETS 1   /* (obj_cache_entries' value for HOS_OBJ_CACHE=sets: a size is 0 or 256 and up) */
static int obj_cache_entries(const char *v) {
    enum { OBJ_CACHE_DEFAULT = 16384 };   /* (unset: the size the Market's walk fits in, measured) */
    long n = 0;
    if (!v || !*v) return OBJ_CACHE_DEFAULT;
    if (v[0] == 's' && v[1] == 'e' && v[2] == 't' && v[3] == 's' && !v[4]) return OBJ_CACHE_SETS;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9') return OBJ_CACHE_DEFAULT;
        if (n < 1000000) n = n * 10 + (*p - '0');
    }
    if (n <= 0) return 0;
    int e = 256;
    while (e < n && e < 65536) e <<= 1;
    return e;
}
/* HOS_NO_OBJ_CACHE and HOS_OBJ_CACHE, read once, as one atomic word: -1 not read yet, OBJ_CACHE_OFF no cache, 0 the fixed
   cache, OBJ_CACHE_SETS, or a size. Two first lookups at once may both read them; both store the same value. A lookup
   reads the word inline, a load and a compare, as main read its two statics; the switches are read out of line, by the
   first lookup (tests/test_obj_cache_size.py: no lookup calls obj_cache_mode_read) */
#define OBJ_CACHE_OFF (-2)
static int obj_cache_mode = -1;
static __attribute__((noinline, cold)) int obj_cache_mode_first(void) {
    const int m = env_on("HOS_NO_OBJ_CACHE") ? OBJ_CACHE_OFF : obj_cache_entries(getenv("HOS_OBJ_CACHE"));
    __atomic_store_n(&obj_cache_mode, m, __ATOMIC_RELAXED);
    return m;
}
static inline int obj_cache_mode_read(void) {
    const int m = __atomic_load_n(&obj_cache_mode, __ATOMIC_RELAXED);
    return m != -1 ? m : obj_cache_mode_first();
}
/* HOS_MUTEX_GUEST_ID (obj_by_word; on by default, mode 2), read once through an atomic word, as obj_cache_mode: -1 not
   read yet, then 0 off, 1 or 2. Unset: 2; set to an off value of env_on's ("0", empty, false, off, no): 0, the off switch
   for bisecting (empty only where the variable reaches the game empty: Windows' _putenv and cmd's set remove it, unset); exactly "1": 1; anything else: 2. Two first lookups at once may both read it; both store the same value */
static int mutex_guest_id(void) {
    static int mode = -1;
    int m = __atomic_load_n(&mode, __ATOMIC_RELAXED);
    if (m == -1) {
        const char *v = getenv("HOS_MUTEX_GUEST_ID");
        m = !v ? 2 : !env_on("HOS_MUTEX_GUEST_ID") ? 0 : v[0] == '1' && !v[1] ? 1 : 2;
        __atomic_store_n(&mode, m, __ATOMIC_RELAXED);
    }
    return m;
}
/* (longshot) HOS_OBJ_CACHE=sets or HOS_MUTEX_GUEST_ID set on (1 or 2): objects numbered as the table makes them, kept in
   chunks of 1024 that are never freed (objects never are: spares), so a number always names an object's memory: that
   cache and the guest word keep numbers, not pointers. Past the numbered ones (4M objects), or if a chunk cannot be had,
   an object is made alone, with no number, and both leave it out. With neither (HOS_MUTEX_GUEST_ID set off, =0, and
   another cache), every object is made alone, as before (obj_new_locked is not called) */
#define OBJ_CHUNK_BITS 10
#define OBJ_CHUNKS 4096
static Obj *volatile obj_chunks[OBJ_CHUNKS];
static uint32_t obj_count;   /* (numbers given, under table_lock) */
static Obj *obj_of_id(uint32_t id) {
    Obj *k = id && id >> OBJ_CHUNK_BITS < OBJ_CHUNKS ? __atomic_load_n(&obj_chunks[id >> OBJ_CHUNK_BITS], __ATOMIC_ACQUIRE) : NULL;
    return k ? &k[id & ((1u << OBJ_CHUNK_BITS) - 1)] : NULL;
}
static Obj *obj_new_locked(void) {   /* (table_lock held) a zeroed object with its number, or one with none, or NULL */
    const uint32_t id = obj_count + 1;
    if (id >> OBJ_CHUNK_BITS >= OBJ_CHUNKS) return (Obj *)calloc(1, sizeof(Obj));
    Obj *k = obj_chunks[id >> OBJ_CHUNK_BITS];
    if (!k) {
        k = (Obj *)calloc((size_t)1 << OBJ_CHUNK_BITS, sizeof(Obj));
        if (!k) return (Obj *)calloc(1, sizeof(Obj));
        __atomic_store_n(&obj_chunks[id >> OBJ_CHUNK_BITS], k, __ATOMIC_RELEASE);
    }
    obj_count = id;
    Obj *o = &k[id & ((1u << OBJ_CHUNK_BITS) - 1)];
    o->id = id;
    return o;
}
/* (longshot, HOS_MUTEX_GUEST_ID: 2 unless set; 1, or 0 off) A mutex's host object found through the guest's own MutexType: its
   number kept in the struct's internal critical-section word (MUTEX_GUEST_WORD; nn::os's own mutex code is its only user,
   and the HLE functions stand in for all of it: Atmosphere's os::MutexType has state, is_recursive, lock_level,
   nest_count and owner_thread before it). obj_mutex's lookup (obj_by_word) takes the object the word names, with =1
   where a per-thread cache misses (obj_miss: obj_word names it while obj_mutex looks up), with =2 before the cache,
   while that is still the address's mutex (obj_is: its key and kind, one word), as a cache checks an entry; anything
   else there (the game's bytes, 0, a number out of range or not given yet, another object's) is never taken: the lookup
   as before, after which the word is written. That lookup (=1: every lookup, a cache hit's too; =2: one the word did not
   answer) then reads the word once more and writes the object's number where it differs; an object with no number
   leaves the word unread. The word is read and written with relaxed atomics: a word
   another guest thread changes meanwhile names either object, and each is checked. A mutex in the window's first MiB
   (a null or near-null pointer: never committed, mkw_glue.c commit_on_touch) is looked up as before and its bytes are
   never touched. =0 (or another off value): the guest struct is left alone, as before */
#define MUTEX_GUEST_WORD 0x18
#define MUTEX_GUEST_LOW 0x100000   /* (below it no guest page is committed: mkw_glue.c commit_on_touch) */
static _Thread_local const uint32_t *obj_word;
static Obj *obj_of_word(const uint32_t *w, uint64_t key, int kind) {   /* (w's object while it is still key's of that kind) */
    Obj *o = obj_of_id(__atomic_load_n(w, __ATOMIC_RELAXED));
    return o && obj_is(o, key, kind) ? o : NULL;
}
static Obj *obj_miss(uint64_t key, int kind) {   /* a per-thread cache's miss: the guest word (=1), then the table */
    const uint32_t *w = obj_word;
    Obj *o = w ? obj_of_word(w, key, kind) : NULL;
    return o ? o : obj_lookup(key, kind);
}
typedef struct { uint64_t key; Obj *o; } ObjCacheEntry;
static _Thread_local uint64_t obj_cache_tl_looks, obj_cache_tl_misses;
static _Thread_local int obj_cache_tl_made;   /* (1: made, not counted yet; 2: counted) */
static int obj_cache_size_logged;
static volatile LONG64 obj_cache_looks, obj_cache_misses, obj_cache_made, obj_cache_logged_ns;
static Obj *obj_lookup_cached(uint64_t key, int kind, int entries) {
    static _Thread_local ObjCacheEntry *cache;   /* (sets of four, each set 64-byte aligned) */
    static _Thread_local unsigned shift;
    if (!cache) {
        void *raw = calloc((size_t)entries + 4, sizeof *cache);
        if (!raw) return obj_miss(key, kind);
        cache = (ObjCacheEntry *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
        shift = 64;
        for (int e = entries / 4; e > 1; e >>= 1) shift--;
        obj_cache_tl_made = 1;
        __atomic_store_n(&obj_cache_size_logged, entries, __ATOMIC_RELAXED);
    }
    uint64_t h = key >> 3;   /* (murmur3's finalizer: every key bit reaches the set index) */
    h ^= h >> 33, h *= 0xff51afd7ed558ccdULL, h ^= h >> 33, h *= 0xc4ceb9fe1a85ec53ULL, h ^= h >> 33;
    ObjCacheEntry *set = &cache[(h >> shift) * 4];
    obj_cache_tl_looks++;
    for (int w = 0; w < 4; w++) {
        Obj *o = set[w].o;
        if (set[w].key == key && o && obj_is(o, key, kind))
            return o;   /* (a hit: no shared write) */
    }
    obj_cache_tl_misses++;
    Obj *o = obj_miss(key, kind);
    set[3] = set[2], set[2] = set[1], set[1] = set[0];   /* (the oldest goes) */
    set[0].key = key, set[0].o = o;
    if (obj_cache_tl_looks >= 65536 && !__atomic_load_n(&obj_cache_due, __ATOMIC_RELAXED))
        __atomic_store_n(&obj_cache_due, 1, __ATOMIC_RELAXED);
    return o;
}
/* (obj(), HOS_OBJ_CACHE: this thread's counts added up; the log line once 10 s have passed since the last) */
static void obj_cache_flush(void) {
    __atomic_store_n(&obj_cache_due, 0, __ATOMIC_RELAXED);
    if (obj_cache_tl_made == 1) obj_cache_tl_made = 2, InterlockedIncrement64(&obj_cache_made);
    InterlockedAdd64(&obj_cache_looks, (LONG64)obj_cache_tl_looks), InterlockedAdd64(&obj_cache_misses, (LONG64)obj_cache_tl_misses);
    obj_cache_tl_looks = obj_cache_tl_misses = 0;
    const int64_t now = hos_now_ns(), last = obj_cache_logged_ns;
    if (now - last > 10000000000ll && InterlockedCompareExchange64(&obj_cache_logged_ns, now, last) == last) {
        const int64_t l = InterlockedExchange64(&obj_cache_looks, 0), m = InterlockedExchange64(&obj_cache_misses, 0);
        hos_log("sync: object cache (HOS_OBJ_CACHE=%d a thread, %lld made): %lld lookups, %lld missed (%.2f %%); the objects' "
                "table %llu slots, %llu objects live at its last resize (%llu grown, %llu compacted); "
                "last compaction at %.3f s: %.3f ms, exclusive lock held %.3f ms (max %.3f / %.3f ms)",
                __atomic_load_n(&obj_cache_size_logged, __ATOMIC_RELAXED), (long long)obj_cache_made, (long long)l,
                (long long)m, l ? 100.0 * m / l : 0.0, (unsigned long long)__atomic_load_n(&table_log_cap, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&table_log_live, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&table_log_grown, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&table_log_compacted, __ATOMIC_RELAXED),
                (double)__atomic_load_n(&table_log_compact_at, __ATOMIC_RELAXED) / 1e9,
                (double)__atomic_load_n(&table_log_compact_ns, __ATOMIC_RELAXED) / 1e6,
                (double)__atomic_load_n(&table_log_hold_ns, __ATOMIC_RELAXED) / 1e6,
                (double)__atomic_load_n(&table_log_max_compact_ns, __ATOMIC_RELAXED) / 1e6,
                (double)__atomic_load_n(&table_log_max_hold_ns, __ATOMIC_RELAXED) / 1e6);
    }
}
/* (longshot) HOS_OBJ_CACHE=sets (experiment): the per-thread cache as 2048 sets of 8 ways, a set one 64-byte line (8 tags,
   then the 8 objects' numbers), 128 KB a thread made at its first lookup (in place of the default sized cache's 256 KB)
   and freed as the thread ends; an address in either of two sets (two hashes), which makes a full set rarer, though
   both of an address's sets can fill while others are empty. A miss replaces a way of the address's tag whose object is
   no longer its (stale), else an empty way (the first set first), else the next of the two sets' 16 ways in turn (a
   per-thread counter). 16384 entries, as many as HOS_OBJ_CACHE's default, in another shape, to compare the two. An entry
   is a hint: its object is taken while it is still that address's of that kind (obj_is), as with the sized cache.
   Counted in the same log line */
#define OBJ_SET_BITS 11
typedef struct { uint32_t tag[8], id[8]; } ObjSet;
/* A thread's sets are the thread's: the pointer a thread-local, and the allocation freed (from its base) as that thread
   ends, whatever fiber it runs then. Windows: the image's TLS callback (DLL_THREAD_DETACH), which the loader runs on the
   ending thread with its thread-locals still there, ExitThread too. Not a fiber's slot (FLS): a guest fiber is a Win32
   fiber that may run on several threads in turn and that the game may delete while the thread that ran it runs on
   (hos_thread.c, fibers), and its slot's callback would free the cache under that thread
   (tests/test_obj_cache_size.py, fiber). Elsewhere a pthread key's destructor (the POSIX layer's ExitThread is
   pthread_exit), the key made once. A lookup after it on that thread (another exit callback) goes without */
static _Thread_local ObjSet *obj_sets;   /* (64-byte aligned, in obj_sets_raw) */
static _Thread_local void *obj_sets_raw;
static _Thread_local unsigned obj_sets_victim;
static _Thread_local int obj_sets_failed;   /* (no cache for this thread: not asked again on every lookup) */
static void obj_sets_end(void *raw) {
    free(raw);
    obj_sets = NULL, obj_sets_raw = NULL, obj_sets_failed = 1;
}
#ifdef _WIN32
static void NTAPI obj_sets_thread_end(void *image, DWORD why, void *unused) {
    (void)image, (void)unused;
    if (why == DLL_THREAD_DETACH && obj_sets_raw) obj_sets_end(obj_sets_raw);
}
/* (the C runtime's TLS directory runs the callbacks from .CRT$XLA to .CRT$XLZ; used: the linker keeps it) */
__attribute__((section(".CRT$XLF"), used)) static PIMAGE_TLS_CALLBACK obj_sets_tls_end = obj_sets_thread_end;
static int obj_sets_own(void *raw) { (void)raw; return 1; }   /* 1: raw is freed as this thread ends */
#else
static pthread_key_t obj_sets_key;
static int obj_sets_key_made;
static pthread_once_t obj_sets_once = PTHREAD_ONCE_INIT;
static void obj_sets_key_make(void) { obj_sets_key_made = !pthread_key_create(&obj_sets_key, obj_sets_end); }
static int obj_sets_own(void *raw) {
    return !pthread_once(&obj_sets_once, obj_sets_key_make) && obj_sets_key_made && !pthread_setspecific(obj_sets_key, raw);
}
#endif
static unsigned obj_set_ways(const ObjSet *s, uint32_t tag) {   /* (way i: bit i) */
    unsigned m = 0;
    for (int i = 0; i < 8; i++) m |= (unsigned)(s->tag[i] == tag) << i;
    return m;
}
static Obj *obj_set_find(const ObjSet *s, uint32_t tag, uint64_t key, int kind, unsigned *stale) {
    for (unsigned m = obj_set_ways(s, tag); m; m &= m - 1) {
        const unsigned i = (unsigned)__builtin_ctz(m);
        Obj *o = obj_of_id(s->id[i]);
        if (o && obj_is(o, key, kind))
            return o;
        *stale = i;
    }
    return NULL;
}
static Obj *obj_lookup_sets(uint64_t key, int kind) {
    ObjSet *sets = obj_sets;
    if (!sets) {
        if (obj_sets_failed) return obj_miss(key, kind);
        void *raw = calloc(((size_t)1 << OBJ_SET_BITS) * sizeof(ObjSet) + 63, 1);   /* (freed as the thread ends) */
        if (!raw || !obj_sets_own(raw)) {
            free(raw);
            obj_sets_failed = 1;
            return obj_miss(key, kind);
        }
        obj_sets_raw = raw;
        obj_sets = sets = (ObjSet *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
        obj_cache_tl_made = 1;
        __atomic_store_n(&obj_cache_size_logged, 8 << OBJ_SET_BITS, __ATOMIC_RELAXED);
    }
    const uint64_t h = key * 0x9E3779B97F4A7C15ULL;
    const uint32_t tag = (uint32_t)h | 1;   /* (0: an empty way) */
    ObjSet *s1 = &sets[h >> (64 - OBJ_SET_BITS)], *s2 = &sets[(key * 0xC2B2AE3D27D4EB4FULL) >> (64 - OBJ_SET_BITS)];
    unsigned st1 = 8, st2 = 8;
    obj_cache_tl_looks++;
    Obj *o = obj_set_find(s1, tag, key, kind, &st1);
    if (!o) o = obj_set_find(s2, tag, key, kind, &st2);
    if (o) return o;   /* (a hit: no shared write) */
    obj_cache_tl_misses++;
    o = obj_miss(key, kind);
    if (o->id) {
        ObjSet *s = st1 < 8 ? s1 : s2;
        unsigned way = st1 < 8 ? st1 : st2;
        if (way == 8) {
            const unsigned e1 = obj_set_ways(s1, 0), e2 = e1 ? 0 : obj_set_ways(s2, 0);
            if (e1 | e2) s = e1 ? s1 : s2, way = (unsigned)__builtin_ctz(e1 ? e1 : e2);
            else s = obj_sets_victim & 8 ? s2 : s1, way = obj_sets_victim++ & 7;
        }
        s->tag[way] = tag, s->id[way] = o->id;
    }
    if (obj_cache_tl_looks >= 65536 && !__atomic_load_n(&obj_cache_due, __ATOMIC_RELAXED))
        __atomic_store_n(&obj_cache_due, 1, __ATOMIC_RELAXED);
    return o;
}
static Obj *obj_nockpt(uint64_t key, int kind) {
    /* (longshot: 128 still missed: obj_lookup was the busiest leaf in dense Kokiri, 3.2% of all samples, 4.3% of the instants when one
       thread alone ran; each actor has its own mutexes) */
    static _Thread_local struct { uint64_t key; Obj *o; } cache[1024];
    const int mode = obj_cache_mode_read();
    if (mode > OBJ_CACHE_SETS) return obj_lookup_cached(key, kind, mode);   /* (a size, the default; then the fixed cache, as main) */
    if (!mode) {
        const unsigned i = (unsigned)((key * 0x9E3779B97F4A7C15ULL) >> 54);
        Obj *o = cache[i].o;
        if (cache[i].key == key && o && obj_is(o, key, kind))
            return o;
        o = obj_miss(key, kind);
        cache[i].key = key, cache[i].o = o;
        return o;
    }
    if (mode == OBJ_CACHE_SETS) return obj_lookup_sets(key, kind);
    return obj_miss(key, kind);
}

static Obj *obj_lookup(uint64_t key, int kind) {
    static int locked_read = -1;   /* (HOS_SYNC_TABLE_LOCK, read once through an atomic: as obj_cache_mode) */
    int locked_reads = __atomic_load_n(&locked_read, __ATOMIC_RELAXED);
    if (locked_reads < 0) locked_reads = env_on("HOS_SYNC_TABLE_LOCK"), __atomic_store_n(&locked_read, locked_reads, __ATOMIC_RELAXED);
    Obj *o;
    if (!locked_reads) {
        if ((o = find_unlocked(key, kind))) return o;
    } else {
        AcquireSRWLockShared(&table_lock);
        o = find_locked(key);
        ReleaseSRWLockShared(&table_lock);
        if (o && o->kind == kind) return o;
    }
    AcquireSRWLockExclusive(&table_lock);
    const int64_t hold_start = hos_now_ns();
    int64_t compact_ns = -1;
    o = find_locked(key);
    if (o && o->kind != kind) { obj_kind_set(o, 0); o = NULL; }   /* memory reused for another kind of object */
    if (!o && (o = find_dead_locked(key))) {
        /* the same address initialized again (an object on a stack, every frame): its own tombstone, as new (the
           lock and condition variable stay as they are: nothing holds them now) */
        free(o->q);
        free(o->links);
        /* (the life first: a condition variable's waiter that comes in after the clear is of the new life, and counted
           in it; one that came in before it is of the old one, its count cleared. Writers hold table_lock. Its identity
           word stays a tombstone's, 0, until its kind is set: see obj_is) */
        __atomic_store_n(&o->life, o->life + 1, __ATOMIC_SEQ_CST);
        memset(&o->owner, 0, sizeof *o - offsetof(Obj, owner));
        obj_kind_set(o, kind);
    }
    if (!o) {
        if ((o = spares)) {   /* (a tombstone: its old address's caches see 0, then the new identity: see spares, obj_is) */
            spares = o->spare;
            __atomic_store_n(&o->life, o->life + 1, __ATOMIC_SEQ_CST);   /* (as above) */
            memset(&o->owner, 0, sizeof *o - offsetof(Obj, owner));
            obj_kind_set(o, 0);
        } else {   /* (numbered for HOS_OBJ_CACHE=sets or HOS_MUTEX_GUEST_ID set on. The cache's mode is read before any
                      lookup reaches here; HOS_MUTEX_GUEST_ID may be read here first, once, a getenv under table_lock,
                      and before the cache's mode, so that with the sets cache too the first object made reads it) */
            const int numbered = mutex_guest_id() || obj_cache_mode_read() == OBJ_CACHE_SETS;
            o = numbered ? obj_new_locked() : (Obj *)calloc(1, sizeof *o);
            if (!o) hos_fatal(NULL, "os: no memory for a sync object at %#llx", (unsigned long long)key);
        }
        InitializeSRWLock(&o->lk);
        InitializeConditionVariable(&o->cv);
        __atomic_store_n(&o->key, key, __ATOMIC_RELAXED);
        obj_kind_set(o, kind);
        insert_locked(o, &compact_ns);
    }
    if (compact_ns >= 0) {
        const int64_t end = hos_now_ns();
        __atomic_store_n(&table_log_compact_ns, compact_ns, __ATOMIC_RELAXED);
        __atomic_store_n(&table_log_hold_ns, end - hold_start, __ATOMIC_RELAXED);
        __atomic_store_n(&table_log_compact_at, end, __ATOMIC_RELAXED);
        if (compact_ns > __atomic_load_n(&table_log_max_compact_ns, __ATOMIC_RELAXED))
            __atomic_store_n(&table_log_max_compact_ns, compact_ns, __ATOMIC_RELAXED);
        if (end - hold_start > __atomic_load_n(&table_log_max_hold_ns, __ATOMIC_RELAXED))
            __atomic_store_n(&table_log_max_hold_ns, end - hold_start, __ATOMIC_RELAXED);
    }
    ReleaseSRWLockExclusive(&table_lock);
    return o;
}
/* (HOS_MUTEX_GUEST_ID, obj_mutex) the lookup with the mutex's guest word: mode 2, the object the word names before the
   per-thread cache; mode 1, the word where the cache misses (obj_miss). The word is then the object's number, written only
   when it was not (an object past the numbered ones has none and leaves it). The struct is checked from its address to
   the end of the word, as one guest range, so an address near 2^64 never wraps round to the window's first bytes. A word
   outside the guest window, or not on a 4-byte boundary (no atomic access), or a mutex below MUTEX_GUEST_LOW (a null
   pointer's page, never committed: a read there would fault where main touched no guest byte): the lookup alone */
static __attribute__((noinline)) Obj *obj_by_word(uint64_t key, int kind, int mode) {
    const int off = key < MUTEX_GUEST_LOW || (key + MUTEX_GUEST_WORD) & 3;
    char *m = off ? NULL : (char *)hos_guest_range(key, MUTEX_GUEST_WORD + 4);
    uint32_t *w = m ? (uint32_t *)(m + MUTEX_GUEST_WORD) : NULL;
    if (!w) return obj_nockpt(key, kind);
    Obj *o = mode == 2 ? obj_of_word(w, key, kind) : NULL;
    if (o) return o;
    if (mode == 1) obj_word = w;
    o = obj_nockpt(key, kind);
    obj_word = NULL;
    if (o->id && __atomic_load_n(w, __ATOMIC_RELAXED) != o->id) {
        __atomic_store_n(w, o->id, __ATOMIC_RELAXED);
        HOS_WRITTEN(w, 4);
    }
    return o;
}

static Obj *fresh(uint64_t key, int kind) {
    AcquireSRWLockExclusive(&table_lock);
    Obj *o = find_locked(key);
    if (o) obj_kind_set(o, 0);   /* re-initialized: forget the old one */
    ReleaseSRWLockExclusive(&table_lock);
    return obj(key, kind);
}

static void drop(uint64_t key) {
    AcquireSRWLockExclusive(&table_lock);
    Obj *o = find_locked(key);
    if (o) obj_kind_set(o, 0);   /* tombstone (see bury_locked) */
    ReleaseSRWLockExclusive(&table_lock);
}

/* Wait on o->cv until `deadline` (ns, 0 = forever). Returns 0 on timeout. */
static int wait_until(Obj *o, int64_t deadline) {
    if (!deadline) return hos_cv_sleep(&o->cv, &o->lk, INFINITE), 1;
    int64_t left = deadline - hos_now_ns();
    if (left <= 0) return 0;
    /* (in steps of at most ~49 days: 0xFFFFFFFF ms is INFINITE; callers wait again until the deadline) */
    const uint64_t ms = ((uint64_t)left + 999999) / 1000000;
    hos_cv_sleep(&o->cv, &o->lk, ms >= INFINITE ? INFINITE - 1 : (DWORD)ms);
    return 1;
}

/* ---- multi-wait wake-ups: any event change pokes waiting WaitAny calls --------------------------------- */
static SRWLOCK mw_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE mw_cv = CONDITION_VARIABLE_INIT;
static volatile LONG mw_waiting;
/* The guest addresses linked holders watch (events, timers, semaphores, queues), each with how many holders watch it.
   Kept by address under mw_lock, not on the Obj: objects are re-initialized and their memory reused by address (fresh,
   the tombstone path in obj_lookup) while holders still link them, and Link/Unlink never look the target up. */
typedef struct { uint64_t key; int n; } MwWatched;
static MwWatched *mw_watched;
static int mw_nwatched, mw_capwatched;
static int mw_watch_incomplete;   /* failed registration: keep old global wakes for this process */
/* A negative lookup without taking every event producer through mw_lock.
   The exact table still resolves collisions. Only its writer updates the
   counters, once per distinct key, under mw_lock. */
static unsigned mw_watch_buckets[256];
static unsigned mw_watch_bucket(uint64_t key) {
    return (unsigned)((key * 0x9E3779B97F4A7C15ULL) >> 56);
}
static int mw_watched_at_locked(uint64_t key) {
    for (int i = 0; i < mw_nwatched; i++)
        if (mw_watched[i].key == key) return i;
    return -1;
}
static void mw_watch_add_locked(uint64_t key) {
    const int i = mw_watched_at_locked(key);
    if (i >= 0) { mw_watched[i].n++; return; }
    if (mw_nwatched == mw_capwatched) {
        MwWatched *w = (MwWatched *)realloc(mw_watched, (mw_capwatched ? mw_capwatched * 2 : 16) * sizeof *w);
        if (!w) { __atomic_store_n(&mw_watch_incomplete, 1, __ATOMIC_SEQ_CST); return; }
        mw_watched = w;
        mw_capwatched = mw_capwatched ? mw_capwatched * 2 : 16;
    }
    mw_watched[mw_nwatched].key = key, mw_watched[mw_nwatched].n = 1;
    mw_nwatched++;
    __atomic_add_fetch(&mw_watch_buckets[mw_watch_bucket(key)], 1, __ATOMIC_SEQ_CST);
}
static void mw_watch_remove_locked(uint64_t key) {
    const int i = mw_watched_at_locked(key);
    if (i >= 0 && --mw_watched[i].n <= 0) {
        mw_watched[i] = mw_watched[--mw_nwatched];
        __atomic_sub_fetch(&mw_watch_buckets[mw_watch_bucket(key)], 1, __ATOMIC_SEQ_CST);
    }
}
/* o: the object that changed. Only an object some holder links into a multi-wait can make a WaitAny ready, so the
   others no longer wake every WaitAny: each event, semaphore or queue change anywhere woke them all, and the game's three
   nn.npln threads (offline: their own events never set) woke ~8,500 times a second each to sleep again, 57% of the game's
   context switches. The check is under mw_lock, as Link and WaitAny's scan are: a link before it is seen here, one after
   it is followed by a scan that sees the stored state. HOS_MW_WAKE=all: every change, as before */
static void poke_multiwait(Obj *o) {
    static _Thread_local int all = -1;
    if (all < 0) all = getenv("HOS_MW_WAKE") && !strcmp(getenv("HOS_MW_WAKE"), "all");
    if (!__atomic_load_n(&mw_waiting, __ATOMIC_SEQ_CST)) return;
    if (!all && o && !__atomic_load_n(&mw_watch_incomplete, __ATOMIC_SEQ_CST) &&
        !__atomic_load_n(&mw_watch_buckets[mw_watch_bucket(o->key)], __ATOMIC_SEQ_CST)) return;
    AcquireSRWLockExclusive(&mw_lock);
    const int wake = all || __atomic_load_n(&mw_watch_incomplete, __ATOMIC_RELAXED) || !o || mw_watched_at_locked(o->key) >= 0;
    ReleaseSRWLockExclusive(&mw_lock);
    if (wake) WakeAllConditionVariable(&mw_cv);
}

#if (defined(__x86_64__) || defined(_M_X64)) && !defined(__EMSCRIPTEN__)
#include <emmintrin.h>
/* HOS_SPIN_ALWAYS (gpu/vk/switches.def), read at the first spin: spin_adaptive is -1 until then. Threads spinning for
   the first time at once: one reads it under spin_adaptive_lock, the others wait there for its value; after that, one
   atomic load per spin */
static int spin_adaptive = -1;
static SRWLOCK spin_adaptive_lock = SRWLOCK_INIT;
static int spin_begin(Obj *o, int *misses) {
    if (hos_spin_ns() <= 0) return 0;
    int adaptive = __atomic_load_n(&spin_adaptive, __ATOMIC_RELAXED);
    if (adaptive < 0) {
#ifdef HOS_TEST_SPIN_LOCK_TIME
        const int64_t lock_start = hos_now_ns();
#endif
        AcquireSRWLockExclusive(&spin_adaptive_lock);
#ifdef HOS_TEST_SPIN_LOCK_TIME
        const int64_t lock_wait = hos_now_ns() - lock_start;
#endif
        adaptive = __atomic_load_n(&spin_adaptive, __ATOMIC_RELAXED);
        if (adaptive < 0) {
            adaptive = !env_on("HOS_SPIN_ALWAYS");
            __atomic_store_n(&spin_adaptive, adaptive, __ATOMIC_RELAXED);
        }
        ReleaseSRWLockExclusive(&spin_adaptive_lock);
#ifdef HOS_TEST_SPIN_LOCK_TIME
        /* Test builds only: one line per cold acquisition, outside the lock and before this thread spins. */
        hos_log("spin: cold lock wait %lld ns", (long long)lock_wait);
#endif
    }
    *misses = __atomic_load_n(&o->spin_misses, __ATOMIC_RELAXED);
    return !(adaptive && *misses >= 4 && (__atomic_add_fetch(&o->spin_waits, 1, __ATOMIC_RELAXED) & 31));
}
static void spin_end(Obj *o, int misses, int ok) {
    if (ok) __atomic_store_n(&o->spin_misses, 0, __ATOMIC_RELAXED);
    else if (misses < 4) __atomic_store_n(&o->spin_misses, misses + 1, __ATOMIC_RELAXED);
}
static void spin_until_set(Obj *o, volatile int *flag) {
    int misses;
    if (__atomic_load_n(flag, __ATOMIC_RELAXED) > 0 || !spin_begin(o, &misses)) return;
    const int64_t end = hos_now_ns() + hos_spin_ns();
    for (;;) {
        for (int i = 0; i < 16; i++) {
            if (__atomic_load_n(flag, __ATOMIC_RELAXED) > 0) {
                spin_end(o, misses, 1);
                return;
            }
            _mm_pause();
        }
        if (hos_now_ns() >= end) {
            spin_end(o, misses, 0);
            return;
        }
    }
}
static void spin_until_free(Obj *o) {
    int misses;
    if (!__atomic_load_n(&o->owner, __ATOMIC_RELAXED) || !spin_begin(o, &misses)) return;
    const int64_t end = hos_now_ns() + hos_spin_ns();
    for (;;) {
        for (int i = 0; i < 16; i++) {
            if (!__atomic_load_n(&o->owner, __ATOMIC_RELAXED)) {
                spin_end(o, misses, 1);
                return;
            }
            _mm_pause();
        }
        if (hos_now_ns() >= end) {
            spin_end(o, misses, 0);
            return;
        }
    }
}
#else
static void spin_until_set(Obj *o, volatile int *flag) { (void)o; (void)flag; }
static void spin_until_free(Obj *o) { (void)o; }
#endif

/* ---- mutex ----------------------------------------------------------------------------------------------- */
/* Mutexes: the owner is taken with one compare-and-swap and given back with one exchange; the SRW lock and condition
   variable are only for threads that must sleep (mwait counts them, and unlock wakes only then). The engine locks
   mutexes all the time (its job queues lock one per item); an uncontended lock and unlock were two SRW lock pairs and
   a wake. No wake-up is lost: a sleeper raises mwait, then tries the CAS, under m->lk; an unlocker exchanges the owner,
   then reads mwait (both sequentially consistent): either it sees the sleeper and takes m->lk (held until the sleeper
   sleeps) to wake it, or the sleeper's CAS sees the mutex free. */
/* (EvilOOT, 11-07) Horizon hands a mutex to its waiters: a condition variable's signal makes the woken thread one of
   the mutex's waiters in the kernel, and the unlock gives the mutex to it. Here any thread could take it first: the
   movie player's thread signalled its decoder to stop, unlocked, locked again before the decoder had the mutex, and
   joined it holding the mutex: a freeze after Load about one start in four. A signal now reserves the mutex for the
   thread it wakes (reserved): others cannot take it until that thread has. */
static int mutex_take(Obj *m, HosThread *self) {
    if (__atomic_load_n(&m->reserved, __ATOMIC_SEQ_CST) > 0) return 0;   /* (owed to a woken waiter) */
    HosThread *none = NULL;
    return __atomic_compare_exchange_n(&m->owner, &none, self, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
}
static int mutex_take_owed(Obj *m, HosThread *self) {   /* (the woken waiter the mutex is reserved for) */
    HosThread *none = NULL;
    if (!__atomic_compare_exchange_n(&m->owner, &none, self, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) return 0;
    __atomic_sub_fetch(&m->reserved, 1, __ATOMIC_SEQ_CST);
    return 1;
}
static void mutex_give(Obj *m) {   /* (the owner's count already 0) */
    __atomic_exchange_n(&m->owner, (HosThread *)NULL, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&m->mwait, __ATOMIC_SEQ_CST)) {
#ifdef TRACY_ENABLE
        HT_ZONE(tz, "mutex unlock: wake");
        HT_GUEST_TEXT(tz, m->key);
#endif
        HOS_CHAIN(HOS_CHAIN_SIGNAL, m->key);
        AcquireSRWLockExclusive(&m->lk);
        ReleaseSRWLockExclusive(&m->lk);
        /* (all of them while one is owed it: woken alone, another sleeper would fail its take and sleep again) */
        if (__atomic_load_n(&m->reserved, __ATOMIC_SEQ_CST) > 0) WakeAllConditionVariable(&m->cv);
        else WakeConditionVariable(&m->cv);
    }
}
static void mutex_lock(Obj *m, uint64_t guest, Ctx *c);
/* the lock at the end of a condition variable wait: owed = the signal that woke it reserved the mutex for it */
static void mutex_lock_owed(Obj *m, uint64_t guest, int owed) {
    if (!owed) { mutex_lock(m, guest, NULL); return; }
    HosThread *self = hos_self();
    if (mutex_take_owed(m, self)) { m->count = 1; return; }
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "mutex wait (after a cv)");
    HT_GUEST_TEXT(tz, m->key);
#endif
    HOS_CHAIN(HOS_CHAIN_WAIT, m->key);
    AcquireSRWLockExclusive(&m->lk);
    __atomic_add_fetch(&m->mwait, 1, __ATOMIC_SEQ_CST);
    while (!mutex_take_owed(m, self)) hos_cv_sleep(&m->cv, &m->lk, 2000);
    __atomic_sub_fetch(&m->mwait, 1, __ATOMIC_SEQ_CST);
    ReleaseSRWLockExclusive(&m->lk);
    HOS_CHAIN(HOS_CHAIN_WOKE, m->key);
    m->count = 1;
}
static int handoff_on(void) {   /* HOS_NO_HANDOFF=1: the old way (any thread may take a mutex a signal's waiter is owed) */
    static int v = -1;
    if (v < 0) v = env_on("HOS_NO_HANDOFF") ? 0 : 1;
    return v;
}
/* a waiter in: (cv->lk held) */
/* a waiter counted in for SignalConditionVariable's check, before it takes cv->lk: a signal that reads 0 then came
   before this waiter started to wait. Counted after cv->lk instead, a signal made without the guest mutex could read 0
   while the waiter held cv->lk between its generation read and cv_enter, and return without the wake the old Signal
   (which waited for cv->lk) gave it. cv_leave counts it out. */
static void cv_count_in(Obj *cv) {
    __atomic_add_fetch(&cv->cv_waiting, 1, __ATOMIC_SEQ_CST);
}
static void cv_enter(Obj *cv, Obj *m) {
    if (cv->cv_in && cv->cv_mutex != m) cv->cv_mixed = 1;
    if (!cv->cv_in) cv->cv_mixed = 0;
    cv->cv_mutex = m;
    cv->cv_in++;
}
/* a waiter out (cv->lk held), gen the generation it came in at: whether a signal reserved its mutex m for it.
   A reservation belongs to the waiters that were in when it was made (its generation or later: gen moves right after
   cv_reserve, under the same lock). A waiter that came in after it, as one that broadcasts and then waits with a zero
   timeout while still holding the mutex, never takes it: it was not woken by that signal, and taking it would let it
   relock ahead of the waiter the mutex is owed to. Of the reservations it may take, the oldest: a waiter that came
   in later can take only newer ones, so each reservation is left to a waiter that can still take it. Every
   reservation has one: each signal wakes a waiter that was in when it was made (Signal wakes under cv->lk, Broadcast
   wakes all), and that waiter comes out. A waiter still in from before the condition variable was made again (life,
   the one it came in at: a misuse) was counted in the counts obj_lookup cleared, so it does not count itself out of
   the new ones, and no reservation is made for it (cv_in counts the new waiters only): it takes none, and taking one
   would let it relock ahead of a new waiter a signal did wake. The wake it came out at may have been the one a signal
   made for a new waiter, though, which then sleeps on while its mutex stays reserved, refused to every other locker:
   so it wakes them all while a reservation is owed (the new waiters a signal moved past come out and take theirs, the
   others sleep again; one wake could reach a waiter that came in after the signal, which sleeps again with it).
   A reservation made on another mutex is given back: never left owed to nobody (all the waiters a reservation is made
   for wait with one mutex: cv_mixed) */
static int cv_same_life(Obj *cv, unsigned life) { return __atomic_load_n(&cv->life, __ATOMIC_RELAXED) == life; }
static int cv_leave(Obj *cv, Obj *m, uint64_t gen, unsigned life) {
    if (!cv_same_life(cv, life)) {   /* (an earlier life's waiter) */
        if (cv->cv_owed) WakeAllConditionVariable(&cv->cv);
        return 0;
    }
    cv->cv_in--;
    __atomic_sub_fetch(&cv->cv_waiting, 1, __ATOMIC_SEQ_CST);   /* (counted in by cv_count_in) */
    int k = -1;
    for (int i = 0; i < cv->cv_owed; i++)
        if (cv->cv_owed_gen[i] >= gen && (k < 0 || cv->cv_owed_gen[i] < cv->cv_owed_gen[k])) k = i;
    if (k < 0) return 0;
    Obj *r = cv->cv_owed_mutex[k];
    cv->cv_owed--;
    cv->cv_owed_mutex[k] = cv->cv_owed_mutex[cv->cv_owed];
    cv->cv_owed_gen[k] = cv->cv_owed_gen[cv->cv_owed];
    if (r == m) return 1;
    __atomic_sub_fetch(&r->reserved, 1, __ATOMIC_SEQ_CST);
    return 0;
}
/* a signal (cv->lk held, before it moves gen): the mutex reserved for a waiter it wakes. At most one per waiter in:
   every waiter in came in at this generation or before, so each reservation has a waiter that may take it */
static void cv_reserve(Obj *cv) {
    if (!handoff_on() || cv->cv_mixed || !cv->cv_mutex || cv->cv_in <= cv->cv_owed || cv->cv_owed >= 8) return;
    cv->cv_owed_gen[cv->cv_owed] = cv->gen;
    cv->cv_owed_mutex[cv->cv_owed++] = cv->cv_mutex;
    __atomic_add_fetch(&cv->cv_mutex->reserved, 1, __ATOMIC_SEQ_CST);
}
static void mutex_lock(Obj *m, uint64_t guest, Ctx *c) {
    HosThread *self = hos_self();
    if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) == self) { m->count++; return; }
    if (mutex_take(m, self)) { m->count = 1; return; }
    spin_until_free(m);
    if (mutex_take(m, self)) { m->count = 1; return; }
    /* HOS_MUTEX_TRACE=<ms> (diagnostic): waits longer than that are logged with the thread that held the mutex. A
       number of ms from 1 to 2147483647, anything else off; read at the first wait that gets here, through an atomic
       (two first waits may both read it and store the same value), and kept in trace_ms for the whole wait */
    static int trace_read = -1;
    int trace_ms = __atomic_load_n(&trace_read, __ATOMIC_RELAXED);
    if (trace_ms < 0) {
        const char *e = getenv("HOS_MUTEX_TRACE");
        char *end = NULL;
        const long long v = e ? strtoll(e, &end, 10) : 0;
        trace_ms = e && end != e && !*end && v > 0 && v <= INT32_MAX ? (int)v : 0;
        __atomic_store_n(&trace_read, trace_ms, __ATOMIC_RELAXED);
    }
    const int64_t t0 = trace_ms && __atomic_load_n(&m->owner, __ATOMIC_RELAXED) ? hos_now_ns() : 0;
    const int chain = hos_chain_on;
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "mutex wait");
    const int name_holder = 1;
#else
    const int name_holder = t0 != 0;
#endif
    if (chain) hos_chain_note(HOS_CHAIN_WAIT, m->key, c ? c->x[30] : 0);
    AcquireSRWLockExclusive(&m->lk);
    __atomic_add_fetch(&m->mwait, 1, __ATOMIC_SEQ_CST);
    /* The holder's name, copied now: with this wait counted in mwait and m->lk held, the holder's unlock (mutex_give)
       waits for m->lk, so it cannot unlock, end and be freed while it is read; after the wait it may have. The owner
       load is seq_cst: with the mwait increment above it pairs with mutex_give's owner exchange and mwait load (each
       side stores, then loads what the other stored), which C11 orders only when all four are seq_cst. The same holds
       for the 10 s log below, which reads it with m->lk held again. The name copy also synchronizes with renaming */
    char held_by[48] = "nobody";
    if (name_holder) {
        HosThread *h = __atomic_load_n(&m->owner, __ATOMIC_SEQ_CST);
        if (h) hos_thread_name_copy(h, held_by, sizeof held_by);
    }
#ifdef TRACY_ENABLE
    HT_ZONE_TEXTF(tz, "%#llx, lr %#llx, held by %s", (unsigned long long)m->key, (unsigned long long)(c ? c->x[30] : 0),
                  held_by);
#endif
    {   /* (EvilOOT, 11-07: a wait of over 10 s says who holds the mutex, once per wait: the freeze after Load. Not its
           count: the owner changes that without m->lk) */
        int64_t told_at = hos_now_ns() + 10000000000ll;
        while (!mutex_take(m, self)) {
            hos_cv_sleep(&m->cv, &m->lk, 2000);
            if (told_at && hos_now_ns() > told_at) {
                HosThread *h = __atomic_load_n(&m->owner, __ATOMIC_SEQ_CST);
                char holder[48] = "nobody", waiter[48];
                if (h) hos_thread_name_copy(h, holder, sizeof holder);
                hos_thread_name_copy(self, waiter, sizeof waiter);
                hos_log("mutex %#llx (obj %p): %s waiting 10 s; held by %s (%d waiting)", (unsigned long long)guest, (void *)m,
                        waiter, holder, (int)__atomic_load_n(&m->mwait, __ATOMIC_RELAXED));
                told_at = 0;
            }
        }
    }
    __atomic_sub_fetch(&m->mwait, 1, __ATOMIC_SEQ_CST);
    ReleaseSRWLockExclusive(&m->lk);
    if (chain) hos_chain_note(HOS_CHAIN_WOKE, m->key, c ? c->x[30] : 0);
    m->count = 1;
    if (t0) {
        const int64_t waited = hos_now_ns() - t0;
        static volatile LONG logged;
        if (waited > (int64_t)trace_ms * 1000000 && InterlockedIncrement(&logged) <= 60)
            hos_log("mutex %#llx: waited %.1f ms (lr %#llx); held by %s", (unsigned long long)guest, waited / 1e6,
                    (unsigned long long)(c ? c->x[30] : 0), held_by);
    }
}

static int mutex_unlock(Obj *m) {   /* returns the count it had */
    if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) != hos_self()) return m->count;
    const int had = m->count;
    if (--m->count == 0) mutex_give(m);
    return had;
}
/* a condition variable's wait: the mutex given back whatever its count; the count it had */
static int mutex_release_all(Obj *m) {
    const int count = m->count;
    m->count = 0;
    mutex_give(m);
    return count;
}

/* (EvilOOT, 11-07) HOS_MUTEX_WATCH=<guest address>: every operation on that mutex, and the signals of the condition
   variables waited on with it, logged with the thread and the caller (lr). The freeze after Load: MovieOperateThread
   holds 0x106a387d58 and joins VideoDecoderThread, which waits for it on its way out of a condition variable wait. */
static uint64_t watch_mutex(void) {
    static int looked;
    static uint64_t addr;
    if (!looked) { const char *e = getenv("HOS_MUTEX_WATCH"); addr = e ? strtoull(e, NULL, 16) : 0; looked = 1; }
    return addr;
}
static volatile uint64_t watch_cvs[8];
static void watch_log(const char *what, uint64_t m, uint64_t cv, Ctx *c, Obj *o) {
    HosThread *self = hos_self(), *own = o ? __atomic_load_n(&o->owner, __ATOMIC_RELAXED) : NULL;
    hos_log("watch %s: mutex %#llx cv %#llx by %s (lr %#llx); owner %s count %d", what, (unsigned long long)m,
            (unsigned long long)cv, self ? hos_thread_name(self) : "?", (unsigned long long)(c ? c->x[30] : 0),
            own ? hos_thread_name(own) : "none", o ? o->count : -1);
}
static int watched(uint64_t m) { return m && m == watch_mutex(); }
static int watched_cv(uint64_t cv) {
    if (!watch_mutex()) return 0;
    for (int i = 0; i < 8; i++) if (watch_cvs[i] == cv) return 1;
    return 0;
}

HLE(_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi) {
    fresh(ARG(0), K_MUTEX);
    if (watched(ARG(0))) watch_log("init", ARG(0), 0, c, NULL);
}
HLE(_ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE) {
    if (watched(ARG(0))) watch_log("finalize", ARG(0), 0, c, NULL);
    drop(ARG(0));
}
HLE(_ZN2nn2os9LockMutexEPNS0_9MutexTypeE) {
    Obj *m = obj_mutex(ARG(0), K_MUTEX);
    if (watched(ARG(0))) watch_log("lock", ARG(0), 0, c, m);
    mutex_lock(m, ARG(0), c);
    if (watched(ARG(0))) watch_log("locked", ARG(0), 0, c, m);
}
HLE(_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE) {
    Obj *m = obj_mutex(ARG(0), K_MUTEX);
    if (watched(ARG(0))) watch_log("unlock", ARG(0), 0, c, m);
    mutex_unlock(m);
}
HLE(_ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE) {
    Obj *m = obj(ARG(0), K_MUTEX);
    HosThread *self = hos_self();
    if (__atomic_load_n(&m->owner, __ATOMIC_RELAXED) == self) { m->count++; RET(1); return; }
    const int ok = mutex_take(m, self);
    if (ok) m->count = 1;
    if (watched(ARG(0))) watch_log(ok ? "trylock ok" : "trylock failed", ARG(0), 0, c, m);
    RET(ok);
}
HLE(_ZN2nn2os28IsMutexLockedByCurrentThreadEPKNS0_9MutexTypeE) {
    RET(__atomic_load_n(&obj(ARG(0), K_MUTEX)->owner, __ATOMIC_RELAXED) == hos_self());
}

/* ---- condition variable ---------------------------------------------------------------------------------- */
HLE(_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE) { fresh(ARG(0), K_COND); }
HLE(_ZN2nn2os25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE) { drop(ARG(0)); }
/* A signal with no waiter returns at once (~2,500 signals a frame in Hyrule: each took cv->lk and made a wake call, a
   waiter there or not), as glibc's pthread_cond_signal does, and as Horizon's user mode does when the key reads 0. It
   skips only a signal the old one (which always took cv->lk) could equally have made before the wait began. A waiter
   counts itself in (cv_count_in, sequentially consistent) while it still holds the guest mutex, before it takes cv->lk
   and reads gen. A signaller that reads 0 is ordered before that count-in, and so before the waiter's gen read: the
   old Signal, run in full at that point, raised gen before the waiter read it, and the waiter slept past it all the
   same. A signaller that holds the mutex took it after mutex_release_all gave it back (sequentially consistent, after
   the count-in), so it always reads the waiter in; a predicate changed under the mutex before a signal that reads 0
   was changed before the waiter took the mutex, and the waiter sees it when it checks. Every count-in has its
   count-out, in cv_leave under cv->lk, on every way out of Wait and TimedWait, a timeout included: a waiter woken and
   not yet out still counts (a signal then takes the lock, as before), and the count never drifts up to turn the early
   return off. HOS_CV_SIGNAL_ALWAYS=1: every signal takes the lock, as before (tests/test_cv_signal_early.py) */
static int cv_signal_always(void) {
    static int v = -1;   /* (atomic: the first signals of several threads read it at once) */
    int on = __atomic_load_n(&v, __ATOMIC_RELAXED);
    if (on < 0) __atomic_store_n(&v, on = env_on("HOS_CV_SIGNAL_ALWAYS"), __ATOMIC_RELAXED);
    return on;
}
HLE(_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE) {
    Obj *cv = obj(ARG(0), K_COND);
    if (watched_cv(ARG(0))) watch_log("signal", watch_mutex(), ARG(0), c, NULL);
    HOS_CHAIN(HOS_CHAIN_SIGNAL, cv->key);
    if (!__atomic_load_n(&cv->cv_waiting, __ATOMIC_SEQ_CST) && !cv_signal_always()) return;
#ifdef TRACY_ENABLE
    HT_ZONE(tz, "cv signal");   /* (one with a waiter) */
    HT_ZONE_TEXTF(tz, "%#llx, lr %#llx", (unsigned long long)cv->key, (unsigned long long)c->x[30]);
#endif
    AcquireSRWLockExclusive(&cv->lk);
    cv_reserve(cv);
    cv->gen++;
    /* (the one wake made under cv->lk: it goes to a waiter that was in before this signal. Made after the unlock, a
       waiter that came in meanwhile could take it, find its generation unchanged and sleep again, while the waiter
       the signal was for, and the mutex reserved for it, slept on: the host's wake order is not the order of entry) */
    WakeConditionVariable(&cv->cv);
    ReleaseSRWLockExclusive(&cv->lk);
}
/* (longshot) Broadcast: every waiter wakes. Left to the guest SDK, it signals the kernel key at cv+4, which no HLE waiter
   sleeps on, so its waiters slept on until some Signal (the movie framework's reply and buffer queues, NVIDIA's OS layer:
   untimed waits). Horizon moves all the waiters onto the mutex, so each is owed it, as a Signal's one is (cv_reserve: one mutex for all of them, at most 8 owed).
   (cv_in, not cv_waiting: a waiter counted in by cv_count_in but not yet in cv_enter is owed nothing; it reads the new
   generation and does not sleep. A waiter that comes in after the broadcast takes none of them: cv_leave) */
HLE(_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE) {
    Obj *cv = obj(ARG(0), K_COND);
    if (watched_cv(ARG(0))) watch_log("broadcast", watch_mutex(), ARG(0), c, NULL);
    HOS_CHAIN(HOS_CHAIN_SIGNAL, cv->key);
    AcquireSRWLockExclusive(&cv->lk);
    for (int n = cv->cv_in - cv->cv_owed; n > 0; n--) cv_reserve(cv);
    cv->gen++;
    ReleaseSRWLockExclusive(&cv->lk);
    WakeAllConditionVariable(&cv->cv);
}
HLE(_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE) {
    Obj *cv = obj(ARG(0), K_COND), *m = obj(ARG(1), K_MUTEX);
    const int w = watched(ARG(1));
    if (w) {
        int i = 0;
        while (i < 8 && watch_cvs[i] && watch_cvs[i] != ARG(0)) i++;
        if (i < 8) watch_cvs[i] = ARG(0);
        watch_log("cv wait", ARG(1), ARG(0), c, m);
    }
    cv_count_in(cv);
    AcquireSRWLockExclusive(&cv->lk);
    uint64_t gen = cv->gen;
    const unsigned life = __atomic_load_n(&cv->life, __ATOMIC_RELAXED);
    cv_enter(cv, m);
    /* release the guest mutex fully while holding the condvar's lock: a signal cannot slip in between */
    const int count = mutex_release_all(m);
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "cv wait");
    HT_ZONE_TEXTF(tz, "%#llx, mutex %#llx, lr %#llx", (unsigned long long)cv->key, (unsigned long long)m->key,
                  (unsigned long long)c->x[30]);
#endif
    HOS_CHAIN(HOS_CHAIN_WAIT, cv->key);
    /* (a waiter from an earlier life comes out at its next wake: gen was cleared under it, and only a wake that
       reaches it ends its wait now) */
    while (cv->gen == gen && cv_same_life(cv, life)) hos_cv_sleep(&cv->cv, &cv->lk, INFINITE);
    const int owed = cv_leave(cv, m, gen, life);
    ReleaseSRWLockExclusive(&cv->lk);
#ifdef TRACY_ENABLE
    HT_ZONE_END(tz);
#endif
    HOS_CHAIN(HOS_CHAIN_WOKE, cv->key);
    if (w) watch_log(owed ? "cv woken, owed the mutex" : "cv woken", ARG(1), ARG(0), c, m);
    mutex_lock_owed(m, ARG(1), owed);
    m->count = count;
    if (w) watch_log("cv relocked", ARG(1), ARG(0), c, m);
}

/* ---- events (EventType, LightEventType, SystemEventType share this) ------------------------------------------ */
static void event_init(uint64_t key, int signaled, int clear_mode) {
    Obj *e = fresh(key, K_EVENT);
    e->autoclear = clear_mode == 1;
    __atomic_store_n(&e->signaled, !!signaled, __ATOMIC_RELEASE);
}

/* Claiming a ready auto-clear event and polling from WaitAny use the same
   operation. Manual events stay ready until an explicit clear. */
static int event_peek(Obj *e) {
    if (!__atomic_load_n(&e->signaled, __ATOMIC_SEQ_CST)) return 0;
    if (!e->autoclear) return 1;
    int ready = 1;
    return __atomic_compare_exchange_n(&e->signaled, &ready, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
}

static void event_signal(Obj *e) {
#ifdef TRACY_ENABLE
    HT_ZONE(tz, "event signal");
    HT_GUEST_TEXT(tz, e->key);
#endif
    HOS_CHAIN(HOS_CHAIN_SIGNAL, e->key);
    if (wake_lat_on()) __atomic_store_n(&e->sig_ns, hos_now_ns(), __ATOMIC_RELAXED);
    if (__atomic_exchange_n(&e->signaled, 1, __ATOMIC_SEQ_CST)) return;
    if (__atomic_load_n(&e->mwait, __ATOMIC_SEQ_CST)) {
        /* Register then recheck under lk pairs with publish then check mwait.
           Taking lk orders a notification after the waiter's atomic unlock and sleep. */
        AcquireSRWLockExclusive(&e->lk);
        /* hos_cv_sleep reacquires a guest core before checking readiness. If
           several workers wait, the host may pick one pinned to a busy core.
           Let the eligible workers compete; the auto-clear CAS awards one. */
        if (__atomic_load_n(&e->mwait, __ATOMIC_RELAXED) == 1) WakeConditionVariable(&e->cv);
        else WakeAllConditionVariable(&e->cv);
        ReleaseSRWLockExclusive(&e->lk);
    }
    poke_multiwait(e);
}
static void event_clear(Obj *e) {
    __atomic_store_n(&e->signaled, 0, __ATOMIC_SEQ_CST);
}

/* HOS_WAKE_LAT=1 (diagnostic): for event and message queue waits by thread, every 5 s: how many found it ready at once,
   after spinning, or after sleeping, and for the sleepers the time from the signal to running again (a hand-off's
   cost on the frame's chain of threads) */
static int wake_lat_on(void) {
    static _Thread_local int on = -1;
    if (on < 0) on = env_on("HOS_WAKE_LAT");
    return on;
}
static void wake_lat_note(int how, int64_t lat_ns) {   /* how: 0 ready, 1 spun, 2 slept */
    static SRWLOCK lk = SRWLOCK_INIT;
    /* (the row keeps its own copy of the name for the report: the thread's HosThread may be freed before it, #2544;
       the pointer only tells the rows apart, and is never read) */
    static struct { const HosThread *thread; char name[48]; int64_t n[3], lat, max; } tab[32];
    static int64_t last;
    HosThread *thread = hos_self();
    AcquireSRWLockExclusive(&lk);
    int i = 0;
    while (i < 32 && tab[i].thread && tab[i].thread != thread) i++;
    if (i < 32) {
        if (!tab[i].thread) hos_thread_name_copy(thread, tab[i].name, sizeof tab[i].name);
        tab[i].thread = thread;
        tab[i].n[how]++;
        if (how == 2) {
            tab[i].lat += lat_ns;
            if (lat_ns > tab[i].max) tab[i].max = lat_ns;
        }
    }
    const int64_t now = hos_now_ns();
    if (now - last > 5000000000LL) {
        last = now;
        for (int k = 0; k < 32 && tab[k].thread; k++)
            if (tab[k].n[2] > 100)
                hos_log("wake: %s: %lld ready, %lld after spinning, %lld after sleeping (signal to running %.1f us average, "
                        "%.0f us longest)", tab[k].name, (long long)tab[k].n[0], (long long)tab[k].n[1],
                        (long long)tab[k].n[2], tab[k].lat / 1e3 / (double)tab[k].n[2], tab[k].max / 1e3);
        memset(tab, 0, sizeof tab);
    }
    ReleaseSRWLockExclusive(&lk);
}

static int event_wait(Obj *e, int64_t timeout_ns, int try_only) {
    if (event_peek(e)) {
        if (!try_only && wake_lat_on()) wake_lat_note(0, 0);
        return 1;
    }
    if (try_only) return 0;
    const int64_t now = timeout_ns > 0 ? hos_now_ns() : 0;
    const int64_t deadline = timeout_ns > INT64_MAX - now ? INT64_MAX : now + timeout_ns;
    const int chain = hos_chain_on;
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "event wait");
    HT_GUEST_TEXT(tz, e->key);
#endif
    if (chain) hos_chain_note(HOS_CHAIN_WAIT, e->key, 0);
    spin_until_set(e, &e->signaled);
    int got = event_peek(e), slept = 0;
    int64_t signaled_at = 0;
    if (!got) {
        AcquireSRWLockExclusive(&e->lk);
        __atomic_add_fetch(&e->mwait, 1, __ATOMIC_SEQ_CST);
        while (!(got = event_peek(e))) {
            if (timeout_ns > 0) {
                if (!wait_until(e, deadline)) break;
            } else {
                hos_cv_sleep(&e->cv, &e->lk, INFINITE);
            }
            slept = 1;
        }
        if (got && slept && wake_lat_on()) signaled_at = __atomic_load_n(&e->sig_ns, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&e->mwait, 1, __ATOMIC_SEQ_CST);
        ReleaseSRWLockExclusive(&e->lk);
    }
    if (got && wake_lat_on()) wake_lat_note(slept ? 2 : 1, slept ? hos_now_ns() - signaled_at : 0);
    if (chain) hos_chain_note(HOS_CHAIN_WOKE, e->key, 0);
    return got;
}

/* SignalEvent from host code (any host thread): devices the OS layer emulates, the video decoder for one. */
void hos_event_signal(uint64_t guest_event) { event_signal(obj(guest_event, K_EVENT)); }
/* (an event of the OS layer's own making: nn::nfp's, host/nn_nfp.c) */
void hos_event_init(uint64_t guest_event, int signaled, int clear_mode) { event_init(guest_event, signaled, clear_mode); }

HLE(_ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE) { event_init(ARG(0), (int)(ARG(1) & 1), (int)ARG(2)); }
HLE(_ZN2nn2os13FinalizeEventEPNS0_9EventTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os11SignalEventEPNS0_9EventTypeE) { event_signal(obj(ARG(0), K_EVENT)); }
HLE(_ZN2nn2os10ClearEventEPNS0_9EventTypeE) { event_clear(obj(ARG(0), K_EVENT)); }

/* HOS_WAIT_LOG=1 (diagnostic): event waits by guest caller and thread every 5 s (count, total, longest), the
   longest first: what a thread blocks on */
static int logged_wait(Ctx *c, Obj *e, int64_t timeout_ns, int try_only, const char *what) {
    static int on = -1, long_waits = -1;
    if (on < 0) on = env_on("HOS_WAIT_LOG");
    /* HOS_LONG_WAITS=1 (diagnostic): an untimed wait still blocked after 5 s is logged (thread, caller), then goes on:
       what a stuck game waits for */
    if (long_waits < 0) long_waits = env_on("HOS_LONG_WAITS");
    if (long_waits && !try_only && timeout_ns == 0) {
        static int logged;
        if (event_wait(e, 5000000000LL, 0)) return 1;
        if (logged++ < 64) hos_log("wait: %s blocked 5 s on a %s event %#llx (lr %#llx)", hos_thread_name(hos_self()), what,
                (unsigned long long)e->key, (unsigned long long)c->x[30]);
        const int r = event_wait(e, 0, 0);
        if (logged < 64) hos_log("wait: %s's %s event %#llx came (lr %#llx)", hos_thread_name(hos_self()), what,
                (unsigned long long)e->key, (unsigned long long)c->x[30]);
        return r;
    }
    if (!on || try_only) return event_wait(e, timeout_ns, try_only);
    const int64_t t0 = hos_now_ns();
    const int r = event_wait(e, timeout_ns, try_only);
    const int64_t took = hos_now_ns() - t0;
    static SRWLOCK lk = SRWLOCK_INIT;
    static struct { uint64_t lr; const char *thread, *what; int64_t n, total, max; } tab[128];
    static int64_t last;
    const char *thread = hos_thread_name(hos_self());
    AcquireSRWLockExclusive(&lk);
    int i = 0;
    while (i < 128 && tab[i].lr && !(tab[i].lr == c->x[30] && tab[i].thread == thread)) i++;
    if (i < 128) {
        tab[i].lr = c->x[30];
        tab[i].thread = thread;
        tab[i].what = what;
        tab[i].n++;
        tab[i].total += took;
        if (took > tab[i].max) tab[i].max = took;
    }
    const int64_t now = hos_now_ns();
    if (now - last > 5000000000LL) {
        last = now;
        for (int k = 0; k < 12; k++) {   /* the 12 longest totals */
            int best = -1;
            for (int j = 0; j < 128 && tab[j].lr; j++)
                if (tab[j].n && (best < 0 || tab[j].total > tab[best].total)) best = j;
            if (best < 0) break;
            hos_log("wait: %s %s lr %#llx: %lld waits, %.1f ms in all, longest %.2f ms", tab[best].thread ? tab[best].thread : "?",
                    tab[best].what, (unsigned long long)tab[best].lr, (long long)tab[best].n, tab[best].total / 1e6,
                    tab[best].max / 1e6);
            tab[best].n = 0;
        }
        memset(tab, 0, sizeof tab);
    }
    ReleaseSRWLockExclusive(&lk);
    return r;
}

HLE(_ZN2nn2os20InitializeLightEventEPNS0_14LightEventTypeEbNS0_14EventClearModeE) { event_init(ARG(0), (int)(ARG(1) & 1), (int)ARG(2)); }
HLE(_ZN2nn2os18FinalizeLightEventEPNS0_14LightEventTypeE) { drop(ARG(0)); }
/* HOS_WAIT_WHO=<thread name> (diagnostic): which threads (and guest callers) signal the light events that thread
   waits on, every 5 s: the other end of its waits */
static const char *who_thread;
static uint64_t who_keys[64];
static int nwho_keys;
static void who_note_wait(Ctx *c, uint64_t key) {   /* HOS_WAIT_WHO_LR=<hex>: only waits from that caller */
    static int on = -1;
    static uint64_t only_lr;
    if (on < 0) {
        who_thread = getenv("HOS_WAIT_WHO");
        on = who_thread != NULL;
        const char *l = getenv("HOS_WAIT_WHO_LR");
        only_lr = l ? strtoull(l, NULL, 16) : 0;
    }
    if (!on || strcmp(hos_thread_name(hos_self()), who_thread) || (only_lr && c->x[30] != only_lr)) return;
    for (int i = 0; i < nwho_keys; i++)
        if (who_keys[i] == key) return;
    static int next;
    if (nwho_keys < 64) who_keys[nwho_keys++] = key;
    else who_keys[next++ & 63] = key;
}
static void who_note_signal(Ctx *c, uint64_t key) {
    if (!who_thread) return;
    int hit = 0;
    for (int i = 0; i < nwho_keys && !hit; i++) hit = who_keys[i] == key;
    if (!hit) return;
    static SRWLOCK lk = SRWLOCK_INIT;
    static struct { uint64_t key, lr; const char *thread; int64_t n; } tab[64];
    static int64_t last;
    const char *thread = hos_thread_name(hos_self());
    AcquireSRWLockExclusive(&lk);
    int i = 0;
    while (i < 64 && tab[i].key && !(tab[i].key == key && tab[i].lr == c->x[30] && tab[i].thread == thread)) i++;
    if (i < 64) {
        tab[i].key = key, tab[i].lr = c->x[30], tab[i].thread = thread;
        tab[i].n++;
    }
    const int64_t now = hos_now_ns();
    if (now - last > 5000000000LL) {
        last = now;
        for (int k = 0; k < 64 && tab[k].key; k++)
            hos_log("who: %s's event %#llx signaled by %s (lr %#llx) %lld times", who_thread,
                    (unsigned long long)tab[k].key, tab[k].thread, (unsigned long long)tab[k].lr, (long long)tab[k].n);
        memset(tab, 0, sizeof tab);
    }
    ReleaseSRWLockExclusive(&lk);
}
HLE(_ZN2nn2os16SignalLightEventEPNS0_14LightEventTypeE) {
    who_note_signal(c, ARG(0));
    event_signal(obj(ARG(0), K_EVENT));
}
HLE(_ZN2nn2os15ClearLightEventEPNS0_14LightEventTypeE) { event_clear(obj(ARG(0), K_EVENT)); }
/* HOS_PROFILE_GATE=<thread name part>:<lr hex> (diagnostic, with HOS_PROFILE): the profiler samples only while that
   thread waits on a light event from that caller (hos_prof.c): what the other threads run while it waits, the frame's
   critical path when it is the one the frame waits for */
volatile long hos_prof_gate;
static int prof_gate_match(Ctx *c) {
    static int on = -1;
    static char thread[64];
    static uint64_t lr;
    if (on < 0) {
        const char *e = getenv("HOS_PROFILE_GATE"), *colon = e ? strchr(e, ':') : NULL;
        on = colon && colon - e < (long)sizeof thread;
        if (on) {
            memcpy(thread, e, (size_t)(colon - e));
            thread[colon - e] = 0;
            lr = strtoull(colon + 1, NULL, 16);
        }
    }
    return on && c->x[30] == lr && strstr(hos_thread_name(hos_self()), thread) != NULL;
}
HLE(_ZN2nn2os14WaitLightEventEPNS0_14LightEventTypeE) {
    who_note_wait(c, ARG(0));
    const int gate = prof_gate_match(c);
    if (gate) __atomic_add_fetch(&hos_prof_gate, 1, __ATOMIC_SEQ_CST);
    logged_wait(c, obj(ARG(0), K_EVENT), 0, 0, "light");
    if (gate) __atomic_sub_fetch(&hos_prof_gate, 1, __ATOMIC_SEQ_CST);
}
HLE(_ZN2nn2os19TimedWaitLightEventEPNS0_14LightEventTypeENS_8TimeSpanE) {
    RET(event_wait(obj(ARG(0), K_EVENT), (int64_t)ARG(1) > 0 ? (int64_t)ARG(1) : 1, (int64_t)ARG(1) <= 0));
}

/* System events are created by other HLE APIs (vsync, audio device changes ...) with hos_system_event_init. */
void hos_system_event_init(uint64_t key, int autoclear) { event_init(key, 0, autoclear); }
void hos_system_event_signal(uint64_t key) { event_signal(obj(key, K_EVENT)); }
void hos_system_event_clear(uint64_t key) { event_clear(obj(key, K_EVENT)); }   /* (nn_video.c: a decoder that is full) */
HLE(_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os16ClearSystemEventEPNS0_15SystemEventTypeE) { event_clear(obj(ARG(0), K_EVENT)); }
HLE(_ZN2nn2os15WaitSystemEventEPNS0_15SystemEventTypeE) { logged_wait(c, obj(ARG(0), K_EVENT), 0, 0, "system"); }
HLE(_ZN2nn2os18TryWaitSystemEventEPNS0_15SystemEventTypeE) { RET(event_wait(obj(ARG(0), K_EVENT), 0, 1)); }

/* ---- timer events ------------------------------------------------------------------------------------------ */
HLE(_ZN2nn2os20InitializeTimerEventEPNS0_14TimerEventTypeENS0_14EventClearModeE) {
    Obj *t = fresh(ARG(0), K_TIMER);
    t->autoclear = (int)ARG(1) == 1;
}
HLE(_ZN2nn2os18FinalizeTimerEventEPNS0_14TimerEventTypeE) { drop(ARG(0)); }
/* StartPeriodicTimerEvent(TimerEventType*, TimeSpan first, TimeSpan interval) */
HLE(_ZN2nn2os23StartPeriodicTimerEventEPNS0_14TimerEventTypeENS_8TimeSpanES3_) {
    Obj *t = obj(ARG(0), K_TIMER);
    AcquireSRWLockExclusive(&t->lk);
    t->due_ns = hos_now_ns() + (int64_t)ARG(1);
    t->period_ns = (int64_t)ARG(2);
    t->signaled = 0;
    ReleaseSRWLockExclusive(&t->lk);
    WakeAllConditionVariable(&t->cv);   /* (a first wait that beat this start sleeps on the cv) */
    poke_multiwait(t);
}
HLE(_ZN2nn2os14WaitTimerEventEPNS0_14TimerEventTypeE) {
    Obj *t = obj(ARG(0), K_TIMER);
    AcquireSRWLockExclusive(&t->lk);
    while (!t->due_ns) hos_cv_sleep(&t->cv, &t->lk, INFINITE);   /* (the rumble thread can wait before the start, a pad connected at boot) */
    int64_t due = t->due_ns;
    ReleaseSRWLockExclusive(&t->lk);
    /* (chrispository, PR 55: a first wait before the start blocks until it, as on Horizon) */
    hos_sleep_ns(due - hos_now_ns());
    AcquireSRWLockExclusive(&t->lk);
    if (t->period_ns > 0) {
        int64_t now = hos_now_ns();
        while (t->due_ns <= now) t->due_ns += t->period_ns;   /* skip missed periods, as a hardware timer would */
    }
    ReleaseSRWLockExclusive(&t->lk);
}

/* ---- semaphores (normal and light) ------------------------------------------------------------------------ */
static void sema_init(uint64_t key, int initial, int max) {
    Obj *s = fresh(key, K_SEMA);
    __atomic_store_n(&s->sem, initial, __ATOMIC_RELEASE);
    s->sem_max = max;
}
static void sema_acquire(Obj *s) {
    const int chain = hos_chain_on && __atomic_load_n(&s->sem, __ATOMIC_RELAXED) <= 0;
#ifdef TRACY_ENABLE
    HT_WAIT_IF(tz, __atomic_load_n(&s->sem, __ATOMIC_RELAXED) <= 0, "semaphore wait");
    HT_GUEST_TEXT(tz, s->key);
#endif
    if (chain) hos_chain_note(HOS_CHAIN_WAIT, s->key, 0);
    spin_until_set(s, &s->sem);
    AcquireSRWLockExclusive(&s->lk);
    while (s->sem <= 0) hos_cv_sleep(&s->cv, &s->lk, INFINITE);
    __atomic_store_n(&s->sem, s->sem - 1, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&s->lk);
    if (chain) hos_chain_note(HOS_CHAIN_WOKE, s->key, 0);
}
static void sema_release(Obj *s, int n) {
#ifdef TRACY_ENABLE
    HT_ZONE(tz, "semaphore release");
    HT_GUEST_TEXT(tz, s->key);
#endif
    HOS_CHAIN(HOS_CHAIN_SIGNAL, s->key);
    AcquireSRWLockExclusive(&s->lk);
    const int64_t next = (int64_t)s->sem + n;
    const int limit = s->sem_max ? s->sem_max : INT32_MAX;
    __atomic_store_n(&s->sem, next > limit ? limit : (int)next, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&s->lk);
    WakeAllConditionVariable(&s->cv);
    poke_multiwait(s);
}
/* an acquire that waits at most ns (<= 0: does not wait); whether it got one */
static int sema_acquire_for(Obj *s, int64_t ns) {
    const int64_t now = hos_now_ns();
    const int64_t deadline = ns <= 0 ? now : ns > INT64_MAX - now ? INT64_MAX : now + ns;   /* (a huge TimeSpan: no wrap) */
    const int chain = ns > 0 && hos_chain_on && __atomic_load_n(&s->sem, __ATOMIC_RELAXED) <= 0;
    if (chain) hos_chain_note(HOS_CHAIN_WAIT, s->key, 0);
    AcquireSRWLockExclusive(&s->lk);
    while (s->sem <= 0 && wait_until(s, deadline) && hos_now_ns() < deadline) {}
    const int ok = s->sem > 0;
    if (ok) __atomic_store_n(&s->sem, s->sem - 1, __ATOMIC_RELEASE);   /* (as sema_acquire: read without lk by spins, WaitAny) */
    ReleaseSRWLockExclusive(&s->lk);
    if (chain) hos_chain_note(HOS_CHAIN_WOKE, s->key, 0);
    return ok;
}
HLE(_ZN2nn2os19InitializeSemaphoreEPNS0_13SemaphoreTypeEii) { sema_init(ARG(0), (int)ARG(1), (int)ARG(2)); }
HLE(_ZN2nn2os17FinalizeSemaphoreEPNS0_13SemaphoreTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os16AcquireSemaphoreEPNS0_13SemaphoreTypeE) { sema_acquire(obj(ARG(0), K_SEMA)); }
HLE(_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeEi) { sema_release(obj(ARG(0), K_SEMA), (int)ARG(1)); }
HLE(_ZN2nn2os24InitializeLightSemaphoreEPNS0_18LightSemaphoreTypeEii) { sema_init(ARG(0), (int)ARG(1), (int)ARG(2)); }
HLE(_ZN2nn2os22FinalizeLightSemaphoreEPNS0_18LightSemaphoreTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os21AcquireLightSemaphoreEPNS0_18LightSemaphoreTypeE) { sema_acquire(obj(ARG(0), K_SEMA)); }
HLE(_ZN2nn2os21ReleaseLightSemaphoreEPNS0_18LightSemaphoreTypeE) { sema_release(obj(ARG(0), K_SEMA), 1); }
/* (longshot) the count overload, which the game imports: left to the guest SDK it would bypass the host's state */
HLE(_ZN2nn2os21ReleaseLightSemaphoreEPNS0_18LightSemaphoreTypeEi) { sema_release(obj(ARG(0), K_SEMA), (int)ARG(1)); }
/* (longshot) the timed and try acquires: left to the guest SDK they read its count words, which the HLE never writes, and
   wait on a kernel key no HLE release signals (the C library's timed semaphore wait and NVIDIA's OS layer call
   TimedAcquireSemaphore). */
HLE(_ZN2nn2os21TimedAcquireSemaphoreEPNS0_13SemaphoreTypeENS_8TimeSpanE) { RET(sema_acquire_for(obj(ARG(0), K_SEMA), (int64_t)ARG(1))); }
HLE(_ZN2nn2os26TimedAcquireLightSemaphoreEPNS0_18LightSemaphoreTypeENS_8TimeSpanE) { RET(sema_acquire_for(obj(ARG(0), K_SEMA), (int64_t)ARG(1))); }
HLE(_ZN2nn2os24TryAcquireLightSemaphoreEPNS0_18LightSemaphoreTypeE) { RET(sema_acquire_for(obj(ARG(0), K_SEMA), 0)); }

/* ---- message queues (normal and light): the guest's buffer size is the capacity ------------------------------ */
static void queue_init(uint64_t key, int capacity) {
    Obj *q = fresh(key, K_QUEUE);
    q->qcap = capacity > 0 ? capacity : 1;
    q->q = (uint64_t *)hos_xcalloc(q->qcap, 8, "a message queue");   /* (longshot: was written through NULL) */
}
/* (mkw-recomp) HOS_QUEUE_TRACE=1: the first 400 puts (thread, queue, value) */
static void queue_trace(Obj *q, uint64_t v, const char *what) {
    static int on = -1;
    static volatile LONG n;
    if (on < 0) on = env_on("HOS_QUEUE_TRACE");
    if (on && InterlockedIncrement(&n) <= 400)
        hos_log("queue: %s %s %#llx value %#llx (len %d)", hos_thread_name(hos_self()), what, (unsigned long long)q->key,
                (unsigned long long)v, __atomic_load_n(&q->qlen, __ATOMIC_RELAXED));
}
/* mode: 0 send (back), 1 jam (front). try: do not block. Returns 1 if done. */
static int queue_put(Obj *q, uint64_t v, int jam, int try_only) {
    queue_trace(q, v, jam ? "jam" : "send");
#ifdef TRACY_ENABLE
    HT_ZONE(tz, "queue send");
    HT_GUEST_TEXT(tz, q->key);
#endif
    HOS_CHAIN(HOS_CHAIN_SIGNAL, q->key);
    AcquireSRWLockExclusive(&q->lk);
    while (q->qlen == q->qcap) {
        if (try_only) { ReleaseSRWLockExclusive(&q->lk); return 0; }
        hos_cv_sleep(&q->cv, &q->lk, INFINITE);
    }
    if (jam) {
        q->qhead = (q->qhead + q->qcap - 1) % q->qcap;
        q->q[q->qhead] = v;
    } else {
        q->q[(q->qhead + q->qlen) % q->qcap] = v;
    }
    __atomic_store_n(&q->qlen, q->qlen + 1, __ATOMIC_RELEASE);
    if (wake_lat_on()) q->sig_ns = hos_now_ns();
    ReleaseSRWLockExclusive(&q->lk);
    WakeAllConditionVariable(&q->cv);
    poke_multiwait(q);
    return 1;
}
/* take: remove it; timeout_ns: < 0 forever, 0 try, > 0 timed. Returns 1 if a value was read. */
extern int nvn_detached_take_present_wait(void);   /* (present.queueWait's mark, nvn_native.c) */
extern void nvn_detached_present_wait(const int *length, SRWLOCK *queue_lock, const unsigned *life);
extern void nvn_detached_present_received(SRWLOCK *queue_lock, unsigned instance);
static int queue_get_impl(Obj *q, uint64_t *out, int take, int64_t timeout_ns, int observe_idle) {
    int64_t deadline = timeout_ns > 0 ? hos_now_ns() + timeout_ns : 0;
    const int was_set = __atomic_load_n(&q->qlen, __ATOMIC_RELAXED) > 0;
    const int chain = timeout_ns != 0 && !was_set && hos_chain_on;
#ifdef TRACY_ENABLE
    HT_WAIT_IF(tz, timeout_ns != 0 && !was_set, "queue receive wait");
    HT_GUEST_TEXT(tz, q->key);
#endif
    if (chain) hos_chain_note(HOS_CHAIN_WAIT, q->key, 0);
    if (timeout_ns != 0) spin_until_set(q, &q->qlen);
    int slept = 0;
    AcquireSRWLockExclusive(&q->lk);
    const int spun = !was_set && q->qlen;
    while (!q->qlen) {
        if (timeout_ns == 0 || (timeout_ns > 0 && !wait_until(q, deadline))) {
            ReleaseSRWLockExclusive(&q->lk);
            if (chain) hos_chain_note(HOS_CHAIN_WOKE, q->key, 0);
            return 0;
        }
        if (timeout_ns < 0) {
            if (observe_idle) nvn_detached_present_wait(&q->qlen, &q->lk, &q->life);
            hos_cv_sleep(&q->cv, &q->lk, INFINITE);
            if (observe_idle) nvn_detached_present_wait(NULL, NULL, NULL);
        }
        slept = 1;
    }
    if (timeout_ns != 0 && wake_lat_on()) wake_lat_note(slept ? 2 : spun ? 1 : 0, slept ? hos_now_ns() - q->sig_ns : 0);
    *out = q->q[q->qhead];
    if (take) {
        q->qhead = (q->qhead + 1) % q->qcap;
        __atomic_store_n(&q->qlen, q->qlen - 1, __ATOMIC_RELEASE);
        if (observe_idle) nvn_detached_present_received(&q->lk, __atomic_load_n(&q->life, __ATOMIC_RELAXED));
    }
    ReleaseSRWLockExclusive(&q->lk);
    if (chain) hos_chain_note(HOS_CHAIN_WOKE, q->key, 0);
    if (take) {
        WakeAllConditionVariable(&q->cv);
        poke_multiwait(q);
    }
    return 1;
}

static int queue_get(Obj *q, uint64_t *out, int take, int64_t timeout_ns) {
    return queue_get_impl(q, out, take, timeout_ns, 0);
}

HLE(_ZN2nn2os22InitializeMessageQueueEPNS0_16MessageQueueTypeEPmm) { queue_init(ARG(0), (int)ARG(2)); }
HLE(_ZN2nn2os20FinalizeMessageQueueEPNS0_16MessageQueueTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os16SendMessageQueueEPNS0_16MessageQueueTypeEm) { queue_put(obj(ARG(0), K_QUEUE), ARG(1), 0, 0); }
HLE(_ZN2nn2os19ReceiveMessageQueueEPmPNS0_16MessageQueueTypeE) {
    uint64_t v;
    queue_get(obj(ARG(1), K_QUEUE), &v, 1, -1);
    G64(ARG(0)) = v;
}

HLE(_ZN2nn2os27InitializeLightMessageQueueEPNS0_21LightMessageQueueTypeEPmm) { queue_init(ARG(0), (int)ARG(2)); }
HLE(_ZN2nn2os25FinalizeLightMessageQueueEPNS0_21LightMessageQueueTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os21SendLightMessageQueueEPNS0_21LightMessageQueueTypeEm) { queue_put(obj(ARG(0), K_QUEUE), ARG(1), 0, 0); }
HLE(_ZN2nn2os24TrySendLightMessageQueueEPNS0_21LightMessageQueueTypeEm) { RET(queue_put(obj(ARG(0), K_QUEUE), ARG(1), 0, 1)); }
HLE(_ZN2nn2os20JamLightMessageQueueEPNS0_21LightMessageQueueTypeEm) { queue_put(obj(ARG(0), K_QUEUE), ARG(1), 1, 0); }
HLE(_ZN2nn2os23TryJamLightMessageQueueEPNS0_21LightMessageQueueTypeEm) { RET(queue_put(obj(ARG(0), K_QUEUE), ARG(1), 1, 1)); }
HLE(_ZN2nn2os24ReceiveLightMessageQueueEPmPNS0_21LightMessageQueueTypeE) {
    uint64_t v;
    const int observe_idle = nvn_detached_take_present_wait();
    queue_get_impl(obj(ARG(1), K_QUEUE), &v, 1, -1, observe_idle);
    G64(ARG(0)) = v;
}
HLE(_ZN2nn2os27TryReceiveLightMessageQueueEPmPNS0_21LightMessageQueueTypeE) {
    uint64_t v;
    int ok = queue_get(obj(ARG(1), K_QUEUE), &v, 1, 0);
    if (ok) G64(ARG(0)) = v;
    RET(ok);
}
HLE(_ZN2nn2os24TryPeekLightMessageQueueEPmPKNS0_21LightMessageQueueTypeE) {
    uint64_t v;
    int ok = queue_get(obj(ARG(1), K_QUEUE), &v, 0, 0);
    if (ok) G64(ARG(0)) = v;
    RET(ok);
}
HLE(_ZN2nn2os26TimedPeekLightMessageQueueEPmPKNS0_21LightMessageQueueTypeENS_8TimeSpanE) {
    uint64_t v;
    int64_t t = (int64_t)ARG(2);
    int ok = queue_get(obj(ARG(1), K_QUEUE), &v, 0, t > 0 ? t : 0);
    if (ok) G64(ARG(0)) = v;
    RET(ok);
}

/* ---- reader/writer locks: the write owner may also take read locks and relock for write --------------------- */
static void rw_read(Obj *l) {
    HosThread *self = hos_self();
    AcquireSRWLockExclusive(&l->lk);
    while (l->owner && l->owner != self) hos_cv_sleep(&l->cv, &l->lk, INFINITE);
    l->readers++;
    ReleaseSRWLockExclusive(&l->lk);
}
static int rw_try_read(Obj *l) {
    HosThread *self = hos_self();
    AcquireSRWLockExclusive(&l->lk);
    int ok = !l->owner || l->owner == self;
    if (ok) l->readers++;
    ReleaseSRWLockExclusive(&l->lk);
    return ok;
}
static void rw_unread(Obj *l) {
    AcquireSRWLockExclusive(&l->lk);
    if (l->readers > 0) l->readers--;
    ReleaseSRWLockExclusive(&l->lk);
    WakeAllConditionVariable(&l->cv);
}
static int rw_write(Obj *l, int try_only) {
    HosThread *self = hos_self();
    AcquireSRWLockExclusive(&l->lk);
    if (l->owner == self) { l->count++; ReleaseSRWLockExclusive(&l->lk); return 1; }
    while (l->owner || l->readers) {
        if (try_only) { ReleaseSRWLockExclusive(&l->lk); return 0; }
        hos_cv_sleep(&l->cv, &l->lk, INFINITE);
    }
    l->owner = self;
    l->count = 1;
    ReleaseSRWLockExclusive(&l->lk);
    return 1;
}
static void rw_unwrite(Obj *l) {
    AcquireSRWLockExclusive(&l->lk);
    if (l->owner == hos_self() && --l->count == 0) l->owner = NULL;
    ReleaseSRWLockExclusive(&l->lk);
    WakeAllConditionVariable(&l->cv);
}
HLE(_ZN2nn2os26InitializeReaderWriterLockEPNS0_20ReaderWriterLockTypeE) { fresh(ARG(0), K_RWLOCK); }
HLE(_ZN2nn2os24FinalizeReaderWriterLockEPNS0_20ReaderWriterLockTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os15AcquireReadLockEPNS0_20ReaderWriterLockTypeE) { rw_read(obj(ARG(0), K_RWLOCK)); }
HLE(_ZN2nn2os18TryAcquireReadLockEPNS0_20ReaderWriterLockTypeE) { RET(rw_try_read(obj(ARG(0), K_RWLOCK))); }
HLE(_ZN2nn2os15ReleaseReadLockEPNS0_20ReaderWriterLockTypeE) { rw_unread(obj(ARG(0), K_RWLOCK)); }
HLE(_ZN2nn2os16AcquireWriteLockEPNS0_20ReaderWriterLockTypeE) { rw_write(obj(ARG(0), K_RWLOCK), 0); }
HLE(_ZN2nn2os19TryAcquireWriteLockEPNS0_20ReaderWriterLockTypeE) { RET(rw_write(obj(ARG(0), K_RWLOCK), 1)); }
HLE(_ZN2nn2os16ReleaseWriteLockEPNS0_20ReaderWriterLockTypeE) { rw_unwrite(obj(ARG(0), K_RWLOCK)); }
HLE(_ZN2nn2os30IsWriteLockHeldByCurrentThreadEPKNS0_20ReaderWriterLockTypeE) { RET(obj(ARG(0), K_RWLOCK)->owner == hos_self()); }

/* ---- multi-wait: holders over events, timers, threads, semaphores, queues; WaitAny returns the first ready one -- */
enum { H_EVENT, H_TIMER, H_THREAD, H_SEMA, H_QUEUE_NOT_EMPTY, H_QUEUE_NOT_FULL, H_NATIVE };
static void holder(Ctx *c, int what) {
    Obj *h = fresh(ARG(0), K_HOLDER);
    h->event = ARG(1);
    h->sem_max = what;   /* the kind of object watched (Obj fields reused: a holder has no semaphore) */
}
/* Ready now? Consumes an auto-clear event's signal, as the kernel does when a wait is satisfied by it. */
/* (under mw_lock: lookups without the vcore checkpoint, obj_nockpt) */
static int holder_ready(Obj *h) {
    switch (h->sem_max) {
    case H_EVENT: return event_peek(obj_nockpt(h->event, K_EVENT));
    case H_TIMER: { Obj *t = obj_nockpt(h->event, K_TIMER); return t->due_ns && hos_now_ns() >= t->due_ns; }
    case H_THREAD: return 0;   /* thread exit is not tracked as an object yet */
    case H_SEMA: { Obj *s = obj_nockpt(h->event, K_SEMA); return __atomic_load_n(&s->sem, __ATOMIC_ACQUIRE) > 0; }
    case H_QUEUE_NOT_EMPTY: { Obj *q = obj_nockpt(h->event, K_QUEUE); return __atomic_load_n(&q->qlen, __ATOMIC_ACQUIRE) > 0; }
    case H_QUEUE_NOT_FULL: { Obj *q = obj_nockpt(h->event, K_QUEUE); return __atomic_load_n(&q->qlen, __ATOMIC_ACQUIRE) < q->qcap; }
    default: return 0;         /* native handles: never, without a kernel behind them */
    }
}
/* The guest address a holder watches, whose changes poke WaitAny (poke_multiwait); 0: threads and native handles, never
   ready. The address alone: no object lookup (Unlink runs at teardown, often after the object was finalized) */
static uint64_t holder_watch(const Obj *h) {
    return h->sem_max == H_THREAD || h->sem_max == H_NATIVE ? 0 : h->event;
}
HLE(_ZN2nn2os19InitializeMultiWaitEPNS0_13MultiWaitTypeE) { fresh(ARG(0), K_MULTIWAIT); }
HLE(_ZN2nn2os17FinalizeMultiWaitEPNS0_13MultiWaitTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_9EventTypeE) { holder(c, H_EVENT); }
HLE(_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_15SystemEventTypeE) { holder(c, H_EVENT); }
HLE(_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_14TimerEventTypeE) { holder(c, H_TIMER); }
HLE(_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_10ThreadTypeE) { holder(c, H_THREAD); }
HLE(_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_13SemaphoreTypeE) { holder(c, H_SEMA); }
HLE(_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_16MessageQueueTypeENS0_20MessageQueueWaitTypeE) {
    holder(c, (int)ARG(2) == 0 ? H_QUEUE_NOT_FULL : H_QUEUE_NOT_EMPTY);   /* MessageQueueWaitType: ForNotFull = 0 (assumed) */
}
HLE(_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEj) { holder(c, H_NATIVE); }
HLE(_ZN2nn2os26SetMultiWaitHolderUserDataEPNS0_19MultiWaitHolderTypeEm) { obj(ARG(0), K_HOLDER)->period_ns = (int64_t)ARG(1); }
HLE(_ZN2nn2os26GetMultiWaitHolderUserDataEPKNS0_19MultiWaitHolderTypeE) { RET(obj(ARG(0), K_HOLDER)->period_ns); }
HLE(_ZN2nn2os23FinalizeMultiWaitHolderEPNS0_19MultiWaitHolderTypeE) { drop(ARG(0)); }
HLE(_ZN2nn2os19LinkMultiWaitHolderEPNS0_13MultiWaitTypeEPNS0_19MultiWaitHolderTypeE) {
    Obj *mw = obj(ARG(0), K_MULTIWAIT), *h = obj(ARG(1), K_HOLDER);
    AcquireSRWLockExclusive(&mw_lock);
    if (mw->nlinks == mw->caplinks) {
        const int ncap = mw->caplinks ? mw->caplinks * 2 : 8;
        Obj **grown = (Obj **)realloc(mw->links, (size_t)ncap * sizeof *grown);
        if (!grown) hos_fatal(NULL, "os: out of memory for multi-wait links");
        mw->links = grown;
        mw->caplinks = ncap;
    }
    mw->links[mw->nlinks++] = h;
    h->mw = mw;
    if (holder_watch(h)) mw_watch_add_locked(holder_watch(h));
    ReleaseSRWLockExclusive(&mw_lock);
}
HLE(_ZN2nn2os21UnlinkMultiWaitHolderEPNS0_19MultiWaitHolderTypeE) {
    Obj *h = obj(ARG(0), K_HOLDER);
    AcquireSRWLockExclusive(&mw_lock);
    Obj *mw = h->mw;
    if (mw) {
        for (int i = 0; i < mw->nlinks; i++)
            if (mw->links[i] == h) { mw->links[i] = mw->links[--mw->nlinks]; break; }
        if (holder_watch(h)) mw_watch_remove_locked(holder_watch(h));
    }
    h->mw = NULL;
    ReleaseSRWLockExclusive(&mw_lock);
}
/* WaitAny / TimedWaitAny / TryWaitAny -> the first ready holder, or 0. timeout_ns: < 0 forever, 0 try.
   Events signaled through event_signal poke mw_cv; everything else is re-checked every 5 ms. */
static uint64_t wait_any(uint64_t multiwait, int64_t timeout_ns) {
    Obj *mw = obj(multiwait, K_MULTIWAIT);
    int64_t deadline = timeout_ns > 0 ? hos_now_ns() + timeout_ns : 0;
    const int chain = timeout_ns != 0 && hos_chain_on;   /* (outside mw_lock: the scan's region calls nothing else) */
#ifdef TRACY_ENABLE
    HT_WAIT_IF(tz, timeout_ns != 0, "WaitAny");
    HT_GUEST_TEXT(tz, multiwait);
#endif
    if (chain) hos_chain_note(HOS_CHAIN_WAIT, multiwait, 0);
    AcquireSRWLockExclusive(&mw_lock);
    InterlockedIncrement(&mw_waiting);
    uint64_t found = 0, found_watch = 0;
    for (;;) {
        int64_t wake = deadline ? deadline : INT64_MAX;
        for (int i = 0; i < mw->nlinks && !found; i++) {
            if (holder_ready(mw->links[i])) found = mw->links[i]->key, found_watch = holder_watch(mw->links[i]);
            else if (mw->links[i]->sem_max == H_TIMER) {
                const int64_t due = obj_nockpt(mw->links[i]->event, K_TIMER)->due_ns;
                if (due && due < wake) wake = due;
            }
        }
        if (found) break;
        const int64_t now = hos_now_ns();
        if (timeout_ns == 0 || (timeout_ns > 0 && now >= deadline)) break;
        const int64_t left = wake - now;
        hos_cv_sleep(&mw_cv, &mw_lock, left < 1000000 ? 1 : left < 5000000 ? (DWORD)((left + 999999) / 1000000) : 5);
    }
    InterlockedDecrement(&mw_waiting);
    ReleaseSRWLockExclusive(&mw_lock);
    if (chain) hos_chain_note(HOS_CHAIN_WOKE, found_watch ? found_watch : multiwait, 0);   /* (the object that ended it) */
    return found;
}
HLE(_ZN2nn2os7WaitAnyEPNS0_13MultiWaitTypeE) { RET(wait_any(ARG(0), -1)); }
HLE(_ZN2nn2os12TimedWaitAnyEPNS0_13MultiWaitTypeENS_8TimeSpanE) { RET(wait_any(ARG(0), (int64_t)ARG(1) > 0 ? (int64_t)ARG(1) : 0)); }
HLE(_ZN2nn2os10TryWaitAnyEPNS0_13MultiWaitTypeE) { RET(wait_any(ARG(0), 0)); }
HLE(_ZN2nn2os24UnlinkAllMultiWaitHolderEPNS0_13MultiWaitTypeE) {
    Obj *mw = obj(ARG(0), K_MULTIWAIT);
    AcquireSRWLockExclusive(&mw_lock);
    for (int i = 0; i < mw->nlinks; i++) {
        if (holder_watch(mw->links[i])) mw_watch_remove_locked(holder_watch(mw->links[i]));
        mw->links[i]->mw = NULL;
    }
    mw->nlinks = 0;
    ReleaseSRWLockExclusive(&mw_lock);
}
HLE(_ZN2nn2os22MoveAllMultiWaitHolderEPNS0_13MultiWaitTypeES2_) {
    Obj *to = obj(ARG(0), K_MULTIWAIT), *from = obj(ARG(1), K_MULTIWAIT);
    AcquireSRWLockExclusive(&mw_lock);
    for (int i = 0; i < from->nlinks; i++) {
        if (to->nlinks == to->caplinks) {
            const int ncap = to->caplinks ? to->caplinks * 2 : 8;
            Obj **grown = (Obj **)realloc(to->links, (size_t)ncap * sizeof *grown);
            if (!grown) hos_fatal(NULL, "os: out of memory for multi-wait links");
            to->links = grown;
            to->caplinks = ncap;
        }
        to->links[to->nlinks++] = from->links[i];
        from->links[i]->mw = to;
    }
    from->nlinks = 0;
    ReleaseSRWLockExclusive(&mw_lock);
}

/* ---- system events made by the SDK itself (the game's come from other HLE APIs) ------------------------------- */
/* CreateSystemEvent(SystemEventType*, EventClearMode, bool interProcess) -> Result */
HLE(_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb) { event_init(ARG(0), 0, (int)ARG(1)); RET(0); }
HLE(_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE) { event_signal(obj(ARG(0), K_EVENT)); }
HLE(_ZN2nn2os20TimedWaitSystemEventEPNS0_15SystemEventTypeENS_8TimeSpanE) {
    RET(logged_wait(c, obj(ARG(0), K_EVENT), (int64_t)ARG(1) > 0 ? (int64_t)ARG(1) : 1, (int64_t)ARG(1) <= 0, "system timed"));
}
/* Attaching kernel handles: without a kernel nothing ever signals them, which is what an idle device would do. */
HLE(_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE) { event_init(ARG(0), 0, (int)ARG(3)); }
HLE(_ZN2nn2os33AttachWritableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE) { event_init(ARG(0), 0, (int)ARG(3)); }
HLE(_ZN2nn2os17AttachSystemEventEPNS0_15SystemEventTypeEjbjbNS0_14EventClearModeE) { event_init(ARG(0), 0, (int)ARG(5)); }
HLE(_ZN2nn2os33DetachReadableHandleOfSystemEventEPNS0_15SystemEventTypeE) { RET(0xFFFF0001u); }
HLE(_ZN2nn2os33DetachWritableHandleOfSystemEventEPNS0_15SystemEventTypeE) { RET(0xFFFF0002u); }
HLE(_ZN2nn2os30GetReadableHandleOfSystemEventEPKNS0_15SystemEventTypeE) { RET(0xFFFF0001u); }
HLE(_ZN2nn2os30GetWritableHandleOfSystemEventEPKNS0_15SystemEventTypeE) { RET(0xFFFF0002u); }
/* nn::os::SystemEvent: the C++ wrapper holds a SystemEventType at offset 0 */
HLE(_ZN2nn2os11SystemEventC2ENS0_14EventClearModeEb) { event_init(ARG(0), 0, (int)ARG(1)); }
HLE(_ZN2nn2os11SystemEventD2Ev) { drop(ARG(0)); }

/* ---- the remaining waits on the HLE's objects ----------------------------------------------------------------- */
HLE(_ZN2nn2os9WaitEventEPNS0_9EventTypeE) {
    event_wait(obj(ARG(0), K_EVENT), 0, 0);
}
HLE(_ZN2nn2os12TryWaitEventEPNS0_9EventTypeE) { RET(event_wait(obj(ARG(0), K_EVENT), 0, 1)); }
HLE(_ZN2nn2os14TimedWaitEventEPNS0_9EventTypeENS_8TimeSpanE) {
    RET(event_wait(obj(ARG(0), K_EVENT), (int64_t)ARG(1) > 0 ? (int64_t)ARG(1) : 1, (int64_t)ARG(1) <= 0));
}
HLE(_ZN2nn2os17TryWaitLightEventEPNS0_14LightEventTypeE) { RET(event_wait(obj(ARG(0), K_EVENT), 0, 1)); }
HLE(_ZN2nn2os17TryWaitTimerEventEPNS0_14TimerEventTypeE) {
    Obj *t = obj(ARG(0), K_TIMER);
    int64_t now = hos_now_ns();
    AcquireSRWLockExclusive(&t->lk);
    int ready = t->due_ns && now >= t->due_ns;
    if (ready && t->period_ns > 0) while (t->due_ns <= now) t->due_ns += t->period_ns;
    ReleaseSRWLockExclusive(&t->lk);
    RET(ready);
}
/* TimedWaitConditionVariable(cv, mutex, TimeSpan) -> ConditionVariableStatus (0 timeout, 1 no timeout) */
HLE(_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE) {
    Obj *cv = obj(ARG(0), K_COND), *m = obj(ARG(1), K_MUTEX);
    int64_t deadline = hos_now_ns() + ((int64_t)ARG(2) > 0 ? (int64_t)ARG(2) : 0);
    cv_count_in(cv);
    AcquireSRWLockExclusive(&cv->lk);
    uint64_t gen = cv->gen;
    const unsigned life = __atomic_load_n(&cv->life, __ATOMIC_RELAXED);
    cv_enter(cv, m);
    const int count = mutex_release_all(m);
    int signaled = 1;
#ifdef TRACY_ENABLE
    HT_WAIT(tz, "cv timed wait");
    HT_ZONE_TEXTF(tz, "%#llx, mutex %#llx, lr %#llx", (unsigned long long)cv->key, (unsigned long long)m->key,
                  (unsigned long long)c->x[30]);
#endif
    HOS_CHAIN(HOS_CHAIN_WAIT, cv->key);
    while (cv->gen == gen && cv_same_life(cv, life)) {   /* (an earlier life's waiter: as in WaitConditionVariable) */
        if (!wait_until(cv, deadline) || hos_now_ns() >= deadline) { signaled = cv->gen != gen; break; }
    }
    const int owed = cv_leave(cv, m, gen, life);
    ReleaseSRWLockExclusive(&cv->lk);
#ifdef TRACY_ENABLE
    HT_ZONE_END(tz);
#endif
    HOS_CHAIN(HOS_CHAIN_WOKE, cv->key);
    mutex_lock_owed(m, ARG(1), owed);
    m->count = count;
    RET(signaled);
}

/* ---- (mkw-recomp) MKW's SDK: the variants TOTK never called. Every call on an object the HLE made must reach the
   HLE: one left to the lifted SDK writes the SDK's own structure and never wakes an HLE waiter (the loader threads
   slept forever on ReceiveMessageQueue while the game posted their work with TrySendMessageQueue). ---------------- */
HLE(_ZN2nn2os19TrySendMessageQueueEPNS0_16MessageQueueTypeEm) { RET(queue_put(obj(ARG(0), K_QUEUE), ARG(1), 0, 1)); }
HLE(_ZN2nn2os15JamMessageQueueEPNS0_16MessageQueueTypeEm) { queue_put(obj(ARG(0), K_QUEUE), ARG(1), 1, 0); }
HLE(_ZN2nn2os18TryJamMessageQueueEPNS0_16MessageQueueTypeEm) { RET(queue_put(obj(ARG(0), K_QUEUE), ARG(1), 1, 1)); }
HLE(_ZN2nn2os22TryReceiveMessageQueueEPmPNS0_16MessageQueueTypeE) {
    uint64_t v;
    const int ok = queue_get(obj(ARG(1), K_QUEUE), &v, 1, 0);
    if (ok) G64(ARG(0)) = v;
    RET(ok);
}
/* ReleaseSemaphore(SemaphoreType*): the Switch 2 SDK's form without a count */
HLE(_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeE) { sema_release(obj(ARG(0), K_SEMA), 1); }
HLE(_ZN2nn2os19TryAcquireSemaphoreEPNS0_13SemaphoreTypeE) {
    Obj *s = obj(ARG(0), K_SEMA);
    AcquireSRWLockExclusive(&s->lk);
    const int ok = s->sem > 0;
    if (ok) __atomic_store_n(&s->sem, s->sem - 1, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&s->lk);
    RET(ok);
}
/* StartOneShotTimerEvent(TimerEventType*, TimeSpan): a periodic timer without a period */
HLE(_ZN2nn2os22StartOneShotTimerEventEPNS0_14TimerEventTypeENS_8TimeSpanE) {
    Obj *t = obj(ARG(0), K_TIMER);
    AcquireSRWLockExclusive(&t->lk);
    t->due_ns = hos_now_ns() + (int64_t)ARG(1);
    t->period_ns = 0;
    t->signaled = 0;
    ReleaseSRWLockExclusive(&t->lk);
    WakeAllConditionVariable(&t->cv);
    poke_multiwait(t);
}
/* GenerateRandomBytes(void*, size_t) */
HLE(_ZN2nn2os19GenerateRandomBytesEPvm) {
    uint8_t *p = (uint8_t *)hos_guest_range(ARG(0), ARG(1));   /* (longshot: the whole buffer in guest memory) */
    if (!p) return;
    static volatile LONG64 state = 0x9E3779B97F4A7C15LL;
    for (uint64_t i = 0; i < ARG(1); i++) {
        const uint64_t x = (uint64_t)InterlockedAdd64(&state, 0x9E3779B97F4A7C15LL);
        p[i] = (uint8_t)((x ^ (x >> 29) ^ (x >> 47)) * 0xBF58476D1CE4E5B9ULL >> 56);
    }
}
