#include "runtime/input_state.h"

#include "core/log.h"
#include "core/utf8.h"
#include "platform/vfs.h"

#include <yyjson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gms {

namespace {

std::size_t last_codepoint_start(std::string_view text) {
    std::size_t start = text.size() - 1u;
    while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0u) == 0x80u) --start;
    return start;
}

} // namespace

Result<InputReplay> InputReplay::load_json(const std::filesystem::path& path) {
    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_file(path_to_utf8(path).c_str(), 0, nullptr, &err);
    if (doc == nullptr) {
        return Error::make(
            ErrorCode::IoError,
            log_format("Failed to load replay JSON '%s': %s", path_to_utf8(path).c_str(), err.msg));
    }

    InputReplay replay{};
    yyjson_val* root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return Error::make(ErrorCode::InvalidFormat, "Replay JSON root must be an object");
    }

    std::size_t idx = 0, max_idx = 0;
    yyjson_val* key = nullptr;
    yyjson_val* val = nullptr;
    yyjson_obj_foreach(root, idx, max_idx, key, val) {
        const char* kstr = yyjson_get_str(key);
        if (kstr == nullptr || !yyjson_is_obj(val)) continue;
        const std::uint64_t frame_no = static_cast<std::uint64_t>(std::strtoull(kstr, nullptr, 10));
        if (frame_no > replay.max_frame) replay.max_frame = frame_no;

        ReplayFrameInput rf{};
        if (yyjson_val* kp = yyjson_obj_get(val, "keysPressed"); yyjson_is_arr(kp)) {
            std::size_t i = 0, m = 0;
            yyjson_val* el = nullptr;
            yyjson_arr_foreach(kp, i, m, el) {
                rf.keys_pressed.push_back(static_cast<std::int32_t>(yyjson_get_int(el)));
            }
        }
        if (yyjson_val* kr = yyjson_obj_get(val, "keysReleased"); yyjson_is_arr(kr)) {
            std::size_t i = 0, m = 0;
            yyjson_val* el = nullptr;
            yyjson_arr_foreach(kr, i, m, el) {
                rf.keys_released.push_back(static_cast<std::int32_t>(yyjson_get_int(el)));
            }
        }
        if (!rf.keys_pressed.empty() || !rf.keys_released.empty()) {
            replay.frames[frame_no] = std::move(rf);
        }
    }

    yyjson_doc_free(doc);
    return replay;
}

void InputState::clear_all() {
    clear_io();
    unset_key_map();
    virtual_keys_.clear();
    for (auto& g : gamepads_) g = GamepadSlotState{};
}

void InputState::clear_io() {
    key_down_.fill(false);
    key_pressed_.fill(false);
    key_released_.fill(false);
    queued_key_down_.fill(false);
    queued_key_up_.fill(false);
    raw_key_down_.fill(false);
    frame_pressed_list_.clear();
    frame_released_list_.clear();
    mb_down_.fill(false);
    mb_pressed_.fill(false);
    mb_released_.fill(false);
    queued_mb_down_.fill(false);
    queued_mb_up_.fill(false);
    current_key_ = 0;
    last_key_ = 0;
    last_char_.clear();
    keyboard_string_.clear();
    current_mb_ = 0;
    last_mb_ = 0;
    queued_wheel_y_ = 0.0f;
    wheel_y_ = 0.0f;
}

void InputState::unset_key_map() noexcept {
    for (std::size_t i = 0; i < kMaxKeys; ++i) {
        key_map_[i] = static_cast<std::int32_t>(i);
    }
}

void InputState::set_key_map(std::int32_t key1, std::int32_t key2) {
    if (key1 >= 0 && static_cast<std::size_t>(key1) < kMaxKeys &&
        key2 >= 0 && static_cast<std::size_t>(key2) < kMaxKeys) {
        key_map_[static_cast<std::size_t>(key1)] = key2;
    }
}

std::int32_t InputState::get_key_map(std::int32_t key) const noexcept {
    if (key >= 0 && static_cast<std::size_t>(key) < kMaxKeys) {
        return key_map_[static_cast<std::size_t>(key)];
    }
    return key;
}

