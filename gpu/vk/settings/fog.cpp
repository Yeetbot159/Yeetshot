// The game supplies its active Ground and Sky palette values. The presenting thread owns the live edits.
#include "settings/fog.h"
#include "settings/settings_apply.h"
#include "vk_internal.h"
#include "settings/fog_settings.h"

namespace mkwvk {

void fog_tick(int64_t now) {
    using namespace fog_settings;
    const auto& s = settings_now();
    static const LsSettings* consumed = nullptr;
    if (consumed != &s && s.layout == LS_SETTINGS_LAYOUT) {
        consumed = &s;
        set_from(s);
    }
    tick(now);
}

} // namespace mkwvk
