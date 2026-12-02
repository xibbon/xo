// eval (port of CommandsXo/xoCmdEval.swift).
#include <algorithm>
#include <fstream>
#include <memory>
#include <sstream>

#include "commands.hpp"
#include "context.hpp"
#include "paths.hpp"

namespace xo::cli {

void add_eval_command(CLI::App &app) {
    struct EvalArgs {
        std::string expression;
        std::string file;
        int timeout_ms = 0;
    };
    auto a = std::make_shared<EvalArgs>();
    auto *eval = app.add_subcommand("eval", "Evaluate GDScript in the Godot editor.");
    auto *expr = eval->add_option("expression", a->expression, "GDScript expression to evaluate. Mutually exclusive with --file.");
    eval->add_option("--file", a->file, "Local file containing GDScript editor-script code to execute.")->excludes(expr);
    eval->add_option("--eval-timeout", a->timeout_ms, "Milliseconds to wait for code that uses await (default 10000).");
    eval->callback([a] {
        if (a->expression.empty() == a->file.empty())
            throw XoError("Provide either an expression argument or --file, but not both.", exit_code::Usage);
        proto::EvalRequest req;
        if (!a->file.empty()) {
            std::ifstream in(u8path(a->file), std::ios::binary);
            if (!in)
                throw XoError("cannot read " + a->file);
            std::ostringstream ss;
            ss << in.rdbuf();
            req.mode = "script";
            req.code = ss.str();
        } else {
            req.mode = "expression";
            req.code = a->expression;
        }
        int timeout = options().timeout_ms;
        if (a->timeout_ms > 0) {
            req.timeout_ms = a->timeout_ms;
            timeout = std::max(timeout, a->timeout_ms + 5000);
        }
        json result = call<proto::method::eval>(req, std::nullopt, timeout);
        json fields = result;
        std::string output;
        for (const auto &line : result.value("output", json::array()))
            output += (output.empty() ? "" : "\n") + line.get<std::string>();
        fields["output"] = output;
        print_object(result, fields_of(fields, {"mode", "result", "result_type", "output"}));
    });
}

} // namespace xo::cli
