// Unit tests for QuickJS-ng JsRuntime sandbox, helpers, timeouts, caps, and cancellation.
#include <doctest.h>

#include "js_runtime.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace xo;
using namespace xo::codemode;

namespace {

class MockTransport : public RpcTransport {
public:
    struct CallRecord {
        std::string method;
        json params;
        bool read_only = false;
    };

    std::function<json(const std::string &, const json &, bool)> handler;
    std::vector<CallRecord> calls;

    json call(const std::string &method, const json &params, const std::optional<std::string> & /*app_override*/,
              bool read_only, int /*timeout_ms*/, const std::atomic<bool> *cancel) override {
        if (cancel != nullptr && cancel->load())
            throw AdapterError("cancelled", "request cancelled");
        calls.push_back({method, params, read_only});
        if (handler)
            return handler(method, params, read_only);
        return json::object();
    }

    json list_instances() override {
        return {
            {"instances",
             json::array({{{"name", "godot-1"},
                           {"project_path", "/tmp/demo"},
                           {"transport", "unix"},
                           {"pid", 1234},
                           {"default", true}}})},
            {"default_instance", "godot-1"},
        };
    }
};

} // namespace

TEST_CASE("js runtime: async tool chaining, return value, and discovery globals") {
    MockTransport transport;
    transport.handler = [](const std::string &method, const json & /*params*/, bool) -> json {
        if (method == "editorState")
            return {{"ready", true}, {"scene_path", "res://main.tscn"}};
        if (method == "sceneTree")
            return {{"root", {{"name", "Main"}, {"children", json::array({{{"name", "Player"}}})}}}};
        return json::object();
    };

    JsRuntime rt(transport);
    JsExecOptions opts;
    opts.policy.read_only = true;

    auto res = rt.execute(R"(
        const found = await searchTools("scene tree");
        const desc = await describeTool("xo_scene_tree");
        const state = await tools.xo_editor_state();
        const tree = await tools.xo_scene_tree({});
        return {
            count: found.tools.length,
            has_schema: !!desc.input_schema,
            scene: state.scene_path,
            child: tree.root.children[0].name,
            all_count: ALL_TOOLS.length,
            tmp: tempPath("shot.png").includes("shot.png"),
        };
    )",
                          opts);
    REQUIRE(!res.is_error);
    REQUIRE(res.has_return_value);
    CHECK(res.return_value["count"].get<int>() >= 1);
    CHECK(res.return_value["has_schema"] == true);
    CHECK(res.return_value["scene"] == "res://main.tscn");
    CHECK(res.return_value["child"] == "Player");
    CHECK(res.return_value["all_count"].get<int>() >= 290);
    CHECK(res.return_value["tmp"] == true);
    REQUIRE(res.text_blocks.size() == 1);
}

TEST_CASE("js runtime: read-only denial and error prefix catchability") {
    MockTransport transport;
    JsRuntime rt(transport);
    JsExecOptions opts;
    opts.policy.read_only = true;

    auto res = rt.execute(R"(
        try {
            await tools.xo_node_create({ type: "Node2D" });
            return "unexpected";
        } catch (e) {
            return e.message;
        }
    )",
                          opts);
    REQUIRE(!res.is_error);
    CHECK(res.return_value.get<std::string>().rfind("denied:", 0) == 0);
    CHECK(transport.calls.empty());
}

TEST_CASE("js runtime: screenshot image attachment and text redaction") {
    MockTransport transport;
    transport.handler = [](const std::string &method, const json &, bool) -> json {
        if (method == "editorScreenshot") {
            return {
                {"source", "viewport"},
                {"shots", json::array({
                              {{"label", "main"}, {"width", 320}, {"height", 240}, {"image_data", "AAAA1234"}},
                          })},
            };
        }
        return json::object();
    };

    JsRuntime rt(transport);
    auto res = rt.execute(R"(
        const shot = await tools.xo_editor_screenshot({});
        text("captured:", shot);
        image(shot.shots[0].image_data);
        image(shot);
    )",
                          JsExecOptions{});
    REQUIRE(!res.is_error);
    REQUIRE(res.images.size() == 2);
    CHECK(res.images[0].base64_data == "AAAA1234");
    CHECK(res.images[1].base64_data == "AAAA1234");
    REQUIRE(res.text_blocks.size() == 1);
    CHECK(res.text_blocks[0].find("AAAA1234") == std::string::npos);
    CHECK(res.text_blocks[0].find("[image #1:") != std::string::npos);
}

