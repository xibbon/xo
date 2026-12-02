# xoplat: `xo` for stock Godot

`xo` is a command-line tool that controls a running Godot editor. It is a C++
port of the Swift `xo` in `../74xogot`, for Windows, Linux and macOS, and it
works with a normal Godot 4.4+ install.

It has two parts:

- **`xo`**: a small native CLI. It finds a running editor, or starts one, and
  sends JSON-RPC requests to it.
- **The xo addon**: a godot-cpp GDExtension (`addons/xo/`) that runs inside the
  editor and answers the requests through the public Godot API.

There is no broker process. Each editor writes a descriptor to a
per-user runtime directory and listens on an AF_UNIX socket there.
See docs/ for more information.

## Build

Requirements: CMake 3.24+, a C++17 compiler, Python 3 and git.

```sh
scripts/bootstrap.sh                 # fetches godot-cpp (godot-4.4-stable)
cmake -S . -B build
cmake --build build -j
```

The build produces:

- `build/xo`: the CLI.
- `build/addon/xo/`: the unified addon (`xo.gdextension`, `bin/libxo.*`, `cli/<platform>/xo[.exe]`, and `skills/godot-xo/`).
- `build/xo_unit_tests`: the unit tests.

## Use

```sh
export XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot   # or: xo godot set <path>

xo addon install --path ~/games/mygame   # copy addons/xo into the project
xo launch --path ~/games/mygame          # start the editor and wait for it
xo launch --headless --path .            # the same, without a window (CI)
xo list                                  # running instances (the default verb)
xo ping
xo editor state
xo eval 'Engine.get_version_info()'
xo eval --file tool.gd                   # EditorScript code; await is supported
xo scene tree
xo node create /Hero --type Sprite2D
xo node property set /Hero position 'Vector2(10, 20)'
xo script create res://hero.gd --source hero.gd
xo script attach /Hero res://hero.gd
xo editor output --follow                # the Output panel, as NDJSON
xo batch --file steps.json               # several verbs as one step; rolled back on failure
xo project run --wait                    # run the main scene; wait until the game answers
xo game tree                             # the live scene tree of the game
xo game input mouse button left --at 150,70
xo game eval 'root.get_node("Main").score'
xo debug breakpoint set res://player.gd 12
xo debug stack                           # at a breakpoint: stack, then `debug frame vars`
xo debug resume
xo project stop
xo test run                              # run the test_*.gd suites; exit code 40 on failure
xo editor quit --save
xo doctor                                # diagnose each link from xo to the editor
```

### MCP server & Code-Mode (`xo mcp`, `xo js`, `xo api`)

`xo` ships an embedded QuickJS-ng Code-Mode runtime with **zero external runtime
dependencies** (no Node.js or Python needed). It exposes 3 MCP tools —
`xo_search` (summary-first discovery, read-only), `xo_inspect` (read-only JS
sandbox), and `xo_execute` (full JS sandbox) — ready for standalone MCP hosts
and ACP clients (`session/new.mcpServers`).

Standalone MCP configuration (`.mcp.json`, Claude Code, Cursor, Codex, VS Code):

```json
{
  "mcpServers": {
    "godot-xo": {
      "command": "addons/xo/cli/macos-universal/xo",
      "args": ["mcp"]
    }
  }
}
```

Use `addons/xo/cli/windows-x86_64/xo.exe` on Windows or `linux-x86_64/xo` on
Linux. Optional flags on `xo mcp`: `--app <name>`, `--connect host:port --token T`,
`--read-only`, `--no-eval`, `--allow-quit`, `--timeout <ms>`.

For shell-only agents, CI, or Windows PowerShell/`cmd.exe` without MCP, use the
exact same embedded runtime on the CLI:

```sh
xo api search tilemap paint                  # quote-free summary search
xo api describe xo_node_property_set         # inspect full schema
xo api namespace xo.scene                    # workflow instructions & tools
xo js 'text(await tools.xo_editor_state())'  # inline async JS
xo js --file step.js                         # portable across bash, PowerShell, cmd.exe
xo js --read-only - < inspect.js             # stdin with xo_inspect read-only gate
```

### Skills for coding agents

xo ships an agent skill, `godot-xo`. It tells a coding agent (Claude Code,
Codex, Cursor and others) how to use `xo` to control the editor. Install it
from the CLI, or in the editor with Project > Tools > Install AI Agent Skills.

```sh
xo skill list                                          # status for each agent and scope
xo skill install --agent claude                        # CLI skill into .claude/skills/godot-xo
xo skill install --agent claude --interface mcp        # MCP Code-Mode skill (omits CLI refs)
xo skill install --agent all --scope global            # into each agent's folder in your home folder
xo skill remove --agent codex
```

