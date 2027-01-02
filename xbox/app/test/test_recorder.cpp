// The console's recorder (recorder.cpp) on a PC: a few seconds of a made picture and a made tone recorded by Windows' own encoders, and
// the file read back: its pictures, its colours, its length, and the sound where it belongs. Then what goes wrong: a folder that
// takes no file, no Media Foundation, and a recording of nothing.
//     test_recorder.exe <an empty folder> [--no-encoder-is-fine]
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "../recorder.h"

namespace fs = std::filesystem;
namespace rec = longshot_xbox::recorder;
using namespace longshot_record;

static int failures = 0;
#define CHECK(x, what) ((x) ? (void)std::printf("ok: %s\n", what) : (void)(std::printf("FAILED line %d: %s\n", __LINE__, what), failures++))

static std::mutex said_mu;
static std::string said;
static std::string taken() {
    std::lock_guard lk(said_mu);
    return said;
}
static bool tells(const char* what) { return taken().find(what) != std::string::npos; }
static rec::Setup with(const fs::path& folder, const fs::path& instead, bool mf = true) {
    rec::Setup s;
    s.folder = folder, s.instead = instead;
    s.log = [](const std::string& t) {
        std::lock_guard lk(said_mu);
        said += t + "\n", std::printf("| %s\n", t.c_str());
    };
    s.load = mf ? +[](const char* dll) -> void* { return LoadLibraryA(dll); } : +[](const char*) -> void* { return nullptr; };
    s.find = [](void* m, const char* name) -> void* { return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(m), name)); };
    return s;
}
static int64_t ticks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
static double seconds_since(int64_t t) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return double(ticks() - t) / double(f.QuadPart);
}
static int until_it_is(int state, double most) {
    const int64_t from = ticks();
    while (rec::ask(kState, nullptr) != state && seconds_since(from) < most) Sleep(5);
    return rec::ask(kState, nullptr);
}

// A picture: its left half one colour, its right half another
static std::vector<uint8_t> made_picture() {
    std::vector<uint8_t> p(kBytes);
    for (uint32_t y = 0; y < kHeight; y++)
        for (uint32_t x = 0; x < kWidth; x++) p[y * kWidth + x] = x < kWidth / 2 ? 63 : 173;
    for (uint32_t y = 0; y < kHeight / 2; y++)
        for (uint32_t x = 0; x < kWidth / 2; x++) {
            uint8_t* const c = &p[(kHeight + y) * kWidth + x * 2];
            c[0] = x < kWidth / 4 ? 102 : 42, c[1] = x < kWidth / 4 ? 240 : 26;   // (red, green)
        }
    return p;
}

/// `seconds` of it as the game does: 30 pictures a second, and from tone_from on a tone of 5.1 in buffers of 10 ms, three ahead
static void play(double seconds, double tone_from) {
    const std::vector<uint8_t> p = made_picture();
    std::vector<int16_t> tone(480 * 6);
    const int64_t from = ticks();
    int pictures = 0, buffers = 0;
    const int stream = 0;
    for (double t; (t = seconds_since(from)) < seconds; Sleep(1)) {
        if (t * 30 >= pictures) {
            pictures++;
            const Picture one{sizeof(Picture), kBytes, p.data(), ticks()};
            rec::ask(kPicture, &one);
        }
        // (as many as are due: a Sleep(1) may take 15 ms, longer than one buffer plays)
        while (t >= tone_from && (t - tone_from) * 100 >= buffers - 3) {
            for (int i = 0; i < 480; i++) {
                for (int c = 0; c < 6; c++) tone[size_t(i) * 6 + c] = 0;
                tone[size_t(i) * 6 + 2] = int16_t(12000 * std::sin((buffers * 480 + i) * 2 * 3.14159265 * 440 / 48000));
            }
            const int ahead = std::max(0, buffers - int((t - tone_from) * 100));
            rec::sound(&stream, tone.data(), 480, 6, 48000, 1, uint64_t(ahead) * 480), buffers++;
        }
    }
}

