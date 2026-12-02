#include "runtime/particle_system.h"

#include "gfx/renderer_2d.h"

#include <algorithm>
#include <cmath>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg2Rad = kPi / 180.0;
constexpr std::size_t kMaxParticlesPerSystem = 20000u;

} // namespace

void ParticleManager::clear_all() {
    types_.clear();
    asset_types_.clear();
    systems_.clear();
    next_type_id_ = 0;
    next_sys_id_ = 0;
    effect_sys_above_ = -1;
    effect_sys_below_ = -1;
    for (int i = 0; i < 12; ++i) effect_types_[i] = -1;
}

double ParticleManager::rand_range(RunnerRandom& rng, double a, double b) noexcept {
    if (a == b) return a;
    if (a > b) std::swap(a, b);
    std::uniform_real_distribution<double> dist(a, b);
    return dist(rng);
}

std::uint32_t ParticleManager::lerp_bgr(std::uint32_t c1, std::uint32_t c2, double t) noexcept {
    t = std::clamp(t, 0.0, 1.0);
    const double r1 = static_cast<double>(c1 & 0xFFu), g1 = static_cast<double>((c1 >> 8u) & 0xFFu), b1 = static_cast<double>((c1 >> 16u) & 0xFFu);
    const double r2 = static_cast<double>(c2 & 0xFFu), g2 = static_cast<double>((c2 >> 8u) & 0xFFu), b2 = static_cast<double>((c2 >> 16u) & 0xFFu);
    const auto r = static_cast<std::uint32_t>(std::lround(r1 + (r2 - r1) * t)) & 0xFFu;
    const auto g = static_cast<std::uint32_t>(std::lround(g1 + (g2 - g1) * t)) & 0xFFu;
    const auto b = static_cast<std::uint32_t>(std::lround(b1 + (b2 - b1) * t)) & 0xFFu;
    return r | (g << 8u) | (b << 16u);
}

std::uint32_t ParticleManager::hsv_to_bgr(double h_0_255, double s_0_255, double v_0_255) noexcept {
    const double h = std::fmod(std::max(0.0, h_0_255), 255.0) / 255.0 * 6.0;
    const double s = std::clamp(s_0_255 / 255.0, 0.0, 1.0);
    const double v = std::clamp(v_0_255 / 255.0, 0.0, 1.0);
    const int i = static_cast<int>(std::floor(h)) % 6;
    const double f = h - std::floor(h);
    const double p = v * (1.0 - s);
    const double q = v * (1.0 - f * s);
    const double t = v * (1.0 - (1.0 - f) * s);
    double r = 0, g = 0, b = 0;
    switch (i) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
    return (static_cast<std::uint32_t>(std::lround(r * 255.0)) & 0xFFu) |
           ((static_cast<std::uint32_t>(std::lround(g * 255.0)) & 0xFFu) << 8u) |
           ((static_cast<std::uint32_t>(std::lround(b * 255.0)) & 0xFFu) << 16u);
}

std::int32_t ParticleManager::type_create() {
    const std::int32_t id = next_type_id_++;
    types_[id] = ParticleType{};
    return id;
}

void ParticleManager::type_destroy(std::int32_t id) { types_.erase(id); }
void ParticleManager::type_clear(std::int32_t id) {
    if (auto it = types_.find(id); it != types_.end()) it->second = ParticleType{};
}
bool ParticleManager::type_exists(std::int32_t id) const noexcept { return types_.find(id) != types_.end(); }
ParticleType* ParticleManager::get_type(std::int32_t id) noexcept {
    auto it = types_.find(id); return (it != types_.end()) ? &it->second : nullptr;
}
const ParticleType* ParticleManager::get_type(std::int32_t id) const noexcept {
    const auto it = types_.find(id); return (it != types_.end()) ? &it->second : nullptr;
}

std::int32_t ParticleManager::system_create() {
    const std::int32_t id = next_sys_id_++;
    systems_[id] = ParticleSystem{};
    return id;
}

