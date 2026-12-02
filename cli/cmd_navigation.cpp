// navigation verbs (port of CommandsXo/xoCmdNavigation.swift).
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

std::vector<double> parse_navigation_point(const std::string &text, const std::string &label) {
    std::vector<double> values;
    std::stringstream ss(text);
    std::string part;
    while (std::getline(ss, part, ',')) {
        const std::size_t first = part.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            throw XoError(label + " takes x,y for 2D or x,y,z for 3D, such as 0,0,5", exit_code::Usage);
        const std::size_t last = part.find_last_not_of(" \t\r\n");
        const std::string trimmed = part.substr(first, last - first + 1);
        char *end = nullptr;
        const double v = std::strtod(trimmed.c_str(), &end);
        if (end == trimmed.c_str() || *end != '\0')
            throw XoError(label + " takes x,y for 2D or x,y,z for 3D, such as 0,0,5", exit_code::Usage);
        values.push_back(v);
    }
    if (values.size() != 2 && values.size() != 3)
        throw XoError(label + " takes x,y for 2D or x,y,z for 3D, such as 0,0,5", exit_code::Usage);
    return values;
}

std::string join_lines(const json &values) {
    std::string out;
    if (!values.is_array())
        return out;
    for (const auto &v : values)
        out += (out.empty() ? "" : "\n") + field_text(v);
    return out;
}

void print_bake(const json &result) {
    Fields fields = fields_of(result, {"region_path", "region_type", "mesh_type", "vertex_count", "polygon_count"});
    fields.emplace_back("warnings", join_lines(result.value("warnings", json::array())));
    print_object(result, fields);
}

void print_path(const json &result) {
    Fields fields = fields_of(result, {"dimension", "map", "point_count", "length"});
    std::string pts;
    if (result.contains("points") && result["points"].is_array()) {
        for (const auto &pt : result["points"]) {
            if (!pt.is_array())
                continue;
            std::string row;
            for (const auto &coord : pt)
                row += (row.empty() ? "" : ", ") + field_text(coord);
            pts += (pts.empty() ? "" : "\n") + row;
        }
    }
    fields.emplace_back("points", pts);
    fields.emplace_back("warnings", join_lines(result.value("warnings", json::array())));
    print_object(result, fields);
}

} // namespace

void add_navigation_commands(CLI::App &app) {
    auto *nav = app.add_subcommand("navigation", "Bake navigation regions and query navigation paths in the editor.");
    nav->require_subcommand(1);

    // navigation bake
    {
        auto *cmd = nav->add_subcommand("bake", "Bake a NavigationRegion3D or NavigationRegion2D, as one undo action.");
        auto region = std::make_shared<std::string>();
        cmd->add_option("region", *region, "NavigationRegion3D or NavigationRegion2D path in the edited scene.")
            ->required();
        cmd->callback([region] {
            proto::NavigationBakeRequest req;
            req.region_path = *region;
            print_bake(call<proto::method::navigationBake>(req));
        });
    }

    // navigation path
    {
        auto *cmd = nav->add_subcommand("path", "Query a navigation path between two global points.");
        auto from = std::make_shared<std::string>();
        auto to = std::make_shared<std::string>();
        auto region = std::make_shared<std::string>();
        auto optimize = std::make_shared<bool>(true);
        auto layers = std::make_shared<std::int64_t>(0);
        cmd->add_option("--from", *from, "Start point, x,y or x,y,z.")->required();
        cmd->add_option("--to", *to, "End point, x,y or x,y,z.")->required();
        auto *region_opt = cmd->add_option("--region", *region, "Region whose navigation map to use.");
        cmd->add_flag("--optimize,!--no-optimize", *optimize, "Return a simplified path.");
        auto *layers_opt = cmd->add_option("--layers", *layers, "Navigation layer bit mask (default 1).");
        cmd->callback([from, to, region, region_opt, optimize, layers, layers_opt] {
            proto::NavigationPathRequest req;
            req.from = parse_navigation_point(*from, "--from");
            req.to = parse_navigation_point(*to, "--to");
            if (req.from.size() != req.to.size())
                throw XoError("--from and --to must both be 2D (x,y) or both be 3D (x,y,z)", exit_code::Usage);
            if (region_opt->count() > 0)
                req.region_path = *region;
            req.optimize = *optimize;
            if (layers_opt->count() > 0)
                req.navigation_layers = *layers;
            print_path(call<proto::method::navigationPath>(req));
        });
    }
}

} // namespace xo::cli
