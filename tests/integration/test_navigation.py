#!/usr/bin/env python3
"""End-to-end test of `xo navigation bake` and `xo navigation path` (2D and 3D)."""

from harness import Editor, check, expect_error, finish, xo, xo_json


def undo():
    return xo_json("editor", "undo")


def ev(code):
    return xo_json("eval", code).get("result")


def test_navigation_3d():
    xo_json("scene", "create", "--path", "res://nav3d.tscn", "--root-type", "Node3D")
    xo_json("node", "create", "/Region", "--type", "NavigationRegion3D")
    xo_json("node", "create", "/Region/Floor", "--type", "MeshInstance3D")
    xo_json("resource", "inline", "/Region/Floor", "mesh", "--type", "BoxMesh",
            "--set", "size=Vector3(10, 0.5, 10)")

    r = xo_json("navigation", "bake", "/Region")
    check("navigation bake 3D",
          r["region_path"] == "/Region"
          and r["region_type"] == "NavigationRegion3D"
          and r["mesh_type"] == "NavigationMesh"
          and r["polygon_count"] > 0
          and r["vertex_count"] > 0
          and r["undoable"] is True, r)
    check("navigation bake 3D warns when no mesh existed",
          any("had no NavigationMesh" in w for w in r["warnings"]), r)

    p = xo_json("navigation", "path", "--from", "-3,0.25,-3", "--to", "3,0.25,3")
    check("navigation path 3D world map",
          p["dimension"] == "3d"
          and p["map"] == "world"
          and p["point_count"] >= 2
          and p["length"] > 5.0
          and p["warnings"] == [], p)

    p2 = xo_json("navigation", "path", "--from", "-3,0.25,-3", "--to", "3,0.25,3", "--region", "/Region", "--no-optimize")
    check("navigation path 3D region map",
          p2["dimension"] == "3d" and p2["map"] == "region" and p2["point_count"] >= 2, p2)

    t = xo("--output", "table", "navigation", "path", "--from", "-3,0.25,-3", "--to", "3,0.25,3").stdout
    check("navigation path table output", "dimension\t3d" in t and "point_count\t" in t, t)

    undo()
    check("undo navigation bake 3D restores null mesh",
          ev('EditorInterface.get_edited_scene_root().get_node("Region").navigation_mesh == null') == "true")

    expect_error("navigation bake on non-region", ["navigation", "bake", "/Region/Floor"],
                 "not a NavigationRegion2D or NavigationRegion3D")
    expect_error("navigation path mismatched dimensions",
                 ["navigation", "path", "--from", "0,0", "--to", "1,2,3"],
                 "must both be 2D", code=64)


def test_navigation_2d():
    xo_json("scene", "create", "--path", "res://nav2d.tscn", "--root-type", "Node2D")
    xo_json("node", "create", "/Region2D", "--type", "NavigationRegion2D")
    ev(
        'var reg = EditorInterface.get_edited_scene_root().get_node("Region2D")\n'
        'var poly = NavigationPolygon.new()\n'
        'poly.add_outline(PackedVector2Array([Vector2(0, 0), Vector2(200, 0), Vector2(200, 200), Vector2(0, 200)]))\n'
        'reg.navigation_polygon = poly\n'
        'return true'
    )

    r = xo_json("navigation", "bake", "/Region2D")
    check("navigation bake 2D",
          r["region_path"] == "/Region2D"
          and r["region_type"] == "NavigationRegion2D"
          and r["mesh_type"] == "NavigationPolygon"
          and r["polygon_count"] > 0
          and r["vertex_count"] > 0, r)

    p = xo_json("navigation", "path", "--from", "20,20", "--to", "180,180", "--region", "/Region2D")
    check("navigation path 2D",
          p["dimension"] == "2d"
          and p["map"] == "region"
          and p["point_count"] >= 2
          and p["length"] > 100.0, p)

    undo()
    check("undo navigation bake 2D restores unbaked polygon",
          ev('EditorInterface.get_edited_scene_root().get_node("Region2D").navigation_polygon.get_polygon_count()') == "0")


def main():
    with Editor():
        test_navigation_3d()
        test_navigation_2d()
    finish()


if __name__ == "__main__":
    main()
