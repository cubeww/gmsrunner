#include "gfx/d3d_model.h"

#include "platform/vfs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace gms {

namespace {

constexpr float kPi = 3.14159265358979323846f;

D3DVertex make_v(float x, float y, float z, float nx, float ny, float nz, float u, float v) noexcept {
    D3DVertex out{};
    out.x = x;
    out.y = y;
    out.z = z;
    out.nx = nx;
    out.ny = ny;
    out.nz = nz;
    out.u = u;
    out.v = v;
    out.has_color = false;
    out.has_normal = true;
    return out;
}

void push_quad(std::vector<D3DVertex>& out, const D3DVertex& a, const D3DVertex& b, const D3DVertex& c, const D3DVertex& d) {
    out.push_back(a);
    out.push_back(b);
    out.push_back(c);
    out.push_back(a);
    out.push_back(c);
    out.push_back(d);
}

} // namespace

namespace d3d_shapes {

void append_block(
    std::vector<D3DVertex>& out,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrep, float vrep) {
    // 6 faces matching GMS1 d3d_draw_block
    // Bottom (z = z1, normal 0, 0, -1)
    push_quad(out,
        make_v(x1, y1, z1, 0, 0, -1, 0, 0),
        make_v(x1, y2, z1, 0, 0, -1, 0, vrep),
        make_v(x2, y2, z1, 0, 0, -1, hrep, vrep),
        make_v(x2, y1, z1, 0, 0, -1, hrep, 0));
    // Top (z = z2, normal 0, 0, +1)
    push_quad(out,
        make_v(x1, y1, z2, 0, 0, 1, 0, 0),
        make_v(x2, y1, z2, 0, 0, 1, hrep, 0),
        make_v(x2, y2, z2, 0, 0, 1, hrep, vrep),
        make_v(x1, y2, z2, 0, 0, 1, 0, vrep));
    // Front (y = y2, normal 0, +1, 0)
    push_quad(out,
        make_v(x1, y2, z1, 0, 1, 0, 0, vrep),
        make_v(x1, y2, z2, 0, 1, 0, 0, 0),
        make_v(x2, y2, z2, 0, 1, 0, hrep, 0),
        make_v(x2, y2, z1, 0, 1, 0, hrep, vrep));
    // Back (y = y1, normal 0, -1, 0)
    push_quad(out,
        make_v(x2, y1, z1, 0, -1, 0, 0, vrep),
        make_v(x2, y1, z2, 0, -1, 0, 0, 0),
        make_v(x1, y1, z2, 0, -1, 0, hrep, 0),
        make_v(x1, y1, z1, 0, -1, 0, hrep, vrep));
    // Right (x = x2, normal +1, 0, 0)
    push_quad(out,
        make_v(x2, y2, z1, 1, 0, 0, 0, vrep),
        make_v(x2, y2, z2, 1, 0, 0, 0, 0),
        make_v(x2, y1, z2, 1, 0, 0, hrep, 0),
        make_v(x2, y1, z1, 1, 0, 0, hrep, vrep));
    // Left (x = x1, normal -1, 0, 0)
    push_quad(out,
        make_v(x1, y1, z1, -1, 0, 0, 0, vrep),
        make_v(x1, y1, z2, -1, 0, 0, 0, 0),
        make_v(x1, y2, z2, -1, 0, 0, hrep, 0),
        make_v(x1, y2, z1, -1, 0, 0, hrep, vrep));
}

void append_wall(
    std::vector<D3DVertex>& out,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrep, float vrep) {
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float len = std::hypot(dx, dy);
    const float nx = (len > 1e-6f) ? (-dy / len) : 0.0f;
    const float ny = (len > 1e-6f) ? (dx / len) : 1.0f;
    push_quad(out,
        make_v(x1, y1, z1, nx, ny, 0.0f, 0.0f, 0.0f),
        make_v(x2, y2, z1, nx, ny, 0.0f, hrep, 0.0f),
        make_v(x2, y2, z2, nx, ny, 0.0f, hrep, vrep),
        make_v(x1, y1, z2, nx, ny, 0.0f, 0.0f, vrep));
}

void append_floor(
    std::vector<D3DVertex>& out,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrep, float vrep) {
    // Diagonal slope in Y/Z supported (classic GMS1 d3d_draw_floor ramp behavior)
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float dz = z2 - z1;
    // Cross product of (dx, 0, 0) and (0, dy, dz) -> (0, -dx*dz, dx*dy)
    float nx = 0.0f;
    float ny = -dx * dz;
    float nz = dx * dy;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 1e-6f) {
        nx /= len;
        ny /= len;
        nz /= len;
    } else {
        nz = 1.0f;
    }
    push_quad(out,
        make_v(x1, y1, z1, nx, ny, nz, 0.0f, 0.0f),
        make_v(x2, y1, z1, nx, ny, nz, hrep, 0.0f),
        make_v(x2, y2, z2, nx, ny, nz, hrep, vrep),
        make_v(x1, y2, z2, nx, ny, nz, 0.0f, vrep));
}

