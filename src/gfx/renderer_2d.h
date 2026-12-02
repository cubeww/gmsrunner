#pragma once

#include "core/result.h"
#include "gfx/d3d_model.h"
#include "gfx/gl_state.h"
#include "gfx/mat4.h"
#include "gfx/shader_manager.h"
#include "gfx/vertex_buffer.h"
#include "wad/game_data.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class AssetManager;
class VirtualFileSystem;

struct GpuTexture {
    std::uint32_t handle = 0;
    int width = 0;
    int height = 0;
};

struct BatchVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float nx = 0.0f;
    float ny = 0.0f;
    float nz = 1.0f;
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

enum class TextureGroupStatus : std::int32_t {
    Unloaded = 0,
    Loading = 1,
    Loaded = 2,
    Fetched = 3,
};

struct TextureGroupRuntime {
    std::string name;
    std::uint32_t load_type = 0; // 0 = InFile (default), 1+ = Dynamic/Separate
    std::vector<std::int32_t> texture_page_ids;
    std::vector<std::int32_t> sprite_ids;
    std::vector<std::int32_t> font_ids;
    std::vector<std::int32_t> tileset_ids;
    bool loaded = false;
    bool fetched = false;
};

struct GpuStateSnapshot {
    StencilState stencil{};
    bool blend_enable = true;
    int blend_src = 5;   // bm_src_alpha
    int blend_dst = 6;   // bm_inv_src_alpha
    int blend_src_a = 5;
    int blend_dst_a = 6;
    bool alpha_test_enable = false;
    int alpha_test_ref = 0;
    bool ztest_enable = false;
    bool zwrite_enable = true;
    int zfunc = 4;       // cmpfunc_lessequal
    int cull_mode = 0;   // cull_noculling
    bool color_write_r = true;
    bool color_write_g = true;
    bool color_write_b = true;
    bool color_write_a = true;
    bool tex_filter = false;
    bool tex_repeat = false;
    bool fog_enable = false;
    std::uint32_t fog_color = 0u;
    float fog_start = 0.0f;
    float fog_end = 0.0f;
};

enum class BuiltinFxKind : std::int32_t {
    None = 0,
    Blur = 1,
    Pixelate = 2,
    Colourise = 3,
    Desaturate = 4,
    Screenshake = 5,
    Vignette = 6,
    HueAdjust = 7,
    EdgeDetect = 8,
    RgbNoise = 9,
    Distort = 10,
    Ripples = 11,
    WadShader,
};

struct FxShaderParameter {
    std::string_view name;
    std::vector<float> values;
    std::int32_t sprite = -1;
    bool sampler = false;
    bool repeat = false;
    bool filter = false;
};

struct FxPostParams {
    std::int32_t sprite = -1;
    BuiltinFxKind kind = BuiltinFxKind::None;
    float p0 = 0.0f;
    float p1 = 0.0f;
    float p2 = 0.0f;
    float p3 = 0.0f;
    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    std::int32_t shader = -1;
    float camera_x = 0.0f;
    float camera_y = 0.0f;
    std::vector<FxShaderParameter> parameters;
};

// Unified OpenGL 3.3 Core / WebGL 2.0 2D & legacy 3D batch renderer, FBO surface pool, and texture manager.
class Renderer2D {
public:
    Renderer2D() = default;
    ~Renderer2D();

    Renderer2D(const Renderer2D&) = delete;
    Renderer2D& operator=(const Renderer2D&) = delete;

    // Initializes GL shaders, batch buffers, built-in font & particle textures, and texture-group metadata.
    Status init(const GameData& data);
    void shutdown();

