#include "paths.hpp"

#include <array>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// Protocol fields are named near and far.
#undef near
#undef far
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace xo {

fs::path u8path(const std::string &s) {
#if defined(__cpp_char8_t)
    return fs::path(std::u8string(s.begin(), s.end()));
#else
    return fs::u8path(s);
#endif
}

std::string path_string(const fs::path &p) {
#if defined(__cpp_char8_t)
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
#else
    return p.u8string();
#endif
}

std::string normalize_path(const std::string &path) {
    std::error_code ec;
    fs::path p = u8path(path);
    fs::path abs = fs::absolute(p, ec);
    if (ec)
        abs = p;
    fs::path canonical = fs::weakly_canonical(abs, ec);
    fs::path result = ec ? abs.lexically_normal() : canonical;
    std::string s = path_string(result);
    // Drop a trailing separator so "a/b/" and "a/b" compare equal.
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\') && !(s.size() == 3 && s[1] == ':'))
        s.pop_back();
    return s;
}

std::optional<std::string> find_project_root(const fs::path &start) {
    std::error_code ec;
    fs::path dir = fs::absolute(start, ec);
    if (ec)
        return std::nullopt;
    if (fs::is_regular_file(dir, ec))
        dir = dir.parent_path();
    while (true) {
        if (fs::exists(dir / "project.godot", ec))
            return normalize_path(path_string(dir));
        fs::path parent = dir.parent_path();
        if (parent.empty() || parent == dir)
            return std::nullopt;
        dir = parent;
    }
}

std::optional<std::string> get_env(const char *name) {
#ifdef _WIN32
    char *value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr)
        return std::nullopt;
    std::string s(value);
    free(value);
#else
    const char *value = std::getenv(name);
    if (!value)
        return std::nullopt;
    std::string s(value);
#endif
    if (s.empty())
        return std::nullopt;
    return s;
}

fs::path config_dir() {
    if (auto dir = get_env("XO_CONFIG_DIR"))
        return u8path(*dir);
#ifdef _WIN32
    if (auto appdata = get_env("APPDATA"))
        return u8path(*appdata) / "xo";
    return fs::temp_directory_path() / "xo";
#elif defined(__APPLE__)
    if (auto home = get_env("HOME"))
        return u8path(*home) / "Library" / "Application Support" / "xo";
    return fs::temp_directory_path() / "xo";
#else
    if (auto xdg = get_env("XDG_CONFIG_HOME"))
        return u8path(*xdg) / "xo";
    if (auto home = get_env("HOME"))
        return u8path(*home) / ".config" / "xo";
    return fs::temp_directory_path() / "xo";
#endif
}

bool is_executable(const fs::path &p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec))
        return false;
#ifdef _WIN32
    return true;
#else
    return ::access(p.c_str(), X_OK) == 0;
#endif
}

std::vector<fs::path> path_dirs() {
    std::vector<fs::path> out;
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    std::stringstream ss(get_env("PATH").value_or(""));
    std::string item;
    while (std::getline(ss, item, sep)) {
        if (!item.empty())
            out.push_back(u8path(item));
    }
    return out;
}

std::optional<fs::path> find_on_path(const std::string &name) {
#ifdef _WIN32
    const std::string file = name + ".exe";
#else
    const std::string &file = name;
#endif
    for (const auto &dir : path_dirs()) {
        const fs::path candidate = dir / u8path(file);
        if (!is_executable(candidate))
            continue;
        std::error_code ec;
        const fs::path abs = fs::absolute(candidate, ec);
        return ec ? candidate : abs.lexically_normal();
    }
    return std::nullopt;
}

namespace {

#ifdef _WIN32
// Scoop puts xo.exe (a launcher) and xo.shim in its shims folder. The .shim
// file has a line `path = "<target>"`.
std::optional<fs::path> shim_target(const fs::path &exe) {
    fs::path shim = exe;
    shim.replace_extension(".shim");
    std::ifstream in(shim, std::ios::binary);
    std::string line;
    while (in && std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos || line.substr(0, eq).find("path") == std::string::npos)
            continue;
        std::string value = line.substr(eq + 1);
        const char *trim = " \t\r\"";
        value.erase(0, value.find_first_not_of(trim));
        value.erase(value.find_last_not_of(trim) + 1);
        if (!value.empty())
            return u8path(value);
    }
    return std::nullopt;
}
#endif

bool same_file(const fs::path &a, const fs::path &b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}

} // namespace

bool same_executable(const fs::path &a, const fs::path &b) {
    if (a.empty() || b.empty())
        return false;
    if (a == b || same_file(a, b))
        return true;
#ifdef _WIN32
    if (auto target = shim_target(a); target && same_file(*target, b))
        return true;
    if (auto target = shim_target(b); target && same_file(*target, a))
        return true;
#endif
    return false;
}

