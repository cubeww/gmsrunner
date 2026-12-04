#pragma once

#include "audio/audio_engine.h"
#include "core/result.h"
#include "ext/extension_registry.h"
#include "gfx/d3d_model.h"
#include "gfx/renderer.h"
#include "gfx/vertex_buffer.h"
#include "physics/physics_world.h"
#include "platform/net.h"
#include "platform/dialog.h"
#include "runtime/asset_manager.h"
#include "runtime/camera_manager.h"
#include "runtime/collision.h"
#include "runtime/ds_manager.h"
#include "runtime/file_ini_manager.h"
#include "runtime/fx_manager.h"
#include "runtime/input_state.h"
#include "runtime/layer_manager.h"
#include "runtime/motion_planning.h"
#include "runtime/particle_system.h"
#include "runtime/path_manager.h"
#include "runtime/sequence_manager.h"
#include "runtime/tag_manager.h"
#include "runtime/time_source_manager.h"
#include "runtime/timeline_manager.h"
#include "runtime/ui_layer_manager.h"
#include "vm/vm.h"
#include "wad/game_data.h"

#include <array>
#include <cstdint>
#include <functional>
#include <deque>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace gms {

class VirtualFileSystem;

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
    double angle = 0.0;
    std::int32_t follow_object = -1;
    std::int32_t surface_id = -1;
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
    double xscale = 1.0;
    double yscale = 1.0;
    std::uint32_t blend = 0xFFFFFFu;
};

struct RuntimeTile {
    std::int32_t id = 0;
    RoomTile tile{};
    bool visible = true;
    bool alive = true;
    float alpha = static_cast<float>(tile.color >> 24u) / 255.0f;
    void set_alpha(float value) noexcept;
};

struct SavedRoom {
    std::unique_ptr<PhysicsWorld> physics; // Live persistent rooms retain their Box2D simulation.
    std::string caption, code;
    std::int32_t width = 0, height = 0, speed = 0;
    bool persistent = false, show_color = false, view_enabled = false;
    std::uint32_t color = 0;
    std::array<ActiveView, 8> views{};
    std::array<ActiveBackground, 8> backgrounds{};
    std::vector<RuntimeTile> tiles;
    std::vector<InstanceHandle> instances;
};

struct HighscoreEntry {
    std::string name = "<nobody>";
    double score = 0.0;
};

struct LegacyGameDisplay {
    bool show_score = true, score_caption_set = false, show_lives = false, show_health = false;
    std::string score_caption, lives_caption, health_caption = "Health: ";
    std::int32_t cursor_subimage = 0;
    bool draw_automatic = true;
};

struct HostWindowBridge {
    std::function<DialogReply(const DialogRequest&)> show_dialog;
    std::function<std::unique_ptr<PendingDialog>(const DialogRequest&)> begin_dialog;
    std::function<void(const std::string&)> set_caption;
    std::function<void(int, int)> set_size;
    std::function<void(int, int)> set_position;
    std::function<void()> center;
    std::function<void(bool)> set_fullscreen;
    std::function<bool()> is_fullscreen;
    std::function<int()> get_width;
    std::function<int()> get_height;
    std::function<int()> get_x;
    std::function<int()> get_y;
    std::function<bool()> has_focus;
    std::function<void(bool)> set_cursor_visible;
    std::function<bool()> has_clipboard;
    std::function<std::string()> get_clipboard;
    std::function<void(const std::string&)> set_clipboard;
    std::function<void(int, float, float)> set_gamepad_vibration;
};

struct RuntimeConfig {
    bool headless = false;
    bool enable_audio_device = true;
    bool allow_native_extensions = false;
};

// Orchestrates VM execution, 2D/3D rendering, surfaces, audio, input, rooms, views,
// tiles, paths, timelines, precise collisions, motion planning, data structures, files/INI, and particles.
class GameRuntime {
public:
    GameRuntime() = default;
    ~GameRuntime();

    GameRuntime(const GameRuntime&) = delete;
    GameRuntime& operator=(const GameRuntime&) = delete;

    Status init(
        const GameData& data,
        Renderer* renderer,
        const RuntimeConfig& config = {},
        const VirtualFileSystem* vfs = nullptr);
    void shutdown();

    void set_window_bridge(HostWindowBridge bridge) { window_bridge_ = std::move(bridge); }
    Status start_game();
    Status save_game(std::string_view filename);
    Status queue_game_load(std::string_view filename, bool dnd_action = false);
    Status end_game() { return vm_.end_game(); }
    Status step_frame(double dt_seconds = 1.0 / 60.0, const std::function<void()>& draw = {});
    void render_frame(int window_width, int window_height);

