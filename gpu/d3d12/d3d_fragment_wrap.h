// (longshot) Fragment-to-compute SPIR-V wrapper for the compute rasteriser.
//
// Turns a small fragment stage into a 32-thread compute module. This is the production port of
// gpu/d3d12/tools/fragment_compute_wrap.py; the Python tool remains the reference/prototype.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace d3d {

/// Returns true iff every subgroup operation and subgroup builtin reachable from the fragment
/// OpEntryPoint is proven invariant between 16-lane and 32-lane hardware pixel waves (quad-local
/// shuffles/masks or BroadcastFirst/Any/All on strictly uniform read-only values).
bool fragment_wave16_safe(const std::vector<uint32_t>& spv);

/// Wrap a fragment SPIR-V module as compute. On failure returns false and sets why; spv is
/// left unspecified. allow_divergent bypasses the convergence gate for a program already known
/// to be safe (RX_D3D12_ALLOW_GROUP_KEYS; the XML/Xbox's RX_D3D12_ALLOW_DIVERGENT_GROUP still
/// bypasses it for every program).
bool wrap_fragment_compute(std::vector<uint32_t>& spv, std::string& why, bool allow_divergent = false);

/// Lower the guest 32-lane subgroup operations of a compute stage (Ballot/Broadcast/Any/All/
/// Shuffle/ShuffleXor and the subgroup builtins) to workgroup shared memory, keeping the
/// workgroup and its WorkgroupId/LocalInvocationId. Failure leaves the stage un-emulated.
bool wrap_compute_warps(std::vector<uint32_t>& spv, const uint32_t workgroup[3], std::string& why);

/// Move the wrapper's three storage-buffer descriptors from descriptor set 3/bindings 0..2 to
/// the UAV class space (2) at uav_base, uav_base+1, [...]. Returns how many were moved.
uint32_t bind_fragment_buffers(std::vector<uint32_t>& spv, uint32_t uav_base);

} // namespace d3d
