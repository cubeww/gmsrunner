#include "runtime/builtins_phase4.h"

#include "core/log.h"
#include "core/utf8.h"
#include "runtime/game_runtime.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

inline InstanceObject* as_inst(YYObjectBase* obj) noexcept {
    return (obj != nullptr && obj->object_kind() == ObjectKind::Instance)
        ? static_cast<InstanceObject*>(obj) : nullptr;
}

// ---------------------------------------------------------------------------
// Civil Calendar <-> GameMaker OLE Automation TDateTime (days since 1899-12-30)
// ---------------------------------------------------------------------------

constexpr std::int64_t kGmEpochOffsetDays = 25569; // 1970-01-01 minus 1899-12-30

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

inline double make_gm_datetime(int year, int month, int day, int hour, int minute, int second) noexcept {
    const unsigned m = static_cast<unsigned>(std::clamp(month, 1, 12));
    const unsigned d = static_cast<unsigned>(std::clamp(day, 1, 31));
    const std::int64_t gm_days = days_from_civil(year, m, d) + kGmEpochOffsetDays;
    const double frac = (hour * 3600.0 + minute * 60.0 + second) / 86400.0;
    return static_cast<double>(gm_days) + frac;
}

struct GmDateParts {
    int year = 1899;
    int month = 12;
    int day = 30;
    int weekday = 6; // 0=Sunday..6=Saturday
    int hour = 0;
    int minute = 0;
    int second = 0;
};

inline GmDateParts split_gm_datetime(double dt) noexcept {
    const std::int64_t total_sec = static_cast<std::int64_t>(std::llround(dt * 86400.0));
    std::int64_t gm_days = total_sec / 86400;
    std::int64_t sec_of_day = total_sec % 86400;
    if (sec_of_day < 0) {
        sec_of_day += 86400;
        --gm_days;
    }
    const std::int64_t unix_days = gm_days - kGmEpochOffsetDays;
    GmDateParts p{};
    civil_from_days(unix_days, p.year, p.month, p.day);
    p.weekday = static_cast<int>(((unix_days + 4) % 7 + 7) % 7);
    p.hour = static_cast<int>(sec_of_day / 3600);
    p.minute = static_cast<int>((sec_of_day % 3600) / 60);
    p.second = static_cast<int>(sec_of_day % 60);
    return p;
}

inline std::tm current_local_tm_sys() noexcept {
    const std::time_t now = std::time(nullptr);
    std::tm tm_val{};
#if defined(_WIN32)
    localtime_s(&tm_val, &now);
#else
    localtime_r(&now, &tm_val);
#endif
    return tm_val;
}

inline RValue phy_stub_get(YYObjectBase* target, std::string_view name, const RValue& def) {
    if (target != nullptr) {
        if (const RValue* v = target->find_own_var(name)) {
            return *v;
        }
    }
    return def;
}

inline bool phy_stub_set(YYObjectBase* target, std::string_view name, const RValue& val) {
    if (target != nullptr) {
        target->set_var(name, val);
    }
    return true;
}

inline std::string utf8_slice_cp(std::string_view s, std::size_t start_cp, std::size_t count_cp) {
    std::string out;
    std::size_t cur = 0, idx = 0;
    while (cur < s.size() && idx < start_cp) {
        (void)utf8_decode_next(s, cur);
        ++idx;
    }
    const std::size_t byte_start = cur;
    std::size_t taken = 0;
    while (cur < s.size() && taken < count_cp) {
        (void)utf8_decode_next(s, cur);
        ++taken;
    }
    out.assign(s.data() + byte_start, cur - byte_start);
    return out;
}

inline std::int32_t resolve_room_next(const GameData& data, std::int32_t room_id) noexcept {
    const auto& order = data.gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 0; i + 1u < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == room_id) {
                return static_cast<std::int32_t>(order[i + 1u]);
            }
        }
        return -1;
    }
    if (room_id >= 0 && static_cast<std::size_t>(room_id + 1) < data.rooms.size()) {
        return room_id + 1;
    }
    return -1;
}

inline std::int32_t resolve_room_previous(const GameData& data, std::int32_t room_id) noexcept {
    const auto& order = data.gen8.room_order;
    if (!order.empty()) {
        for (std::size_t i = 1u; i < order.size(); ++i) {
            if (static_cast<std::int32_t>(order[i]) == room_id) {
                return static_cast<std::int32_t>(order[i - 1u]);
            }
        }
        return -1;
    }
    return (room_id > 0 && static_cast<std::size_t>(room_id) < data.rooms.size()) ? (room_id - 1) : -1;
}

template<auto Read>
RValue bi_ds_read(Vm& v, YYObjectBase*, YYObjectBase*, const RValue* args, std::size_t argc) {
    auto* r = rt(v);
    const bool ok = r && argc >= 2 && (r->ds().*Read)(args[0].as_int32(), args[1].as_string_view(),
                                                      argc >= 3 && args[2].as_bool());
    if (r && r->game_data().profile.wad_version == 16 && !r->game_data().profile.is_gms2) {
        return RValue::make_real(0); // WAD 16 wrappers discard the reader's success flag.
    }
    return RValue::make_bool(ok);
}

} // namespace

void register_phase4_builtins(GameRuntime& runtime) {
    register_phase4_gfx_builtins(runtime);
    register_phase4_sys_builtins(runtime);
}

