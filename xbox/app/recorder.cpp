// (longshot) doc: recorder.h
#include "recorder.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "recorder_sound.h"

namespace longshot_xbox::recorder {
namespace {

namespace fs = std::filesystem;
using namespace longshot_record;

constexpr int64_t kSecond = 10'000'000;                 // (Media Foundation's time: 100 ns)
constexpr uint32_t kBitsASecond = 8'000'000, kSoundBytesASecond = 20'000;
constexpr size_t kPicturesHeld = 5, kSoundsHeld = 400;  // (7 MB at most, and a few seconds)
constexpr uint64_t kSpaceLeft = 300ull << 20;           // (the drive is not filled to its last byte: the game's saves go there too)
constexpr int64_t kPartLength = 45 * 60 * kSecond;      // (a file each 45 minutes, 2.8 GB: FAT32 takes no more than 4)
constexpr int64_t kStuck = 10 * kSecond;

template <class T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { reset(); }
    void reset() {
        if (T* const was = std::exchange(p, nullptr)) was->Release();
    }
    T** put() { return reset(), &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

std::string narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
int64_t clock_now() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
int64_t clock_100ns(int64_t ticks) {
    static const int64_t a_second = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart ? f.QuadPart : int64_t(1);
    }();
    return ticks / a_second * kSecond + ticks % a_second * kSecond / a_second;
}

// ---- Media Foundation, looked up when the first recording begins ----
struct Mf {
    decltype(&::MFStartup) startup = nullptr;
    decltype(&::MFCreateAttributes) attributes = nullptr;
    decltype(&::MFCreateMediaType) media_type = nullptr;
    decltype(&::MFCreateMemoryBuffer) memory_buffer = nullptr;
    decltype(&::MFCreateSample) sample = nullptr;
    decltype(&::MFCreateSinkWriterFromURL) sink_writer = nullptr;
};

struct Item {
    bool picture;
    int64_t at;                    // (100 ns since the recording began; of a sound, when it is heard)
    std::vector<uint8_t> nv12;
    std::vector<int16_t> sound;    // (two channels at kRecordRate)
};

struct Recorder {
    Setup with;
    std::mutex m;
    std::condition_variable work, idle;
    std::deque<Item> items;                  // (m, as the next)
    std::vector<std::vector<uint8_t>> spare;
    size_t pictures = 0;
    int left_out = 0;
    int64_t full_since = 0;
    bool wanted = false, working = false, thread = false;
    bool stuck = false;                      // (the thread is in an encoder that does not come back)
    uint64_t session = 0;
    int64_t began = 0;                       // (QueryPerformanceCounter, in 100 ns)
    std::atomic<bool> listens{false};        // (a recording takes sound)
    std::atomic<int> state{kOff};
    const void* stream = nullptr;
    int64_t stream_heard = 0;
};
Recorder& R = *new Recorder;   // (its thread may outlive what main destroys)

void log(const std::string& s) {
    if (R.with.log) R.with.log("recording: " + s);
}
std::string failed(const char* what, HRESULT hr) {
    char s[160];
    std::snprintf(s, sizeof s, "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    return s;
}

const Mf* media_foundation() {
    static Mf mf;
    static bool there = false;
    if (there) return &mf;
    void* const plat = R.with.load ? R.with.load("mfplat.dll") : nullptr;
    void* const write = R.with.load ? R.with.load("mfreadwrite.dll") : nullptr;
    const auto find = [](void* module, const char* name, auto& to) {
        to = module ? reinterpret_cast<std::remove_reference_t<decltype(to)>>(R.with.find(module, name)) : nullptr;
        if (!to) log(std::string(name) + " is not there");
        return to != nullptr;
    };
    if (!find(plat, "MFStartup", mf.startup) || !find(plat, "MFCreateAttributes", mf.attributes) ||
        !find(plat, "MFCreateMediaType", mf.media_type) || !find(plat, "MFCreateMemoryBuffer", mf.memory_buffer) ||
        !find(plat, "MFCreateSample", mf.sample) || !find(write, "MFCreateSinkWriterFromURL", mf.sink_writer))
        return nullptr;
    if (const HRESULT hr = mf.startup(MF_VERSION, MFSTARTUP_LITE); FAILED(hr)) return log(failed("MFStartup", hr)), nullptr;
    return there = true, &mf;
}

// ---- a file ----
class Video {
public:
    explicit Video(const Mf& mf) : mf_(mf) {}

    /// "" when it takes pictures and sound now; else what failed. fragments: written in pieces that are whole each, so that a game that
    /// closes in the middle leaves a video that plays
    std::string open(const fs::path& path, bool hardware, bool fragments) {
        path_ = path;
        Com<IMFAttributes> a;
        HRESULT hr = mf_.attributes(a.put(), 4);
        if (FAILED(hr)) return failed("MFCreateAttributes", hr);
        a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware);
        a->SetUINT32(MF_LOW_LATENCY, TRUE);   // (no pictures held back for the ones after: less memory)
        a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, fragments ? MFTranscodeContainerType_FMPEG4 : MFTranscodeContainerType_MPEG4);
        if (hr = mf_.sink_writer(path.c_str(), nullptr, a.p, writer_.put()); FAILED(hr)) return failed("MFCreateSinkWriterFromURL", hr);
        if (std::string why = streams(); !why.empty()) return why;
        if (hr = writer_->BeginWriting(); FAILED(hr)) return failed("BeginWriting", hr);
        return {};
    }
    HRESULT picture(const std::vector<uint8_t>& nv12, int64_t at) {
        if (last_ >= 0 && at <= last_) at = last_ + 1;   // (the encoder takes none that goes back)
        const HRESULT hr = write(video_, nv12.data(), nv12.size(), at, kSecond / kPicturesASecond);
        if (SUCCEEDED(hr)) last_ = at, pictures++;
        return hr;
    }
    /// frames of two channels from `from` on, in frames since the file began
    HRESULT sound(const int16_t* samples, size_t frames, int64_t from) {
        return write(sound_, samples, frames * 4, from * kSecond / kRecordRate, int64_t(frames) * kSecond / kRecordRate);
    }
    HRESULT silence(int64_t frames, int64_t from) {
        static const std::vector<int16_t> none(size_t(kRecordRate) * 2);
        HRESULT hr = S_OK;
        for (; frames > 0 && SUCCEEDED(hr); frames -= kRecordRate, from += kRecordRate)
            hr = sound(none.data(), size_t(std::min<int64_t>(frames, kRecordRate)), from);
        return hr;
    }
    HRESULT close() { return writer_ ? writer_->Finalize() : E_POINTER; }
    /// Which encoder the writer took, for the log
    std::string encoder() {
        Com<IMFSinkWriterEx> ex;
        if (FAILED(writer_->QueryInterface(IID_PPV_ARGS(ex.put())))) return "an encoder";
        for (DWORD i = 0; i < 8; i++) {
            GUID kind{};
            Com<IMFTransform> t;
            if (FAILED(ex->GetTransformForStream(video_, i, &kind, t.put()))) break;
            if (!IsEqualGUID(kind, MFT_CATEGORY_VIDEO_ENCODER)) continue;
            Com<IMFAttributes> a;
            UINT32 async = 0;
            if (SUCCEEDED(t->GetAttributes(a.put())) && a) a->GetUINT32(MF_TRANSFORM_ASYNC, &async);
            return async ? "the console's video hardware" : "an encoder in software";
        }
        return "an encoder";
    }
    const fs::path& path() const { return path_; }
    int pictures = 0;

private:
    std::string streams() {
        Com<IMFMediaType> out, in, sound_out, sound_in;
        for (Com<IMFMediaType>* t : {&out, &in, &sound_out, &sound_in})
            if (const HRESULT hr = mf_.media_type(t->put()); FAILED(hr)) return failed("MFCreateMediaType", hr);
        for (IMFMediaType* t : {out.p, in.p}) {
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            MFSetAttributeSize(t, MF_MT_FRAME_SIZE, kWidth, kHeight);
            MFSetAttributeRatio(t, MF_MT_FRAME_RATE, kPicturesASecond, 1);
            MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
            t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
            t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
            t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        }
        out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out->SetUINT32(MF_MT_AVG_BITRATE, kBitsASecond);
        out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
        out->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, kPicturesASecond * 2);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        in->SetUINT32(MF_MT_DEFAULT_STRIDE, kWidth);
        in->SetUINT32(MF_MT_SAMPLE_SIZE, kBytes);
        in->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
        in->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        for (IMFMediaType* t : {sound_out.p, sound_in.p}) {
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRecordRate);
            t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        }
        sound_out->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        sound_out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kSoundBytesASecond);
        sound_in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        sound_in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        sound_in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRecordRate * 4);
        HRESULT hr = writer_->AddStream(out.p, &video_);
        if (FAILED(hr)) return failed("AddStream (H.264)", hr);
        if (hr = writer_->AddStream(sound_out.p, &sound_); FAILED(hr)) return failed("AddStream (AAC)", hr);
        if (hr = writer_->SetInputMediaType(video_, in.p, nullptr); FAILED(hr)) return failed("SetInputMediaType (NV12)", hr);
        if (hr = writer_->SetInputMediaType(sound_, sound_in.p, nullptr); FAILED(hr)) return failed("SetInputMediaType (sound)", hr);
        return {};
    }
    HRESULT write(DWORD stream, const void* bytes, size_t n, int64_t at, int64_t length) {
        if (!n) return S_OK;
        Com<IMFMediaBuffer> b;
        Com<IMFSample> s;
        HRESULT hr = mf_.memory_buffer(DWORD(n), b.put());
        BYTE* to = nullptr;
        if (SUCCEEDED(hr)) hr = b->Lock(&to, nullptr, nullptr);
        if (FAILED(hr)) return hr;
        std::memcpy(to, bytes, n);
        b->Unlock(), b->SetCurrentLength(DWORD(n));
        if (hr = mf_.sample(s.put()); FAILED(hr)) return hr;
        s->AddBuffer(b.p), s->SetSampleTime(at), s->SetSampleDuration(length);
        return writer_->WriteSample(stream, s.p);
    }

    const Mf& mf_;
    fs::path path_;
    Com<IMFSinkWriter> writer_;
    DWORD video_ = 0, sound_ = 0;
    int64_t last_ = -1;
};