std::int32_t ParticleManager::build_psem_type(const GameData& data, std::int32_t psem_idx, int depth) {
    if (depth > 8 || psem_idx < 0 || static_cast<std::size_t>(psem_idx) >= data.ps_emitters.size()) {
        return -1;
    }
    if (auto it = asset_types_.find(psem_idx); it != asset_types_.end() && type_exists(it->second)) return it->second;
    const PsEmitterAsset& em = data.ps_emitters[static_cast<std::size_t>(psem_idx)];
    const std::int32_t tid = type_create();
    asset_types_[psem_idx] = tid;
    ParticleType* pt = get_type(tid);
    if (!pt) return -1;

    pt->sprite = em.sprite_id;
    pt->shape = (em.texture >= 0) ? em.texture : 0;
    pt->spr_animate = em.sprite_animate;
    pt->spr_stretch = em.sprite_stretch;
    pt->spr_random = em.sprite_random;

    pt->scale_x = em.scale_x;
    pt->scale_y = em.scale_y;
    pt->size_min = em.size_min_x;
    pt->size_max = em.size_max_x;
    pt->size_incr = em.size_incr_x;
    pt->size_wiggle = em.size_wiggle_x;

    // PSEM stores ABGR (alpha in high byte, RGB in low 24 bits)
    pt->color_mode = 2;
    pt->col1 = em.start_color & 0x00FFFFFFu;
    pt->col2 = em.mid_color & 0x00FFFFFFu;
    pt->col3 = em.end_color & 0x00FFFFFFu;
    pt->alpha1 = static_cast<double>((em.start_color >> 24u) & 0xFFu) / 255.0;
    pt->alpha2 = static_cast<double>((em.mid_color >> 24u) & 0xFFu) / 255.0;
    pt->alpha3 = static_cast<double>((em.end_color >> 24u) & 0xFFu) / 255.0;
    pt->blend_additive = em.additive_blend;

    pt->life_min = em.lifetime_min;
    pt->life_max = em.lifetime_max;
    pt->speed_min = em.speed_min;
    pt->speed_max = em.speed_max;
    pt->speed_incr = em.speed_incr;
    pt->speed_wiggle = em.speed_wiggle;
    pt->grav_amount = em.gravity_force;
    pt->grav_dir = em.gravity_direction;
    pt->dir_min = em.dir_min;
    pt->dir_max = em.dir_max;
    pt->dir_incr = em.dir_incr;
    pt->dir_wiggle = em.dir_wiggle;
    pt->ang_min = em.orient_min;
    pt->ang_max = em.orient_max;
    pt->ang_incr = em.orient_incr;
    pt->ang_wiggle = em.orient_wiggle;
    pt->ang_relative = em.orient_relative;

    if (em.spawn_on_death >= 0 && em.spawn_on_death_count != 0 && em.spawn_on_death != psem_idx) {
        pt->death_type = build_psem_type(data, em.spawn_on_death, depth + 1);
        pt->death_number = em.spawn_on_death_count;
    }
    if (em.spawn_on_update >= 0 && em.spawn_on_update_count != 0 && em.spawn_on_update != psem_idx) {
        pt->step_type = build_psem_type(data, em.spawn_on_update, depth + 1);
        pt->step_number = em.spawn_on_update_count;
    }
    return tid;
}

std::int32_t ParticleManager::system_create_from_asset(const GameData& data, std::int32_t psys_asset_id, RunnerRandom& rng) {
    const std::int32_t sys_id = system_create();
    if (psys_asset_id < 0 || static_cast<std::size_t>(psys_asset_id) >= data.ps_systems.size()) {
        return sys_id;
    }
    const PsSystemAsset& asset = data.ps_systems[static_cast<std::size_t>(psys_asset_id)];
    if (ParticleSystem* sys = get_system(sys_id)) {
        sys->old_to_new = (asset.draw_order == 0);
        sys->global_space = asset.global_space_particles;
    }
    for (auto it = asset.emitter_ids.rbegin(); it != asset.emitter_ids.rend(); ++it) {
        const auto psem_idx = *it;
        if (psem_idx < 0 || static_cast<std::size_t>(psem_idx) >= data.ps_emitters.size()) continue;
        const PsEmitterAsset& em_a = data.ps_emitters[static_cast<std::size_t>(psem_idx)];
        const std::int32_t tid = build_psem_type(data, psem_idx, 0);
        const std::int32_t eid = emitter_create(sys_id);
        const double xmin = static_cast<double>(em_a.region_x - em_a.region_w * 0.5f - static_cast<float>(asset.origin_x));
        const double xmax = static_cast<double>(em_a.region_x + em_a.region_w * 0.5f - static_cast<float>(asset.origin_x));
        const double ymin = static_cast<double>(em_a.region_y - em_a.region_h * 0.5f - static_cast<float>(asset.origin_y));
        const double ymax = static_cast<double>(em_a.region_y + em_a.region_h * 0.5f - static_cast<float>(asset.origin_y));
        emitter_region(sys_id, eid, xmin, xmax, ymin, ymax, static_cast<int>(em_a.shape), static_cast<int>(em_a.distribution));
        emitter_enable(sys_id, eid, em_a.enabled);
        get_system(sys_id)->emitters.at(eid).relative = em_a.emit_relative;
        const double cnt = em_a.emit_count;
        if (em_a.mode == 0u) {
            emitter_stream(sys_id, eid, tid, cnt);
        } else if (em_a.enabled && cnt != 0) {
            emitter_burst(sys_id, eid, tid, cnt, rng);
        }
    }
    return sys_id;
}

