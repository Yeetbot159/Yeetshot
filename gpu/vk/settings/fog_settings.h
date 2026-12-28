#pragma once

// The Fog page's state and live environment-palette edits. Included once by settings/fog.cpp; the game-free fixture
// includes the same implementation over a sparse host stand-in.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mkwvk::fog_settings {

enum Layer : size_t { ground, sky, layer_count };
enum Field : size_t {
    enabled, near_density, far_density, noise, mie, rayleigh, absorption, emission,
    previous_scattering, previous_emission, field_count
};

constexpr int density_loaded = -10;
constexpr int optical_loaded = -1;
constexpr int percent_loaded = -10;
constexpr int percent_max = 500;
constexpr int absorption_loaded = -11;
constexpr int less_close_scattering_percent = 300;
struct FieldSpec {
    uint64_t offset, presence;
    int minimum, maximum;
    double fine;
};
constexpr FieldSpec fields[] = {
    {0, 0, -1, 1, 0},
    {0x8c, 0xa9, density_loaded, 2000, 0.1},
    {0x68, 0xac, density_loaded, 2000, 0.1},
    {0x98, 0xb1, optical_loaded, 300, 0.01},
    {0x88, 0xaf, percent_loaded, percent_max, 0.01},
    {0x9c, 0xb2, percent_loaded, percent_max, 0.01},
    {0x48, 0xb3, absorption_loaded, 30, 0.1},
    {0x64, 0xb5, percent_loaded, percent_max, 0.01},
    // Profile inputs only. They write the same palette fields as the corresponding percentage inputs.
    {0, 0, optical_loaded, 50, 0},
    {0, 0, optical_loaded, 50, 0},
};
static_assert(std::size(fields) == field_count);

using Profile = std::array<int, field_count>;
constexpr Profile defaults = [] {
    Profile profile{};
    for (size_t i = 0; i < profile.size(); ++i) profile[i] = fields[i].minimum;
    return profile;
}();

using Profiles = std::array<Profile, layer_count>;
enum Preset : int {
    games_preset,
    less_close_fog_preset,
    clear_ground_preset,
    clear_sky_preset,
    fully_clear_preset,
    custom_preset,
    preset_count,
};

int master = 0;
int selected_preset = games_preset;
Profiles profiles{defaults, defaults};
std::string area;
bool apply_requested = false;
bool options_changed = false;

// Only the presenting thread changes an override. The game has already selected the active Custom profile.
void set_options(int disable, int preset, const Profiles& custom) {
    if (master == disable && selected_preset == preset && profiles == custom) return;
    master = disable;
    selected_preset = preset;
    profiles = custom;
    apply_requested = true;
    options_changed = true;
}

// The Fog page's rows of the game's snapshot (LsSettings), for both back ends (settings/fog.cpp, gpu/d3d12/d3d_fog.cpp)
template<class Settings> void set_from(const Settings& s) {
    const Profiles custom{{
        {s.fog_ground_enabled, s.fog_ground_near_density, s.fog_ground_far_density, s.fog_ground_noise,
         s.fog_ground_scattering_percent, percent_loaded, s.fog_ground_absorption,
         s.fog_ground_emission_percent, s.fog_ground_scattering, s.fog_ground_emission},
        {s.fog_sky_enabled, s.fog_sky_near_density, s.fog_sky_far_density, s.fog_sky_noise,
         s.fog_sky_scattering_percent, percent_loaded, s.fog_sky_absorption, s.fog_sky_emission_percent,
         s.fog_sky_scattering, s.fog_sky_emission},
    }};
    set_options(s.fog_volumetric_off, s.fog_preset, custom);
}

// The fixture changes a target after a field read to prove the immediate identity checks below reject it. The real
// game can still change it after that final check; closing that interval needs synchronization with resource lifetime.
#ifdef FOG_SETTINGS_TEST_HOOKS
inline void (*write_revalidate_hook)(uint64_t) = nullptr;
#endif
inline void before_write_revalidate(uint64_t address) {
#ifdef FOG_SETTINGS_TEST_HOOKS
    if (write_revalidate_hook) write_revalidate_hook(address);
#else
    (void)address;
#endif
}

