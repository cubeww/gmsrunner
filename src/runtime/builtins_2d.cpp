#include "runtime/builtins_2d.h"

#include "core/log.h"
#include "core/utf8.h"
#include "runtime/game_runtime.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <random>
#include <string>
#include <vector>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline GameRuntime* get_rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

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

// ---------------------------------------------------------------------------
// Drawing: Sprites, Backgrounds, Text, Primitives & State
// ---------------------------------------------------------------------------

RValue bi_draw_self(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr) {
        if (const InstanceObject* inst = as_inst(self)) {
            rt->draw_instance_self(*inst);
        }
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 4u) {
        rt->renderer()->draw_sprite(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            1.0f, 1.0f, 0.0f, 0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_ext(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 9u) {
        rt->renderer()->draw_sprite(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            static_cast<float>(args[6].as_real()),
            static_cast<std::uint32_t>(args[7].as_int32()) & 0x00FFFFFFu,
            static_cast<float>(args[8].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_part(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 8u) {
        rt->renderer()->draw_sprite_part(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            static_cast<float>(args[6].as_real()),
            static_cast<float>(args[7].as_real()),
            1.0f, 1.0f, 0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_part_ext(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 12u) {
        rt->renderer()->draw_sprite_part(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            static_cast<float>(args[6].as_real()),
            static_cast<float>(args[7].as_real()),
            static_cast<float>(args[8].as_real()),
            static_cast<float>(args[9].as_real()),
            static_cast<std::uint32_t>(args[10].as_int32()) & 0x00FFFFFFu,
            static_cast<float>(args[11].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_stretched(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 6u) {
        rt->renderer()->draw_sprite_stretched(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_stretched_ext(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 8u) {
        rt->renderer()->draw_sprite_stretched(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            static_cast<std::uint32_t>(args[6].as_int32()) & 0x00FFFFFFu,
            static_cast<float>(args[7].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_tiled(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 4u) {
        const auto& v = rt->view(static_cast<std::size_t>(rt->view_current()));
        const float vx = rt->view_enabled() ? static_cast<float>(v.view_x) : 0.0f;
        const float vy = rt->view_enabled() ? static_cast<float>(v.view_y) : 0.0f;
        const float vw = rt->view_enabled() ? static_cast<float>(v.view_w) : static_cast<float>(vm.room_width());
        const float vh = rt->view_enabled() ? static_cast<float>(v.view_h) : static_cast<float>(vm.room_height());
        rt->renderer()->draw_sprite_tiled(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            1.0f, 1.0f, 0xFFFFFFu, 1.0f, vx, vy, vw, vh);
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_tiled_ext(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 8u) {
        const auto& v = rt->view(static_cast<std::size_t>(rt->view_current()));
        const float vx = rt->view_enabled() ? static_cast<float>(v.view_x) : 0.0f;
        const float vy = rt->view_enabled() ? static_cast<float>(v.view_y) : 0.0f;
        const float vw = rt->view_enabled() ? static_cast<float>(v.view_w) : static_cast<float>(vm.room_width());
        const float vh = rt->view_enabled() ? static_cast<float>(v.view_h) : static_cast<float>(vm.room_height());
        rt->renderer()->draw_sprite_tiled(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            static_cast<std::uint32_t>(args[6].as_int32()) & 0x00FFFFFFu,
            static_cast<float>(args[7].as_real()),
            vx, vy, vw, vh);
    }
    return RValue::make_undefined();
}

RValue bi_draw_background(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 3u) {
        rt->renderer()->draw_background(
            args[0].as_int32(),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            false, false, false, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_background_tiled(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 3u) {
        const auto& v = rt->view(static_cast<std::size_t>(rt->view_current()));
        const float vx = rt->view_enabled() ? static_cast<float>(v.view_x) : 0.0f;
        const float vy = rt->view_enabled() ? static_cast<float>(v.view_y) : 0.0f;
        const float vw = rt->view_enabled() ? static_cast<float>(v.view_w) : static_cast<float>(vm.room_width());
        const float vh = rt->view_enabled() ? static_cast<float>(v.view_h) : static_cast<float>(vm.room_height());
        rt->renderer()->draw_background(
            args[0].as_int32(),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            true, true, false, vx, vy, vw, vh);
    }
    return RValue::make_undefined();
}

RValue bi_draw_background_stretched(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 5u) {
        rt->renderer()->draw_background(
            args[0].as_int32(),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            false, false, true,
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_text(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 3u) {
        rt->renderer()->draw_text(
            args[2].to_gml_string(),
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_text_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 5u) {
        rt->renderer()->draw_text(
            args[2].to_gml_string(),
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            1.0f, 1.0f, 0.0f, 0xFFFFFFFFu, -1.0f,
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_text_transformed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 6u) {
        rt->renderer()->draw_text(
            args[2].to_gml_string(),
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_text_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 8u) {
        rt->renderer()->draw_text(
            args[2].to_gml_string(),
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            1.0f, 1.0f, 0.0f,
            static_cast<std::uint32_t>(args[3].as_int32()) & 0x00FFFFFFu,
            static_cast<float>(args[7].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_set_font(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_draw_font(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_draw_get_font(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_real(rt != nullptr ? static_cast<double>(rt->get_draw_font()) : -1.0);
}

RValue bi_draw_set_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_draw_color(static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu);
    }
    return RValue::make_undefined();
}

RValue bi_draw_get_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_real(rt != nullptr ? static_cast<double>(rt->get_draw_color()) : 16777215.0);
}

RValue bi_draw_set_alpha(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_draw_alpha(static_cast<float>(args[0].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_get_alpha(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_real(rt != nullptr ? static_cast<double>(rt->get_draw_alpha()) : 1.0);
}

RValue bi_draw_set_halign(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_draw_halign(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_draw_set_valign(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_draw_valign(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_draw_set_blend_mode(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 1u) {
        const std::int32_t m = std::clamp(args[0].as_int32(), 0, 3);
        rt->renderer()->set_blend_mode(static_cast<BlendMode>(m));
    }
    return RValue::make_undefined();
}

RValue bi_draw_clear(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 1u) {
        rt->renderer()->clear_color(static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_clear_alpha(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 2u) {
        rt->renderer()->clear_color(
            static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu,
            static_cast<float>(args[1].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_rectangle(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 5u) {
        const std::uint32_t c = rt->get_draw_color();
        rt->renderer()->draw_rectangle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            args[4].as_bool(),
            c, c, c, c, rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_rectangle_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 9u) {
        rt->renderer()->draw_rectangle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            args[8].as_bool(),
            static_cast<std::uint32_t>(args[4].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[5].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[6].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[7].as_int32()) & 0xFFFFFFu,
            rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_circle(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 4u) {
        const std::uint32_t c = rt->get_draw_color();
        rt->renderer()->draw_circle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            args[3].as_bool(), c, c, rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_circle_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 6u) {
        rt->renderer()->draw_circle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            args[5].as_bool(),
            static_cast<std::uint32_t>(args[3].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[4].as_int32()) & 0xFFFFFFu,
            rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_ellipse(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 5u) {
        const std::uint32_t c = rt->get_draw_color();
        rt->renderer()->draw_ellipse(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            args[4].as_bool(), c, c, rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_line(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 4u) {
        const std::uint32_t c = rt->get_draw_color();
        rt->renderer()->draw_line(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            1.0f, c, c, rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_line_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 5u) {
        const std::uint32_t c = rt->get_draw_color();
        rt->renderer()->draw_line(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            c, c, rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_triangle(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 7u) {
        const std::uint32_t c = rt->get_draw_color();
        rt->renderer()->draw_triangle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            args[6].as_bool(), c, c, c, rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_point(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 2u) {
        rt->renderer()->draw_point(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            rt->get_draw_color(),
            rt->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_make_color_rgb(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(0.0);
    const std::uint32_t r = static_cast<std::uint32_t>(std::clamp(args[0].as_int32(), 0, 255));
    const std::uint32_t g = static_cast<std::uint32_t>(std::clamp(args[1].as_int32(), 0, 255));
    const std::uint32_t b = static_cast<std::uint32_t>(std::clamp(args[2].as_int32(), 0, 255));
    return RValue::make_real(static_cast<double>(r | (g << 8u) | (b << 16u)));
}

RValue bi_make_color_hsv(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(0.0);
    const double h = std::fmod(std::max(0.0, args[0].as_real()), 256.0) / 255.0 * 6.0;
    const double s = std::clamp(args[1].as_real() / 255.0, 0.0, 1.0);
    const double v = std::clamp(args[2].as_real() / 255.0, 0.0, 1.0);
    const int sector = static_cast<int>(std::floor(h)) % 6;
    const double f = h - std::floor(h);
    const double p = v * (1.0 - s);
    const double q = v * (1.0 - f * s);
    const double t = v * (1.0 - (1.0 - f) * s);
    double r = 0, g = 0, b = 0;
    switch (sector) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
    const std::uint32_t ri = static_cast<std::uint32_t>(std::clamp(std::lround(r * 255.0), 0L, 255L));
    const std::uint32_t gi = static_cast<std::uint32_t>(std::clamp(std::lround(g * 255.0), 0L, 255L));
    const std::uint32_t bi = static_cast<std::uint32_t>(std::clamp(std::lround(b * 255.0), 0L, 255L));
    return RValue::make_real(static_cast<double>(ri | (gi << 8u) | (bi << 16u)));
}

RValue bi_merge_color(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(0.0);
    const std::uint32_t c1 = static_cast<std::uint32_t>(args[0].as_int32());
    const std::uint32_t c2 = static_cast<std::uint32_t>(args[1].as_int32());
    const double t = std::clamp(args[2].as_real(), 0.0, 1.0);
    auto lerp_ch = [t](std::uint32_t a, std::uint32_t b) {
        return static_cast<std::uint32_t>(std::lround(static_cast<double>(a) + (static_cast<double>(b) - static_cast<double>(a)) * t)) & 0xFFu;
    };
    const std::uint32_t r = lerp_ch(c1 & 0xFFu, c2 & 0xFFu);
    const std::uint32_t g = lerp_ch((c1 >> 8u) & 0xFFu, (c2 >> 8u) & 0xFFu);
    const std::uint32_t b = lerp_ch((c1 >> 16u) & 0xFFu, (c2 >> 16u) & 0xFFu);
    return RValue::make_real(static_cast<double>(r | (g << 8u) | (b << 16u)));
}

RValue bi_color_get_red(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? static_cast<double>(static_cast<std::uint32_t>(args[0].as_int32()) & 0xFFu) : 0.0);
}
RValue bi_color_get_green(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? static_cast<double>((static_cast<std::uint32_t>(args[0].as_int32()) >> 8u) & 0xFFu) : 0.0);
}
RValue bi_color_get_blue(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? static_cast<double>((static_cast<std::uint32_t>(args[0].as_int32()) >> 16u) & 0xFFu) : 0.0);
}

RValue bi_string_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_real(0.0);
    float w = 0.0f, h = 0.0f;
    Renderer2D::measure_text_cpu(rt->game_data(), rt->get_draw_font(), args[0].to_gml_string(), w, h);
    return RValue::make_real(static_cast<double>(w));
}

RValue bi_string_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_real(0.0);
    float w = 0.0f, h = 0.0f;
    Renderer2D::measure_text_cpu(rt->game_data(), rt->get_draw_font(), args[0].to_gml_string(), w, h);
    return RValue::make_real(static_cast<double>(h));
}

RValue bi_string_width_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 3u) return RValue::make_real(0.0);
    float w = 0.0f, h = 0.0f;
    Renderer2D::measure_text_cpu(
        rt->game_data(), rt->get_draw_font(), args[0].to_gml_string(), w, h,
        static_cast<float>(args[1].as_real()), static_cast<float>(args[2].as_real()));
    return RValue::make_real(static_cast<double>(w));
}

RValue bi_string_height_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 3u) return RValue::make_real(0.0);
    float w = 0.0f, h = 0.0f;
    Renderer2D::measure_text_cpu(
        rt->game_data(), rt->get_draw_font(), args[0].to_gml_string(), w, h,
        static_cast<float>(args[1].as_real()), static_cast<float>(args[2].as_real()));
    return RValue::make_real(static_cast<double>(h));
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

RValue bi_kb_check(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(rt->input().key_down(args[0].as_int32()));
}

RValue bi_kb_check_pressed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(rt->input().key_pressed(args[0].as_int32()));
}

RValue bi_kb_check_direct(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_bool(rt && argc >= 1u && rt->input().key_down_direct(args[0].as_int32()));
}

RValue bi_kb_check_released(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(rt->input().key_released(args[0].as_int32()));
}

RValue bi_kb_clear(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->input().clear_key(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_mouse_check_button(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(rt->input().mouse_down(args[0].as_int32()));
}

RValue bi_mouse_check_button_pressed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(rt->input().mouse_pressed(args[0].as_int32()));
}

RValue bi_mouse_check_button_released(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(rt->input().mouse_released(args[0].as_int32()));
}

RValue bi_ord(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_real(0.0);
    const std::string s = args[0].to_gml_string();
    return RValue::make_real(s.empty() ? 0.0 : static_cast<double>(static_cast<std::uint8_t>(s[0])));
}

RValue bi_chr(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_string(std::string_view{});
    const char c = static_cast<char>(args[0].as_int32() & 0xFF);
    return RValue::make_string(std::string(1u, c));
}

// ---------------------------------------------------------------------------
// Collisions & Motion
// ---------------------------------------------------------------------------

RValue bi_place_meeting(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (rt == nullptr || inst == nullptr || argc < 3u) return RValue::make_bool(false);
    return RValue::make_bool(
        first_collision_hit(args[2], [&](std::int32_t id) {
            return rt->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), id, false);
        }) != nullptr);
}

RValue bi_place_free(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (rt == nullptr || inst == nullptr || argc < 2u) return RValue::make_bool(true);
    return RValue::make_bool(
        rt->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), -3, true) == nullptr);
}

RValue bi_place_empty(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (rt == nullptr || inst == nullptr || argc < 2u) return RValue::make_bool(true);
    const RValue target = (argc >= 3u) ? args[2] : RValue::make_int32(-3);
    return RValue::make_bool(
        first_collision_hit(target, [&](std::int32_t id) {
            return rt->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), id, false);
        }) == nullptr);
}

RValue bi_instance_place(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (rt == nullptr || inst == nullptr || argc < 3u) return RValue::make_real(-4.0);
    InstanceObject* hit = first_collision_hit(args[2], [&](std::int32_t id) {
        return rt->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), id, false);
    });
    return RValue::make_real(hit != nullptr ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_instance_position(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 3u) return RValue::make_real(-4.0);
    InstanceObject* hit = first_collision_hit(args[2], [&](std::int32_t id) {
        return rt->instance_at_point(args[0].as_real(), args[1].as_real(), id, nullptr);
    });
    return RValue::make_real(hit != nullptr ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_position_meeting(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 3u) return RValue::make_bool(false);
    return RValue::make_bool(
        first_collision_hit(args[2], [&](std::int32_t id) {
            return rt->instance_at_point(args[0].as_real(), args[1].as_real(), id, nullptr);
        }) != nullptr);
}

RValue bi_position_empty(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 2u) return RValue::make_bool(true);
    return RValue::make_bool(
        rt->instance_at_point(args[0].as_real(), args[1].as_real(), -3, nullptr) == nullptr);
}

RValue bi_collision_point(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = get_rt(v);
    if (!r || n < 5u) return RValue::make_real(-4.0);
    const bool prec = a[3].as_bool();
    const InstanceObject* ignore = a[4].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[2], [&](std::int32_t id) {
        return r->collision().instance_at_point(a[0].as_real(), a[1].as_real(), id, ignore, prec);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_collision_rectangle(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = get_rt(v);
    if (!r || n < 7u) return RValue::make_real(-4.0);
    const bool prec = a[5].as_bool();
    const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[4], [&](std::int32_t id) {
        return r->collision().collision_rect(a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), id, prec, ignore);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_collision_circle(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = get_rt(v);
    if (!r || n < 6u) return RValue::make_real(-4.0);
    const bool prec = a[4].as_bool();
    const InstanceObject* ignore = a[5].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[3], [&](std::int32_t id) {
        return r->collision().collision_circle(a[0].as_real(), a[1].as_real(), a[2].as_real(), id, prec, ignore);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_collision_line(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = get_rt(v);
    if (!r || n < 7u) return RValue::make_real(-4.0);
    const bool prec = a[5].as_bool();
    const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[4], [&](std::int32_t id) {
        return r->collision().collision_line(a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), id, prec, ignore);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_move_contact_solid(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    InstanceObject* inst = as_inst(self);
    if (rt != nullptr && inst != nullptr && argc >= 2u) {
        rt->move_contact(*inst, args[0].as_real(), args[1].as_real(), true);
    }
    return RValue::make_undefined();
}

RValue bi_move_contact_all(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    InstanceObject* inst = as_inst(self);
    if (rt != nullptr && inst != nullptr && argc >= 2u) {
        rt->move_contact(*inst, args[0].as_real(), args[1].as_real(), false);
    }
    return RValue::make_undefined();
}

RValue bi_move_outside_solid(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    InstanceObject* inst = as_inst(self);
    if (rt != nullptr && inst != nullptr && argc >= 2u) {
        rt->move_outside(*inst, args[0].as_real(), args[1].as_real(), true);
    }
    return RValue::make_undefined();
}

RValue bi_move_towards_point(Vm&, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 3u) {
        const double dx = args[0].as_real() - inst->x;
        const double dy = args[1].as_real() - inst->y;
        double deg = std::atan2(-dy, dx) * (180.0 / kPi);
        if (deg < 0.0) deg += 360.0;
        inst->direction = deg;
        inst->speed = args[2].as_real();
        const double rad = deg * (kPi / 180.0);
        inst->hspeed = inst->speed * std::cos(rad);
        inst->vspeed = -inst->speed * std::sin(rad);
    }
    return RValue::make_undefined();
}

RValue bi_motion_set(Vm&, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 2u) {
        inst->direction = args[0].as_real();
        inst->speed = args[1].as_real();
        const double rad = inst->direction * (kPi / 180.0);
        inst->hspeed = inst->speed * std::cos(rad);
        inst->vspeed = -inst->speed * std::sin(rad);
    }
    return RValue::make_undefined();
}

RValue bi_motion_add(Vm&, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 2u) {
        const double rad = args[0].as_real() * (kPi / 180.0);
        const double sp = args[1].as_real();
        inst->hspeed += sp * std::cos(rad);
        inst->vspeed -= sp * std::sin(rad);
        inst->speed = std::hypot(inst->hspeed, inst->vspeed);
        if (inst->speed > 0.0) {
            double deg = std::atan2(-inst->vspeed, inst->hspeed) * (180.0 / kPi);
            if (deg < 0.0) deg += 360.0;
            inst->direction = deg;
        }
    }
    return RValue::make_undefined();
}

RValue bi_instance_nearest(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(-4.0);
    const double x = args[0].as_real();
    const double y = args[1].as_real();
    const std::int32_t obj = args[2].as_int32();
    double best_d2 = 1e30;
    std::int32_t best_id = -4;
    vm.for_each_matching_instance(obj, [&](InstanceObject* inst) {
        const double dx = inst->x - x;
        const double dy = inst->y - y;
        const double d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            best_id = inst->instance_id;
        }
        return true;
    });
    return RValue::make_real(static_cast<double>(best_id));
}

RValue bi_instance_furthest(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(-4.0);
    const double x = args[0].as_real();
    const double y = args[1].as_real();
    const std::int32_t obj = args[2].as_int32();
    double best_d2 = -1.0;
    std::int32_t best_id = -4;
    vm.for_each_matching_instance(obj, [&](InstanceObject* inst) {
        const double dx = inst->x - x;
        const double dy = inst->y - y;
        const double d2 = dx * dx + dy * dy;
        if (d2 > best_d2) {
            best_d2 = d2;
            best_id = inst->instance_id;
        }
        return true;
    });
    return RValue::make_real(static_cast<double>(best_id));
}

RValue bi_instance_find(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_real(-4.0);
    const std::int32_t obj = args[0].as_int32();
    std::int32_t n = args[1].as_int32();
    if (n < 0) return RValue::make_real(-4.0);
    std::int32_t found_id = -4;
    vm.for_each_matching_instance(obj, [&](InstanceObject* inst) {
        if (n == 0) {
            found_id = inst->instance_id;
            return false;
        }
        --n;
        return true;
    });
    return RValue::make_real(static_cast<double>(found_id));
}

RValue bi_instance_deactivate_all(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    const bool notme = (argc >= 1u) ? args[0].as_bool() : true;
    for (const auto& inst : vm.instances()) {
        if (!inst || inst->destroyed) continue;
        if (notme && inst.get() == self) continue;
        vm.set_instance_active(inst.get(), false);
    }
    return RValue::make_undefined();
}

RValue bi_instance_deactivate_object(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_undefined();
    const std::int32_t obj = args[0].as_int32();
    vm.for_each_matching_instance(obj, [&](InstanceObject* inst) {
        vm.set_instance_active(inst, false);
        return true;
    });
    return RValue::make_undefined();
}

RValue bi_instance_activate_all(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    for (const auto& inst : vm.instances()) {
        if (inst && !inst->destroyed) {
            vm.set_instance_active(inst.get(), true);
        }
    }
    return RValue::make_undefined();
}

RValue bi_instance_activate_object(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_undefined();
    const std::int32_t obj = args[0].as_int32();
    for (const auto& inst : vm.instances()) {
        if (!inst || inst->destroyed) continue;
        if (obj == -3 || inst->instance_id == obj || vm.is_object_or_ancestor(inst->object_index, obj)) {
            vm.set_instance_active(inst.get(), true);
        }
    }
    return RValue::make_undefined();
}

double bbox_distance(const InstanceBBox& a, const InstanceBBox& b) noexcept {
    const double dx = std::max({0.0, a.left - b.right, b.left - a.right});
    const double dy = std::max({0.0, a.top - b.bottom, b.top - a.bottom});
    return std::hypot(dx, dy);
}

RValue bi_distance_to_point(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    const InstanceObject* inst = as_inst(self);
    if (inst == nullptr || argc < 2u) return RValue::make_real(0.0);
    const double x = args[0].as_real();
    const double y = args[1].as_real();
    return RValue::make_real(bbox_distance(vm.get_runner_bbox(*inst), {x, y, x, y, true}));
}

RValue bi_distance_to_object(Vm& vm, YYObjectBase* self, YYObjectBase* other, const RValue* args, std::size_t argc) {
    constexpr double no_target_distance = 1000000.0;
    const InstanceObject* inst = as_inst(self);
    if (inst == nullptr || argc < 1u) return RValue::make_real(no_target_distance);
    std::int32_t target = args[0].as_int32();
    if (target == -2 && as_inst(other) != nullptr) target = as_inst(other)->instance_id;
    const InstanceBBox box = vm.get_runner_bbox(*inst);
    double best = no_target_distance;
    vm.for_each_matching_instance(target, [&](InstanceObject* candidate) {
        if (candidate != inst) best = std::min(best, bbox_distance(box, vm.get_runner_bbox(*candidate)));
        return best > 0.0;
    });
    return RValue::make_real(best);
}

// ---------------------------------------------------------------------------
// Rooms & Window / Display
// ---------------------------------------------------------------------------

RValue bi_room_goto_next(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    if (GameRuntime* rt = get_rt(vm)) {
        const std::int32_t nxt = rt->next_room_id();
        if (nxt >= 0) vm.request_room_goto(nxt);
    }
    return RValue::make_undefined();
}

RValue bi_room_goto_previous(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    if (GameRuntime* rt = get_rt(vm)) {
        const std::int32_t prev = rt->previous_room_id();
        if (prev >= 0) vm.request_room_goto(prev);
    }
    return RValue::make_undefined();
}

RValue bi_room_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_bool(false);
    const std::int32_t idx = args[0].as_int32();
    return RValue::make_bool(idx >= 0 && static_cast<std::size_t>(idx) < vm.game_data().rooms.size());
}

RValue bi_room_get_name(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_string("");
    const std::int32_t idx = args[0].as_int32();
    if (idx >= 0 && static_cast<std::size_t>(idx) < vm.game_data().rooms.size()) {
        return RValue::make_string(vm.game_data().rooms[static_cast<std::size_t>(idx)].name);
    }
    return RValue::make_string("");
}

RValue bi_game_restart(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.request_game_restart();
    return RValue::make_undefined();
}

RValue bi_window_set_caption(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_room_caption(args[0].to_gml_string());
    }
    return RValue::make_undefined();
}

RValue bi_window_get_caption(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_string(rt != nullptr ? rt->room_caption() : std::string{});
}

RValue bi_window_get_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->window_bridge().get_width) {
        return RValue::make_real(static_cast<double>(rt->window_bridge().get_width()));
    }
    return RValue::make_real(vm.room_width());
}

RValue bi_window_get_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->window_bridge().get_height) {
        return RValue::make_real(static_cast<double>(rt->window_bridge().get_height()));
    }
    return RValue::make_real(vm.room_height());
}

RValue bi_window_set_size(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->window_bridge().set_size && argc >= 2u) {
        rt->window_bridge().set_size(args[0].as_int32(), args[1].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_window_set_fullscreen(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->window_bridge().set_fullscreen && argc >= 1u) {
        rt->window_bridge().set_fullscreen(args[0].as_bool());
    }
    return RValue::make_undefined();
}

RValue bi_window_get_fullscreen(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->window_bridge().is_fullscreen) {
        return RValue::make_bool(rt->window_bridge().is_fullscreen());
    }
    return RValue::make_bool(false);
}

RValue bi_display_get_width(Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_real(1920.0);
}
RValue bi_display_get_height(Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_real(1080.0);
}

RValue bi_display_set_gui_size(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 2u) {
        rt->set_gui_size(args[0].as_real(), args[1].as_real());
    }
    return RValue::make_undefined();
}

RValue bi_display_get_gui_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_real(rt != nullptr ? rt->gui_width() : vm.room_width());
}

RValue bi_display_get_gui_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_real(rt != nullptr ? rt->gui_height() : vm.room_height());
}

RValue bi_url_open(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc >= 1u) {
        log_info("runtime", log_format("url_open('%s') ignored in sandbox", args[0].to_gml_string().c_str()));
    }
    return RValue::make_undefined();
}

// ---------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------

RValue bi_audio_play_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 3u) return RValue::make_real(-1.0);
    const float gain = (argc >= 4u) ? static_cast<float>(args[3].as_real()) : -1.0f;
    const float offset = (argc >= 5u) ? static_cast<float>(args[4].as_real()) : -1.0f;
    const float pitch = (argc >= 6u) ? static_cast<float>(args[5].as_real()) : -1.0f;
    const std::int32_t handle = rt->audio().play_sound(
        args[0].as_int32(), args[1].as_real(), args[2].as_bool(), gain, offset, pitch);
    return RValue::make_real(static_cast<double>(handle));
}

RValue bi_audio_stop_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->audio().stop_sound(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_audio_stop_all(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    if (GameRuntime* rt = get_rt(vm)) rt->audio().stop_all();
    return RValue::make_undefined();
}

RValue bi_audio_is_playing(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(rt->audio().is_playing(args[0].as_int32()));
}

RValue bi_audio_sound_gain(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 3u) {
        rt->audio().set_sound_gain(args[0].as_int32(), static_cast<float>(args[1].as_real()), args[2].as_real());
    }
    return RValue::make_undefined();
}

RValue bi_audio_sound_pitch(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 2u) {
        rt->audio().set_sound_pitch(args[0].as_int32(), static_cast<float>(args[1].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_audio_pause_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->audio().pause_sound(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_audio_resume_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->audio().resume_sound(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_audio_master_gain(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->audio().set_master_gain(static_cast<float>(args[0].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_audio_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_bool(false);
    const std::int32_t id = args[0].as_int32();
    return RValue::make_bool(id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sounds.size());
}

RValue bi_sound_play(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->audio().play_sound(args[0].as_int32(), 0.0, false);
    }
    return RValue::make_undefined();
}

RValue bi_sound_loop(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->audio().play_sound(args[0].as_int32(), 0.0, true);
    }
    return RValue::make_undefined();
}

// ---------------------------------------------------------------------------
// Math, RNG & Strings
// ---------------------------------------------------------------------------

RValue bi_random(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    const double hi = (argc >= 1u) ? args[0].as_real() : 1.0;
    if (rt == nullptr) return RValue::make_real(0.0);
    return RValue::make_real(rt->rng().unit() * hi);
}

RValue bi_random_range(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 2u) return RValue::make_real(0.0);
    const double a = args[0].as_real();
    const double b = args[1].as_real();
    if (rt->rng().native()) return RValue::make_real(std::min(a, b) + rt->rng().unit() * std::fabs(b - a));
    return RValue::make_real(a + rt->rng().unit() * (b - a));
}

RValue bi_irandom(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_real(0.0);
    const std::int64_t n = args[0].as_int64();
    if (rt->rng().native()) {
        const auto magnitude = n < 0 ? 0u - static_cast<std::uint64_t>(n) : static_cast<std::uint64_t>(n);
        const double draw = static_cast<double>(rt->rng().integer63() % (magnitude + 1));
        return RValue::make_real(n < 0 ? -draw : draw);
    }
    if (n <= 0) return RValue::make_real(0.0);
    std::uniform_int_distribution<std::int64_t> dist(0, n);
    return RValue::make_real(static_cast<double>(dist(rt->rng())));
}

RValue bi_irandom_range(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 2u) return RValue::make_real(0.0);
    const std::int64_t a = args[0].as_int64();
    const std::int64_t b = args[1].as_int64();
    const std::int64_t lo = std::min(a, b);
    const std::int64_t hi = std::max(a, b);
    if (rt->rng().native()) {
        const auto span = static_cast<std::uint64_t>(hi) - static_cast<std::uint64_t>(lo) + 1;
        const auto draw = rt->rng().integer63();
        return RValue::make_real(static_cast<double>(lo + static_cast<std::int64_t>(span ? draw % span : draw)));
    }
    std::uniform_int_distribution<std::int64_t> dist(lo, hi);
    return RValue::make_real(static_cast<double>(dist(rt->rng())));
}

RValue bi_randomize(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    if (GameRuntime* rt = get_rt(vm)) {
        const std::uint32_t seed = static_cast<std::uint32_t>(std::time(nullptr)) ^ 0x9E3779B9u;
        rt->set_rng_seed(seed);
        return RValue::make_real(static_cast<double>(seed));
    }
    return RValue::make_real(0.0);
}

RValue bi_random_set_seed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_rng_seed(static_cast<std::uint32_t>(args[0].as_int64()));
        if (rt->rng().native()) return RValue::make_real(0);
    }
    return RValue::make_undefined();
}

RValue bi_random_get_seed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    return RValue::make_real(rt != nullptr ? static_cast<double>(rt->rng_seed()) : 0.0);
}

RValue bi_choose(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) return RValue::make_undefined();
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr) return args[0];
    if (rt->rng().native()) return args[rt->rng()() % argc];
    std::uniform_int_distribution<std::size_t> dist(0u, argc - 1u);
    return args[dist(rt->rng())];
}

RValue bi_lerp(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(0.0);
    const double a = args[0].as_real();
    const double b = args[1].as_real();
    return RValue::make_real(a + (b - a) * args[2].as_real());
}

RValue bi_point_direction(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 4u) return RValue::make_real(0.0);
    double deg = std::atan2(-(args[3].as_real() - args[1].as_real()),
                            args[2].as_real() - args[0].as_real()) * (180.0 / kPi);
    if (deg < 0.0) deg += 360.0;
    return RValue::make_real(deg);
}

RValue bi_point_distance(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 4u) return RValue::make_real(0.0);
    return RValue::make_real(std::hypot(args[2].as_real() - args[0].as_real(), args[3].as_real() - args[1].as_real()));
}

RValue bi_lengthdir_x(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_real(0.0);
    return RValue::make_real(args[0].as_real() * std::cos(args[1].as_real() * (kPi / 180.0)));
}

RValue bi_lengthdir_y(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_real(0.0);
    return RValue::make_real(-args[0].as_real() * std::sin(args[1].as_real() * (kPi / 180.0)));
}

RValue bi_degtorad(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? args[0].as_real() * (kPi / 180.0) : 0.0);
}
RValue bi_radtodeg(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? args[0].as_real() * (180.0 / kPi) : 0.0);
}
RValue bi_dsin(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::sin(args[0].as_real() * (kPi / 180.0)) : 0.0);
}
RValue bi_dcos(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::cos(args[0].as_real() * (kPi / 180.0)) : 0.0);
}
RValue bi_dtan(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::tan(args[0].as_real() * (kPi / 180.0)) : 0.0);
}
RValue bi_arctan2(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 2u ? std::atan2(args[0].as_real(), args[1].as_real()) : 0.0);
}
RValue bi_darctan2(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 2u ? std::atan2(args[0].as_real(), args[1].as_real()) * (180.0 / kPi) : 0.0);
}
RValue bi_angle_difference(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_real(0.0);
    const double diff = std::fmod(args[0].as_real() - args[1].as_real() + 540.0, 360.0) - 180.0;
    return RValue::make_real(diff);
}
RValue bi_frac(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_real(0.0);
    const double v = args[0].as_real();
    return RValue::make_real(v - std::trunc(v));
}
RValue bi_sqr(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_real(0.0);
    const double v = args[0].as_real();
    return RValue::make_real(v * v);
}
RValue bi_ln(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::log(args[0].as_real()) : 0.0);
}
RValue bi_log2(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::log2(args[0].as_real()) : 0.0);
}
RValue bi_log10(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::log10(args[0].as_real()) : 0.0);
}
RValue bi_exp(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::exp(args[0].as_real()) : 0.0);
}
RValue bi_mean(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) return RValue::make_real(0.0);
    double s = 0.0;
    for (std::size_t i = 0; i < argc; ++i) s += args[i].as_real();
    return RValue::make_real(s / static_cast<double>(argc));
}
RValue bi_median(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) return RValue::make_real(0.0);
    std::vector<double> v(argc);
    for (std::size_t i = 0; i < argc; ++i) v[i] = args[i].as_real();
    std::sort(v.begin(), v.end());
    return RValue::make_real(v[argc / 2u]);
}

RValue bi_string_length(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? static_cast<double>(args[0].to_gml_string().size()) : 0.0);
}
RValue bi_string_char_at(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_string("");
    const std::string s = args[0].to_gml_string();
    const std::int32_t idx = std::max(1, args[1].as_int32()) - 1;
    if (idx < 0 || static_cast<std::size_t>(idx) >= s.size()) return RValue::make_string("");
    return RValue::make_string(s.substr(static_cast<std::size_t>(idx), 1u));
}
RValue bi_string_copy(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_string("");
    const std::string s = args[0].to_gml_string();
    const std::int32_t start = std::max(1, args[1].as_int32()) - 1;
    const std::int32_t count = std::max(0, args[2].as_int32());
    if (static_cast<std::size_t>(start) >= s.size() || count == 0) return RValue::make_string("");
    return RValue::make_string(s.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(count)));
}
RValue bi_string_pos(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_real(0.0);
    const std::string sub = args[0].to_gml_string();
    const std::string str = args[1].to_gml_string();
    const std::size_t pos = str.find(sub);
    return RValue::make_real(pos == std::string::npos ? 0.0 : static_cast<double>(pos + 1u));
}
RValue bi_string_replace(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_string("");
    std::string str = args[0].to_gml_string();
    const std::string sub = args[1].to_gml_string();
    const std::string repl = args[2].to_gml_string();
    if (!sub.empty()) {
        if (const std::size_t p = str.find(sub); p != std::string::npos) {
            str.replace(p, sub.size(), repl);
        }
    }
    return RValue::make_string(std::move(str));
}
RValue bi_string_replace_all(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_string("");
    std::string str = args[0].to_gml_string();
    const std::string sub = args[1].to_gml_string();
    const std::string repl = args[2].to_gml_string();
    if (!sub.empty()) {
        std::size_t p = 0;
        while ((p = str.find(sub, p)) != std::string::npos) {
            str.replace(p, sub.size(), repl);
            p += repl.size();
        }
    }
    return RValue::make_string(std::move(str));
}
RValue bi_string_lower(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    std::string s = (argc >= 1u) ? args[0].to_gml_string() : std::string{};
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return RValue::make_string(std::move(s));
}
RValue bi_string_upper(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    std::string s = (argc >= 1u) ? args[0].to_gml_string() : std::string{};
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return RValue::make_string(std::move(s));
}
RValue bi_string_digits(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::string s = (argc >= 1u) ? args[0].to_gml_string() : std::string{};
    std::string out;
    for (char c : s) {
        if (c >= '0' && c <= '9') out.push_back(c);
    }
    return RValue::make_string(std::move(out));
}
RValue bi_string_repeat(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_string("");
    const std::string s = args[0].to_gml_string();
    const std::int32_t cnt = std::max(0, args[1].as_int32());
    std::string out;
    out.reserve(s.size() * static_cast<std::size_t>(cnt));
    for (std::int32_t i = 0; i < cnt; ++i) out += s;
    return RValue::make_string(std::move(out));
}

