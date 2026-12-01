#include "wad/chunk_core.h"

#include "core/binary_reader.h"
#include "core/log.h"

namespace gms {

Status parse_chunk_strg(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("STRG"));
    if (chunk == nullptr) {
        return Error::make(ErrorCode::InvalidFormat, "Required STRG chunk is missing");
    }

    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) {
        return s;
    }

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) {
        return ptrs.error();
    }

    out.strings.clear();
    out.strings.reserve(ptrs.value().size());
    out.str_offset_to_index.clear();
    out.str_offset_to_index.reserve(ptrs.value().size() * 2u);

    for (std::uint32_t entry_ptr : ptrs.value()) {
        if (const Status s = reader.seek(entry_ptr); !s) {
            return s;
        }
        const auto byte_len = reader.read_u32();
        if (!byte_len) {
            return byte_len.error();
        }
        const std::uint32_t chars_offset = static_cast<std::uint32_t>(reader.tell());
        const auto bytes = reader.read_bytes(byte_len.value());
        if (!bytes) {
            return bytes.error();
        }

        const std::uint32_t idx = static_cast<std::uint32_t>(out.strings.size());
        out.strings.emplace_back(
            reinterpret_cast<const char*>(bytes.value().data()),
            bytes.value().size());
        // GameMaker pointers reference the first UTF-8 character byte (entry_ptr + 4).
        out.str_offset_to_index[chars_offset] = idx;
        out.str_offset_to_index[entry_ptr] = idx;
    }

    return Status::ok_result();
}

Status parse_chunk_gen8(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("GEN8"));
    if (chunk == nullptr) {
        return Error::make(ErrorCode::InvalidFormat, "Required GEN8 chunk is missing");
    }

    BinaryReader reader(iff.raw().subspan(chunk->payload_offset, chunk->size));

    // Header word: [0]=debug_flag, [1]=wad_version, [2..3]=padding
    if (const Status s = reader.skip(4u); !s) {
        return s;
    }

    auto read_str_ptr = [&]() -> Result<std::string> {
        const auto ptr = reader.read_u32();
        if (!ptr) {
            return ptr.error();
        }
        return out.resolve_string(ptr.value());
    };

    if (const auto v = read_str_ptr(); v) out.gen8.file_name = v.value(); else return v.error();
    if (const auto v = read_str_ptr(); v) out.gen8.config_name = v.value(); else return v.error();
    if (const auto v = reader.read_i32(); v) out.gen8.last_object_id = v.value(); else return v.error();
    if (const auto v = reader.read_i32(); v) out.gen8.last_tile_id = v.value(); else return v.error();
    if (const auto v = reader.read_u32(); v) out.gen8.game_id = v.value(); else return v.error();

    // 16-byte GUID / legacy placeholder
    if (const Status s = reader.skip(16u); !s) {
        return s;
    }

    if (!out.profile.early_wad8_gen8) {
        if (const auto v = read_str_ptr(); v) out.gen8.game_name = v.value(); else return v.error();
        if (const auto v = reader.read_u32(); v) out.gen8.major = v.value(); else return v.error();
        if (const auto v = reader.read_u32(); v) out.gen8.minor = v.value(); else return v.error();
        if (const auto v = reader.read_u32(); v) out.gen8.release = v.value(); else return v.error();
        if (const auto v = reader.read_u32(); v) out.gen8.build = v.value(); else return v.error();
    }

    if (const auto v = reader.read_u32(); v) out.gen8.default_window_width = v.value(); else return v.error();
    if (const auto v = reader.read_u32(); v) out.gen8.default_window_height = v.value(); else return v.error();
    if (const auto v = reader.read_u32(); v) out.gen8.info_flags = v.value(); else return v.error();

    // The license and timestamp precede the version-dependent fields and room order.
    if (const Status s = reader.skip(20u); !s) return s;
    if (const auto v = reader.read_i64(); v) out.gen8.timestamp = v.value(); else return v.error();
    const std::uint8_t version = out.profile.wad_version;
    if (version >= 10u) {
        if (const auto v = read_str_ptr(); v) out.gen8.display_name = v.value(); else return v.error();
    }
    if (version >= 11u) {
        if (const auto v = reader.read_u64(); v) out.gen8.active_targets = v.value(); else return v.error();
    }
    if (version >= 12u) {
        if (const auto v = reader.read_u64(); v) out.gen8.function_classifications = v.value(); else return v.error();
    }
    if (version >= 13u) {
        if (const auto v = reader.read_i32(); v) out.gen8.steam_app_id = v.value(); else return v.error();
    }
    if (version >= 14u) {
        if (const auto v = reader.read_u32(); v) out.gen8.debugger_port = v.value(); else return v.error();
    }

    const auto room_count = reader.read_u32();
    if (!room_count) return room_count.error();
    if (room_count.value() > reader.remaining() / 4u) {
        return Error::make(ErrorCode::InvalidFormat, "Truncated GEN8 room order");
    }
    out.gen8.room_order.resize(room_count.value());
    for (auto& room_id : out.gen8.room_order) {
        const auto id = reader.read_i32();
        if (!id) return id.error();
        room_id = id.value();
    }

    // GMS 2.0+ footer: 5 * i64 random/obfuscated license longs (40B) + game_speed (f32) + allow_stats (u32) + GUID (16B)
    if (out.profile.major_version >= 2u && reader.remaining() >= 64u) {
        if (const Status s = reader.skip(40u); !s) return s;
        if (const auto fps = reader.read_f32(); fps) out.gen8.game_speed_fps = fps.value(); else return fps.error();
        if (const auto stats = reader.read_u32(); stats) out.gen8.allow_statistics = (stats.value() != 0u); else return stats.error();
        if (const auto guid = reader.read_bytes(16u); guid) {
            for (std::size_t i = 0; i < 16u; ++i) {
                out.gen8.game_guid[i] = guid.value()[i];
            }
        } else {
            return guid.error();
        }
    }

    return Status::ok_result();
}

