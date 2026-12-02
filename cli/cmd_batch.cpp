// batch (port of CommandsXo/xoCmdBatch.swift).
//
// Each step is parsed by a new copy of the real command tree. The command runs
// until it sends its first request; the recorder keeps that request and stops
// the command. All the requests then go to the editor as one `batch` request.
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>

#include "commands.hpp"
#include "context.hpp"
#include "paths.hpp"

namespace xo::cli {

namespace {

std::set<std::string> &local_commands() {
    static std::set<std::string> names;
    return names;
}

} // namespace

CLI::App *add_local_command(CLI::App &app, const std::string &name, const std::string &description) {
    local_commands().insert(name);
    return app.add_subcommand(name, description);
}

bool is_local_command(const std::string &name) { return local_commands().count(name) != 0; }

namespace {

struct StepInput {
    std::vector<std::string> args;
    std::optional<std::string> label;
};

struct BatchInput {
    std::vector<StepInput> steps;
    std::optional<bool> rollback;
    std::optional<bool> stop_on_failure;
    std::optional<bool> strict;
};

StepInput parse_step(const json &j) {
    StepInput step;
    if (j.is_array()) {
        step.args = j.get<std::vector<std::string>>();
        return step;
    }
    if (!j.is_object() || !j.contains("args"))
        throw XoError("each step must be an argv array or an object with \"args\"", exit_code::Usage);
    step.args = j.at("args").get<std::vector<std::string>>();
    if (j.contains("label") && j["label"].is_string())
        step.label = j["label"].get<std::string>();
    return step;
}

BatchInput parse_input(const std::string &text) {
    json j;
    try {
        j = json::parse(text);
    } catch (const json::exception &e) {
        throw XoError(std::string("the batch is not valid JSON: ") + e.what(), exit_code::Usage);
    }
    BatchInput input;
    try {
        const json &steps = j.is_array() ? j : j.at("steps");
        for (const auto &s : steps)
            input.steps.push_back(parse_step(s));
        if (j.is_object()) {
            if (j.contains("rollback"))
                input.rollback = j["rollback"].get<bool>();
            if (j.contains("stop_on_failure"))
                input.stop_on_failure = j["stop_on_failure"].get<bool>();
            if (j.contains("strict"))
                input.strict = j["strict"].get<bool>();
        }
    } catch (const json::exception &e) {
        throw XoError(std::string("the batch JSON has the wrong shape: ") + e.what(), exit_code::Usage);
    }
    if (input.steps.empty())
        throw XoError("The batch has no steps.", exit_code::Usage);
    return input;
}

/// The subcommand path of a step, without the root options (see
/// batchCommandTokens in xoCmdBatch.swift).
std::vector<std::string> command_tokens(const std::vector<std::string> &args) {
    static const std::set<std::string> value_options = {"--output", "--app", "--connect", "--token", "--timeout"};
    std::vector<std::string> tokens;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (!args[i].empty() && args[i][0] == '-') {
            if (value_options.count(args[i]))
                ++i;
            continue;
        }
        tokens.push_back(args[i]);
    }
    return tokens;
}

/// Steps that the recorder must not start: they act on the client or the
/// host before they send, or they send more than one request.
std::optional<std::string> unrecordable(const std::vector<std::string> &tokens) {
    if (tokens.empty() || tokens[0].empty())
        return "empty step";
    const std::string &first = tokens[0];
    if (first == "batch")
        return "batch steps cannot nest batch";
    if (first == "help" || is_local_command(first))
        return "`" + first + "` acts on the CLI or the host, not the editor, and cannot be batched";
    if (first == "game")
        return "`game` commands drive the running game and cannot be batched";
    if (tokens.size() >= 3 && first == "node" && tokens[1] == "group" && (tokens[2] == "add" || tokens[2] == "remove"))
        return "`node group add/remove` sends two requests; use `node group set` in a batch";
    if (tokens.size() >= 2 && first == "file" && tokens[1] == "get")
        return "`file get` writes a local file and cannot be batched";
    if (tokens.size() >= 2 && first == "editor" && tokens[1] == "screenshot")
        return "`editor screenshot` writes local files and cannot be batched";
    return std::nullopt;
}

/// Runs the command in `args` until its first request.
RecordedRequest record_step(const std::vector<std::string> &args) {
    if (auto reason = unrecordable(command_tokens(args)))
        throw XoError(*reason);

    const GlobalOptions saved = options();
    std::optional<RecordedRequest> recorded;
    set_request_recorder(&recorded);
    struct Restore {
        GlobalOptions saved;
        ~Restore() {
            set_request_recorder(nullptr);
            options() = saved;
        }
    } restore{saved};

    CLI::App app{"xo batch step", "xo"};
    build_cli(app);
    std::vector<std::string> reversed(args.rbegin(), args.rend());
    try {
        app.parse(reversed);
    } catch (const RequestRecorded &) {
        if (options().app != saved.app || options().connect != saved.connect)
            throw XoError("--app and --connect are not allowed inside a batch step");
        return *recorded;
    } catch (const CLI::ParseError &e) {
        std::ostringstream out, err;
        app.exit(e, out, err);
        std::string message = err.str().empty() ? out.str() : err.str();
        while (!message.empty() && (message.back() == '\n' || message.back() == ' '))
            message.pop_back();
        throw XoError(message.empty() ? e.what() : message);
    }
    throw XoError("this command sends no editor request and cannot be batched");
}

Fields rejection_fields(const json &step) {
    return fields_of(step, {"index", "command", "error"});
}

Fields step_fields(const json &step) {
    Fields f;
    f.emplace_back("index", field_text(step.value("index", json())));
    f.emplace_back("command", field_text(step.value("command", step.value("request_summary", json()))));
    f.emplace_back("status", field_text(step.value("status", json())));
    f.emplace_back("capability", field_text(step.value("capability", json())));
    f.emplace_back("undo_actions", field_text(step.value("undo_actions_committed", json())));
    f.emplace_back("error", field_text(step.value("error", json())));
    return f;
}

std::string join(const std::vector<std::string> &args) {
    std::string out;
    for (const auto &a : args)
        out += (out.empty() ? "" : " ") + a;
    return out;
}

} // namespace

