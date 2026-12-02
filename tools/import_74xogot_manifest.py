#!/usr/bin/env python3
"""Bootstrap or sync protocol/xo-tools-manifest.json from upstream 74xogot.

Usage:
    python3 tools/import_74xogot_manifest.py [--xogot ../74xogot]

Reads:
    protocol/xo-protocol.yaml
    <xogot>/Tools/XoToolCatalogGen/Manifest/xo-tools.json
    <xogot>/Tests/RemoteControlWireFixtures/XogotRequestPolicy.json

Writes:
    protocol/xo-tools-manifest.json
"""

import argparse
import json
import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[1]
IDL_PATH = ROOT / "protocol" / "xo-protocol.yaml"
OUT_PATH = ROOT / "protocol" / "xo-tools-manifest.json"


def clean_copy(text: str) -> str:
    if not text:
        return text
    text = text.replace("Xogot editor tools are available.", "Godot editor tools are available.")
    text = text.replace("current Xogot instance", "current Godot editor instance")
    text = text.replace("Xogot instance", "Godot instance")
    text = text.replace("Xogot", "Godot")
    text = text.replace("Phase 3 adds catalog-tool step adaptation and exclusion checks.", "")
    text = re.sub(r"\s{2,}", " ", text).strip()
    return text


def parse_type(t: str):
    m = re.fullmatch(r"(list|map)<(.+)>", t)
    if m:
        return m.group(1), m.group(2)
    return "scalar", t


def valid_field_paths(structs: dict, root_struct: str, prefix: str = "", seen=None) -> set:
    if not root_struct or root_struct not in structs:
        return set()
    if seen is None:
        seen = set()
    if root_struct in seen:
        return set()
    seen = seen | {root_struct}
    out = set()
    for f in structs[root_struct]["fields"]:
        fname = f["name"]
        path = f"{prefix}.{fname}" if prefix else fname
        out.add(path)
        kind, inner = parse_type(f["type"])
        if kind == "list":
            out.add(f"{path}[]")
            k2, i2 = parse_type(inner)
            if k2 == "scalar" and i2 in structs:
                out |= valid_field_paths(structs, i2, f"{path}[]", seen)
        elif kind == "map":
            out.add(f"{path}.*")
            k2, i2 = parse_type(inner)
            if k2 == "scalar" and i2 in structs:
                out |= valid_field_paths(structs, i2, f"{path}.*", seen)
        elif inner in structs:
            out |= valid_field_paths(structs, inner, path, seen)
    return out


