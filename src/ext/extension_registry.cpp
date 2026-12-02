#include "ext/extension_registry.h"

#include "core/log.h"
#include "platform/vfs.h"
#include "runtime/game_runtime.h"

#include <filesystem>
#include <unordered_set>

#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#endif

namespace gms {

ExtensionRegistry::ExtensionRegistry() = default;
ExtensionRegistry::~ExtensionRegistry() { shutdown(); }

void ExtensionRegistry::register_shim(std::string name, ExtensionShimFn fn) {
    shims_[std::move(name)] = std::move(fn);
}

void* ExtensionRegistry::load_symbol(std::string_view dll_name, std::string_view sym_name) {
#if defined(__EMSCRIPTEN__)
    (void)dll_name; (void)sym_name;
    return nullptr;
#else
    if (!allow_native_ffi_ || dll_name.empty() || sym_name.empty()) return nullptr;
    const std::string key(dll_name);
    void* handle = nullptr;
    if (auto it = loaded_libs_.find(key); it != loaded_libs_.end()) {
        handle = it->second;
    } else {
#if defined(_WIN32)
        HMODULE mod = ::LoadLibraryA(key.c_str());
        handle = reinterpret_cast<void*>(mod);
#else
        handle = ::dlopen(key.c_str(), RTLD_LAZY);
#endif
        loaded_libs_[key] = handle;
        if (handle) {
            log_info("ext", log_format("Loaded native extension library: %s", key.c_str()));
        } else {
            log_warn("ext", log_format("Failed to load native extension library: %s", key.c_str()));
        }
    }
    if (!handle) return nullptr;
    const std::string sym(sym_name);
#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(reinterpret_cast<HMODULE>(handle), sym.c_str()));
#else
    return ::dlsym(handle, sym.c_str());
#endif
#endif
}

RValue ExtensionRegistry::invoke_native_proc(
    void* proc,
    int /*call_type*/,
    bool return_string,
    const std::vector<bool>& arg_is_string,
    const RValue* args,
    std::size_t argc) {
    if (!proc) return return_string ? RValue::make_string("") : RValue::make_real(0.0);

    // Common GM native extension ABI: 0..4 arguments of double or const char*, returning double or const char*.
    const std::size_t arity = arg_is_string.size();
    std::string sbuf[4];
    double dbuf[4]{};
    for (std::size_t i = 0; i < arity && i < 4u; ++i) {
        if (i < argc) {
            if (arg_is_string[i]) sbuf[i] = args[i].to_gml_string();
            else dbuf[i] = args[i].as_real();
        }
    }

    auto call_real = [&]() -> double {
        if (arity == 0u) return reinterpret_cast<double(*)()>(proc)();
        if (arity == 1u) {
            if (arg_is_string[0]) return reinterpret_cast<double(*)(const char*)>(proc)(sbuf[0].c_str());
            return reinterpret_cast<double(*)(double)>(proc)(dbuf[0]);
        }
        if (arity == 2u) {
            if (!arg_is_string[0] && !arg_is_string[1]) return reinterpret_cast<double(*)(double, double)>(proc)(dbuf[0], dbuf[1]);
            if (arg_is_string[0] && !arg_is_string[1]) return reinterpret_cast<double(*)(const char*, double)>(proc)(sbuf[0].c_str(), dbuf[1]);
            if (!arg_is_string[0] && arg_is_string[1]) return reinterpret_cast<double(*)(double, const char*)>(proc)(dbuf[0], sbuf[1].c_str());
            return reinterpret_cast<double(*)(const char*, const char*)>(proc)(sbuf[0].c_str(), sbuf[1].c_str());
        }
        if (arity == 3u && !arg_is_string[0] && !arg_is_string[1] && !arg_is_string[2]) {
            return reinterpret_cast<double(*)(double, double, double)>(proc)(dbuf[0], dbuf[1], dbuf[2]);
        }
        if (arity == 4u && !arg_is_string[0] && !arg_is_string[1] && !arg_is_string[2] && !arg_is_string[3]) {
            return reinterpret_cast<double(*)(double, double, double, double)>(proc)(dbuf[0], dbuf[1], dbuf[2], dbuf[3]);
        }
        return 0.0;
    };

    auto call_str = [&]() -> const char* {
        if (arity == 0u) return reinterpret_cast<const char*(*)()>(proc)();
        if (arity == 1u) {
            if (arg_is_string[0]) return reinterpret_cast<const char*(*)(const char*)>(proc)(sbuf[0].c_str());
            return reinterpret_cast<const char*(*)(double)>(proc)(dbuf[0]);
        }
        if (arity == 2u && arg_is_string[0] && arg_is_string[1]) {
            return reinterpret_cast<const char*(*)(const char*, const char*)>(proc)(sbuf[0].c_str(), sbuf[1].c_str());
        }
        return "";
    };

    if (return_string) {
        const char* res = call_str();
        return RValue::make_string(res ? res : "");
    }
    return RValue::make_real(call_real());
}

void ExtensionRegistry::init(const GameData& data, GameRuntime& rt, bool allow_native_ffi) {
    shutdown();
    data_ = &data;
    allow_native_ffi_ = allow_native_ffi;

    // Register built-in cross-platform extension shims first
    register_window_frame_shims(*this);

    // Collect existing GML script names so we never shadow a GML wrapper script
    std::unordered_set<std::string> script_names;
    for (const ScriptAsset& sc : data.scripts) {
        script_names.insert(sc.name);
        if (sc.name.starts_with("gml_Script_")) {
            script_names.insert(sc.name.substr(11u));
        }
    }

    Vm& vm = rt.vm();

    // Register any explicit shims directly into dispatch_map_ if not already a GML script
    for (const auto& [shim_name, shim_fn] : shims_) {
        if (script_names.contains(shim_name)) continue;
        dispatch_map_[shim_name] = shim_fn;
    }

    // Resolve game directory for optional native FFI DLL lookup
    std::filesystem::path game_dir;
    if (rt.vfs()) {
        game_dir = rt.vfs()->bundle_root();
    }

    for (const ExtensionAsset& ext : data.extensions) {
        for (const ExtensionFile& file : ext.files) {
            if (file.kind == 2u) continue; // GML extension file (compiled into CODE/SCPT)
            std::string dll_path = file.filename;
            if (!game_dir.empty() && !dll_path.empty()) {
                const auto candidate = game_dir / dll_path;
                if (std::filesystem::exists(candidate)) {
                    dll_path = candidate.string();
                }
            }

            for (const ExtensionFunction& fn : file.functions) {
                if (fn.name.empty() || script_names.contains(fn.name)) continue;

                // 1. Check built-in cross-platform shim
                if (dispatch_map_.contains(fn.name)) continue;
                if (!fn.ext_name.empty() && shims_.contains(fn.ext_name)) {
                    dispatch_map_[fn.name] = shims_.at(fn.ext_name);
                    continue;
                }

                // 2. Opt-in native FFI
                const bool ret_is_str = (fn.return_type == 1u);
                std::vector<bool> arg_is_str;
                arg_is_str.reserve(fn.arg_types.size());
                for (std::uint32_t at : fn.arg_types) arg_is_str.push_back(at == 1u);

                void* proc = nullptr;
                if (allow_native_ffi_ && !dll_path.empty()) {
                    proc = load_symbol(dll_path, fn.ext_name.empty() ? fn.name : fn.ext_name);
                }

                if (proc) {
                    dispatch_map_[fn.name] = [proc, ret_is_str, arg_is_str](
                        GameRuntime&, const RValue* a, std::size_t n) -> RValue {
                        return invoke_native_proc(proc, 0, ret_is_str, arg_is_str, a, n);
                    };
                    continue;
                }

                // 3. Safe typed stub with one-time log
                const std::string ext_label = ext.name;
                const std::string fn_label = fn.name;
                dispatch_map_[fn.name] = [this, ext_label, fn_label, ret_is_str](
                    GameRuntime&, const RValue*, std::size_t) -> RValue {
                    if (logged_stubs_.insert(fn_label).second) {
                        log_info("ext", log_format("Extension stub '%s::%s' -> returning %s",
                            ext_label.c_str(), fn_label.c_str(), ret_is_str ? "\"\"" : "0"));
                    }
                    return ret_is_str ? RValue::make_string("") : RValue::make_real(0.0);
                };
            }
        }
    }

    vm.set_extension_fallback([this, &rt](
        std::string_view name, YYObjectBase*, YYObjectBase*,
        const RValue* args, std::size_t argc, RValue& out) -> bool {
        return try_invoke(name, rt, args, argc, out);
    });
}

bool ExtensionRegistry::try_invoke(
    std::string_view name,
    GameRuntime& rt,
    const RValue* args,
    std::size_t argc,
    RValue& out) {
    const auto it = dispatch_map_.find(std::string(name));
    if (it == dispatch_map_.end() || !it->second) return false;
    out = it->second(rt, args, argc);
    return true;
}

void ExtensionRegistry::shutdown() {
#if !defined(__EMSCRIPTEN__)
    for (auto& [k, handle] : loaded_libs_) {
        if (!handle) continue;
#if defined(_WIN32)
        ::FreeLibrary(reinterpret_cast<HMODULE>(handle));
#else
        ::dlclose(handle);
#endif
    }
#endif
    loaded_libs_.clear();
    externals_.clear();
    shims_.clear();
    dispatch_map_.clear();
    logged_stubs_.clear();
    data_ = nullptr;
    next_external_id_ = 1;
}

bool ExtensionRegistry::extension_exists(std::string_view name) const noexcept {
    if (!data_) return false;
    for (const ExtensionAsset& ext : data_->extensions) {
        if (ext.name == name) return true;
    }
    return false;
}

std::string ExtensionRegistry::extension_get_string(std::string_view ext_name, std::string_view key) const {
    if (!data_) return {};
    for (const ExtensionAsset& ext : data_->extensions) {
        if (ext.name == ext_name) {
            if (key == "version") return ext.version;
            if (key == "name") return ext.name;
            if (key == "classname") return ext.class_name;
        }
    }
    return {};
}

std::vector<std::string> ExtensionRegistry::extension_names() const {
    std::vector<std::string> out;
    if (!data_) return out;
    out.reserve(data_->extensions.size());
    for (const ExtensionAsset& ext : data_->extensions) out.push_back(ext.name);
    return out;
}

std::int32_t ExtensionRegistry::external_define(
    std::string_view dll_name,
    std::string_view fn_name,
    int call_type,
    int return_type,
    const std::vector<int>& arg_types) {
    const std::int32_t id = next_external_id_++;
    ExternalDef def{};
    def.dll_name = std::string(dll_name);
    def.fn_name = std::string(fn_name);
    def.call_type = call_type;
    def.return_type = return_type;
    def.arg_types = arg_types;
    if (allow_native_ffi_) {
        def.proc = load_symbol(dll_name, fn_name);
    }
    externals_.emplace(id, std::move(def));
    return id;
}

RValue ExtensionRegistry::external_call(std::int32_t id, const RValue* args, std::size_t argc) {
    auto it = externals_.find(id);
    if (it == externals_.end()) return RValue::make_real(0.0);
    const ExternalDef& def = it->second;
    const bool ret_str = (def.return_type == 1);
    if (def.proc) {
        std::vector<bool> arg_str;
        arg_str.reserve(def.arg_types.size());
        for (int t : def.arg_types) arg_str.push_back(t == 1);
        return invoke_native_proc(def.proc, def.call_type, ret_str, arg_str, args, argc);
    }
    return ret_str ? RValue::make_string("") : RValue::make_real(0.0);
}

void ExtensionRegistry::external_free(std::string_view dll_name) {
    const std::string key(dll_name);
#if !defined(__EMSCRIPTEN__)
    if (auto it = loaded_libs_.find(key); it != loaded_libs_.end()) {
        if (it->second) {
#if defined(_WIN32)
            ::FreeLibrary(reinterpret_cast<HMODULE>(it->second));
#else
            ::dlclose(it->second);
#endif
        }
        loaded_libs_.erase(it);
    }
#endif
    for (auto& [id, def] : externals_) {
        if (def.dll_name == key) def.proc = nullptr;
    }
}

} // namespace gms
