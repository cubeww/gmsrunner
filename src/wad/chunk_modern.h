#pragma once

#include "core/result.h"
#include "wad/game_data.h"
#include "wad/iff_container.h"

namespace gms {

Status parse_chunk_feds(const IffContainer& iff, GameData& out);
Status parse_chunk_acrv(const IffContainer& iff, GameData& out);
Status parse_chunk_seqn(const IffContainer& iff, GameData& out);
Status parse_chunk_psem(const IffContainer& iff, GameData& out);
Status parse_chunk_psys(const IffContainer& iff, GameData& out);
Status parse_chunk_uilr(const IffContainer& iff, GameData& out);

} // namespace gms
