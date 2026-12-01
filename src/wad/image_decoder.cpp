#include "wad/image_decoder.h"

#include "core/binary_reader.h"
#include "core/log.h"

#include <bzlib.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include <stb_image.h>

#include <array>
#include <cstring>

namespace gms {

namespace {

constexpr std::uint32_t kMagicFioq = 0x716F6966u; // "fioq"
constexpr std::uint32_t kMagic2zoq = 0x716F7A32u; // "2zoq"

inline int sign_extend(std::uint32_t value, int bits) noexcept {
    const int shift = 32 - bits;
    return static_cast<std::int32_t>(value << shift) >> shift;
}

Result<DecodedImage> decode_gm_qoi_raw(std::span<const std::uint8_t> data) {
    if (data.size() < 12u) {
        return Error::make(ErrorCode::InvalidFormat, "GM QOI buffer smaller than 12-byte header");
    }

    BinaryReader reader(data);
    const auto magic = reader.read_u32();
    const auto width_u16 = reader.read_u16();
    const auto height_u16 = reader.read_u16();
    const auto payload_len = reader.read_u32();
    if (!magic || !width_u16 || !height_u16 || !payload_len) {
        return Error::make(ErrorCode::InvalidFormat, "Failed to read GM QOI header");
    }
    if (magic.value() != kMagicFioq) {
        return Error::make(ErrorCode::InvalidFormat, "Invalid GM QOI magic (expected 'fioq')");
    }

    const std::size_t width = width_u16.value();
    const std::size_t height = height_u16.value();
    if (width == 0 || height == 0) {
        return Error::make(ErrorCode::InvalidFormat, "GM QOI texture has zero dimension");
    }

    const std::size_t total_pixels = width * height;
    DecodedImage img{};
    img.width = static_cast<int>(width);
    img.height = static_cast<int>(height);
    img.rgba.resize(total_pixels * 4u);

    std::array<std::uint32_t, 64> index{};
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    std::uint8_t a = 255;

    auto pack_rgba = [](std::uint8_t cr, std::uint8_t cg, std::uint8_t cb, std::uint8_t ca) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(cr) |
               (static_cast<std::uint32_t>(cg) << 8u) |
               (static_cast<std::uint32_t>(cb) << 16u) |
               (static_cast<std::uint32_t>(ca) << 24u);
    };

    const std::uint8_t* p = data.data() + 12u;
    const std::uint8_t* end = data.data() + data.size();
    std::size_t pixel_pos = 0;

