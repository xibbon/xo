// tileset requests (port of the tileSet* cases in Xogot/Mac/XogotRemoteControl.swift
// and tileSetExportImage in XogotRemoteControl+Workflows.swift).
//
// Each change is one undoable editor action (see tile::TileSetAction). The
// Xogot fork reads the tile proxies and merges atlases with EditorXogot
// helpers; here the proxies come from the "tile_proxies/*" storage properties
// of the TileSet, and the merge is a port of AtlasMergingDialog::_generate_merged.
#include <algorithm>
#include <set>

#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/marshalls.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/placeholder_texture2d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/tile_data.hpp>
#include <godot_cpp/classes/tile_set_atlas_source.hpp>
#include <godot_cpp/classes/tile_set_scenes_collection_source.hpp>
#include <godot_cpp/classes/tile_set_source.hpp>

#include "../editor_util.hpp"
#include "../tile_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

using tile::ResolvedTileSet;
using tile::TileSetAction;
using tile::to_proto;
using tile::to_vec;
using tile::value_text;

const Vector2i kNoCoords(-1, -1);

std::string coords_text(const proto::TileVector2i &v) { return std::to_string(v.x) + "," + std::to_string(v.y); }

// ---------------------------------------------------------------------------
// Sources

Ref<TileSetSource> source_of(const Ref<TileSet> &tile_set, int64_t source_id) {
    Ref<TileSetSource> source;
    if (tile_set->has_source(static_cast<int32_t>(source_id)))
        source = tile_set->get_source(static_cast<int32_t>(source_id));
    if (source.is_null())
        fail("Could not resolve TileSet source id " + std::to_string(source_id));
    return source;
}

Ref<TileSetAtlasSource> atlas_of(const Ref<TileSet> &tile_set, int64_t source_id) {
    Ref<TileSetAtlasSource> atlas = source_of(tile_set, source_id);
    if (atlas.is_null())
        fail("TileSet source " + std::to_string(source_id) + " is not an atlas source");
    return atlas;
}

Ref<TileSetScenesCollectionSource> scenes_of(const Ref<TileSet> &tile_set, int64_t source_id) {
    Ref<TileSetScenesCollectionSource> scenes = source_of(tile_set, source_id);
    if (scenes.is_null())
        fail("TileSet source " + std::to_string(source_id) + " is not a scenes collection source");
    return scenes;
}

proto::TileSetSourceEntry source_entry(int64_t source_id, const Ref<TileSetSource> &source) {
    proto::TileSetSourceEntry e;
    e.source_id = source_id;
    e.name = to_std(source->get_name());
    if (Ref<TileSetAtlasSource> atlas = source; atlas.is_valid()) {
        e.type = "atlas";
        if (atlas->get_texture().is_valid())
            e.texture_path = to_std(atlas->get_texture()->get_path());
        e.tile_count = atlas->get_tiles_count();
        return e;
    }
    if (Ref<TileSetScenesCollectionSource> scenes = source; scenes.is_valid()) {
        e.type = "scenes";
        e.scene_count = scenes->get_scene_tiles_count();
        return e;
    }
    e.type = to_std(source->get_class());
    e.tile_count = source->get_tiles_count();
    return e;
}

int32_t new_source_id(const std::optional<std::int64_t> &requested, const Ref<TileSet> &tile_set) {
    const int64_t id = requested.value_or(tile_set->get_next_source_id());
    if (id < 0)
        fail("TileSet source id must be 0 or greater");
    if (tile_set->has_source(static_cast<int32_t>(id)))
        fail("TileSet source id already exists: " + std::to_string(id));
    return static_cast<int32_t>(id);
}

// ---------------------------------------------------------------------------
// Atlas tiles

bool has_tile_at(const Ref<TileSetAtlasSource> &atlas, const Vector2i &coords) {
    return atlas->get_tile_at_coords(coords) != kNoCoords;
}

/// tileSizeInAtlas: the size of the tile whose top-left cell is `coords`.
Vector2i tile_size(const Ref<TileSetAtlasSource> &atlas, const Vector2i &coords) {
    if (!has_tile_at(atlas, coords))
        fail("Could not resolve atlas tile at " + std::to_string(coords.x) + "," + std::to_string(coords.y));
    return atlas->get_tile_size_in_atlas(coords);
}

proto::TileSetTileEntry tile_entry(int64_t source_id, const Ref<TileSetAtlasSource> &atlas, const Vector2i &coords,
                                   int64_t alternative = 0) {
    proto::TileSetTileEntry e;
    e.source_id = source_id;
    e.coords = to_proto(coords);
    e.alternative = alternative;
    if (alternative == 0) {
        e.size = to_proto(atlas->get_tile_size_in_atlas(coords));
        e.frame_count = atlas->get_tile_animation_frames_count(coords);
    }
    return e;
}

TileData *tile_data_of(const Ref<TileSetAtlasSource> &atlas, const Vector2i &coords, int64_t alternative) {
    if (alternative < 0)
        fail("Alternative id must be 0 or greater");
    (void)tile_size(atlas, coords);
    if (alternative > 0 && !atlas->has_alternative_tile(coords, static_cast<int32_t>(alternative)))
        fail("Alternative id does not exist: " + std::to_string(alternative));
    TileData *data = atlas->get_tile_data(coords, static_cast<int32_t>(alternative));
    if (data == nullptr)
        fail("Could not resolve TileData at " + std::to_string(coords.x) + "," + std::to_string(coords.y) +
             " alternative " + std::to_string(alternative));
    return data;
}

std::string tile_property_name(const std::string &raw, TileData *data) {
    const std::string name = trim(raw);
    if (name.empty())
        fail("Tile property name may not be empty");
    if (!tile::has_property(data, name))
        fail("Unknown tile property name '" + name + "'");
    return name;
}

/// The names to read: all public names, or the requested ones (they must exist).
std::vector<std::string> requested_properties(Object *object, const std::optional<std::vector<std::string>> &requested,
                                              const char *what) {
    const std::vector<std::string> available = tile::public_property_names(object);
    if (!requested || requested->empty())
        return available;
    const std::set<std::string> known(available.begin(), available.end());
    std::string missing;
    for (const auto &name : *requested) {
        if (!known.count(name))
            missing += (missing.empty() ? "" : ", ") + name;
    }
    if (!missing.empty())
        fail(std::string("Unknown ") + what + " property name(s): " + missing);
    return *requested;
}

Ref<Texture2D> valid_texture(const Ref<TileSetAtlasSource> &atlas) {
    const Ref<Texture2D> texture = atlas->get_texture();
    if (texture.is_null() || texture->get_width() <= 0 || texture->get_height() <= 0)
        fail("TileSet atlas source has no valid texture");
    return texture;
}

/// The image of an atlas texture, uncompressed, so pixels can be read.
Ref<Image> readable_image(const Ref<Texture2D> &texture) {
    Ref<Image> image = texture->get_image();
    if (image.is_null() || image->is_empty())
        fail("The atlas texture has no readable image");
    if (image->is_compressed()) {
        image = image->duplicate();
        image->decompress();
    }
    return image;
}

