#include "runtime/layer_manager.h"

#include "gfx/renderer_2d.h"
#include "runtime/asset_manager.h"
#include "runtime/particle_system.h"
#include "runtime/sequence_manager.h"

#include <algorithm>
#include <cmath>

namespace gms {

void LayerManager::clear_all() {
    layers_.clear();
    layer_order_.clear();
    elements_.clear();
    instance_to_element_.clear();
    partsys_to_element_.clear();
    next_layer_id_ = 10000;
    next_element_id_ = 100000;
    global_tile_mask_ = 0xFFFFFFFFu;
    force_draw_depth_ = false;
    forced_depth_ = 0.0;
    placed_instances_.clear();
}

void LayerManager::gather_gc_roots(GcHeap::GcRoots& roots) const {
    for (const auto& [id, layer] : layers_) {
        if (!layer.alive) continue;
        roots.values.push_back(&layer.begin_script);
        roots.values.push_back(&layer.end_script);
        roots.values.push_back(&layer.fx_struct);
    }
}

void LayerManager::load_from_room(const GameData& data, std::int32_t room_index) {
    clear_all();
    if (room_index < 0 || static_cast<std::size_t>(room_index) >= data.rooms.size()) return;
    const RoomAsset& room = data.rooms[static_cast<std::size_t>(room_index)];

    for (const RoomLayer& src : room.layers) {
        const std::int32_t lid = static_cast<std::int32_t>(src.id);
        if (lid >= next_layer_id_) next_layer_id_ = lid + 1;

        RuntimeLayer rl{};
        rl.id = lid;
        rl.name = src.name;
        rl.depth = static_cast<double>(src.depth);
        rl.x = static_cast<double>(src.x_offset);
        rl.y = static_cast<double>(src.y_offset);
        rl.hspeed = static_cast<double>(src.h_speed);
        rl.vspeed = static_cast<double>(src.v_speed);
        rl.visible = src.visible;
        rl.alive = true;
        rl.is_effect_layer = (src.type == RoomLayerType::Effect);
        rl.fx_enabled = src.effect_enabled;
        rl.initial_fx_type = src.effect_type;
        rl.initial_fx_props = src.effect_props;

        layers_.emplace(lid, std::move(rl));
        layer_order_.push_back(lid);

        switch (src.type) {
            case RoomLayerType::Background: {
                const std::int32_t eid = alloc_element_id();
                RuntimeLayerElement el{};
                el.id = eid;
                el.layer_id = lid;
                el.type = LayerElementType::Background;
                el.name = src.name;
                el.bg_sprite = src.bg_sprite_index;
                el.bg_visible = src.bg_visible;
                el.bg_foreground = src.bg_foreground;
                el.bg_htiled = src.bg_h_tiled;
                el.bg_vtiled = src.bg_v_tiled;
                el.bg_stretch = src.bg_stretch;
                el.bg_blend = src.bg_color & 0x00FFFFFFu;
                el.bg_alpha = static_cast<float>((src.bg_color >> 24u) & 0xFFu) / 255.0f;
                el.bg_index = static_cast<double>(src.bg_first_frame);
                el.bg_speed = static_cast<double>(src.bg_anim_speed);
                el.bg_speed_type = src.bg_anim_speed_type;
                elements_.emplace(eid, std::move(el));
                layers_[lid].element_ids.push_back(eid);
                break;
            }
            case RoomLayerType::Instance: {
                for (std::int32_t iid : src.instance_ids) {
                    placed_instances_.insert(iid);
                    (void)add_instance_to_layer(lid, iid);
                }
                break;
            }
            case RoomLayerType::Asset: {
                for (const RoomTile& rt : src.asset_tiles) {
                    const std::int32_t eid = alloc_element_id();
                    RuntimeLayerElement el{};
                    el.id = eid;
                    el.layer_id = lid;
                    el.type = LayerElementType::Tile;
                    el.tile_bg = rt.asset_id;
                    el.tile_x = rt.x;
                    el.tile_y = rt.y;
                    el.tile_src_x = rt.src_x;
                    el.tile_src_y = rt.src_y;
                    el.tile_w = rt.width;
                    el.tile_h = rt.height;
                    el.tile_xscale = rt.scale_x;
                    el.tile_yscale = rt.scale_y;
                    el.tile_blend = rt.color & 0x00FFFFFFu;
                    el.tile_alpha = static_cast<float>((rt.color >> 24u) & 0xFFu) / 255.0f;
                    el.tile_visible = true;
                    elements_.emplace(eid, std::move(el));
                    layers_[lid].element_ids.push_back(eid);
                }
                for (const LayerSpriteAsset& ls : src.asset_sprites) {
                    const std::int32_t eid = alloc_element_id();
                    RuntimeLayerElement el{};
                    el.id = eid;
                    el.layer_id = lid;
                    el.type = LayerElementType::Sprite;
                    el.name = ls.name;
                    el.spr_index = ls.sprite_index;
                    el.spr_x = static_cast<double>(ls.x);
                    el.spr_y = static_cast<double>(ls.y);
                    el.spr_xscale = static_cast<double>(ls.scale_x);
                    el.spr_yscale = static_cast<double>(ls.scale_y);
                    el.spr_angle = static_cast<double>(ls.rotation);
                    el.spr_blend = ls.color & 0x00FFFFFFu;
                    el.spr_alpha = static_cast<float>((ls.color >> 24u) & 0xFFu) / 255.0f;
                    el.spr_frame = static_cast<double>(ls.frame_index);
                    el.spr_speed = static_cast<double>(ls.anim_speed);
                    elements_.emplace(eid, std::move(el));
                    layers_[lid].element_ids.push_back(eid);
                }
                for (const LayerTextAsset& lt : src.asset_texts) {
                    (void)create_text_element(lid, lt);
                }
                break;
            }
            case RoomLayerType::Tile: {
                const std::int32_t eid = alloc_element_id();
                RuntimeLayerElement el{};
                el.id = eid;
                el.layer_id = lid;
                el.type = LayerElementType::Tilemap;
                el.name = src.name;
                el.tm_tileset = src.tile_background_id;
                el.tm_x = 0.0;
                el.tm_y = 0.0;
                el.tm_width = src.tile_map_width;
                el.tm_height = src.tile_map_height;
                el.tm_tiles = src.tile_data;
                const std::size_t expected = static_cast<std::size_t>(el.tm_width) * static_cast<std::size_t>(el.tm_height);
                if (el.tm_tiles.size() < expected) {
                    el.tm_tiles.resize(expected, 0u);
                }
                elements_.emplace(eid, std::move(el));
                layers_[lid].element_ids.push_back(eid);
                break;
            }
            default:
                break;
        }
    }
}

bool LayerManager::bind_instance(InstanceObject& inst, bool placed) {
    if (placed) {
        inst.layer_id = get_instance_layer(inst.instance_id);
        if (inst.layer_id < 0 && placed_instances_.contains(inst.instance_id)) return false;
    }
    if (const auto* layer = get_layer(inst.layer_id)) {
        inst.depth = layer->depth;
        add_instance_to_layer(inst.layer_id, inst.instance_id);
    } else {
        update_instance_depth(inst, inst.depth);
    }
    return true;
}

void LayerManager::update_instance_depth(InstanceObject& inst, double depth) {
    if (const auto* current = get_layer(inst.layer_id); current && current->depth == depth) return;
    std::int32_t dest = -1;
    for (auto id : layer_order_) {
        const auto& layer = layers_.at(id);
        if (layer.managed && layer.depth == depth) {
            dest = id;
            break;
        }
    }
    if (dest < 0) {
        dest = layer_create(depth);
        layers_.at(dest).managed = true;
    }
    add_instance_to_layer(dest, inst.instance_id);
    inst.layer_id = dest;
}

void LayerManager::step(const GameData& data, const AssetManager& assets, double dt_seconds, double target_fps) {
    const double fps = (target_fps > 0.0) ? target_fps : 60.0;
    for (auto& [lid, layer] : layers_) {
        if (!layer.alive) continue;
        layer.x += layer.hspeed;
        layer.y += layer.vspeed;
    }
    for (auto& [eid, el] : elements_) {
        if (!el.alive) continue;
        if (el.type == LayerElementType::Background && el.bg_sprite >= 0 && el.bg_speed != 0.0) {
            if (const SpriteAsset* spr = assets.get_sprite_asset(el.bg_sprite)) {
                const std::size_t fc = spr->swf.has_value() ? spr->swf->frames.size() : spr->frame_tpag_indices.size();
                if (fc > 0u) {
                    double delta = el.bg_speed;
                    if (el.bg_speed_type == 0u) delta /= fps;
                    el.bg_index = std::fmod(el.bg_index + delta, static_cast<double>(fc));
                    if (el.bg_index < 0.0) el.bg_index += static_cast<double>(fc);
                }
            }
        } else if (el.type == LayerElementType::Sprite && el.spr_index >= 0 && el.spr_speed != 0.0) {
            if (const SpriteAsset* spr = assets.get_sprite_asset(el.spr_index)) {
                const std::size_t fc = spr->frame_count();
                if (fc > 0u) {
                    double delta = el.spr_speed * spr->playback_speed;
                    if (spr->playback_speed_type == 0u) delta /= fps;
                    el.spr_frame = std::fmod(el.spr_frame + delta, static_cast<double>(fc));
                    if (el.spr_frame < 0.0) el.spr_frame += static_cast<double>(fc);
                }
            }
        } else if (el.type == LayerElementType::Tilemap && el.tm_tileset >= 0 &&
                   static_cast<std::size_t>(el.tm_tileset) < data.backgrounds.size()) {
            const BackgroundAsset& bg = data.backgrounds[static_cast<std::size_t>(el.tm_tileset)];
            if (bg.frames_per_tile > 1u && bg.frame_length > 0) {
                el.tm_anim_time_us += dt_seconds * 1'000'000.0;
                const double frame_len = static_cast<double>(bg.frame_length);
                while (el.tm_anim_time_us >= frame_len) {
                    el.tm_anim_time_us -= frame_len;
                    el.tm_frame += 1.0;
                    if (el.tm_frame >= static_cast<double>(bg.frames_per_tile)) {
                        el.tm_frame = 0.0;
                    }
                }
            }
        }
    }
}

std::int32_t LayerManager::layer_create(double depth, std::string_view name) {
    const std::int32_t lid = alloc_layer_id();
    RuntimeLayer rl{};
    rl.id = lid;
    rl.name = name.empty() ? ("layer_" + std::to_string(lid)) : std::string(name);
    rl.depth = depth;
    rl.alive = true;
    rl.visible = true;
    layers_.emplace(lid, std::move(rl));
    layer_order_.push_back(lid);
    return lid;
}

bool LayerManager::layer_destroy(std::int32_t layer_id) {
    auto it = layers_.find(layer_id);
    if (it == layers_.end() || !it->second.alive) return false;
    const std::vector<std::int32_t> elems = it->second.element_ids;
    for (std::int32_t eid : elems) {
        element_destroy(eid);
    }
    it->second.alive = false;
    it->second.begin_script = RValue::make_real(-1.0);
    it->second.end_script = RValue::make_real(-1.0);
    it->second.element_ids.clear();
    layers_.erase(it);
    layer_order_.erase(std::remove(layer_order_.begin(), layer_order_.end(), layer_id), layer_order_.end());
    return true;
}

bool LayerManager::layer_exists(std::int32_t layer_id) const noexcept {
    return get_layer(layer_id) != nullptr;
}

bool LayerManager::layer_exists_by_name(std::string_view name) const noexcept {
    return layer_get_id(name) >= 0;
}

std::int32_t LayerManager::layer_get_id(std::string_view name) const noexcept {
    for (std::int32_t lid : layer_order_) {
        const auto it = layers_.find(lid);
        if (it != layers_.end() && it->second.alive && it->second.name == name) {
            return lid;
        }
    }
    return -1;
}

std::int32_t LayerManager::layer_get_id_at_depth(double depth) const noexcept {
    for (std::int32_t lid : layer_order_) {
        const auto it = layers_.find(lid);
        if (it != layers_.end() && it->second.alive && it->second.depth == depth) {
            return lid;
        }
    }
    return -1;
}

std::int32_t LayerManager::resolve_layer_arg(const RValue& arg) const noexcept {
    if (arg.is_string()) {
        return layer_get_id(arg.as_string_view());
    }
    if (arg.is_numeric() || arg.is_handle()) {
        const std::int32_t lid = arg.as_int32();
        return layer_exists(lid) ? lid : -1;
    }
    return -1;
}

RuntimeLayer* LayerManager::get_layer_mut(std::int32_t layer_id) noexcept {
    const auto it = layers_.find(layer_id);
    return (it != layers_.end() && it->second.alive) ? &it->second : nullptr;
}

const RuntimeLayer* LayerManager::get_layer(std::int32_t layer_id) const noexcept {
    const auto it = layers_.find(layer_id);
    return (it != layers_.end() && it->second.alive) ? &it->second : nullptr;
}

std::vector<std::int32_t> LayerManager::layer_get_all() const {
    std::vector<std::int32_t> out;
    out.reserve(layer_order_.size());
    for (std::int32_t lid : layer_order_) {
        if (const auto* layer = get_layer(lid); layer && !layer->managed) out.push_back(lid);
    }
    return out;
}

std::vector<std::int32_t> LayerManager::layer_get_all_elements(std::int32_t layer_id) const {
    const RuntimeLayer* rl = get_layer(layer_id);
    return (rl != nullptr) ? rl->element_ids : std::vector<std::int32_t>{};
}

RuntimeLayerElement* LayerManager::get_element_mut(std::int32_t el_id) noexcept {
    const auto it = elements_.find(el_id);
    return (it != elements_.end() && it->second.alive) ? &it->second : nullptr;
}

const RuntimeLayerElement* LayerManager::get_element(std::int32_t el_id) const noexcept {
    const auto it = elements_.find(el_id);
    return (it != elements_.end() && it->second.alive) ? &it->second : nullptr;
}

std::int32_t LayerManager::element_get_layer(std::int32_t el_id) const noexcept {
    const RuntimeLayerElement* el = get_element(el_id);
    return (el != nullptr) ? el->layer_id : -1;
}

LayerElementType LayerManager::element_get_type(std::int32_t el_id) const noexcept {
    const RuntimeLayerElement* el = get_element(el_id);
    return (el != nullptr) ? el->type : LayerElementType::Undefined;
}

std::int32_t LayerManager::find_first_element_of_type(std::int32_t layer_id, LayerElementType type) const noexcept {
    const RuntimeLayer* rl = get_layer(layer_id);
    if (rl == nullptr) return -1;
    for (std::int32_t eid : rl->element_ids) {
        const RuntimeLayerElement* el = get_element(eid);
        if (el != nullptr && el->type == type) return eid;
    }
    return -1;
}

std::int32_t LayerManager::find_element_by_name(std::int32_t layer_id, std::string_view name) const noexcept {
    const RuntimeLayer* rl = get_layer(layer_id);
    if (rl == nullptr) return -1;
    for (std::int32_t eid : rl->element_ids) {
        const RuntimeLayerElement* el = get_element(eid);
        if (el != nullptr && el->name == name) return eid;
    }
    return -1;
}

bool LayerManager::element_destroy(std::int32_t el_id) {
    auto it = elements_.find(el_id);
    if (it == elements_.end() || !it->second.alive) return false;
    const std::int32_t lid = it->second.layer_id;
    if (it->second.type == LayerElementType::Instance) {
        instance_to_element_.erase(it->second.instance_id);
    } else if (it->second.type == LayerElementType::ParticleSystem) {
        partsys_to_element_.erase(it->second.part_sys_id);
    }
    if (RuntimeLayer* rl = get_layer_mut(lid)) {
        rl->element_ids.erase(std::remove(rl->element_ids.begin(), rl->element_ids.end(), el_id), rl->element_ids.end());
    }
    it->second.alive = false;
    elements_.erase(it);
    return true;
}

bool LayerManager::element_move(std::int32_t el_id, std::int32_t new_layer_id) {
    RuntimeLayerElement* el = get_element_mut(el_id);
    RuntimeLayer* dst = get_layer_mut(new_layer_id);
    if (el == nullptr || dst == nullptr) return false;
    if (el->layer_id == new_layer_id) return true;
    if (RuntimeLayer* src = get_layer_mut(el->layer_id)) {
        std::erase(src->element_ids, el_id);
        if (src->managed && src->element_ids.empty()) layer_destroy(src->id);
    }
    el->layer_id = new_layer_id;
    dst->element_ids.push_back(el_id);
    return true;
}

std::int32_t LayerManager::create_background_element(std::int32_t layer_id, std::int32_t sprite_id) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::Background;
    el.bg_sprite = sprite_id;
    el.bg_visible = true;
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    return eid;
}

