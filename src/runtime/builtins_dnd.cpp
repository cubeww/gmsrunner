#include "runtime/builtins_dnd.h"

#include "core/log.h"
#include "platform/vfs.h"
#include "runtime/game_runtime.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

inline InstanceObject* as_inst(YYObjectBase* obj) noexcept {
    return (obj != nullptr && obj->object_kind() == ObjectKind::Instance)
        ? static_cast<InstanceObject*>(obj) : nullptr;
}

inline void sync_polar_from_hv(InstanceObject& inst) noexcept {
    inst.speed = std::hypot(inst.hspeed, inst.vspeed);
    if (inst.speed > 0.0) {
        double d = std::atan2(-inst.vspeed, inst.hspeed) * 180.0 / kPi;
        if (d < 0.0) d += 360.0;
        inst.direction = d;
    }
}

inline void sync_hv_from_polar(InstanceObject& inst) noexcept {
    const double rad = inst.direction * kPi / 180.0;
    inst.hspeed = inst.speed * std::cos(rad);
    inst.vspeed = -inst.speed * std::sin(rad);
}

inline bool dnd_compare(double lhs, double rhs, int op) noexcept {
    switch (op) {
        case 0: return std::abs(lhs - rhs) < 1e-5;
        case 1: return lhs < rhs;
        case 2: return lhs > rhs;
        case 3: return lhs <= rhs;
        case 4: return lhs >= rhs;
        default: return std::abs(lhs - rhs) < 1e-5;
    }
}

// Classic GM DnD 16-color palette (BGR 24-bit) used by action_draw_health.
inline std::uint32_t dnd_palette_bgr(int idx) noexcept {
    static constexpr std::uint32_t kPal[16] = {
        0x000000u, // black
        0x808080u, // gray
        0xC0C0C0u, // silver
        0xFFFFFFu, // white
        0x000080u, // maroon
        0x008000u, // green
        0x008080u, // olive
        0x800000u, // navy
        0x800080u, // purple
        0x808000u, // teal
        0x0000FFu, // red
        0x00FF00u, // lime
        0x00FFFFu, // yellow
        0xFF0000u, // blue
        0xFF00FFu, // fuchsia
        0xFFFF00u, // aqua
    };
    return (idx >= 0 && idx < 16) ? kPal[idx] : 0x000000u;
}

inline std::int32_t ensure_dnd_part_syst(GameRuntime& r) {
    if (r.dnd_part_syst() < 0 || !r.particles().system_exists(r.dnd_part_syst())) {
        r.dnd_part_syst() = r.particles().system_create();
    }
    return r.dnd_part_syst();
}

inline std::int32_t ensure_dnd_part_type(GameRuntime& r, int slot) {
    (void)ensure_dnd_part_syst(r);
    const std::size_t idx = static_cast<std::size_t>(std::clamp(slot, 0, 15));
    if (r.dnd_part_types()[idx] < 0 || !r.particles().type_exists(r.dnd_part_types()[idx])) {
        r.dnd_part_types()[idx] = r.particles().type_create();
    }
    return r.dnd_part_types()[idx];
}

} // namespace

