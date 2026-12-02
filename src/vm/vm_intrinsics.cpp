#include "vm/vm_intrinsics.h"

#include "core/log.h"
#include "vm/vm.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace gms {

namespace {

// ---------------------------------------------------------------------------
// Compiler Intrinsics (@@...@@)
// ---------------------------------------------------------------------------

RValue bi_new_gml_array(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    RefArray* arr = vm.heap().alloc_array(0u, vm.current_array_owner());
    arr->elements.reserve(argc);
    for (std::size_t i = 0; i < argc; ++i) {
        arr->elements.push_back(args[i]);
    }
    return RValue::make_array(arr);
}

std::string strip_script_prefix(std::string_view raw) {
    constexpr std::string_view kGmlScript = "gml_Script_";
    constexpr std::string_view kGmlGlobal = "gml_GlobalScript_";
    if (raw.rfind(kGmlScript, 0) == 0) raw.remove_prefix(kGmlScript.size());
    else if (raw.rfind(kGmlGlobal, 0) == 0) raw.remove_prefix(kGmlGlobal.size());
    return std::string(raw);
}

std::string resolve_callable_name(const Vm& vm, const RValue& fn) {
    if (fn.is_method()) {
        const auto* m = static_cast<const MethodObject*>(fn.v.obj);
        if (m->code_id >= 0 && static_cast<std::size_t>(m->code_id) < vm.program().code_entries.size()) {
            return strip_script_prefix(vm.program().code_entries[static_cast<std::size_t>(m->code_id)].name);
        }
        if (m->func_id >= 0 && static_cast<std::size_t>(m->func_id) < vm.program().func_symbols.size()) {
            return strip_script_prefix(vm.program().func_symbols[static_cast<std::size_t>(m->func_id)].name);
        }
        if (m->builtin_index >= 0 && static_cast<std::size_t>(m->builtin_index) < vm.builtin_names().size()) {
            return vm.builtin_names()[static_cast<std::size_t>(m->builtin_index)];
        }
    } else if (fn.is_ref()) {
        const std::int32_t idx = fn.ref_index();
        if (fn.ref_type() == AssetRefType::Function &&
            idx >= 0 && static_cast<std::size_t>(idx) < vm.program().func_symbols.size()) {
            return strip_script_prefix(vm.program().func_symbols[static_cast<std::size_t>(idx)].name);
        }
        if (fn.ref_type() == AssetRefType::Script &&
            idx >= 0 && static_cast<std::size_t>(idx) < vm.game_data().scripts.size()) {
            return strip_script_prefix(vm.game_data().scripts[static_cast<std::size_t>(idx)].name);
        }
    } else if (fn.is_numeric()) {
        std::int32_t sid = fn.as_int32();
        if (sid >= 100000) sid -= 100000;
        if (sid >= 0 && static_cast<std::size_t>(sid) < vm.game_data().scripts.size()) {
            return strip_script_prefix(vm.game_data().scripts[static_cast<std::size_t>(sid)].name);
        }
    }
    return {};
}

RValue bi_new_gml_object(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    StructObject* obj = vm.heap().alloc_struct();
    if (argc == 0u) {
        return RValue::make_object(obj);
    }
    // args[0] is the constructor method/function; args[1..argc-1] are constructor arguments.
    const RValue& ctor = args[0];
    obj->constructor_name = resolve_callable_name(vm, ctor);
    const RValue* ctor_args = (argc > 1u) ? (args + 1u) : nullptr;
    const std::size_t ctor_argc = argc - 1u;

    // Protect obj with an RValue handle while the constructor executes.
    RValue obj_handle = RValue::make_object(obj);
    const auto res = vm.call_value(ctor, obj, self, ctor_args, ctor_argc, true);
    if (!res) {
        return RValue::make_undefined();
    }
    return obj_handle;
}

RValue bi_new_object(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_object(vm.heap().alloc_struct());
}

RValue bi_this(Vm&, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    return (self != nullptr) ? RValue::make_object(self) : RValue::make_undefined();
}

RValue bi_other(Vm&, YYObjectBase*, YYObjectBase* other, const RValue*, std::size_t) {
    return (other != nullptr) ? RValue::make_object(other) : RValue::make_undefined();
}

RValue bi_global(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_object(&vm.global_scope());
}

RValue bi_null_object(Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_ptr(nullptr);
}

RValue bi_set_static(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
    StaticObject* st = vm.current_static_scope();
    if (st != nullptr && st->constructor_name.empty()) {
        if (const CallFrame* cf = vm.current_frame(); cf != nullptr &&
            cf->code_id < vm.program().code_entries.size()) {
            st->constructor_name = strip_script_prefix(vm.program().code_entries[cf->code_id].name);
        }
    }
    if (self != nullptr && st != nullptr && self != st) {
        self->set_prototype(st);
    }
    return RValue::make_undefined();
}

RValue bi_copy_static(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) {
        return RValue::make_undefined();
    }
    StaticObject* cur_static = vm.current_static_scope();
    if (cur_static == nullptr) {
        return RValue::make_undefined();
    }
    if (cur_static->constructor_name.empty()) {
        if (const CallFrame* cf = vm.current_frame(); cf != nullptr &&
            cf->code_id < vm.program().code_entries.size()) {
            cur_static->constructor_name = strip_script_prefix(vm.program().code_entries[cf->code_id].name);
        }
    }

