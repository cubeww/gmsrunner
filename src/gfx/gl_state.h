#pragma once

#include <cstdint>
#include <string>

namespace gms {

enum class BlendMode : std::uint8_t {
    Normal = 0,   // bm_normal: src_alpha, inv_src_alpha
    Add = 1,      // bm_add:    src_alpha, one
    Max = 2,      // bm_max:    src_alpha, inv_src_color
    Subtract = 3, // bm_subtract: zero, inv_src_color
};

struct GLContextInfo {
    std::string vendor;
    std::string renderer;
    std::string version;
    std::string glsl_version;
    int max_texture_size = 0;
};

class GLStateCache {
public:
    GLContextInfo query_context_info() const;

    void set_viewport(int x, int y, int width, int height);
    void set_clear_color(float r, float g, float b, float a);
    void clear(bool color = true, bool depth = false, bool stencil = false);

    void set_blend_enabled(bool enabled);
    void set_blend_mode(BlendMode mode);
    void bind_program(std::uint32_t program);
    void bind_vao(std::uint32_t vao);
    void bind_framebuffer(std::uint32_t fbo);
    void bind_texture_2d(std::uint32_t texture, int unit = 0);
    void reset_cache();

private:
    int vp_x_ = -1;
    int vp_y_ = -1;
    int vp_w_ = -1;
    int vp_h_ = -1;

    float clear_r_ = -1.0f;
    float clear_g_ = -1.0f;
    float clear_b_ = -1.0f;
    float clear_a_ = -1.0f;

    bool blend_valid_ = false;
    bool blend_enabled_ = false;
    bool blend_mode_valid_ = false;
    BlendMode blend_mode_ = BlendMode::Normal;

    std::uint32_t current_program_ = 0xFFFFFFFFu;
    std::uint32_t current_vao_ = 0xFFFFFFFFu;
    std::uint32_t current_fbo_ = 0xFFFFFFFFu;
    std::uint32_t current_tex0_ = 0xFFFFFFFFu;
};

} // namespace gms
