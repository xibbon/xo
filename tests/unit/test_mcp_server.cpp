// Unit tests for McpServer JSON-RPC framing, protocol negotiation, tools, and cancellation.
#include <doctest.h>

#include "mcp_server.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
#include <thread>
#include <vector>

using namespace xo;
using namespace xo::codemode;

namespace {

class MockMcpTransport : public RpcTransport {
public:
    std::function<json(const std::string &, const json &, bool)> handler;

    json call(const std::string &method, const json &params, const std::optional<std::string> &, bool read_only, int,
              const std::atomic<bool> *cancel) override {
        if (cancel != nullptr && cancel->load())
            throw AdapterError("cancelled", "request cancelled");
        if (handler)
            return handler(method, params, read_only);
        return json::object();
    }

    json list_instances() override {
        return {{"instances", json::array()}, {"default_instance", nullptr}};
    }
};

// Simple thread-safe pipe streambuf so we can feed JSON-RPC lines live to McpServer::run().
class LivePipeBuf : public std::streambuf {
public:
    void push(const std::string &data) {
        std::lock_guard<std::mutex> lock(mu_);
        buf_ += data;
        cv_.notify_all();
    }
    void close() {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
        cv_.notify_all();
    }

protected:
    int_type underflow() override {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&]() { return !buf_.empty() || closed_; });
        if (buf_.empty())
            return traits_type::eof();
        chunk_ = std::move(buf_);
        buf_.clear();
        setg(chunk_.data(), chunk_.data(), chunk_.data() + chunk_.size());
        return traits_type::to_int_type(*gptr());
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::string buf_;
    std::string chunk_;
    bool closed_ = false;
};

} // namespace

TEST_CASE("mcp server: initialize negotiation, tools/list annotations, and read-only flag") {
    MockMcpTransport transport;
    McpServer server(transport);

    auto init = server.handle_message({{"jsonrpc", "2.0"},
                                       {"id", 1},
                                       {"method", "initialize"},
                                       {"params", {{"protocolVersion", "2025-06-18"}}}});
    CHECK(init["result"]["protocolVersion"] == "2025-06-18");
    CHECK(init["result"]["serverInfo"]["name"] == "xo");
    const std::string instr = init["result"]["instructions"].get<std::string>();
    CHECK(!instr.empty());
    CHECK(instr.size() < 1150);
    CHECK(instr.find("catalog_version: " + Catalog::shared().version()) != std::string::npos);
    CHECK(instr.find("xo_search(action='search'") != std::string::npos);
    CHECK(instr.find("xo_execute (edits, saves, run/test, eval)") != std::string::npos);
    CHECK(instr.find("#rrggbb") != std::string::npos);
    CHECK(instr.find("arguments:") != std::string::npos);
    CHECK(instr.find("xo_scene_reload({script})") != std::string::npos);
    CHECK(instr.find("skipped_unsaved") != std::string::npos);
    CHECK(instr.find("validation:") != std::string::npos);
    CHECK(instr.find("unsupported_headless:") != std::string::npos);
    CHECK(instr.find("outcome_unknown:") != std::string::npos);
    CHECK(instr.find("domain workflow rules") == std::string::npos);

    auto list = server.handle_message({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}});
    REQUIRE(list["result"]["tools"].size() == 3);
    CHECK(list["result"]["tools"][0]["name"] == "xo_search");
    CHECK(list["result"]["tools"][0]["annotations"]["readOnlyHint"] == true);
    CHECK(list["result"]["tools"][1]["name"] == "xo_inspect");
    CHECK(list["result"]["tools"][1]["annotations"]["readOnlyHint"] == true);
    CHECK(list["result"]["tools"][2]["name"] == "xo_execute");
    CHECK(list["result"]["tools"][2]["annotations"]["readOnlyHint"] == false);

    // --read-only omits xo_execute, rejects calls to it, and excludes mutating guidance from instructions.
    McpServerConfig ro_cfg;
    ro_cfg.policy.read_only = true;
    ro_cfg.policy.no_eval = true;
    McpServer ro_server(transport, ro_cfg);
    auto ro_init = ro_server.handle_message({{"jsonrpc", "2.0"},
                                             {"id", 20},
                                             {"method", "initialize"},
                                             {"params", {{"protocolVersion", "2025-06-18"}}}});
    const std::string ro_instr = ro_init["result"]["instructions"].get<std::string>();
    CHECK(ro_instr.size() < 1350);
    CHECK(ro_instr.find("This server is read-only: xo_execute is not available.") != std::string::npos);
    CHECK(ro_instr.find("or xo_execute") == std::string::npos);
    CHECK(ro_instr.find("xo_inspect/xo_execute") == std::string::npos);
    CHECK(ro_instr.find("xo_batch") == std::string::npos);
    CHECK(ro_instr.find("xo_scene_reload") == std::string::npos);
    CHECK(ro_instr.find("Policy: --no-eval") != std::string::npos);

    auto ro_list = ro_server.handle_message({{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/list"}});
    REQUIRE(ro_list["result"]["tools"].size() == 2);

    auto denied = ro_server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 4},
         {"method", "tools/call"},
         {"params", {{"name", "xo_execute"}, {"arguments", {{"code", "return 1;"}}}}}});
    CHECK(denied["result"]["isError"] == true);
    CHECK(denied["result"]["content"][0]["text"].get<std::string>().rfind("denied:", 0) == 0);
}

