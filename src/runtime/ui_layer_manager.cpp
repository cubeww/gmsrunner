#include "runtime/ui_layer_manager.h"

#include "gfx/renderer_2d.h"
#include "runtime/sequence_manager.h"
#include "vm/vm.h"

#include <yoga/Yoga.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gms {

namespace {

YGUnit to_yg_unit(std::int32_t u) noexcept {
    switch (u) {
        case 1: return YGUnitPoint;
        case 2: return YGUnitPercent;
        case 3: return YGUnitAuto;
        default: return YGUnitUndefined;
    }
}

void apply_flex_dim_width(YGNodeRef n, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetWidth(n, v.value);
    else if (v.unit == 2) YGNodeStyleSetWidthPercent(n, v.value);
    else if (v.unit == 3) YGNodeStyleSetWidthAuto(n);
}

void apply_flex_dim_height(YGNodeRef n, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetHeight(n, v.value);
    else if (v.unit == 2) YGNodeStyleSetHeightPercent(n, v.value);
    else if (v.unit == 3) YGNodeStyleSetHeightAuto(n);
}

void apply_flex_min_width(YGNodeRef n, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetMinWidth(n, v.value);
    else if (v.unit == 2) YGNodeStyleSetMinWidthPercent(n, v.value);
}

void apply_flex_min_height(YGNodeRef n, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetMinHeight(n, v.value);
    else if (v.unit == 2) YGNodeStyleSetMinHeightPercent(n, v.value);
}

void apply_flex_max_width(YGNodeRef n, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetMaxWidth(n, v.value);
    else if (v.unit == 2) YGNodeStyleSetMaxWidthPercent(n, v.value);
}

void apply_flex_max_height(YGNodeRef n, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetMaxHeight(n, v.value);
    else if (v.unit == 2) YGNodeStyleSetMaxHeightPercent(n, v.value);
}

void apply_flex_pos(YGNodeRef n, YGEdge edge, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetPosition(n, edge, v.value);
    else if (v.unit == 2) YGNodeStyleSetPositionPercent(n, edge, v.value);
    else if (v.unit == 3) YGNodeStyleSetPositionAuto(n, edge);
}

void apply_flex_margin(YGNodeRef n, YGEdge edge, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetMargin(n, edge, v.value);
    else if (v.unit == 2) YGNodeStyleSetMarginPercent(n, edge, v.value);
    else if (v.unit == 3) YGNodeStyleSetMarginAuto(n, edge);
}

void apply_flex_padding(YGNodeRef n, YGEdge edge, const UiFlexValue& v) {
    if (v.unit == 1) YGNodeStyleSetPadding(n, edge, v.value);
    else if (v.unit == 2) YGNodeStyleSetPaddingPercent(n, edge, v.value);
}

bool parse_value_unit(const RValue& v, float& out_val, YGUnit& out_unit) {
    if (v.is_string()) {
        std::string s = v.to_gml_string();
        if (s == "auto") {
            out_val = 0.0f;
            out_unit = YGUnitAuto;
            return true;
        }
        if (!s.empty() && s.back() == '%') {
            s.pop_back();
            out_val = static_cast<float>(std::strtod(s.c_str(), nullptr));
            out_unit = YGUnitPercent;
            return true;
        }
        out_val = static_cast<float>(std::strtod(s.c_str(), nullptr));
        out_unit = YGUnitPoint;
        return true;
    }
    if (v.is_numeric()) {
        out_val = static_cast<float>(v.as_real());
        out_unit = YGUnitPoint;
        return true;
    }
    if (v.is_object() && v.as_object() && v.as_object()->object_kind() == ObjectKind::Struct) {
        const auto* st = static_cast<const StructObject*>(v.as_object());
        RValue rv, ru;
        if (st->get_var("value", rv)) out_val = static_cast<float>(rv.as_real());
        if (st->get_var("unit", ru)) out_unit = to_yg_unit(ru.as_int32());
        else out_unit = YGUnitPoint;
        return true;
    }
    return false;
}

float finite_or_zero(float v) noexcept {
    return std::isfinite(v) ? v : 0.0f;
}

} // namespace

UiLayerManager::~UiLayerManager() {
    clear_all();
}

