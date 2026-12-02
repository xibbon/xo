#include "test_runner.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <random>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/callable.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "godot_util.hpp"
#include "handlers/handlers.hpp"
#include "log_capture.hpp"

using namespace godot;

namespace xo {

namespace {

/// The time slice of one step(), so a long run does not freeze the editor.
constexpr std::uint64_t kSliceMsec = 20;

std::uint64_t now_msec() { return Time::get_singleton()->get_ticks_msec(); }

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// A glob with * and ?, not case-sensitive (XogotProjectFiles.globMatches).
bool glob(const std::string &text, const std::string &pattern) {
    return to_godot(text).matchn(to_godot(pattern));
}

std::string file_name(const std::string &path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string stem(const std::string &name) {
    return name.size() > 3 && name.compare(name.size() - 3, 3, ".gd") == 0 ? name.substr(0, name.size() - 3) : name;
}

bool ignored_directory(const String &path) {
    return FileAccess::file_exists(path.ends_with("/") ? path + String(".gdignore") : path + String("/.gdignore"));
}

/// Depth-first, sorted by name. Skips hidden entries, `addons`, `.godot` and
/// folders that have a .gdignore file.
void walk(const String &dir, std::vector<std::string> &out) {
    if (ignored_directory(dir))
        return;
    Ref<DirAccess> da = DirAccess::open(dir);
    if (da.is_null() || da->list_dir_begin() != OK)
        return;
    std::vector<std::pair<std::string, bool>> entries;
    for (String name = da->get_next(); !name.is_empty(); name = da->get_next()) {
        if (name == String(".") || name == String("..") || name.begins_with("."))
            continue;
        entries.emplace_back(to_std(name), da->current_is_dir());
    }
    da->list_dir_end();
    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return lower(a.first) < lower(b.first); });
    for (const auto &[name, is_dir] : entries) {
        if (is_dir && (name == "addons" || name == ".godot"))
            continue;
        const String full = dir.ends_with("/") ? dir + to_godot(name) : dir + String("/") + to_godot(name);
        if (is_dir)
            walk(full, out);
        else if (name.rfind("test_", 0) == 0 && name.size() > 3 && name.compare(name.size() - 3, 3, ".gd") == 0)
            out.push_back(to_std(full));
    }
}

bool suite_matches(const std::string &path, const std::optional<std::string> &class_name,
                   const std::vector<std::string> &filters) {
    if (filters.empty())
        return true;
    const std::string base = file_name(path);
    const std::string st = stem(base);
    return std::any_of(filters.begin(), filters.end(), [&](const std::string &f) {
        return f == path || f == base || f == st || path.find(f) != std::string::npos || (class_name && *class_name == f);
    });
}

bool test_selected(const std::string &name, const std::vector<std::string> &tests,
                   const std::vector<std::string> &exclude) {
    if (std::any_of(exclude.begin(), exclude.end(), [&](const auto &p) { return glob(name, p); }))
        return false;
    if (tests.empty())
        return true;
    return std::any_of(tests.begin(), tests.end(), [&](const auto &p) { return glob(name, p); });
}

/// Loading a suite reads and compiles it, so when each filter matches a file
/// name or path, only those suites load. A filter that matches no path can
/// match a class_name, and only a loaded suite has one, so then every suite
/// loads (the caller checks each suite against the filters again).
std::vector<std::string> filtered_paths(const std::string &root, const std::vector<std::string> &filters) {
    std::vector<std::string> all;
    walk(to_godot(root), all);
    if (filters.empty())
        return all;
    for (const auto &filter : filters) {
        const bool matches_a_path = std::any_of(all.begin(), all.end(), [&](const std::string &path) {
            return suite_matches(path, std::nullopt, {filter});
        });
        if (!matches_a_path)
            return all;
    }
    std::vector<std::string> by_path;
    for (const auto &path : all) {
        if (suite_matches(path, std::nullopt, filters))
            by_path.push_back(path);
    }
    return by_path;
}

std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r");
    if (b == std::string::npos)
        return "";
    return s.substr(b, s.find_last_not_of(" \t\r") - b + 1);
}

