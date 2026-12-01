#pragma once

#include "core/result.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace gms {

struct FourCC {
    std::array<char, 4> chars = {'\0', '\0', '\0', '\0'};

    [[nodiscard]] constexpr std::uint32_t as_u32() const noexcept {
        return static_cast<std::uint32_t>(static_cast<std::uint8_t>(chars[0])) |
               (static_cast<std::uint32_t>(static_cast<std::uint8_t>(chars[1])) << 8u) |
               (static_cast<std::uint32_t>(static_cast<std::uint8_t>(chars[2])) << 16u) |
               (static_cast<std::uint32_t>(static_cast<std::uint8_t>(chars[3])) << 24u);
    }

    [[nodiscard]] std::string_view as_view() const noexcept {
        return std::string_view(chars.data(), chars.size());
    }

    [[nodiscard]] constexpr bool operator==(const FourCC& other) const noexcept = default;

    [[nodiscard]] static constexpr FourCC from(const char (&lit)[5]) noexcept {
        return FourCC{{lit[0], lit[1], lit[2], lit[3]}};
    }
};

class BinaryReader {
public:
    explicit BinaryReader(std::span<const std::uint8_t> data) noexcept;

    [[nodiscard]] std::size_t size() const noexcept { return data_.size(); }
    [[nodiscard]] std::size_t tell() const noexcept { return pos_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return data_.size() - pos_; }
    [[nodiscard]] bool eof() const noexcept { return pos_ >= data_.size(); }
    [[nodiscard]] std::span<const std::uint8_t> raw() const noexcept { return data_; }

    Status seek(std::size_t offset);
    Status skip(std::size_t count);
    Status align(std::size_t alignment);

    Result<std::uint8_t> read_u8();
    Result<std::int8_t> read_i8();
    Result<std::uint16_t> read_u16();
    Result<std::int16_t> read_i16();
    Result<std::uint32_t> read_u32();
    Result<std::int32_t> read_i32();
    Result<std::uint64_t> read_u64();
    Result<std::int64_t> read_i64();
    Result<float> read_f32();
    Result<double> read_f64();
    Result<FourCC> read_fourcc();

    Result<std::span<const std::uint8_t>> read_bytes(std::size_t count);
    Result<std::span<const std::uint8_t>> slice(std::size_t offset, std::size_t count) const;
    Result<std::string_view> read_cstr_at(std::size_t offset) const;

private:
    Status ensure(std::size_t count) const;

    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
};

} // namespace gms