std::int32_t LayerManager::create_sprite_element(std::int32_t layer_id, double x, double y, std::int32_t sprite_id) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::Sprite;
    el.spr_index = sprite_id;
    el.spr_x = x;
    el.spr_y = y;
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    return eid;
}

std::int32_t LayerManager::create_tilemap_element(
    std::int32_t layer_id, std::int32_t tileset_id, std::uint32_t w, std::uint32_t h) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::Tilemap;
    el.tm_tileset = tileset_id;
    el.tm_width = w;
    el.tm_height = h;
    el.tm_tiles.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0u);
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    return eid;
}

std::int32_t LayerManager::create_tile_element(
    std::int32_t layer_id, std::int32_t bg_id, double x, double y,
    std::int32_t src_x, std::int32_t src_y, std::int32_t w, std::int32_t h) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::Tile;
    el.tile_bg = bg_id;
    el.tile_x = x;
    el.tile_y = y;
    el.tile_src_x = src_x;
    el.tile_src_y = src_y;
    el.tile_w = w;
    el.tile_h = h;
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    return eid;
}

std::int32_t LayerManager::add_instance_to_layer(std::int32_t layer_id, std::int32_t instance_id) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    auto it = instance_to_element_.find(instance_id);
    if (it != instance_to_element_.end()) {
        element_move(it->second, layer_id);
        return it->second;
    }
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::Instance;
    el.instance_id = instance_id;
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    instance_to_element_[instance_id] = eid;
    return eid;
}