void ParticleManager::particles_burst_asset(
    std::int32_t sys_id, double x, double y, const GameData& data, std::int32_t psys_asset_id, RunnerRandom& rng) {
    if (psys_asset_id < 0 || static_cast<std::size_t>(psys_asset_id) >= data.ps_systems.size()) return;
    const PsSystemAsset& asset = data.ps_systems[static_cast<std::size_t>(psys_asset_id)];
    auto* system = get_system(sys_id);
    if (!system) return;
    std::vector<std::int32_t> enabled;
    for (const auto& [id, emitter] : system->emitters) {
        if (emitter.enabled) enabled.push_back(id);
    }
    std::sort(enabled.begin(), enabled.end());
    while (enabled.size() < asset.emitter_ids.size()) enabled.push_back(emitter_create(sys_id));
    std::size_t slot = 0;
    for (auto it = asset.emitter_ids.rbegin(); it != asset.emitter_ids.rend(); ++it) {
        const auto emitter_id = enabled[slot++];
        const auto psem_idx = *it;
        if (psem_idx < 0 || static_cast<std::size_t>(psem_idx) >= data.ps_emitters.size()) continue;
        const PsEmitterAsset& em_a = data.ps_emitters[static_cast<std::size_t>(psem_idx)];
        if (!em_a.enabled) continue;
        const std::int32_t tid = build_psem_type(data, psem_idx, 0);
        ParticleEmitter region{};
        region.relative = system->emitters.at(emitter_id).relative;
        const double cx = x + em_a.region_x;
        const double cy = y + em_a.region_y;
        region.xmin = cx - em_a.region_w * 0.5;
        region.xmax = cx + em_a.region_w * 0.5;
        region.ymin = cy - em_a.region_h * 0.5;
        region.ymax = cy + em_a.region_h * 0.5;
        region.shape = static_cast<int>(em_a.shape);
        region.distribution = static_cast<int>(em_a.distribution);
        burst_region(sys_id, region, tid, em_a.emit_count, rng);
    }
}

void ParticleManager::system_destroy(std::int32_t id) { systems_.erase(id); }
void ParticleManager::system_clear(std::int32_t id) {
    if (auto it = systems_.find(id); it != systems_.end()) {
        it->second.particles.clear();
        it->second.emitters.clear();
    }
}
bool ParticleManager::system_exists(std::int32_t id) const noexcept { return systems_.find(id) != systems_.end(); }
ParticleSystem* ParticleManager::get_system(std::int32_t id) noexcept {
    auto it = systems_.find(id); return (it != systems_.end()) ? &it->second : nullptr;
}
const ParticleSystem* ParticleManager::get_system(std::int32_t id) const noexcept {
    const auto it = systems_.find(id); return (it != systems_.end()) ? &it->second : nullptr;
}

void ParticleManager::system_depth(std::int32_t id, double depth) {
    if (ParticleSystem* s = get_system(id)) s->depth = depth;
}
void ParticleManager::system_position(std::int32_t id, double x, double y) {
    if (ParticleSystem* s = get_system(id)) { s->x = x; s->y = y; }
}
void ParticleManager::system_angle(std::int32_t id, double angle) {
    if (ParticleSystem* s = get_system(id)) s->angle = angle;
}
void ParticleManager::system_color(std::int32_t id, std::uint32_t col, float alpha) {
    if (ParticleSystem* s = get_system(id)) { s->color = col & 0x00FFFFFFu; s->alpha = alpha; }
}
void ParticleManager::system_global_space(std::int32_t id, bool enable) {
    if (ParticleSystem* s = get_system(id)) s->global_space = enable;
}
void ParticleManager::system_draw_order(std::int32_t id, bool oldtonew) {
    if (ParticleSystem* s = get_system(id)) s->old_to_new = oldtonew;
}
void ParticleManager::system_automatic_update(std::int32_t id, bool auto_u) {
    if (ParticleSystem* s = get_system(id)) s->auto_update = auto_u;
}
void ParticleManager::system_automatic_draw(std::int32_t id, bool auto_d) {
    if (ParticleSystem* s = get_system(id)) s->auto_draw = auto_d;
}

