#include "gfx/renderer_2d.h"

#include "gfx/gl_headers.h"
#include "runtime/asset_manager.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gms {

namespace {

constexpr float kPi = 3.14159265358979323846f;

GLenum gm_prim_to_gl(int gm_prim) noexcept {
    switch (gm_prim) {
        case 1: return GL_POINTS;
        case 2: return GL_LINES;
        case 3: return GL_LINE_STRIP;
        case 4: return GL_TRIANGLES;
        case 5: return GL_TRIANGLE_STRIP;
        case 6: return GL_TRIANGLE_FAN;
        default: return GL_TRIANGLES;
    }
}

bool vertex_type_to_gl(VertexElemType vtype, GLint& out_size, GLenum& out_gl_type, GLboolean& out_norm) noexcept {
    switch (vtype) {
        case VertexElemType::Float1: out_size = 1; out_gl_type = GL_FLOAT; out_norm = GL_FALSE; return true;
        case VertexElemType::Float2: out_size = 2; out_gl_type = GL_FLOAT; out_norm = GL_FALSE; return true;
        case VertexElemType::Float3: out_size = 3; out_gl_type = GL_FLOAT; out_norm = GL_FALSE; return true;
        case VertexElemType::Float4: out_size = 4; out_gl_type = GL_FLOAT; out_norm = GL_FALSE; return true;
        case VertexElemType::Color:  out_size = 4; out_gl_type = GL_UNSIGNED_BYTE; out_norm = GL_TRUE; return true;
        case VertexElemType::UByte4: out_size = 4; out_gl_type = GL_UNSIGNED_BYTE; out_norm = GL_FALSE; return true;
        default: return false;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// FBO Projection Flip & Built-in Shader Light Packing
// ---------------------------------------------------------------------------

Mat4 Renderer2D::effective_proj_mat() const noexcept {
    Mat4 p = proj_mat_;
    if (target_is_y_flipped()) {
        // Flip clip-space Y so offscreen surfaces store row 0 at top (v = 0 top, v = 1 bottom),
        // matching Direct3D / GameMaker shader texture UV conventions.
        p.m[1] = -p.m[1];
        p.m[5] = -p.m[5];
        p.m[9] = -p.m[9];
        p.m[13] = -p.m[13];
    }
    return p;
}

void Renderer2D::fill_gm_light_arrays(float* dirs32, float* pos32, float* cols32) const noexcept {
    for (int i = 0; i < 8; ++i) {
        const LightState& L = lights_[static_cast<std::size_t>(i)];
        const int base = i * 4;
        if (!L.enabled) {
            dirs32[base + 0] = dirs32[base + 1] = dirs32[base + 2] = dirs32[base + 3] = 0.0f;
            pos32[base + 0] = pos32[base + 1] = pos32[base + 2] = pos32[base + 3] = 0.0f;
            cols32[base + 0] = cols32[base + 1] = cols32[base + 2] = cols32[base + 3] = 0.0f;
            continue;
        }
        if (L.is_point) {
            dirs32[base + 0] = dirs32[base + 1] = dirs32[base + 2] = dirs32[base + 3] = 0.0f;
            pos32[base + 0] = L.x;
            pos32[base + 1] = L.y;
            pos32[base + 2] = L.z;
            pos32[base + 3] = L.range;
        } else {
            // GM directional light shader expects -dir with w=1 when enabled
            dirs32[base + 0] = -L.x;
            dirs32[base + 1] = -L.y;
            dirs32[base + 2] = -L.z;
            dirs32[base + 3] = 1.0f;
            pos32[base + 0] = pos32[base + 1] = pos32[base + 2] = pos32[base + 3] = 0.0f;
        }
        cols32[base + 0] = L.r;
        cols32[base + 1] = L.g;
        cols32[base + 2] = L.b;
        cols32[base + 3] = 1.0f;
    }
}

void Renderer2D::bind_extra_texture_stages() {
    for (int stage = 1; stage < ShaderManager::kMaxTextureStages; ++stage) {
        const std::int32_t tid = stage_tex_handles_[static_cast<std::size_t>(stage)];
        if (tid <= 0) continue;
        const auto texture = resolve_texture_handle(tid);
        gl_.bind_texture_2d(texture, stage);
        apply_current_sampler_params(texture, stage);
    }
}

// ---------------------------------------------------------------------------
// Shader API
// ---------------------------------------------------------------------------

bool Renderer2D::shader_is_compiled(std::int32_t shader_index) const noexcept {
    return initialized_ && shaders_.shader_is_compiled(shader_index);
}

void Renderer2D::shader_set(std::int32_t shader_index) {
    if (!initialized_) {
        active_shader_ = shader_index;
        return;
    }
    if (active_shader_ == shader_index) return;
    flush();
    if (shader_index < 0 || !shaders_.shader_is_compiled(shader_index)) {
        active_shader_ = -1;
        return;
    }
    active_shader_ = shader_index;
    const CompiledShader* sh = shaders_.get_shader(shader_index);
    if (sh != nullptr && sh->program != 0u) {
        gl_.bind_program(sh->program);
    }
}

void Renderer2D::shader_reset() {
    if (active_shader_ == -1) return;
    flush();
    active_shader_ = -1;
}

std::string Renderer2D::shader_get_name(std::int32_t shader_index) const {
    if (initialized_) {
        return shaders_.shader_get_name(shader_index);
    }
    if (data_ != nullptr && shader_index >= 0 && static_cast<std::size_t>(shader_index) < data_->shaders.size()) {
        return data_->shaders[static_cast<std::size_t>(shader_index)].name;
    }
    return {};
}

std::int32_t Renderer2D::shader_get_uniform(std::int32_t shader_index, std::string_view name) const {
    if (!initialized_) return -1;
    return shaders_.get_uniform_handle(shader_index, name);
}

std::int32_t Renderer2D::shader_get_sampler_index(std::int32_t shader_index, std::string_view name) const {
    if (!initialized_) return -1;
    return shaders_.get_sampler_index(shader_index, name);
}

void Renderer2D::shader_set_uniform_f(std::int32_t uniform_handle, const float* vals, std::size_t count) {
    if (!initialized_ || uniform_handle < 0 || vals == nullptr || count == 0u) return;
    flush();
    shaders_.set_uniform_f(gl_, uniform_handle, vals, count);
}

void Renderer2D::shader_set_uniform_i(std::int32_t uniform_handle, const std::int32_t* vals, std::size_t count) {
    if (!initialized_ || uniform_handle < 0 || vals == nullptr || count == 0u) return;
    flush();
    shaders_.set_uniform_i(gl_, uniform_handle, vals, count);
}

void Renderer2D::shader_set_uniform_matrix(std::int32_t uniform_handle) {
    if (!initialized_ || uniform_handle < 0) return;
    flush();
    // GameMaker shader_set_uniform_matrix(handle) uploads the current MATRIX_WORLD.
    shaders_.set_uniform_matrix_array(gl_, uniform_handle, world_mat_.data(), 16u);
}

void Renderer2D::shader_set_uniform_matrix_array(std::int32_t uniform_handle, const float* vals, std::size_t count) {
    if (!initialized_ || uniform_handle < 0 || vals == nullptr || count < 16u) return;
    flush();
    shaders_.set_uniform_matrix_array(gl_, uniform_handle, vals, count);
}

void Renderer2D::texture_set_stage(std::int32_t stage, std::int32_t tex_id) {
    if (stage < 0 || stage >= ShaderManager::kMaxTextureStages) return;
    flush();
    stage_tex_handles_[static_cast<std::size_t>(stage)] = tex_id;
}

void Renderer2D::set_tex_filter_ext(int stage, bool linear) {
    if (stage < 0 || stage >= ShaderManager::kMaxTextureStages) return;
    flush();
    stage_filter_override_[static_cast<std::size_t>(stage)] = true;
    stage_filter_val_[static_cast<std::size_t>(stage)] = linear;
    if (stage == 0) {
        tex_linear_ = linear;
        texture_filter_ = linear ? GL_LINEAR : GL_NEAREST;
    }
}

bool Renderer2D::get_tex_filter_ext(int stage) const noexcept {
    if (stage < 0 || stage >= ShaderManager::kMaxTextureStages) return tex_linear_;
    return stage_filter_override_[static_cast<std::size_t>(stage)]
        ? stage_filter_val_[static_cast<std::size_t>(stage)]
        : tex_linear_;
}

void Renderer2D::set_tex_repeat_ext(int stage, bool repeat) {
    if (stage < 0 || stage >= ShaderManager::kMaxTextureStages) return;
    flush();
    stage_repeat_override_[static_cast<std::size_t>(stage)] = true;
    stage_repeat_val_[static_cast<std::size_t>(stage)] = repeat;
    if (stage == 0) {
        tex_repeat_ = repeat;
    }
}

bool Renderer2D::get_tex_repeat_ext(int stage) const noexcept {
    if (stage < 0 || stage >= ShaderManager::kMaxTextureStages) return tex_repeat_;
    return stage_repeat_override_[static_cast<std::size_t>(stage)]
        ? stage_repeat_val_[static_cast<std::size_t>(stage)]
        : tex_repeat_;
}

std::array<float, 4> Renderer2D::get_texture_uvs(std::int32_t tex_id) const noexcept {
    if (tex_id <= 0 || static_cast<std::size_t>(tex_id) >= texture_handles_.size()) {
        return {0.0f, 0.0f, 1.0f, 1.0f};
    }
    const TextureHandleEntry& e = texture_handles_[static_cast<std::size_t>(tex_id)];
    return {e.u0, e.v0, e.u1, e.v1};
}

// ---------------------------------------------------------------------------
// Custom Vertex Buffer Submission
// ---------------------------------------------------------------------------

void Renderer2D::release_vertex_buffer(std::int32_t vb_id) {
    const auto it = frozen_vbos_.find(vb_id);
    if (it != frozen_vbos_.end()) {
        if (it->second != 0u) {
            glDeleteBuffers(1, &it->second);
        }
        frozen_vbos_.erase(it);
    }
}

void Renderer2D::submit_vertex_buffer(
    const VertexBufferManager& vbm,
    std::int32_t vb_id,
    int prim_type,
    std::int32_t tex_id,
    std::int32_t offset,
    std::int32_t count) {
    if (!initialized_) return;
    const VertexBuffer* vb = vbm.get_buffer(vb_id);
    if (vb == nullptr || vb->vertex_count == 0u || vb->bytes.empty()) return;
    const VertexFormat* fmt = vbm.get_format(vb->format_id);
    if (fmt == nullptr || fmt->stride == 0u || fmt->elements.empty()) return;

    const std::size_t start_v = static_cast<std::size_t>(std::max<std::int32_t>(0, offset));
    if (start_v >= vb->vertex_count) return;
    const std::size_t max_avail = vb->vertex_count - start_v;
    const std::size_t draw_v = (count < 0)
        ? max_avail
        : std::min<std::size_t>(max_avail, static_cast<std::size_t>(count));
    if (draw_v == 0u) return;

    // Flush pending 2D batch before issuing custom VBO draw call
    flush();

    const Mat4 eff_proj = effective_proj_mat();
    const CompiledShader* custom_sh = (active_shader_ >= 0) ? shaders_.get_shader(active_shader_) : nullptr;
    if (custom_sh != nullptr && custom_sh->compiled && custom_sh->program != 0u) {
        gl_.bind_program(custom_sh->program);
        float light_dirs[32]{};
        float light_pos[32]{};
        float light_cols[32]{};
        if (lighting_enable_) {
            fill_gm_light_arrays(light_dirs, light_pos, light_cols);
        }
        shaders_.upload_gm_builtins(
            *custom_sh,
            world_mat_, view_mat_, eff_proj,
            alpha_test_enable_, (static_cast<float>(alpha_test_ref_) + 0.5f) / 255.0f,
            fog_enable_, fog_start_, fog_end_, fog_bgr_,
            lighting_enable_, ambient_bgr_,
            light_dirs, light_pos, light_cols);
        bind_extra_texture_stages();
    } else {
        upload_default_shader_uniforms(eff_proj);
    }

    // Bind texture stage 0
    const auto gl_tex = resolve_texture_handle(tex_id);
    gl_.bind_texture_2d(gl_tex, 0);
    apply_current_sampler_params(gl_tex, 0);

    // Upload (or bind cached frozen) VBO
    GLuint target_vbo = custom_dyn_vbo_;
    if (vb->frozen) {
        auto it = frozen_vbos_.find(vb_id);
        if (it == frozen_vbos_.end() || it->second == 0u) {
            GLuint new_vbo = 0u;
            glGenBuffers(1, &new_vbo);
            glBindBuffer(GL_ARRAY_BUFFER, new_vbo);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vb->bytes.size()), vb->bytes.data(), GL_STATIC_DRAW);
            frozen_vbos_[vb_id] = new_vbo;
            target_vbo = new_vbo;
        } else {
            target_vbo = it->second;
            glBindBuffer(GL_ARRAY_BUFFER, target_vbo);
        }
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, custom_dyn_vbo_);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vb->bytes.size()), vb->bytes.data(), GL_STREAM_DRAW);
    }

    gl_.bind_vao(custom_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, target_vbo);

    // Map vertex format elements to shader attribute locations.
    // Standard default shader locations: 0=pos, 1=normal, 2=texcoord, 3=color.
    // Custom shaders: match each element in order against unused custom_attribs with matching usage,
    // falling back to positional matching if usage tags differ (matching yyVertexFormat.js).
    std::vector<GLuint> enabled_locs;
    enabled_locs.reserve(fmt->elements.size());

    // Set safe defaults for standard attributes 1..3 in case format omits them
    glVertexAttrib3f(1, 0.0f, 0.0f, 1.0f);
    glVertexAttrib2f(2, 0.0f, 0.0f);
    glVertexAttrib4f(3, 1.0f, 1.0f, 1.0f, 1.0f);

    if (custom_sh != nullptr && custom_sh->compiled && !custom_sh->custom_attribs.empty()) {
        std::vector<bool> attr_used(custom_sh->custom_attribs.size(), false);
        for (const VertexFormatElement& elem : fmt->elements) {
            GLint size = 0;
            GLenum gl_type = GL_FLOAT;
            GLboolean norm = GL_FALSE;
            if (!vertex_type_to_gl(elem.type, size, gl_type, norm)) continue;

            const int want_usage = static_cast<int>(elem.usage);
            std::size_t matched_idx = custom_sh->custom_attribs.size();
            for (std::size_t ai = 0; ai < custom_sh->custom_attribs.size(); ++ai) {
                if (attr_used[ai]) continue;
                if (custom_sh->custom_attribs[ai].usage == want_usage) {
                    matched_idx = ai;
                    break;
                }
            }
            if (matched_idx >= custom_sh->custom_attribs.size()) {
                for (std::size_t ai = 0; ai < custom_sh->custom_attribs.size(); ++ai) {
                    if (!attr_used[ai]) {
                        matched_idx = ai;
                        break;
                    }
                }
            }
            if (matched_idx >= custom_sh->custom_attribs.size()) continue;
            attr_used[matched_idx] = true;
            const std::int32_t loc = custom_sh->custom_attribs[matched_idx].gl_location;
            if (loc < 0) continue;

            glEnableVertexAttribArray(static_cast<GLuint>(loc));
            glVertexAttribPointer(
                static_cast<GLuint>(loc),
                size,
                gl_type,
                norm,
                static_cast<GLsizei>(fmt->stride),
                reinterpret_cast<const void*>(static_cast<std::uintptr_t>(elem.offset)));
            enabled_locs.push_back(static_cast<GLuint>(loc));
        }
    } else {
        // Default shader or shader without introspected custom_attribs: map first occurrence of each standard usage
        bool used_loc[4]{false, false, false, false};
        for (const VertexFormatElement& elem : fmt->elements) {
            GLint size = 0;
            GLenum gl_type = GL_FLOAT;
            GLboolean norm = GL_FALSE;
            if (!vertex_type_to_gl(elem.type, size, gl_type, norm)) continue;

            int loc = -1;
            switch (elem.usage) {
                case VertexElemUsage::Position:
                case VertexElemUsage::PositionT: loc = 0; break;
                case VertexElemUsage::Normal:    loc = 1; break;
                case VertexElemUsage::TexCoord:  loc = 2; break;
                case VertexElemUsage::Color:     loc = 3; break;
                default: break;
            }
            if (loc < 0 || used_loc[loc]) continue;
            used_loc[loc] = true;
            glEnableVertexAttribArray(static_cast<GLuint>(loc));
            glVertexAttribPointer(
                static_cast<GLuint>(loc),
                size,
                gl_type,
                norm,
                static_cast<GLsizei>(fmt->stride),
                reinterpret_cast<const void*>(static_cast<std::uintptr_t>(elem.offset)));
            enabled_locs.push_back(static_cast<GLuint>(loc));
        }
    }

    glDrawArrays(gm_prim_to_gl(prim_type), static_cast<GLint>(start_v), static_cast<GLsizei>(draw_v));
    ++frame_draw_calls_;

    for (GLuint loc : enabled_locs) {
        glDisableVertexAttribArray(loc);
    }
    gl_.bind_vao(vao_);
}

