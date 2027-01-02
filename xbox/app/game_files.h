// Where the player's own game files and the build's results are on removable storage. ROMFS and ExeFS are selected
// independently; build output and work stay on the ROMFS volume.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace longshot_xbox {

struct DataFolder {
    std::filesystem::path folder;
    std::filesystem::path drive_root;
    std::string missing;   // (a ROMFS: the first of the files a Build and the game's start need that it has not; "": it is whole)
};

// The folders the rows start on: the player's last ones (`wanted`), else a ROMFS and the ExeFS beside it. One a Build would
// refuse is chosen only when there is no other. -1: none was found
struct FolderChoice {
    int romfs, exefs;
};
FolderChoice choose_folders(const std::vector<DataFolder>& romfs, const std::vector<DataFolder>& exefs,
                            const std::filesystem::path& wanted_romfs, const std::filesystem::path& wanted_exefs);

// Find ROMFS/ExeFS folders whose parent is at most `depth` levels below each removable root.
std::vector<DataFolder> find_romfs_folders(const std::vector<std::filesystem::path>& roots, int depth = 2);
std::vector<DataFolder> find_exefs_folders(const std::vector<std::filesystem::path>& roots, int depth = 2);

// What the folder's files take, each of them looked at: minutes for a ROMFS (186,000 files) on a USB drive, so only for Optimise
// ROMFS. The search above did it for every ROMFS at every start, 560,000 files with a player's three (issue 35)
std::uintmax_t folder_bytes(const std::filesystem::path& p);

// The file Optimise ROMFS keeps in its copy until the copy is whole: a folder with it is not a game's ROMFS
std::filesystem::path unfinished_mark(const std::filesystem::path& copy);
bool unfinished_copy(const std::filesystem::path& copy);
// data as the whole of p, which holds the old text or the new one whenever the app is closed, whichever thread writes it. false: it
// could not be written, and p is as it was
bool write_file(const std::filesystem::path& p, const std::string& data);
// The earlier optimised copies in game to remove for one that needs wanted bytes, with available free: the oldest first, only as
// many as it takes, never keep (the ROMFS it is made from), and none when all of them would not make the room
std::vector<std::filesystem::path> copies_in_the_way(const std::filesystem::path& game, const std::filesystem::path& keep, std::uintmax_t available,
                                                     std::uintmax_t wanted);
// A ROMFS Optimise ROMFS made, here or on a PC
bool optimised_copy(const std::filesystem::path& romfs);
// One made before 4.3.1: in a file of several textures, those behind a shortened one were left pointing at other textures' bytes
// (scripts/romfs-optimise/bntx_mipdrop_batch.py writes YeetShot-mips.txt since). Only a new copy of the original mends it
bool optimised_by_old_tool(const std::filesystem::path& romfs);
// The ROMFS an optimised copy was made from, of the ones found: the one with the very same resource size table. Empty: none of them,
// or the copy's table is lowered already (scripts/romfs-optimise/size_table.py)
std::filesystem::path original_of(const std::filesystem::path& copy, const std::vector<std::filesystem::path>& found);

std::filesystem::path work_folder(const std::filesystem::path& drive);   // <drive>\Longshot\work
std::filesystem::path game_out(const std::filesystem::path& drive);      // <drive>\Longshot\game
std::filesystem::path module_path(const std::filesystem::path& drive);   // <drive>\Longshot\game\longshot_game.dll
// Where logs and crash reports are saved: <drive>\Longshot when "external" and a drive is selected, else <local_state>\Longshot
std::filesystem::path log_folder(const std::filesystem::path& drive, const std::filesystem::path& local_state, const std::string& log_storage);

// Which version of the app built the module: a line in a file beside it, written once a build has finished. The game's own part
// (its picture's window, the controller, its log) is in the module, so an update of the app changes it only with a new Build.
std::filesystem::path built_with_path(const std::filesystem::path& drive);   // <drive>\Longshot\game\built_with.txt
std::string built_with(const std::filesystem::path& drive);                   // "" when no finished build wrote it
std::string built_with_text(const std::filesystem::path& drive);              // the same for the log, said in words then
// What to tell the player before the module starts: "" when this version built it
std::string old_module_note(const std::string& built, const std::string& version);
// What Play says the first time it is pressed with such a game, in place of starting it: "" when this version built it
std::string play_old_module(const std::string& built, const std::string& version);
// The folder of the renderer's shader cache. Not the package's own, which most consoles keep read-only
std::filesystem::path shader_cache_folder(const std::filesystem::path& local_state);   // <LocalState>\cache

}  // namespace longshot_xbox
