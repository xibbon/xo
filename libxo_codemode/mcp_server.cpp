#include "mcp_server.hpp"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace xo::codemode {

namespace {

constexpr const char *kProtocolLatest = "2025-06-18";

bool is_supported_protocol(const std::string &v) {
    return v == "2025-06-18" || v == "2025-03-26" || v == "2024-11-05";
}

json make_tool_error(const std::string &message) {
    return {
        {"content", json::array({{{"type", "text"}, {"text", message}}})},
        {"isError", true},
    };
}

std::string safe_dump(const json &j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string id_key(const json &id) { return safe_dump(id); }

json search_tool_schema() {
    return {
        {"type", "object"},
        {"properties",
         {
             {"action",
              {{"type", "string"},
               {"enum", {"search", "describe_tool", "describe_namespace", "list_namespaces"}},
               {"default", "search"},
               {"description", "Discovery operation to perform."}}},
             {"query",
              {{"type", "string"},
               {"description", "Short task keywords (e.g. 'camera', 'tilemap paint', 'shader validate')."}}},
             {"namespace",
              {{"type", "string"}, {"description", "Namespace filter or target (e.g. 'xo.scene', 'xo.node')."}}},
             {"effect",
              {{"type", "string"},
               {"enum", {"read", "state_change", "undoable_change", "protected_operation"}},
               {"description", "Optional effect filter for search."}}},
             {"names",
              {{"type", "array"},
               {"items", {{"type", "string"}}},
               {"maxItems", 10},
               {"description",
                "1 to 10 tool names for action='describe_tool' (e.g. ['xo_node_create', 'xo_node_property_set'])."}}},
             {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 50}, {"default", 15}}},
         }},
        {"additionalProperties", false},
    };
}

json js_tool_schema(int default_timeout, int max_timeout) {
    return {
        {"type", "object"},
        {"properties",
         {
             {"code",
              {{"type", "string"},
               {"description",
                "Async JavaScript body. Use await tools.xo_*(), searchTools(), describeTool(), text(), image(), tempPath()."}}},
             {"app",
              {{"type", "string"}, {"description", "Optional Godot instance name (from xo_list_instances)."}}},
             {"timeout_ms",
              {{"type", "integer"},
               {"minimum", 1000},
               {"maximum", max_timeout},
               {"default", default_timeout}}},
         }},
        {"required", {"code"}},
        {"additionalProperties", false},
    };
}

} // namespace

McpServer::McpServer(RpcTransport &transport, McpServerConfig config, const Catalog &catalog)
    : transport_(transport), config_(std::move(config)), catalog_(catalog), runtime_(transport, catalog) {}

bool McpServer::supports_structured_content() const { return negotiated_version_ >= "2025-06-18"; }

std::string McpServer::build_instructions() const {
    std::string out = "Godot MCP Code-Mode via xo (catalog_version: " + catalog_.version() + ").\n";
    if (config_.policy.read_only) {
        out += "Loop: 1) xo_search(action='search', summary-only) -> 2) xo_search(action='describe_tool', 1-10 names) "
               "-> 3) xo_inspect (read-only JS). This server is read-only: xo_execute is not available.\n"
               "Paths: editor root '/'; game '/root/...'; files 'res://...'.\n"
               "Images: image(result); text()/console.log() redact handles.\n"
               "Errors: validation:, denied:, not_ready:, no_instance:, timeout:, cancelled:, "
               "unsupported_headless:, no_game_session:, remote_error:.\n"
               "Instances: call tools.xo_list_instances({}) and pass app:'<name>' to xo_inspect if >1 editor runs; "
               "describe_namespace lists namespace tools.";
    } else {
        out += "Loop: 1) xo_search(action='search', summary-only) -> 2) xo_search(action='describe_tool', 1-10 names) "
               "-> 3) xo_inspect (read-only JS) or xo_execute (edits, saves, run/test, eval).\n"
               "Paths: editor root '/'; game '/root/...'; files 'res://...'.\n"
               "Values: JSON literals; null clears; vectors/colors accept arrays or '#rrggbb'; expressions use "
               "{\"variant_expression\":\"Vector3(0, 1, 5)\"}.\n"
               "Batches: tools.xo_batch({steps:[{tool:\"...\",arguments:{...},label?:\"...\" }],strict:true}); "
               "save only if ok.\n"
               "Images: image(result); text()/console.log() redact handles.\n"
               "Errors: validation:, denied:, not_ready:, no_instance:, timeout:, cancelled:, outcome_unknown:, "
               "unsupported_headless:, no_game_session:, remote_error:.\n"
               "Rules: call tools.xo_list_instances({}) and pass app:'<name>' if >1 editor runs; describe_namespace "
               "lists tools. Read before editing; check skipped_unsaved after xo_scene_reload({script}) on @export "
               "edits; check scene ownership; inspect state before retrying timeout:/outcome_unknown: mutations.";
    }
    if (config_.policy.no_eval)
        out += "\nPolicy: --no-eval is active (xo_eval, xo_game_eval, xo_debug_eval are disabled).";
    return out;
}