/// atlasTileRegionContainsOpaquePixel. Texture2D::is_pixel_opaque is not in
/// the extension API, so the alpha of the image is read. The limit is the
/// same as the alpha cache of CompressedTexture2D (alpha above 0.1).
bool region_has_opaque_pixel(const Ref<TileSetAtlasSource> &atlas, const Ref<Image> &image, const Vector2i &coords) {
    const Vector2i region_size = atlas->get_texture_region_size();
    const Vector2i origin = atlas->get_margins() + coords * (region_size + atlas->get_separation());
    const int32_t w = image->get_width();
    const int32_t h = image->get_height();
    for (int32_t x = origin.x; x < origin.x + region_size.x; ++x) {
        for (int32_t y = origin.y; y < origin.y + region_size.y; ++y) {
            if (x < 0 || y < 0 || x >= w || y >= h)
                continue;
            if (image->get_pixel(x, y).a > 0.1f)
                return true;
        }
    }
    return false;
}

std::vector<Vector2i> atlas_tile_coords(const Ref<TileSetAtlasSource> &atlas) {
    std::vector<Vector2i> out;
    for (int32_t i = 0; i < atlas->get_tiles_count(); ++i)
        out.push_back(atlas->get_tile_id(i));
    return out;
}

/// The atlas properties of one tile ("x:y/size_in_atlas", "x:y/animation_*",
/// "x:y/<alternative>" and "x:y/<alternative>/<TileData property>"), or of
/// one alternative of the tile. The list is in the order of the property list,
/// so setting the values in this order makes the tile and its alternatives
/// again (TileSetAtlasSource creates them on set, as when it loads a file).
std::vector<std::pair<StringName, Variant>> tile_properties(const Ref<TileSetAtlasSource> &atlas,
                                                            const Vector2i &coords,
                                                            std::optional<int64_t> alternative = std::nullopt) {
    String prefix = String::num_int64(coords.x) + ":" + String::num_int64(coords.y) + "/";
    if (alternative)
        prefix += String::num_int64(*alternative);
    std::vector<std::pair<StringName, Variant>> out;
    const TypedArray<Dictionary> list = atlas->get_property_list();
    for (int64_t i = 0; i < list.size(); ++i) {
        const String name = Dictionary(list[i])["name"];
        const bool match = alternative ? (name == prefix || name.begins_with(prefix + "/")) : name.begins_with(prefix);
        if (match)
            out.emplace_back(StringName(name), atlas->get(name));
    }
    return out;
}

/// Undo steps that make a removed tile again with all its data: its size,
/// its animation, its alternatives and their TileData.
void add_undo_tile(TileSetAction &action, const Ref<TileSetAtlasSource> &atlas, const Vector2i &coords) {
    action->add_undo_method(atlas.ptr(), "create_tile", coords, atlas->get_tile_size_in_atlas(coords));
    for (const auto &[name, value] : tile_properties(atlas, coords))
        action->add_undo_property(atlas.ptr(), name, value);
}

// ---------------------------------------------------------------------------
// Scene tiles

proto::TileSetSceneEntry scene_entry(int64_t source_id, const Ref<TileSetScenesCollectionSource> &scenes,
                                     int64_t scene_id) {
    proto::TileSetSceneEntry e;
    e.source_id = source_id;
    e.scene_id = scene_id;
    const Ref<PackedScene> scene = scenes->get_scene_tile_scene(static_cast<int32_t>(scene_id));
    if (scene.is_valid() && !scene->get_path().is_empty())
        e.scene_path = to_std(scene->get_path());
    e.display_placeholder = scenes->get_scene_tile_display_placeholder(static_cast<int32_t>(scene_id));
    return e;
}

int32_t new_scene_id(const std::optional<std::int64_t> &requested, const Ref<TileSetScenesCollectionSource> &scenes) {
    const int64_t id = requested.value_or(scenes->get_next_scene_tile_id());
    if (id < 0)
        fail("Scene tile id must be 0 or greater");
    if (scenes->has_scene_tile_id(static_cast<int32_t>(id)))
        fail("Scene tile id already exists: " + std::to_string(id));
    return static_cast<int32_t>(id);
}

void ensure_scene_id(int64_t id, const Ref<TileSetScenesCollectionSource> &scenes) {
    if (id < 0)
        fail("Scene tile id must be 0 or greater");
    if (!scenes->has_scene_tile_id(static_cast<int32_t>(id)))
        fail("Scene tile id does not exist: " + std::to_string(id));
}

Ref<PackedScene> load_scene(const std::string &raw) {
    const std::string path = trim(raw);
    if (path.empty())
        fail("Path may not be empty");
    Ref<PackedScene> scene;
    const String res = to_godot(res_path(path));
    if (ResourceLoader::get_singleton()->exists(res))
        scene = ResourceLoader::get_singleton()->load(res, "", ResourceLoader::CACHE_MODE_REUSE);
    if (scene.is_null())
        fail("Could not load PackedScene resource: " + path);
    return scene;
}

// ---------------------------------------------------------------------------
// Proxies

proto::TileSetProxyEntry source_proxy(int64_t from, int64_t to) {
    proto::TileSetProxyEntry e;
    e.level = "source";
    e.source_from = from;
    e.source_to = to;
    return e;
}

proto::TileSetProxyEntry coords_proxy(int64_t from, const Vector2i &coords_from, int64_t to, const Vector2i &coords_to) {
    proto::TileSetProxyEntry e;
    e.level = "coords";
    e.source_from = from;
    e.coords_from = to_proto(coords_from);
    e.source_to = to;
    e.coords_to = to_proto(coords_to);
    return e;
}

proto::TileSetProxyEntry alternative_proxy(int64_t from, const Vector2i &coords_from, int64_t alt_from, int64_t to,
                                           const Vector2i &coords_to, int64_t alt_to) {
    proto::TileSetProxyEntry e = coords_proxy(from, coords_from, to, coords_to);
    e.level = "alternative";
    e.alternative_from = alt_from;
    e.alternative_to = alt_to;
    return e;
}

/// All proxies of a TileSet. The list comes from the storage properties
/// "tile_proxies/<level>" (flat arrays of key, value pairs), because the
/// get_*_level_tile_proxies methods are not in the scripting API.
std::vector<proto::TileSetProxyEntry> proxy_entries(const Ref<TileSet> &ts, const std::optional<std::string> &level) {
    std::vector<proto::TileSetProxyEntry> out;
    if (!level || *level == "source") {
        const Array a = ts->get("tile_proxies/source_level");
        for (int64_t i = 0; i + 1 < a.size(); i += 2)
            out.push_back(source_proxy(int64_t(a[i]), int64_t(a[i + 1])));
    }
    if (!level || *level == "coords") {
        const Array a = ts->get("tile_proxies/coords_level");
        for (int64_t i = 0; i + 1 < a.size(); i += 2) {
            const Array from = a[i];
            const Array to = a[i + 1];
            if (from.size() < 2 || to.size() < 2)
                continue;
            out.push_back(coords_proxy(int64_t(from[0]), Vector2i(from[1]), int64_t(to[0]), Vector2i(to[1])));
        }
    }
    if (!level || *level == "alternative") {
        const Array a = ts->get("tile_proxies/alternative_level");
        for (int64_t i = 0; i + 1 < a.size(); i += 2) {
            const Array from = a[i];
            const Array to = a[i + 1];
            if (from.size() < 3 || to.size() < 3)
                continue;
            out.push_back(alternative_proxy(int64_t(from[0]), Vector2i(from[1]), int64_t(from[2]), int64_t(to[0]),
                                            Vector2i(to[1]), int64_t(to[2])));
        }
    }
    return out;
}

std::optional<proto::TileSetProxyEntry> existing_source_proxy(const Ref<TileSet> &ts, int32_t from) {
    if (!ts->has_source_level_tile_proxy(from))
        return std::nullopt;
    return source_proxy(from, ts->get_source_level_tile_proxy(from));
}

