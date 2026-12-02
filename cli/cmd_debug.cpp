// debug verbs (port of CommandsXo/xoCmdDebug.swift).
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

const char *const kSessionHelp = "Debug session id, debugger id, or process id.";
const char *const kThreadHelp = "Thread id to inspect.";

std::string text_at(const json &object, const char *key) {
    return object.is_object() && object.contains(key) ? field_text(object[key]) : "";
}

std::string location_text(const json &loc) {
    if (!loc.is_object())
        return "";
    return field_text(loc.value("file", json(""))) + ":" + field_text(loc.value("line", json(0)));
}

/// Fields of XogotDebugSessionInfo.
Fields session_fields(const json &s) {
    const json destination = s.value("destination", json(nullptr));
    return {
        {"session_id", text_at(s, "session_id")},
        {"debugger_id", text_at(s, "debugger_id")},
        {"pid", text_at(s, "pid")},
        {"name", text_at(s, "name")},
        {"scene_path", text_at(s, "scene_path")},
        {"destination_id", text_at(destination, "id")},
        {"state", text_at(s, "state")},
        {"paused", text_at(s, "paused")},
        {"active", text_at(s, "active")},
        {"thread_count", text_at(s, "thread_count")},
        {"current_thread_id", text_at(s, "current_thread_id")},
        {"current_frame", location_text(s.value("current_frame", json(nullptr)))},
    };
}

/// Fields of XogotDebugVariableEntry. `path` tells nested entries apart,
/// because `name` is only the leaf name.
Fields variable_fields(const json &v) {
    const std::string name = text_at(v, "name");
    const std::string value = text_at(v, "value");
    const bool has_display_name = v.is_object() && v.contains("displayName") && !v["displayName"].is_null();
    const bool has_display_value = v.is_object() && v.contains("displayValue") && !v["displayValue"].is_null();
    return {
        {"kind", text_at(v, "kind")},
        {"name", name},
        {"value", value},
        {"display_name", has_display_name ? text_at(v, "displayName") : name},
        {"display_value", has_display_value ? text_at(v, "displayValue") : value},
        {"path", text_at(v, "path")},
        {"depth", text_at(v, "depth")},
    };
}

/// Fields of XogotDebugCommandResult. `debug eval` replies can also have an
/// `evaluation` entry (xo only); its name and value are added when present.
Fields command_fields(const json &r) {
    const json session = r.value("session", json::object());
    Fields f = {
        {"command", text_at(r, "command")},
        {"accepted", text_at(r, "accepted")},
        {"session_id", text_at(session, "session_id")},
        {"state", text_at(session, "state")},
        {"paused", text_at(session, "paused")},
    };
    const json evaluation = r.value("evaluation", json(nullptr));
    if (evaluation.is_object()) {
        const Fields ev = variable_fields(evaluation);
        f.emplace_back("evaluation_name", ev[3].second);  // display_name
        f.emplace_back("evaluation_value", ev[4].second); // display_value
    }
    return f;
}

Fields breakpoint_fields(const json &b) { return fields_of(b, {"script_path", "line", "enabled"}); }

Fields stack_frame_fields(const json &f) {
    const json loc = f.value("location", json::object());
    return {
        {"frame", text_at(f, "frame")},
        {"file", text_at(loc, "file")},
        {"line", text_at(loc, "line")},
        {"function", text_at(loc, "function")},
    };
}

void print_rows(const json &values, Fields (*fields)(const json &)) {
    std::vector<Fields> rows;
    for (const auto &v : values)
        rows.push_back(fields(v));
    print_list(values, rows);
}

void print_session(const json &result) { print_object(result, session_fields(result)); }

void print_command(const json &result) { print_object(result, command_fields(result)); }

/// Adds `--session` to a command and returns the value holder.
std::shared_ptr<std::optional<std::string>> add_session_option(CLI::App *cmd) {
    auto session = std::make_shared<std::optional<std::string>>();
    cmd->add_option("--session", *session, kSessionHelp);
    return session;
}

/// Adds one execution control verb (stop, pause, resume, step, ...) that
/// takes only `--session` and replies with a DebugCommandResult.
template <class M> void add_control(CLI::App *debug, const char *name, const char *help) {
    auto *cmd = debug->add_subcommand(name, help);
    auto session = add_session_option(cmd);
    cmd->callback([session] {
        proto::DebugSessionTargetRequest req;
        req.session_id = *session;
        print_command(call<M>(req));
    });
}