void UiLayerManager::clear_all() {
    for (auto& [id, node] : nodes_) {
        if (node && node->yg) {
            YGNodeRemoveAllChildren(node->yg);
        }
    }
    for (auto& [id, node] : nodes_) {
        if (node && node->yg) {
            YGNodeFree(node->yg);
            node->yg = nullptr;
        }
    }
    nodes_.clear();
    struct_to_id_.clear();
    ui_layer_root_ids_.clear();
    next_id_ = 1;
}

void UiLayerManager::gather_gc_roots(GcHeap::GcRoots& roots) const {
    for (const auto& [id, node] : nodes_) {
        if (!node) continue;
        if (node->handle_struct) roots.objects.push_back(node->handle_struct.get());
        if (node->data_struct) roots.objects.push_back(node->data_struct.get());
        roots.values.push_back(&node->measure_func);
        roots.values.push_back(&node->measure_self);
    }
}

FlexPanelNode* UiLayerManager::create_node(Vm& vm, const RValue* init_struct) {
    auto node = std::make_unique<FlexPanelNode>();
    node->id = next_id_++;
    node->vm = &vm;
    node->yg = YGNodeNew();
    YGNodeSetContext(node->yg, node.get());
    node->handle_struct = retain_struct(vm.heap().alloc_struct());
    node->handle_struct->set_var("__flexpanel_id", RValue::make_real(static_cast<double>(node->id)));
    node->data_struct = retain_struct(vm.heap().alloc_struct());

    FlexPanelNode* raw = node.get();
    struct_to_id_[node->handle_struct.get()] = node->id;
    nodes_.emplace(node->id, std::move(node));

    if (init_struct && init_struct->is_object() && init_struct->as_object() &&
        init_struct->as_object()->object_kind() == ObjectKind::Struct) {
        apply_init_struct(vm, raw, static_cast<const StructObject*>(init_struct->as_object()));
    }
    return raw;
}