void register_phase4_sys_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // 0. Additional Built-in Variables
    // =========================================================================
    vm.register_builtin_var(
        "debug_mode",
        [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_bool(false); return true; },
        nullptr);
    vm.register_builtin_var(
        "view_camera",
        [](Vm&, YYObjectBase*, std::int32_t, RValue& out) { out = RValue::make_real(0.0); return true; },
        [](Vm&, YYObjectBase*, std::int32_t, const RValue&) { return true; });

    // Safe Box2D built-in variable stubs (full physics deferred to Phase 5)
    vm.register_builtin_var(
        "phy_position_x",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* i = as_inst(t); out = RValue::make_real(i ? i->x : 0.0); return true;
        },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
            if (auto* i = as_inst(t)) { i->x = val.as_real(); i->mark_bbox_dirty(); } return true;
        }, true);
    vm.register_builtin_var(
        "phy_position_y",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* i = as_inst(t); out = RValue::make_real(i ? i->y : 0.0); return true;
        },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
            if (auto* i = as_inst(t)) { i->y = val.as_real(); i->mark_bbox_dirty(); } return true;
        }, true);
    vm.register_builtin_var(
        "phy_rotation",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* i = as_inst(t); out = RValue::make_real(i ? -i->image_angle : 0.0); return true;
        },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) {
            if (auto* i = as_inst(t)) { i->image_angle = -val.as_real(); i->mark_bbox_dirty(); } return true;
        }, true);
    vm.register_builtin_var(
        "phy_active",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_active", RValue::make_bool(false)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_active", val); }, true);
    vm.register_builtin_var(
        "phy_fixed_rotation",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_fixed_rotation", RValue::make_bool(false)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_fixed_rotation", val); }, true);
    vm.register_builtin_var(
        "phy_speed_x",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_speed_x", RValue::make_real(0.0)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_speed_x", val); }, true);
    vm.register_builtin_var(
        "phy_speed_y",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_speed_y", RValue::make_real(0.0)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_speed_y", val); }, true);
    vm.register_builtin_var(
        "phy_linear_damping",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_linear_damping", RValue::make_real(0.0)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_linear_damping", val); }, true);
    vm.register_builtin_var(
        "phy_angular_damping",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_angular_damping", RValue::make_real(0.0)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_angular_damping", val); }, true);
    vm.register_builtin_var(
        "phy_linear_velocity_x",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_lvx", RValue::make_real(0.0)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_lvx", val); }, true);
    vm.register_builtin_var(
        "phy_linear_velocity_y",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_lvy", RValue::make_real(0.0)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_lvy", val); }, true);
    vm.register_builtin_var(
        "phy_angular_velocity",
        [](Vm&, YYObjectBase* t, std::int32_t, RValue& out) { out = phy_stub_get(t, "__phy_av", RValue::make_real(0.0)); return true; },
        [](Vm&, YYObjectBase* t, std::int32_t, const RValue& val) { return phy_stub_set(t, "__phy_av", val); }, true);

    // =========================================================================
    // 1. Paths (path_*)
    // =========================================================================
    vm.register_builtin("path_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->paths().exists(a[0].as_int32()));
    });
    vm.register_builtin("path_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_string(p ? p->name : "<undefined>");
    });
    vm.register_builtin("path_get_length", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? p->length : 0.0);
    });
    vm.register_builtin("path_get_time", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? p->length : 0.0);
    });
    vm.register_builtin("path_get_kind", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? static_cast<double>(p->kind) : 0.0);
    });
    vm.register_builtin("path_get_closed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_bool(p != nullptr && p->closed);
    });
    vm.register_builtin("path_get_precision", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? static_cast<double>(p->precision) : 4.0);
    });
    vm.register_builtin("path_get_number", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 1u) ? r->paths().find(a[0].as_int32()) : nullptr;
        return RValue::make_real(p ? static_cast<double>(p->points.size()) : 0.0);
    });
    vm.register_builtin("path_get_point_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        const std::int32_t idx = (n >= 2u) ? a[1].as_int32() : -1;
        if (p && idx >= 0 && static_cast<std::size_t>(idx) < p->points.size()) {
            return RValue::make_real(p->points[static_cast<std::size_t>(idx)].x);
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("path_get_point_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        const std::int32_t idx = (n >= 2u) ? a[1].as_int32() : -1;
        if (p && idx >= 0 && static_cast<std::size_t>(idx) < p->points.size()) {
            return RValue::make_real(p->points[static_cast<std::size_t>(idx)].y);
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("path_get_point_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        const std::int32_t idx = (n >= 2u) ? a[1].as_int32() : -1;
        if (p && idx >= 0 && static_cast<std::size_t>(idx) < p->points.size()) {
            return RValue::make_real(p->points[static_cast<std::size_t>(idx)].speed);
        }
        return RValue::make_real(100.0);
    });
    vm.register_builtin("path_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        double x = 0.0, y = 0.0, spd = 100.0;
        if (p) p->sample(a[1].as_real(), x, y, spd);
        return RValue::make_real(x);
    });
    vm.register_builtin("path_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        double x = 0.0, y = 0.0, spd = 100.0;
        if (p) p->sample(a[1].as_real(), x, y, spd);
        return RValue::make_real(y);
    });
    vm.register_builtin("path_get_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        const RuntimePath* p = (r && n >= 2u) ? r->paths().find(a[0].as_int32()) : nullptr;
        double x = 0.0, y = 0.0, spd = 100.0;
        if (p) p->sample(a[1].as_real(), x, y, spd);
        return RValue::make_real(spd);
    });
    vm.register_builtin("path_set_kind", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().set_kind(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_set_closed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().set_closed(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_set_precision", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().set_precision(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->paths().add()) : -1.0);
    });
    vm.register_builtin("path_assign", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().assign(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_duplicate", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->paths().duplicate(a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("path_append", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().append(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().remove(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_add_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->paths().add_point(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_insert_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->paths().insert_point(a[0].as_int32(), a[1].as_int32(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_change_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->paths().change_point(a[0].as_int32(), a[1].as_int32(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_delete_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().delete_point(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_clear_points", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().clear_points(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_reverse", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().reverse(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_mirror", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().mirror(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_flip", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->paths().flip(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_rotate", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->paths().rotate(a[0].as_int32(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_rescale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->paths().rescale(a[0].as_int32(), a[1].as_real(), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_shift", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->paths().shift(a[0].as_int32(), a[1].as_real(), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("path_start", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) {
            if (auto* inst = as_inst(self)) {
                r->paths().start_instance_path(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_int32(), a[3].as_bool());
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("path_end", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) {
            if (auto* inst = as_inst(self)) {
                r->paths().end_instance_path(*inst);
            }
        }
        return RValue::make_undefined();
    });

    // =========================================================================
    // 2. Timelines (timeline_*)
    // =========================================================================
    vm.register_builtin("timeline_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->timelines().exists(a[0].as_int32()));
    });
    vm.register_builtin("timeline_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 1u) ? r->timelines().get_name(a[0].as_int32()) : std::string("<undefined>"));
    });
    vm.register_builtin("timeline_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->timelines().add()) : -1.0);
    });
    vm.register_builtin("timeline_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->timelines().remove(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_moment_add_script", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->timelines().moment_add_script(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_moment_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->timelines().moment_clear(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->timelines().clear_moments(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("timeline_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->timelines().size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("timeline_max_moment", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->timelines().max_moment(a[0].as_int32())) : 0.0);
    });

    // =========================================================================
    // 3. Precise Collisions, Geometry Helpers & Motion Planning (mp_*)
    // =========================================================================
    vm.register_builtin("collision_point", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-4.0);
        const bool prec = a[3].as_bool();
        const InstanceObject* ignore = a[4].as_bool() ? as_inst(self) : nullptr;
        InstanceObject* hit = r->collision().instance_at_point(a[0].as_real(), a[1].as_real(), a[2].as_int32(), ignore, prec);
        return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
    });
    vm.register_builtin("collision_rectangle", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-4.0);
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        InstanceObject* hit = r->collision().collision_rect(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_int32(), prec, ignore);
        return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
    });
    vm.register_builtin("collision_circle", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 6u) return RValue::make_real(-4.0);
        const bool prec = a[4].as_bool();
        const InstanceObject* ignore = a[5].as_bool() ? as_inst(self) : nullptr;
        InstanceObject* hit = r->collision().collision_circle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_int32(), prec, ignore);
        return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
    });
    vm.register_builtin("collision_ellipse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-4.0);
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        InstanceObject* hit = r->collision().collision_ellipse(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_int32(), prec, ignore);
        return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
    });
    vm.register_builtin("collision_line", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-4.0);
        const bool prec = a[5].as_bool();
        const InstanceObject* ignore = a[6].as_bool() ? as_inst(self) : nullptr;
        InstanceObject* hit = r->collision().collision_line(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_int32(), prec, ignore);
        return RValue::make_real(hit ? static_cast<double>(hit->instance_id) : -4.0);
    });

    vm.register_builtin("point_in_rectangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 6u && CollisionEngine::point_in_rectangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_real()));
    });
    vm.register_builtin("point_in_circle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 5u && CollisionEngine::point_in_circle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real()));
    });
    vm.register_builtin("point_in_triangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 8u && CollisionEngine::point_in_triangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real(), a[7].as_real()));
    });
    vm.register_builtin("rectangle_in_rectangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 8u ? static_cast<double>(CollisionEngine::rectangle_in_rectangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real(), a[7].as_real())) : 0.0);
    });
    vm.register_builtin("rectangle_in_circle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 7u ? static_cast<double>(CollisionEngine::rectangle_in_circle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real())) : 0.0);
    });
    vm.register_builtin("rectangle_in_triangle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 10u ? static_cast<double>(CollisionEngine::rectangle_in_triangle(
            a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_real(),
            a[4].as_real(), a[5].as_real(), a[6].as_real(), a[7].as_real(), a[8].as_real(), a[9].as_real())) : 0.0);
    });

    vm.register_builtin("move_bounce_solid", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r) if (auto* inst = as_inst(self))
            r->collision().move_bounce(*inst, true, n >= 1u && a[0].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("move_bounce_all", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r) if (auto* inst = as_inst(self))
            r->collision().move_bounce(*inst, false, n >= 1u && a[0].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("move_outside_all", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self))
            r->collision().move_outside(*inst, a[0].as_real(), a[1].as_real(), false);
        return RValue::make_undefined();
    });
    vm.register_builtin("move_snap", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u)
            CollisionEngine::move_snap(*inst, a[0].as_real(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("place_snapped", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* inst = as_inst(self);
        return RValue::make_bool(inst && n >= 2u && CollisionEngine::place_snapped(*inst, a[0].as_real(), a[1].as_real()));
    });
    vm.register_builtin("move_wrap", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 3u)
            CollisionEngine::move_wrap(*inst, a[0].as_bool(), a[1].as_bool(), a[2].as_real(), v.room_width(), v.room_height());
        return RValue::make_undefined();
    });
    vm.register_builtin("move_random", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        auto* inst = as_inst(self);
        if (r && inst && n >= 2u) {
            const double hsnap = a[0].as_real();
            const double vsnap = a[1].as_real();
            std::uniform_real_distribution<double> ux(0.0, std::max(1.0, v.room_width()));
            std::uniform_real_distribution<double> uy(0.0, std::max(1.0, v.room_height()));
            for (int tries = 0; tries < 1000; ++tries) {
                double nx = ux(r->rng());
                double ny = uy(r->rng());
                if (hsnap > 0.0) nx = std::floor(nx / hsnap) * hsnap;
                if (vsnap > 0.0) ny = std::floor(ny / vsnap) * vsnap;
                if (r->collision().instance_place_at(*inst, nx, ny, -3, true) == nullptr) {
                    inst->x = nx;
                    inst->y = ny;
                    inst->mark_bbox_dirty();
                    break;
                }
            }
        }
        return RValue::make_undefined();
    });

    // Motion planning (mp_*)
    vm.register_builtin("mp_linear_step", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().linear_step(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_bool()));
    });
    vm.register_builtin("mp_linear_step_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().linear_step_object(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_int32()));
    });
    vm.register_builtin("mp_linear_path", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 5u && r->mp().linear_path(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_bool()));
    });
    vm.register_builtin("mp_linear_path_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 5u && r->mp().linear_path_object(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_int32()));
    });
    vm.register_builtin("mp_potential_settings", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->mp().set_potential_settings(a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_potential_step", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().potential_step(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_bool()));
    });
    vm.register_builtin("mp_potential_step_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 4u && r->mp().potential_step_object(*inst, a[0].as_real(), a[1].as_real(), a[2].as_real(), a[3].as_int32()));
    });
    vm.register_builtin("mp_potential_path", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 6u && r->mp().potential_path(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_bool()));
    });
    vm.register_builtin("mp_potential_path_object", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_bool(r && inst && n >= 6u && r->mp().potential_path_object(*inst, a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_int32()));
    });
    vm.register_builtin("mp_grid_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 6u) ? static_cast<double>(r->mp().grid_create(
            a[0].as_real(), a[1].as_real(), a[2].as_int32(), a[3].as_int32(), a[4].as_real(), a[5].as_real())) : -1.0);
    });
    vm.register_builtin("mp_grid_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->mp().grid_destroy(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_clear_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->mp().grid_clear_all(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_clear_cell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->mp().grid_clear_cell(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_clear_rectangle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->mp().grid_clear_rectangle(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_add_cell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->mp().grid_add_cell(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_add_rectangle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->mp().grid_add_rectangle(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_add_instances", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->mp().grid_add_instances(a[0].as_int32(), a[1].as_int32(), a[2].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_get_cell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->mp().grid_get_cell(a[0].as_int32(), a[1].as_int32(), a[2].as_int32())) : -1.0);
    });
    vm.register_builtin("mp_grid_path", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 7u && r->mp().grid_path(
            a[0].as_int32(), a[1].as_int32(), a[2].as_real(), a[3].as_real(), a[4].as_real(), a[5].as_real(), a[6].as_bool()));
    });
    vm.register_builtin("mp_grid_draw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() && n >= 1u) r->mp().grid_draw(a[0].as_int32(), *r->renderer());
        return RValue::make_undefined();
    });
    vm.register_builtin("mp_grid_to_ds_grid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const MpGrid* g = r->mp().get_grid(a[0].as_int32());
        const std::int32_t dsg = a[1].as_int32();
        if (!g || !r->ds().exists(dsg, DsType::Grid)) return RValue::make_bool(false);
        const int w = std::min(g->hcells, r->ds().grid_width(dsg));
        const int h = std::min(g->vcells, r->ds().grid_height(dsg));
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                r->ds().grid_set(dsg, x, y, RValue::make_real(static_cast<double>(g->cells[static_cast<std::size_t>(y * g->hcells + x)])));
            }
        }
        return RValue::make_bool(true);
    });

    // =========================================================================
    // 4. Data Structures (ds_*) & JSON
    // =========================================================================
    vm.register_builtin("ds_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 2u && r->ds().exists(a[0].as_int32(), static_cast<DsType>(a[1].as_int32())));
    });
    vm.register_builtin("ds_set_precision", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().set_precision(a[0].as_real());
        return RValue::make_undefined();
    });

    runtime.ds().configure_serialization(vm.heap(), runtime.game_data().profile);

    vm.register_builtin("ds_list_read", bi_ds_read<&DsManager::list_read>);
    vm.register_builtin("ds_map_read", bi_ds_read<&DsManager::map_read>);
    vm.register_builtin("ds_grid_read", bi_ds_read<&DsManager::grid_read>);
    vm.register_builtin("ds_stack_read", bi_ds_read<&DsManager::stack_read>);
    vm.register_builtin("ds_queue_read", bi_ds_read<&DsManager::queue_read>);
    vm.register_builtin("ds_priority_read", bi_ds_read<&DsManager::priority_read>);

    // ds_list
    vm.register_builtin("ds_list_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().list_create()) : -1.0);
    });
    vm.register_builtin("ds_list_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().list_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().list_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().list_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_list_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().list_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_list_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t id = a[0].as_int32();
            for (std::size_t i = 1u; i < n; ++i) r->ds().list_add(id, a[i]);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_set_pre", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        r->ds().list_set(a[0].as_int32(), a[1].as_int32(), a[2]);
        return a[2];
    });
    vm.register_builtin("ds_list_set_post", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        RValue previous = RValue::make_undefined();
        r->ds().list_set(a[0].as_int32(), a[1].as_int32(), a[2], &previous);
        return previous;
    });
    vm.register_builtin("ds_list_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().list_set(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_insert", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().list_insert(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_replace", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().list_replace(a[0].as_int32(), a[1].as_int32(), a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_delete(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_find_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->ds().list_find_index(a[0].as_int32(), a[1])) : -1.0);
    });
    vm.register_builtin("ds_list_find_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().list_find_value(a[0].as_int32(), a[1].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_list_sort", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_sort(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_shuffle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().list_shuffle(a[0].as_int32(), r->rng());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_copy(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_mark_as_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_mark_as_list(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_mark_as_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().list_mark_as_map(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_list_is_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().list_is_list(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("ds_list_is_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().list_is_map(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("ds_list_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().list_write(a[0].as_int32()) : std::string());
    });


    // ds_map
    vm.register_builtin("ds_map_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r ? r->ds().map_create(n == 1 ? a[0].as_int32() : 256) : -1);
    });
    vm.register_builtin("ds_map_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().map_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().map_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().map_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_map_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().map_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_map_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_add(a[0].as_int32(), a[1], a[2]));
    });
    vm.register_builtin("ds_map_set_pre", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        r->ds().map_set(a[0].as_int32(), a[1], a[2]);
        return a[2];
    });
    vm.register_builtin("ds_map_set_post", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_undefined();
        RValue previous = r->ds().map_find_value(a[0].as_int32(), a[1]);
        r->ds().map_set(a[0].as_int32(), a[1], a[2]);
        return previous;
    });
    vm.register_builtin("ds_map_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().map_set(a[0].as_int32(), a[1], a[2]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_replace", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_replace(a[0].as_int32(), a[1], a[2]));
    });
    vm.register_builtin("ds_map_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().map_delete(a[0].as_int32(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().map_exists(a[0].as_int32(), a[1]));
    });
    vm.register_builtin("ds_map_find_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().map_find_value(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_first", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().map_find_first(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_last", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().map_find_last(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_next", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().map_find_next(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_find_previous", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().map_find_previous(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_map_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().map_copy(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_add_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_add_list(a[0].as_int32(), a[1], a[2].as_int32()));
    });
    vm.register_builtin("ds_map_add_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->ds().map_add_map(a[0].as_int32(), a[1], a[2].as_int32()));
    });
    vm.register_builtin("ds_map_replace_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().map_replace_list(a[0].as_int32(), a[1], a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_replace_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().map_replace_map(a[0].as_int32(), a[1], a[2].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_map_is_list", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().map_is_list(a[0].as_int32(), a[1]));
    });
    vm.register_builtin("ds_map_is_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->ds().map_is_map(a[0].as_int32(), a[1]));
    });
    vm.register_builtin("ds_map_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().map_write(a[0].as_int32()) : std::string());
    });

    vm.register_builtin("ds_map_secure_save", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->ds().map_secure_save(a[0].as_int32(), r->vfs(), a[1].as_string_view());
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("ds_map_secure_load", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().map_secure_load(r->vfs(), a[0].as_string_view())) : -1.0);
    });

    // ds_grid
    vm.register_builtin("ds_grid_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->ds().grid_create(a[0].as_int32(), a[1].as_int32())) : -1.0);
    });
    vm.register_builtin("ds_grid_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().grid_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().grid_clear(a[0].as_int32(), a[1]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().grid_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_resize", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().grid_resize(a[0].as_int32(), a[1].as_int32(), a[2].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_width", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().grid_width(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_grid_height", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().grid_height(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_grid_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 3u) ? r->ds().grid_get(a[0].as_int32(), a[1].as_int32(), a[2].as_int32()) : RValue::make_real(0.0);
    });
    vm.register_builtin("ds_grid_set_pre", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        r->ds().grid_set(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return a[3];
    });
    vm.register_builtin("ds_grid_set_post", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_undefined();
        RValue previous = r->ds().grid_get(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        r->ds().grid_set(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return previous;
    });
    vm.register_builtin("ds_grid_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->ds().grid_set(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->ds().grid_add(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->ds().grid_multiply(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_set_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) r->ds().grid_set_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) r->ds().grid_add_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u) r->ds().grid_multiply_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_set_disk", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->ds().grid_set_disk(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add_disk", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->ds().grid_add_disk(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply_disk", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) r->ds().grid_multiply_disk(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]);
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_set_grid_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u) r->ds().grid_set_grid_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_add_grid_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u) r->ds().grid_add_grid_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_multiply_grid_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 8u) r->ds().grid_multiply_grid_region(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32(), a[6].as_int32(), a[7].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_get_sum", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? r->ds().grid_get_sum(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : 0.0);
    });
    vm.register_builtin("ds_grid_get_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 5u) ? r->ds().grid_get_max(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 5u) ? r->ds().grid_get_min(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_mean", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? r->ds().grid_get_mean(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32()) : 0.0);
    });
    vm.register_builtin("ds_grid_get_disk_sum", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 4u) ? r->ds().grid_get_disk_sum(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : 0.0);
    });
    vm.register_builtin("ds_grid_get_disk_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 4u) ? r->ds().grid_get_disk_max(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_disk_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 4u) ? r->ds().grid_get_disk_min(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : RValue::make_real(0);
    });
    vm.register_builtin("ds_grid_get_disk_mean", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 4u) ? r->ds().grid_get_disk_mean(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real()) : 0.0);
    });
    vm.register_builtin("ds_grid_value_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 6u && r->ds().grid_value_exists(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5]));
    });
    vm.register_builtin("ds_grid_value_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 6u) ? static_cast<double>(r->ds().grid_value_x(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5])) : -1.0);
    });
    vm.register_builtin("ds_grid_value_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 6u) ? static_cast<double>(r->ds().grid_value_y(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5])) : -1.0);
    });
    vm.register_builtin("ds_grid_value_disk_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 5u && r->ds().grid_value_disk_exists(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4]));
    });
    vm.register_builtin("ds_grid_value_disk_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? static_cast<double>(r->ds().grid_value_disk_x(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4])) : -1.0);
    });
    vm.register_builtin("ds_grid_value_disk_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 5u) ? static_cast<double>(r->ds().grid_value_disk_y(a[0].as_int32(), a[1].as_real(), a[2].as_real(), a[3].as_real(), a[4])) : -1.0);
    });
    vm.register_builtin("ds_grid_shuffle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().grid_shuffle(a[0].as_int32(), r->rng()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_sort", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().grid_sort(a[0].as_int32(), a[1].as_int32(), a[2].as_bool()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_grid_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().grid_write(a[0].as_int32()) : std::string());
    });


    // ds_stack
    vm.register_builtin("ds_stack_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().stack_create()) : -1.0);
    });
    vm.register_builtin("ds_stack_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().stack_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().stack_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().stack_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_stack_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().stack_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_stack_push", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t id = a[0].as_int32();
            for (std::size_t i = 1u; i < n; ++i) r->ds().stack_push(id, a[i]);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_pop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().stack_pop(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_top", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().stack_top(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().stack_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_stack_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().stack_write(a[0].as_int32()) : std::string());
    });


    // ds_queue
    vm.register_builtin("ds_queue_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().queue_create()) : -1.0);
    });
    vm.register_builtin("ds_queue_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().queue_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().queue_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().queue_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_queue_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().queue_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_queue_enqueue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            const std::int32_t id = a[0].as_int32();
            for (std::size_t i = 1u; i < n; ++i) r->ds().queue_enqueue(id, a[i]);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_dequeue", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().queue_dequeue(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_head", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().queue_head(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_tail", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().queue_tail(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().queue_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_queue_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().queue_write(a[0].as_int32()) : std::string());
    });


    // ds_priority
    vm.register_builtin("ds_priority_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->ds().priority_create()) : -1.0);
    });
    vm.register_builtin("ds_priority_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().priority_destroy(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->ds().priority_clear(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_empty", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->ds().priority_empty(a[0].as_int32()));
    });
    vm.register_builtin("ds_priority_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().priority_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("ds_priority_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().priority_add(a[0].as_int32(), a[1], a[2]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_change_priority", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->ds().priority_change_priority(a[0].as_int32(), a[1], a[2]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_delete_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().priority_delete_value(a[0].as_int32(), a[1]); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_delete_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_delete_min(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_find_min", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_find_min(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_delete_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_delete_max(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_find_max", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 1u) ? r->ds().priority_find_max(a[0].as_int32()) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_find_priority", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->ds().priority_find_priority(a[0].as_int32(), a[1]) : RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->ds().priority_copy(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("ds_priority_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().priority_write(a[0].as_int32()) : std::string());
    });


    // JSON
    vm.register_builtin("json_encode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->ds().json_encode(a[0].as_int32()) : std::string("{}"));
    });
    vm.register_builtin("json_decode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->ds().json_decode(a[0].as_string_view())) : -1.0);
    });

    // =========================================================================
    // 5. Sandboxed INI, Text/Binary Files, Find, Directories, Buffers, Base64, MD5
    // =========================================================================
    vm.register_builtin("ini_open", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().ini_open(a[0].as_string_view());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_open_from_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().ini_open_from_string(a[0].as_string_view());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_string(r ? r->files().ini_close() : std::string());
    });
    vm.register_builtin("ini_read_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_string(n >= 3u ? a[2].to_gml_string() : std::string());
        return RValue::make_string(r->files().ini_read_string(a[0].as_string_view(), a[1].as_string_view(), a[2].as_string_view()));
    });
    vm.register_builtin("ini_read_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(n >= 3u ? a[2].as_real() : 0.0);
        return RValue::make_real(r->files().ini_read_real(a[0].as_string_view(), a[1].as_string_view(), a[2].as_real()));
    });
    vm.register_builtin("ini_write_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->files().ini_write_string(a[0].as_string_view(), a[1].as_string_view(), a[2].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_write_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->files().ini_write_real(a[0].as_string_view(), a[1].as_string_view(), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_key_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().ini_key_exists(a[0].as_string_view(), a[1].as_string_view()));
    });
    vm.register_builtin("ini_section_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().ini_section_exists(a[0].as_string_view()));
    });
    vm.register_builtin("ini_key_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().ini_key_delete(a[0].as_string_view(), a[1].as_string_view());
        return RValue::make_undefined();
    });
    vm.register_builtin("ini_section_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().ini_section_delete(a[0].as_string_view());
        return RValue::make_undefined();
    });

    // file_text_*
    vm.register_builtin("file_text_open_read", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_read(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_open_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_write(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_open_append", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_append(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_open_from_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_text_open_from_string(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("file_text_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_text_close(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("file_text_eof", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->files().file_text_eof(a[0].as_int32()));
    });
    vm.register_builtin("file_text_eoln", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(!r || n < 1u || r->files().file_text_eoln(a[0].as_int32()));
    });
    vm.register_builtin("file_text_read_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->files().file_text_read_real(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("file_text_read_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->files().file_text_read_string(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("file_text_readln", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->files().file_text_readln(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("file_text_write_real", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_text_write_real(a[0].as_int32(), a[1].as_real()); return RValue::make_undefined();
    });
    vm.register_builtin("file_text_write_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_text_write_string(a[0].as_int32(), a[1].to_gml_string()); return RValue::make_undefined();
    });
    vm.register_builtin("file_text_writeln", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_text_writeln(a[0].as_int32()); return RValue::make_undefined();
    });

    // file_bin_*
    vm.register_builtin("file_bin_open", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->files().file_bin_open(a[0].as_string_view(), a[1].as_int32())) : -1.0);
    });
    vm.register_builtin("file_bin_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_bin_close(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_bin_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("file_bin_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_bin_position(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("file_bin_seek", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_bin_seek(a[0].as_int32(), a[1].as_int64()); return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_rewrite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().file_bin_rewrite(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_write_byte", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().file_bin_write_byte(a[0].as_int32(), static_cast<std::uint8_t>(a[1].as_int32() & 0xFF));
        return RValue::make_undefined();
    });
    vm.register_builtin("file_bin_read_byte", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().file_bin_read_byte(a[0].as_int32())) : 0.0);
    });

    // file_* / directory_* / filename_*
    vm.register_builtin("file_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().file_exists(a[0].as_string_view()));
    });
    vm.register_builtin("file_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().file_delete(a[0].as_string_view()));
    });
    vm.register_builtin("file_rename", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().file_rename(a[0].as_string_view(), a[1].as_string_view()));
    });
    vm.register_builtin("file_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().file_copy(a[0].as_string_view(), a[1].as_string_view()));
    });
    vm.register_builtin("file_find_first", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 2u) ? r->files().file_find_first(a[0].as_string_view(), a[1].as_int32()) : std::string());
    });
    vm.register_builtin("file_find_next", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_string(r ? r->files().file_find_next() : std::string());
    });
    vm.register_builtin("file_find_close", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->files().file_find_close(); return RValue::make_undefined();
    });
    vm.register_builtin("directory_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().directory_exists(a[0].as_string_view()));
    });
    vm.register_builtin("directory_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().directory_create(a[0].as_string_view()));
    });
    vm.register_builtin("directory_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().directory_destroy(a[0].as_string_view()));
    });
    vm.register_builtin("filename_name", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_name(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_path", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_path(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_dir", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_dir(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_drive", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_drive(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::filename_ext(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("filename_change_ext", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 2u ? FileIniManager::filename_change_ext(a[0].as_string_view(), a[1].as_string_view()) : std::string());
    });

    // buffer_*
    vm.register_builtin("buffer_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        const std::size_t sz = static_cast<std::size_t>(a[0].as_int32());
        const std::size_t al = static_cast<std::size_t>(a[2].as_int32());
        return RValue::make_real(static_cast<double>(r->files().buffer_create(sz, a[1].as_int32(), al)));
    });
    vm.register_builtin("buffer_load", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_load(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("buffer_save", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->files().buffer_save(a[0].as_int32(), a[1].as_string_view()));
    });
    vm.register_builtin("buffer_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->files().buffer_delete(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("buffer_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->files().buffer_exists(a[0].as_int32()));
    });
    vm.register_builtin("buffer_get_size", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_get_size(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_resize", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->files().buffer_resize(a[0].as_int32(), static_cast<std::size_t>(std::max<std::int64_t>(0, a[1].as_int64())));
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_seek", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 3u) ? static_cast<double>(r->files().buffer_seek(a[0].as_int32(), a[1].as_int32(), a[2].as_int64())) : 0.0);
    });
    vm.register_builtin("buffer_tell", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_tell(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("buffer_read", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 2u) ? r->files().buffer_read(a[0].as_int32(), a[1].as_int32()) : RValue::make_real(0.0);
    });
    vm.register_builtin("buffer_write", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real(r && n >= 3u ? r->files().buffer_write(a[0].as_int32(), a[1].as_int32(), a[2]) : -1);
    });
    vm.register_builtin("buffer_peek", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return (r && n >= 3u) ? r->files().buffer_peek(a[0].as_int32(), a[1].as_int64(), a[2].as_int32()) : RValue::make_real(0.0);
    });
    vm.register_builtin("buffer_poke", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) r->files().buffer_poke(a[0].as_int32(), a[1].as_int64(), a[2].as_int32(), a[3]);
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_copy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->files().buffer_copy(a[0].as_int32(), a[1].as_int64(), a[2].as_int64(), a[3].as_int32(), a[4].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_fill", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u)
            r->files().buffer_fill(a[0].as_int32(), a[1].as_int64(), a[2].as_int32(), a[3], a[4].as_int64());
        return RValue::make_undefined();
    });
    vm.register_builtin("buffer_base64_encode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 3u) ? r->files().buffer_base64_encode(a[0].as_int32(), a[1].as_int64(), a[2].as_int64()) : std::string());
    });
    vm.register_builtin("buffer_base64_decode", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->files().buffer_base64_decode(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("buffer_md5", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 3u) ? r->files().buffer_md5(a[0].as_int32(), a[1].as_int64(), a[2].as_int64()) : std::string());
    });

    // Base64 & MD5
    vm.register_builtin("base64_encode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string_view s = a[0].as_string_view();
        return RValue::make_string(FileIniManager::base64_encode_bytes(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
    });
    vm.register_builtin("base64_decode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const auto bytes = FileIniManager::base64_decode_bytes(a[0].as_string_view());
        return RValue::make_string(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    });
    vm.register_builtin("md5_string_utf8", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::md5_string_utf8(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("md5_string_unicode", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 1u ? FileIniManager::md5_string_unicode(a[0].as_string_view()) : std::string());
    });
    vm.register_builtin("md5_file", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->files().md5_file(a[0].as_string_view()) : std::string());
    });

    // =========================================================================
    // 6. Legacy sound_* Facade, GMS 1.x Music, Streams & 3D Audio Emitters/Listener
    // =========================================================================
    vm.register_builtin("sound_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().sound_exists(a[0].as_int32()));
    });
    vm.register_builtin("sound_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->audio().sound_get_name(a[0].as_int32()) : std::string("<undefined>"));
    });
    vm.register_builtin("sound_get_kind", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().sound_get_kind(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("sound_play", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().play_sound(a[0].as_int32(), 0.0, false, -1.0f, 0.0f, -1.0f, true);
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_loop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().play_sound(a[0].as_int32(), 0.0, true, -1.0f, 0.0f, -1.0f, true);
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_stop", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().stop_sound(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_stop_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().stop_all();
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_isplaying", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().is_playing(a[0].as_int32()));
    });
    vm.register_builtin("sound_volume", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().set_sound_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()), 0.0);
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_fade", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->audio().set_sound_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()), a[2].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_global_volume", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().set_legacy_global_volume(static_cast<float>(a[0].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_pan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("sound_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().create_stream(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("sound_replace", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 3u && r->audio().replace_sound(a[0].as_int32(), a[1].as_string_view(), static_cast<std::uint32_t>(a[2].as_int32())));
    });
    vm.register_builtin("sound_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().delete_sound(a[0].as_int32()));
    });

    vm.register_builtin("audio_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->audio().sound_get_name(a[0].as_int32()) : std::string("<undefined>"));
    });
    vm.register_builtin("audio_sound_length", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->audio().get_sound_length(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("audio_sound_get_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().get_sound_gain(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("audio_sound_get_pitch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().get_sound_pitch(a[0].as_int32())) : 1.0);
    });
    vm.register_builtin("audio_sound_get_track_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->audio().get_track_position(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("audio_sound_set_track_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().set_track_position(a[0].as_int32(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_pause_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().pause_all(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_resume_all", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().resume_all(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_is_paused", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().is_paused(a[0].as_int32()));
    });
    vm.register_builtin("audio_create_stream", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->audio().create_stream(a[0].as_string_view())) : -1.0);
    });
    vm.register_builtin("audio_destroy_stream", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real(r && n >= 1u && r->audio().destroy_stream(a[0].as_int32()) ? 1.0 : -1.0);
    });
    vm.register_builtin("audio_play_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().play_music(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_stop_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().stop_music(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_pause_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().pause_music(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_resume_music", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->audio().resume_music(); return RValue::make_undefined();
    });
    vm.register_builtin("audio_music_is_playing", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->audio().is_music_playing());
    });
    vm.register_builtin("audio_music_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().set_music_gain(static_cast<float>(a[0].as_real()), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_falloff_set_model", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().set_falloff_model(static_cast<AudioFalloffModel>(a[0].as_int32()));
        return RValue::make_undefined();
    });
    auto fn_listener_pos = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->audio().set_listener_position(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    };
    vm.register_builtin("audio_listener_position", fn_listener_pos);
    vm.register_builtin("audio_listener_set_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().set_listener_position(static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        else if (r && n >= 3u)
            r->audio().set_listener_position(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_orientation", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 6u)
            r->audio().set_listener_orientation(
                static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_set_orientation", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 7u)
            r->audio().set_listener_orientation(
                static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
                static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()));
        else if (r && n >= 6u)
            r->audio().set_listener_orientation(
                static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
                static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_velocity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->audio().set_listener_velocity(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_listener_set_velocity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().set_listener_velocity(static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        else if (r && n >= 3u)
            r->audio().set_listener_velocity(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->audio().emitter_create()) : -1.0);
    });
    vm.register_builtin("audio_emitter_free", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->audio().emitter_free(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->audio().emitter_exists(a[0].as_int32()));
    });
    vm.register_builtin("audio_emitter_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().emitter_position(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_velocity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().emitter_velocity(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_falloff", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->audio().emitter_falloff(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_gain", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().emitter_gain(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_emitter_pitch", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->audio().emitter_pitch(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_play_sound_at", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 9u) return RValue::make_real(-1.0);
        const float gain = (n >= 10u) ? static_cast<float>(a[9].as_real()) : -1.0f;
        const float off = (n >= 11u) ? static_cast<float>(a[10].as_real()) : -1.0f;
        const float pitch = (n >= 12u) ? static_cast<float>(a[11].as_real()) : -1.0f;
        return RValue::make_real(static_cast<double>(r->audio().play_sound_at(
            a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()),
            a[7].as_bool(), a[8].as_real(), gain, off, pitch)));
    });
    vm.register_builtin("audio_play_sound_on", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        const float gain = (n >= 5u) ? static_cast<float>(a[4].as_real()) : -1.0f;
        const float off = (n >= 6u) ? static_cast<float>(a[5].as_real()) : -1.0f;
        const float pitch = (n >= 7u) ? static_cast<float>(a[6].as_real()) : -1.0f;
        return RValue::make_real(static_cast<double>(r->audio().play_sound_on(
            a[0].as_int32(), a[1].as_int32(), a[2].as_bool(), a[3].as_real(), gain, off, pitch)));
    });
    vm.register_builtin("audio_channel_num", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });
    vm.register_builtin("audio_system", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(1.0); // audio_new_system
    });

    // =========================================================================
    // 7. Gamepad, Legacy Joystick, Virtual Keys, Device Mouse, Input, Clipboard, Window
    // =========================================================================
    vm.register_builtin("gamepad_is_supported", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_bool(true);
    });
    vm.register_builtin("gamepad_get_device_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(static_cast<double>(InputState::kMaxGamepads));
    });
    vm.register_builtin("gamepad_is_connected", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32()));
    });
    vm.register_builtin("gamepad_get_description", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->input().gamepad_get_description(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("gamepad_button_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_button_count(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_axis_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_count(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_axis_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32(), a[1].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_button_check", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->input().gamepad_button_check(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("gamepad_button_check_pressed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->input().gamepad_button_check_pressed(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("gamepad_button_check_released", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && r->input().gamepad_button_check_released(a[0].as_int32(), a[1].as_int32()));
    });
    vm.register_builtin("gamepad_button_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 2u) ? static_cast<double>(r->input().gamepad_button_value(a[0].as_int32(), a[1].as_int32())) : 0.0);
    });
    vm.register_builtin("gamepad_set_axis_deadzone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().gamepad_set_axis_deadzone(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("gamepad_get_axis_deadzone", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_get_axis_deadzone(a[0].as_int32())) : 0.05);
    });
    vm.register_builtin("gamepad_set_button_threshold", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().gamepad_set_button_threshold(a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_undefined();
    });
    vm.register_builtin("gamepad_get_button_threshold", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_get_button_threshold(a[0].as_int32())) : 0.5);
    });
    vm.register_builtin("gamepad_set_vibration", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u && r->window_bridge().set_gamepad_vibration)
            r->window_bridge().set_gamepad_vibration(a[0].as_int32(), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_undefined();
    });

    // Legacy joystick_* (1-based joystick id mapped to gamepad slot id - 1)
    vm.register_builtin("joystick_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32() - 1));
    });
    vm.register_builtin("joystick_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->input().gamepad_get_description(a[0].as_int32() - 1) : std::string());
    });
    vm.register_builtin("joystick_axes", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_count(a[0].as_int32() - 1)) : 0.0);
    });
    vm.register_builtin("joystick_buttons", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_button_count(a[0].as_int32() - 1)) : 0.0);
    });
    vm.register_builtin("joystick_has_pov", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 1u && r->input().gamepad_is_connected(a[0].as_int32() - 1));
    });
    vm.register_builtin("joystick_check_button", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_bool(false);
        const int slot = a[0].as_int32() - 1;
        const int btn = a[1].as_int32() - 1;
        return RValue::make_bool(btn >= 0 && btn < 16 && r->input().gamepad_button_check(slot, 32769 + btn));
    });
    vm.register_builtin("joystick_xpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32785)) : 0.0);
    });
    vm.register_builtin("joystick_ypos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32786)) : 0.0);
    });
    vm.register_builtin("joystick_zpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32787)) : 0.0);
    });
    vm.register_builtin("joystick_rpos", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().gamepad_axis_value(a[0].as_int32() - 1, 32788)) : 0.0);
    });
    vm.register_builtin("joystick_upos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("joystick_vpos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("joystick_pov", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        const int s = a[0].as_int32() - 1;
        const int dx = (r->input().gamepad_button_check(s, 32784) ? 1 : 0) - (r->input().gamepad_button_check(s, 32783) ? 1 : 0);
        const int dy = (r->input().gamepad_button_check(s, 32782) ? 1 : 0) - (r->input().gamepad_button_check(s, 32781) ? 1 : 0);
        if (dx == 0 && dy == 0) return RValue::make_real(-1.0);
        double deg = std::atan2(static_cast<double>(dx), static_cast<double>(-dy)) * 180.0 / kPi;
        if (deg < 0.0) deg += 360.0;
        return RValue::make_real(deg);
    });
    vm.register_builtin("joystick_direction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(101.0); // vk_numpad5 (center)
        const int s = a[0].as_int32() - 1;
        const float x = r->input().gamepad_axis_value(s, 32785);
        const float y = r->input().gamepad_axis_value(s, 32786);
        int col = (x < -0.5f) ? 0 : (x > 0.5f ? 2 : 1);
        int row = (y < -0.5f) ? 2 : (y > 0.5f ? 0 : 1);
        return RValue::make_real(static_cast<double>(97 + row * 3 + col)); // vk_numpad1..9
    });

    // Virtual keys & device_mouse_*
    vm.register_builtin("virtual_key_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 5u) ? static_cast<double>(r->input().virtual_key_add(
            static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), a[4].as_int32())) : -1.0);
    });
    vm.register_builtin("virtual_key_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().virtual_key_delete(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("virtual_key_show", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().virtual_key_show(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("virtual_key_hide", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().virtual_key_hide(a[0].as_int32()); return RValue::make_undefined();
    });

    vm.register_builtin("device_mouse_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().room_mouse_x() : 0.0);
    });
    vm.register_builtin("device_mouse_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().room_mouse_y() : 0.0);
    });
    vm.register_builtin("device_mouse_raw_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? static_cast<double>(r->input().window_mouse_x()) : 0.0);
    });
    vm.register_builtin("device_mouse_raw_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? static_cast<double>(r->input().window_mouse_y()) : 0.0);
    });
    vm.register_builtin("device_mouse_x_to_gui", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().gui_mouse_x() : 0.0);
    });
    vm.register_builtin("device_mouse_y_to_gui", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && (n < 1u || a[0].as_int32() == 0)) ? r->input().gui_mouse_y() : 0.0);
    });
    vm.register_builtin("device_mouse_check_button", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && a[0].as_int32() == 0 && r->input().mouse_down(a[1].as_int32()));
    });
    vm.register_builtin("device_mouse_check_button_pressed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && a[0].as_int32() == 0 && r->input().mouse_pressed(a[1].as_int32()));
    });
    vm.register_builtin("device_mouse_check_button_released", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_bool(r && n >= 2u && a[0].as_int32() == 0 && r->input().mouse_released(a[1].as_int32()));
    });
    vm.register_builtin("device_mouse_dbclick_enable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("device_get_tilt_x", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("device_get_tilt_y", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("device_get_tilt_z", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });

    // Extended Keyboard / Mouse / IO / Clipboard
    vm.register_builtin("keyboard_set_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->input().set_key_map(a[0].as_int32(), a[1].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("keyboard_get_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->input().get_key_map(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("keyboard_unset_map", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->input().unset_key_map(); return RValue::make_undefined();
    });
    vm.register_builtin("keyboard_key_press", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().simulate_key_press(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("keyboard_key_release", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().simulate_key_release(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("mouse_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->input().clear_mouse(a[0].as_int32()); return RValue::make_undefined();
    });
    vm.register_builtin("mouse_wheel_up", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->input().mouse_wheel_up());
    });
    vm.register_builtin("mouse_wheel_down", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->input().mouse_wheel_down());
    });
    vm.register_builtin("io_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->input().clear_all(); return RValue::make_undefined();
    });
    vm.register_builtin("io_handle", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("clipboard_has_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(r && r->window_bridge().has_clipboard && r->window_bridge().has_clipboard());
    });
    vm.register_builtin("clipboard_get_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_string((r && r->window_bridge().get_clipboard) ? r->window_bridge().get_clipboard() : std::string());
    });
    vm.register_builtin("clipboard_set_text", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u && r->window_bridge().set_clipboard) r->window_bridge().set_clipboard(a[0].to_gml_string());
        return RValue::make_undefined();
    });

    // Window & Display Extensions
    vm.register_builtin("window_center", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->window_bridge().center) r->window_bridge().center(); return RValue::make_undefined();
    });
    vm.register_builtin("window_set_position", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u && r->window_bridge().set_position)
            r->window_bridge().set_position(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("window_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real((r && r->window_bridge().get_x) ? static_cast<double>(r->window_bridge().get_x()) : 0.0);
    });
    vm.register_builtin("window_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real((r && r->window_bridge().get_y) ? static_cast<double>(r->window_bridge().get_y()) : 0.0);
    });
    vm.register_builtin("window_set_cursor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u && r->window_bridge().set_cursor_visible)
            r->window_bridge().set_cursor_visible(a[0].as_int32() != -1); // cr_none = -1
        return RValue::make_undefined();
    });
    auto fn_win_col = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };
    vm.register_builtin("window_set_color", fn_win_col);
    vm.register_builtin("window_set_colour", fn_win_col);
    vm.register_builtin("window_mouse_get_x", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->input().window_mouse_x()) : 0.0);
    });
    vm.register_builtin("window_mouse_get_y", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->input().window_mouse_y()) : 0.0);
    });
    vm.register_builtin("window_has_focus", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_bool(!r || !r->window_bridge().has_focus || r->window_bridge().has_focus());
    });
    vm.register_builtin("display_reset", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("display_set_windows_alternate_sync", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("display_get_dpi_x", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(96.0); });
    vm.register_builtin("display_get_dpi_y", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(96.0); });

    // =========================================================================
    // 8. Instances, Events, Rooms, Objects, Scripts, Assets & Highscores
    // =========================================================================
    vm.register_builtin("instance_change", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            (void)v.change_instance(inst, a[0].as_int32(), a[1].as_bool());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("instance_copy", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* src = as_inst(self);
        if (!src) return RValue::make_real(-4.0);
        const bool perf = (n >= 1u) ? a[0].as_bool() : true;
        InstanceObject* dst = v.create_instance(src->x, src->y, src->object_index, -1, false, -1, -1, true, src->depth);
        if (!dst) return RValue::make_real(-4.0);
        dst->xstart = src->xstart; dst->ystart = src->ystart;
        dst->xprevious = src->xprevious; dst->yprevious = src->yprevious;
        dst->hspeed = src->hspeed; dst->vspeed = src->vspeed;
        dst->speed = src->speed; dst->direction = src->direction;
        dst->gravity = src->gravity; dst->gravity_direction = src->gravity_direction;
        dst->friction = src->friction;
        dst->sprite_index = src->sprite_index; dst->mask_index = src->mask_index;
        dst->image_index = src->image_index; dst->image_speed = src->image_speed;
        dst->image_xscale = src->image_xscale; dst->image_yscale = src->image_yscale;
        dst->image_angle = src->image_angle; dst->image_alpha = src->image_alpha;
        dst->image_blend = src->image_blend;
        dst->visible = src->visible; dst->solid = src->solid; dst->persistent = src->persistent;
        dst->alarm = src->alarm;
        for (std::uint32_t vid : src->var_order_ids()) {
            if (const RValue* val = src->find_own_var_id(vid)) dst->set_var_id(vid, *val);
        }
        dst->mark_bbox_dirty();
        if (perf) (void)v.perform_event_on_instance(dst, dst, 0, 0); // EvCreate
        return RValue::make_real(static_cast<double>(dst->instance_id));
    });
    vm.register_builtin("instance_activate_region", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 5u) return RValue::make_undefined();
        const double rx1 = a[0].as_real(), ry1 = a[1].as_real();
        const double rx2 = rx1 + a[2].as_real(), ry2 = ry1 + a[3].as_real();
        const bool inside = a[4].as_bool();
        for (const auto& inst : v.instances()) {
            if (!inst || inst->destroyed || inst->active) continue;
            const InstanceBBox& b = v.get_instance_bbox(*inst);
            const bool overlaps = b.valid
                ? !(b.right < rx1 || b.left > rx2 || b.bottom < ry1 || b.top > ry2)
                : (inst->x >= rx1 && inst->x <= rx2 && inst->y >= ry1 && inst->y <= ry2);
            if (overlaps == inside) v.set_instance_active(inst.get(), true);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("instance_deactivate_region", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_undefined();
        const double rx1 = a[0].as_real(), ry1 = a[1].as_real();
        const double rx2 = rx1 + a[2].as_real(), ry2 = ry1 + a[3].as_real();
        const bool inside = a[4].as_bool();
        const InstanceObject* ignore = a[5].as_bool() ? as_inst(self) : nullptr;
        for (const auto& inst : v.instances()) {
            if (!inst || inst->destroyed || !inst->active || inst.get() == ignore) continue;
            const InstanceBBox& b = v.get_instance_bbox(*inst);
            const bool overlaps = b.valid
                ? !(b.right < rx1 || b.left > rx2 || b.bottom < ry1 || b.top > ry2)
                : (inst->x >= rx1 && inst->x <= rx2 && inst->y >= ry1 && inst->y <= ry2);
            if (overlaps == inside) v.set_instance_active(inst.get(), false);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("event_perform", [](Vm& v, YYObjectBase* self, YYObjectBase* other, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            (void)v.perform_event_on_instance(inst, as_inst(other) ? as_inst(other) : inst, a[0].as_int32(), a[1].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("event_perform_object", [](Vm& v, YYObjectBase* self, YYObjectBase* other, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 3u) {
            if (const EffectiveEventHandler* h = v.find_event_handler(a[0].as_int32(), a[1].as_int32(), a[2].as_int32())) {
                (void)v.execute_event_handler(inst, as_inst(other) ? as_inst(other) : inst, a[1].as_int32(), a[2].as_int32(), *h);
            }
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("event_user", [](Vm& v, YYObjectBase* self, YYObjectBase* other, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 1u) {
            // EvOther = 7, User Event 0..15 = subtypes 10..25
            (void)v.perform_event_on_instance(inst, as_inst(other) ? as_inst(other) : inst, 7, 10 + a[0].as_int32());
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("alarm_get", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* inst = as_inst(self);
        const int idx = (n >= 1u) ? a[0].as_int32() : -1;
        return RValue::make_real((inst && idx >= 0 && idx < 12) ? inst->alarm[static_cast<std::size_t>(idx)] : -1.0);
    });
    vm.register_builtin("alarm_set", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* inst = as_inst(self); inst && n >= 2u) {
            const int idx = a[0].as_int32();
            if (idx >= 0 && idx < 12) inst->alarm[static_cast<std::size_t>(idx)] = a[1].as_real();
        }
        return RValue::make_undefined();
    });

    // Rooms
    vm.register_builtin("room_next", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(resolve_room_next(v.game_data(), a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("room_previous", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(resolve_room_previous(v.game_data(), a[0].as_int32())) : -1.0);
    });
    vm.register_builtin("room_set_view_enabled", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->room_set_view_enabled(a[0].as_int32(), a[1].as_bool());
        return RValue::make_undefined();
    });
    vm.register_builtin("room_set_view", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 16u) {
            ActiveView av{};
            av.visible = a[2].as_bool();
            av.view_x = a[3].as_real();
            av.view_y = a[4].as_real();
            av.view_w = a[5].as_real();
            av.view_h = a[6].as_real();
            av.port_x = a[7].as_real();
            av.port_y = a[8].as_real();
            av.port_w = a[9].as_real();
            av.port_h = a[10].as_real();
            av.hborder = a[11].as_real();
            av.vborder = a[12].as_real();
            av.hspeed = a[13].as_real();
            av.vspeed = a[14].as_real();
            av.follow_object = a[15].as_int32();
            r->room_set_view(a[0].as_int32(), a[1].as_int32(), av);
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("room_set_background", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 12u) {
            ActiveBackground ab{};
            ab.visible = a[2].as_bool();
            ab.foreground = a[3].as_bool();
            ab.index = a[4].as_int32();
            ab.x = a[5].as_real();
            ab.y = a[6].as_real();
            ab.tile_x = a[7].as_bool();
            ab.tile_y = a[8].as_bool();
            ab.hspeed = a[9].as_real();
            ab.vspeed = a[10].as_real();
            ab.alpha = a[11].as_real();
            r->room_set_background(a[0].as_int32(), a[1].as_int32(), ab);
        }
        return RValue::make_undefined();
    });
    auto fn_room_bg_col = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->room_set_background_colour(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int32()) & 0xFFFFFFu, a[2].as_bool());
        return RValue::make_undefined();
    };
    vm.register_builtin("room_set_background_colour", fn_room_bg_col);
    vm.register_builtin("room_set_background_color", fn_room_bg_col);

    // Objects, Scripts & Assets
    vm.register_builtin("object_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && v.object_info(a[0].as_int32()) != nullptr);
    });
    vm.register_builtin("object_get_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_real(oi ? static_cast<double>(oi->sprite_index) : -1.0);
    });
    vm.register_builtin("object_get_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_real(oi ? static_cast<double>(oi->mask_index) : -1.0);
    });
    vm.register_builtin("object_get_solid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_bool(oi != nullptr && oi->solid);
    });
    vm.register_builtin("object_get_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_bool(oi != nullptr && oi->visible);
    });
    vm.register_builtin("object_get_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_real(oi ? oi->depth : 0.0);
    });
    vm.register_builtin("object_get_persistent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const auto* oi = (n >= 1u) ? v.object_info(a[0].as_int32()) : nullptr;
        return RValue::make_bool(oi != nullptr && oi->persistent);
    });
    vm.register_builtin("object_set_sprite", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->sprite_index = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_mask", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->mask_index = a[1].as_int32();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_solid", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->solid = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_visible", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->visible = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_depth", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->depth = a[1].as_real();
        return RValue::make_undefined();
    });
    vm.register_builtin("object_set_persistent", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) if (auto* oi = v.object_info_mut(a[0].as_int32())) oi->persistent = a[1].as_bool();
        return RValue::make_undefined();
    });
    vm.register_builtin("script_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_bool(false);
        const std::int32_t id = a[0].as_int32();
        return RValue::make_bool(id >= 0 && static_cast<std::size_t>(id) < v.game_data().scripts.size());
    });
    vm.register_builtin("script_get_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) {
            const std::int32_t id = a[0].as_int32();
            if (id >= 0 && static_cast<std::size_t>(id) < v.game_data().scripts.size()) {
                return RValue::make_string(v.game_data().scripts[static_cast<std::size_t>(id)].name);
            }
        }
        return RValue::make_string("<undefined>");
    });
    vm.register_builtin("asset_get_index", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-1.0);
        const std::string_view name = a[0].as_string_view();
        const GameData& d = v.game_data();
        for (std::size_t i = 0; i < d.objects.size(); ++i) if (d.objects[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.sprites.size(); ++i) if (d.sprites[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.sounds.size(); ++i) if (d.sounds[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.rooms.size(); ++i) if (d.rooms[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.backgrounds.size(); ++i) if (d.backgrounds[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.paths.size(); ++i) if (d.paths[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.scripts.size(); ++i) if (d.scripts[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.fonts.size(); ++i) if (d.fonts[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.timelines.size(); ++i) if (d.timelines[i].name == name) return RValue::make_real(static_cast<double>(i));
        for (std::size_t i = 0; i < d.shaders.size(); ++i) if (d.shaders[i].name == name) return RValue::make_real(static_cast<double>(i));
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("asset_get_type", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_real(-1.0);
        const std::string_view name = a[0].as_string_view();
        const GameData& d = v.game_data();
        for (const auto& o : d.objects) if (o.name == name) return RValue::make_real(0.0);
        for (const auto& s : d.sprites) if (s.name == name) return RValue::make_real(1.0);
        for (const auto& s : d.sounds) if (s.name == name) return RValue::make_real(2.0);
        for (const auto& r : d.rooms) if (r.name == name) return RValue::make_real(3.0);
        for (const auto& b : d.backgrounds) if (b.name == name) return RValue::make_real(4.0);
        for (const auto& p : d.paths) if (p.name == name) return RValue::make_real(5.0);
        for (const auto& s : d.scripts) if (s.name == name) return RValue::make_real(6.0);
        for (const auto& f : d.fonts) if (f.name == name) return RValue::make_real(7.0);
        for (const auto& t : d.timelines) if (t.name == name) return RValue::make_real(8.0);
        for (const auto& sh : d.shaders) if (sh.name == name) return RValue::make_real(9.0);
        return RValue::make_real(-1.0);
    });

    // Highscore table
    vm.register_builtin("highscore_clear", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->highscore_clear(); return RValue::make_undefined();
    });
    vm.register_builtin("highscore_add", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->highscore_add(a[0].to_gml_string(), a[1].as_real());
        return RValue::make_undefined();
    });
    vm.register_builtin("highscore_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? r->highscore_value(a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("highscore_name", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_string((r && n >= 1u) ? r->highscore_name(a[0].as_int32()) : std::string());
    });
    vm.register_builtin("draw_highscore", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 4u) return RValue::make_undefined();
        const float x1 = static_cast<float>(a[0].as_real());
        const float y1 = static_cast<float>(a[1].as_real());
        const float x2 = static_cast<float>(a[2].as_real());
        const float y2 = static_cast<float>(a[3].as_real());
        const float row_h = (y2 - y1) / 10.0f;
        const std::int32_t old_ha = r->get_draw_halign();
        const std::int32_t old_va = r->get_draw_valign();
        r->set_draw_valign(0);
        for (int i = 1; i <= 10; ++i) {
            const float ry = y1 + static_cast<float>(i - 1) * row_h;
            r->set_draw_halign(0);
            r->renderer()->draw_text(r->highscore_name(i), x1, ry);
            r->set_draw_halign(2);
            const std::string sc = RValue::make_real(r->highscore_value(i)).to_gml_string();
            r->renderer()->draw_text(sc, x2, ry);
        }
        r->set_draw_halign(old_ha);
        r->set_draw_valign(old_va);
        return RValue::make_undefined();
    });

    // =========================================================================
    // 9. Date/Time, OS, Math, Strings, Dynamic Vars & Safe Stubs
    // =========================================================================
    vm.register_builtin("date_current_datetime", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        const std::tm t = current_local_tm_sys();
        return RValue::make_real(make_gm_datetime(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec));
    });
    vm.register_builtin("date_create_datetime", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_real(0.0);
        return RValue::make_real(make_gm_datetime(
            a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), a[4].as_int32(), a[5].as_int32()));
    });
    vm.register_builtin("date_get_year", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).year) : 1899.0);
    });
    vm.register_builtin("date_get_month", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).month) : 12.0);
    });
    vm.register_builtin("date_get_day", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).day) : 30.0);
    });
    vm.register_builtin("date_get_weekday", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).weekday) : 6.0);
    });
    vm.register_builtin("date_get_hour", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).hour) : 0.0);
    });
    vm.register_builtin("date_get_minute", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).minute) : 0.0);
    });
    vm.register_builtin("date_get_second", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(split_gm_datetime(a[0].as_real()).second) : 0.0);
    });
    vm.register_builtin("date_second_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) * 86400.0 : 0.0);
    });
    vm.register_builtin("date_minute_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) * 1440.0 : 0.0);
    });
    vm.register_builtin("date_hour_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) * 24.0 : 0.0);
    });
    vm.register_builtin("date_day_span", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::abs(a[1].as_real() - a[0].as_real()) : 0.0);
    });
    vm.register_builtin("date_compare_datetime", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const double d = a[0].as_real() - a[1].as_real();
        return RValue::make_real(std::abs(d) < (0.5 / 86400.0) ? 0.0 : (d < 0.0 ? -1.0 : 1.0));
    });
    vm.register_builtin("get_timer", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? r->current_time_ms() * 1000.0 : 0.0);
    });

    // OS
    vm.register_builtin("os_get_language", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string("en"); });
    vm.register_builtin("os_get_region", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string("US"); });
    vm.register_builtin("os_powersave_enable", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("os_is_network_connected", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("os_is_paused", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });

    // Extended Math
    vm.register_builtin("arcsin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::asin(std::clamp(a[0].as_real(), -1.0, 1.0)) : 0.0);
    });
    vm.register_builtin("arccos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::acos(std::clamp(a[0].as_real(), -1.0, 1.0)) : 0.0);
    });
    vm.register_builtin("arctan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::atan(a[0].as_real()) : 0.0);
    });
    vm.register_builtin("darcsin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::asin(std::clamp(a[0].as_real(), -1.0, 1.0)) * 180.0 / kPi : 0.0);
    });
    vm.register_builtin("darccos", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::acos(std::clamp(a[0].as_real(), -1.0, 1.0)) * 180.0 / kPi : 0.0);
    });
    vm.register_builtin("darctan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::atan(a[0].as_real()) * 180.0 / kPi : 0.0);
    });
    vm.register_builtin("tan", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? std::tan(a[0].as_real()) : 0.0);
    });
    vm.register_builtin("power", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? std::pow(a[0].as_real(), a[1].as_real()) : 0.0);
    });
    vm.register_builtin("point_distance_3d", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_real(0.0);
        const double dx = a[3].as_real() - a[0].as_real();
        const double dy = a[4].as_real() - a[1].as_real();
        const double dz = a[5].as_real() - a[2].as_real();
        return RValue::make_real(std::sqrt(dx * dx + dy * dy + dz * dz));
    });
    vm.register_builtin("dot_product", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 4u ? (a[0].as_real() * a[2].as_real() + a[1].as_real() * a[3].as_real()) : 0.0);
    });
    vm.register_builtin("dot_product_3d", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 6u ? (a[0].as_real() * a[3].as_real() + a[1].as_real() * a[4].as_real() + a[2].as_real() * a[5].as_real()) : 0.0);
    });
    auto fn_dot2n = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 4u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), x2 = a[2].as_real(), y2 = a[3].as_real();
        const double l1 = std::hypot(x1, y1), l2 = std::hypot(x2, y2);
        return RValue::make_real((l1 > 1e-12 && l2 > 1e-12) ? ((x1 * x2 + y1 * y2) / (l1 * l2)) : 0.0);
    };
    auto fn_dot3n = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 6u) return RValue::make_real(0.0);
        const double x1 = a[0].as_real(), y1 = a[1].as_real(), z1 = a[2].as_real();
        const double x2 = a[3].as_real(), y2 = a[4].as_real(), z2 = a[5].as_real();
        const double l1 = std::sqrt(x1 * x1 + y1 * y1 + z1 * z1);
        const double l2 = std::sqrt(x2 * x2 + y2 * y2 + z2 * z2);
        return RValue::make_real((l1 > 1e-12 && l2 > 1e-12) ? ((x1 * x2 + y1 * y2 + z1 * z2) / (l1 * l2)) : 0.0);
    };
    vm.register_builtin("dot_product_normalised", fn_dot2n);
    vm.register_builtin("dot_product_normalized", fn_dot2n);
    vm.register_builtin("dot_product_3d_normalised", fn_dot3n);
    vm.register_builtin("dot_product_3d_normalized", fn_dot3n);

    // Extended Strings (1-based UTF-8 codepoint indexing matching GameMaker)
    vm.register_builtin("string_delete", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        const std::string src = a[0].to_gml_string();
        const std::size_t total = utf8_codepoint_count(src);
        const std::int32_t idx1 = a[1].as_int32();
        const std::int32_t cnt = a[2].as_int32();
        if (cnt <= 0 || idx1 > static_cast<std::int32_t>(total)) return RValue::make_string(src);
        const std::size_t start = static_cast<std::size_t>(std::max(1, idx1) - 1);
        const std::size_t end = std::min(total, start + static_cast<std::size_t>(cnt));
        std::string out = utf8_slice_cp(src, 0, start);
        out += utf8_slice_cp(src, end, total - end);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_insert", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        const std::string sub = a[0].to_gml_string();
        const std::string dst = a[1].to_gml_string();
        const std::size_t total = utf8_codepoint_count(dst);
        const std::size_t pos = static_cast<std::size_t>(std::clamp(a[2].as_int32() - 1, 0, static_cast<int>(total)));
        std::string out = utf8_slice_cp(dst, 0, pos);
        out += sub;
        out += utf8_slice_cp(dst, pos, total - pos);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const std::string sub = a[0].to_gml_string();
        const std::string str = a[1].to_gml_string();
        if (sub.empty()) return RValue::make_real(0.0);
        std::size_t count = 0, pos = 0;
        while ((pos = str.find(sub, pos)) != std::string::npos) {
            ++count;
            pos += sub.size();
        }
        return RValue::make_real(static_cast<double>(count));
    });
    vm.register_builtin("string_format", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        const double val = a[0].as_real();
        const int tot = std::max(0, a[1].as_int32());
        const int dec = std::clamp(a[2].as_int32(), 0, 15);
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(dec) << val;
        std::string s = oss.str();
        const std::size_t dot = s.find('.');
        const int int_len = static_cast<int>(dot == std::string::npos ? s.size() : dot);
        if (int_len < tot) {
            s.insert(0u, static_cast<std::size_t>(tot - int_len), ' ');
        }
        return RValue::make_string(std::move(s));
    });
    vm.register_builtin("string_letters", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string s = a[0].to_gml_string();
        std::string out;
        for (char c : s) if (std::isalpha(static_cast<unsigned char>(c))) out.push_back(c);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_lettersdigits", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string s = a[0].to_gml_string();
        std::string out;
        for (char c : s) if (std::isalnum(static_cast<unsigned char>(c))) out.push_back(c);
        return RValue::make_string(std::move(out));
    });
    vm.register_builtin("string_byte_length", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 1u ? static_cast<double>(a[0].to_gml_string().size()) : 0.0);
    });
    vm.register_builtin("string_byte_at", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 2u) return RValue::make_real(0.0);
        const std::string s = a[0].to_gml_string();
        const int idx = a[1].as_int32() - 1;
        if (idx >= 0 && static_cast<std::size_t>(idx) < s.size()) {
            return RValue::make_real(static_cast<double>(static_cast<unsigned char>(s[static_cast<std::size_t>(idx)])));
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("string_set_byte_at", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 3u) return RValue::make_string("");
        std::string s = a[0].to_gml_string();
        const int idx = a[1].as_int32() - 1;
        if (idx >= 0 && static_cast<std::size_t>(idx) < s.size()) {
            s[static_cast<std::size_t>(idx)] = static_cast<char>(a[2].as_int32() & 0xFF);
        }
        return RValue::make_string(std::move(s));
    });
    vm.register_builtin("ansi_char", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const char ch = (n >= 1u) ? static_cast<char>(a[0].as_int32() & 0xFF) : '\0';
        return RValue::make_string(std::string(1u, ch));
    });
    vm.register_builtin("string_hash_to_newline", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n < 1u) return RValue::make_string("");
        const std::string s = a[0].to_gml_string();
        std::string out;
        out.reserve(s.size());
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\\' && i + 1u < s.size() && s[i + 1u] == '#') {
                out.push_back('#');
                ++i;
            } else if (s[i] == '#') {
                out.push_back('\n');
            } else {
                out.push_back(s[i]);
            }
        }
        return RValue::make_string(std::move(out));
    });

    // Dynamic variable inspection (legacy GM8/GMS1)
    vm.register_builtin("variable_global_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(n >= 1u && v.global_scope().has_own_var(a[0].as_string_view()));
    });
    vm.register_builtin("variable_global_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) {
            if (const RValue* val = v.global_scope().find_own_var(a[0].as_string_view())) return *val;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("variable_global_set", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 2u) v.global_scope().set_var(a[0].as_string_view(), a[1]);
        return RValue::make_undefined();
    });
    vm.register_builtin("variable_local_exists", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_bool(self != nullptr && n >= 1u && self->has_own_var(a[0].as_string_view()));
    });
    vm.register_builtin("variable_local_get", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (self != nullptr && n >= 1u) {
            if (const RValue* val = self->find_own_var(a[0].as_string_view())) return *val;
        }
        return RValue::make_undefined();
    });
    vm.register_builtin("variable_local_set", [](Vm&, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (self != nullptr && n >= 2u) self->set_var(a[0].as_string_view(), a[1]);
        return RValue::make_undefined();
    });

    // Safe Dialog / Extension / Platform / Network / Physics Stubs
    vm.register_builtin("code_is_compiled", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("parameter_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); });
    vm.register_builtin("parameter_string", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); });
    vm.register_builtin("show_message", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) v.emit_debug_message(a[0].to_gml_string());
        return RValue::make_undefined();
    });
    vm.register_builtin("show_message_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (n >= 1u) v.emit_debug_message(a[0].to_gml_string());
        return RValue::make_real(-1.0);
    });
    vm.register_builtin("show_question", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); });
    vm.register_builtin("show_error", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        const std::string msg = (n >= 1u) ? a[0].to_gml_string() : "GML error";
        log_error("gml", msg);
        if (n >= 2u && a[1].as_bool()) v.request_game_end();
        return RValue::make_undefined();
    });
    vm.register_builtin("show_debug_overlay", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); });
    vm.register_builtin("get_string", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_string(n >= 2u ? a[1].to_gml_string() : std::string());
    });
    vm.register_builtin("get_string_async", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(-1.0); });
    vm.register_builtin("get_integer", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        return RValue::make_real(n >= 2u ? a[1].as_real() : 0.0);
    });
    vm.register_builtin("get_open_filename", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); });
    vm.register_builtin("get_save_filename", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); });

    auto ret_zero = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(0.0); };
    auto ret_neg1 = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_real(-1.0); };
    auto ret_false = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_bool(false); };
    auto ret_empty = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_string(""); };
    auto ret_undef = [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) { return RValue::make_undefined(); };

    vm.register_builtin("external_define", ret_neg1);
    vm.register_builtin("external_call", ret_zero);
    vm.register_builtin("external_free", ret_undef);
    vm.register_builtin("extension_stubfunc_real", ret_zero);
    vm.register_builtin("extension_stubfunc_string", ret_empty);
    vm.register_builtin("achievement_login", ret_undef);
    vm.register_builtin("achievement_available", ret_false);
    vm.register_builtin("achievement_post", ret_undef);
    vm.register_builtin("achievement_post_score", ret_undef);
    vm.register_builtin("achievement_show_leaderboards", ret_undef);
    vm.register_builtin("iap_activate", ret_undef);
    vm.register_builtin("iap_is_purchased", ret_false);
    vm.register_builtin("iap_store_status", ret_zero);
    vm.register_builtin("iap_acquire", ret_undef);
    vm.register_builtin("iap_event_queue", ret_neg1);
    vm.register_builtin("ads_enable", ret_undef);
    vm.register_builtin("ads_disable", ret_undef);
    vm.register_builtin("ads_get_display_width", ret_zero);
    vm.register_builtin("ads_get_display_height", ret_zero);
    vm.register_builtin("http_get", ret_neg1);
    vm.register_builtin("http_post_string", ret_neg1);
    vm.register_builtin("debug_event", ret_undef);
    vm.register_builtin("debug_get_callstack", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
    });

    // Safe Box2D function stubs (full physics deferred to Phase 5)
    vm.register_builtin("physics_apply_impulse", ret_undef);
    vm.register_builtin("physics_apply_force", ret_undef);
    vm.register_builtin("physics_apply_local_impulse", ret_undef);
    vm.register_builtin("physics_apply_local_force", ret_undef);
    vm.register_builtin("physics_world_create", ret_undef);
    vm.register_builtin("physics_world_gravity", ret_undef);
    vm.register_builtin("physics_world_update_speed", ret_undef);
    vm.register_builtin("physics_world_update_iterations", ret_undef);
    vm.register_builtin("physics_fixture_create", ret_neg1);
    vm.register_builtin("physics_fixture_delete", ret_undef);
    vm.register_builtin("physics_fixture_bind", ret_neg1);
}

} // namespace gms
