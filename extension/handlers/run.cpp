// project run/stop/destination and debug * (port of runProject, stopProject
// and the debug* cases in Xogot/Mac/XogotRemoteControl.swift).
//
// The game runs as a separate process that the editor starts, the same as
// the Run buttons. XoDebuggerPlugin follows its debug session.
#include <algorithm>

#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_settings.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/code_edit.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_uid.hpp>
#include <godot_cpp/classes/script.hpp>
#include <godot_cpp/classes/script_editor.hpp>
#include <godot_cpp/classes/script_editor_base.hpp>
#include <godot_cpp/classes/time.hpp>

#include "../breakpoints.hpp"
#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

void wait_until(XoEditorPlugin &plugin, const Reply &reply, std::uint64_t timeout_ms, std::function<bool()> ready,
                std::function<json()> finish) {
    auto complete = [reply, finish] {
        try {
            reply.ok(finish());
        } catch (const RpcError &e) {
            reply.fail(e.code(), e.what(), e.data());
        } catch (const std::exception &e) {
            reply.fail(err::Internal, e.what());
        }
    };
    if (ready()) {
        complete();
        return;
    }
    const std::uint64_t deadline = Time::get_singleton()->get_ticks_msec() + timeout_ms;
    plugin.dispatcher().add_poller([ready, complete, deadline] {
        if (!ready() && Time::get_singleton()->get_ticks_msec() < deadline)
            return false;
        complete();
        return true;
    });
}

