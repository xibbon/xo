// Unit tests for VariantCodec, ToolAdapter, effect gating, xo_batch, and ImageRegistry.
#include <doctest.h>

#include "tool_adapter.hpp"
#include "variant_codec.hpp"

#include <limits>

using namespace xo;
using namespace xo::codemode;

TEST_CASE("variant codec: general Variant encoding") {
    std::string out, err;
    CHECK(encode_variant_expression(nullptr, "", out, err));
    CHECK(out == "null");

    CHECK(encode_variant_expression(true, "", out, err));
    CHECK(out == "true");

    CHECK(encode_variant_expression(42, "", out, err));
    CHECK(out == "42");

    CHECK(encode_variant_expression(0.5, "", out, err));
    CHECK(out == "0.5");

    CHECK(encode_variant_expression("hello \"world\"", "", out, err));
    CHECK(out == "\"hello \\\"world\\\"\"");

    CHECK(encode_variant_expression(json::array({1, "a", true, nullptr}), "", out, err));
    CHECK(out == "[1, \"a\", true, null]");

    CHECK(encode_variant_expression(json{{"variant_expression", "Vector3(1, 2, 3)"}}, "", out, err));
    CHECK(out == "Vector3(1, 2, 3)");

    // Reject empty expression or arbitrary objects.
    CHECK(!encode_variant_expression(json{{"variant_expression", "   "}}, "", out, err));
    CHECK(!encode_variant_expression(json{{"x", 1}}, "", out, err));
    CHECK(!encode_variant_expression(json{{"variant_expression", "1"}, {"extra", 2}}, "", out, err));
}

TEST_CASE("variant codec: typed Variant fields (Vector, Color, Basis, Float)") {
    std::string out, err;

    CHECK(encode_variant_expression(json::array({1, 2, 3}), "Vector3", out, err));
    CHECK(out == "Vector3(1, 2, 3)");

    CHECK(!encode_variant_expression(json::array({1, 2}), "Vector3", out, err));
    CHECK(!encode_variant_expression(json::array({1.5, 2}), "Vector2i", out, err));
    CHECK(encode_variant_expression(json::array({1, 2}), "Vector2i", out, err));
    CHECK(out == "Vector2i(1, 2)");

    CHECK(encode_variant_expression("#ff0080", "Color", out, err));
    CHECK(out.rfind("Color(1, 0, ", 0) == 0);
    CHECK(encode_variant_expression(json::array({1, 0, 0}), "Color", out, err));
    CHECK(out == "Color(1, 0, 0, 1)");
    CHECK(!encode_variant_expression("#zzzzzz", "Color", out, err));

    CHECK(encode_variant_expression(json::array({1, 0, 0, 0, 1, 0, 0, 0, 1}), "Basis", out, err));
    CHECK(out == "Basis(Vector3(1, 0, 0), Vector3(0, 1, 0), Vector3(0, 0, 1))");

    CHECK(encode_variant_expression(1.5, "Float", out, err));
    CHECK(out == "1.5");
    CHECK(!encode_variant_expression("1.5", "Float", out, err));
}

TEST_CASE("tool adapter: strict unknown keys, defaults vs null, and nodeSetProperty") {
    ToolAdapter adapter;

    // Unknown key produces nearest-key hint.
    try {
        adapter.prepare("xo_node_property_set",
                        {{"node_path", "/Player"}, {"property_name", "speed"}, {"value", 5}}, {});
        FAIL("expected validation error");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "validation");
        CHECK(std::string(e.what()).find("did you mean 'path'?") != std::string::npos);
    }

    // nodeSetProperty with null sets is_nil: true, value: "".
    auto prep_nil = adapter.prepare("xo_node_property_set",
                                    {{"path", "/Player"}, {"property_name", "texture"}, {"value", nullptr}}, {});
    CHECK(prep_nil.method == "nodeSetProperty");
    CHECK(prep_nil.wire_params["is_nil"] == true);
    CHECK(prep_nil.wire_params["value"] == "");

    // nodeSetProperty with string quotes as Godot string literal and defaults is_nil: false.
    auto prep_str = adapter.prepare("xo_node_property_set",
                                    {{"path", "/Player"}, {"property_name", "name"}, {"value", "Hero"}}, {});
    CHECK(prep_str.wire_params["is_nil"] == false);
    CHECK(prep_str.wire_params["value"] == "\"Hero\"");

    // Defaults apply only when omitted; explicit null does not trigger default.
    auto prep_shot = adapter.prepare("xo_editor_screenshot", json::object(), {});
    CHECK(prep_shot.wire_params["source"] == "auto");
    CHECK(prep_shot.wire_params["include_image"] == true);
    CHECK(prep_shot.wire_params["max_resolution"] == 640);

    try {
        adapter.prepare("xo_editor_screenshot", {{"include_image", nullptr}}, {});
        FAIL("explicit null on non-nullable field with default must fail");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "validation");
    }
}

