#include "runtime/tag_manager.h"

#include "runtime/asset_manager.h"

#include <algorithm>

namespace gms {

// WAD TAGS eAssetType (from GMAssetCompiler/eAssetType.cs):
// Object=0, Sprite=1, Sound=2, Room=3, Path=4, Script=5, Font=6, Timeline=7,
// Shader=8, Sequence=9, AnimCurve=10, ParticleSystem=11, Tilemap=12, Tileset=13
std::int32_t TagManager::wad_type_to_gml_type(std::uint32_t wad_type) noexcept {
    switch (wad_type) {
        case 0u:  return kAssetObject;
        case 1u:  return kAssetSprite;
        case 2u:  return kAssetSound;
        case 3u:  return kAssetRoom;
        case 4u:  return kAssetPath;
        case 5u:  return kAssetScript;
        case 6u:  return kAssetFont;
        case 7u:  return kAssetTimeline;
        case 8u:  return kAssetShader;
        case 9u:  return kAssetSequence;
        case 10u: return kAssetAnimCurve;
        case 11u: return kAssetPartSys;
        case 12u:
        case 13u: return kAssetTiles;
        default:  return -1;
    }
}

std::int32_t TagManager::gml_type_to_wad_type(std::int32_t gml_type) noexcept {
    switch (gml_type) {
        case kAssetObject:    return 0;
        case kAssetSprite:    return 1;
        case kAssetSound:     return 2;
        case kAssetRoom:      return 3;
        case kAssetTiles:     return 13;
        case kAssetPath:      return 4;
        case kAssetScript:    return 5;
        case kAssetFont:      return 6;
        case kAssetTimeline:  return 7;
        case kAssetShader:    return 8;
        case kAssetSequence:  return 9;
        case kAssetAnimCurve: return 10;
        case kAssetPartSys:   return 11;
        default:              return -1;
    }
}

void TagManager::init(const GameData& data) {
    clear();
    for (const auto& [packed, tags] : data.asset_tags) {
        const std::uint32_t wad_type = (packed >> 24u) & 0xFFu;
        const std::int32_t asset_id = static_cast<std::int32_t>(packed & 0x00FFFFFFu);
        const std::int32_t gml_type = wad_type_to_gml_type(wad_type);
        if (gml_type < 0) continue;
        tags_by_asset_[make_key(gml_type, asset_id)] = tags;
    }
}

void TagManager::clear() {
    tags_by_asset_.clear();
}

std::vector<std::string> TagManager::get_tags(std::int32_t gml_asset_type, std::int32_t asset_id) const {
    const auto it = tags_by_asset_.find(make_key(gml_asset_type, asset_id));
    return (it != tags_by_asset_.end()) ? it->second : std::vector<std::string>{};
}

bool TagManager::add_tags(std::int32_t gml_asset_type, std::int32_t asset_id, const std::vector<std::string>& tags) {
    if (gml_asset_type < 0 || asset_id < 0) return false;
    auto& vec = tags_by_asset_[make_key(gml_asset_type, asset_id)];
    for (const std::string& t : tags) {
        if (t.empty()) continue;
        if (std::find(vec.begin(), vec.end(), t) == vec.end()) {
            vec.push_back(t);
        }
    }
    return true;
}

bool TagManager::remove_tags(std::int32_t gml_asset_type, std::int32_t asset_id, const std::vector<std::string>& tags) {
    auto it = tags_by_asset_.find(make_key(gml_asset_type, asset_id));
    if (it == tags_by_asset_.end()) return false;
    auto& vec = it->second;
    for (const std::string& t : tags) {
        vec.erase(std::remove(vec.begin(), vec.end(), t), vec.end());
    }
    if (vec.empty()) tags_by_asset_.erase(it);
    return true;
}

bool TagManager::clear_tags(std::int32_t gml_asset_type, std::int32_t asset_id) {
    return tags_by_asset_.erase(make_key(gml_asset_type, asset_id)) > 0u;
}

bool TagManager::has_tags(
    std::int32_t gml_asset_type, std::int32_t asset_id,
    const std::vector<std::string>& tags, bool require_all) const {
    if (tags.empty()) return true;
    const auto it = tags_by_asset_.find(make_key(gml_asset_type, asset_id));
    if (it == tags_by_asset_.end()) return false;
    const auto& vec = it->second;
    if (require_all) {
        for (const std::string& t : tags) {
            if (std::find(vec.begin(), vec.end(), t) == vec.end()) return false;
        }
        return true;
    }
    for (const std::string& t : tags) {
        if (std::find(vec.begin(), vec.end(), t) != vec.end()) return true;
    }
    return false;
}

std::string TagManager::asset_name_for(
    const GameData& data, const AssetManager& assets, std::int32_t gml_type, std::int32_t id) {
    if (id < 0) return {};
    const std::size_t idx = static_cast<std::size_t>(id);
    switch (gml_type) {
        case kAssetObject:   return (idx < data.objects.size()) ? data.objects[idx].name : std::string{};
        case kAssetSprite:   if (const auto* s = assets.get_sprite_asset(id)) return s->name; return {};
        case kAssetSound:    return (idx < data.sounds.size()) ? data.sounds[idx].name : std::string{};
        case kAssetRoom:     return (idx < data.rooms.size()) ? data.rooms[idx].name : std::string{};
        case kAssetTiles:    if (const auto* b = assets.get_background(id)) return b->asset.name; return {};
        case kAssetPath:     return (idx < data.paths.size()) ? data.paths[idx].name : std::string{};
        case kAssetScript:   return (idx < data.scripts.size()) ? data.scripts[idx].name : std::string{};
        case kAssetFont:     if (const auto* f = assets.get_font(id)) return f->asset.name; return {};
        case kAssetTimeline: return (idx < data.timelines.size()) ? data.timelines[idx].name : std::string{};
        case kAssetShader:   return (idx < data.shaders.size()) ? data.shaders[idx].name : std::string{};
        case kAssetSequence: return (idx < data.sequences.size()) ? data.sequences[idx].name : std::string{};
        case kAssetAnimCurve: return (idx < data.anim_curves.size()) ? data.anim_curves[idx].name : std::string{};
        case kAssetPartSys:  return (idx < data.ps_systems.size()) ? data.ps_systems[idx].name : std::string{};
        default:             return {};
    }
}

bool TagManager::resolve_asset_name(
    const GameData& data, const AssetManager& assets, std::string_view name,
    std::int32_t& out_gml_type, std::int32_t& out_id) {
    if (const std::int32_t id = assets.find_sprite_by_name(name); id >= 0) { out_gml_type = kAssetSprite; out_id = id; return true; }
    for (std::size_t i = 0; i < data.objects.size(); ++i) {
        if (data.objects[i].name == name) { out_gml_type = kAssetObject; out_id = static_cast<std::int32_t>(i); return true; }
    }
    if (const std::int32_t id = assets.find_background_by_name(name); id >= 0) { out_gml_type = kAssetTiles; out_id = id; return true; }
    if (const std::int32_t id = assets.find_font_by_name(name); id >= 0) { out_gml_type = kAssetFont; out_id = id; return true; }
    for (std::size_t i = 0; i < data.sounds.size(); ++i) {
        if (data.sounds[i].name == name) { out_gml_type = kAssetSound; out_id = static_cast<std::int32_t>(i); return true; }
    }
    for (std::size_t i = 0; i < data.rooms.size(); ++i) {
        if (data.rooms[i].name == name) { out_gml_type = kAssetRoom; out_id = static_cast<std::int32_t>(i); return true; }
    }
    for (std::size_t i = 0; i < data.paths.size(); ++i) {
        if (data.paths[i].name == name) { out_gml_type = kAssetPath; out_id = static_cast<std::int32_t>(i); return true; }
    }
    for (std::size_t i = 0; i < data.scripts.size(); ++i) {
        if (data.scripts[i].name == name) { out_gml_type = kAssetScript; out_id = static_cast<std::int32_t>(i); return true; }
    }
    for (std::size_t i = 0; i < data.timelines.size(); ++i) {
        if (data.timelines[i].name == name) { out_gml_type = kAssetTimeline; out_id = static_cast<std::int32_t>(i); return true; }
    }
    for (std::size_t i = 0; i < data.shaders.size(); ++i) {
        if (data.shaders[i].name == name) { out_gml_type = kAssetShader; out_id = static_cast<std::int32_t>(i); return true; }
    }
    const auto find_named = [&](const std::vector<NamedBlobEntry>& entries, int type) {
        const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) { return entry.name == name; });
        if (it == entries.end()) return false;
        out_gml_type = type;
        out_id = static_cast<std::int32_t>(it - entries.begin());
        return true;
    };
    return find_named(data.sequences, kAssetSequence) || find_named(data.anim_curves, kAssetAnimCurve) ||
           find_named(data.ps_systems, kAssetPartSys);
}

