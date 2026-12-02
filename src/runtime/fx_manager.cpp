#include "runtime/fx_manager.h"

#include "vm/vm.h"

#include <yyjson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gms {

namespace {

std::int32_t sampler_sprite(const GameData& data, std::string_view name) {
    for (std::size_t i = 0; i < data.sprites.size(); ++i) {
        if (data.sprites[i].name == name) return static_cast<std::int32_t>(i);
    }
    return -1;
}

RefArray* make_color_array(Vm& vm, float r, float g, float b, float a) {
    RefArray* arr = vm.heap().alloc_array(4u, vm.current_array_owner());
    arr->elements[0] = RValue::make_real(r);
    arr->elements[1] = RValue::make_real(g);
    arr->elements[2] = RValue::make_real(b);
    arr->elements[3] = RValue::make_real(a);
    return arr;
}

void read_color_param(const StructObject* params, std::string_view key, float out_rgba[4]) {
    if (!params) return;
    RValue v;
    if (!params->get_var(key, v)) return;
    if (v.is_array() && v.as_array()) {
        const auto& e = v.as_array()->elements;
        for (std::size_t i = 0; i < 4u && i < e.size(); ++i) {
            out_rgba[i] = static_cast<float>(e[i].as_real());
        }
    } else if (v.is_numeric()) {
        const std::uint32_t c = static_cast<std::uint32_t>(v.as_int64());
        out_rgba[0] = static_cast<float>(c & 0xFFu) / 255.0f;
        out_rgba[1] = static_cast<float>((c >> 8u) & 0xFFu) / 255.0f;
        out_rgba[2] = static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
        const std::uint32_t a = (c >> 24u) & 0xFFu;
        out_rgba[3] = (a > 0u) ? (static_cast<float>(a) / 255.0f) : 1.0f;
    }
}

float read_float_param(const StructObject* params, std::string_view key, float def) {
    if (!params) return def;
    RValue v;
    if (!params->get_var(key, v)) return def;
    if (v.is_array() && v.as_array() && !v.as_array()->elements.empty()) {
        return static_cast<float>(v.as_array()->elements[0].as_real());
    }
    return static_cast<float>(v.as_real());
}

} // namespace

void FxManager::init(const GameData& data) {
    data_ = &data;
    filter_shaders_.clear();
    for (const auto& def : data.filter_effect_defs) {
        auto* doc = yyjson_read(def.value.data(), def.value.size(), 0);
        if (!doc) continue;
        auto* root = yyjson_doc_get_root(doc);
        const std::string shader_name = def.name + "_shader";
        const auto it = std::find_if(data.shaders.begin(), data.shaders.end(),
            [&](const ShaderAsset& shader) { return shader.name == shader_name; });
        const char* type = yyjson_get_str(yyjson_obj_get(root, "type"));
        if (it != data.shaders.end() && type && std::string_view(type) == "filter") {
            auto& shader = filter_shaders_[def.name];
            shader.index = static_cast<std::int32_t>(it - data.shaders.begin());
            auto* params = yyjson_obj_get(root, "parameters");
            size_t idx, max;
            yyjson_val* param;
            yyjson_arr_foreach(params, idx, max, param) {
                const char* name = yyjson_get_str(yyjson_obj_get(param, "name"));
                const char* param_type = yyjson_get_str(yyjson_obj_get(param, "type"));
                const char* options = yyjson_get_str(yyjson_obj_get(param, "options"));
                if (!name || !param_type) continue;
                const std::string_view opts = options ? options : "";
                shader.parameters.push_back({name, std::string_view(param_type) == "sampler",
                    opts.find("repeat") != opts.npos, opts.find("filter") != opts.npos,
                    yyjson_get_num(yyjson_obj_get(param, "convertValueToTimeModulated"))});
            }
        }
        yyjson_doc_free(doc);
    }
}

void FxManager::clear_all() {
    data_ = nullptr;
    filter_shaders_.clear();
}

StructObject* FxManager::as_struct(const RValue& val) noexcept {
    if (val.is_object() && val.as_object() && val.as_object()->object_kind() == ObjectKind::Struct) {
        return static_cast<StructObject*>(val.as_object());
    }
    return nullptr;
}

