// Captures engine output (print, push_error, script errors) with sequence
// numbers, so `eval` can return its output and `editor output` can page by cursor.
//
// Godot 4.5+ has Logger and OS.add_logger. We build against the 4.4 headers,
// so the logger is a small GDScript that extends Logger, created at run time
// and registered by name. On 4.4 the capture is not available.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/classes/ref.hpp>

#include "protocol.hpp"

namespace xo {

struct LogEntry {
    std::uint64_t seq = 0;
    std::string source; // stdout, stderr, error, warning, script, shader
    std::string text;
    std::int64_t time_msec = 0;
    std::string origin = "editor"; // editor, or game (output that the debugger forwards)
};

class LogCapture {
public:
    static LogCapture &get();

    /// Registers the logger when the engine supports it. Safe to call again.
    void start();
    void stop();
    bool available() const { return available_; }

    /// Main thread: moves new lines from the logger into the buffer.
    void drain();

    /// The sequence number the next entry will get.
    std::uint64_t next_seq() const { return next_seq_; }

    /// Entries with seq >= since (drains first).
    std::vector<LogEntry> since(std::uint64_t since, std::size_t limit = 0);

    std::size_t clear();
    /// The number of entries in the buffer.
    std::size_t size() const { return entries_.size(); }
    /// Removes the error and warning entries (every source other than stdout).
    std::size_t remove_errors();
    /// Removes the entries with seq >= since. eval uses it to drop the errors
    /// of a compile attempt that it expected to fail.
    std::size_t remove_since(std::uint64_t since);

    /// Main thread: adds an entry that did not come through the logger, such
    /// as game output from the remote debugger. When the capture is not
    /// available (Godot 4.4), only game output is kept: `editor output` reads
    /// the Output panel there.
    void append(const std::string &source, const std::string &text, const std::string &origin);

    /// The errors of this script are expected (a compile attempt of eval).
    /// remove_since() drops them from the capture; on 4.4 the Output panel
    /// has them too, and output_log_entries() skips them there.
    void ignore_script_errors(godot::Object *script);
    /// True when the text is an error of a script that ignore_script_errors() named.
    bool is_ignored_error(const std::string &text) const;

    /// editorState.new_errors_since_last_request counts the errors from this
    /// seq on. Every request except ping, info and debugConsole moves it.
    std::uint64_t error_baseline() const { return error_baseline_; }
    void set_error_baseline(std::uint64_t seq) { error_baseline_ = seq; }
    /// Errors (not warnings) and stderr lines with seq >= error_baseline().
    std::int64_t errors_since_baseline();

private:
    void add(const std::string &source, const std::string &text, const std::string &origin = "editor");

    godot::Ref<godot::RefCounted> logger_;
    bool available_ = false;
    std::deque<LogEntry> entries_;
    std::uint64_t next_seq_ = 1;
    std::uint64_t error_baseline_ = 0;
    std::deque<std::string> ignored_scripts_; // "gdscript://<id>.gd"
    static constexpr std::size_t kMaxEntries = 20000;
};

json log_entry_json(const LogEntry &e);

} // namespace xo