// ---------------------------------------------------------------------------
// Asset Queries
// ---------------------------------------------------------------------------

RValue bi_sprite_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    return RValue::make_bool(id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sprites.size());
}
RValue bi_sprite_get_number(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    if (id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sprites.size()) {
        return RValue::make_real(static_cast<double>(vm.game_data().sprites[static_cast<std::size_t>(id)].frame_tpag_indices.size()));
    }
    return RValue::make_real(0.0);
}
RValue bi_sprite_get_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    if (id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sprites.size()) {
        return RValue::make_real(static_cast<double>(vm.game_data().sprites[static_cast<std::size_t>(id)].width));
    }
    return RValue::make_real(0.0);
}
RValue bi_sprite_get_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    if (id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sprites.size()) {
        return RValue::make_real(static_cast<double>(vm.game_data().sprites[static_cast<std::size_t>(id)].height));
    }
    return RValue::make_real(0.0);
}
RValue bi_sprite_get_xoffset(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    if (id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sprites.size()) {
        return RValue::make_real(static_cast<double>(vm.game_data().sprites[static_cast<std::size_t>(id)].origin_x));
    }
    return RValue::make_real(0.0);
}
RValue bi_sprite_get_yoffset(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    if (id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sprites.size()) {
        return RValue::make_real(static_cast<double>(vm.game_data().sprites[static_cast<std::size_t>(id)].origin_y));
    }
    return RValue::make_real(0.0);
}
RValue bi_object_get_name(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    if (id >= 0 && static_cast<std::size_t>(id) < vm.game_data().objects.size()) {
        return RValue::make_string(vm.game_data().objects[static_cast<std::size_t>(id)].name);
    }
    return RValue::make_string("");
}
RValue bi_object_get_parent(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t id = (argc >= 1u) ? args[0].as_int32() : -1;
    if (id >= 0 && static_cast<std::size_t>(id) < vm.game_data().objects.size()) {
        return RValue::make_real(static_cast<double>(vm.game_data().objects[static_cast<std::size_t>(id)].parent_id));
    }
    return RValue::make_real(-100.0);
}
RValue bi_object_is_ancestor(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_bool(false);
    return RValue::make_bool(vm.is_object_or_ancestor(args[0].as_int32(), args[1].as_int32()));
}

