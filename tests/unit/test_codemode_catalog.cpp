// Unit tests for Code-Mode Catalog and summary-first discovery.
#include <doctest.h>

#include "catalog.hpp"

#include <unordered_set>

using namespace xo;
using namespace xo::codemode;

TEST_CASE("codemode catalog: integrity, version, and default visibility") {
    const Catalog &cat = Catalog::shared();
    CHECK(cat.version().rfind("1.", 0) == 0);
    CHECK(cat.version().size() == 10);
    CHECK(cat.tools().size() >= 290);
    CHECK(cat.namespaces().size() >= 30);

    // No duplicate tool names.
    std::unordered_set<std::string> seen;
    for (const auto &t : cat.tools()) {
        CHECK(seen.insert(t.name).second);
        CHECK(!t.namespace_name.empty());
        CHECK(!t.effect.empty());
        CHECK(!t.description.empty());
    }

    // xo_editor_quit is hidden by default and visible when allow_quit is enabled.
    CHECK(cat.find_tool("xo_editor_quit", AccessPolicy{}) == nullptr);
    AccessPolicy quit_ok;
    quit_ok.allow_quit = true;
    const ToolInfo *quit = cat.find_tool("xo_editor_quit", quit_ok);
    REQUIRE(quit != nullptr);
    CHECK(quit->effect == "protected_operation");

    // Client-side helper and 74xogot node group parity (xo_node_group_set only).
    CHECK(cat.find_tool("xo_list_instances") != nullptr);
    CHECK(cat.find_tool("xo_node_group_set") != nullptr);
    CHECK(cat.find_tool("xo_node_group_add") == nullptr);
    CHECK(cat.find_tool("xo_node_group_remove") == nullptr);
}

TEST_CASE("codemode catalog: summary-only keyword search ranking") {
    const Catalog &cat = Catalog::shared();

    auto cam = cat.search("camera", std::nullopt, std::nullopt, 10);
    CHECK(cam["catalog_version"] == cat.version());
    CHECK(cam["total_matches"].get<int>() >= 4);
    REQUIRE(!cam["tools"].empty());
    // Summary-only: must not include input_schema/output_schema.
    for (const auto &entry : cam["tools"]) {
        CHECK(entry.contains("name"));
        CHECK(entry.contains("namespace"));
        CHECK(entry.contains("effect"));
        CHECK(entry.contains("description"));
        CHECK(!entry.contains("input_schema"));
        CHECK(!entry.contains("output_schema"));
    }

    auto shader = cat.search("shader validate", std::nullopt, std::nullopt, 5);
    REQUIRE(!shader["tools"].empty());
    CHECK(shader["tools"][0]["name"] == "xo_shader_validate");

    auto tiles = cat.search("paint", std::string("xo.tilemap"), std::nullopt, 10);
    REQUIRE(!tiles["tools"].empty());
    for (const auto &t : tiles["tools"])
        CHECK(t["namespace"] == "xo.tilemap");

    auto read_only_nodes = cat.search("", std::string("xo.node"), std::string("read"), 50);
    REQUIRE(!read_only_nodes["tools"].empty());
    for (const auto &t : read_only_nodes["tools"]) {
        CHECK(t["namespace"] == "xo.node");
        CHECK(t["effect"] == "read");
    }
}

TEST_CASE("codemode catalog: describe_tools and describe_namespace") {
    const Catalog &cat = Catalog::shared();

    auto desc = cat.describe_tools({"xo_node_property_set", "xo_node_proprty_set"});
    REQUIRE(desc["tools"].size() == 2);
    CHECK(desc["tools"][0]["name"] == "xo_node_property_set");
    CHECK(desc["tools"][0]["input_schema"]["type"] == "object");
    CHECK(desc["tools"][0]["variant_fields"].size() == 1);

    // Unknown tool gets nearest-name suggestion.
    CHECK(desc["tools"][1].contains("error"));
    REQUIRE(desc["tools"][1].contains("suggestions"));
    CHECK(desc["tools"][1]["suggestions"][0] == "xo_node_property_set");

    auto ns = cat.describe_namespace("xo.scene");
    CHECK(ns["namespace"] == "xo.scene");
    CHECK(!ns["instructions"].get<std::string>().empty());
    CHECK(!ns["tools"].empty());

    auto all_ns = cat.list_namespaces();
    CHECK(all_ns["namespaces"].size() == cat.namespaces().size());

    // List-returning methods emit an array output_schema (not an empty object).
    auto exp = cat.describe_tools({"xo_export_preset_list"});
    REQUIRE(exp["tools"].size() == 1);
    CHECK(exp["tools"][0]["output_schema"]["type"] == "array");
    CHECK(exp["tools"][0]["output_schema"]["items"]["type"] == "object");
    CHECK(exp["tools"][0]["output_schema"]["items"]["properties"].contains("identity"));
    CHECK(exp["tools"][0]["output_schema"]["items"]["properties"].contains("index"));
}
