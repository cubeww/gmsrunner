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
    if (color) {
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (depth) {
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    if (stencil) {
        mask |= GL_STENCIL_BUFFER_BIT;
    }
    if (mask != 0) {
        glClear(mask);
    }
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
    if (blend_mode_valid_ && blend_mode_ == mode) {
        return;
    }
    blend_mode_valid_ = true;
    blend_mode_ = mode;
    switch (mode) {
        case BlendMode::Normal:
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::Add:
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ONE);
            break;
        case BlendMode::Max:
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_COLOR, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case BlendMode::Subtract:
            glBlendFuncSeparate(GL_ZERO, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);
            break;
    }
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
    if (unit == 0 && current_tex0_ == texture) {
        return;
    }
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
    glBindTexture(GL_TEXTURE_2D, texture);
    if (unit == 0) {
        current_tex0_ = texture;
    }
}

void GLStateCache::reset_cache() {
    vp_x_ = vp_y_ = vp_w_ = vp_h_ = -1;
    clear_r_ = clear_g_ = clear_b_ = clear_a_ = -1.0f;
    blend_valid_ = false;
    blend_mode_valid_ = false;
    current_program_ = 0xFFFFFFFFu;
    current_vao_ = 0xFFFFFFFFu;
    current_fbo_ = 0xFFFFFFFFu;
    current_tex0_ = 0xFFFFFFFFu;
}

} // namespace gms
