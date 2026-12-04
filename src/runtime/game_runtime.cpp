#include "runtime/game_runtime.h"

#include "core/log.h"
#include "platform/clock.h"
#include "platform/vfs.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <utility>

namespace gms {

namespace {

constexpr std::int32_t kEvStep = 3;
constexpr std::int32_t kEvKeyboard = 5;
constexpr std::int32_t kEvMouse = 6;
constexpr std::int32_t kEvOther = 7;
constexpr std::int32_t kEvDraw = 8;
constexpr std::int32_t kEvKeyPress = 9;
constexpr std::int32_t kEvKeyRelease = 10;

constexpr std::int32_t kEvStepNormal = 0;
constexpr std::int32_t kEvStepBegin = 1;
constexpr std::int32_t kEvStepEnd = 2;

constexpr std::int32_t kEvOtherOutsideRoom = 0;
constexpr std::int32_t kEvOtherIntersectBoundary = 1;
constexpr std::int32_t kEvOtherAnimEnd = 7;
constexpr std::int32_t kEvOtherPathEnd = 8;

constexpr std::int32_t kEvDrawNormal = 0;
constexpr std::int32_t kEvDrawGui = 64;
constexpr std::int32_t kEvDrawBegin = 72;
constexpr std::int32_t kEvDrawEnd = 73;
constexpr std::int32_t kEvDrawGuiBegin = 74;
constexpr std::int32_t kEvDrawGuiEnd = 75;
constexpr std::int32_t kEvDrawPre = 76;
constexpr std::int32_t kEvDrawPost = 77;

constexpr std::int32_t kVkNoKey = 0;
constexpr std::int32_t kVkAnyKey = 1;

double follow_view_axis(double position, double size, double target, double border,
                        double speed, double room_size) {
    const double pixel = std::floor(static_cast<float>(target));
    double destination = position;
    if (border * 2.0 >= size) {
        destination = pixel - size * 0.5;
    } else if (pixel - border < position) {
        destination = pixel - border;
    } else if (pixel + border > position + size) {
        destination = pixel + border - size;
    }
    // Apply the far edge last, including when the view is larger than the room.
    destination = std::min(std::max(destination, 0.0), room_size - size);
    if (speed < 0.0) return destination;
    return position + std::clamp(destination - position, -speed, speed);
}

std::tm current_local_tm() {
    const std::time_t now = std::time(nullptr);
    std::tm out{};
#if defined(_WIN32)
    localtime_s(&out, &now);
#else
    localtime_r(&now, &out);
#endif
    return out;
}

} // namespace

GameRuntime::~GameRuntime() {
    shutdown();
}

const SpriteAsset* GameRuntime::sprite_lookup_trampoline(void* ud, std::int32_t sprite_index) {
    auto* rt = static_cast<GameRuntime*>(ud);
    return (rt != nullptr) ? rt->assets_.get_sprite_asset(sprite_index) : nullptr;
}

Status GameRuntime::init(
    const GameData& data,
    Renderer* renderer,
    const RuntimeConfig& config,
    const VirtualFileSystem* vfs) {
    if (const Status s = vm_.init(data); !s) {
        return s;
    }
    shutdown();
    data_ = &data;
    vfs_ = vfs;
    renderer_ = renderer;
    config_ = config;
    const bool native_wad16 = data.profile.wad_version == 16 && !data.profile.is_gms2;
    rng_seed_ = native_wad16 ? 0u : 0x12345678u;
    rng_.configure(native_wad16, rng_seed_);
    start_time_seconds_ = clock_now_seconds();
    last_dt_seconds_ = 1.0 / 60.0;
    input_.clear_all();
    highscore_clear();

    // Initialize Phase 4 subsystems
    assets_.init(data,
        [this](std::int32_t image_id) {
            if (renderer_ != nullptr) renderer_->release_dynamic_image(image_id);
        },
        [this](std::int32_t sprite_id) {
            for (const auto& inst : vm_.instances()) {
                if (inst->mask_index == sprite_id ||
                    (inst->mask_index < 0 && inst->sprite_index == sprite_id)) {
                    inst->mark_bbox_dirty();
                }
            }
        });
    paths_.init(data);
    timelines_.init(data);
    collision_.init(&vm_, &assets_);
    mp_.init(&vm_, &collision_, &paths_);
    ds_.clear_all();
    files_.init(vfs_);
    particles_.clear_all();
    d3d_models_.clear_all();

    // Initialize Phase 5 subsystems
    vertex_buffers_.clear_all();
    vertex_buffers_.set_on_buffer_deleted([this](std::int32_t vb_id) {
        if (renderer_ != nullptr) renderer_->release_vertex_buffer(vb_id);
    });
    cameras_.clear_all();
    layers_.clear_all();
    time_sources_.clear_all();
    tags_.init(data);
    pending_async_events_.clear();
    timezone_mode_ = 0;

    // Initialize Phase 6 subsystems
    physics_.init(data);
    sequences_.init(data, vm_);
    fx_.init(data);
    ui_layers_.clear_all();
    net_.init();

    vm_.set_user_data(this);
    vm_.set_sprite_lookup_hook(&GameRuntime::sprite_lookup_trampoline);
    vm_.set_extra_builtin_hooks(nullptr, nullptr);
    vm_.set_room_loaded_callback([this](std::int32_t room_idx) { on_room_loaded(room_idx); });
    vm_.set_instance_lifecycle_callbacks(
        [this](InstanceObject& inst) {
            if (physics_.has_world()) physics_.build_object_body(inst);
        },
        [this](std::int32_t inst_id) {
            physics_.destroy_instance_body(inst_id);
        });
    if (data.profile.is_gms2) {
        vm_.set_instance_layer_callbacks(
            [this](InstanceObject& inst, bool placed) { return layers_.bind_instance(inst, placed); },
            [this](InstanceObject& inst, double depth) { layers_.update_instance_depth(inst, depth); },
            [this](std::int32_t id) { layers_.remove_instance_from_layers(id); });
    } else {
        vm_.set_persistent_room_callbacks(
            [this](std::int32_t id, std::vector<InstanceHandle> residents) {
                SavedRoom room = capture_room();
                if (physics_.has_world()) {
                    // Persistent instances travel on to the next room; its residents stay in this world.
                    for (const auto& survivor : vm_.instances()) physics_.destroy_instance_body(survivor->instance_id);
                    room.physics = std::make_unique<PhysicsWorld>();
                    physics_.swap_room_state(*room.physics);
                }
                room.instances = std::move(residents);
                suspended_rooms_.insert_or_assign(id, std::move(room));
            },
            [this](std::int32_t id) {
                auto room = suspended_rooms_.extract(id);
                if (room.empty()) return false;
                apply_room_state(std::move(room.mapped()));
                return true;
            });
    }
    vm_.set_gc_roots_callback([this](GcHeap::GcRoots& roots) {
        ds_.gather_gc_roots(roots);
        timelines_.gather_gc_roots(roots);
        cameras_.gather_gc_roots(roots);
        layers_.gather_gc_roots(roots);
        if (layer_script_instance_) roots.objects.push_back(layer_script_instance_.get());
        for (const auto& [id, manager] : inactive_layers_) manager.gather_gc_roots(roots);
        time_sources_.gather_gc_roots(roots);
        sequences_.gather_gc_roots(roots);
        ui_layers_.gather_gc_roots(roots);
        for (const auto& ev : pending_async_events_) {
            for (const auto& [k, v] : ev.entries) roots.values.push_back(&v);
        }
        for (const auto& [id, room] : suspended_rooms_) {
            for (const auto& inst : room.instances) roots.objects.push_back(inst.get());
        }
    });

    register_runtime_builtin_vars();
    register_builtins();
    extensions_.init(data, *this, config.allow_native_extensions);
    ui_layers_.load_from_wad(data, vm_);

    if (const Status s = audio_.init(data, !config.headless && config.enable_audio_device, vfs_); !s) {
        log_warn("runtime", s.error().message);
    }

    if (renderer_ != nullptr && !config.headless) {
        if (!renderer_->is_initialized()) {
            if (const Status s = renderer_->init(data); !s) {
                return s;
            }
        }
        renderer_->set_asset_manager(&assets_);
    }

    return Status::ok_result();
}

void GameRuntime::shutdown() {
    active_dialog_.reset();
    dialog_queue_.clear();
    next_dialog_id_ = 0;
    vm_.set_gc_roots_callback({});
    vm_.set_persistent_room_callbacks({}, {});
    vm_.set_instance_layer_callbacks({}, {}, {});
    vm_.set_instance_lifecycle_callbacks({}, {});
    vm_.set_extension_fallback({});
    extensions_.shutdown();
    net_.shutdown();
    ui_layers_.clear_all();
    fx_.clear_all();
    sequences_.clear_all();
    physics_.clear_all();
    pending_game_load_.reset();
    suspended_rooms_.clear();
    inactive_layers_.clear();
    layer_target_room_ = -1;
    layer_script_instance_.reset();
    pending_async_events_.clear();
    time_sources_.clear_all();
    layers_.clear_all();
    cameras_.clear_all();
    tags_.clear();
    vertex_buffers_.clear_all();
    room_overrides_.clear();
    room_tiles_.clear();
    tile_id_to_slot_.clear();
    files_.clear_all();
    ds_.clear_all();
    particles_.clear_all();
    d3d_models_.clear_all();
    mp_.clear_all();
    paths_.clear();
    timelines_.clear();
    assets_.clear();
    audio_.shutdown();
    if (renderer_ != nullptr) {
        renderer_->set_asset_manager(nullptr);
        renderer_->shutdown();
        renderer_ = nullptr;
    }
    data_ = nullptr;
    vfs_ = nullptr;
}

Status GameRuntime::start_game() {
    if (data_ == nullptr) {
        return Error::make(ErrorCode::InvalidFormat, "GameRuntime not initialized");
    }
    active_dialog_.reset();
    dialog_queue_.clear();
    input_.clear_all();
    layers_.clear_all();
    action_relative_ = false;
    pending_game_load_.reset();
    suspended_rooms_.clear();
    inactive_layers_.clear();
    layer_target_room_ = -1;
    layer_script_instance_.reset();
    pending_async_events_.clear();
    time_sources_.clear_all();
    physics_.clear_all();
    sequences_.clear_room_instances();
    reset_dnd_particles();
    legacy_load_name_.clear();
    game_display_ = {};
    cursor_sprite_ = -1;
    start_time_seconds_ = clock_now_seconds();
    return vm_.start_game();
}

double GameRuntime::current_time_ms() const noexcept {
    return std::max(0.0, (clock_now_seconds() - start_time_seconds_) * 1000.0);
}

void GameRuntime::on_room_loaded(std::int32_t room_index) {
    if (data_ == nullptr || room_index < 0 ||
        static_cast<std::size_t>(room_index) >= data_->rooms.size()) {
        return;
    }
    const RoomAsset& room = data_->rooms[static_cast<std::size_t>(room_index)];
    game_display_.cursor_subimage = 0;
    log_debug(
        "runtime",
        log_format(
            "Loaded room %d (%s) at frame %llu (instances=%zu)",
            room_index,
            room.name.c_str(),
            static_cast<unsigned long long>(vm_.frame_counter()),
            room.instances.size()));

    view_enabled_ = (room.flags & 1u) != 0u;
    view_current_ = 0;
    for (std::size_t i = 0; i < views_.size(); ++i) {
        ActiveView& av = views_[i];
        av = ActiveView{};
        if (i < room.views.size()) {
            const RoomView& rv = room.views[i];
            av.visible = rv.enabled;
            av.view_x = static_cast<double>(rv.view_x);
            av.view_y = static_cast<double>(rv.view_y);
            av.view_w = static_cast<double>(rv.view_w > 0 ? rv.view_w : static_cast<std::int32_t>(room.width));
            av.view_h = static_cast<double>(rv.view_h > 0 ? rv.view_h : static_cast<std::int32_t>(room.height));
            av.port_x = static_cast<double>(rv.port_x);
            av.port_y = static_cast<double>(rv.port_y);
            av.port_w = static_cast<double>(rv.port_w > 0 ? rv.port_w : static_cast<std::int32_t>(room.width));
            av.port_h = static_cast<double>(rv.port_h > 0 ? rv.port_h : static_cast<std::int32_t>(room.height));
            av.hborder = static_cast<double>(rv.border_x);
            av.vborder = static_cast<double>(rv.border_y);
            av.hspeed = static_cast<double>(rv.speed_x);
            av.vspeed = static_cast<double>(rv.speed_y);
            av.angle = 0.0;
            av.follow_object = rv.object_id;
            av.surface_id = -1;
        }
    }

    bg_color_ = room.bg_color & 0x00FFFFFFu;
    bg_show_color_ = room.draw_bg_color;
    for (std::size_t i = 0; i < backgrounds_.size(); ++i) {
        ActiveBackground& ab = backgrounds_[i];
        ab = ActiveBackground{};
        if (i < room.backgrounds.size()) {
            const RoomBackground& rb = room.backgrounds[i];
            ab.visible = rb.enabled;
            ab.foreground = rb.foreground;
            ab.index = rb.background_id;
            ab.x = static_cast<double>(rb.x);
            ab.y = static_cast<double>(rb.y);
            ab.tile_x = rb.tile_x;
            ab.tile_y = rb.tile_y;
            ab.hspeed = static_cast<double>(rb.speed_x);
            ab.vspeed = static_cast<double>(rb.speed_y);
            ab.stretch = rb.stretch;
            ab.alpha = 1.0;
            ab.xscale = 1.0;
            ab.yscale = 1.0;
            ab.blend = 0xFFFFFFu;
        }
    }

    if (const auto ov_it = room_overrides_.find(room_index); ov_it != room_overrides_.end()) {
        const RoomOverride& ov = ov_it->second;
        if (ov.has_view_enabled) view_enabled_ = ov.view_enabled;
        for (std::size_t i = 0; i < 8u; ++i) {
            if (ov.has_view[i]) views_[i] = ov.views[i];
            if (ov.has_bg[i]) backgrounds_[i] = ov.bgs[i];
        }
        if (ov.has_bg_color) {
            bg_color_ = ov.bg_color & 0x00FFFFFFu;
            bg_show_color_ = ov.bg_show_color;
        }
        if (ov.has_dims) {
            vm_.set_room_width(ov.width);
            vm_.set_room_height(ov.height);
        }
        if (ov.has_persistent) {
            vm_.set_room_persistent(ov.persistent);
        }
    }

    if (!room.caption.empty()) {
        set_room_caption(room.caption);
    } else if (room_caption_.empty() && !data_->gen8.display_name.empty()) {
        set_room_caption(data_->gen8.display_name);
    }

    // Initialize GMS2 cameras for views[0..7]
    cameras_.on_room_loaded(room_index, views_);
    for (int i = 0; i < 8; ++i) {
        cameras_.sync_camera_to_view(i, views_[static_cast<std::size_t>(i)]);
    }

    for (const auto lid : layers_.draw_order()) {
        for (const auto eid : layers_.layer_get_all_elements(lid)) {
            const auto* el = layers_.get_element(eid);
            if (!el) continue;
            if (el->type == LayerElementType::Sequence) sequences_.destroy_instance(el->seq_inst_id);
            if (el->type == LayerElementType::ParticleSystem) {
                const auto* ps = particles_.get_system(el->part_sys_id);
                if (ps && ps->asset_room >= 0) particles_.system_destroy(el->part_sys_id);
            }
        }
    }

    if (data_->profile.is_gms2) {
        LayerManager previous = std::move(layers_);
        if (auto stored = inactive_layers_.extract(room_index); !stored.empty()) {
            layers_ = std::move(stored.mapped());
        } else {
            load_room_layers(layers_, room_index);
        }
        layers_.set_tilemap_global_mask(previous.tilemap_global_mask());
        layers_.set_force_draw_depth(previous.is_draw_depth_forced(), previous.forced_depth());
        for (const auto& inst : vm_.instances()) {
            if (!inst || inst->destroyed) continue;
            const auto* old = previous.get_layer(inst->layer_id);
            inst->layer_id = layers_.get_instance_layer(inst->instance_id);
            if (inst->layer_id < 0 && old && !old->managed) {
                inst->layer_id = layers_.layer_get_id(old->name);
                if (inst->layer_id < 0) inst->layer_id = layers_.layer_create(inst->depth, old->name);
            }
            layers_.bind_instance(*inst, false);
            vm_.set_instance_depth(inst.get(), inst->depth);
        }
    }

    // Initialize room Box2D physics world and rebuild bodies for surviving persistent instances
    const auto saved = suspended_rooms_.find(room_index);
    if (saved != suspended_rooms_.end() && saved->second.physics) {
        physics_.swap_room_state(*saved->second.physics);
    } else {
        physics_.on_room_loaded(room, target_fps());
    }
    if (physics_.has_world()) {
        for (const auto& inst : vm_.instances()) {
            if (inst && !inst->destroyed) {
                physics_.build_object_body(*inst);
            }
        }
    }

    // Populate mutable GMS1 room tile list
    room_tiles_.clear();
    tile_id_to_slot_.clear();
    room_tiles_.reserve(room.tiles.size());
    for (const RoomTile& rt : room.tiles) {
        const std::int32_t tid = (rt.instance_id != 0u) ? static_cast<std::int32_t>(rt.instance_id) : next_tile_id_++;
        if (tid >= next_tile_id_) next_tile_id_ = tid + 1;
        tile_id_to_slot_[tid] = room_tiles_.size();
        room_tiles_.push_back(RuntimeTile{tid, rt, true, true});
    }
}

void GameRuntime::load_room_layers(LayerManager& manager, std::int32_t room_index) {
    manager.load_from_room(*data_, room_index);
    const auto& room = data_->rooms[static_cast<std::size_t>(room_index)];
    for (const RoomLayer& src_layer : room.layers) {
        const std::int32_t lid = static_cast<std::int32_t>(src_layer.id);
        if (!src_layer.effect_type.empty()) {
            if (RuntimeLayer* rl = manager.get_layer_mut(lid)) {
                StructObject* fx_st = fx_.fx_create_from_layer(vm_, src_layer.effect_type, src_layer.effect_props);
                rl->fx_struct = RValue::make_object(fx_st);
                rl->fx_enabled = src_layer.effect_enabled;
                FxManager::fx_set_single_layer(rl->fx_struct, src_layer.type != RoomLayerType::Effect);
            }
        }
        for (const LayerSequenceAsset& lseq : src_layer.asset_sequences) {
            const std::int32_t eid = manager.create_sequence_element(lid, -1, lseq.name);
            if (eid >= 0) {
                const std::int32_t sid = sequences_.create_instance(
                    vm_, lid, eid, static_cast<double>(lseq.x), static_cast<double>(lseq.y),
                    RValue::make_real(static_cast<double>(lseq.sequence_id)));
                if (auto* el = manager.get_element_mut(eid)) el->seq_inst_id = sid;
                if (auto* si = sequences_.get_instance(sid)) {
                    si->room_index = room_index;
                    si->xscale = static_cast<double>(lseq.scale_x);
                    si->yscale = static_cast<double>(lseq.scale_y);
                    si->angle = static_cast<double>(lseq.rotation);
                    si->headpos = static_cast<double>(lseq.head_position);
                    si->speedscale = static_cast<double>(lseq.anim_speed);
                }
            }
        }
        for (const LayerParticleAsset& lpart : src_layer.asset_particles) {
            const std::int32_t ps_id = particles_.system_create_from_asset(*data_, lpart.psys_id, rng_);
            if (ps_id >= 0) {
                particles_.system_position(ps_id, static_cast<double>(lpart.x), static_cast<double>(lpart.y));
                particles_.system_angle(ps_id, static_cast<double>(lpart.rotation));
                particles_.system_color(ps_id, lpart.color & 0xFFFFFFu,
                                        static_cast<float>((lpart.color >> 24u) & 0xFFu) / 255.0f);
                manager.attach_particle_system(lid, ps_id);
                if (auto* ps = particles_.get_system(ps_id)) {
                    ps->managed_by_layer = true;
                    ps->asset_room = room_index;
                }
            }
        }
    }
}

LayerManager& GameRuntime::target_layers() {
    if (layer_target_room_ < 0 || layer_target_room_ == vm_.current_room() ||
        static_cast<std::size_t>(layer_target_room_) >= data_->rooms.size()) return layers_;
    auto [it, created] = inactive_layers_.try_emplace(layer_target_room_);
    if (created) load_room_layers(it->second, layer_target_room_);
    return it->second;
}

void GameRuntime::destroy_layer_contents(LayerManager& manager, std::int32_t lid, bool remove_layer) {
    // Destroy/Clean Up can remove a sibling, move it, or create another instance on this layer.
    do {
        for (auto eid : manager.layer_get_all_elements(lid)) {
            const auto* el = manager.get_element(eid);
            if (!el || el->layer_id != lid) continue;
            if (el->type == LayerElementType::Instance) {
                if (&manager == &layers_) {
                    if (auto* inst = vm_.find_instance_by_id(el->instance_id)) {
                        (void)vm_.destroy_instance(inst, true);
                    }
                }
                manager.element_destroy(eid);
            } else if (remove_layer) {
                if (el->type == LayerElementType::Sequence) sequences_.destroy_instance(el->seq_inst_id);
                if (el->type == LayerElementType::ParticleSystem) {
                    const auto* ps = particles_.get_system(el->part_sys_id);
                    if (ps && ps->asset_room >= 0) particles_.system_destroy(el->part_sys_id);
                }
                manager.element_destroy(eid);
            }
        }
        if (!remove_layer) return;
        const auto* layer = manager.get_layer(lid);
        if (!layer || layer->element_ids.empty()) break;
    } while (true);
    manager.layer_destroy(lid);
}

void GameRuntime::set_room_caption(std::string cap) {
    room_caption_ = std::move(cap);
    if (window_bridge_.set_caption) {
        window_bridge_.set_caption(room_caption_);
    }
}

// ---------------------------------------------------------------------------
// Mutable Legacy Room Tiles (tile_*)
// ---------------------------------------------------------------------------

void RuntimeTile::set_alpha(float value) noexcept {
    alpha = value;
    const auto byte = static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    tile.color = (tile.color & 0x00FFFFFFu) | (byte << 24u);
}

std::int32_t GameRuntime::tile_add(
    std::int32_t bg, std::int32_t left, std::int32_t top,
    std::int32_t w, std::int32_t h, double x, double y, double depth) {
    const std::int32_t id = next_tile_id_++;
    RoomTile rt{};
    rt.x = x;
    rt.y = y;
    rt.asset_id = bg;
    rt.src_x = left;
    rt.src_y = top;
    rt.width = w;
    rt.height = h;
    rt.depth = depth;
    rt.instance_id = static_cast<std::uint32_t>(id);
    rt.scale_x = 1.0f;
    rt.scale_y = 1.0f;
    rt.color = 0xFFFFFFFFu;
    tile_id_to_slot_[id] = room_tiles_.size();
    room_tiles_.push_back(RuntimeTile{id, rt, true, true});
    return id;
}

bool GameRuntime::tile_delete(std::int32_t id) {
    auto it = tile_id_to_slot_.find(id);
    if (it == tile_id_to_slot_.end()) return false;
    room_tiles_[it->second].alive = false;
    tile_id_to_slot_.erase(it);
    return true;
}

bool GameRuntime::tile_exists(std::int32_t id) const noexcept {
    return get_tile(id) != nullptr;
}

RuntimeTile* GameRuntime::get_tile_mut(std::int32_t id) noexcept {
    const auto it = tile_id_to_slot_.find(id);
    if (it == tile_id_to_slot_.end()) return nullptr;
    RuntimeTile& t = room_tiles_[it->second];
    return t.alive ? &t : nullptr;
}

const RuntimeTile* GameRuntime::get_tile(std::int32_t id) const noexcept {
    const auto it = tile_id_to_slot_.find(id);
    if (it == tile_id_to_slot_.end()) return nullptr;
    const RuntimeTile& t = room_tiles_[it->second];
    return t.alive ? &t : nullptr;
}

std::int32_t GameRuntime::tile_layer_find(double depth, double x, double y) const noexcept {
    for (const RuntimeTile& t : room_tiles_) {
        if (!t.alive || t.tile.depth != depth) continue;
        const double x0 = static_cast<double>(t.tile.x);
        const double y0 = static_cast<double>(t.tile.y);
        const double x1 = x0 + static_cast<double>(t.tile.width) * static_cast<double>(t.tile.scale_x);
        const double y1 = y0 + static_cast<double>(t.tile.height) * static_cast<double>(t.tile.scale_y);
        if (x >= std::min(x0, x1) && x < std::max(x0, x1) &&
            y >= std::min(y0, y1) && y < std::max(y0, y1)) {
            return t.id;
        }
    }
    return -1;
}

void GameRuntime::tile_layer_delete(double depth) {
    for (RuntimeTile& t : room_tiles_) {
        if (t.alive && t.tile.depth == depth) {
            t.alive = false;
            tile_id_to_slot_.erase(t.id);
        }
    }
}

void GameRuntime::tile_layer_delete_at(double depth, double x, double y) {
    for (RuntimeTile& t : room_tiles_) {
        if (!t.alive || t.tile.depth != depth) continue;
        const double x0 = static_cast<double>(t.tile.x);
        const double y0 = static_cast<double>(t.tile.y);
        const double x1 = x0 + static_cast<double>(t.tile.width) * static_cast<double>(t.tile.scale_x);
        const double y1 = y0 + static_cast<double>(t.tile.height) * static_cast<double>(t.tile.scale_y);
        if (x >= std::min(x0, x1) && x < std::max(x0, x1) &&
            y >= std::min(y0, y1) && y < std::max(y0, y1)) {
            t.alive = false;
            tile_id_to_slot_.erase(t.id);
        }
    }
}

void GameRuntime::tile_layer_hide(double depth) {
    for (RuntimeTile& t : room_tiles_) if (t.alive && t.tile.depth == depth) t.visible = false;
}

void GameRuntime::tile_layer_show(double depth) {
    for (RuntimeTile& t : room_tiles_) if (t.alive && t.tile.depth == depth) t.visible = true;
}

void GameRuntime::tile_layer_shift(double depth, double dx, double dy) {
    for (RuntimeTile& t : room_tiles_) {
        if (t.alive && t.tile.depth == depth) {
            t.tile.x += dx;
            t.tile.y += dy;
        }
    }
}

void GameRuntime::tile_layer_depth(double depth, double new_depth) {
    for (RuntimeTile& t : room_tiles_) {
        if (t.alive && t.tile.depth == depth) t.tile.depth = new_depth;
    }
}

std::vector<std::int32_t> GameRuntime::tile_get_ids() const {
    std::vector<std::int32_t> ids;
    for (const RuntimeTile& t : room_tiles_) if (t.alive) ids.push_back(t.id);
    return ids;
}

std::vector<std::int32_t> GameRuntime::tile_get_ids_at_depth(double depth) const {
    std::vector<std::int32_t> ids;
    for (const RuntimeTile& t : room_tiles_) if (t.alive && t.tile.depth == depth) ids.push_back(t.id);
    return ids;
}

int GameRuntime::tile_get_count() const noexcept {
    return static_cast<int>(tile_id_to_slot_.size());
}

// ---------------------------------------------------------------------------
// Highscore Table
// ---------------------------------------------------------------------------

void GameRuntime::highscore_clear() {
    for (auto& e : highscores_) {
        e.name = "<nobody>";
        e.score = 0.0;
    }
}

void GameRuntime::highscore_add(std::string name, double score) {
    for (std::size_t i = 0; i < highscores_.size(); ++i) {
        if (score > highscores_[i].score || highscores_[i].name == "<nobody>") {
            for (std::size_t j = highscores_.size() - 1u; j > i; --j) {
                highscores_[j] = std::move(highscores_[j - 1u]);
            }
            highscores_[i].name = std::move(name);
            highscores_[i].score = score;
            return;
        }
    }
}

double GameRuntime::highscore_value(int place_1_to_10) const noexcept {
    if (place_1_to_10 < 1 || place_1_to_10 > 10) return 0.0;
    return highscores_[static_cast<std::size_t>(place_1_to_10 - 1)].score;
}

std::string GameRuntime::highscore_name(int place_1_to_10) const {
    if (place_1_to_10 < 1 || place_1_to_10 > 10) return {};
    return highscores_[static_cast<std::size_t>(place_1_to_10 - 1)].name;
}

// ---------------------------------------------------------------------------
// Room Navigation & Coordinate Mapping
// ---------------------------------------------------------------------------

std::int32_t GameRuntime::next_room_id() const {
    if (data_ == nullptr) return -1;
    const std::int32_t cur = vm_.current_room();
    const auto& order = data_->gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 0; i + 1u < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == cur) return static_cast<std::int32_t>(order[i + 1u]);
        }
        return -1;
    }
    return (cur + 1 < static_cast<std::int32_t>(data_->rooms.size())) ? (cur + 1) : -1;
}

