#include "runtime/game_save.h"

#include <algorithm>

namespace gms {
namespace {

const SaveArchive::VariableSlots& variable_slots(SaveArchive& ar, Vm& vm) {
    if (ar.variable_slots) return *ar.variable_slots;
    auto& slots = ar.variable_slots.emplace();
    const GameData& data = vm.game_data();
    // Counts and sparse slot indices are read from the same WAD as the code.
    // Accept at most as many slots as the maximum VARI operand (24 bits).
    if (data.vari_count1 > 0x1000000u || data.vari_count2 > 0x1000000u) {
        ar.fail();
        return slots;
    }
    slots.globals.assign(data.vari_count1, YYObjectBase::kInvalidVarId);
    slots.instances.assign(data.vari_count2 ? data.vari_count2 : 2u, YYObjectBase::kInvalidVarId);
    for (const auto& symbol : vm.program().var_symbols) {
        if (symbol.var_id < 0 || (symbol.instance_type != -5 && symbol.instance_type != -1)) continue;
        auto& table = symbol.instance_type == -5 ? slots.globals : slots.instances;
        const auto index = static_cast<std::size_t>(symbol.var_id);
        if (index < table.size()) table[index] = symbol.name_id;
    }
    return slots;
}

void expected_marker(SaveArchive& ar, std::int32_t expected) {
    auto actual = expected;
    ar.i32(actual);
    if (actual != expected) ar.fail();
}

// In the original scalar/row formats slot zero is the unindexed value
// (also returned for [0,0]). Each other element uses a 32000-column row.
const RefArray* row_at(const RefArray& array, std::size_t row) {
    if (!array.is_legacy_2d) return row == 0 ? &array : nullptr;
    const auto& value = array.get(row);
    return value.is_array() ? value.v.arr : nullptr;
}

void value_record(SaveArchive&, Vm&, RValue&, std::vector<const RefArray*>&);

void legacy_scalar(SaveArchive& ar, RValue& value) {
    std::int32_t type = value.is_string() ? 1 : 0;
    double number = value.is_numeric() ? value.as_real() : 0.0;
    std::string str = value.is_string() ? std::string(value.as_string_view()) :
                      (ar.version == 850 ? "\x04" : "");
    ar.i32(type);
    ar.f64(number);
    ar.string(str);
    if (ar.reading()) value = type == 1 ? RValue::make_string(std::move(str)) : RValue::make_real(number);
}

void array_rows(SaveArchive& ar, Vm& vm, RValue& value,
                std::vector<const RefArray*>& ancestors, bool old_elements) {
    const RefArray* source = !ar.reading() && value.is_array() ? value.v.arr : nullptr;
    const auto nrows = ar.count(source ? (source->is_legacy_2d ? source->length() : 1u) : 0u, 4);
    if (!ar.good() || (old_elements && nrows == 0)) return;
    RefArray* target = nullptr;
    RValue scalar;
    if (ar.reading()) {
        scalar = std::move(value);
        target = vm.heap().alloc_array(nrows > 1 ? nrows : 0, 0);
        target->is_legacy_2d = nrows > 1;
        value = RValue::make_array(target);
    }
    for (int r = 0; r < nrows && ar.good(); ++r) {
        const RefArray* src_row = source ? row_at(*source, r) : nullptr;
        const auto ncols = ar.count(src_row ? src_row->length() : 0u, old_elements ? 13 : 4);
        if (!ar.good()) return;
        RefArray* dst_row = nullptr;
        if (target) {
            // Row zero can have no allocated columns while the separately
            // serialized scalar still supplies its first element.
            const auto size = old_elements && r == 0 ? std::max(1, ncols) : ncols;
            if (nrows == 1) {
                target->resize(size);
                dst_row = target;
            } else if (size != 0) {
                dst_row = vm.heap().alloc_array(size, 0);
                target->set(r, RValue::make_array(dst_row));
            }
        }
        for (int c = 0; c < ncols && ar.good(); ++c) {
            RValue element = src_row ? src_row->get(c) : RValue{};
            if (old_elements) legacy_scalar(ar, element);
            else value_record(ar, vm, element, ancestors);
            if (dst_row) dst_row->set(c, std::move(element));
        }
        if (dst_row && old_elements && r == 0) dst_row->set(0, std::move(scalar));
    }
}

void value_record(SaveArchive& ar, Vm& vm, RValue& value, std::vector<const RefArray*>& ancestors) {
    // The old runners store arithmetic/boolean results as doubles. Preserve
    // their value when our VM happens to carry a narrower arithmetic type.
    const bool typed_numbers = ar.wad_version >= 16;
    int type = static_cast<int>(value.kind);
    if (value.kind == ValueKind::Unset) type = 0xFFFFFF;
    if (!typed_numbers && value.is_numeric()) type = 0;
    ar.i32(type);
    if (!ar.good()) return;
    switch (type) {
        case 0:
        case 13: {
            if (type == 13 && !typed_numbers) {
                if (ar.reading()) value = RValue::make_bool(false);
                break;
            }
            double d = value.as_real();
            ar.f64(d);
            if (ar.reading()) value = type == 13 ? RValue::make_bool(d != 0) : RValue::make_real(d);
            break;
        }
        case 1: {
            std::string s(value.as_string_view());
            ar.string(s);
            if (ar.reading()) value = RValue::make_string(std::move(s));
            break;
        }
        case 2: {
            const RefArray* arr = value.is_array() ? value.v.arr : nullptr;
            if (ancestors.size() >= 256 ||
                (!ar.reading() && std::find(ancestors.begin(), ancestors.end(), arr) != ancestors.end())) {
                ar.fail();
                return;
            }
            ancestors.push_back(arr);
            array_rows(ar, vm, value, ancestors, false);
            ancestors.pop_back();
            break;
        }
        case 7: {
            std::int32_t n = value.as_int32();
            if (typed_numbers) ar.i32(n);
            if (ar.reading()) value = RValue::make_int32(n);
            break;
        }
        case 10:
        case 3: {
            // A process pointer from a saved game is never a live host pointer.
            std::int64_t n = type == 10 ? value.as_int64() : 0;
            if (typed_numbers) ar.i64(n);
            if (ar.reading()) value = type == 10 ? RValue::make_int64(n) : RValue::make_ptr(nullptr);
            break;
        }
        case 0xFFFFFF:
            if (ar.reading()) value = RValue::make_unset();
            break;
        default:
            // GMS1 emits only the tag for undefined and opaque values.
            if (ar.reading()) value = RValue::make_undefined();
            break;
    }
}

void dynamic_variables(SaveArchive& ar, Vm& vm, YYObjectBase& obj) {
    if (ar.version == 540) expected_marker(ar, 442);
    const auto count = ar.count(obj.var_count(), 5);
    std::vector<const RefArray*> ancestors;
    for (int i = 0; i < count && ar.good(); ++i) {
        auto name_id = ar.reading() ? YYObjectBase::kInvalidVarId : obj.var_order_ids()[i];
        if (ar.version == 540) {
            std::int32_t id = ar.reading() ? 0 : vm.heap().legacy_variable_id(name_id);
            ar.i32(id);
            if (!ar.good() || id < 100000) { ar.fail(); return; }
            if (ar.reading()) {
                name_id = vm.heap().legacy_field_id(id);
                if (name_id == YYObjectBase::kInvalidVarId) { ar.fail(); return; }
            }
        } else {
            std::string name = ar.reading() ? std::string{} : vm.heap().var_name_by_id(name_id);
            ar.string(name);
            if (!ar.good()) return;
            if (ar.reading()) name_id = vm.heap().intern_var_name(name);
        }
        RValue value = ar.reading() ? RValue{} : *obj.find_own_var_id(name_id);
        if (ar.wad_version <= 13) {
            const RefArray* first_row = value.is_array() ? row_at(*value.v.arr, 0) : nullptr;
            RValue scalar = first_row ? first_row->get(0) : value;
            legacy_scalar(ar, scalar);
            if (ar.reading()) value = std::move(scalar);
            array_rows(ar, vm, value, ancestors, true);
        } else {
            value_record(ar, vm, value, ancestors);
        }
        if (ar.reading() && ar.good()) obj.set_var_id(name_id, std::move(value));
    }
}

void fixed_variables(SaveArchive& ar, Vm& vm, YYObjectBase& obj, bool global) {
    const auto& slots = variable_slots(ar, vm);
    const auto& names = global ? slots.globals : slots.instances;
    const auto count = ar.count(names.size(), 4);
    if (!ar.good() || static_cast<std::size_t>(count) != names.size()) {
        ar.fail();
        return;
    }
    std::vector<const RefArray*> ancestors;
    for (const auto name : names) {
        const RValue* stored = !ar.reading() ? obj.find_own_var_id(name) : nullptr;
        RValue value = stored ? *stored : RValue::make_unset();
        value_record(ar, vm, value, ancestors);
        if (!ar.good()) return;
        if (ar.reading() && name != YYObjectBase::kInvalidVarId && value.kind != ValueKind::Unset) {
            obj.set_var_id(name, std::move(value));
        }
    }
}

} // namespace

void save_global_variables(SaveArchive& ar, Vm& vm, GlobalScope& scope) {
    if (ar.version == 540) expected_marker(ar, 700);
    if (ar.wad_version < 15) dynamic_variables(ar, vm, scope);
    else fixed_variables(ar, vm, scope, true);

    auto& declarations = scope.declared_variables;
    const auto count = ar.count(declarations.size(), 4);
    if (!ar.good()) return;
    if (ar.reading()) declarations.resize(count);
    for (auto& flag : declarations) ar.i32(flag);
}

void save_instance(SaveArchive& ar, Vm& vm, InstanceObject& inst) {
    const bool old_file = ar.version == 540;
    bool deactivated = !inst.active;
    auto real = [&ar, old_file](double& v) {
        if (old_file) ar.f64(v);
        else ar.f32(v);
    };
    ar.i32(inst.instance_id);
    if (ar.wad_version >= 14) ar.i32(deactivated);
    if (!old_file) ar.i32(inst.object_index);
    ar.i32(inst.sprite_index);
    real(inst.image_index);
    real(inst.image_speed);
    real(inst.image_xscale);
    real(inst.image_yscale);
    real(inst.image_angle);
    real(inst.image_alpha);
    ar.u32(inst.image_blend);
    ar.i32(inst.mask_index);
    real(inst.depth);

    const int mask_index = inst.mask_index >= 0 ? inst.mask_index : inst.sprite_index;
    const SpriteAsset* sprite = ar.reading() ? nullptr : vm.lookup_sprite(mask_index);
    bool precise = sprite && sprite->sep_masks != 0;
    ar.i32(precise);
    real(inst.x);
    real(inst.y);
    real(inst.xstart);
    real(inst.ystart);
    real(inst.xprevious);
    real(inst.yprevious);
    real(inst.direction);
    real(inst.speed);
    real(inst.friction);
    real(inst.gravity_direction);
    real(inst.gravity);
    real(inst.hspeed);
    real(inst.vspeed);
    InstanceBBox box;
    if (!ar.reading()) {
        box = vm.compute_instance_bbox(inst, inst.x, inst.y);
        if (box.valid) {
            box.right = std::ceil(box.right) - 1;
            box.bottom = std::ceil(box.bottom) - 1;
        } else {
            box.left = box.right = inst.x;
            box.top = box.bottom = inst.y;
        }
    }
    ar.i32(box.left);
    ar.i32(box.right);
    ar.i32(box.top);
    ar.i32(box.bottom);
    ar.i32(inst.visible);
    ar.i32(inst.solid);
    ar.i32(inst.persistent);
    if (old_file) ar.i32(inst.object_index);
    for (auto& alarm : inst.alarm) ar.i32(alarm);
    ar.i32(inst.destroyed);
    if (ar.wad_version < 14) ar.i32(deactivated);
    ar.i32(inst.path_index);
    real(inst.path_position);
    real(inst.path_positionprevious);
    real(inst.path_speed);
    real(inst.path_scale);
    real(inst.path_orientation);
    ar.i32(inst.path_endaction);
    real(inst.path_xstart);
    real(inst.path_ystart);
    ar.i32(inst.timeline_index);
    if (ar.wad_version >= 14) real(inst.timeline_prevposition);
    real(inst.timeline_position);
    real(inst.timeline_speed);
    ar.i32(inst.timeline_running);
    ar.i32(inst.timeline_loop);
    if (old_file) {
        std::string creation_code;
        ar.string(creation_code);
    }
    if (ar.wad_version >= 14) {
        bool outside = box.right < 0 || box.bottom < 0 || box.left >= vm.room_width() || box.top >= vm.room_height();
        ar.i32(outside);
    }
    if (ar.wad_version >= 16) {
        std::int32_t layer = -1;
        ar.i32(layer);
    }
    if (ar.wad_version < 15 || (vm.game_data().gen8.info_flags & 0x8000u)) dynamic_variables(ar, vm, inst);
    if (ar.wad_version >= 15) fixed_variables(ar, vm, inst, false);
    if (ar.reading()) {
        inst.active = !deactivated;
        inst.current_depth = inst.depth;
        inst.mark_bbox_dirty();
    }
}

} // namespace gms
