#include "physics/physics_world.h"

#include "gfx/renderer_2d.h"
#include "vm/vm.h"
#include "vm/yy_object.h"

#include <box2d/box2d.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;

// GM joint property constants (from yyPhysicsJoint.js)
constexpr int kJointAnchor1X          = 0;
constexpr int kJointAnchor1Y          = 1;
constexpr int kJointAnchor2X          = 2;
constexpr int kJointAnchor2Y          = 3;
constexpr int kJointReactionForceX    = 4;
constexpr int kJointReactionForceY    = 5;
constexpr int kJointReactionTorque    = 6;
constexpr int kJointMotorSpeed        = 7;
constexpr int kJointAngle             = 8;
constexpr int kJointMotorTorque       = 9;
constexpr int kJointMaxMotorTorque    = 10;
constexpr int kJointTranslation       = 11;
constexpr int kJointSpeed             = 12;
constexpr int kJointMotorForce        = 13;
constexpr int kJointMaxMotorForce     = 14;
constexpr int kJointLength1           = 15;
constexpr int kJointLength2           = 16;
constexpr int kJointDampingRatio      = 17;
constexpr int kJointFrequency         = 18;
constexpr int kJointLowerAngleLimit   = 19;
constexpr int kJointUpperAngleLimit   = 20;
constexpr int kJointAngleLimits       = 21;
constexpr int kJointMaxLength         = 22;
constexpr int kJointMaxTorque         = 23;
constexpr int kJointMaxForce          = 24;

b2Vec2 rotate_vec(float x, float y, float angle_rad) noexcept {
    if (x == 0.0f && y == 0.0f) return b2Vec2(0.0f, 0.0f);
    const float c = std::cos(angle_rad);
    const float s = std::sin(angle_rad);
    return b2Vec2(x * c - y * s, y * c + x * s);
}

bool build_b2_shape(
    const PhysicsFixtureDefData& def,
    const b2Vec2& offset_m,
    b2CircleShape& out_circle,
    b2PolygonShape& out_poly,
    b2EdgeShape& out_edge,
    b2ChainShape& out_chain,
    const b2Shape*& out_ptr) {
    out_ptr = nullptr;
    switch (def.shape_kind) {
        case PhysicsShapeKind::Circle: {
            out_circle.m_radius = std::max(def.radius, 0.002f);
            out_circle.m_p = offset_m;
            out_ptr = &out_circle;
            return true;
        }
        case PhysicsShapeKind::Box: {
            const float hw = std::max(std::fabs(def.half_w), 0.002f);
            const float hh = std::max(std::fabs(def.half_h), 0.002f);
            out_poly.SetAsBox(hw, hh, offset_m, 0.0f);
            out_ptr = &out_poly;
            return true;
        }
        case PhysicsShapeKind::Polygon: {
            if (def.points.size() < 3u) return false;
            std::vector<b2Vec2> pts;
            pts.reserve(std::min<std::size_t>(def.points.size(), static_cast<std::size_t>(b2_maxPolygonVertices)));
            for (const Vec2f& p : def.points) {
                if (pts.size() >= static_cast<std::size_t>(b2_maxPolygonVertices)) break;
                const b2Vec2 v(p.x + offset_m.x, p.y + offset_m.y);
                bool dup = false;
                for (const b2Vec2& ex : pts) {
                    if (b2DistanceSquared(ex, v) < 1e-6f) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) pts.push_back(v);
            }
            if (pts.size() < 3u) return false;
            // Verify non-collinear area to avoid Box2D internal assert
            float area2 = 0.0f;
            for (std::size_t i = 0; i < pts.size(); ++i) {
                const b2Vec2& a = pts[i];
                const b2Vec2& b = pts[(i + 1u) % pts.size()];
                area2 += (a.x * b.y - b.x * a.y);
            }
            if (std::fabs(area2) < 1e-5f) {
                float min_x = pts[0].x, max_x = pts[0].x, min_y = pts[0].y, max_y = pts[0].y;
                for (const b2Vec2& v : pts) {
                    min_x = std::min(min_x, v.x); max_x = std::max(max_x, v.x);
                    min_y = std::min(min_y, v.y); max_y = std::max(max_y, v.y);
                }
                const float hw = std::max((max_x - min_x) * 0.5f, 0.01f);
                const float hh = std::max((max_y - min_y) * 0.5f, 0.01f);
                out_poly.SetAsBox(hw, hh, b2Vec2((min_x + max_x) * 0.5f, (min_y + max_y) * 0.5f), 0.0f);
            } else {
                out_poly.Set(pts.data(), static_cast<std::int32_t>(pts.size()));
            }
            out_ptr = &out_poly;
            return true;
        }
        case PhysicsShapeKind::Edge: {
            const b2Vec2 v1(def.edge_x1 + offset_m.x, def.edge_y1 + offset_m.y);
            const b2Vec2 v2(def.edge_x2 + offset_m.x, def.edge_y2 + offset_m.y);
            if (b2DistanceSquared(v1, v2) < 1e-6f) return false;
            out_edge.SetTwoSided(v1, v2);
            out_ptr = &out_edge;
            return true;
        }
        case PhysicsShapeKind::Chain: {
            std::vector<b2Vec2> pts;
            pts.reserve(def.points.size());
            for (const Vec2f& p : def.points) {
                const b2Vec2 v(p.x + offset_m.x, p.y + offset_m.y);
                if (pts.empty() || b2DistanceSquared(pts.back(), v) >= 1e-6f) {
                    pts.push_back(v);
                }
            }
            if (def.chain_loop) {
                if (pts.size() >= 2u && b2DistanceSquared(pts.front(), pts.back()) < 1e-6f) {
                    pts.pop_back();
                }
                if (pts.size() < 3u) return false;
                out_chain.CreateLoop(pts.data(), static_cast<std::int32_t>(pts.size()));
            } else {
                if (pts.size() < 2u) return false;
                const b2Vec2 prev = pts.front() + (pts.front() - pts[1]);
                const b2Vec2 next = pts.back() + (pts.back() - pts[pts.size() - 2u]);
                out_chain.CreateChain(pts.data(), static_cast<std::int32_t>(pts.size()), prev, next);
            }
            out_ptr = &out_chain;
            return true;
        }
        default:
            return false;
    }
}

bool point_in_polygon(float px, float py, const std::vector<Vec2f>& poly) noexcept {
    if (poly.size() < 3u) return false;
    bool inside = false;
    for (std::size_t i = 0, j = poly.size() - 1u; i < poly.size(); j = i++) {
        const float xi = poly[i].x, yi = poly[i].y;
        const float xj = poly[j].x, yj = poly[j].y;
        const bool intersect = ((yi > py) != (yj > py)) &&
            (px < (xj - xi) * (py - yi) / ((yj - yi) != 0.0f ? (yj - yi) : 1e-6f) + xi);
        if (intersect) inside = !inside;
    }
    return inside;
}

} // namespace

struct PhysicsWorld::ContactFilterImpl final : public b2ContactFilter {
    PhysicsWorld* owner = nullptr;

    bool ShouldCollide(b2Fixture* fixtureA, b2Fixture* fixtureB) override {
        const b2Filter& fa = fixtureA->GetFilterData();
        const b2Filter& fb = fixtureB->GetFilterData();
        if (fa.groupIndex == fb.groupIndex && fa.groupIndex != 0) {
            return fa.groupIndex > 0;
        }
        if (owner == nullptr) return true;
        const std::int32_t obj_a = static_cast<std::int32_t>(static_cast<std::intptr_t>(fixtureA->GetUserData().pointer)) - 1;
        const std::int32_t obj_b = static_cast<std::int32_t>(static_cast<std::intptr_t>(fixtureB->GetUserData().pointer)) - 1;
        return owner->should_objects_collide(obj_a, obj_b);
    }
};

struct PhysicsWorld::ContactListenerImpl final : public b2ContactListener {
    PhysicsWorld* owner = nullptr;

    void BeginContact(b2Contact* contact) override {
        if (owner == nullptr || contact == nullptr) return;
        b2Fixture* fa = contact->GetFixtureA();
        b2Fixture* fb = contact->GetFixtureB();
        if (fa && fb && (fa->IsSensor() || fb->IsSensor())) {
            record(contact);
        }
    }

    void PostSolve(b2Contact* contact, const b2ContactImpulse* /*impulse*/) override {
        if (owner == nullptr || contact == nullptr) return;
        record(contact);
    }

    void record(b2Contact* contact) {
        b2WorldManifold wm{};
        contact->GetWorldManifold(&wm);
        const b2Manifold* m = contact->GetManifold();
        const int count = (m != nullptr) ? std::min<int>(m->pointCount, b2_maxManifoldPoints) : 0;
        float px[b2_maxManifoldPoints]{};
        float py[b2_maxManifoldPoints]{};
        for (int i = 0; i < count; ++i) {
            px[i] = wm.points[i].x;
            py[i] = wm.points[i].y;
        }
        owner->record_contact(contact->GetFixtureA(), contact->GetFixtureB(), count, px, py, wm.normal.x, wm.normal.y);
    }
};

PhysicsWorld::PhysicsWorld() = default;
PhysicsWorld::~PhysicsWorld() {
    clear_all();
}

void PhysicsWorld::init(const GameData& data) {
    clear_all();
    data_ = &data;
    build_collision_matrix();
}

void PhysicsWorld::clear_all() {
    destroy_world();
    fixture_defs_.clear();
    next_fixture_def_id_ = 1;
    pending_contacts_.clear();
    active_collisions_.clear();
    particles_.clear();
    particle_groups_.clear();
    pending_group_ = {};
    next_particle_id_ = 1;
    next_particle_group_id_ = 1;
}

void PhysicsWorld::destroy_world() {
    joints_.clear();
    bodies_.clear();
    pending_contacts_.clear();
    active_collisions_.clear();
    if (world_) {
        world_->SetContactListener(nullptr);
        world_->SetContactFilter(nullptr);
        world_.reset();
    }
    contact_listener_.reset();
    contact_filter_.reset();
}

