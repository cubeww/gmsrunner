#include "core/binary_reader.h"

#include "core/log.h"

#include <bit>
#include <cstring>

namespace gms {

BinaryReader::BinaryReader(std::span<const std::uint8_t> data) noexcept : data_(data) {}

Status BinaryReader::ensure(std::size_t count) const {
    if (count > remaining()) {
        return Error::make(
            ErrorCode::OutOfBounds,
            log_format(
                "BinaryReader out of bounds: need %zu bytes at offset %zu (size %zu)",
                count,
                pos_,
                data_.size()));
    }
    return Status::ok_result();
}

Status BinaryReader::seek(std::size_t offset) {
    if (offset > data_.size()) {
        return Error::make(
            ErrorCode::OutOfBounds,
            log_format("BinaryReader seek %zu exceeds buffer size %zu", offset, data_.size()));
    }
    pos_ = offset;
    return Status::ok_result();
}

Status BinaryReader::skip(std::size_t count) {
    if (const Status s = ensure(count); !s) {
        return s;
    }
    pos_ += count;
    return Status::ok_result();
}

Status BinaryReader::align(std::size_t alignment) {
    if (alignment == 0) {
        return Status::ok_result();
    }
    const std::size_t rem = pos_ % alignment;
    if (rem == 0) {
        return Status::ok_result();
    }
    return skip(alignment - rem);
}

Result<std::uint8_t> BinaryReader::read_u8() {
    if (const Status s = ensure(1); !s) {
        return s.error();
    }
    return data_[pos_++];
}

Result<std::int8_t> BinaryReader::read_i8() {
    const auto v = read_u8();
    if (!v) {
        return v.error();
    }
    return static_cast<std::int8_t>(v.value());
}

Result<std::uint16_t> BinaryReader::read_u16() {
    if (const Status s = ensure(2); !s) {
        return s.error();
    }
    const std::uint16_t value =
        static_cast<std::uint16_t>(data_[pos_]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data_[pos_ + 1]) << 8u);
    pos_ += 2;
    return value;
}

Result<std::int16_t> BinaryReader::read_i16() {
    const auto v = read_u16();
    if (!v) {
        return v.error();
    }
    return static_cast<std::int16_t>(v.value());
}

Result<std::uint32_t> BinaryReader::read_u32() {
    if (const Status s = ensure(4); !s) {
        return s.error();
    }
    const std::uint32_t value =
        static_cast<std::uint32_t>(data_[pos_]) |
        (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8u) |
        (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16u) |
        (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24u);
    pos_ += 4;
    return value;
}

Result<std::int32_t> BinaryReader::read_i32() {
    const auto v = read_u32();
    if (!v) {
        return v.error();
    }
    return static_cast<std::int32_t>(v.value());
}

Result<std::uint64_t> BinaryReader::read_u64() {
    if (const Status s = ensure(8); !s) {
        return s.error();
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(data_[pos_ + i]) << (i * 8u);
    }
    pos_ += 8;
    return value;
}

Result<std::int64_t> BinaryReader::read_i64() {
    const auto v = read_u64();
    if (!v) {
        return v.error();
    }
    return static_cast<std::int64_t>(v.value());
}

Result<float> BinaryReader::read_f32() {
    const auto bits = read_u32();
    if (!bits) {
        return bits.error();
    }
    return std::bit_cast<float>(bits.value());
}

Result<double> BinaryReader::read_f64() {
    const auto bits = read_u64();
    if (!bits) {
        return bits.error();
    }
    return std::bit_cast<double>(bits.value());
}

Result<FourCC> BinaryReader::read_fourcc() {
    if (const Status s = ensure(4); !s) {
        return s.error();
    }
    FourCC cc{{
        static_cast<char>(data_[pos_]),
        static_cast<char>(data_[pos_ + 1]),
        static_cast<char>(data_[pos_ + 2]),
        static_cast<char>(data_[pos_ + 3]),
    }};
    pos_ += 4;
    return cc;
}

Result<std::span<const std::uint8_t>> BinaryReader::read_bytes(std::size_t count) {
    if (const Status s = ensure(count); !s) {
        return s.error();
    }
    auto out = data_.subspan(pos_, count);
    pos_ += count;
    return out;
}

Result<std::span<const std::uint8_t>> BinaryReader::slice(std::size_t offset, std::size_t count) const {
    if (offset > data_.size() || count > data_.size() - offset) {
        return Error::make(
            ErrorCode::OutOfBounds,
            log_format(
                "BinaryReader slice [%zu, +%zu) exceeds buffer size %zu",
                offset,
                count,
                data_.size()));
    }
    return data_.subspan(offset, count);
}

Result<std::string_view> BinaryReader::read_cstr_at(std::size_t offset) const {
    if (offset >= data_.size()) {
        return Error::make(
            ErrorCode::OutOfBounds,
            log_format("BinaryReader cstr offset %zu out of bounds (size %zu)", offset, data_.size()));
    }
    const std::uint8_t* start = data_.data() + offset;
    const std::size_t max_len = data_.size() - offset;
    const void* nul = std::memchr(start, 0, max_len);
    const std::size_t len = (nul != nullptr)
        ? static_cast<std::size_t>(static_cast<const std::uint8_t*>(nul) - start)
        : max_len;
    return std::string_view(reinterpret_cast<const char*>(start), len);
}

} // namespace gms
