#pragma once

#include "vm/rvalue.h"
#include "vm/yy_object.h"
#include "wad/game_data.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gms {

class AssetManager;
class ParticleManager;
class Renderer2D;
class SequenceManager;

// GM layerelementtype_* constants
enum class LayerElementType : std::int32_t {
    Undefined = 0,
    Background = 1,
    Instance = 2,
    OldTilemap = 3,
    Sprite = 4,
    Tilemap = 5,
    ParticleSystem = 6,
    Tile = 7,
    Sequence = 8,
    Text = 9,
};

// GM tile data bitmasks
inline constexpr std::uint32_t kTileIndexMask  = 0x0007FFFFu;
inline constexpr std::uint32_t kTileMirrorMask = 0x10000000u; // (1 << 28)
inline constexpr std::uint32_t kTileFlipMask   = 0x20000000u; // (1 << 29)
inline constexpr std::uint32_t kTileRotateMask = 0x40000000u; // (1 << 30)
inline constexpr std::uint32_t kTileFlagsMask  = 0x70000000u;

struct RuntimeLayerElement {
    std::int32_t id = -1;
    std::int32_t layer_id = -1;
    LayerElementType type = LayerElementType::Undefined;
    bool alive = true;
    std::string name;

    // Background element
    std::int32_t bg_sprite = -1;
    bool bg_visible = true;
    bool bg_foreground = false;
    bool bg_htiled = false;
    bool bg_vtiled = false;
    bool bg_stretch = false;
    std::uint32_t bg_blend = 0xFFFFFFu;
    float bg_alpha = 1.0f;
    float bg_xscale = 1.0f;
    float bg_yscale = 1.0f;
    double bg_index = 0.0;
    double bg_speed = 0.0;
    std::uint32_t bg_speed_type = 0;

    // Sprite element (Asset layer)
    std::int32_t spr_index = -1;
    double spr_x = 0.0;
    double spr_y = 0.0;
    double spr_xscale = 1.0;
    double spr_yscale = 1.0;
    double spr_angle = 0.0;
    std::uint32_t spr_blend = 0xFFFFFFu;
    float spr_alpha = 1.0f;
    double spr_frame = 0.0;
    double spr_speed = 1.0; // Multiplier on the sprite asset's playback rate.

    // Tilemap element
    std::int32_t tm_tileset = -1;
    double tm_x = 0.0;
    double tm_y = 0.0;
    std::uint32_t tm_width = 0;
    std::uint32_t tm_height = 0;
    std::vector<std::uint32_t> tm_tiles;
    std::uint32_t tm_mask = 0xFFFFFFFFu;
    double tm_frame = 0.0;
    double tm_anim_time_us = 0.0;

    // Asset-layer individual Tile element
    std::int32_t tile_bg = -1;
    double tile_x = 0.0;
    double tile_y = 0.0;
    std::int32_t tile_src_x = 0;
    std::int32_t tile_src_y = 0;
    std::int32_t tile_w = 0;
    std::int32_t tile_h = 0;
    float tile_xscale = 1.0f;
    float tile_yscale = 1.0f;
    std::uint32_t tile_blend = 0xFFFFFFu;
    float tile_alpha = 1.0f;
    bool tile_visible = true;

    // Instance element
    std::int32_t instance_id = -1;

    // ParticleSystem element
    std::int32_t part_sys_id = -1;

    // Sequence element
    std::int32_t seq_inst_id = -1;

    // Text element
    LayerTextAsset text_item{};
};

struct RuntimeLayer {
    bool managed = false;
    std::int32_t id = -1;
    std::string name;
    double depth = 0.0;
    double x = 0.0;
    double y = 0.0;
    double hspeed = 0.0;
    double vspeed = 0.0;
    bool visible = true;
    bool alive = true;
    std::int32_t shader_id = -1;
    RValue begin_script = RValue::make_real(-1.0);
    RValue end_script = RValue::make_real(-1.0);
    RValue fx_struct = RValue::make_real(-1.0);
    bool fx_enabled = false;
    bool is_effect_layer = false;
    std::string initial_fx_type;
    std::vector<LayerEffectProperty> initial_fx_props;
    std::vector<std::int32_t> element_ids;
};

