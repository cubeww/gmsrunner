#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <random>

namespace gms {

// The native WAD 16 runner shares one WELL512 stream between GML and DS shuffles.
class RunnerRandom {
public:
    using result_type = std::uint32_t;
    static constexpr result_type min() { return 0; }
    static constexpr result_type max() { return UINT32_MAX; }

    void configure(bool native, result_type initial_seed) {
        native_ = native;
        polynomial_ = 0xDA442D24u;
        seed(initial_seed);
    }
    bool native() const { return native_; }
    void use_old_polynomial(bool old) { polynomial_ = old ? 0xDA442D20u : 0xDA442D24u; }
    void seed(result_type s) {
        fallback_.seed(s);
        for (auto& word : state_) {
            s = static_cast<result_type>(std::bit_cast<std::int32_t>(214013u * s + 2531011u) >> 16) & 0x7fffffffu;
            word = s;
        }
        index_ = 0;
    }
    result_type operator()() {
        if (!native_) return static_cast<result_type>(fallback_());
        const auto a = state_[index_];
        const auto b = state_[(index_ + 13) & 15];
        const auto mix = a ^ b ^ (a << 16) ^ (b << 15);
        auto c = state_[(index_ + 9) & 15];
        c ^= c >> 11;
        const auto d = state_[index_] = mix ^ c;
        index_ = (index_ + 15) & 15;
        auto& last = state_[index_];
        last ^= (last << 2) ^ c ^ ((d << 5) & polynomial_) ^ (mix << 18) ^ (c << 28);
        return last;
    }
    double unit() {
        return native_ ? (*this)() * 0x1p-32 : std::uniform_real_distribution<double>(0.0, 1.0)(fallback_);
    }
    std::uint64_t integer63() {
        const std::uint64_t lo = (*this)();
        return lo | (static_cast<std::uint64_t>((*this)() & 0x7fffffffu) << 32);
    }

private:
    bool native_ = false;
    std::mt19937 fallback_{0x12345678u};
    std::array<result_type, 16> state_{};
    unsigned index_ = 0;
    result_type polynomial_ = 0xDA442D24u;
};

} // namespace gms
