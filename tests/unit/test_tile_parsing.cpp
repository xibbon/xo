// The tile coordinate parsers of the tileset and tilemap verbs (cli/tile_parsing.hpp).
#include <doctest.h>

#include "../../cli/tile_parsing.hpp"

using namespace xo::cli;
using xo::json;

namespace {

/// The message of the XoError that `f` throws, or "" when it does not throw.
template <class F> std::string usage_error(F f) {
    try {
        f();
    } catch (const XoError &e) {
        CHECK(e.code() == exit_code::Usage);
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("X,Y coordinates") {
    auto v = tile::parse_vector2i("3,4");
    CHECK(v.x == 3);
    CHECK(v.y == 4);
    v = tile::parse_vector2i(" -1 , +2 ");
    CHECK(v.x == -1);
    CHECK(v.y == 2);
    CHECK(usage_error([] { tile::parse_vector2i("3"); }) == "coordinate must use X,Y integer form");
    CHECK(usage_error([] { tile::parse_vector2i("3,4,5"); }) == "coordinate must use X,Y integer form");
    CHECK(usage_error([] { tile::parse_vector2i("3,"); }) == "coordinate must use X,Y integer form");
    CHECK(usage_error([] { tile::parse_vector2i("a,b", "--at"); }) == "--at must use X,Y integer form");
    CHECK(usage_error([] { tile::parse_vector2i("1.5,2"); }) == "coordinate must use X,Y integer form");
}

TEST_CASE("X,Y,W,H rectangles") {
    const auto r = tile::parse_rect2i("1, 2, 3, 4");
    CHECK(r.x == 1);
    CHECK(r.y == 2);
    CHECK(r.width == 3);
    CHECK(r.height == 4);
    CHECK(tile::parse_rect2i("0,0,-1,1").width == -1);
    CHECK(usage_error([] { tile::parse_rect2i("1,2,3"); }) == "rectangle must use X,Y,W,H integer form");
    CHECK(usage_error([] { tile::parse_rect2i("1,2,3,x", "--rect"); }) == "--rect must use X,Y,W,H integer form");
}

TEST_CASE("coordinate JSON arrays") {
    const auto list = tile::parse_coordinate_array_json(R"([[3,4],{"x":5,"y":-6}])");
    REQUIRE(list.size() == 2);
    CHECK(list[0].x == 3);
    CHECK(list[0].y == 4);
    CHECK(list[1].x == 5);
    CHECK(list[1].y == -6);
    CHECK(tile::parse_coordinate_array_json("[]").empty());
    CHECK(usage_error([] { tile::parse_coordinate_array_json("[[1]]"); }).rfind("invalid coordinate JSON: ", 0) == 0);
    CHECK(usage_error([] { tile::parse_coordinate_array_json("[[1,2,3]]"); }) ==
          "invalid coordinate JSON: coordinate array must contain exactly two integers");
    CHECK(usage_error([] { tile::parse_coordinate_array_json(R"([{"x":1}])"); }) ==
          "invalid coordinate JSON: coordinate object must have integer keys x and y");
    CHECK(usage_error([] { tile::parse_coordinate_array_json("{}"); }) ==
          "invalid coordinate JSON: the value must be a JSON array");
    CHECK(usage_error([] { tile::parse_coordinate_array_json("[[1,"); }).rfind("invalid coordinate JSON: ", 0) == 0);
    CHECK(usage_error([] { tile::parse_coordinate_array_json("[[1.5,2]]"); }) ==
          "invalid coordinate JSON: coordinate array must contain exactly two integers");
}

TEST_CASE("cell update JSON arrays") {
    const auto list = tile::parse_cell_update_array_json(
        R"([{"cell":[0,1],"source":2,"coords":{"x":3,"y":4}},{"cell":[5,6],"source":0,"coords":[0,0],"alternative":7}])");
    REQUIRE(list.size() == 2);
    CHECK(list[0].cell.y == 1);
    CHECK(list[0].source == 2);
    CHECK(list[0].coords.x == 3);
    CHECK(list[0].alternative == 0);
    CHECK(list[1].alternative == 7);
    CHECK(usage_error([] { tile::parse_cell_update_array_json(R"([{"cell":[0,1]}])"); }) ==
          "invalid cell update JSON: each cell update needs cell, source and coords");
}

TEST_CASE("table text of a coordinate and base64") {
    CHECK(tile::vector_text(json{{"x", 1}, {"y", -2}}) == "1,-2");
    CHECK(tile::vector_text(json(nullptr)) == "");
    CHECK(tile::base64_decode("iVBORw==") == std::string("\x89PNG"));
    CHECK(tile::base64_decode("aGk=") == "hi");
}