// Full mutable GMS2 Room Layer & Tilemap Engine (layer_*, layer_background_*,
// layer_sprite_*, layer_tilemap_*, layer_tile_*, tilemap_*).
class LayerManager {
public:
    void clear_all();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;

    void load_from_room(const GameData& data, std::int32_t room_index);
    bool bind_instance(InstanceObject& inst, bool placed);
    void update_instance_depth(InstanceObject& inst, double depth);
    const std::vector<std::int32_t>& draw_order() const noexcept { return layer_order_; }

    void step(const GameData& data, const AssetManager& assets, double dt_seconds, double target_fps);

    // Layer CRUD & queries
    std::int32_t layer_create(double depth, std::string_view name = {});
    bool layer_destroy(std::int32_t layer_id);
    [[nodiscard]] bool layer_exists(std::int32_t layer_id) const noexcept;
    [[nodiscard]] bool layer_exists_by_name(std::string_view name) const noexcept;
    [[nodiscard]] std::int32_t layer_get_id(std::string_view name) const noexcept;
    [[nodiscard]] std::int32_t layer_get_id_at_depth(double depth) const noexcept;
    [[nodiscard]] std::int32_t resolve_layer_arg(const RValue& arg) const noexcept;
    [[nodiscard]] RuntimeLayer* get_layer_mut(std::int32_t layer_id) noexcept;
    [[nodiscard]] const RuntimeLayer* get_layer(std::int32_t layer_id) const noexcept;
    [[nodiscard]] std::vector<std::int32_t> layer_get_all() const;
    [[nodiscard]] std::vector<std::int32_t> layer_get_all_elements(std::int32_t layer_id) const;
    [[nodiscard]] const std::unordered_map<std::int32_t, RuntimeLayer>& layers() const noexcept { return layers_; }

    // Element CRUD & queries
    [[nodiscard]] RuntimeLayerElement* get_element_mut(std::int32_t el_id) noexcept;
    [[nodiscard]] const RuntimeLayerElement* get_element(std::int32_t el_id) const noexcept;
    [[nodiscard]] std::int32_t element_get_layer(std::int32_t el_id) const noexcept;
    [[nodiscard]] LayerElementType element_get_type(std::int32_t el_id) const noexcept;
    [[nodiscard]] std::int32_t find_first_element_of_type(std::int32_t layer_id, LayerElementType type) const noexcept;
    [[nodiscard]] std::int32_t find_element_by_name(std::int32_t layer_id, std::string_view name) const noexcept;
    bool element_destroy(std::int32_t el_id);
    bool element_move(std::int32_t el_id, std::int32_t new_layer_id);

    // Typed element creators
    std::int32_t create_background_element(std::int32_t layer_id, std::int32_t sprite_id);
    std::int32_t create_sprite_element(std::int32_t layer_id, double x, double y, std::int32_t sprite_id);
    std::int32_t create_tilemap_element(std::int32_t layer_id, std::int32_t tileset_id, std::uint32_t w, std::uint32_t h);
    std::int32_t create_tile_element(std::int32_t layer_id, std::int32_t bg_id, double x, double y,
                                     std::int32_t src_x, std::int32_t src_y, std::int32_t w, std::int32_t h);
    std::int32_t add_instance_to_layer(std::int32_t layer_id, std::int32_t instance_id);
    void remove_instance_from_layers(std::int32_t instance_id);
    [[nodiscard]] bool layer_has_instance(std::int32_t layer_id, std::int32_t instance_id) const noexcept;
    [[nodiscard]] std::int32_t get_instance_layer(std::int32_t instance_id) const noexcept;
    std::int32_t attach_particle_system(std::int32_t layer_id, std::int32_t part_sys_id);
    void detach_particle_system(std::int32_t part_sys_id);
    [[nodiscard]] std::int32_t get_particle_system_layer(std::int32_t part_sys_id) const noexcept;
    std::int32_t create_sequence_element(std::int32_t layer_id, std::int32_t seq_inst_id, std::string_view name = {});
    std::int32_t create_text_element(std::int32_t layer_id, const LayerTextAsset& text);

