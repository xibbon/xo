#!/usr/bin/env python3
"""End-to-end test of `xo skill` (the agent skill installer). No editor is needed.

    python3 tests/integration/test_skill.py
"""

import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from harness import XO, check, finish, xo, xo_json


def host_cli_relpath() -> Path:
    if sys.platform == "darwin":
        return Path("macos-universal") / "xo"
    arch = platform.machine().lower()
    norm = "arm64" if arch in ("arm64", "aarch64") else "x86_64"
    if os.name == "nt":
        return Path(f"windows-{norm}") / "xo.exe"
    return Path(f"linux-{norm}") / "xo"


def main():
    tmp = Path(tempfile.mkdtemp(prefix="xo-skill-")).resolve()
    try:
        home = tmp / "home"
        project = tmp / "game"
        home.mkdir()
        project.mkdir()
        (project / "project.godot").write_text("")
        appdata = tmp / "appdata"
        localappdata = tmp / "localappdata"
        appdata.mkdir()
        localappdata.mkdir()
        env = dict(os.environ, HOME=str(home), USERPROFILE=str(home),
                   APPDATA=str(appdata), LOCALAPPDATA=str(localappdata),
                   XO_CONFIG_DIR=str(tmp / "xo-config"), XO_RUNTIME_DIR=str(tmp / "xo-runtime"))
        for var in ("XDG_CONFIG_HOME", "CLAUDE_CONFIG_DIR", "CODEX_HOME", "OPENCODE_CONFIG",
                    "OPENCODE_CONFIG_DIR", "HERMES_HOME", "COPILOT_HOME", "PI_CODING_AGENT_DIR", "DSH_HOME"):
            env.pop(var, None)
        run = lambda *a, **kw: xo_json(*a, "--path", str(project), env=env, **kw)  # noqa: E731

        rows = run("skill", "list")
        check("list has 11 agents x 2 scopes", len(rows) == 22, rows)
        check("nothing is installed", all(r["status"] in ("not_installed", "unavailable") for r in rows), rows)
        cursor = [r for r in rows if r["agent"] == "cursor" and r["scope"] == "global"]
        check("cursor has no global folder", cursor and cursor[0]["status"] == "unavailable", cursor)

        # DSH MCP configuration is machine-wide. A project install (including
        # --agent all) must only add the project skill and leave ~/.dsh alone.
        dsh_patch = home / ".dsh" / "cordis.patch.yml"
        r = run("skill", "install", "--agent", "all")
        check("project --agent all adds no machine-wide DSH patch", not dsh_patch.exists(), r)
        check("project --agent all adds the DSH skill",
              (project / ".dsh" / "skills" / "godot-xo" / "SKILL.md").is_file(), r)
        rows = run("skill", "list", "--scope", "project")
        dsh_row = [x for x in rows if x["agent"] == "dsh"][0]
        check("project dsh row explains the machine-wide MCP scope",
              "machine-wide" in dsh_row["detail"] and dsh_row["mcp_status"] == "scope_unavailable", dsh_row)
        proc = xo("doctor", "--path", str(project), env=env, check=False)
        doc = json.loads(proc.stdout)
        dsh_warn = [c for c in doc if c["check"] == "mcp:dsh:global"]
        check("doctor asks for a global DSH MCP registration",
              dsh_warn and "--scope global" in dsh_warn[0]["detail"], doc)
        p = xo("skill", "mcp-setup", "--agent", "dsh", "--path", str(project), env=env, check=False)
        check("dsh mcp-setup at project scope requires --scope global",
              p.returncode == 64 and "--scope global" in p.stderr, p.stderr)
        r = run("skill", "remove", "--agent", "all")
        check("remove all in the project", all(x["status"] == "not_installed" for x in r), r)

        r = run("skill", "install", "--agent", "claude")
        skill = project / ".claude" / "skills" / "godot-xo"
        check("install claude in the project", r[0]["status"] == "current" and (skill / "SKILL.md").is_file(), r)
        text = (skill / "SKILL.md").read_text()
        check("frontmatter name", "name: godot-xo" in text, text[:200])
        check("no template text is left", "{{" not in text and "<!--xo-" not in text)
        exe = str(XO.resolve()).replace("\\", "/")
        refs = "".join(p.read_text() for p in skill.rglob("*.md"))
        check("the skill names this xo", exe in refs)

        (skill / "SKILL.md").write_text(text + "\nmy notes\n")
        rows = run("skill", "list", "--scope", "project")
        claude = [r for r in rows if r["agent"] == "claude"][0]
        check("a local change shows as modified", claude["status"] == "modified", claude)
        p = xo("skill", "install", "--agent", "claude", "--path", str(project), env=env, check=False)
        check("install refuses a modified skill", p.returncode != 0 and "--force" in p.stderr, p.stderr)
        r = run("skill", "install", "--agent", "claude", "--force")
        check("--force replaces it", r[0]["status"] == "current", r)

        r = run("skill", "install", "--agent", "all", "--scope", "global")
        check("all agents globally, except cursor", len(r) == 10 and all(x["status"] == "current" for x in r), r)
        check("opencode global folder", (home / ".config/opencode/skills/godot-xo/SKILL.md").is_file())
        check("dsh MCP row is in the home patch", dsh_patch.is_file() and "mcp-godot-xo" in dsh_patch.read_text(),
              dsh_patch)

        r = run("skill", "remove", "--agent", "all", "--scope", "global")
        check("remove all globally", len(r) == 10 and all(x["status"] == "not_installed" for x in r), r)
        check("dsh MCP row is removed",
              not dsh_patch.exists() or "mcp-godot-xo" not in dsh_patch.read_text(), dsh_patch)

        r = run("skill", "install", "--agent", "dsh", "--scope", "global")
        check("install dsh globally", r[0]["status"] == "current"
              and (home / ".dsh/skills/godot-xo/SKILL.md").is_file(), r)
        patch_text = dsh_patch.read_text()
        check("dsh patch holds an insert row", "- insert:" in patch_text and "serverName: godot-xo" in patch_text,
              patch_text)
        g = run("skill", "mcp-setup", "--agent", "dsh", "--scope", "global")
        check("dsh setup guidance is YAML with a restart note",
              g["snippet_format"] == "yaml" and "- insert:" in g["snippet"] and g["restart_note"], g)

        # A project-scope skill install/remove must leave the global row alone.
        r = run("skill", "install", "--agent", "dsh")
        check("project dsh install keeps the global MCP row",
              dsh_patch.is_file() and "mcp-godot-xo" in dsh_patch.read_text(), r)
        r = run("skill", "remove", "--agent", "dsh")
        check("project dsh remove keeps the global MCP row",
              dsh_patch.is_file() and "mcp-godot-xo" in dsh_patch.read_text(), r)
        p = xo("skill", "mcp-remove", "--agent", "dsh", "--path", str(project), env=env, check=False)
        check("project dsh mcp-remove leaves the global MCP row",
              p.returncode == 0 and dsh_patch.is_file() and "mcp-godot-xo" in dsh_patch.read_text(),
              (p.stdout, p.stderr))

        r = run("skill", "remove", "--agent", "dsh", "--scope", "global")
        check("remove dsh globally", r[0]["status"] == "not_installed"
              and (not dsh_patch.exists() or "mcp-godot-xo" not in dsh_patch.read_text()), r)

        r = run("skill", "remove", "--agent", "claude")
        check("remove claude", r[0]["status"] == "not_installed" and not skill.exists(), r)

        p = xo("skill", "install", "--agent", "nope", "--path", str(project), env=env, check=False)
        check("unknown agent", p.returncode == 64 and "unknown agent" in p.stderr, p.stderr)

        # The frontmatter obeys the Agent Skills rules that Codex checks.
        run("skill", "install", "--agent", "claude")
        text = (skill / "SKILL.md").read_text()
        front = text.split("---\n")[1]
        keys = [line.split(":")[0] for line in front.splitlines() if line and not line.startswith(" ")]
        allowed = {"name", "description", "license", "allowed-tools", "metadata"}
        check("only allowed frontmatter keys", set(keys) <= allowed and "metadata" in keys, keys)
        description = [line for line in front.splitlines() if line.startswith("description:")][0]
        check("the description has 1024 characters or less", len(description) - len("description: ") <= 1024,
              len(description))
        check("the xo version is in the metadata", '  xo-version: "' in front, front[-80:])

        def state(agent="claude", scope="project"):
            rows = run("skill", "list", "--scope", scope)
            return [r for r in rows if r["agent"] == agent][0]["status"]

        def fails(name, *args, fragment="--force", code=1, cwd=None):
            p = xo(*args, env=env, check=False, cwd=cwd)
            check(name, p.returncode == code and fragment in p.stderr, f"rc={p.returncode} {p.stdout} {p.stderr}")

        at = ("--path", str(project))
        manifest = skill / ".xo-install.json"
        installed = json.loads(manifest.read_text())

        # An old skill that the user did not change: install updates it.
        manifest.write_text(json.dumps(dict(installed, version="0.0.1")))
        check("the skill of an older xo is outdated", state() == "outdated", state())
        # An old skill with a user change: the change comes first.
        (skill / "references" / "mine.md").write_text("my notes\n")
        check("an old skill with a change is modified", state() == "modified", state())
        fails("install does not delete the change of an old skill", "skill", "install", "--agent", "claude", *at)
        fails("remove refuses a modified skill", "skill", "remove", "--agent", "claude", *at)
        fails("remove --agent all refuses a modified skill", "skill", "remove", "--agent", "all", *at)
        check("the change is still there", (skill / "references" / "mine.md").is_file())
        (skill / "references" / "mine.md").unlink()
        r = run("skill", "install", "--agent", "claude")
        check("install updates an old skill with no change", r[0]["status"] == "current", r)

        # The skill of a newer xo.
        manifest.write_text(json.dumps(dict(installed, version="99.0.0")))
        check("the skill of a newer xo is newer", state() == "newer", state())
        fails("install does not replace the skill of a newer xo", "skill", "install", "--agent", "claude", *at)
        r = run("skill", "remove", "--agent", "claude")
        check("remove deletes a skill with no change", r[0]["status"] == "not_installed", r)

        # A folder of the user with the name of the skill, and no SKILL.md.
        skill.mkdir(parents=True)
        (skill / "notes.txt").write_text("mine")
        check("a folder of the user is modified", state() == "modified", state())
        fails("install does not replace a folder of the user", "skill", "install", "--agent", "claude", *at)
        check("the notes are still there", (skill / "notes.txt").read_text() == "mine")
        r = run("skill", "remove", "--agent", "claude", "--force")
        check("remove --force deletes it", r[0]["status"] == "not_installed" and not skill.exists(), r)

        # `all` leaves out only the agents that have no folder for the scope.
        fails("all agents in the project scope, with no project", "skill", "install", "--agent", "all", "--scope",
              "project", fragment="no Godot project", code=64, cwd=str(tmp))
        fails("a named agent is not skipped by all", "skill", "install", "--agent", "cursor", "--agent", "all",
              "--scope", "global", fragment="cursor", code=64, cwd=str(tmp))
        check("the refused install changed nothing", not (home / ".claude" / "skills" / "godot-xo").exists())
        r = run("skill", "install", "--agent", "claude", "--agent", "all", "--agent", "claude")
        check("an agent comes one time", len(r) == 11, [x["agent"] for x in r])
        run("skill", "remove", "--agent", "all")

        if os.name != "nt":
            # xo started through a link: the skill names the link, which stays after an update.
            link = tmp / "xo-link"
            link.symlink_to(XO.resolve())
            link_env = dict(env, XO_ADDON_DIR=str(XO.resolve().parent / "addon" / "xo"))
            subprocess.run([str(link), "skill", "install", "--agent", "claude", "--interface", "cli", *at],
                           env=link_env, check=True, capture_output=True)
            text = (skill / "SKILL.md").read_text()
            check("the skill names the link, not its target", f"run it as {link}." in text,
                  [line for line in text.splitlines() if "run it as" in line.lower()])
            check("the real path sees the same xo", state() == "current", state())

            # xo on PATH: a project skill uses the name, a global skill uses the PATH entry.
            bin_dir = tmp / "bin"
            bin_dir.mkdir()
            (bin_dir / "xo").symlink_to(XO.resolve())
            path_env = dict(link_env, PATH=str(bin_dir) + os.pathsep + env.get("PATH", ""))
            rows = xo_json("skill", "list", *at, "--scope", "project", env=path_env)
            check("a path form of the xo on PATH is current",
                  [r for r in rows if r["agent"] == "claude"][0]["status"] == "current", rows[0])
            xo_json("skill", "install", "--agent", "claude", "--interface", "cli", *at, env=path_env)
            text = (skill / "SKILL.md").read_text()
            check("a project skill uses the name when xo is on PATH",
                  "Run it as `xo`." in text and str(tmp) not in text and str(XO.resolve()) not in text)
            check("the manifest has no user path", str(tmp) not in manifest.read_text()
                  and str(XO.resolve()) not in manifest.read_text(), manifest.read_text()[:200])
            r = xo_json("skill", "install", "--agent", "claude", "--interface", "cli", *at, "--scope", "global",
                        env=path_env)
            text = (home / ".claude" / "skills" / "godot-xo" / "SKILL.md").read_text()
            check("a global skill uses bundled first and names the xo on PATH as fallback",
                  "addons/xo/cli/" in text and f"or {bin_dir / 'xo'}." in text)

        # The config file: a file that xo cannot read is not replaced.
        config_dir = tmp / "config"
        config_dir.mkdir()
        config_env = dict(env, XO_CONFIG_DIR=str(config_dir))
        broken = '{"godot": "/some/Godot",}'
        (config_dir / "config.json").write_text(broken)
        xo("addon", "install", *at, env=config_env)
        check("addon install keeps a config file that is not valid", (config_dir / "config.json").read_text() == broken)
        p = xo("godot", "clear", env=config_env, check=False)
        check("godot clear refuses a config file that is not valid",
              p.returncode != 0 and "not valid JSON" in p.stderr
              and (config_dir / "config.json").read_text() == broken, p.stderr)
        (config_dir / "config.json").write_text('{"godot": "/some/Godot", "xo_cli": null}')
        xo("addon", "install", *at, env=config_env)
        config = json.loads((config_dir / "config.json").read_text())
        check("addon install stores the xo path and keeps the other settings",
              config.get("godot") == "/some/Godot" and Path(config.get("xo_cli") or "x").resolve() == XO.resolve(),
              config)

        # Unified bundled addon: `xo addon install` stages addons/xo/cli/<host>/xo[.exe],
        # LICENSE, and addon-logo.png.
        check("addon install bundles LICENSE", (project / "addons" / "xo" / "LICENSE").is_file())
        check("addon install bundles addon-logo.png", (project / "addons" / "xo" / "addon-logo.png").is_file())
        cli_root = project / "addons" / "xo" / "cli"
        check("addon install writes cli/.gdignore", (cli_root / ".gdignore").is_file())
        bundled_xo = cli_root / host_cli_relpath()
        check("addon install bundles host xo CLI", bundled_xo.is_file(), bundled_xo)

        if bundled_xo.is_file():
            # Run the bundled xo directly without XO_ADDON_DIR: it discovers addons/xo two levels up.
            clean_env = {k: v for k, v in env.items() if k != "XO_ADDON_DIR"}

            # Test addon status/install/stale-cli cleanup against a second project.
            project2 = tmp / "game2"
            project2.mkdir()
            (project2 / "project.godot").write_text("")
            at2 = ("--path", str(project2))
            p_st0 = subprocess.run([str(bundled_xo), "addon", "status", *at2], env=clean_env, capture_output=True,
                                   text=True, encoding="utf-8", check=True)
            st0 = json.loads(p_st0.stdout)
            check("bundled xo sees second project has no addon", not st0.get("installed"), st0)

            # Bundled xo installing into project2 must NOT overwrite global xo_cli in config.json.
            bundled_cfg_dir = tmp / "bundled-config"
            bundled_cfg_dir.mkdir()
            bundled_cfg_env = dict(clean_env, XO_CONFIG_DIR=str(bundled_cfg_dir))
            p_in2 = subprocess.run([str(bundled_xo), "addon", "install", *at2], env=bundled_cfg_env,
                                   capture_output=True, text=True, encoding="utf-8", check=True)
            in2 = json.loads(p_in2.stdout)
            check("bundled xo installs addon into second project",
                  in2.get("installed") and in2.get("up_to_date"), in2)
            check("bundled xo does not write xo_cli into global config",
                  not (bundled_cfg_dir / "config.json").exists())

            # A stale platform folder AND a stale file inside an existing platform folder both mark
            # addon status out-of-date and get cleaned up on reinstall.
            stale_dir = project2 / "addons" / "xo" / "cli" / "stale-arch"
            stale_dir.mkdir(parents=True)
            (stale_dir / "xo").write_text("old")
            stale_file = project2 / "addons" / "xo" / "cli" / host_cli_relpath().parent / "xo.pdb"
            stale_file.write_text("stale debug symbols")
            p_stale = subprocess.run([str(bundled_xo), "addon", "status", *at2], env=clean_env, capture_output=True,
                                     text=True, encoding="utf-8", check=True)
            check("stale cli files make addon out of date", not json.loads(p_stale.stdout).get("up_to_date"))
            p_clean = subprocess.run([str(bundled_xo), "addon", "install", *at2], env=bundled_cfg_env,
                                     capture_output=True, text=True, encoding="utf-8", check=True)
            check("addon install removes stale cli platform folder and stale file inside platform folder",
                  not stale_dir.exists() and not stale_file.exists() and json.loads(p_clean.stdout).get("up_to_date"))

            # Bundled xo installing a project skill into a project WITHOUT addons/xo/cli/ must NOT use bundled mode.
            project3 = tmp / "game3"
            project3.mkdir()
            (project3 / "project.godot").write_text("")
            subprocess.run([str(bundled_xo), "skill", "install", "--agent", "claude", "--path", str(project3)],
                           env=clean_env, capture_output=True, text=True, encoding="utf-8", check=True)
            p3_text = (project3 / ".claude" / "skills" / "godot-xo" / "SKILL.md").read_text(encoding="utf-8")
            p3_manifest = json.loads(
                (project3 / ".claude" / "skills" / "godot-xo" / ".xo-install.json").read_text(encoding="utf-8"))
            check("bundled xo on project without cli/ writes direct skill with executable path",
                  not p3_manifest.get("bundled") and str(bundled_xo.resolve()).replace("\\", "/") in p3_text,
                  (str(bundled_xo.resolve()), p3_manifest))

            # Installing a project CLI skill on a project WITH addons/xo/cli/ produces a portable bundled skill.
            p_inst = subprocess.run([str(bundled_xo), "skill", "install", "--agent", "claude", "--interface", "cli",
                                     "--force", *at],
                                    env=clean_env, capture_output=True, text=True, encoding="utf-8", check=True)
            inst_rows = json.loads(p_inst.stdout)
            check("bundled xo installs project skill", inst_rows[0]["status"] == "current", inst_rows)
            btext = (skill / "SKILL.md").read_text(encoding="utf-8")
            check("bundled project skill has no template markers", "{{" not in btext and "<!--xo-" not in btext)
            check("bundled project skill lists all platform binaries",
                  "addons/xo/cli/macos-universal/xo" in btext
                  and "addons/xo/cli/linux-x86_64/xo" in btext
                  and "addons/xo/cli/linux-arm64/xo" in btext
                  and "addons/xo/cli/windows-x86_64/xo.exe" in btext
                  and "addons/xo/cli/windows-arm64/xo.exe" in btext)
            check("bundled project skill contains no machine-specific path",
                  str(tmp) not in btext and str(XO.resolve()) not in btext)
            bmanifest = json.loads((skill / ".xo-install.json").read_text(encoding="utf-8"))
            check("bundled manifest marks bundled=true and empty xo_path",
                  bmanifest.get("bundled") is True and bmanifest.get("xo_path") == "", bmanifest)

            # A standalone copy of xo (e.g. copied onto PATH) finds <project>/addons/xo for skill install,
            # updates another project from cwd's addon, and refuses to update a project from itself.
            copied_dir = tmp / "copied-bin"
            copied_dir.mkdir()
            copied_xo = copied_dir / bundled_xo.name
            shutil.copy2(bundled_xo, copied_xo)
            p_copy = subprocess.run([str(copied_xo), "skill", "install", "--agent", "claude", "--force", *at],
                                    env=clean_env, capture_output=True, text=True, encoding="utf-8", check=True)
            check("copied xo finds skill in project/addons/xo",
                  json.loads(p_copy.stdout)[0]["status"] == "current")
            p_self = subprocess.run([str(copied_xo), "addon", "install", *at2], env=clean_env, cwd=str(tmp),
                                    capture_output=True, text=True, encoding="utf-8", check=False)
            check("copied xo does not treat target project's own addon as its update source",
                  p_self.returncode != 0 and "cannot find the xo addon files" in p_self.stderr, p_self.stderr)
            p_doc_self = subprocess.run([str(copied_xo), "doctor", *at2], env=clean_env, cwd=str(project2),
                                        capture_output=True, text=True, encoding="utf-8", check=False)
            doc_checks = {c["check"]: c for c in json.loads(p_doc_self.stdout)}
            p_st_self = subprocess.run([str(copied_xo), "addon", "status", *at2], env=clean_env, cwd=str(project2),
                                       capture_output=True, text=True, encoding="utf-8", check=True)
            check("copied xo doctor and addon status agree inside the target project",
                  doc_checks.get("addon_source", {}).get("status") == "error"
                  and not json.loads(p_st_self.stdout).get("source_path"),
                  doc_checks.get("addon_source"))
            # When cwd is project (source) and target is project2 (with an older/modified file), copied xo updates it.
            (project2 / "addons" / "xo" / "skills" / "godot-xo" / "SKILL.md").write_text("older")
            p_from_cwd = subprocess.run([str(copied_xo), "addon", "install", *at2], env=clean_env, cwd=str(project),
                                        capture_output=True, text=True, encoding="utf-8", check=True)
            check("copied xo updates target project from cwd project's addon",
                  json.loads(p_from_cwd.stdout).get("up_to_date"))

            # Global skill installed by bundled_xo keeps absolute fallback path, stays Current from another
            # bundled project, and reports other_xo when probed by a different standalone xo.
            p_glob = subprocess.run([str(bundled_xo), "skill", "install", "--agent", "claude", "--scope", "global",
                                     "--interface", "cli", "--force", *at], env=clean_env, capture_output=True,
                                    text=True, encoding="utf-8", check=True)
            glob_rows = json.loads(p_glob.stdout)
            check("bundled xo installs global skill", glob_rows[0]["status"] == "current", glob_rows)
            gtext = (home / ".claude" / "skills" / "godot-xo" / "SKILL.md").read_text(encoding="utf-8")
            check("bundled global skill has bundled paths and keeps absolute fallback",
                  "addons/xo/cli/macos-universal/xo" in gtext
                  and str(bundled_xo.resolve()).replace("\\", "/") in gtext,
                  str(bundled_xo.resolve()))
            p_other_proj = subprocess.run(
                [str(project2 / "addons" / "xo" / "cli" / host_cli_relpath()), "skill", "list", "--scope", "global"],
                env=clean_env, cwd=str(project2), capture_output=True, text=True, encoding="utf-8", check=True)
            claude_other_proj = [x for x in json.loads(p_other_proj.stdout) if x["agent"] == "claude"][0]
            check("global skill stays current from another bundled project",
                  claude_other_proj["status"] == "current", claude_other_proj)
            p_outside = xo_json("skill", "list", "--scope", "global", env=clean_env, cwd=str(tmp))
            claude_outside = [x for x in p_outside if x["agent"] == "claude"][0]
            check("standalone xo reports other_xo for a global skill pointing to another xo",
                  claude_outside["status"] == "other_xo", claude_outside)

            # --interface mcp renders Code-Mode MCP guidance and omits CLI-only xo-*.md references.
            r_mcp = run("skill", "install", "--agent", "claude", "--interface", "mcp", "--force")
            check("install claude with --interface mcp",
                  r_mcp[0]["status"] == "current" and r_mcp[0]["interface"] == "mcp", r_mcp)
            mcp_text = (skill / "SKILL.md").read_text(encoding="utf-8")
            check("mcp skill contains xo_search/xo_inspect/xo_execute and no leftover markers",
                  "xo_search" in mcp_text and "xo_inspect" in mcp_text and "xo_execute" in mcp_text
                  and "<!--xo-" not in mcp_text and "<!--/xo-" not in mcp_text)
            check("mcp skill omits CLI str_to_var quoting and non-existent xo_node_find",
                  "str_to_var" not in mcp_text and "xo_node_find" not in mcp_text)
            check("mcp skill keeps design refs + xo-mcp-codemode.md and omits cli-only xo-*.md refs",
                  (skill / "references" / "core-principles.md").is_file()
                  and (skill / "references" / "xo-mcp-codemode.md").is_file()
                  and not (skill / "references" / "xo-editor-and-scenes.md").exists())
            list_after_mcp = [r for r in run("skill", "list", "--scope", "project") if r["agent"] == "claude"][0]
            check("skill list reports installed mcp skill as current",
                  list_after_mcp["status"] == "current" and list_after_mcp["interface"] == "mcp", list_after_mcp)
            r_reinstall = run("skill", "install", "--agent", "claude")
            check("skill install without --interface preserves mcp interface",
                  r_reinstall[0]["status"] == "current" and r_reinstall[0]["interface"] == "mcp", r_reinstall)

            # Env overrides (CLAUDE_CONFIG_DIR, XDG_CONFIG_HOME) are honored for global skill installs.
            claude_override = tmp / "claude-cfg"
            xdg_override = tmp / "xdg-cfg"
            override_env = dict(env, CLAUDE_CONFIG_DIR=str(claude_override), XDG_CONFIG_HOME=str(xdg_override))
            r_cl_ovr = xo_json("skill", "install", "--agent", "claude", "--scope", "global", env=override_env)
            check("CLAUDE_CONFIG_DIR redirects global claude skill install",
                  r_cl_ovr[0]["status"] == "current"
                  and (claude_override / "skills" / "godot-xo" / "SKILL.md").is_file()
                  and (claude_override / ".claude.json").is_file(), r_cl_ovr)
            r_oc_ovr = xo_json("skill", "install", "--agent", "opencode", "--scope", "global", env=override_env)
            check("XDG_CONFIG_HOME redirects global opencode skill install",
                  r_oc_ovr[0]["status"] == "current"
                  and (xdg_override / "opencode" / "skills" / "godot-xo" / "SKILL.md").is_file()
                  and (xdg_override / "opencode" / "opencode.json").is_file(), r_oc_ovr)

            # Phase 4 end-to-end MCP registration, switch, remove, --no-mcp-config, preflight,
            # mcp-setup, mcp-remove, doctor warnings, and partial-failure exit code 1.
            p4_proj = tmp / "p4-game"
            p4_proj.mkdir()
            (p4_proj / "project.godot").write_text("")
            p4_run = lambda *a, **kw: xo_json(*a, "--path", str(p4_proj), env=env, **kw)  # noqa: E731

            # 1. Fresh install defaults to MCP and auto-registers .mcp.json and .codex/config.toml.
            r_fresh = p4_run("skill", "install", "--agent", "claude", "--agent", "codex")
            check("fresh install defaults to mcp and auto-registers MCP configs",
                  all(x["interface"] == "mcp" and x["mcp_status"] == "registered_current" for x in r_fresh)
                  and (p4_proj / ".mcp.json").is_file()
                  and (p4_proj / ".codex" / "config.toml").is_file(), r_fresh)

            # 2. Switch MCP -> CLI removes managed entry; CLI update keeps CLI.
            r_sw = p4_run("skill", "install", "--agent", "claude", "--interface", "cli")
            check("MCP -> CLI switch removes managed .mcp.json entry",
                  r_sw[0]["interface"] == "cli" and r_sw[0]["mcp_status"] == "not_registered", r_sw)
            r_keep_cli = p4_run("skill", "install", "--agent", "claude")
            check("updating CLI install without --interface preserves cli and does not register MCP",
                  r_keep_cli[0]["interface"] == "cli" and r_keep_cli[0]["mcp_status"] == "not_registered", r_keep_cli)

            # 3. --no-mcp-config skips config modification on both install and remove.
            r_nomcp = p4_run("skill", "install", "--agent", "claude", "--interface", "mcp", "--no-mcp-config")
            check("install --no-mcp-config skips MCP registration",
                  r_nomcp[0]["interface"] == "mcp" and r_nomcp[0]["mcp_status"] == "not_registered", r_nomcp)
            r_reg = p4_run("skill", "install", "--agent", "claude")
            check("subsequent install registers MCP entry",
                  r_reg[0]["mcp_status"] == "registered_current", r_reg)
            r_rm_nomcp = p4_run("skill", "remove", "--agent", "claude", "--no-mcp-config")
            check("remove --no-mcp-config keeps MCP entry intact",
                  r_rm_nomcp[0]["status"] == "not_installed" and r_rm_nomcp[0]["mcp_status"] == "registered_current",
                  r_rm_nomcp)

            # 4. Standalone mcp-remove cleans up leftover managed entry.
            r_mcprm = p4_run("skill", "mcp-remove", "--agent", "claude")
            check("skill mcp-remove removes managed entry",
                  r_mcprm[0]["mcp_status"] == "not_registered", r_mcprm)

            # 5. Custom entry is preserved across install and remove.
            custom_mcp = json.dumps({"mcpServers": {"godot-xo": {"command": "xo", "args": ["mcp", "--read-only"]}}})
            (p4_proj / ".mcp.json").write_text(custom_mcp, encoding="utf-8")
            r_cust_in = p4_run("skill", "install", "--agent", "claude")
            check("install preserves custom MCP entry",
                  r_cust_in[0]["mcp_status"] in ("registered_custom_current", "registered_custom_for_other_xo")
                  and (p4_proj / ".mcp.json").read_text(encoding="utf-8") == custom_mcp, r_cust_in)
            r_cust_rm = p4_run("skill", "remove", "--agent", "claude")
            check("remove preserves custom MCP entry",
                  (p4_proj / ".mcp.json").read_text(encoding="utf-8") == custom_mcp, r_cust_rm)

            # 6. Preflight on install --agent all refuses if an automatic MCP config has a ParseError
            #    before installing any agent!
            p4_proj2 = tmp / "p4-preflight"
            p4_proj2.mkdir()
            (p4_proj2 / "project.godot").write_text("")
            (p4_proj2 / ".mcp.json").write_text("{ malformed json", encoding="utf-8")
            p_pf = xo("skill", "install", "--agent", "all", "--path", str(p4_proj2), env=env, check=False)
            check("install --agent all preflight fails fast on MCP config parse error without half-installing",
                  p_pf.returncode != 0
                  and not (p4_proj2 / ".claude" / "skills" / "godot-xo").exists()
                  and not (p4_proj2 / ".agents" / "skills" / "godot-xo").exists()
                  and not (p4_proj2 / ".gemini" / "skills" / "godot-xo").exists(), p_pf.stderr)

            # 6b. Un-manifested modified folder + malformed .mcp.json: preflight catches ParseError
            #     because effective_install_interface agrees with install() (Mcp default).
            unman_skill = p4_proj2 / ".claude" / "skills" / "godot-xo"
            unman_skill.mkdir(parents=True)
            (unman_skill / "SKILL.md").write_text("custom unmanifested", encoding="utf-8")
            p_pf_unman = xo("skill", "install", "--agent", "claude", "--force", "--path", str(p4_proj2), env=env,
                            check=False)
            check("un-manifested folder preflights .mcp.json before --force replaces it",
                  p_pf_unman.returncode != 0
                  and (unman_skill / "SKILL.md").read_text(encoding="utf-8") == "custom unmanifested",
                  p_pf_unman.stderr)

            # 7. mcp-setup prints valid guidance JSON for both an agent and Other (.mcp.json).
            g_claude = p4_run("skill", "mcp-setup", "--agent", "claude")
            g_other = p4_run("skill", "mcp-setup")
            check("skill mcp-setup returns client guidance and snippet",
                  g_claude["client"] == "claude" and "claude mcp add" in g_claude["cli_command"]
                  and g_other["client"] == "other" and g_other["config_path"] == ".mcp.json", (g_claude, g_other))

            # 8. doctor reports MCP warning when MCP skill is installed without server entry,
            #    and deduplicates global-only MCP warnings (Hermes) across project & global scopes.
            p4_run("skill", "install", "--agent", "gemini", "--no-mcp-config")
            p4_run("skill", "install", "--agent", "hermes", "--scope", "project")
            p4_run("skill", "install", "--agent", "hermes", "--scope", "global")
            p_doc = xo("doctor", "--path", str(p4_proj), env=env, check=False)
            doc_list = json.loads(p_doc.stdout)
            doc_map = {c["check"]: c for c in doc_list}
            hermes_mcp_checks = [c for c in doc_list if c["check"].startswith("mcp:hermes:")]
            check("doctor warns when installed MCP skill is missing MCP server registration",
                  "mcp:gemini:project" in doc_map and doc_map["mcp:gemini:project"]["status"] == "warning",
                  doc_map.get("mcp:gemini:project"))
            check("doctor deduplicates global-only Hermes MCP warning across scopes",
                  len(hermes_mcp_checks) == 1 and hermes_mcp_checks[0]["check"] == "mcp:hermes:global",
                  hermes_mcp_checks)

            # 9. Partial failure: skill installs, MCP config write fails (directory at .mcp.json) -> exit code 1,
            #    skill kept, row reports mcp_status=write_error.
            p4_proj3 = tmp / "p4-partial"
            p4_proj3.mkdir()
            (p4_proj3 / "project.godot").write_text("")
            (p4_proj3 / ".mcp.json").mkdir()
            p_part = xo("skill", "install", "--agent", "claude", "--path", str(p4_proj3), env=env, check=False)
            part_rows = json.loads(p_part.stdout)
            check("partial failure keeps installed skill, reports write_error, and exits 1",
                  p_part.returncode == 1
                  and (p4_proj3 / ".claude" / "skills" / "godot-xo" / "SKILL.md").is_file()
                  and part_rows[0]["status"] == "current"
                  and part_rows[0]["mcp_status"] == "write_error"
                  and bool(part_rows[0].get("mcp_error")), (p_part.returncode, part_rows))

            # 10. Un-manifested skill folder + pre-existing managed `.mcp.json` (e.g. from `claude mcp add`):
            #     `skill list` reports interface "unknown", and `remove --force` / `install --interface cli --force`
            #     must NOT delete `.mcp.json`.
            p4_proj4 = tmp / "p4-unmanifested"
            p4_proj4.mkdir()
            (p4_proj4 / "project.godot").write_text("")
            user_mcp = json.dumps({"mcpServers": {"godot-xo": {"command": "xo", "args": ["mcp"]}}}, indent=2) + "\n"
            (p4_proj4 / ".mcp.json").write_text(user_mcp, encoding="utf-8")
            unman_dir = p4_proj4 / ".claude" / "skills" / "godot-xo"
            unman_dir.mkdir(parents=True)
            (unman_dir / "SKILL.md").write_text("user skill without manifest", encoding="utf-8")
            unman_list = json.loads(
                xo("skill", "list", "--scope", "project", "--path", str(p4_proj4), env=env).stdout
            )
            unman_claude = next(x for x in unman_list if x["agent"] == "claude")
            unman_codex = next(x for x in unman_list if x["agent"] == "codex")
            check("skill list reports interface unknown for un-manifested user folder and empty when not installed",
                  unman_claude["status"] == "modified" and unman_claude["interface"] == "unknown"
                  and unman_codex["status"] == "not_installed" and unman_codex["interface"] == "",
                  (unman_claude, unman_codex))
            r_unman_rm = json.loads(
                xo("skill", "remove", "--agent", "claude", "--force", "--path", str(p4_proj4), env=env).stdout
            )
            check("remove --force on un-manifested folder keeps user's .mcp.json intact",
                  not unman_dir.exists() and (p4_proj4 / ".mcp.json").read_text(encoding="utf-8") == user_mcp,
                  r_unman_rm)
            unman_dir.mkdir(parents=True)
            (unman_dir / "SKILL.md").write_text("user skill without manifest", encoding="utf-8")
            r_unman_cli = json.loads(
                xo("skill", "install", "--agent", "claude", "--interface", "cli", "--force",
                   "--path", str(p4_proj4), env=env).stdout
            )
            check("install --interface cli --force on un-manifested folder keeps user's .mcp.json intact",
                  r_unman_cli[0]["interface"] == "cli"
                  and (p4_proj4 / ".mcp.json").read_text(encoding="utf-8") == user_mcp,
                  r_unman_cli)

            # 11. `mcp-setup --agent cursor --scope global` exits with Usage error (64) instead of pointing at .cursor/mcp.json.
            p_cur_g = xo("skill", "mcp-setup", "--agent", "cursor", "--scope", "global",
                         "--path", str(p4_proj), env=env, check=False)
            check("mcp-setup --agent cursor --scope global fails with usage error",
                  p_cur_g.returncode == 64 and "project-scoped" in p_cur_g.stderr.lower(),
                  (p_cur_g.returncode, p_cur_g.stderr))

            # 12. Bundled `xo skill list` persists shell env overrides into config.json without recording xo_cli,
            #     and a later `xo doctor` from a minimal GUI-like env (no overrides, empty PATH) preserves them.
            ovr_cfg = tmp / "bundled-ovr-cfg"
            ovr_claude = tmp / "bundled-ovr-claude"
            ovr_env = dict(clean_env, XO_CONFIG_DIR=str(ovr_cfg), CLAUDE_CONFIG_DIR=str(ovr_claude))
            subprocess.run([str(bundled_xo), "skill", "list", "--path", str(project)],
                           env=ovr_env, capture_output=True, text=True, encoding="utf-8", check=True)
            ovr_json = json.loads((ovr_cfg / "config.json").read_text(encoding="utf-8"))
            check("bundled xo skill list persists agent_env_overrides without xo_cli",
                  "xo_cli" not in ovr_json
                  and ovr_json.get("agent_env_overrides", {}).get("CLAUDE_CONFIG_DIR") == str(ovr_claude),
                  ovr_json)
            gui_env = {k: v for k, v in clean_env.items() if k != "CLAUDE_CONFIG_DIR"}
            gui_env["XO_CONFIG_DIR"] = str(ovr_cfg)
            gui_env["PATH"] = ""
            p_gui_doc = subprocess.run([str(bundled_xo), "doctor", "--path", str(project)],
                                       env=gui_env, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                                       encoding="utf-8", check=False)
            ovr_after = json.loads((ovr_cfg / "config.json").read_text(encoding="utf-8"))
            gui_doc_map = {c["check"]: c for c in json.loads(p_gui_doc.stdout)}
            check("minimal-env non-TTY xo doctor preserves previously captured agent_env_overrides and reports them",
                  ovr_after.get("agent_env_overrides", {}).get("CLAUDE_CONFIG_DIR") == str(ovr_claude)
                  and "shell_env" in gui_doc_map
                  and f"CLAUDE_CONFIG_DIR={ovr_claude}" in gui_doc_map["shell_env"]["detail"],
                  (ovr_after, gui_doc_map.get("shell_env")))
            if os.name != "nt":
                import pty
                master_fd, slave_fd = pty.openpty()
                try:
                    p_tty_doc = subprocess.run([str(bundled_xo), "doctor", "--path", str(project)],
                                               env=gui_env, stdin=slave_fd, capture_output=True, text=True,
                                               encoding="utf-8", check=False)
                finally:
                    os.close(slave_fd)
                    os.close(master_fd)
                ovr_tty = json.loads((ovr_cfg / "config.json").read_text(encoding="utf-8"))
                tty_doc_map = {c["check"]: c for c in json.loads(p_tty_doc.stdout)}
                check("interactive TTY xo doctor clears unset agent_env_overrides and reports none",
                      "agent_env_overrides" not in ovr_tty
                      and "overrides: none" in tty_doc_map.get("shell_env", {}).get("detail", ""),
                      (ovr_tty, tty_doc_map.get("shell_env")))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    finish()


if __name__ == "__main__":
    main()
