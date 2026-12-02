// Helpers that the tileset and tilemap handlers share: TileSet targets,
// TileMapLayer nodes, cell states, and the undo steps that save a TileSet
// that is a file of its own.
//
// Everything here runs on the main thread.
#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/tile_map_layer.hpp>
#include <godot_cpp/classes/tile_set.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include "editor_util.hpp"
#include "xo_protocol.hpp"

namespace xo::tile {

// ---------------------------------------------------------------------------
// Values

inline proto::TileVector2i to_proto(const godot::Vector2i &v) { return {v.x, v.y}; }
/// Fails when a coordinate does not fit in 32 bits, so a large value does not
/// wrap to another cell.
inline godot::Vector2i to_vec(const proto::TileVector2i &v) {
    auto fits = [](std::int64_t n) {
        return n >= std::numeric_limits<int32_t>::min() && n <= std::numeric_limits<int32_t>::max();
    };
    if (!fits(v.x) || !fits(v.y))
        fail("Tile coordinates out of range: " + std::to_string(v.x) + "," + std::to_string(v.y));
    return godot::Vector2i(static_cast<int32_t>(v.x), static_cast<int32_t>(v.y));
}

/// The text of a value, the same as the Swift Variant.description. A nil value
/// or a null object gives an empty string.
std::string value_text(const godot::Variant &v);

/// The property names of an object without names that start with "_", without
/// duplicates, sorted without case (publicPropertyInfos in the Swift server).
std::vector<std::string> public_property_names(godot::Object *object);

/// True when the property list of the object has this name.
bool has_property(godot::Object *object, const std::string &name);

/// Sorts cells by row, then by column (sortedTileMapCells).
void sort_cells(std::vector<godot::Vector2i> &cells);
bool cell_less(const godot::Vector2i &a, const godot::Vector2i &b);

// ---------------------------------------------------------------------------
// TileSet targets

struct ResolvedTileSet {
    std::string target;           // the path that the request gave
    godot::Ref<godot::TileSet> tile_set;
    godot::Node *root = nullptr;  // the edited scene root, for a --node target
};

/// Finds the TileSet of a --resource or --node target (resolveTileSetTarget).
ResolvedTileSet resolve_tileset(const proto::TileSetTarget &target);

/// The file of a TileSet that is saved on its own (res://tiles.tres), or ""
/// when the TileSet is built into a scene or has no file.
std::string tileset_file(const godot::Ref<godot::TileSet> &tile_set);

/// One undoable change of a TileSet. The context is the scene root for a
/// --node target (scene history) and the TileSet for a --resource target.
/// When the TileSet is a file of its own, commit() also adds steps that save
/// the file after the do steps and after the undo steps, so that the file
/// and the editor stay the same after undo and redo.
class TileSetAction {
public:
    TileSetAction(const std::string &name, const godot::Ref<godot::TileSet> &tile_set, godot::Node *root);
    godot::EditorUndoRedoManager *operator->() const { return action_.operator->(); }
    void commit();

private:
    UndoAction action_;
    godot::Ref<godot::TileSet> tile_set_;
    godot::Node *root_;
};

// ---------------------------------------------------------------------------
// TileMapLayer nodes

struct ResolvedLayer {
    std::string path;
    godot::TileMapLayer *layer = nullptr;
    godot::Node *root = nullptr;
};

/// Finds a TileMapLayer in the edited scene (resolveTileMapLayer).
ResolvedLayer resolve_layer(const std::string &path);

struct CellState {
    int32_t source = -1;
    godot::Vector2i coords = godot::Vector2i(-1, -1);
    int32_t alternative = -1;

    bool operator==(const CellState &o) const {
        return source == o.source && coords == o.coords && alternative == o.alternative;
    }
    bool operator!=(const CellState &o) const { return !(*this == o); }
};

CellState cell_state(godot::TileMapLayer *layer, const godot::Vector2i &cell);

proto::TileMapCellEntry cell_entry(const std::string &path, godot::TileMapLayer *layer, const godot::Vector2i &cell);

struct CellChange {
    godot::Vector2i cell;
    CellState old_state;
    CellState new_state;
};

/// Adds a set_cell do step and undo step for each change.
void add_cell_steps(godot::EditorUndoRedoManager *ur, godot::TileMapLayer *layer, const std::vector<CellChange> &changes);

} // namespace xo::tile
