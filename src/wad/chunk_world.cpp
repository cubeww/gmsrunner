#include "wad/chunk_world.h"

#include "core/binary_reader.h"
#include "core/log.h"

#include <algorithm>
#include <limits>

namespace gms {

namespace {

Status read_event_action_list(
    BinaryReader& reader,
    const GameData& data,
    std::vector<EventAction>& out_actions) {
    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) {
        return ptrs.error();
    }

    out_actions.reserve(ptrs.value().size());
    for (std::uint32_t ptr : ptrs.value()) {
        if (const Status s = reader.seek(ptr); !s) return s;

        EventAction act{};
        const auto lib_id = reader.read_u32();
        const auto id = reader.read_u32();
        const auto kind = reader.read_u32();
        const auto use_rel = reader.read_u32();
        const auto is_q = reader.read_u32();
        const auto use_apply = reader.read_u32();
        const auto exe_type = reader.read_u32();
        const auto name_p = reader.read_u32();
        const auto code_id = reader.read_i32();
        const auto arg_count = reader.read_u32();
        const auto who = reader.read_i32();
        const auto rel = reader.read_u32();
        const auto is_not = reader.read_u32();
        const auto unknown = reader.read_u32();
        if (!lib_id || !id || !kind || !use_rel || !is_q || !use_apply || !exe_type ||
            !name_p || !code_id || !arg_count || !who || !rel || !is_not || !unknown) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated EventAction");
        }

        act.lib_id = lib_id.value();
        act.id = id.value();
        act.kind = kind.value();
        act.use_relative = (use_rel.value() != 0u);
        act.is_question = (is_q.value() != 0u);
        act.use_apply_to = (use_apply.value() != 0u);
        act.exe_type = exe_type.value();
        act.action_name = data.resolve_string(name_p.value());
        act.code_id = code_id.value();
        act.arg_count = arg_count.value();
        act.who = who.value();
        act.relative = (rel.value() != 0u);
        act.is_not = (is_not.value() != 0u);
        out_actions.push_back(std::move(act));
    }

    return Status::ok_result();
}

Status read_bitmap_sprite_frames_and_masks(
    BinaryReader& reader,
    const GameData& data,
    SpriteAsset& spr,
    std::size_t entry_end) {
    const auto frame_count = reader.read_u32();
    if (!frame_count) return frame_count.error();
    if (reader.tell() > entry_end || frame_count.value() > (entry_end - reader.tell()) / 4u) {
        return Error::make(ErrorCode::InvalidFormat, "Truncated SPRT frame list");
    }

    spr.frame_tpag_indices.reserve(frame_count.value());
    for (std::uint32_t i = 0; i < frame_count.value(); ++i) {
        const auto tpag_p = reader.read_u32();
        if (!tpag_p) return tpag_p.error();
        spr.frame_tpag_indices.push_back(data.resolve_tpag(tpag_p.value()));
    }

    if (entry_end - reader.tell() < 4u) {
        return Error::make(ErrorCode::InvalidFormat, "Missing SPRT mask count");
    }
    const auto mask_count = reader.read_u32();
    if (!mask_count) return mask_count.error();
    spr.mask_count = mask_count.value();
    if (spr.mask_count != 0u) {
        // Keep the available span (including alignment) until the package layout is known.
        spr.mask_bytes = ByteSpanRef{reader.tell(), entry_end - reader.tell()};
    }
    return Status::ok_result();
}

