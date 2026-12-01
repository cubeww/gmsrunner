#include "platform/sdl_host.h"

#include "core/log.h"
#include "gfx/gl_headers.h"
#include "platform/clock.h"

#include <SDL3/SDL.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

#include <algorithm>

namespace gms {

namespace {

std::int32_t sdl_key_to_gm_vk(SDL_Keycode key, std::int32_t& out_specific) noexcept {
    out_specific = 0;
    if (key >= SDLK_A && key <= SDLK_Z) {
        return static_cast<std::int32_t>('A' + (key - SDLK_A));
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        return static_cast<std::int32_t>('0' + (key - SDLK_0));
    }
    if (key >= SDLK_F1 && key <= SDLK_F12) {
        return 112 + static_cast<std::int32_t>(key - SDLK_F1);
    }
    switch (key) {
        case SDLK_BACKSPACE: return 8;
        case SDLK_TAB:       return 9;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:  return 13;
        case SDLK_LSHIFT:    out_specific = 160; return 16;
        case SDLK_RSHIFT:    out_specific = 161; return 16;
        case SDLK_LCTRL:     out_specific = 162; return 17;
        case SDLK_RCTRL:     out_specific = 163; return 17;
        case SDLK_LALT:      out_specific = 164; return 18;
        case SDLK_RALT:      out_specific = 165; return 18;
        case SDLK_PAUSE:     return 19;
        case SDLK_ESCAPE:    return 27;
        case SDLK_SPACE:     return 32;
        case SDLK_PAGEUP:    return 33;
        case SDLK_PAGEDOWN:  return 34;
        case SDLK_END:       return 35;
        case SDLK_HOME:      return 36;
        case SDLK_LEFT:      return 37;
        case SDLK_UP:        return 38;
        case SDLK_RIGHT:     return 39;
        case SDLK_DOWN:      return 40;
        case SDLK_PRINTSCREEN: return 44;
        case SDLK_INSERT:    return 45;
        case SDLK_DELETE:    return 46;
        case SDLK_KP_0:      return 96;
        case SDLK_KP_1:      return 97;
        case SDLK_KP_2:      return 98;
        case SDLK_KP_3:      return 99;
        case SDLK_KP_4:      return 100;
        case SDLK_KP_5:      return 101;
        case SDLK_KP_6:      return 102;
        case SDLK_KP_7:      return 103;
        case SDLK_KP_8:      return 104;
        case SDLK_KP_9:      return 105;
        case SDLK_KP_MULTIPLY: return 106;
        case SDLK_KP_PLUS:     return 107;
        case SDLK_KP_MINUS:    return 109;
        case SDLK_KP_PERIOD:   return 110;
        case SDLK_KP_DIVIDE:   return 111;
        case SDLK_SEMICOLON:   return 186;
        case SDLK_EQUALS:      return 187;
        case SDLK_COMMA:       return 188;
        case SDLK_MINUS:       return 189;
        case SDLK_PERIOD:      return 190;
        case SDLK_SLASH:       return 191;
        case SDLK_GRAVE:       return 192;
        case SDLK_LEFTBRACKET: return 219;
        case SDLK_BACKSLASH:   return 220;
        case SDLK_RIGHTBRACKET: return 221;
        case SDLK_APOSTROPHE:  return 222;
        default:
            if (key >= 32 && key < 127) {
                return static_cast<std::int32_t>(key);
            }
            return 0;
    }
}

std::int32_t sdl_mouse_btn_to_gm(std::uint8_t button) noexcept {
    switch (button) {
        case SDL_BUTTON_LEFT:   return 1; // mb_left
        case SDL_BUTTON_RIGHT:  return 2; // mb_right
        case SDL_BUTTON_MIDDLE: return 3; // mb_middle
        default:                return 0;
    }
}

float norm_axis(Sint16 v) noexcept {
    const float f = static_cast<float>(v) / 32767.0f;
    return std::clamp(f, -1.0f, 1.0f);
}

} // namespace

SdlHost::~SdlHost() {
    shutdown();
}

Status SdlHost::initialize(const WindowConfig& config) {
    config_ = config;
    quit_requested_ = false;
    fullscreen_ = false;
    frame_index_ = 0;

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        return Error::make(
            ErrorCode::PlatformError,
            log_format("SDL_Init failed: %s", SDL_GetError()));
    }
    sdl_initialized_ = true;

#if defined(__EMSCRIPTEN__)
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#else
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
#if defined(__APPLE__)
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
#endif

    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (config_.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }

    window_ = SDL_CreateWindow(config_.title.c_str(), config_.width, config_.height, flags);
    if (window_ == nullptr) {
        shutdown();
        return Error::make(
            ErrorCode::PlatformError,
            log_format("SDL_CreateWindow failed: %s", SDL_GetError()));
    }

    gl_context_ = SDL_GL_CreateContext(window_);
    if (gl_context_ == nullptr) {
        shutdown();
        return Error::make(
            ErrorCode::GraphicsError,
            log_format("SDL_GL_CreateContext failed: %s", SDL_GetError()));
    }

    if (!SDL_GL_MakeCurrent(window_, gl_context_)) {
        shutdown();
        return Error::make(
            ErrorCode::GraphicsError,
            log_format("SDL_GL_MakeCurrent failed: %s", SDL_GetError()));
    }

#if !defined(__EMSCRIPTEN__)
    const int gl_version = gladLoadGL(reinterpret_cast<GLADloadfunc>(SDL_GL_GetProcAddress));
    if (gl_version == 0) {
        shutdown();
        return Error::make(ErrorCode::GraphicsError, "Failed to load OpenGL 3.3 Core entry points via glad");
    }
    log_info(
        "platform",
        log_format(
            "Loaded OpenGL %d.%d Core via glad",
            GLAD_VERSION_MAJOR(gl_version),
            GLAD_VERSION_MINOR(gl_version)));
#else
    log_info("platform", "Initialized WebGL 2.0 (OpenGL ES 3.0) context");
#endif

    SDL_GL_SetSwapInterval(config_.vsync ? 1 : 0);
    SDL_StartTextInput(window_);
    open_initial_gamepads();
    update_drawable_size();

    start_time_sec_ = clock_now_seconds();
    last_tick_sec_ = start_time_sec_;
    return Status::ok_result();
}

void SdlHost::open_initial_gamepads() {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids != nullptr) {
        for (int i = 0; i < count; ++i) {
            handle_gamepad_added(static_cast<std::uint32_t>(ids[i]));
        }
        SDL_free(ids);
    }
}

void SdlHost::handle_gamepad_added(std::uint32_t instance_id) {
    for (std::size_t i = 0; i < kMaxGamepads; ++i) {
        if (gamepads_[i] != nullptr && gamepad_ids_[i] == instance_id) {
            return;
        }
    }
    for (std::size_t i = 0; i < kMaxGamepads; ++i) {
        if (gamepads_[i] == nullptr) {
            SDL_Gamepad* gp = SDL_OpenGamepad(static_cast<SDL_JoystickID>(instance_id));
            if (gp != nullptr) {
                gamepads_[i] = gp;
                gamepad_ids_[i] = instance_id;
            }
            return;
        }
    }
}

void SdlHost::handle_gamepad_removed(std::uint32_t instance_id) {
    for (std::size_t i = 0; i < kMaxGamepads; ++i) {
        if (gamepads_[i] != nullptr && gamepad_ids_[i] == instance_id) {
            SDL_CloseGamepad(gamepads_[i]);
            gamepads_[i] = nullptr;
            gamepad_ids_[i] = 0u;
            return;
        }
    }
}

void SdlHost::close_all_gamepads() {
    for (std::size_t i = 0; i < kMaxGamepads; ++i) {
        if (gamepads_[i] != nullptr) {
            SDL_CloseGamepad(gamepads_[i]);
            gamepads_[i] = nullptr;
            gamepad_ids_[i] = 0u;
        }
    }
}

