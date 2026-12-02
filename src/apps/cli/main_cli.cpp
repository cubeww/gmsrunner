#include "audio/audio_engine.h"
#include "core/log.h"
#include "platform/vfs.h"
#include "runtime/game_runtime.h"
#include "runtime/input_state.h"
#include "vm/bytecode_linker.h"
#include "vm/disassembler.h"
#include "vm/vm.h"
#include "wad/image_decoder.h"
#include "wad/wad_loader.h"

#include <bzlib.h>
#include <miniz.h>
#include <yyjson.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace {

void print_usage() {
    std::printf(
        "gmsrunner-cli - GameMaker Studio package inspector and headless runner\n"
        "\n"
        "Usage:\n"
        "  gmsrunner-cli info\n"
        "  gmsrunner-cli inspect <path-to-bundle-or-data-file> [--verify | --decode-textures]\n"
        "  gmsrunner-cli inspect-manifest <path-to-manifest.json> [--verify | --decode-textures]\n"
        "  gmsrunner-cli link-manifest <path-to-manifest.json>\n"
        "  gmsrunner-cli disasm <path-to-bundle-or-data-file> [code-name-or-index]\n"
        "  gmsrunner-cli run <path-to-bundle-or-data-file> [--headless] [--frames N] [--replay <gameplay.json>] [--allow-native-extensions] [--print-room]\n");
}

int cmd_info() {
    std::printf("gmsrunner 0.1.0\n");
    std::printf("  miniz:  %s\n", MZ_VERSION);
    std::printf("  bzip2:  %s\n", BZ2_bzlibVersion());
    std::printf("  yyjson: %s\n", YYJSON_VERSION_STRING);
    return 0;
}

bool verify_textures(const gms::GameData& data, std::size_t& decoded_count, std::string& first_error) {
    decoded_count = 0;
    for (std::size_t i = 0; i < data.textures.size(); ++i) {
        const auto& tex = data.textures[i];
        if (tex.format == gms::TextureFormat::External) {
            continue;
        }
        const auto img = gms::decode_texture_image(data.slice(tex.blob));
        if (!img) {
            first_error = gms::log_format(
                "TXTR[%zu] (%s, offset=0x%zx, size=%zu) decode failed: %s",
                i,
                gms::texture_format_name(tex.format),
                tex.blob.offset,
                tex.blob.size,
                img.error().message.c_str());
            return false;
        }
        ++decoded_count;
    }
    return true;
}

enum class Verification { None, Textures, All };

struct DecodeCounts {
    std::size_t textures = 0;
    std::size_t audio = 0;
};

gms::Result<DecodeCounts> verify_resources(const gms::GameData& data, Verification mode) {
    DecodeCounts counts{};
    std::string error;
    if (mode != Verification::None && !verify_textures(data, counts.textures, error)) {
        return gms::Error::make(gms::ErrorCode::InvalidFormat, std::move(error));
    }
    if (mode == Verification::All) {
        const auto audio = gms::verify_embedded_audio(data);
        if (!audio) return audio.error();
        counts.audio = audio.value();
    }
    return counts;
}