    std::int32_t parent_code_id = -1;
    if (args[0].is_method()) {
        parent_code_id = static_cast<MethodObject*>(args[0].v.obj)->code_id;
    } else if (args[0].is_ref() && args[0].ref_type() == AssetRefType::Function) {
        const std::int32_t fid = args[0].ref_index();
        if (fid >= 0 && static_cast<std::size_t>(fid) < vm.program().func_symbols.size()) {
            parent_code_id = vm.program().func_symbols[static_cast<std::size_t>(fid)].code_id;
        }
    } else {
        std::int32_t sid = args[0].as_int32();
        if (sid >= 100000) sid -= 100000;
        if (sid >= 0 && static_cast<std::size_t>(sid) < vm.game_data().scripts.size()) {
            parent_code_id = vm.game_data().scripts[static_cast<std::size_t>(sid)].code_id;
        }
    }

    if (parent_code_id >= 0) {
        StaticObject* parent_static = vm.get_or_create_static_scope(static_cast<std::uint32_t>(parent_code_id));
        if (parent_static != nullptr && parent_static != cur_static) {
            if (parent_static->constructor_name.empty() &&
                static_cast<std::size_t>(parent_code_id) < vm.program().code_entries.size()) {
                parent_static->constructor_name = strip_script_prefix(
                    vm.program().code_entries[static_cast<std::size_t>(parent_code_id)].name);
            }
            cur_static->set_prototype(parent_static);
        }
    }
    return RValue::make_undefined();
}

RValue bi_get_instance(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) {
        return RValue::make_undefined();
    }
    YYObjectBase* obj = vm.resolve_object_target(args[0], self);
    return (obj != nullptr) ? RValue::make_object(obj) : RValue::make_undefined();
}

RValue bi_try_hook(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t catch_off = (argc >= 1u) ? args[0].as_int32() : -1;
    const std::int32_t finally_off = (argc >= 2u) ? args[1].as_int32() : -1;
    vm.try_hook(catch_off, finally_off);
    return RValue::make_undefined();
}

RValue bi_try_unhook(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.try_unhook();
    return RValue::make_undefined();
}

RValue bi_finish_catch(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.finish_catch();
    return RValue::make_undefined();
}

RValue bi_finish_finally(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.finish_finally();
    return RValue::make_undefined();
}

RValue bi_throw(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    vm.throw_value(argc >= 1u ? args[0] : RValue::make_undefined());
    return RValue::make_undefined();
}

RValue bi_typeof(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_string(argc >= 1u ? args[0].gml_typeof() : "undefined");
}

RValue bi_string_intrinsic(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) {
        return RValue::make_string(std::string_view{});
    }
    return RValue::make_string(args[0].to_gml_string());
}

// ---------------------------------------------------------------------------
// Core Methods, Structs, Variables & Introspection
// ---------------------------------------------------------------------------

RValue bi_method(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) {
        return RValue::make_undefined();
    }

    const RValue& target = args[0];
    const RValue& func = args[1];

    MethodObject* m = vm.heap().alloc_method();

    // Extract callable target from func (either Function Ref, existing MethodObject, or script index)
    if (func.is_method()) {
        const auto* src = static_cast<const MethodObject*>(func.v.obj);
        m->func_id = src->func_id;
        m->code_id = src->code_id;
        m->builtin_index = src->builtin_index;
    } else if (func.is_ref() && func.ref_type() == AssetRefType::Function) {
        m->func_id = func.ref_index();
        if (m->func_id >= 0 && static_cast<std::size_t>(m->func_id) < vm.program().func_symbols.size()) {
            m->code_id = vm.program().func_symbols[static_cast<std::size_t>(m->func_id)].code_id;
        }
    } else if (func.is_numeric() || (func.is_ref() && func.ref_type() == AssetRefType::Script)) {
        const std::int32_t idx = func.as_int32();
        const std::size_t sc_cnt = vm.game_data().scripts.size();
        if (idx >= 0 && static_cast<std::size_t>(idx) < sc_cnt) {
            m->code_id = vm.game_data().scripts[static_cast<std::size_t>(idx)].code_id;
        } else if (vm.game_data().profile.asset_era >= AssetEra::GMS2_3 && idx >= 0) {
            const std::size_t bi = static_cast<std::size_t>(idx) - sc_cnt;
            if (bi < vm.builtin_names().size()) {
                m->builtin_index = static_cast<std::int32_t>(bi);
            }
        }
    }

    // Bind self target
    if (target.is_undefined() || (target.kind == ValueKind::Ptr && target.v.ptr == nullptr)) {
        m->unbound = true;
        m->set_bound_self(nullptr);
    } else if (target.kind == ValueKind::Object || target.kind == ValueKind::Method) {
        m->set_bound_self(target.v.obj);
    } else if (target.is_ref()) {
        if (target.ref_type() == AssetRefType::Object) {
            m->bound_object_index = target.ref_index();
            if (InstanceObject* inst = vm.find_first_instance_of(m->bound_object_index)) {
                m->set_bound_self(inst);
            }
        } else if (target.ref_type() == AssetRefType::Instance || target.ref_type() == AssetRefType::RoomInstance) {
            m->set_bound_self(vm.find_instance_by_id(target.ref_index()));
        }
    } else if (target.is_numeric()) {
        const std::int32_t id = target.as_int32();
        if (id == -1) {
            m->set_bound_self(self);
        } else if (id == -5) {
            m->set_bound_self(&vm.global_scope());
        } else if (id == -4) {
            m->unbound = true;
        } else if (id >= 100000) {
            m->set_bound_self(vm.find_instance_by_id(id));
        } else if (id >= 0) {
            m->bound_object_index = id;
            if (InstanceObject* inst = vm.find_first_instance_of(id)) {
                m->set_bound_self(inst);
            }
        }
    }

    return RValue::make_method(m);
}