template<class T> bool read(uint64_t address, T& out) {
    // fog_tick runs on the presenting thread while the game's resource threads can free or reuse palette storage.
    // The guest window itself lives for the process, so keep guest offsets rather than host pointers and let a failed
    // or changed Target::matches() reject storage whose resource identity changed during a transition.
    if (!host || !host->guest_base || !host->guest_size) return false;
    const auto size = host->guest_size();
    if (size < sizeof(T) || address > size - sizeof(T)) return false;
#ifdef _WIN32
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), host->guest_base() + address, &out, sizeof(T), &got) && got == sizeof(T);
#else
    // On Linux the guest window is one readable mapping; returned pages read as zero (host/hos_main.c).
    std::memcpy(&out, host->guest_base() + address, sizeof(T));
    return true;
#endif
}

template<class T> bool write(uint64_t address, const T& value) {
    if (!host || !host->guest_base || !host->guest_size) return false;
    const auto size = host->guest_size();
    if (size < sizeof(T) || address > size - sizeof(T)) return false;
    auto* target = host->guest_base() + address;
#ifdef _WIN32
    SIZE_T wrote = 0;
    if (!WriteProcessMemory(GetCurrentProcess(), target, &value, sizeof(T), &wrote) || wrote != sizeof(T)) return false;
#else
    std::memcpy(target, &value, sizeof(T));
#endif
    if (host->mark_written) host->mark_written(target, sizeof(T));
    return true;
}

double multiplier_value(int position) { return double(std::clamp(position, 0, 2000)) / 100; }

constexpr uint64_t guest_end = 0x8000000000ull;
constexpr uint64_t resource_start = guest_end - 0x100000000ull;
constexpr uint64_t palette_type = 0x84c12f90;
constexpr uint64_t layer_type = 0x84c133e0;

enum class TargetKind { palette, ground, sky };
struct Target {
    using Header = std::array<uint64_t, 7>;
    uint64_t root = 0, child = 0, link = 0;
    Header root_header{}, child_header{};
    TargetKind kind = TargetKind::palette;

    uint64_t address() const { return child ? child : root; }
    bool operator==(const Target&) const = default;
    // A palette can disappear between presents' ticks. Its full resource headers, root-to-child link and child address are
    // the identity token; reuse at the same guest address must match all of them before any field is restored or edited.
    bool matches() const {
        Header header;
        if (!read(root, header) || header != root_header) return false;
        if (!child) return true;
        uint64_t current = 0;
        return read(root + link, current) && current == child && read(child, header) && header == child_header;
    }
};

std::vector<Target> targets, discovered;
std::unordered_set<uint64_t> shared_children;
uint64_t scan_cursor = 0;

void capture_child(const Target& root, uint64_t link, TargetKind kind, std::vector<Target>& found) {
    auto target = root;
    if (!read(root.root + link, target.child) || target.child < resource_start || target.child >= guest_end ||
        !read(target.child, target.child_header) || target.child_header[0] != layer_type) return;
    target.link = link;
    target.kind = kind;
    found.push_back(target);
}

void capture_root(uint64_t address, std::vector<Target>& found = discovered) {
    if (address < resource_start || address >= guest_end) return;
    Target root;
    root.root = address;
    if (!read(address, root.root_header) || root.root_header[0] != palette_type ||
        root.root_header[6] != address + 0x2a8) return;
    found.push_back(root);
    capture_child(root, 0x40, TargetKind::ground, found);
    capture_child(root, 0x48, TargetKind::sky, found);
}

void merge_targets(std::vector<Target>& found) {
    // A scan is deliberately time-sliced and can miss a palette while the game is changing resource mappings. Keep a
    // previously found target when its complete identity still matches; dropping it for one pass would make apply() restore
    // the game's value, only to rediscover and override it again on the next pass. Relinked or reused storage still fails
    // matches() and is discarded immediately.
    for (const auto& target : targets)
        if (target.matches() && std::ranges::find(found, target) == found.end()) found.push_back(target);

    // Keep each live palette link as evidence of the child's lifetime, even if the child is edited only once.
    std::unordered_set<uint64_t> ground_children;
    shared_children.clear();
    for (const auto& target : found)
        if (target.kind == TargetKind::ground) ground_children.insert(target.child);
    for (const auto& target : found)
        if (target.kind == TargetKind::sky && ground_children.contains(target.child)) shared_children.insert(target.child);
    targets.swap(found);
    found.clear();
    apply_requested = true;
}