// ---------------------------------------------------------------------------
// Classic DnD action_* Suite (WAD 8-16 games like BoredEgg & Bobby the slime)
// ---------------------------------------------------------------------------

bool eval_action_cmp(double lhs, double rhs, std::int32_t op, double eps) noexcept {
    switch (op) {
        case 0: return std::fabs(lhs - rhs) <= eps; // equal
        case 1: return lhs < rhs - eps;             // smaller
        case 2: return lhs > rhs + eps;             // larger
        default: return false;
    }
}

RValue bi_action_set_relative(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_action_relative(args[0].as_bool());
    }
    return RValue::make_undefined();
}

RValue bi_action_sprite_set(Vm&, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 3u) {
        const std::int32_t spr = args[0].as_int32();
        if (inst->sprite_index != spr) {
            inst->sprite_index = spr;
            inst->mark_bbox_dirty();
        }
        const double sub = args[1].as_real();
        if (sub >= 0.0) {
            inst->image_index = sub;
        }
        inst->image_speed = args[2].as_real();
    }
    return RValue::make_undefined();
}

RValue bi_action_if_score(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_bool(false);
    return RValue::make_bool(eval_action_cmp(vm.score(), args[0].as_real(), args[1].as_int32(), vm.math_epsilon()));
}

RValue bi_action_set_score(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (argc >= 1u) {
        const double v = args[0].as_real();
        vm.set_score((rt != nullptr && rt->action_relative()) ? (vm.score() + v) : v);
    }
    return RValue::make_undefined();
}

