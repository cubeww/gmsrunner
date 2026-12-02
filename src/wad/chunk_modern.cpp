#include "wad/chunk_modern.h"

#include "core/binary_reader.h"

#include <algorithm>
#include <cstring>

namespace gms {

namespace {

void align_reader(BinaryReader& reader, std::size_t align) {
    const std::size_t pos = reader.tell();
    const std::size_t rem = pos % align;
    if (rem != 0u) {
        (void)reader.skip(align - rem);
    }
}

bool read_anim_curve_body(BinaryReader& reader, const GameData& data, std::size_t end_limit, AnimCurveAsset& out) {
    if (reader.tell() + 8u > end_limit) return false;
    const auto gtype = reader.read_i32();
    const auto ccnt = reader.read_u32();
    if (!gtype || !ccnt || ccnt.value() > 4096u) return false;
    out.graph_type = gtype.value();
    out.channels.clear();
    out.channels.reserve(ccnt.value());

    for (std::uint32_t i = 0; i < ccnt.value(); ++i) {
        if (reader.tell() + 16u > end_limit) return false;
        const auto cname_p = reader.read_u32();
        const auto cfunc = reader.read_i32();
        const auto citer = reader.read_u32();
        const auto pcnt = reader.read_u32();
        if (!cname_p || !cfunc || !citer || !pcnt || pcnt.value() > 65536u) return false;

        AnimCurveChannelAsset ch{};
        ch.name = data.resolve_string(cname_p.value());
        ch.curve_type = cfunc.value();
        ch.iterations = citer.value();
        ch.points.reserve(pcnt.value());

        // Points can be 8 bytes (x, value) in older GMS 2.3.0-2.3.1 or 24 bytes (x, value, tx0, ty0, tx1, ty1) in 2.3.2+.
        // Bezier tangents (24 bytes) are always emitted by modern GMAssetCompiler; guard against short buffers.
        const std::size_t rem = (end_limit > reader.tell()) ? (end_limit - reader.tell()) : 0u;
        const bool has_tangents = (pcnt.value() == 0u) || (rem >= static_cast<std::size_t>(pcnt.value()) * 24u);
        for (std::uint32_t p = 0; p < pcnt.value(); ++p) {
            const auto px = reader.read_f32();
            const auto pv = reader.read_f32();
            if (!px || !pv) return false;
            AnimCurvePointAsset pt{};
            pt.x = px.value();
            pt.value = pv.value();
            if (has_tangents) {
                const auto tx0 = reader.read_f32();
                const auto ty0 = reader.read_f32();
                const auto tx1 = reader.read_f32();
                const auto ty1 = reader.read_f32();
                if (!tx0 || !ty0 || !tx1 || !ty1) return false;
                pt.tx0 = tx0.value();
                pt.ty0 = ty0.value();
                pt.tx1 = tx1.value();
                pt.ty1 = ty1.value();
            }
            ch.points.push_back(pt);
        }
        out.channels.push_back(std::move(ch));
    }
    return true;
}

enum class KeyframeKind {
    Real,
    Color,
    Bool,
    String,
    IntAsset,
    Audio,
    Text,
    BroadcastEvents,
    MomentsEvents,
    AudioEffect,
};

bool read_keyframe_store(
    BinaryReader& reader,
    const GameData& data,
    std::size_t end_limit,
    KeyframeKind kind,
    std::vector<SequenceKeyframeAsset>& out_kfs) {
    if (reader.tell() + 4u > end_limit) return false;
    const auto kf_count = reader.read_u32();
    if (!kf_count || kf_count.value() > 65536u) return false;
    out_kfs.clear();
    out_kfs.reserve(kf_count.value());

    for (std::uint32_t i = 0; i < kf_count.value(); ++i) {
        if (reader.tell() + 20u > end_limit) return false;
        const auto key = reader.read_f32();
        const auto len = reader.read_f32();
        const auto stretch = reader.read_u32();
        const auto disabled = reader.read_u32();
        const auto ch_count = reader.read_u32();
        if (!key || !len || !stretch || !disabled || !ch_count || ch_count.value() > 64u) return false;

        SequenceKeyframeAsset kf{};
        kf.key = key.value();
        kf.length = len.value();
        kf.stretch = (stretch.value() != 0u);
        kf.disabled = (disabled.value() != 0u);
        kf.channels.reserve(ch_count.value());

        for (std::uint32_t c = 0; c < ch_count.value(); ++c) {
            const auto ch_idx = reader.read_i32();
            if (!ch_idx) return false;

            SequenceKeyframeChannelAsset ch{};
            ch.channel = ch_idx.value();

            switch (kind) {
                case KeyframeKind::Real: {
                    const auto val = reader.read_f32();
                    const auto is_emb = reader.read_i32();
                    if (!val || !is_emb) return false;
                    ch.real_value = val.value();
                    if (is_emb.value() != 0) {
                        const auto dummy = reader.read_i32();
                        if (!dummy) return false;
                        AnimCurveAsset curve{};
                        if (!read_anim_curve_body(reader, data, end_limit, curve)) return false;
                        ch.embedded_curve = std::move(curve);
                    } else {
                        const auto cid = reader.read_i32();
                        if (!cid) return false;
                        ch.anim_curve_id = cid.value();
                    }
                    break;
                }
                case KeyframeKind::Color: {
                    const auto col = reader.read_u32();
                    const auto is_emb = reader.read_i32();
                    if (!col || !is_emb) return false;
                    ch.color_value = col.value();
                    if (is_emb.value() != 0) {
                        const auto dummy = reader.read_i32();
                        if (!dummy) return false;
                        AnimCurveAsset curve{};
                        if (!read_anim_curve_body(reader, data, end_limit, curve)) return false;
                        ch.embedded_curve = std::move(curve);
                    } else {
                        const auto cid = reader.read_i32();
                        if (!cid) return false;
                        ch.anim_curve_id = cid.value();
                    }
                    break;
                }
                case KeyframeKind::Bool: {
                    const auto b = reader.read_u32();
                    if (!b) return false;
                    ch.bool_value = (b.value() != 0u);
                    break;
                }
                case KeyframeKind::String: {
                    const auto sp = reader.read_u32();
                    if (!sp) return false;
                    ch.str_value = data.resolve_string(sp.value());
                    break;
                }
                case KeyframeKind::IntAsset: {
                    const auto aid = reader.read_i32();
                    if (!aid) return false;
                    ch.int_value = aid.value();
                    break;
                }
                case KeyframeKind::Audio: {
                    const auto sid = reader.read_i32();
                    const auto emitter = reader.read_i32();
                    const auto mode = reader.read_i32();
                    if (!sid || !emitter || !mode) return false;
                    ch.int_value = sid.value();
                    ch.extra_int0 = mode.value();
                    break;
                }
                case KeyframeKind::Text: {
                    const auto tp = reader.read_u32();
                    const auto wrap = reader.read_i32();
                    const auto align = reader.read_i32();
                    const auto fid = reader.read_i32();
                    if (!tp || !wrap || !align || !fid) return false;
                    ch.str_value = data.resolve_string(tp.value());
                    ch.bool_value = (wrap.value() != 0);
                    ch.extra_int0 = align.value();
                    ch.int_value = fid.value();
                    if (reader.tell() + 8u <= end_limit && data.profile.asset_era >= AssetEra::GM2024_Plus) {
                        if (const auto wm = reader.read_i32(); wm) ch.extra_int1 = wm.value();
                        if (const auto orig = reader.read_i32(); orig) ch.extra_int2 = orig.value();
                    }
                    break;
                }
                case KeyframeKind::BroadcastEvents:
                case KeyframeKind::MomentsEvents: {
                    const auto ecnt = reader.read_u32();
                    if (!ecnt || ecnt.value() > 1024u) return false;
                    ch.events.reserve(ecnt.value());
                    for (std::uint32_t e = 0; e < ecnt.value(); ++e) {
                        const auto ep = reader.read_u32();
                        if (!ep) return false;
                        ch.events.push_back(data.resolve_string(ep.value()));
                    }
                    break;
                }
                case KeyframeKind::AudioEffect: {
                    const auto val = reader.read_f32();
                    if (!val) return false;
                    ch.real_value = val.value();
                    break;
                }
            }
            align_reader(reader, 4u);
            kf.channels.push_back(std::move(ch));
        }
        out_kfs.push_back(std::move(kf));
    }
    return true;
}

bool read_sequence_track(BinaryReader& reader, const GameData& data, std::size_t end_limit, SequenceTrackAsset& out, int depth = 0) {
    if (depth > 32 || reader.tell() + 32u > end_limit) return false;
    const auto model_p = reader.read_u32();
    const auto name_p = reader.read_u32();
    const auto builtin = reader.read_i32();
    const auto traits = reader.read_u32();
    const auto is_create = reader.read_u32();
    const auto tag_cnt = reader.read_u32();
    const auto owned_cnt = reader.read_u32();
    const auto sub_cnt = reader.read_u32();
    if (!model_p || !name_p || !builtin || !traits || !is_create || !tag_cnt || !owned_cnt || !sub_cnt) {
        return false;
    }
    if (tag_cnt.value() > 256u || owned_cnt.value() > 256u || sub_cnt.value() > 4096u) return false;

    out.model_name = data.resolve_string(model_p.value());
    out.name = data.resolve_string(name_p.value());
    out.builtin_name = builtin.value();
    out.traits = traits.value();
    out.is_creation_track = (is_create.value() != 0u);
    out.visible = true;

    for (std::uint32_t t = 0; t < tag_cnt.value(); ++t) {
        const auto tag_p = reader.read_u32();
        if (!tag_p) return false;
        const std::string tag = data.resolve_string(tag_p.value());
        if (tag == "InvisibleTag") out.visible = false;
    }

    out.owned_curves.reserve(owned_cnt.value());
    for (std::uint32_t o = 0; o < owned_cnt.value(); ++o) {
        const auto type_p = reader.read_u32();
        if (!type_p) return false;
        AnimCurveAsset curve{};
        if (!read_anim_curve_body(reader, data, end_limit, curve)) return false;
        out.owned_curves.push_back(std::move(curve));
    }

    out.sub_tracks.reserve(sub_cnt.value());
    for (std::uint32_t s = 0; s < sub_cnt.value(); ++s) {
        SequenceTrackAsset sub{};
        if (!read_sequence_track(reader, data, end_limit, sub, depth + 1)) return false;
        out.sub_tracks.push_back(std::move(sub));
    }

    align_reader(reader, 4u);

    const std::string& m = out.model_name;
    if (m == "GMRealTrack") {
        const auto interp = reader.read_i32();
        if (!interp) return false;
        out.interpolation = interp.value();
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::Real, out.keyframes);
    }
    if (m == "GMColourTrack" || m == "GMColorTrack") {
        const auto interp = reader.read_i32();
        if (!interp) return false;
        out.interpolation = interp.value();
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::Color, out.keyframes);
    }
    if (m == "GMAudioEffectTrack") {
        const auto interp = reader.read_i32();
        if (!interp) return false;
        out.interpolation = interp.value();
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::AudioEffect, out.keyframes);
    }
    if (m == "GMBoolTrack") {
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::Bool, out.keyframes);
    }
    if (m == "GMStringTrack") {
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::String, out.keyframes);
    }
    if (m == "GMAudioTrack") {
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::Audio, out.keyframes);
    }
    if (m == "GMTextTrack") {
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::Text, out.keyframes);
    }
    if (m == "GMGraphicTrack" || m == "GMInstanceTrack" || m == "GMSequenceTrack" ||
        m == "GMParticleTrack" || m == "GMSpriteFramesTrack" || m == "GMCodeTrack") {
        return read_keyframe_store(reader, data, end_limit, KeyframeKind::IntAsset, out.keyframes);
    }
    // GMGroupTrack, GMClipMaskTrack, GMClipMask_Mask, GMClipMask_Subject have no keyframe store
    return true;
}

