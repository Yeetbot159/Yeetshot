// (longshot) The draws' pipelines Precompile makes before play (d3d_drawlist.cpp; docs/d3d12.md section 3.9): what play notes for it, and
// what it asks of d3d_draw.cpp.
#pragma once

#include <vector>

#include "d3d_draw.h"
#include "d3d_drawstates.h"
#include "d3d_shader.h"

namespace d3d {

/// (a worker; RX_D3D12_DRAWS_AHEAD) A draw of program asks for d: kept for the next Precompile, once
void draw_note(uint64_t program, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);

/// (d3d_draw.cpp) The targets of a draw of the lists, as target_formats_ahead has a draw's
void target_formats_listed(const ListedState& r, TargetFormats* out);
/// (d3d_draw.cpp, a worker) The pipeline of p with these stages (its own, or its search's) and d's state made, and kept on the disk
/// where the driver takes that, else held for the game that starts in this process; key: what it is kept under
MadeAhead draw_ahead(const Program& p, const std::vector<Stage>& stages, D3D12_GRAPHICS_PIPELINE_STATE_DESC d, PipeKey* key);

}  // namespace d3d