void append_cylinder(
    std::vector<D3DVertex>& out,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrep, float vrep,
    bool closed, int steps) {
    const int n = std::clamp(steps, 3, 128);
    const float cx = (x1 + x2) * 0.5f;
    const float cy = (y1 + y2) * 0.5f;
    const float rx = (x2 - x1) * 0.5f;
    const float ry = (y2 - y1) * 0.5f;

    for (int i = 0; i < n; ++i) {
        const float t0 = static_cast<float>(i) / static_cast<float>(n);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(n);
        const float a0 = t0 * 2.0f * kPi;
        const float a1 = t1 * 2.0f * kPi;
        const float c0 = std::cos(a0), s0 = std::sin(a0);
        const float c1 = std::cos(a1), s1 = std::sin(a1);

        const float px0 = cx + c0 * rx, py0 = cy + s0 * ry;
        const float px1 = cx + c1 * rx, py1 = cy + s1 * ry;

        push_quad(out,
            make_v(px0, py0, z1, c0, s0, 0.0f, t0 * hrep, 0.0f),
            make_v(px1, py1, z1, c1, s1, 0.0f, t1 * hrep, 0.0f),
            make_v(px1, py1, z2, c1, s1, 0.0f, t1 * hrep, vrep),
            make_v(px0, py0, z2, c0, s0, 0.0f, t0 * hrep, vrep));

        if (closed) {
            // Bottom cap (z = z1)
            out.push_back(make_v(cx, cy, z1, 0, 0, -1, 0.5f * hrep, 0.5f * vrep));
            out.push_back(make_v(px1, py1, z1, 0, 0, -1, (0.5f + 0.5f * c1) * hrep, (0.5f + 0.5f * s1) * vrep));
            out.push_back(make_v(px0, py0, z1, 0, 0, -1, (0.5f + 0.5f * c0) * hrep, (0.5f + 0.5f * s0) * vrep));
            // Top cap (z = z2)
            out.push_back(make_v(cx, cy, z2, 0, 0, 1, 0.5f * hrep, 0.5f * vrep));
            out.push_back(make_v(px0, py0, z2, 0, 0, 1, (0.5f + 0.5f * c0) * hrep, (0.5f + 0.5f * s0) * vrep));
            out.push_back(make_v(px1, py1, z2, 0, 0, 1, (0.5f + 0.5f * c1) * hrep, (0.5f + 0.5f * s1) * vrep));
        }
    }
}

