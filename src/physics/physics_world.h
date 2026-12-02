#pragma once

#include "core/result.h"
#include "vm/rvalue.h"
#include "wad/game_data.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

class b2Body;
class b2Fixture;
class b2Joint;
class b2World;

namespace gms {

class InstanceObject;
class Renderer2D;
class Vm;

// GM physics debug draw flags
inline constexpr std::uint32_t kPhyDebugRenderShape     = 1u << 0u;
inline constexpr std::uint32_t kPhyDebugRenderJoint     = 1u << 1u;
inline constexpr std::uint32_t kPhyDebugRenderCom       = 1u << 2u;
inline constexpr std::uint32_t kPhyDebugRenderAabb      = 1u << 3u;
inline constexpr std::uint32_t kPhyDebugRenderObb       = 1u << 4u;
inline constexpr std::uint32_t kPhyDebugRenderCoreShape = 1u << 5u;
inline constexpr std::uint32_t kPhyDebugRenderPairs     = 1u << 6u;

enum class PhysicsShapeKind : std::uint8_t {
    None = 0,
    Circle = 1,
    Box = 2,
    Polygon = 3,
    Edge = 4,
    Chain = 5,
};

struct PhysicsFixtureDefData {
    bool alive = true;
    PhysicsShapeKind shape_kind = PhysicsShapeKind::None;
    float radius = 0.5f;         // meters
    float half_w = 0.5f;         // meters
    float half_h = 0.5f;         // meters
    float edge_x1 = 0.0f;        // meters
    float edge_y1 = 0.0f;
    float edge_x2 = 0.0f;
    float edge_y2 = 0.0f;
    bool chain_loop = false;
    std::vector<Vec2f> points;   // meters

    float density = 0.5f;
    float friction = 0.2f;
    float restitution = 0.1f;
    float linear_damping = 0.1f;
    float angular_damping = 0.1f;
    std::int16_t collision_group = 0;
    bool is_sensor = false;
    bool awake = true;
    bool kinematic = false;
};

struct PhysicsCollisionState {
    int point_count = 0;
    std::vector<double> col_x;
    std::vector<double> col_y;
    double normal_x = 0.0;
    double normal_y = 0.0;
};

struct PhysicsParticle {
    std::int32_t id = 0;
    std::uint32_t flags = 0;
    std::uint32_t category = 0;
    std::int32_t group_id = -1;
    float x = 0.0f;  // pixels
    float y = 0.0f;
    float vx = 0.0f; // pixels/sec
    float vy = 0.0f;
    std::uint32_t color = 0xFFFFFFu;
    float alpha = 1.0f;
    bool alive = true;
};

struct PhysicsParticleGroup {
    std::int32_t id = 0;
    std::uint32_t flags = 0;
    std::uint32_t group_flags = 0;
    std::uint32_t category = 0;
    std::uint32_t color = 0xFFFFFFu;
    float alpha = 1.0f;
    bool alive = true;
};

class PhysicsWorld {
public:
    PhysicsWorld();
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    void init(const GameData& data);
    void clear_all();

    // Room lifecycle
    void swap_room_state(PhysicsWorld& other);
    void on_room_loaded(const RoomAsset& room, double room_speed);
    void create_world(float pixel_to_meter, float gx, float gy, double update_speed);
    [[nodiscard]] bool has_world() const noexcept { return world_ != nullptr; }

    // World configuration
    void set_gravity(float gx, float gy);
    void set_update_speed(double speed);
    void set_update_iterations(int iterations);
    void set_paused(bool paused) noexcept { paused_ = paused; }
    [[nodiscard]] bool is_paused() const noexcept { return paused_; }
    [[nodiscard]] float pixel_to_meter() const noexcept { return pixel_to_meter_; }
    [[nodiscard]] float meter_to_pixel() const noexcept { return (pixel_to_meter_ > 0.0f) ? (1.0f / pixel_to_meter_) : 10.0f; }

    // Instance lifecycle
    void build_object_body(InstanceObject& inst);
    void destroy_instance_body(std::int32_t instance_id);
    [[nodiscard]] bool has_body(std::int32_t instance_id) const noexcept;
    void refresh_instance_from_body(InstanceObject& inst, double target_fps);

    // Simulation step & collision dispatch
    Status step(Vm& vm, double room_speed);

    // Fixtures CRUD & binding
    std::int32_t fixture_create();
    void fixture_delete(std::int32_t fixture_id);
    [[nodiscard]] PhysicsFixtureDefData* get_fixture_def(std::int32_t fixture_id) noexcept;
    std::int32_t bind_fixture(std::int32_t fixture_id, InstanceObject& inst, float offset_x_px, float offset_y_px, bool apply_offset_to_body = false);
    void remove_bound_fixture(std::int32_t instance_id, std::int32_t bound_fixture_id);

