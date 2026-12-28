// (longshot) The Direct3D 12 back end's cache files, its program cache (d3d_progcache.cpp) and its pipeline store
// (d3d_pipestore.cpp): where they are, and one Longshot at a time on each (d3d_cachefile.cpp). Not in the translator's stamp
// (build.py STAMPED): where a file is and how it is locked change nothing in it.
#pragma once

#include <string>

namespace d3d {

/// <game folder>/cache/<name>: this back end's own folder, whatever folder mkwvk::cache_path names for the Vulkan back
/// end's caches. A shader builder may point that at a folder of the Vulkan translator's stamp, where a file of this back
/// end's would be lost at each change of the Vulkan translator, made again by builds of each other Direct3D 12 stamp
/// sharing it, and pruned by a builder that knows only the Vulkan back end's files
/// RX_D3D12_CACHE_DIR names another folder, one that is there: the Xbox app's, whose own folder may not be written to
std::string cache_file(const char* name);

/// The cache file at path for this process alone, as the Vulkan back end locks its program cache: a lock on path + ".lock"
/// (LockFileEx; the file made when it is not there), held until the process ends, when the system lets it go. 1: taken;
/// 0: another process holds it (another Longshot on this game folder, whose records are being written): the file stays
/// closed this run; -1: the lock file does not open (a folder this run may not make files in): the file is used without
/// its lock, as the Vulkan back end uses its own then
int cache_lock(const std::string& path);

}  // namespace d3d
