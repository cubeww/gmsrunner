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
    void set_scissor(bool enabled, int x = 0, int y = 0, int width = 0, int height = 0);
    void set_clear_color(float r, float g, float b, float a);
    void clear(bool color = true, bool depth = false, bool stencil = false);

    void set_blend_enabled(bool enabled);
    void set_blend_mode(BlendMode mode);
    void set_blend_func_ext(int gm_src, int gm_dst);
    void set_blend_func_ext_sepalpha(int gm_src, int gm_dst, int gm_src_alpha, int gm_dst_alpha);
    void set_depth_test(bool enabled);
    void set_depth_write(bool enabled);
    void set_cull_mode(int mode); // 0=none, 1=cw (cull back/ccw), 2=ccw (cull front/cw)
    void set_color_write(bool r, bool g, bool b, bool a);

    void bind_program(std::uint32_t program);
    void bind_vao(std::uint32_t vao);
    void bind_framebuffer(std::uint32_t fbo);
    void bind_texture_2d(std::uint32_t texture, int unit = 0);
    void reset_cache();

    [[nodiscard]] int viewport_x() const noexcept { return vp_x_; }
    [[nodiscard]] int viewport_y() const noexcept { return vp_y_; }
    [[nodiscard]] int viewport_w() const noexcept { return vp_w_; }
    [[nodiscard]] int viewport_h() const noexcept { return vp_h_; }
    [[nodiscard]] bool scissor_enabled() const noexcept { return scissor_enabled_; }
    [[nodiscard]] int scissor_x() const noexcept { return sc_x_; }
    [[nodiscard]] int scissor_y() const noexcept { return sc_y_; }
    [[nodiscard]] int scissor_w() const noexcept { return sc_w_; }
    [[nodiscard]] int scissor_h() const noexcept { return sc_h_; }

private:
    static std::uint32_t gm_blend_factor_to_gl(int gm_factor) noexcept;

    int vp_x_ = -1;
    int vp_y_ = -1;
    int vp_w_ = -1;
    int vp_h_ = -1;

    bool scissor_valid_ = false;
    bool scissor_enabled_ = false;
    int sc_x_ = 0;
    int sc_y_ = 0;
    int sc_w_ = 0;
    int sc_h_ = 0;

    float clear_r_ = -1.0f;
    float clear_g_ = -1.0f;
    float clear_b_ = -1.0f;
    float clear_a_ = -1.0f;

    bool blend_valid_ = false;
    bool blend_enabled_ = false;
    bool blend_func_valid_ = false;
    std::uint32_t blend_src_rgb_ = 0;
    std::uint32_t blend_dst_rgb_ = 0;
    std::uint32_t blend_src_a_ = 0;
    std::uint32_t blend_dst_a_ = 0;

    bool depth_test_valid_ = false;
    bool depth_test_ = false;
    bool depth_write_valid_ = false;
    bool depth_write_ = true;

    bool cull_valid_ = false;
    int cull_mode_ = 0;

    bool color_mask_valid_ = false;
    bool mask_r_ = true;
    bool mask_g_ = true;
    bool mask_b_ = true;
    bool mask_a_ = true;

    std::uint32_t current_program_ = 0xFFFFFFFFu;
    std::uint32_t current_vao_ = 0xFFFFFFFFu;
    std::uint32_t current_fbo_ = 0xFFFFFFFFu;
    std::uint32_t current_tex0_ = 0xFFFFFFFFu;
};

} // namespace gms
