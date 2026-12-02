// Generated protocol types: encoding, decoding and parameter checks.
#include <doctest.h>

#include <cstring>

#include "xo_protocol.hpp"

using namespace xo;

TEST_CASE("generated structs encode with the Swift keys and leave out unset optionals") {
    proto::SceneNode child;
    child.name = "Player";
    child.type = "CharacterBody2D";
    child.path = "Main/Player";
    child.groups = {"players"};

    proto::SceneTreeResult tree;
    tree.file_path = "res://main.tscn";
    tree.total_node_count = 2;
    tree.returned_node_count = 2;
    tree.root_node = proto::SceneNode{};
    tree.root_node->name = "Main";
    tree.root_node->type = "Node2D";
    tree.root_node->path = "Main";
    tree.root_node->child_count = 1;
    tree.root_node->children = std::vector<proto::SceneNode>{child};

    json j = tree;
    CHECK(j["file_path"] == "res://main.tscn");
    CHECK(j["root_node"]["children"][0]["name"] == "Player");
    CHECK_FALSE(j.contains("limit"));
    CHECK_FALSE(j["root_node"]["children"][0].contains("children"));
    CHECK_FALSE(j["root_node"]["children"][0].contains("script_path"));

    auto back = j.get<proto::SceneTreeResult>();
    REQUIRE(back.root_node);
    REQUIRE(back.root_node->children);
    CHECK(back.root_node->children->at(0).groups == std::vector<std::string>{"players"});
    CHECK(json(back) == j);
}

TEST_CASE("C++ member names differ from the wire keys where the keys are keywords") {
    proto::SignalConnectionRequest r;
    r.signal_name = "pressed";
    r.source_path = "Button";
    r.target_path = ".";
    r.method_name = "_on_pressed";
    json j = r;
    CHECK(j["signal"] == "pressed");
    CHECK(j["method"] == "_on_pressed");
}

TEST_CASE("decode reports missing, badly typed and out-of-range params") {
    auto code_of = [](const json &params, auto tag) {
        using T = decltype(tag);
        try {
            proto::decode<T>(params);
        } catch (const RpcError &e) {
            return std::make_pair(e.code(), std::string(e.what()));
        }
        return std::make_pair(0, std::string());
    };

    auto missing = code_of(json::object(), proto::EvalRequest{});
    CHECK(missing.first == err::InvalidParams);
    CHECK(missing.second.find("'code'") != std::string::npos);

    auto bad_type = code_of(json{{"code", 42}}, proto::EvalRequest{});
    CHECK(bad_type.first == err::InvalidParams);
    CHECK(bad_type.second.find("'code'") != std::string::npos);

    auto bad_enum = code_of(json{{"code", "1"}, {"mode", "shell"}}, proto::EvalRequest{});
    CHECK(bad_enum.first == err::InvalidParams);
    CHECK(bad_enum.second.find("expression, script") != std::string::npos);

    CHECK(code_of(json::array(), proto::EvalRequest{}).first == err::InvalidParams);

    // Optional and defaulted fields can be left out.
    auto ok = proto::decode<proto::EvalRequest>(json{{"code", "1+1"}});
    CHECK(ok.code == "1+1");
    CHECK(ok.mode.empty());
    CHECK_FALSE(ok.timeout_ms);
    auto tree = proto::decode<proto::SceneTreeRequest>(nullptr);
    CHECK(tree.offset == 0);
    CHECK_FALSE(tree.depth);
}

TEST_CASE("method traits carry the method name and the param and result types") {
    static_assert(std::is_same_v<proto::method::sceneTree::Params, proto::SceneTreeRequest>);
    static_assert(std::is_same_v<proto::method::sceneTree::Result, proto::SceneTreeResult>);
    static_assert(std::is_same_v<proto::method::sceneSave::Params, proto::Empty>);
    CHECK(std::strcmp(proto::method::nodeSetProperty::name, "nodeSetProperty") == 0);
    CHECK(json(proto::Empty{}).is_null());

    bool found = false;
    for (std::size_t i = 0; i < proto::kMethodCount; ++i)
        found = found || std::strcmp(proto::kMethods[i].name, "hello") == 0;
    CHECK(found);
}