void UiLayerManager::apply_init_struct(Vm& vm, FlexPanelNode* node, const StructObject* st) {
    if (!node || !node->yg || !st) return;
    RValue v;
    if (st->get_var("name", v)) node->name = v.to_gml_string();
    if (st->get_var("data", v) && v.is_object() && v.as_object() &&
        v.as_object()->object_kind() == ObjectKind::Struct) {
        node->data_struct = retain_struct(static_cast<StructObject*>(v.as_object()));
    }

    auto set_dim = [&](std::string_view key, auto fn_pt, auto fn_pct, auto fn_auto) {
        if (!st->get_var(key, v)) return;
        float val = 0.0f;
        YGUnit u = YGUnitUndefined;
        if (!parse_value_unit(v, val, u)) return;
        if (u == YGUnitPoint) fn_pt(node->yg, val);
        else if (u == YGUnitPercent) fn_pct(node->yg, val);
        else if (u == YGUnitAuto) fn_auto(node->yg);
    };
    set_dim("width", YGNodeStyleSetWidth, YGNodeStyleSetWidthPercent, YGNodeStyleSetWidthAuto);
    set_dim("height", YGNodeStyleSetHeight, YGNodeStyleSetHeightPercent, YGNodeStyleSetHeightAuto);
    set_dim("flexBasis", YGNodeStyleSetFlexBasis, YGNodeStyleSetFlexBasisPercent, YGNodeStyleSetFlexBasisAuto);

    auto set_minmax = [&](std::string_view key, auto fn_pt, auto fn_pct) {
        if (!st->get_var(key, v)) return;
        float val = 0.0f;
        YGUnit u = YGUnitUndefined;
        if (!parse_value_unit(v, val, u)) return;
        if (u == YGUnitPoint) fn_pt(node->yg, val);
        else if (u == YGUnitPercent) fn_pct(node->yg, val);
    };
    set_minmax("minWidth", YGNodeStyleSetMinWidth, YGNodeStyleSetMinWidthPercent);
    set_minmax("minHeight", YGNodeStyleSetMinHeight, YGNodeStyleSetMinHeightPercent);
    set_minmax("maxWidth", YGNodeStyleSetMaxWidth, YGNodeStyleSetMaxWidthPercent);
    set_minmax("maxHeight", YGNodeStyleSetMaxHeight, YGNodeStyleSetMaxHeightPercent);

    if (st->get_var("flexDirection", v)) YGNodeStyleSetFlexDirection(node->yg, static_cast<YGFlexDirection>(v.as_int32()));
    if (st->get_var("justifyContent", v)) YGNodeStyleSetJustifyContent(node->yg, static_cast<YGJustify>(v.as_int32()));
    if (st->get_var("alignItems", v)) YGNodeStyleSetAlignItems(node->yg, static_cast<YGAlign>(v.as_int32()));
    if (st->get_var("alignSelf", v)) YGNodeStyleSetAlignSelf(node->yg, static_cast<YGAlign>(v.as_int32()));
    if (st->get_var("alignContent", v)) YGNodeStyleSetAlignContent(node->yg, static_cast<YGAlign>(v.as_int32()));
    if (st->get_var("flexWrap", v)) YGNodeStyleSetFlexWrap(node->yg, static_cast<YGWrap>(v.as_int32()));
    if (st->get_var("positionType", v)) YGNodeStyleSetPositionType(node->yg, static_cast<YGPositionType>(v.as_int32()));
    if (st->get_var("display", v)) YGNodeStyleSetDisplay(node->yg, static_cast<YGDisplay>(v.as_int32()));
    if (st->get_var("layoutDirection", v)) YGNodeStyleSetDirection(node->yg, static_cast<YGDirection>(v.as_int32()));
    if (st->get_var("direction", v)) YGNodeStyleSetDirection(node->yg, static_cast<YGDirection>(v.as_int32()));
    if (st->get_var("flex", v)) YGNodeStyleSetFlex(node->yg, static_cast<float>(v.as_real()));
    if (st->get_var("flexGrow", v)) YGNodeStyleSetFlexGrow(node->yg, static_cast<float>(v.as_real()));
    if (st->get_var("flexShrink", v)) YGNodeStyleSetFlexShrink(node->yg, static_cast<float>(v.as_real()));
    if (st->get_var("aspectRatio", v)) YGNodeStyleSetAspectRatio(node->yg, static_cast<float>(v.as_real()));
    if (st->get_var("gap", v)) YGNodeStyleSetGap(node->yg, YGGutterAll, static_cast<float>(v.as_real()));
    if (st->get_var("rowGap", v)) YGNodeStyleSetGap(node->yg, YGGutterRow, static_cast<float>(v.as_real()));
    if (st->get_var("columnGap", v)) YGNodeStyleSetGap(node->yg, YGGutterColumn, static_cast<float>(v.as_real()));

    auto set_edge = [&](std::string_view key, YGEdge edge, int mode) {
        if (!st->get_var(key, v)) return;
        float val = 0.0f;
        YGUnit u = YGUnitUndefined;
        if (!parse_value_unit(v, val, u)) return;
        if (mode == 0) {
            if (u == YGUnitPoint) YGNodeStyleSetPosition(node->yg, edge, val);
            else if (u == YGUnitPercent) YGNodeStyleSetPositionPercent(node->yg, edge, val);
            else if (u == YGUnitAuto) YGNodeStyleSetPositionAuto(node->yg, edge);
        } else if (mode == 1) {
            if (u == YGUnitPoint) YGNodeStyleSetPadding(node->yg, edge, val);
            else if (u == YGUnitPercent) YGNodeStyleSetPaddingPercent(node->yg, edge, val);
        } else {
            if (u == YGUnitPoint) YGNodeStyleSetMargin(node->yg, edge, val);
            else if (u == YGUnitPercent) YGNodeStyleSetMarginPercent(node->yg, edge, val);
            else if (u == YGUnitAuto) YGNodeStyleSetMarginAuto(node->yg, edge);
        }
    };
    set_edge("left", YGEdgeLeft, 0);
    set_edge("top", YGEdgeTop, 0);
    set_edge("right", YGEdgeRight, 0);
    set_edge("bottom", YGEdgeBottom, 0);
    set_edge("padding", YGEdgeAll, 1);
    set_edge("paddingLeft", YGEdgeLeft, 1);
    set_edge("paddingTop", YGEdgeTop, 1);
    set_edge("paddingRight", YGEdgeRight, 1);
    set_edge("paddingBottom", YGEdgeBottom, 1);
    set_edge("margin", YGEdgeAll, 2);
    set_edge("marginLeft", YGEdgeLeft, 2);
    set_edge("marginTop", YGEdgeTop, 2);
    set_edge("marginRight", YGEdgeRight, 2);
    set_edge("marginBottom", YGEdgeBottom, 2);

    if (st->get_var("nodes", v) && v.is_array() && v.as_array()) {
        for (const RValue& child_val : v.as_array()->elements) {
            if (FlexPanelNode* child = create_node(vm, &child_val)) {
                insert_child(node, child, node->children.size());
            }
        }
    }
}