fs::path resolve_real_path(const fs::path &p) {
    if (p.empty())
        return p;
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const DWORD needed = GetFinalPathNameByHandleW(h, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (needed > 0) {
            std::wstring buf(needed, L'\0');
            const DWORD written =
                GetFinalPathNameByHandleW(h, buf.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            CloseHandle(h);
            if (written > 0 && written < needed) {
                buf.resize(written);
                if (buf.rfind(L"\\\\?\\UNC\\", 0) == 0) {
                    buf = L"\\\\" + buf.substr(8);
                } else if (buf.rfind(L"\\\\?\\", 0) == 0 && buf.size() >= 6 && buf[5] == L':') {
                    buf.erase(0, 4);
                }
                return fs::path(buf);
            }
        } else {
            CloseHandle(h);
        }
    }
#endif
    std::error_code ec;
    const fs::path canonical = fs::canonical(p, ec);
    return ec ? p : canonical;
}

const char *host_cli_platform() {
#if defined(__APPLE__)
    return "macos-universal";
#elif defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
    return "windows-arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    return "windows-x86_64";
#else
    return "";
#endif
#elif defined(__linux__)
#if defined(__aarch64__) || defined(__arm64__)
    return "linux-arm64";
#elif defined(__x86_64__)
    return "linux-x86_64";
#else
    return "";
#endif
#else
    return "";
#endif
}

fs::path bundled_cli_relative_path(const std::string &platform) {
    if (platform.empty())
        return {};
    if (platform.rfind("windows-", 0) == 0)
        return fs::path("cli") / platform / "xo.exe";
    if (platform.rfind("linux-", 0) == 0 || platform.rfind("macos-", 0) == 0)
        return fs::path("cli") / platform / "xo";
    return {};
}

fs::path bundled_cli_relative_path() { return bundled_cli_relative_path(host_cli_platform()); }

fs::path bundled_runtime_payload_relative_path(const std::string &platform) {
    if (platform.rfind("linux-", 0) == 0)
        return fs::path("bin") / ("libruntime." + platform + ".so");
    if (platform.rfind("windows-", 0) == 0)
        return fs::path("bin") / ("libruntime." + platform + ".dll");
    return {};
}

fs::path bundled_runtime_payload_relative_path() {
    return bundled_runtime_payload_relative_path(host_cli_platform());
}

bool matches_inverted_file(const fs::path &payload, const fs::path &decoded) {
    std::error_code ec;
    if (!fs::is_regular_file(payload, ec) || ec)
        return false;
    if (!fs::is_regular_file(decoded, ec) || ec)
        return false;
    const auto payload_size = fs::file_size(payload, ec);
    if (ec)
        return false;
    const auto decoded_size = fs::file_size(decoded, ec);
    if (ec || payload_size != decoded_size)
        return false;

    std::ifstream in_payload(payload, std::ios::binary);
    std::ifstream in_decoded(decoded, std::ios::binary);
    if (!in_payload || !in_decoded)
        return false;

    std::array<char, 65536> buf_p{};
    std::array<char, 65536> buf_d{};
    while (true) {
        in_payload.read(buf_p.data(), static_cast<std::streamsize>(buf_p.size()));
        in_decoded.read(buf_d.data(), static_cast<std::streamsize>(buf_d.size()));
        const std::streamsize np = in_payload.gcount();
        const std::streamsize nd = in_decoded.gcount();
        if (np != nd)
            return false;
        if (np == 0)
            break;
        for (std::streamsize i = 0; i < np; ++i) {
            const auto expected = static_cast<unsigned char>(~static_cast<unsigned char>(buf_p[static_cast<size_t>(i)]));
            const auto actual = static_cast<unsigned char>(buf_d[static_cast<size_t>(i)]);
            if (expected != actual)
                return false;
        }
    }
    return !in_payload.bad() && !in_decoded.bad();
}

bool unpack_inverted_file(const fs::path &payload, const fs::path &dest, std::string *error) {
    std::error_code ec;
    if (!fs::is_regular_file(payload, ec) || ec) {
        if (error)
            *error = "payload not found: " + path_string(payload);
        return false;
    }
    if (matches_inverted_file(payload, dest)) {
        ensure_executable(dest);
        return true;
    }

    const fs::path parent = dest.parent_path();
    if (!parent.empty()) {
        fs::create_directories(parent, ec);
        if (ec) {
            if (error)
                *error = "cannot create directory " + path_string(parent) + ": " + ec.message();
            return false;
        }
    }

    static std::atomic<unsigned> temp_seq{0};
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    fs::path temp = dest;
    temp += ".xo-tmp." + std::to_string(pid) + "." + std::to_string(temp_seq.fetch_add(1));

    {
        std::ifstream in(payload, std::ios::binary);
        if (!in) {
            if (error)
                *error = "cannot read " + path_string(payload);
            return false;
        }
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error)
                *error = "cannot create " + path_string(temp);
            return false;
        }
        std::array<char, 65536> buf{};
        while (in) {
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const std::streamsize n = in.gcount();
            if (n <= 0)
                break;
            for (std::streamsize i = 0; i < n; ++i)
                buf[static_cast<size_t>(i)] =
                    static_cast<char>(~static_cast<unsigned char>(buf[static_cast<size_t>(i)]));
            out.write(buf.data(), n);
            if (!out)
                break;
        }
        out.flush();
        if (in.bad() || !out.good()) {
            out.close();
            std::error_code ignored;
            fs::remove(temp, ignored);
            if (error)
                *error = "failed writing " + path_string(dest);
            return false;
        }
    }

    ensure_executable(temp);
    fs::rename(temp, dest, ec);
