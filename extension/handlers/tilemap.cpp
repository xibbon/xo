// tilemap requests (port of the tileMap* cases in Xogot/Mac/XogotRemoteControl.swift).
//
// Each change to the scene is one undoable editor action. The Xogot fork
// paints terrains, transforms patterns and converts TileMap nodes with
// helpers of the TileMap editor (EditorXogot.tileMapTerrainsDraw*,
// tileMapApplyTransform, tileMapConvertToLayer). Stock Godot does not expose
// them, so this file:
// - paints terrains with TileMapLayer.set_cells_terrain_connect/path, reads
//   the changed cells, puts the old cells back, and then commits the change
//   as set_cell undo steps;
// - ports TileMapLayerEditorTilesPlugin::_apply_transform for patterns;
// - ports the "Extract TileMap layers" menu action, which duplicates the
//   internal layer nodes of the TileMap.
//
// The selection of the TileMap editor is not public. As in Swift, xo keeps
// its own selection for each layer path ("command-side selection").
#include <map>
#include <set>

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_settings.hpp>
#include <godot_cpp/classes/tile_data.hpp>
#include <godot_cpp/classes/tile_map.hpp>
#include <godot_cpp/classes/tile_map_pattern.hpp>
#include <godot_cpp/classes/tile_set_atlas_source.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../tile_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

using tile::CellChange;
using tile::CellState;
using tile::ResolvedLayer;
using tile::to_proto;
using tile::to_vec;

const char *kGridSetting = "editors/tiles_editor/display_grid";
const char *kHighlightSetting = "editors/tiles_editor/highlight_selected_layer";

struct CellLess {
    bool operator()(const Vector2i &a, const Vector2i &b) const { return tile::cell_less(a, b); }
};
using CellSet = std::set<Vector2i, CellLess>;

/// The command-side selection of each layer path (tileMapSelections in Swift).
std::map<std::string, CellSet> &selections() {
    static std::map<std::string, CellSet> s;
    return s;
}

void mark_unsaved() { EditorInterface::get_singleton()->mark_scene_as_unsaved(); }

const CellState kEmpty{};

// ---------------------------------------------------------------------------
// Cell shapes

std::vector<Vector2i> line_cells(const Vector2i &start, const Vector2i &end) {
    std::vector<Vector2i> cells;
    int64_t x0 = start.x, y0 = start.y;
    const int64_t x1 = end.x, y1 = end.y;
    const int64_t dx = std::llabs(x1 - x0);
    const int64_t sx = x0 < x1 ? 1 : -1;
    const int64_t dy = -std::llabs(y1 - y0);
    const int64_t sy = y0 < y1 ? 1 : -1;
    int64_t error = dx + dy;
    while (true) {
        cells.emplace_back(static_cast<int32_t>(x0), static_cast<int32_t>(y0));
        if (x0 == x1 && y0 == y1)
            return cells;
        const int64_t doubled = 2 * error;
        if (doubled >= dy) {
            error += dy;
            x0 += sx;
        }
        if (doubled <= dx) {
            error += dx;
            y0 += sy;
        }
    }
}

std::vector<Vector2i> rect_cells(const Vector2i &start, const Vector2i &end) {
    std::vector<Vector2i> cells;
    const int32_t min_x = std::min(start.x, end.x), max_x = std::max(start.x, end.x);
    const int32_t min_y = std::min(start.y, end.y), max_y = std::max(start.y, end.y);
    for (int32_t y = min_y; y <= max_y; ++y)
        for (int32_t x = min_x; x <= max_x; ++x)
            cells.emplace_back(x, y);
    return cells;
}

std::vector<Vector2i> used_cells(TileMapLayer *layer) {
    std::vector<Vector2i> out;
    const TypedArray<Vector2i> used = layer->get_used_cells();
    for (int64_t i = 0; i < used.size(); ++i)
        out.push_back(used[i]);
    return out;
}

std::vector<Vector2i> contiguous_cells(TileMapLayer *layer, const Vector2i &start, const CellState &state) {
    const std::vector<Vector2i> used_list = used_cells(layer);
    const CellSet used(used_list.begin(), used_list.end());
    CellSet visited;
    std::vector<Vector2i> queue{start};
    std::vector<Vector2i> result;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const Vector2i cell = queue[i];
        if (!visited.insert(cell).second)
            continue;
        if (cell != start && !used.count(cell))
            continue;
        if (tile::cell_state(layer, cell) != state)
            continue;
        result.push_back(cell);
        queue.emplace_back(cell.x + 1, cell.y);
        queue.emplace_back(cell.x - 1, cell.y);
        queue.emplace_back(cell.x, cell.y + 1);
        queue.emplace_back(cell.x, cell.y - 1);
    }
    return result;
}

