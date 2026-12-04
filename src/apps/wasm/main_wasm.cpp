#include "apps/graphical_loop.h"
#include "core/log.h"
#include "gfx/gl_state.h"
#include "gfx/renderer.h"
#include "platform/sdl_host.h"
#include "platform/vfs.h"
#include "runtime/game_runtime.h"
#include "wad/wad_loader.h"

#include <SDL3/SDL_events.h>
#include <emscripten/emscripten.h>

#include <cmath>
#include <filesystem>
#include <memory>
#include <string>

namespace {

// Persisted across emscripten_set_main_loop_arg ticks.
struct WasmRuntimeState {
    gms::SdlHost host;
    gms::GLStateCache gl;
    gms::VirtualFileSystem vfs;
    gms::GameData game_data;
    gms::Renderer renderer;
    gms::GameRuntime runtime;
    bool game_loaded = false;
    double step_accumulator = 0.0;
};

std::unique_ptr<WasmRuntimeState> g_state;

EM_JS(void, populate_save_area, (const char* path), {
    const root = UTF8ToString(path);
    let mounted = false;
    const ready = (error) => {
        if (error) {
            if (mounted) FS.unmount(root);
            console.warn("Persistent storage unavailable, using temporary game saves.", error);
        }
        _gms_start_loaded_game();
    };
    try {
        const saveRoot = FS.mount(IDBFS, { autoPersist: true }, root);
        mounted = true;
        // An ofstream can truncate an existing save without issuing a write.
        // IDBFS reconciles by mtime and normally queues persistence on close
        // only for files whose write operation ran.
        const setattr = saveRoot.node_ops.setattr;
        saveRoot.node_ops.setattr = (node, attr) => {
            if (attr.size !== undefined) attr.mtime = Math.max(Date.now(), Number(node.mtime) + 1);
            setattr(node, attr);
            if (attr.size !== undefined) IDBFS.queuePersist(saveRoot.mount);
        };
        FS.syncfs(true, ready);
    } catch (error) {
        ready(error);
    }
});

// SDL delivers the browser's unload notification synchronously. There may
// never be another tick in which to poll it.
void finish_game(WasmRuntimeState& state) {
    if (!state.game_loaded) return;
    state.game_loaded = false;
    if (const gms::Status s = state.runtime.end_game(); !s) {
        gms::log_error("wasm", s.error().message);
    }
}

bool SDLCALL watch_game_exit(void* userdata, SDL_Event* event) {
    if (event->type == SDL_EVENT_TERMINATING || event->type == SDL_EVENT_QUIT) {
        finish_game(*static_cast<WasmRuntimeState*>(userdata));
    }
    return true;
}

void forward_host_event(const gms::HostEvent& ev, gms::InputState& input) {
    switch (ev.type) {
        case gms::HostEventType::KeyDown:
            input.on_key_down(ev.keycode, ev.repeat, ev.specific_vk);
            break;
        case gms::HostEventType::KeyUp:
            input.on_key_up(ev.keycode, ev.specific_vk);
            break;
        case gms::HostEventType::TextInput:
            input.on_text_input(ev.text);
            break;
        case gms::HostEventType::MouseMove:
            input.on_mouse_move(ev.mouse_x, ev.mouse_y);
            break;
        case gms::HostEventType::MouseButtonDown:
            input.on_mouse_move(ev.mouse_x, ev.mouse_y);
            input.on_mouse_button_down(ev.mouse_button);
            break;
        case gms::HostEventType::MouseButtonUp:
            input.on_mouse_move(ev.mouse_x, ev.mouse_y);
            input.on_mouse_button_up(ev.mouse_button);
            break;
        case gms::HostEventType::MouseWheel:
            input.on_mouse_wheel(ev.wheel_y);
            break;
    }
}

void load_preloaded_game(WasmRuntimeState& state, const char* path_arg) {
    using namespace gms;

    std::filesystem::path candidate;
    if (path_arg != nullptr && path_arg[0] != '\0') {
        candidate = path_from_utf8(path_arg);
    } else if (std::filesystem::exists("/game/data.win")) {
        candidate = "/game/data.win";
    } else if (std::filesystem::exists("/game/game.unx")) {
        candidate = "/game/game.unx";
    } else if (std::filesystem::exists("/game/game.ios")) {
        candidate = "/game/game.ios";
    } else {
        return;
    }

    if (const Status s = state.vfs.mount_bundle(candidate); !s) {
        log_error("wasm", s.error().message);
        return;
    }
    auto loaded = load_game_data(state.vfs);
    if (!loaded) {
        log_error("wasm", loaded.error().message);
        return;
    }
    state.game_data = std::move(loaded.value());

    // The IDBFS mount point is also the database name. Separate mounts keep
    // games on the same origin from reconciling each other's saves.
    const Gen8Info& info = state.game_data.gen8;
    std::string root = "/save/" + std::to_string(info.game_id) + "-";
    const std::string& name = info.game_name.empty() ? state.game_data.source_name : info.game_name;
    constexpr char hex[] = "0123456789abcdef";
    for (char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        root.push_back(hex[byte >> 4]);
        root.push_back(hex[byte & 15]);
    }
    if (const Status s = state.vfs.mount_save_dir(path_from_utf8(root)); !s) {
        log_error("wasm", s.error().message);
        return;
    }
    populate_save_area(root.c_str());
}

bool start_loaded_game(WasmRuntimeState& state) {
    using namespace gms;

    if (const Status s = state.renderer.init(state.game_data); !s) {
        log_error("wasm", s.error().message);
        return false;
    }

    RuntimeConfig cfg{};
    cfg.headless = false;
    cfg.enable_audio_device = true;
    if (const Status s = state.runtime.init(state.game_data, &state.renderer, cfg, &state.vfs); !s) {
        log_error("wasm", s.error().message);
        return false;
    }

    HostWindowBridge bridge{};
    bridge.show_dialog = [&state](const DialogRequest& request) { return state.host.show_dialog(request); };
    bridge.begin_dialog = [&state](const DialogRequest& request) { return state.host.begin_dialog(request); };
    bridge.set_caption = [&state](const std::string& cap) { state.host.set_window_title(cap); };
    bridge.set_size = [&state](int w, int h) { state.host.set_window_size(w, h); };
    bridge.set_position = [&state](int x, int y) { state.host.set_window_position(x, y); };
    bridge.center = [&state]() { state.host.center_window(); };
    bridge.set_fullscreen = [&state](bool fs) { state.host.set_fullscreen(fs); };
    bridge.is_fullscreen = [&state]() { return state.host.is_fullscreen(); };
    bridge.get_width = [&state]() { return state.host.window_width(); };
    bridge.get_height = [&state]() { return state.host.window_height(); };
    bridge.get_x = [&state]() { return state.host.window_x(); };
    bridge.get_y = [&state]() { return state.host.window_y(); };
    bridge.has_focus = [&state]() { return state.host.has_focus(); };
    bridge.set_cursor_visible = [&state](bool vis) { state.host.set_cursor_visible(vis); };
    bridge.has_clipboard = [&state]() { return state.host.has_clipboard_text(); };
    bridge.get_clipboard = [&state]() { return state.host.get_clipboard_text(); };
    bridge.set_clipboard = [&state](const std::string& txt) { state.host.set_clipboard_text(txt); };
    bridge.set_gamepad_vibration = [&state](int slot, float l, float r) { state.host.set_gamepad_vibration(slot, l, r); };
    state.runtime.set_window_bridge(std::move(bridge));

    state.host.set_event_callback([&state](const HostEvent& ev) {
        forward_host_event(ev, state.runtime.input());
    });

    if (const Status s = state.runtime.start_game(); !s) {
        log_error("wasm", s.error().message);
        return false;
    }

    state.game_loaded = true;
    log_info("wasm", log_format("Started game: %s", state.game_data.gen8.game_name.c_str()));
    return true;
}

} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void gms_start_loaded_game() {
    if (start_loaded_game(*g_state)) {
        SDL_AddEventWatch(watch_game_exit, g_state.get());
    }
}

