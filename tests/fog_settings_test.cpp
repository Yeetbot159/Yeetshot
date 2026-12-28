// SPDX-License-Identifier: GPL-3.0-or-later
// The global Ground/Sky environment-fog edits over a sparse guest-window stand-in, without Vulkan or the game.
#define NOMINMAX
#define FOG_SETTINGS_TEST_HOOKS
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

#include "vk_api.h"

namespace mkwvk {
static uint8_t* memory;
static int64_t clock_ns;
static std::string test_area = "KokiriForest_Adult";
static unsigned writes;
static uint64_t loaded_palette;

static uint8_t* mock_base() { return memory; }
static uint64_t mock_size() { return 0x8000000000ull; }
static uint64_t mock_fog_palette_next() { return std::exchange(loaded_palette, 0); }
static int64_t mock_now() { return clock_ns; }
static const char* mock_perf(char* out, int size, int64_t[5], float[5], int* has_pose) {
    std::snprintf(out, size, "%s", test_area.c_str());
    *has_pose = 0;
    return "fixture";
}
static void mock_written(const void*, uint64_t) { writes++; }
static MkwVkHost mock;
const MkwVkHost* host = &mock;
} // namespace mkwvk

#include "settings/fog_settings.h"

namespace {
using namespace mkwvk;
using namespace mkwvk::fog_settings;

constexpr uint64_t root = resource_start + 0x10000;
constexpr uint64_t ground_child = resource_start + 0x20000;
constexpr uint64_t sky_child = resource_start + 0x30000;

template<class T> void put(uint64_t at, T value) { std::memcpy(memory + at, &value, sizeof value); }
template<class T> T get(uint64_t at) {
    T value{};
    assert(read(at, value));
    return value;
}

void commit(uint64_t at, uint64_t size) {
#ifdef _WIN32
    assert(VirtualAlloc(memory + at, size, MEM_COMMIT, PAGE_READWRITE));
#else
    assert(mprotect(memory + at, size, PROT_READ | PROT_WRITE) == 0);
#endif
}

void child_data(uint64_t address, float density) {
    put(address, layer_type);
    put(address + fields[near_density].offset, density);
    put(address + fields[far_density].offset, density * 2);
    put(address + fields[noise].offset, 0.75f);
    put(address + fields[mie].offset, 0.7f);
    put(address + fields[rayleigh].offset, 1.0f);
    put(address + fields[emission].offset, 1.6f);
    for (const auto& field : fields)
        if (field.presence) put(address + field.presence, uint8_t{1});
}

void palette_data(uint64_t root, uint64_t ground_child, uint64_t sky_child) {
    put(root, palette_type);
    put(root + 0x30, root + 0x2a8);
    put(root + 0x40, ground_child);
    put(root + 0x48, sky_child);
    put(root + 0x24c, uint8_t{1});
    put(root + 0x264, uint8_t{0});
    put(root + 0x24a, uint8_t{1});
    put(root + 0x24b, uint8_t{1});
    put(root + 0x26c, uint8_t{0});
    put(root + 0x26e, uint8_t{0});
}

} // namespace

int main() {
    using namespace mkwvk;
    using namespace mkwvk::fog_settings;

    for (const Field field : {mie, rayleigh, emission}) {
        assert(fields[field].minimum == percent_loaded && fields[field].maximum == 500);
    }
    assert(fields[absorption].minimum == absorption_loaded && fields[absorption].maximum == 30);
    assert(fields[noise].offset == 0x98 && fields[noise].presence == 0xb1);
    assert(fields[noise].minimum == optical_loaded && fields[noise].maximum == 300);
    assert(fields[near_density].minimum == density_loaded && fields[near_density].maximum == 2000);
    assert(fields[far_density].minimum == density_loaded && fields[far_density].maximum == 2000);

    mock.guest_base = mock_base;
    mock.guest_size = mock_size;
    mock.now_ns = mock_now;
    mock.perf_info = mock_perf;
    mock.mark_written = mock_written;
    mock.game_fog_palette_next = mock_fog_palette_next;
#ifdef _WIN32
    memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, mock_size(), MEM_RESERVE, PAGE_READWRITE));
    assert(memory);