void finish_scan() {
    merge_targets(discovered);
    scan_cursor = 0;
}

bool take_loaded_palettes() {
    if (!host || !host->game_fog_palette_next) return false;
    std::vector<Target> found;
    bool overflow = false;
    for (unsigned i = 0; i < 128; ++i) {
        const auto address = host->game_fog_palette_next();
        if (!address) break;
        if (address == UINT64_MAX) {
            overflow = true;
            break;
        }
        capture_root(address, found);
    }
    if (!found.empty()) merge_targets(found);
    return overflow;
}

void scan_step(int64_t now) {
    if (!host || !host->guest_base || !host->guest_size) return;
    const auto* base = host->guest_base();
    const uint64_t limit = std::min<uint64_t>(host->guest_size(), guest_end);
    if (!base || limit <= resource_start) return;
    static std::vector<uint64_t> words((2u << 20) / sizeof(uint64_t));
    const auto deadline = (host->now_ns ? host->now_ns() : now) + 1'500'000;
    int reads = 0;
#ifdef _WIN32
    for (int regions = 0; regions < 64 && reads < 8 && scan_cursor < limit; ++regions) {
        if (regions && host->now_ns && host->now_ns() >= deadline) break;
        MEMORY_BASIC_INFORMATION info{};
        const auto* current = base + scan_cursor;
        if (!VirtualQuery(current, &info, sizeof info)) {
            scan_cursor = limit;
            break;
        }
        const auto end = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (end <= reinterpret_cast<uintptr_t>(current)) {
            scan_cursor = limit;
            break;
        }
        const uint64_t high = std::min<uint64_t>(limit, end - reinterpret_cast<uintptr_t>(base));
        const auto protect = info.Protect & 0xff;
        if (info.State != MEM_COMMIT || info.Protect & PAGE_GUARD ||
            (protect != PAGE_READWRITE && protect != PAGE_WRITECOPY &&
             protect != PAGE_EXECUTE_READWRITE && protect != PAGE_EXECUTE_WRITECOPY)) {
            scan_cursor = high;
            continue;
        }
        const auto bytes = std::min<uint64_t>(high - scan_cursor, words.size() * sizeof(uint64_t));
        SIZE_T got = 0;
        if (ReadProcessMemory(GetCurrentProcess(), current, words.data(), bytes, &got) && got == bytes) {
            for (size_t i = 0; i < bytes / sizeof(uint64_t); ++i)
                if (words[i] == palette_type) capture_root(scan_cursor + i * sizeof(uint64_t));
        }
        scan_cursor += bytes;
        ++reads;
    }
#else
    // The shared guest memfd's holes acquire real pages when read. Seek its data extents; for an
    // anonymous window, pagemap identifies present or swapped pages without faulting empty ones in.
    using MemfdFn = int (*)();
    const auto memfd_fn = reinterpret_cast<MemfdFn>(dlsym(RTLD_DEFAULT, "hos_posix_guest_memfd"));
    int memfd = memfd_fn ? memfd_fn() : -1;
    static const int pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    while (reads < 8 && scan_cursor < limit) {
        uint64_t high = limit;
        if (memfd >= 0) {
            const auto data = lseek(memfd, static_cast<off_t>(scan_cursor), SEEK_DATA);
            if (data < 0) {
                if (errno == ENXIO) { scan_cursor = limit; break; }
                memfd = -1;
                continue;
            }
            scan_cursor = static_cast<uint64_t>(data);
            if (scan_cursor >= limit) break;
            const auto hole = lseek(memfd, data, SEEK_HOLE);
            if (hole <= data) { memfd = -1; continue; }
            high = std::min<uint64_t>(limit, static_cast<uint64_t>(hole));
        } else {
            std::array<uint64_t, 512> entries{};
            const uint64_t page = reinterpret_cast<uintptr_t>(base + scan_cursor) / 4096;
            const size_t count = std::min<uint64_t>(entries.size(), (limit - scan_cursor + 4095) / 4096);
            const size_t bytes = count * sizeof(uint64_t);
            if (pagemap < 0 || pread(pagemap, entries.data(), bytes, static_cast<off_t>(page * sizeof(uint64_t))) != static_cast<ssize_t>(bytes)) {
                scan_cursor = limit;
                break;
            }
            for (size_t i = 0; i < count; ++i) {
                if (!(entries[i] & ((uint64_t{1} << 63) | (uint64_t{1} << 62)))) continue;
                const uint64_t address = scan_cursor + i * 4096;
                const size_t page_bytes = std::min<uint64_t>(4096, limit - address);
                std::memcpy(words.data(), base + address, page_bytes);
                for (size_t j = 0; j < page_bytes / sizeof(uint64_t); ++j)
                    if (words[j] == palette_type) capture_root(address + j * sizeof(uint64_t));
            }
            scan_cursor += count * 4096;
            ++reads;
            if (host->now_ns && host->now_ns() >= deadline) break;
            continue;
        }
        const auto bytes = std::min<uint64_t>(high - scan_cursor, words.size() * sizeof(uint64_t));
        std::memcpy(words.data(), base + scan_cursor, bytes);
        for (size_t i = 0; i < bytes / sizeof(uint64_t); ++i)
            if (words[i] == palette_type) capture_root(scan_cursor + i * sizeof(uint64_t));
        scan_cursor += bytes;
        ++reads;
        if (host->now_ns && host->now_ns() >= deadline) break;
    }
#endif
    if (scan_cursor >= limit) finish_scan();
}

