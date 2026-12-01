#include "wad/wad_loader.h"

#include "core/log.h"
#include "wad/chunk_core.h"
#include "wad/chunk_media.h"
#include "wad/chunk_modern.h"
#include "wad/chunk_vm.h"
#include "wad/chunk_world.h"
#include "wad/iff_container.h"

namespace gms {

Result<GameData> load_game_data_from_bytes(
    std::vector<std::uint8_t> bytes,
    std::string_view source_name) {
    auto iff = IffContainer::parse(bytes);
    if (!iff) {
        return iff.error();
    }

    auto profile = detect_format_profile(iff.value());
    if (!profile) {
        return profile.error();
    }

    GameData out{};
    out.file_bytes = std::move(bytes);
    out.source_name = std::string(source_name);
    out.profile = profile.value();

    // Re-parse lightweight chunk view over owned file_bytes so spans remain valid.
    auto owned_iff = IffContainer::parse(out.file_bytes);
    if (!owned_iff) {
        return owned_iff.error();
    }
    const IffContainer& container = owned_iff.value();

    out.chunk_order.reserve(container.chunks().size());
    for (const ChunkSlice& ch : container.chunks()) {
        out.chunk_order.push_back(ch.id);
    }

    auto run_step = [](const char* chunk_name, Status s) -> Status {
        log_debug("wad", log_format("Parsed %s: %s", chunk_name, s ? "ok" : s.error().message.c_str()));
        if (!s) {
            return Error::make(
                s.error().code,
                log_format("[%s] %s", chunk_name, s.error().message.c_str()));
        }
        return s;
    };

    // Parse in strict dependency order:
    // 1. STRG first so all string pointers resolve via O(1) lookup.
    if (const Status s = run_step("STRG", parse_chunk_strg(container, out)); !s) return s.error();
    // 2. GEN8 & OPTN next so profile.compat & runtime metadata are complete.
    if (const Status s = run_step("GEN8", parse_chunk_gen8(container, out)); !s) return s.error();
    if (const Status s = run_step("OPTN", parse_chunk_optn(container, out)); !s) return s.error();
    // 3. TPAG before SPRT / BGND / FONT / EMBI so TPAG pointers resolve to integer indices.
    if (const Status s = run_step("TPAG", parse_chunk_tpag(container, out)); !s) return s.error();
    if (const Status s = run_step("TXTR", parse_chunk_txtr(container, out)); !s) return s.error();
    if (const Status s = run_step("EMBI", parse_chunk_embi(container, out)); !s) return s.error();
    if (const Status s = run_step("TGIN", parse_chunk_tgin(container, out)); !s) return s.error();

    // 4. Core metadata & audio / shaders / fonts.
    if (const Status s = run_step("LANG", parse_chunk_lang(container, out)); !s) return s.error();
    if (const Status s = run_step("EXTN", parse_chunk_extn(container, out)); !s) return s.error();
    if (const Status s = run_step("GLOB", parse_chunk_glob(container, out)); !s) return s.error();
    if (const Status s = run_step("GMEN", parse_chunk_gmen(container, out)); !s) return s.error();
    if (const Status s = run_step("FEAT", parse_chunk_feat(container, out)); !s) return s.error();
    if (const Status s = run_step("TAGS", parse_chunk_tags(container, out)); !s) return s.error();
    if (const Status s = run_step("AGRP", parse_chunk_agrp(container, out)); !s) return s.error();
    if (const Status s = run_step("AUDO", parse_chunk_audo(container, out)); !s) return s.error();
    if (const Status s = run_step("SOND", parse_chunk_sond(container, out)); !s) return s.error();
    if (const Status s = run_step("SHDR", parse_chunk_shdr(container, out)); !s) return s.error();
    if (const Status s = run_step("FONT", parse_chunk_font(container, out)); !s) return s.error();

    // 5. World & gameplay assets.
    if (const Status s = run_step("SPRT", parse_chunk_sprt(container, out)); !s) return s.error();
    if (const Status s = run_step("BGND", parse_chunk_bgnd(container, out)); !s) return s.error();
    if (const Status s = run_step("PATH", parse_chunk_path(container, out)); !s) return s.error();
    if (const Status s = run_step("SCPT", parse_chunk_scpt(container, out)); !s) return s.error();
    if (const Status s = run_step("TMLN", parse_chunk_tmln(container, out)); !s) return s.error();
    if (const Status s = run_step("OBJT", parse_chunk_objt(container, out)); !s) return s.error();
    if (const Status s = run_step("ROOM", parse_chunk_room(container, out)); !s) return s.error();

    // 6. Modern WAD 17 optional chunks.
    if (const Status s = run_step("FEDS", parse_chunk_feds(container, out)); !s) return s.error();
    if (const Status s = run_step("ACRV", parse_chunk_acrv(container, out)); !s) return s.error();
    if (const Status s = run_step("SEQN", parse_chunk_seqn(container, out)); !s) return s.error();
    if (const Status s = run_step("PSEM", parse_chunk_psem(container, out)); !s) return s.error();
    if (const Status s = run_step("PSYS", parse_chunk_psys(container, out)); !s) return s.error();
    if (const Status s = run_step("UILR", parse_chunk_uilr(container, out)); !s) return s.error();

    // 7. VM metadata chunks (absent on YYC packages).
    if (!out.profile.is_yyc) {
        if (const Status s = run_step("CODE", parse_chunk_code(container, out)); !s) return s.error();
        if (const Status s = run_step("VARI", parse_chunk_vari(container, out)); !s) return s.error();
        if (const Status s = run_step("FUNC", parse_chunk_func(container, out)); !s) return s.error();
    }

    return out;
}

Result<GameData> load_game_data(const VirtualFileSystem& vfs, const WadLoadOptions& options) {
    const auto main_file = vfs.locate_main_data_file();
    if (!main_file) {
        return main_file.error();
    }

    auto bytes = vfs.read_bundle_file(main_file.value());
    if (!bytes) {
        return bytes.error();
    }

    auto loaded = load_game_data_from_bytes(std::move(bytes.value()), main_file.value());
    if (!loaded) {
        return loaded.error();
    }

    GameData& data = loaded.value();

    if (options.load_options_ini) {
        const char* ini_candidates[] = {"options.ini", "assets/options.ini"};
        for (const char* cand : ini_candidates) {
            if (vfs.bundle_exists(cand)) {
                if (const auto ini_bytes = vfs.read_bundle_file(cand); ini_bytes) {
                    const std::string_view text(
                        reinterpret_cast<const char*>(ini_bytes.value().data()),
                        ini_bytes.value().size());
                    data.options_ini = OptionsIni::parse(text);
                }
                break;
            }
        }
    }

    if (options.load_external_audio_groups && data.audio_groups.size() > 1u) {
        for (std::size_t i = 1; i < data.audio_groups.size(); ++i) {
            auto& grp = data.audio_groups[i];
            std::string filename = !grp.path.empty() ? grp.path : log_format("audiogroup%zu.dat", i);
            if (!vfs.bundle_exists(filename)) {
                const std::string alt = log_format("assets/%s", filename.c_str());
                if (vfs.bundle_exists(alt)) {
                    filename = alt;
                } else {
                    continue;
                }
            }
            if (auto dat_bytes = vfs.read_bundle_file(filename); dat_bytes) {
                auto blobs = parse_audio_group_dat(dat_bytes.value());
                if (blobs) {
                    grp.external_file_bytes = std::move(dat_bytes.value());
                    grp.external_blobs = std::move(blobs.value());
                } else {
                    if (options.require_valid_audio_group_files) {
                        return Error::make(blobs.error().code, log_format("Audio group '%s': %s",
                            filename.c_str(), blobs.error().message.c_str()));
                    }
                    log_warn("wad", log_format("Failed to parse audio group '%s': %s",
                                               filename.c_str(), blobs.error().message.c_str()));
                }
            } else if (options.require_valid_audio_group_files) {
                return dat_bytes.error();
            }
        }
    }

    return loaded;
}

} // namespace gms
