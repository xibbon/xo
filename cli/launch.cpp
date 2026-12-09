#include "launch.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <cstdio>
#include <deque>
#include <fstream>
#include <sstream>
#include <system_error>

#include "context.hpp"
#include "paths.hpp"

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
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
extern char **environ;
#endif

namespace fs = std::filesystem;

namespace xo::cli {

namespace {

/// Compares strings with digit runs as numbers, so "4.9" < "4.10".
bool natural_less(const std::string &a, const std::string &b) {
    auto digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (digit(a[i]) && digit(b[j])) {
            std::size_t ie = i, je = j;
            while (ie < a.size() && digit(a[ie]))
                ++ie;
            while (je < b.size() && digit(b[je]))
                ++je;
            // Skip leading zeros, then a longer run is a larger number.
            std::size_t is = i, js = j;
            while (is + 1 < ie && a[is] == '0')
                ++is;
            while (js + 1 < je && b[js] == '0')
                ++js;
            if (ie - is != je - js)
                return ie - is < je - js;
            const int cmp = a.compare(is, ie - is, b, js, je - js);
            if (cmp != 0)
                return cmp < 0;
            i = ie;
            j = je;
        } else {
            if (a[i] != b[j])
                return a[i] < b[j];
            ++i;
            ++j;
        }
    }
    return a.size() - i < b.size() - j;
}

void add_matches(std::vector<GodotCandidate> &out, const fs::path &dir, const std::string &prefix,
                 const std::string &suffix_path, const std::string &source) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return;
    std::vector<fs::path> matches;
    for (const auto &entry : fs::directory_iterator(dir, ec)) {
        const std::string name = path_string(entry.path().filename());
        if (name.rfind(prefix, 0) != 0)
            continue;
        fs::path candidate = suffix_path.empty() ? entry.path() : entry.path() / u8path(suffix_path);
        if (is_executable(candidate))
            matches.push_back(candidate);
    }
    // Newest-looking names first (Godot_v4.10 before Godot_v4.9). Numbers
    // compare as numbers. require_godot checks the real versions.
    std::sort(matches.begin(), matches.end(),
              [](const fs::path &a, const fs::path &b) { return natural_less(path_string(b), path_string(a)); });
    for (const auto &m : matches)
        out.push_back({path_string(m), source});
}

std::string read_text(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// If `rel_in_cli` is `<platform>/xo[.exe]` and `addon_dir` ships an obfuscated
// `bin/libruntime.<platform>.{so,dll}` for that platform, returns its path.
std::optional<fs::path> matching_runtime_payload(const fs::path &addon_dir, const fs::path &rel_in_cli) {
    const fs::path parent = rel_in_cli.parent_path();
    if (parent.empty() || !parent.parent_path().empty())
        return std::nullopt;
    const std::string plat = path_string(parent);
    if (bundled_cli_relative_path(plat) != fs::path("cli") / rel_in_cli)
        return std::nullopt;
    const fs::path payload_rel = bundled_runtime_payload_relative_path(plat);
    if (payload_rel.empty())
        return std::nullopt;
    std::error_code ec;
    const fs::path payload = addon_dir / payload_rel;
    if (fs::is_regular_file(payload, ec) && !ec)
        return payload;
    return std::nullopt;
}

bool has_any_runtime_payload(const fs::path &addon_dir) {
    std::error_code ec;
    const fs::path bin = addon_dir / "bin";
    if (!fs::is_directory(bin, ec))
        return false;
    for (const auto &entry : fs::directory_iterator(bin, ec)) {
        if (!entry.is_regular_file(ec))
            continue;
        const std::string name = path_string(entry.path().filename());
        if (name.rfind("libruntime.", 0) == 0)
            return true;
    }
    return false;
}

bool same_tree(const fs::path &a, const fs::path &b) {
    std::error_code ec;
    for (const auto &entry : fs::recursive_directory_iterator(a, ec)) {
        if (!entry.is_regular_file())
            continue;
        const fs::path rel = fs::relative(entry.path(), a, ec);
        const fs::path other = b / rel;
        if (!fs::is_regular_file(other, ec))
            return false;
        if (fs::file_size(entry.path(), ec) != fs::file_size(other, ec))
            return false;
        if (read_text(entry.path()) != read_text(other))
            return false;
    }
    // If `a` ships an obfuscated host runtime payload, `b` must have it
    // unpacked and up to date at cli/<host>/xo[.exe].
    const fs::path host_payload_rel = bundled_runtime_payload_relative_path();
    if (!host_payload_rel.empty() && fs::is_regular_file(a / host_payload_rel, ec)) {
        const fs::path host_cli_rel = bundled_cli_relative_path();
        if (host_cli_rel.empty() || !matches_inverted_file(a / host_payload_rel, b / host_cli_rel))
            return false;
    }
    // Also check that b/cli has no stale platform binaries missing from a/cli
    // (or outdated compared to a's obfuscated bin/libruntime.* payloads).
    const fs::path b_cli = b / "cli";
    if (fs::is_directory(b_cli, ec)) {
        const fs::path a_cli = a / "cli";
        const bool a_has_payloads = has_any_runtime_payload(a);
        if (!fs::is_directory(a_cli, ec) && !a_has_payloads)
            return false;
        for (const auto &entry : fs::recursive_directory_iterator(b_cli, ec)) {
            if (!entry.is_regular_file(ec))
                continue;
            const fs::path rel = fs::relative(entry.path(), b_cli, ec);
            if (fs::is_regular_file(a_cli / rel, ec))
                continue;
            if (rel == ".gdignore" && a_has_payloads)
                continue;
            if (auto payload = matching_runtime_payload(a, rel)) {
                if (matches_inverted_file(*payload, entry.path()))
                    continue;
            }
            return false;
        }
    }
    return true;
}

} // namespace

