#include "runtime/builtins_phase6.h"

#include "physics/physics_world.h"
#include "runtime/game_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace gms {

namespace {

inline GameRuntime* rt(Vm& vm) noexcept {
    return static_cast<GameRuntime*>(vm.user_data());
}

inline InstanceObject* as_inst(YYObjectBase* obj) noexcept {
    return (obj != nullptr && obj->object_kind() == ObjectKind::Instance)
        ? static_cast<InstanceObject*>(obj) : nullptr;
}

template <typename Fn>
void for_each_target_instance(Vm& vm, YYObjectBase* self, std::int32_t target, Fn&& fn) {
    if (target == -1) { // self
        if (auto* inst = as_inst(self); inst != nullptr && !inst->destroyed) fn(*inst);
        return;
    }
    if (target == -3) { // all
        for (const auto& inst : vm.instances()) {
            if (inst && !inst->destroyed) fn(*inst);
        }
        return;
    }
    if (target >= 100000) {
        if (auto* inst = vm.find_instance_by_id(target); inst != nullptr && !inst->destroyed) {
            fn(*inst);
        }
        return;
    }
    if (target >= 0) {
        for (const auto& inst : vm.instances()) {
            if (inst && !inst->destroyed && vm.is_object_or_ancestor(inst->object_index, target)) {
                fn(*inst);
            }
        }
    }
}

void write_particle_data_to_buffer(
    FileIniManager& files, std::int32_t buf_id, const PhysicsParticle& p, std::uint32_t flags) {
    // GM phy_particle_data_flag_* bits:
    // 1=typeflags, 2=position, 4=velocity, 8=colour, 16=category
    // FileIniManager data types: 5=u32, 6=s32, 8=f32
    if ((flags & 1u) != 0u) files.buffer_write(buf_id, 5, RValue::make_real(static_cast<double>(p.flags)));
    if ((flags & 2u) != 0u) {
        files.buffer_write(buf_id, 8, RValue::make_real(p.x));
        files.buffer_write(buf_id, 8, RValue::make_real(p.y));
    }
    if ((flags & 4u) != 0u) {
        files.buffer_write(buf_id, 8, RValue::make_real(p.vx));
        files.buffer_write(buf_id, 8, RValue::make_real(p.vy));
    }
    if ((flags & 8u) != 0u) {
        const auto alpha = static_cast<std::uint32_t>(std::clamp(p.alpha, 0.0f, 1.0f) * 255.0f);
        const auto argb = (alpha << 24) | ((p.color & 0xffu) << 16) |
                          (p.color & 0xff00u) | ((p.color >> 16) & 0xffu);
        files.buffer_write(buf_id, 5, RValue::make_real(argb));
    }
    if ((flags & 16u) != 0u) files.buffer_write(buf_id, 6, RValue::make_real(static_cast<double>(p.category)));
}

} // namespace