int main(int argc, char** argv) {
    using namespace gms;

    g_state = std::make_unique<WasmRuntimeState>();

    WindowConfig config{};
    config.title = "gmsrunner (WebAssembly)";
    config.width = 960;
    config.height = 540;
    config.resizable = true;
    config.escape_quits = false;

    if (const Status s = g_state->host.initialize(config); !s) {
        log_error("wasm", s.error().message);
        return 1;
    }

    const GLContextInfo info = g_state->gl.query_context_info();
    log_info("gfx", log_format("GL Vendor:   %s", info.vendor.c_str()));
    log_info("gfx", log_format("GL Renderer: %s", info.renderer.c_str()));
    log_info("gfx", log_format("GL Version:  %s", info.version.c_str()));
    log_info("gfx", log_format("GLSL:        %s", info.glsl_version.c_str()));

    const char* path_arg = (argc >= 2) ? argv[1] : nullptr;
    load_preloaded_game(*g_state, path_arg);

    g_state->host.run_loop([](const FrameInfo& frame) -> bool {
        auto& st = *g_state;
        if (!st.game_loaded) {
            st.gl.set_viewport(0, 0, frame.drawable_width, frame.drawable_height);
            const float pulse = 0.5f + 0.5f * static_cast<float>(std::sin(frame.elapsed_seconds * 1.5));
            st.gl.set_clear_color(0.08f, 0.10f + 0.08f * pulse, 0.16f + 0.10f * pulse, 1.0f);
            st.gl.clear(true, false, false);
            return true;
        }

        std::array<GamepadPollState, SdlHost::kMaxGamepads> gp_poll{};
        st.host.poll_gamepads(gp_poll);
        for (std::size_t s = 0; s < SdlHost::kMaxGamepads; ++s) {
            st.runtime.input().update_gamepad_slot(s, gp_poll[s].connected, gp_poll[s].description, gp_poll[s].button_values, gp_poll[s].axes);
        }

        if (const Status s = run_graphical_tick(st.runtime, st.renderer, frame, st.step_accumulator, false); !s) {
            log_error("wasm", s.error().message);
            st.game_loaded = false;
            return false;
        }
        if (st.runtime.is_game_ended()) {
            finish_game(st);
            return false;
        }
        return true;
    });

    return 0;
}