    // Tilemap cell helpers
    [[nodiscard]] std::uint32_t tilemap_get(std::int32_t el_id, int cell_x, int cell_y) const noexcept;
    bool tilemap_set(std::int32_t el_id, std::uint32_t tile_data, int cell_x, int cell_y) noexcept;
    [[nodiscard]] std::uint32_t tilemap_get_at_pixel(const GameData& data, std::int32_t el_id, double px, double py) const noexcept;
    bool tilemap_set_at_pixel(const GameData& data, std::int32_t el_id, std::uint32_t tile_data, double px, double py) noexcept;
    [[nodiscard]] int tilemap_get_cell_x_at_pixel(const GameData& data, std::int32_t el_id, double px) const noexcept;
    [[nodiscard]] int tilemap_get_cell_y_at_pixel(const GameData& data, std::int32_t el_id, double py) const noexcept;
    void tilemap_clear(std::int32_t el_id, std::uint32_t tile_data) noexcept;

    [[nodiscard]] std::uint32_t tilemap_global_mask() const noexcept { return global_tile_mask_; }
    void set_tilemap_global_mask(std::uint32_t mask) noexcept { global_tile_mask_ = mask; }

    // Force draw depth state
    void set_force_draw_depth(bool force, double depth) noexcept {
        force_draw_depth_ = force;
        forced_depth_ = std::clamp(static_cast<float>(depth), -16000.0f, 16000.0f);
    }
    [[nodiscard]] bool is_draw_depth_forced() const noexcept { return force_draw_depth_; }
    [[nodiscard]] double forced_depth() const noexcept { return forced_depth_; }

    // Rendering
    void render_element(
        const RuntimeLayer& layer, const RuntimeLayerElement& element,
        const GameData& data,
        Renderer2D& renderer,
        ParticleManager& particles,
        float vx, float vy, float vw, float vh,
        const SequenceManager* sequences = nullptr) const;
    void render_tilemap_element(
        const RuntimeLayerElement& el,
        const GameData& data,
        Renderer2D& renderer,
        double base_x, double base_y,
        float vx, float vy, float vw, float vh) const;
    void draw_single_tile(
        const GameData& data,
        Renderer2D& renderer,
        std::int32_t tileset_id,
        std::uint32_t tile_data,
        double x, double y,
        double anim_frame = 0.0) const;

private:
    std::int32_t alloc_element_id() noexcept { return next_element_id_++; }
    std::int32_t alloc_layer_id() noexcept { return next_layer_id_++; }
    void resolve_tileset_tile_size(const GameData& data, std::int32_t tileset_id, int& out_tw, int& out_th) const noexcept;

    std::unordered_map<std::int32_t, RuntimeLayer> layers_;
    std::vector<std::int32_t> layer_order_;
    std::unordered_map<std::int32_t, RuntimeLayerElement> elements_;
    std::unordered_map<std::int32_t, std::int32_t> instance_to_element_;
    std::unordered_map<std::int32_t, std::int32_t> partsys_to_element_;

    std::int32_t next_layer_id_ = 10000;
    std::int32_t next_element_id_ = 100000;
    std::uint32_t global_tile_mask_ = 0xFFFFFFFFu;
    bool force_draw_depth_ = false;
    double forced_depth_ = 0.0;
    std::unordered_set<std::int32_t> placed_instances_;
};

} // namespace gms
