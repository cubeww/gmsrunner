#include "runtime/builtins_phase6.h"

#include "ext/extension_registry.h"
#include "platform/net.h"
#include "platform/vfs.h"
#include "runtime/game_runtime.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

std::vector<std::pair<std::string, std::string>> read_headers_ds_map(GameRuntime& r, std::int32_t map_id) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!r.ds().exists(map_id, DsType::Map)) return out;
    RValue key = r.ds().map_find_first(map_id);
    int guard = 0;
    while (!key.is_undefined() && guard++ < 512) {
        RValue val = r.ds().map_find_value(map_id, key);
        out.emplace_back(key.to_gml_string(), val.to_gml_string());
        key = r.ds().map_find_next(map_id, key);
    }
    return out;
}

} // namespace

void register_phase6_net_ext_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // =========================================================================
    // Async HTTP (http_*)
    // =========================================================================
    vm.register_builtin("http_get", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().http_request(a[0].to_gml_string(), "GET", {}, {})));
    });

    vm.register_builtin("http_get_file", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        std::string dest = a[1].to_gml_string();
        if (!r->vfs() || dest.empty()) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().http_request(a[0].to_gml_string(), "GET", {}, {}, std::move(dest))));
    });

    vm.register_builtin("http_post_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        const std::string body_str = a[1].to_gml_string();
        std::vector<std::uint8_t> body(body_str.begin(), body_str.end());
        std::vector<std::pair<std::string, std::string>> hdrs = {
            {"Content-Type", "application/x-www-form-urlencoded"}
        };
        return RValue::make_real(static_cast<double>(
            r->net().http_request(a[0].to_gml_string(), "POST", std::move(hdrs), std::move(body))));
    });

    vm.register_builtin("http_request", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 4u) return RValue::make_real(-1.0);
        const std::string url = a[0].to_gml_string();
        const std::string method = a[1].to_gml_string();
        auto hdrs = a[2].is_numeric() ? read_headers_ds_map(*r, a[2].as_int32())
                                      : std::vector<std::pair<std::string, std::string>>{};
        std::vector<std::uint8_t> body;
        if (a[3].is_string()) {
            const std::string s = a[3].to_gml_string();
            body.assign(s.begin(), s.end());
        } else if (a[3].is_numeric()) {
            if (const auto* raw = r->files().buffer_raw_bytes(a[3].as_int32())) {
                body = *raw;
            }
        }
        return RValue::make_real(static_cast<double>(
            r->net().http_request(url, method, std::move(hdrs), std::move(body))));
    });

    vm.register_builtin("http_get_request_crossorigin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("use-credentials");
    });
    vm.register_builtin("http_set_request_crossorigin", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_undefined();
    });

    // =========================================================================
    // Networking Sockets (network_*)
    // =========================================================================
    vm.register_builtin("network_create_socket", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->net().create_socket(a[0].as_int32())));
    });
    vm.register_builtin("network_create_socket_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->net().create_socket(a[0].as_int32(), a[1].as_int32())));
    });
    vm.register_builtin("network_create_server", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().create_server(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), false)));
    });
    vm.register_builtin("network_create_server_raw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().create_server(a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), true)));
    });
    vm.register_builtin("network_connect", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), false, false)));
    });
    vm.register_builtin("network_connect_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), false, true)));
    });
    vm.register_builtin("network_connect_raw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), true, false)));
    });
    vm.register_builtin("network_connect_raw_async", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(
            r->net().connect(a[0].as_int32(), a[1].to_gml_string(), a[2].as_int32(), true, true)));
    });

    auto reg_send_tcp = [&]<bool Raw>(const char* name) {
        vm.register_builtin(name, [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
            auto* r = rt(v);
            if (!r || n < 3u) return RValue::make_real(-1.0);
            const auto* bytes = r->files().buffer_raw_bytes(a[1].as_int32());
            if (!bytes) return RValue::make_real(-1.0);
            const std::size_t sz = std::min(bytes->size(), static_cast<std::size_t>(std::max(0, a[2].as_int32())));
            return RValue::make_real(static_cast<double>(
                r->net().send_packet(a[0].as_int32(), bytes->data(), sz, Raw)));
        });
    };
    reg_send_tcp.operator()<false>("network_send_packet");
    reg_send_tcp.operator()<true>("network_send_raw");

    auto reg_send_udp = [&]<bool Raw, bool Broadcast>(const char* name) {
        vm.register_builtin(name, [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
            auto* r = rt(v);
            const std::size_t min_n = Broadcast ? 4u : 5u;
            if (!r || n < min_n) return RValue::make_real(-1.0);
            const std::int32_t sock = a[0].as_int32();
            const std::string url = Broadcast ? "255.255.255.255" : a[1].to_gml_string();
            const int port = Broadcast ? a[1].as_int32() : a[2].as_int32();
            const std::int32_t buf_id = Broadcast ? a[2].as_int32() : a[3].as_int32();
            const int req_sz = Broadcast ? a[3].as_int32() : a[4].as_int32();
            const auto* bytes = r->files().buffer_raw_bytes(buf_id);
            if (!bytes) return RValue::make_real(-1.0);
            const std::size_t sz = std::min(bytes->size(), static_cast<std::size_t>(std::max(0, req_sz)));
            return RValue::make_real(static_cast<double>(
                r->net().send_udp(sock, url, port, bytes->data(), sz, Raw, Broadcast)));
        });
    };
    reg_send_udp.operator()<false, false>("network_send_udp");
    reg_send_udp.operator()<true, false>("network_send_udp_raw");
    reg_send_udp.operator()<false, true>("network_send_broadcast");

    vm.register_builtin("network_destroy", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->net().destroy_socket(a[0].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("network_resolve", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_string((r && n >= 1u) ? r->net().resolve(a[0].to_gml_string()) : "");
    });
    vm.register_builtin("network_set_config", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->net().set_config(a[0].as_int32(), a[1].as_int32());
        return RValue::make_undefined();
    });
    vm.register_builtin("network_set_timeout", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->net().set_timeout(a[0].as_int32(), a[1].as_int32(), a[2].as_int32());
        return RValue::make_undefined();
    });

    // URL helpers
    auto bi_url_open = [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (n >= 1u) NetManager::open_url(a[0].to_gml_string(), r ? r->is_headless() : true);
        return RValue::make_undefined();
    };
    vm.register_builtin("url_open", bi_url_open);
    vm.register_builtin("url_open_ext", bi_url_open);
    vm.register_builtin("url_open_full", bi_url_open);
    vm.register_builtin("url_get_domain", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("");
    });

    // =========================================================================
    // Extensions & Legacy External DLL FFI
    // =========================================================================
    vm.register_builtin("extension_exists", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_bool(r && n >= 1u && r->extensions().extension_exists(a[0].to_gml_string()));
    });
    vm.register_builtin("extension_get_string", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_string("");
        return RValue::make_string(r->extensions().extension_get_string(a[0].to_gml_string(), a[1].to_gml_string()));
    });
    vm.register_builtin("extension_get_option_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_undefined();
        const std::string s = r->extensions().extension_get_string(a[0].to_gml_string(), a[1].to_gml_string());
        return s.empty() ? RValue::make_undefined() : RValue::make_string(s);
    });
    vm.register_builtin("extension_get_option_count", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(0.0);
    });
    vm.register_builtin("extension_get_option_names", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_array(v.heap().alloc_array(0u, v.current_array_owner()));
    });
    vm.register_builtin("extension_get_options", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_object(v.heap().alloc_struct());
    });
    vm.register_builtin("extension_stubfunc_real", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_real(0.0);
    });
    vm.register_builtin("extension_stubfunc_string", [](Vm&, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        return RValue::make_string("");
    });

    vm.register_builtin("external_define", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        const std::string dll = a[0].to_gml_string();
        const std::string fn = a[1].to_gml_string();
        const int call_type = a[2].as_int32();
        const int ret_type = a[3].as_int32();
        const int num_args = std::clamp(a[4].as_int32(), 0, 16);
        std::vector<int> arg_types;
        for (int i = 0; i < num_args && static_cast<std::size_t>(5 + i) < n; ++i) {
            arg_types.push_back(a[static_cast<std::size_t>(5 + i)].as_int32());
        }
        return RValue::make_real(static_cast<double>(
            r->extensions().external_define(dll, fn, call_type, ret_type, arg_types)));
    });
    vm.register_builtin("external_call", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        return r->extensions().external_call(a[0].as_int32(), n > 1u ? (a + 1) : nullptr, n > 1u ? (n - 1u) : 0u);
    });
    vm.register_builtin("external_free", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->extensions().external_free(a[0].to_gml_string());
        return RValue::make_undefined();
    });
}

} // namespace gms
