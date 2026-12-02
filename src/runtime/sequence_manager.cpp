#include "runtime/sequence_manager.h"

#include "audio/audio_engine.h"
#include "gfx/renderer_2d.h"
#include "runtime/game_runtime.h"
#include "vm/vm.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace gms {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline double read_field_real(const YYObjectBase* obj, std::string_view name, double fallback = 0.0) {
    if (!obj) return fallback;
    if (const RValue* v = obj->find_own_var(name)) return v->as_real();
    return fallback;
}

inline std::int32_t read_field_i32(const YYObjectBase* obj, std::string_view name, std::int32_t fallback = 0) {
    if (!obj) return fallback;
    if (const RValue* v = obj->find_own_var(name)) return v->as_int32();
    return fallback;
}

inline bool read_field_bool(const YYObjectBase* obj, std::string_view name, bool fallback = false) {
    if (!obj) return fallback;
    if (const RValue* v = obj->find_own_var(name)) return v->as_bool();
    return fallback;
}

inline std::string read_field_str(const YYObjectBase* obj, std::string_view name) {
    if (!obj) return {};
    if (const RValue* v = obj->find_own_var(name)) return v->to_gml_string();
    return {};
}

inline const RefArray* read_field_array(const YYObjectBase* obj, std::string_view name) {
    if (!obj) return nullptr;
    const RValue* v = obj->find_own_var(name);
    return (v && v->is_array()) ? v->v.arr : nullptr;
}

std::int32_t model_name_to_track_type(std::string_view m) {
    if (m == "GMGraphicTrack") return kSeqTrackGraphic;
    if (m == "GMAudioTrack") return kSeqTrackAudio;
    if (m == "GMRealTrack") return kSeqTrackReal;
    if (m == "GMColourTrack" || m == "GMColorTrack") return kSeqTrackColor;
    if (m == "GMBoolTrack") return kSeqTrackBool;
    if (m == "GMStringTrack") return kSeqTrackString;
    if (m == "GMSequenceTrack") return kSeqTrackSequence;
    if (m == "GMClipMaskTrack" || m == "GMClippingMaskTrack") return kSeqTrackClipMask;
    if (m == "GMClipMask_Mask" || m == "GMClippingMask_Mask") return kSeqTrackClipMaskMask;
    if (m == "GMClipMask_Subject" || m == "GMClippingMask_Subject") return kSeqTrackClipMaskSubj;
    if (m == "GMGroupTrack") return kSeqTrackGroup;
    if (m == "GMSpriteFramesTrack") return kSeqTrackSpriteFrames;
    if (m == "GMInstanceTrack") return kSeqTrackInstance;
    if (m == "GMAudioEffectTrack") return kSeqTrackAudioEffect;
    if (m == "GMTextTrack") return kSeqTrackText;
    if (m == "GMParticleTrack") return kSeqTrackParticle;
    return 0;
}

// Centripetal Catmull-Rom interpolation between p1 and p2 (matching yyAnimCurve.js)
double eval_catmull_rom(
    double x0, double y0, double x1, double y1,
    double x2, double y2, double x3, double y3,
    double target_x, int iterations) {
    const int steps = std::clamp(iterations, 4, 256);
    auto knot = [](double ax, double ay, double bx, double by) -> double {
        const double d = std::hypot(bx - ax, by - ay);
        return std::max(std::sqrt(d), 1e-5);
    };
    const double t0 = 0.0;
    const double t1 = t0 + knot(x0, y0, x1, y1);
    const double t2 = t1 + knot(x1, y1, x2, y2);
    const double t3 = t2 + knot(x2, y2, x3, y3);

    auto sample = [&](double t, double& ox, double& oy) {
        const auto lerp_pt = [](double a, double b, double ta, double tb, double tt) {
            const double d = tb - ta;
            return (std::fabs(d) > 1e-9) ? ((tb - tt) / d * a + (tt - ta) / d * b) : a;
        };
        const double a1x = lerp_pt(x0, x1, t0, t1, t), a1y = lerp_pt(y0, y1, t0, t1, t);
        const double a2x = lerp_pt(x1, x2, t1, t2, t), a2y = lerp_pt(y1, y2, t1, t2, t);
        const double a3x = lerp_pt(x2, x3, t2, t3, t), a3y = lerp_pt(y2, y3, t2, t3, t);
        const double b1x = lerp_pt(a1x, a2x, t0, t2, t), b1y = lerp_pt(a1y, a2y, t0, t2, t);
        const double b2x = lerp_pt(a2x, a3x, t1, t3, t), b2y = lerp_pt(a2y, a3y, t1, t3, t);
        ox = lerp_pt(b1x, b2x, t1, t2, t);
        oy = lerp_pt(b1y, b2y, t1, t2, t);
    };

    double prev_x = x1, prev_y = y1;
    for (int i = 1; i <= steps; ++i) {
        const double u = static_cast<double>(i) / static_cast<double>(steps);
        const double t = t1 + (t2 - t1) * u;
        double cx = 0.0, cy = 0.0;
        sample(t, cx, cy);
        if (cx >= target_x || i == steps) {
            const double dx = cx - prev_x;
            const double frac = (std::fabs(dx) > 1e-9) ? std::clamp((target_x - prev_x) / dx, 0.0, 1.0) : 0.0;
            return prev_y + (cy - prev_y) * frac;
        }
        prev_x = cx;
        prev_y = cy;
    }
    return y2;
}

double eval_cubic_bezier(
    double x0, double y0, double cx0, double cy0,
    double cx1, double cy1, double x1, double y1,
    double target_x, int iterations) {
    const int steps = std::clamp(iterations, 4, 256);
    double prev_x = x0, prev_y = y0;
    for (int i = 1; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const double mt = 1.0 - t;
        const double b0 = mt * mt * mt;
        const double b1 = 3.0 * mt * mt * t;
        const double b2 = 3.0 * mt * t * t;
        const double b3 = t * t * t;
        const double cx = b0 * x0 + b1 * cx0 + b2 * cx1 + b3 * x1;
        const double cy = b0 * y0 + b1 * cy0 + b2 * cy1 + b3 * y1;
        if (cx >= target_x || i == steps) {
            const double dx = cx - prev_x;
            const double frac = (std::fabs(dx) > 1e-9) ? std::clamp((target_x - prev_x) / dx, 0.0, 1.0) : 0.0;
            return prev_y + (cy - prev_y) * frac;
        }
        prev_x = cx;
        prev_y = cy;
    }
    return y1;
}

