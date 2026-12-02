// Finds the `test_*.gd` suites of the project and runs them in the editor
// process. Port of Xogot/Editor/Automation/GDScriptTestRunner.swift.
//
// A suite is a script that can be instantiated. Each `test_*` method with no
// required arguments is a test. The optional hooks are before_all, after_all,
// before_each and after_each. A test fails when it returns false or a String.
// It has an error when an error is logged while it runs (script errors,
// failed assert()). It times out when an awaited coroutine does not finish in
// time. Errors are found through the Logger capture, so Godot 4.4 does not
// see them.
//
// Tests can await, so a run is a state machine: step() runs until a test
// waits, or until its time slice ends, and the editor calls it again on the
// next frame.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <godot_cpp/classes/gd_script.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/variant.hpp>

#include "awaiter.hpp"
#include "xo_protocol.hpp"

namespace xo {

class TestRun {
public:
    struct Options {
        std::string root = "res://";
        std::vector<std::string> suites;
        std::vector<std::string> tests;
        std::vector<std::string> exclude;
        std::int64_t timeout_ms = 300000;
        std::int64_t per_test_timeout_ms = 30000;
    };

    static proto::TestListResult list(const std::string &root, const std::vector<std::string> &suites);

    explicit TestRun(Options options);
    ~TestRun();

    /// Runs until a test waits or the time slice ends. True when the run is complete.
    bool step();
    const proto::TestRunResult &result() const { return result_; }

    struct Loaded {
        godot::Ref<godot::GDScript> script;
        std::optional<std::string> class_name;
        std::vector<std::string> tests;
        std::set<std::string> hooks;
        std::optional<std::string> setup_error;
        /// 1 when the runner added an "@tool" line at the top.
        int line_offset = 0;
    };

private:
    struct Outcome {
        std::string status = "passed";
        std::optional<std::string> message;
        std::vector<std::string> errors;
        std::vector<std::string> output;
        std::int64_t duration_ms = 0;
        bool hit_run_deadline = false;
    };

    enum class Phase { Start, BeforeAll, NextTest, BeforeEach, Test, AfterEach, AfterAll };

    struct Suite {
        std::string path;
        Loaded loaded;
        std::vector<std::string> tests;
    };

    struct Waiting {
        godot::Ref<XoAwaiter> awaiter;
        godot::Variant state;
        std::uint64_t start_msec = 0;
        std::uint64_t deadline_msec = 0;
        std::uint64_t mark = 0;
        std::int64_t budget_ms = 0;
        /// On 4.4 the output is collected one frame after the call ends
        /// (see step()); 0 until the call ends.
        std::uint64_t collect_frame = 0;
    };

    void advance();
    void invoke(const std::string &method);
    void handle(const Outcome &outcome);
    Outcome finish_invoke(const godot::Variant &value, std::uint64_t start_msec, std::uint64_t mark, bool timed_out,
                          std::int64_t budget_ms);
    void start_suite();
    void end_suite(const std::string &status, const std::optional<std::string> &setup_error);
    void finish_run();
    void record(const std::string &name, const Outcome &outcome);
    std::string source_locations(const std::string &text, const Suite &suite) const;

    Options options_;
    std::uint64_t run_start_msec_ = 0;
    std::uint64_t deadline_msec_ = 0;
    std::string started_at_;
    std::vector<Suite> suites_;
    std::size_t suite_index_ = 0;
    bool partial_ = false;
    bool done_ = false;

    // The suite that runs now.
    Phase phase_ = Phase::Start;
    std::uint64_t suite_start_msec_ = 0;
    godot::Variant instance_;
    godot::Node *host_ = nullptr;
    std::size_t test_index_ = 0;
    bool ran_out_ = false;
    Outcome current_;
    std::vector<proto::TestCaseResult> results_;
    std::optional<Waiting> waiting_;

    proto::TestRunResult result_;
};

} // namespace xo
