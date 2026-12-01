#pragma once

#include "core/result.h"
#include "wad/game_data.h"
#include "wad/iff_container.h"

#include <cstdint>
#include <span>
#include <vector>

namespace gms {

Status parse_chunk_tpag(const IffContainer& iff, GameData& out);
Status parse_chunk_txtr(const IffContainer& iff, GameData& out);
Status parse_chunk_agrp(const IffContainer& iff, GameData& out);
Status parse_chunk_audo(const IffContainer& iff, GameData& out);
Status parse_chunk_sond(const IffContainer& iff, GameData& out);
Status parse_chunk_shdr(const IffContainer& iff, GameData& out);
Status parse_chunk_font(const IffContainer& iff, GameData& out);

// Parses a standalone audiogroup*.dat IFF container (containing AUDO) into AudioBlobs.
Result<std::vector<AudioBlob>> parse_audio_group_dat(std::span<const std::uint8_t> dat_bytes);

} // namespace gms