// ---------------------------------------------------------------------------
// Draw

proto::TileMapDrawResult apply_draw(const ResolvedLayer &r, const std::vector<Vector2i> &cells, int64_t source,
                                    const proto::TileVector2i &coords, int64_t alternative, bool erase,
                                    const std::string &undo_name) {
    if (!erase) {
        if (source < 0)
            fail("TileMap draw source must be 0 or greater");
        if (alternative < 0)
            fail("TileMap draw alternative must be 0 or greater");
    }
    CellState target = kEmpty;
    if (!erase) {
        target.source = static_cast<int32_t>(source);
        target.coords = to_vec(coords);
        target.alternative = static_cast<int32_t>(alternative);
    }
    CellSet unique(cells.begin(), cells.end());
    std::vector<CellChange> changes;
    for (const Vector2i &cell : unique) {
        const CellState old_state = tile::cell_state(r.layer, cell);
        if (old_state != target)
            changes.push_back({cell, old_state, target});
    }
    if (!changes.empty()) {
        UndoAction action(undo_name, r.root);
        tile::add_cell_steps(action.operator->(), r.layer, changes);
        action.commit();
        mark_unsaved();
    }
    proto::TileMapDrawResult out;
    out.layer_path = r.path;
    for (const auto &c : changes)
        out.cells.push_back(tile::cell_entry(r.path, r.layer, c.cell));
    out.changed_count = static_cast<std::int64_t>(out.cells.size());
    return out;
}

/// Commits cell changes (already sorted) as one action.
void commit_changes(const ResolvedLayer &r, const std::vector<CellChange> &changes, const std::string &name) {
    if (changes.empty())
        return;
    UndoAction action(name, r.root);
    tile::add_cell_steps(action.operator->(), r.layer, changes);
    action.commit();
    mark_unsaved();
}

// ---------------------------------------------------------------------------
// Terrains

Ref<TileSet> layer_tile_set(const ResolvedLayer &r) {
    const Ref<TileSet> tile_set = r.layer->get_tile_set();
    if (tile_set.is_null())
        fail("TileMapLayer has no TileSet assigned: " + r.path);
    return tile_set;
}

std::string terrain_mode_name(TileSet::TerrainMode mode) {
    switch (static_cast<int>(mode)) {
    case 0:
        return "corners_and_sides";
    case 1:
        return "corners";
    case 2:
        return "sides";
    default:
        return std::to_string(static_cast<int>(mode));
    }
}

void validate_terrain(TileMapLayer *layer, int64_t terrain_set, int64_t terrain) {
    const Ref<TileSet> tile_set = layer->get_tile_set();
    if (tile_set.is_null())
        fail("TileMapLayer has no TileSet assigned");
    if (terrain_set < 0 || terrain_set >= tile_set->get_terrain_sets_count())
        fail("TileSet terrain set is out of range: " + std::to_string(terrain_set));
    const int32_t count = tile_set->get_terrains_count(static_cast<int32_t>(terrain_set));
    if (count < 0 || terrain < 0 || terrain >= count)
        fail("TileSet terrain is out of range: " + std::to_string(terrain));
}

/// The terrains pattern of a cell (TileData::get_terrains_pattern): the
/// terrain set, the terrain, and the 16 peering bits (-1 where a bit is not
/// used). An empty cell has the empty pattern of the selected terrain set.
using PatternKey = std::vector<int32_t>;

PatternKey empty_pattern(int32_t terrain_set) {
    PatternKey key(18, -1);
    key[0] = terrain_set;
    return key;
}

/// Returns false when the cell has a tile without TileData.
bool pattern_of(TileMapLayer *layer, const Vector2i &cell, int32_t terrain_set, PatternKey &key) {
    if (layer->get_cell_source_id(cell) == -1) {
        key = empty_pattern(terrain_set);
        return true;
    }
    TileData *data = layer->get_cell_tile_data(cell);
    if (data == nullptr)
        return false;
    key.assign(18, -1);
    key[0] = data->get_terrain_set();
    key[1] = data->get_terrain();
    for (int32_t bit = 0; bit < 16; ++bit) {
        const auto neighbor = static_cast<TileSet::CellNeighbor>(bit);
        if (key[0] >= 0 && data->is_valid_terrain_peering_bit(neighbor))
            key[2 + bit] = data->get_terrain_peering_bit(neighbor);
    }
    return true;
}

bool is_erase_pattern(const PatternKey &key) {
    for (std::size_t i = 1; i < key.size(); ++i)
        if (key[i] != -1)
            return false;
    return true;
}