namespace {

std::uint64_t now_msec() { return Time::get_singleton()->get_ticks_msec(); }

proto::ProjectDestinationInfo local_destination() {
    proto::ProjectDestinationInfo d;
    d.id = "editor";
    d.name = "Local Editor";
    d.kind = "local_editor";
    d.selected = true;
    d.available = true;
    d.detail = "Run as a separate game process that the editor debugs";
    d.inspection = {"debugger", "screenshot", "eval", "input", "tree"};
    d.automation = "always";
    return d;
}

proto::ProjectDestinationInfo resolve_destination(const std::optional<std::string> &raw) {
    const std::string id = trim(raw.value_or(""));
    if (id.empty() || id == "editor" || id == "local")
        return local_destination();
    fail("Unknown destination: " + id + "; run `xo project destination list`");
}

void validate_scene(const std::string &path) {
    if (!FileAccess::file_exists(to_godot(path)))
        fail("Scene file does not exist: " + path);
    EditorFileSystem *fs = EditorInterface::get_singleton()->get_resource_filesystem();
    const String type = fs != nullptr ? fs->get_file_type(to_godot(path)) : String();
    if (!type.is_empty() && type != String("PackedScene"))
        fail("Scene is not a PackedScene: " + path);
}

/// The requested scene, or the main scene of the project.
std::string runnable_scene(const std::optional<std::string> &requested, bool &is_main) {
    is_main = false;
    const std::string wanted = trim(requested.value_or(""));
    if (!wanted.empty()) {
        const std::string path = res_path(wanted);
        validate_scene(path);
        return path;
    }
    std::string main = to_std(String(ProjectSettings::get_singleton()->get_setting("application/run/main_scene", "")));
    if (main.empty())
        fail("There is no main scene defined.");
    if (main.rfind("uid://", 0) == 0) {
        ResourceUID *uids = ResourceUID::get_singleton();
        const int64_t id = uids->text_to_id(to_godot(main));
        if (uids->has_id(id))
            main = to_std(uids->get_id_path(id));
    }
    validate_scene(main);
    is_main = true;
    return main;
}

/// The Main Run Args field of the Run Instances dialog. Godot reads the game
/// arguments from it when it starts the game.
LineEdit *main_run_args_field() {
    TypedArray<Node> dialogs =
        EditorInterface::get_singleton()->get_base_control()->find_children("*", "RunInstancesDialog", true, false);
    if (dialogs.is_empty())
        return nullptr;
    Node *dialog = Object::cast_to<Node>(dialogs[0]);
    TypedArray<Node> edits = dialog->find_children("*", "LineEdit", true, false);
    const String current = ProjectSettings::get_singleton()->get_setting("editor/run/main_run_args", "");
    for (int64_t i = 0; i < edits.size(); ++i) {
        auto *edit = Object::cast_to<LineEdit>(edits[i]);
        if (edit != nullptr && edit->get_text() == current)
            return edit;
    }
    return nullptr;
}

/// Starts the game. A headless editor starts a headless game: Godot does not
/// do this by itself, so "--headless" goes into the run arguments while the
/// game starts, then the old arguments come back.
void start_game(const XoEditorPlugin &plugin, const std::string &scene, bool is_main, bool no_save) {
    EditorInterface *ei = EditorInterface::get_singleton();
    Ref<EditorSettings> settings = ei->get_editor_settings();
    const char *kSaveBeforeRunning = "run/auto_save/save_before_running";
    const Variant saved_autosave = settings->get_setting(kSaveBeforeRunning);
    if (no_save)
        settings->set_setting(kSaveBeforeRunning, false);

    ProjectSettings *ps = ProjectSettings::get_singleton();
    const String saved_args = ps->get_setting("editor/run/main_run_args", "");
    LineEdit *args_field = nullptr;
    if (plugin.descriptor().headless && !saved_args.contains("--headless")) {
        const String args = saved_args.is_empty() ? String("--headless") : saved_args + String(" --headless");
        args_field = main_run_args_field();
        if (args_field != nullptr)
            args_field->set_text(args);
        ps->set_setting("editor/run/main_run_args", args);
    }

    if (is_main)
        ei->play_main_scene();
    else
        ei->play_custom_scene(to_godot(scene));

    if (args_field != nullptr)
        args_field->set_text(saved_args);
    if (ps->get_setting("editor/run/main_run_args", "") != Variant(saved_args))
        ps->set_setting("editor/run/main_run_args", saved_args);
    if (no_save)
        settings->set_setting(kSaveBeforeRunning, saved_autosave);
}

// ---------------------------------------------------------------------------
// Breakpoints (see breakpoints.hpp). The list also shows the breakpoints of
// the script editor gutter, because Godot passes those to the game too.

std::string breakpoint_path(const std::string &raw) {
    const std::string path = trim(raw);
    if (path.empty())
        fail("script_path may not be empty");
    if (path.rfind("res://", 0) != 0)
        fail("script_path must be a res:// path");
    return path;
}

/// The breakpoints in the gutter of the built-in script editor: "path:line".
std::vector<proto::DebugBreakpointEntry> gutter_breakpoints() {
    std::vector<proto::DebugBreakpointEntry> out;
    ScriptEditor *editor = EditorInterface::get_singleton()->get_script_editor();
    const PackedStringArray active = editor != nullptr ? editor->get_breakpoints() : PackedStringArray();
    for (int64_t i = 0; i < active.size(); ++i) {
        const std::string item = to_std(active[i]);
        const auto colon = item.rfind(':');
        if (colon != std::string::npos)
            out.push_back({item.substr(0, colon), std::atoll(item.c_str() + colon + 1), true});
    }
    return out;
}

/// The CodeEdit of a script that is open in the built-in script editor.
CodeEdit *open_code_edit(const std::string &path) {
    ScriptEditor *editor = EditorInterface::get_singleton()->get_script_editor();
    if (editor == nullptr)
        return nullptr;
    const TypedArray<ScriptEditorBase> open = editor->get_open_script_editors();
    for (int64_t i = 0; i < open.size(); ++i) {
        auto *se = Object::cast_to<ScriptEditorBase>(open[i]);
        if (se == nullptr)
            continue;
        Ref<Resource> edited = se->call("get_edited_resource");
        if (edited.is_valid() && to_std(edited->get_path()) == path)
            return Object::cast_to<CodeEdit>(se->get_base_editor());
    }
    return nullptr;
}

std::vector<proto::DebugBreakpointEntry> list_breakpoints() {
    std::vector<proto::DebugBreakpointEntry> out;
    for (const auto &e : breakpoints::load())
        out.push_back({e.path, e.line, e.enabled});
    for (const auto &g : gutter_breakpoints()) {
        const bool known = std::any_of(out.begin(), out.end(), [&](const auto &e) {
            return e.enabled && e.script_path == g.script_path && e.line == g.line;
        });
        if (!known)
            out.push_back(g);
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        if (a.script_path != b.script_path) {
            return std::lexicographical_compare(a.script_path.begin(), a.script_path.end(), b.script_path.begin(),
                                                b.script_path.end(), [](char x, char y) {
                                                    return std::tolower(static_cast<unsigned char>(x)) <
                                                           std::tolower(static_cast<unsigned char>(y));
                                                });
        }
        return a.line < b.line;
    });
    return out;
}