json McpServer::handle_initialize(const json &params) {
    if (params.is_object() && params.contains("protocolVersion") && params["protocolVersion"].is_string()) {
        const std::string requested = params["protocolVersion"].get<std::string>();
        negotiated_version_ = is_supported_protocol(requested) ? requested : kProtocolLatest;
    } else {
        negotiated_version_ = kProtocolLatest;
    }
    return {
        {"protocolVersion", negotiated_version_},
        {"capabilities", {{"tools", json::object()}}},
        {"serverInfo", {{"name", "xo"}, {"version", kExtensionVersion}}},
        {"instructions", build_instructions()},
    };
}

json McpServer::handle_tools_list() const {
    json tools = json::array();
    tools.push_back({
        {"name", "xo_search"},
        {"description",
         "Progressive discovery over all Godot xo tools (summary-only search, batch describe_tool up to 10 names, "
         "describe_namespace, and list_namespaces)."},
        {"inputSchema", search_tool_schema()},
        {"annotations",
         {{"title", "Search xo Godot Tools"},
          {"readOnlyHint", true},
          {"destructiveHint", false},
          {"idempotentHint", true},
          {"openWorldHint", false}}},
    });
    tools.push_back({
        {"name", "xo_inspect"},
        {"description",
         "Run read-only async JavaScript against Godot (scene/node/resource/script/game inspection, screenshots, "
         "and read-only dry_run batches). Mutating tools are rejected."},
        {"inputSchema", js_tool_schema(config_.default_inspect_timeout_ms, 120000)},
        {"annotations",
         {{"title", "Inspect Godot (Read-Only JS)"},
          {"readOnlyHint", true},
          {"destructiveHint", false},
          {"idempotentHint", true},
          {"openWorldHint", false}}},
    });
    if (!config_.policy.read_only) {
        tools.push_back({
            {"name", "xo_execute"},
            {"description",
             "Run async JavaScript workflows against Godot that create or modify scenes, nodes, scripts, shaders, "
             "resources, run/debug the game, execute tests, or apply atomic xo_batch edits."},
            {"inputSchema", js_tool_schema(config_.default_execute_timeout_ms, 600000)},
            {"annotations",
             {{"title", "Execute Godot Workflow (JS)"},
              {"readOnlyHint", false},
              {"destructiveHint", true},
              {"idempotentHint", false},
              {"openWorldHint", false}}},
        });
    }
    return {{"tools", std::move(tools)}};
}

