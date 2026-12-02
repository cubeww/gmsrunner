#pragma once

#include "core/result.h"
#include "vm/rvalue.h"
#include "vm/yy_object.h"
#include "wad/game_data.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class AudioEngine;
class Renderer2D;
class Vm;

// GM seqtracktype_* constants (matching yySequence.js)
inline constexpr std::int32_t kSeqTrackGraphic      = 1;
inline constexpr std::int32_t kSeqTrackAudio        = 2;
inline constexpr std::int32_t kSeqTrackReal         = 3;
inline constexpr std::int32_t kSeqTrackColor        = 4;
inline constexpr std::int32_t kSeqTrackBool         = 5;
inline constexpr std::int32_t kSeqTrackString       = 6;
inline constexpr std::int32_t kSeqTrackSequence     = 7;
inline constexpr std::int32_t kSeqTrackClipMask     = 8;
inline constexpr std::int32_t kSeqTrackClipMaskMask = 9;
inline constexpr std::int32_t kSeqTrackClipMaskSubj = 10;
inline constexpr std::int32_t kSeqTrackGroup        = 11;
inline constexpr std::int32_t kSeqTrackSpriteFrames = 12;
inline constexpr std::int32_t kSeqTrackInstance     = 13;
inline constexpr std::int32_t kSeqTrackMessage      = 14;
inline constexpr std::int32_t kSeqTrackMoment       = 15;
inline constexpr std::int32_t kSeqTrackAudioEffect  = 16;
inline constexpr std::int32_t kSeqTrackText         = 17;
inline constexpr std::int32_t kSeqTrackParticle     = 18;

struct RuntimeSequenceInstance {
    std::int32_t id = -1;
    std::int32_t element_id = -1;
    std::int32_t room_index = -1;
    std::int32_t layer_id = -1;
    std::int32_t sequence_id = -1;
    StructHandle sequence_struct;
    StructHandle instance_struct; // returned by layer_sequence_get_instance()

    double x = 0.0;
    double y = 0.0;
    double xscale = 1.0;
    double yscale = 1.0;
    double angle = 0.0;
    double headpos = 0.0;
    double prev_headpos = -1.0;
    double headdir = 1.0;
    double speedscale = 1.0;
    bool paused = false;
    bool finished = false;
    bool alive = true;

    std::unordered_map<std::int32_t, std::int32_t> object_overrides;
    std::unordered_map<const YYObjectBase*, std::int32_t> audio_voices;
};

class SequenceManager {
public:
    void init(const GameData& data, Vm& vm);
    void clear_all();
    void clear_room_instances();
    void gather_gc_roots(GcHeap::GcRoots& roots) const;

    // Animation Curves (ACRV)
    StructObject* animcurve_get(Vm& vm, const RValue& id_or_struct);
    StructObject* animcurve_create(Vm& vm);
    bool animcurve_destroy(const RValue& id_or_struct);
    [[nodiscard]] bool animcurve_exists(const RValue& id_or_struct) const;
    [[nodiscard]] std::int32_t animcurve_get_channel_index(Vm& vm, const RValue& curve, std::string_view name);
    RValue animcurve_get_channel(Vm& vm, const RValue& curve, const RValue& idx_or_name);
    [[nodiscard]] static double animcurve_channel_evaluate(const StructObject* channel, double x);
    static StructObject* animcurve_channel_new(Vm& vm);
    static StructObject* animcurve_point_new(Vm& vm);

    // Sequences (SEQN)
    StructObject* sequence_get(Vm& vm, const RValue& id_or_struct);
    StructObject* sequence_create(Vm& vm);
    bool sequence_destroy(const RValue& id_or_struct);
    [[nodiscard]] bool sequence_exists(const RValue& id_or_struct) const;
    RValue sequence_get_objects(Vm& vm, const RValue& id_or_struct);
    static StructObject* sequence_track_new(Vm& vm, std::int32_t track_type);
    static StructObject* sequence_keyframe_new(Vm& vm, std::int32_t track_type);
    static StructObject* sequence_keyframedata_new(Vm& vm, std::int32_t track_type);
    static RefArray* sequence_keyframestore_new(Vm& vm, std::int32_t track_type);

    // Layer Sequence Instances (layer_sequence_*)
    std::int32_t create_instance(Vm& vm, std::int32_t layer_id, std::int32_t element_id, double x, double y, const RValue& seq_arg);
    void destroy_instance(std::int32_t seq_inst_id);
    [[nodiscard]] RuntimeSequenceInstance* get_instance(std::int32_t seq_inst_id) noexcept;
    [[nodiscard]] const RuntimeSequenceInstance* get_instance(std::int32_t seq_inst_id) const noexcept;
    [[nodiscard]] RuntimeSequenceInstance* find_by_instance_struct(const StructObject* st) noexcept;
    void override_object(RuntimeSequenceInstance& inst, std::int32_t obj_id, std::int32_t inst_id);

    // Per-frame evaluation & rendering
    Status step_all(Vm& vm, AudioEngine& audio, double target_fps);
    void render_instance(const RuntimeSequenceInstance& inst, Renderer2D& renderer, double layer_x, double layer_y) const;

    // Helpers
    [[nodiscard]] double get_sequence_length(const RuntimeSequenceInstance& inst) const;

private:
    StructObject* build_curve_struct(Vm& vm, const AnimCurveAsset& asset, std::int32_t curve_id, bool from_wad);
    StructObject* build_sequence_struct(Vm& vm, const SequenceAsset& asset, std::int32_t seq_id, bool from_wad);
    StructObject* build_track_struct(Vm& vm, const SequenceTrackAsset& tr);
    RefArray* build_keyframes_array(Vm& vm, const std::vector<SequenceKeyframeAsset>& kfs, std::int32_t track_type);

    void render_track_list(
        const RefArray* tracks,
        double headpos,
        double parent_x, double parent_y,
        double parent_sx, double parent_sy,
        double parent_angle,
        float parent_r, float parent_g, float parent_b, float parent_a,
        Renderer2D& renderer) const;

    struct FrameEvent {
        std::int32_t id;
        bool moment;
        RValue value;
    };
    std::vector<FrameEvent> frame_events_;
    AudioEngine* audio_ = nullptr;
    void step_instance(RuntimeSequenceInstance& inst, Vm& vm, AudioEngine& audio, double target_fps);
    void sync_instance_struct(RuntimeSequenceInstance& inst, Vm& vm);

    const GameData* data_ = nullptr;

    std::unordered_map<std::int32_t, StructHandle> curves_;
    std::unordered_map<std::int32_t, bool> curve_from_wad_;
    std::int32_t next_curve_id_ = 10000;

    std::unordered_map<std::int32_t, StructHandle> sequences_;
    std::unordered_map<std::int32_t, bool> sequence_from_wad_;
    std::int32_t next_sequence_id_ = 10000;

    std::unordered_map<std::int32_t, RuntimeSequenceInstance> instances_;
    std::int32_t next_instance_id_ = 1;
};

} // namespace gms
