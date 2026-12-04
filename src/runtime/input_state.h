#pragma once

#include "core/result.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

struct ReplayFrameInput {
    std::vector<std::int32_t> keys_pressed;
    std::vector<std::int32_t> keys_released;
};

struct InputReplay {
    std::unordered_map<std::uint64_t, ReplayFrameInput> frames;
    std::uint64_t max_frame = 0;

    static Result<InputReplay> load_json(const std::filesystem::path& path);
};

struct VirtualKey {
    std::int32_t id = 0;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    std::int32_t keycode = 0;
    bool visible = false;
    bool was_down = false;
    bool alive = true;
    std::int32_t u = 0;
    std::int32_t v = 0;
    std::int32_t button = 0;
};

struct GamepadSlotState {
    bool connected = false;
    std::string description;
    float axis_deadzone = 0.05f;
    float button_threshold = 0.5f;
    std::array<float, 16> button_val{};
    std::array<bool, 16> button_down{};
    std::array<bool, 16> button_pressed{};
    std::array<bool, 16> button_released{};
    std::array<bool, 16> pending_pressed{};
    std::array<bool, 16> pending_released{};
    std::array<float, 4> axes{};
};

class InputState {
public:
    static constexpr std::size_t kMaxKeys = 256u;
    static constexpr std::size_t kMaxMouseButtons = 4u;
    static constexpr std::size_t kMaxGamepads = 12u;

    InputState() { unset_key_map(); }
    void clear_all();
    void clear_io();
    void begin_frame();

    void on_key_down(std::int32_t vk, bool repeat = false, std::int32_t specific_vk = 0);
    void on_key_up(std::int32_t vk, std::int32_t specific_vk = 0);
    void on_text_input(std::string_view utf8_text);
    void on_mouse_move(float window_px_x, float window_px_y);
    void on_mouse_button_down(std::int32_t mb);
    void on_mouse_button_up(std::int32_t mb);
    void on_mouse_wheel(float delta_y);

    void clear_key(std::int32_t vk);
    void clear_mouse(std::int32_t mb);
    void simulate_key_press(std::int32_t vk);
    void simulate_key_release(std::int32_t vk);

    // Keyboard remapping (keyboard_set_map / keyboard_get_map / keyboard_unset_map)
    void set_key_map(std::int32_t key1, std::int32_t key2);
    [[nodiscard]] std::int32_t get_key_map(std::int32_t key) const noexcept;
    void unset_key_map() noexcept;

    void apply_replay_frame(const ReplayFrameInput& rf);

    [[nodiscard]] bool key_down(std::int32_t vk) const noexcept;
    [[nodiscard]] bool key_down_direct(std::int32_t vk) const noexcept;
    [[nodiscard]] bool key_pressed(std::int32_t vk) const noexcept;
    [[nodiscard]] bool key_released(std::int32_t vk) const noexcept;
    [[nodiscard]] std::int32_t keyboard_key() const noexcept { return current_key_; }
    void set_keyboard_key(std::int32_t k) noexcept { current_key_ = k; }
    [[nodiscard]] std::int32_t keyboard_lastkey() const noexcept { return last_key_; }
    void set_keyboard_lastkey(std::int32_t k) noexcept { last_key_ = k; }
    [[nodiscard]] const std::string& keyboard_lastchar() const noexcept { return last_char_; }
    void set_keyboard_lastchar(std::string c) { last_char_ = std::move(c); }
    [[nodiscard]] const std::string& keyboard_string() const noexcept { return keyboard_string_; }
    void set_keyboard_string(std::string s) { keyboard_string_ = std::move(s); }

    [[nodiscard]] bool mouse_down(std::int32_t mb) const noexcept;
    [[nodiscard]] bool mouse_pressed(std::int32_t mb) const noexcept;
    [[nodiscard]] bool mouse_released(std::int32_t mb) const noexcept;
    [[nodiscard]] std::int32_t mouse_button() const noexcept { return current_mb_; }
    void set_mouse_button(std::int32_t mb) noexcept { current_mb_ = mb; }
    [[nodiscard]] std::int32_t mouse_lastbutton() const noexcept { return last_mb_; }
    void set_mouse_lastbutton(std::int32_t mb) noexcept { last_mb_ = mb; }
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
    [[nodiscard]] double gui_mouse_x() const noexcept { return gui_mouse_x_; }
    [[nodiscard]] double gui_mouse_y() const noexcept { return gui_mouse_y_; }
    void set_gui_mouse(double gx, double gy) noexcept {
        gui_mouse_x_ = gx;
        gui_mouse_y_ = gy;
    }

