#include "gfx/gl_state.h"

#include "gfx/gl_headers.h"

namespace gms {

namespace {

std::string safe_gl_string(GLenum name) {
    const GLubyte* ptr = glGetString(name);
    if (ptr == nullptr) {
        return "<unknown>";
    }
    return reinterpret_cast<const char*>(ptr);
}

} // namespace

std::uint32_t GLStateCache::gm_blend_factor_to_gl(int gm_factor) noexcept {
    // GM bm_* factor constants (1-based)
    switch (gm_factor) {
        case 1:  return GL_ZERO;                // bm_zero
        case 2:  return GL_ONE;                 // bm_one
        case 3:  return GL_SRC_COLOR;           // bm_src_colour
        case 4:  return GL_ONE_MINUS_SRC_COLOR; // bm_inv_src_colour
        case 5:  return GL_SRC_ALPHA;           // bm_src_alpha
        case 6:  return GL_ONE_MINUS_SRC_ALPHA; // bm_inv_src_alpha
        case 7:  return GL_DST_ALPHA;           // bm_dest_alpha
        case 8:  return GL_ONE_MINUS_DST_ALPHA; // bm_inv_dest_alpha
        case 9:  return GL_DST_COLOR;           // bm_dest_colour
        case 10: return GL_ONE_MINUS_DST_COLOR; // bm_inv_dest_colour
        case 11: return GL_SRC_ALPHA_SATURATE;  // bm_src_alpha_sat
        default: return GL_SRC_ALPHA;
    }
}

std::uint32_t GLStateCache::gm_cmp_func_to_gl(int gm_cmp) noexcept {
    // GM cmpfunc_* constants (1-based)
    switch (gm_cmp) {
        case 1: return GL_NEVER;
        case 2: return GL_LESS;
        case 3: return GL_EQUAL;
        case 4: return GL_LEQUAL;
        case 5: return GL_GREATER;
        case 6: return GL_NOTEQUAL;
        case 7: return GL_GEQUAL;
        case 8: return GL_ALWAYS;
        default: return GL_LEQUAL;
    }
}

GLContextInfo GLStateCache::query_context_info() const {
    GLContextInfo info{};
    info.vendor = safe_gl_string(GL_VENDOR);
    info.renderer = safe_gl_string(GL_RENDERER);
    info.version = safe_gl_string(GL_VERSION);
    info.glsl_version = safe_gl_string(GL_SHADING_LANGUAGE_VERSION);
    GLint max_tex = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    info.max_texture_size = static_cast<int>(max_tex);
    return info;
}

void GLStateCache::set_viewport(int x, int y, int width, int height) {
    if (vp_x_ == x && vp_y_ == y && vp_w_ == width && vp_h_ == height) {
        return;
    }
    vp_x_ = x;
    vp_y_ = y;
    vp_w_ = width;
    vp_h_ = height;
    glViewport(x, y, width, height);
}

void GLStateCache::set_scissor(bool enabled, int x, int y, int width, int height) {
    if (!scissor_valid_ || scissor_enabled_ != enabled) {
        scissor_valid_ = true;
        scissor_enabled_ = enabled;
        if (enabled) {
            glEnable(GL_SCISSOR_TEST);
        } else {
            glDisable(GL_SCISSOR_TEST);
        }
    }
    if (enabled && (sc_x_ != x || sc_y_ != y || sc_w_ != width || sc_h_ != height)) {
        sc_x_ = x;
        sc_y_ = y;
        sc_w_ = width;
        sc_h_ = height;
        glScissor(x, y, width < 0 ? 0 : width, height < 0 ? 0 : height);
    }
}

void GLStateCache::set_clear_color(float r, float g, float b, float a) {
    if (clear_r_ == r && clear_g_ == g && clear_b_ == b && clear_a_ == a) {
        return;
    }
    clear_r_ = r;
    clear_g_ = g;
    clear_b_ = b;
    clear_a_ = a;
    glClearColor(r, g, b, a);
}

void GLStateCache::clear(bool color, bool depth, bool stencil) {
    GLbitfield mask = 0;
    if (color) mask |= GL_COLOR_BUFFER_BIT;
    if (depth) mask |= GL_DEPTH_BUFFER_BIT;
    if (stencil) mask |= GL_STENCIL_BUFFER_BIT;
    if (mask != 0) {
        if (stencil) glStencilMask(0xffffffffu);
        if (depth && depth_write_valid_ && !depth_write_) {
            glDepthMask(GL_TRUE);
            glClear(mask);
            glDepthMask(GL_FALSE);
        } else {
            glClear(mask);
        }
        if (stencil) glStencilMask(stencil_.write_mask);
    }
}

void GLStateCache::clear_stencil(int value) {
    glStencilMask(0xffffffffu);
    glClearBufferiv(GL_STENCIL, 0, &value);
    glStencilMask(stencil_.write_mask);
}

void GLStateCache::set_stencil(const StencilState& state) {
    if (!stencil_valid_ || stencil_.enabled != state.enabled) {
        if (state.enabled) glEnable(GL_STENCIL_TEST);
        else glDisable(GL_STENCIL_TEST);
    }
    if (!stencil_valid_ || stencil_.func != state.func || stencil_.ref != state.ref ||
        stencil_.read_mask != state.read_mask) {
        glStencilFunc(gm_cmp_func_to_gl(state.func), state.ref & 0xffu, state.read_mask);
    }
    if (!stencil_valid_ || stencil_.write_mask != state.write_mask) {
        glStencilMask(state.write_mask);
    }
    if (!stencil_valid_ || stencil_.fail != state.fail || stencil_.depth_fail != state.depth_fail ||
        stencil_.pass != state.pass) {
        // GameMaker uses the D3D stencil operation numbers, starting at 1.
        static constexpr GLenum ops[] = {GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR,
                                         GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
        glStencilOp(ops[state.fail], ops[state.depth_fail], ops[state.pass]);
    }
    stencil_ = state;
    stencil_valid_ = true;
}

void GLStateCache::clear_depth(float depth_val) {
#if defined(__EMSCRIPTEN__)
    glClearDepthf(depth_val);
#else
    glClearDepth(static_cast<double>(depth_val));
#endif
    if (depth_write_valid_ && !depth_write_) {
        glDepthMask(GL_TRUE);
        glClear(GL_DEPTH_BUFFER_BIT);
        glDepthMask(GL_FALSE);
    } else {
        glClear(GL_DEPTH_BUFFER_BIT);
    }
#if defined(__EMSCRIPTEN__)
    glClearDepthf(1.0f);
#else
    glClearDepth(1.0);
#endif
}

void GLStateCache::set_blend_enabled(bool enabled) {
    if (blend_valid_ && blend_enabled_ == enabled) {
        return;
    }
    blend_valid_ = true;
    blend_enabled_ = enabled;
    if (enabled) {
        glEnable(GL_BLEND);
    } else {
        glDisable(GL_BLEND);
    }
}

void GLStateCache::set_blend_mode(BlendMode mode) {
    switch (mode) {
        case BlendMode::Normal:
            set_blend_func_ext(5, 6); // src_alpha, inv_src_alpha
            break;
        case BlendMode::Add:
            set_blend_func_ext(5, 2); // src_alpha, one
            break;
        case BlendMode::Max:
            set_blend_func_ext(5, 4); // src_alpha, inv_src_color
            break;
        case BlendMode::Subtract:
            set_blend_func_ext(1, 4); // zero, inv_src_color
            break;
    }
}

void GLStateCache::set_blend_func_ext(int gm_src, int gm_dst) {
    set_blend_func_ext_sepalpha(gm_src, gm_dst, gm_src, gm_dst);
}

void GLStateCache::set_blend_func_ext_sepalpha(int gm_src, int gm_dst, int gm_src_alpha, int gm_dst_alpha) {
    const std::uint32_t sr = gm_blend_factor_to_gl(gm_src);
    const std::uint32_t dr = gm_blend_factor_to_gl(gm_dst);
    const std::uint32_t sa = gm_blend_factor_to_gl(gm_src_alpha);
    const std::uint32_t da = gm_blend_factor_to_gl(gm_dst_alpha);
    gm_blend_src_ = gm_src;
    gm_blend_dst_ = gm_dst;
    gm_blend_src_a_ = gm_src_alpha;
    gm_blend_dst_a_ = gm_dst_alpha;
    if (blend_func_valid_ &&
        blend_src_rgb_ == sr && blend_dst_rgb_ == dr &&
        blend_src_a_ == sa && blend_dst_a_ == da) {
        return;
    }
    blend_func_valid_ = true;
    blend_src_rgb_ = sr;
    blend_dst_rgb_ = dr;
    blend_src_a_ = sa;
    blend_dst_a_ = da;
    glBlendFuncSeparate(sr, dr, sa, da);
}

void GLStateCache::set_depth_test(bool enabled) {
    if (depth_test_valid_ && depth_test_ == enabled) {
        return;
    }
    depth_test_valid_ = true;
    depth_test_ = enabled;
    if (enabled) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(gm_cmp_func_to_gl(gm_depth_func_));
        depth_func_valid_ = true;
    } else {
        glDisable(GL_DEPTH_TEST);
    }
}

void GLStateCache::set_depth_write(bool enabled) {
    if (depth_write_valid_ && depth_write_ == enabled) {
        return;
    }
    depth_write_valid_ = true;
    depth_write_ = enabled;
    glDepthMask(enabled ? GL_TRUE : GL_FALSE);
}

void GLStateCache::set_depth_func(int gm_cmpfunc) {
    if (depth_func_valid_ && gm_depth_func_ == gm_cmpfunc) {
        return;
    }
    depth_func_valid_ = true;
    gm_depth_func_ = gm_cmpfunc;
    glDepthFunc(gm_cmp_func_to_gl(gm_cmpfunc));
}

void GLStateCache::set_cull_mode(int mode, bool flip_winding) {
    if (cull_valid_ && cull_mode_ == mode && cull_flip_winding_ == flip_winding) {
        return;
    }
    cull_valid_ = true;
    cull_mode_ = mode;
    cull_flip_winding_ = flip_winding;
    if (mode == 0) {
        glDisable(GL_CULL_FACE);
    } else {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        // mode == 1: cull clockwise (CCW front); mode == 2: cull counter-clockwise (CW front)
        const bool ccw_front = (mode == 1) ^ flip_winding;
        glFrontFace(ccw_front ? GL_CCW : GL_CW);
    }
}

void GLStateCache::set_color_write(bool r, bool g, bool b, bool a) {
    if (color_mask_valid_ && mask_r_ == r && mask_g_ == g && mask_b_ == b && mask_a_ == a) {
        return;
    }
    color_mask_valid_ = true;
    mask_r_ = r;
    mask_g_ = g;
    mask_b_ = b;
    mask_a_ = a;
    glColorMask(r ? GL_TRUE : GL_FALSE, g ? GL_TRUE : GL_FALSE,
                b ? GL_TRUE : GL_FALSE, a ? GL_TRUE : GL_FALSE);
}

void GLStateCache::bind_program(std::uint32_t program) {
    if (current_program_ == program) {
        return;
    }
    current_program_ = program;
    glUseProgram(program);
}

void GLStateCache::bind_vao(std::uint32_t vao) {
    if (current_vao_ == vao) {
        return;
    }
    current_vao_ = vao;
    glBindVertexArray(vao);
}

void GLStateCache::bind_framebuffer(std::uint32_t fbo) {
    if (current_fbo_ == fbo) {
        return;
    }
    current_fbo_ = fbo;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}

void GLStateCache::bind_texture_2d(std::uint32_t texture, int unit) {
    if (unit < 0 || unit >= kMaxTextureUnits) return;
    if (current_tex_[static_cast<std::size_t>(unit)] == texture) {
        return;
    }
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
    glBindTexture(GL_TEXTURE_2D, texture);
    current_tex_[static_cast<std::size_t>(unit)] = texture;
    if (unit != 0) {
        glActiveTexture(GL_TEXTURE0);
    }
}

void GLStateCache::invalidate_texture_binding(std::uint32_t texture) noexcept {
    if (texture == 0u) return;
    for (auto& t : current_tex_) {
        if (t == texture) t = 0xFFFFFFFFu;
    }
}

void GLStateCache::reset_cache() {
    stencil_valid_ = false;
    vp_x_ = vp_y_ = vp_w_ = vp_h_ = -1;
    scissor_valid_ = false;
    scissor_enabled_ = false;
    sc_x_ = sc_y_ = sc_w_ = sc_h_ = 0;
    clear_r_ = clear_g_ = clear_b_ = clear_a_ = -1.0f;
    blend_valid_ = false;
    blend_func_valid_ = false;
    depth_test_valid_ = false;
    depth_write_valid_ = false;
    depth_func_valid_ = false;
    cull_valid_ = false;
    color_mask_valid_ = false;
    current_program_ = 0xFFFFFFFFu;
    current_vao_ = 0xFFFFFFFFu;
    current_fbo_ = 0xFFFFFFFFu;
    current_tex_.fill(0xFFFFFFFFu);
}

} // namespace gms