// ---------------------------------------------------------------------------
// Surface Pixel Upload (buffer_set_surface)
// ---------------------------------------------------------------------------

bool Renderer2D::write_surface_rgba(
    std::int32_t id, int x, int y, int w, int h, const std::uint8_t* rgba) {
    if (!initialized_ || rgba == nullptr || w <= 0 || h <= 0) return false;
    const GpuSurface* s = find_surface(id);
    if (s == nullptr || s->color_tex == 0u) return false;
    flush();

    const int rx = std::clamp(x, 0, s->width);
    const int ry = std::clamp(y, 0, s->height);
    const int rw = std::clamp(w, 0, s->width - rx);
    const int rh = std::clamp(h, 0, s->height - ry);
    if (rw <= 0 || rh <= 0) return false;

    gl_.bind_texture_2d(s->color_tex, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (rw == w) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, rx, ry, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        std::vector<std::uint8_t> packed(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh) * 4u);
        for (int row = 0; row < rh; ++row) {
            std::memcpy(
                packed.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(rw) * 4u,
                rgba + static_cast<std::size_t>(row) * static_cast<std::size_t>(w) * 4u,
                static_cast<std::size_t>(rw) * 4u);
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, rx, ry, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, packed.data());
    }
    return true;
}

// ---------------------------------------------------------------------------
// Nine-Slice Sprite Rendering (SPRT v3)
// ---------------------------------------------------------------------------