void InputState::snapshot_keyboard() {
    key_down_.fill(false);
    key_pressed_.fill(false);
    key_released_.fill(false);
    frame_pressed_list_.clear();
    frame_released_list_.clear();

    for (std::size_t k = 0; k < kMaxKeys; ++k) {
        const bool had_down = queued_key_down_[k];
        const bool had_up = queued_key_up_[k];
        const std::size_t mapped = static_cast<std::size_t>(key_map_[k]);
        key_pressed_[mapped] |= had_down;
        key_released_[mapped] |= had_up;
        key_down_[mapped] |= raw_key_down_[k];

        if (had_down) {
            current_key_ = static_cast<std::int32_t>(k);
            last_key_ = current_key_;
        }
        if (had_up && !raw_key_down_[k] && current_key_ == static_cast<std::int32_t>(k)) {
            current_key_ = 0;
        }
    }
    queued_key_down_.fill(false);
    queued_key_up_.fill(false);

    for (std::size_t k = 2; k < kMaxKeys; ++k) {
        if (key_pressed_[k]) frame_pressed_list_.push_back(static_cast<std::int32_t>(k));
        if (key_released_[k]) frame_released_list_.push_back(static_cast<std::int32_t>(k));
    }
}

void InputState::begin_frame() {
    mb_pressed_.fill(false);
    mb_released_.fill(false);
    for (std::size_t b = 1; b < kMaxMouseButtons; ++b) {
        if (queued_mb_down_[b]) {
            if (!mb_down_[b]) mb_pressed_[b] = true;
            mb_down_[b] = true;
            current_mb_ = static_cast<std::int32_t>(b);
            last_mb_ = current_mb_;
            queued_mb_down_[b] = false;
        }
        if (queued_mb_up_[b]) {
            if (mb_down_[b]) mb_released_[b] = true;
            mb_down_[b] = false;
            if (current_mb_ == static_cast<std::int32_t>(b)) current_mb_ = 0;
            queued_mb_up_[b] = false;
        }
    }

    wheel_y_ = queued_wheel_y_;
    queued_wheel_y_ = 0.0f;

    update_virtual_keys();
    snapshot_keyboard();
    for (auto& pad : gamepads_) {
        pad.button_pressed = pad.pending_pressed;
        pad.button_released = pad.pending_released;
        pad.pending_pressed.fill(false);
        pad.pending_released.fill(false);
    }
}

void InputState::queue_key(std::int32_t vk, bool down) {
    if (vk <= 0 || static_cast<std::size_t>(vk) >= kMaxKeys) return;
    const auto idx = static_cast<std::size_t>(vk);
    if (raw_key_down_[idx] == down) return;
    raw_key_down_[idx] = down;
    if (down) queued_key_down_[idx] = true;
    else queued_key_up_[idx] = true;
}

void InputState::on_key_down(std::int32_t vk, bool repeat, std::int32_t specific_vk) {
    if (vk == 8 && (repeat || !raw_key_down_[8]) && !keyboard_string_.empty()) {
        keyboard_string_.erase(last_codepoint_start(keyboard_string_));
        last_char_ = "\b";
    }
    if (!repeat) {
        queue_key(vk, true);
        queue_key(specific_vk, true);
    }
}

void InputState::on_key_up(std::int32_t vk, std::int32_t specific_vk) {
    queue_key(specific_vk, false);
    // SDL reports left/right Shift, Ctrl and Alt alongside their generic VK.
    if (specific_vk >= 160 && specific_vk <= 165 && key_down_direct(specific_vk ^ 1)) return;
    queue_key(vk, false);
}

void InputState::on_text_input(std::string_view utf8_text) {
    if (utf8_text.empty()) return;
    last_char_ = utf8_text.substr(last_codepoint_start(utf8_text));
    keyboard_string_.append(utf8_text.data(), utf8_text.size());
    const std::size_t length = utf8_codepoint_count(keyboard_string_);
    if (length > 1024u) {
        std::size_t offset = 0;
        for (std::size_t i = 0; i < length - 1024u; ++i) utf8_decode_next(keyboard_string_, offset);
        keyboard_string_.erase(0u, offset);
    }
}

void InputState::on_mouse_move(float window_px_x, float window_px_y) {
    win_mouse_x_ = window_px_x;
    win_mouse_y_ = window_px_y;
}

