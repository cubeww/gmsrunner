#pragma once

#include "vm/rvalue.h"
#include "vm/yy_object.h"
#include "wad/game_data.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct YGNode;
using YGNodeRef = YGNode*;

namespace gms {

class Renderer2D;
class SequenceManager;
class Vm;

struct FlexPanelNode {
    std::int32_t id = -1;
    YGNodeRef yg = nullptr;
    std::string name;
    StructHandle handle_struct;
    StructHandle data_struct;
    Vm* vm = nullptr;
    RValue measure_self;
    RValue measure_func = RValue::make_undefined();

    FlexPanelNode* parent = nullptr;
    std::vector<FlexPanelNode*> children;

    // Optional UILR WAD layer metadata
    bool is_ui_layer_root = false;
    std::int32_t draw_space = 1; // 1=GUI, 2=View
    bool visible = true;
    std::int32_t wad_node_type = 1; // 0=UILayer, 1=FlexPanel, 3=Instance, 4=Sequence, 5=Sprite, 6=Text
    LayerSpriteAsset wad_sprite{};
    LayerTextAsset wad_text{};
    std::int32_t seq_inst_id = -1;
};

// Yoga-powered Flexbox UI Layer & FlexPanel engine (`UILR`, `flexpanel_*`, `layer_ui_*`).
class UiLayerManager {
public:
    UiLayerManager() = default;
    ~UiLayerManager();

    UiLayerManager(const UiLayerManager&) = delete;
    UiLayerManager& operator=(const UiLayerManager&) = delete;

    void clear_all();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;

    // Load WAD 17 UILR chunk nodes into Yoga trees
    void load_from_wad(const GameData& data, Vm& vm);

    // Core flexpanel_* API
    FlexPanelNode* create_node(Vm& vm, const RValue* init_struct = nullptr);
    void delete_node(FlexPanelNode* node, bool recursive = true);
    [[nodiscard]] FlexPanelNode* resolve_node(const RValue& arg) const noexcept;
    [[nodiscard]] FlexPanelNode* find_ui_layer(std::string_view name) const noexcept;
    [[nodiscard]] FlexPanelNode* find_child_by_name(FlexPanelNode* root, std::string_view name) const noexcept;

    bool insert_child(FlexPanelNode* parent, FlexPanelNode* child, std::size_t index);
    bool remove_child(FlexPanelNode* parent, FlexPanelNode* child);
    void remove_all_children(FlexPanelNode* parent);

    void set_measure_function(FlexPanelNode* node, YYObjectBase* self, const RValue& fn);
    void calculate_layout(FlexPanelNode* root, float width, float height, int direction = 1);
    RValue get_layout_position_struct(Vm& vm, const FlexPanelNode* node, bool relative = false) const;
    RValue node_to_struct(Vm& vm, const FlexPanelNode* node) const;

    // Render WAD UILR layers for draw_space (1=GUI, 2=View)
    void render_ui_layers(
        std::int32_t draw_space,
        float viewport_x, float viewport_y,
        float viewport_w, float viewport_h,
        Renderer2D& renderer,
        const SequenceManager* sequences = nullptr);

private:
    FlexPanelNode* build_from_wad_node(Vm& vm, const UiLayerNodeAsset& asset, bool is_root);
    void apply_init_struct(Vm& vm, FlexPanelNode* node, const StructObject* st);
    void render_node_recursive(
        const FlexPanelNode* node,
        float offset_x, float offset_y,
        Renderer2D& renderer,
        const SequenceManager* sequences) const;

    std::unordered_map<std::int32_t, std::unique_ptr<FlexPanelNode>> nodes_;
    std::unordered_map<const StructObject*, std::int32_t> struct_to_id_;
    std::vector<std::int32_t> ui_layer_root_ids_;
    bool calculating_layout_ = false;
    std::int32_t next_id_ = 1;
};

} // namespace gms