proto::DebugBreakpointResult change_breakpoint(XoDebuggerPlugin &dbg, const proto::DebugBreakpointRequest &req,
                                               bool clear) {
    const std::string path = breakpoint_path(req.script_path);
    if (req.line < 1)
        fail("line must be 1 or greater");
    const bool enable = !clear && req.enabled;
    if (!clear && !FileAccess::file_exists(to_godot(path)))
        fail("Script file does not exist: " + path);

    auto entries = breakpoints::load();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const auto &e) { return e.path == path && e.line == req.line; }),
                  entries.end());
    if (!clear)
        entries.push_back({path, req.line, enable});
    breakpoints::save(entries);

    if (clear) {
        // A breakpoint from the gutter goes away in the gutter too.
        const auto gutter = gutter_breakpoints();
        const bool in_gutter = std::any_of(gutter.begin(), gutter.end(), [&](const auto &g) {
            return g.script_path == path && g.line == req.line;
        });
        if (in_gutter) {
            CodeEdit *code = open_code_edit(path);
            if (code == nullptr)
                fail("The breakpoint at " + path + ":" + std::to_string(req.line) +
                     " is in the script editor, and the script is not open there; remove it in the editor");
            code->set_line_as_breakpoint(static_cast<int32_t>(req.line - 1), false);
        }
    }
    dbg.set_breakpoint(path, req.line, enable);

    proto::DebugBreakpointResult result;
    result.breakpoint = {path, req.line, enable};
    return result;
}

// ---------------------------------------------------------------------------
// Debug sessions

proto::DebugThreadEntry thread_entry(const DebugThread &t) {
    proto::DebugThreadEntry e;
    e.id = t.id;
    e.name = "Thread " + std::to_string(t.id);
    e.error = t.error;
    e.can_debug = t.can_debug;
    e.has_stack_dump = t.has_stack_dump;
    return e;
}

void require_thread(const DebugSessionState &s, const std::optional<std::int64_t> &thread) {
    if (thread && s.threads.count(*thread) == 0)
        fail("Unknown debug thread: " + std::to_string(*thread));
}

void require_paused(const XoDebuggerPlugin &dbg, const DebugSessionState &s) {
    if (!s.active)
        throw RpcError(err::NoGameSession, "Debug session '" + dbg.session_id(s.id) + "' is not running");
    if (!s.breaked)
        fail("Debug session '" + dbg.session_id(s.id) + "' is not paused");
}

bool vars_complete(const DebugSessionState &s) {
    return s.vars_expected >= 0 && static_cast<std::int64_t>(s.vars.size()) >= s.vars_expected;
}

/// A command that the game runs at a break: step, next, out. The reply waits
/// until the game breaks again (a new stack), stops, or runs on.
void step_command(XoEditorPlugin *p, const proto::DebugSessionTargetRequest &req, const Reply &reply,
                  const std::string &command, const std::string &message) {
    XoDebuggerPlugin *dbg = &p->debugger();
    DebugSessionState &s = dbg->resolve(req.session_id);
    require_paused(*dbg, s);
    const int id = s.id;
    const std::uint64_t serial = s.stack_serial;
    dbg->send(s, message);
    wait_until(
        *p, reply, 2000,
        [dbg, id, serial] {
            const DebugSessionState *now = dbg->session(id);
            return now == nullptr || !now->active || now->stack_serial != serial;
        },
        [dbg, id, command] {
            proto::DebugCommandResult result;
            result.session = dbg->info(*dbg->session(id));
            result.command = command;
            result.accepted = true;
            return json(result);
        });
}

} // namespace