TestRun::Loaded load(const std::string &path) {
    TestRun::Loaded loaded;
    if (!FileAccess::file_exists(to_godot(path))) {
        loaded.setup_error = "could not load script";
        return loaded;
    }
    // Scripts that are not tools do not run in the editor, so the suite
    // compiles as an in-memory tool script. Its class_name goes away, so it
    // does not collide with the global class of the file.
    std::vector<std::string> lines;
    {
        const std::string source = to_std(FileAccess::get_file_as_string(to_godot(path)));
        std::string line;
        for (char c : source) {
            if (c == '\n') {
                lines.push_back(line);
                line.clear();
            } else {
                line += c;
            }
        }
        lines.push_back(line);
    }
    bool has_tool = false;
    for (auto &line : lines) {
        const std::string t = trim(line);
        if (t == "@tool")
            has_tool = true;
        if (t.rfind("class_name ", 0) != 0)
            continue;
        // `class_name Foo extends Node` is valid: remove only the declaration.
        std::size_t i = 11;
        while (i < t.size() && (t[i] == ' ' || t[i] == '\t'))
            ++i;
        std::size_t j = i;
        while (j < t.size() && t[j] != ' ' && t[j] != '\t')
            ++j;
        if (j > i)
            loaded.class_name = t.substr(i, j - i);
        const std::string rest = trim(t.substr(j));
        line = rest.empty() ? "# " + line : rest;
    }
    std::string source = has_tool ? "" : "@tool\n";
    loaded.line_offset = has_tool ? 0 : 1;
    for (std::size_t k = 0; k < lines.size(); ++k)
        source += (k ? "\n" : "") + lines[k];

    Ref<GDScript> script;
    script.instantiate();
    script->set_source_code(to_godot(source));
    loaded.script = script;
    LogCapture &log = LogCapture::get();
    log.drain();
    const std::uint64_t mark = log.next_seq();
    const Error rc = script->reload();
    if (rc != OK) {
        // The parse errors would count against the first test that runs.
        log.remove_since(mark);
        loaded.setup_error = "script does not compile (see `xo script check " + path + "`)";
        return loaded;
    }
    if (!script->can_instantiate()) {
        loaded.setup_error = "script cannot be instantiated";
        return loaded;
    }
    if (!loaded.class_name && has_method(script.ptr(), "get_global_name")) {
        const String global = script->call("get_global_name");
        if (!global.is_empty())
            loaded.class_name = to_std(global);
    }
    const TypedArray<Dictionary> methods = script->get_script_method_list();
    for (int64_t i = 0; i < methods.size(); ++i) {
        const Dictionary m = methods[i];
        const std::string name = to_std(String(m.get("name", "")));
        const Array args = m.get("args", Array());
        const Array defaults = m.get("default_args", Array());
        if (args.size() - defaults.size() != 0)
            continue;
        if (name.rfind("test_", 0) == 0) {
            if (std::find(loaded.tests.begin(), loaded.tests.end(), name) == loaded.tests.end())
                loaded.tests.push_back(name);
        } else if (name == "before_all" || name == "after_all" || name == "before_each" || name == "after_each") {
            loaded.hooks.insert(name);
        }
    }
    return loaded;
}

std::string uuid() {
    std::random_device rd;
    std::mt19937_64 gen((static_cast<std::uint64_t>(rd()) << 32) ^ rd() ^ now_msec());
    const std::uint64_t a = gen(), b = gen();
    char buf[40];
    std::snprintf(buf, sizeof buf, "%08X-%04X-4%03X-%04X-%012llX", static_cast<unsigned>(a >> 32),
                  static_cast<unsigned>((a >> 16) & 0xFFFF), static_cast<unsigned>(a & 0x0FFF),
                  static_cast<unsigned>(0x8000 | ((b >> 48) & 0x3FFF)),
                  static_cast<unsigned long long>(b & 0xFFFFFFFFFFFFull));
    return buf;
}

} // namespace

proto::TestListResult TestRun::list(const std::string &root, const std::vector<std::string> &suites) {
    proto::TestListResult result;
    result.root = root;
    for (const auto &path : filtered_paths(root, suites)) {
        Loaded loaded = load(path);
        if (!suite_matches(path, loaded.class_name, suites))
            continue;
        proto::TestSuiteInfo info;
        info.path = path;
        info.class_name = loaded.class_name;
        info.tests = loaded.tests;
        info.setup_error = loaded.setup_error;
        result.suites.push_back(std::move(info));
    }
    return result;
}

