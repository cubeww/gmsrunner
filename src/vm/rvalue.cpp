#include "vm/rvalue.h"

#include "vm/yy_object.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

namespace gms {

// ---------------------------------------------------------------------------
// RefString
// ---------------------------------------------------------------------------

RefString* RefString::create(std::string_view sv) {
    auto* s = new RefString();
    s->ref_count = 0;
    s->text.assign(sv.data(), sv.size());
    return s;
}

RefString* RefString::create(std::string str) {
    auto* s = new RefString();
    s->ref_count = 0;
    s->text = std::move(str);
    return s;
}

void RefString::release() noexcept {
    if (ref_count > 0u) {
        --ref_count;
    }
    if (ref_count == 0u) {
        delete this;
    }
}

// ---------------------------------------------------------------------------
// RefArray
// ---------------------------------------------------------------------------

void RefArray::release() noexcept {
    if (ref_count > 0u) {
        --ref_count;
    }
    if (ref_count == 0u && !gc_releasing) {
        gc_releasing = true;
        if (heap != nullptr) {
            heap->untrack_array(this);
        }
        elements.clear();
        delete this;
    }
}

const RValue& RefArray::get(std::size_t index) const noexcept {
    static const RValue kUndefined = RValue::make_undefined();
    if (index >= elements.size()) {
        return kUndefined;
    }
    return elements[index];
}

void RefArray::set(std::size_t index, RValue value) {
    if (index >= elements.size()) {
        resize(index + 1u);
    }
    elements[index] = std::move(value);
}

void RefArray::resize(std::size_t new_size) {
    const std::size_t old_size = elements.size();
    elements.resize(new_size);
    for (std::size_t i = old_size; i < new_size; ++i) {
        elements[i] = RValue::make_real(0.0);
    }
}

// ---------------------------------------------------------------------------
// RValue lifecycle
// ---------------------------------------------------------------------------

void RValue::retain() noexcept {
    switch (kind) {
        case ValueKind::String:
            if (v.str != nullptr) v.str->add_ref();
            break;
        case ValueKind::Array:
            if (v.arr != nullptr) {
                v.arr->add_ref();
                if (v.arr->heap != nullptr && v.arr->heap->is_marking()) {
                    v.arr->heap->write_barrier_array(v.arr);
                }
            }
            break;
        case ValueKind::Object:
        case ValueKind::Method:
            if (v.obj != nullptr) {
                v.obj->add_ref();
                if (v.obj->gc_heap() != nullptr && v.obj->gc_heap()->is_marking()) {
                    v.obj->gc_heap()->write_barrier_object(v.obj);
                }
            }
            break;
        default:
            break;
    }
}

void RValue::reset() noexcept {
    switch (kind) {
        case ValueKind::String:
            if (v.str != nullptr) v.str->release();
            break;
        case ValueKind::Array:
            if (v.arr != nullptr) {
                if (v.arr->ref_count > 1u && v.arr->heap != nullptr && v.arr->heap->is_marking()) {
                    v.arr->heap->write_barrier_array(v.arr);
                }
                v.arr->release();
            }
            break;
        case ValueKind::Object:
        case ValueKind::Method:
            if (v.obj != nullptr) {
                if (v.obj->ref_count() > 1u && v.obj->gc_heap() != nullptr && v.obj->gc_heap()->is_marking()) {
                    v.obj->gc_heap()->write_barrier_object(v.obj);
                }
                v.obj->release();
            }
            break;
        default:
            break;
    }
    v.u64 = 0;
    flags = 0;
    kind = ValueKind::Undefined;
}

RValue::RValue(const RValue& other) noexcept
    : v(other.v), flags(other.flags), kind(other.kind) {
    retain();
}

RValue::RValue(RValue&& other) noexcept
    : v(other.v), flags(other.flags), kind(other.kind) {
    other.v.u64 = 0;
    other.flags = 0;
    other.kind = ValueKind::Undefined;
}

RValue& RValue::operator=(const RValue& other) noexcept {
    if (this != &other) {
        // Retain first so self-referential container overwrites cannot drop the source early.
        RValue tmp(other);
        reset();
        v = tmp.v;
        flags = tmp.flags;
        kind = tmp.kind;
        tmp.v.u64 = 0;
        tmp.kind = ValueKind::Undefined;
    }
    return *this;
}

RValue& RValue::operator=(RValue&& other) noexcept {
    if (this != &other) {
        reset();
        v = other.v;
        flags = other.flags;
        kind = other.kind;
        other.v.u64 = 0;
        other.flags = 0;
        other.kind = ValueKind::Undefined;
        if (kind == ValueKind::Array && v.arr != nullptr &&
            v.arr->heap != nullptr && v.arr->heap->is_marking()) {
            v.arr->heap->write_barrier_array(v.arr);
        } else if ((kind == ValueKind::Object || kind == ValueKind::Method) && v.obj != nullptr &&
                   v.obj->gc_heap() != nullptr && v.obj->gc_heap()->is_marking()) {
            v.obj->gc_heap()->write_barrier_object(v.obj);
        }
    }
    return *this;
}

RValue::~RValue() noexcept {
    reset();
}

// ---------------------------------------------------------------------------
// RValue factories
// ---------------------------------------------------------------------------

RValue RValue::make_undefined() noexcept {
    RValue r;
    r.kind = ValueKind::Undefined;
    return r;
}

RValue RValue::make_unset() noexcept {
    RValue r;
    r.kind = ValueKind::Unset;
    return r;
}

RValue RValue::make_real(double val) noexcept {
    RValue r;
    r.kind = ValueKind::Real;
    r.v.f64 = val;
    return r;
}

RValue RValue::make_int32(std::int32_t val) noexcept {
    RValue r;
    r.kind = ValueKind::Int32;
    r.v.i32 = val;
    return r;
}

RValue RValue::make_int64(std::int64_t val) noexcept {
    RValue r;
    r.kind = ValueKind::Int64;
    r.v.i64 = val;
    return r;
}

RValue RValue::make_bool(bool val) noexcept {
    RValue r;
    r.kind = ValueKind::Bool;
    r.v.i32 = val ? 1 : 0;
    return r;
}

RValue RValue::make_ptr(void* p) noexcept {
    RValue r;
    r.kind = ValueKind::Ptr;
    r.v.ptr = p;
    return r;
}

RValue RValue::make_string(std::string_view sv) {
    return make_string_ref(RefString::create(sv));
}

RValue RValue::make_string(std::string&& s) {
    return make_string_ref(RefString::create(std::move(s)));
}

RValue RValue::make_string_ref(RefString* s) noexcept {
    RValue r;
    r.kind = ValueKind::String;
    r.v.str = s;
    if (s != nullptr) {
        s->add_ref();
    }
    return r;
}

RValue RValue::make_array(RefArray* arr) noexcept {
    RValue r;
    r.kind = ValueKind::Array;
    r.v.arr = arr;
    if (arr != nullptr) {
        arr->add_ref();
    }
    return r;
}

RValue RValue::make_object(YYObjectBase* obj) noexcept {
    RValue r;
    if (obj == nullptr) {
        r.kind = ValueKind::Undefined;
        return r;
    }
    r.kind = (obj->object_kind() == ObjectKind::Method) ? ValueKind::Method : ValueKind::Object;
    r.v.obj = obj;
    obj->add_ref();
    return r;
}

RValue RValue::make_method(MethodObject* method) noexcept {
    RValue r;
    if (method == nullptr) {
        r.kind = ValueKind::Undefined;
        return r;
    }
    r.kind = ValueKind::Method;
    r.v.obj = method;
    method->add_ref();
    return r;
}

RValue RValue::make_ref(AssetRefType type, std::int32_t index) noexcept {
    RValue r;
    r.kind = ValueKind::Ref;
    r.v.u64 = (static_cast<std::uint64_t>(static_cast<std::uint8_t>(type)) << 32u) |
              static_cast<std::uint64_t>(static_cast<std::uint32_t>(index));
    return r;
}

// ---------------------------------------------------------------------------
// GameMaker semantic conversions
// ---------------------------------------------------------------------------

bool RValue::as_bool() const noexcept {
    switch (kind) {
        case ValueKind::Bool:
            return v.i32 != 0;
        case ValueKind::Real:
            return v.f64 >= 0.5;
        case ValueKind::Int32:
            return v.i32 > 0;
        case ValueKind::Int64:
            return v.i64 > 0;
        case ValueKind::Ptr:
            return v.ptr != nullptr;
        case ValueKind::Object:
        case ValueKind::Method:
            return v.obj != nullptr;
        case ValueKind::Array:
            return v.arr != nullptr;
        case ValueKind::Ref:
            return ref_index() >= 0;
        case ValueKind::String:
            return v.str != nullptr && !v.str->text.empty();
        case ValueKind::Undefined:
        case ValueKind::Unset:
        default:
            return false;
    }
}

double RValue::as_real() const noexcept {
    switch (kind) {
        case ValueKind::Real:
            return v.f64;
        case ValueKind::Int32:
            return static_cast<double>(v.i32);
        case ValueKind::Int64:
            return static_cast<double>(v.i64);
        case ValueKind::Bool:
            return (v.i32 != 0) ? 1.0 : 0.0;
        case ValueKind::Ref:
            return static_cast<double>(ref_index());
        case ValueKind::Object:
            if (v.obj != nullptr && v.obj->object_kind() == ObjectKind::Instance) {
                return static_cast<double>(static_cast<const InstanceObject*>(v.obj)->instance_id);
            }
            return 0.0;
        case ValueKind::String:
            if (v.str != nullptr && !v.str->text.empty()) {
                char* end = nullptr;
                const double parsed = std::strtod(v.str->text.c_str(), &end);
                if (end != v.str->text.c_str()) {
                    return parsed;
                }
            }
            return 0.0;
        default:
            return 0.0;
    }
}

std::int32_t RValue::as_int32() const noexcept {
    switch (kind) {
        case ValueKind::Int32:
            return v.i32;
        case ValueKind::Int64:
            return static_cast<std::int32_t>(v.i64);
        case ValueKind::Bool:
            return (v.i32 != 0) ? 1 : 0;
        case ValueKind::Real:
            return static_cast<std::int32_t>(v.f64);
        case ValueKind::Ref:
            return ref_index();
        case ValueKind::Object:
            if (v.obj != nullptr && v.obj->object_kind() == ObjectKind::Instance) {
                return static_cast<const InstanceObject*>(v.obj)->instance_id;
            }
            return 0;
        default:
            return static_cast<std::int32_t>(as_real());
    }
}

std::int64_t RValue::as_int64() const noexcept {
    switch (kind) {
        case ValueKind::Int64:
            return v.i64;
        case ValueKind::Int32:
            return static_cast<std::int64_t>(v.i32);
        case ValueKind::Bool:
            return (v.i32 != 0) ? 1 : 0;
        case ValueKind::Real:
            return static_cast<std::int64_t>(v.f64);
        case ValueKind::Ref:
            return static_cast<std::int64_t>(ref_index());
        case ValueKind::Object:
            if (v.obj != nullptr && v.obj->object_kind() == ObjectKind::Instance) {
                return static_cast<std::int64_t>(static_cast<const InstanceObject*>(v.obj)->instance_id);
            }
            return 0;
        default:
            return static_cast<std::int64_t>(as_real());
    }
}

std::string_view RValue::as_string_view() const noexcept {
    if (kind == ValueKind::String && v.str != nullptr) {
        return v.str->text;
    }
    return {};
}

namespace {
struct RefName { AssetRefType type; const char* name; };
constexpr RefName kRefNames[] = {
    {AssetRefType::Object, "object"},
    {AssetRefType::Sprite, "sprite"},
    {AssetRefType::Sound, "sound"},
    {AssetRefType::Room, "room"},
    {AssetRefType::Path, "path"},
    {AssetRefType::Script, "script"},
    {AssetRefType::Font, "font"},
    {AssetRefType::Timeline, "timeline"},
    {AssetRefType::Shader, "shader"},
    {AssetRefType::Sequence, "sequence"},
    {AssetRefType::AnimCurve, "animcurve"},
    {AssetRefType::ParticleSystem, "particle system resource"},
    {AssetRefType::Tilemap, "tilemap"},
    {AssetRefType::Tileset, "tileset"},
    {AssetRefType::Instance, "instance"},
    {AssetRefType::RoomInstance, "instance"},
    {AssetRefType::Function, "function"},
    {AssetRefType::Buffer, "buffer"},
    {AssetRefType::VertexBuffer, "vertex buffer"},
    {AssetRefType::VertexFormat, "vertex format"},
    {AssetRefType::Surface, "surface"},
    {AssetRefType::TimeSource, "time source"},
    {AssetRefType::DsList, "ds_list"},
    {AssetRefType::DsMap, "ds_map"},
    {AssetRefType::DsGrid, "ds_grid"},
    {AssetRefType::DsQueue, "ds_queue"},
    {AssetRefType::DsStack, "ds_stack"},
    {AssetRefType::DsPriority, "ds_priority"},
    {AssetRefType::PartSystemInstance, "particle system instance"},
    {AssetRefType::PartEmitter, "particle emitter"},
    {AssetRefType::PartType, "particle type"},
};
} // namespace

const char* asset_ref_name(AssetRefType type) noexcept {
    for (const auto& entry : kRefNames) {
        if (entry.type == type) return entry.name;
    }
    return "unknown";
}

bool asset_ref_type_from_name(std::string_view name, AssetRefType& type) noexcept {
    for (const auto& entry : kRefNames) {
        if (name == entry.name) {
            type = entry.type;
            return true;
        }
    }
    return false;
}

namespace {

std::string format_real_gml(double val) {
    if (std::isnan(val)) {
        return "NaN";
    }
    if (std::isinf(val)) {
        return (val < 0.0) ? "-inf" : "inf";
    }
    if (val == 0.0) {
        return "0";
    }
    const double rounded = std::round(val);
    if (std::fabs(val - rounded) < 1e-9 &&
        std::fabs(rounded) < 9007199254740992.0) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.0f", rounded);
        return std::string(buf);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f", val);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') {
            s.pop_back();
        }
        if (!s.empty() && s.back() == '.') {
            s.pop_back();
        }
    }
    return s;
}

