// signal verbs (port of CommandsXo/xoCmdSignal.swift).
#include <memory>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

struct ConnectionArgs {
    std::string signal;
    std::string source;
    std::string target;
    std::string method;
};

void add_connection_options(CLI::App *cmd, ConnectionArgs &a, const std::string &verb) {
    cmd->add_option("--signal", a.signal, "Signal name to " + verb + ".")->required();
    cmd->add_option("--source", a.source, "Source node path.")->required();
    cmd->add_option("--target", a.target, "Target node path.")->required();
    cmd->add_option("--method", a.method, "Target method name.")->required();
}

proto::SignalConnectionRequest connection_request(const ConnectionArgs &a) {
    proto::SignalConnectionRequest req;
    req.signal_name = a.signal;
    req.source_path = a.source;
    req.target_path = a.target;
    req.method_name = a.method;
    return req;
}

/// XogotSignalConnectionResult.xoOutputFields.
void print_connection(const json &r) { print_object(r, fields_of(r, {"signal", "source", "target", "method"})); }

} // namespace

void add_signal_commands(CLI::App &app) {
    auto *signal = app.add_subcommand("signal", "Commands for managing Node signals");
    signal->require_subcommand(1);

    auto path = std::make_shared<std::string>();
    auto *list = signal->add_subcommand("list", "List signals for a node.");
    list->add_option("node-path", *path, "Absolute node path in the active scene.")->required();
    list->callback([path] {
        proto::SignalListRequest req;
        req.path = *path;
        const json r = call<proto::method::signalList>(req);
        const json signals = r.value("signals", json::array());
        std::vector<Fields> rows;
        for (const auto &s : signals)
            rows.push_back(fields_of(s, {"name", "class_name", "arguments", "argument_count", "connection_count"}));
        print_list(signals, rows);
    });

    auto connect_args = std::make_shared<ConnectionArgs>();
    auto *connect = signal->add_subcommand("connect", "Connect a signal from one node to a target method.");
    add_connection_options(connect, *connect_args, "connect");
    connect->callback(
        [connect_args] { print_connection(call<proto::method::signalConnect>(connection_request(*connect_args))); });

    auto disconnect_args = std::make_shared<ConnectionArgs>();
    auto *disconnect = signal->add_subcommand("disconnect", "Disconnect a signal from a target method.");
    add_connection_options(disconnect, *disconnect_args, "disconnect");
    disconnect->callback([disconnect_args] {
        print_connection(call<proto::method::signalDisconnect>(connection_request(*disconnect_args)));
    });
}

} // namespace xo::cli