void register_dnd_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // Inheritance, Objects & Instances
    // =========================================================================
    vm.register_builtin("action_inherited", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        (void)v.perform_inherited_event();
        return RValue::make_undefined();
    });

    vm.register_builtin("action_change_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            (void)v.change_instance(inst, a[0].as_int32(), a[1].as_bool());
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_create_object_motion", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_undefined();
        double x = a[1].as_real(), y = a[2].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        if (InstanceObject* ni = v.create_instance(x, y, a[0].as_int32(), -1, false)) {
            ni->speed = a[3].as_real();
            ni->direction = a[4].as_real();
            sync_hv_from_polar(*ni);
            if (v.game_data().profile.is_gms2) (void)v.perform_event_on_instance(ni, ni, 14, 0);
            if (!ni->destroyed) (void)v.perform_event_on_instance(ni, ni, 0, 0);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_create_object_random", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 6u) return RValue::make_undefined();
        std::int32_t valid[4];
        int count = 0;
        for (int i = 0; i < 4; ++i) {
            const std::int32_t obj = a[i].as_int32();
            if (v.object_info(obj) != nullptr) valid[count++] = obj;
        }
        if (count == 0) return RValue::make_undefined();
        std::uniform_int_distribution<int> dist(0, count - 1);
        const std::int32_t chosen = valid[dist(r->rng())];
        double x = a[4].as_real(), y = a[5].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        (void)v.create_instance(x, y, chosen);
        return RValue::make_undefined();
    });

    vm.register_builtin("action_kill_position", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_undefined();
        double x = a[0].as_real(), y = a[1].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        std::vector<InstanceObject*> hits;
        v.for_each_matching_instance(-3, [&](InstanceObject* cand) {
            if (r->collision().point_collides_instance(x, y, *cand, true)) hits.push_back(cand);
            return true;
        });
        for (InstanceObject* h : hits) (void)v.destroy_instance(h, true);
        return RValue::make_undefined();
    });

    // =========================================================================
    // Movement, Collisions, Paths & Timelines
    // =========================================================================
    vm.register_builtin("action_move_point", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* inst = as_inst(self);
        if (r && inst && n >= 3u) {
            double tx = a[0].as_real(), ty = a[1].as_real();
            if (r->action_relative()) { tx += inst->x; ty += inst->y; }
            const double dx = tx - inst->x, dy = ty - inst->y;
            const double len = std::hypot(dx, dy);
            const double spd = a[2].as_real();
            if (len > 1e-9) {
                double deg = std::atan2(-dy, dx) * 180.0 / kPi;
                if (deg < 0.0) deg += 360.0;
                inst->direction = deg;
                inst->speed = spd;
                sync_hv_from_polar(*inst);
            } else {
                inst->speed = 0.0; inst->hspeed = 0.0; inst->vspeed = 0.0;
            }
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_move_contact", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* inst = as_inst(self);
        if (r && inst && n >= 3u) {
            const bool solid_only = !a[2].as_bool();
            r->collision().move_contact(*inst, a[0].as_real(), a[1].as_real(), solid_only);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_move_random", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* inst = as_inst(self);
        if (r && inst && n >= 2u) {
            const double hsnap = a[0].as_real(), vsnap = a[1].as_real();
            std::uniform_real_distribution<double> ux(0.0, std::max(1.0, v.room_width()));
            std::uniform_real_distribution<double> uy(0.0, std::max(1.0, v.room_height()));
            for (int tries = 0; tries < 100; ++tries) {
                double nx = ux(r->rng()), ny = uy(r->rng());
                if (hsnap > 0.0) nx = std::floor(nx / hsnap) * hsnap;
                if (vsnap > 0.0) ny = std::floor(ny / vsnap) * vsnap;
                if (r->collision().instance_place_at(*inst, nx, ny, -3, true) == nullptr) {
                    inst->x = nx; inst->y = ny; inst->mark_bbox_dirty();
                    break;
                }
            }
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_set_hspeed", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 1u) {
            inst->hspeed = r->action_relative() ? (inst->hspeed + a[0].as_real()) : a[0].as_real();
            sync_polar_from_hv(*inst);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_set_vspeed", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 1u) {
            inst->vspeed = r->action_relative() ? (inst->vspeed + a[0].as_real()) : a[0].as_real();
            sync_polar_from_hv(*inst);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_set_motion", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 2u) {
            const double dir = a[0].as_real(), spd = a[1].as_real();
            if (r->action_relative()) {
                const double rad = dir * kPi / 180.0;
                inst->hspeed += spd * std::cos(rad);
                inst->vspeed -= spd * std::sin(rad);
                sync_polar_from_hv(*inst);
            } else {
                inst->direction = dir;
                inst->speed = spd;
                sync_hv_from_polar(*inst);
            }
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_set_gravity", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 2u) {
            if (r->action_relative()) {
                inst->gravity_direction += a[0].as_real();
                inst->gravity += a[1].as_real();
            } else {
                inst->gravity_direction = a[0].as_real();
                inst->gravity = a[1].as_real();
            }
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_set_friction", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 1u) {
            inst->friction = r->action_relative() ? (inst->friction + a[0].as_real()) : a[0].as_real();
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_bounce", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 2u) {
            const bool adv = a[0].as_bool();
            const bool solid_only = !a[1].as_bool();
            r->collision().move_bounce(*inst, solid_only, adv);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_snap", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            CollisionEngine::move_snap(*inst, a[0].as_real(), a[1].as_real());
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_wrap", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 1u) {
            const int dir = a[0].as_int32(); // 0=hor, 1=vert, 2=both
            const bool hor = (dir == 0 || dir == 2);
            const bool vert = (dir == 1 || dir == 2);
            CollisionEngine::move_wrap(*inst, hor, vert, 0.0, v.room_width(), v.room_height());
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_linear_step", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 4u) {
            double gx = a[0].as_real(), gy = a[1].as_real();
            if (r->action_relative()) { gx += inst->x; gy += inst->y; }
            (void)r->mp().linear_step(*inst, gx, gy, a[2].as_real(), a[3].as_bool());
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_potential_step", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 4u) {
            double gx = a[0].as_real(), gy = a[1].as_real();
            if (r->action_relative()) { gx += inst->x; gy += inst->y; }
            (void)r->mp().potential_step(*inst, gx, gy, a[2].as_real(), a[3].as_bool());
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_path", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 4u) {
            // action_path(path, speed, endact, relative) -> path_start takes `absolute = !relative`
            const bool absolute = !a[3].as_bool();
            r->paths().start_instance_path(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_int32(), absolute);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_path_end", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) if (auto* inst = as_inst(self)) r->paths().end_instance_path(*inst);
        return RValue::make_undefined();
    });
    vm.register_builtin("action_path_position", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 1u) {
            inst->path_position = r->action_relative() ? (inst->path_position + a[0].as_real()) : a[0].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_path_speed", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 1u) {
            inst->path_speed = r->action_relative() ? (inst->path_speed + a[0].as_real()) : a[0].as_real();
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_set_timeline", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            inst->timeline_index = a[0].as_int32();
            inst->timeline_position = a[1].as_real();
            inst->timeline_running = true;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_timeline_set", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 4u) {
            inst->timeline_index = a[0].as_int32();
            inst->timeline_position = a[1].as_real();
            inst->timeline_running = (a[2].as_int32() == 0);
            inst->timeline_loop = (a[3].as_int32() == 1);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_timeline_start", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* inst = as_inst(self)) inst->timeline_running = true;
        return RValue::make_undefined();
    });
    vm.register_builtin("action_timeline_pause", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* inst = as_inst(self)) inst->timeline_running = false;
        return RValue::make_undefined();
    });
    vm.register_builtin("action_timeline_stop", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* inst = as_inst(self)) { inst->timeline_running = false; inst->timeline_position = 0.0; }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_set_timeline_position", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 1u) {
            inst->timeline_position = r->action_relative() ? (inst->timeline_position + a[0].as_real()) : a[0].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_set_timeline_speed", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (r && inst && n >= 1u) {
            inst->timeline_speed = r->action_relative() ? (inst->timeline_speed + a[0].as_real()) : a[0].as_real();
        }
        return RValue::make_undefined();
    });

    // =========================================================================
    // Audio, Sprite Transform/Color, Cursor, Fullscreen & Captions
    // =========================================================================
    vm.register_builtin("action_end_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().stop_sound(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("action_if_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().is_playing(a[0].as_int32()));
    });

    vm.register_builtin("action_set_sprite", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            inst->sprite_index = a[0].as_int32();
            const double sc = a[1].as_real();
            if (sc > 0.0) { inst->image_xscale = sc; inst->image_yscale = sc; }
            inst->mark_bbox_dirty();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_sprite_transform", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 4u) {
            double sx = a[0].as_real(), sy = a[1].as_real();
            const double ang = a[2].as_real();
            const int mirror = a[3].as_int32(); // 0=none, 1=flip H, 2=flip V, 3=both
            if (mirror == 1 || mirror == 3) sx = -sx;
            if (mirror == 2 || mirror == 3) sy = -sy;
            inst->image_xscale = sx;
            inst->image_yscale = sy;
            inst->image_angle = ang;
            inst->mark_bbox_dirty();
        }
        return RValue::make_undefined();
    });
    auto fn_spr_col = [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            inst->image_blend = static_cast<std::uint32_t>(a[0].as_int32()) & 0xFFFFFFu;
            inst->image_alpha = static_cast<float>(a[1].as_real());
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("action_sprite_color", fn_spr_col);
    vm.register_builtin("action_sprite_colour", fn_spr_col);

    vm.register_builtin("action_set_cursor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->set_cursor_sprite(a[0].as_int32());
            if (r->window_bridge().set_cursor_visible) {
                r->window_bridge().set_cursor_visible(a[1].as_int32() > 0);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_fullscreen", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u && r->window_bridge().set_fullscreen) {
            const int mode = a[0].as_int32();
            if (mode == 0 && r->window_bridge().is_fullscreen) {
                r->window_bridge().set_fullscreen(!r->window_bridge().is_fullscreen());
            } else {
                r->window_bridge().set_fullscreen(mode == 2);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_set_caption", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6) {
            auto& display = r->legacy_display();
            display.score_caption_set = true;
            display.show_score = a[0].as_bool();
            display.score_caption = a[1].to_gml_string();
            display.show_lives = a[2].as_bool();
            display.lives_caption = a[3].to_gml_string();
            display.show_health = a[4].as_bool();
            display.health_caption = a[5].to_gml_string();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_colour", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->set_draw_color(static_cast<std::uint32_t>(a[0].as_int32()) & 0xFFFFFFu);
        return RValue::make_undefined();
    });

    // =========================================================================
    // Conditional Checks (action_if_*)
    // =========================================================================
    vm.register_builtin("action_if", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].as_bool());
    });
    vm.register_builtin("action_if_empty", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (!r || !inst || n < 3u) return RValue::make_bool(true);
        double x = a[0].as_real(), y = a[1].as_real();
        if (r->action_relative()) { x += inst->x; y += inst->y; }
        const bool solid_only = (a[2].as_int32() == 0);
        return RValue::make_bool(r->collision().instance_place_at(*inst, x, y, -3, solid_only) == nullptr);
    });
    vm.register_builtin("action_if_collision", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (!r || !inst || n < 3u) return RValue::make_bool(false);
        double x = a[0].as_real(), y = a[1].as_real();
        if (r->action_relative()) { x += inst->x; y += inst->y; }
        const bool solid_only = (a[2].as_int32() == 0);
        return RValue::make_bool(r->collision().instance_place_at(*inst, x, y, -3, solid_only) != nullptr);
    });
    vm.register_builtin("action_if_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (!r || !inst || n < 3u) return RValue::make_bool(false);
        double x = a[1].as_real(), y = a[2].as_real();
        if (r->action_relative()) { x += inst->x; y += inst->y; }
        return RValue::make_bool(r->collision().instance_place_at(*inst, x, y, a[0].as_int32(), false) != nullptr);
    });
    vm.register_builtin("action_if_health", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 2u && dnd_compare(v.health(), a[0].as_real(), a[1].as_int32()));
    });
    vm.register_builtin("action_if_life", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 2u && dnd_compare(v.lives(), a[0].as_real(), a[1].as_int32()));
    });
    vm.register_builtin("action_if_next_room", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->next_room_id() >= 0);
    });
    vm.register_builtin("action_if_previous_room", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->previous_room_id() >= 0);
    });
    vm.register_builtin("action_if_mouse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_bool(false);
        const int btn = a[0].as_int32(); // 0=none, 1=left, 2=right, 3=middle
        if (btn == 0) return RValue::make_bool(!r->input().mouse_down(1) && !r->input().mouse_down(2) && !r->input().mouse_down(3));
        return RValue::make_bool(r->input().mouse_down(btn));
    });
    vm.register_builtin("action_if_aligned", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* inst = as_inst(self);
        return RValue::make_bool(inst && n >= 2u && CollisionEngine::place_snapped(*inst, a[0].as_real(), a[1].as_real()));
    });
    vm.register_builtin("action_if_question", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_bool(false);
    });

    // =========================================================================
    // Drawing Actions (action_draw_*)
    // =========================================================================
    vm.register_builtin("action_draw_health", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 6u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        const int back_idx = a[4].as_int32();
        const int bar_idx = a[5].as_int32();
        const bool show_back = (back_idx > 0);
        const std::uint32_t back_col = (back_idx >= 1) ? dnd_palette_bgr(back_idx - 1) : 0x000000u;
        std::uint32_t min_col = 0x0000FFu, max_col = 0x00FF00u;
        if (bar_idx == 0) { min_col = 0x0000FFu; max_col = 0x00FF00u; }
        else if (bar_idx == 1) { min_col = 0x000000u; max_col = 0xFFFFFFu; }
        else { min_col = max_col = dnd_palette_bgr(bar_idx - 2); }
        r->renderer()->draw_healthbar(
            static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2),
            static_cast<float>(v.health()), back_col, min_col, max_col, 0, show_back, true);
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_life", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 3u) return RValue::make_undefined();
        double x = a[0].as_real(), y = a[1].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        std::string txt = a[2].to_gml_string() + RValue::make_real(v.lives()).to_gml_string();
        r->renderer()->draw_text(txt, static_cast<float>(x), static_cast<float>(y));
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_life_images", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 3u) return RValue::make_undefined();
        double x = a[0].as_real(), y = a[1].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        const std::int32_t spr = a[2].as_int32();
        const SpriteAsset* sa = r->assets().get_sprite_asset(spr);
        const int sw = std::max(1, sa ? static_cast<int>(sa->width) : 16);
        const int count = std::max(0, static_cast<int>(std::floor(v.lives())));
        for (int i = 0; i < count; ++i) {
            r->renderer()->draw_sprite(spr, 0, static_cast<float>(x + i * sw), static_cast<float>(y), 1.0f, 1.0f, 0.0f, 0xFFFFFFu, 1.0f);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_variable", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 3u) return RValue::make_undefined();
        double x = a[1].as_real(), y = a[2].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        r->renderer()->draw_text(a[0].to_gml_string(), static_cast<float>(x), static_cast<float>(y));
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_text_transformed", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 6u) return RValue::make_undefined();
        double x = a[1].as_real(), y = a[2].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        r->renderer()->draw_text(
            a[0].to_gml_string(), static_cast<float>(x), static_cast<float>(y),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()));
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_line", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 4u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        const std::uint32_t col = r->get_draw_color();
        const float al = r->get_draw_alpha();
        r->renderer()->draw_line(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2), 1.0f, col, col, al);
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_arrow", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 5u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        r->renderer()->draw_arrow(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2), static_cast<float>(a[4].as_real()));
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_rectangle", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 5u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        const std::uint32_t col = r->get_draw_color();
        const float al = r->get_draw_alpha();
        r->renderer()->draw_rectangle(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2), a[4].as_bool(), col, col, col, col, al);
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_ellipse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 5u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        const std::uint32_t col = r->get_draw_color();
        const float al = r->get_draw_alpha();
        r->renderer()->draw_ellipse(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2), a[4].as_bool(), col, col, al);
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_ellipse_gradient", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 6u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        r->renderer()->draw_ellipse(
            static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2), false,
            static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_gradient_hor", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 6u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        const std::uint32_t c1 = static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu;
        const std::uint32_t c2 = static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu;
        r->renderer()->draw_rectangle(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2), false, c1, c2, c2, c1, r->get_draw_alpha());
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_gradient_vert", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 6u) return RValue::make_undefined();
        double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x1 += inst->x; y1 += inst->y; x2 += inst->x; y2 += inst->y; }
        }
        const std::uint32_t c1 = static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu;
        const std::uint32_t c2 = static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu;
        r->renderer()->draw_rectangle(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2), false, c1, c1, c2, c2, r->get_draw_alpha());
        return RValue::make_undefined();
    });

    vm.register_builtin("action_draw_background", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 4u) return RValue::make_undefined();
        double x = a[1].as_real(), y = a[2].as_real();
        if (r->action_relative()) {
            if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
        }
        const bool tiled = a[3].as_bool();
        r->renderer()->draw_background(
            a[0].as_int32(), static_cast<float>(x), static_cast<float>(y),
            tiled, tiled, false, 0.0f, 0.0f, static_cast<float>(v.room_width()), static_cast<float>(v.room_height()),
            0xFFFFFFu, 1.0f, 1.0f, 1.0f, 0.0f);
        return RValue::make_undefined();
    });

    // =========================================================================
    // Procedural Effects & DnD Particle Actions (overrides Phase 3 action_effect no-op!)
    // =========================================================================
    vm.register_builtin("action_effect", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 6u) {
            double x = a[1].as_real(), y = a[2].as_real();
            if (r->action_relative()) {
                if (const auto* inst = as_inst(self)) { x += inst->x; y += inst->y; }
            }
            r->particles().effect_create(
                a[5].as_bool(), a[0].as_int32(), x, y, a[3].as_int32(),
                static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu,
                r->rng(), 0.0, 0.0, v.room_width(), v.room_height());
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("action_partsyst_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v)) {
            const std::int32_t sys = ensure_dnd_part_syst(*r);
            r->particles().system_clear(sys);
            if (n >= 1u) r->particles().system_depth(sys, a[0].as_real());
            r->dnd_part_types().fill(-1);
            r->dnd_part_emits().fill(-1);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_partsyst_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) {
            if (r->dnd_part_syst() >= 0) r->particles().system_destroy(r->dnd_part_syst());
            r->reset_dnd_particles();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_partsyst_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->dnd_part_syst() >= 0) r->particles().particles_clear(r->dnd_part_syst());
        return RValue::make_undefined();
    });
    vm.register_builtin("action_parttype_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) {
            const std::int32_t tid = ensure_dnd_part_type(*r, a[0].as_int32());
            if (auto* pt = r->particles().get_type(tid)) {
                pt->shape = a[1].as_int32();
                const std::int32_t spr = a[2].as_int32();
                if (spr >= 0 && r->assets().sprite_exists(spr)) {
                    pt->sprite = spr; pt->spr_animate = true; pt->spr_stretch = false; pt->spr_random = false;
                } else {
                    pt->sprite = -1;
                }
                pt->size_min = a[3].as_real(); pt->size_max = a[4].as_real();
                pt->size_incr = a[5].as_real(); pt->size_wiggle = 0.0;
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_parttype_create_old", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) {
            const std::int32_t tid = ensure_dnd_part_type(*r, a[0].as_int32());
            if (auto* pt = r->particles().get_type(tid)) {
                pt->shape = a[1].as_int32(); pt->sprite = -1;
                pt->size_min = a[2].as_real(); pt->size_max = a[3].as_real(); pt->size_incr = 0.0;
                pt->color_mode = 1;
                pt->col1 = static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu;
                pt->col2 = static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu;
            }
        }
        return RValue::make_undefined();
    });
    auto fn_pt_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) {
            const std::int32_t tid = ensure_dnd_part_type(*r, a[0].as_int32());
            if (auto* pt = r->particles().get_type(tid)) {
                pt->color_mode = (a[1].as_int32() != 0) ? 1 : 3;
                pt->col1 = static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu;
                pt->col2 = static_cast<std::uint32_t>(a[3].as_int32()) & 0xFFFFFFu;
                pt->alpha1 = a[4].as_real();
                pt->alpha3 = a[5].as_real();
                pt->alpha2 = 0.5 * (pt->alpha1 + pt->alpha3);
            }
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("action_parttype_color", fn_pt_col);
    vm.register_builtin("action_parttype_colour", fn_pt_col);
    vm.register_builtin("action_parttype_life", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            const std::int32_t tid = ensure_dnd_part_type(*r, a[0].as_int32());
            if (auto* pt = r->particles().get_type(tid)) { pt->life_min = a[1].as_real(); pt->life_max = a[2].as_real(); }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_parttype_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) {
            const std::int32_t tid = ensure_dnd_part_type(*r, a[0].as_int32());
            if (auto* pt = r->particles().get_type(tid)) {
                pt->speed_min = a[1].as_real(); pt->speed_max = a[2].as_real();
                pt->speed_incr = -a[5].as_real(); pt->speed_wiggle = 0.0;
                pt->dir_min = a[3].as_real(); pt->dir_max = a[4].as_real();
                pt->dir_incr = 0.0; pt->dir_wiggle = 0.0;
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_parttype_gravity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            const std::int32_t tid = ensure_dnd_part_type(*r, a[0].as_int32());
            if (auto* pt = r->particles().get_type(tid)) { pt->grav_amount = a[1].as_real(); pt->grav_dir = a[2].as_real(); }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_parttype_secondary", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            const std::int32_t tid = ensure_dnd_part_type(*r, a[0].as_int32());
            const std::size_t st_slot = static_cast<std::size_t>(std::clamp(a[1].as_int32(), 0, 15));
            const std::size_t dt_slot = static_cast<std::size_t>(std::clamp(a[3].as_int32(), 0, 15));
            if (auto* pt = r->particles().get_type(tid)) {
                pt->step_type = r->dnd_part_types()[st_slot];
                pt->step_number = a[2].as_int32();
                pt->death_type = r->dnd_part_types()[dt_slot];
                pt->death_number = a[4].as_int32();
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_partemit_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) {
            const std::int32_t sys = ensure_dnd_part_syst(*r);
            const std::size_t slot = static_cast<std::size_t>(std::clamp(a[0].as_int32(), 0, 15));
            if (r->dnd_part_emits()[slot] < 0 || !r->particles().emitter_exists(sys, r->dnd_part_emits()[slot])) {
                r->dnd_part_emits()[slot] = r->particles().emitter_create(sys);
            }
            r->particles().emitter_region(sys, r->dnd_part_emits()[slot],
                a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_real(), a[1].as_int32(), 0);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_partemit_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u && r->dnd_part_syst() >= 0) {
            const std::size_t slot = static_cast<std::size_t>(std::clamp(a[0].as_int32(), 0, 15));
            if (r->dnd_part_emits()[slot] >= 0) {
                r->particles().emitter_destroy(r->dnd_part_syst(), r->dnd_part_emits()[slot]);
                r->dnd_part_emits()[slot] = -1;
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_partemit_burst", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            const std::int32_t sys = ensure_dnd_part_syst(*r);
            const std::size_t em_slot = static_cast<std::size_t>(std::clamp(a[0].as_int32(), 0, 15));
            const std::size_t tp_slot = static_cast<std::size_t>(std::clamp(a[1].as_int32(), 0, 15));
            if (r->dnd_part_emits()[em_slot] >= 0 && r->dnd_part_types()[tp_slot] >= 0) {
                r->particles().emitter_burst(sys, r->dnd_part_emits()[em_slot], r->dnd_part_types()[tp_slot], a[2].as_int32(), r->rng());
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_partemit_stream", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            const std::int32_t sys = ensure_dnd_part_syst(*r);
            const std::size_t em_slot = static_cast<std::size_t>(std::clamp(a[0].as_int32(), 0, 15));
            const std::size_t tp_slot = static_cast<std::size_t>(std::clamp(a[1].as_int32(), 0, 15));
            if (r->dnd_part_emits()[em_slot] >= 0 && r->dnd_part_types()[tp_slot] >= 0) {
                r->particles().emitter_stream(sys, r->dnd_part_emits()[em_slot], r->dnd_part_types()[tp_slot], a[2].as_int32());
            }
        }
        return RValue::make_undefined();
    });

    // =========================================================================
    // Highscore, Misc & Legacy Safe Actions
    // =========================================================================
    vm.register_builtin("action_highscore_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->highscore_clear(); return RValue::make_undefined();
    });
    vm.register_builtin("action_highscore_show", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("action_message", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) v.emit_debug_message(a[0].to_gml_string()); return RValue::make_undefined();
    });
    vm.register_builtin("action_snapshot", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && r->vfs() && n >= 1u) {
            (void)r->renderer()->screen_save(*r->vfs(), a[0].as_string_view());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_execute_script", [](Vm& v, YYObjectBase* self, YYObjectBase* other, const RValue* a, std::size_t n) {
        if (n >= 1u) {
            const std::int32_t script_id = a[0].as_int32();
            if (script_id >= 0 && static_cast<std::size_t>(script_id) < v.game_data().scripts.size()) {
                const std::int32_t code_id = v.game_data().scripts[static_cast<std::size_t>(script_id)].code_id;
                if (code_id >= 0) {
                    (void)v.execute_code(static_cast<std::uint32_t>(code_id), self, other, (n > 1u ? a + 1 : nullptr), n - 1u);
                }
            }
        }
        return RValue::make_undefined();
    });

    auto noop_undef = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };
    auto ret_false = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); };
    auto save = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n == 1 && a[0].is_string()) {
            if (const Status s = r->save_game(a[0].as_string_view()); !s) log_warn("save", s.error().message);
        }
        return v.game_data().profile.wad_version <= 14 ? RValue::make_real(-1.0) : RValue::make_undefined();
    };
    auto load = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n == 1 && a[0].is_string()) {
            const Status s = r->queue_game_load(a[0].as_string_view());
            if (!s) log_warn("save", s.error().message);
            if (v.game_data().profile.wad_version <= 12) return RValue::make_real(s ? 1.0 : 0.0);
        }
        return v.game_data().profile.wad_version <= 14 ? RValue::make_real(-1.0) : RValue::make_undefined();
    };
    vm.register_builtin("game_save", save);
    vm.register_builtin("game_load", load);
    // The DnD save action itself was an empty entry in WAD 8–12.
    if (runtime.game_data().profile.wad_version <= 12) vm.register_builtin("action_save_game", noop_undef);
    else vm.register_builtin("action_save_game", save);
    vm.register_builtin("action_load_game", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n && a[0].is_string()) {
            if (const Status s = r->queue_game_load(a[0].as_string_view(), true); !s) log_warn("save", s.error().message);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("action_sleep", noop_undef);
    vm.register_builtin("action_show_info", noop_undef);
    vm.register_builtin("action_show_video", noop_undef);
    vm.register_builtin("action_webpage", noop_undef);
    vm.register_builtin("action_replace_sprite", noop_undef);
    vm.register_builtin("action_replace_background", noop_undef);
    vm.register_builtin("action_replace_sound", noop_undef);
    vm.register_builtin("action_cd_play", noop_undef);
    vm.register_builtin("action_cd_stop", noop_undef);
    vm.register_builtin("action_cd_pause", noop_undef);
    vm.register_builtin("action_cd_resume", noop_undef);
    vm.register_builtin("action_cd_present", ret_false);
    vm.register_builtin("action_cd_playing", ret_false);
}

} // namespace gms
