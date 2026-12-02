// gridmap verbs (port of CommandsXo/xoCmdGridMap.swift).
#include <cmath>
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

/// A cell as one token, "X,Y,Z" or "X Y Z" (parseGridCoord).
proto::GridMapCoord parse_coord(const std::string &text, const std::string &label) {
    std::vector<double> values;
    bool ok = true;
    std::string part;
    auto flush = [&] {
        if (part.empty())
            return;
        char *end = nullptr;
        const double v = std::strtod(part.c_str(), &end);
        if (end != part.c_str() + part.size() || !std::isfinite(v))
            ok = false;
        values.push_back(v);
        part.clear();
    };
    for (char c : text) {
        if (c == ',' || c == ' ')
            flush();
        else
            part += c;
    }
    flush();
    if (!ok || values.size() != 3)
        throw XoError(label + " takes 3 numbers, such as \"1,2,3\"", exit_code::Usage);
    for (double v : values) {
        if (std::round(v) != v || std::fabs(v) > 2e9)
            throw XoError(label + " takes integer coordinates", exit_code::Usage);
    }
    proto::GridMapCoord c;
    c.x = static_cast<std::int64_t>(values[0]);
    c.y = static_cast<std::int64_t>(values[1]);
    c.z = static_cast<std::int64_t>(values[2]);
    return c;
}

Fields cell_fields(const json &c) { return fields_of(c, {"x", "y", "z", "item", "item_name", "orientation"}); }

Fields cells_fields(const json &r) {
    return {{"grid_map_path", field_text(r.value("grid_map_path", json()))},
            {"changed", field_text(r.value("changed", json(0)))},
            {"cells", std::to_string(r.value("cells", json::array()).size())},
            {"truncated", field_text(r.value("truncated", json(false)))}};
}

/// `cell get/set/erase` print the cell only, the same as Swift.
void print_cell(const json &r) {
    const json cell = r.value("cell", json::object());
    print_object(cell, cell_fields(cell));
}

void print_cells(const json &r) { print_object(r, cells_fields(r)); }

const char *const kGridMapHelp = "Absolute GridMap path in the active scene.";

} // namespace