    void set_asset_manager(const AssetManager* assets) noexcept { assets_ = assets; }
    void release_dynamic_image(std::int32_t dyn_id);
    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }

    // Texture-group residency & on-demand GPU upload/unload (WAD 17 TextureLoadManager model).
    void set_texture_group_mode(bool explicit_mode) noexcept { texture_explicit_mode_ = explicit_mode; }
    [[nodiscard]] bool texture_group_explicit_mode() const noexcept { return texture_explicit_mode_; }
    [[nodiscard]] bool texture_group_exists(std::string_view name) const noexcept;
    [[nodiscard]] std::int32_t find_texture_group_index(std::string_view name) const noexcept;
    [[nodiscard]] std::int32_t get_texture_group_status(std::string_view name) const noexcept;
    bool load_texture_group(std::string_view name, bool prefetch = true);
    bool unload_texture_group(std::string_view name);
    bool prefetch_texture_page(std::uint32_t sheet_id);
    bool prefetch_texture_group(std::string_view name);
    void flush_texture_page(std::uint32_t sheet_id);
    bool flush_texture_group(std::string_view name);
    [[nodiscard]] bool is_texture_page_ready(std::uint32_t sheet_id) const noexcept;
    [[nodiscard]] bool is_texture_group_ready(std::string_view name) const noexcept;
    [[nodiscard]] const std::vector<TextureGroupRuntime>& texture_groups() const noexcept { return texture_groups_; }

    // Residency telemetry
    [[nodiscard]] std::size_t uploaded_texture_count() const noexcept { return uploaded_texture_count_; }
    [[nodiscard]] std::size_t total_texture_uploads() const noexcept { return total_texture_uploads_; }
    [[nodiscard]] std::size_t resident_texture_bytes() const noexcept { return resident_texture_bytes_; }
    [[nodiscard]] std::size_t peak_resident_texture_bytes() const noexcept { return peak_resident_texture_bytes_; }

    // Frame, View, GUI & Application Surface lifecycle
    void begin_frame(int app_width, int app_height, int window_width, int window_height);
    void begin_room();
    void begin_display();
    void composite_application_surface();
    void begin_view(
        float view_x,
        float view_y,
        float view_w,
        float view_h,
        int port_x,
        int port_y,
        int port_w,
        int port_h,
        float angle_deg = 0.0f,
        std::int32_t target_surface_id = 0);
    void begin_view_matrices(
        const Mat4& view_mat,
        const Mat4& proj_mat,
        int port_x,
        int port_y,
        int port_w,
        int port_h,
        std::int32_t target_surface_id = 0);
    void apply_camera_matrices(const Mat4& view, const Mat4& projection);
    void begin_gui(float gui_w, float gui_h);
    void flush();
    void end_frame_and_present(int window_width, int window_height, bool keep_aspect = true);

    // Captures the current application surface FBO (or arbitrary surface) to a PNG file.
    Status save_app_surface_png(const std::filesystem::path& path) const;

    [[nodiscard]] PresentRect last_present_rect() const noexcept { return last_present_rect_; }
    [[nodiscard]] int app_surface_width() const noexcept { return app_w_; }
    [[nodiscard]] int app_surface_height() const noexcept { return app_h_; }
    static constexpr std::int32_t kMissingApplicationSurface = -17899859; // Native runner sentinel.
    [[nodiscard]] std::int32_t application_surface_id() const noexcept {
        return app_surface_.alive ? 0 : kMissingApplicationSurface;
    }

    // -----------------------------------------------------------------------
    // Surfaces (ID 0 = application_surface, ID >= 1 = user surfaces)
    // -----------------------------------------------------------------------
    std::int32_t surface_create(int width, int height);
    void surface_free(std::int32_t id);
    [[nodiscard]] bool surface_exists(std::int32_t id) const noexcept;
    bool surface_resize(std::int32_t id, int width, int height);
    [[nodiscard]] int surface_get_width(std::int32_t id) const noexcept;
    [[nodiscard]] int surface_get_height(std::int32_t id) const noexcept;
    bool surface_set_target(std::int32_t id);
    bool surface_reset_target();
    [[nodiscard]] std::int32_t surface_get_target() const noexcept { return current_target_surface_; }
    std::int32_t surface_get_texture(std::int32_t id);
    std::uint32_t surface_getpixel(std::int32_t id, int x, int y);
    std::uint32_t surface_getpixel_ext(std::int32_t id, int x, int y);
    std::uint32_t draw_getpixel_ext(int x, int y);
    void surface_copy(std::int32_t dst_id, float x, float y, std::int32_t src_id);
    void surface_copy_part(std::int32_t dst_id, float x, float y, std::int32_t src_id,
                           float xs, float ys, float ws, float hs);
    bool surface_save(std::int32_t id, const VirtualFileSystem& vfs, std::string_view filename);
    bool surface_save_part(std::int32_t id, const VirtualFileSystem& vfs, std::string_view filename,
                           int x, int y, int w, int h);
    bool screen_save(const VirtualFileSystem& vfs, std::string_view filename);
    bool screen_save_part(const VirtualFileSystem& vfs, std::string_view filename, int x, int y, int w, int h);
    bool read_surface_rgba(std::int32_t id, int x, int y, int w, int h, std::vector<std::uint8_t>& out_rgba);
    bool write_surface_rgba(std::int32_t id, int x, int y, int w, int h, const std::uint8_t* rgba);

    void set_application_surface_enable(bool enabled) noexcept { app_surface_enabled_ = enabled; }
    [[nodiscard]] bool application_surface_is_enabled() const noexcept { return app_surface_enabled_; }
    void set_application_surface_draw_enable(bool enabled) noexcept { app_surface_draw_enabled_ = enabled; }
    [[nodiscard]] bool application_surface_draw_is_enabled() const noexcept { return app_surface_draw_enabled_; }
    void set_surface_depth_disable(bool disable) noexcept { surface_depth_disable_ = disable; }
    [[nodiscard]] bool surface_depth_disable() const noexcept { return surface_depth_disable_; }

    // Surface drawing
    void draw_surface_general(
        std::int32_t id,
        float left, float top, float width, float height,
        float x, float y,
        float xscale, float yscale, float angle_deg,
        std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4,
        float alpha);
    void draw_surface_ext(std::int32_t id, float x, float y, float xscale, float yscale,
                          float angle_deg, std::uint32_t bgr, float alpha);
    void draw_surface_part_ext(std::int32_t id, float left, float top, float width, float height,
                               float x, float y, float xscale, float yscale, std::uint32_t bgr, float alpha);
    void draw_surface_stretched_ext(std::int32_t id, float x, float y, float w, float h,
                                    std::uint32_t bgr, float alpha);
    void draw_surface_tiled_ext(std::int32_t id, float x, float y, float xscale, float yscale,
                                std::uint32_t bgr, float alpha,
                                float view_x, float view_y, float view_w, float view_h);

    // -----------------------------------------------------------------------
    // Unified Texture Handles (sprite_get_texture / background_get_texture / surface_get_texture)
    // -----------------------------------------------------------------------
    std::int32_t get_sprite_texture(std::int32_t sprite_index, std::int32_t subimg);
    std::int32_t get_background_texture(std::int32_t bg_index);
    std::int32_t get_font_texture(std::int32_t font_index);
    [[nodiscard]] float texture_get_width(std::int32_t tex_id) const noexcept;
    [[nodiscard]] float texture_get_height(std::int32_t tex_id) const noexcept;
    [[nodiscard]] float texture_get_texel_width(std::int32_t tex_id) const noexcept;
    [[nodiscard]] float texture_get_texel_height(std::int32_t tex_id) const noexcept;
    void set_texture_interpolation(bool linear);
    [[nodiscard]] bool get_texture_interpolation() const noexcept { return tex_linear_; }
    void set_texture_repeat(bool repeat);
    [[nodiscard]] bool get_texture_repeat() const noexcept { return tex_repeat_; }
    void set_tex_filter_ext(int stage, bool linear);
    [[nodiscard]] bool get_tex_filter_ext(int stage) const noexcept;
    void set_tex_repeat_ext(int stage, bool repeat);
    [[nodiscard]] bool get_tex_repeat_ext(int stage) const noexcept;
    void texture_set_stage(std::int32_t stage, std::int32_t tex_id);
    [[nodiscard]] std::array<float, 4> get_texture_uvs(std::int32_t tex_id) const noexcept;

    // -----------------------------------------------------------------------
    // Shaders & Custom Vertex Buffers (Phase 5)
    // -----------------------------------------------------------------------
    [[nodiscard]] const ShaderManager& shaders() const noexcept { return shaders_; }
    [[nodiscard]] bool shader_is_compiled(std::int32_t shader_index) const noexcept;
    void shader_set(std::int32_t shader_index);
    void shader_reset();
    [[nodiscard]] std::int32_t shader_current() const noexcept { return active_shader_; }
    [[nodiscard]] std::string shader_get_name(std::int32_t shader_index) const;
    [[nodiscard]] std::int32_t shader_get_uniform(std::int32_t shader_index, std::string_view name) const;
    [[nodiscard]] std::int32_t shader_get_sampler_index(std::int32_t shader_index, std::string_view name) const;
    void shader_set_uniform_f(std::int32_t uniform_handle, const float* vals, std::size_t count);
    void shader_set_uniform_i(std::int32_t uniform_handle, const std::int32_t* vals, std::size_t count);
    void shader_set_uniform_matrix(std::int32_t uniform_handle);
    void shader_set_uniform_matrix_array(std::int32_t uniform_handle, const float* vals, std::size_t count);
    void shader_enable_corner_id(bool enable) noexcept { corner_id_enabled_ = enable; }
    [[nodiscard]] bool shader_corner_id_enabled() const noexcept { return corner_id_enabled_; }

    void submit_vertex_buffer(
        const VertexBufferManager& vbm,
        std::int32_t vb_id,
        int prim_type,
        std::int32_t tex_id,
        std::int32_t offset = 0,
        std::int32_t count = -1);
    void release_vertex_buffer(std::int32_t vb_id);

    // -----------------------------------------------------------------------
    // GPU State Stack, Extended GPU State & Matrix Stack (Phase 5)
    // -----------------------------------------------------------------------
    void clear_depth(float depth = 1.0f);
    void clear_stencil(int value);
    void set_stencil(const StencilState& state);
    [[nodiscard]] const StencilState& get_stencil() const noexcept { return gl_.stencil(); }
    void set_blend_enable(bool enable);
    [[nodiscard]] bool get_blend_enable() const noexcept { return blend_enabled_; }
    [[nodiscard]] std::array<int, 4> get_blend_mode_ext_sepalpha() const noexcept { return blend_ext_; }
    void set_cull_mode(int mode);
    [[nodiscard]] int get_cull_mode() const noexcept { return cull_mode_; }
    void set_zfunc(int gm_cmpfunc);
    [[nodiscard]] int get_zfunc() const noexcept { return zfunc_gm_; }
    [[nodiscard]] bool get_ztest_enable() const noexcept { return d3d_hidden_; }
    [[nodiscard]] bool get_zwrite_enable() const noexcept { return d3d_zwrite_; }
    [[nodiscard]] std::array<bool, 4> get_color_write_enable() const noexcept { return color_write_; }
    [[nodiscard]] bool get_fog_enable() const noexcept { return fog_enable_; }
    [[nodiscard]] std::uint32_t get_fog_color() const noexcept { return fog_bgr_; }
    [[nodiscard]] float get_fog_start() const noexcept { return fog_start_; }
    [[nodiscard]] float get_fog_end() const noexcept { return fog_end_; }

    void gpu_push_state();
    void gpu_pop_state();
    [[nodiscard]] GpuStateSnapshot gpu_get_state() const noexcept;
    void gpu_set_state(const GpuStateSnapshot& s);

    void matrix_stack_push(const Mat4& mat);
    void matrix_stack_pop();
    void matrix_stack_set(const Mat4& mat);
    [[nodiscard]] Mat4 matrix_stack_top() const noexcept;
    void matrix_stack_clear() noexcept { matrix_stack_.clear(); }
    [[nodiscard]] bool matrix_stack_is_empty() const noexcept { return matrix_stack_.empty(); }

    bool get_light_info(
        int ind, bool& out_enabled, bool& out_is_point,
        float& out_x, float& out_y, float& out_z, float& out_range,
        std::uint32_t& out_bgr) const noexcept;

    // Phase 6: Layer Filter & Effect Post-Processing (GL 3.3 Core / WebGL 2.0)
    bool begin_single_layer_fx();
    void apply_post_fx_on_current_target(const FxPostParams& fx, bool single_layer = false);

    // -----------------------------------------------------------------------
    // Draw & GPU State
    // -----------------------------------------------------------------------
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
    void set_blend_mode_ext(int gm_src, int gm_dst);
    void set_blend_mode_ext_sepalpha(int gm_src, int gm_dst, int gm_src_a, int gm_dst_a);
    [[nodiscard]] BlendMode get_blend_mode() const noexcept { return blend_mode_; }
    void set_alpha_test(bool enabled);
    [[nodiscard]] bool get_alpha_test() const noexcept { return alpha_test_enable_; }
    void set_alpha_test_ref(int ref_0_255);
    [[nodiscard]] int get_alpha_test_ref() const noexcept { return alpha_test_ref_; }
    void set_color_write_enable(bool r, bool g, bool b, bool a);
    void set_circle_precision(int prec) noexcept;
    [[nodiscard]] int get_circle_precision() const noexcept { return circle_precision_; }

    void clear_color(std::uint32_t bgr, float alpha = 1.0f);

    // -----------------------------------------------------------------------
    // High-Level GameMaker 2D Draw Operations
    // -----------------------------------------------------------------------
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

    void draw_sprite_general(
        std::int32_t sprite_index,
        std::int32_t subimg,
        float left, float top, float width, float height,
        float x, float y,
        float xscale, float yscale, float angle_deg,
        std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4,
        float alpha);

    void draw_sprite_pos(
        std::int32_t sprite_index,
        std::int32_t subimg,
        float x1, float y1, float x2, float y2,
        float x3, float y3, float x4, float y4,
        float alpha);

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
        float alpha = 1.0f,
        float xscale = 1.0f,
        float yscale = 1.0f,
        float angle_deg = 0.0f);

    void draw_background_part_ext(
        std::int32_t bg_index,
        float left, float top, float width, float height,
        float x, float y, float xscale, float yscale,
        std::uint32_t bgr, float alpha);

    void draw_background_general(
        std::int32_t bg_index,
        float left, float top, float width, float height,
        float x, float y, float xscale, float yscale, float angle_deg,
        std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4,
        float alpha);

    void draw_room_tile(const RoomTile& tile);
    void draw_tile_transformed(
        std::int32_t bg_index,
        int src_x, int src_y, int w, int h,
        float x, float y, float xscale, float yscale,
        bool mirror, bool flip, bool rotate90,
        std::uint32_t bgr, float alpha);
    void draw_sprite_nineslice(
        const SpriteAsset& spr,
        std::int32_t frame,
        float x, float y, float width, float height,
        float angle_deg, std::uint32_t bgr, float alpha, bool use_origin);
    void draw_swf_sprite(
        const SpriteAsset& spr,
        std::int32_t frame,
        float x, float y, float xscale, float yscale,
        float angle_deg, std::uint32_t bgr, float alpha);

    // Built-in procedural particle shape texture (0..13 = pt_shape_pixel..pt_shape_snow)
    void draw_particle_shape(
        int shape_id,
        float x, float y,
        float xscale, float yscale,
        float angle_deg,
        std::uint32_t bgr,
        float alpha);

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

    void draw_text_color(
        std::string_view text,
        float x, float y,
        float xscale, float yscale, float angle_deg,
        std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4,
        float alpha,
        float sep = -1.0f, float max_w = -1.0f);

    // Primitives
    void draw_rectangle(float x1, float y1, float x2, float y2, bool outline,
                        std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4, float alpha);
    void draw_roundrect(float x1, float y1, float x2, float y2, float rx, float ry, bool outline,
                        std::uint32_t c1, std::uint32_t c2, float alpha);
    void draw_circle(float cx, float cy, float radius, bool outline,
                     std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments = -1);
    void draw_ellipse(float x1, float y1, float x2, float y2, bool outline,
                      std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments = -1);
    void draw_line(float x1, float y1, float x2, float y2, float width,
                   std::uint32_t c1, std::uint32_t c2, float alpha);
    void draw_triangle(float x1, float y1, float x2, float y2, float x3, float y3, bool outline,
                       std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, float alpha);
    void draw_point(float x, float y, std::uint32_t bgr, float alpha);
    void draw_arrow(float x1, float y1, float x2, float y2, float size);
    void draw_healthbar(float x1, float y1, float x2, float y2, float amount,
                        std::uint32_t backcol, std::uint32_t mincol, std::uint32_t maxcol,
                        int direction, bool showback, bool showborder);

    // Immediate-mode vertex primitives (draw_primitive_* and d3d_primitive_*)
    void primitive_begin(int kind, std::int32_t tex_id = 0, bool is_3d = false);
    void primitive_vertex(float x, float y, float z,
                          float nx, float ny, float nz,
                          float u, float v,
                          std::uint32_t bgr, float alpha,
                          bool has_color = false, bool has_normal = false);
    void primitive_end();

    // -----------------------------------------------------------------------
    // Legacy 3D (d3d_*) & Matrices (matrix_*)
    // -----------------------------------------------------------------------
    bool d3d_start();
    bool d3d_end();
    [[nodiscard]] bool is_d3d_active() const noexcept { return d3d_mode_; }
    void d3d_set_hidden(bool enable);
    void d3d_set_perspective(bool enable);
    void d3d_set_culling(bool enable);
    void d3d_set_zwriteenable(bool enable);
    void d3d_set_shading(bool smooth);
    void d3d_set_depth(float depth) noexcept;
    [[nodiscard]] float d3d_get_depth() const noexcept { return d3d_depth_; }

    void d3d_set_fog(bool enable, std::uint32_t bgr, float start, float end);
    void d3d_set_lighting(bool enable);
    [[nodiscard]] bool d3d_get_lighting() const noexcept { return lighting_enable_; }
    void d3d_light_define_ambient(std::uint32_t bgr);
    [[nodiscard]] std::uint32_t d3d_light_get_ambient() const noexcept { return ambient_bgr_; }
    void d3d_light_define_direction(int ind, float dx, float dy, float dz, std::uint32_t bgr);
    void d3d_light_define_point(int ind, float x, float y, float z, float range, std::uint32_t bgr);
    void d3d_light_enable(int ind, bool enable);

    void d3d_set_projection(float xfrom, float yfrom, float zfrom,
                            float xto, float yto, float zto,
                            float xup, float yup, float zup);
    void d3d_set_projection_ext(float xfrom, float yfrom, float zfrom,
                                float xto, float yto, float zto,
                                float xup, float yup, float zup,
                                float angle_deg, float aspect, float znear, float zfar);
    void d3d_set_projection_ortho(float x, float y, float w, float h, float angle_deg);
    void d3d_set_projection_perspective(float x, float y, float w, float h, float angle_deg);

    // World transform & stack
    void d3d_transform_set_identity();
    void d3d_transform_set_translation(float xt, float yt, float zt);
    void d3d_transform_set_scaling(float xs, float ys, float zs);
    void d3d_transform_set_rotation_x(float angle_deg);
    void d3d_transform_set_rotation_y(float angle_deg);
    void d3d_transform_set_rotation_z(float angle_deg);
    void d3d_transform_set_rotation_axis(float xa, float ya, float za, float angle_deg);
    void d3d_transform_add_translation(float xt, float yt, float zt);
    void d3d_transform_add_scaling(float xs, float ys, float zs);
    void d3d_transform_add_rotation_x(float angle_deg);
    void d3d_transform_add_rotation_y(float angle_deg);
    void d3d_transform_add_rotation_z(float angle_deg);
    void d3d_transform_add_rotation_axis(float xa, float ya, float za, float angle_deg);
    bool d3d_transform_stack_clear();
    [[nodiscard]] bool d3d_transform_stack_empty() const noexcept { return transform_stack_.empty(); }
    bool d3d_transform_stack_push();
    bool d3d_transform_stack_pop();
    bool d3d_transform_stack_top();
    bool d3d_transform_stack_discard();
    Vec3 d3d_transform_vertex(float x, float y, float z) const noexcept;

    // Matrix get/set (0=view, 1=projection, 2=world)
    [[nodiscard]] Mat4 matrix_get(int type) const noexcept;
    void matrix_set(int type, const Mat4& mat);

    // Immediate 3D shapes & models
    void d3d_draw_block(float x1, float y1, float z1, float x2, float y2, float z2,
                        std::int32_t tex_id, float hrep, float vrep);
    void d3d_draw_cylinder(float x1, float y1, float z1, float x2, float y2, float z2,
                           std::int32_t tex_id, float hrep, float vrep, bool closed, int steps);
    void d3d_draw_cone(float x1, float y1, float z1, float x2, float y2, float z2,
                       std::int32_t tex_id, float hrep, float vrep, bool closed, int steps);
    void d3d_draw_ellipsoid(float x1, float y1, float z1, float x2, float y2, float z2,
                            std::int32_t tex_id, float hrep, float vrep, int steps);
    void d3d_draw_wall(float x1, float y1, float z1, float x2, float y2, float z2,
                       std::int32_t tex_id, float hrep, float vrep);
    void d3d_draw_floor(float x1, float y1, float z1, float x2, float y2, float z2,
                        std::int32_t tex_id, float hrep, float vrep);
    void d3d_model_draw(const D3DModel& model, float x, float y, float z, std::int32_t tex_id);

    // Pure-CPU text measurement (works without an active GL context in headless mode!)
    static void measure_text_cpu(
        const GameData& data,
        std::int32_t font_idx,
        std::string_view text,
        float& out_w,
        float& out_h,
        float sep = -1.0f,
        float max_w = -1.0f,
        const AssetManager* assets = nullptr);

    [[nodiscard]] std::size_t frame_draw_calls() const noexcept { return frame_draw_calls_; }
    [[nodiscard]] GLStateCache& gl_state() noexcept { return gl_; }

