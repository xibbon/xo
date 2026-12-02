#!/usr/bin/env python3
"""End-to-end test of the ui, theme, material, particles, camera, audio and csg
verbs (xoCmdWorkflows.swift port).

    XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot python3 tests/integration/test_workflows.py
"""

import json
import math
import struct
import time
import wave

from harness import HEADLESS, Editor, check, expect_error, finish, xo, xo_json


def undo():
    return xo_json("editor", "undo")


def value_of(path, prop):
    r = xo_json("node", "property", "get", path, prop)
    return r["properties"][0]["value"]


def exists(path):
    return xo("node", "property", "get", path, "name", check=False).returncode == 0


def ev(code):
    return xo_json("eval", code).get("result")


def has_method(name):
    return name in xo_json("call", "info").get("capabilities", [])


def write_wav(path, seconds=0.5, rate=8000):
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        frames = b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 440 * i / rate)))
                          for i in range(int(seconds * rate)))
        w.writeframes(frames)


def test_ui():
    xo_json("node", "create", "/UI", "--type", "Control")
    r = xo_json("ui", "anchor", "/UI", "full_rect")
    check("ui anchor", r["node_path"] == "/UI" and r["preset"] == "full_rect" and r["anchors"] == [0, 0, 1, 1], r)
    undo()
    check("undo ui anchor", value_of("/UI", "anchor_right") == "0.0", value_of("/UI", "anchor_right"))
    r = xo_json("ui", "anchor", "/Label", "center", "--mode", "keep-size", "--margin", "-10")
    check("ui anchor with mode and a negative margin", r["anchors"] == [0.5, 0.5, 0.5, 0.5], r)
    t = xo("--output", "table", "ui", "anchor", "/UI", "top_wide").stdout
    check("ui anchor table", "anchors\t0.0, 0.0, 1.0, 0.0" in t and "preset\ttop_wide" in t, t)
    expect_error("ui anchor with an unknown preset", ["ui", "anchor", "/UI", "nope"], "Unknown anchor preset 'nope'")
    expect_error("ui anchor on a node that is not a Control", ["ui", "anchor", "/", "center"],
                 "Node at / is not a Control")
    expect_error("ui anchor with an unknown mode", ["ui", "anchor", "/UI", "center", "--mode", "x"],
                 "Unknown resize mode 'x'")
    expect_error("ui anchor on a missing node", ["ui", "anchor", "/Nope", "center"],
                 "Could not resolve node path: /Nope")

    r = xo_json("ui", "text", "/Label", "Hi there")
    check("ui text", r == {"node_path": "/Label", "property_name": "text", "value": "Hi there"}, r)
    undo()
    check("undo ui text", value_of("/Label", "text") == "xo fixture")
    xo_json("node", "create", "/UI/Edit", "--type", "LineEdit")
    r = xo_json("ui", "text", "/UI/Edit", "type here")
    check("ui text on a LineEdit uses text", r["property_name"] == "text", r)
    expect_error("ui text on a node without text", ["ui", "text", "/", "x"], "Node2D has no text property")

    spec = {"type": "VBoxContainer", "name": "Menu", "anchor": "center",
            "props": {"custom_minimum_size": "Vector2(200, 0)"},
            "children": [{"type": "Button", "name": "Play", "text": "Play"},
                         {"type": "Label", "text": "v1.0"},
                         {"type": "Panel", "name": "Box", "text": "ignored"}]}
    r = xo_json("ui", "build", "--parent", "/UI", "--spec", json.dumps(spec), "--dry-run")
    check("ui build dry run", r["dry_run"] and r["created"] == [] and not exists("/UI/Menu"), r)
    check("ui build warns about text on a Panel", any("has no text property" in w for w in r["warnings"]), r)
    r = xo_json("ui", "build", "--parent", "/UI", "--spec", json.dumps(spec))
    check("ui build", r["created"] == ["/UI/Menu", "/UI/Menu/Play", "/UI/Menu/Label", "/UI/Menu/Box"]
          and not r["dry_run"], r)
    check("ui build sets text and props", value_of("/UI/Menu/Play", "text") == "Play"
          and value_of("/UI/Menu", "custom_minimum_size") == "(200.0, 0.0)"
          and value_of("/UI/Menu", "anchor_left") == "0.5")
    undo()
    check("one undo removes the built tree", not exists("/UI/Menu"))
    xo_json("editor", "redo")
    check("redo builds it again", exists("/UI/Menu/Label"))
    expect_error("ui build with an existing name", ["ui", "build", "--parent", "/UI", "--spec", json.dumps(spec)],
                 "/UI already has a child named 'Menu'")
    expect_error("ui build with a type that is not a Control",
                 ["ui", "build", "--spec", '{"type": "Node2D", "name": "N"}'], "/N: 'Node2D' is not a Control")
    expect_error("ui build with duplicate children",
                 ["ui", "build", "--spec", '{"type": "HBoxContainer", "name": "H", "children": '
                                           '[{"type": "Button"}, {"type": "Button"}]}'],
                 "/H: duplicate child name 'Button'")
    expect_error("ui build with an unknown type", ["ui", "build", "--spec", '{"type": "Nope"}'],
                 "/Nope: type 'Nope' cannot be instantiated")
    expect_error("ui build with a bad property", ["ui", "build", "--spec",
                                                  '{"type": "Button", "name": "B", "props": {"nope": "1"}}'],
                 "Unknown property name 'nope'")
    check("a failed build leaves nothing", not exists("/B"))
    expect_error("ui build with bad JSON", ["ui", "build", "--spec", "{"], "Invalid spec JSON", code=64)
    expect_error("ui build needs a spec", ["ui", "build"], "Provide the JSON inline or with --file.", code=64)

    recipe = [{"rect": [0, 0, 10, 10], "color": "#ff0000"}, {"line": [[0, 0], [5, 5]], "color": [1, 1, 1]}]
    r = xo_json("ui", "draw", "/UI", "--recipe", json.dumps(recipe))
    check("ui draw", r == {"node_path": "/UI", "script_path": "res://xogot_draw_recipe.gd", "ops": 2}, r)
    check("ui draw stores the recipe", json.loads(value_of("/UI", "recipe_json")) == recipe)
    undo()
    check("undo ui draw removes the script", ev('return EditorInterface.get_edited_scene_root().get_node("UI").get_script() == null')
          == "true")
    xo_json("ui", "draw", "/UI", "--recipe", "[]")
    # S1 bare JSON numbers/booleans in ui build props & S3 ui override
    bare_spec = {"type": "GridContainer", "name": "Grid", "props": {"columns": 3, "clip_contents": True}}
    rb = xo_json("ui", "build", "--parent", "/UI", "--spec", json.dumps(bare_spec))
    check("ui build accepts bare JSON numbers and booleans",
          rb["created"] == ["/UI/Grid"] and value_of("/UI/Grid", "columns") == "3"
          and value_of("/UI/Grid", "clip_contents") == "true", rb)
    ov = xo_json("ui", "override", "/UI/Menu/Play", "--color", "font_color=#00ff00", "--font-size", "font_size=22")
    check("ui override set",
          ov["node_path"] == "/UI/Menu/Play"
          and "theme_override_colors/font_color" in ov["changed_properties"]
          and "theme_override_font_sizes/font_size" in ov["changed_properties"], ov)
    undo()
    check("undo ui override",
          ev('EditorInterface.get_edited_scene_root().get_node("UI/Menu/Play").has_theme_color_override("font_color")')
          == "false")
    expect_error("ui draw needs an array", ["ui", "draw", "/UI", "--recipe", "{}"],
                 "The recipe must be a JSON array of drawing ops")
    expect_error("ui draw checks the ops", ["ui", "draw", "/UI", "--recipe", '[{"rect": [1, 2]}]'],
                 "draw op 0 'rect' needs [x, y, width, height]")
    expect_error("ui draw checks the colors", ["ui", "draw", "/UI", "--recipe",
                                               '[{"circle": [1, 2, 3], "color": "#zz"}]'], "Invalid color '#zz'")
    expect_error("ui draw needs a hex color string", ["ui", "draw", "/UI", "--recipe",
                                                      '[{"circle": [1, 2, 3], "color": "1,0,0"}]'],
                 "'color' string must be a hex color")
    expect_error("ui draw checks the width type", ["ui", "draw", "/UI", "--recipe",
                                                   '[{"line": [[0, 0], [1, 1]], "width": "2"}]'],
                 "draw op 0 'width' must be a number")
    expect_error("ui draw checks the filled type", ["ui", "draw", "/UI", "--recipe",
                                                    '[{"rect": [0, 0, 1, 1], "filled": 1}]'],
                 "draw op 0 'filled' must be true or false")
    expect_error("ui draw needs one shape", ["ui", "draw", "/UI", "--recipe", '[{"color": "#fff"}]'],
                 "draw op 0 needs exactly one of line, rect")
    xo_json("script", "create", "res://other.gd", "--string", "extends Control\n")
    xo_json("script", "attach", "/UI/Edit", "res://other.gd")
    expect_error("ui draw on a node with another script", ["ui", "draw", "/UI/Edit", "--recipe", "[]"],
                 "already has script res://other.gd")