    double get_fixture_density(std::int32_t instance_id, std::int32_t bound_fixture_id) const;
    double get_fixture_friction(std::int32_t instance_id, std::int32_t bound_fixture_id) const;
    double get_fixture_restitution(std::int32_t instance_id, std::int32_t bound_fixture_id) const;
    void set_fixture_density(std::int32_t instance_id, std::int32_t bound_fixture_id, float val);
    void set_fixture_friction(std::int32_t instance_id, std::int32_t bound_fixture_id, float val);
    void set_fixture_restitution(std::int32_t instance_id, std::int32_t bound_fixture_id, float val);

    // Forces / impulses / mass
    void apply_force(std::int32_t instance_id, float wx_px, float wy_px, float fx, float fy);
    void apply_impulse(std::int32_t instance_id, float wx_px, float wy_px, float ix, float iy);
    void apply_local_force(std::int32_t instance_id, float lx_px, float ly_px, float fx, float fy);
    void apply_local_impulse(std::int32_t instance_id, float lx_px, float ly_px, float ix, float iy);
    void apply_torque(std::int32_t instance_id, float torque);
    void apply_angular_impulse(std::int32_t instance_id, float impulse);
    void set_mass_properties(std::int32_t instance_id, float mass, float com_x_px, float com_y_px, float inertia);

    // Overlap query
    [[nodiscard]] bool test_overlap(std::int32_t inst_a_id, std::int32_t inst_b_id, float x_px, float y_px, float angle_deg) const;

    // Joints
    std::int32_t create_distance_joint(std::int32_t inst_a, std::int32_t inst_b, float ax1, float ay1, float ax2, float ay2, bool collide);
    std::int32_t create_rope_joint(std::int32_t inst_a, std::int32_t inst_b, float ax1, float ay1, float ax2, float ay2, float max_len_px, bool collide);
    std::int32_t create_revolute_joint(std::int32_t inst_a, std::int32_t inst_b, float ax, float ay, float lower_deg, float upper_deg, bool limit, float max_torque, float motor_speed, bool motor, bool collide);
    std::int32_t create_prismatic_joint(std::int32_t inst_a, std::int32_t inst_b, float ax, float ay, float axis_x, float axis_y, float lower_px, float upper_px, bool limit, float max_force, float motor_speed, bool motor, bool collide);
    std::int32_t create_pulley_joint(std::int32_t inst_a, std::int32_t inst_b, float gx1, float gy1, float gx2, float gy2, float lx1, float ly1, float lx2, float ly2, float ratio, bool collide);
    std::int32_t create_wheel_joint(std::int32_t inst_a, std::int32_t inst_b, float ax, float ay, float axis_x, float axis_y, bool motor, float max_torque, float motor_speed, float freq_hz, float damping_ratio, bool collide);
    std::int32_t create_weld_joint(std::int32_t inst_a, std::int32_t inst_b, float ax, float ay, float ref_angle_deg, float freq_hz, float damping_ratio, bool collide);
    std::int32_t create_friction_joint(std::int32_t inst_a, std::int32_t inst_b, float ax, float ay, float max_force, float max_torque, bool collide);
    std::int32_t create_gear_joint(std::int32_t inst_a, std::int32_t inst_b, std::int32_t joint1_id, std::int32_t joint2_id, float ratio);
    void joint_enable_motor(std::int32_t joint_id, bool enabled);
    double joint_get_value(std::int32_t joint_id, int field) const;
    void joint_set_value(std::int32_t joint_id, int field, double value);
    void joint_delete(std::int32_t joint_id);