std::int32_t GameRuntime::previous_room_id() const {
    if (data_ == nullptr) return -1;
    const std::int32_t cur = vm_.current_room();
    const auto& order = data_->gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 1; i < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == cur) return static_cast<std::int32_t>(order[i - 1u]);
        }
        return -1;
    }
    return (cur > 0) ? (cur - 1) : -1;
}

void GameRuntime::room_set_view_enabled(std::int32_t room_id, bool enabled) {
    RoomOverride& ov = room_overrides_[room_id];
    ov.has_view_enabled = true;
    ov.view_enabled = enabled;
    if (room_id == vm_.current_room()) {
        view_enabled_ = enabled;
    }
}

void GameRuntime::room_set_view(std::int32_t room_id, int vind, const ActiveView& v) {
    if (vind < 0 || vind >= 8) return;
    RoomOverride& ov = room_overrides_[room_id];
    ov.has_view[static_cast<std::size_t>(vind)] = true;
    ov.views[static_cast<std::size_t>(vind)] = v;
    if (room_id == vm_.current_room()) {
        views_[static_cast<std::size_t>(vind)] = v;
        cameras_.sync_view_to_camera(vind, v);
    }
}

void GameRuntime::room_set_background(std::int32_t room_id, int bind, const ActiveBackground& bg) {
    if (bind < 0 || bind >= 8) return;
    RoomOverride& ov = room_overrides_[room_id];
    ov.has_bg[static_cast<std::size_t>(bind)] = true;
    ov.bgs[static_cast<std::size_t>(bind)] = bg;
    if (room_id == vm_.current_room()) {
        backgrounds_[static_cast<std::size_t>(bind)] = bg;
    }
}

