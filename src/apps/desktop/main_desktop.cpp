#include "core/log.h"
#include "gfx/gl_state.h"
#include "gfx/renderer_2d.h"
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
        "  --frames <N>            Run exactly N frames and exit\n"
        "  --width <W>             Override initial window width\n"
        "  --height <H>            Override initial window height\n"
        "  --replay <file.json>    Replay Butterscotch-format gameplay.json input\n"
        "  --screenshot <out.png>  Save the application surface FBO to PNG\n"
        "  --screenshot-frame <N>  Frame index to capture screenshot (default: last frame)\n"
        "  --no-audio              Disable audio device output\n"
        "  --no-vsync              Disable VSync (useful for fast replay verification)\n"
        "  --verbose               Enable debug logging\n"
        "  -h, --help              Show this help text\n");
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
            input.on_key_down(ev.keycode, ev.repeat);
            break;
        case gms::HostEventType::KeyUp:
            input.on_key_up(ev.keycode);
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

    Renderer2D renderer;
    if (const Status s = renderer.init(data); !s) {
        log_error("gfx", s.error().message);
        host.shutdown();
        return 1;
    }

    GameRuntime runtime;
    RuntimeConfig rt_cfg{};
    rt_cfg.headless = false;
    rt_cfg.enable_audio_device = !args.no_audio;
    if (const Status s = runtime.init(data, &renderer, rt_cfg); !s) {
        log_error("runtime", s.error().message);
        renderer.shutdown();
        host.shutdown();
        return 1;
    }

    HostWindowBridge bridge{};
    bridge.set_caption = [&host](const std::string& cap) { host.set_window_title(cap); };
    bridge.set_size = [&host](int w, int h) { host.set_window_size(w, h); };
    bridge.set_fullscreen = [&host](bool fs) { host.set_fullscreen(fs); };
    bridge.is_fullscreen = [&host]() { return host.is_fullscreen(); };
    bridge.get_width = [&host]() { return host.window_width(); };
    bridge.get_height = [&host]() { return host.window_height(); };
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
    std::uint64_t target_screenshot_frame = 0u;
    if (args.screenshot_frame.has_value()) {
        target_screenshot_frame = args.screenshot_frame.value();
    } else if (effective_max_frames > 0u) {
        target_screenshot_frame = effective_max_frames - 1u;
    }

    bool screenshot_saved = false;
    bool runtime_failed = false;
    double step_accumulator = 0.0;
    std::uint64_t total_steps = 0u;

    // Fast-forward replay when running automated capture (--replay + --no-vsync + --screenshot)
    // to avoid DWM 60Hz SwapBuffers throttling over multi-thousand-frame replays.
    if (replay.has_value() && args.no_vsync && !args.screenshot_path.empty() &&
        target_screenshot_frame > 0u) {
        const double fixed_dt = 1.0 / std::max(1.0, runtime.target_fps());
        for (std::uint64_t f = 0; f < target_screenshot_frame && !runtime.is_game_ended(); ++f) {
            if (const auto it = replay->frames.find(f); it != replay->frames.end()) {
                runtime.input().apply_replay_frame(it->second);
            }
            if (const Status s = runtime.step_frame(fixed_dt); !s) {
                log_error("runtime", s.error().message);
                runtime_failed = true;
                break;
            }
            ++total_steps;
        }
        if (!runtime_failed && !runtime.is_game_ended()) {
            if (const auto it = replay->frames.find(target_screenshot_frame); it != replay->frames.end()) {
                runtime.input().apply_replay_frame(it->second);
            }
            if (const Status s = runtime.step_frame(fixed_dt); !s) {
                log_error("runtime", s.error().message);
                runtime_failed = true;
            } else {
                ++total_steps;
            }
        }
        if (!runtime_failed) {
            runtime.render_frame(host.drawable_width(), host.drawable_height());
            host.swap_buffers();
            if (const Status s = renderer.save_app_surface_png(path_from_utf8(args.screenshot_path)); !s) {
                log_error("gfx", s.error().message);
            } else {
                log_info(
                    "gfx",
                    log_format(
                        "Saved screenshot at frame %llu to %s (%dx%d)",
                        static_cast<unsigned long long>(target_screenshot_frame),
                        args.screenshot_path.c_str(),
                        renderer.app_surface_width(),
                        renderer.app_surface_height()));
            }
            screenshot_saved = true;
        }
        effective_max_frames = 0u;
    } else {
    host.run_loop(
        [&](const FrameInfo& frame) -> bool {
            runtime.update_room_mouse_coords(frame.drawable_width, frame.drawable_height);

            if (deterministic_step_mode) {
                if (replay.has_value()) {
                    const auto it = replay->frames.find(frame.frame_index);
                    if (it != replay->frames.end()) {
                        runtime.input().apply_replay_frame(it->second);
                    }
                }
                const double fixed_dt = 1.0 / std::max(1.0, runtime.target_fps());
                if (const Status s = runtime.step_frame(fixed_dt); !s) {
                    log_error("runtime", s.error().message);
                    runtime_failed = true;
                    return false;
                }
                ++total_steps;
            } else {
                const double step_dt = 1.0 / std::max(1.0, runtime.target_fps());
                if (frame.frame_index == 0u) {
                    if (const Status s = runtime.step_frame(step_dt); !s) {
                        log_error("runtime", s.error().message);
                        runtime_failed = true;
                        return false;
                    }
                    ++total_steps;
                } else {
                    const double clamped_dt = std::min(frame.dt_seconds, 0.1);
                    step_accumulator += clamped_dt;
                    int steps_this_tick = 0;
                    while (step_accumulator >= step_dt && steps_this_tick < 4 && !runtime.is_game_ended()) {
                        if (const Status s = runtime.step_frame(step_dt); !s) {
                            log_error("runtime", s.error().message);
                            runtime_failed = true;
                            return false;
                        }
                        step_accumulator -= step_dt;
                        ++steps_this_tick;
                        ++total_steps;
                    }
                }
            }

            runtime.render_frame(frame.drawable_width, frame.drawable_height);

            if (!args.screenshot_path.empty() && !screenshot_saved &&
                frame.frame_index == target_screenshot_frame) {
                if (const Status s = renderer.save_app_surface_png(path_from_utf8(args.screenshot_path)); !s) {
                    log_error("gfx", s.error().message);
                } else {
                    log_info(
                        "gfx",
                        log_format(
                            "Saved screenshot at frame %llu to %s (%dx%d)",
                            static_cast<unsigned long long>(frame.frame_index),
                            args.screenshot_path.c_str(),
                            renderer.app_surface_width(),
                            renderer.app_surface_height()));
                }
                screenshot_saved = true;
            }

            return !runtime.is_game_ended();
        },
        effective_max_frames);
    }

    // If game ended before target_screenshot_frame and screenshot was requested, capture final frame.
    if (!args.screenshot_path.empty() && !screenshot_saved && renderer.app_surface_width() > 0) {
        if (const Status s = renderer.save_app_surface_png(path_from_utf8(args.screenshot_path)); !s) {
            log_error("gfx", s.error().message);
        } else {
            log_info("gfx", log_format("Saved final screenshot to %s", args.screenshot_path.c_str()));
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

    runtime.shutdown();
    renderer.shutdown();
    host.shutdown();
    return runtime_failed ? 1 : 0;
}
