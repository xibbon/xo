// game * (port of the game* cases and the "Game automation" section of
// Xogot/Mac/XogotRemoteControl.swift). Each request goes to XoGameAgent in
// the game process through the debug session.
#include <algorithm>

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/gd_script.hpp>
#include <godot_cpp/classes/time.hpp>

#include "../editor_util.hpp"
#include "../game_automation.hpp"
#include "game_input.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

void wait_until(XoEditorPlugin &plugin, const Reply &reply, std::uint64_t timeout_ms, std::function<bool()> ready,
                std::function<json()> finish);

namespace {

constexpr std::int64_t kDefaultAutomationTimeoutMs = 10000;
constexpr const char *kPausedAtBreak =
    "the game is paused at a breakpoint; run `xo debug errors`, then `xo debug resume`";

bool g_game_frame_busy = false;

struct FrameBusyGuard {
    bool active = false;
    FrameBusyGuard() {
        if (g_game_frame_busy)
            fail("busy: another frame command is running; retry when it finishes");
        g_game_frame_busy = true;
        active = true;
    }
    ~FrameBusyGuard() {
        if (active)
            g_game_frame_busy = false;
    }
    FrameBusyGuard(const FrameBusyGuard &) = delete;
    FrameBusyGuard &operator=(const FrameBusyGuard &) = delete;
};

proto::GameFrameResult make_frame_result(const std::string &action, const std::string &session_id, bool changed,
                                         bool verified, const game::FrameStatus &before, const game::FrameStatus &after,
                                         const std::optional<std::string> &message = std::nullopt) {
    proto::GameFrameResult r;
    r.action = action;
    r.session_id = session_id;
    r.changed = changed;
    r.verified = verified;
    r.suspended_before = before.suspended;
    r.suspended_after = after.suspended;
    r.ticks_before = before.process_ticks;
    r.ticks_after = after.process_ticks;
    r.ticks_advanced = after.process_ticks - before.process_ticks;
    r.message = message;
    return r;
}

bool is_playing() { return EditorInterface::get_singleton()->is_playing_scene(); }

std::int64_t automation_timeout(const proto::GameTargetRequest &target,
                                std::int64_t fallback = kDefaultAutomationTimeoutMs) {
    if (target.timeout_ms && *target.timeout_ms > 0)
        return std::min<std::int64_t>(*target.timeout_ms, 86400000);
    return fallback;
}

/// The session of the running game. Fails when no game runs or it has not
/// connected yet.
DebugSessionState &automation_session(XoEditorPlugin *p, const proto::GameTargetRequest &target) {
    if (!is_playing())
        throw RpcError(err::NoGameSession, "No game is running; start one with `xo project run`");
    DebugSessionState &s = p->debugger().resolve(target.session_id);
    if (!s.active || s.pid == 0)
        throw RpcError(err::NoGameSession, "The game has not connected yet; check `xo game status`");
    return s;
}

/// Sends one op to the game and replies with its payload, with session_id set.
void forward(XoEditorPlugin *p, DebugSessionState &s, const std::string &op, const json &params,
             std::int64_t timeout_ms, const Reply &reply) {
    const std::string session = XoDebuggerPlugin::session_id(s.id);
    p->debugger().send_automation(s, op, params, timeout_ms,
                                  [reply, session](bool ok, const json &payload, const std::string &error) {
                                      if (!ok) {
                                          reply.fail(err::Generic, error);
                                          return;
                                      }
                                      json result = payload;
                                      result["session_id"] = session;
                                      reply.ok(result);
                                  });
}

proto::GameStatusResult status_of(XoEditorPlugin *p, const std::optional<std::string> &requested,
                                  DebugSessionState **found) {
    XoDebuggerPlugin &dbg = p->debugger();
    DebugSessionState *s = nullptr;
    if (requested && !trim(*requested).empty()) {
        s = &dbg.find(*requested);
    } else {
        try {
            s = &dbg.resolve(std::nullopt);
        } catch (const RpcError &) {
            auto all = dbg.sessions();
            if (!all.empty())
                s = dbg.session(all.front()->id);
        }
    }
    *found = s;
    proto::GameStatusResult status;
    status.launch_mode = "separate_process";
    if (s != nullptr) {
        status.session_id = XoDebuggerPlugin::session_id(s->id);
        status.pid = s->pid;
        status.paused = s->breaked;
        if (s->hello)
            status.helper_protocol = s->helper_protocol;
    }
    if (s == nullptr || !s->active || s->pid == 0) {
        status.state = is_playing() ? "launching" : "stopped";
        return status;
    }
    if (s->breaked) {
        status.state = "at-break";
        if (!s->break_reason.empty())
            status.message = s->break_reason;
        return status;
    }
    if (s->hello) {
        status.state = "live";
    } else if (Time::get_singleton()->get_ticks_msec() - s->started_msec > 5000) {
        // Connected for 5 s with no hello: the game did not load the extension.
        status.state = "missing";
        status.message = "the xo extension did not answer in the game; check that addons/xo is in the project";
    } else {
        status.state = "launching";
    }
    return status;
}

/// The last game status that was sent on the game_status topic.
struct StatusPublisher {
    std::string last;
    std::uint64_t subscribes = 0;
};

void publish_status(XoEditorPlugin *p, StatusPublisher &pub) {
    XoServer &server = p->server();
    if (!server.has_subscribers(proto::topic::game_status::name)) {
        pub.last.clear();
        return;
    }
    DebugSessionState *s = nullptr;
    const proto::GameStatusResult status = status_of(p, std::nullopt, &s);
    const std::string key = json(status).dump();
    const std::uint64_t subscribes = server.subscribe_count();
    if (key == pub.last && subscribes == pub.subscribes)
        return;
    pub.last = key;
    pub.subscribes = subscribes;
    server.publish(proto::topic::game_status::name, json(status));
}

/// Collects the game output that arrived after `mark`. Game output comes on
/// the debugger poll after the reply, so this waits until it stops arriving:
/// 100 ms steps, at most 1.2 s, and 0.5 s when nothing arrives.
struct OutputWait {
    std::uint64_t mark = 0;
    std::uint64_t next_check = 0;
    int polls = 0;
    std::int64_t last_seen = -1;
    bool done = false;