json McpServer::handle_xo_search(const json &args) const {
    if (!args.is_object())
        return make_tool_error("validation: xo_search arguments must be an object");

    static const std::unordered_set<std::string> kAllowed = {"action", "query", "namespace", "effect", "names", "limit"};
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (kAllowed.find(it.key()) == kAllowed.end())
            return make_tool_error("validation: unknown argument '" + it.key() + "' for xo_search");
    }

    std::string action = "search";
    if (args.contains("action")) {
        if (!args["action"].is_string())
            return make_tool_error("validation: 'action' must be a string");
        action = args["action"].get<std::string>();
    }
    json result;
    if (action == "search") {
        std::string query;
        if (args.contains("query") && !args["query"].is_null()) {
            if (!args["query"].is_string())
                return make_tool_error("validation: 'query' must be a string");
            query = args["query"].get<std::string>();
        }
        std::optional<std::string> ns;
        if (args.contains("namespace") && !args["namespace"].is_null()) {
            if (!args["namespace"].is_string())
                return make_tool_error("validation: namespace must be a string");
            ns = args["namespace"].get<std::string>();
        }
        std::optional<std::string> effect;
        if (args.contains("effect") && !args["effect"].is_null()) {
            if (!args["effect"].is_string())
                return make_tool_error("validation: effect must be a string");
            effect = args["effect"].get<std::string>();
        }
        int limit = 15;
        if (args.contains("limit") && !args["limit"].is_null()) {
            if (!args["limit"].is_number_integer())
                return make_tool_error("validation: limit must be an integer");
            limit = args["limit"].get<int>();
        }
        result = catalog_.search(query, ns, effect, limit, config_.policy);
    } else if (action == "describe_tool") {
        if (!args.contains("names") || !args["names"].is_array())
            return make_tool_error("validation: action='describe_tool' requires 'names' array (1..10 tool names)");
        std::vector<std::string> names;
        for (const auto &el : args["names"]) {
            if (!el.is_string())
                return make_tool_error("validation: 'names' elements must be strings");
            names.push_back(el.get<std::string>());
        }
        if (names.empty() || names.size() > 10)
            return make_tool_error("validation: 'names' must contain between 1 and 10 tool names");
        result = catalog_.describe_tools(names, config_.policy);
    } else if (action == "describe_namespace") {
        if (!args.contains("namespace") || !args["namespace"].is_string())
            return make_tool_error("validation: action='describe_namespace' requires 'namespace' string");
        result = catalog_.describe_namespace(args["namespace"].get<std::string>(), config_.policy);
    } else if (action == "list_namespaces") {
        result = catalog_.list_namespaces(config_.policy);
    } else {
        return make_tool_error(
            "validation: unknown action '" + action +
            "'; expected search, describe_tool, describe_namespace, or list_namespaces");
    }

    json reply = {
        {"content", json::array({{{"type", "text"}, {"text", safe_dump(result)}}})},
        {"isError", false},
    };
    if (supports_structured_content())
        reply["structuredContent"] = std::move(result);
    return reply;
}