RValue bi_method_get_self(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u || !args[0].is_method()) {
        return RValue::make_undefined();
    }
    const auto* m = static_cast<const MethodObject*>(args[0].v.obj);
    if (m->bound_self() != nullptr) {
        return RValue::make_object(m->bound_self());
    }
    return RValue::make_undefined();
}

RValue bi_method_get_index(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u || !args[0].is_method()) {
        return RValue::make_undefined();
    }
    const auto* m = static_cast<const MethodObject*>(args[0].v.obj);
    return RValue::make_real(static_cast<double>(m->func_id >= 0 ? m->func_id : m->code_id));
}

RValue bi_get_names_impl(Vm& vm, YYObjectBase* self, const RValue* args, std::size_t argc) {
    RefArray* arr = vm.heap().alloc_array(0u, vm.current_array_owner());
    if (argc < 1u) {
        return RValue::make_array(arr);
    }
    YYObjectBase* obj = vm.resolve_object_target(args[0], self);
    if (obj == nullptr) {
        return RValue::make_array(arr);
    }
    const auto& names = obj->var_names();
    arr->elements.reserve(names.size());
    for (const std::string& n : names) {
        arr->elements.push_back(RValue::make_string(n));
    }
    return RValue::make_array(arr);
}

RValue bi_struct_get_names(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    return bi_get_names_impl(vm, self, args, argc);
}

RValue bi_struct_exists(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_bool(false);
    YYObjectBase* obj = vm.resolve_object_target(args[0], self);
    if (obj == nullptr) return RValue::make_bool(false);
    const std::string key = args[1].to_gml_string();
    if (obj->object_kind() == ObjectKind::Struct && static_cast<StructObject*>(obj)->is_weak_ref && key == "ref") {
        return RValue::make_bool(true);
    }
    return RValue::make_bool(obj->has_var(key));
}

RValue bi_struct_get(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_undefined();
    YYObjectBase* obj = vm.resolve_object_target(args[0], self);
    if (obj == nullptr) return RValue::make_undefined();
    const std::string key = args[1].to_gml_string();
    if (obj->object_kind() == ObjectKind::Struct) {
        auto* so = static_cast<StructObject*>(obj);
        if (so->is_weak_ref && key == "ref") {
            if (so->weak_target != nullptr &&
                (so->weak_target->object_kind() != ObjectKind::Instance ||
                 !static_cast<InstanceObject*>(so->weak_target)->destroyed)) {
                return RValue::make_object(so->weak_target);
            }
            return RValue::make_undefined();
        }
    }
    const RValue* v = obj->find_var(key);
    return (v != nullptr) ? *v : RValue::make_undefined();
}

RValue bi_struct_set(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_undefined();
    YYObjectBase* obj = vm.resolve_object_target(args[0], self);
    if (obj != nullptr) {
        obj->set_var(args[1].to_gml_string(), args[2]);
    }
    return RValue::make_undefined();
}

RValue bi_struct_remove(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_undefined();
    YYObjectBase* obj = vm.resolve_object_target(args[0], self);
    if (obj != nullptr) {
        obj->remove_var(args[1].to_gml_string());
    }
    return RValue::make_undefined();
}

RValue bi_struct_names_count(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_real(0.0);
    YYObjectBase* obj = vm.resolve_object_target(args[0], self);
    return RValue::make_real(obj != nullptr ? static_cast<double>(obj->var_count()) : 0.0);
}

RValue bi_variable_global_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(vm.global_scope().has_own_var(args[0].to_gml_string()));
}

RValue bi_variable_global_get(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_undefined();
    const RValue* v = vm.global_scope().find_own_var(args[0].to_gml_string());
    return (v != nullptr) ? *v : RValue::make_undefined();
}

