#!/usr/bin/env python3
"""Bootstrap protocol/xo-protocol.yaml from the Swift Xogot API types.

This is a one-off tool. It reads the Codable structs and the String enums in
74xogot/Xogot/XpcApi/*.swift, the XogotRequest / XogotReply enums, and the
request switch in Xogot/Mac/XogotRemoteControl*.swift (to learn which reply
each request gets). It writes the IDL. After the bootstrap the YAML is the
source of truth and is edited by hand; run this tool again only to see what
changed on the Swift side:

    python3 tools/extract_swift_api.py --swift ../74xogot > /tmp/new.yaml
    diff protocol/xo-protocol.yaml /tmp/new.yaml

The xo-specific parts (hello, subscribe, the instance info shape, phases) are
in XO_METHODS, XO_STRUCTS and phase_of() below, so a new bootstrap gives the
same file.
"""

import argparse
import re
import sys
from pathlib import Path

import yaml

# ---------------------------------------------------------------------------
# Swift parsing


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def top_level_blocks(text, keyword):
    """Yields (name, header, body) for each top-level `struct` or `enum`."""
    pattern = re.compile(r"^(?:public |internal |fileprivate |private )?(?:indirect )?" + keyword
                         + r"\s+(\w+)\s*(?::\s*([^{]*))?\{", re.M)
    for m in pattern.finditer(text):
        depth = 1
        i = m.end()
        while depth and i < len(text):
            c = text[i]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
            i += 1
        yield m.group(1), (m.group(2) or "").strip(), text[m.end():i - 1]


def depth0_lines(body):
    """The lines of a block body at nesting depth 0 (members, not their bodies)."""
    out = []
    depth = 0
    line = ""
    for c in body:
        if c == "{":
            if depth == 0:
                line += "{"
            depth += 1
        elif c == "}":
            depth -= 1
        elif c == "\n":
            if depth == 0:
                out.append(line.strip())
                line = ""
        elif depth == 0:
            line += c
    if line.strip():
        out.append(line.strip())
    return [l for l in out if l]


def nested_blocks(body, keyword):
    return list(top_level_blocks(re.sub(r"^[ \t]+", "", body, flags=re.M), keyword))


PROPERTY = re.compile(r"^(?:@\w+\s+)*(?:public |internal |private\(set\) |fileprivate )?(let|var)\s+(\w+)\s*:\s*([^={]+?)\s*(?:=\s*(.+))?$")


def parse_struct(name, body):
    fields = []
    for line in depth0_lines(body):
        if line.startswith(("static ", "private ", "fileprivate ", "lazy ")) or line.endswith("{"):
            continue
        m = PROPERTY.match(line)
        if m:
            fields.append({"swift": m.group(2), "swift_type": m.group(3).strip(), "default": m.group(4)})
    keys = {}
    for ename, _header, ebody in nested_blocks(body, "enum"):
        if ename != "CodingKeys":
            continue
        for line in depth0_lines(ebody):
            if not line.startswith("case "):
                continue
            for part in line[5:].split(","):
                part = part.strip()
                if "=" in part:
                    k, v = part.split("=", 1)
                    keys[k.strip()] = v.strip().strip('"')
                else:
                    keys[part] = part
    has_keys = any(n == "CodingKeys" for n, _, _ in nested_blocks(body, "enum"))
    custom = "init(from decoder" in body
    for f in fields:
        f["key"] = keys.get(f["swift"], f["swift"]) if has_keys else f["swift"]
        f["coded"] = (not has_keys) or f["swift"] in keys
    return {"fields": [f for f in fields if f["coded"]], "custom_codec": custom}


def parse_string_enum(body):
    values = []
    for line in depth0_lines(body):
        if not line.startswith("case "):
            continue
        for part in line[5:].split(","):
            part = part.strip()
            if "(" in part:
                return None  # associated values: not a String enum
            if "=" in part:
                k, v = part.split("=", 1)
                values.append(v.strip().strip('"'))
            else:
                values.append(part)
    return values


CASE = re.compile(r"^case\s+(\w+)(?:\((.*)\))?$")


def parse_cases(body):
    out = []
    for line in depth0_lines(body):
        m = CASE.match(line)
        if m:
            out.append((m.group(1), (m.group(2) or "").strip() or None))
    return out


# ---------------------------------------------------------------------------
# Types


def strip_prefix(name):
    return name[len("Xogot"):] if name.startswith("Xogot") and len(name) > 5 else name