std::vector<GodotCandidate> godot_candidates(const std::string &explicit_path) {
    std::vector<GodotCandidate> out;
    if (!explicit_path.empty())
        out.push_back({explicit_path, "flag"});
    if (auto env = get_env("XO_GODOT"))
        out.push_back({*env, "env:XO_GODOT"});
    if (auto env = get_env("GODOT"))
        out.push_back({*env, "env:GODOT"});
    const json config = load_config();
    if (config.contains("godot") && config["godot"].is_string())
        out.push_back({config["godot"].get<std::string>(), "config"});

#ifdef _WIN32
    const std::vector<std::string> names = {"godot.exe", "godot4.exe", "Godot.exe"};
#else
    const std::vector<std::string> names = {"godot", "godot4", "Godot"};
#endif
    for (const auto &dir : path_dirs()) {
        for (const auto &name : names) {
            fs::path p = dir / name;
            if (is_executable(p))
                out.push_back({path_string(p), "path"});
        }
        add_matches(out, dir, "Godot_v4", "", "path");
    }

#if defined(__APPLE__)
    add_matches(out, "/Applications", "Godot", "Contents/MacOS/Godot", "platform");
    if (auto home = get_env("HOME"))
        add_matches(out, u8path(*home) / "Applications", "Godot", "Contents/MacOS/Godot", "platform");
#elif defined(_WIN32)
    if (auto local = get_env("LOCALAPPDATA")) {
        add_matches(out, u8path(*local) / "Programs", "Godot", "Godot.exe", "platform");
        add_matches(out, u8path(*local) / "Microsoft" / "WinGet" / "Links", "godot", "", "platform");
    }
    if (auto home = get_env("USERPROFILE"))
        add_matches(out, u8path(*home) / "scoop" / "shims", "godot", "", "platform");
    add_matches(out, "C:/Program Files (x86)/Steam/steamapps/common", "Godot Engine", "godot.windows.opt.tools.64.exe",
                "platform");
#else
    for (const char *dir : {"/usr/local/bin", "/usr/bin", "/opt/godot"})
        add_matches(out, dir, "godot", "", "platform");
    if (auto home = get_env("HOME")) {
        add_matches(out, u8path(*home) / ".local" / "bin", "godot", "", "platform");
        add_matches(out, u8path(*home) / ".local" / "share" / "Steam" / "steamapps" / "common", "Godot Engine",
                    "godot.x11.opt.tools.64", "platform");
    }
    // Flatpak exports a wrapper script on the PATH-like export directories.
    for (const char *p : {"/var/lib/flatpak/exports/bin/org.godotengine.Godot"})
        if (is_executable(p))
            out.push_back({p, "platform"});
#endif

    // Remove duplicates, keeping the first.
    std::vector<GodotCandidate> unique;
    for (auto &c : out) {
        bool seen = false;
        for (const auto &u : unique)
            seen = seen || normalize_path(u.path) == normalize_path(c.path);
        if (!seen)
            unique.push_back(std::move(c));
    }
    return unique;
}