RValue bi_variable_global_set(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u) return RValue::make_undefined();
    vm.global_scope().set_var(args[0].to_gml_string(), args[1]);
    return RValue::make_undefined();
}

// ---------------------------------------------------------------------------
// Debug & String Functions
// ---------------------------------------------------------------------------

RValue bi_show_debug_message(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) {
        vm.emit_debug_message("");
        return RValue::make_undefined();
    }
    // Support GM 2023+ format string `show_debug_message("a={0}", x)` when argc > 1
    std::string out = args[0].to_gml_string();
    if (argc > 1u) {
        for (std::size_t i = 1; i < argc; ++i) {
            const std::string token = "{" + std::to_string(i - 1u) + "}";
            const std::string repl = args[i].to_gml_string();
            std::size_t pos = 0;
            while ((pos = out.find(token, pos)) != std::string::npos) {
                out.replace(pos, token.size(), repl);
                pos += repl.size();
            }
        }
    }
    vm.emit_debug_message(out);
    return RValue::make_undefined();
}

RValue bi_string(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) {
        return RValue::make_string(std::string_view{});
    }
    std::string out = args[0].to_gml_string();
    if (argc > 1u) {
        for (std::size_t i = 1; i < argc; ++i) {
            const std::string token = "{" + std::to_string(i - 1u) + "}";
            const std::string repl = args[i].to_gml_string();
            std::size_t pos = 0;
            while ((pos = out.find(token, pos)) != std::string::npos) {
                out.replace(pos, token.size(), repl);
                pos += repl.size();
            }
        }
    }
    return RValue::make_string(std::move(out));
}

RValue bi_real(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? args[0].as_real() : 0.0);
}

RValue bi_int64(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_int64(argc >= 1u ? args[0].as_int64() : 0);
}

RValue bi_bool(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_bool(argc >= 1u ? args[0].as_bool() : false);
}

RValue bi_is_undefined(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_bool(argc == 0u || args[0].is_undefined());
}

RValue bi_is_real(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_bool(argc >= 1u && (args[0].kind == ValueKind::Real || args[0].kind == ValueKind::Int32));
}

RValue bi_is_string(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_bool(argc >= 1u && args[0].is_string());
}

RValue bi_is_array(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_bool(argc >= 1u && args[0].is_array());
}

RValue bi_is_struct(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_bool(
        argc >= 1u && args[0].is_object() &&
        args[0].v.obj->object_kind() == ObjectKind::Struct);
}

RValue bi_is_method(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_bool(argc >= 1u && args[0].is_method());
}

// ---------------------------------------------------------------------------
// Array Functions
// ---------------------------------------------------------------------------

RValue bi_array_length(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u || !args[0].is_array()) {
        return RValue::make_real(0.0);
    }
    return RValue::make_real(static_cast<double>(args[0].v.arr->length()));
}

RValue bi_array_create(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const std::int32_t sz = (argc >= 1u) ? std::max(0, args[0].as_int32()) : 0;
    const RValue fill = (argc >= 2u) ? args[1] : RValue::make_real(0.0);
    RefArray* arr = vm.heap().alloc_array(0u, vm.current_array_owner());
    arr->elements.assign(static_cast<std::size_t>(sz), fill);
    return RValue::make_array(arr);
}

RValue bi_array_copy(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 5u || !args[0].is_array() || !args[2].is_array()) {
        return RValue::make_undefined();
    }
    RefArray* dest = args[0].v.arr;
    std::int32_t dest_index = args[1].as_int32();
    const RefArray* src = args[2].v.arr;
    std::int32_t src_index = args[3].as_int32();
    std::int32_t length = args[4].as_int32();

    const std::int32_t src_len = static_cast<std::int32_t>(src->length());
    if (src_index < 0) src_index = std::max(0, src_len + src_index);
    if (dest_index < 0) dest_index = std::max(0, static_cast<std::int32_t>(dest->length()) + dest_index);

    // Handle negative length (reverse copy) and self-overlapping copies cleanly via temp buffer.
    std::vector<RValue> copied;
    if (length >= 0) {
        copied.reserve(static_cast<std::size_t>(length));
        for (std::int32_t i = 0; i < length; ++i) {
            const std::int32_t si = src_index + i;
            if (si >= 0 && si < src_len) {
                copied.push_back(src->elements[static_cast<std::size_t>(si)]);
            }
        }
    } else {
        const std::int32_t count = -length;
        copied.reserve(static_cast<std::size_t>(count));
        for (std::int32_t i = 0; i < count; ++i) {
            const std::int32_t si = src_index - i;
            if (si >= 0 && si < src_len) {
                copied.push_back(src->elements[static_cast<std::size_t>(si)]);
            }
        }
    }

    if (!copied.empty()) {
        const std::size_t needed = static_cast<std::size_t>(dest_index) + copied.size();
        if (needed > dest->elements.size()) {
            dest->resize(needed);
        }
        for (std::size_t i = 0; i < copied.size(); ++i) {
            dest->elements[static_cast<std::size_t>(dest_index) + i] = std::move(copied[i]);
        }
    }

    return RValue::make_undefined();
}