TestRun::TestRun(Options options) : options_(std::move(options)) {
    run_start_msec_ = now_msec();
    deadline_msec_ = run_start_msec_ + static_cast<std::uint64_t>(options_.timeout_ms);
    started_at_ = to_std(Time::get_singleton()->get_datetime_string_from_system(true)) + "Z";
    for (const auto &path : filtered_paths(options_.root, options_.suites)) {
        Loaded loaded = load(path);
        if (!suite_matches(path, loaded.class_name, options_.suites))
            continue;
        // A suite is left out only by its file name or class_name (glob),
        // never by a part of its path, so a test exclude cannot drop a suite.
        const std::string base = file_name(path);
        const std::string st = stem(base);
        const bool excluded = std::any_of(options_.exclude.begin(), options_.exclude.end(), [&](const auto &p) {
            return glob(base, p) || glob(st, p) || (loaded.class_name && glob(*loaded.class_name, p));
        });
        if (excluded)
            continue;
        std::vector<std::string> selected;
        for (const auto &name : loaded.tests) {
            if (test_selected(name, options_.tests, options_.exclude))
                selected.push_back(name);
        }
        if (selected.empty() && !loaded.setup_error)
            continue;
        suites_.push_back({path, std::move(loaded), std::move(selected)});
    }
}

TestRun::~TestRun() {
    if (host_ != nullptr) {
        if (Node *parent = host_->get_parent())
            parent->remove_child(host_);
        host_->queue_free();
    }
}

bool TestRun::step() {
    const std::uint64_t slice_end = now_msec() + kSliceMsec;
    while (!done_) {
        if (waiting_) {
            Waiting &w = *waiting_;
            const bool finished = w.awaiter->finished;
            const bool timed_out = !finished && now_msec() >= w.deadline_msec;
            if (!finished && !timed_out)
                return false;
            // Godot 4.4 has no Logger: the output comes from the Output
            // panel, and the editor adds print() lines to it with
            // call_deferred, after the call. So wait one frame for them.
            if (finished && !LogCapture::get().available()) {
                const std::uint64_t frame = Engine::get_singleton()->get_process_frames();
                if (w.collect_frame == 0)
                    w.collect_frame = frame + 1;
                if (frame < w.collect_frame)
                    return false;
            }
            if (timed_out) {
                Object *state = w.state;
                const Callable done(w.awaiter.ptr(), "on_completed");
                if (state != nullptr && state->is_connected("completed", done))
                    state->disconnect("completed", done);
            }
            const Waiting ended = w;
            waiting_.reset();
            handle(finish_invoke(ended.awaiter->value, ended.start_msec, ended.mark, timed_out, ended.budget_ms));
        } else {
            advance();
        }
        if (waiting_ || now_msec() >= slice_end)
            return done_;
    }
    return true;
}

void TestRun::invoke(const std::string &method) {
    const std::uint64_t mark = output_log_mark();
    const std::uint64_t start = now_msec();
    Object *object = instance_;
    const Variant value = object->call(to_godot(method));
    Object *state = value.get_type() == Variant::OBJECT ? static_cast<Object *>(value) : nullptr;
    if (state == nullptr || state->get_class() != String("GDScriptFunctionState")) {
        if (LogCapture::get().available()) {
            handle(finish_invoke(value, start, mark, false, options_.per_test_timeout_ms));
            return;
        }
        // 4.4: the result is known, but the output arrives on the next frame.
        Waiting w;
        w.awaiter.instantiate();
        w.awaiter->finished = true;
        w.awaiter->value = value;
        w.start_msec = start;
        w.mark = mark;
        w.budget_ms = options_.per_test_timeout_ms;
        w.deadline_msec = now_msec() + static_cast<std::uint64_t>(w.budget_ms);
        waiting_ = w;
        return;
    }
    const std::uint64_t now = now_msec();
    const std::int64_t left = deadline_msec_ > now ? static_cast<std::int64_t>(deadline_msec_ - now) : 1;
    Waiting w;
    w.awaiter.instantiate();
    w.state = value;
    w.start_msec = start;
    w.mark = mark;
    w.budget_ms = std::min(options_.per_test_timeout_ms, std::max<std::int64_t>(1, left));
    w.deadline_msec = now + static_cast<std::uint64_t>(w.budget_ms);
    state->connect("completed", Callable(w.awaiter.ptr(), "on_completed"), Object::CONNECT_ONE_SHOT);
    waiting_ = w;
}