std::vector<std::string> TagManager::tag_get_assets(
    const GameData& data, const AssetManager& assets, const std::vector<std::string>& tags) const {
    std::vector<std::string> out;
    for (const auto& [key, asset_tags] : tags_by_asset_) {
        bool match = false;
        for (const std::string& want : tags) {
            if (std::find(asset_tags.begin(), asset_tags.end(), want) != asset_tags.end()) {
                match = true;
                break;
            }
        }
        if (!match) continue;
        const std::int32_t gml_type = static_cast<std::int32_t>(key >> 32u);
        const std::int32_t asset_id = static_cast<std::int32_t>(key & 0xFFFFFFFFu);
        std::string name = asset_name_for(data, assets, gml_type, asset_id);
        if (!name.empty()) out.push_back(std::move(name));
    }
    return out;
}

std::vector<std::int32_t> TagManager::tag_get_asset_ids(
    const std::vector<std::string>& tags, std::int32_t gml_asset_type) const {
    std::vector<std::int32_t> out;
    for (const auto& [key, asset_tags] : tags_by_asset_) {
        const std::int32_t gml_type = static_cast<std::int32_t>(key >> 32u);
        if (gml_type != gml_asset_type) continue;
        bool match = false;
        for (const std::string& want : tags) {
            if (std::find(asset_tags.begin(), asset_tags.end(), want) != asset_tags.end()) {
                match = true;
                break;
            }
        }
        if (match) {
            out.push_back(static_cast<std::int32_t>(key & 0xFFFFFFFFu));
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace gms