def test_theme():
    if has_method("resourceCreate"):
        r = xo_json("theme", "create", "res://ui/main.tres")
        check("theme create", r["path"] == "res://ui/main.tres" and r["type"] == "Theme", r)
    else:
        ev('var ok = DirAccess.make_dir_recursive_absolute("res://ui")\nreturn ResourceSaver.save(Theme.new(), "res://ui/main.tres")')
        print("       (theme create skipped: no resourceCreate yet)")
    r = xo_json("theme", "set", "res://ui/main.tres", "--class", "Button", "--color", "font_color=#ff0000",
                "--constant", "h_separation=8", "--font-size", "font_size=18")
    check("theme set", r == {"path": "res://ui/main.tres", "type": "Theme", "changed_properties": [
        "color/font_color", "constant/h_separation", "font_size/font_size"]}, r)
    check("theme set saves the file", ev('var t = ResourceLoader.load("res://ui/main.tres", "", 2)\n'
                                         'return [t.get_color("font_color", "Button"), '
                                         't.get_constant("h_separation", "Button")]') == "[(1.0, 0.0, 0.0, 1.0), 8]")
    t = xo("--output", "table", "theme", "set", "res://ui/main.tres", "--class", "Label", "--color",
           "font_color=1,1,1").stdout
    check("theme set table", "changed_properties\tcolor/font_color" in t, t)
    expect_error("theme set with a bad constant", ["theme", "set", "res://ui/main.tres", "--class", "B",
                                                   "--constant", "x=big"],
                 "--constant value for 'x' must be an integer, got 'big'", code=64)
    expect_error("theme set with a bad color", ["theme", "set", "res://ui/main.tres", "--class", "B",
                                                "--color", "x=#qq"], "Invalid color '#qq'")
    expect_error("theme set with a bad item name", ["theme", "set", "res://ui/main.tres", "--class", "Button",
                                                    "--color", "font-color=#ff0000"],
                 "Invalid theme item name 'font-color'")
    expect_error("theme set with a bad class name", ["theme", "set", "res://ui/main.tres", "--class", "My Button",
                                                     "--constant", "x=1"], "Invalid theme class name 'My Button'")
    expect_error("theme stylebox with a bad item name", ["theme", "stylebox", "res://ui/main.tres", "--class",
                                                         "Button", "--item", "a.b", "--bg", "#333333"],
                 "Invalid theme item name 'a.b'")
    expect_error("theme set on a missing theme", ["theme", "set", "res://none.tres", "--class", "B"],
                 "Could not load Theme: res://none.tres")

    r = xo_json("theme", "stylebox", "res://ui/main.tres", "--class", "Button", "--item", "normal", "--bg", "#333333",
                "--border", "2", "--radius", "4", "--margins", "4", "--no-antialias")
    check("theme stylebox", r["changed_properties"] == ["stylebox/Button/normal", "bg_color", "border_width",
                                                        "corner_radius", "content_margins", "anti_aliasing"], r)
    check("theme stylebox saves a StyleBoxFlat",
          ev('var b = ResourceLoader.load("res://ui/main.tres", "", 2).get_stylebox("normal", "Button")\n'
             'return [b.get_class(), b.border_width_left, b.corner_radius_top_left, b.anti_aliasing]')
          == '["StyleBoxFlat", 2, 4, false]')
    r = xo_json("theme", "stylebox", "res://ui/main.tres", "--class", "Button", "--item", "normal",
                "--margins", "1", "2", "3", "4", "--shadow", "3", "--shadow-color", "0,0,0,0.5")
    check("theme stylebox keeps earlier values",
          ev('var b = ResourceLoader.load("res://ui/main.tres", "", 2).get_stylebox("normal", "Button")\n'
             'return [b.border_width_left, b.content_margin_right, b.shadow_size]') == "[2, 3.0, 3]", r)
    expect_error("theme stylebox with three margins", ["theme", "stylebox", "res://ui/main.tres", "--class", "B",
                                                       "--item", "n", "--margins", "1", "2", "3"],
                 "content_margins takes one value or left,top,right,bottom")
    # Texture stylebox auto-detection and --type flat rejection (minor #1)
    xo_json("resource", "gradient-texture", "res://ui/btn.tres",
            "--stops", '[{"offset":0,"color":"#333333"},{"offset":1,"color":"#666666"}]',
            "--width", "16", "--height", "16")
    rt = xo_json("theme", "stylebox", "res://ui/main.tres", "--class", "Button", "--item", "hover",
                 "--texture", "res://ui/btn.tres", "--texture-margins", "4")
    check("theme stylebox --texture without --type selects texture",
          ev('ResourceLoader.load("res://ui/main.tres", "", 2).get_stylebox("hover", "Button").get_class()')
          == "StyleBoxTexture", rt)
    expect_error("theme stylebox --type flat rejects --texture",
                 ["theme", "stylebox", "res://ui/main.tres", "--class", "Button", "--item", "pressed",
                  "--type", "flat", "--texture", "res://ui/btn.tres"],
                 "cannot be used with --type flat")

    r = xo_json("theme", "apply", "/UI", "res://ui/main.tres")
    check("theme apply", r == {"node_path": "/UI", "property_name": "theme", "resource_path": "res://ui/main.tres",
                               "resource_type": "Theme"}, r)
    undo()
    check("undo theme apply", value_of("/UI", "theme") == "")
    xo_json("theme", "apply", "/UI", "res://ui/main.tres")
    r = xo_json("theme", "apply", "/UI", "--clear")
    check("theme apply --clear", "resource_path" not in r and value_of("/UI", "theme") == "", r)
    expect_error("theme apply needs a path or --clear", ["theme", "apply", "/UI"], "Pass a theme path or --clear.",
                 code=64)
    expect_error("theme apply on a node without a theme", ["theme", "apply", "/", "res://ui/main.tres"],
                 "Unknown property name 'theme'")