struct Read {
    int pictures = 0;
    double last = 0;
    std::vector<uint8_t> nv12;   // (the tenth's)
    LONG stride = 0;
    UINT32 w = 0, h = 0;
    std::vector<float> loud;     // (the sound, a value for each 50 ms from the file's beginning)
};
template <class T>
static void let_go(T*& p) {
    if (p) p->Release(), p = nullptr;
}
static bool read_back(const fs::path& path, Read& r) {
    IMFSourceReader* reader = nullptr;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader))) return false;
    const auto asks = [&](DWORD stream, const GUID& major, const GUID& sub) {
        IMFMediaType* t = nullptr;
        MFCreateMediaType(&t);
        t->SetGUID(MF_MT_MAJOR_TYPE, major), t->SetGUID(MF_MT_SUBTYPE, sub);
        const HRESULT hr = reader->SetCurrentMediaType(stream, nullptr, t);
        let_go(t);
        return SUCCEEDED(hr);
    };
    const DWORD video = DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), audio = DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    bool good = asks(video, MFMediaType_Video, MFVideoFormat_NV12) && asks(audio, MFMediaType_Audio, MFAudioFormat_PCM);
    for (const DWORD stream : {video, audio}) {
        while (good) {
            DWORD flags = 0;
            LONGLONG at = 0;
            IMFSample* s = nullptr;
            if (FAILED(reader->ReadSample(stream, 0, nullptr, &flags, &at, &s))) good = false;
            if (!good || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
            if (!s) continue;
            IMFMediaBuffer* b = nullptr;
            BYTE* p = nullptr;
            DWORD n = 0;
            if (SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->Lock(&p, nullptr, &n))) {
                if (stream == video) {
                    r.pictures++, r.last = double(at) / 1e7;
                    if (r.pictures == 10) r.nv12.assign(p, p + n);
                } else {
                    const auto* const v = reinterpret_cast<const int16_t*>(p);
                    for (DWORD i = 0; i + 1 < n / 2; i += 2) {
                        const size_t k = size_t((double(at) / 1e7 + i / 2 / 48000.0) * 20);
                        if (r.loud.size() <= k) r.loud.resize(k + 1);
                        r.loud[k] = std::max(r.loud[k], std::fabs(float(v[i])));
                    }
                }
                b->Unlock();
            }
            let_go(b), let_go(s);
        }
    }
    IMFMediaType* t = nullptr;
    if (SUCCEEDED(reader->GetCurrentMediaType(video, &t))) {
        MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &r.w, &r.h);
        UINT32 stride = 0;
        r.stride = SUCCEEDED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? LONG(stride) : LONG(r.w);
        let_go(t);
    }
    let_go(reader);
    return good;
}
static std::vector<fs::path> videos(const fs::path& folder) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(folder, ec)) out.push_back(e.path());
    return out;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path root = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "longshot_test_recorder";
    const bool lenient = argc > 2 && !std::strcmp(argv[2], "--no-encoder-is-fine");
    const fs::path folder = root / "videos", instead = root / "instead";
    fs::remove_all(folder), fs::remove_all(instead);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    CHECK(rec::ask(kState, nullptr) == kOff && rec::ask(kStop, nullptr) == kOff, "nothing runs at first");
    rec::setup(with(folder, instead, false));
    CHECK(rec::ask(kStart, nullptr) == kStarting && until_it_is(kFailed, 5) == kFailed && tells("is not there"),
          "without Media Foundation it fails, and says so");

    // a folder that takes none: a file is in its place
    std::ofstream(root / "in the way") << "x";
    rec::setup(with(root / "in the way", folder));
    rec::ask(kStart, nullptr);
    const int began = until_it_is(kOn, 20);
    if (began != kOn && lenient) {
        rec::finish(5000);
        std::printf("this Windows has no encoder: the video itself is not tested\n%s", failures ? "FAILED\n" : "ok\n");
        return failures;
    }
    CHECK(began == kOn, "it records into the other folder when the first takes none");
    play(4, 1);
    rec::ask(kStop, nullptr);
    rec::finish(20000);
    CHECK(rec::ask(kState, nullptr) == kOff && tells("saved: "), "it is saved");

    const std::vector<fs::path> made = videos(folder);
    CHECK(made.size() == 1 && made[0].extension() == ".mp4", "one file");
    Read r;
    if (made.size() == 1) {
        CHECK(SUCCEEDED(MFStartup(MF_VERSION)) && read_back(made[0], r), "Windows reads it");
        std::printf("%d pictures of %ux%u, the last at %.2f s, %zu KB, sound of %.2f s\n", r.pictures, r.w, r.h, r.last, size_t(fs::file_size(made[0]) >> 10), r.loud.size() / 20.0);
        CHECK(r.pictures >= 90 && r.pictures <= 122 && r.last > 3.4 && r.last < 4.2, "its pictures are as many as were given, over four seconds");
        CHECK(r.w == kWidth && r.h >= kHeight && r.h <= kHeight + 8, "its size");
        bool colours = r.nv12.size() >= size_t(r.stride) * r.h * 3 / 2;
        if (colours) {
            const uint8_t* const y = &r.nv12[size_t(r.stride) * 360];
            const uint8_t* const c = &r.nv12[size_t(r.stride) * (r.h + 180)];
            std::printf("left %d %d %d, right %d %d %d\n", y[200], c[200], c[201], y[1000], c[1000], c[1001]);
            const auto is = [](int a, int b) { return std::abs(a - b) <= 4; };
            colours = is(y[200], 63) && is(c[200], 102) && is(c[201], 240) && is(y[1000], 173) && is(c[1000], 42) && is(c[1001], 26);
        }
        CHECK(colours, "its colours are the picture's");
        size_t first = 0;
        while (first < r.loud.size() && r.loud[first] < 2000) first++;
        std::printf("the tone is heard from %.2f s on\n", first / 20.0);
        CHECK(first >= 17 && first <= 25, "the sound begins a second in, as it was played");
        bool whole = r.loud.size() > 70;
        for (size_t i = first + 1; whole && i + 6 < r.loud.size(); i++) whole = r.loud[i] > 6000 && r.loud[i] < 11000;
        if (!whole)
            for (size_t i = 0; i < r.loud.size(); i++) std::printf("%.0f%s", r.loud[i], i % 20 == 19 || i + 1 == r.loud.size() ? "\n" : " ");
        CHECK(whole, "and goes on without a hole, as loud as the game's centre on two speakers");
    }

    // a second recording in the same run, ended as the app is closed
    rec::setup(with(folder, instead));
    Sleep(1100);   // (its name has the second)
    rec::ask(kStart, nullptr);
    CHECK(until_it_is(kOn, 20) == kOn, "it records again");
    play(1, 0);
    rec::finish(20000);
    CHECK(videos(folder).size() == 2 && rec::ask(kState, nullptr) == kOff, "the app's end finishes the file");

    Sleep(1100);
    rec::ask(kStart, nullptr), until_it_is(kOn, 20);
    rec::ask(kStop, nullptr), rec::finish(20000);
    CHECK(videos(folder).size() == 2, "a recording of no picture leaves no file");
    std::printf(failures ? "FAILED\n" : "ok\n");
    return failures;
}
