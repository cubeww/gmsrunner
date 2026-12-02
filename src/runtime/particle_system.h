#pragma once

#include "runtime/runner_random.h"
#include "wad/game_data.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gms {

class Renderer2D;

struct ParticleType {
    int shape = 0; // pt_shape_pixel..pt_shape_snow (0..13)
    std::int32_t sprite = -1;
    bool spr_animate = false;
    bool spr_stretch = false;
    bool spr_random = false;

    double size_min = 1.0, size_max = 1.0, size_incr = 0.0, size_wiggle = 0.0;
    double scale_x = 1.0, scale_y = 1.0;

    int color_mode = 0; // 0=1col, 1=2col, 2=3col, 3=mix, 4=rgb, 5=hsv
    std::uint32_t col1 = 0xFFFFFFu, col2 = 0xFFFFFFu, col3 = 0xFFFFFFu;
    int rmin = 255, rmax = 255, gmin = 255, gmax = 255, bmin = 255, bmax = 255;
    int hmin = 0, hmax = 255, smin = 0, smax = 255, vmin = 255, vmax = 255;

    double alpha1 = 1.0, alpha2 = 1.0, alpha3 = 1.0;
    bool blend_additive = false;

    double life_min = 100.0, life_max = 100.0;
    int step_number = 0;
    std::int32_t step_type = -1;
    int death_number = 0;
    std::int32_t death_type = -1;

    double speed_min = 0.0, speed_max = 0.0, speed_incr = 0.0, speed_wiggle = 0.0;
    double dir_min = 0.0, dir_max = 0.0, dir_incr = 0.0, dir_wiggle = 0.0;
    double grav_amount = 0.0, grav_dir = 270.0;
    double ang_min = 0.0, ang_max = 0.0, ang_incr = 0.0, ang_wiggle = 0.0;
    bool ang_relative = false;
};

struct ParticleInstance {
    std::int32_t type_id = -1;
    double x = 0.0, y = 0.0;
    double speed = 0.0, dir = 0.0;
    double angle = 0.0;
    double size = 1.0;
    double age = 0.0;
    double max_life = 100.0;
    std::uint32_t fixed_col = 0xFFFFFFu;
    bool use_fixed_col = false;
    double subimg = 0.0;
};

struct ParticleEmitter {
    double xmin = 0.0, xmax = 0.0, ymin = 0.0, ymax = 0.0;
    int shape = 0;        // 0=rect, 1=ellipse, 2=diamond, 3=line
    int distribution = 0; // 0=linear, 1=gaussian, 2=invgaussian
    std::int32_t stream_type = -1;
    double stream_number = 0.0;
    bool relative = false;
    bool enabled = true;
};

struct ParticleSystem {
    double depth = 0.0;
    double x = 0.0, y = 0.0;
    double angle = 0.0;
    std::uint32_t color = 0xFFFFFFu;
    float alpha = 1.0f;
    bool global_space = false;
    bool auto_update = true;
    bool auto_draw = true;
    std::int32_t asset_room = -1;
    bool managed_by_layer = false;
    bool old_to_new = true;
    std::int32_t next_emitter_id = 0;
    std::unordered_map<std::int32_t, ParticleEmitter> emitters;
    std::vector<ParticleInstance> particles;
};

// Complete GMS 1.x procedural particle systems, types, emitters, and built-in effects.
class ParticleManager {
public:
    void clear_all();

    // Particle types
    std::int32_t type_create();
    void type_destroy(std::int32_t id);
    void type_clear(std::int32_t id);
    [[nodiscard]] bool type_exists(std::int32_t id) const noexcept;
    [[nodiscard]] ParticleType* get_type(std::int32_t id) noexcept;
    [[nodiscard]] const ParticleType* get_type(std::int32_t id) const noexcept;