    // Subsystem accessors
    [[nodiscard]] Vm& vm() noexcept { return vm_; }
    [[nodiscard]] const Vm& vm() const noexcept { return vm_; }
    [[nodiscard]] Renderer* renderer() noexcept { return renderer_; }
    [[nodiscard]] AudioEngine& audio() noexcept { return audio_; }
    [[nodiscard]] InputState& input() noexcept { return input_; }
    [[nodiscard]] const GameData& game_data() const noexcept { return *data_; }
    [[nodiscard]] const VirtualFileSystem* vfs() const noexcept { return vfs_; }
    [[nodiscard]] HostWindowBridge& window_bridge() noexcept { return window_bridge_; }

    [[nodiscard]] AssetManager& assets() noexcept { return assets_; }
    [[nodiscard]] const AssetManager& assets() const noexcept { return assets_; }
    [[nodiscard]] PathManager& paths() noexcept { return paths_; }
    [[nodiscard]] const PathManager& paths() const noexcept { return paths_; }
    [[nodiscard]] TimelineManager& timelines() noexcept { return timelines_; }
    [[nodiscard]] const TimelineManager& timelines() const noexcept { return timelines_; }
    [[nodiscard]] CollisionEngine& collision() noexcept { return collision_; }
    [[nodiscard]] const CollisionEngine& collision() const noexcept { return collision_; }
    [[nodiscard]] MotionPlanning& mp() noexcept { return mp_; }
    [[nodiscard]] DsManager& ds() noexcept { return ds_; }
    [[nodiscard]] FileIniManager& files() noexcept { return files_; }
    [[nodiscard]] ParticleManager& particles() noexcept { return particles_; }
    [[nodiscard]] D3DModelManager& d3d_models() noexcept { return d3d_models_; }
    [[nodiscard]] VertexBufferManager& vertex_buffers() noexcept { return vertex_buffers_; }
    [[nodiscard]] CameraManager& cameras() noexcept { return cameras_; }
    [[nodiscard]] LayerManager& layers() noexcept { return layers_; }
    Status broadcast_sequence_message(std::int32_t element_id, const RValue& message);
    [[nodiscard]] LayerManager& target_layers();
    void set_layer_target_room(std::int32_t id) noexcept { layer_target_room_ = id; }
    std::int32_t layer_target_room() const noexcept { return layer_target_room_; }
    void destroy_layer_contents(LayerManager& manager, std::int32_t lid, bool remove_layer);
    [[nodiscard]] TimeSourceManager& time_sources() noexcept { return time_sources_; }
    [[nodiscard]] TagManager& tags() noexcept { return tags_; }

    // Phase 6 Subsystems
    [[nodiscard]] PhysicsWorld& physics() noexcept { return physics_; }
    [[nodiscard]] const PhysicsWorld& physics() const noexcept { return physics_; }
    [[nodiscard]] SequenceManager& sequences() noexcept { return sequences_; }
    [[nodiscard]] const SequenceManager& sequences() const noexcept { return sequences_; }
    [[nodiscard]] FxManager& fx() noexcept { return fx_; }
    [[nodiscard]] UiLayerManager& ui_layers() noexcept { return ui_layers_; }
    [[nodiscard]] NetManager& net() noexcept { return net_; }
    [[nodiscard]] ExtensionRegistry& extensions() noexcept { return extensions_; }
    [[nodiscard]] bool is_headless() const noexcept { return config_.headless; }

    // Async event queueing (72 = Save/Load, 75 = System, etc.)
    void queue_async_event(std::int32_t ev_subtype, std::vector<std::pair<std::string, RValue>> entries);
    int queue_dialog(DialogRequest request);

    // Date timezone mode (0 = timezone_local, 1 = timezone_utc)
    [[nodiscard]] std::int32_t timezone_mode() const noexcept { return timezone_mode_; }
    void set_timezone_mode(std::int32_t tz) noexcept { timezone_mode_ = (tz == 1) ? 1 : 0; }

    // Room viewport overrides (room_set_viewport / room_get_viewport)
    void room_set_viewport(std::int32_t room_id, int vind, bool vis, double x, double y, double w, double h);
    bool room_get_viewport(std::int32_t room_id, int vind, bool& out_vis, double& out_x, double& out_y, double& out_w, double& out_h) const noexcept;
    void room_set_dimensions(std::int32_t room_id, double w, double h);
    void room_set_persistent_flag(std::int32_t room_id, bool persistent);

    // Save/load to memory buffer (game_save_buffer / game_load_buffer)
    std::vector<std::uint8_t> capture_save_bytes();
    Status queue_game_load_bytes(std::vector<std::uint8_t> bytes);

    [[nodiscard]] bool is_game_ended() const noexcept { return vm_.is_game_ended(); }
    [[nodiscard]] double target_fps() const noexcept {
        return (vm_.room_speed() > 0.0) ? vm_.room_speed() : 60.0;
    }