void PhysicsWorld::build_collision_matrix() {
    object_count_ = (data_ != nullptr) ? data_->objects.size() : 0u;
    object_collides_.assign(object_count_ * object_count_, 0u);
    if (data_ == nullptr || object_count_ == 0u) return;

    // Collect ancestor lists for every object (including self)
    std::vector<std::vector<std::int32_t>> ancestors(object_count_);
    for (std::size_t i = 0; i < object_count_; ++i) {
        std::int32_t cur = static_cast<std::int32_t>(i);
        int guard = 0;
        while (cur >= 0 && static_cast<std::size_t>(cur) < object_count_ && guard++ < 128) {
            ancestors[i].push_back(cur);
            cur = data_->objects[static_cast<std::size_t>(cur)].parent_id;
        }
    }

    // Collect direct collision event targets per object (EVENT_COLLISION == 4)
    constexpr std::size_t kEvCollision = 4u;
    std::vector<std::unordered_set<std::int32_t>> col_targets(object_count_);
    for (std::size_t i = 0; i < object_count_; ++i) {
        for (std::int32_t anc : ancestors[i]) {
            const ObjectAsset& oa = data_->objects[static_cast<std::size_t>(anc)];
            if (oa.events.size() > kEvCollision) {
                for (const EventEntry& ev : oa.events[kEvCollision]) {
                    col_targets[i].insert(static_cast<std::int32_t>(ev.subtype));
                }
            }
        }
    }

    // Two objects A and B collide if A's collision targets contain any ancestor of B, or vice versa.
    for (std::size_t a = 0; a < object_count_; ++a) {
        for (std::size_t b = a; b < object_count_; ++b) {
            bool hit = false;
            for (std::int32_t anc_b : ancestors[b]) {
                if (col_targets[a].count(anc_b) > 0u) { hit = true; break; }
            }
            if (!hit) {
                for (std::int32_t anc_a : ancestors[a]) {
                    if (col_targets[b].count(anc_a) > 0u) { hit = true; break; }
                }
            }
            if (hit) {
                object_collides_[a * object_count_ + b] = 1u;
                object_collides_[b * object_count_ + a] = 1u;
            }
        }
    }
}

bool PhysicsWorld::should_objects_collide(std::int32_t obj_a, std::int32_t obj_b) const noexcept {
    if (obj_a < 0 || obj_b < 0 ||
        static_cast<std::size_t>(obj_a) >= object_count_ ||
        static_cast<std::size_t>(obj_b) >= object_count_) {
        return true;
    }
    return object_collides_[static_cast<std::size_t>(obj_a) * object_count_ + static_cast<std::size_t>(obj_b)] != 0u;
}

void PhysicsWorld::swap_room_state(PhysicsWorld& other) {
    std::swap(world_, other.world_);
    std::swap(contact_filter_, other.contact_filter_);
    std::swap(contact_listener_, other.contact_listener_);
    std::swap(pixel_to_meter_, other.pixel_to_meter_);
    std::swap(update_speed_, other.update_speed_);
    std::swap(update_iterations_, other.update_iterations_);
    std::swap(last_time_step_, other.last_time_step_);
    std::swap(paused_, other.paused_);
    std::swap(bodies_, other.bodies_);
    std::swap(joints_, other.joints_);
    std::swap(pending_contacts_, other.pending_contacts_);
    std::swap(active_collisions_, other.active_collisions_);
    std::swap(particle_radius_, other.particle_radius_);
    std::swap(particle_density_, other.particle_density_);
    std::swap(particle_damping_, other.particle_damping_);
    std::swap(particle_gravity_scale_, other.particle_gravity_scale_);
    std::swap(particle_max_count_, other.particle_max_count_);
    std::swap(particles_, other.particles_);
    std::swap(particle_groups_, other.particle_groups_);
    std::swap(pending_group_, other.pending_group_);
    if (contact_filter_) contact_filter_->owner = this;
    if (contact_listener_) contact_listener_->owner = this;
    if (other.contact_filter_) other.contact_filter_->owner = &other;
    if (other.contact_listener_) other.contact_listener_->owner = &other;
}

void PhysicsWorld::on_room_loaded(const RoomAsset& room, double room_speed) {
    destroy_world();
    particles_.clear();
    particle_groups_.clear();
    pending_group_ = {};
    paused_ = false;
    if (room.physics_world) {
        const float ptm = (room.physics_pix_to_meters > 0.0f) ? room.physics_pix_to_meters : 0.1f;
        create_world(ptm, room.physics_gravity_x, room.physics_gravity_y, (room_speed > 0.0) ? room_speed : 60.0);
    }
}

void PhysicsWorld::create_world(float pixel_to_meter, float gx, float gy, double update_speed) {
    if (world_) {
        pixel_to_meter_ = (pixel_to_meter > 0.0f) ? pixel_to_meter : 0.1f;
        update_speed_ = (update_speed > 0.0) ? update_speed : 60.0;
        set_gravity(gx, gy);
        return;
    }
    pixel_to_meter_ = (pixel_to_meter > 0.0f) ? pixel_to_meter : 0.1f;
    update_speed_ = (update_speed > 0.0) ? update_speed : 60.0;
    update_iterations_ = 10;
    paused_ = false;

    world_ = std::make_unique<b2World>(b2Vec2(gx, gy));
    contact_filter_ = std::make_unique<ContactFilterImpl>();
    contact_filter_->owner = this;
    contact_listener_ = std::make_unique<ContactListenerImpl>();
    contact_listener_->owner = this;
    world_->SetContactFilter(contact_filter_.get());
    world_->SetContactListener(contact_listener_.get());
}

void PhysicsWorld::set_gravity(float gx, float gy) {
    if (!world_) return;
    world_->SetGravity(b2Vec2(gx, gy));
    if (gx != 0.0f || gy != 0.0f) {
        for (b2Body* b = world_->GetBodyList(); b != nullptr; b = b->GetNext()) {
            if (b->GetType() == b2_dynamicBody) {
                b->SetAwake(true);
            }
        }
    }
}

void PhysicsWorld::set_update_speed(double speed) {
    if (speed > 0.0) update_speed_ = speed;
}

void PhysicsWorld::set_update_iterations(int iterations) {
    if (iterations > 0) update_iterations_ = iterations;
}

PhysicsWorld::BodyRecord* PhysicsWorld::find_body(std::int32_t id) noexcept {
    const auto it = bodies_.find(id);
    return (it != bodies_.end() && it->second.body != nullptr) ? &it->second : nullptr;
}

const PhysicsWorld::BodyRecord* PhysicsWorld::find_body(std::int32_t id) const noexcept {
    const auto it = bodies_.find(id);
    return (it != bodies_.end() && it->second.body != nullptr) ? &it->second : nullptr;
}

bool PhysicsWorld::has_body(std::int32_t instance_id) const noexcept {
    return find_body(instance_id) != nullptr;
}

void PhysicsWorld::build_object_body(InstanceObject& inst) {
    if (!world_ || data_ == nullptr) return;
    if (inst.object_index < 0 || static_cast<std::size_t>(inst.object_index) >= data_->objects.size()) return;
    const ObjectAsset& obj = data_->objects[static_cast<std::size_t>(inst.object_index)];
    if (!obj.physics_enabled) return;

    // Destroy existing body if rebuilding (e.g. persistent instance entering new room)
    if (has_body(inst.instance_id)) {
        destroy_instance_body(inst.instance_id);
    }

    const std::int32_t fix_id = fixture_create();
    PhysicsFixtureDefData* fd = get_fixture_def(fix_id);
    if (!fd) return;

    float xoffs_px = 0.0f;
    float yoffs_px = 0.0f;
    const float sx = static_cast<float>(inst.image_xscale);
    const float sy = static_cast<float>(inst.image_yscale);

    if (obj.physics_shape == 0u) { // Circle
        const float img_scale = (std::fabs(sx - sy) < 0.0001f) ? std::fabs(sx) : 1.0f;
        float cx = 0.0f, cy = 0.0f, rad = 16.0f;
        if (obj.physics_vertices.size() >= 2u) {
            cx = obj.physics_vertices[0].x;
            cy = obj.physics_vertices[0].y;
            rad = obj.physics_vertices[1].x;
        } else if (inst.sprite_index >= 0 && static_cast<std::size_t>(inst.sprite_index) < data_->sprites.size()) {
            const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(inst.sprite_index)];
            rad = static_cast<float>(std::min(spr.width, spr.height)) * 0.5f;
        }
        xoffs_px = -cx * img_scale;
        yoffs_px = -cy * img_scale;
        fd->shape_kind = PhysicsShapeKind::Circle;
        fd->radius = std::max(std::fabs(rad * img_scale), 0.5f) * pixel_to_meter_;
    } else { // Box (1) or Polygon (2)
        fd->shape_kind = PhysicsShapeKind::Polygon;
        if (!obj.physics_vertices.empty()) {
            const bool neg_det = (sx * sy) < 0.0f;
            if (neg_det) {
                for (std::size_t i = obj.physics_vertices.size(); i > 0u; --i) {
                    const Vec2f& v = obj.physics_vertices[i - 1u];
                    fd->points.push_back(Vec2f{v.x * sx * pixel_to_meter_, v.y * sy * pixel_to_meter_});
                }
            } else {
                for (const Vec2f& v : obj.physics_vertices) {
                    fd->points.push_back(Vec2f{v.x * sx * pixel_to_meter_, v.y * sy * pixel_to_meter_});
                }
            }
        } else if (inst.sprite_index >= 0 && static_cast<std::size_t>(inst.sprite_index) < data_->sprites.size()) {
            const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(inst.sprite_index)];
            const float x0 = -static_cast<float>(spr.origin_x) * sx * pixel_to_meter_;
            const float y0 = -static_cast<float>(spr.origin_y) * sy * pixel_to_meter_;
            const float x1 = (static_cast<float>(spr.width) - static_cast<float>(spr.origin_x)) * sx * pixel_to_meter_;
            const float y1 = (static_cast<float>(spr.height) - static_cast<float>(spr.origin_y)) * sy * pixel_to_meter_;
            fd->points = {Vec2f{x0, y0}, Vec2f{x1, y0}, Vec2f{x1, y1}, Vec2f{x0, y1}};
        }
    }

    fd->angular_damping = obj.physics_angular_damping;
    fd->linear_damping = obj.physics_linear_damping;
    fd->is_sensor = obj.physics_sensor;
    fd->collision_group = static_cast<std::int16_t>(static_cast<std::int32_t>(obj.physics_group));
    fd->density = obj.physics_density;
    fd->restitution = obj.physics_restitution;
    fd->friction = obj.physics_friction;
    fd->awake = obj.physics_awake;
    fd->kinematic = obj.physics_kinematic;

    (void)bind_fixture(fix_id, inst, xoffs_px, yoffs_px, false);
    fixture_delete(fix_id);
}

