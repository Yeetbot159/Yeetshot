// (longshot) Fragment-to-compute SPIR-V wrapper for the compute rasteriser.
//
// Turns a small fragment stage into a 32-thread compute module. This is the production port of
// gpu/d3d12/tools/fragment_compute_wrap.py; the Python tool remains the reference/prototype.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace d3d {

/// Wrap a fragment SPIR-V module as compute. On failure returns false and sets why; spv is
/// left unspecified.
bool wrap_fragment_compute(std::vector<uint32_t>& spv, std::string& why);

/// Move the wrapper's three storage-buffer descriptors from descriptor set 3/bindings 0..2 to
/// the UAV class space (2) at uav_base, uav_base+1, [...]. Returns how many were moved.
uint32_t bind_fragment_buffers(std::vector<uint32_t>& spv, uint32_t uav_base);

} // namespace d3d
