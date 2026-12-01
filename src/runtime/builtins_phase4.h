#pragma once

namespace gms {

class GameRuntime;

// Registers all Phase 4 GMS 1.x compatibility built-in functions onto runtime.vm():
// - Surfaces, views, legacy tiles, dynamic sprites/backgrounds/fonts
// - Legacy 3D (d3d_*, d3d_model_*, matrix_*) and extended 2D primitives
// - Procedural particles and built-in effects
// - Paths and timelines
// - Precise collisions, geometry helpers, and motion planning (mp_*)
// - Data structures (ds_*) and JSON
// - Sandboxed INI, file_text, file_bin, file_find, directory, filename, buffer, base64, MD5
// - Legacy sound_* facade, music, 3D audio emitter/listener, streams
// - Gamepad, joystick, virtual keys, device_mouse, clipboard, window/display, highscore, date, OS, math/string
void register_phase4_builtins(GameRuntime& runtime);

// Internal split registration helpers
void register_phase4_gfx_builtins(GameRuntime& runtime);
void register_phase4_sys_builtins(GameRuntime& runtime);

} // namespace gms
