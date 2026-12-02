// list, ping, activate and call (port of xo/xoCmdInstance.swift and XoCmdPing.swift).
#include <iostream>
#include <memory>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

void run_list() {
    json out = json::array();
    std::vector<Fields> rows;
    for (const auto &d : registry::list()) {
        json info = instance_info_json(d);
        rows.push_back(instance_fields(info));
        out.push_back(std::move(info));
    }
    print_list(out, rows);
}

void print_instance(const json &info) { print_object(info, instance_fields(info)); }

} // namespace

void run_default_command() { run_list(); }

void add_instance_commands(CLI::App &app) {
    auto *list = add_local_command(app, "list", "List running Godot editor instances.");
    list->callback(run_list);

    auto ping_instance = std::make_shared<std::string>();
    auto *ping = app.add_subcommand("ping", "Ping a running Godot instance.");
    ping->add_option("instance", *ping_instance, "Instance name. If omitted, uses --app or the active instance.");
    ping->callback([ping_instance] {
        std::optional<std::string> name;
        if (!ping_instance->empty())
            name = *ping_instance;
        print_instance(call_instance("ping", nullptr, name));
    });

    auto activate_instance = std::make_shared<std::string>();
    auto *activate = add_local_command(app, "activate", "Bring a Godot instance to the front.");
    activate->add_option("instance", *activate_instance, "Instance name.");
    activate->callback([activate_instance] {
        std::optional<std::string> name;
        if (!activate_instance->empty())
            name = *activate_instance;
        print_instance(call_instance("activate", nullptr, name));
    });

    struct CallArgs {
        std::string method;
        std::string params;
    };
    auto call_args = std::make_shared<CallArgs>();
    auto *call = add_local_command(app, "call", "Send a raw JSON-RPC request (for development).");
    call->add_option("method", call_args->method, "Method name, for example editorState.")->required();
    call->add_option("params", call_args->params, "JSON parameters.");
    call->callback([call_args] {
        json params = nullptr;
        if (!call_args->params.empty()) {
            params = json::parse(call_args->params, nullptr, false);
            if (params.is_discarded())
                throw XoError("params is not valid JSON", exit_code::Usage);
        }
        print_json(call_instance(call_args->method, params));
    });
}

} // namespace xo::cli
