#pragma once

#include "core/result.h"

#include <cstdint>
#include <functional>
#include <string>

struct SDL_Window;
struct SDL_GLContextState;

namespace gms {

struct WindowConfig {
    std::string title = "gmsrunner";
    int width = 960;
    int height = 540;
    bool resizable = true;
    bool vsync = true;
    bool escape_quits = false;
    double target_fps = 60.0;
};

struct FrameInfo {
    double dt_seconds = 0.0;
    double elapsed_seconds = 0.0;
    int drawable_width = 0;
    int drawable_height = 0;
    int window_width = 0;
    int window_height = 0;
    std::uint64_t frame_index = 0;
};

enum class HostEventType : std::uint8_t {
    KeyDown = 0,
    KeyUp = 1,
    MouseMove = 2,
    MouseButtonDown = 3,
    MouseButtonUp = 4,
    MouseWheel = 5,
};

struct HostEvent {
    HostEventType type = HostEventType::KeyDown;
    std::int32_t keycode = 0;      // GameMaker virtual key code (vk_*)
    std::int32_t mouse_button = 0; // 1=left, 2=right, 3=middle
    float mouse_x = 0.0f;          // In window pixel coordinates
    float mouse_y = 0.0f;
    float wheel_y = 0.0f;
    bool repeat = false;
};

// Return false from the callback to request graceful shutdown.
using TickCallback = std::function<bool(const FrameInfo&)>;
using EventCallback = std::function<void(const HostEvent&)>;

class SdlHost {
public:
    SdlHost() = default;
    ~SdlHost();

    SdlHost(const SdlHost&) = delete;
    SdlHost& operator=(const SdlHost&) = delete;

    Status initialize(const WindowConfig& config);
    void shutdown();

    void set_event_callback(EventCallback cb) { on_event_ = std::move(cb); }

    // Runs the steppable main loop (blocking loop on desktop; emscripten_set_main_loop_arg on WASM).
    // If max_frames > 0, stops automatically after max_frames ticks.
    // Desktop fast-forward skips pacing and intermediate swaps during automated capture.
    void run_loop(TickCallback on_tick, std::uint64_t max_frames = 0, bool fast_forward = false);

    void swap_buffers();
    void set_window_title(const std::string& title);
    void set_window_size(int width, int height);
    void set_fullscreen(bool fullscreen);
    [[nodiscard]] bool is_fullscreen() const noexcept { return fullscreen_; }

    [[nodiscard]] int drawable_width() const noexcept { return drawable_width_; }
    [[nodiscard]] int drawable_height() const noexcept { return drawable_height_; }
    [[nodiscard]] int window_width() const noexcept { return window_width_; }
    [[nodiscard]] int window_height() const noexcept { return window_height_; }
    [[nodiscard]] bool quit_requested() const noexcept { return quit_requested_; }

private:
    bool pump_events();
    void update_drawable_size();
    bool step_once(bool fast_forward = false);

    SDL_Window* window_ = nullptr;
    SDL_GLContextState* gl_context_ = nullptr;
    bool sdl_initialized_ = false;
    bool quit_requested_ = false;
    bool fullscreen_ = false;

    WindowConfig config_{};
    int drawable_width_ = 0;
    int drawable_height_ = 0;
    int window_width_ = 0;
    int window_height_ = 0;

    TickCallback on_tick_;
    EventCallback on_event_;
    std::uint64_t frame_index_ = 0;
    std::uint64_t max_frames_ = 0;
    double start_time_sec_ = 0.0;
    double last_tick_sec_ = 0.0;

#if defined(__EMSCRIPTEN__)
    static void emscripten_frame_trampoline(void* user_data);
#endif
};

} // namespace gms