std::optional<std::int64_t> thread_id(const std::optional<std::uint64_t> &value) {
    if (!value)
        return std::nullopt;
    // The IDL has a signed 64-bit thread id. Godot thread ids fit in it.
    if (*value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw XoError("--thread is too large", exit_code::Usage);
    return static_cast<std::int64_t>(*value);
}

void add_session_commands(CLI::App *debug) {
    auto *session = debug->add_subcommand("session", "Debug session selection and listing.");
    session->require_subcommand(1);

    session->add_subcommand("list", "List debug sessions.")->callback([] {
        const json result = call<proto::method::debugSessionList>({});
        print_rows(result.value("sessions", json::array()), session_fields);
    });

    session->add_subcommand("current", "Show the current debug session.")->callback([] {
        print_session(call<proto::method::debugSessionCurrent>({}));
    });

    auto id = std::make_shared<std::string>();
    auto *select = session->add_subcommand("select", "Select a debug session as the default target.");
    select->add_option("session", *id, kSessionHelp)->required();
    select->callback([id] {
        proto::DebugSessionTargetRequest req;
        req.session_id = *id;
        print_session(call<proto::method::debugSessionSelect>(req));
    });
}

void add_breakpoint_commands(CLI::App *debug) {
    auto *breakpoint = debug->add_subcommand("breakpoint", "Breakpoint commands.");
    breakpoint->require_subcommand(1);

    breakpoint->add_subcommand("list", "List project breakpoints.")->callback([] {
        const json result = call<proto::method::debugBreakpointList>({});
        print_rows(result.value("breakpoints", json::array()), breakpoint_fields);
    });

    struct Args {
        std::string script_path;
        std::int64_t line = 0;
        bool disabled = false;
    };
    auto sa = std::make_shared<Args>();
    auto *set = breakpoint->add_subcommand("set", "Set or update a breakpoint.");
    set->add_option("script-path", sa->script_path, "Script path, such as res://player.gd.")->required();
    set->add_option("line", sa->line, "1-based line number.")->required();
    set->add_flag("--disabled", sa->disabled, "Create the breakpoint disabled.");
    set->callback([sa] {
        proto::DebugBreakpointRequest req;
        req.script_path = sa->script_path;
        req.line = sa->line;
        req.enabled = !sa->disabled;
        const json result = call<proto::method::debugBreakpointSet>(req);
        const json entry = result.value("breakpoint", json::object());
        print_object(entry, breakpoint_fields(entry));
    });

    auto ca = std::make_shared<Args>();
    auto *clear = breakpoint->add_subcommand("clear", "Clear a breakpoint.");
    clear->add_option("script-path", ca->script_path, "Script path, such as res://player.gd.")->required();
    clear->add_option("line", ca->line, "1-based line number.")->required();
    clear->callback([ca] {
        proto::DebugBreakpointRequest req;
        req.script_path = ca->script_path;
        req.line = ca->line;
        req.enabled = false;
        const json result = call<proto::method::debugBreakpointClear>(req);
        const json entry = result.value("breakpoint", json::object());
        print_object(entry, breakpoint_fields(entry));
    });
}

} // namespace

