#include "runtime/builtins_phase5.h"

#include "gfx/mat4.h"
#include "gfx/renderer_2d.h"
#include "runtime/asset_manager.h"
#include "runtime/camera_manager.h"
#include "runtime/ds_manager.h"
#include "runtime/file_ini_manager.h"
#include "runtime/game_runtime.h"
#include "runtime/layer_manager.h"
#include "vm/vm.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

void sync_cam_view(GameRuntime* r, std::int32_t cid) {
    if (!r) return;
    const int vi = r->cameras().find_view_for_camera(cid);
    if (vi >= 0) r->cameras().sync_camera_to_view(vi, r->view(static_cast<std::size_t>(vi)));
}

Mat4 array_to_mat4(const RValue& v) {
    Mat4 m = Mat4::identity();
    if (!v.is_array() || v.v.arr == nullptr) return m;
    const auto& elems = v.v.arr->elements;
    const std::size_t n = std::min<std::size_t>(16u, elems.size());
    for (std::size_t i = 0; i < n; ++i) {
        m.m[i] = static_cast<float>(elems[i].as_real());
    }
    return m;
}

RValue mat4_to_array(Vm& vm, const Mat4& m) {
    RefArray* arr = vm.heap().alloc_array(16u, vm.current_array_owner());
    for (std::size_t i = 0; i < 16u; ++i) {
        arr->elements[i] = RValue::make_real(static_cast<double>(m.m[i]));
    }
    return RValue::make_array(arr);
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

} // namespace

void register_phase5_builtins(GameRuntime& runtime) {
    register_phase5_gfx_builtins(runtime);
    register_phase5_std_builtins(runtime);
}

void register_phase5_gfx_builtins(GameRuntime& runtime) {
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
    vm.register_builtin("texture_set_stage", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 2u) {
            r->renderer()->texture_set_stage(a[0].as_int32(), a[1].as_int32());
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
        if (auto* r = rt(v); r && n >= 2u) r->cameras().set_view_mat(a[0].as_int32(), array_to_mat4(a[1]));
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_set_proj_mat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->cameras().set_proj_mat(a[0].as_int32(), array_to_mat4(a[1]));
        return RValue::make_undefined();
    });
    vm.register_builtin("camera_get_view_mat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return mat4_to_array(v, r && n >= 1u ? r->cameras().get_view_mat(a[0].as_int32()) : Mat4::identity());
    });
    vm.register_builtin("camera_get_proj_mat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u || !r->cameras().exists(a[0].as_int32())) return mat4_to_array(v, Mat4::identity());
        const Mat4 proj = r->cameras().get_proj_mat(a[0].as_int32());
        const bool display = r->renderer() && r->renderer()->surface_get_target() < 0;
        return mat4_to_array(v, display ? proj.flipped_clip_y() : proj);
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
        const std::int32_t sys = r->particles().system_create();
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

    vm.register_builtin("gpu_set_blendenable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_blend_enable(a[0].as_bool());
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
    vm.register_builtin("gpu_set_cullmode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->set_cull_mode(a[0].as_int32());
        return RValue::make_undefined();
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
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->matrix_stack_push(array_to_mat4(a[0]));
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_pop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->matrix_stack_pop();
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->renderer()->matrix_stack_set(array_to_mat4(a[0]));
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_top", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return mat4_to_array(v, r && r->renderer() ? r->renderer()->matrix_stack_top() : Mat4::identity());
    });
    vm.register_builtin("matrix_stack_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer()) r->renderer()->matrix_stack_clear();
        return RValue::make_undefined();
    });
    vm.register_builtin("matrix_stack_is_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_bool(!r || !r->renderer() || r->renderer()->matrix_stack_is_empty());
    });
    vm.register_builtin("matrix_inverse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        Mat4 inv = Mat4::identity();
        if (n >= 1u) (void)Mat4::inverse(array_to_mat4(a[0]), inv);
        return mat4_to_array(v, inv);
    });
    vm.register_builtin("matrix_transform_vertex", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u) return RValue::make_array(v.heap().alloc_array(3u, v.current_array_owner()));
        const Mat4 m = array_to_mat4(a[0]);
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

} // namespace gms
