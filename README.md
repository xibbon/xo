# xoplat: `xo` for stock Godot

`xo` is a command-line tool and embedded Code-Mode MCP server that controls a
running Godot editor. It is a C++ port of the Swift `xo` in `../74xogot`, for
Windows, Linux and macOS, and it works with a normal Godot 4.4+ install.

It has two parts:

- **`xo`**: a small native CLI with an embedded QuickJS-ng Code-Mode runtime
  (`xo mcp`, `xo js`, `xo api`). It finds a running editor, or starts one, and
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

## Code-Mode MCP & JS (`xo mcp`, `xo js`, `xo api`)

`xo` ships an embedded QuickJS-ng JavaScript Code-Mode runtime with **zero
external runtime dependencies** (no Node.js, Bun, or Python needed). Instead of
registering ~300 individual MCP tools on every turn, `xo mcp` exposes **3 MCP
tools** with accurate `ToolAnnotations`:

| MCP Tool | Annotations | Purpose |
|---|---|---|
| `xo_search` | `readOnlyHint: true`, `idempotentHint: true` | Progressive, summary-only discovery (`search`, `describe_tool` for 1–10 tools, `describe_namespace`, `list_namespaces`). |
| `xo_inspect` | `readOnlyHint: true`, `idempotentHint: true` | **Runtime-enforced read-only** JS sandbox for querying trees, inspecting properties/diagnostics, taking screenshots, and running read-only `dry_run: true` batches. |
| `xo_execute` | `readOnlyHint: false`, `destructiveHint: true` | Full JS sandbox for scene/node/script/resource mutations, atomic `xo_batch` edits, running/testing the game, and GDScript evaluation. |

Hosts such as Claude Code, Cursor, Codex, and VS Code can auto-approve
`xo_search` and `xo_inspect` without prompts while keeping scene/file mutations
gated behind `xo_execute`.

### Installing & configuring `xo mcp`

1. **Install the addon in your Godot project** (either unzip
   `addon-xo-<version>.zip` into the project root or run
   `xo addon install --path <project>`). The addon bundles `xo` for every
   platform under `addons/xo/cli/` (on Linux and Windows, release packages ship
   the CLI payloads under `addons/xo/bin/libruntime.<platform>.{so,dll}` and
   the Godot extension automatically unpacks the host binary into
   `addons/xo/cli/` when the project is opened):
   - macOS: `addons/xo/cli/macos-universal/xo`
   - Windows x64: `addons/xo/cli/windows-x86_64/xo.exe`
   - Windows ARM64: `addons/xo/cli/windows-arm64/xo.exe`
   - Linux x64: `addons/xo/cli/linux-x86_64/xo`
   - Linux ARM64: `addons/xo/cli/linux-arm64/xo`

   If `xo` is already on your `PATH`, you can use `"command": "xo"` instead of
   the bundled path.