/// Port of TileMapLayerEditorTerrainsPlugin::_get_cells_for_bucket_fill.
std::vector<Vector2i> terrain_bucket_cells(TileMapLayer *layer, const Vector2i &start, int32_t terrain_set,
                                           bool contiguous) {
    PatternKey source;
    if (!pattern_of(layer, start, terrain_set, source))
        return {};
    const bool source_empty = layer->get_cell_source_id(start) == -1;
    const Rect2i boundaries = source_empty ? layer->get_used_rect() : Rect2i();
    const bool erase_pattern = is_erase_pattern(source);
    auto matches = [&](const Vector2i &cell) {
        PatternKey candidate = empty_pattern(terrain_set);
        pattern_of(layer, cell, terrain_set, candidate);
        return candidate == source && (!erase_pattern || boundaries.has_point(cell));
    };

    CellSet output;
    if (contiguous) {
        CellSet checked;
        std::vector<Vector2i> to_check{start};
        while (!to_check.empty()) {
            const Vector2i cell = to_check.back();
            to_check.pop_back();
            if (checked.count(cell))
                continue;
            if (matches(cell)) {
                output.insert(cell);
                const TypedArray<Vector2i> around = layer->get_surrounding_cells(cell);
                for (int64_t i = 0; i < around.size(); ++i)
                    to_check.push_back(around[i]);
            }
            checked.insert(cell);
        }
    } else {
        std::vector<Vector2i> to_check;
        if (source_empty) {
            for (int32_t x = boundaries.position.x; x < boundaries.get_end().x; ++x)
                for (int32_t y = boundaries.position.y; y < boundaries.get_end().y; ++y)
                    to_check.emplace_back(x, y);
        } else {
            to_check = used_cells(layer);
        }
        for (const Vector2i &cell : to_check)
            if (matches(cell))
                output.insert(cell);
    }
    return std::vector<Vector2i>(output.begin(), output.end());
}

/// Paints terrain on `cells`. connect: set_cells_terrain_connect; otherwise
/// set_cells_terrain_path. An erase paints the empty terrain (-1) with
/// connect, so the neighbor cells update. The layer is changed, read and put
/// back, then the change is committed as one undo action.
proto::TileMapTerrainDrawResult apply_terrain(const std::string &layer_path, int64_t terrain_set, int64_t terrain,
                                              bool erase, bool connect, const std::string &undo_name,
                                              const std::vector<Vector2i> &cells_in,
                                              bool cells_from_bucket = false, const Vector2i &bucket_cell = Vector2i(),
                                              bool contiguous = false) {
    const ResolvedLayer r = tile::resolve_layer(layer_path);
    validate_terrain(r.layer, terrain_set, terrain);
    const int32_t set = static_cast<int32_t>(terrain_set);
    const std::vector<Vector2i> cells =
        cells_from_bucket ? terrain_bucket_cells(r.layer, bucket_cell, set, contiguous) : cells_in;

    // The cells that the terrain algorithm can change: the painted cells and
    // the cells near them.
    CellSet candidates;
    for (const Vector2i &c : cells)
        for (int32_t dy = -2; dy <= 2; ++dy)
            for (int32_t dx = -2; dx <= 2; ++dx)
                candidates.insert(Vector2i(c.x + dx, c.y + dy));
    std::map<Vector2i, CellState, CellLess> before;
    for (const Vector2i &c : candidates)
        before[c] = tile::cell_state(r.layer, c);

    TypedArray<Vector2i> painted;
    for (const Vector2i &c : cells)
        painted.push_back(c);
    if (!cells.empty()) {
        if (erase)
            r.layer->set_cells_terrain_connect(painted, set, -1, false);
        else if (connect)
            r.layer->set_cells_terrain_connect(painted, set, static_cast<int32_t>(terrain), false);
        else
            r.layer->set_cells_terrain_path(painted, set, static_cast<int32_t>(terrain), false);
    }

    std::vector<CellChange> changes;
    for (const auto &[cell, old_state] : before) {
        const CellState new_state = tile::cell_state(r.layer, cell);
        if (new_state == old_state)
            continue;
        r.layer->set_cell(cell, old_state.source, old_state.coords, old_state.alternative);
        if (!erase && new_state.source == -1)
            continue;
        changes.push_back({cell, old_state, new_state});
    }
    commit_changes(r, changes, undo_name);

    proto::TileMapTerrainDrawResult out;
    out.layer_path = r.path;
    out.terrain_set = terrain_set;
    out.terrain = terrain;
    for (const auto &c : changes)
        out.cells.push_back(tile::cell_entry(r.path, r.layer, c.cell));
    out.changed_count = static_cast<std::int64_t>(out.cells.size());
    return out;
}