StructObject* FxManager::get_params_struct(const RValue& fx_val) noexcept {
    StructObject* st = as_struct(fx_val);
    if (!st) return nullptr;
    RValue p;
    if (st->get_var("params", p)) {
        return as_struct(p);
    }
    return nullptr;
}

void FxManager::populate_defaults(Vm& vm, std::string_view t, StructObject* p) {
    if (!p) return;
    if (data_) {
        for (const auto& def : data_->filter_effect_defs) {
            if (def.name != t) continue;
            auto* doc = yyjson_read(def.value.data(), def.value.size(), 0);
            if (!doc) break;
            auto* params = yyjson_obj_get(yyjson_doc_get_root(doc), "parameters");
            size_t idx, max;
            yyjson_val* param;
            yyjson_arr_foreach(params, idx, max, param) {
                const char* name = yyjson_get_str(yyjson_obj_get(param, "name"));
                auto* value = yyjson_obj_get(param, "default");
                if (!value) value = yyjson_obj_get(param, "defaults");
                if (!name || !value) continue;
                if (yyjson_is_arr(value)) {
                    auto* arr = vm.heap().alloc_array(yyjson_arr_size(value), vm.current_array_owner());
                    for (std::size_t i = 0; i < arr->length(); ++i) {
                        arr->set(i, RValue::make_real(yyjson_get_num(yyjson_arr_get(value, i))));
                    }
                    p->set_var(name, RValue::make_array(arr));
                } else if (yyjson_is_str(value)) {
                    const char* type = yyjson_get_str(yyjson_obj_get(param, "type"));
                    if (type && std::string_view(type) == "sampler") {
                        p->set_var(name, RValue::make_real(sampler_sprite(*data_, yyjson_get_str(value))));
                    } else {
                        p->set_var(name, RValue::make_string(yyjson_get_str(value)));
                    }
                } else {
                    p->set_var(name, RValue::make_real(yyjson_get_num(value)));
                }
            }
            yyjson_doc_free(doc);
            return;
        }
    }
    if (t == "_filter_linear_blur" || t == "_filter_zoom_blur") {
        p->set_var("g_LinearBlurVector", RValue::make_real(8.0));
        p->set_var("g_Radius", RValue::make_real(8.0));
        p->set_var("g_Intensity", RValue::make_real(1.0));
    } else if (t == "_filter_pixelate") {
        p->set_var("g_CellSize", RValue::make_real(8.0));
    } else if (t == "_filter_colourise" || t == "_filter_tintfilter") {
        p->set_var("g_TintCol", RValue::make_array(make_color_array(vm, 1.0f, 1.0f, 1.0f, 1.0f)));
        p->set_var("g_Intensity", RValue::make_real(1.0));
    } else if (t == "_filter_desaturate" || t == "_filter_greyscale") {
        p->set_var("g_Intensity", RValue::make_real(1.0));
    } else if (t == "_filter_screenshake") {
        p->set_var("g_Magnitude", RValue::make_real(10.0));
        p->set_var("g_ShakeSpeed", RValue::make_real(1.0));
        p->set_var("g_NoiseTexture", RValue::make_real(-1.0));
    } else if (t == "_filter_vignette") {
        auto* edges = vm.heap().alloc_array(2u, vm.current_array_owner());
        edges->set(0, RValue::make_real(0.5));
        edges->set(1, RValue::make_real(1.2));
        p->set_var("g_VignetteEdges", RValue::make_array(edges));
        p->set_var("g_VignetteSharpness", RValue::make_real(2.0));
        p->set_var("g_VignetteTexture", RValue::make_string("_filter_vignette_texture"));
    } else if (t == "_filter_ripples") {
        auto* pos = vm.heap().alloc_array(2u, vm.current_array_owner());
        pos->set(0, RValue::make_real(0.0));
        pos->set(1, RValue::make_real(0.0));
        p->set_var("g_RipplesPosition", RValue::make_array(pos));
        p->set_var("g_RipplesWidth", RValue::make_real(64.0));
        p->set_var("g_RipplesAmplitude", RValue::make_real(0.5));
        p->set_var("g_RipplesSpeed", RValue::make_real(2.0));
        p->set_var("g_RipplesRadius", RValue::make_real(0.0));
    } else if (t == "_filter_hue_adjust") {
        p->set_var("g_HueShift", RValue::make_real(0.0));
    } else if (t == "_filter_edgedetect") {
        p->set_var("g_Threshold", RValue::make_real(0.2));
        p->set_var("g_Intensity", RValue::make_real(1.0));
        p->set_var("g_LineCol", RValue::make_array(make_color_array(vm, 0.0f, 0.0f, 0.0f, 1.0f)));
    } else if (t == "_filter_rgbnoise" || t == "_filter_old_film") {
        p->set_var("g_NoiseStrength", RValue::make_real(0.25));
        p->set_var("g_Intensity", RValue::make_real(0.25));
    } else if (t == "_filter_underwater" || t == "_filter_heathaze") {
        p->set_var("g_DistortAmount", RValue::make_real(4.0));
        p->set_var("g_DistortScale", RValue::make_real(12.0));
        p->set_var("g_DistortSpeed", RValue::make_real(2.0));
    } else if (t == "_filter_parallax") {
        p->set_var("g_ParallaxAmount", RValue::make_real(0.0));
    }
}

