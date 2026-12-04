#include "runtime/game_runtime.h"

#include "core/log.h"
#include "core/utf8.h"
#include "ext/extension_registry.h"
#include "gfx/mat4.h"
#include "gfx/renderer.h"
#include "physics/physics_world.h"
#include "platform/net.h"
#include "platform/vfs.h"
#include "runtime/asset_manager.h"
#include "runtime/camera_manager.h"
#include "runtime/ds_manager.h"
#include "runtime/file_ini_manager.h"
#include "runtime/fx_manager.h"
#include "runtime/json_value.h"
#include "runtime/layer_manager.h"
#include "runtime/sequence_manager.h"
#include "runtime/ui_layer_manager.h"
#include "vm/vm.h"

#include <yoga/Yoga.h>
#include <yyjson.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

std::string hash_to_newline(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1u < s.size() && s[i + 1u] == '#') {
            out.push_back('#');
            ++i;
        } else if (s[i] == '#') {
            out.push_back('\n');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

template<DialogKind Kind, bool Async = false, bool Numeric = false>
RValue bi_dialog(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    auto* runtime = rt(vm);
    if (!runtime) return RValue::make_undefined();
    DialogRequest request;
    request.kind = Kind;
    request.prompt = argc ? args[0].to_gml_string() : "";
    if constexpr (Kind == DialogKind::Choice) {
        for (std::size_t i = 0; i < request.buttons.size(); ++i) {
            request.buttons[i] = i + 1 < argc ? args[i + 1].to_gml_string() : "";
        }
        if (request.buttons == std::array<std::string, 3>{}) request.buttons[0] = "OK";
    } else if constexpr (Kind == DialogKind::Question) {
        request.buttons = {"Yes", "No", ""};
    } else if constexpr (Kind == DialogKind::Input) {
        request.buttons = {"OK", "Cancel", ""};
        if (argc > 1) request.initial = args[1].to_gml_string();
    }
    if (!runtime->game_data().profile.is_gms2) {
        if constexpr (Kind == DialogKind::Input) request.initial = hash_to_newline(request.initial);
        if constexpr (Kind == DialogKind::Message || Kind == DialogKind::Question) request.prompt = hash_to_newline(request.prompt);
    }
    auto& host = runtime->window_bridge();
    if constexpr (Kind == DialogKind::Error) log_error("gml", request.prompt);
    if constexpr (Kind == DialogKind::Message) {
        if (!host.show_dialog) vm.emit_debug_message(request.prompt);
    }
    if constexpr (Async) {
        runtime->input().clear_io();
        return RValue::make_real(runtime->queue_dialog(std::move(request)));
    }
    DialogReply reply;
    if (host.show_dialog) reply = host.show_dialog(request);
    else if constexpr (Kind == DialogKind::Input) reply = {1, request.initial};
    runtime->input().clear_io();
    if constexpr (Kind == DialogKind::Error) {
        if (argc > 1 && args[1].as_bool()) vm.request_game_end();
    }
    if constexpr (Kind == DialogKind::Question) return RValue::make_bool(reply.button == 1);
    if constexpr (Kind == DialogKind::Choice) return RValue::make_real(reply.button);
    if constexpr (Numeric) return RValue::make_real(std::strtod(reply.text.c_str(), nullptr));
    if constexpr (Kind == DialogKind::Input) return RValue::make_string(std::move(reply.text));
    return RValue::make_undefined();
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

template<auto Field>
RValue bi_set_stencil(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc != 1u) {
        vm.throw_runtime_error("Stencil setter requires one argument");
        return RValue::make_real(-1.0);
    }
    auto* r = rt(vm);
    StencilState state = r && r->renderer() ? r->renderer()->get_stencil() : StencilState{};
    if constexpr (std::is_same_v<decltype(Field), bool StencilState::*>) {
        state.*Field = args[0].as_bool();
    } else {
        const auto value = static_cast<std::uint32_t>(args[0].as_int64());
        if constexpr (Field == &StencilState::func || Field == &StencilState::fail ||
                      Field == &StencilState::depth_fail || Field == &StencilState::pass) {
            if (value < 1u || value > 8u) {
                vm.throw_runtime_error("Invalid stencil comparison or operation");
                return RValue::make_real(-1.0);
            }
        }
        state.*Field = value;
    }
    if (r && r->renderer()) r->renderer()->set_stencil(state);
    return RValue::make_real(-1.0);
}

template<auto Field>
RValue bi_get_stencil(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t argc) {
    if (argc != 0u) vm.throw_runtime_error("Stencil getter takes no arguments");
    auto* r = rt(vm);
    const auto& state = r && r->renderer() ? r->renderer()->get_stencil() : StencilState{};
    return RValue::make_real(state.*Field);
}

RValue bi_draw_self(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr) {
        if (const InstanceObject* inst = as_inst(self)) {
            runtime->draw_instance_self(*inst);
        }
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 4u) {
        runtime->renderer()->draw_sprite(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            1.0f, 1.0f, 0.0f, 0xFFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_ext(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 9u) {
        runtime->renderer()->draw_sprite(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 8u) {
        runtime->renderer()->draw_sprite_part(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 12u) {
        runtime->renderer()->draw_sprite_part(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 6u) {
        runtime->renderer()->draw_sprite_stretched(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 8u) {
        runtime->renderer()->draw_sprite_stretched(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 4u) {
        const auto& v = runtime->view(static_cast<std::size_t>(runtime->view_current()));
        const float vx = runtime->view_enabled() ? static_cast<float>(v.view_x) : 0.0f;
        const float vy = runtime->view_enabled() ? static_cast<float>(v.view_y) : 0.0f;
        const float vw = runtime->view_enabled() ? static_cast<float>(v.view_w) : static_cast<float>(vm.room_width());
        const float vh = runtime->view_enabled() ? static_cast<float>(v.view_h) : static_cast<float>(vm.room_height());
        runtime->renderer()->draw_sprite_tiled(
            args[0].as_int32(),
            resolve_subimg(args[1].as_int32(), self),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            1.0f, 1.0f, 0xFFFFFFu, 1.0f, vx, vy, vw, vh);
    }
    return RValue::make_undefined();
}

RValue bi_draw_sprite_tiled_ext(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 8u) {
        const auto& v = runtime->view(static_cast<std::size_t>(runtime->view_current()));
        const float vx = runtime->view_enabled() ? static_cast<float>(v.view_x) : 0.0f;
        const float vy = runtime->view_enabled() ? static_cast<float>(v.view_y) : 0.0f;
        const float vw = runtime->view_enabled() ? static_cast<float>(v.view_w) : static_cast<float>(vm.room_width());
        const float vh = runtime->view_enabled() ? static_cast<float>(v.view_h) : static_cast<float>(vm.room_height());
        runtime->renderer()->draw_sprite_tiled(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 3u) {
        runtime->renderer()->draw_background(
            args[0].as_int32(),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            false, false, false, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_background_tiled(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 3u) {
        const auto& v = runtime->view(static_cast<std::size_t>(runtime->view_current()));
        const float vx = runtime->view_enabled() ? static_cast<float>(v.view_x) : 0.0f;
        const float vy = runtime->view_enabled() ? static_cast<float>(v.view_y) : 0.0f;
        const float vw = runtime->view_enabled() ? static_cast<float>(v.view_w) : static_cast<float>(vm.room_width());
        const float vh = runtime->view_enabled() ? static_cast<float>(v.view_h) : static_cast<float>(vm.room_height());
        runtime->renderer()->draw_background(
            args[0].as_int32(),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            true, true, false, vx, vy, vw, vh);
    }
    return RValue::make_undefined();
}

RValue bi_draw_background_stretched(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 5u) {
        runtime->renderer()->draw_background(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 3u) {
        runtime->renderer()->draw_text(
            args[2].to_gml_string(),
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_text_ext(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 5u) {
        runtime->renderer()->draw_text(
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
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 6u) {
        runtime->renderer()->draw_text(
            args[2].to_gml_string(),
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_set_font(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_draw_font(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_draw_get_font(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_real(runtime != nullptr ? static_cast<double>(runtime->get_draw_font()) : -1.0);
}

RValue bi_draw_set_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_draw_color(static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu);
    }
    return RValue::make_undefined();
}

RValue bi_draw_get_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_real(runtime != nullptr ? static_cast<double>(runtime->get_draw_color()) : 16777215.0);
}

RValue bi_draw_set_alpha(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_draw_alpha(static_cast<float>(args[0].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_get_alpha(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_real(runtime != nullptr ? static_cast<double>(runtime->get_draw_alpha()) : 1.0);
}

RValue bi_draw_set_halign(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_draw_halign(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_draw_set_valign(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_draw_valign(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_draw_set_blend_mode(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 1u) {
        const std::int32_t m = std::clamp(args[0].as_int32(), 0, 3);
        runtime->renderer()->set_blend_mode(static_cast<BlendMode>(m));
    }
    return RValue::make_undefined();
}

RValue bi_draw_clear(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 1u) {
        runtime->renderer()->clear_color(static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu, 1.0f);
    }
    return RValue::make_undefined();
}

RValue bi_draw_clear_alpha(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 2u) {
        runtime->renderer()->clear_color(
            static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu,
            static_cast<float>(args[1].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_draw_rectangle(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 5u) {
        const std::uint32_t c = runtime->get_draw_color();
        runtime->renderer()->draw_rectangle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            args[4].as_bool(),
            c, c, c, c, runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_rectangle_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 9u) {
        runtime->renderer()->draw_rectangle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            args[8].as_bool(),
            static_cast<std::uint32_t>(args[4].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[5].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[6].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[7].as_int32()) & 0xFFFFFFu,
            runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_circle(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 4u) {
        const std::uint32_t c = runtime->get_draw_color();
        runtime->renderer()->draw_circle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            args[3].as_bool(), c, c, runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_circle_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 6u) {
        runtime->renderer()->draw_circle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            args[5].as_bool(),
            static_cast<std::uint32_t>(args[3].as_int32()) & 0xFFFFFFu,
            static_cast<std::uint32_t>(args[4].as_int32()) & 0xFFFFFFu,
            runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_ellipse(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 5u) {
        const std::uint32_t c = runtime->get_draw_color();
        runtime->renderer()->draw_ellipse(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            args[4].as_bool(), c, c, runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_line(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 4u) {
        const std::uint32_t c = runtime->get_draw_color();
        runtime->renderer()->draw_line(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            1.0f, c, c, runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_line_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 5u) {
        const std::uint32_t c = runtime->get_draw_color();
        runtime->renderer()->draw_line(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            c, c, runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_triangle(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 7u) {
        const std::uint32_t c = runtime->get_draw_color();
        runtime->renderer()->draw_triangle(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            static_cast<float>(args[2].as_real()),
            static_cast<float>(args[3].as_real()),
            static_cast<float>(args[4].as_real()),
            static_cast<float>(args[5].as_real()),
            args[6].as_bool(), c, c, c, runtime->get_draw_alpha());
    }
    return RValue::make_undefined();
}

RValue bi_draw_point(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 2u) {
        runtime->renderer()->draw_point(
            static_cast<float>(args[0].as_real()),
            static_cast<float>(args[1].as_real()),
            runtime->get_draw_color(),
            runtime->get_draw_alpha());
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

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

RValue bi_kb_check(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(runtime->input().key_down(args[0].as_int32()));
}

RValue bi_kb_check_pressed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(runtime->input().key_pressed(args[0].as_int32()));
}

RValue bi_kb_check_direct(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_bool(runtime && argc >= 1u && runtime->input().key_down_direct(args[0].as_int32()));
}

RValue bi_kb_check_released(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(runtime->input().key_released(args[0].as_int32()));
}

RValue bi_kb_clear(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->input().clear_key(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_mouse_check_button(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(runtime->input().mouse_down(args[0].as_int32()));
}

RValue bi_mouse_check_button_pressed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(runtime->input().mouse_pressed(args[0].as_int32()));
}

RValue bi_mouse_check_button_released(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(runtime->input().mouse_released(args[0].as_int32()));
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
    GameRuntime* runtime = rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (runtime == nullptr || inst == nullptr || argc < 3u) return RValue::make_bool(false);
    return RValue::make_bool(
        first_collision_hit(args[2], [&](std::int32_t id) {
            return runtime->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), id, false);
        }) != nullptr);
}

RValue bi_place_free(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (runtime == nullptr || inst == nullptr || argc < 2u) return RValue::make_bool(true);
    return RValue::make_bool(
        runtime->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), -3, true) == nullptr);
}

RValue bi_place_empty(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (runtime == nullptr || inst == nullptr || argc < 2u) return RValue::make_bool(true);
    const RValue target = (argc >= 3u) ? args[2] : RValue::make_int32(-3);
    return RValue::make_bool(
        first_collision_hit(target, [&](std::int32_t id) {
            return runtime->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), id, false);
        }) == nullptr);
}

RValue bi_instance_place(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    const InstanceObject* inst = as_inst(self);
    if (runtime == nullptr || inst == nullptr || argc < 3u) return RValue::make_real(-4.0);
    InstanceObject* hit = first_collision_hit(args[2], [&](std::int32_t id) {
        return runtime->instance_place_at(*inst, args[0].as_real(), args[1].as_real(), id, false);
    });
    return RValue::make_real(hit != nullptr ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_instance_position(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 3u) return RValue::make_real(-4.0);
    InstanceObject* hit = first_collision_hit(args[2], [&](std::int32_t id) {
        return runtime->instance_at_point(args[0].as_real(), args[1].as_real(), id, nullptr);
    });
    return RValue::make_real(hit != nullptr ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_position_meeting(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 3u) return RValue::make_bool(false);
    return RValue::make_bool(
        first_collision_hit(args[2], [&](std::int32_t id) {
            return runtime->instance_at_point(args[0].as_real(), args[1].as_real(), id, nullptr);
        }) != nullptr);
}

RValue bi_position_empty(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 2u) return RValue::make_bool(true);
    return RValue::make_bool(
        runtime->instance_at_point(args[0].as_real(), args[1].as_real(), -3, nullptr) == nullptr);
}

RValue bi_collision_point(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    if (!r || n < 5u) return RValue::make_real(-4.0);
    const bool prec = a[3].as_bool();
    const InstanceObject* ignore = a[4].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[2], [&](std::int32_t id) {
        return r->collision().instance_at_point(a[0].as_real(), a[1].as_real(), id, ignore, prec);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_collision_rectangle(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    if (!r || n < 7u) return RValue::make_real(-4.0);
    const bool prec = a[5].as_bool();
    const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[4], [&](std::int32_t id) {
        return r->collision().collision_rect(a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), id, prec, ignore);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_collision_circle(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    if (!r || n < 6u) return RValue::make_real(-4.0);
    const bool prec = a[4].as_bool();
    const InstanceObject* ignore = a[5].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[3], [&](std::int32_t id) {
        return r->collision().collision_circle(a[0].as_real(), a[1].as_real(), a[2].as_real(), id, prec, ignore);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_collision_line(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    if (!r || n < 7u) return RValue::make_real(-4.0);
    const bool prec = a[5].as_bool();
    const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
    InstanceObject* hit = first_collision_hit(a[4], [&](std::int32_t id) {
        return r->collision().collision_line(a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), id, prec, ignore);
    });
    return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
}

RValue bi_move_contact_solid(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    InstanceObject* inst = as_inst(self);
    if (runtime != nullptr && inst != nullptr && argc >= 2u) {
        runtime->move_contact(*inst, args[0].as_real(), args[1].as_real(), true);
    }
    return RValue::make_undefined();
}

RValue bi_move_contact_all(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    InstanceObject* inst = as_inst(self);
    if (runtime != nullptr && inst != nullptr && argc >= 2u) {
        runtime->move_contact(*inst, args[0].as_real(), args[1].as_real(), false);
    }
    return RValue::make_undefined();
}

RValue bi_move_outside_solid(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    InstanceObject* inst = as_inst(self);
    if (runtime != nullptr && inst != nullptr && argc >= 2u) {
        runtime->move_outside(*inst, args[0].as_real(), args[1].as_real(), true);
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
    if (GameRuntime* runtime = rt(vm)) {
        const std::int32_t nxt = runtime->next_room_id();
        if (nxt >= 0) vm.request_room_goto(nxt);
    }
    return RValue::make_undefined();
}

RValue bi_room_goto_previous(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    if (GameRuntime* runtime = rt(vm)) {
        const std::int32_t prev = runtime->previous_room_id();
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
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_room_caption(args[0].to_gml_string());
    }
    return RValue::make_undefined();
}

RValue bi_window_get_caption(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_string(runtime != nullptr ? runtime->room_caption() : std::string{});
}

RValue bi_window_get_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->window_bridge().get_width) {
        return RValue::make_real(static_cast<double>(runtime->window_bridge().get_width()));
    }
    return RValue::make_real(vm.room_width());
}

RValue bi_window_get_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->window_bridge().get_height) {
        return RValue::make_real(static_cast<double>(runtime->window_bridge().get_height()));
    }
    return RValue::make_real(vm.room_height());
}

RValue bi_window_set_size(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->window_bridge().set_size && argc >= 2u) {
        runtime->window_bridge().set_size(args[0].as_int32(), args[1].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_window_set_fullscreen(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->window_bridge().set_fullscreen && argc >= 1u) {
        runtime->window_bridge().set_fullscreen(args[0].as_bool());
    }
    return RValue::make_undefined();
}

RValue bi_window_get_fullscreen(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->window_bridge().is_fullscreen) {
        return RValue::make_bool(runtime->window_bridge().is_fullscreen());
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
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 2u) {
        runtime->set_gui_size(args[0].as_real(), args[1].as_real());
    }
    return RValue::make_undefined();
}

RValue bi_display_get_gui_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_real(runtime != nullptr ? runtime->gui_width() : vm.room_width());
}

RValue bi_display_get_gui_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_real(runtime != nullptr ? runtime->gui_height() : vm.room_height());
}

// ---------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------

RValue bi_audio_play_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 3u) return RValue::make_real(-1.0);
    const float gain = (argc >= 4u) ? static_cast<float>(args[3].as_real()) : -1.0f;
    const float offset = (argc >= 5u) ? static_cast<float>(args[4].as_real()) : -1.0f;
    const float pitch = (argc >= 6u) ? static_cast<float>(args[5].as_real()) : -1.0f;
    const std::int32_t handle = runtime->audio().play_sound(
        args[0].as_int32(), args[1].as_real(), args[2].as_bool(), gain, offset, pitch);
    return RValue::make_real(static_cast<double>(handle));
}

RValue bi_audio_stop_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->audio().stop_sound(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_audio_stop_all(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    if (GameRuntime* runtime = rt(vm)) runtime->audio().stop_all();
    return RValue::make_undefined();
}

RValue bi_audio_is_playing(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(runtime->audio().is_playing(args[0].as_int32()));
}

RValue bi_audio_sound_gain(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 3u) {
        runtime->audio().set_sound_gain(args[0].as_int32(), static_cast<float>(args[1].as_real()), args[2].as_real());
    }
    return RValue::make_undefined();
}

RValue bi_audio_sound_pitch(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 2u) {
        runtime->audio().set_sound_pitch(args[0].as_int32(), static_cast<float>(args[1].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_audio_pause_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->audio().pause_sound(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_audio_resume_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->audio().resume_sound(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_audio_master_gain(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->audio().set_master_gain(static_cast<float>(args[0].as_real()));
    }
    return RValue::make_undefined();
}

RValue bi_audio_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_bool(false);
    const std::int32_t id = args[0].as_int32();
    return RValue::make_bool(id >= 0 && static_cast<std::size_t>(id) < vm.game_data().sounds.size());
}

// ---------------------------------------------------------------------------
// Math, RNG & Strings
// ---------------------------------------------------------------------------

RValue bi_random(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    const double hi = (argc >= 1u) ? args[0].as_real() : 1.0;
    if (runtime == nullptr) return RValue::make_real(0.0);
    return RValue::make_real(runtime->rng().unit() * hi);
}

RValue bi_random_range(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 2u) return RValue::make_real(0.0);
    const double a = args[0].as_real();
    const double b = args[1].as_real();
    if (runtime->rng().native()) return RValue::make_real(std::min(a, b) + runtime->rng().unit() * std::fabs(b - a));
    return RValue::make_real(a + runtime->rng().unit() * (b - a));
}

RValue bi_irandom(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_real(0.0);
    const std::int64_t n = args[0].as_int64();
    if (runtime->rng().native()) {
        const auto magnitude = n < 0 ? 0u - static_cast<std::uint64_t>(n) : static_cast<std::uint64_t>(n);
        const double draw = static_cast<double>(runtime->rng().integer63() % (magnitude + 1));
        return RValue::make_real(n < 0 ? -draw : draw);
    }
    if (n <= 0) return RValue::make_real(0.0);
    std::uniform_int_distribution<std::int64_t> dist(0, n);
    return RValue::make_real(static_cast<double>(dist(runtime->rng())));
}

RValue bi_irandom_range(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 2u) return RValue::make_real(0.0);
    const std::int64_t a = args[0].as_int64();
    const std::int64_t b = args[1].as_int64();
    const std::int64_t lo = std::min(a, b);
    const std::int64_t hi = std::max(a, b);
    if (runtime->rng().native()) {
        const auto span = static_cast<std::uint64_t>(hi) - static_cast<std::uint64_t>(lo) + 1;
        const auto draw = runtime->rng().integer63();
        return RValue::make_real(static_cast<double>(lo + static_cast<std::int64_t>(span ? draw % span : draw)));
    }
    std::uniform_int_distribution<std::int64_t> dist(lo, hi);
    return RValue::make_real(static_cast<double>(dist(runtime->rng())));
}

RValue bi_randomize(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    if (GameRuntime* runtime = rt(vm)) {
        const std::uint32_t seed = static_cast<std::uint32_t>(std::time(nullptr)) ^ 0x9E3779B9u;
        runtime->set_rng_seed(seed);
        return RValue::make_real(static_cast<double>(seed));
    }
    return RValue::make_real(0.0);
}

RValue bi_random_set_seed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_rng_seed(static_cast<std::uint32_t>(args[0].as_int64()));
        if (runtime->rng().native()) return RValue::make_real(0);
    }
    return RValue::make_undefined();
}

RValue bi_random_get_seed(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    GameRuntime* runtime = rt(vm);
    return RValue::make_real(runtime != nullptr ? static_cast<double>(runtime->rng_seed()) : 0.0);
}

RValue bi_choose(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) return RValue::make_undefined();
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr) return args[0];
    if (runtime->rng().native()) return args[runtime->rng()() % argc];
    std::uniform_int_distribution<std::size_t> dist(0u, argc - 1u);
    return args[dist(runtime->rng())];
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
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_action_relative(args[0].as_bool());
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
    GameRuntime* runtime = rt(vm);
    if (argc >= 1u) {
        const double v = args[0].as_real();
        vm.set_score((runtime != nullptr && runtime->action_relative()) ? (vm.score() + v) : v);
    }
    return RValue::make_undefined();
}

RValue bi_action_set_life(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (argc >= 1u) {
        const double v = args[0].as_real();
        vm.set_lives((runtime != nullptr && runtime->action_relative()) ? (vm.lives() + v) : v);
    }
    return RValue::make_undefined();
}

RValue bi_action_set_health(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (argc >= 1u) {
        const double v = args[0].as_real();
        vm.set_health((runtime != nullptr && runtime->action_relative()) ? (vm.health() + v) : v);
    }
    return RValue::make_undefined();
}

RValue bi_action_font(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 2u) {
        runtime->set_draw_font(args[0].as_int32());
        runtime->set_draw_halign(args[1].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_action_color(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 1u) {
        runtime->set_draw_color(static_cast<std::uint32_t>(args[0].as_int32()) & 0x00FFFFFFu);
    }
    return RValue::make_undefined();
}

RValue bi_action_draw_score(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 3u) {
        double x = args[0].as_real();
        double y = args[1].as_real();
        if (runtime->action_relative()) {
            if (const InstanceObject* inst = as_inst(self)) {
                x += inst->x;
                y += inst->y;
            }
        }
        const std::string text = args[2].to_gml_string() + RValue::make_real(vm.score()).to_gml_string();
        runtime->renderer()->draw_text(text, static_cast<float>(x), static_cast<float>(y));
    }
    return RValue::make_undefined();
}

RValue bi_action_draw_text(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 3u) {
        double x = args[1].as_real();
        double y = args[2].as_real();
        if (runtime->action_relative()) {
            if (const InstanceObject* inst = as_inst(self)) {
                x += inst->x;
                y += inst->y;
            }
        }
        runtime->renderer()->draw_text(args[0].to_gml_string(), static_cast<float>(x), static_cast<float>(y));
    }
    return RValue::make_undefined();
}

RValue bi_action_draw_sprite(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && runtime->renderer() != nullptr && argc >= 4u) {
        double x = args[1].as_real();
        double y = args[2].as_real();
        if (runtime->action_relative()) {
            if (const InstanceObject* inst = as_inst(self)) {
                x += inst->x;
                y += inst->y;
            }
        }
        runtime->renderer()->draw_sprite(
            args[0].as_int32(),
            resolve_subimg(args[3].as_int32(), self),
            static_cast<float>(x), static_cast<float>(y));
    }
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
    GameRuntime* runtime = rt(vm);
    if (argc < 3u) return RValue::make_real(-4.0);
    double x = args[1].as_real();
    double y = args[2].as_real();
    if (runtime != nullptr && runtime->action_relative()) {
        if (const InstanceObject* inst = as_inst(self)) {
            x += inst->x;
            y += inst->y;
        }
    }
    InstanceObject* created = vm.create_instance(x, y, args[0].as_int32());
    return RValue::make_real(created != nullptr ? static_cast<double>(created->instance_id) : -4.0);
}

RValue bi_action_move(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    InstanceObject* inst = as_inst(self);
    if (inst == nullptr || argc < 2u) return RValue::make_undefined();
    const std::string dirs = args[0].to_gml_string();
    std::vector<int> active_slots;
    for (std::size_t i = 0; i < std::min<std::size_t>(dirs.size(), 9u); ++i) {
        if (dirs[i] == '1') active_slots.push_back(static_cast<int>(i));
    }
    if (active_slots.empty()) return RValue::make_undefined();
    std::size_t pick = 0u;
    if (runtime != nullptr && active_slots.size() > 1u) {
        std::uniform_int_distribution<std::size_t> dist(0u, active_slots.size() - 1u);
        pick = dist(runtime->rng());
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
        if (runtime != nullptr && runtime->action_relative()) {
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
    GameRuntime* runtime = rt(vm);
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 2u) {
        const std::int32_t slot = args[1].as_int32();
        if (slot >= 0 && slot < InstanceObject::kAlarmCount) {
            auto& timer = inst->alarm[static_cast<std::size_t>(slot)];
            const auto increment = args[0].as_int32();
            timer = (runtime && runtime->action_relative() && timer >= 0)
                ? static_cast<std::int32_t>(static_cast<std::int64_t>(timer) + increment) : increment;
        }
    }
    return RValue::make_undefined();
}

RValue bi_action_sound(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (GameRuntime* runtime = rt(vm); runtime != nullptr && argc >= 2u) {
        runtime->audio().play_sound(args[0].as_int32(), 0.0, args[1].as_bool());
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
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    const double sides = args[0].as_real();
    if (sides < 1.0) return RValue::make_bool(true);
    std::uniform_real_distribution<double> dist(0.0, sides);
    return RValue::make_bool(dist(runtime->rng()) < 1.0);
}

RValue bi_action_move_to(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    InstanceObject* inst = as_inst(self);
    if (inst != nullptr && argc >= 2u) {
        if (runtime != nullptr && runtime->action_relative()) {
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
    GameRuntime* runtime = rt(vm);
    RefArray* arr = vm.heap().alloc_array(0u, vm.current_array_owner());
    if (runtime == nullptr) return RValue::make_array(arr);
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        const auto& groups = runtime->renderer()->texture_groups();
        arr->elements.reserve(groups.size());
        for (const TextureGroupRuntime& g : groups) {
            arr->elements.push_back(RValue::make_string(g.name));
        }
    } else if (!runtime->game_data().texture_groups.empty()) {
        arr->elements.reserve(runtime->game_data().texture_groups.size());
        for (const TextureGroupInfo& g : runtime->game_data().texture_groups) {
            arr->elements.push_back(RValue::make_string(g.name));
        }
    } else {
        arr->elements.push_back(RValue::make_string("Default"));
    }
    return RValue::make_array(arr);
}

RValue bi_texturegroup_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_bool(false);
    const std::string name = args[0].to_gml_string();
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        return RValue::make_bool(runtime->renderer()->texture_group_exists(name));
    }
    if (!runtime->game_data().texture_groups.empty()) {
        return RValue::make_bool(find_wad_texture_group(runtime->game_data(), name) != nullptr);
    }
    return RValue::make_bool(ascii_to_lower(name) == "default");
}

RValue bi_texturegroup_get_textures(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        const std::int32_t gi = runtime->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, runtime->renderer()->texture_groups()[static_cast<std::size_t>(gi)].texture_page_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(runtime->game_data(), name)) {
        return make_i32_ref_array(vm, g->texture_page_ids);
    } else if (runtime->game_data().texture_groups.empty() && ascii_to_lower(name) == "default") {
        RefArray* arr = vm.heap().alloc_array(runtime->game_data().textures.size(), vm.current_array_owner());
        for (std::size_t i = 0; i < runtime->game_data().textures.size(); ++i) {
            arr->elements[i] = RValue::make_real(static_cast<double>(i));
        }
        return RValue::make_array(arr);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_get_sprites(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        const std::int32_t gi = runtime->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, runtime->renderer()->texture_groups()[static_cast<std::size_t>(gi)].sprite_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(runtime->game_data(), name)) {
        return make_i32_ref_array(vm, g->sprite_ids);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_get_fonts(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        const std::int32_t gi = runtime->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, runtime->renderer()->texture_groups()[static_cast<std::size_t>(gi)].font_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(runtime->game_data(), name)) {
        return make_i32_ref_array(vm, g->font_ids);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_get_tilesets(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const std::string name = args[0].to_gml_string();
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        const std::int32_t gi = runtime->renderer()->find_texture_group_index(name);
        if (gi >= 0) {
            return make_i32_ref_array(vm, runtime->renderer()->texture_groups()[static_cast<std::size_t>(gi)].tileset_ids);
        }
    } else if (const TextureGroupInfo* g = find_wad_texture_group(runtime->game_data(), name)) {
        return make_i32_ref_array(vm, g->tileset_ids);
    }
    return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
}

RValue bi_texturegroup_load(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u || !args[0].is_string()) return RValue::make_real(-1.0);
    const std::string name = args[0].to_gml_string();
    const bool prefetch = (argc >= 2u) ? args[1].as_bool() : true;
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        return RValue::make_real(runtime->renderer()->load_texture_group(name, prefetch) ? 0.0 : -1.0);
    }
    const bool exists = !runtime->game_data().texture_groups.empty()
        ? (find_wad_texture_group(runtime->game_data(), name) != nullptr)
        : (ascii_to_lower(name) == "default");
    return RValue::make_real(exists ? 0.0 : -1.0);
}

RValue bi_texturegroup_unload(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u || !args[0].is_string()) return RValue::make_real(-1.0);
    const std::string name = args[0].to_gml_string();
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        return RValue::make_real(runtime->renderer()->unload_texture_group(name) ? 0.0 : -1.0);
    }
    if (const TextureGroupInfo* g = find_wad_texture_group(runtime->game_data(), name)) {
        return RValue::make_real(g->load_type != 0u ? 0.0 : -1.0);
    }
    return RValue::make_real(-1.0);
}

RValue bi_texturegroup_get_status(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u || !args[0].is_string()) return RValue::make_real(-1.0);
    const std::string name = args[0].to_gml_string();
    if (runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        return RValue::make_real(static_cast<double>(runtime->renderer()->get_texture_group_status(name)));
    }
    if (!runtime->game_data().texture_groups.empty()) {
        if (const TextureGroupInfo* g = find_wad_texture_group(runtime->game_data(), name)) {
            return RValue::make_real(g->load_type == 0u ? 2.0 : 0.0);
        }
        return RValue::make_real(-1.0);
    }
    return RValue::make_real(ascii_to_lower(name) == "default" ? 2.0 : -1.0);
}

RValue bi_texturegroup_set_mode(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && argc >= 1u && runtime->renderer() != nullptr) {
        runtime->renderer()->set_texture_group_mode(args[0].as_bool());
    }
    return RValue::make_real(-1.0);
}

RValue bi_texture_is_ready(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime == nullptr || argc < 1u) return RValue::make_real(0.0);
    if (runtime->renderer() == nullptr || !runtime->renderer()->is_initialized()) {
        return RValue::make_real(1.0);
    }
    if (args[0].is_string()) {
        return RValue::make_real(runtime->renderer()->is_texture_group_ready(args[0].as_string_view()) ? 1.0 : 0.0);
    }
    const std::int32_t sid = args[0].as_int32();
    if (sid < 0) return RValue::make_real(0.0);
    return RValue::make_real(runtime->renderer()->is_texture_page_ready(static_cast<std::uint32_t>(sid)) ? 1.0 : 0.0);
}

RValue bi_texture_prefetch(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && argc >= 1u && runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        if (args[0].is_string()) {
            (void)runtime->renderer()->prefetch_texture_group(args[0].as_string_view());
        } else {
            const std::int32_t sid = args[0].as_int32();
            if (sid >= 0) {
                (void)runtime->renderer()->prefetch_texture_page(static_cast<std::uint32_t>(sid));
            }
        }
    }
    return RValue::make_real(-1.0);
}

RValue bi_texture_flush(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    GameRuntime* runtime = rt(vm);
    if (runtime != nullptr && argc >= 1u && runtime->renderer() != nullptr && runtime->renderer()->is_initialized()) {
        if (args[0].is_string()) {
            (void)runtime->renderer()->flush_texture_group(args[0].as_string_view());
        } else {
            const std::int32_t sid = args[0].as_int32();
            if (sid >= 0) {
                runtime->renderer()->flush_texture_page(static_cast<std::uint32_t>(sid));
            }
        }
    }
    return RValue::make_real(-1.0);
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

RValue bi_sprite_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm); return RValue::make_bool(r && n >= 1u && r->assets().sprite_exists(a[0].as_int32()));
}
RValue bi_sprite_get_name(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_string(s ? s->name : "<undefined>");
}
RValue bi_sprite_get_number(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->frame_count()) : 0.0);
}
RValue bi_sprite_get_width(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->width) : 0.0);
}
RValue bi_sprite_get_height(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->height) : 0.0);
}
RValue bi_sprite_get_xoffset(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->origin_x) : 0.0);
}
RValue bi_sprite_get_yoffset(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->origin_y) : 0.0);
}
RValue bi_sprite_get_bbox_left(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_left) : 0.0);
}
RValue bi_sprite_get_bbox_right(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_right) : 0.0);
}
RValue bi_sprite_get_bbox_top(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_top) : 0.0);
}
RValue bi_sprite_get_bbox_bottom(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    const SpriteAsset* s = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
    return RValue::make_real(s ? static_cast<double>(s->bbox_bottom) : 0.0);
}

RValue bi_sprite_add(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(vm);
    if (!r || n < 6u) return RValue::make_real(-1.0);
    return RValue::make_real(static_cast<double>(r->assets().sprite_add_from_file(
        r->vfs(), a[0].to_gml_string(), a[1].as_int32(), a[2].as_bool(), a[4].as_int32(), a[5].as_int32())));
}
RValue bi_sprite_create_from_surface(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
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
RValue bi_sprite_add_from_surface(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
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
RValue bi_sprite_create_from_screen(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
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

// ---------------------------------------------------------------------------
// Civil Calendar <-> GameMaker OLE Automation TDateTime (days since 1899-12-30)
// ---------------------------------------------------------------------------

constexpr std::int64_t kGmEpochOffsetDays = 25569; // 1970-01-01 minus 1899-12-30

inline std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) noexcept {
    y -= (m <= 2u) ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m > 2u ? (m - 3u) : (m + 9u)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

inline void civil_from_days(std::int64_t z, int& y, int& m, int& d) noexcept {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const std::int64_t yr = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    const unsigned day = doy - (153u * mp + 2u) / 5u + 1u;
    const unsigned month = (mp < 10u) ? (mp + 3u) : (mp - 9u);
    y = static_cast<int>(yr + (month <= 2u ? 1 : 0));
    m = static_cast<int>(month);
    d = static_cast<int>(day);
}

inline double make_gm_datetime(int year, int month, int day, int hour, int minute, int second) noexcept {
    const unsigned m = static_cast<unsigned>(std::clamp(month, 1, 12));
    const unsigned d = static_cast<unsigned>(std::clamp(day, 1, 31));
    const std::int64_t gm_days = days_from_civil(year, m, d) + kGmEpochOffsetDays;
    const double frac = (hour * 3600.0 + minute * 60.0 + second) / 86400.0;
    return static_cast<double>(gm_days) + frac;
}

struct GmDateParts {
    int year = 1899;
    int month = 12;
    int day = 30;
    int weekday = 6; // 0=Sunday..6=Saturday
    int hour = 0;
    int minute = 0;
    int second = 0;
};

inline GmDateParts split_gm_datetime(double dt) noexcept {
    const std::int64_t total_sec = static_cast<std::int64_t>(std::llround(dt * 86400.0));
    std::int64_t gm_days = total_sec / 86400;
    std::int64_t sec_of_day = total_sec % 86400;
    if (sec_of_day < 0) {
        sec_of_day += 86400;
        --gm_days;
    }
    const std::int64_t unix_days = gm_days - kGmEpochOffsetDays;
    GmDateParts p{};
    civil_from_days(unix_days, p.year, p.month, p.day);
    p.weekday = static_cast<int>(((unix_days + 4) % 7 + 7) % 7);
    p.hour = static_cast<int>(sec_of_day / 3600);
    p.minute = static_cast<int>((sec_of_day % 3600) / 60);
    p.second = static_cast<int>(sec_of_day % 60);
    return p;
}

inline std::string utf8_slice_cp(std::string_view s, std::size_t start_cp, std::size_t count_cp) {
    std::string out;
    std::size_t cur = 0, idx = 0;
    while (cur < s.size() && idx < start_cp) {
        (void)utf8_decode_next(s, cur);
        ++idx;
    }
    const std::size_t byte_start = cur;
    std::size_t taken = 0;
    while (cur < s.size() && taken < count_cp) {
        (void)utf8_decode_next(s, cur);
        ++taken;
    }
    out.assign(s.data() + byte_start, cur - byte_start);
    return out;
}

inline std::int32_t resolve_room_next(const GameData& data, std::int32_t room_id) noexcept {
    const auto& order = data.gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 0; i + 1u < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == room_id) {
                return static_cast<std::int32_t>(order[i + 1u]);
            }
        }
        return -1;
    }
    if (room_id >= 0 && static_cast<std::size_t>(room_id + 1) < data.rooms.size()) {
        return room_id + 1;
    }
    return -1;
}

inline std::int32_t resolve_room_previous(const GameData& data, std::int32_t room_id) noexcept {
    const auto& order = data.gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 1u; i < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == room_id) {
                return static_cast<std::int32_t>(order[i - 1u]);
            }
        }
        return -1;
    }
    return (room_id > 0 && static_cast<std::size_t>(room_id) < data.rooms.size()) ? (room_id - 1) : -1;
}

template<auto Read>
RValue bi_ds_read(Vm& v, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    auto* r = rt(v);
    if (r && argc >= 2) {
        (void)(r->ds().*Read)(args[0].as_int32(), args[1].as_string_view(), argc == 3 && args[2].as_int32() > 0);
    }
    return r && r->game_data().profile.asset_era >= AssetEra::GMS2_3
        ? RValue::make_undefined() : RValue::make_real(0);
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

void sync_cam_view(GameRuntime* r, std::int32_t cid) {
    if (!r) return;
    const int vi = r->cameras().find_view_for_camera(cid);
    if (vi >= 0) r->cameras().sync_camera_to_view(vi, r->view(static_cast<std::size_t>(vi)));
}

std::string codepoint_to_utf8(std::uint32_t cp) {
    std::string out;
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    return out;
}

RValue make_nineslice_struct(Vm& vm, const SpriteNineSlice& ns) {
    StructObject* st = vm.heap().alloc_struct();
    st->set_var("left", RValue::make_real(static_cast<double>(ns.left)));
    st->set_var("top", RValue::make_real(static_cast<double>(ns.top)));
    st->set_var("right", RValue::make_real(static_cast<double>(ns.right)));
    st->set_var("bottom", RValue::make_real(static_cast<double>(ns.bottom)));
    st->set_var("enabled", RValue::make_bool(ns.enabled));
    RefArray* tm = vm.heap().alloc_array(5u, vm.current_array_owner());
    for (std::size_t i = 0; i < 5u; ++i) {
        tm->elements[i] = RValue::make_real(static_cast<double>(ns.tile_mode[i]));
    }
    st->set_var("tilemode", RValue::make_array(tm));
    return RValue::make_object(st);
}

SpriteNineSlice parse_nineslice_struct(const RValue& v) {
    SpriteNineSlice ns{};
    if (!v.is_object() || v.v.obj == nullptr) return ns;
    const YYObjectBase* obj = v.v.obj;
    if (const RValue* f = obj->find_var("left")) ns.left = f->as_int32();
    if (const RValue* f = obj->find_var("top")) ns.top = f->as_int32();
    if (const RValue* f = obj->find_var("right")) ns.right = f->as_int32();
    if (const RValue* f = obj->find_var("bottom")) ns.bottom = f->as_int32();
    if (const RValue* f = obj->find_var("enabled")) ns.enabled = f->as_bool();
    if (const RValue* f = obj->find_var("tilemode"); f && f->is_array() && f->v.arr) {
        for (std::size_t i = 0; i < 5u && i < f->v.arr->elements.size(); ++i) {
            ns.tile_mode[i] = static_cast<std::uint32_t>(std::clamp(f->v.arr->elements[i].as_int32(), 0, 4));
        }
    }
    return ns;
}

inline bool is_callable_value(Vm& vm, const RValue& val) noexcept {
    if (val.is_method()) return true;
    if (val.is_ref()) {
        return val.ref_type() == AssetRefType::Function || val.ref_type() == AssetRefType::Script;
    }
    if (val.kind == ValueKind::Real || val.kind == ValueKind::Int32 || val.kind == ValueKind::Int64) {
        const std::int32_t sid = val.as_int32();
        if (sid >= 0 && static_cast<std::size_t>(sid) < vm.game_data().scripts.size()) {
            return vm.game_data().scripts[static_cast<std::size_t>(sid)].code_id >= 0;
        }
    }
    return false;
}

inline RValue invoke_cb(
    Vm& vm, const RValue& fn, YYObjectBase* self, const RValue* args, std::size_t argc) {
    auto res = vm.call_value(fn, self, self, args, argc, false);
    if (!res) {
        return RValue::make_undefined();
    }
    return std::move(res.value());
}

// ---------------------------------------------------------------------------
// GM Array Slice Helper (handles negative offsets & negative reverse lengths)
// ---------------------------------------------------------------------------
inline void resolve_array_slice(
    std::size_t len, const RValue* args, std::size_t argc, std::size_t offset_arg_idx,
    std::int64_t& out_start, std::int64_t& out_count, std::int64_t& out_step) noexcept {
    if (len == 0u) {
        out_start = 0;
        out_count = 0;
        out_step = 1;
        return;
    }
    const std::int64_t n = static_cast<std::int64_t>(len);
    std::int64_t offset = (argc > offset_arg_idx && !args[offset_arg_idx].is_undefined())
        ? args[offset_arg_idx].as_int64() : 0;
    if (offset < 0) offset = n + offset;
    if (offset < 0) offset = 0;
    if (offset >= n) {
        out_start = n;
        out_count = 0;
        out_step = 1;
        return;
    }

    const bool has_len = (argc > offset_arg_idx + 1u && !args[offset_arg_idx + 1u].is_undefined());
    std::int64_t req_len = has_len ? args[offset_arg_idx + 1u].as_int64() : (n - offset);
    if (req_len == 0) {
        out_start = offset;
        out_count = 0;
        out_step = 1;
        return;
    }
    if (req_len < 0) {
        out_start = offset;
        out_step = -1;
        out_count = std::min(-req_len, offset + 1);
    } else {
        out_start = offset;
        out_step = 1;
        out_count = std::min(req_len, n - offset);
    }
}

// ---------------------------------------------------------------------------
// JSON Parse / Stringify Helpers (yyjson)
// ---------------------------------------------------------------------------

RValue json_to_rvalue(
    Vm& vm, YYObjectBase* self, yyjson_val* val, const RValue* filter_fn, const RValue& key_rv, int depth) {
    if (val == nullptr || depth > 128) return RValue::make_undefined();
    RValue out = RValue::make_undefined();
    Vm::ScopedRoot root(vm, out);
    switch (yyjson_get_type(val)) {
        case YYJSON_TYPE_NULL:
            out = RValue::make_undefined();
            break;
        case YYJSON_TYPE_BOOL:
            out = RValue::make_bool(yyjson_get_bool(val));
            break;
        case YYJSON_TYPE_NUM:
            if (yyjson_is_sint(val)) {
                const std::int64_t iv = yyjson_get_sint(val);
                if (iv >= -9007199254740992LL && iv <= 9007199254740992LL) {
                    out = RValue::make_real(static_cast<double>(iv));
                } else {
                    out = RValue::make_int64(iv);
                }
            } else if (yyjson_is_uint(val)) {
                const std::uint64_t uv = yyjson_get_uint(val);
                if (uv <= 9007199254740992ULL) {
                    out = RValue::make_real(static_cast<double>(uv));
                } else {
                    out = RValue::make_int64(static_cast<std::int64_t>(uv));
                }
            } else {
                out = RValue::make_real(yyjson_get_real(val));
            }
            break;
        case YYJSON_TYPE_STR:
            out = decode_json_string(vm, {yyjson_get_str(val), yyjson_get_len(val)});
            break;
        case YYJSON_TYPE_ARR: {
            const std::size_t n = yyjson_arr_size(val);
            RefArray* arr = vm.heap().alloc_array(n, vm.current_array_owner());
            out = RValue::make_array(arr);
            std::size_t idx = 0, max = 0;
            yyjson_val* elem = nullptr;
            yyjson_arr_foreach(val, idx, max, elem) {
                arr->elements[idx] = json_to_rvalue(
                    vm, self, elem, filter_fn, RValue::make_real(static_cast<double>(idx)), depth + 1);
            }
            break;
        }
        case YYJSON_TYPE_OBJ: {
            StructObject* so = vm.heap().alloc_struct();
            out = RValue::make_object(so);
            std::size_t idx = 0, max = 0;
            yyjson_val* k = nullptr;
            yyjson_val* v = nullptr;
            yyjson_obj_foreach(val, idx, max, k, v) {
                const std::string_view ksv(yyjson_get_str(k), yyjson_get_len(k));
                RValue child = json_to_rvalue(vm, self, v, filter_fn, RValue::make_string(ksv), depth + 1);
                so->set_var(ksv, std::move(child));
            }
            break;
        }
        default:
            out = RValue::make_undefined();
            break;
    }

    if (filter_fn != nullptr) {
        RValue cb_args[2] = {key_rv, out};
        out = invoke_cb(vm, *filter_fn, self, cb_args, 2u);
    }
    return out;
}

yyjson_mut_val* rvalue_to_json(
    Vm& vm, YYObjectBase* self, yyjson_mut_doc* doc,
    const RValue& input_rv, const RValue* filter_fn, const RValue& key_rv,
    std::unordered_set<const void*>& visiting, int depth) {
    if (depth > 128) return yyjson_mut_null(doc);

    RValue cur = input_rv;
    Vm::ScopedRoot root(vm, cur);
    if (filter_fn != nullptr) {
        RValue cb_args[2] = {key_rv, cur};
        cur = invoke_cb(vm, *filter_fn, self, cb_args, 2u);
    }

    switch (cur.kind) {
        case ValueKind::Undefined:
        case ValueKind::Unset:
            return yyjson_mut_null(doc);
        case ValueKind::Bool:
            return yyjson_mut_bool(doc, cur.v.i32 != 0);
        case ValueKind::Int32:
            return yyjson_mut_sint(doc, static_cast<std::int64_t>(cur.v.i32));
        case ValueKind::Int64: {
            const auto i = cur.v.i64;
            if (i >= INT32_MIN && i <= INT32_MAX) return yyjson_mut_sint(doc, i);
            const double d = static_cast<double>(i);
            if (d < 0x1p63 && static_cast<std::int64_t>(d) == i) return yyjson_mut_real(doc, d);
            char hex[16];
            const auto end = std::to_chars(hex, hex + sizeof(hex), static_cast<std::uint64_t>(i), 16).ptr;
            const std::string marker = "@i64@" + std::string(hex, end) + "$i64$";
            return yyjson_mut_strncpy(doc, marker.data(), marker.size());
        }
        case ValueKind::Real:
            if (std::isnan(cur.v.f64)) return yyjson_mut_str(doc, "@@nan$$");
            if (std::isinf(cur.v.f64)) return yyjson_mut_str(doc, cur.v.f64 > 0 ? "@@infinity$$" : "@@-infinity$$");
            return yyjson_mut_real(doc, cur.v.f64);
        case ValueKind::String: {
            const std::string_view sv = cur.as_string_view();
            return yyjson_mut_strncpy(doc, sv.data(), sv.size());
        }
        case ValueKind::Ref: {
            const auto type = cur.ref_type();
            std::string key = TagManager::asset_name_for(vm.game_data(), rt(vm)->assets(),
                                                       static_cast<int>(type), cur.ref_index());
            if (key.empty()) key = std::to_string(cur.ref_index());
            const std::string marker = std::string("@ref ") + asset_ref_name(type) + "(" + key + ")";
            return yyjson_mut_strncpy(doc, marker.data(), marker.size());
        }
        case ValueKind::Ptr:
        case ValueKind::Method: {
            const std::string s = cur.to_gml_string();
            return yyjson_mut_strncpy(doc, s.data(), s.size());
        }
        case ValueKind::Array: {
            if (cur.v.arr == nullptr) return yyjson_mut_arr(doc);
            if (!visiting.insert(cur.v.arr).second) {
                return yyjson_mut_str(doc, "[circular]");
            }
            yyjson_mut_val* jarr = yyjson_mut_arr(doc);
            for (std::size_t i = 0; i < cur.v.arr->elements.size(); ++i) {
                yyjson_mut_val* je = rvalue_to_json(
                    vm, self, doc, cur.v.arr->elements[i], filter_fn,
                    RValue::make_real(static_cast<double>(i)), visiting, depth + 1);
                yyjson_mut_arr_append(jarr, je);
            }
            visiting.erase(cur.v.arr);
            return jarr;
        }
        case ValueKind::Object: {
            if (cur.v.obj == nullptr) return yyjson_mut_null(doc);
            if (cur.v.obj->object_kind() == ObjectKind::Instance) {
                const std::string s = cur.to_gml_string();
                return yyjson_mut_strncpy(doc, s.data(), s.size());
            }
            if (!visiting.insert(cur.v.obj).second) {
                return yyjson_mut_str(doc, "{circular}");
            }
            yyjson_mut_val* jobj = yyjson_mut_obj(doc);
            const auto ids = cur.v.obj->var_order_ids();
            for (std::uint32_t vid : ids) {
                const std::string name = vm.heap().var_name_by_id(vid);
                const RValue* val = cur.v.obj->find_own_var_id(vid);
                if (val == nullptr) continue;
                yyjson_mut_val* jv = rvalue_to_json(
                    vm, self, doc, *val, filter_fn, RValue::make_string(name), visiting, depth + 1);
                yyjson_mut_obj_add(jobj, yyjson_mut_strncpy(doc, name.data(), name.size()), jv);
            }
            visiting.erase(cur.v.obj);
            return jobj;
        }
    }
    return yyjson_mut_null(doc);
}

// ---------------------------------------------------------------------------
// Constructor Name & Deep Clone Helpers
// ---------------------------------------------------------------------------

std::string strip_ctor_prefix(std::string_view name) {
    constexpr std::string_view kGmlScript = "gml_Script_";
    constexpr std::string_view kAnon = "anon_";
    if (name.starts_with(kGmlScript)) name.remove_prefix(kGmlScript.size());
    if (name.starts_with(kAnon)) {
        const std::size_t sep = name.find("_gml_");
        if (sep != std::string_view::npos) name = name.substr(0, sep);
    }
    return std::string(name);
}

std::string extract_constructor_name(Vm& vm, const RValue& ctor) {
    if (ctor.is_string()) {
        return std::string(ctor.as_string_view());
    }
    if (ctor.is_method()) {
        const auto* m = static_cast<const MethodObject*>(ctor.v.obj);
        if (m->code_id >= 0 && static_cast<std::size_t>(m->code_id) < vm.program().code_entries.size()) {
            return strip_ctor_prefix(vm.program().code_entries[static_cast<std::size_t>(m->code_id)].name);
        }
        if (m->func_id >= 0 && static_cast<std::size_t>(m->func_id) < vm.program().func_symbols.size()) {
            return strip_ctor_prefix(vm.program().func_symbols[static_cast<std::size_t>(m->func_id)].name);
        }
    }
    if (ctor.is_ref() && ctor.ref_type() == AssetRefType::Function) {
        const std::int32_t fid = ctor.ref_index();
        if (fid >= 0 && static_cast<std::size_t>(fid) < vm.program().func_symbols.size()) {
            return strip_ctor_prefix(vm.program().func_symbols[static_cast<std::size_t>(fid)].name);
        }
    }
    if (ctor.is_numeric() || (ctor.is_ref() && ctor.ref_type() == AssetRefType::Script)) {
        const std::int32_t sid = ctor.as_int32();
        if (sid >= 0 && static_cast<std::size_t>(sid) < vm.game_data().scripts.size()) {
            return strip_ctor_prefix(vm.game_data().scripts[static_cast<std::size_t>(sid)].name);
        }
    }
    return {};
}

RValue deep_clone_value(
    Vm& vm, const RValue& val, int depth,
    std::unordered_map<const void*, RValue>& seen) {
    if (depth <= 0) return val;
    if (val.is_array()) {
        if (const auto it = seen.find(val.v.arr); it != seen.end()) {
            return it->second;
        }
        RefArray* copy = vm.heap().alloc_array(val.v.arr->elements.size(), vm.current_array_owner());
        RValue rv = RValue::make_array(copy);
        seen.emplace(val.v.arr, rv);
        for (std::size_t i = 0; i < val.v.arr->elements.size(); ++i) {
            copy->elements[i] = deep_clone_value(vm, val.v.arr->elements[i], depth - 1, seen);
        }
        return rv;
    }
    if (val.is_object() && val.v.obj->object_kind() == ObjectKind::Struct) {
        const auto* src = static_cast<const StructObject*>(val.v.obj);
        if (const auto it = seen.find(src); it != seen.end()) {
            return it->second;
        }
        if (src->is_weak_ref) {
            return RValue::make_object(vm.heap().alloc_weak_ref(src->weak_target));
        }
        StructObject* dst = vm.heap().alloc_struct();
        dst->constructor_name = src->constructor_name;
        dst->set_prototype(src->prototype());
        RValue rv = RValue::make_object(dst);
        seen.emplace(src, rv);
        for (std::uint32_t vid : src->var_order_ids()) {
            if (const RValue* fv = src->find_own_var_id(vid)) {
                dst->set_var_id(vid, deep_clone_value(vm, *fv, depth - 1, seen));
            }
        }
        return rv;
    }
    return val;
}

// ---------------------------------------------------------------------------
// Tag Helpers
// ---------------------------------------------------------------------------

std::vector<std::string> extract_tag_list(const RValue& arg) {
    std::vector<std::string> out;
    if (arg.is_array()) {
        for (const RValue& e : arg.v.arr->elements) {
            out.push_back(e.to_gml_string());
        }
    } else if (!arg.is_undefined()) {
        out.push_back(arg.to_gml_string());
    }
    return out;
}

bool resolve_tag_asset_arg(
    Vm& vm, GameRuntime& r, const RValue* a, std::size_t n, std::size_t type_arg_idx,
    std::int32_t& out_gml_type, std::int32_t& out_id) {
    if (n < 1u) return false;
    if (a[0].is_string()) {
        return TagManager::resolve_asset_name(vm.game_data(), r.assets(), a[0].as_string_view(), out_gml_type, out_id);
    }
    if (a[0].is_ref()) {
        out_id = a[0].ref_index();
        if (n > type_arg_idx && !a[type_arg_idx].is_undefined()) {
            out_gml_type = a[type_arg_idx].as_int32();
        } else {
            out_gml_type = static_cast<std::int32_t>(a[0].ref_type());
        }
        return true;
    }
    if (n > type_arg_idx) {
        out_id = a[0].as_int32();
        out_gml_type = a[type_arg_idx].as_int32();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Calendar and timezone helpers
// ---------------------------------------------------------------------------

inline bool is_leap_year_int(int y) noexcept {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

inline int days_in_month_int(int y, int m) noexcept {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap_year_int(y)) return 29;
    return kDays[m - 1];
}

struct DateParts {
    int year = 1899;
    int month = 12;
    int day = 30;
    int weekday = 6;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int day_of_year = 1;
};

inline double make_datetime(int y, int m, int d, int h, int mi, int s) noexcept {
    const unsigned um = static_cast<unsigned>(std::clamp(m, 1, 12));
    const unsigned ud = static_cast<unsigned>(std::clamp(d, 1, 31));
    const std::int64_t gm_days = days_from_civil(y, um, ud) + kGmEpochOffsetDays;
    return static_cast<double>(gm_days) + (h * 3600.0 + mi * 60.0 + s) / 86400.0;
}

inline DateParts split_datetime(double dt) noexcept {
    const std::int64_t total_sec = static_cast<std::int64_t>(std::llround(dt * 86400.0));
    std::int64_t gm_days = total_sec / 86400;
    std::int64_t sec_of_day = total_sec % 86400;
    if (sec_of_day < 0) {
        sec_of_day += 86400;
        --gm_days;
    }
    const std::int64_t unix_days = gm_days - kGmEpochOffsetDays;
    DateParts p{};
    civil_from_days(unix_days, p.year, p.month, p.day);
    p.weekday = static_cast<int>(((unix_days + 4) % 7 + 7) % 7);
    p.hour = static_cast<int>(sec_of_day / 3600);
    p.minute = static_cast<int>((sec_of_day % 3600) / 60);
    p.second = static_cast<int>(sec_of_day % 60);
    p.day_of_year = static_cast<int>(unix_days - days_from_civil(p.year, 1u, 1u)) + 1;
    return p;
}

inline std::tm current_tm_for_tz(std::int32_t tz_mode) noexcept {
    const std::time_t now = std::time(nullptr);
    std::tm tm_val{};
#if defined(_WIN32)
    if (tz_mode == 1) gmtime_s(&tm_val, &now);
    else localtime_s(&tm_val, &now);
#else
    if (tz_mode == 1) gmtime_r(&now, &tm_val);
    else localtime_r(&now, &tm_val);
#endif
    return tm_val;
}

// ---------------------------------------------------------------------------
// Collision List Collector Helper
// ---------------------------------------------------------------------------
template <typename Pred>
RValue collect_collision_list(
    Vm& vm, GameRuntime& r, const RValue& target, const InstanceObject* ignore,
    std::int32_t ds_list_id, bool ordered, double ref_x, double ref_y, Pred&& pred) {
    if (!r.ds().exists(ds_list_id, DsType::List)) return RValue::make_real(0.0);
    std::vector<InstanceObject*> hits;
    visit_collision_targets(target, [&](std::int32_t id) {
        vm.for_each_matching_instance(id, [&](InstanceObject* inst) {
            if (inst != ignore && pred(*inst)) hits.push_back(inst);
            return true;
        });
        return true;
    });
    if (ordered && hits.size() > 1u) {
        std::sort(hits.begin(), hits.end(), [&](const InstanceObject* a, const InstanceObject* b) {
            const double da = (a->x - ref_x) * (a->x - ref_x) + (a->y - ref_y) * (a->y - ref_y);
            const double db = (b->x - ref_x) * (b->x - ref_x) + (b->y - ref_y) * (b->y - ref_y);
            return da < db;
        });
    }
    for (InstanceObject* h : hits) {
        r.ds().list_add(ds_list_id, RValue::make_real(static_cast<double>(h->instance_id)));
    }
    return RValue::make_real(static_cast<double>(hits.size()));
}

RValue string_trim_impl(const RValue* a, std::size_t n, bool trim_left, bool trim_right) {
    if (n < 1u) return RValue::make_string("");
    std::string s = a[0].to_gml_string();
    std::vector<std::string> tokens;
    if (n >= 2u && a[1].is_array()) {
        for (const RValue& e : a[1].v.arr->elements) {
            std::string t = e.to_gml_string();
            if (!t.empty()) tokens.push_back(std::move(t));
        }
    }
    auto is_ws = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    };
    std::size_t lo = 0, hi = s.size();
    if (tokens.empty()) {
        if (trim_left) while (lo < hi && is_ws(static_cast<unsigned char>(s[lo]))) ++lo;
        if (trim_right) while (hi > lo && is_ws(static_cast<unsigned char>(s[hi - 1u]))) --hi;
    } else {
        if (trim_left) {
            bool moved = true;
            while (moved && lo < hi) {
                moved = false;
                for (const std::string& t : tokens) {
                    if (hi - lo >= t.size() && std::string_view(s.data() + lo, t.size()) == t) {
                        lo += t.size();
                        moved = true;
                        break;
                    }
                }
            }
        }
        if (trim_right) {
            bool moved = true;
            while (moved && hi > lo) {
                moved = false;
                for (const std::string& t : tokens) {
                    if (hi - lo >= t.size() && std::string_view(s.data() + hi - t.size(), t.size()) == t) {
                        hi -= t.size();
                        moved = true;
                        break;
                    }
                }
            }
        }
    }
    return RValue::make_string(s.substr(lo, hi - lo));
}

template <typename Fn>
void for_each_target_instance(Vm& vm, YYObjectBase* self, std::int32_t target, Fn&& fn) {
    if (target == -1) { // self
        if (auto* inst = as_inst(self); inst != nullptr && !inst->destroyed) fn(*inst);
        return;
    }
    if (target == -3) { // all
        for (const auto& inst : vm.instances()) {
            if (inst && !inst->destroyed) fn(*inst);
        }
        return;
    }
    if (target >= 100000) {
        if (auto* inst = vm.find_instance_by_id(target); inst != nullptr && !inst->destroyed) {
            fn(*inst);
        }
        return;
    }
    if (target >= 0) {
        for (const auto& inst : vm.instances()) {
            if (inst && !inst->destroyed && vm.is_object_or_ancestor(inst->object_index, target)) {
                fn(*inst);
            }
        }
    }
}

void write_particle_data_to_buffer(
    FileIniManager& files, std::int32_t buf_id, const PhysicsParticle& p, std::uint32_t flags) {
    // GM phy_particle_data_flag_* bits:
    // 1=typeflags, 2=position, 4=velocity, 8=colour, 16=category
    // FileIniManager data types: 5=u32, 6=s32, 8=f32
    if ((flags & 1u) != 0u) files.buffer_write(buf_id, 5, RValue::make_real(static_cast<double>(p.flags)));
    if ((flags & 2u) != 0u) {
        files.buffer_write(buf_id, 8, RValue::make_real(p.x));
        files.buffer_write(buf_id, 8, RValue::make_real(p.y));
    }
    if ((flags & 4u) != 0u) {
        files.buffer_write(buf_id, 8, RValue::make_real(p.vx));
        files.buffer_write(buf_id, 8, RValue::make_real(p.vy));
    }
    if ((flags & 8u) != 0u) {
        const auto alpha = static_cast<std::uint32_t>(std::clamp(p.alpha, 0.0f, 1.0f) * 255.0f);
        const auto argb = (alpha << 24) | ((p.color & 0xffu) << 16) |
                          (p.color & 0xff00u) | ((p.color >> 16) & 0xffu);
        files.buffer_write(buf_id, 5, RValue::make_real(argb));
    }
    if ((flags & 16u) != 0u) files.buffer_write(buf_id, 6, RValue::make_real(static_cast<double>(p.category)));
}

RValue bi_physics_fixture_bind(Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    if (!r || n < 2u) return RValue::make_real(-1.0);
    const std::int32_t fix_id = a[0].as_int32();
    const std::int32_t target = a[1].as_int32();
    const float xo = (n >= 4u) ? static_cast<float>(a[2].as_real()) : 0.0f;
    const float yo = (n >= 4u) ? static_cast<float>(a[3].as_real()) : 0.0f;
    std::int32_t last_bound = -1;
    for_each_target_instance(v, self, target, [&](InstanceObject& inst) {
        last_bound = r->physics().bind_fixture(fix_id, inst, xo, yo, false);
    });
    return RValue::make_real(static_cast<double>(last_bound));
}

inline RuntimeSequenceInstance* resolve_seq_elem(GameRuntime* r, std::int32_t el_id) noexcept {
    if (!r) return nullptr;
    const RuntimeLayerElement* el = r->target_layers().get_element(el_id);
    if (!el || el->type != LayerElementType::Sequence) return nullptr;
    return r->sequences().get_instance(el->seq_inst_id);
}

RValue yg_value_to_struct(Vm& vm, YGValue v) {
    StructObject* st = vm.heap().alloc_struct();
    st->set_var("value", RValue::make_real(std::isfinite(v.value) ? static_cast<double>(v.value) : 0.0));
    st->set_var("unit", RValue::make_real(static_cast<double>(v.unit)));
    return RValue::make_object(st);
}

YGUnit arg_unit(const RValue* a, std::size_t n, std::size_t idx) noexcept {
    if (idx >= n) return YGUnitPoint;
    const std::int32_t u = a[idx].as_int32();
    switch (u) {
        case 0: return YGUnitUndefined;
        case 1: return YGUnitPoint;
        case 2: return YGUnitPercent;
        case 3: return YGUnitAuto;
        default: return YGUnitPoint;
    }
}

std::vector<std::pair<std::string, std::string>> read_headers_ds_map(GameRuntime& r, std::int32_t map_id) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!r.ds().exists(map_id, DsType::Map)) return out;
    RValue key = r.ds().map_find_first(map_id);
    int guard = 0;
    while (!key.is_undefined() && guard++ < 512) {
        RValue val = r.ds().map_find_value(map_id, key);
        out.emplace_back(key.to_gml_string(), val.to_gml_string());
        key = r.ds().map_find_next(map_id, key);
    }
    return out;
}

RValue bi_open_url(Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    if (n >= 1u) NetManager::open_url(a[0].to_gml_string(), r ? r->is_headless() : true);
    return RValue::make_undefined();
}

template <bool Raw>
RValue bi_network_send_tcp(Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    if (!r || n < 3u) return RValue::make_real(-1.0);
    const auto* bytes = r->files().buffer_raw_bytes(a[1].as_int32());
    if (!bytes) return RValue::make_real(-1.0);
    const std::size_t sz = std::min(bytes->size(), static_cast<std::size_t>(std::max(0, a[2].as_int32())));
    return RValue::make_real(static_cast<double>(
        r->net().send_packet(a[0].as_int32(), bytes->data(), sz, Raw)));
}

template <bool Raw, bool Broadcast>
RValue bi_network_send_udp(Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
    auto* r = rt(v);
    const std::size_t min_n = Broadcast ? 4u : 5u;
    if (!r || n < min_n) return RValue::make_real(-1.0);
    const std::int32_t sock = a[0].as_int32();
    const std::string url = Broadcast ? "255.255.255.255" : a[1].to_gml_string();
    const int port = Broadcast ? a[1].as_int32() : a[2].as_int32();
    const std::int32_t buf_id = Broadcast ? a[2].as_int32() : a[3].as_int32();
    const int req_sz = Broadcast ? a[3].as_int32() : a[4].as_int32();
    const auto* bytes = r->files().buffer_raw_bytes(buf_id);
    if (!bytes) return RValue::make_real(-1.0);
    const std::size_t sz = std::min(bytes->size(), static_cast<std::size_t>(std::max(0, req_sz)));
    return RValue::make_real(static_cast<double>(
        r->net().send_udp(sock, url, port, bytes->data(), sz, Raw, Broadcast)));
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

struct CompatState {
    GestureConfig gesture{};
    SwfSkeletonGlobals gfx_cfg{};
    std::unordered_map<std::int32_t, std::string> skel_anim;
    std::unordered_map<std::int32_t, std::string> skel_skin;
};

CompatState& compat_state() {
    static CompatState s{};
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
    vm.register_builtin("draw_text_color", bi_draw_text_color_full);
    vm.register_builtin("draw_text_colour", bi_draw_text_color_full);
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
    vm.register_builtin("string_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h, -1.0f, -1.0f, &r->assets());
        return RValue::make_real(static_cast<double>(w));
    });
    vm.register_builtin("string_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h, -1.0f, -1.0f, &r->assets());
        return RValue::make_real(static_cast<double>(h));
    });
    vm.register_builtin("string_width_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h,
                                     static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), &r->assets());
        return RValue::make_real(static_cast<double>(w));
    });
    vm.register_builtin("string_height_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        float w = 0.0f, h = 0.0f;
        Renderer::measure_text_cpu(r->game_data(), r->get_draw_font(), a[0].to_gml_string(), w, h,
                                     static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), &r->assets());
        return RValue::make_real(static_cast<double>(h));
    });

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
    vm.register_builtin("url_open", bi_open_url);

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
    vm.register_builtin("sound_play", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().play_sound(a[0].as_int32(), 0.0, false, -1.0f, 0.0f, -1.0f, true);
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_loop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().play_sound(a[0].as_int32(), 0.0, true, -1.0f, 0.0f, -1.0f, true);
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_stop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().stop_sound(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_stop_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().stop_all();
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_isplaying", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().is_playing(a[0].as_int32()));
    });

    // Math, RNG & Strings
    vm.register_builtin("random", bi_random);
    vm.register_builtin("random_range", bi_random_range);
    vm.register_builtin("irandom", bi_irandom);
    vm.register_builtin("irandom_range", bi_irandom_range);
    vm.register_builtin("randomize", bi_randomize);
    vm.register_builtin("random_use_old_version", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* runtime = rt(v); runtime && n) runtime->rng().use_old_polynomial(a[0].as_int32() > 0);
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

void register_legacy_graphics_builtins(GameRuntime& runtime) {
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
    vm.register_builtin("texture_set_stage", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) {
            r->renderer()->texture_set_stage(a[0].as_int32(), a[1].as_int32());
        }
        return RValue::make_undefined();
    });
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
    vm.register_builtin("gpu_set_blendenable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_blend_enable(a[0].as_bool());
        return RValue::make_undefined();
    });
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
    vm.register_builtin("gpu_set_cullmode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_cull_mode(a[0].as_int32());
        return RValue::make_undefined();
    });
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
        if (n < 4u) return RValue::make_array(v.heap().alloc_array(3u, v.current_array_owner()));
        const Mat4 m = rvalue_to_mat4(a[0]);
        const float x = static_cast<float>(a[1].as_real());
        const float y = static_cast<float>(a[2].as_real());
        const float z = static_cast<float>(a[3].as_real());
        if (n >= 5u) {
            const float w = static_cast<float>(a[4].as_real());
            RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
            arr->elements[0] = RValue::make_real(x * m.m[0] + y * m.m[4] + z * m.m[8]  + w * m.m[12]);
            arr->elements[1] = RValue::make_real(x * m.m[1] + y * m.m[5] + z * m.m[9]  + w * m.m[13]);
            arr->elements[2] = RValue::make_real(x * m.m[2] + y * m.m[6] + z * m.m[10] + w * m.m[14]);
            arr->elements[3] = RValue::make_real(x * m.m[3] + y * m.m[7] + z * m.m[11] + w * m.m[15]);
            return RValue::make_array(arr);
        }
        const Vec3 p = Mat4::transform_point(m, x, y, z);
        RefArray* arr = v.heap().alloc_array(3u, v.current_array_owner());
        arr->elements[0] = RValue::make_real(p.x);
        arr->elements[1] = RValue::make_real(p.y);
        arr->elements[2] = RValue::make_real(p.z);
        return RValue::make_array(arr);
    });

    // Dynamic Sprites, Backgrounds, Fonts & Upgraded Text Measurement
    vm.register_builtin("sprite_get_name", bi_sprite_get_name);
    vm.register_builtin("sprite_get_bbox_left", bi_sprite_get_bbox_left);
    vm.register_builtin("sprite_get_bbox_right", bi_sprite_get_bbox_right);
    vm.register_builtin("sprite_get_bbox_top", bi_sprite_get_bbox_top);
    vm.register_builtin("sprite_get_bbox_bottom", bi_sprite_get_bbox_bottom);
    vm.register_builtin("sprite_add", bi_sprite_add);
    vm.register_builtin("sprite_create_from_surface", bi_sprite_create_from_surface);
    vm.register_builtin("sprite_add_from_surface", bi_sprite_add_from_surface);
    vm.register_builtin("sprite_create_from_screen", bi_sprite_create_from_screen);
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
    vm.register_builtin("part_system_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        if (n >= 1u && a[0].is_numeric()) {
            const std::int32_t psys_id = a[0].as_int32();
            if (psys_id >= 0 && static_cast<std::size_t>(psys_id) < r->game_data().ps_systems.size()) {
                return RValue::make_real(static_cast<double>(
                    r->particles().system_create_from_asset(r->game_data(), psys_id, r->rng())));
            }
        }
        return RValue::make_real(static_cast<double>(r->particles().system_create()));
    });
    vm.register_builtin("part_system_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            const std::int32_t sys = a[0].as_int32();
            r->layers().detach_particle_system(sys);
            r->particles().system_destroy(sys);
        }
        return RValue::make_undefined();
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
}

void register_system_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // 0. Additional Built-in Variables
    // =========================================================================
    vm.register_builtin_var(
        "debug_mode",
        [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_bool(false); return true; },
        nullptr);

    // Physics instance variables
    vm.register_builtin_var("phy_position_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().has_body(inst->instance_id) ? r->physics().get_phy_position_x(inst->instance_id) : inst->x);
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_position_x(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);
    vm.register_builtin_var("phy_position_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().has_body(inst->instance_id) ? r->physics().get_phy_position_y(inst->instance_id) : inst->y);
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_position_y(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);
    vm.register_builtin_var("phy_rotation",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_rotation(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_rotation(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);
    vm.register_builtin_var("phy_active",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_active(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_active(inst->instance_id, val.as_bool());
            return true;
        }, true);
    vm.register_builtin_var("phy_fixed_rotation",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_fixed_rotation(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_fixed_rotation(inst->instance_id, val.as_bool());
            return true;
        }, true);
    vm.register_builtin_var("phy_speed_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_speed_x(inst->instance_id, r->target_fps()));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_speed_x(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);
    vm.register_builtin_var("phy_speed_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_speed_y(inst->instance_id, r->target_fps()));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_speed_y(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);
    vm.register_builtin_var("phy_linear_damping",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_linear_damping(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_linear_damping(inst->instance_id, val.as_real());
            return true;
        }, true);
    vm.register_builtin_var("phy_angular_damping",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_angular_damping(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_angular_damping(inst->instance_id, val.as_real());
            return true;
        }, true);
    vm.register_builtin_var("phy_linear_velocity_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_linear_velocity_x(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_linear_velocity_x(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);
    vm.register_builtin_var("phy_linear_velocity_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_linear_velocity_y(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_linear_velocity_y(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);
    vm.register_builtin_var("phy_angular_velocity",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_angular_velocity(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_angular_velocity(*inst, val.as_real(), r->target_fps());
            return true;
        }, true);

    // =========================================================================
    // 1. Paths (path_*)
    // =========================================================================
    vm.register_builtin("path_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->paths().exists(a[0].as_int32()));
    });
    vm.register_builtin("path_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_string(p ? p->name : "<undefined>");
    });
    vm.register_builtin("path_get_length", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? p->length : 0.0);
    });
    vm.register_builtin("path_get_time", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? p->length : 0.0);
    });
    vm.register_builtin("path_get_kind", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? static_cast<double>(p->kind) : 0.0);
    });
    vm.register_builtin("path_get_closed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_bool(p != nullptr && p->closed);
    });
    vm.register_builtin("path_get_precision", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? static_cast<double>(p->precision) : 4.0);
    });
    vm.register_builtin("path_get_number", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? static_cast<double>(p->points.size()) : 0.0);
    });
    vm.register_builtin("path_get_point_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        const std::int32_t idx = (n >= 2u) ? a[1].as_int32() : -1;
        if (p && idx >= 0 && static_cast<std::size_t>(idx) < p->points.size()) {
            return RValue::make_real(p->points[static_cast<std::size_t>(idx)].x);
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("path_get_point_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        const std::int32_t idx = (n >= 2u) ? a[1].as_int32() : -1;
        if (p && idx >= 0 && static_cast<std::size_t>(idx) < p->points.size()) {
            return RValue::make_real(p->points[static_cast<std::size_t>(idx)].y);
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("path_get_point_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        const std::int32_t idx = (n >= 2u) ? a[1].as_int32() : -1;
        if (p && idx >= 0 && static_cast<std::size_t>(idx) < p->points.size()) {
            return RValue::make_real(p->points[static_cast<std::size_t>(idx)].speed);
        }
        return RValue::make_real(100.0);
    });
    vm.register_builtin("path_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        double x = 0.0, y = 0.0, spd = 100.0;
        if (p) p->sample(a[1].as_real(), x, y, spd);
        return RValue::make_real(x);
    });
    vm.register_builtin("path_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        double x = 0.0, y = 0.0, spd = 100.0;
        if (p) p->sample(a[1].as_real(), x, y, spd);
        return RValue::make_real(y);
    });
    vm.register_builtin("path_get_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        double x = 0.0, y = 0.0, spd = 100.0;
        if (p) p->sample(a[1].as_real(), x, y, spd);
        return RValue::make_real(spd);
    });
    vm.register_builtin("path_set_kind", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().set_kind(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_set_closed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().set_closed(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_set_precision", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().set_precision(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->paths().add()) : -1.0);
    });
    vm.register_builtin("path_assign", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().assign(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_duplicate", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->paths().duplicate(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("path_append", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().append(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().remove(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_add_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->paths().add_point(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_insert_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->paths().insert_point(a[0].as_int32(), a[1].as_int32(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_change_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->paths().change_point(a[0].as_int32(), a[1].as_int32(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_delete_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().delete_point(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_clear_points", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().clear_points(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_reverse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().reverse(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_mirror", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().mirror(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_flip", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().flip(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_rotate", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().rotate(a[0].as_int32(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_rescale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->paths().rescale(a[0].as_int32(), a[1].as_real(), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_shift", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->paths().shift(a[0].as_int32(), a[1].as_real(), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_start", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            if (auto* inst = as_inst(self)) {
                r->paths().start_instance_path(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_int32(), a[3].as_bool());
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("path_end", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) {
            if (auto* inst = as_inst(self)) {
                r->paths().end_instance_path(*inst);
            }
        }
        return RValue::make_undefined();
    });

    // =========================================================================
    // 2. Timelines (timeline_*)
    // =========================================================================
    vm.register_builtin("timeline_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->timelines().exists(a[0].as_int32()));
    });
    vm.register_builtin("timeline_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 1u) ? r->timelines().get_name(a[0].as_int32()) : std::string("<undefined>"));
    });
    vm.register_builtin("timeline_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->timelines().add()) : -1.0);
    });
    vm.register_builtin("timeline_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->timelines().remove(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_moment_add_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->timelines().moment_add_script(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_moment_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->timelines().moment_clear(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->timelines().clear_moments(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->timelines().size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("timeline_max_moment", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->timelines().max_moment(a[0].as_int32())) : 0.0);
    });

    // =========================================================================
    // 3. Precise Collisions, Geometry Helpers & Motion Planning (mp_*)
    // =========================================================================
    vm.register_builtin("collision_ellipse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-4.0);
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        InstanceObject* hit = first_collision_hit(a[4], [&](std::int32_t id) {
            return r->collision().collision_ellipse(a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), id, prec, ignore);
        });
        return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
    });

    vm.register_builtin("point_in_rectangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 6u && CollisionEngine::point_in_rectangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_real()));
    });
    vm.register_builtin("point_in_circle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 5u && CollisionEngine::point_in_circle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real()));
    });
    vm.register_builtin("point_in_triangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 8u && CollisionEngine::point_in_triangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real(), a[7].as_real()));
    });
    vm.register_builtin("rectangle_in_rectangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 8u ? static_cast<double>(CollisionEngine::rectangle_in_rectangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real(), a[7].as_real())) : 0.0);
    });
    vm.register_builtin("rectangle_in_circle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 7u ? static_cast<double>(CollisionEngine::rectangle_in_circle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real())) : 0.0);
    });
    vm.register_builtin("rectangle_in_triangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 10u ? static_cast<double>(CollisionEngine::rectangle_in_triangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real(), a[7].as_real(), a[8].as_real(), a[9].as_real())) : 0.0);
    });

    vm.register_builtin("move_bounce_solid", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r) if (auto* inst = as_inst(self))
            r->collision().move_bounce(*inst, true, n >= 1u && a[0].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("move_bounce_all", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r) if (auto* inst = as_inst(self))
            r->collision().move_bounce(*inst, false, n >= 1u && a[0].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("move_outside_all", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self))
            r->collision().move_outside(*inst, a[0].as_real(), a[1].as_real(), false);
        return RValue::make_undefined();
    });
    vm.register_builtin("move_snap", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u)
            CollisionEngine::move_snap(*inst, a[0].as_real(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("place_snapped", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* inst = as_inst(self);
        return RValue::make_bool(inst && n >= 2u && CollisionEngine::place_snapped(*inst, a[0].as_real(), a[1].as_real()));
    });
    vm.register_builtin("move_wrap", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 3u)
            CollisionEngine::move_wrap(*inst, a[0].as_bool(), a[1].as_bool(), a[2].as_real(), v.room_width(), v.room_height());
        return RValue::make_undefined();
    });
    vm.register_builtin("move_random", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* inst = as_inst(self);
        if (r && inst && n >= 2u) {
            const double hsnap = a[0].as_real();
            const double vsnap = a[1].as_real();
            std::uniform_real_distribution<double> ux(0.0, std::max(1.0, v.room_width()));
            std::uniform_real_distribution<double> uy(0.0, std::max(1.0, v.room_height()));
            for (int tries = 0; tries < 1000; ++tries) {
                double nx = ux(r->rng());
                double ny = uy(r->rng());
                if (hsnap > 0.0) nx = std::floor(nx / hsnap) * hsnap;
                if (vsnap > 0.0) ny = std::floor(ny / vsnap) * vsnap;
                if (r->collision().instance_place_at(*inst, nx, ny, -3, true) == nullptr) {
                    inst->x = nx;
                    inst->y = ny;
                    inst->mark_bbox_dirty();
                    break;
                }
            }
        }
        return RValue::make_undefined();
    });

    // Motion planning (mp_*)
    vm.register_builtin("mp_linear_step", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().linear_step(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_bool()));
    });
    vm.register_builtin("mp_linear_step_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().linear_step_object(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_int32()));
    });
    vm.register_builtin("mp_linear_path", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 5u && r->mp().linear_path(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_bool()));
    });
    vm.register_builtin("mp_linear_path_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 5u && r->mp().linear_path_object(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_int32()));
    });
    vm.register_builtin("mp_potential_settings", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->mp().set_potential_settings(a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_potential_step", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().potential_step(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_bool()));
    });
    vm.register_builtin("mp_potential_step_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().potential_step_object(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_int32()));
    });
    vm.register_builtin("mp_potential_path", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 6u && r->mp().potential_path(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_bool()));
    });
    vm.register_builtin("mp_potential_path_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 6u && r->mp().potential_path_object(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_int32()));
    });
    vm.register_builtin("mp_grid_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 6u) ? static_cast<double>(r->mp().grid_create(
            a[0].as_real(), a[1].as_real(), a[2].as_int32(), a[3].as_int32(), a[4].as_real(), a[5].as_real())) : -1.0);
    });
    vm.register_builtin("mp_grid_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->mp().grid_destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_clear_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->mp().grid_clear_all(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_clear_cell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->mp().grid_clear_cell(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_clear_rectangle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->mp().grid_clear_rectangle(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_add_cell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->mp().grid_add_cell(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_add_rectangle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->mp().grid_add_rectangle(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_add_instances", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->mp().grid_add_instances(a[0].as_int32(), a[1].as_int32(), a[2].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_get_cell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->mp().grid_get_cell(a[0].as_int32(), a[1].as_int32(), a[2].as_int32())) : -1.0);
    });
    vm.register_builtin("mp_grid_path", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 7u && r->mp().grid_path(
            a[0].as_int32(), a[1].as_int32(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_real(), a[6].as_bool()));
    });
    vm.register_builtin("mp_grid_draw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->mp().grid_draw(a[0].as_int32(), *r->renderer());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_to_ds_grid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const MpGrid* g = r->mp().get_grid(a[0].as_int32());
        const std::int32_t dsg = a[1].as_int32();
        if (!g || !r->ds().exists(dsg, DsType::Grid)) return RValue::make_bool(false);
        const int w = std::min(g->hcells, r->ds().grid_width(dsg));
        const int h = std::min(g->vcells, r->ds().grid_height(dsg));
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                r->ds().grid_set(dsg, x, y, RValue::make_real(static_cast<double>(g->cells[static_cast<std::size_t>(y * g->hcells + x)])));
            }
        }
        return RValue::make_bool(true);
    });

    // =========================================================================
    // 4. Data Structures (ds_*) & JSON
    // =========================================================================
    vm.register_builtin("ds_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 2u && r->ds().exists(a[0].as_int32(), static_cast<DsType>(a[1].as_int32())));
    });
    vm.register_builtin("ds_set_precision", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().set_precision(a[0].as_real());
        return RValue::make_undefined();
    });

    runtime.ds().configure_serialization(vm);

    vm.register_builtin("ds_list_read", bi_ds_read<&DsManager::list_read>);
    vm.register_builtin("ds_map_read", bi_ds_read<&DsManager::map_read>);
    vm.register_builtin("ds_grid_read", bi_ds_read<&DsManager::grid_read>);
    vm.register_builtin("ds_stack_read", bi_ds_read<&DsManager::stack_read>);
    vm.register_builtin("ds_queue_read", bi_ds_read<&DsManager::queue_read>);
    vm.register_builtin("ds_priority_read", bi_ds_read<&DsManager::priority_read>);

    // ds_list
    vm.register_builtin("ds_list_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().list_create()) : -1.0);
    });
    vm.register_builtin("ds_list_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().list_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().list_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().list_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_list_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().list_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_list_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t id = a[0].as_int32();
            for (std::size_t i = 1u; i < n; ++i) r->ds().list_add(id, a[i]);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_set_pre", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        r->ds().list_set(a[0].as_int32(), a[1].as_int32(), a[2]);
        return a[2];
    });
    vm.register_builtin("ds_list_set_post", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        RValue previous = RValue::make_undefined();
        r->ds().list_set(a[0].as_int32(), a[1].as_int32(), a[2], &previous);
        return previous;
    });
    vm.register_builtin("ds_list_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().list_set(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_insert", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().list_insert(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_replace", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().list_replace(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_delete(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_find_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->ds().list_find_index(a[0].as_int32(), a[1])) : -1.0);
    });
    vm.register_builtin("ds_list_find_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().list_find_value(a[0].as_int32(), a[1].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_list_sort", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_sort(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_shuffle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().list_shuffle(a[0].as_int32(), r->rng());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_copy(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_mark_as_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_mark_as_list(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_mark_as_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_mark_as_map(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_is_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().list_is_list(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("ds_list_is_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().list_is_map(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("ds_list_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().list_write(a[0].as_int32()) : std::string());
    });

    // ds_map
    vm.register_builtin("ds_map_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1);
        return RValue::make_real(n == 1 ? r->ds().map_create(a[0].as_int32()) : r->ds().map_create());
    });
    vm.register_builtin("ds_map_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().map_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().map_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().map_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_map_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().map_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_map_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_add(a[0].as_int32(), a[1], a[2]));
    });
    vm.register_builtin("ds_map_set_pre", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        r->ds().map_set(a[0].as_int32(), a[1], a[2]);
        return a[2];
    });
    vm.register_builtin("ds_map_set_post", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        RValue previous = r->ds().map_find_value(a[0].as_int32(), a[1]);
        r->ds().map_set(a[0].as_int32(), a[1], a[2]);
        return previous;
    });
    vm.register_builtin("ds_map_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().map_set(a[0].as_int32(), a[1], a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_replace", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_replace(a[0].as_int32(), a[1], a[2]));
    });
    vm.register_builtin("ds_map_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().map_delete(a[0].as_int32(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().map_exists(a[0].as_int32(), a[1]));
    });
    vm.register_builtin("ds_map_find_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().map_find_value(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_first", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().map_find_first(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_last", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().map_find_last(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_next", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().map_find_next(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_previous", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().map_find_previous(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().map_copy(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_add_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_add_list(a[0].as_int32(), a[1], a[2].as_int32()));
    });
    vm.register_builtin("ds_map_add_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_add_map(a[0].as_int32(), a[1], a[2].as_int32()));
    });
    vm.register_builtin("ds_map_replace_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().map_replace_list(a[0].as_int32(), a[1], a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_replace_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().map_replace_map(a[0].as_int32(), a[1], a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_is_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().map_is_list(a[0].as_int32(), a[1]));
    });
    vm.register_builtin("ds_map_is_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().map_is_map(a[0].as_int32(), a[1]));
    });
    vm.register_builtin("ds_map_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().map_write(a[0].as_int32()) : std::string());
    });

    vm.register_builtin("ds_map_secure_save", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->ds().map_secure_save(a[0].as_int32(), r->vfs(), a[1].as_string_view());
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("ds_map_secure_load", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().map_secure_load(r->vfs(), a[0].as_string_view())) : -1.0);
    });

    // ds_grid
    vm.register_builtin("ds_grid_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->ds().grid_create(a[0].as_int32(), a[1].as_int32())) : -1.0);
    });
    vm.register_builtin("ds_grid_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().grid_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().grid_clear(a[0].as_int32(), a[1]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().grid_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_resize", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().grid_resize(a[0].as_int32(), a[1].as_int32(), a[2].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().grid_width(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_grid_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().grid_height(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_grid_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 3u) ? r->ds().grid_get(a[0].as_int32(), a[1].as_int32(), a[2].as_int32()) : RValue::make_real(0.0);
    });
    vm.register_builtin("ds_grid_set_pre", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        r->ds().grid_set(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return a[3];
    });
    vm.register_builtin("ds_grid_set_post", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        RValue previous = r->ds().grid_get(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        r->ds().grid_set(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return previous;
    });
    vm.register_builtin("ds_grid_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->ds().grid_set(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->ds().grid_add(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->ds().grid_multiply(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_set_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) r->ds().grid_set_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) r->ds().grid_add_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) r->ds().grid_multiply_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_set_disk", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->ds().grid_set_disk(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add_disk", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->ds().grid_add_disk(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply_disk", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->ds().grid_multiply_disk(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_set_grid_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u) r->ds().grid_set_grid_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add_grid_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u) r->ds().grid_add_grid_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply_grid_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u) r->ds().grid_multiply_grid_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_get_sum", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? r->ds().grid_get_sum(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : 0.0);
    });
    vm.register_builtin("ds_grid_get_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 5u) ? r->ds().grid_get_max(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 5u) ? r->ds().grid_get_min(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_mean", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? r->ds().grid_get_mean(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : 0.0);
    });
    vm.register_builtin("ds_grid_get_disk_sum", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 4u) ? r->ds().grid_get_disk_sum(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : 0.0);
    });
    vm.register_builtin("ds_grid_get_disk_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 4u) ? r->ds().grid_get_disk_max(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_disk_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 4u) ? r->ds().grid_get_disk_min(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_disk_mean", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 4u) ? r->ds().grid_get_disk_mean(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : 0.0);
    });
    vm.register_builtin("ds_grid_value_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 6u && r->ds().grid_value_exists(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]));
    });
    vm.register_builtin("ds_grid_value_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 6u) ? static_cast<double>(r->ds().grid_value_x(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5])) : -1.0);
    });
    vm.register_builtin("ds_grid_value_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 6u) ? static_cast<double>(r->ds().grid_value_y(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5])) : -1.0);
    });
    vm.register_builtin("ds_grid_value_disk_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 5u && r->ds().grid_value_disk_exists(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]));
    });
    vm.register_builtin("ds_grid_value_disk_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? static_cast<double>(r->ds().grid_value_disk_x(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4])) : -1.0);
    });
    vm.register_builtin("ds_grid_value_disk_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? static_cast<double>(r->ds().grid_value_disk_y(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4])) : -1.0);
    });
    vm.register_builtin("ds_grid_shuffle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().grid_shuffle(a[0].as_int32(), r->rng()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_sort", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().grid_sort(a[0].as_int32(), a[1].as_int32(), a[2].as_bool()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().grid_write(a[0].as_int32()) : std::string());
    });

    // ds_stack
    vm.register_builtin("ds_stack_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().stack_create()) : -1.0);
    });
    vm.register_builtin("ds_stack_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().stack_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().stack_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().stack_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_stack_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().stack_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_stack_push", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t id = a[0].as_int32();
            for (std::size_t i = 1u; i < n; ++i) r->ds().stack_push(id, a[i]);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_pop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().stack_pop(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_top", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().stack_top(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().stack_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().stack_write(a[0].as_int32()) : std::string());
    });

    // ds_queue
    vm.register_builtin("ds_queue_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().queue_create()) : -1.0);
    });
    vm.register_builtin("ds_queue_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().queue_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().queue_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().queue_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_queue_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().queue_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_queue_enqueue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t id = a[0].as_int32();
            for (std::size_t i = 1u; i < n; ++i) r->ds().queue_enqueue(id, a[i]);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_dequeue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().queue_dequeue(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_head", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().queue_head(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_tail", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().queue_tail(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().queue_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().queue_write(a[0].as_int32()) : std::string());
    });

    // ds_priority
    vm.register_builtin("ds_priority_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().priority_create()) : -1.0);
    });
    vm.register_builtin("ds_priority_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().priority_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().priority_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().priority_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_priority_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().priority_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_priority_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().priority_add(a[0].as_int32(), a[1], a[2]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_change_priority", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().priority_change_priority(a[0].as_int32(), a[1], a[2]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_delete_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().priority_delete_value(a[0].as_int32(), a[1]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_delete_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_delete_min(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_find_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_find_min(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_delete_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_delete_max(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_find_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_find_max(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_find_priority", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().priority_find_priority(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().priority_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().priority_write(a[0].as_int32()) : std::string());
    });

    // JSON
    vm.register_builtin("json_encode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().json_encode(a[0].as_int32(), n >= 2 && a[1].as_bool()) : std::string("{}"));
    });
    vm.register_builtin("json_decode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().json_decode(a[0].as_string_view())) : -1.0);
    });

    // =========================================================================
    // 5. Sandboxed INI, Text/Binary Files, Find, Directories, Buffers, Base64, MD5
    // =========================================================================
    vm.register_builtin("ini_open", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().ini_open(a[0].as_string_view());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_open_from_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().ini_open_from_string(a[0].as_string_view());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_string(r ? r->files().ini_close() : std::string());
    });
    vm.register_builtin("ini_read_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_string(n >= 3u ? a[2].to_gml_string() : std::string());
        return RValue::make_string(r->files().ini_read_string(a[0].as_string_view(), a[1].as_string_view(), a[2].as_string_view()));
    });
    vm.register_builtin("ini_read_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(n >= 3u ? a[2].as_real() : 0.0);
        return RValue::make_real(r->files().ini_read_real(a[0].as_string_view(), a[1].as_string_view(), a[2].as_real()));
    });
    vm.register_builtin("ini_write_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->files().ini_write_string(a[0].as_string_view(), a[1].as_string_view(), a[2].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_write_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->files().ini_write_real(a[0].as_string_view(), a[1].as_string_view(), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_key_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().ini_key_exists(a[0].as_string_view(), a[1].as_string_view()));
    });
    vm.register_builtin("ini_section_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().ini_section_exists(a[0].as_string_view()));
    });
    vm.register_builtin("ini_key_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().ini_key_delete(a[0].as_string_view(), a[1].as_string_view());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_section_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().ini_section_delete(a[0].as_string_view());
        return RValue::make_undefined();
    });

    // file_text_*
    vm.register_builtin("file_text_open_read", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_read(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_open_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_write(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_open_append", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_append(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_open_from_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_from_string(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_text_close(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("file_text_eof", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->files().file_text_eof(a[0].as_int32()));
    });
    vm.register_builtin("file_text_eoln", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->files().file_text_eoln(a[0].as_int32()));
    });
    vm.register_builtin("file_text_read_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->files().file_text_read_real(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("file_text_read_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->files().file_text_read_string(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("file_text_readln", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->files().file_text_readln(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("file_text_write_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_text_write_real(a[0].as_int32(), a[1].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("file_text_write_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_text_write_string(a[0].as_int32(), a[1].to_gml_string()); return RValue::make_undefined();
    });
    vm.register_builtin("file_text_writeln", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_text_writeln(a[0].as_int32()); return RValue::make_undefined();
    });

    // file_bin_*
    vm.register_builtin("file_bin_open", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->files().file_bin_open(a[0].as_string_view(), a[1].as_int32())) : -1.0);
    });
    vm.register_builtin("file_bin_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_bin_close(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_bin_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("file_bin_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_bin_position(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("file_bin_seek", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_bin_seek(a[0].as_int32(), a[1].as_int64()); return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_rewrite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_bin_rewrite(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_write_byte", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_bin_write_byte(a[0].as_int32(), static_cast<std::uint8_t>(a[1].as_int32() & 0xFF));
        return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_read_byte", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_bin_read_byte(a[0].as_int32())) : 0.0);
    });

    // file_* / directory_* / filename_*
    vm.register_builtin("file_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().file_exists(a[0].as_string_view()));
    });
    vm.register_builtin("file_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().file_delete(a[0].as_string_view()));
    });
    vm.register_builtin("file_rename", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().file_rename(a[0].as_string_view(), a[1].as_string_view()));
    });
    vm.register_builtin("file_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().file_copy(a[0].as_string_view(), a[1].as_string_view()));
    });
    vm.register_builtin("file_find_first", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 2u) ? r->files().file_find_first(a[0].as_string_view(), a[1].as_int32()) : std::string());
    });
    vm.register_builtin("file_find_next", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_string(r ? r->files().file_find_next() : std::string());
    });
    vm.register_builtin("file_find_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->files().file_find_close(); return RValue::make_undefined();
    });
    vm.register_builtin("directory_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().directory_exists(a[0].as_string_view()));
    });
    vm.register_builtin("directory_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().directory_create(a[0].as_string_view()));
    });
    vm.register_builtin("directory_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().directory_destroy(a[0].as_string_view()));
    });
    vm.register_builtin("filename_name", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_name(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_path", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_path(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_dir", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_dir(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_drive", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_drive(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_ext(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_change_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 2u ? FileIniManager::filename_change_ext(a[0].as_string_view(), a[1].as_string_view()) : std::string());
    });

    // buffer_*
    vm.register_builtin("buffer_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const std::size_t sz = static_cast<std::size_t>(a[0].as_int32());
        const std::size_t al = static_cast<std::size_t>(a[2].as_int32());
        return RValue::make_real(static_cast<double>(r->files().buffer_create(sz, a[1].as_int32(), al)));
    });
    vm.register_builtin("buffer_load", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_load(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("buffer_save", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().buffer_save(a[0].as_int32(), a[1].as_string_view()));
    });
    vm.register_builtin("buffer_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().buffer_delete(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("buffer_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().buffer_exists(a[0].as_int32()));
    });
    vm.register_builtin("buffer_get_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_resize", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().buffer_resize(a[0].as_int32(), static_cast<std::size_t>(std::max<std::int64_t>(0, a[1].as_int64())));
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_seek", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->files().buffer_seek(a[0].as_int32(), a[1].as_int32(), a[2].as_int64())) : 0.0);
    });
    vm.register_builtin("buffer_tell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_tell(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_read", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->files().buffer_read(a[0].as_int32(), a[1].as_int32()) : RValue::make_real(0.0);
    });
    vm.register_builtin("buffer_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 3u ? r->files().buffer_write(a[0].as_int32(), a[1].as_int32(), a[2]) : -1);
    });
    vm.register_builtin("buffer_peek", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 3u) ? r->files().buffer_peek(a[0].as_int32(), a[1].as_int64(), a[2].as_int32()) : RValue::make_real(0.0);
    });
    vm.register_builtin("buffer_poke", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->files().buffer_poke(a[0].as_int32(), a[1].as_int64(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->files().buffer_copy(a[0].as_int32(), a[1].as_int64(), a[2].as_int64(), a[3].as_int32(), a[4].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_fill", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->files().buffer_fill(a[0].as_int32(), a[1].as_int64(), a[2].as_int32(), a[3], a[4].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_base64_encode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 3u) ? r->files().buffer_base64_encode(a[0].as_int32(), a[1].as_int64(), a[2].as_int64()) : std::string());
    });
    vm.register_builtin("buffer_base64_decode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_base64_decode(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("buffer_md5", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 3u) ? r->files().buffer_md5(a[0].as_int32(), a[1].as_int64(), a[2].as_int64()) : std::string());
    });

    // Base64 & MD5
    vm.register_builtin("base64_encode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string_view s = a[0].as_string_view();
        return RValue::make_string(FileIniManager::base64_encode_bytes(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
    });
    vm.register_builtin("base64_decode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const auto bytes = FileIniManager::base64_decode_bytes(a[0].as_string_view());
        return RValue::make_string(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    });
    vm.register_builtin("md5_string_utf8", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::md5_string_utf8(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("md5_string_unicode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::md5_string_unicode(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("md5_file", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->files().md5_file(a[0].as_string_view()) : std::string());
    });

    // =========================================================================
    // 6. Legacy sound_* Facade, GMS 1.x Music, Streams & 3D Audio Emitters/Listener
    // =========================================================================
    vm.register_builtin("sound_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sound_exists(a[0].as_int32()));
    });
    vm.register_builtin("sound_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->audio().sound_get_name(a[0].as_int32()) : std::string("<undefined>"));
    });
    vm.register_builtin("sound_get_kind", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().sound_get_kind(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("sound_volume", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().set_sound_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()), 0.0);
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_fade", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->audio().set_sound_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_global_volume", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().set_legacy_global_volume(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_pan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().create_stream(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("sound_replace", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->audio().replace_sound(a[0].as_int32(), a[1].as_string_view(), static_cast<std::uint32_t>(a[2].as_int32())));
    });
    vm.register_builtin("sound_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().delete_sound(a[0].as_int32()));
    });

    vm.register_builtin("audio_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->audio().sound_get_name(a[0].as_int32()) : std::string("<undefined>"));
    });
    vm.register_builtin("audio_sound_length", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->audio().get_sound_length(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("audio_sound_get_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().get_sound_gain(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_sound_get_pitch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().get_sound_pitch(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_sound_get_track_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->audio().get_track_position(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("audio_sound_set_track_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().set_track_position(a[0].as_int32(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_pause_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().pause_all(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_resume_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().resume_all(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_is_paused", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().is_paused(a[0].as_int32()));
    });
    vm.register_builtin("audio_create_stream", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().create_stream(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("audio_destroy_stream", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r && n >= 1u && r->audio().destroy_stream(a[0].as_int32()) ? 1.0 : -1.0);
    });
    vm.register_builtin("audio_play_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().play_music(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_stop_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().stop_music(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_pause_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().pause_music(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_resume_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().resume_music(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_music_is_playing", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->audio().is_music_playing());
    });
    vm.register_builtin("audio_music_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().set_music_gain(static_cast<float>(a[0].as_real()), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_falloff_set_model", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().set_falloff_model(static_cast<AudioFalloffModel>(a[0].as_int32()));
        return RValue::make_undefined();
    });
    auto fn_listener_pos = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->audio().set_listener_position(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    };
    vm.register_builtin("audio_listener_position", fn_listener_pos);
    vm.register_builtin("audio_listener_set_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().set_listener_position(static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        else if (r && n >= 3u)
            r->audio().set_listener_position(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_orientation", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u)
            r->audio().set_listener_orientation(
                static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_set_orientation", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 7u)
            r->audio().set_listener_orientation(
                static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()));
        else if (r && n >= 6u)
            r->audio().set_listener_orientation(
                static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_velocity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->audio().set_listener_velocity(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_set_velocity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().set_listener_velocity(static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        else if (r && n >= 3u)
            r->audio().set_listener_velocity(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->audio().emitter_create()) : -1.0);
    });
    vm.register_builtin("audio_emitter_free", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().emitter_free(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().emitter_exists(a[0].as_int32()));
    });
    vm.register_builtin("audio_emitter_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().emitter_position(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_velocity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().emitter_velocity(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_falloff", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().emitter_falloff(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().emitter_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_pitch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().emitter_pitch(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_play_sound_at", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(-1.0);
        const float gain = (n >= 10u) ? static_cast<float>(a[9].as_real()) : -1.0f;
        const float off = (n >= 11u) ? static_cast<float>(a[10].as_real()) : -1.0f;
        const float pitch = (n >= 12u) ? static_cast<float>(a[11].as_real()) : -1.0f;
        return RValue::make_real(static_cast<double>(r->audio().play_sound_at(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
            a[7].as_bool(), a[8].as_real(), gain, off, pitch)));
    });
    vm.register_builtin("audio_play_sound_on", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        const float gain = (n >= 5u) ? static_cast<float>(a[4].as_real()) : -1.0f;
        const float off = (n >= 6u) ? static_cast<float>(a[5].as_real()) : -1.0f;
        const float pitch = (n >= 7u) ? static_cast<float>(a[6].as_real()) : -1.0f;
        return RValue::make_real(static_cast<double>(r->audio().play_sound_on(
            a[0].as_int32(), a[1].as_int32(), a[2].as_bool(), a[3].as_real(), gain, off, pitch)));
    });
    vm.register_builtin("audio_channel_num", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_system", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(1.0); // audio_new_system
    });

    // =========================================================================
    // 7. Gamepad, Legacy Joystick, Virtual Keys, Device Mouse, Input, Clipboard, Window
    // =========================================================================
    vm.register_builtin("gamepad_is_supported", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_bool(true);
    });
    vm.register_builtin("gamepad_get_device_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(static_cast<double>(InputState::kMaxGamepads));
    });
    vm.register_builtin("gamepad_is_connected", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32()));
    });
    vm.register_builtin("gamepad_get_description", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->input().gamepad_get_description(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("gamepad_button_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_button_count(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_axis_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_count(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_axis_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32(), a[1].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_button_check", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->input().gamepad_button_check(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("gamepad_button_check_pressed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->input().gamepad_button_check_pressed(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("gamepad_button_check_released", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->input().gamepad_button_check_released(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("gamepad_button_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->input().gamepad_button_value(a[0].as_int32(), a[1].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_set_axis_deadzone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().gamepad_set_axis_deadzone(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("gamepad_get_axis_deadzone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_get_axis_deadzone(a[0].as_int32())) : 0.05);
    });
    vm.register_builtin("gamepad_set_button_threshold", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().gamepad_set_button_threshold(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("gamepad_get_button_threshold", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_get_button_threshold(a[0].as_int32())) : 0.5);
    });
    vm.register_builtin("gamepad_set_vibration", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u && r->window_bridge().set_gamepad_vibration)
            r->window_bridge().set_gamepad_vibration(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });

    // Legacy joystick_* (1-based joystick id mapped to gamepad slot id - 1)
    vm.register_builtin("joystick_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32() - 1));
    });
    vm.register_builtin("joystick_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->input().gamepad_get_description(a[0].as_int32() - 1) : std::string());
    });
    vm.register_builtin("joystick_axes", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_count(a[0].as_int32() - 1)) : 0.0);
    });
    vm.register_builtin("joystick_buttons", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_button_count(a[0].as_int32() - 1)) : 0.0);
    });
    vm.register_builtin("joystick_has_pov", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32() - 1));
    });
    vm.register_builtin("joystick_check_button", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const int slot = a[0].as_int32() - 1;
        const int btn = a[1].as_int32() - 1;
        return RValue::make_bool(btn >= 0 && btn < 16 && r->input().gamepad_button_check(slot, 32769 + btn));
    });
    vm.register_builtin("joystick_xpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32785)) : 0.0);
    });
    vm.register_builtin("joystick_ypos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32786)) : 0.0);
    });
    vm.register_builtin("joystick_zpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32787)) : 0.0);
    });
    vm.register_builtin("joystick_rpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32788)) : 0.0);
    });
    vm.register_builtin("joystick_upos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("joystick_vpos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("joystick_pov", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        const int s = a[0].as_int32() - 1;
        const int dx = (r->input().gamepad_button_check(s, 32784) ? 1 : 0) - (r->input().gamepad_button_check(s, 32783) ? 1 : 0);
        const int dy = (r->input().gamepad_button_check(s, 32782) ? 1 : 0) - (r->input().gamepad_button_check(s, 32781) ? 1 : 0);
        if (dx == 0 && dy == 0) return RValue::make_real(-1.0);
        double deg = std::atan2(static_cast<double>(dx), static_cast<double>(-dy)) * 180.0 / kPi;
        if (deg < 0.0) deg += 360.0;
        return RValue::make_real(deg);
    });
    vm.register_builtin("joystick_direction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(101.0); // vk_numpad5 (center)
        const int s = a[0].as_int32() - 1;
        const float x = r->input().gamepad_axis_value(s, 32785);
        const float y = r->input().gamepad_axis_value(s, 32786);
        int col = (x < -0.5f) ? 0 : (x > 0.5f ? 2 : 1);
        int row = (y < -0.5f) ? 2 : (y > 0.5f ? 0 : 1);
        return RValue::make_real(static_cast<double>(97 + row * 3 + col)); // vk_numpad1..9
    });

    // Virtual keys & device_mouse_*
    vm.register_builtin("virtual_key_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 5u) ? static_cast<double>(r->input().virtual_key_add(
            static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), a[4].as_int32())) : -1.0);
    });
    vm.register_builtin("virtual_key_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().virtual_key_delete(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("virtual_key_show", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().virtual_key_show(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("virtual_key_hide", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().virtual_key_hide(a[0].as_int32()); return RValue::make_undefined();
    });

    vm.register_builtin("device_mouse_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().room_mouse_x() : 0.0);
    });
    vm.register_builtin("device_mouse_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().room_mouse_y() : 0.0);
    });
    vm.register_builtin("device_mouse_raw_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? static_cast<double>(r->input().window_mouse_x()) : 0.0);
    });
    vm.register_builtin("device_mouse_raw_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? static_cast<double>(r->input().window_mouse_y()) : 0.0);
    });
    vm.register_builtin("device_mouse_x_to_gui", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().gui_mouse_x() : 0.0);
    });
    vm.register_builtin("device_mouse_y_to_gui", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().gui_mouse_y() : 0.0);
    });
    vm.register_builtin("device_mouse_check_button", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && a[0].as_int32() == 0 && r->input().mouse_down(a[1].as_int32()));
    });
    vm.register_builtin("device_mouse_check_button_pressed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && a[0].as_int32() == 0 && r->input().mouse_pressed(a[1].as_int32()));
    });
    vm.register_builtin("device_mouse_check_button_released", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && a[0].as_int32() == 0 && r->input().mouse_released(a[1].as_int32()));
    });
    vm.register_builtin("device_mouse_dbclick_enable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("device_get_tilt_x", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("device_get_tilt_y", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("device_get_tilt_z", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });

    // Extended Keyboard / Mouse / IO / Clipboard
    vm.register_builtin("keyboard_set_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().set_key_map(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("keyboard_get_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().get_key_map(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("keyboard_unset_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->input().unset_key_map(); return RValue::make_undefined();
    });
    vm.register_builtin("keyboard_key_press", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().simulate_key_press(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("keyboard_key_release", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().simulate_key_release(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("mouse_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().clear_mouse(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("mouse_wheel_up", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->input().mouse_wheel_up());
    });
    vm.register_builtin("mouse_wheel_down", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->input().mouse_wheel_down());
    });
    vm.register_builtin("io_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->input().clear_io(); return RValue::make_undefined();
    });
    vm.register_builtin("io_handle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("clipboard_has_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->window_bridge().has_clipboard && r->window_bridge().has_clipboard());
    });
    vm.register_builtin("clipboard_get_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_string((r && r->window_bridge().get_clipboard) ? r->window_bridge().get_clipboard() : std::string());
    });
    vm.register_builtin("clipboard_set_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u && r->window_bridge().set_clipboard) r->window_bridge().set_clipboard(a[0].to_gml_string());
        return RValue::make_undefined();
    });

    // Window & Display Extensions
    vm.register_builtin("window_center", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->window_bridge().center) r->window_bridge().center(); return RValue::make_undefined();
    });
    vm.register_builtin("window_set_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u && r->window_bridge().set_position)
            r->window_bridge().set_position(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("window_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real((r && r->window_bridge().get_x) ? static_cast<double>(r->window_bridge().get_x()) : 0.0);
    });
    vm.register_builtin("window_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real((r && r->window_bridge().get_y) ? static_cast<double>(r->window_bridge().get_y()) : 0.0);
    });
    vm.register_builtin("window_set_cursor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u && r->window_bridge().set_cursor_visible)
            r->window_bridge().set_cursor_visible(a[0].as_int32() != -1); // cr_none = -1
        return RValue::make_undefined();
    });
    auto fn_win_col = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };
    vm.register_builtin("window_set_color", fn_win_col);
    vm.register_builtin("window_set_colour", fn_win_col);
    vm.register_builtin("window_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->input().window_mouse_x()) : 0.0);
    });
    vm.register_builtin("window_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->input().window_mouse_y()) : 0.0);
    });
    vm.register_builtin("window_has_focus", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(!r || !r->window_bridge().has_focus || r->window_bridge().has_focus());
    });
    vm.register_builtin("display_reset", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("display_set_windows_alternate_sync", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("display_get_dpi_x", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(96.0); });
    vm.register_builtin("display_get_dpi_y", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(96.0); });

    // =========================================================================
    // 8. Instances, Events, Rooms, Objects, Scripts, Assets & Highscores
    // =========================================================================
    vm.register_builtin("instance_change", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            (void)v.change_instance(inst, a[0].as_int32(), a[1].as_bool());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("instance_copy", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* src = as_inst(self);
        if (!src) return RValue::make_real(-4.0);
        const bool perf = (n >= 1u) ? a[0].as_bool() : true;
        InstanceObject* dst = v.create_instance(src->x, src->y, src->object_index, -1, false, -1, -1, true, src->depth);
        if (!dst) return RValue::make_real(-4.0);
        dst->xstart = src->xstart; dst->ystart = src->ystart;
        dst->xprevious = src->xprevious; dst->yprevious = src->yprevious;
        dst->hspeed = src->hspeed; dst->vspeed = src->vspeed;
        dst->speed = src->speed; dst->direction = src->direction;
        dst->gravity = src->gravity; dst->gravity_direction = src->gravity_direction;
        dst->friction = src->friction;
        dst->sprite_index = src->sprite_index; dst->mask_index = src->mask_index;
        dst->image_index = src->image_index; dst->image_speed = src->image_speed;
        dst->image_xscale = src->image_xscale; dst->image_yscale = src->image_yscale;
        dst->image_angle = src->image_angle; dst->image_alpha = src->image_alpha;
        dst->image_blend = src->image_blend;
        dst->visible = src->visible; dst->solid = src->solid; dst->persistent = src->persistent;
        dst->alarm = src->alarm;
        for (std::uint32_t vid : src->var_order_ids()) {
            if (const RValue* val = src->find_own_var_id(vid)) dst->set_var_id(vid, *val);
        }
        dst->mark_bbox_dirty();
        if (perf) (void)v.perform_event_on_instance(dst, dst, 0, 0); // EvCreate
        return RValue::make_real(static_cast<double>(dst->instance_id));
    });
    vm.register_builtin("instance_activate_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 5u) return RValue::make_undefined();
        const double rx1 = a[0].as_real(), ry1 = a[1].as_real();
        const double rx2 = rx1 + a[2].as_real(), ry2 = ry1 + a[3].as_real();
        const bool inside = a[4].as_bool();
        for (const auto& inst : v.instances()) {
            if (!inst || inst->destroyed || inst->active) continue;
            const InstanceBBox& b = v.get_instance_bbox(*inst);
            const bool overlaps = b.valid
                ? !(b.right < rx1 || b.left > rx2 || b.bottom < ry1 || b.top > ry2)
                : (inst->x >= rx1 && inst->x <= rx2 && inst->y >= ry1 && inst->y <= ry2);
            if (overlaps == inside) v.set_instance_active(inst.get(), true);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("instance_deactivate_region", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_undefined();
        const double rx1 = a[0].as_real(), ry1 = a[1].as_real();
        const double rx2 = rx1 + a[2].as_real(), ry2 = ry1 + a[3].as_real();
        const bool inside = a[4].as_bool();
        const InstanceObject* ignore = a[5].as_bool() ? as_inst(self) : nullptr;
        for (const auto& inst : v.instances()) {
            if (!inst || inst->destroyed || !inst->active || inst.get() == ignore) continue;
            const InstanceBBox& b = v.get_instance_bbox(*inst);
            const bool overlaps = b.valid
                ? !(b.right < rx1 || b.left > rx2 || b.bottom < ry1 || b.top > ry2)
                : (inst->x >= rx1 && inst->x <= rx2 && inst->y >= ry1 && inst->y <= ry2);
            if (overlaps == inside) v.set_instance_active(inst.get(), false);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("event_perform", [](Vm& v, YYObjectBase* self, YYObjectBase* other, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            (void)v.perform_event_on_instance(inst, as_inst(other) ? as_inst(other) : inst, a[0].as_int32(), a[1].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("event_perform_object", [](Vm& v, YYObjectBase* self, YYObjectBase* other, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 3u) {
            if (const EffectiveEventHandler* h = v.find_event_handler(a[0].as_int32(), a[1].as_int32(), a[2].as_int32())) {
                (void)v.execute_event_handler(inst, as_inst(other) ? as_inst(other) : inst, a[1].as_int32(), a[2].as_int32(), *h);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("event_user", [](Vm& v, YYObjectBase* self, YYObjectBase* other, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 1u) {
            // EvOther = 7, User Event 0..15 = subtypes 10..25
            (void)v.perform_event_on_instance(inst, as_inst(other) ? as_inst(other) : inst, 7, 10 + a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("alarm_get", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* inst = as_inst(self);
        const int idx = (n >= 1u) ? a[0].as_int32() : -1;
        return RValue::make_real((inst && idx >= 0 && idx < 12) ? inst->alarm[static_cast<std::size_t>(idx)] : -1.0);
    });
    vm.register_builtin("alarm_set", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            const int idx = a[0].as_int32();
            if (idx >= 0 && idx < 12) inst->alarm[static_cast<std::size_t>(idx)] = a[1].as_int32();
        }
        return RValue::make_undefined();
    });

    // Rooms
    vm.register_builtin("room_next", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(resolve_room_next(v.game_data(), a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("room_previous", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(resolve_room_previous(v.game_data(), a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("room_set_view_enabled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->room_set_view_enabled(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("room_set_view", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 16u) {
            ActiveView av{};
            av.visible = a[2].as_bool();
            av.view_x = a[3].as_real();
            av.view_y = a[4].as_real();
            av.view_w = a[5].as_real();
            av.view_h = a[6].as_real();
            av.port_x = a[7].as_real();
            av.port_y = a[8].as_real();
            av.port_w = a[9].as_real();
            av.port_h = a[10].as_real();
            av.hborder = a[11].as_real();
            av.vborder = a[12].as_real();
            av.hspeed = a[13].as_real();
            av.vspeed = a[14].as_real();
            av.follow_object = a[15].as_int32();
            r->room_set_view(a[0].as_int32(), a[1].as_int32(), av);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("room_set_background", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 12u) {
            ActiveBackground ab{};
            ab.visible = a[2].as_bool();
            ab.foreground = a[3].as_bool();
            ab.index = a[4].as_int32();
            ab.x = a[5].as_real();
            ab.y = a[6].as_real();
            ab.tile_x = a[7].as_bool();
            ab.tile_y = a[8].as_bool();
            ab.hspeed = a[9].as_real();
            ab.vspeed = a[10].as_real();
            ab.alpha = a[11].as_real();
            r->room_set_background(a[0].as_int32(), a[1].as_int32(), ab);
        }
        return RValue::make_undefined();
    });
    auto fn_room_bg_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->room_set_background_colour(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int32()) & 0xFFFFFFu, a[2].as_bool());
        return RValue::make_undefined();
    };
    vm.register_builtin("room_set_background_colour", fn_room_bg_col);
    vm.register_builtin("room_set_background_color", fn_room_bg_col);

    // Objects, Scripts & Assets
    vm.register_builtin("object_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && v.object_info(a[0].as_int32()) != nullptr);
    });
    vm.register_builtin("object_get_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_real(oi ? static_cast<double>(oi->sprite_index) : -1.0);
    });
    vm.register_builtin("object_get_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_real(oi ? static_cast<double>(oi->mask_index) : -1.0);
    });
    vm.register_builtin("object_get_solid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_bool(oi != nullptr && oi->solid);
    });
    vm.register_builtin("object_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_bool(oi != nullptr && oi->visible);
    });
    vm.register_builtin("object_get_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_real(oi ? oi->depth : 0.0);
    });
    vm.register_builtin("object_get_persistent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_bool(oi != nullptr && oi->persistent);
    });
    vm.register_builtin("object_set_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->sprite_index = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->mask_index = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_solid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->solid = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->visible = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->depth = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_persistent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->persistent = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("script_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_bool(false);
        const std::int32_t id = a[0].as_int32();
        return RValue::make_bool(id >= 0 && static_cast<std::size_t>(id) < v.game_data().scripts.size());
    });
    vm.register_builtin("script_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) {
            const std::int32_t id = a[0].as_int32();
            const std::size_t sc_cnt = v.game_data().scripts.size();
            if (id >= 0 && static_cast<std::size_t>(id) < sc_cnt) {
                return RValue::make_string(v.game_data().scripts[static_cast<std::size_t>(id)].name);
            }
            if (v.game_data().profile.asset_era >= AssetEra::GMS2_3 && id >= 0) {
                const std::size_t bi = static_cast<std::size_t>(id) - sc_cnt;
                if (bi < v.builtin_names().size()) {
                    return RValue::make_string(v.builtin_names()[bi]);
                }
            }
        }
        return RValue::make_string("<undefined>");
    });
    vm.register_builtin("asset_get_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-1.0);
        const std::string_view name = a[0].as_string_view();
        const GameData& d = v.game_data();
        for (std::size_t i = 0; i < d.objects.size(); ++i) if (d.objects[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.sprites.size(); ++i) if (d.sprites[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.sounds.size(); ++i) if (d.sounds[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.rooms.size(); ++i) if (d.rooms[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.backgrounds.size(); ++i) if (d.backgrounds[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.paths.size(); ++i) if (d.paths[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.scripts.size(); ++i) if (d.scripts[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.fonts.size(); ++i) if (d.fonts[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.timelines.size(); ++i) if (d.timelines[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.shaders.size(); ++i) if (d.shaders[i].name == name) return RValue::make_real(static_cast<double>(i));
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("asset_get_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-1.0);
        const std::string_view name = a[0].as_string_view();
        const GameData& d = v.game_data();
        const bool gms2 = d.profile.is_gms2;
        for (const auto& o : d.objects) if (o.name == name) return RValue::make_real(0.0);
        for (const auto& s : d.sprites) if (s.name == name) return RValue::make_real(1.0);
        for (const auto& s : d.sounds) if (s.name == name) return RValue::make_real(2.0);
        for (const auto& r : d.rooms) if (r.name == name) return RValue::make_real(3.0);
        for (const auto& b : d.backgrounds) if (b.name == name) return RValue::make_real(gms2 ? 13.0 : 4.0);
        for (const auto& p : d.paths) if (p.name == name) return RValue::make_real(gms2 ? 4.0 : 5.0);
        for (const auto& s : d.scripts) if (s.name == name) return RValue::make_real(gms2 ? 5.0 : 6.0);
        for (const auto& f : d.fonts) if (f.name == name) return RValue::make_real(gms2 ? 6.0 : 7.0);
        for (const auto& t : d.timelines) if (t.name == name) return RValue::make_real(gms2 ? 7.0 : 8.0);
        for (const auto& sh : d.shaders) if (sh.name == name) return RValue::make_real(gms2 ? 8.0 : 9.0);
        return RValue::make_real(-1.0);
    });

    // Highscore table
    vm.register_builtin("highscore_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->highscore_clear(); return RValue::make_undefined();
    });
    vm.register_builtin("highscore_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->highscore_add(a[0].to_gml_string(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("highscore_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->highscore_value(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("highscore_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->highscore_name(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("draw_highscore", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 4u) return RValue::make_undefined();
        const float x1 = static_cast<float>(a[0].as_real());
        const float y1 = static_cast<float>(a[1].as_real());
        const float x2 = static_cast<float>(a[2].as_real());
        const float y2 = static_cast<float>(a[3].as_real());
        const float row_h = (y2 - y1) / 10.0f;
        const std::int32_t old_ha = r->get_draw_halign();
        const std::int32_t old_va = r->get_draw_valign();
        r->set_draw_valign(0);
        for (int i = 1; i <= 10; ++i) {
            const float ry = y1 + static_cast<float>(i - 1) * row_h;
            r->set_draw_halign(0);
            r->renderer()->draw_text(r->highscore_name(i), x1, ry);
            r->set_draw_halign(2);
            const std::string sc = RValue::make_real(r->highscore_value(i)).to_gml_string();
            r->renderer()->draw_text(sc, x2, ry);
        }
        r->set_draw_halign(old_ha);
        r->set_draw_valign(old_va);
        return RValue::make_undefined();
    });

    // =========================================================================
    // 9. Date/Time, OS, Math, Strings, Dynamic Vars & Safe Stubs
    // =========================================================================
    vm.register_builtin("date_current_datetime", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const std::tm t = current_tm_for_tz(r ? r->timezone_mode() : 0);
        return RValue::make_real(make_datetime(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec));
    });
    vm.register_builtin("date_create_datetime", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_real(0.0);
        return RValue::make_real(make_gm_datetime(
            a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32()));
    });
    vm.register_builtin("date_get_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).year) : 1899.0);
    });
    vm.register_builtin("date_get_month", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).month) : 12.0);
    });
    vm.register_builtin("date_get_day", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).day) : 30.0);
    });
    vm.register_builtin("date_get_weekday", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).weekday) : 6.0);
    });
    vm.register_builtin("date_get_hour", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).hour) : 0.0);
    });
    vm.register_builtin("date_get_minute", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).minute) : 0.0);
    });
    vm.register_builtin("date_get_second", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).second) : 0.0);
    });
    vm.register_builtin("date_second_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) * 86400.0 : 0.0);
    });
    vm.register_builtin("date_minute_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) * 1440.0 : 0.0);
    });
    vm.register_builtin("date_hour_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) * 24.0 : 0.0);
    });
    vm.register_builtin("date_day_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) : 0.0);
    });
    vm.register_builtin("date_compare_datetime", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double d = a[0].as_real() - a[1].as_real();
        return RValue::make_real(std::abs(d) < (0.5 / 86400.0) ? 0.0 : (d < 0.0 ? -1.0 : 1.0));
    });
    vm.register_builtin("get_timer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->current_time_ms() * 1000.0 : 0.0);
    });

    // OS
    vm.register_builtin("os_get_language", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string("en"); });
    vm.register_builtin("os_get_region", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string("US"); });
    vm.register_builtin("os_powersave_enable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("os_is_network_connected", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("os_is_paused", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });

    // Extended Math
    vm.register_builtin("arcsin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::asin(std::clamp(a[0].as_real(), -1.0, 1.0)) : 0.0);
    });
    vm.register_builtin("arccos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::acos(std::clamp(a[0].as_real(), -1.0, 1.0)) : 0.0);
    });
    vm.register_builtin("arctan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::atan(a[0].as_real()) : 0.0);
    });
    vm.register_builtin("darcsin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::asin(std::clamp(a[0].as_real(), -1.0, 1.0)) * 180.0 / kPi : 0.0);
    });
    vm.register_builtin("darccos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::acos(std::clamp(a[0].as_real(), -1.0, 1.0)) * 180.0 / kPi : 0.0);
    });
    vm.register_builtin("darctan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::atan(a[0].as_real()) * 180.0 / kPi : 0.0);
    });
    vm.register_builtin("tan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::tan(a[0].as_real()) : 0.0);
    });
    vm.register_builtin("power", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::pow(a[0].as_real(), a[1].as_real()) : 0.0);
    });
    vm.register_builtin("point_distance_3d", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_real(0.0);
        const double dx = a[3].as_real() - a[0].as_real();
        const double dy = a[4].as_real() - a[1].as_real();
        const double dz = a[5].as_real() - a[2].as_real();
        return RValue::make_real(std::sqrt(dx * dx + dy * dy + dz * dz));
    });
    vm.register_builtin("dot_product", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 4u ? (a[0].as_real() * a[2].as_real() + a[1].as_real() * a[3].as_real()) : 0.0);
    });
    vm.register_builtin("dot_product_3d", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 6u ? (a[0].as_real() * a[3].as_real() + a[1].as_real() * a[4].as_real() + a[2].as_real() * a[5].as_real()) : 0.0);
    });
    auto fn_dot2n = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const double l1 = std::hypot(x1, y1), l2 = std::hypot(x2, y2);
        return RValue::make_real((l1 > 1e-12 && l2 > 1e-12) ? ((x1 * x2 + y1 * y2) / (l1 * l2)) : 0.0);
    };
    auto fn_dot3n = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), z1 = a[2].as_real();
        const double x2 = a[3].as_real(), y2 = a[4].as_real(), z2 = a[5].as_real();
        const double l1 = std::sqrt(x1 * x1 + y1 * y1 + z1 * z1);
        const double l2 = std::sqrt(x2 * x2 + y2 * y2 + z2 * z2);
        return RValue::make_real((l1 > 1e-12 && l2 > 1e-12) ? ((x1 * x2 + y1 * y2 + z1 * z2) / (l1 * l2)) : 0.0);
    };
    vm.register_builtin("dot_product_normalised", fn_dot2n);
    vm.register_builtin("dot_product_normalized", fn_dot2n);
    vm.register_builtin("dot_product_3d_normalised", fn_dot3n);
    vm.register_builtin("dot_product_3d_normalized", fn_dot3n);

    // Extended Strings (1-based UTF-8 codepoint indexing matching GameMaker)
    vm.register_builtin("string_delete", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        const std::string src = a[0].to_gml_string();
        const std::size_t total = utf8_codepoint_count(src);
        const std::int32_t idx1 = a[1].as_int32();
        const std::int32_t cnt = a[2].as_int32();
        if (cnt <= 0 || idx1 > static_cast<std::int32_t>(total)) return RValue::make_string(src);
        const std::size_t start = static_cast<std::size_t>(std::max(1, idx1) - 1);
        const std::size_t end = std::min(total, start + static_cast<std::size_t>(cnt));
        std::string out = utf8_slice_cp(src, 0, start);
        out += utf8_slice_cp(src, end, total - end);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_insert", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        const std::string sub = a[0].to_gml_string();
        const std::string dst = a[1].to_gml_string();
        const std::size_t total = utf8_codepoint_count(dst);
        const std::size_t pos = static_cast<std::size_t>(std::clamp(a[2].as_int32() - 1, 0, static_cast<int>(total)));
        std::string out = utf8_slice_cp(dst, 0, pos);
        out += sub;
        out += utf8_slice_cp(dst, pos, total - pos);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        std::size_t count = 0, pos = 0;
        while ((pos = str.find(sub, pos)) != std::string::npos) {
            ++count;
            pos += sub.size();
        }
        return RValue::make_real(static_cast<double>(count));
    });
    vm.register_builtin("string_format", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        const double val = a[0].as_real();
        const int tot = std::max(0, a[1].as_int32());
        const int dec = std::clamp(a[2].as_int32(), 0, 15);
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(dec) << val;
        std::string s = oss.str();
        const std::size_t dot = s.find('.');
        const int int_len = static_cast<int>(dot == std::string::npos ? s.size() : dot);
        if (int_len < tot) {
            s.insert(0u, static_cast<std::size_t>(tot - int_len), ' ');
        }
        return RValue::make_string(std::move(s));
    });
    vm.register_builtin("string_letters", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string s = a[0].to_gml_string();
        std::string out;
        for (char c : s) if (std::isalpha(static_cast<unsigned char>(c))) out.push_back(c);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_lettersdigits", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string s = a[0].to_gml_string();
        std::string out;
        for (char c : s) if (std::isalnum(static_cast<unsigned char>(c))) out.push_back(c);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_byte_length", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(a[0].to_gml_string().size()) : 0.0);
    });
    vm.register_builtin("string_byte_at", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const std::string s = a[0].to_gml_string();
        const int idx = a[1].as_int32() - 1;
        if (idx >= 0 && static_cast<std::size_t>(idx) < s.size()) {
            return RValue::make_real(static_cast<double>(static_cast<unsigned char>(s[static_cast<std::size_t>(idx)])));
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("string_set_byte_at", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        std::string s = a[0].to_gml_string();
        const int idx = a[1].as_int32() - 1;
        if (idx >= 0 && static_cast<std::size_t>(idx) < s.size()) {
            s[static_cast<std::size_t>(idx)] = static_cast<char>(a[2].as_int32() & 0xFF);
        }
        return RValue::make_string(std::move(s));
    });
    vm.register_builtin("ansi_char", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const char ch = (n >= 1u) ? static_cast<char>(a[0].as_int32() & 0xFF) : '\0';
        return RValue::make_string(std::string(1u, ch));
    });
    vm.register_builtin("string_hash_to_newline", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n ? hash_to_newline(a[0].to_gml_string()) : "");
    });

    // Dynamic variable inspection (legacy GM8/GMS1)
    vm.register_builtin("variable_global_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && v.global_scope().has_own_var(a[0].as_string_view()));
    });
    vm.register_builtin("variable_global_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) {
            if (const RValue* val = v.global_scope().find_own_var(a[0].as_string_view())) return *val;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("variable_global_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) v.global_scope().set_var(a[0].as_string_view(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("variable_local_exists", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(self != nullptr && n >= 1u && self->has_own_var(a[0].as_string_view()));
    });
    vm.register_builtin("variable_local_get", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (self != nullptr && n >= 1u) {
            if (const RValue* val = self->find_own_var(a[0].as_string_view())) return *val;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("variable_local_set", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (self != nullptr && n >= 2u) self->set_var(a[0].as_string_view(), a[1]);
        return RValue::make_undefined();
    });

    // Dialogs, extensions, and platform services
    vm.register_builtin("code_is_compiled", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("parameter_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("parameter_string", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); });
    vm.register_builtin("show_message", bi_dialog<DialogKind::Message>);
    vm.register_builtin("show_message_async", bi_dialog<DialogKind::Message, true>);
    vm.register_builtin("show_message_ext", bi_dialog<DialogKind::Choice>);
    vm.register_builtin("show_question", bi_dialog<DialogKind::Question>);
    vm.register_builtin("show_question_async", bi_dialog<DialogKind::Question, true>);
    vm.register_builtin("show_error", bi_dialog<DialogKind::Error>);
    vm.register_builtin("get_string", bi_dialog<DialogKind::Input>);
    vm.register_builtin("get_integer", bi_dialog<DialogKind::Input, false, true>);
    vm.register_builtin("get_string_async", bi_dialog<DialogKind::Input, true>);
    vm.register_builtin("get_integer_async", bi_dialog<DialogKind::Input, true, true>);
    vm.register_builtin("show_debug_overlay", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("get_open_filename", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); });
    vm.register_builtin("get_save_filename", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); });

    auto ret_zero = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); };
    auto ret_neg1 = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(-1.0); };
    auto ret_false = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); };
    auto ret_undef = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };

    vm.register_builtin("external_define", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        const std::string dll = a[0].to_gml_string();
        const std::string fn = a[1].to_gml_string();
        const int call_type = a[2].as_int32();
        const int ret_type = a[3].as_int32();
        const int num_args = std::clamp(a[4].as_int32(), 0, 16);
        std::vector<int> arg_types;
        for (int i = 0; i < num_args && static_cast<std::size_t>(5 + i) < n; ++i) {
            arg_types.push_back(a[static_cast<std::size_t>(5 + i)].as_int32());
        }
        return RValue::make_real(static_cast<double>(
            r->extensions().external_define(dll, fn, call_type, ret_type, arg_types)));
    });
    vm.register_builtin("external_call", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        return r->extensions().external_call(a[0].as_int32(), n > 1u ? (a + 1) : nullptr, n > 1u ? (n - 1u) : 0u);
    });
    vm.register_builtin("external_free", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->extensions().external_free(a[0].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("extension_stubfunc_real", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(0.0);
    });
    vm.register_builtin("extension_stubfunc_string", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("");
    });
    vm.register_builtin("achievement_login", ret_undef);
    vm.register_builtin("achievement_available", ret_false);
    vm.register_builtin("achievement_post", ret_undef);
    vm.register_builtin("achievement_post_score", ret_undef);
    vm.register_builtin("achievement_show_leaderboards", ret_undef);
    vm.register_builtin("iap_activate", ret_undef);
    vm.register_builtin("iap_is_purchased", ret_false);
    vm.register_builtin("iap_store_status", ret_zero);
    vm.register_builtin("iap_acquire", ret_undef);
    vm.register_builtin("iap_event_queue", ret_neg1);
    vm.register_builtin("ads_enable", ret_undef);
    vm.register_builtin("ads_disable", ret_undef);
    vm.register_builtin("ads_get_display_width", ret_zero);
    vm.register_builtin("ads_get_display_height", ret_zero);
    vm.register_builtin("http_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().http_request(a[0].to_gml_string(), "GET", {}, {})));
    });
    vm.register_builtin("http_post_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        const std::string body_str = a[1].to_gml_string();
        std::vector<std::uint8_t> body(body_str.begin(), body_str.end());
        std::vector<std::pair<std::string, std::string>> hdrs = {
            {"Content-Type", "application/x-www-form-urlencoded"}
        };
        return RValue::make_real(static_cast<double>(
            r->net().http_request(a[0].to_gml_string(), "POST", std::move(hdrs), std::move(body))));
    });
    vm.register_builtin("debug_event", ret_undef);
    vm.register_builtin("debug_get_callstack", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
    });

    // Physics world and fixture functions
    vm.register_builtin("physics_apply_impulse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_impulse(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                       static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_force", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_force(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                     static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_local_impulse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_local_impulse(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                             static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_local_force", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_local_force(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                           static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_world_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v)) {
            const float ptm = (n >= 1u) ? static_cast<float>(a[0].as_real()) : 0.1f;
            r->physics().create_world(ptm, 0.0f, 10.0f, r->target_fps());
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_world_gravity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->physics().set_gravity(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_world_update_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().set_update_speed(a[0].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_world_update_iterations", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().set_update_iterations(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->physics().fixture_create()) : -1.0);
    });
    vm.register_builtin("physics_fixture_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().fixture_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_bind", bi_physics_fixture_bind);
}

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
    // DnD Particle Actions
    // =========================================================================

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

    const BuiltinFn noop_undef = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };
    auto ret_false = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); };
    const BuiltinFn save = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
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
    vm.register_builtin("action_save_game",
        runtime.game_data().profile.wad_version <= 12 ? noop_undef : save);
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

void register_graphics_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =======================================================================
    // 1. Shaders & Texture Stages
    // =======================================================================
    vm.register_builtin("shaders_are_supported", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_bool(r && r->renderer() && r->renderer()->is_initialized());
    });
    vm.register_builtin("shader_is_compiled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u) return RValue::make_bool(false);
        return RValue::make_bool(r->renderer()->shader_is_compiled(a[0].as_int32()));
    });
    vm.register_builtin("shader_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) {
            r->renderer()->shader_set(a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_reset", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) {
            r->renderer()->shader_reset();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_current", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r && r->renderer() ? static_cast<double>(r->renderer()->shader_current()) : -1.0);
    });
    vm.register_builtin("shader_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_string("");
        const std::int32_t sid = a[0].as_int32();
        if (r->renderer()) return RValue::make_string(r->renderer()->shader_get_name(sid));
        if (sid >= 0 && static_cast<std::size_t>(sid) < r->game_data().shaders.size()) {
            return RValue::make_string(r->game_data().shaders[static_cast<std::size_t>(sid)].name);
        }
        return RValue::make_string("");
    });
    vm.register_builtin("shader_get_uniform", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->renderer()->shader_get_uniform(a[0].as_int32(), a[1].to_gml_string())));
    });
    vm.register_builtin("shader_get_sampler_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->renderer()->shader_get_sampler_index(a[0].as_int32(), a[1].to_gml_string())));
    });
    vm.register_builtin("shader_set_uniform_f", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u) return RValue::make_undefined();
        float vals[16]{};
        const std::size_t cnt = std::min<std::size_t>(16u, n - 1u);
        for (std::size_t i = 0; i < cnt; ++i) vals[i] = static_cast<float>(a[i + 1u].as_real());
        r->renderer()->shader_set_uniform_f(a[0].as_int32(), vals, cnt);
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_set_uniform_f_array", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u || !a[1].is_array() || !a[1].v.arr) return RValue::make_undefined();
        const auto& elems = a[1].v.arr->elements;
        if (elems.empty()) return RValue::make_undefined();
        std::vector<float> vals(elems.size());
        for (std::size_t i = 0; i < elems.size(); ++i) vals[i] = static_cast<float>(elems[i].as_real());
        r->renderer()->shader_set_uniform_f(a[0].as_int32(), vals.data(), vals.size());
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_set_uniform_f_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 4u) return RValue::make_undefined();
        const auto* raw = r->files().buffer_raw_bytes(a[1].as_int32());
        if (!raw) return RValue::make_undefined();
        const std::size_t off = static_cast<std::size_t>(std::max<std::int64_t>(0, a[2].as_int64()));
        const std::size_t cnt = static_cast<std::size_t>(std::max<std::int64_t>(0, a[3].as_int64()));
        if (cnt == 0u || off + cnt * sizeof(float) > raw->size()) return RValue::make_undefined();
        std::vector<float> vals(cnt);
        std::memcpy(vals.data(), raw->data() + off, cnt * sizeof(float));
        r->renderer()->shader_set_uniform_f(a[0].as_int32(), vals.data(), cnt);
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_set_uniform_i", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u) return RValue::make_undefined();
        std::int32_t vals[16]{};
        const std::size_t cnt = std::min<std::size_t>(16u, n - 1u);
        for (std::size_t i = 0; i < cnt; ++i) vals[i] = a[i + 1u].as_int32();
        r->renderer()->shader_set_uniform_i(a[0].as_int32(), vals, cnt);
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_set_uniform_i_array", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u || !a[1].is_array() || !a[1].v.arr) return RValue::make_undefined();
        const auto& elems = a[1].v.arr->elements;
        if (elems.empty()) return RValue::make_undefined();
        std::vector<std::int32_t> vals(elems.size());
        for (std::size_t i = 0; i < elems.size(); ++i) vals[i] = elems[i].as_int32();
        r->renderer()->shader_set_uniform_i(a[0].as_int32(), vals.data(), vals.size());
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_set_uniform_matrix", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) {
            r->renderer()->shader_set_uniform_matrix(a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_set_uniform_matrix_array", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 2u || !a[1].is_array() || !a[1].v.arr) return RValue::make_undefined();
        const auto& elems = a[1].v.arr->elements;
        if (elems.size() < 16u) return RValue::make_undefined();
        std::vector<float> vals(elems.size());
        for (std::size_t i = 0; i < elems.size(); ++i) vals[i] = static_cast<float>(elems[i].as_real());
        r->renderer()->shader_set_uniform_matrix_array(a[0].as_int32(), vals.data(), vals.size());
        return RValue::make_undefined();
    });
    vm.register_builtin("shader_enable_corner_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) {
            r->renderer()->shader_enable_corner_id(a[0].as_bool());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("texture_get_uvs", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        std::array<float, 4> uvs{0.0f, 0.0f, 1.0f, 1.0f};
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) {
            uvs = r->renderer()->get_texture_uvs(a[0].as_int32());
        }
        for (std::size_t i = 0; i < 4u; ++i) arr->elements[i] = RValue::make_real(uvs[i]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("texture_global_scale", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("texture_debug_messages", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // =======================================================================
    // 2. Custom Vertex Formats & Vertex Buffers (vertex_*)
    // =======================================================================
    vm.register_builtin("vertex_format_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->vertex_buffers().format_begin();
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_format_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->vertex_buffers().format_end()) : -1.0);
    });
    vm.register_builtin("vertex_format_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->vertex_buffers().format_delete(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_format_add_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->vertex_buffers().format_add_position();
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_format_add_position_3d", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->vertex_buffers().format_add_position_3d();
        return RValue::make_undefined();
    });
    auto bi_vf_add_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->vertex_buffers().format_add_color();
        return RValue::make_undefined();
    };
    vm.register_builtin("vertex_format_add_colour", bi_vf_add_col);
    vm.register_builtin("vertex_format_add_color", bi_vf_add_col);
    vm.register_builtin("vertex_format_add_normal", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->vertex_buffers().format_add_normal();
        return RValue::make_undefined();
    });
    auto bi_vf_add_uv = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->vertex_buffers().format_add_texcoord();
        return RValue::make_undefined();
    };
    vm.register_builtin("vertex_format_add_texcoord", bi_vf_add_uv);
    vm.register_builtin("vertex_format_add_textcoord", bi_vf_add_uv);
    vm.register_builtin("vertex_format_add_custom", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->vertex_buffers().format_add_custom(a[0].as_int32(), a[1].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_format_get_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const VertexFormat* fmt = r->vertex_buffers().get_format(a[0].as_int32());
        if (!fmt) return RValue::make_undefined();
        StructObject* st = v.heap().alloc_struct();
        st->set_var("stride", RValue::make_real(static_cast<double>(fmt->stride)));
        RefArray* elems = v.heap().alloc_array(fmt->elements.size(), v.current_array_owner());
        for (std::size_t i = 0; i < fmt->elements.size(); ++i) {
            StructObject* e = v.heap().alloc_struct();
            e->set_var("offset", RValue::make_real(static_cast<double>(fmt->elements[i].offset)));
            e->set_var("type", RValue::make_real(static_cast<double>(fmt->elements[i].type)));
            e->set_var("usage", RValue::make_real(static_cast<double>(fmt->elements[i].usage)));
            elems->elements[i] = RValue::make_object(e);
        }
        st->set_var("elements", RValue::make_array(elems));
        return RValue::make_object(st);
    });

    vm.register_builtin("vertex_create_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->vertex_buffers().create_buffer(0u)) : -1.0);
    });
    vm.register_builtin("vertex_create_buffer_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const std::size_t sz = (n >= 1u && a[0].as_int64() > 0) ? static_cast<std::size_t>(a[0].as_int64()) : 0u;
        return RValue::make_real(r ? static_cast<double>(r->vertex_buffers().create_buffer(sz)) : -1.0);
    });
    vm.register_builtin("vertex_create_buffer_from_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        const auto* raw = r->files().buffer_raw_bytes(a[0].as_int32());
        if (!raw) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->vertex_buffers().create_buffer_from_bytes(*raw, a[1].as_int32(), 0, -1)));
    });
    vm.register_builtin("vertex_create_buffer_from_buffer_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        const auto* raw = r->files().buffer_raw_bytes(a[0].as_int32());
        if (!raw) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->vertex_buffers().create_buffer_from_bytes(*raw, a[1].as_int32(), a[2].as_int64(), a[3].as_int64())));
    });
    vm.register_builtin("vertex_delete_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->vertex_buffers().delete_buffer(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->vertex_buffers().begin(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->vertex_buffers().end(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->vertex_buffers().write_position(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_position_3d", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->vertex_buffers().write_position_3d(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    auto bi_vcol = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->vertex_buffers().write_color(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    };
    vm.register_builtin("vertex_colour", bi_vcol);
    vm.register_builtin("vertex_color", bi_vcol);
    vm.register_builtin("vertex_argb", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u)
            r->vertex_buffers().write_argb(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_rgba", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u)
            r->vertex_buffers().write_rgba(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_texcoord", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->vertex_buffers().write_texcoord(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_normal", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->vertex_buffers().write_normal(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_float1", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u)
            r->vertex_buffers().write_float1(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_float2", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->vertex_buffers().write_float2(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_float3", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->vertex_buffers().write_float3(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_float4", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->vertex_buffers().write_float4(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_ubyte4", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->vertex_buffers().write_ubyte4(a[0].as_int32(),
                static_cast<std::uint8_t>(a[1].as_int32() & 0xFF),
                static_cast<std::uint8_t>(a[2].as_int32() & 0xFF),
                static_cast<std::uint8_t>(a[3].as_int32() & 0xFF),
                static_cast<std::uint8_t>(a[4].as_int32() & 0xFF));
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_freeze", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        r->vertex_buffers().freeze(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("vertex_submit", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u) {
            r->renderer()->submit_vertex_buffer(r->vertex_buffers(), a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_submit_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u) {
            r->renderer()->submit_vertex_buffer(
                r->vertex_buffers(), a[0].as_int32(), a[1].as_int32(), a[2].as_int32(),
                a[3].as_int32(), a[4].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_get_number", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 1u ? static_cast<double>(r->vertex_buffers().get_number(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("vertex_get_buffer_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 1u ? static_cast<double>(r->vertex_buffers().get_buffer_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("vertex_update_buffer_from_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        const auto* raw = r->files().buffer_raw_bytes(a[2].as_int32());
        if (!raw) return RValue::make_undefined();
        const std::int64_t src_off = (n >= 4u) ? a[3].as_int64() : 0;
        const std::int64_t vert_num = (n >= 5u) ? a[4].as_int64() : -1;
        r->vertex_buffers().update_buffer_from_bytes(a[0].as_int32(), a[1].as_int64(), *raw, src_off, vert_num);
        return RValue::make_undefined();
    });
    vm.register_builtin("vertex_update_buffer_from_vertex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        const std::size_t src_off = (n >= 4u && a[3].as_int64() > 0) ? static_cast<std::size_t>(a[3].as_int64()) : 0u;
        const std::int64_t src_cnt = (n >= 5u) ? a[4].as_int64() : -1;
        r->vertex_buffers().update_buffer_from_vertex(
            a[0].as_int32(), static_cast<std::size_t>(std::max<std::int64_t>(0, a[1].as_int64())),
            a[2].as_int32(), src_off, src_cnt);
        return RValue::make_undefined();
    });

    // =======================================================================
    // 3. Cameras, View Ports & Room Configuration (camera_*, view_*, room_*)
    // =======================================================================
    vm.register_builtin("camera_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->cameras().create()) : -1.0);
    });
    vm.register_builtin("camera_create_view", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->cameras().create_view(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            n >= 5u ? a[4].as_real() : 0.0,
            n >= 6u ? a[5].as_int32() : -1,
            n >= 7u ? a[6].as_real() : -1.0,
            n >= 8u ? a[7].as_real() : -1.0,
            n >= 9u ? a[8].as_real() : 0.0,
            n >= 10u ? a[9].as_real() : 0.0,
            false)));
    });
    vm.register_builtin("camera_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->cameras().destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_apply", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const std::int32_t cid = a[0].as_int32();
        const Camera* c = r->cameras().get(cid);
        if (!c) return RValue::make_undefined();
        r->cameras().set_active_camera(cid);
        if (r->renderer()) {
            r->renderer()->apply_camera_matrices(c->view_mat, c->proj_mat);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_copy_transforms", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->cameras().copy_transforms(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_get_active", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->cameras().active_camera()) : -1.0);
    });
    vm.register_builtin("camera_get_default", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->cameras().default_camera()) : -1.0);
    });
    vm.register_builtin("camera_set_default", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->cameras().set_default_camera(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_view_mat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->cameras().set_view_mat(a[0].as_int32(), rvalue_to_mat4(a[1]));
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_proj_mat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->cameras().set_proj_mat(a[0].as_int32(), rvalue_to_mat4(a[1]));
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_get_view_mat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return mat4_to_rvalue(v, r && n >= 1u ? r->cameras().get_view_mat(a[0].as_int32()) : Mat4::identity());
    });
    vm.register_builtin("camera_get_proj_mat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u || !r->cameras().exists(a[0].as_int32())) return mat4_to_rvalue(v, Mat4::identity());
        const Mat4 proj = r->cameras().get_proj_mat(a[0].as_int32());
        const bool display = r->renderer() && r->renderer()->surface_get_target() < 0;
        return mat4_to_rvalue(v, display ? proj.flipped_clip_y() : proj);
    });
    vm.register_builtin("camera_set_view_pos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            r->cameras().set_view_pos(a[0].as_int32(), a[1].as_real(), a[2].as_real());
            sync_cam_view(r, a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_view_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            r->cameras().set_view_size(a[0].as_int32(), a[1].as_real(), a[2].as_real());
            sync_cam_view(r, a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_view_angle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->cameras().set_view_angle(a[0].as_int32(), a[1].as_real());
            sync_cam_view(r, a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_view_border", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            r->cameras().set_view_border(a[0].as_int32(), a[1].as_real(), a[2].as_real());
            sync_cam_view(r, a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_view_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            r->cameras().set_view_speed(a[0].as_int32(), a[1].as_real(), a[2].as_real());
            sync_cam_view(r, a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_view_target", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->cameras().set_view_target(a[0].as_int32(), a[1].as_int32());
            sync_cam_view(r, a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_begin_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->cameras().set_begin_script(a[0].as_int32(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_end_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->cameras().set_end_script(a[0].as_int32(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_update_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->cameras().set_update_script(a[0].as_int32(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_get_view_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->view_x : 0.0);
    });
    vm.register_builtin("camera_get_view_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->view_y : 0.0);
    });
    vm.register_builtin("camera_get_view_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->view_w : 0.0);
    });
    vm.register_builtin("camera_get_view_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->view_h : 0.0);
    });
    vm.register_builtin("camera_get_view_angle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->view_angle : 0.0);
    });
    vm.register_builtin("camera_get_view_border_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->border_x : 0.0);
    });
    vm.register_builtin("camera_get_view_border_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->border_y : 0.0);
    });
    vm.register_builtin("camera_get_view_speed_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->speed_x : 0.0);
    });
    vm.register_builtin("camera_get_view_speed_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? c->speed_y : 0.0);
    });
    vm.register_builtin("camera_get_view_target", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return RValue::make_real(c ? static_cast<double>(c->target_instance) : -1.0);
    });
    vm.register_builtin("camera_get_begin_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return c ? c->begin_script : RValue::make_real(-1.0);
    });
    vm.register_builtin("camera_get_end_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return c ? c->end_script : RValue::make_real(-1.0);
    });
    vm.register_builtin("camera_get_update_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const Camera* c = (r && n >= 1u) ? r->cameras().get(a[0].as_int32()) : nullptr;
        return c ? c->update_script : RValue::make_real(-1.0);
    });

    // view_get_* / view_set_*
    vm.register_builtin("view_get_camera", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 1u ? static_cast<double>(r->cameras().view_camera(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("view_set_camera", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const int vi = a[0].as_int32();
            r->cameras().set_view_camera(vi, a[1].as_int32());
            if (vi >= 0 && vi < 8) r->cameras().sync_camera_to_view(vi, r->view(static_cast<std::size_t>(vi)));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("view_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).visible);
    });
    vm.register_builtin("view_set_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).visible = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("view_get_xport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r && n >= 1u ? r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_x : 0.0);
    });
    vm.register_builtin("view_get_yport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r && n >= 1u ? r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_y : 0.0);
    });
    vm.register_builtin("view_get_wport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r && n >= 1u ? r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_w : 0.0);
    });
    vm.register_builtin("view_get_hport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r && n >= 1u ? r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_h : 0.0);
    });
    vm.register_builtin("view_set_xport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_x = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("view_set_yport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_y = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("view_set_wport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_w = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("view_set_hport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).port_h = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("view_get_surface_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r && n >= 1u ? static_cast<double>(r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).surface_id) : -1.0);
    });
    vm.register_builtin("view_set_surface_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->view(static_cast<std::size_t>(a[0].as_int32() & 7)).surface_id = a[1].as_int32();
        return RValue::make_undefined();
    });

    // room_get/set_camera, room_get/set_viewport, room_set_width/height/persistent
    vm.register_builtin("room_get_camera", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->cameras().room_get_camera(a[0].as_int32(), a[1].as_int32(), v.current_room())));
    });
    vm.register_builtin("room_set_camera", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            const std::int32_t rid = a[0].as_int32();
            const int vi = a[1].as_int32();
            const std::int32_t cid = a[2].as_int32();
            r->cameras().room_set_camera(rid, vi, cid);
            if (rid == v.current_room()) {
                r->cameras().set_view_camera(vi, cid);
                if (vi >= 0 && vi < 8) r->cameras().sync_camera_to_view(vi, r->view(static_cast<std::size_t>(vi)));
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("room_set_viewport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 7u) {
            r->room_set_viewport(a[0].as_int32(), a[1].as_int32(), a[2].as_bool(),
                                 a[3].as_real(), a[4].as_real(), a[5].as_real(), a[6].as_real());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("room_get_viewport", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(5u, v.current_array_owner());
        bool vis = false; double x = 0, y = 0, w = 0, h = 0;
        if (r && n >= 2u) r->room_get_viewport(a[0].as_int32(), a[1].as_int32(), vis, x, y, w, h);
        arr->elements[0] = RValue::make_bool(vis);
        arr->elements[1] = RValue::make_real(x);
        arr->elements[2] = RValue::make_real(y);
        arr->elements[3] = RValue::make_real(w);
        arr->elements[4] = RValue::make_real(h);
        return RValue::make_array(arr);
    });
    vm.register_builtin("room_set_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t rid = a[0].as_int32();
            const double cur_h = (rid == v.current_room()) ? v.room_height()
                : (rid >= 0 && static_cast<std::size_t>(rid) < r->game_data().rooms.size()
                    ? static_cast<double>(r->game_data().rooms[static_cast<std::size_t>(rid)].height) : 480.0);
            r->room_set_dimensions(rid, a[1].as_real(), cur_h);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("room_set_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t rid = a[0].as_int32();
            const double cur_w = (rid == v.current_room()) ? v.room_width()
                : (rid >= 0 && static_cast<std::size_t>(rid) < r->game_data().rooms.size()
                    ? static_cast<double>(r->game_data().rooms[static_cast<std::size_t>(rid)].width) : 640.0);
            r->room_set_dimensions(rid, cur_w, a[1].as_real());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("room_set_persistent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->room_set_persistent_flag(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });

    // =======================================================================
    // 4. GMS2 Room Layers, Elements, Tilemaps & Tile Bitmasks
    // =======================================================================
    vm.register_builtin("instance_create_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u) return RValue::make_real(-4.0);
        auto* r = rt(v);
        if (r && &r->target_layers() != &r->layers()) return RValue::make_real(-4.0);
        InstanceObject* inst = v.create_instance(
            a[0].as_real(), a[1].as_real(), a[3].as_int32(),
            -1, true, -1, -1, true, a[2].as_real(), -1, n >= 5u ? &a[4] : nullptr);
        if (!inst) return RValue::make_real(-4.0);
        return RValue::make_ref(AssetRefType::Instance, inst->instance_id);
    });
    vm.register_builtin("instance_create_layer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-4.0);
        if (&r->target_layers() != &r->layers()) return RValue::make_real(-4.0);
        const auto lid = r->layers().resolve_layer_arg(a[2]);
        const auto* layer = r->layers().get_layer(lid);
        if (!layer) {
            v.throw_runtime_error("Trying to create an instance on a non-existent layer");
            return RValue::make_real(-4.0);
        }
        InstanceObject* inst = v.create_instance(
            a[0].as_real(), a[1].as_real(), a[3].as_int32(),
            -1, true, -1, -1, true, layer->depth, lid, n >= 5u ? &a[4] : nullptr);
        if (!inst) return RValue::make_real(-4.0);
        return RValue::make_ref(AssetRefType::Instance, inst->instance_id);
    });

    vm.register_builtin("layer_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        const std::string name = (n >= 2u) ? a[1].to_gml_string() : std::string{};
        return RValue::make_real(static_cast<double>(r->target_layers().layer_create(a[0].as_real(), name)));
    });
    vm.register_builtin("layer_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            if (lid >= 0) {
                r->destroy_layer_contents(r->target_layers(), lid, true);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_destroy_instances", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            r->destroy_layer_contents(r->target_layers(), lid, false);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->target_layers().resolve_layer_arg(a[0]) >= 0);
    });
    vm.register_builtin("layer_get_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->target_layers().resolve_layer_arg(a[0])));
    });
    vm.register_builtin("layer_get_id_at_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (r && n >= 1u) {
            const double d = a[0].as_real();
            for (std::int32_t lid : r->target_layers().layer_get_all()) {
                if (const RuntimeLayer* rl = r->target_layers().get_layer(lid); rl && rl->depth == d) {
                    arr->elements.push_back(RValue::make_real(static_cast<double>(lid)));
                }
            }
        }
        if (arr->elements.empty()) arr->elements.push_back(RValue::make_real(-1.0));
        return RValue::make_array(arr);
    });
    vm.register_builtin("layer_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_string("");
        const RuntimeLayer* rl = r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0]));
        return RValue::make_string(rl ? rl->name : "");
    });
    vm.register_builtin("layer_get_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (r) {
            for (std::int32_t lid : r->target_layers().layer_get_all()) {
                arr->elements.push_back(RValue::make_real(static_cast<double>(lid)));
            }
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("layer_get_all_elements", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (r && n >= 1u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            for (std::int32_t eid : r->target_layers().layer_get_all_elements(lid)) {
                arr->elements.push_back(RValue::make_real(static_cast<double>(eid)));
            }
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("layer_get_element_layer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 1u ? static_cast<double>(r->target_layers().element_get_layer(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("layer_get_element_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 1u ? static_cast<double>(static_cast<std::int32_t>(r->target_layers().element_get_type(a[0].as_int32()))) : 0.0);
    });
    vm.register_builtin("layer_element_move", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            auto& manager = r->target_layers();
            const auto eid = a[0].as_int32();
            const auto lid = manager.resolve_layer_arg(a[1]);
            if (manager.element_move(eid, lid) && &manager == &r->layers()) {
                const auto* el = manager.get_element(eid);
                if (el->type == LayerElementType::Instance) {
                    if (auto* inst = v.find_instance_by_id(el->instance_id)) {
                        inst->layer_id = lid;
                        v.set_instance_depth(inst, manager.get_layer(lid)->depth);
                    }
                }
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_has_instance", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 2u && r->target_layers().layer_has_instance(r->target_layers().resolve_layer_arg(a[0]), a[1].as_int32()));
    });
    vm.register_builtin("layer_add_instance", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            const std::int32_t iid = a[1].as_int32();
            if (lid >= 0) {
                r->target_layers().add_instance_to_layer(lid, iid);
                if (auto* inst = v.find_instance_by_id(iid); &r->target_layers() == &r->layers() && inst) {
                    inst->layer_id = lid;
                    if (const RuntimeLayer* rl = r->target_layers().get_layer(lid)) v.set_instance_depth(inst, rl->depth);
                }
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_instance_get_instance", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayerElement* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return (el && el->type == LayerElementType::Instance)
            ? RValue::make_ref(AssetRefType::Instance, el->instance_id) : RValue::make_real(-4.0);
    });
    vm.register_builtin("layer_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(lid)) {
                rl->depth = a[1].as_real();
                if (&r->target_layers() != &r->layers()) return RValue::make_undefined();
                for (std::int32_t eid : rl->element_ids) {
                    if (const RuntimeLayerElement* el = r->target_layers().get_element(eid); el && el->type == LayerElementType::Instance) {
                        if (InstanceObject* inst = v.find_instance_by_id(el->instance_id)) {
                            v.set_instance_depth(inst, rl->depth);
                        }
                    }
                }
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return RValue::make_real(rl ? rl->depth : -1.0);
    });
    vm.register_builtin("layer_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->x = a[1].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->y = a[1].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return RValue::make_real(rl ? rl->x : 0.0);
    });
    vm.register_builtin("layer_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return RValue::make_real(rl ? rl->y : 0.0);
    });
    vm.register_builtin("layer_hspeed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->hspeed = a[1].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_vspeed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->vspeed = a[1].as_real();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_hspeed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return RValue::make_real(rl ? rl->hspeed : 0.0);
    });
    vm.register_builtin("layer_get_vspeed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return RValue::make_real(rl ? rl->vspeed : 0.0);
    });
    vm.register_builtin("layer_set_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->visible = a[1].as_bool();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return RValue::make_bool(rl ? rl->visible : false);
    });
    vm.register_builtin("layer_shader", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->shader_id = a[1].as_int32();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_shader", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return RValue::make_real(rl ? static_cast<double>(rl->shader_id) : -1.0);
    });
    vm.register_builtin("layer_script_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->begin_script = a[1];
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_script_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (RuntimeLayer* rl = r->target_layers().get_layer_mut(r->target_layers().resolve_layer_arg(a[0]))) rl->end_script = a[1];
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_script_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return rl ? rl->begin_script : RValue::make_real(-1.0);
    });
    vm.register_builtin("layer_get_script_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimeLayer* rl = (r && n >= 1u) ? r->target_layers().get_layer(r->target_layers().resolve_layer_arg(a[0])) : nullptr;
        return rl ? rl->end_script : RValue::make_real(-1.0);
    });
    vm.register_builtin("layer_force_draw_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->layers().set_force_draw_depth(a[0].as_bool(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_is_draw_depth_forced", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->layers().is_draw_depth_forced());
    });
    vm.register_builtin("layer_get_forced_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->layers().forced_depth() : 0.0);
    });
    vm.register_builtin("layer_set_target_room", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->set_layer_target_room(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_target_room", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->layer_target_room()) : -1.0);
    });
    vm.register_builtin("layer_reset_target_room", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->set_layer_target_room(-1);
        return RValue::make_undefined();
    });

    // layer_background_*
    vm.register_builtin("layer_background_get_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->target_layers().find_first_element_of_type(r->target_layers().resolve_layer_arg(a[0]), LayerElementType::Background)));
    });
    vm.register_builtin("layer_background_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->target_layers().create_background_element(r->target_layers().resolve_layer_arg(a[0]), a[1].as_int32())));
    });
    vm.register_builtin("layer_background_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->target_layers().element_destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const RuntimeLayerElement* el = r->target_layers().get_element(a[1].as_int32());
        return RValue::make_bool(el && el->type == LayerElementType::Background &&
                                 el->layer_id == r->target_layers().resolve_layer_arg(a[0]));
    });
    auto bi_lbg_spr = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_sprite = a[1].as_int32();
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("layer_background_change", bi_lbg_spr);
    vm.register_builtin("layer_background_sprite", bi_lbg_spr);
    vm.register_builtin("layer_background_get_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->bg_sprite) : -1.0);
    });
    vm.register_builtin("layer_background_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_visible = a[1].as_bool(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_bool(el ? el->bg_visible : false);
    });
    vm.register_builtin("layer_background_htiled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_htiled = a[1].as_bool(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_htiled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_bool(el ? el->bg_htiled : false);
    });
    vm.register_builtin("layer_background_vtiled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_vtiled = a[1].as_bool(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_vtiled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_bool(el ? el->bg_vtiled : false);
    });
    vm.register_builtin("layer_background_stretch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_stretch = a[1].as_bool(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_stretch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_bool(el ? el->bg_stretch : false);
    });
    vm.register_builtin("layer_background_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_blend = static_cast<std::uint32_t>(a[1].as_int64()) & 0xFFFFFFu; }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->bg_blend) : 0xFFFFFF);
    });
    vm.register_builtin("layer_background_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_alpha = static_cast<float>(a[1].as_real()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->bg_alpha) : 1.0);
    });
    vm.register_builtin("layer_background_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_xscale = static_cast<float>(a[1].as_real()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_yscale = static_cast<float>(a[1].as_real()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->bg_xscale) : 1.0);
    });
    vm.register_builtin("layer_background_get_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->bg_yscale) : 1.0);
    });
    vm.register_builtin("layer_background_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_index = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->bg_index : 0.0);
    });
    vm.register_builtin("layer_background_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->bg_speed = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_background_get_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->bg_speed : 0.0);
    });

    // layer_sprite_*
    vm.register_builtin("layer_sprite_get_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->target_layers().find_element_by_name(r->target_layers().resolve_layer_arg(a[0]), a[1].to_gml_string())));
    });
    vm.register_builtin("layer_sprite_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->target_layers().create_sprite_element(r->target_layers().resolve_layer_arg(a[0]), a[1].as_real(), a[2].as_real(), a[3].as_int32())));
    });
    vm.register_builtin("layer_sprite_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->target_layers().element_destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const auto* el = r->target_layers().get_element(a[1].as_int32());
        return RValue::make_bool(el && el->type == LayerElementType::Sprite && el->layer_id == r->target_layers().resolve_layer_arg(a[0]));
    });
    vm.register_builtin("layer_sprite_change", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_index = a[1].as_int32(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->spr_index) : -1.0);
    });
    vm.register_builtin("layer_sprite_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_x = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_y = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->spr_x : 0.0);
    });
    vm.register_builtin("layer_sprite_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->spr_y : 0.0);
    });
    vm.register_builtin("layer_sprite_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_xscale = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_yscale = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->spr_xscale : 1.0);
    });
    vm.register_builtin("layer_sprite_get_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->spr_yscale : 1.0);
    });
    vm.register_builtin("layer_sprite_angle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_angle = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_angle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->spr_angle : 0.0);
    });
    vm.register_builtin("layer_sprite_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_blend = static_cast<std::uint32_t>(a[1].as_int64()) & 0xFFFFFFu; }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->spr_blend) : 0xFFFFFF);
    });
    vm.register_builtin("layer_sprite_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_alpha = static_cast<float>(a[1].as_real()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->spr_alpha) : 1.0);
    });
    vm.register_builtin("layer_sprite_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_frame = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->spr_frame : 0.0);
    });
    vm.register_builtin("layer_sprite_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->spr_speed = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sprite_get_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->spr_speed : 0.0);
    });

    // layer_tilemap_* & tilemap_*
    vm.register_builtin("layer_tilemap_get_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->target_layers().find_first_element_of_type(r->target_layers().resolve_layer_arg(a[0]), LayerElementType::Tilemap)));
    });
    vm.register_builtin("layer_tilemap_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 6u) return RValue::make_real(-1.0);
        const std::int32_t eid = r->target_layers().create_tilemap_element(
            r->target_layers().resolve_layer_arg(a[0]), a[3].as_int32(),
            static_cast<std::uint32_t>(std::max(0, a[4].as_int32())),
            static_cast<std::uint32_t>(std::max(0, a[5].as_int32())));
        if (auto* el = r->target_layers().get_element_mut(eid)) {
            el->tm_x = a[1].as_real();
            el->tm_y = a[2].as_real();
        }
        return RValue::make_real(static_cast<double>(eid));
    });
    vm.register_builtin("layer_tilemap_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->target_layers().element_destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tilemap_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const auto* el = r->target_layers().get_element(a[1].as_int32());
        return RValue::make_bool(el && el->type == LayerElementType::Tilemap && el->layer_id == r->target_layers().resolve_layer_arg(a[0]));
    });
    vm.register_builtin("tilemap_tileset", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tm_tileset = a[1].as_int32(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("tilemap_get_tileset", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tm_tileset) : -1.0);
    });
    vm.register_builtin("tilemap_get_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tm_width) : 0.0);
    });
    vm.register_builtin("tilemap_get_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tm_height) : 0.0);
    });
    vm.register_builtin("tilemap_get_tile_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        if (el && el->tm_tileset >= 0 && static_cast<std::size_t>(el->tm_tileset) < r->game_data().backgrounds.size()) {
            return RValue::make_real(static_cast<double>(r->game_data().backgrounds[static_cast<std::size_t>(el->tm_tileset)].tile_width));
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("tilemap_get_tile_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        if (el && el->tm_tileset >= 0 && static_cast<std::size_t>(el->tm_tileset) < r->game_data().backgrounds.size()) {
            return RValue::make_real(static_cast<double>(r->game_data().backgrounds[static_cast<std::size_t>(el->tm_tileset)].tile_height));
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("tilemap_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tm_x = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("tilemap_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tm_y = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("tilemap_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->tm_x : 0.0);
    });
    vm.register_builtin("tilemap_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->tm_y : 0.0);
    });
    vm.register_builtin("tilemap_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 3u ? static_cast<double>(r->target_layers().tilemap_get(a[0].as_int32(), a[1].as_int32(), a[2].as_int32())) : 0.0);
    });
    vm.register_builtin("tilemap_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 4u && r->target_layers().tilemap_set(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()), a[2].as_int32(), a[3].as_int32()));
    });
    vm.register_builtin("tilemap_get_at_pixel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 3u ? static_cast<double>(r->target_layers().tilemap_get_at_pixel(r->game_data(), a[0].as_int32(), a[1].as_real(), a[2].as_real())) : 0.0);
    });
    vm.register_builtin("tilemap_set_at_pixel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 4u && r->target_layers().tilemap_set_at_pixel(r->game_data(), a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()), a[2].as_real(), a[3].as_real()));
    });
    vm.register_builtin("tilemap_get_cell_x_at_pixel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 3u ? static_cast<double>(r->target_layers().tilemap_get_cell_x_at_pixel(r->game_data(), a[0].as_int32(), a[1].as_real())) : -1.0);
    });
    vm.register_builtin("tilemap_get_cell_y_at_pixel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 3u ? static_cast<double>(r->target_layers().tilemap_get_cell_y_at_pixel(r->game_data(), a[0].as_int32(), a[2].as_real())) : -1.0);
    });
    vm.register_builtin("tilemap_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->target_layers().tilemap_clear(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("tilemap_get_frame", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->tm_frame : 0.0);
    });
    vm.register_builtin("tilemap_get_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tm_mask) : static_cast<double>(0xFFFFFFFFu));
    });
    vm.register_builtin("tilemap_set_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tm_mask = static_cast<std::uint32_t>(a[1].as_int64()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("tilemap_get_global_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->layers().tilemap_global_mask()) : static_cast<double>(0xFFFFFFFFu));
    });
    vm.register_builtin("tilemap_set_global_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->layers().set_tilemap_global_mask(static_cast<std::uint32_t>(a[0].as_int64()));
        return RValue::make_undefined();
    });

    // layer_tile_* (Asset layer individual tiles)
    vm.register_builtin("layer_tile_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->target_layers().create_tile_element(
            r->target_layers().resolve_layer_arg(a[0]), a[3].as_int32(),
            a[1].as_real(), a[2].as_real(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32())));
    });
    vm.register_builtin("layer_tile_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->target_layers().element_destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const auto* el = r->target_layers().get_element(a[1].as_int32());
        return RValue::make_bool(el && el->type == LayerElementType::Tile && el->layer_id == r->target_layers().resolve_layer_arg(a[0]));
    });
    vm.register_builtin("layer_tile_change", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_bg = a[1].as_int32(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_get_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tile_bg) : -1.0);
    });
    vm.register_builtin("layer_tile_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_x = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_y = a[1].as_real(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->tile_x : 0.0);
    });
    vm.register_builtin("layer_tile_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? el->tile_y : 0.0);
    });
    vm.register_builtin("layer_tile_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) {
                el->tile_src_x = a[1].as_int32(); el->tile_src_y = a[2].as_int32();
                el->tile_w = a[3].as_int32(); el->tile_h = a[4].as_int32();
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_get_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        if (el) {
            arr->elements[0] = RValue::make_real(el->tile_src_x);
            arr->elements[1] = RValue::make_real(el->tile_src_y);
            arr->elements[2] = RValue::make_real(el->tile_w);
            arr->elements[3] = RValue::make_real(el->tile_h);
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("layer_tile_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_xscale = static_cast<float>(a[1].as_real()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_yscale = static_cast<float>(a[1].as_real()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_get_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tile_xscale) : 1.0);
    });
    vm.register_builtin("layer_tile_get_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tile_yscale) : 1.0);
    });
    vm.register_builtin("layer_tile_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_blend = static_cast<std::uint32_t>(a[1].as_int64()) & 0xFFFFFFu; }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_get_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tile_blend) : 0xFFFFFF);
    });
    vm.register_builtin("layer_tile_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_alpha = static_cast<float>(a[1].as_real()); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_get_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->tile_alpha) : 1.0);
    });
    vm.register_builtin("layer_tile_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) { if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->tile_visible = a[1].as_bool(); }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_tile_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_bool(el ? el->tile_visible : false);
    });

    // GMS2 bitmask tile data helpers
    vm.register_builtin("tile_get_empty", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n < 1u || (static_cast<std::uint32_t>(a[0].as_int64()) & kTileIndexMask) == 0u);
    });
    vm.register_builtin("tile_get_index", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(static_cast<std::uint32_t>(a[0].as_int64()) & kTileIndexMask) : 0.0);
    });
    vm.register_builtin("tile_get_flip", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && (static_cast<std::uint32_t>(a[0].as_int64()) & kTileFlipMask) != 0u);
    });
    vm.register_builtin("tile_get_mirror", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && (static_cast<std::uint32_t>(a[0].as_int64()) & kTileMirrorMask) != 0u);
    });
    vm.register_builtin("tile_get_rotate", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && (static_cast<std::uint32_t>(a[0].as_int64()) & kTileRotateMask) != 0u);
    });
    vm.register_builtin("tile_set_empty", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const std::uint32_t td = static_cast<std::uint32_t>(a[0].as_int64()) & ~kTileIndexMask;
        return RValue::make_real(static_cast<double>(td));
    });
    vm.register_builtin("tile_set_index", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const std::uint32_t td = (static_cast<std::uint32_t>(a[0].as_int64()) & ~kTileIndexMask) |
                                 (static_cast<std::uint32_t>(a[1].as_int64()) & kTileIndexMask);
        return RValue::make_real(static_cast<double>(td));
    });
    vm.register_builtin("tile_set_flip", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        std::uint32_t td = static_cast<std::uint32_t>(a[0].as_int64());
        if (a[1].as_bool()) td |= kTileFlipMask; else td &= ~kTileFlipMask;
        return RValue::make_real(static_cast<double>(td));
    });
    vm.register_builtin("tile_set_mirror", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        std::uint32_t td = static_cast<std::uint32_t>(a[0].as_int64());
        if (a[1].as_bool()) td |= kTileMirrorMask; else td &= ~kTileMirrorMask;
        return RValue::make_real(static_cast<double>(td));
    });
    vm.register_builtin("tile_set_rotate", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        std::uint32_t td = static_cast<std::uint32_t>(a[0].as_int64());
        if (a[1].as_bool()) td |= kTileRotateMask; else td &= ~kTileRotateMask;
        return RValue::make_real(static_cast<double>(td));
    });

    vm.register_builtin("draw_tile", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u) {
            r->target_layers().draw_single_tile(r->game_data(), *r->renderer(), a[0].as_int32(),
                                         static_cast<std::uint32_t>(a[1].as_int64()),
                                         a[3].as_real(), a[4].as_real(), a[2].as_real());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_tilemap", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 3u) {
            if (const auto* el = r->target_layers().get_element(a[0].as_int32()); el && el->type == LayerElementType::Tilemap) {
                r->target_layers().render_tilemap_element(*el, r->game_data(), *r->renderer(),
                    a[1].as_real(), a[2].as_real(),
                    -100000.0f, -100000.0f, 200000.0f, 200000.0f);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("tileset_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_string("");
        const auto* rb = r->assets().get_background(a[0].as_int32());
        return RValue::make_string(rb ? rb->asset.name : "");
    });
    vm.register_builtin("tileset_get_texture", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && r->renderer() && n >= 1u ? static_cast<double>(r->renderer()->get_background_texture(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("tileset_get_uvs", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(8u, v.current_array_owner());
        std::array<float, 8> uvs{0, 0, 1, 1, 0, 0, 1, 1};
        if (r && n >= 1u) {
            if (const auto* rb = r->assets().get_background(a[0].as_int32()); rb) {
                uvs = r->game_data().tpag_uvs(rb->asset.tpag_index);
            }
        }
        for (std::size_t i = 0; i < 8u; ++i) arr->elements[i] = RValue::make_real(uvs[i]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("tileset_get_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const auto* rb = r->assets().get_background(a[0].as_int32());
        if (!rb) return RValue::make_undefined();
        StructObject* st = v.heap().alloc_struct();
        st->set_var("width", RValue::make_real(rb->width));
        st->set_var("height", RValue::make_real(rb->height));
        st->set_var("tile_width", RValue::make_real(rb->asset.tile_width));
        st->set_var("tile_height", RValue::make_real(rb->asset.tile_height));
        st->set_var("tile_horizontal_border", RValue::make_real(rb->asset.border_x));
        st->set_var("tile_vertical_border", RValue::make_real(rb->asset.border_y));
        st->set_var("tile_horizontal_sep", RValue::make_real(rb->asset.tile_hsep));
        st->set_var("tile_vertical_sep", RValue::make_real(rb->asset.tile_vsep));
        st->set_var("tile_columns", RValue::make_real(rb->asset.tile_columns));
        st->set_var("tile_count", RValue::make_real(rb->asset.tile_count));
        st->set_var("sprite_index", RValue::make_real(rb->asset.sprite_index));
        st->set_var("texture", RValue::make_real(r->renderer() ? r->renderer()->get_background_texture(a[0].as_int32()) : 0));
        return RValue::make_object(st);
    });

    // Particle systems on layers
    vm.register_builtin("part_system_create_layer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
        if (lid < 0) return RValue::make_real(-1.0);
        std::int32_t sys = -1;
        if (n >= 3u && a[2].is_numeric()) {
            const std::int32_t psys_id = a[2].as_int32();
            if (psys_id >= 0 && static_cast<std::size_t>(psys_id) < r->game_data().ps_systems.size()) {
                sys = r->particles().system_create_from_asset(r->game_data(), psys_id, r->rng());
            }
        }
        if (sys < 0) sys = r->particles().system_create();
        r->target_layers().attach_particle_system(lid, sys);
        if (auto* ps = r->particles().get_system(sys)) ps->managed_by_layer = true;
        return RValue::make_real(static_cast<double>(sys));
    });
    vm.register_builtin("part_system_layer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t sys = a[0].as_int32();
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[1]);
            if (lid >= 0) {
                if (&r->target_layers() != &r->layers()) r->layers().detach_particle_system(sys);
                r->target_layers().attach_particle_system(lid, sys);
                if (auto* ps = r->particles().get_system(sys)) ps->managed_by_layer = true;
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_system_get_layer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 1u ? static_cast<double>(r->target_layers().get_particle_system_layer(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("part_emitter_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().emitter_stream(a[0].as_int32(), a[1].as_int32(), -1, 0);
        return RValue::make_undefined();
    });

    // =======================================================================
    // 5. Nine-Slice, Sprite Info / UVs / Speed, Font Info / UVs / SDF
    // =======================================================================
    vm.register_builtin("sprite_nineslice_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        SpriteNineSlice ns{};
        return make_nineslice_struct(v, ns);
    });
    vm.register_builtin("sprite_get_nineslice", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const SpriteAsset* spr = r->assets().get_sprite_asset(a[0].as_int32());
        if (!spr) return RValue::make_undefined();
        SpriteNineSlice ns = spr->nine_slice.value_or(SpriteNineSlice{});
        return make_nineslice_struct(v, ns);
    });
    vm.register_builtin("sprite_set_nineslice", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->assets().sprite_set_nineslice(a[0].as_int32(), parse_nineslice_struct(a[1]));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_get_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const SpriteAsset* spr = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
        return RValue::make_real(spr ? static_cast<double>(spr->playback_speed) : 0.0);
    });
    vm.register_builtin("sprite_get_speed_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const SpriteAsset* spr = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
        return RValue::make_real(spr ? static_cast<double>(spr->playback_speed_type) : 0.0);
    });
    vm.register_builtin("sprite_set_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            r->assets().sprite_set_speed(a[0].as_int32(), static_cast<float>(a[1].as_real()),
                                         static_cast<std::uint32_t>(std::max(0, a[2].as_int32())));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_get_bbox_mode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const SpriteAsset* spr = (r && n >= 1u) ? r->assets().get_sprite_asset(a[0].as_int32()) : nullptr;
        return RValue::make_real(spr ? static_cast<double>(spr->bbox_mode) : 0.0);
    });
    vm.register_builtin("sprite_set_bbox_mode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->assets().sprite_set_bbox_mode(a[0].as_int32(), static_cast<std::uint32_t>(std::max(0, a[1].as_int32())));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_get_uvs", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(8u, v.current_array_owner());
        std::array<float, 8> uvs{0, 0, 1, 1, 0, 0, 1, 1};
        if (r && n >= 2u) {
            if (const SpriteAsset* spr = r->assets().get_sprite_asset(a[0].as_int32()); spr && !spr->frame_tpag_indices.empty()) {
                const std::int32_t cnt = static_cast<std::int32_t>(spr->frame_tpag_indices.size());
                std::int32_t f = a[1].as_int32() % cnt;
                if (f < 0) f += cnt;
                const std::int32_t tpag = spr->frame_tpag_indices[static_cast<std::size_t>(f)];
                uvs = r->game_data().tpag_uvs(tpag);
            }
        }
        for (std::size_t i = 0; i < 8u; ++i) arr->elements[i] = RValue::make_real(uvs[i]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("sprite_get_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const std::int32_t sid = a[0].as_int32();
        const SpriteAsset* spr = r->assets().get_sprite_asset(sid);
        if (!spr) return RValue::make_undefined();
        StructObject* st = v.heap().alloc_struct();
        st->set_var("width", RValue::make_real(spr->width));
        st->set_var("height", RValue::make_real(spr->height));
        st->set_var("xoffset", RValue::make_real(spr->origin_x));
        st->set_var("yoffset", RValue::make_real(spr->origin_y));
        st->set_var("transparent", RValue::make_bool(spr->transparent));
        st->set_var("smooth", RValue::make_bool(spr->smooth));
        st->set_var("preload", RValue::make_bool(spr->preload));
        st->set_var("type", RValue::make_real(spr->sprite_type));
        st->set_var("bbox_left", RValue::make_real(spr->bbox_left));
        st->set_var("bbox_right", RValue::make_real(spr->bbox_right));
        st->set_var("bbox_top", RValue::make_real(spr->bbox_top));
        st->set_var("bbox_bottom", RValue::make_real(spr->bbox_bottom));
        st->set_var("name", RValue::make_string(spr->name));
        st->set_var("num_subimages", RValue::make_real(static_cast<double>(spr->frame_tpag_indices.size())));
        st->set_var("frame_speed", RValue::make_real(spr->playback_speed));
        st->set_var("frame_type", RValue::make_real(spr->playback_speed_type));
        st->set_var("use_mask", RValue::make_bool(spr->sep_masks == 1u));
        st->set_var("num_masks", RValue::make_real(spr->mask_count));
        if (spr->nine_slice.has_value()) {
            st->set_var("nineslice", make_nineslice_struct(v, *spr->nine_slice));
        }

        RefArray* frames = v.heap().alloc_array(spr->frame_tpag_indices.size(), v.current_array_owner());
        for (std::size_t i = 0; i < spr->frame_tpag_indices.size(); ++i) {
            StructObject* fi = v.heap().alloc_struct();
            const std::int32_t tpag = spr->frame_tpag_indices[i];
            if (tpag >= 0 && static_cast<std::size_t>(tpag) < r->game_data().tpag_items.size()) {
                const TexturePageItem& tp = r->game_data().tpag_items[static_cast<std::size_t>(tpag)];
                fi->set_var("x", RValue::make_real(tp.src_x));
                fi->set_var("y", RValue::make_real(tp.src_y));
                fi->set_var("w", RValue::make_real(tp.src_w));
                fi->set_var("h", RValue::make_real(tp.src_h));
                fi->set_var("x_offset", RValue::make_real(tp.target_x));
                fi->set_var("y_offset", RValue::make_real(tp.target_y));
                fi->set_var("crop_width", RValue::make_real(tp.target_w));
                fi->set_var("crop_height", RValue::make_real(tp.target_h));
                fi->set_var("original_width", RValue::make_real(tp.bound_w));
                fi->set_var("original_height", RValue::make_real(tp.bound_h));
                fi->set_var("texture", RValue::make_real(tp.sheet_id));
            } else {
                fi->set_var("x", RValue::make_real(0));
                fi->set_var("y", RValue::make_real(0));
                fi->set_var("w", RValue::make_real(spr->width));
                fi->set_var("h", RValue::make_real(spr->height));
                fi->set_var("x_offset", RValue::make_real(0));
                fi->set_var("y_offset", RValue::make_real(0));
                fi->set_var("crop_width", RValue::make_real(spr->width));
                fi->set_var("crop_height", RValue::make_real(spr->height));
                fi->set_var("original_width", RValue::make_real(spr->width));
                fi->set_var("original_height", RValue::make_real(spr->height));
                fi->set_var("texture", RValue::make_real(-1));
            }
            frames->elements[i] = RValue::make_object(fi);
        }
        st->set_var("frames", RValue::make_array(frames));
        return RValue::make_object(st);
    });
    vm.register_builtin("sprite_prefetch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u) return RValue::make_real(-1.0);
        const SpriteAsset* spr = r->assets().get_sprite_asset(a[0].as_int32());
        if (!spr) return RValue::make_real(-1.0);
        for (std::int32_t tpag : spr->frame_tpag_indices) {
            if (tpag >= 0 && static_cast<std::size_t>(tpag) < r->game_data().tpag_items.size()) {
                r->renderer()->prefetch_texture_page(r->game_data().tpag_items[static_cast<std::size_t>(tpag)].sheet_id);
            }
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("sprite_prefetch_multi", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u || !a[0].is_array() || !a[0].v.arr) return RValue::make_real(-1.0);
        for (const RValue& elem : a[0].v.arr->elements) {
            if (const SpriteAsset* spr = r->assets().get_sprite_asset(elem.as_int32())) {
                for (std::int32_t tpag : spr->frame_tpag_indices) {
                    if (tpag >= 0 && static_cast<std::size_t>(tpag) < r->game_data().tpag_items.size()) {
                        r->renderer()->prefetch_texture_page(r->game_data().tpag_items[static_cast<std::size_t>(tpag)].sheet_id);
                    }
                }
            }
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("sprite_flush", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u) return RValue::make_real(-1.0);
        if (const SpriteAsset* spr = r->assets().get_sprite_asset(a[0].as_int32())) {
            for (std::int32_t tpag : spr->frame_tpag_indices) {
                if (tpag >= 0 && static_cast<std::size_t>(tpag) < r->game_data().tpag_items.size()) {
                    r->renderer()->flush_texture_page(r->game_data().tpag_items[static_cast<std::size_t>(tpag)].sheet_id);
                }
            }
            return RValue::make_real(0.0);
        }
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("sprite_flush_multi", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u || !a[0].is_array() || !a[0].v.arr) return RValue::make_real(-1.0);
        for (const RValue& elem : a[0].v.arr->elements) {
            if (const SpriteAsset* spr = r->assets().get_sprite_asset(elem.as_int32())) {
                for (std::int32_t tpag : spr->frame_tpag_indices) {
                    if (tpag >= 0 && static_cast<std::size_t>(tpag) < r->game_data().tpag_items.size()) {
                        r->renderer()->flush_texture_page(r->game_data().tpag_items[static_cast<std::size_t>(tpag)].sheet_id);
                    }
                }
            }
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("sprite_replace", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 7u) {
            r->assets().sprite_replace_from_file(a[0].as_int32(), r->vfs(), a[1].to_gml_string(),
                a[2].as_int32(), a[3].as_bool(), a[5].as_int32(), a[6].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_set_alpha_from_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->assets().sprite_set_alpha_from_sprite(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_save", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->assets().sprite_save_png(a[0].as_int32(), a[1].as_int32(), r->vfs(), a[2].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("sprite_save_strip", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->assets().sprite_save_strip_png(a[0].as_int32(), r->vfs(), a[1].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("background_get_uvs", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(8u, v.current_array_owner());
        std::array<float, 8> uvs{0, 0, 1, 1, 0, 0, 1, 1};
        if (r && n >= 1u) {
            if (const auto* rb = r->assets().get_background(a[0].as_int32())) {
                uvs = r->game_data().tpag_uvs(rb->asset.tpag_index);
            }
        }
        for (std::size_t i = 0; i < 8u; ++i) arr->elements[i] = RValue::make_real(uvs[i]);
        return RValue::make_array(arr);
    });

    // Font Info, UVs, SDF & Effects
    vm.register_builtin("font_get_uvs", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        std::array<float, 8> uvs{0, 0, 1, 1, 0, 0, 1, 1};
        if (r && n >= 1u) {
            if (const auto* rf = r->assets().get_font(a[0].as_int32())) {
                uvs = r->game_data().tpag_uvs(rf->asset.tpag_index);
            }
        }
        for (std::size_t i = 0; i < 4u; ++i) arr->elements[i] = RValue::make_real(uvs[i]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("font_get_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const RuntimeFont* rf = r->assets().get_font(a[0].as_int32());
        if (!rf) return RValue::make_undefined();
        StructObject* st = v.heap().alloc_struct();
        st->set_var("ascenderOffset", RValue::make_real(rf->asset.ascender_offset));
        st->set_var("ascender", RValue::make_real(rf->asset.ascender));
        st->set_var("sdfSpread", RValue::make_real(rf->sdf_spread));
        st->set_var("sdfEnabled", RValue::make_bool(rf->sdf_enabled));
        st->set_var("freetype", RValue::make_bool(false));
        st->set_var("size", RValue::make_real(rf->asset.em_size));
        st->set_var("spriteIndex", RValue::make_real(rf->is_sprite_font ? rf->sprite_index : -1));
        std::int32_t tex_page = -1;
        if (rf->asset.tpag_index >= 0 && static_cast<std::size_t>(rf->asset.tpag_index) < r->game_data().tpag_items.size()) {
            tex_page = static_cast<std::int32_t>(r->game_data().tpag_items[static_cast<std::size_t>(rf->asset.tpag_index)].sheet_id);
        }
        st->set_var("texture", RValue::make_real(tex_page));
        st->set_var("name", RValue::make_string(rf->asset.name));
        st->set_var("bold", RValue::make_bool(rf->asset.bold));
        st->set_var("italic", RValue::make_bool(rf->asset.italic));
        st->set_var("effectsEnabled", RValue::make_bool(rf->effects_enabled));
        st->set_var("effectParams", RValue::make_object(v.heap().alloc_struct()));

        StructObject* glyphs_st = v.heap().alloc_struct();
        if (rf->is_sprite_font) {
            for (const auto& [cp, sg] : rf->sprite_glyphs) {
                StructObject* ge = v.heap().alloc_struct();
                ge->set_var("char", RValue::make_real(sg.frame));
                glyphs_st->set_var(codepoint_to_utf8(cp), RValue::make_object(ge));
            }
        } else {
            for (const FontGlyph& g : rf->asset.glyphs) {
                StructObject* ge = v.heap().alloc_struct();
                ge->set_var("char", RValue::make_real(g.character));
                ge->set_var("x", RValue::make_real(g.x));
                ge->set_var("y", RValue::make_real(g.y));
                ge->set_var("w", RValue::make_real(g.w));
                ge->set_var("h", RValue::make_real(g.h));
                ge->set_var("shift", RValue::make_real(g.shift));
                ge->set_var("offset", RValue::make_real(g.offset));
                if (!g.kerning.empty()) {
                    RefArray* kern = v.heap().alloc_array(g.kerning.size() * 2u, v.current_array_owner());
                    for (std::size_t k = 0; k < g.kerning.size(); ++k) {
                        kern->elements[k * 2u + 0u] = RValue::make_real(g.kerning[k].other);
                        kern->elements[k * 2u + 1u] = RValue::make_real(g.kerning[k].amount);
                    }
                    ge->set_var("kerning", RValue::make_array(kern));
                }
                glyphs_st->set_var(codepoint_to_utf8(g.character), RValue::make_object(ge));
            }
        }
        st->set_var("glyphs", RValue::make_object(glyphs_st));
        return RValue::make_object(st);
    });
    vm.register_builtin("font_enable_sdf", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* rf = r->assets().get_font_mut(a[0].as_int32())) rf->sdf_enabled = a[1].as_bool();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("font_get_sdf_enabled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_bool(rf && rf->sdf_enabled);
    });
    vm.register_builtin("font_sdf_spread", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* rf = r->assets().get_font_mut(a[0].as_int32())) rf->sdf_spread = static_cast<std::uint32_t>(std::max(0, a[1].as_int32()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("font_get_sdf_spread", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_real(rf ? static_cast<double>(rf->sdf_spread) : 0.0);
    });
    vm.register_builtin("font_enable_effects", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* rf = r->assets().get_font_mut(a[0].as_int32())) rf->effects_enabled = a[1].as_bool();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("font_get_fontname", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* rf = (r && n >= 1u) ? r->assets().get_font(a[0].as_int32()) : nullptr;
        return RValue::make_string(rf ? rf->asset.display_name : "");
    });
    vm.register_builtin("font_set_cache_size", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("font_replace_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            r->assets().font_replace_sprite(a[0].as_int32(), a[1].as_int32(), static_cast<std::uint32_t>(a[2].as_int32()), a[3].as_bool(), a[4].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("font_replace_sprite_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            r->assets().font_replace_sprite_ext(a[0].as_int32(), a[1].as_int32(), a[2].to_gml_string(), a[3].as_bool(), a[4].as_int32());
        }
        return RValue::make_undefined();
    });

    // =======================================================================
    // 6. GPU State Stack, Extended GPU Getters/Setters & Matrix Stack
    // =======================================================================
    vm.register_builtin("gpu_set_stencil_enable", bi_set_stencil<&StencilState::enabled>);
    vm.register_builtin("gpu_get_stencil_enable", bi_get_stencil<&StencilState::enabled>);
    vm.register_builtin("gpu_set_stencil_func", bi_set_stencil<&StencilState::func>);
    vm.register_builtin("gpu_get_stencil_func", bi_get_stencil<&StencilState::func>);
    vm.register_builtin("gpu_set_stencil_ref", bi_set_stencil<&StencilState::ref>);
    vm.register_builtin("gpu_get_stencil_ref", bi_get_stencil<&StencilState::ref>);
    vm.register_builtin("gpu_set_stencil_read_mask", bi_set_stencil<&StencilState::read_mask>);
    vm.register_builtin("gpu_get_stencil_read_mask", bi_get_stencil<&StencilState::read_mask>);
    vm.register_builtin("gpu_set_stencil_write_mask", bi_set_stencil<&StencilState::write_mask>);
    vm.register_builtin("gpu_get_stencil_write_mask", bi_get_stencil<&StencilState::write_mask>);
    vm.register_builtin("gpu_set_stencil_fail", bi_set_stencil<&StencilState::fail>);
    vm.register_builtin("gpu_get_stencil_fail", bi_get_stencil<&StencilState::fail>);
    vm.register_builtin("gpu_set_stencil_depth_fail", bi_set_stencil<&StencilState::depth_fail>);
    vm.register_builtin("gpu_get_stencil_depth_fail", bi_get_stencil<&StencilState::depth_fail>);
    vm.register_builtin("gpu_set_stencil_pass", bi_set_stencil<&StencilState::pass>);
    vm.register_builtin("gpu_get_stencil_pass", bi_get_stencil<&StencilState::pass>);
    vm.register_builtin("draw_clear_stencil", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n != 1u) v.throw_runtime_error("draw_clear_stencil requires one argument");
        else if (auto* r = rt(v); r && r->renderer()) r->renderer()->clear_stencil(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("gpu_push_state", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->gpu_push_state();
        return RValue::make_undefined();
    });
    vm.register_builtin("gpu_pop_state", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->gpu_pop_state();
        return RValue::make_undefined();
    });
    vm.register_builtin("gpu_get_state", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        const std::int32_t mid = r->ds().map_create();
        const GpuStateSnapshot s = r->renderer() ? r->renderer()->gpu_get_state() : GpuStateSnapshot{};
        r->ds().map_set(mid, RValue::make_string("stencilenable"), RValue::make_real(s.stencil.enabled));
        r->ds().map_set(mid, RValue::make_string("stencilfunc"), RValue::make_real(s.stencil.func));
        r->ds().map_set(mid, RValue::make_string("stencilref"), RValue::make_real(s.stencil.ref));
        r->ds().map_set(mid, RValue::make_string("stencilreadmask"), RValue::make_real(s.stencil.read_mask));
        r->ds().map_set(mid, RValue::make_string("stencilwritemask"), RValue::make_real(s.stencil.write_mask));
        r->ds().map_set(mid, RValue::make_string("stencilfail"), RValue::make_real(s.stencil.fail));
        r->ds().map_set(mid, RValue::make_string("stencilzfail"), RValue::make_real(s.stencil.depth_fail));
        r->ds().map_set(mid, RValue::make_string("stencilpass"), RValue::make_real(s.stencil.pass));
        r->ds().map_set(mid, RValue::make_string("blendenable"), RValue::make_real(s.blend_enable ? 1.0 : 0.0));
        r->ds().map_set(mid, RValue::make_string("srcblend"), RValue::make_real(s.blend_src));
        r->ds().map_set(mid, RValue::make_string("destblend"), RValue::make_real(s.blend_dst));
        r->ds().map_set(mid, RValue::make_string("srcblendalpha"), RValue::make_real(s.blend_src_a));
        r->ds().map_set(mid, RValue::make_string("destblendalpha"), RValue::make_real(s.blend_dst_a));
        r->ds().map_set(mid, RValue::make_string("alphatestenable"), RValue::make_real(s.alpha_test_enable ? 1.0 : 0.0));
        r->ds().map_set(mid, RValue::make_string("alphatestref"), RValue::make_real(s.alpha_test_ref));
        r->ds().map_set(mid, RValue::make_string("ztestenable"), RValue::make_real(s.ztest_enable ? 1.0 : 0.0));
        r->ds().map_set(mid, RValue::make_string("zwriteenable"), RValue::make_real(s.zwrite_enable ? 1.0 : 0.0));
        r->ds().map_set(mid, RValue::make_string("zfunc"), RValue::make_real(s.zfunc));
        r->ds().map_set(mid, RValue::make_string("cullmode"), RValue::make_real(s.cull_mode));
        r->ds().map_set(mid, RValue::make_string("colorwriteenable"),
                        RValue::make_real((s.color_write_r ? 1 : 0) | (s.color_write_g ? 2 : 0) | (s.color_write_b ? 4 : 0) | (s.color_write_a ? 8 : 0)));
        r->ds().map_set(mid, RValue::make_string("texfilter"), RValue::make_real(s.tex_filter ? 1.0 : 0.0));
        r->ds().map_set(mid, RValue::make_string("texrepeat"), RValue::make_real(s.tex_repeat ? 1.0 : 0.0));
        r->ds().map_set(mid, RValue::make_string("fogenable"), RValue::make_real(s.fog_enable ? 1.0 : 0.0));
        r->ds().map_set(mid, RValue::make_string("fogcolor"), RValue::make_real(s.fog_color));
        r->ds().map_set(mid, RValue::make_string("fogstart"), RValue::make_real(s.fog_start));
        r->ds().map_set(mid, RValue::make_string("fogend"), RValue::make_real(s.fog_end));
        return RValue::make_real(static_cast<double>(mid));
    });
    vm.register_builtin("gpu_set_state", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 1u) return RValue::make_undefined();
        const std::int32_t mid = a[0].as_int32();
        if (!r->ds().exists(mid, DsType::Map)) return RValue::make_undefined();
        GpuStateSnapshot s = r->renderer()->gpu_get_state();
        auto get_k = [&](const char* k, RValue& out) -> bool {
            if (!r->ds().map_exists(mid, RValue::make_string(k))) return false;
            out = r->ds().map_find_value(mid, RValue::make_string(k));
            return !out.is_undefined();
        };
        RValue val;
        if (get_k("blendenable", val)) s.blend_enable = val.as_bool();
        if (get_k("stencilenable", val)) s.stencil.enabled = val.as_bool();
        if (get_k("stencilfunc", val) && val.as_int32() >= 1 && val.as_int32() <= 8) s.stencil.func = val.as_int32();
        if (get_k("stencilref", val)) s.stencil.ref = static_cast<std::uint32_t>(val.as_int64());
        if (get_k("stencilreadmask", val)) s.stencil.read_mask = static_cast<std::uint32_t>(val.as_int64());
        if (get_k("stencilwritemask", val)) s.stencil.write_mask = static_cast<std::uint32_t>(val.as_int64());
        if (get_k("stencilfail", val) && val.as_int32() >= 1 && val.as_int32() <= 8) s.stencil.fail = val.as_int32();
        if (get_k("stencilzfail", val) && val.as_int32() >= 1 && val.as_int32() <= 8) s.stencil.depth_fail = val.as_int32();
        if (get_k("stencilpass", val) && val.as_int32() >= 1 && val.as_int32() <= 8) s.stencil.pass = val.as_int32();
        if (get_k("srcblend", val)) s.blend_src = val.as_int32();
        if (get_k("destblend", val)) s.blend_dst = val.as_int32();
        if (get_k("srcblendalpha", val)) s.blend_src_a = val.as_int32();
        if (get_k("destblendalpha", val)) s.blend_dst_a = val.as_int32();
        if (get_k("alphatestenable", val)) s.alpha_test_enable = val.as_bool();
        if (get_k("alphatestref", val)) s.alpha_test_ref = val.as_int32();
        if (get_k("ztestenable", val)) s.ztest_enable = val.as_bool();
        if (get_k("zwriteenable", val)) s.zwrite_enable = val.as_bool();
        if (get_k("zfunc", val)) s.zfunc = val.as_int32();
        if (get_k("cullmode", val)) s.cull_mode = val.as_int32();
        if (get_k("colorwriteenable", val)) {
            const int mask = val.as_int32();
            s.color_write_r = (mask & 1) != 0; s.color_write_g = (mask & 2) != 0;
            s.color_write_b = (mask & 4) != 0; s.color_write_a = (mask & 8) != 0;
        }
        if (get_k("texfilter", val)) s.tex_filter = val.as_bool();
        if (get_k("texrepeat", val)) s.tex_repeat = val.as_bool();
        if (get_k("fogenable", val)) s.fog_enable = val.as_bool();
        if (get_k("fogcolor", val)) s.fog_color = static_cast<std::uint32_t>(val.as_int64()) & 0xFFFFFFu;
        if (get_k("fogstart", val)) s.fog_start = static_cast<float>(val.as_real());
        if (get_k("fogend", val)) s.fog_end = static_cast<float>(val.as_real());
        r->renderer()->gpu_set_state(s);
        return RValue::make_undefined();
    });

    vm.register_builtin("gpu_get_blendenable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() ? r->renderer()->get_blend_enable() : true);
    });
    vm.register_builtin("gpu_get_blendmode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? static_cast<double>(static_cast<int>(r->renderer()->get_blend_mode())) : 0.0);
    });
    vm.register_builtin("gpu_get_blendmode_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const auto ext = r && r->renderer() ? r->renderer()->get_blend_mode_ext_sepalpha() : std::array<int, 4>{5, 6, 5, 6};
        RefArray* arr = v.heap().alloc_array(2u, v.current_array_owner());
        arr->elements[0] = RValue::make_real(ext[0]); arr->elements[1] = RValue::make_real(ext[1]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("gpu_get_blendmode_ext_sepalpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const auto ext = r && r->renderer() ? r->renderer()->get_blend_mode_ext_sepalpha() : std::array<int, 4>{5, 6, 5, 6};
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        for (std::size_t i = 0; i < 4u; ++i) arr->elements[i] = RValue::make_real(ext[i]);
        return RValue::make_array(arr);
    });
    vm.register_builtin("gpu_get_blendmode_src", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? r->renderer()->get_blend_mode_ext_sepalpha()[0] : 5);
    });
    vm.register_builtin("gpu_get_blendmode_dest", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? r->renderer()->get_blend_mode_ext_sepalpha()[1] : 6);
    });
    vm.register_builtin("gpu_get_blendmode_srcalpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? r->renderer()->get_blend_mode_ext_sepalpha()[2] : 5);
    });
    vm.register_builtin("gpu_get_blendmode_destalpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? r->renderer()->get_blend_mode_ext_sepalpha()[3] : 6);
    });
    vm.register_builtin("gpu_get_alphatestenable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && r->renderer()->get_alpha_test());
    });
    vm.register_builtin("gpu_get_alphatestref", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? r->renderer()->get_alpha_test_ref() : 0);
    });
    vm.register_builtin("gpu_get_ztestenable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && r->renderer()->get_ztest_enable());
    });
    vm.register_builtin("gpu_get_zwriteenable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() ? r->renderer()->get_zwrite_enable() : true);
    });
    vm.register_builtin("gpu_set_zfunc", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_zfunc(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("gpu_get_zfunc", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? r->renderer()->get_zfunc() : 4);
    });
    vm.register_builtin("gpu_get_cullmode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? r->renderer()->get_cull_mode() : 0);
    });
    auto bi_get_cwe = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const auto cw = r && r->renderer() ? r->renderer()->get_color_write_enable() : std::array<bool, 4>{true, true, true, true};
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        for (std::size_t i = 0; i < 4u; ++i) arr->elements[i] = RValue::make_bool(cw[i]);
        return RValue::make_array(arr);
    };
    vm.register_builtin("gpu_get_colorwriteenable", bi_get_cwe);
    vm.register_builtin("gpu_get_colourwriteenable", bi_get_cwe);
    vm.register_builtin("gpu_get_fog", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        if (r && r->renderer()) {
            arr->elements[0] = RValue::make_bool(r->renderer()->get_fog_enable());
            arr->elements[1] = RValue::make_real(r->renderer()->get_fog_color());
            arr->elements[2] = RValue::make_real(r->renderer()->get_fog_start());
            arr->elements[3] = RValue::make_real(r->renderer()->get_fog_end());
        }
        return RValue::make_array(arr);
    });
    auto bi_get_tf = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && r->renderer()->get_texture_interpolation());
    };
    vm.register_builtin("gpu_get_texfilter", bi_get_tf);
    vm.register_builtin("gpu_get_tex_filter", bi_get_tf);
    auto bi_get_tf_ext = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && n >= 1u && r->renderer()->get_tex_filter_ext(a[0].as_int32()));
    };
    vm.register_builtin("gpu_get_texfilter_ext", bi_get_tf_ext);
    vm.register_builtin("gpu_get_tex_filter_ext", bi_get_tf_ext);
    auto bi_set_tf_ext = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) r->renderer()->set_tex_filter_ext(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    };
    vm.register_builtin("gpu_set_texfilter_ext", bi_set_tf_ext);
    vm.register_builtin("gpu_set_tex_filter_ext", bi_set_tf_ext);
    auto bi_get_tr = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && r->renderer()->get_texture_repeat());
    };
    vm.register_builtin("gpu_get_texrepeat", bi_get_tr);
    vm.register_builtin("gpu_get_tex_repeat", bi_get_tr);
    auto bi_get_tr_ext = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && n >= 1u && r->renderer()->get_tex_repeat_ext(a[0].as_int32()));
    };
    vm.register_builtin("gpu_get_texrepeat_ext", bi_get_tr_ext);
    vm.register_builtin("gpu_get_tex_repeat_ext", bi_get_tr_ext);
    auto bi_set_tr_ext = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) r->renderer()->set_tex_repeat_ext(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    };
    vm.register_builtin("gpu_set_texrepeat_ext", bi_set_tr_ext);
    vm.register_builtin("gpu_set_tex_repeat_ext", bi_set_tr_ext);
    vm.register_builtin("gpu_get_tex_mip_enable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("gpu_set_tex_mip_enable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("gpu_get_tex_mip_filter", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("gpu_set_tex_mip_filter", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("gpu_get_tex_max_aniso", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(1.0); });
    vm.register_builtin("gpu_set_tex_max_aniso", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // Matrix stack & matrix helpers
    vm.register_builtin("matrix_stack_push", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->matrix_stack_push(rvalue_to_mat4(a[0]));
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_pop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->matrix_stack_pop();
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->matrix_stack_set(rvalue_to_mat4(a[0]));
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_top", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return mat4_to_rvalue(v, r && r->renderer() ? r->renderer()->matrix_stack_top() : Mat4::identity());
    });
    vm.register_builtin("matrix_stack_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->matrix_stack_clear();
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_is_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_bool(!r || !r->renderer() || r->renderer()->matrix_stack_is_empty());
    });

    // Misc draw/lighting/surface helpers
    vm.register_builtin("draw_flush", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->flush();
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_clear_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer()) {
            r->renderer()->clear_depth(n >= 1u ? static_cast<float>(a[0].as_real()) : 1.0f);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("draw_get_lighting", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->renderer() && r->renderer()->d3d_get_lighting());
    });
    vm.register_builtin("draw_light_get_ambient", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r && r->renderer() ? static_cast<double>(r->renderer()->d3d_light_get_ambient()) : 0.0);
    });
    vm.register_builtin("draw_light_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(6u, v.current_array_owner());
        bool en = false, is_pt = false; float x = 0, y = 0, z = 0, range = 0; std::uint32_t bgr = 0;
        if (r && r->renderer() && n >= 1u) {
            r->renderer()->get_light_info(a[0].as_int32(), en, is_pt, x, y, z, range, bgr);
        }
        arr->elements[0] = RValue::make_real(en ? (is_pt ? 1.0 : 0.0) : -1.0);
        arr->elements[1] = RValue::make_real(x);
        arr->elements[2] = RValue::make_real(y);
        arr->elements[3] = RValue::make_real(z);
        arr->elements[4] = RValue::make_real(range);
        arr->elements[5] = RValue::make_real(bgr);
        return RValue::make_array(arr);
    });
    vm.register_builtin("draw_button", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 5u) {
            const float x1 = static_cast<float>(a[0].as_real());
            const float y1 = static_cast<float>(a[1].as_real());
            const float x2 = static_cast<float>(a[2].as_real());
            const float y2 = static_cast<float>(a[3].as_real());
            const bool up = a[4].as_bool();
            const std::uint32_t base = r->get_draw_color();
            const float alpha = r->get_draw_alpha();
            r->renderer()->draw_rectangle(x1, y1, x2, y2, false, base, base, base, base, alpha);
            const std::uint32_t hi = up ? 0xFFFFFFu : 0x404040u;
            const std::uint32_t lo = up ? 0x404040u : 0xFFFFFFu;
            r->renderer()->draw_line(x1, y1, x2, y1, 1.0f, hi, hi, alpha);
            r->renderer()->draw_line(x1, y1, x1, y2, 1.0f, hi, hi, alpha);
            r->renderer()->draw_line(x2, y1, x2, y2, 1.0f, lo, lo, alpha);
            r->renderer()->draw_line(x1, y2, x2, y2, 1.0f, lo, lo, alpha);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("surface_get_target_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const int idx = (n >= 1u) ? a[0].as_int32() : 0;
        return RValue::make_real((r && r->renderer() && idx == 0) ? static_cast<double>(r->renderer()->surface_get_target()) : -1.0);
    });
}

void register_standard_library_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // 1. Modern JSON (json_parse / json_stringify)
    // =========================================================================
    vm.register_builtin("json_parse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) {
            v.throw_runtime_error("json_parse requires a JSON string");
            return RValue::make_undefined();
        }
        const std::string s = a[0].to_gml_string();
        const RValue* filter_fn = (n >= 2u && !a[1].is_undefined() && is_callable_value(v, a[1])) ? &a[1] : nullptr;
        yyjson_read_err err{};
        yyjson_doc* doc = yyjson_read_opts(
            const_cast<char*>(s.data()), s.size(),
            YYJSON_READ_ALLOW_TRAILING_COMMAS | YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_INF_AND_NAN,
            nullptr, &err);
        if (doc == nullptr) {
            v.throw_runtime_error(log_format("json_parse failed: %s", err.msg ? err.msg : "syntax error"));
            return RValue::make_undefined();
        }
        RValue result = json_to_rvalue(v, self, yyjson_doc_get_root(doc), filter_fn, RValue::make_string(""), 0);
        yyjson_doc_free(doc);
        return result;
    });

    vm.register_builtin("json_stringify", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("null");
        const bool prettify = (n >= 2u) ? a[1].as_bool() : false;
        const RValue* filter_fn = (n >= 3u && !a[2].is_undefined() && is_callable_value(v, a[2])) ? &a[2] : nullptr;
        yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
        if (doc == nullptr) return RValue::make_string("null");
        std::unordered_set<const void*> visiting;
        yyjson_mut_val* root = rvalue_to_json(v, self, doc, a[0], filter_fn, RValue::make_string(""), visiting, 0);
        yyjson_mut_doc_set_root(doc, root);
        const yyjson_write_flag flags = prettify
            ? (YYJSON_WRITE_PRETTY | YYJSON_WRITE_ALLOW_INF_AND_NAN)
            : YYJSON_WRITE_ALLOW_INF_AND_NAN;
        std::size_t out_len = 0;
        char* text = yyjson_mut_write(doc, flags, &out_len);
        yyjson_mut_doc_free(doc);
        if (text == nullptr) return RValue::make_string("null");
        std::string res(text, out_len);
        std::free(text);
        return RValue::make_string(std::move(res));
    });

    // =========================================================================
    // 2. Structs, Reflection, Weak References, Type Predicates & Handles
    // =========================================================================
    vm.register_builtin("variable_get_hash", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-1.0);
        const std::uint32_t id = v.heap().field_name_id(a[0].to_gml_string(), true);
        return RValue::make_real(static_cast<double>(id));
    });
    vm.register_builtin("struct_get_from_hash", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_undefined();
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        if (target == nullptr) return RValue::make_undefined();
        const std::uint32_t hash = static_cast<std::uint32_t>(a[1].as_int64());
        if (target->object_kind() == ObjectKind::Struct) {
            const auto* so = static_cast<const StructObject*>(target);
            if (so->is_weak_ref && hash == v.heap().find_var_name("ref")) {
                if (so->weak_target == nullptr) return RValue::make_undefined();
                if (so->weak_target->object_kind() == ObjectKind::Instance &&
                    static_cast<const InstanceObject*>(so->weak_target)->destroyed) {
                    return RValue::make_undefined();
                }
                return RValue::make_object(so->weak_target);
            }
        }
        const RValue* val = target->find_var_id(hash);
        return val ? *val : RValue::make_undefined();
    });
    vm.register_builtin("struct_set_from_hash", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_undefined();
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        if (target != nullptr) {
            target->set_var_id(static_cast<std::uint32_t>(a[1].as_int64()), a[2]);
        }
        return RValue::make_undefined();
    });
    auto fn_struct_foreach = [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_undefined();
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        if (target == nullptr) return RValue::make_undefined();
        const std::vector<std::uint32_t> ids = target->var_order_ids();
        for (std::uint32_t vid : ids) {
            const RValue* fv = target->find_own_var_id(vid);
            if (fv == nullptr) continue;
            RValue cb_args[2] = {RValue::make_string(v.heap().var_name_by_id(vid)), *fv};
            (void)invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("struct_foreach", fn_struct_foreach);
    vm.register_builtin("variable_struct_foreach", fn_struct_foreach);

    vm.register_builtin("variable_clone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_undefined();
        const int depth = (n >= 2u) ? a[1].as_int32() : 128;
        std::unordered_map<const void*, RValue> seen;
        return deep_clone_value(v, a[0], depth, seen);
    });
    vm.register_builtin("variable_instance_names_count", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        return RValue::make_real(target ? static_cast<double>(target->var_count()) : 0.0);
    });

    vm.register_builtin("static_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_undefined();
        if (a[0].is_object() && a[0].v.obj->object_kind() == ObjectKind::Struct) {
            YYObjectBase* proto = a[0].v.obj->prototype();
            return proto ? RValue::make_object(proto) : RValue::make_undefined();
        }
        if (a[0].is_method()) {
            const auto* m = static_cast<const MethodObject*>(a[0].v.obj);
            if (m->code_id >= 0) {
                return RValue::make_object(v.get_or_create_static_scope(static_cast<std::uint32_t>(m->code_id)));
            }
        }
        if (a[0].is_ref() && a[0].ref_type() == AssetRefType::Function) {
            const std::int32_t fid = a[0].ref_index();
            if (fid >= 0 && static_cast<std::size_t>(fid) < v.program().func_symbols.size()) {
                const std::int32_t cid = v.program().func_symbols[static_cast<std::size_t>(fid)].code_id;
                if (cid >= 0) return RValue::make_object(v.get_or_create_static_scope(static_cast<std::uint32_t>(cid)));
            }
        }
        if (a[0].is_numeric() || (a[0].is_ref() && a[0].ref_type() == AssetRefType::Script)) {
            const std::int32_t sid = a[0].as_int32();
            if (sid >= 0 && static_cast<std::size_t>(sid) < v.game_data().scripts.size()) {
                const std::int32_t cid = v.game_data().scripts[static_cast<std::size_t>(sid)].code_id;
                if (cid >= 0) return RValue::make_object(v.get_or_create_static_scope(static_cast<std::uint32_t>(cid)));
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("static_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u && a[0].is_object()) {
            YYObjectBase* proto = a[1].is_object() ? a[1].v.obj : nullptr;
            a[0].v.obj->set_prototype(proto);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("instanceof", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_object()) return RValue::make_undefined();
        if (a[0].v.obj->object_kind() == ObjectKind::Struct) {
            const auto* so = static_cast<const StructObject*>(a[0].v.obj);
            if (so->is_weak_ref) return RValue::make_string("weakref");
            if (!so->constructor_name.empty()) return RValue::make_string(so->constructor_name);
            return RValue::make_string("struct");
        }
        if (a[0].v.obj->object_kind() == ObjectKind::Static) {
            const auto* st = static_cast<const StaticObject*>(a[0].v.obj);
            return RValue::make_string(!st->constructor_name.empty() ? st->constructor_name : "struct");
        }
        if (a[0].v.obj->object_kind() == ObjectKind::Instance) {
            return RValue::make_string("instance");
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("is_instanceof", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_object() || a[0].v.obj->object_kind() != ObjectKind::Struct) {
            return RValue::make_bool(false);
        }
        const std::string target_name = extract_constructor_name(v, a[1]);
        if (target_name.empty()) return RValue::make_bool(false);
        const auto* so = static_cast<const StructObject*>(a[0].v.obj);
        if (so->constructor_name == target_name) return RValue::make_bool(true);
        YYObjectBase* p = so->prototype();
        int guard = 0;
        while (p != nullptr && guard++ < 64) {
            if (p->object_kind() == ObjectKind::Static &&
                static_cast<const StaticObject*>(p)->constructor_name == target_name) {
                return RValue::make_bool(true);
            }
            if (p->object_kind() == ObjectKind::Struct &&
                static_cast<const StructObject*>(p)->constructor_name == target_name) {
                return RValue::make_bool(true);
            }
            p = p->prototype();
        }
        return RValue::make_bool(false);
    });

    // Weak references
    vm.register_builtin("weak_ref_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_undefined();
        YYObjectBase* target = nullptr;
        if (a[0].is_object() || a[0].is_method()) {
            target = a[0].v.obj;
        } else if (a[0].is_numeric() || (a[0].is_ref() && (a[0].ref_type() == AssetRefType::Instance || a[0].ref_type() == AssetRefType::RoomInstance))) {
            target = v.find_instance_by_id(a[0].as_int32());
        }
        if (target == nullptr) return RValue::make_undefined();
        return RValue::make_object(v.heap().alloc_weak_ref(target));
    });
    vm.register_builtin("weak_ref_alive", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_object() || a[0].v.obj->object_kind() != ObjectKind::Struct) {
            return RValue::make_undefined();
        }
        const auto* so = static_cast<const StructObject*>(a[0].v.obj);
        if (!so->is_weak_ref) return RValue::make_undefined();
        bool alive = (so->weak_target != nullptr);
        if (alive && so->weak_target->object_kind() == ObjectKind::Instance &&
            static_cast<const InstanceObject*>(so->weak_target)->destroyed) {
            alive = false;
        }
        return RValue::make_bool(alive);
    });
    vm.register_builtin("weak_ref_any_alive", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_bool(false);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const RValue& el = elems[static_cast<std::size_t>(start + k * step)];
            if (el.is_object() && el.v.obj->object_kind() == ObjectKind::Struct) {
                const auto* so = static_cast<const StructObject*>(el.v.obj);
                if (so->is_weak_ref && so->weak_target != nullptr &&
                    (so->weak_target->object_kind() != ObjectKind::Instance ||
                     !static_cast<const InstanceObject*>(so->weak_target)->destroyed)) {
                    return RValue::make_bool(true);
                }
            }
        }
        return RValue::make_bool(false);
    });

    // Type predicates & handle/ptr conversions
    vm.register_builtin("is_bool", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_bool());
    });
    vm.register_builtin("is_numeric", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_numeric());
    });
    vm.register_builtin("is_int32", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_int32());
    });
    vm.register_builtin("is_int64", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_int64());
    });
    vm.register_builtin("is_ptr", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_ptr());
    });
    vm.register_builtin("is_handle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(
            n >= 1u && (a[0].is_handle() || (a[0].is_object() && a[0].v.obj->object_kind() == ObjectKind::Instance)));
    });
    vm.register_builtin("is_callable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && is_callable_value(v, a[0]));
    });
    vm.register_builtin("is_nan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].kind == ValueKind::Real && std::isnan(a[0].v.f64));
    });
    vm.register_builtin("is_infinity", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].kind == ValueKind::Real && std::isinf(a[0].v.f64));
    });
    vm.register_builtin("is_vec3", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("is_vec4", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("ptr", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_ptr(nullptr);
        if (a[0].is_ptr()) return a[0];
        return RValue::make_ptr(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a[0].as_int64())));
    });
    vm.register_builtin("handle_parse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (n < 1u || !a[0].is_string()) return RValue::make_undefined();
        std::string_view s = a[0].as_string_view();
        if (!s.starts_with("ref ")) return RValue::make_undefined();
        s.remove_prefix(4u);

        AssetRefType rtype{};
        std::size_t sep = s.find(' ');
        while (sep != s.npos && !asset_ref_type_from_name(s.substr(0, sep), rtype)) {
            sep = s.find(' ', sep + 1);
        }
        if (sep == s.npos) {
            sep = s.find(' ');
            if (sep == s.npos) return RValue::make_undefined();
            int type = 0;
            const auto [end, ec] = std::from_chars(s.data(), s.data() + sep, type);
            if (ec != std::errc{} || end != s.data() + sep) return RValue::make_undefined();
            rtype = static_cast<AssetRefType>(type & 0xff);
        }
        s.remove_prefix(sep + 1);
        while (!s.empty() && s.front() == ' ') s.remove_prefix(1u);
        if (s.empty()) return RValue::make_undefined();

        const std::string tail(s);
        char* end = nullptr;
        const long idx = std::strtol(tail.c_str(), &end, 10);
        if (end != tail.c_str() && *end == '\0') {
            return RValue::make_ref(rtype, static_cast<std::int32_t>(idx));
        }

        // Named asset / function lookup (e.g. "ref sprite spr_hero", "ref script my_fn")
        if (rtype == AssetRefType::Function || rtype == AssetRefType::Script) {
            for (std::size_t i = 0; i < v.program().func_symbols.size(); ++i) {
                if (v.program().func_symbols[i].name == tail) {
                    return RValue::make_ref(AssetRefType::Function, static_cast<std::int32_t>(i));
                }
            }
            for (std::size_t i = 0; i < v.game_data().scripts.size(); ++i) {
                if (v.game_data().scripts[i].name == tail) {
                    return RValue::make_ref(AssetRefType::Script, static_cast<std::int32_t>(i));
                }
            }
        }
        if (r != nullptr) {
            std::int32_t found_type = -1, found_id = -1;
            if (TagManager::resolve_asset_name(v.game_data(), r->assets(), tail, found_type, found_id)) {
                return RValue::make_ref(rtype, found_id);
            }
        }
        return RValue::make_ref(rtype, -1);
    });

    // =========================================================================
    // 3. Modern Functional Array API (array_*)
    // =========================================================================
    vm.register_builtin("array_foreach", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_undefined();
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            (void)invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_map", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        RefArray* out = v.heap().alloc_array(static_cast<std::size_t>(count), v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        Vm::ScopedRoot root(v, out_rv);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            out->elements[static_cast<std::size_t>(k)] = invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return out_rv;
    });

    vm.register_builtin("array_map_ext", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(0.0);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            arr->set(static_cast<std::size_t>(idx), invoke_cb(v, a[1], self, cb_args, 2u));
        }
        return RValue::make_real(static_cast<double>(count));
    });

    vm.register_builtin("array_filter", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        Vm::ScopedRoot root(v, out_rv);
        if (n < 2u || !a[0].is_array()) return out_rv;
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) {
                out->elements.push_back(arr->get(static_cast<std::size_t>(idx)));
            }
        }
        return out_rv;
    });

    vm.register_builtin("array_filter_ext", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(0.0);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        std::int64_t kept = 0;
        for (std::int64_t k = 0; k < count; ++k) {
            const auto idx = static_cast<std::size_t>(start + k * step);
            RValue cb_args[2] = {arr->get(idx), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) {
                arr->set(static_cast<std::size_t>(start + kept * step), arr->get(idx));
                ++kept;
            }
        }
        return RValue::make_real(static_cast<double>(kept));
    });

    vm.register_builtin("array_reduce", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_undefined();
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 3u, start, count, step);
        const bool has_init = (n >= 3u && !a[2].is_undefined());
        RValue acc = has_init ? a[2] : RValue::make_undefined();
        std::int64_t k0 = 0;
        if (!has_init) {
            if (count <= 0) return RValue::make_undefined();
            acc = arr->elements[static_cast<std::size_t>(start)];
            k0 = 1;
        }
        for (std::int64_t k = k0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[3] = {acc, arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            acc = invoke_cb(v, a[1], self, cb_args, 3u);
        }
        return acc;
    });

    vm.register_builtin("array_any", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_bool(false);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) return RValue::make_bool(true);
        }
        return RValue::make_bool(false);
    });

    vm.register_builtin("array_all", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_bool(true);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (!invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) return RValue::make_bool(false);
        }
        return RValue::make_bool(true);
    });

    vm.register_builtin("array_find_index", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(-1.0);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) {
                return RValue::make_real(static_cast<double>(idx));
            }
        }
        return RValue::make_real(-1.0);
    });

    vm.register_builtin("array_sort", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_undefined();
        auto& elems = a[0].v.arr->elements;
        if (elems.size() <= 1u) return RValue::make_undefined();
        const bool is_fn = a[1].is_method() ||
            (a[1].is_ref() && (a[1].ref_type() == AssetRefType::Function || a[1].ref_type() == AssetRefType::Script));
        if (is_fn) {
            const RValue cmp_fn = a[1];
            RValue snapshot = RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
            snapshot.v.arr->elements = elems;
            Vm::ScopedRoot root(v, snapshot);
            const auto& original = snapshot.v.arr->elements;
            std::vector<std::size_t> order(original.size());
            std::iota(order.begin(), order.end(), 0u);
            std::stable_sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
                RValue cb_args[2] = {original[lhs], original[rhs]};
                return invoke_cb(v, cmp_fn, self, cb_args, 2u).as_real() < 0.0;
            });
            if (elems.size() < order.size()) elems.resize(order.size());
            for (std::size_t i = 0; i < order.size(); ++i) elems[i] = original[order[i]];
        } else {
            const bool asc = a[1].as_bool();
            auto less_val = [&](const RValue& lhs, const RValue& rhs) {
                if (lhs.is_string() && rhs.is_string()) {
                    return lhs.as_string_view() < rhs.as_string_view();
                }
                if (lhs.is_string() != rhs.is_string()) {
                    return !lhs.is_string(); // numbers before strings
                }
                return lhs.as_real() < rhs.as_real();
            };
            std::stable_sort(elems.begin(), elems.end(), [&](const RValue& lhs, const RValue& rhs) {
                return asc ? less_val(lhs, rhs) : less_val(rhs, lhs);
            });
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_reverse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        RefArray* out = v.heap().alloc_array(static_cast<std::size_t>(count), v.current_array_owner());
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + (count - 1 - k) * step;
            out->elements[static_cast<std::size_t>(k)] = elems[static_cast<std::size_t>(idx)];
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_reverse_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_undefined();
        auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = 0; k < count / 2; ++k) {
            const std::size_t i1 = static_cast<std::size_t>(start + k * step);
            const std::size_t i2 = static_cast<std::size_t>(start + (count - 1 - k) * step);
            std::swap(elems[i1], elems[i2]);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_contains", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_bool(false);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            if (rvalue_compare(elems[static_cast<std::size_t>(start + k * step)], a[1], VmCmpOp::Eq, v.math_epsilon())) {
                return RValue::make_bool(true);
            }
        }
        return RValue::make_bool(false);
    });

    vm.register_builtin("array_contains_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array() || !a[1].is_array()) return RValue::make_bool(false);
        const auto& elems = a[0].v.arr->elements;
        const auto& needles = a[1].v.arr->elements;
        const bool match_all = (n >= 3u) ? a[2].as_bool() : false;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 3u, start, count, step);
        if (needles.empty()) return RValue::make_bool(match_all);
        for (const RValue& needle : needles) {
            bool found = false;
            for (std::int64_t k = 0; k < count; ++k) {
                if (rvalue_compare(elems[static_cast<std::size_t>(start + k * step)], needle, VmCmpOp::Eq, v.math_epsilon())) {
                    found = true;
                    break;
                }
            }
            if (match_all && !found) return RValue::make_bool(false);
            if (!match_all && found) return RValue::make_bool(true);
        }
        return RValue::make_bool(match_all);
    });

    vm.register_builtin("array_get_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(-1.0);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            if (rvalue_compare(elems[static_cast<std::size_t>(idx)], a[1], VmCmpOp::Eq, v.math_epsilon())) {
                return RValue::make_real(static_cast<double>(idx));
            }
        }
        return RValue::make_real(-1.0);
    });

    vm.register_builtin("array_first", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array() || a[0].v.arr->elements.empty()) return RValue::make_undefined();
        return a[0].v.arr->elements.front();
    });
    vm.register_builtin("array_last", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array() || a[0].v.arr->elements.empty()) return RValue::make_undefined();
        return a[0].v.arr->elements.back();
    });
    vm.register_builtin("array_shift", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array() || a[0].v.arr->elements.empty()) return RValue::make_undefined();
        RValue first = std::move(a[0].v.arr->elements.front());
        a[0].v.arr->elements.erase(a[0].v.arr->elements.begin());
        return first;
    });

    vm.register_builtin("array_concat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        for (std::size_t i = 0; i < n; ++i) {
            if (a[i].is_array()) {
                for (const RValue& e : a[i].v.arr->elements) out->elements.push_back(e);
            }
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_union", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        for (std::size_t i = 0; i < n; ++i) {
            if (!a[i].is_array()) continue;
            for (const RValue& e : a[i].v.arr->elements) {
                bool dup = false;
                for (const RValue& existing : out->elements) {
                    if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
                }
                if (!dup) out->elements.push_back(e);
            }
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_intersection", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 1u || !a[0].is_array()) return RValue::make_array(out);
        for (const RValue& e : a[0].v.arr->elements) {
            bool dup = false;
            for (const RValue& existing : out->elements) {
                if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
            }
            if (dup) continue;
            bool in_all = true;
            for (std::size_t i = 1u; i < n; ++i) {
                if (!a[i].is_array()) { in_all = false; break; }
                bool found = false;
                for (const RValue& o : a[i].v.arr->elements) {
                    if (rvalue_compare(o, e, VmCmpOp::Eq, v.math_epsilon())) { found = true; break; }
                }
                if (!found) { in_all = false; break; }
            }
            if (in_all) out->elements.push_back(e);
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_unique", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 1u || !a[0].is_array()) return RValue::make_array(out);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const RValue& e = elems[static_cast<std::size_t>(start + k * step)];
            bool dup = false;
            for (const RValue& existing : out->elements) {
                if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
            }
            if (!dup) out->elements.push_back(e);
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_unique_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_real(0.0);
        auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        std::vector<RValue> uniq;
        for (std::int64_t k = 0; k < count; ++k) {
            const RValue& e = elems[static_cast<std::size_t>(start + k * step)];
            bool dup = false;
            for (const RValue& existing : uniq) {
                if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
            }
            if (!dup) uniq.push_back(e);
        }
        for (std::size_t k = 0; k < uniq.size(); ++k) {
            const std::int64_t idx = start + static_cast<std::int64_t>(k) * step;
            elems[static_cast<std::size_t>(idx)] = std::move(uniq[k]);
        }
        return RValue::make_real(static_cast<double>(uniq.size()));
    });

    vm.register_builtin("array_shuffle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 1u || !a[0].is_array()) return RValue::make_array(out);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        out->elements.reserve(static_cast<std::size_t>(count));
        for (std::int64_t k = 0; k < count; ++k) {
            out->elements.push_back(elems[static_cast<std::size_t>(start + k * step)]);
        }
        if (r != nullptr && out->elements.size() > 1u) {
            for (std::size_t i = out->elements.size() - 1u; i > 0u; --i) {
                std::uniform_int_distribution<std::size_t> dist(0u, i);
                std::swap(out->elements[i], out->elements[dist(r->rng())]);
            }
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_shuffle_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u || !a[0].is_array()) return RValue::make_undefined();
        auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = count - 1; k > 0; --k) {
            std::uniform_int_distribution<std::int64_t> dist(0, k);
            const std::int64_t j = dist(r->rng());
            std::swap(elems[static_cast<std::size_t>(start + k * step)],
                      elems[static_cast<std::size_t>(start + j * step)]);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_copy_while", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        if (n < 2u || !a[0].is_array()) return out_rv;
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue val = elems[static_cast<std::size_t>(idx)];
            RValue cb_args[2] = {val, RValue::make_real(static_cast<double>(idx))};
            if (!invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) break;
            out->elements.push_back(std::move(val));
        }
        return out_rv;
    });

    vm.register_builtin("array_create_ext", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        const std::size_t sz = (n >= 1u && a[0].as_int32() > 0) ? static_cast<std::size_t>(a[0].as_int32()) : 0u;
        RefArray* out = v.heap().alloc_array(sz, v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        if (n >= 2u) {
            for (std::size_t i = 0; i < sz; ++i) {
                RValue idx_arg = RValue::make_real(static_cast<double>(i));
                out->elements[i] = invoke_cb(v, a[1], self, &idx_arg, 1u);
            }
        }
        return out_rv;
    });

    vm.register_builtin("array_get_2D", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u || !a[0].is_array()) return RValue::make_undefined();
        const std::int32_t i1 = a[1].as_int32(), i2 = a[2].as_int32();
        if (i1 < 0 || static_cast<std::size_t>(i1) >= a[0].v.arr->elements.size()) return RValue::make_undefined();
        const RValue& row = a[0].v.arr->elements[static_cast<std::size_t>(i1)];
        if (!row.is_array() || i2 < 0 || static_cast<std::size_t>(i2) >= row.v.arr->elements.size()) return RValue::make_undefined();
        return row.v.arr->elements[static_cast<std::size_t>(i2)];
    });
    vm.register_builtin("array_set_2D", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u || !a[0].is_array()) return RValue::make_undefined();
        const std::int32_t i1 = a[1].as_int32(), i2 = a[2].as_int32();
        if (i1 < 0 || i2 < 0) return RValue::make_undefined();
        if (static_cast<std::size_t>(i1) >= a[0].v.arr->elements.size()) {
            a[0].v.arr->resize(static_cast<std::size_t>(i1) + 1u);
        }
        RValue& row = a[0].v.arr->elements[static_cast<std::size_t>(i1)];
        if (!row.is_array()) {
            row = RValue::make_array(v.heap().alloc_array(static_cast<std::size_t>(i2) + 1u, v.current_array_owner()));
        }
        row.v.arr->set(static_cast<std::size_t>(i2), a[3]);
        return RValue::make_undefined();
    });

    // =========================================================================
    // 4. Time Sources & call_later / call_cancel
    // =========================================================================
    vm.register_builtin("time_source_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        std::vector<RValue> cb_args;
        if (n >= 5u && a[4].is_array()) cb_args = a[4].v.arr->elements;
        const std::int32_t reps = (n >= 6u && !a[5].is_undefined()) ? a[5].as_int32() : 1;
        const std::int32_t expiry = (n >= 7u && !a[6].is_undefined()) ? a[6].as_int32() : kTimeSourceExpireAfter;
        const std::int32_t id = r->time_sources().create(
            a[0].as_int32(), a[1].as_real(), a[2].as_int32(), a[3], std::move(cb_args), reps, expiry, false);
        return RValue::make_real(static_cast<double>(id));
    });
    vm.register_builtin("time_source_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().destroy(a[0].as_int32(), n >= 2u && a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_sources_destroy_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->time_sources().destroy_all();
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_start", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().start(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_stop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().stop(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_pause", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().pause(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_resume", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().resume(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_reset", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().reset(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_reconfigure", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            std::vector<RValue> cb_args;
            if (n >= 5u && a[4].is_array()) cb_args = a[4].v.arr->elements;
            const std::int32_t reps = (n >= 6u && !a[5].is_undefined()) ? a[5].as_int32() : 1;
            const std::int32_t expiry = (n >= 7u && !a[6].is_undefined()) ? a[6].as_int32() : kTimeSourceExpireAfter;
            r->time_sources().reconfigure(a[0].as_int32(), a[1].as_real(), a[2].as_int32(), a[3], std::move(cb_args), reps, expiry);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->time_sources().exists(a[0].as_int32()));
    });
    vm.register_builtin("time_source_get_state", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_state(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_period", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->time_sources().get_period(a[0].as_int32()) : -1.0);
    });
    vm.register_builtin("time_source_get_units", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_units(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_time_remaining", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->time_sources().get_time_remaining(a[0].as_int32()) : -1.0);
    });
    vm.register_builtin("time_source_get_reps_completed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_reps_completed(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_reps_remaining", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_reps_remaining(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_parent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_parent(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_children", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto children = (r && n >= 1u) ? r->time_sources().get_children(a[0].as_int32()) : std::vector<std::int32_t>{};
        RefArray* arr = v.heap().alloc_array(children.size(), v.current_array_owner());
        for (std::size_t i = 0; i < children.size(); ++i) arr->elements[i] = RValue::make_real(static_cast<double>(children[i]));
        return RValue::make_array(arr);
    });
    vm.register_builtin("time_bpm_to_seconds", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const double bpm = (n >= 1u) ? a[0].as_real() : 0.0;
        return RValue::make_real((bpm > 0.0) ? (60.0 / bpm) : 0.0);
    });
    vm.register_builtin("time_seconds_to_bpm", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const double sec = (n >= 1u) ? a[0].as_real() : 0.0;
        return RValue::make_real((sec > 0.0) ? (60.0 / sec) : 0.0);
    });
    vm.register_builtin("call_later", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const bool loop = (n >= 4u) && a[3].as_bool();
        const std::int32_t id = r->time_sources().create(
            kTimeSourceGame, a[0].as_real(), a[1].as_int32(), a[2], {}, loop ? -1 : 1, kTimeSourceExpireAfter, true);
        r->time_sources().start(id);
        return RValue::make_real(static_cast<double>(id));
    });
    vm.register_builtin("call_cancel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().destroy(a[0].as_int32(), false);
        return RValue::make_undefined();
    });

    // =========================================================================
    // 5. Asset Tags & asset_get_ids
    // =========================================================================
    vm.register_builtin("asset_get_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        std::int32_t gtype = -1, id = -1;
        if (r && resolve_tag_asset_arg(v, *r, a, n, 1u, gtype, id)) {
            const auto tags = r->tags().get_tags(gtype, id);
            arr->elements.reserve(tags.size());
            for (const std::string& t : tags) arr->elements.push_back(RValue::make_string(t));
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("asset_add_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().add_tags(gtype, id, extract_tag_list(a[1])));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_remove_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().remove_tags(gtype, id, extract_tag_list(a[1])));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_clear_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && resolve_tag_asset_arg(v, *r, a, n, 1u, gtype, id)) {
            return RValue::make_bool(r->tags().clear_tags(gtype, id));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_has_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().has_tags(gtype, id, extract_tag_list(a[1]), true));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_has_any_tag", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().has_tags(gtype, id, extract_tag_list(a[1]), false));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("tag_get_assets", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (r && n >= 1u) {
            const auto names = r->tags().tag_get_assets(v.game_data(), r->assets(), extract_tag_list(a[0]));
            arr->elements.reserve(names.size());
            for (const std::string& nm : names) arr->elements.push_back(RValue::make_string(nm));
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("tag_get_asset_ids", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (r && n >= 2u) {
            const std::int32_t gtype = a[1].as_int32();
            const auto ids = r->tags().tag_get_asset_ids(extract_tag_list(a[0]), gtype);
            arr->elements.reserve(ids.size());
            for (std::int32_t id : ids) arr->elements.push_back(RValue::make_real(static_cast<double>(id)));
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("asset_get_ids", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (!r || n < 1u) return RValue::make_array(arr);
        const GameData& d = v.game_data();
        const std::int32_t gtype = a[0].as_int32();
        auto push_range = [&](std::size_t count, AssetRefType rtype, bool as_ref) {
            arr->elements.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                arr->elements.push_back(as_ref
                    ? RValue::make_ref(rtype, static_cast<std::int32_t>(i))
                    : RValue::make_real(static_cast<double>(i)));
            }
        };
        const bool refs = d.profile.is_gms2;
        switch (gtype) {
            case kAssetObject:   push_range(d.objects.size(), AssetRefType::Object, refs); break;
            case kAssetSprite:   push_range(d.sprites.size(), AssetRefType::Sprite, refs); break;
            case kAssetSound:    push_range(d.sounds.size(), AssetRefType::Sound, refs); break;
            case kAssetRoom:     push_range(d.rooms.size(), AssetRefType::Room, refs); break;
            case kAssetPath:     push_range(d.paths.size(), AssetRefType::Path, refs); break;
            case kAssetScript:   push_range(d.scripts.size(), AssetRefType::Script, refs); break;
            case kAssetFont:
                for (std::size_t i = 0; i < d.fonts.size(); ++i) {
                    if (!d.fonts[i].name.empty()) {
                        arr->elements.push_back(refs
                            ? RValue::make_ref(AssetRefType::Font, static_cast<std::int32_t>(i))
                            : RValue::make_real(static_cast<double>(i)));
                    }
                }
                break;
            case kAssetTimeline: push_range(d.timelines.size(), AssetRefType::Timeline, refs); break;
            case kAssetShader:
                for (std::size_t i = 0; i < d.shaders.size(); ++i) {
                    if (!d.shaders[i].name.empty()) {
                        arr->elements.push_back(refs
                            ? RValue::make_ref(AssetRefType::Shader, static_cast<std::int32_t>(i))
                            : RValue::make_real(static_cast<double>(i)));
                    }
                }
                break;
            case kAssetTiles:    push_range(d.backgrounds.size(), AssetRefType::Tileset, refs); break;
            default: break;
        }
        return RValue::make_array(arr);
    });

    // =========================================================================
    // 6. Complete Buffers, SHA-1, Game Save/Load Buffer & DS Map Extensions
    // =========================================================================
    vm.register_builtin("buffer_compress", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->files().buffer_compress(a[0].as_int32(), a[1].as_int64(), a[2].as_int64())) : -1.0);
    });
    vm.register_builtin("buffer_decompress", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_decompress(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("buffer_sha1", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 3u) ? r->files().buffer_sha1(a[0].as_int32(), a[1].as_int64(), a[2].as_int64()) : std::string());
    });
    vm.register_builtin("buffer_crc32", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->files().buffer_crc32(a[0].as_int32(), a[1].as_int64(), a[2].as_int64())) : 0.0);
    });
    vm.register_builtin("sha1_string_utf8", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::sha1_string_utf8(a[0].to_gml_string()) : std::string());
    });
    vm.register_builtin("sha1_string_unicode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::sha1_string_unicode(a[0].to_gml_string()) : std::string());
    });
    vm.register_builtin("sha1_file", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 1u) ? r->files().sha1_file(a[0].to_gml_string()) : std::string());
    });
    vm.register_builtin("buffer_get_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_type(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("buffer_get_alignment", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_alignment(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_get_used_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_used_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_set_used_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().buffer_set_used_size(a[0].as_int32(), a[1].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_get_address", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_ptr((r && n >= 1u) ? r->files().buffer_get_address(a[0].as_int32()) : nullptr);
    });
    vm.register_builtin("buffer_sizeof", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(FileIniManager::buffer_sizeof(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_save_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            (void)r->files().buffer_save_ext(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_load_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            (void)r->files().buffer_load_ext(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_load_partial", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 5u && r->files().buffer_load_partial(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64(), a[4].as_int64())) {
            return RValue::make_real(0.0);
        }
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("buffer_base64_decode_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            (void)r->files().buffer_base64_decode_ext(a[0].as_int32(), a[1].as_string_view(), a[2].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_get_surface", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 3u) return RValue::make_undefined();
        const std::int32_t surf_id = a[1].as_int32();
        const int w = r->renderer()->surface_get_width(surf_id);
        const int h = r->renderer()->surface_get_height(surf_id);
        std::vector<std::uint8_t> rgba;
        if (w > 0 && h > 0 && r->renderer()->read_surface_rgba(surf_id, 0, 0, w, h, rgba) && !rgba.empty()) {
            const std::size_t offset = static_cast<std::size_t>(std::max<std::int64_t>(0, a[2].as_int64()));
            (void)r->files().buffer_write_raw_bytes(a[0].as_int32(), offset, rgba.data(), rgba.size());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_set_surface", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 3u) return RValue::make_undefined();
        const std::int32_t surf_id = a[1].as_int32();
        const int w = r->renderer()->surface_get_width(surf_id);
        const int h = r->renderer()->surface_get_height(surf_id);
        const auto* bytes = r->files().buffer_raw_bytes(a[0].as_int32());
        const std::size_t offset = static_cast<std::size_t>(std::max<std::int64_t>(0, a[2].as_int64()));
        if (w > 0 && h > 0 && bytes != nullptr && offset < bytes->size()) {
            const std::size_t need = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
            const std::size_t avail = bytes->size() - offset;
            if (avail >= need) {
                (void)r->renderer()->write_surface_rgba(surf_id, 0, 0, w, h, bytes->data() + offset);
            } else {
                std::vector<std::uint8_t> padded(need, 0u);
                std::memcpy(padded.data(), bytes->data() + offset, avail);
                (void)r->renderer()->write_surface_rgba(surf_id, 0, 0, w, h, padded.data());
            }
        }
        return RValue::make_undefined();
    });

    // Vertex Buffer -> Regular Buffer interop
    vm.register_builtin("buffer_create_from_vertex_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const VertexBuffer* vb = r->vertex_buffers().get_buffer(a[0].as_int32());
        if (!vb) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->files().buffer_create_from_bytes(vb->bytes.data(), vb->bytes.size(), a[1].as_int32(),
                static_cast<std::size_t>(std::max(1, a[2].as_int32())))));
    });
    vm.register_builtin("buffer_create_from_vertex_buffer_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        const VertexBuffer* vb = r->vertex_buffers().get_buffer(a[0].as_int32());
        const VertexFormat* fmt = vb ? r->vertex_buffers().get_format(vb->format_id) : nullptr;
        if (!vb || !fmt || fmt->stride == 0u) return RValue::make_real(-1.0);
        const std::size_t start_b = static_cast<std::size_t>(std::max(0, a[3].as_int32())) * fmt->stride;
        const std::size_t req_b = static_cast<std::size_t>(std::max(0, a[4].as_int32())) * fmt->stride;
        const std::size_t avail = (start_b < vb->bytes.size()) ? std::min(req_b, vb->bytes.size() - start_b) : 0u;
        return RValue::make_real(static_cast<double>(
            r->files().buffer_create_from_bytes(avail > 0u ? (vb->bytes.data() + start_b) : nullptr, avail,
                a[1].as_int32(), static_cast<std::size_t>(std::max(1, a[2].as_int32())))));
    });
    vm.register_builtin("buffer_copy_from_vertex_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_undefined();
        const VertexBuffer* vb = r->vertex_buffers().get_buffer(a[0].as_int32());
        const VertexFormat* fmt = vb ? r->vertex_buffers().get_format(vb->format_id) : nullptr;
        if (!vb || !fmt || fmt->stride == 0u) return RValue::make_undefined();
        const std::size_t start_b = static_cast<std::size_t>(std::max(0, a[1].as_int32())) * fmt->stride;
        const std::size_t req_b = static_cast<std::size_t>(std::max(0, a[2].as_int32())) * fmt->stride;
        const std::size_t avail = (start_b < vb->bytes.size()) ? std::min(req_b, vb->bytes.size() - start_b) : 0u;
        if (avail > 0u) {
            const std::size_t dst_off = static_cast<std::size_t>(std::max<std::int64_t>(0, a[4].as_int64()));
            (void)r->files().buffer_write_raw_bytes(a[3].as_int32(), dst_off, vb->bytes.data() + start_b, avail);
        }
        return RValue::make_undefined();
    });

    // Async buffer save/load (queues EvOther Async Save/Load subtype 72)
    vm.register_builtin("buffer_async_group_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().buffer_async_group_begin(a[0].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_async_group_option", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().buffer_async_group_option(a[0].to_gml_string(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_async_group_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        bool ok = false;
        const std::int32_t async_id = r->files().buffer_async_group_end(ok);
        r->queue_async_event(72, {
            {"id", RValue::make_real(static_cast<double>(async_id))},
            {"status", RValue::make_bool(ok)},
        });
        return RValue::make_real(static_cast<double>(async_id));
    });
    vm.register_builtin("buffer_save_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        bool ok = false;
        const std::int32_t async_id = r->files().buffer_save_async(
            a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64(), ok);
        r->queue_async_event(72, {
            {"id", RValue::make_real(static_cast<double>(async_id))},
            {"status", RValue::make_bool(ok)},
        });
        return RValue::make_real(static_cast<double>(async_id));
    });
    vm.register_builtin("buffer_load_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        bool ok = false;
        const std::int32_t async_id = r->files().buffer_load_async(
            a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64(), ok);
        r->queue_async_event(72, {
            {"id", RValue::make_real(static_cast<double>(async_id))},
            {"status", RValue::make_bool(ok)},
        });
        return RValue::make_real(static_cast<double>(async_id));
    });

    // Game save/load buffer
    vm.register_builtin("game_save_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 1u) {
            const std::vector<std::uint8_t> bytes = r->capture_save_bytes();
            const std::int32_t bid = a[0].as_int32();
            const std::size_t pos = static_cast<std::size_t>(std::max<std::int64_t>(0, r->files().buffer_tell(bid)));
            (void)r->files().buffer_write_raw_bytes(bid, pos, bytes.data(), bytes.size());
            (void)r->files().buffer_seek(bid, 0, static_cast<std::int64_t>(pos + bytes.size()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("game_load_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 1u) {
            const std::int32_t bid = a[0].as_int32();
            const auto* bytes = r->files().buffer_raw_bytes(bid);
            const std::size_t pos = static_cast<std::size_t>(std::max<std::int64_t>(0, r->files().buffer_tell(bid)));
            if (bytes != nullptr && pos < bytes->size()) {
                (void)r->queue_game_load_bytes(
                    std::vector<std::uint8_t>(bytes->begin() + static_cast<std::ptrdiff_t>(pos), bytes->end()));
            }
        }
        return RValue::make_undefined();
    });

    // Modern DS Map helpers
    vm.register_builtin("ds_map_keys_to_array", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = (n >= 2u && a[1].is_array()) ? a[1].v.arr : v.heap().alloc_array(0u, v.current_array_owner());
        RValue ret = (n >= 2u && a[1].is_array()) ? a[1] : RValue::make_array(arr);
        if (!r || n < 1u || !r->ds().exists(a[0].as_int32(), DsType::Map)) return ret;
        const std::int32_t mid = a[0].as_int32();
        RValue k = r->ds().map_find_first(mid);
        while (!k.is_undefined()) {
            arr->elements.push_back(k);
            k = r->ds().map_find_next(mid, k);
        }
        return ret;
    });
    vm.register_builtin("ds_map_values_to_array", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = (n >= 2u && a[1].is_array()) ? a[1].v.arr : v.heap().alloc_array(0u, v.current_array_owner());
        RValue ret = (n >= 2u && a[1].is_array()) ? a[1] : RValue::make_array(arr);
        if (!r || n < 1u || !r->ds().exists(a[0].as_int32(), DsType::Map)) return ret;
        const std::int32_t mid = a[0].as_int32();
        RValue k = r->ds().map_find_first(mid);
        while (!k.is_undefined()) {
            arr->elements.push_back(r->ds().map_find_value(mid, k));
            k = r->ds().map_find_next(mid, k);
        }
        return ret;
    });
    vm.register_builtin("ds_map_secure_save_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        std::string encoded = r->ds().encode_secure_map(a[0].as_int32());
        if (encoded.empty()) return RValue::make_real(-1.0);
        return RValue::make_real(r->files().buffer_write(a[1].as_int32(), 13, RValue::make_string(std::move(encoded))));
    });
    vm.register_builtin("ds_map_secure_load_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        const auto id = a[0].as_int32();
        const auto* bytes = r->files().buffer_raw_bytes(id);
        const auto pos = static_cast<std::size_t>(r->files().buffer_tell(id));
        if (!bytes || pos >= bytes->size()) return RValue::make_real(-1.0);
        const std::string_view file(reinterpret_cast<const char*>(bytes->data() + pos), bytes->size() - pos);
        std::size_t consumed = 0;
        const auto map = r->ds().decode_secure_map(file, &consumed);
        (void)r->files().buffer_seek(id, 0, static_cast<std::int64_t>(pos + consumed));
        return RValue::make_real(map);
    });

    // =========================================================================
    // 7. Audio Groups, Audio Buffers, Sync Groups & 3D Audio Getters
    // =========================================================================
    vm.register_builtin("audio_group_load", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_bool(false);
        const std::int32_t gid = a[0].as_int32();
        const bool ok = r->audio().audio_group_load(gid);
        if (ok) {
            r->queue_async_event(72, {
                {"type", RValue::make_string("audiogroup_load")},
                {"group_id", RValue::make_real(static_cast<double>(gid))},
            });
        }
        return RValue::make_bool(ok);
    });
    vm.register_builtin("audio_group_unload", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().audio_group_unload(a[0].as_int32()));
    });
    vm.register_builtin("audio_group_is_loaded", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().audio_group_is_loaded(a[0].as_int32()));
    });
    vm.register_builtin("audio_group_load_progress", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().audio_group_load_progress(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_group_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->audio().audio_group_name(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("audio_group_set_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->audio().audio_group_set_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_group_get_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().audio_group_get_gain(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_group_stop_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().audio_group_stop_all(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_group_get_assets", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto ids = (r && n >= 1u) ? r->audio().audio_group_get_assets(a[0].as_int32()) : std::vector<std::int32_t>{};
        RefArray* arr = v.heap().alloc_array(ids.size(), v.current_array_owner());
        for (std::size_t i = 0; i < ids.size(); ++i) arr->elements[i] = RValue::make_real(static_cast<double>(ids[i]));
        return RValue::make_array(arr);
    });

    vm.register_builtin("audio_create_buffer_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 6u) return RValue::make_real(-1.0);
        const auto* bytes = r->files().buffer_raw_bytes(a[0].as_int32());
        if (!bytes) return RValue::make_real(-1.0);
        const std::size_t off = static_cast<std::size_t>(std::max<std::int64_t>(0, a[3].as_int64()));
        const std::size_t len = static_cast<std::size_t>(std::max<std::int64_t>(0, a[4].as_int64()));
        const std::size_t avail = (off < bytes->size()) ? std::min(len, bytes->size() - off) : 0u;
        const int ch_enum = a[5].as_int32(); // audio_mono=0, audio_stereo=1, audio_3d=2
        const int channels = (ch_enum == 1) ? 2 : 1;
        return RValue::make_real(static_cast<double>(r->audio().create_buffer_sound(
            avail > 0u ? (bytes->data() + off) : nullptr, avail, a[1].as_int32(), a[2].as_int32(), channels)));
    });
    vm.register_builtin("audio_free_buffer_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().free_buffer_sound(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_create_play_queue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const int channels = (a[2].as_int32() == 1) ? 2 : 1;
        return RValue::make_real(static_cast<double>(r->audio().create_play_queue(a[0].as_int32(), a[1].as_int32(), channels)));
    });
    vm.register_builtin("audio_free_play_queue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().free_play_queue(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_queue_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        const auto* bytes = r->files().buffer_raw_bytes(a[1].as_int32());
        if (!bytes) return RValue::make_undefined();
        const std::size_t off = static_cast<std::size_t>(std::max<std::int64_t>(0, a[2].as_int64()));
        const std::size_t len = static_cast<std::size_t>(std::max<std::int64_t>(0, a[3].as_int64()));
        const std::size_t avail = (off < bytes->size()) ? std::min(len, bytes->size() - off) : 0u;
        if (avail > 0u) (void)r->audio().queue_sound(a[0].as_int32(), bytes->data() + off, avail);
        return RValue::make_undefined();
    });

    // Audio sync groups
    vm.register_builtin("audio_create_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->audio().create_sync_group(n >= 1u && a[0].as_bool())) : -1.0);
    });
    vm.register_builtin("audio_destroy_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().destroy_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_play_in_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->audio().play_in_sync_group(a[0].as_int32(), a[1].as_int32())) : -1.0);
    });
    vm.register_builtin("audio_start_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().start_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_stop_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().stop_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_pause_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().pause_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_resume_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().resume_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_sync_group_get_track_pos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->audio().sync_group_get_track_pos(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("audio_sync_group_is_playing", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sync_group_is_playing(a[0].as_int32()));
    });
    vm.register_builtin("audio_sync_group_is_paused", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sync_group_is_paused(a[0].as_int32()));
    });
    vm.register_builtin("audio_sync_group_debug", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // 3D Audio getters, listener masks & effects stubs
    vm.register_builtin("audio_emitter_get_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_gain(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_pitch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_pitch(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_emitter_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_x(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_y(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_z", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_z(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_vx", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_vx(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_vy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_vy(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_vz", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_vz(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_listener_mask(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_emitter_set_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().emitter_set_listener_mask(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_sound_get_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().sound_get_listener_mask(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_sound_set_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().sound_set_listener_mask(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_get_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->audio().get_default_listener_mask()) : 1.0);
    });
    vm.register_builtin("audio_set_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().set_default_listener_mask(static_cast<std::uint32_t>(a[0].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_get_listener_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(1.0);
    });
    vm.register_builtin("audio_get_listener_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        const std::int32_t mid = r->ds().map_create();
        r->ds().map_set(mid, RValue::make_string("name"), RValue::make_string("default"));
        r->ds().map_set(mid, RValue::make_string("mask"), RValue::make_real(1.0));
        r->ds().map_set(mid, RValue::make_string("index"), RValue::make_real(0.0));
        return RValue::make_real(static_cast<double>(mid));
    });
    vm.register_builtin("audio_listener_get_data", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        const AudioListenerState st = r->audio().get_listener_state();
        const std::int32_t mid = r->ds().map_create();
        r->ds().map_set(mid, RValue::make_string("x"), RValue::make_real(st.x));
        r->ds().map_set(mid, RValue::make_string("y"), RValue::make_real(st.y));
        r->ds().map_set(mid, RValue::make_string("z"), RValue::make_real(st.z));
        r->ds().map_set(mid, RValue::make_string("vx"), RValue::make_real(st.vx));
        r->ds().map_set(mid, RValue::make_string("vy"), RValue::make_real(st.vy));
        r->ds().map_set(mid, RValue::make_string("vz"), RValue::make_real(st.vz));
        r->ds().map_set(mid, RValue::make_string("lookat_x"), RValue::make_real(st.look_x));
        r->ds().map_set(mid, RValue::make_string("lookat_y"), RValue::make_real(st.look_y));
        r->ds().map_set(mid, RValue::make_string("lookat_z"), RValue::make_real(st.look_z));
        r->ds().map_set(mid, RValue::make_string("up_x"), RValue::make_real(st.up_x));
        r->ds().map_set(mid, RValue::make_string("up_y"), RValue::make_real(st.up_y));
        r->ds().map_set(mid, RValue::make_string("up_z"), RValue::make_real(st.up_z));
        return RValue::make_real(static_cast<double>(mid));
    });
    vm.register_builtin("audio_sound_is_playable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sound_is_playable(a[0].as_int32()));
    });
    vm.register_builtin("audio_system_is_available", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(true); });
    vm.register_builtin("audio_get_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().sound_get_kind(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("audio_debug", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("audio_effect_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        StructObject* so = v.heap().alloc_struct();
        so->set_var("type", n >= 1u ? a[0] : RValue::make_real(0.0));
        so->set_var("bypass", RValue::make_bool(false));
        if (n >= 2u && a[1].is_object()) {
            for (std::uint32_t vid : a[1].v.obj->var_order_ids()) {
                if (const RValue* fv = a[1].v.obj->find_own_var_id(vid)) so->set_var_id(vid, *fv);
            }
        }
        return RValue::make_object(so);
    });
    vm.register_builtin("audio_bus_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        StructObject* so = v.heap().alloc_struct();
        so->set_var("bypass", RValue::make_bool(false));
        so->set_var("gain", RValue::make_real(1.0));
        so->set_var("effects", RValue::make_array(v.heap().alloc_array(8u, v.current_array_owner())));
        return RValue::make_object(so);
    });
    vm.register_builtin("audio_emitter_bus", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("audio_emitter_get_bus", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // =========================================================================
    // 8. Modern String Functions (GMS 2022+)
    // =========================================================================
    vm.register_builtin("string_split", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 2u) return RValue::make_array(arr);
        const std::string src = a[0].to_gml_string();
        const std::string delim = a[1].to_gml_string();
        const bool remove_empty = (n >= 3u) && a[2].as_bool();
        const std::int32_t max_splits = (n >= 4u && !a[3].is_undefined()) ? a[3].as_int32() : -1;
        if (delim.empty()) {
            if (!src.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(src));
            return RValue::make_array(arr);
        }
        std::size_t pos = 0;
        std::int32_t splits = 0;
        while (true) {
            if (max_splits >= 0 && splits >= max_splits) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            const std::size_t found = src.find(delim, pos);
            if (found == std::string::npos) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            const std::string tok = src.substr(pos, found - pos);
            if (!tok.empty() || !remove_empty) {
                arr->elements.push_back(RValue::make_string(tok));
                ++splits;
            }
            pos = found + delim.size();
        }
        return RValue::make_array(arr);
    });

    vm.register_builtin("string_split_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 2u) return RValue::make_array(arr);
        const std::string src = a[0].to_gml_string();
        std::vector<std::string> delims;
        if (a[1].is_array()) {
            for (const RValue& d : a[1].v.arr->elements) {
                std::string ds = d.to_gml_string();
                if (!ds.empty()) delims.push_back(std::move(ds));
            }
        } else {
            std::string ds = a[1].to_gml_string();
            if (!ds.empty()) delims.push_back(std::move(ds));
        }
        const bool remove_empty = (n >= 3u) && a[2].as_bool();
        const std::int32_t max_splits = (n >= 4u && !a[3].is_undefined()) ? a[3].as_int32() : -1;
        if (delims.empty()) {
            if (!src.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(src));
            return RValue::make_array(arr);
        }
        std::size_t pos = 0;
        std::int32_t splits = 0;
        while (true) {
            if (max_splits >= 0 && splits >= max_splits) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            std::size_t best_pos = std::string::npos;
            std::size_t best_len = 0;
            for (const std::string& d : delims) {
                const std::size_t f = src.find(d, pos);
                if (f != std::string::npos && (f < best_pos || (f == best_pos && d.size() > best_len))) {
                    best_pos = f;
                    best_len = d.size();
                }
            }
            if (best_pos == std::string::npos) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            const std::string tok = src.substr(pos, best_pos - pos);
            if (!tok.empty() || !remove_empty) {
                arr->elements.push_back(RValue::make_string(tok));
                ++splits;
            }
            pos = best_pos + best_len;
        }
        return RValue::make_array(arr);
    });

    vm.register_builtin("string_join", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string sep = a[0].to_gml_string();
        std::string out;
        for (std::size_t i = 1u; i < n; ++i) {
            if (i > 1u) out += sep;
            out += a[i].to_gml_string();
        }
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_join_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[1].is_array()) return RValue::make_string("");
        const std::string sep = a[0].to_gml_string();
        const auto& elems = a[1].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        std::string out;
        for (std::int64_t k = 0; k < count; ++k) {
            if (k > 0) out += sep;
            out += elems[static_cast<std::size_t>(start + k * step)].to_gml_string();
        }
        return RValue::make_string(std::move(out));
    });

    vm.register_builtin("string_trim", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return string_trim_impl(a, n, true, true);
    });
    vm.register_builtin("string_trim_start", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return string_trim_impl(a, n, true, false);
    });
    vm.register_builtin("string_trim_end", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return string_trim_impl(a, n, false, true);
    });

    vm.register_builtin("string_starts_with", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_bool(false);
        return RValue::make_bool(a[0].to_gml_string().starts_with(a[1].to_gml_string()));
    });
    vm.register_builtin("string_ends_with", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_bool(false);
        return RValue::make_bool(a[0].to_gml_string().ends_with(a[1].to_gml_string()));
    });
    vm.register_builtin("string_concat", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        std::string out;
        for (std::size_t i = 0; i < n; ++i) out += a[i].to_gml_string();
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_concat_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_string("");
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        std::string out;
        for (std::int64_t k = 0; k < count; ++k) {
            out += elems[static_cast<std::size_t>(start + k * step)].to_gml_string();
        }
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_foreach", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_undefined();
        const std::string s = a[0].to_gml_string();
        std::vector<std::string> chars;
        std::size_t cur = 0;
        while (cur < s.size()) {
            const std::size_t prev = cur;
            (void)utf8_decode_next(s, cur);
            chars.emplace_back(s.data() + prev, cur - prev);
        }
        if (chars.empty()) return RValue::make_undefined();
        const std::int64_t len = static_cast<std::int64_t>(chars.size());
        std::int64_t pos1 = (n >= 3u && !a[2].is_undefined()) ? a[2].as_int64() : 1;
        if (pos1 < 0) pos1 = len + pos1 + 1;
        if (pos1 < 1) pos1 = 1;
        if (pos1 > len) return RValue::make_undefined();
        std::int64_t req = (n >= 4u && !a[3].is_undefined()) ? a[3].as_int64() : (len - pos1 + 1);
        const std::int64_t step = (req < 0) ? -1 : 1;
        const std::int64_t count = (req < 0) ? std::min(-req, pos1) : std::min(req, len - pos1 + 1);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx1 = pos1 + k * step;
            RValue cb_args[2] = {
                RValue::make_string(chars[static_cast<std::size_t>(idx1 - 1)]),
                RValue::make_real(static_cast<double>(idx1))
            };
            (void)invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("string_pos_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        const std::int32_t start1 = std::max(1, a[2].as_int32());
        std::size_t byte_off = 0, cp = 1;
        while (byte_off < str.size() && cp < static_cast<std::size_t>(start1)) {
            (void)utf8_decode_next(str, byte_off);
            ++cp;
        }
        const std::size_t found = str.find(sub, byte_off);
        if (found == std::string::npos) return RValue::make_real(0.0);
        std::size_t cur = 0, pos1 = 1;
        while (cur < found) { (void)utf8_decode_next(str, cur); ++pos1; }
        return RValue::make_real(static_cast<double>(pos1));
    });
    vm.register_builtin("string_last_pos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        const std::size_t found = str.rfind(sub);
        if (found == std::string::npos) return RValue::make_real(0.0);
        std::size_t cur = 0, pos1 = 1;
        while (cur < found) { (void)utf8_decode_next(str, cur); ++pos1; }
        return RValue::make_real(static_cast<double>(pos1));
    });
    vm.register_builtin("string_last_pos_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        const std::int32_t start1 = a[2].as_int32();
        if (start1 <= 0) return RValue::make_real(0.0);
        std::size_t byte_lim = 0, cp = 1;
        while (byte_lim < str.size() && cp < static_cast<std::size_t>(start1)) {
            (void)utf8_decode_next(str, byte_lim);
            ++cp;
        }
        const std::size_t found = str.rfind(sub, byte_lim);
        if (found == std::string::npos) return RValue::make_real(0.0);
        std::size_t cur = 0, pos1 = 1;
        while (cur < found) { (void)utf8_decode_next(str, cur); ++pos1; }
        return RValue::make_real(static_cast<double>(pos1));
    });
    vm.register_builtin("string_ord_at", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(-1.0);
        const std::string str = a[0].to_gml_string();
        const std::int32_t idx1 = a[1].as_int32();
        if (idx1 < 1) return RValue::make_real(-1.0);
        std::size_t cur = 0;
        std::int32_t cp_idx = 1;
        while (cur < str.size()) {
            const std::uint32_t cp = utf8_decode_next(str, cur);
            if (cp_idx == idx1) return RValue::make_real(static_cast<double>(cp));
            ++cp_idx;
        }
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("string_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string fmt = a[0].to_gml_string();
        if (n < 2u || !a[1].is_array()) return RValue::make_string(fmt);
        const auto& vals = a[1].v.arr->elements;
        std::string out;
        out.reserve(fmt.size());
        for (std::size_t i = 0; i < fmt.size(); ++i) {
            if (fmt[i] == '{') {
                if (i + 1u < fmt.size() && fmt[i + 1u] == '{') { out.push_back('{'); ++i; continue; }
                const std::size_t close = fmt.find('}', i + 1u);
                if (close != std::string::npos && close > i + 1u) {
                    bool all_digits = true;
                    std::size_t idx = 0;
                    for (std::size_t j = i + 1u; j < close; ++j) {
                        if (fmt[j] < '0' || fmt[j] > '9') { all_digits = false; break; }
                        idx = idx * 10u + static_cast<std::size_t>(fmt[j] - '0');
                    }
                    if (all_digits) {
                        if (idx < vals.size()) out += vals[idx].to_gml_string();
                        i = close;
                        continue;
                    }
                }
            } else if (fmt[i] == '}' && i + 1u < fmt.size() && fmt[i + 1u] == '}') {
                out.push_back('}'); ++i; continue;
            }
            out.push_back(fmt[i]);
        }
        return RValue::make_string(std::move(out));
    });

    // =========================================================================
    // 9. Collision Lists, Position & Instance Helpers
    // =========================================================================
    vm.register_builtin("collision_point_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(0.0);
        const double px = a[0].as_real(), py = a[1].as_real();
        const bool prec = a[3].as_bool();
        const InstanceObject* ignore = a[4].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[2], ignore, a[5].as_int32(), a[6].as_bool(), px, py,
            [&](const InstanceObject& inst) { return r->collision().point_collides_instance(px, py, inst, prec); });
    });
    vm.register_builtin("collision_rectangle_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[4], ignore, a[7].as_int32(), a[8].as_bool(),
            0.5 * (x1 + x2), 0.5 * (y1 + y2),
            [&](const InstanceObject& inst) { return r->collision().rect_collides_instance(x1, y1, x2, y2, inst, prec); });
    });
    vm.register_builtin("collision_circle_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(0.0);
        const double cx = a[0].as_real(), cy = a[1].as_real(), rad = a[2].as_real();
        const bool prec = a[4].as_bool();
        const InstanceObject* ignore = a[5].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[3], ignore, a[6].as_int32(), a[7].as_bool(), cx, cy,
            [&](const InstanceObject& inst) { return r->collision().circle_collides_instance(cx, cy, rad, inst, prec); });
    });
    vm.register_builtin("collision_ellipse_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[4], ignore, a[7].as_int32(), a[8].as_bool(),
            0.5 * (x1 + x2), 0.5 * (y1 + y2),
            [&](const InstanceObject& inst) { return r->collision().ellipse_collides_instance(x1, y1, x2, y2, inst, prec); });
    });
    vm.register_builtin("collision_line_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[4], ignore, a[7].as_int32(), a[8].as_bool(), x1, y1,
            [&](const InstanceObject& inst) { return r->collision().line_collides_instance(x1, y1, x2, y2, inst, prec); });
    });
    vm.register_builtin("instance_place_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* me = as_inst(self);
        if (!r || !me || n < 5u) return RValue::make_real(0.0);
        const double px = a[0].as_real(), py = a[1].as_real();
        return collect_collision_list(v, *r, a[2], me, a[3].as_int32(), a[4].as_bool(), px, py,
            [&](const InstanceObject& inst) { return r->collision().instances_collide(*me, px, py, inst, inst.x, inst.y, true); });
    });
    vm.register_builtin("instance_position_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(0.0);
        const double px = a[0].as_real(), py = a[1].as_real();
        return collect_collision_list(v, *r, a[2], nullptr, a[3].as_int32(), a[4].as_bool(), px, py,
            [&](const InstanceObject& inst) { return r->collision().point_collides_instance(px, py, inst, true); });
    });
    vm.register_builtin("position_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_undefined();
        const double px = a[0].as_real(), py = a[1].as_real();
        std::vector<InstanceObject*> hits;
        v.for_each_matching_instance(-3, [&](InstanceObject* inst) {
            if (r->collision().point_collides_instance(px, py, *inst, true)) hits.push_back(inst);
            return true;
        });
        for (InstanceObject* h : hits) (void)v.destroy_instance(h, true);
        return RValue::make_undefined();
    });
    vm.register_builtin("position_change", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        const double px = a[0].as_real(), py = a[1].as_real();
        const std::int32_t obj = a[2].as_int32();
        const bool perf = a[3].as_bool();
        std::vector<InstanceObject*> hits;
        v.for_each_matching_instance(-3, [&](InstanceObject* inst) {
            if (r->collision().point_collides_instance(px, py, *inst, true)) hits.push_back(inst);
            return true;
        });
        for (InstanceObject* h : hits) (void)v.change_instance(h, obj, perf);
        return RValue::make_undefined();
    });
    vm.register_builtin("instance_id_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-4.0);
        const std::int32_t target_idx = a[0].as_int32();
        std::int32_t cur = 0;
        for (const auto& inst : v.instances()) {
            if (!inst || !inst->active || inst->destroyed) continue;
            if (cur == target_idx) return RValue::make_real(static_cast<double>(inst->instance_id));
            ++cur;
        }
        return RValue::make_real(-4.0);
    });

    // =========================================================================
    // 10. Game Speed, Math, OS, Environment & Date/Timezone
    // =========================================================================
    vm.register_builtin("game_get_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const double fps = (v.room_speed() > 0.0) ? v.room_speed() : 60.0;
        const std::int32_t type = (n >= 1u) ? a[0].as_int32() : 0; // 0=fps, 1=microseconds
        return RValue::make_real((type == 1) ? (1000000.0 / fps) : fps);
    });
    vm.register_builtin("game_set_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u && a[0].as_real() > 0.0) {
            const double val = a[0].as_real();
            const std::int32_t type = a[1].as_int32();
            v.set_room_speed((type == 1) ? (1000000.0 / val) : val);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("randomise", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const std::uint32_t seed = static_cast<std::uint32_t>(std::random_device{}());
        if (r) r->set_rng_seed(seed);
        return RValue::make_real(static_cast<double>(seed));
    });
    vm.register_builtin("logn", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double base = a[0].as_real(), x = a[1].as_real();
        if (base <= 0.0 || base == 1.0 || x <= 0.0) return RValue::make_real(0.0);
        return RValue::make_real(std::log(x) / std::log(base));
    });
    vm.register_builtin("environment_get_variable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string name = a[0].to_gml_string();
#if defined(_MSC_VER)
        char* buf = nullptr;
        std::size_t len = 0;
        if (_dupenv_s(&buf, &len, name.c_str()) == 0 && buf != nullptr) {
            std::string res(buf);
            std::free(buf);
            return RValue::make_string(std::move(res));
        }
        return RValue::make_string("");
#else
        const char* val = std::getenv(name.c_str());
        return RValue::make_string(val ? val : "");
#endif
    });
    vm.register_builtin("exception_unhandled_handler", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("os_get_config", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("Default");
    });
    vm.register_builtin("os_get_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        const std::int32_t mid = r->ds().map_create();
        r->ds().map_set(mid, RValue::make_string("video_adapter_description"), RValue::make_string("OpenGL 3.3 Core"));
        return RValue::make_real(static_cast<double>(mid));
    });

    // Date and timezone settings
    vm.register_builtin("date_get_timezone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->timezone_mode()) : 0.0);
    });
    vm.register_builtin("date_set_timezone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->set_timezone_mode(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("date_get_week", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>((p.day_of_year - 1) / 7));
    });
    vm.register_builtin("date_get_day_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_datetime(a[0].as_real()).day_of_year) : 1.0);
    });
    vm.register_builtin("date_get_hour_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>((p.day_of_year - 1) * 24 + p.hour));
    });
    vm.register_builtin("date_get_minute_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>(((p.day_of_year - 1) * 24 + p.hour) * 60 + p.minute));
    });
    vm.register_builtin("date_get_second_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>((((p.day_of_year - 1) * 24 + p.hour) * 60 + p.minute) * 60 + p.second));
    });
    vm.register_builtin("date_is_today", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_bool(false);
        auto* r = rt(v);
        const std::tm now = current_tm_for_tz(r ? r->timezone_mode() : 0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_bool(p.year == now.tm_year + 1900 && p.month == now.tm_mon + 1 && p.day == now.tm_mday);
    });
    vm.register_builtin("date_leap_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && is_leap_year_int(split_datetime(a[0].as_real()).year));
    });
    vm.register_builtin("date_days_in_month", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>(days_in_month_int(p.year, p.month)));
    });
    vm.register_builtin("date_days_in_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(365.0);
        return RValue::make_real(is_leap_year_int(split_datetime(a[0].as_real()).year) ? 366.0 : 365.0);
    });
    vm.register_builtin("date_compare_date", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double d1 = std::floor(a[0].as_real()), d2 = std::floor(a[1].as_real());
        return RValue::make_real((d1 < d2) ? -1.0 : ((d1 > d2) ? 1.0 : 0.0));
    });
    vm.register_builtin("date_compare_time", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double t1 = a[0].as_real() - std::floor(a[0].as_real());
        const double t2 = a[1].as_real() - std::floor(a[1].as_real());
        const double d = t1 - t2;
        return RValue::make_real(std::abs(d) < (0.5 / 86400.0) ? 0.0 : (d < 0.0 ? -1.0 : 1.0));
    });
    vm.register_builtin("date_valid_datetime", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_bool(false);
        const int y = a[0].as_int32(), m = a[1].as_int32(), d = a[2].as_int32();
        const int h = a[3].as_int32(), mi = a[4].as_int32(), s = a[5].as_int32();
        return RValue::make_bool(
            m >= 1 && m <= 12 && d >= 1 && d <= days_in_month_int(y, m) &&
            h >= 0 && h < 24 && mi >= 0 && mi < 60 && s >= 0 && s < 60);
    });
    vm.register_builtin("date_date_of", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::floor(a[0].as_real()) : 0.0);
    });
    vm.register_builtin("date_time_of", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? (a[0].as_real() - std::floor(a[0].as_real())) : 0.0);
    });
    vm.register_builtin("date_inc_second", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() / 86400.0) : 0.0);
    });
    vm.register_builtin("date_inc_minute", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() / 1440.0) : 0.0);
    });
    vm.register_builtin("date_inc_hour", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() / 24.0) : 0.0);
    });
    vm.register_builtin("date_inc_day", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real()) : 0.0);
    });
    vm.register_builtin("date_inc_week", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() * 7.0) : 0.0);
    });
    vm.register_builtin("date_inc_month", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        DateParts p = split_datetime(a[0].as_real());
        int total_m = (p.year * 12 + (p.month - 1)) + a[1].as_int32();
        int ny = total_m / 12;
        int nm = total_m % 12;
        if (nm < 0) { nm += 12; --ny; }
        nm += 1;
        const int nd = std::min(p.day, days_in_month_int(ny, nm));
        return RValue::make_real(make_datetime(ny, nm, nd, p.hour, p.minute, p.second));
    });
    vm.register_builtin("date_inc_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        DateParts p = split_datetime(a[0].as_real());
        const int ny = p.year + a[1].as_int32();
        const int nd = std::min(p.day, days_in_month_int(ny, p.month));
        return RValue::make_real(make_datetime(ny, p.month, nd, p.hour, p.minute, p.second));
    });

    // =========================================================================
    // 11. Display, window, gamepad, and networking
    // =========================================================================
    auto fn_gui_max = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r) return RValue::make_undefined();
        const double xs = (n >= 1u && a[0].as_real() > 0.0) ? a[0].as_real() : 1.0;
        const double ys = (n >= 2u && a[1].as_real() > 0.0) ? a[1].as_real() : xs;
        const int ww = (r->window_bridge().get_width) ? r->window_bridge().get_width() : static_cast<int>(v.room_width());
        const int wh = (r->window_bridge().get_height) ? r->window_bridge().get_height() : static_cast<int>(v.room_height());
        r->set_gui_size(static_cast<double>(ww) / xs, static_cast<double>(wh) / ys);
        return RValue::make_undefined();
    };
    vm.register_builtin("display_set_gui_maximize", fn_gui_max);
    vm.register_builtin("display_set_gui_maximise", fn_gui_max);
    vm.register_builtin("display_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(0.0);
        const int wx = r->window_bridge().get_x ? r->window_bridge().get_x() : 0;
        return RValue::make_real(static_cast<double>(wx) + static_cast<double>(r->input().window_mouse_x()));
    });
    vm.register_builtin("display_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(0.0);
        const int wy = r->window_bridge().get_y ? r->window_bridge().get_y() : 0;
        return RValue::make_real(static_cast<double>(wy) + static_cast<double>(r->input().window_mouse_y()));
    });
    vm.register_builtin("display_mouse_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("application_get_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const int ww = (r && r->window_bridge().get_width) ? r->window_bridge().get_width() : static_cast<int>(v.room_width());
        const int wh = (r && r->window_bridge().get_height) ? r->window_bridge().get_height() : static_cast<int>(v.room_height());
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        arr->elements[0] = RValue::make_real(0.0);
        arr->elements[1] = RValue::make_real(0.0);
        arr->elements[2] = RValue::make_real(static_cast<double>(ww));
        arr->elements[3] = RValue::make_real(static_cast<double>(wh));
        return RValue::make_array(arr);
    });

    vm.register_builtin("window_set_rectangle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            if (r->window_bridge().set_position) r->window_bridge().set_position(a[0].as_int32(), a[1].as_int32());
            if (r->window_bridge().set_size) r->window_bridge().set_size(a[2].as_int32(), a[3].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("window_mouse_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().on_mouse_move(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("window_mouse_get_delta_x", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("window_mouse_get_delta_y", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("window_views_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_x() : 0.0);
    });
    vm.register_builtin("window_views_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_y() : 0.0);
    });
    vm.register_builtin("window_view_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_x() : 0.0);
    });
    vm.register_builtin("window_view_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_y() : 0.0);
    });
    vm.register_builtin("window_handle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_ptr(nullptr); });
    auto fn_win_get_col = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); };
    vm.register_builtin("window_get_color", fn_win_get_col);
    vm.register_builtin("window_get_colour", fn_win_get_col);
    vm.register_builtin("window_get_cursor", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("window_set_min_width", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("window_set_min_height", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("window_set_max_width", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("window_set_max_height", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // Gamepad extensions
    vm.register_builtin("gamepad_enumerate", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("gamepad_get_guid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32())) {
            return RValue::make_string("00000000000000000000000000000000");
        }
        return RValue::make_string("none");
    });
    vm.register_builtin("gamepad_hat_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("gamepad_hat_value", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });

    // HTTP and networking
    vm.register_builtin("http_request", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        const std::string url = a[0].to_gml_string();
        const std::string method = a[1].to_gml_string();
        auto hdrs = a[2].is_numeric() ? read_headers_ds_map(*r, a[2].as_int32())
                                      : std::vector<std::pair<std::string, std::string>>{};
        std::vector<std::uint8_t> body;
        if (a[3].is_string()) {
            const std::string s = a[3].to_gml_string();
            body.assign(s.begin(), s.end());
        } else if (a[3].is_numeric()) {
            if (const auto* raw = r->files().buffer_raw_bytes(a[3].as_int32())) {
                body = *raw;
            }
        }
        return RValue::make_real(static_cast<double>(
            r->net().http_request(url, method, std::move(hdrs), std::move(body))));
    });
    vm.register_builtin("network_create_socket", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->net().create_socket(a[0].as_int32())));
    });
    vm.register_builtin("network_create_socket_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->net().create_socket(a[0].as_int32(), a[1].as_int32())));
    });
    vm.register_builtin("network_create_server", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().create_server(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), false)));
    });
    vm.register_builtin("network_create_server_raw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().create_server(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), true)));
    });
    vm.register_builtin("network_connect", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), false, false)));
    });
    vm.register_builtin("network_connect_raw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), true, false)));
    });
    vm.register_builtin("network_connect_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), false, true)));
    });
    vm.register_builtin("network_connect_raw_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), true, true)));
    });
    vm.register_builtin("network_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->net().destroy_socket(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("network_send_packet", bi_network_send_tcp<false>);
    vm.register_builtin("network_send_raw", bi_network_send_tcp<true>);
    vm.register_builtin("network_send_udp", bi_network_send_udp<false, false>);
    vm.register_builtin("network_send_udp_raw", bi_network_send_udp<true, false>);
    vm.register_builtin("network_send_broadcast", bi_network_send_udp<false, true>);
    vm.register_builtin("network_set_config", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->net().set_config(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("network_set_timeout", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->net().set_timeout(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("network_resolve", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 1u) ? r->net().resolve(a[0].to_gml_string()) : "");
    });
}

void register_physics_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // -----------------------------------------------------------------------
    // Built-in phy_* instance variables
    // -----------------------------------------------------------------------
    auto reg_inst_var = [&](std::string_view name, BuiltinVarGetFn g, BuiltinVarSetFn s) {
        vm.register_builtin_var(name, g, s, true);
    };

    reg_inst_var("phy_position_xprevious",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_position_xprevious(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_position_yprevious",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_position_yprevious(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_speed",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_speed(inst->instance_id, r->target_fps()));
            return true;
        }, nullptr);

    reg_inst_var("phy_bullet",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_bullet(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_bullet(inst->instance_id, val.as_bool());
            return true;
        });

    reg_inst_var("phy_mass",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_mass(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_inertia",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_inertia(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_com_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_com_x(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_com_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_com_y(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_dynamic",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_dynamic(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_kinematic",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_kinematic(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_sleeping",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_sleeping(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_collision_points",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            out = RValue::make_real(st ? static_cast<double>(st->point_count) : 0.0);
            return true;
        }, nullptr);

    reg_inst_var("phy_collision_x",
        [](Vm& v, YYObjectBase* t, std::int32_t idx, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            if (!st || st->col_x.empty()) { out = RValue::make_real(0.0); return true; }
            const std::size_t i = (idx >= 0 && static_cast<std::size_t>(idx) < st->col_x.size()) ? static_cast<std::size_t>(idx) : 0u;
            out = RValue::make_real(st->col_x[i]);
            return true;
        }, nullptr);

    reg_inst_var("phy_collision_y",
        [](Vm& v, YYObjectBase* t, std::int32_t idx, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            if (!st || st->col_y.empty()) { out = RValue::make_real(0.0); return true; }
            const std::size_t i = (idx >= 0 && static_cast<std::size_t>(idx) < st->col_y.size()) ? static_cast<std::size_t>(idx) : 0u;
            out = RValue::make_real(st->col_y[i]);
            return true;
        }, nullptr);

    reg_inst_var("phy_col_normal_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            out = RValue::make_real(st ? st->normal_x : 0.0);
            return true;
        }, nullptr);

    reg_inst_var("phy_col_normal_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            out = RValue::make_real(st ? st->normal_y : 0.0);
            return true;
        }, nullptr);

    // -----------------------------------------------------------------------
    // World functions
    // -----------------------------------------------------------------------

    vm.register_builtin("physics_world_draw_debug", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() != nullptr) {
            const std::uint32_t flags = (n >= 1u) ? static_cast<std::uint32_t>(a[0].as_int32()) : (kPhyDebugRenderShape | kPhyDebugRenderJoint);
            r->physics().draw_world_debug(*r->renderer(), flags);
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_pause_enable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().set_paused(a[0].as_bool());
        return RValue::make_real(0.0);
    });

    // -----------------------------------------------------------------------
    // Fixture functions
    // -----------------------------------------------------------------------

    vm.register_builtin("physics_fixture_set_circle_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                fd->shape_kind = PhysicsShapeKind::Circle;
                fd->radius = static_cast<float>(a[1].as_real()) * r->physics().pixel_to_meter();
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_box_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                const float s = r->physics().pixel_to_meter();
                fd->shape_kind = PhysicsShapeKind::Box;
                fd->half_w = static_cast<float>(a[1].as_real()) * s;
                fd->half_h = static_cast<float>(a[2].as_real()) * s;
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_edge_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                const float s = r->physics().pixel_to_meter();
                fd->shape_kind = PhysicsShapeKind::Edge;
                fd->edge_x1 = static_cast<float>(a[1].as_real()) * s;
                fd->edge_y1 = static_cast<float>(a[2].as_real()) * s;
                fd->edge_x2 = static_cast<float>(a[3].as_real()) * s;
                fd->edge_y2 = static_cast<float>(a[4].as_real()) * s;
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_polygon_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                fd->shape_kind = PhysicsShapeKind::Polygon;
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_chain_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                fd->shape_kind = PhysicsShapeKind::Chain;
                fd->chain_loop = a[1].as_bool();
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_add_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                const float s = r->physics().pixel_to_meter();
                fd->points.push_back(Vec2f{static_cast<float>(a[1].as_real()) * s, static_cast<float>(a[2].as_real()) * s});
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_density", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->density = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_friction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->friction = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_restitution", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->restitution = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_linear_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->linear_damping = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_angular_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->angular_damping = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_collision_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->collision_group = static_cast<std::int16_t>(a[1].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_sensor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->is_sensor = a[1].as_bool();
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_awake", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->awake = a[1].as_bool();
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_kinematic", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->kinematic = (n < 2u || a[1].as_bool());
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_bind_ext", bi_physics_fixture_bind);

    vm.register_builtin("physics_remove_fixture", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(0.0);
        const std::int32_t target = a[0].as_int32();
        const std::int32_t bound_id = a[1].as_int32();
        for_each_target_instance(v, self, target, [&](InstanceObject& inst) {
            r->physics().remove_bound_fixture(inst.instance_id, bound_id);
        });
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_get_density", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_real((r && inst && n >= 1u) ? r->physics().get_fixture_density(inst->instance_id, a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_get_friction", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_real((r && inst && n >= 1u) ? r->physics().get_fixture_friction(inst->instance_id, a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_get_restitution", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_real((r && inst && n >= 1u) ? r->physics().get_fixture_restitution(inst->instance_id, a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_set_density", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self)) r->physics().set_fixture_density(inst->instance_id, a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_set_friction", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self)) r->physics().set_fixture_friction(inst->instance_id, a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_set_restitution", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self)) r->physics().set_fixture_restitution(inst->instance_id, a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });

    // -----------------------------------------------------------------------
    // Forces, impulses, mass, overlap, debug
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_apply_torque", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) if (auto* inst = as_inst(self))
            r->physics().apply_torque(inst->instance_id, static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_angular_impulse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) if (auto* inst = as_inst(self))
            r->physics().apply_angular_impulse(inst->instance_id, static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_mass_properties", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().set_mass_properties(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                             static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_draw_debug", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer() != nullptr) if (auto* inst = as_inst(self))
            r->physics().draw_instance_debug(*r->renderer(), inst->instance_id);
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_test_overlap", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (!r || !inst || n < 4u) return RValue::make_bool(false);
        const float x = static_cast<float>(a[0].as_real());
        const float y = static_cast<float>(a[1].as_real());
        const float ang = static_cast<float>(a[2].as_real());
        const std::int32_t target = a[3].as_int32();
        bool hit = false;
        for_each_target_instance(v, self, target, [&](InstanceObject& other) {
            if (!hit && r->physics().test_overlap(inst->instance_id, other.instance_id, x, y, ang)) {
                hit = true;
            }
        });
        return RValue::make_bool(hit);
    });

    // -----------------------------------------------------------------------
    // Joints
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_joint_distance_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_distance_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            a[6].as_bool())));
    });
    vm.register_builtin("physics_joint_rope_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_rope_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), a[7].as_bool())));
    });
    vm.register_builtin("physics_joint_revolute_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 11u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_revolute_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            a[6].as_bool(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            a[9].as_bool(), a[10].as_bool())));
    });
    vm.register_builtin("physics_joint_prismatic_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 13u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_prismatic_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            a[8].as_bool(), static_cast<float>(a[9].as_real()), static_cast<float>(a[10].as_real()),
            a[11].as_bool(), a[12].as_bool())));
    });
    vm.register_builtin("physics_joint_pulley_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 12u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_pulley_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            static_cast<float>(a[8].as_real()), static_cast<float>(a[9].as_real()),
            static_cast<float>(a[10].as_real()), a[11].as_bool())));
    });
    vm.register_builtin("physics_joint_wheel_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 12u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_wheel_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            a[6].as_bool(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            static_cast<float>(a[9].as_real()), static_cast<float>(a[10].as_real()), a[11].as_bool())));
    });
    vm.register_builtin("physics_joint_weld_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_weld_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), a[7].as_bool())));
    });
    vm.register_builtin("physics_joint_friction_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_friction_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), a[6].as_bool())));
    });
    vm.register_builtin("physics_joint_gear_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_gear_joint(
            a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), static_cast<float>(a[4].as_real()))));
    });
    vm.register_builtin("physics_joint_enable_motor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().joint_enable_motor(a[0].as_int32(), a[1].as_bool());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_joint_get_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 2u) ? r->physics().joint_get_value(a[0].as_int32(), a[1].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_joint_set_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->physics().joint_set_value(a[0].as_int32(), a[1].as_int32(), a[2].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_joint_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().joint_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });

    // -----------------------------------------------------------------------
    // Physics particle functions
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_particle_set_radius", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_radius(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_radius", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_radius()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_density", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_density(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_density", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_density()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_damping(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_damping()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_gravity_scale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_gravity_scale(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_gravity_scale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_gravity_scale()) : 1.0);
    });
    vm.register_builtin("physics_particle_set_max_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_max_count(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_max_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_max_count()) : 0.0);
    });
    vm.register_builtin("physics_particle_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().particle_create(
            static_cast<std::uint32_t>(a[0].as_int32()),
            static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<std::uint32_t>(a[5].as_int32()), static_cast<float>(a[6].as_real()),
            static_cast<std::uint32_t>(a[7].as_int32()))));
    });
    vm.register_builtin("physics_particle_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_delete_region_circle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->physics().particle_delete_region_circle(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_delete_region_box", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->physics().particle_delete_region_box(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                                    static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_delete_region_poly", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        std::vector<Vec2f> poly;
        if (a[0].is_array()) {
            const RefArray* arr = a[0].v.arr;
            for (std::size_t i = 0; i + 1u < arr->length(); i += 2u) {
                poly.push_back(Vec2f{static_cast<float>(arr->get(i).as_real()), static_cast<float>(arr->get(i + 1u).as_real())});
            }
        } else if (n >= 2u) {
            const std::int32_t list_id = a[0].as_int32();
            const std::int32_t sz = r->ds().list_size(list_id);
            for (std::int32_t i = 0; i + 1 < sz; i += 2) {
                poly.push_back(Vec2f{static_cast<float>(r->ds().list_find_value(list_id, i).as_real()),
                                     static_cast<float>(r->ds().list_find_value(list_id, i + 1).as_real())});
            }
        }
        r->physics().particle_delete_region_poly(poly);
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_count()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_set_flags(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int32()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_set_category_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_set_category_flags(static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_set_group_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_set_group_flags(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int32()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_group_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->physics().particle_get_group_flags(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("physics_particle_group_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 12u) {
            r->physics().particle_group_begin(
                static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
                static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
                static_cast<std::uint32_t>(a[8].as_int32()), static_cast<float>(a[9].as_real()),
                static_cast<float>(a[10].as_real()), static_cast<std::uint32_t>(a[11].as_int32()));
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_circle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_group_circle(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_box", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_group_box(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_polygon", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->physics().particle_group_polygon();
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_add_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_group_add_point(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_group_end()) : -1.0);
    });
    vm.register_builtin("physics_particle_group_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_group_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_join", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_group_join(a[0].as_int32(), a[1].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->physics().particle_group_count(a[0].as_int32())) : 0.0);
    });
    auto reg_group_stat = [&]<int Which>(const char* name) {
        vm.register_builtin(name, [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
            auto* r = rt(v);
            if (!r || n < 1u) return RValue::make_real(0.0);
            float x = 0, y = 0, vx = 0, vy = 0, m = 0;
            r->physics().particle_group_stats(a[0].as_int32(), x, y, vx, vy, m);
            if constexpr (Which == 0) return RValue::make_real(x);
            else if constexpr (Which == 1) return RValue::make_real(y);
            else if constexpr (Which == 2) return RValue::make_real(vx);
            else if constexpr (Which == 3) return RValue::make_real(vy);
            else if constexpr (Which == 4) return RValue::make_real(m);
            else return RValue::make_real(0.0);
        });
    };
    reg_group_stat.operator()<0>("physics_particle_group_get_x");
    reg_group_stat.operator()<1>("physics_particle_group_get_y");
    reg_group_stat.operator()<0>("physics_particle_group_get_centre_x");
    reg_group_stat.operator()<1>("physics_particle_group_get_centre_y");
    reg_group_stat.operator()<2>("physics_particle_group_get_vel_x");
    reg_group_stat.operator()<3>("physics_particle_group_get_vel_y");
    reg_group_stat.operator()<4>("physics_particle_group_get_mass");
    reg_group_stat.operator()<5>("physics_particle_group_get_inertia");
    reg_group_stat.operator()<5>("physics_particle_group_get_angle");
    reg_group_stat.operator()<5>("physics_particle_group_get_ang_vel");

    vm.register_builtin("physics_particle_get_data", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(0.0);
        const std::int32_t buf = a[0].as_int32();
        const auto cursor = r->files().buffer_tell(buf);
        const std::uint32_t flags = static_cast<std::uint32_t>(a[1].as_int32());
        int written = 0;
        for (const PhysicsParticle& p : r->physics().particles()) {
            if (!p.alive) continue;
            write_particle_data_to_buffer(r->files(), buf, p, flags);
            ++written;
        }
        r->files().buffer_seek(buf, 0, cursor);
        return RValue::make_real(static_cast<double>(written));
    });
    vm.register_builtin("physics_particle_get_data_particle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        const std::int32_t pid = a[0].as_int32();
        const std::int32_t buf = a[1].as_int32();
        const auto cursor = r->files().buffer_tell(buf);
        const std::uint32_t flags = static_cast<std::uint32_t>(a[2].as_int32());
        for (const PhysicsParticle& p : r->physics().particles()) {
            if (p.alive && p.id == pid) {
                write_particle_data_to_buffer(r->files(), buf, p, flags);
                r->files().buffer_seek(buf, 0, cursor);
                return RValue::make_real(1.0);
            }
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_get_data", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        const std::int32_t gid = a[0].as_int32();
        const std::int32_t buf = a[1].as_int32();
        const auto cursor = r->files().buffer_tell(buf);
        const std::uint32_t flags = static_cast<std::uint32_t>(a[2].as_int32());
        int written = 0;
        for (const PhysicsParticle& p : r->physics().particles()) {
            if (p.alive && p.group_id == gid) {
                write_particle_data_to_buffer(r->files(), buf, p, flags);
                ++written;
            }
        }
        r->files().buffer_seek(buf, 0, cursor);
        return RValue::make_real(static_cast<double>(written));
    });
    vm.register_builtin("physics_particle_draw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 4u) return RValue::make_real(0.0);
        r->physics().particle_draw(*r->renderer(),
            static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()),
            a[2].as_int32(), a[3].as_int32(), 1.0f, 1.0f, 0.0f, 0xFFFFFFu, 1.0f, false);
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_draw_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 9u) return RValue::make_real(0.0);
        r->physics().particle_draw(*r->renderer(),
            static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()),
            a[2].as_int32(), a[3].as_int32(),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()),
            static_cast<std::uint32_t>(a[7].as_int32()), static_cast<float>(a[8].as_real()), true);
        return RValue::make_real(0.0);
    });
}

void register_sequence_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // Animation Curves (animcurve_*)
    // =========================================================================
    vm.register_builtin("animcurve_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        StructObject* st = r->sequences().animcurve_get(v, a[0]);
        return st ? RValue::make_object(st) : RValue::make_undefined();
    });
    vm.register_builtin("animcurve_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_undefined();
        StructObject* st = r->sequences().animcurve_create(v);
        return st ? RValue::make_object(st) : RValue::make_undefined();
    });
    vm.register_builtin("animcurve_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->sequences().animcurve_destroy(a[0]);
        return RValue::make_undefined();
    });
    vm.register_builtin("animcurve_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->sequences().animcurve_exists(a[0]));
    });
    vm.register_builtin("animcurve_get_channel_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->sequences().animcurve_get_channel_index(v, a[0], a[1].to_gml_string())));
    });
    vm.register_builtin("animcurve_get_channel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_undefined();
        return r->sequences().animcurve_get_channel(v, a[0], a[1]);
    });
    vm.register_builtin("animcurve_channel_evaluate", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_object() || a[0].as_object()->object_kind() != ObjectKind::Struct) {
            return RValue::make_real(0.0);
        }
        const auto* ch = static_cast<const StructObject*>(a[0].as_object());
        return RValue::make_real(SequenceManager::animcurve_channel_evaluate(ch, a[1].as_real()));
    });
    vm.register_builtin("animcurve_channel_new", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_object(SequenceManager::animcurve_channel_new(v));
    });
    vm.register_builtin("animcurve_point_new", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_object(SequenceManager::animcurve_point_new(v));
    });

    // =========================================================================
    // Sequences (sequence_*)
    // =========================================================================
    vm.register_builtin("sequence_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        StructObject* st = r->sequences().sequence_get(v, a[0]);
        return st ? RValue::make_object(st) : RValue::make_undefined();
    });
    vm.register_builtin("sequence_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_undefined();
        StructObject* st = r->sequences().sequence_create(v);
        return st ? RValue::make_object(st) : RValue::make_undefined();
    });
    vm.register_builtin("sequence_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->sequences().sequence_destroy(a[0]);
        return RValue::make_undefined();
    });
    vm.register_builtin("sequence_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->sequences().sequence_exists(a[0]));
    });
    vm.register_builtin("sequence_get_objects", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
        return r->sequences().sequence_get_objects(v, a[0]);
    });
    vm.register_builtin("sequence_instance_override_object", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        RuntimeSequenceInstance* sinst = nullptr;
        if (a[0].is_object() && a[0].as_object()->object_kind() == ObjectKind::Struct) {
            sinst = r->sequences().find_by_instance_struct(static_cast<const StructObject*>(a[0].as_object()));
        } else {
            sinst = resolve_seq_elem(r, a[0].as_int32());
        }
        if (sinst) {
            r->sequences().override_object(*sinst, a[1].as_int32(), a[2].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("sequence_track_new", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const std::int32_t tt = (n >= 1u) ? a[0].as_int32() : kSeqTrackReal;
        return RValue::make_object(SequenceManager::sequence_track_new(v, tt));
    });
    vm.register_builtin("sequence_keyframe_new", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const std::int32_t tt = (n >= 1u) ? a[0].as_int32() : kSeqTrackReal;
        return RValue::make_object(SequenceManager::sequence_keyframe_new(v, tt));
    });
    vm.register_builtin("sequence_keyframedata_new", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const std::int32_t tt = (n >= 1u) ? a[0].as_int32() : kSeqTrackReal;
        return RValue::make_object(SequenceManager::sequence_keyframedata_new(v, tt));
    });
    vm.register_builtin("sequence_keyframestore_new", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const std::int32_t tt = (n >= 1u) ? a[0].as_int32() : kSeqTrackReal;
        return RValue::make_array(SequenceManager::sequence_keyframestore_new(v, tt));
    });

    // =========================================================================
    // Layer Sequences (layer_sequence_*)
    // =========================================================================
    vm.register_builtin("layer_sequence_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
        if (lid < 0) return RValue::make_real(-1.0);
        const std::int32_t eid = r->target_layers().create_sequence_element(lid, -1);
        if (eid < 0) return RValue::make_real(-1.0);
        const std::int32_t sid = r->sequences().create_instance(v, lid, eid, a[1].as_real(), a[2].as_real(), a[3]);
        if (sid < 0) {
            r->target_layers().element_destroy(eid);
            return RValue::make_real(-1.0);
        }
        if (auto* si = r->sequences().get_instance(sid); si && r->layer_target_room() >= 0) {
            si->room_index = r->layer_target_room();
        }
        if (auto* el = r->target_layers().get_element_mut(eid)) {
            el->seq_inst_id = sid;
        }
        return RValue::make_real(static_cast<double>(eid));
    });
    vm.register_builtin("layer_sequence_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const std::int32_t eid = a[0].as_int32();
        if (const auto* el = r->target_layers().get_element(eid); el && el->type == LayerElementType::Sequence) {
            r->sequences().destroy_instance(el->seq_inst_id);
        }
        r->target_layers().element_destroy(eid);
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const auto* el = r->target_layers().get_element(a[1].as_int32());
        return RValue::make_bool(el && el->type == LayerElementType::Sequence &&
                                 el->layer_id == r->target_layers().resolve_layer_arg(a[0]) &&
                                 r->sequences().get_instance(el->seq_inst_id) != nullptr);
    });
    vm.register_builtin("layer_sequence_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) si->x = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) si->y = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) si->xscale = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) si->yscale = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_angle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) si->angle = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_headpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) {
            si->headpos = a[1].as_real();
            si->finished = false;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_headdir", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) {
            si->headdir = (a[1].as_real() < 0.0) ? -1.0 : 1.0;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_speedscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 2u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) si->speedscale = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_pause", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) si->paused = true;
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_play", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr) {
            si->paused = false;
            si->finished = false;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->x : 0.0);
    });
    vm.register_builtin("layer_sequence_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->y : 0.0);
    });
    vm.register_builtin("layer_sequence_get_xscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->xscale : 1.0);
    });
    vm.register_builtin("layer_sequence_get_yscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->yscale : 1.0);
    });
    vm.register_builtin("layer_sequence_get_angle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->angle : 0.0);
    });
    vm.register_builtin("layer_sequence_get_headpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->headpos : 0.0);
    });
    vm.register_builtin("layer_sequence_get_headdir", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->headdir : 1.0);
    });
    vm.register_builtin("layer_sequence_get_speedscale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_real(si ? si->speedscale : 1.0);
    });
    vm.register_builtin("layer_sequence_get_length", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* si = (r && n >= 1u) ? resolve_seq_elem(r, a[0].as_int32()) : nullptr;
        return RValue::make_real((r && si) ? r->sequences().get_sequence_length(*si) : 0.0);
    });
    vm.register_builtin("layer_sequence_get_sequence", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        if (!si) return RValue::make_real(-1.0);
        if (si->sequence_id >= 0) return RValue::make_real(static_cast<double>(si->sequence_id));
        return si->sequence_struct ? RValue::make_object(si->sequence_struct.get()) : RValue::make_real(-1.0);
    });
    vm.register_builtin("layer_sequence_get_instance", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return (si && si->instance_struct) ? RValue::make_object(si->instance_struct.get()) : RValue::make_undefined();
    });
    vm.register_builtin("layer_sequence_is_paused", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_bool(si ? si->paused : false);
    });
    vm.register_builtin("layer_sequence_is_finished", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* si = (n >= 1u) ? resolve_seq_elem(rt(v), a[0].as_int32()) : nullptr;
        return RValue::make_bool(si ? si->finished : true);
    });

    // =========================================================================
    // Layer Text Elements (layer_text_*)
    // =========================================================================
    vm.register_builtin("layer_text_get_id", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->target_layers().find_element_by_name(r->target_layers().resolve_layer_arg(a[0]), a[1].to_gml_string())));
    });
    vm.register_builtin("layer_text_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
        if (lid < 0) return RValue::make_real(-1.0);
        LayerTextAsset t{};
        t.x = a[1].as_int32();
        t.y = a[2].as_int32();
        t.font_index = a[3].as_int32();
        t.text = a[4].to_gml_string();
        return RValue::make_real(static_cast<double>(r->target_layers().create_text_element(lid, t)));
    });
    vm.register_builtin("layer_text_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->target_layers().element_destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_text_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const auto* el = r->target_layers().get_element(a[1].as_int32());
        return RValue::make_bool(el && el->type == LayerElementType::Text &&
                                 el->layer_id == r->target_layers().resolve_layer_arg(a[0]));
    });
    vm.register_builtin("layer_text_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->text_item.text = a[1].to_gml_string();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_text_get_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_string(el ? el->text_item.text : "");
    });
    vm.register_builtin("layer_text_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->text_item.x = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_text_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->text_item.y = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_text_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->text_item.x) : 0.0);
    });
    vm.register_builtin("layer_text_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->text_item.y) : 0.0);
    });
    vm.register_builtin("layer_text_font", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) el->text_item.font_index = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_text_get_font", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->text_item.font_index) : -1.0);
    });
    vm.register_builtin("layer_text_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) {
                el->text_item.color = (el->text_item.color & 0xFF000000u) | (static_cast<std::uint32_t>(a[1].as_int64()) & 0x00FFFFFFu);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_text_get_blend", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>(el->text_item.color & 0x00FFFFFFu) : 0xFFFFFF);
    });
    vm.register_builtin("layer_text_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* el = r->target_layers().get_element_mut(a[0].as_int32())) {
                const std::uint32_t ab = static_cast<std::uint32_t>(std::lround(std::clamp(a[1].as_real(), 0.0, 1.0) * 255.0)) & 0xFFu;
                el->text_item.color = (el->text_item.color & 0x00FFFFFFu) | (ab << 24u);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_text_get_alpha", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); const auto* el = (r && n >= 1u) ? r->target_layers().get_element(a[0].as_int32()) : nullptr;
        return RValue::make_real(el ? static_cast<double>((el->text_item.color >> 24u) & 0xFFu) / 255.0 : 1.0);
    });

    // =========================================================================
    // Asset Particle Systems (PSEM / PSYS)
    // =========================================================================
    vm.register_builtin("part_system_angle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().system_angle(a[0].as_int32(), a[1].as_real());
        return RValue::make_undefined();
    });
    auto bi_ps_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            r->particles().system_color(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()) & 0xFFFFFFu,
                                        static_cast<float>(a[2].as_real()));
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("part_system_color", bi_ps_col);
    vm.register_builtin("part_system_colour", bi_ps_col);
    vm.register_builtin("part_system_global_space", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->particles().system_global_space(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("part_particles_burst", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            r->particles().particles_burst_asset(a[0].as_int32(), a[1].as_real(), a[2].as_real(),
                                                 r->game_data(), a[3].as_int32(), r->rng());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_enable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->particles().emitter_enable(a[0].as_int32(), a[1].as_int32(), a[2].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_delay", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_interval", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("part_emitter_relative", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_size_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            if (auto* pt = r->particles().get_type(a[0].as_int32())) {
                pt->size_min = a[1].as_real();
                pt->size_max = a[2].as_real();
                pt->size_incr = a[3].as_real();
                pt->size_wiggle = a[4].as_real();
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_size_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            if (auto* pt = r->particles().get_type(a[0].as_int32())) {
                if (pt->size_min == 1.0 && pt->size_max == 1.0) {
                    pt->size_min = a[1].as_real();
                    pt->size_max = a[2].as_real();
                }
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("part_type_subimage", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("particle_get_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const std::int32_t idx = a[0].as_int32();
        if (idx < 0 || static_cast<std::size_t>(idx) >= r->game_data().ps_systems.size()) {
            return RValue::make_undefined();
        }
        const PsSystemAsset& ps = r->game_data().ps_systems[static_cast<std::size_t>(idx)];
        StructObject* info = v.heap().alloc_struct();
        info->set_var("name", RValue::make_string(ps.name));
        info->set_var("xorigin", RValue::make_real(static_cast<double>(ps.origin_x)));
        info->set_var("yorigin", RValue::make_real(static_cast<double>(ps.origin_y)));
        info->set_var("oldtonew", RValue::make_bool(ps.draw_order == 0));
        info->set_var("global_space", RValue::make_bool(ps.global_space_particles));

        RefArray* emitters = v.heap().alloc_array(ps.emitter_ids.size(), v.current_array_owner());
        for (std::size_t i = 0; i < ps.emitter_ids.size(); ++i) {
            const std::int32_t eid = ps.emitter_ids[i];
            StructObject* est = v.heap().alloc_struct();
            if (eid >= 0 && static_cast<std::size_t>(eid) < r->game_data().ps_emitters.size()) {
                const PsEmitterAsset& em = r->game_data().ps_emitters[static_cast<std::size_t>(eid)];
                est->set_var("ind", RValue::make_real(static_cast<double>(eid)));
                est->set_var("name", RValue::make_string(em.name));
                est->set_var("mode", RValue::make_real(static_cast<double>(em.mode)));
                est->set_var("number", RValue::make_real(static_cast<double>(em.emit_count)));
                est->set_var("enabled", RValue::make_bool(em.enabled));
                est->set_var("xmin", RValue::make_real(static_cast<double>(em.region_x - em.region_w * 0.5f)));
                est->set_var("xmax", RValue::make_real(static_cast<double>(em.region_x + em.region_w * 0.5f)));
                est->set_var("ymin", RValue::make_real(static_cast<double>(em.region_y - em.region_h * 0.5f)));
                est->set_var("ymax", RValue::make_real(static_cast<double>(em.region_y + em.region_h * 0.5f)));
                est->set_var("distribution", RValue::make_real(static_cast<double>(em.distribution)));
                est->set_var("shape", RValue::make_real(static_cast<double>(em.shape)));
            }
            emitters->elements[i] = RValue::make_object(est);
        }
        info->set_var("emitters", RValue::make_array(emitters));
        return RValue::make_object(info);
    });
}

void register_fx_ui_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // Filter & Effect Layers (fx_* / layer_*_fx)
    // =========================================================================
    vm.register_builtin("fx_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        StructObject* st = r->fx().fx_create(v, a[0].to_gml_string());
        return st ? RValue::make_object(st) : RValue::make_real(-1.0);
    });
    vm.register_builtin("fx_get_name", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FxManager::fx_get_name(a[0]) : "");
    });
    vm.register_builtin("fx_get_parameter", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_undefined();
        return FxManager::fx_get_parameter(a[0], a[1].to_gml_string());
    });
    vm.register_builtin("fx_get_parameters", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_undefined();
        return FxManager::fx_get_parameters(v, a[0]);
    });
    vm.register_builtin("fx_get_parameter_names", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
        return FxManager::fx_get_parameter_names(v, a[0]);
    });
    vm.register_builtin("fx_set_parameter", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 3u) FxManager::fx_set_parameter(v, a[0], a[1].to_gml_string(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("fx_set_parameters", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) FxManager::fx_set_parameters(v, a[0], a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("fx_set_single_layer", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) FxManager::fx_set_single_layer(a[0], a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("fx_get_single_layer", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && FxManager::fx_get_single_layer(a[0]));
    });

    vm.register_builtin("layer_set_fx", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            if (auto* layer = r->target_layers().get_layer_mut(lid)) {
                layer->fx_struct = a[1];
                layer->fx_enabled = a[1].is_object();
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_get_fx", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
        const auto* layer = r->target_layers().get_layer(lid);
        return (layer && layer->fx_struct.is_object()) ? layer->fx_struct : RValue::make_undefined();
    });
    vm.register_builtin("layer_clear_fx", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            if (auto* layer = r->target_layers().get_layer_mut(lid)) {
                layer->fx_struct = RValue::make_real(-1.0);
                layer->fx_enabled = false;
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_enable_fx", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
            if (auto* layer = r->target_layers().get_layer_mut(lid)) {
                layer->fx_enabled = a[1].as_bool();
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("layer_fx_is_enabled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_bool(false);
        const std::int32_t lid = r->target_layers().resolve_layer_arg(a[0]);
        const auto* layer = r->target_layers().get_layer(lid);
        return RValue::make_bool(layer && layer->fx_enabled && layer->fx_struct.is_object());
    });

    // =========================================================================
    // UI Layers & Yoga FlexPanel API (flexpanel_*, layer_ui_*, ui_exists)
    // =========================================================================
    vm.register_builtin("flexpanel_create_node", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r) return RValue::make_undefined();
        FlexPanelNode* node = r->ui_layers().create_node(v, n >= 1u ? &a[0] : nullptr);
        return (node && node->handle_struct) ? RValue::make_object(node->handle_struct.get()) : RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_delete_node", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            const bool recursive = (n >= 2u) ? a[1].as_bool() : true;
            r->ui_layers().delete_node(r->ui_layers().resolve_node(a[0]), recursive);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_insert_child", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            r->ui_layers().insert_child(
                r->ui_layers().resolve_node(a[0]),
                r->ui_layers().resolve_node(a[1]),
                static_cast<std::size_t>(std::max(0, a[2].as_int32())));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_remove_child", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->ui_layers().remove_child(r->ui_layers().resolve_node(a[0]), r->ui_layers().resolve_node(a[1]));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_remove_all_children", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            r->ui_layers().remove_all_children(r->ui_layers().resolve_node(a[0]));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_get_num_children", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* node = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(node ? static_cast<double>(node->children.size()) : 0.0);
    });
    vm.register_builtin("flexpanel_node_get_child", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* node = (r && n >= 2u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        if (!node) return RValue::make_undefined();
        if (a[1].is_string()) {
            auto* found = r->ui_layers().find_child_by_name(node, a[1].to_gml_string());
            return (found && found->handle_struct) ? RValue::make_object(found->handle_struct.get()) : RValue::make_undefined();
        }
        const std::int32_t idx = a[1].as_int32();
        if (idx >= 0 && static_cast<std::size_t>(idx) < node->children.size()) {
            FlexPanelNode* c = node->children[static_cast<std::size_t>(idx)];
            if (c && c->handle_struct) return RValue::make_object(c->handle_struct.get());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_get_child_hash", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* node = (r && n >= 2u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        if (!node) return RValue::make_undefined();
        auto* found = r->ui_layers().find_child_by_name(node, a[1].to_gml_string());
        return (found && found->handle_struct) ? RValue::make_object(found->handle_struct.get()) : RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_get_parent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* node = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return (node && node->parent && node->parent->handle_struct)
            ? RValue::make_object(node->parent->handle_struct.get()) : RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* node = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_string(node ? node->name : "");
    });
    vm.register_builtin("flexpanel_node_set_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* node = r->ui_layers().resolve_node(a[0])) node->name = a[1].to_gml_string();
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_get_data", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* node = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return (node && node->data_struct) ? RValue::make_object(node->data_struct.get()) : RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_get_struct", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* node = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return node ? r->ui_layers().node_to_struct(v, node) : RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_get_measure_function", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* node = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return node ? node->measure_func : RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_set_measure_function", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->ui_layers().set_measure_function(r->ui_layers().resolve_node(a[0]), self, a[1]);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_calculate_layout", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            const float w = a[1].is_undefined() ? YGUndefined : static_cast<float>(a[1].as_real());
            const float h = a[2].is_undefined() ? YGUndefined : static_cast<float>(a[2].as_real());
            const int dir = (n >= 4u) ? a[3].as_int32() : 1;
            r->ui_layers().calculate_layout(r->ui_layers().resolve_node(a[0]), w, h, dir);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_layout_get_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        const bool relative = (n >= 2u) ? a[1].as_bool() : false;
        return r->ui_layers().get_layout_position_struct(v, r->ui_layers().resolve_node(a[0]), relative);
    });

    // FlexPanel Style Setters & Getters
    vm.register_builtin("flexpanel_node_style_set_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            const YGUnit u = arg_unit(a, n, 2u);
            if (u == YGUnitPercent) YGNodeStyleSetWidthPercent(nd->yg, static_cast<float>(a[1].as_real()));
            else if (u == YGUnitAuto) YGNodeStyleSetWidthAuto(nd->yg);
            else YGNodeStyleSetWidth(nd->yg, static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetWidth(nd->yg) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            const YGUnit u = arg_unit(a, n, 2u);
            if (u == YGUnitPercent) YGNodeStyleSetHeightPercent(nd->yg, static_cast<float>(a[1].as_real()));
            else if (u == YGUnitAuto) YGNodeStyleSetHeightAuto(nd->yg);
            else YGNodeStyleSetHeight(nd->yg, static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetHeight(nd->yg) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_min_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            if (arg_unit(a, n, 2u) == YGUnitPercent) YGNodeStyleSetMinWidthPercent(nd->yg, static_cast<float>(a[1].as_real()));
            else YGNodeStyleSetMinWidth(nd->yg, static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_min_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetMinWidth(nd->yg) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_min_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            if (arg_unit(a, n, 2u) == YGUnitPercent) YGNodeStyleSetMinHeightPercent(nd->yg, static_cast<float>(a[1].as_real()));
            else YGNodeStyleSetMinHeight(nd->yg, static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_min_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetMinHeight(nd->yg) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_max_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            if (arg_unit(a, n, 2u) == YGUnitPercent) YGNodeStyleSetMaxWidthPercent(nd->yg, static_cast<float>(a[1].as_real()));
            else YGNodeStyleSetMaxWidth(nd->yg, static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_max_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetMaxWidth(nd->yg) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_max_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            if (arg_unit(a, n, 2u) == YGUnitPercent) YGNodeStyleSetMaxHeightPercent(nd->yg, static_cast<float>(a[1].as_real()));
            else YGNodeStyleSetMaxHeight(nd->yg, static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_max_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetMaxHeight(nd->yg) : YGValueUndefined);
    });

    vm.register_builtin("flexpanel_node_style_set_flex_direction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetFlexDirection(nd->yg, static_cast<YGFlexDirection>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_flex_direction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetFlexDirection(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_justify_content", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetJustifyContent(nd->yg, static_cast<YGJustify>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_justify_content", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetJustifyContent(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_align_items", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetAlignItems(nd->yg, static_cast<YGAlign>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_align_items", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetAlignItems(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_align_self", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetAlignSelf(nd->yg, static_cast<YGAlign>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_align_self", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetAlignSelf(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_align_content", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetAlignContent(nd->yg, static_cast<YGAlign>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_align_content", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetAlignContent(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_flex_wrap", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetFlexWrap(nd->yg, static_cast<YGWrap>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_flex_wrap", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetFlexWrap(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_display", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetDisplay(nd->yg, static_cast<YGDisplay>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_display", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetDisplay(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_direction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetDirection(nd->yg, static_cast<YGDirection>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_direction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetDirection(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_position_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetPositionType(nd->yg, static_cast<YGPositionType>(a[1].as_int32()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_position_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetPositionType(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_flex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetFlex(nd->yg, static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_flex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetFlex(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_flex_grow", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetFlexGrow(nd->yg, static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_flex_grow", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetFlexGrow(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_flex_shrink", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetFlexShrink(nd->yg, static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_flex_shrink", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetFlexShrink(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_flex_basis", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            const YGUnit u = arg_unit(a, n, 2u);
            if (u == YGUnitPercent) YGNodeStyleSetFlexBasisPercent(nd->yg, static_cast<float>(a[1].as_real()));
            else if (u == YGUnitAuto) YGNodeStyleSetFlexBasisAuto(nd->yg);
            else YGNodeStyleSetFlexBasis(nd->yg, static_cast<float>(a[1].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_flex_basis", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetFlexBasis(nd->yg) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_aspect_ratio", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetAspectRatio(nd->yg, static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_aspect_ratio", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 1u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetAspectRatio(nd->yg)) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            const YGEdge edge = static_cast<YGEdge>(a[1].as_int32());
            const YGUnit u = arg_unit(a, n, 3u);
            if (u == YGUnitPercent) YGNodeStyleSetPositionPercent(nd->yg, edge, static_cast<float>(a[2].as_real()));
            else if (u == YGUnitAuto) YGNodeStyleSetPositionAuto(nd->yg, edge);
            else YGNodeStyleSetPosition(nd->yg, edge, static_cast<float>(a[2].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 2u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetPosition(nd->yg, static_cast<YGEdge>(a[1].as_int32())) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_margin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            const YGEdge edge = static_cast<YGEdge>(a[1].as_int32());
            const YGUnit u = arg_unit(a, n, 3u);
            if (u == YGUnitPercent) YGNodeStyleSetMarginPercent(nd->yg, edge, static_cast<float>(a[2].as_real()));
            else if (u == YGUnitAuto) YGNodeStyleSetMarginAuto(nd->yg, edge);
            else YGNodeStyleSetMargin(nd->yg, edge, static_cast<float>(a[2].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_margin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 2u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetMargin(nd->yg, static_cast<YGEdge>(a[1].as_int32())) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_padding", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* nd = r->ui_layers().resolve_node(a[0])) {
            const YGEdge edge = static_cast<YGEdge>(a[1].as_int32());
            if (arg_unit(a, n, 3u) == YGUnitPercent) YGNodeStyleSetPaddingPercent(nd->yg, edge, static_cast<float>(a[2].as_real()));
            else YGNodeStyleSetPadding(nd->yg, edge, static_cast<float>(a[2].as_real()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_padding", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 2u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return yg_value_to_struct(v, nd ? YGNodeStyleGetPadding(nd->yg, static_cast<YGEdge>(a[1].as_int32())) : YGValueUndefined);
    });
    vm.register_builtin("flexpanel_node_style_set_border", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetBorder(nd->yg, static_cast<YGEdge>(a[1].as_int32()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_border", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 2u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetBorder(nd->yg, static_cast<YGEdge>(a[1].as_int32()))) : 0.0);
    });
    vm.register_builtin("flexpanel_node_style_set_gap", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) if (auto* nd = r->ui_layers().resolve_node(a[0]))
            YGNodeStyleSetGap(nd->yg, static_cast<YGGutter>(a[1].as_int32()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("flexpanel_node_style_get_gap", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* nd = (r && n >= 2u) ? r->ui_layers().resolve_node(a[0]) : nullptr;
        return RValue::make_real(nd ? static_cast<double>(YGNodeStyleGetGap(nd->yg, static_cast<YGGutter>(a[1].as_int32()))) : 0.0);
    });

    // UI Layer helpers
    vm.register_builtin("layer_get_flexpanel_node", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_undefined();
        std::string name;
        if (a[0].is_string()) {
            name = a[0].to_gml_string();
        } else if (const auto* layer = r->target_layers().get_layer(a[0].as_int32())) {
            name = layer->name;
        }
        FlexPanelNode* root = r->ui_layers().find_ui_layer(name);
        return (root && root->handle_struct) ? RValue::make_object(root->handle_struct.get()) : RValue::make_undefined();
    });
    vm.register_builtin("ui_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->ui_layers().find_ui_layer(a[0].to_gml_string()) != nullptr);
    });
    vm.register_builtin("layer_ui_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto* root = (r && n >= 1u) ? r->ui_layers().find_ui_layer(a[0].to_gml_string()) : nullptr;
        return RValue::make_bool(root && root->visible);
    });
    vm.register_builtin("layer_ui_set_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* root = r->ui_layers().find_ui_layer(a[0].to_gml_string())) root->visible = a[1].as_bool();
        }
        return RValue::make_undefined();
    });
}

void register_network_extension_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // Async HTTP (http_*)
    // =========================================================================
    vm.register_builtin("http_get_file", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        std::string dest = a[1].to_gml_string();
        if (!r->vfs() || dest.empty()) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().http_request(a[0].to_gml_string(), "GET", {}, {}, std::move(dest))));
    });

    vm.register_builtin("http_get_request_crossorigin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("use-credentials");
    });
    vm.register_builtin("http_set_request_crossorigin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });

    // =========================================================================
    // URL helpers
    // =========================================================================
    vm.register_builtin("url_open_ext", bi_open_url);
    vm.register_builtin("url_open_full", bi_open_url);
    vm.register_builtin("url_get_domain", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("");
    });

    // =========================================================================
    // Extensions & Legacy External DLL FFI
    // =========================================================================
    vm.register_builtin("extension_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->extensions().extension_exists(a[0].to_gml_string()));
    });
    vm.register_builtin("extension_get_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_string("");
        return RValue::make_string(r->extensions().extension_get_string(a[0].to_gml_string(), a[1].to_gml_string()));
    });
    vm.register_builtin("extension_get_option_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_undefined();
        const std::string s = r->extensions().extension_get_string(a[0].to_gml_string(), a[1].to_gml_string());
        return s.empty() ? RValue::make_undefined() : RValue::make_string(s);
    });
    vm.register_builtin("extension_get_option_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(0.0);
    });
    vm.register_builtin("extension_get_option_names", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
    });
    vm.register_builtin("extension_get_options", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_object(v.heap().alloc_struct());
    });
}

void register_compat_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();
    compat_state() = CompatState{};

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

} // namespace

RValue decode_json_string(Vm& vm, std::string_view value) {
    if (value == "@@nan$$") return RValue::make_real(std::numeric_limits<double>::quiet_NaN());
    if (value == "@@infinity$$") return RValue::make_real(std::numeric_limits<double>::infinity());
    if (value == "@@-infinity$$") return RValue::make_real(-std::numeric_limits<double>::infinity());
    if (value.starts_with("@i64@") && value.ends_with("$i64$") && value.size() > 10u) {
        const auto hex = value.substr(5, value.size() - 10);
        std::uint64_t bits = 0;
        const auto [ptr, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), bits, 16);
        if (ec == std::errc{} && ptr == hex.data() + hex.size())
            return RValue::make_int64(std::bit_cast<std::int64_t>(bits));
    }
    if (value.starts_with("@ref ") && value.ends_with(')')) {
        const auto open = value.find('(', 5);
        AssetRefType type;
        if (open != value.npos && asset_ref_type_from_name(value.substr(5, open - 5), type)) {
            const auto key = value.substr(open + 1, value.size() - open - 2);
            std::int32_t id = -1;
            const auto [ptr, ec] = std::from_chars(key.data(), key.data() + key.size(), id);
            if (ec == std::errc{} && ptr == key.data() + key.size()) return RValue::make_ref(type, id);
            std::int32_t kind = -1;
            if (TagManager::resolve_asset_name(vm.game_data(), rt(vm)->assets(), key, kind, id) &&
                kind == static_cast<int>(type)) return RValue::make_ref(type, id);
        }
    }
    return RValue::make_string(value);
}

yyjson_mut_val* encode_json_value(Vm& vm, yyjson_mut_doc* doc, const RValue& value) {
    std::unordered_set<const void*> visiting;
    return rvalue_to_json(vm, nullptr, doc, value, nullptr, RValue::make_undefined(), visiting, 0);
}

void GameRuntime::register_builtins() {
    // The VM assigns script indices in registration order.
    register_2d_builtins(*this);
    register_legacy_graphics_builtins(*this);
    register_system_builtins(*this);
    register_dnd_builtins(*this);
    register_graphics_builtins(*this);
    register_standard_library_builtins(*this);
    register_physics_builtins(*this);
    register_sequence_builtins(*this);
    register_fx_ui_builtins(*this);
    register_network_extension_builtins(*this);
    register_compat_builtins(*this);
}

} // namespace gms
