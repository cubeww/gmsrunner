#pragma once

#include "gfx/renderer_2d.h"
#include "vm/rvalue.h"
#include "vm/yy_object.h"
#include "wad/game_data.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class Vm;

// Manages Filter & Effect layer definitions (FEDS) and runtime FX structs
// (`fx_create`, `fx_get_*`, `fx_set_*`, `layer_set_fx`, etc.).
class FxManager {
public:
    void init(const GameData& data);
    void clear_all();

    StructObject* fx_create(Vm& vm, std::string_view type_name);
    StructObject* fx_create_from_layer(
        Vm& vm,
        std::string_view type_name,
        const std::vector<LayerEffectProperty>& props);

    [[nodiscard]] static std::string fx_get_name(const RValue& fx_val);
    [[nodiscard]] static RValue fx_get_parameter(const RValue& fx_val, std::string_view param_name);
    [[nodiscard]] static RValue fx_get_parameters(Vm& vm, const RValue& fx_val);
    [[nodiscard]] static RValue fx_get_parameter_names(Vm& vm, const RValue& fx_val);
    static void fx_set_parameter(Vm& vm, const RValue& fx_val, std::string_view param_name, const RValue& value);
    static void fx_set_parameters(Vm& vm, const RValue& fx_val, const RValue& params_struct);
    static void fx_set_single_layer(const RValue& fx_val, bool single);
    [[nodiscard]] static bool fx_get_single_layer(const RValue& fx_val);

    static void step(const RValue& fx_val, double now_sec);
    [[nodiscard]] FxPostParams to_post_params(const RValue& fx_val);

private:
    static StructObject* as_struct(const RValue& val) noexcept;
    static StructObject* get_params_struct(const RValue& fx_val) noexcept;
    void populate_defaults(Vm& vm, std::string_view type_name, StructObject* params);

    const GameData* data_ = nullptr;
    struct FilterParameter {
        std::string name;
        bool sampler;
        bool repeat;
        bool filter;
        double time_modulation;
    };
    struct FilterShader {
        std::int32_t index;
        std::vector<FilterParameter> parameters;
    };
    std::unordered_map<std::string, FilterShader> filter_shaders_;
};

} // namespace gms