RValue bi_action_set_life(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (argc >= 1u) {
        const double v = args[0].as_real();
        vm.set_lives((rt != nullptr && rt->action_relative()) ? (vm.lives() + v) : v);
    }
    return RValue::make_undefined();
}

RValue bi_action_set_health(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (argc >= 1u) {
        const double v = args[0].as_real();
        vm.set_health((rt != nullptr && rt->action_relative()) ? (vm.health() + v) : v);
    }
    return RValue::make_undefined();
}

RValue bi_action_font(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 2u) {
        rt->set_draw_font(args[0].as_int32());
        rt->set_draw_halign(args[1].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_action_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 1u) {
        rt->set_draw_color(static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu);
    }
    return RValue::make_undefined();
}

RValue bi_action_draw_score(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 3u) {
        double x = args[0].as_real();
        double y = args[1].as_real();
        if (rt->action_relative()) {
            if (const InstanceObject* inst = as_inst(self)) {
                x += inst->x;
                y += inst->y;
            }
        }
        const std::string text = args[2].to_gml_string() + RValue::make_real(vm.score()).to_gml_string();
        rt->renderer()->draw_text(text, static_cast<float>(x), static_cast<float>(y));
    }
    return RValue::make_undefined();
}

RValue bi_action_draw_text(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 3u) {
        double x = args[1].as_real();
        double y = args[2].as_real();
        if (rt->action_relative()) {
            if (const InstanceObject* inst = as_inst(self)) {
                x += inst->x;
                y += inst->y;
            }
        }
        rt->renderer()->draw_text(args[0].to_gml_string(), static_cast<float>(x), static_cast<float>(y));
    }
    return RValue::make_undefined();
}

