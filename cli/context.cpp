#include "context.hpp"

#include <filesystem>
#include <iostream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// Protocol fields are named near and far.
#undef near
#undef far
#endif

#include "paths.hpp"

namespace xo::cli {

OutputFormat GlobalOptions::format() const {
    if (output == "table")
        return OutputFormat::Table;
    if (output == "markdown")
        return OutputFormat::Markdown;
    return OutputFormat::Json;
}

GlobalOptions &options() {
    static GlobalOptions instance;
    return instance;
}

void verbose(const std::string &line) {
    if (options().verbose)
        std::cerr << line << "\n";
}

void diag(const std::string &line) { std::cerr << line << "\n"; }

// ---------------------------------------------------------------------------
// Output

namespace {

std::string markdown_escaped(const std::string &s) {
    std::string out;
    for (char c : s) {
        if (c == '|')
            out += "\\|";
        else
            out += c;
    }
    return out;
}

} // namespace

std::string field_text(const json &value) {
    if (value.is_null())
        return "";
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_boolean())
        return value.get<bool>() ? "true" : "false";
    return value.dump();
}

Fields fields_of(const json &object, const std::vector<std::string> &keys) {
    Fields out;
    for (const auto &key : keys)
        out.emplace_back(key, object.is_object() && object.contains(key) ? field_text(object[key]) : "");
    return out;
}

void print_json(const json &value) {
    // nlohmann objects are std::map based, so keys come out sorted, the same
    // as JSONEncoder with .sortedKeys.
    std::cout << (options().pretty ? value.dump(2) : value.dump()) << "\n";
}

void print_object(const json &value, const Fields &fields) {
    switch (options().format()) {
    case OutputFormat::Json:
        print_json(value);
        break;
    case OutputFormat::Table:
        for (const auto &f : fields)
            std::cout << f.first << "\t" << f.second << "\n";
        break;
    case OutputFormat::Markdown:
        std::cout << "| field | value |\n| --- | --- |\n";
        for (const auto &f : fields)
            std::cout << "| " << f.first << " | " << markdown_escaped(f.second) << " |\n";
        break;
    }
}

void print_list(const json &values, const std::vector<Fields> &rows) {
    const OutputFormat format = options().format();
    if (format == OutputFormat::Json) {
        print_json(values);
        return;
    }
    if (rows.empty())
        return;
    const Fields &first = rows.front();
    if (format == OutputFormat::Table) {
        for (std::size_t i = 0; i < first.size(); ++i)
            std::cout << (i ? "\t" : "") << first[i].first;
        std::cout << "\n";
        for (const auto &row : rows) {
            for (std::size_t i = 0; i < row.size(); ++i)
                std::cout << (i ? "\t" : "") << row[i].second;
            std::cout << "\n";
        }
        return;
    }
    std::cout << "|";
    for (const auto &f : first)
        std::cout << " " << f.first << " |";
    std::cout << "\n|";
    for (std::size_t i = 0; i < first.size(); ++i)
        std::cout << " --- |";
    std::cout << "\n";
    for (const auto &row : rows) {
        std::cout << "|";
        for (const auto &f : row)
            std::cout << " " << markdown_escaped(f.second) << " |";
        std::cout << "\n";
    }
}

// ---------------------------------------------------------------------------
// Instances

Fields instance_fields(const json &info) {
    return {
        {"name", field_text(info.value("name", json(nullptr)))},
        {"pid", field_text(info.value("processIdentifier", json(nullptr)))},
        {"launch_kind", field_text(info.value("launchKind", json(nullptr)))},
        {"launch_target", field_text(info.value("launchTarget", json(nullptr)))},
        {"project_path", field_text(info.value("projectPath", json(nullptr)))},
        {"godot_version", field_text(info.value("godot_version", json(nullptr)))},
        {"extension_version", field_text(info.value("extension_version", json(nullptr)))},
        {"application_path", field_text(info.value("application_path", json(nullptr)))},
        {"protocol_version", field_text(info.value("protocol_version", json(nullptr)))},
        {"headless", field_text(info.value("headless", json(nullptr)))},
    };
}

