#include "wad/chunk_media.h"

#include "core/binary_reader.h"
#include "core/log.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace gms {

Status parse_chunk_tpag(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("TPAG"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.tpag_items.clear();
    out.tpag_items.reserve(ptrs.value().size());
    out.tpag_offset_to_index.clear();
    out.tpag_offset_to_index.reserve(ptrs.value().size() * 2u);

    for (std::uint32_t ptr : ptrs.value()) {
        if (const Status s = reader.seek(ptr); !s) return s;

        TexturePageItem item{};
        const auto sx = reader.read_u16();
        const auto sy = reader.read_u16();
        const auto sw = reader.read_u16();
        const auto sh = reader.read_u16();
        const auto tx = reader.read_u16();
        const auto ty = reader.read_u16();
        const auto tw = reader.read_u16();
        const auto th = reader.read_u16();
        const auto bw = reader.read_u16();
        const auto bh = reader.read_u16();
        const auto sheet = reader.read_u16();
        if (!sx || !sy || !sw || !sh || !tx || !ty || !tw || !th || !bw || !bh || !sheet) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated TPAG entry");
        }
        item.src_x = sx.value();
        item.src_y = sy.value();
        item.src_w = sw.value();
        item.src_h = sh.value();
        item.target_x = tx.value();
        item.target_y = ty.value();
        item.target_w = tw.value();
        item.target_h = th.value();
        item.bound_w = bw.value();
        item.bound_h = bh.value();
        item.sheet_id = sheet.value();

        const std::int32_t idx = static_cast<std::int32_t>(out.tpag_items.size());
        out.tpag_items.push_back(item);
        out.tpag_offset_to_index[ptr] = idx;
    }

    return Status::ok_result();
}

namespace {

bool is_valid_texture_blob_ptr(
    std::span<const std::uint8_t> raw,
    std::uint32_t ptr,
    std::size_t min_offset,
    std::size_t chunk_end) noexcept {
    if (ptr < min_offset || ptr + 4u > chunk_end || ptr + 4u > raw.size()) {
        return false;
    }
    return detect_texture_format(raw.subspan(ptr, chunk_end - ptr)) != TextureFormat::Unknown;
}

std::size_t detect_txtr_header_size(
    const IffContainer& iff,
    const PointerListBounds& bounds,
    const FormatProfile& profile) noexcept {
    if (bounds.sorted_offsets.size() >= 2u) {
        const std::size_t stride = bounds.sorted_offsets[1] - bounds.sorted_offsets[0];
        if (stride == 8u || stride == 12u || stride == 28u) {
            return stride;
        }
    }
    if (bounds.sorted_offsets.empty()) {
        return 8u;
    }

    const std::uint32_t p0 = bounds.sorted_offsets[0];
    const std::size_t chunk_end = bounds.chunk_end;
    const auto raw = iff.raw();
    BinaryReader probe(raw);

    auto word_at = [&](std::size_t off) -> std::uint32_t {
        if (off + 4u > chunk_end || !probe.seek(off)) return 0u;
        const auto v = probe.read_u32();
        return v ? v.value() : 0u;
    };

    // Check 28-byte header (word 6 = blob_offset)
    if (p0 + 28u <= chunk_end) {
        const std::uint32_t w6 = word_at(p0 + 24u);
        if (is_valid_texture_blob_ptr(raw, w6, p0 + 28u, chunk_end)) {
            return 28u;
        }
    }
    // Check 12-byte header (word 2 = blob_offset)
    if (p0 + 12u <= chunk_end) {
        const std::uint32_t w2 = word_at(p0 + 8u);
        if (is_valid_texture_blob_ptr(raw, w2, p0 + 12u, chunk_end)) {
            return 12u;
        }
    }
    // Check 8-byte header (word 1 = blob_offset)
    if (p0 + 8u <= chunk_end) {
        const std::uint32_t w1 = word_at(p0 + 4u);
        if (is_valid_texture_blob_ptr(raw, w1, p0 + 8u, chunk_end)) {
            return 8u;
        }
    }

    // Fallback when texture is external (blob_offset == 0)
    if (profile.asset_era >= AssetEra::GM2022_Plus) {
        return 28u;
    }
    return profile.is_gms2 ? 12u : 8u;
}

} // namespace

