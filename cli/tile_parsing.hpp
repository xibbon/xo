// Parsers for tile coordinates, rectangles and coordinate lists (port of
// CommandsXo/xoTileParsing.swift). The tileset and tilemap verbs use them.
//
// The functions are inline, so the unit tests can use them without the CLI
// sources. A value that does not parse gives XoError with the usage exit code.
#pragma once

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "context.hpp"

namespace xo::cli::tile {

namespace detail {

inline std::string trimmed(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

/// Splits on "," and keeps empty parts, the same as the Swift split with
/// omittingEmptySubsequences: false.
inline std::vector<std::string> split_commas(const std::string &value) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = value.find(',', start);
        parts.push_back(trimmed(value.substr(start, comma == std::string::npos ? std::string::npos : comma - start)));
        if (comma == std::string::npos)
            return parts;
        start = comma + 1;
    }
}

/// A whole-string integer, such as "3", "-2" or "+4" (Swift Int(String)).
inline bool parse_int(const std::string &s, std::int64_t &out) {
    if (s.empty() || std::isspace(static_cast<unsigned char>(s[0])))
        return false;
    char *end = nullptr;
    errno = 0;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || end != s.c_str() + s.size())
        return false;
    out = v;
    return true;
}

} // namespace detail

/// "X,Y" to a coordinate. Fails with "<label> must use X,Y integer form".
inline proto::TileVector2i parse_vector2i(const std::string &value, const std::string &label = "coordinate") {
    const auto parts = detail::split_commas(value);
    proto::TileVector2i v;
    if (parts.size() != 2 || !detail::parse_int(parts[0], v.x) || !detail::parse_int(parts[1], v.y))
        throw XoError(label + " must use X,Y integer form", exit_code::Usage);
    return v;
}

/// "X,Y,W,H" to a rectangle. Fails with "<label> must use X,Y,W,H integer form".
inline proto::TileRect2i parse_rect2i(const std::string &value, const std::string &label = "rectangle") {
    const auto parts = detail::split_commas(value);
    proto::TileRect2i r;
    if (parts.size() != 4 || !detail::parse_int(parts[0], r.x) || !detail::parse_int(parts[1], r.y) ||
        !detail::parse_int(parts[2], r.width) || !detail::parse_int(parts[3], r.height))
        throw XoError(label + " must use X,Y,W,H integer form", exit_code::Usage);
    return r;
}

namespace detail {

/// A coordinate in JSON: [x, y] or {"x": x, "y": y}.
inline proto::TileVector2i json_vector(const json &v) {
    if (v.is_array()) {
        if (v.size() != 2 || !v[0].is_number_integer() || !v[1].is_number_integer())
            throw std::runtime_error("coordinate array must contain exactly two integers");
        return {v[0].get<std::int64_t>(), v[1].get<std::int64_t>()};
    }
    if (v.is_object()) {
        if (!v.contains("x") || !v.contains("y") || !v["x"].is_number_integer() || !v["y"].is_number_integer())
            throw std::runtime_error("coordinate object must have integer keys x and y");
        return {v["x"].get<std::int64_t>(), v["y"].get<std::int64_t>()};
    }
    throw std::runtime_error("a coordinate must be an array [x, y] or an object {\"x\": x, \"y\": y}");
}

inline json parse_json_array(const std::string &value, const std::string &label) {
    json parsed;
    try {
        parsed = json::parse(value);
    } catch (const std::exception &e) {
        throw XoError("invalid " + label + ": " + e.what(), exit_code::Usage);
    }
    if (!parsed.is_array())
        throw XoError("invalid " + label + ": the value must be a JSON array", exit_code::Usage);
    return parsed;
}

} // namespace detail

/// A JSON array of coordinates: '[[3,4],[4,4]]' or '[{"x":3,"y":4}]'.
inline std::vector<proto::TileVector2i> parse_coordinate_array_json(const std::string &value) {
    const std::string label = "coordinate JSON";
    const json parsed = detail::parse_json_array(value, label);
    std::vector<proto::TileVector2i> out;
    try {
        for (const auto &item : parsed)
            out.push_back(detail::json_vector(item));
    } catch (const std::runtime_error &e) {
        throw XoError("invalid " + label + ": " + e.what(), exit_code::Usage);
    }
    return out;
}

/// One cell change: the map cell, the source id, the atlas coordinate and
/// the alternative (0 when the JSON does not give it).
struct CellUpdate {
    proto::TileVector2i cell;
    std::int64_t source = 0;
    proto::TileVector2i coords;
    std::int64_t alternative = 0;
};

/// A JSON array of cell changes: '[{"cell":[0,0],"source":1,"coords":[2,3],"alternative":0}]'.
inline std::vector<CellUpdate> parse_cell_update_array_json(const std::string &value) {
    const std::string label = "cell update JSON";
    const json parsed = detail::parse_json_array(value, label);
    std::vector<CellUpdate> out;
    try {
        for (const auto &item : parsed) {
            if (!item.is_object() || !item.contains("cell") || !item.contains("source") || !item.contains("coords"))
                throw std::runtime_error("each cell update needs cell, source and coords");
            if (!item["source"].is_number_integer())
                throw std::runtime_error("source must be an integer");
            CellUpdate u;
            u.cell = detail::json_vector(item["cell"]);
            u.source = item["source"].get<std::int64_t>();
            u.coords = detail::json_vector(item["coords"]);
            if (item.contains("alternative") && !item["alternative"].is_null()) {
                if (!item["alternative"].is_number_integer())
                    throw std::runtime_error("alternative must be an integer");
                u.alternative = item["alternative"].get<std::int64_t>();
            }
            out.push_back(u);
        }
    } catch (const std::runtime_error &e) {
        throw XoError("invalid " + label + ": " + e.what(), exit_code::Usage);
    }
    return out;
}

/// "x,y" for table output (an empty string for a missing value).
inline std::string vector_text(const json &v) {
    if (!v.is_object() || !v.contains("x") || !v.contains("y"))
        return "";
    return v["x"].dump() + "," + v["y"].dump();
}

/// Decodes base64 text (the PNG data of `tileset source export-image`).
inline std::string base64_decode(const std::string &in) {
    static const std::string chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    unsigned value = 0;
    int bits = -8;
    for (char c : in) {
        if (c == '=')
            break;
        const auto pos = chars.find(c);
        if (pos == std::string::npos)
            continue;
        value = (value << 6) | static_cast<unsigned>(pos);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<char>((value >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

} // namespace xo::cli::tile
