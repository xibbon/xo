// js & api: CLI Code-Mode execution and quote-free catalog discovery over
// the same libxo_codemode core used by `xo mcp`.
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "catalog.hpp"
#include "commands.hpp"
#include "context.hpp"
#include "instance_session.hpp"
#include "js_runtime.hpp"
#include "paths.hpp"

namespace xo::cli {

namespace {

std::string read_stream_all(std::istream &in) {
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

} // namespace

void add_js_commands(CLI::App &app) {
    // -----------------------------------------------------------------------
    // xo js
    {
        struct JsArgs {
            std::string code;
            std::string file;
            bool read_only = false;
            bool no_eval = false;
            bool allow_quit = false;
            int timeout_ms = 60000;
        };
        auto args = std::make_shared<JsArgs>();

        CLI::App *js =
            add_local_command(app, "js", "Run async JavaScript against Godot using the embedded Code-Mode runtime.");
        js->add_option("code", args->code, "Inline JavaScript code, or '-' to read from stdin.");
        js->add_option("--file,-f", args->file, "Read JavaScript code from a file.");
        js->add_flag("--read-only", args->read_only, "Enforce read-only tool access (same gate as xo_inspect).");
        js->add_flag("--no-eval", args->no_eval, "Block xo_eval, xo_game_eval, and xo_debug_eval.");
        js->add_flag("--allow-quit", args->allow_quit, "Allow xo_editor_quit (excluded by default).");
        js->add_option("--timeout", args->timeout_ms, "Execution timeout in milliseconds.")
            ->check(CLI::Range(1000, 600000))
            ->capture_default_str();

        js->callback([args]() {
            if (!args->file.empty() && !args->code.empty())
                throw XoError("pass either inline code or --file, not both", exit_code::Usage);

            std::string source;
            if (!args->file.empty()) {
                std::ifstream f(u8path(args->file), std::ios::binary);
                if (!f)
                    throw XoError("cannot open script file '" + args->file + "'", exit_code::Failure);
                source = read_stream_all(f);
            } else if (args->code.empty() || args->code == "-") {
#ifdef _WIN32
                _setmode(_fileno(stdin), _O_BINARY);
#endif
                source = read_stream_all(std::cin);
            } else {
                source = args->code;
            }

            codemode::SessionConfig scfg;
            scfg.app = options().app;
            scfg.connect = options().connect;
            scfg.token = options().token;
            scfg.default_timeout_ms = options().timeout_ms;

            codemode::LiveInstanceSession session(scfg);
            codemode::JsRuntime runtime(session);

            codemode::JsExecOptions eopts;
            eopts.policy.read_only = args->read_only;
            eopts.policy.no_eval = args->no_eval;
            eopts.policy.allow_quit = args->allow_quit;
            eopts.timeout_ms = args->timeout_ms;

            codemode::JsExecResult res = runtime.execute(source, eopts);
            for (const auto &line : res.text_blocks)
                std::cout << line << "\n";
            if (!res.images.empty()) {
                std::cerr << "xo js: captured " << res.images.size() << " image(s)\n";
            }
            if (res.is_error)
                throw XoError(res.error_message, exit_code::Failure);
        });
    }

    // -----------------------------------------------------------------------
    // xo api
    {
        CLI::App *api = add_local_command(app, "api", "Discover Code-Mode tools, schemas, and namespaces.");
        api->require_subcommand(1);

        // xo api search [query...]
        {
            struct SearchArgs {
                std::vector<std::string> words;
                std::string ns;
                std::string effect;
                int limit = 15;
                bool allow_quit = false;
            };
            auto a = std::make_shared<SearchArgs>();
            CLI::App *sub = api->add_subcommand("search", "Search tools by keywords (summary-only).");
            sub->add_option("query", a->words, "Keywords to match against tool names, aliases, and descriptions.");
            sub->add_option("--namespace,-n", a->ns, "Filter by namespace (e.g. xo.node).");
            sub->add_option("--effect,-e", a->effect,
                            "Filter by effect (read, state_change, undoable_change, protected_operation).");
            sub->add_option("--limit,-l", a->limit, "Maximum results (1..50).")->check(CLI::Range(1, 50));
            sub->add_flag("--allow-quit", a->allow_quit, "Include xo_editor_quit.");
            sub->callback([a]() {
                std::string query;
                for (std::size_t i = 0; i < a->words.size(); ++i) {
                    if (i > 0)
                        query += ' ';
                    query += a->words[i];
                }
                codemode::AccessPolicy policy;
                policy.allow_quit = a->allow_quit;
                std::optional<std::string> ns = a->ns.empty() ? std::nullopt : std::optional<std::string>(a->ns);
                std::optional<std::string> eff =
                    a->effect.empty() ? std::nullopt : std::optional<std::string>(a->effect);
                json result = codemode::Catalog::shared().search(query, ns, eff, a->limit, policy);
                if (options().format() == OutputFormat::Json) {
                    print_json(result);
                    return;
                }
                std::vector<Fields> rows;
                for (const auto &t : result["tools"])
                    rows.push_back(fields_of(t, {"name", "namespace", "effect", "description"}));
                print_list(result["tools"], rows);
            });
        }

        // xo api describe <names...>
        {
            struct DescArgs {
                std::vector<std::string> names;
                bool allow_quit = false;
            };
            auto a = std::make_shared<DescArgs>();
            CLI::App *sub = api->add_subcommand("describe", "Inspect full input/output schemas for 1..10 tools.");
            sub->add_option("names", a->names, "Tool names (e.g. xo_node_create xo_node_property_set).")->required();
            sub->add_flag("--allow-quit", a->allow_quit, "Include xo_editor_quit.");
            sub->callback([a]() {
                if (a->names.size() > 10)
                    throw XoError("describe accepts at most 10 tool names at once", exit_code::Usage);
                codemode::AccessPolicy policy;
                policy.allow_quit = a->allow_quit;
                json result = codemode::Catalog::shared().describe_tools(a->names, policy);
                print_json(result);
            });
        }

        // xo api namespace <name>
        {
            struct NsArgs {
                std::string name;
                bool allow_quit = false;
            };
            auto a = std::make_shared<NsArgs>();
            CLI::App *sub = api->add_subcommand("namespace", "Show workflow instructions and tools for one namespace.");
            sub->add_option("name", a->name, "Namespace name (e.g. xo.scene).")->required();
            sub->add_flag("--allow-quit", a->allow_quit, "Include xo_editor_quit.");
            sub->callback([a]() {
                codemode::AccessPolicy policy;
                policy.allow_quit = a->allow_quit;
                json result = codemode::Catalog::shared().describe_namespace(a->name, policy);
                if (result.contains("error"))
                    throw XoError(result["error"].get<std::string>(), exit_code::Usage);
                if (options().format() == OutputFormat::Json) {
                    print_json(result);
                    return;
                }
                std::cout << result["namespace"].get<std::string>() << " — "
                          << result["description"].get<std::string>() << "\n\n"
                          << result["instructions"].get<std::string>() << "\n\n";
                std::vector<Fields> rows;
                for (const auto &t : result["tools"])
                    rows.push_back(fields_of(t, {"name", "effect", "description"}));
                print_list(result["tools"], rows);
            });
        }

        // xo api namespaces
        {
            auto allow_quit = std::make_shared<bool>(false);
            CLI::App *sub = api->add_subcommand("namespaces", "List all tool namespaces and tool counts.");
            sub->add_flag("--allow-quit", *allow_quit, "Include xo_editor_quit in counts.");
            sub->callback([allow_quit]() {
                codemode::AccessPolicy policy;
                policy.allow_quit = *allow_quit;
                json result = codemode::Catalog::shared().list_namespaces(policy);
                if (options().format() == OutputFormat::Json) {
                    print_json(result);
                    return;
                }
                std::vector<Fields> rows;
                for (const auto &ns : result["namespaces"])
                    rows.push_back(fields_of(ns, {"name", "tool_count", "description"}));
                print_list(result["namespaces"], rows);
            });
        }
    }
}

} // namespace xo::cli
