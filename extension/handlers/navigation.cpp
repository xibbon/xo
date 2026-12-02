// navigation bake and path requests (port of Xogot/Mac/XogotRemoteControl+Navigation.swift).
//
// `navigationBake` works on a duplicate of the region's NavigationMesh or
// NavigationPolygon and swaps it in as a single editor undo action.
// Both `navigationBake` and `navigationPath` settle the navigation map before
// finishing / querying so async region/map iterations are up to date.
#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/navigation_mesh.hpp>
#include <godot_cpp/classes/navigation_mesh_source_geometry_data2d.hpp>
#include <godot_cpp/classes/navigation_mesh_source_geometry_data3d.hpp>
#include <godot_cpp/classes/navigation_polygon.hpp>
#include <godot_cpp/classes/navigation_region2d.hpp>
#include <godot_cpp/classes/navigation_region3d.hpp>
#include <godot_cpp/classes/navigation_server2d.hpp>
#include <godot_cpp/classes/navigation_server3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/world2d.hpp>
#include <godot_cpp/classes/world3d.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

std::uint64_t now_msec() { return Time::get_singleton()->get_ticks_msec(); }

void force_update_map(const RID &map, bool is_3d) {
    if (is_3d)
        NavigationServer3D::get_singleton()->map_force_update(map);
    else
        NavigationServer2D::get_singleton()->map_force_update(map);
}

uint32_t map_iteration_id(const RID &map, bool is_3d) {
    if (is_3d)
        return NavigationServer3D::get_singleton()->map_get_iteration_id(map);
    return NavigationServer2D::get_singleton()->map_get_iteration_id(map);
}

/// Brings a navigation map up to date before finishing a bake or running a path
/// query. With async iterations (the project default), map_force_update only
/// starts a region or map build on a worker thread, so an immediate query reads
/// the old iteration. This polls until the iteration id advances (when
/// `changed_from` is set) and stays stable for 5 polls, or 2 seconds pass.
void settle_navigation_map(XoEditorPlugin *plugin, const RID &map, bool is_3d, std::optional<uint32_t> changed_from,
                           std::function<void()> on_settled) {
    const bool map_async = is_3d ? NavigationServer3D::get_singleton()->map_get_use_async_iterations(map)
                                 : NavigationServer2D::get_singleton()->map_get_use_async_iterations(map);
    const Variant region_setting =
        ProjectSettings::get_singleton()->get_setting("navigation/world/region_use_async_iterations", true);
    const bool region_async = region_setting.get_type() == Variant::BOOL ? static_cast<bool>(region_setting) : true;

    force_update_map(map, is_3d);
    if (!map_async && !region_async) {
        on_settled();
        return;
    }

    struct SettleState {
        RID map;
        bool is_3d = false;
        std::optional<uint32_t> changed_from;
        uint32_t last_iteration = 0;
        int stable = 0;
        std::uint64_t last_poll_msec = 0;
        std::uint64_t deadline_msec = 0;
        std::function<void()> on_settled;
    };

    auto st = std::make_shared<SettleState>();
    st->map = map;
    st->is_3d = is_3d;
    st->changed_from = changed_from;
    st->last_iteration = map_iteration_id(map, is_3d);
    st->last_poll_msec = now_msec();
    st->deadline_msec = st->last_poll_msec + 2000;
    st->on_settled = std::move(on_settled);

    plugin->dispatcher().add_poller([st]() {
        constexpr int kStablePolls = 5;
        const std::uint64_t now = now_msec();
        const bool changed = !st->changed_from || st->last_iteration != *st->changed_from;
        if ((changed && st->stable >= kStablePolls) || now >= st->deadline_msec) {
            st->on_settled();
            return true;
        }
        if (now - st->last_poll_msec < 5)
            return false;
        st->last_poll_msec = now;
        force_update_map(st->map, st->is_3d);
        const uint32_t current = map_iteration_id(st->map, st->is_3d);
        if (current == st->last_iteration) {
            ++st->stable;
        } else {
            st->stable = 0;
            st->last_iteration = current;
        }
        return false;
    });
}

void swap_navigation_resource(Node *region, const char *property, const Ref<Resource> &new_value,
                              const Ref<Resource> &old_value) {
    const StringName prop(property);
    UndoAction undo("Bake Navigation");
    undo->add_do_property(region, prop, Variant(new_value));
    undo->add_undo_property(region, prop, old_value.is_valid() ? Variant(old_value) : Variant());
    undo.commit();
    EditorInterface::get_singleton()->mark_scene_as_unsaved();
}