std::optional<proto::TileSetProxyEntry> existing_coords_proxy(const Ref<TileSet> &ts, int32_t from,
                                                              const Vector2i &coords) {
    if (!ts->has_coords_level_tile_proxy(from, coords))
        return std::nullopt;
    const Array p = ts->get_coords_level_tile_proxy(from, coords);
    if (p.size() < 2)
        return std::nullopt;
    return coords_proxy(from, coords, int64_t(p[0]), Vector2i(p[1]));
}

std::optional<proto::TileSetProxyEntry> existing_alternative_proxy(const Ref<TileSet> &ts, int32_t from,
                                                                   const Vector2i &coords, int32_t alt) {
    if (!ts->has_alternative_level_tile_proxy(from, coords, alt))
        return std::nullopt;
    const Array p = ts->get_alternative_level_tile_proxy(from, coords, alt);
    if (p.size() < 3)
        return std::nullopt;
    return alternative_proxy(from, coords, alt, int64_t(p[0]), Vector2i(p[1]), int64_t(p[2]));
}

/// Adds a step that sets one proxy (applyTileSetProxyEntry).
void add_proxy_step(EditorUndoRedoManager *ur, const Ref<TileSet> &ts, const proto::TileSetProxyEntry &e, bool undo) {
    auto add = [&](const StringName &method, const Array &args) {
        // add_*_method takes the arguments one by one.
        switch (args.size()) {
        case 2:
            undo ? ur->add_undo_method(ts.ptr(), method, args[0], args[1])
                 : ur->add_do_method(ts.ptr(), method, args[0], args[1]);
            break;
        case 4:
            undo ? ur->add_undo_method(ts.ptr(), method, args[0], args[1], args[2], args[3])
                 : ur->add_do_method(ts.ptr(), method, args[0], args[1], args[2], args[3]);
            break;
        default:
            undo ? ur->add_undo_method(ts.ptr(), method, args[0], args[1], args[2], args[3], args[4], args[5])
                 : ur->add_do_method(ts.ptr(), method, args[0], args[1], args[2], args[3], args[4], args[5]);
            break;
        }
    };
    if (e.level == "source") {
        add("set_source_level_tile_proxy", Array::make(e.source_from, e.source_to));
    } else if (e.level == "coords" && e.coords_from && e.coords_to) {
        add("set_coords_level_tile_proxy",
            Array::make(e.source_from, to_vec(*e.coords_from), e.source_to, to_vec(*e.coords_to)));
    } else if (e.level == "alternative" && e.coords_from && e.coords_to && e.alternative_from && e.alternative_to) {
        add("set_alternative_level_tile_proxy",
            Array::make(e.source_from, to_vec(*e.coords_from), *e.alternative_from, e.source_to, to_vec(*e.coords_to),
                        *e.alternative_to));
    }
}

void check_proxy_source(int64_t source, const char *label) {
    if (source < 0)
        fail(std::string(label) + " must be 0 or greater");
}

void check_proxy_coords(const proto::TileVector2i &coords, const char *label) {
    if (coords.x == -1 && coords.y == -1)
        fail(std::string(label) + " cannot be -1,-1");
}

void check_proxy_alternative(int64_t alternative, const char *label) {
    if (alternative < 0)
        fail(std::string(label) + " must be 0 or greater");
}

// ---------------------------------------------------------------------------
// Merge (port of AtlasMergingDialog::_generate_merged in the Godot editor)

struct MergeOutput {
    Ref<TileSetAtlasSource> merged;
    Ref<Image> image;
};

/// The TileData property values that a new tile has. Only other values are copied.
Dictionary default_tile_data_values() {
    Ref<PlaceholderTexture2D> texture;
    texture.instantiate();
    texture->set_size(Vector2(16, 16));
    Ref<TileSetAtlasSource> scratch;
    scratch.instantiate();
    scratch->set_texture(texture);
    scratch->set_texture_region_size(Vector2i(16, 16));
    scratch->create_tile(Vector2i(0, 0));
    TileData *data = scratch->get_tile_data(Vector2i(0, 0), 0);
    Dictionary out;
    if (data == nullptr)
        return out;
    const TypedArray<Dictionary> list = data->get_property_list();
    for (int64_t i = 0; i < list.size(); ++i) {
        const String name = Dictionary(list[i])["name"];
        out[name] = data->get(name);
    }
    return out;
}