// Evaluate a GMRealTrack at headpos for a given channel index (0=x/scale_x/angle, 1=y/scale_y)
bool eval_real_track(const StructObject* tr, double headpos, std::int32_t channel, double& out_val) {
    const RefArray* kfs = read_field_array(tr, "keyframes");
    if (!kfs || kfs->length() == 0u) return false;

    const bool interp = read_field_i32(tr, "interpolation", 1) != 0;
    struct Sample { double frame; double val; const StructObject* curve; };
    std::vector<Sample> samples;
    samples.reserve(kfs->length());

    for (std::size_t i = 0; i < kfs->length(); ++i) {
        const RValue& kfv = kfs->get(i);
        if (!kfv.is_object()) continue;
        const auto* kf = static_cast<const StructObject*>(kfv.v.obj);
        if (read_field_bool(kf, "disabled", false)) continue;
        const double frame = read_field_real(kf, "frame", 0.0);
        const RefArray* chs = read_field_array(kf, "channels");
        if (!chs) continue;
        for (std::size_t c = 0; c < chs->length(); ++c) {
            const RValue& cv = chs->get(c);
            if (!cv.is_object()) continue;
            const auto* ch = static_cast<const StructObject*>(cv.v.obj);
            if (read_field_i32(ch, "channel", 0) == channel) {
                const StructObject* curve = nullptr;
                if (const RValue* crv = ch->find_own_var("curve"); crv && crv->is_object()) {
                    curve = static_cast<const StructObject*>(crv->v.obj);
                }
                samples.push_back(Sample{frame, read_field_real(ch, "value", 0.0), curve});
                break;
            }
        }
    }
    if (samples.empty()) return false;
    std::sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) { return a.frame < b.frame; });

    if (headpos <= samples.front().frame) {
        out_val = samples.front().val;
        return true;
    }
    if (headpos >= samples.back().frame) {
        out_val = samples.back().val;
        return true;
    }

    for (std::size_t i = 0; i + 1u < samples.size(); ++i) {
        if (headpos >= samples[i].frame && headpos <= samples[i + 1u].frame) {
            if (!interp) {
                out_val = samples[i].val;
                return true;
            }
            const double span = samples[i + 1u].frame - samples[i].frame;
            const double t = (span > 1e-9) ? ((headpos - samples[i].frame) / span) : 0.0;
            if (samples[i].curve) {
                const RefArray* curve_chs = read_field_array(samples[i].curve, "channels");
                if (curve_chs && curve_chs->length() > 0u && curve_chs->get(0).is_object()) {
                    const double eval = SequenceManager::animcurve_channel_evaluate(
                        static_cast<const StructObject*>(curve_chs->get(0).v.obj), t);
                    out_val = samples[i].val + (samples[i + 1u].val - samples[i].val) * eval;
                    return true;
                }
            }
            out_val = samples[i].val + (samples[i + 1u].val - samples[i].val) * t;
            return true;
        }
    }
    out_val = samples.back().val;
    return true;
}

void collect_track_objects(const RefArray* tracks, std::unordered_set<std::int32_t>& out_ids) {
    if (!tracks) return;
    for (std::size_t i = 0; i < tracks->length(); ++i) {
        const RValue& tv = tracks->get(i);
        if (!tv.is_object()) continue;
        const auto* tr = static_cast<const StructObject*>(tv.v.obj);
        if (read_field_i32(tr, "type", 0) == kSeqTrackInstance) {
            if (const RefArray* kfs = read_field_array(tr, "keyframes")) {
                for (std::size_t k = 0; k < kfs->length(); ++k) {
                    const RValue& kfv = kfs->get(k);
                    if (!kfv.is_object()) continue;
                    const RefArray* chs = read_field_array(kfv.v.obj, "channels");
                    if (!chs) continue;
                    for (std::size_t c = 0; c < chs->length(); ++c) {
                        if (chs->get(c).is_object()) {
                            const std::int32_t oid = read_field_i32(chs->get(c).v.obj, "objectIndex", -1);
                            if (oid >= 0) out_ids.insert(oid);
                        }
                    }
                }
            }
        }
        collect_track_objects(read_field_array(tr, "tracks"), out_ids);
    }
}

} // namespace

void SequenceManager::init(const GameData& data, Vm& vm) {
    clear_all();
    data_ = &data;
    next_curve_id_ = static_cast<std::int32_t>(std::max<std::size_t>(10000u, data.anim_curves.size() + 1u));
    next_sequence_id_ = static_cast<std::int32_t>(std::max<std::size_t>(10000u, data.sequences.size() + 1u));

    for (std::size_t i = 0; i < data.anim_curves.size(); ++i) {
        const std::int32_t cid = static_cast<std::int32_t>(i);
        curves_[cid] = retain_struct(build_curve_struct(vm, data.anim_curves[i], cid, true));
        curve_from_wad_[cid] = true;
    }
    for (std::size_t i = 0; i < data.sequences.size(); ++i) {
        const std::int32_t sid = static_cast<std::int32_t>(i);
        sequences_[sid] = retain_struct(build_sequence_struct(vm, data.sequences[i], sid, true));
        sequence_from_wad_[sid] = true;
    }
}

void SequenceManager::clear_all() {
    clear_room_instances();
    audio_ = nullptr;
    curves_.clear();
    curve_from_wad_.clear();
    sequences_.clear();
    sequence_from_wad_.clear();
    next_instance_id_ = 1;
    data_ = nullptr;
}

void SequenceManager::clear_room_instances() {
    while (!instances_.empty()) destroy_instance(instances_.begin()->first);
    frame_events_.clear();
}

void SequenceManager::gather_gc_roots(GcHeap::GcRoots& roots) const {
    for (const auto& event : frame_events_) roots.values.push_back(&event.value);
    for (const auto& [id, st] : curves_) {
        if (st) roots.objects.push_back(st.get());
    }
    for (const auto& [id, st] : sequences_) {
        if (st) roots.objects.push_back(st.get());
    }
    for (const auto& [id, inst] : instances_) {
        if (inst.alive) {
            if (inst.sequence_struct) roots.objects.push_back(inst.sequence_struct.get());
            if (inst.instance_struct) roots.objects.push_back(inst.instance_struct.get());
        }
    }
}