void add_debug_commands(CLI::App &app) {
    auto *debug = app.add_subcommand(
        "debug", "Debug sessions, breakpoints, execution control, stack inspection, and console output.");
    debug->require_subcommand(1);

    add_session_commands(debug);

    struct RunArgs {
        std::optional<std::string> scene, destination, name;
    };
    auto ra = std::make_shared<RunArgs>();
    auto *run = debug->add_subcommand("run", "Run the project and return its debug session when available.");
    run->add_option("--scene", ra->scene, "Scene path to run. Defaults to the project main scene.");
    run->add_option("--destination", ra->destination, "Destination identifier from `xo project destination list`.");
    run->add_option("--name", ra->name, "Optional user-facing session name.");
    run->callback([ra] {
        proto::DebugRunRequest req;
        req.scene = ra->scene;
        req.destination = ra->destination;
        req.name = ra->name;
        const json r = call<proto::method::debugRun>(req);
        const json destination = r.value("destination", json::object());
        const json session = r.value("session", json(nullptr));
        print_object(r, {
                            {"scene_path", text_at(r, "scene_path")},
                            {"destination_id", text_at(destination, "id")},
                            {"destination_name", text_at(destination, "name")},
                            {"is_playing", text_at(r, "is_playing")},
                            {"session_id", text_at(session, "session_id")},
                            {"state", text_at(session, "state")},
                            {"pid", text_at(session, "pid")},
                        });
    });

    add_control<proto::method::debugStop>(debug, "stop", "Stop a debug session.");

    auto *status = debug->add_subcommand("status", "Show debug session status.");
    auto status_session = add_session_option(status);
    status->callback([status_session] {
        proto::DebugSessionTargetRequest req;
        req.session_id = *status_session;
        print_session(call<proto::method::debugStatus>(req));
    });

    add_control<proto::method::debugPause>(debug, "pause", "Pause a running debug session.");
    add_control<proto::method::debugResume>(debug, "resume", "Resume a paused debug session.");
    add_control<proto::method::debugStep>(debug, "step", "Step over in a paused debug session.");
    add_control<proto::method::debugStepInto>(debug, "step-into", "Step into in a paused debug session.");
    // Fails where the session's backend has no step-out (Godot's script debugger).
    add_control<proto::method::debugStepOut>(debug, "step-out",
                                             "Run to the end of the current frame and stop in the caller.");

    add_breakpoint_commands(debug);

    struct StackArgs {
        std::optional<std::string> session;
        std::optional<std::uint64_t> thread;
        std::optional<std::int64_t> frame;
    };
    auto sa = std::make_shared<StackArgs>();
    auto *stack = debug->add_subcommand("stack", "Show threads and the current stack trace.");
    stack->add_option("--session", sa->session, kSessionHelp);
    stack->add_option("--thread", sa->thread, kThreadHelp);
    stack->callback([sa] {
        proto::DebugStackRequest req;
        req.session_id = sa->session;
        req.thread_id = thread_id(sa->thread);
        const json result = call<proto::method::debugStack>(req);
        print_rows(result.value("frames", json::array()), stack_frame_fields);
    });

    auto *frame = debug->add_subcommand("frame", "Stack frame commands.");
    frame->require_subcommand(1);
    auto va = std::make_shared<StackArgs>();
    auto *vars = frame->add_subcommand("vars", "Show variables for a stack frame.");
    vars->add_option("--session", va->session, kSessionHelp);
    vars->add_option("--thread", va->thread, kThreadHelp);
    vars->add_option("--frame", va->frame, "Stack frame index.");
    vars->callback([va] {
        proto::DebugFrameVarsRequest req;
        req.session_id = va->session;
        req.thread_id = thread_id(va->thread);
        req.frame = va->frame;
        const json result = call<proto::method::debugFrameVars>(req);
        print_rows(result.value("variables", json::array()), variable_fields);
    });

    struct EvalArgs {
        std::string expression;
        std::optional<std::string> session;
    };
    auto ea = std::make_shared<EvalArgs>();
    auto *eval = debug->add_subcommand("eval", "Evaluate an expression in the current paused stack frame.");
    eval->add_option("expression", ea->expression, "Expression to evaluate.")->required();
    eval->add_option("--session", ea->session, kSessionHelp);
    eval->callback([ea] {
        proto::DebugEvalRequest req;
        req.session_id = ea->session;
        req.expression = ea->expression;
        print_command(call<proto::method::debugEval>(req));
    });

    struct ConsoleArgs {
        std::optional<std::string> session;
        std::int64_t limit = 100;
    };
    auto co = std::make_shared<ConsoleArgs>();
    auto *console = debug->add_subcommand("console", "Show recent editor Output panel log lines.");
    console->footer("This reads the editor's Output panel, not a debug session, so it works with nothing running. "
                    "--session only labels the reply; it does not select a different log. `xo editor output` is "
                    "the same command under a clearer name.");
    console->add_option("--session", co->session, "Debug session id, debugger id, or process id. Labels the reply only.");
    console->add_option("--limit", co->limit, "Maximum rows to return.")->capture_default_str();
    console->callback([co] {
        proto::DebugConsoleRequest req;
        req.session_id = co->session;
        req.limit = co->limit;
        const json result = call<proto::method::debugConsole>(req);
        print_rows(result.value("entries", json::array()), console_entry_fields);
    });

    auto err_limit = std::make_shared<std::optional<std::int64_t>>();
    auto *errors = debug->add_subcommand("errors", "Show recent errors and warnings from the editor Output panel.");
    errors->footer("The errors and warnings of `xo debug console`, split apart and grouped by identical message. "
                   "Like that command it reads the editor's Output panel and needs no debug session.");
    errors->add_option("--limit", *err_limit,
                       "Show at most this many of the most recent errors and of the most recent warnings.");
    errors->callback([err_limit] {
        const json result = call<proto::method::debugErrors>({});
        auto tail = [&](const json &arr) {
            if (!arr.is_array() || !err_limit->has_value())
                return arr;
            const auto keep = static_cast<std::size_t>(std::max<std::int64_t>(0, **err_limit));
            if (arr.size() <= keep)
                return arr;
            json out = json::array();
            for (std::size_t i = arr.size() - keep; i < arr.size(); ++i)
                out.push_back(arr[i]);
            return out;
        };
        const json errs = tail(result.value("errors", json::array()));
        const json warns = tail(result.value("warnings", json::array()));
        if (options().format() == OutputFormat::Json) {
            json out = {{"errors", errs}, {"warnings", warns}};
            for (const char *key : {"total_errors", "total_warnings", "omitted_groups"}) {
                if (result.contains(key))
                    out[key] = result[key];
            }
            print_json(out);
            return;
        }
        json entries = errs;
        for (const auto &w : warns)
            entries.push_back(w);
        print_rows(entries, console_entry_fields);
        if (result.contains("total_errors") || result.contains("total_warnings") ||
            result.contains("omitted_groups")) {
            const std::int64_t total_errors = result.value("total_errors", static_cast<std::int64_t>(errs.size()));
            const std::int64_t total_warnings =
                result.value("total_warnings", static_cast<std::int64_t>(warns.size()));
            const std::int64_t omitted = result.value("omitted_groups", std::int64_t(0));
            std::cout << "Total: " << total_errors << " error(s), " << total_warnings << " warning(s)";
            if (omitted > 0)
                std::cout << ", " << omitted << " group(s) omitted";
            std::cout << "\n";
        }
    });
}

} // namespace xo::cli