bool parse_swf_sprite_data(
    BinaryReader& reader,
    const GameData& data,
    std::size_t entry_end,
    SwfSpriteData& out_swf) {
    if (reader.tell() + 8u > entry_end) return false;
    const auto swf_ver = reader.read_u32();
    if (!swf_ver) return false;
    out_swf.swf_version = swf_ver.value();

    // SWF v8+ (GMS 2.x) writes a TPAG pointer list before JPEGTableSize.
    if (out_swf.swf_version >= 8u) {
        const auto tcnt = reader.read_u32();
        if (!tcnt || tcnt.value() > 4096u || reader.tell() + static_cast<std::size_t>(tcnt.value()) * 4u > entry_end) {
            return false;
        }
        out_swf.tpag_indices.reserve(tcnt.value());
        for (std::uint32_t i = 0; i < tcnt.value(); ++i) {
            const auto tp = reader.read_u32();
            if (!tp) return false;
            out_swf.tpag_indices.push_back(data.resolve_tpag(tp.value()));
        }
    }

    // Align to 4 bytes before SWF blob
    if ((reader.tell() & 3u) != 0u) {
        (void)reader.skip(4u - (reader.tell() & 3u));
    }
    if (reader.tell() + 8u > entry_end) return false;

    const auto raw_jpeg = reader.read_u32();
    if (!raw_jpeg) return false;
    const std::uint32_t jpeg_size = raw_jpeg.value() & 0x7FFFFFFFu;
    out_swf.ext_version = 1u;
    if ((raw_jpeg.value() & 0x80000000u) != 0u) {
        const auto ev = reader.read_u32();
        if (!ev) return false;
        out_swf.ext_version = ev.value();
    }
    if (jpeg_size > 0u) {
        const std::size_t aligned = (static_cast<std::size_t>(jpeg_size) + 3u) & ~std::size_t{3u};
        if (reader.tell() + aligned > entry_end) return false;
        (void)reader.skip(aligned);
    }

    const auto num_dict = reader.read_u32();
    if (!num_dict || num_dict.value() > 65536u) return false;
    out_swf.dictionary.reserve(num_dict.value());

    const bool has_tpe_and_pt_colors = (out_swf.swf_version >= 8u);
    const bool has_aa = (out_swf.ext_version >= 5u);
    const bool has_line_aa = (out_swf.ext_version >= 6u);

    for (std::uint32_t di = 0; di < num_dict.value(); ++di) {
        const auto dtype = reader.read_i32();
        const auto did = reader.read_i32();
        if (!dtype || !did) return false;

        SwfDictItem item{};
        item.type = dtype.value();
        item.id = did.value();

        if (item.type == 1) { // Shape
            const auto minx = reader.read_f32();
            const auto maxx = reader.read_f32();
            const auto miny = reader.read_f32();
            const auto maxy = reader.read_f32();
            const auto nsg = reader.read_i32();
            if (!minx || !maxx || !miny || !maxy || !nsg || nsg.value() < 0 || nsg.value() > 4096) return false;
            item.min_x = minx.value();
            item.max_x = maxx.value();
            item.min_y = miny.value();
            item.max_y = maxy.value();
            item.style_groups.reserve(static_cast<std::size_t>(nsg.value()));

            for (std::int32_t sg = 0; sg < nsg.value(); ++sg) {
                const auto nf = reader.read_i32();
                const auto nl = reader.read_i32();
                const auto ns = reader.read_i32();
                if (!nf || !nl || !ns || nf.value() < 0 || nl.value() < 0 || ns.value() < 0) return false;

                SwfStyleGroup group{};
                group.fill_styles.reserve(static_cast<std::size_t>(nf.value()));
                for (std::int32_t fi = 0; fi < nf.value(); ++fi) {
                    const auto ft = reader.read_i32();
                    if (!ft) return false;
                    SwfFillStyle fs{};
                    fs.type = ft.value();
                    if (fs.type == 1) { // Solid
                        const auto col = reader.read_u32();
                        if (!col) return false;
                        fs.color = col.value();
                    } else if (fs.type == 2) { // Gradient
                        const auto gt = reader.read_i32();
                        if (!gt) return false;
                        fs.gradient_type = gt.value();
                        if (has_tpe_and_pt_colors) {
                            const auto tpe = reader.read_i32();
                            if (!tpe) return false;
                            fs.tpe_index = tpe.value();
                        }
                        for (float& m : fs.matrix) {
                            const auto mv = reader.read_f32();
                            if (!mv) return false;
                            m = mv.value();
                        }
                        const auto nr = reader.read_i32();
                        if (!nr || nr.value() < 0 || nr.value() > 256) return false;
                        fs.records.reserve(static_cast<std::size_t>(nr.value()));
                        for (std::int32_t r = 0; r < nr.value(); ++r) {
                            const auto rat = reader.read_i32();
                            const auto col = reader.read_u32();
                            if (!rat || !col) return false;
                            fs.records.push_back(SwfGradientStop{rat.value(), col.value()});
                        }
                    } else if (fs.type == 3) { // Bitmap
                        const auto bft = reader.read_i32();
                        const auto cid = reader.read_i32();
                        if (!bft || !cid) return false;
                        fs.bitmap_fill_type = bft.value();
                        fs.char_id = cid.value();
                        for (float& m : fs.matrix) {
                            const auto mv = reader.read_f32();
                            if (!mv) return false;
                            m = mv.value();
                        }
                    }
                    group.fill_styles.push_back(std::move(fs));
                }

                group.line_colors.reserve(static_cast<std::size_t>(nl.value()));
                for (std::int32_t li = 0; li < nl.value(); ++li) {
                    const auto lc = reader.read_u32();
                    if (!lc) return false;
                    group.line_colors.push_back(lc.value());
                }

                group.sub_shapes.reserve(static_cast<std::size_t>(ns.value()));
                for (std::int32_t si = 0; si < ns.value(); ++si) {
                    const auto fs0 = reader.read_i32();
                    const auto fs1 = reader.read_i32();
                    const auto ls = reader.read_i32();
                    const auto np = reader.read_i32();
                    if (!fs0 || !fs1 || !ls || !np || np.value() < 0) return false;
                    std::int32_t npc = 0;
                    if (has_tpe_and_pt_colors) {
                        const auto v = reader.read_i32();
                        if (!v || v.value() < 0) return false;
                        npc = v.value();
                    }
                    const auto nln = reader.read_i32();
                    const auto ntri = reader.read_i32();
                    const auto nlp = reader.read_i32();
                    const auto nlt = reader.read_i32();
                    if (!nln || !ntri || !nlp || !nlt || nln.value() < 0 || ntri.value() < 0 || nlp.value() < 0 || nlt.value() < 0) {
                        return false;
                    }
                    std::int32_t naal = 0, naav = 0, nlaal = 0, nlaav = 0;
                    if (has_aa) {
                        const auto a0 = reader.read_i32();
                        const auto a1 = reader.read_i32();
                        if (!a0 || !a1 || a0.value() < 0 || a1.value() < 0) return false;
                        naal = a0.value();
                        naav = a1.value();
                    }
                    if (has_line_aa) {
                        const auto a2 = reader.read_i32();
                        const auto a3 = reader.read_i32();
                        if (!a2 || !a3 || a2.value() < 0 || a3.value() < 0) return false;
                        nlaal = a2.value();
                        nlaav = a3.value();
                    }

                    SwfSubShape sub{};
                    sub.fill_style0 = fs0.value();
                    sub.fill_style1 = fs1.value();
                    sub.line_style = ls.value();

                    sub.points.resize(static_cast<std::size_t>(np.value()) * 2u);
                    for (float& v : sub.points) {
                        const auto fv = reader.read_f32();
                        if (!fv) return false;
                        v = fv.value();
                    }
                    sub.point_colors.resize(static_cast<std::size_t>(npc));
                    for (std::uint32_t& c : sub.point_colors) {
                        const auto cv = reader.read_u32();
                        if (!cv) return false;
                        c = cv.value();
                    }
                    if (nln.value() > 0 && !reader.skip(static_cast<std::size_t>(nln.value()) * 8u)) return false;

                    sub.triangles.resize(static_cast<std::size_t>(ntri.value()) * 3u);
                    for (std::uint32_t& idx : sub.triangles) {
                        const auto iv = reader.read_u32();
                        if (!iv) return false;
                        idx = iv.value();
                    }

                    sub.line_points.resize(static_cast<std::size_t>(nlp.value()) * 2u);
                    for (float& v : sub.line_points) {
                        const auto fv = reader.read_f32();
                        if (!fv) return false;
                        v = fv.value();
                    }
                    sub.line_triangles.resize(static_cast<std::size_t>(nlt.value()) * 3u);
                    for (std::uint32_t& idx : sub.line_triangles) {
                        const auto iv = reader.read_u32();
                        if (!iv) return false;
                        idx = iv.value();
                    }

                    const std::size_t aa_bytes =
                        (static_cast<std::size_t>(naal) + static_cast<std::size_t>(naav) +
                         static_cast<std::size_t>(nlaal) + static_cast<std::size_t>(nlaav)) * 8u;
                    if (aa_bytes > 0u && !reader.skip(aa_bytes)) return false;

                    group.sub_shapes.push_back(std::move(sub));
                }
                item.style_groups.push_back(std::move(group));
            }
        } else if (item.type == 2) { // Bitmap
            const auto bt = reader.read_i32();
            const auto bw = reader.read_i32();
            const auto bh = reader.read_i32();
            if (!bt || !bw || !bh) return false;
            item.bmp_type = bt.value();
            item.bmp_w = bw.value();
            item.bmp_h = bh.value();
        }
        out_swf.dictionary.push_back(std::move(item));
    }

    // Timeline
    const auto fr = reader.read_i32();
    const auto nframes = reader.read_i32();
    const auto tminx = reader.read_f32();
    const auto tmaxx = reader.read_f32();
    const auto tminy = reader.read_f32();
    const auto tmaxy = reader.read_f32();
    const auto ncm = reader.read_i32();
    const auto mw = reader.read_i32();
    const auto mh = reader.read_i32();
    if (!fr || !nframes || !tminx || !tmaxx || !tminy || !tmaxy || !ncm || !mw || !mh) return false;
    if (nframes.value() < 0 || nframes.value() > 65536) return false;

    constexpr float kTwipScale = 1.0f / 20.0f;
    out_swf.frame_rate = fr.value();
    out_swf.min_x = tminx.value() * kTwipScale;
    out_swf.max_x = tmaxx.value() * kTwipScale;
    out_swf.min_y = tminy.value() * kTwipScale;
    out_swf.max_y = tmaxy.value() * kTwipScale;
    out_swf.frames.reserve(static_cast<std::size_t>(nframes.value()));

    for (std::int32_t fi = 0; fi < nframes.value(); ++fi) {
        const auto nobj = reader.read_i32();
        const auto fminx = reader.read_f32();
        const auto fmaxx = reader.read_f32();
        const auto fminy = reader.read_f32();
        const auto fmaxy = reader.read_f32();
        if (!nobj || !fminx || !fmaxx || !fminy || !fmaxy || nobj.value() < 0 || nobj.value() > 16384) return false;

        SwfFrame frame{};
        frame.min_x = fminx.value() * kTwipScale;
        frame.max_x = fmaxx.value() * kTwipScale;
        frame.min_y = fminy.value() * kTwipScale;
        frame.max_y = fmaxy.value() * kTwipScale;
        frame.objects.reserve(static_cast<std::size_t>(nobj.value()));

        for (std::int32_t oi = 0; oi < nobj.value(); ++oi) {
            SwfFrameObject obj{};
            const auto oid = reader.read_i32();
            const auto oidx = reader.read_i32();
            const auto odep = reader.read_i32();
            const auto oclip = reader.read_i32();
            if (!oid || !oidx || !odep || !oclip) return false;
            obj.id = oid.value();
            obj.index = oidx.value();
            obj.depth = odep.value();
            obj.clip_depth = oclip.value();

            for (std::int32_t& cm : obj.col_mul) {
                const auto v = reader.read_i32();
                if (!v) return false;
                cm = v.value();
            }
            for (std::int32_t& ca : obj.col_add) {
                const auto v = reader.read_i32();
                if (!v) return false;
                ca = v.value();
            }
            // Skip object bounds (4 floats)
            if (!reader.skip(16u)) return false;
            for (float& m : obj.matrix) {
                const auto mv = reader.read_f32();
                if (!mv) return false;
                m = mv.value();
            }
            frame.objects.push_back(obj);
        }
        out_swf.frames.push_back(std::move(frame));
    }

    return true;
}