void append_cone(
    std::vector<D3DVertex>& out,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrep, float vrep,
    bool closed, int steps) {
    const int n = std::clamp(steps, 3, 128);
    const float cx = (x1 + x2) * 0.5f;
    const float cy = (y1 + y2) * 0.5f;
    const float rx = (x2 - x1) * 0.5f;
    const float ry = (y2 - y1) * 0.5f;
    const float h = z2 - z1;
    const float slope_z = (std::fabs(h) > 1e-5f) ? (std::hypot(rx, ry) * 0.7071f / std::fabs(h)) : 0.0f;

    for (int i = 0; i < n; ++i) {
        const float t0 = static_cast<float>(i) / static_cast<float>(n);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(n);
        const float a0 = t0 * 2.0f * kPi;
        const float a1 = t1 * 2.0f * kPi;
        const float c0 = std::cos(a0), s0 = std::sin(a0);
        const float c1 = std::cos(a1), s1 = std::sin(a1);

        const float px0 = cx + c0 * rx, py0 = cy + s0 * ry;
        const float px1 = cx + c1 * rx, py1 = cy + s1 * ry;

        const float nlen = std::sqrt(1.0f + slope_z * slope_z);
        const float inv_n = (nlen > 1e-6f) ? (1.0f / nlen) : 1.0f;

        out.push_back(make_v(cx, cy, z2, (c0 + c1) * 0.5f * inv_n, (s0 + s1) * 0.5f * inv_n, slope_z * inv_n,
                             (t0 + t1) * 0.5f * hrep, vrep));
        out.push_back(make_v(px0, py0, z1, c0 * inv_n, s0 * inv_n, slope_z * inv_n, t0 * hrep, 0.0f));
        out.push_back(make_v(px1, py1, z1, c1 * inv_n, s1 * inv_n, slope_z * inv_n, t1 * hrep, 0.0f));

        if (closed) {
            out.push_back(make_v(cx, cy, z1, 0, 0, -1, 0.5f * hrep, 0.5f * vrep));
            out.push_back(make_v(px1, py1, z1, 0, 0, -1, (0.5f + 0.5f * c1) * hrep, (0.5f + 0.5f * s1) * vrep));
            out.push_back(make_v(px0, py0, z1, 0, 0, -1, (0.5f + 0.5f * c0) * hrep, (0.5f + 0.5f * s0) * vrep));
        }
    }
}

void append_ellipsoid(
    std::vector<D3DVertex>& out,
    float x1, float y1, float z1,
    float x2, float y2, float z2,
    float hrep, float vrep,
    int steps) {
    const int n = std::clamp(steps, 4, 64);
    const int rings = std::max(3, n / 2);
    const float cx = (x1 + x2) * 0.5f;
    const float cy = (y1 + y2) * 0.5f;
    const float cz = (z1 + z2) * 0.5f;
    const float rx = (x2 - x1) * 0.5f;
    const float ry = (y2 - y1) * 0.5f;
    const float rz = (z2 - z1) * 0.5f;

    auto pt = [&](float theta, float phi, float u, float v) {
        const float cp = std::cos(phi);
        const float sp = std::sin(phi);
        const float ct = std::cos(theta);
        const float st = std::sin(theta);
        const float nx = cp * ct;
        const float ny = cp * st;
        const float nz = sp;
        return make_v(cx + rx * nx, cy + ry * ny, cz + rz * nz, nx, ny, nz, u, v);
    };

    for (int r = 0; r < rings; ++r) {
        const float v0 = static_cast<float>(r) / static_cast<float>(rings);
        const float v1 = static_cast<float>(r + 1) / static_cast<float>(rings);
        const float phi0 = -kPi * 0.5f + v0 * kPi;
        const float phi1 = -kPi * 0.5f + v1 * kPi;

        for (int s = 0; s < n; ++s) {
            const float u0 = static_cast<float>(s) / static_cast<float>(n);
            const float u1 = static_cast<float>(s + 1) / static_cast<float>(n);
            const float th0 = u0 * 2.0f * kPi;
            const float th1 = u1 * 2.0f * kPi;

            push_quad(out,
                pt(th0, phi0, u0 * hrep, v0 * vrep),
                pt(th1, phi0, u1 * hrep, v0 * vrep),
                pt(th1, phi1, u1 * hrep, v1 * vrep),
                pt(th0, phi1, u0 * hrep, v1 * vrep));
        }
    }
}

} // namespace d3d_shapes