bool read_flex_value(BinaryReader& reader, UiFlexValue& out) {
    const auto v = reader.read_f32();
    const auto u = reader.read_i32();
    if (!v || !u) return false;
    out.value = v.value();
    out.unit = u.value();
    return true;
}

bool read_flex_props(BinaryReader& reader, UiFlexContainerProps& out) {
    const auto ai = reader.read_i32();
    const auto fd = reader.read_i32();
    const auto fw = reader.read_i32();
    const auto ac = reader.read_i32();
    const auto gr = reader.read_f32();
    const auto gc = reader.read_f32();
    if (!ai || !fd || !fw || !ac || !gr || !gc) return false;
    out.align_items = ai.value();
    out.flex_direction = fd.value();
    out.flex_wrap = fw.value();
    out.align_content = ac.value();
    out.gap_row = gr.value();
    out.gap_column = gc.value();
    if (!read_flex_value(reader, out.padding_left)) return false;
    if (!read_flex_value(reader, out.padding_right)) return false;
    if (!read_flex_value(reader, out.padding_top)) return false;
    if (!read_flex_value(reader, out.padding_bottom)) return false;
    const auto jc = reader.read_i32();
    const auto ld = reader.read_i32();
    if (!jc || !ld) return false;
    out.justify_content = jc.value();
    out.layout_direction = ld.value();
    return true;
}

