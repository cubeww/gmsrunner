#pragma once

#include <cstdint>

namespace gms {

[[nodiscard]] double clock_now_seconds() noexcept;
[[nodiscard]] std::uint64_t clock_now_microseconds() noexcept;

class FramePacer {
public:
    explicit FramePacer(double target_fps = 60.0, double sleep_margin_ms = 2.0) noexcept;

    void set_target_fps(double target_fps) noexcept;
    void set_sleep_margin_ms(double sleep_margin_ms) noexcept;
    void reset() noexcept;

    // Called once per frame on desktop hosts to pace towards target_fps.
    // Returns elapsed frame delta in seconds.
    double wait_next_frame() noexcept;

private:
    double target_frame_sec_ = 1.0 / 60.0;
    double sleep_margin_sec_ = 0.002;
    double last_frame_sec_ = 0.0;
    double next_target_sec_ = 0.0;
};

} // namespace gms