    // Room navigation & template modification helpers
    std::int32_t next_room_id() const;
    std::int32_t previous_room_id() const;
    void room_set_view_enabled(std::int32_t room_id, bool enabled);
    void room_set_view(std::int32_t room_id, int vind, const ActiveView& view);
    void room_set_background(std::int32_t room_id, int bind, const ActiveBackground& bg);
    void room_set_background_colour(std::int32_t room_id, std::uint32_t col, bool show);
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

    // Mutable legacy room tiles (tile_*)
    std::int32_t tile_add(std::int32_t bg, std::int32_t left, std::int32_t top,
                          std::int32_t w, std::int32_t h, double x, double y, double depth);
    bool tile_delete(std::int32_t id);
    bool tile_exists(std::int32_t id) const noexcept;
    RuntimeTile* get_tile_mut(std::int32_t id) noexcept;
    const RuntimeTile* get_tile(std::int32_t id) const noexcept;
    std::int32_t tile_layer_find(double depth, double x, double y) const noexcept;
    void tile_layer_delete(double depth);
    void tile_layer_delete_at(double depth, double x, double y);
    void tile_layer_hide(double depth);
    void tile_layer_show(double depth);
    void tile_layer_shift(double depth, double dx, double dy);
    void tile_layer_depth(double depth, double new_depth);
    std::vector<std::int32_t> tile_get_ids() const;
    std::vector<std::int32_t> tile_get_ids_at_depth(double depth) const;
    int tile_get_count() const noexcept;

    // Highscore table
    void highscore_clear();
    void highscore_add(std::string name, double score);
    [[nodiscard]] double highscore_value(int place_1_to_10) const noexcept;
    [[nodiscard]] std::string highscore_name(int place_1_to_10) const;

    void set_gui_size(double w, double h) noexcept {
        gui_w_ = w;
        gui_h_ = h;
        gui_size_custom_ = (w > 0.0 && h > 0.0);
    }
    double gui_width() const noexcept;
    double gui_height() const noexcept;

    const std::string& room_caption() const noexcept { return room_caption_; }
    void set_room_caption(std::string cap);

    // Headless-safe draw state mirror
    void set_draw_font(std::int32_t f);
    [[nodiscard]] std::int32_t get_draw_font() const noexcept { return draw_font_; }
    void set_draw_color(std::uint32_t bgr);
    [[nodiscard]] std::uint32_t get_draw_color() const noexcept { return draw_color_; }
    void set_draw_alpha(float a);
    [[nodiscard]] float get_draw_alpha() const noexcept { return draw_alpha_; }
    void set_draw_halign(std::int32_t h);
    void set_draw_valign(std::int32_t v);
    [[nodiscard]] std::int32_t get_draw_halign() const noexcept { return draw_halign_; }
    [[nodiscard]] std::int32_t get_draw_valign() const noexcept { return draw_valign_; }

    // Classic DnD `action_set_relative`, `action_part*`, & `cursor_sprite` state
    bool action_relative() const noexcept { return action_relative_; }
    void set_action_relative(bool r) noexcept { action_relative_ = r; }
    std::int32_t& dnd_part_syst() noexcept { return dnd_part_syst_; }
    std::array<std::int32_t, 16>& dnd_part_types() noexcept { return dnd_part_types_; }
    std::array<std::int32_t, 16>& dnd_part_emits() noexcept { return dnd_part_emits_; }
    void reset_dnd_particles() noexcept {
        dnd_part_syst_ = -1;
        dnd_part_types_.fill(-1);
        dnd_part_emits_.fill(-1);
    }
    std::int32_t cursor_sprite() const noexcept { return cursor_sprite_; }
    void set_cursor_sprite(std::int32_t s) noexcept { cursor_sprite_ = s; }
    LegacyGameDisplay& legacy_display() noexcept { return game_display_; }
    double last_dt_seconds() const noexcept { return last_dt_seconds_; }
    double start_time_seconds() const noexcept { return start_time_seconds_; }
    double current_time_ms() const noexcept;

    // RNG
    RunnerRandom& rng() noexcept { return rng_; }
    std::uint32_t rng_seed() const noexcept { return rng_seed_; }
    void set_rng_seed(std::uint32_t seed) noexcept {
        rng_seed_ = seed;
        rng_.seed(seed);
    }

    // Legacy collision wrappers forwarding to CollisionEngine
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
    InstanceObject* collision_rect(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore = nullptr, bool prec = true) const;
    InstanceObject* collision_circle(double cx, double cy, double rad, std::int32_t target, const InstanceObject* ignore = nullptr, bool prec = true) const;
    InstanceObject* collision_ellipse(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore = nullptr, bool prec = true) const;
    InstanceObject* collision_line(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore = nullptr, bool prec = true) const;
    void move_contact(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only);
    void move_outside(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only);

