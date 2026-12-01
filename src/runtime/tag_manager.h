#pragma once

#include "wad/game_data.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class AssetManager;

// GM 2.3+ / 2023+ asset_* type constants (matching WAD TAGS eAssetType & yyTypes.js AT_*)
inline constexpr std::int32_t kAssetObject     = 0;
inline constexpr std::int32_t kAssetSprite     = 1;
inline constexpr std::int32_t kAssetSound      = 2;
inline constexpr std::int32_t kAssetRoom       = 3;
inline constexpr std::int32_t kAssetPath       = 4;
inline constexpr std::int32_t kAssetScript     = 5;
inline constexpr std::int32_t kAssetFont       = 6;
inline constexpr std::int32_t kAssetTimeline   = 7;
inline constexpr std::int32_t kAssetShader     = 8;
inline constexpr std::int32_t kAssetSequence   = 9;
inline constexpr std::int32_t kAssetAnimCurve  = 10;
inline constexpr std::int32_t kAssetPartSys    = 11;
inline constexpr std::int32_t kAssetTilemap    = 12;
inline constexpr std::int32_t kAssetTiles      = 13;

// Manages WAD 17 asset tags (TAGS chunk + runtime asset_add/remove/clear_tags & tag_get_assets).
class TagManager {
public:
    void init(const GameData& data);
    void clear();

    [[nodiscard]] std::vector<std::string> get_tags(std::int32_t gml_asset_type, std::int32_t asset_id) const;
    bool add_tags(std::int32_t gml_asset_type, std::int32_t asset_id, const std::vector<std::string>& tags);
    bool remove_tags(std::int32_t gml_asset_type, std::int32_t asset_id, const std::vector<std::string>& tags);
    bool clear_tags(std::int32_t gml_asset_type, std::int32_t asset_id);
    [[nodiscard]] bool has_tags(std::int32_t gml_asset_type, std::int32_t asset_id, const std::vector<std::string>& tags, bool require_all) const;

    // Returns asset names matching tags
    [[nodiscard]] std::vector<std::string> tag_get_assets(const GameData& data, const AssetManager& assets, const std::vector<std::string>& tags) const;
    // Returns asset IDs matching tags + GML asset_type
    [[nodiscard]] std::vector<std::int32_t> tag_get_asset_ids(const std::vector<std::string>& tags, std::int32_t gml_asset_type) const;

    // Maps between GML asset_* constants and WAD TAGS eAssetType enum
    static std::int32_t wad_type_to_gml_type(std::uint32_t wad_type) noexcept;
    static std::int32_t gml_type_to_wad_type(std::int32_t gml_type) noexcept;

    static std::string asset_name_for(const GameData& data, const AssetManager& assets, std::int32_t gml_type, std::int32_t id);
    static bool resolve_asset_name(const GameData& data, const AssetManager& assets, std::string_view name, std::int32_t& out_gml_type, std::int32_t& out_id);

private:
    static std::uint64_t make_key(std::int32_t gml_type, std::int32_t asset_id) noexcept {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gml_type)) << 32u) |
               static_cast<std::uint64_t>(static_cast<std::uint32_t>(asset_id));
    }

    std::unordered_map<std::uint64_t, std::vector<std::string>> tags_by_asset_;
};

} // namespace gms