// ---------------------------------------------------------------------------
// Selection

/// The key of the selection of a layer: the scene file and the path of the
/// layer in the scene, so that "/Ground" and "Ground" have one selection.
std::string selection_key(const ResolvedLayer &r) {
    return to_std(r.root->get_scene_file_path()) + "::" + editor_path(r.root, r.layer);
}

proto::TileMapSelectionResult selection_result(const ResolvedLayer &r,
                                               std::optional<std::int64_t> moved = std::nullopt) {
    proto::TileMapSelectionResult out;
    out.layer_path = r.path;
    const auto it = selections().find(selection_key(r));
    if (it != selections().end())
        for (const Vector2i &c : it->second)
            out.coords.push_back(to_proto(c));
    out.selected_count = static_cast<std::int64_t>(out.coords.size());
    out.moved_count = moved;
    return out;
}

bool in_rect(const Vector2i &cell, const proto::TileRect2i &rect) {
    return cell.x >= rect.x && cell.y >= rect.y && cell.x < rect.x + rect.width && cell.y < rect.y + rect.height;
}

// ---------------------------------------------------------------------------
// Patterns

Ref<TileMapPattern> pattern_at(const Ref<TileSet> &tile_set, int64_t index) {
    if (index < 0 || index >= tile_set->get_patterns_count())
        fail("TileSet pattern index is out of range: " + std::to_string(index));
    const Ref<TileMapPattern> pattern = tile_set->get_pattern(static_cast<int32_t>(index));
    if (pattern.is_null())
        fail("Could not resolve TileSet pattern index: " + std::to_string(index));
    return pattern;
}

enum class TransformType { RotateLeft, RotateRight, FlipH, FlipV };

/// TileMapLayerEditorTilesPlugin::_get_transformed_alternative.
int32_t transformed_alternative(int32_t alternative, TransformType type) {
    const int32_t fh = TileSetAtlasSource::TRANSFORM_FLIP_H;
    const int32_t fv = TileSetAtlasSource::TRANSFORM_FLIP_V;
    const int32_t tr = TileSetAtlasSource::TRANSFORM_TRANSPOSE;
    bool flip_h = alternative & fh;
    bool flip_v = alternative & fv;
    bool transpose = alternative & tr;
    switch (type) {
    case TransformType::RotateLeft: {
        const bool negated_h = !flip_h;
        flip_h = flip_v;
        flip_v = negated_h;
        transpose = !transpose;
    } break;
    case TransformType::RotateRight: {
        const bool negated_v = !flip_v;
        flip_v = flip_h;
        flip_h = negated_v;
        transpose = !transpose;
    } break;
    case TransformType::FlipH:
        flip_h = !flip_h;
        break;
    case TransformType::FlipV:
        flip_v = !flip_v;
        break;
    }
    return (alternative & ~(fh | fv | tr)) | (flip_h ? fh : 0) | (flip_v ? fv : 0) | (transpose ? tr : 0);
}

/// TileMapLayerEditorTilesPlugin::_apply_transform.
Ref<TileMapPattern> transform_pattern(const Ref<TileMapPattern> &pattern, TransformType type) {
    Ref<TileMapPattern> out;
    out.instantiate();
    const Vector2i size = pattern->get_size();
    for (int32_t y = 0; y < size.y; ++y) {
        for (int32_t x = 0; x < size.x; ++x) {
            const Vector2i src(x, y);
            if (!pattern->has_cell(src))
                continue;
            Vector2i dst;
            switch (type) {
            case TransformType::RotateLeft:
                dst = Vector2i(y, size.x - x - 1);
                break;
            case TransformType::RotateRight:
                dst = Vector2i(size.y - y - 1, x);
                break;
            case TransformType::FlipH:
                dst = Vector2i(size.x - x - 1, y);
                break;
            case TransformType::FlipV:
                dst = Vector2i(x, size.y - y - 1);
                break;
            }
            out->set_cell(dst, pattern->get_cell_source_id(src), pattern->get_cell_atlas_coords(src),
                          transformed_alternative(pattern->get_cell_alternative_tile(src), type));
        }
    }
    return out;
}

/// transformedTileMapPattern: the same transform types as the Swift server.
Ref<TileMapPattern> transformed(const Ref<TileMapPattern> &pattern, const std::string &transform) {
    if (transform == "rotate-90")
        return transform_pattern(pattern, TransformType::RotateLeft);
    if (transform == "rotate-180")
        return transform_pattern(transform_pattern(pattern, TransformType::RotateLeft), TransformType::RotateLeft);
    if (transform == "rotate-270")
        return transform_pattern(pattern, TransformType::RotateRight);
    if (transform == "flip-h")
        return transform_pattern(pattern, TransformType::FlipH);
    if (transform == "flip-v")
        return transform_pattern(pattern, TransformType::FlipV);
    fail("Unsupported pattern transform: " + transform);
}

