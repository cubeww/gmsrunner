#pragma once

#include "core/binary_reader.h"
#include "core/result.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace gms {

struct ChunkSlice {
    FourCC id{};
    std::size_t header_offset = 0;
    std::size_t payload_offset = 0;
    std::uint32_t size = 0;
};

class IffContainer {
public:
    static Result<IffContainer> parse(std::span<const std::uint8_t> data);

    [[nodiscard]] std::span<const std::uint8_t> raw() const noexcept { return data_; }
    [[nodiscard]] std::uint32_t form_size() const noexcept { return form_size_; }
    [[nodiscard]] const std::vector<ChunkSlice>& chunks() const noexcept { return chunks_; }

    [[nodiscard]] bool has_chunk(FourCC id) const noexcept;
    [[nodiscard]] const ChunkSlice* find_chunk(FourCC id) const noexcept;
    [[nodiscard]] Result<std::span<const std::uint8_t>> chunk_payload(FourCC id) const;

private:
    std::span<const std::uint8_t> data_;
    std::uint32_t form_size_ = 0;
    std::vector<ChunkSlice> chunks_;
    std::unordered_map<std::uint32_t, std::size_t> chunk_index_;
};

// Reads a standard GameMaker pointer list (count + count u32 absolute file offsets).
Result<std::vector<std::uint32_t>> read_pointer_list(BinaryReader& reader);

// Reads a pointer list and returns sorted non-zero offsets plus chunk_end so callers
// can safely compute per-entry upper bounds even when entries are out-of-order.
struct PointerListBounds {
    std::vector<std::uint32_t> pointers;
    std::vector<std::uint32_t> sorted_offsets;
    std::size_t chunk_end = 0;

    [[nodiscard]] std::size_t entry_end(std::uint32_t ptr) const noexcept;
};

Result<PointerListBounds> read_pointer_list_with_bounds(BinaryReader& reader, std::size_t chunk_end);

} // namespace gms