Agents: `claude`, `codex`, `gemini`, `copilot`, `pi`, `cursor` (project only),
`qwen`, `cline`, `opencode`, `hermes`. `--agent all` leaves out only an agent
that has no folder for the scope.

- **The `xo` path.** Releases ship one archive, `addon-xo-<version>.zip`, with
  the `xo` executable for each system in `addons/xo/cli/<os>-<arch>/`. When a
  project has a bundled `xo` for your system, a project skill runs that file
  first and falls back to `xo` on `PATH`. It writes no local path into the
  project, so all users of the project get the same skill files. A global skill
  also tries `addons/xo/cli/` first, then falls back to `xo` on `PATH` or the
  installed `xo` path. `xo doctor` tells you when a skill is out of date or
  names another `xo`.
- **Your changes are safe.** Install writes `.xo-install.json` into the skill
  folder, with a hash of each file. `xo skill list` shows `modified` when the
  folder has a file that xo did not install or a file that you changed.
  `install` and `remove` then stop, unless you give `--force`. `install` also
  stops for the skill of a newer `xo` (`newer`). An `outdated` skill has no
  changes, and `install` updates it.
- The skill for the Xogot app (`xogot-game-design`) is a different skill, and
  xo does not change it.

Global options: `--output json|table|markdown`, `--pretty`, `-v`,
`--app <instance>`, `--connect host:port --token T`, `--timeout <ms>`.

How xo picks the instance:

1. `--app` (or `XO_APP`).
2. The editor that has the project containing the working directory.
3. The only running editor.
4. On Windows: the editor that owns the foreground window.

### Remote access (optional)

Set the editor setting `xo/network/tcp_listen` to `127.0.0.1:6010` (or set
`XO_TCP_LISTEN` before you start Godot). The editor setting
`xo/network/token` holds the token. Then run:

```sh
xo --connect 127.0.0.1:6010 --token <token> ping
```

TCP has no TLS. For access from another machine, use an SSH tunnel:

```sh
ssh -N -L 6010:127.0.0.1:6010 user@editor-host   # the editor listens on 127.0.0.1:6010
xo --connect 127.0.0.1:6010 --token <token> ping
```

Over a TCP `--connect`, `file send` and `file get` put the file contents in the
request or the reply (32 MiB maximum). Paths in other verbs, for example the
output path of `export execute`, are paths on the editor machine.

## Test

```sh
XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot scripts/dev.sh
XO_TEST_WINDOWED=1 scripts/dev.sh      # the same with a windowed editor
```

There is one integration test for each verb group (`tests/integration/test_*.py`).
`XO_TESTS="scene node" scripts/dev.sh` runs `test_basic.py` and the named groups
only. Each test copies a fixture from `tests/fixtures/projects` (`basic`, or
`game` for `test_game.py`) and uses a private `XO_RUNTIME_DIR`, so it never
touches the editors you have open.

A headless editor starts a headless game. `test_game.py` runs the game
windowed only with `XO_TEST_WINDOWED=1`.

After you change `protocol/xo-protocol.yaml`, run `python3 tools/gen_protocol.py`
(it needs PyYAML). `scripts/dev.sh` stops when the generated files are stale.

## Layout

| Path | Contents |
|---|---|
| `protocol/` | `xo-protocol.yaml` (IDL: methods, structs, enums, error codes) and `xo-tools-manifest.json` (Code-Mode tool metadata). |
| `tools/` | `gen_protocol.py`, `gen_catalog.py` (IDL + manifest to C++ catalog), and `import_74xogot_manifest.py`. |
| `libxo/` | Protocol, framing, sockets, registry, RPC client. No Godot dependency. `generated/` has the protocol and catalog tables. |
| `libxo_codemode/` | QuickJS-ng sandbox, discovery catalog, strict typed adapter, `InstanceSession`, and stdio MCP server (CLI & tests only). |
| `cli/` | The `xo` executable, including `cmd_mcp.cpp` (`xo mcp`) and `cmd_js.cpp` (`xo js` / `xo api`). |
| `extension/` | The GDExtension. `xo_server.cpp` has no Godot dependency and is unit-tested. `handlers/` holds the request handlers. |
| `addon/xo/` | The `.gdextension` template, and `skills/godot-xo`, the agent skill. |
| `tests/` | Unit tests (doctest) and the integration tests (Python, `harness.py`). |
| `docs/` | Engineering plan, protocol and parity ledger. |
