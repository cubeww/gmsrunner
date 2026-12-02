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
    return target_is_y_flipped() ? proj_mat_.flipped_clip_y() : proj_mat_;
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

void Renderer2D::clear_stencil(int value) {
    if (!initialized_) return;
    flush();
    gl_.clear_stencil(value);
}

void Renderer2D::set_stencil(const StencilState& state) {
    if (!initialized_ || gl_.stencil() == state) return;
    flush();
    gl_.set_stencil(state);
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
    s.stencil = get_stencil();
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
    set_stencil(s.stencil);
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

// ---------------------------------------------------------------------------
// Phase 6: Built-in Filter & Effect Post-Process Pass (GL 3.3 Core / WebGL 2.0)
// ---------------------------------------------------------------------------

namespace {

#if defined(__EMSCRIPTEN__)
constexpr const char* kFxVersion = "#version 300 es\nprecision highp float;\n";
#else
constexpr const char* kFxVersion = "#version 330 core\n";
#endif

constexpr const char* kFxVertSrc = R"(
out vec2 v_uv;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    v_uv = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)";

constexpr const char* kFxFragSrc = R"(
in vec2 v_uv;
uniform sampler2D u_tex;
uniform int u_kind;
uniform vec4 u_params;
uniform vec4 u_color;
uniform vec2 u_texel;
uniform sampler2D u_pattern;
uniform vec4 u_pattern_uv;
uniform vec2 u_pattern_size;
uniform bool u_has_pattern;
uniform bool u_flip;
uniform bool u_flip_source;
out vec4 frag_color;

vec3 rgb_to_hsv(vec3 c) {
    vec4 K = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));
    vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    float e = 1.0e-10;
    return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}

vec3 hsv_to_rgb(vec3 c) {
    vec4 K = vec4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);
    vec3 p = abs(fract(c.xxx + K.xyz) * 6.0 - K.www);
    return c.z * mix(K.xxx, clamp(p - K.xxx, 0.0, 1.0), c.y);
}

