#include "wad/chunk_modern.h"

#include "core/binary_reader.h"

namespace gms {

namespace {

Status parse_versioned_named_blobs(
    const IffContainer& iff,
    FourCC id,
    const GameData& data,
    std::vector<NamedBlobEntry>& out_entries,
    bool has_version_header) {
    const ChunkSlice* chunk = iff.find_chunk(id);
    if (chunk == nullptr || chunk->size < (has_version_header ? 8u : 4u)) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    if (has_version_header) {
        const auto ver = reader.read_u32();
        if (!ver) return ver.error();
    }

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out_entries.clear();
    out_entries.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u || ptr >= chunk_end) continue;
        const std::size_t entry_end = bounds.value().entry_end(ptr);
        if (const Status s = reader.seek(ptr); !s) return s;

        NamedBlobEntry entry{};
        if (ptr + 4u <= entry_end) {
            if (const auto name_p = reader.read_u32(); name_p) {
                entry.name = data.resolve_string(name_p.value());
            }
        }
        entry.raw = ByteSpanRef{ptr, (entry_end > ptr) ? (entry_end - ptr) : 0u};
        out_entries.push_back(std::move(entry));
    }

    return Status::ok_result();
}

} // namespace

Status parse_chunk_feds(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("FEDS"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ver = reader.read_u32();
    if (!ver) return ver.error();

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.filter_effect_defs.clear();
    out.filter_effect_defs.reserve(ptrs.value().size());
    for (std::uint32_t ptr : ptrs.value()) {
        if (ptr == 0u || ptr + 8u > chunk_end) continue;
        if (const Status s = reader.seek(ptr); !s) return s;
        const auto name_p = reader.read_u32();
        const auto val_p = reader.read_u32();
        if (!name_p || !val_p) return Error::make(ErrorCode::InvalidFormat, "Truncated FEDS entry");
        out.filter_effect_defs.push_back(FilterEffectDef{
            out.resolve_string(name_p.value()),
            out.resolve_string(val_p.value()),
        });
    }
    return Status::ok_result();
}

Status parse_chunk_acrv(const IffContainer& iff, GameData& out) {
    return parse_versioned_named_blobs(iff, FourCC::from("ACRV"), out, out.anim_curves, true);
}

Status parse_chunk_seqn(const IffContainer& iff, GameData& out) {
    return parse_versioned_named_blobs(iff, FourCC::from("SEQN"), out, out.sequences, true);
}

Status parse_chunk_psem(const IffContainer& iff, GameData& out) {
    return parse_versioned_named_blobs(iff, FourCC::from("PSEM"), out, out.ps_emitters, true);
}

Status parse_chunk_psys(const IffContainer& iff, GameData& out) {
    return parse_versioned_named_blobs(iff, FourCC::from("PSYS"), out, out.ps_systems, true);
}

Status parse_chunk_uilr(const IffContainer& iff, GameData& out) {
    return parse_versioned_named_blobs(iff, FourCC::from("UILR"), out, out.ui_layers, false);
}

} // namespace gms