std::string format_value_recursive(const RValue& rv, bool quote_strings, int depth) {
    if (depth > 8) {
        return "...";
    }
    switch (rv.kind) {
        case ValueKind::String: {
            const std::string_view sv = rv.as_string_view();
            if (!quote_strings) {
                return std::string(sv);
            }
            std::string out;
            out.reserve(sv.size() + 2u);
            out.push_back('"');
            out.append(sv);
            out.push_back('"');
            return out;
        }
        case ValueKind::Real:
            return format_real_gml(rv.v.f64);
        case ValueKind::Int32: {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%d", rv.v.i32);
            return std::string(buf);
        }
        case ValueKind::Int64: {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(rv.v.i64));
            return std::string(buf);
        }
        case ValueKind::Bool:
            return (rv.v.i32 != 0) ? "1" : "0";
        case ValueKind::Undefined:
        case ValueKind::Unset:
            return "undefined";
        case ValueKind::Ptr: {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%p", rv.v.ptr);
            return std::string(buf);
        }
        case ValueKind::Ref: {
            const char* tname = asset_ref_name(rv.ref_type());
            char buf[96];
            std::snprintf(buf, sizeof(buf), "ref %s %d", tname, rv.ref_index());
            return std::string(buf);
        }
        case ValueKind::Array: {
            if (rv.v.arr == nullptr) {
                return "[]";
            }
            if (rv.v.arr->elements.empty()) {
                return "[ ]";
            }
            std::string out = "[ ";
            for (std::size_t i = 0; i < rv.v.arr->elements.size(); ++i) {
                if (i > 0u) {
                    out += ",";
                }
                out += format_value_recursive(rv.v.arr->elements[i], true, depth + 1);
            }
            out += " ]";
            return out;
        }
        case ValueKind::Method: {
            char buf[64];
            const auto* m = static_cast<const MethodObject*>(rv.v.obj);
            std::snprintf(buf, sizeof(buf), "function(%d)", (m != nullptr) ? m->code_id : -1);
            return std::string(buf);
        }
        case ValueKind::Object: {
            if (rv.v.obj == nullptr) {
                return "undefined";
            }
            if (rv.v.obj->object_kind() == ObjectKind::Instance) {
                const auto* inst = static_cast<const InstanceObject*>(rv.v.obj);
                char buf[48];
                std::snprintf(buf, sizeof(buf), "ref instance %d", inst->instance_id);
                return std::string(buf);
            }
            const auto& ids = rv.v.obj->var_order_ids();
            if (ids.empty()) {
                return "{ }";
            }
            GcHeap* heap = rv.v.obj->gc_heap();
            std::string out = "{ ";
            for (std::size_t i = 0; i < ids.size(); ++i) {
                if (i > 0u) {
                    out += ", ";
                }
                if (heap != nullptr) {
                    out += heap->var_name_by_id(ids[i]);
                }
                out += " : ";
                const RValue* val = rv.v.obj->find_own_var_id(ids[i]);
                out += (val != nullptr) ? format_value_recursive(*val, true, depth + 1) : "undefined";
            }
            out += " }";
            return out;
        }
    }
    return "undefined";
}

} // namespace