std::optional<std::string> godot_version(const std::string &executable) {
#ifdef _WIN32
    std::string command = "\"\"" + executable + "\" --headless --version 2>NUL\"";
    FILE *pipe = _popen(command.c_str(), "r");
#else
    std::string quoted = "'";
    for (char c : executable) {
        if (c == '\'')
            quoted += "'\\''";
        else
            quoted += c;
    }
    quoted += "'";
    FILE *pipe = popen((quoted + " --headless --version 2>/dev/null").c_str(), "r");
#endif
    if (!pipe)
        return std::nullopt;
    std::string output;
    std::array<char, 256> buffer{};
    while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe))
        output += buffer.data();
#ifdef _WIN32
    int rc = _pclose(pipe);
#else
    int rc = pclose(pipe);
#endif
    // The version is the last non-empty line; some builds print a banner first.
    std::string last;
    std::stringstream ss(output);
    std::string line;
    while (std::getline(ss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (!line.empty())
            last = line;
    }
    if (rc != 0 || last.empty() || !std::isdigit(static_cast<unsigned char>(last[0])))
        return std::nullopt;
    return last;
}

std::pair<int, int> parse_version(const std::string &version) {
    int major = 0, minor = 0;
    if (std::sscanf(version.c_str(), "%d.%d", &major, &minor) < 1)
        return {0, 0};
    return {major, minor};
}

GodotCandidate require_godot(const std::string &explicit_path) {
    std::string problems;
    // Discovered candidates: use the newest version, not the first one found.
    // A file name does not show the version (Godot.app can be older than
    // Godot-47.app). On equal versions, the earlier candidate wins.
    std::optional<GodotCandidate> best;
    std::pair<int, int> best_version{0, 0};
    std::string best_text;
    for (const auto &c : godot_candidates(explicit_path)) {
        auto version = godot_version(c.path);
        if (!version) {
            problems += "\n  " + c.path + " (" + c.source + "): does not run";
            if (c.source != "path" && c.source != "platform")
                break; // an explicit choice that fails must not fall through silently
            continue;
        }
        auto [major, minor] = parse_version(*version);
        if (major < 4 || (major == 4 && minor < 4)) {
            problems += "\n  " + c.path + ": version " + *version + " is older than 4.4";
            if (c.source != "path" && c.source != "platform")
                break;
            continue;
        }
        if (c.source != "path" && c.source != "platform") {
            verbose("xo: using Godot " + *version + " at " + c.path + " (" + c.source + ")");
            return c;
        }
        if (!best || std::make_pair(major, minor) > best_version) {
            best = c;
            best_version = {major, minor};
            best_text = *version;
        }
    }
    if (best) {
        verbose("xo: using Godot " + best_text + " at " + best->path + " (" + best->source + ")");
        return *best;
    }
    throw XoError("no usable Godot 4.4+ executable was found." + problems +
                      "\nPass --godot <path>, set XO_GODOT, or run `xo godot set <path>`.",
                  exit_code::GodotNotFound);
}

fs::path self_executable() {
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(n);
    return resolve_real_path(fs::path(buffer));
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    _NSGetExecutablePath(buffer.data(), &size);
    return resolve_real_path(fs::path(buffer.c_str()));
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path() : p;
#endif
}

namespace {

std::string invoked_as;

// The folders shipped with xo (env var and paths relative to the executable).
std::vector<fs::path> shipped_addon_candidates() {
    std::vector<fs::path> candidates;
    if (auto env = get_env("XO_ADDON_DIR"))
        candidates.push_back(u8path(*env));
    const fs::path exe_dir = self_executable().parent_path();
    // Bundled layout: addons/xo/cli/<platform>/xo -> addons/xo.
    if (exe_dir.parent_path().filename() == "cli")
        candidates.push_back(exe_dir.parent_path().parent_path());
    candidates.push_back(exe_dir / "addon" / "xo");
    candidates.push_back(exe_dir / "share" / "xo" / "addon" / "xo");
    candidates.push_back(exe_dir.parent_path() / "share" / "xo" / "addon" / "xo");
    candidates.push_back(exe_dir.parent_path() / "addon" / "xo");
    return candidates;
}

} // namespace

void set_invoked_as(const char *argv0) { invoked_as = argv0 ? argv0 : ""; }

fs::path cli_path() {
    const fs::path self = self_executable();
    if (auto on_path = find_on_path("xo"); on_path && same_executable(*on_path, self))
        return *on_path;
#ifndef _WIN32
    // A bare name came from PATH. With a separator, argv[0] is the path that
    // the caller used, with its links.
    if (invoked_as.find('/') != std::string::npos) {
        std::error_code ec;
        const fs::path abs = fs::absolute(u8path(invoked_as), ec);
        if (!ec && same_executable(abs, self))
            return abs.lexically_normal();
    }
#endif
    return self;
}