bool read_inst_flex_props(BinaryReader& reader, UiInstanceFlexProps& out) {
    const auto vis = reader.read_i32();
    const auto anc = reader.read_i32();
    const auto sw = reader.read_i32();
    const auto sh = reader.read_i32();
    const auto th = reader.read_i32();
    const auto tv = reader.read_i32();
    const auto ka = reader.read_i32();
    if (!vis || !anc || !sw || !sh || !th || !tv || !ka) return false;
    out.visible = (vis.value() != 0);
    out.anchor = anc.value();
    out.stretch_width = (sw.value() != 0);
    out.stretch_height = (sh.value() != 0);
    out.tile_h = (th.value() != 0);
    out.tile_v = (tv.value() != 0);
    out.keep_aspect = (ka.value() != 0);
    return true;
}

bool read_ui_node(BinaryReader& reader, const GameData& data, std::uint32_t ptr, std::size_t chunk_end, UiLayerNodeAsset& out, int depth = 0) {
    if (depth > 64 || ptr == 0u || ptr + 12u > chunk_end) return false;
    if (!reader.seek(ptr)) return false;

    const auto ntype = reader.read_i32();
    const auto payload_ptr = reader.read_u32();
    if (!ntype || !payload_ptr) return false;
    out.node_type = ntype.value();
    out.raw = ByteSpanRef{ptr, 0u};

    const auto child_ptrs = read_pointer_list(reader);
    if (!child_ptrs) return false;

    if (payload_ptr.value() != 0u && payload_ptr.value() < chunk_end && reader.seek(payload_ptr.value())) {
        switch (out.node_type) {
            case 0: { // GMUILayer
                const auto name_p = reader.read_u32();
                const auto space = reader.read_i32();
                const auto vis = reader.read_i32();
                if (name_p && space && vis) {
                    out.name = data.resolve_string(name_p.value());
                    out.draw_space = space.value();
                    out.visible = (vis.value() != 0);
                    (void)read_flex_props(reader, out.flex_props);
                }
                break;
            }
            case 1: { // GMUIFlexPanel
                const auto name_p = reader.read_u32();
                if (name_p) {
                    out.name = data.resolve_string(name_p.value());
                    (void)read_flex_value(reader, out.width);
                    (void)read_flex_value(reader, out.height);
                    (void)read_flex_value(reader, out.min_width);
                    (void)read_flex_value(reader, out.min_height);
                    (void)read_flex_value(reader, out.max_width);
                    (void)read_flex_value(reader, out.max_height);
                    (void)read_flex_value(reader, out.pos_left);
                    (void)read_flex_value(reader, out.pos_right);
                    (void)read_flex_value(reader, out.pos_top);
                    (void)read_flex_value(reader, out.pos_bottom);
                    if (const auto clip = reader.read_i32(); clip) out.clip_content = (clip.value() != 0);
                    if (const auto pt = reader.read_i32(); pt) out.position_type = pt.value();
                    if (const auto as = reader.read_i32(); as) out.align_self = as.value();
                    (void)read_flex_value(reader, out.margin_left);
                    (void)read_flex_value(reader, out.margin_right);
                    (void)read_flex_value(reader, out.margin_top);
                    (void)read_flex_value(reader, out.margin_bottom);
                    if (const auto fg = reader.read_f32(); fg) out.flex_grow = fg.value();
                    if (const auto fs = reader.read_f32(); fs) out.flex_shrink = fs.value();
                    (void)read_flex_props(reader, out.flex_props);
                }
                break;
            }
            case 3: { // GMInstance
                const auto ix = reader.read_i32();
                const auto iy = reader.read_i32();
                const auto oid = reader.read_i32();
                const auto iid = reader.read_i32();
                const auto cc = reader.read_i32();
                const auto sx = reader.read_f32();
                const auto sy = reader.read_f32();
                const auto ispd = reader.read_f32();
                const auto iidx = reader.read_i32();
                const auto col = reader.read_u32();
                const auto rot = reader.read_f32();
                const auto pre = reader.read_i32();
                if (ix && iy && oid && iid && cc && sx && sy && ispd && iidx && col && rot && pre) {
                    out.instance.x = ix.value();
                    out.instance.y = iy.value();
                    out.instance.object_id = oid.value();
                    out.instance.instance_id = iid.value();
                    out.instance.creation_code_id = cc.value();
                    out.instance.scale_x = sx.value();
                    out.instance.scale_y = sy.value();
                    out.instance.image_speed = ispd.value();
                    out.instance.image_index = iidx.value();
                    out.instance.color = col.value();
                    out.instance.rotation = rot.value();
                    out.instance.pre_create_code_id = pre.value();
                    (void)read_inst_flex_props(reader, out.inst_flex);
                }
                break;
            }
            case 4: { // GMSequenceGraphic
                const auto sn = reader.read_u32();
                const auto si = reader.read_i32();
                const auto sx = reader.read_i32();
                const auto sy = reader.read_i32();
                const auto scx = reader.read_f32();
                const auto scy = reader.read_f32();
                const auto scol = reader.read_u32();
                const auto saspd = reader.read_f32();
                const auto satype = reader.read_u32();
                const auto shp = reader.read_f32();
                const auto srot = reader.read_f32();
                if (sn && si && sx && sy && scx && scy && scol && saspd && satype && shp && srot) {
                    out.sequence.name = data.resolve_string(sn.value());
                    out.name = out.sequence.name;
                    out.sequence.sequence_id = si.value();
                    out.sequence.x = sx.value();
                    out.sequence.y = sy.value();
                    out.sequence.scale_x = scx.value();
                    out.sequence.scale_y = scy.value();
                    out.sequence.color = scol.value();
                    out.sequence.anim_speed = saspd.value();
                    out.sequence.anim_speed_type = satype.value();
                    out.sequence.head_position = shp.value();
                    out.sequence.rotation = srot.value();
                    (void)read_inst_flex_props(reader, out.inst_flex);
                }
                break;
            }
            case 5: { // GMSpriteGraphic
                const auto sn = reader.read_u32();
                const auto si = reader.read_i32();
                const auto sx = reader.read_i32();
                const auto sy = reader.read_i32();
                const auto scx = reader.read_f32();
                const auto scy = reader.read_f32();
                const auto scol = reader.read_u32();
                const auto saspd = reader.read_f32();
                const auto satype = reader.read_u32();
                const auto sfrm = reader.read_f32();
                const auto srot = reader.read_f32();
                if (sn && si && sx && sy && scx && scy && scol && saspd && satype && sfrm && srot) {
                    out.sprite.name = data.resolve_string(sn.value());
                    out.name = out.sprite.name;
                    out.sprite.sprite_index = si.value();
                    out.sprite.x = sx.value();
                    out.sprite.y = sy.value();
                    out.sprite.scale_x = scx.value();
                    out.sprite.scale_y = scy.value();
                    out.sprite.color = scol.value();
                    out.sprite.anim_speed = saspd.value();
                    out.sprite.anim_speed_type = satype.value();
                    out.sprite.frame_index = sfrm.value();
                    out.sprite.rotation = srot.value();
                    (void)read_inst_flex_props(reader, out.inst_flex);
                }
                break;
            }
            case 6: { // GMTextItem
                const auto tn = reader.read_u32();
                const auto tx = reader.read_i32();
                const auto ty = reader.read_i32();
                const auto tf = reader.read_i32();
                const auto tsx = reader.read_f32();
                const auto tsy = reader.read_f32();
                const auto trot = reader.read_f32();
                const auto tcol = reader.read_u32();
                const auto tox = reader.read_f32();
                const auto toy = reader.read_f32();
                const auto tstr = reader.read_u32();
                const auto tal = reader.read_i32();
                const auto tcs = reader.read_f32();
                const auto tls = reader.read_f32();
                const auto tps = reader.read_f32();
                const auto tfw = reader.read_f32();
                const auto tfh = reader.read_f32();
                const auto twr = reader.read_i32();
                const auto twm = reader.read_i32();
                const auto tor = reader.read_i32();
                if (tn && tx && ty && tf && tsx && tsy && trot && tcol && tox && toy && tstr &&
                    tal && tcs && tls && tps && tfw && tfh && twr && twm && tor) {
                    out.text.name = data.resolve_string(tn.value());
                    out.name = out.text.name;
                    out.text.x = tx.value();
                    out.text.y = ty.value();
                    out.text.font_index = tf.value();
                    out.text.scale_x = tsx.value();
                    out.text.scale_y = tsy.value();
                    out.text.rotation = trot.value();
                    out.text.color = tcol.value();
                    out.text.origin_x = tox.value();
                    out.text.origin_y = toy.value();
                    out.text.text = data.resolve_string(tstr.value());
                    out.text.alignment = tal.value();
                    out.text.char_spacing = tcs.value();
                    out.text.line_spacing = tls.value();
                    out.text.paragraph_spacing = tps.value();
                    out.text.frame_w = tfw.value();
                    out.text.frame_h = tfh.value();
                    out.text.wrap = (twr.value() != 0);
                    out.text.wrap_mode = twm.value();
                    out.text.origin = tor.value();
                    (void)read_inst_flex_props(reader, out.inst_flex);
                }
                break;
            }
            case 7: { // GMUIEffectLayer
                const auto en = reader.read_i32();
                const auto tp = reader.read_u32();
                if (en && tp) {
                    out.effect_enabled = (en.value() != 0);
                    out.effect_type = data.resolve_string(tp.value());
                    if (const auto prop_ptrs = read_pointer_list(reader); prop_ptrs) {
                        for (std::uint32_t pp : prop_ptrs.value()) {
                            if (pp != 0u && pp + 12u <= chunk_end && reader.seek(pp)) {
                                const auto pt = reader.read_i32();
                                const auto pn = reader.read_u32();
                                const auto pv = reader.read_u32();
                                if (pt && pn && pv) {
                                    out.effect_props.push_back(LayerEffectProperty{
                                        pt.value(),
                                        data.resolve_string(pn.value()),
                                        data.resolve_string(pv.value()),
                                    });
                                }
                            }
                        }
                    }
                }
                break;
            }
            default:
                break;
        }
    }

    out.children.reserve(child_ptrs.value().size());
    for (std::uint32_t cp : child_ptrs.value()) {
        UiLayerNodeAsset child{};
        if (read_ui_node(reader, data, cp, chunk_end, child, depth + 1)) {
            out.children.push_back(std::move(child));
        }
    }
    return true;
}

} // namespace

