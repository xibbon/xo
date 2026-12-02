#include "instance_session.hpp"

#include <filesystem>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far
#endif

#include "paths.hpp"
#include "tool_adapter.hpp"

namespace xo::codemode {

namespace {

bool is_transport_failure(const RpcError &e) {
    return e.is_transport_error();
}

} // namespace

void LiveInstanceSession::reset() { connections_.clear(); }

void LiveInstanceSession::drop_connection(const std::string &key) { connections_.erase(key); }

InstanceDescriptor LiveInstanceSession::resolve_target(const std::optional<std::string> &app_override) const {
    const std::string explicit_app = app_override.value_or("");

    // 1. Explicit per-call app override.
    if (!explicit_app.empty()) {
        if (auto d = registry::find(explicit_app))
            return *d;
        throw AdapterError("no_instance", "instance '" + explicit_app + "' not found");
    }

    // 2. Direct --connect / XO_CONNECT endpoint.
    std::string connect = config_.connect;
    if (connect.empty())
        connect = get_env("XO_CONNECT").value_or("");
    if (!connect.empty()) {
        InstanceDescriptor d;
        d.name = connect;
        d.endpoint =
            (connect.rfind("unix:", 0) == 0 || connect.rfind("tcp:", 0) == 0) ? connect : ("tcp:" + connect);
        d.token = !config_.token.empty() ? config_.token : get_env("XO_TOKEN").value_or("");
        if (d.token.empty())
            throw AdapterError("no_instance", "--connect requires --token or XO_TOKEN");
        return d;
    }

    // 3. Server --app / XO_APP.
    std::string app = config_.app;
    if (app.empty())
        app = get_env("XO_APP").value_or("");
    if (!app.empty()) {
        if (auto d = registry::find(app))
            return *d;
        throw AdapterError("no_instance", "instance '" + app + "' not found");
    }

    // 4. Discover live editor instances in the local registry.
    std::vector<InstanceDescriptor> editors;
    for (auto &d : registry::list()) {
        if (d.launch_kind != "run")
            editors.push_back(std::move(d));
    }
    if (editors.empty()) {
        throw AdapterError("no_instance",
                           "no Godot instances are running; start one with `xo launch` or open a project with the xo addon");
    }

    // 5. Match cwd project.godot ancestor.
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec) {
        if (auto project = find_project_root(cwd)) {
            for (const auto &d : editors) {
                if (!d.project_path.empty() && normalize_path(d.project_path) == *project)
                    return d;
            }
        }
    }

    // 6. Single running editor instance.
    if (editors.size() == 1)
        return editors.front();

#ifdef _WIN32
    if (HWND window = GetForegroundWindow()) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        for (const auto &d : editors) {
            if (pid != 0 && d.pid == static_cast<decltype(d.pid)>(pid))
                return d;
        }
    }
#endif

    throw AdapterError("no_instance",
                       "more than one Godot instance is running; call xo_list_instances and pass app: '<name>'");
}

RpcClient &LiveInstanceSession::ensure_connected(const InstanceDescriptor &desc, int timeout_ms,
                                                 const std::atomic<bool> *cancel) {
    auto it = connections_.find(desc.name);
    if (it != connections_.end() && it->second.client && it->second.client->connected() &&
        it->second.endpoint == desc.endpoint && it->second.pid == desc.pid &&
        it->second.started_at == desc.started_at && it->second.token == desc.token &&
        !it->second.client->peer_closed()) {
        return *it->second.client;
    }
    connections_.erase(desc.name);
    auto client = std::make_unique<RpcClient>();
    try {
        client->connect(desc.endpoint, desc.token, timeout_ms, cancel);
    } catch (const RpcError &e) {
        if (cancel != nullptr && cancel->load())
            throw AdapterError("cancelled", "request cancelled");
        if (e.code() == err::AuthFailed)
            throw AdapterError("remote_error", "the editor rejected the token for '" + desc.name + "'");
        if (desc.pid != 0 && !registry::lock_held(desc.name)) {
            registry::prune(desc.name);
            throw AdapterError("no_instance", "instance '" + desc.name + "' is no longer running");
        }
        throw AdapterError("no_instance", "cannot connect to '" + desc.name + "': " + e.what());
    }
    RpcClient &ref = *client;
    connections_[desc.name] = CachedConnection{desc.endpoint, desc.pid, desc.started_at, desc.token, std::move(client)};
    return ref;
}

json LiveInstanceSession::call(const std::string &method, const json &params,
                               const std::optional<std::string> &app_override, bool read_only, int timeout_ms,
                               const std::atomic<bool> *cancel) {
    const int eff_timeout = timeout_ms > 0 ? timeout_ms : config_.default_timeout_ms;
    const int max_attempts = read_only ? 2 : 1;

    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        if (cancel != nullptr && cancel->load())
            throw AdapterError("cancelled", "request cancelled");

        const InstanceDescriptor desc = resolve_target(app_override);
        RpcClient &client = ensure_connected(desc, eff_timeout, cancel);
        try {
            return client.call(method, params, eff_timeout, cancel);
        } catch (const RpcError &e) {
            if (cancel != nullptr && cancel->load()) {
                drop_connection(desc.name);
                throw AdapterError("cancelled", "request cancelled");
            }
            if (e.code() == err::Timeout) {
                // Drop connection on timeout so a late reply cannot desynchronize the next call.
                drop_connection(desc.name);
                if (!read_only) {
                    throw AdapterError("outcome_unknown",
                                       std::string("timed out waiting for mutating call '") + method +
                                           "' on '" + desc.name + "'; editor state may have changed");
                }
                throw ToolAdapter::map_rpc_error(e);
            }
            if (is_transport_failure(e)) {
                drop_connection(desc.name);
                if (attempt + 1 < max_attempts)
                    continue;
                if (!read_only) {
                    throw AdapterError("outcome_unknown",
                                       "connection to '" + desc.name + "' was lost during mutating call '" + method +
                                           "': " + e.what());
                }
                throw AdapterError("no_instance",
                                   "connection to '" + desc.name + "' was lost: " + e.what());
            }
            throw ToolAdapter::map_rpc_error(e);
        }
    }
    throw AdapterError("no_instance", "unable to reach Godot instance");
}

json LiveInstanceSession::list_instances() {
    std::optional<std::string> default_name;
    try {
        default_name = resolve_target(std::nullopt).name;
    } catch (const AdapterError &) {
    }

    json arr = json::array();
    for (const auto &d : registry::list()) {
        if (d.launch_kind == "run")
            continue;
        std::string transport = "unix";
        if (d.endpoint.rfind("tcp:", 0) == 0)
            transport = "tcp";
        arr.push_back({
            {"name", d.name},
            {"project_path", d.project_path},
            {"transport", transport},
            {"pid", d.pid},
            {"default", default_name.has_value() && *default_name == d.name},
        });
    }
    return {
        {"instances", std::move(arr)},
        {"default_instance", default_name ? json(*default_name) : json(nullptr)},
    };
}

} // namespace xo::codemode
