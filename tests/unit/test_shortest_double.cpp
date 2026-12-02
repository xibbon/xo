// shortest_double must write what std::to_chars writes for a double.
#include <doctest.h>

#include <limits>

#include "protocol.hpp"

using xo::shortest_double;

TEST_CASE("shortest_double matches std::to_chars") {
    CHECK(shortest_double(0.5) == "0.5");
    CHECK(shortest_double(1.0) == "1");
    CHECK(shortest_double(-2.0) == "-2");
    CHECK(shortest_double(0.0) == "0");
    CHECK(shortest_double(0.1) == "0.1");
    CHECK(shortest_double(1.0 / 3.0) == "0.3333333333333333");
    CHECK(shortest_double(123456.75) == "123456.75");
    CHECK(shortest_double(1e21) == "1e+21");
    CHECK(shortest_double(std::numeric_limits<double>::quiet_NaN()) == "nan");
    CHECK(shortest_double(std::numeric_limits<double>::infinity()) == "inf");
    CHECK(shortest_double(-std::numeric_limits<double>::infinity()) == "-inf");
}