MergeOutput generate_merged(const std::vector<Ref<TileSetAtlasSource>> &sources, int32_t max_columns) {
    MergeOutput out;
    out.merged.instantiate();
    if (sources.size() < 2)
        return out;

    Ref<Image> output = Image::create_empty(1, 1, false, Image::FORMAT_RGBA8);
    Vector2i region_size;
    for (const auto &s : sources)
        region_size = region_size.max(s->get_texture_region_size());

    std::vector<std::vector<std::pair<Vector2i, Vector2i>>> mapping;
    Vector2i atlas_offset;
    int32_t line_height = 0;
    for (const auto &s : sources) {
        const Ref<Texture2D> texture = s->get_texture();
        if (texture.is_null())
            fail("TileSet atlas source has no valid texture");
        Ref<Image> input = readable_image(texture);
        if (input->get_format() != Image::FORMAT_RGBA8) {
            input = input->duplicate();
            input->convert(Image::FORMAT_RGBA8);
        }
        mapping.emplace_back();
        Vector2i atlas_size;
        for (int32_t t = 0; t < s->get_tiles_count(); ++t) {
            const Vector2i id = s->get_tile_id(t);
            const Vector2i size_in_atlas = s->get_tile_size_in_atlas(id);
            atlas_size = atlas_size.max(id + size_in_atlas);
            const Vector2i new_position_in_atlas = atlas_offset + id;
            const int32_t columns = s->get_tile_animation_columns(id);
            const Vector2i anim_separation = s->get_tile_animation_separation(id);
            for (int32_t frame = 0; frame < s->get_tile_animation_frames_count(id); ++frame) {
                const Rect2i src = s->get_tile_texture_region(id, frame);
                Vector2i new_position = new_position_in_atlas * region_size;
                if (frame > 0) {
                    const Vector2i frame_coords =
                        columns > 0 ? new_position_in_atlas +
                                          (size_in_atlas + anim_separation) * Vector2i(frame % columns, frame / columns)
                                    : new_position_in_atlas + (size_in_atlas + anim_separation) * Vector2i(frame, 0);
                    atlas_size.x = std::max(frame_coords.x + 1, atlas_size.x);
                    atlas_size.y = std::max(frame_coords.y + 1, atlas_size.y);
                    new_position = frame_coords * region_size;
                }
                const Rect2 dst(Vector2(new_position), Vector2(size_in_atlas * region_size));
                const Vector2 end = dst.get_end();
                if (end.x > output->get_width() || end.y > output->get_height())
                    output->crop(std::max<int32_t>(int32_t(end.x), output->get_width()),
                                 std::max<int32_t>(int32_t(end.y), output->get_height()));
                const Vector2 center = dst.get_center();
                output->blit_rect(input, src,
                                  Vector2i(int32_t(center.x - src.size.x / 2), int32_t(center.y - src.size.y / 2)));
            }
            mapping.back().emplace_back(id, new_position_in_atlas);
        }
        line_height = std::max(atlas_size.y, line_height);
        atlas_offset.x += atlas_size.x;
        if (atlas_offset.x >= max_columns) {
            atlas_offset.x = 0;
            atlas_offset.y += line_height;
            line_height = 0;
        }
    }

    out.image = output;
    out.merged->set_name(sources[0]->get_name());
    out.merged->set_texture(ImageTexture::create_from_image(output));
    out.merged->set_texture_region_size(region_size);

    const Dictionary defaults = default_tile_data_values();
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto &s = sources[i];
        for (const auto &[from, to] : mapping[i]) {
            for (int32_t a = 0; a < s->get_alternative_tiles_count(from); ++a) {
                const int32_t alternative = s->get_alternative_tile_id(from, a);
                int32_t changed = -1;
                if (alternative == 0) {
                    out.merged->create_tile(to, s->get_tile_size_in_atlas(from));
                    out.merged->set_tile_animation_columns(to, s->get_tile_animation_columns(from));
                    out.merged->set_tile_animation_separation(to, s->get_tile_animation_separation(from));
                    out.merged->set_tile_animation_speed(to, s->get_tile_animation_speed(from));
                    out.merged->set_tile_animation_mode(to, s->get_tile_animation_mode(from));
                    const int32_t count = s->get_tile_animation_frames_count(from);
                    out.merged->set_tile_animation_frames_count(to, count);
                    for (int32_t f = 0; f < count; ++f)
                        out.merged->set_tile_animation_frame_duration(to, f,
                                                                      s->get_tile_animation_frame_duration(from, f));
                } else {
                    changed = out.merged->create_alternative_tile(to, a);
                }
                TileData *src_data = s->get_tile_data(from, alternative);
                TileData *dst_data = out.merged->get_tile_data(to, changed == -1 ? alternative : changed);
                if (src_data == nullptr || dst_data == nullptr)
                    continue;
                const TypedArray<Dictionary> list = src_data->get_property_list();
                for (int64_t p = 0; p < list.size(); ++p) {
                    const Dictionary info = list[p];
                    if (!(int64_t(info["usage"]) & PROPERTY_USAGE_STORAGE))
                        continue;
                    const String name = info["name"];
                    const Variant value = src_data->get(name);
                    if (defaults.has(name) && defaults[name] == value)
                        continue;
                    if (name == "script" && value.get_type() == Variant::NIL)
                        continue;
                    dst_data->set(name, value);
                }
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Handlers

void register_source_handlers(Dispatcher &d) {
    d.on<proto::method::tileSetInfo>([](const proto::TileSetInfoRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        proto::TileSetInfoResult out;
        out.target = r.target;
        out.tile_size = to_proto(r.tile_set->get_tile_size());
        out.source_count = r.tile_set->get_source_count();
        out.terrain_set_count = r.tile_set->get_terrain_sets_count();
        out.custom_data_layer_count = r.tile_set->get_custom_data_layers_count();
        out.pattern_count = r.tile_set->get_patterns_count();
        return out;
    });

    d.on<proto::method::tileSetSourceList>([](const proto::TileSetSourceListRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        proto::TileSetSourceListResult out;
        out.target = r.target;
        for (int32_t i = 0; i < r.tile_set->get_source_count(); ++i) {
            const int32_t id = r.tile_set->get_source_id(i);
            const Ref<TileSetSource> source = r.tile_set->get_source(id);
            if (source.is_valid())
                out.sources.push_back(source_entry(id, source));
        }
        return out;
    });

    d.on<proto::method::tileSetSourceAddAtlas>([](const proto::TileSetSourceAddAtlasRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const std::string texture_path = trim(req.texture_path);
        if (texture_path.empty())
            fail("Path may not be empty");
        Ref<Texture2D> texture;
        const String res = to_godot(res_path(texture_path));
        if (ResourceLoader::get_singleton()->exists(res))
            texture = ResourceLoader::get_singleton()->load(res, "", ResourceLoader::CACHE_MODE_REUSE);
        if (texture.is_null())
            fail("Could not load Texture2D resource: " + texture_path);
        const int32_t id = new_source_id(req.source_id, r.tile_set);
        Ref<TileSetAtlasSource> atlas;
        atlas.instantiate();
        atlas->set_texture(texture);
        atlas->set_texture_region_size(req.texture_region_size ? to_vec(*req.texture_region_size)
                                                               : r.tile_set->get_tile_size());
        TileSetAction action("Add TileSet atlas source", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "add_source", atlas, id);
        action->add_undo_method(r.tile_set.ptr(), "remove_source", id);
        action.commit();
        return proto::TileSetSourceResult{r.target, source_entry(id, atlas)};
    });

    d.on<proto::method::tileSetSourceAddScenes>([](const proto::TileSetSourceAddScenesRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const int32_t id = new_source_id(req.source_id, r.tile_set);
        Ref<TileSetScenesCollectionSource> scenes;
        scenes.instantiate();
        TileSetAction action("Add TileSet scenes source", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "add_source", scenes, id);
        action->add_undo_method(r.tile_set.ptr(), "remove_source", id);
        action.commit();
        return proto::TileSetSourceResult{r.target, source_entry(id, scenes)};
    });

    d.on<proto::method::tileSetSourceRemove>([](const proto::TileSetSourceRemoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetSource> source = source_of(r.tile_set, req.source_id);
        const proto::TileSetSourceEntry entry = source_entry(req.source_id, source);
        TileSetAction action("Remove TileSet source", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "remove_source", req.source_id);
        action->add_undo_method(r.tile_set.ptr(), "add_source", source, req.source_id);
        action.commit();
        return proto::TileSetSourceResult{r.target, entry};
    });

    d.on<proto::method::tileSetSourceGet>([](const proto::TileSetSourceGetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetSource> source = source_of(r.tile_set, req.source_id);
        proto::TileSetSourceGetResult out;
        out.target = r.target;
        out.source_id = req.source_id;
        for (const auto &name : requested_properties(source.ptr(), req.properties, "source"))
            out.properties.push_back({name, value_text(source->get(to_godot(name)))});
        return out;
    });

    d.on<proto::method::tileSetSourceSet>([](const proto::TileSetSourceSetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetSource> source = source_of(r.tile_set, req.source_id);
        const std::string name = trim(req.property_name);
        if (name.empty())
            fail("Source property name may not be empty");
        if (!tile::has_property(source.ptr(), name))
            fail("Unknown source property name '" + name + "'");
        const StringName property = to_godot(name);
        const Variant old_value = source->get(property);
        const Variant new_value = parse_variant(req.value, name);
        TileSetAction action("Update TileSet source property " + name, r.tile_set, r.root);
        action->add_do_property(source.ptr(), property, new_value);
        action->add_undo_property(source.ptr(), property, old_value);
        action.commit();
        return proto::TileSetSourceSetResult{r.target, req.source_id, name, value_text(source->get(property))};
    });

    d.on<proto::method::tileSetSourceMerge>([](const proto::TileSetSourceMergeRequest &req) {
        if (req.source_ids.empty())
            fail("Provide at least one TileSet atlas source id");
        if (std::set<std::int64_t>(req.source_ids.begin(), req.source_ids.end()).size() != req.source_ids.size())
            fail("Source ids must be unique");
        if (req.max_columns <= 0)
            fail("Maximum columns must be greater than 0");
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const std::string output_path = trim(req.output_image_path);
        if (output_path.empty())
            fail("Output image path may not be empty");
        const std::string res = res_path(output_path);
        ensure_inside_project(res);

        std::vector<Ref<TileSetAtlasSource>> sources;
        for (const auto id : req.source_ids)
            sources.push_back(atlas_of(r.tile_set, id));
        MergeOutput merged = generate_merged(sources, static_cast<int32_t>(req.max_columns));
        if (merged.image.is_null())
            fail("Merged TileSet atlas did not produce an image texture");

        // The same as the editor dialog: save the PNG, import it, and use the
        // imported texture in the merged source.
        if (merged.image->save_png(to_godot(res)) != OK)
            fail("Could not save the merged atlas image: " + res);
        EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
        if (fs != nullptr) {
            fs->update_file(to_godot(res));
            fs->reimport_files(PackedStringArray({to_godot(res)}));
        }
        if (ResourceLoader::get_singleton()->exists(to_godot(res))) {
            const Ref<Texture2D> imported =
                ResourceLoader::get_singleton()->load(to_godot(res), "Texture2D", ResourceLoader::CACHE_MODE_REPLACE);
            if (imported.is_valid())
                merged.merged->set_texture(imported);
        }

        const int32_t merged_id = r.tile_set->get_next_source_id();
        TileSetAction action("Merge TileSet atlas sources", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "add_source", merged.merged, merged_id);
        action->add_undo_method(r.tile_set.ptr(), "remove_source", merged_id);
        if (req.delete_originals) {
            for (std::size_t i = 0; i < sources.size(); ++i) {
                action->add_do_method(r.tile_set.ptr(), "remove_source", req.source_ids[i]);
                action->add_undo_method(r.tile_set.ptr(), "add_source", sources[i], req.source_ids[i]);
            }
        }
        action.commit();
        proto::TileSetSourceMergeResult out;
        out.target = r.target;
        out.source_id = merged_id;
        out.output_image_path = output_path;
        out.merged_source_count = static_cast<std::int64_t>(req.source_ids.size());
        out.deleted_originals = req.delete_originals;
        return out;
    });

    d.on<proto::method::tileSetExportImage>([](const proto::TileSetExportImageRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetSource> source = source_of(r.tile_set, req.source_id);
        const Ref<TileSetAtlasSource> atlas = source;
        if (atlas.is_null() || atlas->get_texture().is_null())
            fail("Source " + std::to_string(req.source_id) + " is not an atlas source with a texture");
        const Ref<Texture2D> texture = atlas->get_texture();
        Ref<Image> image = texture->get_image();
        if (image.is_null() || image->is_empty())
            fail("The atlas texture has no readable image");
        image = image->duplicate();
        if (image->is_compressed())
            image->decompress();
        const int32_t width = image->get_width();
        const int32_t height = image->get_height();
        if (req.max_size > 0 && std::max(width, height) > req.max_size) {
            const double scale = double(req.max_size) / double(std::max(width, height));
            image->resize(std::max(1, int32_t(width * scale)), std::max(1, int32_t(height * scale)),
                          Image::INTERPOLATE_LANCZOS);
        }
        const PackedByteArray png = image->save_png_to_buffer();
        if (png.is_empty())
            fail("PNG encoding failed for the atlas image");
        proto::TileSetExportImageResult out;
        out.source_id = req.source_id;
        if (!texture->get_path().is_empty())
            out.texture_path = to_std(texture->get_path());
        out.width = image->get_width();
        out.height = image->get_height();
        out.original_width = width;
        out.original_height = height;
        out.image_base64 = to_std(Marshalls::get_singleton()->raw_to_base64(png));
        return out;
    });
}

void register_tile_handlers(Dispatcher &d) {
    d.on<proto::method::tileSetTileList>([](const proto::TileSetTileListRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        proto::TileSetTileListResult out;
        out.target = r.target;
        out.source_id = req.source_id;
        for (const Vector2i &coords : atlas_tile_coords(atlas)) {
            out.tiles.push_back(tile_entry(req.source_id, atlas, coords));
            if (!req.include_alternatives)
                continue;
            for (int32_t i = 0; i < atlas->get_alternative_tiles_count(coords); ++i) {
                const int32_t alternative = atlas->get_alternative_tile_id(coords, i);
                if (alternative == 0)
                    continue;
                proto::TileSetTileEntry e;
                e.source_id = req.source_id;
                e.coords = to_proto(coords);
                e.alternative = alternative;
                out.tiles.push_back(e);
            }
        }
        return out;
    });

    d.on<proto::method::tileSetTileCreate>([](const proto::TileSetTileCreateRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Vector2i coords = to_vec(req.coords);
        const Vector2i size = to_vec(req.size);
        if (has_tile_at(atlas, coords))
            fail("Tile already exists at " + coords_text(req.coords));
        if (!atlas->has_room_for_tile(coords, size, 1, Vector2i(), 1))
            fail("Tile does not fit at " + coords_text(req.coords));
        TileSetAction action("Create TileSet tile", r.tile_set, r.root);
        action->add_do_method(atlas.ptr(), "create_tile", coords, size);
        action->add_undo_method(atlas.ptr(), "remove_tile", coords);
        action.commit();
        return proto::TileSetTileResult{r.target, tile_entry(req.source_id, atlas, coords)};
    });

    d.on<proto::method::tileSetTileRemove>([](const proto::TileSetTileRemoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Vector2i coords = to_vec(req.coords);
        (void)tile_size(atlas, coords);
        const proto::TileSetTileEntry entry = tile_entry(req.source_id, atlas, coords);
        TileSetAction action("Remove TileSet tile", r.tile_set, r.root);
        action->add_do_method(atlas.ptr(), "remove_tile", coords);
        add_undo_tile(action, atlas, coords);
        action.commit();
        return proto::TileSetTileResult{r.target, entry};
    });

    d.on<proto::method::tileSetTileMove>([](const proto::TileSetTileMoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Vector2i coords = to_vec(req.coords);
        const Vector2i new_coords = to_vec(req.new_coords);
        const Vector2i old_size = tile_size(atlas, coords);
        const Vector2i new_size = req.new_size ? to_vec(*req.new_size) : old_size;
        // move_tile_in_atlas checks the room for all the animation frames.
        if (!atlas->has_room_for_tile(new_coords, new_size, atlas->get_tile_animation_columns(coords),
                                      atlas->get_tile_animation_separation(coords),
                                      atlas->get_tile_animation_frames_count(coords), coords))
            fail("Tile does not fit at " + coords_text(req.new_coords));
        TileSetAction action("Move TileSet tile", r.tile_set, r.root);
        action->add_do_method(atlas.ptr(), "move_tile_in_atlas", coords, new_coords, new_size);
        action->add_undo_method(atlas.ptr(), "move_tile_in_atlas", new_coords, coords, old_size);
        action.commit();
        if (coords != new_coords && (!has_tile_at(atlas, new_coords) || has_tile_at(atlas, coords)))
            fail("Godot did not move the tile to " + coords_text(req.new_coords));
        return proto::TileSetTileResult{r.target, tile_entry(req.source_id, atlas, new_coords)};
    });

    d.on<proto::method::tileSetTileGet>([](const proto::TileSetTileGetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        TileData *data = tile_data_of(atlas, to_vec(req.coords), req.alternative);
        proto::TileSetTileGetResult out;
        out.target = r.target;
        out.source_id = req.source_id;
        out.coords = req.coords;
        out.alternative = req.alternative;
        for (const auto &name : requested_properties(data, req.properties, "tile"))
            out.properties.push_back({name, value_text(data->get(to_godot(name)))});
        return out;
    });

    d.on<proto::method::tileSetTileSet>([](const proto::TileSetTileSetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        TileData *data = tile_data_of(atlas, to_vec(req.coords), req.alternative);
        const std::string name = tile_property_name(req.property_name, data);
        const StringName property = to_godot(name);
        const Variant old_value = data->get(property);
        const Variant new_value = parse_variant(req.value, name);
        TileSetAction action("Update TileSet tile property " + name, r.tile_set, r.root);
        action->add_do_property(data, property, new_value);
        action->add_undo_property(data, property, old_value);
        action.commit();
        proto::TileSetTileSetResult out;
        out.target = r.target;
        out.source_id = req.source_id;
        out.coords = req.coords;
        out.alternative = req.alternative;
        out.property_name = name;
        out.value = value_text(data->get(property));
        return out;
    });

    d.on<proto::method::tileSetTileSetMany>([](const proto::TileSetTileSetManyRequest &req) {
        if (req.tiles.empty())
            fail("Provide at least one tile coordinate");
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        std::vector<TileData *> datas;
        for (const auto &coords : req.tiles)
            datas.push_back(tile_data_of(atlas, to_vec(coords), req.alternative));
        const std::string name = tile_property_name(req.property_name, datas[0]);
        const StringName property = to_godot(name);
        std::vector<Variant> old_values;
        for (TileData *data : datas)
            old_values.push_back(data->get(property));
        const Variant new_value = parse_variant(req.value, name);
        TileSetAction action("Update TileSet tile property " + name + " on " + std::to_string(datas.size()) + " tiles",
                             r.tile_set, r.root);
        for (std::size_t i = 0; i < datas.size(); ++i) {
            action->add_do_property(datas[i], property, new_value);
            action->add_undo_property(datas[i], property, old_values[i]);
        }
        action.commit();
        proto::TileSetTileSetManyResult out;
        out.target = r.target;
        out.source_id = req.source_id;
        out.alternative = req.alternative;
        out.property_name = name;
        out.value = value_text(datas[0]->get(property));
        out.changed_count = static_cast<std::int64_t>(datas.size());
        return out;
    });

    d.on<proto::method::tileSetTileAutoCreate>([](const proto::TileSetTileBulkRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Ref<Image> image = readable_image(valid_texture(atlas));
        const Vector2i grid = atlas->get_atlas_grid_size();
        std::vector<Vector2i> created;
        for (int32_t y = 0; y < grid.y; ++y) {
            for (int32_t x = 0; x < grid.x; ++x) {
                const Vector2i coords(x, y);
                if (has_tile_at(atlas, coords))
                    continue;
                if (region_has_opaque_pixel(atlas, image, coords))
                    created.push_back(coords);
            }
        }
        if (!created.empty()) {
            TileSetAction action("Create TileSet tiles from opaque texture regions", r.tile_set, r.root);
            for (const Vector2i &coords : created) {
                action->add_do_method(atlas.ptr(), "create_tile", coords);
                action->add_undo_method(atlas.ptr(), "remove_tile", coords);
            }
            action.commit();
        }
        return proto::TileSetTileBulkResult{r.target, req.source_id, static_cast<std::int64_t>(created.size()), 0,
                                            atlas->get_tiles_count()};
    });

    d.on<proto::method::tileSetTileAutoRemoveTransparent>([](const proto::TileSetTileBulkRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Ref<Image> image = readable_image(valid_texture(atlas));
        std::vector<Vector2i> removals;
        for (const Vector2i &coords : atlas_tile_coords(atlas)) {
            if (!region_has_opaque_pixel(atlas, image, coords))
                removals.push_back(coords);
        }
        if (!removals.empty()) {
            TileSetAction action("Remove TileSet tiles from transparent texture regions", r.tile_set, r.root);
            for (const Vector2i &coords : removals) {
                action->add_do_method(atlas.ptr(), "remove_tile", coords);
                add_undo_tile(action, atlas, coords);
            }
            action.commit();
        }
        return proto::TileSetTileBulkResult{r.target, req.source_id, 0, static_cast<std::int64_t>(removals.size()),
                                            atlas->get_tiles_count()};
    });

    d.on<proto::method::tileSetTileCleanupOutsideTexture>([](const proto::TileSetTileBulkRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        valid_texture(atlas);
        const Vector2i grid = atlas->get_atlas_grid_size();
        std::vector<std::pair<Vector2i, Vector2i>> removals;
        for (const Vector2i &coords : atlas_tile_coords(atlas)) {
            const Vector2i size = atlas->get_tile_size_in_atlas(coords);
            const bool inside =
                coords.x >= 0 && coords.y >= 0 && coords.x + size.x <= grid.x && coords.y + size.y <= grid.y;
            if (!inside)
                removals.emplace_back(coords, size);
        }
        if (!removals.empty()) {
            // create_tile refuses a tile outside the texture. The undo steps
            // put a large placeholder texture in the source while they create
            // the tiles again, then put the real texture back (the Swift
            // server cannot undo this change).
            Ref<PlaceholderTexture2D> large;
            large.instantiate();
            large->set_size(Vector2(1 << 20, 1 << 20));
            TileSetAction action("Remove TileSet tiles outside texture bounds", r.tile_set, r.root);
            for (const auto &[coords, size] : removals)
                action->add_do_method(atlas.ptr(), "remove_tile", coords);
            action->add_undo_method(atlas.ptr(), "set_texture", large);
            for (const auto &entry : removals)
                add_undo_tile(action, atlas, entry.first);
            action->add_undo_method(atlas.ptr(), "set_texture", atlas->get_texture());
            action.commit();
        }
        return proto::TileSetTileBulkResult{r.target, req.source_id, 0, static_cast<std::int64_t>(removals.size()),
                                            atlas->get_tiles_count()};
    });
}

void register_alternative_handlers(Dispatcher &d) {
    d.on<proto::method::tileSetAlternativeCreate>([](const proto::TileSetAlternativeCreateRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Vector2i coords = to_vec(req.coords);
        (void)tile_size(atlas, coords);
        const int64_t alternative = req.alternative_id.value_or(atlas->get_next_alternative_tile_id(coords));
        if (alternative <= 0)
            fail("Alternative id must be greater than 0");
        if (atlas->has_alternative_tile(coords, static_cast<int32_t>(alternative)))
            fail("Alternative id already exists: " + std::to_string(alternative));
        TileSetAction action("Create TileSet alternative", r.tile_set, r.root);
        action->add_do_method(atlas.ptr(), "create_alternative_tile", coords, alternative);
        action->add_undo_method(atlas.ptr(), "remove_alternative_tile", coords, alternative);
        action.commit();
        return proto::TileSetTileResult{r.target, tile_entry(req.source_id, atlas, coords, alternative)};
    });

    d.on<proto::method::tileSetAlternativeRemove>([](const proto::TileSetAlternativeRemoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Vector2i coords = to_vec(req.coords);
        if (req.alternative <= 0)
            fail("Alternative id must be greater than 0");
        (void)tile_size(atlas, coords);
        if (!atlas->has_alternative_tile(coords, static_cast<int32_t>(req.alternative)))
            fail("Alternative id does not exist: " + std::to_string(req.alternative));
        const proto::TileSetTileEntry entry = tile_entry(req.source_id, atlas, coords, req.alternative);
        TileSetAction action("Remove TileSet alternative", r.tile_set, r.root);
        action->add_do_method(atlas.ptr(), "remove_alternative_tile", coords, req.alternative);
        action->add_undo_method(atlas.ptr(), "create_alternative_tile", coords, req.alternative);
        for (const auto &[name, value] : tile_properties(atlas, coords, req.alternative))
            action->add_undo_property(atlas.ptr(), name, value);
        action.commit();
        return proto::TileSetTileResult{r.target, entry};
    });

    d.on<proto::method::tileSetAlternativeRename>([](const proto::TileSetAlternativeRenameRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetAtlasSource> atlas = atlas_of(r.tile_set, req.source_id);
        const Vector2i coords = to_vec(req.coords);
        if (req.alternative <= 0)
            fail("Alternative id must be greater than 0");
        if (req.new_alternative <= 0)
            fail("New alternative id must be greater than 0");
        if (req.alternative == req.new_alternative)
            fail("New alternative id must be different from the current alternative id");
        (void)tile_size(atlas, coords);
        if (!atlas->has_alternative_tile(coords, static_cast<int32_t>(req.alternative)))
            fail("Alternative id does not exist: " + std::to_string(req.alternative));
        if (atlas->has_alternative_tile(coords, static_cast<int32_t>(req.new_alternative)))
            fail("New alternative id already exists: " + std::to_string(req.new_alternative));
        TileSetAction action("Rename TileSet alternative", r.tile_set, r.root);
        action->add_do_method(atlas.ptr(), "set_alternative_tile_id", coords, req.alternative, req.new_alternative);
        action->add_undo_method(atlas.ptr(), "set_alternative_tile_id", coords, req.new_alternative, req.alternative);
        action.commit();
        return proto::TileSetTileResult{r.target, tile_entry(req.source_id, atlas, coords, req.new_alternative)};
    });
}

void register_scene_handlers_(Dispatcher &d) {
    d.on<proto::method::tileSetSceneList>([](const proto::TileSetSceneListRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetScenesCollectionSource> scenes = scenes_of(r.tile_set, req.source_id);
        proto::TileSetSceneListResult out;
        out.target = r.target;
        out.source_id = req.source_id;
        for (int32_t i = 0; i < scenes->get_scene_tiles_count(); ++i)
            out.scenes.push_back(scene_entry(req.source_id, scenes, scenes->get_scene_tile_id(i)));
        return out;
    });

    d.on<proto::method::tileSetSceneAdd>([](const proto::TileSetSceneAddRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetScenesCollectionSource> scenes = scenes_of(r.tile_set, req.source_id);
        const Ref<PackedScene> scene = load_scene(req.scene_path);
        const int32_t id = new_scene_id(req.scene_id, scenes);
        TileSetAction action("Add TileSet scene tile", r.tile_set, r.root);
        action->add_do_method(scenes.ptr(), "create_scene_tile", scene, id);
        action->add_undo_method(scenes.ptr(), "remove_scene_tile", id);
        action.commit();
        return proto::TileSetSceneResult{r.target, scene_entry(req.source_id, scenes, id)};
    });

    d.on<proto::method::tileSetSceneRemove>([](const proto::TileSetSceneRemoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetScenesCollectionSource> scenes = scenes_of(r.tile_set, req.source_id);
        ensure_scene_id(req.scene_id, scenes);
        const int32_t id = static_cast<int32_t>(req.scene_id);
        const Ref<PackedScene> scene = scenes->get_scene_tile_scene(id);
        const bool placeholder = scenes->get_scene_tile_display_placeholder(id);
        const proto::TileSetSceneEntry entry = scene_entry(req.source_id, scenes, id);
        TileSetAction action("Remove TileSet scene tile", r.tile_set, r.root);
        action->add_do_method(scenes.ptr(), "remove_scene_tile", id);
        action->add_undo_method(scenes.ptr(), "create_scene_tile", scene, id);
        action->add_undo_method(scenes.ptr(), "set_scene_tile_display_placeholder", id, placeholder);
        action.commit();
        return proto::TileSetSceneResult{r.target, entry};
    });

    d.on<proto::method::tileSetSceneSet>([](const proto::TileSetSceneSetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const Ref<TileSetScenesCollectionSource> scenes = scenes_of(r.tile_set, req.source_id);
        ensure_scene_id(req.scene_id, scenes);
        const int32_t id = static_cast<int32_t>(req.scene_id);
        const std::string name = trim(req.property_name);
        if (name.empty())
            fail("Property name cannot be empty");
        const std::string value = trim(req.value);
        if (name == "id") {
            char *end = nullptr;
            const long long parsed = std::strtoll(value.c_str(), &end, 10);
            if (value.empty() || end != value.c_str() + value.size() || parsed < 0)
                fail("id must be an integer 0 or greater");
            if (parsed == req.scene_id)
                fail("New scene id must be different from the current scene id");
            const int32_t new_id = new_scene_id(parsed, scenes);
            TileSetAction action("Rename TileSet scene tile", r.tile_set, r.root);
            action->add_do_method(scenes.ptr(), "set_scene_tile_id", id, new_id);
            action->add_undo_method(scenes.ptr(), "set_scene_tile_id", new_id, id);
            action.commit();
            return proto::TileSetSceneResult{r.target, scene_entry(req.source_id, scenes, new_id)};
        }
        if (name == "scene") {
            const Ref<PackedScene> scene = load_scene(req.value);
            const Ref<PackedScene> old_scene = scenes->get_scene_tile_scene(id);
            TileSetAction action("Set TileSet scene tile scene", r.tile_set, r.root);
            action->add_do_method(scenes.ptr(), "set_scene_tile_scene", id, scene);
            action->add_undo_method(scenes.ptr(), "set_scene_tile_scene", id, old_scene);
            action.commit();
        } else if (name == "display_placeholder") {
            std::string lower = value;
            for (auto &c : lower)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            bool placeholder = false;
            if (lower == "true" || lower == "yes" || lower == "1")
                placeholder = true;
            else if (lower != "false" && lower != "no" && lower != "0")
                fail(name + " must be true or false");
            const bool old_placeholder = scenes->get_scene_tile_display_placeholder(id);
            TileSetAction action("Set TileSet scene tile placeholder", r.tile_set, r.root);
            action->add_do_method(scenes.ptr(), "set_scene_tile_display_placeholder", id, placeholder);
            action->add_undo_method(scenes.ptr(), "set_scene_tile_display_placeholder", id, old_placeholder);
            action.commit();
        } else {
            fail("Unsupported scene tile property: " + name);
        }
        return proto::TileSetSceneResult{r.target, scene_entry(req.source_id, scenes, id)};
    });
}

void register_proxy_handlers(Dispatcher &d) {
    d.on<proto::method::tileSetProxyList>([](const proto::TileSetProxyListRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        return proto::TileSetProxyListResult{r.target, proxy_entries(r.tile_set, req.level)};
    });

    d.on<proto::method::tileSetProxySetSource>([](const proto::TileSetProxySourceSetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        check_proxy_source(req.source_from, "source_from");
        check_proxy_source(req.source_to, "source_to");
        const int32_t from = static_cast<int32_t>(req.source_from);
        const auto previous = existing_source_proxy(r.tile_set, from);
        TileSetAction action("Set source-level Tile Proxy", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "set_source_level_tile_proxy", from, req.source_to);
        if (previous)
            add_proxy_step(action.operator->(), r.tile_set, *previous, true);
        else
            action->add_undo_method(r.tile_set.ptr(), "remove_source_level_tile_proxy", from);
        action.commit();
        return proto::TileSetProxyResult{r.target, source_proxy(req.source_from, req.source_to)};
    });

    d.on<proto::method::tileSetProxySetCoords>([](const proto::TileSetProxyCoordsSetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        check_proxy_source(req.source_from, "source_from");
        check_proxy_source(req.source_to, "source_to");
        check_proxy_coords(req.coords_from, "coords_from");
        check_proxy_coords(req.coords_to, "coords_to");
        const int32_t from = static_cast<int32_t>(req.source_from);
        const Vector2i coords_from = to_vec(req.coords_from);
        const auto previous = existing_coords_proxy(r.tile_set, from, coords_from);
        TileSetAction action("Set coords-level Tile Proxy", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "set_coords_level_tile_proxy", from, coords_from, req.source_to,
                              to_vec(req.coords_to));
        if (previous)
            add_proxy_step(action.operator->(), r.tile_set, *previous, true);
        else
            action->add_undo_method(r.tile_set.ptr(), "remove_coords_level_tile_proxy", from, coords_from);
        action.commit();
        return proto::TileSetProxyResult{
            r.target, coords_proxy(req.source_from, coords_from, req.source_to, to_vec(req.coords_to))};
    });

    d.on<proto::method::tileSetProxySetAlternative>([](const proto::TileSetProxyAlternativeSetRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        check_proxy_source(req.source_from, "source_from");
        check_proxy_source(req.source_to, "source_to");
        check_proxy_coords(req.coords_from, "coords_from");
        check_proxy_coords(req.coords_to, "coords_to");
        check_proxy_alternative(req.alternative_from, "alternative_from");
        check_proxy_alternative(req.alternative_to, "alternative_to");
        const int32_t from = static_cast<int32_t>(req.source_from);
        const Vector2i coords_from = to_vec(req.coords_from);
        const int32_t alt_from = static_cast<int32_t>(req.alternative_from);
        const auto previous = existing_alternative_proxy(r.tile_set, from, coords_from, alt_from);
        TileSetAction action("Set alternative-level Tile Proxy", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "set_alternative_level_tile_proxy", from, coords_from, alt_from,
                              req.source_to, to_vec(req.coords_to), req.alternative_to);
        if (previous)
            add_proxy_step(action.operator->(), r.tile_set, *previous, true);
        else
            action->add_undo_method(r.tile_set.ptr(), "remove_alternative_level_tile_proxy", from, coords_from,
                                    alt_from);
        action.commit();
        return proto::TileSetProxyResult{r.target,
                                         alternative_proxy(req.source_from, coords_from, req.alternative_from,
                                                           req.source_to, to_vec(req.coords_to), req.alternative_to)};
    });

    d.on<proto::method::tileSetProxyRemoveSource>([](const proto::TileSetProxySourceRemoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        check_proxy_source(req.source_from, "source_from");
        const int32_t from = static_cast<int32_t>(req.source_from);
        const auto proxy = existing_source_proxy(r.tile_set, from);
        if (!proxy)
            fail("Source-level TileSet proxy does not exist: " + std::to_string(req.source_from));
        TileSetAction action("Remove source-level Tile Proxy", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "remove_source_level_tile_proxy", from);
        add_proxy_step(action.operator->(), r.tile_set, *proxy, true);
        action.commit();
        return proto::TileSetProxyResult{r.target, *proxy};
    });

    d.on<proto::method::tileSetProxyRemoveCoords>([](const proto::TileSetProxyCoordsRemoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        check_proxy_source(req.source_from, "source_from");
        check_proxy_coords(req.coords_from, "coords_from");
        const int32_t from = static_cast<int32_t>(req.source_from);
        const Vector2i coords_from = to_vec(req.coords_from);
        const auto proxy = existing_coords_proxy(r.tile_set, from, coords_from);
        if (!proxy)
            fail("Coords-level TileSet proxy does not exist: " + std::to_string(req.source_from) + " " +
                 coords_text(req.coords_from));
        TileSetAction action("Remove coords-level Tile Proxy", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "remove_coords_level_tile_proxy", from, coords_from);
        add_proxy_step(action.operator->(), r.tile_set, *proxy, true);
        action.commit();
        return proto::TileSetProxyResult{r.target, *proxy};
    });

    d.on<proto::method::tileSetProxyRemoveAlternative>([](const proto::TileSetProxyAlternativeRemoveRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        check_proxy_source(req.source_from, "source_from");
        check_proxy_coords(req.coords_from, "coords_from");
        check_proxy_alternative(req.alternative_from, "alternative_from");
        const int32_t from = static_cast<int32_t>(req.source_from);
        const Vector2i coords_from = to_vec(req.coords_from);
        const int32_t alt_from = static_cast<int32_t>(req.alternative_from);
        const auto proxy = existing_alternative_proxy(r.tile_set, from, coords_from, alt_from);
        if (!proxy)
            fail("Alternative-level TileSet proxy does not exist: " + std::to_string(req.source_from) + " " +
                 coords_text(req.coords_from) + " " + std::to_string(req.alternative_from));
        TileSetAction action("Remove alternative-level Tile Proxy", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "remove_alternative_level_tile_proxy", from, coords_from, alt_from);
        add_proxy_step(action.operator->(), r.tile_set, *proxy, true);
        action.commit();
        return proto::TileSetProxyResult{r.target, *proxy};
    });

    d.on<proto::method::tileSetProxyClear>([](const proto::TileSetProxyClearRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const auto before = proxy_entries(r.tile_set, std::nullopt);
        TileSetAction action("Clear TileSet Proxies", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "clear_tile_proxies");
        for (const auto &e : before)
            add_proxy_step(action.operator->(), r.tile_set, e, true);
        action.commit();
        return proto::TileSetProxyClearResult{r.target, static_cast<std::int64_t>(before.size()), 0};
    });

    d.on<proto::method::tileSetProxyCleanup>([](const proto::TileSetProxyClearRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        const auto before = proxy_entries(r.tile_set, std::nullopt);
        TileSetAction action("Cleanup invalid TileSet Proxies", r.tile_set, r.root);
        action->add_do_method(r.tile_set.ptr(), "cleanup_invalid_tile_proxies");
        action->add_undo_method(r.tile_set.ptr(), "clear_tile_proxies");
        for (const auto &e : before)
            add_proxy_step(action.operator->(), r.tile_set, e, true);
        action.commit();
        const auto remaining = static_cast<std::int64_t>(proxy_entries(r.tile_set, std::nullopt).size());
        return proto::TileSetProxyClearResult{
            r.target, std::max<std::int64_t>(0, static_cast<std::int64_t>(before.size()) - remaining), remaining};
    });

    d.on<proto::method::tileSetProxyMap>([](const proto::TileSetProxyMapRequest &req) {
        const ResolvedTileSet r = tile::resolve_tileset(req.target);
        check_proxy_source(req.source, "source");
        check_proxy_coords(req.coords, "coords");
        check_proxy_alternative(req.alternative, "alternative");
        const Array mapped = r.tile_set->map_tile_proxy(static_cast<int32_t>(req.source), to_vec(req.coords),
                                                        static_cast<int32_t>(req.alternative));
        if (mapped.size() < 3)
            fail("TileSet returned an invalid proxy mapping");
        proto::TileSetProxyMapResult out;
        out.target = r.target;
        out.input.source_id = req.source;
        out.input.coords = req.coords;
        out.input.alternative = req.alternative;
        out.output.source_id = int64_t(mapped[0]);
        out.output.coords = to_proto(Vector2i(mapped[1]));
        out.output.alternative = int64_t(mapped[2]);
        out.changed = out.input.source_id != out.output.source_id || out.input.coords.x != out.output.coords.x ||
                      out.input.coords.y != out.output.coords.y || out.input.alternative != out.output.alternative;
        return out;
    });
}

} // namespace

void register_tileset_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    register_source_handlers(d);
    register_tile_handlers(d);
    register_alternative_handlers(d);
    register_scene_handlers_(d);
    register_proxy_handlers(d);
}

} // namespace xo