void D3DModelManager::clear_all() {
    models_.clear();
    next_id_ = 0;
}

std::int32_t D3DModelManager::create() {
    const std::int32_t id = next_id_++;
    models_[id] = D3DModel{};
    return id;
}

void D3DModelManager::destroy(std::int32_t id) {
    models_.erase(id);
}

bool D3DModelManager::exists(std::int32_t id) const noexcept {
    return models_.find(id) != models_.end();
}

void D3DModelManager::clear(std::int32_t id) {
    auto it = models_.find(id);
    if (it == models_.end()) return;
    it->second.batches.clear();
    it->second.building_prim = false;
    it->second.active_batch = {};
}

const D3DModel* D3DModelManager::get(std::int32_t id) const noexcept {
    const auto it = models_.find(id);
    return (it != models_.end()) ? &it->second : nullptr;
}

D3DModel* D3DModelManager::get_mut(std::int32_t id) noexcept {
    const auto it = models_.find(id);
    return (it != models_.end()) ? &it->second : nullptr;
}

void D3DModelManager::primitive_begin(std::int32_t id, std::int32_t kind) {
    D3DModel* m = get_mut(id);
    if (m == nullptr) return;
    if (m->building_prim && !m->active_batch.vertices.empty()) {
        m->batches.push_back(std::move(m->active_batch));
    }
    m->active_batch = {};
    m->active_batch.kind = static_cast<D3DPrimKind>(std::clamp(kind, 1, 6));
    m->building_prim = true;
}

void D3DModelManager::primitive_end(std::int32_t id) {
    D3DModel* m = get_mut(id);
    if (m == nullptr || !m->building_prim) return;
    if (!m->active_batch.vertices.empty()) {
        m->batches.push_back(std::move(m->active_batch));
    }
    m->active_batch = {};
    m->building_prim = false;
}

void D3DModelManager::add_vertex(std::int32_t id, const D3DVertex& v) {
    D3DModel* m = get_mut(id);
    if (m == nullptr || !m->building_prim) return;
    m->active_batch.vertices.push_back(v);
}

void D3DModelManager::add_block(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep) {
    D3DModel* m = get_mut(id);
    if (m == nullptr) return;
    D3DPrimitiveBatch b{};
    b.kind = D3DPrimKind::TriangleList;
    d3d_shapes::append_block(b.vertices, x1, y1, z1, x2, y2, z2, hrep, vrep);
    m->batches.push_back(std::move(b));
}

void D3DModelManager::add_cylinder(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep, bool closed, int steps) {
    D3DModel* m = get_mut(id);
    if (m == nullptr) return;
    D3DPrimitiveBatch b{};
    b.kind = D3DPrimKind::TriangleList;
    d3d_shapes::append_cylinder(b.vertices, x1, y1, z1, x2, y2, z2, hrep, vrep, closed, steps);
    m->batches.push_back(std::move(b));
}

void D3DModelManager::add_cone(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep, bool closed, int steps) {
    D3DModel* m = get_mut(id);
    if (m == nullptr) return;
    D3DPrimitiveBatch b{};
    b.kind = D3DPrimKind::TriangleList;
    d3d_shapes::append_cone(b.vertices, x1, y1, z1, x2, y2, z2, hrep, vrep, closed, steps);
    m->batches.push_back(std::move(b));
}

void D3DModelManager::add_ellipsoid(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep, int steps) {
    D3DModel* m = get_mut(id);
    if (m == nullptr) return;
    D3DPrimitiveBatch b{};
    b.kind = D3DPrimKind::TriangleList;
    d3d_shapes::append_ellipsoid(b.vertices, x1, y1, z1, x2, y2, z2, hrep, vrep, steps);
    m->batches.push_back(std::move(b));
}