SCALARS = {
    "String": "string", "Substring": "string",
    "Int": "int", "Int32": "int", "Int64": "int", "UInt": "int", "UInt32": "int", "UInt64": "int", "UInt8": "int",
    "Double": "double", "Float": "double", "CGFloat": "double", "TimeInterval": "double",
    "Bool": "bool", "Data": "bytes", "Date": "double",
    "XogotRequest": "json", "XogotReply": "json",
}


def idl_type(swift, known):
    """Converts a Swift type to an IDL type and an optional flag."""
    t = swift.strip()
    optional = False
    if t.endswith("?"):
        optional, t = True, t[:-1].strip()
    if t.startswith("Optional<") and t.endswith(">"):
        optional, t = True, t[9:-1].strip()
    return convert(t, known), optional


def convert(t, known):
    t = t.strip()
    if t.startswith("[") and t.endswith("]"):
        inner = t[1:-1]
        depth = 0
        for i, c in enumerate(inner):
            if c in "[<(":
                depth += 1
            elif c in "]>)":
                depth -= 1
            elif c == ":" and depth == 0:
                return "map<" + convert(inner[i + 1:], known) + ">"
        return "list<" + convert(inner, known) + ">"
    if t.endswith("?"):
        return convert(t[:-1], known)  # optional elements are rare; keep the element type
    if t in SCALARS:
        return SCALARS[t]
    if t in known:
        return strip_prefix(t)
    return "json"


# ---------------------------------------------------------------------------
# Phases and xo additions

NOT_PORTED = ("modeler", "aiSession", "documentOpen", "exportAndroid")


def phase_of(method):
    if method.startswith(NOT_PORTED):
        return None
    if method in ("ping", "activate", "info", "editorState", "editorQuit", "eval"):
        return 0
    if method.startswith(("editor", "scene", "node", "file", "script", "path")) or method in (
            "batch", "debugConsole", "debugConsoleClear"):
        return 1
    if method.startswith(("project", "debug", "game", "test")) and not method.startswith(
            ("projectSetting", "projectAutoload", "projectShaderGlobal", "projectTypes")):
        return 2
    if method.startswith("export"):
        return 4
    return 3


XO_STRUCTS = {
    "HelloRequest": {
        "doc": "First message on every connection.",
        "fields": [
            {"name": "token", "type": "string", "required": True},
            {"name": "client", "type": "string", "optional": True},
            {"name": "protocol_version", "type": "int", "optional": True},
        ],
    },
    "InstanceInfo": {
        "doc": "Reply to hello, ping, info and activate. It replaces XogotInstanceInfo; the Swift keys are kept "
               "where one exists.",
        "fields": [
            {"name": "name", "type": "string"},
            {"name": "processIdentifier", "type": "int"},
            {"name": "launchKind", "type": "string"},
            {"name": "launchTarget", "type": "string", "optional": True},
            {"name": "projectPath", "type": "string", "optional": True},
            {"name": "application_path", "type": "string", "optional": True},
            {"name": "godot_version", "type": "string", "optional": True},
            {"name": "extension_version", "type": "string", "optional": True},
            {"name": "protocol_version", "type": "int", "optional": True},
            {"name": "headless", "type": "bool"},
            {"name": "endpoint", "type": "string", "optional": True},
            {"name": "started_at", "type": "string", "optional": True},
            {"name": "capabilities", "type": "list<string>", "optional": True},
            {"name": "topics", "type": "list<string>", "optional": True,
             "doc": "The notification topics that `subscribe` accepts."},
        ],
    },
    "SubscribeRequest": {
        "doc": "Starts or stops server notifications for a topic.",
        "fields": [{"name": "topic", "type": "string", "required": True}],
    },
    "SubscribeResult": {
        "fields": [{"name": "topic", "type": "string"}, {"name": "subscribed", "type": "bool"}],
    },
}

XO_METHODS = {
    "hello": {"params": "HelloRequest", "result": "InstanceInfo", "phase": 0, "origin": "xo"},
    "subscribe": {"params": "SubscribeRequest", "result": "SubscribeResult", "phase": 0, "origin": "xo"},
    "unsubscribe": {"params": "SubscribeRequest", "result": "SubscribeResult", "phase": 0, "origin": "xo"},
}

# Changes to Swift structs: renamed fields ("rename": {old: new}) and xo-only
# fields ("add": [...]).
STRUCT_PATCHES = {
    "EditorState": {"rename": {"xogot_version": "extension_version"}},
    "BatchStep": {"docs": {"request": "The step as {\"method\": name, \"params\": {...}}."}},
    "BatchStepResult": {"docs": {"reply": "The step result as {\"kind\": Swift reply case name, \"result\": {...}}.",
                                 "request_summary": "method(key=value, ...) made from the params."}},
    "EvalResult": {"add": [{"name": "output_capture", "type": "string", "optional": True,
                            "doc": "\"unavailable\" when the engine cannot capture print output (Godot 4.4)."}]},
}