private:
    struct GpuSurface {
        std::int32_t id = -1;
        std::uint32_t fbo = 0;
        std::uint32_t color_tex = 0;
        std::uint32_t depth_rbo = 0;
        int width = 0;
        int height = 0;
        bool has_depth = true;
        bool alive = false;
    };

    struct SurfaceStackEntry {
        std::int32_t target_id = 0;
        int vp_x = 0, vp_y = 0, vp_w = 0, vp_h = 0;
        bool scissor_en = false;
        int sc_x = 0, sc_y = 0, sc_w = 0, sc_h = 0;
        Mat4 view_mat{};
        Mat4 proj_mat{};
        bool proj_is_ortho = true;
        float va_x = 0, va_y = 0, va_w = 0, va_h = 0, va_a = 0;
        bool in_gui = false;
    };

    struct TextureHandleEntry {
        std::uint32_t gl_tex = 0;
        int width = 0;
        int height = 0;
        float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
        bool is_surface = false;
        std::int32_t surface_id = -1;
        std::int32_t sheet_id = -1;
    };

    struct LightState {
        bool enabled = false;
        bool is_point = false;
        float x = 0.0f, y = 0.0f, z = 0.0f;
        float range = 0.0f;
        float r = 1.0f, g = 1.0f, b = 1.0f;
    };

    Status create_shader_program();
    void init_particle_textures();
    void ensure_app_surface(int width, int height);
    void destroy_app_surface();
    void create_surface_gpu(GpuSurface& surf, int width, int height, bool with_depth);
    void read_surface_pixels(const GpuSurface& surface, int x, int y, int w, int h,
                             std::vector<std::uint8_t>& rgba);
    bool save_surface_region(const GpuSurface& surface, const VirtualFileSystem& vfs, std::string_view filename,
                             int x, int y, int w, int h);
    std::uint32_t read_pixel(const GpuSurface* surf, int x, int y);
    void destroy_surface_gpu(GpuSurface& surf);
    GpuSurface* find_surface(std::int32_t id) noexcept;
    const GpuSurface* find_surface(std::int32_t id) const noexcept;

    GpuTexture upload_rgba_texture(int width, int height, const std::uint8_t* rgba,
                                   std::int32_t filter, bool repeat = false);
    const GpuTexture* ensure_texture_loaded(std::uint32_t sheet_id);
    const GpuTexture* ensure_dynamic_image_loaded(std::int32_t dyn_id);
    bool upload_texture_sheet(std::uint32_t sheet_id);
    void delete_texture_sheet(std::uint32_t sheet_id);
    void refresh_group_status(std::int32_t group_idx) noexcept;
    bool resolve_tpag_or_dynamic(std::int32_t tpag_index,
                                 std::uint32_t& out_tex, int& out_tex_w, int& out_tex_h,
                                 float& out_u0, float& out_v0, float& out_u1, float& out_v1,
                                 float& out_tx, float& out_ty, float& out_tw, float& out_th,
                                 float& out_bw, float& out_bh);
    std::uint32_t resolve_texture_handle(std::int32_t tex_id) const noexcept;
    std::int32_t register_tpag_texture(std::int32_t tpag_index);

    void set_view_area(float x, float y, float w, float h, float angle_deg);
    void set_ortho_2d(float left, float right, float bottom, float top);
    void set_batch_state(std::uint32_t tex_handle, std::uint32_t prim_mode);
    void apply_current_sampler_params(std::uint32_t tex_handle, int stage = 0);
    [[nodiscard]] bool target_is_y_flipped() const noexcept { return current_target_surface_ >= 0; }
    [[nodiscard]] Mat4 effective_proj_mat() const noexcept;
    void bind_extra_texture_stages();
    void fill_gm_light_arrays(float* dirs32, float* pos32, float* cols32) const noexcept;
    void upload_default_shader_uniforms(const Mat4& eff_proj);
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
    void submit_d3d_vertices(D3DPrimKind kind, const std::vector<D3DVertex>& verts, std::int32_t tex_id);

    static std::uint32_t pack_bgr_alpha(std::uint32_t bgr, float alpha) noexcept;
    static std::vector<std::string> split_text_lines(
        const GameData& data,
        const FontAsset& font,
        bool builtin,
        std::string_view text,
        float max_w);

    const GameData* data_ = nullptr;
    const AssetManager* assets_ = nullptr;
    GLStateCache gl_{};
    bool initialized_ = false;

    // Unified 2D/3D shader program & uniforms
    std::uint32_t program_ = 0;
    std::int32_t u_world_loc_ = -1;
    std::int32_t u_view_loc_ = -1;
    std::int32_t u_proj_loc_ = -1;
    std::int32_t u_tex_loc_ = -1;
    std::int32_t u_alpha_test_enable_loc_ = -1;
    std::int32_t u_alpha_test_ref_loc_ = -1;
    std::int32_t u_fog_enable_loc_ = -1;
    std::int32_t u_fog_start_loc_ = -1;
    std::int32_t u_fog_end_loc_ = -1;
    std::int32_t u_fog_color_loc_ = -1;
    std::int32_t u_lighting_enable_loc_ = -1;
    std::int32_t u_flat_shading_loc_ = -1;
    std::int32_t u_ambient_color_loc_ = -1;
    std::int32_t u_light_pos_dir_loc_ = -1;
    std::int32_t u_light_col_type_loc_ = -1;

    std::uint32_t vao_ = 0;
    std::uint32_t vbo_ = 0;
    std::uint32_t white_tex_ = 0;

    // Surfaces (ID 0 = application_surface, ID >= 1 = user surfaces)
    GpuSurface app_surface_{};
    // Retains the completed window image, including Post Draw and GUI, for idle refreshes.
    GpuSurface display_surface_{};
    int app_w_ = 0;
    int app_h_ = 0;
    int requested_app_w_ = 0;
    int requested_app_h_ = 0;
    PresentRect last_present_rect_{};
    bool app_surface_enabled_ = true;
    bool app_surface_draw_enabled_ = true;
    bool surface_depth_disable_ = false;
    std::int32_t next_surface_id_ = 1;
    std::unordered_map<std::int32_t, GpuSurface> user_surfaces_;
    std::int32_t current_target_surface_ = -1;
    std::vector<SurfaceStackEntry> surface_stack_;

    // WAD TXTR sheets & DynamicImage GPU textures
    std::vector<GpuTexture> textures_;
    std::vector<bool> texture_decode_failed_;
    std::vector<std::int32_t> sheet_to_group_;
    std::vector<TextureGroupRuntime> texture_groups_;
    std::unordered_map<std::string, std::int32_t> group_name_to_idx_;
    std::unordered_map<std::int32_t, GpuTexture> dynamic_gpu_textures_;
    std::int32_t texture_filter_ = 0;
    bool tex_linear_ = false;
    bool tex_repeat_ = false;
    bool texture_explicit_mode_ = false;
    std::size_t uploaded_texture_count_ = 0;
    std::size_t total_texture_uploads_ = 0;
    std::size_t resident_texture_bytes_ = 0;
    std::size_t peak_resident_texture_bytes_ = 0;

    // Unified texture handles (1-based; 0 = white)
    std::vector<TextureHandleEntry> texture_handles_;
    std::unordered_map<std::int32_t, std::int32_t> tpag_to_tex_handle_;
    std::unordered_map<std::int32_t, std::int32_t> surface_to_tex_handle_;

    GpuTexture builtin_font_tex_{};
    std::array<GpuTexture, 14> particle_shape_tex_{};
    std::vector<std::unordered_map<std::uint16_t, std::size_t>> font_glyph_maps_;

    // Batch state
    static constexpr std::size_t kMaxBatchVertices = 16384u;
    std::vector<BatchVertex> vertices_;
    std::uint32_t current_batch_tex_ = 0;
    std::uint32_t current_prim_mode_ = 0;
    std::size_t frame_draw_calls_ = 0;

    // Immediate primitive builder
    bool prim_building_ = false;
    D3DPrimKind prim_kind_ = D3DPrimKind::TriangleList;
    std::int32_t prim_tex_id_ = 0;
    bool prim_is_3d_ = false;
    std::vector<D3DVertex> prim_verts_;

    // Matrices & view area
    Mat4 world_mat_ = Mat4::identity();
    Mat4 view_mat_ = Mat4::identity();
    Mat4 proj_mat_ = Mat4::identity();
    bool proj_is_ortho_ = true;
    std::vector<Mat4> transform_stack_;
    float cur_va_x_ = 0.0f, cur_va_y_ = 0.0f, cur_va_w_ = 640.0f, cur_va_h_ = 480.0f, cur_va_a_ = 0.0f;
    bool in_gui_ = false;

    // GML draw & D3D state
    std::uint32_t draw_color_ = 0xFFFFFFu;
    float draw_alpha_ = 1.0f;
    std::int32_t draw_font_ = -1;
    std::int32_t draw_halign_ = 0; // 0=left, 1=center, 2=right
    std::int32_t draw_valign_ = 0; // 0=top, 1=middle, 2=bottom
    BlendMode blend_mode_ = BlendMode::Normal;
    bool alpha_test_enable_ = false;
    int alpha_test_ref_ = 0;
    int circle_precision_ = 24;

    bool d3d_mode_ = false;
    bool d3d_hidden_ = false;
    bool d3d_perspective_ = false;
    bool d3d_culling_ = false;
    bool d3d_zwrite_ = true;
    bool d3d_smooth_shading_ = true;
    float d3d_depth_ = 0.0f;

    bool fog_enable_ = false;
    std::uint32_t fog_bgr_ = 0u;
    float fog_start_ = 0.0f;
    float fog_end_ = 0.0f;

    bool lighting_enable_ = false;
    std::uint32_t ambient_bgr_ = 0u;
    std::array<LightState, 8> lights_{};

    // Phase 5: Shaders, Multi-Stage Textures, Custom VBOs, GPU State Stack & Matrix Stack
    ShaderManager shaders_{};
    std::int32_t active_shader_ = -1;
    bool sdf_auto_shader_active_ = false;
    bool corner_id_enabled_ = false;
    std::array<std::int32_t, ShaderManager::kMaxTextureStages> stage_tex_handles_{};
    std::array<bool, ShaderManager::kMaxTextureStages> stage_filter_override_{};
    std::array<bool, ShaderManager::kMaxTextureStages> stage_filter_val_{};
    std::array<bool, ShaderManager::kMaxTextureStages> stage_repeat_override_{};
    std::array<bool, ShaderManager::kMaxTextureStages> stage_repeat_val_{};

    bool blend_enabled_ = true;
    std::array<int, 4> blend_ext_{5, 6, 5, 6}; // bm_src_alpha, bm_inv_src_alpha
    int cull_mode_ = 0;
    int zfunc_gm_ = 4; // cmpfunc_lessequal
    std::array<bool, 4> color_write_{true, true, true, true};
    std::vector<GpuStateSnapshot> gpu_state_stack_;
    std::vector<Mat4> matrix_stack_;

    std::uint32_t custom_vao_ = 0;
    std::uint32_t custom_dyn_vbo_ = 0;
    std::unordered_map<std::int32_t, std::uint32_t> frozen_vbos_;

    // Phase 6: Post-process FX shader & scratch FBO
    std::int32_t fx_layer_surface_ = -1;
    std::array<int, 4> fx_saved_blend_{};
    GpuSurface fx_scratch_surf_{};
    std::uint32_t fx_program_ = 0;
    std::uint32_t fx_vao_ = 0;
    std::array<std::uint32_t, 4> fx_samplers_{};
    void draw_filter_shader(const FxPostParams& fx, const CompiledShader& shader, const GpuSurface& source, bool single_layer);
    void draw_builtin_filter(const FxPostParams& fx, const GpuSurface& source, bool single_layer);
    bool ensure_fx_program();
};

} // namespace gms
