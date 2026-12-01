#include "runtime/builtins_phase4.h"

#include "platform/vfs.h"
#include "runtime/game_runtime.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept { return static_cast<GameRuntime*>(vm.user_data()); }

inline InstanceObject* as_inst(YYObjectBase* obj) noexcept {
    return (obj != nullptr && obj->object_kind() == ObjectKind::Instance)
        ? static_cast<InstanceObject*>(obj) : nullptr;
}

inline std::int32_t resolve_subimg(std::int32_t raw_subimg, YYObjectBase* self) noexcept {
    if (raw_subimg < 0) {
        if (const InstanceObject* inst = as_inst(self)) {
            return static_cast<std::int32_t>(std::floor(inst->image_index));
        }
        return 0;
    }
    return raw_subimg;
}

inline Mat4 rvalue_to_mat4(const RValue& v) {
    Mat4 out = Mat4::identity();
    if (!v.is_array() || v.v.arr == nullptr) return out;
    const auto& els = v.v.arr->elements;
    const std::size_t n = std::min<std::size_t>(16u, els.size());
    for (std::size_t i = 0; i < n; ++i) out.m[i] = static_cast<float>(els[i].as_real());
    return out;
}

inline RValue mat4_to_rvalue(Vm& vm, const Mat4& mat) {
    RefArray* arr = vm.heap().alloc_array(16u, vm.current_array_owner());
    for (std::size_t i = 0; i < 16u; ++i) arr->elements[i] = RValue::make_real(static_cast<double>(mat.m[i]));
    return RValue::make_array(arr);
}

// ===========================================================================
// 1. Surfaces & Application Surface
// ===========================================================================

RValue bi_surface_create(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 2u) return RValue::make_real(-1.0);
    return RValue::make_real(static_cast<double>(r->renderer()->surface_create(a[0].as_int32(), a[1].as_int32())));
}
RValue bi_surface_free(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 1u) r->renderer()->surface_free(a[0].as_int32());
    return RValue::make_undefined();
}
RValue bi_surface_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 1u) return RValue::make_bool(false);
    return RValue::make_bool(r->renderer()->surface_exists(a[0].as_int32()));
}
RValue bi_surface_resize(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    return RValue::make_bool(r && r->renderer() && n >= 3u &&
        r->renderer()->surface_resize(a[0].as_int32(), a[1].as_int32(), a[2].as_int32()));
}
RValue bi_surface_get_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 1u) return RValue::make_real(0.0);
    return RValue::make_real(static_cast<double>(r->renderer()->surface_get_width(a[0].as_int32())));
}
RValue bi_surface_get_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 1u) return RValue::make_real(0.0);
    return RValue::make_real(static_cast<double>(r->renderer()->surface_get_height(a[0].as_int32())));
}
RValue bi_surface_set_target(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 1u) return RValue::make_bool(false);
    return RValue::make_bool(r->renderer()->surface_set_target(a[0].as_int32()));
}
RValue bi_surface_set_target_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 2u) return RValue::make_bool(false);
    if (a[0].as_int32() == 0) return RValue::make_bool(r->renderer()->surface_set_target(a[1].as_int32()));
    return RValue::make_bool(true);
}
RValue bi_surface_reset_target(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    auto* r = rt(vm);
    if (!r || !r->renderer()) return RValue::make_bool(false);
    return RValue::make_bool(r->renderer()->surface_reset_target());
}
RValue bi_surface_get_target(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    auto* r = rt(vm);
    if (!r || !r->renderer()) return RValue::make_real(-1.0);
    return RValue::make_real(static_cast<double>(r->renderer()->surface_get_target()));
}
RValue bi_surface_get_texture(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 1u) return RValue::make_real(0.0);
    return RValue::make_real(static_cast<double>(r->renderer()->surface_get_texture(a[0].as_int32())));
}
RValue bi_surface_getpixel(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 3u) return RValue::make_real(0.0);
    return RValue::make_real(static_cast<double>(r->renderer()->surface_getpixel(a[0].as_int32(), a[1].as_int32(), a[2].as_int32())));
}
RValue bi_surface_getpixel_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 3u) return RValue::make_real(0.0);
    return RValue::make_real(static_cast<double>(r->renderer()->surface_getpixel_ext(a[0].as_int32(), a[1].as_int32(), a[2].as_int32())));
}
RValue bi_surface_copy(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 4u) {
        r->renderer()->surface_copy(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), a[3].as_int32());
    }
    return RValue::make_undefined();
}
RValue bi_surface_copy_part(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 8u) {
        r->renderer()->surface_copy_part(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            a[3].as_int32(), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_surface_save(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && r->vfs() && n >= 2u) {
        (void)r->renderer()->surface_save(a[0].as_int32(), *r->vfs(), a[1].to_gml_string());
    }
    return RValue::make_undefined();
}
RValue bi_surface_save_part(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && r->vfs() && n >= 6u) {
        (void)r->renderer()->surface_save_part(
            a[0].as_int32(), *r->vfs(), a[1].to_gml_string(),
            a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32());
    }
    return RValue::make_undefined();
}
RValue bi_screen_save(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && r->vfs() && n >= 1u) {
        (void)r->renderer()->screen_save(*r->vfs(), a[0].to_gml_string());
    }
    return RValue::make_undefined();
}
RValue bi_screen_save_part(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && r->vfs() && n >= 5u) {
        (void)r->renderer()->screen_save_part(
            *r->vfs(), a[0].to_gml_string(),
            a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32());
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 3u) {
        r->renderer()->draw_surface_ext(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), 1, 1, 0, 0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 8u) {
        r->renderer()->draw_surface_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[7].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_part(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 7u) {
        r->renderer()->draw_surface_part_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), 1, 1, 0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_part_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 11u) {
        r->renderer()->draw_surface_part_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
            static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            static_cast<std::uint32_t>(a[9].as_int32()) & 0xFFFFFFu, static_cast<float>(a[10].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_stretched(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 5u) {
        r->renderer()->draw_surface_stretched_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), 0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_stretched_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 7u) {
        r->renderer()->draw_surface_stretched_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, static_cast<float>(a[6].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_tiled(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 3u) {
        r->renderer()->draw_surface_tiled_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            1, 1, 0xFFFFFFu, 1.0f, 0, 0, static_cast<float>(vm.room_width()), static_cast<float>(vm.room_height()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_tiled_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 7u) {
        r->renderer()->draw_surface_tiled_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, static_cast<float>(a[6].as_real()),
            0, 0, static_cast<float>(vm.room_width()), static_cast<float>(vm.room_height()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_surface_general(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 15u) {
        r->renderer()->draw_surface_general(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
            static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            static_cast<float>(a[9].as_real()),
            static_cast<std::uint32_t>(a[10].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[11].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[12].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[13].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[14].as_real()));
    }
    return RValue::make_undefined();
}

// ===========================================================================
// 2. Extended 2D Drawing & Immediate Primitives
// ===========================================================================

RValue bi_draw_primitive_begin(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 1u) r->renderer()->primitive_begin(a[0].as_int32(), 0, false);
    return RValue::make_undefined();
}
RValue bi_draw_primitive_begin_texture(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 2u) r->renderer()->primitive_begin(a[0].as_int32(), a[1].as_int32(), false);
    return RValue::make_undefined();
}
RValue bi_draw_primitive_end(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    auto* r = rt(vm);
    if (r && r->renderer()) r->renderer()->primitive_end();
    return RValue::make_undefined();
}
RValue bi_draw_vertex(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 2u)
        r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), 0, 0, 0, 1, 0, 0, 0xFFFFFFu, 1.0f, false, false);
    return RValue::make_undefined();
}
RValue bi_draw_vertex_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 4u)
        r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), 0, 0, 0, 1, 0, 0,
                                        static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu, static_cast<float>(a[3].as_real()), true, false);
    return RValue::make_undefined();
}
RValue bi_draw_vertex_texture(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 4u)
        r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), 0, 0, 0, 1,
                                        static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), 0xFFFFFFu, 1.0f, false, false);
    return RValue::make_undefined();
}
RValue bi_draw_vertex_texture_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 6u)
        r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), 0, 0, 0, 1,
                                        static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                                        static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu, static_cast<float>(a[5].as_real()), true, false);
    return RValue::make_undefined();
}