RValue bi_array_get(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u || !args[0].is_array()) {
        return RValue::make_undefined();
    }
    const std::int32_t idx = args[1].as_int32();
    if (idx < 0) return RValue::make_undefined();
    return args[0].v.arr->get(static_cast<std::size_t>(idx));
}

RValue bi_array_set(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u || !args[0].is_array()) {
        return RValue::make_undefined();
    }
    const std::int32_t idx = args[1].as_int32();
    if (idx >= 0) {
        args[0].v.arr->set(static_cast<std::size_t>(idx), args[2]);
    }
    return RValue::make_undefined();
}

RValue bi_array_push(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u || !args[0].is_array()) {
        return RValue::make_undefined();
    }
    RefArray* arr = args[0].v.arr;
    for (std::size_t i = 1; i < argc; ++i) {
        arr->elements.push_back(args[i]);
    }
    return RValue::make_undefined();
}

RValue bi_array_pop(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u || !args[0].is_array() || args[0].v.arr->elements.empty()) {
        return RValue::make_undefined();
    }
    RValue back = std::move(args[0].v.arr->elements.back());
    args[0].v.arr->elements.pop_back();
    return back;
}

RValue bi_array_resize(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u || !args[0].is_array()) {
        return RValue::make_undefined();
    }
    const std::int32_t sz = std::max(0, args[1].as_int32());
    args[0].v.arr->resize(static_cast<std::size_t>(sz));
    return RValue::make_undefined();
}

RValue bi_array_insert(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u || !args[0].is_array()) {
        return RValue::make_undefined();
    }
    RefArray* arr = args[0].v.arr;
    std::int32_t idx = args[1].as_int32();
    const std::int32_t len = static_cast<std::int32_t>(arr->elements.size());
    if (idx < 0) idx = std::max(0, len + idx);
    if (static_cast<std::size_t>(idx) > arr->elements.size()) {
        arr->resize(static_cast<std::size_t>(idx));
    }
    const std::size_t insert_count = argc - 2u;
    arr->elements.insert(
        arr->elements.begin() + static_cast<std::ptrdiff_t>(idx),
        args + 2u,
        args + 2u + insert_count);
    return RValue::make_undefined();
}

RValue bi_array_delete(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u || !args[0].is_array()) {
        return RValue::make_undefined();
    }
    RefArray* arr = args[0].v.arr;
    const std::int32_t len = static_cast<std::int32_t>(arr->elements.size());
    if (len == 0) return RValue::make_undefined();
    std::int32_t idx = args[1].as_int32();
    std::int32_t num = args[2].as_int32();
    if (idx < 0) idx = len + idx;
    if (num < 0) {
        idx = idx + num + 1;
        num = -num;
    }
    if (idx < 0) {
        num += idx;
        idx = 0;
    }
    if (idx >= len || num <= 0) return RValue::make_undefined();
    const std::int32_t end_idx = std::min(len, idx + num);
    arr->elements.erase(
        arr->elements.begin() + static_cast<std::ptrdiff_t>(idx),
        arr->elements.begin() + static_cast<std::ptrdiff_t>(end_idx));
    return RValue::make_undefined();
}

RValue bi_array_concat(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    RefArray* out = vm.heap().alloc_array(0u, vm.current_array_owner());
    for (std::size_t i = 0; i < argc; ++i) {
        if (args[i].is_array()) {
            const auto& elems = args[i].v.arr->elements;
            out->elements.insert(out->elements.end(), elems.begin(), elems.end());
        }
    }
    return RValue::make_array(out);
}

RValue bi_array_length_1d(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u || !args[0].is_array()) {
        return RValue::make_real(0.0);
    }
    const RefArray* arr = args[0].v.arr;
    if (arr->is_legacy_2d) {
        if (!arr->elements.empty() && arr->elements[0].is_array()) {
            return RValue::make_real(static_cast<double>(arr->elements[0].v.arr->length()));
        }
        return RValue::make_real(0.0);
    }
    return RValue::make_real(static_cast<double>(arr->length()));
}

RValue bi_array_height_2d(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u || !args[0].is_array()) return RValue::make_real(0.0);
    const RefArray* arr = args[0].v.arr;
    if (arr->is_legacy_2d) return RValue::make_real(static_cast<double>(arr->length()));
    if (arr->elements.empty()) return RValue::make_real(0.0);
    if (arr->elements[0].is_array()) return RValue::make_real(static_cast<double>(arr->length()));
    return RValue::make_real(1.0);
}

RValue bi_array_length_2d(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u || !args[0].is_array()) return RValue::make_real(0.0);
    const RefArray* arr = args[0].v.arr;
    const std::int32_t row = args[1].as_int32();
    if (row < 0) return RValue::make_real(0.0);
    if (!arr->is_legacy_2d && row == 0 && !arr->elements.empty() && !arr->elements[0].is_array()) {
        return RValue::make_real(static_cast<double>(arr->length()));
    }
    if (static_cast<std::size_t>(row) >= arr->elements.size()) return RValue::make_real(0.0);
    const RValue& elem = arr->elements[static_cast<std::size_t>(row)];
    if (!elem.is_array()) return RValue::make_real(0.0);
    return RValue::make_real(static_cast<double>(elem.v.arr->length()));
}