2. **Install the skill and register `xo mcp` (one step):**

   ```sh
   xo skill install --agent claude               # installs MCP skill + registers godot-xo in .mcp.json
   xo skill install --agent codex                # installs MCP skill + registers godot-xo in .codex/config.toml
   xo skill install --agent opencode             # installs MCP skill + registers godot-xo in opencode.json[c]
   ```

   Or open **Project > Tools > Install AI Agent Skills...** in Godot and click
   **Install**. For automatic-MCP agents (`claude`, `codex`, `gemini`, `cursor`,
   `qwen`, `opencode`, `pi`), `xo` adds `"godot-xo"` to the agent's MCP config
   file while preserving comments, sibling servers, and custom entries. `dsh`
   is automatic only at global scope (its MCP configuration is machine-wide).
   Pass `--no-mcp-config` to install only the skill files, or run
   `xo skill mcp-setup --agent <id|other>` to print the copyable CLI command and
   JSON/TOML/YAML snippet for manual or other MCP clients.

   > **Note:** Automatic MCP registration targets agents running on the same OS
   > as `xo` / Godot (cross-OS WSL setups are not auto-registered).

   Manual configuration examples (or run `xo skill mcp-setup --agent <id>`):

   - **Claude Code** (CLI one-liner or project `.mcp.json`):

     ```sh
     claude mcp add godot-xo -- addons/xo/cli/macos-universal/xo mcp
     ```

     Or commit a project `.mcp.json`:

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

   - **Cursor** (`.cursor/mcp.json`): same `mcpServers` JSON block as above.
   - **Codex CLI** (`codex mcp add` or `.codex/config.toml` / `~/.codex/config.toml`):

     ```sh
     codex mcp add godot-xo -- addons/xo/cli/macos-universal/xo mcp
     ```

     ```toml
     [mcp_servers.godot-xo]
     command = "addons/xo/cli/macos-universal/xo"
     args = ["mcp"]
     ```

   - **VS Code / GitHub Copilot** (`.vscode/mcp.json`):

     ```json
     {
       "servers": {
         "godot-xo": {
           "type": "stdio",
           "command": "addons/xo/cli/macos-universal/xo",
           "args": ["mcp"]
         }
       }
     }
     ```

   - **DeepSeek Harness** (`$DSH_HOME/cordis.patch.yml`, whose default is
     `~/.dsh/cordis.patch.yml`): the home patch layer applies to every DSH
     profile. Restart DSH after adding the row unless hot reload is enabled;
     `dsh-hmr` watches the profile and home patch files.

     ```yaml
     - insert:
         - id: mcp-godot-xo
           name: '@deepseek-ai/dsh-mcp-client'
           config:
             serverName: godot-xo
             transport: stdio
             command: 'xo'
             args:
               - mcp
     ```

     Use `xo` on `PATH` or a machine-local absolute path: a project-relative
     `addons/xo/cli/<platform>/xo` path is not usable from a machine-wide
     profile. `xo skill install --agent dsh --scope global` writes this row; a
     project-scope install only adds the skill, because DSH has no project MCP
     config. DSH reads project skills from `<git-root>/.dsh/skills`, while xo
     installs them into `<godot-project>/.dsh/skills`; when the Godot project
     is below the Git root, `xo skill list` says so and `--scope global` is the
     reliable choice. Do not also add a `godot-xo` server through DSH Settings:
     two servers with the same name cannot both load.

   - **ACP clients** (Zed, JetBrains, etc.): pass `xo` with
     `["mcp", "--app", "<instance-name>"]` in `session/new.mcpServers`.

   (Replace `addons/xo/cli/macos-universal/xo` with your platform's binary path
   from step 1, or `"xo"` if installed on `PATH`.)

   The MCP skill ships `references/xo-mcp-codemode.md` and omits CLI-only
   `references/xo-*.md` files so the agent relies on `xo_search` for schemas on
   demand. Even without a skill installed, `xo mcp` sends compact
   `initialize.instructions` at startup so agents know the 3-step loop right
   away.

### Using `xo mcp` (lifecycle, JS sandbox & policy flags)

- **Starts before Godot is open**: `xo mcp` answers `initialize`, `tools/list`,
  `xo_search`, and `xo_list_instances()` even when no editor is running. It
  connects lazily on the first editor RPC and automatically reconnects and
  retries once on **read-only** calls if the editor restarts (mutations are
  never silently retried).
- **Inside `xo_inspect` / `xo_execute` scripts**:
  - `await tools.xo_<name>(args)` calls any of the ~296 Godot RPC tools (plus
    `await tools.xo_list_instances()`).
  - `await tools.xo_batch({ steps: [{ tool: "xo_node_create", arguments: { ... }, label: "..." }] })`
    runs multiple edits as a single undoable transaction with automatic rollback
    on failure.
  - `text(...)` / `console.log(...)` emits text output (automatically redacting
    any embedded base64 image payloads).
  - `image(shot)` or `image(item.image_data)` attaches screenshots as native MCP
    `ImageContent` blocks (up to 8 per call).
  - `tempPath("shot.png")` creates a safe per-execution temporary file path.
  - `searchTools(query)`, `describeTool(name)`, `describeNamespace(ns)`, and
    `ALL_TOOLS` are also available inside JS.
- **Policy & connection flags on `xo mcp`**:
  - `--app <name>`: pin a specific editor instance (otherwise auto-detected from
    cwd / single instance, or overridden per call via `app`).
  - `--connect host:port --token T`: connect to a remote TCP editor listener.
  - `--read-only`: hide and refuse `xo_execute` (only `xo_search` and
    `xo_inspect` are exposed).
  - `--no-eval`: block `xo_eval`, `xo_game_eval`, and `xo_debug_eval`.
  - `--allow-quit`: opt in to `xo_editor_quit` (excluded by default).
  - `--timeout <ms>`: default JS + RPC execution timeout (default `30000`, max
    `300000`).

### CLI Code-Mode (`xo js` & `xo api`)

For shell-only agents, CI pipelines, or Windows PowerShell/`cmd.exe` workflows
without an MCP host, the exact same embedded QuickJS-ng runtime and discovery
catalog are exposed directly on the CLI:

```sh
xo api namespaces                            # list all 31 namespaces
xo api search tilemap paint                  # quote-free summary search
xo api describe xo_node_property_set         # inspect full input/output schema
xo api namespace xo.scene                    # workflow rules & tools in a namespace

xo js 'text(await tools.xo_editor_state())'  # inline async JS
xo js --file step.js                         # portable across bash, PowerShell, cmd.exe
xo js --read-only - < inspect.js             # stdin with xo_inspect read-only gate
```

`xo js` supports the same safety and targeting flags (`--read-only`,
`--no-eval`, `--allow-quit`, `--app`, `--connect`, `--token`, `--timeout`).
See [docs/milestone-2-goals.md](docs/milestone-2-goals.md) and
[xo-mcp.md](xo-mcp.md) for the full specification and architecture.

### Skills for coding agents

xo ships an agent skill, `godot-xo`. It tells a coding agent (Claude Code,
Codex, Cursor and others) how to use `xo` to control the editor. Install it
from the CLI, or in the editor with **Project > Tools > Install AI Agent
Skills...** (choose **Scope**: Project/Global, **Interface for new installs**:
MCP or CLI, and use each row's `...` menu or **MCP Setup...** for manual
clients).

```sh
xo skill list                                          # skill + MCP config status for each agent and scope
xo skill install --agent claude                        # MCP skill (default) + registers godot-xo in .mcp.json
xo skill install --agent claude --interface cli        # CLI-only skill (does not edit MCP config)
xo skill install --agent claude --no-mcp-config        # MCP skill without modifying .mcp.json
xo skill install --agent all --scope global            # installs globally and registers each automatic agent's global MCP config
xo skill install --agent dsh --scope global            # $DSH_HOME/skills + injects the server into $DSH_HOME/cordis.patch.yml
xo skill mcp-setup --agent dsh --scope global          # prints the DSH patch path and YAML snippet
xo skill mcp-setup --agent copilot                     # prints config path, CLI command, and snippet
xo skill mcp-remove --agent claude                     # removes managed godot-xo MCP entry without removing the skill
xo skill remove --agent codex                          # removes skill and managed MCP entry (--no-mcp-config keeps MCP config)
```

> **Default change note:** Fresh `xo skill install` calls without `--interface`
> now default to **`mcp`** and automatically register `"godot-xo"` in
> automatic-MCP agents' config files (project config by default, or each
> agent's global config when `--scope global` is passed; DSH registers MCP only
> at global scope, in its machine-wide home patch). Updating an
> already-installed skill without `--interface` preserves its installed `cli`
> or `mcp` interface. Pass `--interface cli` for shell-only installs or
> `--no-mcp-config` to leave MCP config files untouched.

Agents: `claude`, `codex`, `gemini`, `copilot` (manual probeable MCP), `pi`,
`cursor` (project only), `qwen`, `cline` (manual MCP), `opencode`, `hermes`
(manual probeable global MCP), `dsh` (automatic MCP at global scope, in the
machine-wide DSH patch layer). `--agent all` leaves out only an agent that
has no folder for the scope. Global installs respect standard agent/XDG config override
variables (`CLAUDE_CONFIG_DIR`, `CODEX_HOME`, `XDG_CONFIG_HOME`,
`OPENCODE_CONFIG`, `OPENCODE_CONFIG_DIR`, `HERMES_HOME`, `COPILOT_HOME`,
`PI_CODING_AGENT_DIR`, `DSH_HOME`). Automatic MCP registration targets agents
running on the same OS as `xo` / Godot.

- **The `xo` path.** Releases ship one archive, `addon-xo-<version>.zip`, with
  the `xo` executable for each system in `addons/xo/cli/<os>-<arch>/`. When a
  project has a bundled `xo` for your system, a project skill runs that file
  first and falls back to `xo` on `PATH`. For MCP configs, `xo` writes bare
  `"xo"` when `xo` is on `PATH`, the host's bundled `addons/xo/cli/<os>-<arch>/xo[.exe]`
  path in project scope when bundled, or the executable path otherwise. Custom
  entries (extra flags, non-empty `env`, foreign-platform bundled paths, or
  wrapper binaries) are never modified or deleted. `xo doctor` tells you when a
  skill or MCP config is out of date, missing, unreadable, or names another
  `xo`.
- **Your changes are safe.** Install writes `.xo-install.json` into the skill
  folder, with a hash of each file. `xo skill list` shows `modified` when the
  folder has a file that xo did not install or a file that you changed.
  `install` and `remove` then stop, unless you give `--force`. `install` also
  stops for the skill of a newer `xo` (`newer`) or when an automatic MCP config
  file has a syntax error (`parse_error`). An `outdated` skill has no changes,
  and `install` updates it.
- The skill for the Xogot app (`xogot-game-design`, MCP server key `"xogot"`)
  is separate, and xo does not change it.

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