Status parse_chunk_txtr(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("TXTR"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    const std::size_t header_size = detect_txtr_header_size(iff, bounds.value(), out.profile);

    struct PendingTex {
        TextureSheet sheet{};
        std::uint32_t explicit_size = 0;
        std::uint32_t blob_offset = 0;
    };

    std::vector<PendingTex> pending;
    pending.reserve(bounds.value().pointers.size());
    std::vector<std::uint32_t> sorted_blob_offsets;
    sorted_blob_offsets.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (const Status s = reader.seek(ptr); !s) return s;

        PendingTex pt{};
        if (header_size == 28u) {
            const auto scaled = reader.read_u32();
            const auto mips = reader.read_u32();
            const auto bsize = reader.read_u32();
            const auto w = reader.read_u32();
            const auto h = reader.read_u32();
            const auto idx_in_grp = reader.read_u32();
            const auto boff = reader.read_u32();
            if (!scaled || !mips || !bsize || !w || !h || !idx_in_grp || !boff) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated 28-byte TXTR entry");
            }
            pt.sheet.scaled = scaled.value();
            pt.sheet.generated_mips = mips.value();
            pt.sheet.width = w.value();
            pt.sheet.height = h.value();
            pt.sheet.index_in_group = idx_in_grp.value();
            pt.explicit_size = bsize.value();
            pt.blob_offset = boff.value();
        } else if (header_size == 12u) {
            const auto scaled = reader.read_u32();
            const auto mips = reader.read_u32();
            const auto boff = reader.read_u32();
            if (!scaled || !mips || !boff) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated 12-byte TXTR entry");
            }
            pt.sheet.scaled = scaled.value();
            pt.sheet.generated_mips = mips.value();
            pt.blob_offset = boff.value();
        } else {
            const auto scaled = reader.read_u32();
            const auto boff = reader.read_u32();
            if (!scaled || !boff) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated 8-byte TXTR entry");
            }
            pt.sheet.scaled = scaled.value();
            pt.blob_offset = boff.value();
        }

        if (pt.blob_offset != 0u) {
            sorted_blob_offsets.push_back(pt.blob_offset);
        }
        pending.push_back(pt);
    }

    std::sort(sorted_blob_offsets.begin(), sorted_blob_offsets.end());
    sorted_blob_offsets.erase(
        std::unique(sorted_blob_offsets.begin(), sorted_blob_offsets.end()),
        sorted_blob_offsets.end());

    out.textures.clear();
    out.textures.reserve(pending.size());

    for (auto& pt : pending) {
        if (pt.blob_offset == 0u) {
            pt.sheet.format = TextureFormat::External;
            pt.sheet.blob = ByteSpanRef{0u, 0u};
        } else {
            std::size_t blob_len = pt.explicit_size;
            if (blob_len == 0u || static_cast<std::size_t>(pt.blob_offset) + blob_len > chunk_end) {
                const auto next_it = std::upper_bound(
                    sorted_blob_offsets.begin(),
                    sorted_blob_offsets.end(),
                    pt.blob_offset);
                const std::size_t end_off = (next_it != sorted_blob_offsets.end())
                    ? static_cast<std::size_t>(*next_it)
                    : chunk_end;
                blob_len = (end_off > pt.blob_offset) ? (end_off - pt.blob_offset) : 0u;
            }
            pt.sheet.blob = ByteSpanRef{pt.blob_offset, blob_len};
            if (pt.blob_offset + blob_len <= iff.raw().size()) {
                const auto bytes = iff.raw().subspan(pt.blob_offset, blob_len);
                pt.sheet.format = detect_texture_format(bytes);
                if (pt.sheet.width == 0 || pt.sheet.height == 0) {
                    if (pt.sheet.format == TextureFormat::Png && bytes.size() >= 24) {
                        const auto be32 = [&](std::size_t i) {
                            return (std::uint32_t{bytes[i]} << 24) | (std::uint32_t{bytes[i + 1]} << 16) |
                                   (std::uint32_t{bytes[i + 2]} << 8) | bytes[i + 3];
                        };
                        pt.sheet.width = be32(16);
                        pt.sheet.height = be32(20);
                    } else if ((pt.sheet.format == TextureFormat::GmQoi || pt.sheet.format == TextureFormat::GmBz2Qoi) &&
                               bytes.size() >= 8) {
                        pt.sheet.width = bytes[4] | (bytes[5] << 8);
                        pt.sheet.height = bytes[6] | (bytes[7] << 8);
                    }
                }
            }
        }
        out.textures.push_back(pt.sheet);
    }

    return Status::ok_result();
}

