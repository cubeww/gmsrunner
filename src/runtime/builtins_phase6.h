#pragma once

namespace gms {

class GameRuntime;

// Registers all Phase 6 subsystems: Box2D physics, Sequences & Animation Curves,
// Asset Particle Systems (PSEM/PSYS), Filter/Effect layers (FEDS), UI layers (UILR/Yoga),
// Async HTTP & Networking, Extensions, SWF/Spine & compat built-ins.
void register_phase6_builtins(GameRuntime& rt);
void register_phase6_physics_builtins(GameRuntime& rt);
void register_phase6_sequence_builtins(GameRuntime& rt);
void register_phase6_fx_ui_builtins(GameRuntime& rt);
void register_phase6_net_ext_builtins(GameRuntime& rt);
void register_phase6_compat_builtins(GameRuntime& rt);

} // namespace gms