void InputState::on_mouse_button_down(std::int32_t mb) {
    if (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) {
        queued_mb_down_[static_cast<std::size_t>(mb)] = true;
    }
}

void InputState::on_mouse_button_up(std::int32_t mb) {
    if (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) {
        queued_mb_up_[static_cast<std::size_t>(mb)] = true;
    }
}

void InputState::on_mouse_wheel(float delta_y) {
    queued_wheel_y_ += delta_y;
}

void InputState::clear_key(std::int32_t vk) {
    if (vk == 1) {
        key_down_.fill(false);
        key_pressed_.fill(false);
        key_released_.fill(false);
        raw_key_down_.fill(false);
        queued_key_down_.fill(false);
        queued_key_up_.fill(false);
        return;
    }
    if (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys) {
        const auto mapped = static_cast<std::size_t>(vk);
        key_down_[mapped] = key_pressed_[mapped] = key_released_[mapped] = false;
        for (std::size_t k = 0; k < kMaxKeys; ++k) {
            if (key_map_[k] == vk) {
                raw_key_down_[k] = false;
                queued_key_down_[k] = queued_key_up_[k] = false;
            }
        }
    }
}

void InputState::clear_mouse(std::int32_t mb) {
    if (mb == -1) {
        mb_down_.fill(false);
        mb_pressed_.fill(false);
        mb_released_.fill(false);
        return;
    }
    if (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) {
        mb_down_[static_cast<std::size_t>(mb)] = false;
        mb_pressed_[static_cast<std::size_t>(mb)] = false;
        mb_released_[static_cast<std::size_t>(mb)] = false;
    }
}

void InputState::simulate_key_press(std::int32_t vk) {
    on_key_down(vk);
}

void InputState::simulate_key_release(std::int32_t vk) {
    on_key_up(vk);
}

void InputState::apply_replay_frame(const ReplayFrameInput& rf) {
    // A replay records both edges of a tap without their ordering. Preserve
    // its starting state when both edges occur in the same recorded step.
    std::array<bool, kMaxKeys> keep_held{};
    for (std::int32_t vk : rf.keys_pressed) {
        if (key_down_direct(vk)) keep_held[static_cast<std::size_t>(vk)] = true;
    }
    for (std::int32_t vk : rf.keys_pressed) on_key_down(vk, false);
    for (std::int32_t vk : rf.keys_released) {
        on_key_up(vk);
        if (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys && keep_held[static_cast<std::size_t>(vk)]) {
            on_key_down(vk);
        }
    }
}

bool InputState::key_down(std::int32_t vk) const noexcept {
    if (vk == 1) {
        for (std::size_t k = 2; k < kMaxKeys; ++k) if (key_down_[k]) return true;
        return false;
    }
    if (vk == 0) return !key_down(1);
    return vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys && key_down_[static_cast<std::size_t>(vk)];
}

bool InputState::key_down_direct(std::int32_t vk) const noexcept {
    return vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys && raw_key_down_[static_cast<std::size_t>(vk)];
}

bool InputState::key_pressed(std::int32_t vk) const noexcept {
    if (vk == 1) return !frame_pressed_list_.empty();
    if (vk == 0) return frame_pressed_list_.empty();
    return vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys && key_pressed_[static_cast<std::size_t>(vk)];
}

bool InputState::key_released(std::int32_t vk) const noexcept {
    if (vk == 1) return !frame_released_list_.empty();
    if (vk == 0) return frame_released_list_.empty();
    return vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys && key_released_[static_cast<std::size_t>(vk)];
}

bool InputState::mouse_down(std::int32_t mb) const noexcept {
    if (mb == -1) return mb_down_[1] || mb_down_[2] || mb_down_[3];
    if (mb == 0) return !mouse_down(-1);
    return (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) && mb_down_[static_cast<std::size_t>(mb)];
}

bool InputState::mouse_pressed(std::int32_t mb) const noexcept {
    if (mb == -1) return mb_pressed_[1] || mb_pressed_[2] || mb_pressed_[3];
    if (mb == 0) return !mouse_pressed(-1);
    return (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) && mb_pressed_[static_cast<std::size_t>(mb)];
}