Status parse_chunk_agrp(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("AGRP"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.audio_groups.clear();
    out.audio_groups.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (const Status s = reader.seek(ptr); !s) return s;
        const std::size_t entry_end = bounds.value().entry_end(ptr);

        AudioGroup grp{};
        const auto name_p = reader.read_u32();
        if (!name_p) return name_p.error();
        grp.name = out.resolve_string(name_p.value());

        // GM 2024.14+ adds an optional path string pointer after name.
        if (reader.tell() + 4u <= entry_end && out.profile.asset_era >= AssetEra::GM2024_Plus) {
            if (const auto path_p = reader.read_u32(); path_p && path_p.value() != 0u) {
                grp.path = out.resolve_string(path_p.value());
            }
        }
        out.audio_groups.push_back(std::move(grp));
    }

    return Status::ok_result();
}

namespace {

Result<std::vector<AudioBlob>> parse_audo_from_iff(const IffContainer& iff) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("AUDO"));
    if (chunk == nullptr || chunk->size < 4u) {
        return std::vector<AudioBlob>{};
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s.error();

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    std::vector<AudioBlob> blobs;
    blobs.reserve(ptrs.value().size());

    for (std::uint32_t ptr : ptrs.value()) {
        if (const Status s = reader.seek(ptr); !s) return s.error();
        const auto len = reader.read_u32();
        if (!len) return len.error();
        const std::size_t data_off = reader.tell();
        if (data_off + static_cast<std::size_t>(len.value()) > chunk_end) {
            return Error::make(
                ErrorCode::OutOfBounds,
                log_format("AUDO entry at 0x%x length %u exceeds AUDO chunk boundary", ptr, len.value()));
        }

        AudioBlob blob{};
        blob.data = ByteSpanRef{data_off, len.value()};
        blob.format = detect_audio_format(iff.raw().subspan(data_off, len.value()));
        blobs.push_back(blob);
    }

    return blobs;
}

} // namespace

Status parse_chunk_audo(const IffContainer& iff, GameData& out) {
    auto blobs = parse_audo_from_iff(iff);
    if (!blobs) {
        return blobs.error();
    }
    out.audio_blobs = std::move(blobs.value());
    return Status::ok_result();
}

Result<std::vector<AudioBlob>> parse_audio_group_dat(std::span<const std::uint8_t> dat_bytes) {
    auto iff = IffContainer::parse(dat_bytes);
    if (!iff) {
        return iff.error();
    }
    return parse_audo_from_iff(iff.value());
}

Status parse_chunk_sond(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("SOND"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.sounds.clear();
    out.sounds.reserve(bounds.value().pointers.size());

    // A pair of consecutive records reveals the exact stride, without chunk-end padding.
    const auto& offsets = bounds.value().sorted_offsets;
    if (out.profile.asset_era >= AssetEra::GM2023_Plus && offsets.size() >= 2u &&
        offsets[1] - offsets[0] == 40u) {
        out.profile.has_2024_6_layout = true;
    }

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) {
            out.sounds.emplace_back();
            continue;
        }
        if (const Status s = reader.seek(ptr); !s) return s;
        const std::size_t entry_end = bounds.value().entry_end(ptr);

        SoundAsset snd{};
        const auto name_p = reader.read_u32();
        const auto flags = reader.read_u32();
        const auto type_p = reader.read_u32();
        const auto file_p = reader.read_u32();
        const auto effects = reader.read_u32();
        const auto volume = reader.read_f32();
        const auto pitch = reader.read_f32();
        const auto group_or_preload = reader.read_i32();
        const auto audio_id = reader.read_i32();
        if (!name_p || !flags || !type_p || !file_p || !effects || !volume || !pitch || !group_or_preload || !audio_id) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated SOND entry");
        }

        snd.name = out.resolve_string(name_p.value());
        snd.flags = flags.value();
        snd.type_ext = out.resolve_string(type_p.value());
        snd.file_name = out.resolve_string(file_p.value());
        snd.effects = effects.value();
        snd.volume = volume.value();
        snd.pitch = pitch.value();
        // Audio groups arrived in WAD 14. Legacy sound kinds still store Preload here.
        if (out.profile.wad_version >= 14u && snd.flags >= 100u && snd.flags <= 103u) {
            snd.group_id = group_or_preload.value();
        } else {
            snd.preload = group_or_preload.value() != 0;
        }
        snd.audio_id = audio_id.value();

        // GM 2024.6+ appends a 4-byte float audio_length (40-byte entry stride).
        if (out.profile.has_2024_6_layout ||
            (offsets.size() == 1u && out.profile.asset_era >= AssetEra::GM2023_Plus &&
             reader.tell() <= entry_end && entry_end - reader.tell() >= 4u)) {
            if (reader.tell() > entry_end || entry_end - reader.tell() < 4u) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated SOND audio length");
            }
            const auto len = reader.read_f32();
            if (!len) return len.error();
            // Pre-2024.6 singleton records can end in zero alignment padding.
            if (out.profile.has_2024_6_layout || (std::isfinite(len.value()) && len.value() > 0.0f)) {
                snd.audio_length = len.value();
                out.profile.has_2024_6_layout = true;
            }
        }

        out.sounds.push_back(std::move(snd));
    }

    return Status::ok_result();
}