Status parse_chunk_optn(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("OPTN"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) {
        return s;
    }

    const auto marker = reader.read_u32();
    if (!marker) {
        return marker.error();
    }

    if (marker.value() == 0x80000000u) {
        // OPTN v2 (WAD 14+ / GMS 1.4 & GMS 2)
        out.options.is_new_format = true;
        const auto ver = reader.read_u32();
        const auto flags = reader.read_u64();
        if (!ver || !flags) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated OPTN v2 header");
        }
        out.options.version = ver.value();
        out.options.flags = flags.value();

        // Scale/unknown (4B) + window_color (4B) + 9 reserved ints (36B)
        if (reader.tell() + 44u <= chunk_end) {
            (void)reader.skip(4u);
            if (const auto wc = reader.read_u32(); wc) out.options.window_color = wc.value();
            (void)reader.skip(36u);
        }

        if (reader.tell() + 4u <= chunk_end) {
            const auto const_count = reader.read_u32();
            if (const_count && reader.tell() + static_cast<std::size_t>(const_count.value()) * 8u <= chunk_end) {
                out.options.constants.reserve(const_count.value());
                for (std::uint32_t i = 0; i < const_count.value(); ++i) {
                    const auto k = reader.read_u32();
                    const auto v = reader.read_u32();
                    if (!k || !v) return Error::make(ErrorCode::InvalidFormat, "Truncated OPTN constant");
                    out.options.constants.push_back(OptionConstant{
                        out.resolve_string(k.value()),
                        out.resolve_string(v.value()),
                    });
                }
            }
        }

        // Propagate OPTN v2 compatibility flags into FormatProfile::compat.
        const std::uint64_t f = out.options.flags;
        auto& c = out.profile.compat;
        c.fullscreen               = (f & (1ull << 0)) != 0;
        c.interpolate_pixels       = (f & (1ull << 1)) != 0;
        c.no_border                = (f & (1ull << 3)) != 0;
        c.show_cursor              = (f & (1ull << 4)) != 0;
        c.sizeable                 = (f & (1ull << 5)) != 0;
        c.no_buttons               = (f & (1ull << 8)) != 0;
        c.screen_key               = (f & (1ull << 9)) != 0;
        c.freeze_on_lose_focus     = (f & (1ull << 15)) != 0;
        c.display_errors           = (f & (1ull << 19)) != 0;
        c.write_errors             = (f & (1ull << 20)) != 0;
        c.abort_errors             = (f & (1ull << 21)) != 0;
        c.variable_errors          = (f & (1ull << 22)) != 0;
        c.change_event_order       = (f & (1ull << 23)) != 0;
        c.collision_compatibility  = (f & (1ull << 27)) != 0;
        c.disable_sandbox          = (f & (1ull << 28)) != 0;
        c.copy_on_write_enabled    = (f & (1ull << 29)) != 0;
        c.legacy_json_parsing      = (f & (1ull << 30)) != 0;
        c.legacy_number_conversion = (f & (1ull << 31)) != 0;
        c.legacy_other_behaviour   = (f & (1ull << 32)) != 0;
        c.audio_error_behaviour    = (f & (1ull << 33)) != 0;
        c.allow_instance_change    = (f & (1ull << 34)) != 0;
        c.legacy_primitive_drawing = (f & (1ull << 35)) != 0;
        c.windows_use_raw_mouse    = (f & (1ull << 36)) != 0;
        c.disable_touchscreen      = (f & (1ull << 37)) != 0;
    } else {
        // Legacy OPTN v1 (WAD 8-13): fixed boolean/int fields followed by constant count.
        out.options.is_new_format = false;
        out.options.version = 1;
        out.profile.compat.fullscreen = (marker.value() != 0u);
        if (chunk->size >= 140u) {
            (void)reader.seek(chunk->payload_offset + 136u);
            if (const auto const_count = reader.read_u32();
                const_count && reader.tell() + static_cast<std::size_t>(const_count.value()) * 8u <= chunk_end) {
                out.options.constants.reserve(const_count.value());
                for (std::uint32_t i = 0; i < const_count.value(); ++i) {
                    const auto k = reader.read_u32();
                    const auto v = reader.read_u32();
                    if (!k || !v) break;
                    out.options.constants.push_back(OptionConstant{
                        out.resolve_string(k.value()),
                        out.resolve_string(v.value()),
                    });
                }
            }
        }
    }

    return Status::ok_result();
}