bool InputState::mouse_released(std::int32_t mb) const noexcept {
    if (mb == -1) return mb_released_[1] || mb_released_[2] || mb_released_[3];
    if (mb == 0) return !mouse_released(-1);
    return (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) && mb_released_[static_cast<std::size_t>(mb)];
}

// ---------------------------------------------------------------------------
// Virtual Keys
// ---------------------------------------------------------------------------

void InputState::restore_virtual_keys(std::vector<VirtualKey> keys) {
    for (const VirtualKey& key : virtual_keys_) {
        if (key.alive && key.was_down) simulate_key_release(key.keycode);
    }
    virtual_keys_ = std::move(keys);
}

std::int32_t InputState::virtual_key_add(float x, float y, float w, float h, std::int32_t keycode) {
    auto slot = std::find_if(virtual_keys_.begin(), virtual_keys_.end(),
                             [](const VirtualKey& key) { return !key.alive; });
    if (slot == virtual_keys_.end()) {
        if (virtual_keys_.size() == kMaxVirtualKeys) return 0;
        virtual_keys_.emplace_back();
        slot = std::prev(virtual_keys_.end());
    }
    *slot = VirtualKey{};
    slot->id = static_cast<std::int32_t>(slot - virtual_keys_.begin()) + 1;
    slot->x = std::trunc(x);
    slot->y = std::trunc(y);
    slot->w = std::trunc(w);
    slot->h = std::trunc(h);
    slot->keycode = keycode;
    return slot->id;
}

void InputState::virtual_key_delete(std::int32_t id) {
    if (id <= 0 || static_cast<std::size_t>(id) > virtual_keys_.size()) return;
    VirtualKey& key = virtual_keys_[static_cast<std::size_t>(id - 1)];
    if (key.alive && key.was_down) simulate_key_release(key.keycode);
    key.alive = false;
    key.visible = false;
    key.was_down = false;
}

void InputState::virtual_key_show(std::int32_t id) {
    if (id > 0 && static_cast<std::size_t>(id) <= virtual_keys_.size()) {
        virtual_keys_[static_cast<std::size_t>(id - 1)].visible = true;
    }
}

void InputState::virtual_key_hide(std::int32_t id) {
    if (id > 0 && static_cast<std::size_t>(id) <= virtual_keys_.size()) {
        virtual_keys_[static_cast<std::size_t>(id - 1)].visible = false;
    }
}

void InputState::update_virtual_keys() {
    if (virtual_keys_.empty()) return;
    const bool down = mb_down_[1];
    const float mx = static_cast<float>(gui_mouse_x_);
    const float my = static_cast<float>(gui_mouse_y_);
    for (VirtualKey& vk : virtual_keys_) {
        if (!vk.alive) continue;
        const bool hit = down && mx >= vk.x && mx <= vk.x + vk.w && my >= vk.y && my <= vk.y + vk.h;
        if (hit && !vk.was_down) {
            simulate_key_press(vk.keycode);
        } else if (!hit && vk.was_down) {
            simulate_key_release(vk.keycode);
        }
        vk.was_down = hit;
    }
}

// ---------------------------------------------------------------------------
// Gamepads (GM gp_* constants 32769..32788)
// ---------------------------------------------------------------------------

int InputState::gm_gp_button_to_idx(int gm_btn) noexcept {
    // gp_face1=32769 .. gp_padr=32784
    const int idx = gm_btn - 32769;
    return (idx >= 0 && idx < 16) ? idx : -1;
}

int InputState::gm_gp_axis_to_idx(int gm_axis) noexcept {
    // gp_axislh=32785, gp_axislv=32786, gp_axisrh=32787, gp_axisrv=32788
    const int idx = gm_axis - 32785;
    return (idx >= 0 && idx < 4) ? idx : -1;
}

void InputState::update_gamepad_slot(
    std::size_t slot, bool connected, const std::string& desc,
    const std::array<float, 16>& btn_vals, const std::array<float, 4>& axes) {
    if (slot >= kMaxGamepads) return;
    GamepadSlotState& st = gamepads_[slot];
    st.connected = connected;
    st.description = desc;
    if (!connected) {
        st.button_val.fill(0.0f);
        st.button_down.fill(false);
        st.pending_pressed.fill(false);
        st.pending_released.fill(false);
        st.axes.fill(0.0f);
        return;
    }
    for (std::size_t i = 0; i < 16u; ++i) {
        st.button_val[i] = btn_vals[i];
        const bool now = (i == 6u || i == 7u) ? (btn_vals[i] >= st.button_threshold) : (btn_vals[i] >= 0.5f);
        st.pending_pressed[i] |= now && !st.button_down[i];
        st.pending_released[i] |= !now && st.button_down[i];
        st.button_down[i] = now;
    }
    st.axes = axes;
}