void add_batch_command(CLI::App &app) {
    struct BatchArgs {
        std::string file;
        std::string json_text;
        bool dry_run = false;
        bool no_rollback = false;
        bool continue_on_failure = false;
        bool strict = false;
    };
    auto a = std::make_shared<BatchArgs>();
    auto *batch = app.add_subcommand(
        "batch", "Run several xo commands as one operation, validated first and rolled back on failure.");
    batch->footer(
        "Input is JSON: {\"steps\": [{\"args\": [\"node\",\"create\",\"/Main/Hero\",\"--type\",\"Sprite2D\"], "
        "\"label\": \"hero\"}, [\"node\",\"property\",\"set\",\"/Main/Hero\",\"position\",\"Vector2(10,20)\"]], "
        "\"rollback\": true}. A step is an object with `args` (and optional `label`) or a bare argv array; a bare "
        "array of steps also works. Every step is recorded through the real command parser, validated against the "
        "scene (later steps may reference nodes earlier steps create), then executed in order. On the first failure "
        "the remaining steps are skipped and the editor undo history is rewound to where the batch started; steps "
        "whose effects are not undoable (file writes, project settings) are reported as not_rolled_back. Exit codes: "
        "30 validation failed, 31 a step failed, 32 rollback incomplete.");
    auto *file = batch->add_option("--file", a->file,
                                   "JSON file with the steps. Reads stdin when neither --file nor --json is given.");
    batch->add_option("--json", a->json_text, "Inline JSON with the steps.")->excludes(file);
    batch->add_flag("--dry-run", a->dry_run, "Validate the steps without executing anything.");
    batch->add_flag("--no-rollback", a->no_rollback, "Leave earlier steps in place when a later one fails.");
    batch->add_flag("--continue-on-failure", a->continue_on_failure,
                    "Keep executing after a failure (implies --no-rollback).");
    batch->add_flag("--strict", a->strict, "Refuse steps whose effects could not be rolled back.");

    batch->callback([a] {
        std::string text;
        if (!a->json_text.empty()) {
            text = a->json_text;
        } else if (!a->file.empty()) {
            std::ifstream in(u8path(a->file), std::ios::binary);
            if (!in)
                throw XoError("cannot read " + a->file);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        } else {
            text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
        }
        const BatchInput input = parse_input(text);
        const bool stop_on_failure = !a->continue_on_failure && input.stop_on_failure.value_or(true);
        bool rollback = !(a->no_rollback || a->continue_on_failure) && input.rollback.value_or(true);
        if (rollback && !stop_on_failure) {
            if (input.rollback.value_or(false))
                throw XoError("\"rollback\": true requires \"stop_on_failure\": true.", exit_code::Usage);
            rollback = false; // rollback was only the default; continuing past failures wins
        }

        // Resolve the instance first, so a batch without an editor fails before recording.
        (void)resolve_instance();

        proto::BatchRequest request;
        request.rollback_on_failure = rollback;
        request.stop_on_failure = stop_on_failure;
        request.dry_run = a->dry_run;
        request.strict = a->strict || input.strict.value_or(false);
        json rejections = json::array();
        for (std::size_t i = 0; i < input.steps.size(); ++i) {
            const StepInput &step = input.steps[i];
            try {
                const RecordedRequest r = record_step(step.args);
                proto::BatchStep s;
                s.request = {{"method", r.method}, {"params", r.params.is_null() ? json::object() : r.params}};
                s.label = step.label;
                s.args = step.args;
                request.steps.push_back(std::move(s));
            } catch (const std::exception &e) {
                rejections.push_back({{"index", i}, {"args", step.args}, {"command", join(step.args)},
                                      {"error", e.what()}});
            }
        }

        if (!rejections.empty()) {
            if (options().format() == OutputFormat::Json) {
                json steps = json::array();
                for (const auto &r : rejections) {
                    steps.push_back({{"index", r["index"]}, {"command", r["command"]}, {"args", r["args"]},
                                     {"request_summary", r["command"]}, {"status", "invalid"},
                                     {"validation", r["error"]}, {"error", r["error"]},
                                     {"undo_actions_committed", 0}});
                }
                print_json({{"ok", false}, {"dry_run", a->dry_run}, {"executed_count", 0},
                            {"failed_index", rejections[0]["index"]}, {"rolled_back", false},
                            {"rollback_scope", "not_needed"}, {"unrolled_steps", json::array()}, {"steps", steps}});
            } else {
                std::vector<Fields> rows;
                for (const auto &r : rejections)
                    rows.push_back(rejection_fields(r));
                print_list(rejections, rows);
            }
            throw XoError("batch validation failed", exit_code::BatchValidationFailed);
        }

        json result = call<proto::method::batch>(request, std::nullopt,
                                                 std::max(options().timeout_ms, 30000 + 5000 * static_cast<int>(request.steps.size())));
        for (auto &step : result["steps"]) {
            if (step.contains("args"))
                step["command"] = join(step["args"].get<std::vector<std::string>>());
        }
        if (options().format() == OutputFormat::Json) {
            print_json(result);
        } else {
            std::vector<Fields> rows;
            for (const auto &step : result["steps"])
                rows.push_back(step_fields(step));
            print_list(result["steps"], rows);
            json summary = result;
            summary["steps"] = result["steps"].size();
            summary["executed"] = result.value("executed_count", 0);
            std::string unrolled;
            for (const auto &u : result.value("unrolled_steps", json::array()))
                unrolled += (unrolled.empty() ? "" : ",") + u.dump();
            summary["unrolled_steps"] = unrolled;
            print_object(summary, fields_of(summary, {"ok", "dry_run", "steps", "executed", "failed_index",
                                                      "rollback_scope", "unrolled_steps", "rollback_error"}));
        }
        if (!result.value("ok", false)) {
            const std::string scope = result.value("rollback_scope", "");
            if (scope == "partial" || scope == "failed")
                throw XoError("batch rollback incomplete", exit_code::BatchRollbackIncomplete);
            if (scope == "not_needed" && result.value("executed_count", 0) == 0)
                throw XoError("batch validation failed", exit_code::BatchValidationFailed);
            throw XoError("a batch step failed", exit_code::BatchStepFailed);
        }
    });
}

} // namespace xo::cli
