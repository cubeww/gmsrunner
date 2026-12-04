#include "apps/graphical_loop.h"
#include "core/log.h"
#include "gfx/gl_state.h"
#include "gfx/renderer.h"
#include "platform/sdl_host.h"
#include "platform/vfs.h"
#include "runtime/game_runtime.h"
#include "runtime/input_state.h"
#include "wad/wad_loader.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace {

struct DesktopArgs {
    std::string bundle_path;
    std::string replay_path;
    std::string screenshot_path;
    std::uint64_t max_frames = 0;
    std::optional<std::uint64_t> screenshot_frame;
    int width = 0;
    int height = 0;
    bool no_audio = false;
    bool no_vsync = false;
    bool allow_native_extensions = false;
    bool show_help = false;
};

void print_usage() {
    std::printf(
        "gmsrunner - Cross-platform GameMaker Studio VM runner\n"
        "\n"
        "Usage:\n"
        "  gmsrunner [path-to-bundle-or-data.win] [options]\n"
        "\n"
        "Options:\n"
        "  --frames <N>               Run exactly N frames and exit\n"
        "  --width <W>                Override initial window width\n"
        "  --height <H>               Override initial window height\n"
        "  --replay <file.json>       Replay Butterscotch-format gameplay.json input\n"
        "  --screenshot <out.png>     Save the application surface FBO to PNG\n"
        "  --screenshot-frame <N>     Frame index to capture screenshot (default: last frame)\n"
        "  --no-audio                 Disable audio device output\n"
        "  --no-vsync                 Disable VSync (useful for fast replay verification)\n"
        "  --allow-native-extensions  Enable opt-in native DLL/SO FFI extension loading\n"
        "  --verbose                  Enable debug logging\n"
        "  -h, --help                 Show this help text\n");
}

DesktopArgs parse_args(int argc, char** argv) {
    DesktopArgs args{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            args.show_help = true;
        } else if (arg == "--frames" && i + 1 < argc) {
            args.max_frames = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (arg == "--width" && i + 1 < argc) {
            args.width = std::atoi(argv[++i]);
        } else if (arg == "--height" && i + 1 < argc) {
            args.height = std::atoi(argv[++i]);
        } else if (arg == "--replay" && i + 1 < argc) {
            args.replay_path = argv[++i];
        } else if (arg == "--screenshot" && i + 1 < argc) {
            args.screenshot_path = argv[++i];
        } else if (arg == "--screenshot-frame" && i + 1 < argc) {
            args.screenshot_frame = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        } else if (arg == "--no-audio") {
            args.no_audio = true;
        } else if (arg == "--no-vsync") {
            args.no_vsync = true;
        } else if (arg == "--allow-native-extensions") {
            args.allow_native_extensions = true;
        } else if (arg == "--verbose") {
            gms::set_log_level(gms::LogLevel::Debug);
        } else if (!arg.starts_with("--") && args.bundle_path.empty()) {
            args.bundle_path = std::string(arg);
        }
    }
    return args;
}

void compute_initial_window_size(const gms::GameData& data, int& out_w, int& out_h) {
    // Match GameMaker's initial window sizing: first room views port union, or first room size, or GEN8 default.
    std::int32_t first_room = -1;
    if (!data.gen8.room_order.empty()) {
        first_room = static_cast<std::int32_t>(data.gen8.room_order[0]);
    } else if (!data.rooms.empty()) {
        first_room = 0;
    }

    if (first_room >= 0 && static_cast<std::size_t>(first_room) < data.rooms.size()) {
        const auto& rm = data.rooms[static_cast<std::size_t>(first_room)];
        if ((rm.flags & 1u) != 0u) {
            int max_x = 0;
            int max_y = 0;
            for (const auto& v : rm.views) {
                if (v.enabled) {
                    max_x = std::max(max_x, v.port_x + v.port_w);
                    max_y = std::max(max_y, v.port_y + v.port_h);
                }
            }
            if (max_x > 0 && max_y > 0) {
                out_w = max_x;
                out_h = max_y;
                return;
            }
        }
        if (rm.width > 0 && rm.height > 0) {
            out_w = static_cast<int>(rm.width);
            out_h = static_cast<int>(rm.height);
            return;
        }
    }

    out_w = (data.gen8.default_window_width > 0u) ? static_cast<int>(data.gen8.default_window_width) : 640;
    out_h = (data.gen8.default_window_height > 0u) ? static_cast<int>(data.gen8.default_window_height) : 480;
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

} // namespace

