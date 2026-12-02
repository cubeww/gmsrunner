#pragma once

#include <array>
#include <cmath>
#include <cstring>

namespace gms {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3 operator+(const Vec3& o) const noexcept { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const noexcept { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const noexcept { return {x * s, y * s, z * s}; }

    [[nodiscard]] float dot(const Vec3& o) const noexcept { return x * o.x + y * o.y + z * o.z; }
    [[nodiscard]] Vec3 cross(const Vec3& o) const noexcept {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
    [[nodiscard]] float length() const noexcept { return std::sqrt(x * x + y * y + z * z); }
    [[nodiscard]] Vec3 normalized() const noexcept {
        const float len = length();
        return (len > 1e-7f) ? Vec3{x / len, y / len, z / len} : Vec3{0.0f, 0.0f, 0.0f};
    }
};

// 4x4 matrix stored in GameMaker / D3D row-vector memory layout (m[12..14] = translation).
// Because row-vector (v * M) has identical memory layout to OpenGL column-major (M_gl * v),
// uploading m directly via glUniformMatrix4fv(..., GL_FALSE, m) computes u_proj * u_view * u_world * v.
struct Mat4 {
    std::array<float, 16> m{
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    static constexpr float kPi = 3.14159265358979323846f;
    static constexpr float kDeg2Rad = kPi / 180.0f;

    [[nodiscard]] const float* data() const noexcept { return m.data(); }
    [[nodiscard]] float* data() noexcept { return m.data(); }

    static Mat4 identity() noexcept { return Mat4{}; }

    [[nodiscard]] Mat4 flipped_clip_y() const noexcept {
        Mat4 out = *this;
        for (std::size_t i = 1; i < out.m.size(); i += 4) out.m[i] = -out.m[i];
        return out;
    }

    // Row-vector multiplication: v * (a * b) == (v * a) * b.
    static Mat4 multiply(const Mat4& a, const Mat4& b) noexcept {
        Mat4 out{};
        for (std::size_t r = 0; r < 4u; ++r) {
            const float a0 = a.m[r * 4u + 0u];
            const float a1 = a.m[r * 4u + 1u];
            const float a2 = a.m[r * 4u + 2u];
            const float a3 = a.m[r * 4u + 3u];
            for (std::size_t c = 0; c < 4u; ++c) {
                out.m[r * 4u + c] =
                    a0 * b.m[0u * 4u + c] +
                    a1 * b.m[1u * 4u + c] +
                    a2 * b.m[2u * 4u + c] +
                    a3 * b.m[3u * 4u + c];
            }
        }
        return out;
    }

    static Mat4 translation(float x, float y, float z) noexcept {
        Mat4 out{};
        out.m[12] = x;
        out.m[13] = y;
        out.m[14] = z;
        return out;
    }

    static Mat4 scaling(float x, float y, float z) noexcept {
        Mat4 out{};
        out.m[0] = x;
        out.m[5] = y;
        out.m[10] = z;
        return out;
    }

    // Matches GameMaker Matrix.js / D3D9 handedness:
    // SetXRotation/SetYRotation/SetZRotation use positive angle in degrees.
    static Mat4 rotation_x(float angle_deg) noexcept {
        Mat4 out{};
        const float a = angle_deg * kDeg2Rad;
        const float s = std::sin(a);
        const float c = std::cos(a);
        out.m[5] = c;
        out.m[6] = -s;
        out.m[9] = s;
        out.m[10] = c;
        return out;
    }

    static Mat4 rotation_y(float angle_deg) noexcept {
        Mat4 out{};
        const float a = angle_deg * kDeg2Rad;
        const float s = std::sin(a);
        const float c = std::cos(a);
        out.m[0] = c;
        out.m[2] = s;
        out.m[8] = -s;
        out.m[10] = c;
        return out;
    }

    static Mat4 rotation_z(float angle_deg) noexcept {
        Mat4 out{};
        const float a = angle_deg * kDeg2Rad;
        const float s = std::sin(a);
        const float c = std::cos(a);
        out.m[0] = c;
        out.m[1] = -s;
        out.m[4] = s;
        out.m[5] = c;
        return out;
    }

    static Mat4 rotation_axis(float ax, float ay, float az, float angle_deg) noexcept {
        const Vec3 u = Vec3{ax, ay, az}.normalized();
        if (u.length() < 1e-6f) {
            return identity();
        }
        const float a = -angle_deg * kDeg2Rad;
        const float c = std::cos(a);
        const float s = std::sin(a);
        const float t = 1.0f - c;

        Mat4 out{};
        out.m[0] = t * u.x * u.x + c;
        out.m[1] = t * u.x * u.y + s * u.z;
        out.m[2] = t * u.x * u.z - s * u.y;
        out.m[4] = t * u.x * u.y - s * u.z;
        out.m[5] = t * u.y * u.y + c;
        out.m[6] = t * u.y * u.z + s * u.x;
        out.m[8] = t * u.x * u.z + s * u.y;
        out.m[9] = t * u.y * u.z - s * u.x;
        out.m[10] = t * u.z * u.z + c;
        return out;
    }

    // Matches GML matrix_build(x, y, z, xrot, yrot, zrot, xscale, yscale, zscale).
    static Mat4 build(
        float x, float y, float z,
        float xrot_deg, float yrot_deg, float zrot_deg,
        float xscale, float yscale, float zscale) noexcept {
        Mat4 res = scaling(xscale, yscale, zscale);
        res = multiply(res, rotation_y(yrot_deg));
        res = multiply(res, rotation_x(xrot_deg));
        res = multiply(res, rotation_z(zrot_deg));
        res = multiply(res, translation(x, y, z));
        return res;
    }

    static Mat4 look_at_lh(const Vec3& pos, const Vec3& target, const Vec3& up_in) noexcept {
        const Vec3 look = (target - pos).normalized();
        Vec3 up = up_in.normalized();
        Vec3 right = up.cross(look).normalized();
        if (right.length() < 1e-6f) {
            // Degenerate up parallel to look: pick fallback up vector
            const Vec3 alt = (std::fabs(look.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
            right = alt.cross(look).normalized();
        }
        up = look.cross(right).normalized();

        Mat4 out{};
        out.m[0] = right.x;
        out.m[1] = up.x;
        out.m[2] = look.x;
        out.m[3] = 0.0f;

        out.m[4] = right.y;
        out.m[5] = up.y;
        out.m[6] = look.y;
        out.m[7] = 0.0f;

        out.m[8] = right.z;
        out.m[9] = up.z;
        out.m[10] = look.z;
        out.m[11] = 0.0f;

        out.m[12] = -pos.dot(right);
        out.m[13] = -pos.dot(up);
        out.m[14] = -pos.dot(look);
        out.m[15] = 1.0f;
        return out;
    }

    // Left-handed ortho projection mapped to OpenGL/WebGL2 clip Z in [-1, +1].
    static Mat4 ortho_lh_gl(float w, float h, float zn, float zf) noexcept {
        if (std::fabs(w) < 1e-7f || std::fabs(h) < 1e-7f || std::fabs(zf - zn) < 1e-7f) {
            return identity();
        }
        Mat4 out{};
        out.m[0] = 2.0f / w;
        out.m[5] = 2.0f / h;
        out.m[10] = 2.0f / (zf - zn);
        out.m[14] = -(zf + zn) / (zf - zn);
        out.m[15] = 1.0f;
        return out;
    }

    // Standard 2D ortho mapping [left, right] x [bottom, top] to NDC [-1, +1] x [-1, +1], Z in [-16000, +16000].
    static Mat4 ortho_2d(float left, float right, float bottom, float top, float zn = -16000.0f, float zf = 16000.0f) noexcept {
        const float rl = right - left;
        const float tb = top - bottom;
        const float fn = zf - zn;
        Mat4 out{};
        out.m[0] = (std::fabs(rl) > 1e-7f) ? (2.0f / rl) : 1.0f;
        out.m[5] = (std::fabs(tb) > 1e-7f) ? (2.0f / tb) : 1.0f;
        out.m[10] = (std::fabs(fn) > 1e-7f) ? (2.0f / fn) : 1.0f;
        out.m[12] = (std::fabs(rl) > 1e-7f) ? (-(right + left) / rl) : 0.0f;
        out.m[13] = (std::fabs(tb) > 1e-7f) ? (-(top + bottom) / tb) : 0.0f;
        out.m[14] = (std::fabs(fn) > 1e-7f) ? (-(zf + zn) / fn) : 0.0f;
        out.m[15] = 1.0f;
        return out;
    }

    // Left-handed perspective projection mapped to OpenGL/WebGL2 clip Z in [-1, +1].
    static Mat4 perspective_lh_gl(float w, float h, float zn, float zf) noexcept {
        if (std::fabs(w) < 1e-7f || std::fabs(h) < 1e-7f || std::fabs(zf - zn) < 1e-7f) {
            return identity();
        }
        Mat4 out{};
        out.m.fill(0.0f);
        out.m[0] = (2.0f * zn) / w;
        out.m[5] = (2.0f * zn) / h;
        out.m[10] = (zf + zn) / (zf - zn);
        out.m[11] = 1.0f;
        out.m[14] = (-2.0f * zn * zf) / (zf - zn);
        return out;
    }

    // Left-handed FOV perspective projection mapped to OpenGL/WebGL2 clip Z in [-1, +1].
    static Mat4 perspective_fov_lh_gl(float fov_y_deg, float aspect, float zn, float zf) noexcept {
        if (std::fabs(fov_y_deg) < 1e-5f || std::fabs(aspect) < 1e-7f || std::fabs(zf - zn) < 1e-7f) {
            return identity();
        }
        const float half_rad = (fov_y_deg * kDeg2Rad) * 0.5f;
        const float t = std::tan(half_rad);
        if (std::fabs(t) < 1e-7f) {
            return identity();
        }
        const float y_scale = 1.0f / t;
        const float x_scale = y_scale / aspect;
        Mat4 out{};
        out.m.fill(0.0f);
        out.m[0] = x_scale;
        out.m[5] = y_scale;
        out.m[10] = (zf + zn) / (zf - zn);
        out.m[11] = 1.0f;
        out.m[14] = (-2.0f * zn * zf) / (zf - zn);
        return out;
    }

    static bool inverse(const Mat4& src, Mat4& out) noexcept {
        const float* a = src.m.data();
        float inv[16]{};

        inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] +
                 a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
        inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] -
                 a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
        inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] +
                 a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
        inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] -
                  a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];

        inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] -
                 a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
        inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] +
                 a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
        inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] -
                 a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
        inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] +
                  a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];

        inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] +
                 a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
        inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] -
                 a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
        inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] +
                  a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
        inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] -
                  a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];

        inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] -
                 a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
        inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] +
                 a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
        inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] -
                  a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
        inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] +
                  a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];

        const float det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
        if (std::fabs(det) < 1e-12f) {
            out = identity();
            return false;
        }
        const float inv_det = 1.0f / det;
        for (std::size_t i = 0; i < 16u; ++i) {
            out.m[i] = inv[i] * inv_det;
        }
        return true;
    }

    static Vec3 transform_point(const Mat4& mat, float x, float y, float z) noexcept {
        return {
            x * mat.m[0] + y * mat.m[4] + z * mat.m[8] + mat.m[12],
            x * mat.m[1] + y * mat.m[5] + z * mat.m[9] + mat.m[13],
            x * mat.m[2] + y * mat.m[6] + z * mat.m[10] + mat.m[14],
        };
    }
};

} // namespace gms