std::optional<fs::path> addon_source_dir(const std::optional<fs::path> &exclude_addon) {
    std::error_code ec;
    for (const auto &c : shipped_addon_candidates()) {
        if (fs::is_regular_file(c / "xo.gdextension", ec))
            return c;
    }
    // Fallback when a copy of xo is on PATH: use the current working
    // directory's project addon, but never the target project's own addon.
    if (auto cwd_proj = find_project_root(fs::current_path(ec))) {
        const fs::path c = u8path(*cwd_proj) / "addons" / "xo";
        const bool same_as_excluded =
            exclude_addon && normalize_path(path_string(c)) == normalize_path(path_string(*exclude_addon));
        if (!same_as_excluded && fs::is_regular_file(c / "xo.gdextension", ec))
            return c;
    }
    return std::nullopt;
}

std::optional<fs::path> skill_source_dir(const std::optional<std::string> &project) {
    // Not through addon_source_dir(): a build without the extension has the
    // skill but no xo.gdextension.
    std::vector<fs::path> candidates = shipped_addon_candidates();
    if (project)
        candidates.push_back(u8path(*project) / "addons" / "xo");
    std::error_code ec;
    if (auto cwd_proj = find_project_root(fs::current_path(ec)))
        candidates.push_back(u8path(*cwd_proj) / "addons" / "xo");
    for (const auto &c : candidates) {
        const fs::path dir = c / "skills" / skills::kSkillId;
        if (fs::is_regular_file(dir / skills::kEntryFile, ec))
            return dir;
    }
    return std::nullopt;
}

skills::Context skill_context(const std::optional<std::string> &project, bool need_source) {
    skills::Context ctx;
    if (auto source = skill_source_dir(project))
        ctx.source_dir = *source;
    else if (need_source)
        throw XoError("cannot find the godot-xo skill next to the xo executable; set XO_ADDON_DIR",
                      exit_code::MissingDependency);
    skills::set_xo(ctx, cli_path());
    ctx.version = XO_VERSION;
    ctx.home = skills::home_dir();
    skills::populate_env_overrides(ctx);
    if (project) {
        ctx.project_root = u8path(*project);
        ctx.bundled_cli = has_bundled_cli(*ctx.project_root);
    }
    return ctx;
}

AddonStatus addon_status(const std::string &project_path) {
    AddonStatus s;
    s.project_path = normalize_path(project_path);
    std::error_code ec;
    if (!fs::is_regular_file(u8path(s.project_path) / "project.godot", ec))
        throw XoError("'" + s.project_path + "' is not a Godot project (no project.godot)");
    const fs::path addon = u8path(s.project_path) / "addons" / "xo";
    s.addon_path = path_string(addon);
    s.installed = fs::is_regular_file(addon / "xo.gdextension", ec);
    if (auto source = addon_source_dir(addon)) {
        s.source_path = path_string(*source);
        s.up_to_date = s.installed && same_tree(*source, addon);
    }
    return s;
}

void remember_cli_path() {
    try {
        const fs::path path = cli_path();
        if (is_bundled_cli_path(path))
            xo::remember_shell_env();
        else
            xo::remember_cli_path(path);
    } catch (const std::exception &) {
    }
}