def test_material():
    r = xo_json("material", "create", "standard", "res://mat/metal.tres", "--preset", "metal", "--set",
                "albedo_color=#ff0000")
    check("material create with a preset", r == {"path": "res://mat/metal.tres", "type": "StandardMaterial3D",
                                                 "changed_properties": ["metallic", "metallic_specular", "roughness",
                                                                        "albedo_color"]}, r)
    expect_error("material create over a file", ["material", "create", "standard", "res://mat/metal.tres"],
                 "Resource already exists: res://mat/metal.tres")
    expect_error("material create with a bad kind", ["material", "create", "wood", "res://mat/x.tres"],
                 "Unknown material kind 'wood'")
    expect_error("material create with a bad preset", ["material", "create", "orm", "res://mat/x.tres",
                                                       "--preset", "gold"], "Unknown material preset 'gold'")
    expect_error("material preset on a canvas material", ["material", "create", "canvas", "res://mat/x.tres",
                                                          "--preset", "metal"],
                 "Presets apply to standard and orm materials")
    expect_error("material --shader on a standard material", ["material", "create", "standard", "res://mat/x.tres",
                                                              "--shader", "res://s.gdshader"],
                 "--shader applies to shader materials only")
    expect_error("material with an unknown property", ["material", "create", "standard", "res://mat/x.tres",
                                                       "--set", "nope=1"], "Unknown resource property 'nope'")
    ev('var f = FileAccess.open("res://tint.gdshader", FileAccess.WRITE)\n'
       'f.store_string("shader_type spatial;\\nuniform vec4 tint : source_color = vec4(1.0);\\n'
       'void fragment() { ALBEDO = tint.rgb; }\\n")\nf.close()\nreturn true')
    r = xo_json("material", "create", "shader", "res://mat/tint.tres", "--shader", "res://tint.gdshader",
                "--uniform", "tint=Color(0, 1, 0, 1)")
    check("material create shader", r["type"] == "ShaderMaterial"
          and r["changed_properties"] == ["shader", "shader_parameter/tint"], r)

    r = xo_json("material", "info", "res://mat/metal.tres")
    props = {p["name"]: p for p in r["properties"]}
    check("material info", r["type"] == "StandardMaterial3D" and props["metallic"]["value"] == "1.0"
          and props["metallic"]["type"] == "float" and r["uniforms"] == [], r["type"])
    r = xo_json("material", "info", "res://mat/tint.tres")
    check("material info uniforms", r.get("shader_path") == "res://tint.gdshader"
          and r["uniforms"] == [{"name": "tint", "type": "Color", "value": "Color(0, 1, 0, 1)"}], r["uniforms"])
    t = xo("--output", "table", "material", "info", "res://mat/tint.tres").stdout
    check("material info table", t.startswith("name\ttype\tvalue") and "tint\tColor\tColor(0, 1, 0, 1)" in t, t[:200])
    expect_error("material info of a missing file", ["material", "info", "res://none.tres"],
                 "Could not load material: res://none.tres")

    xo_json("file", "scan", "--wait")
    r = xo_json("material", "list")
    check("material list", sorted(f["path"] for f in r) == ["res://mat/metal.tres", "res://mat/tint.tres"], r)
    r = xo_json("material", "list", "--path", "TINT")
    check("material list --path", [f["path"] for f in r] == ["res://mat/tint.tres"], r)

    xo_json("csg", "create", "box", "--name", "Block")
    r = xo_json("material", "assign", "/Block", "res://mat/metal.tres")
    check("material assign", r == {"node_path": "/Block", "property_name": "material_override",
                                   "resource_path": "res://mat/metal.tres", "resource_type": "StandardMaterial3D"}, r)
    undo()
    check("undo material assign", value_of("/Block", "material_override") == "")
    xo_json("material", "assign", "/Block", "res://mat/metal.tres")
    r = xo_json("material", "assign", "/Block", "--clear")
    check("material assign --clear", value_of("/Block", "material_override") == "" and "resource_type" not in r, r)
    xo_json("material", "create", "canvas", "res://mat/canvas.tres")
    r = xo_json("material", "assign", "/Label", "res://mat/canvas.tres", "--slot", "canvas")
    check("material assign canvas", r["property_name"] == "material", r)
    expect_error("material assign a 3D material to a canvas item",
                 ["material", "assign", "/Label", "res://mat/metal.tres", "--slot", "canvas"],
                 "Resource type 'StandardMaterial3D' is incompatible with property 'material'")
    expect_error("material assign override on a Label", ["material", "assign", "/Label", "res://mat/metal.tres"],
                 "The override slot needs a GeometryInstance3D")
    expect_error("material assign surface on a CSG", ["material", "assign", "/Block", "res://mat/metal.tres",
                                                      "--slot", "surface:0"], "Surface slots need a MeshInstance3D")
    expect_error("material assign with a bad slot", ["material", "assign", "/Block", "res://mat/metal.tres",
                                                     "--slot", "top"], "Unknown slot 'top'")
    expect_error("material assign needs a path or --clear", ["material", "assign", "/Block"],
                 "Pass a material path or --clear.", code=64)
    if has_method("resourceUpdate"):
        r = xo_json("material", "set", "res://mat/metal.tres", "roughness=0.9")
        check("material set", r["changed_properties"] == ["roughness"], r)


