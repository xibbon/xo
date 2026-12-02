// game verbs (port of CommandsXo/xoCmdGame.swift).
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>

#include "commands.hpp"
#include "context.hpp"
#include "game_input.hpp"
#include "game_input_script.hpp"
#include "paths.hpp"

namespace xo::cli {

namespace {

/// The editor waits this long for the game when the request has no timeout
/// (gameAutomationDefaultTimeout in the Swift server).
constexpr std::int64_t kDefaultGameTimeoutMs = 10000;
/// Extra time for the client, so that the editor can send its own timeout error first.
constexpr std::int64_t kClientMarginMs = 5000;

std::string text_at(const json &object, const char *key) {
    return object.is_object() && object.contains(key) ? field_text(object[key]) : "";
}

/// Formats a number the way Swift's String(Double) does: "60.0", "0.25", "1e+20".
std::string double_text(const json &value) {
    if (!value.is_number())
        return field_text(value);
    return json(value.get<double>()).dump();
}

std::string rounded_text(const json &value) {
    return std::to_string(std::llround(value.is_number() ? value.get<double>() : 0.0));
}

std::string joined(const json &values, const std::string &separator) {
    std::string out;
    if (!values.is_array())
        return out;
    for (const auto &v : values)
        out += (out.empty() ? "" : separator) + field_text(v);
    return out;
}

void print_rows(const json &values, Fields (*fields)(const json &)) {
    std::vector<Fields> rows;
    for (const auto &v : values)
        rows.push_back(fields(v));
    print_list(values, rows);
}

/// JSON prints the full reply (session id, truncation flags); table and
/// markdown print the rows (printGameList in xoCmdGame.swift).
void print_game_list(const json &result, const char *key, Fields (*fields)(const json &)) {
    if (options().format() == OutputFormat::Json) {
        print_json(result);
        return;
    }
    std::vector<Fields> rows;
    const json values = result.value(key, json::array());
    for (const auto &v : values)
        rows.push_back(fields(v));
    print_list(values, rows);
}

// ---------------------------------------------------------------------------
// Row fields

Fields node_fields(const json &n) {
    return {
        {"path", text_at(n, "path")},
        {"class", text_at(n, "class")},
        {"script", text_at(n, "script")},
        {"depth", text_at(n, "depth")},
        {"child_count", text_at(n, "child_count")},
        {"visible", text_at(n, "visible")},
        {"scene_file", text_at(n, "scene_file")},
    };
}

Fields property_fields(const json &p) { return fields_of(p, {"name", "type", "value"}); }

Fields control_fields(const json &c) {
    const json rect = c.value("rect", json::object());
    const json center = c.value("center", json::object());
    return {
        {"path", text_at(c, "path")},
        {"class", text_at(c, "class")},
        {"text", text_at(c, "text")},
        {"visible", text_at(c, "visible")},
        {"disabled", text_at(c, "disabled")},
        {"rect", rounded_text(rect.value("x", json(0))) + "," + rounded_text(rect.value("y", json(0))) + " " +
                     rounded_text(rect.value("w", json(0))) + "x" + rounded_text(rect.value("h", json(0)))},
        {"center", rounded_text(center.value("x", json(0))) + " " + rounded_text(center.value("y", json(0)))},
        {"mouse_filter", text_at(c, "mouse_filter")},
        {"has_focus", text_at(c, "has_focus")},
    };
}

Fields action_fields(const json &a) {
    return {
        {"name", text_at(a, "name")},
        {"pressed", text_at(a, "pressed")},
        {"strength", double_text(a.value("strength", json(0.0)))},
    };
}

Fields perf_fields(const json &m) {
    return {
        {"name", text_at(m, "name")},
        {"value", double_text(m.value("value", json(0.0)))},
    };
}

// ---------------------------------------------------------------------------
// Target options (GameTargetOptions in xoCmdGame.swift)

struct Target {
    std::optional<std::string> session;
    std::optional<double> timeout;

    proto::GameTargetRequest request() const {
        proto::GameTargetRequest req;
        req.session_id = session;
        if (timeout)
            req.timeout_ms = static_cast<std::int64_t>(std::min(std::max(*timeout, 0.0), 86400.0) * 1000);
        return req;
    }

