#pragma once

#include "runtime/game_runtime.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>

namespace gms {

// GMS1 save buffers have alignment 1 and use little-endian buffer_* scalars.
class SaveArchive {
public:
    explicit SaveArchive(std::span<const std::uint8_t> input) : input_(input) {}
    explicit SaveArchive(std::vector<std::uint8_t>& output) : output_(&output) {}

    bool reading() const noexcept { return output_ == nullptr; }
    bool good() const noexcept { return good_; }
    std::uint8_t wad_version = 0;
    std::int32_t version = 851;
    // WAD 15+ has separate compiler-assigned global and instance slots.
    struct VariableSlots {
        std::vector<std::uint32_t> globals;
        std::vector<std::uint32_t> instances;
    };
    std::optional<VariableSlots> variable_slots;
    void fail() noexcept { good_ = false; }
    std::size_t remaining() const noexcept { return input_.size(); }
    template<typename T> void i16(T& n) { number<std::int16_t>(n); }
    template<typename T> void i64(T& n) { number<std::int64_t>(n); }
    template<typename T> void i32(T& n) { number<std::int32_t>(n); }
    template<typename T> void u32(T& n) { number<std::uint32_t>(n); }
    template<typename T> void f32(T& n) { number<float>(n); }
    template<typename T> void f64(T& n) { number<double>(n); }
    void string(std::string& value);
    std::int32_t count(std::size_t writing_count, std::size_t min_bytes = 1);

private:
    template<typename Dst, typename Src> Dst convert(Src value) {
        if constexpr (std::is_integral_v<Dst> && std::is_floating_point_v<Src>) {
            const double n = std::trunc(static_cast<double>(value));
            if (!std::isfinite(n) || n < std::numeric_limits<Dst>::lowest() ||
                n > std::numeric_limits<Dst>::max()) {
                fail();
                return {};
            }
        }
        return static_cast<Dst>(value);
    }

    template<typename Wire, typename T> void number(T& value) {
        if (!good_) return;
        std::array<std::uint8_t, sizeof(Wire)> bytes{};
        if (reading()) {
            if (input_.size() < bytes.size()) { fail(); return; }
            std::memcpy(bytes.data(), input_.data(), bytes.size());
            input_ = input_.subspan(bytes.size());
            if constexpr (std::endian::native == std::endian::big) std::reverse(bytes.begin(), bytes.end());
            value = convert<T>(std::bit_cast<Wire>(bytes));
        } else {
            bytes = std::bit_cast<decltype(bytes)>(convert<Wire>(value));
            if constexpr (std::endian::native == std::endian::big) std::reverse(bytes.begin(), bytes.end());
            output_->insert(output_->end(), bytes.begin(), bytes.end());
        }
    }

    std::span<const std::uint8_t> input_;
    std::vector<std::uint8_t>* output_ = nullptr;
    bool good_ = true;
};

void save_instance(SaveArchive& ar, Vm& vm, InstanceObject& instance);
void save_global_variables(SaveArchive& ar, Vm& vm, GlobalScope& scope);
void save_room_layout(SaveArchive& ar, SavedRoom& room);
void save_room_tiles(SaveArchive& ar, SavedRoom& room);
void save_virtual_keys(SaveArchive& ar, std::vector<VirtualKey>& keys);

} // namespace gms
