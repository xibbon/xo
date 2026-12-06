// Validates the real shipped godot-xo skill (SKILL.md + references/xo-mcp-codemode.md):
// 1) Interface rendering cleanliness (no leftover markers, no CLI ref leaks in MCP,
//    xo-mcp-codemode.md included exclusively for Interface::Mcp).
// 2) Static extraction of every tools.<name>(...) call site and xo_batch step tool name
//    against the live Catalog (catching typos even inside untaken branches).
// 3) Dynamic execution of every fenced javascript/js example block inside QuickJS-ng
//    using the real ToolAdapter and MockTransport.
#include <doctest.h>

#include "catalog.hpp"
#include "js_runtime.hpp"
#include "mock_transport.hpp"
#include "skills.hpp"

#include <filesystem>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace xo;
using namespace xo::codemode;
using namespace xo::skills;
using xo::test::MockTransport;

namespace {

struct CodeBlock {
    std::string file;
    int start_line = 0;
    std::string code;
    bool inspect_only = false;
};

std::vector<CodeBlock> extract_js_blocks(const std::string &file, const std::string &markdown) {
    std::vector<CodeBlock> out;
    std::istringstream in(markdown);
    std::string line;
    int line_no = 0;
    bool in_fence = false;
    bool is_js = false;
    int fence_start = 0;
    std::string buf;

    while (std::getline(in, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!in_fence) {
            if (line.rfind("```", 0) == 0) {
                std::string lang = line.substr(3);
                while (!lang.empty() && (lang.front() == ' ' || lang.front() == '\t'))
                    lang.erase(lang.begin());
                while (!lang.empty() && (lang.back() == ' ' || lang.back() == '\t'))
                    lang.pop_back();
                in_fence = true;
                is_js = (lang == "javascript" || lang == "js");
                fence_start = line_no + 1;
                buf.clear();
            }
        } else {
            if (line.rfind("```", 0) == 0) {
                if (is_js) {
                    CodeBlock b;
                    b.file = file;
                    b.start_line = fence_start;
                    b.code = buf;
                    b.inspect_only = (buf.find("// Run in xo_inspect") != std::string::npos);
                    out.push_back(std::move(b));
                }
                in_fence = false;
                is_js = false;
                buf.clear();
            } else if (is_js) {
                buf += line + "\n";
            }
        }
    }
    return out;
}

std::vector<std::string> extract_static_tool_calls(const std::string &code) {
    static const std::regex call_re(R"(\btools\.(xo_[a-zA-Z0-9_]+)\s*\()");
    std::vector<std::string> names;
    for (std::sregex_iterator it(code.begin(), code.end(), call_re), end; it != end; ++it)
        names.push_back((*it)[1].str());
    return names;
}

std::vector<std::string> extract_static_batch_tools(const std::string &code) {
    static const std::regex batch_tool_re(R"(\btool\s*:\s*["'](xo_[a-zA-Z0-9_]+)["'])");
    std::vector<std::string> names;
    for (std::sregex_iterator it(code.begin(), code.end(), batch_tool_re), end; it != end; ++it)
        names.push_back((*it)[1].str());
    return names;
}

constexpr const char *kTinyPngBase64 = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8/5+hHgAHggJ/"
                                       "PchI7wAAAABJRU5ErkJggg==";