std::string RValue::to_gml_string() const {
    return format_value_recursive(*this, false, 0);
}

const char* RValue::gml_typeof() const noexcept {
    switch (kind) {
        case ValueKind::Real:
        case ValueKind::Int32:
            return "number";
        case ValueKind::Int64:
            return "int64";
        case ValueKind::Bool:
            return "bool";
        case ValueKind::String:
            return "string";
        case ValueKind::Array:
            return "array";
        case ValueKind::Ptr:
            return "ptr";
        case ValueKind::Ref:
            return "ref";
        case ValueKind::Method:
            return "method";
        case ValueKind::Object:
            if (v.obj != nullptr && v.obj->object_kind() == ObjectKind::Instance) {
                return "ref";
            }
            return "struct";
        case ValueKind::Undefined:
        case ValueKind::Unset:
        default:
            return "undefined";
    }
}

// ---------------------------------------------------------------------------
// Comparison
// ---------------------------------------------------------------------------

bool rvalue_compare(const RValue& lhs, const RValue& rhs, VmCmpOp op, double epsilon) noexcept {
    // Undefined comparisons
    if (lhs.is_undefined() || rhs.is_undefined()) {
        const bool both_undef = lhs.is_undefined() && rhs.is_undefined();
        switch (op) {
            case VmCmpOp::Eq: return both_undef;
            case VmCmpOp::Ne: return !both_undef;
            default:          return false;
        }
    }

    // String vs String
    if (lhs.is_string() && rhs.is_string()) {
        const int c = lhs.as_string_view().compare(rhs.as_string_view());
        switch (op) {
            case VmCmpOp::Lt: return c < 0;
            case VmCmpOp::Le: return c <= 0;
            case VmCmpOp::Eq: return c == 0;
            case VmCmpOp::Ne: return c != 0;
            case VmCmpOp::Ge: return c >= 0;
            case VmCmpOp::Gt: return c > 0;
            default:          return false;
        }
    }

    // Exact Int64 vs Int64
    if (lhs.kind == ValueKind::Int64 && rhs.kind == ValueKind::Int64) {
        const std::int64_t a = lhs.v.i64;
        const std::int64_t b = rhs.v.i64;
        switch (op) {
            case VmCmpOp::Lt: return a < b;
            case VmCmpOp::Le: return a <= b;
            case VmCmpOp::Eq: return a == b;
            case VmCmpOp::Ne: return a != b;
            case VmCmpOp::Ge: return a >= b;
            case VmCmpOp::Gt: return a > b;
            default:          return false;
        }
    }

    // Numeric / Ref comparisons
    const bool lhs_num = lhs.is_numeric() || lhs.is_ref();
    const bool rhs_num = rhs.is_numeric() || rhs.is_ref();
    if (lhs_num && rhs_num) {
        if (lhs.is_ref() && rhs.is_ref() && lhs.ref_type() != rhs.ref_type()) {
            return (op == VmCmpOp::Ne);
        }
        const double a = lhs.as_real();
        const double b = rhs.as_real();
        const double diff = a - b;
        switch (op) {
            case VmCmpOp::Eq: return std::fabs(diff) <= epsilon;
            case VmCmpOp::Ne: return std::fabs(diff) > epsilon;
            case VmCmpOp::Lt: return diff < -epsilon;
            case VmCmpOp::Le: return diff <= epsilon;
            case VmCmpOp::Gt: return diff > epsilon;
            case VmCmpOp::Ge: return diff >= -epsilon;
            default:          return false;
        }
    }

    // Reference identity for pointers, arrays, objects, methods
    bool eq = false;
    if (lhs.kind == rhs.kind) {
        eq = (lhs.v.u64 == rhs.v.u64);
    }
    switch (op) {
        case VmCmpOp::Eq: return eq;
        case VmCmpOp::Ne: return !eq;
        default:          return false;
    }
}

} // namespace gms
