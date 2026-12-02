#include "runtime/builtins_phase5.h"

#include "core/log.h"
#include "core/utf8.h"
#include "runtime/game_runtime.h"
#include "runtime/json_value.h"

#include <yyjson.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

inline InstanceObject* as_inst(YYObjectBase* obj) noexcept {
    return (obj != nullptr && obj->object_kind() == ObjectKind::Instance)
        ? static_cast<InstanceObject*>(obj) : nullptr;
}

inline bool is_callable_value(Vm& vm, const RValue& val) noexcept {
    if (val.is_method()) return true;
    if (val.is_ref()) {
        return val.ref_type() == AssetRefType::Function || val.ref_type() == AssetRefType::Script;
    }
    if (val.kind == ValueKind::Real || val.kind == ValueKind::Int32 || val.kind == ValueKind::Int64) {
        const std::int32_t sid = val.as_int32();
        if (sid >= 0 && static_cast<std::size_t>(sid) < vm.game_data().scripts.size()) {
            return vm.game_data().scripts[static_cast<std::size_t>(sid)].code_id >= 0;
        }
    }
    return false;
}

inline RValue invoke_cb(
    Vm& vm, const RValue& fn, YYObjectBase* self, const RValue* args, std::size_t argc) {
    auto res = vm.call_value(fn, self, self, args, argc, false);
    if (!res) {
        return RValue::make_undefined();
    }
    return std::move(res.value());
}

// ---------------------------------------------------------------------------
// GM Array Slice Helper (handles negative offsets & negative reverse lengths)
// ---------------------------------------------------------------------------
inline void resolve_array_slice(
    std::size_t len, const RValue* args, std::size_t argc, std::size_t offset_arg_idx,
    std::int64_t& out_start, std::int64_t& out_count, std::int64_t& out_step) noexcept {
    if (len == 0u) {
        out_start = 0;
        out_count = 0;
        out_step = 1;
        return;
    }
    const std::int64_t n = static_cast<std::int64_t>(len);
    std::int64_t offset = (argc > offset_arg_idx && !args[offset_arg_idx].is_undefined())
        ? args[offset_arg_idx].as_int64() : 0;
    if (offset < 0) offset = n + offset;
    if (offset < 0) offset = 0;
    if (offset >= n) {
        out_start = n;
        out_count = 0;
        out_step = 1;
        return;
    }

    const bool has_len = (argc > offset_arg_idx + 1u && !args[offset_arg_idx + 1u].is_undefined());
    std::int64_t req_len = has_len ? args[offset_arg_idx + 1u].as_int64() : (n - offset);
    if (req_len == 0) {
        out_start = offset;
        out_count = 0;
        out_step = 1;
        return;
    }
    if (req_len < 0) {
        out_start = offset;
        out_step = -1;
        out_count = std::min(-req_len, offset + 1);
    } else {
        out_start = offset;
        out_step = 1;
        out_count = std::min(req_len, n - offset);
    }
}

// ---------------------------------------------------------------------------
// JSON Parse / Stringify Helpers (yyjson)
// ---------------------------------------------------------------------------

RValue json_to_rvalue(
    Vm& vm, YYObjectBase* self, yyjson_val* val, const RValue* filter_fn, const RValue& key_rv, int depth) {
    if (val == nullptr || depth > 128) return RValue::make_undefined();
    RValue out = RValue::make_undefined();
    Vm::ScopedRoot root(vm, out);
    switch (yyjson_get_type(val)) {
        case YYJSON_TYPE_NULL:
            out = RValue::make_undefined();
            break;
        case YYJSON_TYPE_BOOL:
            out = RValue::make_bool(yyjson_get_bool(val));
            break;
        case YYJSON_TYPE_NUM:
            if (yyjson_is_sint(val)) {
                const std::int64_t iv = yyjson_get_sint(val);
                if (iv >= -9007199254740992LL && iv <= 9007199254740992LL) {
                    out = RValue::make_real(static_cast<double>(iv));
                } else {
                    out = RValue::make_int64(iv);
                }
            } else if (yyjson_is_uint(val)) {
                const std::uint64_t uv = yyjson_get_uint(val);
                if (uv <= 9007199254740992ULL) {
                    out = RValue::make_real(static_cast<double>(uv));
                } else {
                    out = RValue::make_int64(static_cast<std::int64_t>(uv));
                }
            } else {
                out = RValue::make_real(yyjson_get_real(val));
            }
            break;
        case YYJSON_TYPE_STR:
            out = decode_json_string(vm, {yyjson_get_str(val), yyjson_get_len(val)});
            break;
        case YYJSON_TYPE_ARR: {
            const std::size_t n = yyjson_arr_size(val);
            RefArray* arr = vm.heap().alloc_array(n, vm.current_array_owner());
            out = RValue::make_array(arr);
            std::size_t idx = 0, max = 0;
            yyjson_val* elem = nullptr;
            yyjson_arr_foreach(val, idx, max, elem) {
                arr->elements[idx] = json_to_rvalue(
                    vm, self, elem, filter_fn, RValue::make_real(static_cast<double>(idx)), depth + 1);
            }
            break;
        }
        case YYJSON_TYPE_OBJ: {
            StructObject* so = vm.heap().alloc_struct();
            out = RValue::make_object(so);
            std::size_t idx = 0, max = 0;
            yyjson_val* k = nullptr;
            yyjson_val* v = nullptr;
            yyjson_obj_foreach(val, idx, max, k, v) {
                const std::string_view ksv(yyjson_get_str(k), yyjson_get_len(k));
                RValue child = json_to_rvalue(vm, self, v, filter_fn, RValue::make_string(ksv), depth + 1);
                so->set_var(ksv, std::move(child));
            }
            break;
        }
        default:
            out = RValue::make_undefined();
            break;
    }

    if (filter_fn != nullptr) {
        RValue cb_args[2] = {key_rv, out};
        out = invoke_cb(vm, *filter_fn, self, cb_args, 2u);
    }
    return out;
}

yyjson_mut_val* rvalue_to_json(
    Vm& vm, YYObjectBase* self, yyjson_mut_doc* doc,
    const RValue& input_rv, const RValue* filter_fn, const RValue& key_rv,
    std::unordered_set<const void*>& visiting, int depth) {
    if (depth > 128) return yyjson_mut_null(doc);

    RValue cur = input_rv;
    Vm::ScopedRoot root(vm, cur);
    if (filter_fn != nullptr) {
        RValue cb_args[2] = {key_rv, cur};
        cur = invoke_cb(vm, *filter_fn, self, cb_args, 2u);
    }

    switch (cur.kind) {
        case ValueKind::Undefined:
        case ValueKind::Unset:
            return yyjson_mut_null(doc);
        case ValueKind::Bool:
            return yyjson_mut_bool(doc, cur.v.i32 != 0);
        case ValueKind::Int32:
            return yyjson_mut_sint(doc, static_cast<std::int64_t>(cur.v.i32));
        case ValueKind::Int64: {
            const auto i = cur.v.i64;
            if (i >= INT32_MIN && i <= INT32_MAX) return yyjson_mut_sint(doc, i);
            const double d = static_cast<double>(i);
            if (d < 0x1p63 && static_cast<std::int64_t>(d) == i) return yyjson_mut_real(doc, d);
            char hex[16];
            const auto end = std::to_chars(hex, hex + sizeof(hex), static_cast<std::uint64_t>(i), 16).ptr;
            const std::string marker = "@i64@" + std::string(hex, end) + "$i64$";
            return yyjson_mut_strncpy(doc, marker.data(), marker.size());
        }
        case ValueKind::Real:
            if (std::isnan(cur.v.f64)) return yyjson_mut_str(doc, "@@nan$$");
            if (std::isinf(cur.v.f64)) return yyjson_mut_str(doc, cur.v.f64 > 0 ? "@@infinity$$" : "@@-infinity$$");
            return yyjson_mut_real(doc, cur.v.f64);
        case ValueKind::String: {
            const std::string_view sv = cur.as_string_view();
            return yyjson_mut_strncpy(doc, sv.data(), sv.size());
        }
        case ValueKind::Ref: {
            const auto type = cur.ref_type();
            std::string key = TagManager::asset_name_for(vm.game_data(), rt(vm)->assets(),
                                                       static_cast<int>(type), cur.ref_index());
            if (key.empty()) key = std::to_string(cur.ref_index());
            const std::string marker = std::string("@ref ") + asset_ref_name(type) + "(" + key + ")";
            return yyjson_mut_strncpy(doc, marker.data(), marker.size());
        }
        case ValueKind::Ptr:
        case ValueKind::Method: {
            const std::string s = cur.to_gml_string();
            return yyjson_mut_strncpy(doc, s.data(), s.size());
        }
        case ValueKind::Array: {
            if (cur.v.arr == nullptr) return yyjson_mut_arr(doc);
            if (!visiting.insert(cur.v.arr).second) {
                return yyjson_mut_str(doc, "[circular]");
            }
            yyjson_mut_val* jarr = yyjson_mut_arr(doc);
            for (std::size_t i = 0; i < cur.v.arr->elements.size(); ++i) {
                yyjson_mut_val* je = rvalue_to_json(
                    vm, self, doc, cur.v.arr->elements[i], filter_fn,
                    RValue::make_real(static_cast<double>(i)), visiting, depth + 1);
                yyjson_mut_arr_append(jarr, je);
            }
            visiting.erase(cur.v.arr);
            return jarr;
        }
        case ValueKind::Object: {
            if (cur.v.obj == nullptr) return yyjson_mut_null(doc);
            if (cur.v.obj->object_kind() == ObjectKind::Instance) {
                const std::string s = cur.to_gml_string();
                return yyjson_mut_strncpy(doc, s.data(), s.size());
            }
            if (!visiting.insert(cur.v.obj).second) {
                return yyjson_mut_str(doc, "{circular}");
            }
            yyjson_mut_val* jobj = yyjson_mut_obj(doc);
            const auto ids = cur.v.obj->var_order_ids();
            for (std::uint32_t vid : ids) {
                const std::string name = vm.heap().var_name_by_id(vid);
                const RValue* val = cur.v.obj->find_own_var_id(vid);
                if (val == nullptr) continue;
                yyjson_mut_val* jv = rvalue_to_json(
                    vm, self, doc, *val, filter_fn, RValue::make_string(name), visiting, depth + 1);
                yyjson_mut_obj_add(jobj, yyjson_mut_strncpy(doc, name.data(), name.size()), jv);
            }
            visiting.erase(cur.v.obj);
            return jobj;
        }
    }
    return yyjson_mut_null(doc);
}

// ---------------------------------------------------------------------------
// Constructor Name & Deep Clone Helpers
// ---------------------------------------------------------------------------

std::string strip_ctor_prefix(std::string_view name) {
    constexpr std::string_view kGmlScript = "gml_Script_";
    constexpr std::string_view kAnon = "anon_";
    if (name.starts_with(kGmlScript)) name.remove_prefix(kGmlScript.size());
    if (name.starts_with(kAnon)) {
        const std::size_t sep = name.find("_gml_");
        if (sep != std::string_view::npos) name = name.substr(0, sep);
    }
    return std::string(name);
}

std::string extract_constructor_name(Vm& vm, const RValue& ctor) {
    if (ctor.is_string()) {
        return std::string(ctor.as_string_view());
    }
    if (ctor.is_method()) {
        const auto* m = static_cast<const MethodObject*>(ctor.v.obj);
        if (m->code_id >= 0 && static_cast<std::size_t>(m->code_id) < vm.program().code_entries.size()) {
            return strip_ctor_prefix(vm.program().code_entries[static_cast<std::size_t>(m->code_id)].name);
        }
        if (m->func_id >= 0 && static_cast<std::size_t>(m->func_id) < vm.program().func_symbols.size()) {
            return strip_ctor_prefix(vm.program().func_symbols[static_cast<std::size_t>(m->func_id)].name);
        }
    }
    if (ctor.is_ref() && ctor.ref_type() == AssetRefType::Function) {
        const std::int32_t fid = ctor.ref_index();
        if (fid >= 0 && static_cast<std::size_t>(fid) < vm.program().func_symbols.size()) {
            return strip_ctor_prefix(vm.program().func_symbols[static_cast<std::size_t>(fid)].name);
        }
    }
    if (ctor.is_numeric() || (ctor.is_ref() && ctor.ref_type() == AssetRefType::Script)) {
        const std::int32_t sid = ctor.as_int32();
        if (sid >= 0 && static_cast<std::size_t>(sid) < vm.game_data().scripts.size()) {
            return strip_ctor_prefix(vm.game_data().scripts[static_cast<std::size_t>(sid)].name);
        }
    }
    return {};
}