# Server-to-client notifications (JSON-RPC messages without an id). The
# method of the notification is the topic name.
XO_NOTIFICATIONS = {
    "output": {"params": "DebugConsoleResult", "phase": 1,
               "doc": "New Output log entries, once per frame that has new entries. `cursor` is the newest "
                      "entry, the same cursor as `debugConsole`. Needs Godot 4.5+ (the Logger API)."},
}

# Swift results replaced by xo types.
RESULT_OVERRIDES = {"ping": "InstanceInfo", "activate": "InstanceInfo", "info": "InstanceInfo"}

ERRORS = [
    {"name": "ParseError", "code": -32700, "doc": "The frame is not valid JSON."},
    {"name": "InvalidRequest", "code": -32600, "doc": "The message is not a JSON-RPC request."},
    {"name": "MethodNotFound", "code": -32601, "doc": "Unknown method."},
    {"name": "InvalidParams", "code": -32602, "doc": "Missing or invalid parameters."},
    {"name": "Internal", "code": -32603, "doc": "Internal error."},
    {"name": "Generic", "code": 1000, "doc": "Swift XogotReply.error(String)."},
    {"name": "NotReady", "code": 1001, "doc": "The editor is not ready; retry."},
    {"name": "UnsupportedHeadless", "code": 1002, "doc": "Not available in a headless editor."},
    {"name": "NoGameSession", "code": 1003, "doc": "No game is running."},
    {"name": "AuthFailed", "code": 1004, "doc": "The token is wrong."},
    {"name": "Timeout", "code": 1005, "doc": "The operation did not finish in time."},
    {"name": "MissingDependency", "code": 1006, "doc": "Swift XogotReply.missingDependencies."},
]


# ---------------------------------------------------------------------------


def request_reply_map(swift_root, request_cases, reply_names):
    """Maps each request case to the reply case its handler returns."""
    names = {c for c, _ in request_cases}
    mac = swift_root / "Xogot" / "Mac"
    # The main switch is in XogotRemoteControl.swift; the extensions come after it.
    files = [mac / "XogotRemoteControl.swift"] + sorted(mac.glob("XogotRemoteControl+*.swift"))
    result = {}
    case_re = re.compile(r"^\s*case (?:let )?\.(\w+)(?:\(|:)", re.M)
    for path in files:
        text = strip_comments(path.read_text())
        matches = [m for m in case_re.finditer(text) if m.group(1) in names]
        for i, m in enumerate(matches):
            name = m.group(1)
            if name in result:
                continue
            end = matches[i + 1].start() if i + 1 < len(matches) else min(len(text), m.end() + 4000)
            chunk = text[m.end():end]
            for r in re.finditer(r"(?:return |XogotReply)\.(\w+)\(", chunk):
                if r.group(1) in reply_names and r.group(1) not in ("error", "missingDependencies"):
                    result[name] = r.group(1)
                    break
    return result


