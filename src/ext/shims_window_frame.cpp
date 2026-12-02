#include "ext/extension_registry.h"

#include "runtime/game_runtime.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

namespace gms {

namespace {

struct WindowFrameState {
    bool ready = false;
    bool visible = true;
    bool topmost = false;
    std::int32_t x = 100;
    std::int32_t y = 100;
    std::int32_t w = 640;
    std::int32_t h = 480;
    std::int32_t min_w = -1;
    std::int32_t min_h = -1;
    std::int32_t max_w = -1;
    std::int32_t max_h = -1;
    std::uint32_t bg_color = 0;
    std::string caption;

    void sync_from_host(GameRuntime& rt) {
        const auto& wb = rt.window_bridge();
        if (wb.get_x) x = wb.get_x();
        if (wb.get_y) y = wb.get_y();
        if (wb.get_width) {
            const int ww = wb.get_width();
            if (ww > 0) w = ww;
        }
        if (wb.get_height) {
            const int wh = wb.get_height();
            if (wh > 0) h = wh;
        }
    }
};

} // namespace

// Cross-platform shim for YellowAfterlife's `window_frame` extension
// (used by `Sword of AlterKnight` on WAD 17).
void register_window_frame_shims(ExtensionRegistry& registry) {
    auto state = std::make_shared<WindowFrameState>();

    registry.register_shim("window_frame_init_raw", [state](GameRuntime& rt, const RValue* a, std::size_t n) {
        state->sync_from_host(rt);
        // Arg 1 (second arg) is buffer_get_address(b) containing [s32 x, s32 y, s32 w, s32 h, cstr caption]
        if (n >= 2u && a[1].is_ptr() && a[1].as_ptr() != nullptr) {
            const auto* bytes = static_cast<const std::uint8_t*>(a[1].as_ptr());
            std::int32_t rect[4]{};
            std::memcpy(rect, bytes, sizeof(rect));
            state->x = rect[0];
            state->y = rect[1];
            if (rect[2] > 0) state->w = rect[2];
            if (rect[3] > 0) state->h = rect[3];
            const char* cap = reinterpret_cast<const char*>(bytes + 16);
            if (cap && cap[0] != '\0') {
                state->caption = cap;
                if (rt.window_bridge().set_caption) rt.window_bridge().set_caption(state->caption);
            }
        }
        state->ready = true;
        state->visible = true;
        return RValue::make_real(1.0);
    });

    registry.register_shim("window_frame_cleanup_raw", [state](GameRuntime&, const RValue*, std::size_t) {
        state->ready = false;
        return RValue::make_real(1.0);
    });

    registry.register_shim("window_frame_set_visible_raw", [state](GameRuntime&, const RValue* a, std::size_t n) {
        if (n >= 1u) state->visible = a[0].as_bool();
        return RValue::make_real(1.0);
    });

    registry.register_shim("window_frame_get_rect_raw", [state](GameRuntime& rt, const RValue* a, std::size_t n) {
        state->sync_from_host(rt);
        if (n >= 1u && a[0].is_ptr() && a[0].as_ptr() != nullptr) {
            auto* dst = static_cast<std::int32_t*>(a[0].as_ptr());
            dst[0] = state->x;
            dst[1] = state->y;
            dst[2] = state->w;
            dst[3] = state->h;
        }
        return RValue::make_real(1.0);
    });

    registry.register_shim("window_frame_get_x", [state](GameRuntime& rt, const RValue*, std::size_t) {
        state->sync_from_host(rt);
        return RValue::make_real(static_cast<double>(state->x));
    });
    registry.register_shim("window_frame_get_y", [state](GameRuntime& rt, const RValue*, std::size_t) {
        state->sync_from_host(rt);
        return RValue::make_real(static_cast<double>(state->y));
    });
    registry.register_shim("window_frame_get_width", [state](GameRuntime& rt, const RValue*, std::size_t) {
        state->sync_from_host(rt);
        return RValue::make_real(static_cast<double>(state->w));
    });
    registry.register_shim("window_frame_get_height", [state](GameRuntime& rt, const RValue*, std::size_t) {
        state->sync_from_host(rt);
        return RValue::make_real(static_cast<double>(state->h));
    });

    registry.register_shim("window_frame_set_region", [state](GameRuntime& rt, const RValue* a, std::size_t n) {
        if (n >= 4u) {
            state->x = a[0].as_int32();
            state->y = a[1].as_int32();
            state->w = a[2].as_int32();
            state->h = a[3].as_int32();
            if (rt.window_bridge().set_position) rt.window_bridge().set_position(state->x, state->y);
            if (rt.window_bridge().set_size && state->w > 0 && state->h > 0) {
                rt.window_bridge().set_size(state->w, state->h);
            }
        }
        return RValue::make_real(1.0);
    });

    registry.register_shim("window_frame_set_caption", [state](GameRuntime& rt, const RValue* a, std::size_t n) {
        if (n >= 1u) {
            state->caption = a[0].to_gml_string();
            if (rt.window_bridge().set_caption) rt.window_bridge().set_caption(state->caption);
        }
        return RValue::make_real(1.0);
    });
    registry.register_shim("window_frame_get_caption", [state](GameRuntime&, const RValue*, std::size_t) {
        return RValue::make_string(state->caption);
    });

    registry.register_shim("window_frame_set_min_size", [state](GameRuntime&, const RValue* a, std::size_t n) {
        if (n >= 2u) { state->min_w = a[0].as_int32(); state->min_h = a[1].as_int32(); }
        return RValue::make_real(1.0);
    });
    registry.register_shim("window_frame_set_max_size", [state](GameRuntime&, const RValue* a, std::size_t n) {
        if (n >= 2u) { state->max_w = a[0].as_int32(); state->max_h = a[1].as_int32(); }
        return RValue::make_real(1.0);
    });
    registry.register_shim("window_frame_set_background", [state](GameRuntime&, const RValue* a, std::size_t n) {
        if (n >= 1u) state->bg_color = static_cast<std::uint32_t>(a[0].as_int64()) & 0xFFFFFFu;
        return RValue::make_real(1.0);
    });
    registry.register_shim("window_frame_get_background", [state](GameRuntime&, const RValue*, std::size_t) {
        return RValue::make_real(static_cast<double>(state->bg_color));
    });
    registry.register_shim("window_frame_has_focus", [](GameRuntime& rt, const RValue*, std::size_t) {
        return RValue::make_real((!rt.window_bridge().has_focus || rt.window_bridge().has_focus()) ? 1.0 : 0.0);
    });
    registry.register_shim("window_frame_force_focus", [](GameRuntime&, const RValue*, std::size_t) {
        return RValue::make_real(1.0);
    });
    registry.register_shim("window_frame_get_active", [](GameRuntime& rt, const RValue*, std::size_t) {
        return RValue::make_real((!rt.window_bridge().has_focus || rt.window_bridge().has_focus()) ? 1.0 : 0.0);
    });
    registry.register_shim("window_frame_set_topmost", [state](GameRuntime&, const RValue* a, std::size_t n) {
        if (n >= 1u) state->topmost = a[0].as_bool();
        return RValue::make_real(1.0);
    });
    registry.register_shim("window_frame_get_topmost", [state](GameRuntime&, const RValue*, std::size_t) {
        return RValue::make_real(state->topmost ? 1.0 : 0.0);
    });
    registry.register_shim("window_frame_set_fullscreen_raw", [](GameRuntime& rt, const RValue* a, std::size_t n) {
        if (n >= 1u && rt.window_bridge().set_fullscreen) rt.window_bridge().set_fullscreen(a[0].as_bool());
        return RValue::make_real(1.0);
    });
}

} // namespace gms