RValue bi_draw_sprite_general(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 16u) {
        r->renderer()->draw_sprite_general(
            a[0].as_int32(), resolve_subimg(a[1].as_int32(), self),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            static_cast<float>(a[8].as_real()), static_cast<float>(a[9].as_real()),
            static_cast<float>(a[10].as_real()),
            static_cast<std::uint32_t>(a[11].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[12].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[13].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[14].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[15].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_sprite_pos(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 11u) {
        r->renderer()->draw_sprite_pos(
            a[0].as_int32(), resolve_subimg(a[1].as_int32(), self),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            static_cast<float>(a[8].as_real()), static_cast<float>(a[9].as_real()),
            static_cast<float>(a[10].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_background_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 8u) {
        r->renderer()->draw_background(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            false, false, false, 0, 0, static_cast<float>(vm.room_width()), static_cast<float>(vm.room_height()),
            static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu, static_cast<float>(a[7].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_background_tiled_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 7u) {
        r->renderer()->draw_background(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            true, true, false, 0, 0, static_cast<float>(vm.room_width()), static_cast<float>(vm.room_height()),
            static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, static_cast<float>(a[6].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), 0.0f);
    }
    return RValue::make_undefined();
}
RValue bi_draw_background_stretched_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 7u) {
        r->renderer()->draw_background(
            a[0].as_int32(), 0, 0, false, false, true,
            static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, static_cast<float>(a[6].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_background_part(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 7u) {
        r->renderer()->draw_background_part_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), 1, 1, 0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}
RValue bi_draw_background_part_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 11u) {
        r->renderer()->draw_background_part_ext(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
            static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            static_cast<std::uint32_t>(a[9].as_int32()) & 0xFFFFFFu, static_cast<float>(a[10].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_background_general(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 15u) {
        r->renderer()->draw_background_general(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
            static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            static_cast<float>(a[9].as_real()),
            static_cast<std::uint32_t>(a[10].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[11].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[12].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[13].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[14].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_text_color_full(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 8u) {
        r->renderer()->draw_text_color(
            a[2].to_gml_string(), static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            1, 1, 0,
            static_cast<std::uint32_t>(a[3].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[7].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_text_ext_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 10u) {
        r->renderer()->draw_text_color(
            a[2].to_gml_string(), static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            1, 1, 0,
            static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[7].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[8].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[9].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_text_transformed_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 11u) {
        r->renderer()->draw_text_color(
            a[2].to_gml_string(), static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[7].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[8].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[9].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[10].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_text_ext_transformed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 8u) {
        r->renderer()->draw_text(
            a[2].to_gml_string(), static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            0xFFFFFFFFu, -1.0f, static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_draw_text_ext_transformed_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 13u) {
        r->renderer()->draw_text_color(
            a[2].to_gml_string(), static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            static_cast<std::uint32_t>(a[8].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[9].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[10].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[11].as_int32()) & 0xFFFFFFu,
            static_cast<float>(a[12].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_path(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || !r->renderer() || n < 4u) return RValue::make_undefined();
    const RuntimePath* p = r->paths().find(a[0].as_int32());
    if (!p || p->intpoints.size() < 2u) return RValue::make_undefined();
    const float ox = a[3].as_bool() ? 0.0f : static_cast<float>(a[1].as_real() - p->intpoints[0].x);
    const float oy = a[3].as_bool() ? 0.0f : static_cast<float>(a[2].as_real() - p->intpoints[0].y);
    const std::uint32_t col = r->get_draw_color();
    const float alpha = r->get_draw_alpha();
    for (std::size_t i = 0; i + 1u < p->intpoints.size(); ++i) {
        r->renderer()->draw_line(
            ox + static_cast<float>(p->intpoints[i].x), oy + static_cast<float>(p->intpoints[i].y),
            ox + static_cast<float>(p->intpoints[i + 1u].x), oy + static_cast<float>(p->intpoints[i + 1u].y),
            1.0f, col, col, alpha);
    }
    return RValue::make_undefined();
}

// ===========================================================================
// 3. Legacy 3D (d3d_*, d3d_model_*, matrix_*)
// ===========================================================================

RValue bi_d3d_start(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    auto* r = rt(vm); return RValue::make_bool(r && r->renderer() ? r->renderer()->d3d_start() : true);
}
RValue bi_d3d_end(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    auto* r = rt(vm); return RValue::make_bool(r && r->renderer() ? r->renderer()->d3d_end() : true);
}
RValue bi_d3d_set_hidden(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_set_hidden(a[0].as_bool());
    return RValue::make_undefined();
}
RValue bi_d3d_set_perspective(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_set_perspective(a[0].as_bool());
    return RValue::make_undefined();
}
RValue bi_d3d_set_culling(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_set_culling(a[0].as_bool());
    return RValue::make_undefined();
}
RValue bi_d3d_set_zwriteenable(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_set_zwriteenable(a[0].as_bool());
    return RValue::make_undefined();
}
RValue bi_d3d_set_shading(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_set_shading(a[0].as_bool());
    return RValue::make_undefined();
}
RValue bi_d3d_set_depth(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_set_depth(static_cast<float>(a[0].as_real()));
    return RValue::make_undefined();
}
RValue bi_d3d_set_fog(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 4u) {
        r->renderer()->d3d_set_fog(a[0].as_bool(), static_cast<std::uint32_t>(a[1].as_int32()) & 0xFFFFFFu,
                                   static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_d3d_set_lighting(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_set_lighting(a[0].as_bool());
    return RValue::make_undefined();
}
RValue bi_d3d_light_define_ambient(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); if (r && r->renderer() && n >= 1u) r->renderer()->d3d_light_define_ambient(static_cast<std::uint32_t>(a[0].as_int32()) & 0xFFFFFFu);
    return RValue::make_undefined();
}
RValue bi_d3d_light_define_direction(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 5u)
        r->renderer()->d3d_light_define_direction(a[0].as_int32(), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu);
    return RValue::make_undefined();
}
RValue bi_d3d_light_define_point(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 6u)
        r->renderer()->d3d_light_define_point(a[0].as_int32(), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu);
    return RValue::make_undefined();
}
RValue bi_d3d_light_enable(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 2u) r->renderer()->d3d_light_enable(a[0].as_int32(), a[1].as_bool());
    return RValue::make_undefined();
}
RValue bi_d3d_set_projection(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 9u) {
        r->renderer()->d3d_set_projection(
            static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_d3d_set_projection_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 13u) {
        r->renderer()->d3d_set_projection_ext(
            static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            static_cast<float>(a[9].as_real()), static_cast<float>(a[10].as_real()),
            static_cast<float>(a[11].as_real()), static_cast<float>(a[12].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_d3d_set_projection_ortho(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 5u) {
        r->renderer()->d3d_set_projection_ortho(
            static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()));
    }
    return RValue::make_undefined();
}
RValue bi_d3d_set_projection_perspective(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (r && r->renderer() && n >= 5u) {
        r->renderer()->d3d_set_projection_perspective(
            static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()));
    }
    return RValue::make_undefined();
}

// ===========================================================================
// 4. Dynamic Assets (Sprites, Backgrounds, Fonts) & Upgraded Queries
// ===========================================================================

RValue bi_p4_sprite_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); return RValue::make_bool(r && n >= 1u && r->assets().sprite_exists(a[0].as_int32()));
}
RValue bi_p4_sprite_get_name(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_string(s ? s->name : "<undefined>");
}
RValue bi_p4_sprite_get_number(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->frame_tpag_indices.size()) : 0.0);
}
RValue bi_p4_sprite_get_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->width) : 0.0);
}
RValue bi_p4_sprite_get_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->height) : 0.0);
}
RValue bi_p4_sprite_get_xoffset(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->origin_x) : 0.0);
}
RValue bi_p4_sprite_get_yoffset(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->origin_y) : 0.0);
}
RValue bi_p4_sprite_get_bbox_left(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_left) : 0.0);
}
RValue bi_p4_sprite_get_bbox_right(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_right) : 0.0);
}
RValue bi_p4_sprite_get_bbox_top(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_top) : 0.0);
}
RValue bi_p4_sprite_get_bbox_bottom(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_bottom) : 0.0);
}