void GameRuntime::room_set_background_colour(std::int32_t room_id, std::uint32_t col, bool show) {
    RoomOverride& ov = room_overrides_[room_id];
    ov.has_bg_color = true;
    ov.bg_color = col & 0x00FFFFFFu;
    ov.bg_show_color = show;
    if (room_id == vm_.current_room()) {
        bg_color_ = ov.bg_color;
        bg_show_color_ = show;
    }
}

void GameRuntime::room_set_viewport(std::int32_t room_id, int vind, bool vis, double x, double y, double w, double h) {
    if (vind < 0 || vind >= 8) return;
    RoomOverride& ov = room_overrides_[room_id];
    const std::size_t idx = static_cast<std::size_t>(vind);
    if (!ov.has_view[idx]) {
        if (room_id == vm_.current_room()) {
            ov.views[idx] = views_[idx];
        } else if (data_ && room_id >= 0 && static_cast<std::size_t>(room_id) < data_->rooms.size() &&
                   idx < data_->rooms[static_cast<std::size_t>(room_id)].views.size()) {
            const RoomView& rv = data_->rooms[static_cast<std::size_t>(room_id)].views[idx];
            ov.views[idx].view_x = rv.view_x;
            ov.views[idx].view_y = rv.view_y;
            ov.views[idx].view_w = rv.view_w;
            ov.views[idx].view_h = rv.view_h;
            ov.views[idx].hborder = rv.border_x;
            ov.views[idx].vborder = rv.border_y;
            ov.views[idx].hspeed = rv.speed_x;
            ov.views[idx].vspeed = rv.speed_y;
            ov.views[idx].follow_object = rv.object_id;
        }
        ov.has_view[idx] = true;
    }
    ov.views[idx].visible = vis;
    ov.views[idx].port_x = x;
    ov.views[idx].port_y = y;
    ov.views[idx].port_w = w;
    ov.views[idx].port_h = h;
    if (room_id == vm_.current_room()) {
        views_[idx].visible = vis;
        views_[idx].port_x = x;
        views_[idx].port_y = y;
        views_[idx].port_w = w;
        views_[idx].port_h = h;
    }
}

bool GameRuntime::room_get_viewport(
    std::int32_t room_id, int vind, bool& out_vis, double& out_x, double& out_y, double& out_w, double& out_h) const noexcept {
    if (vind < 0 || vind >= 8) return false;
    const std::size_t idx = static_cast<std::size_t>(vind);
    if (room_id == vm_.current_room()) {
        const ActiveView& av = views_[idx];
        out_vis = av.visible; out_x = av.port_x; out_y = av.port_y; out_w = av.port_w; out_h = av.port_h;
        return true;
    }
    if (const auto it = room_overrides_.find(room_id); it != room_overrides_.end() && it->second.has_view[idx]) {
        const ActiveView& av = it->second.views[idx];
        out_vis = av.visible; out_x = av.port_x; out_y = av.port_y; out_w = av.port_w; out_h = av.port_h;
        return true;
    }
    if (data_ && room_id >= 0 && static_cast<std::size_t>(room_id) < data_->rooms.size() &&
        idx < data_->rooms[static_cast<std::size_t>(room_id)].views.size()) {
        const RoomView& rv = data_->rooms[static_cast<std::size_t>(room_id)].views[idx];
        out_vis = rv.enabled; out_x = rv.port_x; out_y = rv.port_y; out_w = rv.port_w; out_h = rv.port_h;
        return true;
    }
    return false;
}

void GameRuntime::room_set_dimensions(std::int32_t room_id, double w, double h) {
    RoomOverride& ov = room_overrides_[room_id];
    ov.has_dims = true;
    ov.width = w;
    ov.height = h;
    if (room_id == vm_.current_room()) {
        vm_.set_room_width(w);
        vm_.set_room_height(h);
    }
}

void GameRuntime::room_set_persistent_flag(std::int32_t room_id, bool persistent) {
    RoomOverride& ov = room_overrides_[room_id];
    ov.has_persistent = true;
    ov.persistent = persistent;
    if (room_id == vm_.current_room()) {
        vm_.set_room_persistent(persistent);
    }
}

void GameRuntime::queue_async_event(std::int32_t ev_subtype, std::vector<std::pair<std::string, RValue>> entries) {
    pending_async_events_.push_back(PendingAsyncEvent{ev_subtype, std::move(entries)});
}

Status GameRuntime::broadcast_sequence_message(std::int32_t element_id, const RValue& message) {
    const auto previous = event_data_;
    const auto map = ds_.map_create();
    ds_.map_set(map, RValue::make_string("event_type"), RValue::make_string("sequence event"));
    ds_.map_set(map, RValue::make_string("element_id"), RValue::make_real(element_id));
    ds_.map_set(map, RValue::make_string("message"), message);
    event_data_ = map;
    const auto result = vm_.perform_event_all(kEvOther, 76);
    event_data_ = previous;
    ds_.map_destroy(map);
    return result;
}