int cmd_inspect(std::string_view path, Verification mode) {
    using namespace gms;

    VirtualFileSystem vfs;
    if (const Status s = vfs.mount_bundle(path_from_utf8(path)); !s) {
        log_error("cli", s.error().message);
        return 1;
    }

    const auto loaded = load_game_data(vfs, {.require_valid_audio_group_files = mode == Verification::All});
    if (!loaded) {
        log_error("cli", loaded.error().message);
        return 1;
    }

    const GameData& data = loaded.value();
    std::printf("Source:  %s (%zu bytes)\n", data.source_name.c_str(), data.file_bytes.size());
    std::printf("Profile: %s\n", data.profile.summary().c_str());
    std::printf("Game:    %s (display: '%s', window: %ux%u, fps: %.1f)\n",
                data.gen8.game_name.c_str(),
                data.gen8.display_name.c_str(),
                data.gen8.default_window_width,
                data.gen8.default_window_height,
                data.gen8.game_speed_fps);
    std::printf("Chunks (%zu):", data.chunk_order.size());
    for (const FourCC& cc : data.chunk_order) {
        std::printf(" %.4s", cc.chars.data());
    }
    std::printf("\n");

    std::printf(
        "Assets:  STRG=%zu TPAG=%zu TXTR=%zu SPRT=%zu BGND=%zu PATH=%zu SCPT=%zu SHDR=%zu FONT=%zu TMLN=%zu OBJT=%zu ROOM=%zu\n",
        data.strings.size(),
        data.tpag_items.size(),
        data.textures.size(),
        data.sprites.size(),
        data.backgrounds.size(),
        data.paths.size(),
        data.scripts.size(),
        data.shaders.size(),
        data.fonts.size(),
        data.timelines.size(),
        data.objects.size(),
        data.rooms.size());

    std::printf(
        "Audio:   SOND=%zu AGRP=%zu AUDO=%zu",
        data.sounds.size(),
        data.audio_groups.size(),
        data.audio_blobs.size());
    std::size_t ext_audio_blobs = 0;
    for (const auto& grp : data.audio_groups) {
        ext_audio_blobs += grp.external_blobs.size();
    }
    if (ext_audio_blobs > 0) {
        std::printf(" (+%zu external group blobs)", ext_audio_blobs);
    }
    std::printf("\n");

    if (data.profile.is_yyc) {
        std::printf("VM:      YYC native build (no CODE/VARI/FUNC bytecode)\n");
    } else {
        std::printf(
            "VM:      CODE=%zu VARI=%zu FUNC=%zu CodeLocals=%zu\n",
            data.code_entries.size(),
            data.variables.size(),
            data.functions.size(),
            data.code_locals.size());
    }

    if (!data.feature_flags.empty() || !data.extensions.empty() || !data.ps_emitters.empty() || !data.sequences.empty()) {
        std::printf(
            "Extras:  EXTN=%zu FEAT=%zu FEDS=%zu ACRV=%zu SEQN=%zu PSEM=%zu PSYS=%zu UILR=%zu TAGS=%zu\n",
            data.extensions.size(),
            data.feature_flags.size(),
            data.filter_effect_defs.size(),
            data.anim_curves.size(),
            data.sequences.size(),
            data.ps_emitters.size(),
            data.ps_systems.size(),
            data.ui_layers.size(),
            data.tags.size());
    }

    if (mode != Verification::None) {
        const auto verified = verify_resources(data, mode);
        if (!verified) {
            log_error("cli", verified.error().message);
            return 1;
        }
        std::printf("Embedded textures decoded: %zu\n", verified.value().textures);
        if (mode == Verification::All) {
            std::printf("Embedded audio blobs decoded: %zu\n", verified.value().audio);
        }
    }

    return 0;
}