void LayerManager::remove_instance_from_layers(std::int32_t instance_id) {
    auto it = instance_to_element_.find(instance_id);
    if (it != instance_to_element_.end()) {
        const auto lid = element_get_layer(it->second);
        element_destroy(it->second);
        const auto* layer = get_layer(lid);
        if (layer && layer->managed && layer->element_ids.empty()) layer_destroy(lid);
    }
}

bool LayerManager::layer_has_instance(std::int32_t layer_id, std::int32_t instance_id) const noexcept {
    auto it = instance_to_element_.find(instance_id);
    if (it == instance_to_element_.end()) return false;
    const RuntimeLayerElement* el = get_element(it->second);
    return el != nullptr && el->layer_id == layer_id;
}

std::int32_t LayerManager::get_instance_layer(std::int32_t instance_id) const noexcept {
    auto it = instance_to_element_.find(instance_id);
    if (it == instance_to_element_.end()) return -1;
    return element_get_layer(it->second);
}

std::int32_t LayerManager::attach_particle_system(std::int32_t layer_id, std::int32_t part_sys_id) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    auto it = partsys_to_element_.find(part_sys_id);
    if (it != partsys_to_element_.end()) {
        element_move(it->second, layer_id);
        return it->second;
    }
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::ParticleSystem;
    el.part_sys_id = part_sys_id;
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    partsys_to_element_[part_sys_id] = eid;
    return eid;
}