RValue bi_array_equals(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 2u || !args[0].is_array() || !args[1].is_array()) return RValue::make_bool(false);
    const RefArray* a = args[0].v.arr;
    const RefArray* b = args[1].v.arr;
    if (a == b) return RValue::make_bool(true);
    if (a->elements.size() != b->elements.size()) return RValue::make_bool(false);
    for (std::size_t i = 0; i < a->elements.size(); ++i) {
        if (!rvalue_compare(a->elements[i], b->elements[i], VmCmpOp::Eq, vm.math_epsilon())) {
            return RValue::make_bool(false);
        }
    }
    return RValue::make_bool(true);
}

// ---------------------------------------------------------------------------
// Math Functions
// ---------------------------------------------------------------------------

RValue bi_abs(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::fabs(args[0].as_real()) : 0.0);
}
RValue bi_floor(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::floor(args[0].as_real()) : 0.0);
}
RValue bi_ceil(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::ceil(args[0].as_real()) : 0.0);
}
RValue bi_round(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::nearbyint(args[0].as_real()) : 0.0);
}
RValue bi_sign(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    const double v = (argc >= 1u) ? args[0].as_real() : 0.0;
    return RValue::make_real((v > 0.0) ? 1.0 : ((v < 0.0) ? -1.0 : 0.0));
}
RValue bi_sqrt(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::sqrt(args[0].as_real()) : 0.0);
}
RValue bi_power(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 2u ? std::pow(args[0].as_real(), args[1].as_real()) : 0.0);
}
RValue bi_sin(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::sin(args[0].as_real()) : 0.0);
}
RValue bi_cos(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    return RValue::make_real(argc >= 1u ? std::cos(args[0].as_real()) : 0.0);
}
RValue bi_min(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) return RValue::make_real(0.0);
    double m = args[0].as_real();
    for (std::size_t i = 1; i < argc; ++i) {
        m = std::min(m, args[i].as_real());
    }
    return RValue::make_real(m);
}
RValue bi_max(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc == 0u) return RValue::make_real(0.0);
    double m = args[0].as_real();
    for (std::size_t i = 1; i < argc; ++i) {
        m = std::max(m, args[i].as_real());
    }
    return RValue::make_real(m);
}
RValue bi_clamp(Vm&, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(0.0);
    return RValue::make_real(std::clamp(args[0].as_real(), args[1].as_real(), args[2].as_real()));
}
RValue bi_math_set_epsilon(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc >= 1u) {
        vm.set_math_epsilon(args[0].as_real());
    }
    return RValue::make_undefined();
}
RValue bi_math_get_epsilon(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_real(vm.math_epsilon());
}

// ---------------------------------------------------------------------------
// Instances, Events, Rooms & Input Stubs
// ---------------------------------------------------------------------------

RValue bi_instance_create(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 3u) return RValue::make_real(-4.0);
    InstanceObject* inst = vm.create_instance(args[0].as_real(), args[1].as_real(), args[2].as_int32());
    return (inst != nullptr) ? RValue::make_real(static_cast<double>(inst->instance_id)) : RValue::make_real(-4.0);
}

RValue bi_instance_create_depth(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 4u) return RValue::make_real(-4.0);
    InstanceObject* inst = vm.create_instance(
        args[0].as_real(),
        args[1].as_real(),
        args[3].as_int32(),
        -1,
        true,
        -1,
        -1,
        true,
        args[2].as_real());
    if (inst != nullptr) {
        return RValue::make_real(static_cast<double>(inst->instance_id));
    }
    return RValue::make_real(-4.0);
}

RValue bi_instance_destroy(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    const bool exec_ev = (argc >= 2u) ? args[1].as_bool() : true;
    if (argc == 0u) {
        if (self != nullptr && self->object_kind() == ObjectKind::Instance) {
            vm.destroy_instance(static_cast<InstanceObject*>(self), exec_ev);
        }
        return RValue::make_undefined();
    }
    const std::int32_t id = args[0].as_int32();
    if (id >= 100000) {
        vm.destroy_instance(vm.find_instance_by_id(id), exec_ev);
    } else if (id >= 0) {
        for (InstanceObject* inst : vm.find_all_instances_of(id)) {
            vm.destroy_instance(inst, exec_ev);
        }
    }
    return RValue::make_undefined();
}

RValue bi_instance_exists(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_bool(false);
    const std::int32_t id = args[0].as_int32();
    if (id >= 100000) {
        return RValue::make_bool(vm.find_instance_by_id(id) != nullptr);
    }
    if (id >= 0) {
        return RValue::make_bool(vm.find_first_instance_of(id) != nullptr);
    }
    return RValue::make_bool(false);
}