std::uint64_t mask_frame_size(std::uint32_t width, std::uint32_t height) {
    return ((static_cast<std::uint64_t>(width) + 7u) / 8u) * height;
}

Status finalize_sprite_masks(GameData& data) {
    // With no distinguishing SOND records, the SPRT payload itself can reveal the layout.
    bool cropped = data.profile.has_2024_6_layout;
    if (!cropped && data.profile.asset_era >= AssetEra::GM2023_Plus) {
        cropped = std::any_of(data.sprites.begin(), data.sprites.end(), [](const SpriteAsset& spr) {
            return spr.mask_count != 0u &&
                mask_frame_size(spr.width, spr.height) > spr.mask_bytes.size / spr.mask_count;
        });
    }
    data.profile.has_2024_6_layout = cropped;

    for (auto& spr : data.sprites) {
        if (spr.sprite_type != 0u) continue;
        spr.mask_width = spr.width;
        spr.mask_height = spr.height;
        if (cropped) {
            spr.mask_left = spr.bbox_left;
            spr.mask_top = spr.bbox_top;
            const std::int64_t width = static_cast<std::int64_t>(spr.bbox_right) - spr.bbox_left + 1;
            const std::int64_t height = static_cast<std::int64_t>(spr.bbox_bottom) - spr.bbox_top + 1;
            if (width > std::numeric_limits<std::uint32_t>::max() ||
                height > std::numeric_limits<std::uint32_t>::max()) {
                return Error::make(ErrorCode::InvalidFormat, "Invalid SPRT mask bounds");
            }
            spr.mask_width = static_cast<std::uint32_t>(std::max<std::int64_t>(0, width));
            spr.mask_height = static_cast<std::uint32_t>(std::max<std::int64_t>(0, height));
        }
        if (spr.mask_count == 0u) continue;
        const auto frame_size = mask_frame_size(spr.mask_width, spr.mask_height);
        if (frame_size > spr.mask_bytes.size / spr.mask_count) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated SPRT mask data");
        }
        spr.mask_bytes.size = static_cast<std::size_t>(frame_size) * spr.mask_count;
    }
    return Status::ok_result();
}

Result<RoomTile> read_room_tile(BinaryReader& reader) {
    RoomTile t{};
    const auto x = reader.read_i32();
    const auto y = reader.read_i32();
    const auto asset = reader.read_i32();
    const auto sx = reader.read_i32();
    const auto sy = reader.read_i32();
    const auto w = reader.read_i32();
    const auto h = reader.read_i32();
    const auto depth = reader.read_i32();
    const auto id = reader.read_u32();
    const auto scx = reader.read_f32();
    const auto scy = reader.read_f32();
    const auto col = reader.read_u32();
    if (!x || !y || !asset || !sx || !sy || !w || !h || !depth || !id || !scx || !scy || !col) {
        return Error::make(ErrorCode::InvalidFormat, "Truncated RoomTile");
    }
    t.x = x.value();
    t.y = y.value();
    t.asset_id = asset.value();
    t.src_x = sx.value();
    t.src_y = sy.value();
    t.width = w.value();
    t.height = h.value();
    t.depth = depth.value();
    t.instance_id = id.value();
    t.scale_x = scx.value();
    t.scale_y = scy.value();
    t.color = col.value();
    return t;
}

} // namespace

Status parse_chunk_sprt(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("SPRT"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.sprites.clear();
    out.sprites.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) {
            out.sprites.emplace_back();
            continue;
        }
        if (const Status s = reader.seek(ptr); !s) return s;
        const std::size_t entry_end = bounds.value().entry_end(ptr);

        SpriteAsset spr{};
        const auto name_p = reader.read_u32();
        const auto width = reader.read_u32();
        const auto height = reader.read_u32();
        const auto bleft = reader.read_i32();
        const auto bright = reader.read_i32();
        const auto bbottom = reader.read_i32();
        const auto btop = reader.read_i32();
        const auto transp = reader.read_u32();
        const auto smooth = reader.read_u32();
        const auto preload = reader.read_u32();
        const auto bmode = reader.read_u32();
        const auto colcheck = reader.read_u32();
        const auto xorig = reader.read_i32();
        const auto yorig = reader.read_i32();
        if (!name_p || !width || !height || !bleft || !bright || !bbottom || !btop ||
            !transp || !smooth || !preload || !bmode || !colcheck || !xorig || !yorig) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated SPRT header");
        }

        spr.name = out.resolve_string(name_p.value());
        spr.width = width.value();
        spr.height = height.value();
        spr.bbox_left = bleft.value();
        spr.bbox_right = bright.value();
        spr.bbox_bottom = bbottom.value();
        spr.bbox_top = btop.value();
        spr.transparent = (transp.value() != 0u);
        spr.smooth = (smooth.value() != 0u);
        spr.preload = (preload.value() != 0u);
        spr.bbox_mode = bmode.value();
        spr.sep_masks = colcheck.value();
        spr.origin_x = xorig.value();
        spr.origin_y = yorig.value();

        const std::size_t after_header = reader.tell();
        const auto sentinel = reader.read_i32();
        if (!sentinel) return sentinel.error();

        if (sentinel.value() == -1) {
            spr.is_special = true;
            const auto sver = reader.read_u32();
            const auto stype = reader.read_u32();
            if (!sver || !stype) return Error::make(ErrorCode::InvalidFormat, "Truncated special SPRT header");
            spr.special_version = sver.value();
            spr.sprite_type = stype.value();

            std::uint32_t seq_ptr = 0;
            std::uint32_t nine_ptr = 0;
            if (out.profile.is_gms2) {
                const auto speed = reader.read_f32();
                const auto speed_type = reader.read_u32();
                if (!speed || !speed_type) return Error::make(ErrorCode::InvalidFormat, "Truncated GMS2 SPRT playback fields");
                spr.playback_speed = speed.value();
                spr.playback_speed_type = speed_type.value();

                if (spr.special_version >= 2u) {
                    if (const auto sp = reader.read_u32(); sp) seq_ptr = sp.value();
                }
                if (spr.special_version >= 3u) {
                    if (const auto np = reader.read_u32(); np) nine_ptr = np.value();
                }
            }

            if (spr.sprite_type == 0u) {
                // Normal GMS2 Bitmap sprite
                const std::size_t bitmap_end =
                    (seq_ptr != 0u && seq_ptr < entry_end) ? seq_ptr :
                    ((nine_ptr != 0u && nine_ptr < entry_end) ? nine_ptr : entry_end);
                if (const Status s = read_bitmap_sprite_frames_and_masks(reader, out, spr, bitmap_end); !s) {
                    return s;
                }
            } else if (spr.sprite_type == 1u) {
                // SWF pre-tessellated vector sprite
                SwfSpriteData swf{};
                if (parse_swf_sprite_data(reader, out, entry_end, swf)) {
                    spr.swf = std::move(swf);
                }
            }

            if (nine_ptr != 0u && nine_ptr + 40u <= entry_end) {
                if (reader.seek(nine_ptr)) {
                    SpriteNineSlice ns{};
                    const auto nl = reader.read_i32();
                    const auto nt = reader.read_i32();
                    const auto nr = reader.read_i32();
                    const auto nb = reader.read_i32();
                    const auto nen = reader.read_u32();
                    if (nl && nt && nr && nb && nen) {
                        ns.left = nl.value();
                        ns.top = nt.value();
                        ns.right = nr.value();
                        ns.bottom = nb.value();
                        ns.enabled = (nen.value() != 0u);
                        for (int k = 0; k < 5; ++k) {
                            if (const auto tm = reader.read_i32(); tm) ns.tile_mode[static_cast<std::size_t>(k)] = tm.value();
                        }
                        spr.nine_slice = ns;
                    }
                }
            }
        } else {
            // Standard GMS1 bitmap sprite (rewind over frame_count).
            if (const Status s = reader.seek(after_header); !s) return s;
            if (const Status s = read_bitmap_sprite_frames_and_masks(reader, out, spr, entry_end); !s) {
                return s;
            }
        }

        out.sprites.push_back(std::move(spr));
    }

    return finalize_sprite_masks(out);
}