void D3DModelManager::add_wall(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep) {
    D3DModel* m = get_mut(id);
    if (m == nullptr) return;
    D3DPrimitiveBatch b{};
    b.kind = D3DPrimKind::TriangleList;
    d3d_shapes::append_wall(b.vertices, x1, y1, z1, x2, y2, z2, hrep, vrep);
    m->batches.push_back(std::move(b));
}

void D3DModelManager::add_floor(std::int32_t id, float x1, float y1, float z1, float x2, float y2, float z2, float hrep, float vrep) {
    D3DModel* m = get_mut(id);
    if (m == nullptr) return;
    D3DPrimitiveBatch b{};
    b.kind = D3DPrimKind::TriangleList;
    d3d_shapes::append_floor(b.vertices, x1, y1, z1, x2, y2, z2, hrep, vrep);
    m->batches.push_back(std::move(b));
}

bool D3DModelManager::save(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename) const {
    const D3DModel* m = get(id);
    if (m == nullptr || vfs == nullptr) return false;
    std::size_t cmd_count = 0;
    for (const auto& b : m->batches) {
        cmd_count += 2u + b.vertices.size();
    }
    std::ostringstream oss;
    oss << "100\n" << cmd_count << "\n";
    for (const auto& b : m->batches) {
        oss << "0 " << static_cast<int>(b.kind) << " 0 0 0 0 0 0 0 0 0\n";
        for (const auto& v : b.vertices) {
            if (v.has_color) {
                oss << "9 " << v.x << " " << v.y << " " << v.z << " "
                    << v.nx << " " << v.ny << " " << v.nz << " "
                    << v.u << " " << v.v << " " << v.bgr << " " << v.alpha << "\n";
            } else {
                oss << "8 " << v.x << " " << v.y << " " << v.z << " "
                    << v.nx << " " << v.ny << " " << v.nz << " "
                    << v.u << " " << v.v << " 0 0\n";
            }
        }
        oss << "1 0 0 0 0 0 0 0 0 0 0\n";
    }
    const std::string text = oss.str();
    std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    return static_cast<bool>(vfs->write_save_file(filename, bytes));
}

