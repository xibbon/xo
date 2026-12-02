#include "tile_util.hpp"

#include <algorithm>
#include <set>

#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/variant/typed_array.hpp>

using namespace godot;

namespace xo::tile {

std::string value_text(const Variant &v) {
    if (v.get_type() == Variant::NIL || (v.get_type() == Variant::OBJECT && Object::cast_to<Object>(v) == nullptr))
        return "";
    return to_std(String(v));
}

std::vector<std::string> public_property_names(Object *object) {
    const TypedArray<Dictionary> list = object->get_property_list();
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (int64_t i = 0; i < list.size(); ++i) {
        const std::string name = to_std(String(Dictionary(list[i])["name"]));
        if (name.empty() || name[0] == '_' || !seen.insert(name).second)
            continue;
        out.push_back(name);
    }
    std::stable_sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) {
        return to_godot(a).nocasecmp_to(to_godot(b)) < 0;
    });
    return out;
}

bool has_property(Object *object, const std::string &name) {
    const TypedArray<Dictionary> list = object->get_property_list();
    const String n = to_godot(name);
    for (int64_t i = 0; i < list.size(); ++i) {
        if (String(Dictionary(list[i])["name"]) == n)
            return true;
    }
    return false;
}

bool cell_less(const Vector2i &a, const Vector2i &b) { return a.y == b.y ? a.x < b.x : a.y < b.y; }

void sort_cells(std::vector<Vector2i> &cells) { std::sort(cells.begin(), cells.end(), cell_less); }

// ---------------------------------------------------------------------------
// TileSet targets

ResolvedTileSet resolve_tileset(const proto::TileSetTarget &target) {
    const std::string resource = trim(target.resource_path.value_or(""));
    const std::string node_path = trim(target.node_path.value_or(""));
    if (resource.empty() == node_path.empty())
        fail("Provide exactly one TileSet target: --resource PATH or --node PATH");

    ResolvedTileSet r;
    if (!resource.empty()) {
        r.target = resource;
        const String path = to_godot(res_path(resource));
        Ref<TileSet> tile_set;
        if (ResourceLoader::get_singleton()->exists(path))
            tile_set = ResourceLoader::get_singleton()->load(path, "", ResourceLoader::CACHE_MODE_REUSE);
        if (tile_set.is_null())
            fail("Could not load TileSet resource: " + resource);
        r.tile_set = tile_set;
        return r;
    }

    r.target = node_path;
    r.root = edited_scene_root();
    Node *node = resolve_node(node_path, r.root);
    if (node == nullptr)
        fail("Could not resolve node path: " + node_path);
    if (auto *layer = Object::cast_to<TileMapLayer>(node); layer != nullptr && layer->get_tile_set().is_valid()) {
        r.tile_set = layer->get_tile_set();
        return r;
    }
    const Ref<TileSet> tile_set = node->get("tile_set");
    if (tile_set.is_valid()) {
        r.tile_set = tile_set;
        return r;
    }
    fail("Node does not expose a TileSet: " + node_path);
}

std::string tileset_file(const Ref<TileSet> &tile_set) {
    if (tile_set.is_null())
        return "";
    const std::string path = to_std(tile_set->get_path());
    if (path.rfind("res://", 0) != 0 || path.find("::") != std::string::npos)
        return "";
    return path;
}

TileSetAction::TileSetAction(const std::string &name, const Ref<TileSet> &tile_set, Node *root)
    : action_(name, root != nullptr ? static_cast<Object *>(root) : static_cast<Object *>(tile_set.ptr())),
      tile_set_(tile_set), root_(root) {
    // New sub-resources (an atlas source, a pattern) have no path, and the
    // manager puts objects without a path in the scene history. Keep every
    // step in the history of the context.
    action_->force_fixed_history();
}

void TileSetAction::commit() {
    const std::string file = tileset_file(tile_set_);
    if (!file.empty()) {
        // The undo steps run in the order they were added, so these steps run
        // after the change and after its reversal.
        Object *saver = ResourceSaver::get_singleton();
        Object *fs = EditorInterface::get_singleton()->get_resource_filesystem();
        const String path = to_godot(file);
        action_->add_do_method(saver, "save", tile_set_, path);
        action_->add_undo_method(saver, "save", tile_set_, path);
        if (fs != nullptr) {
            action_->add_do_method(fs, "update_file", path);
            action_->add_undo_method(fs, "update_file", path);
        }
    }
    action_.commit();
    if (root_ != nullptr)
        EditorInterface::get_singleton()->mark_scene_as_unsaved();
}

// ---------------------------------------------------------------------------
// TileMapLayer nodes

ResolvedLayer resolve_layer(const std::string &path) {
    ResolvedLayer r;
    r.path = trim(path);
    r.root = edited_scene_root();
    Node *node = resolve_node(r.path, r.root);
    if (node == nullptr)
        fail("Could not resolve node path: " + r.path);
    r.layer = Object::cast_to<TileMapLayer>(node);
    if (r.layer == nullptr)
        fail("Node is not a TileMapLayer: " + r.path);
    return r;
}

CellState cell_state(TileMapLayer *layer, const Vector2i &cell) {
    CellState s;
    s.source = layer->get_cell_source_id(cell);
    s.coords = layer->get_cell_atlas_coords(cell);
    s.alternative = layer->get_cell_alternative_tile(cell);
    return s;
}

proto::TileMapCellEntry cell_entry(const std::string &path, TileMapLayer *layer, const Vector2i &cell) {
    const CellState s = cell_state(layer, cell);
    proto::TileMapCellEntry e;
    e.layer_path = path;
    e.cell = to_proto(cell);
    e.source = s.source;
    e.coords = to_proto(s.coords);
    e.alternative = s.alternative;
    return e;
}

void add_cell_steps(EditorUndoRedoManager *ur, TileMapLayer *layer, const std::vector<CellChange> &changes) {
    for (const CellChange &c : changes) {
        ur->add_do_method(layer, "set_cell", c.cell, c.new_state.source, c.new_state.coords, c.new_state.alternative);
        ur->add_undo_method(layer, "set_cell", c.cell, c.old_state.source, c.old_state.coords,
                            c.old_state.alternative);
    }
}

} // namespace xo::tile