Status parse_chunk_bgnd(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("BGND"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.backgrounds.clear();
    out.backgrounds.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) {
            out.backgrounds.emplace_back();
            continue;
        }
        if (const Status s = reader.seek(ptr); !s) return s;
        const std::size_t entry_end = bounds.value().entry_end(ptr);

        BackgroundAsset bg{};
        const auto name_p = reader.read_u32();
        const auto transp = reader.read_u32();
        const auto smooth = reader.read_u32();
        const auto preload = reader.read_u32();
        const auto tpag_p = reader.read_u32();
        if (!name_p || !transp || !smooth || !preload || !tpag_p) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated BGND entry");
        }
        bg.name = out.resolve_string(name_p.value());
        bg.transparent = (transp.value() != 0u);
        bg.smooth = (smooth.value() != 0u);
        bg.preload = (preload.value() != 0u);
        bg.tpag_index = out.resolve_tpag(tpag_p.value());

        // GMS2 tileset extension (starts with unknown/version u32 == 2, followed by tile metrics & frame table).
        if (out.profile.is_gms2 && reader.tell() + 44u <= entry_end) {
            bg.is_tileset = true;
            const auto bg_ver = reader.read_u32();
            const auto tw = reader.read_u32();
            const auto th = reader.read_u32();
            const auto hsep = reader.read_u32();
            const auto vsep = reader.read_u32();
            const auto bx = reader.read_u32();
            const auto by = reader.read_u32();
            const auto cols = reader.read_u32();
            const auto frames = reader.read_u32();
            const auto tcount = reader.read_u32();
            if (!bg_ver || !tw || !th || !hsep || !vsep || !bx || !by || !cols || !frames || !tcount) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated GMS2 BGND tileset");
            }
            bg.tile_width = tw.value();
            bg.tile_height = th.value();
            bg.tile_hsep = hsep.value();
            bg.tile_vsep = vsep.value();
            bg.border_x = bx.value();
            bg.border_y = by.value();
            bg.tile_columns = cols.value();
            bg.frames_per_tile = frames.value();
            bg.tile_count = tcount.value();

            const std::size_t expected_ids_bytes =
                static_cast<std::size_t>(bg.tile_count) * static_cast<std::size_t>(bg.frames_per_tile) * 4u;
            const std::size_t rem = (entry_end > reader.tell()) ? (entry_end - reader.tell()) : 0u;
            // GM 2024.14+ inserts 4-byte sprite_index before 8-byte frame_length (so rem >= 12 + ids).
            if (out.profile.asset_era >= AssetEra::GM2024_Plus && rem >= 12u + expected_ids_bytes) {
                if (const auto sp = reader.read_i32(); sp) bg.sprite_index = sp.value();
            }
            if (reader.tell() + 8u <= entry_end) {
                if (const auto fl = reader.read_i64(); fl) bg.frame_length = fl.value();
            }
            if (expected_ids_bytes > 0u && reader.tell() + expected_ids_bytes <= entry_end) {
                const std::size_t id_count = expected_ids_bytes / 4u;
                bg.tile_ids.resize(id_count);
                for (std::size_t k = 0; k < id_count; ++k) {
                    if (const auto tid = reader.read_u32(); tid) bg.tile_ids[k] = tid.value();
                }
            }
        }

        out.backgrounds.push_back(std::move(bg));
    }

    return Status::ok_result();
}

Status parse_chunk_path(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("PATH"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.paths.clear();
    out.paths.reserve(ptrs.value().size());

    for (std::uint32_t ptr : ptrs.value()) {
        if (const Status s = reader.seek(ptr); !s) return s;

        PathAsset path{};
        const auto name_p = reader.read_u32();
        const auto smooth = reader.read_u32();
        const auto closed = reader.read_u32();
        const auto prec = reader.read_u32();
        const auto pcount = reader.read_u32();
        if (!name_p || !smooth || !closed || !prec || !pcount) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated PATH entry");
        }
        path.name = out.resolve_string(name_p.value());
        path.is_smooth = (smooth.value() != 0u);
        path.is_closed = (closed.value() != 0u);
        path.precision = prec.value();
        path.points.reserve(pcount.value());
        for (std::uint32_t i = 0; i < pcount.value(); ++i) {
            const auto px = reader.read_f32();
            const auto py = reader.read_f32();
            const auto ps = reader.read_f32();
            if (!px || !py || !ps) return Error::make(ErrorCode::InvalidFormat, "Truncated PATH point");
            path.points.push_back(PathPoint{px.value(), py.value(), ps.value()});
        }

        out.paths.push_back(std::move(path));
    }

    return Status::ok_result();
}

Status parse_chunk_scpt(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("SCPT"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.scripts.clear();
    out.scripts.reserve(ptrs.value().size());

    for (std::uint32_t ptr : ptrs.value()) {
        if (const Status s = reader.seek(ptr); !s) return s;

        ScriptAsset scpt{};
        const auto name_p = reader.read_u32();
        const auto raw_id = reader.read_u32();
        if (!name_p || !raw_id) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated SCPT entry");
        }
        scpt.name = out.resolve_string(name_p.value());
        if (raw_id.value() == 0xFFFFFFFFu) {
            scpt.code_id = -1;
        } else {
            scpt.is_constructor = (raw_id.value() & 0x80000000u) != 0u;
            scpt.code_id = static_cast<std::int32_t>(raw_id.value() & 0x7FFFFFFFu);
        }
        out.scripts.push_back(std::move(scpt));
    }

    return Status::ok_result();
}