bool InputState::gamepad_is_connected(int slot) const noexcept {
    return slot >= 0 && static_cast<std::size_t>(slot) < kMaxGamepads && gamepads_[static_cast<std::size_t>(slot)].connected;
}

std::string InputState::gamepad_get_description(int slot) const {
    if (!gamepad_is_connected(slot)) return {};
    return gamepads_[static_cast<std::size_t>(slot)].description;
}

int InputState::gamepad_button_count(int slot) const noexcept {
    return gamepad_is_connected(slot) ? 16 : 0;
}

int InputState::gamepad_axis_count(int slot) const noexcept {
    return gamepad_is_connected(slot) ? 4 : 0;
}

float InputState::gamepad_axis_value(int slot, int gm_axis) const noexcept {
    if (!gamepad_is_connected(slot)) return 0.0f;
    const int idx = gm_gp_axis_to_idx(gm_axis);
    if (idx < 0) return 0.0f;
    const GamepadSlotState& st = gamepads_[static_cast<std::size_t>(slot)];
    const float v = st.axes[static_cast<std::size_t>(idx)];
    if (std::fabs(v) < st.axis_deadzone) return 0.0f;
    return v;
}

bool InputState::gamepad_button_check(int slot, int gm_btn) const noexcept {
    if (!gamepad_is_connected(slot)) return false;
    const int idx = gm_gp_button_to_idx(gm_btn);
    return idx >= 0 && gamepads_[static_cast<std::size_t>(slot)].button_down[static_cast<std::size_t>(idx)];
}

bool InputState::gamepad_button_check_pressed(int slot, int gm_btn) const noexcept {
    if (!gamepad_is_connected(slot)) return false;
    const int idx = gm_gp_button_to_idx(gm_btn);
    return idx >= 0 && gamepads_[static_cast<std::size_t>(slot)].button_pressed[static_cast<std::size_t>(idx)];
}

bool InputState::gamepad_button_check_released(int slot, int gm_btn) const noexcept {
    if (!gamepad_is_connected(slot)) return false;
    const int idx = gm_gp_button_to_idx(gm_btn);
    return idx >= 0 && gamepads_[static_cast<std::size_t>(slot)].button_released[static_cast<std::size_t>(idx)];
}

float InputState::gamepad_button_value(int slot, int gm_btn) const noexcept {
    if (!gamepad_is_connected(slot)) return 0.0f;
    const int idx = gm_gp_button_to_idx(gm_btn);
    return idx >= 0 ? gamepads_[static_cast<std::size_t>(slot)].button_val[static_cast<std::size_t>(idx)] : 0.0f;
}

void InputState::gamepad_set_axis_deadzone(int slot, float dz) noexcept {
    if (slot >= 0 && static_cast<std::size_t>(slot) < kMaxGamepads) {
        gamepads_[static_cast<std::size_t>(slot)].axis_deadzone = std::clamp(dz, 0.0f, 1.0f);
    }
}

float InputState::gamepad_get_axis_deadzone(int slot) const noexcept {
    if (slot >= 0 && static_cast<std::size_t>(slot) < kMaxGamepads) {
        return gamepads_[static_cast<std::size_t>(slot)].axis_deadzone;
    }
    return 0.0f;
}

void InputState::gamepad_set_button_threshold(int slot, float th) noexcept {
    if (slot >= 0 && static_cast<std::size_t>(slot) < kMaxGamepads) {
        gamepads_[static_cast<std::size_t>(slot)].button_threshold = std::clamp(th, 0.0f, 1.0f);
    }
}

float InputState::gamepad_get_button_threshold(int slot) const noexcept {
    if (slot >= 0 && static_cast<std::size_t>(slot) < kMaxGamepads) {
        return gamepads_[static_cast<std::size_t>(slot)].button_threshold;
    }
    return 0.5f;
}

} // namespace gms