RValue bi_action_draw_sprite(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && rt->renderer() != nullptr && argc >= 4u) {
        double x = args[1].as_real();
        double y = args[2].as_real();
        if (rt->action_relative()) {
            if (const InstanceObject* inst = as_inst(self)) {
                x += inst->x;
                y += inst->y;
            }
        }
        rt->renderer()->draw_sprite(
            args[0].as_int32(),
            resolve_subimg(args[3].as_int32(), self),
            static_cast<float>(x), static_cast<float>(y));
    }
    return RValue::make_undefined();
}

RValue bi_action_effect(Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    // Procedural particle effects scheduled for Phase 4; safe no-op in Phase 3
    return RValue::make_undefined();
}

RValue bi_action_another_room(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc >= 1u) vm.request_room_goto(args[0].as_int32());
    return RValue::make_undefined();
}

RValue bi_action_current_room(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.request_room_goto(vm.current_room());
    return RValue::make_undefined();
}

RValue bi_action_kill_object(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    if (InstanceObject* inst = as_inst(self)) {
        vm.destroy_instance(inst, true);
    }
    return RValue::make_undefined();
}

RValue bi_action_create_object(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (argc < 3u) return RValue::make_real(-4.0);
    double x = args[1].as_real();
    double y = args[2].as_real();
    if (rt != nullptr && rt->action_relative()) {
        if (const InstanceObject* inst = as_inst(self)) {
            x += inst->x;
            y += inst->y;
        }
    }
    InstanceObject* created = vm.create_instance(x, y, args[0].as_int32());
    return RValue::make_real(created != nullptr ? static_cast<double>(created->instance_id) : -4.0);
}

RValue bi_action_move(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    InstanceObject* inst = as_inst(self);
    if (inst == nullptr || argc < 2u) return RValue::make_undefined();
    const std::string dirs = args[0].to_gml_string();
    std::vector<int> active_slots;
    for (std::size_t i = 0; i < std::min<std::size_t>(dirs.size(), 9u); ++i) {
        if (dirs[i] == '1') active_slots.push_back(static_cast<int>(i));
    }
    if (active_slots.empty()) return RValue::make_undefined();
    std::size_t pick = 0u;
    if (rt != nullptr && active_slots.size() > 1u) {
        std::uniform_int_distribution<std::size_t> dist(0u, active_slots.size() - 1u);
        pick = dist(rt->rng());
    }
    static constexpr double kSlotAngles[9] = {225.0, 270.0, 315.0, 180.0, -1.0, 0.0, 135.0, 90.0, 45.0};
    const double angle = kSlotAngles[active_slots[pick]];
    if (angle < 0.0) {
        inst->speed = 0.0;
        inst->hspeed = 0.0;
        inst->vspeed = 0.0;
    } else {
        const double sp = args[1].as_real();
        const double rad = angle * (kPi / 180.0);
        if (rt != nullptr && rt->action_relative()) {
            inst->hspeed += sp * std::cos(rad);
            inst->vspeed -= sp * std::sin(rad);
            inst->speed = std::hypot(inst->hspeed, inst->vspeed);
        } else {
            inst->direction = angle;
            inst->speed = sp;
            inst->hspeed = sp * std::cos(rad);
            inst->vspeed = -sp * std::sin(rad);
        }
    }
    return RValue::make_undefined();
}