void UiLayerManager::delete_node(FlexPanelNode* node, bool recursive) {
    if (!node || calculating_layout_) return;
    if (node->parent) {
        remove_child(node->parent, node);
    }
    const std::vector<FlexPanelNode*> kids = node->children;
    remove_all_children(node);
    if (recursive) {
        for (FlexPanelNode* c : kids) {
            delete_node(c, true);
        }
    }
    const std::int32_t id = node->id;
    if (node->handle_struct) struct_to_id_.erase(node->handle_struct.get());
    std::erase(ui_layer_root_ids_, id);
    if (node->yg) {
        YGNodeFree(node->yg);
        node->yg = nullptr;
    }
    nodes_.erase(id);
}

FlexPanelNode* UiLayerManager::resolve_node(const RValue& arg) const noexcept {
    if (arg.is_object() && arg.as_object() && arg.as_object()->object_kind() == ObjectKind::Struct) {
        const auto it = struct_to_id_.find(static_cast<const StructObject*>(arg.as_object()));
        if (it != struct_to_id_.end()) {
            const auto nit = nodes_.find(it->second);
            return (nit != nodes_.end()) ? nit->second.get() : nullptr;
        }
    }
    if (arg.is_numeric()) {
        const auto nit = nodes_.find(arg.as_int32());
        return (nit != nodes_.end()) ? nit->second.get() : nullptr;
    }
    return nullptr;
}

FlexPanelNode* UiLayerManager::find_ui_layer(std::string_view name) const noexcept {
    for (std::int32_t id : ui_layer_root_ids_) {
        const auto it = nodes_.find(id);
        if (it != nodes_.end() && it->second && it->second->name == name) {
            return it->second.get();
        }
    }
    return nullptr;
}

FlexPanelNode* UiLayerManager::find_child_by_name(FlexPanelNode* root, std::string_view name) const noexcept {
    if (!root) return nullptr;
    for (FlexPanelNode* c : root->children) {
        if (!c) continue;
        if (c->name == name) return c;
        if (FlexPanelNode* nested = find_child_by_name(c, name)) return nested;
    }
    return nullptr;
}

bool UiLayerManager::insert_child(FlexPanelNode* parent, FlexPanelNode* child, std::size_t index) {
    if (!parent || !child || !parent->yg || !child->yg || parent == child) return false;
    if (calculating_layout_ || YGNodeHasMeasureFunc(parent->yg)) return false;
    for (auto* ancestor = parent; ancestor; ancestor = ancestor->parent) {
        if (ancestor == child) return false;
    }
    if (child->parent) remove_child(child->parent, child);
    const std::size_t clamped = std::min(index, parent->children.size());
    YGNodeInsertChild(parent->yg, child->yg, clamped);
    parent->children.insert(parent->children.begin() + static_cast<std::ptrdiff_t>(clamped), child);
    child->parent = parent;
    return true;
}

bool UiLayerManager::remove_child(FlexPanelNode* parent, FlexPanelNode* child) {
    if (calculating_layout_ || !parent || !child || !parent->yg || !child->yg) return false;
    auto it = std::find(parent->children.begin(), parent->children.end(), child);
    if (it == parent->children.end()) return false;
    YGNodeRemoveChild(parent->yg, child->yg);
    parent->children.erase(it);
    child->parent = nullptr;
    return true;
}

void UiLayerManager::remove_all_children(FlexPanelNode* parent) {
    if (calculating_layout_ || !parent || !parent->yg) return;
    YGNodeRemoveAllChildren(parent->yg);
    for (FlexPanelNode* c : parent->children) {
        if (c) c->parent = nullptr;
    }
    parent->children.clear();
}