TEST_CASE("mcp server: xo_search, xo_inspect, xo_execute, ImageContent, and legacy protocol version") {
    MockMcpTransport transport;
    transport.handler = [](const std::string &method, const json &, bool) -> json {
        if (method == "editorScreenshot") {
            return {{"source", "viewport"},
                    {"shots", json::array({{{"width", 100}, {"height", 100}, {"image_data", "iVBORw0="}}})}};
        }
        if (method == "nodeCreate")
            return {{"path", "/Enemy"}, {"type", "Node2D"}};
        return json::object();
    };

    McpServer server(transport);
    // Negotiate 2024-11-05 -> structuredContent omitted.
    server.handle_message({{"jsonrpc", "2.0"},
                           {"id", 1},
                           {"method", "initialize"},
                           {"params", {{"protocolVersion", "2024-11-05"}}}});

    auto search = server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 2},
         {"method", "tools/call"},
         {"params", {{"name", "xo_search"}, {"arguments", {{"query", "screenshot"}}}}}});
    CHECK(search["result"]["isError"] == false);
    CHECK(!search["result"].contains("structuredContent"));

    // Upgrade to 2025-06-18 -> structuredContent included on success, omitted on error.
    server.handle_message({{"jsonrpc", "2.0"},
                           {"id", 3},
                           {"method", "initialize"},
                           {"params", {{"protocolVersion", "2025-06-18"}}}});

    auto shot = server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 4},
         {"method", "tools/call"},
         {"params",
          {{"name", "xo_inspect"},
           {"arguments", {{"code", "const s = await tools.xo_editor_screenshot({}); text(s); image(s);"}}}}}});
    CHECK(shot["result"]["isError"] == false);
    CHECK(shot["result"].contains("structuredContent"));
    REQUIRE(shot["result"]["content"].size() == 2);
    CHECK(shot["result"]["content"][0]["type"] == "text");
    CHECK(shot["result"]["content"][0]["text"].get<std::string>().find("iVBORw0=") == std::string::npos);
    CHECK(shot["result"]["content"][1]["type"] == "image");
    CHECK(shot["result"]["content"][1]["data"] == "iVBORw0=");
    CHECK(shot["result"]["content"][1]["mimeType"] == "image/png");

    // xo_inspect denies mutation and omits structuredContent on error.
    auto blocked = server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 5},
         {"method", "tools/call"},
         {"params",
          {{"name", "xo_inspect"},
           {"arguments", {{"code", "return await tools.xo_node_create({ type: 'Node2D' });"}}}}}});
    CHECK(blocked["result"]["isError"] == true);
    CHECK(!blocked["result"].contains("structuredContent"));
    CHECK(blocked["result"]["content"][0]["text"].get<std::string>().rfind("denied:", 0) == 0);

    // xo_execute succeeds.
    auto created = server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 6},
         {"method", "tools/call"},
         {"params",
          {{"name", "xo_execute"},
           {"arguments", {{"code", "return await tools.xo_node_create({ path: '/Enemy', type: 'Node2D' });"}}}}}});
    CHECK(created["result"]["isError"] == false);
    CHECK(created["result"]["structuredContent"]["return_value"]["path"] == "/Enemy");
}