RValue bi_instance_number(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_real(0.0);
    return RValue::make_real(static_cast<double>(vm.count_instances_of(args[0].as_int32())));
}

RValue bi_event_inherited(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    (void)vm.perform_inherited_event();
    return RValue::make_undefined();
}

RValue bi_keyboard_check(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_bool(false);
    return RValue::make_bool(vm.is_key_down(args[0].as_int32()));
}

RValue bi_room_goto(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc >= 1u) {
        vm.request_room_goto(args[0].as_int32());
    }
    return RValue::make_undefined();
}

RValue bi_room_restart(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.request_room_goto(vm.current_room());
    return RValue::make_undefined();
}

RValue bi_game_end(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.request_game_end();
    return RValue::make_undefined();
}

RValue bi_script_execute(Vm& vm, YYObjectBase* self, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc < 1u) return RValue::make_undefined();
    const auto res = vm.call_value(
        args[0],
        self,
        self,
        argc > 1u ? (args + 1u) : nullptr,
        argc - 1u,
        false);
    return res ? res.value() : RValue::make_undefined();
}

RValue bi_gc_collect(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    vm.heap().request_full_collect();
    return RValue::make_undefined();
}

RValue bi_gc_enable(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc >= 1u) {
        vm.heap().set_enabled(args[0].as_bool());
    }
    return RValue::make_undefined();
}

RValue bi_gc_is_enabled(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_bool(vm.heap().is_enabled());
}

RValue bi_gc_target_frame_time(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    if (argc >= 1u) {
        vm.heap().set_target_frame_time_us(args[0].as_int64());
    }
    return RValue::make_undefined();
}

RValue bi_gc_get_target_frame_time(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    return RValue::make_int64(vm.heap().target_frame_time_us());
}

RValue bi_gc_get_stats(Vm& vm, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
    const GcHeap::GcStats st = vm.heap().stats();
    StructObject* out = vm.heap().alloc_struct();
    out->set_var("objects_touched", RValue::make_real(st.did_gc ? static_cast<double>(st.objects_touched) : 0.0));
    out->set_var("objects_collected", RValue::make_real(st.did_gc ? static_cast<double>(st.objects_collected) : 0.0));
    out->set_var("traversal_time", RValue::make_real(st.did_gc ? static_cast<double>(st.traversal_time_us) : 0.0));
    out->set_var("collection_time", RValue::make_real(static_cast<double>(st.collection_time_us)));
    out->set_var("gc_frame", RValue::make_real(static_cast<double>(st.gc_frame)));
    out->set_var("generation_collected", RValue::make_real(static_cast<double>(st.generation_collected)));
    out->set_var("num_generations", RValue::make_real(static_cast<double>(GcHeap::kNumGenerations)));

    RefArray* gens = vm.heap().alloc_array(GcHeap::kNumGenerations, vm.current_array_owner());
    for (std::size_t i = 0; i < GcHeap::kNumGenerations; ++i) {
        gens->elements[i] = RValue::make_real(static_cast<double>(st.num_objects_in_generation[i]));
    }
    out->set_var("num_objects_in_generation", RValue::make_array(gens));
    return RValue::make_object(out);
}

} // namespace