Status parse_chunk_feds(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("FEDS"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ver = reader.read_u32();
    if (!ver) return ver.error();

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.filter_effect_defs.clear();
    out.filter_effect_defs.reserve(ptrs.value().size());
    for (std::uint32_t ptr : ptrs.value()) {
        if (ptr == 0u || ptr + 8u > chunk_end) continue;
        if (const Status s = reader.seek(ptr); !s) return s;
        const auto name_p = reader.read_u32();
        const auto val_p = reader.read_u32();
        if (!name_p || !val_p) return Error::make(ErrorCode::InvalidFormat, "Truncated FEDS entry");
        out.filter_effect_defs.push_back(FilterEffectDef{
            out.resolve_string(name_p.value()),
            out.resolve_string(val_p.value()),
        });
    }
    return Status::ok_result();
}

Status parse_chunk_acrv(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("ACRV"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto ver = reader.read_u32();
    if (!ver) return ver.error();

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.anim_curves.clear();
    out.anim_curves.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u || ptr >= chunk_end) continue;
        const std::size_t entry_end = bounds.value().entry_end(ptr);
        if (const Status s = reader.seek(ptr); !s) return s;

        AnimCurveAsset curve{};
        curve.raw = ByteSpanRef{ptr, (entry_end > ptr) ? (entry_end - ptr) : 0u};
        if (ptr + 4u <= entry_end) {
            if (const auto name_p = reader.read_u32(); name_p) {
                curve.name = out.resolve_string(name_p.value());
            }
            (void)read_anim_curve_body(reader, out, entry_end, curve);
        }
        out.anim_curves.push_back(std::move(curve));
    }
    return Status::ok_result();
}