RValue bi_p4_sprite_add(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || n < 6u) return RValue::make_real(-1.0);
    return RValue::make_real(static_cast<double>(r->assets().sprite_add_from_file(
        r->vfs(), a[0].to_gml_string(), a[1].as_int32(), a[2].as_bool(), a[4].as_int32(), a[5].as_int32())));
}
RValue bi_p4_sprite_create_from_surface(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || n < 9u) return RValue::make_real(-1.0);
    const int w = std::max(1, a[3].as_int32());
    const int h = std::max(1, a[4].as_int32());
    std::vector<std::uint8_t> rgba;
    if (r->renderer() && r->renderer()->is_initialized()) {
        (void)r->renderer()->read_surface_rgba(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), w, h, rgba);
    }
    if (rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u) {
        rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
    }
    return RValue::make_real(static_cast<double>(r->assets().sprite_add_from_rgba(
        w, h, rgba.data(), 1, a[5].as_bool(), a[7].as_int32(), a[8].as_int32(), "surf_sprite")));
}
RValue bi_p4_sprite_add_from_surface(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || n < 8u) return RValue::make_undefined();
    const int w = std::max(1, a[4].as_int32());
    const int h = std::max(1, a[5].as_int32());
    std::vector<std::uint8_t> rgba;
    if (r->renderer() && r->renderer()->is_initialized()) {
        (void)r->renderer()->read_surface_rgba(a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), w, h, rgba);
    }
    if (rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u) {
        rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
    }
    (void)r->assets().sprite_add_frame_from_rgba(a[0].as_int32(), w, h, rgba.data(), a[6].as_bool());
    return RValue::make_undefined();
}
RValue bi_p4_sprite_create_from_screen(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || n < 8u) return RValue::make_real(-1.0);
    const int w = std::max(1, a[2].as_int32());
    const int h = std::max(1, a[3].as_int32());
    std::vector<std::uint8_t> rgba;
    if (r->renderer() && r->renderer()->is_initialized()) {
        (void)r->renderer()->read_surface_rgba(0, a[0].as_int32(), a[1].as_int32(), w, h, rgba);
    }
    if (rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u) {
        rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
    }
    return RValue::make_real(static_cast<double>(r->assets().sprite_add_from_rgba(
        w, h, rgba.data(), 1, a[4].as_bool(), a[6].as_int32(), a[7].as_int32(), "screen_sprite")));
}

double col_get_hsv_comp(std::uint32_t c, int comp) noexcept {
    const double r = static_cast<double>(c & 0xFFu) / 255.0;
    const double g = static_cast<double>((c >> 8u) & 0xFFu) / 255.0;
    const double b = static_cast<double>((c >> 16u) & 0xFFu) / 255.0;
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    if (comp == 2) return mx * 255.0;
    if (comp == 1) return (mx > 1e-9) ? (d / mx * 255.0) : 0.0;
    double h = 0.0;
    if (d > 1e-9) {
        if (mx == r) h = std::fmod((g - b) / d + 6.0, 6.0);
        else if (mx == g) h = (b - r) / d + 2.0;
        else h = (r - g) / d + 4.0;
        h /= 6.0;
    }
    return h * 255.0;
}

} // namespace