TEST_CASE("js runtime: xo_list_instances and xo_node_group_set") {
    MockTransport transport;
    std::vector<std::string> stored_groups = {"enemies"};
    transport.handler = [&](const std::string &method, const json &params, bool) -> json {
        if (method == "nodeGroupsSet") {
            stored_groups = params["groups"].get<std::vector<std::string>>();
            return {{"node_path", params["path"]}, {"groups", stored_groups}};
        }
        return json::object();
    };

    JsRuntime rt(transport);
    auto res = rt.execute(R"(
        const list = await tools.xo_list_instances();
        const updated = await tools.xo_node_group_set({ path: "/Boss", groups: ["bosses"] });
        return { default_inst: list.default_instance, groups: updated.groups };
    )",
                          JsExecOptions{});
    REQUIRE(!res.is_error);
    CHECK(res.return_value["default_inst"] == "godot-1");
    CHECK(res.return_value["groups"] == json::array({"bosses"}));
}

TEST_CASE("js runtime: infinite loop timeout, memory cap, cancellation, and output truncation") {
    MockTransport transport;
    JsRuntime rt(transport);

    // 1. Timeout interrupts infinite loop.
    {
        JsExecOptions opts;
        opts.timeout_ms = 50;
        auto res = rt.execute("while (true) {}", opts);
        CHECK(res.is_error);
        CHECK(res.error_message.rfind("timeout:", 0) == 0);
    }

    // 2. External cancel flag interrupts running loop.
    {
        std::atomic<bool> cancel{false};
        JsExecOptions opts;
        opts.timeout_ms = 5000;
        opts.cancel = &cancel;
        std::thread killer([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            cancel.store(true);
        });
        auto res = rt.execute("while (true) {}", opts);
        killer.join();
        CHECK(res.is_error);
        CHECK(res.error_message.rfind("cancelled:", 0) == 0);
    }

    // 3. Memory limit stops runaway allocation.
    {
        JsExecOptions opts;
        opts.memory_limit_bytes = 4u * 1024u * 1024u;
        auto res = rt.execute("const a = []; for (let i = 0; i < 1000000; i++) a.push('x'.repeat(1024));", opts);
        CHECK(res.is_error);
    }

    // 4. Text output truncation cap.
    {
        JsExecOptions opts;
        opts.max_text_bytes = 100;
        auto res = rt.execute("for (let i = 0; i < 20; i++) text('0123456789abcdef');", opts);
        REQUIRE(!res.is_error);
        CHECK(res.truncated_text);
        CHECK(res.text_blocks.back().find("truncated") != std::string::npos);
    }
}

TEST_CASE("js runtime: lone UTF-16 surrogates, Error formatting, and unhandled promise rejections") {
    MockTransport transport;
    transport.handler = [](const std::string &method, const json &, bool) -> json {
        if (method == "sceneSave")
            throw AdapterError("remote_error", "save failed");
        return json::object();
    };
    JsRuntime rt(transport);

    // Lone UTF-16 surrogate in values AND object keys becomes a single U+FFFD and never throws.
    {
        auto res = rt.execute(R"(text("abc\ud83d"); text({ ["k\ud83d"]: 1 }); return "x\udc00";)", JsExecOptions{});
        REQUIRE(!res.is_error);
        REQUIRE(res.text_blocks.size() == 2);
        CHECK(res.text_blocks[0] == std::string("abc\xEF\xBF\xBD"));
        CHECK(res.text_blocks[1] == std::string("{\"k\xEF\xBF\xBD\":1}"));
        CHECK_NOTHROW(json(res.text_blocks[0]).dump());
        CHECK_NOTHROW(json(res.text_blocks[1]).dump());
    }

    // Error objects format cleanly with stack trace in text()/console.log() instead of printing "{}".
    {
        auto res = rt.execute(R"(text(new Error("boom")); console.log(new TypeError("bad"));)", JsExecOptions{});
        REQUIRE(!res.is_error);
        REQUIRE(res.text_blocks.size() == 2);
        CHECK(res.text_blocks[0].rfind("Error: boom\n", 0) == 0);
        CHECK(res.text_blocks[0].find("<xo-script>") != std::string::npos);
        CHECK(res.text_blocks[1].rfind("TypeError: bad\n", 0) == 0);
    }

    // Fire-and-forget rejected promise must fail the script instead of reporting success.
    {
        auto res = rt.execute(R"(tools.xo_scene_save({}); return "saved ok";)", JsExecOptions{});
        CHECK(res.is_error);
        CHECK(res.error_message.find("save failed") != std::string::npos);
    }

    // Regression: unhandled rejected promise followed by a caught rejected promise
    // must NOT be erased via promise pointer reuse.
    {
        JsExecOptions ro_opts;
        ro_opts.policy.read_only = true;
        auto res = rt.execute(R"(
            tools.xo_scene_save({});
            try { await tools.xo_scene_save({}); } catch (e) {}
            return "saved ok";
        )",
                              ro_opts);
        CHECK(res.is_error);
        CHECK(res.error_message.rfind("denied:", 0) == 0);
    }

    // Handled rejected promise still succeeds.
    {
        auto res = rt.execute(R"(tools.xo_scene_save({}).catch(() => {}); return "handled";)", JsExecOptions{});
        CHECK(!res.is_error);
        CHECK(res.return_value == "handled");
    }
}