struct SavedWrite {
    Target target;
    uint32_t original = 0, applied = 0;
    uint8_t width = 0;
    bool presence = false;
};
std::unordered_map<uint64_t, SavedWrite> written;

bool read_value(uint64_t address, uint8_t width, uint32_t& value) {
    if (width == 4) return read(address, value);
    uint8_t byte = 0;
    if (!read(address, byte)) return false;
    value = byte;
    return true;
}

bool write_value(uint64_t address, uint8_t width, uint32_t value) {
    return width == 4 ? write(address, value) : write(address, static_cast<uint8_t>(value));
}

bool has_live_reference(const Target& target) {
    if (target.matches()) return true;
    if (!target.child) return false;
    // A different live palette can still identify the same child allocation after the first link is gone.
    const auto same_live_child = [&](const Target& candidate) {
        return candidate.child == target.child && candidate.child_header == target.child_header && candidate.matches();
    };
    return std::ranges::any_of(targets, same_live_child) || std::ranges::any_of(discovered, same_live_child);
}

uint32_t loaded(uint64_t address, uint32_t current) {
    const auto saved = written.find(address);
    if (saved == written.end()) return current;
    const auto& change = saved->second;
    if (!has_live_reference(change.target)) return current;
    if (change.presence)
        return ((change.applied ^ current) & 1) ? current : (current & ~1u) | (change.original & 1);
    return change.applied == current ? change.original : current;
}

uint64_t layer_parent(uint64_t address) {
    // Resource inheritance resolves a parent through the child's handle link and matching generation.
    uint64_t handle = 0, link = 0, found = 0, type = 0;
    uint32_t generation = 0, linked_generation = 0;
    if (!read(address + 0x10, handle) || !handle || !read(address + 0x18, link) || !link ||
        !read(address + 0x20, generation) || !read(link + 0xc, linked_generation) ||
        generation != linked_generation || !read(link, found) || found < resource_start || found >= guest_end ||
        !read(found, type) || type != layer_type) return 0;
    return found;
}

bool effective_original_float(const Target& target, size_t index, float& result) {
    const auto& field = fields[index];
    uint64_t address = target.address();
    uint32_t bits = 0;
    for (int depth = 0; depth < 8; ++depth) {
        uint32_t presence = 0;
        if (!read_value(address + field.offset, 4, bits) ||
            !read_value(address + field.presence, 1, presence)) return false;
        bits = loaded(address + field.offset, bits);
        presence = loaded(address + field.presence, presence);
        if (presence & 1) break;
        const auto parent = layer_parent(address);
        if (!parent || parent == address) break;
        address = parent;
    }
    result = std::bit_cast<float>(bits);
    return std::isfinite(result);
}

struct Edit {
    const Target* target = nullptr;
    uint32_t value = 0;
    uint8_t width = 0;
    uint64_t requires_value_at = 0;
};
using Edits = std::map<uint64_t, Edit>;

void add_edit(Edits& edits, const Target& target, unsigned offset, uint32_t value, uint8_t width, unsigned presence) {
    const auto address = target.address() + offset;
    edits.try_emplace(address, Edit{&target, value, width, 0});
    edits.try_emplace(target.address() + presence, Edit{&target, 1, 1, address});
}