StructObject* FxManager::fx_create(Vm& vm, std::string_view type_name) {
    StructObject* st = vm.heap().alloc_struct();
    StructObject* params = vm.heap().alloc_struct();
    st->set_var("type", RValue::make_string(type_name));
    st->set_var("name", RValue::make_string(type_name));
    st->set_var("single_layer", RValue::make_bool(false));
    st->set_var("startTime", RValue::make_real(-1.0));
    st->set_var("elapsedTime", RValue::make_real(0.0));
    populate_defaults(vm, type_name, params);
    st->set_var("params", RValue::make_object(params));
    return st;
}

StructObject* FxManager::fx_create_from_layer(
    Vm& vm,
    std::string_view type_name,
    const std::vector<LayerEffectProperty>& props) {
    StructObject* st = fx_create(vm, type_name);
    StructObject* params = as_struct(*st->find_own_var("params"));
    if (!params) return st;
    std::unordered_map<std::string, std::size_t> component;
    for (const LayerEffectProperty& prop : props) {
        if (prop.name.empty()) continue;
        // Property type: 0 = Real, 1 = Color (#AARRGGBB or hex), 2 = Sampler/String
        if (prop.type == 0) {
            char* end = nullptr;
            const double val = std::strtod(prop.value.c_str(), &end);
            const auto value = RValue::make_real(end != prop.value.c_str() ? val : 0.0);
            const auto* existing = params->find_own_var(prop.name);
            if (existing && existing->is_array()) {
                auto* arr = existing->as_array();
                const auto i = component[prop.name]++;
                if (i < arr->length()) arr->set(i, value);
            } else {
                params->set_var(prop.name, value);
            }
        } else if (prop.type == 1) {
            std::string_view s = prop.value;
            if (!s.empty() && s.front() == '#') s.remove_prefix(1u);
            const std::uint32_t hex = static_cast<std::uint32_t>(std::strtoul(std::string(s).c_str(), nullptr, 16));
            const float a = static_cast<float>((hex >> 24u) & 0xFFu) / 255.0f;
            const float b = static_cast<float>((hex >> 16u) & 0xFFu) / 255.0f;
            const float g = static_cast<float>((hex >> 8u) & 0xFFu) / 255.0f;
            const float r = static_cast<float>(hex & 0xFFu) / 255.0f;
            params->set_var(prop.name, RValue::make_array(make_color_array(vm, r, g, b, a)));
        } else {
            params->set_var(prop.name, RValue::make_real(data_ ? sampler_sprite(*data_, prop.value) : -1));
        }
    }
    return st;
}

std::string FxManager::fx_get_name(const RValue& fx_val) {
    const StructObject* st = as_struct(fx_val);
    if (!st) return {};
    RValue t;
    if (st->get_var("type", t)) return t.to_gml_string();
    return {};
}