/// The suite runs from memory, so Godot names it "gdscript://<id>.gd".
/// Replaces that name with the file path, and the line with the file line.
std::string TestRun::source_locations(const std::string &text, const Suite &suite) const {
    if (suite.loaded.script.is_null())
        return text;
    const std::string name =
        "gdscript://" + std::to_string(static_cast<std::int64_t>(suite.loaded.script->get_instance_id())) + ".gd:";
    std::string out;
    std::size_t from = 0;
    for (;;) {
        const std::size_t at = text.find(name, from);
        if (at == std::string::npos) {
            out += text.substr(from);
            return out;
        }
        std::size_t end = at + name.size();
        std::int64_t line = 0;
        while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end])))
            line = line * 10 + (text[end++] - '0');
        out += text.substr(from, at - from) + suite.path + ":" +
               std::to_string(std::max<std::int64_t>(1, line - suite.loaded.line_offset));
        from = end;
    }
}

TestRun::Outcome TestRun::finish_invoke(const Variant &value, std::uint64_t start_msec, std::uint64_t mark,
                                        bool timed_out, std::int64_t budget_ms) {
    Outcome out;
    const Suite &suite = suites_[suite_index_];
    // Only the lines logged during this call count (on 4.4, the lines that
    // the Output panel got during the call).
    for (const LogEntry &e : output_log_since(mark)) {
        if (e.origin != "editor")
            continue; // output of a game that runs at the same time
        const std::string text = source_locations(e.text, suite);
        if (e.source == "error" || e.source == "shader")
            out.errors.push_back("ERROR: " + text);
        else if (e.source == "script")
            out.errors.push_back("SCRIPT ERROR: " + text);
        else if (e.source == "warning")
            out.output.push_back("WARNING: " + text);
        else
            out.output.push_back(text);
    }
    out.duration_ms = static_cast<std::int64_t>(now_msec() - start_msec);
    if (timed_out) {
        out.hit_run_deadline = now_msec() >= deadline_msec_;
        out.status = "timeout";
        out.message = out.hit_run_deadline ? "run timeout reached after " + std::to_string(budget_ms) + " ms"
                                           : "did not finish within " + std::to_string(budget_ms) + " ms";
        return out;
    }
    if (!out.errors.empty()) {
        out.status = "error";
        out.message = out.errors.front();
        return out;
    }
    if (value.get_type() == Variant::BOOL && !static_cast<bool>(value)) {
        out.status = "failed";
        out.message = "returned false";
        out.errors.clear();
    } else if (value.get_type() == Variant::STRING) {
        out.status = "failed";
        out.message = to_std(String(value));
        out.errors.clear();
    }
    return out;
}

void TestRun::advance() {
    if (suite_index_ >= suites_.size()) {
        finish_run();
        return;
    }
    Suite &suite = suites_[suite_index_];
    switch (phase_) {
    case Phase::Start:
        start_suite();
        return;
    case Phase::NextTest:
        if (test_index_ >= suite.tests.size()) {
            if (suite.loaded.hooks.count("after_all")) {
                phase_ = Phase::AfterAll;
                invoke("after_all");
            } else {
                end_suite("", std::nullopt);
            }
            return;
        }
        if (now_msec() >= deadline_msec_) {
            ran_out_ = true;
            Outcome skipped;
            skipped.status = "skipped";
            skipped.message = "run timeout reached";
            record(suite.tests[test_index_++], skipped);
            return;
        }
        if (suite.loaded.hooks.count("before_each")) {
            phase_ = Phase::BeforeEach;
            invoke("before_each");
        } else {
            phase_ = Phase::Test;
            invoke(suite.tests[test_index_]);
        }
        return;
    default:
        return; // the other phases continue in handle()
    }
}

void TestRun::start_suite() {
    Suite &suite = suites_[suite_index_];
    suite_start_msec_ = now_msec();
    results_.clear();
    ran_out_ = false;
    test_index_ = 0;
    if (suite.loaded.setup_error) {
        end_suite("error", suite.loaded.setup_error);
        return;
    }
    instance_ = suite.loaded.script->call("new");
    Object *object = instance_;
    if (object == nullptr) {
        end_suite("error", std::string("could not instantiate the suite"));
        return;
    }
    if (Node *node = Object::cast_to<Node>(object)) {
        if (auto *tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop())) {
            host_ = memnew(Node);
            host_->set_name("XoTestHost");
            tree->get_root()->add_child(host_);
            host_->add_child(node);
        }
    }
    if (suite.loaded.hooks.count("before_all")) {
        phase_ = Phase::BeforeAll;
        invoke("before_all");
    } else {
        phase_ = Phase::NextTest;
    }
}

void TestRun::record(const std::string &name, const Outcome &o) {
    proto::TestCaseResult r;
    r.name = name;
    r.status = o.status;
    r.message = o.message;
    r.errors = o.errors;
    r.output = o.output;
    r.duration_ms = o.duration_ms;
    results_.push_back(std::move(r));
}