void LayerManager::detach_particle_system(std::int32_t part_sys_id) {
    auto it = partsys_to_element_.find(part_sys_id);
    if (it != partsys_to_element_.end()) {
        element_destroy(it->second);
    }
}

std::int32_t LayerManager::get_particle_system_layer(std::int32_t part_sys_id) const noexcept {
    auto it = partsys_to_element_.find(part_sys_id);
    if (it == partsys_to_element_.end()) return -1;
    return element_get_layer(it->second);
}

std::int32_t LayerManager::create_sequence_element(std::int32_t layer_id, std::int32_t seq_inst_id, std::string_view name) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::Sequence;
    el.name = std::string(name);
    el.seq_inst_id = seq_inst_id;
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    return eid;
}

std::int32_t LayerManager::create_text_element(std::int32_t layer_id, const LayerTextAsset& text) {
    RuntimeLayer* rl = get_layer_mut(layer_id);
    if (rl == nullptr) return -1;
    const std::int32_t eid = alloc_element_id();
    RuntimeLayerElement el{};
    el.id = eid;
    el.layer_id = layer_id;
    el.type = LayerElementType::Text;
    el.name = text.name;
    el.text_item = text;
    elements_.emplace(eid, std::move(el));
    rl->element_ids.push_back(eid);
    return eid;
}