RValue bi_action_set_alarm(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 2u) {
        const std::int32_t slot = args[1].as_int32();
        if (slot >= 0 && slot < InstanceObject::kAlarmCount) {
            auto& timer = inst->alarm[static_cast<std::size_t>(slot)];
            const auto increment = args[0].as_int32();
            timer = (rt && rt->action_relative() && timer >= 0)
                ? static_cast<std::int32_t>(static_cast<std::int64_t>(timer) + increment) : increment;
        }
    }
    return RValue::make_undefined();
}

RValue bi_action_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* rt = get_rt(vm); rt != nullptr && argc >= 2u) {
        rt->audio().play_sound(args[0].as_int32(), 0.0, args[1].as_bool());
    }
    return RValue::make_undefined();
}

RValue bi_action_if_variable(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_bool(false);
    return RValue::make_bool(eval_action_cmp(args[0].as_real(), args[1].as_real(), args[2].as_int32(), vm.math_epsilon()));
}

RValue bi_action_if_number(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_bool(false);
    const double cnt = static_cast<double>(vm.count_instances_of(args[0].as_int32()));
    return RValue::make_bool(eval_action_cmp(cnt, args[1].as_real(), args[2].as_int32(), vm.math_epsilon()));
}

RValue bi_action_if_dice(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    const double sides = args[0].as_real();
    if (sides < 1.0) return RValue::make_bool(true);
    std::uniform_real_distribution<double> dist(0.0, sides);
    return RValue::make_bool(dist(rt->rng()) < 1.0);
}

RValue bi_action_move_to(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 2u) {
        if (rt != nullptr && rt->action_relative()) {
            inst->x += args[0].as_real();
            inst->y += args[1].as_real();
        } else {
            inst->x = args[0].as_real();
            inst->y = args[1].as_real();
        }
        inst->mark_bbox_dirty();
    }
    return RValue::make_undefined();
}

RValue bi_action_move_start(Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    if (InstanceObject* inst = as_inst(self)) {
        inst->x = inst->xstart;
        inst->y = inst->ystart;
        inst->mark_bbox_dirty();
    }
    return RValue::make_undefined();
}

RValue bi_action_reverse_xdir(Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    if (InstanceObject* inst = as_inst(self)) {
        inst->hspeed = -inst->hspeed;
    }
    return RValue::make_undefined();
}

RValue bi_action_reverse_ydir(Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    if (InstanceObject* inst = as_inst(self)) {
        inst->vspeed = -inst->vspeed;
    }
    return RValue::make_undefined();
}

RValue bi_sprite_get_texture(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 2u) return RValue::make_real(-1.0);
    const std::int32_t spr_id = args[0].as_int32();
    const std::int32_t subimg = args[1].as_int32();
    const auto& sprites = rt->game_data().sprites;
    if (spr_id < 0 || static_cast<std::size_t>(spr_id) >= sprites.size()) return RValue::make_real(-1.0);
    const SpriteAsset& spr = sprites[static_cast<std::size_t>(spr_id)];
    if (spr.frame_tpag_indices.empty()) return RValue::make_real(-1.0);
    const std::int32_t n = static_cast<std::int32_t>(spr.frame_tpag_indices.size());
    std::int32_t f = subimg % n;
    if (f < 0) f += n;
    const std::int32_t tpag_idx = spr.frame_tpag_indices[static_cast<std::size_t>(f)];
    if (tpag_idx < 0 || static_cast<std::size_t>(tpag_idx) >= rt->game_data().tpag_items.size()) {
        return RValue::make_real(-1.0);
    }
    return RValue::make_real(static_cast<double>(rt->game_data().tpag_items[static_cast<std::size_t>(tpag_idx)].sheet_id));
}

RValue bi_background_get_texture(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_real(-1.0);
    const std::int32_t bg_id = args[0].as_int32();
    const auto& bgs = rt->game_data().backgrounds;
    if (bg_id < 0 || static_cast<std::size_t>(bg_id) >= bgs.size()) return RValue::make_real(-1.0);
    const std::int32_t tpag_idx = bgs[static_cast<std::size_t>(bg_id)].tpag_index;
    if (tpag_idx < 0 || static_cast<std::size_t>(tpag_idx) >= rt->game_data().tpag_items.size()) {
        return RValue::make_real(-1.0);
    }
    return RValue::make_real(static_cast<double>(rt->game_data().tpag_items[static_cast<std::size_t>(tpag_idx)].sheet_id));
}

RValue bi_font_get_texture(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_real(-1.0);
    const std::int32_t f_id = args[0].as_int32();
    const auto& fonts = rt->game_data().fonts;
    if (f_id < 0 || static_cast<std::size_t>(f_id) >= fonts.size()) return RValue::make_real(-1.0);
    const std::int32_t tpag_idx = fonts[static_cast<std::size_t>(f_id)].tpag_index;
    if (tpag_idx < 0 || static_cast<std::size_t>(tpag_idx) >= rt->game_data().tpag_items.size()) {
        return RValue::make_real(-1.0);
    }
    return RValue::make_real(static_cast<double>(rt->game_data().tpag_items[static_cast<std::size_t>(tpag_idx)].sheet_id));
}

// ---------------------------------------------------------------------------
// Texture Group & Page Residency Built-ins (WAD 17)
// ---------------------------------------------------------------------------

const TextureGroupInfo* find_wad_texture_group(const GameData& data, std::string_view name) {
    const std::string key = ascii_to_lower(name);
    for (const TextureGroupInfo& g : data.texture_groups) {
        if (ascii_to_lower(g.name) == key) return &g;
    }
    return nullptr;
}

RValue make_i32_ref_array(Vm& vm, const std::vector<std::int32_t>& ids) {
    RefArray* arr = vm.heap().alloc_array(ids.size(), vm.current_array_owner());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        arr->elements[i] = RValue::make_real(static_cast<double>(ids[i]));
    }
    return RValue::make_array(arr);
}

RValue bi_texturegroup_get_names(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* rt = get_rt(vm);
    RefArray* arr = vm.heap().alloc_array(0u, vm.current_array_owner());
    if (rt == nullptr) return RValue::make_array(arr);
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        const auto& groups = rt->renderer()->texture_groups();
        arr->elements.reserve(groups.size());
        for (const TextureGroupRuntime& g : groups) {
            arr->elements.push_back(RValue::make_string(g.name));
        }
    } else if (!rt->game_data().texture_groups.empty()) {
        arr->elements.reserve(rt->game_data().texture_groups.size());
        for (const TextureGroupInfo& g : rt->game_data().texture_groups) {
            arr->elements.push_back(RValue::make_string(g.name));
        }
    } else {
        arr->elements.push_back(RValue::make_string("Default"));
    }
    return RValue::make_array(arr);
}

RValue bi_texturegroup_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_bool(false);
    const std::string name = args[0].to_gml_string();
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        return RValue::make_bool(rt->renderer()->texture_group_exists(name));
    }
    if (!rt->game_data().texture_groups.empty()) {
        return RValue::make_bool(find_wad_texture_group(rt->game_data(), name) != nullptr);
    }
    return RValue::make_bool(ascii_to_lower(name) == "default");
}

RValue bi_texturegroup_get_textures(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        const std::int32_t gi = rt->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, rt->renderer()->texture_groups()[static_cast<std::size_t>(gi)].texture_page_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(rt->game_data(), name)) {
        return make_i32_ref_array(vm, g->texture_page_ids);
    } else if (rt->game_data().texture_groups.empty() && ascii_to_lower(name) == "default") {
        RefArray* arr = vm.heap().alloc_array(rt->game_data().textures.size(), vm.current_array_owner());
        for (std::size_t i = 0; i < rt->game_data().textures.size(); ++i) {
            arr->elements[i] = RValue::make_real(static_cast<double>(i));
        }
        return RValue::make_array(arr);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_get_sprites(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        const std::int32_t gi = rt->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, rt->renderer()->texture_groups()[static_cast<std::size_t>(gi)].sprite_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(rt->game_data(), name)) {
        return make_i32_ref_array(vm, g->sprite_ids);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_get_fonts(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        const std::int32_t gi = rt->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, rt->renderer()->texture_groups()[static_cast<std::size_t>(gi)].font_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(rt->game_data(), name)) {
        return make_i32_ref_array(vm, g->font_ids);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_get_tilesets(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        const std::int32_t gi = rt->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, rt->renderer()->texture_groups()[static_cast<std::size_t>(gi)].tileset_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(rt->game_data(), name)) {
        return make_i32_ref_array(vm, g->tileset_ids);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_load(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u || !args[0].is_string()) return RValue::make_real(-1.0);
    const std::string name = args[0].to_gml_string();
    const bool prefetch = (argc >= 2u) ? args[1].as_bool() : true;
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        return RValue::make_real(rt->renderer()->load_texture_group(name, prefetch) ? 0.0 : -1.0);
    }
    const bool exists = !rt->game_data().texture_groups.empty()
        ? (find_wad_texture_group(rt->game_data(), name) != nullptr)
        : (ascii_to_lower(name) == "default");
    return RValue::make_real(exists ? 0.0 : -1.0);
}

RValue bi_texturegroup_unload(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u || !args[0].is_string()) return RValue::make_real(-1.0);
    const std::string name = args[0].to_gml_string();
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        return RValue::make_real(rt->renderer()->unload_texture_group(name) ? 0.0 : -1.0);
    }
    if (const TextureGroupInfo* g = find_wad_texture_group(rt->game_data(), name)) {
        return RValue::make_real(g->load_type != 0u ? 0.0 : -1.0);
    }
    return RValue::make_real(-1.0);
}

