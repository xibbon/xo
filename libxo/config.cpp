#include "config.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include "paths.hpp"
#include "registry.hpp"

namespace fs = std::filesystem;

namespace xo {

fs::path config_file() { return config_dir() / "config.json"; }

std::optional<json> read_config() {
    const fs::path file = config_file();
    std::error_code ec;
    if (!fs::exists(file, ec))
        return json::object();
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (text.find_first_not_of(" \t\r\n") == std::string::npos)
        return json::object();
    json j = json::parse(text, nullptr, false);
    if (!j.is_object())
        return std::nullopt;
    return j;
}

json load_config() { return read_config().value_or(json::object()); }

json load_config_for_change() {
    auto config = read_config();
    if (!config)
        throw std::runtime_error(path_string(config_file()) +
                                 " is not valid JSON. Correct the file or delete it, then try again.");
    return *config;
}

void save_config(const json &config) {
    const fs::path file = config_file();
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    // Another xo process can read the file at the same time, so it must
    // never see half a file.
    fs::path temp = file;
    temp += ".tmp-" + std::to_string(registry::current_pid());
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << config.dump(2) << "\n";
        out.close();
        if (!out) {
            fs::remove(temp, ec);
            throw std::runtime_error("cannot write " + path_string(file));
        }
    }
    fs::rename(temp, file, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw std::runtime_error("cannot write " + path_string(file) + ": " + ec.message());
    }
}

std::optional<fs::path> stored_cli_path() {
    const json config = load_config();
    auto it = config.find("xo_cli");
    if (it == config.end() || !it->is_string())
        return std::nullopt;
    const fs::path p = u8path(it->get<std::string>());
    if (!is_executable(p))
        return std::nullopt;
    return p;
}

void remember_cli_path(const fs::path &xo) {
    try {
        if (xo.empty())
            return;
        const std::string value = path_string(xo);
        auto config = read_config();
        if (!config)
            return;
        auto it = config->find("xo_cli");
        if (it != config->end() && it->is_string() && it->get<std::string>() == value)
            return;
        (*config)["xo_cli"] = value;
        save_config(*config);
    } catch (const std::exception &) {
    }
}

} // namespace xo