// ---------------------------------------------------------------------------
// Tilemap Cell Operations
// ---------------------------------------------------------------------------

void LayerManager::resolve_tileset_tile_size(
    const GameData& data, std::int32_t tileset_id, int& out_tw, int& out_th) const noexcept {
    out_tw = 0;
    out_th = 0;
    if (tileset_id >= 0 && static_cast<std::size_t>(tileset_id) < data.backgrounds.size()) {
        const BackgroundAsset& bg = data.backgrounds[static_cast<std::size_t>(tileset_id)];
        out_tw = static_cast<int>(bg.tile_width);
        out_th = static_cast<int>(bg.tile_height);
    }
}

std::uint32_t LayerManager::tilemap_get(std::int32_t el_id, int cell_x, int cell_y) const noexcept {
    const RuntimeLayerElement* el = get_element(el_id);
    if (el == nullptr || el->type != LayerElementType::Tilemap) return 0u;
    if (cell_x < 0 || cell_y < 0 ||
        static_cast<std::uint32_t>(cell_x) >= el->tm_width ||
        static_cast<std::uint32_t>(cell_y) >= el->tm_height) {
        return 0u;
    }
    const std::size_t idx = static_cast<std::size_t>(cell_y) * el->tm_width + static_cast<std::size_t>(cell_x);
    return (idx < el->tm_tiles.size()) ? el->tm_tiles[idx] : 0u;
}

bool LayerManager::tilemap_set(std::int32_t el_id, std::uint32_t tile_data, int cell_x, int cell_y) noexcept {
    RuntimeLayerElement* el = get_element_mut(el_id);
    if (el == nullptr || el->type != LayerElementType::Tilemap) return false;
    if (cell_x < 0 || cell_y < 0 ||
        static_cast<std::uint32_t>(cell_x) >= el->tm_width ||
        static_cast<std::uint32_t>(cell_y) >= el->tm_height) {
        return false;
    }
    const std::size_t idx = static_cast<std::size_t>(cell_y) * el->tm_width + static_cast<std::size_t>(cell_x);
    if (idx >= el->tm_tiles.size()) return false;
    el->tm_tiles[idx] = tile_data;
    return true;
}