// ---- the thread ----
uint64_t space_left(const fs::path& folder) {
    std::error_code ec;
    const auto s = fs::space(folder, ec);
    return ec ? UINT64_MAX : uint64_t(s.available);   // (a drive that does not say: tried)
}
std::string time_text(int64_t t) {
    char s[32];
    std::snprintf(s, sizeof s, "%d:%02d", int(t / kSecond / 60), int(t / kSecond % 60));
    return s;
}

/// A recording from its beginning to its end, in as many files as it takes
class Session {
public:
    explicit Session(const Mf& mf) : mf_(mf) {
        const std::time_t t = std::time(nullptr);
        std::tm now{};
        wchar_t s[64] = L"YeetShot";
#ifdef _MSC_VER
        localtime_s(&now, &t);
#else
        if (const std::tm* const l = std::localtime(&t)) now = *l;
#endif
        std::wcsftime(s, sizeof s / sizeof *s, L"YeetShot %Y-%m-%d %H-%M-%S", &now);
        name_ = s;
    }

    /// false: no file could be begun
    bool begin() {
        for (const fs::path& folder : {R.with.folder, R.with.instead}) {
            if (folder.empty()) continue;
            std::error_code ec;
            fs::create_directories(folder, ec);
            if (space_left(folder) < kSpaceLeft) {
                log("no room in " + narrow(folder.wstring()) + " (less than 300 MB free)");
                continue;
            }
            const std::wstring part = parts_ ? L" (" + std::to_wstring(parts_ + 1) + L")" : L"";
            for (const bool hardware : {true, false}) {
                if (hardware && !hardware_) continue;
                for (const bool fragments : {true, false}) {
                    auto v = std::make_unique<Video>(mf_);
                    const fs::path path = folder / (name_ + part + L".mp4");
                    const std::string why = v->open(path, hardware, fragments);
                    if (why.empty()) {
                        log("begun: " + narrow(path.wstring()) + ", with " + v->encoder() + (fragments ? "" : ", readable only once it is finished"));
                        video_ = std::move(v), by_hardware_ = hardware, from_ = -1, parts_++;
                        clock_ = SoundClock{};
                        return true;
                    }
                    v.reset();
                    fs::remove(path, ec);   // (empty: nothing was written yet)
                    log(why + (hardware ? ", with the video hardware" : ", in software") + (fragments ? "" : ", as a plain MP4"));
                }
            }
        }
        return false;
    }