void TestRun::handle(const Outcome &outcome) {
    Suite &suite = suites_[suite_index_];
    switch (phase_) {
    case Phase::BeforeAll:
        if (outcome.status != "passed") {
            // The selected tests stay in the report as errors, so the summary
            // total and errors agree.
            for (const auto &name : suite.tests) {
                Outcome blocked = outcome;
                blocked.status = "error";
                blocked.message = "before_all failed";
                blocked.duration_ms = 0;
                record(name, blocked);
            }
            std::string detail = outcome.message.value_or("");
            if (detail.empty()) {
                for (std::size_t i = 0; i < outcome.errors.size(); ++i)
                    detail += (i ? "; " : "") + outcome.errors[i];
            }
            end_suite("error", "before_all: " + detail);
            return;
        }
        phase_ = Phase::NextTest;
        return;
    case Phase::BeforeEach:
        if (outcome.status != "passed") {
            Outcome failed = outcome;
            failed.status = "error";
            failed.message = "before_each failed";
            record(suite.tests[test_index_++], failed);
            phase_ = Phase::NextTest;
            return;
        }
        phase_ = Phase::Test;
        invoke(suite.tests[test_index_]);
        return;
    case Phase::Test:
        current_ = outcome;
        if (outcome.hit_run_deadline)
            ran_out_ = true;
        if (suite.loaded.hooks.count("after_each")) {
            phase_ = Phase::AfterEach;
            invoke("after_each");
            return;
        }
        record(suite.tests[test_index_++], current_);
        phase_ = Phase::NextTest;
        return;
    case Phase::AfterEach:
        if (outcome.status != "passed" && current_.status == "passed") {
            current_.status = "error";
            current_.message = "after_each failed";
            current_.errors = outcome.errors;
            current_.output.insert(current_.output.end(), outcome.output.begin(), outcome.output.end());
        }
        record(suite.tests[test_index_++], current_);
        phase_ = Phase::NextTest;
        return;
    case Phase::AfterAll:
        end_suite("", std::nullopt);
        return;
    default:
        return;
    }
}

void TestRun::end_suite(const std::string &forced_status, const std::optional<std::string> &setup_error) {
    Suite &suite = suites_[suite_index_];
    std::string status = forced_status;
    if (status.empty()) {
        auto has = [&](const char *s) {
            return std::any_of(results_.begin(), results_.end(), [&](const auto &r) { return r.status == s; });
        };
        if (has("error"))
            status = "error";
        else if (has("failed") || has("timeout"))
            status = "failed";
        else if (ran_out_)
            status = "timeout";
        else
            status = "passed";
    }
    proto::TestSuiteResult r;
    r.path = suite.path;
    r.class_name = suite.loaded.class_name;
    r.status = status;
    r.duration_ms = static_cast<std::int64_t>(now_msec() - suite_start_msec_);
    r.setup_error = setup_error;
    r.tests = results_;
    result_.suites.push_back(std::move(r));
    if (ran_out_)
        partial_ = true;

    if (host_ != nullptr) {
        if (Node *parent = host_->get_parent())
            parent->remove_child(host_);
        host_->queue_free();
        host_ = nullptr;
    }
    instance_ = Variant();
    results_.clear();
    ++suite_index_;
    phase_ = Phase::Start;
}

void TestRun::finish_run() {
    done_ = true;
    proto::TestSummary summary;
    for (const auto &suite : result_.suites) {
        for (const auto &t : suite.tests) {
            ++summary.total;
            if (t.status == "passed")
                ++summary.passed;
            else if (t.status == "failed")
                ++summary.failed;
            else if (t.status == "error")
                ++summary.errors;
            else if (t.status == "timeout")
                ++summary.timed_out;
            else if (t.status == "skipped")
                ++summary.skipped;
        }
        // A suite that could not start counts once: through its blocked
        // tests, or, when it has none, by itself.
        if (suite.setup_error && suite.tests.empty())
            ++summary.errors;
    }
    result_.summary = summary;
    if (partial_)
        result_.status = "timeout";
    else if (summary.errors > 0)
        result_.status = "error";
    else if (summary.failed > 0 || summary.timed_out > 0)
        result_.status = "failed";
    else
        result_.status = "passed";
    result_.run_id = uuid();
    result_.started_at = started_at_;
    result_.duration_ms = static_cast<std::int64_t>(now_msec() - run_start_msec_);
    result_.partial = partial_;
    result_.root = options_.root;
}

} // namespace xo