int LayerManager::tilemap_get_cell_x_at_pixel(const GameData& data, std::int32_t el_id, double px) const noexcept {
    const RuntimeLayerElement* el = get_element(el_id);
    if (el == nullptr || el->type != LayerElementType::Tilemap) return -1;
    int tw = 0, th = 0;
    resolve_tileset_tile_size(data, el->tm_tileset, tw, th);
    if (tw <= 0) return -1;
    const RuntimeLayer* rl = get_layer(el->layer_id);
    const double base_x = el->tm_x + (rl ? rl->x : 0.0);
    const int cx = static_cast<int>(std::floor((px - base_x) / static_cast<double>(tw)));
    return (cx >= 0 && static_cast<std::uint32_t>(cx) < el->tm_width) ? cx : -1;
}

int LayerManager::tilemap_get_cell_y_at_pixel(const GameData& data, std::int32_t el_id, double py) const noexcept {
    const RuntimeLayerElement* el = get_element(el_id);
    if (el == nullptr || el->type != LayerElementType::Tilemap) return -1;
    int tw = 0, th = 0;
    resolve_tileset_tile_size(data, el->tm_tileset, tw, th);
    if (th <= 0) return -1;
    const RuntimeLayer* rl = get_layer(el->layer_id);
    const double base_y = el->tm_y + (rl ? rl->y : 0.0);
    const int cy = static_cast<int>(std::floor((py - base_y) / static_cast<double>(th)));
    return (cy >= 0 && static_cast<std::uint32_t>(cy) < el->tm_height) ? cy : -1;
}

std::uint32_t LayerManager::tilemap_get_at_pixel(const GameData& data, std::int32_t el_id, double px, double py) const noexcept {
    const int cx = tilemap_get_cell_x_at_pixel(data, el_id, px);
    const int cy = tilemap_get_cell_y_at_pixel(data, el_id, py);
    return (cx >= 0 && cy >= 0) ? tilemap_get(el_id, cx, cy) : 0u;
}

bool LayerManager::tilemap_set_at_pixel(
    const GameData& data, std::int32_t el_id, std::uint32_t tile_data, double px, double py) noexcept {
    const int cx = tilemap_get_cell_x_at_pixel(data, el_id, px);
    const int cy = tilemap_get_cell_y_at_pixel(data, el_id, py);
    return (cx >= 0 && cy >= 0) ? tilemap_set(el_id, tile_data, cx, cy) : false;
}

void LayerManager::tilemap_clear(std::int32_t el_id, std::uint32_t tile_data) noexcept {
    RuntimeLayerElement* el = get_element_mut(el_id);
    if (el == nullptr || el->type != LayerElementType::Tilemap) return;
    std::fill(el->tm_tiles.begin(), el->tm_tiles.end(), tile_data);
}

// ---------------------------------------------------------------------------
// Layer & Tilemap Rendering
// ---------------------------------------------------------------------------

void LayerManager::draw_single_tile(
    const GameData& data,
    Renderer2D& renderer,
    std::int32_t tileset_id,
    std::uint32_t tile_data,
    double x, double y,
    double anim_frame) const {
    if (tileset_id < 0 || static_cast<std::size_t>(tileset_id) >= data.backgrounds.size()) return;
    const BackgroundAsset& bg = data.backgrounds[static_cast<std::size_t>(tileset_id)];
    if (bg.tile_width == 0u || bg.tile_height == 0u || bg.tile_columns == 0u) return;

    std::uint32_t tile_id = tile_data & kTileIndexMask;
    if (tile_id == 0u) return;

    if (bg.frames_per_tile > 1u && !bg.tile_ids.empty()) {
        const std::uint32_t fidx = static_cast<std::uint32_t>(std::max(0.0, std::floor(anim_frame))) % bg.frames_per_tile;
        const std::size_t lookup = static_cast<std::size_t>(tile_id) * bg.frames_per_tile + fidx;
        if (lookup < bg.tile_ids.size()) {
            tile_id = bg.tile_ids[lookup] & kTileIndexMask;
            if (tile_id == 0u) return;
        }
    }

    const std::uint32_t col = tile_id % bg.tile_columns;
    const std::uint32_t row = tile_id / bg.tile_columns;
    const int src_x = static_cast<int>(bg.border_x + col * (bg.tile_width + 2u * bg.border_x));
    const int src_y = static_cast<int>(bg.border_y + row * (bg.tile_height + 2u * bg.border_y));

    const bool mirror = (tile_data & kTileMirrorMask) != 0u;
    const bool flip = (tile_data & kTileFlipMask) != 0u;
    const bool rot90 = (tile_data & kTileRotateMask) != 0u;

    renderer.draw_tile_transformed(
        tileset_id,
        src_x, src_y,
        static_cast<int>(bg.tile_width), static_cast<int>(bg.tile_height),
        static_cast<float>(x), static_cast<float>(y),
        1.0f, 1.0f,
        mirror, flip, rot90,
        0xFFFFFFu, 1.0f);
}