void add_float(Edits& edits, const Target& target, size_t index, float value) {
    const auto& field = fields[index];
    add_edit(edits, target, (unsigned)field.offset, std::bit_cast<uint32_t>(value), 4, (unsigned)field.presence);
}

void add_scattering(Edits& edits, const Target& target, float multiplier) {
    float original_mie = 0, original_rayleigh = 0;
    if (!effective_original_float(target, mie, original_mie) ||
        !effective_original_float(target, rayleigh, original_rayleigh)) return;

    // Scale both coefficients with the same factor to keep the palette's scattering balance.
    const float scaled_mie = original_mie * multiplier;
    const float scaled_rayleigh = original_rayleigh * multiplier;
    if (!std::isfinite(scaled_mie) || !std::isfinite(scaled_rayleigh)) return;
    add_float(edits, target, mie, scaled_mie);
    add_float(edits, target, rayleigh, scaled_rayleigh);
}

void add_previous_scattering(Edits& edits, const Target& target, int strength) {
    float original_mie = 0, original_rayleigh = 0;
    if (!effective_original_float(target, mie, original_mie) ||
        !effective_original_float(target, rayleigh, original_rayleigh)) return;

    // Preserve the absolute slider's original offset and clamping until the player chooses a percentage.
    original_mie = std::clamp(original_mie, 0.0f, 5.0f);
    original_rayleigh = std::clamp(original_rayleigh, 0.0f, 5.0f);
    const float target_mean = 5.0f - static_cast<float>(std::min(strength, 50)) / 10.0f;
    const float delta = target_mean - (original_mie + original_rayleigh) * 0.5f;
    add_float(edits, target, mie, std::clamp(original_mie + delta, 0.0f, 5.0f));
    add_float(edits, target, rayleigh, std::clamp(original_rayleigh + delta, 0.0f, 5.0f));
}

Profiles named_preset(int preset) {
    Profiles result{defaults, defaults};
    switch (preset) {
    case less_close_fog_preset: result[ground][mie] = less_close_scattering_percent; break;
    case clear_ground_preset: result[ground][enabled] = 0; break;
    case clear_sky_preset: result[sky][enabled] = 0; break;
    case fully_clear_preset:
        result[ground][enabled] = 0;
        result[sky][enabled] = 0;
        break;
    default: break;
    }
    return result;
}

Profiles active_profiles() {
    if (selected_preset != custom_preset) return named_preset(selected_preset);
    Profiles active = profiles;
    for (auto& layer : active) {
        if (layer[mie] >= 0) layer[previous_scattering] = defaults[previous_scattering];
        if (layer[emission] >= 0) layer[previous_emission] = defaults[previous_emission];
        for (const Field field : {mie, emission})
            if (layer[field] == 100) layer[field] = defaults[field];
    }
    return active;
}

Edits plan() {
    Edits edits;
    const auto active = active_profiles();
    if (!master && active[ground] == defaults && active[sky] == defaults) return edits;
    std::unordered_set<uint64_t> edited_children;
    for (const auto& target : targets) {
        if (!target.matches()) continue;
        if (target.kind == TargetKind::palette) {
            if (master) add_edit(edits, target, 0x24c, 0, 1, 0x264);
            else {
                if (active[ground][enabled] >= 0)
                    add_edit(edits, target, 0x24a, active[ground][enabled], 1, 0x26c);
                if (active[sky][enabled] >= 0)
                    add_edit(edits, target, 0x24b, active[sky][enabled], 1, 0x26e);
            }
            continue;
        }
        if (master || shared_children.contains(target.child) || !edited_children.insert(target.child).second) continue;
        const size_t layer = target.kind == TargetKind::ground ? ground : sky;
        const auto& profile = active[layer];
        if (profile[previous_scattering] >= 0) add_previous_scattering(edits, target, profile[previous_scattering]);
        if (profile[previous_emission] >= 0) {
            const float value = static_cast<float>(std::min(profile[previous_emission], 50)) / 10.0f;
            add_float(edits, target, emission, value);
        }
        for (size_t field = 0; field < field_count; ++field) {
            if (!fields[field].fine || field == rayleigh || profile[field] <= fields[field].minimum) continue;
            if (field == absorption) {
                // Lower native absorption values darken the volume. The slider maps 0..3 to 2..-1.
                const float value = static_cast<float>(std::clamp(20 - profile[field], -10, 20)) / 10.0f;
                add_float(edits, target, field, value);
                continue;
            }
            const float multiplier = static_cast<float>(multiplier_value(std::min(profile[field], fields[field].maximum)));
            if (field == mie) {
                add_scattering(edits, target, multiplier);
                continue;
            }
            float original = 0;
            if (!effective_original_float(target, field, original)) continue;
            const float scaled = original * multiplier;
            if (std::isfinite(scaled)) add_float(edits, target, field, scaled);
        }
    }
    return edits;
}