std::int64_t used_count(const Ref<TileMapPattern> &pattern) { return pattern->get_used_cells().size(); }

// ---------------------------------------------------------------------------
// Settings

proto::TileMapSettingsResult read_settings() {
    const Ref<EditorSettings> settings = EditorInterface::get_singleton()->get_editor_settings();
    if (settings.is_null())
        fail("Editor settings are unavailable");
    proto::TileMapSettingsResult out;
    out.grid = settings->has_setting(kGridSetting) && bool(settings->get_setting(kGridSetting));
    out.highlight_selected = settings->has_setting(kHighlightSetting) && bool(settings->get_setting(kHighlightSetting));
    return out;
}

// ---------------------------------------------------------------------------
// Handlers

void register_cell_handlers(Dispatcher &d) {
    d.on<proto::method::tileMapCellGet>([](const proto::TileMapCellGetRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        return tile::cell_entry(r.path, r.layer, to_vec(req.cell));
    });

    auto set_cell = [](const std::string &layer_path, const proto::TileVector2i &cell_in, int64_t source,
                       const proto::TileVector2i &coords, int64_t alternative) {
        const ResolvedLayer r = tile::resolve_layer(layer_path);
        const Vector2i cell = to_vec(cell_in);
        const CellState old_state = tile::cell_state(r.layer, cell);
        CellState new_state;
        new_state.source = static_cast<int32_t>(source);
        new_state.coords = to_vec(coords);
        new_state.alternative = static_cast<int32_t>(alternative);
        UndoAction action("Set TileMap cell", r.root);
        tile::add_cell_steps(action.operator->(), r.layer, {{cell, old_state, new_state}});
        action.commit();
        mark_unsaved();
        return tile::cell_entry(r.path, r.layer, cell);
    };

    d.on<proto::method::tileMapCellSet>([set_cell](const proto::TileMapCellSetRequest &req) {
        return set_cell(req.layer_path, req.cell, req.source, req.coords, req.alternative);
    });

    d.on<proto::method::tileMapCellErase>([set_cell](const proto::TileMapCellGetRequest &req) {
        return set_cell(req.layer_path, req.cell, -1, proto::TileVector2i{-1, -1}, -1);
    });

    d.on<proto::method::tileMapCellList>([](const proto::TileMapCellListRequest &req) {
        if (req.offset < 0)
            fail("--offset must be 0 or greater");
        if (req.limit && *req.limit < 0)
            fail("--limit must be 0 or greater");
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        std::vector<Vector2i> cells;
        for (const Vector2i &c : used_cells(r.layer))
            if (!req.rect || in_rect(c, *req.rect))
                cells.push_back(c);
        tile::sort_cells(cells);
        proto::TileMapCellListResult out;
        out.layer_path = r.path;
        out.offset = req.offset;
        out.limit = req.limit;
        out.total_cell_count = static_cast<std::int64_t>(cells.size());
        for (std::size_t i = static_cast<std::size_t>(req.offset); i < cells.size(); ++i) {
            if (req.limit && static_cast<std::int64_t>(out.cells.size()) >= *req.limit)
                break;
            out.cells.push_back(tile::cell_entry(r.path, r.layer, cells[i]));
        }
        out.returned_cell_count = static_cast<std::int64_t>(out.cells.size());
        return out;
    });
}

void register_draw_handlers(Dispatcher &d) {
    d.on<proto::method::tileMapDrawPaint>([](const proto::TileMapDrawPaintRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        return apply_draw(r, {to_vec(req.cell)}, req.source, req.coords, req.alternative, req.erase,
                          "Paint TileMap cell");
    });

    d.on<proto::method::tileMapDrawLine>([](const proto::TileMapDrawLineRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        return apply_draw(r, line_cells(to_vec(req.from), to_vec(req.to)), req.source, req.coords, req.alternative,
                          req.erase, "Draw TileMap line");
    });

    d.on<proto::method::tileMapDrawRect>([](const proto::TileMapDrawRectRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        return apply_draw(r, rect_cells(to_vec(req.from), to_vec(req.to)), req.source, req.coords, req.alternative,
                          req.erase, "Draw TileMap rectangle");
    });

    d.on<proto::method::tileMapDrawBucket>([](const proto::TileMapDrawBucketRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const Vector2i start = to_vec(req.cell);
        const CellState start_state = tile::cell_state(r.layer, start);
        std::vector<Vector2i> cells;
        if (start_state.source == -1) {
            cells = {start};
        } else if (req.contiguous) {
            cells = contiguous_cells(r.layer, start, start_state);
        } else {
            for (const Vector2i &c : used_cells(r.layer))
                if (tile::cell_state(r.layer, c) == start_state)
                    cells.push_back(c);
        }
        return apply_draw(r, cells, req.source, req.coords, req.alternative, req.erase, "Bucket fill TileMap");
    });
}