    // phy_* instance property getters/setters
    [[nodiscard]] double get_phy_rotation(std::int32_t id) const;
    void set_phy_rotation(InstanceObject& inst, double deg, double target_fps);
    [[nodiscard]] double get_phy_position_x(std::int32_t id) const;
    [[nodiscard]] double get_phy_position_y(std::int32_t id) const;
    void set_phy_position_x(InstanceObject& inst, double x_px, double target_fps);
    void set_phy_position_y(InstanceObject& inst, double y_px, double target_fps);
    [[nodiscard]] double get_phy_position_xprevious(std::int32_t id) const;
    [[nodiscard]] double get_phy_position_yprevious(std::int32_t id) const;
    [[nodiscard]] double get_phy_angular_velocity(std::int32_t id) const;
    void set_phy_angular_velocity(InstanceObject& inst, double deg_per_sec, double target_fps);
    [[nodiscard]] double get_phy_linear_velocity_x(std::int32_t id) const;
    [[nodiscard]] double get_phy_linear_velocity_y(std::int32_t id) const;
    void set_phy_linear_velocity_x(InstanceObject& inst, double px_per_sec, double target_fps);
    void set_phy_linear_velocity_y(InstanceObject& inst, double px_per_sec, double target_fps);
    [[nodiscard]] double get_phy_speed_x(std::int32_t id, double target_fps) const;
    [[nodiscard]] double get_phy_speed_y(std::int32_t id, double target_fps) const;
    [[nodiscard]] double get_phy_speed(std::int32_t id, double target_fps) const;
    void set_phy_speed_x(InstanceObject& inst, double px_per_step, double target_fps);
    void set_phy_speed_y(InstanceObject& inst, double px_per_step, double target_fps);
    [[nodiscard]] double get_phy_linear_damping(std::int32_t id) const;
    void set_phy_linear_damping(std::int32_t id, double val);
    [[nodiscard]] double get_phy_angular_damping(std::int32_t id) const;
    void set_phy_angular_damping(std::int32_t id, double val);
    [[nodiscard]] bool get_phy_bullet(std::int32_t id) const;
    void set_phy_bullet(std::int32_t id, bool val);
    [[nodiscard]] bool get_phy_fixed_rotation(std::int32_t id) const;
    void set_phy_fixed_rotation(std::int32_t id, bool val);
    [[nodiscard]] bool get_phy_active(std::int32_t id) const;
    void set_phy_active(std::int32_t id, bool val);
    [[nodiscard]] double get_phy_mass(std::int32_t id) const;
    [[nodiscard]] double get_phy_inertia(std::int32_t id) const;
    [[nodiscard]] double get_phy_com_x(std::int32_t id) const;
    [[nodiscard]] double get_phy_com_y(std::int32_t id) const;
    [[nodiscard]] bool get_phy_dynamic(std::int32_t id) const;
    [[nodiscard]] bool get_phy_kinematic(std::int32_t id) const;
    [[nodiscard]] bool get_phy_sleeping(std::int32_t id) const;
    [[nodiscard]] const PhysicsCollisionState* get_collision_state(std::int32_t id) const noexcept;

    // Debug drawing
    void draw_world_debug(Renderer2D& renderer, std::uint32_t flags) const;
    void draw_instance_debug(Renderer2D& renderer, std::int32_t instance_id) const;

    // Physics particles (LiquidFun-compatible lightweight simulation)
    void particle_set_radius(float r) noexcept { particle_radius_ = (r > 0.0f) ? r : 1.0f; }
    [[nodiscard]] float particle_get_radius() const noexcept { return particle_radius_; }
    void particle_set_density(float d) noexcept { particle_density_ = d; }
    [[nodiscard]] float particle_get_density() const noexcept { return particle_density_; }
    void particle_set_damping(float d) noexcept { particle_damping_ = d; }
    [[nodiscard]] float particle_get_damping() const noexcept { return particle_damping_; }
    void particle_set_gravity_scale(float g) noexcept { particle_gravity_scale_ = g; }
    [[nodiscard]] float particle_get_gravity_scale() const noexcept { return particle_gravity_scale_; }
    void particle_set_max_count(std::int32_t c) noexcept { particle_max_count_ = c; }
    [[nodiscard]] std::int32_t particle_get_max_count() const noexcept { return particle_max_count_; }
    std::int32_t particle_create(std::uint32_t flags, float x, float y, float vx, float vy, std::uint32_t col, float alpha, std::uint32_t cat);
    void particle_delete(std::int32_t id);
    void particle_delete_region_circle(float x, float y, float r);
    void particle_delete_region_box(float x, float y, float hw, float hh);
    void particle_delete_region_poly(const std::vector<Vec2f>& poly);
    [[nodiscard]] std::int32_t particle_count() const noexcept;
    void particle_set_flags(std::int32_t id, std::uint32_t flags);
    void particle_set_category_flags(std::uint32_t cat, std::uint32_t flags);
    void particle_set_group_flags(std::int32_t grp_id, std::uint32_t flags);
    [[nodiscard]] std::uint32_t particle_get_group_flags(std::int32_t grp_id) const noexcept;
    void particle_group_begin(std::uint32_t flags, std::uint32_t gflags, float x, float y, float angle, float vx, float vy, float ang_vel, std::uint32_t col, float alpha, float strength, std::uint32_t cat);
    void particle_group_circle(float r);
    void particle_group_box(float hw, float hh);
    void particle_group_polygon();
    void particle_group_add_point(float x, float y);
    std::int32_t particle_group_end();
    void particle_group_delete(std::int32_t grp_id);
    void particle_group_join(std::int32_t grp_a, std::int32_t grp_b);
    [[nodiscard]] std::int32_t particle_group_count(std::int32_t grp_id) const noexcept;
    void particle_group_stats(std::int32_t grp_id, float& out_x, float& out_y, float& out_vx, float& out_vy, float& out_mass) const noexcept;
    void particle_draw(Renderer2D& renderer, std::uint32_t flags, std::uint32_t category, std::int32_t sprite_id, std::int32_t subimg, float xscale, float yscale, float rot, std::uint32_t col, float alpha, bool use_ext) const;
    [[nodiscard]] const std::vector<PhysicsParticle>& particles() const noexcept { return particles_; }

