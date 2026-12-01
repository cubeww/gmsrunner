#pragma once

#include "audio/audio_engine.h"
#include "core/result.h"
#include "gfx/renderer_2d.h"
#include "runtime/input_state.h"
#include "vm/vm.h"
#include "wad/game_data.h"

#include <array>
#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace gms {

struct ActiveView {
    bool visible = false;
    double view_x = 0.0;
    double view_y = 0.0;
    double view_w = 640.0;
    double view_h = 480.0;
    double port_x = 0.0;
    double port_y = 0.0;
    double port_w = 640.0;
    double port_h = 480.0;
    double hborder = 32.0;
    double vborder = 32.0;
    double hspeed = -1.0;
    double vspeed = -1.0;
    std::int32_t follow_object = -1;
};

struct ActiveBackground {
    bool visible = false;
    bool foreground = false;
    std::int32_t index = -1;
    double x = 0.0;
    double y = 0.0;
    bool tile_x = true;
    bool tile_y = true;
    double hspeed = 0.0;
    double vspeed = 0.0;
    bool stretch = false;
    double alpha = 1.0;
};

struct HostWindowBridge {
    std::function<void(const std::string&)> set_caption;
    std::function<void(int, int)> set_size;
    std::function<void(bool)> set_fullscreen;
    std::function<bool()> is_fullscreen;
    std::function<int()> get_width;
    std::function<int()> get_height;
};

struct RuntimeConfig {
    bool headless = false;
    bool enable_audio_device = true;
};

// Orchestrates VM execution, 2D rendering, audio, input, rooms, views, and collisions.
class GameRuntime {
public:
    GameRuntime() = default;
    ~GameRuntime();

    GameRuntime(const GameRuntime&) = delete;
    GameRuntime& operator=(const GameRuntime&) = delete;

    // Initializes VM, builtins, audio, and (if renderer != nullptr) 2D GPU resources.
    Status init(const GameData& data, Renderer2D* renderer, const RuntimeConfig& config = {});
    void shutdown();

    void set_window_bridge(HostWindowBridge bridge) { window_bridge_ = std::move(bridge); }
    Status start_game();
    Status end_game() { return vm_.end_game(); }
    Status step_frame(double dt_seconds = 1.0 / 60.0);
    void render_frame(int window_width, int window_height);

    // Accessors
    [[nodiscard]] Vm& vm() noexcept { return vm_; }
    [[nodiscard]] const Vm& vm() const noexcept { return vm_; }
    [[nodiscard]] Renderer2D* renderer() noexcept { return renderer_; }
    [[nodiscard]] AudioEngine& audio() noexcept { return audio_; }
    [[nodiscard]] InputState& input() noexcept { return input_; }
    [[nodiscard]] const GameData& game_data() const noexcept { return *data_; }
    [[nodiscard]] HostWindowBridge& window_bridge() noexcept { return window_bridge_; }

    [[nodiscard]] bool is_game_ended() const noexcept { return vm_.is_game_ended(); }
    [[nodiscard]] double target_fps() const noexcept {
        return (vm_.room_speed() > 0.0) ? vm_.room_speed() : 60.0;
    }

    // Room navigation helpers
    std::int32_t next_room_id() const;
    std::int32_t previous_room_id() const;
    void compute_app_surface_size(int& out_w, int& out_h) const noexcept;
    void update_room_mouse_coords(int window_w, int window_h);

    // Views, Backgrounds & GUI state
    bool view_enabled() const noexcept { return view_enabled_; }
    void set_view_enabled(bool e) noexcept { view_enabled_ = e; }
    std::int32_t view_current() const noexcept { return view_current_; }
    ActiveView& view(std::size_t idx) noexcept { return views_[idx & 7u]; }
    const ActiveView& view(std::size_t idx) const noexcept { return views_[idx & 7u]; }

    std::uint32_t background_color() const noexcept { return bg_color_; }
    void set_background_color(std::uint32_t bgr) noexcept { bg_color_ = bgr & 0x00FFFFFFu; }
    bool background_showcolor() const noexcept { return bg_show_color_; }
    void set_background_showcolor(bool s) noexcept { bg_show_color_ = s; }
    ActiveBackground& background(std::size_t idx) noexcept { return backgrounds_[idx & 7u]; }
    const ActiveBackground& background(std::size_t idx) const noexcept { return backgrounds_[idx & 7u]; }

    void set_gui_size(double w, double h) noexcept {
        gui_w_ = w;
        gui_h_ = h;
        gui_size_custom_ = (w > 0.0 && h > 0.0);
    }
    double gui_width() const noexcept;
    double gui_height() const noexcept;

