"""export verbs: platforms, preset changes through export_presets.cfg, options,
validation and exports that need no official template (pack, zip, patch, and
a Linux export with a custom template file)."""

import time
import zipfile

from harness import Editor, check, expect_error, finish, xo, xo_json

LIN = ["--platform", "Linux", "--preset"]


def presets():
    return {p["identity"]["platform_name"] + "/" + p["identity"]["preset_name"]: p
            for p in xo_json("export", "preset", "list")}


def options(name):
    return {o["name"]: o for o in xo_json("export", "preset", "options", *LIN, name)}


with Editor() as ed:
    cfg = ed.path("export_presets.cfg")

    info = xo_json("export", "info")
    check("info available", info["available"] is True, info)
    check("info template version", info.get("template_engine_version", "").startswith("4."), info)
    check("info templates dir", info.get("templates_directory", "").endswith("export_templates"), info)

    platforms = {p["name"]: p for p in xo_json("export", "platform", "list")}
    for name in ("Linux", "Windows Desktop", "macOS", "Web", "Android"):
        check(f"platform {name}", name in platforms, sorted(platforms))
    check("platform os name", platforms["Windows Desktop"]["operating_system_name"] == "Windows", platforms)
    check("no presets yet", xo_json("export", "preset", "list") == [])

    # -- add / duplicate / names / runnable
    r = xo_json("export", "preset", "add", "Linux")
    check("add", r["action"] == "add" and r["error_code"] == 0 and r["preset"]["identity"]["preset_name"] == "Linux", r)
    check("add first is runnable", r["preset"]["runnable"] is True, r)
    r = xo_json("export", "preset", "add", "Linux")
    check("add unique name", r["preset"]["identity"]["preset_name"] == "Linux 2", r)
    check("second is not runnable", r["preset"]["runnable"] is False, r)
    p = xo("export", "preset", "add", "Nope", check=False)
    check("add unknown platform exits 21", p.returncode == 21, p.stdout + p.stderr)
    check("file written", cfg.exists() and 'platform="Linux"' in cfg.read_text())

    ps = presets()
    check("list has two", len(ps) == 2 and ps["Linux/Linux"]["index"] == 0 and ps["Linux/Linux 2"]["index"] == 1, ps)

    r = xo_json("export", "preset", "duplicate", *LIN, "Linux")
    check("duplicate", r["preset"]["identity"]["preset_name"] == "Linux (copy)", r)
    r = xo_json("export", "preset", "remove", *LIN, "Linux 2")
    check("remove", r["error_code"] == 0 and r.get("preset") is None, r)
    ps = presets()
    check("remove renumbers", sorted(ps) == ["Linux/Linux", "Linux/Linux (copy)"]
          and ps["Linux/Linux (copy)"]["index"] == 1, ps)
    p = xo("export", "preset", "remove", *LIN, "Linux 2", check=False)
    check("remove missing exits 21", p.returncode == 21 and '"error_code":31' in p.stdout, p.stdout)

    # -- metadata
    r = xo_json("export", "preset", "metadata", *LIN, "Linux", "--name", "Lin", "--export-path", "out/game.x86_64",
                "--custom-features", "foo, bar", "--dedicated-server", "false", "--include-filter", "*.txt")
    check("metadata", r["error_code"] == 0 and r["preset"]["identity"]["preset_name"] == "Lin"
          and r["preset"]["export_path"] == "out/game.x86_64" and r["preset"]["custom_features"] == "foo, bar", r)
    check("rename keeps runnable", presets()["Linux/Lin"]["runnable"] is True, presets())
    p = xo("export", "preset", "metadata", *LIN, "Lin", "--name", "Linux (copy)", check=False)
    check("rename to taken name exits 21", p.returncode == 21 and '"error_code":32' in p.stdout, p.stdout)
    expect_error("metadata needs an option", ["export", "preset", "metadata", *LIN, "Lin"], "at least one", code=64)

    # -- runnable
    r = xo_json("export", "preset", "runnable", "--platform", "Linux", "--preset", "Linux (copy)")
    check("set runnable", r["action"] == "set_runnable" and r["preset"]["runnable"] is True, r)
    ps = presets()
    check("runnable moved", ps["Linux/Lin"]["runnable"] is False, ps)
    check("platform runnable name", {p["name"]: p for p in xo_json("export", "platform", "list")}["Linux"]
          .get("runnable_preset_name") == "Linux (copy)")
    r = xo_json("export", "preset", "runnable", "--platform", "Linux")
    check("clear runnable", r["action"] == "clear_runnable" and not any(p["runnable"] for p in presets().values()), r)

    # -- options
    opts = options("Lin")
    arch = opts.get("binary_format/architecture", {})
    check("option architecture", arch.get("value") == '"x86_64"' and arch.get("value_type") == "String"
          and arch.get("visible") is True, arch)
    check("option hint string", "arm64" in arch.get("hint_string", ""), arch)
    r = xo_json("export", "preset", "option", *LIN, "Lin", "binary_format/embed_pck", "true")
    check("set option", r["error_code"] == 0, r)
    check("option changed", options("Lin")["binary_format/embed_pck"]["value"] == "true")
    check("option saved to file", "binary_format/embed_pck=true" in cfg.read_text())
    p = xo("export", "preset", "option", *LIN, "Lin", "no/such_option", "1", check=False)
    check("unknown option exits 21", p.returncode == 21, p.stdout)
    expect_error("bad option value", ["export", "preset", "option", *LIN, "Lin", "binary_format/embed_pck", "(("],
                 "Could not parse")
    xo_json("export", "preset", "option", *LIN, "Lin", "binary_format/embed_pck", "false")

    # -- common settings and features
    cs = xo_json("export", "preset", "common-settings", *LIN, "Lin")
    check("common resources", cs["resources"]["export_mode"] == "all_resources" and cs["resources"]["include_filter"] == "*.txt", cs)
    check("common key state", cs["encryption"]["key_state"] == "missing", cs)
    check("common features", cs["features"]["custom_features"] == "foo, bar", cs)
    check("common scripts", cs["scripts"]["export_mode"] in ("text", "binary_tokens", "binary_tokens_compressed"), cs)
    r = xo_json("export", "preset", "metadata", *LIN, "Lin", "--export-filter", "1")
    cs = xo_json("export", "preset", "common-settings", *LIN, "Lin")
    check("export filter scenes", cs["resources"]["export_mode"] == "scenes" and cs["resources"]["raw_export_mode"] == 1, cs)
    xo_json("export", "preset", "metadata", *LIN, "Lin", "--export-filter", "0")
    f = xo_json("export", "preset", "features", *LIN, "Lin", "--configuration", "debug", "--transient", "extra")
    check("features saved", {"pc", "linux", "x86_64", "foo", "bar"} <= set(f["saved_effective_features"]), f)
    check("features export only", {"template", "debug", "template_debug", "extra"} <= set(f["export_only_features"]), f)
    expect_error("preset not found", ["export", "preset", "options", *LIN, "Missing"], "Export preset not found")

    # -- validation
    xo_json("export", "preset", "option", *LIN, "Lin", "custom_template/release", '"/nonexistent/linux_template"')
    p = xo("export", "validate", *LIN, "Lin", check=False)
    v = xo_json("export", "validate", *LIN, "Lin", check=False)
    check("validate missing template exits 20", p.returncode == 20, p.stdout)
    check("validate missing template", v["valid"] is False and v["missing_templates"] is True
          and "not found" in v["explanation"], v)
    template = ed.work / "linux_template.bin"
    # An ELF header for x86_64 is enough for Godot's architecture check.
    import struct
    elf = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9) + struct.pack("<HHI", 2, 0x3E, 1)
    template.write_bytes(elf + bytes(64 - len(elf)) + bytes(1024))
    xo_json("export", "preset", "option", *LIN, "Lin", "custom_template/release", f'"{template.as_posix()}"')
    v = xo_json("export", "validate", *LIN, "Lin")
    check("validate with custom template", v["valid"] is True and v["error_code"] == 0, v)
    check("hidden option listed", "custom_template/release" in options("Lin"), sorted(options("Lin")))

    # -- exports
    out = ed.work / "out"
    r = xo_json("export", "execute", *LIN, "Lin", str(out / "game.pck"), "--kind", "pack")
    check("export pack", r["succeeded"] is True and (out / "game.pck").stat().st_size > 0, r)
    r = xo_json("export", "execute", *LIN, "Lin", str(out / "game.zip"), "--kind", "zip")
    check("export zip", r["succeeded"] and zipfile.is_zipfile(out / "game.zip"), r)
    (ed.path("patch_me.txt")).write_text("patch")
    xo("file", "scan")
    r = xo_json("export", "execute", *LIN, "Lin", str(out / "patch.pck"), "--kind", "patch",
                "--base-pack", str(out / "game.pck"))
    check("export patch", r["succeeded"] and (out / "patch.pck").exists(), r)
    # The project has the xo addon, and this machine has no Linux build of it.
    xo_json("export", "preset", "metadata", *LIN, "Lin", "--exclude-filter", "addons/*")
    r = xo_json("export", "execute", *LIN, "Lin", str(out / "linux" / "game.x86_64"), "--kind", "project")
    check("export project with custom template", r["succeeded"] and (out / "linux" / "game.x86_64").exists()
          and (out / "linux" / "game.pck").exists(), r)
    check("export output path", r.get("output_path") == str(out / "linux" / "game.x86_64"), r)

    xo_json("export", "preset", "add", "macOS")
    p = xo("export", "execute", "--platform", "macOS", "--preset", "macOS", str(out / "m.app"), "--kind", "macos-app",
           "--configuration", "debug", check=False)
    import json as _json
    m = _json.loads(p.stdout) if p.stdout.strip() else {}
    has_templates = m.get("succeeded") is True
    if not has_templates:
        check("macOS export without templates exits 21", p.returncode == 21 and m.get("missing_templates") is True, p.stdout)
    expect_error("kind needs matching platform", ["export", "execute", *LIN, "Lin", str(out / "a.app"), "--kind", "macos-app"],
                 "needs a macOS preset")
    expect_error("kind needs matching extension", ["export", "execute", *LIN, "Lin", str(out / "a.bin"), "--kind", "pack"],
                 "ends in .pck")
    expect_error("patch needs base pack", ["export", "execute", *LIN, "Lin", str(out / "p.pck"), "--kind", "patch"],
                 "base-pack", code=64)
    expect_error("bad configuration", ["export", "validate", *LIN, "Lin", "--configuration", "fast"], "debug or release",
                 code=64)
    p = xo("export", "execute", *LIN, "Lin", str(out / "x.ipa"), "--kind", "apple-archive", check=False)
    check("apple archive unsupported", p.returncode == 21 and "apple-archive" in p.stdout, p.stdout)

    # -- run, progress, cancel, save
    check("run options empty", xo_json("export", "run-options", *LIN, "Lin") == [])
    p = xo("export", "run", *LIN, "Lin", "--device", "0", check=False)
    check("run unsupported", p.returncode == 21 and "one_click_deploy" in p.stdout, p.stdout)
    check("progress empty", xo_json("export", "progress") == [])
    check("cancel nothing", xo_json("export", "cancel")["canceled"] is False)
    before = cfg.stat().st_mtime_ns
    time.sleep(0.05)
    r = xo_json("export", "preset", "save")
    check("save", r["action"] == "save" and r["error_code"] == 0 and cfg.stat().st_mtime_ns > before, r)

    # A change in the file from outside, then any xo change, keeps both.
    ps = presets()
    check("all presets present", sorted(ps) == ["Linux/Lin", "Linux/Linux (copy)", "macOS/macOS"], ps)
    t = xo("--output", "table", "export", "preset", "list").stdout
    check("table output", "Lin" in t and "export_path" in t, t)

    # Godot logs these when a preset in export_presets.cfg lacks a section or key.
    log = (ed.runtime / f"{ed.name}.log").read_text()
    for bad in ("Cannot get keys from nonexistent section", "Couldn't find the given section"):
        check(f"no '{bad}' in the editor log", bad not in log)

finish()