    std::int64_t count() const {
        std::int64_t n = 0;
        for (const auto &e : LogCapture::get().since(mark))
            n += e.origin == "game" ? 1 : 0;
        return n;
    }

    bool step() {
        if (done)
            return true;
        const std::uint64_t now = Time::get_singleton()->get_ticks_msec();
        if (now < next_check)
            return false;
        next_check = now + 100;
        const std::int64_t n = count();
        if ((n > 0 && n == last_seen) || (n == 0 && polls >= 5) || polls >= 12)
            done = true;
        last_seen = n;
        ++polls;
        return done;
    }
};

void split_output(std::uint64_t mark, std::vector<std::string> &output, std::vector<std::string> &errors) {
    for (const LogEntry &e : LogCapture::get().since(mark)) {
        if (e.origin != "game")
            continue;
        const proto::DebugConsoleEntry entry = output_console_entry(e);
        if (entry.kind == "error") {
            errors.push_back(entry.message);
        } else if (entry.kind == "warning") {
            errors.push_back("warning: " + entry.message);
        } else {
            std::string line;
            for (char c : entry.message) {
                if (c == '\n') {
                    output.push_back(line);
                    line.clear();
                } else {
                    line += c;
                }
            }
            output.push_back(line);
        }
    }
}

/// Compiles the wrapped eval source in the editor. A parse error in the game
/// would stop the game in the debugger. Returns the mode that compiles: an
/// expression that is a statement, such as print("x"), runs as a script.
std::string checked_eval_mode(const std::string &mode, const std::string &code) {
    LogCapture &log = LogCapture::get();
    log.drain();
    const std::uint64_t mark = log.next_seq();
    auto compiles = [&log](const std::string &source) {
        Ref<GDScript> script;
        script.instantiate();
        script->set_source_code(to_godot(source));
        if (script->reload() == OK)
            return true;
        log.ignore_script_errors(script.ptr());
        return false;
    };
    std::string used = mode;
    bool ok = compiles(game::wrap_eval_source(used, code));
    if (!ok && used == "expression" && compiles(game::wrap_eval_source("script", code))) {
        used = "script";
        ok = true;
    }
    std::string first_error;
    for (const auto &e : log.since(mark)) {
        if (e.source != "stdout" && e.source != "stderr") {
            first_error = e.text;
            break;
        }
    }
    // The errors of the check are expected: they are not the user's errors.
    log.remove_since(mark);
    if (!ok)
        fail("GDScript error in the evaluated code" + (first_error.empty() ? "" : ": " + first_error));
    return used;
}

} // namespace