    /// false: the recording is over, it cannot go on
    bool take(const Item& item) {
        last_ = std::max(last_, item.at);
        if (item.picture && from_ >= 0 && item.at - from_ >= kPartLength && (end_file(), !begin())) return false;
        // (the file begins with its first picture: what reads it takes that one's time as 0, and the sound would come late by as long as
        // the encoder took to open. The sound handed over before it is left out)
        if (from_ < 0 && !item.picture) return true;
        if (from_ < 0) from_ = item.at;
        if (item.picture && item.at - looked_ >= 5 * kSecond) {
            looked_ = item.at;
            if (space_left(video_->path().parent_path()) < kSpaceLeft) return log("less than 300 MB are free: it ends here"), false;
        }
        HRESULT hr = item.picture ? picture(item) : sound(item);
        if (SUCCEEDED(hr)) return true;
        log(failed(item.picture ? "writing a picture" : "writing the sound", hr) + " after " + time_text(item.at));
        // (the hardware's encoder gave up: what there is stays, and the rest goes into another file by the one in software)
        end_file();
        if (!by_hardware_ || !hardware_) return false;
        hardware_ = false;
        return begin();
    }
    void end() {
        end_file();
        log("ended after " + time_text(last_));
    }

private:
    int64_t frames_at(int64_t t) const { return (t - from_) * kRecordRate / kSecond; }
    HRESULT picture(const Item& item) {
        const int64_t at = clock_.end();
        if (const int64_t n = clock_.quiet(frames_at(item.at)); n > 0)
            if (const HRESULT hr = video_->silence(n, at); FAILED(hr)) return hr;
        return video_->picture(item.nv12, std::max<int64_t>(0, item.at - from_));
    }
    HRESULT sound(const Item& item) {
        const int64_t frames = int64_t(item.sound.size() / 2), at = clock_.end();
        const SoundClock::Place p = clock_.place(frames_at(item.at), frames);
        if (const HRESULT hr = video_->silence(p.silence, at); FAILED(hr)) return hr;
        return video_->sound(item.sound.data() + p.drop * 2, size_t(frames - p.drop), at + p.silence);
    }
    void end_file() {
        if (!video_) return;
        const fs::path path = video_->path();
        const int pictures = video_->pictures;
        const HRESULT hr = video_->close();
        video_.reset();
        std::error_code ec;
        if (!pictures) {
            fs::remove(path, ec);   // (a video of no picture)
            return log("no picture came: no file is kept");
        }
        const auto bytes = fs::file_size(path, ec);
        log((FAILED(hr) ? failed("Finalize", hr) + ": the file may not be whole: " : std::string("saved: ")) + narrow(path.wstring()) + ", " +
            std::to_string(pictures) + " pictures, " + std::to_string(ec ? 0 : bytes >> 20) + " MB");
    }

