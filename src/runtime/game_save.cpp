#include "runtime/game_save.h"

#include "platform/vfs.h"

#include <unordered_set>

namespace gms {

void SaveArchive::string(std::string& value) {
    if (!good()) return;
    if (version == 540) {
        const auto length = count(value.size());
        if (!good()) return;
        if (reading()) {
            value.assign(reinterpret_cast<const char*>(input_.data()), length);
            input_ = input_.subspan(length);
        } else {
            output_->insert(output_->end(), value.begin(), value.end());
        }
    } else if (reading()) {
        const auto end = std::find(input_.begin(), input_.end(), 0);
        if (end == input_.end()) { fail(); return; }
        const auto n = static_cast<std::size_t>(end - input_.begin());
        value.assign(reinterpret_cast<const char*>(input_.data()), n);
        input_ = input_.subspan(n + 1);
    } else {
        const auto n = value.find('\0');
        output_->insert(output_->end(), value.begin(), n == std::string::npos ? value.end() : value.begin() + n);
        output_->push_back(0);
    }
}

std::int32_t SaveArchive::count(std::size_t writing_count, std::size_t min_bytes) {
    if (!reading() && writing_count > INT32_MAX) fail();
    std::int32_t n = reading() ? 0 : static_cast<std::int32_t>(writing_count);
    i32(n);
    if (n < 0 || (reading() && min_bytes && static_cast<std::size_t>(n) > remaining() / min_bytes)) fail();
    return good() ? n : 0;
}

namespace {

struct SavedGameHeader {
    std::uint32_t game_id = 0;
    std::int32_t room = -1, pending_room = -1, transition = 0;
    double score = 0, lives = -1, health = 100;
    std::int32_t cursor = -1, last_instance = 100000, last_tile = 10000000;
    LegacyGameDisplay display;
};

void save_header(SaveArchive& ar, SavedGameHeader& header, const GameData& data) {
    ar.wad_version = data.profile.wad_version;
    const std::int32_t expected = ar.wad_version <= 12 ? 540 : ar.wad_version == 13 ? 850 : 851;
    ar.version = expected;
    ar.i32(ar.version);
    ar.u32(header.game_id);
    if (ar.version != expected || header.game_id != data.gen8.game_id) { ar.fail(); return; }
    ar.i32(header.room);
    if (ar.version != 540) ar.i32(header.pending_room);
    ar.i32(header.transition);
    ar.i32(header.score);
    LegacyGameDisplay& display = header.display;
    if (ar.version != 540) {
        ar.i32(display.show_score);
        ar.i32(display.score_caption_set);
        ar.string(display.score_caption);
    }
    ar.i32(header.lives);
    if (ar.version != 540) {
        ar.i32(display.show_lives);
        ar.string(display.lives_caption);
    }
    ar.f64(header.health);
    if (ar.version != 540) {
        ar.i32(display.show_health);
        ar.string(display.health_caption);
    }
    ar.i32(header.cursor);
    ar.i32(display.cursor_subimage);
    ar.i32(display.draw_automatic);
}

void room_data(SaveArchive& ar, Vm& vm, SavedRoom& room) {
    save_room_layout(ar, room);
    if (ar.version != 540) save_room_tiles(ar, room);
    std::unordered_set<std::int32_t> ids;
    for (const bool active : {true, false}) {
        const auto n = ar.count(std::count_if(room.instances.begin(), room.instances.end(),
            [active](const auto& p) { return p->active == active; }), 4);
        if (ar.reading()) {
            for (std::int32_t i = 0; i < n && ar.good(); ++i) {
                InstanceHandle inst(vm.heap().alloc_instance());
                inst->add_ref();
                save_instance(ar, vm, *inst);
                if (inst->instance_id < 0 || vm.object_info(inst->object_index) == nullptr ||
                    !ids.insert(inst->instance_id).second) {
                    ar.fail();
                    return;
                }
                inst->active = active;
                room.instances.push_back(std::move(inst));
            }
        } else {
            for (auto& inst : room.instances) {
                if (inst->active == active) save_instance(ar, vm, *inst);
            }
        }
    }
    if (ar.version == 540) save_room_tiles(ar, room);
}

} // namespace

SavedRoom GameRuntime::capture_room() const {
    SavedRoom room;
    room.caption = room_caption_;
    // Compiled room code lives in the WAD; IBuffer uses a sentinel for its null source string.
    if (data_->profile.wad_version >= 13) room.code = "\x04";
    room.width = static_cast<std::int32_t>(vm_.room_width());
    room.height = static_cast<std::int32_t>(vm_.room_height());
    room.speed = static_cast<std::int32_t>(vm_.room_speed());
    room.persistent = vm_.room_persistent();
    room.show_color = bg_show_color_;
    room.color = bg_color_;
    room.view_enabled = view_enabled_;
    room.views = views_;
    room.backgrounds = backgrounds_;
    for (auto& bg : room.backgrounds) {
        if (!bg.stretch) continue;
        if (const auto* asset = assets_.get_background(bg.index); asset && asset->width && asset->height) {
            bg.xscale = static_cast<double>(room.width) / asset->width;
            bg.yscale = static_cast<double>(room.height) / asset->height;
            bg.stretch = false;
        }
    }
    for (const auto& tile : room_tiles_) if (tile.alive) room.tiles.push_back(tile);
    return room;
}

void GameRuntime::apply_room_state(SavedRoom room) {
    set_room_caption(std::move(room.caption));
    bg_show_color_ = room.show_color;
    bg_color_ = room.color;
    view_enabled_ = room.view_enabled;
    views_ = room.views;
    for (int i = 0; i < static_cast<int>(views_.size()); ++i) {
        cameras_.sync_view_to_camera(i, views_[i]);
    }
    backgrounds_ = room.backgrounds;
    room_tiles_ = std::move(room.tiles);
    tile_id_to_slot_.clear();
    for (std::size_t i = 0; i < room_tiles_.size(); ++i) tile_id_to_slot_[room_tiles_[i].id] = i;
    vm_.restore_room_state(room.width, room.height, room.speed, room.persistent, std::move(room.instances));
    if (physics_.has_world()) {
        for (const auto& inst : vm_.instances()) {
            if (inst && !inst->destroyed && !physics_.has_body(inst->instance_id)) {
                physics_.build_object_body(*inst);
            }
        }
    }
}

Status GameRuntime::save_game(std::string_view filename) {
    if (!data_ || !vfs_ || vm_.current_room() < 0) return Error::make(ErrorCode::VmError, "No active game to save");
    if (data_->profile.is_gms2) return Error::make(ErrorCode::UnsupportedVersion, "GMS2 layer saves are unsupported");

    SavedGameHeader header;
    header.game_id = data_->gen8.game_id;
    header.room = vm_.current_room();
    header.pending_room = vm_.pending_room_goto();
    header.transition = transition_kind_;
    header.score = vm_.score();
    header.lives = vm_.lives();
    header.health = vm_.health();
    header.cursor = cursor_sprite_;
    header.display = game_display_;
    header.last_instance = static_cast<std::int32_t>(vm_.next_instance_id() - 1);
    header.last_tile = next_tile_id_ - 1;
    std::vector<std::uint8_t> bytes;
    SaveArchive ar(bytes);
    save_header(ar, header, *data_);
    save_global_variables(ar, vm_, vm_.global_scope());
    SavedRoom current = capture_room();
    // The native active list is written in ascending depth and keeps insertion order for ties.
    std::unordered_set<InstanceObject*> written;
    const auto& active = vm_.depth_ordered_instances();
    for (auto it = active.rbegin(); it != active.rend(); ++it) {
        InstanceObject* inst = *it;
        if (!inst->active || inst->destroyed) continue;
        inst->add_ref();
        current.instances.emplace_back(inst);
        written.insert(inst);
    }
    for (const auto& inst : vm_.instances()) {
        if (inst->destroyed || written.contains(inst.get())) continue;
        inst->add_ref();
        current.instances.emplace_back(inst.get());
    }
    const auto rooms = ar.count(data_->rooms.size(), 4);
    if (ar.version != 540) { ar.i32(header.last_instance); ar.i32(header.last_tile); }
    for (std::int32_t i = 0; i < rooms && ar.good(); ++i) {
        auto stored = suspended_rooms_.find(i);
        bool present = i == header.room || stored != suspended_rooms_.end();
        ar.i32(present);
        if (present) {
            if (ar.version != 540 && data_->rooms[i].physics_world) {
                return Error::make(ErrorCode::VmError, "game_save unavailable for rooms using physics");
            }
            room_data(ar, vm_, i == header.room ? current : stored->second);
        }
    }
    if (ar.version == 540) { ar.i32(header.last_instance); ar.i32(header.last_tile); }
    if (ar.version >= 851) {
        auto keys = input_.virtual_keys();
        save_virtual_keys(ar, keys);
    }
    if (!ar.good()) return Error::make(ErrorCode::InvalidFormat, "Game state cannot be represented in this save version");
    return vfs_->write_save_file(filename, bytes);
}

Status GameRuntime::queue_game_load(std::string_view filename, bool dnd_action) {
    if (!data_ || !vfs_) return Error::make(ErrorCode::VmError, "No active game to load");
    if (data_->profile.is_gms2) return Error::make(ErrorCode::UnsupportedVersion, "GMS2 layer saves are unsupported");
    if (pending_game_load_) return Error::make(ErrorCode::VmError, "A game load is already queued");
    if (data_->profile.wad_version <= 12) {
        if (!dnd_action && !vfs_->sandbox_exists(filename)) return Error::make(ErrorCode::NotFound, "Save file not found");
        legacy_load_name_ = filename;
        vm_.request_room_goto(-300);
        return Status::ok_result();
    }
    auto bytes = vfs_->read_sandbox_file(filename);
    if (!bytes) return bytes.error();
    pending_game_load_ = std::move(bytes.value());
    return Status::ok_result();
}

Status GameRuntime::apply_game_load(std::span<const std::uint8_t> bytes) {
    SaveArchive ar(bytes);
    SavedGameHeader header;
    header.display = game_display_; // v540 only stores the cursor and automatic drawing fields.
    save_header(ar, header, *data_);
    GlobalScope globals(&vm_.heap());
    if (ar.good()) save_global_variables(ar, vm_, globals);
    const auto rooms = ar.count(0, 4);
    if (header.room < 0 || header.room >= rooms || static_cast<std::size_t>(rooms) > data_->rooms.size()) ar.fail();
    if (ar.version != 540) { ar.i32(header.last_instance); ar.i32(header.last_tile); }
    std::unordered_map<std::int32_t, SavedRoom> loaded;
    for (std::int32_t i = 0; i < rooms && ar.good(); ++i) {
        bool present = false;
        ar.i32(present);
        if (present) room_data(ar, vm_, loaded[i]);
    }
    if (ar.version == 540) { ar.i32(header.last_instance); ar.i32(header.last_tile); }
    std::vector<VirtualKey> keys;
    if (ar.good() && ar.version >= 851) save_virtual_keys(ar, keys);
    for (const auto& [id, room] : loaded) {
        for (const auto& inst : room.instances) header.last_instance = std::max(header.last_instance, inst->instance_id);
        for (const auto& tile : room.tiles) header.last_tile = std::max(header.last_tile, tile.id);
    }
    if (!ar.good() || !loaded.contains(header.room) || header.last_tile == INT32_MAX ||
        header.last_tile < 0 || header.last_instance < 0) {
        return Error::make(ErrorCode::InvalidFormat, "Invalid or incompatible game save");
    }
    // Apply only after every section has decoded, outside any event callback.
    suspended_rooms_ = std::move(loaded);
    auto current = suspended_rooms_.extract(header.room);
    vm_.restore_game_state(header.room, header.pending_room, header.last_instance,
                           header.score, header.lives, header.health, globals);
    on_room_loaded(header.room);
    apply_room_state(std::move(current.mapped()));
    next_tile_id_ = header.last_tile + 1;
    transition_kind_ = ar.version == 540 ? 0 : header.transition;
    cursor_sprite_ = header.cursor;
    game_display_ = std::move(header.display);
    if (ar.version >= 851) input_.restore_virtual_keys(std::move(keys));
    return Status::ok_result();
}

std::vector<std::uint8_t> GameRuntime::capture_save_bytes() {
    if (!data_ || data_->profile.is_gms2) return {};
    SavedGameHeader header;
    header.game_id = data_->gen8.game_id;
    header.room = vm_.current_room();
    header.pending_room = vm_.pending_room_goto();
    header.transition = transition_kind_;
    header.score = vm_.score();
    header.lives = vm_.lives();
    header.health = vm_.health();
    header.cursor = cursor_sprite_;
    header.display = game_display_;
    header.last_instance = static_cast<std::int32_t>(vm_.next_instance_id() - 1);
    header.last_tile = next_tile_id_ - 1;
    std::vector<std::uint8_t> bytes;
    SaveArchive ar(bytes);
    save_header(ar, header, *data_);
    save_global_variables(ar, vm_, vm_.global_scope());
    SavedRoom current = capture_room();
    std::unordered_set<InstanceObject*> written;
    const auto& active = vm_.depth_ordered_instances();
    for (auto it = active.rbegin(); it != active.rend(); ++it) {
        InstanceObject* inst = *it;
        if (!inst->active || inst->destroyed) continue;
        inst->add_ref();
        current.instances.emplace_back(inst);
        written.insert(inst);
    }
    for (const auto& inst : vm_.instances()) {
        if (inst->destroyed || written.contains(inst.get())) continue;
        inst->add_ref();
        current.instances.emplace_back(inst.get());
    }
    const auto rooms = ar.count(data_->rooms.size(), 4);
    if (ar.version != 540) { ar.i32(header.last_instance); ar.i32(header.last_tile); }
    for (std::int32_t i = 0; i < rooms && ar.good(); ++i) {
        auto stored = suspended_rooms_.find(i);
        bool present = i == header.room || stored != suspended_rooms_.end();
        ar.i32(present);
        if (present) {
            room_data(ar, vm_, i == header.room ? current : stored->second);
        }
    }
    if (ar.version == 540) { ar.i32(header.last_instance); ar.i32(header.last_tile); }
    if (ar.version >= 851) {
        auto keys = input_.virtual_keys();
        save_virtual_keys(ar, keys);
    }
    return ar.good() ? bytes : std::vector<std::uint8_t>{};
}

Status GameRuntime::queue_game_load_bytes(std::vector<std::uint8_t> bytes) {
    if (!data_ || data_->profile.is_gms2 || bytes.empty()) {
        return Error::make(ErrorCode::VmError, "Invalid game load buffer");
    }
    pending_game_load_ = std::move(bytes);
    return Status::ok_result();
}

} // namespace gms