void PhysicsWorld::destroy_instance_body(std::int32_t instance_id) {
    const auto it = bodies_.find(instance_id);
    if (it == bodies_.end()) return;
    b2Body* body = it->second.body;
    bodies_.erase(it);
    active_collisions_.erase(instance_id);
    if (world_ && body != nullptr) {
        // Erase joint records attached to this body before Box2D destroys them automatically
        for (auto jit = joints_.begin(); jit != joints_.end(); ) {
            b2Joint* j = jit->second.joint;
            if (j == nullptr || j->GetBodyA() == body || j->GetBodyB() == body) {
                jit = joints_.erase(jit);
            } else {
                ++jit;
            }
        }
        world_->DestroyBody(body);
    }
}

void PhysicsWorld::refresh_instance_from_body(InstanceObject& inst, double /*target_fps*/) {
    BodyRecord* rec = find_body(inst.instance_id);
    if (!rec || !rec->body) return;

    const float mtp = meter_to_pixel();
    const b2Vec2 pos = rec->body->GetPosition();
    const float angle_rad = rec->body->GetAngle();
    const b2Vec2 vis = rotate_vec(rec->visual_offset_x_px, rec->visual_offset_y_px, angle_rad);

    inst.x = static_cast<double>(pos.x * mtp + vis.x);
    inst.y = static_cast<double>(pos.y * mtp + vis.y);
    inst.image_angle = static_cast<double>(-angle_rad) * kRadToDeg;
    inst.mark_bbox_dirty();

    if (!rec->has_prev) {
        rec->prev_x_px = static_cast<double>(pos.x * mtp);
        rec->prev_y_px = static_cast<double>(pos.y * mtp);
        rec->has_prev = true;
    }
}

void PhysicsWorld::record_contact(b2Fixture* a, b2Fixture* b, int pt_count, const float* pts_x, const float* pts_y, float nx, float ny) {
    if (!a || !b || !a->GetBody() || !b->GetBody()) return;
    const std::int32_t id_a = static_cast<std::int32_t>(static_cast<std::intptr_t>(a->GetBody()->GetUserData().pointer));
    const std::int32_t id_b = static_cast<std::int32_t>(static_cast<std::intptr_t>(b->GetBody()->GetUserData().pointer));
    if (id_a <= 0 || id_b <= 0) return;

    const float mtp = meter_to_pixel();
    for (ContactRecord& cr : pending_contacts_) {
        if ((cr.fixture_a == a && cr.fixture_b == b) || (cr.fixture_a == b && cr.fixture_b == a)) {
            for (int i = 0; i < pt_count; ++i) {
                cr.pts_x_px.push_back(static_cast<double>(pts_x[i] * mtp));
                cr.pts_y_px.push_back(static_cast<double>(pts_y[i] * mtp));
            }
            return;
        }
    }

    ContactRecord cr{};
    cr.fixture_a = a;
    cr.fixture_b = b;
    cr.inst_a = id_a;
    cr.inst_b = id_b;
    cr.normal_x = static_cast<double>(nx);
    cr.normal_y = static_cast<double>(ny);
    for (int i = 0; i < pt_count; ++i) {
        cr.pts_x_px.push_back(static_cast<double>(pts_x[i] * mtp));
        cr.pts_y_px.push_back(static_cast<double>(pts_y[i] * mtp));
    }
    pending_contacts_.push_back(std::move(cr));
}

Status PhysicsWorld::step(Vm& vm, double room_speed) {
    if (!world_ || paused_ || room_speed <= 0.0) {
        return Status::ok_result();
    }

    const float mtp = meter_to_pixel();

    // 1. Clean destroyed bodies & store previous positions
    std::vector<std::int32_t> dead_ids;
    for (auto& [id, rec] : bodies_) {
        InstanceObject* inst = vm.find_instance_by_id(id);
        if (inst == nullptr || inst->destroyed) {
            dead_ids.push_back(id);
            continue;
        }
        if (rec.body != nullptr) {
            const b2Vec2 pos = rec.body->GetPosition();
            rec.prev_x_px = static_cast<double>(pos.x * mtp);
            rec.prev_y_px = static_cast<double>(pos.y * mtp);
            rec.has_prev = true;
        }
    }
    for (std::int32_t id : dead_ids) {
        destroy_instance_body(id);
    }

    // 2. Step Box2D world
    pending_contacts_.clear();
    const double upd_spd = (update_speed_ > 0.0) ? update_speed_ : room_speed;
    const double time_slice = 1.0 / upd_spd;
    double remaining = upd_spd / room_speed;
    while (remaining > 0.0) {
        const float dt = static_cast<float>((remaining > 1.0) ? time_slice : (time_slice * remaining));
        last_time_step_ = (dt > 0.0f) ? dt : (1.0f / 60.0f);
        world_->Step(last_time_step_, update_iterations_, update_iterations_);
        step_particles(last_time_step_);
        remaining -= 1.0;
    }
    world_->ClearForces();

    // 3. Sync transforms back to instances
    for (auto& [id, rec] : bodies_) {
        if (InstanceObject* inst = vm.find_instance_by_id(id); inst != nullptr && !inst->destroyed) {
            refresh_instance_from_body(*inst, room_speed);
        }
    }

    // 4. Dispatch physics contact events (EVENT_COLLISION == 4)
    auto contacts = std::move(pending_contacts_);
    pending_contacts_.clear();
    constexpr std::int32_t kEvCollision = 4;

    for (const ContactRecord& cr : contacts) {
        InstanceObject* inst_a = vm.find_instance_by_id(cr.inst_a);
        InstanceObject* inst_b = vm.find_instance_by_id(cr.inst_b);
        if (inst_a == nullptr || inst_b == nullptr || inst_a->destroyed || inst_b->destroyed) continue;
        if (!inst_a->active || !inst_b->active) continue;

        PhysicsCollisionState st_a{};
        st_a.point_count = static_cast<int>(cr.pts_x_px.size());
        st_a.col_x = cr.pts_x_px;
        st_a.col_y = cr.pts_y_px;
        st_a.normal_x = cr.normal_x;
        st_a.normal_y = cr.normal_y;

        PhysicsCollisionState st_b = st_a;
        active_collisions_[inst_a->instance_id] = st_a;
        active_collisions_[inst_b->instance_id] = st_b;

        if (const Status s = vm.perform_event_on_instance(inst_a, inst_b, kEvCollision, inst_b->object_index); !s) {
            active_collisions_.erase(inst_a->instance_id);
            active_collisions_.erase(inst_b->instance_id);
            return s;
        }
        if (!inst_a->destroyed && !inst_b->destroyed) {
            if (const Status s = vm.perform_event_on_instance(inst_b, inst_a, kEvCollision, inst_a->object_index); !s) {
                active_collisions_.erase(inst_a->instance_id);
                active_collisions_.erase(inst_b->instance_id);
                return s;
            }
        }

        active_collisions_.erase(cr.inst_a);
        active_collisions_.erase(cr.inst_b);
        if (vm.has_pending_transition() || vm.is_game_ended()) break;
    }

    return Status::ok_result();
}

std::int32_t PhysicsWorld::fixture_create() {
    const std::int32_t id = next_fixture_def_id_++;
    fixture_defs_[id] = PhysicsFixtureDefData{};
    return id;
}

void PhysicsWorld::fixture_delete(std::int32_t fixture_id) {
    fixture_defs_.erase(fixture_id);
}

PhysicsFixtureDefData* PhysicsWorld::get_fixture_def(std::int32_t fixture_id) noexcept {
    const auto it = fixture_defs_.find(fixture_id);
    return (it != fixture_defs_.end() && it->second.alive) ? &it->second : nullptr;
}