void UiLayerManager::set_measure_function(FlexPanelNode* node, YYObjectBase* self, const RValue& fn) {
    if (!node || !node->children.empty() || calculating_layout_) return;
    node->measure_func = fn;
    node->measure_self = fn.is_undefined() ? RValue::make_undefined() : RValue::make_object(self);
    YGMeasureFunc measure = [](YGNodeConstRef yg, float w, YGMeasureMode wm, float h, YGMeasureMode hm) {
        auto* n = static_cast<FlexPanelNode*>(YGNodeGetContext(yg));
        const RValue args[] = {RValue::make_real(w), RValue::make_real(wm),
                               RValue::make_real(h), RValue::make_real(hm)};
        auto* receiver = n->measure_self.as_object();
        auto res = n->vm->call_value(n->measure_func, receiver, receiver, args, 4);
        YGSize size{};
        if (res && res.value().is_object()) {
            auto* st = res.value().as_object();
            RValue value;
            if (st->get_var("width", value)) size.width = static_cast<float>(value.as_real());
            if (st->get_var("height", value)) size.height = static_cast<float>(value.as_real());
        }
        return size;
    };
    if (YGNodeHasMeasureFunc(node->yg)) YGNodeMarkDirty(node->yg);
    YGNodeSetMeasureFunc(node->yg, fn.is_undefined() ? nullptr : measure);
    if (!fn.is_undefined()) YGNodeMarkDirty(node->yg);
}

void UiLayerManager::calculate_layout(FlexPanelNode* root, float width, float height, int direction) {
    if (calculating_layout_ || !root || !root->yg) return;
    calculating_layout_ = true;
    const YGDirection dir = (direction == 2) ? YGDirectionRTL : YGDirectionLTR;
    YGNodeCalculateLayout(root->yg, width, height, dir);
    calculating_layout_ = false;
}

RValue UiLayerManager::get_layout_position_struct(Vm& vm, const FlexPanelNode* node, bool relative) const {
    StructObject* st = vm.heap().alloc_struct();
    if (!node || !node->yg) return RValue::make_object(st);
    float left = finite_or_zero(YGNodeLayoutGetLeft(node->yg));
    float top = finite_or_zero(YGNodeLayoutGetTop(node->yg));
    if (!relative) {
        const FlexPanelNode* p = node->parent;
        while (p && p->yg) {
            left += finite_or_zero(YGNodeLayoutGetLeft(p->yg));
            top += finite_or_zero(YGNodeLayoutGetTop(p->yg));
            p = p->parent;
        }
    }
    const float w = finite_or_zero(YGNodeLayoutGetWidth(node->yg));
    const float h = finite_or_zero(YGNodeLayoutGetHeight(node->yg));
    st->set_var("left", RValue::make_real(left));
    st->set_var("top", RValue::make_real(top));
    st->set_var("width", RValue::make_real(w));
    st->set_var("height", RValue::make_real(h));
    st->set_var("right", RValue::make_real(left + w));
    st->set_var("bottom", RValue::make_real(top + h));
    st->set_var("paddingLeft", RValue::make_real(finite_or_zero(YGNodeLayoutGetPadding(node->yg, YGEdgeLeft))));
    st->set_var("paddingTop", RValue::make_real(finite_or_zero(YGNodeLayoutGetPadding(node->yg, YGEdgeTop))));
    st->set_var("paddingRight", RValue::make_real(finite_or_zero(YGNodeLayoutGetPadding(node->yg, YGEdgeRight))));
    st->set_var("paddingBottom", RValue::make_real(finite_or_zero(YGNodeLayoutGetPadding(node->yg, YGEdgeBottom))));
    st->set_var("marginLeft", RValue::make_real(finite_or_zero(YGNodeLayoutGetMargin(node->yg, YGEdgeLeft))));
    st->set_var("marginTop", RValue::make_real(finite_or_zero(YGNodeLayoutGetMargin(node->yg, YGEdgeTop))));
    st->set_var("marginRight", RValue::make_real(finite_or_zero(YGNodeLayoutGetMargin(node->yg, YGEdgeRight))));
    st->set_var("marginBottom", RValue::make_real(finite_or_zero(YGNodeLayoutGetMargin(node->yg, YGEdgeBottom))));
    return RValue::make_object(st);
}

RValue UiLayerManager::node_to_struct(Vm& vm, const FlexPanelNode* node) const {
    StructObject* st = vm.heap().alloc_struct();
    if (!node || !node->yg) return RValue::make_object(st);
    st->set_var("name", RValue::make_string(node->name));
    if (node->data_struct) st->set_var("data", RValue::make_object(node->data_struct.get()));
    const YGValue w = YGNodeStyleGetWidth(node->yg);
    if (w.unit == YGUnitPoint) st->set_var("width", RValue::make_real(w.value));
    const YGValue h = YGNodeStyleGetHeight(node->yg);
    if (h.unit == YGUnitPoint) st->set_var("height", RValue::make_real(h.value));
    st->set_var("flexDirection", RValue::make_real(static_cast<double>(YGNodeStyleGetFlexDirection(node->yg))));
    st->set_var("justifyContent", RValue::make_real(static_cast<double>(YGNodeStyleGetJustifyContent(node->yg))));
    st->set_var("alignItems", RValue::make_real(static_cast<double>(YGNodeStyleGetAlignItems(node->yg))));
    RefArray* kids = vm.heap().alloc_array(node->children.size(), vm.current_array_owner());
    for (std::size_t i = 0; i < node->children.size(); ++i) {
        kids->elements[i] = node_to_struct(vm, node->children[i]);
    }
    st->set_var("nodes", RValue::make_array(kids));
    return RValue::make_object(st);
}