void register_selection_handlers(Dispatcher &d) {
    d.on<proto::method::tileMapSelectionGet>([](const proto::TileMapSelectionGetRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        return selection_result(r);
    });

    d.on<proto::method::tileMapSelectionSet>([](const proto::TileMapSelectionSetRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        CellSet cells;
        for (const auto &c : req.coords)
            cells.insert(to_vec(c));
        selections()[selection_key(r)] = cells;
        return selection_result(r);
    });

    d.on<proto::method::tileMapSelectionClear>([](const proto::TileMapSelectionGetRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        selections().erase(selection_key(r));
        return selection_result(r);
    });

    d.on<proto::method::tileMapSelectionPick>([](const proto::TileMapSelectionPickRequest &req) {
        if (req.rect.width < 0 || req.rect.height < 0)
            fail("Selection rectangle width and height must be 0 or greater");
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        CellSet cells;
        for (const Vector2i &c : used_cells(r.layer))
            if (in_rect(c, req.rect))
                cells.insert(c);
        selections()[selection_key(r)] = cells;
        return selection_result(r);
    });

    d.on<proto::method::tileMapSelectionMove>([](const proto::TileMapSelectionMoveRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const CellSet selected = selections()[selection_key(r)];
        if (selected.empty()) {
            selections().erase(selection_key(r));
            fail("TileMap command-side selection is empty for layer: " + r.path);
        }
        const Vector2i delta = to_vec(req.delta);
        if (delta == Vector2i(0, 0))
            return selection_result(r, 0);

        CellSet moved_selection;
        for (const Vector2i &c : selected)
            moved_selection.insert(c + delta);

        std::vector<std::pair<Vector2i, CellState>> moving;
        for (const Vector2i &c : selected) {
            const CellState s = tile::cell_state(r.layer, c);
            if (s.source != -1)
                moving.emplace_back(c, s);
        }
        if (moving.empty()) {
            selections()[selection_key(r)] = moved_selection;
            return selection_result(r, 0);
        }

        std::map<Vector2i, CellState, CellLess> final_states;
        for (const auto &[cell, state] : moving)
            final_states[cell] = kEmpty;
        for (const auto &[cell, state] : moving)
            final_states[cell + delta] = state;
        std::vector<CellChange> changes;
        for (const auto &[cell, new_state] : final_states) {
            const CellState old_state = tile::cell_state(r.layer, cell);
            if (old_state != new_state)
                changes.push_back({cell, old_state, new_state});
        }
        commit_changes(r, changes, "Move TileMap selection");
        selections()[selection_key(r)] = moved_selection;
        return selection_result(r, static_cast<std::int64_t>(moving.size()));
    });
}