std::int32_t PhysicsWorld::bind_fixture(
    std::int32_t fixture_id,
    InstanceObject& inst,
    float offset_x_px,
    float offset_y_px,
    bool apply_offset_to_body) {
    if (!world_) return -1;
    const PhysicsFixtureDefData* def = get_fixture_def(fixture_id);
    if (!def) return -1;

    const float angle_rad = static_cast<float>(-inst.image_angle * kDegToRad);
    const b2BodyType body_type = (def->density > 0.0f)
        ? b2_dynamicBody
        : (def->kinematic ? b2_kinematicBody : b2_staticBody);

    b2CircleShape circle_shape;
    b2PolygonShape poly_shape;
    b2EdgeShape edge_shape;
    b2ChainShape chain_shape;
    const b2Shape* shape_ptr = nullptr;

    BodyRecord* existing = find_body(inst.instance_id);
    if (existing != nullptr) {
        if (existing->body->GetFixtureList() == nullptr) {
            existing->body->SetType(body_type);
        }
        const b2Vec2 offs_m = rotate_vec(offset_x_px * pixel_to_meter_, offset_y_px * pixel_to_meter_, angle_rad);
        if (!build_b2_shape(*def, offs_m, circle_shape, poly_shape, edge_shape, chain_shape, shape_ptr)) {
            return -1;
        }
        b2FixtureDef fdef;
        fdef.shape = shape_ptr;
        fdef.density = def->density;
        fdef.friction = def->friction;
        fdef.restitution = def->restitution;
        fdef.isSensor = def->is_sensor;
        fdef.filter.groupIndex = def->collision_group;
        fdef.userData.pointer = static_cast<std::uintptr_t>(inst.object_index + 1);
        b2Fixture* fix = existing->body->CreateFixture(&fdef);
        const std::int32_t bound_id = existing->next_bound_id++;
        existing->bound_fixtures[bound_id] = fix;
        return bound_id;
    }

    b2BodyDef bdef;
    bdef.type = body_type;
    bdef.angle = angle_rad;
    bdef.linearDamping = def->linear_damping;
    bdef.angularDamping = def->angular_damping;
    bdef.awake = def->awake;
    bdef.userData.pointer = static_cast<std::uintptr_t>(inst.instance_id);

    b2Vec2 shape_offs_m(0.0f, 0.0f);
    float vis_ox = 0.0f;
    float vis_oy = 0.0f;
    if (apply_offset_to_body) {
        const b2Vec2 rot_offs = rotate_vec(offset_x_px, offset_y_px, angle_rad);
        bdef.position.Set(
            (static_cast<float>(inst.x) - rot_offs.x) * pixel_to_meter_,
            (static_cast<float>(inst.y) - rot_offs.y) * pixel_to_meter_);
        vis_ox = offset_x_px;
        vis_oy = offset_y_px;
    } else {
        bdef.position.Set(
            static_cast<float>(inst.x) * pixel_to_meter_,
            static_cast<float>(inst.y) * pixel_to_meter_);
        shape_offs_m = b2Vec2(offset_x_px * pixel_to_meter_, offset_y_px * pixel_to_meter_);
    }

    if (!build_b2_shape(*def, shape_offs_m, circle_shape, poly_shape, edge_shape, chain_shape, shape_ptr)) {
        return -1;
    }

    b2Body* body = world_->CreateBody(&bdef);
    b2FixtureDef fdef;
    fdef.shape = shape_ptr;
    fdef.density = def->density;
    fdef.friction = def->friction;
    fdef.restitution = def->restitution;
    fdef.isSensor = def->is_sensor;
    fdef.filter.groupIndex = def->collision_group;
    fdef.userData.pointer = static_cast<std::uintptr_t>(inst.object_index + 1);
    b2Fixture* fix = body->CreateFixture(&fdef);

    BodyRecord rec{};
    rec.instance_id = inst.instance_id;
    rec.object_index = inst.object_index;
    rec.body = body;
    rec.visual_offset_x_px = vis_ox;
    rec.visual_offset_y_px = vis_oy;
    rec.prev_x_px = static_cast<double>(bdef.position.x * meter_to_pixel());
    rec.prev_y_px = static_cast<double>(bdef.position.y * meter_to_pixel());
    rec.has_prev = true;
    const std::int32_t bound_id = rec.next_bound_id++;
    rec.bound_fixtures[bound_id] = fix;
    bodies_[inst.instance_id] = std::move(rec);

    refresh_instance_from_body(inst, update_speed_);
    return bound_id;
}

void PhysicsWorld::remove_bound_fixture(std::int32_t instance_id, std::int32_t bound_fixture_id) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    const auto it = rec->bound_fixtures.find(bound_fixture_id);
    if (it == rec->bound_fixtures.end()) return;
    if (it->second != nullptr) {
        rec->body->DestroyFixture(it->second);
    }
    rec->bound_fixtures.erase(it);
}

double PhysicsWorld::get_fixture_density(std::int32_t instance_id, std::int32_t bound_fixture_id) const {
    const BodyRecord* rec = find_body(instance_id);
    if (!rec) return 0.0;
    const auto it = rec->bound_fixtures.find(bound_fixture_id);
    return (it != rec->bound_fixtures.end() && it->second) ? static_cast<double>(it->second->GetDensity()) : 0.0;
}

double PhysicsWorld::get_fixture_friction(std::int32_t instance_id, std::int32_t bound_fixture_id) const {
    const BodyRecord* rec = find_body(instance_id);
    if (!rec) return 0.0;
    const auto it = rec->bound_fixtures.find(bound_fixture_id);
    return (it != rec->bound_fixtures.end() && it->second) ? static_cast<double>(it->second->GetFriction()) : 0.0;
}

double PhysicsWorld::get_fixture_restitution(std::int32_t instance_id, std::int32_t bound_fixture_id) const {
    const BodyRecord* rec = find_body(instance_id);
    if (!rec) return 0.0;
    const auto it = rec->bound_fixtures.find(bound_fixture_id);
    return (it != rec->bound_fixtures.end() && it->second) ? static_cast<double>(it->second->GetRestitution()) : 0.0;
}

void PhysicsWorld::set_fixture_density(std::int32_t instance_id, std::int32_t bound_fixture_id, float val) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec) return;
    const auto it = rec->bound_fixtures.find(bound_fixture_id);
    if (it != rec->bound_fixtures.end() && it->second) {
        it->second->SetDensity(val);
        rec->body->ResetMassData();
    }
}

void PhysicsWorld::set_fixture_friction(std::int32_t instance_id, std::int32_t bound_fixture_id, float val) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec) return;
    const auto it = rec->bound_fixtures.find(bound_fixture_id);
    if (it != rec->bound_fixtures.end() && it->second) {
        it->second->SetFriction(val);
    }
}

void PhysicsWorld::set_fixture_restitution(std::int32_t instance_id, std::int32_t bound_fixture_id, float val) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec) return;
    const auto it = rec->bound_fixtures.find(bound_fixture_id);
    if (it != rec->bound_fixtures.end() && it->second) {
        it->second->SetRestitution(val);
    }
}

void PhysicsWorld::apply_force(std::int32_t instance_id, float wx_px, float wy_px, float fx, float fy) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    rec->body->ApplyForce(b2Vec2(fx, fy), b2Vec2(wx_px * pixel_to_meter_, wy_px * pixel_to_meter_), true);
}

void PhysicsWorld::apply_impulse(std::int32_t instance_id, float wx_px, float wy_px, float ix, float iy) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    rec->body->ApplyLinearImpulse(b2Vec2(ix, iy), b2Vec2(wx_px * pixel_to_meter_, wy_px * pixel_to_meter_), true);
}

void PhysicsWorld::apply_local_force(std::int32_t instance_id, float lx_px, float ly_px, float fx, float fy) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    const b2Vec2 wf = rec->body->GetWorldVector(b2Vec2(fx, fy));
    const b2Vec2 wp = rec->body->GetWorldPoint(b2Vec2(lx_px * pixel_to_meter_, ly_px * pixel_to_meter_));
    rec->body->ApplyForce(wf, wp, true);
}

void PhysicsWorld::apply_local_impulse(std::int32_t instance_id, float lx_px, float ly_px, float ix, float iy) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    const b2Vec2 wi = rec->body->GetWorldVector(b2Vec2(ix, iy));
    const b2Vec2 wp = rec->body->GetWorldPoint(b2Vec2(lx_px * pixel_to_meter_, ly_px * pixel_to_meter_));
    rec->body->ApplyLinearImpulse(wi, wp, true);
}

void PhysicsWorld::apply_torque(std::int32_t instance_id, float torque) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    rec->body->ApplyTorque(torque, true);
}

void PhysicsWorld::apply_angular_impulse(std::int32_t instance_id, float impulse) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    rec->body->ApplyAngularImpulse(impulse, true);
}

void PhysicsWorld::set_mass_properties(std::int32_t instance_id, float mass, float com_x_px, float com_y_px, float inertia) {
    BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    b2MassData md{};
    md.mass = mass;
    md.center.Set(com_x_px * pixel_to_meter_, com_y_px * pixel_to_meter_);
    md.I = inertia;
    rec->body->SetMassData(&md);
}

