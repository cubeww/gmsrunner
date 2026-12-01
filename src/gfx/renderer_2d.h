#pragma once

#include "core/result.h"
#include "gfx/gl_state.h"
#include "wad/game_data.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

struct GpuTexture {
    std::uint32_t handle = 0;
    int width = 0;
    int height = 0;
};

struct BatchVertex {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    std::uint32_t rgba = 0xFFFFFFFFu;
};

struct PresentRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// Unified OpenGL 3.3 Core / WebGL 2.0 2D batch renderer and application surface manager.
class Renderer2D {
public:
    Renderer2D() = default;
    ~Renderer2D();

    Renderer2D(const Renderer2D&) = delete;
    Renderer2D& operator=(const Renderer2D&) = delete;

    // Initializes GL shaders, batch buffers, and uploads all embedded TXTR pages.
    Status init(const GameData& data);
    void shutdown();

    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }

    // Frame & Application Surface lifecycle
    void begin_frame(int app_width, int app_height);
    void begin_view(
        float view_x,
        float view_y,
        float view_w,
        float view_h,
        int port_x,
        int port_y,
        int port_w,
        int port_h);
    void begin_gui(float gui_w, float gui_h);
    void flush();
    void end_frame_and_present(int window_width, int window_height, bool keep_aspect = true);

    // Captures the current application surface FBO to a PNG file (desktop/verification).
    Status save_app_surface_png(const std::filesystem::path& path) const;

    [[nodiscard]] PresentRect last_present_rect() const noexcept { return last_present_rect_; }
    [[nodiscard]] int app_surface_width() const noexcept { return app_w_; }
    [[nodiscard]] int app_surface_height() const noexcept { return app_h_; }

    // Draw state
    void set_color(std::uint32_t bgr) noexcept { draw_color_ = bgr & 0x00FFFFFFu; }
    [[nodiscard]] std::uint32_t get_color() const noexcept { return draw_color_; }
    void set_alpha(float alpha) noexcept { draw_alpha_ = alpha; }
    [[nodiscard]] float get_alpha() const noexcept { return draw_alpha_; }
    void set_font(std::int32_t font_idx) noexcept { draw_font_ = font_idx; }
    [[nodiscard]] std::int32_t get_font() const noexcept { return draw_font_; }
    void set_halign(std::int32_t halign) noexcept { draw_halign_ = halign; }
    [[nodiscard]] std::int32_t get_halign() const noexcept { return draw_halign_; }
    void set_valign(std::int32_t valign) noexcept { draw_valign_ = valign; }
    [[nodiscard]] std::int32_t get_valign() const noexcept { return draw_valign_; }
    void set_blend_mode(BlendMode mode);
    [[nodiscard]] BlendMode get_blend_mode() const noexcept { return blend_mode_; }

    void clear_color(std::uint32_t bgr, float alpha = 1.0f);

    // High-level GameMaker 2D draw operations
    void draw_tpag(
        std::int32_t tpag_index,
        float x,
        float y,
        float xscale,
        float yscale,
        float angle_deg,
        std::uint32_t bgr,
        float alpha,
        float origin_x = 0.0f,
        float origin_y = 0.0f);

    void draw_sprite(
        std::int32_t sprite_index,
        std::int32_t subimg,
        float x,
        float y,
        float xscale = 1.0f,
        float yscale = 1.0f,
        float angle_deg = 0.0f,
        std::uint32_t bgr = 0xFFFFFFu,
        float alpha = 1.0f);

    void draw_sprite_part(
        std::int32_t sprite_index,
        std::int32_t subimg,
        float left,
        float top,
        float width,
        float height,
        float x,
        float y,
        float xscale = 1.0f,
        float yscale = 1.0f,
        std::uint32_t bgr = 0xFFFFFFu,
        float alpha = 1.0f);

    void draw_sprite_stretched(
        std::int32_t sprite_index,
        std::int32_t subimg,
        float x,
        float y,
        float width,
        float height,
        std::uint32_t bgr = 0xFFFFFFu,
        float alpha = 1.0f);

    void draw_sprite_tiled(
        std::int32_t sprite_index,
        std::int32_t subimg,
        float x,
        float y,
        float xscale,
        float yscale,
        std::uint32_t bgr,
        float alpha,
        float view_x,
        float view_y,
        float view_w,
        float view_h);

    void draw_background(
        std::int32_t bg_index,
        float x,
        float y,
        bool tile_x,
        bool tile_y,
        bool stretch,
        float view_x,
        float view_y,
        float view_w,
        float view_h,
        std::uint32_t bgr = 0xFFFFFFu,
        float alpha = 1.0f);

    void draw_room_tile(const RoomTile& tile);

    void draw_text(
        std::string_view text,
        float x,
        float y,
        float xscale = 1.0f,
        float yscale = 1.0f,
        float angle_deg = 0.0f,
        std::uint32_t bgr = 0xFFFFFFFFu,
        float alpha = -1.0f,
        float sep = -1.0f,
        float max_w = -1.0f);

    // Primitives
    void draw_rectangle(float x1, float y1, float x2, float y2, bool outline,
                        std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4, float alpha);
    void draw_circle(float cx, float cy, float radius, bool outline,
                     std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments = 24);
    void draw_ellipse(float x1, float y1, float x2, float y2, bool outline,
                      std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments = 24);
    void draw_line(float x1, float y1, float x2, float y2, float width,
                   std::uint32_t c1, std::uint32_t c2, float alpha);
    void draw_triangle(float x1, float y1, float x2, float y2, float x3, float y3, bool outline,
                       std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, float alpha);
    void draw_point(float x, float y, std::uint32_t bgr, float alpha);

    // Pure-CPU text measurement (works without an active GL context in headless mode!)
    static void measure_text_cpu(
        const GameData& data,
        std::int32_t font_idx,
        std::string_view text,
        float& out_w,
        float& out_h,
        float sep = -1.0f,
        float max_w = -1.0f);

    [[nodiscard]] std::size_t frame_draw_calls() const noexcept { return frame_draw_calls_; }
    [[nodiscard]] GLStateCache& gl_state() noexcept { return gl_; }