void ParticleManager::particles_create(
    std::int32_t sys_id, double x, double y, std::int32_t type_id, int count,
    RunnerRandom& rng, bool override_col, std::uint32_t col) {
    ParticleSystem* sys = get_system(sys_id);
    const ParticleType* pt = get_type(type_id);
    if (sys == nullptr || pt == nullptr) return;

    int actual_count = count;
    if (count < 0) {
        // Negative count means 1 in (-count) chance of spawning 1 particle
        const int denom = -count;
        std::uniform_int_distribution<int> d(0, std::max(0, denom - 1));
        actual_count = (d(rng) == 0) ? 1 : 0;
    }

    for (int i = 0; i < actual_count; ++i) {
        if (sys->particles.size() >= kMaxParticlesPerSystem) break;
        ParticleInstance p{};
        p.type_id = type_id;
        p.x = x;
        p.y = y;
        p.speed = rand_range(rng, pt->speed_min, pt->speed_max);
        p.dir = rand_range(rng, pt->dir_min, pt->dir_max);
        p.angle = rand_range(rng, pt->ang_min, pt->ang_max);
        p.size = rand_range(rng, pt->size_min, pt->size_max);
        p.age = 0.0;
        p.max_life = std::max(1.0, rand_range(rng, pt->life_min, pt->life_max));
        p.subimg = pt->spr_random ? rand_range(rng, 0.0, 100.0) : 0.0;

        if (override_col) {
            p.use_fixed_col = true;
            p.fixed_col = col & 0x00FFFFFFu;
        } else if (pt->color_mode == 3) { // mix
            p.use_fixed_col = true;
            p.fixed_col = lerp_bgr(pt->col1, pt->col2, rand_range(rng, 0.0, 1.0));
        } else if (pt->color_mode == 4) { // rgb
            p.use_fixed_col = true;
            const auto r = static_cast<std::uint32_t>(std::lround(rand_range(rng, pt->rmin, pt->rmax))) & 0xFFu;
            const auto g = static_cast<std::uint32_t>(std::lround(rand_range(rng, pt->gmin, pt->gmax))) & 0xFFu;
            const auto b = static_cast<std::uint32_t>(std::lround(rand_range(rng, pt->bmin, pt->bmax))) & 0xFFu;
            p.fixed_col = r | (g << 8u) | (b << 16u);
        } else if (pt->color_mode == 5) { // hsv
            p.use_fixed_col = true;
            p.fixed_col = hsv_to_bgr(rand_range(rng, pt->hmin, pt->hmax),
                                     rand_range(rng, pt->smin, pt->smax),
                                     rand_range(rng, pt->vmin, pt->vmax));
        }
        sys->particles.push_back(p);
    }
}

void ParticleManager::particles_clear(std::int32_t sys_id) {
    if (ParticleSystem* sys = get_system(sys_id)) sys->particles.clear();
}

int ParticleManager::particles_count(std::int32_t sys_id) const noexcept {
    const ParticleSystem* sys = get_system(sys_id);
    return (sys != nullptr) ? static_cast<int>(sys->particles.size()) : 0;
}

std::int32_t ParticleManager::emitter_create(std::int32_t sys_id) {
    ParticleSystem* sys = get_system(sys_id);
    if (sys == nullptr) return -1;
    const std::int32_t id = sys->next_emitter_id++;
    sys->emitters[id] = ParticleEmitter{};
    return id;
}

void ParticleManager::emitter_destroy(std::int32_t sys_id, std::int32_t em_id) {
    if (ParticleSystem* sys = get_system(sys_id)) sys->emitters.erase(em_id);
}

void ParticleManager::emitter_destroy_all(std::int32_t sys_id) {
    if (ParticleSystem* sys = get_system(sys_id)) sys->emitters.clear();
}

bool ParticleManager::emitter_exists(std::int32_t sys_id, std::int32_t em_id) const noexcept {
    const ParticleSystem* sys = get_system(sys_id);
    return sys != nullptr && sys->emitters.find(em_id) != sys->emitters.end();
}