bool PhysicsWorld::test_overlap(std::int32_t inst_a_id, std::int32_t inst_b_id, float x_px, float y_px, float angle_deg) const {
    if (inst_a_id == inst_b_id) return false;
    const BodyRecord* ra = find_body(inst_a_id);
    const BodyRecord* rb = find_body(inst_b_id);
    if (!ra || !rb || !ra->body || !rb->body) return false;

    b2Transform xf_a;
    xf_a.Set(b2Vec2(x_px * pixel_to_meter_, y_px * pixel_to_meter_), static_cast<float>(angle_deg * kDegToRad));
    const b2Transform& xf_b = rb->body->GetTransform();

    for (const b2Fixture* fa = ra->body->GetFixtureList(); fa != nullptr; fa = fa->GetNext()) {
        const b2Shape* sa = fa->GetShape();
        for (const b2Fixture* fb = rb->body->GetFixtureList(); fb != nullptr; fb = fb->GetNext()) {
            const b2Shape* sb = fb->GetShape();
            const std::int32_t ca = sa->GetChildCount();
            const std::int32_t cb = sb->GetChildCount();
            for (std::int32_t ia = 0; ia < ca; ++ia) {
                for (std::int32_t ib = 0; ib < cb; ++ib) {
                    if (b2TestOverlap(sa, ia, sb, ib, xf_a, xf_b)) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Joints
// ---------------------------------------------------------------------------

std::int32_t PhysicsWorld::create_distance_joint(
    std::int32_t inst_a, std::int32_t inst_b, float ax1, float ay1, float ax2, float ay2, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    b2DistanceJointDef def;
    def.Initialize(ra->body, rb->body,
        b2Vec2(ax1 * pixel_to_meter_, ay1 * pixel_to_meter_),
        b2Vec2(ax2 * pixel_to_meter_, ay2 * pixel_to_meter_));
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, 0.0f, 0.0f};
    return id;
}

std::int32_t PhysicsWorld::create_rope_joint(
    std::int32_t inst_a, std::int32_t inst_b, float ax1, float ay1, float ax2, float ay2, float max_len_px, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    b2DistanceJointDef def;
    def.Initialize(ra->body, rb->body,
        b2Vec2(ax1 * pixel_to_meter_, ay1 * pixel_to_meter_),
        b2Vec2(ax2 * pixel_to_meter_, ay2 * pixel_to_meter_));
    def.minLength = 0.0f;
    def.maxLength = std::max(max_len_px * pixel_to_meter_, 0.005f);
    def.length = def.maxLength;
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, true, 0.0f, 0.0f};
    return id;
}

std::int32_t PhysicsWorld::create_revolute_joint(
    std::int32_t inst_a, std::int32_t inst_b, float ax, float ay,
    float lower_deg, float upper_deg, bool limit,
    float max_torque, float motor_speed, bool motor, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    b2RevoluteJointDef def;
    def.Initialize(ra->body, rb->body, b2Vec2(ax * pixel_to_meter_, ay * pixel_to_meter_));
    def.lowerAngle = static_cast<float>(lower_deg * kDegToRad);
    def.upperAngle = static_cast<float>(upper_deg * kDegToRad);
    def.enableLimit = limit;
    def.maxMotorTorque = max_torque;
    def.motorSpeed = motor_speed;
    def.enableMotor = motor;
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, 0.0f, 0.0f};
    return id;
}

std::int32_t PhysicsWorld::create_prismatic_joint(
    std::int32_t inst_a, std::int32_t inst_b, float ax, float ay,
    float axis_x, float axis_y, float lower_px, float upper_px, bool limit,
    float max_force, float motor_speed, bool motor, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    b2Vec2 axis(axis_x, axis_y);
    if (axis.LengthSquared() < 1e-8f) axis.Set(1.0f, 0.0f);
    axis.Normalize();

    b2PrismaticJointDef def;
    def.Initialize(ra->body, rb->body, b2Vec2(ax * pixel_to_meter_, ay * pixel_to_meter_), axis);
    def.lowerTranslation = lower_px * pixel_to_meter_;
    def.upperTranslation = upper_px * pixel_to_meter_;
    def.enableLimit = limit;
    def.maxMotorForce = max_force;
    def.motorSpeed = motor_speed;
    def.enableMotor = motor;
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, 0.0f, 0.0f};
    return id;
}

std::int32_t PhysicsWorld::create_pulley_joint(
    std::int32_t inst_a, std::int32_t inst_b,
    float gx1, float gy1, float gx2, float gy2,
    float lx1, float ly1, float lx2, float ly2, float ratio, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    const b2Vec2 ga(gx1 * pixel_to_meter_, gy1 * pixel_to_meter_);
    const b2Vec2 gb(gx2 * pixel_to_meter_, gy2 * pixel_to_meter_);
    const b2Vec2 wa = ra->body->GetWorldPoint(b2Vec2(lx1 * pixel_to_meter_, ly1 * pixel_to_meter_));
    const b2Vec2 wb = rb->body->GetWorldPoint(b2Vec2(lx2 * pixel_to_meter_, ly2 * pixel_to_meter_));

    b2PulleyJointDef def;
    def.Initialize(ra->body, rb->body, ga, gb, wa, wb, (ratio > 0.0f) ? ratio : 1.0f);
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, 0.0f, 0.0f};
    return id;
}

std::int32_t PhysicsWorld::create_wheel_joint(
    std::int32_t inst_a, std::int32_t inst_b, float ax, float ay,
    float axis_x, float axis_y, bool motor, float max_torque, float motor_speed,
    float freq_hz, float damping_ratio, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    b2Vec2 axis(axis_x, axis_y);
    if (axis.LengthSquared() < 1e-8f) axis.Set(0.0f, 1.0f);
    axis.Normalize();

    b2WheelJointDef def;
    def.Initialize(ra->body, rb->body, b2Vec2(ax * pixel_to_meter_, ay * pixel_to_meter_), axis);
    def.enableMotor = motor;
    def.maxMotorTorque = max_torque;
    def.motorSpeed = motor_speed;
    if (freq_hz > 0.0f) {
        b2LinearStiffness(def.stiffness, def.damping, freq_hz, damping_ratio, ra->body, rb->body);
    }
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, freq_hz, damping_ratio};
    return id;
}

std::int32_t PhysicsWorld::create_weld_joint(
    std::int32_t inst_a, std::int32_t inst_b, float ax, float ay,
    float ref_angle_deg, float freq_hz, float damping_ratio, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    b2WeldJointDef def;
    def.Initialize(ra->body, rb->body, b2Vec2(ax * pixel_to_meter_, ay * pixel_to_meter_));
    def.referenceAngle = static_cast<float>(ref_angle_deg * kDegToRad);
    if (freq_hz > 0.0f) {
        b2AngularStiffness(def.stiffness, def.damping, freq_hz, damping_ratio, ra->body, rb->body);
    }
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, freq_hz, damping_ratio};
    return id;
}

std::int32_t PhysicsWorld::create_friction_joint(
    std::int32_t inst_a, std::int32_t inst_b, float ax, float ay,
    float max_force, float max_torque, bool collide) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    if (!ra || !rb || ra->body == rb->body) return -1;
    ra->body->SetAwake(true);
    rb->body->SetAwake(true);

    b2FrictionJointDef def;
    def.Initialize(ra->body, rb->body, b2Vec2(ax * pixel_to_meter_, ay * pixel_to_meter_));
    def.maxForce = max_force;
    def.maxTorque = max_torque;
    def.collideConnected = collide;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, 0.0f, 0.0f};
    return id;
}

std::int32_t PhysicsWorld::create_gear_joint(
    std::int32_t inst_a, std::int32_t inst_b, std::int32_t joint1_id, std::int32_t joint2_id, float ratio) {
    if (!world_) return -1;
    BodyRecord* ra = find_body(inst_a);
    BodyRecord* rb = find_body(inst_b);
    const auto j1_it = joints_.find(joint1_id);
    const auto j2_it = joints_.find(joint2_id);
    if (!ra || !rb || j1_it == joints_.end() || j2_it == joints_.end()) return -1;
    if (!j1_it->second.joint || !j2_it->second.joint) return -1;

    b2GearJointDef def;
    def.bodyA = ra->body;
    def.bodyB = rb->body;
    def.joint1 = j1_it->second.joint;
    def.joint2 = j2_it->second.joint;
    def.ratio = ratio;
    b2Joint* j = world_->CreateJoint(&def);
    if (!j) return -1;
    const std::int32_t id = next_joint_id_++;
    joints_[id] = JointRecord{j, false, 0.0f, 0.0f};
    return id;
}

void PhysicsWorld::joint_enable_motor(std::int32_t joint_id, bool enabled) {
    const auto it = joints_.find(joint_id);
    if (it == joints_.end() || !it->second.joint) return;
    b2Joint* j = it->second.joint;
    j->GetBodyA()->SetAwake(true);
    j->GetBodyB()->SetAwake(true);
    switch (j->GetType()) {
        case e_revoluteJoint:  static_cast<b2RevoluteJoint*>(j)->EnableMotor(enabled); break;
        case e_prismaticJoint: static_cast<b2PrismaticJoint*>(j)->EnableMotor(enabled); break;
        case e_wheelJoint:     static_cast<b2WheelJoint*>(j)->EnableMotor(enabled); break;
        default: break;
    }
}