#else
    void* reserved = mmap(nullptr, mock_size(), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    assert(reserved != MAP_FAILED);
    memory = static_cast<uint8_t*>(reserved);
#endif
    commit(root, 0x40000);
    child_data(ground_child, 0.25f);
    child_data(sky_child, 1.0f);
    palette_data(root, ground_child, sky_child);
    capture_root(root);
    targets = discovered;
    discovered.clear();
    assert(targets.size() == 3);

    // The master switch edits only the palette's own switch, then restores its value and non-explicit presence bit.
    master = 1;
    apply();
    assert(get<uint8_t>(root + 0x24c) == 0 && (get<uint8_t>(root + 0x264) & 1));
    assert(get<float>(ground_child + fields[near_density].offset) == 0.25f);
    master = 0;
    apply();
    assert(get<uint8_t>(root + 0x24c) == 1 && !(get<uint8_t>(root + 0x264) & 1));

    // Named presets are global and leave the stored Custom values untouched.
    const Profiles stored_custom = [] {
        Profiles value{defaults, defaults};
        value[sky][near_density] = 175;
        return value;
    }();
    Profiles less_close{defaults, defaults};
    less_close[ground][mie] = 300;
    assert(named_preset(less_close_fog_preset) == less_close);
    set_options(0, less_close_fog_preset, stored_custom);
    assert(apply_requested);
    apply();
    assert(std::abs(get<float>(ground_child + fields[mie].offset) - 2.1f) < 0.0001f);
    assert(get<float>(ground_child + fields[rayleigh].offset) == 3.0f);
    assert(get<float>(sky_child + fields[mie].offset) == 0.7f);
    selected_preset = clear_ground_preset;
    apply();
    assert(get<uint8_t>(root + 0x24a) == 0 && get<uint8_t>(root + 0x24b) == 1);
    selected_preset = clear_sky_preset;
    apply();
    assert(get<uint8_t>(root + 0x24a) == 1 && get<uint8_t>(root + 0x24b) == 0);
    selected_preset = fully_clear_preset;
    apply();
    assert(get<uint8_t>(root + 0x24a) == 0 && get<uint8_t>(root + 0x24b) == 0);
    selected_preset = games_preset;
    apply();
    assert(get<uint8_t>(root + 0x24a) == 1 && get<uint8_t>(root + 0x24b) == 1);
    set_options(0, custom_preset, stored_custom);
    assert(profiles == stored_custom);
    profiles = Profiles{defaults, defaults};

    // Layer Off is distinct from zero distance density; both overrides publish their presence bits.
    profiles[ground][enabled] = 0;
    profiles[ground][near_density] = 0;
    apply();
    assert(get<uint8_t>(root + 0x24a) == 0 && (get<uint8_t>(root + 0x26c) & 1));
    assert(get<float>(ground_child + fields[near_density].offset) == 0.0f);
    assert(get<float>(sky_child + fields[near_density].offset) == 1.0f);

    // Reset restores the layer switch, density data and their original non-explicit presence.
    profiles[ground] = defaults;
    apply();
    assert(get<float>(ground_child + fields[near_density].offset) == 0.25f);
    assert(!(get<uint8_t>(root + 0x26c) & 1));

    // Both distance densities are relative to the game's effective value, including inheritance, and never compound.
    constexpr uint64_t ground_parent = resource_start + 0x38000;
    constexpr uint64_t parent_link = resource_start + 0x3f000;
    child_data(ground_parent, 0.5f);
    put(ground_child + fields[near_density].presence, uint8_t{0});
    put(ground_child + fields[far_density].presence, uint8_t{0});
    put(ground_parent + fields[noise].offset, 1.5f);
    put(ground_child + fields[noise].presence, uint8_t{0});
    put(ground_child + 0x10, uint64_t{1});
    put(ground_child + 0x18, parent_link);
    put(ground_child + 0x20, uint32_t{7});
    put(parent_link, ground_parent);
    put(parent_link + 0xc, uint32_t{7});
    targets.clear();
    discovered.clear();
    capture_root(root);
    targets = discovered;
    discovered.clear();
    profiles[ground][near_density] = 200;
    profiles[ground][far_density] = 200;
    profiles[ground][noise] = 50;
    apply();
    assert(get<float>(ground_child + fields[near_density].offset) == 1.0f);
    assert(get<float>(ground_child + fields[far_density].offset) == 2.0f);
    assert(get<float>(ground_child + fields[noise].offset) == 0.75f);
    profiles[ground][near_density] = 0;
    profiles[ground][far_density] = 0;
    profiles[ground][noise] = 0;
    apply();
    assert(get<float>(ground_child + fields[near_density].offset) == 0.0f);
    assert(get<float>(ground_child + fields[far_density].offset) == 0.0f);
    assert(get<float>(ground_child + fields[noise].offset) == 0.0f);
    profiles[ground][noise] = 300;
    apply();
    assert(get<float>(ground_child + fields[noise].offset) == 4.5f);
    profiles[ground] = defaults;
    apply();
    assert(get<float>(ground_child + fields[near_density].offset) == 0.25f);
    assert(get<float>(ground_child + fields[far_density].offset) == 0.5f);
    assert(get<float>(ground_child + fields[noise].offset) == 0.75f);
    assert(!(get<uint8_t>(ground_child + fields[near_density].presence) & 1));
    assert(!(get<uint8_t>(ground_child + fields[far_density].presence) & 1));
    assert(!(get<uint8_t>(ground_child + fields[noise].presence) & 1));

    // Scale scattering and emission from this palette's originals. Absorption remains an absolute control.
    put(sky_child + fields[absorption].offset, 1.5f);
    profiles[sky][mie] = 50;
    profiles[sky][absorption] = 30;
    profiles[sky][emission] = 50;
    apply();
    assert(get<float>(sky_child + fields[mie].offset) == 0.35f);
    assert(get<float>(sky_child + fields[rayleigh].offset) == 0.5f);
    assert(get<float>(sky_child + fields[absorption].offset) == -1.0f);
    assert(get<float>(sky_child + fields[emission].offset) == 0.8f);
    for (const Field field : {mie, emission}) profiles[sky][field] = 500;
    apply();
    assert(get<float>(sky_child + fields[mie].offset) == 3.5f);
    assert(get<float>(sky_child + fields[rayleigh].offset) == 5.0f);
    assert(get<float>(sky_child + fields[absorption].offset) == -1.0f);
    assert(get<float>(sky_child + fields[emission].offset) == 8.0f);
    for (const Field field : {mie, absorption, emission}) profiles[sky][field] = 0;
    apply();
    assert(get<float>(sky_child + fields[mie].offset) == 0.0f);
    assert(get<float>(sky_child + fields[rayleigh].offset) == 0.0f);
    assert(get<float>(sky_child + fields[emission].offset) == 0.0f);
    assert(get<float>(sky_child + fields[absorption].offset) == 2.0f);
    for (const Field field : {mie, emission}) profiles[sky][field] = 100;
    profiles[sky][absorption] = absorption_loaded;
    apply();
    assert(get<float>(sky_child + fields[mie].offset) == 0.7f);
    assert(get<float>(sky_child + fields[rayleigh].offset) == 1.0f);
    assert(get<float>(sky_child + fields[absorption].offset) == 1.5f);
    assert(get<float>(sky_child + fields[emission].offset) == 1.6f);

    // Previous absolute values still render as they did before the update. A percentage uses the palette's originals.
    profiles[sky] = defaults;
    profiles[sky][previous_scattering] = 30;
    profiles[sky][previous_emission] = 25;
    apply();
    assert(std::abs(get<float>(sky_child + fields[mie].offset) - 1.85f) < 0.0001f);
    assert(std::abs(get<float>(sky_child + fields[rayleigh].offset) - 2.15f) < 0.0001f);
    assert(get<float>(sky_child + fields[emission].offset) == 2.5f);
    profiles[sky][mie] = 300;
    apply();
    assert(std::abs(get<float>(sky_child + fields[mie].offset) - 2.1f) < 0.0001f);
    assert(get<float>(sky_child + fields[rayleigh].offset) == 3.0f);
    assert(get<float>(sky_child + fields[emission].offset) == 2.5f);
    profiles[sky][mie] = profiles[sky][emission] = 100;
    apply();
    assert(get<float>(sky_child + fields[mie].offset) == 0.7f);
    assert(get<float>(sky_child + fields[rayleigh].offset) == 1.0f);
    assert(get<float>(sky_child + fields[emission].offset) == 1.6f);

    // A target whose identity changes after a value read is neither edited nor restored through that stale identity.
    // The final identity-check-to-write interval remains a lifetime-synchronization question for the host.
    written.clear();
    put(root + 8, uint64_t{0});
    palette_data(root, ground_child, sky_child);
    targets.clear();
    discovered.clear();
    capture_root(root);
    targets = discovered;
    discovered.clear();
    profiles = {defaults, defaults};
    profiles[sky][enabled] = 0;
    write_revalidate_hook = +[](uint64_t) {
        write_revalidate_hook = nullptr;
        put(root + 8, uint64_t{0x1234});
    };
    apply();
    assert(get<uint8_t>(root + 0x24b) == 1 && written.empty());

    put(root + 8, uint64_t{0});
    targets.clear();
    discovered.clear();
    capture_root(root);
    targets = discovered;
    discovered.clear();
    apply();
    assert(get<uint8_t>(root + 0x24b) == 0);
    profiles[sky] = defaults;
    write_revalidate_hook = +[](uint64_t) {
        write_revalidate_hook = nullptr;
        put(root + 8, uint64_t{0x5678});
    };
    apply();
    assert(get<uint8_t>(root + 0x24b) == 0);
    assert(write_revalidate_hook == nullptr);
    assert(writes > 0);

    const auto scan_on_tick = [](int64_t now) {
        clock_ns = now;
        tick(now);
        while (scan_cursor) tick(now);
    };
    Profiles clear_with_density{defaults, defaults};
    clear_with_density[ground][enabled] = 0;
    clear_with_density[ground][near_density] = 200;
    set_options(0, custom_preset, clear_with_density);
    scan_on_tick(1'000'000'000);
    scan_on_tick(1'000'000'001);
    assert(get<uint8_t>(root + 0x24a) == 0);

    // Let several former rescan intervals pass with a new palette in the same area.
    constexpr uint64_t late_root = resource_start + 0x50000;
    constexpr uint64_t late_child = resource_start + 0x60000;
    commit(late_root, 0x20000);
    child_data(late_child, 0.5f);
    palette_data(late_root, late_child, 0);
    scan_on_tick(5'000'000'000);
    assert(get<uint8_t>(late_root + 0x24a) == 1 && "a completed scan must stay idle while the area and settings agree");

    loaded_palette = late_root;
    tick(5'000'000'001);
    assert(get<uint8_t>(late_root + 0x24a) == 0 && "a late palette load must pick up the active override");
    assert(get<float>(late_child + fields[near_density].offset) == 1.0f && "the newly linked Ground Fog uses Custom density");
    assert(!scan_cursor && "a palette load must not launch another resource scan");
    const unsigned writes_after_load = writes;
    loaded_palette = late_child;
    tick(5'000'000'002);
    assert(writes == writes_after_load && !scan_cursor && "only an environment fog palette is a discovery target");

    Profiles double_density{defaults, defaults};
    double_density[ground][near_density] = 200;
    set_options(0, custom_preset, double_density);
    scan_on_tick(6'000'000'000);
    scan_on_tick(6'000'000'001);
    assert(targets.size() == 5);
    assert(get<float>(late_child + fields[near_density].offset) == 1.0f);

    constexpr uint64_t next_root = resource_start + 0x80000;
    constexpr uint64_t next_child = resource_start + 0x90000;
    commit(next_root, 0x20000);
    child_data(next_child, 0.75f);
    palette_data(next_root, next_child, 0);
    test_area = "Market_Child";
    scan_on_tick(6'300'000'000);
    scan_on_tick(6'300'000'001);
    assert(get<float>(next_child + fields[near_density].offset) == 1.5f);

    // A completed time-sliced scan can transiently miss a live palette. Keep every still-matching target so its active
    // override is not restored for one scan interval, but drop a child as soon as its palette link no longer identifies it.
    const auto complete_targets = targets;
    discovered.clear();
    finish_scan();
    assert(targets == complete_targets);
    apply();
    assert(get<float>(late_child + fields[near_density].offset) == 1.0f);
    put(late_root + 0x40, uint64_t{0});
    discovered.clear();
    finish_scan();
    assert(targets.size() == complete_targets.size() - 1);
    assert(std::ranges::find_if(targets, [](const Target& target) { return target.child == late_child; }) == targets.end());
    put(late_root + 0x40, late_child);

    int regressions = 0;
    const auto check = [&](bool pass, const char* message) {
        if (pass) return;
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++regressions;
    };

    // Two palettes can keep the same Ground layer alive over a transition. Losing the first link
    // changes which palette identifies the same child, and must not change the child's original.
    constexpr uint64_t alias_root = resource_start + 0x70000;
    commit(alias_root, 0x10000);
    const auto density_address = late_child + fields[near_density].offset;
    enum class AliasTest { after_rescan, known_alias, partial_scan, reused_address, area_change };
    for (const auto scenario : {AliasTest::after_rescan, AliasTest::known_alias,
                               AliasTest::partial_scan, AliasTest::reused_address, AliasTest::area_change}) {
        const bool partial = scenario == AliasTest::partial_scan || scenario == AliasTest::area_change;
        targets.clear();
        discovered.clear();
        written.clear();
        put(late_child + 8, uint64_t{0});
        child_data(late_child, 0.5f);
        palette_data(late_root, late_child, 0);
        palette_data(alias_root, late_child, 0);
        capture_root(late_root);
        if (!partial) capture_root(alias_root);
        finish_scan();
        selected_preset = custom_preset;
        profiles[ground][near_density] = 200;
        apply();
        assert(get<float>(density_address) == 1.0f);

        const int64_t scan_tick = scenario == AliasTest::area_change ? 12'000'000'000 : 9'000'000'000;
        if (partial) {
            tick(scan_tick);
            std::erase_if(targets, [](const Target& target) { return target.root == alias_root; });
            discovered.clear();
            capture_root(alias_root);
            scan_cursor = resource_start + 0x80000;
        }
        put(late_root + 0x40, uint64_t{0});
        if (scenario == AliasTest::after_rescan) {
            capture_root(alias_root);
            finish_scan();
            apply();
            check(get<float>(density_address) == 1.0f, "a surviving palette must not compound the density override");
        }
        if (scenario == AliasTest::reused_address) {
            child_data(late_child, 0.75f);
            put(late_child + 8, uint64_t{1});
            capture_root(alias_root);
            finish_scan();
        }
        if (scenario == AliasTest::area_change) {
            test_area = "HyruleField_Child";
            tick(scan_tick + 250'000'000);
            capture_root(alias_root);
            finish_scan();
            apply();
            check(get<float>(density_address) == 1.0f, "restarting a scan on area change must not compound the override");
        }
        selected_preset = games_preset;
        if (scenario == AliasTest::partial_scan) tick(scan_tick + 250'000'000);
        else apply();
        if (scenario == AliasTest::reused_address)
            check(get<float>(density_address) == 0.75f, "an alias must not restore into a replacement at the same address");
        else
            check(get<float>(density_address) == 0.5f, "Game's must restore the original through a surviving palette");
    }

#ifdef _WIN32
    assert(VirtualFree(memory, 0, MEM_RELEASE));
#else
    assert(munmap(memory, mock_size()) == 0);
#endif
    {   // (the Fog page's rows of the game's snapshot, as both back ends read them)
        static LsSettings row{};
        for (int* v : {&row.fog_ground_enabled, &row.fog_sky_enabled, &row.fog_ground_noise, &row.fog_sky_noise,
                       &row.fog_ground_scattering, &row.fog_sky_scattering, &row.fog_ground_emission, &row.fog_sky_emission}) *v = -1;
        for (int* v : {&row.fog_ground_near_density, &row.fog_sky_near_density, &row.fog_ground_far_density, &row.fog_sky_far_density,
                       &row.fog_ground_scattering_percent, &row.fog_sky_scattering_percent, &row.fog_ground_emission_percent,
                       &row.fog_sky_emission_percent}) *v = density_loaded;
        row.fog_ground_absorption = row.fog_sky_absorption = absorption_loaded;
        set_from(row);
        check(!overrides(), "the Fog page as it comes changes nothing");
        row.fog_volumetric_off = 1;
        set_from(row);
        check(overrides() && master == 1, "Disable volumetric fog is taken from the snapshot");
        row.fog_volumetric_off = 0, row.fog_preset = custom_preset, row.fog_sky_far_density = 40;
        set_from(row);
        check(master == 0 && active_profiles()[sky][far_density] == 40 && active_profiles()[ground] == defaults,
              "a layer's row reaches its own layer");
    }
    if (regressions) return 1;
    std::puts("PASS: fog master, Ground/Sky overrides, restoration and stale targets");
}