RValue FxManager::fx_get_parameter(const RValue& fx_val, std::string_view param_name) {
    const StructObject* params = get_params_struct(fx_val);
    if (!params) return RValue::make_undefined();
    RValue out;
    if (params->get_var(param_name, out)) return out;
    return RValue::make_undefined();
}

RValue FxManager::fx_get_parameters(Vm& vm, const RValue& fx_val) {
    const StructObject* params = get_params_struct(fx_val);
    StructObject* copy = vm.heap().alloc_struct();
    if (params) {
        for (const std::string& k : params->var_names()) {
            if (const RValue* v = params->find_own_var(k)) {
                copy->set_var(k, *v);
            }
        }
    }
    return RValue::make_object(copy);
}

RValue FxManager::fx_get_parameter_names(Vm& vm, const RValue& fx_val) {
    const StructObject* params = get_params_struct(fx_val);
    if (!params) return RValue::make_array(vm.heap().alloc_array(0u, vm.current_array_owner()));
    const auto names = params->var_names();
    RefArray* arr = vm.heap().alloc_array(names.size(), vm.current_array_owner());
    for (std::size_t i = 0; i < names.size(); ++i) {
        arr->elements[i] = RValue::make_string(names[i]);
    }
    return RValue::make_array(arr);
}

void FxManager::fx_set_parameter(Vm&, const RValue& fx_val, std::string_view param_name, const RValue& value) {
    StructObject* params = get_params_struct(fx_val);
    if (params && !param_name.empty()) {
        params->set_var(param_name, value);
    }
}

void FxManager::fx_set_parameters(Vm&, const RValue& fx_val, const RValue& params_struct) {
    StructObject* dst = get_params_struct(fx_val);
    const StructObject* src = as_struct(params_struct);
    if (!dst || !src) return;
    for (const std::string& k : src->var_names()) {
        if (const RValue* v = src->find_own_var(k)) {
            dst->set_var(k, *v);
        }
    }
}

void FxManager::fx_set_single_layer(const RValue& fx_val, bool single) {
    if (StructObject* st = as_struct(fx_val)) {
        st->set_var("single_layer", RValue::make_bool(single));
    }
}

bool FxManager::fx_get_single_layer(const RValue& fx_val) {
    const StructObject* st = as_struct(fx_val);
    if (!st) return false;
    RValue v;
    return st->get_var("single_layer", v) && v.as_bool();
}

void FxManager::step(const RValue& fx_val, double now_sec) {
    if (auto* st = as_struct(fx_val)) {
        auto* start = st->find_own_var_mut("startTime");
        if (!start) return;
        if (start->as_real() < 0.0) *start = RValue::make_real(now_sec);
        st->set_var("elapsedTime", RValue::make_real(now_sec - start->as_real()));
    }
}

