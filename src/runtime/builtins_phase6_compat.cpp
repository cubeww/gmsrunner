#include "runtime/builtins_phase6.h"

#include "runtime/game_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

struct GestureConfig {
    double drag_time = 0.16;
    double drag_distance = 0.1;
    double flick_speed = 2.0;
    double double_tap_time = 0.16;
    double double_tap_distance = 0.1;
    double pinch_distance = 0.1;
    double pinch_angle_towards = 45.0;
    double pinch_angle_away = 45.0;
    double rotate_time = 0.16;
    double rotate_angle = 5.0;
    int tap_count = 0;
};

struct SwfSkeletonGlobals {
    bool swf_aa_enabled = false;
    double swf_aa_level = 0.0;
    bool skel_blendmodes = false;
    bool skel_collision_draw = false;
};

struct Phase6CompatState {
    GestureConfig gesture{};
    SwfSkeletonGlobals gfx_cfg{};
    std::unordered_map<std::int32_t, std::string> skel_anim;
    std::unordered_map<std::int32_t, std::string> skel_skin;
};

Phase6CompatState& compat_state() {
    static Phase6CompatState s{};
    return s;
}

inline std::int32_t inst_id_of(YYObjectBase* self) noexcept {
    return (self && self->object_kind() == ObjectKind::Instance)
        ? static_cast<InstanceObject*>(self)->instance_id : -1;
}

// GM datetime is days since 1899-12-30 00:00:00 (Excel / Delphi epoch, Unix epoch = 25569.0).
std::string format_gm_datetime(double serial, int tz_mode) {
    const double unix_sec = (serial - 25569.0) * 86400.0;
    const std::time_t tt = static_cast<std::time_t>(std::llround(unix_sec));
    std::tm tm_val{};
#if defined(_WIN32)
    if (tz_mode == 1) gmtime_s(&tm_val, &tt);
    else localtime_s(&tm_val, &tt);
#else
    if (tz_mode == 1) gmtime_r(&tt, &tm_val);
    else localtime_r(&tt, &tm_val);
#endif
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                  tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return std::string(buf);
}

void resize_tilemap(RuntimeLayerElement& el, std::uint32_t new_w, std::uint32_t new_h) {
    const std::uint32_t old_w = el.tm_width;
    const std::uint32_t old_h = el.tm_height;
    std::vector<std::uint32_t> next(static_cast<std::size_t>(new_w) * static_cast<std::size_t>(new_h), 0u);
    const std::uint32_t copy_w = std::min(old_w, new_w);
    const std::uint32_t copy_h = std::min(old_h, new_h);
    for (std::uint32_t y = 0; y < copy_h; ++y) {
        for (std::uint32_t x = 0; x < copy_w; ++x) {
            const std::size_t src_i = static_cast<std::size_t>(y) * old_w + x;
            const std::size_t dst_i = static_cast<std::size_t>(y) * new_w + x;
            if (src_i < el.tm_tiles.size()) next[dst_i] = el.tm_tiles[src_i];
        }
    }
    el.tm_width = new_w;
    el.tm_height = new_h;
    el.tm_tiles = std::move(next);
}

} // namespace