int GameRuntime::queue_dialog(DialogRequest request) {
    const int id = next_dialog_id_++;
    dialog_queue_.emplace_back(id, std::move(request));
    return id;
}

void GameRuntime::poll_dialogs() {
    if (dialog_queue_.empty()) return;
    const auto& [id, request] = dialog_queue_.front();
    if (!active_dialog_ && window_bridge_.begin_dialog) {
        active_dialog_ = window_bridge_.begin_dialog(request);
    }
    // A headless host or a dialog creation failure completes as cancelled.
    auto reply = active_dialog_ ? active_dialog_->poll() : std::optional{DialogReply{}};
    if (!reply) return;

    const bool ok = reply->button == 1;
    std::vector<std::pair<std::string, RValue>> entries{
        {"id", RValue::make_real(id)}, {"status", RValue::make_real(ok ? 1 : 0)}};
    if (request.kind != DialogKind::Message) {
        std::string result;
        if (ok) result = request.kind == DialogKind::Input ? std::move(reply->text) : "1";
        entries.emplace_back("value", RValue::make_real(std::strtod(result.c_str(), nullptr)));
        entries.emplace_back("result", RValue::make_string(std::move(result)));
    }
    queue_async_event(63, std::move(entries));
    active_dialog_.reset();
    dialog_queue_.pop_front();
}

Status GameRuntime::dispatch_async_events() {
    poll_dialogs();
    // Poll non-blocking HTTP and network sockets before draining queued async events
    std::vector<HttpEvent> http_evs;
    std::vector<NetworkEvent> net_evs;
    net_.poll(http_evs, net_evs);

    for (HttpEvent& hev : http_evs) {
        if (hev.status == 0 && !hev.save_file_path.empty()) {
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(hev.result.data());
            if (!vfs_ || !vfs_->write_save_file(hev.save_file_path, {bytes, hev.result.size()})) {
                hev.status = -1;
                hev.result.clear();
            } else {
                hev.result = std::move(hev.save_file_path);
            }
        }
        const std::int32_t hdr_map = ds_.map_create();
        for (const auto& [hk, hv] : hev.response_headers) {
            ds_.map_set(hdr_map, RValue::make_string(hk), RValue::make_string(hv));
        }
        PendingAsyncEvent pev{};
        pev.subtype = 62; // Async - HTTP
        pev.owned_ds_map = hdr_map;
        pev.entries = {
            {"id", RValue::make_real(static_cast<double>(hev.id))},
            {"status", RValue::make_real(static_cast<double>(hev.status))},
            {"http_status", RValue::make_real(static_cast<double>(hev.http_status))},
            {"url", RValue::make_string(std::move(hev.url))},
            {"result", RValue::make_string(std::move(hev.result))},
            {"contentLength", RValue::make_real(static_cast<double>(hev.content_length))},
            {"sizeDownloaded", RValue::make_real(static_cast<double>(hev.size_downloaded))},
            {"response_headers", RValue::make_real(static_cast<double>(hdr_map))},
        };
        pending_async_events_.push_back(std::move(pev));
    }

    for (NetworkEvent& nev : net_evs) {
        PendingAsyncEvent pev{};
        pev.subtype = 68; // Async - Networking
        pev.entries = {
            {"id", RValue::make_real(static_cast<double>(nev.id))},
            {"type", RValue::make_real(static_cast<double>(nev.type))},
            {"ip", RValue::make_string(std::move(nev.ip))},
            {"port", RValue::make_real(static_cast<double>(nev.port))},
            {"socket", RValue::make_real(static_cast<double>(nev.socket))},
            {"succeeded", RValue::make_bool(nev.succeeded)},
        };
        if (nev.type == kNetEventData) {
            const std::size_t sz = nev.data.size();
            const std::int32_t buf_id = files_.buffer_create(std::max<std::size_t>(1u, sz), 0, 1);
            if (sz > 0u) {
                files_.buffer_write_raw_bytes(buf_id, 0u, nev.data.data(), sz);
            }
            files_.buffer_seek(buf_id, 0, 0);
            pev.owned_buffer = buf_id;
            pev.entries.emplace_back("buffer", RValue::make_real(static_cast<double>(buf_id)));
            pev.entries.emplace_back("size", RValue::make_real(static_cast<double>(sz)));
        }
        pending_async_events_.push_back(std::move(pev));
    }

    if (pending_async_events_.empty()) return Status::ok_result();
    auto queue = std::move(pending_async_events_);
    pending_async_events_.clear();
    constexpr std::int32_t kEvAsync = 7;
    for (auto it = queue.begin(); it != queue.end(); ++it) {
        const auto& ev = *it;
        const std::int32_t map_id = ds_.map_create();
        for (const auto& [k, v] : ev.entries) {
            ds_.map_set(map_id, RValue::make_string(k), v);
        }
        const std::int32_t prev_async = async_load_;
        async_load_ = map_id;
        const Status s = vm_.perform_event_all(kEvAsync, ev.subtype);
        async_load_ = prev_async;
        ds_.map_destroy(map_id);
        if (ev.owned_ds_map >= 0) ds_.map_destroy(ev.owned_ds_map);
        if (ev.owned_buffer >= 0) files_.buffer_delete(ev.owned_buffer);
        if (!s) return s;
        if (vm_.finish_event_phase()) {
            // A room change can interrupt the batch before a completed dialog is delivered.
            pending_async_events_.insert(pending_async_events_.begin(), std::make_move_iterator(std::next(it)),
                                         std::make_move_iterator(queue.end()));
            break;
        }
    }
    return Status::ok_result();
}

void GameRuntime::invoke_optional_callback(const RValue& fn, YYObjectBase* self) {
    if (fn.is_undefined() || fn.is_nullish()) return;
    if (fn.is_numeric() && fn.as_int32() < 0) return;
    if (!self) self = &vm_.global_scope();
    (void)vm_.call_value(fn, self, self, nullptr, 0u);
}

void GameRuntime::compute_app_surface_size(int& out_w, int& out_h) const noexcept {
    if (view_enabled_) {
        int max_x = 0, max_y = 0;
        for (const ActiveView& v : views_) {
            if (v.visible) {
                max_x = std::max(max_x, static_cast<int>(std::lround(v.port_x + v.port_w)));
                max_y = std::max(max_y, static_cast<int>(std::lround(v.port_y + v.port_h)));
            }
        }
        if (max_x > 0 && max_y > 0) {
            out_w = max_x;
            out_h = max_y;
            return;
        }
    }
    out_w = std::max(1, static_cast<int>(std::lround(vm_.room_width())));
    out_h = std::max(1, static_cast<int>(std::lround(vm_.room_height())));
}

double GameRuntime::gui_width() const noexcept {
    if (gui_size_custom_) return gui_w_;
    if (renderer_ && renderer_->app_surface_width() > 0) return renderer_->app_surface_width();
    int w = 0, h = 0;
    compute_app_surface_size(w, h);
    return static_cast<double>(w);
}

double GameRuntime::gui_height() const noexcept {
    if (gui_size_custom_) return gui_h_;
    if (renderer_ && renderer_->app_surface_height() > 0) return renderer_->app_surface_height();
    int w = 0, h = 0;
    compute_app_surface_size(w, h);
    return static_cast<double>(h);
}

void GameRuntime::update_room_mouse_coords(int window_w, int window_h) {
    int app_w = 1, app_h = 1;
    compute_app_surface_size(app_w, app_h);

    PresentRect pr{0, 0, std::max(1, window_w), std::max(1, window_h)};
    if (renderer_ != nullptr && renderer_->last_present_rect().width > 0) {
        pr = renderer_->last_present_rect();
        app_w = renderer_->app_surface_width();
        app_h = renderer_->app_surface_height();
    }

    const double u = (static_cast<double>(input_.window_mouse_x()) - static_cast<double>(pr.x)) /
                     static_cast<double>(std::max(1, pr.width));
    const double v = (static_cast<double>(input_.window_mouse_y()) - static_cast<double>(pr.y)) /
                     static_cast<double>(std::max(1, pr.height));
    const double app_x = u * static_cast<double>(app_w);
    const double app_y = v * static_cast<double>(app_h);

    input_.set_gui_mouse(u * gui_width(), v * gui_height());

    if (view_enabled_) {
        for (const ActiveView& av : views_) {
            if (av.visible &&
                app_x >= av.port_x && app_x < av.port_x + av.port_w &&
                app_y >= av.port_y && app_y < av.port_y + av.port_h) {
                const double rx = av.view_x + ((app_x - av.port_x) / std::max(1.0, av.port_w)) * av.view_w;
                const double ry = av.view_y + ((app_y - av.port_y) / std::max(1.0, av.port_h)) * av.view_h;
                input_.set_room_mouse(rx, ry);
                return;
            }
        }
        for (const ActiveView& av : views_) {
            if (av.visible) {
                const double rx = av.view_x + ((app_x - av.port_x) / std::max(1.0, av.port_w)) * av.view_w;
                const double ry = av.view_y + ((app_y - av.port_y) / std::max(1.0, av.port_h)) * av.view_h;
                input_.set_room_mouse(rx, ry);
                return;
            }
        }
    }

    input_.set_room_mouse(u * vm_.room_width(), v * vm_.room_height());
}

// ---------------------------------------------------------------------------
// Draw State Mirroring
// ---------------------------------------------------------------------------

void GameRuntime::set_draw_font(std::int32_t f) { draw_font_ = f; if (renderer_ != nullptr) renderer_->set_font(f); }
void GameRuntime::set_draw_color(std::uint32_t bgr) { draw_color_ = bgr & 0x00FFFFFFu; if (renderer_ != nullptr) renderer_->set_color(draw_color_); }
void GameRuntime::set_draw_alpha(float a) { draw_alpha_ = a; if (renderer_ != nullptr) renderer_->set_alpha(a); }
void GameRuntime::set_draw_halign(std::int32_t h) { draw_halign_ = h; if (renderer_ != nullptr) renderer_->set_halign(h); }
void GameRuntime::set_draw_valign(std::int32_t v) { draw_valign_ = v; if (renderer_ != nullptr) renderer_->set_valign(v); }

// ---------------------------------------------------------------------------
// Collision Delegation (backed by CollisionEngine)
// ---------------------------------------------------------------------------