void SdlHost::shutdown() {
    close_all_gamepads();
    if (gl_context_ != nullptr) {
        SDL_GL_DestroyContext(gl_context_);
        gl_context_ = nullptr;
    }
    if (window_ != nullptr) {
        SDL_StopTextInput(window_);
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    if (sdl_initialized_) {
        SDL_Quit();
        sdl_initialized_ = false;
    }
}

bool SdlHost::pump_events() {
    const float dpi_x = (window_width_ > 0)
        ? (static_cast<float>(drawable_width_) / static_cast<float>(window_width_)) : 1.0f;
    const float dpi_y = (window_height_ > 0)
        ? (static_cast<float>(drawable_height_) / static_cast<float>(window_height_)) : 1.0f;

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
            case SDL_EVENT_QUIT:
                quit_requested_ = true;
                break;
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                update_drawable_size();
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                handle_gamepad_added(static_cast<std::uint32_t>(event.gdevice.which));
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                handle_gamepad_removed(static_cast<std::uint32_t>(event.gdevice.which));
                break;
            case SDL_EVENT_KEY_DOWN: {
                if (config_.escape_quits && event.key.key == SDLK_ESCAPE) {
                    quit_requested_ = true;
                }
                if (on_event_) {
                    HostEvent he{};
                    he.type = HostEventType::KeyDown;
                    he.keycode = sdl_key_to_gm_vk(event.key.key, he.specific_vk);
                    he.repeat = event.key.repeat;
                    if (he.keycode != 0) {
                        on_event_(he);
                    }
                }
                break;
            }
            case SDL_EVENT_KEY_UP: {
                if (on_event_) {
                    HostEvent he{};
                    he.type = HostEventType::KeyUp;
                    he.keycode = sdl_key_to_gm_vk(event.key.key, he.specific_vk);
                    if (he.keycode != 0) {
                        on_event_(he);
                    }
                }
                break;
            }
            case SDL_EVENT_TEXT_INPUT: {
                if (on_event_ && event.text.text != nullptr) {
                    HostEvent he{};
                    he.type = HostEventType::TextInput;
                    he.text = event.text.text;
                    on_event_(he);
                }
                break;
            }
            case SDL_EVENT_MOUSE_MOTION: {
                if (on_event_) {
                    HostEvent he{};
                    he.type = HostEventType::MouseMove;
                    he.mouse_x = event.motion.x * dpi_x;
                    he.mouse_y = event.motion.y * dpi_y;
                    on_event_(he);
                }
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                if (on_event_) {
                    HostEvent he{};
                    he.type = HostEventType::MouseButtonDown;
                    he.mouse_button = sdl_mouse_btn_to_gm(event.button.button);
                    he.mouse_x = event.button.x * dpi_x;
                    he.mouse_y = event.button.y * dpi_y;
                    if (he.mouse_button != 0) {
                        on_event_(he);
                    }
                }
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_UP: {
                if (on_event_) {
                    HostEvent he{};
                    he.type = HostEventType::MouseButtonUp;
                    he.mouse_button = sdl_mouse_btn_to_gm(event.button.button);
                    he.mouse_x = event.button.x * dpi_x;
                    he.mouse_y = event.button.y * dpi_y;
                    if (he.mouse_button != 0) {
                        on_event_(he);
                    }
                }
                break;
            }
            case SDL_EVENT_MOUSE_WHEEL: {
                if (on_event_) {
                    HostEvent he{};
                    he.type = HostEventType::MouseWheel;
                    he.wheel_y = event.wheel.y;
                    on_event_(he);
                }
                break;
            }
            default:
                break;
        }
    }
    return !quit_requested_;
}

void SdlHost::update_drawable_size() {
    if (window_ != nullptr) {
        SDL_GetWindowSize(window_, &window_width_, &window_height_);
        SDL_GetWindowSizeInPixels(window_, &drawable_width_, &drawable_height_);
    }
}

bool SdlHost::step_once(bool fast_forward) {
    if (!pump_events()) {
        return false;
    }

    const double now = clock_now_seconds();
    const double dt = now - last_tick_sec_;
    last_tick_sec_ = now;

    FrameInfo frame{};
    frame.dt_seconds = dt;
    frame.elapsed_seconds = now - start_time_sec_;
    frame.drawable_width = drawable_width_;
    frame.drawable_height = drawable_height_;
    frame.window_width = window_width_;
    frame.window_height = window_height_;
    frame.frame_index = frame_index_;

    bool keep_running = true;
    if (on_tick_) {
        keep_running = on_tick_(frame);
    }

    ++frame_index_;
    const bool finished = !keep_running || quit_requested_ ||
        (max_frames_ > 0 && frame_index_ >= max_frames_);
    if (!fast_forward || finished) swap_buffers();
    return !finished;
}

#if defined(__EMSCRIPTEN__)
void SdlHost::emscripten_frame_trampoline(void* user_data) {
    auto* host = static_cast<SdlHost*>(user_data);
    if (!host->step_once()) {
        emscripten_cancel_main_loop();
    }
}
#endif

void SdlHost::run_loop(TickCallback on_tick, std::uint64_t max_frames, bool fast_forward) {
    on_tick_ = std::move(on_tick);
    max_frames_ = max_frames;
    start_time_sec_ = clock_now_seconds();
    last_tick_sec_ = start_time_sec_;

#if defined(__EMSCRIPTEN__)
    emscripten_set_main_loop_arg(&SdlHost::emscripten_frame_trampoline, this, 0, true);
#else
    FramePacer pacer(config_.target_fps);
    while (step_once(fast_forward)) {
        if (!config_.vsync && !fast_forward) {
            pacer.wait_next_frame();
        }
    }
#endif
}

void SdlHost::swap_buffers() {
    if (window_ != nullptr) {
        SDL_GL_SwapWindow(window_);
    }
}

