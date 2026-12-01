#pragma once

#include "core/result.h"
#include "wad/game_data.h"
#include "wad/iff_container.h"

namespace gms {

Status parse_chunk_strg(const IffContainer& iff, GameData& out);
Status parse_chunk_gen8(const IffContainer& iff, GameData& out);
Status parse_chunk_optn(const IffContainer& iff, GameData& out);
Status parse_chunk_lang(const IffContainer& iff, GameData& out);
Status parse_chunk_extn(const IffContainer& iff, GameData& out);
Status parse_chunk_glob(const IffContainer& iff, GameData& out);
Status parse_chunk_gmen(const IffContainer& iff, GameData& out);
Status parse_chunk_feat(const IffContainer& iff, GameData& out);
Status parse_chunk_tags(const IffContainer& iff, GameData& out);
Status parse_chunk_embi(const IffContainer& iff, GameData& out);
Status parse_chunk_tgin(const IffContainer& iff, GameData& out);

} // namespace gms
