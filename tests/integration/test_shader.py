#!/usr/bin/env python3
"""End-to-end test of `xo shader *` and `xo material visual-shader *`."""

import json

from harness import Editor, check, expect_error, finish, xo, xo_json


def test_shaders():
    # Create from template
    r = xo_json("shader", "create", "res://shaders/basic.gdshader", "--type", "spatial")
    check("shader create template",
          r["path"] == "res://shaders/basic.gdshader"
          and r["source_kind"] == "shader"
          and r["shader_type"] == "spatial"
          and r["overwritten"] is False
          and r["undoable"] is False, r)

    expect_error("shader create refuses overwrite without flag",
                 ["shader", "create", "res://shaders/basic.gdshader", "--type", "spatial"],
                 "already exists")
    expect_error("shader create rejects unknown --type",
                 ["shader", "create", "res://shaders/badtype.gdshader", "--type", "canvas-item"],
                 "Unknown shader_type")

    # Create with uniforms, render_mode, and include
    inc = xo_json("shader", "create", "res://shaders/common.gdshaderinc",
                  "--code", "float helper(float x) { return x * 0.5; }\n")
    check("shader create include",
          inc["source_kind"] == "include" and inc.get("shader_type") is None, inc)

    code = (
        "shader_type spatial;\n"
        "render_mode unshaded, cull_disabled;\n"
        "#include \"res://shaders/common.gdshaderinc\" // full res:// path\n"
        "uniform float intensity : hint_range(0.0, 2.0) = 1.0;\n"
        "uniform vec4 tint : source_color = vec4(1.0);\n"
        "void fragment() {\n"
        "\tALBEDO = tint.rgb * helper(intensity);\n"
        "}\n"
    )
    r = xo_json("shader", "create", "res://shaders/basic.gdshader", "--code", code, "--overwrite")
    check("shader create overwrite with code",
          r["overwritten"] is True and r["shader_type"] == "spatial", r)

    g = xo_json("shader", "get", "res://shaders/basic.gdshader")
    check("shader get metadata",
          g["shader_type"] == "spatial"
          and g["render_modes"] == ["unshaded", "cull_disabled"]
          and g["includes"] == ["res://shaders/common.gdshaderinc"]
          and g["line_count"] == 8, g)
    uniform_names = [u["name"] for u in g["uniforms"]]
    check("shader get uniforms", "intensity" in uniform_names and "tint" in uniform_names, g["uniforms"])

    # Patch valid
    p = xo_json("shader", "patch", "res://shaders/basic.gdshader",
                "--old", "render_mode unshaded, cull_disabled;",
                "--new", "render_mode unshaded;")
    check("shader patch valid", p["replacements"] == 1 and p["overwritten"] is True, p)

    # Patch invalid keeps old file unchanged (res:// include path is not truncated at //)
    expect_error("shader patch invalid rejects missing include",
                 ["shader", "patch", "res://shaders/basic.gdshader",
                  "--old", '#include "res://shaders/common.gdshaderinc"',
                  "--new", '#include "res://shaders/does_not_exist.gdshaderinc"'],
                 "not changed")
    g_after = xo_json("shader", "get", "res://shaders/basic.gdshader")
    check("failed shader patch leaves file intact",
          g_after["includes"] == ["res://shaders/common.gdshaderinc"], g_after)

    # Validate file & inline code
    v_ok = xo_json("shader", "validate", "res://shaders/basic.gdshader")
    check("shader validate valid file", v_ok["valid"] is True and v_ok["shader_type"] == "spatial", v_ok)

    v_bad = xo_json("shader", "validate", "--code", "void fragment() { ALBEDO = vec3(1.0); }\n")
    check("shader validate missing shader_type",
          v_bad["valid"] is False and any(d["severity"] == "error" for d in v_bad["diagnostics"]), v_bad)

    v_inc = xo_json("shader", "validate",
                    "--code", 'shader_type spatial;\n#include "common.gdshaderinc"\nvoid fragment() { ALBEDO = vec3(helper(1.0)); }\n',
                    "--base-path", "res://shaders/inline.gdshader")
    check("shader validate relative include with --base-path", v_inc["valid"] is True, v_inc)

    t = xo("--output", "table", "shader", "validate", "res://shaders/basic.gdshader").stdout
    check("shader validate table output", "valid\ttrue" in t and "shader_type\tspatial" in t, t)


def test_visual_shaders():
    nt = xo_json("material", "visual-shader", "node-types", "--filter", "ColorConstant")
    check("visual-shader node-types filter", "VisualShaderNodeColorConstant" in nt["types"], nt)

    r = xo_json("material", "visual-shader", "create", "res://shaders/vs.tres", "--mode", "spatial")
    check("visual-shader create", r["path"] == "res://shaders/vs.tres" and r["mode"] == "spatial" and r["valid"] is True, r)
    expect_error("visual-shader create refuses overwrite without flag",
                 ["material", "visual-shader", "create", "res://shaders/vs.tres"],
                 "Resource already exists")

    ops = [
        {"op": "add_node", "stage": "fragment", "type": "VisualShaderNodeColorConstant", "alias": "c",
         "position": [-200, 100], "properties": {"constant": "Color(1, 0, 0, 1)"}},
        {"op": "connect", "stage": "fragment", "from": "c", "from_port": 0, "to": "0", "to_port": 0},
        {"op": "add_varying", "name": "v_height", "varying_mode": "vertex_to_frag_light", "varying_type": "float"},
    ]

    # Dry run leaves file unchanged
    dry = xo_json("material", "visual-shader", "edit", "res://shaders/vs.tres", "--ops", json.dumps(ops), "--dry-run")
    check("visual-shader edit dry-run",
          dry["valid"] is True and dry["applied"] == 3 and "c" in dry.get("aliases", {}), dry)
    g_before = xo_json("material", "visual-shader", "get", "res://shaders/vs.tres")
    check("visual-shader dry-run did not modify file", g_before["stages"] == [] and g_before["varyings"] == [], g_before)

    # Real edit
    ed = xo_json("material", "visual-shader", "edit", "res://shaders/vs.tres", "--ops", json.dumps(ops))
    check("visual-shader edit applies ops",
          ed["valid"] is True
          and ed["applied"] == 3
          and len(ed["stages"]) == 1
          and len(ed["stages"][0]["connections"]) == 1
          and any(v["name"] == "v_height" for v in ed["varyings"]), ed)

    # Get with --stage and --code
    g = xo_json("material", "visual-shader", "get", "res://shaders/vs.tres", "--stage", "fragment", "--code")
    check("visual-shader get --code",
          "code" in g and "shader_type spatial" in g["code"] and "varying float var_v_height" in g["code"], g)

    # Invalid op rolls back (leaves live resource unchanged)
    bad_ops = [
        {"op": "add_node", "stage": "fragment", "type": "VisualShaderNodeFloatConstant", "alias": "f"},
        {"op": "remove_node", "stage": "fragment", "node": "0"},
    ]
    expect_error("visual-shader edit refuses removing output node",
                 ["material", "visual-shader", "edit", "res://shaders/vs.tres", "--ops", json.dumps(bad_ops)],
                 "output node cannot be removed")
    g_after = xo_json("material", "visual-shader", "get", "res://shaders/vs.tres", "--stage", "fragment")
    check("failed visual-shader edit leaves graph unchanged", len(g_after["stages"][0]["nodes"]) == 2, g_after)


def main():
    with Editor():
        test_shaders()
        test_visual_shaders()
    finish()


if __name__ == "__main__":
    main()
