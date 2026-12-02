// xo: command-line control for Godot editors that run the xo extension.
// <windows.h> comes first: the protocol header removes its near and far
// macros, and <windows.h> needs them.
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far
#endif

#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "commands.hpp"
#include "context.hpp"
#include "launch.hpp"
#include "socket.hpp"

#ifndef XO_VERSION
#define XO_VERSION "0.0.0"
#endif

using namespace xo;
using namespace xo::cli;

namespace xo::cli {

void build_cli(CLI::App &app) {
    // CLI11 reads "/name" as an option on Windows, but node paths start with
    // "/". Subcommands copy this setting when they are added, so set it first.
    app.allow_windows_style_options(false);
    app.set_version_flag("--version", XO_VERSION);
    app.require_subcommand(0, 1);
    app.fallthrough();

    GlobalOptions &opts = options();
    app.add_option("--output", opts.output, "Output format: json, table, markdown.")
        ->check(CLI::IsMember({"json", "table", "markdown"}))
        ->capture_default_str();
    app.add_flag("--pretty", opts.pretty, "Pretty-print JSON output.");
    app.add_flag("-v,--verbose", opts.verbose, "Print verbose diagnostic output to stderr.");
    app.add_option("--app", opts.app, "Instance name. Defaults to the instance for the current project, or the only one.");
    app.add_option("--connect", opts.connect, "Connect to host:port (remote TCP) instead of a local instance.");
    app.add_option("--token", opts.token, "Token for --connect (or set XO_TOKEN).");
    app.add_option("--timeout", opts.timeout_ms, "Request timeout in milliseconds.")->capture_default_str();

    add_instance_commands(app);
    add_launch_commands(app);
    add_doctor_command(app);
    add_editor_commands(app);
    add_eval_command(app);
    add_scene_commands(app);
    add_node_commands(app);
    add_file_commands(app);
    add_script_commands(app);
    add_path_commands(app);
    add_batch_command(app);
    add_project_commands(app);
    add_debug_commands(app);
    add_game_commands(app);
    add_test_commands(app);
    add_inputmap_commands(app);
    add_signal_commands(app);
    add_resource_commands(app);
    add_animation_commands(app);
    add_spriteframes_commands(app);
    add_tileset_commands(app);
    add_tilemap_commands(app);
    add_gridmap_commands(app);
    add_workflow_commands(app);
    add_navigation_commands(app);
    add_shader_commands(app);
    add_export_commands(app);
    add_skill_commands(app);
    add_mcp_command(app);
    add_js_commands(app);
}

} // namespace xo::cli

static int run_cli(int argc, char **argv) {
    net::initialize();
#ifdef _WIN32
    // Write the same bytes as on other systems: no "\n" to "\r\n" change, so
    // file contents and JSON pass through unchanged. The output is UTF-8.
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
#endif

    set_invoked_as(argc > 0 ? argv[0] : nullptr);
    CLI::App app{"Command-line control for Godot editors.", "xo"};
    build_cli(app);

    try {
        app.parse(argc, argv);
        if (app.get_subcommands().empty())
            run_default_command();
    } catch (const CLI::ParseError &e) {
        const int rc = app.exit(e);
        return rc == 0 ? 0 : exit_code::Usage;
    } catch (const XoError &e) {
        // An error without a message only sets the exit code (for example
        // `test run` when tests fail: the report is already on stdout).
        if (*e.what() != '\0')
            std::cerr << "Error: " << e.what() << "\n";
        return e.code();
    } catch (const RpcError &e) {
        std::cerr << "Error: " << e.what() << "\n";
        if (!e.data().is_null())
            std::cerr << e.data().dump() << "\n";
        return exit_code::Failure;
    } catch (const std::exception &e) {
        std::cerr << "Error: " << e.what() << "\n";
        return exit_code::Failure;
    }
    return 0;
}

#if defined(_WIN32) && defined(_MSC_VER)
int wmain(int argc, wchar_t **wide_argv) {
    // The Windows C runtime converts main() arguments with the system code
    // page. Convert the wide arguments to UTF-8 before CLI11 or JSON sees them.
    std::vector<std::string> args;
    args.reserve(argc);
    for (int i = 0; i < argc; ++i) {
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[i], -1,
                                              nullptr, 0, nullptr, nullptr);
        if (bytes == 0) {
            std::cerr << "Error: Could not convert a command-line argument to UTF-8.\n";
            return exit_code::Failure;
        }
        std::string arg(static_cast<std::size_t>(bytes), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[i], -1,
                                arg.data(), bytes, nullptr, nullptr) != bytes) {
            std::cerr << "Error: Could not convert a command-line argument to UTF-8.\n";
            return exit_code::Failure;
        }
        arg.pop_back(); // Drop the terminating NUL.
        args.push_back(std::move(arg));
    }

    std::vector<char *> argv;
    argv.reserve(args.size() + 1);
    for (auto &arg : args)
        argv.push_back(arg.data());
    argv.push_back(nullptr);
    return run_cli(argc, argv.data());
}
#else
int main(int argc, char **argv) { return run_cli(argc, argv); }
#endif