void add_gridmap_commands(CLI::App &app) {
    auto *gridmap = app.add_subcommand("gridmap", "GridMap cells, regions, orientation, and MeshLibrary items.");
    gridmap->footer("Cells are integer map coordinates given as one token, X,Y,Z (negatives allowed). Items are "
                    "MeshLibrary ids or names; edits are undoable.");
    gridmap->require_subcommand(1);

    auto *cell = gridmap->add_subcommand("cell", "Read, set, or erase one cell.");
    cell->require_subcommand(1);

    struct CellArgs {
        std::string grid_map, at;
        std::string item;
        std::int64_t orientation = 0;
    };
    auto g = std::make_shared<CellArgs>();
    auto *get = cell->add_subcommand("get", "Show the item and orientation of a cell.");
    get->add_option("grid_map", g->grid_map, kGridMapHelp)->required();
    get->add_option("--at", g->at, "Cell as one token: X,Y,Z.")->required();
    get->callback([g] {
        proto::GridMapCellRequest req;
        req.grid_map_path = g->grid_map;
        req.cell = parse_coord(g->at, "--at");
        print_cell(call<proto::method::gridMapCellGet>(req));
    });

    auto s = std::make_shared<CellArgs>();
    auto *set = cell->add_subcommand("set", "Place a MeshLibrary item in a cell.");
    set->add_option("grid_map", s->grid_map, kGridMapHelp)->required();
    set->add_option("--at", s->at, "Cell as one token: X,Y,Z.")->required();
    set->add_option("--item", s->item, "MeshLibrary item id or name.")->required();
    set->add_option("--orientation", s->orientation, "Orthogonal orientation index 0-23.")->capture_default_str();
    set->callback([s] {
        proto::GridMapCellSetRequest req;
        req.grid_map_path = s->grid_map;
        req.cell = parse_coord(s->at, "--at");
        req.item = s->item;
        req.orientation = s->orientation;
        print_cell(call<proto::method::gridMapCellSet>(req));
    });

    auto e = std::make_shared<CellArgs>();
    auto *erase = cell->add_subcommand("erase", "Empty a cell.");
    erase->add_option("grid_map", e->grid_map, kGridMapHelp)->required();
    erase->add_option("--at", e->at, "Cell as one token: X,Y,Z.")->required();
    erase->callback([e] {
        proto::GridMapCellSetRequest req;
        req.grid_map_path = e->grid_map;
        req.cell = parse_coord(e->at, "--at");
        print_cell(call<proto::method::gridMapCellSet>(req));
    });

    struct FillArgs {
        std::string grid_map, from, to;
        std::optional<std::string> item;
        std::int64_t orientation = 0;
    };
    auto f = std::make_shared<FillArgs>();
    auto *fill = gridmap->add_subcommand("fill", "Fill (or erase, without --item) every cell in a box region.");
    fill->add_option("grid_map", f->grid_map, kGridMapHelp)->required();
    fill->add_option("--from", f->from, "Region corner as one token: X,Y,Z.")->required();
    fill->add_option("--to", f->to, "Opposite corner as one token: X,Y,Z.")->required();
    fill->add_option("--item", f->item, "MeshLibrary item id or name; omit to erase.");
    fill->add_option("--orientation", f->orientation, "Orthogonal orientation index 0-23.")->capture_default_str();
    fill->callback([f] {
        proto::GridMapFillRequest req;
        req.grid_map_path = f->grid_map;
        req.from = parse_coord(f->from, "--from");
        req.to = parse_coord(f->to, "--to");
        req.item = f->item;
        req.orientation = f->orientation;
        print_cells(call<proto::method::gridMapFill>(req));
    });

    auto cl = std::make_shared<proto::GridMapPathRequest>();
    auto *clear = gridmap->add_subcommand("clear", "Erase every cell of a GridMap.");
    clear->add_option("grid_map", cl->grid_map_path, kGridMapHelp)->required();
    clear->callback([cl] { print_cells(call<proto::method::gridMapClear>(*cl)); });

    auto u = std::make_shared<proto::GridMapUsedRequest>();
    u->limit = 5000;
    auto *used = gridmap->add_subcommand("used", "List used cells, optionally only those holding one item.");
    used->add_option("grid_map", u->grid_map_path, kGridMapHelp)->required();
    used->add_option("--item", u->item, "MeshLibrary item id or name.");
    used->add_option("--limit", u->limit, "Maximum cells to return.")->capture_default_str();
    used->callback([u] {
        json r = call<proto::method::gridMapUsed>(*u);
        if (options().format() == OutputFormat::Json) {
            print_json(r);
            return;
        }
        const json cells = r.value("cells", json::array());
        std::vector<Fields> rows;
        for (const auto &c : cells)
            rows.push_back(cell_fields(c));
        print_list(cells, rows);
    });

    auto lb = std::make_shared<proto::GridMapPathRequest>();
    auto *library =
        gridmap->add_subcommand("library", "List the GridMap's MeshLibrary items (id, name, mesh, shapes, navmesh).");
    library->add_option("grid_map", lb->grid_map_path, kGridMapHelp)->required();
    library->callback([lb] {
        json r = call<proto::method::gridMapLibrary>(*lb);
        if (options().format() == OutputFormat::Json) {
            print_json(r);
            return;
        }
        const json items = r.value("items", json::array());
        std::vector<Fields> rows;
        for (const auto &i : items)
            rows.push_back(fields_of(i, {"id", "name", "mesh", "shape_count", "has_navigation_mesh"}));
        print_list(items, rows);
    });

    struct OrientArgs {
        std::string grid_map, at;
        std::optional<std::string> to, basis;
        std::optional<std::int64_t> orientation;
    };
    auto o = std::make_shared<OrientArgs>();
    auto *orient =
        gridmap->add_subcommand("orient", "Set the orientation of a cell or a box region, by index or by Basis.");
    orient->add_option("grid_map", o->grid_map, kGridMapHelp)->required();
    orient->add_option("--at", o->at, "Cell as one token: X,Y,Z.")->required();
    orient->add_option("--to", o->to, "Opposite corner as one token, X,Y,Z, to orient a region.");
    orient->add_option("--orientation", o->orientation, "Orthogonal orientation index 0-23.");
    orient->add_option("--basis", o->basis, "Basis literal, such as 'Basis(0,0,1, 0,1,0, -1,0,0)'.");
    orient->callback([o] {
        if (o->orientation.has_value() == o->basis.has_value())
            throw XoError("Pass exactly one of --orientation or --basis.", exit_code::Usage);
        proto::GridMapOrientRequest req;
        req.grid_map_path = o->grid_map;
        req.from = parse_coord(o->at, "--at");
        if (o->to)
            req.to = parse_coord(*o->to, "--to");
        req.orientation = o->orientation;
        req.basis = o->basis;
        print_cells(call<proto::method::gridMapOrient>(req));
    });
}

} // namespace xo::cli