void ParticleManager::emitter_region(
    std::int32_t sys_id, std::int32_t em_id,
    double xmin, double xmax, double ymin, double ymax, int shape, int distr) {
    ParticleSystem* sys = get_system(sys_id);
    if (sys == nullptr) return;
    auto it = sys->emitters.find(em_id);
    if (it == sys->emitters.end()) return;
    it->second.xmin = xmin;
    it->second.xmax = xmax;
    it->second.ymin = ymin;
    it->second.ymax = ymax;
    it->second.shape = shape;
    it->second.distribution = distr;
}

void ParticleManager::sample_emitter_point(const ParticleEmitter& em, RunnerRandom& rng, double& ox, double& oy) const {
    auto sample_1d = [&](double a, double b) -> double {
        double t = rand_range(rng, 0.0, 1.0);
        if (em.distribution == 1) { // gaussian (approximate via average of 3 uniforms)
            t = (rand_range(rng, 0.0, 1.0) + rand_range(rng, 0.0, 1.0) + rand_range(rng, 0.0, 1.0)) / 3.0;
        } else if (em.distribution == 2) { // invgaussian (push toward edges)
            const double g = (rand_range(rng, 0.0, 1.0) + rand_range(rng, 0.0, 1.0)) * 0.5;
            t = (g < 0.5) ? (0.5 - g) : (1.5 - g);
        }
        return a + (b - a) * t;
    };

    if (em.shape == 3) { // line
        const double t = sample_1d(0.0, 1.0);
        ox = em.xmin + (em.xmax - em.xmin) * t;
        oy = em.ymin + (em.ymax - em.ymin) * t;
        return;
    }
    const double cx = 0.5 * (em.xmin + em.xmax);
    const double cy = 0.5 * (em.ymin + em.ymax);
    const double rx = 0.5 * (em.xmax - em.xmin);
    const double ry = 0.5 * (em.ymax - em.ymin);

    if (em.shape == 1) { // ellipse
        const double ang = rand_range(rng, 0.0, 2.0 * kPi);
        double rad = std::sqrt(rand_range(rng, 0.0, 1.0));
        if (em.distribution == 1) rad *= rand_range(rng, 0.0, 1.0);
        else if (em.distribution == 2) rad = 1.0 - (1.0 - rad) * (1.0 - rad);
        ox = cx + std::cos(ang) * rx * rad;
        oy = cy + std::sin(ang) * ry * rad;
        return;
    }
    if (em.shape == 2) { // diamond
        const double u = sample_1d(-1.0, 1.0);
        const double v = sample_1d(-1.0, 1.0);
        const double s = std::fabs(u) + std::fabs(v);
        const double scale = (s > 1.0) ? (1.0 / s) : 1.0;
        ox = cx + u * scale * rx;
        oy = cy + v * scale * ry;
        return;
    }
    ox = sample_1d(em.xmin, em.xmax);
    oy = sample_1d(em.ymin, em.ymax);
}

void ParticleManager::emitter_burst(std::int32_t sys_id, std::int32_t em_id, std::int32_t type_id, double count, RunnerRandom& rng) {
    ParticleSystem* sys = get_system(sys_id);
    if (sys == nullptr) return;
    auto it = sys->emitters.find(em_id);
    if (it == sys->emitters.end()) return;
    burst_region(sys_id, it->second, type_id, count, rng);
}

void ParticleManager::burst_region(std::int32_t sys_id, const ParticleEmitter& em, std::int32_t type_id, double count, RunnerRandom& rng) {
    if (em.relative) count *= (em.xmax - em.xmin) * (em.ymax - em.ymin) * 0.00003;
    if (count < 0) count = rng.unit() * -count < 1.0 ? 1.0 : 0.0;
    const auto* system = get_system(sys_id);
    if (!system || !std::isfinite(count) || count <= 0.0) return;
    count = std::min(count, static_cast<double>(kMaxParticlesPerSystem - system->particles.size()));
    int actual = static_cast<int>(count);
    const double fraction = count - actual;
    if (fraction > 0.0 && rng.unit() < fraction) ++actual;
    for (int i = 0; i < actual; ++i) {
        double px = 0.0, py = 0.0;
        sample_emitter_point(em, rng, px, py);
        particles_create(sys_id, px, py, type_id, 1, rng);
    }
}

void ParticleManager::emitter_stream(std::int32_t sys_id, std::int32_t em_id, std::int32_t type_id, double count) {
    ParticleSystem* sys = get_system(sys_id);
    if (sys == nullptr) return;
    auto it = sys->emitters.find(em_id);
    if (it == sys->emitters.end()) return;
    it->second.stream_type = type_id;
    it->second.stream_number = count;
}

