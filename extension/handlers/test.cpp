// test list/run/last (port of testList, testRun and testLast in
// Xogot/Mac/XogotRemoteControl.swift).
#include <memory>

#include "../editor_util.hpp"
#include "../test_runner.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

namespace xo {

namespace {

std::string test_root(const std::optional<std::string> &raw) {
    const std::string root = trim(raw.value_or(""));
    if (root.empty())
        return "res://";
    if (root.find("://") != std::string::npos && root.rfind("res://", 0) != 0)
        fail("Test root must be a res:// path");
    const std::string path = res_path(root);
    ensure_inside_project(path);
    return path;
}

struct TestState {
    std::shared_ptr<TestRun> running;
    std::optional<proto::TestRunResult> last;
};

} // namespace

void register_test_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    auto state = std::make_shared<TestState>();

    d.on<proto::method::testList>(
        [](const proto::TestListRequest &req) { return TestRun::list(test_root(req.root), req.suites); });

    d.on_async<proto::method::testRun>([p = &plugin, state](const proto::TestRunRequest &req, const Reply &reply) {
        if (state->running)
            fail("a test run is already in progress");
        TestRun::Options options;
        options.root = test_root(req.root);
        options.suites = req.suites;
        options.tests = req.tests;
        options.exclude = req.exclude;
        if (req.timeout_ms && *req.timeout_ms > 0)
            options.timeout_ms = *req.timeout_ms;
        if (req.per_test_timeout_ms && *req.per_test_timeout_ms > 0)
            options.per_test_timeout_ms = *req.per_test_timeout_ms;
        auto run = std::make_shared<TestRun>(options);
        state->running = run;
        p->dispatcher().add_poller([state, run, reply] {
            bool finished = true;
            try {
                finished = run->step();
            } catch (const std::exception &e) {
                state->running.reset();
                reply.fail(err::Internal, e.what());
                return true;
            }
            if (!finished)
                return false;
            state->last = run->result();
            state->running.reset();
            reply.ok(json(run->result()));
            return true;
        });
    });

    d.on<proto::method::testLast>([state](const proto::Empty &) {
        if (!state->last)
            fail("No test run has been recorded yet; run `xo test run` first");
        return *state->last;
    });
}

} // namespace xo
