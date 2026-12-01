#include "platform/clock.h"

#include <chrono>
#include <thread>

namespace gms {

namespace {

using SteadyClock = std::chrono::steady_clock;

const SteadyClock::time_point g_start_time = SteadyClock::now();

} // namespace

double clock_now_seconds() noexcept {
    const auto elapsed = SteadyClock::now() - g_start_time;
    return std::chrono::duration<double>(elapsed).count();
}

std::uint64_t clock_now_microseconds() noexcept {
    const auto elapsed = SteadyClock::now() - g_start_time;
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
}

FramePacer::FramePacer(double target_fps, double sleep_margin_ms) noexcept {
    set_target_fps(target_fps);
    set_sleep_margin_ms(sleep_margin_ms);
    reset();
}

void FramePacer::set_target_fps(double target_fps) noexcept {
    if (target_fps > 0.0) {
        target_frame_sec_ = 1.0 / target_fps;
    }
}

void FramePacer::set_sleep_margin_ms(double sleep_margin_ms) noexcept {
    sleep_margin_sec_ = (sleep_margin_ms > 0.0) ? (sleep_margin_ms * 0.001) : 0.0;
}

void FramePacer::reset() noexcept {
    const double now = clock_now_seconds();
    last_frame_sec_ = now;
    next_target_sec_ = now + target_frame_sec_;
}

double FramePacer::wait_next_frame() noexcept {
#if !defined(__EMSCRIPTEN__)
    const double now = clock_now_seconds();
    const double remaining = next_target_sec_ - now;
    if (remaining > sleep_margin_sec_) {
        const auto sleep_dur = std::chrono::duration<double>(remaining - sleep_margin_sec_);
        std::this_thread::sleep_for(sleep_dur);
    }
    while (clock_now_seconds() < next_target_sec_) {
        std::this_thread::yield();
    }
#endif
    const double current = clock_now_seconds();
    const double dt = current - last_frame_sec_;
    last_frame_sec_ = current;
    next_target_sec_ += target_frame_sec_;
    if (next_target_sec_ < current - target_frame_sec_) {
        next_target_sec_ = current + target_frame_sec_;
    }
    return dt;
}

} // namespace gms