    // Internal helpers invoked by Box2D callbacks
    [[nodiscard]] bool should_objects_collide(std::int32_t obj_a, std::int32_t obj_b) const noexcept;
    void record_contact(b2Fixture* a, b2Fixture* b, int pt_count, const float* pts_x, const float* pts_y, float nx, float ny);

private:
    struct BodyRecord {
        std::int32_t instance_id = -1;
        std::int32_t object_index = -1;
        b2Body* body = nullptr;
        float visual_offset_x_px = 0.0f;
        float visual_offset_y_px = 0.0f;
        double prev_x_px = 0.0;
        double prev_y_px = 0.0;
        bool has_prev = false;
        std::unordered_map<std::int32_t, b2Fixture*> bound_fixtures;
        std::int32_t next_bound_id = 1;
    };

    struct JointRecord {
        b2Joint* joint = nullptr;
        bool is_rope = false;
        float freq_hz = 0.0f;
        float damping_ratio = 0.0f;
    };

    struct ContactRecord {
        const b2Fixture* fixture_a = nullptr;
        const b2Fixture* fixture_b = nullptr;
        std::int32_t inst_a = -1;
        std::int32_t inst_b = -1;
        std::vector<double> pts_x_px;
        std::vector<double> pts_y_px;
        double normal_x = 0.0;
        double normal_y = 0.0;
    };

    struct ContactFilterImpl;
    struct ContactListenerImpl;

    void build_collision_matrix();
    void destroy_world();
    void step_particles(float dt);
    [[nodiscard]] BodyRecord* find_body(std::int32_t id) noexcept;
    [[nodiscard]] const BodyRecord* find_body(std::int32_t id) const noexcept;

    const GameData* data_ = nullptr;
    std::unique_ptr<b2World> world_;
    std::unique_ptr<ContactFilterImpl> contact_filter_;
    std::unique_ptr<ContactListenerImpl> contact_listener_;

    float pixel_to_meter_ = 0.1f;
    double update_speed_ = 60.0;
    int update_iterations_ = 10;
    float last_time_step_ = 1.0f / 60.0f;
    bool paused_ = false;

    // Symmetric collision pair lookup: obj_a * obj_count + obj_b
    std::size_t object_count_ = 0;
    std::vector<std::uint8_t> object_collides_;

    std::unordered_map<std::int32_t, BodyRecord> bodies_;
    std::unordered_map<std::int32_t, PhysicsFixtureDefData> fixture_defs_;
    std::int32_t next_fixture_def_id_ = 1;
    std::unordered_map<std::int32_t, JointRecord> joints_;
    std::int32_t next_joint_id_ = 1;

    std::vector<ContactRecord> pending_contacts_;
    std::unordered_map<std::int32_t, PhysicsCollisionState> active_collisions_;

    // Physics particle state
    float particle_radius_ = 12.0f;
    float particle_density_ = 1.2f;
    float particle_damping_ = 0.2f;
    float particle_gravity_scale_ = 1.0f;
    std::int32_t particle_max_count_ = 0;
    std::vector<PhysicsParticle> particles_;
    std::unordered_map<std::int32_t, PhysicsParticleGroup> particle_groups_;
    std::int32_t next_particle_id_ = 1;
    std::int32_t next_particle_group_id_ = 1;

    struct PendingGroupDef {
        bool active = false;
        std::uint32_t flags = 0;
        std::uint32_t group_flags = 0;
        float x = 0.0f, y = 0.0f, angle = 0.0f, vx = 0.0f, vy = 0.0f;
        std::uint32_t color = 0xFFFFFFu;
        float alpha = 1.0f;
        std::uint32_t category = 0;
        int shape = 0; // 1=circle, 2=box, 3=poly
        float radius = 0.0f, hw = 0.0f, hh = 0.0f;
        std::vector<Vec2f> poly;
    } pending_group_{};
};

} // namespace gms