#ifdef _WIN32
    if (ec) {
        if (MoveFileExW(temp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING))
            ec.clear();
    }
#endif
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        // Another editor process opening the same project may have unpacked the
        // identical binary concurrently.
        if (matches_inverted_file(payload, dest)) {
            ensure_executable(dest);
            return true;
        }
        if (error)
            *error = "cannot install " + path_string(dest) + ": " + ec.message();
        return false;
    }

    ensure_executable(dest);
    return true;
}

std::optional<fs::path> unpack_bundled_cli_for_platform(const fs::path &addon_dir, const std::string &platform,
                                                        std::string *error) {
    const fs::path rel_cli = bundled_cli_relative_path(platform);
    if (rel_cli.empty())
        return std::nullopt;
    const fs::path dest = addon_dir / rel_cli;
    const fs::path rel_payload = bundled_runtime_payload_relative_path(platform);
    std::error_code ec;
    if (!rel_payload.empty()) {
        const fs::path payload = addon_dir / rel_payload;
        if (fs::is_regular_file(payload, ec) && !ec) {
            const fs::path cli_dir = addon_dir / "cli";
            fs::create_directories(cli_dir, ec);
            const fs::path gdignore = cli_dir / ".gdignore";
            if (!fs::exists(gdignore, ec)) {
                std::ofstream touch(gdignore, std::ios::binary);
            }
            if (unpack_inverted_file(payload, dest, error))
                return dest;
            if (fs::is_regular_file(dest, ec) && !ec) {
                ensure_executable(dest);
                return dest;
            }
            return std::nullopt;
        }
    }
    if (fs::is_regular_file(dest, ec) && !ec) {
        ensure_executable(dest);
        return dest;
    }
    return std::nullopt;
}

std::optional<fs::path> ensure_bundled_cli_unpacked(const fs::path &addon_dir, std::string *error) {
    return unpack_bundled_cli_for_platform(addon_dir, host_cli_platform(), error);
}

std::optional<fs::path> find_bundled_cli(const fs::path &addon_dir) {
    const fs::path rel = bundled_cli_relative_path();
    if (rel.empty())
        return std::nullopt;
    const fs::path candidate = addon_dir / rel;
    std::error_code ec;
    if (fs::is_regular_file(candidate, ec))
        return candidate;
    return std::nullopt;
}

bool has_bundled_cli(const fs::path &project_root) {
    return find_bundled_cli(project_root / "addons" / "xo").has_value();
}

bool is_bundled_cli_path(const fs::path &p) {
    if (p.empty())
        return false;
    const std::string name = path_string(p.filename());
    if (name != "xo" && name != "xo.exe")
        return false;
    const fs::path platform_dir = p.parent_path();
    const fs::path cli_dir = platform_dir.parent_path();
    if (cli_dir.filename() != "cli")
        return false;
    std::error_code ec;
    return fs::is_regular_file(cli_dir.parent_path() / "xo.gdextension", ec);
}

bool ensure_executable(const fs::path &p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec))
        return false;
#ifndef _WIN32
    if (::access(p.c_str(), X_OK) != 0) {
        const fs::file_status st = fs::status(p, ec);
        if (ec)
            return false;
        fs::perms add = fs::perms::owner_exec;
        if ((st.permissions() & fs::perms::group_read) != fs::perms::none)
            add |= fs::perms::group_exec;
        if ((st.permissions() & fs::perms::others_read) != fs::perms::none)
            add |= fs::perms::others_exec;
        fs::permissions(p, add, fs::perm_options::add, ec);
    }
#endif
    return is_executable(p);
}

} // namespace xo