Status parse_chunk_shdr(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("SHDR"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.shaders.clear();
    out.shaders.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) {
            out.shaders.emplace_back();
            continue;
        }
        if (const Status s = reader.seek(ptr); !s) return s;
        const std::size_t entry_end = bounds.value().entry_end(ptr);

        ShaderAsset sh{};
        const auto name_p = reader.read_u32();
        const auto raw_type = reader.read_u32();
        const auto gles_v = reader.read_u32();
        const auto gles_f = reader.read_u32();
        const auto gl_v = reader.read_u32();
        const auto gl_f = reader.read_u32();
        const auto hlsl9_v = reader.read_u32();
        const auto hlsl9_f = reader.read_u32();
        if (!name_p || !raw_type || !gles_v || !gles_f || !gl_v || !gl_f || !hlsl9_v || !hlsl9_f) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated SHDR entry");
        }

        sh.name = out.resolve_string(name_p.value());
        sh.extended = (raw_type.value() & 0x80000000u) != 0u;
        sh.shader_type = raw_type.value() & 0x7FFFFFFFu;
        sh.glsl_es_vertex = out.resolve_string(gles_v.value());
        sh.glsl_es_fragment = out.resolve_string(gles_f.value());
        sh.glsl_vertex = out.resolve_string(gl_v.value());
        sh.glsl_fragment = out.resolve_string(gl_f.value());
        sh.hlsl9_vertex = out.resolve_string(hlsl9_v.value());
        sh.hlsl9_fragment = out.resolve_string(hlsl9_f.value());

        // HLSL11 binary offsets (2 * u32) followed by vertex attribute string list.
        if (reader.tell() + 12u <= entry_end) {
            (void)reader.skip(8u);
            const auto attr_count = reader.read_u32();
            if (attr_count && attr_count.value() <= 64u &&
                reader.tell() + static_cast<std::size_t>(attr_count.value()) * 4u <= entry_end) {
                sh.vertex_attributes.reserve(attr_count.value());
                for (std::uint32_t i = 0; i < attr_count.value(); ++i) {
                    if (const auto ap = reader.read_u32(); ap) {
                        sh.vertex_attributes.push_back(out.resolve_string(ap.value()));
                    }
                }
            }
        }

        out.shaders.push_back(std::move(sh));
    }

    return Status::ok_result();
}

namespace {

// Detects how many 4-byte optional header fields (0..4: ascender_offset, ascender, sdf_spread, line_height)
// sit between scale_y and the glyph pointer list using the exact glyph pointer-table layout invariant.
int detect_font_extra_fields(
    std::span<const std::uint8_t> raw,
    std::size_t after_scale_y,
    std::size_t entry_end) noexcept {
    BinaryReader probe(raw);
    for (int extra = 0; extra <= 4; ++extra) {
        const std::size_t list_pos = after_scale_y + static_cast<std::size_t>(extra) * 4u;
        if (list_pos + 4u > entry_end) {
            break;
        }
        if (!probe.seek(list_pos)) {
            continue;
        }
        const auto count = probe.read_u32();
        if (!count) {
            continue;
        }
        const std::size_t expected_first_glyph = list_pos + 4u + static_cast<std::size_t>(count.value()) * 4u;
        if (count.value() == 0u) {
            if (expected_first_glyph <= entry_end && entry_end - expected_first_glyph <= 8u) {
                return extra;
            }
            continue;
        }
        if (expected_first_glyph >= entry_end || count.value() > 65536u) {
            continue;
        }
        const auto first_ptr = probe.read_u32();
        if (first_ptr && static_cast<std::size_t>(first_ptr.value()) == expected_first_glyph) {
            return extra;
        }
    }
    return 0;
}

} // namespace

