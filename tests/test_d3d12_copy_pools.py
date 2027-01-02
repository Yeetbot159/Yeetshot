"""Guest memory the GPU cannot use in place (an Xbox Series S): gpu/d3d12/d3d_copy_pools.h keeps the game's pools and the GPU's
copies of them the same. Compiles the header and plays the CPU and the GPU on plain memory:
- the CPU's writes reach the copy, the GPU's reach guest memory once its work passed, and on a page both write neither undoes
  the other's, whichever is brought over first;
- a read sees the GPU's words before they went back, and a write of the back end's own reaches both sides;
- a pool copied again larger keeps what the GPU still writes into the older copy, and a freed one's writes go nowhere;
- a pool made beside another, in the 64 KB block both start or end in, leaves the other's copy in step;
- a range written every frame still reaches guest memory once its pool was copied again;
- a large range written once goes back although presents came before the GPU ran its work;
- guest pages with no memory behind them (never touched, or freed) are not touched, so none is committed for its copy: the copy
  reads zeros there, and what the GPU writes there still goes back; nor is guest memory looked at where the GPU wrote nothing;
- the system is asked once a pass over the CPU's writes what a pool holds, not for every written run (issue 41: about 10 ms a
  picture on a Series S); the next passes ask again only about what the game freed since, and about memory that was not held;
- a random run of all of it ends with both sides holding every last write. No GPU, driver or game file:

python -I -B tests/test_d3d12_copy_pools.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

PROGRAM = r"""
#include "d3d_copy_pools.h"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <sys/mman.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
constexpr uint64_t P = 4096, LO = 0x7100000000, N = 512 * P;
std::vector<uint8_t> G(N), C(N), D(2 * N);
uint32_t rd(const std::vector<uint8_t>& v, uint64_t at) { uint32_t x; memcpy(&x, &v[at], 4); return x; }
void wr(std::vector<uint8_t>& v, uint64_t at, uint32_t x) { memcpy(&v[at], &x, 4); }
// Guest memory by page: a page that is not held faults when read or written, as a reserved one would be committed by it
uint8_t* W;
std::vector<char> has(512, 1);
void hold(uint64_t from, uint64_t n, bool on) {
    for (uint64_t i = from; i < from + n; i++) has[i] = on;
    CHECK(!mprotect(W + from * P, n * P, on ? PROT_READ | PROT_WRITE : PROT_NONE));
}
int asks = 0;
uint64_t held_at(const uint8_t* p, uint64_t n, bool* held) {
    asks++;
    const uint64_t at = (uint64_t)(p - W) / P;
    uint64_t end = at;
    while (end < 512 && has[end] == has[at]) end++;
    *held = has[at];
    return std::min(n, (end - at) * P);
}
int main() {
    {
        CopyPools s(64 << 20);
        for (uint64_t i = 0; i < N; i += 4) wr(G, i, (uint32_t)i);
        s.add(LO, LO + N, G.data(), C.data(), 1);
        CHECK(G == C);
        wr(G, 8, 1000), s.collected(LO, LO + P);
        CHECK(rd(C, 8) == 1000);
        // one page, both sides: the GPU's word 16, the CPU's 20 (written before the mark, collected after) and 24
        wr(G, P + 20, 7);
        CHECK(!s.shared(LO + P, LO + P + 4));
        s.mark(LO + P + 16, LO + P + 20, 5);
        CHECK(s.shared(LO + P, LO + P + 4) && !s.shared(LO, LO + P) && !s.shared(LO + 2 * P, LO + 3 * P));
        wr(C, P + 16, 55), wr(G, P + 24, 9);
        uint32_t seen[3];
        memcpy(seen, &G[P + 16], 12);
        s.overlay(LO + P + 16, (uint8_t*)seen, 12);
        CHECK(seen[0] == 55 && seen[1] == 7 && seen[2] == 9);
        uint8_t odd[3];   // (bytes 1 to 3 of a word)
        memcpy(odd, &G[P + 17], 3), s.overlay(LO + P + 17, odd, 3);
        CHECK(odd[0] == 0 && odd[1] == 0 && odd[2] == 0);
        s.retired(4);
        CHECK(rd(G, P + 16) == P + 16);   // (its work has not passed)
        s.collected(LO + P, LO + 2 * P);
        CHECK(rd(C, P + 16) == 55 && rd(C, P + 20) == 7 && rd(C, P + 24) == 9);
        s.retired(5);
        CHECK(rd(G, P + 16) == 55 && rd(G, P + 20) == 7 && rd(G, P + 24) == 9);
        wr(C, P + 16, 56), s.retired(6);   // (the list after the one that was open)
        CHECK(rd(G, P + 16) == 56);
        // the back end's own write, over a word the GPU had written
        const uint32_t x = 77;
        s.write(LO + P + 16, (const uint8_t*)&x, 4), wr(G, P + 16, x);
        CHECK(rd(C, P + 16) == 77);
        s.mark(LO + P + 16, LO + P + 20, 7), s.retired(7);
        CHECK(rd(G, P + 16) == 77 && G == C);
        // a large range goes back a part a present
        s.mark(LO + 100 * P, LO + 300 * P, 8);
        wr(C, 100 * P, 1), wr(C, 299 * P, 2);
        s.retired(9);
        CHECK(rd(G, 100 * P) != 1);
        s.step(100 * P);
        CHECK(rd(G, 100 * P) == 1 && rd(G, 299 * P) != 2);
        s.step(100 * P);
        CHECK(rd(G, 299 * P) == 2 && G == C);
        // copied again as part of a larger one, the GPU still writing the older copy
        s.mark(LO + 4 * P, LO + 5 * P, 10);
        std::vector<uint8_t> G2(2 * N);
        // (guest memory is one piece: the first half moves into G2 for the test)
        CopyPools t(64 << 20);
        memcpy(G2.data(), G.data(), N);
        t.add(LO, LO + N, G2.data(), C.data(), 1);
        t.mark(LO + 4 * P, LO + 5 * P, 10);
        wr(C, 4 * P, 41);
        t.add(LO, LO + 2 * N, G2.data(), D.data(), 10);
        CHECK(rd(D, 4 * P) == 41 && rd(G2, 4 * P) == 41);
        wr(C, 4 * P + 4, 42), wr(D, 4 * P + 8, 43);
        t.retired(10);
        CHECK(rd(D, 4 * P + 4) == 42 && rd(G2, 4 * P + 4) == 42 && rd(D, 4 * P + 8) == 43);
        t.drop(C.data(), N);   // (gone already)
        t.mark(LO, LO + 4, 11), wr(D, 0, 99);
        t.drop(D.data(), 2 * N);   // (the game freed the pool: its memory is something else's by now)
        t.retired(12);
        CHECK(rd(G2, 0) != 99 && t.base_bytes() == 0 && !t.shared(LO, LO + 2 * N));
    }
    {   // past the cap: the CPU's writes still arrive, whole pages
        CopyPools s(P);
        s.add(LO, LO + N, G.data(), C.data(), 1);
        s.mark(LO, LO + 2 * P, 1);
        CHECK(s.base_bytes() == P && !s.shared(LO + P, LO + 2 * P));
        wr(G, P, 5), s.collected(LO + P, LO + P + 1);
        CHECK(rd(C, P) == 5);
    }
    {   // replacing a run while bases == cap: once the old run retires, the new copy regains its third copy (written and large)
        for (int is_large = 0; is_large < 2; is_large++) {
            const uint64_t len = is_large ? 100 * P : P;
            CopyPools s(len);
            std::vector<uint8_t> g(N), c1(N), c2(N);
            s.add(LO, LO + N, g.data(), c1.data(), 1);
            s.mark(LO, LO + len, 1);
            CHECK(s.base_bytes() == len && s.shared(LO, LO + len));
            s.add(LO, LO + N, g.data(), c2.data(), 2);
            s.mark(LO, LO + len, 2);
            CHECK(!s.shared(LO, LO + len));   // (old still holds the cap's bytes)
            s.retired(2);
            CHECK(s.base_bytes() == len && s.shared(LO, LO + len));   // (retired freed old: restored)
            wr(c2, 0, 123);
            s.retired(3);
            if (is_large) s.step(len);
            CHECK(rd(g, 0) == 123);
        }
    }
    {   // a copy over the end, then one over the middle, of another's range: what is left of that one stays in step
        CopyPools s(64 << 20);
        std::vector<uint8_t> g(N), c(N), e(N), m(N);
        s.add(LO, LO + 24 * P, g.data(), c.data(), 1);
        s.mark(LO + 2 * P, LO + 2 * P + 4, 1);
        s.add(LO + 16 * P, LO + 48 * P, &g[16 * P], e.data(), 1);
        wr(g, P, 5), wr(c, 2 * P, 6), wr(g, 20 * P, 7);
        s.collected(LO, LO + 48 * P), s.retired(1);
        CHECK(rd(c, P) == 5 && rd(g, 2 * P) == 6 && rd(e, 4 * P) == 7);
        s.add(LO + 4 * P, LO + 6 * P, &g[4 * P], m.data(), 2);
        wr(g, 3 * P, 8), wr(g, 5 * P, 9), wr(g, 7 * P, 10);
        s.collected(LO, LO + 48 * P);
        CHECK(rd(c, 3 * P) == 8 && rd(m, P) == 9 && rd(c, 7 * P) == 10);
        s.drop(c.data(), 24 * P);   // (every part left of it)
        wr(g, 3 * P, 1), wr(g, 7 * P, 1), wr(g, 5 * P, 1), wr(g, 40 * P, 1);
        s.collected(LO, LO + 48 * P);
        CHECK(rd(c, 3 * P) == 8 && rd(c, 7 * P) == 10 && rd(m, P) == 1 && rd(e, 24 * P) == 1 && s.base_bytes() == 0);
    }
    {   // how much of a range holds nothing but zeros, by blocks of 64 KB, the last one shorter
        std::vector<uint8_t> g(5 * 65536 + 100), c(g.size());
        CHECK(zero_blocks(g.data(), g.size()) == g.size() && zero_blocks(g.data(), 1) == 1);
        g[65536 - 1] = 1, g[2 * 65536] = 1, g[5 * 65536 + 50] = 1;
        CHECK(zero_blocks(g.data(), g.size()) == 3 * 65536);
        CopyPools s(64 << 20);
        std::vector<uint8_t> h(2 * 65536), d(h.size());
        h[7] = 1;
        uint64_t empty = 0;
        s.add(LO, LO + h.size(), h.data(), d.data(), 1, &empty);
        CHECK(empty == 65536 && d[7] == 1);
    }
    {   // small and large ranges marked at every value, the pool copied again between: the new copy's words go back too
        CopyPools s(64 << 20);
        std::vector<uint8_t> g(N), c(N), d(N);
        s.add(LO, LO + 200 * P, g.data(), c.data(), 1);
        s.mark(LO, LO + 4, 1), s.mark(LO + 100 * P, LO + 180 * P, 1);
        s.add(LO, LO + N, g.data(), d.data(), 1);
        s.mark(LO, LO + 4, 2), s.mark(LO + 100 * P, LO + 180 * P, 2);
        CHECK(s.shared(LO, LO + 4) && s.shared(LO + 150 * P, LO + 151 * P));
        wr(d, 0, 11), wr(d, 150 * P, 12);
        s.retired(2), s.step(N);
        CHECK(rd(g, 0) == 11 && rd(g, 150 * P) == 12);
    }
    {   // a large range written once, by work the GPU has not run at the next presents: its words go back all the same
        CopyPools s(64 << 20);
        std::vector<uint8_t> g(N), c(N);
        s.add(LO, LO + N, g.data(), c.data(), 1);
        s.mark(LO + 100 * P, LO + 300 * P, 3);
        for (int i = 0; i < 3; i++) s.step(N);
        wr(c, 200 * P, 21);
        s.retired(3), s.step(N), s.retired(4), s.step(N), s.step(N);
        CHECK(rd(g, 200 * P) == 21);
        wr(c, 201 * P, 22), s.step(N);   // (and once its work has passed it is looked at no more)
        CHECK(rd(g, 201 * P) != 22);
    }
    {   // guest pages with no memory behind them are left alone
        W = (uint8_t*)mmap(nullptr, N, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(W != MAP_FAILED);
        memset(W, 5, N);
        hold(8, 504, false);
        CopyPools s(64 << 20, held_at);
        std::vector<uint8_t> c(N), d(N);
        s.add(LO, LO + N, W, c.data(), 1);
        CHECK(c[0] == 5 && c[8 * P - 1] == 5 && c[8 * P] == 0 && c[N - 1] == 0);
        // the GPU may write all of it and writes nothing: no page of it is looked at
        s.mark(LO, LO + N, 1), s.mark(LO + 9 * P, LO + 10 * P, 1), s.retired(1), s.step(N), s.retired(2), s.step(N);
        // the game comes to use a page, then frees it (decommitted, and said written)
        hold(10, 1, true), memset(W + 10 * P, 6, P), s.collected(LO + 10 * P, LO + 12 * P);
        CHECK(c[10 * P] == 6 && c[11 * P] == 0);
        hold(10, 1, false), s.collected(LO + 10 * P, LO + 11 * P);
        CHECK(c[10 * P] == 0 && c[11 * P - 1] == 0);
        s.retired(3), s.step(N);
        // copied again, larger or not: neither is a page nobody wrote
        s.add(LO, LO + N, W, d.data(), 3);
        CHECK(d[0] == 5 && d[8 * P] == 0);
        // what the GPU does write there goes back (the page has memory from the touch on)
        s.mark(LO + 20 * P, LO + 21 * P, 4), wr(d, 20 * P + 4, 77);
        hold(20, 1, true), memset(W + 20 * P, 0, P), s.retired(4);
        CHECK(!memcmp(W + 20 * P + 4, &d[20 * P + 4], 4) && W[20 * P + 4] == 77);
        // where the GPU wrote nothing, a word the CPU wrote goes over with the collection
        s.mark(LO, LO + P, 5), W[0] = 9, s.retired(5), s.collected(LO, LO + P);
        CHECK(d[0] == 9 && W[0] == 9);
        s.drop(d.data(), N), s.drop(c.data(), N);
        CHECK(s.base_bytes() == 0);
        munmap(W, N);
    }
    {   // one answer serves a pass, as far as it goes, and no other
        W = (uint8_t*)mmap(nullptr, N, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(W != MAP_FAILED);
        hold(0, 512, true), hold(100, 100, false);
        // (Windows answers for all that is alike, past the bytes asked about)
        CopyPools s(64 << 20, [](const uint8_t* p, uint64_t, bool* held) { return held_at(p, N, held); });
        std::vector<uint8_t> c(N);
        s.add(LO, LO + N, W, c.data(), 1);
        const auto run = [&](CopyPools::Pass* pass, uint64_t page, uint8_t x) {
            memset(W + page * P, x, P), asks = 0;
            s.collected(LO + page * P, LO + (page + 1) * P, pass);
            CHECK(c[page * P] == x && c[(page + 1) * P - 1] == x);
            return asks;
        };
        CopyPools::Pass one;
        CHECK(run(&one, 3, 1) == 1 && run(&one, 9, 2) == 0 && run(&one, 99, 3) == 0);
        asks = 0, s.collected(LO + 98 * P, LO + 102 * P, &one);   // (its last pages have no memory behind them)
        CHECK(asks == 1 && c[99 * P] == 3 && c[101 * P] == 0);
        asks = 0, s.collected(LO + 150 * P, LO + 151 * P, &one);
        CHECK(asks == 1);
        hold(150, 1, true);   // (the game takes it within the pass: seen)
        CHECK(run(&one, 150, 4) == 1 && run(&one, 200, 5) == 1 && run(&one, 511, 6) == 0);
        hold(9, 1, false);   // (and frees one: the next pass sees it)
        CopyPools::Pass two;
        asks = 0, s.collected(LO + 9 * P, LO + 10 * P, &two);
        CHECK(asks == 1 && c[9 * P] == 0);
        CHECK(run(nullptr, 3, 7) == 1 && run(nullptr, 4, 8) == 1);
        // the next pass takes the answer on, until the game frees memory, and for so many passes at most
        // (the pages on both sides of what was freed are still known: nothing is asked for them)
        CopyPools::Freed freed;
        CopyPools::Pass kept;
        kept.begin(freed);
        CHECK(run(&kept, 200, 9) == 1);
        kept.begin(freed);
        CHECK(run(&kept, 201, 10) == 0);
        freed.add(W + 202 * P, W + 203 * P), hold(202, 1, false), kept.begin(freed);
        asks = 0, s.collected(LO + 202 * P, LO + 203 * P, &kept);
        CHECK(asks == 1 && c[202 * P] == 0);
        CHECK(run(&kept, 201, 11) == 0 && run(&kept, 203, 12) == 0 && run(&kept, 400, 13) == 0);
        // memory elsewhere in the process freed: nothing of these is forgotten
        freed.add(W + N, W + N + P), kept.begin(freed);
        CHECK(run(&kept, 300, 14) == 0);
        // several ranges are known at once: what comes back to the first asks nothing
        hold(202, 1, true);
        CHECK(run(&kept, 5, 1) == 1 && run(&kept, 150, 2) == 1);
        for (int i = 0; i < 4; i++) CHECK(run(&kept, 5, 3) == 0 && run(&kept, 150, 4) == 0 && run(&kept, 400, 5) == 0);
        // more freed between two passes than is kept of it, and all at once: everything is asked again
        for (int i = 0; i < 1000; i++) freed.add(W + 300 * P, W + 301 * P);
        kept.begin(freed);
        CHECK(run(&kept, 5, 6) == 1 && run(&kept, 6, 6) == 0);
        int asked = 0;
        for (int i = 0; i < 200; i++) kept.begin(freed), asked += run(&kept, 400, (uint8_t)i);
        CHECK(asked >= 2 && asked <= 8);
        // the game frees on its threads while passes go on: a pass after the last knows of it
        std::thread frees([&] {
            for (uint64_t i = 0; i < 20000; i++) freed.add(W + (300 + i % 50) * P, W + (301 + i % 50) * P);
            hold(333, 1, false), freed.add(W + 333 * P, W + 334 * P);
        });
        for (int i = 0; i < 2000; i++) kept.begin(freed), run(&kept, 5, (uint8_t)i);
        frees.join(), kept.begin(freed);
        asks = 0, s.collected(LO + 333 * P, LO + 334 * P, &kept);
        CHECK(asks == 1 && c[333 * P] == 0);
        munmap(W, N);
    }
    {   // the draws' thread, the retirer and the game at once, each with words of its own: every last write on both sides
        CopyPools s(64 << 20);
        std::vector<uint8_t> g(N), c(N), d(N);
        s.add(LO, LO + N, g.data(), c.data(), 1);
        std::atomic<uint64_t> done{0};
        std::thread retirer([&] {
            for (uint64_t v = 1; v <= 3000;)
                if (done.load(std::memory_order_acquire) >= v) s.retired(v++);
        });
        uint8_t* gpu = c.data();
        for (uint64_t v = 1; v <= 3000; v++) {
            const uint64_t pg = v % 200;
            s.mark(LO + pg * P, LO + (pg + 8) * P, v), s.mark(LO + pg * P, LO + (pg + 8) * P, v);
            __atomic_store_n((uint32_t*)(gpu + pg * P + 64), (uint32_t)v, __ATOMIC_RELAXED);
            __atomic_store_n((uint32_t*)(&g[0] + pg * P + 68), (uint32_t)~v, __ATOMIC_RELAXED);
            s.collected(LO + pg * P, LO + pg * P + 4);
            if (v == 1500) s.add(LO, LO + N, g.data(), d.data(), v), gpu = d.data();
            done.store(v, std::memory_order_release);
        }
        retirer.join();
        s.retired(3001);
        for (uint64_t pg = 0; pg < 200; pg++) {
            const uint32_t last = 3000 - (3000 - (uint32_t)pg) % 200;
            CHECK(rd(g, pg * P + 64) == last && rd(d, pg * P + 64) == last);
            CHECK(rd(g, pg * P + 68) == ~last && rd(d, pg * P + 68) == ~last);
        }
    }
    std::mt19937 rng(7);
    for (int round = 0; round < 20; round++) {
        CopyPools s(64 << 20);
        s.add(LO, LO + N, G.data(), C.data(), 0);
        std::vector<uint8_t> want = G;
        uint64_t v = 1;
        // (each word has one writer in a step, as a game that waits for its fences does)
        for (int i = 0; i < 3000; i++, v++) {
            const uint64_t pg = rng() % 40, gw = pg * P + rng() % 512 * 4, cw = pg * P + 2048 + rng() % 512 * 4;
            s.mark(LO + gw, LO + gw + 4, v);
            wr(C, gw, i), wr(want, gw, i);
            wr(G, cw, ~i), wr(want, cw, ~i);
            const auto cpu = [&] { s.collected(LO + cw, LO + cw + 4); };
            const auto gpu = [&] { s.retired(v); };
            if (rng() & 1) cpu(), gpu();
            else gpu(), cpu();
        }
        CHECK(G == want && C == want);
    }
    puts("ok");
}
"""
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM)
    # (the renderer's build merges with AVX2, -march=x86-64-v3: both ways, where this CPU can run it)
    cpu = Path("/proc/cpuinfo")
    for simd in [[]] + ([["-mavx2"]] if cpu.is_file() and " avx2 " in cpu.read_text() else []):
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", *simd, "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o",
                        str(t / "t"), "-pthread"], check=True)
        r = subprocess.run([str(t / "t")], capture_output=True, text=True)
        if r.returncode or r.stdout.strip() != "ok":
            raise SystemExit("d3d_copy_pools.h%s: %s" % (" ".join(["", *simd]), (r.stdout + r.stderr).strip()))
print("the GPU's copies of the game's pools and guest memory stay the same, whoever writes")
