"""Direct3D 12: the log says when the picture is white, black or not a number, and where on its way it became so.

A player's screen was all white on a Series S, and nothing in the log could say why. gpu/d3d12/d3d_picture_watch.h and .cpp, run here
with stand-ins for Direct3D:
- texels of every format the scene and the picture have are read as the numbers they are;
- white and black are eight texels of nine, one NaN or infinity is enough to be no number;
- a fade or a loading screen is not told, what stays is, once, and that it is over; the lines a run are few;
- a black flash in the midst of a picture is told as it is over, with what was left out before it and in it; a fade, a menu or a dark
  place is none;
- a look reads nine places inside the part that is shown, each into a place of its own, and only once the GPU is past it.
- a white picture's line has the game's exposure, now and while there was a picture, and whether shaders' pointer reads are cut short.
And the present and every way the game's upscale is drawn call it. No GPU, driver or game file:

python -I -B tests/test_d3d12_picture_watch.py [--cxx g++]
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


present = block(source("d3d_present.cpp"), "void present(const nvn_tex* t, const int crop[4]) {")
order = [present.find(x) for x in ("if (picture) picture_watch_shown(src, r.x, r.y, r.w, r.h);", "const uint64_t gpu = cmd_flush();",
                                   "picture_watch_present(number, gpu);")]
need(order[0] >= 0 and order == sorted(order), "a present does not look at the picture before its lists are sent, or not tell after")
stub = block(source("d3d_draw.cpp"), "bool upscale_stub(const State& s) {")
need(stub.count("sharpen_upscale(out.t, out_view)") == 3 == stub.count("picture_watch_scene(in.t, out.t)"),
     "a way the game's upscale is drawn is not looked at")
for part in stub.split("sharpen_upscale(out.t, out_view)")[1:]:
    need("picture_watch_scene(in.t, out.t)" in part[:80], "the scene is looked at before it is sharpened")

TEST = r'''
#include <algorithm>
#include <cstdarg>
#include <cstdlib>
#include <functional>
#include <map>
#include <vector>
#include "d3d_picture_watch.h"
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
// ---- Direct3D and the renderer, as far as the file uses them
using UINT64 = uint64_t; using UINT = uint32_t; using HRESULT = long;
#define FAILED(x) ((x) < 0)
#define IID_PPV_ARGS(x) x
constexpr uint32_t D3D12_TEXTURE_DATA_PITCH_ALIGNMENT = 256, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT = 512;
enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM,
    DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8_UNORM };
enum { D3D12_HEAP_TYPE_READBACK, D3D12_HEAP_FLAG_NONE, D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
enum D3D12_RESOURCE_STATES { D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE };
struct D3D12_HEAP_PROPERTIES { int Type; };
struct D3D12_RESOURCE_DESC { int Dimension; UINT64 Width; UINT Height, DepthOrArraySize, MipLevels; struct { int Count; } SampleDesc; int Layout; };
struct ID3D12Resource {
    D3D12_RESOURCE_DESC d{};
    std::vector<uint8_t> bytes;                                  // (a buffer's)
    std::function<uint64_t(uint32_t, uint32_t)> texel;           // (a texture's)
    HRESULT Map(int, const void*, void** p) { return *p = bytes.data(), 0; }
};
struct D3D12_BOX { uint32_t left, top, front, right, bottom, back; };
struct D3D12_TEXTURE_COPY_LOCATION {
    ID3D12Resource* pResource; int Type;
    struct { UINT64 Offset; struct { DXGI_FORMAT Format; uint32_t Width, Height, Depth, RowPitch; } Footprint; } PlacedFootprint;
};
template <class T> struct Ref {
    T* p = nullptr;
    T* get() const { return p; } T** put() { return &p; } T* operator->() const { return p; } explicit operator bool() const { return p; } void reset() { p = nullptr; }
};
std::vector<std::function<void()>> list;                         // (the open list: runs as the GPU gets to it)
std::vector<std::pair<uint32_t, uint32_t>> looked;
std::map<uint64_t, int> written;                                 // (places in the buffer, by offset, since the last send)
struct ID3D12GraphicsCommandList {
    void CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* to, int, int, int, const D3D12_TEXTURE_COPY_LOCATION* from, const D3D12_BOX* b) {
        const auto& f = to->PlacedFootprint;
        NEED(to->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT && from->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX);
        NEED(f.Offset % 512 == 0 && f.Footprint.RowPitch % 256 == 0 && f.Offset + 256 <= to->pResource->bytes.size());
        NEED(b->right == b->left + 1 && b->bottom == b->top + 1 && b->front == 0 && b->back == 1);
        NEED(b->right <= from->pResource->d.Width && b->bottom <= from->pResource->d.Height && !written[f.Offset]++);
        looked.push_back({b->left, b->top});
        list.push_back([v = from->pResource->texel(b->left, b->top), dst = to->pResource, at = f.Offset] { std::memcpy(dst->bytes.data() + at, &v, 8); });
    }
};
int buffers_made = 0; bool refuse = false;
struct Device { HRESULT CreateCommittedResource(const D3D12_HEAP_PROPERTIES* h, int, const D3D12_RESOURCE_DESC* d, int, void*, ID3D12Resource** out) {
    NEED(h->Type == D3D12_HEAP_TYPE_READBACK && d->Height == 1);
    if (refuse) return -1;
    buffers_made++, *out = new ID3D12Resource{*d, std::vector<uint8_t>(d->Width), {}};
    return 0;
} } device;
struct Fence { uint64_t done = 0; uint64_t GetCompletedValue() { return done; } } fence;
struct nvn_tex { int id; };
namespace d3d {
struct { Ref<Device> dev{&device}; Ref<Fence> fence{&::fence}; bool lost = false; } dev;
struct Target { struct { int samples = 1; } d; DXGI_FORMAT format; bool depth = false, e5 = false; Ref<ID3D12Resource> res; };
ID3D12GraphicsCommandList cl;
ID3D12GraphicsCommandList* cmd() { return &cl; }
void list_copied() {}
void name_object(ID3D12Resource*, const char*) {}
void target_state(Target*, D3D12_RESOURCE_STATES s) { NEED(s == D3D12_RESOURCE_STATE_COPY_SOURCE); }
D3D12_RESOURCE_DESC desc_of(ID3D12Resource* r) { return r->d; }
int off_switch = 1;
int env_int(const char*, int) { return off_switch; }
int64_t clock_now = 10'000'000'000;
int64_t work_clock() { return clock_now; }
std::vector<std::string> lines;
void logf(const char* f, ...) { char b[600]; va_list v; va_start(v, f); vsnprintf(b, sizeof b, f, v); va_end(v); lines.push_back(b); }
Target* held[2]{};
std::string left_now;
std::string left_out_lately() { return left_now; }
bool read_short = false;
bool pools_read_short() { return read_short; }
bool picture_watch_looks();
void picture_watch_exposure(float);
Target* target_held(const nvn_tex* t) { return held[t->id]; }
void picture_watch_scene(const nvn_tex&, const nvn_tex&);
void picture_watch_shown(Target*, uint32_t, uint32_t, uint32_t, uint32_t);
void picture_watch_present(int64_t, uint64_t);
}  // namespace d3d
@CPP@
using namespace d3d;
bool near(const Texel& t, float r, float g, float b) { return std::fabs(t[0] - r) < 0.01f && std::fabs(t[1] - g) < 0.01f && std::fabs(t[2] - b) < 0.01f; }
Texel of(TexelKind k, uint64_t v) { uint8_t b[8]; std::memcpy(b, &v, 8); return texel_of(k, b); }
std::array<Texel, kLooks> nine(Texel t) { std::array<Texel, kLooks> a; a.fill(t); return a; }
Target made(DXGI_FORMAT f, uint32_t w, uint32_t h, uint64_t v) {
    Target t; t.format = f, t.res.p = new ID3D12Resource; t.res->d.Width = w, t.res->d.Height = h, t.res->texel = [v](uint32_t, uint32_t) { return v; };
    return t;
}
int main(int argc, char**) {
    NEED(near(of(TexelKind::rgba8, 0xFF0080FF), 1, 0.502f, 0) && near(of(TexelKind::bgra8, 0xFF0080FF), 0, 0.502f, 1));
    NEED(near(of(TexelKind::rgb10a2, 1023u | 512u << 10), 1, 0.5f, 0));
    NEED(near(of(TexelKind::r11g11b10f, 0x3C0u | 0x400u << 11 | 0x1C0u << 22), 1, 2, 0.5f));          // (15 << 6, 16 << 6, 14 << 5)
    NEED(near(of(TexelKind::rgb9e5, 256u | 128u << 9 | 0u << 18 | 16u << 27), 1, 0.5f, 0));
    NEED(near(of(TexelKind::rgba16f, 0x0000'0000'C000'3C00ull | 0x3800ull << 32), 1, -2, 0.5f));
    NEED(std::isnan(of(TexelKind::r11g11b10f, 0x7C1u)[0]) && std::isinf(of(TexelKind::r11g11b10f, 0x7C0u)[0]) && std::isnan(of(TexelKind::r11g11b10f, 0x3E1u << 22)[2]));
    NEED(std::isnan(of(TexelKind::rgba16f, 0x7E00)[0]) && std::isinf(of(TexelKind::rgba16f, 0xFC00)[0]));
    auto t = nine({1, 1, 1});
    t[2] = {1, 0, 0};
    NEED(look_of(t).seen == Seen::white);
    t[3] = {0.2f, 0.2f, 0.2f};
    NEED(look_of(t).seen == Seen::picture);
    t[8] = {0, NAN, 0};
    NEED(look_of(t).seen == Seen::broken && look_of(nine({0, 0, 0})).seen == Seen::black && look_of(nine({1, 1, 0.5f})).seen == Seen::picture);
    NEED(look_of(nine({5, 9, 7})).seen == Seen::white && look_of(nine({0.02f, 0.02f, 0.02f})).seen == Seen::picture);

    {   // when the log is told
        PictureWatch w;
        const Look good{Seen::picture, {}}, white{Seen::white, {1, 1, 1}}, black{Seen::black, {}}, none{}, broken{Seen::broken, {}};
        int64_t at = 0;
        const auto look = [&](Look s, Look u, Look o, int n) { std::string got; for (int i = 0; i < n; i++) got += w.saw({s, u, o}, at += 60); return got; };
        NEED(look(none, none, good, 5).empty() && look(good, good, white, 2).empty() && look(good, good, good, 9).empty());   // (a fade)
        const std::string is = look(good, white, white, 40);
        NEED(is.find("the picture is white since present 1020: the 3D scene a picture (0 0 0), upscaled white (1 1 1), on the screen white (1 1 1)") == 0);
        NEED(is.find("the picture", 5) == std::string::npos);   // (once)
        NEED(look(good, good, good, 9).find("the picture is there again since present") == 0);
        NEED(look(broken, good, good, 9).find("the picture is not a number") == 0);   // (before it reaches the screen)
        size_t told = 0;
        for (int i = 0; i < 100; i++) told += !look(good, good, black, 3).empty(), look(good, good, good, 3);
        NEED(told == (size_t)PictureWatch::kMost && !look(good, good, white, 3).empty());   // (black ones leave the white ones theirs)
    }
    {   // a flash: black for a moment, in the midst of a picture
        FlashWatch w;
        constexpr int64_t kMs = 1'000'000;
        int64_t ms = 0, at = 0;
        auto lit = nine({0.3f, 0.2f, 0.1f}), navi = nine({0, 0, 0}), dim = lit;
        navi[4] = {5, 5, 9}, navi[1] = {0.5f, 0.5f, 0.9f};                                                       // (Navi's glow is still there)
        for (int i = 0; i < 5; i++) dim[(size_t)i] = {0, 0, 0};
        NEED(look_of(navi).seen == Seen::picture && look_of(navi).dark == 7 && look_of(lit).dark == 0);
        const auto look = [&](const std::array<Texel, kLooks>& t, int n, const char* left) {
            std::string got; for (int i = 0; i < n; i++) got += w.saw(look_of(t), look_of(lit), at += 3, (ms += 100) * kMs, left); return got; };
        NEED(look(navi, 5, "").empty() && look(lit, 1, "").empty() && look(navi, 2, "").empty() && look(lit, 1, "").empty());   // (no picture yet to speak of)
        NEED(look(lit, 9, "4 no pipeline").empty() && look(navi, 5, "4 no pipeline, 90 no target").empty());
        const std::string is = look(lit, 1, "4 no pipeline");
        NEED(is.find("the 3D scene was black for 500 ms from present 57 on, in the midst of a picture. Left out at the last look before it: 4 no pipeline; "
                     "at its first: 4 no pipeline, 90 no target") == 0);
        NEED(look(lit, 9, "").empty() && look(dim, 3, "").empty() && look(navi, 3, "").empty() && look(lit, 4, "").empty());   // (a fade: half of it dark before)
        NEED(look(navi, 30, "").empty() && look(lit, 9, "").empty());                                            // (3 s: PictureWatch's to tell)
        NEED(look(navi, 1, "").empty() && look(lit, 1, "").find("before it: nothing; at its first: nothing") != std::string::npos);
        // (no 3D scene known, the upscaler Off: the picture shown speaks for it; a menu, where there was one: none)
        FlashWatch o;
        const Look none{};
        for (int i = 0; i < 9; i++) NEED(o.saw(none, look_of(lit), i, (i + 1) * 100 * kMs, "").empty());
        NEED(o.saw(none, look_of(navi), 9, 1000 * kMs, "").empty() && !o.saw(none, look_of(lit), 10, 1100 * kMs, "").empty());
        for (int i = 0; i < 9; i++) o.saw(look_of(lit), look_of(lit), i, (i + 20) * 100 * kMs, "");
        NEED(o.saw(none, look_of(navi), 30, 3000 * kMs, "").empty() && o.saw(none, look_of(lit), 31, 3100 * kMs, "").empty());
        size_t told = 0;
        for (int i = 0; i < 100; i++) look(lit, 5, ""), look(navi, 2, ""), told += !look(lit, 1, "").empty();
        NEED(told + 2 == (size_t)FlashWatch::kMost);
    }
    const nvn_tex scene{0}, up{1};
    Target s = made(DXGI_FORMAT_R11G11B10_FLOAT, 853, 480, 256u | 128u << 9 | 16u << 27), u = made(DXGI_FORMAT_R11G11B10_FLOAT, 1280, 720, 0x3C0u | 0x3C0u << 11 | 0x1E0u << 22),
           o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFFFFFFFF);
    s.e5 = true, held[0] = &s, held[1] = &u;
    uint64_t value = 0;
    int64_t number = 0;
    float exposure = 2.5f;
    bool drawn = true;   // (the game's last pass)
    std::map<uint64_t, std::vector<std::function<void()>>> sent;
    const auto frame = [&](int64_t ms, uint64_t behind) {   // (the GPU is `behind` presents late)
        clock_now += ms * 1'000'000, number++, value++;
        looked.clear(), written.clear();
        if (picture_watch_looks() && drawn) picture_watch_exposure(exposure);
        picture_watch_scene(scene, up);
        picture_watch_shown(&o, 320, 180, 640, 360);
        sent[value] = std::move(list), list.clear();
        while (fence.done + behind < value) for (auto& f : sent[++fence.done]) f();
        picture_watch_present(number, value);
        return looked.size();
    };
    if (argc > 1) {   // (RX_D3D12_PICTURE_WATCH=0)
        off_switch = 0;
        for (int i = 0; i < 9; i++) NEED(frame(2500, 0) == 0);
        NEED(!buffers_made && lines.empty());
        return puts("ok"), 0;
    }
    NEED(frame(16, 2) == 0 && buffers_made == 1);
    NEED(frame(16, 2) == 27 && frame(16, 2) == 0);   // (nine of each, one frame of many)
    size_t looks = 0;
    for (int i = 0; i < 1000; i++) looks += frame(20, 2) != 0;
    NEED(looks >= 180 && looks <= 200 && buffers_made == 1);   // (ten a second of 50 pictures)
    NEED(lines.size() == 1 && lines[0].find("d3d12: the picture is white since present 2: the 3D scene a picture (1 0.5 0), upscaled white (1 1 1), on the screen white (1 1 1)") == 0);
    for (size_t n = 0; n != 27;) {
        n = frame(500, 2);
        for (size_t i = 18; i < n; i++) NEED(looked[i].first > 320 && looked[i].first < 960 && looked[i].second > 180 && looked[i].second < 540);
    }
    size_t open = 0;
    for (int i = 0; i < 40; i++) open += frame(2500, 1'000'000) != 0;   // (a GPU that stands still: no place is written before it is read)
    NEED(open <= 3);
    o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFF406080);
    for (int i = 0; i < 40; i++) frame(2500, 0);
    NEED(lines.size() == 2 && lines[1].find("there again") != std::string::npos);
    // (white again, and why: the brightness the game chose, beside the one it had; the pools cut short)
    lines.clear(), exposure = 9000, read_short = true;
    o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFFFFFFFF);
    for (int i = 0; i < 40; i++) frame(2500, 0);
    NEED(lines.size() == 1 && lines[0].find("; the game's exposure is 9e+03, and was 2.5 with a picture; what shaders read through a pointer is cut short") != std::string::npos);
    o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFF406080), exposure = 2.5f, read_short = false;
    for (int i = 0; i < 40; i++) frame(2500, 0);
    lines.clear(), drawn = false;   // (its last pass was not drawn)
    o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFFFFFFFF);
    for (int i = 0; i < 40; i++) frame(2500, 0);
    NEED(lines.size() == 1 && lines[0].find("; the game's exposure is not known, and was 2.5 with a picture") != std::string::npos && lines[0].find("cut short") == std::string::npos);
    o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFF406080);
    for (int i = 0; i < 40; i++) frame(2500, 0);
    // (an exposure that is no number, what a white that stays through each load fits: said as such, not as one that is not known)
    lines.clear(), drawn = true, exposure = NAN;
    o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFFFFFFFF);
    for (int i = 0; i < 40; i++) frame(2500, 0);
    NEED(lines.size() == 1 && lines[0].find("; the game's exposure is not a number, and was 2.5 with a picture") != std::string::npos);
    o = made(DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0xFF406080), exposure = 2.5f;
    for (int i = 0; i < 40; i++) frame(2500, 0);
    Target lost = made(DXGI_FORMAT_R11G11B10_FLOAT, 853, 480, 0);   // (a flash of the scene, the HUD's picture still there)
    lines.clear(), left_now = "2 no pipeline";
    for (int i = 0; i < 12; i++) frame(50, 2);
    held[0] = &lost, left_now = "700 no target";
    for (int i = 0; i < 10; i++) frame(50, 2);
    held[0] = &s, left_now = "";
    for (int i = 0; i < 12; i++) frame(50, 2);
    NEED(lines.size() == 1 && lines[0].find("d3d12: the 3D scene was black for 500 ms") == 0);
    NEED(lines[0].find("before it: 2 no pipeline; at its first: 700 no target") != std::string::npos);
    o.format = DXGI_FORMAT_R8_UNORM, s.d.samples = 4, held[1] = nullptr;   // (nothing here that is read)
    for (int i = 0; i < 9; i++) NEED(frame(2500, 0) == 0);
    dev.lost = true;
    for (int i = 0; i < 9; i++) NEED(frame(2500, 0) == 0);
    puts("ok");
}
'''
cpp = re.sub(r'#include "[^"]*"\n', "", (D3D / "d3d_picture_watch.cpp").read_text(encoding="utf-8"))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST.replace("@CPP@", cpp), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    for arg in ([], ["off"]):
        r = subprocess.run([str(exe), *arg], capture_output=True, text=True, timeout=60)
        need(r.returncode == 0 and "ok" in r.stdout, f"the picture {arg}: " + r.stdout + r.stderr)
need("left_lately.note(why)" in block(source("d3d_draw.cpp"), "bool left(std::atomic<int64_t>& counter, const char* why) {"),
     "a flash's line can't say what was left out")
draw = block(source("d3d_draw.cpp"), "static bool draw_one(const State& s, const Attachment color[8], const Attachment& depth, const DrawArgs& a) {")
need("if (picture_watch_looks()) exposure_look(s, *p);" in draw, "no draw tells the look the game's exposure")
need("0x73320e720a317817ull" in source("d3d_draw.cpp"), "the game's last pass is not known by its code")
widen = block(source("d3d_memory.cpp"), "void pool_widen(Opened& o, uint64_t gpu, uint64_t to) {")
need("if (!done) read_short_at = now;" in widen, "a pool whose parts stay apart is not told to the look")
print("PASS: the log says when the picture is white, black or no number, and where it became so")
