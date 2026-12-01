#pragma once

#include "core/result.h"

#include <cstdint>
#include <span>
#include <vector>

namespace gms {

enum class TextureFormat : std::uint8_t {
    Unknown = 0,
    External = 1,
    Png = 2,
    GmQoi = 3,     // 'fioq' little-endian GameMaker QOI
    GmBz2Qoi = 4,  // '2zoq' BZip2-compressed GameMaker QOI
};

struct DecodedImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba; // tightly packed RGBA8 (width * height * 4)
};

[[nodiscard]] TextureFormat detect_texture_format(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] const char* texture_format_name(TextureFormat fmt) noexcept;

// Decodes PNG, GameMaker QOI ('fioq'), or GameMaker BZip2+QOI ('2zoq') into RGBA8 pixels.
Result<DecodedImage> decode_texture_image(std::span<const std::uint8_t> bytes);

} // namespace gms