TEST_CASE("mcp server: stdio loop handles CRLF, malformed JSON, and live notifications/cancelled") {
    MockMcpTransport transport;
    McpServer server(transport);

    LivePipeBuf pipe_buf;
    std::istream in(&pipe_buf);
    std::ostringstream out;

    std::thread server_thread([&]() { server.run(in, out); });

    // Send malformed JSON + ping with Windows CRLF + long loop + immediate cancel notification.
    pipe_buf.push("{bad json\r\n");
    pipe_buf.push("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}\r\n");
    pipe_buf.push("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\r\n");
    pipe_buf.push(
        "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"xo_inspect\","
        "\"arguments\":{\"code\":\"while(true){}\",\"timeout_ms\":10000}}}\r\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    pipe_buf.push("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\",\"params\":{\"requestId\":2}}\r\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    pipe_buf.close();

    server_thread.join();

    std::istringstream lines(out.str());
    std::vector<json> replies;
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty())
            replies.push_back(json::parse(line));
    }

    REQUIRE(replies.size() == 3);
    CHECK(replies[0]["error"]["code"] == err::ParseError);
    CHECK(replies[1]["id"] == 1);
    CHECK(replies[1]["result"] == json::object());
    CHECK(replies[2]["id"] == 2);
    CHECK(replies[2]["result"]["isError"] == true);
    CHECK(replies[2]["result"]["content"][0]["text"].get<std::string>().rfind("cancelled:", 0) == 0);
}

TEST_CASE("mcp server: null/wrong-type fields, lone surrogates, error output preservation, and EOF draining") {
    MockMcpTransport transport;
    transport.handler = [](const std::string &method, const json &, bool) -> json {
        if (method == "editorScreenshot") {
            return {{"source", "viewport"},
                    {"shots", json::array({{{"width", 10}, {"height", 10}, {"image_data", "iVBORw0="}}})}};
        }
        return json::object();
    };
    McpServer server(transport);

    // 1. Explicit null action / wrong types return clean errors instead of throwing/aborting.
    auto bad_action = server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 1},
         {"method", "tools/call"},
         {"params", {{"name", "xo_search"}, {"arguments", {{"action", nullptr}}}}}});
    CHECK(bad_action["result"]["isError"] == true);
    CHECK(bad_action["result"]["content"][0]["text"].get<std::string>().rfind("validation:", 0) == 0);

    auto bad_method = server.handle_message({{"jsonrpc", "2.0"}, {"id", 2}, {"method", 5}});
    CHECK(bad_method["error"]["code"] == err::InvalidRequest);

    // 2. Lone UTF-16 surrogate in JS text() does not abort the server.
    auto surr = server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 3},
         {"method", "tools/call"},
         {"params", {{"name", "xo_inspect"}, {"arguments", {{"code", "text('abc\\ud83d');"}}}}}});
    CHECK(surr["result"]["isError"] == false);
    CHECK_NOTHROW(surr.dump());

    // 3. Prior text() output and images are preserved when a script later throws.
    auto partial = server.handle_message(
        {{"jsonrpc", "2.0"},
         {"id", 4},
         {"method", "tools/call"},
         {"params",
          {{"name", "xo_inspect"},
           {"arguments",
            {{"code",
              "const s = await tools.xo_editor_screenshot({}); text('before fail'); image(s); throw new Error('boom');"}}}}}});
    CHECK(partial["result"]["isError"] == true);
    CHECK(!partial["result"].contains("structuredContent"));
    REQUIRE(partial["result"]["content"].size() == 3);
    CHECK(partial["result"]["content"][0]["type"] == "text");
    CHECK(partial["result"]["content"][0]["text"] == "before fail");
    CHECK(partial["result"]["content"][1]["type"] == "image");
    CHECK(partial["result"]["content"][2]["type"] == "text");
    CHECK(partial["result"]["content"][2]["text"].get<std::string>().find("boom") != std::string::npos);

    // 4. Piped stdin reaching EOF immediately drains ALL queued requests without cancelling any.
    std::istringstream piped(
        "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"ping\"}\n"
        "{\"jsonrpc\":\"2.0\",\"method\":5}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"tools/call\",\"params\":{\"name\":\"xo_inspect\",\"arguments\":{\"code\":\"return 1+1;\"}}}\n"
        "{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"tools/call\",\"params\":{\"name\":\"xo_inspect\",\"arguments\":{\"code\":\"return 2+2;\"}}}\n");
    std::ostringstream piped_out;
    server.run(piped, piped_out);

    std::istringstream lines(piped_out.str());
    std::vector<json> replies;
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty())
            replies.push_back(json::parse(line));
    }
    REQUIRE(replies.size() == 3);
    CHECK(replies[0]["id"] == 10);
    CHECK(replies[1]["id"] == 11);
    CHECK(replies[1]["result"]["isError"] == false);
    CHECK(replies[2]["id"] == 12);
    CHECK(replies[2]["result"]["isError"] == false);
}
