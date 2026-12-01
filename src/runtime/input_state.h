#pragma once

#include "core/result.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <unordered_map>
#include <vector>

namespace gms {

struct ReplayFrameInput {
    std::vector<std::int32_t> keys_pressed;
    std::vector<std::int32_t> keys_released;
};

// Loads Butterscotch-format gameplay.json input scripts for deterministic verification.
struct InputReplay {
    std::unordered_map<std::uint64_t, ReplayFrameInput> frames;
    std::uint64_t max_frame = 0;

    static Result<InputReplay> load_json(const std::filesystem::path& path);
};

class InputState {
public:
    static constexpr std::size_t kMaxKeys = 256u;
    static constexpr std::size_t kMaxMouseButtons = 4u;

    void clear_all();
    void begin_frame(); // Clears single-frame pressed/released edges and commits queued events

    void on_key_down(std::int32_t vk, bool repeat = false);
    void on_key_up(std::int32_t vk);
    void on_mouse_move(float window_px_x, float window_px_y);
    void on_mouse_button_down(std::int32_t mb);
    void on_mouse_button_up(std::int32_t mb);
    void on_mouse_wheel(float delta_y);

    void clear_key(std::int32_t vk);
    void apply_replay_frame(const ReplayFrameInput& rf);

    [[nodiscard]] bool key_down(std::int32_t vk) const noexcept;
    [[nodiscard]] bool key_pressed(std::int32_t vk) const noexcept;
    [[nodiscard]] bool key_released(std::int32_t vk) const noexcept;
    [[nodiscard]] std::int32_t keyboard_key() const noexcept { return current_key_; }
    [[nodiscard]] std::int32_t keyboard_lastkey() const noexcept { return last_key_; }

    [[nodiscard]] bool mouse_down(std::int32_t mb) const noexcept;
    [[nodiscard]] bool mouse_pressed(std::int32_t mb) const noexcept;
    [[nodiscard]] bool mouse_released(std::int32_t mb) const noexcept;
    [[nodiscard]] bool mouse_wheel_up() const noexcept { return wheel_y_ > 0.0f; }
    [[nodiscard]] bool mouse_wheel_down() const noexcept { return wheel_y_ < 0.0f; }

    [[nodiscard]] float window_mouse_x() const noexcept { return win_mouse_x_; }
    [[nodiscard]] float window_mouse_y() const noexcept { return win_mouse_y_; }
    [[nodiscard]] double room_mouse_x() const noexcept { return room_mouse_x_; }
    [[nodiscard]] double room_mouse_y() const noexcept { return room_mouse_y_; }
    void set_room_mouse(double rx, double ry) noexcept {
        room_mouse_x_ = rx;
        room_mouse_y_ = ry;
    }

    // Active sets for event dispatch
    [[nodiscard]] const std::vector<std::int32_t>& frame_keys_pressed() const noexcept { return frame_pressed_list_; }
    [[nodiscard]] const std::vector<std::int32_t>& frame_keys_released() const noexcept { return frame_released_list_; }

private:
    std::array<bool, kMaxKeys> key_down_{};
    std::array<bool, kMaxKeys> key_pressed_{};
    std::array<bool, kMaxKeys> key_released_{};
    std::array<bool, kMaxKeys> queued_key_down_{};
    std::array<bool, kMaxKeys> queued_key_up_{};
    std::array<bool, kMaxKeys> queued_key_final_state_{};

    std::vector<std::int32_t> frame_pressed_list_;
    std::vector<std::int32_t> frame_released_list_;

    std::int32_t current_key_ = 0;
    std::int32_t last_key_ = 0;

    std::array<bool, kMaxMouseButtons> mb_down_{};
    std::array<bool, kMaxMouseButtons> mb_pressed_{};
    std::array<bool, kMaxMouseButtons> mb_released_{};
    std::array<bool, kMaxMouseButtons> queued_mb_down_{};
    std::array<bool, kMaxMouseButtons> queued_mb_up_{};

    float win_mouse_x_ = 0.0f;
    float win_mouse_y_ = 0.0f;
    double room_mouse_x_ = 0.0;
    double room_mouse_y_ = 0.0;
    float queued_wheel_y_ = 0.0f;
    float wheel_y_ = 0.0f;
};

} // namespace gms
