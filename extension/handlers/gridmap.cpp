// gridmap requests (port of Xogot/Mac/XogotRemoteControl+GridMap.swift).
//
// Each request that changes cells is one undo action. The action stores the
// old item and orientation of each changed cell.
#include <algorithm>
#include <tuple>

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/grid_map.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_library.hpp>
#include <godot_cpp/classes/navigation_mesh.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

/// Each changed cell costs two undo entries, so the limit is what one undo
/// action can carry, not what the grid can hold.
constexpr std::int64_t kMaxRegionCells = 20000;

std::pair<Node *, GridMap *> resolve_grid_map(const std::string &path) {
    Node *root = edited_scene_root();
    const std::string requested = trim(path);
    Node *node = resolve_node(requested, root);
    if (node == nullptr)
        fail("Could not resolve GridMap path: " + requested);
    GridMap *grid = Object::cast_to<GridMap>(node);
    if (grid == nullptr)
        fail("Node at '" + requested + "' is not a GridMap");
    return {root, grid};
}

std::vector<int32_t> library_ids(const Ref<MeshLibrary> &library) {
    std::vector<int32_t> out;
    const PackedInt32Array ids = library->get_item_list();
    for (int64_t i = 0; i < ids.size(); ++i)
        out.push_back(ids[i]);
    return out;
}

/// gridMapItem: an item id or name; an empty value is -1 (erase).
int32_t grid_item(const std::optional<std::string> &raw, const Ref<MeshLibrary> &library) {
    const std::string spec = trim(raw.value_or(""));
    if (spec.empty())
        return -1;
    char *end = nullptr;
    const long long id = std::strtoll(spec.c_str(), &end, 10);
    if (end == spec.c_str() + spec.size() && id >= INT32_MIN && id <= INT32_MAX) {
        if (id >= 0 && library.is_valid() && library->get_item_name(int32_t(id)).is_empty()) {
            const auto ids = library_ids(library);
            if (std::find(ids.begin(), ids.end(), int32_t(id)) == ids.end())
                fail("The MeshLibrary has no item " + std::to_string(id));
        }
        return int32_t(id);
    }
    if (library.is_null())
        fail("The GridMap has no MeshLibrary, so item names cannot be resolved");
    const int32_t found = library->find_item_by_name(to_godot(spec));
    if (found < 0)
        fail("The MeshLibrary has no item named '" + spec + "'");
    return found;
}

proto::GridMapCellEntry cell_entry(GridMap *grid, const Vector3i &p) {
    proto::GridMapCellEntry e;
    e.x = p.x;
    e.y = p.y;
    e.z = p.z;
    const int32_t item = grid->get_cell_item(p);
    e.item = item;
    Ref<MeshLibrary> library = grid->get_mesh_library();
    if (item >= 0 && library.is_valid()) {
        const String name = library->get_item_name(item);
        if (!name.is_empty())
            e.item_name = to_std(name);
    }
    e.orientation = item >= 0 ? grid->get_cell_item_orientation(p) : 0;
    return e;
}

Vector3i to_vector(const proto::GridMapCoord &c) {
    auto fits = [](std::int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; };
    if (!fits(c.x) || !fits(c.y) || !fits(c.z))
        fail("Cell coordinates must fit a 32-bit integer");
    return Vector3i(int32_t(c.x), int32_t(c.y), int32_t(c.z));
}

int32_t orientation_of(const std::optional<std::int64_t> &requested) {
    const std::int64_t o = requested.value_or(0);
    if (o < 0 || o >= 24)
        fail("Orientation must be between 0 and 23");
    return int32_t(o);
}

