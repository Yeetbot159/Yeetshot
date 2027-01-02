// Whether this console lets an app record its picture: nothing published says so for an Xbox. Asked once for each version of the launcher (the
// answer loads the system's media parts), and written into the log at each start, so that any player's log has it.
#pragma once
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.AppRecording.h>
#include <winrt/Windows.Media.Core.h>

#include <cstdio>
#include <string>

namespace longshot_xbox {

inline std::string recording_probe() {
    namespace core = winrt::Windows::Media::Core;
    const auto refused = [](const char* of, int32_t code) {
        char s[80];
        std::snprintf(s, sizeof s, "%s: refused (0x%08x)", of, unsigned(code));
        return std::string(s);
    };
    std::string said = "recording: ";
    const auto encoders = [&](const char* name, core::CodecKind kind, const winrt::hstring& format) {
        try {
            const auto found = core::CodecQuery().FindAllAsync(kind, core::CodecCategory::Encoder, format).get();
            said += std::string(name) + " encoders " + std::to_string(found.Size());
            for (const auto& c : found) said += " (" + winrt::to_string(c.DisplayName()) + (c.IsTrusted() ? ")" : ", not trusted)");
        } catch (const winrt::hresult_error& e) {
            said += refused(name, e.code());
        }
        said += "; ";
    };
    encoders("H.264", core::CodecKind::Video, core::CodecSubtypes::VideoFormatH264());
    encoders("HEVC", core::CodecKind::Video, core::CodecSubtypes::VideoFormatHevc());
    encoders("AAC", core::CodecKind::Audio, core::CodecSubtypes::AudioFormatAac());
    try {
        if (!winrt::Windows::Foundation::Metadata::ApiInformation::IsTypePresent(L"Windows.Media.AppRecording.AppRecordingManager"))
            return said + "the system's own recorder is not there";
        const auto status = winrt::Windows::Media::AppRecording::AppRecordingManager::GetDefault().GetStatus();
        const auto why = status.Details();
        said += std::string("the system's own recorder: ") + (status.CanRecord() ? "may record" : "may not record");
        if (why.IsAnyAppBroadcasting()) said += ", an app broadcasts";
        if (why.IsAppInactive()) said += ", the app is not active";
        if (why.IsBlockedForApp()) said += ", blocked for this app";
        if (why.IsCaptureResourceUnavailable()) said += ", taken";
        if (why.IsDisabledBySystem()) said += ", off in the system";
        if (why.IsDisabledByUser()) said += ", off in the settings";
        if (why.IsGameStreamInProgress()) said += ", a game stream runs";
        if (why.IsGpuConstrained()) said += ", the GPU can not";
        return said;
    } catch (const winrt::hresult_error& e) {
        return said + refused("the system's own recorder", e.code());
    }
}

}  // namespace longshot_xbox