FlexPanelNode* UiLayerManager::build_from_wad_node(Vm& vm, const UiLayerNodeAsset& a, bool is_root) {
    FlexPanelNode* node = create_node(vm, nullptr);
    node->name = a.name;
    node->is_ui_layer_root = is_root;
    node->draw_space = a.draw_space;
    node->visible = a.visible;
    node->wad_node_type = a.node_type;
    node->wad_sprite = a.sprite;
    node->wad_text = a.text;

    YGNodeRef yg = node->yg;
    apply_flex_dim_width(yg, a.width);
    apply_flex_dim_height(yg, a.height);
    apply_flex_min_width(yg, a.min_width);
    apply_flex_min_height(yg, a.min_height);
    apply_flex_max_width(yg, a.max_width);
    apply_flex_max_height(yg, a.max_height);
    apply_flex_pos(yg, YGEdgeLeft, a.pos_left);
    apply_flex_pos(yg, YGEdgeRight, a.pos_right);
    apply_flex_pos(yg, YGEdgeTop, a.pos_top);
    apply_flex_pos(yg, YGEdgeBottom, a.pos_bottom);
    apply_flex_margin(yg, YGEdgeLeft, a.margin_left);
    apply_flex_margin(yg, YGEdgeRight, a.margin_right);
    apply_flex_margin(yg, YGEdgeTop, a.margin_top);
    apply_flex_margin(yg, YGEdgeBottom, a.margin_bottom);
    apply_flex_padding(yg, YGEdgeLeft, a.flex_props.padding_left);
    apply_flex_padding(yg, YGEdgeRight, a.flex_props.padding_right);
    apply_flex_padding(yg, YGEdgeTop, a.flex_props.padding_top);
    apply_flex_padding(yg, YGEdgeBottom, a.flex_props.padding_bottom);

    if (a.flex_grow != 0.0f) YGNodeStyleSetFlexGrow(yg, a.flex_grow);
    YGNodeStyleSetFlexShrink(yg, a.flex_shrink);
    if (a.position_type >= 0 && a.position_type <= 2) {
        YGNodeStyleSetPositionType(yg, static_cast<YGPositionType>(a.position_type));
    }
    if (a.align_self >= 0 && a.align_self <= 8) {
        YGNodeStyleSetAlignSelf(yg, static_cast<YGAlign>(a.align_self));
    }
    if (a.flex_props.flex_direction >= 0 && a.flex_props.flex_direction <= 3) {
        YGNodeStyleSetFlexDirection(yg, static_cast<YGFlexDirection>(a.flex_props.flex_direction));
    }
    if (a.flex_props.flex_wrap >= 0 && a.flex_props.flex_wrap <= 2) {
        YGNodeStyleSetFlexWrap(yg, static_cast<YGWrap>(a.flex_props.flex_wrap));
    }
    if (a.flex_props.align_items >= 0 && a.flex_props.align_items <= 8) {
        YGNodeStyleSetAlignItems(yg, static_cast<YGAlign>(a.flex_props.align_items));
    }
    if (a.flex_props.align_content >= 0 && a.flex_props.align_content <= 8) {
        YGNodeStyleSetAlignContent(yg, static_cast<YGAlign>(a.flex_props.align_content));
    }
    if (a.flex_props.justify_content >= 0 && a.flex_props.justify_content <= 5) {
        YGNodeStyleSetJustifyContent(yg, static_cast<YGJustify>(a.flex_props.justify_content));
    }
    if (a.flex_props.gap_row > 0.0f) YGNodeStyleSetGap(yg, YGGutterRow, a.flex_props.gap_row);
    if (a.flex_props.gap_column > 0.0f) YGNodeStyleSetGap(yg, YGGutterColumn, a.flex_props.gap_column);

    for (const UiLayerNodeAsset& child_asset : a.children) {
        if (FlexPanelNode* child = build_from_wad_node(vm, child_asset, false)) {
            insert_child(node, child, node->children.size());
        }
    }
    return node;
}

