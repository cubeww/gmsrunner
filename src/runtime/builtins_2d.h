#pragma once

namespace gms {

class GameRuntime;

// Registers all Phase 3 2D drawing, collision, motion, input, audio, room, window,
// math/string, asset query, and classic DnD action_* built-in functions onto runtime.vm().
void register_2d_builtins(GameRuntime& runtime);

} // namespace gms