GameRuntime::BBox GameRuntime::compute_bbox(const InstanceObject& inst, double at_x, double at_y) const {
    return vm_.compute_instance_bbox(inst, at_x, at_y);
}
const GameRuntime::BBox& GameRuntime::get_bbox(const InstanceObject& inst) const {
    return vm_.get_instance_bbox(inst);
}
bool GameRuntime::bboxes_overlap(const BBox& a, const BBox& b) const noexcept {
    return CollisionEngine::bboxes_overlap(a, b);
}
bool GameRuntime::point_in_bbox(double px, double py, const BBox& b) const noexcept {
    return b.valid && px >= b.left && px < b.right && py >= b.top && py < b.bottom;
}
bool GameRuntime::circle_overlaps_bbox(double cx, double cy, double r, const BBox& b) const noexcept {
    if (!b.valid) return false;
    const double nx = std::clamp(cx, b.left, b.right);
    const double ny = std::clamp(cy, b.top, b.bottom);
    return (cx - nx) * (cx - nx) + (cy - ny) * (cy - ny) <= r * r;
}
bool GameRuntime::line_overlaps_bbox(double x1, double y1, double x2, double y2, const BBox& b) const noexcept {
    if (!b.valid) return false;
    double t0 = 0.0, t1 = 1.0;
    const double dx = x2 - x1, dy = y2 - y1;
    auto clip = [&](double p, double q) {
        if (std::fabs(p) < 1e-12) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) { if (r > t1) return false; if (r > t0) t0 = r; }
        else { if (r < t0) return false; if (r < t1) t1 = r; }
        return true;
    };
    return clip(-dx, x1 - b.left) && clip(dx, b.right - x1) && clip(-dy, y1 - b.top) && clip(dy, b.bottom - y1);
}
bool GameRuntime::matches_object_filter(const InstanceObject& inst, std::int32_t obj_or_inst) const {
    return collision_.matches_object_filter(inst, obj_or_inst);
}
InstanceObject* GameRuntime::instance_place_at(const InstanceObject& self, double x, double y, std::int32_t target, bool solid_only) const {
    return collision_.instance_place_at(self, x, y, target, solid_only, true);
}
InstanceObject* GameRuntime::instance_at_point(double x, double y, std::int32_t target, const InstanceObject* ignore) const {
    return collision_.instance_at_point(x, y, target, ignore, true);
}
InstanceObject* GameRuntime::collision_rect(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore, bool prec) const {
    return collision_.collision_rect(x1, y1, x2, y2, target, prec, ignore);
}
InstanceObject* GameRuntime::collision_circle(double cx, double cy, double rad, std::int32_t target, const InstanceObject* ignore, bool prec) const {
    return collision_.collision_circle(cx, cy, rad, target, prec, ignore);
}
InstanceObject* GameRuntime::collision_ellipse(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore, bool prec) const {
    return collision_.collision_ellipse(x1, y1, x2, y2, target, prec, ignore);
}
InstanceObject* GameRuntime::collision_line(double x1, double y1, double x2, double y2, std::int32_t target, const InstanceObject* ignore, bool prec) const {
    return collision_.collision_line(x1, y1, x2, y2, target, prec, ignore);
}
void GameRuntime::move_contact(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) {
    collision_.move_contact(inst, dir_deg, max_dist, solid_only);
    inst.mark_bbox_dirty();
}
void GameRuntime::move_outside(InstanceObject& inst, double dir_deg, double max_dist, bool solid_only) {
    collision_.move_outside(inst, dir_deg, max_dist, solid_only);
    inst.mark_bbox_dirty();
}

// ---------------------------------------------------------------------------
// Frame Simulation (Canonical GameMaker Event Order)
// ---------------------------------------------------------------------------

Status GameRuntime::dispatch_keyboard_events() {
    const auto& pressed = input_.frame_keys_pressed();
    if (!pressed.empty()) {
        for (std::int32_t vk : pressed) {
            if (const Status s = vm_.perform_event_all(kEvKeyPress, vk); !s) return s;
        }
        if (const Status s = vm_.perform_event_all(kEvKeyPress, kVkAnyKey); !s) return s;
    }
    const auto& released = input_.frame_keys_released();
    if (!released.empty()) {
        for (std::int32_t vk : released) {
            if (const Status s = vm_.perform_event_all(kEvKeyRelease, vk); !s) return s;
        }
        if (const Status s = vm_.perform_event_all(kEvKeyRelease, kVkAnyKey); !s) return s;
    }
    bool any_down = false;
    for (std::int32_t vk = 2; vk < static_cast<std::int32_t>(InputState::kMaxKeys); ++vk) {
        if (input_.key_down(vk)) {
            any_down = true;
            if (const Status s = vm_.perform_event_all(kEvKeyboard, vk); !s) return s;
        }
    }
    if (any_down) {
        if (const Status s = vm_.perform_event_all(kEvKeyboard, kVkAnyKey); !s) return s;
    } else {
        if (const Status s = vm_.perform_event_all(kEvKeyboard, kVkNoKey); !s) return s;
    }
    return Status::ok_result();
}

Status GameRuntime::dispatch_mouse_events() {
    const double mx = input_.room_mouse_x();
    const double my = input_.room_mouse_y();

    if (input_.mouse_down(1)) { if (const Status s = vm_.perform_event_all(kEvMouse, 50); !s) return s; }
    if (input_.mouse_down(2)) { if (const Status s = vm_.perform_event_all(kEvMouse, 51); !s) return s; }
    if (input_.mouse_down(3)) { if (const Status s = vm_.perform_event_all(kEvMouse, 52); !s) return s; }
    if (input_.mouse_pressed(1)) { if (const Status s = vm_.perform_event_all(kEvMouse, 53); !s) return s; }
    if (input_.mouse_pressed(2)) { if (const Status s = vm_.perform_event_all(kEvMouse, 54); !s) return s; }
    if (input_.mouse_pressed(3)) { if (const Status s = vm_.perform_event_all(kEvMouse, 55); !s) return s; }
    if (input_.mouse_released(1)) { if (const Status s = vm_.perform_event_all(kEvMouse, 56); !s) return s; }
    if (input_.mouse_released(2)) { if (const Status s = vm_.perform_event_all(kEvMouse, 57); !s) return s; }
    if (input_.mouse_released(3)) { if (const Status s = vm_.perform_event_all(kEvMouse, 58); !s) return s; }
    if (input_.mouse_wheel_up()) { if (const Status s = vm_.perform_event_all(kEvMouse, 60); !s) return s; }
    if (input_.mouse_wheel_down()) { if (const Status s = vm_.perform_event_all(kEvMouse, 61); !s) return s; }

    if (!vm_.has_any_per_instance_mouse_events()) return Status::ok_result();

    const std::uint64_t cutoff = vm_.advance_create_counter();
    const std::size_t count = vm_.instances().size();
    for (std::size_t i = 0; i < count && i < vm_.instances().size(); ++i) {
        InstanceObject* inst = vm_.instances()[i].get();
        if (inst == nullptr || !inst->active || inst->destroyed || inst->create_counter > cutoff) continue;
        const ObjectRuntimeInfo* oinfo = vm_.object_info(inst->object_index);
        if (oinfo == nullptr || !oinfo->has_per_instance_mouse_events) continue;
        const bool over = collision_.point_collides_instance(mx, my, *inst, true);
        if (over && !inst->mouse_hovering) {
            inst->mouse_hovering = true;
            if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 10); !s) return s;
        } else if (!over && inst->mouse_hovering) {
            inst->mouse_hovering = false;
            if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 11); !s) return s;
        }
        if (over && !inst->destroyed) {
            if (input_.mouse_down(1)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 0); !s) return s; }
            if (input_.mouse_down(2)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 1); !s) return s; }
            if (input_.mouse_down(3)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 2); !s) return s; }
            if (input_.mouse_pressed(1)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 4); !s) return s; }
            if (input_.mouse_pressed(2)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 5); !s) return s; }
            if (input_.mouse_pressed(3)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 6); !s) return s; }
            if (input_.mouse_released(1)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 7); !s) return s; }
            if (input_.mouse_released(2)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 8); !s) return s; }
            if (input_.mouse_released(3)) { if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvMouse, 9); !s) return s; }
        }
    }
    return Status::ok_result();
}

Status GameRuntime::dispatch_step_collisions() {
    return vm_.dispatch_collisions(
        [this](const InstanceObject& a, const InstanceObject& b) {
            if (physics_.has_world() && physics_.has_body(a.instance_id) && physics_.has_body(b.instance_id)) {
                return false; // Handled by Box2D physics world step
            }
            return collision_.instances_collide(a, a.x, a.y, b, b.x, b.y, true);
        },
        [this](InstanceObject& inst) { paths_.advance_instance_path(inst); });
}

void GameRuntime::update_views() {
    if (!view_enabled_) return;
    const double rw = vm_.room_width();
    const double rh = vm_.room_height();

    for (int vi = 0; vi < 8; ++vi) {
        ActiveView& v = views_[static_cast<std::size_t>(vi)];
        if (!v.visible) continue;
        cameras_.sync_camera_to_view(vi, v);

        const std::int32_t cid = cameras_.view_camera(vi);
        if (const Camera* cam = cameras_.get(cid); cam != nullptr &&
            !cam->update_script.is_undefined() && !(cam->update_script.is_numeric() && cam->update_script.as_int32() < 0)) {
            const RValue fn = cam->update_script;
            cameras_.set_active_camera(cid);
            invoke_optional_callback(fn);
            cameras_.sync_camera_to_view(vi, v);
            continue;
        }

        if (v.follow_object < 0) continue;
        InstanceObject* target = (v.follow_object >= 100000)
            ? vm_.find_instance_by_id(v.follow_object)
            : vm_.find_first_instance_of(v.follow_object);
        if (target == nullptr || !target->active) continue;

        v.view_x = follow_view_axis(v.view_x, v.view_w, target->x, v.hborder, v.hspeed, rw);
        v.view_y = follow_view_axis(v.view_y, v.view_h, target->y, v.vborder, v.vspeed, rh);
        cameras_.sync_view_to_camera(vi, v);
    }
}

void GameRuntime::update_backgrounds() {
    for (ActiveBackground& bg : backgrounds_) {
        if (bg.visible) {
            bg.x += bg.hspeed;
            bg.y += bg.vspeed;
        }
    }
}

Status GameRuntime::step_frame(double dt_seconds, const std::function<void()>& draw) {
    if (vm_.is_game_ended()) return end_game();
    if (pending_game_load_) {
        auto bytes = std::move(*pending_game_load_);
        pending_game_load_.reset();
        if (const Status s = apply_game_load(bytes); !s) log_warn("save", s.error().message);
    }
    last_dt_seconds_ = (dt_seconds > 0.0) ? dt_seconds : (1.0 / 60.0);

    input_.begin_frame();
    vm_.advance_frame_counter();

    if (const Status s = run_step_events(); !s) return s;
    audio_.update(dt_seconds);
    vm_.flush_destroyed_instances();

    (void)vm_.step_gc();

    if (draw && !vm_.has_pending_transition()) draw();

    if (vm_.is_game_ended()) return end_game();
    if (vm_.consume_game_restart()) {
        audio_.stop_all();
        particles_.clear_all();
        return start_game();
    }

    const std::int32_t next_room = vm_.consume_pending_room_goto();
    if (next_room == -300 && data_->profile.wad_version <= 12 && vfs_) {
        auto bytes = vfs_->read_sandbox_file(legacy_load_name_);
        legacy_load_name_.clear();
        const Status s = bytes ? apply_game_load(bytes.value()) : Status(bytes.error());
        if (!s) log_warn("save", s.error().message);
        return Status::ok_result();
    }
    if (next_room >= 0 && !vm_.is_game_ended()) {
        return vm_.load_room(next_room);
    }

    return Status::ok_result();
}