    while (pixel_pos < total_pixels) {
        if (p >= end) {
            return Error::make(
                ErrorCode::InvalidFormat,
                log_format("GM QOI stream ended early at pixel %zu / %zu", pixel_pos, total_pixels));
        }

        const std::uint8_t b1 = *p++;
        if ((b1 & 0x80u) == 0u) {
            if (b1 <= 0x3Fu) {
                const std::uint32_t px = index[b1];
                r = static_cast<std::uint8_t>(px & 0xFFu);
                g = static_cast<std::uint8_t>((px >> 8u) & 0xFFu);
                b = static_cast<std::uint8_t>((px >> 16u) & 0xFFu);
                a = static_cast<std::uint8_t>((px >> 24u) & 0xFFu);
                const std::size_t out_off = pixel_pos++ * 4u;
                img.rgba[out_off + 0u] = r;
                img.rgba[out_off + 1u] = g;
                img.rgba[out_off + 2u] = b;
                img.rgba[out_off + 3u] = a;
            } else {
                std::size_t run = 0;
                if ((b1 & 0x20u) != 0u) {
                    if (p >= end) {
                        return Error::make(ErrorCode::InvalidFormat, "Truncated GM QOI RUN_16");
                    }
                    const std::uint8_t b2 = *p++;
                    run = ((static_cast<std::size_t>(b1 & 0x1Fu) << 8u) | static_cast<std::size_t>(b2)) + 32u;
                } else {
                    run = static_cast<std::size_t>(b1 & 0x1Fu);
                }
                const std::size_t emit_count = run + 1u;
                if (pixel_pos + emit_count > total_pixels) {
                    return Error::make(ErrorCode::InvalidFormat, "GM QOI run overflows texture dimensions");
                }
                for (std::size_t k = 0; k < emit_count; ++k) {
                    const std::size_t out_off = pixel_pos++ * 4u;
                    img.rgba[out_off + 0u] = r;
                    img.rgba[out_off + 1u] = g;
                    img.rgba[out_off + 2u] = b;
                    img.rgba[out_off + 3u] = a;
                }
            }
            continue;
        }

        if ((b1 & 0x40u) == 0u) {
            // QOI_DIFF_8: 10rrggbb (2-bit signed deltas)
            r = static_cast<std::uint8_t>(static_cast<int>(r) + sign_extend((b1 >> 4u) & 0x03u, 2));
            g = static_cast<std::uint8_t>(static_cast<int>(g) + sign_extend((b1 >> 2u) & 0x03u, 2));
            b = static_cast<std::uint8_t>(static_cast<int>(b) + sign_extend(b1 & 0x03u, 2));
        } else if ((b1 & 0x20u) == 0u) {
            // QOI_DIFF_16: 110rrrrr ggggbbbb
            if (p >= end) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated GM QOI DIFF_16");
            }
            const std::uint8_t b2 = *p++;
            r = static_cast<std::uint8_t>(static_cast<int>(r) + sign_extend(b1 & 0x1Fu, 5));
            g = static_cast<std::uint8_t>(static_cast<int>(g) + sign_extend((b2 >> 4u) & 0x0Fu, 4));
            b = static_cast<std::uint8_t>(static_cast<int>(b) + sign_extend(b2 & 0x0Fu, 4));
        } else if ((b1 & 0x10u) == 0u) {
            // QOI_DIFF_24: 1110rrrr rgggggbb bbbaaaaa (5-bit signed deltas)
            if (p + 1 >= end) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated GM QOI DIFF_24");
            }
            const std::uint32_t b2 = *p++;
            const std::uint32_t b3 = *p++;
            const std::uint32_t merged =
                (static_cast<std::uint32_t>(b1 & 0x0Fu) << 16u) | (b2 << 8u) | b3;
            r = static_cast<std::uint8_t>(static_cast<int>(r) + sign_extend((merged >> 15u) & 0x1Fu, 5));
            g = static_cast<std::uint8_t>(static_cast<int>(g) + sign_extend((merged >> 10u) & 0x1Fu, 5));
            b = static_cast<std::uint8_t>(static_cast<int>(b) + sign_extend((merged >> 5u) & 0x1Fu, 5));
            a = static_cast<std::uint8_t>(static_cast<int>(a) + sign_extend(merged & 0x1Fu, 5));
        } else {
            // QOI_COLOR: 1111rgba
            if ((b1 & 0x08u) != 0u) {
                if (p >= end) return Error::make(ErrorCode::InvalidFormat, "Truncated GM QOI COLOR R");
                r = *p++;
            }
            if ((b1 & 0x04u) != 0u) {
                if (p >= end) return Error::make(ErrorCode::InvalidFormat, "Truncated GM QOI COLOR G");
                g = *p++;
            }
            if ((b1 & 0x02u) != 0u) {
                if (p >= end) return Error::make(ErrorCode::InvalidFormat, "Truncated GM QOI COLOR B");
                b = *p++;
            }
            if ((b1 & 0x01u) != 0u) {
                if (p >= end) return Error::make(ErrorCode::InvalidFormat, "Truncated GM QOI COLOR A");
                a = *p++;
            }
        }

        const std::uint8_t hash = static_cast<std::uint8_t>((r ^ g ^ b ^ a) & 0x3Fu);
        index[hash] = pack_rgba(r, g, b, a);

        const std::size_t out_off = pixel_pos++ * 4u;
        img.rgba[out_off + 0u] = r;
        img.rgba[out_off + 1u] = g;
        img.rgba[out_off + 2u] = b;
        img.rgba[out_off + 3u] = a;
    }

    return img;
}