def top_level_fields(structs: dict, root_struct: str) -> set:
    if not root_struct or root_struct not in structs:
        return set()
    return {f["name"] for f in structs[root_struct]["fields"]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--xogot", default=str(ROOT.parent / "74xogot"))
    args = ap.parse_args()

    xogot = Path(args.xogot)
    xogot_manifest_path = xogot / "Tools/XoToolCatalogGen/Manifest/xo-tools.json"
    xogot_policy_path = xogot / "Tests/RemoteControlWireFixtures/XogotRequestPolicy.json"

    idl = yaml.safe_load(IDL_PATH.read_text(encoding="utf-8"))
    xogot_manifest = json.loads(xogot_manifest_path.read_text(encoding="utf-8"))
    xogot_policy = json.loads(xogot_policy_path.read_text(encoding="utf-8"))

    structs = idl.get("structs", {})
    methods = idl.get("methods", {})

    policy_by_case = {entry["case"]: entry for entry in xogot_policy}
    tools_by_case = {entry["requestCase"]: entry for entry in xogot_manifest.get("tools", [])}
    ns_by_name = {ns["name"]: ns for ns in xogot_manifest.get("namespaces", [])}

    exclusions = [
        {"method": "hello", "reason": "Transport handshake managed automatically by InstanceSession."},
        {"method": "subscribe", "reason": "Transport event stream subscription managed by the host client."},
        {"method": "unsubscribe", "reason": "Transport event stream unsubscription managed by the host client."},
    ]
    excluded_methods = {e["method"] for e in exclusions}

    tools = []
    used_namespaces = set()
    missing_methods = []

    for method_name in sorted(methods.keys()):
        if method_name in excluded_methods:
            continue
        mdef = methods[method_name]
        params_struct = mdef.get("params")
        result_struct = mdef.get("result")
        param_paths = valid_field_paths(structs, params_struct)
        result_paths = valid_field_paths(structs, result_struct)
        top_params = top_level_fields(structs, params_struct)

        pol = policy_by_case.get(method_name, {})
        effect = pol.get("effect")

        if method_name == "activate":
            entry = {
                "name": "xo_activate",
                "method": "activate",
                "namespace": "xo.instance",
                "effect": "state_change",
                "description": "Bring the target Godot editor window to the foreground.",
                "argument_help": {},
                "defaults": {},
                "variant_fields": [],
                "variant_types": {},
                "image_fields": [],
                "cli_aliases": ["activate"],
            }
            used_namespaces.add("xo.instance")
            tools.append(entry)
            continue

        if method_name == "editorQuit":
            entry = {
                "name": "xo_editor_quit",
                "method": "editorQuit",
                "namespace": "xo.editor",
                "effect": "protected_operation",
                "opt_in": "allow_quit",
                "description": "Quit the connected Godot editor instance (requires --allow-quit).",
                "argument_help": {
                    "save": "Save modified scenes before quitting (default false).",
                    "discard": "Discard unsaved changes without failing (default false).",
                },
                "defaults": {"save": False, "discard": False},
                "variant_fields": [],
                "variant_types": {},
                "image_fields": [],
                "cli_aliases": ["editor quit"],
            }
            used_namespaces.add("xo.editor")
            tools.append(entry)
            continue

        src = tools_by_case.get(method_name)
        if src is None:
            missing_methods.append(method_name)
            continue

        if not effect:
            sys.exit(f"Missing policy effect for {method_name}")

        ns = src["namespace"]
        used_namespaces.add(ns)

        # Filter argument_help / defaults / variant_fields / variant_types / image_fields
        # against actual xoplat IDL fields so we stay 100% consistent with xo-protocol.yaml.
        arg_help = {}
        for k, v in sorted(src.get("argumentHelp", {}).items()):
            if k in param_paths:
                arg_help[k] = clean_copy(v)

        defaults = {}
        for k, v in sorted(src.get("defaults", {}).items()):
            if k in top_params:
                defaults[k] = v

        variant_fields = sorted([p for p in src.get("variantFields", []) if p in param_paths])
        variant_types = {
            k: v for k, v in sorted(src.get("variantTypes", {}).items()) if k in param_paths
        }

        image_fields = sorted([p for p in src.get("imageFields", []) if p in result_paths])
        # Ensure known base64 image fields in xoplat IDL are captured even if renamed.
        if method_name == "editorScreenshot" and "shots[].image_data" in result_paths and "shots[].image_data" not in image_fields:
            image_fields.append("shots[].image_data")
        if method_name == "tileSetExportImage" and "image_base64" in result_paths and "image_base64" not in image_fields:
            image_fields.append("image_base64")
        image_fields = sorted(set(image_fields))

        cli_aliases = []
        cli_path = src.get("cliPath", [])
        if cli_path:
            cli_aliases.append(" ".join(cli_path))
        for a in src.get("cliAliases", []):
            if isinstance(a, list):
                cli_aliases.append(" ".join(a))
            elif isinstance(a, str) and a:
                cli_aliases.append(a)
        cli_aliases = sorted(set(cli_aliases))

        entry = {
            "name": src["name"],
            "method": method_name,
            "namespace": ns,
            "effect": effect,
            "description": clean_copy(src["description"]),
            "argument_help": arg_help,
            "defaults": defaults,
            "variant_fields": variant_fields,
            "variant_types": variant_types,
            "image_fields": image_fields,
            "cli_aliases": cli_aliases,
        }
        tools.append(entry)

    if missing_methods:
        sys.exit(f"Methods in xo-protocol.yaml not found in 74xogot manifest: {missing_methods}")

    # Client-side helper tools (handled in libxo_codemode, no direct wire method).
    client_helpers = [
        {
            "name": "xo_list_instances",
            "method": None,
            "namespace": "xo.instance",
            "effect": "read",
            "description": "List running Godot editor instances discovered in the local xo registry.",
            "argument_help": {},
            "defaults": {},
            "variant_fields": [],
            "variant_types": {},
            "image_fields": [],
            "cli_aliases": ["list", "instances"],
            "params_schema": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
            "result_schema": {
                "type": "object",
                "properties": {
                    "instances": {
                        "type": "array",
                        "items": {
                            "type": "object",
                            "properties": {
                                "name": {"type": "string"},
                                "project_path": {"type": "string"},
                                "transport": {"type": "string"},
                                "pid": {"type": "integer"},
                                "default": {"type": "boolean"},
                            },
                            "required": ["name", "project_path", "transport", "pid", "default"],
                            "additionalProperties": False,
                        },
                    },
                    "default_instance": {"type": ["string", "null"]},
                },
                "required": ["instances", "default_instance"],
                "additionalProperties": False,
            },
        },
    ]
    for h in client_helpers:
        used_namespaces.add(h["namespace"])
        tools.append(h)

    tools.sort(key=lambda t: t["name"])

    namespaces = []
    for name in sorted(used_namespaces):
        src = ns_by_name.get(name)
        if src:
            desc = clean_copy(src["description"])
            instr = clean_copy(src["instructions"])
            if name == "xo.export":
                desc = "Inspect and control Godot export presets and export options."
                instr = (
                    "Godot editor tools are available. Use searchTools to find tools, then describeTool "
                    "to inspect each selected tool before you call it. Return only the required results. "
                    "Inspect the target before you make changes. Use documented canonical argument keys."
                )
            namespaces.append({
                "name": name,
                "description": desc,
                "instructions": instr,
            })
        else:
            namespaces.append({
                "name": name,
                "description": f"Inspect and control {name} tools.",
                "instructions": "Godot editor tools are available. Use searchTools and describeTool before calling.",
            })

    out = {
        "format_version": 1,
        "namespaces": namespaces,
        "exclusions": sorted(exclusions, key=lambda e: e["method"]),
        "tools": tools,
    }
    OUT_PATH.write_text(json.dumps(out, indent=2, sort_keys=False) + "\n", encoding="utf-8")
    print(f"Wrote {OUT_PATH} ({len(tools)} tools, {len(namespaces)} namespaces, {len(exclusions)} exclusions)")


if __name__ == "__main__":
    main()