int cmd_inspect_manifest(std::string_view manifest_path_sv, Verification mode) {
    using namespace gms;

    const std::filesystem::path manifest_path = path_from_utf8(manifest_path_sv);
    const std::filesystem::path base_dir = manifest_path.parent_path();

    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_file(path_to_utf8(manifest_path).c_str(), 0, nullptr, &err);
    if (doc == nullptr) {
        log_error("cli", log_format("Failed to read manifest '%s': %s", manifest_path.string().c_str(), err.msg));
        return 1;
    }

    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* samples = yyjson_obj_get(root, "samples");
    if (!yyjson_is_arr(samples)) {
        yyjson_doc_free(doc);
        log_error("cli", "Manifest JSON missing 'samples' array");
        return 1;
    }

    std::size_t total = 0;
    std::size_t passed = 0;
    std::size_t yyc_count = 0;
    std::size_t total_textures_decoded = 0;
    std::size_t total_audio_blobs = 0;
    std::size_t total_audio_decoded = 0;
    std::size_t total_shaders = 0;

    std::size_t idx = 0;
    std::size_t max_idx = 0;
    yyjson_val* item = nullptr;
    yyjson_arr_foreach(samples, idx, max_idx, item) {
        ++total;
        const char* title = yyjson_get_str(yyjson_obj_get(item, "title"));
        const char* data_file = yyjson_get_str(yyjson_obj_get(item, "data_file"));
        const std::uint64_t expected_wad = yyjson_get_uint(yyjson_obj_get(item, "wad"));
        const std::uint64_t expected_rooms = yyjson_get_uint(yyjson_obj_get(item, "rooms"));
        const std::uint64_t expected_code = yyjson_get_uint(yyjson_obj_get(item, "code_entries"));
        yyjson_val* expected_chunks = yyjson_obj_get(item, "observed_chunks");
        const std::size_t expected_chunk_count = yyjson_is_arr(expected_chunks) ? yyjson_arr_size(expected_chunks) : 0u;

        if (!title || !data_file || !yyjson_is_arr(expected_chunks)) {
            log_error("manifest", log_format("Entry %zu requires title, data_file and observed_chunks", idx));
            continue;
        }
        const std::filesystem::path full_path = base_dir / path_from_utf8(data_file);

        VirtualFileSystem vfs;
        if (const Status s = vfs.mount_bundle(full_path); !s) {
            log_error("manifest", log_format("[FAIL] WAD %llu %s: mount failed: %s",
                                             static_cast<unsigned long long>(expected_wad), title, s.error().message.c_str()));
            continue;
        }

        const auto loaded = load_game_data(vfs, {.require_valid_audio_group_files = mode == Verification::All});
        if (!loaded) {
            log_error("manifest", log_format("[FAIL] WAD %llu %s: load failed: %s",
                                             static_cast<unsigned long long>(expected_wad), title, loaded.error().message.c_str()));
            continue;
        }

        const GameData& gd = loaded.value();
        bool ok = true;
        std::string mismatch;

        if (gd.profile.wad_version != expected_wad) {
            ok = false;
            mismatch = log_format("WAD mismatch (got %u, expected %llu)",
                                  gd.profile.wad_version, static_cast<unsigned long long>(expected_wad));
        } else if (gd.chunk_order.size() != expected_chunk_count) {
            ok = false;
            mismatch = log_format("Chunk count mismatch (got %zu, expected %zu)",
                                  gd.chunk_order.size(), expected_chunk_count);
        } else if (gd.rooms.size() != expected_rooms) {
            ok = false;
            mismatch = log_format("Room count mismatch (got %zu, expected %llu)",
                                  gd.rooms.size(), static_cast<unsigned long long>(expected_rooms));
        } else if (gd.code_entries.size() != expected_code) {
            ok = false;
            mismatch = log_format("CODE count mismatch (got %zu, expected %llu)",
                                  gd.code_entries.size(), static_cast<unsigned long long>(expected_code));
        }
        for (std::size_t i = 0; ok && i < expected_chunk_count; ++i) {
            const char* expected = yyjson_get_str(yyjson_arr_get(expected_chunks, i));
            if (!expected || gd.chunk_order[i].as_view() != expected) {
                ok = false;
                mismatch = log_format("Chunk %zu mismatch (got %.4s, expected %s)",
                                      i, gd.chunk_order[i].chars.data(), expected ? expected : "<invalid>");
            }
        }
        if (ok) {
            const auto verified = verify_resources(gd, mode);
            if (!verified) {
                ok = false;
                mismatch = verified.error().message;
            } else {
                total_textures_decoded += verified.value().textures;
                total_audio_decoded += verified.value().audio;
            }
        }

        if (!ok) {
            log_error("manifest", log_format("[FAIL] WAD %llu %s: %s",
                                             static_cast<unsigned long long>(expected_wad), title, mismatch.c_str()));
            continue;
        }

        ++passed;
        if (gd.profile.is_yyc) {
            ++yyc_count;
        }
        total_audio_blobs += gd.audio_blobs.size();
        for (const auto& grp : gd.audio_groups) {
            total_audio_blobs += grp.external_blobs.size();
        }
        total_shaders += gd.shaders.size();
    }

    yyjson_doc_free(doc);

    std::printf(
        "Manifest validation summary: %zu / %zu passed | YYC=%zu | Shaders=%zu | AudioBlobs=%zu",
        passed,
        total,
        yyc_count,
        total_shaders,
        total_audio_blobs);
    if (mode != Verification::None) {
        std::printf(" | TexturesDecoded=%zu", total_textures_decoded);
    }
    if (mode == Verification::All) {
        std::printf(" | AudioDecoded=%zu", total_audio_decoded);
    }
    std::printf("\n");

    return (passed == total) ? 0 : 1;
}

