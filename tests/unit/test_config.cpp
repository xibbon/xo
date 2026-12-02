// The stored configuration (libxo/config.cpp).
#include <doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>

#include "config.hpp"
#include "paths.hpp"

namespace fs = std::filesystem;
using namespace xo;

namespace {

void set_env(const char *name, const std::string &value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// A private config folder through XO_CONFIG_DIR.
struct ConfigDir {
    fs::path path;
    std::string saved = get_env("XO_CONFIG_DIR").value_or("");
    ConfigDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("xo-config-test-" + std::to_string(rd()));
        fs::create_directories(path);
        set_env("XO_CONFIG_DIR", path_string(path));
    }
    ~ConfigDir() {
        set_env("XO_CONFIG_DIR", saved);
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void put(const std::string &text) { std::ofstream(path / "config.json", std::ios::binary) << text; }
    std::string text() {
        std::ifstream in(path / "config.json", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
};

fs::path make_executable(const fs::path &p) {
    std::ofstream(p, std::ios::binary) << "#!/bin/sh\n";
    fs::permissions(p, fs::perms::owner_all);
    return p;
}

} // namespace

TEST_CASE("remember_cli_path adds the key and keeps the other settings") {
    ConfigDir dir;
    CHECK(config_file() == dir.path / "config.json");
    const fs::path exe = make_executable(dir.path / "xo");
    CHECK(!stored_cli_path());

    remember_cli_path(exe); // no file yet
    CHECK(stored_cli_path() == exe);

    dir.put("{\"godot\": \"/Applications/Godot.app\"}");
    remember_cli_path(exe);
    const json config = load_config();
    CHECK(config.value("godot", "") == "/Applications/Godot.app");
    CHECK(config.value("xo_cli", "") == path_string(exe));
    for (const auto &e : fs::directory_iterator(dir.path))
        CHECK(e.path().filename().string().find(".tmp-") == std::string::npos);
}

TEST_CASE("a config file that xo cannot read is never replaced") {
    ConfigDir dir;
    const std::string broken = "{\"godot\": \"/Applications/Godot.app\",}";
    dir.put(broken);
    CHECK(!read_config());
    CHECK(load_config().empty());
    remember_cli_path(make_executable(dir.path / "xo"));
    CHECK(dir.text() == broken);
    CHECK_THROWS(load_config_for_change());
}

TEST_CASE("an xo_cli value of the wrong type is ignored, then corrected") {
    ConfigDir dir;
    const fs::path exe = make_executable(dir.path / "xo");
    for (const char *text : {"{\"xo_cli\": null}", "{\"xo_cli\": 5}", "{\"xo_cli\": \"/no/such/xo\"}", "[1]", ""}) {
        dir.put(text);
        CHECK(!stored_cli_path());
    }
    dir.put("{\"xo_cli\": null}");
    remember_cli_path(exe);
    CHECK(stored_cli_path() == exe);
}

TEST_CASE("find_on_path returns the first executable, with its links") {
    ConfigDir dir;
    const std::string saved = get_env("PATH").value_or("");
    const fs::path a = dir.path / "a", b = dir.path / "b";
    fs::create_directories(a);
    fs::create_directories(b);
#ifdef _WIN32
    const char *name = "xo-path-test.exe";
    const char sep = ';';
#else
    const char *name = "xo-path-test";
    const char sep = ':';
    // A file that cannot run is not the command.
    std::ofstream(a / name) << "text";
#endif
    make_executable(b / name);
    set_env("PATH", path_string(a) + sep + path_string(b) + sep + saved);
    CHECK(find_on_path("xo-path-test") == b / name);
    CHECK(!find_on_path("xo-no-such-command"));
    set_env("PATH", saved);
}
