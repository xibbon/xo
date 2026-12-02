// tilemap verbs (port of CommandsXo/xoCmdTileMap.swift).
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"
#include "tile_parsing.hpp"

namespace xo::cli {

namespace {

using tile::parse_rect2i;
using tile::parse_vector2i;
using tile::vector_text;

const char *kLayerHelp = "TileMapLayer node path in the active scene.";

std::string text(const json &object, const char *key) {
    return object.is_object() && object.contains(key) ? field_text(object[key]) : "";
}

// ---------------------------------------------------------------------------
// Output (the xoOutputFields of xoCmdTileMap.swift)

Fields cell_fields(const json &c) {
    return {{"layer_path", text(c, "layer_path")},
            {"cell", vector_text(c.value("cell", json(nullptr)))},
            {"source", text(c, "source")},
            {"coords", vector_text(c.value("coords", json(nullptr)))},
            {"alternative", text(c, "alternative")}};
}

void print_cell(const json &r) { print_object(r, cell_fields(r)); }

void print_draw(const json &r) { print_object(r, fields_of(r, {"layer_path", "changed_count"})); }

void print_selection(const json &r) {
    Fields f = fields_of(r, {"layer_path", "selected_count"});
    if (r.contains("moved_count"))
        f.push_back({"moved_count", text(r, "moved_count")});
    print_object(r, f);
}

void print_pattern(const json &r) {
    Fields f = fields_of(r, {"layer_path", "pattern_index"});
    for (const char *key : {"used_cell_count", "changed_count", "removed"})
        if (r.contains(key))
            f.push_back({key, text(r, key)});
    print_object(r, f);
}

void print_terrain_draw(const json &r) {
    print_object(r, fields_of(r, {"layer_path", "changed_count", "terrain_set", "terrain"}));
}

void print_settings(const json &r) { print_object(r, fields_of(r, {"grid", "highlight_selected"})); }

// ---------------------------------------------------------------------------
// Shared options

/// TileMapDrawTileOptions: --source, --coords, --alternative and --erase.
struct TileOptions {
    std::optional<std::int64_t> source;
    std::optional<std::string> coords;
    std::int64_t alternative = 0;
    bool erase = false;

    void add(CLI::App *cmd) {
        cmd->add_option("--source", source, "TileSet source id.");
        cmd->add_option("--coords", coords, "Atlas coordinate of the tile as X,Y.");
        cmd->add_option("--alternative", alternative, "Alternative tile id.")->capture_default_str();
        cmd->add_flag("--erase", erase, "Erase the cells. Do not paint the tile.");
    }

    void validate() const {
        if (!erase) {
            if (!source)
                throw XoError("--source is required unless --erase is used", exit_code::Usage);
            if (!coords)
                throw XoError("--coords is required unless --erase is used", exit_code::Usage);
        }
    }

    std::int64_t request_source() const { return erase ? -1 : *source; }
    proto::TileVector2i request_coords() const {
        return erase ? proto::TileVector2i{-1, -1} : parse_vector2i(*coords, "--coords");
    }
};

/// TileMapTerrainDrawOptions: --terrain-set, --terrain, --type and --erase.
struct TerrainOptions {
    std::int64_t terrain_set = 0;
    std::int64_t terrain = 0;
    std::string type = "terrain";
    bool erase = false;

    void add(CLI::App *cmd) {
        cmd->add_option("--terrain-set", terrain_set, "TileSet terrain set index.")->required();
        cmd->add_option("--terrain", terrain, "TileSet terrain index.")->required();
        cmd->add_option("--type", type, "Terrain draw type: terrain, connect or path.")
            ->check(CLI::IsMember({"terrain", "connect", "path"}))
            ->capture_default_str();
        cmd->add_flag("--erase", erase, "Erase the terrain. Do not paint it.");
    }