InstanceDescriptor resolve_instance(const std::optional<std::string> &explicit_name) {
    const GlobalOptions &opts = options();

    std::string connect = opts.connect;
    if (connect.empty())
        connect = get_env("XO_CONNECT").value_or("");
    if (!connect.empty() && !explicit_name) {
        InstanceDescriptor d;
        d.name = connect;
        d.endpoint = connect.rfind("unix:", 0) == 0 || connect.rfind("tcp:", 0) == 0 ? connect : "tcp:" + connect;
        d.token = !opts.token.empty() ? opts.token : get_env("XO_TOKEN").value_or("");
        if (d.token.empty())
            throw XoError("--connect needs a token: pass --token or set XO_TOKEN");
        return d;
    }

    std::string name = explicit_name.value_or(opts.app);
    if (name.empty())
        name = get_env("XO_APP").value_or("");
    if (!name.empty()) {
        if (auto d = registry::find(name))
            return *d;
        throw XoError("instance '" + name + "' not found");
    }

    std::vector<InstanceDescriptor> editors;
    for (auto &d : registry::list()) {
        if (d.launch_kind != "run")
            editors.push_back(std::move(d));
    }
    if (editors.empty())
        throw XoError("no Godot instances are running; start one with `xo launch`");

    if (auto project = find_project_root(std::filesystem::current_path())) {
        for (const auto &d : editors) {
            if (!d.project_path.empty() && normalize_path(d.project_path) == *project) {
                verbose("xo: using " + d.name + " because it has " + *project + " open");
                return d;
            }
        }
    }
    if (editors.size() == 1)
        return editors.front();
#ifdef _WIN32
    // Windows has a "frontmost app": pick the editor that owns the foreground
    // window, the same as the Swift xo does on macOS.
    if (HWND window = GetForegroundWindow()) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        for (const auto &d : editors) {
            if (pid != 0 && d.pid == static_cast<decltype(d.pid)>(pid)) {
                verbose("xo: using " + d.name + " because it owns the foreground window");
                return d;
            }
        }
    }
#endif
    throw XoError("more than one Godot instance is running; pass --app <instance>");
}

namespace {
std::optional<RecordedRequest> *g_recorder = nullptr;
} // namespace

void set_request_recorder(std::optional<RecordedRequest> *sink) { g_recorder = sink; }

void connect_instance(RpcClient &client, const std::optional<std::string> &explicit_name) {
    if (g_recorder != nullptr)
        throw XoError("this command cannot run inside a batch");
    const InstanceDescriptor d = resolve_instance(explicit_name);
    verbose("xo: connecting to " + d.name + " at " + d.endpoint);
    try {
        client.connect(d.endpoint, d.token, options().timeout_ms);
    } catch (const RpcError &e) {
        if (e.code() == err::AuthFailed)
            throw XoError("the editor rejected the token for '" + d.name + "'");
        // The editor can hold its lock but not listen, for example while it exits.
        // --connect endpoints have no registry entry (pid 0).
        if (d.pid != 0 && !registry::lock_held(d.name)) {
            registry::prune(d.name);
            throw XoError("instance '" + d.name + "' not found");
        }
        throw XoError("cannot connect to '" + d.name + "': " + e.what() + " - try `xo doctor` to diagnose");
    }
}

json call_instance(const std::string &method, json params, const std::optional<std::string> &explicit_name,
                   int timeout_ms) {
    if (g_recorder != nullptr) {
        *g_recorder = RecordedRequest{method, std::move(params)};
        throw RequestRecorded{};
    }
    RpcClient client;
    connect_instance(client, explicit_name);
    return client.call(method, std::move(params), timeout_ms < 0 ? options().timeout_ms : timeout_ms);
}

} // namespace xo::cli