    /// The RPC timeout: longer than the time that the editor waits for the game.
    int client_timeout_ms(std::int64_t server_default_ms = kDefaultGameTimeoutMs) const {
        const proto::GameTargetRequest req = request();
        const std::int64_t server = req.timeout_ms && *req.timeout_ms > 0 ? *req.timeout_ms : server_default_ms;
        const std::int64_t wanted = std::min<std::int64_t>(server + kClientMarginMs, 0x7fffffff);
        return std::max(options().timeout_ms, static_cast<int>(wanted));
    }
};

std::shared_ptr<Target> add_target(CLI::App *cmd) {
    auto t = std::make_shared<Target>();
    cmd->add_option("--session", t->session, "Debug session id, debugger id, or process id.");
    cmd->add_option("--timeout", t->timeout, "Seconds to wait for the game to answer.");
    return t;
}

// ---------------------------------------------------------------------------
// Input

/// A comma- or space-separated list of exactly `count` numbers in one token
/// (parseNumberList in xoCmdWorkflows.swift).
std::vector<double> parse_number_list(const std::string &text, std::size_t count, const std::string &label) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : text) {
        if (c == ',' || c == ' ') {
            if (!current.empty())
                parts.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty())
        parts.push_back(current);

    std::vector<double> values;
    bool ok = parts.size() == count;
    for (const auto &p : parts) {
        char *end = nullptr;
        const double d = std::strtod(p.c_str(), &end);
        if (end == p.c_str() || *end != '\0' || !std::isfinite(d)) {
            ok = false;
            break;
        }
        values.push_back(d);
    }
    if (!ok)
        throw XoError(label + " takes " + std::to_string(count) + " numbers, such as \"1,2" + (count > 2 ? ",3" : "") +
                          "\"",
                      exit_code::Usage);
    return values;
}

std::vector<std::string> split_list(const std::optional<std::string> &text) {
    std::vector<std::string> out;
    if (!text)
        return out;
    std::stringstream ss(*text);
    std::string part;
    while (std::getline(ss, part, ',')) {
        const auto b = part.find_first_not_of(" \t");
        if (b == std::string::npos)
            continue;
        const auto e = part.find_last_not_of(" \t");
        out.push_back(part.substr(b, e - b + 1));
    }
    return out;
}

/// The mode flags of a press: --press, --release, and --tap (or --click).
struct PressMode {
    bool press = false;
    bool release = false;
    bool tap = false;