Status parse_chunk_tmln(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("TMLN"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.timelines.clear();
    out.timelines.reserve(ptrs.value().size());

    for (std::uint32_t ptr : ptrs.value()) {
        if (const Status s = reader.seek(ptr); !s) return s;

        TimelineAsset tl{};
        const auto name_p = reader.read_u32();
        const auto mcount = reader.read_u32();
        if (!name_p || !mcount) return Error::make(ErrorCode::InvalidFormat, "Truncated TMLN entry");
        tl.name = out.resolve_string(name_p.value());

        std::vector<std::pair<std::uint32_t, std::uint32_t>> moment_refs;
        moment_refs.reserve(mcount.value());
        for (std::uint32_t i = 0; i < mcount.value(); ++i) {
            const auto step = reader.read_u32();
            const auto ev_ptr = reader.read_u32();
            if (!step || !ev_ptr) return Error::make(ErrorCode::InvalidFormat, "Truncated TMLN moment ref");
            moment_refs.emplace_back(step.value(), ev_ptr.value());
        }

        tl.moments.reserve(moment_refs.size());
        for (const auto& [step, ev_ptr] : moment_refs) {
            if (const Status s = reader.seek(ev_ptr); !s) return s;
            TimelineMoment mom{};
            mom.step = step;
            if (const Status s = read_event_action_list(reader, out, mom.actions); !s) {
                return s;
            }
            tl.moments.push_back(std::move(mom));
        }

        out.timelines.push_back(std::move(tl));
    }

    return Status::ok_result();
}

Status parse_chunk_objt(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("OBJT"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    // Detect WAD 8 (omits friction/awake/kinematic) and GM 2022.5+ (inserts managed after visible)
    // using the exact event-pointer-table invariant on the first non-null object.
    bool has_physics_v9 = (out.profile.wad_version >= 9u);
    bool has_managed_field = false;

    for (std::uint32_t p0 : bounds.value().pointers) {
        if (p0 == 0u) continue;
        const std::size_t e0 = bounds.value().entry_end(p0);
        auto check_layout = [&](bool with_managed, bool with_v9) -> bool {
            BinaryReader probe(iff.raw());
            const std::size_t vc_off = p0 + (with_managed ? 68u : 64u);
            const std::size_t after_vc = with_v9 ? 16u : 4u;
            if (vc_off + after_vc + 8u > e0 || !probe.seek(vc_off)) return false;
            const auto vcount = probe.read_u32();
            if (!vcount || vcount.value() > 1024u) return false;
            const std::size_t ev_list_off = vc_off + after_vc + static_cast<std::size_t>(vcount.value()) * 8u;
            if (ev_list_off + 8u > e0 || !probe.seek(ev_list_off)) return false;
            const auto ev_cnt = probe.read_u32();
            if (!ev_cnt || ev_cnt.value() < 12u || ev_cnt.value() > 15u) return false;
            const auto first_ev_ptr = probe.read_u32();
            const std::size_t expected = ev_list_off + 4u + static_cast<std::size_t>(ev_cnt.value()) * 4u;
            return first_ev_ptr && static_cast<std::size_t>(first_ev_ptr.value()) == expected;
        };
        if (check_layout(true, true)) {
            has_managed_field = true;
            has_physics_v9 = true;
        } else if (check_layout(false, true)) {
            has_managed_field = false;
            has_physics_v9 = true;
        } else if (check_layout(false, false)) {
            has_managed_field = false;
            has_physics_v9 = false;
        }
        break;
    }

    out.objects.clear();
    out.objects.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) {
            out.objects.emplace_back();
            continue;
        }
        if (const Status s = reader.seek(ptr); !s) return s;

        ObjectAsset obj{};
        const auto name_p = reader.read_u32();
        const auto spr_idx = reader.read_i32();
        const auto vis = reader.read_u32();
        if (!name_p || !spr_idx || !vis) return Error::make(ErrorCode::InvalidFormat, "Truncated OBJT header");
        obj.name = out.resolve_string(name_p.value());
        obj.sprite_index = spr_idx.value();
        obj.visible = (vis.value() != 0u);

        if (has_managed_field) {
            const auto mng = reader.read_u32();
            if (!mng) return mng.error();
            obj.managed = (mng.value() != 0u);
        }

        const auto solid = reader.read_u32();
        const auto depth = reader.read_i32();
        const auto persist = reader.read_u32();
        const auto parent = reader.read_i32();
        const auto mask = reader.read_i32();
        const auto phy = reader.read_u32();
        const auto phy_sens = reader.read_u32();
        const auto phy_shape = reader.read_u32();
        const auto phy_dens = reader.read_f32();
        const auto phy_rest = reader.read_f32();
        const auto phy_grp = reader.read_u32();
        const auto phy_ldamp = reader.read_f32();
        const auto phy_adamp = reader.read_f32();
        const auto phy_vcount = reader.read_u32();
        if (!solid || !depth || !persist || !parent || !mask || !phy || !phy_sens || !phy_shape ||
            !phy_dens || !phy_rest || !phy_grp || !phy_ldamp || !phy_adamp || !phy_vcount) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated OBJT properties");
        }

        obj.solid = (solid.value() != 0u);
        obj.depth = depth.value();
        obj.persistent = (persist.value() != 0u);
        obj.parent_id = parent.value();
        obj.mask_index = mask.value();
        obj.physics_enabled = (phy.value() != 0u);
        obj.physics_sensor = (phy_sens.value() != 0u);
        obj.physics_shape = phy_shape.value();
        obj.physics_density = phy_dens.value();
        obj.physics_restitution = phy_rest.value();
        obj.physics_group = phy_grp.value();
        obj.physics_linear_damping = phy_ldamp.value();
        obj.physics_angular_damping = phy_adamp.value();

        if (has_physics_v9) {
            const auto phy_fric = reader.read_f32();
            const auto phy_awake = reader.read_u32();
            const auto phy_kin = reader.read_u32();
            if (!phy_fric || !phy_awake || !phy_kin) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated OBJT v9 physics properties");
            }
            obj.physics_friction = phy_fric.value();
            obj.physics_awake = (phy_awake.value() != 0u);
            obj.physics_kinematic = (phy_kin.value() != 0u);
        }

        if (static_cast<std::size_t>(phy_vcount.value()) * 8u > reader.remaining()) {
            return Error::make(ErrorCode::OutOfBounds, "OBJT physics vertex count exceeds buffer");
        }
        obj.physics_vertices.reserve(phy_vcount.value());
        for (std::uint32_t v = 0; v < phy_vcount.value(); ++v) {
            const auto vx = reader.read_f32();
            const auto vy = reader.read_f32();
            if (!vx || !vy) return Error::make(ErrorCode::InvalidFormat, "Truncated OBJT physics vertex");
            obj.physics_vertices.push_back(Vec2f{vx.value(), vy.value()});
        }

        const auto event_type_ptrs = read_pointer_list(reader);
        if (!event_type_ptrs) return event_type_ptrs.error();

        obj.events.resize(event_type_ptrs.value().size());
        for (std::size_t et = 0; et < event_type_ptrs.value().size(); ++et) {
            if (const Status s = reader.seek(event_type_ptrs.value()[et]); !s) return s;
            const auto sub_ptrs = read_pointer_list(reader);
            if (!sub_ptrs) return sub_ptrs.error();

            obj.events[et].reserve(sub_ptrs.value().size());
            for (std::uint32_t sp : sub_ptrs.value()) {
                if (const Status s = reader.seek(sp); !s) return s;
                const auto subtype = reader.read_u32();
                if (!subtype) return subtype.error();
                EventEntry entry{};
                entry.subtype = subtype.value();
                if (const Status s = read_event_action_list(reader, out, entry.actions); !s) {
                    return s;
                }
                obj.events[et].push_back(std::move(entry));
            }
        }

        out.objects.push_back(std::move(obj));
    }

    return Status::ok_result();
}

namespace {

Status parse_room_tile_layer_data(
    BinaryReader& reader,
    std::size_t layer_end,
    std::uint32_t map_w,
    std::uint32_t map_h,
    bool compressed_tiles,
    std::vector<std::uint32_t>& out_tiles) {
    const std::size_t total = static_cast<std::size_t>(map_w) * static_cast<std::size_t>(map_h);
    if (total == 0u) {
        return Status::ok_result();
    }

    const std::size_t rem = (layer_end > reader.tell()) ? (layer_end - reader.tell()) : 0u;
    const bool use_rle = compressed_tiles || (rem < total * 4u);

    out_tiles.clear();
    out_tiles.reserve(total);

    if (!use_rle) {
        for (std::size_t i = 0; i < total; ++i) {
            const auto tile = reader.read_u32();
            if (!tile) return tile.error();
            out_tiles.push_back(tile.value());
        }
        return Status::ok_result();
    }

    // GM 2024.2+ RLE tilemap encoding (see WADSaver.cs lines 3750-3801)
    while (out_tiles.size() < total && reader.tell() < layer_end) {
        const auto ctrl = reader.read_u8();
        if (!ctrl) break;
        const std::uint8_t b = ctrl.value();
        if ((b & 0x80u) != 0u) {
            const std::size_t run = static_cast<std::size_t>(b & 0x7Fu) + 1u;
            const auto val = reader.read_u32();
            if (!val) return val.error();
            for (std::size_t k = 0; k < run && out_tiles.size() < total; ++k) {
                out_tiles.push_back(val.value());
            }
        } else {
            const std::size_t lit = static_cast<std::size_t>(b);
            for (std::size_t k = 0; k < lit && out_tiles.size() < total; ++k) {
                const auto val = reader.read_u32();
                if (!val) return val.error();
                out_tiles.push_back(val.value());
            }
        }
    }

    return Status::ok_result();
}

} // namespace

