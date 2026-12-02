#pragma once

#include <array>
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

struct StencilState {
    bool enabled = false;
    std::uint32_t func = 8; // cmpfunc_always
    std::uint32_t ref = 0;
    std::uint32_t read_mask = 0xffffffffu;
    std::uint32_t write_mask = 0xffffffffu;
    std::uint32_t fail = 1; // stencilop_keep
    std::uint32_t depth_fail = 1;
    std::uint32_t pass = 1;

    bool operator==(const StencilState&) const = default;
};

class GLStateCache {
public:
    static constexpr int kMaxTextureUnits = 8;

    GLContextInfo query_context_info() const;

    void set_viewport(int x, int y, int width, int height);
    void set_scissor(bool enabled, int x = 0, int y = 0, int width = 0, int height = 0);
    void set_clear_color(float r, float g, float b, float a);
    void clear(bool color = true, bool depth = false, bool stencil = false);
    void clear_depth(float depth_val);
    void clear_stencil(int value);
    void set_stencil(const StencilState& state);
    [[nodiscard]] const StencilState& stencil() const noexcept { return stencil_; }

    void set_blend_enabled(bool enabled);
    void set_blend_mode(BlendMode mode);
    void set_blend_func_ext(int gm_src, int gm_dst);
    void set_blend_func_ext_sepalpha(int gm_src, int gm_dst, int gm_src_alpha, int gm_dst_alpha);
    void set_depth_test(bool enabled);
    void set_depth_write(bool enabled);
    void set_depth_func(int gm_cmpfunc); // 1=never,2=less,3=equal,4=lequal,5=greater,6=notequal,7=gequal,8=always
    void set_cull_mode(int mode, bool flip_winding = false); // 0=none, 1=cw, 2=ccw
    void set_color_write(bool r, bool g, bool b, bool a);

    void bind_program(std::uint32_t program);
    void bind_vao(std::uint32_t vao);
    void bind_framebuffer(std::uint32_t fbo);
    void bind_texture_2d(std::uint32_t texture, int unit = 0);
    void invalidate_texture_binding(std::uint32_t texture) noexcept;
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

    [[nodiscard]] bool blend_enabled() const noexcept { return blend_valid_ ? blend_enabled_ : true; }
    [[nodiscard]] int blend_src_gm() const noexcept { return gm_blend_src_; }
    [[nodiscard]] int blend_dst_gm() const noexcept { return gm_blend_dst_; }
    [[nodiscard]] int blend_src_a_gm() const noexcept { return gm_blend_src_a_; }
    [[nodiscard]] int blend_dst_a_gm() const noexcept { return gm_blend_dst_a_; }
    [[nodiscard]] bool depth_test_enabled() const noexcept { return depth_test_; }
    [[nodiscard]] bool depth_write_enabled() const noexcept { return depth_write_; }
    [[nodiscard]] int depth_func_gm() const noexcept { return gm_depth_func_; }
    [[nodiscard]] int cull_mode() const noexcept { return cull_mode_; }
    [[nodiscard]] bool color_mask_r() const noexcept { return mask_r_; }
    [[nodiscard]] bool color_mask_g() const noexcept { return mask_g_; }
    [[nodiscard]] bool color_mask_b() const noexcept { return mask_b_; }
    [[nodiscard]] bool color_mask_a() const noexcept { return mask_a_; }

private:
    StencilState stencil_{};
    bool stencil_valid_ = false;
    static std::uint32_t gm_blend_factor_to_gl(int gm_factor) noexcept;
    static std::uint32_t gm_cmp_func_to_gl(int gm_cmp) noexcept;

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
    int gm_blend_src_ = 5;
    int gm_blend_dst_ = 6;
    int gm_blend_src_a_ = 5;
    int gm_blend_dst_a_ = 6;
    std::uint32_t blend_src_rgb_ = 0;
    std::uint32_t blend_dst_rgb_ = 0;
    std::uint32_t blend_src_a_ = 0;
    std::uint32_t blend_dst_a_ = 0;

    bool depth_test_valid_ = false;
    bool depth_test_ = false;
    bool depth_write_valid_ = false;
    bool depth_write_ = true;
    bool depth_func_valid_ = false;
    int gm_depth_func_ = 4; // cmpfunc_lessequal

    bool cull_valid_ = false;
    int cull_mode_ = 0;
    bool cull_flip_winding_ = false;

    bool color_mask_valid_ = false;
    bool mask_r_ = true;
    bool mask_g_ = true;
    bool mask_b_ = true;
    bool mask_a_ = true;

    std::uint32_t current_program_ = 0xFFFFFFFFu;
    std::uint32_t current_vao_ = 0xFFFFFFFFu;
    std::uint32_t current_fbo_ = 0xFFFFFFFFu;
    std::array<std::uint32_t, kMaxTextureUnits> current_tex_{
        0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
        0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
};

} // namespace gms