def batch_capabilities(api):
    """Reads `var batchCapability` in XogotBatchApi.swift: method -> undo / none / read_only.

    Two cases depend on the params (nodeCreate with a scene is "none", nodeMove
    without a new parent is "none"); the IDL records the usual value and the
    server adjusts it.
    """
    text = strip_comments((api / "XogotBatchApi.swift").read_text())
    body = text[text.index("var batchCapability"):]
    out = {}
    for m in re.finditer(r"case ((?:\s*(?:let )?\.\w+(?:\(\w+\))?\s*,?)+):\s*return ([^\n]+)", body):
        names = re.findall(r"\.(\w+)", m.group(1))
        ret = m.group(2).strip()
        if "?" in ret:
            cap = "undo"  # conditional: see the docstring
        elif ret.endswith("readOnly"):
            cap = "read_only"
        elif ret.endswith(".none"):
            cap = "none"
        elif ret.endswith("undo"):
            cap = "undo"
        else:
            cap = "undo"  # conditional: see the docstring
        for n in names:
            out.setdefault(n, cap)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--swift", default=str(Path(__file__).resolve().parents[2] / "74xogot"))
    ap.add_argument("--out", default="-")
    args = ap.parse_args()
    root = Path(args.swift)
    api = root / "Xogot" / "XpcApi"

    structs, enums, request_cases, reply_cases = {}, {}, [], []
    sources = {}
    for path in sorted(api.glob("Xogot*.swift")):
        text = strip_comments(path.read_text())
        for name, _header, body in top_level_blocks(text, "struct"):
            structs[name] = parse_struct(name, body)
            sources[name] = path.name
        for name, header, body in top_level_blocks(text, "enum"):
            if name == "XogotRequest":
                request_cases = parse_cases(body)
            elif name == "XogotReply":
                reply_cases = parse_cases(body)
            elif "String" in header:
                values = parse_string_enum(body)
                if values is not None:
                    enums[name] = values
                    sources[name] = path.name

    known = set(structs) | set(enums)
    reply_types = dict(reply_cases)
    reply_of = request_reply_map(root, request_cases, set(reply_types))
    batch = batch_capabilities(api)

    # Methods
    methods = {}
    for name, param in request_cases:
        phase = phase_of(name)
        if phase is None:
            continue
        m = {}
        if param:
            ptype, popt = idl_type(param, known)
            m["params"] = ptype
            if popt:
                m["params_optional"] = True
        reply = reply_of.get(name)
        if name in RESULT_OVERRIDES:
            m["result"] = RESULT_OVERRIDES[name]
        elif reply and reply_types.get(reply):
            m["result"] = convert(reply_types[reply], known)
        elif reply:
            m["result"] = "json"
        if reply:
            m["swift_reply"] = reply
        m["phase"] = phase
        if name in batch:
            m["batch"] = batch[name]
        methods[name] = m
    methods.update(XO_METHODS)

    # Keep the types that the ported methods reach.
    idl_structs = {}
    for name, s in structs.items():
        fields = []
        for f in s["fields"]:
            t, opt = idl_type(f["swift_type"], known)
            field = {"name": f["key"], "type": t}
            if f["swift"] != f["key"] and not f["key"].replace("_", "").lower() == f["swift"].lower():
                field["swift"] = f["swift"]
            if opt:
                field["optional"] = True
            elif f["default"] is None and t in ("string",) and name.endswith("Request"):
                field["required"] = True
            if f["default"] is not None and not opt:
                field["default"] = f["default"]
            fields.append(field)
        entry = {"source": sources[name], "fields": fields}
        if s["custom_codec"]:
            entry["custom_codec"] = True
        idl_structs[strip_prefix(name)] = entry
    for sname, patch in STRUCT_PATCHES.items():
        for f in idl_structs[sname]["fields"]:
            f["name"] = patch.get("rename", {}).get(f["name"], f["name"])
            if f["name"] in patch.get("docs", {}):
                f["doc"] = patch["docs"][f["name"]]
        idl_structs[sname]["fields"] += patch.get("add", [])
    idl_structs.update(XO_STRUCTS)
    idl_enums = {strip_prefix(n): {"source": sources[n], "values": v} for n, v in enums.items()}

    def refs(t):
        return re.findall(r"[A-Z]\w*", t)

    reach, stack = set(), []
    for m in list(methods.values()) + list(XO_NOTIFICATIONS.values()):
        for k in ("params", "result"):
            if k in m:
                stack += refs(m[k])
    while stack:
        n = stack.pop()
        if n in reach:
            continue
        reach.add(n)
        if n in idl_structs:
            for f in idl_structs[n]["fields"]:
                stack += refs(f["type"])
    idl_structs = {n: s for n, s in idl_structs.items() if n in reach}
    idl_enums = {n: e for n, e in idl_enums.items() if n in reach}

    doc = {
        "version": 1,
        "errors": ERRORS,
        "enums": dict(sorted(idl_enums.items())),
        "structs": dict(sorted(idl_structs.items())),
        "methods": methods,
        "notifications": XO_NOTIFICATIONS,
    }
    header = ("# xo wire protocol IDL (the source of truth).\n"
              "# Bootstrapped from 74xogot/Xogot/XpcApi by tools/extract_swift_api.py; edited by hand since.\n"
              "# tools/gen_protocol.py turns it into libxo/generated/ and docs/protocol-reference.md.\n"
              "#\n"
              "# Types: string, int, double, bool, bytes (base64), json (any value), list<T>, map<T>,\n"
              "# or a struct / enum name. `optional` fields are left out when unset. `required`\n"
              "# request fields are checked when the request is decoded. `phase` is the delivery\n"
              "# phase in docs/engineering-plan.md. `batch` is the batch capability: undo (the\n"
              "# effect is in the editor undo history), none (it cannot be rolled back) or\n"
              "# read_only. A method without `batch` cannot run inside a batch.\n")
    text = header + yaml.safe_dump(doc, sort_keys=False, width=120, default_flow_style=None)
    unmapped = [n for n, m in methods.items() if "result" not in m]
    if unmapped:
        print("no reply found for: " + ", ".join(unmapped), file=sys.stderr)
    if args.out == "-":
        sys.stdout.write(text)
    else:
        Path(args.out).write_text(text)


if __name__ == "__main__":
    main()