TEST_CASE("tool adapter: read-only, no-eval, allow-quit, and xo_batch") {
    ToolAdapter adapter;
    AccessPolicy ro;
    ro.read_only = true;

    // Read-only allows read tools, denies write tools.
    CHECK(adapter.prepare("xo_scene_tree", json::object(), ro).is_read_only);
    try {
        adapter.prepare("xo_node_create", {{"type", "Node2D"}}, ro);
        FAIL("expected denied error");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "denied");
    }

    // Read-only denies non-dry-run batch and write steps inside dry-run batch.
    try {
        adapter.prepare("xo_batch",
                        {{"steps", json::array({{{"tool", "xo_scene_tree"}, {"arguments", json::object()}}})}}, ro);
        FAIL("expected denied error for dry_run:false");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "denied");
    }
    try {
        adapter.prepare("xo_batch",
                        {{"dry_run", true},
                         {"steps", json::array({{{"tool", "xo_node_create"}, {"arguments", {{"path", "/A"}, {"type", "Node"}}}}})}},
                        ro);
        FAIL("expected denied error for write step in read-only batch");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "denied");
    }

    // Legacy `args` step key is rejected with validation error (must use `arguments`).
    try {
        adapter.prepare("xo_batch",
                        {{"dry_run", true},
                         {"steps", json::array({{{"tool", "xo_scene_tree"}, {"args", json::object()}}})}},
                        ro);
        FAIL("expected validation error for unknown step key 'args'");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "validation");
    }

    // Read-only allows dry-run batch with only read steps.
    auto ro_batch = adapter.prepare(
        "xo_batch",
        {{"dry_run", true}, {"steps", json::array({{{"tool", "xo_scene_tree"}, {"arguments", json::object()}}})}}, ro);
    CHECK(ro_batch.is_read_only);
    CHECK(ro_batch.wire_params["steps"][0]["request"]["method"] == "sceneTree");

    // Full mode translates mutating batch step with Variant conversion.
    auto rw_batch = adapter.prepare(
        "xo_batch",
        {{"steps",
          json::array({{{"tool", "xo_node_property_set"},
                        {"arguments",
                         {{"path", "/Player"},
                          {"property_name", "position"},
                          {"value", {{"variant_expression", "Vector2(10, 20)"}}}},
                        },
                        {"label", "move"}}})}},
        {});
    CHECK(!rw_batch.is_read_only);
    CHECK(rw_batch.wire_params["steps"][0]["request"]["method"] == "nodeSetProperty");
    CHECK(rw_batch.wire_params["steps"][0]["request"]["params"]["value"] == "Vector2(10, 20)");
    CHECK(rw_batch.wire_params["steps"][0]["label"] == "move");

    // --no-eval blocks eval tools.
    AccessPolicy no_eval;
    no_eval.no_eval = true;
    try {
        adapter.prepare("xo_eval", {{"code", "1+1"}}, no_eval);
        FAIL("expected denied");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "denied");
    }

    // xo_editor_quit denied by default, allowed with allow_quit.
    try {
        adapter.prepare("xo_editor_quit", json::object(), {});
        FAIL("expected denied");
    } catch (const AdapterError &e) {
        CHECK(e.prefix() == "denied");
    }
    AccessPolicy quit_ok;
    quit_ok.allow_quit = true;
    CHECK(adapter.prepare("xo_editor_quit", json::object(), quit_ok).method == "editorQuit");
}

TEST_CASE("image registry: extracts base64, redacts text, and collects images") {
    const ToolInfo *shot_tool = Catalog::shared().find_tool("xo_editor_screenshot");
    REQUIRE(shot_tool != nullptr);

    json result = {
        {"source", "viewport"},
        {"shots", json::array({
                      {{"label", "main"}, {"width", 640}, {"height", 360}, {"image_data", "iVBORw0KGgo="}},
                  })},
    };
    ImageRegistry reg;
    reg.extract_from_result(*shot_tool, result);

    REQUIRE(result["shots"][0]["image_data"].is_object());
    CHECK(result["shots"][0]["image_data"]["__xo_image_id"] == 1);

    json redacted = reg.redact_for_text(result);
    const std::string text_dump = redacted.dump();
    CHECK(text_dump.find("iVBORw0KGgo=") == std::string::npos);
    CHECK(text_dump.find("[image #1: image/png, 640x360") != std::string::npos);

    std::vector<ImageEntry> collected;
    std::string err;
    // Whole screenshot result
    CHECK(reg.collect_images(result, collected, err));
    REQUIRE(collected.size() == 1);
    CHECK(collected[0].base64_data == "iVBORw0KGgo=");
    CHECK(collected[0].mime_type == "image/png");

    // Individual image_data handle (74xogot SKILL.md style: image(item.image_data))
    collected.clear();
    CHECK(reg.collect_images(result["shots"][0]["image_data"], collected, err));
    REQUIRE(collected.size() == 1);
    CHECK(collected[0].base64_data == "iVBORw0KGgo=");

    // Single shot object
    collected.clear();
    CHECK(reg.collect_images(result["shots"][0], collected, err));
    REQUIRE(collected.size() == 1);
    CHECK(collected[0].base64_data == "iVBORw0KGgo=");

    // Raw MCP/74xogot image block
    collected.clear();
    CHECK(reg.collect_images(json{{"type", "image"}, {"data", "Qk0="}, {"mimeType", "image/jpeg"}}, collected, err));
    REQUIRE(collected.size() == 1);
    CHECK(collected[0].base64_data == "Qk0=");
    CHECK(collected[0].mime_type == "image/jpeg");
}
