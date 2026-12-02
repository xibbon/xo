// tileset verbs (port of CommandsXo/xoCmdTileSet.swift).
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"
#include "tile_parsing.hpp"

namespace xo::cli {

namespace {

using tile::parse_vector2i;
using tile::vector_text;

// ---------------------------------------------------------------------------
// Target

struct Target {
    std::string resource;
    std::string node;
};

void add_target(CLI::App *cmd, Target &t) {
    cmd->add_option("--resource", t.resource, "TileSet resource path, such as res://tiles/world.tres.");
    cmd->add_option("--node", t.node, "TileMapLayer node path. The command uses the tile_set of this node.");
}

/// TileSetTargetOptions.validate and requestTarget.
proto::TileSetTarget target_of(const Target &t) {
    if (t.resource.empty() == t.node.empty())
        throw XoError("Provide exactly one of --resource PATH or --node PATH", exit_code::Usage);
    proto::TileSetTarget out;
    if (!t.resource.empty())
        out.resource_path = t.resource;
    else
        out.node_path = t.node;
    return out;
}

// ---------------------------------------------------------------------------
// Output (the xoOutputFields of xoCmdTileSet.swift)

std::string text(const json &object, const char *key) {
    return object.is_object() && object.contains(key) ? field_text(object[key]) : "";
}

Fields source_entry_fields(const json &s) {
    return {{"source_id", text(s, "source_id")},     {"type", text(s, "type")},
            {"name", text(s, "name")},               {"texture_path", text(s, "texture_path")},
            {"scene_count", text(s, "scene_count")}, {"tile_count", text(s, "tile_count")}};
}

Fields tile_entry_fields(const json &t) {
    return {{"source_id", text(t, "source_id")},
            {"coords", vector_text(t.value("coords", json(nullptr)))},
            {"alternative", text(t, "alternative")},
            {"size", vector_text(t.value("size", json(nullptr)))},
            {"frame_count", text(t, "frame_count")}};
}

Fields scene_entry_fields(const json &s) {
    return {{"source_id", text(s, "source_id")},
            {"scene_id", text(s, "scene_id")},
            {"scene_path", text(s, "scene_path")},
            {"display_placeholder", text(s, "display_placeholder")}};
}

Fields proxy_entry_fields(const json &p) {
    return {{"level", text(p, "level")},
            {"source_from", text(p, "source_from")},
            {"coords_from", vector_text(p.value("coords_from", json(nullptr)))},
            {"alternative_from", text(p, "alternative_from")},
            {"source_to", text(p, "source_to")},
            {"coords_to", vector_text(p.value("coords_to", json(nullptr)))},
            {"alternative_to", text(p, "alternative_to")}};
}

Fields with_target(const json &result, Fields fields) {
    fields.insert(fields.begin(), {"target", text(result, "target")});
    return fields;
}

void print_rows(const json &items, Fields (*fields)(const json &)) {
    std::vector<Fields> rows;
    for (const auto &item : items)
        rows.push_back(fields(item));
    print_list(items, rows);
}

void print_source_result(const json &r) {
    print_object(r, with_target(r, source_entry_fields(r.value("source", json::object()))));
}

void print_tile_result(const json &r) { print_object(r, with_target(r, tile_entry_fields(r.value("tile", json::object())))); }

void print_scene_result(const json &r) {
    print_object(r, with_target(r, scene_entry_fields(r.value("scene", json::object()))));
}

void print_proxy_result(const json &r) {
    print_object(r, with_target(r, proxy_entry_fields(r.value("proxy", json::object()))));
}

void print_proxy_clear(const json &r) { print_object(r, fields_of(r, {"target", "removed_count", "remaining_count"})); }

/// One row for each property: TileSetSourcePropertyOutput and
/// TileSetTilePropertyOutput in the Swift CLI. The JSON keys are snake_case.
void print_property_rows(const json &r, bool with_coords) {
    json rows = json::array();
    std::vector<Fields> table;
    for (const auto &p : r.value("properties", json::array())) {
        json row = {{"target", r.value("target", "")},
                    {"source_id", r.value("source_id", json(nullptr))},
                    {"property_name", p.value("name", "")},
                    {"value", p.value("value", "")}};
        Fields f = {{"target", text(row, "target")}, {"source_id", text(row, "source_id")}};
        if (with_coords) {
            row["coords"] = r.value("coords", json(nullptr));
            row["alternative"] = r.value("alternative", json(nullptr));
            f.push_back({"coords", vector_text(row["coords"])});
            f.push_back({"alternative", text(row, "alternative")});
        }
        f.push_back({"property_name", text(row, "property_name")});
        f.push_back({"value", text(row, "value")});
        rows.push_back(row);
        table.push_back(f);
    }
    print_list(rows, table);
}

// ---------------------------------------------------------------------------
// Verbs

void add_info(CLI::App *tileset) {
    auto t = std::make_shared<Target>();
    auto *cmd = tileset->add_subcommand("info", "Show summary data of a TileSet.");
    add_target(cmd, *t);
    cmd->callback([t] {
        proto::TileSetInfoRequest req;
        req.target = target_of(*t);
        const json r = call<proto::method::tileSetInfo>(req);
        print_object(r, {{"target", text(r, "target")},
                         {"tile_size", vector_text(r.value("tile_size", json(nullptr)))},
                         {"source_count", text(r, "source_count")},
                         {"terrain_set_count", text(r, "terrain_set_count")},
                         {"custom_data_layer_count", text(r, "custom_data_layer_count")},
                         {"pattern_count", text(r, "pattern_count")}});
    });
}

void add_source(CLI::App *tileset) {
    auto *source = tileset->add_subcommand("source", "Examine and change TileSet sources.");
    source->require_subcommand(1);

    {
        auto t = std::make_shared<Target>();
        auto *cmd = source->add_subcommand("list", "List the sources of a TileSet.");
        add_target(cmd, *t);
        cmd->callback([t] {
            proto::TileSetSourceListRequest req;
            req.target = target_of(*t);
            print_rows(call<proto::method::tileSetSourceList>(req).value("sources", json::array()), source_entry_fields);
        });
    }
    {
        struct Args {
            Target t;
            std::string texture;
            std::optional<std::int64_t> source_id;
            std::optional<std::string> region;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = source->add_subcommand("add-atlas", "Add an atlas source to a TileSet.");
        add_target(cmd, a->t);
        cmd->add_option("texture_path", a->texture, "Texture resource path for the atlas source.")->required();
        cmd->add_option("--source-id", a->source_id, "Source id to use. The default is the next available id.");
        cmd->add_option("--texture-region-size", a->region,
                        "Texture region size as X,Y. The default is the tile size of the TileSet.");
        cmd->callback([a] {
            proto::TileSetSourceAddAtlasRequest req;
            req.target = target_of(a->t);
            req.texture_path = a->texture;
            req.source_id = a->source_id;
            if (a->region)
                req.texture_region_size = parse_vector2i(*a->region, "--texture-region-size");
            print_source_result(call<proto::method::tileSetSourceAddAtlas>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::optional<std::int64_t> source_id;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = source->add_subcommand("add-scenes", "Add a scenes collection source to a TileSet.");
        add_target(cmd, a->t);
        cmd->add_option("--source-id", a->source_id, "Source id to use. The default is the next available id.");
        cmd->callback([a] {
            proto::TileSetSourceAddScenesRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            print_source_result(call<proto::method::tileSetSourceAddScenes>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = source->add_subcommand("remove", "Remove a TileSet source.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "Id of the TileSet source to remove.")->required();
        cmd->callback([a] {
            proto::TileSetSourceRemoveRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            print_source_result(call<proto::method::tileSetSourceRemove>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::vector<std::string> properties;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = source->add_subcommand("get", "Read the properties of a TileSet source.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet source id.")->required();
        cmd->add_option("properties", a->properties,
                        "Optional source property names. If you do not give names, all public properties show.");
        cmd->callback([a] {
            proto::TileSetSourceGetRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            if (!a->properties.empty())
                req.properties = a->properties;
            print_property_rows(call<proto::method::tileSetSourceGet>(req), false);
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string property;
            std::string value;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = source->add_subcommand("set", "Set a property of a TileSet source.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet source id.")->required();
        cmd->add_option("property_name", a->property, "Source property name.")->required();
        cmd->add_option("value", a->value, "New value as a Godot Variant string.")->required();
        cmd->callback([a] {
            proto::TileSetSourceSetRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.property_name = a->property;
            req.value = a->value;
            const json r = call<proto::method::tileSetSourceSet>(req);
            print_object(r, fields_of(r, {"target", "source_id", "property_name", "value"}));
        });
    }
    {
        struct Args {
            Target t;
            std::vector<std::int64_t> source_ids;
            std::string output_image;
            std::int64_t max_columns = 8;
            bool delete_originals = false;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = source->add_subcommand("merge", "Merge atlas sources into one new atlas source.");
        cmd->footer("The command combines the atlas sources, saves the new texture to --output-image, and adds the "
                    "merged atlas source to the same TileSet. Use --delete-originals only when you are sure that the "
                    "merged source is the correct replacement.");
        add_target(cmd, a->t);
        cmd->add_option("source_ids", a->source_ids, "Ids of the TileSet atlas sources to merge.");
        cmd->add_option("--output-image", a->output_image,
                        "Project image path for the new atlas texture, such as res://tiles/merged.png.")
            ->required();
        cmd->add_option("--max-columns", a->max_columns, "Maximum number of atlas columns in the merged texture.")
            ->capture_default_str();
        cmd->add_flag("--delete-originals", a->delete_originals,
                      "Remove the original atlas sources after the merged source is added.");
        cmd->callback([a] {
            if (a->source_ids.empty())
                throw XoError("Provide at least one SOURCE_ID", exit_code::Usage);
            if (a->max_columns <= 0)
                throw XoError("--max-columns must be greater than 0", exit_code::Usage);
            proto::TileSetSourceMergeRequest req;
            req.target = target_of(a->t);
            req.source_ids = a->source_ids;
            req.output_image_path = a->output_image;
            req.max_columns = a->max_columns;
            req.delete_originals = a->delete_originals;
            const json r = call<proto::method::tileSetSourceMerge>(req);
            print_object(r, fields_of(r, {"target", "source_id", "output_image_path", "merged_source_count",
                                          "deleted_originals"}));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string output;
            std::int64_t max_size = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = source->add_subcommand("export-image",
                                           "Save the texture of an atlas source as a PNG file. You can make it smaller.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("output", a->output, "Local output path for the PNG file.")->required();
        cmd->add_option("--max-size", a->max_size,
                        "Make the image smaller so that the longest side is not more than this number of pixels "
                        "(0 keeps the original size).")
            ->capture_default_str();
        cmd->callback([a] {
            proto::TileSetExportImageRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.max_size = a->max_size;
            const json r = call<proto::method::tileSetExportImage>(req);
            const std::string bytes = tile::base64_decode(r.value("image_base64", ""));
            if (bytes.empty())
                throw XoError("the editor returned an unreadable image");
            std::error_code ec;
            const std::filesystem::path path = std::filesystem::absolute(a->output, ec).lexically_normal();
            std::ofstream out(path, std::ios::binary);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            out.close();
            if (!out)
                throw XoError("could not write " + path.string());
            json output = {{"source_id", r.value("source_id", json(nullptr))},
                           {"width", r.value("width", json(nullptr))},
                           {"height", r.value("height", json(nullptr))},
                           {"original_width", r.value("original_width", json(nullptr))},
                           {"original_height", r.value("original_height", json(nullptr))},
                           {"output_path", path.string()}};
            if (r.contains("texture_path"))
                output["texture_path"] = r["texture_path"];
            print_object(output, {{"source_id", text(output, "source_id")},
                                  {"texture_path", text(output, "texture_path")},
                                  {"size", text(output, "width") + "x" + text(output, "height")},
                                  {"original_size", text(output, "original_width") + "x" +
                                                        text(output, "original_height")},
                                  {"output_path", path.string()}});
        });
    }
}

void add_tile(CLI::App *tileset) {
    auto *tile_cmd = tileset->add_subcommand("tile", "Examine and change the atlas tiles of a TileSet.");
    tile_cmd->require_subcommand(1);

    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            bool alternatives = false;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand("list", "List the atlas tiles of one TileSet source.");
        cmd->footer("The list shows the base atlas tile at each coordinate. Add --alternatives to also show the "
                    "alternative tile ids of each base tile.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_flag("--alternatives", a->alternatives, "Show the alternative tile ids also.");
        cmd->callback([a] {
            proto::TileSetTileListRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.include_alternatives = a->alternatives;
            print_rows(call<proto::method::tileSetTileList>(req).value("tiles", json::array()), tile_entry_fields);
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
            std::string size = "1,1";
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand("create", "Create one base atlas tile.");
        cmd->footer("The coordinate is the top-left atlas cell. The size is in atlas cells, not in pixels. The "
                    "default size is one cell.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate of the tile as X,Y.")->required();
        cmd->add_option("--size", a->size, "Tile size in atlas cells as X,Y.")->capture_default_str();
        cmd->callback([a] {
            proto::TileSetTileCreateRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            req.size = parse_vector2i(a->size, "--size");
            print_tile_result(call<proto::method::tileSetTileCreate>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand("remove", "Remove one base atlas tile.");
        cmd->footer("When you remove a base tile, the command also removes the TileData and the alternatives of "
                    "that atlas coordinate.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate of the tile as X,Y.")->required();
        cmd->callback([a] {
            proto::TileSetTileRemoveRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            print_tile_result(call<proto::method::tileSetTileRemove>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
            std::string new_coords;
            std::optional<std::string> new_size;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand("move", "Move one base atlas tile, or change its size.");
        cmd->footer("The coordinates are atlas cells. If you do not give --new-size, the tile keeps its size.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Current atlas coordinate of the tile as X,Y.")->required();
        cmd->add_option("new_coords", a->new_coords, "New atlas coordinate of the tile as X,Y.")->required();
        cmd->add_option("--new-size", a->new_size,
                        "New tile size in atlas cells as X,Y. The default is the current size.");
        cmd->callback([a] {
            proto::TileSetTileMoveRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            req.new_coords = parse_vector2i(a->new_coords, "new_coords");
            if (a->new_size)
                req.new_size = parse_vector2i(*a->new_size, "--new-size");
            print_tile_result(call<proto::method::tileSetTileMove>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
            std::vector<std::string> properties;
            std::int64_t alternative = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand("get", "Read the TileData properties of one atlas tile.");
        cmd->footer("If you do not give property names, all public TileData properties show. Use --alternative to "
                    "read an alternative tile and not the base tile.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate of the tile as X,Y.")->required();
        cmd->add_option("properties", a->properties, "Optional TileData property names.");
        cmd->add_option("--alternative", a->alternative, "Alternative tile id. Use 0 for the base tile.")
            ->capture_default_str();
        cmd->callback([a] {
            proto::TileSetTileGetRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            req.alternative = a->alternative;
            if (!a->properties.empty())
                req.properties = a->properties;
            print_property_rows(call<proto::method::tileSetTileGet>(req), true);
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
            std::string property;
            std::string value;
            std::int64_t alternative = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand("set", "Set one TileData property of one atlas tile.");
        cmd->footer("Godot parses VALUE as a Variant string, the same as the node and resource property commands. "
                    "Put quotes around string values, for example \"Grass\". Use --alternative to change an "
                    "alternative tile.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate of the tile as X,Y.")->required();
        cmd->add_option("property_name", a->property, "TileData property name.")->required();
        cmd->add_option("value", a->value, "New value as a Godot Variant string.")->required();
        cmd->add_option("--alternative", a->alternative, "Alternative tile id. Use 0 for the base tile.")
            ->capture_default_str();
        cmd->callback([a] {
            proto::TileSetTileSetRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            req.alternative = a->alternative;
            req.property_name = a->property;
            req.value = a->value;
            const json r = call<proto::method::tileSetTileSet>(req);
            print_object(r, {{"target", text(r, "target")},
                             {"source_id", text(r, "source_id")},
                             {"coords", vector_text(r.value("coords", json(nullptr)))},
                             {"alternative", text(r, "alternative")},
                             {"property_name", text(r, "property_name")},
                             {"value", text(r, "value")}});
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string tiles_json;
            std::string property;
            std::string value;
            std::int64_t alternative = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand("set-many", "Set one TileData property on many atlas tiles.");
        cmd->footer("All the tiles get the same Variant value. --tiles-json is a JSON array of coordinates, as "
                    "arrays such as [[3,4],[4,4]] or as objects such as [{\"x\":3,\"y\":4}].");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("--tiles-json", a->tiles_json, "JSON array of coordinates, such as '[[3,4],[4,4]]'.")
            ->required();
        cmd->add_option("property_name", a->property, "TileData property name to set on each tile.")->required();
        cmd->add_option("value", a->value, "New value as a Godot Variant string.")->required();
        cmd->add_option("--alternative", a->alternative,
                        "Alternative tile id to change at each coordinate. Use 0 for the base tiles.")
            ->capture_default_str();
        cmd->callback([a] {
            proto::TileSetTileSetManyRequest req;
            req.tiles = tile::parse_coordinate_array_json(a->tiles_json);
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.alternative = a->alternative;
            req.property_name = a->property;
            req.value = a->value;
            const json r = call<proto::method::tileSetTileSetMany>(req);
            print_object(r, fields_of(r, {"target", "source_id", "alternative", "property_name", "value",
                                          "changed_count"}));
        });
    }

    struct BulkVerb {
        const char *name;
        const char *help;
        const char *footer;
        int kind;
    };
    const BulkVerb bulk[] = {
        {"auto-create", "Create the missing atlas tiles where the texture region is not transparent.",
         "The command examines the atlas texture one atlas cell at a time. It creates a base tile for each empty "
         "cell whose texture region has one or more opaque pixels.",
         0},
        {"auto-remove-transparent", "Remove the atlas tiles whose texture region is fully transparent.",
         "The command examines the base atlas tiles and removes the tiles that do not cover visible texture "
         "pixels. It also removes the alternatives of the removed base tiles.",
         1},
        {"cleanup-outside-texture", "Remove the atlas tiles that are not fully inside the source texture.",
         "Use this command after you change the atlas texture, margins, separation or region size. It removes the "
         "base atlas tiles whose atlas cells are outside the texture grid.",
         2},
    };
    for (const BulkVerb &v : bulk) {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = tile_cmd->add_subcommand(v.name, v.help);
        cmd->footer(v.footer);
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        const int kind = v.kind;
        cmd->callback([a, kind] {
            proto::TileSetTileBulkRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            const json r = kind == 0   ? call<proto::method::tileSetTileAutoCreate>(req)
                           : kind == 1 ? call<proto::method::tileSetTileAutoRemoveTransparent>(req)
                                       : call<proto::method::tileSetTileCleanupOutsideTexture>(req);
            print_object(r, fields_of(r, {"target", "source_id", "created_count", "removed_count", "tile_count"}));
        });
    }
    // Set after the subcommands: CLI11 copies the footer to new subcommands.
    tile_cmd->footer("An atlas tile command finds a tile from the TileSet target, the atlas source id, the atlas "
                     "coordinates and an optional alternative id. Use get and set to read or change TileData "
                     "properties, such as probability, modulate or terrain data.");
}

void add_alternative(CLI::App *tileset) {
    auto *alt = tileset->add_subcommand("alternative", "Manage the alternative tiles of a TileSet.");
    alt->require_subcommand(1);
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
            std::optional<std::int64_t> alternative_id;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = alt->add_subcommand("create", "Create an alternative tile id.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate of the base tile as X,Y.")->required();
        cmd->add_option("--alternative-id", a->alternative_id,
                        "Alternative id to use. The default is the next available id.");
        cmd->callback([a] {
            proto::TileSetAlternativeCreateRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            req.alternative_id = a->alternative_id;
            print_tile_result(call<proto::method::tileSetAlternativeCreate>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
            std::int64_t alternative = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = alt->add_subcommand("remove", "Remove an alternative tile id.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate of the base tile as X,Y.")->required();
        cmd->add_option("alternative", a->alternative, "Alternative tile id to remove.")->required();
        cmd->callback([a] {
            proto::TileSetAlternativeRemoveRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            req.alternative = a->alternative;
            print_tile_result(call<proto::method::tileSetAlternativeRemove>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string coords;
            std::int64_t alternative = 0;
            std::int64_t new_alternative = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = alt->add_subcommand("rename", "Change the id of an alternative tile.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet atlas source id.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate of the base tile as X,Y.")->required();
        cmd->add_option("alternative", a->alternative, "Current alternative tile id.")->required();
        cmd->add_option("new_alternative", a->new_alternative, "New alternative tile id.")->required();
        cmd->callback([a] {
            proto::TileSetAlternativeRenameRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.coords = parse_vector2i(a->coords, "coords");
            req.alternative = a->alternative;
            req.new_alternative = a->new_alternative;
            print_tile_result(call<proto::method::tileSetAlternativeRename>(req));
        });
    }
}

void add_scene(CLI::App *tileset) {
    auto *scene = tileset->add_subcommand("scene", "Manage the scene tiles of a scenes collection source.");
    scene->require_subcommand(1);
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = scene->add_subcommand("list", "List the scene tiles of a scenes collection source.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet scenes collection source id.")->required();
        cmd->callback([a] {
            proto::TileSetSceneListRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            print_rows(call<proto::method::tileSetSceneList>(req).value("scenes", json::array()), scene_entry_fields);
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::string scene_path;
            std::optional<std::int64_t> scene_id;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = scene->add_subcommand("add", "Add a scene tile to a scenes collection source.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet scenes collection source id.")->required();
        cmd->add_option("scene_path", a->scene_path, "PackedScene resource path.")->required();
        cmd->add_option("--id", a->scene_id, "Scene tile id to use. The default is the next available id.");
        cmd->callback([a] {
            proto::TileSetSceneAddRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.scene_path = a->scene_path;
            req.scene_id = a->scene_id;
            print_scene_result(call<proto::method::tileSetSceneAdd>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::int64_t scene_id = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = scene->add_subcommand("remove", "Remove a scene tile from a scenes collection source.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet scenes collection source id.")->required();
        cmd->add_option("scene_id", a->scene_id, "Scene tile id.")->required();
        cmd->callback([a] {
            proto::TileSetSceneRemoveRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.scene_id = a->scene_id;
            print_scene_result(call<proto::method::tileSetSceneRemove>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source_id = 0;
            std::int64_t scene_id = 0;
            std::string property;
            std::string value;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = scene->add_subcommand("set", "Set a property of a scene tile.");
        add_target(cmd, a->t);
        cmd->add_option("source_id", a->source_id, "TileSet scenes collection source id.")->required();
        cmd->add_option("scene_id", a->scene_id, "Scene tile id.")->required();
        cmd->add_option("property_name", a->property, "Property name: id, scene or display_placeholder.")->required();
        cmd->add_option("value", a->value, "Property value.")->required();
        cmd->callback([a] {
            proto::TileSetSceneSetRequest req;
            req.target = target_of(a->t);
            req.source_id = a->source_id;
            req.scene_id = a->scene_id;
            req.property_name = a->property;
            req.value = a->value;
            print_scene_result(call<proto::method::tileSetSceneSet>(req));
        });
    }
}

void add_proxy(CLI::App *tileset) {
    auto *proxy = tileset->add_subcommand("proxy", "Manage the tile proxies of a TileSet.");
    proxy->require_subcommand(1);
    {
        struct Args {
            Target t;
            std::optional<std::string> level;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("list", "List the tile proxies of a TileSet.");
        add_target(cmd, a->t);
        cmd->add_option("--level", a->level,
                        "Proxy level to list: source, coords or alternative. The default is all levels.")
            ->check(CLI::IsMember({"source", "coords", "alternative"}));
        cmd->callback([a] {
            proto::TileSetProxyListRequest req;
            req.target = target_of(a->t);
            req.level = a->level;
            print_rows(call<proto::method::tileSetProxyList>(req).value("proxies", json::array()), proxy_entry_fields);
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t from = 0, to = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("set-source", "Create or replace a source-level TileSet proxy.");
        add_target(cmd, a->t);
        cmd->add_option("source_from", a->from, "Source id to map from.")->required();
        cmd->add_option("source_to", a->to, "Source id to map to.")->required();
        cmd->callback([a] {
            proto::TileSetProxySourceSetRequest req;
            req.target = target_of(a->t);
            req.source_from = a->from;
            req.source_to = a->to;
            print_proxy_result(call<proto::method::tileSetProxySetSource>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t from = 0, to = 0;
            std::string coords_from, coords_to;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("set-coords", "Create or replace a coords-level TileSet proxy.");
        add_target(cmd, a->t);
        cmd->add_option("source_from", a->from, "Source id to map from.")->required();
        cmd->add_option("coords_from", a->coords_from, "Atlas coordinate to map from as X,Y.")->required();
        cmd->add_option("source_to", a->to, "Source id to map to.")->required();
        cmd->add_option("coords_to", a->coords_to, "Atlas coordinate to map to as X,Y.")->required();
        cmd->callback([a] {
            proto::TileSetProxyCoordsSetRequest req;
            req.target = target_of(a->t);
            req.source_from = a->from;
            req.coords_from = parse_vector2i(a->coords_from, "coords_from");
            req.source_to = a->to;
            req.coords_to = parse_vector2i(a->coords_to, "coords_to");
            print_proxy_result(call<proto::method::tileSetProxySetCoords>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t from = 0, to = 0, alt_from = 0, alt_to = 0;
            std::string coords_from, coords_to;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("set-alternative", "Create or replace an alternative-level TileSet proxy.");
        add_target(cmd, a->t);
        cmd->add_option("source_from", a->from, "Source id to map from.")->required();
        cmd->add_option("coords_from", a->coords_from, "Atlas coordinate to map from as X,Y.")->required();
        cmd->add_option("alternative_from", a->alt_from, "Alternative id to map from.")->required();
        cmd->add_option("source_to", a->to, "Source id to map to.")->required();
        cmd->add_option("coords_to", a->coords_to, "Atlas coordinate to map to as X,Y.")->required();
        cmd->add_option("alternative_to", a->alt_to, "Alternative id to map to.")->required();
        cmd->callback([a] {
            proto::TileSetProxyAlternativeSetRequest req;
            req.target = target_of(a->t);
            req.source_from = a->from;
            req.coords_from = parse_vector2i(a->coords_from, "coords_from");
            req.alternative_from = a->alt_from;
            req.source_to = a->to;
            req.coords_to = parse_vector2i(a->coords_to, "coords_to");
            req.alternative_to = a->alt_to;
            print_proxy_result(call<proto::method::tileSetProxySetAlternative>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t from = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("remove-source", "Remove a source-level TileSet proxy.");
        add_target(cmd, a->t);
        cmd->add_option("source_from", a->from, "Source id that the proxy maps.")->required();
        cmd->callback([a] {
            proto::TileSetProxySourceRemoveRequest req;
            req.target = target_of(a->t);
            req.source_from = a->from;
            print_proxy_result(call<proto::method::tileSetProxyRemoveSource>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t from = 0;
            std::string coords_from;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("remove-coords", "Remove a coords-level TileSet proxy.");
        add_target(cmd, a->t);
        cmd->add_option("source_from", a->from, "Source id that the proxy maps.")->required();
        cmd->add_option("coords_from", a->coords_from, "Atlas coordinate that the proxy maps, as X,Y.")->required();
        cmd->callback([a] {
            proto::TileSetProxyCoordsRemoveRequest req;
            req.target = target_of(a->t);
            req.source_from = a->from;
            req.coords_from = parse_vector2i(a->coords_from, "coords_from");
            print_proxy_result(call<proto::method::tileSetProxyRemoveCoords>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t from = 0, alt_from = 0;
            std::string coords_from;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("remove-alternative", "Remove an alternative-level TileSet proxy.");
        add_target(cmd, a->t);
        cmd->add_option("source_from", a->from, "Source id that the proxy maps.")->required();
        cmd->add_option("coords_from", a->coords_from, "Atlas coordinate that the proxy maps, as X,Y.")->required();
        cmd->add_option("alternative_from", a->alt_from, "Alternative id that the proxy maps.")->required();
        cmd->callback([a] {
            proto::TileSetProxyAlternativeRemoveRequest req;
            req.target = target_of(a->t);
            req.source_from = a->from;
            req.coords_from = parse_vector2i(a->coords_from, "coords_from");
            req.alternative_from = a->alt_from;
            print_proxy_result(call<proto::method::tileSetProxyRemoveAlternative>(req));
        });
    }
    {
        auto t = std::make_shared<Target>();
        auto *cmd = proxy->add_subcommand("clear", "Remove all the tile proxies of a TileSet.");
        add_target(cmd, *t);
        cmd->callback([t] {
            proto::TileSetProxyClearRequest req;
            req.target = target_of(*t);
            print_proxy_clear(call<proto::method::tileSetProxyClear>(req));
        });
    }
    {
        auto t = std::make_shared<Target>();
        auto *cmd = proxy->add_subcommand("cleanup", "Remove the tile proxies that are not valid.");
        add_target(cmd, *t);
        cmd->callback([t] {
            proto::TileSetProxyClearRequest req;
            req.target = target_of(*t);
            print_proxy_clear(call<proto::method::tileSetProxyCleanup>(req));
        });
    }
    {
        struct Args {
            Target t;
            std::int64_t source = 0, alternative = 0;
            std::string coords;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = proxy->add_subcommand("map", "Find the tile that the TileSet proxies map a tile to.");
        add_target(cmd, a->t);
        cmd->add_option("source", a->source, "Source id to map.")->required();
        cmd->add_option("coords", a->coords, "Atlas coordinate to map as X,Y.")->required();
        cmd->add_option("alternative", a->alternative, "Alternative id to map.")->required();
        cmd->callback([a] {
            proto::TileSetProxyMapRequest req;
            req.target = target_of(a->t);
            req.source = a->source;
            req.coords = parse_vector2i(a->coords, "coords");
            req.alternative = a->alternative;
            const json r = call<proto::method::tileSetProxyMap>(req);
            const json in = r.value("input", json::object());
            const json out = r.value("output", json::object());
            print_object(r, {{"target", text(r, "target")},
                             {"input_source", text(in, "source_id")},
                             {"input_coords", vector_text(in.value("coords", json(nullptr)))},
                             {"input_alternative", text(in, "alternative")},
                             {"output_source", text(out, "source_id")},
                             {"output_coords", vector_text(out.value("coords", json(nullptr)))},
                             {"output_alternative", text(out, "alternative")},
                             {"changed", text(r, "changed")}});
        });
    }
}

} // namespace

void add_tileset_commands(CLI::App &app) {
    auto *tileset = app.add_subcommand("tileset", "Examine and manage TileSet resources.");
    tileset->require_subcommand(1);
    add_info(tileset);
    add_source(tileset);
    add_tile(tileset);
    add_alternative(tileset);
    add_scene(tileset);
    add_proxy(tileset);
    tileset->footer("The TileSet commands work on atlas sources, tiles, alternatives, scene collections, proxies "
                    "and atlas maintenance. Give a saved TileSet with --resource, or the TileSet of a TileMapLayer "
                    "with --node. For general resource data and properties, use `xo resource`.");
}

} // namespace xo::cli
