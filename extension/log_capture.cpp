#include "log_capture.hpp"

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/gd_script.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

#include "godot_util.hpp"

using namespace godot;

namespace xo {

namespace {

// The logger runs on whatever thread prints, so it only appends under a mutex.
// It must never print, or it would call itself.
const char *kLoggerSource = R"GD(extends Logger

var _mutex := Mutex.new()
var _lines: Array = []

func _log_message(message: String, error: bool) -> void:
	_mutex.lock()
	_lines.append(["stderr" if error else "stdout", message])
	_mutex.unlock()

func _log_error(function: String, file: String, line: int, code: String, rationale: String, editor_notify: bool, error_type: int, script_backtraces: Array[ScriptBacktrace]) -> void:
	var kind := "error"
	if error_type == 1:
		kind = "warning"
	elif error_type == 2:
		kind = "script"
	elif error_type == 3:
		kind = "shader"
	var text := rationale if not rationale.is_empty() else code
	var where := ""
	if (function == "push_error" or function == "push_warning") and not script_backtraces.is_empty() and script_backtraces[0].get_frame_count() > 0:
		# The C++ location of push_error() does not help: use the script line.
		var bt: ScriptBacktrace = script_backtraces[0]
		where = "%s:%d @ %s()" % [bt.get_frame_file(0), bt.get_frame_line(0), bt.get_frame_function(0)]
	elif not file.is_empty():
		where = "%s:%d @ %s()" % [file, line, function]
	_mutex.lock()
	_lines.append([kind, text if where.is_empty() else "%s\n   at: %s" % [text, where]])
	_mutex.unlock()

func take() -> Array:
	_mutex.lock()
	var out := _lines
	_lines = []
	_mutex.unlock()
	return out
)GD";

} // namespace

LogCapture &LogCapture::get() {
    static LogCapture instance;
    return instance;
}

void LogCapture::start() {
    if (available_)
        return;
    OS *os = OS::get_singleton();
    if (!ClassDBSingleton::get_singleton()->class_exists("Logger") || !has_method(os, "add_logger"))
        return;
    Ref<GDScript> script;
    script.instantiate();
    script->set_source_code(kLoggerSource);
    if (script->reload() != OK)
        return;
    Variant instance = script->call("new");
    Ref<RefCounted> logger = instance;
    if (logger.is_null())
        return;
    os->call("add_logger", logger);
    logger_ = logger;
    available_ = true;
}

void LogCapture::stop() {
    if (!available_)
        return;
    OS::get_singleton()->call("remove_logger", logger_);
    logger_.unref();
    available_ = false;
}

void LogCapture::append(const std::string &source, const std::string &text, const std::string &origin) {
    // Without the logger (4.4) the buffer keeps only the game output: the
    // editor reads its own output from the Output panel, but `game eval` and
    // `game console` need the game lines apart.
    if (!available_ && origin != "game")
        return;
    // Keep the order: the lines that the logger has now came first.
    drain();
    add(source, text, origin);
}

void LogCapture::add(const std::string &source, const std::string &text, const std::string &origin) {
    LogEntry e;
    e.seq = next_seq_++;
    e.source = source;
    e.text = text;
    e.origin = origin;
    e.time_msec = static_cast<std::int64_t>(Time::get_singleton()->get_ticks_msec());
    entries_.push_back(std::move(e));
    while (entries_.size() > kMaxEntries)
        entries_.pop_front();
}

void LogCapture::drain() {
    if (!available_)
        return;
    Array lines = logger_->call("take");
    for (int64_t i = 0; i < lines.size(); ++i) {
        Array item = lines[i];
        std::string text = to_std(String(item[1]));
        // print() lines arrive with a trailing newline.
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
            text.pop_back();
        add(to_std(String(item[0])), text);
    }
}

std::vector<LogEntry> LogCapture::since(std::uint64_t since, std::size_t limit) {
    drain();
    std::vector<LogEntry> out;
    for (const auto &e : entries_) {
        if (e.seq >= since)
            out.push_back(e);
    }
    if (limit > 0 && out.size() > limit)
        out.erase(out.begin(), out.end() - static_cast<std::ptrdiff_t>(limit));
    return out;
}

std::size_t LogCapture::clear() {
    drain();
    const std::size_t n = entries_.size();
    entries_.clear();
    return n;
}

std::size_t LogCapture::remove_errors() {
    drain();
    const std::size_t before = entries_.size();
    std::deque<LogEntry> kept;
    for (auto &e : entries_) {
        if (e.source == "stdout")
            kept.push_back(std::move(e));
    }
    entries_.swap(kept);
    return before - entries_.size();
}

std::size_t LogCapture::remove_since(std::uint64_t since) {
    drain();
    std::size_t removed = 0;
    while (!entries_.empty() && entries_.back().seq >= since) {
        entries_.pop_back();
        ++removed;
    }
    return removed;
}

std::int64_t LogCapture::errors_since_baseline() {
    std::int64_t count = 0;
    for (const auto &e : since(error_baseline_)) {
        if (e.source == "error" || e.source == "script" || e.source == "shader" || e.source == "stderr")
            ++count;
    }
    return count;
}

void LogCapture::ignore_script_errors(godot::Object *script) {
    // A GDScript with no path reports its errors as gdscript://<instance id>.gd.
    ignored_scripts_.push_back("gdscript://" + std::to_string(static_cast<std::int64_t>(script->get_instance_id())) +
                               ".gd:");
    while (ignored_scripts_.size() > 256)
        ignored_scripts_.pop_front();
}

bool LogCapture::is_ignored_error(const std::string &text) const {
    for (const auto &path : ignored_scripts_) {
        if (text.find(path) != std::string::npos)
            return true;
    }
    return false;
}

json log_entry_json(const LogEntry &e) {
    return {{"seq", e.seq}, {"source", e.source}, {"text", e.text}, {"time_msec", e.time_msec}, {"origin", e.origin}};
}

} // namespace xo
