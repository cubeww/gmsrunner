#pragma once

#include "vm/rvalue.h"
#include "wad/game_data.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gms {

class GameRuntime;

using ExtensionShimFn = std::function<RValue(GameRuntime&, const RValue*, std::size_t)>;

// Manages WAD EXTN extension functions:
// 1. Cross-platform built-in shims (e.g. window_frame for Sword of AlterKnight)
// 2. Opt-in native DLL/SO FFI (--allow-native-extensions, disabled by default)
// 3. Safe typed stubbing (real 0.0 / string "") with one-time diagnostic log
class ExtensionRegistry {
public:
    ExtensionRegistry();
    ~ExtensionRegistry();

    ExtensionRegistry(const ExtensionRegistry&) = delete;
    ExtensionRegistry& operator=(const ExtensionRegistry&) = delete;

    void init(const GameData& data, GameRuntime& rt, bool allow_native_ffi);
    void shutdown();

    void register_shim(std::string name, ExtensionShimFn fn);
    bool try_invoke(
        std::string_view name,
        GameRuntime& rt,
        const RValue* args,
        std::size_t argc,
        RValue& out);

    [[nodiscard]] bool extension_exists(std::string_view name) const noexcept;
    [[nodiscard]] std::string extension_get_string(std::string_view ext_name, std::string_view key) const;
    [[nodiscard]] std::vector<std::string> extension_names() const;

    // Legacy GM external_define / external_call / external_free
    std::int32_t external_define(
        std::string_view dll_name,
        std::string_view fn_name,
        int call_type,
        int return_type,
        const std::vector<int>& arg_types);
    RValue external_call(std::int32_t id, const RValue* args, std::size_t argc);
    void external_free(std::string_view dll_name);

    [[nodiscard]] bool native_ffi_allowed() const noexcept { return allow_native_ffi_; }

private:
    struct NativeLibHandle;
    struct ExternalDef {
        std::string dll_name;
        std::string fn_name;
        int call_type = 0;   // 0=cdecl, 1=stdcall
        int return_type = 0; // 0=real, 1=string (GM ty_real=0, ty_string=1)
        std::vector<int> arg_types;
        void* proc = nullptr;
    };

    void* load_symbol(std::string_view dll_name, std::string_view sym_name);
    static RValue invoke_native_proc(
        void* proc,
        int call_type,
        bool return_string,
        const std::vector<bool>& arg_is_string,
        const RValue* args,
        std::size_t argc);

    const GameData* data_ = nullptr;
    bool allow_native_ffi_ = false;
    std::unordered_map<std::string, ExtensionShimFn> shims_;
    std::unordered_map<std::string, ExtensionShimFn> dispatch_map_;
    std::unordered_map<std::string, void*> loaded_libs_;
    std::unordered_map<std::int32_t, ExternalDef> externals_;
    std::unordered_set<std::string> logged_stubs_;
    std::int32_t next_external_id_ = 1;
};

void register_window_frame_shims(ExtensionRegistry& registry);

} // namespace gms