void ParticleManager::emitter_enable(std::int32_t sys_id, std::int32_t em_id, bool enabled) {
    ParticleSystem* sys = get_system(sys_id);
    if (sys == nullptr) return;
    auto it = sys->emitters.find(em_id);
    if (it == sys->emitters.end()) return;
    it->second.enabled = enabled;
}

void ParticleManager::system_update(std::int32_t id, RunnerRandom& rng) {
    ParticleSystem* sys = get_system(id);
    if (sys == nullptr) return;

    // Advance existing particles before emitting this step's stream.
    struct SpawnReq { double x, y; std::int32_t type_id; int count; };
    std::vector<SpawnReq> spawns;

    std::size_t write_idx = 0;
    for (std::size_t i = 0; i < sys->particles.size(); ++i) {
        ParticleInstance& p = sys->particles[i];
        const ParticleType* pt = get_type(p.type_id);
        if (pt == nullptr) continue;

        p.age += 1.0;
        if (p.age >= p.max_life) {
            if (pt->death_number != 0 && pt->death_type >= 0) {
                spawns.push_back({p.x, p.y, pt->death_type, pt->death_number});
            }
            continue;
        }

        // Velocity + gravity
        p.speed = std::max(0.0, p.speed + pt->speed_incr);
        p.dir += pt->dir_incr;
        double vx = std::cos(p.dir * kDeg2Rad) * p.speed;
        double vy = -std::sin(p.dir * kDeg2Rad) * p.speed;
        if (std::fabs(pt->grav_amount) > 1e-9) {
            vx += std::cos(pt->grav_dir * kDeg2Rad) * pt->grav_amount;
            vy -= std::sin(pt->grav_dir * kDeg2Rad) * pt->grav_amount;
            p.speed = std::hypot(vx, vy);
            p.dir = std::atan2(-vy, vx) / kDeg2Rad;
        }
        p.x += vx;
        p.y += vy;
        p.size = std::max(0.0, p.size + pt->size_incr);
        p.angle += pt->ang_incr;
        if (pt->spr_animate) p.subimg += 1.0;

        if (pt->step_number != 0 && pt->step_type >= 0) {
            spawns.push_back({p.x, p.y, pt->step_type, pt->step_number});
        }

        if (write_idx != i) sys->particles[write_idx] = p;
        ++write_idx;
    }
    sys->particles.resize(write_idx);

    for (const SpawnReq& sr : spawns) {
        particles_create(id, sr.x, sr.y, sr.type_id, sr.count, rng);
    }
    for (const auto& [eid, em] : sys->emitters) {
        if (em.enabled && em.stream_number != 0 && em.stream_type >= 0) {
            emitter_burst(id, eid, em.stream_type, em.stream_number, rng);
        }
    }
}

void ParticleManager::system_drawit(std::int32_t id, Renderer2D& renderer) const {
    const ParticleSystem* sys = get_system(id);
    if (sys == nullptr || sys->particles.empty() || !renderer.is_initialized()) return;

    const BlendMode prev_blend = renderer.get_blend_mode();
    bool currently_add = (prev_blend == BlendMode::Add);

    const std::size_t n = sys->particles.size();
    for (std::size_t k = 0; k < n; ++k) {
        const std::size_t idx = sys->old_to_new ? k : (n - 1u - k);
        const ParticleInstance& p = sys->particles[idx];
        const ParticleType* pt = get_type(p.type_id);
        if (pt == nullptr || p.size <= 1e-4) continue;

        const double t = std::clamp(p.age / std::max(1.0, p.max_life), 0.0, 1.0);
        // Color interpolation
        std::uint32_t bgr = 0xFFFFFFu;
        if (p.use_fixed_col) {
            bgr = p.fixed_col;
        } else if (pt->color_mode == 0) {
            bgr = pt->col1;
        } else if (pt->color_mode == 1) {
            bgr = lerp_bgr(pt->col1, pt->col2, t);
        } else {
            bgr = (t < 0.5) ? lerp_bgr(pt->col1, pt->col2, t * 2.0) : lerp_bgr(pt->col2, pt->col3, (t - 0.5) * 2.0);
        }
        // Alpha interpolation (1/2/3 stages)
        const double alpha = (t < 0.5)
            ? (pt->alpha1 + (pt->alpha2 - pt->alpha1) * (t * 2.0))
            : (pt->alpha2 + (pt->alpha3 - pt->alpha2) * ((t - 0.5) * 2.0));
        if (alpha <= 1e-4) continue;

        if (pt->blend_additive != currently_add) {
            renderer.set_blend_mode(pt->blend_additive ? BlendMode::Add : prev_blend);
            currently_add = pt->blend_additive;
        }

        const float draw_x = static_cast<float>(sys->x + p.x);
        const float draw_y = static_cast<float>(sys->y + p.y);
        const float sx = static_cast<float>(p.size * pt->scale_x);
        const float sy = static_cast<float>(p.size * pt->scale_y);
        const float ang = static_cast<float>(pt->ang_relative ? (p.angle + p.dir) : p.angle);

        if (pt->sprite >= 0) {
            renderer.draw_sprite(pt->sprite, static_cast<std::int32_t>(std::floor(p.subimg)),
                                 draw_x, draw_y, sx, sy, ang, bgr, static_cast<float>(alpha));
        } else {
            renderer.draw_particle_shape(pt->shape, draw_x, draw_y, sx, sy, ang, bgr, static_cast<float>(alpha));
        }
    }

    if (currently_add != (prev_blend == BlendMode::Add)) {
        renderer.set_blend_mode(prev_blend);
    }
}