RValue deep_clone_value(
    Vm& vm, const RValue& val, int depth,
    std::unordered_map<const void*, RValue>& seen) {
    if (depth <= 0) return val;
    if (val.is_array()) {
        if (const auto it = seen.find(val.v.arr); it != seen.end()) {
            return it->second;
        }
        RefArray* copy = vm.heap().alloc_array(val.v.arr->elements.size(), vm.current_array_owner());
        RValue rv = RValue::make_array(copy);
        seen.emplace(val.v.arr, rv);
        for (std::size_t i = 0; i < val.v.arr->elements.size(); ++i) {
            copy->elements[i] = deep_clone_value(vm, val.v.arr->elements[i], depth - 1, seen);
        }
        return rv;
    }
    if (val.is_object() && val.v.obj->object_kind() == ObjectKind::Struct) {
        const auto* src = static_cast<const StructObject*>(val.v.obj);
        if (const auto it = seen.find(src); it != seen.end()) {
            return it->second;
        }
        if (src->is_weak_ref) {
            return RValue::make_object(vm.heap().alloc_weak_ref(src->weak_target));
        }
        StructObject* dst = vm.heap().alloc_struct();
        dst->constructor_name = src->constructor_name;
        dst->set_prototype(src->prototype());
        RValue rv = RValue::make_object(dst);
        seen.emplace(src, rv);
        for (std::uint32_t vid : src->var_order_ids()) {
            if (const RValue* fv = src->find_own_var_id(vid)) {
                dst->set_var_id(vid, deep_clone_value(vm, *fv, depth - 1, seen));
            }
        }
        return rv;
    }
    return val;
}

// ---------------------------------------------------------------------------
// Tag Helpers
// ---------------------------------------------------------------------------

std::vector<std::string> extract_tag_list(const RValue& arg) {
    std::vector<std::string> out;
    if (arg.is_array()) {
        for (const RValue& e : arg.v.arr->elements) {
            out.push_back(e.to_gml_string());
        }
    } else if (!arg.is_undefined()) {
        out.push_back(arg.to_gml_string());
    }
    return out;
}

bool resolve_tag_asset_arg(
    Vm& vm, GameRuntime& r, const RValue* a, std::size_t n, std::size_t type_arg_idx,
    std::int32_t& out_gml_type, std::int32_t& out_id) {
    if (n < 1u) return false;
    if (a[0].is_string()) {
        return TagManager::resolve_asset_name(vm.game_data(), r.assets(), a[0].as_string_view(), out_gml_type, out_id);
    }
    if (a[0].is_ref()) {
        out_id = a[0].ref_index();
        if (n > type_arg_idx && !a[type_arg_idx].is_undefined()) {
            out_gml_type = a[type_arg_idx].as_int32();
        } else {
            out_gml_type = static_cast<std::int32_t>(a[0].ref_type());
        }
        return true;
    }
    if (n > type_arg_idx) {
        out_id = a[0].as_int32();
        out_gml_type = a[type_arg_idx].as_int32();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Calendar / Date Helpers (shared logic with Phase 4, honoring timezone_mode)
// ---------------------------------------------------------------------------

constexpr std::int64_t kGmEpochOffsetDays = 25569;

inline std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) noexcept {
    y -= (m <= 2u) ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m > 2u ? (m - 3u) : (m + 9u)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

inline void civil_from_days(std::int64_t z, int& y, int& m, int& d) noexcept {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const std::int64_t yr = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    const unsigned day = doy - (153u * mp + 2u) / 5u + 1u;
    const unsigned month = (mp < 10u) ? (mp + 3u) : (mp - 9u);
    y = static_cast<int>(yr + (month <= 2u ? 1 : 0));
    m = static_cast<int>(month);
    d = static_cast<int>(day);
}

inline bool is_leap_year_int(int y) noexcept {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

inline int days_in_month_int(int y, int m) noexcept {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap_year_int(y)) return 29;
    return kDays[m - 1];
}

struct DateParts {
    int year = 1899;
    int month = 12;
    int day = 30;
    int weekday = 6;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int day_of_year = 1;
};

inline double make_datetime(int y, int m, int d, int h, int mi, int s) noexcept {
    const unsigned um = static_cast<unsigned>(std::clamp(m, 1, 12));
    const unsigned ud = static_cast<unsigned>(std::clamp(d, 1, 31));
    const std::int64_t gm_days = days_from_civil(y, um, ud) + kGmEpochOffsetDays;
    return static_cast<double>(gm_days) + (h * 3600.0 + mi * 60.0 + s) / 86400.0;
}

inline DateParts split_datetime(double dt) noexcept {
    const std::int64_t total_sec = static_cast<std::int64_t>(std::llround(dt * 86400.0));
    std::int64_t gm_days = total_sec / 86400;
    std::int64_t sec_of_day = total_sec % 86400;
    if (sec_of_day < 0) {
        sec_of_day += 86400;
        --gm_days;
    }
    const std::int64_t unix_days = gm_days - kGmEpochOffsetDays;
    DateParts p{};
    civil_from_days(unix_days, p.year, p.month, p.day);
    p.weekday = static_cast<int>(((unix_days + 4) % 7 + 7) % 7);
    p.hour = static_cast<int>(sec_of_day / 3600);
    p.minute = static_cast<int>((sec_of_day % 3600) / 60);
    p.second = static_cast<int>(sec_of_day % 60);
    p.day_of_year = static_cast<int>(unix_days - days_from_civil(p.year, 1u, 1u)) + 1;
    return p;
}

inline std::tm current_tm_for_tz(std::int32_t tz_mode) noexcept {
    const std::time_t now = std::time(nullptr);
    std::tm tm_val{};
#if defined(_WIN32)
    if (tz_mode == 1) gmtime_s(&tm_val, &now);
    else localtime_s(&tm_val, &now);
#else
    if (tz_mode == 1) gmtime_r(&now, &tm_val);
    else localtime_r(&now, &tm_val);
#endif
    return tm_val;
}

// ---------------------------------------------------------------------------
// Collision List Collector Helper
// ---------------------------------------------------------------------------
template <typename Pred>
RValue collect_collision_list(
    Vm& vm, GameRuntime& r, const RValue& target, const InstanceObject* ignore,
    std::int32_t ds_list_id, bool ordered, double ref_x, double ref_y, Pred&& pred) {
    if (!r.ds().exists(ds_list_id, DsType::List)) return RValue::make_real(0.0);
    std::vector<InstanceObject*> hits;
    visit_collision_targets(target, [&](std::int32_t id) {
        vm.for_each_matching_instance(id, [&](InstanceObject* inst) {
            if (inst != ignore && pred(*inst)) hits.push_back(inst);
            return true;
        });
        return true;
    });
    if (ordered && hits.size() > 1u) {
        std::sort(hits.begin(), hits.end(), [&](const InstanceObject* a, const InstanceObject* b) {
            const double da = (a->x - ref_x) * (a->x - ref_x) + (a->y - ref_y) * (a->y - ref_y);
            const double db = (b->x - ref_x) * (b->x - ref_x) + (b->y - ref_y) * (b->y - ref_y);
            return da < db;
        });
    }
    for (InstanceObject* h : hits) {
        r.ds().list_add(ds_list_id, RValue::make_real(static_cast<double>(h->instance_id)));
    }
    return RValue::make_real(static_cast<double>(hits.size()));
}

RValue string_trim_impl(const RValue* a, std::size_t n, bool trim_left, bool trim_right) {
    if (n < 1u) return RValue::make_string("");
    std::string s = a[0].to_gml_string();
    std::vector<std::string> tokens;
    if (n >= 2u && a[1].is_array()) {
        for (const RValue& e : a[1].v.arr->elements) {
            std::string t = e.to_gml_string();
            if (!t.empty()) tokens.push_back(std::move(t));
        }
    }
    auto is_ws = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    };
    std::size_t lo = 0, hi = s.size();
    if (tokens.empty()) {
        if (trim_left) while (lo < hi && is_ws(static_cast<unsigned char>(s[lo]))) ++lo;
        if (trim_right) while (hi > lo && is_ws(static_cast<unsigned char>(s[hi - 1u]))) --hi;
    } else {
        if (trim_left) {
            bool moved = true;
            while (moved && lo < hi) {
                moved = false;
                for (const std::string& t : tokens) {
                    if (hi - lo >= t.size() && std::string_view(s.data() + lo, t.size()) == t) {
                        lo += t.size();
                        moved = true;
                        break;
                    }
                }
            }
        }
        if (trim_right) {
            bool moved = true;
            while (moved && hi > lo) {
                moved = false;
                for (const std::string& t : tokens) {
                    if (hi - lo >= t.size() && std::string_view(s.data() + hi - t.size(), t.size()) == t) {
                        hi -= t.size();
                        moved = true;
                        break;
                    }
                }
            }
        }
    }
    return RValue::make_string(s.substr(lo, hi - lo));
}

} // namespace

RValue decode_json_string(Vm& vm, std::string_view value) {
    if (value == "@@nan$$") return RValue::make_real(std::numeric_limits<double>::quiet_NaN());
    if (value == "@@infinity$$") return RValue::make_real(std::numeric_limits<double>::infinity());
    if (value == "@@-infinity$$") return RValue::make_real(-std::numeric_limits<double>::infinity());
    if (value.starts_with("@i64@") && value.ends_with("$i64$") && value.size() > 10u) {
        const auto hex = value.substr(5, value.size() - 10);
        std::uint64_t bits = 0;
        const auto [ptr, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), bits, 16);
        if (ec == std::errc{} && ptr == hex.data() + hex.size())
            return RValue::make_int64(std::bit_cast<std::int64_t>(bits));
    }
    if (value.starts_with("@ref ") && value.ends_with(')')) {
        const auto open = value.find('(', 5);
        AssetRefType type;
        if (open != value.npos && asset_ref_type_from_name(value.substr(5, open - 5), type)) {
            const auto key = value.substr(open + 1, value.size() - open - 2);
            std::int32_t id = -1;
            const auto [ptr, ec] = std::from_chars(key.data(), key.data() + key.size(), id);
            if (ec == std::errc{} && ptr == key.data() + key.size()) return RValue::make_ref(type, id);
            std::int32_t kind = -1;
            if (TagManager::resolve_asset_name(vm.game_data(), rt(vm)->assets(), key, kind, id) &&
                kind == static_cast<int>(type)) return RValue::make_ref(type, id);
        }
    }
    return RValue::make_string(value);
}

yyjson_mut_val* encode_json_value(Vm& vm, yyjson_mut_doc* doc, const RValue& value) {
    std::unordered_set<const void*> visiting;
    return rvalue_to_json(vm, nullptr, doc, value, nullptr, RValue::make_undefined(), visiting, 0);
}