void LayerManager::render_tilemap_element(
    const RuntimeLayerElement& el,
    const GameData& data,
    Renderer2D& renderer,
    double base_x, double base_y,
    float vx, float vy, float vw, float vh) const {
    if (el.tm_tileset < 0 || static_cast<std::size_t>(el.tm_tileset) >= data.backgrounds.size()) return;
    const BackgroundAsset& bg = data.backgrounds[static_cast<std::size_t>(el.tm_tileset)];
    if (bg.tile_width == 0u || bg.tile_height == 0u || bg.tile_columns == 0u ||
        el.tm_width == 0u || el.tm_height == 0u || vw <= 0.0f || vh <= 0.0f) {
        return;
    }

    const double tw = static_cast<double>(bg.tile_width);
    const double th = static_cast<double>(bg.tile_height);
    const double left = static_cast<double>(vx) - base_x;
    const double right = static_cast<double>(vx + vw) - base_x;
    const double top = static_cast<double>(vy) - base_y;
    const double bottom = static_cast<double>(vy + vh) - base_y;

    const std::int64_t map_w = static_cast<std::int64_t>(el.tm_width);
    const std::int64_t map_h = static_cast<std::int64_t>(el.tm_height);
    const std::int64_t min_tx = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(left / tw)), 0, map_w);
    const std::int64_t max_tx = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor((right + tw) / tw)), 0, map_w);
    const std::int64_t min_ty = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(top / th)), 0, map_h);
    const std::int64_t max_ty = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor((bottom + th) / th)), 0, map_h);
    if (min_tx >= max_tx || min_ty >= max_ty) return;

    const std::uint32_t eff_mask = el.tm_mask & global_tile_mask_;
    const std::uint32_t anim_f = (bg.frames_per_tile > 1u)
        ? (static_cast<std::uint32_t>(std::max(0.0, std::floor(el.tm_frame))) % bg.frames_per_tile)
        : 0u;

    for (std::uint32_t ty = static_cast<std::uint32_t>(min_ty); ty < static_cast<std::uint32_t>(max_ty); ++ty) {
        const std::size_t row_base = static_cast<std::size_t>(ty) * el.tm_width;
        if (row_base >= el.tm_tiles.size()) break;
        const float draw_y = static_cast<float>(base_y + static_cast<double>(ty) * th);
        for (std::uint32_t tx = static_cast<std::uint32_t>(min_tx); tx < static_cast<std::uint32_t>(max_tx); ++tx) {
            const std::size_t idx = row_base + tx;
            if (idx >= el.tm_tiles.size()) break;
            const std::uint32_t raw_td = el.tm_tiles[idx] & eff_mask;
            std::uint32_t tile_id = raw_td & kTileIndexMask;
            if (tile_id == 0u) continue;

            if (bg.frames_per_tile > 1u && !bg.tile_ids.empty()) {
                const std::size_t lookup = static_cast<std::size_t>(tile_id) * bg.frames_per_tile + anim_f;
                if (lookup < bg.tile_ids.size()) {
                    tile_id = bg.tile_ids[lookup] & kTileIndexMask;
                    if (tile_id == 0u) continue;
                }
            }

            const std::uint32_t col = tile_id % bg.tile_columns;
            const std::uint32_t row = tile_id / bg.tile_columns;
            const int src_x = static_cast<int>(bg.border_x + col * (bg.tile_width + 2u * bg.border_x));
            const int src_y = static_cast<int>(bg.border_y + row * (bg.tile_height + 2u * bg.border_y));

            renderer.draw_tile_transformed(
                el.tm_tileset,
                src_x, src_y,
                static_cast<int>(bg.tile_width), static_cast<int>(bg.tile_height),
                static_cast<float>(base_x + static_cast<double>(tx) * tw),
                draw_y,
                1.0f, 1.0f,
                (raw_td & kTileMirrorMask) != 0u,
                (raw_td & kTileFlipMask) != 0u,
                (raw_td & kTileRotateMask) != 0u,
                0xFFFFFFu, 1.0f);
        }
    }
}