void register_core_builtins(Vm& vm) {
    // Compiler intrinsics (@@...@@)
    vm.register_builtin("@@NewGMLArray@@", bi_new_gml_array);
    vm.register_builtin("@@NewGMLObject@@", bi_new_gml_object);
    vm.register_builtin("@@NewObject@@", bi_new_object);
    vm.register_builtin("@@This@@", bi_this);
    vm.register_builtin("@@Other@@", bi_other);
    vm.register_builtin("@@Global@@", bi_global);
    vm.register_builtin("@@GlobalScope@@", bi_global);
    vm.register_builtin("@@NullObject@@", bi_null_object);
    vm.register_builtin("@@Null@@", bi_null_object);
    vm.register_builtin("@@SetStatic@@", bi_set_static);
    vm.register_builtin("@@CopyStatic@@", bi_copy_static);
    vm.register_builtin("@@GetInstance@@", bi_get_instance);
    vm.register_builtin("@@try_hook@@", bi_try_hook);
    vm.register_builtin("@@try_unhook@@", bi_try_unhook);
    vm.register_builtin("@@finish_catch@@", bi_finish_catch);
    vm.register_builtin("@@finish_finally@@", bi_finish_finally);
    vm.register_builtin("@@throw@@", bi_throw);
    vm.register_builtin("@@typeof@@", bi_typeof);
    vm.register_builtin("@@string@@", bi_string_intrinsic);
    vm.register_builtin("@@array_get@@", bi_array_get);

    // Methods & Struct / Variable reflection
    vm.register_builtin("method", bi_method);
    vm.register_builtin("method_get_self", bi_method_get_self);
    vm.register_builtin("method_get_index", bi_method_get_index);
    vm.register_builtin("struct_get_names", bi_struct_get_names);
    vm.register_builtin("variable_struct_get_names", bi_struct_get_names);
    vm.register_builtin("variable_instance_get_names", bi_struct_get_names);
    vm.register_builtin("struct_exists", bi_struct_exists);
    vm.register_builtin("variable_struct_exists", bi_struct_exists);
    vm.register_builtin("variable_instance_exists", bi_struct_exists);
    vm.register_builtin("struct_get", bi_struct_get);
    vm.register_builtin("variable_struct_get", bi_struct_get);
    vm.register_builtin("variable_instance_get", bi_struct_get);
    vm.register_builtin("struct_set", bi_struct_set);
    vm.register_builtin("variable_struct_set", bi_struct_set);
    vm.register_builtin("variable_instance_set", bi_struct_set);
    vm.register_builtin("struct_remove", bi_struct_remove);
    vm.register_builtin("variable_struct_remove", bi_struct_remove);
    vm.register_builtin("struct_names_count", bi_struct_names_count);
    vm.register_builtin("variable_struct_names_count", bi_struct_names_count);
    vm.register_builtin("variable_global_exists", bi_variable_global_exists);
    vm.register_builtin("variable_global_get", bi_variable_global_get);
    vm.register_builtin("variable_global_set", bi_variable_global_set);

    // Debug, String & Type checks
    vm.register_builtin("show_debug_message", bi_show_debug_message);
    vm.register_builtin("string", bi_string);
    vm.register_builtin("real", bi_real);
    vm.register_builtin("int64", bi_int64);
    vm.register_builtin("bool", bi_bool);
    vm.register_builtin("typeof", bi_typeof);
    vm.register_builtin("is_undefined", bi_is_undefined);
    vm.register_builtin("is_real", bi_is_real);
    vm.register_builtin("is_string", bi_is_string);
    vm.register_builtin("is_array", bi_is_array);
    vm.register_builtin("is_struct", bi_is_struct);
    vm.register_builtin("is_method", bi_is_method);

    // Arrays
    vm.register_builtin("array_length", bi_array_length);
    vm.register_builtin("array_length_1d", bi_array_length_1d);
    vm.register_builtin("array_create", bi_array_create);
    vm.register_builtin("array_copy", bi_array_copy);
    vm.register_builtin("array_get", bi_array_get);
    vm.register_builtin("array_set", bi_array_set);
    vm.register_builtin("array_push", bi_array_push);
    vm.register_builtin("array_pop", bi_array_pop);
    vm.register_builtin("array_resize", bi_array_resize);
    vm.register_builtin("array_insert", bi_array_insert);
    vm.register_builtin("array_delete", bi_array_delete);
    vm.register_builtin("array_concat", bi_array_concat);
    vm.register_builtin("array_height_2d", bi_array_height_2d);
    vm.register_builtin("array_length_2d", bi_array_length_2d);
    vm.register_builtin("array_equals", bi_array_equals);

    // Math
    vm.register_builtin("abs", bi_abs);
    vm.register_builtin("floor", bi_floor);
    vm.register_builtin("ceil", bi_ceil);
    vm.register_builtin("round", bi_round);
    vm.register_builtin("sign", bi_sign);
    vm.register_builtin("sqrt", bi_sqrt);
    vm.register_builtin("power", bi_power);
    vm.register_builtin("sin", bi_sin);
    vm.register_builtin("cos", bi_cos);
    vm.register_builtin("min", bi_min);
    vm.register_builtin("max", bi_max);
    vm.register_builtin("clamp", bi_clamp);
    vm.register_builtin("math_set_epsilon", bi_math_set_epsilon);
    vm.register_builtin("math_get_epsilon", bi_math_get_epsilon);

    // Instances, Rooms & Input
    vm.register_builtin("instance_create", bi_instance_create);
    vm.register_builtin("instance_create_depth", bi_instance_create_depth);
    vm.register_builtin("instance_create_layer", bi_instance_create_depth);
    vm.register_builtin("instance_destroy", bi_instance_destroy);
    vm.register_builtin("instance_exists", bi_instance_exists);
    vm.register_builtin("instance_number", bi_instance_number);
    vm.register_builtin("event_inherited", bi_event_inherited);
    vm.register_builtin("keyboard_check", bi_keyboard_check);
    vm.register_builtin("room_goto", bi_room_goto);
    vm.register_builtin("room_restart", bi_room_restart);
    vm.register_builtin("game_end", bi_game_end);
    vm.register_builtin("script_execute", bi_script_execute);

    // Garbage collector controls & stats (WAD 17)
    vm.register_builtin("gc_collect", bi_gc_collect);
    vm.register_builtin("gc_enable", bi_gc_enable);
    vm.register_builtin("gc_is_enabled", bi_gc_is_enabled);
    vm.register_builtin("gc_target_frame_time", bi_gc_target_frame_time);
    vm.register_builtin("gc_get_target_frame_time", bi_gc_get_target_frame_time);
    vm.register_builtin("gc_get_stats", bi_gc_get_stats);
}

} // namespace gms