void Renderer2D::draw_sprite_nineslice(
    const SpriteAsset& spr,
    std::int32_t frame,
    float x, float y, float width, float height,
    float angle_deg, std::uint32_t bgr, float alpha, bool use_origin) {
    if (!initialized_ || !spr.nine_slice.has_value() || spr.frame_tpag_indices.empty()) return;
    const SpriteNineSlice& ns = *spr.nine_slice;
    if (spr.width == 0u || spr.height == 0u) return;

    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(spr.frame_tpag_indices[static_cast<std::size_t>(frame)],
                                 tex, tw_px, th_px, su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh)) {
        return;
    }
    if (tw <= 0.0f || th <= 0.0f) return;

    const float sw = static_cast<float>(spr.width);
    const float sh = static_cast<float>(spr.height);
    const float flip_x = (width < 0.0f) ? -1.0f : 1.0f;
    const float flip_y = (height < 0.0f) ? -1.0f : 1.0f;
    const float abs_w = std::fabs(width);
    const float abs_h = std::fabs(height);
    if (abs_w < 1e-4f || abs_h < 1e-4f) return;

    const float sl = std::clamp(static_cast<float>(ns.left), 0.0f, sw);
    const float sr = std::clamp(static_cast<float>(ns.right), 0.0f, sw - sl);
    const float st = std::clamp(static_cast<float>(ns.top), 0.0f, sh);
    const float sb = std::clamp(static_cast<float>(ns.bottom), 0.0f, sh - st);
    const float smw = std::max(0.0f, sw - sl - sr);
    const float smh = std::max(0.0f, sh - st - sb);

    // Destination slice coordinates along X and Y (clamp corners proportionally if dest < sl+sr)
    float dl = sl, dr = sr, dt = st, db = sb;
    if (dl + dr > abs_w && (dl + dr) > 0.0f) {
        const float k = abs_w / (dl + dr);
        dl *= k; dr *= k;
    }
    if (dt + db > abs_h && (dt + db) > 0.0f) {
        const float k = abs_h / (dt + db);
        dt *= k; db *= k;
    }
    const float dmw = std::max(0.0f, abs_w - dl - dr);
    const float dmh = std::max(0.0f, abs_h - dt - db);

    const float orig_x = use_origin ? (static_cast<float>(spr.origin_x) * (abs_w / sw)) : 0.0f;
    const float orig_y = use_origin ? (static_cast<float>(spr.origin_y) * (abs_h / sh)) : 0.0f;

    const float rad = angle_deg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const bool rotated = std::fabs(angle_deg) >= 1e-4f;
    const std::uint32_t col = pack_bgr_alpha(bgr, alpha);

    const float du = (su1 - su0) / tw;
    const float dv = (sv1 - sv0) / th;

    // Emit one sub-quad specified in unrotated sprite-local pixel coords and source sprite pixel coords
    auto emit_sub = [&](float dst_x0, float dst_y0, float dst_x1, float dst_y1,
                        float src_x0, float src_y0, float src_x1, float src_y1,
                        bool mirror_u, bool mirror_v) {
        if (dst_x1 <= dst_x0 || dst_y1 <= dst_y0 || src_x1 <= src_x0 || src_y1 <= src_y0) return;
        // Intersect source rect with trimmed TPAG region [tx, tx+tw] x [ty, ty+th]
        const float cx0 = std::max(src_x0, tx);
        const float cy0 = std::max(src_y0, ty);
        const float cx1 = std::min(src_x1, tx + tw);
        const float cy1 = std::min(src_y1, ty + th);
        if (cx1 <= cx0 || cy1 <= cy0) return;

        const float rx0 = (cx0 - src_x0) / (src_x1 - src_x0);
        const float ry0 = (cy0 - src_y0) / (src_y1 - src_y0);
        const float rx1 = (cx1 - src_x0) / (src_x1 - src_x0);
        const float ry1 = (cy1 - src_y0) / (src_y1 - src_y0);

        const float qx0 = dst_x0 + (mirror_u ? (1.0f - rx1) : rx0) * (dst_x1 - dst_x0);
        const float qx1 = dst_x0 + (mirror_u ? (1.0f - rx0) : rx1) * (dst_x1 - dst_x0);
        const float qy0 = dst_y0 + (mirror_v ? (1.0f - ry1) : ry0) * (dst_y1 - dst_y0);
        const float qy1 = dst_y0 + (mirror_v ? (1.0f - ry0) : ry1) * (dst_y1 - dst_y0);

        float u0 = su0 + (cx0 - tx) * du;
        float u1 = su0 + (cx1 - tx) * du;
        float v0 = sv0 + (cy0 - ty) * dv;
        float v1 = sv0 + (cy1 - ty) * dv;
        if (mirror_u) std::swap(u0, u1);
        if (mirror_v) std::swap(v0, v1);

        const float lx0 = (qx0 - orig_x) * flip_x;
        const float ly0 = (qy0 - orig_y) * flip_y;
        const float lx1 = (qx1 - orig_x) * flip_x;
        const float ly1 = (qy1 - orig_y) * flip_y;

        if (!rotated) {
            push_quad(tex,
                      x + lx0, y + ly0, u0, v0, col,
                      x + lx1, y + ly0, u1, v0, col,
                      x + lx1, y + ly1, u1, v1, col,
                      x + lx0, y + ly1, u0, v1, col);
        } else {
            auto rx = [&](float dx, float dy) { return x + dx * cs + dy * sn; };
            auto ry = [&](float dx, float dy) { return y - dx * sn + dy * cs; };
            push_quad(tex,
                      rx(lx0, ly0), ry(lx0, ly0), u0, v0, col,
                      rx(lx1, ly0), ry(lx1, ly0), u1, v0, col,
                      rx(lx1, ly1), ry(lx1, ly1), u1, v1, col,
                      rx(lx0, ly1), ry(lx0, ly1), u0, v1, col);
        }
    };

    // Helper to tile or stretch a slice region according to tilemode:
    // 0=stretch, 1=repeat, 2=mirror, 3=blankrepeat, 4=hide
    auto emit_slice = [&](float dx0, float dy0, float dw, float dh,
                          float sx0, float sy0, float sw_s, float sh_s,
                          std::uint32_t mode, bool tile_x, bool tile_y) {
        if (mode == 4u || dw <= 0.0f || dh <= 0.0f || sw_s <= 0.0f || sh_s <= 0.0f) return;
        if (mode == 0u || (!tile_x && !tile_y)) {
            emit_sub(dx0, dy0, dx0 + dw, dy0 + dh, sx0, sy0, sx0 + sw_s, sy0 + sh_s, false, false);
            return;
        }
        const int nx = tile_x ? std::max(1, static_cast<int>(std::ceil(dw / sw_s))) : 1;
        const int ny = tile_y ? std::max(1, static_cast<int>(std::ceil(dh / sh_s))) : 1;
        for (int iy = 0; iy < ny; ++iy) {
            const float cy0 = dy0 + (tile_y ? static_cast<float>(iy) * sh_s : 0.0f);
            const float cy1 = tile_y ? std::min(dy0 + dh, cy0 + sh_s) : (dy0 + dh);
            if (mode == 3u && tile_y && (cy1 - cy0) < sh_s - 1e-3f) continue; // blankrepeat skips partial
            const float frac_y = tile_y ? ((cy1 - cy0) / sh_s) : 1.0f;
            const bool mv = (mode == 2u) && tile_y && ((iy & 1) != 0);
            for (int ix = 0; ix < nx; ++ix) {
                const float cx0 = dx0 + (tile_x ? static_cast<float>(ix) * sw_s : 0.0f);
                const float cx1 = tile_x ? std::min(dx0 + dw, cx0 + sw_s) : (dx0 + dw);
                if (mode == 3u && tile_x && (cx1 - cx0) < sw_s - 1e-3f) continue;
                const float frac_x = tile_x ? ((cx1 - cx0) / sw_s) : 1.0f;
                const bool mu = (mode == 2u) && tile_x && ((ix & 1) != 0);
                emit_sub(cx0, cy0, cx1, cy1,
                         sx0, sy0, sx0 + sw_s * frac_x, sy0 + sh_s * frac_y,
                         mu, mv);
            }
        }
    };

    // 4 Corners (always stretched into corner boxes)
    emit_slice(0.0f, 0.0f, dl, dt, 0.0f, 0.0f, sl, st, 0u, false, false);
    emit_slice(dl + dmw, 0.0f, dr, dt, sl + smw, 0.0f, sr, st, 0u, false, false);
    emit_slice(0.0f, dt + dmh, dl, db, 0.0f, st + smh, sl, sb, 0u, false, false);
    emit_slice(dl + dmw, dt + dmh, dr, db, sl + smw, st + smh, sr, sb, 0u, false, false);

    // 4 Edges + Centre: tile_mode indices [0=left, 1=top, 2=right, 3=bottom, 4=centre]
    emit_slice(0.0f, dt, dl, dmh, 0.0f, st, sl, smh, ns.tile_mode[0], false, true);
    emit_slice(dl, 0.0f, dmw, dt, sl, 0.0f, smw, st, ns.tile_mode[1], true, false);
    emit_slice(dl + dmw, dt, dr, dmh, sl + smw, st, sr, smh, ns.tile_mode[2], false, true);
    emit_slice(dl, dt + dmh, dmw, db, sl, st + smh, smw, sb, ns.tile_mode[3], true, false);
    emit_slice(dl, dt, dmw, dmh, sl, st, smw, smh, ns.tile_mode[4], true, true);
}

