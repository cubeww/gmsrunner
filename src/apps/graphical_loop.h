#pragma once

#include "gfx/renderer_2d.h"
#include "platform/sdl_host.h"
#include "runtime/game_runtime.h"

#include <algorithm>
#include <functional>

namespace gms {

// A display refresh may contain zero or several game steps. Only a game step
// runs Draw events. Idle refreshes and interrupted steps reuse the last display surface.
inline Status run_graphical_tick(
    GameRuntime& runtime, Renderer2D& renderer, const FrameInfo& frame,
    double& accumulator, bool single_step, const std::function<Status()>& after_step = {}) {
    const bool force_step = single_step || frame.frame_index == 0;
    if (!force_step) accumulator += std::min(frame.dt_seconds, 0.1);

    bool drew = false;
    const auto draw = [&] {
        runtime.render_frame(frame.drawable_width, frame.drawable_height);
        drew = true;
    };
    int steps = 0;
    while (steps < 4 && !runtime.is_game_ended()) {
        const double dt = 1.0 / std::max(1.0, runtime.target_fps());
        if (!force_step && accumulator < dt) break;
        if (!force_step) accumulator -= dt;

        runtime.update_room_mouse_coords(frame.drawable_width, frame.drawable_height);
        if (const Status s = runtime.step_frame(dt, draw); !s) return s;
        ++steps;
        if (after_step) {
            if (const Status s = after_step(); !s) return s;
        }
        if (force_step) break;
    }
    if (!drew && renderer.app_surface_width() > 0) {
        renderer.end_frame_and_present(frame.drawable_width, frame.drawable_height, true);
    }
    return Status::ok_result();
}

} // namespace gms