void SdlHost::set_window_title(const std::string& title) {
    config_.title = title;
    if (window_ != nullptr) {
        SDL_SetWindowTitle(window_, config_.title.c_str());
    }
}

void SdlHost::set_window_size(int width, int height) {
    if (window_ != nullptr && width > 0 && height > 0) {
        SDL_SetWindowSize(window_, width, height);
        update_drawable_size();
    }
}

void SdlHost::set_window_position(int x, int y) {
    if (window_ != nullptr) {
        SDL_SetWindowPosition(window_, x, y);
    }
}

void SdlHost::center_window() {
    if (window_ != nullptr) {
        SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
}

void SdlHost::set_fullscreen(bool fullscreen) {
    fullscreen_ = fullscreen;
    if (window_ != nullptr) {
        SDL_SetWindowFullscreen(window_, fullscreen);
        update_drawable_size();
    }
}

void SdlHost::set_cursor_visible(bool visible) {
    if (visible) {
        SDL_ShowCursor();
    } else {
        SDL_HideCursor();
    }
}

bool SdlHost::has_focus() const noexcept {
    if (window_ == nullptr) return true;
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0u;
}

int SdlHost::window_x() const noexcept {
    int x = 0, y = 0;
    if (window_ != nullptr) SDL_GetWindowPosition(window_, &x, &y);
    return x;
}

int SdlHost::window_y() const noexcept {
    int x = 0, y = 0;
    if (window_ != nullptr) SDL_GetWindowPosition(window_, &x, &y);
    return y;
}

bool SdlHost::has_clipboard_text() const {
    return SDL_HasClipboardText();
}

std::string SdlHost::get_clipboard_text() const {
    char* txt = SDL_GetClipboardText();
    if (txt == nullptr) return {};
    std::string out(txt);
    SDL_free(txt);
    return out;
}

void SdlHost::set_clipboard_text(const std::string& text) {
    (void)SDL_SetClipboardText(text.c_str());
}

void SdlHost::poll_gamepads(std::array<GamepadPollState, kMaxGamepads>& out) const {
    for (std::size_t i = 0; i < kMaxGamepads; ++i) {
        GamepadPollState& st = out[i];
        st = GamepadPollState{};
        SDL_Gamepad* gp = gamepads_[i];
        if (gp == nullptr || !SDL_GamepadConnected(gp)) {
            continue;
        }
        st.connected = true;
        const char* name = SDL_GetGamepadName(gp);
        st.description = (name != nullptr) ? name : "Gamepad";

        st.button_values[0] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_SOUTH) ? 1.0f : 0.0f;
        st.button_values[1] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_EAST) ? 1.0f : 0.0f;
        st.button_values[2] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_WEST) ? 1.0f : 0.0f;
        st.button_values[3] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_NORTH) ? 1.0f : 0.0f;
        st.button_values[4] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) ? 1.0f : 0.0f;
        st.button_values[5] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) ? 1.0f : 0.0f;
        st.button_values[6] = std::clamp(norm_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER)), 0.0f, 1.0f);
        st.button_values[7] = std::clamp(norm_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)), 0.0f, 1.0f);
        st.button_values[8] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_BACK) ? 1.0f : 0.0f;
        st.button_values[9] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_START) ? 1.0f : 0.0f;
        st.button_values[10] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_STICK) ? 1.0f : 0.0f;
        st.button_values[11] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_STICK) ? 1.0f : 0.0f;
        st.button_values[12] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_UP) ? 1.0f : 0.0f;
        st.button_values[13] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_DOWN) ? 1.0f : 0.0f;
        st.button_values[14] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_LEFT) ? 1.0f : 0.0f;
        st.button_values[15] = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) ? 1.0f : 0.0f;

        st.axes[0] = norm_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX));
        st.axes[1] = norm_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY));
        st.axes[2] = norm_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX));
        st.axes[3] = norm_axis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY));
    }
}

void SdlHost::set_gamepad_vibration(int slot, float left_motor, float right_motor) {
    if (slot < 0 || static_cast<std::size_t>(slot) >= kMaxGamepads) return;
    SDL_Gamepad* gp = gamepads_[static_cast<std::size_t>(slot)];
    if (gp == nullptr) return;
    const auto lo = static_cast<Uint16>(std::clamp(left_motor, 0.0f, 1.0f) * 65535.0f);
    const auto hi = static_cast<Uint16>(std::clamp(right_motor, 0.0f, 1.0f) * 65535.0f);
    (void)SDL_RumbleGamepad(gp, lo, hi, 2000u);
}

} // namespace gms