void navigation_bake(XoEditorPlugin *plugin, const proto::NavigationBakeRequest &req, const Reply &reply) {
    Node *root = edited_scene_root();
    Node *node = require_node(req.region_path, root);
    ensure_instance_edit_will_save(node, root);

    std::vector<std::string> warnings;

    if (auto *region = Object::cast_to<NavigationRegion3D>(node)) {
        Ref<NavigationMesh> original = region->get_navigation_mesh();
        Ref<NavigationMesh> work;
        if (original.is_valid()) {
            Ref<Resource> dup = original->duplicate();
            work = Ref<NavigationMesh>(Object::cast_to<NavigationMesh>(dup.ptr()));
        }
        if (work.is_null())
            work.instantiate();
        if (original.is_null()) {
            warnings.push_back("The region had no NavigationMesh; a new one with default settings was baked.");
        } else {
            const String orig_path = original->get_path();
            if (!orig_path.is_empty() && !orig_path.contains("::")) {
                warnings.push_back("The region's NavigationMesh is saved in " + to_std(orig_path) +
                                   ". The baked mesh is inline in the scene; the file is unchanged.");
            }
        }
        Ref<NavigationMeshSourceGeometryData3D> source;
        source.instantiate();
        NavigationServer3D::get_singleton()->parse_source_geometry_data(work, source, region);
        if (!source->has_data()) {
            warnings.push_back(
                "No source geometry was found. Check the mesh's geometry_parsed_geometry_type and "
                "geometry_source_geometry_mode settings.");
        }
        NavigationServer3D::get_singleton()->bake_from_source_geometry_data(work, source);
        const RID map = region->get_navigation_map();
        const uint32_t before = NavigationServer3D::get_singleton()->map_get_iteration_id(map);
        swap_navigation_resource(region, "navigation_mesh", work, original);

        const std::string region_path = req.region_path;
        const std::string region_type = to_std(region->get_class());
        const std::string mesh_type = to_std(work->get_class());
        settle_navigation_map(plugin, map, true, before,
                              [reply, region_path, region_type, mesh_type, work, warnings]() mutable {
                                  const std::int64_t polygons = work->get_polygon_count();
                                  if (polygons == 0) {
                                      warnings.push_back(
                                          "The bake produced no polygons. Check the agent size, cell size and source "
                                          "geometry.");
                                  }
                                  proto::NavigationBakeResult r;
                                  r.region_path = region_path;
                                  r.region_type = region_type;
                                  r.mesh_type = mesh_type;
                                  r.vertex_count = work->get_vertices().size();
                                  r.polygon_count = polygons;
                                  r.warnings = std::move(warnings);
                                  r.undoable = true;
                                  reply.ok(json(r));
                              });
        return;
    }

    if (auto *region = Object::cast_to<NavigationRegion2D>(node)) {
        Ref<NavigationPolygon> original = region->get_navigation_polygon();
        Ref<NavigationPolygon> work;
        if (original.is_valid()) {
            Ref<Resource> dup = original->duplicate();
            work = Ref<NavigationPolygon>(Object::cast_to<NavigationPolygon>(dup.ptr()));
        }
        if (work.is_null())
            work.instantiate();
        if (original.is_null()) {
            warnings.push_back("The region had no NavigationPolygon; a new one with default settings was baked.");
        }
        if (work->get_outline_count() == 0) {
            warnings.push_back(
                "The NavigationPolygon has no outlines, so the bake has no area to fill. Add a traversable outline "
                "first.");
        }
        if (original.is_valid()) {
            const String orig_path = original->get_path();
            if (!orig_path.is_empty() && !orig_path.contains("::")) {
                warnings.push_back("The region's NavigationPolygon is saved in " + to_std(orig_path) +
                                   ". The baked polygon is inline in the scene; the file is unchanged.");
            }
        }
        Ref<NavigationMeshSourceGeometryData2D> source;
        source.instantiate();
        NavigationServer2D::get_singleton()->parse_source_geometry_data(work, source, region);
        NavigationServer2D::get_singleton()->bake_from_source_geometry_data(work, source);
        const RID map = region->get_navigation_map();
        const uint32_t before = NavigationServer2D::get_singleton()->map_get_iteration_id(map);
        swap_navigation_resource(region, "navigation_polygon", work, original);

        const std::string region_path = req.region_path;
        const std::string region_type = to_std(region->get_class());
        const std::string mesh_type = to_std(work->get_class());
        settle_navigation_map(plugin, map, false, before,
                              [reply, region_path, region_type, mesh_type, work, warnings]() mutable {
                                  const std::int64_t polygons = work->get_polygon_count();
                                  if (polygons == 0 && work->get_outline_count() > 0) {
                                      warnings.push_back(
                                          "The bake produced no polygons. Check the agent radius and the outlines.");
                                  }
                                  proto::NavigationBakeResult r;
                                  r.region_path = region_path;
                                  r.region_type = region_type;
                                  r.mesh_type = mesh_type;
                                  r.vertex_count = work->get_vertices().size();
                                  r.polygon_count = polygons;
                                  r.warnings = std::move(warnings);
                                  r.undoable = true;
                                  reply.ok(json(r));
                              });
        return;
    }

    fail(req.region_path + " is a " + to_std(node->get_class()) + ", not a NavigationRegion2D or NavigationRegion3D");
}