    // Virtual keys (screen/GUI coordinates)
    static constexpr std::size_t kMaxVirtualKeys = 128u;
    void restore_virtual_keys(std::vector<VirtualKey> keys);
    std::int32_t virtual_key_add(float x, float y, float w, float h, std::int32_t keycode);
    void virtual_key_delete(std::int32_t id);
    void virtual_key_show(std::int32_t id);
    void virtual_key_hide(std::int32_t id);
    [[nodiscard]] const std::vector<VirtualKey>& virtual_keys() const noexcept { return virtual_keys_; }

    // Gamepads (slots 0..11)
    void update_gamepad_slot(
        std::size_t slot, bool connected, const std::string& desc,
        const std::array<float, 16>& btn_vals, const std::array<float, 4>& axes);
    [[nodiscard]] bool gamepad_is_connected(int slot) const noexcept;
    [[nodiscard]] std::string gamepad_get_description(int slot) const;
    [[nodiscard]] int gamepad_button_count(int slot) const noexcept;
    [[nodiscard]] int gamepad_axis_count(int slot) const noexcept;
    [[nodiscard]] float gamepad_axis_value(int slot, int gm_axis) const noexcept;
    [[nodiscard]] bool gamepad_button_check(int slot, int gm_btn) const noexcept;
    [[nodiscard]] bool gamepad_button_check_pressed(int slot, int gm_btn) const noexcept;
    [[nodiscard]] bool gamepad_button_check_released(int slot, int gm_btn) const noexcept;
    [[nodiscard]] float gamepad_button_value(int slot, int gm_btn) const noexcept;
    void gamepad_set_axis_deadzone(int slot, float dz) noexcept;
    [[nodiscard]] float gamepad_get_axis_deadzone(int slot) const noexcept;
    void gamepad_set_button_threshold(int slot, float th) noexcept;
    [[nodiscard]] float gamepad_get_button_threshold(int slot) const noexcept;

    [[nodiscard]] const std::vector<std::int32_t>& frame_keys_pressed() const noexcept { return frame_pressed_list_; }
    [[nodiscard]] const std::vector<std::int32_t>& frame_keys_released() const noexcept { return frame_released_list_; }

private:
    static int gm_gp_button_to_idx(int gm_btn) noexcept;
    static int gm_gp_axis_to_idx(int gm_axis) noexcept;
    void update_virtual_keys();
    void snapshot_keyboard();
    void queue_key(std::int32_t vk, bool down);

    std::array<bool, kMaxKeys> key_down_{};
    std::array<bool, kMaxKeys> key_pressed_{};
    std::array<bool, kMaxKeys> key_released_{};
    std::array<bool, kMaxKeys> queued_key_down_{};
    std::array<bool, kMaxKeys> queued_key_up_{};
    std::array<bool, kMaxKeys> raw_key_down_{};
    std::array<std::int32_t, kMaxKeys> key_map_{};

    std::vector<std::int32_t> frame_pressed_list_;
    std::vector<std::int32_t> frame_released_list_;

    std::int32_t current_key_ = 0;
    std::int32_t last_key_ = 0;
    std::string last_char_;
    std::string keyboard_string_;

    std::array<bool, kMaxMouseButtons> mb_down_{};
    std::array<bool, kMaxMouseButtons> mb_pressed_{};
    std::array<bool, kMaxMouseButtons> mb_released_{};
    std::array<bool, kMaxMouseButtons> queued_mb_down_{};
    std::array<bool, kMaxMouseButtons> queued_mb_up_{};
    std::int32_t current_mb_ = 0;
    std::int32_t last_mb_ = 0;

    float win_mouse_x_ = 0.0f;
    float win_mouse_y_ = 0.0f;
    double room_mouse_x_ = 0.0;
    double room_mouse_y_ = 0.0;
    double gui_mouse_x_ = 0.0;
    double gui_mouse_y_ = 0.0;
    float queued_wheel_y_ = 0.0f;
    float wheel_y_ = 0.0f;

    std::vector<VirtualKey> virtual_keys_;
    std::array<GamepadSlotState, kMaxGamepads> gamepads_{};
};

} // namespace gms
