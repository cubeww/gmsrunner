#include "wad/format_profile.h"

#include "core/binary_reader.h"
#include "core/log.h"

namespace gms {

const char* bytecode_era_name(BytecodeEra era) noexcept {
    switch (era) {
        case BytecodeEra::NoneYYC:      return "YYC (no VM bytecode)";
        case BytecodeEra::Legacy_8_14:  return "Legacy (WAD 8-14)";
        case BytecodeEra::Modern_15_17: return "Modern (WAD 15-17)";
    }
    return "Unknown";
}

const char* asset_era_name(AssetEra era) noexcept {
    switch (era) {
        case AssetEra::GMS1_Early:  return "GMS 1.0 (Early WAD 8)";
        case AssetEra::GMS1:        return "GMS 1.x";
        case AssetEra::GMS2_0:      return "GMS 2.0-2.2";
        case AssetEra::GMS2_3:      return "GMS 2.3";
        case AssetEra::GM2022_Plus: return "GameMaker 2022+";
        case AssetEra::GM2023_Plus: return "GameMaker 2023.2+";
        case AssetEra::GM2024_Plus: return "GameMaker 2024.13+";
    }
    return "Unknown";
}

std::string FormatProfile::summary() const {
    if (early_wad8_gen8) {
        return log_format(
            "WAD %u | %s | %s | runtime=<early-wad8>",
            static_cast<unsigned>(wad_version),
            asset_era_name(asset_era),
            bytecode_era_name(bytecode_era));
    }
    return log_format(
        "WAD %u | %s | %s | runtime=%u.%u.%u.%u",
        static_cast<unsigned>(wad_version),
        asset_era_name(asset_era),
        bytecode_era_name(bytecode_era),
        major_version,
        minor_version,
        release_version,
        build_version);
}

Result<FormatProfile> detect_format_profile(const IffContainer& iff) {
    const ChunkSlice* gen8 = iff.find_chunk(FourCC::from("GEN8"));
    if (gen8 == nullptr || gen8->size < 44u) {
        return Error::make(ErrorCode::InvalidFormat, "GEN8 chunk missing or truncated");
    }

    BinaryReader reader(iff.raw().subspan(gen8->payload_offset, gen8->size));
    const auto debug_flag = reader.read_u8();
    const auto wad_ver = reader.read_u8();
    if (!debug_flag || !wad_ver) {
        return Error::make(ErrorCode::InvalidFormat, "Failed to read GEN8 header byte");
    }

    FormatProfile profile{};
    profile.debug_disabled = (debug_flag.value() != 0u);
    profile.wad_version = wad_ver.value();

    profile.has_shdr = iff.has_chunk(FourCC::from("SHDR"));
    profile.has_agrp = iff.has_chunk(FourCC::from("AGRP"));
    profile.has_glob = iff.has_chunk(FourCC::from("GLOB"));
    profile.has_gmen = iff.has_chunk(FourCC::from("GMEN"));
    profile.has_lang = iff.has_chunk(FourCC::from("LANG"));
    profile.has_embi = iff.has_chunk(FourCC::from("EMBI"));
    profile.has_tgin = iff.has_chunk(FourCC::from("TGIN"));
    profile.has_acrv = iff.has_chunk(FourCC::from("ACRV"));
    profile.has_seqn = iff.has_chunk(FourCC::from("SEQN"));
    profile.has_tags = iff.has_chunk(FourCC::from("TAGS"));
    profile.has_feds = iff.has_chunk(FourCC::from("FEDS"));
    profile.has_feat = iff.has_chunk(FourCC::from("FEAT"));
    profile.has_psem = iff.has_chunk(FourCC::from("PSEM"));
    profile.has_psys = iff.has_chunk(FourCC::from("PSYS"));
    profile.has_uilr = iff.has_chunk(FourCC::from("UILR"));

    const bool has_code = iff.has_chunk(FourCC::from("CODE"));
    const bool has_vari = iff.has_chunk(FourCC::from("VARI"));
    const bool has_func = iff.has_chunk(FourCC::from("FUNC"));
    profile.is_yyc = !(has_code && has_vari && has_func);

    if (profile.is_yyc) {
        profile.bytecode_era = BytecodeEra::NoneYYC;
    } else if (profile.wad_version <= 14u) {
        profile.bytecode_era = BytecodeEra::Legacy_8_14;
    } else {
        profile.bytecode_era = BytecodeEra::Modern_15_17;
    }

    // Probe GEN8 offset 44 for (major, minor, release, build).
    // Early WAD 8 omits the game name and version tuple (offset 44 is window height).
    if (gen8->size >= 60u) {
        (void)reader.seek(44u);
        const auto maj = reader.read_u32();
        const auto min = reader.read_u32();
        const auto rel = reader.read_u32();
        const auto bld = reader.read_u32();
        if (maj && min && rel && bld) {
            const bool plausible_version =
                (maj.value() >= 1u && maj.value() <= 3u) &&
                (min.value() <= 10u) &&
                (rel.value() <= 100u) &&
                (bld.value() <= 100000u);
            if (profile.wad_version == 8u && !plausible_version) {
                profile.early_wad8_gen8 = true;
            } else {
                profile.major_version = maj.value();
                profile.minor_version = min.value();
                profile.release_version = rel.value();
                profile.build_version = bld.value();
            }
        }
    } else if (profile.wad_version <= 8u) {
        profile.early_wad8_gen8 = true;
    }

    profile.is_gms2 = (profile.major_version >= 2u) || profile.has_embi || profile.has_tgin;
    profile.has_2024_6_layout = profile.has_uilr || profile.major_version > 2024u ||
        (profile.major_version == 2024u && profile.minor_version >= 6u);

    if (profile.early_wad8_gen8) {
        profile.asset_era = AssetEra::GMS1_Early;
    } else if (!profile.is_gms2) {
        profile.asset_era = AssetEra::GMS1;
    } else if (profile.has_uilr) {
        profile.asset_era = AssetEra::GM2024_Plus;
    } else if (profile.has_psem || profile.has_psys) {
        profile.asset_era = AssetEra::GM2023_Plus;
    } else if (profile.has_feds || profile.has_feat) {
        profile.asset_era = AssetEra::GM2022_Plus;
    } else if (profile.has_seqn || profile.has_acrv || profile.has_tags) {
        profile.asset_era = AssetEra::GMS2_3;
    } else {
        profile.asset_era = AssetEra::GMS2_0;
    }

    // Populate default CoW behavior for pre-2.3 / GMS1 era (overridden by OPTN v2 flags when present).
    profile.compat.copy_on_write_enabled = (profile.asset_era < AssetEra::GMS2_3);
    profile.compat.collision_compatibility = (profile.asset_era < AssetEra::GM2022_Plus);

    return profile;
}

} // namespace gms