void navigation_path(XoEditorPlugin *plugin, const proto::NavigationPathRequest &req, const Reply &reply) {
    if ((req.from.size() != 2 && req.from.size() != 3) || req.to.size() != req.from.size())
        fail("from and to must both have 2 coordinates (2D) or 3 coordinates (3D)");

    Node *root = edited_scene_root();
    const uint32_t layers = static_cast<uint32_t>(
        std::clamp<std::int64_t>(req.navigation_layers.value_or(1), 0, std::numeric_limits<uint32_t>::max()));
    const bool uses_region = req.region_path && !trim(*req.region_path).empty();
    const bool is_3d = req.from.size() == 3;
    const std::string map_label = uses_region ? "region" : "world";

    if (is_3d) {
        RID map;
        if (uses_region) {
            Node *node = require_node(*req.region_path, root);
            auto *region = Object::cast_to<NavigationRegion3D>(node);
            if (region == nullptr) {
                fail(*req.region_path + " is a " + to_std(node->get_class()) +
                     ", not a NavigationRegion3D; 3D points need a 3D region");
            }
            map = region->get_navigation_map();
        } else {
            auto *root_3d = Object::cast_to<Node3D>(root);
            Ref<World3D> world = root_3d != nullptr ? root_3d->get_world_3d() : Ref<World3D>();
            if (world.is_null())
                fail("The edited scene root is not a Node3D; pass --region with a NavigationRegion3D");
            map = world->get_navigation_map();
        }
        const Vector3 from(static_cast<float>(req.from[0]), static_cast<float>(req.from[1]),
                           static_cast<float>(req.from[2]));
        const Vector3 to(static_cast<float>(req.to[0]), static_cast<float>(req.to[1]), static_cast<float>(req.to[2]));
        const bool optimize = req.optimize;
        settle_navigation_map(plugin, map, true, std::nullopt, [reply, map, from, to, optimize, layers, map_label]() {
            const PackedVector3Array path =
                NavigationServer3D::get_singleton()->map_get_path(map, from, to, optimize, layers);
            proto::NavigationPathResult r;
            r.dimension = "3d";
            r.map = map_label;
            double length = 0.0;
            for (int64_t i = 0; i < path.size(); ++i) {
                const Vector3 pt = path[i];
                r.points.push_back({static_cast<double>(pt.x), static_cast<double>(pt.y), static_cast<double>(pt.z)});
                if (i > 0)
                    length += static_cast<double>(path[i - 1].distance_to(pt));
            }
            r.point_count = static_cast<std::int64_t>(r.points.size());
            r.length = length;
            if (r.points.empty()) {
                r.warnings.push_back(
                    "No path was found. Check that the map has a baked region on these navigation layers.");
            }
            reply.ok(json(r));
        });
        return;
    }

    RID map;
    if (uses_region) {
        Node *node = require_node(*req.region_path, root);
        auto *region = Object::cast_to<NavigationRegion2D>(node);
        if (region == nullptr) {
            fail(*req.region_path + " is a " + to_std(node->get_class()) +
                 ", not a NavigationRegion2D; 2D points need a 2D region");
        }
        map = region->get_navigation_map();
    } else {
        auto *root_item = Object::cast_to<CanvasItem>(root);
        Ref<World2D> world = root_item != nullptr ? root_item->get_world_2d() : Ref<World2D>();
        if (world.is_null())
            fail("The edited scene root is not a CanvasItem; pass --region with a NavigationRegion2D");
        map = world->get_navigation_map();
    }
    const Vector2 from(static_cast<float>(req.from[0]), static_cast<float>(req.from[1]));
    const Vector2 to(static_cast<float>(req.to[0]), static_cast<float>(req.to[1]));
    const bool optimize = req.optimize;
    settle_navigation_map(plugin, map, false, std::nullopt, [reply, map, from, to, optimize, layers, map_label]() {
        const PackedVector2Array path =
            NavigationServer2D::get_singleton()->map_get_path(map, from, to, optimize, layers);
        proto::NavigationPathResult r;
        r.dimension = "2d";
        r.map = map_label;
        double length = 0.0;
        for (int64_t i = 0; i < path.size(); ++i) {
            const Vector2 pt = path[i];
            r.points.push_back({static_cast<double>(pt.x), static_cast<double>(pt.y)});
            if (i > 0)
                length += static_cast<double>(path[i - 1].distance_to(pt));
        }
        r.point_count = static_cast<std::int64_t>(r.points.size());
        r.length = length;
        if (r.points.empty()) {
            r.warnings.push_back(
                "No path was found. Check that the map has a baked region on these navigation layers.");
        }
        reply.ok(json(r));
    });
}

} // namespace

void register_navigation_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    XoEditorPlugin *p = &plugin;

    d.on_async<proto::method::navigationBake>(
        [p](const proto::NavigationBakeRequest &req, const Reply &reply) { navigation_bake(p, req, reply); });
    d.on_async<proto::method::navigationPath>(
        [p](const proto::NavigationPathRequest &req, const Reply &reply) { navigation_path(p, req, reply); });
}

} // namespace xo