    const Mf& mf_;
    std::wstring name_;
    std::unique_ptr<Video> video_;
    bool by_hardware_ = false;
    static inline bool hardware_ = true;   // (until it failed in the middle: not tried again until the next start)
    int parts_ = 0;
    int64_t from_ = 0, looked_ = 0, last_ = 0;
    SoundClock clock_;
};

/// One recording: until it is not wanted any more and what came before is written. false: it ended by itself
bool record(uint64_t number) {
    const Mf* const mf = media_foundation();
    if (!mf) return false;
    Session s(*mf);
    if (!s.begin()) return false;
    {
        std::lock_guard lk(R.m);
        if (R.wanted && R.session == number) R.state = kOn;
    }
    bool good = true;
    for (;;) {
        Item item;
        {
            std::unique_lock lk(R.m);
            R.work.wait(lk, [&] { return !R.items.empty() || !R.wanted || R.session != number; });
            if (R.session != number || R.items.empty()) break;
            item = std::move(R.items.front());
            R.items.pop_front();
            if (item.picture) R.pictures--;
        }
        good = s.take(item);
        std::lock_guard lk(R.m);
        if (item.picture) R.spare.push_back(std::move(item.nv12));
        if (!good) break;
    }
    R.listens = false;
    s.end();
    return good;
}