AddonStatus install_addon(const std::string &project_path) {
    AddonStatus s = addon_status(project_path);
    remember_cli_path();
    const fs::path target = u8path(s.addon_path);
    auto source = addon_source_dir(target);
    if (!source)
        throw XoError("cannot find the xo addon files next to the xo executable; set XO_ADDON_DIR",
                      exit_code::MissingDependency);
    if (normalize_path(path_string(*source)) == normalize_path(s.addon_path))
        return addon_status(project_path);
    std::error_code ec;
    fs::create_directories(target, ec);
    if (ec)
        throw XoError("cannot create " + s.addon_path + ": " + ec.message());
    // Do not write into an existing file: a running editor can have the
    // library loaded, and on macOS a change to a loaded signed library stops
    // that process. Copy to a temporary file, then rename it into place.
    for (auto it = fs::recursive_directory_iterator(*source, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        const fs::path rel = fs::relative(it->path(), *source, ec);
        if (ec)
            break;
        const fs::path dest = target / rel;
        if (it->is_directory(ec)) {
            fs::create_directories(dest, ec);
            continue;
        }
        if (!it->is_regular_file(ec))
            continue;
        const bool is_bundled_unix_xo =
            rel.filename() == "xo" && rel.parent_path().parent_path() == fs::path("cli");
        if (fs::is_regular_file(dest, ec) && fs::file_size(dest, ec) == fs::file_size(it->path(), ec) &&
            read_text(dest) == read_text(it->path())) {
            if (is_bundled_unix_xo)
                ensure_executable(dest);
            continue;
        }
        fs::path temp = dest;
        temp += ".xo-tmp";
        fs::copy_file(it->path(), temp, fs::copy_options::overwrite_existing, ec);
        if (!ec && is_bundled_unix_xo)
            ensure_executable(temp);
        if (!ec)
            fs::rename(temp, dest, ec);
        if (ec) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            throw XoError("cannot copy " + path_string(rel) + " to " + s.addon_path + ": " + ec.message());
        }
    }
    if (ec)
        throw XoError("cannot copy the addon to " + s.addon_path + ": " + ec.message());
    // Unpack this host's obfuscated bin/libruntime.<platform>.{so,dll} payload
    // (when shipped) into target/cli/<platform>/xo[.exe].
    std::string unpack_error;
    ensure_bundled_cli_unpacked(target, &unpack_error);
    if (!unpack_error.empty())
        throw XoError("cannot unpack bundled xo CLI in " + s.addon_path + ": " + unpack_error);
    // Remove stale files and platform folders under target/cli/ that the source
    // does not ship (matching same_tree()'s recursive check).
    const fs::path target_cli = target / "cli";
    const fs::path source_cli = *source / "cli";
    const bool source_has_payloads = has_any_runtime_payload(*source);
    if (fs::is_directory(target_cli, ec)) {
        if (!fs::is_directory(source_cli, ec) && !source_has_payloads) {
            fs::remove_all(target_cli, ec);
        } else {
            std::vector<fs::path> stale_files;
            std::vector<fs::path> subdirs;
            for (const auto &entry : fs::recursive_directory_iterator(target_cli, ec)) {
                const fs::path rel = fs::relative(entry.path(), target_cli, ec);
                if (ec)
                    break;
                if (entry.is_directory(ec)) {
                    subdirs.push_back(entry.path());
                } else if (entry.is_regular_file(ec)) {
                    bool keep = fs::is_regular_file(source_cli / rel, ec);
                    if (!keep && rel == ".gdignore" && source_has_payloads)
                        keep = true;
                    if (!keep) {
                        if (auto payload = matching_runtime_payload(*source, rel))
                            keep = matches_inverted_file(*payload, entry.path());
                    }
                    if (!keep)
                        stale_files.push_back(entry.path());
                }
            }
            for (const auto &f : stale_files)
                fs::remove(f, ec);
            std::sort(subdirs.begin(), subdirs.end(), [](const fs::path &lhs, const fs::path &rhs) {
                return path_string(lhs).size() > path_string(rhs).size();
            });
            for (const auto &d : subdirs) {
                const fs::path rel = fs::relative(d, target_cli, ec);
                if (!ec && !fs::is_directory(source_cli / rel, ec) && fs::is_empty(d, ec))
                    fs::remove(d, ec);
            }
        }
        if (ec)
            throw XoError("cannot clean stale cli files in " + s.addon_path + ": " + ec.message());
    }
    return addon_status(project_path);
}

void remove_addon(const std::string &project_path) {
    AddonStatus s = addon_status(project_path);
    std::error_code ec;
    fs::remove_all(u8path(s.addon_path), ec);
    if (ec)
        throw XoError("cannot remove " + s.addon_path + ": " + ec.message());
}

