#pragma once

#include "core/result.h"
#include "wad/game_data.h"
#include "wad/iff_container.h"

namespace gms {

Status parse_chunk_code(const IffContainer& iff, GameData& out);
Status parse_chunk_vari(const IffContainer& iff, GameData& out);
Status parse_chunk_func(const IffContainer& iff, GameData& out);

} // namespace gms