void register_phase5_std_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // 1. Modern JSON (json_parse / json_stringify)
    // =========================================================================
    vm.register_builtin("json_parse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) {
            v.throw_runtime_error("json_parse requires a JSON string");
            return RValue::make_undefined();
        }
        const std::string s = a[0].to_gml_string();
        const RValue* filter_fn = (n >= 2u && !a[1].is_undefined() && is_callable_value(v, a[1])) ? &a[1] : nullptr;
        yyjson_read_err err{};
        yyjson_doc* doc = yyjson_read_opts(
            const_cast<char*>(s.data()), s.size(),
            YYJSON_READ_ALLOW_TRAILING_COMMAS | YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_INF_AND_NAN,
            nullptr, &err);
        if (doc == nullptr) {
            v.throw_runtime_error(log_format("json_parse failed: %s", err.msg ? err.msg : "syntax error"));
            return RValue::make_undefined();
        }
        RValue result = json_to_rvalue(v, self, yyjson_doc_get_root(doc), filter_fn, RValue::make_string(""), 0);
        yyjson_doc_free(doc);
        return result;
    });

    vm.register_builtin("json_stringify", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("null");
        const bool prettify = (n >= 2u) ? a[1].as_bool() : false;
        const RValue* filter_fn = (n >= 3u && !a[2].is_undefined() && is_callable_value(v, a[2])) ? &a[2] : nullptr;
        yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
        if (doc == nullptr) return RValue::make_string("null");
        std::unordered_set<const void*> visiting;
        yyjson_mut_val* root = rvalue_to_json(v, self, doc, a[0], filter_fn, RValue::make_string(""), visiting, 0);
        yyjson_mut_doc_set_root(doc, root);
        const yyjson_write_flag flags = prettify
            ? (YYJSON_WRITE_PRETTY | YYJSON_WRITE_ALLOW_INF_AND_NAN)
            : YYJSON_WRITE_ALLOW_INF_AND_NAN;
        std::size_t out_len = 0;
        char* text = yyjson_mut_write(doc, flags, &out_len);
        yyjson_mut_doc_free(doc);
        if (text == nullptr) return RValue::make_string("null");
        std::string res(text, out_len);
        std::free(text);
        return RValue::make_string(std::move(res));
    });

    // =========================================================================
    // 2. Structs, Reflection, Weak References, Type Predicates & Handles
    // =========================================================================
    vm.register_builtin("variable_get_hash", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-1.0);
        const std::uint32_t id = v.heap().field_name_id(a[0].to_gml_string(), true);
        return RValue::make_real(static_cast<double>(id));
    });
    vm.register_builtin("struct_get_from_hash", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_undefined();
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        if (target == nullptr) return RValue::make_undefined();
        const std::uint32_t hash = static_cast<std::uint32_t>(a[1].as_int64());
        if (target->object_kind() == ObjectKind::Struct) {
            const auto* so = static_cast<const StructObject*>(target);
            if (so->is_weak_ref && hash == v.heap().find_var_name("ref")) {
                if (so->weak_target == nullptr) return RValue::make_undefined();
                if (so->weak_target->object_kind() == ObjectKind::Instance &&
                    static_cast<const InstanceObject*>(so->weak_target)->destroyed) {
                    return RValue::make_undefined();
                }
                return RValue::make_object(so->weak_target);
            }
        }
        const RValue* val = target->find_var_id(hash);
        return val ? *val : RValue::make_undefined();
    });
    vm.register_builtin("struct_set_from_hash", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_undefined();
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        if (target != nullptr) {
            target->set_var_id(static_cast<std::uint32_t>(a[1].as_int64()), a[2]);
        }
        return RValue::make_undefined();
    });
    auto fn_struct_foreach = [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_undefined();
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        if (target == nullptr) return RValue::make_undefined();
        const std::vector<std::uint32_t> ids = target->var_order_ids();
        for (std::uint32_t vid : ids) {
            const RValue* fv = target->find_own_var_id(vid);
            if (fv == nullptr) continue;
            RValue cb_args[2] = {RValue::make_string(v.heap().var_name_by_id(vid)), *fv};
            (void)invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return RValue::make_undefined();
    };
    vm.register_builtin("struct_foreach", fn_struct_foreach);
    vm.register_builtin("variable_struct_foreach", fn_struct_foreach);

    vm.register_builtin("variable_clone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_undefined();
        const int depth = (n >= 2u) ? a[1].as_int32() : 128;
        std::unordered_map<const void*, RValue> seen;
        return deep_clone_value(v, a[0], depth, seen);
    });
    vm.register_builtin("variable_instance_names_count", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        YYObjectBase* target = v.resolve_object_target(a[0], self);
        return RValue::make_real(target ? static_cast<double>(target->var_count()) : 0.0);
    });

    vm.register_builtin("static_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_undefined();
        if (a[0].is_object() && a[0].v.obj->object_kind() == ObjectKind::Struct) {
            YYObjectBase* proto = a[0].v.obj->prototype();
            return proto ? RValue::make_object(proto) : RValue::make_undefined();
        }
        if (a[0].is_method()) {
            const auto* m = static_cast<const MethodObject*>(a[0].v.obj);
            if (m->code_id >= 0) {
                return RValue::make_object(v.get_or_create_static_scope(static_cast<std::uint32_t>(m->code_id)));
            }
        }
        if (a[0].is_ref() && a[0].ref_type() == AssetRefType::Function) {
            const std::int32_t fid = a[0].ref_index();
            if (fid >= 0 && static_cast<std::size_t>(fid) < v.program().func_symbols.size()) {
                const std::int32_t cid = v.program().func_symbols[static_cast<std::size_t>(fid)].code_id;
                if (cid >= 0) return RValue::make_object(v.get_or_create_static_scope(static_cast<std::uint32_t>(cid)));
            }
        }
        if (a[0].is_numeric() || (a[0].is_ref() && a[0].ref_type() == AssetRefType::Script)) {
            const std::int32_t sid = a[0].as_int32();
            if (sid >= 0 && static_cast<std::size_t>(sid) < v.game_data().scripts.size()) {
                const std::int32_t cid = v.game_data().scripts[static_cast<std::size_t>(sid)].code_id;
                if (cid >= 0) return RValue::make_object(v.get_or_create_static_scope(static_cast<std::uint32_t>(cid)));
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("static_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u && a[0].is_object()) {
            YYObjectBase* proto = a[1].is_object() ? a[1].v.obj : nullptr;
            a[0].v.obj->set_prototype(proto);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("instanceof", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_object()) return RValue::make_undefined();
        if (a[0].v.obj->object_kind() == ObjectKind::Struct) {
            const auto* so = static_cast<const StructObject*>(a[0].v.obj);
            if (so->is_weak_ref) return RValue::make_string("weakref");
            if (!so->constructor_name.empty()) return RValue::make_string(so->constructor_name);
            return RValue::make_string("struct");
        }
        if (a[0].v.obj->object_kind() == ObjectKind::Static) {
            const auto* st = static_cast<const StaticObject*>(a[0].v.obj);
            return RValue::make_string(!st->constructor_name.empty() ? st->constructor_name : "struct");
        }
        if (a[0].v.obj->object_kind() == ObjectKind::Instance) {
            return RValue::make_string("instance");
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("is_instanceof", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_object() || a[0].v.obj->object_kind() != ObjectKind::Struct) {
            return RValue::make_bool(false);
        }
        const std::string target_name = extract_constructor_name(v, a[1]);
        if (target_name.empty()) return RValue::make_bool(false);
        const auto* so = static_cast<const StructObject*>(a[0].v.obj);
        if (so->constructor_name == target_name) return RValue::make_bool(true);
        YYObjectBase* p = so->prototype();
        int guard = 0;
        while (p != nullptr && guard++ < 64) {
            if (p->object_kind() == ObjectKind::Static &&
                static_cast<const StaticObject*>(p)->constructor_name == target_name) {
                return RValue::make_bool(true);
            }
            if (p->object_kind() == ObjectKind::Struct &&
                static_cast<const StructObject*>(p)->constructor_name == target_name) {
                return RValue::make_bool(true);
            }
            p = p->prototype();
        }
        return RValue::make_bool(false);
    });

    // Weak references
    vm.register_builtin("weak_ref_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_undefined();
        YYObjectBase* target = nullptr;
        if (a[0].is_object() || a[0].is_method()) {
            target = a[0].v.obj;
        } else if (a[0].is_numeric() || (a[0].is_ref() && (a[0].ref_type() == AssetRefType::Instance || a[0].ref_type() == AssetRefType::RoomInstance))) {
            target = v.find_instance_by_id(a[0].as_int32());
        }
        if (target == nullptr) return RValue::make_undefined();
        return RValue::make_object(v.heap().alloc_weak_ref(target));
    });
    vm.register_builtin("weak_ref_alive", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_object() || a[0].v.obj->object_kind() != ObjectKind::Struct) {
            return RValue::make_undefined();
        }
        const auto* so = static_cast<const StructObject*>(a[0].v.obj);
        if (!so->is_weak_ref) return RValue::make_undefined();
        bool alive = (so->weak_target != nullptr);
        if (alive && so->weak_target->object_kind() == ObjectKind::Instance &&
            static_cast<const InstanceObject*>(so->weak_target)->destroyed) {
            alive = false;
        }
        return RValue::make_bool(alive);
    });
    vm.register_builtin("weak_ref_any_alive", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_bool(false);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const RValue& el = elems[static_cast<std::size_t>(start + k * step)];
            if (el.is_object() && el.v.obj->object_kind() == ObjectKind::Struct) {
                const auto* so = static_cast<const StructObject*>(el.v.obj);
                if (so->is_weak_ref && so->weak_target != nullptr &&
                    (so->weak_target->object_kind() != ObjectKind::Instance ||
                     !static_cast<const InstanceObject*>(so->weak_target)->destroyed)) {
                    return RValue::make_bool(true);
                }
            }
        }
        return RValue::make_bool(false);
    });

    // Type predicates & handle/ptr conversions
    vm.register_builtin("is_bool", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_bool());
    });
    vm.register_builtin("is_numeric", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_numeric());
    });
    vm.register_builtin("is_int32", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_int32());
    });
    vm.register_builtin("is_int64", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_int64());
    });
    vm.register_builtin("is_ptr", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].is_ptr());
    });
    vm.register_builtin("is_handle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(
            n >= 1u && (a[0].is_handle() || (a[0].is_object() && a[0].v.obj->object_kind() == ObjectKind::Instance)));
    });
    vm.register_builtin("is_callable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && is_callable_value(v, a[0]));
    });
    vm.register_builtin("is_nan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].kind == ValueKind::Real && std::isnan(a[0].v.f64));
    });
    vm.register_builtin("is_infinity", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && a[0].kind == ValueKind::Real && std::isinf(a[0].v.f64));
    });
    vm.register_builtin("is_vec3", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("is_vec4", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("ptr", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_ptr(nullptr);
        if (a[0].is_ptr()) return a[0];
        return RValue::make_ptr(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a[0].as_int64())));
    });
    vm.register_builtin("handle_parse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (n < 1u || !a[0].is_string()) return RValue::make_undefined();
        std::string_view s = a[0].as_string_view();
        if (!s.starts_with("ref ")) return RValue::make_undefined();
        s.remove_prefix(4u);

        AssetRefType rtype{};
        std::size_t sep = s.find(' ');
        while (sep != s.npos && !asset_ref_type_from_name(s.substr(0, sep), rtype)) {
            sep = s.find(' ', sep + 1);
        }
        if (sep == s.npos) {
            sep = s.find(' ');
            if (sep == s.npos) return RValue::make_undefined();
            int type = 0;
            const auto [end, ec] = std::from_chars(s.data(), s.data() + sep, type);
            if (ec != std::errc{} || end != s.data() + sep) return RValue::make_undefined();
            rtype = static_cast<AssetRefType>(type & 0xff);
        }
        s.remove_prefix(sep + 1);
        while (!s.empty() && s.front() == ' ') s.remove_prefix(1u);
        if (s.empty()) return RValue::make_undefined();

        const std::string tail(s);
        char* end = nullptr;
        const long idx = std::strtol(tail.c_str(), &end, 10);
        if (end != tail.c_str() && *end == '\0') {
            return RValue::make_ref(rtype, static_cast<std::int32_t>(idx));
        }

        // Named asset / function lookup (e.g. "ref sprite spr_hero", "ref script my_fn")
        if (rtype == AssetRefType::Function || rtype == AssetRefType::Script) {
            for (std::size_t i = 0; i < v.program().func_symbols.size(); ++i) {
                if (v.program().func_symbols[i].name == tail) {
                    return RValue::make_ref(AssetRefType::Function, static_cast<std::int32_t>(i));
                }
            }
            for (std::size_t i = 0; i < v.game_data().scripts.size(); ++i) {
                if (v.game_data().scripts[i].name == tail) {
                    return RValue::make_ref(AssetRefType::Script, static_cast<std::int32_t>(i));
                }
            }
        }
        if (r != nullptr) {
            std::int32_t found_type = -1, found_id = -1;
            if (TagManager::resolve_asset_name(v.game_data(), r->assets(), tail, found_type, found_id)) {
                return RValue::make_ref(rtype, found_id);
            }
        }
        return RValue::make_ref(rtype, -1);
    });

    // =========================================================================
    // 3. Modern Functional Array API (array_*)
    // =========================================================================
    vm.register_builtin("array_foreach", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_undefined();
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            (void)invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_map", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        RefArray* out = v.heap().alloc_array(static_cast<std::size_t>(count), v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        Vm::ScopedRoot root(v, out_rv);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            out->elements[static_cast<std::size_t>(k)] = invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return out_rv;
    });

    vm.register_builtin("array_map_ext", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(0.0);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            arr->set(static_cast<std::size_t>(idx), invoke_cb(v, a[1], self, cb_args, 2u));
        }
        return RValue::make_real(static_cast<double>(count));
    });

    vm.register_builtin("array_filter", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        Vm::ScopedRoot root(v, out_rv);
        if (n < 2u || !a[0].is_array()) return out_rv;
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) {
                out->elements.push_back(arr->get(static_cast<std::size_t>(idx)));
            }
        }
        return out_rv;
    });

    vm.register_builtin("array_filter_ext", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(0.0);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        std::int64_t kept = 0;
        for (std::int64_t k = 0; k < count; ++k) {
            const auto idx = static_cast<std::size_t>(start + k * step);
            RValue cb_args[2] = {arr->get(idx), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) {
                arr->set(static_cast<std::size_t>(start + kept * step), arr->get(idx));
                ++kept;
            }
        }
        return RValue::make_real(static_cast<double>(kept));
    });

    vm.register_builtin("array_reduce", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_undefined();
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 3u, start, count, step);
        const bool has_init = (n >= 3u && !a[2].is_undefined());
        RValue acc = has_init ? a[2] : RValue::make_undefined();
        std::int64_t k0 = 0;
        if (!has_init) {
            if (count <= 0) return RValue::make_undefined();
            acc = arr->elements[static_cast<std::size_t>(start)];
            k0 = 1;
        }
        for (std::int64_t k = k0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[3] = {acc, arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            acc = invoke_cb(v, a[1], self, cb_args, 3u);
        }
        return acc;
    });

    vm.register_builtin("array_any", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_bool(false);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) return RValue::make_bool(true);
        }
        return RValue::make_bool(false);
    });

    vm.register_builtin("array_all", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_bool(true);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (!invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) return RValue::make_bool(false);
        }
        return RValue::make_bool(true);
    });

    vm.register_builtin("array_find_index", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(-1.0);
        RefArray* arr = a[0].v.arr;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(arr->elements.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue cb_args[2] = {arr->get(static_cast<std::size_t>(idx)), RValue::make_real(static_cast<double>(idx))};
            if (invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) {
                return RValue::make_real(static_cast<double>(idx));
            }
        }
        return RValue::make_real(-1.0);
    });

    vm.register_builtin("array_sort", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_undefined();
        auto& elems = a[0].v.arr->elements;
        if (elems.size() <= 1u) return RValue::make_undefined();
        const bool is_fn = a[1].is_method() ||
            (a[1].is_ref() && (a[1].ref_type() == AssetRefType::Function || a[1].ref_type() == AssetRefType::Script));
        if (is_fn) {
            const RValue cmp_fn = a[1];
            RValue snapshot = RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
            snapshot.v.arr->elements = elems;
            Vm::ScopedRoot root(v, snapshot);
            const auto& original = snapshot.v.arr->elements;
            std::vector<std::size_t> order(original.size());
            std::iota(order.begin(), order.end(), 0u);
            std::stable_sort(order.begin(), order.end(), [&](std::size_t lhs, std::size_t rhs) {
                RValue cb_args[2] = {original[lhs], original[rhs]};
                return invoke_cb(v, cmp_fn, self, cb_args, 2u).as_real() < 0.0;
            });
            if (elems.size() < order.size()) elems.resize(order.size());
            for (std::size_t i = 0; i < order.size(); ++i) elems[i] = original[order[i]];
        } else {
            const bool asc = a[1].as_bool();
            auto less_val = [&](const RValue& lhs, const RValue& rhs) {
                if (lhs.is_string() && rhs.is_string()) {
                    return lhs.as_string_view() < rhs.as_string_view();
                }
                if (lhs.is_string() != rhs.is_string()) {
                    return !lhs.is_string(); // numbers before strings
                }
                return lhs.as_real() < rhs.as_real();
            };
            std::stable_sort(elems.begin(), elems.end(), [&](const RValue& lhs, const RValue& rhs) {
                return asc ? less_val(lhs, rhs) : less_val(rhs, lhs);
            });
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_reverse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        RefArray* out = v.heap().alloc_array(static_cast<std::size_t>(count), v.current_array_owner());
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + (count - 1 - k) * step;
            out->elements[static_cast<std::size_t>(k)] = elems[static_cast<std::size_t>(idx)];
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_reverse_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_undefined();
        auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = 0; k < count / 2; ++k) {
            const std::size_t i1 = static_cast<std::size_t>(start + k * step);
            const std::size_t i2 = static_cast<std::size_t>(start + (count - 1 - k) * step);
            std::swap(elems[i1], elems[i2]);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_contains", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_bool(false);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            if (rvalue_compare(elems[static_cast<std::size_t>(start + k * step)], a[1], VmCmpOp::Eq, v.math_epsilon())) {
                return RValue::make_bool(true);
            }
        }
        return RValue::make_bool(false);
    });

    vm.register_builtin("array_contains_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array() || !a[1].is_array()) return RValue::make_bool(false);
        const auto& elems = a[0].v.arr->elements;
        const auto& needles = a[1].v.arr->elements;
        const bool match_all = (n >= 3u) ? a[2].as_bool() : false;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 3u, start, count, step);
        if (needles.empty()) return RValue::make_bool(match_all);
        for (const RValue& needle : needles) {
            bool found = false;
            for (std::int64_t k = 0; k < count; ++k) {
                if (rvalue_compare(elems[static_cast<std::size_t>(start + k * step)], needle, VmCmpOp::Eq, v.math_epsilon())) {
                    found = true;
                    break;
                }
            }
            if (match_all && !found) return RValue::make_bool(false);
            if (!match_all && found) return RValue::make_bool(true);
        }
        return RValue::make_bool(match_all);
    });

    vm.register_builtin("array_get_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[0].is_array()) return RValue::make_real(-1.0);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            if (rvalue_compare(elems[static_cast<std::size_t>(idx)], a[1], VmCmpOp::Eq, v.math_epsilon())) {
                return RValue::make_real(static_cast<double>(idx));
            }
        }
        return RValue::make_real(-1.0);
    });

    vm.register_builtin("array_first", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array() || a[0].v.arr->elements.empty()) return RValue::make_undefined();
        return a[0].v.arr->elements.front();
    });
    vm.register_builtin("array_last", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array() || a[0].v.arr->elements.empty()) return RValue::make_undefined();
        return a[0].v.arr->elements.back();
    });
    vm.register_builtin("array_shift", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array() || a[0].v.arr->elements.empty()) return RValue::make_undefined();
        RValue first = std::move(a[0].v.arr->elements.front());
        a[0].v.arr->elements.erase(a[0].v.arr->elements.begin());
        return first;
    });

    vm.register_builtin("array_concat", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        for (std::size_t i = 0; i < n; ++i) {
            if (a[i].is_array()) {
                for (const RValue& e : a[i].v.arr->elements) out->elements.push_back(e);
            }
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_union", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        for (std::size_t i = 0; i < n; ++i) {
            if (!a[i].is_array()) continue;
            for (const RValue& e : a[i].v.arr->elements) {
                bool dup = false;
                for (const RValue& existing : out->elements) {
                    if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
                }
                if (!dup) out->elements.push_back(e);
            }
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_intersection", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 1u || !a[0].is_array()) return RValue::make_array(out);
        for (const RValue& e : a[0].v.arr->elements) {
            bool dup = false;
            for (const RValue& existing : out->elements) {
                if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
            }
            if (dup) continue;
            bool in_all = true;
            for (std::size_t i = 1u; i < n; ++i) {
                if (!a[i].is_array()) { in_all = false; break; }
                bool found = false;
                for (const RValue& o : a[i].v.arr->elements) {
                    if (rvalue_compare(o, e, VmCmpOp::Eq, v.math_epsilon())) { found = true; break; }
                }
                if (!found) { in_all = false; break; }
            }
            if (in_all) out->elements.push_back(e);
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_unique", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 1u || !a[0].is_array()) return RValue::make_array(out);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const RValue& e = elems[static_cast<std::size_t>(start + k * step)];
            bool dup = false;
            for (const RValue& existing : out->elements) {
                if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
            }
            if (!dup) out->elements.push_back(e);
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_unique_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_real(0.0);
        auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        std::vector<RValue> uniq;
        for (std::int64_t k = 0; k < count; ++k) {
            const RValue& e = elems[static_cast<std::size_t>(start + k * step)];
            bool dup = false;
            for (const RValue& existing : uniq) {
                if (rvalue_compare(existing, e, VmCmpOp::Eq, v.math_epsilon())) { dup = true; break; }
            }
            if (!dup) uniq.push_back(e);
        }
        for (std::size_t k = 0; k < uniq.size(); ++k) {
            const std::int64_t idx = start + static_cast<std::int64_t>(k) * step;
            elems[static_cast<std::size_t>(idx)] = std::move(uniq[k]);
        }
        return RValue::make_real(static_cast<double>(uniq.size()));
    });

    vm.register_builtin("array_shuffle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 1u || !a[0].is_array()) return RValue::make_array(out);
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        out->elements.reserve(static_cast<std::size_t>(count));
        for (std::int64_t k = 0; k < count; ++k) {
            out->elements.push_back(elems[static_cast<std::size_t>(start + k * step)]);
        }
        if (r != nullptr && out->elements.size() > 1u) {
            for (std::size_t i = out->elements.size() - 1u; i > 0u; --i) {
                std::uniform_int_distribution<std::size_t> dist(0u, i);
                std::swap(out->elements[i], out->elements[dist(r->rng())]);
            }
        }
        return RValue::make_array(out);
    });

    vm.register_builtin("array_shuffle_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u || !a[0].is_array()) return RValue::make_undefined();
        auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        for (std::int64_t k = count - 1; k > 0; --k) {
            std::uniform_int_distribution<std::int64_t> dist(0, k);
            const std::int64_t j = dist(r->rng());
            std::swap(elems[static_cast<std::size_t>(start + k * step)],
                      elems[static_cast<std::size_t>(start + j * step)]);
        }
        return RValue::make_undefined();
    });

    vm.register_builtin("array_copy_while", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* out = v.heap().alloc_array(0u, v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        if (n < 2u || !a[0].is_array()) return out_rv;
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx = start + k * step;
            RValue val = elems[static_cast<std::size_t>(idx)];
            RValue cb_args[2] = {val, RValue::make_real(static_cast<double>(idx))};
            if (!invoke_cb(v, a[1], self, cb_args, 2u).as_bool()) break;
            out->elements.push_back(std::move(val));
        }
        return out_rv;
    });

    vm.register_builtin("array_create_ext", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        const std::size_t sz = (n >= 1u && a[0].as_int32() > 0) ? static_cast<std::size_t>(a[0].as_int32()) : 0u;
        RefArray* out = v.heap().alloc_array(sz, v.current_array_owner());
        RValue out_rv = RValue::make_array(out);
        if (n >= 2u) {
            for (std::size_t i = 0; i < sz; ++i) {
                RValue idx_arg = RValue::make_real(static_cast<double>(i));
                out->elements[i] = invoke_cb(v, a[1], self, &idx_arg, 1u);
            }
        }
        return out_rv;
    });

    vm.register_builtin("array_get_2D", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u || !a[0].is_array()) return RValue::make_undefined();
        const std::int32_t i1 = a[1].as_int32(), i2 = a[2].as_int32();
        if (i1 < 0 || static_cast<std::size_t>(i1) >= a[0].v.arr->elements.size()) return RValue::make_undefined();
        const RValue& row = a[0].v.arr->elements[static_cast<std::size_t>(i1)];
        if (!row.is_array() || i2 < 0 || static_cast<std::size_t>(i2) >= row.v.arr->elements.size()) return RValue::make_undefined();
        return row.v.arr->elements[static_cast<std::size_t>(i2)];
    });
    vm.register_builtin("array_set_2D", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u || !a[0].is_array()) return RValue::make_undefined();
        const std::int32_t i1 = a[1].as_int32(), i2 = a[2].as_int32();
        if (i1 < 0 || i2 < 0) return RValue::make_undefined();
        if (static_cast<std::size_t>(i1) >= a[0].v.arr->elements.size()) {
            a[0].v.arr->resize(static_cast<std::size_t>(i1) + 1u);
        }
        RValue& row = a[0].v.arr->elements[static_cast<std::size_t>(i1)];
        if (!row.is_array()) {
            row = RValue::make_array(v.heap().alloc_array(static_cast<std::size_t>(i2) + 1u, v.current_array_owner()));
        }
        row.v.arr->set(static_cast<std::size_t>(i2), a[3]);
        return RValue::make_undefined();
    });

    // =========================================================================
    // 4. Time Sources & call_later / call_cancel
    // =========================================================================
    vm.register_builtin("time_source_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        std::vector<RValue> cb_args;
        if (n >= 5u && a[4].is_array()) cb_args = a[4].v.arr->elements;
        const std::int32_t reps = (n >= 6u && !a[5].is_undefined()) ? a[5].as_int32() : 1;
        const std::int32_t expiry = (n >= 7u && !a[6].is_undefined()) ? a[6].as_int32() : kTimeSourceExpireAfter;
        const std::int32_t id = r->time_sources().create(
            a[0].as_int32(), a[1].as_real(), a[2].as_int32(), a[3], std::move(cb_args), reps, expiry, false);
        return RValue::make_real(static_cast<double>(id));
    });
    vm.register_builtin("time_source_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().destroy(a[0].as_int32(), n >= 2u && a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_sources_destroy_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->time_sources().destroy_all();
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_start", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().start(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_stop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().stop(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_pause", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().pause(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_resume", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().resume(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_reset", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().reset(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_reconfigure", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            std::vector<RValue> cb_args;
            if (n >= 5u && a[4].is_array()) cb_args = a[4].v.arr->elements;
            const std::int32_t reps = (n >= 6u && !a[5].is_undefined()) ? a[5].as_int32() : 1;
            const std::int32_t expiry = (n >= 7u && !a[6].is_undefined()) ? a[6].as_int32() : kTimeSourceExpireAfter;
            r->time_sources().reconfigure(a[0].as_int32(), a[1].as_real(), a[2].as_int32(), a[3], std::move(cb_args), reps, expiry);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("time_source_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->time_sources().exists(a[0].as_int32()));
    });
    vm.register_builtin("time_source_get_state", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_state(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_period", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->time_sources().get_period(a[0].as_int32()) : -1.0);
    });
    vm.register_builtin("time_source_get_units", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_units(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_time_remaining", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->time_sources().get_time_remaining(a[0].as_int32()) : -1.0);
    });
    vm.register_builtin("time_source_get_reps_completed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_reps_completed(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_reps_remaining", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_reps_remaining(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_parent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->time_sources().get_parent(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("time_source_get_children", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto children = (r && n >= 1u) ? r->time_sources().get_children(a[0].as_int32()) : std::vector<std::int32_t>{};
        RefArray* arr = v.heap().alloc_array(children.size(), v.current_array_owner());
        for (std::size_t i = 0; i < children.size(); ++i) arr->elements[i] = RValue::make_real(static_cast<double>(children[i]));
        return RValue::make_array(arr);
    });
    vm.register_builtin("time_bpm_to_seconds", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const double bpm = (n >= 1u) ? a[0].as_real() : 0.0;
        return RValue::make_real((bpm > 0.0) ? (60.0 / bpm) : 0.0);
    });
    vm.register_builtin("time_seconds_to_bpm", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const double sec = (n >= 1u) ? a[0].as_real() : 0.0;
        return RValue::make_real((sec > 0.0) ? (60.0 / sec) : 0.0);
    });
    vm.register_builtin("call_later", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const bool loop = (n >= 4u) && a[3].as_bool();
        const std::int32_t id = r->time_sources().create(
            kTimeSourceGame, a[0].as_real(), a[1].as_int32(), a[2], {}, loop ? -1 : 1, kTimeSourceExpireAfter, true);
        r->time_sources().start(id);
        return RValue::make_real(static_cast<double>(id));
    });
    vm.register_builtin("call_cancel", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->time_sources().destroy(a[0].as_int32(), false);
        return RValue::make_undefined();
    });

    // =========================================================================
    // 5. Asset Tags & asset_get_ids
    // =========================================================================
    vm.register_builtin("asset_get_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        std::int32_t gtype = -1, id = -1;
        if (r && resolve_tag_asset_arg(v, *r, a, n, 1u, gtype, id)) {
            const auto tags = r->tags().get_tags(gtype, id);
            arr->elements.reserve(tags.size());
            for (const std::string& t : tags) arr->elements.push_back(RValue::make_string(t));
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("asset_add_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().add_tags(gtype, id, extract_tag_list(a[1])));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_remove_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().remove_tags(gtype, id, extract_tag_list(a[1])));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_clear_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && resolve_tag_asset_arg(v, *r, a, n, 1u, gtype, id)) {
            return RValue::make_bool(r->tags().clear_tags(gtype, id));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_has_tags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().has_tags(gtype, id, extract_tag_list(a[1]), true));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("asset_has_any_tag", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        std::int32_t gtype = -1, id = -1;
        if (r && n >= 2u && resolve_tag_asset_arg(v, *r, a, n, 2u, gtype, id)) {
            return RValue::make_bool(r->tags().has_tags(gtype, id, extract_tag_list(a[1]), false));
        }
        return RValue::make_bool(false);
    });
    vm.register_builtin("tag_get_assets", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (r && n >= 1u) {
            const auto names = r->tags().tag_get_assets(v.game_data(), r->assets(), extract_tag_list(a[0]));
            arr->elements.reserve(names.size());
            for (const std::string& nm : names) arr->elements.push_back(RValue::make_string(nm));
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("tag_get_asset_ids", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (r && n >= 2u) {
            const std::int32_t gtype = a[1].as_int32();
            const auto ids = r->tags().tag_get_asset_ids(extract_tag_list(a[0]), gtype);
            arr->elements.reserve(ids.size());
            for (std::int32_t id : ids) arr->elements.push_back(RValue::make_real(static_cast<double>(id)));
        }
        return RValue::make_array(arr);
    });
    vm.register_builtin("asset_get_ids", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (!r || n < 1u) return RValue::make_array(arr);
        const GameData& d = v.game_data();
        const std::int32_t gtype = a[0].as_int32();
        auto push_range = [&](std::size_t count, AssetRefType rtype, bool as_ref) {
            arr->elements.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                arr->elements.push_back(as_ref
                    ? RValue::make_ref(rtype, static_cast<std::int32_t>(i))
                    : RValue::make_real(static_cast<double>(i)));
            }
        };
        const bool refs = d.profile.is_gms2;
        switch (gtype) {
            case kAssetObject:   push_range(d.objects.size(), AssetRefType::Object, refs); break;
            case kAssetSprite:   push_range(d.sprites.size(), AssetRefType::Sprite, refs); break;
            case kAssetSound:    push_range(d.sounds.size(), AssetRefType::Sound, refs); break;
            case kAssetRoom:     push_range(d.rooms.size(), AssetRefType::Room, refs); break;
            case kAssetPath:     push_range(d.paths.size(), AssetRefType::Path, refs); break;
            case kAssetScript:   push_range(d.scripts.size(), AssetRefType::Script, refs); break;
            case kAssetFont:
                for (std::size_t i = 0; i < d.fonts.size(); ++i) {
                    if (!d.fonts[i].name.empty()) {
                        arr->elements.push_back(refs
                            ? RValue::make_ref(AssetRefType::Font, static_cast<std::int32_t>(i))
                            : RValue::make_real(static_cast<double>(i)));
                    }
                }
                break;
            case kAssetTimeline: push_range(d.timelines.size(), AssetRefType::Timeline, refs); break;
            case kAssetShader:
                for (std::size_t i = 0; i < d.shaders.size(); ++i) {
                    if (!d.shaders[i].name.empty()) {
                        arr->elements.push_back(refs
                            ? RValue::make_ref(AssetRefType::Shader, static_cast<std::int32_t>(i))
                            : RValue::make_real(static_cast<double>(i)));
                    }
                }
                break;
            case kAssetTiles:    push_range(d.backgrounds.size(), AssetRefType::Tileset, refs); break;
            default: break;
        }
        return RValue::make_array(arr);
    });

    // =========================================================================
    // 6. Complete Buffers, SHA-1, Game Save/Load Buffer & DS Map Extensions
    // =========================================================================
    vm.register_builtin("buffer_compress", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->files().buffer_compress(a[0].as_int32(), a[1].as_int64(), a[2].as_int64())) : -1.0);
    });
    vm.register_builtin("buffer_decompress", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_decompress(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("buffer_sha1", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 3u) ? r->files().buffer_sha1(a[0].as_int32(), a[1].as_int64(), a[2].as_int64()) : std::string());
    });
    vm.register_builtin("buffer_crc32", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->files().buffer_crc32(a[0].as_int32(), a[1].as_int64(), a[2].as_int64())) : 0.0);
    });
    vm.register_builtin("sha1_string_utf8", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::sha1_string_utf8(a[0].to_gml_string()) : std::string());
    });
    vm.register_builtin("sha1_string_unicode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::sha1_string_unicode(a[0].to_gml_string()) : std::string());
    });
    vm.register_builtin("sha1_file", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 1u) ? r->files().sha1_file(a[0].to_gml_string()) : std::string());
    });
    vm.register_builtin("buffer_get_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_type(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("buffer_get_alignment", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_alignment(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_get_used_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_used_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_set_used_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().buffer_set_used_size(a[0].as_int32(), a[1].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_get_address", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_ptr((r && n >= 1u) ? r->files().buffer_get_address(a[0].as_int32()) : nullptr);
    });
    vm.register_builtin("buffer_sizeof", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(FileIniManager::buffer_sizeof(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_save_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            (void)r->files().buffer_save_ext(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_load_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            (void)r->files().buffer_load_ext(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_load_partial", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 5u && r->files().buffer_load_partial(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64(), a[4].as_int64())) {
            return RValue::make_real(0.0);
        }
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("buffer_base64_decode_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            (void)r->files().buffer_base64_decode_ext(a[0].as_int32(), a[1].as_string_view(), a[2].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_get_surface", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 3u) return RValue::make_undefined();
        const std::int32_t surf_id = a[1].as_int32();
        const int w = r->renderer()->surface_get_width(surf_id);
        const int h = r->renderer()->surface_get_height(surf_id);
        std::vector<std::uint8_t> rgba;
        if (w > 0 && h > 0 && r->renderer()->read_surface_rgba(surf_id, 0, 0, w, h, rgba) && !rgba.empty()) {
            const std::size_t offset = static_cast<std::size_t>(std::max<std::int64_t>(0, a[2].as_int64()));
            (void)r->files().buffer_write_raw_bytes(a[0].as_int32(), offset, rgba.data(), rgba.size());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_set_surface", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 3u) return RValue::make_undefined();
        const std::int32_t surf_id = a[1].as_int32();
        const int w = r->renderer()->surface_get_width(surf_id);
        const int h = r->renderer()->surface_get_height(surf_id);
        const auto* bytes = r->files().buffer_raw_bytes(a[0].as_int32());
        const std::size_t offset = static_cast<std::size_t>(std::max<std::int64_t>(0, a[2].as_int64()));
        if (w > 0 && h > 0 && bytes != nullptr && offset < bytes->size()) {
            const std::size_t need = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
            const std::size_t avail = bytes->size() - offset;
            if (avail >= need) {
                (void)r->renderer()->write_surface_rgba(surf_id, 0, 0, w, h, bytes->data() + offset);
            } else {
                std::vector<std::uint8_t> padded(need, 0u);
                std::memcpy(padded.data(), bytes->data() + offset, avail);
                (void)r->renderer()->write_surface_rgba(surf_id, 0, 0, w, h, padded.data());
            }
        }
        return RValue::make_undefined();
    });

    // Vertex Buffer -> Regular Buffer interop
    vm.register_builtin("buffer_create_from_vertex_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const VertexBuffer* vb = r->vertex_buffers().get_buffer(a[0].as_int32());
        if (!vb) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->files().buffer_create_from_bytes(vb->bytes.data(), vb->bytes.size(), a[1].as_int32(),
                static_cast<std::size_t>(std::max(1, a[2].as_int32())))));
    });
    vm.register_builtin("buffer_create_from_vertex_buffer_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        const VertexBuffer* vb = r->vertex_buffers().get_buffer(a[0].as_int32());
        const VertexFormat* fmt = vb ? r->vertex_buffers().get_format(vb->format_id) : nullptr;
        if (!vb || !fmt || fmt->stride == 0u) return RValue::make_real(-1.0);
        const std::size_t start_b = static_cast<std::size_t>(std::max(0, a[3].as_int32())) * fmt->stride;
        const std::size_t req_b = static_cast<std::size_t>(std::max(0, a[4].as_int32())) * fmt->stride;
        const std::size_t avail = (start_b < vb->bytes.size()) ? std::min(req_b, vb->bytes.size() - start_b) : 0u;
        return RValue::make_real(static_cast<double>(
            r->files().buffer_create_from_bytes(avail > 0u ? (vb->bytes.data() + start_b) : nullptr, avail,
                a[1].as_int32(), static_cast<std::size_t>(std::max(1, a[2].as_int32())))));
    });
    vm.register_builtin("buffer_copy_from_vertex_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_undefined();
        const VertexBuffer* vb = r->vertex_buffers().get_buffer(a[0].as_int32());
        const VertexFormat* fmt = vb ? r->vertex_buffers().get_format(vb->format_id) : nullptr;
        if (!vb || !fmt || fmt->stride == 0u) return RValue::make_undefined();
        const std::size_t start_b = static_cast<std::size_t>(std::max(0, a[1].as_int32())) * fmt->stride;
        const std::size_t req_b = static_cast<std::size_t>(std::max(0, a[2].as_int32())) * fmt->stride;
        const std::size_t avail = (start_b < vb->bytes.size()) ? std::min(req_b, vb->bytes.size() - start_b) : 0u;
        if (avail > 0u) {
            const std::size_t dst_off = static_cast<std::size_t>(std::max<std::int64_t>(0, a[4].as_int64()));
            (void)r->files().buffer_write_raw_bytes(a[3].as_int32(), dst_off, vb->bytes.data() + start_b, avail);
        }
        return RValue::make_undefined();
    });

    // Async buffer save/load (queues EvOther Async Save/Load subtype 72)
    vm.register_builtin("buffer_async_group_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().buffer_async_group_begin(a[0].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_async_group_option", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().buffer_async_group_option(a[0].to_gml_string(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_async_group_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        bool ok = false;
        const std::int32_t async_id = r->files().buffer_async_group_end(ok);
        r->queue_async_event(72, {
            {"id", RValue::make_real(static_cast<double>(async_id))},
            {"status", RValue::make_bool(ok)},
        });
        return RValue::make_real(static_cast<double>(async_id));
    });
    vm.register_builtin("buffer_save_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        bool ok = false;
        const std::int32_t async_id = r->files().buffer_save_async(
            a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64(), ok);
        r->queue_async_event(72, {
            {"id", RValue::make_real(static_cast<double>(async_id))},
            {"status", RValue::make_bool(ok)},
        });
        return RValue::make_real(static_cast<double>(async_id));
    });
    vm.register_builtin("buffer_load_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        bool ok = false;
        const std::int32_t async_id = r->files().buffer_load_async(
            a[0].as_int32(), a[1].to_gml_string(), a[2].as_int64(), a[3].as_int64(), ok);
        r->queue_async_event(72, {
            {"id", RValue::make_real(static_cast<double>(async_id))},
            {"status", RValue::make_bool(ok)},
        });
        return RValue::make_real(static_cast<double>(async_id));
    });

    // Game save/load buffer
    vm.register_builtin("game_save_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 1u) {
            const std::vector<std::uint8_t> bytes = r->capture_save_bytes();
            const std::int32_t bid = a[0].as_int32();
            const std::size_t pos = static_cast<std::size_t>(std::max<std::int64_t>(0, r->files().buffer_tell(bid)));
            (void)r->files().buffer_write_raw_bytes(bid, pos, bytes.data(), bytes.size());
            (void)r->files().buffer_seek(bid, 0, static_cast<std::int64_t>(pos + bytes.size()));
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("game_load_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 1u) {
            const std::int32_t bid = a[0].as_int32();
            const auto* bytes = r->files().buffer_raw_bytes(bid);
            const std::size_t pos = static_cast<std::size_t>(std::max<std::int64_t>(0, r->files().buffer_tell(bid)));
            if (bytes != nullptr && pos < bytes->size()) {
                (void)r->queue_game_load_bytes(
                    std::vector<std::uint8_t>(bytes->begin() + static_cast<std::ptrdiff_t>(pos), bytes->end()));
            }
        }
        return RValue::make_undefined();
    });

    // Modern DS Map helpers
    vm.register_builtin("ds_map_keys_to_array", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = (n >= 2u && a[1].is_array()) ? a[1].v.arr : v.heap().alloc_array(0u, v.current_array_owner());
        RValue ret = (n >= 2u && a[1].is_array()) ? a[1] : RValue::make_array(arr);
        if (!r || n < 1u || !r->ds().exists(a[0].as_int32(), DsType::Map)) return ret;
        const std::int32_t mid = a[0].as_int32();
        RValue k = r->ds().map_find_first(mid);
        while (!k.is_undefined()) {
            arr->elements.push_back(k);
            k = r->ds().map_find_next(mid, k);
        }
        return ret;
    });
    vm.register_builtin("ds_map_values_to_array", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        RefArray* arr = (n >= 2u && a[1].is_array()) ? a[1].v.arr : v.heap().alloc_array(0u, v.current_array_owner());
        RValue ret = (n >= 2u && a[1].is_array()) ? a[1] : RValue::make_array(arr);
        if (!r || n < 1u || !r->ds().exists(a[0].as_int32(), DsType::Map)) return ret;
        const std::int32_t mid = a[0].as_int32();
        RValue k = r->ds().map_find_first(mid);
        while (!k.is_undefined()) {
            arr->elements.push_back(r->ds().map_find_value(mid, k));
            k = r->ds().map_find_next(mid, k);
        }
        return ret;
    });
    vm.register_builtin("ds_map_secure_save_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        std::string encoded = r->ds().encode_secure_map(a[0].as_int32());
        if (encoded.empty()) return RValue::make_real(-1.0);
        return RValue::make_real(r->files().buffer_write(a[1].as_int32(), 13, RValue::make_string(std::move(encoded))));
    });
    vm.register_builtin("ds_map_secure_load_buffer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        const auto id = a[0].as_int32();
        const auto* bytes = r->files().buffer_raw_bytes(id);
        const auto pos = static_cast<std::size_t>(r->files().buffer_tell(id));
        if (!bytes || pos >= bytes->size()) return RValue::make_real(-1.0);
        const std::string_view file(reinterpret_cast<const char*>(bytes->data() + pos), bytes->size() - pos);
        std::size_t consumed = 0;
        const auto map = r->ds().decode_secure_map(file, &consumed);
        (void)r->files().buffer_seek(id, 0, static_cast<std::int64_t>(pos + consumed));
        return RValue::make_real(map);
    });

    // =========================================================================
    // 7. Audio Groups, Audio Buffers, Sync Groups & 3D Audio Getters
    // =========================================================================
    vm.register_builtin("audio_group_load", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_bool(false);
        const std::int32_t gid = a[0].as_int32();
        const bool ok = r->audio().audio_group_load(gid);
        if (ok) {
            r->queue_async_event(72, {
                {"type", RValue::make_string("audiogroup_load")},
                {"group_id", RValue::make_real(static_cast<double>(gid))},
            });
        }
        return RValue::make_bool(ok);
    });
    vm.register_builtin("audio_group_unload", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().audio_group_unload(a[0].as_int32()));
    });
    vm.register_builtin("audio_group_is_loaded", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().audio_group_is_loaded(a[0].as_int32()));
    });
    vm.register_builtin("audio_group_load_progress", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().audio_group_load_progress(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_group_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->audio().audio_group_name(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("audio_group_set_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->audio().audio_group_set_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_group_get_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().audio_group_get_gain(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_group_stop_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().audio_group_stop_all(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_group_get_assets", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const auto ids = (r && n >= 1u) ? r->audio().audio_group_get_assets(a[0].as_int32()) : std::vector<std::int32_t>{};
        RefArray* arr = v.heap().alloc_array(ids.size(), v.current_array_owner());
        for (std::size_t i = 0; i < ids.size(); ++i) arr->elements[i] = RValue::make_real(static_cast<double>(ids[i]));
        return RValue::make_array(arr);
    });

    vm.register_builtin("audio_create_buffer_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 6u) return RValue::make_real(-1.0);
        const auto* bytes = r->files().buffer_raw_bytes(a[0].as_int32());
        if (!bytes) return RValue::make_real(-1.0);
        const std::size_t off = static_cast<std::size_t>(std::max<std::int64_t>(0, a[3].as_int64()));
        const std::size_t len = static_cast<std::size_t>(std::max<std::int64_t>(0, a[4].as_int64()));
        const std::size_t avail = (off < bytes->size()) ? std::min(len, bytes->size() - off) : 0u;
        const int ch_enum = a[5].as_int32(); // audio_mono=0, audio_stereo=1, audio_3d=2
        const int channels = (ch_enum == 1) ? 2 : 1;
        return RValue::make_real(static_cast<double>(r->audio().create_buffer_sound(
            avail > 0u ? (bytes->data() + off) : nullptr, avail, a[1].as_int32(), a[2].as_int32(), channels)));
    });
    vm.register_builtin("audio_free_buffer_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().free_buffer_sound(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_create_play_queue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const int channels = (a[2].as_int32() == 1) ? 2 : 1;
        return RValue::make_real(static_cast<double>(r->audio().create_play_queue(a[0].as_int32(), a[1].as_int32(), channels)));
    });
    vm.register_builtin("audio_free_play_queue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().free_play_queue(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_queue_sound", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        const auto* bytes = r->files().buffer_raw_bytes(a[1].as_int32());
        if (!bytes) return RValue::make_undefined();
        const std::size_t off = static_cast<std::size_t>(std::max<std::int64_t>(0, a[2].as_int64()));
        const std::size_t len = static_cast<std::size_t>(std::max<std::int64_t>(0, a[3].as_int64()));
        const std::size_t avail = (off < bytes->size()) ? std::min(len, bytes->size() - off) : 0u;
        if (avail > 0u) (void)r->audio().queue_sound(a[0].as_int32(), bytes->data() + off, avail);
        return RValue::make_undefined();
    });

    // Audio sync groups
    vm.register_builtin("audio_create_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->audio().create_sync_group(n >= 1u && a[0].as_bool())) : -1.0);
    });
    vm.register_builtin("audio_destroy_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().destroy_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_play_in_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->audio().play_in_sync_group(a[0].as_int32(), a[1].as_int32())) : -1.0);
    });
    vm.register_builtin("audio_start_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().start_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_stop_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().stop_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_pause_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().pause_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_resume_sync_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().resume_sync_group(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_sync_group_get_track_pos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->audio().sync_group_get_track_pos(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("audio_sync_group_is_playing", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sync_group_is_playing(a[0].as_int32()));
    });
    vm.register_builtin("audio_sync_group_is_paused", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sync_group_is_paused(a[0].as_int32()));
    });
    vm.register_builtin("audio_sync_group_debug", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // 3D Audio getters, listener masks & effects stubs
    vm.register_builtin("audio_emitter_get_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_gain(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_pitch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_pitch(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_emitter_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_x(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_y(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_z", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_z(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_vx", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_vx(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_vy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_vy(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_vz", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_vz(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_emitter_get_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().emitter_get_listener_mask(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_emitter_set_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().emitter_set_listener_mask(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_sound_get_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().sound_get_listener_mask(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_sound_set_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().sound_set_listener_mask(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_get_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->audio().get_default_listener_mask()) : 1.0);
    });
    vm.register_builtin("audio_set_listener_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().set_default_listener_mask(static_cast<std::uint32_t>(a[0].as_int64()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_get_listener_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(1.0);
    });
    vm.register_builtin("audio_get_listener_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        const std::int32_t mid = r->ds().map_create();
        r->ds().map_set(mid, RValue::make_string("name"), RValue::make_string("default"));
        r->ds().map_set(mid, RValue::make_string("mask"), RValue::make_real(1.0));
        r->ds().map_set(mid, RValue::make_string("index"), RValue::make_real(0.0));
        return RValue::make_real(static_cast<double>(mid));
    });
    vm.register_builtin("audio_listener_get_data", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        const AudioListenerState st = r->audio().get_listener_state();
        const std::int32_t mid = r->ds().map_create();
        r->ds().map_set(mid, RValue::make_string("x"), RValue::make_real(st.x));
        r->ds().map_set(mid, RValue::make_string("y"), RValue::make_real(st.y));
        r->ds().map_set(mid, RValue::make_string("z"), RValue::make_real(st.z));
        r->ds().map_set(mid, RValue::make_string("vx"), RValue::make_real(st.vx));
        r->ds().map_set(mid, RValue::make_string("vy"), RValue::make_real(st.vy));
        r->ds().map_set(mid, RValue::make_string("vz"), RValue::make_real(st.vz));
        r->ds().map_set(mid, RValue::make_string("lookat_x"), RValue::make_real(st.look_x));
        r->ds().map_set(mid, RValue::make_string("lookat_y"), RValue::make_real(st.look_y));
        r->ds().map_set(mid, RValue::make_string("lookat_z"), RValue::make_real(st.look_z));
        r->ds().map_set(mid, RValue::make_string("up_x"), RValue::make_real(st.up_x));
        r->ds().map_set(mid, RValue::make_string("up_y"), RValue::make_real(st.up_y));
        r->ds().map_set(mid, RValue::make_string("up_z"), RValue::make_real(st.up_z));
        return RValue::make_real(static_cast<double>(mid));
    });
    vm.register_builtin("audio_sound_is_playable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sound_is_playable(a[0].as_int32()));
    });
    vm.register_builtin("audio_system_is_available", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(true); });
    vm.register_builtin("audio_get_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().sound_get_kind(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("audio_debug", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("audio_effect_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        StructObject* so = v.heap().alloc_struct();
        so->set_var("type", n >= 1u ? a[0] : RValue::make_real(0.0));
        so->set_var("bypass", RValue::make_bool(false));
        if (n >= 2u && a[1].is_object()) {
            for (std::uint32_t vid : a[1].v.obj->var_order_ids()) {
                if (const RValue* fv = a[1].v.obj->find_own_var_id(vid)) so->set_var_id(vid, *fv);
            }
        }
        return RValue::make_object(so);
    });
    vm.register_builtin("audio_bus_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        StructObject* so = v.heap().alloc_struct();
        so->set_var("bypass", RValue::make_bool(false));
        so->set_var("gain", RValue::make_real(1.0));
        so->set_var("effects", RValue::make_array(v.heap().alloc_array(8u, v.current_array_owner())));
        return RValue::make_object(so);
    });
    vm.register_builtin("audio_emitter_bus", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("audio_emitter_get_bus", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // =========================================================================
    // 8. Modern String Functions (GMS 2022+)
    // =========================================================================
    vm.register_builtin("string_split", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 2u) return RValue::make_array(arr);
        const std::string src = a[0].to_gml_string();
        const std::string delim = a[1].to_gml_string();
        const bool remove_empty = (n >= 3u) && a[2].as_bool();
        const std::int32_t max_splits = (n >= 4u && !a[3].is_undefined()) ? a[3].as_int32() : -1;
        if (delim.empty()) {
            if (!src.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(src));
            return RValue::make_array(arr);
        }
        std::size_t pos = 0;
        std::int32_t splits = 0;
        while (true) {
            if (max_splits >= 0 && splits >= max_splits) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            const std::size_t found = src.find(delim, pos);
            if (found == std::string::npos) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            const std::string tok = src.substr(pos, found - pos);
            if (!tok.empty() || !remove_empty) {
                arr->elements.push_back(RValue::make_string(tok));
                ++splits;
            }
            pos = found + delim.size();
        }
        return RValue::make_array(arr);
    });

    vm.register_builtin("string_split_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        RefArray* arr = v.heap().alloc_array(0u, v.current_array_owner());
        if (n < 2u) return RValue::make_array(arr);
        const std::string src = a[0].to_gml_string();
        std::vector<std::string> delims;
        if (a[1].is_array()) {
            for (const RValue& d : a[1].v.arr->elements) {
                std::string ds = d.to_gml_string();
                if (!ds.empty()) delims.push_back(std::move(ds));
            }
        } else {
            std::string ds = a[1].to_gml_string();
            if (!ds.empty()) delims.push_back(std::move(ds));
        }
        const bool remove_empty = (n >= 3u) && a[2].as_bool();
        const std::int32_t max_splits = (n >= 4u && !a[3].is_undefined()) ? a[3].as_int32() : -1;
        if (delims.empty()) {
            if (!src.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(src));
            return RValue::make_array(arr);
        }
        std::size_t pos = 0;
        std::int32_t splits = 0;
        while (true) {
            if (max_splits >= 0 && splits >= max_splits) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            std::size_t best_pos = std::string::npos;
            std::size_t best_len = 0;
            for (const std::string& d : delims) {
                const std::size_t f = src.find(d, pos);
                if (f != std::string::npos && (f < best_pos || (f == best_pos && d.size() > best_len))) {
                    best_pos = f;
                    best_len = d.size();
                }
            }
            if (best_pos == std::string::npos) {
                const std::string rem = src.substr(pos);
                if (!rem.empty() || !remove_empty) arr->elements.push_back(RValue::make_string(rem));
                break;
            }
            const std::string tok = src.substr(pos, best_pos - pos);
            if (!tok.empty() || !remove_empty) {
                arr->elements.push_back(RValue::make_string(tok));
                ++splits;
            }
            pos = best_pos + best_len;
        }
        return RValue::make_array(arr);
    });

    vm.register_builtin("string_join", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string sep = a[0].to_gml_string();
        std::string out;
        for (std::size_t i = 1u; i < n; ++i) {
            if (i > 1u) out += sep;
            out += a[i].to_gml_string();
        }
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_join_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u || !a[1].is_array()) return RValue::make_string("");
        const std::string sep = a[0].to_gml_string();
        const auto& elems = a[1].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 2u, start, count, step);
        std::string out;
        for (std::int64_t k = 0; k < count; ++k) {
            if (k > 0) out += sep;
            out += elems[static_cast<std::size_t>(start + k * step)].to_gml_string();
        }
        return RValue::make_string(std::move(out));
    });

    vm.register_builtin("string_trim", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return string_trim_impl(a, n, true, true);
    });
    vm.register_builtin("string_trim_start", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return string_trim_impl(a, n, true, false);
    });
    vm.register_builtin("string_trim_end", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return string_trim_impl(a, n, false, true);
    });

    vm.register_builtin("string_starts_with", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_bool(false);
        return RValue::make_bool(a[0].to_gml_string().starts_with(a[1].to_gml_string()));
    });
    vm.register_builtin("string_ends_with", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_bool(false);
        return RValue::make_bool(a[0].to_gml_string().ends_with(a[1].to_gml_string()));
    });
    vm.register_builtin("string_concat", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        std::string out;
        for (std::size_t i = 0; i < n; ++i) out += a[i].to_gml_string();
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_concat_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u || !a[0].is_array()) return RValue::make_string("");
        const auto& elems = a[0].v.arr->elements;
        std::int64_t start = 0, count = 0, step = 1;
        resolve_array_slice(elems.size(), a, n, 1u, start, count, step);
        std::string out;
        for (std::int64_t k = 0; k < count; ++k) {
            out += elems[static_cast<std::size_t>(start + k * step)].to_gml_string();
        }
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_foreach", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_undefined();
        const std::string s = a[0].to_gml_string();
        std::vector<std::string> chars;
        std::size_t cur = 0;
        while (cur < s.size()) {
            const std::size_t prev = cur;
            (void)utf8_decode_next(s, cur);
            chars.emplace_back(s.data() + prev, cur - prev);
        }
        if (chars.empty()) return RValue::make_undefined();
        const std::int64_t len = static_cast<std::int64_t>(chars.size());
        std::int64_t pos1 = (n >= 3u && !a[2].is_undefined()) ? a[2].as_int64() : 1;
        if (pos1 < 0) pos1 = len + pos1 + 1;
        if (pos1 < 1) pos1 = 1;
        if (pos1 > len) return RValue::make_undefined();
        std::int64_t req = (n >= 4u && !a[3].is_undefined()) ? a[3].as_int64() : (len - pos1 + 1);
        const std::int64_t step = (req < 0) ? -1 : 1;
        const std::int64_t count = (req < 0) ? std::min(-req, pos1) : std::min(req, len - pos1 + 1);
        for (std::int64_t k = 0; k < count; ++k) {
            const std::int64_t idx1 = pos1 + k * step;
            RValue cb_args[2] = {
                RValue::make_string(chars[static_cast<std::size_t>(idx1 - 1)]),
                RValue::make_real(static_cast<double>(idx1))
            };
            (void)invoke_cb(v, a[1], self, cb_args, 2u);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("string_pos_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        const std::int32_t start1 = std::max(1, a[2].as_int32());
        std::size_t byte_off = 0, cp = 1;
        while (byte_off < str.size() && cp < static_cast<std::size_t>(start1)) {
            (void)utf8_decode_next(str, byte_off);
            ++cp;
        }
        const std::size_t found = str.find(sub, byte_off);
        if (found == std::string::npos) return RValue::make_real(0.0);
        std::size_t cur = 0, pos1 = 1;
        while (cur < found) { (void)utf8_decode_next(str, cur); ++pos1; }
        return RValue::make_real(static_cast<double>(pos1));
    });
    vm.register_builtin("string_last_pos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        const std::size_t found = str.rfind(sub);
        if (found == std::string::npos) return RValue::make_real(0.0);
        std::size_t cur = 0, pos1 = 1;
        while (cur < found) { (void)utf8_decode_next(str, cur); ++pos1; }
        return RValue::make_real(static_cast<double>(pos1));
    });
    vm.register_builtin("string_last_pos_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        const std::int32_t start1 = a[2].as_int32();
        if (start1 <= 0) return RValue::make_real(0.0);
        std::size_t byte_lim = 0, cp = 1;
        while (byte_lim < str.size() && cp < static_cast<std::size_t>(start1)) {
            (void)utf8_decode_next(str, byte_lim);
            ++cp;
        }
        const std::size_t found = str.rfind(sub, byte_lim);
        if (found == std::string::npos) return RValue::make_real(0.0);
        std::size_t cur = 0, pos1 = 1;
        while (cur < found) { (void)utf8_decode_next(str, cur); ++pos1; }
        return RValue::make_real(static_cast<double>(pos1));
    });
    vm.register_builtin("string_ord_at", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(-1.0);
        const std::string str = a[0].to_gml_string();
        const std::int32_t idx1 = a[1].as_int32();
        if (idx1 < 1) return RValue::make_real(-1.0);
        std::size_t cur = 0;
        std::int32_t cp_idx = 1;
        while (cur < str.size()) {
            const std::uint32_t cp = utf8_decode_next(str, cur);
            if (cp_idx == idx1) return RValue::make_real(static_cast<double>(cp));
            ++cp_idx;
        }
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("string_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string fmt = a[0].to_gml_string();
        if (n < 2u || !a[1].is_array()) return RValue::make_string(fmt);
        const auto& vals = a[1].v.arr->elements;
        std::string out;
        out.reserve(fmt.size());
        for (std::size_t i = 0; i < fmt.size(); ++i) {
            if (fmt[i] == '{') {
                if (i + 1u < fmt.size() && fmt[i + 1u] == '{') { out.push_back('{'); ++i; continue; }
                const std::size_t close = fmt.find('}', i + 1u);
                if (close != std::string::npos && close > i + 1u) {
                    bool all_digits = true;
                    std::size_t idx = 0;
                    for (std::size_t j = i + 1u; j < close; ++j) {
                        if (fmt[j] < '0' || fmt[j] > '9') { all_digits = false; break; }
                        idx = idx * 10u + static_cast<std::size_t>(fmt[j] - '0');
                    }
                    if (all_digits) {
                        if (idx < vals.size()) out += vals[idx].to_gml_string();
                        i = close;
                        continue;
                    }
                }
            } else if (fmt[i] == '}' && i + 1u < fmt.size() && fmt[i + 1u] == '}') {
                out.push_back('}'); ++i; continue;
            }
            out.push_back(fmt[i]);
        }
        return RValue::make_string(std::move(out));
    });

    // =========================================================================
    // 9. Collision Lists, Position & Instance Helpers
    // =========================================================================
    vm.register_builtin("collision_point_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(0.0);
        const double px = a[0].as_real(), py = a[1].as_real();
        const bool prec = a[3].as_bool();
        const InstanceObject* ignore = a[4].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[2], ignore, a[5].as_int32(), a[6].as_bool(), px, py,
            [&](const InstanceObject& inst) { return r->collision().point_collides_instance(px, py, inst, prec); });
    });
    vm.register_builtin("collision_rectangle_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[4], ignore, a[7].as_int32(), a[8].as_bool(),
            0.5 * (x1 + x2), 0.5 * (y1 + y2),
            [&](const InstanceObject& inst) { return r->collision().rect_collides_instance(x1, y1, x2, y2, inst, prec); });
    });
    vm.register_builtin("collision_circle_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(0.0);
        const double cx = a[0].as_real(), cy = a[1].as_real(), rad = a[2].as_real();
        const bool prec = a[4].as_bool();
        const InstanceObject* ignore = a[5].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[3], ignore, a[6].as_int32(), a[7].as_bool(), cx, cy,
            [&](const InstanceObject& inst) { return r->collision().circle_collides_instance(cx, cy, rad, inst, prec); });
    });
    vm.register_builtin("collision_ellipse_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[4], ignore, a[7].as_int32(), a[8].as_bool(),
            0.5 * (x1 + x2), 0.5 * (y1 + y2),
            [&](const InstanceObject& inst) { return r->collision().ellipse_collides_instance(x1, y1, x2, y2, inst, prec); });
    });
    vm.register_builtin("collision_line_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        return collect_collision_list(v, *r, a[4], ignore, a[7].as_int32(), a[8].as_bool(), x1, y1,
            [&](const InstanceObject& inst) { return r->collision().line_collides_instance(x1, y1, x2, y2, inst, prec); });
    });
    vm.register_builtin("instance_place_list", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* me = as_inst(self);
        if (!r || !me || n < 5u) return RValue::make_real(0.0);
        const double px = a[0].as_real(), py = a[1].as_real();
        return collect_collision_list(v, *r, a[2], me, a[3].as_int32(), a[4].as_bool(), px, py,
            [&](const InstanceObject& inst) { return r->collision().instances_collide(*me, px, py, inst, inst.x, inst.y, true); });
    });
    vm.register_builtin("instance_position_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(0.0);
        const double px = a[0].as_real(), py = a[1].as_real();
        return collect_collision_list(v, *r, a[2], nullptr, a[3].as_int32(), a[4].as_bool(), px, py,
            [&](const InstanceObject& inst) { return r->collision().point_collides_instance(px, py, inst, true); });
    });
    vm.register_builtin("position_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_undefined();
        const double px = a[0].as_real(), py = a[1].as_real();
        std::vector<InstanceObject*> hits;
        v.for_each_matching_instance(-3, [&](InstanceObject* inst) {
            if (r->collision().point_collides_instance(px, py, *inst, true)) hits.push_back(inst);
            return true;
        });
        for (InstanceObject* h : hits) (void)v.destroy_instance(h, true);
        return RValue::make_undefined();
    });
    vm.register_builtin("position_change", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        const double px = a[0].as_real(), py = a[1].as_real();
        const std::int32_t obj = a[2].as_int32();
        const bool perf = a[3].as_bool();
        std::vector<InstanceObject*> hits;
        v.for_each_matching_instance(-3, [&](InstanceObject* inst) {
            if (r->collision().point_collides_instance(px, py, *inst, true)) hits.push_back(inst);
            return true;
        });
        for (InstanceObject* h : hits) (void)v.change_instance(h, obj, perf);
        return RValue::make_undefined();
    });
    vm.register_builtin("instance_id_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-4.0);
        const std::int32_t target_idx = a[0].as_int32();
        std::int32_t cur = 0;
        for (const auto& inst : v.instances()) {
            if (!inst || !inst->active || inst->destroyed) continue;
            if (cur == target_idx) return RValue::make_real(static_cast<double>(inst->instance_id));
            ++cur;
        }
        return RValue::make_real(-4.0);
    });

    // =========================================================================
    // 10. Game Speed, Math, OS, Environment & Date/Timezone
    // =========================================================================
    vm.register_builtin("game_get_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const double fps = (v.room_speed() > 0.0) ? v.room_speed() : 60.0;
        const std::int32_t type = (n >= 1u) ? a[0].as_int32() : 0; // 0=fps, 1=microseconds
        return RValue::make_real((type == 1) ? (1000000.0 / fps) : fps);
    });
    vm.register_builtin("game_set_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u && a[0].as_real() > 0.0) {
            const double val = a[0].as_real();
            const std::int32_t type = a[1].as_int32();
            v.set_room_speed((type == 1) ? (1000000.0 / val) : val);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("randomise", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const std::uint32_t seed = static_cast<std::uint32_t>(std::random_device{}());
        if (r) r->set_rng_seed(seed);
        return RValue::make_real(static_cast<double>(seed));
    });
    vm.register_builtin("logn", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double base = a[0].as_real(), x = a[1].as_real();
        if (base <= 0.0 || base == 1.0 || x <= 0.0) return RValue::make_real(0.0);
        return RValue::make_real(std::log(x) / std::log(base));
    });
    vm.register_builtin("environment_get_variable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string name = a[0].to_gml_string();
#if defined(_MSC_VER)
        char* buf = nullptr;
        std::size_t len = 0;
        if (_dupenv_s(&buf, &len, name.c_str()) == 0 && buf != nullptr) {
            std::string res(buf);
            std::free(buf);
            return RValue::make_string(std::move(res));
        }
        return RValue::make_string("");
#else
        const char* val = std::getenv(name.c_str());
        return RValue::make_string(val ? val : "");
#endif
    });
    vm.register_builtin("exception_unhandled_handler", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("os_get_config", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("Default");
    });
    vm.register_builtin("os_get_info", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(-1.0);
        const std::int32_t mid = r->ds().map_create();
        r->ds().map_set(mid, RValue::make_string("video_adapter_description"), RValue::make_string("OpenGL 3.3 Core"));
        return RValue::make_real(static_cast<double>(mid));
    });

    // Date & Timezone extensions (override date_current_datetime to honor date_set_timezone)
    vm.register_builtin("date_get_timezone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->timezone_mode()) : 0.0);
    });
    vm.register_builtin("date_set_timezone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->set_timezone_mode(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("date_current_datetime", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const std::tm t = current_tm_for_tz(r ? r->timezone_mode() : 0);
        return RValue::make_real(make_datetime(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec));
    });
    vm.register_builtin("date_get_week", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>((p.day_of_year - 1) / 7));
    });
    vm.register_builtin("date_get_day_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_datetime(a[0].as_real()).day_of_year) : 1.0);
    });
    vm.register_builtin("date_get_hour_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>((p.day_of_year - 1) * 24 + p.hour));
    });
    vm.register_builtin("date_get_minute_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>(((p.day_of_year - 1) * 24 + p.hour) * 60 + p.minute));
    });
    vm.register_builtin("date_get_second_of_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>((((p.day_of_year - 1) * 24 + p.hour) * 60 + p.minute) * 60 + p.second));
    });
    vm.register_builtin("date_is_today", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_bool(false);
        auto* r = rt(v);
        const std::tm now = current_tm_for_tz(r ? r->timezone_mode() : 0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_bool(p.year == now.tm_year + 1900 && p.month == now.tm_mon + 1 && p.day == now.tm_mday);
    });
    vm.register_builtin("date_leap_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && is_leap_year_int(split_datetime(a[0].as_real()).year));
    });
    vm.register_builtin("date_days_in_month", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(0.0);
        const DateParts p = split_datetime(a[0].as_real());
        return RValue::make_real(static_cast<double>(days_in_month_int(p.year, p.month)));
    });
    vm.register_builtin("date_days_in_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(365.0);
        return RValue::make_real(is_leap_year_int(split_datetime(a[0].as_real()).year) ? 366.0 : 365.0);
    });
    vm.register_builtin("date_compare_date", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double d1 = std::floor(a[0].as_real()), d2 = std::floor(a[1].as_real());
        return RValue::make_real((d1 < d2) ? -1.0 : ((d1 > d2) ? 1.0 : 0.0));
    });
    vm.register_builtin("date_compare_time", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double t1 = a[0].as_real() - std::floor(a[0].as_real());
        const double t2 = a[1].as_real() - std::floor(a[1].as_real());
        const double d = t1 - t2;
        return RValue::make_real(std::abs(d) < (0.5 / 86400.0) ? 0.0 : (d < 0.0 ? -1.0 : 1.0));
    });
    vm.register_builtin("date_valid_datetime", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_bool(false);
        const int y = a[0].as_int32(), m = a[1].as_int32(), d = a[2].as_int32();
        const int h = a[3].as_int32(), mi = a[4].as_int32(), s = a[5].as_int32();
        return RValue::make_bool(
            m >= 1 && m <= 12 && d >= 1 && d <= days_in_month_int(y, m) &&
            h >= 0 && h < 24 && mi >= 0 && mi < 60 && s >= 0 && s < 60);
    });
    vm.register_builtin("date_date_of", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::floor(a[0].as_real()) : 0.0);
    });
    vm.register_builtin("date_time_of", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? (a[0].as_real() - std::floor(a[0].as_real())) : 0.0);
    });
    vm.register_builtin("date_inc_second", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() / 86400.0) : 0.0);
    });
    vm.register_builtin("date_inc_minute", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() / 1440.0) : 0.0);
    });
    vm.register_builtin("date_inc_hour", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() / 24.0) : 0.0);
    });
    vm.register_builtin("date_inc_day", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real()) : 0.0);
    });
    vm.register_builtin("date_inc_week", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? (a[0].as_real() + a[1].as_real() * 7.0) : 0.0);
    });
    vm.register_builtin("date_inc_month", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        DateParts p = split_datetime(a[0].as_real());
        int total_m = (p.year * 12 + (p.month - 1)) + a[1].as_int32();
        int ny = total_m / 12;
        int nm = total_m % 12;
        if (nm < 0) { nm += 12; --ny; }
        nm += 1;
        const int nd = std::min(p.day, days_in_month_int(ny, nm));
        return RValue::make_real(make_datetime(ny, nm, nd, p.hour, p.minute, p.second));
    });
    vm.register_builtin("date_inc_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        DateParts p = split_datetime(a[0].as_real());
        const int ny = p.year + a[1].as_int32();
        const int nd = std::min(p.day, days_in_month_int(ny, p.month));
        return RValue::make_real(make_datetime(ny, p.month, nd, p.hour, p.minute, p.second));
    });

    // =========================================================================
    // 11. Display, Window, Gamepad & Safe Offline Network Stubs
    // =========================================================================
    auto fn_gui_max = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r) return RValue::make_undefined();
        const double xs = (n >= 1u && a[0].as_real() > 0.0) ? a[0].as_real() : 1.0;
        const double ys = (n >= 2u && a[1].as_real() > 0.0) ? a[1].as_real() : xs;
        const int ww = (r->window_bridge().get_width) ? r->window_bridge().get_width() : static_cast<int>(v.room_width());
        const int wh = (r->window_bridge().get_height) ? r->window_bridge().get_height() : static_cast<int>(v.room_height());
        r->set_gui_size(static_cast<double>(ww) / xs, static_cast<double>(wh) / ys);
        return RValue::make_undefined();
    };
    vm.register_builtin("display_set_gui_maximize", fn_gui_max);
    vm.register_builtin("display_set_gui_maximise", fn_gui_max);
    vm.register_builtin("display_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(0.0);
        const int wx = r->window_bridge().get_x ? r->window_bridge().get_x() : 0;
        return RValue::make_real(static_cast<double>(wx) + static_cast<double>(r->input().window_mouse_x()));
    });
    vm.register_builtin("display_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        if (!r) return RValue::make_real(0.0);
        const int wy = r->window_bridge().get_y ? r->window_bridge().get_y() : 0;
        return RValue::make_real(static_cast<double>(wy) + static_cast<double>(r->input().window_mouse_y()));
    });
    vm.register_builtin("display_mouse_set", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("application_get_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        const int ww = (r && r->window_bridge().get_width) ? r->window_bridge().get_width() : static_cast<int>(v.room_width());
        const int wh = (r && r->window_bridge().get_height) ? r->window_bridge().get_height() : static_cast<int>(v.room_height());
        RefArray* arr = v.heap().alloc_array(4u, v.current_array_owner());
        arr->elements[0] = RValue::make_real(0.0);
        arr->elements[1] = RValue::make_real(0.0);
        arr->elements[2] = RValue::make_real(static_cast<double>(ww));
        arr->elements[3] = RValue::make_real(static_cast<double>(wh));
        return RValue::make_array(arr);
    });

    vm.register_builtin("window_set_rectangle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            if (r->window_bridge().set_position) r->window_bridge().set_position(a[0].as_int32(), a[1].as_int32());
            if (r->window_bridge().set_size) r->window_bridge().set_size(a[2].as_int32(), a[3].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("window_mouse_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().on_mouse_move(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("window_mouse_get_delta_x", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("window_mouse_get_delta_y", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("window_views_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_x() : 0.0);
    });
    vm.register_builtin("window_views_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_y() : 0.0);
    });
    vm.register_builtin("window_view_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_x() : 0.0);
    });
    vm.register_builtin("window_view_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->input().room_mouse_y() : 0.0);
    });
    vm.register_builtin("window_handle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_ptr(nullptr); });
    auto fn_win_get_col = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); };
    vm.register_builtin("window_get_color", fn_win_get_col);
    vm.register_builtin("window_get_colour", fn_win_get_col);
    vm.register_builtin("window_get_cursor", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("window_set_min_width", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("window_set_min_height", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("window_set_max_width", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("window_set_max_height", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });

    // Gamepad extensions
    vm.register_builtin("gamepad_enumerate", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("gamepad_get_guid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32())) {
            return RValue::make_string("00000000000000000000000000000000");
        }
        return RValue::make_string("none");
    });
    vm.register_builtin("gamepad_hat_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("gamepad_hat_value", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });

    // Safe offline HTTP / Network stubs
    auto ret_neg1 = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(-1.0); };
    auto ret_undef = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };
    auto ret_empty = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); };
    vm.register_builtin("http_request", ret_neg1);
    vm.register_builtin("network_create_socket", ret_neg1);
    vm.register_builtin("network_create_socket_ext", ret_neg1);
    vm.register_builtin("network_create_server", ret_neg1);
    vm.register_builtin("network_create_server_raw", ret_neg1);
    vm.register_builtin("network_connect", ret_neg1);
    vm.register_builtin("network_connect_raw", ret_neg1);
    vm.register_builtin("network_connect_async", ret_neg1);
    vm.register_builtin("network_connect_raw_async", ret_neg1);
    vm.register_builtin("network_destroy", ret_undef);
    vm.register_builtin("network_send_packet", ret_neg1);
    vm.register_builtin("network_send_raw", ret_neg1);
    vm.register_builtin("network_send_udp", ret_neg1);
    vm.register_builtin("network_send_udp_raw", ret_neg1);
    vm.register_builtin("network_send_broadcast", ret_neg1);
    vm.register_builtin("network_set_config", ret_undef);
    vm.register_builtin("network_set_timeout", ret_undef);
    vm.register_builtin("network_resolve", ret_empty);
}

} // namespace gms