void register_phase6_compat_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();
    compat_state() = Phase6CompatState{};

    // =========================================================================
    // SWF AA & Spine Skeleton Built-in API
    // =========================================================================
    vm.register_builtin("draw_enable_swf_aa", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().gfx_cfg.swf_aa_enabled = a[0].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_set_swf_aa_level", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().gfx_cfg.swf_aa_level = std::clamp(a[0].as_real(), 0.0, 1.0);
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_get_swf_aa_level", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(compat_state().gfx_cfg.swf_aa_level);
    });
    vm.register_builtin("draw_enable_skeleton_blendmodes", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().gfx_cfg.skel_blendmodes = a[0].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_get_enable_skeleton_blendmodes", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_bool(compat_state().gfx_cfg.skel_blendmodes);
    });

    vm.register_builtin("skeleton_animation_set", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().skel_anim[inst_id_of(self)] = a[0].to_gml_string();
        return RValue::make_undefined();
    });
    vm.register_builtin("skeleton_animation_get", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        const auto& m = compat_state().skel_anim;
        const auto it = m.find(inst_id_of(self));
        return RValue::make_string(it != m.end() ? it->second : "");
    });
    vm.register_builtin("skeleton_animation_set_ext", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().skel_anim[inst_id_of(self)] = a[0].to_gml_string();
        return RValue::make_undefined();
    });
    vm.register_builtin("skeleton_animation_get_ext", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        const auto& m = compat_state().skel_anim;
        const auto it = m.find(inst_id_of(self));
        return RValue::make_string(it != m.end() ? it->second : "");
    });
    vm.register_builtin("skeleton_animation_clear", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        compat_state().skel_anim.erase(inst_id_of(self));
        return RValue::make_undefined();
    });
    vm.register_builtin("skeleton_animation_mix", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_animation_get_duration", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_animation_get_frames", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_animation_get_frame", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_animation_set_frame", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_animation_get_position", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_animation_set_position", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_animation_is_looping", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("skeleton_animation_is_finished", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(true); });
    vm.register_builtin("skeleton_animation_list", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_animation_get_event_frames", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
    });

    vm.register_builtin("skeleton_skin_set", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().skel_skin[inst_id_of(self)] = a[0].to_gml_string();
        return RValue::make_undefined();
    });
    vm.register_builtin("skeleton_skin_get", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        const auto& m = compat_state().skel_skin;
        const auto it = m.find(inst_id_of(self));
        return RValue::make_string(it != m.end() ? it->second : "");
    });
    vm.register_builtin("skeleton_skin_list", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_skin_create", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(-1.0); });

    vm.register_builtin("skeleton_attachment_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_attachment_get", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); });
    vm.register_builtin("skeleton_attachment_create", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_attachment_create_colour", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_attachment_create_color", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_attachment_replace", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_attachment_replace_colour", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_attachment_replace_color", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_attachment_destroy", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_attachment_exists", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });

    vm.register_builtin("skeleton_bone_data_get", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_bone_data_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_bone_state_get", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_bone_state_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_bone_list", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_slot_list", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_slot_data", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_slot_data_instance", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_slot_colour_get", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0xFFFFFF); });
    vm.register_builtin("skeleton_slot_color_get", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0xFFFFFF); });
    vm.register_builtin("skeleton_slot_colour_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_slot_color_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_slot_alpha_get", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(1.0); });
    vm.register_builtin("skeleton_find_slot", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("skeleton_get_minmax", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        for (std::size_t i = 0; i < 4u; ++i) arr->elements[i] = RValue::make_real(0.0);
        return RValue::make_array(arr);
    });
    vm.register_builtin("skeleton_get_num_bounds", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("skeleton_get_bounds", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
    });
    vm.register_builtin("skeleton_collision_draw_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().gfx_cfg.skel_collision_draw = a[0].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_skeleton", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("draw_skeleton_time", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("draw_skeleton_instance", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("draw_skeleton_collision", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // =========================================================================
    // Gesture Configuration Built-ins (gesture_*)
    // =========================================================================
    auto reg_gest_d = [&]<double GestureConfig::* Field>(const char* set_name, const char* get_name) {
        vm.register_builtin(set_name, [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
            if (n >= 1u) compat_state().gesture.*Field = a[0].as_real();
            return RValue::make_undefined();
        });
        vm.register_builtin(get_name, [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
            return RValue::make_real(compat_state().gesture.*Field);
        });
    };
    reg_gest_d.operator()<&GestureConfig::drag_time>("gesture_drag_time", "gesture_get_drag_time");
    reg_gest_d.operator()<&GestureConfig::drag_distance>("gesture_drag_distance", "gesture_get_drag_distance");
    reg_gest_d.operator()<&GestureConfig::flick_speed>("gesture_flick_speed", "gesture_get_flick_speed");
    reg_gest_d.operator()<&GestureConfig::double_tap_time>("gesture_double_tap_time", "gesture_get_double_tap_time");
    reg_gest_d.operator()<&GestureConfig::double_tap_distance>("gesture_double_tap_distance", "gesture_get_double_tap_distance");
    reg_gest_d.operator()<&GestureConfig::pinch_distance>("gesture_pinch_distance", "gesture_get_pinch_distance");
    reg_gest_d.operator()<&GestureConfig::pinch_angle_towards>("gesture_pinch_angle_towards", "gesture_get_pinch_angle_towards");
    reg_gest_d.operator()<&GestureConfig::pinch_angle_away>("gesture_pinch_angle_away", "gesture_get_pinch_angle_away");
    reg_gest_d.operator()<&GestureConfig::rotate_time>("gesture_rotate_time", "gesture_get_rotate_time");
    reg_gest_d.operator()<&GestureConfig::rotate_angle>("gesture_rotate_angle", "gesture_get_rotate_angle");
    vm.register_builtin("gesture_tap_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) compat_state().gesture.tap_count = a[0].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("gesture_get_tap_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(static_cast<double>(compat_state().gesture.tap_count));
    });

    // =========================================================================
    // Corpus Compatibility Built-ins (Layers, Tilemaps, DateTime)
    // =========================================================================
    vm.register_builtin("instance_activate_layer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const std::int32_t lid = r->layers().resolve_layer_arg(a[0]);
        if (lid < 0) return RValue::make_undefined();
        for (const auto& inst : v.instances()) {
            if (inst && !inst->destroyed && inst->layer_id == lid) {
                inst->active = true;
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("instance_deactivate_layer", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const std::int32_t lid = r->layers().resolve_layer_arg(a[0]);
        if (lid < 0) return RValue::make_undefined();
        for (const auto& inst : v.instances()) {
            if (inst && !inst->destroyed && inst.get() != self && inst->layer_id == lid) {
                inst->active = false;
            }
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("tilemap_set_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 2u) {
            if (auto* el = r->target_layers().get_element_mut(a[0].as_int32());
                el && el->type == LayerElementType::Tilemap) {
                resize_tilemap(*el, static_cast<std::uint32_t>(std::max(0, a[1].as_int32())), el->tm_height);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("tilemap_set_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 2u) {
            if (auto* el = r->target_layers().get_element_mut(a[0].as_int32());
                el && el->type == LayerElementType::Tilemap) {
                resize_tilemap(*el, el->tm_width, static_cast<std::uint32_t>(std::max(0, a[1].as_int32())));
            }
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("date_datetime_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (n < 1u) return RValue::make_string("");
        return RValue::make_string(format_gm_datetime(a[0].as_real(), r ? r->timezone_mode() : 0));
    });
}

void register_phase6_builtins(GameRuntime& rt) {
    register_phase6_physics_builtins(rt);
    register_phase6_sequence_builtins(rt);
    register_phase6_fx_ui_builtins(rt);
    register_phase6_net_ext_builtins(rt);
    register_phase6_compat_builtins(rt);
}

} // namespace gms
