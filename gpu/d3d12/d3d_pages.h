// (longshot) How much of guest memory's page table (gpu/vk/page_table_census.h) the Direct3D 12 renderer has: the windows of the game's pools, 32 MB, and not
// the last one, NVN's virtual pools, 8 MB more. No pool opens in place there (d3d_memory.cpp inplace_buffer), so its entries were 0 for good; a shader that
// reads one reads past the view's end, which is 0 too. Everything that writes entries goes through kPagesWindows: GPU work writes virtual pools, and
// their entries would be past the table's end. tests/test_d3d12_page_table.py
#pragma once
#include "../vk/page_table_census.h"
#include <span>

namespace d3d {

constexpr uint64_t kPagesHeld = mkwvk::kPageWindows[2].first;   // (the table's entries here)
constexpr uint64_t kPagesEnd = mkwvk::kPageWindows[2].base;
constexpr std::span<const mkwvk::PageWindow> kPagesWindows{mkwvk::kPageWindows, 2};
static_assert(std::size(mkwvk::kPageWindows) == 3);

}  // namespace d3d