def test_particles():
    r = xo_json("particles", "create", "--preset", "fire")
    check("particles create", r["path"] == "/GPUParticles2D" and r["type"] == "GPUParticles2D"
          and "amount" in r["properties"] and "process_material:color" in r["properties"] and r["warnings"] == [], r)
    check("particles preset values", value_of("/GPUParticles2D", "amount") == "48")
    r = xo_json("particles", "info", "/GPUParticles2D")
    pp = {p["name"]: p["value"] for p in r["process_properties"]}
    check("particles info", r["process_material"] == "ParticleProcessMaterial" and r["draw_passes"] == []
          and pp.get("spread") == "15.0" and pp.get("gravity") == "Vector3(0, -40, 0)", r.get("process_material"))
    t = xo("--output", "table", "particles", "info", "/GPUParticles2D").stdout
    check("particles info table", "process_material:spread\tfloat\t15.0" in t, t[:300])
    undo()
    check("one undo removes the emitter", not exists("/GPUParticles2D"))
    xo_json("editor", "redo")

    r = xo_json("particles", "create", "--cpu", "--dim", "3d", "--preset", "rain", "--amount", "10", "--one-shot")
    check("particles create cpu 3d", r["path"] == "/CPUParticles3D" and "direction" in r["properties"]
          and not any(p.startswith("process_material:") for p in r["properties"]), r)
    check("cpu particles values", value_of("/CPUParticles3D", "amount") == "10"
          and value_of("/CPUParticles3D", "one_shot") == "true")
    r = xo_json("particles", "create", "--dim", "3d", "--name", "Sparks", "--lifetime", "2", "--set", "explosiveness=0.5")
    check("particles create with options", r["path"] == "/Sparks" and r["properties"] == ["explosiveness", "lifetime"],
          r)
    expect_error("particles create with a bad preset", ["particles", "create", "--preset", "snow"],
                 "Unknown particle preset 'snow'")
    expect_error("particles create with a bad dimension", ["particles", "create", "--dim", "4d"],
                 "dimension must be 2d or 3d")

    r = xo_json("particles", "configure", "/GPUParticles2D", "--node", "amount=10", "--process", "spread=30.0")
    check("particles configure", r["properties"] == ["amount", "process_material:spread"], r)
    undo()
    check("one undo reverts the configure", value_of("/GPUParticles2D", "amount") == "48"
          and ev('return EditorInterface.get_edited_scene_root().get_node("GPUParticles2D").process_material.spread') == "15.0")
    r = xo_json("particles", "configure", "/CPUParticles3D", "--process", "spread=5.0")
    check("particles configure cpu", r["properties"] == ["spread"], r)
    r = xo_json("particles", "configure", "/Label", "--process", "spread=5.0")
    check("particles configure warns", r["warnings"] == ["Label is not a particle emitter"], r)
    expect_error("particles configure with a bad process property",
                 ["particles", "configure", "/GPUParticles2D", "--process", "nope=1"],
                 "ParticleProcessMaterial has no property 'nope'")
    expect_error("particles configure with a bad value", ["particles", "configure", "/GPUParticles2D",
                                                          "--node", "amount=\"x\""],
                 "'amount' on GPUParticles2D is int, but the value parsed as String")
    xo_json("node", "create", "/Bare", "--type", "GPUParticles3D")
    expect_error("particles configure without a material", ["particles", "configure", "/Bare", "--process",
                                                             "spread=1.0"], "/Bare has no process material")

    ev('return ResourceSaver.save(SphereMesh.new(), "res://ball.tres")')
    r = xo_json("particles", "draw-pass", "/Sparks", "1", "res://ball.tres")
    check("particles draw-pass", r == {"node_path": "/Sparks", "property_name": "draw_pass_1",
                                       "resource_path": "res://ball.tres", "resource_type": "SphereMesh"}, r)
    r = xo_json("particles", "info", "/Sparks")
    check("particles info draw passes", r["draw_passes"] == ["res://ball.tres"], r["draw_passes"])
    r = xo_json("particles", "draw-pass", "/Sparks", "1")
    check("particles draw-pass clear", "resource_path" not in r and value_of("/Sparks", "draw_pass_1") == "", r)
    expect_error("particles draw-pass with a bad index", ["particles", "draw-pass", "/Sparks", "5"],
                 "Draw pass index must be 1-4")

    r = xo_json("particles", "restart", "/Sparks")
    check("particles restart", r == {"path": "/Sparks", "type": "GPUParticles3D", "properties": [], "warnings": []}, r)
    expect_error("particles restart on a Node2D", ["particles", "restart", "/"], "Node2D is not a particle emitter")
    t = xo("--output", "table", "particles", "restart", "/Sparks").stdout
    check("workflow node table", t == "path\t/Sparks\ntype\tGPUParticles3D\nproperties\t\nwarnings\t\n", t)