int main(int argc, char** argv) {
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    using namespace gms;

    const DesktopArgs args = parse_args(argc, argv);
    if (args.show_help) {
        print_usage();
        return 0;
    }

    // No bundle specified: retain Phase 0 bring-up GL clear pulse fallback.
    if (args.bundle_path.empty()) {
        WindowConfig config{};
        config.title = "gmsrunner";
        config.width = (args.width > 0) ? args.width : 960;
        config.height = (args.height > 0) ? args.height : 540;
        config.vsync = !args.no_vsync;
        config.escape_quits = true;

        SdlHost host;
        if (const Status s = host.initialize(config); !s) {
            log_error("app", s.error().message);
            return 1;
        }

        GLStateCache gl;
        const GLContextInfo info = gl.query_context_info();
        log_info("gfx", log_format("GL Vendor:   %s", info.vendor.c_str()));
        log_info("gfx", log_format("GL Renderer: %s", info.renderer.c_str()));
        log_info("gfx", log_format("GL Version:  %s", info.version.c_str()));
        log_info("gfx", log_format("GLSL:        %s", info.glsl_version.c_str()));
        log_info("gfx", log_format("Max Tex:     %d", info.max_texture_size));

        host.run_loop(
            [&gl](const FrameInfo& frame) -> bool {
                gl.set_viewport(0, 0, frame.drawable_width, frame.drawable_height);
                const float pulse = 0.5f + 0.5f * static_cast<float>(std::sin(frame.elapsed_seconds * 1.5));
                gl.set_clear_color(0.08f, 0.10f + 0.08f * pulse, 0.16f + 0.10f * pulse, 1.0f);
                gl.clear(true, false, false);
                return true;
            },
            args.max_frames);

        host.shutdown();
        return 0;
    }

    // Load game bundle
    VirtualFileSystem vfs;
    if (const Status s = vfs.mount_bundle(path_from_utf8(args.bundle_path)); !s) {
        log_error("app", s.error().message);
        return 1;
    }

    const auto loaded = load_game_data(vfs);
    if (!loaded) {
        log_error("app", loaded.error().message);
        return 1;
    }
    const GameData& data = loaded.value();
    log_info("app", log_format("Loaded %s (%s)", data.source_name.c_str(), data.profile.summary().c_str()));

    if (const Status s = vfs.mount_desktop_save_dir(data.gen8.game_name, data.source_name, data.gen8.uses_roaming_save_dir()); !s) {
        log_warn("vfs", s.error().message);
    }

    std::optional<InputReplay> replay;
    if (!args.replay_path.empty()) {
        auto rep = InputReplay::load_json(path_from_utf8(args.replay_path));
        if (!rep) {
            log_error("app", rep.error().message);
            return 1;
        }
        log_info(
            "app",
            log_format(
                "Loaded replay '%s' (max_frame=%llu, active_frames=%zu)",
                args.replay_path.c_str(),
                static_cast<unsigned long long>(rep.value().max_frame),
                rep.value().frames.size()));
        replay = std::move(rep.value());
    }

    int init_w = 640;
    int init_h = 480;
    compute_initial_window_size(data, init_w, init_h);
    if (args.width > 0) init_w = args.width;
    if (args.height > 0) init_h = args.height;

    WindowConfig win_cfg{};
    if (!data.gen8.display_name.empty()) {
        win_cfg.title = data.gen8.display_name;
    } else if (!data.gen8.game_name.empty()) {
        win_cfg.title = data.gen8.game_name;
    } else {
        win_cfg.title = "gmsrunner";
    }
    win_cfg.width = init_w;
    win_cfg.height = init_h;
    win_cfg.resizable = true;
    win_cfg.vsync = !args.no_vsync;
    win_cfg.escape_quits = false;
    win_cfg.target_fps = (data.gen8.game_speed_fps > 0.0f) ? static_cast<double>(data.gen8.game_speed_fps) : 60.0;

    SdlHost host;
    if (const Status s = host.initialize(win_cfg); !s) {
        log_error("app", s.error().message);
        return 1;
    }

    GLStateCache gl_info_cache;
    const GLContextInfo gl_info = gl_info_cache.query_context_info();
    log_info("gfx", log_format("GL: %s | %s", gl_info.version.c_str(), gl_info.renderer.c_str()));

    Renderer renderer;
    if (const Status s = renderer.init(data); !s) {
        log_error("gfx", s.error().message);
        host.shutdown();
        return 1;
    }

    GameRuntime runtime;
    RuntimeConfig rt_cfg{};
    rt_cfg.headless = false;
    rt_cfg.enable_audio_device = !args.no_audio;
    rt_cfg.allow_native_extensions = args.allow_native_extensions;
    if (const Status s = runtime.init(data, &renderer, rt_cfg, &vfs); !s) {
        log_error("runtime", s.error().message);
        renderer.shutdown();
        host.shutdown();
        return 1;
    }

    HostWindowBridge bridge{};
    bridge.show_dialog = [&host](const DialogRequest& request) { return host.show_dialog(request); };
    bridge.begin_dialog = [&host](const DialogRequest& request) { return host.begin_dialog(request); };
    bridge.set_caption = [&host](const std::string& cap) { host.set_window_title(cap); };
    bridge.set_size = [&host](int w, int h) { host.set_window_size(w, h); };
    bridge.set_position = [&host](int x, int y) { host.set_window_position(x, y); };
    bridge.center = [&host]() { host.center_window(); };
    bridge.set_fullscreen = [&host](bool fs) { host.set_fullscreen(fs); };
    bridge.is_fullscreen = [&host]() { return host.is_fullscreen(); };
    bridge.get_width = [&host]() { return host.window_width(); };
    bridge.get_height = [&host]() { return host.window_height(); };
    bridge.get_x = [&host]() { return host.window_x(); };
    bridge.get_y = [&host]() { return host.window_y(); };
    bridge.has_focus = [&host]() { return host.has_focus(); };
    bridge.set_cursor_visible = [&host](bool vis) { host.set_cursor_visible(vis); };
    bridge.has_clipboard = [&host]() { return host.has_clipboard_text(); };
    bridge.get_clipboard = [&host]() { return host.get_clipboard_text(); };
    bridge.set_clipboard = [&host](const std::string& txt) { host.set_clipboard_text(txt); };
    bridge.set_gamepad_vibration = [&host](int slot, float l, float r) { host.set_gamepad_vibration(slot, l, r); };
    runtime.set_window_bridge(std::move(bridge));

    host.set_event_callback([&runtime](const HostEvent& ev) {
        forward_host_event(ev, runtime.input());
    });

    if (const Status s = runtime.start_game(); !s) {
        log_error("runtime", s.error().message);
        runtime.shutdown();
        renderer.shutdown();
        host.shutdown();
        return 1;
    }

    std::uint64_t effective_max_frames = args.max_frames;
    if (effective_max_frames == 0u && replay.has_value()) {
        effective_max_frames = replay->max_frame + 1u;
    }

    const bool deterministic_step_mode = replay.has_value() || effective_max_frames > 0u;
    std::optional<std::uint64_t> target_screenshot_frame = args.screenshot_frame;
    if (!target_screenshot_frame && effective_max_frames > 0) {
        target_screenshot_frame = effective_max_frames - 1;
    }

    bool screenshot_saved = false;
    bool runtime_failed = false;
    double step_accumulator = 0.0;
    std::uint64_t total_steps = 0;
    const auto save_screenshot = [&]() -> Status {
        const Status status = renderer.save_app_surface_png(path_from_utf8(args.screenshot_path));
        if (status) {
            screenshot_saved = true;
            log_info("gfx", log_format("Saved screenshot to %s", args.screenshot_path.c_str()));
        }
        return status;
    };
    const std::function<Status()> after_step = [&]() -> Status {
        const std::uint64_t completed_frame = total_steps++;
        if (!args.screenshot_path.empty() && target_screenshot_frame == completed_frame &&
            renderer.app_surface_width() > 0) {
            return save_screenshot();
        }
        return Status::ok_result();
    };

    // Automated captures can omit intermediate window swaps, but still run
    // the same input, Step and Draw code on every frame of the replay.
    const bool fast_forward = replay.has_value() && args.no_vsync && !args.screenshot_path.empty();
    std::array<GamepadPollState, SdlHost::kMaxGamepads> gp_poll{};
    host.run_loop(
        [&](const FrameInfo& frame) -> bool {
            host.poll_gamepads(gp_poll);
            for (std::size_t s = 0; s < SdlHost::kMaxGamepads; ++s) {
                runtime.input().update_gamepad_slot(s, gp_poll[s].connected, gp_poll[s].description, gp_poll[s].button_values, gp_poll[s].axes);
            }
            if (replay) {
                const auto it = replay->frames.find(total_steps);
                if (it != replay->frames.end()) runtime.input().apply_replay_frame(it->second);
            }
            const Status s = run_graphical_tick(
                runtime, renderer, frame, step_accumulator, deterministic_step_mode, after_step);
            if (!s) {
                log_error("app", s.error().message);
                runtime_failed = true;
                return false;
            }
            return !runtime.is_game_ended();
        },
        effective_max_frames, fast_forward);

    if (!runtime_failed && !args.screenshot_path.empty() && !screenshot_saved) {
        if (const Status s = save_screenshot(); !s) {
            log_error("gfx", s.error().message);
            runtime_failed = true;
        }
    }

    if (deterministic_step_mode) {
        const std::int32_t room_idx = runtime.vm().current_room();
        const char* room_name =
            (room_idx >= 0 && static_cast<std::size_t>(room_idx) < data.rooms.size())
                ? data.rooms[static_cast<std::size_t>(room_idx)].name.c_str()
                : "<none>";
        log_info(
            "app",
            log_format(
                "Run finished: steps=%llu room=%d (%s) game_ended=%s",
                static_cast<unsigned long long>(total_steps),
                room_idx,
                room_name,
                runtime.is_game_ended() ? "true" : "false"));
    }

    if (!runtime_failed) {
        if (const Status s = runtime.end_game(); !s) {
            log_error("runtime", s.error().message);
            runtime_failed = true;
        }
    }
    runtime.shutdown();
    renderer.shutdown();
    host.shutdown();
    return runtime_failed ? 1 : 0;
}