Status parse_chunk_seqn(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("SEQN"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto ver = reader.read_u32();
    if (!ver) return ver.error();

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.sequences.clear();
    out.sequences.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u || ptr >= chunk_end) continue;
        const std::size_t entry_end = bounds.value().entry_end(ptr);
        if (const Status s = reader.seek(ptr); !s) return s;

        SequenceAsset seq{};
        seq.raw = ByteSpanRef{ptr, (entry_end > ptr) ? (entry_end - ptr) : 0u};

        const auto name_p = reader.read_u32();
        const auto playback = reader.read_i32();
        const auto pspd = reader.read_f32();
        const auto pspd_type = reader.read_i32();
        const auto len = reader.read_f32();
        const auto ox = reader.read_i32();
        const auto oy = reader.read_i32();
        const auto vol = reader.read_f32();
        if (name_p && playback && pspd && pspd_type && len && ox && oy && vol) {
            seq.name = out.resolve_string(name_p.value());
            seq.playback = playback.value();
            seq.playback_speed = pspd.value();
            seq.playback_speed_type = pspd_type.value();
            seq.length = len.value();
            seq.origin_x = ox.value();
            seq.origin_y = oy.value();
            seq.volume = vol.value();

            // GM 2024+ inserts seqWidth and seqHeight floats before broadcast_messages.
            if (out.profile.asset_era >= AssetEra::GM2024_Plus && reader.tell() + 8u <= entry_end) {
                if (const auto w = reader.read_f32(); w) seq.width = w.value();
                if (const auto h = reader.read_f32(); h) seq.height = h.value();
            }

            if (read_keyframe_store(reader, out, entry_end, KeyframeKind::BroadcastEvents, seq.broadcast_messages)) {
                if (const auto tcnt = reader.read_u32(); tcnt && tcnt.value() <= 4096u) {
                    bool ok = true;
                    seq.tracks.reserve(tcnt.value());
                    for (std::uint32_t t = 0; t < tcnt.value(); ++t) {
                        SequenceTrackAsset tr{};
                        if (!read_sequence_track(reader, out, entry_end, tr)) {
                            ok = false;
                            break;
                        }
                        seq.tracks.push_back(std::move(tr));
                    }
                    if (ok && reader.tell() + 4u <= entry_end) {
                        if (const auto ecnt = reader.read_u32(); ecnt && ecnt.value() <= 256u) {
                            for (std::uint32_t e = 0; e < ecnt.value(); ++e) {
                                const auto etype = reader.read_i32();
                                const auto efn = reader.read_u32();
                                if (!etype || !efn) break;
                                seq.event_functions.emplace_back(etype.value(), out.resolve_string(efn.value()));
                            }
                            if (reader.tell() + 4u <= entry_end) {
                                (void)read_keyframe_store(reader, out, entry_end, KeyframeKind::MomentsEvents, seq.moments);
                            }
                        }
                    }
                }
            }
        }
        out.sequences.push_back(std::move(seq));
    }
    return Status::ok_result();
}

