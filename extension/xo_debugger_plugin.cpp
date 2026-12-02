#include "xo_debugger_plugin.hpp"

#include <algorithm>

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "game_automation.hpp"
#include "godot_util.hpp"
#include "log_capture.hpp"

using namespace godot;

namespace xo {

namespace {

std::uint64_t now_msec() { return Time::get_singleton()->get_ticks_msec(); }

/// The ScriptEditorDebugger nodes. The index of a node is its session id,
/// because each session is one tab of the debugger panel.
TypedArray<Node> script_debuggers() {
    Control *base = EditorInterface::get_singleton()->get_base_control();
    if (base == nullptr)
        return {};
    return base->find_children("*", "ScriptEditorDebugger", true, false);
}

/// The text of a variable that the debugger sent. Objects arrive as
/// EncodedObjectAsID, because the editor decodes messages without objects.
std::string variable_text(const Variant &value, int64_t original_type) {
    if (value.get_type() == Variant::OBJECT) {
        Object *object = value;
        if (object == nullptr)
            return "null";
        if (object->get_class() == String("EncodedObjectAsID"))
            return "Object#" + std::to_string(static_cast<std::uint64_t>(static_cast<int64_t>(object->get("object_id"))));
        return game::variant_string(value);
    }
    if (value.get_type() == Variant::NIL && original_type != Variant::NIL)
        return "<too large to show>";
    return game::variant_string(value);
}

proto::DebugVariableEntry variable_entry(const Array &data, const std::string &kind_override = "") {
    proto::DebugVariableEntry entry;
    if (data.size() < 4)
        return entry;
    entry.name = to_std(String(data[0]));
    const int64_t type = data[1];
    std::string kind = type == 1 ? "member" : type == 2 ? "global" : "local";
    if (!kind_override.empty())
        kind = kind_override;
    entry.kind = kind;
    entry.value = variable_text(data[3], data[2]);
    entry.display_name = entry.name;
    entry.display_value = entry.value;
    entry.path = kind + "." + entry.name;
    entry.depth = 0;
    entry.expandable = false;
    return entry;
}

} // namespace

// ---------------------------------------------------------------------------
// Sessions

void XoDebuggerPlugin::_setup_session(int32_t session_id) {
    DebugSessionState &s = sessions_[session_id];
    s.id = session_id;
    Ref<EditorDebuggerSession> session = get_session(session_id);
    if (session.is_valid()) {
        session->connect("started", callable_mp(this, &XoDebuggerPlugin::on_started).bind(session_id));
        session->connect("stopped", callable_mp(this, &XoDebuggerPlugin::on_stopped).bind(session_id));
    }
    connect_debuggers();
}

void XoDebuggerPlugin::connect_debuggers() {
    const TypedArray<Node> nodes = script_debuggers();
    for (int64_t i = 0; i < nodes.size(); ++i) {
        Node *node = Object::cast_to<Node>(nodes[i]);
        if (node == nullptr)
            continue;
        const auto id = static_cast<std::int64_t>(node->get_instance_id());
        if (std::find(connected_nodes_.begin(), connected_nodes_.end(), id) != connected_nodes_.end())
            continue;
        node->connect("debug_data", callable_mp(this, &XoDebuggerPlugin::on_debug_data).bind(id));
        connected_nodes_.push_back(id);
    }
}

void XoDebuggerPlugin::on_started(int32_t session_id) {
    DebugSessionState &s = sessions_[session_id];
    s.id = session_id;
    s.active = true;
    s.ever_started = true;
    s.started_msec = now_msec();
}

void XoDebuggerPlugin::on_stopped(int32_t session_id) {
    DebugSessionState &s = sessions_[session_id];
    s.active = false;
    s.hello = false;
    s.breaked = false;
    s.threads.clear();
    s.current_thread.reset();
    s.stack.clear();
    s.vars.clear();
    s.current_frame.reset();
    s.requested_frame.reset();
    s.evals.clear();
    fail_pending(session_id, "the game stopped before it answered");
}

std::vector<const DebugSessionState *> XoDebuggerPlugin::sessions() const {
    std::vector<const DebugSessionState *> out;
    for (const auto &entry : sessions_) {
        if (entry.second.ever_started || entry.second.active)
            out.push_back(&entry.second);
    }
    return out;
}

DebugSessionState *XoDebuggerPlugin::session(int id) {
    auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : &it->second;
}

DebugSessionState &XoDebuggerPlugin::find(const std::string &raw) {
    std::string id = raw;
    id.erase(0, id.find_first_not_of(" \t\r\n"));
    id.erase(id.find_last_not_of(" \t\r\n") + 1);
    if (id.empty())
        throw RpcError(err::Generic, "session_id may not be empty");
    for (auto &entry : sessions_) {
        DebugSessionState &s = entry.second;
        if (!s.ever_started && !s.active)
            continue;
        if (session_id(s.id) == id || std::to_string(s.id) == id || (s.pid != 0 && std::to_string(s.pid) == id))
            return s;
    }
    throw RpcError(err::Generic, "Unknown debug session: " + raw);
}

DebugSessionState &XoDebuggerPlugin::resolve(const std::optional<std::string> &id) {
    if (id && id->find_first_not_of(" \t\r\n") != std::string::npos)
        return find(*id);
    if (selected_) {
        auto it = sessions_.find(*selected_);
        if (it != sessions_.end() && (it->second.ever_started || it->second.active))
            return it->second;
        selected_.reset();
    }
    std::vector<DebugSessionState *> active, known;
    for (auto &entry : sessions_) {
        if (entry.second.active)
            active.push_back(&entry.second);
        if (entry.second.active || entry.second.ever_started)
            known.push_back(&entry.second);
    }
    if (active.size() == 1)
        return *active[0];
    if (active.size() > 1)
        throw RpcError(err::Generic, "Multiple debug sessions are available; pass --session");
    if (known.size() == 1)
        return *known[0];
    if (known.empty())
        throw RpcError(err::NoGameSession, "No debug session is available");
    throw RpcError(err::Generic, "Multiple debug sessions are available; pass --session");
}

proto::DebugSessionInfo XoDebuggerPlugin::info(const DebugSessionState &s) const {
    proto::DebugSessionInfo i;
    i.session_id = session_id(s.id);
    i.debugger_id = s.id;
    i.pid = s.pid;
    i.name = s.name;
    i.scene_path = s.scene_path;
    i.destination = s.destination;
    i.state = s.breaked ? "paused" : s.active ? "running" : "stopped";
    i.paused = s.breaked;
    i.active = s.active;
    i.thread_count = static_cast<std::int64_t>(s.threads.size());
    i.current_thread_id = s.current_thread;
    if (s.breaked && !s.stack.empty()) {
        const std::int64_t frame = s.current_frame.value_or(0);
        if (frame >= 0 && frame < static_cast<std::int64_t>(s.stack.size()))
            i.current_frame = s.stack[static_cast<std::size_t>(frame)].location;
    }
    return i;
}

// ---------------------------------------------------------------------------
// Commands

void XoDebuggerPlugin::send(const DebugSessionState &s, const std::string &message, const Array &data) {
    Ref<EditorDebuggerSession> session = get_session(s.id);
    if (session.is_null() || !s.active)
        throw RpcError(err::NoGameSession, "Debug session '" + session_id(s.id) + "' is not running");
    session->send_message(to_godot(message), data);
}

void XoDebuggerPlugin::set_breakpoint(const std::string &path, std::int64_t line, bool enabled) {
    for (const auto &entry : sessions_) {
        if (!entry.second.active)
            continue;
        Ref<EditorDebuggerSession> session = get_session(entry.first);
        if (session.is_valid())
            session->set_breakpoint(to_godot(path), static_cast<int32_t>(line), enabled);
    }
}

void XoDebuggerPlugin::request_frame_vars(DebugSessionState &s, std::int64_t frame) {
    s.requested_frame = frame;
    Array data;
    data.push_back(frame);
    send(s, "get_stack_frame_vars", data);
}

void XoDebuggerPlugin::send_automation(DebugSessionState &s, const std::string &op, const json &params,
                                       std::int64_t timeout_ms, AutomationCallback callback) {
    const std::int64_t id = next_request_++;
    Array data;
    data.push_back(id);
    data.push_back(to_godot(params.dump(-1, ' ', false, json::error_handler_t::replace)));
    send(s, "xo:" + op, data);
    Pending p;
    p.session = s.id;
    p.deadline_msec = now_msec() + static_cast<std::uint64_t>(std::max<std::int64_t>(timeout_ms, 1));
    p.callback = std::move(callback);
    pending_[id] = std::move(p);
}

void XoDebuggerPlugin::fail_pending(int session, const std::string &error) {
    std::vector<AutomationCallback> failed;
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->second.session == session) {
            failed.push_back(std::move(it->second.callback));
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto &callback : failed)
        callback(false, nullptr, error);
}