Status parse_chunk_font(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("FONT"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.fonts.clear();
    out.fonts.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) {
            out.fonts.emplace_back();
            continue;
        }
        if (const Status s = reader.seek(ptr); !s) return s;
        const std::size_t entry_end = bounds.value().entry_end(ptr);

        FontAsset fnt{};
        const auto name_p = reader.read_u32();
        const auto disp_p = reader.read_u32();
        const auto raw_size = reader.read_u32();
        const auto bold = reader.read_u32();
        const auto italic = reader.read_u32();
        const auto range_packed = reader.read_u32();
        const auto range_end = reader.read_u32();
        const auto tpag_p = reader.read_u32();
        const auto scale_x = reader.read_f32();
        const auto scale_y = reader.read_f32();
        if (!name_p || !disp_p || !raw_size || !bold || !italic ||
            !range_packed || !range_end || !tpag_p || !scale_x || !scale_y) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated FONT header");
        }

        fnt.name = out.resolve_string(name_p.value());
        fnt.display_name = out.resolve_string(disp_p.value());

        // In GMS2.3+, em_size is stored as a negative float bit pattern; earlier versions store positive u32.
        if ((raw_size.value() & 0x80000000u) != 0u) {
            const float fval = std::bit_cast<float>(raw_size.value());
            fnt.em_size = std::fabs(fval);
        } else {
            fnt.em_size = static_cast<float>(raw_size.value());
        }

        fnt.bold = (bold.value() != 0u);
        fnt.italic = (italic.value() != 0u);
        fnt.range_start = static_cast<std::uint16_t>(range_packed.value() & 0xFFFFu);
        fnt.charset = static_cast<std::uint8_t>((range_packed.value() >> 16u) & 0xFFu);
        fnt.anti_aliasing = static_cast<std::uint8_t>((range_packed.value() >> 24u) & 0xFFu);
        fnt.range_end = range_end.value();
        fnt.tpag_index = out.resolve_tpag(tpag_p.value());
        fnt.scale_x = scale_x.value();
        fnt.scale_y = scale_y.value();

        const int extra_fields = detect_font_extra_fields(iff.raw(), reader.tell(), entry_end);
        if (extra_fields >= 1) {
            if (const auto v = reader.read_i32(); v) fnt.ascender_offset = v.value();
        }
        if (extra_fields >= 2) {
            if (const auto v = reader.read_i32(); v) fnt.ascender = v.value();
        }
        if (extra_fields >= 3) {
            if (const auto v = reader.read_i32(); v) fnt.sdf_spread = v.value();
        }
        if (extra_fields >= 4) {
            if (const auto v = reader.read_i32(); v) fnt.line_height = v.value();
        }

        const auto glyph_ptrs = read_pointer_list(reader);
        if (!glyph_ptrs) return glyph_ptrs.error();

        fnt.glyphs.reserve(glyph_ptrs.value().size());
        for (std::uint32_t gptr : glyph_ptrs.value()) {
            if (const Status s = reader.seek(gptr); !s) return s;
            FontGlyph g{};
            const auto ch = reader.read_u16();
            const auto gx = reader.read_u16();
            const auto gy = reader.read_u16();
            const auto gw = reader.read_u16();
            const auto gh = reader.read_u16();
            const auto sh = reader.read_i16();
            const auto off = reader.read_i16();
            if (!ch || !gx || !gy || !gw || !gh || !sh || !off) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated FONT glyph");
            }
            g.character = ch.value();
            g.x = gx.value();
            g.y = gy.value();
            g.w = gw.value();
            g.h = gh.value();
            g.shift = sh.value();
            g.offset = off.value();

            if (reader.tell() + 4u <= entry_end) {
                // Kerning count (preceded by 2B padding in GMS 2.3+ / WAD 17)
                const auto pad_or_cnt = reader.read_u16();
                if (pad_or_cnt && pad_or_cnt.value() == 0u && reader.tell() + 2u <= entry_end) {
                    const auto kcnt = reader.read_u16();
                    if (kcnt && reader.tell() + static_cast<std::size_t>(kcnt.value()) * 4u <= entry_end) {
                        g.kerning.reserve(kcnt.value());
                        for (std::uint16_t k = 0; k < kcnt.value(); ++k) {
                            const auto other = reader.read_i16();
                            const auto amt = reader.read_i16();
                            if (!other || !amt) break;
                            g.kerning.push_back(FontKerning{other.value(), amt.value()});
                        }
                    }
                }
            }
            fnt.glyphs.push_back(std::move(g));
        }

        out.fonts.push_back(std::move(fnt));
    }

    return Status::ok_result();
}

} // namespace gms