def test_camera():
    r = xo_json("camera", "create", "2d", "--preset", "platformer", "--current")
    check("camera create 2d", r["path"] == "/Camera2D" and "drag_left_margin" in r["properties"]
          and "enabled" in r["properties"], r)
    r = xo_json("camera", "create", "3d", "--preset", "cinematic", "--name", "Cam")
    check("camera create 3d", r["path"] == "/Cam" and r["properties"] == ["far", "fov", "near"], r)
    check("camera 3d preset value", value_of("/Cam", "fov") == "35.0")
    undo()
    check("one undo removes the camera", not exists("/Cam"))
    xo_json("editor", "redo")
    expect_error("camera create with a bad preset", ["camera", "create", "2d", "--preset", "fps"],
                 "Unknown camera preset 'fps'")
    expect_error("camera create with a bad dimension", ["camera", "create", "1d"], "dimension must be 2d or 3d")

    r = xo_json("camera", "set", "/Camera2D", "--limits", "-100,-50,100,50", "--smoothing", "3", "--drag-h", "0.1",
                "0.2")
    check("camera set 2d", r["properties"] == ["drag_horizontal_enabled", "drag_left_margin", "drag_right_margin",
                                               "limit_bottom", "limit_left", "limit_right", "limit_top",
                                               "position_smoothing_enabled", "position_smoothing_speed"], r)
    check("camera set values", value_of("/Camera2D", "limit_left") == "-100"
          and value_of("/Camera2D", "position_smoothing_speed") == "3.0")
    undo()
    check("one undo reverts camera set", value_of("/Camera2D", "limit_left") == "-10000000")
    r = xo_json("camera", "set", "/Cam", "--fov", "70", "--projection", "ortho", "--set", "size=5.0")
    check("camera set 3d", r["properties"] == ["fov", "projection", "size"] and value_of("/Cam", "projection") == "1",
          r)
    expect_error("camera set with a bad projection", ["camera", "set", "/Cam", "--projection", "fish"],
                 "Unknown projection 'fish'")
    expect_error("camera set on a Label", ["camera", "set", "/Label", "--fov", "1"], "Node at /Label is not a camera")
    expect_error("camera set with bad limits", ["camera", "set", "/Camera2D", "--limits", "1,2"],
                 "--limits takes 4 numbers", code=64)

    xo_json("node", "create", "/Player", "--type", "Node2D")
    xo_json("node", "transform2d", "/Player", "--position", "40,30")
    xo_json("node", "transform2d", "/Camera2D", "--position", "5,5")
    r = xo_json("camera", "follow", "/Camera2D", "/Player", "--smoothing", "6")
    check("camera follow", r["path"] == "/Player/Camera2D" and r["properties"] == [
        "position", "position_smoothing_enabled", "position_smoothing_speed"], r)
    check("camera follow puts the camera at the target", value_of("/Player/Camera2D", "position") == "(0.0, 0.0)")
    undo()
    check("one undo reverts camera follow", exists("/Camera2D") and value_of("/Camera2D", "position") == "(5.0, 5.0)")
    expect_error("camera follow into a missing node", ["camera", "follow", "/Camera2D", "/Nope"],
                 "Could not resolve target parent node path: /Nope")
    expect_error("camera follow of a Label", ["camera", "follow", "/Label", "/Player"],
                 "Node at /Label is not a camera")

    r = xo_json("camera", "current", "/Cam")
    check("camera current", r["properties"] == ["current"] and value_of("/Cam", "current") == "true", r)
    r = xo_json("camera", "list")
    by_path = {c["path"]: c for c in r}
    check("camera list", by_path.get("/Cam", {}).get("current") is True and by_path["/Camera2D"]["type"] == "Camera2D",
          r)
    t = xo("--output", "table", "camera", "list").stdout
    check("camera list table", t.startswith("path\ttype\tcurrent\n") and "/Cam\tCamera3D\ttrue" in t, t)
    expect_error("camera current on a Label", ["camera", "current", "/Label"], "Node at /Label is not a camera")


