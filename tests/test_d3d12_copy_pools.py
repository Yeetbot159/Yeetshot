"""Guest memory the GPU cannot use in place (an Xbox Series S): gpu/d3d12/d3d_copy_pools.h keeps the game's pools and the GPU's
copies of them the same. Compiles the header and plays the CPU and the GPU on plain memory:
- the CPU's writes reach the copy, the GPU's reach guest memory once its work passed, and on a page both write neither undoes
  the other's, whichever is brought over first;
- a read sees the GPU's words before they went back, and a write of the back end's own reaches both sides;
- a pool copied again larger keeps what the GPU still writes into the older copy, and a freed one's writes go nowhere;
- a pool made beside another, in the 64 KB block both start or end in, leaves the other's copy in step;
- a range written every frame still reaches guest memory once its pool was copied again;
- a large range written once goes back although presents came before the GPU ran its work;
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
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
constexpr uint64_t P = 4096, LO = 0x7100000000, N = 512 * P;
std::vector<uint8_t> G(N), C(N), D(2 * N);
uint32_t rd(const std::vector<uint8_t>& v, uint64_t at) { uint32_t x; memcpy(&x, &v[at], 4); return x; }
void wr(std::vector<uint8_t>& v, uint64_t at, uint32_t x) { memcpy(&v[at], &x, 4); }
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
