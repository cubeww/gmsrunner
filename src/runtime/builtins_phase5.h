#pragma once

namespace gms {

class GameRuntime;

// Registers all Phase 5 GMS 2.x / WAD 16-17 graphics, shader, vertex buffer, camera,
// layer, tilemap, nine-slice, SDF font, buffer, audio group, time source, tag, and
// modern GML standard library built-in functions.
void register_phase5_builtins(GameRuntime& rt);
void register_phase5_gfx_builtins(GameRuntime& rt);
void register_phase5_std_builtins(GameRuntime& rt);

} // namespace gms
