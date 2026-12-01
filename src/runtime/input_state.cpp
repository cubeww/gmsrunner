#include "runtime/input_state.h"

#include "core/log.h"
#include "platform/vfs.h"

#include <yyjson.h>

#include <cstdlib>

namespace gms {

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

    std::size_t idx = 0;
    std::size_t max_idx = 0;
    yyjson_val* key = nullptr;
    yyjson_val* val = nullptr;
    yyjson_obj_foreach(root, idx, max_idx, key, val) {
        const char* kstr = yyjson_get_str(key);
        if (kstr == nullptr || !yyjson_is_obj(val)) continue;
        const std::uint64_t frame_no = static_cast<std::uint64_t>(std::strtoull(kstr, nullptr, 10));
        if (frame_no > replay.max_frame) {
            replay.max_frame = frame_no;
        }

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
    key_down_.fill(false);
    key_pressed_.fill(false);
    key_released_.fill(false);
    queued_key_down_.fill(false);
    queued_key_up_.fill(false);
    queued_key_final_state_.fill(false);
    frame_pressed_list_.clear();
    frame_released_list_.clear();
    mb_down_.fill(false);
    mb_pressed_.fill(false);
    mb_released_.fill(false);
    queued_mb_down_.fill(false);
    queued_mb_up_.fill(false);
    current_key_ = 0;
    last_key_ = 0;
    queued_wheel_y_ = 0.0f;
    wheel_y_ = 0.0f;
}

void InputState::begin_frame() {
    key_pressed_.fill(false);
    key_released_.fill(false);
    frame_pressed_list_.clear();
    frame_released_list_.clear();

    for (std::size_t k = 0; k < kMaxKeys; ++k) {
        const bool had_down = queued_key_down_[k];
        const bool had_up = queued_key_up_[k];
        if (!had_down && !had_up) {
            continue;
        }
        if (had_down && had_up) {
            // Both press and release occurred within the same frame: fire both edges and
            // preserve the final held state (up->down->up stays false; down->up->down stays true).
            key_pressed_[k] = true;
            frame_pressed_list_.push_back(static_cast<std::int32_t>(k));
            key_released_[k] = true;
            frame_released_list_.push_back(static_cast<std::int32_t>(k));
            key_down_[k] = queued_key_final_state_[k];
            current_key_ = key_down_[k] ? static_cast<std::int32_t>(k) : 0;
            last_key_ = static_cast<std::int32_t>(k);
        } else if (had_down) {
            if (!key_down_[k]) {
                key_pressed_[k] = true;
                frame_pressed_list_.push_back(static_cast<std::int32_t>(k));
            }
            key_down_[k] = true;
            current_key_ = static_cast<std::int32_t>(k);
            last_key_ = current_key_;
        } else if (had_up) {
            if (key_down_[k]) {
                key_released_[k] = true;
                frame_released_list_.push_back(static_cast<std::int32_t>(k));
            }
            key_down_[k] = false;
            if (current_key_ == static_cast<std::int32_t>(k)) {
                current_key_ = 0;
            }
        }
        queued_key_down_[k] = false;
        queued_key_up_[k] = false;
    }

    mb_pressed_.fill(false);
    mb_released_.fill(false);
    for (std::size_t b = 1; b < kMaxMouseButtons; ++b) {
        if (queued_mb_down_[b]) {
            if (!mb_down_[b]) {
                mb_pressed_[b] = true;
            }
            mb_down_[b] = true;
            queued_mb_down_[b] = false;
        }
        if (queued_mb_up_[b]) {
            if (mb_down_[b]) {
                mb_released_[b] = true;
            }
            mb_down_[b] = false;
            queued_mb_up_[b] = false;
        }
    }

    wheel_y_ = queued_wheel_y_;
    queued_wheel_y_ = 0.0f;
}

void InputState::on_key_down(std::int32_t vk, bool repeat) {
    if (vk <= 0 || static_cast<std::size_t>(vk) >= kMaxKeys) return;
    if (!repeat) {
        const std::size_t idx = static_cast<std::size_t>(vk);
        queued_key_down_[idx] = true;
        queued_key_final_state_[idx] = true;
    }
}

void InputState::on_key_up(std::int32_t vk) {
    if (vk <= 0 || static_cast<std::size_t>(vk) >= kMaxKeys) return;
    const std::size_t idx = static_cast<std::size_t>(vk);
    queued_key_up_[idx] = true;
    queued_key_final_state_[idx] = false;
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
    if (vk == 1) { // vk_anykey clears all
        key_down_.fill(false);
        key_pressed_.fill(false);
        key_released_.fill(false);
        return;
    }
    if (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys) {
        key_down_[static_cast<std::size_t>(vk)] = false;
        key_pressed_[static_cast<std::size_t>(vk)] = false;
        key_released_[static_cast<std::size_t>(vk)] = false;
    }
}

void InputState::apply_replay_frame(const ReplayFrameInput& rf) {
    // When a replay frame records both press and release for the same key:
    // - If currently down, it was released then re-pressed -> final state remains down.
    // - If currently up, it was pressed then released -> final state remains up.
    for (std::int32_t vk : rf.keys_pressed) {
        on_key_down(vk, false);
    }
    for (std::int32_t vk : rf.keys_released) {
        const bool also_pressed =
            (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys) && queued_key_down_[static_cast<std::size_t>(vk)];
        const bool prev_down =
            (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys) && key_down_[static_cast<std::size_t>(vk)];
        on_key_up(vk);
        if (also_pressed) {
            queued_key_final_state_[static_cast<std::size_t>(vk)] = prev_down;
        }
    }
}

bool InputState::key_down(std::int32_t vk) const noexcept {
    if (vk == 1) { // vk_anykey
        for (std::size_t k = 2; k < kMaxKeys; ++k) {
            if (key_down_[k]) return true;
        }
        return false;
    }
    if (vk == 0) { // vk_nokey
        return !key_down(1);
    }
    if (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys) {
        return key_down_[static_cast<std::size_t>(vk)];
    }
    return false;
}

bool InputState::key_pressed(std::int32_t vk) const noexcept {
    if (vk == 1) {
        return !frame_pressed_list_.empty();
    }
    if (vk == 0) {
        return frame_pressed_list_.empty();
    }
    if (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys) {
        return key_pressed_[static_cast<std::size_t>(vk)];
    }
    return false;
}

bool InputState::key_released(std::int32_t vk) const noexcept {
    if (vk == 1) {
        return !frame_released_list_.empty();
    }
    if (vk == 0) {
        return frame_released_list_.empty();
    }
    if (vk > 0 && static_cast<std::size_t>(vk) < kMaxKeys) {
        return key_released_[static_cast<std::size_t>(vk)];
    }
    return false;
}

bool InputState::mouse_down(std::int32_t mb) const noexcept {
    if (mb == -1) { // mb_any
        return mb_down_[1] || mb_down_[2] || mb_down_[3];
    }
    if (mb == 0) { // mb_none
        return !mouse_down(-1);
    }
    if (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) {
        return mb_down_[static_cast<std::size_t>(mb)];
    }
    return false;
}

bool InputState::mouse_pressed(std::int32_t mb) const noexcept {
    if (mb == -1) {
        return mb_pressed_[1] || mb_pressed_[2] || mb_pressed_[3];
    }
    if (mb == 0) {
        return !mouse_pressed(-1);
    }
    if (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) {
        return mb_pressed_[static_cast<std::size_t>(mb)];
    }
    return false;
}

bool InputState::mouse_released(std::int32_t mb) const noexcept {
    if (mb == -1) {
        return mb_released_[1] || mb_released_[2] || mb_released_[3];
    }
    if (mb == 0) {
        return !mouse_released(-1);
    }
    if (mb > 0 && static_cast<std::size_t>(mb) < kMaxMouseButtons) {
        return mb_released_[static_cast<std::size_t>(mb)];
    }
    return false;
}

} // namespace gms