RValue bi_texturegroup_get_status(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u || !args[0].is_string()) return RValue::make_real(-1.0);
    const std::string name = args[0].to_gml_string();
    if (rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        return RValue::make_real(static_cast<double>(rt->renderer()->get_texture_group_status(name)));
    }
    if (!rt->game_data().texture_groups.empty()) {
        if (const TextureGroupInfo* g = find_wad_texture_group(rt->game_data(), name)) {
            return RValue::make_real(g->load_type == 0u ? 2.0 : 0.0);
        }
        return RValue::make_real(-1.0);
    }
    return RValue::make_real(ascii_to_lower(name) == "default" ? 2.0 : -1.0);
}

RValue bi_texturegroup_set_mode(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && argc >= 1u && rt->renderer() != nullptr) {
        rt->renderer()->set_texture_group_mode(args[0].as_bool());
    }
    return RValue::make_real(-1.0);
}

RValue bi_texture_is_ready(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt == nullptr || argc < 1u) return RValue::make_real(0.0);
    if (rt->renderer() == nullptr || !rt->renderer()->is_initialized()) {
        return RValue::make_real(1.0);
    }
    if (args[0].is_string()) {
        return RValue::make_real(rt->renderer()->is_texture_group_ready(args[0].as_string_view()) ? 1.0 : 0.0);
    }
    const std::int32_t sid = args[0].as_int32();
    if (sid < 0) return RValue::make_real(0.0);
    return RValue::make_real(rt->renderer()->is_texture_page_ready(static_cast<std::uint32_t>(sid)) ? 1.0 : 0.0);
}

RValue bi_texture_prefetch(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && argc >= 1u && rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        if (args[0].is_string()) {
            (void)rt->renderer()->prefetch_texture_group(args[0].as_string_view());
        } else {
            const std::int32_t sid = args[0].as_int32();
            if (sid >= 0) {
                (void)rt->renderer()->prefetch_texture_page(static_cast<std::uint32_t>(sid));
            }
        }
    }
    return RValue::make_real(-1.0);
}

RValue bi_texture_flush(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* rt = get_rt(vm);
    if (rt != nullptr && argc >= 1u && rt->renderer() != nullptr && rt->renderer()->is_initialized()) {
        if (args[0].is_string()) {
            (void)rt->renderer()->flush_texture_group(args[0].as_string_view());
        } else {
            const std::int32_t sid = args[0].as_int32();
            if (sid >= 0) {
                rt->renderer()->flush_texture_page(static_cast<std::uint32_t>(sid));
            }
        }
    }
    return RValue::make_real(-1.0);
}

} // namespace

