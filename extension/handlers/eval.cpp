// eval: runs GDScript in the editor as an expression or an EditorScript
// (port of evaluateGDScript in Xogot/Mac/XogotRemoteControl.swift).
#include <algorithm>
#include <regex>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/editor_script.hpp>
#include <godot_cpp/classes/gd_script.hpp>
#include <godot_cpp/classes/time.hpp>

#include "../awaiter.hpp"
#include "../godot_util.hpp"
#include "../log_capture.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

constexpr const char *kEntryPoint = "__xo_evaluate";

struct Program {
    std::string source;
    std::string entry_point;
};

std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::vector<std::string> split_lines(const std::string &s) {
    std::vector<std::string> out;
    std::string line;
    for (char c : s) {
        if (c == '\n') {
            out.push_back(line);
            line.clear();
        } else {
            line += c;
        }
    }
    out.push_back(line);
    return out;
}

std::string indent(const std::string &code) {
    std::string out;
    bool first = true;
    for (const auto &line : split_lines(code)) {
        out += (first ? "" : "\n") + std::string("\t") + line;
        first = false;
    }
    return out;
}

bool is_complete_source(const std::string &code) {
    for (const auto &raw : split_lines(code)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#')
            continue;
        return line == "@tool" || line.rfind("extends ", 0) == 0;
    }
    return false;
}

// (^|\n) in place of std::regex::multiline, which MSVC does not have.
const std::regex kRunFunction(R"((^|\n)(\s*)func\s+_run(\s*\())");

bool has_run_function(const std::string &code) { return std::regex_search(code, kRunFunction); }

std::string rename_run(const std::string &code) {
    return std::regex_replace(code, kRunFunction, std::string("$1$2func ") + kEntryPoint + "$3");
}

const char *kHeader = "@tool\nextends EditorScript\n\n";

Program make_program(const std::string &mode, const std::string &code) {
    const std::string trimmed = trim(code);
    if (trimmed.empty())
        throw RpcError(err::InvalidParams, "GDScript code can not be empty");
    if (mode == "expression") {
        // The lines go in parentheses, the same as Swift: code with a
        // statement after the first line does not compile as an
        // expression, so the caller runs it as a script.
        std::string body = "\treturn (";
        for (const auto &line : split_lines(trimmed))
            body += "\n\t\t" + line;
        body += "\n\t)";
        return {std::string(kHeader) + "func " + kEntryPoint + "():\n" + body + "\n", kEntryPoint};
    }
    if (is_complete_source(trimmed)) {
        if (has_run_function(trimmed))
            return {rename_run(code), kEntryPoint};
        return {code, "_run"};
    }
    if (has_run_function(trimmed))
        return {std::string(kHeader) + rename_run(code) + "\n", kEntryPoint};
    return {std::string(kHeader) + "func " + kEntryPoint + "():\n" + indent(code) + "\n", kEntryPoint};
}

std::string type_name(const Variant &v) {
    if (v.get_type() == Variant::OBJECT)
        return "object";
    return to_std(Variant::get_type_name(v.get_type()));
}

json lines_since(std::uint64_t mark) {
    json out = json::array();
    for (const auto &e : LogCapture::get().since(mark))
        out.push_back(e.text);
    return out;
}

proto::EvalResult eval_result(const std::string &mode, const Variant &value, std::uint64_t mark) {
    proto::EvalResult r;
    r.mode = mode;
    r.output = lines_since(mark).get<std::vector<std::string>>();
    if (value.get_type() != Variant::NIL) {
        r.result = to_std(String(value));
        r.result_type = type_name(value);
    }
    if (!LogCapture::get().available())
        r.output_capture = "unavailable";
    return r;
}

} // namespace

void register_eval_handlers(XoEditorPlugin &plugin) {
    plugin.dispatcher().on_async<proto::method::eval>([p = &plugin](const proto::EvalRequest &req, const Reply &reply) {
        const std::string mode = req.mode.empty() ? "expression" : req.mode;
        const std::string &code = req.code;
        const std::int64_t timeout_ms = std::clamp<std::int64_t>(req.timeout_ms.value_or(10000), 1, 86400000);

        auto *classdb = ClassDBSingleton::get_singleton();
        if (!classdb->can_instantiate("GDScript") || !classdb->can_instantiate("EditorScript"))
            throw RpcError(err::NotReady, "GDScript is not available - the editor may not be fully initialized");

        LogCapture &log = LogCapture::get();
        log.drain();
        const std::uint64_t first_mark = log.next_seq();
        std::uint64_t mark = first_mark;

        Program program = make_program(mode, code);
        Ref<GDScript> script;
        script.instantiate();
        script->set_source_code(to_godot(program.source));
        Error rc = script->reload();
        if (rc != OK && mode == "expression") {
            // A statement such as print("x") cannot be returned: run it as a block.
            // Its parse errors are expected, so remove them from the log.
            log.remove_since(first_mark);
            log.ignore_script_errors(script.ptr());
            mark = log.next_seq();
            program = make_program("script", code);
            script.instantiate();
            script->set_source_code(to_godot(program.source));
            rc = script->reload();
        }
        if (rc != OK) {
            json details = lines_since(first_mark);
            std::string numbered;
            int n = 1;
            for (const auto &line : split_lines(program.source))
                numbered += std::to_string(n++) + ": " + line + "\n";
            throw RpcError(err::Generic, "Could not compile GDScript editor script (error " + std::to_string(rc) + ")",
                           {{"output", details}, {"source", numbered}});
        }

        Ref<EditorScript> editor_script;
        editor_script.instantiate();
        editor_script->set_script(script);
        Variant value = editor_script->call(to_godot(program.entry_point));

        Object *state = value.get_type() == Variant::OBJECT ? static_cast<Object *>(value) : nullptr;
        if (state == nullptr || state->get_class() != String("GDScriptFunctionState")) {
            reply.ok(json(eval_result(mode, value, mark)));
            return;
        }

        // The code used await: wait for the coroutine on later frames.
        Ref<XoAwaiter> awaiter;
        awaiter.instantiate();
        state->connect("completed", Callable(awaiter.ptr(), "on_completed"), Object::CONNECT_ONE_SHOT);
        const std::uint64_t deadline = Time::get_singleton()->get_ticks_msec() + static_cast<std::uint64_t>(timeout_ms);
        p->dispatcher().add_poller([=]() mutable {
            (void)script; // keep the script and its instance alive while waiting
            (void)editor_script;
            if (awaiter->finished) {
                reply.ok(json(eval_result(mode, awaiter->value, mark)));
                return true;
            }
            if (Time::get_singleton()->get_ticks_msec() > deadline) {
                reply.fail(err::Timeout, "GDScript evaluation did not finish within " + std::to_string(timeout_ms) +
                                             " ms",
                           {{"output", lines_since(mark)}});
                return true;
            }
            return false;
        });
    });
}

void XoAwaiter::_bind_methods() {
    ClassDB::bind_method(D_METHOD("on_completed", "value"), &XoAwaiter::on_completed, DEFVAL(Variant()));
}

} // namespace xo