json McpServer::handle_xo_js(const json &args, bool read_only, int default_timeout, int max_timeout,
                             const std::atomic<bool> *cancel) {
    if (!args.is_object())
        return make_tool_error("validation: arguments must be an object");

    static const std::unordered_set<std::string> kAllowed = {"code", "app", "timeout_ms"};
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (kAllowed.find(it.key()) == kAllowed.end())
            return make_tool_error("validation: unknown argument '" + it.key() + "'");
    }
    if (!args.contains("code") || !args["code"].is_string())
        return make_tool_error("validation: 'code' string is required");

    JsExecOptions exec_opts;
    exec_opts.policy = config_.policy;
    if (read_only)
        exec_opts.policy.read_only = true;
    exec_opts.timeout_ms = default_timeout;
    exec_opts.cancel = cancel;

    if (args.contains("app") && !args["app"].is_null()) {
        if (!args["app"].is_string())
            return make_tool_error("validation: 'app' must be a string");
        const std::string a = args["app"].get<std::string>();
        if (!a.empty())
            exec_opts.app = a;
    }
    if (args.contains("timeout_ms") && !args["timeout_ms"].is_null()) {
        if (!args["timeout_ms"].is_number_integer())
            return make_tool_error("validation: 'timeout_ms' must be an integer");
        const int t = args["timeout_ms"].get<int>();
        if (t < 1000 || t > max_timeout)
            return make_tool_error("validation: 'timeout_ms' must be between 1000 and " + std::to_string(max_timeout));
        exec_opts.timeout_ms = t;
    }

    JsExecResult res = runtime_.execute(args["code"].get<std::string>(), exec_opts);

    json content = json::array();
    std::string joined_text;
    for (std::size_t i = 0; i < res.text_blocks.size(); ++i) {
        if (i > 0)
            joined_text += "\n";
        joined_text += res.text_blocks[i];
    }

    if (res.is_error) {
        // Preserve any text() output and images captured before the error so the
        // agent can see what completed prior to failure.
        if (!joined_text.empty())
            content.push_back({{"type", "text"}, {"text", joined_text}});
        for (const auto &img : res.images) {
            content.push_back({
                {"type", "image"},
                {"data", img.base64_data},
                {"mimeType", img.mime_type},
            });
        }
        content.push_back({{"type", "text"}, {"text", res.error_message}});
        return {
            {"content", std::move(content)},
            {"isError", true},
        };
    }

    if (!joined_text.empty() || res.images.empty()) {
        content.push_back({{"type", "text"}, {"text", joined_text.empty() ? "(no output)" : joined_text}});
    }
    for (const auto &img : res.images) {
        content.push_back({
            {"type", "image"},
            {"data", img.base64_data},
            {"mimeType", img.mime_type},
        });
    }

    json reply = {
        {"content", std::move(content)},
        {"isError", false},
    };
    if (supports_structured_content()) {
        json sc = {
            {"ok", true},
            {"output", joined_text},
            {"image_count", static_cast<std::int64_t>(res.images.size())},
        };
        if (res.has_return_value)
            sc["return_value"] = res.return_value;
        reply["structuredContent"] = std::move(sc);
    }
    return reply;
}

json McpServer::handle_tools_call(const json &params, const std::atomic<bool> *cancel) {
    if (!params.is_object() || !params.contains("name") || !params["name"].is_string())
        return make_tool_error("validation: tools/call requires 'name' string");

    const std::string name = params["name"].get<std::string>();
    const json args =
        (params.contains("arguments") && !params["arguments"].is_null()) ? params["arguments"] : json::object();

    if (name == "xo_search")
        return handle_xo_search(args);
    if (name == "xo_inspect")
        return handle_xo_js(args, true, config_.default_inspect_timeout_ms, 120000, cancel);
    if (name == "xo_execute") {
        if (config_.policy.read_only)
            return make_tool_error("denied: xo_execute is disabled (--read-only)");
        return handle_xo_js(args, false, config_.default_execute_timeout_ms, 600000, cancel);
    }
    return make_tool_error("validation: unknown MCP tool '" + name +
                           "'; available tools are xo_search, xo_inspect, xo_execute");
}

json McpServer::handle_message(const json &msg, const std::atomic<bool> *cancel) {
    json id = nullptr;
    bool has_id = false;
    try {
        if (!msg.is_object())
            return make_error(nullptr, err::InvalidRequest, "JSON-RPC message must be an object");

        has_id = msg.contains("id");
        id = has_id ? msg["id"] : json(nullptr);
        if (!msg.contains("method") || !msg["method"].is_string()) {
            if (!has_id)
                return nullptr;
            return make_error(id, err::InvalidRequest, "missing string 'method'");
        }

        const std::string method = msg["method"].get<std::string>();
        const json params = msg.contains("params") ? msg["params"] : json::object();

        // Notifications carry no id and receive no reply.
        if (!has_id)
            return nullptr;

        if (method == "initialize")
            return make_result(id, handle_initialize(params));
        if (method == "ping")
            return make_result(id, json::object());
        if (method == "tools/list")
            return make_result(id, handle_tools_list());
        if (method == "tools/call")
            return make_result(id, handle_tools_call(params, cancel));

        return make_error(id, err::MethodNotFound, "unknown method: " + method);
    } catch (const std::exception &e) {
        if (!has_id)
            return nullptr;
        return make_error(id, err::Internal, std::string("internal error: ") + e.what());
    } catch (...) {
        if (!has_id)
            return nullptr;
        return make_error(id, err::Internal, "internal error");
    }
}

