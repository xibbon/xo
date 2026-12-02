// The editor side of the running game: debug sessions, the break state, the
// stack and variables, game output, and the `xo:*` automation messages to
// XoGameAgent. It replaces the DebugSession / DebuggerState layer of Xogot.
//
// Stock Godot does not give plugins the stack or the variables. Every
// ScriptEditorDebugger (one for each session tab) has a `debug_data` signal
// that shows each message from the game, so the plugin reads the messages
// that it needs from that signal: debug_enter, debug_exit, stack_dump,
// stack_frame_vars, stack_frame_var, evaluation_return, output and error.
// It sends commands with EditorDebuggerSession.send_message.
//
// Everything here runs on the main thread.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <godot_cpp/classes/editor_debugger_plugin.hpp>
#include <godot_cpp/classes/editor_debugger_session.hpp>
#include <godot_cpp/core/class_db.hpp>

#include "xo_protocol.hpp"

namespace xo {

struct DebugThread {
    std::int64_t id = 0;
    std::string error;
    bool can_debug = false;
    bool has_stack_dump = false;
};

struct DebugSessionState {
    int id = 0;
    bool active = false; // the game is connected
    bool ever_started = false;
    std::uint64_t started_msec = 0;
    std::int64_t pid = 0;

    bool hello = false; // XoGameAgent answered
    int helper_protocol = 0;

    bool breaked = false;
    bool can_debug = false;
    std::string break_reason;
    std::map<std::int64_t, DebugThread> threads;
    std::optional<std::int64_t> current_thread;

    std::vector<proto::DebugStackFrameEntry> stack;
    std::uint64_t stack_serial = 0; // counts stack_dump messages

    std::optional<std::int64_t> current_frame; // the frame of `vars`
    std::optional<std::int64_t> requested_frame;
    std::vector<proto::DebugVariableEntry> vars;
    std::int64_t vars_expected = -1;
    std::uint64_t vars_serial = 0; // counts completed variable lists

    std::vector<proto::DebugVariableEntry> evals;
    std::uint64_t eval_serial = 0;

    // Set by `debug run`.
    std::optional<std::string> name;
    std::optional<std::string> scene_path;
    std::optional<proto::ProjectDestinationInfo> destination;
};

class XoDebuggerPlugin : public godot::EditorDebuggerPlugin {
    GDCLASS(XoDebuggerPlugin, godot::EditorDebuggerPlugin)

public:
    using AutomationCallback = std::function<void(bool ok, const json &payload, const std::string &error)>;

    void _setup_session(int32_t session_id) override;
    bool _has_capture(const godot::String &capture) const override;
    bool _capture(const godot::String &message, const godot::Array &data, int32_t session_id) override;

    /// Main thread, every frame: ends the automation requests that timed out.
    void tick();

    /// The sessions that started at least once, by id.
    std::vector<const DebugSessionState *> sessions() const;
    DebugSessionState *session(int id);

    /// Finds a session by session id ("debug-0"), debugger id ("0") or pid.
    /// Fails with "Unknown debug session: <id>".
    DebugSessionState &find(const std::string &id);
    /// The requested session, or the selected one, or the only active one, or
    /// the only one. Fails when there is none, or more than one to choose from.
    DebugSessionState &resolve(const std::optional<std::string> &id);
    void select(int id) { selected_ = id; }
    std::optional<int> selected() const { return selected_; }

    proto::DebugSessionInfo info(const DebugSessionState &s) const;
    static std::string session_id(int id) { return "debug-" + std::to_string(id); }

    /// Sends a command such as "step", "next", "out", "continue" or "break".
    void send(const DebugSessionState &s, const std::string &message, const godot::Array &data = godot::Array());

    /// Sets or clears a breakpoint in every running session.
    void set_breakpoint(const std::string &path, std::int64_t line, bool enabled);

    /// Requests the variables of one frame. The reply arrives on later frames.
    void request_frame_vars(DebugSessionState &s, std::int64_t frame);

    /// Sends `xo:<op>` to the game agent. The callback runs once: with the
    /// payload, with the error of the agent, or with a timeout.
    void send_automation(DebugSessionState &s, const std::string &op, const json &params, std::int64_t timeout_ms,
                         AutomationCallback callback);

    void on_started(int32_t session_id);
    void on_stopped(int32_t session_id);
    void on_debug_data(const godot::String &message, const godot::Array &data, std::int64_t node_id);

protected:
    static void _bind_methods() {}

private:
    struct Pending {
        int session = 0;
        std::uint64_t deadline_msec = 0;
        AutomationCallback callback;
    };

    void connect_debuggers();
    void fail_pending(int session, const std::string &error);
    void handle_message(DebugSessionState &s, const std::string &message, const godot::Array &data);

    std::map<int, DebugSessionState> sessions_;
    std::map<std::int64_t, Pending> pending_;
    std::int64_t next_request_ = 1;
    std::optional<int> selected_;
    std::vector<std::int64_t> connected_nodes_;
};

} // namespace xo