std::vector<Vector3i> region(const proto::GridMapCoord &from, const proto::GridMapCoord &to) {
    (void)to_vector(from); // checks the coordinates
    (void)to_vector(to);
    const auto [x0, x1] = std::minmax(from.x, to.x);
    const auto [y0, y1] = std::minmax(from.y, to.y);
    const auto [z0, z1] = std::minmax(from.z, to.z);
    const double count = double(x1 - x0 + 1) * double(y1 - y0 + 1) * double(z1 - z0 + 1);
    if (count > double(kMaxRegionCells))
        fail("The region exceeds the " + std::to_string(kMaxRegionCells) + "-cell limit");
    std::vector<Vector3i> cells;
    cells.reserve(static_cast<std::size_t>(count));
    for (auto x = x0; x <= x1; ++x)
        for (auto y = y0; y <= y1; ++y)
            for (auto z = z0; z <= z1; ++z)
                cells.emplace_back(int32_t(x), int32_t(y), int32_t(z));
    return cells;
}

using CellChange = std::tuple<Vector3i, int32_t, int32_t>;

/// Sets (item, orientation) in every cell in one undo action. Cells that do
/// not change are skipped. Returns the number of changed cells.
std::int64_t apply(Node *root, GridMap *grid, const std::vector<CellChange> &cells, const std::string &undo_name) {
    std::vector<CellChange> changes, previous;
    for (const auto &[p, item, orientation] : cells) {
        const int32_t current = grid->get_cell_item(p);
        if (current != item || (item >= 0 && grid->get_cell_item_orientation(p) != orientation)) {
            changes.emplace_back(p, item, orientation);
            previous.emplace_back(p, current, current >= 0 ? grid->get_cell_item_orientation(p) : 0);
        }
    }
    if (changes.empty())
        return 0;
    ensure_instance_edit_will_save(grid, root);
    UndoAction action(undo_name, root);
    for (const auto &[p, item, orientation] : changes)
        action->add_do_method(grid, "set_cell_item", p, item, orientation);
    for (const auto &[p, item, orientation] : previous)
        action->add_undo_method(grid, "set_cell_item", p, item, orientation);
    action.commit();
    EditorInterface::get_singleton()->mark_scene_as_unsaved();
    return static_cast<std::int64_t>(changes.size());
}

proto::GridMapCellsResult cells_result(Node *root, GridMap *grid, std::int64_t changed) {
    proto::GridMapCellsResult r;
    r.grid_map_path = editor_path(root, grid);
    r.changed = changed;
    return r;
}

proto::GridMapCellResult cell_get(const proto::GridMapCellRequest &req) {
    const auto [root, grid] = resolve_grid_map(req.grid_map_path);
    return {editor_path(root, grid), cell_entry(grid, to_vector(req.cell))};
}

proto::GridMapCellResult cell_set(const proto::GridMapCellSetRequest &req) {
    const auto [root, grid] = resolve_grid_map(req.grid_map_path);
    const int32_t item = grid_item(req.item, grid->get_mesh_library());
    const int32_t orientation = orientation_of(req.orientation);
    const Vector3i p = to_vector(req.cell);
    apply(root, grid, {{p, item, orientation}}, item < 0 ? "Erase GridMap Cell" : "Set GridMap Cell");
    return {editor_path(root, grid), cell_entry(grid, p)};
}

proto::GridMapCellsResult fill(const proto::GridMapFillRequest &req) {
    const auto [root, grid] = resolve_grid_map(req.grid_map_path);
    const int32_t item = grid_item(req.item, grid->get_mesh_library());
    const int32_t orientation = orientation_of(req.orientation);
    std::vector<CellChange> cells;
    for (const Vector3i &p : region(req.from, req.to))
        cells.emplace_back(p, item, orientation);
    return cells_result(root, grid,
                        apply(root, grid, cells, item < 0 ? "Erase GridMap Region" : "Fill GridMap Region"));
}

proto::GridMapCellsResult clear(const proto::GridMapPathRequest &req) {
    const auto [root, grid] = resolve_grid_map(req.grid_map_path);
    const TypedArray<Vector3i> used = grid->get_used_cells();
    if (used.size() > kMaxRegionCells)
        fail("The GridMap has " + std::to_string(used.size()) + " filled cells, above the " +
             std::to_string(kMaxRegionCells) + "-cell limit for one undoable command");
    std::vector<CellChange> cells;
    for (int64_t i = 0; i < used.size(); ++i)
        cells.emplace_back(Vector3i(used[i]), -1, 0);
    return cells_result(root, grid, apply(root, grid, cells, "Clear GridMap"));
}

