#include "runtime/game_save.h"

#include <unordered_set>

namespace gms {

namespace {

template <typename T>
void room_real(SaveArchive& ar, T& value) {
    if (ar.version == 540) ar.f64(value);
    else ar.f32(value);
}

void expect_i32(SaveArchive& ar, std::int32_t expected) {
    auto value = expected;
    ar.i32(value);
    if (value != expected) ar.fail();
}

void save_background(SaveArchive& ar, ActiveBackground& bg) {
    ar.i32(bg.visible);
    ar.i32(bg.foreground);
    ar.i32(bg.index);
    room_real(ar, bg.x);
    room_real(ar, bg.y);
    ar.i32(bg.tile_x);
    ar.i32(bg.tile_y);
    if (ar.version == 540) {
        room_real(ar, bg.xscale);
        room_real(ar, bg.yscale);
    }
    room_real(ar, bg.hspeed);
    room_real(ar, bg.vspeed);
    if (ar.version != 540) {
        room_real(ar, bg.xscale);
        room_real(ar, bg.yscale);
    }
    ar.u32(bg.blend);
    room_real(ar, bg.alpha);
}

void save_view(SaveArchive& ar, ActiveView& view) {
    ar.i32(view.visible);
    ar.i32(view.view_x);
    ar.i32(view.view_y);
    ar.i32(view.view_w);
    ar.i32(view.view_h);
    ar.i32(view.port_x);
    ar.i32(view.port_y);
    ar.i32(view.port_w);
    ar.i32(view.port_h);
    room_real(ar, view.angle);
    ar.i32(view.hborder);
    ar.i32(view.vborder);
    ar.i32(view.hspeed);
    ar.i32(view.vspeed);
    ar.i32(view.follow_object);
    if (ar.version != 540) ar.i32(view.surface_id);
}

void save_tile(SaveArchive& ar, RuntimeTile& item) {
    RoomTile& tile = item.tile;
    room_real(ar, tile.x);
    room_real(ar, tile.y);
    ar.i32(tile.asset_id);
    ar.i32(tile.src_x);
    ar.i32(tile.src_y);
    ar.i32(tile.width);
    ar.i32(tile.height);
    room_real(ar, tile.depth);
    ar.i32(item.id);
    room_real(ar, tile.scale_x);
    room_real(ar, tile.scale_y);
    std::uint32_t blend = tile.color & 0x00ffffffu;
    ar.u32(blend);
    room_real(ar, item.alpha);
    ar.i32(item.visible);
    if (ar.reading() && ar.good()) {
        if (!std::isfinite(item.alpha) || !std::isfinite(tile.depth)) {
            ar.fail();
            return;
        }
        tile.instance_id = static_cast<std::uint32_t>(item.id);
        tile.color = blend & 0x00ffffffu;
        item.set_alpha(item.alpha);
    }
}

} // namespace

void save_room_layout(SaveArchive& ar, SavedRoom& room) {
    if (ar.version == 540) expect_i32(ar, 540);
    ar.string(room.caption);
    ar.i32(room.width);
    ar.i32(room.height);
    ar.i32(room.speed);
    ar.i32(room.persistent);
    ar.u32(room.color);
    ar.i32(room.show_color);
    ar.string(room.code);
    if (ar.version == 540) expect_i32(ar, static_cast<std::int32_t>(room.backgrounds.size()));
    for (auto& bg : room.backgrounds) save_background(ar, bg);
    ar.i32(room.view_enabled);
    if (ar.version == 540) expect_i32(ar, static_cast<std::int32_t>(room.views.size()));
    for (auto& view : room.views) save_view(ar, view);
}

void save_room_tiles(SaveArchive& ar, SavedRoom& room) {
    if (!ar.reading()) {
        const auto live = std::count_if(room.tiles.begin(), room.tiles.end(),
                                        [](const RuntimeTile& tile) { return tile.alive; });
        ar.count(static_cast<std::size_t>(live));
        for (auto& tile : room.tiles) {
            if (tile.alive) save_tile(ar, tile);
        }
        return;
    }

    const auto count = ar.count(0, ar.version == 540 ? 80u : 56u);
    if (!ar.good()) return;
    room.tiles.resize(static_cast<std::size_t>(count));
    std::unordered_set<std::int32_t> tile_ids;
    for (auto& tile : room.tiles) {
        save_tile(ar, tile);
        if (!ar.good() || !tile_ids.insert(tile.id).second) {
            ar.fail();
            return;
        }
    }
}

void save_virtual_keys(SaveArchive& ar, std::vector<VirtualKey>& keys) {
    expect_i32(ar, ar.version);
    // The native runtime allocates and stores all 128 slots, including unused ones.
    const auto count = ar.count(InputState::kMaxVirtualKeys, 44u);
    if (!ar.good() || count != static_cast<std::int32_t>(InputState::kMaxVirtualKeys) ||
        keys.size() > InputState::kMaxVirtualKeys) {
        ar.fail();
        return;
    }
    if (ar.reading()) keys.resize(static_cast<std::size_t>(count));
    for (std::int32_t i = 0; i < count && ar.good(); ++i) {
        VirtualKey empty{};
        empty.alive = false;
        VirtualKey& key = static_cast<std::size_t>(i) < keys.size() ? keys[static_cast<std::size_t>(i)] : empty;
        std::int16_t flags = (key.alive ? 1 : 0) | (key.visible ? 2 : 0);
        auto index = static_cast<std::int16_t>(i);
        ar.i16(flags);
        ar.i16(index);
        if (index != i) {
            ar.fail();
            return;
        }
        ar.i32(key.x);
        ar.i32(key.y);
        auto x2 = key.x + key.w;
        auto y2 = key.y + key.h;
        ar.i32(x2);
        ar.i32(y2);
        ar.i32(key.w);
        ar.i32(key.h);
        ar.i32(key.u);
        ar.i32(key.v);
        ar.i32(key.keycode);
        ar.i32(key.button);
        if (ar.reading()) {
            key.id = index + 1;
            key.alive = (flags & 1) != 0;
            key.visible = (flags & 2) != 0;
            key.was_down = false;
        }
    }
}

} // namespace gms