MockTransport make_skill_mock_transport() {
    MockTransport transport;
    transport.handler = [](const std::string &method, const json & /*params*/, bool) -> json {
        if (method == "editorState") {
            return {{"ready", true},
                    {"godot_version", "4.7.0"},
                    {"current_scene", "res://main.tscn"},
                    {"current_scene_unsaved", false},
                    {"new_errors_since_last_request", 0}};
        }
        if (method == "sceneCurrent")
            return {{"current_scene", "res://main.tscn"}};
        if (method == "sceneTree") {
            return {{"total_node_count", 2},
                    {"returned_node_count", 2},
                    {"root_node",
                     {{"name", "Main"},
                      {"path", "/"},
                      {"type", "Node3D"},
                      {"children",
                       json::array({{{"name", "Player"}, {"path", "/Player"}, {"type", "CharacterBody3D"}}})}}}};
        }
        if (method == "batch") {
            return {{"ok", true},
                    {"dry_run", false},
                    {"executed_count", 1},
                    {"rolled_back", false},
                    {"rollback_scope", "not_needed"},
                    {"steps", json::array()}};
        }
        if (method == "sceneSave")
            return {{"saved", true}, {"path", "res://main.tscn"}};
        if (method == "editorScreenshot") {
            return {{"source", "viewport"},
                    {"shots",
                     json::array({{{"width", 64},
                                   {"height", 64},
                                   {"image_data", kTinyPngBase64}}})}};
        }
        if (method == "tileSetExportImage") {
            return {{"source_id", 0},
                    {"width", 64},
                    {"height", 64},
                    {"original_width", 64},
                    {"original_height", 64},
                    {"image_base64", kTinyPngBase64}};
        }
        if (method == "eval")
            return {{"mode", "expression"}, {"result", "{\"major\":4,\"minor\":7}"}, {"output", json::array()}};
        if (method == "scriptPatch")
            return {{"path", "res://player/player.gd"}, {"replacements", 1}, {"diagnostics", json::array()}};
        if (method == "scriptCheck")
            return {{"path", "res://player/player.gd"}, {"diagnostics", json::array()}, {"functions", json::array()}};
        if (method == "sceneReload")
            return {{"current_scene", "res://main.tscn"},
                    {"reloaded", json::array({"res://main.tscn"})},
                    {"skipped_unsaved", json::array()}};
        if (method == "projectRun")
            return {{"running", true}, {"destination", "editor"}};
        if (method == "gameStatus")
            return {{"state", "live"}, {"paused", false}, {"launch_mode", "separate_process"}};
        if (method == "debugErrors")
            return {{"errors", json::array()},
                    {"warnings", json::array()},
                    {"total_errors", 0},
                    {"total_warnings", 0},
                    {"omitted_groups", 0}};
        if (method == "projectStop")
            return {{"stopped", true}};
        if (method == "testRun")
            return {{"status", "passed"},
                    {"summary", {{"total", 1}, {"passed", 1}, {"failed", 0}, {"errors", 0}, {"skipped", 0}}}};
        if (method == "editorSelectionSet")
            return {{"paths", json::array()}};
        if (method == "editorDialogClose")
            return {{"closed", true}};
        return json::object();
    };
    return transport;
}

} // namespace

TEST_CASE("shipped skill: interface rendering cleanliness and file inclusion") {
    const fs::path skill_dir = fs::path(XO_SOURCE_DIR) / "addon" / "xo" / "skills" / kSkillId;
    REQUIRE(fs::is_regular_file(skill_dir / kEntryFile));
    REQUIRE(fs::is_regular_file(skill_dir / "references" / "xo-mcp-codemode.md"));

    const FileMap source = read_tree(skill_dir);
    const FileMap cli_tree = render_skill(source, "xo", "1.2.0", false, Interface::Cli);
    const FileMap mcp_tree = render_skill(source, "xo", "1.2.0", false, Interface::Mcp);

    // CLI includes CLI xo-* references and omits xo-mcp-codemode.md.
    CHECK(cli_tree.count("references/xo-editor-and-scenes.md") == 1);
    CHECK(cli_tree.count("references/xo-mcp-codemode.md") == 0);
    CHECK(cli_tree.count("references/core-principles.md") == 1);

    // MCP includes xo-mcp-codemode.md and shared design refs, and omits CLI xo-* refs.
    CHECK(mcp_tree.count("references/xo-mcp-codemode.md") == 1);
    CHECK(mcp_tree.count("references/core-principles.md") == 1);
    for (const auto &entry : mcp_tree) {
        const std::string &rel = entry.first;
        if (rel.rfind("references/xo-", 0) == 0)
            CHECK_MESSAGE(rel == "references/xo-mcp-codemode.md", "Unexpected CLI reference in MCP tree: " << rel);
    }

    // No unrendered template markers or CLI reference leaks in rendered MCP SKILL.md.
    const std::string &mcp_skill = mcp_tree.at("SKILL.md");
    CHECK(mcp_skill.find("<!--xo-") == std::string::npos);
    CHECK(mcp_skill.find("<!--/xo-") == std::string::npos);
    CHECK(mcp_skill.find("{{xo") == std::string::npos);
    CHECK(mcp_skill.find("references/xo-mcp-codemode.md") != std::string::npos);
    CHECK(mcp_skill.find("references/xo-editor-and-scenes.md") == std::string::npos);
    CHECK(mcp_skill.find("references/xo-batch-and-eval.md") == std::string::npos);
    CHECK(mcp_skill.find("xo-*") == std::string::npos);

    const std::string &mcp_ref = mcp_tree.at("references/xo-mcp-codemode.md");
    CHECK(mcp_ref.find("{{xo") == std::string::npos);
    CHECK(mcp_ref.find("xo_modeler_") == std::string::npos);

    // agents/openai.yaml must stay interface-neutral (no CLI-only "with the xo command").
    REQUIRE(mcp_tree.count("agents/openai.yaml") == 1);
    CHECK(mcp_tree.at("agents/openai.yaml").find("with the xo command") == std::string::npos);
}