Result<DecodedImage> decode_gm_bz2_qoi(std::span<const std::uint8_t> data) {
    if (data.size() < 12u) {
        return Error::make(ErrorCode::InvalidFormat, "GM 2zoq buffer smaller than header");
    }

    // Standard 2022.5+ 2zoq header: "2zoq"(4), w(u16), h(u16), uncomp_size(u32), "BZh..."
    // Early 2022.1 2zoq header: "2zoq"(4), w(u16), h(u16), "BZh..."
    std::size_t bz_offset = 12u;
    std::uint32_t expected_uncomp = 0;

    if (data.size() >= 11u && data[8] == 'B' && data[9] == 'Z' && data[10] == 'h') {
        bz_offset = 8u;
        const std::uint16_t w = static_cast<std::uint16_t>(data[4] | (data[5] << 8u));
        const std::uint16_t h = static_cast<std::uint16_t>(data[6] | (data[7] << 8u));
        expected_uncomp = 12u + static_cast<std::uint32_t>(w) * static_cast<std::uint32_t>(h) * 5u;
    } else if (data.size() >= 15u && data[12] == 'B' && data[13] == 'Z' && data[14] == 'h') {
        bz_offset = 12u;
        expected_uncomp =
            static_cast<std::uint32_t>(data[8]) |
            (static_cast<std::uint32_t>(data[9]) << 8u) |
            (static_cast<std::uint32_t>(data[10]) << 16u) |
            (static_cast<std::uint32_t>(data[11]) << 24u);
    } else {
        return Error::make(ErrorCode::InvalidFormat, "GM 2zoq header missing BZh stream signature");
    }

    if (expected_uncomp == 0u || expected_uncomp > 256u * 1024u * 1024u) {
        return Error::make(ErrorCode::InvalidFormat, "GM 2zoq uncompressed size out of reasonable bounds");
    }

    std::vector<std::uint8_t> qoi_bytes(expected_uncomp);
    unsigned int dest_len = expected_uncomp;
    const unsigned int src_len = static_cast<unsigned int>(data.size() - bz_offset);
    const int rc = BZ2_bzBuffToBuffDecompress(
        reinterpret_cast<char*>(qoi_bytes.data()),
        &dest_len,
        reinterpret_cast<char*>(const_cast<std::uint8_t*>(data.data() + bz_offset)),
        src_len,
        0,
        0);

    if (rc != BZ_OK) {
        return Error::make(
            ErrorCode::InvalidFormat,
            log_format("BZ2_bzBuffToBuffDecompress failed with code %d", rc));
    }

    qoi_bytes.resize(dest_len);
    return decode_gm_qoi_raw(qoi_bytes);
}

Result<DecodedImage> decode_png(std::span<const std::uint8_t> data) {
    int w = 0;
    int h = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load_from_memory(
        data.data(),
        static_cast<int>(data.size()),
        &w,
        &h,
        &channels,
        4);
    if (pixels == nullptr || w <= 0 || h <= 0) {
        if (pixels != nullptr) {
            stbi_image_free(pixels);
        }
        return Error::make(
            ErrorCode::InvalidFormat,
            log_format("PNG decode failed: %s", stbi_failure_reason() ? stbi_failure_reason() : "unknown"));
    }

    DecodedImage out{};
    out.width = w;
    out.height = h;
    const std::size_t byte_count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
    out.rgba.resize(byte_count);
    std::memcpy(out.rgba.data(), pixels, byte_count);
    stbi_image_free(pixels);
    return out;
}

} // namespace

TextureFormat detect_texture_format(std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.empty()) {
        return TextureFormat::External;
    }
    if (bytes.size() >= 8u &&
        bytes[0] == 0x89u && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G') {
        return TextureFormat::Png;
    }
    if (bytes.size() >= 4u) {
        const std::uint32_t magic =
            static_cast<std::uint32_t>(bytes[0]) |
            (static_cast<std::uint32_t>(bytes[1]) << 8u) |
            (static_cast<std::uint32_t>(bytes[2]) << 16u) |
            (static_cast<std::uint32_t>(bytes[3]) << 24u);
        if (magic == kMagicFioq) {
            return TextureFormat::GmQoi;
        }
        if (magic == kMagic2zoq) {
            return TextureFormat::GmBz2Qoi;
        }
    }
    return TextureFormat::Unknown;
}

const char* texture_format_name(TextureFormat fmt) noexcept {
    switch (fmt) {
        case TextureFormat::Unknown:  return "Unknown";
        case TextureFormat::External: return "External";
        case TextureFormat::Png:      return "PNG";
        case TextureFormat::GmQoi:    return "GM-QOI (fioq)";
        case TextureFormat::GmBz2Qoi: return "GM-BZ2+QOI (2zoq)";
    }
    return "Unknown";
}

Result<DecodedImage> decode_texture_image(std::span<const std::uint8_t> bytes) {
    switch (detect_texture_format(bytes)) {
        case TextureFormat::Png:
            return decode_png(bytes);
        case TextureFormat::GmQoi:
            return decode_gm_qoi_raw(bytes);
        case TextureFormat::GmBz2Qoi:
            return decode_gm_bz2_qoi(bytes);
        case TextureFormat::External:
            return Error::make(ErrorCode::NotFound, "Texture blob is external (not embedded in TXTR)");
        case TextureFormat::Unknown:
        default:
            return Error::make(ErrorCode::InvalidFormat, "Unrecognized texture blob format");
    }
}

} // namespace gms