double PhysicsWorld::joint_get_value(std::int32_t joint_id, int field) const {
    const auto it = joints_.find(joint_id);
    if (it == joints_.end() || !it->second.joint) return 0.0;
    const JointRecord& rec = it->second;
    b2Joint* j = rec.joint;
    const float inv_dt = (last_time_step_ > 0.0f) ? (1.0f / last_time_step_) : 60.0f;
    const float mtp = meter_to_pixel();

    switch (field) {
        case kJointAnchor1X: return static_cast<double>(j->GetAnchorA().x * mtp);
        case kJointAnchor1Y: return static_cast<double>(j->GetAnchorA().y * mtp);
        case kJointAnchor2X: return static_cast<double>(j->GetAnchorB().x * mtp);
        case kJointAnchor2Y: return static_cast<double>(j->GetAnchorB().y * mtp);
        case kJointReactionForceX: return static_cast<double>(j->GetReactionForce(inv_dt).x);
        case kJointReactionForceY: return static_cast<double>(j->GetReactionForce(inv_dt).y);
        case kJointReactionTorque: return static_cast<double>(j->GetReactionTorque(inv_dt));
        case kJointMotorSpeed:
            if (j->GetType() == e_revoluteJoint)  return static_cast<double>(static_cast<b2RevoluteJoint*>(j)->GetMotorSpeed());
            if (j->GetType() == e_prismaticJoint) return static_cast<double>(static_cast<b2PrismaticJoint*>(j)->GetMotorSpeed());
            if (j->GetType() == e_wheelJoint)     return static_cast<double>(static_cast<b2WheelJoint*>(j)->GetMotorSpeed());
            return 0.0;
        case kJointAngle:
            if (j->GetType() == e_revoluteJoint) return static_cast<double>(static_cast<b2RevoluteJoint*>(j)->GetJointAngle());
            if (j->GetType() == e_weldJoint)     return static_cast<double>(static_cast<b2WeldJoint*>(j)->GetReferenceAngle());
            return 0.0;
        case kJointMotorTorque:
            if (j->GetType() == e_revoluteJoint) return static_cast<double>(static_cast<b2RevoluteJoint*>(j)->GetMotorTorque(inv_dt));
            if (j->GetType() == e_wheelJoint)    return static_cast<double>(static_cast<b2WheelJoint*>(j)->GetMotorTorque(inv_dt));
            return 0.0;
        case kJointMaxMotorTorque:
            if (j->GetType() == e_revoluteJoint) return static_cast<double>(static_cast<b2RevoluteJoint*>(j)->GetMaxMotorTorque());
            if (j->GetType() == e_wheelJoint)    return static_cast<double>(static_cast<b2WheelJoint*>(j)->GetMaxMotorTorque());
            return 0.0;
        case kJointTranslation:
            if (j->GetType() == e_prismaticJoint) return static_cast<double>(static_cast<b2PrismaticJoint*>(j)->GetJointTranslation() * mtp);
            if (j->GetType() == e_wheelJoint)     return static_cast<double>(static_cast<b2WheelJoint*>(j)->GetJointTranslation() * mtp);
            return 0.0;
        case kJointSpeed:
            if (j->GetType() == e_prismaticJoint) return static_cast<double>(static_cast<b2PrismaticJoint*>(j)->GetJointSpeed());
            if (j->GetType() == e_wheelJoint)     return static_cast<double>(static_cast<b2WheelJoint*>(j)->GetJointLinearSpeed());
            return 0.0;
        case kJointMotorForce:
            if (j->GetType() == e_prismaticJoint) return static_cast<double>(static_cast<b2PrismaticJoint*>(j)->GetMotorForce(inv_dt));
            return 0.0;
        case kJointMaxMotorForce:
            if (j->GetType() == e_prismaticJoint) return static_cast<double>(static_cast<b2PrismaticJoint*>(j)->GetMaxMotorForce());
            return 0.0;
        case kJointLength1:
            if (j->GetType() == e_pulleyJoint)   return static_cast<double>(static_cast<b2PulleyJoint*>(j)->GetLengthA() * mtp);
            if (j->GetType() == e_distanceJoint) return static_cast<double>(static_cast<b2DistanceJoint*>(j)->GetLength() * mtp);
            return 0.0;
        case kJointLength2:
            if (j->GetType() == e_pulleyJoint) return static_cast<double>(static_cast<b2PulleyJoint*>(j)->GetLengthB() * mtp);
            return 0.0;
        case kJointDampingRatio: return static_cast<double>(rec.damping_ratio);
        case kJointFrequency:    return static_cast<double>(rec.freq_hz);
        case kJointLowerAngleLimit:
            if (j->GetType() == e_revoluteJoint) return static_cast<double>(static_cast<b2RevoluteJoint*>(j)->GetLowerLimit()) * kRadToDeg;
            return 0.0;
        case kJointUpperAngleLimit:
            if (j->GetType() == e_revoluteJoint) return static_cast<double>(static_cast<b2RevoluteJoint*>(j)->GetUpperLimit()) * kRadToDeg;
            return 0.0;
        case kJointAngleLimits:
            if (j->GetType() == e_revoluteJoint) return static_cast<b2RevoluteJoint*>(j)->IsLimitEnabled() ? 1.0 : 0.0;
            return 0.0;
        case kJointMaxLength:
            if (j->GetType() == e_distanceJoint) return static_cast<double>(static_cast<b2DistanceJoint*>(j)->GetMaxLength() * mtp);
            return 0.0;
        case kJointMaxTorque:
            if (j->GetType() == e_frictionJoint) return static_cast<double>(static_cast<b2FrictionJoint*>(j)->GetMaxTorque());
            return 0.0;
        case kJointMaxForce:
            if (j->GetType() == e_frictionJoint) return static_cast<double>(static_cast<b2FrictionJoint*>(j)->GetMaxForce());
            return 0.0;
        default:
            return 0.0;
    }
}

void PhysicsWorld::joint_set_value(std::int32_t joint_id, int field, double value) {
    const auto it = joints_.find(joint_id);
    if (it == joints_.end() || !it->second.joint) return;
    JointRecord& rec = it->second;
    b2Joint* j = rec.joint;
    const float fv = static_cast<float>(value);

    switch (field) {
        case kJointMotorSpeed:
            j->GetBodyA()->SetAwake(true);
            j->GetBodyB()->SetAwake(true);
            if (j->GetType() == e_revoluteJoint)  static_cast<b2RevoluteJoint*>(j)->SetMotorSpeed(fv);
            if (j->GetType() == e_prismaticJoint) static_cast<b2PrismaticJoint*>(j)->SetMotorSpeed(fv);
            if (j->GetType() == e_wheelJoint)     static_cast<b2WheelJoint*>(j)->SetMotorSpeed(fv);
            break;
        case kJointMaxMotorTorque:
            j->GetBodyA()->SetAwake(true);
            j->GetBodyB()->SetAwake(true);
            if (j->GetType() == e_revoluteJoint) static_cast<b2RevoluteJoint*>(j)->SetMaxMotorTorque(fv);
            if (j->GetType() == e_wheelJoint)    static_cast<b2WheelJoint*>(j)->SetMaxMotorTorque(fv);
            break;
        case kJointMaxMotorForce:
            if (j->GetType() == e_prismaticJoint) static_cast<b2PrismaticJoint*>(j)->SetMaxMotorForce(fv);
            break;
        case kJointLength1:
            if (j->GetType() == e_distanceJoint) static_cast<b2DistanceJoint*>(j)->SetLength(fv * pixel_to_meter_);
            break;
        case kJointDampingRatio:
        case kJointFrequency: {
            if (field == kJointDampingRatio) rec.damping_ratio = fv;
            else rec.freq_hz = fv;
            float st = 0.0f, damp = 0.0f;
            if (j->GetType() == e_distanceJoint) {
                b2LinearStiffness(st, damp, rec.freq_hz, rec.damping_ratio, j->GetBodyA(), j->GetBodyB());
                auto* dj = static_cast<b2DistanceJoint*>(j);
                dj->SetStiffness(st);
                dj->SetDamping(damp);
            } else if (j->GetType() == e_wheelJoint) {
                b2LinearStiffness(st, damp, rec.freq_hz, rec.damping_ratio, j->GetBodyA(), j->GetBodyB());
                auto* wj = static_cast<b2WheelJoint*>(j);
                wj->SetStiffness(st);
                wj->SetDamping(damp);
            } else if (j->GetType() == e_weldJoint) {
                b2AngularStiffness(st, damp, rec.freq_hz, rec.damping_ratio, j->GetBodyA(), j->GetBodyB());
                auto* wj = static_cast<b2WeldJoint*>(j);
                wj->SetStiffness(st);
                wj->SetDamping(damp);
            }
            break;
        }
        case kJointLowerAngleLimit:
            if (j->GetType() == e_revoluteJoint) {
                auto* rj = static_cast<b2RevoluteJoint*>(j);
                rj->SetLimits(static_cast<float>(value * kDegToRad), rj->GetUpperLimit());
            }
            break;
        case kJointUpperAngleLimit:
            if (j->GetType() == e_revoluteJoint) {
                auto* rj = static_cast<b2RevoluteJoint*>(j);
                rj->SetLimits(rj->GetLowerLimit(), static_cast<float>(value * kDegToRad));
            }
            break;
        case kJointAngleLimits:
            if (j->GetType() == e_revoluteJoint) {
                static_cast<b2RevoluteJoint*>(j)->EnableLimit(value >= 0.5);
            }
            break;
        case kJointMaxLength:
            if (j->GetType() == e_distanceJoint) {
                static_cast<b2DistanceJoint*>(j)->SetMaxLength(std::max(fv * pixel_to_meter_, 0.005f));
            }
            break;
        case kJointMaxTorque:
            if (j->GetType() == e_frictionJoint) static_cast<b2FrictionJoint*>(j)->SetMaxTorque(fv);
            break;
        case kJointMaxForce:
            if (j->GetType() == e_frictionJoint) static_cast<b2FrictionJoint*>(j)->SetMaxForce(fv);
            break;
        default:
            break;
    }
}

void PhysicsWorld::joint_delete(std::int32_t joint_id) {
    const auto it = joints_.find(joint_id);
    if (it == joints_.end()) return;
    b2Joint* j = it->second.joint;
    joints_.erase(it);
    if (world_ && j != nullptr) {
        world_->DestroyJoint(j);
    }
}

// ---------------------------------------------------------------------------
// phy_* property accessors
// ---------------------------------------------------------------------------

double PhysicsWorld::get_phy_rotation(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetAngle()) * kRadToDeg : 0.0;
}

void PhysicsWorld::set_phy_rotation(InstanceObject& inst, double deg, double target_fps) {
    BodyRecord* r = find_body(inst.instance_id);
    if (!r) return;
    r->body->SetTransform(r->body->GetPosition(), static_cast<float>(deg * kDegToRad));
    r->body->SetAwake(true);
    refresh_instance_from_body(inst, target_fps);
}

double PhysicsWorld::get_phy_position_x(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetPosition().x * meter_to_pixel()) : 0.0;
}

double PhysicsWorld::get_phy_position_y(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetPosition().y * meter_to_pixel()) : 0.0;
}

void PhysicsWorld::set_phy_position_x(InstanceObject& inst, double x_px, double target_fps) {
    BodyRecord* r = find_body(inst.instance_id);
    if (!r) return;
    const b2Vec2 pos = r->body->GetPosition();
    r->body->SetTransform(b2Vec2(static_cast<float>(x_px) * pixel_to_meter_, pos.y), r->body->GetAngle());
    r->body->SetAwake(true);
    refresh_instance_from_body(inst, target_fps);
}

void PhysicsWorld::set_phy_position_y(InstanceObject& inst, double y_px, double target_fps) {
    BodyRecord* r = find_body(inst.instance_id);
    if (!r) return;
    const b2Vec2 pos = r->body->GetPosition();
    r->body->SetTransform(b2Vec2(pos.x, static_cast<float>(y_px) * pixel_to_meter_), r->body->GetAngle());
    r->body->SetAwake(true);
    refresh_instance_from_body(inst, target_fps);
}

double PhysicsWorld::get_phy_position_xprevious(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? r->prev_x_px : 0.0;
}

double PhysicsWorld::get_phy_position_yprevious(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? r->prev_y_px : 0.0;
}

double PhysicsWorld::get_phy_angular_velocity(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetAngularVelocity()) * kRadToDeg : 0.0;
}