// ---------------------------------------------------------------------------
// Transformed Tile Rendering (GMS2 Tilemaps with mirror / flip / rotate90)
// ---------------------------------------------------------------------------

void Renderer2D::draw_tile_transformed(
    std::int32_t bg_index,
    int src_x, int src_y, int w, int h,
    float x, float y, float xscale, float yscale,
    bool mirror, bool flip, bool rotate90,
    std::uint32_t bgr, float alpha) {
    if (!initialized_ || w <= 0 || h <= 0) return;
    std::int32_t tpag = -1;
    if (assets_ != nullptr) {
        const RuntimeBackground* rb = assets_->get_background(bg_index);
        if (rb != nullptr) tpag = rb->asset.tpag_index;
    } else if (data_ != nullptr && bg_index >= 0 && static_cast<std::size_t>(bg_index) < data_->backgrounds.size()) {
        tpag = data_->backgrounds[static_cast<std::size_t>(bg_index)].tpag_index;
    }
    if (tpag == -1) return;

    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(tpag, tex, tw_px, th_px, su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh)) return;
    if (tw_px <= 0 || th_px <= 0) return;

    const float inv_w = 1.0f / static_cast<float>(tw_px);
    const float inv_h = 1.0f / static_cast<float>(th_px);
    const float u0 = su0 + static_cast<float>(src_x) * inv_w;
    const float v0 = sv0 + static_cast<float>(src_y) * inv_h;
    const float u1 = su0 + static_cast<float>(src_x + w) * inv_w;
    const float v1 = sv0 + static_cast<float>(src_y + h) * inv_h;

    float tl_u = u0, tl_v = v0;
    float tr_u = u1, tr_v = v0;
    float br_u = u1, br_v = v1;
    float bl_u = u0, bl_v = v1;

    if (mirror) {
        std::swap(tl_u, tr_u); std::swap(tl_v, tr_v);
        std::swap(bl_u, br_u); std::swap(bl_v, br_v);
    }
    if (flip) {
        std::swap(tl_u, bl_u); std::swap(tl_v, bl_v);
        std::swap(tr_u, br_u); std::swap(tr_v, br_v);
    }
    if (rotate90) {
        float tmp_u = tl_u; tl_u = bl_u; bl_u = br_u; br_u = tr_u; tr_u = tmp_u;
        float tmp_v = tl_v; tl_v = bl_v; bl_v = br_v; br_v = tr_v; tr_v = tmp_v;
    }

    const float dx1 = x + static_cast<float>(w) * xscale;
    const float dy1 = y + static_cast<float>(h) * yscale;
    const std::uint32_t col = pack_bgr_alpha(bgr, alpha);

    push_quad(tex,
              x, y, tl_u, tl_v, col,
              dx1, y, tr_u, tr_v, col,
              dx1, dy1, br_u, br_v, col,
              x, dy1, bl_u, bl_v, col);
}