    // Particle systems
    std::int32_t system_create();
    std::int32_t system_create_from_asset(const GameData& data, std::int32_t psys_asset_id, RunnerRandom& rng);
    std::int32_t build_psem_type(const GameData& data, std::int32_t psem_idx, int depth = 0);
    void particles_burst_asset(std::int32_t sys_id, double x, double y, const GameData& data, std::int32_t psys_asset_id, RunnerRandom& rng);
    void system_destroy(std::int32_t id);
    void system_clear(std::int32_t id);
    [[nodiscard]] bool system_exists(std::int32_t id) const noexcept;
    [[nodiscard]] ParticleSystem* get_system(std::int32_t id) noexcept;
    [[nodiscard]] const ParticleSystem* get_system(std::int32_t id) const noexcept;
    void system_depth(std::int32_t id, double depth);
    void system_position(std::int32_t id, double x, double y);
    void system_angle(std::int32_t id, double angle);
    void system_color(std::int32_t id, std::uint32_t col, float alpha);
    void system_global_space(std::int32_t id, bool enable);
    void system_draw_order(std::int32_t id, bool oldtonew);
    void system_automatic_update(std::int32_t id, bool auto_u);
    void system_automatic_draw(std::int32_t id, bool auto_d);
    void system_update(std::int32_t id, RunnerRandom& rng);
    void system_drawit(std::int32_t id, Renderer2D& renderer) const;

    // Direct particle creation & queries
    void particles_create(std::int32_t sys_id, double x, double y, std::int32_t type_id, int count,
                          RunnerRandom& rng, bool override_col = false, std::uint32_t col = 0xFFFFFFu);
    void particles_clear(std::int32_t sys_id);
    [[nodiscard]] int particles_count(std::int32_t sys_id) const noexcept;

    // Emitters
    std::int32_t emitter_create(std::int32_t sys_id);
    void emitter_destroy(std::int32_t sys_id, std::int32_t em_id);
    void emitter_destroy_all(std::int32_t sys_id);
    [[nodiscard]] bool emitter_exists(std::int32_t sys_id, std::int32_t em_id) const noexcept;
    void emitter_region(std::int32_t sys_id, std::int32_t em_id, double xmin, double xmax, double ymin, double ymax, int shape, int distr);
    void emitter_burst(std::int32_t sys_id, std::int32_t em_id, std::int32_t type_id, double count, RunnerRandom& rng);
    void emitter_stream(std::int32_t sys_id, std::int32_t em_id, std::int32_t type_id, double count);
    void emitter_enable(std::int32_t sys_id, std::int32_t em_id, bool enabled);

    // Built-in effects (ef_explosion=0..ef_snow=11)
    void effect_create(bool above, int kind, double x, double y, int size, std::uint32_t col,
                       RunnerRandom& rng, double view_x = 0.0, double view_y = 0.0, double view_w = 640.0, double view_h = 480.0);
    void effect_clear();

    // Per-frame automatic update & depth-sorted draw enumeration
    void step_all_auto(RunnerRandom& rng, std::int32_t room);
    struct AutoDrawRef {
        std::int32_t sys_id = -1;
        double depth = 0.0;
    };
    void collect_auto_draw_systems(std::vector<AutoDrawRef>& out) const;

private:
    static double rand_range(RunnerRandom& rng, double a, double b) noexcept;
    static std::uint32_t lerp_bgr(std::uint32_t c1, std::uint32_t c2, double t) noexcept;
    static std::uint32_t hsv_to_bgr(double h_0_255, double s_0_255, double v_0_255) noexcept;
    std::unordered_map<std::int32_t, std::int32_t> asset_types_;
    void burst_region(std::int32_t sys_id, const ParticleEmitter& em, std::int32_t type_id, double count, RunnerRandom& rng);
    void sample_emitter_point(const ParticleEmitter& em, RunnerRandom& rng, double& ox, double& oy) const;
    void ensure_effect_systems();

    std::int32_t next_type_id_ = 0;
    std::int32_t next_sys_id_ = 0;
    std::unordered_map<std::int32_t, ParticleType> types_;
    std::unordered_map<std::int32_t, ParticleSystem> systems_;

    std::int32_t effect_sys_above_ = -1;
    std::int32_t effect_sys_below_ = -1;
    std::int32_t effect_types_[12]{-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
};

} // namespace gms
