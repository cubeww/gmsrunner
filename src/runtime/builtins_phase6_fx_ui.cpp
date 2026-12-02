#include "runtime/builtins_phase6.h"

#include "runtime/fx_manager.h"
#include "runtime/game_runtime.h"
#include "runtime/ui_layer_manager.h"

#include <yoga/Yoga.h>

#include <algorithm>
#include <cmath>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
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

} // namespace

void register_phase6_fx_ui_builtins(GameRuntime& runtime) {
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

} // namespace gms