// ---------------------------------------------------------------------------
// Extended GPU State, GPU State Stack & Matrix Stack
// ---------------------------------------------------------------------------

void Renderer2D::clear_depth(float depth) {
    if (!initialized_) return;
    flush();
    gl_.clear_depth(depth);
}

void Renderer2D::set_blend_enable(bool enable) {
    if (blend_enabled_ == enable) return;
    flush();
    blend_enabled_ = enable;
    if (initialized_) {
        gl_.set_blend_enabled(enable);
    }
}

void Renderer2D::set_cull_mode(int mode) {
    const int clamped = std::clamp(mode, 0, 2);
    if (cull_mode_ == clamped) return;
    flush();
    cull_mode_ = clamped;
    d3d_culling_ = (clamped != 0);
    if (initialized_) {
        gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
    }
}

void Renderer2D::set_zfunc(int gm_cmpfunc) {
    const int clamped = std::clamp(gm_cmpfunc, 1, 8);
    if (zfunc_gm_ == clamped) return;
    flush();
    zfunc_gm_ = clamped;
    if (initialized_) {
        gl_.set_depth_func(zfunc_gm_);
    }
}

GpuStateSnapshot Renderer2D::gpu_get_state() const noexcept {
    GpuStateSnapshot s{};
    s.blend_enable = blend_enabled_;
    s.blend_src = blend_ext_[0];
    s.blend_dst = blend_ext_[1];
    s.blend_src_a = blend_ext_[2];
    s.blend_dst_a = blend_ext_[3];
    s.alpha_test_enable = alpha_test_enable_;
    s.alpha_test_ref = alpha_test_ref_;
    s.ztest_enable = d3d_hidden_;
    s.zwrite_enable = d3d_zwrite_;
    s.zfunc = zfunc_gm_;
    s.cull_mode = cull_mode_;
    s.color_write_r = color_write_[0];
    s.color_write_g = color_write_[1];
    s.color_write_b = color_write_[2];
    s.color_write_a = color_write_[3];
    s.tex_filter = tex_linear_;
    s.tex_repeat = tex_repeat_;
    s.fog_enable = fog_enable_;
    s.fog_color = fog_bgr_;
    s.fog_start = fog_start_;
    s.fog_end = fog_end_;
    return s;
}