private:
    Status create_shader_program();
    void ensure_app_surface(int width, int height);
    void destroy_app_surface();
    void set_ortho(float left, float right, float bottom, float top);
    void set_batch_state(std::uint32_t tex_handle, std::uint32_t prim_mode);
    void push_quad(
        std::uint32_t tex_handle,
        float x0, float y0, float u0, float v0, std::uint32_t c0,
        float x1, float y1, float u1, float v1, std::uint32_t c1,
        float x2, float y2, float u2, float v2, std::uint32_t c2,
        float x3, float y3, float u3, float v3, std::uint32_t c3);
    void push_triangle(
        std::uint32_t tex_handle,
        float x0, float y0, std::uint32_t c0,
        float x1, float y1, std::uint32_t c1,
        float x2, float y2, std::uint32_t c2);

    static std::uint32_t pack_bgr_alpha(std::uint32_t bgr, float alpha) noexcept;
    static std::vector<std::string> split_text_lines(
        const GameData& data,
        const FontAsset& font,
        bool builtin,
        std::string_view text,
        float max_w);

    const GameData* data_ = nullptr;
    GLStateCache gl_{};
    bool initialized_ = false;

    std::uint32_t program_ = 0;
    std::int32_t u_mvp_loc_ = -1;
    std::int32_t u_tex_loc_ = -1;

    std::uint32_t vao_ = 0;
    std::uint32_t vbo_ = 0;
    std::uint32_t white_tex_ = 0;

    // Application Surface FBO
    std::uint32_t app_fbo_ = 0;
    std::uint32_t app_color_tex_ = 0;
    int app_w_ = 0;
    int app_h_ = 0;
    PresentRect last_present_rect_{};

    std::vector<GpuTexture> textures_;
    GpuTexture builtin_font_tex_{};
    std::vector<std::unordered_map<std::uint16_t, std::size_t>> font_glyph_maps_;

    // Batch state
    static constexpr std::size_t kMaxBatchVertices = 16384u;
    std::vector<BatchVertex> vertices_;
    std::uint32_t current_batch_tex_ = 0;
    std::uint32_t current_prim_mode_ = 0;
    float current_mvp_[16]{};
    std::size_t frame_draw_calls_ = 0;

    // GML draw state
    std::uint32_t draw_color_ = 0xFFFFFFu;
    float draw_alpha_ = 1.0f;
    std::int32_t draw_font_ = -1;
    std::int32_t draw_halign_ = 0; // 0=left, 1=center, 2=right
    std::int32_t draw_valign_ = 0; // 0=top, 1=middle, 2=bottom
    BlendMode blend_mode_ = BlendMode::Normal;
};

} // namespace gms