void PhysicsWorld::set_phy_angular_velocity(InstanceObject& inst, double deg_per_sec, double target_fps) {
    BodyRecord* r = find_body(inst.instance_id);
    if (!r) return;
    r->body->SetAngularVelocity(static_cast<float>(deg_per_sec * kDegToRad));
    r->body->SetAwake(true);
    refresh_instance_from_body(inst, target_fps);
}

double PhysicsWorld::get_phy_linear_velocity_x(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetLinearVelocity().x * meter_to_pixel()) : 0.0;
}

double PhysicsWorld::get_phy_linear_velocity_y(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetLinearVelocity().y * meter_to_pixel()) : 0.0;
}

void PhysicsWorld::set_phy_linear_velocity_x(InstanceObject& inst, double px_per_sec, double target_fps) {
    BodyRecord* r = find_body(inst.instance_id);
    if (!r) return;
    const b2Vec2 v = r->body->GetLinearVelocity();
    r->body->SetLinearVelocity(b2Vec2(static_cast<float>(px_per_sec) * pixel_to_meter_, v.y));
    r->body->SetAwake(true);
    refresh_instance_from_body(inst, target_fps);
}

void PhysicsWorld::set_phy_linear_velocity_y(InstanceObject& inst, double px_per_sec, double target_fps) {
    BodyRecord* r = find_body(inst.instance_id);
    if (!r) return;
    const b2Vec2 v = r->body->GetLinearVelocity();
    r->body->SetLinearVelocity(b2Vec2(v.x, static_cast<float>(px_per_sec) * pixel_to_meter_));
    r->body->SetAwake(true);
    refresh_instance_from_body(inst, target_fps);
}

double PhysicsWorld::get_phy_speed_x(std::int32_t id, double target_fps) const {
    const double fps = (target_fps > 0.0) ? target_fps : 60.0;
    return get_phy_linear_velocity_x(id) / fps;
}

double PhysicsWorld::get_phy_speed_y(std::int32_t id, double target_fps) const {
    const double fps = (target_fps > 0.0) ? target_fps : 60.0;
    return get_phy_linear_velocity_y(id) / fps;
}

double PhysicsWorld::get_phy_speed(std::int32_t id, double target_fps) const {
    const double sx = get_phy_speed_x(id, target_fps);
    const double sy = get_phy_speed_y(id, target_fps);
    return std::hypot(sx, sy);
}

void PhysicsWorld::set_phy_speed_x(InstanceObject& inst, double px_per_step, double target_fps) {
    const double fps = (target_fps > 0.0) ? target_fps : 60.0;
    set_phy_linear_velocity_x(inst, px_per_step * fps, fps);
}

void PhysicsWorld::set_phy_speed_y(InstanceObject& inst, double px_per_step, double target_fps) {
    const double fps = (target_fps > 0.0) ? target_fps : 60.0;
    set_phy_linear_velocity_y(inst, px_per_step * fps, fps);
}

double PhysicsWorld::get_phy_linear_damping(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetLinearDamping()) : 0.0;
}

void PhysicsWorld::set_phy_linear_damping(std::int32_t id, double val) {
    if (BodyRecord* r = find_body(id)) r->body->SetLinearDamping(static_cast<float>(val));
}

double PhysicsWorld::get_phy_angular_damping(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetAngularDamping()) : 0.0;
}

void PhysicsWorld::set_phy_angular_damping(std::int32_t id, double val) {
    if (BodyRecord* r = find_body(id)) r->body->SetAngularDamping(static_cast<float>(val));
}

bool PhysicsWorld::get_phy_bullet(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r && r->body->IsBullet();
}

void PhysicsWorld::set_phy_bullet(std::int32_t id, bool val) {
    if (BodyRecord* r = find_body(id)) r->body->SetBullet(val);
}

bool PhysicsWorld::get_phy_fixed_rotation(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r && r->body->IsFixedRotation();
}

void PhysicsWorld::set_phy_fixed_rotation(std::int32_t id, bool val) {
    if (BodyRecord* r = find_body(id)) r->body->SetFixedRotation(val);
}

bool PhysicsWorld::get_phy_active(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r && r->body->IsEnabled();
}

void PhysicsWorld::set_phy_active(std::int32_t id, bool val) {
    if (BodyRecord* r = find_body(id)) r->body->SetEnabled(val);
}

double PhysicsWorld::get_phy_mass(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetMass()) : 0.0;
}

double PhysicsWorld::get_phy_inertia(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetInertia()) : 0.0;
}

double PhysicsWorld::get_phy_com_x(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetWorldCenter().x * meter_to_pixel()) : 0.0;
}

double PhysicsWorld::get_phy_com_y(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r ? static_cast<double>(r->body->GetWorldCenter().y * meter_to_pixel()) : 0.0;
}

bool PhysicsWorld::get_phy_dynamic(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r && r->body->GetType() == b2_dynamicBody;
}

bool PhysicsWorld::get_phy_kinematic(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r && r->body->GetType() == b2_kinematicBody;
}

bool PhysicsWorld::get_phy_sleeping(std::int32_t id) const {
    const BodyRecord* r = find_body(id);
    return r && !r->body->IsAwake();
}

const PhysicsCollisionState* PhysicsWorld::get_collision_state(std::int32_t id) const noexcept {
    const auto it = active_collisions_.find(id);
    return (it != active_collisions_.end()) ? &it->second : nullptr;
}

// ---------------------------------------------------------------------------
// Debug Drawing
// ---------------------------------------------------------------------------

void PhysicsWorld::draw_instance_debug(Renderer2D& renderer, std::int32_t instance_id) const {
    const BodyRecord* rec = find_body(instance_id);
    if (!rec || !rec->body) return;
    const float mtp = meter_to_pixel();
    const b2Transform& xf = rec->body->GetTransform();
    const std::uint32_t col = rec->body->IsEnabled() ? 0x00FF00u : 0x808080u;

    for (const b2Fixture* f = rec->body->GetFixtureList(); f != nullptr; f = f->GetNext()) {
        const b2Shape* s = f->GetShape();
        if (s->GetType() == b2Shape::e_circle) {
            const auto* cs = static_cast<const b2CircleShape*>(s);
            const b2Vec2 c = b2Mul(xf, cs->m_p);
            renderer.draw_circle(c.x * mtp, c.y * mtp, cs->m_radius * mtp, true, col, col, 1.0f);
        } else if (s->GetType() == b2Shape::e_polygon) {
            const auto* ps = static_cast<const b2PolygonShape*>(s);
            for (std::int32_t i = 0; i < ps->m_count; ++i) {
                const b2Vec2 a = b2Mul(xf, ps->m_vertices[i]);
                const b2Vec2 b = b2Mul(xf, ps->m_vertices[(i + 1) % ps->m_count]);
                renderer.draw_line(a.x * mtp, a.y * mtp, b.x * mtp, b.y * mtp, 1.0f, col, col, 1.0f);
            }
        } else if (s->GetType() == b2Shape::e_edge) {
            const auto* es = static_cast<const b2EdgeShape*>(s);
            const b2Vec2 a = b2Mul(xf, es->m_vertex1);
            const b2Vec2 b = b2Mul(xf, es->m_vertex2);
            renderer.draw_line(a.x * mtp, a.y * mtp, b.x * mtp, b.y * mtp, 1.0f, col, col, 1.0f);
        } else if (s->GetType() == b2Shape::e_chain) {
            const auto* ch = static_cast<const b2ChainShape*>(s);
            for (std::int32_t i = 0; i + 1 < ch->m_count; ++i) {
                const b2Vec2 a = b2Mul(xf, ch->m_vertices[i]);
                const b2Vec2 b = b2Mul(xf, ch->m_vertices[i + 1]);
                renderer.draw_line(a.x * mtp, a.y * mtp, b.x * mtp, b.y * mtp, 1.0f, col, col, 1.0f);
            }
        }
    }
}

void PhysicsWorld::draw_world_debug(Renderer2D& renderer, std::uint32_t flags) const {
    if (!world_) return;
    const float mtp = meter_to_pixel();

    if ((flags & (kPhyDebugRenderShape | kPhyDebugRenderCoreShape | kPhyDebugRenderCom | kPhyDebugRenderAabb)) != 0u) {
        for (const auto& [id, rec] : bodies_) {
            if (!rec.body) continue;
            if ((flags & (kPhyDebugRenderShape | kPhyDebugRenderCoreShape)) != 0u) {
                draw_instance_debug(renderer, id);
            }
            if ((flags & kPhyDebugRenderCom) != 0u) {
                const b2Vec2 c = rec.body->GetWorldCenter();
                const float cx = c.x * mtp, cy = c.y * mtp;
                renderer.draw_line(cx - 4.0f, cy, cx + 4.0f, cy, 1.0f, 0x0000FFu, 0x0000FFu, 1.0f);
                renderer.draw_line(cx, cy - 4.0f, cx, cy + 4.0f, 1.0f, 0x0000FFu, 0x0000FFu, 1.0f);
            }
            if ((flags & kPhyDebugRenderAabb) != 0u) {
                for (const b2Fixture* f = rec.body->GetFixtureList(); f != nullptr; f = f->GetNext()) {
                    const b2AABB aabb = f->GetAABB(0);
                    renderer.draw_rectangle(
                        aabb.lowerBound.x * mtp, aabb.lowerBound.y * mtp,
                        aabb.upperBound.x * mtp, aabb.upperBound.y * mtp,
                        true, 0xFF00FFu, 0xFF00FFu, 0xFF00FFu, 0xFF00FFu, 1.0f);
                }
            }
        }
    }

    if ((flags & kPhyDebugRenderJoint) != 0u) {
        for (const auto& [jid, jr] : joints_) {
            if (!jr.joint) continue;
            const b2Vec2 a = jr.joint->GetAnchorA();
            const b2Vec2 b = jr.joint->GetAnchorB();
            renderer.draw_line(a.x * mtp, a.y * mtp, b.x * mtp, b.y * mtp, 1.0f, 0xFFFF00u, 0xFFFF00u, 1.0f);
        }
    }
}