void register_pattern_handlers(Dispatcher &d) {
    d.on<proto::method::tileMapPatternList>([](const proto::TileMapPatternListRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const Ref<TileSet> tile_set = layer_tile_set(r);
        proto::TileMapPatternListResult out;
        out.layer_path = r.path;
        for (int32_t i = 0; i < tile_set->get_patterns_count(); ++i) {
            const Ref<TileMapPattern> pattern = tile_set->get_pattern(i);
            out.patterns.push_back({r.path, i, pattern.is_valid() ? used_count(pattern) : 0});
        }
        return out;
    });

    d.on<proto::method::tileMapPatternAddFromSelection>([](const proto::TileMapPatternAddFromSelectionRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const Ref<TileSet> tile_set = layer_tile_set(r);
        const auto it = selections().find(selection_key(r));
        if (it == selections().end() || it->second.empty())
            fail("TileMap command-side selection is empty for layer: " + r.path);
        TypedArray<Vector2i> coords;
        for (const Vector2i &c : it->second)
            coords.push_back(c);
        const Ref<TileMapPattern> pattern = r.layer->get_pattern(coords);
        if (pattern.is_null())
            fail("Could not create TileMap pattern from selection");
        const int32_t index = tile_set->get_patterns_count();
        tile::TileSetAction action("Add TileSet pattern", tile_set, r.root);
        action->add_do_method(tile_set.ptr(), "add_pattern", pattern, index);
        action->add_undo_method(tile_set.ptr(), "remove_pattern", index);
        action.commit();
        proto::TileMapPatternResult out;
        out.layer_path = r.path;
        out.pattern_index = index;
        out.used_cell_count = used_count(pattern);
        return out;
    });

    d.on<proto::method::tileMapPatternRemove>([](const proto::TileMapPatternRemoveRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const Ref<TileSet> tile_set = layer_tile_set(r);
        const Ref<TileMapPattern> pattern = pattern_at(tile_set, req.pattern_index);
        const std::int64_t used = used_count(pattern);
        tile::TileSetAction action("Remove TileSet pattern", tile_set, r.root);
        action->add_do_method(tile_set.ptr(), "remove_pattern", req.pattern_index);
        action->add_undo_method(tile_set.ptr(), "add_pattern", pattern, req.pattern_index);
        action.commit();
        proto::TileMapPatternResult out;
        out.layer_path = r.path;
        out.pattern_index = req.pattern_index;
        out.used_cell_count = used;
        out.removed = true;
        return out;
    });

    d.on<proto::method::tileMapPatternPaint>([](const proto::TileMapPatternPaintRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const Ref<TileSet> tile_set = layer_tile_set(r);
        const Ref<TileMapPattern> pattern = pattern_at(tile_set, req.pattern_index);
        const Vector2i origin = to_vec(req.at);
        std::vector<Vector2i> pattern_cells;
        const TypedArray<Vector2i> used = pattern->get_used_cells();
        for (int64_t i = 0; i < used.size(); ++i)
            pattern_cells.push_back(used[i]);
        tile::sort_cells(pattern_cells);
        std::vector<CellChange> changes;
        for (const Vector2i &pc : pattern_cells) {
            const Vector2i target = r.layer->map_pattern(origin, pc, pattern);
            CellState new_state;
            new_state.source = pattern->get_cell_source_id(pc);
            new_state.coords = pattern->get_cell_atlas_coords(pc);
            new_state.alternative = pattern->get_cell_alternative_tile(pc);
            const CellState old_state = tile::cell_state(r.layer, target);
            if (old_state != new_state)
                changes.push_back({target, old_state, new_state});
        }
        commit_changes(r, changes, "Paint TileMap pattern");
        proto::TileMapPatternResult out;
        out.layer_path = r.path;
        out.pattern_index = req.pattern_index;
        out.used_cell_count = used_count(pattern);
        std::vector<proto::TileMapCellEntry> cells;
        for (const auto &c : changes)
            cells.push_back(tile::cell_entry(r.path, r.layer, c.cell));
        out.changed_count = static_cast<std::int64_t>(cells.size());
        out.cells = cells;
        return out;
    });

    d.on<proto::method::tileMapPatternTransform>([](const proto::TileMapPatternTransformRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const Ref<TileSet> tile_set = layer_tile_set(r);
        const Ref<TileMapPattern> pattern = pattern_at(tile_set, req.pattern_index);
        const Ref<TileMapPattern> result = transformed(pattern, req.transform);
        if (result.is_null())
            fail("Could not transform TileSet pattern index: " + std::to_string(req.pattern_index));
        tile::TileSetAction action("Transform TileSet pattern", tile_set, r.root);
        action->add_do_method(tile_set.ptr(), "remove_pattern", req.pattern_index);
        action->add_do_method(tile_set.ptr(), "add_pattern", result, req.pattern_index);
        action->add_undo_method(tile_set.ptr(), "remove_pattern", req.pattern_index);
        action->add_undo_method(tile_set.ptr(), "add_pattern", pattern, req.pattern_index);
        action.commit();
        proto::TileMapPatternResult out;
        out.layer_path = r.path;
        out.pattern_index = req.pattern_index;
        out.used_cell_count = used_count(result);
        return out;
    });
}