FxPostParams FxManager::to_post_params(const RValue& fx_val) {
    FxPostParams out{};
    const std::string name = fx_get_name(fx_val);
    if (name.empty()) return out;
    const float time_sec = read_float_param(as_struct(fx_val), "elapsedTime", 0.0f);
    out.p3 = time_sec;
    const StructObject* p = get_params_struct(fx_val);

    if (name == "_filter_linear_blur" || name == "_filter_zoom_blur" || name.find("blur") != std::string::npos) {
        out.kind = BuiltinFxKind::Blur;
        out.p0 = std::max(read_float_param(p, "g_Radius", 0.0f),
                          read_float_param(p, "g_LinearBlurVector", 4.0f));
    } else if (name == "_filter_pixelate" || name.find("pixel") != std::string::npos) {
        out.kind = BuiltinFxKind::Pixelate;
        out.p0 = read_float_param(p, "g_CellSize", 8.0f);
    } else if (name == "_filter_colourise" || name == "_filter_tintfilter" || name.find("tint") != std::string::npos) {
        out.kind = BuiltinFxKind::Colourise;
        out.p0 = read_float_param(p, "g_Intensity", 1.0f);
        read_color_param(p, "g_TintCol", out.color);
    } else if (name == "_filter_desaturate" || name == "_filter_greyscale" || name.find("grey") != std::string::npos) {
        out.kind = BuiltinFxKind::Desaturate;
        out.p0 = read_float_param(p, "g_Intensity", 1.0f);
    } else if (name == "_filter_screenshake" || name.find("shake") != std::string::npos) {
        out.kind = BuiltinFxKind::Screenshake;
        out.p0 = read_float_param(p, "g_Magnitude", 8.0f);
        out.p1 = read_float_param(p, "g_ShakeSpeed", 1.0f);
    } else if (name == "_filter_vignette") {
        out.kind = BuiltinFxKind::Vignette;
        read_color_param(p, "g_VignetteEdges", out.color);
        out.p0 = read_float_param(p, "g_VignetteSharpness", 2.0f);
        out.p1 = out.color[0];
        out.p2 = out.color[1];
        const RValue sampler = fx_get_parameter(fx_val, "g_VignetteTexture");
        if (sampler.is_numeric() || sampler.is_ref()) out.sprite = sampler.as_int32();
        else if (data_ && sampler.is_string()) out.sprite = sampler_sprite(*data_, sampler.to_gml_string());
    } else if (name == "_filter_ripples") {
        out.kind = BuiltinFxKind::Ripples;
        read_color_param(p, "g_RipplesPosition", out.color);
        out.p0 = read_float_param(p, "g_RipplesWidth", 64.0f);
        out.p1 = read_float_param(p, "g_RipplesAmplitude", 0.5f);
        out.p2 = read_float_param(p, "g_RipplesRadius", 0.0f);
        out.p3 = time_sec * read_float_param(p, "g_RipplesSpeed", 2.0f);
    } else if (name == "_filter_hue_adjust") {
        out.kind = BuiltinFxKind::HueAdjust;
        out.p0 = read_float_param(p, "g_HueShift", 0.0f);
    } else if (name == "_filter_edgedetect") {
        out.kind = BuiltinFxKind::EdgeDetect;
        out.p0 = read_float_param(p, "g_Intensity", 1.0f);
        out.p1 = read_float_param(p, "g_Threshold", 0.2f);
        out.color[0] = out.color[1] = out.color[2] = 0.0f;
        out.color[3] = 1.0f;
        read_color_param(p, "g_LineCol", out.color);
    } else if (name == "_filter_rgbnoise" || name == "_filter_old_film") {
        out.kind = BuiltinFxKind::RgbNoise;
        out.p0 = read_float_param(p, "g_NoiseStrength", read_float_param(p, "g_Intensity", 0.25f));
    } else if (name == "_filter_underwater" || name == "_filter_heathaze") {
        out.kind = BuiltinFxKind::Distort;
        out.p0 = read_float_param(p, "g_DistortAmount", 4.0f);
        out.p1 = read_float_param(p, "g_DistortScale", 12.0f);
        out.p2 = read_float_param(p, "g_DistortSpeed", 2.0f);
    } else if (auto it = filter_shaders_.find(name); it != filter_shaders_.end() && p) {
        out.kind = BuiltinFxKind::WadShader;
        out.shader = it->second.index;
        out.parameters.reserve(it->second.parameters.size());
        for (const auto& param : it->second.parameters) {
            const auto* value = p->find_var(param.name);
            if (!value) continue;
            auto& binding = out.parameters.emplace_back();
            binding.name = param.name;
            binding.sampler = param.sampler;
            if (param.sampler) {
                binding.sprite = value->is_string() ? sampler_sprite(*data_, value->as_string_view()) : value->as_int32();
                binding.repeat = param.repeat;
                binding.filter = param.filter;
            } else {
                auto append = [&](const RValue& component) {
                    double v = component.as_real();
                    if (param.time_modulation > 0.0 && v != 0.0) {
                        v = std::fmod(time_sec * v / param.time_modulation, 1.0);
                    }
                    binding.values.push_back(static_cast<float>(v));
                };
                if (value->is_array() && value->as_array()) {
                    for (const auto& component : value->as_array()->elements) append(component);
                } else {
                    append(*value);
                }
            }
        }
    }
    return out;
}

} // namespace gms