void register_phase4_gfx_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // Surfaces & Application Surface
    vm.register_builtin("surface_create", bi_surface_create);
    vm.register_builtin("surface_create_ext", bi_surface_create);
    vm.register_builtin("surface_free", bi_surface_free);
    vm.register_builtin("surface_exists", bi_surface_exists);
    vm.register_builtin("surface_resize", bi_surface_resize);
    vm.register_builtin("surface_get_width", bi_surface_get_width);
    vm.register_builtin("surface_get_height", bi_surface_get_height);
    vm.register_builtin("surface_set_target", bi_surface_set_target);
    vm.register_builtin("surface_set_target_ext", bi_surface_set_target_ext);
    vm.register_builtin("surface_reset_target", bi_surface_reset_target);
    vm.register_builtin("surface_get_target", bi_surface_get_target);
    vm.register_builtin("surface_get_texture", bi_surface_get_texture);
    vm.register_builtin("surface_getpixel", bi_surface_getpixel);
    vm.register_builtin("surface_getpixel_ext", bi_surface_getpixel_ext);
    vm.register_builtin("surface_copy", bi_surface_copy);
    vm.register_builtin("surface_copy_part", bi_surface_copy_part);
    vm.register_builtin("surface_save", bi_surface_save);
    vm.register_builtin("surface_save_part", bi_surface_save_part);
    vm.register_builtin("screen_save", bi_screen_save);
    vm.register_builtin("screen_save_part", bi_screen_save_part);
    vm.register_builtin("draw_surface", bi_draw_surface);
    vm.register_builtin("draw_surface_ext", bi_draw_surface_ext);
    vm.register_builtin("draw_surface_part", bi_draw_surface_part);
    vm.register_builtin("draw_surface_part_ext", bi_draw_surface_part_ext);
    vm.register_builtin("draw_surface_stretched", bi_draw_surface_stretched);
    vm.register_builtin("draw_surface_stretched_ext", bi_draw_surface_stretched_ext);
    vm.register_builtin("draw_surface_tiled", bi_draw_surface_tiled);
    vm.register_builtin("draw_surface_tiled_ext", bi_draw_surface_tiled_ext);
    vm.register_builtin("draw_surface_general", bi_draw_surface_general);

    vm.register_builtin("application_surface_enable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_application_surface_enable(a[0].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("application_surface_is_enabled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(!r || !r->renderer() || r->renderer()->application_surface_is_enabled());
    });
    vm.register_builtin("draw_enable_drawevent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n) r->legacy_display().draw_automatic = a[0].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("application_surface_draw_enable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_application_surface_draw_enable(a[0].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("application_surface_is_draw_enabled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(!r || !r->renderer() || r->renderer()->application_surface_draw_is_enabled());
    });
    vm.register_builtin("surface_depth_disable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_surface_depth_disable(a[0].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("surface_get_depth_disable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && r->renderer()->surface_depth_disable());
    });

    // Texture Handles & Sampler / GPU State
    vm.register_builtin("sprite_get_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u) return RValue::make_real(0.0);
        return RValue::make_real(static_cast<double>(r->renderer()->get_sprite_texture(a[0].as_int32(), a[1].as_int32())));
    });
    vm.register_builtin("background_get_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u) return RValue::make_real(0.0);
        return RValue::make_real(static_cast<double>(r->renderer()->get_background_texture(a[0].as_int32())));
    });
    vm.register_builtin("font_get_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u) return RValue::make_real(0.0);
        return RValue::make_real(static_cast<double>(r->renderer()->get_font_texture(a[0].as_int32())));
    });
    vm.register_builtin("texture_get_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && r->renderer() && n >= 1u) ? r->renderer()->texture_get_width(a[0].as_int32()) : 1.0);
    });
    vm.register_builtin("texture_get_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && r->renderer() && n >= 1u) ? r->renderer()->texture_get_height(a[0].as_int32()) : 1.0);
    });
    vm.register_builtin("texture_get_texel_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && r->renderer() && n >= 1u) ? r->renderer()->texture_get_texel_width(a[0].as_int32()) : 1.0);
    });
    vm.register_builtin("texture_get_texel_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && r->renderer() && n >= 1u) ? r->renderer()->texture_get_texel_height(a[0].as_int32()) : 1.0);
    });
    auto set_interp = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_texture_interpolation(a[0].as_bool());
        return RValue::make_undefined();
    };
    vm.register_builtin("texture_set_interpolation", set_interp);
    vm.register_builtin("texture_set_interpolation_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) r->renderer()->set_texture_interpolation(a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("gpu_set_texfilter", set_interp);
    vm.register_builtin("gpu_set_tex_filter", set_interp);
    auto set_rep = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_texture_repeat(a[0].as_bool());
        return RValue::make_undefined();
    };
    vm.register_builtin("texture_set_repeat", set_rep);
    vm.register_builtin("texture_set_repeat_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) r->renderer()->set_texture_repeat(a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("gpu_set_texrepeat", set_rep);
    vm.register_builtin("gpu_set_tex_repeat", set_rep);
    vm.register_builtin("texture_set_stage", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("draw_texture_flush", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->flush();
        return RValue::make_undefined();
    });
    vm.register_builtin("texture_set_blending", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    auto set_bm_ext = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) r->renderer()->set_blend_mode_ext(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_set_blend_mode_ext", set_bm_ext);
    vm.register_builtin("gpu_set_blendmode_ext", set_bm_ext);
    vm.register_builtin("gpu_set_blendmode_ext_sepalpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 4u)
            r->renderer()->set_blend_mode_ext_sepalpha(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32());
        return RValue::make_undefined();
    });
    auto set_alphablend = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) {
            r->renderer()->flush();
            r->renderer()->gl_state().set_blend_enabled(a[0].as_bool());
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_enable_alphablend", set_alphablend);
    vm.register_builtin("gpu_set_blendenable", set_alphablend);
    auto set_at = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_alpha_test(a[0].as_bool());
        return RValue::make_undefined();
    };
    auto set_at_ref = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_alpha_test_ref(a[0].as_int32());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_set_alpha_test", set_at);
    vm.register_builtin("gpu_set_alphatestenable", set_at);
    vm.register_builtin("draw_get_alpha_test", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && r->renderer()->get_alpha_test());
    });
    vm.register_builtin("draw_set_alpha_test_ref_value", set_at_ref);
    vm.register_builtin("gpu_set_alphatestref", set_at_ref);
    vm.register_builtin("draw_get_alpha_test_ref_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real((r && r->renderer()) ? r->renderer()->get_alpha_test_ref() : 0.0);
    });
    auto set_cwe = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 4u)
            r->renderer()->set_color_write_enable(a[0].as_bool(), a[1].as_bool(), a[2].as_bool(), a[3].as_bool());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_set_color_write_enable", set_cwe);
    vm.register_builtin("draw_set_colour_write_enable", set_cwe);
    vm.register_builtin("gpu_set_colorwriteenable", set_cwe);
    vm.register_builtin("gpu_set_colourwriteenable", set_cwe);
    vm.register_builtin("draw_set_circle_precision", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_circle_precision(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_get_halign", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->get_draw_halign()) : 0.0);
    });
    vm.register_builtin("draw_get_valign", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->get_draw_valign()) : 0.0);
    });
    vm.register_builtin("draw_getpixel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u) return RValue::make_real(0.0);
        return RValue::make_real(static_cast<double>(r->renderer()->draw_getpixel_ext(a[0].as_int32(), a[1].as_int32()) & 0x00ffffffu));
    });
    vm.register_builtin("draw_getpixel_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u) return RValue::make_real(0.0);
        return RValue::make_real(static_cast<double>(r->renderer()->draw_getpixel_ext(a[0].as_int32(), a[1].as_int32())));
    });

    // Extended 2D Drawing & Immediate Primitives
    vm.register_builtin("draw_primitive_begin", bi_draw_primitive_begin);
    vm.register_builtin("draw_primitive_begin_texture", bi_draw_primitive_begin_texture);
    vm.register_builtin("draw_primitive_end", bi_draw_primitive_end);
    vm.register_builtin("draw_vertex", bi_draw_vertex);
    vm.register_builtin("draw_vertex_color", bi_draw_vertex_color);
    vm.register_builtin("draw_vertex_colour", bi_draw_vertex_color);
    vm.register_builtin("draw_vertex_texture", bi_draw_vertex_texture);
    vm.register_builtin("draw_vertex_texture_color", bi_draw_vertex_texture_color);
    vm.register_builtin("draw_vertex_texture_colour", bi_draw_vertex_texture_color);
    vm.register_builtin("draw_sprite_general", bi_draw_sprite_general);
    vm.register_builtin("draw_sprite_pos", bi_draw_sprite_pos);
    vm.register_builtin("draw_background_ext", bi_draw_background_ext);
    vm.register_builtin("draw_background_tiled_ext", bi_draw_background_tiled_ext);
    vm.register_builtin("draw_background_stretched_ext", bi_draw_background_stretched_ext);
    vm.register_builtin("draw_background_part", bi_draw_background_part);
    vm.register_builtin("draw_background_part_ext", bi_draw_background_part_ext);
    vm.register_builtin("draw_background_general", bi_draw_background_general);
    vm.register_builtin("draw_text_color", bi_draw_text_color_full);
    vm.register_builtin("draw_text_colour", bi_draw_text_color_full);
    vm.register_builtin("draw_text_ext_color", bi_draw_text_ext_color);
    vm.register_builtin("draw_text_ext_colour", bi_draw_text_ext_color);
    vm.register_builtin("draw_text_transformed_color", bi_draw_text_transformed_color);
    vm.register_builtin("draw_text_transformed_colour", bi_draw_text_transformed_color);
    vm.register_builtin("draw_text_ext_transformed", bi_draw_text_ext_transformed);
    vm.register_builtin("draw_text_ext_transformed_color", bi_draw_text_ext_transformed_color);
    vm.register_builtin("draw_text_ext_transformed_colour", bi_draw_text_ext_transformed_color);
    vm.register_builtin("draw_path", bi_draw_path);

    auto draw_line_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 6u)
            r->renderer()->draw_line(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), 1.0f,
                static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_line_color", draw_line_col);
    vm.register_builtin("draw_line_colour", draw_line_col);
    auto draw_line_wcol = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 7u)
            r->renderer()->draw_line(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()),
                static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_line_width_color", draw_line_wcol);
    vm.register_builtin("draw_line_width_colour", draw_line_wcol);
    auto draw_tri_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 10u)
            r->renderer()->draw_triangle(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), a[9].as_bool(),
                static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[7].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[8].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_triangle_color", draw_tri_col);
    vm.register_builtin("draw_triangle_colour", draw_tri_col);
    auto draw_ell_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 7u)
            r->renderer()->draw_ellipse(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), a[6].as_bool(),
                static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_ellipse_color", draw_ell_col);
    vm.register_builtin("draw_ellipse_colour", draw_ell_col);
    auto draw_pt_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u)
            r->renderer()->draw_point(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_point_color", draw_pt_col);
    vm.register_builtin("draw_point_colour", draw_pt_col);
    vm.register_builtin("draw_roundrect", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u)
            r->renderer()->draw_roundrect(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), 8.0f, 8.0f, a[4].as_bool(),
                r->get_draw_color(), r->get_draw_color(), r->get_draw_alpha());
        return RValue::make_undefined();
    });
    auto draw_rr_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 7u)
            r->renderer()->draw_roundrect(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), 8.0f, 8.0f, a[6].as_bool(),
                static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_roundrect_color", draw_rr_col);
    vm.register_builtin("draw_roundrect_colour", draw_rr_col);
    vm.register_builtin("draw_roundrect_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 7u)
            r->renderer()->draw_roundrect(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), a[6].as_bool(),
                r->get_draw_color(), r->get_draw_color(), r->get_draw_alpha());
        return RValue::make_undefined();
    });
    auto draw_rr_ext_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 9u)
            r->renderer()->draw_roundrect(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), a[8].as_bool(),
                static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[7].as_int32()) & 0xFFFFFFu, r->get_draw_alpha());
        return RValue::make_undefined();
    };
    vm.register_builtin("draw_roundrect_color_ext", draw_rr_ext_col);
    vm.register_builtin("draw_roundrect_colour_ext", draw_rr_ext_col);
    vm.register_builtin("draw_arrow", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u)
            r->renderer()->draw_arrow(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_healthbar", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 11u)
            r->renderer()->draw_healthbar(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
                static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu,
                static_cast<std::uint32_t>(a[7].as_int32()) & 0xFFFFFFu,
                a[8].as_int32(), a[9].as_bool(), a[10].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("make_color", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_real(0.0);
        const std::uint32_t r = static_cast<std::uint32_t>(std::clamp(a[0].as_int32(), 0, 255));
        const std::uint32_t g = static_cast<std::uint32_t>(std::clamp(a[1].as_int32(), 0, 255));
        const std::uint32_t b = static_cast<std::uint32_t>(std::clamp(a[2].as_int32(), 0, 255));
        return RValue::make_real(static_cast<double>(r | (g << 8u) | (b << 16u)));
    });
    auto cg_hue = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? col_get_hsv_comp(static_cast<std::uint32_t>(a[0].as_int32()), 0) : 0.0);
    };
    auto cg_sat = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? col_get_hsv_comp(static_cast<std::uint32_t>(a[0].as_int32()), 1) : 0.0);
    };
    auto cg_val = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? col_get_hsv_comp(static_cast<std::uint32_t>(a[0].as_int32()), 2) : 0.0);
    };
    vm.register_builtin("color_get_hue", cg_hue);
    vm.register_builtin("colour_get_hue", cg_hue);
    vm.register_builtin("color_get_saturation", cg_sat);
    vm.register_builtin("colour_get_saturation", cg_sat);
    vm.register_builtin("color_get_value", cg_val);
    vm.register_builtin("colour_get_value", cg_val);

    // Legacy 3D (d3d_*, d3d_model_*, matrix_*)
    vm.register_builtin("d3d_start", bi_d3d_start);
    vm.register_builtin("d3d_end", bi_d3d_end);
    vm.register_builtin("d3d_set_hidden", bi_d3d_set_hidden);
    vm.register_builtin("gpu_set_ztestenable", bi_d3d_set_hidden);
    vm.register_builtin("d3d_set_perspective", bi_d3d_set_perspective);
    vm.register_builtin("d3d_set_culling", bi_d3d_set_culling);
    vm.register_builtin("gpu_set_cullmode", bi_d3d_set_culling);
    vm.register_builtin("d3d_set_zwriteenable", bi_d3d_set_zwriteenable);
    vm.register_builtin("gpu_set_zwriteenable", bi_d3d_set_zwriteenable);
    vm.register_builtin("d3d_set_shading", bi_d3d_set_shading);
    vm.register_builtin("d3d_set_depth", bi_d3d_set_depth);
    vm.register_builtin("d3d_set_fog", bi_d3d_set_fog);
    vm.register_builtin("gpu_set_fog", bi_d3d_set_fog);
    vm.register_builtin("d3d_set_lighting", bi_d3d_set_lighting);
    vm.register_builtin("draw_set_lighting", bi_d3d_set_lighting);
    vm.register_builtin("d3d_light_define_ambient", bi_d3d_light_define_ambient);
    vm.register_builtin("draw_light_define_ambient", bi_d3d_light_define_ambient);
    vm.register_builtin("d3d_light_define_direction", bi_d3d_light_define_direction);
    vm.register_builtin("draw_light_define_direction", bi_d3d_light_define_direction);
    vm.register_builtin("d3d_light_define_point", bi_d3d_light_define_point);
    vm.register_builtin("draw_light_define_point", bi_d3d_light_define_point);
    vm.register_builtin("d3d_light_enable", bi_d3d_light_enable);
    vm.register_builtin("draw_light_enable", bi_d3d_light_enable);
    vm.register_builtin("d3d_set_projection", bi_d3d_set_projection);
    vm.register_builtin("d3d_set_projection_ext", bi_d3d_set_projection_ext);
    vm.register_builtin("d3d_set_projection_ortho", bi_d3d_set_projection_ortho);
    vm.register_builtin("d3d_set_projection_perspective", bi_d3d_set_projection_perspective);

    vm.register_builtin("d3d_primitive_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->primitive_begin(a[0].as_int32(), 0, true);
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_primitive_begin_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) r->renderer()->primitive_begin(a[0].as_int32(), a[1].as_int32(), true);
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_primitive_end", bi_draw_primitive_end);
    vm.register_builtin("d3d_vertex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), 0, 0, 1, 0, 0, 0xFFFFFFu, 1.0f, false, false);
        return RValue::make_undefined();
    });
    auto d3d_v_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                0, 0, 1, 0, 0, static_cast<std::uint32_t>(a[3].as_int32()) & 0xFFFFFFu, static_cast<float>(a[4].as_real()), true, false);
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_vertex_color", d3d_v_col);
    vm.register_builtin("d3d_vertex_colour", d3d_v_col);
    vm.register_builtin("d3d_vertex_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                0, 0, 1, static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), 0xFFFFFFu, 1.0f, false, false);
        return RValue::make_undefined();
    });
    auto d3d_vt_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 7u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                0, 0, 1, static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
                static_cast<std::uint32_t>(a[5].as_int32()) & 0xFFFFFFu, static_cast<float>(a[6].as_real()), true, false);
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_vertex_texture_color", d3d_vt_col);
    vm.register_builtin("d3d_vertex_texture_colour", d3d_vt_col);
    vm.register_builtin("d3d_vertex_normal", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 6u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), 0, 0, 0xFFFFFFu, 1.0f, false, true);
        return RValue::make_undefined();
    });
    auto d3d_vn_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 8u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                0, 0, static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu, static_cast<float>(a[7].as_real()), true, true);
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_vertex_normal_color", d3d_vn_col);
    vm.register_builtin("d3d_vertex_normal_colour", d3d_vn_col);
    vm.register_builtin("d3d_vertex_normal_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 8u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), 0xFFFFFFu, 1.0f, false, true);
        return RValue::make_undefined();
    });
    auto d3d_vnt_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 10u)
            r->renderer()->primitive_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
                static_cast<std::uint32_t>(a[8].as_int32()) & 0xFFFFFFu, static_cast<float>(a[9].as_real()), true, true);
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_vertex_normal_texture_color", d3d_vnt_col);
    vm.register_builtin("d3d_vertex_normal_texture_colour", d3d_vnt_col);

    // Transform & stack
    vm.register_builtin("d3d_transform_set_identity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->d3d_transform_set_identity(); return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_set_translation", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u) r->renderer()->d3d_transform_set_translation(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_set_scaling", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u) r->renderer()->d3d_transform_set_scaling(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_set_rotation_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->d3d_transform_set_rotation_x(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_set_rotation_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->d3d_transform_set_rotation_y(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_set_rotation_z", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->d3d_transform_set_rotation_z(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_set_rotation_axis", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 4u) r->renderer()->d3d_transform_set_rotation_axis(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_add_translation", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u) r->renderer()->d3d_transform_add_translation(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_add_scaling", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u) r->renderer()->d3d_transform_add_scaling(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_add_rotation_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->d3d_transform_add_rotation_x(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_add_rotation_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->d3d_transform_add_rotation_y(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_add_rotation_z", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->d3d_transform_add_rotation_z(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_add_rotation_axis", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 4u) r->renderer()->d3d_transform_add_rotation_axis(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_transform_stack_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() ? r->renderer()->d3d_transform_stack_clear() : true);
    });
    vm.register_builtin("d3d_transform_stack_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(!r || !r->renderer() || r->renderer()->d3d_transform_stack_empty());
    });
    vm.register_builtin("d3d_transform_stack_push", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() ? r->renderer()->d3d_transform_stack_push() : true);
    });
    vm.register_builtin("d3d_transform_stack_pop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() ? r->renderer()->d3d_transform_stack_pop() : true);
    });
    vm.register_builtin("d3d_transform_stack_top", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() ? r->renderer()->d3d_transform_stack_top() : true);
    });
    vm.register_builtin("d3d_transform_stack_discard", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() ? r->renderer()->d3d_transform_stack_discard() : true);
    });
    vm.register_builtin("d3d_transform_vertex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        Vec3 pt = (r && r->renderer() && n >= 3u)
            ? r->renderer()->d3d_transform_vertex(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()))
            : Vec3{};
        RefArray* arr = v.heap().alloc_array(3u, v.current_array_owner());
        arr->elements[0] = RValue::make_real(pt.x);
        arr->elements[1] = RValue::make_real(pt.y);
        arr->elements[2] = RValue::make_real(pt.z);
        return RValue::make_array(arr);
    });

    // D3D immediate shapes
    vm.register_builtin("d3d_draw_block", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 9u)
            r->renderer()->d3d_draw_block(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                a[6].as_int32(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_draw_cylinder", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 11u)
            r->renderer()->d3d_draw_cylinder(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                a[6].as_int32(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()), a[9].as_bool(), a[10].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_draw_cone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 11u)
            r->renderer()->d3d_draw_cone(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                a[6].as_int32(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()), a[9].as_bool(), a[10].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_draw_ellipsoid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 10u)
            r->renderer()->d3d_draw_ellipsoid(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                a[6].as_int32(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()), a[9].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_draw_wall", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 9u)
            r->renderer()->d3d_draw_wall(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                a[6].as_int32(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_draw_floor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 9u)
            r->renderer()->d3d_draw_floor(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
                a[6].as_int32(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()));
        return RValue::make_undefined();
    });

    // D3D models
    vm.register_builtin("d3d_model_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->d3d_models().create()) : -1.0);
    });
    vm.register_builtin("d3d_model_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->d3d_models().destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->d3d_models().clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_save", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->d3d_models().save(a[0].as_int32(), r->vfs(), a[1].to_gml_string()));
    });
    vm.register_builtin("d3d_model_load", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->d3d_models().load(a[0].as_int32(), r->vfs(), a[1].to_gml_string()));
    });
    vm.register_builtin("d3d_model_draw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u) {
            if (const D3DModel* m = r->d3d_models().get(a[0].as_int32())) {
                r->renderer()->d3d_model_draw(*m, static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), a[4].as_int32());
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_primitive_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->d3d_models().primitive_begin(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_primitive_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->d3d_models().primitive_end(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_vertex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    });
    auto dm_vcol = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            dv.bgr = static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu; dv.alpha = static_cast<float>(a[5].as_real()); dv.has_color = true;
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_model_vertex_color", dm_vcol);
    vm.register_builtin("d3d_model_vertex_colour", dm_vcol);
    vm.register_builtin("d3d_model_vertex_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            dv.u = static_cast<float>(a[4].as_real()); dv.v = static_cast<float>(a[5].as_real());
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    });
    auto dm_vtcol = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            dv.u = static_cast<float>(a[4].as_real()); dv.v = static_cast<float>(a[5].as_real());
            dv.bgr = static_cast<std::uint32_t>(a[6].as_int32()) & 0xFFFFFFu; dv.alpha = static_cast<float>(a[7].as_real()); dv.has_color = true;
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_model_vertex_texture_color", dm_vtcol);
    vm.register_builtin("d3d_model_vertex_texture_colour", dm_vtcol);
    vm.register_builtin("d3d_model_vertex_normal", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 7u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            dv.nx = static_cast<float>(a[4].as_real()); dv.ny = static_cast<float>(a[5].as_real()); dv.nz = static_cast<float>(a[6].as_real()); dv.has_normal = true;
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    });
    auto dm_vncol = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 9u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            dv.nx = static_cast<float>(a[4].as_real()); dv.ny = static_cast<float>(a[5].as_real()); dv.nz = static_cast<float>(a[6].as_real()); dv.has_normal = true;
            dv.bgr = static_cast<std::uint32_t>(a[7].as_int32()) & 0xFFFFFFu; dv.alpha = static_cast<float>(a[8].as_real()); dv.has_color = true;
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_model_vertex_normal_color", dm_vncol);
    vm.register_builtin("d3d_model_vertex_normal_colour", dm_vncol);
    vm.register_builtin("d3d_model_vertex_normal_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 9u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            dv.nx = static_cast<float>(a[4].as_real()); dv.ny = static_cast<float>(a[5].as_real()); dv.nz = static_cast<float>(a[6].as_real()); dv.has_normal = true;
            dv.u = static_cast<float>(a[7].as_real()); dv.v = static_cast<float>(a[8].as_real());
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    });
    auto dm_vntcol = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 11u) {
            D3DVertex dv{}; dv.x = static_cast<float>(a[1].as_real()); dv.y = static_cast<float>(a[2].as_real()); dv.z = static_cast<float>(a[3].as_real());
            dv.nx = static_cast<float>(a[4].as_real()); dv.ny = static_cast<float>(a[5].as_real()); dv.nz = static_cast<float>(a[6].as_real()); dv.has_normal = true;
            dv.u = static_cast<float>(a[7].as_real()); dv.v = static_cast<float>(a[8].as_real());
            dv.bgr = static_cast<std::uint32_t>(a[9].as_int32()) & 0xFFFFFFu; dv.alpha = static_cast<float>(a[10].as_real()); dv.has_color = true;
            r->d3d_models().add_vertex(a[0].as_int32(), dv);
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("d3d_model_vertex_normal_texture_color", dm_vntcol);
    vm.register_builtin("d3d_model_vertex_normal_texture_colour", dm_vntcol);
    vm.register_builtin("d3d_model_block", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 9u)
            r->d3d_models().add_block(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_cylinder", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 11u)
            r->d3d_models().add_cylinder(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
                static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()), a[9].as_bool(), a[10].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_cone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 11u)
            r->d3d_models().add_cone(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
                static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()), a[9].as_bool(), a[10].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_ellipsoid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 10u)
            r->d3d_models().add_ellipsoid(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
                static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()), a[9].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_wall", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 9u)
            r->d3d_models().add_wall(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("d3d_model_floor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 9u)
            r->d3d_models().add_floor(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()));
        return RValue::make_undefined();
    });

    // matrix_* built-ins
    vm.register_builtin("matrix_build_identity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return mat4_to_rvalue(v, Mat4::identity());
    });
    vm.register_builtin("matrix_build", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 9u) return mat4_to_rvalue(v, Mat4::identity());
        return mat4_to_rvalue(v, Mat4::build(
            static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real())));
    });
    vm.register_builtin("matrix_multiply", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return mat4_to_rvalue(v, Mat4::identity());
        return mat4_to_rvalue(v, Mat4::multiply(rvalue_to_mat4(a[0]), rvalue_to_mat4(a[1])));
    });
    vm.register_builtin("matrix_inverse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        Mat4 inv = Mat4::identity();
        if (n >= 1u) (void)Mat4::inverse(rvalue_to_mat4(a[0]), inv);
        return mat4_to_rvalue(v, inv);
    });
    vm.register_builtin("matrix_build_lookat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 9u) return mat4_to_rvalue(v, Mat4::identity());
        return mat4_to_rvalue(v, Mat4::look_at_lh(
            {static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real())},
            {static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real())},
            {static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real())}));
    });
    vm.register_builtin("matrix_build_projection_ortho", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u) return mat4_to_rvalue(v, Mat4::identity());
        return mat4_to_rvalue(v, Mat4::ortho_lh_gl(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                                   static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real())));
    });
    vm.register_builtin("matrix_build_projection_perspective", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u) return mat4_to_rvalue(v, Mat4::identity());
        return mat4_to_rvalue(v, Mat4::perspective_lh_gl(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                                         static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real())));
    });
    vm.register_builtin("matrix_build_projection_perspective_fov", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u) return mat4_to_rvalue(v, Mat4::identity());
        return mat4_to_rvalue(v, Mat4::perspective_fov_lh_gl(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                                             static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real())));
    });
    vm.register_builtin("matrix_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        Mat4 m = (r && r->renderer() && n >= 1u) ? r->renderer()->matrix_get(a[0].as_int32()) : Mat4::identity();
        return mat4_to_rvalue(v, m);
    });
    vm.register_builtin("matrix_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) r->renderer()->matrix_set(a[0].as_int32(), rvalue_to_mat4(a[1]));
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_transform_vertex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        Vec3 pt{};
        if (n >= 4u) pt = Mat4::transform_point(rvalue_to_mat4(a[0]), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        RefArray* arr = v.heap().alloc_array(3u, v.current_array_owner());
        arr->elements[0] = RValue::make_real(pt.x);
        arr->elements[1] = RValue::make_real(pt.y);
        arr->elements[2] = RValue::make_real(pt.z);
        return RValue::make_array(arr);
    });

    // Dynamic Sprites, Backgrounds, Fonts & Upgraded Text Measurement
    vm.register_builtin("sprite_exists", bi_p4_sprite_exists);
    vm.register_builtin("sprite_get_name", bi_p4_sprite_get_name);
    vm.register_builtin("sprite_get_number", bi_p4_sprite_get_number);
    vm.register_builtin("sprite_get_width", bi_p4_sprite_get_width);
    vm.register_builtin("sprite_get_height", bi_p4_sprite_get_height);
    vm.register_builtin("sprite_get_xoffset", bi_p4_sprite_get_xoffset);
    vm.register_builtin("sprite_get_yoffset", bi_p4_sprite_get_yoffset);
    vm.register_builtin("sprite_get_bbox_left", bi_p4_sprite_get_bbox_left);
    vm.register_builtin("sprite_get_bbox_right", bi_p4_sprite_get_bbox_right);
    vm.register_builtin("sprite_get_bbox_top", bi_p4_sprite_get_bbox_top);
    vm.register_builtin("sprite_get_bbox_bottom", bi_p4_sprite_get_bbox_bottom);
    vm.register_builtin("sprite_add", bi_p4_sprite_add);
    vm.register_builtin("sprite_create_from_surface", bi_p4_sprite_create_from_surface);
    vm.register_builtin("sprite_add_from_surface", bi_p4_sprite_add_from_surface);
    vm.register_builtin("sprite_create_from_screen", bi_p4_sprite_create_from_screen);
    vm.register_builtin("sprite_duplicate", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->assets().sprite_duplicate(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("sprite_assign", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->assets().sprite_assign(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_merge", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->assets().sprite_merge(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->assets().sprite_delete(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_set_offset", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->assets().sprite_set_offset(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_set_bbox", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->assets().sprite_set_bbox(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_collision_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 9u)
            r->assets().sprite_collision_mask(a[0].as_int32(), a[1].as_bool(), a[2].as_int32(),
                a[3].as_int32(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32(), a[8].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_set_cache_size", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("sprite_set_cache_size_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // Backgrounds
    vm.register_builtin("background_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->assets().background_exists(a[0].as_int32()));
    });
    vm.register_builtin("background_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeBackground* rb = (r && n >= 1u) ? r->assets().get_background(a[0].as_int32()) : nullptr;
        return RValue::make_string(rb ? rb->asset.name : "<undefined>");
    });
    vm.register_builtin("background_get_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeBackground* rb = (r && n >= 1u) ? r->assets().get_background(a[0].as_int32()) : nullptr;
        return RValue::make_real(rb ? static_cast<double>(rb->width) : 0.0);
    });
    vm.register_builtin("background_get_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeBackground* rb = (r && n >= 1u) ? r->assets().get_background(a[0].as_int32()) : nullptr;
        return RValue::make_real(rb ? static_cast<double>(rb->height) : 0.0);
    });
    vm.register_builtin("background_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->assets().background_add_from_file(r->vfs(), a[0].to_gml_string(), a[1].as_bool())));
    });
    auto bg_create_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->assets().background_create_colour(a[0].as_int32(), a[1].as_int32(), static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu)));
    };
    vm.register_builtin("background_create_colour", bg_create_col);
    vm.register_builtin("background_create_color", bg_create_col);
    vm.register_builtin("background_create_gradient", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->assets().background_create_gradient(
            a[0].as_int32(), a[1].as_int32(), static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(a[3].as_int32()) & 0xFFFFFFu, a[4].as_int32())));
    });
    vm.register_builtin("background_create_from_surface", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-1.0);
        const int w = std::max(1, a[3].as_int32()), h = std::max(1, a[4].as_int32());
        std::vector<std::uint8_t> rgba;
        if (r->renderer() && r->renderer()->is_initialized()) (void)r->renderer()->read_surface_rgba(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), w, h, rgba);
        if (rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u) rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
        return RValue::make_real(static_cast<double>(r->assets().background_add_from_rgba(w, h, std::move(rgba), a[5].as_bool(), "surf_bg")));
    });
    vm.register_builtin("background_create_from_screen", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 6u) return RValue::make_real(-1.0);
        const int w = std::max(1, a[2].as_int32()), h = std::max(1, a[3].as_int32());
        std::vector<std::uint8_t> rgba;
        if (r->renderer() && r->renderer()->is_initialized()) (void)r->renderer()->read_surface_rgba(0, a[0].as_int32(), a[1].as_int32(), w, h, rgba);
        if (rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u) rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0u);
        return RValue::make_real(static_cast<double>(r->assets().background_add_from_rgba(w, h, std::move(rgba), a[4].as_bool(), "screen_bg")));
    });
    vm.register_builtin("background_duplicate", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->assets().background_duplicate(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("background_assign", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->assets().background_assign(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("background_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->assets().background_delete(a[0].as_int32()); return RValue::make_undefined();
    });

    // Fonts + AssetManager-aware string_width/height
    vm.register_builtin("font_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->assets().font_exists(a[0].as_int32()));
    });
    vm.register_builtin("font_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeFont* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_string(rf ? rf->asset.name : "<undefined>");
    });
    vm.register_builtin("font_get_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeFont* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_real(rf ? static_cast<double>(rf->asset.em_size) : 0.0);
    });
    vm.register_builtin("font_get_first", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeFont* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_real(rf ? static_cast<double>(rf->asset.range_start) : 0.0);
    });
    vm.register_builtin("font_get_last", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeFont* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_real(rf ? static_cast<double>(rf->asset.range_end) : 0.0);
    });
    vm.register_builtin("font_get_bold", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeFont* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_bool(rf && rf->asset.bold);
    });
    vm.register_builtin("font_get_italic", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeFont* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_bool(rf && rf->asset.italic);
    });
    vm.register_builtin("font_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 6u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->assets().font_add_truetype(
            r->vfs(), a[0].to_gml_string(), a[1].as_int32(), a[2].as_bool(), a[3].as_bool(),
            static_cast<std::uint32_t>(std::max(0, a[4].as_int32())),
            static_cast<std::uint32_t>(std::max(0, a[5].as_int32())))));
    });
    vm.register_builtin("font_add_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->assets().font_add_sprite(
            a[0].as_int32(), static_cast<std::uint32_t>(std::max(0, a[1].as_int32())), a[2].as_bool(), a[3].as_int32())));
    });
    vm.register_builtin("font_add_sprite_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->assets().font_add_sprite_ext(
            a[0].as_int32(), a[1].to_gml_string(), a[2].as_bool(), a[3].as_int32())));
    });
    vm.register_builtin("font_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->assets().font_delete(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("string_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer2D::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h, -1.0f, -1.0f, &r->assets());
        return RValue::make_real(static_cast<double>(w));
    });
    vm.register_builtin("string_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer2D::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h, -1.0f, -1.0f, &r->assets());
        return RValue::make_real(static_cast<double>(h));
    });
    vm.register_builtin("string_width_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer2D::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h,
                                     static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), &r->assets());
        return RValue::make_real(static_cast<double>(w));
    });
    vm.register_builtin("string_height_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer2D::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h,
                                     static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), &r->assets());
        return RValue::make_real(static_cast<double>(h));
    });

    // Legacy Room Tiles (tile_*)
    vm.register_builtin("tile_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->tile_add(
            a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(),
            a[4].as_int32(), a[5].as_real(), a[6].as_real(), a[7].as_real())));
    });
    vm.register_builtin("tile_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->tile_delete(a[0].as_int32()));
    });
    vm.register_builtin("tile_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->tile_exists(a[0].as_int32()));
    });
    vm.register_builtin("tile_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.x) : 0.0);
    });
    vm.register_builtin("tile_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.y) : 0.0);
    });
    vm.register_builtin("tile_get_left", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.src_x) : 0.0);
    });
    vm.register_builtin("tile_get_top", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.src_y) : 0.0);
    });
    vm.register_builtin("tile_get_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.width) : 0.0);
    });
    vm.register_builtin("tile_get_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.height) : 0.0);
    });
    vm.register_builtin("tile_get_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.depth) : 0.0);
    });
    vm.register_builtin("tile_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_bool(t && t->visible);
    });
    vm.register_builtin("tile_get_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.scale_x) : 1.0);
    });
    vm.register_builtin("tile_get_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.scale_y) : 1.0);
    });
    vm.register_builtin("tile_get_background", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.asset_id) : -1.0);
    });
    vm.register_builtin("tile_get_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->tile.color & 0xFFFFFFu) : 0xFFFFFF);
    });
    vm.register_builtin("tile_get_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const RuntimeTile* t = (r && n >= 1u) ? r->get_tile(a[0].as_int32()) : nullptr;
        return RValue::make_real(t ? static_cast<double>(t->alpha) : 1.0);
    });
    vm.register_builtin("tile_get_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->tile_get_count()) : 0.0);
    });
    vm.register_builtin("tile_get_ids", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        auto ids = r ? r->tile_get_ids() : std::vector<std::int32_t>{};
        RefArray* arr = v.heap().alloc_array(ids.size(), v.current_array_owner());
        for (std::size_t i = 0; i < ids.size(); ++i) arr->elements[i] = RValue::make_real(ids[i]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("tile_get_ids_at_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto ids = (r && n >= 1u) ? r->tile_get_ids_at_depth(a[0].as_real()) : std::vector<std::int32_t>{};
        RefArray* arr = v.heap().alloc_array(ids.size(), v.current_array_owner());
        for (std::size_t i = 0; i < ids.size(); ++i) arr->elements[i] = RValue::make_real(ids[i]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("tile_set_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* t = r->get_tile_mut(a[0].as_int32())) { t->tile.x = a[1].as_real(); t->tile.y = a[2].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_set_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) if (auto* t = r->get_tile_mut(a[0].as_int32())) {
            t->tile.src_x = a[1].as_int32(); t->tile.src_y = a[2].as_int32(); t->tile.width = a[3].as_int32(); t->tile.height = a[4].as_int32();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_set_background", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* t = r->get_tile_mut(a[0].as_int32())) t->tile.asset_id = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_set_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* t = r->get_tile_mut(a[0].as_int32())) t->visible = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_set_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* t = r->get_tile_mut(a[0].as_int32())) t->tile.depth = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_set_scale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* t = r->get_tile_mut(a[0].as_int32())) {
            t->tile.scale_x = static_cast<float>(a[1].as_real()); t->tile.scale_y = static_cast<float>(a[2].as_real());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_set_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* t = r->get_tile_mut(a[0].as_int32())) {
            t->tile.color = (t->tile.color & 0xFF000000u) | (static_cast<std::uint32_t>(a[1].as_int32()) & 0x00FFFFFFu);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_set_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* t = r->get_tile_mut(a[0].as_int32())) {
            t->set_alpha(static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("tile_layer_find", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->tile_layer_find(a[0].as_real(), a[1].as_real(), a[2].as_real())) : -1.0);
    });
    vm.register_builtin("tile_layer_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->tile_layer_delete(a[0].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("tile_layer_delete_at", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->tile_layer_delete_at(a[0].as_real(), a[1].as_real(), a[2].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("tile_layer_hide", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->tile_layer_hide(a[0].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("tile_layer_show", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->tile_layer_show(a[0].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("tile_layer_shift", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->tile_layer_shift(a[0].as_real(), a[1].as_real(), a[2].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("tile_layer_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->tile_layer_depth(a[0].as_real(), a[1].as_real()); return RValue::make_undefined();
    });

    // Procedural Particles & Built-in Effects
    vm.register_builtin("part_system_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->particles().system_create()) : -1.0);
    });
    vm.register_builtin("part_system_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->particles().system_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->particles().system_exists(a[0].as_int32()));
    });
    vm.register_builtin("part_system_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->particles().system_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().system_depth(a[0].as_int32(), a[1].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->particles().system_position(a[0].as_int32(), a[1].as_real(), a[2].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_draw_order", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().system_draw_order(a[0].as_int32(), a[1].as_bool()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_automatic_update", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().system_automatic_update(a[0].as_int32(), a[1].as_bool()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_automatic_draw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().system_automatic_draw(a[0].as_int32(), a[1].as_bool()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_update", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->particles().system_update(a[0].as_int32(), r->rng()); return RValue::make_undefined();
    });
    vm.register_builtin("part_system_drawit", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->particles().system_drawit(a[0].as_int32(), *r->renderer()); return RValue::make_undefined();
    });

    vm.register_builtin("part_type_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->particles().type_create()) : -1.0);
    });
    vm.register_builtin("part_type_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->particles().type_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("part_type_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->particles().type_exists(a[0].as_int32()));
    });
    vm.register_builtin("part_type_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->particles().type_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("part_type_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* pt = r->particles().get_type(a[0].as_int32())) { pt->shape = a[1].as_int32(); pt->sprite = -1; }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->sprite = a[1].as_int32(); pt->spr_animate = a[2].as_bool(); pt->spr_stretch = a[3].as_bool(); pt->spr_random = a[4].as_bool();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->size_min = a[1].as_real(); pt->size_max = a[2].as_real(); pt->size_incr = a[3].as_real(); pt->size_wiggle = a[4].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_scale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->scale_x = a[1].as_real(); pt->scale_y = a[2].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_orientation", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->ang_min = a[1].as_real(); pt->ang_max = a[2].as_real(); pt->ang_incr = a[3].as_real();
            pt->ang_wiggle = a[4].as_real(); pt->ang_relative = a[5].as_bool();
        }
        return RValue::make_undefined();
    });
    auto pt_col1 = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->color_mode = 0; pt->col1 = static_cast<std::uint32_t>(a[1].as_int32()) & 0xFFFFFFu;
        }
        return RValue::make_undefined();
    };
    auto pt_col2 = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->color_mode = 1; pt->col1 = static_cast<std::uint32_t>(a[1].as_int32()) & 0xFFFFFFu;
            pt->col2 = static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu;
        }
        return RValue::make_undefined();
    };
    auto pt_col3 = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->color_mode = 2; pt->col1 = static_cast<std::uint32_t>(a[1].as_int32()) & 0xFFFFFFu;
            pt->col2 = static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu;
            pt->col3 = static_cast<std::uint32_t>(a[3].as_int32()) & 0xFFFFFFu;
        }
        return RValue::make_undefined();
    };
    auto pt_col_mix = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->color_mode = 3; pt->col1 = static_cast<std::uint32_t>(a[1].as_int32()) & 0xFFFFFFu;
            pt->col2 = static_cast<std::uint32_t>(a[2].as_int32()) & 0xFFFFFFu;
        }
        return RValue::make_undefined();
    };
    auto pt_col_rgb = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 7u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->color_mode = 4; pt->rmin = a[1].as_int32(); pt->rmax = a[2].as_int32();
            pt->gmin = a[3].as_int32(); pt->gmax = a[4].as_int32(); pt->bmin = a[5].as_int32(); pt->bmax = a[6].as_int32();
        }
        return RValue::make_undefined();
    };
    auto pt_col_hsv = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 7u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->color_mode = 5; pt->hmin = a[1].as_int32(); pt->hmax = a[2].as_int32();
            pt->smin = a[3].as_int32(); pt->smax = a[4].as_int32(); pt->vmin = a[5].as_int32(); pt->vmax = a[6].as_int32();
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("part_type_color1", pt_col1); vm.register_builtin("part_type_colour1", pt_col1);
    vm.register_builtin("part_type_color2", pt_col2); vm.register_builtin("part_type_colour2", pt_col2);
    vm.register_builtin("part_type_color3", pt_col3); vm.register_builtin("part_type_colour3", pt_col3);
    vm.register_builtin("part_type_color_mix", pt_col_mix); vm.register_builtin("part_type_colour_mix", pt_col_mix);
    vm.register_builtin("part_type_color_rgb", pt_col_rgb); vm.register_builtin("part_type_colour_rgb", pt_col_rgb);
    vm.register_builtin("part_type_color_hsv", pt_col_hsv); vm.register_builtin("part_type_colour_hsv", pt_col_hsv);
    vm.register_builtin("part_type_alpha1", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->alpha1 = pt->alpha2 = pt->alpha3 = a[1].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_alpha2", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->alpha1 = a[1].as_real(); pt->alpha3 = a[2].as_real(); pt->alpha2 = 0.5 * (pt->alpha1 + pt->alpha3);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_alpha3", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->alpha1 = a[1].as_real(); pt->alpha2 = a[2].as_real(); pt->alpha3 = a[3].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* pt = r->particles().get_type(a[0].as_int32())) pt->blend_additive = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_life", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->life_min = a[1].as_real(); pt->life_max = a[2].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_step", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->step_number = a[1].as_int32(); pt->step_type = a[2].as_int32();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_death", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->death_number = a[1].as_int32(); pt->death_type = a[2].as_int32();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->speed_min = a[1].as_real(); pt->speed_max = a[2].as_real(); pt->speed_incr = a[3].as_real(); pt->speed_wiggle = a[4].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_direction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->dir_min = a[1].as_real(); pt->dir_max = a[2].as_real(); pt->dir_incr = a[3].as_real(); pt->dir_wiggle = a[4].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_gravity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* pt = r->particles().get_type(a[0].as_int32())) {
            pt->grav_amount = a[1].as_real(); pt->grav_dir = a[2].as_real();
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("part_particles_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->particles().particles_create(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_int32(), a[4].as_int32(), r->rng());
        return RValue::make_undefined();
    });
    auto pp_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u)
            r->particles().particles_create(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_int32(), a[5].as_int32(),
                r->rng(), true, static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu);
        return RValue::make_undefined();
    };
    vm.register_builtin("part_particles_create_color", pp_col);
    vm.register_builtin("part_particles_create_colour", pp_col);
    vm.register_builtin("part_particles_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->particles().particles_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("part_particles_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->particles().particles_count(a[0].as_int32())) : 0.0);
    });

    vm.register_builtin("part_emitter_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->particles().emitter_create(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("part_emitter_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().emitter_destroy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_destroy_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->particles().emitter_destroy_all(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->particles().emitter_exists(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("part_emitter_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u)
            r->particles().emitter_region(a[0].as_int32(), a[1].as_int32(), a[2].as_real(), a[3].as_real(),
                a[4].as_real(), a[5].as_real(), a[6].as_int32(), a[7].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_burst", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->particles().emitter_burst(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), r->rng());
        return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_stream", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->particles().emitter_stream(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32());
        return RValue::make_undefined();
    });

    vm.register_builtin("effect_create_above", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->particles().effect_create(true, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_int32(),
                static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu, r->rng(), 0, 0, v.room_width(), v.room_height());
        return RValue::make_undefined();
    });
    vm.register_builtin("effect_create_below", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->particles().effect_create(false, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_int32(),
                static_cast<std::uint32_t>(a[4].as_int32()) & 0xFFFFFFu, r->rng(), 0, 0, v.room_width(), v.room_height());
        return RValue::make_undefined();
    });
    vm.register_builtin("effect_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->particles().effect_clear(); return RValue::make_undefined();
    });

    // Safe Phase 5 Shader & Camera Stubs (clean fallback so WAD 16 games skip shaders gracefully)
    vm.register_builtin("shaders_are_supported", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("shader_is_compiled", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("shader_get_uniform", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(-1.0); });
    vm.register_builtin("shader_get_sampler_index", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(-1.0); });
    auto noop_undef = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };
    vm.register_builtin("shader_set", noop_undef);
    vm.register_builtin("shader_reset", noop_undef);
    vm.register_builtin("shader_set_uniform_f", noop_undef);
    vm.register_builtin("shader_set_uniform_f_array", noop_undef);
    vm.register_builtin("shader_set_uniform_i", noop_undef);
    vm.register_builtin("shader_set_uniform_i_array", noop_undef);
    vm.register_builtin("shader_set_uniform_matrix", noop_undef);
    vm.register_builtin("shader_set_uniform_matrix_array", noop_undef);
    vm.register_builtin("camera_create", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("camera_destroy", noop_undef);
    vm.register_builtin("camera_set_view_mat", noop_undef);
    vm.register_builtin("camera_set_proj_mat", noop_undef);
}

} // namespace gms