SpawnResult spawn_detached(const std::string &executable, const std::vector<std::string> &args,
                           const std::map<std::string, std::string> &env, const std::string &log_file) {
    SpawnResult result;
#ifdef _WIN32
    auto widen = [](const std::string &s) {
        if (s.empty())
            return std::wstring();
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
        return w;
    };
    auto quote = [](const std::wstring &arg) {
        if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos)
            return arg;
        std::wstring out = L"\"";
        size_t backslashes = 0;
        for (wchar_t c : arg) {
            if (c == L'\\') {
                ++backslashes;
            } else if (c == L'"') {
                out.append(backslashes * 2 + 1, L'\\');
                out += c;
                backslashes = 0;
            } else {
                out.append(backslashes, L'\\');
                out += c;
                backslashes = 0;
            }
        }
        out.append(backslashes * 2, L'\\');
        out += L"\"";
        return out;
    };
    std::wstring command = quote(widen(executable));
    for (const auto &a : args)
        command += L" " + quote(widen(a));

    // Environment block: the current environment plus the extra variables.
    std::wstring block;
    LPWCH current = GetEnvironmentStringsW();
    for (LPWCH p = current; *p; p += wcslen(p) + 1) {
        std::wstring entry = p;
        bool replaced = false;
        for (const auto &kv : env)
            replaced = replaced || entry.rfind(widen(kv.first) + L"=", 0) == 0;
        if (!replaced)
            block += entry + L'\0';
    }
    FreeEnvironmentStringsW(current);
    for (const auto &kv : env)
        block += widen(kv.first) + L"=" + widen(kv.second) + L'\0';
    block += L'\0';

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = CreateFileW(widen(log_file).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul;
    si.StartupInfo.hStdOutput = log;
    si.StartupInfo.hStdError = log;
    // Godot may inherit only these two handles. Without the list it inherits
    // every inheritable handle of xo, also the stdout and stderr pipes of the
    // caller, and a caller that reads them to the end then waits for Godot.
    HANDLE inherit[] = {log, nul};
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<char> attr_buffer(attr_size);
    auto *attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buffer.data());
    bool ok = log != INVALID_HANDLE_VALUE && nul != INVALID_HANDLE_VALUE &&
              InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
    if (ok) {
        ok = UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr,
                                       nullptr);
        si.lpAttributeList = attrs;
    }
    PROCESS_INFORMATION pi{};
    if (ok)
        ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                            CREATE_UNICODE_ENVIRONMENT | CREATE_NEW_PROCESS_GROUP | DETACHED_PROCESS |
                                EXTENDED_STARTUPINFO_PRESENT,
                            block.data(), nullptr, &si.StartupInfo, &pi);
    const DWORD error = GetLastError();
    if (si.lpAttributeList != nullptr)
        DeleteProcThreadAttributeList(attrs);
    if (log != INVALID_HANDLE_VALUE)
        CloseHandle(log);
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);
    if (!ok) {
        result.error = "CreateProcess failed (" + std::to_string(error) + ")";
        return result;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    result.pid = static_cast<std::int64_t>(pi.dwProcessId);
    return result;
#else
    std::vector<std::string> env_strings;
    for (char **e = environ; *e; ++e) {
        std::string entry = *e;
        bool replaced = false;
        for (const auto &kv : env)
            replaced = replaced || entry.rfind(kv.first + "=", 0) == 0;
        if (!replaced)
            env_strings.push_back(entry);
    }
    for (const auto &kv : env)
        env_strings.push_back(kv.first + "=" + kv.second);
    std::vector<char *> envp;
    for (auto &s : env_strings)
        envp.push_back(s.data());
    envp.push_back(nullptr);

    std::vector<std::string> argv_strings{executable};
    argv_strings.insert(argv_strings.end(), args.begin(), args.end());
    std::vector<char *> argv;
    for (auto &s : argv_strings)
        argv.push_back(s.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, log_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    short flags = 0;
#ifdef POSIX_SPAWN_SETSID
    flags |= POSIX_SPAWN_SETSID; // detach from the terminal's session
#else
    flags |= POSIX_SPAWN_SETPGROUP;
    posix_spawnattr_setpgroup(&attr, 0);
#endif
    posix_spawnattr_setflags(&attr, flags);

    pid_t pid = 0;
    int rc = posix_spawn(&pid, executable.c_str(), &actions, &attr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        result.error = std::string("posix_spawn failed: ") + std::strerror(rc);
        return result;
    }
    result.pid = pid;
    return result;
#endif
}

bool child_running(std::int64_t pid) {
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h)
        return false;
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
#else
    int status = 0;
    pid_t rc = waitpid(static_cast<pid_t>(pid), &status, WNOHANG);
    if (rc == 0)
        return true;
    if (rc == static_cast<pid_t>(pid))
        return false;
    // Not our child (or already reaped): fall back to a liveness probe.
    return ::kill(static_cast<pid_t>(pid), 0) == 0;
#endif
}

std::string tail_file(const std::string &path, int lines) {
    std::ifstream in(u8path(path));
    std::deque<std::string> last;
    std::string line;
    while (std::getline(in, line)) {
        last.push_back(line);
        if (static_cast<int>(last.size()) > lines)
            last.pop_front();
    }
    std::string out;
    for (const auto &l : last)
        out += l + "\n";
    return out;
}

} // namespace xo::cli
