#include "platform/sdl_host.h"

#include "core/log.h"
#include "gfx/gl_headers.h"
#include "platform/clock.h"

#include <SDL3/SDL.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace gms {

namespace {

std::int32_t sdl_key_to_gm_vk(SDL_Keycode key) noexcept {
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
        case SDLK_LSHIFT:
        case SDLK_RSHIFT:    return 16;
        case SDLK_LCTRL:
        case SDLK_RCTRL:     return 17;
        case SDLK_LALT:
        case SDLK_RALT:      return 18;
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
    update_drawable_size();

    start_time_sec_ = clock_now_seconds();
    last_tick_sec_ = start_time_sec_;
    return Status::ok_result();
}

void SdlHost::shutdown() {
    if (gl_context_ != nullptr) {
        SDL_GL_DestroyContext(gl_context_);
        gl_context_ = nullptr;
    }
    if (window_ != nullptr) {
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
            case SDL_EVENT_KEY_DOWN: {
                if (config_.escape_quits && event.key.key == SDLK_ESCAPE) {
                    quit_requested_ = true;
                }
                if (on_event_) {
                    HostEvent he{};
                    he.type = HostEventType::KeyDown;
                    he.keycode = sdl_key_to_gm_vk(event.key.key);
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
                    he.keycode = sdl_key_to_gm_vk(event.key.key);
                    if (he.keycode != 0) {
                        on_event_(he);
                    }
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

void SdlHost::set_fullscreen(bool fullscreen) {
    fullscreen_ = fullscreen;
    if (window_ != nullptr) {
        SDL_SetWindowFullscreen(window_, fullscreen);
        update_drawable_size();
    }
}

} // namespace gms