void apply() {
    const auto edits = plan();
    // Clear presence bits before restoring their underlying values.
    for (const bool presence : {true, false}) {
        std::erase_if(written, [&](const auto& entry) {
            const auto& [address, saved] = entry;
            if (saved.presence != presence || edits.contains(address)) return false;
            uint32_t value = 0;
            if (!has_live_reference(saved.target) || !read_value(address, saved.width, value)) return true;
            // Close the read/write window once more: the game may have freed or reused the resource after the read.
            before_write_revalidate(address);
            if (!has_live_reference(saved.target)) return true;
            if (presence) return !(value & 1) || write_value(address, 1, (value & ~1u) | (saved.original & 1));
            return value != saved.applied || write_value(address, saved.width, saved.original);
        });
    }
    // Publish a presence bit only after the value it enables has been written.
    for (const bool presence : {false, true}) {
        for (const auto& [address, edit] : edits) {
            if (presence != bool(edit.requires_value_at) || !edit.target->matches()) continue;
            uint32_t value = 0;
            if (!read_value(address, edit.width, value)) continue;
            if (presence) {
                const auto dependency = edits.find(edit.requires_value_at);
                uint32_t data = 0;
                if (dependency == edits.end() || !read_value(dependency->first, dependency->second.width, data) ||
                    data != dependency->second.value) continue;
            }
            const uint32_t desired = presence ? value | 1 : edit.value;
            if (value == desired) continue;
            const uint32_t original = loaded(address, value);
            before_write_revalidate(address);
            if (!edit.target->matches()) continue;
            if (write_value(address, edit.width, desired))
                written.insert_or_assign(address, SavedWrite{*edit.target, original, desired, edit.width, presence});
        }
    }
}

bool overrides() {
    const auto active = active_profiles();
    for (const auto& layer : active) {
        for (size_t field = 0; field < field_count; ++field) {
            if (field != rayleigh && layer[field] != defaults[field]) return true;
        }
    }
    return master;
}

std::string observe_area() {
    if (!host || !host->perf_info) return {};
    char area[100]{};
    int64_t movies[5]{};
    float pose[5]{};
    int has_pose = 0;
    host->perf_info(area, sizeof area, movies, pose, &has_pose);
    return area;
}

void request_scan() {
    scan_cursor = resource_start;
    discovered.clear();
}

void tick(int64_t now) {
    static int64_t next_sample = 0;
    static bool was_overridden = false;
    bool restart_scan = false;
    bool stop_scan = false;
    const bool wanted = overrides();
    if (now >= next_sample || wanted != was_overridden) {
        next_sample = now + 250'000'000;
        const auto observed = observe_area();
        const bool changed = observed != area;
        if (changed) {
            area = observed;
            apply_requested = true;
        }
        restart_scan = wanted && (!was_overridden || changed);
        if (!wanted && was_overridden) {
            scan_cursor = 0;
            stop_scan = true;
            apply_requested = true;
        }
        was_overridden = wanted;
    }
    // Let an active scan finish with the latest settings. Restart from the beginning when the area changes.
    const bool scan_for_options = wanted && options_changed && !scan_cursor;
    options_changed = false;
    // Load notifications identify just the new fog palette. A burst that exhausted the queue needs one fallback pass.
    if (wanted && take_loaded_palettes()) restart_scan = true;
    if (!restart_scan && scan_cursor) scan_step(now);
    if (apply_requested) {
        apply();
        apply_requested = false;
    }
    // Use any surviving owner found by a partial scan before discarding it on stop or area change.
    if (restart_scan || scan_for_options) request_scan();
    else if (stop_scan) discovered.clear();
}

} // namespace mkwvk::fog_settings