Status parse_chunk_psem(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("PSEM"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto ver = reader.read_u32();
    if (!ver) return ver.error();

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.ps_emitters.clear();
    out.ps_emitters.reserve(bounds.value().pointers.size());

    // Determine exact PSEM record layout by minimum stride across entries:
    // - 176 bytes (44 words): GM 2023.2 (e.g. Bouncy Golf)
    // - 204 bytes (51 words): GM 2023.4/2023.6 (adds enabled, sprite_animate/stretch/random, head_pos, etc.)
    // - 220-236 bytes (55-59 words): GM 2023.8-2026 (adds emit_relative, delay*, interval*, size_y*)
    std::size_t min_entry_size = 0u;
    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u || ptr >= chunk_end) continue;
        const std::size_t sz = bounds.value().entry_end(ptr) - ptr;
        if (min_entry_size == 0u || sz < min_entry_size) min_entry_size = sz;
    }

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u || ptr >= chunk_end) continue;
        const std::size_t entry_end = bounds.value().entry_end(ptr);
        const std::size_t entry_size = (entry_end > ptr) ? (entry_end - ptr) : 0u;
        if (const Status s = reader.seek(ptr); !s) return s;

        PsEmitterAsset em{};
        em.raw = ByteSpanRef{ptr, entry_size};

        const auto read_f = [&]() -> float {
            const auto v = reader.read_f32();
            return v ? v.value() : 0.0f;
        };
        const auto read_i = [&]() -> std::int32_t {
            const auto v = reader.read_i32();
            return v ? v.value() : 0;
        };
        const auto read_u = [&]() -> std::uint32_t {
            const auto v = reader.read_u32();
            return v ? v.value() : 0u;
        };

        if (entry_size >= 232u || min_entry_size >= 232u) {
            // Modern GM 2023.8 - 2026 layout (59 x 4-byte fields = 236 bytes; see GMPSEmitter.cs)
            em.name = out.resolve_string(read_u());
            em.enabled = (read_u() != 0u);
            em.mode = read_u();
            em.emit_count = read_f();
            em.emit_relative = (read_u() != 0u);
            em.delay_min = read_f();
            em.delay_max = read_f();
            em.delay_unit = read_i();
            em.interval_min = read_f();
            em.interval_max = read_f();
            em.interval_unit = read_i();
            em.distribution = read_u();
            em.shape = read_u();
            em.region_x = read_f();
            em.region_y = read_f();
            em.region_w = read_f();
            em.region_h = read_f();
            em.rotation = read_f();
            em.sprite_id = read_i();
            em.texture = read_i();
            em.head_position = read_f();
            em.sprite_animate = (read_u() != 0u);
            em.sprite_stretch = (read_u() != 0u);
            em.sprite_random = (read_u() != 0u);
            em.start_color = read_u();
            em.mid_color = read_u();
            em.end_color = read_u();
            em.additive_blend = (read_u() != 0u);
            em.lifetime_min = read_f();
            em.lifetime_max = read_f();
            em.scale_x = read_f();
            em.scale_y = read_f();
            em.size_min_x = read_f();
            em.size_max_x = read_f();
            em.size_min_y = read_f();
            em.size_max_y = read_f();
            em.size_incr_x = read_f();
            em.size_incr_y = read_f();
            em.size_wiggle_x = read_f();
            em.size_wiggle_y = read_f();
            em.speed_min = read_f();
            em.speed_max = read_f();
            em.speed_incr = read_f();
            em.speed_wiggle = read_f();
            em.gravity_force = read_f();
            em.gravity_direction = read_f();
            em.dir_min = read_f();
            em.dir_max = read_f();
            em.dir_incr = read_f();
            em.dir_wiggle = read_f();
            em.orient_min = read_f();
            em.orient_max = read_f();
            em.orient_incr = read_f();
            em.orient_wiggle = read_f();
            em.orient_relative = (read_u() != 0u);
            em.spawn_on_death = read_i();
            em.spawn_on_death_count = read_i();
            em.spawn_on_update = read_i();
            em.spawn_on_update_count = read_i();
        } else if (entry_size >= 176u) {
            // GM 2023.2 layout (44 x 4-byte fields = 176 bytes; verified on Bouncy Golf)
            em.name = out.resolve_string(read_u());
            em.enabled = true;
            em.mode = read_u();
            em.emit_count = static_cast<float>(read_i());
            em.distribution = read_u();
            em.shape = read_u();
            em.region_x = read_f();
            em.region_y = read_f();
            em.region_w = read_f();
            em.region_h = read_f();
            em.rotation = read_f();
            em.sprite_id = read_i();
            em.texture = read_i();
            const std::uint32_t spr_flags = read_u();
            em.sprite_animate = (spr_flags & 1u) != 0u;
            em.sprite_stretch = (spr_flags & 2u) != 0u;
            em.sprite_random = (spr_flags & 4u) != 0u;
            em.start_color = read_u();
            em.mid_color = read_u();
            em.end_color = read_u();
            em.additive_blend = (read_u() != 0u);
            em.lifetime_min = read_f();
            em.lifetime_max = read_f();
            em.scale_x = read_f();
            em.scale_y = read_f();
            em.size_min_x = read_f();
            em.size_max_x = read_f();
            em.size_min_y = em.size_min_x;
            em.size_max_y = em.size_max_x;
            em.size_incr_x = read_f();
            em.size_incr_y = em.size_incr_x;
            em.size_wiggle_x = read_f();
            em.size_wiggle_y = em.size_wiggle_x;
            em.speed_min = read_f();
            em.speed_max = read_f();
            em.speed_incr = read_f();
            em.speed_wiggle = read_f();
            em.gravity_force = read_f();
            em.gravity_direction = read_f();
            em.dir_min = read_f();
            em.dir_max = read_f();
            em.dir_incr = read_f();
            em.dir_wiggle = read_f();
            em.orient_min = read_f();
            em.orient_max = read_f();
            em.orient_incr = read_f();
            em.orient_wiggle = read_f();
            em.orient_relative = (read_u() != 0u);
            em.spawn_on_death = read_i();
            em.spawn_on_death_count = read_i();
            em.spawn_on_update = read_i();
            em.spawn_on_update_count = read_i();
        } else if (entry_size >= 4u) {
            em.name = out.resolve_string(read_u());
        }

        out.ps_emitters.push_back(std::move(em));
    }
    return Status::ok_result();
}

