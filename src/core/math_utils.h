#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace gms {

inline constexpr double kDefaultMathEpsilon = 1e-5;
inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kDegToRad = kPi / 180.0;
inline constexpr double kRadToDeg = 180.0 / kPi;

[[nodiscard]] inline bool gm_real_truthy(double value) noexcept {
    return value >= 0.5;
}

[[nodiscard]] inline bool gm_real_equal(double a, double b, double epsilon = kDefaultMathEpsilon) noexcept {
    return std::fabs(a - b) <= epsilon;
}

struct Mat4 {
    std::array<float, 16> m = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    static Mat4 identity() noexcept {
        return Mat4{};
    }

    static Mat4 ortho(float left, float right, float bottom, float top, float near_z, float far_z) noexcept {
        Mat4 out{};
        out.m.fill(0.0f);
        out.m[0] = 2.0f / (right - left);
        out.m[5] = 2.0f / (top - bottom);
        out.m[10] = -2.0f / (far_z - near_z);
        out.m[12] = -(right + left) / (right - left);
        out.m[13] = -(top + bottom) / (top - bottom);
        out.m[14] = -(far_z + near_z) / (far_z - near_z);
        out.m[15] = 1.0f;
        return out;
    }
};

} // namespace gms