void McpServer::run(std::istream &in, std::ostream &out) {
    struct Shared {
        std::mutex mu;
        std::mutex out_mu;
        std::condition_variable cv;
        std::deque<json> queue;
        bool eof = false;

        std::string active_id_key;
        std::atomic<bool> active_cancel{false};
        std::unordered_set<std::string> cancelled_keys;
    } shared;

    auto write_json = [&](const json &payload) {
        std::lock_guard<std::mutex> lock(shared.out_mu);
        out << safe_dump(payload) << "\n";
        out.flush();
    };

    std::thread reader([&]() {
        try {
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                bool blank = true;
                for (unsigned char c : line) {
                    if (c != ' ' && c != '\t') {
                        blank = false;
                        break;
                    }
                }
                if (blank)
                    continue;

                json msg = json::parse(line, nullptr, false);
                if (msg.is_discarded()) {
                    write_json(make_error(nullptr, err::ParseError, "invalid JSON"));
                    continue;
                }

                const bool is_cancel_notif =
                    msg.is_object() && msg.contains("method") && msg["method"].is_string() &&
                    msg["method"].get_ref<const std::string &>() == "notifications/cancelled";
                if (is_cancel_notif) {
                    if (msg.contains("params") && msg["params"].is_object() && msg["params"].contains("requestId")) {
                        const std::string key = id_key(msg["params"]["requestId"]);
                        std::lock_guard<std::mutex> lock(shared.mu);
                        if (shared.active_id_key == key) {
                            shared.active_cancel.store(true);
                        } else {
                            shared.cancelled_keys.insert(key);
                        }
                    }
                    continue;
                }

                if (msg.is_object() && !msg.contains("id")) {
                    // Other notifications (e.g. notifications/initialized) need no reply.
                    continue;
                }

                {
                    std::lock_guard<std::mutex> lock(shared.mu);
                    shared.queue.push_back(std::move(msg));
                }
                shared.cv.notify_one();
            }
        } catch (const std::exception &e) {
            try {
                write_json(make_error(nullptr, err::Internal, std::string("reader error: ") + e.what()));
            } catch (...) {
            }
        } catch (...) {
        }
        {
            std::lock_guard<std::mutex> lock(shared.mu);
            shared.eof = true;
        }
        shared.cv.notify_one();
    });

    while (true) {
        json msg;
        bool pre_cancelled = false;
        {
            std::unique_lock<std::mutex> lock(shared.mu);
            shared.cv.wait(lock, [&]() { return !shared.queue.empty() || shared.eof; });
            if (shared.queue.empty())
                break;
            msg = std::move(shared.queue.front());
            shared.queue.pop_front();

            if (msg.is_object() && msg.contains("id")) {
                shared.active_id_key = id_key(msg["id"]);
                auto it = shared.cancelled_keys.find(shared.active_id_key);
                if (it != shared.cancelled_keys.end()) {
                    pre_cancelled = true;
                    shared.cancelled_keys.erase(it);
                }
                shared.active_cancel.store(pre_cancelled);
            } else {
                shared.active_id_key.clear();
                shared.active_cancel.store(false);
            }
        }

        json reply = handle_message(msg, &shared.active_cancel);

        {
            std::lock_guard<std::mutex> lock(shared.mu);
            shared.active_id_key.clear();
            shared.active_cancel.store(false);
        }

        if (!reply.is_null())
            write_json(reply);
    }

    reader.join();
}

} // namespace xo::codemode