    const std::string& room_caption() const noexcept { return room_caption_; }
    void set_room_caption(std::string cap);

    // Headless-safe draw state mirror (used when renderer_ == nullptr, e.g. string_width/height)
    void set_draw_font(std::int32_t f);
    [[nodiscard]] std::int32_t get_draw_font() const noexcept { return draw_font_; }
    void set_draw_color(std::uint32_t bgr);
    [[nodiscard]] std::uint32_t get_draw_color() const noexcept { return draw_color_; }
    void set_draw_alpha(float a);
    [[nodiscard]] float get_draw_alpha() const noexcept { return draw_alpha_; }
    void set_draw_halign(std::int32_t h);
    void set_draw_valign(std::int32_t v);

    // Classic DnD `action_set_relative` state
    bool action_relative() const noexcept { return action_relative_; }
    void set_action_relative(bool r) noexcept { action_relative_ = r; }

    // RNG
    std::mt19937& rng() noexcept { return rng_; }
    std::uint32_t rng_seed() const noexcept { return rng_seed_; }
    void set_rng_seed(std::uint32_t seed) noexcept {
        rng_seed_ = seed;
        rng_.seed(seed);
    }

    // Collision engine (AABB + rotated bbox, backed by Vm cached bounds)
    using BBox = InstanceBBox;

    BBox compute_bbox(const InstanceObject& inst, double at_x, double at_y) const;
    const BBox& get_bbox(const InstanceObject& inst) const;
    bool bboxes_overlap(const BBox& a, const BBox& b) const noexcept;
    bool point_in_bbox(double px, double py, const BBox& b) const noexcept;
    bool circle_overlaps_bbox(double cx, double cy, double r, const BBox& b) const noexcept;
    bool line_overlaps_bbox(double x1, double y1, double x2, double y2, const BBox& b) const noexcept;

    bool matches_object_filter(const InstanceObject& inst, std::int32_t obj_or_inst) const;
    InstanceObject* instance_place_at(const InstanceObject& self, double x, double y, std::int32_t target, bool solid_only = false) const;
    InstanceObject* instance_at_point(double x, double y, std::int32_t target, const InstanceObject* ignore = nullptr) const;
    InstanceObject* collision_rect(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore = nullptr) const;
    InstanceObject* collision_circle(double cx, double cy, double rad, std::int32_t target, const InstanceObject* ignore = nullptr) const;
    InstanceObject* collision_line(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore = nullptr) const;
    void move_contact(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only);
    void move_outside(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only);

    // Draw helpers invoked by builtins & default draw loop
    void draw_instance_self(const InstanceObject& inst);

private:
    void on_room_loaded(std::int32_t room_index);
    void update_views();
    void update_backgrounds();
    Status dispatch_mouse_events();
    Status dispatch_keyboard_events();
    Status dispatch_step_collisions();
    void render_room_pass(float vx, float vy, float vw, float vh);
    void render_gms2_layer(const RoomLayer& layer, float vx, float vy, float vw, float vh);

    void register_runtime_builtin_vars();
    static bool extra_builtin_read(void* ud, std::string_view name, YYObjectBase* target, std::int32_t idx, RValue& out);
    static bool extra_builtin_write(void* ud, std::string_view name, YYObjectBase* target, std::int32_t idx, const RValue& val);

    const GameData* data_ = nullptr;
    Vm vm_{};
    Renderer2D* renderer_ = nullptr;
    AudioEngine audio_{};
    InputState input_{};
    HostWindowBridge window_bridge_{};
    RuntimeConfig config_{};

    bool view_enabled_ = false;
    std::int32_t view_current_ = 0;
    std::array<ActiveView, 8> views_{};

    std::uint32_t bg_color_ = 0xC0C0C0u;
    bool bg_show_color_ = true;
    std::array<ActiveBackground, 8> backgrounds_{};

    double gui_w_ = 0.0;
    double gui_h_ = 0.0;
    bool gui_size_custom_ = false;
    std::string room_caption_;

    // Headless-safe draw state mirror
    std::int32_t draw_font_ = -1;
    std::uint32_t draw_color_ = 0xFFFFFFu;
    float draw_alpha_ = 1.0f;
    std::int32_t draw_halign_ = 0;
    std::int32_t draw_valign_ = 0;

    struct StaticDrawItem {
        double depth = 0.0;
        std::size_t order = 0;
        std::uint8_t kind = 0; // 0=layer, 1=tile
        const void* ptr = nullptr;
    };
    std::vector<StaticDrawItem> static_draw_items_;

    bool action_relative_ = false;
    std::uint32_t rng_seed_ = 0x12345678u;
    std::mt19937 rng_{0x12345678u};
};

} // namespace gms
