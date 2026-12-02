// Base64 for the `bytes` fields (inline `file send/get`, screenshots).
#include <doctest.h>

#include <string>

#include "base64.hpp"

using namespace xo;

TEST_CASE("base64 matches RFC 4648 test vectors") {
    const char *vectors[][2] = {{"", ""},         {"f", "Zg=="},         {"fo", "Zm8="},        {"foo", "Zm9v"},
                                {"foob", "Zm9vYg=="}, {"fooba", "Zm9vYmE="}, {"foobar", "Zm9vYmFy"}};
    for (const auto &v : vectors) {
        CHECK(base64_encode(v[0]) == v[1]);
        CHECK(base64_decode(v[1]) == v[0]);
    }
}

TEST_CASE("base64 round-trips every byte value and skips line breaks") {
    std::string bytes;
    for (int i = 0; i < 256; ++i)
        bytes.push_back(static_cast<char>(i));
    const std::string encoded = base64_encode(bytes);
    CHECK(base64_decode(encoded) == bytes);
    CHECK(base64_decode(encoded.substr(0, 40) + "\r\n" + encoded.substr(40)) == bytes);
}