void register_terrain_handlers(Dispatcher &d) {
    d.on<proto::method::tileMapTerrainList>([](const proto::TileMapTerrainListRequest &req) {
        const ResolvedLayer r = tile::resolve_layer(req.layer_path);
        const Ref<TileSet> tile_set = layer_tile_set(r);
        proto::TileMapTerrainListResult out;
        out.layer_path = r.path;
        for (int32_t set = 0; set < tile_set->get_terrain_sets_count(); ++set) {
            const std::string mode = terrain_mode_name(tile_set->get_terrain_set_mode(set));
            for (int32_t t = 0; t < tile_set->get_terrains_count(set); ++t)
                out.terrains.push_back({r.path, set, t, to_std(tile_set->get_terrain_name(set, t)), mode});
        }
        return out;
    });

    d.on<proto::method::tileMapTerrainPaint>([](const proto::TileMapTerrainPaintRequest &req) {
        const Vector2i cell = to_vec(req.cell);
        return apply_terrain(req.layer_path, req.terrain_set, req.terrain, req.erase, req.type != "path",
                             "Paint TileMap terrain", {cell});
    });

    d.on<proto::method::tileMapTerrainLine>([](const proto::TileMapTerrainLineRequest &req) {
        return apply_terrain(req.layer_path, req.terrain_set, req.terrain, req.erase, req.type != "path",
                             "Draw TileMap terrain line", line_cells(to_vec(req.from), to_vec(req.to)));
    });

    d.on<proto::method::tileMapTerrainRect>([](const proto::TileMapTerrainRectRequest &req) {
        // The editor paints a rectangle with connect, also in path mode.
        return apply_terrain(req.layer_path, req.terrain_set, req.terrain, req.erase, true,
                             "Draw TileMap terrain rectangle", rect_cells(to_vec(req.from), to_vec(req.to)));
    });

    d.on<proto::method::tileMapTerrainBucket>([](const proto::TileMapTerrainBucketRequest &req) {
        return apply_terrain(req.layer_path, req.terrain_set, req.terrain, req.erase, true,
                             "Bucket fill TileMap terrain", {}, true, to_vec(req.cell), req.contiguous);
    });
}

void register_other_handlers(Dispatcher &d) {
    d.on<proto::method::tileMapSettingsGet>([](const proto::Empty &) { return read_settings(); });

    d.on<proto::method::tileMapSettingsSet>([](const proto::TileMapSettingsSetRequest &req) {
        const Ref<EditorSettings> settings = EditorInterface::get_singleton()->get_editor_settings();
        if (settings.is_null())
            fail("Editor settings are unavailable");
        if (req.grid)
            settings->set_setting(kGridSetting, *req.grid);
        if (req.highlight_selected)
            settings->set_setting(kHighlightSetting, *req.highlight_selected);
        return read_settings();
    });

    d.on<proto::method::tileMapConvert>([](const proto::TileMapConvertRequest &req) {
        const std::string path = trim(req.tile_map_path);
        Node *root = edited_scene_root();
        Node *node = resolve_node(path, root);
        if (node == nullptr)
            fail("Could not resolve node path: " + path);
        TileMap *tile_map = Object::cast_to<TileMap>(node);
        if (tile_map == nullptr)
            fail("Node is not a TileMap: " + path);
        const int32_t layer_count = tile_map->get_layers_count();
        if (layer_count <= 0)
            fail("TileMap has no layers to convert: " + path);

        // The internal layer nodes come first among the internal children.
        std::vector<TileMapLayer *> internal_layers;
        for (int32_t i = 0; i < layer_count; ++i) {
            auto *layer = Object::cast_to<TileMapLayer>(tile_map->get_child(i, true));
            if (layer == nullptr)
                fail("Could not read the layers of the TileMap: " + path);
            internal_layers.push_back(layer);
        }

        // Port of the "Extract TileMap layers as individual TileMapLayer
        // nodes" action of the TileMap editor.
        UndoAction action("Extract TileMap layers as individual TileMapLayer nodes", root);
        for (int32_t i = 0; i < layer_count; ++i)
            action->add_do_method(tile_map, "remove_layer", 0);
        std::vector<Node *> new_layers;
        for (TileMapLayer *internal : internal_layers) {
            Node *copy = internal->duplicate(Node::DUPLICATE_USE_INSTANTIATION);
            if (copy == nullptr)
                fail("Could not duplicate a TileMap layer: " + path);
            new_layers.push_back(copy);
            action->add_do_method(tile_map, "add_child", copy);
            action->add_do_method(copy, "set_owner", root);
            action->add_do_property(copy, "tile_set", tile_map->get_tileset());
            action->add_undo_method(tile_map, "remove_child", copy);
            action->add_do_reference(copy);
        }
        const TypedArray<Dictionary> properties = tile_map->get_property_list();
        for (int64_t i = 0; i < properties.size(); ++i) {
            const String name = Dictionary(properties[i])["name"];
            action->add_undo_property(tile_map, name, tile_map->get(name));
        }
        action.commit();
        mark_unsaved();

        proto::TileMapConvertResult out;
        out.tile_map_path = path;
        out.converted_layer_count = layer_count;
        for (Node *layer : new_layers)
            if (layer->get_parent() == tile_map)
                out.layer_paths.push_back(editor_path(root, layer));
        return out;
    });
}

} // namespace

void register_tilemap_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    register_cell_handlers(d);
    register_draw_handlers(d);
    register_selection_handlers(d);
    register_pattern_handlers(d);
    register_terrain_handlers(d);
    register_other_handlers(d);
}

} // namespace xo