void Renderer2D::gpu_set_state(const GpuStateSnapshot& s) {
    flush();
    set_blend_enable(s.blend_enable);
    set_blend_mode_ext_sepalpha(s.blend_src, s.blend_dst, s.blend_src_a, s.blend_dst_a);
    set_alpha_test(s.alpha_test_enable);
    set_alpha_test_ref(s.alpha_test_ref);
    d3d_set_hidden(s.ztest_enable);
    d3d_set_zwriteenable(s.zwrite_enable);
    set_zfunc(s.zfunc);
    set_cull_mode(s.cull_mode);
    set_color_write_enable(s.color_write_r, s.color_write_g, s.color_write_b, s.color_write_a);
    set_texture_interpolation(s.tex_filter);
    set_texture_repeat(s.tex_repeat);
    d3d_set_fog(s.fog_enable, s.fog_color, s.fog_start, s.fog_end);
}

void Renderer2D::gpu_push_state() {
    if (gpu_state_stack_.size() < 64u) {
        gpu_state_stack_.push_back(gpu_get_state());
    }
}

void Renderer2D::gpu_pop_state() {
    if (gpu_state_stack_.empty()) return;
    const GpuStateSnapshot top = gpu_state_stack_.back();
    gpu_state_stack_.pop_back();
    gpu_set_state(top);
}