    void validate() const {
        if (terrain_set < 0)
            throw XoError("--terrain-set must be 0 or greater", exit_code::Usage);
        if (terrain < 0)
            throw XoError("--terrain must be 0 or greater", exit_code::Usage);
    }
};

// ---------------------------------------------------------------------------
// Verbs

void add_cell(CLI::App *tilemap) {
    auto *cell = tilemap->add_subcommand("cell", "Examine and change TileMapLayer cells.");
    cell->require_subcommand(1);
    {
        struct Args {
            std::string layer, cell;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = cell->add_subcommand("get", "Read one TileMapLayer cell.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("cell", a->cell, "Cell coordinate as X,Y.")->required();
        cmd->callback([a] {
            proto::TileMapCellGetRequest req;
            req.layer_path = a->layer;
            req.cell = parse_vector2i(a->cell, "cell");
            print_cell(call<proto::method::tileMapCellGet>(req));
        });
    }
    {
        struct Args {
            std::string layer, cell, coords;
            std::int64_t source = 0, alternative = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = cell->add_subcommand("set", "Set one TileMapLayer cell.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("cell", a->cell, "Cell coordinate as X,Y.")->required();
        cmd->add_option("--source", a->source, "TileSet source id.")->required();
        cmd->add_option("--coords", a->coords, "Atlas coordinate of the tile as X,Y.")->required();
        cmd->add_option("--alternative", a->alternative, "Alternative tile id.")->capture_default_str();
        cmd->callback([a] {
            proto::TileMapCellSetRequest req;
            req.layer_path = a->layer;
            req.cell = parse_vector2i(a->cell, "cell");
            req.source = a->source;
            req.coords = parse_vector2i(a->coords, "--coords");
            req.alternative = a->alternative;
            print_cell(call<proto::method::tileMapCellSet>(req));
        });
    }
    {
        struct Args {
            std::string layer, cell;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = cell->add_subcommand("erase", "Erase one TileMapLayer cell.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("cell", a->cell, "Cell coordinate as X,Y.")->required();
        cmd->callback([a] {
            proto::TileMapCellGetRequest req;
            req.layer_path = a->layer;
            req.cell = parse_vector2i(a->cell, "cell");
            print_cell(call<proto::method::tileMapCellErase>(req));
        });
    }
    {
        struct Args {
            std::string layer;
            std::optional<std::string> rect;
            std::int64_t offset = 0;
            std::optional<std::int64_t> limit;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = cell->add_subcommand("list", "List the used cells of a TileMapLayer.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--rect", a->rect, "Optional cell rectangle as X,Y,W,H.");
        cmd->add_option("--offset", a->offset, "Number of cells to skip.")->capture_default_str();
        cmd->add_option("--limit", a->limit, "Maximum number of cells to show.");
        cmd->callback([a] {
            if (a->offset < 0)
                throw XoError("--offset must be 0 or greater", exit_code::Usage);
            if (a->limit && *a->limit < 0)
                throw XoError("--limit must be 0 or greater", exit_code::Usage);
            proto::TileMapCellListRequest req;
            req.layer_path = a->layer;
            if (a->rect) {
                req.rect = parse_rect2i(*a->rect, "--rect");
                if (req.rect->width < 0 || req.rect->height < 0)
                    throw XoError("--rect width and height must be 0 or greater", exit_code::Usage);
            }
            req.offset = a->offset;
            req.limit = a->limit;
            const json cells = call<proto::method::tileMapCellList>(req).value("cells", json::array());
            std::vector<Fields> rows;
            for (const auto &c : cells)
                rows.push_back(cell_fields(c));
            print_list(cells, rows);
        });
    }
}

void add_draw(CLI::App *tilemap) {
    auto *draw = tilemap->add_subcommand("draw", "Draw TileMapLayer cells.");
    draw->require_subcommand(1);
    {
        struct Args {
            std::string layer, at;
            TileOptions tile;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = draw->add_subcommand("paint", "Paint one TileMapLayer cell.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--at", a->at, "Cell coordinate as X,Y.")->required();
        a->tile.add(cmd);
        cmd->callback([a] {
            a->tile.validate();
            proto::TileMapDrawPaintRequest req;
            req.layer_path = a->layer;
            req.cell = parse_vector2i(a->at, "--at");
            req.source = a->tile.request_source();
            req.coords = a->tile.request_coords();
            req.alternative = a->tile.alternative;
            req.erase = a->tile.erase;
            print_draw(call<proto::method::tileMapDrawPaint>(req));
        });
    }
    {
        struct Args {
            std::string layer, from, to;
            TileOptions tile;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = draw->add_subcommand("line", "Draw a line of TileMapLayer cells.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--from", a->from, "Start cell coordinate as X,Y.")->required();
        cmd->add_option("--to", a->to, "End cell coordinate as X,Y.")->required();
        a->tile.add(cmd);
        cmd->callback([a] {
            a->tile.validate();
            proto::TileMapDrawLineRequest req;
            req.layer_path = a->layer;
            req.from = parse_vector2i(a->from, "--from");
            req.to = parse_vector2i(a->to, "--to");
            req.source = a->tile.request_source();
            req.coords = a->tile.request_coords();
            req.alternative = a->tile.alternative;
            req.erase = a->tile.erase;
            print_draw(call<proto::method::tileMapDrawLine>(req));
        });
    }
    {
        struct Args {
            std::string layer, from, to;
            TileOptions tile;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = draw->add_subcommand("rect", "Draw a filled rectangle of TileMapLayer cells.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--from", a->from, "First corner cell coordinate as X,Y.")->required();
        cmd->add_option("--to", a->to, "Opposite corner cell coordinate as X,Y.")->required();
        a->tile.add(cmd);
        cmd->callback([a] {
            a->tile.validate();
            proto::TileMapDrawRectRequest req;
            req.layer_path = a->layer;
            req.from = parse_vector2i(a->from, "--from");
            req.to = parse_vector2i(a->to, "--to");
            req.source = a->tile.request_source();
            req.coords = a->tile.request_coords();
            req.alternative = a->tile.alternative;
            req.erase = a->tile.erase;
            print_draw(call<proto::method::tileMapDrawRect>(req));
        });
    }
    {
        struct Args {
            std::string layer, at;
            TileOptions tile;
            bool contiguous = false;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = draw->add_subcommand("bucket", "Fill TileMapLayer cells with a bucket fill.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--at", a->at, "Start cell coordinate as X,Y.")->required();
        a->tile.add(cmd);
        cmd->add_flag("--contiguous", a->contiguous, "Fill only the same cells that touch the start cell.");
        cmd->callback([a] {
            a->tile.validate();
            proto::TileMapDrawBucketRequest req;
            req.layer_path = a->layer;
            req.cell = parse_vector2i(a->at, "--at");
            req.source = a->tile.request_source();
            req.coords = a->tile.request_coords();
            req.alternative = a->tile.alternative;
            req.erase = a->tile.erase;
            req.contiguous = a->contiguous;
            print_draw(call<proto::method::tileMapDrawBucket>(req));
        });
    }
}

void add_selection(CLI::App *tilemap) {
    auto *sel = tilemap->add_subcommand("selection", "Manage the xo selection of TileMapLayer cells.");
    sel->require_subcommand(1);
    {
        auto layer = std::make_shared<std::string>();
        auto *cmd = sel->add_subcommand("get", "Show the selected TileMapLayer cells.");
        cmd->add_option("layer_path", *layer, kLayerHelp)->required();
        cmd->callback([layer] {
            proto::TileMapSelectionGetRequest req;
            req.layer_path = *layer;
            const json r = call<proto::method::tileMapSelectionGet>(req);
            json entries = json::array();
            std::vector<Fields> rows;
            for (const auto &c : r.value("coords", json::array())) {
                json e = {{"layer_path", r.value("layer_path", "")}, {"coords", c}};
                rows.push_back({{"layer_path", text(e, "layer_path")}, {"coords", vector_text(c)}});
                entries.push_back(e);
            }
            print_list(entries, rows);
        });
    }
    {
        struct Args {
            std::string layer, coords_json;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = sel->add_subcommand("set", "Replace the selected TileMapLayer cells.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--coords-json", a->coords_json, "JSON array of coordinates, such as '[[1,2],[2,2]]'.")
            ->required();
        cmd->callback([a] {
            proto::TileMapSelectionSetRequest req;
            req.coords = tile::parse_coordinate_array_json(a->coords_json);
            req.layer_path = a->layer;
            print_selection(call<proto::method::tileMapSelectionSet>(req));
        });
    }
    {
        auto layer = std::make_shared<std::string>();
        auto *cmd = sel->add_subcommand("clear", "Clear the selected TileMapLayer cells.");
        cmd->add_option("layer_path", *layer, kLayerHelp)->required();
        cmd->callback([layer] {
            proto::TileMapSelectionGetRequest req;
            req.layer_path = *layer;
            print_selection(call<proto::method::tileMapSelectionClear>(req));
        });
    }
    {
        struct Args {
            std::string layer, rect;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = sel->add_subcommand("pick", "Select the used TileMapLayer cells in a rectangle.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--rect", a->rect, "Selection rectangle as X,Y,W,H.")->required();
        cmd->callback([a] {
            proto::TileMapSelectionPickRequest req;
            req.layer_path = a->layer;
            req.rect = parse_rect2i(a->rect, "--rect");
            if (req.rect.width < 0 || req.rect.height < 0)
                throw XoError("--rect width and height must be 0 or greater", exit_code::Usage);
            print_selection(call<proto::method::tileMapSelectionPick>(req));
        });
    }
    {
        struct Args {
            std::string layer, delta;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = sel->add_subcommand("move", "Move the selected used TileMapLayer cells by a delta.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--delta", a->delta, "Move delta as DX,DY.")->required();
        cmd->callback([a] {
            proto::TileMapSelectionMoveRequest req;
            req.layer_path = a->layer;
            req.delta = parse_vector2i(a->delta, "--delta");
            print_selection(call<proto::method::tileMapSelectionMove>(req));
        });
    }
    sel->footer("xo keeps this selection. It is not the selection of the TileMap editor.");
}

void add_pattern(CLI::App *tilemap) {
    auto *pattern = tilemap->add_subcommand("pattern", "Examine and manage the TileSet patterns of a TileMapLayer.");
    pattern->require_subcommand(1);
    auto check_index = [](std::int64_t index) {
        if (index < 0)
            throw XoError("pattern index must be 0 or greater", exit_code::Usage);
    };
    {
        auto layer = std::make_shared<std::string>();
        auto *cmd = pattern->add_subcommand("list", "List the TileSet patterns of a TileMapLayer.");
        cmd->add_option("layer_path", *layer, kLayerHelp)->required();
        cmd->callback([layer] {
            proto::TileMapPatternListRequest req;
            req.layer_path = *layer;
            const json patterns = call<proto::method::tileMapPatternList>(req).value("patterns", json::array());
            std::vector<Fields> rows;
            for (const auto &p : patterns)
                rows.push_back(fields_of(p, {"layer_path", "pattern_index", "used_cell_count"}));
            print_list(patterns, rows);
        });
    }
    {
        auto layer = std::make_shared<std::string>();
        auto *cmd = pattern->add_subcommand("add-from-selection",
                                            "Save the xo selection of a TileMapLayer as a TileSet pattern.");
        cmd->add_option("layer_path", *layer, kLayerHelp)->required();
        cmd->callback([layer] {
            proto::TileMapPatternAddFromSelectionRequest req;
            req.layer_path = *layer;
            print_pattern(call<proto::method::tileMapPatternAddFromSelection>(req));
        });
    }
    {
        struct Args {
            std::string layer;
            std::int64_t index = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = pattern->add_subcommand("remove", "Remove a TileSet pattern of a TileMapLayer.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("pattern_index", a->index, "TileSet pattern index.")->required();
        cmd->callback([a, check_index] {
            check_index(a->index);
            proto::TileMapPatternRemoveRequest req;
            req.layer_path = a->layer;
            req.pattern_index = a->index;
            print_pattern(call<proto::method::tileMapPatternRemove>(req));
        });
    }
    {
        struct Args {
            std::string layer, at;
            std::int64_t index = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = pattern->add_subcommand("paint", "Paint a saved TileSet pattern into a TileMapLayer.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("pattern_index", a->index, "TileSet pattern index.")->required();
        cmd->add_option("--at", a->at, "Destination cell coordinate as X,Y.")->required();
        cmd->callback([a, check_index] {
            check_index(a->index);
            proto::TileMapPatternPaintRequest req;
            req.layer_path = a->layer;
            req.pattern_index = a->index;
            req.at = parse_vector2i(a->at, "--at");
            print_pattern(call<proto::method::tileMapPatternPaint>(req));
        });
    }
    {
        struct Args {
            std::string layer, transform;
            std::int64_t index = 0;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = pattern->add_subcommand("transform", "Rotate or flip a saved TileSet pattern.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("pattern_index", a->index, "TileSet pattern index.")->required();
        cmd->add_option("--transform", a->transform,
                        "Pattern transform: rotate-90, rotate-180, rotate-270, flip-h or flip-v.")
            ->required()
            ->check(CLI::IsMember({"rotate-90", "rotate-180", "rotate-270", "flip-h", "flip-v"}));
        cmd->callback([a, check_index] {
            check_index(a->index);
            proto::TileMapPatternTransformRequest req;
            req.layer_path = a->layer;
            req.pattern_index = a->index;
            req.transform = a->transform;
            print_pattern(call<proto::method::tileMapPatternTransform>(req));
        });
    }
}

void add_terrain(CLI::App *tilemap) {
    auto *terrain = tilemap->add_subcommand("terrain", "Examine and paint the TileSet terrains of a TileMapLayer.");
    terrain->require_subcommand(1);
    {
        auto layer = std::make_shared<std::string>();
        auto *cmd = terrain->add_subcommand("list", "List the TileSet terrains of a TileMapLayer.");
        cmd->add_option("layer_path", *layer, kLayerHelp)->required();
        cmd->callback([layer] {
            proto::TileMapTerrainListRequest req;
            req.layer_path = *layer;
            const json terrains = call<proto::method::tileMapTerrainList>(req).value("terrains", json::array());
            std::vector<Fields> rows;
            for (const auto &t : terrains)
                rows.push_back(fields_of(t, {"layer_path", "terrain_set", "terrain", "name", "mode"}));
            print_list(terrains, rows);
        });
    }
    {
        struct Args {
            std::string layer, at;
            TerrainOptions terrain;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = terrain->add_subcommand("paint", "Paint terrain on one TileMapLayer cell.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--at", a->at, "Cell coordinate as X,Y.")->required();
        a->terrain.add(cmd);
        cmd->callback([a] {
            a->terrain.validate();
            proto::TileMapTerrainPaintRequest req;
            req.layer_path = a->layer;
            req.cell = parse_vector2i(a->at, "--at");
            req.terrain_set = a->terrain.terrain_set;
            req.terrain = a->terrain.terrain;
            req.type = a->terrain.type;
            req.erase = a->terrain.erase;
            print_terrain_draw(call<proto::method::tileMapTerrainPaint>(req));
        });
    }
    {
        struct Args {
            std::string layer, from, to;
            TerrainOptions terrain;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = terrain->add_subcommand("line", "Paint terrain along a line of TileMapLayer cells.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--from", a->from, "Start cell coordinate as X,Y.")->required();
        cmd->add_option("--to", a->to, "End cell coordinate as X,Y.")->required();
        a->terrain.add(cmd);
        cmd->callback([a] {
            a->terrain.validate();
            proto::TileMapTerrainLineRequest req;
            req.layer_path = a->layer;
            req.from = parse_vector2i(a->from, "--from");
            req.to = parse_vector2i(a->to, "--to");
            req.terrain_set = a->terrain.terrain_set;
            req.terrain = a->terrain.terrain;
            req.type = a->terrain.type;
            req.erase = a->terrain.erase;
            print_terrain_draw(call<proto::method::tileMapTerrainLine>(req));
        });
    }
    {
        struct Args {
            std::string layer, from, to;
            TerrainOptions terrain;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = terrain->add_subcommand("rect", "Paint terrain in a rectangle of TileMapLayer cells.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--from", a->from, "First corner cell coordinate as X,Y.")->required();
        cmd->add_option("--to", a->to, "Opposite corner cell coordinate as X,Y.")->required();
        a->terrain.add(cmd);
        cmd->callback([a] {
            a->terrain.validate();
            proto::TileMapTerrainRectRequest req;
            req.layer_path = a->layer;
            req.from = parse_vector2i(a->from, "--from");
            req.to = parse_vector2i(a->to, "--to");
            req.terrain_set = a->terrain.terrain_set;
            req.terrain = a->terrain.terrain;
            req.type = a->terrain.type;
            req.erase = a->terrain.erase;
            print_terrain_draw(call<proto::method::tileMapTerrainRect>(req));
        });
    }
    {
        struct Args {
            std::string layer, at;
            TerrainOptions terrain;
            bool contiguous = false;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = terrain->add_subcommand("bucket", "Fill TileMapLayer terrain with a bucket fill.");
        cmd->add_option("layer_path", a->layer, kLayerHelp)->required();
        cmd->add_option("--at", a->at, "Start cell coordinate as X,Y.")->required();
        a->terrain.add(cmd);
        cmd->add_flag("--contiguous", a->contiguous, "Fill only the terrain cells that touch the start cell.");
        cmd->callback([a] {
            a->terrain.validate();
            proto::TileMapTerrainBucketRequest req;
            req.layer_path = a->layer;
            req.cell = parse_vector2i(a->at, "--at");
            req.terrain_set = a->terrain.terrain_set;
            req.terrain = a->terrain.terrain;
            req.type = a->terrain.type;
            req.erase = a->terrain.erase;
            req.contiguous = a->contiguous;
            print_terrain_draw(call<proto::method::tileMapTerrainBucket>(req));
        });
    }
}

/// Swift Bool(argument): only "true" and "false".
std::optional<bool> parse_bool(const std::optional<std::string> &raw, const char *option) {
    if (!raw)
        return std::nullopt;
    if (*raw == "true")
        return true;
    if (*raw == "false")
        return false;
    throw XoError(std::string(option) + " must be true or false", exit_code::Usage);
}

void add_settings(CLI::App *tilemap) {
    auto *settings = tilemap->add_subcommand("settings", "Examine and change the TileMap editor settings.");
    settings->require_subcommand(1);
    settings->add_subcommand("get", "Show the TileMap editor settings.")->callback([] {
        print_settings(call<proto::method::tileMapSettingsGet>(proto::Empty{}));
    });
    struct Args {
        std::optional<std::string> grid, highlight;
    };
    auto a = std::make_shared<Args>();
    auto *set = settings->add_subcommand("set", "Change the TileMap editor settings.");
    set->add_option("--grid", a->grid, "Show the grid of the TileMap editor (true or false).");
    set->add_option("--highlight-selected", a->highlight, "Highlight the selected TileMapLayer (true or false).");
    set->callback([a] {
        if (!a->grid && !a->highlight)
            throw XoError("Provide at least one of --grid or --highlight-selected", exit_code::Usage);
        proto::TileMapSettingsSetRequest req;
        req.grid = parse_bool(a->grid, "--grid");
        req.highlight_selected = parse_bool(a->highlight, "--highlight-selected");
        print_settings(call<proto::method::tileMapSettingsSet>(req));
    });
}

void add_convert(CLI::App *tilemap) {
    auto path = std::make_shared<std::string>();
    auto *cmd = tilemap->add_subcommand("convert", "Change a deprecated TileMap node into TileMapLayer child nodes.");
    cmd->footer("Godot 4 uses TileMapLayer nodes in place of the layers of a TileMap. This command does the same "
                "action as the \"Extract TileMap layers\" menu of the TileMap editor, and shows the paths of the "
                "new layers.");
    cmd->add_option("tile_map_path", *path, "TileMap node path in the active scene.")->required();
    cmd->callback([path] {
        proto::TileMapConvertRequest req;
        req.tile_map_path = *path;
        const json r = call<proto::method::tileMapConvert>(req);
        std::string paths;
        for (const auto &p : r.value("layer_paths", json::array()))
            paths += (paths.empty() ? "" : ",") + p.get<std::string>();
        print_object(r, {{"tile_map_path", text(r, "tile_map_path")},
                         {"converted_layer_count", text(r, "converted_layer_count")},
                         {"layer_paths", paths}});
    });
}

} // namespace

void add_tilemap_commands(CLI::App &app) {
    auto *tilemap = app.add_subcommand(
        "tilemap", "Examine and manage TileMapLayer cells, patterns, terrains, conversion and editor settings.");
    tilemap->require_subcommand(1);
    add_cell(tilemap);
    add_draw(tilemap);
    add_selection(tilemap);
    add_pattern(tilemap);
    add_terrain(tilemap);
    add_convert(tilemap);
    add_settings(tilemap);
    // Set after the subcommands: CLI11 copies the footer to new subcommands.
    tilemap->footer("The TileMap commands work on TileMapLayer nodes in the active scene. Use `xo tilemap convert` "
                    "on a deprecated TileMap node, then use the cell, draw, selection, pattern, terrain and "
                    "settings commands on the new TileMapLayer nodes. To edit a TileSet resource, use `xo tileset`.");
}

} // namespace xo::cli