Status GameRuntime::run_step_events() {
    for (const auto& inst : vm_.instances()) {
        if (inst && inst->active && !inst->destroyed) {
            inst->xprevious = inst->x;
            inst->yprevious = inst->y;
            inst->path_positionprevious = inst->path_position;
        }
    }

    // 0. Drain pending Async events & tick GMS 2022+ Time Sources
    if (const Status s = dispatch_async_events(); !s) return s;
    time_sources_.step(vm_, last_dt_seconds_, target_fps());
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 1. Begin Step
    if (const Status s = vm_.perform_event_all(kEvStep, kEvStepBegin); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 2. Timelines
    {
        const std::uint64_t cutoff = vm_.advance_create_counter();
        const std::size_t count = vm_.instances().size();
        for (std::size_t i = 0; i < count && i < vm_.instances().size(); ++i) {
            InstanceObject* inst = vm_.instances()[i].get();
            if (inst == nullptr || !inst->active || inst->destroyed || inst->create_counter > cutoff) continue;
            if (inst->timeline_index >= 0 && inst->timeline_running) {
                if (const Status s = timelines_.step_instance(vm_, *inst); !s) return s;
            }
        }
    }
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 2.5 Alarms
    if (const Status s = vm_.dispatch_alarms(); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 3. Keyboard & Mouse events
    if (const Status s = dispatch_keyboard_events(); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();
    if (const Status s = dispatch_mouse_events(); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 4. Normal Step
    const double fx_now = current_time_ms() * 0.001;
    for (const auto& [id, layer] : layers_.layers()) {
        if (layer.visible && layer.fx_struct.is_object()) FxManager::step(layer.fx_struct, fx_now);
    }
    if (const Status s = vm_.perform_event_all(kEvStep, kEvStepNormal); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 5. Built-in instance motion integration + Path following
    {
        const std::uint64_t cutoff = vm_.advance_create_counter();
        const std::size_t count = vm_.instances().size();
        for (std::size_t i = 0; i < count && i < vm_.instances().size(); ++i) {
            InstanceObject* inst = vm_.instances()[i].get();
            if (inst == nullptr || !inst->active || inst->destroyed) continue;
            if (physics_.has_world() && physics_.has_body(inst->instance_id)) continue;
            inst->adapt_speed();
            if (inst->path_index >= 0 && inst->create_counter <= cutoff) {
                const bool reached_end = paths_.advance_instance_path(*inst);
                inst->mark_bbox_dirty();
                if (reached_end && !inst->destroyed) {
                    if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvOther, kEvOtherPathEnd); !s) return s;
                }
            }
            if (!inst->destroyed && (inst->hspeed != 0.0 || inst->vspeed != 0.0)) {
                inst->x += inst->hspeed;
                inst->y += inst->vspeed;
                inst->mark_bbox_dirty();
            }
        }
    }
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 5.5 Box2D Physics World Step & Physics Collisions
    if (physics_.has_world()) {
        if (const Status s = physics_.step(vm_, target_fps()); !s) return s;
        if (vm_.finish_event_phase()) return Status::ok_result();
    }

    // 6. Outside Room / Intersect Boundary, then collisions
    if (vm_.has_any_outside_or_boundary_events()) {
        const double rw = vm_.room_width();
        const double rh = vm_.room_height();
        const std::uint64_t cutoff = vm_.advance_create_counter();
        const std::size_t count = vm_.instances().size();
        for (std::size_t i = 0; i < count && i < vm_.instances().size(); ++i) {
            InstanceObject* inst = vm_.instances()[i].get();
            if (inst == nullptr || !inst->active || inst->destroyed || inst->create_counter > cutoff) continue;
            const ObjectRuntimeInfo* oinfo = vm_.object_info(inst->object_index);
            if (oinfo == nullptr || (!oinfo->has_outside_room_event && !oinfo->has_intersect_boundary_event)) continue;
            const BBox& box = get_bbox(*inst);
            if (box.valid) {
                if (box.right < 0.0 || box.left > rw || box.bottom < 0.0 || box.top > rh) {
                    if (oinfo->has_outside_room_event) {
                        if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvOther, kEvOtherOutsideRoom); !s) return s;
                    }
                } else if (box.left < 0.0 || box.right > rw || box.top < 0.0 || box.bottom > rh) {
                    if (oinfo->has_intersect_boundary_event) {
                        if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvOther, kEvOtherIntersectBoundary); !s) return s;
                    }
                }
            }
        }
        if (vm_.finish_event_phase()) return Status::ok_result();
    }

    if (const Status s = dispatch_step_collisions(); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 7. End Step
    if (const Status s = vm_.perform_event_all(kEvStep, kEvStepEnd); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 8. Sprite animation advancement + Animation End event (supports dynamic sprites)
    {
        const std::uint64_t cutoff = vm_.advance_create_counter();
        const std::size_t count = vm_.instances().size();
        for (std::size_t i = 0; i < count && i < vm_.instances().size(); ++i) {
            InstanceObject* inst = vm_.instances()[i].get();
            if (inst == nullptr || !inst->active || inst->destroyed || inst->create_counter > cutoff ||
                inst->image_speed == 0.0 || inst->sprite_index < 0) continue;
            const SpriteAsset* spr = assets_.get_sprite_asset(inst->sprite_index);
            if (spr == nullptr) continue;
            const std::size_t num_frames = spr->frame_count();
            if (num_frames == 0u) continue;
            const double prev = inst->image_index;
            double step = inst->image_speed;
            if (data_->profile.is_gms2 && spr->is_special) {
                step *= spr->playback_speed;
                if (spr->playback_speed_type == 0u) step /= target_fps();
            }
            inst->image_index += step;
            const double nf = static_cast<double>(num_frames);
            if (inst->image_index >= nf || (prev >= 0.0 && inst->image_index < 0.0)) {
                inst->image_index = std::fmod(inst->image_index, nf);
                if (inst->image_index < 0.0) inst->image_index += nf;
                if (const Status s = vm_.perform_event_on_instance(inst, inst, kEvOther, kEvOtherAnimEnd); !s) return s;
            }
        }
    }
    if (vm_.finish_event_phase()) return Status::ok_result();

    // 9. Particles, Sequences, Layers, Views, Backgrounds
    particles_.step_all_auto(rng_, vm_.current_room());
    if (const Status s = sequences_.step_all(vm_, audio_, target_fps()); !s) return s;
    if (vm_.finish_event_phase()) return Status::ok_result();
    if (data_ != nullptr) {
        layers_.step(*data_, assets_, last_dt_seconds_, target_fps());
    }
    update_views();
    update_backgrounds();
    if (config_.headless || !renderer_ || !game_display_.draw_automatic) {
        game_display_.cursor_subimage = static_cast<std::int32_t>(static_cast<std::uint32_t>(game_display_.cursor_subimage) + 1);
    }
    return Status::ok_result();
}

// ---------------------------------------------------------------------------
// 2D/3D Render Pipeline (Views, Backgrounds, Tiles, Particles, Instances, GUI)
// ---------------------------------------------------------------------------

void GameRuntime::draw_instance_self(const InstanceObject& inst) {
    if (renderer_ == nullptr || !inst.visible || inst.sprite_index < 0) return;
    renderer_->draw_sprite(
        inst.sprite_index,
        static_cast<std::int32_t>(std::floor(inst.image_index)),
        static_cast<float>(inst.x),
        static_cast<float>(inst.y),
        static_cast<float>(inst.image_xscale),
        static_cast<float>(inst.image_yscale),
        static_cast<float>(inst.image_angle),
        inst.image_blend,
        static_cast<float>(inst.image_alpha));
}

void GameRuntime::render_room_pass(float vx, float vy, float vw, float vh) {
    if (renderer_ == nullptr || data_ == nullptr) return;

    // 1. Background color clear
    if (bg_show_color_) {
        renderer_->clear_color(bg_color_, 1.0f);
    }

    // 2. Non-foreground GMS1 room backgrounds
    for (const ActiveBackground& bg : backgrounds_) {
        if (bg.visible && !bg.foreground && bg.index >= 0) {
            renderer_->draw_background(
                bg.index, static_cast<float>(bg.x), static_cast<float>(bg.y),
                bg.tile_x, bg.tile_y, bg.stretch,
                vx, vy, vw, vh,
                bg.blend, static_cast<float>(bg.alpha),
                static_cast<float>(bg.xscale), static_cast<float>(bg.yscale), 0.0f);
        }
    }

    // 3. Draw Begin
    (void)vm_.perform_event_all(kEvDraw, kEvDrawBegin);

    // 4. Depth-sorted merge of mutable GMS2 layers, legacy tiles, particle systems, and instances
    enum class DrawKind { Layer, Tile, ParticleSystem };
    struct AuxDrawItem {
        double depth = 0.0;
        DrawKind kind;
        std::int32_t id = -1;
    };
    std::vector<AuxDrawItem> aux;
    aux.reserve(layers_.layers().size() + room_tiles_.size() + 8u);
    for (std::int32_t lid : layers_.draw_order()) {
        if (const RuntimeLayer* rl = layers_.get_layer(lid); rl && rl->alive && rl->visible) {
            aux.push_back(AuxDrawItem{rl->depth, DrawKind::Layer, lid});
        }
    }
    for (const RuntimeTile& rt : room_tiles_) {
        if (rt.alive) {
            aux.push_back(AuxDrawItem{static_cast<double>(rt.tile.depth), DrawKind::Tile, rt.id});
        }
    }
    std::vector<ParticleManager::AutoDrawRef> part_refs;
    particles_.collect_auto_draw_systems(part_refs);
    for (const auto& pr : part_refs) {
        aux.push_back(AuxDrawItem{pr.depth, DrawKind::ParticleSystem, pr.sys_id});
    }
    std::stable_sort(aux.begin(), aux.end(), [](const AuxDrawItem& a, const AuxDrawItem& b) {
        return a.depth > b.depth;
    });

    const std::uint64_t draw_cutoff = vm_.advance_create_counter();
    auto draw_instance = [&](InstanceObject* inst) {
        if (!inst || !inst->active || inst->destroyed || !inst->visible || inst->create_counter > draw_cutoff) return;
        if (inst->layer_id < 0 && renderer_->is_d3d_active()) {
            renderer_->d3d_set_depth(static_cast<float>(inst->current_depth));
        }
        if (const auto* handler = vm_.find_event_handler(inst->object_index, kEvDraw, kEvDrawNormal)) {
            (void)vm_.execute_event_handler(inst, inst, kEvDraw, kEvDrawNormal, *handler);
        } else {
            draw_instance_self(*inst);
        }
    };
    const auto& depth_insts = vm_.depth_ordered_instances();
    std::size_t ai = 0;
    auto ii = depth_insts.begin();

    auto advance_instance = [&]() {
        while (ii != depth_insts.end()) {
            InstanceObject* inst = *ii;
            if (inst != nullptr && inst->active && !inst->destroyed && inst->visible &&
                inst->create_counter <= draw_cutoff && inst->layer_id < 0) {
                break;
            }
            ++ii;
        }
    };

    advance_instance();
    while (ai < aux.size() || ii != depth_insts.end()) {
        const bool draw_aux = (ii == depth_insts.end()) ||
            (ai < aux.size() && aux[ai].depth >= (*ii)->current_depth);
        if (draw_aux) {
            const AuxDrawItem& it = aux[ai++];
            if (it.kind == DrawKind::Layer) {
                if (const RuntimeLayer* rl = layers_.get_layer(it.id); rl && rl->alive && rl->visible) {
                    // Forced depth changes the vertex Z for this layer, not its place in the draw order.
                    renderer_->d3d_set_depth(static_cast<float>(
                        layers_.is_draw_depth_forced() ? layers_.forced_depth() : rl->depth));
                    const RValue begin_fn = rl->begin_script;
                    const RValue end_fn = rl->end_script;
                    const std::int32_t layer_shader = rl->shader_id;
                    const std::int32_t prev_shader = renderer_->shader_current();
                    if (layer_shader >= 0) renderer_->shader_set(layer_shader);
                    if (!layer_script_instance_) {
                        layer_script_instance_.reset(vm_.heap().alloc_instance());
                        layer_script_instance_->add_ref();
                    }
                    layer_script_instance_->layer_id = it.id;
                    const bool isolated = rl->fx_enabled && FxManager::fx_get_single_layer(rl->fx_struct)
                        && renderer_->begin_single_layer_fx();
                    invoke_optional_callback(begin_fn, layer_script_instance_.get());
                    // Draw callbacks may move or destroy any remaining element.
                    for (auto eid : layers_.layer_get_all_elements(it.id)) {
                        const auto* layer = layers_.get_layer(it.id);
                        if (!layer || !layer->visible) break;
                        const auto* el = layers_.get_element(eid);
                        if (!el || el->layer_id != it.id) continue;
                        if (el->type == LayerElementType::Instance) {
                            auto* inst = vm_.find_instance_by_id(el->instance_id);
                            if (inst && inst->layer_id == it.id) draw_instance(inst);
                        } else {
                            layers_.render_element(*layer, *el, *data_, *renderer_, particles_, vx, vy, vw, vh, &sequences_);
                        }
                    }
                    layer_script_instance_->layer_id = it.id;
                    invoke_optional_callback(end_fn, layer_script_instance_.get());
                    if (layer_shader >= 0) {
                        if (prev_shader >= 0) renderer_->shader_set(prev_shader);
                        else renderer_->shader_reset();
                    }
                    FxPostParams fp{};
                    if (const auto* layer = layers_.get_layer(it.id); layer && layer->fx_enabled) {
                        fp = fx_.to_post_params(layer->fx_struct);
                        fp.camera_x = vx;
                        fp.camera_y = vy;
                    }
                    if (isolated || fp.kind != BuiltinFxKind::None) renderer_->apply_post_fx_on_current_target(fp, isolated);
                }
            } else if (it.kind == DrawKind::Tile) {
                if (const RuntimeTile* tile = get_tile(it.id); tile && tile->visible) {
                    renderer_->draw_room_tile(tile->tile);
                }
            } else {
                particles_.system_drawit(it.id, *renderer_);
            }
        } else {
            InstanceObject* inst = *ii;
            ++ii;
            if (inst && inst->layer_id < 0) draw_instance(inst);
            advance_instance();
        }
    }

    // 5. Draw End
    (void)vm_.perform_event_all(kEvDraw, kEvDrawEnd);

    // 6. Foreground GMS1 room backgrounds & View-space UI layers
    for (const ActiveBackground& bg : backgrounds_) {
        if (bg.visible && bg.foreground && bg.index >= 0) {
            renderer_->draw_background(
                bg.index, static_cast<float>(bg.x), static_cast<float>(bg.y),
                bg.tile_x, bg.tile_y, bg.stretch,
                vx, vy, vw, vh,
                bg.blend, static_cast<float>(bg.alpha),
                static_cast<float>(bg.xscale), static_cast<float>(bg.yscale), 0.0f);
        }
    }
    ui_layers_.render_ui_layers(2, vx, vy, vw, vh, *renderer_, &sequences_);
}

void GameRuntime::render_frame(int window_width, int window_height) {
    if (!game_display_.draw_automatic || renderer_ == nullptr || !renderer_->is_initialized()) return;

    vm_.update_active_lists();

    int app_w = 640, app_h = 480;
    compute_app_surface_size(app_w, app_h);
    renderer_->begin_frame(app_w, app_h, window_width, window_height);
    app_w = renderer_->app_surface_width();
    app_h = renderer_->app_surface_height();
    const std::int32_t room_index = vm_.current_room();
    const std::uint32_t room_flags = data_ && room_index >= 0 && static_cast<std::size_t>(room_index) < data_->rooms.size()
        ? data_->rooms[static_cast<std::size_t>(room_index)].flags : 0u;
    if (renderer_->surface_exists(0) && (room_flags & 4u) == 0) renderer_->clear_color(0, 1.0f);
    (void)vm_.perform_event_all(kEvDraw, kEvDrawPre);
    renderer_->begin_room();

    if (view_enabled_) {
        if ((room_flags & 2u) != 0) renderer_->clear_color(0, 1.0f);
        bool any_view = false;
        for (std::size_t i = 0; i < views_.size(); ++i) {
            ActiveView& v = views_[i];
            if (!v.visible) continue;
            any_view = true;
            view_current_ = static_cast<std::int32_t>(i);
            const std::int32_t cam_id = cameras_.view_camera(static_cast<int>(i));
            cameras_.set_active_camera(cam_id);
            cameras_.sync_camera_to_view(static_cast<int>(i), v);

            const Camera* cam = cameras_.get(cam_id);
            const RValue begin_fn = cam ? cam->begin_script : RValue::make_real(-1.0);
            const RValue end_fn = cam ? cam->end_script : RValue::make_real(-1.0);

            if (cam != nullptr && !cam->is_2d) {
                renderer_->begin_view_matrices(
                    cam->view_mat, cam->proj_mat,
                    static_cast<int>(std::lround(v.port_x)), static_cast<int>(std::lround(v.port_y)),
                    static_cast<int>(std::lround(v.port_w)), static_cast<int>(std::lround(v.port_h)),
                    v.surface_id >= 0 ? v.surface_id : 0);
            } else {
                renderer_->begin_view(
                    static_cast<float>(v.view_x), static_cast<float>(v.view_y),
                    static_cast<float>(v.view_w), static_cast<float>(v.view_h),
                    static_cast<int>(std::lround(v.port_x)), static_cast<int>(std::lround(v.port_y)),
                    static_cast<int>(std::lround(v.port_w)), static_cast<int>(std::lround(v.port_h)),
                    static_cast<float>(v.angle),
                    v.surface_id >= 0 ? v.surface_id : 0);
            }
            invoke_optional_callback(begin_fn);
            render_room_pass(static_cast<float>(v.view_x), static_cast<float>(v.view_y),
                             static_cast<float>(v.view_w), static_cast<float>(v.view_h));
            invoke_optional_callback(end_fn);
        }
        view_current_ = 0;
        if (!any_view) {
            const float rw = static_cast<float>(vm_.room_width());
            const float rh = static_cast<float>(vm_.room_height());
            renderer_->begin_view(0.0f, 0.0f, rw, rh, 0, 0, app_w, app_h);
            render_room_pass(0.0f, 0.0f, rw, rh);
        }
    } else {
        const float rw = static_cast<float>(vm_.room_width());
        const float rh = static_cast<float>(vm_.room_height());
        cameras_.set_active_camera(cameras_.default_camera());
        renderer_->begin_view(0.0f, 0.0f, rw, rh, 0, 0, app_w, app_h);
        render_room_pass(0.0f, 0.0f, rw, rh);
    }

    renderer_->begin_display();
    (void)vm_.perform_event_all(kEvDraw, kEvDrawPost);
    if (data_->profile.is_gms2) renderer_->d3d_set_depth(0.0f);
    renderer_->composite_application_surface();
    renderer_->begin_gui(static_cast<float>(gui_width()), static_cast<float>(gui_height()));
    (void)vm_.perform_event_all(kEvDraw, kEvDrawGuiBegin);
    (void)vm_.perform_event_all(kEvDraw, kEvDrawGui);
    (void)vm_.perform_event_all(kEvDraw, kEvDrawGuiEnd);
    ui_layers_.render_ui_layers(1, 0.0f, 0.0f, static_cast<float>(gui_width()), static_cast<float>(gui_height()), *renderer_, &sequences_);

    // Optional cursor_sprite & debug virtual keys
    if (cursor_sprite_ >= 0) {
        renderer_->draw_sprite(cursor_sprite_, game_display_.cursor_subimage,
                               static_cast<float>(input_.gui_mouse_x()),
                               static_cast<float>(input_.gui_mouse_y()),
                               1.0f, 1.0f, 0.0f, 0xFFFFFFu, 1.0f);
    }
    for (const VirtualKey& vk : input_.virtual_keys()) {
        if (vk.alive && vk.visible) {
            renderer_->draw_rectangle(vk.x, vk.y, vk.x + vk.w, vk.y + vk.h, true, 0xFFFFFFu, 0xFFFFFFu, 0xFFFFFFu, 0xFFFFFFu, 0.7f);
        }
    }

    vm_.update_active_lists();

    renderer_->end_frame_and_present(window_width, window_height, true);
    game_display_.cursor_subimage = static_cast<std::int32_t>(static_cast<std::uint32_t>(game_display_.cursor_subimage) + 1);
    update_room_mouse_coords(window_width, window_height);
}

// ---------------------------------------------------------------------------
// Runtime Built-in Variables (Views, Backgrounds, Input, Time, OS, Surfaces)
// ---------------------------------------------------------------------------

void GameRuntime::register_runtime_builtin_vars() {
    auto display_var = [this]<auto Member, bool MarkScore = false>(const char* name) {
        vm_.register_builtin_var(name,
            [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
                auto& field = static_cast<GameRuntime*>(vm.user_data())->game_display_.*Member;
                if constexpr (std::is_same_v<decltype(Member), bool LegacyGameDisplay::*>) {
                    out = RValue::make_bool(field);
                } else {
                    out = RValue::make_string(field);
                }
                return true;
            },
            [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
                auto& display = static_cast<GameRuntime*>(vm.user_data())->game_display_;
                if constexpr (std::is_same_v<decltype(Member), bool LegacyGameDisplay::*>) {
                    display.*Member = val.as_int32() > 0;
                } else {
                    display.*Member = val.to_gml_string();
                }
                if constexpr (MarkScore) display.score_caption_set = true;
                return true;
            });
    };
    display_var.operator()<&LegacyGameDisplay::show_score, true>("show_score");
    display_var.operator()<&LegacyGameDisplay::show_lives>("show_lives");
    display_var.operator()<&LegacyGameDisplay::show_health>("show_health");
    display_var.operator()<&LegacyGameDisplay::score_caption>("caption_score");
    display_var.operator()<&LegacyGameDisplay::lives_caption>("caption_lives");
    display_var.operator()<&LegacyGameDisplay::health_caption>("caption_health");

    vm_.register_builtin_var("application_surface",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data());
            out = RValue::make_real(rt && rt->renderer_ ? rt->renderer_->application_surface_id()
                                                        : Renderer::kMissingApplicationSurface);
            return true;
        }, nullptr);

    vm_.register_builtin_var("view_enabled",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_bool(rt->view_enabled_); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->view_enabled_ = val.as_bool(); return true;
        });
    vm_.register_builtin_var("view_current",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->view_current_)); return true;
        }, nullptr);