void main() {
    vec2 uv = vec2(v_uv.x, u_flip_source ? 1.0 - v_uv.y : v_uv.y);
    if (u_kind == 1) { // Blur
        float r = max(u_params.x, 1.0) * 0.5;
        vec4 sum = vec4(0.0);
        float w = 0.0;
        for (int ix = -2; ix <= 2; ++ix) {
            for (int iy = -2; iy <= 2; ++iy) {
                vec2 off = vec2(float(ix), float(iy)) * u_texel * r;
                sum += texture(u_tex, clamp(uv + off, 0.0, 1.0));
                w += 1.0;
            }
        }
        frag_color = sum / w;
        return;
    } else if (u_kind == 2) { // Pixelate
        float cell = max(u_params.x, 1.0);
        vec2 step_uv = u_texel * cell;
        uv = (floor(uv / step_uv) + 0.5) * step_uv;
        frag_color = texture(u_tex, clamp(uv, 0.0, 1.0));
        return;
    } else if (u_kind == 3) { // Colourise / Tint
        vec4 c = texture(u_tex, uv);
        float amt = clamp(u_params.x, 0.0, 1.0);
        frag_color = vec4(mix(c.rgb, c.rgb * u_color.rgb, amt), c.a * u_color.a);
        return;
    } else if (u_kind == 4) { // Desaturate / Greyscale
        vec4 c = texture(u_tex, uv);
        float lum = dot(c.rgb, vec3(0.299, 0.587, 0.114));
        float amt = clamp(u_params.x, 0.0, 1.0);
        frag_color = vec4(mix(c.rgb, vec3(lum), amt), c.a);
        return;
    } else if (u_kind == 5) { // Screenshake
        float mag = u_params.x;
        float t = u_params.w * max(u_params.y, 1.0);
        vec2 off = vec2(sin(t * 37.3), cos(t * 53.7)) * mag * u_texel;
        frag_color = texture(u_tex, clamp(uv + off, 0.0, 1.0));
        return;
    } else if (u_kind == 6) { // Vignette
        vec4 c = texture(u_tex, uv);
        vec2 center = abs(uv - 0.5) * 2.0;
        float sharp = max(u_params.x, 0.0001);
        float d = pow(length(pow(center, vec2(sharp))), 1.0 / sharp);
        float amount = max((d - u_params.y) / max(0.0001, u_params.z - u_params.y), 0.0);
        vec4 pattern = vec4(0.0, 0.0, 0.0, 1.0);
        vec2 pixel = vec2(uv.x, u_flip ? 1.0 - uv.y : uv.y) / u_texel;
        if (u_has_pattern) pattern = texture(u_pattern, mix(u_pattern_uv.xy, u_pattern_uv.zw, fract(pixel / u_pattern_size)));
        frag_color = vec4(mix(c.rgb, pattern.rgb, min(amount * pattern.a, 1.0)), c.a);
        return;
    } else if (u_kind == 7) { // HueAdjust
        vec4 c = texture(u_tex, uv);
        vec3 hsv = rgb_to_hsv(c.rgb);
        hsv.x = fract(hsv.x + u_params.x);
        frag_color = vec4(hsv_to_rgb(hsv), c.a);
        return;
    } else if (u_kind == 8) { // EdgeDetect
        vec3 c0 = texture(u_tex, uv).rgb;
        vec3 cx = texture(u_tex, clamp(uv + vec2(u_texel.x, 0.0), 0.0, 1.0)).rgb;
        vec3 cy = texture(u_tex, clamp(uv + vec2(0.0, u_texel.y), 0.0, 1.0)).rgb;
        float edge = length(c0 - cx) + length(c0 - cy);
        float m = smoothstep(max(u_params.y, 0.05), max(u_params.y, 0.05) + 0.15, edge);
        frag_color = vec4(mix(c0, u_color.rgb, m * clamp(u_params.x, 0.0, 1.0)), 1.0);
        return;
    } else if (u_kind == 9) { // RGB Noise
        vec4 c = texture(u_tex, uv);
        float n = fract(sin(dot(uv + u_params.w, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
        frag_color = vec4(clamp(c.rgb + vec3(n) * u_params.x, 0.0, 1.0), c.a);
        return;
    } else if (u_kind == 10) { // Distort (underwater / heathaze / ripples)
        float amp = u_params.x * u_texel.x * 4.0;
        float freq = max(u_params.y, 4.0);
        float t = u_params.w * max(u_params.z, 1.0);
        vec2 off = vec2(sin(uv.y * freq + t), cos(uv.x * freq + t)) * amp;
        frag_color = texture(u_tex, clamp(uv + off, 0.0, 1.0));
        return;
    }
    if (u_kind == 11) {
        vec2 center = u_color.xy;
        if (u_flip) center.y = 1.0 / u_texel.y - center.y;
        vec2 diff = uv / u_texel - center;
        float len = length(diff);
        float width = max(0.0001, u_params.x);
        float wave = sin(len / width - u_params.w);
        float falloff = u_params.z > 0.0 ? max(1.0 - len / u_params.z, 0.0) : 1.0;
        uv += wave * wave * diff / max(len, width) * falloff * width * u_params.y * u_texel;
    }
    frag_color = texture(u_tex, uv);
}
)";

GLuint compile_fx_stage(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    const char* sources[] = {kFxVersion, src};
    glShaderSource(s, 2, sources, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0u;
    }
    return s;
}

} // namespace

bool Renderer2D::ensure_fx_program() {
    if (fx_program_ != 0u) return true;
    const GLuint vs = compile_fx_stage(GL_VERTEX_SHADER, kFxVertSrc);
    const GLuint fs = compile_fx_stage(GL_FRAGMENT_SHADER, kFxFragSrc);
    if (vs == 0u || fs == 0u) {
        if (vs != 0u) glDeleteShader(vs);
        if (fs != 0u) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    fx_program_ = prog;
    if (fx_vao_ == 0u) {
        glGenVertexArrays(1, &fx_vao_);
    }
    return true;
}

bool Renderer2D::begin_single_layer_fx() {
    const int w = gl_.viewport_w(), h = gl_.viewport_h();
    if (w <= 0 || h <= 0 || !ensure_fx_program()) return false;
    if (!surface_exists(fx_layer_surface_)) fx_layer_surface_ = surface_create(w, h);
    else if (surface_get_width(fx_layer_surface_) != w || surface_get_height(fx_layer_surface_) != h) {
        if (!surface_resize(fx_layer_surface_, w, h)) return false;
    }
    if (!surface_set_target(fx_layer_surface_)) return false;
    const auto& saved = surface_stack_.back();
    view_mat_ = saved.view_mat;
    proj_mat_ = saved.proj_mat;
    proj_is_ortho_ = saved.proj_is_ortho;
    cur_va_x_ = saved.va_x; cur_va_y_ = saved.va_y;
    cur_va_w_ = saved.va_w; cur_va_h_ = saved.va_h;
    cur_va_a_ = saved.va_a;
    clear_color(0, 0.0f);
    gl_.clear(false, true, true);
    fx_saved_blend_ = blend_ext_;
    if (blend_ext_ == std::array<int, 4>{5, 6, 5, 6}) set_blend_mode_ext_sepalpha(5, 6, 2, 6);
    return true;
}

void Renderer2D::apply_post_fx_on_current_target(const FxPostParams& fx, bool single_layer) {
    if (!initialized_ || (!single_layer && fx.kind == BuiltinFxKind::None)) return;
    flush();
    if (single_layer) {
        surface_reset_target();
        set_blend_mode_ext_sepalpha(fx_saved_blend_[0], fx_saved_blend_[1], fx_saved_blend_[2], fx_saved_blend_[3]);
    }
    const GpuSurface* dst = current_target_surface_ < 0 ? &display_surface_ : find_surface(current_target_surface_);
    if (!dst || !dst->alive || !ensure_fx_program()) return;

    const int x = gl_.viewport_x(), y = gl_.viewport_y();
    const int w = gl_.viewport_w(), h = gl_.viewport_h();
    if (w <= 0 || h <= 0) return;
    const auto* shader = fx.kind == BuiltinFxKind::WadShader ? shaders_.get_shader(fx.shader) : nullptr;
    const bool use_shader = shader && shader->compiled;
    const bool scissor = gl_.scissor_enabled();
    const int sx = gl_.scissor_x(), sy = gl_.scissor_y(), sw = gl_.scissor_w(), sh = gl_.scissor_h();
    gl_.set_scissor(false);
    const GpuSurface* source = nullptr;
    if (single_layer) {
        source = find_surface(fx_layer_surface_);
    } else {
        if (!fx_scratch_surf_.alive || fx_scratch_surf_.width != w || fx_scratch_surf_.height != h) {
            create_surface_gpu(fx_scratch_surf_, w, h, false);
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, dst->fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fx_scratch_surf_.fbo);
        // Authored shaders use top-down surface UVs on every render target.
        const bool flip = use_shader && current_target_surface_ < 0;
        glBlitFramebuffer(x, y, x + w, y + h, 0, flip ? h : 0, w, flip ? 0 : h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, dst->fbo);
        source = &fx_scratch_surf_;
    }
    gl_.set_scissor(scissor, sx, sy, sw, sh);
    if (!source) return;
    const bool prev_blend = gl_.blend_enabled();
    const bool prev_depth = gl_.depth_test_enabled();
    gl_.set_blend_enabled(single_layer);
    if (single_layer) gl_.set_blend_func_ext_sepalpha(2, 6, 2, 6);
    gl_.set_depth_test(false);
    gl_.set_cull_mode(0);
    if (use_shader) draw_filter_shader(fx, *shader, *source, single_layer);
    else draw_builtin_filter(fx, *source, single_layer);

    gl_.set_blend_enabled(prev_blend);
    gl_.set_depth_test(prev_depth);
    if (single_layer) gl_.set_blend_func_ext_sepalpha(blend_ext_[0], blend_ext_[1], blend_ext_[2], blend_ext_[3]);
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
}

void Renderer2D::draw_filter_shader(
    const FxPostParams& fx, const CompiledShader& shader, const GpuSurface& source, bool single_layer) {
    gl_.bind_program(shader.program);
    const Mat4 identity = Mat4::identity();
    shaders_.upload_gm_builtins(shader, identity, identity, identity, false, 0, false, 0, 0, 0,
                                false, 0, nullptr, nullptr, nullptr);
    const auto uniform = [&](std::string_view name, std::initializer_list<float> values) {
        shaders_.set_uniform_f(gl_, shaders_.get_uniform_handle(fx.shader, name), values.begin(), values.size());
    };
    uniform("gm_pTime", {fx.p3});
    uniform("gm_vTime", {fx.p3});
    uniform("gm_pSurfaceDimensions", {static_cast<float>(source.width), static_cast<float>(source.height)});
    uniform("gm_pSurfaceTexelSize", {1.0f / source.width, 1.0f / source.height});
    uniform("gm_pCamOffset", {fx.camera_x, fx.camera_y});
    uniform("gm_pPreMultiplyAlpha", {single_layer ? 1.0f : 0.0f});
    for (const auto& param : fx.parameters) {
        if (!param.sampler) {
            shaders_.set_uniform_f(gl_, shaders_.get_uniform_handle(fx.shader, param.name),
                                   param.values.data(), param.values.size());
            continue;
        }
        const int stage = shaders_.get_sampler_index(fx.shader, param.name);
        if (stage < 1) continue;
        const int texture = get_sprite_texture(param.sprite, 0);
        gl_.bind_texture_2d(resolve_texture_handle(texture), stage);
        auto& sampler = fx_samplers_[(param.repeat ? 2u : 0u) + (param.filter ? 1u : 0u)];
        if (sampler == 0) {
            glGenSamplers(1, &sampler);
            const GLint filter = param.filter ? GL_LINEAR : GL_NEAREST;
            const GLint wrap = param.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
            glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, filter);
            glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, filter);
            glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, wrap);
            glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, wrap);
        }
        glBindSampler(stage, sampler);
        const auto* sprite = assets_ ? assets_->get_sprite_asset(param.sprite) : nullptr;
        const float w = sprite ? static_cast<float>(sprite->width) : 0.0f;
        const float h = sprite ? static_cast<float>(sprite->height) : 0.0f;
        uniform(std::string(param.name) + "Dimensions", {w, h});
        uniform(std::string(param.name) + "TexelSize", {w > 0 ? 1.0f / w : 0, h > 0 ? 1.0f / h : 0});
    }
    gl_.bind_texture_2d(source.color_tex, 0);
    apply_current_sampler_params(source.color_tex, 0);
    const float top = current_target_surface_ < 0 ? 1.0f : -1.0f;
    const BatchVertex quad[] = {
        {.x = -1, .y = top, .u = 0, .v = 0}, {.x = 1, .y = top, .u = 1, .v = 0},
        {.x = -1, .y = -top, .u = 0, .v = 1}, {.x = 1, .y = -top, .u = 1, .v = 1},
    };
    gl_.bind_vao(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(quad), quad);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    for (int stage = 1; stage < shader.sampler_stage_count; ++stage) glBindSampler(stage, 0);
}

