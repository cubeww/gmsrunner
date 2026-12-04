#pragma once

#include "core/result.h"
#include "platform/dialog.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>

struct SDL_Window;
struct SDL_GLContextState;
struct SDL_Gamepad;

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
    TextInput = 6,
};

struct HostEvent {
    HostEventType type = HostEventType::KeyDown;
    std::int32_t keycode = 0;      // GameMaker virtual key code (vk_*)
    std::int32_t specific_vk = 0;  // Optional specific L/R modifier (vk_lshift etc.)
    std::int32_t mouse_button = 0; // 1=left, 2=right, 3=middle
    float mouse_x = 0.0f;          // In window pixel coordinates
    float mouse_y = 0.0f;
    float wheel_y = 0.0f;
    bool repeat = false;
    std::string text;              // UTF-8 text for HostEventType::TextInput
};

struct GamepadPollState {
    bool connected = false;
    std::string description;
    // 16 buttons: 0=A,1=B,2=X,3=Y,4=LB,5=RB,6=LT,7=RT,8=Select,9=Start,10=L3,11=R3,12=Up,13=Down,14=Left,15=Right
    std::array<float, 16> button_values{};
    // 4 axes: 0=LH, 1=LV, 2=RH, 3=RV in [-1, 1]
    std::array<float, 4> axes{};
};

// Return false from the callback to request graceful shutdown.
using TickCallback = std::function<bool(const FrameInfo&)>;
using EventCallback = std::function<void(const HostEvent&)>;

class SdlHost {
public:
    static constexpr std::size_t kMaxGamepads = 12u;

    SdlHost() = default;
    ~SdlHost();

    SdlHost(const SdlHost&) = delete;
    SdlHost& operator=(const SdlHost&) = delete;

    Status initialize(const WindowConfig& config);
    void shutdown();

    void set_event_callback(EventCallback cb) { on_event_ = std::move(cb); }

    void run_loop(TickCallback on_tick, std::uint64_t max_frames = 0, bool fast_forward = false);

    void swap_buffers();
    void set_window_title(const std::string& title);
    DialogReply show_dialog(const DialogRequest& request);
    std::unique_ptr<PendingDialog> begin_dialog(const DialogRequest& request);
    void set_window_size(int width, int height);
    void set_window_position(int x, int y);
    void center_window();
    void set_fullscreen(bool fullscreen);
    void set_cursor_visible(bool visible);
    [[nodiscard]] bool is_fullscreen() const noexcept { return fullscreen_; }
    [[nodiscard]] bool has_focus() const noexcept;
    [[nodiscard]] int window_x() const noexcept;
    [[nodiscard]] int window_y() const noexcept;

    [[nodiscard]] int drawable_width() const noexcept { return drawable_width_; }
    [[nodiscard]] int drawable_height() const noexcept { return drawable_height_; }
    [[nodiscard]] int window_width() const noexcept { return window_width_; }
    [[nodiscard]] int window_height() const noexcept { return window_height_; }
    [[nodiscard]] bool quit_requested() const noexcept { return quit_requested_; }

    // Clipboard
    [[nodiscard]] bool has_clipboard_text() const;
    [[nodiscard]] std::string get_clipboard_text() const;
    void set_clipboard_text(const std::string& text);

    // Gamepads (SDL3 SDL_Gamepad)
    void poll_gamepads(std::array<GamepadPollState, kMaxGamepads>& out) const;
    void set_gamepad_vibration(int slot, float left_motor, float right_motor);

private:
    bool pump_events();
    void update_drawable_size();
    bool step_once(bool fast_forward = false);
    void open_initial_gamepads();
    void handle_gamepad_added(std::uint32_t instance_id);
    void handle_gamepad_removed(std::uint32_t instance_id);
    void close_all_gamepads();

    SDL_Window* window_ = nullptr;
    SDL_GLContextState* gl_context_ = nullptr;
    std::array<SDL_Gamepad*, kMaxGamepads> gamepads_{};
    std::array<std::uint32_t, kMaxGamepads> gamepad_ids_{};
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