#define REG_VIEW_DOUBLE(NAME, FIELD) \
    vm_.register_builtin_var(NAME, \
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) { \
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false; \
            const int vi = (idx >= 0 && idx < 8) ? idx : 0; \
            rt->cameras_.sync_camera_to_view(vi, rt->views_[static_cast<std::size_t>(vi)]); \
            out = RValue::make_real(rt->views_[static_cast<std::size_t>(vi)].FIELD); return true; \
        }, \
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) { \
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false; \
            const int vi = (idx >= 0 && idx < 8) ? idx : 0; \
            rt->cameras_.sync_camera_to_view(vi, rt->views_[static_cast<std::size_t>(vi)]); \
            rt->views_[static_cast<std::size_t>(vi)].FIELD = val.as_real(); \
            rt->cameras_.sync_view_to_camera(vi, rt->views_[static_cast<std::size_t>(vi)]); \
            return true; \
        })

    vm_.register_builtin_var("view_camera",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            const int vi = (idx >= 0 && idx < 8) ? idx : 0;
            out = RValue::make_real(static_cast<double>(rt->cameras_.view_camera(vi)));
            return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            const int vi = (idx >= 0 && idx < 8) ? idx : 0;
            rt->cameras_.set_view_camera(vi, val.as_int32());
            rt->cameras_.sync_camera_to_view(vi, rt->views_[static_cast<std::size_t>(vi)]);
            return true;
        });

    vm_.register_builtin_var("layer",
        [](Vm&, YYObjectBase* target, std::int32_t, RValue& out) {
            if (target == nullptr || target->object_kind() != ObjectKind::Instance) return false;
            out = RValue::make_real(static_cast<double>(static_cast<InstanceObject*>(target)->layer_id));
            return true;
        },
        [](Vm& vm, YYObjectBase* target, std::int32_t, const RValue& val) {
            if (target == nullptr || target->object_kind() != ObjectKind::Instance) return false;
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            auto* inst = static_cast<InstanceObject*>(target);
            const std::int32_t lid = rt->layers_.resolve_layer_arg(val);
            if (lid >= 0) {
                inst->layer_id = lid;
                rt->layers_.add_instance_to_layer(lid, inst->instance_id);
                if (const RuntimeLayer* rl = rt->layers_.get_layer(lid)) {
                    vm.set_instance_depth(inst, rl->depth);
                }
            } else {
                rt->layers_.remove_instance_from_layers(inst->instance_id);
                inst->layer_id = -1;
            }
            return true;
        }, true);

    vm_.register_builtin_var("view_visible",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_bool(rt->views_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].visible); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->views_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].visible = val.as_bool(); return true;
        });
    REG_VIEW_DOUBLE("view_xview", view_x);
    REG_VIEW_DOUBLE("view_yview", view_y);
    REG_VIEW_DOUBLE("view_wview", view_w);
    REG_VIEW_DOUBLE("view_hview", view_h);
    REG_VIEW_DOUBLE("view_xport", port_x);
    REG_VIEW_DOUBLE("view_yport", port_y);
    REG_VIEW_DOUBLE("view_wport", port_w);
    REG_VIEW_DOUBLE("view_hport", port_h);
    REG_VIEW_DOUBLE("view_hborder", hborder);
    REG_VIEW_DOUBLE("view_vborder", vborder);
    REG_VIEW_DOUBLE("view_hspeed", hspeed);
    REG_VIEW_DOUBLE("view_vspeed", vspeed);
    REG_VIEW_DOUBLE("view_angle", angle);
