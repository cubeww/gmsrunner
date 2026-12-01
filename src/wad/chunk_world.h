#pragma once

#include "core/result.h"
#include "wad/game_data.h"
#include "wad/iff_container.h"

namespace gms {

Status parse_chunk_sprt(const IffContainer& iff, GameData& out);
Status parse_chunk_bgnd(const IffContainer& iff, GameData& out);
Status parse_chunk_path(const IffContainer& iff, GameData& out);
Status parse_chunk_scpt(const IffContainer& iff, GameData& out);
Status parse_chunk_tmln(const IffContainer& iff, GameData& out);
Status parse_chunk_objt(const IffContainer& iff, GameData& out);
Status parse_chunk_room(const IffContainer& iff, GameData& out);

} // namespace gms