int cmd_disasm(std::string_view path, std::string_view filter) {
    using namespace gms;

    VirtualFileSystem vfs;
    if (const Status s = vfs.mount_bundle(path_from_utf8(path)); !s) {
        log_error("cli", s.error().message);
        return 1;
    }

    const auto loaded = load_game_data(vfs);
    if (!loaded) {
        log_error("cli", loaded.error().message);
        return 1;
    }
    const GameData& data = loaded.value();

    const auto linked = link_bytecode(data);
    if (!linked) {
        log_error("cli", linked.error().message);
        return 1;
    }
    const LinkedProgram& prog = linked.value();

    std::printf(
        "; %s | %s | blobs=%zu entries=%zu insns=%zu vari_patches=%zu func_patches=%zu\n",
        data.source_name.c_str(),
        data.profile.summary().c_str(),
        prog.blobs.size(),
        prog.code_entries.size(),
        prog.total_instructions,
        prog.vari_patches_applied,
        prog.func_patches_applied);

    if (filter.empty()) {
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(prog.code_entries.size()); ++i) {
            std::printf("%s\n", disassemble_code_entry(i, prog, data).c_str());
        }
        return 0;
    }

    // Try exact numeric index first
    bool is_num = true;
    std::uint32_t idx_val = 0;
    for (char c : filter) {
        if (c < '0' || c > '9') {
            is_num = false;
            break;
        }
        idx_val = idx_val * 10u + static_cast<std::uint32_t>(c - '0');
    }
    if (is_num && idx_val < prog.code_entries.size()) {
        std::printf("%s\n", disassemble_code_entry(idx_val, prog, data).c_str());
        return 0;
    }

    bool matched = false;
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(prog.code_entries.size()); ++i) {
        if (prog.code_entries[i].name.find(filter) != std::string::npos) {
            std::printf("%s\n", disassemble_code_entry(i, prog, data).c_str());
            matched = true;
        }
    }
    if (!matched) {
        log_error("cli", log_format("No code entry matched filter '%.*s'", static_cast<int>(filter.size()), filter.data()));
        return 1;
    }
    return 0;
}

int cmd_link_manifest(std::string_view manifest_path_sv) {
    using namespace gms;

    const std::filesystem::path manifest_path = path_from_utf8(manifest_path_sv);
    const std::filesystem::path base_dir = manifest_path.parent_path();

    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_file(path_to_utf8(manifest_path).c_str(), 0, nullptr, &err);
    if (doc == nullptr) {
        log_error("cli", log_format("Failed to read manifest '%s': %s", manifest_path.string().c_str(), err.msg));
        return 1;
    }

    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* samples = yyjson_obj_get(root, "samples");
    if (!yyjson_is_arr(samples)) {
        yyjson_doc_free(doc);
        log_error("cli", "Manifest JSON missing 'samples' array");
        return 1;
    }

    std::size_t total = 0;
    std::size_t vm_total = 0;
    std::size_t vm_passed = 0;
    std::size_t yyc_skipped = 0;
    std::size_t total_insns = 0;
    std::size_t total_vari_patches = 0;
    std::size_t total_func_patches = 0;

    std::size_t idx = 0;
    std::size_t max_idx = 0;
    yyjson_val* item = nullptr;
    yyjson_arr_foreach(samples, idx, max_idx, item) {
        ++total;
        const char* title = yyjson_get_str(yyjson_obj_get(item, "title"));
        const char* data_file = yyjson_get_str(yyjson_obj_get(item, "data_file"));
        const std::uint64_t expected_wad = yyjson_get_uint(yyjson_obj_get(item, "wad"));
        const std::filesystem::path full_path = base_dir / path_from_utf8(data_file);

        VirtualFileSystem vfs;
        if (const Status s = vfs.mount_bundle(full_path); !s) {
            log_error("link", log_format("[FAIL] WAD %llu %s: mount failed: %s",
                                         static_cast<unsigned long long>(expected_wad), title, s.error().message.c_str()));
            continue;
        }
        const auto loaded = load_game_data(vfs);
        if (!loaded) {
            log_error("link", log_format("[FAIL] WAD %llu %s: load failed: %s",
                                         static_cast<unsigned long long>(expected_wad), title, loaded.error().message.c_str()));
            continue;
        }
        const GameData& gd = loaded.value();
        if (gd.profile.is_yyc) {
            const auto res = link_bytecode(gd);
            if (!res && res.error().code == ErrorCode::UnsupportedYYC) {
                ++yyc_skipped;
            } else {
                log_error("link", log_format("[FAIL] WAD %llu %s: expected UnsupportedYYC",
                                             static_cast<unsigned long long>(expected_wad), title));
            }
            continue;
        }

        ++vm_total;
        const auto linked = link_bytecode(gd);
        if (!linked) {
            log_error("link", log_format("[FAIL] WAD %llu %s: %s",
                                         static_cast<unsigned long long>(expected_wad), title, linked.error().message.c_str()));
            continue;
        }

        ++vm_passed;
        total_insns += linked.value().total_instructions;
        total_vari_patches += linked.value().vari_patches_applied;
        total_func_patches += linked.value().func_patches_applied;
    }

    yyjson_doc_free(doc);

    std::printf(
        "Bytecode link summary: %zu / %zu VM samples passed (YYC skipped=%zu, total=%zu) | Insns=%zu | VariPatches=%zu | FuncPatches=%zu\n",
        vm_passed,
        vm_total,
        yyc_skipped,
        total,
        total_insns,
        total_vari_patches,
        total_func_patches);

    return (vm_passed == vm_total && vm_total + yyc_skipped == total) ? 0 : 1;
}