void XoDebuggerPlugin::tick() {
    const std::uint64_t now = now_msec();
    std::vector<std::pair<AutomationCallback, std::string>> expired;
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (now < it->second.deadline_msec) {
            ++it;
            continue;
        }
        const DebugSessionState *s = session(it->second.session);
        std::string error = "the game did not answer in time";
        if (s != nullptr && s->breaked)
            error = "the game is paused at a breakpoint; run `xo debug errors`, then `xo debug resume`";
        else if (s != nullptr && !s->hello)
            error += "; the xo extension is not active in the game (check that addons/xo is in the project)";
        expired.emplace_back(std::move(it->second.callback), error);
        it = pending_.erase(it);
    }
    for (auto &[callback, error] : expired)
        callback(false, nullptr, error);
}

// ---------------------------------------------------------------------------
// Messages

bool XoDebuggerPlugin::_has_capture(const String &capture) const { return capture == String(game::kCapture); }

bool XoDebuggerPlugin::_capture(const String &message, const Array &data, int32_t session_id) {
    DebugSessionState &s = sessions_[session_id];
    s.id = session_id;
    const std::string msg = to_std(message);
    if (msg == game::kHelloMessage) {
        s.hello = true;
        if (data.size() >= 2) {
            s.helper_protocol = static_cast<int>(static_cast<int64_t>(data[0]));
            if (s.pid == 0)
                s.pid = data[1];
        }
        return true;
    }
    if (msg == game::kReplyMessage) {
        if (data.size() < 4)
            return true;
        const std::int64_t id = data[0];
        auto it = pending_.find(id);
        if (it == pending_.end())
            return true; // it timed out
        AutomationCallback callback = std::move(it->second.callback);
        pending_.erase(it);
        const bool ok = data[1];
        if (!ok) {
            callback(false, nullptr, to_std(String(data[3])));
            return true;
        }
        json payload = json::parse(to_std(String(data[2])), nullptr, false);
        if (payload.is_discarded())
            callback(false, nullptr, "the game sent a reply that is not valid JSON");
        else
            callback(true, payload, "");
        return true;
    }
    return false;
}