    // Draw helpers invoked by builtins & default draw loop
    void draw_instance_self(const InstanceObject& inst);

private:
    Status apply_game_load(std::span<const std::uint8_t> bytes);
    SavedRoom capture_room() const;
    void apply_room_state(SavedRoom room);
    std::optional<std::vector<std::uint8_t>> pending_game_load_;
    std::string legacy_load_name_;
    std::unordered_map<std::int32_t, SavedRoom> suspended_rooms_;
    LegacyGameDisplay game_display_;
    static const SpriteAsset* sprite_lookup_trampoline(void* ud, std::int32_t sprite_index);

    void load_room_layers(LayerManager& manager, std::int32_t room_index);
    void on_room_loaded(std::int32_t room_index);
    Status run_step_events();
    void update_views();
    void update_backgrounds();
    Status dispatch_mouse_events();
    Status dispatch_keyboard_events();
    Status dispatch_step_collisions();
    void render_room_pass(float vx, float vy, float vw, float vh);
    Status dispatch_async_events();
    void poll_dialogs();
    void invoke_optional_callback(const RValue& fn, YYObjectBase* self = nullptr);

    void register_runtime_builtin_vars();
    void register_builtins();

    const GameData* data_ = nullptr;
    const VirtualFileSystem* vfs_ = nullptr;
    Vm vm_{};
    Renderer* renderer_ = nullptr;
    AudioEngine audio_{};
    InputState input_{};
    HostWindowBridge window_bridge_{};
    RuntimeConfig config_{};

    // Phase 4 Subsystems
    AssetManager assets_{};
    PathManager paths_{};
    TimelineManager timelines_{};
    CollisionEngine collision_{};
    MotionPlanning mp_{};
    DsManager ds_{};
    FileIniManager files_{};
    ParticleManager particles_{};
    D3DModelManager d3d_models_{};

    // Phase 5 Subsystems
    VertexBufferManager vertex_buffers_{};
    CameraManager cameras_{};
    LayerManager layers_{};
    InstanceHandle layer_script_instance_;
    std::unordered_map<std::int32_t, LayerManager> inactive_layers_;
    std::int32_t layer_target_room_ = -1;
    TimeSourceManager time_sources_{};
    TagManager tags_{};
    std::int32_t timezone_mode_ = 0;

    // Phase 6 Subsystems
    PhysicsWorld physics_{};
    SequenceManager sequences_{};
    FxManager fx_{};
    UiLayerManager ui_layers_{};
    NetManager net_{};
    ExtensionRegistry extensions_{};

    struct PendingAsyncEvent {
        std::int32_t subtype = 75;
        std::vector<std::pair<std::string, RValue>> entries;
        std::int32_t owned_ds_map = -1;
        std::int32_t owned_buffer = -1;
    };
    std::vector<PendingAsyncEvent> pending_async_events_;
    std::deque<std::pair<int, DialogRequest>> dialog_queue_;
    std::unique_ptr<PendingDialog> active_dialog_;
    int next_dialog_id_ = 0;

    bool view_enabled_ = false;
    std::int32_t view_current_ = 0;
    std::array<ActiveView, 8> views_{};

    std::uint32_t bg_color_ = 0xC0C0C0u;
    bool bg_show_color_ = true;
    std::array<ActiveBackground, 8> backgrounds_{};

    // Mutable legacy tiles (tile_*)
    std::vector<RuntimeTile> room_tiles_;
    std::unordered_map<std::int32_t, std::size_t> tile_id_to_slot_;
    std::int32_t next_tile_id_ = 10000000;

    std::array<HighscoreEntry, 10> highscores_{};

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
    std::int32_t cursor_sprite_ = -1;
    std::int32_t transition_kind_ = 0;
    std::int32_t transition_steps_ = 80;
    std::int32_t event_data_ = -1;
    std::int32_t async_load_ = -1;

    double start_time_seconds_ = 0.0;
    double last_dt_seconds_ = 1.0 / 60.0;

    struct RoomOverride {
        bool has_view_enabled = false;
        bool view_enabled = false;
        std::array<bool, 8> has_view{};
        std::array<ActiveView, 8> views{};
        std::array<bool, 8> has_bg{};
        std::array<ActiveBackground, 8> bgs{};
        bool has_bg_color = false;
        std::uint32_t bg_color = 0;
        bool bg_show_color = true;
        bool has_dims = false;
        double width = 0.0;
        double height = 0.0;
        bool has_persistent = false;
        bool persistent = false;
    };
    std::unordered_map<std::int32_t, RoomOverride> room_overrides_;

    bool action_relative_ = false;
    std::int32_t dnd_part_syst_ = -1;
    std::array<std::int32_t, 16> dnd_part_types_{
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
    std::array<std::int32_t, 16> dnd_part_emits_{
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
    std::uint32_t rng_seed_ = 0x12345678u;
    RunnerRandom rng_{};
};

} // namespace gms