StructObject* SequenceManager::build_curve_struct(Vm& vm, const AnimCurveAsset& asset, std::int32_t curve_id, bool from_wad) {
    StructObject* st = vm.heap().alloc_struct();
    st->set_var("name", RValue::make_string(asset.name));
    st->set_var("__gms_acrv_id", RValue::make_real(static_cast<double>(curve_id)));
    st->set_var("__gms_from_wad", RValue::make_bool(from_wad));

    RefArray* chs = vm.heap().alloc_array(asset.channels.size());
    for (std::size_t ci = 0; ci < asset.channels.size(); ++ci) {
        const AnimCurveChannelAsset& ch_a = asset.channels[ci];
        StructObject* ch_st = vm.heap().alloc_struct();
        ch_st->set_var("name", RValue::make_string(ch_a.name));
        ch_st->set_var("type", RValue::make_real(static_cast<double>(ch_a.curve_type)));
        ch_st->set_var("iterations", RValue::make_real(static_cast<double>(ch_a.iterations)));

        RefArray* pts = vm.heap().alloc_array(ch_a.points.size());
        for (std::size_t pi = 0; pi < ch_a.points.size(); ++pi) {
            const AnimCurvePointAsset& p = ch_a.points[pi];
            StructObject* pt_st = vm.heap().alloc_struct();
            pt_st->set_var("posx", RValue::make_real(p.x));
            pt_st->set_var("value", RValue::make_real(p.value));
            pt_st->set_var("th0", RValue::make_real(p.tx0));
            pt_st->set_var("tv0", RValue::make_real(p.ty0));
            pt_st->set_var("th1", RValue::make_real(p.tx1));
            pt_st->set_var("tv1", RValue::make_real(p.ty1));
            pts->set(pi, RValue::make_object(pt_st));
        }
        ch_st->set_var("points", RValue::make_array(pts));
        chs->set(ci, RValue::make_object(ch_st));
    }
    st->set_var("channels", RValue::make_array(chs));
    return st;
}

StructObject* SequenceManager::animcurve_get(Vm& vm, const RValue& id_or_struct) {
    if (id_or_struct.is_object()) {
        return static_cast<StructObject*>(id_or_struct.v.obj);
    }
    const std::int32_t id = id_or_struct.as_int32();
    const auto it = curves_.find(id);
    if (it != curves_.end()) return it->second.get();
    if (data_ && id >= 0 && static_cast<std::size_t>(id) < data_->anim_curves.size()) {
        StructObject* st = build_curve_struct(vm, data_->anim_curves[static_cast<std::size_t>(id)], id, true);
        curves_[id] = retain_struct(st);
        curve_from_wad_[id] = true;
        return st;
    }
    return nullptr;
}

StructObject* SequenceManager::animcurve_create(Vm& vm) {
    const std::int32_t id = next_curve_id_++;
    AnimCurveAsset empty{};
    StructObject* st = build_curve_struct(vm, empty, id, false);
    curves_[id] = retain_struct(st);
    curve_from_wad_[id] = false;
    return st;
}

bool SequenceManager::animcurve_destroy(const RValue& id_or_struct) {
    std::int32_t id = -1;
    if (id_or_struct.is_object()) {
        id = read_field_i32(id_or_struct.v.obj, "__gms_acrv_id", -1);
    } else {
        id = id_or_struct.as_int32();
    }
    const auto it = curves_.find(id);
    if (it == curves_.end()) return false;
    if (curve_from_wad_[id]) return false;
    curves_.erase(it);
    curve_from_wad_.erase(id);
    return true;
}

bool SequenceManager::animcurve_exists(const RValue& id_or_struct) const {
    if (id_or_struct.is_undefined() || id_or_struct.is_nullish()) return false;
    if (id_or_struct.is_object()) {
        const std::int32_t id = read_field_i32(id_or_struct.v.obj, "__gms_acrv_id", -1);
        return curves_.find(id) != curves_.end();
    }
    return curves_.find(id_or_struct.as_int32()) != curves_.end();
}