void register_run_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    XoEditorPlugin *p = &plugin;

    d.on<proto::method::projectDestinationList>([](const proto::Empty &) {
        proto::ProjectDestinationListResult result;
        result.destinations.push_back(local_destination());
        return result;
    });

    d.on<proto::method::projectRun>([p](const proto::ProjectRunRequest &req) {
        const proto::ProjectDestinationInfo destination = resolve_destination(req.destination);
        bool is_main = false;
        const std::string scene = runnable_scene(req.scene, is_main);
        start_game(*p, scene, is_main, req.no_save.value_or(false));
        proto::ProjectRunResult result;
        result.scene_path = scene;
        result.destination = destination;
        result.is_playing = EditorInterface::get_singleton()->is_playing_scene();
        return result;
    });

    d.on<proto::method::projectStop>([](const proto::Empty &) {
        EditorInterface *ei = EditorInterface::get_singleton();
        proto::ProjectStopResult result;
        result.stopped = ei->is_playing_scene();
        if (result.stopped)
            ei->stop_playing_scene();
        return result;
    });

    // -- sessions

    d.on<proto::method::debugSessionList>([p](const proto::Empty &) {
        proto::DebugSessionListResult result;
        for (const DebugSessionState *s : p->debugger().sessions())
            result.sessions.push_back(p->debugger().info(*s));
        return result;
    });

    d.on<proto::method::debugSessionCurrent>(
        [p](const proto::Empty &) { return p->debugger().info(p->debugger().resolve(std::nullopt)); });

    d.on<proto::method::debugSessionSelect>([p](const proto::DebugSessionTargetRequest &req) {
        XoDebuggerPlugin *dbg = &p->debugger();
        if (!req.session_id || trim(*req.session_id).empty())
            fail("session_id may not be empty");
        DebugSessionState &s = dbg->find(*req.session_id);
        dbg->select(s.id);
        return dbg->info(s);
    });

    d.on<proto::method::debugStatus>(
        [p](const proto::DebugSessionTargetRequest &req) { return p->debugger().info(p->debugger().resolve(req.session_id)); });

    d.on_async<proto::method::debugRun>([p](const proto::DebugRunRequest &req, const Reply &reply) {
        XoDebuggerPlugin *dbg = &p->debugger();
        std::map<int, std::uint64_t> before;
        for (const DebugSessionState *s : dbg->sessions())
            before[s->id] = s->started_msec;
        const proto::ProjectDestinationInfo destination = resolve_destination(req.destination);
        bool is_main = false;
        const std::string scene = runnable_scene(req.scene, is_main);
        start_game(*p, scene, is_main, false);
        const std::optional<std::string> name =
            req.name && !trim(*req.name).empty() ? std::optional<std::string>(trim(*req.name)) : std::nullopt;

        // Wait for the game to connect: a session that starts after the run.
        auto new_session = [dbg, before]() -> DebugSessionState * {
            for (const DebugSessionState *s : dbg->sessions()) {
                auto it = before.find(s->id);
                if (s->active && (it == before.end() || it->second != s->started_msec))
                    return dbg->session(s->id);
            }
            return nullptr;
        };
        wait_until(
            *p, reply, 3000, [new_session] { return new_session() != nullptr; },
            [dbg, new_session, scene, destination, name] {
                proto::DebugRunResult result;
                result.scene_path = scene;
                result.destination = destination;
                result.is_playing = EditorInterface::get_singleton()->is_playing_scene();
                if (DebugSessionState *s = new_session()) {
                    s->name = name;
                    s->scene_path = scene;
                    s->destination = destination;
                    dbg->select(s->id);
                    result.session = dbg->info(*s);
                }
                return json(result);
            });
    });

    // -- execution control

    d.on<proto::method::debugStop>([p](const proto::DebugSessionTargetRequest &req) {
        XoDebuggerPlugin *dbg = &p->debugger();
        DebugSessionState &s = dbg->resolve(req.session_id);
        // The editor stops every game it runs; there is no API to stop one session.
        EditorInterface::get_singleton()->stop_playing_scene();
        proto::DebugCommandResult result;
        result.session = dbg->info(s);
        result.command = "stop";
        result.accepted = true;
        return result;
    });

    d.on_async<proto::method::debugPause>([p](const proto::DebugSessionTargetRequest &req, const Reply &reply) {
        XoDebuggerPlugin *dbg = &p->debugger();
        DebugSessionState &s = dbg->resolve(req.session_id);
        if (!s.active)
            throw RpcError(err::NoGameSession, "Debug session '" + dbg->session_id(s.id) + "' is not running");
        const int id = s.id;
        if (!s.breaked)
            dbg->send(s, "break");
        // The game breaks at the next line of script that runs. A game that
        // runs no script each frame does not break.
        wait_until(
            *p, reply, 1000, [dbg, id] { return dbg->session(id)->breaked || !dbg->session(id)->active; },
            [dbg, id] {
                proto::DebugCommandResult result;
                result.session = dbg->info(*dbg->session(id));
                result.command = "pause";
                result.accepted = true;
                return json(result);
            });
    });

    d.on_async<proto::method::debugResume>([p](const proto::DebugSessionTargetRequest &req, const Reply &reply) {
        XoDebuggerPlugin *dbg = &p->debugger();
        DebugSessionState &s = dbg->resolve(req.session_id);
        require_paused(*dbg, s);
        const int id = s.id;
        dbg->send(s, "continue");
        // Reply when the game runs again, so the state in the reply is "running".
        wait_until(
            *p, reply, 1000, [dbg, id] { return !dbg->session(id)->breaked; },
            [dbg, id] {
                proto::DebugCommandResult result;
                result.session = dbg->info(*dbg->session(id));
                result.command = "resume";
                result.accepted = true;
                return json(result);
            });
    });

    d.on_async<proto::method::debugStep>([p](const proto::DebugSessionTargetRequest &req, const Reply &reply) {
        step_command(p, req, reply, "step", "next");
    });
    d.on_async<proto::method::debugStepInto>([p](const proto::DebugSessionTargetRequest &req, const Reply &reply) {
        step_command(p, req, reply, "step-into", "step");
    });
    d.on_async<proto::method::debugStepOut>([p](const proto::DebugSessionTargetRequest &req, const Reply &reply) {
        step_command(p, req, reply, "step-out", "out");
    });

    // -- breakpoints

    d.on<proto::method::debugBreakpointSet>(
        [p](const proto::DebugBreakpointRequest &req) { return change_breakpoint(p->debugger(), req, false); });
    d.on<proto::method::debugBreakpointClear>(
        [p](const proto::DebugBreakpointRequest &req) { return change_breakpoint(p->debugger(), req, true); });
    d.on<proto::method::debugBreakpointList>([](const proto::Empty &) {
        proto::DebugBreakpointListResult result;
        result.breakpoints = list_breakpoints();
        return result;
    });

    // -- stack and variables

    d.on_async<proto::method::debugStack>([p](const proto::DebugStackRequest &req, const Reply &reply) {
        XoDebuggerPlugin *dbg = &p->debugger();
        DebugSessionState &s = dbg->resolve(req.session_id);
        require_thread(s, req.thread_id);
        if (req.thread_id)
            s.current_thread = *req.thread_id;
        const int id = s.id;
        const std::optional<std::int64_t> thread = req.thread_id;
        // The debugger panel asks for the stack when the game breaks. It can
        // still be on its way.
        // A break outside of a script (a pause between frames) has no stack.
        bool has_stack = false;
        for (const auto &entry : s.threads)
            has_stack = has_stack || entry.second.has_stack_dump;
        if (s.active && s.breaked && s.stack.empty() && has_stack)
            dbg->send(s, "get_stack_dump");
        const bool wait = s.active && s.breaked && s.stack.empty() && has_stack;
        wait_until(
            *p, reply, wait ? 2000 : 0,
            [dbg, id, wait] {
                const DebugSessionState *now = dbg->session(id);
                return !wait || !now->active || !now->breaked || !now->stack.empty();
            },
            [dbg, id, thread] {
                const DebugSessionState &now = *dbg->session(id);
                proto::DebugStackResult result;
                result.session_id = dbg->session_id(now.id);
                result.thread_id = thread ? thread : now.current_thread;
                for (const auto &entry : now.threads)
                    result.threads.push_back(thread_entry(entry.second));
                result.frames = now.stack;
                return json(result);
            });
    });

    d.on_async<proto::method::debugFrameVars>([p](const proto::DebugFrameVarsRequest &req, const Reply &reply) {
        XoDebuggerPlugin *dbg = &p->debugger();
        DebugSessionState &s = dbg->resolve(req.session_id);
        require_thread(s, req.thread_id);
        if (req.thread_id)
            s.current_thread = *req.thread_id;
        const int id = s.id;
        std::uint64_t serial = s.vars_serial;
        bool wait = false;
        if (req.frame) {
            if (*req.frame < 0 || *req.frame >= static_cast<std::int64_t>(s.stack.size()))
                fail("Unknown stack frame: " + std::to_string(*req.frame));
            if (s.current_frame != req.frame || !vars_complete(s)) {
                dbg->request_frame_vars(s, *req.frame);
                wait = true;
            }
        } else if (s.active && s.breaked && !vars_complete(s)) {
            // The list for the current frame is still on its way.
            if (!s.requested_frame && !s.stack.empty())
                dbg->request_frame_vars(s, 0);
            wait = true;
        }
        wait_until(
            *p, reply, wait ? 2000 : 0,
            [dbg, id, serial, wait] {
                const DebugSessionState *now = dbg->session(id);
                return !wait || !now->active || !now->breaked || now->vars_serial != serial;
            },
            [dbg, id, req] {
                const DebugSessionState &now = *dbg->session(id);
                proto::DebugFrameVarsResult result;
                result.session_id = dbg->session_id(now.id);
                result.thread_id = req.thread_id ? req.thread_id : now.current_thread;
                result.frame = req.frame ? req.frame : now.current_frame;
                if (now.breaked) {
                    result.variables = now.vars;
                    result.variables.insert(result.variables.end(), now.evals.begin(), now.evals.end());
                }
                return json(result);
            });
    });

    d.on_async<proto::method::debugEval>([p](const proto::DebugEvalRequest &req, const Reply &reply) {
        XoDebuggerPlugin *dbg = &p->debugger();
        const std::string expression = trim(req.expression);
        if (expression.empty())
            fail("expression may not be empty");
        DebugSessionState &s = dbg->resolve(req.session_id);
        if (!s.active || !s.breaked || s.stack.empty())
            fail("Evaluation requires a paused debug session with a selected stack frame");
        const int id = s.id;
        const std::uint64_t serial = s.eval_serial;
        Array data;
        data.push_back(to_godot(expression));
        data.push_back(s.current_frame.value_or(0));
        dbg->send(s, "evaluate", data);
        wait_until(
            *p, reply, 3000,
            [dbg, id, serial] {
                const DebugSessionState *now = dbg->session(id);
                return !now->active || now->eval_serial != serial;
            },
            [dbg, id, serial] {
                const DebugSessionState &now = *dbg->session(id);
                proto::DebugCommandResult result;
                result.session = dbg->info(now);
                result.command = "eval";
                result.accepted = true;
                if (now.eval_serial != serial && !now.evals.empty())
                    result.evaluation = now.evals.back();
                return json(result);
            });
    });

    d.on<proto::method::debugErrors>([](const proto::Empty &) {
        proto::DebugErrorsResult result;
        std::vector<LogEntry> log = output_log_entries();
        // On 4.4 the Output panel does not have the game's errors (they go
        // to the Debugger), but the capture keeps the game output.
        if (!LogCapture::get().available()) {
            for (const LogEntry &e : LogCapture::get().since(0))
                log.push_back(e);
        }
        auto group_entries = [](const std::vector<proto::DebugConsoleEntry> &raw, std::int64_t &omitted) {
            constexpr std::size_t kMaxGroups = 100;
            struct Group {
                proto::DebugConsoleEntry entry;
                std::size_t last_order = 0;
            };
            std::map<std::string, std::size_t> by_key;
            std::vector<Group> groups;
            for (std::size_t i = 0; i < raw.size(); ++i) {
                const auto &e = raw[i];
                std::string key = e.kind + "\n" + e.message;
                if (e.location)
                    key += "\n" + e.location->file + ":" + std::to_string(e.location->line);
                if (auto it = by_key.find(key); it != by_key.end()) {
                    Group &g = groups[it->second];
                    g.entry.count = g.entry.count.value_or(1) + 1;
                    g.entry.last_date = e.date;
                    g.last_order = i;
                } else {
                    by_key[key] = groups.size();
                    proto::DebugConsoleEntry copy = e;
                    copy.count = 1;
                    copy.last_date = e.date;
                    groups.push_back({std::move(copy), i});
                }
            }
            std::sort(groups.begin(), groups.end(),
                      [](const Group &a, const Group &b) { return a.last_order < b.last_order; });
            std::vector<proto::DebugConsoleEntry> out;
            std::size_t start = 0;
            if (groups.size() > kMaxGroups) {
                start = groups.size() - kMaxGroups;
                omitted += static_cast<std::int64_t>(start);
            }
            for (std::size_t i = start; i < groups.size(); ++i)
                out.push_back(std::move(groups[i].entry));
            return out;
        };
        std::vector<proto::DebugConsoleEntry> raw_errors, raw_warnings;
        for (const LogEntry &e : log) {
            proto::DebugConsoleEntry entry = output_console_entry(e);
            if (entry.kind == "error" && !entry.is_warning)
                raw_errors.push_back(std::move(entry));
            else if (entry.kind == "warning" || entry.is_warning)
                raw_warnings.push_back(std::move(entry));
        }
        std::int64_t omitted = 0;
        result.total_errors = static_cast<std::int64_t>(raw_errors.size());
        result.total_warnings = static_cast<std::int64_t>(raw_warnings.size());
        result.errors = group_entries(raw_errors, omitted);
        result.warnings = group_entries(raw_warnings, omitted);
        if (omitted > 0)
            result.omitted_groups = omitted;
        return result;
    });
}

} // namespace xo
