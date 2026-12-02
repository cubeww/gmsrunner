#include "gfx/renderer_2d.h"

#include "gfx/gl_headers.h"

#include <algorithm>
#include <cmath>

namespace gms {

namespace {

constexpr float kPi = 3.14159265358979323846f;

} // namespace

// ---------------------------------------------------------------------------
// Immediate-Mode Primitives (draw_primitive_* and d3d_primitive_*)
// ---------------------------------------------------------------------------

void Renderer2D::primitive_begin(int kind, std::int32_t tex_id, bool is_3d) {
    prim_verts_.clear();
    prim_kind_ = static_cast<D3DPrimKind>(std::clamp(kind, 1, 6));
    prim_tex_id_ = tex_id;
    prim_is_3d_ = is_3d;
    prim_building_ = true;
}

void Renderer2D::primitive_vertex(
    float x, float y, float z,
    float nx, float ny, float nz,
    float u, float v,
    std::uint32_t bgr, float alpha,
    bool has_color, bool has_normal) {
    if (!prim_building_) return;
    D3DVertex dv{};
    dv.x = x;
    dv.y = y;
    dv.z = prim_is_3d_ ? z : d3d_depth_;
    dv.nx = has_normal ? nx : 0.0f;
    dv.ny = has_normal ? ny : 0.0f;
    dv.nz = has_normal ? nz : 1.0f;
    dv.u = u;
    dv.v = v;
    dv.bgr = bgr & 0x00FFFFFFu;
    dv.alpha = alpha;
    dv.has_color = has_color;
    dv.has_normal = has_normal;
    prim_verts_.push_back(dv);
}

void Renderer2D::primitive_end() {
    if (!prim_building_) return;
    prim_building_ = false;
    if (!initialized_ || prim_verts_.empty()) {
        prim_verts_.clear();
        return;
    }
    submit_d3d_vertices(prim_kind_, prim_verts_, prim_tex_id_);
    prim_verts_.clear();
}

void Renderer2D::submit_d3d_vertices(
    D3DPrimKind kind, const std::vector<D3DVertex>& verts, std::int32_t tex_id) {
    if (!initialized_ || verts.empty()) return;

    const auto gl_tex = resolve_texture_handle(tex_id);
    const std::uint32_t default_col = pack_bgr_alpha(draw_color_, draw_alpha_);

    auto to_bv = [&](const D3DVertex& dv) -> BatchVertex {
        const std::uint32_t col = dv.has_color ? pack_bgr_alpha(dv.bgr, dv.alpha) : default_col;
        return BatchVertex{
            dv.x, dv.y, dv.z,
            dv.has_normal ? dv.nx : 0.0f,
            dv.has_normal ? dv.ny : 0.0f,
            dv.has_normal ? dv.nz : 1.0f,
            dv.u, dv.v, col,
        };
    };

    auto push_tri = [&](const BatchVertex& a, const BatchVertex& b, const BatchVertex& c) {
        set_batch_state(gl_tex, GL_TRIANGLES);
        if (vertices_.size() + 3u > kMaxBatchVertices) flush();
        vertices_.push_back(a);
        vertices_.push_back(b);
        vertices_.push_back(c);
    };

    auto push_line_v = [&](const BatchVertex& a, const BatchVertex& b) {
        set_batch_state(gl_tex, GL_LINES);
        if (vertices_.size() + 2u > kMaxBatchVertices) flush();
        vertices_.push_back(a);
        vertices_.push_back(b);
    };

    switch (kind) {
        case D3DPrimKind::PointList:
            set_batch_state(gl_tex, GL_POINTS);
            for (const D3DVertex& dv : verts) {
                if (vertices_.size() + 1u > kMaxBatchVertices) flush();
                vertices_.push_back(to_bv(dv));
            }
            break;

        case D3DPrimKind::LineList:
            for (std::size_t i = 0; i + 1u < verts.size(); i += 2u) {
                push_line_v(to_bv(verts[i]), to_bv(verts[i + 1u]));
            }
            break;

        case D3DPrimKind::LineStrip:
            for (std::size_t i = 0; i + 1u < verts.size(); ++i) {
                push_line_v(to_bv(verts[i]), to_bv(verts[i + 1u]));
            }
            break;

        case D3DPrimKind::TriangleList:
            for (std::size_t i = 0; i + 2u < verts.size(); i += 3u) {
                push_tri(to_bv(verts[i]), to_bv(verts[i + 1u]), to_bv(verts[i + 2u]));
            }
            break;

        case D3DPrimKind::TriangleStrip:
            for (std::size_t i = 0; i + 2u < verts.size(); ++i) {
                if ((i & 1u) == 0u) {
                    push_tri(to_bv(verts[i]), to_bv(verts[i + 1u]), to_bv(verts[i + 2u]));
                } else {
                    push_tri(to_bv(verts[i]), to_bv(verts[i + 2u]), to_bv(verts[i + 1u]));
                }
            }
            break;

        case D3DPrimKind::TriangleFan:
            if (verts.size() >= 3u) {
                const BatchVertex root = to_bv(verts[0]);
                for (std::size_t i = 1; i + 1u < verts.size(); ++i) {
                    push_tri(to_bv(verts[i]), to_bv(verts[i + 1u]), root);
                }
            }
            break;
    }
}

// ---------------------------------------------------------------------------
// Legacy 3D State (d3d_start, d3d_set_*, lighting, fog, projections)
// ---------------------------------------------------------------------------

bool Renderer2D::d3d_start() {
    if (!d3d_mode_) {
        flush();
        d3d_mode_ = true;
        d3d_perspective_ = true;
        d3d_hidden_ = true;
        if (initialized_) {
            gl_.set_depth_test(true);
            gl_.set_depth_write(d3d_zwrite_);
        }
    }
    return true;
}

bool Renderer2D::d3d_end() {
    if (d3d_mode_) {
        flush();
        d3d_mode_ = false;
        d3d_perspective_ = false;
        d3d_hidden_ = false;
        d3d_culling_ = false;
        cull_mode_ = 0;
        d3d_depth_ = 0.0f;
        if (initialized_) {
            gl_.set_depth_test(false);
            gl_.set_cull_mode(0, target_is_y_flipped());
        }
    }
    return true;
}

void Renderer2D::d3d_set_hidden(bool enable) {
    if (d3d_hidden_ == enable) return;
    flush();
    d3d_hidden_ = enable;
    if (initialized_) {
        gl_.set_depth_test(enable);
    }
}

void Renderer2D::d3d_set_shading(bool smooth) {
    if (d3d_smooth_shading_ == smooth) return;
    flush();
    d3d_smooth_shading_ = smooth;
}

void Renderer2D::d3d_set_perspective(bool enable) {
    if (d3d_perspective_ == enable) return;
    flush();
    d3d_perspective_ = enable;
}

void Renderer2D::d3d_set_culling(bool enable) {
    const int new_mode = enable ? 1 : 0;
    if (d3d_culling_ == enable && cull_mode_ == new_mode) return;
    flush();
    d3d_culling_ = enable;
    cull_mode_ = new_mode;
    if (initialized_) {
        gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
    }
}

void Renderer2D::d3d_set_zwriteenable(bool enable) {
    if (d3d_zwrite_ == enable) return;
    flush();
    d3d_zwrite_ = enable;
    if (initialized_) {
        gl_.set_depth_write(enable);
    }
}

void Renderer2D::d3d_set_depth(float depth) noexcept {
    d3d_depth_ = (d3d_mode_ || (data_ && data_->profile.is_gms2))
        ? std::clamp(depth, -16000.0f, 16000.0f) : 0.0f;
}

void Renderer2D::d3d_set_fog(bool enable, std::uint32_t bgr, float start, float end) {
    flush();
    fog_enable_ = enable;
    fog_bgr_ = bgr & 0x00FFFFFFu;
    fog_start_ = start;
    fog_end_ = end;
}

void Renderer2D::d3d_set_lighting(bool enable) {
    if (lighting_enable_ == enable) return;
    flush();
    lighting_enable_ = enable;
}

void Renderer2D::d3d_light_define_ambient(std::uint32_t bgr) {
    flush();
    ambient_bgr_ = bgr & 0x00FFFFFFu;
}

void Renderer2D::d3d_light_define_direction(int ind, float dx, float dy, float dz, std::uint32_t bgr) {
    if (ind < 0 || ind >= 8) return;
    flush();
    LightState& L = lights_[static_cast<std::size_t>(ind)];
    const Vec3 d = Vec3{dx, dy, dz}.normalized();
    L.is_point = false;
    L.x = d.x; L.y = d.y; L.z = d.z; L.range = 0.0f;
    L.r = static_cast<float>(bgr & 0xFFu) / 255.0f;
    L.g = static_cast<float>((bgr >> 8u) & 0xFFu) / 255.0f;
    L.b = static_cast<float>((bgr >> 16u) & 0xFFu) / 255.0f;
}

void Renderer2D::d3d_light_define_point(int ind, float x, float y, float z, float range, std::uint32_t bgr) {
    if (ind < 0 || ind >= 8) return;
    flush();
    LightState& L = lights_[static_cast<std::size_t>(ind)];
    L.is_point = true;
    L.x = x; L.y = y; L.z = z; L.range = range;
    L.r = static_cast<float>(bgr & 0xFFu) / 255.0f;
    L.g = static_cast<float>((bgr >> 8u) & 0xFFu) / 255.0f;
    L.b = static_cast<float>((bgr >> 16u) & 0xFFu) / 255.0f;
}

void Renderer2D::d3d_light_enable(int ind, bool enable) {
    if (ind < 0 || ind >= 8) return;
    flush();
    lights_[static_cast<std::size_t>(ind)].enabled = enable;
}

void Renderer2D::d3d_set_projection(
    float xfrom, float yfrom, float zfrom,
    float xto, float yto, float zto,
    float xup, float yup, float zup) {
    flush();
    view_mat_ = Mat4::look_at_lh({xfrom, yfrom, zfrom}, {xto, yto, zto}, {xup, yup, zup});
}

void Renderer2D::d3d_set_projection_ext(
    float xfrom, float yfrom, float zfrom,
    float xto, float yto, float zto,
    float xup, float yup, float zup,
    float angle_deg, float aspect, float znear, float zfar) {
    d3d_set_projection(xfrom, yfrom, zfrom, xto, yto, zto, xup, yup, zup);
    proj_mat_ = Mat4::perspective_fov_lh_gl(angle_deg, aspect, znear, zfar);
    proj_is_ortho_ = false;
}

void Renderer2D::d3d_set_projection_ortho(float x, float y, float w, float h, float angle_deg) {
    flush();
    const float rad = -angle_deg * (kPi / 180.0f);
    const Vec3 from{x + w * 0.5f, y + h * 0.5f, -16000.0f};
    const Vec3 to{x + w * 0.5f, y + h * 0.5f, 0.0f};
    const Vec3 up{std::sin(rad), std::cos(rad), 0.0f};
    view_mat_ = Mat4::look_at_lh(from, to, up);
    // Negative height flips 2D top-down Y into OpenGL FBO +Y top
    proj_mat_ = Mat4::ortho_lh_gl(w, -h, 1.0f, 32000.0f);
    proj_is_ortho_ = true;
}

void Renderer2D::d3d_set_projection_perspective(float x, float y, float w, float h, float angle_deg) {
    flush();
    const float rad = -angle_deg * (kPi / 180.0f);
    const Vec3 from{x + w * 0.5f, y + h * 0.5f, -w};
    const Vec3 to{x + w * 0.5f, y + h * 0.5f, 0.0f};
    const Vec3 up{std::sin(rad), std::cos(rad), 0.0f};
    view_mat_ = Mat4::look_at_lh(from, to, up);
    const float safe_w = (std::fabs(w) > 1e-4f) ? w : 640.0f;
    proj_mat_ = Mat4::perspective_lh_gl(1.0f, -(h / safe_w), 1.0f, 32000.0f);
    proj_is_ortho_ = false;
}

// ---------------------------------------------------------------------------
// World Transform Stack & Matrix API
// ---------------------------------------------------------------------------

void Renderer2D::d3d_transform_set_identity() { flush(); world_mat_ = Mat4::identity(); }
void Renderer2D::d3d_transform_set_translation(float xt, float yt, float zt) { flush(); world_mat_ = Mat4::translation(xt, yt, zt); }
void Renderer2D::d3d_transform_set_scaling(float xs, float ys, float zs) { flush(); world_mat_ = Mat4::scaling(xs, ys, zs); }
void Renderer2D::d3d_transform_set_rotation_x(float angle_deg) { flush(); world_mat_ = Mat4::rotation_x(angle_deg); }
void Renderer2D::d3d_transform_set_rotation_y(float angle_deg) { flush(); world_mat_ = Mat4::rotation_y(angle_deg); }
void Renderer2D::d3d_transform_set_rotation_z(float angle_deg) { flush(); world_mat_ = Mat4::rotation_z(angle_deg); }
void Renderer2D::d3d_transform_set_rotation_axis(float xa, float ya, float za, float angle_deg) {
    flush();
    world_mat_ = Mat4::rotation_axis(xa, ya, za, angle_deg);
}

void Renderer2D::d3d_transform_add_translation(float xt, float yt, float zt) {
    flush();
    world_mat_ = Mat4::multiply(world_mat_, Mat4::translation(xt, yt, zt));
}
void Renderer2D::d3d_transform_add_scaling(float xs, float ys, float zs) {
    flush();
    world_mat_ = Mat4::multiply(world_mat_, Mat4::scaling(xs, ys, zs));
}
void Renderer2D::d3d_transform_add_rotation_x(float angle_deg) {
    flush();
    world_mat_ = Mat4::multiply(world_mat_, Mat4::rotation_x(angle_deg));
}
void Renderer2D::d3d_transform_add_rotation_y(float angle_deg) {
    flush();
    world_mat_ = Mat4::multiply(world_mat_, Mat4::rotation_y(angle_deg));
}
void Renderer2D::d3d_transform_add_rotation_z(float angle_deg) {
    flush();
    world_mat_ = Mat4::multiply(world_mat_, Mat4::rotation_z(angle_deg));
}
void Renderer2D::d3d_transform_add_rotation_axis(float xa, float ya, float za, float angle_deg) {
    flush();
    world_mat_ = Mat4::multiply(world_mat_, Mat4::rotation_axis(xa, ya, za, angle_deg));
}

bool Renderer2D::d3d_transform_stack_clear() {
    transform_stack_.clear();
    return true;
}

bool Renderer2D::d3d_transform_stack_push() {
    if (transform_stack_.size() >= 64u) return false;
    transform_stack_.push_back(world_mat_);
    return true;
}

bool Renderer2D::d3d_transform_stack_pop() {
    if (transform_stack_.empty()) return false;
    flush();
    world_mat_ = transform_stack_.back();
    transform_stack_.pop_back();
    return true;
}

bool Renderer2D::d3d_transform_stack_top() {
    if (transform_stack_.empty()) return false;
    flush();
    world_mat_ = transform_stack_.back();
    return true;
}

bool Renderer2D::d3d_transform_stack_discard() {
    if (transform_stack_.empty()) return false;
    transform_stack_.pop_back();
    return true;
}

Vec3 Renderer2D::d3d_transform_vertex(float x, float y, float z) const noexcept {
    return Mat4::transform_point(world_mat_, x, y, z);
}

Mat4 Renderer2D::matrix_get(int type) const noexcept {
    switch (type) {
        case 0: return view_mat_;
        case 1: return effective_proj_mat();
        case 2: return world_mat_;
        default: return Mat4::identity();
    }
}

void Renderer2D::matrix_set(int type, const Mat4& mat) {
    flush();
    switch (type) {
        case 0: view_mat_ = mat; break;
        case 1:
            proj_mat_ = target_is_y_flipped() ? mat.flipped_clip_y() : mat;
            proj_is_ortho_ = false;
            break;
        case 2: world_mat_ = mat; break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// Immediate 3D Shapes & Models
// ---------------------------------------------------------------------------

void Renderer2D::d3d_draw_block(
    float x1, float y1, float z1, float x2, float y2, float z2,
    std::int32_t tex_id, float hrep, float vrep) {
    if (!initialized_) return;
    std::vector<D3DVertex> verts;
    verts.reserve(36u);
    d3d_shapes::append_block(verts, x1, y1, z1, x2, y2, z2, hrep, vrep);
    submit_d3d_vertices(D3DPrimKind::TriangleList, verts, tex_id);
}

void Renderer2D::d3d_draw_cylinder(
    float x1, float y1, float z1, float x2, float y2, float z2,
    std::int32_t tex_id, float hrep, float vrep, bool closed, int steps) {
    if (!initialized_) return;
    std::vector<D3DVertex> verts;
    d3d_shapes::append_cylinder(verts, x1, y1, z1, x2, y2, z2, hrep, vrep, closed, steps);
    submit_d3d_vertices(D3DPrimKind::TriangleList, verts, tex_id);
}

void Renderer2D::d3d_draw_cone(
    float x1, float y1, float z1, float x2, float y2, float z2,
    std::int32_t tex_id, float hrep, float vrep, bool closed, int steps) {
    if (!initialized_) return;
    std::vector<D3DVertex> verts;
    d3d_shapes::append_cone(verts, x1, y1, z1, x2, y2, z2, hrep, vrep, closed, steps);
    submit_d3d_vertices(D3DPrimKind::TriangleList, verts, tex_id);
}

void Renderer2D::d3d_draw_ellipsoid(
    float x1, float y1, float z1, float x2, float y2, float z2,
    std::int32_t tex_id, float hrep, float vrep, int steps) {
    if (!initialized_) return;
    std::vector<D3DVertex> verts;
    d3d_shapes::append_ellipsoid(verts, x1, y1, z1, x2, y2, z2, hrep, vrep, steps);
    submit_d3d_vertices(D3DPrimKind::TriangleList, verts, tex_id);
}

void Renderer2D::d3d_draw_wall(
    float x1, float y1, float z1, float x2, float y2, float z2,
    std::int32_t tex_id, float hrep, float vrep) {
    if (!initialized_) return;
    std::vector<D3DVertex> verts;
    verts.reserve(6u);
    d3d_shapes::append_wall(verts, x1, y1, z1, x2, y2, z2, hrep, vrep);
    submit_d3d_vertices(D3DPrimKind::TriangleList, verts, tex_id);
}

void Renderer2D::d3d_draw_floor(
    float x1, float y1, float z1, float x2, float y2, float z2,
    std::int32_t tex_id, float hrep, float vrep) {
    if (!initialized_) return;
    std::vector<D3DVertex> verts;
    verts.reserve(6u);
    d3d_shapes::append_floor(verts, x1, y1, z1, x2, y2, z2, hrep, vrep);
    submit_d3d_vertices(D3DPrimKind::TriangleList, verts, tex_id);
}

void Renderer2D::d3d_model_draw(const D3DModel& model, float x, float y, float z, std::int32_t tex_id) {
    if (!initialized_ || model.batches.empty()) return;
    const bool translate = (std::fabs(x) > 1e-6f || std::fabs(y) > 1e-6f || std::fabs(z) > 1e-6f);
    Mat4 saved_world = world_mat_;
    if (translate) {
        flush();
        // Model local vertices translated by (x, y, z) BEFORE the current world transform:
        // v' = (v * T(x,y,z)) * world_mat
        world_mat_ = Mat4::multiply(Mat4::translation(x, y, z), saved_world);
    }
    for (const D3DPrimitiveBatch& b : model.batches) {
        submit_d3d_vertices(b.kind, b.vertices, tex_id);
    }
    if (translate) {
        flush();
        world_mat_ = saved_world;
    }
}

} // namespace gms
