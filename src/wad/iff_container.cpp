#include "wad/iff_container.h"

#include "core/log.h"

#include <algorithm>

namespace gms {

Result<IffContainer> IffContainer::parse(std::span<const std::uint8_t> data) {
    if (data.size() < 8u) {
        return Error::make(ErrorCode::InvalidFormat, "IFF buffer smaller than 8-byte FORM header");
    }

    BinaryReader reader(data);
    const auto magic = reader.read_fourcc();
    const auto form_size = reader.read_u32();
    if (!magic || !form_size) {
        return Error::make(ErrorCode::InvalidFormat, "Failed to read FORM header");
    }
    if (magic.value() != FourCC::from("FORM")) {
        return Error::make(
            ErrorCode::InvalidFormat,
            log_format("Invalid IFF magic '%.4s' (expected 'FORM')", magic.value().chars.data()));
    }

    const std::size_t form_end = 8u + static_cast<std::size_t>(form_size.value());
    if (form_end > data.size()) {
        return Error::make(
            ErrorCode::InvalidFormat,
            log_format(
                "Declared FORM length (%u) exceeds file size (%zu)",
                form_size.value(),
                data.size()));
    }

    IffContainer out;
    out.data_ = data;
    out.form_size_ = form_size.value();

    while (reader.tell() < form_end) {
        if (reader.tell() + 8u > form_end) {
            return Error::make(
                ErrorCode::InvalidFormat,
                log_format("Truncated chunk header at offset 0x%zx", reader.tell()));
        }

        const std::size_t header_off = reader.tell();
        const auto cc = reader.read_fourcc();
        const auto sz = reader.read_u32();
        if (!cc || !sz) {
            return Error::make(ErrorCode::InvalidFormat, "Failed to read chunk header");
        }

        const std::size_t payload_off = reader.tell();
        if (payload_off + static_cast<std::size_t>(sz.value()) > form_end) {
            return Error::make(
                ErrorCode::InvalidFormat,
                log_format(
                    "Chunk '%.4s' at 0x%zx with size %u exceeds FORM boundary (0x%zx)",
                    cc.value().chars.data(),
                    header_off,
                    sz.value(),
                    form_end));
        }

        const std::size_t idx = out.chunks_.size();
        out.chunks_.push_back(ChunkSlice{cc.value(), header_off, payload_off, sz.value()});
        out.chunk_index_[cc.value().as_u32()] = idx;

        if (const Status s = reader.skip(sz.value()); !s) {
            return s.error();
        }
    }

    return out;
}

bool IffContainer::has_chunk(FourCC id) const noexcept {
    return chunk_index_.contains(id.as_u32());
}

const ChunkSlice* IffContainer::find_chunk(FourCC id) const noexcept {
    const auto it = chunk_index_.find(id.as_u32());
    if (it == chunk_index_.end()) {
        return nullptr;
    }
    return &chunks_[it->second];
}

Result<std::span<const std::uint8_t>> IffContainer::chunk_payload(FourCC id) const {
    const ChunkSlice* slice = find_chunk(id);
    if (slice == nullptr) {
        return Error::make(
            ErrorCode::NotFound,
            log_format("Chunk '%.4s' not present in IFF container", id.chars.data()));
    }
    return data_.subspan(slice->payload_offset, slice->size);
}

Result<std::vector<std::uint32_t>> read_pointer_list(BinaryReader& reader) {
    const auto count = reader.read_u32();
    if (!count) {
        return count.error();
    }
    if (static_cast<std::size_t>(count.value()) * 4u > reader.remaining()) {
        return Error::make(
            ErrorCode::OutOfBounds,
            log_format(
                "Pointer list count %u exceeds remaining bytes (%zu)",
                count.value(),
                reader.remaining()));
    }
    std::vector<std::uint32_t> ptrs(count.value());
    for (std::uint32_t i = 0; i < count.value(); ++i) {
        const auto p = reader.read_u32();
        if (!p) {
            return p.error();
        }
        ptrs[i] = p.value();
    }
    return ptrs;
}

Result<PointerListBounds> read_pointer_list_with_bounds(BinaryReader& reader, std::size_t chunk_end) {
    auto ptrs = read_pointer_list(reader);
    if (!ptrs) {
        return ptrs.error();
    }

    PointerListBounds out;
    out.pointers = std::move(ptrs.value());
    out.chunk_end = chunk_end;
    out.sorted_offsets.reserve(out.pointers.size());
    for (std::uint32_t p : out.pointers) {
        if (p != 0u) {
            out.sorted_offsets.push_back(p);
        }
    }
    std::sort(out.sorted_offsets.begin(), out.sorted_offsets.end());
    out.sorted_offsets.erase(
        std::unique(out.sorted_offsets.begin(), out.sorted_offsets.end()),
        out.sorted_offsets.end());
    return out;
}

std::size_t PointerListBounds::entry_end(std::uint32_t ptr) const noexcept {
    const auto it = std::upper_bound(sorted_offsets.begin(), sorted_offsets.end(), ptr);
    if (it != sorted_offsets.end() && static_cast<std::size_t>(*it) <= chunk_end) {
        return static_cast<std::size_t>(*it);
    }
    return chunk_end;
}

} // namespace gms
