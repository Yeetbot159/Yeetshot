// The platform table for the game module (host/uwp/uwp_platform.h): xbox/app/platform.h.
#include "platform.h"

#include <windows.h>
#include <xaudio2.h>

#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Graphics.Display.Core.h>
#include <winrt/Windows.System.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <new>
#include <optional>
#include <vector>

#include "dcomp_shim.h"
#include "gamepad_keys.h"
#include "hdr_mode.h"
#include "recorder.h"
#include "speakers.h"
#include "waited_call.h"

namespace longshot_xbox {

namespace {

using namespace winrt;
using winrt::Windows::UI::Core::CoreDispatcherPriority;
namespace wgi = winrt::Windows::Gaming::Input;

winrt::Windows::UI::Core::CoreWindow g_window{nullptr};
PlatformPaths g_paths;
std::function<void(const std::string&)> g_note, g_log;   // (the page and launcher.log; launcher.log alone)
volatile uint8_t g_keys[256];
std::atomic<bool> g_picture_lost{false};   // (platform_on_picture_lost)
std::atomic<int> g_width{1920}, g_height{1080}, g_refresh_mhz{0};
std::mutex g_events_mu;
std::deque<LongshotUwpEvent> g_events;
LongshotUwpPlatform g_table{};

void push(int type, int a = 0, int b = 0) {
    std::lock_guard lk(g_events_mu);
    if (g_events.size() < 1024) g_events.push_back({type, a, b});
}

std::wstring widen(const char* s) {
    if (!s || !*s) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

std::string narrow(std::wstring_view w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// (WinRT's window, clipboard and launcher calls belong on the window's thread: run there, waited for 5 s at most. f captures by
// value: waited_call.h)
template <class R>
std::optional<R> on_window_thread(std::function<R()> f) {
    if (!g_window) return std::nullopt;
    try {
        auto d = g_window.Dispatcher();
        if (d.HasThreadAccess()) return f();
        return call_waited<R>([&d](std::function<void()> run) { d.RunAsync(CoreDispatcherPriority::Normal, [run] { run(); }); },
                              std::move(f), std::chrono::seconds(5));
    } catch (...) { return std::nullopt; }
}

// (the TV's refresh as the console sends it, 59.94 or 119.88 Hz; 0 stays where there is no such answer. The window's thread)
void read_refresh() {
    try {
        const auto hdmi = winrt::Windows::Graphics::Display::Core::HdmiDisplayInformation::GetForCurrentView();
        const auto mode = hdmi ? hdmi.GetCurrentDisplayMode() : nullptr;
        if (const double hz = mode ? mode.RefreshRate() : 0; hz > 1 && hz < 1000) g_refresh_mhz = int(hz * 1000 + 0.5);
    } catch (...) {}
}

// ---- the table's callbacks ----

void window_size(int* w, int* h) { *w = g_width, *h = g_height; }
int refresh_mhz() { return g_refresh_mhz; }

int poll_event(LongshotUwpEvent* out) {
    std::lock_guard lk(g_events_mu);
    if (g_events.empty()) return 0;
    *out = g_events.front();
    g_events.pop_front();
    return 1;
}

int clipboard_get(char* out, size_t size) {
    using winrt::Windows::Foundation::AsyncStatus;
    using Text = winrt::Windows::Foundation::IAsyncOperation<winrt::hstring>;
    // (the text is asked for on the window's thread and waited for here: that thread may have to run for it to come)
    auto asked = on_window_thread<Text>([]() -> Text {
        auto content = winrt::Windows::ApplicationModel::DataTransfer::Clipboard::GetContent();
        if (!content.Contains(winrt::Windows::ApplicationModel::DataTransfer::StandardDataFormats::Text())) return nullptr;
        return content.GetTextAsync();
    });
    if (!size || !asked || !*asked) return 0;
    std::string text;
    try {
        for (int i = 0; i < 100 && asked->Status() == AsyncStatus::Started; ++i) Sleep(20);
        if (asked->Status() == AsyncStatus::Completed) text = narrow(asked->GetResults());
    } catch (...) {}
    if (text.empty()) return 0;
    snprintf(out, size, "%s", text.c_str());
    return 1;
}

void clipboard_set(const char* utf8) {
    std::wstring w = widen(utf8);
    on_window_thread<bool>([w] {
        winrt::Windows::ApplicationModel::DataTransfer::DataPackage p;
        p.SetText(w);
        winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(p);
        return true;
    });
}

void open_uri(const char* utf8) {
    std::wstring w = widen(utf8);
    on_window_thread<bool>([w] {
        winrt::Windows::System::Launcher::LaunchUriAsync(winrt::Windows::Foundation::Uri(w));
        return true;
    });
}

void log_line(const char* utf8) {
    OutputDebugStringA(utf8);
    OutputDebugStringA("\n");
}

// (the table's: the game's status lines, and a failure of its sound. Any thread)
void log_kept(const char* utf8) {
    if (!utf8) return;
    log_line(utf8);
    if (g_log) g_log(utf8);
}

// ---- HDR10 on the TV, as the renderer wants it (dcomp_shim.h HdrScreen, hdr_mode.h) ----
namespace wgdc = winrt::Windows::Graphics::Display::Core;
hdr::Screen g_hdr;

hdr::Mode hdr_mode(const wgdc::HdmiDisplayMode& m) {
    return {m.ResolutionWidthInRawPixels(), m.ResolutionHeightInRawPixels(), m.RefreshRate(),
            m.ColorSpace() == wgdc::HdmiDisplayColorSpace::BT2020, m.IsSmpte2084Supported()};
}
// (the TV's HDR10 mode of the size and refresh it has now; null: none. The window's thread, as the next)
wgdc::HdmiDisplayMode hdr_find(const wgdc::HdmiDisplayInformation& hdmi, bool say) {
    const auto now = hdmi ? hdmi.GetCurrentDisplayMode() : nullptr;
    if (!now) return nullptr;
    std::vector<wgdc::HdmiDisplayMode> modes;
    std::vector<hdr::Mode> plain;
    int of_hdr = 0;
    for (const auto& m : hdmi.GetSupportedDisplayModes()) modes.push_back(m), plain.push_back(hdr_mode(m)), of_hdr += plain.back().bt2020 && plain.back().pq;
    const hdr::Mode is = hdr_mode(now);
    const int at = hdr::pick(plain, is);
    if (say) {
        char line[200];
        std::snprintf(line, sizeof line, "HDR: the TV is at %ux%u, %.3f Hz; the console lists %zu modes, %d of them HDR10%s", is.width, is.height,
                      is.hz, modes.size(), of_hdr, at < 0 ? ", none of this size and refresh" : "");
        log_kept(line);
    }
    return at < 0 ? nullptr : modes[size_t(at)];
}
// (asks the console for what is wanted now, and does not wait for the TV: that can take seconds)
void hdr_ask() {
    using winrt::Windows::Foundation::AsyncStatus;
    const bool on = g_hdr.wanted();
    const int number = g_hdr.asked(on ? hdr::HdrScreen::asked : hdr::HdrScreen::offered);
    try {
        const auto hdmi = wgdc::HdmiDisplayInformation::GetForCurrentView();
        if (!on) {
            if (hdmi) hdmi.SetDefaultDisplayModeAsync();
            return log_kept("HDR: the TV is given its own mode back");
        }
        const auto mode = hdr_find(hdmi, true);
        if (!mode) return void(g_hdr.ended(number, hdr::HdrScreen::none));
        hdmi.RequestSetCurrentDisplayModeAsync(mode, wgdc::HdmiDisplayHdrOption::Eotf2084).Completed([number](const auto& op, AsyncStatus s) {
            bool there = false;
            try { there = s == AsyncStatus::Completed && op.GetResults(); } catch (...) {}
            if (g_hdr.ended(number, there ? hdr::HdrScreen::on : hdr::HdrScreen::refused))
                log_kept(there ? "HDR: the TV is in its HDR10 mode" : "HDR: the console refused the TV's HDR10 mode");
        });
    } catch (winrt::hresult_error const& e) {
        char line[96];
        std::snprintf(line, sizeof line, "HDR: the TV could not be asked (0x%08X)", unsigned(e.code().value));
        if (g_hdr.ended(number, hdr::HdrScreen::refused)) log_kept(line);
    } catch (...) { g_hdr.ended(number, hdr::HdrScreen::refused); }
}
void hdr_post() {
    try {
        if (g_window) g_window.Dispatcher().RunAsync(CoreDispatcherPriority::Normal, [] { hdr_ask(); });
    } catch (...) {}
}
hdr::HdrScreen display_hdr(int want) {
    if (want >= 0 && g_hdr.want(want != 0)) hdr_post();
    return g_hdr.now();
}

void message(const char* title, const char* utf8) {
    log_line(utf8);
    if (g_note) g_note(std::string(title && *title ? title : "YeetShot") + ": " + (utf8 ? utf8 : ""));
}

// ---- sound: one XAudio2 source voice per stream ----

struct Stream : IXAudio2VoiceCallback {
    IXAudio2SourceVoice* voice = nullptr;
    std::atomic<int> queued{0};
    uint32_t rate = 0, channels = 0;       // (for the recording: recorder.h)
    std::atomic<float> volume{1};
    std::mutex drain_mutex;
    std::condition_variable drained;
    void STDMETHODCALLTYPE OnBufferEnd(void* ctx) override {
        auto* job = static_cast<std::pair<void (*)(void*), void*>*>(ctx);
        if (job) {
            if (job->first) job->first(job->second);
            delete job;
        }
        {
            std::lock_guard lk(drain_mutex);
            --queued;
        }
        drained.notify_all();
    }
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnStreamEnd() override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) override {}
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) override {}
};

IXAudio2* g_xaudio = nullptr;
IXAudio2MasteringVoice* g_master = nullptr;
std::mutex g_audio_mutex;

void log_audio_failure(const char* operation, HRESULT result) {
    char line[128];
    std::snprintf(line, sizeof(line), "audio: %s failed (0x%08lx)", operation, static_cast<unsigned long>(result));
    static std::atomic<int> left{8};   // (every buffer can fail the same way)
    if (left > 0 && left-- > 0) log_kept(line);
    else log_line(line);
}

// (the game's 5.1 on what the console has: speakers.h. Said in the log, which is how a report tells which it was)
void set_speakers(IXAudio2SourceVoice* voice) {
    XAUDIO2_VOICE_DETAILS d{};
    g_master->GetVoiceDetails(&d);
    DWORD mask = 0;
    g_master->GetChannelMask(&mask);   // (failed: 0, two speakers are a TV's then)
    float matrix[6 * kMostSpeakers];
    const bool ours = speaker_matrix(d.InputChannels, mask, matrix);
    if (const HRESULT r = ours ? voice->SetOutputMatrix(g_master, 6, d.InputChannels, matrix) : S_OK; FAILED(r))
        log_audio_failure("SetOutputMatrix", r);
    char line[128];
    std::snprintf(line, sizeof line, "audio: the game's 5.1 on the console's %u speakers (mask %#lx)%s", unsigned(d.InputChannels),
                  static_cast<unsigned long>(mask), ours ? "" : ", mixed by Windows");
    log_kept(line);
}

void* audio_open(uint32_t rate, uint32_t channels, uint32_t bits) {
    if (!rate || rate > 192000 || !channels || channels > 8 || bits != 16) return nullptr;
    {
        std::lock_guard lk(g_audio_mutex);
        if (!g_xaudio) {
            const HRESULT created = XAudio2Create(&g_xaudio, 0, XAUDIO2_DEFAULT_PROCESSOR);
            if (FAILED(created)) {
                log_audio_failure("XAudio2Create", created);
                g_xaudio = nullptr;
                return nullptr;
            }
        }
        if (!g_master) {
            const HRESULT created = g_xaudio->CreateMasteringVoice(&g_master);
            if (FAILED(created) || !g_master) {
                if (FAILED(created)) log_audio_failure("CreateMasteringVoice", created);
                if (g_master) g_master->DestroyVoice();
                g_master = nullptr;
                g_xaudio->Release();
                g_xaudio = nullptr;
                return nullptr;
            }
        }
    }
    WAVEFORMATEX f{WAVE_FORMAT_PCM, WORD(channels), rate, rate * channels * bits / 8, WORD(channels * bits / 8), WORD(bits), 0};
    auto* s = new (std::nothrow) Stream;
    if (!s) return nullptr;
    s->rate = rate, s->channels = channels;
    HRESULT result = g_xaudio->CreateSourceVoice(&s->voice, &f, 0, XAUDIO2_DEFAULT_FREQ_RATIO, s);
    if (FAILED(result)) {
        log_audio_failure("CreateSourceVoice", result);
        delete s;
        return nullptr;
    }
    if (channels == 6) set_speakers(s->voice);
    result = s->voice->Start();
    if (FAILED(result)) {
        log_audio_failure("source voice Start", result);
        s->voice->DestroyVoice();
        delete s;
        return nullptr;
    }
    return s;
}

int audio_submit(void* stream, const void* data, uint32_t bytes, void (*done)(void*), void* ctx) {
    if (!stream || !data || !bytes || !done) return 0;
    auto* s = static_cast<Stream*>(stream);
    auto* job = new (std::nothrow) std::pair<void (*)(void*), void*>(done, ctx);
    if (!job) return 0;
    XAUDIO2_BUFFER b{};
    b.AudioBytes = bytes;
    b.pAudioData = static_cast<const BYTE*>(data);
    b.pContext = job;
    const uint32_t frames = bytes / (2 * s->channels);
    recorder::sound(s, static_cast<const int16_t*>(data), frames, s->channels, s->rate, s->volume, uint64_t(std::max(s->queued.load(), 0)) * frames);
    ++s->queued;
    const HRESULT result = s->voice->SubmitSourceBuffer(&b);
    if (FAILED(result)) {
        --s->queued;
        delete job;
        log_audio_failure("SubmitSourceBuffer", result);
        return 0;
    }
    return 1;
}

void audio_reset(void* stream) {
    if (!stream) return;
    auto* s = static_cast<Stream*>(stream);
    const HRESULT stopped = s->voice->Stop();
    const HRESULT flushed = s->voice->FlushSourceBuffers();
    const HRESULT started = s->voice->Start();
    if (FAILED(stopped) || FAILED(flushed) || FAILED(started)) {
        if (FAILED(stopped)) log_audio_failure("source voice Stop", stopped);
        if (FAILED(flushed)) log_audio_failure("FlushSourceBuffers", flushed);
        if (FAILED(started)) log_audio_failure("source voice Start", started);
        return;
    }
    std::unique_lock lk(s->drain_mutex);
    if (!s->drained.wait_for(lk, std::chrono::seconds(5), [s] { return s->queued.load() == 0; }))
        log_line("audio: source voice buffers did not drain after reset; keeping the stream alive");
}

void audio_volume(void* stream, float v) {
    if (!stream) return;
    static_cast<Stream*>(stream)->volume = v;
    const HRESULT result = static_cast<Stream*>(stream)->voice->SetVolume(v);
    if (FAILED(result)) log_audio_failure("source voice SetVolume", result);
}

void audio_close(void* stream) {
    if (!stream) return;
    auto* s = static_cast<Stream*>(stream);
    audio_reset(s);
    if (s->queued.load() != 0) return;
    s->voice->DestroyVoice();
    delete s;
}

// ---- gamepads (Windows.Gaming.Input, and the window's key events until it shows a press: gamepad_keys.h) ----

int read_gaming_input(uint32_t user_index, LongshotUwpGamepad* out) {
    if (!out) return 0;
    std::memset(out, 0, sizeof *out);
    try {
        auto pads = wgi::Gamepad::Gamepads();
        if (user_index >= pads.Size()) return 0;
        auto pad = pads.GetAt(user_index);
        auto r = pad.GetCurrentReading();
        out->connected = 1;
        uint32_t b = 0;
        auto held = [&](wgi::GamepadButtons btn) { return (r.Buttons & btn) != wgi::GamepadButtons::None; };
        if (held(wgi::GamepadButtons::DPadUp)) b |= 0x0001;
        if (held(wgi::GamepadButtons::DPadDown)) b |= 0x0002;
        if (held(wgi::GamepadButtons::DPadLeft)) b |= 0x0004;
        if (held(wgi::GamepadButtons::DPadRight)) b |= 0x0008;
        if (held(wgi::GamepadButtons::Menu)) b |= 0x0010;
        if (held(wgi::GamepadButtons::View)) b |= 0x0020;
        if (held(wgi::GamepadButtons::LeftThumbstick)) b |= 0x0040;
        if (held(wgi::GamepadButtons::RightThumbstick)) b |= 0x0080;
        if (held(wgi::GamepadButtons::LeftShoulder)) b |= 0x0100;
        if (held(wgi::GamepadButtons::RightShoulder)) b |= 0x0200;
        if (held(wgi::GamepadButtons::A)) b |= 0x1000;
        if (held(wgi::GamepadButtons::B)) b |= 0x2000;
        if (held(wgi::GamepadButtons::X)) b |= 0x4000;
        if (held(wgi::GamepadButtons::Y)) b |= 0x8000;
        out->buttons = b;
        out->left_trigger = (uint8_t)(std::clamp(r.LeftTrigger, 0.0, 1.0) * 255.0);
        out->right_trigger = (uint8_t)(std::clamp(r.RightTrigger, 0.0, 1.0) * 255.0);
        out->thumb_lx = (int16_t)(std::clamp(r.LeftThumbstickX, -1.0, 1.0) * 32767.0);
        out->thumb_ly = (int16_t)(std::clamp(r.LeftThumbstickY, -1.0, 1.0) * 32767.0);
        out->thumb_rx = (int16_t)(std::clamp(r.RightThumbstickX, -1.0, 1.0) * 32767.0);
        out->thumb_ry = (int16_t)(std::clamp(r.RightThumbstickY, -1.0, 1.0) * 32767.0);
        return 1;
    } catch (...) {
        return 0;
    }
}

int gamepad_read(uint32_t user_index, LongshotUwpGamepad* out) {
    if (!out) return 0;
    if (g_picture_lost) return std::memset(out, 0, sizeof *out), 0;   // (nobody plays what they cannot see)
    const bool worked = g_gamepads.reader_works(), played = g_gamepads.keys_played();
    const int r = g_gamepads.choose(user_index, read_gaming_input(user_index, out), *out, g_keys);
    if (g_note && !worked && g_gamepads.reader_works()) g_note("Controller: the game reads it (Windows.Gaming.Input).");
    if (g_note && !played && g_gamepads.keys_played())
        g_note("Controller: Windows.Gaming.Input shows no press, so the game gets the window's button events.");
    return r;
}

void gamepad_rumble(uint32_t user_index, uint16_t left_motor, uint16_t right_motor) {
    platform_motors(user_index, left_motor, right_motor, 0, 0);
}

}  // namespace

void platform_motors(uint32_t user_index, uint16_t left, uint16_t right, uint16_t left_trigger, uint16_t right_trigger) {
    try {
        auto pads = wgi::Gamepad::Gamepads();
        if (user_index >= pads.Size()) return;
        wgi::GamepadVibration vib{};
        vib.LeftMotor = double(left) / 65535.0;
        vib.RightMotor = double(right) / 65535.0;
        vib.LeftTrigger = double(left_trigger) / 65535.0;
        vib.RightTrigger = double(right_trigger) / 65535.0;
        pads.GetAt(user_index).Vibration(vib);
    } catch (...) {}
}

void platform_set_log(std::function<void(const std::string&)> log) { g_log = std::move(log); }

const LongshotUwpPlatform* platform_init(winrt::Windows::UI::Core::CoreWindow const& window, const PlatformPaths& paths, uint32_t model,
                                         uint64_t memory_limit, std::function<void(const std::string&)> note) {
    g_window = window;
    g_paths = paths;
    g_note = std::move(note);
    // (asked on the window's thread: Play runs on another, where a view's calls only throw)
    on_window_thread<bool>([window] {
        read_refresh();
        const double scale = winrt::Windows::Graphics::Display::DisplayInformation::GetForCurrentView().RawPixelsPerViewPixel();
        const auto b = window.Bounds();
        if (const int w = int(b.Width * scale), h = int(b.Height * scale); w > 0 && h > 0) g_width = w, g_height = h;
        // (whether the HDR row has anything to offer on this TV. Nothing is asked of it yet)
        const bool hdr10 = hdr_find(winrt::Windows::Graphics::Display::Core::HdmiDisplayInformation::GetForCurrentView(), false) != nullptr;
        g_hdr.asked(hdr10 ? hdr::HdrScreen::offered : hdr::HdrScreen::none);
        return true;
    });
    dcomp::set_display_hdr(display_hdr);
    dcomp::set_recorder(recorder::ask);
    g_table.version = LONGSHOT_UWP_PLATFORM_VERSION;
    g_table.window_size = window_size;
    g_table.refresh_mhz = refresh_mhz;
    g_table.create_vk_surface = dcomp::create_vk_surface;   // (Dozen's, on no window: its swap chain comes back through DComp)
    g_table.poll_event = poll_event;
    g_table.keys = g_keys;
    g_table.gamepad_read = gamepad_read;
    g_table.gamepad_rumble = gamepad_rumble;
    g_table.clipboard_get = clipboard_get;
    g_table.clipboard_set = clipboard_set;
    g_table.open_uri = open_uri;
    g_table.message = message;
    g_table.log = log_kept;
    g_table.audio_open = audio_open;
    g_table.audio_submit = audio_submit;
    g_table.audio_reset = audio_reset;
    g_table.audio_volume = audio_volume;
    g_table.audio_close = audio_close;
    g_table.local_folder = g_paths.local_folder.c_str();
    g_table.game_folder = g_paths.game_folder.c_str();
    g_table.work_folder = g_paths.work_folder.c_str();
    g_table.model = model;
    g_table.memory_limit = memory_limit;
    return &g_table;
}

void platform_on_key(unsigned vk, bool down) {
    if (g_picture_lost) return;
    if (vk < 256) g_keys[vk] = down ? 1 : 0;
    if (down) g_gamepads.key_down(vk);
}
void platform_on_char(uint32_t c) { push(LONGSHOT_UWP_EV_TEXT, int(c)); }
void platform_on_resize(int w, int h) {
    g_width = w, g_height = h;
    read_refresh();
    push(LONGSHOT_UWP_EV_RESIZE, w, h);
}
void platform_on_focus(bool f) {
    if (!f)
        for (auto& k : g_keys) k = 0;
    push(LONGSHOT_UWP_EV_FOCUS, f ? 1 : 0);
}
void platform_on_suspend() {
    for (uint32_t i = 0; i < 4; ++i) gamepad_rumble(i, 0, 0);   // (the game is frozen next, with its motors as they are)
    for (auto& k : g_keys) k = 0;                               // (and a button let go meanwhile sends no event)
    push(LONGSHOT_UWP_EV_SUSPEND);
    recorder::finish(2500);   // (the console gives some seconds: the video is whole, also if the app is never resumed)
}
void platform_on_resume() {
    if (g_hdr.wanted()) hdr_post();   // (another app, or the console's own pages, may have had the TV in another mode meanwhile)
    push(LONGSHOT_UWP_EV_RESUME);
}
void platform_on_close(bool again) {
    if (g_hdr.close()) hdr_post();   // (the TV's own mode again, for what the console shows next)
    push(LONGSHOT_UWP_EV_CLOSE, again ? 1 : 0);
    recorder::finish(2500);
}
void platform_window(winrt::Windows::UI::Core::CoreWindow const& window) { g_window = window; }
void platform_restart() {
    using winrt::Windows::ApplicationModel::Core::AppRestartFailureReason;
    using winrt::Windows::ApplicationModel::Core::CoreApplication;
    using winrt::Windows::Foundation::AsyncStatus;
    using Answer = winrt::Windows::Foundation::IAsyncOperation<AppRestartFailureReason>;
    int why = -1;   // (no answer)
    try {
        const auto asked = on_window_thread<Answer>([]() -> Answer { return CoreApplication::RequestRestartAsync(L""); });
        if (asked && *asked) {
            for (int i = 0; i < 250 && asked->Status() == AsyncStatus::Started; ++i) Sleep(20);
            if (asked->Status() == AsyncStatus::Completed) why = int(asked->GetResults());
        }
    } catch (...) {}
    log_kept(("The console did not start YeetShot again (" + std::to_string(why) + "): it only closes.").c_str());
}
void platform_on_picture_lost() {
    g_picture_lost = true;
    recorder::ask(longshot_record::kStop, nullptr);
    for (auto& k : g_keys) k = 0;
    for (uint32_t i = 0; i < 4; ++i) gamepad_rumble(i, 0, 0);
    std::lock_guard lk(g_audio_mutex);
    if (g_master) g_master->SetVolume(0);
}

}  // namespace longshot_xbox