void register_phase6_physics_builtins(GameRuntime& runtime) {
    Vm& vm = runtime.vm();

    // -----------------------------------------------------------------------
    // Built-in phy_* instance variables
    // -----------------------------------------------------------------------
    auto reg_inst_var = [&](std::string_view name, BuiltinVarGetFn g, BuiltinVarSetFn s) {
        vm.register_builtin_var(name, g, s, true);
    };

    reg_inst_var("phy_rotation",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_rotation(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_rotation(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_position_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().has_body(inst->instance_id) ? r->physics().get_phy_position_x(inst->instance_id) : inst->x);
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_position_x(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_position_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().has_body(inst->instance_id) ? r->physics().get_phy_position_y(inst->instance_id) : inst->y);
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_position_y(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_position_xprevious",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_position_xprevious(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_position_yprevious",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_position_yprevious(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_angular_velocity",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_angular_velocity(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_angular_velocity(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_linear_velocity_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_linear_velocity_x(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_linear_velocity_x(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_linear_velocity_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_linear_velocity_y(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_linear_velocity_y(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_speed_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_speed_x(inst->instance_id, r->target_fps()));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_speed_x(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_speed_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_speed_y(inst->instance_id, r->target_fps()));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_speed_y(*inst, val.as_real(), r->target_fps());
            return true;
        });

    reg_inst_var("phy_speed",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_speed(inst->instance_id, r->target_fps()));
            return true;
        }, nullptr);

    reg_inst_var("phy_linear_damping",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_linear_damping(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_linear_damping(inst->instance_id, val.as_real());
            return true;
        });

    reg_inst_var("phy_angular_damping",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_angular_damping(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_angular_damping(inst->instance_id, val.as_real());
            return true;
        });

    reg_inst_var("phy_bullet",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_bullet(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_bullet(inst->instance_id, val.as_bool());
            return true;
        });

    reg_inst_var("phy_fixed_rotation",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_fixed_rotation(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_fixed_rotation(inst->instance_id, val.as_bool());
            return true;
        });

    reg_inst_var("phy_active",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_active(inst->instance_id));
            return true;
        },
        [](Vm& v, YYObjectBase* t, std::int32_t, const RValue& val) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            r->physics().set_phy_active(inst->instance_id, val.as_bool());
            return true;
        });

    reg_inst_var("phy_mass",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_mass(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_inertia",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_inertia(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_com_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_com_x(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_com_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_real(r->physics().get_phy_com_y(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_dynamic",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_dynamic(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_kinematic",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_kinematic(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_sleeping",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            out = RValue::make_bool(r->physics().get_phy_sleeping(inst->instance_id));
            return true;
        }, nullptr);

    reg_inst_var("phy_collision_points",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            out = RValue::make_real(st ? static_cast<double>(st->point_count) : 0.0);
            return true;
        }, nullptr);

    reg_inst_var("phy_collision_x",
        [](Vm& v, YYObjectBase* t, std::int32_t idx, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            if (!st || st->col_x.empty()) { out = RValue::make_real(0.0); return true; }
            const std::size_t i = (idx >= 0 && static_cast<std::size_t>(idx) < st->col_x.size()) ? static_cast<std::size_t>(idx) : 0u;
            out = RValue::make_real(st->col_x[i]);
            return true;
        }, nullptr);

    reg_inst_var("phy_collision_y",
        [](Vm& v, YYObjectBase* t, std::int32_t idx, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            if (!st || st->col_y.empty()) { out = RValue::make_real(0.0); return true; }
            const std::size_t i = (idx >= 0 && static_cast<std::size_t>(idx) < st->col_y.size()) ? static_cast<std::size_t>(idx) : 0u;
            out = RValue::make_real(st->col_y[i]);
            return true;
        }, nullptr);

    reg_inst_var("phy_col_normal_x",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            out = RValue::make_real(st ? st->normal_x : 0.0);
            return true;
        }, nullptr);

    reg_inst_var("phy_col_normal_y",
        [](Vm& v, YYObjectBase* t, std::int32_t, RValue& out) {
            auto* r = rt(v); auto* inst = as_inst(t);
            if (!r || !inst) return false;
            const auto* st = r->physics().get_collision_state(inst->instance_id);
            out = RValue::make_real(st ? st->normal_y : 0.0);
            return true;
        }, nullptr);

    // -----------------------------------------------------------------------
    // World functions
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_world_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v)) {
            const float ptm = (n >= 1u) ? static_cast<float>(a[0].as_real()) : 0.1f;
            r->physics().create_world(ptm, 0.0f, 10.0f, r->target_fps());
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_world_gravity", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            r->physics().set_gravity(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_world_update_speed", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().set_update_speed(a[0].as_real());
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_world_update_iterations", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().set_update_iterations(a[0].as_int32());
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_world_draw_debug", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && r->renderer() != nullptr) {
            const std::uint32_t flags = (n >= 1u) ? static_cast<std::uint32_t>(a[0].as_int32()) : (kPhyDebugRenderShape | kPhyDebugRenderJoint);
            r->physics().draw_world_debug(*r->renderer(), flags);
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_pause_enable", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().set_paused(a[0].as_bool());
        return RValue::make_real(0.0);
    });

    // -----------------------------------------------------------------------
    // Fixture functions
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_fixture_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v);
        return RValue::make_real(r ? static_cast<double>(r->physics().fixture_create()) : -1.0);
    });

    vm.register_builtin("physics_fixture_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().fixture_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_circle_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                fd->shape_kind = PhysicsShapeKind::Circle;
                fd->radius = static_cast<float>(a[1].as_real()) * r->physics().pixel_to_meter();
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_box_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                const float s = r->physics().pixel_to_meter();
                fd->shape_kind = PhysicsShapeKind::Box;
                fd->half_w = static_cast<float>(a[1].as_real()) * s;
                fd->half_h = static_cast<float>(a[2].as_real()) * s;
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_edge_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 5u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                const float s = r->physics().pixel_to_meter();
                fd->shape_kind = PhysicsShapeKind::Edge;
                fd->edge_x1 = static_cast<float>(a[1].as_real()) * s;
                fd->edge_y1 = static_cast<float>(a[2].as_real()) * s;
                fd->edge_x2 = static_cast<float>(a[3].as_real()) * s;
                fd->edge_y2 = static_cast<float>(a[4].as_real()) * s;
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_polygon_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                fd->shape_kind = PhysicsShapeKind::Polygon;
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_chain_shape", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                fd->shape_kind = PhysicsShapeKind::Chain;
                fd->chain_loop = a[1].as_bool();
                fd->points.clear();
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_add_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) {
            if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) {
                const float s = r->physics().pixel_to_meter();
                fd->points.push_back(Vec2f{static_cast<float>(a[1].as_real()) * s, static_cast<float>(a[2].as_real()) * s});
            }
        }
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_fixture_set_density", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->density = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_friction", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->friction = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_restitution", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->restitution = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_linear_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->linear_damping = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_angular_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->angular_damping = static_cast<float>(a[1].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_collision_group", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->collision_group = static_cast<std::int16_t>(a[1].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_sensor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->is_sensor = a[1].as_bool();
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_awake", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->awake = a[1].as_bool();
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_fixture_set_kinematic", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) if (auto* fd = r->physics().get_fixture_def(a[0].as_int32())) fd->kinematic = (n < 2u || a[1].as_bool());
        return RValue::make_real(0.0);
    });

    auto bind_fn = [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(-1.0);
        const std::int32_t fix_id = a[0].as_int32();
        const std::int32_t target = a[1].as_int32();
        const float xo = (n >= 4u) ? static_cast<float>(a[2].as_real()) : 0.0f;
        const float yo = (n >= 4u) ? static_cast<float>(a[3].as_real()) : 0.0f;
        std::int32_t last_bound = -1;
        for_each_target_instance(v, self, target, [&](InstanceObject& inst) {
            last_bound = r->physics().bind_fixture(fix_id, inst, xo, yo, false);
        });
        return RValue::make_real(static_cast<double>(last_bound));
    };
    vm.register_builtin("physics_fixture_bind", bind_fn);
    vm.register_builtin("physics_fixture_bind_ext", bind_fn);

    vm.register_builtin("physics_remove_fixture", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(0.0);
        const std::int32_t target = a[0].as_int32();
        const std::int32_t bound_id = a[1].as_int32();
        for_each_target_instance(v, self, target, [&](InstanceObject& inst) {
            r->physics().remove_bound_fixture(inst.instance_id, bound_id);
        });
        return RValue::make_real(0.0);
    });

    vm.register_builtin("physics_get_density", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_real((r && inst && n >= 1u) ? r->physics().get_fixture_density(inst->instance_id, a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_get_friction", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_real((r && inst && n >= 1u) ? r->physics().get_fixture_friction(inst->instance_id, a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_get_restitution", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        return RValue::make_real((r && inst && n >= 1u) ? r->physics().get_fixture_restitution(inst->instance_id, a[0].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_set_density", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self)) r->physics().set_fixture_density(inst->instance_id, a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_set_friction", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self)) r->physics().set_fixture_friction(inst->instance_id, a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_set_restitution", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) if (auto* inst = as_inst(self)) r->physics().set_fixture_restitution(inst->instance_id, a[0].as_int32(), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });

    // -----------------------------------------------------------------------
    // Forces, impulses, mass, overlap, debug
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_apply_force", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_force(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                     static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_impulse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_impulse(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                       static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_local_force", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_local_force(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                           static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_local_impulse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().apply_local_impulse(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                             static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_torque", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) if (auto* inst = as_inst(self))
            r->physics().apply_torque(inst->instance_id, static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_apply_angular_impulse", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) if (auto* inst = as_inst(self))
            r->physics().apply_angular_impulse(inst->instance_id, static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_mass_properties", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u) if (auto* inst = as_inst(self))
            r->physics().set_mass_properties(inst->instance_id, static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                             static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_draw_debug", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v); r && r->renderer() != nullptr) if (auto* inst = as_inst(self))
            r->physics().draw_instance_debug(*r->renderer(), inst->instance_id);
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_test_overlap", [](Vm& v, YYObjectBase* self, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); auto* inst = as_inst(self);
        if (!r || !inst || n < 4u) return RValue::make_bool(false);
        const float x = static_cast<float>(a[0].as_real());
        const float y = static_cast<float>(a[1].as_real());
        const float ang = static_cast<float>(a[2].as_real());
        const std::int32_t target = a[3].as_int32();
        bool hit = false;
        for_each_target_instance(v, self, target, [&](InstanceObject& other) {
            if (!hit && r->physics().test_overlap(inst->instance_id, other.instance_id, x, y, ang)) {
                hit = true;
            }
        });
        return RValue::make_bool(hit);
    });

    // -----------------------------------------------------------------------
    // Joints
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_joint_distance_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_distance_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            a[6].as_bool())));
    });
    vm.register_builtin("physics_joint_rope_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_rope_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), a[7].as_bool())));
    });
    vm.register_builtin("physics_joint_revolute_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 11u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_revolute_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            a[6].as_bool(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            a[9].as_bool(), a[10].as_bool())));
    });
    vm.register_builtin("physics_joint_prismatic_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 13u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_prismatic_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            a[8].as_bool(), static_cast<float>(a[9].as_real()), static_cast<float>(a[10].as_real()),
            a[11].as_bool(), a[12].as_bool())));
    });
    vm.register_builtin("physics_joint_pulley_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 12u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_pulley_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
            static_cast<float>(a[8].as_real()), static_cast<float>(a[9].as_real()),
            static_cast<float>(a[10].as_real()), a[11].as_bool())));
    });
    vm.register_builtin("physics_joint_wheel_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 12u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_wheel_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            a[6].as_bool(), static_cast<float>(a[7].as_real()), static_cast<float>(a[8].as_real()),
            static_cast<float>(a[9].as_real()), static_cast<float>(a[10].as_real()), a[11].as_bool())));
    });
    vm.register_builtin("physics_joint_weld_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_weld_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()), a[7].as_bool())));
    });
    vm.register_builtin("physics_joint_friction_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 7u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_friction_joint(
            a[0].as_int32(), a[1].as_int32(),
            static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()), a[6].as_bool())));
    });
    vm.register_builtin("physics_joint_gear_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 5u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().create_gear_joint(
            a[0].as_int32(), a[1].as_int32(), a[2].as_int32(), a[3].as_int32(), static_cast<float>(a[4].as_real()))));
    });
    vm.register_builtin("physics_joint_enable_motor", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().joint_enable_motor(a[0].as_int32(), a[1].as_bool());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_joint_get_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        return RValue::make_real((r && n >= 2u) ? r->physics().joint_get_value(a[0].as_int32(), a[1].as_int32()) : 0.0);
    });
    vm.register_builtin("physics_joint_set_value", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u) r->physics().joint_set_value(a[0].as_int32(), a[1].as_int32(), a[2].as_real());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_joint_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().joint_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });

    // -----------------------------------------------------------------------
    // Physics particle functions
    // -----------------------------------------------------------------------
    vm.register_builtin("physics_particle_set_radius", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_radius(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_radius", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_radius()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_density", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_density(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_density", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_density()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_damping(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_damping", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_damping()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_gravity_scale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_gravity_scale(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_gravity_scale", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_gravity_scale()) : 1.0);
    });
    vm.register_builtin("physics_particle_set_max_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_set_max_count(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_max_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_get_max_count()) : 0.0);
    });
    vm.register_builtin("physics_particle_create", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 8u) return RValue::make_real(-1.0);
        return RValue::make_real(static_cast<double>(r->physics().particle_create(
            static_cast<std::uint32_t>(a[0].as_int32()),
            static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()),
            static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
            static_cast<std::uint32_t>(a[5].as_int32()), static_cast<float>(a[6].as_real()),
            static_cast<std::uint32_t>(a[7].as_int32()))));
    });
    vm.register_builtin("physics_particle_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_delete_region_circle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 3u)
            r->physics().particle_delete_region_circle(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()), static_cast<float>(a[2].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_delete_region_box", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 4u)
            r->physics().particle_delete_region_box(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()),
                                                    static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_delete_region_poly", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 1u) return RValue::make_real(0.0);
        std::vector<Vec2f> poly;
        if (a[0].is_array()) {
            const RefArray* arr = a[0].v.arr;
            for (std::size_t i = 0; i + 1u < arr->length(); i += 2u) {
                poly.push_back(Vec2f{static_cast<float>(arr->get(i).as_real()), static_cast<float>(arr->get(i + 1u).as_real())});
            }
        } else if (n >= 2u) {
            const std::int32_t list_id = a[0].as_int32();
            const std::int32_t sz = r->ds().list_size(list_id);
            for (std::int32_t i = 0; i + 1 < sz; i += 2) {
                poly.push_back(Vec2f{static_cast<float>(r->ds().list_find_value(list_id, i).as_real()),
                                     static_cast<float>(r->ds().list_find_value(list_id, i + 1).as_real())});
            }
        }
        r->physics().particle_delete_region_poly(poly);
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_count()) : 0.0);
    });
    vm.register_builtin("physics_particle_set_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_set_flags(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int32()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_set_category_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_set_category_flags(static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_set_group_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_set_group_flags(a[0].as_int32(), static_cast<std::uint32_t>(a[1].as_int32()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_get_group_flags", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->physics().particle_get_group_flags(a[0].as_int32())) : 0.0);
    });
    vm.register_builtin("physics_particle_group_begin", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 12u) {
            r->physics().particle_group_begin(
                static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()),
                static_cast<float>(a[2].as_real()), static_cast<float>(a[3].as_real()), static_cast<float>(a[4].as_real()),
                static_cast<float>(a[5].as_real()), static_cast<float>(a[6].as_real()), static_cast<float>(a[7].as_real()),
                static_cast<std::uint32_t>(a[8].as_int32()), static_cast<float>(a[9].as_real()),
                static_cast<float>(a[10].as_real()), static_cast<std::uint32_t>(a[11].as_int32()));
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_circle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_group_circle(static_cast<float>(a[0].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_box", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_group_box(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_polygon", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        if (auto* r = rt(v)) r->physics().particle_group_polygon();
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_add_point", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_group_add_point(static_cast<float>(a[0].as_real()), static_cast<float>(a[1].as_real()));
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_end", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue*, std::size_t) {
        auto* r = rt(v); return RValue::make_real(r ? static_cast<double>(r->physics().particle_group_end()) : -1.0);
    });
    vm.register_builtin("physics_particle_group_delete", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 1u) r->physics().particle_group_delete(a[0].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_join", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        if (auto* r = rt(v); r && n >= 2u) r->physics().particle_group_join(a[0].as_int32(), a[1].as_int32());
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_count", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v); return RValue::make_real((r && n >= 1u) ? static_cast<double>(r->physics().particle_group_count(a[0].as_int32())) : 0.0);
    });
    auto reg_group_stat = [&]<int Which>(const char* name) {
        vm.register_builtin(name, [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
            auto* r = rt(v);
            if (!r || n < 1u) return RValue::make_real(0.0);
            float x = 0, y = 0, vx = 0, vy = 0, m = 0;
            r->physics().particle_group_stats(a[0].as_int32(), x, y, vx, vy, m);
            if constexpr (Which == 0) return RValue::make_real(x);
            else if constexpr (Which == 1) return RValue::make_real(y);
            else if constexpr (Which == 2) return RValue::make_real(vx);
            else if constexpr (Which == 3) return RValue::make_real(vy);
            else if constexpr (Which == 4) return RValue::make_real(m);
            else return RValue::make_real(0.0);
        });
    };
    reg_group_stat.operator()<0>("physics_particle_group_get_x");
    reg_group_stat.operator()<1>("physics_particle_group_get_y");
    reg_group_stat.operator()<0>("physics_particle_group_get_centre_x");
    reg_group_stat.operator()<1>("physics_particle_group_get_centre_y");
    reg_group_stat.operator()<2>("physics_particle_group_get_vel_x");
    reg_group_stat.operator()<3>("physics_particle_group_get_vel_y");
    reg_group_stat.operator()<4>("physics_particle_group_get_mass");
    reg_group_stat.operator()<5>("physics_particle_group_get_inertia");
    reg_group_stat.operator()<5>("physics_particle_group_get_angle");
    reg_group_stat.operator()<5>("physics_particle_group_get_ang_vel");

    vm.register_builtin("physics_particle_get_data", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 2u) return RValue::make_real(0.0);
        const std::int32_t buf = a[0].as_int32();
        const auto cursor = r->files().buffer_tell(buf);
        const std::uint32_t flags = static_cast<std::uint32_t>(a[1].as_int32());
        int written = 0;
        for (const PhysicsParticle& p : r->physics().particles()) {
            if (!p.alive) continue;
            write_particle_data_to_buffer(r->files(), buf, p, flags);
            ++written;
        }
        r->files().buffer_seek(buf, 0, cursor);
        return RValue::make_real(static_cast<double>(written));
    });
    vm.register_builtin("physics_particle_get_data_particle", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        const std::int32_t pid = a[0].as_int32();
        const std::int32_t buf = a[1].as_int32();
        const auto cursor = r->files().buffer_tell(buf);
        const std::uint32_t flags = static_cast<std::uint32_t>(a[2].as_int32());
        for (const PhysicsParticle& p : r->physics().particles()) {
            if (p.alive && p.id == pid) {
                write_particle_data_to_buffer(r->files(), buf, p, flags);
                r->files().buffer_seek(buf, 0, cursor);
                return RValue::make_real(1.0);
            }
        }
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_group_get_data", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || n < 3u) return RValue::make_real(0.0);
        const std::int32_t gid = a[0].as_int32();
        const std::int32_t buf = a[1].as_int32();
        const auto cursor = r->files().buffer_tell(buf);
        const std::uint32_t flags = static_cast<std::uint32_t>(a[2].as_int32());
        int written = 0;
        for (const PhysicsParticle& p : r->physics().particles()) {
            if (p.alive && p.group_id == gid) {
                write_particle_data_to_buffer(r->files(), buf, p, flags);
                ++written;
            }
        }
        r->files().buffer_seek(buf, 0, cursor);
        return RValue::make_real(static_cast<double>(written));
    });
    vm.register_builtin("physics_particle_draw", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 4u) return RValue::make_real(0.0);
        r->physics().particle_draw(*r->renderer(),
            static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()),
            a[2].as_int32(), a[3].as_int32(), 1.0f, 1.0f, 0.0f, 0xFFFFFFu, 1.0f, false);
        return RValue::make_real(0.0);
    });
    vm.register_builtin("physics_particle_draw_ext", [](Vm& v, YYObjectBase*, YYObjectBase*, const RValue* a, std::size_t n) {
        auto* r = rt(v);
        if (!r || !r->renderer() || n < 9u) return RValue::make_real(0.0);
        r->physics().particle_draw(*r->renderer(),
            static_cast<std::uint32_t>(a[0].as_int32()), static_cast<std::uint32_t>(a[1].as_int32()),
            a[2].as_int32(), a[3].as_int32(),
            static_cast<float>(a[4].as_real()), static_cast<float>(a[5].as_real()),
            static_cast<float>(a[6].as_real()),
            static_cast<std::uint32_t>(a[7].as_int32()), static_cast<float>(a[8].as_real()), true);
        return RValue::make_real(0.0);
    });
}

} // namespace gms