int cmd_run(
    std::string_view path,
    std::uint64_t frames,
    const std::vector<std::pair<std::uint64_t, std::int32_t>>& key_presses,
    const std::vector<std::int32_t>& held_keys,
    std::string_view replay_path,
    bool print_room,
    bool allow_native_extensions) {
    using namespace gms;

    VirtualFileSystem vfs;
    if (const Status s = vfs.mount_bundle(path_from_utf8(path)); !s) {
        log_error("cli", s.error().message);
        return 1;
    }

    const auto loaded = load_game_data(vfs);
    if (!loaded) {
        log_error("cli", loaded.error().message);
        return 1;
    }
    const GameData& data = loaded.value();

    if (const Status s = vfs.mount_desktop_save_dir(data.gen8.game_name, data.source_name, data.gen8.uses_roaming_save_dir()); !s) {
        log_warn("vfs", s.error().message);
    }

    std::optional<InputReplay> replay;
    if (!replay_path.empty()) {
        auto rep = InputReplay::load_json(path_from_utf8(replay_path));
        if (!rep) {
            log_error("cli", rep.error().message);
            return 1;
        }
        replay = std::move(rep.value());
    }

    GameRuntime runtime;
    RuntimeConfig cfg{};
    cfg.headless = true;
    cfg.enable_audio_device = false;
    cfg.allow_native_extensions = allow_native_extensions;
    if (const Status s = runtime.init(data, nullptr, cfg, &vfs); !s) {
        log_error("cli", s.error().message);
        return 1;
    }

    if (const Status s = runtime.start_game(); !s) {
        log_error("cli", s.error().message);
        return 1;
    }
    for (std::int32_t vk : held_keys) {
        runtime.input().on_key_down(vk, false);
    }

    const std::uint64_t total_frames = (frames == 0u && replay.has_value()) ? (replay->max_frame + 1u) : frames;
    std::uint64_t executed = 0u;
    for (std::uint64_t f = 0; f < total_frames && !runtime.is_game_ended(); ++f) {
        if (replay.has_value()) {
            const auto it = replay->frames.find(f);
            if (it != replay->frames.end()) {
                runtime.input().apply_replay_frame(it->second);
            }
        }
        for (const auto& [target_frame, vk] : key_presses) {
            if (target_frame == f) {
                runtime.input().on_key_down(vk, false);
            }
        }
        const double fixed_dt = 1.0 / (runtime.target_fps() > 0.0 ? runtime.target_fps() : 60.0);
        if (const Status s = runtime.step_frame(fixed_dt); !s) {
            log_error("cli", s.error().message);
            return 1;
        }
        for (const auto& [target_frame, vk] : key_presses) {
            if (target_frame == f) {
                runtime.input().on_key_up(vk);
            }
        }
        ++executed;
    }

    if (print_room) {
        const std::int32_t room_idx = runtime.vm().current_room();
        const char* room_name =
            (room_idx >= 0 && static_cast<std::size_t>(room_idx) < data.rooms.size())
                ? data.rooms[static_cast<std::size_t>(room_idx)].name.c_str()
                : "<none>";
        std::printf(
            "Room=%d (%s) Steps=%llu Ended=%s\n",
            room_idx,
            room_name,
            static_cast<unsigned long long>(executed),
            runtime.is_game_ended() ? "true" : "false");
    }

    runtime.shutdown();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    if (argc < 2) {
        print_usage();
        return 0;
    }

    const std::string_view cmd(argv[1]);
    if (cmd == "info" || cmd == "--version") {
        return cmd_info();
    }
    if (cmd == "inspect" || cmd == "inspect-manifest") {
        if (argc < 3) {
            gms::log_error("cli", gms::log_format("%s requires a path", argv[1]));
            return 1;
        }
        Verification mode = Verification::None;
        for (int i = 3; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--verify") {
                mode = Verification::All;
            } else if (arg == "--decode-textures") {
                if (mode == Verification::None) mode = Verification::Textures;
            } else if (arg == "--verbose") {
                gms::set_log_level(gms::LogLevel::Debug);
            } else {
                gms::log_error("cli", gms::log_format("Unknown %s option: %s", argv[1], argv[i]));
                return 1;
            }
        }
        return cmd == "inspect" ? cmd_inspect(argv[2], mode) : cmd_inspect_manifest(argv[2], mode);
    }
    if (cmd == "link-manifest") {
        if (argc < 3) {
            gms::log_error("cli", "link-manifest requires a manifest.json path");
            return 1;
        }
        return cmd_link_manifest(argv[2]);
    }
    if (cmd == "disasm") {
        if (argc < 3) {
            gms::log_error("cli", "disasm requires a bundle or data file path");
            return 1;
        }
        const std::string_view filter = (argc >= 4) ? std::string_view(argv[3]) : std::string_view{};
        return cmd_disasm(argv[2], filter);
    }
    if (cmd == "run") {
        if (argc < 3) {
            gms::log_error("cli", "run requires a bundle or data file path");
            return 1;
        }
        std::uint64_t frames = 1u;
        bool frames_specified = false;
        std::vector<std::pair<std::uint64_t, std::int32_t>> key_presses;
        std::vector<std::int32_t> held_keys;
        std::string replay_path;
        bool print_room = false;
        bool allow_native_extensions = false;
        for (int i = 3; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--headless") {
                continue;
            } else if (arg == "--frames" && i + 1 < argc) {
                frames = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
                frames_specified = true;
            } else if (arg == "--press-key" && i + 1 < argc) {
                const std::int32_t vk = static_cast<std::int32_t>(std::strtol(argv[++i], nullptr, 10));
                key_presses.emplace_back(0u, vk);
            } else if (arg == "--hold-key" && i + 1 < argc) {
                const std::int32_t vk = static_cast<std::int32_t>(std::strtol(argv[++i], nullptr, 10));
                held_keys.push_back(vk);
            } else if (arg == "--replay" && i + 1 < argc) {
                replay_path = argv[++i];
            } else if (arg == "--print-room") {
                print_room = true;
            } else if (arg == "--allow-native-extensions") {
                allow_native_extensions = true;
            } else if (arg == "--verbose") {
                gms::set_log_level(gms::LogLevel::Debug);
            }
        }
        if (!frames_specified && !replay_path.empty()) {
            frames = 0u;
        }
        return cmd_run(argv[2], frames, key_presses, held_keys, replay_path, print_room, allow_native_extensions);
    }
    if (cmd == "-h" || cmd == "--help") {
        print_usage();
        return 0;
    }

    gms::log_error("cli", gms::log_format("Unknown command: %.*s", static_cast<int>(cmd.size()), cmd.data()));
    print_usage();
    return 1;
}
