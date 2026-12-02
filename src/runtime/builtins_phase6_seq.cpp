#include "runtime/builtins_phase6.h"

#include "runtime/game_runtime.h"
#include "runtime/sequence_manager.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

inline RuntimeSequenceInstance* resolve_seq_elem(GameRuntime* r, std::int32_t el_id) noexcept {
    if (!r) return nullptr;
    const RuntimeLayerElement* el = r->target_layers().get_element(el_id);
    if (!el || el->type != LayerElementType::Sequence) return nullptr;
    return r->sequences().get_instance(el->seq_inst_id);
}

} // namespace

void register_phase6_sequence_builtins(GameRuntime& runtime) {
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
    // Asset Particle Systems (PSEM / PSYS) — Overrides & GM 2023+ API
    // =========================================================================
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
    vm.register_builtin("part_system_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            const std::int32_t sys = a[0].as_int32();
            r->layers().detach_particle_system(sys);
            r->particles().system_destroy(sys);
        }
        return RValue::make_undefined();
    });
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

} // namespace gms