#undef REG_VIEW_DOUBLE

    vm_.register_builtin_var("view_object",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            const int vi = (idx >= 0 && idx < 8) ? idx : 0;
            rt->cameras_.sync_camera_to_view(vi, rt->views_[vi]);
            out = RValue::make_real(rt->views_[vi].follow_object);
            return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            const int vi = (idx >= 0 && idx < 8) ? idx : 0;
            rt->views_[vi].follow_object = val.as_int32();
            rt->cameras_.set_view_target(rt->cameras_.view_camera(vi), val.as_int32());
            return true;
        });
    vm_.register_builtin_var("view_surface_id",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->views_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].surface_id)); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->views_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].surface_id = val.as_int32(); return true;
        });

    auto get_bg_col = [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
        auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
        out = RValue::make_real(static_cast<double>(rt->bg_color_)); return true;
    };
    auto set_bg_col = [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
        auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
        rt->bg_color_ = static_cast<std::uint32_t>(val.as_int32()) & 0x00FFFFFFu; return true;
    };
    vm_.register_builtin_var("background_color", get_bg_col, set_bg_col);
    vm_.register_builtin_var("background_colour", get_bg_col, set_bg_col);

    auto get_bg_show = [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
        auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
        out = RValue::make_bool(rt->bg_show_color_); return true;
    };
    auto set_bg_show = [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
        auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
        rt->bg_show_color_ = val.as_bool(); return true;
    };
    vm_.register_builtin_var("background_showcolor", get_bg_show, set_bg_show);
    vm_.register_builtin_var("background_showcolour", get_bg_show, set_bg_show);

#define REG_BG_BOOL(NAME, FIELD) \
    vm_.register_builtin_var(NAME, \
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) { \
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false; \
            out = RValue::make_bool(rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].FIELD); return true; \
        }, \
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) { \
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false; \
            rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].FIELD = val.as_bool(); return true; \
        })
#define REG_BG_DOUBLE(NAME, FIELD) \
    vm_.register_builtin_var(NAME, \
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) { \
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false; \
            out = RValue::make_real(rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].FIELD); return true; \
        }, \
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) { \
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false; \
            rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].FIELD = val.as_real(); return true; \
        })

    REG_BG_BOOL("background_visible", visible);
    REG_BG_BOOL("background_foreground", foreground);
    REG_BG_BOOL("background_htiled", tile_x);
    REG_BG_BOOL("background_vtiled", tile_y);
    REG_BG_BOOL("background_stretched", stretch);
    REG_BG_DOUBLE("background_x", x);
    REG_BG_DOUBLE("background_y", y);
    REG_BG_DOUBLE("background_hspeed", hspeed);
    REG_BG_DOUBLE("background_vspeed", vspeed);
    REG_BG_DOUBLE("background_alpha", alpha);
    REG_BG_DOUBLE("background_xscale", xscale);
    REG_BG_DOUBLE("background_yscale", yscale);
#undef REG_BG_BOOL
#undef REG_BG_DOUBLE

    vm_.register_builtin_var("background_index",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].index)); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].index = val.as_int32(); return true;
        });
    vm_.register_builtin_var("background_blend",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].blend)); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t idx, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].blend = static_cast<std::uint32_t>(val.as_int32()) & 0x00FFFFFFu; return true;
        });
    vm_.register_builtin_var("background_width",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            const std::int32_t bgi = rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].index;
            const RuntimeBackground* rb = rt->assets_.get_background(bgi);
            out = RValue::make_real(rb ? static_cast<double>(rb->width) : 0.0); return true;
        }, nullptr);
    vm_.register_builtin_var("background_height",
        [](Vm& vm, YYObjectBase*, std::int32_t idx, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            const std::int32_t bgi = rt->backgrounds_[(idx >= 0 && idx < 8) ? static_cast<std::size_t>(idx) : 0u].index;
            const RuntimeBackground* rb = rt->assets_.get_background(bgi);
            out = RValue::make_real(rb ? static_cast<double>(rb->height) : 0.0); return true;
        }, nullptr);

    // Input built-in vars
    vm_.register_builtin_var("mouse_x",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(rt->input_.room_mouse_x()); return true;
        }, nullptr);
    vm_.register_builtin_var("mouse_y",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(rt->input_.room_mouse_y()); return true;
        }, nullptr);
    vm_.register_builtin_var("mouse_button",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->input_.mouse_button())); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->input_.set_mouse_button(val.as_int32()); return true;
        });
    vm_.register_builtin_var("mouse_lastbutton",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->input_.mouse_lastbutton())); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->input_.set_mouse_lastbutton(val.as_int32()); return true;
        });
    vm_.register_builtin_var("keyboard_key",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->input_.keyboard_key())); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->input_.set_keyboard_key(val.as_int32()); return true;
        });
    vm_.register_builtin_var("keyboard_lastkey",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->input_.keyboard_lastkey())); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->input_.set_keyboard_lastkey(val.as_int32()); return true;
        });
    vm_.register_builtin_var("keyboard_lastchar",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_string(rt->input_.keyboard_lastchar()); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->input_.set_keyboard_lastchar(val.to_gml_string()); return true;
        });
    vm_.register_builtin_var("keyboard_string",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_string(rt->input_.keyboard_string()); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->input_.set_keyboard_string(val.to_gml_string()); return true;
        });

    vm_.register_builtin_var("room_caption",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_string(rt->room_caption_); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->set_room_caption(val.to_gml_string()); return true;
        });
    vm_.register_builtin_var("cursor_sprite",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->cursor_sprite_)); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->cursor_sprite_ = val.as_int32(); return true;
        });

    // Time, Date, FPS, OS, Directories, Misc built-in vars
    vm_.register_builtin_var("current_time",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(rt->current_time_ms()); return true;
        }, nullptr);
    vm_.register_builtin_var("current_year", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(current_local_tm().tm_year + 1900); return true; }, nullptr);
    vm_.register_builtin_var("current_month", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(current_local_tm().tm_mon + 1); return true; }, nullptr);
    vm_.register_builtin_var("current_day", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(current_local_tm().tm_mday); return true; }, nullptr);
    vm_.register_builtin_var("current_weekday", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(current_local_tm().tm_wday); return true; }, nullptr);
    vm_.register_builtin_var("current_hour", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(current_local_tm().tm_hour); return true; }, nullptr);
    vm_.register_builtin_var("current_minute", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(current_local_tm().tm_min); return true; }, nullptr);
    vm_.register_builtin_var("current_second", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(current_local_tm().tm_sec); return true; }, nullptr);

    vm_.register_builtin_var("delta_time",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(rt->last_dt_seconds_ * 1000000.0); return true;
        }, nullptr);
    vm_.register_builtin_var("fps",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(rt->target_fps()); return true;
        }, nullptr);
    vm_.register_builtin_var("fps_real",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(rt->last_dt_seconds_ > 1e-6 ? (1.0 / rt->last_dt_seconds_) : 60.0); return true;
        }, nullptr);

    vm_.register_builtin_var("working_directory", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_string(""); return true; }, nullptr);
    vm_.register_builtin_var("program_directory", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_string(""); return true; }, nullptr);
    vm_.register_builtin_var("temp_directory", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_string(""); return true; }, nullptr);
    vm_.register_builtin_var("game_save_id", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_string(""); return true; }, nullptr);
    vm_.register_builtin_var("game_display_name",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data());
            out = RValue::make_string((rt && rt->data_) ? rt->data_->gen8.display_name : ""); return true;
        }, nullptr);
    vm_.register_builtin_var("game_project_name",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data());
            out = RValue::make_string((rt && rt->data_) ? rt->data_->gen8.game_name : ""); return true;
        }, nullptr);

    vm_.register_builtin_var("os_type",
        [](Vm&, YYObjectBase*, std::int32_t, RValue& out) {
#if defined(_WIN32)
            out = RValue::make_real(0.0); // os_windows
#elif defined(__APPLE__)
            out = RValue::make_real(1.0); // os_macosx
#elif defined(__EMSCRIPTEN__)
            out = RValue::make_real(0.0);
#else
            out = RValue::make_real(6.0); // os_linux
#endif
            return true;
        }, nullptr);
    vm_.register_builtin_var("os_device", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(-1.0); return true; }, nullptr);
    vm_.register_builtin_var("os_browser",
        [](Vm&, YYObjectBase*, std::int32_t, RValue& out) {
#if defined(__EMSCRIPTEN__)
            out = RValue::make_real(3.0); // browser_chrome
#else
            out = RValue::make_real(-1.0); // browser_not_a_browser
#endif
            return true;
        }, nullptr);
    vm_.register_builtin_var("os_version", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(10.0); return true; }, nullptr);
    vm_.register_builtin_var("browser_width",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data());
            const int w = (rt && rt->window_bridge_.get_width) ? rt->window_bridge_.get_width() : 960;
            out = RValue::make_real(static_cast<double>(w)); return true;
        }, nullptr);
    vm_.register_builtin_var("browser_height",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data());
            const int h = (rt && rt->window_bridge_.get_height) ? rt->window_bridge_.get_height() : 540;
            out = RValue::make_real(static_cast<double>(h)); return true;
        }, nullptr);
    vm_.register_builtin_var("webgl_enabled", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_bool(true); return true; }, nullptr);
    vm_.register_builtin_var("display_aa", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(0.0); return true; }, nullptr);

    vm_.register_builtin_var("event_type",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            const CallFrame* cf = vm.current_frame();
            out = RValue::make_real(cf ? static_cast<double>(cf->event_type) : 0.0); return true;
        }, nullptr);
    vm_.register_builtin_var("event_number",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            const CallFrame* cf = vm.current_frame();
            out = RValue::make_real(cf ? static_cast<double>(cf->event_subtype) : 0.0); return true;
        }, nullptr);
    vm_.register_builtin_var("event_object",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            const CallFrame* cf = vm.current_frame();
            out = RValue::make_real(cf ? static_cast<double>(cf->event_owner_obj) : -1.0); return true;
        }, nullptr);
    vm_.register_builtin_var("event_action", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(0.0); return true; }, nullptr);

    vm_.register_builtin_var("transition_kind",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->transition_kind_)); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->transition_kind_ = val.as_int32(); return true;
        });
    vm_.register_builtin_var("transition_steps",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->transition_steps_)); return true;
        },
        [](Vm& vm, YYObjectBase*, std::int32_t, const RValue& val) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            rt->transition_steps_ = val.as_int32(); return true;
        });
    vm_.register_builtin_var("event_data",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data());
            if (!rt) return false;
            out = RValue::make_real(rt->event_data_); return true;
        }, nullptr);
    vm_.register_builtin_var("async_load",
        [](Vm& vm, YYObjectBase*, std::int32_t, RValue& out) {
            auto* rt = static_cast<GameRuntime*>(vm.user_data()); if (!rt) return false;
            out = RValue::make_real(static_cast<double>(rt->async_load_)); return true;
        }, nullptr);
    vm_.register_builtin_var("gamemaker_version", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(1400.0); return true; }, nullptr);
    vm_.register_builtin_var("gamemaker_registered", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_bool(true); return true; }, nullptr);
    vm_.register_builtin_var("gamemaker_pro", [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_bool(true); return true; }, nullptr);
}

} // namespace gms