    void apply(proto::GameInputEvent &event) const {
        if (press)
            event.pressed = true;
        else if (release)
            event.pressed = false;
        else
            event.tap = true;
    }
};

std::shared_ptr<PressMode> add_press_flags(CLI::App *cmd, const char *tap_name = "--tap") {
    auto m = std::make_shared<PressMode>();
    auto *press = cmd->add_flag("--press", m->press, "Press and hold.");
    auto *release = cmd->add_flag("--release", m->release, "Release.")->excludes(press);
    cmd->add_flag(tap_name, m->tap, "Press, then release on the next frame (default).")
        ->excludes(press)
        ->excludes(release);
    return m;
}

void send_game_input(const Target &target, std::vector<proto::GameInputEvent> events, std::int64_t wait_frames) {
    proto::GameInputRequest req;
    req.target = target.request();
    req.wait_frames = wait_frames;
    const int timeout = target.client_timeout_ms(game::input_timeout_ms(events, wait_frames));
    req.events = std::move(events);
    const json r = call<proto::method::gameInput>(req, std::nullopt, timeout);
    print_object(r, {
                        {"session_id", text_at(r, "session_id")},
                        {"delivered", text_at(r, "delivered")},
                        {"start_frame", text_at(r, "start_frame")},
                        {"end_frame", text_at(r, "end_frame")},
                        {"warnings", joined(r.value("warnings", json::array()), "; ")},
                    });
}

void send_one(const Target &target, proto::GameInputEvent event) {
    std::vector<proto::GameInputEvent> events;
    events.push_back(std::move(event));
    send_game_input(target, std::move(events), 0);
}

std::string read_local_file(const std::string &path) {
    std::ifstream in(u8path(path), std::ios::binary);
    if (!in)
        throw XoError("cannot read " + path);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void add_key_command(CLI::App *input) {
    struct Args {
        std::string key;
        std::optional<std::string> modifiers;
    };
    auto a = std::make_shared<Args>();
    auto *key = input->add_subcommand("key", "Send a keyboard key.");
    auto target = add_target(key);
    key->add_option("key", a->key, "Key name as Godot spells it: A, Space, Escape, Enter, Left, F1, ...")->required();
    auto mode = add_press_flags(key);
    key->add_option("--mods,--modifiers", a->modifiers, "Comma-separated modifiers: ctrl, shift, alt, meta.");
    key->callback([a, target, mode] {
        proto::GameInputEvent event;
        event.kind = "key";
        event.key = a->key;
        event.modifiers = split_list(a->modifiers);
        mode->apply(event);
        send_one(*target, std::move(event));
    });
}

void add_mouse_commands(CLI::App *input) {
    auto *mouse = input->add_subcommand("mouse", "Mouse motion and buttons.");
    mouse->require_subcommand(1);

    struct MoveArgs {
        std::optional<std::string> to;
        std::optional<std::string> by;
    };
    auto ma = std::make_shared<MoveArgs>();
    auto *move = mouse->add_subcommand(
        "move", "Move the mouse to game window coordinates (--to X,Y) or by a delta (--by DX,DY).");
    auto move_target = add_target(move);
    // An option with one required value takes the next token also when it
    // starts with "-", so "--by -5,3" parses.
    move->add_option("--to", ma->to, "Absolute game window coordinates as one token: X,Y.");
    move->add_option("--by", ma->by, "Delta from the last injected position as one token: DX,DY (negatives allowed).");
    move->callback([ma, move_target] {
        if (ma->to.has_value() == ma->by.has_value())
            throw XoError("Pass exactly one of --to X,Y or --by DX,DY.", exit_code::Usage);
        proto::GameInputEvent event;
        event.kind = "mouse_motion";
        if (ma->to) {
            const auto v = parse_number_list(*ma->to, 2, "--to");
            event.x = v[0];
            event.y = v[1];
        } else {
            const auto v = parse_number_list(*ma->by, 2, "--by");
            event.rel_x = v[0];
            event.rel_y = v[1];
        }
        send_one(*move_target, std::move(event));
    });

    struct ButtonArgs {
        std::string button;
        std::optional<std::string> at;
        bool double_click = false;
        std::optional<std::string> modifiers;
    };
    auto ba = std::make_shared<ButtonArgs>();
    auto *button = mouse->add_subcommand("button", "Press, release, or click a mouse button.");
    auto button_target = add_target(button);
    button->add_option("button", ba->button, "left, right, middle, wheel-up, wheel-down, wheel-left, wheel-right, x1, x2.")
        ->required();
    auto mode = add_press_flags(button, "--click");
    button->add_option("--at", ba->at,
                       "Game window coordinates as one token: X,Y. Defaults to the last injected position or the "
                       "window center.");
    button->add_flag("--double", ba->double_click, "Mark the event as a double click.");
    button->add_option("--mods,--modifiers", ba->modifiers, "Comma-separated modifiers: ctrl, shift, alt, meta.");
    button->callback([ba, button_target, mode] {
        proto::GameInputEvent event;
        event.kind = "mouse_button";
        event.button = ba->button;
        if (ba->at) {
            const auto v = parse_number_list(*ba->at, 2, "--at");
            event.x = v[0];
            event.y = v[1];
        }
        event.double_click = ba->double_click;
        event.modifiers = split_list(ba->modifiers);
        mode->apply(event);
        send_one(*button_target, std::move(event));
    });
}

void add_joy_commands(CLI::App *input) {
    auto *joy = input->add_subcommand("joy", "Gamepad buttons and axes.");
    joy->require_subcommand(1);

    struct ButtonArgs {
        std::int64_t index = 0;
        std::int64_t device = 0;
    };
    auto ba = std::make_shared<ButtonArgs>();
    auto *button = joy->add_subcommand("button", "Press, release, or tap a gamepad button by JoyButton index.");
    auto button_target = add_target(button);
    button->add_option("index", ba->index, "JoyButton index (0 = A/Cross, 1 = B/Circle, ...).")->required();
    auto mode = add_press_flags(button);
    button->add_option("--device", ba->device, "Joypad device id.")->capture_default_str();
    button->callback([ba, button_target, mode] {
        proto::GameInputEvent event;
        event.kind = "joy_button";
        event.joy_button = ba->index;
        event.device = ba->device;
        mode->apply(event);
        send_one(*button_target, std::move(event));
    });

    struct AxisArgs {
        std::int64_t axis = 0;
        double value = 1;
        std::int64_t device = 0;
    };
    auto aa = std::make_shared<AxisArgs>();
    auto *axis = joy->add_subcommand("axis", "Set a gamepad axis by JoyAxis index.");
    auto axis_target = add_target(axis);
    axis->add_option("axis", aa->axis, "JoyAxis index (0 = left X, 1 = left Y, ...).")->required();
    // An option (not a positional) so that negative values parse: --value -1.
    axis->add_option("--value", aa->value, "Axis value from -1 to 1.")->capture_default_str();
    axis->add_option("--device", aa->device, "Joypad device id.")->capture_default_str();
    axis->callback([aa, axis_target] {
        proto::GameInputEvent event;
        event.kind = "joy_axis";
        event.axis = aa->axis;
        event.value = aa->value;
        event.device = aa->device;
        send_one(*axis_target, std::move(event));
    });
}

void add_action_command(CLI::App *input) {
    struct Args {
        std::string action;
        std::optional<double> strength;
    };
    auto a = std::make_shared<Args>();
    auto *action = input->add_subcommand("action", "Press, release, or tap a named InputMap action.");
    auto target = add_target(action);
    action->add_option("action", a->action, "Action name from the project's InputMap.")->required();
    auto mode = add_press_flags(action);
    action->add_option("--strength", a->strength, "Action strength from 0 to 1.");
    action->callback([a, target, mode] {
        proto::GameInputEvent event;
        event.kind = "action";
        event.action = a->action;
        event.strength = a->strength;
        mode->apply(event);
        send_one(*target, std::move(event));
    });
}

void add_sequence_command(CLI::App *input) {
    struct Args {
        std::optional<std::string> file;
        std::optional<std::string> json_text;
        std::int64_t wait_frames = 0;
    };
    auto a = std::make_shared<Args>();
    auto *sequence = input->add_subcommand("sequence", "Play a frame-timed input script.");
    sequence->footer(
        "The script is a JSON array of steps, or {\"steps\": [...], \"wait_frames\": N}. Each step has a `frame` "
        "(relative to the start) and one of `key`, `button`, `joy_button`, `axis`, `action`, or `x`/`y` for motion, "
        "plus `press` (true/false) or `tap`, `modifiers`, `x`/`y`, `device`, `value`, `strength`. Example:\n"
        "[{\"frame\":0,\"action\":\"jump\",\"tap\":true},{\"frame\":10,\"key\":\"Right\",\"press\":true},"
        "{\"frame\":40,\"key\":\"Right\",\"press\":false}]");
    auto target = add_target(sequence);
    sequence->add_option("--file", a->file,
                         "Local JSON file with the steps. Reads stdin when neither --file nor --json is given.");
    sequence->add_option("--json", a->json_text, "Inline JSON with the steps.");
    sequence->add_option("--wait-frames", a->wait_frames, "Frames to wait after the last step before replying.")
        ->capture_default_str();
    sequence->callback([a, target] {
        std::string text;
        if (a->json_text)
            text = *a->json_text;
        else if (a->file)
            text = read_local_file(*a->file);
        else
            text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
        GameInputScript script;
        try {
            script = parse_game_input_script(text);
        } catch (const GameInputScriptError &e) {
            throw XoError(e.what());
        }
        send_game_input(*target, std::move(script.steps), script.wait_frames.value_or(a->wait_frames));
    });
}

void add_input_commands(CLI::App *game) {
    auto *input = game->add_subcommand("input", "Inject input into the running game.");
    input->require_subcommand(1);
    add_key_command(input);
    add_mouse_commands(input);
    add_joy_commands(input);
    add_action_command(input);
    add_sequence_command(input);
    // Set the footer after the subcommands: CLI11 copies it to subcommands that are added later.
    input->footer("Events enter the engine through Input.parse_input_event, so scripts, the GUI, and InputMap "
                  "actions all see them and the game window need not be focused.");
}

} // namespace

void add_game_commands(CLI::App &app) {
    auto *game = app.add_subcommand("game", "Inspect and drive the running game.");
    game->require_subcommand(1);

    auto limit = std::make_shared<std::int64_t>(100);
    auto *console = game->add_subcommand("console", "Show recent game console output.");
    console->add_option("--limit", *limit, "Maximum rows to return.")->capture_default_str();
    console->callback([limit] {
        proto::GameConsoleRequest req;
        req.limit = *limit;
        const json result = call<proto::method::gameConsole>(req);
        print_rows(result.value("entries", json::array()), console_entry_fields);
    });

    auto *status = game->add_subcommand("status", "Report whether the running game's automation helper answers.");
    status->footer("States: stopped, launching, live, missing (running but not answering), at-break.");
    auto status_target = add_target(status);
    status->callback([status_target] {
        const json r = call<proto::method::gameStatus>(status_target->request(), std::nullopt,
                                                       status_target->client_timeout_ms());
        print_object(r, fields_of(r, {"state", "session_id", "pid", "launch_mode", "frame", "paused",
                                      "helper_protocol", "message"}));
    });

    struct TreeArgs {
        std::optional<std::string> root;
        std::int64_t depth = 6;
    };
    auto ta = std::make_shared<TreeArgs>();
    auto *tree = game->add_subcommand("tree", "List the live scene tree of the running game.");
    auto tree_target = add_target(tree);
    tree->add_option("--root", ta->root, "Node path to start from. Defaults to /root.");
    tree->add_option("--depth", ta->depth, "Maximum depth below the root; 0 means unlimited.")->capture_default_str();
    tree->callback([ta, tree_target] {
        proto::GameTreeRequest req;
        req.target = tree_target->request();
        req.root = ta->root;
        req.depth = ta->depth;
        print_game_list(call<proto::method::gameTree>(req, std::nullopt, tree_target->client_timeout_ms()), "nodes",
                        node_fields);
    });

    struct NodeArgs {
        std::string path;
        bool props = false;
    };
    auto na = std::make_shared<NodeArgs>();
    auto *node = game->add_subcommand("node", "Inspect one node in the running game.");
    auto node_target = add_target(node);
    node->add_option("path", na->path, "Node path, such as /root/Main/Player.")->required();
    node->add_flag("--props", na->props, "Include the node's current editor-visible properties.");
    node->callback([na, node_target] {
        proto::GameNodeRequest req;
        req.target = node_target->request();
        req.path = na->path;
        req.props = na->props;
        const json r = call<proto::method::gameNode>(req, std::nullopt, node_target->client_timeout_ms());
        if (options().format() == OutputFormat::Json) {
            print_json(r);
            return;
        }
        const json n = r.value("node", json::object());
        Fields fields = node_fields(n);
        fields.emplace_back("instance_id", text_at(n, "instance_id"));
        fields.emplace_back("groups", joined(r.value("groups", json::array()), ", "));
        fields.emplace_back("property_count", std::to_string(r.value("properties", json::array()).size()));
        print_object(r, fields);
        if (na->props)
            print_rows(r.value("properties", json::array()), property_fields);
    });

    auto *ui = game->add_subcommand("ui", "UI controls of the running game.");
    ui->require_subcommand(1);
    struct UIArgs {
        std::optional<std::string> root;
        bool include_hidden = false;
        bool include_disabled = false;
    };
    auto ua = std::make_shared<UIArgs>();
    auto *ui_list = ui->add_subcommand("list", "List Control nodes with their text, state, and screen rectangle.");
    ui_list->footer("Rectangles and centers use game window coordinates. Pass a center to `xo game input mouse "
                    "button left --at X,Y`.");
    auto ui_target = add_target(ui_list);
    ui_list->add_option("--root", ua->root, "Node path to start from. Defaults to /root.");
    ui_list->add_flag("--include-hidden", ua->include_hidden, "Include controls that are not visible in the tree.");
    ui_list->add_flag("--include-disabled", ua->include_disabled, "Include disabled or non-editable controls.");
    ui_list->callback([ua, ui_target] {
        proto::GameUIListRequest req;
        req.target = ui_target->request();
        req.root = ua->root;
        req.include_hidden = ua->include_hidden;
        req.include_disabled = ua->include_disabled;
        print_game_list(call<proto::method::gameUIList>(req, std::nullopt, ui_target->client_timeout_ms()),
                        "controls", control_fields);
    });

    add_input_commands(game);

    auto all = std::make_shared<bool>(false);
    auto *actions = game->add_subcommand("actions", "Show which InputMap actions are currently pressed in the game.");
    auto actions_target = add_target(actions);
    actions->add_flag("--all", *all, "List every action, not only the pressed ones.");
    actions->callback([all, actions_target] {
        proto::GameActionsRequest req;
        req.target = actions_target->request();
        req.all = *all;
        print_game_list(call<proto::method::gameActions>(req, std::nullopt, actions_target->client_timeout_ms()),
                        "actions", action_fields);
    });

    struct EvalArgs {
        std::optional<std::string> expression;
        std::optional<std::string> file;
    };
    auto ea = std::make_shared<EvalArgs>();
    auto *eval = game->add_subcommand("eval", "Run GDScript inside the running game and return the value.");
    eval->footer("The code runs on the game's main thread with `tree` (SceneTree) and `root` (Window) available. A "
                 "coroutine that uses `await` returns when it completes, bounded by --timeout (default 10 seconds).");
    auto eval_target = add_target(eval);
    eval->add_option("expression", ea->expression, "GDScript expression to evaluate. Mutually exclusive with --file.");
    eval->add_option("--file", ea->file, "Local file with GDScript code; a `func _run():` body or a complete script.");
    eval->callback([ea, eval_target] {
        const bool has_expression = ea->expression && !ea->expression->empty();
        const bool has_file = ea->file && !ea->file->empty();
        if (has_expression == has_file)
            throw XoError("Provide either an expression argument or --file, but not both.", exit_code::Usage);
        proto::GameEvalRequest req;
        req.target = eval_target->request();
        if (has_file) {
            req.mode = "script";
            req.code = read_local_file(*ea->file);
        } else {
            req.mode = "expression";
            req.code = *ea->expression;
        }
        const json r = call<proto::method::gameEval>(req, std::nullopt, eval_target->client_timeout_ms());
        print_object(r, {
                            {"session_id", text_at(r, "session_id")},
                            {"mode", text_at(r, "mode")},
                            {"result", text_at(r, "result")},
                            {"result_type", text_at(r, "result_type")},
                            {"awaited", text_at(r, "awaited")},
                            {"duration_ms", text_at(r, "duration_ms")},
                            {"output", joined(r.value("output", json::array()), "\n")},
                            {"errors", joined(r.value("errors", json::array()), "\n")},
                        });
    });

    struct PerfArgs {
        std::vector<std::string> monitors;
        bool editor = false;
    };
    auto pa = std::make_shared<PerfArgs>();
    auto *perf = game->add_subcommand("perf", "Read Performance monitors from the running game (or the editor).");
    auto perf_target = add_target(perf);
    perf->add_option("--monitor", pa->monitors,
                     "Monitor names (snake_case, e.g. time_fps memory_static) or custom monitor ids. Default: all.");
    perf->add_flag("--editor", pa->editor, "Read the editor process instead of the game.");
    perf->callback([pa, perf_target] {
        proto::GamePerfRequest req;
        req.target = perf_target->request();
        for (const auto &m : pa->monitors) {
            for (auto &name : split_list(m))
                req.monitors.push_back(std::move(name));
        }
        req.editor = pa->editor;
        print_game_list(call<proto::method::gamePerf>(req, std::nullopt, perf_target->client_timeout_ms()),
                        "monitors", perf_fields);
    });

    // game frame
    {
        auto action = std::make_shared<std::string>();
        auto *frame = game->add_subcommand(
            "frame", "Suspend the running game, advance it one process frame, or resume it.");
        auto frame_target = add_target(frame);
        frame->add_option("action", *action, "status, suspend, resume or next.")
            ->check(CLI::IsMember({"status", "suspend", "resume", "next"}))
            ->required();
        frame->callback([action, frame_target] {
            proto::GameFrameRequest req;
            req.target = frame_target->request();
            req.action = *action;
            const json r = call<proto::method::gameFrame>(req, std::nullopt, frame_target->client_timeout_ms());
            print_object(r, {
                                {"action", text_at(r, "action")},
                                {"session_id", text_at(r, "session_id")},
                                {"changed", text_at(r, "changed")},
                                {"verified", text_at(r, "verified")},
                                {"suspended",
                                 text_at(r, "suspended_before") + " -> " + text_at(r, "suspended_after")},
                                {"ticks", text_at(r, "ticks_before") + " -> " + text_at(r, "ticks_after") + " (+" +
                                              text_at(r, "ticks_advanced") + ")"},
                                {"message", text_at(r, "message")},
                            });
        });
    }

    // After the subcommands, so they do not copy it.
    game->footer("Every command except `console` talks to the game through the editor's debug session, so it works "
                 "for embedded, windowed, and remote runs alike. `console` is answered by the game play instance "
                 "itself.");
}

} // namespace xo::cli