void LayerManager::render_element(
    const RuntimeLayer& layer, const RuntimeLayerElement& el,
    const GameData& data,
    Renderer2D& renderer,
    ParticleManager& particles,
    float vx, float vy, float vw, float vh,
    const SequenceManager* sequences) const {
    if (!layer.alive || !layer.visible) return;

    switch (el.type) {
        case LayerElementType::Background: {
            if (!el.bg_visible) break;
            if (el.bg_sprite >= 0) {
                const std::int32_t frame = static_cast<std::int32_t>(std::floor(el.bg_index));
                if (el.bg_stretch) {
                    renderer.draw_sprite_stretched(
                        el.bg_sprite, frame, vx, vy, vw, vh, el.bg_blend, el.bg_alpha);
                } else if (el.bg_htiled || el.bg_vtiled) {
                    renderer.draw_sprite_tiled(
                        el.bg_sprite, frame,
                        static_cast<float>(layer.x), static_cast<float>(layer.y),
                        el.bg_xscale, el.bg_yscale,
                        el.bg_blend, el.bg_alpha, vx, vy, vw, vh);
                } else {
                    renderer.draw_sprite(
                        el.bg_sprite, frame,
                        static_cast<float>(layer.x), static_cast<float>(layer.y),
                        el.bg_xscale, el.bg_yscale, 0.0f, el.bg_blend, el.bg_alpha);
                }
            } else {
                renderer.draw_rectangle(
                    vx, vy, vx + vw, vy + vh, false,
                    el.bg_blend, el.bg_blend, el.bg_blend, el.bg_blend, el.bg_alpha);
            }
            break;
        }
        case LayerElementType::Sprite: {
            if (el.spr_index >= 0) {
                renderer.draw_sprite(
                    el.spr_index,
                    static_cast<std::int32_t>(std::floor(el.spr_frame)),
                    static_cast<float>(el.spr_x + layer.x),
                    static_cast<float>(el.spr_y + layer.y),
                    static_cast<float>(el.spr_xscale),
                    static_cast<float>(el.spr_yscale),
                    static_cast<float>(el.spr_angle),
                    el.spr_blend,
                    el.spr_alpha);
            }
            break;
        }
        case LayerElementType::Tilemap: {
            render_tilemap_element(el, data, renderer, el.tm_x + layer.x, el.tm_y + layer.y, vx, vy, vw, vh);
            break;
        }
        case LayerElementType::Tile: {
            if (!el.tile_visible || el.tile_bg < 0) break;
            RoomTile rt{};
            rt.asset_id = el.tile_bg;
            rt.x = el.tile_x + layer.x;
            rt.y = el.tile_y + layer.y;
            rt.src_x = el.tile_src_x;
            rt.src_y = el.tile_src_y;
            rt.width = el.tile_w;
            rt.height = el.tile_h;
            rt.scale_x = el.tile_xscale;
            rt.scale_y = el.tile_yscale;
            const std::uint32_t a_byte = static_cast<std::uint32_t>(std::lround(std::clamp(el.tile_alpha, 0.0f, 1.0f) * 255.0f)) & 0xFFu;
            rt.color = (el.tile_blend & 0x00FFFFFFu) | (a_byte << 24u);
            renderer.draw_room_tile(rt);
            break;
        }
        case LayerElementType::ParticleSystem: {
            if (el.part_sys_id >= 0) {
                particles.system_drawit(el.part_sys_id, renderer);
            }
            break;
        }
        case LayerElementType::Sequence: {
            if (sequences && el.seq_inst_id >= 0) {
                if (const RuntimeSequenceInstance* sinst = sequences->get_instance(el.seq_inst_id)) {
                    sequences->render_instance(*sinst, renderer, layer.x, layer.y);
                }
            }
            break;
        }
        case LayerElementType::Text: {
            if (!el.text_item.text.empty()) {
                const std::int32_t prev_font = renderer.get_font();
                const std::int32_t prev_h = renderer.get_halign();
                const std::int32_t prev_v = renderer.get_valign();
                if (el.text_item.font_index >= 0) {
                    renderer.set_font(el.text_item.font_index);
                }
                const std::int32_t halign = el.text_item.alignment & 0x03;
                const std::int32_t valign = (el.text_item.alignment >> 8) & 0x03;
                renderer.set_halign(halign <= 2 ? halign : 0);
                renderer.set_valign(valign <= 2 ? valign : 0);
                const std::uint32_t bgr = el.text_item.color & 0x00FFFFFFu;
                const float alpha = static_cast<float>((el.text_item.color >> 24u) & 0xFFu) / 255.0f;
                const float max_w = (el.text_item.wrap && el.text_item.frame_w > 0.0f) ? el.text_item.frame_w : -1.0f;
                renderer.draw_text(
                    el.text_item.text,
                    static_cast<float>(el.text_item.x) + static_cast<float>(layer.x),
                    static_cast<float>(el.text_item.y) + static_cast<float>(layer.y),
                    el.text_item.scale_x,
                    el.text_item.scale_y,
                    el.text_item.rotation,
                    bgr, alpha, -1.0f, max_w);
                renderer.set_font(prev_font);
                renderer.set_halign(prev_h);
                renderer.set_valign(prev_v);
            }
            break;
        }
        default:
            break;
    }
}

} // namespace gms
