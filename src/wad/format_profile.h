#pragma once

#include "core/result.h"
#include "wad/iff_container.h"

#include <cstdint>
#include <string>

namespace gms {

enum class BytecodeEra : std::uint8_t {
    NoneYYC = 0,
    Legacy_8_14 = 1,
    Modern_15_17 = 2,
};

enum class AssetEra : std::uint8_t {
    GMS1_Early = 0,     // WAD 8 early GEN8 without version tuple
    GMS1 = 1,           // WAD 8-16 with major < 2
    GMS2_0 = 2,         // WAD 16-17 GMS 2.0-2.2 (major >= 2, no SEQN)
    GMS2_3 = 3,         // WAD 17 with SEQN / ACRV / TAGS
    GM2022_Plus = 4,    // WAD 17 with FEDS / FEAT
    GM2023_Plus = 5,    // WAD 17 with PSEM / PSYS
    GM2024_Plus = 6,    // WAD 17 with UILR
};

struct CompatFlags {
    bool fullscreen = false;
    bool interpolate_pixels = false;
    bool no_border = false;
    bool show_cursor = true;
    bool sizeable = false;
    bool no_buttons = false;
    bool screen_key = false;
    bool freeze_on_lose_focus = false;
    bool display_errors = true;
    bool write_errors = false;
    bool abort_errors = false;
    bool variable_errors = false;
    bool change_event_order = false;
    bool collision_compatibility = false;
    bool disable_sandbox = false;
    bool copy_on_write_enabled = false;
    bool legacy_json_parsing = false;
    bool legacy_number_conversion = false;
    bool legacy_other_behaviour = false;
    bool audio_error_behaviour = false;
    bool allow_instance_change = false;
    bool legacy_primitive_drawing = false;
    bool windows_use_raw_mouse = false;
    bool disable_touchscreen = false;
};

struct FormatProfile {
    std::uint8_t wad_version = 0;
    bool debug_disabled = false;
    bool early_wad8_gen8 = false;
    bool is_yyc = false;
    bool is_gms2 = false;

    std::uint32_t major_version = 0;
    std::uint32_t minor_version = 0;
    std::uint32_t release_version = 0;
    std::uint32_t build_version = 0;

    BytecodeEra bytecode_era = BytecodeEra::Legacy_8_14;
    AssetEra asset_era = AssetEra::GMS1;

    // Observed feature-marker chunks.
    bool has_shdr = false;
    bool has_agrp = false;
    bool has_glob = false;
    bool has_gmen = false;
    bool has_lang = false;
    bool has_embi = false;
    bool has_tgin = false;
    bool has_acrv = false;
    bool has_seqn = false;
    bool has_tags = false;
    bool has_feds = false;
    bool has_feat = false;
    bool has_psem = false;
    bool has_psys = false;
    bool has_uilr = false;
    bool has_2024_6_layout = false; // SOND duration and bbox-sized SPRT masks

    CompatFlags compat{};

    [[nodiscard]] std::string summary() const;
};

Result<FormatProfile> detect_format_profile(const IffContainer& iff);

const char* bytecode_era_name(BytecodeEra era) noexcept;
const char* asset_era_name(AssetEra era) noexcept;

} // namespace gms