void Renderer2D::matrix_stack_push(const Mat4& mat) {
    if (matrix_stack_.size() >= 64u) return;
    if (matrix_stack_.empty()) {
        matrix_stack_.push_back(mat);
    } else {
        // GM matrix_stack_push multiplies new matrix onto current top
        matrix_stack_.push_back(Mat4::multiply(mat, matrix_stack_.back()));
    }
}

void Renderer2D::matrix_stack_pop() {
    if (!matrix_stack_.empty()) {
        matrix_stack_.pop_back();
    }
}

void Renderer2D::matrix_stack_set(const Mat4& mat) {
    if (matrix_stack_.empty()) {
        matrix_stack_.push_back(mat);
    } else {
        matrix_stack_.back() = mat;
    }
}

Mat4 Renderer2D::matrix_stack_top() const noexcept {
    return matrix_stack_.empty() ? Mat4::identity() : matrix_stack_.back();
}

bool Renderer2D::get_light_info(
    int ind, bool& out_enabled, bool& out_is_point,
    float& out_x, float& out_y, float& out_z, float& out_range,
    std::uint32_t& out_bgr) const noexcept {
    if (ind < 0 || ind >= 8) return false;
    const LightState& L = lights_[static_cast<std::size_t>(ind)];
    out_enabled = L.enabled;
    out_is_point = L.is_point;
    out_x = L.x;
    out_y = L.y;
    out_z = L.z;
    out_range = L.range;
    const std::uint32_t r = static_cast<std::uint32_t>(std::lround(std::clamp(L.r, 0.0f, 1.0f) * 255.0f)) & 0xFFu;
    const std::uint32_t g = static_cast<std::uint32_t>(std::lround(std::clamp(L.g, 0.0f, 1.0f) * 255.0f)) & 0xFFu;
    const std::uint32_t b = static_cast<std::uint32_t>(std::lround(std::clamp(L.b, 0.0f, 1.0f) * 255.0f)) & 0xFFu;
    out_bgr = r | (g << 8u) | (b << 16u);
    return true;
}

} // namespace gms