TEST_CASE("shipped skill: MCP JS examples pass static catalog checks and QuickJS execution") {
    const fs::path skill_dir = fs::path(XO_SOURCE_DIR) / "addon" / "xo" / "skills" / kSkillId;
    const FileMap source = read_tree(skill_dir);
    const FileMap mcp_tree = render_skill(source, "xo", "1.2.0", false, Interface::Mcp);

    const auto skill_blocks = extract_js_blocks("SKILL.md", mcp_tree.at("SKILL.md"));
    const auto ref_blocks =
        extract_js_blocks("references/xo-mcp-codemode.md", mcp_tree.at("references/xo-mcp-codemode.md"));
    CHECK_MESSAGE(skill_blocks.size() >= 3, "Expected >= 3 JS blocks in MCP SKILL.md");
    CHECK_MESSAGE(ref_blocks.size() >= 5, "Expected >= 5 JS blocks in references/xo-mcp-codemode.md");

    std::vector<CodeBlock> all_blocks;
    all_blocks.insert(all_blocks.end(), skill_blocks.begin(), skill_blocks.end());
    all_blocks.insert(all_blocks.end(), ref_blocks.begin(), ref_blocks.end());

    const Catalog &catalog = Catalog::shared();
    for (const auto &block : all_blocks) {
        CAPTURE(block.file);
        CAPTURE(block.start_line);

        // 1. Static check: every tools.<name>(...) call site exists in the catalog (or is xo_list_instances).
        const auto static_calls = extract_static_tool_calls(block.code);
        REQUIRE_MESSAGE(!static_calls.empty(), "JS block in " << block.file << ":" << block.start_line
                                                              << " has no tools.xo_* calls");
        for (const auto &name : static_calls) {
            CAPTURE(name);
            if (name == "xo_list_instances")
                continue;
            const auto *tool = catalog.find_tool(name);
            REQUIRE_MESSAGE(tool != nullptr, "Unknown tool in " << block.file << ":" << block.start_line << ": " << name);
            if (block.inspect_only) {
                CHECK_MESSAGE(tool->effect == "read",
                              "Non-read tool " << name << " used inside xo_inspect block at " << block.file << ":"
                                               << block.start_line);
            }
        }

        // Static check: every tool referenced inside xo_batch steps exists and is not client-only xo_list_instances.
        for (const auto &step_tool : extract_static_batch_tools(block.code)) {
            CAPTURE(step_tool);
            CHECK(step_tool != "xo_list_instances");
            const auto *tool = catalog.find_tool(step_tool);
            REQUIRE_MESSAGE(tool != nullptr, "Unknown batch step tool in " << block.file << ":" << block.start_line
                                                                           << ": " << step_tool);
        }

        // 2. Dynamic execution in QuickJS-ng through the real ToolAdapter.
        MockTransport transport = make_skill_mock_transport();
        JsRuntime rt(transport, catalog);
        JsExecOptions opts;
        opts.policy.read_only = block.inspect_only;
        opts.timeout_ms = 5000;

        const JsExecResult res = rt.execute(block.code, opts);
        CHECK_MESSAGE(!res.is_error,
                      "Execution failed in " << block.file << ":" << block.start_line << ": " << res.error_message);

        if (block.code.find("image(") != std::string::npos) {
            CHECK_MESSAGE(!res.images.empty(),
                          "Block calling image() emitted no images at " << block.file << ":" << block.start_line);
            for (const auto &tb : res.text_blocks)
                CHECK(tb.find(kTinyPngBase64) == std::string::npos);
        }
    }

    // Regression: failed batch in SKILL.md must NOT call sceneSave and must surface batch.steps.
    {
        REQUIRE(skill_blocks.size() >= 2);
        MockTransport transport = make_skill_mock_transport();
        transport.handler = [](const std::string &method, const json &, bool) -> json {
            if (method == "batch") {
                return {{"ok", false},
                        {"failed_index", 0},
                        {"rollback_scope", "not_needed"},
                        {"steps", json::array({{{"index", 0}, {"status", "invalid"}, {"validation", "bad path"}}})},
                        {"left_state", nullptr}};
            }
            return json::object();
        };
        JsRuntime rt(transport, catalog);
        JsExecOptions opts;
        opts.policy.read_only = false;
        const JsExecResult res = rt.execute(skill_blocks[1].code, opts);
        CHECK(!res.is_error);
        REQUIRE(!res.text_blocks.empty());
        CHECK(res.text_blocks[0].find("bad path") != std::string::npos);
        for (const auto &call : transport.calls)
            CHECK_MESSAGE(call.method != "sceneSave", "Failed batch example must not call sceneSave");
    }

    // Regression: orientation example in SKILL.md works when no scene is open, and also
    // proceeds when default_instance is null (two editors open, app passed explicitly).
    {
        class TwoEditorMock : public MockTransport {
        public:
            json list_instances() override {
                return {{"instances",
                         json::array({{{"name", "godot-1"}, {"project_path", "/a"}, {"transport", "unix"}, {"pid", 1}, {"default", false}},
                                      {{"name", "godot-2"}, {"project_path", "/b"}, {"transport", "unix"}, {"pid", 2}, {"default", false}}})},
                        {"default_instance", nullptr}};
            }
        };
        TwoEditorMock transport;
        transport.handler = [](const std::string &method, const json &, bool) -> json {
            if (method == "editorState")
                return {{"ready", true}, {"current_scene", nullptr}};
            return json::object();
        };
        JsRuntime rt(transport, catalog);
        JsExecOptions opts;
        opts.policy.read_only = true;
        opts.app = "godot-2";
        const JsExecResult res = rt.execute(skill_blocks[0].code, opts);
        CHECK(!res.is_error);
        REQUIRE(!res.text_blocks.empty());
        CHECK(res.text_blocks[0].find("godot-2") != std::string::npos);
        bool called_state = false;
        for (const auto &call : transport.calls) {
            if (call.method == "editorState")
                called_state = true;
            CHECK_MESSAGE(call.method != "sceneTree", "Orientation example must not call sceneTree with no open scene");
        }
        CHECK(called_state);
    }

    // Regression: game-run recipe tolerates initial "stopped" before launch, then polls
    // through "launching" until "live" (3 polls total).
    {
        REQUIRE(ref_blocks.size() >= 5);
        int status_polls = 0;
        const char *states[] = {"stopped", "launching", "live"};
        MockTransport transport = make_skill_mock_transport();
        auto base_handler = transport.handler;
        transport.handler = [&](const std::string &method, const json &params, bool ro) -> json {
            if (method == "gameStatus") {
                const char *st = status_polls < 3 ? states[status_polls] : "live";
                ++status_polls;
                return {{"state", st}, {"paused", false}};
            }
            return base_handler(method, params, ro);
        };
        JsRuntime rt(transport, catalog);
        JsExecOptions opts;
        opts.policy.read_only = false;
        const JsExecResult res = rt.execute(ref_blocks[4].code, opts);
        CHECK(!res.is_error);
        CHECK(status_polls == 3);
    }
}