void register_game_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    XoEditorPlugin *p = &plugin;

    d.add_topic(proto::topic::game_status::name);
    auto publisher = std::make_shared<StatusPublisher>();
    d.set_ticker("publish_game_status", [p, publisher] { publish_status(p, *publisher); });

    d.on<proto::method::gameConsole>([](const proto::GameConsoleRequest &req) {
        LogCapture &log = LogCapture::get();
        std::vector<proto::DebugConsoleEntry> entries;
        for (const LogEntry &e : log.since(0)) {
            if (e.origin == "game")
                entries.push_back(output_console_entry(e));
        }
        const auto limit = static_cast<std::size_t>(std::max<std::int64_t>(0, req.limit));
        proto::DebugConsoleResult result;
        const std::size_t take = std::min(limit, entries.size());
        result.entries.assign(entries.end() - static_cast<std::ptrdiff_t>(take), entries.end());
        return result;
    });

    d.on_async<proto::method::gameStatus>([p](const proto::GameTargetRequest &req, const Reply &reply) {
        DebugSessionState *s = nullptr;
        proto::GameStatusResult status = status_of(p, req.session_id, &s);
        if (status.state != "live") {
            reply.ok(json(status));
            return;
        }
        // The agent said hello: check that it still answers.
        p->debugger().send_automation(
            *s, "ping", json::object(), automation_timeout(req, 1500),
            [reply, status](bool ok, const json &payload, const std::string &error) mutable {
                if (ok) {
                    game::Ping ping = payload.get<game::Ping>();
                    status.frame = ping.frame;
                    status.helper_protocol = ping.protocol_version;
                } else {
                    status.state = "missing";
                    status.message = error;
                }
                reply.ok(json(status));
            });
    });

    d.on_async<proto::method::gameFrame>([p](const proto::GameFrameRequest &req, const Reply &reply) {
        if (req.action != "status" && req.action != "suspend" && req.action != "resume" && req.action != "next")
            fail("Unknown frame action '" + req.action + "'");
        if (req.action == "next" && p->descriptor().headless) {
            throw RpcError(err::UnsupportedHeadless,
                           "game frame next is not available in a headless editor (Godot re-suspends after "
                           "frame_post_draw, which does not fire without rendering)");
        }
        DebugSessionState &s = automation_session(p, req.target);
        auto guard = std::make_shared<FrameBusyGuard>();
        if (s.breaked) {
            fail("The game is stopped at a breakpoint; resume it with `xo debug resume` before frame control");
        }
        const int session_num = s.id;
        const std::string session_id = XoDebuggerPlugin::session_id(s.id);
        const std::int64_t timeout_ms =
            req.target.timeout_ms ? std::max<std::int64_t>(*req.target.timeout_ms, 100) : 5000;
        const std::string action = req.action;
        const json target_json = json(req.target);

        p->debugger().send_automation(
            s, "frame", target_json, 1500,
            [p, reply, guard, session_num, session_id, timeout_ms, action, target_json](
                bool ok, const json &payload, const std::string &error) {
                if (!ok) {
                    reply.fail(err::Generic, error);
                    return;
                }
                const game::FrameStatus before = payload.get<game::FrameStatus>();
                if (action == "status") {
                    reply.ok(json(make_frame_result(action, session_id, false, false, before, before)));
                    return;
                }
                DebugSessionState *cur = p->debugger().session(session_num);
                if (cur == nullptr || !cur->active) {
                    reply.fail(err::NoGameSession, "Debug session '" + session_id + "' is no longer running");
                    return;
                }
                if (action == "suspend" || action == "resume") {
                    const bool target = (action == "suspend");
                    if (before.suspended == target) {
                        reply.ok(json(make_frame_result(
                            action, session_id, false, true, before, before,
                            target ? std::string("The game is already suspended.")
                                   : std::string("The game is not suspended."))));
                        return;
                    }
                    Array data;
                    data.push_back(target);
                    p->debugger().send(*cur, "scene:suspend_changed", data);
                } else {
                    if (!before.suspended) {
                        reply.fail(err::Generic,
                                   "The game is not suspended; run `xo game frame suspend` first");
                        return;
                    }
                    p->debugger().send(*cur, "scene:next_frame");
                }

                struct PollState {
                    std::uint64_t deadline_msec = 0;
                    std::uint64_t next_poll_msec = 0;
                    bool in_flight = false;
                    bool done = false;
                    game::FrameStatus last;
                };
                auto st = std::make_shared<PollState>();
                const std::uint64_t now = Time::get_singleton()->get_ticks_msec();
                st->deadline_msec = now + static_cast<std::uint64_t>(timeout_ms);
                st->next_poll_msec = now;
                st->last = before;

                p->dispatcher().add_poller([p, reply, guard, st, session_num, session_id, timeout_ms, action,
                                            target_json, before]() {
                    if (st->done)
                        return true;
                    if (st->in_flight)
                        return false;
                    const std::uint64_t now = Time::get_singleton()->get_ticks_msec();
                    if (now < st->next_poll_msec)
                        return false;
                    DebugSessionState *cur = p->debugger().session(session_num);
                    if (cur == nullptr || !cur->active) {
                        st->done = true;
                        reply.fail(err::NoGameSession, "Debug session '" + session_id + "' stopped");
                        return true;
                    }
                    st->in_flight = true;
                    p->debugger().send_automation(
                        *cur, "frame", target_json, 1500,
                        [reply, guard, st, session_id, timeout_ms, action, before](
                            bool ok, const json &payload, const std::string &error) {
                            st->in_flight = false;
                            if (!ok) {
                                st->done = true;
                                reply.fail(err::Generic, error);
                                return;
                            }
                            const game::FrameStatus cur_status = payload.get<game::FrameStatus>();
                            st->last = cur_status;
                            const bool met = (action == "next")
                                                 ? (cur_status.process_ticks != before.process_ticks &&
                                                    cur_status.suspended)
                                                 : (cur_status.suspended == (action == "suspend"));
                            const std::uint64_t now = Time::get_singleton()->get_ticks_msec();
                            if (!met && now < st->deadline_msec) {
                                st->next_poll_msec = now + 30;
                                return;
                            }
                            st->done = true;
                            if (action == "next") {
                                const std::int64_t advanced = cur_status.process_ticks - before.process_ticks;
                                const bool verified = met && advanced == 1;
                                std::optional<std::string> msg;
                                if (!met) {
                                    msg = "The game did not finish a frame within " + std::to_string(timeout_ms) +
                                          " ms.";
                                } else if (advanced != 1) {
                                    msg = "The game processed " + std::to_string(advanced) +
                                          " frames instead of one.";
                                }
                                reply.ok(json(
                                    make_frame_result(action, session_id, advanced > 0, verified, before, cur_status,
                                                      msg)));
                            } else {
                                std::optional<std::string> msg;
                                if (!met) {
                                    msg = "The game did not report the new state within " + std::to_string(timeout_ms) +
                                          " ms.";
                                }
                                reply.ok(json(
                                    make_frame_result(action, session_id, met, met, before, cur_status, msg)));
                            }
                        });
                    return false;
                });
            });
    });

    d.on_async<proto::method::gameTree>([p](const proto::GameTreeRequest &req, const Reply &reply) {
        DebugSessionState &s = automation_session(p, req.target);
        forward(p, s, "tree", json(req), automation_timeout(req.target), reply);
    });
    d.on_async<proto::method::gameNode>([p](const proto::GameNodeRequest &req, const Reply &reply) {
        DebugSessionState &s = automation_session(p, req.target);
        forward(p, s, "node", json(req), automation_timeout(req.target), reply);
    });
    d.on_async<proto::method::gameUIList>([p](const proto::GameUIListRequest &req, const Reply &reply) {
        DebugSessionState &s = automation_session(p, req.target);
        forward(p, s, "ui_list", json(req), automation_timeout(req.target), reply);
    });
    d.on_async<proto::method::gameActions>([p](const proto::GameActionsRequest &req, const Reply &reply) {
        DebugSessionState &s = automation_session(p, req.target);
        forward(p, s, "actions", json(req), automation_timeout(req.target), reply);
    });

    d.on_async<proto::method::gamePerf>([p](const proto::GamePerfRequest &req, const Reply &reply) {
        if (req.editor) {
            proto::GamePerfResult result;
            result.source = "editor";
            result.frame = static_cast<std::int64_t>(Engine::get_singleton()->get_process_frames());
            result.monitors = game::collect_performance(req.monitors, result.unknown);
            reply.ok(json(result));
            return;
        }
        DebugSessionState &s = automation_session(p, req.target);
        forward(p, s, "perf", json(req), automation_timeout(req.target), reply);
    });

    d.add_async(proto::method::gameInput::name, [p](const RequestContext &ctx, const Reply &reply) {
        json params = ctx.params.is_null() ? json::object() : ctx.params;
        game::normalize_input_events(params);
        const auto req = proto::decode<proto::GameInputRequest>(params);
        DebugSessionState &s = automation_session(p, req.target);
        // Frame-timed input needs the game to run frames. At a breakpoint it
        // does not, so fail now instead of at the timeout. Events that go in
        // at once still work at a break.
        const bool frame_timed = req.wait_frames > 0 || std::any_of(req.events.begin(), req.events.end(), [](const auto &e) {
                                     return e.tap || e.frame > 0 || e.kind == "key";
                                 });
        if (frame_timed && s.breaked)
            fail(kPausedAtBreak);
        const std::int64_t derived = game::input_timeout_ms(req.events, req.wait_frames);
        forward(p, s, "input", json(req), automation_timeout(req.target, derived), reply);
    });

    d.on_async<proto::method::gameEval>([p](const proto::GameEvalRequest &req, const Reply &reply) {
        DebugSessionState &s = automation_session(p, req.target);
        if (s.breaked) {
            std::string msg = kPausedAtBreak;
            if (!s.stack.empty()) {
                msg += "\nTop stack frames:";
                const std::size_t n = std::min<std::size_t>(s.stack.size(), 5);
                for (std::size_t i = 0; i < n; ++i) {
                    const auto &f = s.stack[i];
                    msg += "\n  #" + std::to_string(f.frame) + " " + f.location.function + " at " + f.location.file +
                           ":" + std::to_string(f.location.line);
                }
            }
            fail(msg);
        }
        proto::GameEvalRequest checked = req;
        checked.mode = checked_eval_mode(req.mode.empty() ? "expression" : req.mode, req.code);
        LogCapture::get().drain();
        const std::uint64_t mark = LogCapture::get().next_seq();
        const std::int64_t game_timeout = automation_timeout(req.target, game::kDefaultEvalTimeoutMs);
        const std::string session = XoDebuggerPlugin::session_id(s.id);
        // The game ends an await at its own deadline. Its error needs time to arrive.
        p->debugger().send_automation(
            s, "eval", json(checked), game_timeout + 2000,
            [p, reply, mark, session](bool ok, const json &payload, const std::string &error) {
                auto wait = std::make_shared<OutputWait>();
                wait->mark = mark;
                p->dispatcher().add_poller([reply, mark, session, ok, payload, error, wait] {
                    if (!wait->step())
                        return false;
                    std::vector<std::string> output, errors;
                    split_output(mark, output, errors);
                    if (!ok) {
                        std::string detail = error;
                        for (const auto &e : errors)
                            detail += "\n" + e;
                        reply.fail(err::Generic, detail);
                        return true;
                    }
                    json result = payload;
                    result["session_id"] = session;
                    result["output"] = output;
                    result["errors"] = errors;
                    reply.ok(result);
                    return true;
                });
            });
    });
}

/// editorState fields that come from the game: "live", "launching" or "stopped".
std::string game_automation_state(XoEditorPlugin &plugin) {
    if (!is_playing())
        return "stopped";
    for (const DebugSessionState *s : plugin.debugger().sessions()) {
        if (s->active && s->hello)
            return "live";
    }
    return "launching";
}

} // namespace xo