void XoDebuggerPlugin::on_debug_data(const String &message, const Array &data, std::int64_t node_id) {
    const TypedArray<Node> nodes = script_debuggers();
    for (int64_t i = 0; i < nodes.size(); ++i) {
        Node *node = Object::cast_to<Node>(nodes[i]);
        if (node != nullptr && static_cast<std::int64_t>(node->get_instance_id()) == node_id) {
            DebugSessionState &s = sessions_[static_cast<int>(i)];
            s.id = static_cast<int>(i);
            handle_message(s, to_std(message), data);
            return;
        }
    }
}

void XoDebuggerPlugin::handle_message(DebugSessionState &s, const std::string &message, const Array &data) {
    if (message == "set_pid") {
        if (!data.is_empty())
            s.pid = data[0];
    } else if (message == "debug_enter") {
        if (data.size() < 4)
            return;
        s.breaked = true;
        // A request in flight cannot get its reply while the game is at the break.
        fail_pending(s.id, "the game is paused at a breakpoint; run `xo debug errors`, then `xo debug resume`");
        s.can_debug = data[0];
        s.break_reason = to_std(String(data[1]));
        DebugThread thread;
        thread.id = data[3];
        thread.error = s.break_reason;
        thread.can_debug = s.can_debug;
        thread.has_stack_dump = data[2];
        s.threads[thread.id] = thread;
        if (!s.current_thread)
            s.current_thread = thread.id;
        s.stack.clear();
        s.vars.clear();
        s.vars_expected = -1;
        s.current_frame.reset();
        s.requested_frame.reset();
        s.evals.clear();
    } else if (message == "debug_exit") {
        s.breaked = false;
        s.break_reason.clear();
        s.threads.clear();
        s.current_thread.reset();
        s.stack.clear();
        s.vars.clear();
        s.vars_expected = -1;
        s.current_frame.reset();
        s.requested_frame.reset();
        s.evals.clear();
    } else if (message == "stack_dump") {
        s.stack.clear();
        if (!data.is_empty()) {
            const int64_t size = data[0];
            for (int64_t i = 0; i + 2 < size && 3 + i < data.size(); i += 3) {
                proto::DebugStackFrameEntry frame;
                frame.frame = i / 3;
                frame.location.file = to_std(String(data[1 + i]));
                frame.location.line = data[2 + i];
                frame.location.function = to_std(String(data[3 + i]));
                s.stack.push_back(std::move(frame));
            }
        }
        // The debugger panel asks for the variables of frame 0 by itself.
        if (!s.requested_frame)
            s.requested_frame = 0;
        ++s.stack_serial;
    } else if (message == "stack_frame_vars") {
        s.vars.clear();
        s.vars_expected = data.is_empty() ? 0 : static_cast<std::int64_t>(data[0]);
        s.current_frame = s.requested_frame.value_or(0);
        if (s.vars_expected <= 0)
            ++s.vars_serial;
    } else if (message == "stack_frame_var") {
        s.vars.push_back(variable_entry(data));
        if (static_cast<std::int64_t>(s.vars.size()) == s.vars_expected)
            ++s.vars_serial;
    } else if (message == "evaluation_return") {
        s.evals.push_back(variable_entry(data, "evaluated"));
        ++s.eval_serial;
    } else if (message == "output") {
        if (data.size() < 2)
            return;
        const PackedStringArray strings = data[0];
        const PackedInt32Array types = data[1];
        for (int64_t i = 0; i < strings.size() && i < types.size(); ++i) {
            std::string text = to_std(strings[i]);
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
                text.pop_back();
            LogCapture::get().append(types[i] == 1 ? "stderr" : "stdout", text, "game");
        }
    } else if (message == "error") {
        // DebuggerMarshalls::OutputError: hr, min, sec, msec, source_file,
        // source_func, source_line, error, error_descr, warning, stack size,
        // then file, function, line for each frame.
        if (data.size() < 11)
            return;
        const std::string code = to_std(String(data[7]));
        const std::string descr = to_std(String(data[8]));
        const bool warning = data[9];
        std::string file = to_std(String(data[4]));
        std::string function = to_std(String(data[5]));
        int64_t line = data[6];
        if (data.size() >= 14) {
            file = to_std(String(data[11]));
            function = to_std(String(data[12]));
            line = data[13];
        }
        std::string text = descr.empty() ? code : descr;
        if (!file.empty())
            text += "\n   at: " + file + ":" + std::to_string(line) + " @ " + function + "()";
        LogCapture::get().append(warning ? "warning" : "error", text, "game");
    }
}

} // namespace xo
