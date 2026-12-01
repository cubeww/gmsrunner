#pragma once

namespace gms {

class GameRuntime;

// Registers the complete GMS 1.x Drag-and-Drop (DnD) `action_*` built-in suite.
void register_dnd_builtins(GameRuntime& runtime);

} // namespace gms