// ---------------------------------------------------------------------------
// Physics Particles (LiquidFun-compatible lightweight particle pool)
// ---------------------------------------------------------------------------

void PhysicsWorld::step_particles(float dt) {
    if (particles_.empty() || !world_) return;
    const b2Vec2 g = world_->GetGravity();
    const float mtp = meter_to_pixel();
    const float gx_px = g.x * mtp * particle_gravity_scale_;
    const float gy_px = g.y * mtp * particle_gravity_scale_;
    const float damp = std::max(0.0f, 1.0f - particle_damping_ * dt);

    for (PhysicsParticle& p : particles_) {
        if (!p.alive) continue;
        p.vx = (p.vx + gx_px * dt) * damp;
        p.vy = (p.vy + gy_px * dt) * damp;
        p.x += p.vx * dt;
        p.y += p.vy * dt;
    }
}

std::int32_t PhysicsWorld::particle_create(
    std::uint32_t flags, float x, float y, float vx, float vy, std::uint32_t col, float alpha, std::uint32_t cat) {
    if (particle_max_count_ > 0 && particle_count() >= particle_max_count_) return -1;
    PhysicsParticle p{};
    p.id = next_particle_id_++;
    p.flags = flags;
    p.category = cat;
    p.x = x;
    p.y = y;
    p.vx = vx;
    p.vy = vy;
    p.color = col & 0x00FFFFFFu;
    p.alpha = alpha;
    p.alive = true;
    particles_.push_back(p);
    return p.id;
}

void PhysicsWorld::particle_delete(std::int32_t id) {
    for (PhysicsParticle& p : particles_) {
        if (p.id == id) { p.alive = false; break; }
    }
}

void PhysicsWorld::particle_delete_region_circle(float x, float y, float r) {
    const float r2 = r * r;
    for (PhysicsParticle& p : particles_) {
        if (!p.alive) continue;
        const float dx = p.x - x, dy = p.y - y;
        if (dx * dx + dy * dy <= r2) p.alive = false;
    }
}

void PhysicsWorld::particle_delete_region_box(float x, float y, float hw, float hh) {
    for (PhysicsParticle& p : particles_) {
        if (!p.alive) continue;
        if (std::fabs(p.x - x) <= hw && std::fabs(p.y - y) <= hh) p.alive = false;
    }
}

void PhysicsWorld::particle_delete_region_poly(const std::vector<Vec2f>& poly) {
    for (PhysicsParticle& p : particles_) {
        if (p.alive && point_in_polygon(p.x, p.y, poly)) p.alive = false;
    }
}

std::int32_t PhysicsWorld::particle_count() const noexcept {
    std::int32_t cnt = 0;
    for (const PhysicsParticle& p : particles_) {
        if (p.alive) ++cnt;
    }
    return cnt;
}

void PhysicsWorld::particle_set_flags(std::int32_t id, std::uint32_t flags) {
    for (PhysicsParticle& p : particles_) {
        if (p.alive && p.id == id) { p.flags = flags; break; }
    }
}

void PhysicsWorld::particle_set_category_flags(std::uint32_t cat, std::uint32_t flags) {
    for (PhysicsParticle& p : particles_) {
        if (p.alive && p.category == cat) p.flags = flags;
    }
}

void PhysicsWorld::particle_set_group_flags(std::int32_t grp_id, std::uint32_t flags) {
    if (auto it = particle_groups_.find(grp_id); it != particle_groups_.end()) {
        it->second.group_flags = flags;
    }
}

std::uint32_t PhysicsWorld::particle_get_group_flags(std::int32_t grp_id) const noexcept {
    const auto it = particle_groups_.find(grp_id);
    return (it != particle_groups_.end() && it->second.alive) ? it->second.group_flags : 0u;
}

void PhysicsWorld::particle_group_begin(
    std::uint32_t flags, std::uint32_t gflags, float x, float y, float angle,
    float vx, float vy, float /*ang_vel*/, std::uint32_t col, float alpha, float /*strength*/, std::uint32_t cat) {
    pending_group_ = {};
    pending_group_.active = true;
    pending_group_.flags = flags;
    pending_group_.group_flags = gflags;
    pending_group_.x = x;
    pending_group_.y = y;
    pending_group_.angle = angle;
    pending_group_.vx = vx;
    pending_group_.vy = vy;
    pending_group_.color = col & 0x00FFFFFFu;
    pending_group_.alpha = alpha;
    pending_group_.category = cat;
}

void PhysicsWorld::particle_group_circle(float r) {
    pending_group_.shape = 1;
    pending_group_.radius = r;
}

void PhysicsWorld::particle_group_box(float hw, float hh) {
    pending_group_.shape = 2;
    pending_group_.hw = hw;
    pending_group_.hh = hh;
}

void PhysicsWorld::particle_group_polygon() {
    pending_group_.shape = 3;
    pending_group_.poly.clear();
}

void PhysicsWorld::particle_group_add_point(float x, float y) {
    pending_group_.poly.push_back(Vec2f{x, y});
}

std::int32_t PhysicsWorld::particle_group_end() {
    if (!pending_group_.active) return -1;
    const std::int32_t gid = next_particle_group_id_++;
    PhysicsParticleGroup grp{};
    grp.id = gid;
    grp.flags = pending_group_.flags;
    grp.group_flags = pending_group_.group_flags;
    grp.category = pending_group_.category;
    grp.color = pending_group_.color;
    grp.alpha = pending_group_.alpha;
    grp.alive = true;
    particle_groups_[gid] = grp;

    const float step = std::max(particle_radius_ * 2.0f, 2.0f);
    auto emit_at = [&](float px, float py) {
        const std::int32_t pid = particle_create(
            pending_group_.flags, px, py, pending_group_.vx, pending_group_.vy,
            pending_group_.color, pending_group_.alpha, pending_group_.category);
        if (pid >= 0 && !particles_.empty()) {
            particles_.back().group_id = gid;
        }
    };

    if (pending_group_.shape == 1) {
        const float r = std::max(pending_group_.radius, step * 0.5f);
        for (float dy = -r; dy <= r; dy += step) {
            for (float dx = -r; dx <= r; dx += step) {
                if (dx * dx + dy * dy <= r * r) emit_at(pending_group_.x + dx, pending_group_.y + dy);
            }
        }
    } else if (pending_group_.shape == 2) {
        for (float dy = -pending_group_.hh; dy <= pending_group_.hh; dy += step) {
            for (float dx = -pending_group_.hw; dx <= pending_group_.hw; dx += step) {
                emit_at(pending_group_.x + dx, pending_group_.y + dy);
            }
        }
    } else if (pending_group_.shape == 3 && pending_group_.poly.size() >= 3u) {
        float min_x = pending_group_.poly[0].x, max_x = min_x;
        float min_y = pending_group_.poly[0].y, max_y = min_y;
        for (const Vec2f& v : pending_group_.poly) {
            min_x = std::min(min_x, v.x); max_x = std::max(max_x, v.x);
            min_y = std::min(min_y, v.y); max_y = std::max(max_y, v.y);
        }
        for (float y = min_y; y <= max_y; y += step) {
            for (float x = min_x; x <= max_x; x += step) {
                if (point_in_polygon(x, y, pending_group_.poly)) emit_at(pending_group_.x + x, pending_group_.y + y);
            }
        }
    }

    pending_group_.active = false;
    return gid;
}

void PhysicsWorld::particle_group_delete(std::int32_t grp_id) {
    if (auto it = particle_groups_.find(grp_id); it != particle_groups_.end()) {
        it->second.alive = false;
    }
    for (PhysicsParticle& p : particles_) {
        if (p.group_id == grp_id) p.alive = false;
    }
}

void PhysicsWorld::particle_group_join(std::int32_t grp_a, std::int32_t grp_b) {
    for (PhysicsParticle& p : particles_) {
        if (p.alive && p.group_id == grp_b) p.group_id = grp_a;
    }
}

std::int32_t PhysicsWorld::particle_group_count(std::int32_t grp_id) const noexcept {
    std::int32_t cnt = 0;
    for (const PhysicsParticle& p : particles_) {
        if (p.alive && p.group_id == grp_id) ++cnt;
    }
    return cnt;
}

void PhysicsWorld::particle_group_stats(
    std::int32_t grp_id, float& out_x, float& out_y, float& out_vx, float& out_vy, float& out_mass) const noexcept {
    out_x = out_y = out_vx = out_vy = out_mass = 0.0f;
    int cnt = 0;
    for (const PhysicsParticle& p : particles_) {
        if (!p.alive || p.group_id != grp_id) continue;
        out_x += p.x; out_y += p.y;
        out_vx += p.vx; out_vy += p.vy;
        ++cnt;
    }
    if (cnt > 0) {
        const float inv = 1.0f / static_cast<float>(cnt);
        out_x *= inv; out_y *= inv;
        out_vx *= inv; out_vy *= inv;
        out_mass = static_cast<float>(cnt) * particle_density_;
    }
}

void PhysicsWorld::particle_draw(
    Renderer2D& renderer, std::uint32_t flags, std::uint32_t category,
    std::int32_t sprite_id, std::int32_t subimg, float xscale, float yscale,
    float rot, std::uint32_t col, float alpha, bool use_ext) const {
    for (const PhysicsParticle& p : particles_) {
        if (!p.alive) continue;
        if (flags != 0u && (p.flags & flags) == 0u) continue;
        if (category != 0u && p.category != category) continue;
        const std::uint32_t draw_col = use_ext ? col : p.color;
        const float draw_alpha = use_ext ? alpha : p.alpha;
        if (sprite_id >= 0) {
            renderer.draw_sprite(sprite_id, subimg, p.x, p.y, xscale, yscale, rot, draw_col, draw_alpha);
        } else {
            renderer.draw_circle(p.x, p.y, particle_radius_, false, draw_col, draw_col, draw_alpha);
        }
    }
}

} // namespace gms