Status parse_chunk_lang(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("LANG"));
    if (chunk == nullptr || chunk->size < 12u) {
        return Status::ok_result();
    }

    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto version = reader.read_u32();
    const auto lang_count = reader.read_u32();
    const auto entry_count = reader.read_u32();
    if (!version || !lang_count || !entry_count) {
        return Error::make(ErrorCode::InvalidFormat, "Truncated LANG header");
    }

    out.languages.entry_ids.reserve(entry_count.value());
    for (std::uint32_t i = 0; i < entry_count.value(); ++i) {
        const auto p = reader.read_u32();
        if (!p) return p.error();
        out.languages.entry_ids.push_back(out.resolve_string(p.value()));
    }

    out.languages.languages.reserve(lang_count.value());
    for (std::uint32_t i = 0; i < lang_count.value(); ++i) {
        const auto lang_p = reader.read_u32();
        const auto reg_p = reader.read_u32();
        if (!lang_p || !reg_p) return Error::make(ErrorCode::InvalidFormat, "Truncated LANG entry");
        LanguageEntry entry{};
        entry.language = out.resolve_string(lang_p.value());
        entry.region = out.resolve_string(reg_p.value());
        entry.texts.reserve(entry_count.value());
        for (std::uint32_t j = 0; j < entry_count.value(); ++j) {
            const auto tp = reader.read_u32();
            if (!tp) return tp.error();
            entry.texts.push_back(out.resolve_string(tp.value()));
        }
        out.languages.languages.push_back(std::move(entry));
    }

    return Status::ok_result();
}