def test_audio(ed):
    write_wav(ed.path("sfx/beep.wav"))
    xo_json("file", "scan", "--wait")
    deadline = time.time() + 30
    while time.time() < deadline and ev('return ResourceLoader.exists("res://sfx/beep.wav")') != "true":
        time.sleep(0.3)

    r = xo_json("audio", "create", "2d", "--stream", "res://sfx/beep.wav", "--volume", "-6", "--bus", "Master",
                "--autoplay")
    check("audio create", r["node"]["path"] == "/AudioStreamPlayer2D"
          and r["node"]["properties"] == ["autoplay", "bus", "volume_db", "stream"]
          and r["stream_path"] == "res://sfx/beep.wav" and abs(r["length"] - 0.5) < 0.01, r)
    check("audio create values", value_of("/AudioStreamPlayer2D", "volume_db") == "-6.0")
    undo()
    check("one undo removes the player", not exists("/AudioStreamPlayer2D"))
    r = xo_json("audio", "create")
    check("audio create 1d", r["node"]["path"] == "/AudioStreamPlayer" and "length" not in r, r)
    t = xo("--output", "table", "audio", "create", "3d").stdout
    check("audio create table", "path\t/AudioStreamPlayer3D" in t and "stream_path\t\n" in t, t)
    expect_error("audio create with a bad dimension", ["audio", "create", "4d"], "dimension must be 1d, 2d, or 3d")
    expect_error("audio create with a missing stream", ["audio", "create", "--stream", "res://none.wav"],
                 "Could not load resource: res://none.wav")

    p = xo("audio", "set", "/AudioStreamPlayer", "volume_db=-3.0", "pitch_scale=1.5")
    lines = [json.loads(line) for line in p.stdout.splitlines()]
    check("audio set", [x["property_name"] for x in lines] == ["pitch_scale", "volume_db"], p.stdout)

    r = xo_json("audio", "list")
    check("audio list", r == [{"path": "res://sfx/beep.wav", "type": "AudioStreamWAV", "length": r[0]["length"]}]
          and abs(r[0]["length"] - 0.5) < 0.01, r)
    check("audio list --path", xo_json("audio", "list", "--path", "none") == [])

    r = xo_json("audio", "preview", "stop")
    check("audio preview stop", r == {"playing": False}, r)
    expect_error("audio preview of a missing stream", ["audio", "preview", "play", "res://none.wav"],
                 "Could not load audio stream: res://none.wav")
    expect_error("audio preview of a node without a stream", ["audio", "preview", "play", "/AudioStreamPlayer"],
                 "/AudioStreamPlayer has no audio stream")
    if HEADLESS:
        expect_error("audio preview play in a headless editor", ["audio", "preview", "play", "res://sfx/beep.wav"],
                     "not available in a headless editor")
    else:
        r = xo_json("audio", "preview", "play", "res://sfx/beep.wav")
        check("audio preview play", r["playing"] and r["stream_path"] == "res://sfx/beep.wav", r)
        xo_json("audio", "preview", "stop")


