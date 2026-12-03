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
    tmp = Path(tempfile.mkdtemp(prefix="xo-skill-"))
    try:
        home = tmp / "home"
        project = tmp / "game"
        home.mkdir()
        project.mkdir()
        (project / "project.godot").write_text("")
        env = dict(os.environ, HOME=str(home), USERPROFILE=str(home))
        run = lambda *a, **kw: xo_json(*a, "--path", str(project), env=env, **kw)  # noqa: E731

        rows = run("skill", "list")
        check("list has 10 agents x 2 scopes", len(rows) == 20, rows)
        check("nothing is installed", all(r["status"] in ("not_installed", "unavailable") for r in rows), rows)
        cursor = [r for r in rows if r["agent"] == "cursor" and r["scope"] == "global"]
        check("cursor has no global folder", cursor and cursor[0]["status"] == "unavailable", cursor)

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
        check("all agents globally, except cursor", len(r) == 9 and all(x["status"] == "current" for x in r), r)
        check("opencode global folder", (home / ".config/opencode/skills/godot-xo/SKILL.md").is_file())

        r = run("skill", "remove", "--agent", "all", "--scope", "global")
        check("remove all globally", len(r) == 9 and all(x["status"] == "not_installed" for x in r), r)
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
        check("an agent comes one time", len(r) == 10, [x["agent"] for x in r])
        run("skill", "remove", "--agent", "all")

        if os.name != "nt":
            # xo started through a link: the skill names the link, which stays after an update.
            link = tmp / "xo-link"
            link.symlink_to(XO.resolve())
            link_env = dict(env, XO_ADDON_DIR=str(XO.resolve().parent / "addon" / "xo"))
            subprocess.run([str(link), "skill", "install", "--agent", "claude", *at], env=link_env, check=True,
                           capture_output=True)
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
            xo_json("skill", "install", "--agent", "claude", *at, env=path_env)
            text = (skill / "SKILL.md").read_text()
            check("a project skill uses the name when xo is on PATH",
                  "Run it as `xo`." in text and str(tmp) not in text and str(XO.resolve()) not in text)
            check("the manifest has no user path", str(tmp) not in manifest.read_text()
                  and str(XO.resolve()) not in manifest.read_text(), manifest.read_text()[:200])
            r = xo_json("skill", "install", "--agent", "claude", *at, "--scope", "global", env=path_env)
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
                  not p3_manifest.get("bundled") and str(bundled_xo).replace("\\", "/") in p3_text)

            # Installing a project skill on a project WITH addons/xo/cli/ produces a portable bundled skill.
            p_inst = subprocess.run([str(bundled_xo), "skill", "install", "--agent", "claude", "--force", *at],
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
                                     "--force", *at], env=clean_env, capture_output=True, text=True, encoding="utf-8",
                                    check=True)
            glob_rows = json.loads(p_glob.stdout)
            check("bundled xo installs global skill", glob_rows[0]["status"] == "current", glob_rows)
            gtext = (home / ".claude" / "skills" / "godot-xo" / "SKILL.md").read_text(encoding="utf-8")
            check("bundled global skill has bundled paths and keeps absolute fallback",
                  "addons/xo/cli/macos-universal/xo" in gtext
                  and str(bundled_xo).replace("\\", "/") in gtext)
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
            check("mcp skill keeps design refs and omits cli-only xo-*.md refs",
                  (skill / "references" / "core-principles.md").is_file()
                  and not (skill / "references" / "xo-editor-and-scenes.md").exists())
            list_after_mcp = [r for r in run("skill", "list", "--scope", "project") if r["agent"] == "claude"][0]
            check("skill list reports installed mcp skill as current",
                  list_after_mcp["status"] == "current" and list_after_mcp["interface"] == "mcp", list_after_mcp)
            r_reinstall = run("skill", "install", "--agent", "claude")
            check("skill install without --interface preserves mcp interface",
                  r_reinstall[0]["status"] == "current" and r_reinstall[0]["interface"] == "mcp", r_reinstall)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    finish()


if __name__ == "__main__":
    main()