void ParticleManager::ensure_effect_systems() {
    if (effect_sys_above_ < 0 || !system_exists(effect_sys_above_)) {
        effect_sys_above_ = system_create();
        system_depth(effect_sys_above_, -100000.0);
    }
    if (effect_sys_below_ < 0 || !system_exists(effect_sys_below_)) {
        effect_sys_below_ = system_create();
        system_depth(effect_sys_below_, 100000.0);
    }
}

void ParticleManager::effect_create(
    bool above, int kind, double x, double y, int size, std::uint32_t col,
    RunnerRandom& rng, double view_x, double view_y, double view_w, double view_h) {
    ensure_effect_systems();
    const std::int32_t sys = above ? effect_sys_above_ : effect_sys_below_;
    const int k = std::clamp(kind, 0, 11);
    const double sz_mult = (size == 0) ? 0.5 : ((size == 2) ? 2.0 : 1.0);

    if (effect_types_[k] < 0 || !type_exists(effect_types_[k])) {
        effect_types_[k] = type_create();
    }
    ParticleType* pt = get_type(effect_types_[k]);
    if (pt == nullptr) return;
    *pt = ParticleType{};
    pt->col1 = col & 0x00FFFFFFu;
    pt->color_mode = 0;

    int count = 1;
    switch (k) {
        case 0: // ef_explosion
            pt->shape = 10; pt->size_min = 0.2 * sz_mult; pt->size_max = 0.4 * sz_mult; pt->size_incr = 0.04 * sz_mult;
            pt->alpha1 = 1.0; pt->alpha2 = 0.8; pt->alpha3 = 0.0; pt->life_min = 20; pt->life_max = 30;
            pt->blend_additive = true;
            break;
        case 1: // ef_ring
            pt->shape = 6; pt->size_min = 0.1 * sz_mult; pt->size_max = 0.15 * sz_mult; pt->size_incr = 0.06 * sz_mult;
            pt->alpha1 = 1.0; pt->alpha2 = 0.6; pt->alpha3 = 0.0; pt->life_min = 20; pt->life_max = 28;
            pt->blend_additive = true;
            break;
        case 2: // ef_ellipse
            pt->shape = 5; pt->size_min = 0.1 * sz_mult; pt->size_max = 0.15 * sz_mult; pt->size_incr = 0.05 * sz_mult;
            pt->scale_x = 1.6; pt->scale_y = 0.8; pt->alpha1 = 1.0; pt->alpha3 = 0.0; pt->life_min = 20; pt->life_max = 28;
            break;
        case 3: // ef_firework
            pt->shape = 9; pt->size_min = 0.15 * sz_mult; pt->size_max = 0.3 * sz_mult;
            pt->speed_min = 1.0 * sz_mult; pt->speed_max = 4.5 * sz_mult; pt->dir_min = 0; pt->dir_max = 360;
            pt->grav_amount = 0.1; pt->grav_dir = 270; pt->alpha1 = 1.0; pt->alpha3 = 0.0;
            pt->life_min = 25; pt->life_max = 45; pt->blend_additive = true;
            count = 24;
            break;
        case 4: // ef_smoke
            pt->shape = 12; pt->size_min = 0.35 * sz_mult; pt->size_max = 0.65 * sz_mult; pt->size_incr = 0.015 * sz_mult;
            pt->alpha1 = 0.7; pt->alpha2 = 0.5; pt->alpha3 = 0.0; pt->life_min = 30; pt->life_max = 50;
            break;
        case 5: // ef_smokeup
            pt->shape = 12; pt->size_min = 0.35 * sz_mult; pt->size_max = 0.6 * sz_mult; pt->size_incr = 0.012 * sz_mult;
            pt->speed_min = 1.0; pt->speed_max = 2.0; pt->dir_min = 80; pt->dir_max = 100;
            pt->alpha1 = 0.7; pt->alpha2 = 0.4; pt->alpha3 = 0.0; pt->life_min = 35; pt->life_max = 55;
            break;
        case 6: // ef_star
            pt->shape = 4; pt->size_min = 0.25 * sz_mult; pt->size_max = 0.5 * sz_mult; pt->size_incr = -0.015 * sz_mult;
            pt->alpha1 = 1.0; pt->alpha3 = 0.0; pt->life_min = 18; pt->life_max = 30; pt->blend_additive = true;
            break;
        case 7: // ef_spark
            pt->shape = 9; pt->size_min = 0.2 * sz_mult; pt->size_max = 0.4 * sz_mult; pt->size_incr = -0.012 * sz_mult;
            pt->alpha1 = 1.0; pt->alpha3 = 0.0; pt->life_min = 15; pt->life_max = 25; pt->blend_additive = true;
            break;
        case 8: // ef_flare
            pt->shape = 8; pt->size_min = 0.3 * sz_mult; pt->size_max = 0.5 * sz_mult;
            pt->alpha1 = 1.0; pt->alpha2 = 0.6; pt->alpha3 = 0.0; pt->life_min = 18; pt->life_max = 28; pt->blend_additive = true;
            break;
        case 9: // ef_cloud
            pt->shape = 11; pt->size_min = 0.8 * sz_mult; pt->size_max = 1.2 * sz_mult;
            pt->alpha1 = 0.5; pt->alpha2 = 0.5; pt->alpha3 = 0.0; pt->life_min = 40; pt->life_max = 60;
            break;
        case 10: // ef_rain
            pt->shape = 3; pt->size_min = 0.25; pt->size_max = 0.35; pt->speed_min = 8; pt->speed_max = 12;
            pt->dir_min = 255; pt->dir_max = 265; pt->ang_relative = true;
            pt->alpha1 = 0.7; pt->alpha2 = 0.7; pt->alpha3 = 0.0; pt->life_min = 35; pt->life_max = 55;
            count = (size == 0) ? 2 : ((size == 2) ? 8 : 4);
            for (int i = 0; i < count; ++i) {
                particles_create(sys, rand_range(rng, view_x, view_x + view_w), view_y - 16.0, effect_types_[k], 1, rng, true, col);
            }
            return;
        case 11: // ef_snow
            pt->shape = 13; pt->size_min = 0.15; pt->size_max = 0.35; pt->speed_min = 1.0; pt->speed_max = 2.5;
            pt->dir_min = 250; pt->dir_max = 290; pt->alpha1 = 0.8; pt->alpha2 = 0.8; pt->alpha3 = 0.0;
            pt->life_min = 120; pt->life_max = 200;
            count = (size == 0) ? 1 : ((size == 2) ? 4 : 2);
            for (int i = 0; i < count; ++i) {
                particles_create(sys, rand_range(rng, view_x, view_x + view_w), view_y - 16.0, effect_types_[k], 1, rng, true, col);
            }
            return;
        default: break;
    }

    particles_create(sys, x, y, effect_types_[k], count, rng, true, col);
}

void ParticleManager::effect_clear() {
    if (effect_sys_above_ >= 0) particles_clear(effect_sys_above_);
    if (effect_sys_below_ >= 0) particles_clear(effect_sys_below_);
}

void ParticleManager::step_all_auto(RunnerRandom& rng, std::int32_t room) {
    std::vector<std::int32_t> ids;
    ids.reserve(systems_.size());
    for (const auto& [id, sys] : systems_) {
        if (sys.auto_update && (sys.asset_room < 0 || sys.asset_room == room)) ids.push_back(id);
    }
    for (std::int32_t id : ids) {
        system_update(id, rng);
    }
}

void ParticleManager::collect_auto_draw_systems(std::vector<AutoDrawRef>& out) const {
    for (const auto& [id, sys] : systems_) {
        if (sys.auto_draw && !sys.managed_by_layer && !sys.particles.empty()) {
            out.push_back(AutoDrawRef{id, sys.depth});
        }
    }
}

} // namespace gms
