#pragma once

#include "core/result.h"
#include "platform/vfs.h"
#include "wad/game_data.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace gms {

struct WadLoadOptions {
    bool load_external_audio_groups = true;
    bool load_options_ini = true;
    bool require_valid_audio_group_files = false;
};

// Loads a GameMaker package from a mounted VirtualFileSystem (locating data.win / game.unx / game.ios / game.droid).
Result<GameData> load_game_data(const VirtualFileSystem& vfs, const WadLoadOptions& options = {});

// Loads a GameMaker data file directly from raw bytes (moves ownership into GameData::file_bytes).
Result<GameData> load_game_data_from_bytes(
    std::vector<std::uint8_t> bytes,
    std::string_view source_name = "data.win");

} // namespace gms