proto::GridMapCellsResult used(const proto::GridMapUsedRequest &req) {
    const auto [root, grid] = resolve_grid_map(req.grid_map_path);
    const std::string spec = req.item.value_or("");
    const TypedArray<Vector3i> list =
        spec.empty() ? grid->get_used_cells() : grid->get_used_cells_by_item(grid_item(spec, grid->get_mesh_library()));
    const std::int64_t limit = req.limit > 0 ? req.limit : 5000;
    std::vector<Vector3i> positions;
    positions.reserve(static_cast<std::size_t>(list.size()));
    for (int64_t i = 0; i < list.size(); ++i)
        positions.push_back(list[i]);
    std::sort(positions.begin(), positions.end(), [](const Vector3i &a, const Vector3i &b) {
        return std::tie(a.y, a.z, a.x) < std::tie(b.y, b.z, b.x);
    });
    proto::GridMapCellsResult r = cells_result(root, grid, 0);
    for (std::size_t i = 0; i < positions.size() && std::int64_t(i) < limit; ++i)
        r.cells.push_back(cell_entry(grid, positions[i]));
    r.truncated = std::int64_t(positions.size()) > limit;
    return r;
}

proto::GridMapLibraryResult library(const proto::GridMapPathRequest &req) {
    const auto [root, grid] = resolve_grid_map(req.grid_map_path);
    proto::GridMapLibraryResult r;
    r.grid_map_path = editor_path(root, grid);
    Ref<MeshLibrary> lib = grid->get_mesh_library();
    if (lib.is_valid()) {
        if (!lib->get_path().is_empty())
            r.library_path = to_std(lib->get_path());
        for (int32_t id : library_ids(lib)) {
            proto::GridMapLibraryItem item;
            item.id = id;
            item.name = to_std(lib->get_item_name(id));
            Ref<Mesh> mesh = lib->get_item_mesh(id);
            if (mesh.is_valid())
                item.mesh = to_std(mesh->get_path().is_empty() ? mesh->get_class() : mesh->get_path());
            item.shape_count = lib->get_item_shapes(id).size() / 2;
            item.has_navigation_mesh = lib->get_item_navigation_mesh(id).is_valid();
            r.items.push_back(item);
        }
    }
    const Vector3 size = grid->get_cell_size();
    r.cell_size = {size.x, size.y, size.z};
    return r;
}

proto::GridMapCellsResult orient(const proto::GridMapOrientRequest &req) {
    const auto [root, grid] = resolve_grid_map(req.grid_map_path);
    int32_t orientation;
    const std::string basis_text = trim(req.basis.value_or(""));
    if (!basis_text.empty()) {
        const Variant v = UtilityFunctions::str_to_var(to_godot(basis_text));
        if (v.get_type() != Variant::BASIS)
            fail("Could not parse basis '" + basis_text + "'");
        orientation = grid->get_orthogonal_index_from_basis(Basis(v));
    } else if (req.orientation) {
        orientation = orientation_of(req.orientation);
    } else {
        fail("Provide an orientation index or a basis");
    }
    if (orientation < 0 || orientation >= 24)
        fail("Orientation must be between 0 and 23");
    std::vector<CellChange> changes;
    for (const Vector3i &p : region(req.from, req.to.value_or(req.from))) {
        const int32_t item = grid->get_cell_item(p);
        if (item >= 0)
            changes.emplace_back(p, item, orientation);
    }
    return cells_result(root, grid, apply(root, grid, changes, "Orient GridMap Cells"));
}

} // namespace

void register_gridmap_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::gridMapCellGet>(cell_get);
    d.on<proto::method::gridMapCellSet>(cell_set);
    d.on<proto::method::gridMapFill>(fill);
    d.on<proto::method::gridMapClear>(clear);
    d.on<proto::method::gridMapUsed>(used);
    d.on<proto::method::gridMapLibrary>(library);
    d.on<proto::method::gridMapOrient>(orient);
}

} // namespace xo