std::int32_t SequenceManager::animcurve_get_channel_index(Vm& vm, const RValue& curve, std::string_view name) {
    const StructObject* st = animcurve_get(vm, curve);
    const RefArray* chs = read_field_array(st, "channels");
    if (!chs) return -1;
    for (std::size_t i = 0; i < chs->length(); ++i) {
        if (chs->get(i).is_object() && read_field_str(chs->get(i).v.obj, "name") == name) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

RValue SequenceManager::animcurve_get_channel(Vm& vm, const RValue& curve, const RValue& idx_or_name) {
    const StructObject* st = animcurve_get(vm, curve);
    const RefArray* chs = read_field_array(st, "channels");
    if (!chs) return RValue::make_real(-1.0);
    if (idx_or_name.is_string()) {
        const std::string want = idx_or_name.to_gml_string();
        for (std::size_t i = 0; i < chs->length(); ++i) {
            if (chs->get(i).is_object() && read_field_str(chs->get(i).v.obj, "name") == want) {
                return chs->get(i);
            }
        }
        return RValue::make_real(-1.0);
    }
    const std::int32_t idx = idx_or_name.as_int32();
    if (idx >= 0 && static_cast<std::size_t>(idx) < chs->length()) {
        return chs->get(static_cast<std::size_t>(idx));
    }
    return RValue::make_real(-1.0);
}

double SequenceManager::animcurve_channel_evaluate(const StructObject* channel, double x) {
    if (!channel) return 0.0;
    const RefArray* pts = read_field_array(channel, "points");
    if (!pts || pts->length() == 0u) return 0.0;

    struct Pt { double x, y, th0, tv0, th1, tv1; };
    std::vector<Pt> list;
    list.reserve(pts->length());
    for (std::size_t i = 0; i < pts->length(); ++i) {
        if (!pts->get(i).is_object()) continue;
        const YYObjectBase* p = pts->get(i).v.obj;
        list.push_back(Pt{
            read_field_real(p, "posx", 0.0),
            read_field_real(p, "value", 0.0),
            read_field_real(p, "th0", 0.0),
            read_field_real(p, "tv0", 0.0),
            read_field_real(p, "th1", 0.0),
            read_field_real(p, "tv1", 0.0),
        });
    }
    if (list.empty()) return 0.0;
    if (list.size() == 1u || x <= list.front().x) return list.front().y;
    if (x >= list.back().x) return list.back().y;

    const std::int32_t ctype = read_field_i32(channel, "type", 0);
    const std::int32_t iters = read_field_i32(channel, "iterations", 16);

    for (std::size_t i = 0; i + 1u < list.size(); ++i) {
        if (x >= list[i].x && x <= list[i + 1u].x) {
            if (ctype == 1) { // Catmull-Rom
                const Pt& p1 = list[i];
                const Pt& p2 = list[i + 1u];
                const Pt p0 = (i > 0u) ? list[i - 1u] : Pt{p1.x - (p2.x - p1.x), p1.y - (p2.y - p1.y), 0,0,0,0};
                const Pt p3 = (i + 2u < list.size()) ? list[i + 2u] : Pt{p2.x + (p2.x - p1.x), p2.y + (p2.y - p1.y), 0,0,0,0};
                return eval_catmull_rom(p0.x, p0.y, p1.x, p1.y, p2.x, p2.y, p3.x, p3.y, x, iters);
            }
            if (ctype == 2) { // Bezier
                const Pt& p0 = list[i];
                const Pt& p1 = list[i + 1u];
                return eval_cubic_bezier(
                    p0.x, p0.y, p0.x + p0.th1, p0.y + p0.tv1,
                    p1.x + p1.th0, p1.y + p1.tv0, p1.x, p1.y, x, iters);
            }
            // Linear
            const double dx = list[i + 1u].x - list[i].x;
            const double t = (std::fabs(dx) > 1e-9) ? ((x - list[i].x) / dx) : 0.0;
            return list[i].y + (list[i + 1u].y - list[i].y) * t;
        }
    }
    return list.back().y;
}

StructObject* SequenceManager::animcurve_channel_new(Vm& vm) {
    StructObject* ch = vm.heap().alloc_struct();
    ch->set_var("name", RValue::make_string(""));
    ch->set_var("type", RValue::make_real(0.0));
    ch->set_var("iterations", RValue::make_real(16.0));
    ch->set_var("points", RValue::make_array(vm.heap().alloc_array(0)));
    return ch;
}

StructObject* SequenceManager::animcurve_point_new(Vm& vm) {
    StructObject* pt = vm.heap().alloc_struct();
    pt->set_var("posx", RValue::make_real(0.0));
    pt->set_var("value", RValue::make_real(0.0));
    return pt;
}

// ---------------------------------------------------------------------------
// Sequences (SEQN)
// ---------------------------------------------------------------------------

RefArray* SequenceManager::build_keyframes_array(Vm& vm, const std::vector<SequenceKeyframeAsset>& kfs, std::int32_t track_type) {
    RefArray* arr = vm.heap().alloc_array(kfs.size());
    for (std::size_t i = 0; i < kfs.size(); ++i) {
        const SequenceKeyframeAsset& kf = kfs[i];
        StructObject* kst = sequence_keyframe_new(vm, track_type);
        kst->set_var("frame", RValue::make_real(kf.key));
        kst->set_var("length", RValue::make_real(kf.length));
        kst->set_var("stretch", RValue::make_bool(kf.stretch));
        kst->set_var("disabled", RValue::make_bool(kf.disabled));

        RefArray* chs = vm.heap().alloc_array(kf.channels.size());
        for (std::size_t c = 0; c < kf.channels.size(); ++c) {
            const SequenceKeyframeChannelAsset& ch = kf.channels[c];
            StructObject* cst = sequence_keyframedata_new(vm, track_type);
            cst->set_var("channel", RValue::make_real(static_cast<double>(ch.channel)));
            switch (track_type) {
                case kSeqTrackGraphic:
                    cst->set_var("spriteIndex", RValue::make_real(static_cast<double>(ch.int_value)));
                    break;
                case kSeqTrackInstance:
                    cst->set_var("objectIndex", RValue::make_real(static_cast<double>(ch.int_value)));
                    break;
                case kSeqTrackSequence:
                    cst->set_var("sequence", RValue::make_real(static_cast<double>(ch.int_value)));
                    break;
                case kSeqTrackAudio:
                    cst->set_var("soundIndex", RValue::make_real(static_cast<double>(ch.int_value)));
                    cst->set_var("playbackMode", RValue::make_real(static_cast<double>(ch.extra_int0)));
                    break;
                case kSeqTrackSpriteFrames:
                    cst->set_var("imageIndex", RValue::make_real(static_cast<double>(ch.int_value)));
                    break;
                case kSeqTrackReal:
                    cst->set_var("value", RValue::make_real(ch.real_value));
                    if (ch.embedded_curve.has_value()) {
                        cst->set_var("curve", RValue::make_object(build_curve_struct(vm, *ch.embedded_curve, -1, true)));
                    } else if (ch.anim_curve_id >= 0) {
                        if (StructObject* ac = animcurve_get(vm, RValue::make_real(static_cast<double>(ch.anim_curve_id)))) {
                            cst->set_var("curve", RValue::make_object(ac));
                        }
                    }
                    break;
                case kSeqTrackColor:
                    cst->set_var("colour", RValue::make_real(static_cast<double>(ch.color_value)));
                    cst->set_var("color", RValue::make_real(static_cast<double>(ch.color_value)));
                    break;
                case kSeqTrackBool:
                    cst->set_var("value", RValue::make_bool(ch.bool_value));
                    break;
                case kSeqTrackString:
                    cst->set_var("value", RValue::make_string(ch.str_value));
                    break;
                case kSeqTrackText:
                    cst->set_var("text", RValue::make_string(ch.str_value));
                    cst->set_var("wrap", RValue::make_bool(ch.bool_value));
                    cst->set_var("alignment", RValue::make_real(static_cast<double>(ch.extra_int0)));
                    cst->set_var("fontIndex", RValue::make_real(static_cast<double>(ch.int_value)));
                    break;
                case kSeqTrackMessage:
                case kSeqTrackMoment: {
                    RefArray* evs = vm.heap().alloc_array(ch.events.size());
                    for (std::size_t e = 0; e < ch.events.size(); ++e) {
                        evs->set(e, RValue::make_string(ch.events[e]));
                    }
                    cst->set_var("events", RValue::make_array(evs));
                    break;
                }
                default:
                    cst->set_var("value", RValue::make_real(ch.real_value));
                    break;
            }
            chs->set(c, RValue::make_object(cst));
        }
        kst->set_var("channels", RValue::make_array(chs));
        arr->set(i, RValue::make_object(kst));
    }
    return arr;
}

StructObject* SequenceManager::build_track_struct(Vm& vm, const SequenceTrackAsset& tr) {
    const std::int32_t ttype = model_name_to_track_type(tr.model_name);
    StructObject* st = sequence_track_new(vm, ttype);
    st->set_var("name", RValue::make_string(tr.name));
    st->set_var("visible", RValue::make_bool(tr.visible));
    st->set_var("interpolation", RValue::make_real(static_cast<double>(tr.interpolation)));
    st->set_var("traits", RValue::make_real(static_cast<double>(tr.traits)));
    st->set_var("isCreationTrack", RValue::make_bool(tr.is_creation_track));
    st->set_var("keyframes", RValue::make_array(build_keyframes_array(vm, tr.keyframes, ttype)));

    RefArray* subs = vm.heap().alloc_array(tr.sub_tracks.size());
    for (std::size_t i = 0; i < tr.sub_tracks.size(); ++i) {
        subs->set(i, RValue::make_object(build_track_struct(vm, tr.sub_tracks[i])));
    }
    st->set_var("tracks", RValue::make_array(subs));
    return st;
}

StructObject* SequenceManager::build_sequence_struct(Vm& vm, const SequenceAsset& asset, std::int32_t seq_id, bool from_wad) {
    StructObject* st = vm.heap().alloc_struct();
    st->set_var("name", RValue::make_string(asset.name));
    st->set_var("__gms_seq_id", RValue::make_real(static_cast<double>(seq_id)));
    st->set_var("__gms_from_wad", RValue::make_bool(from_wad));
    st->set_var("loopmode", RValue::make_real(static_cast<double>(asset.playback)));
    st->set_var("playbackSpeed", RValue::make_real(asset.playback_speed));
    st->set_var("playbackSpeedType", RValue::make_real(static_cast<double>(asset.playback_speed_type)));
    st->set_var("length", RValue::make_real(asset.length));
    st->set_var("xorigin", RValue::make_real(static_cast<double>(asset.origin_x)));
    st->set_var("yorigin", RValue::make_real(static_cast<double>(asset.origin_y)));
    st->set_var("volume", RValue::make_real(asset.volume));
    st->set_var("messageEventKeyframes", RValue::make_array(build_keyframes_array(vm, asset.broadcast_messages, kSeqTrackMessage)));
    st->set_var("momentKeyframes", RValue::make_array(build_keyframes_array(vm, asset.moments, kSeqTrackMoment)));

    RefArray* tracks = vm.heap().alloc_array(asset.tracks.size());
    for (std::size_t i = 0; i < asset.tracks.size(); ++i) {
        tracks->set(i, RValue::make_object(build_track_struct(vm, asset.tracks[i])));
    }
    st->set_var("tracks", RValue::make_array(tracks));
    return st;
}

StructObject* SequenceManager::sequence_get(Vm& vm, const RValue& id_or_struct) {
    if (id_or_struct.is_object()) {
        return static_cast<StructObject*>(id_or_struct.v.obj);
    }
    const std::int32_t id = id_or_struct.as_int32();
    const auto it = sequences_.find(id);
    if (it != sequences_.end()) return it->second.get();
    if (data_ && id >= 0 && static_cast<std::size_t>(id) < data_->sequences.size()) {
        StructObject* st = build_sequence_struct(vm, data_->sequences[static_cast<std::size_t>(id)], id, true);
        sequences_[id] = retain_struct(st);
        sequence_from_wad_[id] = true;
        return st;
    }
    return nullptr;
}

StructObject* SequenceManager::sequence_create(Vm& vm) {
    const std::int32_t id = next_sequence_id_++;
    SequenceAsset empty{};
    StructObject* st = build_sequence_struct(vm, empty, id, false);
    sequences_[id] = retain_struct(st);
    sequence_from_wad_[id] = false;
    return st;
}

bool SequenceManager::sequence_destroy(const RValue& id_or_struct) {
    std::int32_t id = -1;
    if (id_or_struct.is_object()) {
        id = read_field_i32(id_or_struct.v.obj, "__gms_seq_id", -1);
    } else {
        id = id_or_struct.as_int32();
    }
    const auto it = sequences_.find(id);
    if (it == sequences_.end()) return false;
    if (sequence_from_wad_[id]) return false;
    sequences_.erase(it);
    sequence_from_wad_.erase(id);
    return true;
}

bool SequenceManager::sequence_exists(const RValue& id_or_struct) const {
    if (id_or_struct.is_undefined() || id_or_struct.is_nullish()) return false;
    if (id_or_struct.is_object()) {
        const std::int32_t id = read_field_i32(id_or_struct.v.obj, "__gms_seq_id", -1);
        return sequences_.find(id) != sequences_.end();
    }
    return sequences_.find(id_or_struct.as_int32()) != sequences_.end();
}

RValue SequenceManager::sequence_get_objects(Vm& vm, const RValue& id_or_struct) {
    const StructObject* st = sequence_get(vm, id_or_struct);
    if (!st) return RValue::make_real(-1.0);
    std::unordered_set<std::int32_t> obj_ids;
    collect_track_objects(read_field_array(st, "tracks"), obj_ids);
    RefArray* arr = vm.heap().alloc_array(obj_ids.size());
    std::size_t idx = 0;
    for (std::int32_t oid : obj_ids) {
        arr->set(idx++, RValue::make_ref(AssetRefType::Object, oid));
    }
    return RValue::make_array(arr);
}

StructObject* SequenceManager::sequence_track_new(Vm& vm, std::int32_t track_type) {
    StructObject* tr = vm.heap().alloc_struct();
    tr->set_var("type", RValue::make_real(static_cast<double>(track_type)));
    tr->set_var("name", RValue::make_string(""));
    tr->set_var("visible", RValue::make_bool(true));
    tr->set_var("interpolation", RValue::make_real(1.0));
    tr->set_var("tracks", RValue::make_array(vm.heap().alloc_array(0)));
    tr->set_var("keyframes", RValue::make_array(vm.heap().alloc_array(0)));
    return tr;
}

StructObject* SequenceManager::sequence_keyframe_new(Vm& vm, std::int32_t track_type) {
    StructObject* kf = vm.heap().alloc_struct();
    kf->set_var("type", RValue::make_real(static_cast<double>(track_type)));
    kf->set_var("frame", RValue::make_real(0.0));
    kf->set_var("length", RValue::make_real(1.0));
    kf->set_var("stretch", RValue::make_bool(false));
    kf->set_var("disabled", RValue::make_bool(false));
    kf->set_var("channels", RValue::make_array(vm.heap().alloc_array(0)));
    return kf;
}

StructObject* SequenceManager::sequence_keyframedata_new(Vm& vm, std::int32_t track_type) {
    StructObject* kd = vm.heap().alloc_struct();
    kd->set_var("type", RValue::make_real(static_cast<double>(track_type)));
    kd->set_var("channel", RValue::make_real(0.0));
    switch (track_type) {
        case kSeqTrackGraphic: kd->set_var("spriteIndex", RValue::make_real(-1.0)); break;
        case kSeqTrackInstance: kd->set_var("objectIndex", RValue::make_real(-1.0)); break;
        case kSeqTrackAudio: kd->set_var("soundIndex", RValue::make_real(-1.0)); kd->set_var("playbackMode", RValue::make_real(0.0)); break;
        case kSeqTrackSequence: kd->set_var("sequence", RValue::make_real(-1.0)); break;
        case kSeqTrackSpriteFrames: kd->set_var("imageIndex", RValue::make_real(0.0)); break;
        case kSeqTrackColor: kd->set_var("colour", RValue::make_real(0xFFFFFFFFu)); kd->set_var("color", RValue::make_real(0xFFFFFFFFu)); break;
        case kSeqTrackBool: kd->set_var("value", RValue::make_bool(false)); break;
        case kSeqTrackString: kd->set_var("value", RValue::make_string("")); break;
        case kSeqTrackText: kd->set_var("text", RValue::make_string("")); kd->set_var("fontIndex", RValue::make_real(-1.0)); break;
        case kSeqTrackMessage:
        case kSeqTrackMoment: kd->set_var("events", RValue::make_array(vm.heap().alloc_array(0))); break;
        default: kd->set_var("value", RValue::make_real(0.0)); break;
    }
    return kd;
}

RefArray* SequenceManager::sequence_keyframestore_new(Vm& vm, std::int32_t /*track_type*/) {
    return vm.heap().alloc_array(0);
}

// ---------------------------------------------------------------------------
// Sequence Instances (layer_sequence_*)
// ---------------------------------------------------------------------------

std::int32_t SequenceManager::create_instance(
    Vm& vm, std::int32_t layer_id, std::int32_t element_id, double x, double y, const RValue& seq_arg) {
    StructObject* seq_st = sequence_get(vm, seq_arg);
    if (!seq_st) return -1;

    const std::int32_t id = next_instance_id_++;
    RuntimeSequenceInstance inst{};
    inst.id = id;
    inst.element_id = element_id;
    inst.room_index = vm.current_room();
    inst.layer_id = layer_id;
    inst.sequence_id = read_field_i32(seq_st, "__gms_seq_id", -1);
    inst.sequence_struct = retain_struct(seq_st);
    inst.instance_struct = retain_struct(vm.heap().alloc_struct());
    inst.x = x;
    inst.y = y;
    inst.alive = true;

    sync_instance_struct(inst, vm);
    instances_[id] = std::move(inst);
    return id;
}

void SequenceManager::destroy_instance(std::int32_t seq_inst_id) {
    if (auto node = instances_.extract(seq_inst_id); !node.empty() && audio_) {
        for (const auto& [channel, voice] : node.mapped().audio_voices) {
            if (voice >= 0) audio_->stop_sound(voice);
        }
    }
}

RuntimeSequenceInstance* SequenceManager::get_instance(std::int32_t seq_inst_id) noexcept {
    const auto it = instances_.find(seq_inst_id);
    return (it != instances_.end() && it->second.alive) ? &it->second : nullptr;
}

const RuntimeSequenceInstance* SequenceManager::get_instance(std::int32_t seq_inst_id) const noexcept {
    const auto it = instances_.find(seq_inst_id);
    return (it != instances_.end() && it->second.alive) ? &it->second : nullptr;
}

RuntimeSequenceInstance* SequenceManager::find_by_instance_struct(const StructObject* st) noexcept {
    if (!st) return nullptr;
    for (auto& [id, inst] : instances_) {
        if (inst.alive && inst.instance_struct.get() == st) return &inst;
    }
    return nullptr;
}

void SequenceManager::override_object(RuntimeSequenceInstance& inst, std::int32_t obj_id, std::int32_t inst_id) {
    inst.object_overrides[obj_id] = inst_id;
}

double SequenceManager::get_sequence_length(const RuntimeSequenceInstance& inst) const {
    return read_field_real(inst.sequence_struct.get(), "length", 0.0);
}

void SequenceManager::sync_instance_struct(RuntimeSequenceInstance& inst, Vm& vm) {
    if (!inst.instance_struct) return;
    StructObject* s = inst.instance_struct.get();
    s->set_var("sequence", inst.sequence_struct.get() ? RValue::make_object(inst.sequence_struct.get()) : RValue::make_undefined());
    s->set_var("elementID", RValue::make_real(static_cast<double>(inst.element_id)));
    s->set_var("headPosition", RValue::make_real(inst.headpos));
    s->set_var("headDirection", RValue::make_real(inst.headdir));
    s->set_var("speedScale", RValue::make_real(inst.speedscale));
    s->set_var("paused", RValue::make_bool(inst.paused));
    s->set_var("finished", RValue::make_bool(inst.finished));
    if (!s->find_own_var("activeTracks")) {
        s->set_var("activeTracks", RValue::make_array(vm.heap().alloc_array(0)));
    }
}

namespace {
void update_audio_tracks(const RefArray* tracks, const RuntimeSequenceInstance& inst, AudioEngine& audio,
                         double fps, bool restart, std::unordered_map<const YYObjectBase*, std::int32_t>& active) {
    if (!tracks || inst.finished || inst.paused) return;
    for (const auto& value : tracks->elements) {
        const auto* track = value.as_object();
        if (!track || !read_field_bool(track, "visible", true)) continue;
        if (read_field_i32(track, "type") != kSeqTrackAudio) {
            update_audio_tracks(read_field_array(track, "tracks"), inst, audio, fps, restart, active);
            continue;
        }
        const auto* keys = read_field_array(track, "keyframes");
        if (!keys) continue;
        for (std::size_t i = 0; i < keys->length(); ++i) {
            const auto* key = keys->get(i).as_object();
            if (!key || read_field_bool(key, "disabled")) continue;
            const double start = read_field_real(key, "frame");
            double end = start + read_field_real(key, "length", 1.0);
            if (read_field_bool(key, "stretch")) {
                end = i + 1 < keys->length() ? read_field_real(keys->get(i+1).as_object(), "frame")
                                             : read_field_real(inst.sequence_struct.get(), "length");
            }
            if (inst.headpos < start || inst.headpos >= end) continue;
            const auto* channels = read_field_array(key, "channels");
            if (!channels) continue;
            for (const auto& channel : channels->elements) {
                const auto* ch = channel.as_object();
                const int sound = read_field_i32(ch, "soundIndex", -1);
                if (sound < 0) continue;
                auto existing = inst.audio_voices.find(ch);
                if (!restart && existing != inst.audio_voices.end()) active[ch] = existing->second;
                else {
                    const double offset = inst.headdir * inst.speedscale >= 0 ? inst.headpos - start : std::max(0.0, end - 1 - inst.headpos);
                    active[ch] = audio.play_sound(sound, 1, read_field_i32(ch, "playbackMode") == 1,
                        static_cast<float>(read_field_real(inst.sequence_struct.get(), "volume", 1.0)),
                        static_cast<float>(fps > 0 ? offset / fps : 0.0));
                }
            }
        }
    }
}
} // namespace

void SequenceManager::step_instance(RuntimeSequenceInstance& inst, Vm& vm, AudioEngine& audio, double target_fps) {
    if (!inst.alive || !inst.sequence_struct) return;
    const double length = read_field_real(inst.sequence_struct.get(), "length", 0.0);
    const std::int32_t loop_mode = read_field_i32(inst.sequence_struct.get(), "loopmode", 0);
    const double spd = read_field_real(inst.sequence_struct.get(), "playbackSpeed", 30.0);
    const std::int32_t spd_type = read_field_i32(inst.sequence_struct.get(), "playbackSpeedType", 0);

    const double rate = spd * inst.speedscale * (spd_type == 0 ? 1.0 : target_fps);
    bool wrapped = false;
    if (!inst.paused && !inst.finished && length > 0.0 && rate != 0 && target_fps > 0) {
        inst.prev_headpos = inst.headpos;
        const double delta = rate * inst.headdir / target_fps;
        auto collect = [&](double from, double to, bool forward) {
            for (bool moment : {false, true}) {
                const auto* keys = read_field_array(inst.sequence_struct.get(), moment ? "momentKeyframes" : "messageEventKeyframes");
                if (!keys) continue;
                for (std::size_t n = 0; n < keys->length(); ++n) {
                    const auto* key = keys->get(forward ? n : keys->length() - 1 - n).as_object();
                    const double pos = read_field_real(key, "frame");
                    if (!key || read_field_bool(key, "disabled") ||
                        (pos == to && ((forward && to != length) || (!forward && to != 0.0))) ||
                        pos < std::min(from, to) || pos > std::max(from, to)) continue;
                    const auto* channels = read_field_array(key, "channels");
                    if (!channels || !channels->length()) continue;
                    const auto* channel = channels->get(0).as_object();
                    if (moment && channel && channel->find_own_var("event")) {
                        frame_events_.push_back({inst.id, true, *channel->find_own_var("event")});
                    } else if (const auto* values = read_field_array(channel, "events")) {
                        for (const auto& v : values->elements) frame_events_.push_back({inst.id, moment, v});
                    }
                }
            }
        };
        const double start = std::clamp(inst.headpos, 0.0, length);
        const double raw = start + delta;
        const bool forward = delta >= 0.0;
        double pos = std::clamp(raw, 0.0, length);
        if (!std::isfinite(raw)) return;
        wrapped = raw < 0.0 || raw >= length;
        if (loop_mode == 0) {
            inst.finished = forward ? raw >= length : raw <= 0.0;
            collect(start, pos, forward);
        } else if (!wrapped) {
            collect(start, pos, forward);
        } else {
            const double edge = forward ? length : 0.0;
            if (start != edge) collect(start, edge, forward);
            if (loop_mode == 1) {
                pos = std::fmod(raw, length);
                if (pos < 0) pos += length;
                collect(forward ? 0.0 : length, pos, forward);
            } else {
                const double phase = std::fmod(std::abs(raw), 2.0 * length);
                const bool reverse = phase >= length;
                pos = reverse ? 2.0 * length - phase : phase;
                inst.headdir = reverse ? -1.0 : 1.0;
                const bool next_forward = rate * inst.headdir >= 0;
                if (pos != edge) collect(next_forward ? 0.0 : length, pos, next_forward);
            }
        }
        inst.headpos = pos;
    }
    std::unordered_map<const YYObjectBase*, std::int32_t> active;
    update_audio_tracks(read_field_array(inst.sequence_struct.get(), "tracks"), inst, audio, std::abs(rate), wrapped, active);
    for (const auto& [channel, voice] : inst.audio_voices) {
        if (voice >= 0 && (wrapped || !active.contains(channel))) audio.stop_sound(voice);
    }
    inst.audio_voices = std::move(active);
    sync_instance_struct(inst, vm);
}

Status SequenceManager::step_all(Vm& vm, AudioEngine& audio, double target_fps) {
    frame_events_.clear();
    audio_ = &audio;
    for (auto& [id, inst] : instances_) {
        if (inst.alive && inst.room_index == vm.current_room()) step_instance(inst, vm, audio, target_fps);
    }
    // The runner dispatches broadcasts before moments. Handlers may destroy sequences.
    for (bool moment : {false, true}) {
        for (const auto& ev : frame_events_) {
            auto* inst = get_instance(ev.id);
            if (!inst || ev.moment != moment) continue;
            if (!moment) {
                auto* rt = static_cast<GameRuntime*>(vm.user_data());
                if (rt) {
                    const auto status = rt->broadcast_sequence_message(inst->element_id, ev.value);
                    if (!status) return status;
                }
            } else {
                const RValue self = RValue::make_object(inst->instance_struct.get());
                if (ev.value.is_string()) {
                    auto it = vm.program().code_name_to_id.find(ev.value.to_gml_string());
                    if (it == vm.program().code_name_to_id.end()) continue;
                    auto result = vm.execute_code(it->second, self.as_object(), self.as_object());
                    if (!result) return result.error();
                } else {
                    auto result = vm.call_value(ev.value, self.as_object(), self.as_object(), nullptr, 0);
                    if (!result) return result.error();
                }
            }
            if (vm.has_pending_transition() || vm.is_game_ended()) return Status::ok_result();
        }
    }
    frame_events_.clear();
    return Status::ok_result();
}

void SequenceManager::render_track_list(
    const RefArray* tracks,
    double headpos,
    double parent_x, double parent_y,
    double parent_sx, double parent_sy,
    double parent_angle,
    float parent_r, float parent_g, float parent_b, float parent_a,
    Renderer2D& renderer) const {
    if (!tracks) return;
    for (std::size_t i = 0; i < tracks->length(); ++i) {
        const RValue& tv = tracks->get(i);
        if (!tv.is_object()) continue;
        const auto* tr = static_cast<const StructObject*>(tv.v.obj);
        if (!read_field_bool(tr, "visible", true)) continue;

        const std::int32_t ttype = read_field_i32(tr, "type", 0);
        const RefArray* sub_tracks = read_field_array(tr, "tracks");

        // Accumulate parameter sub-tracks (position, scale, rotation, origin, colourMultiply)
        double lx = 0.0, ly = 0.0, lsx = 1.0, lsy = 1.0, lang = 0.0;
        double frame_override = -1.0;
        float lr = 1.0f, lg = 1.0f, lb = 1.0f, la = 1.0f;
        if (sub_tracks) {
            for (std::size_t s = 0; s < sub_tracks->length(); ++s) {
                if (!sub_tracks->get(s).is_object()) continue;
                const auto* sub = static_cast<const StructObject*>(sub_tracks->get(s).v.obj);
                const std::string sname = read_field_str(sub, "name");
                const std::int32_t stype = read_field_i32(sub, "type", 0);
                if (stype == kSeqTrackReal) {
                    if (sname == "position") {
                        (void)eval_real_track(sub, headpos, 0, lx);
                        (void)eval_real_track(sub, headpos, 1, ly);
                    } else if (sname == "scale") {
                        (void)eval_real_track(sub, headpos, 0, lsx);
                        (void)eval_real_track(sub, headpos, 1, lsy);
                    } else if (sname == "rotation") {
                        (void)eval_real_track(sub, headpos, 0, lang);
                    } else if (sname == "image_index") {
                        (void)eval_real_track(sub, headpos, 0, frame_override);
                    }
                } else if (stype == kSeqTrackColor && (sname == "colourMultiply" || sname == "colorMultiply")) {
                    double r = 1.0, g = 1.0, b = 1.0, a = 1.0;
                    if (eval_real_track(sub, headpos, 0, a)) la = static_cast<float>(std::clamp(a, 0.0, 1.0));
                    if (eval_real_track(sub, headpos, 1, r)) lr = static_cast<float>(std::clamp(r, 0.0, 1.0));
                    if (eval_real_track(sub, headpos, 2, g)) lg = static_cast<float>(std::clamp(g, 0.0, 1.0));
                    if (eval_real_track(sub, headpos, 3, b)) lb = static_cast<float>(std::clamp(b, 0.0, 1.0));
                }
            }
        }

        const double rad = -parent_angle * (kPi / 180.0);
        const double wx = parent_x + (lx * parent_sx * std::cos(rad) - ly * parent_sy * std::sin(rad));
        const double wy = parent_y + (lx * parent_sx * std::sin(rad) + ly * parent_sy * std::cos(rad));
        const double wsx = parent_sx * lsx;
        const double wsy = parent_sy * lsy;
        const double wang = parent_angle + lang;
        const float wr = parent_r * lr, wg = parent_g * lg, wb = parent_b * lb, wa = parent_a * la;
        const std::uint32_t bgr =
            (static_cast<std::uint32_t>(std::clamp(wr * 255.0f, 0.0f, 255.0f))) |
            (static_cast<std::uint32_t>(std::clamp(wg * 255.0f, 0.0f, 255.0f)) << 8u) |
            (static_cast<std::uint32_t>(std::clamp(wb * 255.0f, 0.0f, 255.0f)) << 16u);

        if (ttype == kSeqTrackGraphic) {
            if (const RefArray* kfs = read_field_array(tr, "keyframes")) {
                for (std::size_t k = 0; k < kfs->length(); ++k) {
                    if (!kfs->get(k).is_object()) continue;
                    const auto* kf = static_cast<const StructObject*>(kfs->get(k).v.obj);
                    if (read_field_bool(kf, "disabled", false)) continue;
                    const double kf_start = read_field_real(kf, "frame", 0.0);
                    const double kf_len = read_field_real(kf, "length", 1.0);
                    if (headpos < kf_start || headpos >= kf_start + kf_len) continue;
                    if (const RefArray* chs = read_field_array(kf, "channels"); chs && chs->length() > 0u && chs->get(0).is_object()) {
                        const std::int32_t spr = read_field_i32(chs->get(0).v.obj, "spriteIndex", -1);
                        if (spr >= 0) {
                            const std::int32_t subimg = (frame_override >= 0.0) ? static_cast<std::int32_t>(std::floor(frame_override)) : 0;
                            renderer.draw_sprite(spr, subimg, static_cast<float>(wx), static_cast<float>(wy),
                                                 static_cast<float>(wsx), static_cast<float>(wsy),
                                                 static_cast<float>(wang), bgr, wa);
                        }
                    }
                }
            }
        } else if (ttype == kSeqTrackText) {
            if (const RefArray* kfs = read_field_array(tr, "keyframes")) {
                for (std::size_t k = 0; k < kfs->length(); ++k) {
                    if (!kfs->get(k).is_object()) continue;
                    const auto* kf = static_cast<const StructObject*>(kfs->get(k).v.obj);
                    if (read_field_bool(kf, "disabled", false)) continue;
                    const double kf_start = read_field_real(kf, "frame", 0.0);
                    const double kf_len = read_field_real(kf, "length", 1.0);
                    if (headpos < kf_start || headpos >= kf_start + kf_len) continue;
                    if (const RefArray* chs = read_field_array(kf, "channels"); chs && chs->length() > 0u && chs->get(0).is_object()) {
                        const std::string text = read_field_str(chs->get(0).v.obj, "text");
                        const std::int32_t font = read_field_i32(chs->get(0).v.obj, "fontIndex", -1);
                        const std::int32_t prev_font = renderer.get_font();
                        if (font >= 0) renderer.set_font(font);
                        renderer.draw_text(text, static_cast<float>(wx), static_cast<float>(wy),
                                           static_cast<float>(wsx), static_cast<float>(wsy),
                                           static_cast<float>(wang), bgr, wa);
                        renderer.set_font(prev_font);
                    }
                }
            }
        } else if (ttype == kSeqTrackGroup || ttype == kSeqTrackClipMask || ttype == kSeqTrackClipMaskSubj) {
            render_track_list(sub_tracks, headpos, wx, wy, wsx, wsy, wang, wr, wg, wb, wa, renderer);
        }
    }
}

void SequenceManager::render_instance(const RuntimeSequenceInstance& inst, Renderer2D& renderer, double layer_x, double layer_y) const {
    if (!inst.alive || !inst.sequence_struct) return;
    const double ox = read_field_real(inst.sequence_struct.get(), "xorigin", 0.0);
    const double oy = read_field_real(inst.sequence_struct.get(), "yorigin", 0.0);
    render_track_list(
        read_field_array(inst.sequence_struct.get(), "tracks"),
        inst.headpos,
        inst.x + layer_x - ox * inst.xscale,
        inst.y + layer_y - oy * inst.yscale,
        inst.xscale, inst.yscale, inst.angle,
        1.0f, 1.0f, 1.0f, 1.0f,
        renderer);
}

} // namespace gms