Status parse_chunk_room(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("ROOM"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.rooms.clear();
    out.rooms.reserve(bounds.value().pointers.size());

    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) {
            out.rooms.emplace_back();
            continue;
        }
        if (const Status s = reader.seek(ptr); !s) return s;
        const std::size_t room_end = bounds.value().entry_end(ptr);

        RoomAsset room{};
        const auto name_p = reader.read_u32();
        const auto cap_p = reader.read_u32();
        const auto w = reader.read_u32();
        const auto h = reader.read_u32();
        const auto speed = reader.read_u32();
        const auto persist = reader.read_u32();
        const auto bg_col = reader.read_u32();
        const auto show_col = reader.read_u32();
        const auto cc_id = reader.read_i32();
        const auto flags = reader.read_u32();
        const auto bg_ptr = reader.read_u32();
        const auto view_ptr = reader.read_u32();
        const auto inst_ptr = reader.read_u32();
        const auto tile_ptr = reader.read_u32();
        if (!name_p || !cap_p || !w || !h || !speed || !persist || !bg_col || !show_col ||
            !cc_id || !flags || !bg_ptr || !view_ptr || !inst_ptr || !tile_ptr) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated ROOM header");
        }

        room.name = out.resolve_string(name_p.value());
        room.caption = out.resolve_string(cap_p.value());
        room.width = w.value();
        room.height = h.value();
        room.speed = speed.value();
        room.persistent = (persist.value() != 0u);
        room.bg_color = bg_col.value();
        room.draw_bg_color = (show_col.value() != 0u);
        room.creation_code_id = cc_id.value();
        room.flags = flags.value();

        // Exact ROOM header variants verified across WAD 8-17:
        // - hdr_span == 88 (GMS1):             56B fixed + 32B physics
        // - hdr_span == 92 (GMS 2.0-2.2, v2):  56B fixed + 32B physics + layers_ptr
        // - hdr_span == 96 (GMS 2.3-2023, v3): 56B fixed + 32B physics + layers_ptr + seq_ptr
        // - hdr_span == 100 (GM 2024.13+, v4): 56B fixed + creation_order_ptr + 32B physics + layers_ptr + seq_ptr
        const std::size_t hdr_span = (bg_ptr.value() > ptr) ? (bg_ptr.value() - ptr) : 88u;
        const std::uint32_t room_version = (room.flags >> 16u) & 0xFFFFu;
        std::uint32_t creation_order_ptr = 0u;
        std::uint32_t layers_ptr = 0u;
        std::uint32_t seq_ptr = 0u;
        const bool has_creation_order = (hdr_span >= 100u) || (room_version >= 4u);
        if (has_creation_order) {
            const auto order = reader.read_u32();
            if (!order) return order.error();
            creation_order_ptr = order.value();
        }

        const auto phy_world = reader.read_u32();
        const auto phy_top = reader.read_i32();
        const auto phy_left = reader.read_i32();
        const auto phy_right = reader.read_i32();
        const auto phy_bottom = reader.read_i32();
        const auto phy_gx = reader.read_f32();
        const auto phy_gy = reader.read_f32();
        const auto phy_ptm = reader.read_f32();
        if (!phy_world || !phy_top || !phy_left || !phy_right || !phy_bottom || !phy_gx || !phy_gy || !phy_ptm) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated ROOM physics header");
        }
        room.physics_world = (phy_world.value() != 0u);
        room.physics_top = phy_top.value();
        room.physics_left = phy_left.value();
        room.physics_right = phy_right.value();
        room.physics_bottom = phy_bottom.value();
        room.physics_gravity_x = phy_gx.value();
        room.physics_gravity_y = phy_gy.value();
        room.physics_pix_to_meters = phy_ptm.value();

        if (hdr_span >= 92u && reader.tell() + 4u <= bg_ptr.value()) {
            if (const auto lp = reader.read_u32(); lp) layers_ptr = lp.value();
        }
        if (hdr_span >= 96u && reader.tell() + 4u <= bg_ptr.value()) {
            if (const auto sp = reader.read_u32(); sp) seq_ptr = sp.value();
        }

        if (creation_order_ptr != 0u) {
            if (creation_order_ptr < ptr || creation_order_ptr >= room_end) {
                return Error::make(ErrorCode::InvalidFormat, "ROOM creation order points outside room");
            }
            if (const Status s = reader.seek(creation_order_ptr); !s) return s;
            const auto count = reader.read_u32();
            if (!count || reader.tell() > room_end || count.value() > (room_end - reader.tell()) / 4u) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated ROOM creation order");
            }
            room.instance_creation_order.resize(count.value());
            for (auto& instance_id : room.instance_creation_order) {
                const auto id = reader.read_i32();
                if (!id) return id.error();
                instance_id = id.value();
            }
        }

        // Backgrounds list
        if (bg_ptr.value() != 0u && bg_ptr.value() < room_end) {
            if (const Status s = reader.seek(bg_ptr.value()); !s) return s;
            const auto bg_ptrs = read_pointer_list(reader);
            if (!bg_ptrs) return bg_ptrs.error();
            room.backgrounds.reserve(bg_ptrs.value().size());
            for (std::uint32_t bp : bg_ptrs.value()) {
                if (const Status s = reader.seek(bp); !s) return s;
                RoomBackground rbg{};
                const auto en = reader.read_u32();
                const auto fg = reader.read_u32();
                const auto bid = reader.read_i32();
                const auto bx = reader.read_i32();
                const auto by = reader.read_i32();
                const auto tx = reader.read_u32();
                const auto ty = reader.read_u32();
                const auto sx = reader.read_i32();
                const auto sy = reader.read_i32();
                const auto st = reader.read_u32();
                if (!en || !fg || !bid || !bx || !by || !tx || !ty || !sx || !sy || !st) {
                    return Error::make(ErrorCode::InvalidFormat, "Truncated RoomBackground");
                }
                rbg.enabled = (en.value() != 0u);
                rbg.foreground = (fg.value() != 0u);
                rbg.background_id = bid.value();
                rbg.x = bx.value();
                rbg.y = by.value();
                rbg.tile_x = (tx.value() != 0u);
                rbg.tile_y = (ty.value() != 0u);
                rbg.speed_x = sx.value();
                rbg.speed_y = sy.value();
                rbg.stretch = (st.value() != 0u);
                room.backgrounds.push_back(rbg);
            }
        }

        // Views list
        if (view_ptr.value() != 0u && view_ptr.value() < room_end) {
            if (const Status s = reader.seek(view_ptr.value()); !s) return s;
            const auto view_ptrs = read_pointer_list(reader);
            if (!view_ptrs) return view_ptrs.error();
            room.views.reserve(view_ptrs.value().size());
            for (std::uint32_t vp : view_ptrs.value()) {
                if (const Status s = reader.seek(vp); !s) return s;
                RoomView rv{};
                const auto en = reader.read_u32();
                const auto vx = reader.read_i32();
                const auto vy = reader.read_i32();
                const auto vw = reader.read_i32();
                const auto vh = reader.read_i32();
                const auto px = reader.read_i32();
                const auto py = reader.read_i32();
                const auto pw = reader.read_i32();
                const auto ph = reader.read_i32();
                const auto bx = reader.read_u32();
                const auto by = reader.read_u32();
                const auto sx = reader.read_i32();
                const auto sy = reader.read_i32();
                const auto oid = reader.read_i32();
                if (!en || !vx || !vy || !vw || !vh || !px || !py || !pw || !ph || !bx || !by || !sx || !sy || !oid) {
                    return Error::make(ErrorCode::InvalidFormat, "Truncated RoomView");
                }
                rv.enabled = (en.value() != 0u);
                rv.view_x = vx.value();
                rv.view_y = vy.value();
                rv.view_w = vw.value();
                rv.view_h = vh.value();
                rv.port_x = px.value();
                rv.port_y = py.value();
                rv.port_w = pw.value();
                rv.port_h = ph.value();
                rv.border_x = bx.value();
                rv.border_y = by.value();
                rv.speed_x = sx.value();
                rv.speed_y = sy.value();
                rv.object_id = oid.value();
                room.views.push_back(rv);
            }
        }

        // Instances list (36B GMS1, 40B GMS2.0-2.2.1, 48B GMS2.2.2+)
        if (inst_ptr.value() != 0u && inst_ptr.value() < room_end) {
            const std::size_t inst_section_end =
                (tile_ptr.value() > inst_ptr.value() && tile_ptr.value() <= room_end) ? tile_ptr.value() : room_end;
            if (const Status s = reader.seek(inst_ptr.value()); !s) return s;
            const auto ibounds = read_pointer_list_with_bounds(reader, inst_section_end);
            if (!ibounds) return ibounds.error();

            room.instances.reserve(ibounds.value().pointers.size());
            for (std::uint32_t ip : ibounds.value().pointers) {
                if (const Status s = reader.seek(ip); !s) return s;
                const std::size_t iend = ibounds.value().entry_end(ip);
                const std::size_t isize = (iend > ip) ? (iend - ip) : 36u;

                RoomInstance ri{};
                const auto ix = reader.read_i32();
                const auto iy = reader.read_i32();
                const auto obj_id = reader.read_i32();
                const auto inst_id = reader.read_i32();
                const auto cc = reader.read_i32();
                const auto sx = reader.read_f32();
                const auto sy = reader.read_f32();
                if (!ix || !iy || !obj_id || !inst_id || !cc || !sx || !sy) {
                    return Error::make(ErrorCode::InvalidFormat, "Truncated RoomInstance");
                }
                ri.x = ix.value();
                ri.y = iy.value();
                ri.object_id = obj_id.value();
                ri.instance_id = inst_id.value();
                ri.creation_code_id = cc.value();
                ri.scale_x = sx.value();
                ri.scale_y = sy.value();

                if (isize >= 48u && out.profile.is_gms2) {
                    const auto ispd = reader.read_f32();
                    const auto iidx = reader.read_i32();
                    const auto col = reader.read_u32();
                    const auto rot = reader.read_f32();
                    const auto pre = reader.read_i32();
                    if (!ispd || !iidx || !col || !rot || !pre) {
                        return Error::make(ErrorCode::InvalidFormat, "Truncated 48-byte RoomInstance");
                    }
                    ri.image_speed = ispd.value();
                    ri.image_index = iidx.value();
                    ri.color = col.value();
                    ri.rotation = rot.value();
                    ri.pre_create_code_id = pre.value();
                } else {
                    const auto col = reader.read_u32();
                    const auto rot = reader.read_f32();
                    if (!col || !rot) return Error::make(ErrorCode::InvalidFormat, "Truncated RoomInstance tail");
                    ri.color = col.value();
                    ri.rotation = rot.value();
                    if (isize >= 40u && out.profile.is_gms2) {
                        if (const auto pre = reader.read_i32(); pre) ri.pre_create_code_id = pre.value();
                    }
                }
                room.instances.push_back(ri);
            }
        }

        // Legacy Tiles list
        if (tile_ptr.value() != 0u && tile_ptr.value() < room_end) {
            if (const Status s = reader.seek(tile_ptr.value()); !s) return s;
            const auto tile_ptrs = read_pointer_list(reader);
            if (!tile_ptrs) return tile_ptrs.error();
            room.tiles.reserve(tile_ptrs.value().size());
            for (std::uint32_t tp : tile_ptrs.value()) {
                if (const Status s = reader.seek(tp); !s) return s;
                const auto tile = read_room_tile(reader);
                if (!tile) return tile.error();
                room.tiles.push_back(tile.value());
            }
        }

        // GMS2 Layers list
        if (layers_ptr != 0u && layers_ptr < room_end) {
            const std::size_t layers_end =
                (seq_ptr > layers_ptr && seq_ptr <= room_end) ? seq_ptr : room_end;
            if (const Status s = reader.seek(layers_ptr); !s) return s;
            const auto lbounds = read_pointer_list_with_bounds(reader, layers_end);
            if (!lbounds) return lbounds.error();

            const bool has_effect_fields = out.profile.has_feds || (out.profile.asset_era >= AssetEra::GM2022_Plus);
            const bool compressed_tiles = (room.flags & 0x40000u) != 0u;

            room.layers.reserve(lbounds.value().pointers.size());
            for (std::uint32_t lp : lbounds.value().pointers) {
                if (const Status s = reader.seek(lp); !s) return s;
                const std::size_t lend = lbounds.value().entry_end(lp);

                RoomLayer layer{};
                const auto lname_p = reader.read_u32();
                const auto lid = reader.read_u32();
                const auto ltype = reader.read_u32();
                const auto ldepth = reader.read_i32();
                const auto lxoff = reader.read_f32();
                const auto lyoff = reader.read_f32();
                const auto lhspd = reader.read_f32();
                const auto lvspd = reader.read_f32();
                const auto lvis = reader.read_u32();
                if (!lname_p || !lid || !ltype || !ldepth || !lxoff || !lyoff || !lhspd || !lvspd || !lvis) {
                    return Error::make(ErrorCode::InvalidFormat, "Truncated RoomLayer header");
                }

                layer.name = out.resolve_string(lname_p.value());
                layer.id = lid.value();
                layer.type = static_cast<RoomLayerType>(ltype.value());
                layer.depth = ldepth.value();
                layer.x_offset = lxoff.value();
                layer.y_offset = lyoff.value();
                layer.h_speed = lhspd.value();
                layer.v_speed = lvspd.value();
                layer.visible = (lvis.value() != 0u);

                if (has_effect_fields && reader.tell() + 12u <= lend) {
                    const auto eff_en = reader.read_u32();
                    const auto eff_type_p = reader.read_u32();
                    const auto prop_cnt = reader.read_u32();
                    if (eff_en && eff_type_p && prop_cnt && prop_cnt.value() <= 256u &&
                        reader.tell() + static_cast<std::size_t>(prop_cnt.value()) * 12u <= lend) {
                        layer.effect_enabled = (eff_en.value() != 0u);
                        layer.effect_type = out.resolve_string(eff_type_p.value());
                        layer.effect_props.reserve(prop_cnt.value());
                        for (std::uint32_t k = 0; k < prop_cnt.value(); ++k) {
                            const auto pt = reader.read_i32();
                            const auto pn = reader.read_u32();
                            const auto pv = reader.read_u32();
                            if (!pt || !pn || !pv) break;
                            layer.effect_props.push_back(LayerEffectProperty{
                                pt.value(),
                                out.resolve_string(pn.value()),
                                out.resolve_string(pv.value()),
                            });
                        }
                    }
                }

                switch (layer.type) {
                    case RoomLayerType::Background: {
                        if (reader.tell() + 40u <= lend) {
                            const auto bv = reader.read_u32();
                            const auto bf = reader.read_u32();
                            const auto bs = reader.read_i32();
                            const auto bht = reader.read_u32();
                            const auto bvt = reader.read_u32();
                            const auto bst = reader.read_u32();
                            const auto bcol = reader.read_u32();
                            const auto bff = reader.read_f32();
                            const auto bas = reader.read_f32();
                            const auto bast = reader.read_u32();
                            if (bv && bf && bs && bht && bvt && bst && bcol && bff && bas && bast) {
                                layer.bg_visible = (bv.value() != 0u);
                                layer.bg_foreground = (bf.value() != 0u);
                                layer.bg_sprite_index = bs.value();
                                layer.bg_h_tiled = (bht.value() != 0u);
                                layer.bg_v_tiled = (bvt.value() != 0u);
                                layer.bg_stretch = (bst.value() != 0u);
                                layer.bg_color = bcol.value();
                                layer.bg_first_frame = bff.value();
                                layer.bg_anim_speed = bas.value();
                                layer.bg_anim_speed_type = bast.value();
                            }
                        }
                        break;
                    }
                    case RoomLayerType::Instance: {
                        if (reader.tell() + 4u <= lend) {
                            const auto icnt = reader.read_u32();
                            if (icnt && reader.tell() + static_cast<std::size_t>(icnt.value()) * 4u <= lend) {
                                layer.instance_ids.resize(icnt.value());
                                for (std::uint32_t k = 0; k < icnt.value(); ++k) {
                                    if (const auto iid = reader.read_i32(); iid) layer.instance_ids[k] = iid.value();
                                }
                            }
                        }
                        break;
                    }
                    case RoomLayerType::Asset: {
                        if (reader.tell() + 8u <= lend) {
                            const std::size_t asset_hdr = reader.tell();
                            const auto tiles_p = reader.read_u32();
                            const auto sprites_p = reader.read_u32();
                            std::uint32_t seqs_p = 0u;
                            std::uint32_t parts_p = 0u;
                            std::uint32_t texts_p = 0u;
                            if (tiles_p && tiles_p.value() >= asset_hdr + 8u && tiles_p.value() < lend) {
                                const std::size_t ptr_slots = (tiles_p.value() - asset_hdr) / 4u;
                                if (ptr_slots >= 3u) {
                                    if (const auto sp = reader.read_u32(); sp) seqs_p = sp.value();
                                }
                                if (ptr_slots >= 4u) {
                                    if (const auto pp = reader.read_u32(); pp) parts_p = pp.value();
                                }
                                if (ptr_slots >= 5u) {
                                    if (const auto tp = reader.read_u32(); tp) texts_p = tp.value();
                                }
                            }

                            if (tiles_p && tiles_p.value() >= lp && tiles_p.value() < lend) {
                                if (reader.seek(tiles_p.value())) {
                                    if (const auto tptrs = read_pointer_list(reader); tptrs) {
                                        for (std::uint32_t tp : tptrs.value()) {
                                            if (reader.seek(tp)) {
                                                if (const auto t = read_room_tile(reader); t) {
                                                    layer.asset_tiles.push_back(t.value());
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            if (sprites_p && sprites_p.value() >= lp && sprites_p.value() < lend) {
                                if (reader.seek(sprites_p.value())) {
                                    if (const auto sptrs = read_pointer_list(reader); sptrs) {
                                        for (std::uint32_t sp : sptrs.value()) {
                                            if (reader.seek(sp)) {
                                                LayerSpriteAsset sa{};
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
                                                    sa.name = out.resolve_string(sn.value());
                                                    sa.sprite_index = si.value();
                                                    sa.x = sx.value();
                                                    sa.y = sy.value();
                                                    sa.scale_x = scx.value();
                                                    sa.scale_y = scy.value();
                                                    sa.color = scol.value();
                                                    sa.anim_speed = saspd.value();
                                                    sa.anim_speed_type = satype.value();
                                                    sa.frame_index = sfrm.value();
                                                    sa.rotation = srot.value();
                                                    layer.asset_sprites.push_back(std::move(sa));
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            if (seqs_p >= lp && seqs_p < lend) {
                                if (reader.seek(seqs_p)) {
                                    if (const auto sqptrs = read_pointer_list(reader); sqptrs) {
                                        for (std::uint32_t sqp : sqptrs.value()) {
                                            if (reader.seek(sqp)) {
                                                LayerSequenceAsset sq{};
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
                                                    sq.name = out.resolve_string(sn.value());
                                                    sq.sequence_id = si.value();
                                                    sq.x = sx.value();
                                                    sq.y = sy.value();
                                                    sq.scale_x = scx.value();
                                                    sq.scale_y = scy.value();
                                                    sq.color = scol.value();
                                                    sq.anim_speed = saspd.value();
                                                    sq.anim_speed_type = satype.value();
                                                    sq.head_position = shp.value();
                                                    sq.rotation = srot.value();
                                                    layer.asset_sequences.push_back(std::move(sq));
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            if (parts_p >= lp && parts_p < lend) {
                                if (reader.seek(parts_p)) {
                                    if (const auto pptrs = read_pointer_list(reader); pptrs) {
                                        for (std::uint32_t pp : pptrs.value()) {
                                            if (reader.seek(pp)) {
                                                LayerParticleAsset pa{};
                                                const auto pn = reader.read_u32();
                                                const auto pid = reader.read_i32();
                                                const auto psys = reader.read_i32();
                                                const auto px = reader.read_i32();
                                                const auto py = reader.read_i32();
                                                const auto scx = reader.read_f32();
                                                const auto scy = reader.read_f32();
                                                const auto pcol = reader.read_u32();
                                                const auto prot = reader.read_f32();
                                                if (pn && pid && psys && px && py && scx && scy && pcol && prot) {
                                                    pa.name = out.resolve_string(pn.value());
                                                    pa.id = pid.value();
                                                    pa.psys_id = psys.value();
                                                    pa.x = px.value();
                                                    pa.y = py.value();
                                                    pa.scale_x = scx.value();
                                                    pa.scale_y = scy.value();
                                                    pa.color = pcol.value();
                                                    pa.rotation = prot.value();
                                                    layer.asset_particles.push_back(std::move(pa));
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            if (texts_p >= lp && texts_p < lend) {
                                if (reader.seek(texts_p)) {
                                    if (const auto txptrs = read_pointer_list(reader); txptrs) {
                                        for (std::uint32_t txp : txptrs.value()) {
                                            if (reader.seek(txp)) {
                                                LayerTextAsset ta{};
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
                                                    ta.name = out.resolve_string(tn.value());
                                                    ta.x = tx.value();
                                                    ta.y = ty.value();
                                                    ta.font_index = tf.value();
                                                    ta.scale_x = tsx.value();
                                                    ta.scale_y = tsy.value();
                                                    ta.rotation = trot.value();
                                                    ta.color = tcol.value();
                                                    ta.origin_x = tox.value();
                                                    ta.origin_y = toy.value();
                                                    ta.text = out.resolve_string(tstr.value());
                                                    ta.alignment = tal.value();
                                                    ta.char_spacing = tcs.value();
                                                    ta.line_spacing = tls.value();
                                                    ta.paragraph_spacing = tps.value();
                                                    ta.frame_w = tfw.value();
                                                    ta.frame_h = tfh.value();
                                                    ta.wrap = (twr.value() != 0);
                                                    ta.wrap_mode = twm.value();
                                                    ta.origin = tor.value();
                                                    layer.asset_texts.push_back(std::move(ta));
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        break;
                    }
                    case RoomLayerType::Tile: {
                        if (reader.tell() + 12u <= lend) {
                            const auto tbg = reader.read_i32();
                            const auto mw = reader.read_u32();
                            const auto mh = reader.read_u32();
                            if (tbg && mw && mh) {
                                layer.tile_background_id = tbg.value();
                                layer.tile_map_width = mw.value();
                                layer.tile_map_height = mh.value();
                                if (const Status s = parse_room_tile_layer_data(
                                        reader, lend, mw.value(), mh.value(), compressed_tiles, layer.tile_data);
                                    !s) {
                                    return s;
                                }
                            }
                        }
                        break;
                    }
                    case RoomLayerType::Path:
                    case RoomLayerType::Particle:
                    case RoomLayerType::Effect:
                    default:
                        break;
                }

                room.layers.push_back(std::move(layer));
            }
        }

        // GMS 2.3+ room sequences list
        if (seq_ptr != 0u && seq_ptr + 4u <= room_end) {
            if (reader.seek(seq_ptr)) {
                const auto scnt = reader.read_u32();
                if (scnt && reader.tell() + static_cast<std::size_t>(scnt.value()) * 4u <= room_end) {
                    room.sequence_ids.resize(scnt.value());
                    for (std::uint32_t k = 0; k < scnt.value(); ++k) {
                        if (const auto sid = reader.read_i32(); sid) room.sequence_ids[k] = sid.value();
                    }
                }
            }
        }

        out.rooms.push_back(std::move(room));
    }

    return Status::ok_result();
}

} // namespace gms