Status parse_chunk_extn(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("EXTN"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto bounds = read_pointer_list_with_bounds(reader, chunk_end);
    if (!bounds) return bounds.error();

    out.extensions.reserve(bounds.value().pointers.size());
    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) continue;
        const std::size_t entry_end = bounds.value().entry_end(ptr);
        if (const Status s = reader.seek(ptr); !s) return s;

        ExtensionAsset ext{};
        const auto folder_p = reader.read_u32();
        const auto name_p = reader.read_u32();
        if (!folder_p || !name_p) return Error::make(ErrorCode::InvalidFormat, "Truncated EXTN entry");
        ext.folder_name = out.resolve_string(folder_p.value());
        ext.name = out.resolve_string(name_p.value());

        // WAD 17 GM 2023+ adds version string before class_name and indirect file/option list pointers.
        if (out.profile.asset_era >= AssetEra::GM2023_Plus && reader.tell() + 16u <= entry_end) {
            const auto ver_p = reader.read_u32();
            const auto cls_p = reader.read_u32();
            const auto files_ptr = reader.read_u32();
            (void)reader.read_u32(); // options_ptr
            if (ver_p) ext.version = out.resolve_string(ver_p.value());
            if (cls_p) ext.class_name = out.resolve_string(cls_p.value());
            if (files_ptr && files_ptr.value() != 0u && files_ptr.value() < chunk_end) {
                (void)reader.seek(files_ptr.value());
            } else {
                out.extensions.push_back(std::move(ext));
                continue;
            }
        } else if (reader.tell() + 4u <= entry_end) {
            const auto cls_p = reader.read_u32();
            if (cls_p) ext.class_name = out.resolve_string(cls_p.value());
        }

        if (reader.tell() + 4u <= entry_end) {
            const auto file_ptrs = read_pointer_list(reader);
            if (file_ptrs) {
                for (std::uint32_t fp : file_ptrs.value()) {
                    if (fp == 0u || fp >= chunk_end) continue;
                    if (const Status s = reader.seek(fp); !s) return s;
                    ExtensionFile ef{};
                    const auto fname = reader.read_u32();
                    const auto clean = reader.read_u32();
                    const auto init = reader.read_u32();
                    const auto kind = reader.read_u32();
                    if (!fname || !clean || !init || !kind) break;
                    ef.filename = out.resolve_string(fname.value());
                    ef.cleanup_script = out.resolve_string(clean.value());
                    ef.init_script = out.resolve_string(init.value());
                    ef.kind = kind.value();

                    const auto fn_ptrs = read_pointer_list(reader);
                    if (fn_ptrs) {
                        for (std::uint32_t fnp : fn_ptrs.value()) {
                            if (fnp == 0u || fnp >= chunk_end) continue;
                            if (const Status s = reader.seek(fnp); !s) return s;
                            ExtensionFunction fn{};
                            const auto n_p = reader.read_u32();
                            const auto id = reader.read_u32();
                            const auto fk = reader.read_u32();
                            const auto ret = reader.read_u32();
                            const auto extn_p = reader.read_u32();
                            const auto argc = reader.read_u32();
                            if (!n_p || !id || !fk || !ret || !extn_p || !argc) break;
                            fn.name = out.resolve_string(n_p.value());
                            fn.id = id.value();
                            fn.kind = fk.value();
                            fn.return_type = ret.value();
                            fn.ext_name = out.resolve_string(extn_p.value());
                            if (argc.value() <= 64u) {
                                fn.arg_types.reserve(argc.value());
                                for (std::uint32_t a = 0; a < argc.value(); ++a) {
                                    const auto at = reader.read_u32();
                                    if (!at) break;
                                    fn.arg_types.push_back(at.value());
                                }
                            }
                            ef.functions.push_back(std::move(fn));
                        }
                    }
                    ext.files.push_back(std::move(ef));
                }
            }
        }

        out.extensions.push_back(std::move(ext));
    }

    return Status::ok_result();
}

namespace {

Status parse_i32_list_chunk(const IffContainer& iff, FourCC id, std::vector<std::int32_t>& dst) {
    const ChunkSlice* chunk = iff.find_chunk(id);
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto count = reader.read_u32();
    if (!count) return count.error();
    if (static_cast<std::size_t>(count.value()) * 4u > chunk->size - 4u) {
        return Error::make(ErrorCode::OutOfBounds, "Integer list chunk count exceeds chunk size");
    }
    dst.resize(count.value());
    for (std::uint32_t i = 0; i < count.value(); ++i) {
        const auto v = reader.read_i32();
        if (!v) return v.error();
        dst[i] = v.value();
    }
    return Status::ok_result();
}

} // namespace

Status parse_chunk_glob(const IffContainer& iff, GameData& out) {
    return parse_i32_list_chunk(iff, FourCC::from("GLOB"), out.global_init_scripts);
}

Status parse_chunk_gmen(const IffContainer& iff, GameData& out) {
    return parse_i32_list_chunk(iff, FourCC::from("GMEN"), out.game_end_scripts);
}

