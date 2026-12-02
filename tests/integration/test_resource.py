#!/usr/bin/env python3
"""End-to-end test of the resource verbs (xoCmdResource.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_resource.py
"""

import json
import time

from harness import Editor, check, expect_error, finish, xo, xo_json


def ev(code):
    return xo_json("eval", code).get("result")


def undo(name):
    r = xo_json("editor", "undo")
    return r.get("count") == 1 and r.get("action_name") == name, r


def search(*args):
    return [e["path"] for e in xo_json("resource", "search", *args)]


def wait_for_search(path, *args, timeout=10):
    """A file in a new folder needs an editor scan, which runs over some frames."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if path in search(*args):
            return True
        time.sleep(0.2)
    return False


def main():
    with Editor() as ed:
        # info
        r = xo_json("resource", "info", "StyleBoxFlat")
        names = {p["name"]: p for p in r["properties"]}
        check("info", r["type"] == "StyleBoxFlat" and r["parent_class"] == "StyleBox" and r["can_instantiate"]
              and not r["is_abstract"] and r["property_count"] == len(r["properties"]) and "bg_color" in names, r)
        check("info property types", names.get("bg_color", {}).get("type") == "Color", names.get("bg_color"))
        check("info has no concrete_subclasses for a concrete class", "concrete_subclasses" not in r)
        r = xo_json("resource", "info", "Shape2D")
        check("info of an abstract class", r["is_abstract"] and not r["can_instantiate"] and r["properties"] == []
              and "RectangleShape2D" in r.get("concrete_subclasses", []), r)
        expect_error("info of an unknown class", ["resource", "info", "Nope"], "Unknown class: Nope")
        expect_error("info of a node class", ["resource", "info", "Node2D"], "Class is not a Resource: Node2D")
        table = xo("--output", "table", "resource", "info", "StyleBoxFlat").stdout.splitlines()
        check("info table", table[:5] == ["type\tStyleBoxFlat", "parent_class\tStyleBox", "can_instantiate\ttrue",
                                          "is_abstract\tfalse", f"property_count\t{len(names)}"]
              and table[5] == "" and table[6] == "name\ttype\tclass_name\thint\thint_string\tusage", table[:7])

        # create
        r = xo_json("resource", "create", "res://styles/box.tres", "--type", "StyleBoxFlat",
                    "--property", "bg_color=Color(1, 0, 0, 1)", "--property", "corner_radius_top_left=4")
        check("create", r == {"path": "res://styles/box.tres", "type": "StyleBoxFlat",
                              "changed_properties": ["bg_color", "corner_radius_top_left"]}, r)
        check("create writes the file", ed.path("styles/box.tres").exists())
        expect_error("create over a file", ["resource", "create", "res://styles/box.tres", "--type", "StyleBoxFlat"],
                     "Resource already exists: res://styles/box.tres")
        expect_error("create with an unknown property",
                     ["resource", "create", "res://styles/x.tres", "--type", "StyleBoxFlat", "--property", "nope=1"],
                     "Unknown resource property 'nope'")
        expect_error("create with a bad assignment",
                     ["resource", "create", "res://styles/x.tres", "--type", "StyleBoxFlat", "--property", "nope"],
                     "--property values must use NAME=VARIANT", code=64)
        expect_error("create of an abstract class", ["resource", "create", "res://x.tres", "--type", "Shape2D"],
                     "Resource type is abstract or not instantiable: Shape2D")
        expect_error("create outside the project", ["resource", "create", "res://../x.tres", "--type", "Curve"],
                     "Path must be inside the project")
        r = xo_json("resource", "create", "res://styles/json.tres", "--type", "StyleBoxFlat",
                    "--properties-json", '{"border_width_left": "3"}')
        check("create with --properties-json", r["changed_properties"] == ["border_width_left"], r)
        expect_error("create with bad --properties-json",
                     ["resource", "create", "res://styles/y.tres", "--type", "StyleBoxFlat", "--properties-json", "[1]"],
                     "--properties-json must be a JSON object with string values", code=64)

        # load
        r = xo_json("resource", "load", "res://styles/box.tres")
        props = {p["name"]: p for p in r["properties"]}
        check("load", r["path"] == "res://styles/box.tres" and r["type"] == "StyleBoxFlat"
              and props["corner_radius_top_left"] == {"name": "corner_radius_top_left", "type": "int", "value": "4"}
              and props["bg_color"]["type"] == "Color", r)
        expect_error("load of a missing file", ["resource", "load", "res://none.tres"],
                     "Could not load resource: res://none.tres")
        md = xo("--output", "markdown", "resource", "load", "res://styles/box.tres").stdout.splitlines()
        check("load markdown", md[:4] == ["| field | value |", "| --- | --- |", "| path | res://styles/box.tres |",
                                          "| type | StyleBoxFlat |"] and "| name | type | value |" in md, md[:6])

        # update
        r = xo_json("resource", "update", "res://styles/box.tres", "--property", "corner_radius_top_left=9")
        check("update", r == {"path": "res://styles/box.tres", "type": "StyleBoxFlat",
                              "changed_properties": ["corner_radius_top_left"]}, r)
        check("update writes the file", "corner_radius_top_left = 9" in ed.path("styles/box.tres").read_text())
        expect_error("update needs a property", ["resource", "update", "res://styles/box.tres"],
                     "Provide at least one --property or --properties-json", code=64)
        expect_error("update of a missing file", ["resource", "update", "res://none.tres", "--property", "a=1"],
                     "Could not load resource: res://none.tres")
        table = xo("--output", "table", "resource", "update", "res://styles/box.tres",
                   "--property", "corner_radius_top_left=9", "--property", "border_width_top=1").stdout
        check("update table", table == "path\tres://styles/box.tres\ntype\tStyleBoxFlat\n"
                                       "changed_properties\tborder_width_top, corner_radius_top_left\n", table)

        box = 'load("res://styles/box.tres")'
        expect_error("update with one bad property", ["resource", "update", "res://styles/box.tres",
                                                      "--property", "bg_color=Color(0, 1, 0, 1)",
                                                      "--property", "bogus=1"], "Unknown resource property 'bogus'")
        check("a failed update changes nothing", ev(box + ".bg_color") == "(1.0, 0.0, 0.0, 1.0)", ev(box + ".bg_color"))
        expect_error("update with a value of the wrong type", ["resource", "update", "res://styles/box.tres",
                                                               "--property", "bg_color=Color(0, 1, 0, 1)",
                                                               "--property", 'corner_radius_top_left="big"'],
                     "Godot would store a zeroed value")
        check("a wrong type changes nothing", ev(box + ".bg_color") == "(1.0, 0.0, 0.0, 1.0)" and
              ev(box + ".corner_radius_top_left") == "9")

        # search
        check("search finds a file in a new folder", wait_for_search("res://styles/box.tres", "--type", "StyleBoxFlat"))
        r = xo_json("resource", "search", "--type", "StyleBoxFlat")
        check("search by type", r == [{"path": "res://styles/box.tres", "type": "StyleBoxFlat"},
                                      {"path": "res://styles/json.tres", "type": "StyleBoxFlat"}], r)
        check("search by path", search("--path", "BOX") == ["res://styles/box.tres"])
        check("search by base class", "res://styles/box.tres" in search("--base", "StyleBox")
              and "res://main.tscn" not in search("--base", "StyleBox"))
        check("search without filters", "res://main.tscn" in search())
        table = xo("--output", "table", "resource", "search", "--path", "box").stdout
        check("search table", table == "path\ttype\nres://styles/box.tres\tStyleBoxFlat\n", table)

        # delete
        r = xo_json("resource", "delete", "res://styles/json.tres")
        check("delete", r == {"path": "res://styles/json.tres", "type": "StyleBoxFlat", "changed_properties": []}, r)
        check("delete removes the file", not ed.path("styles/json.tres").exists())
        expect_error("delete of a missing file", ["resource", "delete", "res://styles/json.tres"],
                     "Resource does not exist: res://styles/json.tres")

        # curve
        expect_error("curve needs a type for a new file", ["resource", "curve", "res://c.tres", "--points", "[[0,0]]"],
                     "res://c.tres does not exist; pass --type Curve, Curve2D, or Curve3D to create it")
        r = xo_json("resource", "curve", "res://c2.tres", "--type", "Curve2D", "--points", "[[0,0],[10,5,1,1,2,2]]")
        check("curve creates a Curve2D", r == {"path": "res://c2.tres", "type": "Curve2D",
                                               "changed_properties": ["points"]}, r)
        check("curve points", ev('load("res://c2.tres").point_count') == "2"
              and ev('load("res://c2.tres").get_point_out(1)') == "(2.0, 2.0)")
        r = xo_json("resource", "curve", "res://c2.tres", "--points", "[[1,1]]")
        check("curve replaces the points", r["type"] == "Curve2D" and ev('load("res://c2.tres").point_count') == "1")
        r = xo_json("resource", "curve", "res://c1.tres", "--type", "Curve", "--points", "[[0,0],[1,1,0.5]]")
        check("curve creates a Curve", r["type"] == "Curve" and ev('load("res://c1.tres").point_count') == "2", r)
        expect_error("curve3d points need three numbers",
                     ["resource", "curve", "res://c3.tres", "--type", "Curve3D", "--points", "[[1,2]]"],
                     "Curve3D points need [x, y, z, inX, inY, inZ, outX, outY, outZ]")
        expect_error("curve on another resource", ["resource", "curve", "res://styles/box.tres", "--points", "[[0,0]]"],
                     "res://styles/box.tres is a StyleBoxFlat, not a Curve, Curve2D, or Curve3D")
        expect_error("curve with bad JSON", ["resource", "curve", "res://c2.tres", "--points", "[[0,"],
                     "Invalid points JSON", code=64)
        expect_error("curve with no points", ["resource", "curve", "res://c2.tres", "--points", "[]"],
                     "Provide at least one point")

        # environment
        r = xo_json("resource", "environment", "res://env/outdoor.tres")
        check("environment outdoor", r == {"path": "res://env/outdoor.tres", "type": "Environment", "changed_properties":
                                           ["background_mode", "ambient_light_source", "tonemap_mode", "sky"]}, r)
        check("environment has a sky", ev('load("res://env/outdoor.tres").sky.sky_material.get_class()')
              == "ProceduralSkyMaterial")
        r = xo_json("resource", "environment", "res://env/night.tres", "--preset", "night")
        check("environment night", r["changed_properties"][-1] == "glow_enabled"
              and ev('load("res://env/night.tres").glow_enabled') == "true", r)
        r = xo_json("resource", "environment", "res://env/studio.tres", "--preset", "studio")
        check("environment studio has no sky", "sky" not in r["changed_properties"]
              and ev('load("res://env/studio.tres").background_mode') == "1", r)
        r = xo_json("resource", "environment", "res://env/indoor.tres", "--preset", "indoor", "--sky")
        check("environment indoor --sky", "sky" in r["changed_properties"], r)
        expect_error("environment with an unknown preset", ["resource", "environment", "res://e.tres", "--preset", "x"],
                     "Unknown environment preset 'x'; use outdoor, indoor, studio, or night")
        expect_error("environment over a file", ["resource", "environment", "res://env/night.tres"],
                     "Resource already exists: res://env/night.tres")

        # gradient-texture
        r = xo_json("resource", "gradient-texture", "res://tex/grad.tres", "--fill", "radial", "--width", "32",
                    "--stops", '[{"offset": 1, "color": "#0000ff"}, {"offset": 0, "color": "1,0,0"}]')
        check("gradient-texture", r == {"path": "res://tex/grad.tres", "type": "GradientTexture2D",
                                        "changed_properties": ["gradient", "width", "height", "fill"]}, r)
        check("gradient-texture sorts the stops", ev('load("res://tex/grad.tres").gradient.colors[0]')
              == "(1.0, 0.0, 0.0, 1.0)" and ev('load("res://tex/grad.tres").width') == "32"
              and ev('load("res://tex/grad.tres").height') == "64")
        expect_error("gradient-texture needs two stops",
                     ["resource", "gradient-texture", "res://g.tres", "--stops", '[{"offset": 0, "color": "#fff"}]'],
                     "Provide at least two gradient stops")
        expect_error("gradient-texture with a bad color",
                     ["resource", "gradient-texture", "res://g.tres", "--stops",
                      '[{"offset": 0, "color": "#zz"}, {"offset": 1, "color": "red"}]'], "Invalid color '#zz'")
        expect_error("gradient-texture with a bad fill",
                     ["resource", "gradient-texture", "res://g.tres", "--fill", "cone", "--stops",
                      '[{"offset": 0, "color": "#fff"}, {"offset": 1, "color": "#000"}]'],
                     "Unknown fill 'cone'; use linear, radial, or square")
        expect_error("gradient-texture with bad JSON", ["resource", "gradient-texture", "res://g.tres", "--stops", "{"],
                     "Invalid stops JSON", code=64)

        # noise-texture
        r = xo_json("resource", "noise-texture", "res://tex/noise.tres", "--noise-type", "cellular", "--seed", "7",
                    "--width", "16", "--height", "16", "--seamless")
        check("noise-texture", r == {"path": "res://tex/noise.tres", "type": "NoiseTexture2D",
                                     "changed_properties": ["noise", "width", "height", "seamless"]}, r)
        check("noise-texture settings", ev('load("res://tex/noise.tres").noise.noise_type') == "2"
              and ev('load("res://tex/noise.tres").noise.seed') == "7"
              and ev('load("res://tex/noise.tres").seamless') == "true")
        expect_error("noise-texture with a bad type", ["resource", "noise-texture", "res://n.tres", "--noise-type", "x"],
                     "Unknown noise type")

        # set (changes the scene: one undo action each)
        xo_json("node", "create", "/Sprite", "--type", "Sprite2D")
        r = xo_json("resource", "set", "/Sprite", "texture", "res://tex/grad.tres")
        check("set", r == {"node_path": "/Sprite", "property_name": "texture", "resource_path": "res://tex/grad.tres",
                           "resource_type": "GradientTexture2D"}, r)
        check("set assigns the resource",
              ev('EditorInterface.get_edited_scene_root().get_node("Sprite").texture.resource_path')
              == "res://tex/grad.tres")
        ok, u = undo("Set resource texture")
        check("undo set", ok and ev('EditorInterface.get_edited_scene_root().get_node("Sprite").texture == null') == "true", u)
        r = xo_json("resource", "set", "/Sprite", "material", "--new", "CanvasItemMaterial")
        check("set --new", r == {"node_path": "/Sprite", "property_name": "material",
                                 "resource_type": "CanvasItemMaterial"}, r)
        r = xo_json("resource", "set", "/Sprite", "material", "--clear")
        check("set --clear", r == {"node_path": "/Sprite", "property_name": "material"}, r)
        check("set --clear removes the resource",
              ev('EditorInterface.get_edited_scene_root().get_node("Sprite").material == null') == "true")
        expect_error("set of an incompatible type", ["resource", "set", "/Sprite", "texture", "--new", "StyleBoxFlat"],
                     "Resource type 'StyleBoxFlat' is incompatible with property 'texture'")
        expect_error("set of an incompatible file", ["resource", "set", "/Sprite", "texture", "res://styles/box.tres"],
                     "Resource type 'StyleBoxFlat' is incompatible with property 'texture'")
        expect_error("set of a property that is not a resource", ["resource", "set", "/Sprite", "position", "--clear"],
                     "Property 'position' does not accept a Resource")
        expect_error("set of an unknown property", ["resource", "set", "/Sprite", "nope", "--clear"],
                     "Unknown property name 'nope'")
        expect_error("set on a missing node", ["resource", "set", "/Nope", "texture", "--clear"],
                     "Could not resolve node path: /Nope")
        expect_error("set needs one source", ["resource", "set", "/Sprite", "texture"],
                     "Provide exactly one of RESOURCE_PATH, --clear, or --new TYPE", code=64)
        table = xo("--output", "table", "resource", "set", "/Sprite", "texture", "res://tex/grad.tres").stdout
        check("set table", table == "node_path\t/Sprite\nproperty_name\ttexture\nresource_path\tres://tex/grad.tres\n"
                                    "resource_type\tGradientTexture2D\n", table)

        # inline
        xo_json("node", "create", "/Body", "--type", "StaticBody2D")
        xo_json("node", "create", "/Body/Shape", "--type", "CollisionShape2D")
        r = xo_json("resource", "inline", "/Body/Shape", "shape", "--type", "RectangleShape2D",
                    "--set", "size=Vector2(10, 20)")
        check("inline", r == {"node_path": "/Body/Shape", "property_name": "shape",
                              "resource_type": "RectangleShape2D"}, r)
        shape = 'EditorInterface.get_edited_scene_root().get_node("Body/Shape").shape'
        check("inline sets the properties", ev(shape + ".size") == "(10.0, 20.0)")
        ok, u = undo("Set resource shape")
        check("one undo removes the inline resource", ok and ev(shape + " == null") == "true", u)
        expect_error("inline with an unknown property",
                     ["resource", "inline", "/Body/Shape", "shape", "--type", "RectangleShape2D", "--set", "nope=1"],
                     "RectangleShape2D has no property 'nope'")
        check("a failed inline changes nothing", ev(shape + " == null") == "true")
        expect_error("inline with a value of the wrong type",
                     ["resource", "inline", "/Body/Shape", "shape", "--type", "RectangleShape2D", "--set", 'size="big"'],
                     "Godot would store a zeroed value")
        check("a wrong type changes nothing", ev(shape + " == null") == "true")
        r = xo_json("resource", "inline", "/Sprite", "texture", "--type", "AtlasTexture",
                    "--set", "atlas=res://tex/grad.tres")
        check("inline loads a res:// value", ev('EditorInterface.get_edited_scene_root().get_node("Sprite")'
                                                '.texture.atlas.resource_path') == "res://tex/grad.tres", r)
        ok, u = undo("Set resource texture")
        check("undo inline with a res:// value", ok, u)
        expect_error("inline with a bad assignment",
                     ["resource", "inline", "/Body/Shape", "shape", "--type", "RectangleShape2D", "--set", "size"],
                     "Property assignment 'size' must be NAME=VALUE", code=64)

        # S2 resource inspect
        ins = xo_json("resource", "inspect", "--path", "res://tex/grad.tres")
        check("resource inspect file",
              ins["resource_path"] == "res://tex/grad.tres"
              and len(ins["resources"]) >= 2
              and ins["resources"][0]["type"] == "GradientTexture2D", ins)
        ins_node = xo_json("resource", "inspect", "/Sprite", "texture")
        check("resource inspect node property",
              ins_node["node_path"] == "/Sprite"
              and ins_node["property"] == "texture"
              and ins_node["resources"][0]["type"] == "GradientTexture2D", ins_node)

        # S3 inline resource builders & environment --set/--sky-set & --overwrite
        xo_json("node", "create", "/WorldEnv", "--type", "WorldEnvironment")
        env_in = xo_json("resource", "environment", "--node", "/WorldEnv", "--property", "environment",
                         "--preset", "outdoor", "--set", "tonemap_exposure=1.25",
                         "--sky-set", "sun_angle_max=45.0")
        check("environment inline builder with --set and --sky-set",
              env_in["type"] == "Environment"
              and "tonemap_exposure" in env_in["changed_properties"]
              and "sky.sun_angle_max" in env_in["changed_properties"], env_in)
        check("undo inline environment builder", undo("Create Environment")[0])
        expect_error("inline builder rejects incompatible resource type",
                     ["resource", "environment", "--node", "/Sprite", "--property", "texture", "--preset", "outdoor"],
                     "incompatible with property 'texture'")
        # --overwrite must refresh an already-cached resource (#7).
        ev('ResourceLoader.load("res://tex/grad.tres")')
        grad_ov = xo_json("resource", "gradient-texture", "res://tex/grad.tres", "--overwrite",
                          "--stops", '[{"offset":0,"color":"#000000"},{"offset":1,"color":"#ffffff"}]',
                          "--width", "16", "--height", "16")
        check("gradient-texture --overwrite", grad_ov["path"] == "res://tex/grad.tres", grad_ov)
        check("gradient-texture --overwrite updates cached resource",
              ev('ResourceLoader.load("res://tex/grad.tres").width') == "16")

        # batch rollback of a resource change
        steps = [["resource", "set", "/Sprite", "material", "--new", "CanvasItemMaterial"],
                 ["resource", "set", "/Nope", "texture", "--clear"]]
        p = xo("batch", "--json", json.dumps(steps), check=False)
        check("batch rolls back resource set", p.returncode == 31 and
              ev('EditorInterface.get_edited_scene_root().get_node("Sprite").material == null') == "true", p.stdout)
    finish()


if __name__ == "__main__":
    main()