bool D3DModelManager::load(std::int32_t id, const VirtualFileSystem* vfs, std::string_view filename) {
    if (!exists(id) || vfs == nullptr) return false;
    auto bytes = vfs->read_sandbox_file(filename);
    if (!bytes) return false;
    clear(id);
    const std::string text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    std::istringstream iss(text);
    int version = 0;
    int count = 0;
    if (!(iss >> version >> count) || version != 100 || count < 0) {
        return false;
    }
    std::string line;
    std::getline(iss, line);
    for (int i = 0; i < count; ++i) {
        if (!std::getline(iss, line)) {
            clear(id);
            return false;
        }
        std::istringstream command(line);
        int type = -1;
        double a[10]{};
        if (!(command >> type)) {
            clear(id);
            return false;
        }
        constexpr int arg_counts[] = {1, 0, 3, 5, 5, 7, 6, 8, 8, 10, 8, 10, 10, 9, 8, 8};
        if (type < 0 || type > 15) continue;
        for (int k = 0; k < arg_counts[type]; ++k) {
            if (!(command >> a[k])) {
                clear(id);
                return false;
            }
        }
        switch (type) {
            case 0: primitive_begin(id, static_cast<int>(a[0])); break;
            case 1: primitive_end(id); break;
            case 2: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                add_vertex(id, v);
                break;
            }
            case 3: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                v.bgr = static_cast<std::uint32_t>(a[3]); v.alpha = static_cast<float>(a[4]);
                v.has_color = true;
                add_vertex(id, v);
                break;
            }
            case 4: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                v.u = static_cast<float>(a[3]); v.v = static_cast<float>(a[4]);
                add_vertex(id, v);
                break;
            }
            case 5: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                v.u = static_cast<float>(a[3]); v.v = static_cast<float>(a[4]);
                v.bgr = static_cast<std::uint32_t>(a[5]); v.alpha = static_cast<float>(a[6]);
                v.has_color = true;
                add_vertex(id, v);
                break;
            }
            case 6: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                v.nx = static_cast<float>(a[3]); v.ny = static_cast<float>(a[4]); v.nz = static_cast<float>(a[5]);
                v.has_normal = true;
                add_vertex(id, v);
                break;
            }
            case 7: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                v.nx = static_cast<float>(a[3]); v.ny = static_cast<float>(a[4]); v.nz = static_cast<float>(a[5]);
                v.bgr = static_cast<std::uint32_t>(a[6]); v.alpha = static_cast<float>(a[7]);
                v.has_normal = true; v.has_color = true;
                add_vertex(id, v);
                break;
            }
            case 8: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                v.nx = static_cast<float>(a[3]); v.ny = static_cast<float>(a[4]); v.nz = static_cast<float>(a[5]);
                v.u = static_cast<float>(a[6]); v.v = static_cast<float>(a[7]);
                v.has_normal = true;
                add_vertex(id, v);
                break;
            }
            case 9: {
                D3DVertex v{};
                v.x = static_cast<float>(a[0]); v.y = static_cast<float>(a[1]); v.z = static_cast<float>(a[2]);
                v.nx = static_cast<float>(a[3]); v.ny = static_cast<float>(a[4]); v.nz = static_cast<float>(a[5]);
                v.u = static_cast<float>(a[6]); v.v = static_cast<float>(a[7]);
                v.bgr = static_cast<std::uint32_t>(a[8]); v.alpha = static_cast<float>(a[9]);
                v.has_normal = true; v.has_color = true;
                add_vertex(id, v);
                break;
            }
            case 10:
                add_block(id, static_cast<float>(a[0]), static_cast<float>(a[1]), static_cast<float>(a[2]),
                          static_cast<float>(a[3]), static_cast<float>(a[4]), static_cast<float>(a[5]),
                          static_cast<float>(a[6]), static_cast<float>(a[7]));
                break;
            case 11:
                add_cylinder(id, static_cast<float>(a[0]), static_cast<float>(a[1]), static_cast<float>(a[2]),
                             static_cast<float>(a[3]), static_cast<float>(a[4]), static_cast<float>(a[5]),
                             static_cast<float>(a[6]), static_cast<float>(a[7]), a[8] >= 0.5, static_cast<int>(a[9]));
                break;
            case 12:
                add_cone(id, static_cast<float>(a[0]), static_cast<float>(a[1]), static_cast<float>(a[2]),
                         static_cast<float>(a[3]), static_cast<float>(a[4]), static_cast<float>(a[5]),
                         static_cast<float>(a[6]), static_cast<float>(a[7]), a[8] >= 0.5, static_cast<int>(a[9]));
                break;
            case 13:
                add_ellipsoid(id, static_cast<float>(a[0]), static_cast<float>(a[1]), static_cast<float>(a[2]),
                              static_cast<float>(a[3]), static_cast<float>(a[4]), static_cast<float>(a[5]),
                              static_cast<float>(a[6]), static_cast<float>(a[7]), static_cast<int>(a[8]));
                break;
            case 14:
                add_wall(id, static_cast<float>(a[0]), static_cast<float>(a[1]), static_cast<float>(a[2]),
                         static_cast<float>(a[3]), static_cast<float>(a[4]), static_cast<float>(a[5]),
                         static_cast<float>(a[6]), static_cast<float>(a[7]));
                break;
            case 15:
                add_floor(id, static_cast<float>(a[0]), static_cast<float>(a[1]), static_cast<float>(a[2]),
                          static_cast<float>(a[3]), static_cast<float>(a[4]), static_cast<float>(a[5]),
                          static_cast<float>(a[6]), static_cast<float>(a[7]));
                break;
            default:
                break;
        }
    }
    return true;
}

} // namespace gms