def test_csg():
    r = xo_json("csg", "create", "box", "--size", "Vector3(2, 1, 1)", "--op", "subtraction")
    check("csg create box", r == {"path": "/CSGBox3D", "type": "CSGBox3D", "properties": ["operation", "size"],
                                  "warnings": []}, r)
    check("csg create values", value_of("/CSGBox3D", "operation") == "2"
          and value_of("/CSGBox3D", "size") == "(2.0, 1.0, 1.0)")
    r = xo_json("csg", "create", "sphere", "--radius", "0.25", "--name", "Ball", "--parent", "/CSGBox3D")
    check("csg create sphere", r["path"] == "/CSGBox3D/Ball" and r["properties"] == ["radius"], r)
    r = xo_json("csg", "op", "/CSGBox3D/Ball", "intersection")
    check("csg op", r["properties"] == ["operation"] and value_of("/CSGBox3D/Ball", "operation") == "1", r)
    undo()
    check("undo csg op", value_of("/CSGBox3D/Ball", "operation") == "0")
    expect_error("csg create with a bad shape", ["csg", "create", "cone"], "Unknown CSG shape 'cone'")
    expect_error("csg op with a bad operation", ["csg", "op", "/CSGBox3D", "xor"], "Unknown CSG operation 'xor'")
    expect_error("csg op on a Label", ["csg", "op", "/Label", "union"], "Node at /Label is not a CSG shape")
    expect_error("csg create under a missing parent", ["csg", "create", "box", "--parent", "/Nope"],
                 "Could not resolve parent node path: /Nope")


def test_batch():
    steps = [["camera", "create", "2d", "--name", "BatchCam"], ["csg", "create", "box", "--name", "BatchBox"],
             ["csg", "op", "/Nope", "union"]]
    p = xo("batch", "--json", json.dumps(steps), check=False)
    check("batch rolls back workflow steps", p.returncode == 31 and not exists("/BatchCam") and not exists("/BatchBox"),
          p.stdout + p.stderr)


def main():
    with Editor() as ed:
        test_ui()
        test_theme()
        test_material()
        test_particles()
        test_camera()
        test_audio(ed)
        test_csg()
        test_batch()
    finish()


if __name__ == "__main__":
    main()