void register_2d_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // Drawing
    vm.register_builtin("draw_self", bi_draw_self);
    vm.register_builtin("draw_sprite", bi_draw_sprite);
    vm.register_builtin("draw_sprite_ext", bi_draw_sprite_ext);
    vm.register_builtin("draw_sprite_part", bi_draw_sprite_part);
    vm.register_builtin("draw_sprite_part_ext", bi_draw_sprite_part_ext);
    vm.register_builtin("draw_sprite_stretched", bi_draw_sprite_stretched);
    vm.register_builtin("draw_sprite_stretched_ext", bi_draw_sprite_stretched_ext);
    vm.register_builtin("draw_sprite_tiled", bi_draw_sprite_tiled);
    vm.register_builtin("draw_sprite_tiled_ext", bi_draw_sprite_tiled_ext);
    vm.register_builtin("draw_background", bi_draw_background);
    vm.register_builtin("draw_background_tiled", bi_draw_background_tiled);
    vm.register_builtin("draw_background_stretched", bi_draw_background_stretched);
    vm.register_builtin("draw_text", bi_draw_text);
    vm.register_builtin("draw_text_ext", bi_draw_text_ext);
    vm.register_builtin("draw_text_transformed", bi_draw_text_transformed);
    vm.register_builtin("draw_text_color", bi_draw_text_color);
    vm.register_builtin("draw_text_colour", bi_draw_text_color);
    vm.register_builtin("draw_set_font", bi_draw_set_font);
    vm.register_builtin("draw_get_font", bi_draw_get_font);
    vm.register_builtin("draw_set_color", bi_draw_set_color);
    vm.register_builtin("draw_set_colour", bi_draw_set_color);
    vm.register_builtin("draw_get_color", bi_draw_get_color);
    vm.register_builtin("draw_get_colour", bi_draw_get_color);
    vm.register_builtin("draw_set_alpha", bi_draw_set_alpha);
    vm.register_builtin("draw_get_alpha", bi_draw_get_alpha);
    vm.register_builtin("draw_set_halign", bi_draw_set_halign);
    vm.register_builtin("draw_set_valign", bi_draw_set_valign);
    vm.register_builtin("draw_set_blend_mode", bi_draw_set_blend_mode);
    vm.register_builtin("gpu_set_blendmode", bi_draw_set_blend_mode);
    vm.register_builtin("draw_clear", bi_draw_clear);
    vm.register_builtin("draw_clear_alpha", bi_draw_clear_alpha);
    vm.register_builtin("draw_rectangle", bi_draw_rectangle);
    vm.register_builtin("draw_rectangle_color", bi_draw_rectangle_color);
    vm.register_builtin("draw_rectangle_colour", bi_draw_rectangle_color);
    vm.register_builtin("draw_circle", bi_draw_circle);
    vm.register_builtin("draw_circle_color", bi_draw_circle_color);
    vm.register_builtin("draw_circle_colour", bi_draw_circle_color);
    vm.register_builtin("draw_ellipse", bi_draw_ellipse);
    vm.register_builtin("draw_line", bi_draw_line);
    vm.register_builtin("draw_line_width", bi_draw_line_width);
    vm.register_builtin("draw_triangle", bi_draw_triangle);
    vm.register_builtin("draw_point", bi_draw_point);
    vm.register_builtin("make_color_rgb", bi_make_color_rgb);
    vm.register_builtin("make_colour_rgb", bi_make_color_rgb);
    vm.register_builtin("make_color_hsv", bi_make_color_hsv);
    vm.register_builtin("make_colour_hsv", bi_make_color_hsv);
    vm.register_builtin("merge_color", bi_merge_color);
    vm.register_builtin("merge_colour", bi_merge_color);
    vm.register_builtin("color_get_red", bi_color_get_red);
    vm.register_builtin("colour_get_red", bi_color_get_red);
    vm.register_builtin("color_get_green", bi_color_get_green);
    vm.register_builtin("colour_get_green", bi_color_get_green);
    vm.register_builtin("color_get_blue", bi_color_get_blue);
    vm.register_builtin("colour_get_blue", bi_color_get_blue);
    vm.register_builtin("string_width", bi_string_width);
    vm.register_builtin("string_height", bi_string_height);
    vm.register_builtin("string_width_ext", bi_string_width_ext);
    vm.register_builtin("string_height_ext", bi_string_height_ext);

    // Input (overrides VM headless keyboard_check stub with full InputState!)
    vm.register_builtin("keyboard_check", bi_kb_check);
    vm.register_builtin("keyboard_check_direct", bi_kb_check_direct);
    vm.register_builtin("keyboard_check_pressed", bi_kb_check_pressed);
    vm.register_builtin("keyboard_check_released", bi_kb_check_released);
    vm.register_builtin("keyboard_clear", bi_kb_clear);
    vm.register_builtin("mouse_check_button", bi_mouse_check_button);
    vm.register_builtin("mouse_check_button_pressed", bi_mouse_check_button_pressed);
    vm.register_builtin("mouse_check_button_released", bi_mouse_check_button_released);
    vm.register_builtin("ord", bi_ord);
    vm.register_builtin("chr", bi_chr);

    // Collisions & Motion
    vm.register_builtin("place_meeting", bi_place_meeting);
    vm.register_builtin("place_free", bi_place_free);
    vm.register_builtin("place_empty", bi_place_empty);
    vm.register_builtin("instance_place", bi_instance_place);
    vm.register_builtin("instance_position", bi_instance_position);
    vm.register_builtin("position_meeting", bi_position_meeting);
    vm.register_builtin("position_empty", bi_position_empty);
    vm.register_builtin("collision_point", bi_collision_point);
    vm.register_builtin("collision_rectangle", bi_collision_rectangle);
    vm.register_builtin("collision_circle", bi_collision_circle);
    vm.register_builtin("collision_line", bi_collision_line);
    vm.register_builtin("move_contact_solid", bi_move_contact_solid);
    vm.register_builtin("move_contact_all", bi_move_contact_all);
    vm.register_builtin("move_outside_solid", bi_move_outside_solid);
    vm.register_builtin("move_towards_point", bi_move_towards_point);
    vm.register_builtin("motion_set", bi_motion_set);
    vm.register_builtin("motion_add", bi_motion_add);
    vm.register_builtin("instance_nearest", bi_instance_nearest);
    vm.register_builtin("instance_furthest", bi_instance_furthest);
    vm.register_builtin("instance_find", bi_instance_find);
    vm.register_builtin("instance_deactivate_all", bi_instance_deactivate_all);
    vm.register_builtin("instance_deactivate_object", bi_instance_deactivate_object);
    vm.register_builtin("instance_activate_all", bi_instance_activate_all);
    vm.register_builtin("instance_activate_object", bi_instance_activate_object);
    vm.register_builtin("distance_to_point", bi_distance_to_point);
    vm.register_builtin("distance_to_object", bi_distance_to_object);

    // Rooms & Window / Display
    vm.register_builtin("room_goto_next", bi_room_goto_next);
    vm.register_builtin("room_goto_previous", bi_room_goto_previous);
    vm.register_builtin("room_exists", bi_room_exists);
    vm.register_builtin("room_get_name", bi_room_get_name);
    vm.register_builtin("game_restart", bi_game_restart);
    vm.register_builtin("window_set_caption", bi_window_set_caption);
    vm.register_builtin("window_get_caption", bi_window_get_caption);
    vm.register_builtin("window_get_width", bi_window_get_width);
    vm.register_builtin("window_get_height", bi_window_get_height);
    vm.register_builtin("window_set_size", bi_window_set_size);
    vm.register_builtin("window_set_fullscreen", bi_window_set_fullscreen);
    vm.register_builtin("window_get_fullscreen", bi_window_get_fullscreen);
    vm.register_builtin("display_get_width", bi_display_get_width);
    vm.register_builtin("display_get_height", bi_display_get_height);
    vm.register_builtin("display_set_gui_size", bi_display_set_gui_size);
    vm.register_builtin("display_get_gui_width", bi_display_get_gui_width);
    vm.register_builtin("display_get_gui_height", bi_display_get_gui_height);
    vm.register_builtin("url_open", bi_url_open);

    // Audio
    vm.register_builtin("audio_play_sound", bi_audio_play_sound);
    vm.register_builtin("audio_stop_sound", bi_audio_stop_sound);
    vm.register_builtin("audio_stop_all", bi_audio_stop_all);
    vm.register_builtin("audio_is_playing", bi_audio_is_playing);
    vm.register_builtin("audio_sound_gain", bi_audio_sound_gain);
    vm.register_builtin("audio_sound_pitch", bi_audio_sound_pitch);
    vm.register_builtin("audio_pause_sound", bi_audio_pause_sound);
    vm.register_builtin("audio_resume_sound", bi_audio_resume_sound);
    vm.register_builtin("audio_master_gain", bi_audio_master_gain);
    vm.register_builtin("audio_exists", bi_audio_exists);
    vm.register_builtin("sound_play", bi_sound_play);
    vm.register_builtin("sound_loop", bi_sound_loop);
    vm.register_builtin("sound_stop", bi_audio_stop_sound);
    vm.register_builtin("sound_stop_all", bi_audio_stop_all);
    vm.register_builtin("sound_isplaying", bi_audio_is_playing);

    // Math, RNG & Strings
    vm.register_builtin("random", bi_random);
    vm.register_builtin("random_range", bi_random_range);
    vm.register_builtin("irandom", bi_irandom);
    vm.register_builtin("irandom_range", bi_irandom_range);
    vm.register_builtin("randomize", bi_randomize);
    vm.register_builtin("random_use_old_version", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* rt = get_rt(v); rt && n) rt->rng().use_old_polynomial(a[0].as_int32() > 0);
        return RValue::make_undefined();
    });
    vm.register_builtin("random_set_seed", bi_random_set_seed);
    vm.register_builtin("random_get_seed", bi_random_get_seed);
    vm.register_builtin("choose", bi_choose);
    vm.register_builtin("lerp", bi_lerp);
    vm.register_builtin("point_direction", bi_point_direction);
    vm.register_builtin("point_distance", bi_point_distance);
    vm.register_builtin("lengthdir_x", bi_lengthdir_x);
    vm.register_builtin("lengthdir_y", bi_lengthdir_y);
    vm.register_builtin("degtorad", bi_degtorad);
    vm.register_builtin("radtodeg", bi_radtodeg);
    vm.register_builtin("dsin", bi_dsin);
    vm.register_builtin("dcos", bi_dcos);
    vm.register_builtin("dtan", bi_dtan);
    vm.register_builtin("arctan2", bi_arctan2);
    vm.register_builtin("darctan2", bi_darctan2);
    vm.register_builtin("angle_difference", bi_angle_difference);
    vm.register_builtin("frac", bi_frac);
    vm.register_builtin("sqr", bi_sqr);
    vm.register_builtin("ln", bi_ln);
    vm.register_builtin("log2", bi_log2);
    vm.register_builtin("log10", bi_log10);
    vm.register_builtin("exp", bi_exp);
    vm.register_builtin("mean", bi_mean);
    vm.register_builtin("median", bi_median);
    vm.register_builtin("string_length", bi_string_length);
    vm.register_builtin("string_char_at", bi_string_char_at);
    vm.register_builtin("string_copy", bi_string_copy);
    vm.register_builtin("string_pos", bi_string_pos);
    vm.register_builtin("string_replace", bi_string_replace);
    vm.register_builtin("string_replace_all", bi_string_replace_all);
    vm.register_builtin("string_lower", bi_string_lower);
    vm.register_builtin("string_upper", bi_string_upper);
    vm.register_builtin("string_digits", bi_string_digits);
    vm.register_builtin("string_repeat", bi_string_repeat);

    // Assets
    vm.register_builtin("sprite_exists", bi_sprite_exists);
    vm.register_builtin("sprite_get_number", bi_sprite_get_number);
    vm.register_builtin("sprite_get_width", bi_sprite_get_width);
    vm.register_builtin("sprite_get_height", bi_sprite_get_height);
    vm.register_builtin("sprite_get_xoffset", bi_sprite_get_xoffset);
    vm.register_builtin("sprite_get_yoffset", bi_sprite_get_yoffset);
    vm.register_builtin("sprite_get_texture", bi_sprite_get_texture);
    vm.register_builtin("background_get_texture", bi_background_get_texture);
    vm.register_builtin("font_get_texture", bi_font_get_texture);
    vm.register_builtin("object_get_name", bi_object_get_name);
    vm.register_builtin("object_get_parent", bi_object_get_parent);
    vm.register_builtin("object_is_ancestor", bi_object_is_ancestor);

    // Texture groups & residency (WAD 17)
    vm.register_builtin("texturegroup_get_names", bi_texturegroup_get_names);
    vm.register_builtin("texturegroup_exists", bi_texturegroup_exists);
    vm.register_builtin("texturegroup_get_textures", bi_texturegroup_get_textures);
    vm.register_builtin("texturegroup_get_sprites", bi_texturegroup_get_sprites);
    vm.register_builtin("texturegroup_get_fonts", bi_texturegroup_get_fonts);
    vm.register_builtin("texturegroup_get_tilesets", bi_texturegroup_get_tilesets);
    vm.register_builtin("texturegroup_load", bi_texturegroup_load);
    vm.register_builtin("texturegroup_unload", bi_texturegroup_unload);
    vm.register_builtin("texturegroup_get_status", bi_texturegroup_get_status);
    vm.register_builtin("texturegroup_set_mode", bi_texturegroup_set_mode);
    vm.register_builtin("texture_is_ready", bi_texture_is_ready);
    vm.register_builtin("texture_prefetch", bi_texture_prefetch);
    vm.register_builtin("texture_flush", bi_texture_flush);

    // Classic DnD action_*
    vm.register_builtin("action_set_relative", bi_action_set_relative);
    vm.register_builtin("action_sprite_set", bi_action_sprite_set);
    vm.register_builtin("action_if_score", bi_action_if_score);
    vm.register_builtin("action_set_score", bi_action_set_score);
    vm.register_builtin("action_set_life", bi_action_set_life);
    vm.register_builtin("action_set_health", bi_action_set_health);
    vm.register_builtin("action_font", bi_action_font);
    vm.register_builtin("action_color", bi_action_color);
    vm.register_builtin("action_draw_score", bi_action_draw_score);
    vm.register_builtin("action_draw_text", bi_action_draw_text);
    vm.register_builtin("action_draw_sprite", bi_action_draw_sprite);
    vm.register_builtin("action_effect", bi_action_effect);
    vm.register_builtin("action_next_room", bi_room_goto_next);
    vm.register_builtin("action_previous_room", bi_room_goto_previous);
    vm.register_builtin("action_another_room", bi_action_another_room);
    vm.register_builtin("action_current_room", bi_action_current_room);
    vm.register_builtin("action_end_game", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        v.request_game_end();
        return RValue::make_undefined();
    });
    vm.register_builtin("action_restart_game", bi_game_restart);
    vm.register_builtin("action_kill_object", bi_action_kill_object);
    vm.register_builtin("action_create_object", bi_action_create_object);
    vm.register_builtin("action_move", bi_action_move);
    vm.register_builtin("action_set_alarm", bi_action_set_alarm);
    vm.register_builtin("action_sound", bi_action_sound);
    vm.register_builtin("action_if_variable", bi_action_if_variable);
    vm.register_builtin("action_if_number", bi_action_if_number);
    vm.register_builtin("action_if_dice", bi_action_if_dice);
    vm.register_builtin("action_move_to", bi_action_move_to);
    vm.register_builtin("action_move_start", bi_action_move_start);
    vm.register_builtin("action_reverse_xdir", bi_action_reverse_xdir);
    vm.register_builtin("action_reverse_ydir", bi_action_reverse_ydir);
}

} // namespace gms
