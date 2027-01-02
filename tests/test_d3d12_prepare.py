"""Direct3D 12: what the launcher's Precompile was making as the app ended is made last at the next, and left to play after two.

gpu/d3d12/d3d_prepare_journal.h, run here with its file:
- a preparation that ends whole leaves nothing behind, one the app ends in names what was being made then and nothing else;
- the second end in the same program leaves it out for good, until another build (another stamp) tries it again;
- a file that is damaged or cut short, or cannot be written, says nothing and stops nothing;
- more at once than it has room for are not counted, and what is counted is no more than it has room for.
And in the source: the driver's pipelines are made on as many workers as in the game, and neither step goes on without memory or a
device. No GPU, driver or game file:

python -I -B tests/test_d3d12_prepare.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def source(name):
    return re.sub(r"//[^\n]*", "", (D3D / name).read_text(encoding="utf-8"))


api = block(source("d3d_prepare_api.cpp"), "int prepare(const LongshotPrepareAsk& ask, PrepareFollow& follow)")
need(api.index("prepare_list(") < api.index("job_workers_set(0)") < api.index("prepare_pipelines("),
     "the driver's pipelines are made on more workers than in the game: each may take hundreds of MB")
pipes = block(source("d3d_prepare.cpp"), "PrepareEnd prepare_pipelines(const std::vector<PreparedProgram>& programs, PrepareFollow& follow, std::vector<PreparedProgram>* unseen)")
need("memory_level() > 0" in pipes and "kPipesMostMb" in pipes, "the pipelines take the memory the game needs")
need(re.search(r"if \(over\(process_memory_mb\(\)\) \|\| i >= alone\) settle\(0\);.*?if \(over\(process_memory_mb\(\)\) && over\(memory_recount_mb\(\)\)\)", pipes, re.S),
     "the memory the driver takes while it makes one counts as the pipelines': it stops after the first seven (issue 36)")
need("n->lost" in pipes, "it goes on without a device")

TEST = r'''
#include "d3d_prepare_journal.h"
#include <cstdlib>
using d3d::PrepareJournal;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
int main(int, char** argv) {
    const std::string at = argv[1];
    {
        PrepareJournal j;   // (the app ends in 7 and 9: 8 was done)
        j.open(at, 1);
        NEED(!j.ends(7));
        j.begin(7), j.begin(8), j.begin(7), j.done(8), j.begin(9);
    }
    {
        PrepareJournal j;
        j.open(at, 1);
        NEED(j.ends(7) == 1 && j.ends(9) == 1 && !j.ends(8));
        j.begin(7), j.done(7), j.begin(9);   // (7 went well alone; it ends in 9 again)
    }
    {
        PrepareJournal j;
        j.open(at, 1);
        NEED(j.ends(9) == PrepareJournal::kSkip && j.ends(7) == 1);
    }
    for (int i = 0; i < 3; i++) {   // (what ended whole changes nothing)
        PrepareJournal j;
        j.open(at, 1);
        NEED(j.ends(9) == PrepareJournal::kSkip && j.ends(7) == 1);
    }
    std::vector<char> whole(1 << 16);
    {
        FILE* f = fopen(argv[1], "rb");
        whole.resize(fread(whole.data(), 1, whole.size(), f)), fclose(f);
    }
    for (const size_t n : {size_t(0), size_t(5), size_t(16), size_t(200), whole.size() - 3}) {   // (cut short: read as far as it goes)
        FILE* f = fopen(argv[1], "wb");
        fwrite(whole.data(), 1, n, f), fclose(f);
        PrepareJournal j;
        j.open(at, 1);
        NEED(j.ends(9) <= PrepareJournal::kSkip && !j.ends(8));
        j.begin(3), j.done(3);
    }
    {
        PrepareJournal j;
        j.open(at, 2);   // (another build)
        NEED(!j.ends(9) && !j.ends(7));
        for (uint64_t k = 1; k <= 40; k++) j.begin(k);
    }
    {
        PrepareJournal j;
        j.open(at, 2);
        NEED(j.ends(1) == 1 && j.ends(32) == 1 && !j.ends(33));
    }
    for (int round = 0; round < 40; round++) {
        PrepareJournal j;
        j.open(at, 2);
        for (uint64_t k = 0; k < PrepareJournal::kBusy; k++) j.begin(1000 + round * 100 + k);
    }
    {
        PrepareJournal j;
        j.open(at, 2);
        size_t n = 0;
        for (uint64_t k = 1; k < 6000; k++) n += j.ends(k) > 0;
        NEED(n == PrepareJournal::kMost);
    }
    PrepareJournal nowhere;
    nowhere.open(at + "/no/such/folder", 1);
    nowhere.begin(5), nowhere.done(5);
    NEED(!nowhere.ends(5));
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe), str(Path(d) / "ends.bin")], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr)
print("PASS: a program the app ended in is made last at the next preparation, and left to play after two")