void UiLayerManager::load_from_wad(const GameData& data, Vm& vm) {
    // Only clear existing WAD UI layer roots
    const std::vector<std::int32_t> old_roots = ui_layer_root_ids_;
    for (std::int32_t rid : old_roots) {
        if (auto it = nodes_.find(rid); it != nodes_.end()) {
            delete_node(it->second.get(), true);
        }
    }
    ui_layer_root_ids_.clear();

    for (const UiLayerNodeAsset& root_asset : data.ui_layers) {
        if (FlexPanelNode* root = build_from_wad_node(vm, root_asset, true)) {
            ui_layer_root_ids_.push_back(root->id);
        }
    }
}

void UiLayerManager::render_node_recursive(
    const FlexPanelNode* node,
    float offset_x, float offset_y,
    Renderer2D& renderer,
    const SequenceManager* sequences) const {
    if (!node || !node->yg || !node->visible) return;
    if (YGNodeStyleGetDisplay(node->yg) == YGDisplayNone) return;

    const float x = offset_x + finite_or_zero(YGNodeLayoutGetLeft(node->yg));
    const float y = offset_y + finite_or_zero(YGNodeLayoutGetTop(node->yg));
    const float w = finite_or_zero(YGNodeLayoutGetWidth(node->yg));
    const float h = finite_or_zero(YGNodeLayoutGetHeight(node->yg));

    if (node->wad_node_type == 5 && node->wad_sprite.sprite_index >= 0) {
        const std::uint32_t bgr = node->wad_sprite.color & 0x00FFFFFFu;
        const float alpha = static_cast<float>((node->wad_sprite.color >> 24u) & 0xFFu) / 255.0f;
        if (w > 0.0f && h > 0.0f) {
            renderer.draw_sprite_stretched(
                node->wad_sprite.sprite_index,
                static_cast<std::int32_t>(std::floor(node->wad_sprite.frame_index)),
                x, y, w, h, bgr, alpha);
        } else {
            renderer.draw_sprite(
                node->wad_sprite.sprite_index,
                static_cast<std::int32_t>(std::floor(node->wad_sprite.frame_index)),
                x, y, node->wad_sprite.scale_x, node->wad_sprite.scale_y,
                node->wad_sprite.rotation, bgr, alpha);
        }
    } else if (node->wad_node_type == 6 && !node->wad_text.text.empty()) {
        const std::int32_t prev_f = renderer.get_font();
        if (node->wad_text.font_index >= 0) renderer.set_font(node->wad_text.font_index);
        const std::uint32_t bgr = node->wad_text.color & 0x00FFFFFFu;
        const float alpha = static_cast<float>((node->wad_text.color >> 24u) & 0xFFu) / 255.0f;
        renderer.draw_text(
            node->wad_text.text, x, y,
            node->wad_text.scale_x, node->wad_text.scale_y, node->wad_text.rotation,
            bgr, alpha, -1.0f, (node->wad_text.wrap && w > 0.0f) ? w : -1.0f);
        renderer.set_font(prev_f);
    } else if (node->wad_node_type == 4 && sequences && node->seq_inst_id >= 0) {
        if (const RuntimeSequenceInstance* si = sequences->get_instance(node->seq_inst_id)) {
            sequences->render_instance(*si, renderer, static_cast<double>(x), static_cast<double>(y));
        }
    }

    for (const FlexPanelNode* child : node->children) {
        render_node_recursive(child, x, y, renderer, sequences);
    }
}

void UiLayerManager::render_ui_layers(
    std::int32_t draw_space,
    float viewport_x, float viewport_y,
    float viewport_w, float viewport_h,
    Renderer2D& renderer,
    const SequenceManager* sequences) {
    if (ui_layer_root_ids_.empty()) return;
    for (std::int32_t rid : ui_layer_root_ids_) {
        auto it = nodes_.find(rid);
        if (it == nodes_.end() || !it->second) continue;
        FlexPanelNode* root = it->second.get();
        if (!root->visible || root->draw_space != draw_space) continue;
        calculate_layout(root, viewport_w, viewport_h, 1);
        render_node_recursive(root, viewport_x, viewport_y, renderer, sequences);
    }
}

} // namespace gms
