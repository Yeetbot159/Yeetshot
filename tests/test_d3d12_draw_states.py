"""Direct3D 12: Precompile makes the pipelines of the game's draws too: those play asked for, and those the players' lists name.

A Series S made 2,184 of them in play, 26 minutes of its driver's work, with what they draw missing until then (issue 41), and Precompile
made none. gpu/d3d12/d3d_drawstates.h, run here with its file and with the lists of assets/pipeline_states:
- what play asked for is kept once, across runs; a damaged or cut file costs its last record or starts again, and never more than its room;
- the lists read as scripts/pipeline_states.py writes them, and a file that is none says so;
- what the lists do not say comes from draws like it: the same shaders before the same targets, and nothing where nothing is alike;
- where the guesses do not give what play asked for, or play has not asked for enough to tell, none is made;
- no pipeline is guessed that play asked for, and the likeliest come first.
And in the source: the console package has it on, the shader cache's stamp is as it was, a guess is made only where the disk keeps it, and what the app ended in is not made
again. No GPU, driver or game file:

python -I -B tests/test_d3d12_draw_states.py [--cxx g++]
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


TEST = r'''
#include "d3d_drawstates.h"
#include <cstdlib>
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
DrawState state(uint64_t program, uint32_t seen, uint32_t hidden) {
    DrawState s;
    s.program = program, s.seen[0] = seen, s.hidden[0] = hidden;
    return s;
}
long size_of(const std::string& p) {
    FILE* f = fopen(p.c_str(), "rb");
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fclose(f);
    return n;
}
void file(const std::string& at) {
    {
        DrawStates d;
        NEED(d.open(at) && d.states().empty());
        NEED(d.add(state(1, 1, 1)) && d.add(state(1, 1, 2)) && !d.add(state(1, 1, 1)) && d.states().size() == 2);
    }
    FILE* f = fopen(at.c_str(), "ab");   // (a run ended while it wrote one)
    fwrite("cut", 3, 1, f), fclose(f);
    {
        DrawStates d;   // (the game's: it only adds)
        NEED(d.open(at, false) && d.states().empty() && !d.add(state(1, 1, 2)) && d.add(state(2, 1, 1)) && d.states().empty());
    }
    {
        DrawStates d;
        NEED(d.open(at) && d.states().size() == 3 && d.states()[2].program == 2);
        NEED(size_of(at) == 16 + 3 * (long)sizeof(DrawState));
        for (uint32_t i = 0; i < DrawStates::kMost + 10; i++) d.add(state(9, i, 0));
        NEED(d.states().size() == DrawStates::kMost && size_of(at) == 16 + (long)(DrawStates::kMost * sizeof(DrawState)));
    }
    f = fopen(at.c_str(), "wb");
    fwrite("not one of ours at all", 22, 1, f), fclose(f);
    DrawStates d;
    NEED(d.open(at) && d.states().empty() && d.add(state(1, 1, 1)));
    NEED(!DrawStates().open(at + "/none/x"));
}
/// (the names of D3D12_GRAPHICS_PIPELINE_STATE_DESC's fields, d3d_pipeline.cpp's; a word each but the masks)
struct Desc {
    struct {
        int AlphaToCoverageEnable, IndependentBlendEnable;
        struct { int BlendEnable, LogicOpEnable, SrcBlend, DestBlend, BlendOp, SrcBlendAlpha, DestBlendAlpha, BlendOpAlpha, LogicOp; uint8_t RenderTargetWriteMask; } RenderTarget[8];
    } BlendState;
    struct { int FillMode, CullMode, FrontCounterClockwise, DepthBias; float DepthBiasClamp, SlopeScaledDepthBias; int DepthClipEnable, MultisampleEnable; } RasterizerState;
    struct Face { int StencilFailOp, StencilDepthFailOp, StencilPassOp, StencilFunc; };
    struct { int DepthEnable, DepthWriteMask, DepthFunc, StencilEnable; uint8_t StencilReadMask, StencilWriteMask; Face FrontFace, BackFace; } DepthStencilState;
    int PrimitiveTopologyType, RTVFormats[8], DSVFormat, IBStripCutValue;
    unsigned SampleMask, NumRenderTargets;
    struct { unsigned Count, Quality; } SampleDesc;
};
void words() {
    Desc a, b;
    std::memset((void*)&a, 0, sizeof a), std::memset((void*)&b, 0, sizeof b);
    int n = 1;
    draw_seen(a, [&](auto& f) { f = (std::remove_reference_t<decltype(f)>)n++; });
    draw_hidden(a, [&](auto& f) { f = (std::remove_reference_t<decltype(f)>)n++; });
    NEED(n == 1 + (int)(kDrawSeen + kDrawHidden));   // (no field twice: each has another number)
    DrawState s;
    const auto seen = [](auto& d, auto&& f) { draw_seen(d, f); };
    const auto hidden = [](auto& d, auto&& f) { draw_hidden(d, f); };
    NEED(draw_words(s.seen, a, seen) && draw_words(s.hidden, a, hidden));
    NEED(draw_unwords(s.seen, b, seen) && draw_unwords(s.hidden, b, hidden));
    NEED(!std::memcmp(&a, &b, sizeof a) && a.RasterizerState.DepthBiasClamp > 1 && a.SampleDesc.Count && !a.SampleDesc.Quality);
}
void made(const std::string& at) {
    remove(at.c_str());
    const auto has = [](const DrawsMade::Key& k) { return k.a != 5; };
    {
        DrawsMade m;
        NEED(m.open(at, 1) && !m.done(1, has));
        m.add(1, {{3, 4}, {0, 0}}), m.add(2, {{5, 6}}), m.add(3, {{0, 0}});
    }
    FILE* f = fopen(at.c_str(), "ab");
    fwrite("cut", 3, 1, f), fclose(f);
    {
        DrawsMade m;   // (one the store lost is made again; one the driver refused is not)
        NEED(m.open(at, 1) && m.done(1, has) && !m.done(2, has) && m.done(3, has) && !m.done(4, has));
        m.add(4, {{7, 7}});
    }
    {
        DrawsMade m;
        NEED(m.open(at, 1) && m.done(1, has) && m.done(4, has));
    }
    DrawsMade m;
    NEED(m.open(at, 2) && !m.done(1, has));   // (other shaders)
}
ListedDraw listed(uint64_t program, uint64_t v, uint64_t f, uint32_t seen) {
    ListedDraw l;
    l.program = program, l.vertex = v, l.fragment = f, l.seen[0] = seen;
    return l;
}
void guesses() {
    const auto hidden = [](uint32_t h) { return state(0, 0, h).hidden; };
    const auto likes = [](uint64_t v, uint64_t f, uint32_t seen) { return DrawGuess::likes(v, f, state(0, seen, 0).seen); };
    DrawGuess g;
    g.learn(likes(1, 1, 7), hidden(10)), g.learn(likes(1, 1, 8), hidden(11)), g.learn(likes(2, 1, 7), hidden(12)), g.learn(likes(2, 1, 7), hidden(12));
    auto got = g.guess(likes(1, 1, 9));   // (the same shaders, into other targets)
    NEED(got.like == 0 && got.states.size() == 2 && got.states[0] == hidden(10) && got.states[1] == hidden(11));
    got = g.guess(likes(5, 1, 7));   // (the same fragment shader there: what most had first)
    NEED(got.like == 1 && got.states.size() == 2 && got.states[0] == hidden(12));
    NEED(g.guess(likes(5, 5, 7)).states.empty());   // (three draws there are too few to go by)
    g.learn(likes(3, 3, 7), hidden(12));
    got = g.guess(likes(5, 5, 7));
    NEED(got.like == 3 && got.states.size() == 1 && got.states[0] == hidden(12));
    NEED(g.guess(likes(5, 5, 6)).states.empty());
    const DrawHidden own = hidden(11);   // (its own word on itself does not count)
    got = g.guess(likes(1, 1, 8), &own);
    NEED(got.states.size() == 1 && got.states[0] == hidden(10));
}
void picks() {
    // (materials: a vertex shader of ten, a fragment shader each; the culling goes with the fragment shader, the depth test with the target)
    std::vector<ListedDraw> all;
    std::vector<DrawState> play;
    const auto truth = [](uint64_t f, uint32_t seen) { return (uint32_t)(f % 5 == 0) * 2 + seen % 2 * 4; };
    for (uint32_t i = 0; i < 4000; i++) {
        const uint64_t v = 1 + i % 10, f = 100 + i % 1000;
        all.push_back(listed(v * 100000 + f, v, f, i / 1000)), all.back().at = i;
        if (i < 1000 && i % 4 == 0) play.push_back(state(all.back().program, i / 1000, truth(f, i / 1000)));
    }
    DrawPicks p = draws_pick(play, all, 1u << 20);
    NEED(p.tried == 250 && p.known == 250 && draws_worth(p.found, p.tried) && !p.picks.empty());
    size_t right = 0, first = 0;
    int like = 0;
    for (const DrawPick& k : p.picks) {
        const ListedDraw& l = all[k.listed];
        for (const DrawState& s : play) NEED(s.program != l.program || s.seen != l.seen || s.hidden != k.hidden);   // (not one it has)
        NEED(k.like >= like);
        like = k.like;
        first += l.seen[0] == 0, right += l.seen[0] == 0 && k.hidden[0] == truth(l.fragment, 0);
    }
    NEED(first >= 750 && right * 10 >= first * 7);
    NEED(draws_pick(play, all, 100).picks.size() == 100);
    std::vector<DrawState> few(play.begin(), play.begin() + 30);
    NEED(draws_pick(few, all, 100).picks.empty() && draws_pick({}, all, 100).picks.empty());   // (too few to tell; a first Precompile)
    for (size_t i = 0; i < play.size(); i++) play[i].hidden[1] = (uint32_t)i + 1;   // (each its own: nothing to go by)
    p = draws_pick(play, all, 100);
    NEED(p.tried == 250 && !p.found && p.picks.empty());
}
int main(int, char** argv) {
    file(argv[1]), words(), made(std::string(argv[1]) + ".made"), guesses(), picks();
    size_t n = 0, mesh = 0;
    NEED(listed_read(argv[2], [&](const ListedState& s) { n++, mesh += s.mesh != 0; NEED(s.code[0] && s.samples); }));
    NEED(!listed_read(argv[1], [](const ListedState&) {}) && !listed_read(std::string(argv[2]) + ".no", [](const ListedState&) {}));
    printf("%zu %zu\n", n, mesh);
}
'''
lists, draw, store = source("d3d_drawlist.cpp"), source("d3d_draw.cpp"), source("d3d_pipestore.cpp")
need(re.search(r"draw_note\(pkey, d\);.*?make_pipeline\(d, pe->pso", block(draw, "Pipe* graphics_pipeline_keyed(const std::vector<Stage>& sv, uint64_t pkey, "
     "const Fixed& fx, const InputLayout& il,\n                              const DXGI_FORMAT rtv[8], UINT nrt, DXGI_FORMAT dsv, int samples)"), re.S),
     "play does not note what it asks for")
make = block(lists, "PrepareEnd prepare_draws(const std::string& list, PrepareFollow& follow)")
need(make.index("!pipestore_draws()") < make.index("notes_read(true)"), "draws' pipelines are made where nothing keeps them")
need(make.index("journal.begin(item.name)") < make.index("job_push("), "a pipeline the app ends in ends every Precompile")
need("other = item.listed || item.shared" in make and "(other && seconds_since(guessing)" in make and "(other && !pipestore_roomy())" in make and "!pipestore_roomy()" in make, "the guesses take the time or the store's room without end")
need("kPipesMostMb" in make and "memory_level() > 0" in make, "the pipelines take the memory the game needs")
need("held" not in block(store, "MadeAhead pipestore_make(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d)"), "one made ahead stays in memory")
api = block(source("d3d_prepare_api.cpp"), "int prepare(const LongshotPrepareAsk& ask, PrepareFollow& follow)")
need(api.index("prepare_pipelines(") < api.index("prepare_draws("), "the draws come before what a dispatch waits for")
need('{"RX_D3D12_DRAWS_AHEAD", "30"}' in (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8"), "the console does not make them")
need('env_int("RX_D3D12_DRAWS_AHEAD", 0)' in lists, "on where nothing asked for it")
for name, first in (("d3d_shader.cpp", "bool stage_head(const PrepareStage& s, StageHead* out) {"), ("d3d_shader.h", "struct StageHead {")):
    text = (D3D / name).read_text(encoding="utf-8")
    added = text[text.index(first):].split("\n\n" if name.endswith("cpp") else "/// What prepare_program did")[0]
    need(all(re.search(r"// stamp:$|^\s*///", l) for l in added.splitlines() if l.strip()), f"{name}: every player's shaders would be made again for a line that changes none")

with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    merged = d / "merged.bin"
    said = subprocess.run([sys.executable, "-I", str(ROOT / "scripts/pipeline_states.py"), "merge", "--out", str(merged)], check=True, capture_output=True, text=True).stdout
    counts = {k: int(v) for k, v in re.findall(r"(compute|graphics|mesh) (\d+)", said)}
    src, exe = d / "s.cpp", d / "s.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe), str(d / "draws.bin"), str(merged)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0, r.stdout + r.stderr)
    need(r.stdout.split() == [str(counts["graphics"] + counts["mesh"]), str(counts["mesh"])], f"the lists read otherwise: {r.stdout} for {counts}")
print("PASS: Precompile makes the draws' pipelines play asked for, and of the players' lists what is like them")
