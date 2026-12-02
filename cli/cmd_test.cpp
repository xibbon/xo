// test verbs (port of CommandsXo/xoCmdTest.swift).
#include <algorithm>
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

/// The editor stops a run after this time when the request has no timeout
/// (GDScriptTestRunner.Options.timeoutMs in the Swift xo).
constexpr std::int64_t kDefaultRunTimeoutMs = 300000;

std::string text_at(const json &object, const char *key) {
    return object.is_object() && object.contains(key) ? field_text(object[key]) : "";
}

std::string joined(const json &values, const std::string &separator) {
    std::string out;
    if (!values.is_array())
        return out;
    for (const auto &v : values)
        out += (out.empty() ? "" : separator) + field_text(v);
    return out;
}

std::optional<std::int64_t> seconds_to_ms(const std::optional<double> &seconds) {
    if (!seconds)
        return std::nullopt;
    return static_cast<std::int64_t>(std::min(std::max(*seconds, 0.0), 86400.0) * 1000);
}

/// The last path component: "res://tests/test_a.gd" gives "test_a.gd".
std::string last_component(const std::string &path) {
    std::string p = path;
    while (p.size() > 1 && p.back() == '/')
        p.pop_back();
    const auto slash = p.find_last_of('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

Fields suite_info_fields(const json &s) {
    return {
        {"path", text_at(s, "path")},
        {"class_name", text_at(s, "class_name")},
        {"tests", joined(s.value("tests", json::array()), ", ")},
        {"setup_error", text_at(s, "setup_error")},
    };
}

/// One test with the path of its suite (XogotTestCaseRow in the Swift xo).
json case_row(const std::string &suite, const json &test) {
    json row = {
        {"suite", suite},
        {"name", test.value("name", json(""))},
        {"status", test.value("status", json(""))},
        {"errors", test.value("errors", json::array())},
        {"output", test.value("output", json::array())},
        {"duration_ms", test.value("duration_ms", json(0))},
    };
    if (test.contains("message") && !test["message"].is_null())
        row["message"] = test["message"];
    return row;
}

Fields case_row_fields(const json &row) {
    std::string message = text_at(row, "message");
    if (!row.contains("message")) {
        const json errors = row.value("errors", json::array());
        if (!errors.empty())
            message = field_text(errors.front());
    }
    return {
        {"suite", last_component(row.value("suite", ""))},
        {"test", text_at(row, "name")},
        {"status", text_at(row, "status")},
        {"message", message},
        {"duration_ms", text_at(row, "duration_ms")},
    };
}

void print_test_run(const json &result, bool full) {
    const json suites = result.value("suites", json::array());
    json rows = json::array();
    json problems = json::array();
    json setup_errors = json::array();
    for (const auto &suite : suites) {
        const std::string path = suite.value("path", "");
        for (const auto &test : suite.value("tests", json::array())) {
            json row = case_row(path, test);
            if (row.value("status", "") != "passed")
                problems.push_back(row);
            rows.push_back(std::move(row));
        }
        if (suite.contains("setup_error") && suite["setup_error"].is_string())
            setup_errors.push_back(path + ": " + suite["setup_error"].get<std::string>());
    }

    if (options().format() == OutputFormat::Json) {
        if (full) {
            print_json(result);
        } else {
            // Compact JSON: the summary and only the tests that did not pass.
            print_json({
                {"run_id", result.value("run_id", json(""))},
                {"status", result.value("status", json(""))},
                {"partial", result.value("partial", json(false))},
                {"duration_ms", result.value("duration_ms", json(0))},
                {"summary", result.value("summary", json::object())},
                {"problems", problems},
                {"setup_errors", setup_errors},
            });
        }
        return;
    }

    const json summary = result.value("summary", json::object());
    print_object(result, {
                             {"status", text_at(result, "status")},
                             {"total", text_at(summary, "total")},
                             {"passed", text_at(summary, "passed")},
                             {"failed", text_at(summary, "failed")},
                             {"errors", text_at(summary, "errors")},
                             {"timed_out", text_at(summary, "timed_out")},
                             {"skipped", text_at(summary, "skipped")},
                             {"partial", text_at(result, "partial")},
                             {"duration_ms", text_at(result, "duration_ms")},
                             {"suites", std::to_string(suites.size())},
                             {"root", text_at(result, "root")},
                         });
    const json &shown = full ? rows : problems;
    if (!shown.empty()) {
        std::vector<Fields> table;
        for (const auto &row : shown)
            table.push_back(case_row_fields(row));
        print_list(shown, table);
    }
    for (const auto &line : setup_errors)
        diag("setup error: " + line.get<std::string>());
}

const char *const kRootHelp = "Directory to search, such as res://tests. Defaults to res://.";
const char *const kSuiteHelp = "Only suites whose file name, path, or class_name matches.";

} // namespace

void add_test_commands(CLI::App &app) {
    auto *test = app.add_subcommand("test", "Discover and run the project's GDScript test suites in the editor.");
    test->require_subcommand(1);

    struct ListArgs {
        std::optional<std::string> root;
        std::vector<std::string> suites;
    };
    auto la = std::make_shared<ListArgs>();
    auto *list = test->add_subcommand("list", "List test suites and their tests.");
    list->add_option("--root", la->root, kRootHelp);
    list->add_option("--suite", la->suites, kSuiteHelp);
    list->callback([la] {
        proto::TestListRequest req;
        req.root = la->root;
        req.suites = la->suites;
        const json result = call<proto::method::testList>(req);
        if (options().format() == OutputFormat::Json) {
            print_json(result);
            return;
        }
        const json suites = result.value("suites", json::array());
        std::vector<Fields> rows;
        for (const auto &s : suites)
            rows.push_back(suite_info_fields(s));
        print_list(suites, rows);
    });

    struct RunArgs {
        std::optional<std::string> root;
        std::vector<std::string> suites, tests, exclude;
        std::optional<double> timeout, per_test_timeout;
        bool full = false;
    };
    auto ra = std::make_shared<RunArgs>();
    auto *run = test->add_subcommand("run", "Run test suites and report a summary; exit code 40 unless everything passed.");
    run->add_option("--root", ra->root, kRootHelp);
    run->add_option("--suite", ra->suites, kSuiteHelp);
    run->add_option("--test", ra->tests, "Only tests whose name matches (glob with *).");
    run->add_option("--exclude", ra->exclude, "Skip tests (and suites) matching these names (glob with *).");
    run->add_option("--timeout", ra->timeout,
                    "Seconds for the whole run, checked between tests and while awaiting; a test that loops without "
                    "awaiting cannot be interrupted.");
    run->add_option("--per-test-timeout", ra->per_test_timeout,
                    "Seconds an awaiting test may take before it is marked timeout (synchronous tests cannot be "
                    "interrupted).");
    run->add_flag("--full", ra->full, "Print every test, not only the summary.");
    run->callback([ra] {
        proto::TestRunRequest req;
        req.root = ra->root;
        req.suites = ra->suites;
        req.tests = ra->tests;
        req.exclude = ra->exclude;
        req.timeout_ms = seconds_to_ms(ra->timeout);
        req.per_test_timeout_ms = seconds_to_ms(ra->per_test_timeout);
        // The editor replies when the run ends. Wait longer than the run can take.
        const std::int64_t run_ms = req.timeout_ms && *req.timeout_ms > 0 ? *req.timeout_ms : kDefaultRunTimeoutMs;
        const int timeout = std::max(options().timeout_ms,
                                     static_cast<int>(std::min<std::int64_t>(run_ms + 30000, 0x7fffffff)));
        const json result = call<proto::method::testRun>(req, std::nullopt, timeout);
        print_test_run(result, ra->full);
        if (result.value("status", "") != "passed")
            throw XoError("", exit_code::TestsFailed);
    });

    auto full = std::make_shared<bool>(false);
    auto *last = test->add_subcommand("last", "Show the report of the previous test run.");
    last->add_flag("--full", *full, "Print every test, not only the summary.");
    last->callback([full] { print_test_run(call<proto::method::testLast>({}), *full); });

    // After the subcommands, so they do not copy it.
    test->footer("A suite is any `test_*.gd` script; each `test_*` method with no required arguments is a test. "
                 "Return `false` or a String to fail a test; logged errors and failed `assert()`s count as errors; "
                 "awaited coroutines are bounded by --per-test-timeout.");
}

} // namespace xo::cli
