// mcp: stdio Model Context Protocol (MCP) server backed by libxo_codemode.
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <iostream>

#include "commands.hpp"
#include "context.hpp"
#include "instance_session.hpp"
#include "mcp_server.hpp"

namespace xo::cli {

void add_mcp_command(CLI::App &app) {
    struct McpArgs {
        bool read_only = false;
        bool no_eval = false;
        bool allow_quit = false;
        int execute_timeout_ms = 60000;
    };
    auto args = std::make_shared<McpArgs>();

    CLI::App *mcp = add_local_command(app, "mcp", "Run the stdio Model Context Protocol (MCP) server.");
    mcp->add_flag("--read-only", args->read_only, "Expose only xo_search and xo_inspect (deny xo_execute).");
    mcp->add_flag("--no-eval", args->no_eval, "Block xo_eval, xo_game_eval, and xo_debug_eval.");
    mcp->add_flag("--allow-quit", args->allow_quit, "Expose xo_editor_quit (excluded by default).");
    mcp->add_option("--timeout", args->execute_timeout_ms, "Default xo_execute timeout in milliseconds.")
        ->check(CLI::Range(1000, 600000))
        ->capture_default_str();

    mcp->callback([args]() {
#ifdef _WIN32
        // Prevent Windows text mode from altering \r\n or stopping at 0x1A.
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        codemode::SessionConfig scfg;
        scfg.app = options().app;
        scfg.connect = options().connect;
        scfg.token = options().token;
        scfg.default_timeout_ms = options().timeout_ms;

        codemode::LiveInstanceSession session(scfg);

        codemode::McpServerConfig mcfg;
        mcfg.policy.read_only = args->read_only;
        mcfg.policy.no_eval = args->no_eval;
        mcfg.policy.allow_quit = args->allow_quit;
        mcfg.default_execute_timeout_ms = args->execute_timeout_ms;
        mcfg.verbose = options().verbose;

        codemode::McpServer server(session, mcfg);
        server.run(std::cin, std::cout);
    });
}

} // namespace xo::cli