void Renderer2D::draw_builtin_filter(const FxPostParams& fx, const GpuSurface& source, bool single_layer) {
    gl_.bind_program(fx_program_);
    gl_.bind_vao(fx_vao_);
    const int pattern = fx.sprite >= 0 ? get_sprite_texture(fx.sprite, 0) : 0;
    gl_.bind_texture_2d(source.color_tex, 0);
    apply_current_sampler_params(source.color_tex, 0);

    glUniform1i(glGetUniformLocation(fx_program_, "u_tex"), 0);
    gl_.bind_texture_2d(resolve_texture_handle(pattern), 1);
    glUniform1i(glGetUniformLocation(fx_program_, "u_pattern"), 1);
    glUniform1i(glGetUniformLocation(fx_program_, "u_has_pattern"), pattern > 0);
    glUniform1i(glGetUniformLocation(fx_program_, "u_flip"), !single_layer && current_target_surface_ < 0);
    glUniform1i(glGetUniformLocation(fx_program_, "u_flip_source"), single_layer && current_target_surface_ < 0);
    if (pattern > 0) {
        const auto uv = get_texture_uvs(pattern);
        const auto& tex = texture_handles_[static_cast<std::size_t>(pattern)];
        glUniform4fv(glGetUniformLocation(fx_program_, "u_pattern_uv"), 1, uv.data());
        glUniform2f(glGetUniformLocation(fx_program_, "u_pattern_size"),
                    std::max(1.0f, tex.width * (uv[2] - uv[0])), std::max(1.0f, tex.height * (uv[3] - uv[1])));
    }
    glUniform1i(glGetUniformLocation(fx_program_, "u_kind"), static_cast<GLint>(fx.kind));
    glUniform4f(glGetUniformLocation(fx_program_, "u_params"), fx.p0, fx.p1, fx.p2, fx.p3);
    glUniform4f(glGetUniformLocation(fx_program_, "u_color"), fx.color[0], fx.color[1], fx.color[2], fx.color[3]);
    glUniform2f(glGetUniformLocation(fx_program_, "u_texel"),
                1.0f / static_cast<float>(source.width),
                1.0f / static_cast<float>(source.height));

    glDrawArrays(GL_TRIANGLES, 0, 3);

}

} // namespace gms