Status parse_chunk_feat(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("FEAT"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();
    out.feature_flags.reserve(ptrs.value().size());
    for (std::uint32_t p : ptrs.value()) {
        out.feature_flags.push_back(out.resolve_string(p));
    }
    return Status::ok_result();
}

Status parse_chunk_tags(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("TAGS"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }
    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto ver = reader.read_u32();
    if (!ver) return ver.error();
    const auto tag_ptrs = read_pointer_list(reader);
    if (!tag_ptrs) return tag_ptrs.error();
    out.tags.clear();
    out.tags.reserve(tag_ptrs.value().size());
    for (std::uint32_t p : tag_ptrs.value()) {
        out.tags.push_back(out.resolve_string(p));
    }

    out.asset_tags.clear();
    if (reader.tell() + 4u <= chunk_end) {
        const auto entry_ptrs = read_pointer_list(reader);
        if (entry_ptrs) {
            for (std::uint32_t ptr : entry_ptrs.value()) {
                if (ptr == 0u || ptr + 8u > chunk_end) continue;
                if (!reader.seek(ptr)) continue;
                const auto asset_key = reader.read_u32();
                const auto count = reader.read_u32();
                if (!asset_key || !count) continue;
                if (reader.tell() + static_cast<std::size_t>(count.value()) * 4u > chunk_end) continue;
                std::vector<std::string> list;
                list.reserve(count.value());
                for (std::uint32_t i = 0; i < count.value(); ++i) {
                    const auto sp = reader.read_u32();
                    if (!sp) break;
                    list.push_back(out.resolve_string(sp.value()));
                }
                out.asset_tags[asset_key.value()] = std::move(list);
            }
        }
    }
    return Status::ok_result();
}

Status parse_chunk_embi(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("EMBI"));
    if (chunk == nullptr || chunk->size < 8u) {
        return Status::ok_result();
    }
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;
    const auto ver = reader.read_u32();
    const auto count = reader.read_u32();
    if (!ver || !count) return Error::make(ErrorCode::InvalidFormat, "Truncated EMBI header");
    out.embedded_images.reserve(count.value());
    for (std::uint32_t i = 0; i < count.value(); ++i) {
        const auto name_p = reader.read_u32();
        const auto tpag_p = reader.read_u32();
        if (!name_p || !tpag_p) return Error::make(ErrorCode::InvalidFormat, "Truncated EMBI entry");
        out.embedded_images.push_back(EmbeddedImage{
            out.resolve_string(name_p.value()),
            out.resolve_tpag(tpag_p.value()),
        });
    }
    return Status::ok_result();
}

Status parse_chunk_tgin(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("TGIN"));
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

    auto read_int_array = [&](std::uint32_t ptr, std::vector<std::int32_t>& dst) {
        if (ptr == 0u || ptr >= chunk_end) return;
        if (!reader.seek(ptr)) return;
        const auto cnt = reader.read_u32();
        if (!cnt || reader.tell() + static_cast<std::size_t>(cnt.value()) * 4u > chunk_end) return;
        dst.resize(cnt.value());
        for (std::uint32_t k = 0; k < cnt.value(); ++k) {
            if (const auto v = reader.read_i32(); v) dst[k] = v.value();
        }
    };

    out.texture_groups.reserve(bounds.value().pointers.size());
    for (std::uint32_t ptr : bounds.value().pointers) {
        if (ptr == 0u) continue;
        if (const Status s = reader.seek(ptr); !s) return s;

        TextureGroupInfo tg{};
        const auto name_p = reader.read_u32();
        if (!name_p) return name_p.error();
        tg.name = out.resolve_string(name_p.value());

        // GM 2022.9+ (FEAT / 2022.9) inserts directory, extension, load_type before the 4 sub-list pointers.
        if (out.profile.has_feat || out.profile.asset_era >= AssetEra::GM2023_Plus) {
            const auto dir_p = reader.read_u32();
            const auto ext_p = reader.read_u32();
            const auto load_t = reader.read_u32();
            if (dir_p) tg.directory = out.resolve_string(dir_p.value());
            if (ext_p) tg.extension = out.resolve_string(ext_p.value());
            if (load_t) tg.load_type = load_t.value();
        }

        const auto p_tex = reader.read_u32();
        const auto p_spr = reader.read_u32();
        const auto p_fnt = reader.read_u32();
        const auto p_bg = reader.read_u32();
        if (p_tex) read_int_array(p_tex.value(), tg.texture_page_ids);
        if (p_spr) read_int_array(p_spr.value(), tg.sprite_ids);
        if (p_fnt) read_int_array(p_fnt.value(), tg.font_ids);
        if (p_bg)  read_int_array(p_bg.value(), tg.tileset_ids);

        out.texture_groups.push_back(std::move(tg));
    }

    return Status::ok_result();
}

} // namespace gms