void thread_main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        uint64_t number = 0;
        {
            std::unique_lock lk(R.m);
            R.work.wait(lk, [] { return R.wanted; });
            number = R.session, R.working = true;
        }
        bool good = false;
        try {
            good = record(number);
        } catch (const std::exception& e) {
            log(std::string("ended: ") + e.what());
        }
        std::lock_guard lk(R.m);
        R.working = R.stuck = false;
        if (R.session == number) {   // (else another one was begun meanwhile)
            if (R.left_out) log(std::to_string(R.left_out) + " pictures were left out, the encoder was behind");
            R.wanted = false, R.listens = false;
            R.state = good ? kOff : kFailed;
            R.items.clear(), R.pictures = 0;
            R.spare.clear(), R.spare.shrink_to_fit();
        }
        R.idle.notify_all();
    }
}

int start() {
    std::lock_guard lk(R.m);
    if (R.wanted) return R.state;
    if (R.stuck) return log("the encoder of the recording before stands still yet"), int(R.state = kFailed);
    if (!R.thread) {
        try {
            std::thread(thread_main).detach();
        } catch (const std::system_error&) {
            return R.state = kFailed;
        }
        R.thread = true;
    }
    R.items.clear(), R.pictures = 0, R.left_out = 0, R.full_since = 0, R.stream = nullptr;
    R.session++, R.wanted = true, R.listens = true;
    R.began = clock_100ns(clock_now());
    R.state = kStarting;
    R.work.notify_all();
    return kStarting;
}
void stop() {
    std::lock_guard lk(R.m);
    if (!R.wanted) return;
    R.wanted = false, R.listens = false;
    R.state = kOff;
    R.work.notify_all();
}
int picture(const Picture& p) {
    std::lock_guard lk(R.m);
    if (!R.wanted || p.size < sizeof(Picture) || p.bytes != kBytes || !p.nv12) return R.state;
    const int64_t at = clock_100ns(p.at) - R.began;
    if (at < 0) return R.state;
    if (R.pictures >= kPicturesHeld) {
        R.left_out++;
        if (!R.full_since) R.full_since = at ? at : 1;
        // (an encoder that hangs cannot be stopped: the recording is given up, and its thread is left where it is)
        if (at - R.full_since > kStuck) {
            log("the encoder stands still: given up after " + time_text(at));
            R.wanted = false, R.listens = false, R.stuck = true, R.state = kFailed;
            R.items.clear(), R.pictures = 0;
        }
        return R.state;
    }
    R.full_since = 0;
    Item item{true, at, {}, {}};
    if (!R.spare.empty()) item.nv12 = std::move(R.spare.back()), R.spare.pop_back();
    try {
        item.nv12.assign(p.nv12, p.nv12 + kBytes);
        R.items.push_back(std::move(item));
    } catch (const std::bad_alloc&) {
        return R.left_out++, int(R.state);
    }
    R.pictures++;
    R.work.notify_all();
    return R.state;
}

}  // namespace

void setup(Setup with) {
    std::lock_guard lk(R.m);
    R.with = std::move(with);
}

int ask(int what, const Picture* p) {
    switch (what) {
    case kStart: return start();
    case kPicture: return p ? picture(*p) : int(R.state);
    case kStop: stop(); break;
    default: break;
    }
    return R.state;
}

void sound(const void* stream, const int16_t* samples, uint32_t frames, uint32_t channels, uint32_t rate, float volume, uint64_t ahead) {
    if (!R.listens || !rate) return;
    const int64_t now = clock_100ns(clock_now());
    try {
        Item item{false, 0, {}, sound_to_stereo(samples, frames, channels, rate, volume)};
        if (item.sound.empty()) return;
        std::lock_guard lk(R.m);
        if (!R.wanted || R.items.size() >= kSoundsHeld) return;
        // (one stream is the recording's sound, as the game has one; another takes its place once it is silent)
        if (R.stream != stream && R.stream && now - R.stream_heard < kSecond) return;
        R.stream = stream, R.stream_heard = now;
        item.at = now - R.began + int64_t(ahead * uint64_t(kSecond) / rate);
        R.items.push_back(std::move(item));
        R.work.notify_all();
    } catch (const std::bad_alloc&) {}
}

void finish(uint32_t most_ms) {
    stop();
    std::unique_lock lk(R.m);
    R.idle.wait_for(lk, std::chrono::milliseconds(most_ms), [] { return !R.working; });
}

}  // namespace longshot_xbox::recorder