Status parse_chunk_psys(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("PSYS"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto ver = reader.read_u32();
    if (!ver) return ver.error();

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.ps_systems.clear();
    out.ps_systems.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u || ptr >= chunk_end) continue;
        const std::size_t entry_end = bounds.value().entry_end(ptr);
        const std::size_t entry_size = (entry_end > ptr) ? (entry_end - ptr) : 0u;
        if (const Status s = reader.seek(ptr); !s) return s;

        PsSystemAsset sys{};
        sys.raw = ByteSpanRef{ptr, entry_size};

        if (entry_size >= 20u) {
            const auto name_p = reader.read_u32();
            const auto ox = reader.read_i32();
            const auto oy = reader.read_i32();
            const auto dorder = reader.read_i32();
            if (name_p && ox && oy && dorder) {
                sys.name = out.resolve_string(name_p.value());
                sys.origin_x = ox.value();
                sys.origin_y = oy.value();
                sys.draw_order = dorder.value();

                // GM 2023.8+ inserts globalSpaceParticles (u32 bool) before emitter_count.
                // Distinguish by checking whether remaining bytes match (1 + count)*4 vs (2 + count)*4.
                const std::size_t rem_words = (entry_end - reader.tell()) / 4u;
                if (rem_words >= 2u) {
                    const std::size_t saved = reader.tell();
                    const auto w0 = reader.read_u32();
                    const auto w1 = reader.read_u32();
                    if (w0 && w1 && w0.value() <= 1u && static_cast<std::size_t>(w1.value()) + 2u == rem_words) {
                        sys.global_space_particles = (w0.value() != 0u);
                        const std::uint32_t ecnt = w1.value();
                        sys.emitter_ids.reserve(ecnt);
                        for (std::uint32_t e = 0; e < ecnt; ++e) {
                            if (const auto eid = reader.read_i32(); eid) sys.emitter_ids.push_back(eid.value());
                        }
                    } else {
                        (void)reader.seek(saved);
                        if (const auto ecnt = reader.read_u32(); ecnt && ecnt.value() <= rem_words) {
                            sys.emitter_ids.reserve(ecnt.value());
                            for (std::uint32_t e = 0; e < ecnt.value(); ++e) {
                                if (const auto eid = reader.read_i32(); eid) sys.emitter_ids.push_back(eid.value());
                            }
                        }
                    }
                }
            }
        } else if (entry_size >= 4u) {
            if (const auto name_p = reader.read_u32(); name_p) {
                sys.name = out.resolve_string(name_p.value());
            }
        }
        out.ps_systems.push_back(std::move(sys));
    }
    return Status::ok_result();
}

Status parse_chunk_uilr(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("UILR"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.ui_layers.clear();
    out.ui_layers.reserve(ptrs.value().size());
    for (std::uint32_t ptr : ptrs.value()) {
        UiLayerNodeAsset root{};
        if (read_ui_node(reader, out, ptr, chunk_end, root)) {
            out.ui_layers.push_back(std::move(root));
        }
    }
    return Status::ok_result();
}

} // namespace gms
