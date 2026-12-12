#include "mcp_config.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "paths.hpp"
#include "protocol.hpp"
#include "registry.hpp"

namespace fs = std::filesystem;

namespace xo::mcp_config {

const char *status_name(Status status) {
    switch (status) {
    case Status::Unsupported:
        return "unsupported";
    case Status::ScopeUnavailable:
        return "scope_unavailable";
    case Status::ManualSetup:
        return "manual_setup";
    case Status::ManualRegisteredCurrent:
        return "manual_registered_current";
    case Status::ManualRegisteredForOtherXo:
        return "manual_registered_for_other_xo";
    case Status::NotRegistered:
        return "not_registered";
    case Status::RegisteredCurrent:
        return "registered_current";
    case Status::RegisteredForOtherXo:
        return "registered_for_other_xo";
    case Status::RegisteredCustomCurrent:
        return "registered_custom_current";
    case Status::RegisteredCustomForOtherXo:
        return "registered_custom_for_other_xo";
    case Status::ParseError:
        return "parse_error";
    case Status::ProbeError:
        return "probe_error";
    }
    return "unknown";
}

namespace detail {

using BeforeReplaceHook = std::function<void(const fs::path &)>;

BeforeReplaceHook &before_replace_hook_slot() {
    static BeforeReplaceHook hook;
    return hook;
}

void set_before_replace_hook(BeforeReplaceHook hook) { before_replace_hook_slot() = std::move(hook); }

} // namespace detail

namespace {

constexpr int kMaxJsonDepth = 512;
constexpr int kLockTimeoutMs = 500;
constexpr int kConcurrentWriteRetries = 4;

bool path_inside(const fs::path &child, const fs::path &parent) {
    if (parent.empty() || !parent.is_absolute())
        return false;
    auto c = child.begin();
    for (auto p = parent.begin(); p != parent.end(); ++p, ++c) {
        if (p->empty())
            continue;
        if (c == child.end() || *c != *p)
            return false;
    }
    return true;
}

fs::path normalized_fs(const fs::path &p) { return u8path(normalize_path(path_string(p))); }

std::string to_forward_slashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string strip_bom(const std::string &raw, std::string &bom_out) {
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        bom_out = raw.substr(0, 3);
        return raw.substr(3);
    }
    bom_out.clear();
    return raw;
}

std::string dominant_eol(const std::string &text) {
    size_t crlf = 0;
    size_t lf = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n') {
            if (i > 0 && text[i - 1] == '\r')
                ++crlf;
            else
                ++lf;
        }
    }
    return crlf > lf ? "\r\n" : "\n";
}

std::string with_eol(const std::string &text, const std::string &eol) {
    if (eol == "\n")
        return text;
    std::string out;
    out.reserve(text.size() + 32);
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r'))
            out += eol;
        else
            out += text[i];
    }
    return out;
}

struct FileFingerprint {
    bool existed = false;
    uint64_t size = 0;
    int64_t mtime_ns = 0;
    uint64_t dev = 0;
    uint64_t ino = 0;

    bool operator==(const FileFingerprint &o) const {
        return existed == o.existed && size == o.size && mtime_ns == o.mtime_ns && dev == o.dev && ino == o.ino;
    }
    bool operator!=(const FileFingerprint &o) const { return !(*this == o); }
};

FileFingerprint stat_fingerprint(const fs::path &p, std::string &err) {
    FileFingerprint fp;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &data)) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
            return fp;
        err = "cannot stat " + path_string(p) + " (Win32 error " + std::to_string(e) + ")";
        return fp;
    }
    fp.existed = true;
    fp.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    fp.mtime_ns = static_cast<int64_t>((static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                                       data.ftLastWriteTime.dwLowDateTime);
#else
    struct stat st {};
    if (::stat(p.c_str(), &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR)
            return fp;
        err = "cannot stat " + path_string(p) + " (errno " + std::to_string(errno) + ")";
        return fp;
    }
    fp.existed = true;
    fp.size = static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
    fp.mtime_ns = static_cast<int64_t>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    fp.mtime_ns = static_cast<int64_t>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
#endif
    fp.dev = static_cast<uint64_t>(st.st_dev);
    fp.ino = static_cast<uint64_t>(st.st_ino);
#endif
    return fp;
}

std::optional<std::string> read_file_bytes(const fs::path &p, std::string &err) {
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
            return std::nullopt;
        err = "cannot open " + path_string(p) + " (Win32 error " + std::to_string(e) + ")";
        return std::nullopt;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) {
        const DWORD e = GetLastError();
        CloseHandle(h);
        err = "cannot stat " + path_string(p) + " (Win32 error " + std::to_string(e) + ")";
        return std::nullopt;
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        CloseHandle(h);
        err = path_string(p) + " is a directory";
        return std::nullopt;
    }
    const uint64_t expected_size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    std::string data;
    if (expected_size > 0 && expected_size < (64ULL << 20))
        data.reserve(static_cast<size_t>(expected_size));
    char buf[16384];
    while (true) {
        DWORD got = 0;
        if (!ReadFile(h, buf, static_cast<DWORD>(sizeof(buf)), &got, nullptr)) {
            const DWORD e = GetLastError();
            CloseHandle(h);
            err = "failed reading " + path_string(p) + " (Win32 error " + std::to_string(e) + ")";
            return std::nullopt;
        }
        if (got == 0)
            break;
        data.append(buf, static_cast<size_t>(got));
    }
    CloseHandle(h);
    if (data.size() != expected_size) {
        err = "short read on " + path_string(p) + " (expected " + std::to_string(expected_size) + " bytes, got " +
              std::to_string(data.size()) + ")";
        return std::nullopt;
    }
    return data;
#else
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        const int e = errno;
        if (e == ENOENT || e == ENOTDIR)
            return std::nullopt;
        err = "cannot open " + path_string(p) + " (errno " + std::to_string(e) + ")";
        return std::nullopt;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        const int e = errno;
        ::close(fd);
        err = "cannot stat " + path_string(p) + " (errno " + std::to_string(e) + ")";
        return std::nullopt;
    }
    if (S_ISDIR(st.st_mode)) {
        ::close(fd);
        err = path_string(p) + " is a directory";
        return std::nullopt;
    }
    std::string data;
    if (S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < (64LL << 20))
        data.reserve(static_cast<size_t>(st.st_size));
    char buf[16384];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            const int e = errno;
            ::close(fd);
            err = "failed reading " + path_string(p) + " (errno " + std::to_string(e) + ")";
            return std::nullopt;
        }
        if (n == 0)
            break;
        data.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    if (S_ISREG(st.st_mode) && st.st_size >= 0 && data.size() != static_cast<size_t>(st.st_size)) {
        err = "short read on " + path_string(p) + " (expected " + std::to_string(st.st_size) + " bytes, got " +
              std::to_string(data.size()) + ")";
        return std::nullopt;
    }
    return data;
#endif
}

std::string random_hex() {
    std::random_device rd;
    std::mt19937_64 gen((static_cast<uint64_t>(rd()) << 32) ^ rd());
    const char *digits = "0123456789abcdef";
    std::string s;
    s.reserve(12);
    for (int i = 0; i < 12; ++i)
        s += digits[gen() % 16];
    return s;
}

// ---------------------------------------------------------------------------
// Runtime-dir advisory lock (never pollutes project folders or collides with
// agent-owned sibling lockfiles such as ~/.claude.json.lock).

class ConfigWriteLock {
public:
    explicit ConfigWriteLock(const fs::path &canonical_target) {
        std::string rt_err;
        if (!registry::ensure_runtime_dir(&rt_err))
            throw McpConfigError("failed to create runtime directory for config lock: " + rt_err);
        fs::path locks_dir = registry::runtime_dir() / "locks";
        std::error_code ec;
        fs::create_directories(locks_dir, ec);
        std::string hash = skills::content_hash(path_string(canonical_target));
        const size_t colon = hash.find(':');
        if (colon != std::string::npos)
            hash = hash.substr(colon + 1);
        lock_path_ = locks_dir / (hash + ".lock");

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kLockTimeoutMs);
#ifdef _WIN32
        DWORD last_err = 0;
#endif
        while (true) {
#ifdef _WIN32
            // Omit FILE_FLAG_DELETE_ON_CLOSE to avoid STATUS_DELETE_PENDING /
            // ERROR_ACCESS_DENIED races when two xo processes contend on the
            // same runtime-dir lock file.
            handle_ = CreateFileW(lock_path_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle_ != INVALID_HANDLE_VALUE)
                return;
            last_err = GetLastError();
            if (last_err != ERROR_SHARING_VIOLATION && last_err != ERROR_LOCK_VIOLATION &&
                last_err != ERROR_ACCESS_DENIED)
                throw McpConfigError("cannot create config lock " + path_string(lock_path_) + " (" +
                                     std::to_string(last_err) + ")");
#else
            fd_ = ::open(lock_path_.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
            if (fd_ < 0)
                throw McpConfigError("cannot open config lock " + path_string(lock_path_));
            if (::flock(fd_, LOCK_EX | LOCK_NB) == 0)
                return;
            const int err = errno;
            ::close(fd_);
            fd_ = -1;
            if (err != EWOULDBLOCK && err != EAGAIN)
                throw McpConfigError("cannot lock " + path_string(lock_path_));
#endif
            if (std::chrono::steady_clock::now() >= deadline) {
#ifdef _WIN32
                if (last_err == ERROR_ACCESS_DENIED)
                    throw McpConfigError("access denied creating config lock " + path_string(lock_path_) +
                                         " (Win32 error 5)");
#endif
                throw McpConfigError("timed out waiting for exclusive lock on " + path_string(canonical_target));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }

    ~ConfigWriteLock() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE)
            CloseHandle(handle_);
#else
        if (fd_ >= 0) {
            ::flock(fd_, LOCK_UN);
            ::close(fd_);
        }
#endif
    }

    ConfigWriteLock(const ConfigWriteLock &) = delete;
    ConfigWriteLock &operator=(const ConfigWriteLock &) = delete;

private:
    fs::path lock_path_;
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};

// Resolves the actual file path to write to while preserving symlinks (if
// nominal_path is a symlink, writes to its resolved target). Enforces
// allowed_write_roots on BOTH nominal_path and the resolved target.
fs::path resolve_and_guard_write_target(const skills::Context &ctx, const fs::path &nominal_path) {
    const auto roots = skills::allowed_write_roots(ctx);
    std::optional<fs::path> exact_opencode_file;
    if (ctx.opencode_config && ctx.opencode_config->is_absolute()) {
        const fs::path norm_oc = normalized_fs(*ctx.opencode_config);
        if (!norm_oc.empty() && norm_oc != norm_oc.root_path())
            exact_opencode_file = norm_oc;
    }
    auto is_allowed = [&](const fs::path &p) {
        if (!p.is_absolute())
            return false;
        const fs::path norm = normalized_fs(p);
        if (exact_opencode_file && norm == *exact_opencode_file)
            return true;
        for (const auto &root : roots) {
            if (path_inside(norm, root))
                return true;
        }
        return false;
    };

    if (!is_allowed(nominal_path))
        throw McpConfigError("refusing to write outside allowed config roots: " + path_string(nominal_path));

    std::error_code ec;
    fs::path target = nominal_path;
    if (fs::is_symlink(nominal_path, ec)) {
        fs::path resolved = resolve_real_path(nominal_path);
        // Handle dangling symlink: resolve relative link target against parent dir.
        if (resolved == nominal_path) {
            fs::path link_dest = fs::read_symlink(nominal_path, ec);
            if (!ec)
                resolved = link_dest.is_absolute() ? link_dest : (nominal_path.parent_path() / link_dest);
        }
        target = resolved;
    }
    if (!is_allowed(target))
        throw McpConfigError("refusing to write through symlink outside allowed config roots: " + path_string(target));
    return target;
}

// Atomically replaces `target` with `content` if and only if `target` still
// matches `expected_fp` and `expected_content`. Returns false if another
// process modified `target` concurrently so the caller can re-read and retry.
bool write_file_atomic_checked(const fs::path &target, const std::string &content, bool is_global,
                               const FileFingerprint &expected_fp, const std::optional<std::string> &expected_content) {
    std::error_code ec;
    if (!target.parent_path().empty()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec)
            throw McpConfigError("cannot create directory " + path_string(target.parent_path()) + ": " + ec.message());
    }

#ifndef _WIN32
    // Always create temp files with 0600 for global configs and existing files so
    // tokens/secrets (e.g. ~/.claude.json) are never readable by other local users.
    // For brand-new project files, open with 0666 so the kernel honors the user's umask.
    bool target_existed = false;
    mode_t existing_mode = static_cast<mode_t>(0600);
    struct stat st {};
    if (::stat(target.c_str(), &st) == 0) {
        target_existed = true;
        existing_mode = st.st_mode & 0777;
    }
#else
    (void)is_global;
#endif

    const fs::path temp = target.parent_path() /
                          u8path("." + path_string(target.filename()) + ".xo-tmp-" +
                                 std::to_string(registry::current_pid()) + "-" + random_hex());
#ifndef _WIN32
    const mode_t create_mode = (!target_existed && !is_global) ? static_cast<mode_t>(0666) : static_cast<mode_t>(0600);
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, create_mode);
    if (fd < 0)
        throw McpConfigError("cannot create temporary file for " + path_string(target));
    size_t written = 0;
    while (written < content.size()) {
        const ssize_t n = ::write(fd, content.data() + written, content.size() - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ::close(fd);
            fs::remove(temp, ec);
            throw McpConfigError("cannot write temporary file for " + path_string(target));
        }
        written += static_cast<size_t>(n);
    }
    if (target_existed && existing_mode != 0600)
        (void)::fchmod(fd, existing_mode);
    if (::close(fd) != 0) {
        fs::remove(temp, ec);
        throw McpConfigError("failed closing temporary file for " + path_string(target));
    }
#else
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        out.close();
        if (!out) {
            fs::remove(temp, ec);
            throw McpConfigError("cannot write temporary file for " + path_string(target));
        }
    }
#endif

    if (auto &hook = detail::before_replace_hook_slot())
        hook(target);

    // Check for concurrent external modifications (e.g. a running coding agent
    // saving ~/.claude.json while xo prepared its edit).
    std::string stat_err;
    const FileFingerprint now_fp = stat_fingerprint(target, stat_err);
    bool changed = !stat_err.empty() || now_fp != expected_fp;
    if (!changed && expected_fp.existed) {
        std::string cur_err;
        const auto cur_bytes = read_file_bytes(target, cur_err);
        if (!cur_err.empty() || cur_bytes != expected_content)
            changed = true;
    }
    if (changed) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        return false;
    }

#ifndef _WIN32
    fs::rename(temp, target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw McpConfigError("cannot replace " + path_string(target) + ": " + ec.message());
    }
#else
    DWORD last_err = 0;
    bool moved = false;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            moved = true;
            break;
        }
        last_err = GetLastError();
        if (last_err != ERROR_SHARING_VIOLATION && last_err != ERROR_ACCESS_DENIED && last_err != ERROR_LOCK_VIOLATION)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20 * (attempt + 1)));
    }
    if (!moved) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw McpConfigError("cannot replace " + path_string(target) + " (Win32 error " + std::to_string(last_err) +
                             ")");
    }
#endif
    return true;
}

// ---------------------------------------------------------------------------
// Path resolution for each agent & scope.

struct ResolvedConfig {
    bool available = false;
    bool probeable = true;
    std::string unavailable_reason;
    fs::path path;
    std::string display_path;
    skills::McpSchema schema = skills::McpSchema::StandardJson;
    skills::Scope effective_scope = skills::Scope::Project;
};

fs::path pick_opencode_file(const fs::path &dir) {
    const std::vector<fs::path> candidates = {
        dir / "opencode.json",
        dir / "opencode.jsonc",
        dir / ".opencode" / "opencode.json",
        dir / ".opencode" / "opencode.jsonc",
    };
    std::error_code ec;
    for (const auto &c : candidates) {
        if (fs::is_regular_file(c, ec))
            return c;
    }
    return candidates.front();
}

std::string make_display_path(const skills::Context &ctx, const fs::path &full, skills::Scope scope) {
    std::error_code ec;
    if (scope == skills::Scope::Project && ctx.project_root) {
        const fs::path rel = fs::relative(full, *ctx.project_root, ec);
        if (!ec && !rel.empty() && path_string(rel).rfind("..", 0) != 0)
            return to_forward_slashes(path_string(rel));
    }
    if (!ctx.home.empty()) {
        const fs::path rel = fs::relative(full, ctx.home, ec);
        if (!ec && !rel.empty() && path_string(rel).rfind("..", 0) != 0)
            return "~/" + to_forward_slashes(path_string(rel));
    }
    return path_string(full);
}

ResolvedConfig resolve_agent_config(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope) {
    ResolvedConfig out;
    if (agent.mcp_mode == skills::McpMode::Unsupported) {
        out.unavailable_reason = std::string(agent.name) + " does not support MCP configuration";
        return out;
    }
    if (skills::mcp_scope_requires_global(agent, scope)) {
        // The scope is unavailable, so config_path stays empty; display_path
        // still names the machine-wide file for diagnostics. DSH is the only
        // agent with a home-directory override on this path.
        if (std::string(agent.id) == "dsh" && ctx.dsh_home) {
            out.display_path =
                make_display_path(ctx, *ctx.dsh_home / "cordis.patch.yml", skills::Scope::Global);
        } else if (!ctx.home.empty() && agent.global_mcp_path) {
            out.display_path =
                make_display_path(ctx, ctx.home / u8path(agent.global_mcp_path), skills::Scope::Global);
        }
        out.unavailable_reason = std::string(agent.name) +
                                 " registers MCP servers in its machine-wide user patch; pass --scope global";
        return out;
    }

    const skills::Scope eff_scope = agent.global_only_mcp ? skills::Scope::Global : scope;
    out.effective_scope = eff_scope;
    out.schema = (eff_scope == skills::Scope::Project) ? agent.project_mcp_schema : agent.global_mcp_schema;

    if (agent.mcp_mode == skills::McpMode::ManualUnprobeable) {
        out.available = true;
        out.probeable = false;
        out.display_path = agent.global_mcp_path ? agent.global_mcp_path : "";
        return out;
    }

    const std::string id(agent.id);
    if (eff_scope == skills::Scope::Project) {
        if (!agent.project_mcp_path) {
            out.unavailable_reason = std::string(agent.name) + " has no project-scoped MCP config";
            return out;
        }
        if (!ctx.project_root) {
            out.unavailable_reason = "no Godot project: open a project or pass --path";
            return out;
        }
        if (id == "opencode")
            out.path = pick_opencode_file(*ctx.project_root);
        else
            out.path = *ctx.project_root / u8path(agent.project_mcp_path);
        out.display_path = make_display_path(ctx, out.path, skills::Scope::Project);
        out.available = true;
        return out;
    }

    // Global scope.
    if (!agent.global_mcp_path) {
        out.unavailable_reason = std::string(agent.name) + " supports project-scoped MCP config only";
        return out;
    }

    if (id == "claude" && ctx.claude_config_dir) {
        out.path = *ctx.claude_config_dir / ".claude.json";
    } else if (id == "codex" && ctx.codex_home) {
        out.path = *ctx.codex_home / "config.toml";
    } else if (id == "opencode") {
        if (ctx.opencode_config) {
            out.path = *ctx.opencode_config;
        } else if (ctx.opencode_config_dir) {
            out.path = pick_opencode_file(*ctx.opencode_config_dir);
        } else if (ctx.xdg_config_home) {
            out.path = pick_opencode_file(*ctx.xdg_config_home / "opencode");
        } else {
            if (ctx.home.empty()) {
                out.unavailable_reason = "cannot find the home folder";
                return out;
            }
            out.path = pick_opencode_file(ctx.home / ".config" / "opencode");
        }
    } else if (id == "hermes" && ctx.hermes_home) {
        out.path = *ctx.hermes_home / "config.yaml";
    } else if (id == "copilot" && ctx.copilot_home) {
        out.path = *ctx.copilot_home / "mcp-config.json";
    } else if (id == "pi" && ctx.pi_agent_dir) {
        out.path = *ctx.pi_agent_dir / "mcp.json";
    } else if (id == "dsh" && ctx.dsh_home) {
        // The machine-wide user patch layer. It applies to every DSH profile
        // and outranks the per-profile layer, so one registration serves them all.
        out.path = *ctx.dsh_home / "cordis.patch.yml";
    } else {
        if (ctx.home.empty()) {
            out.unavailable_reason = "cannot find the home folder";
            return out;
        }
        out.path = ctx.home / u8path(agent.global_mcp_path);
    }

    out.display_path = make_display_path(ctx, out.path, skills::Scope::Global);
    out.available = true;
    return out;
}

// ---------------------------------------------------------------------------
// Command classification & ownership rules (§3.2 of xo-skill-upgrade-plan.md).

bool is_xo_basename(const std::string &cmd) {
    const std::string norm = to_forward_slashes(cmd);
    const size_t slash = norm.find_last_of('/');
    std::string base = (slash == std::string::npos) ? norm : norm.substr(slash + 1);
    std::transform(base.begin(), base.end(), base.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (base == "xo" || base == "xo.exe")
        return true;
    // Recognize strictly versioned xo release binaries (e.g. xo-1.3, xo-1.4.0-preview,
    // xo-v1.2.exe) so upgrades between versioned binaries stay managed, while never
    // matching custom user wrappers such as xo-sandbox or xo-wrapper.
    std::string stem = base;
    if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".exe") == 0)
        stem.resize(stem.size() - 4);
    if (stem.rfind("xo-", 0) != 0)
        return false;
    size_t i = 3;
    if (i < stem.size() && stem[i] == 'v')
        ++i;
    const size_t maj_start = i;
    while (i < stem.size() && std::isdigit(static_cast<unsigned char>(stem[i])))
        ++i;
    if (i == maj_start || i >= stem.size() || stem[i] != '.')
        return false;
    ++i;
    const size_t min_start = i;
    while (i < stem.size() && std::isdigit(static_cast<unsigned char>(stem[i])))
        ++i;
    if (i == min_start)
        return false;
    if (i < stem.size() && stem[i] == '.') {
        ++i;
        const size_t pat_start = i;
        while (i < stem.size() && std::isdigit(static_cast<unsigned char>(stem[i])))
            ++i;
        if (i == pat_start)
            return false;
    }
    if (i < stem.size()) {
        if (stem[i] != '-')
            return false;
        ++i;
        if (i >= stem.size())
            return false;
        for (; i < stem.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(stem[i]);
            if (!std::isalnum(c) && c != '.' && c != '-')
                return false;
        }
    }
    return true;
}

bool is_bare_xo(const std::string &cmd) {
    std::string lower = cmd;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return lower == "xo" || lower == "xo.exe";
}

// Returns the platform name if cmd looks like a bundled CLI path
// ("addons/xo/cli/<platform>/xo[.exe]" or ".../addons/xo/cli/<platform>/xo[.exe]").
std::optional<std::string> bundled_platform_of_command(const std::string &cmd) {
    const std::string norm = to_forward_slashes(cmd);
    const std::string marker = "addons/xo/cli/";
    const size_t pos = norm.find(marker);
    if (pos == std::string::npos)
        return std::nullopt;
    if (pos > 0 && norm[pos - 1] != '/')
        return std::nullopt;
    const size_t plat_start = pos + marker.size();
    const size_t slash = norm.find('/', plat_start);
    if (slash == std::string::npos)
        return std::nullopt;
    const std::string plat = norm.substr(plat_start, slash - plat_start);
    const std::string file = norm.substr(slash + 1);
    if (plat.empty() || (file != "xo" && file != "xo.exe"))
        return std::nullopt;
    return plat;
}

fs::path expand_command_path(const skills::Context &ctx, const std::string &cmd) {
    if (!cmd.empty() && cmd[0] == '~' && (cmd.size() == 1 || cmd[1] == '/' || cmd[1] == '\\')) {
        if (!ctx.home.empty())
            return ctx.home / u8path(cmd.size() > 2 ? cmd.substr(2) : "");
    }
    const fs::path p = u8path(cmd);
    if (p.is_relative() && ctx.project_root)
        return *ctx.project_root / p;
    return p;
}

bool command_matches_current_xo(const skills::Context &ctx, skills::Scope effective_scope, const std::string &cmd) {
    if (is_bare_xo(cmd)) {
        if (ctx.xo_on_path || ctx.xo_path.empty())
            return true;
        if (auto on_path = find_on_path("xo"))
            return same_executable(*on_path, ctx.xo_path);
        return false;
    }

    if (auto plat = bundled_platform_of_command(cmd)) {
        if (*plat != host_cli_platform())
            return false;
        const fs::path candidate = expand_command_path(ctx, cmd);
        std::error_code ec;
        if (!fs::is_regular_file(candidate, ec))
            return false;
        if (effective_scope == skills::Scope::Project && ctx.project_root) {
            const fs::path expected = *ctx.project_root / "addons" / "xo" / bundled_cli_relative_path();
            if (same_executable(candidate, expected))
                return true;
        }
        if (!ctx.xo_path.empty() && same_executable(candidate, ctx.xo_path))
            return true;
        // Same global tolerance rule as skills::same_xo(): when this context only
        // has a project-bundled binary, keep an existing global entry pointing to
        // another still-executable xo instead of flip-flopping between projects.
        if (effective_scope == skills::Scope::Global && !ctx.xo_on_path && is_bundled_cli_path(ctx.xo_path) &&
            is_executable(candidate)) {
            return true;
        }
        return false;
    }

    const fs::path expanded = expand_command_path(ctx, cmd);
    const fs::path real = resolve_real_path(expanded);
    if (ctx.xo_path.empty())
        return is_executable(real);
    if (same_executable(real, ctx.xo_path))
        return true;
    if (effective_scope == skills::Scope::Global && !ctx.xo_on_path && is_bundled_cli_path(ctx.xo_path) &&
        is_executable(real)) {
        return true;
    }
    return false;
}

// True when `cmd` names an xo executable — bare xo/xo.exe, host bundled addon
// path, strict versioned xo-<major>.<minor>, or the exact current xo_path.
bool is_xo_command(const skills::Context &ctx, skills::Scope effective_scope, const std::string &cmd) {
    if (is_xo_basename(cmd))
        return true;
    if (ctx.xo_path.empty())
        return false;
    const fs::path real = resolve_real_path(expand_command_path(ctx, cmd));
    if (same_executable(real, ctx.xo_path))
        return true;
    (void)effective_scope;
    return false;
}

struct ClassifiedEntry {
    bool found = false;
    bool managed = false;
    bool runnable = false;
    std::string command;
};

bool args_are_exact_mcp(const json &args) {
    return args.is_array() && args.size() == 1 && args[0].is_string() && args[0].get<std::string>() == "mcp";
}

bool args_include_mcp(const json &args) {
    if (!args.is_array())
        return false;
    for (const auto &el : args) {
        if (el.is_string() && el.get<std::string>() == "mcp")
            return true;
    }
    return false;
}

ClassifiedEntry classify_json_entry(const skills::Context &ctx, skills::Scope effective_scope, const json &entry,
                                    skills::McpSchema schema) {
    ClassifiedEntry out;
    if (!entry.is_object())
        return out;
    out.found = true;

    const bool disabled =
        (entry.contains("disabled") && entry["disabled"].is_boolean() && entry["disabled"].get<bool>()) ||
        (entry.contains("enabled") && entry["enabled"].is_boolean() && !entry["enabled"].get<bool>());

    if (schema == skills::McpSchema::OpenCodeJson) {
        if (!entry.contains("command") || !entry["command"].is_array() || entry["command"].empty() ||
            !entry["command"][0].is_string()) {
            return out;
        }
        out.command = entry["command"][0].get<std::string>();
        const json &cmd_arr = entry["command"];
        bool has_mcp = false;
        for (size_t i = 1; i < cmd_arr.size(); ++i) {
            if (cmd_arr[i].is_string() && cmd_arr[i].get<std::string>() == "mcp")
                has_mcp = true;
        }
        const bool is_xo = is_xo_command(ctx, effective_scope, out.command);
        out.runnable = !disabled && is_xo && has_mcp;

        const bool exact_cmd = cmd_arr.size() == 2 && cmd_arr[1].is_string() && cmd_arr[1].get<std::string>() == "mcp";
        const bool type_ok = entry.contains("type") && entry["type"].is_string() && entry["type"] == "local";
        bool keys_ok = true;
        for (auto it = entry.begin(); it != entry.end(); ++it) {
            const std::string &k = it.key();
            if (k == "type" || k == "command")
                continue;
            if (k == "enabled" && it.value().is_boolean() && it.value().get<bool>())
                continue;
            if (k == "environment" && it.value().is_object() && it.value().empty())
                continue;
            keys_ok = false;
            break;
        }
        const auto bundled_plat = bundled_platform_of_command(out.command);
        const bool foreign_bundled = bundled_plat.has_value() && *bundled_plat != host_cli_platform();
        out.managed = !disabled && is_xo && !foreign_bundled && exact_cmd && type_ok && keys_ok;
        return out;
    }

    // Standard JSON / VS Code servers / Copilot CLI JSON.
    if (!entry.contains("command") || !entry["command"].is_string())
        return out;
    out.command = entry["command"].get<std::string>();
    const json args = entry.contains("args") ? entry["args"] : json::array();
    const bool is_xo = is_xo_command(ctx, effective_scope, out.command);
    out.runnable = !disabled && is_xo && args_include_mcp(args);

    if (schema == skills::McpSchema::StandardJson) {
        bool keys_ok = true;
        for (auto it = entry.begin(); it != entry.end(); ++it) {
            const std::string &k = it.key();
            if (k == "command" || k == "args")
                continue;
            if (k == "type" && it.value().is_string() && it.value().get<std::string>() == "stdio")
                continue;
            if (k == "env" && it.value().is_object() && it.value().empty())
                continue;
            keys_ok = false;
            break;
        }
        const auto bundled_plat = bundled_platform_of_command(out.command);
        const bool foreign_bundled = bundled_plat.has_value() && *bundled_plat != host_cli_platform();
        out.managed = !disabled && is_xo && !foreign_bundled && args_are_exact_mcp(args) && keys_ok;
    }
    return out;
}

Status status_from_classified(const skills::Context &ctx, const skills::Agent &agent, skills::Scope effective_scope,
                              const ClassifiedEntry &c, bool &out_managed) {
    out_managed = c.managed;
    if (!c.found)
        return (agent.mcp_mode == skills::McpMode::Automatic) ? Status::NotRegistered : Status::ManualSetup;

    if (agent.mcp_mode == skills::McpMode::ManualProbeable) {
        if (!c.runnable)
            return Status::ManualSetup;
        return command_matches_current_xo(ctx, effective_scope, c.command) ? Status::ManualRegisteredCurrent
                                                                           : Status::ManualRegisteredForOtherXo;
    }

    if (c.managed) {
        return command_matches_current_xo(ctx, effective_scope, c.command) ? Status::RegisteredCurrent
                                                                           : Status::RegisteredForOtherXo;
    }

    // Custom entry: RegisteredCustomForOtherXo if it names an xo binary at a
    // different path (or foreign bundled path); RegisteredCustomCurrent if it
    // matches current xo or is a non-xo custom command.
    if (is_xo_command(ctx, effective_scope, c.command) && !command_matches_current_xo(ctx, effective_scope, c.command))
        return Status::RegisteredCustomForOtherXo;
    return Status::RegisteredCustomCurrent;
}

// ---------------------------------------------------------------------------
// Surgical JSON / JSONC Parser & Editor
// Supports // comments, /* ... */ comments, trailing commas, UTF-8 BOM, CRLF,
// max nesting depth 512, duplicate-key detection, and byte-span splicing.

struct JsonMember {
    std::string key;
    size_t key_start = 0;
    size_t key_end = 0;
    size_t value_start = 0;
    size_t value_end = 0;
    std::optional<size_t> trailing_comma;
    bool is_object = false;
    std::vector<JsonMember> children; // populated only for MCP container/entry levels
    size_t obj_open = 0;
    size_t obj_close = 0;
};

struct JsonObject {
    size_t open_brace = 0;
    size_t close_brace = 0;
    std::vector<JsonMember> members;
};

class JsoncParser {
public:
    explicit JsoncParser(const std::string &src) : s_(src) {}

    bool parse_root(JsonObject &root, bool &is_empty, std::string &error) {
        skip_ws_comments();
        if (unclosed_comment_) {
            error = "unterminated block comment";
            return false;
        }
        if (pos_ >= s_.size()) {
            is_empty = true;
            return true;
        }
        is_empty = false;
        if (s_[pos_] != '{') {
            error = "JSON root must be an object";
            return false;
        }
        if (!parse_object_spans(root, 1, /*capture_mode=*/1, error))
            return false;
        skip_ws_comments();
        if (unclosed_comment_) {
            error = "unterminated block comment";
            return false;
        }
        if (pos_ < s_.size()) {
            error = "unexpected trailing content after JSON root object";
            return false;
        }
        return true;
    }

    // Materializes a small JSONC value slice [start, end) (e.g. a single MCP
    // server entry) into nlohmann::json using our lone-surrogate-safe decoder.
    bool parse_value_slice(size_t start, size_t end, json &out, std::string &error) {
        pos_ = start;
        limit_ = std::min(end, s_.size());
        unclosed_comment_ = false;
        const bool ok = parse_json_value(out, 1, error);
        limit_ = s_.size();
        return ok;
    }

private:
    static void append_utf8(std::string &out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parse_hex4(uint16_t &val) {
        if (pos_ + 4 > limit_)
            return false;
        uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_ + i];
            uint16_t d = 0;
            if (c >= '0' && c <= '9')
                d = static_cast<uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                d = static_cast<uint16_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F')
                d = static_cast<uint16_t>(10 + (c - 'A'));
            else
                return false;
            v = static_cast<uint16_t>((v << 4) | d);
        }
        pos_ += 4;
        val = v;
        return true;
    }

    void skip_ws_comments() {
        while (pos_ < limit_) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else if (c == '/' && pos_ + 1 < limit_ && s_[pos_ + 1] == '/') {
                pos_ += 2;
                while (pos_ < limit_ && s_[pos_] != '\n')
                    ++pos_;
            } else if (c == '/' && pos_ + 1 < limit_ && s_[pos_ + 1] == '*') {
                pos_ += 2;
                bool closed = false;
                while (pos_ + 1 < limit_) {
                    if (s_[pos_] == '*' && s_[pos_ + 1] == '/') {
                        pos_ += 2;
                        closed = true;
                        break;
                    }
                    ++pos_;
                }
                if (!closed) {
                    unclosed_comment_ = true;
                    pos_ = limit_;
                    return;
                }
            } else {
                break;
            }
        }
    }

    // Decodes a JSON string into `out` (or validates in-place with zero
    // allocations when `out == nullptr`). Lone UTF-16 surrogates (emitted by
    // JavaScript JSON.stringify in files like ~/.claude.json) are replaced with
    // U+FFFD rather than failing with a ParseError.
    bool scan_string(std::string *out, std::string &error) {
        if (pos_ >= limit_ || s_[pos_] != '"') {
            error = "expected string";
            return false;
        }
        ++pos_;
        if (out)
            out->clear();
        while (pos_ < limit_) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c == '\\') {
                ++pos_;
                if (pos_ >= limit_) {
                    error = "unterminated string escape";
                    return false;
                }
                const char esc = s_[pos_++];
                switch (esc) {
                case '"':
                case '\\':
                case '/':
                    if (out)
                        out->push_back(esc);
                    break;
                case 'b':
                    if (out)
                        out->push_back('\b');
                    break;
                case 'f':
                    if (out)
                        out->push_back('\f');
                    break;
                case 'n':
                    if (out)
                        out->push_back('\n');
                    break;
                case 'r':
                    if (out)
                        out->push_back('\r');
                    break;
                case 't':
                    if (out)
                        out->push_back('\t');
                    break;
                case 'u': {
                    uint16_t u1 = 0;
                    if (!parse_hex4(u1)) {
                        error = "invalid \\u escape in JSON string";
                        return false;
                    }
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        // High surrogate: combine with following low surrogate if present,
                        // otherwise replace lone surrogate with U+FFFD.
                        if (pos_ + 6 <= limit_ && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            const size_t saved = pos_;
                            pos_ += 2;
                            uint16_t u2 = 0;
                            if (parse_hex4(u2) && u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                                if (out) {
                                    const uint32_t cp =
                                        0x10000u + ((static_cast<uint32_t>(u1) - 0xD800u) << 10) +
                                        (static_cast<uint32_t>(u2) - 0xDC00u);
                                    append_utf8(*out, cp);
                                }
                            } else {
                                pos_ = saved;
                                if (out)
                                    append_utf8(*out, 0xFFFDu);
                            }
                        } else if (out) {
                            append_utf8(*out, 0xFFFDu);
                        }
                    } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        if (out)
                            append_utf8(*out, 0xFFFDu);
                    } else if (out) {
                        append_utf8(*out, u1);
                    }
                    break;
                }
                default:
                    error = "invalid JSON string escape";
                    return false;
                }
                continue;
            }
            if (c < 0x20) {
                error = "unescaped control character in JSON string";
                return false;
            }
            if (out)
                out->push_back(static_cast<char>(c));
            ++pos_;
        }
        error = "unterminated JSON string";
        return false;
    }

    bool scan_number(size_t &start_out, std::string &error) {
        start_out = pos_;
        if (pos_ < limit_ && s_[pos_] == '-')
            ++pos_;
        if (pos_ >= limit_) {
            error = "invalid JSON number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < limit_ && std::isdigit(static_cast<unsigned char>(s_[pos_])))
                ++pos_;
        } else {
            error = "invalid JSON number";
            return false;
        }
        if (pos_ < limit_ && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= limit_ || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                error = "invalid JSON number";
                return false;
            }
            while (pos_ < limit_ && std::isdigit(static_cast<unsigned char>(s_[pos_])))
                ++pos_;
        }
        if (pos_ < limit_ && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < limit_ && (s_[pos_] == '+' || s_[pos_] == '-'))
                ++pos_;
            if (pos_ >= limit_ || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                error = "invalid JSON number";
                return false;
            }
            while (pos_ < limit_ && std::isdigit(static_cast<unsigned char>(s_[pos_])))
                ++pos_;
        }
        return true;
    }

    // Zero-allocation linear validator for arbitrarily deep non-MCP subtrees.
    bool skip_value(int depth, std::string &error) {
        skip_ws_comments();
        if (unclosed_comment_) {
            error = "unterminated block comment";
            return false;
        }
        if (depth > kMaxJsonDepth) {
            error = "JSON nesting depth exceeds 512";
            return false;
        }
        if (pos_ >= limit_) {
            error = "unexpected end of JSON input";
            return false;
        }
        const char c = s_[pos_];
        if (c == '{')
            return skip_object(depth + 1, error);
        if (c == '[')
            return skip_array(depth + 1, error);
        if (c == '"')
            return scan_string(nullptr, error);
        if (c == 't' && limit_ - pos_ >= 4 && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            return true;
        }
        if (c == 'f' && limit_ - pos_ >= 5 && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            return true;
        }
        if (c == 'n' && limit_ - pos_ >= 4 && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            size_t st = 0;
            return scan_number(st, error);
        }
        error = std::string("unexpected character '") + c + "' in JSON";
        return false;
    }

    bool skip_array(int depth, std::string &error) {
        if (depth > kMaxJsonDepth) {
            error = "JSON nesting depth exceeds 512";
            return false;
        }
        ++pos_; // '['
        skip_ws_comments();
        if (unclosed_comment_) {
            error = "unterminated block comment";
            return false;
        }
        if (pos_ < limit_ && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < limit_) {
            if (!skip_value(depth, error))
                return false;
            skip_ws_comments();
            if (unclosed_comment_) {
                error = "unterminated block comment";
                return false;
            }
            if (pos_ < limit_ && s_[pos_] == ',') {
                ++pos_;
                skip_ws_comments();
                if (unclosed_comment_) {
                    error = "unterminated block comment";
                    return false;
                }
                if (pos_ < limit_ && s_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                continue;
            }
            if (pos_ < limit_ && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            error = "expected ',' or ']' in JSON array";
            return false;
        }
        error = "unterminated JSON array";
        return false;
    }

    bool skip_object(int depth, std::string &error) {
        if (depth > kMaxJsonDepth) {
            error = "JSON nesting depth exceeds 512";
            return false;
        }
        ++pos_; // '{'
        skip_ws_comments();
        if (unclosed_comment_) {
            error = "unterminated block comment";
            return false;
        }
        if (pos_ < limit_ && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < limit_) {
            if (!scan_string(nullptr, error))
                return false;
            skip_ws_comments();
            if (unclosed_comment_) {
                error = "unterminated block comment";
                return false;
            }
            if (pos_ >= limit_ || s_[pos_] != ':') {
                error = "expected ':' after JSON object key";
                return false;
            }
            ++pos_;
            if (!skip_value(depth, error))
                return false;
            skip_ws_comments();
            if (unclosed_comment_) {
                error = "unterminated block comment";
                return false;
            }
            if (pos_ < limit_ && s_[pos_] == ',') {
                ++pos_;
                skip_ws_comments();
                if (unclosed_comment_) {
                    error = "unterminated block comment";
                    return false;
                }
                if (pos_ < limit_ && s_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                continue;
            }
            if (pos_ < limit_ && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            error = "expected ',' or '}' in JSON object";
            return false;
        }
        error = "unterminated JSON object";
        return false;
    }

    // Captures spans only for MCP-relevant containers (root -> mcpServers/mcp/servers
    // -> entries / mcp.servers -> entries) and skips all unrelated subtrees in O(N)
    // time with zero heap allocations.
    // capture_mode:
    //   1 = root object (capture container children for mcpServers/mcp/servers)
    //   2 = standard container (mcpServers / servers / mcp.servers): record direct member spans only
    //   3 = OpenCode "mcp" container: record direct members AND child key spans for sub-objects
    //   4 = direct child of OpenCode "mcp": record key names only (to detect legacy servers)
    bool parse_object_spans(JsonObject &obj, int depth, int capture_mode, std::string &error) {
        if (depth > kMaxJsonDepth) {
            error = "JSON nesting depth exceeds 512";
            return false;
        }
        obj.open_brace = pos_;
        ++pos_; // '{'
        skip_ws_comments();
        if (unclosed_comment_) {
            error = "unterminated block comment";
            return false;
        }
        if (pos_ < limit_ && s_[pos_] == '}') {
            obj.close_brace = pos_;
            ++pos_;
            return true;
        }
        while (pos_ < limit_) {
            JsonMember m;
            m.key_start = pos_;
            if (!scan_string(&m.key, error))
                return false;
            m.key_end = pos_;
            skip_ws_comments();
            if (unclosed_comment_) {
                error = "unterminated block comment";
                return false;
            }
            if (pos_ >= limit_ || s_[pos_] != ':') {
                error = "expected ':' after JSON object key '" + m.key + "'";
                return false;
            }
            ++pos_;
            skip_ws_comments();
            if (unclosed_comment_) {
                error = "unterminated block comment";
                return false;
            }
            m.value_start = pos_;
            if (pos_ < limit_ && s_[pos_] == '{') {
                m.is_object = true;
                int child_mode = 0;
                if (capture_mode == 1) {
                    if (m.key == "mcp")
                        child_mode = 3;
                    else if (m.key == "mcpServers" || m.key == "servers")
                        child_mode = 2;
                } else if (capture_mode == 3) {
                    child_mode = (m.key == "servers") ? 2 : 4;
                }
                if (child_mode != 0) {
                    JsonObject child_obj;
                    if (!parse_object_spans(child_obj, depth + 1, child_mode, error))
                        return false;
                    m.obj_open = child_obj.open_brace;
                    m.obj_close = child_obj.close_brace;
                    m.children = std::move(child_obj.members);
                } else {
                    if (!skip_object(depth + 1, error))
                        return false;
                }
            } else {
                if (!skip_value(depth, error))
                    return false;
            }
            m.value_end = pos_;
            skip_ws_comments();
            if (unclosed_comment_) {
                error = "unterminated block comment";
                return false;
            }
            if (pos_ < limit_ && s_[pos_] == ',') {
                m.trailing_comma = pos_;
                ++pos_;
                obj.members.push_back(std::move(m));
                skip_ws_comments();
                if (unclosed_comment_) {
                    error = "unterminated block comment";
                    return false;
                }
                if (pos_ < limit_ && s_[pos_] == '}') {
                    obj.close_brace = pos_;
                    ++pos_;
                    return true;
                }
                continue;
            }
            obj.members.push_back(std::move(m));
            if (pos_ < limit_ && s_[pos_] == '}') {
                obj.close_brace = pos_;
                ++pos_;
                return true;
            }
            error = "expected ',' or '}' in JSON object";
            return false;
        }
        error = "unterminated JSON object";
        return false;
    }

    // Materializes a small value slice into nlohmann::json (move-only, zero copies).
    bool parse_json_value(json &val, int depth, std::string &error) {
        skip_ws_comments();
        if (unclosed_comment_) {
            error = "unterminated block comment";
            return false;
        }
        if (depth > kMaxJsonDepth) {
            error = "JSON nesting depth exceeds 512";
            return false;
        }
        if (pos_ >= limit_) {
            error = "unexpected end of JSON input";
            return false;
        }
        const char c = s_[pos_];
        if (c == '{') {
            ++pos_;
            val = json::object();
            skip_ws_comments();
            if (unclosed_comment_) {
                error = "unterminated block comment";
                return false;
            }
            if (pos_ < limit_ && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            while (pos_ < limit_) {
                std::string k;
                if (!scan_string(&k, error))
                    return false;
                skip_ws_comments();
                if (pos_ >= limit_ || s_[pos_] != ':') {
                    error = "expected ':' after JSON object key";
                    return false;
                }
                ++pos_;
                json child;
                if (!parse_json_value(child, depth + 1, error))
                    return false;
                val[std::move(k)] = std::move(child);
                skip_ws_comments();
                if (pos_ < limit_ && s_[pos_] == ',') {
                    ++pos_;
                    skip_ws_comments();
                    if (pos_ < limit_ && s_[pos_] == '}') {
                        ++pos_;
                        return true;
                    }
                    continue;
                }
                if (pos_ < limit_ && s_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                error = "expected ',' or '}' in JSON object";
                return false;
            }
            error = "unterminated JSON object";
            return false;
        }
        if (c == '[') {
            ++pos_;
            val = json::array();
            skip_ws_comments();
            if (pos_ < limit_ && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (pos_ < limit_) {
                json elem;
                if (!parse_json_value(elem, depth + 1, error))
                    return false;
                val.push_back(std::move(elem));
                skip_ws_comments();
                if (pos_ < limit_ && s_[pos_] == ',') {
                    ++pos_;
                    skip_ws_comments();
                    if (pos_ < limit_ && s_[pos_] == ']') {
                        ++pos_;
                        return true;
                    }
                    continue;
                }
                if (pos_ < limit_ && s_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                error = "expected ',' or ']' in JSON array";
                return false;
            }
            error = "unterminated JSON array";
            return false;
        }
        if (c == '"') {
            std::string str;
            if (!scan_string(&str, error))
                return false;
            val = std::move(str);
            return true;
        }
        if (c == 't' && limit_ - pos_ >= 4 && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            val = true;
            return true;
        }
        if (c == 'f' && limit_ - pos_ >= 5 && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            val = false;
            return true;
        }
        if (c == 'n' && limit_ - pos_ >= 4 && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            val = nullptr;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            size_t st = 0;
            if (!scan_number(st, error))
                return false;
            val = json::parse(s_.substr(st, pos_ - st), nullptr, false);
            if (val.is_discarded()) {
                error = "invalid JSON number";
                return false;
            }
            return true;
        }
        error = std::string("unexpected character '") + c + "' in JSON";
        return false;
    }

    const std::string &s_;
    size_t pos_ = 0;
    size_t limit_ = s_.size();
    bool unclosed_comment_ = false;
};

// Finds a member by key in `members`; sets `duplicate = true` if >1 matches.
const JsonMember *find_member(const std::vector<JsonMember> &members, const std::string &key, bool &duplicate) {
    const JsonMember *found = nullptr;
    duplicate = false;
    for (const auto &m : members) {
        if (m.key == key) {
            if (found)
                duplicate = true;
            else
                found = &m;
        }
    }
    return found;
}

std::string line_indent_at(const std::string &s, size_t offset) {
    size_t ls = offset;
    while (ls > 0 && s[ls - 1] != '\n')
        --ls;
    std::string ind;
    while (ls < offset && (s[ls] == ' ' || s[ls] == '\t')) {
        ind += s[ls];
        ++ls;
    }
    return ind;
}

std::string format_indented_json(const json &val, const std::string &base_indent, const std::string &step_indent,
                                 const std::string &eol) {
    const std::string raw = val.dump(2);
    if (base_indent.empty() && step_indent == "  " && eol == "\n")
        return raw;
    // Re-indent lines cleanly so tab or custom indent spaces and dominant EOL match surrounding file.
    std::istringstream in(raw);
    std::string line;
    std::string out;
    bool first = true;
    while (std::getline(in, line)) {
        if (!first) {
            out += eol;
            out += base_indent;
        }
        if (step_indent != "  ") {
            size_t spaces = 0;
            while (spaces < line.size() && line[spaces] == ' ')
                ++spaces;
            const size_t levels = spaces / 2;
            for (size_t i = 0; i < levels; ++i)
                out += step_indent;
            out += line.substr(levels * 2);
        } else {
            out += line;
        }
        first = false;
    }
    return out;
}

std::string detect_step_indent(const std::string &s, const std::vector<JsonMember> &members,
                               const std::string &parent_indent) {
    if (!members.empty()) {
        const std::string child_indent = line_indent_at(s, members.front().key_start);
        if (child_indent.size() > parent_indent.size() && child_indent.rfind(parent_indent, 0) == 0)
            return child_indent.substr(parent_indent.size());
    }
    return "  ";
}

json make_managed_json_entry(const std::string &command, skills::McpSchema schema) {
    if (schema == skills::McpSchema::OpenCodeJson) {
        return json{{"type", "local"}, {"command", json::array({command, "mcp"})}};
    }
    return json{{"command", command}, {"args", json::array({"mcp"})}};
}

bool has_non_ws(const std::string &s, size_t start, size_t end) {
    for (size_t i = start; i < end && i < s.size(); ++i) {
        if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n')
            return true;
    }
    return false;
}

// Inserts a new `"key": <val>` member into an object span `[open_brace, close_brace]`.
std::string splice_insert_member(const std::string &s, size_t open_brace, size_t close_brace,
                                 const std::vector<JsonMember> &members, const std::string &key, const json &val,
                                 const std::string &eol) {
    const std::string parent_indent = line_indent_at(s, close_brace);
    const std::string step = detect_step_indent(s, members, parent_indent);
    const std::string member_indent =
        members.empty() ? (parent_indent + step) : line_indent_at(s, members.front().key_start);
    const std::string formatted_val = format_indented_json(val, member_indent, step, eol);
    const std::string key_json = json(key).dump();

    if (members.empty()) {
        if (!has_non_ws(s, open_brace + 1, close_brace)) {
            std::string replacement =
                "{" + eol + member_indent + key_json + ": " + formatted_val + eol + parent_indent + "}";
            return s.substr(0, open_brace) + replacement + s.substr(close_brace + 1);
        }
        // Preserve comments (e.g. commented-out servers) inside an otherwise-empty object!
        size_t insert_pos = close_brace;
        while (insert_pos > open_brace + 1 && (s[insert_pos - 1] == ' ' || s[insert_pos - 1] == '\t'))
            --insert_pos;
        const bool brace_on_own_line = (insert_pos > open_brace + 1 && s[insert_pos - 1] == '\n');
        std::string snippet = brace_on_own_line
                                  ? (member_indent + key_json + ": " + formatted_val + eol)
                                  : (eol + member_indent + key_json + ": " + formatted_val + eol + parent_indent);
        std::string out = s;
        out.insert(insert_pos, snippet);
        return out;
    }

    const JsonMember &last = members.back();
    std::string out = s;
    size_t insert_pos = close_brace;
    // Walk back over horizontal whitespace on the closing brace line so we insert
    // cleanly on a new line before `parent_indent + "}"`.
    while (insert_pos > last.value_end && (out[insert_pos - 1] == ' ' || out[insert_pos - 1] == '\t'))
        --insert_pos;
    // If closing brace is on the same line as last value (inline object), keep newline tidy.
    const bool brace_on_own_line = (insert_pos > 0 && out[insert_pos - 1] == '\n');

    size_t delta = 0;
    if (!last.trailing_comma) {
        // Place comma immediately after last.value_end, BEFORE any trailing // comment!
        out.insert(last.value_end, ",");
        delta = 1;
    }
    insert_pos += delta;

    std::string snippet;
    if (brace_on_own_line) {
        snippet = member_indent + key_json + ": " + formatted_val + eol;
    } else {
        snippet = eol + member_indent + key_json + ": " + formatted_val + eol + parent_indent;
    }
    out.insert(insert_pos, snippet);
    return out;
}

// Removes member at `index` from an object span `[open_brace, close_brace]`,
// preserving surrounding comments (including commented-out servers inside the
// object and trailing `//` comments on the preceding member).
std::string splice_remove_member(const std::string &s, size_t open_brace, size_t close_brace,
                                 const std::vector<JsonMember> &members, size_t index) {
    const JsonMember &m = members[index];
    const size_t m_end_token = m.trailing_comma ? (*m.trailing_comma + 1) : m.value_end;

    auto line_start = [&](size_t pos) {
        while (pos > 0 && s[pos - 1] != '\n')
            --pos;
        return pos;
    };
    auto line_end_before_nl = [&](size_t pos) {
        while (pos < s.size() && s[pos] != '\n' && s[pos] != '\r')
            ++pos;
        return pos;
    };
    auto line_end_after = [&](size_t pos) {
        pos = line_end_before_nl(pos);
        if (pos < s.size() && s[pos] == '\r')
            ++pos;
        if (pos < s.size() && s[pos] == '\n')
            ++pos;
        return pos;
    };

    const size_t m_ls = line_start(m.key_start);
    const size_t m_le_nl = line_end_before_nl(m_end_token);
    const size_t m_le = line_end_after(m_end_token);
    const bool own_line_start = (m_ls < m.key_start || m_ls == 0) &&
                                s.find_first_not_of(" \t", m_ls) == m.key_start;
    const bool trailing_same_line_comment = has_non_ws(s, m_end_token, std::min(m_le_nl, close_brace));

    if (members.size() == 1) {
        if (!has_non_ws(s, open_brace + 1, m.key_start) && !has_non_ws(s, m_end_token, close_brace)) {
            return s.substr(0, open_brace) + "{}" + s.substr(close_brace + 1);
        }
        // Preserve comments inside the object (e.g. commented-out servers).
        const size_t cut_start = own_line_start ? m_ls : m.key_start;
        const size_t cut_end = (own_line_start && !trailing_same_line_comment && m_le <= close_brace) ? m_le : m_end_token;
        return s.substr(0, cut_start) + s.substr(cut_end);
    }

    if (index + 1 < members.size()) {
        // Not last: remove this member and its trailing comma.
        if (own_line_start && !trailing_same_line_comment && m_le <= members[index + 1].key_start) {
            return s.substr(0, m_ls) + s.substr(m_le);
        }
        size_t next_non_ws = m_end_token;
        while (next_non_ws < members[index + 1].key_start && (s[next_non_ws] == ' ' || s[next_non_ws] == '\t'))
            ++next_non_ws;
        return s.substr(0, m.key_start) + s.substr(next_non_ws);
    }

    // Last member (index > 0): remove previous member's trailing comma (without
    // deleting any `// comment` after that comma!), and remove this member.
    const JsonMember &prev = members[index - 1];
    std::string out = s;
    const size_t cut_start = own_line_start ? m_ls : m.key_start;
    const size_t cut_end =
        (own_line_start && !trailing_same_line_comment && m_le <= close_brace) ? m_le : m_end_token;
    out.erase(cut_start, cut_end - cut_start);
    if (prev.trailing_comma) {
        out.erase(*prev.trailing_comma, 1);
    }
    return out;
}

struct JsonProbeOutcome {
    bool parse_error = false;
    std::string parse_message;
    bool is_empty = false;
    bool uses_opencode_legacy = false;
    ClassifiedEntry entry;
};

std::string root_container_key(skills::McpSchema schema) {
    if (schema == skills::McpSchema::OpenCodeJson)
        return "mcp";
    if (schema == skills::McpSchema::VsCodeServersJson)
        return "servers";
    return "mcpServers";
}

JsonProbeOutcome probe_json_text(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw,
                                 skills::McpSchema schema) {
    JsonProbeOutcome out;
    std::string bom;
    const std::string text = strip_bom(raw, bom);

    JsoncParser parser(text);
    JsonObject root;
    if (!parser.parse_root(root, out.is_empty, out.parse_message)) {
        out.parse_error = true;
        return out;
    }
    if (out.is_empty)
        return out;

    const std::string ckey = root_container_key(schema);
    bool dup = false;
    const JsonMember *container = find_member(root.members, ckey, dup);
    if (dup) {
        out.parse_error = true;
        out.parse_message = "duplicate '" + ckey + "' key in JSON config";
        return out;
    }
    if (!container)
        return out;
    if (!container->is_object) {
        out.parse_error = true;
        out.parse_message = "'" + ckey + "' must be a JSON object";
        return out;
    }

    auto classify_member = [&](const JsonMember &m) -> ClassifiedEntry {
        json val;
        std::string err;
        if (!parser.parse_value_slice(m.value_start, m.value_end, val, err))
            return ClassifiedEntry{};
        return classify_json_entry(ctx, effective_scope, val, schema);
    };

    if (schema == skills::McpSchema::OpenCodeJson) {
        // OpenCode v2 uses mcp.servers.<name>; legacy v1 uses mcp.<name>.
        bool dup_servers = false;
        const JsonMember *servers = find_member(container->children, "servers", dup_servers);
        if (dup_servers) {
            out.parse_error = true;
            out.parse_message = "duplicate 'mcp.servers' key in OpenCode config";
            return out;
        }
        bool dup_legacy = false;
        const JsonMember *legacy_entry = find_member(container->children, kServerName, dup_legacy);
        if (dup_legacy) {
            out.parse_error = true;
            out.parse_message = std::string("duplicate 'mcp.") + kServerName + "' key in OpenCode config";
            return out;
        }
        if (servers) {
            if (!servers->is_object) {
                out.parse_error = true;
                out.parse_message = "'mcp.servers' must be a JSON object";
                return out;
            }
            bool dup_srv = false;
            const JsonMember *v2_entry = find_member(servers->children, kServerName, dup_srv);
            if (dup_srv) {
                out.parse_error = true;
                out.parse_message = std::string("duplicate 'mcp.servers.") + kServerName + "' key in OpenCode config";
                return out;
            }
            if (v2_entry) {
                out.entry = classify_member(*v2_entry);
                return out;
            }
        }
        if (legacy_entry) {
            out.uses_opencode_legacy = true;
            out.entry = classify_member(*legacy_entry);
        }
        return out;
    }

    bool dup_srv = false;
    const JsonMember *srv = find_member(container->children, kServerName, dup_srv);
    if (dup_srv) {
        out.parse_error = true;
        out.parse_message = std::string("duplicate '") + kServerName + "' key under '" + ckey + "'";
        return out;
    }
    if (srv)
        out.entry = classify_member(*srv);
    return out;
}

bool has_legacy_opencode_servers(const std::vector<JsonMember> &children) {
    for (const auto &c : children) {
        if (c.key == "servers" || !c.is_object)
            continue;
        for (const auto &k : c.children) {
            if (k.key == "type" || k.key == "command" || k.key == "url")
                return true;
        }
    }
    return false;
}

std::string edit_json_upsert(const std::string &raw, skills::McpSchema schema, const std::string &command) {
    std::string bom;
    const std::string text = strip_bom(raw, bom);
    const std::string eol = dominant_eol(text);

    // Splice directly on `text` so untouched lines keep their exact original EOL
    // even in mixed LF/CRLF files, while newly inserted lines use `eol`.
    JsoncParser parser(text);
    JsonObject root;
    bool is_empty = false;
    std::string parse_err;
    if (!parser.parse_root(root, is_empty, parse_err))
        throw McpConfigError("cannot edit malformed JSON: " + parse_err);

    const json entry_val = make_managed_json_entry(command, schema);
    std::string updated;

    if (is_empty) {
        json doc = json::object();
        if (schema == skills::McpSchema::OpenCodeJson) {
            doc["mcp"] = json{{"servers", json{{kServerName, entry_val}}}};
        } else {
            doc[root_container_key(schema)] = json{{kServerName, entry_val}};
        }
        const std::string dumped = with_eol(doc.dump(2) + "\n", eol);
        // Preserve comment-only files (e.g. commented-out servers) ahead of the new root object!
        if (has_non_ws(text, 0, text.size())) {
            updated = text;
            if (!updated.empty() && updated.back() != '\n')
                updated += eol;
            updated += dumped;
        } else {
            updated = dumped;
        }
    } else if (schema == skills::McpSchema::OpenCodeJson) {
        bool dup = false;
        const JsonMember *mcp = find_member(root.members, "mcp", dup);
        if (!mcp) {
            json mcp_val = json{{"servers", json{{kServerName, entry_val}}}};
            updated = splice_insert_member(text, root.open_brace, root.close_brace, root.members, "mcp", mcp_val, eol);
        } else {
            bool dup_s = false;
            const JsonMember *servers = find_member(mcp->children, "servers", dup_s);
            bool dup_l = false;
            const JsonMember *legacy = find_member(mcp->children, kServerName, dup_l);
            const JsonMember *v2_existing = nullptr;
            if (servers) {
                bool dup_e = false;
                v2_existing = find_member(servers->children, kServerName, dup_e);
            }
            if (v2_existing) {
                const std::string ind = line_indent_at(text, v2_existing->key_start);
                const std::string step =
                    detect_step_indent(text, servers->children, line_indent_at(text, servers->obj_close));
                updated = text.substr(0, v2_existing->value_start) +
                          format_indented_json(entry_val, ind, step, eol) + text.substr(v2_existing->value_end);
            } else if (legacy) {
                const std::string ind = line_indent_at(text, legacy->key_start);
                const std::string step =
                    detect_step_indent(text, mcp->children, line_indent_at(text, mcp->obj_close));
                updated = text.substr(0, legacy->value_start) + format_indented_json(entry_val, ind, step, eol) +
                          text.substr(legacy->value_end);
            } else if (servers) {
                updated = splice_insert_member(text, servers->obj_open, servers->obj_close, servers->children,
                                               kServerName, entry_val, eol);
            } else if (has_legacy_opencode_servers(mcp->children)) {
                // Legacy OpenCode v1 layout has server objects directly under "mcp"
                // without a "servers" container. Inserting a "servers" sibling would
                // break OpenCode validation, so insert godot-xo directly under "mcp".
                updated = splice_insert_member(text, mcp->obj_open, mcp->obj_close, mcp->children, kServerName,
                                               entry_val, eol);
            } else {
                json servers_val = json{{kServerName, entry_val}};
                updated = splice_insert_member(text, mcp->obj_open, mcp->obj_close, mcp->children, "servers",
                                               servers_val, eol);
            }
        }
    } else {
        const std::string ckey = root_container_key(schema);
        bool dup = false;
        const JsonMember *container = find_member(root.members, ckey, dup);
        if (!container) {
            json cval = json{{kServerName, entry_val}};
            updated = splice_insert_member(text, root.open_brace, root.close_brace, root.members, ckey, cval, eol);
        } else {
            bool dup_e = false;
            const JsonMember *existing = find_member(container->children, kServerName, dup_e);
            if (existing) {
                const std::string ind = line_indent_at(text, existing->key_start);
                const std::string step =
                    detect_step_indent(text, container->children, line_indent_at(text, container->obj_close));
                updated = text.substr(0, existing->value_start) + format_indented_json(entry_val, ind, step, eol) +
                          text.substr(existing->value_end);
            } else {
                updated = splice_insert_member(text, container->obj_open, container->obj_close, container->children,
                                               kServerName, entry_val, eol);
            }
        }
    }

    // Defensive round-trip verification before touching disk.
    JsoncParser verify(updated);
    JsonObject verify_root;
    bool verify_empty = false;
    std::string verify_err;
    if (!verify.parse_root(verify_root, verify_empty, verify_err) || verify_empty)
        throw McpConfigError("internal JSON splice verification failed: " + verify_err);

    return bom + updated;
}

std::string edit_json_remove(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw,
                             skills::McpSchema schema) {
    std::string bom;
    const std::string text = strip_bom(raw, bom);

    auto remove_one_pass = [&](const std::string &src, bool prefer_v2_servers) -> std::optional<std::string> {
        JsoncParser parser(src);
        JsonObject root;
        bool is_empty = false;
        std::string parse_err;
        if (!parser.parse_root(root, is_empty, parse_err) || is_empty)
            return std::nullopt;

        bool dup = false;
        const std::string ckey = root_container_key(schema);
        const JsonMember *container = find_member(root.members, ckey, dup);
        if (!container || dup || !container->is_object)
            return std::nullopt;

        auto remove_managed = [&](size_t open_b, size_t close_b,
                                  const std::vector<JsonMember> &children) -> std::optional<std::string> {
            for (size_t i = 0; i < children.size(); ++i) {
                if (children[i].key == kServerName) {
                    json val;
                    std::string err;
                    if (!parser.parse_value_slice(children[i].value_start, children[i].value_end, val, err))
                        return std::nullopt;
                    if (!classify_json_entry(ctx, effective_scope, val, schema).managed)
                        return std::nullopt;
                    return splice_remove_member(src, open_b, close_b, children, i);
                }
            }
            return std::nullopt;
        };

        if (schema == skills::McpSchema::OpenCodeJson) {
            if (prefer_v2_servers) {
                bool dup_s = false;
                const JsonMember *servers = find_member(container->children, "servers", dup_s);
                if (servers && !dup_s && servers->is_object) {
                    if (auto res = remove_managed(servers->obj_open, servers->obj_close, servers->children))
                        return res;
                }
            }
            return remove_managed(container->obj_open, container->obj_close, container->children);
        }
        return remove_managed(container->obj_open, container->obj_close, container->children);
    };

    std::string updated = text;
    if (schema == skills::McpSchema::OpenCodeJson) {
        // Remove managed v2 mcp.servers.godot-xo AND any managed legacy mcp.godot-xo
        // so unregister never leaves a stale legacy entry active.
        if (auto pass1 = remove_one_pass(updated, true))
            updated = *pass1;
        if (auto pass2 = remove_one_pass(updated, false))
            updated = *pass2;
    } else {
        if (auto pass1 = remove_one_pass(updated, false))
            updated = *pass1;
    }

    JsoncParser verify(updated);
    JsonObject verify_root;
    bool verify_empty = false;
    std::string verify_err;
    if (!verify.parse_root(verify_root, verify_empty, verify_err))
        throw McpConfigError("internal JSON removal verification failed: " + verify_err);

    return bom + updated;
}

// ---------------------------------------------------------------------------
// Surgical TOML Parser & Editor (Codex config.toml: [mcp_servers.godot-xo])

std::string trim_ws(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r'))
        ++a;
    size_t b = sv.size();
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r'))
        --b;
    return std::string(sv.substr(a, b - a));
}

std::string strip_toml_comment(const std::string &line) {
    bool in_double = false;
    bool in_single = false;
    bool in_ml_double = false;
    bool in_ml_single = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_ml_double) {
            if (c == '\\' && i + 1 < line.size()) {
                ++i;
            } else if (c == '"' && i + 2 < line.size() && line[i + 1] == '"' && line[i + 2] == '"') {
                size_t run = 3;
                while (run < 5 && i + run < line.size() && line[i + run] == '"')
                    ++run;
                i += run - 1;
                in_ml_double = false;
            }
        } else if (in_ml_single) {
            if (c == '\'' && i + 2 < line.size() && line[i + 1] == '\'' && line[i + 2] == '\'') {
                size_t run = 3;
                while (run < 5 && i + run < line.size() && line[i + run] == '\'')
                    ++run;
                i += run - 1;
                in_ml_single = false;
            }
        } else if (in_double) {
            if (c == '\\' && i + 1 < line.size()) {
                ++i;
            } else if (c == '"') {
                in_double = false;
            }
        } else if (in_single) {
            if (c == '\'')
                in_single = false;
        } else {
            if (c == '"' && i + 2 < line.size() && line[i + 1] == '"' && line[i + 2] == '"') {
                in_ml_double = true;
                i += 2;
            } else if (c == '\'' && i + 2 < line.size() && line[i + 1] == '\'' && line[i + 2] == '\'') {
                in_ml_single = true;
                i += 2;
            } else if (c == '"') {
                in_double = true;
            } else if (c == '\'') {
                in_single = true;
            } else if (c == '#') {
                return line.substr(0, i);
            }
        }
    }
    return line;
}

std::vector<std::string> split_toml_key_parts(const std::string &raw, bool &ok) {
    std::vector<std::string> parts;
    ok = true;
    size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t'))
            ++i;
        if (i >= raw.size())
            break;
        std::string part;
        if (raw[i] == '"' || raw[i] == '\'') {
            const char q = raw[i++];
            bool closed = false;
            while (i < raw.size()) {
                if (q == '"' && raw[i] == '\\' && i + 1 < raw.size()) {
                    ++i;
                    if (raw[i] == 'n')
                        part += '\n';
                    else if (raw[i] == 't')
                        part += '\t';
                    else
                        part += raw[i];
                    ++i;
                } else if (raw[i] == q) {
                    ++i;
                    closed = true;
                    break;
                } else {
                    part += raw[i++];
                }
            }
            if (!closed) {
                ok = false;
                return {};
            }
        } else {
            const size_t start = i;
            while (i < raw.size() && raw[i] != '.' && raw[i] != ' ' && raw[i] != '\t')
                ++i;
            part = raw.substr(start, i - start);
        }
        parts.push_back(std::move(part));
        while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t'))
            ++i;
        if (i < raw.size()) {
            if (raw[i] != '.') {
                ok = false;
                return {};
            }
            ++i;
        }
    }
    return parts;
}

bool parse_toml_string_literal(const std::string &raw, std::string &out) {
    const std::string s = trim_ws(raw);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        json parsed = json::parse(s, nullptr, false);
        if (!parsed.is_string())
            return false;
        out = parsed.get<std::string>();
        return true;
    }
    if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
        out = s.substr(1, s.size() - 2);
        return true;
    }
    return false;
}

bool parse_toml_string_array(const std::string &raw, std::vector<std::string> &out) {
    out.clear();
    const std::string s = trim_ws(raw);
    if (s.size() < 2 || s.front() != '[' || s.back() != ']')
        return false;
    size_t i = 1;
    const size_t end = s.size() - 1;
    while (i < end) {
        while (i < end && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
            ++i;
        if (i >= end)
            break;
        if (s[i] == '#') {
            while (i < end && s[i] != '\n')
                ++i;
            continue;
        }
        if (s[i] != '"' && s[i] != '\'')
            return false;
        const char q = s[i];
        const size_t start = i++;
        bool closed = false;
        while (i < end) {
            if (q == '"' && s[i] == '\\' && i + 1 < end) {
                i += 2;
                continue;
            }
            if (s[i] == q) {
                ++i;
                closed = true;
                break;
            }
            ++i;
        }
        if (!closed)
            return false;
        std::string item;
        if (!parse_toml_string_literal(s.substr(start, i - start), item))
            return false;
        out.push_back(std::move(item));
        while (i < end && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
            ++i;
        if (i < end && s[i] == '#') {
            while (i < end && s[i] != '\n')
                ++i;
            while (i < end && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
                ++i;
        }
        if (i < end) {
            if (s[i] != ',')
                return false;
            ++i;
        }
    }
    return true;
}

std::string escape_toml_basic_string(const std::string &s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
            break;
        }
    }
    out += "\"";
    return out;
}

struct TomlProbeOutcome {
    bool parse_error = false;
    std::string parse_message;
    bool found = false;
    size_t header_line = 0;
    size_t last_kv_line = 0;
    ClassifiedEntry entry;
};

std::vector<std::string> split_lines_lf(const std::string &text) {
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            std::string l = text.substr(pos);
            if (!l.empty() && l.back() == '\r')
                l.pop_back();
            if (!l.empty() || !lines.empty())
                lines.push_back(std::move(l));
            break;
        }
        std::string l = text.substr(pos, nl - pos);
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        lines.push_back(std::move(l));
        pos = nl + 1;
        if (pos == text.size())
            break;
    }
    return lines;
}

size_t find_toml_equals(const std::string &line) {
    bool in_double = false;
    bool in_single = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_double) {
            if (c == '\\' && i + 1 < line.size()) {
                ++i;
            } else if (c == '"') {
                in_double = false;
            }
        } else if (in_single) {
            if (c == '\'')
                in_single = false;
        } else {
            if (c == '"') {
                in_double = true;
            } else if (c == '\'') {
                in_single = true;
            } else if (c == '#') {
                break;
            } else if (c == '=') {
                return i;
            }
        }
    }
    return std::string::npos;
}

struct RawLine {
    std::string content;
    std::string eol;
};

std::vector<RawLine> split_lines_raw(const std::string &text) {
    std::vector<RawLine> lines;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            std::string l = text.substr(pos);
            std::string eol;
            if (!l.empty() && l.back() == '\r') {
                l.pop_back();
                eol = "\r";
            }
            lines.push_back(RawLine{std::move(l), std::move(eol)});
            break;
        }
        std::string l = text.substr(pos, nl - pos);
        std::string eol = "\n";
        if (!l.empty() && l.back() == '\r') {
            l.pop_back();
            eol = "\r\n";
        }
        lines.push_back(RawLine{std::move(l), std::move(eol)});
        pos = nl + 1;
    }
    return lines;
}

std::string join_raw_lines(const std::vector<RawLine> &lines) {
    std::string out;
    for (const auto &l : lines) {
        out += l.content;
        out += l.eol;
    }
    return out;
}

TomlProbeOutcome probe_toml_text(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw) {
    TomlProbeOutcome out;
    std::string bom;
    const std::string text = strip_bom(raw, bom);
    const auto lines = split_lines_lf(text);

    auto find_closing_triple = [](const std::string &s, size_t start, char q) -> std::optional<size_t> {
        for (size_t k = start; k < s.size(); ++k) {
            if (q == '"' && s[k] == '\\' && k + 1 < s.size()) {
                ++k;
                continue;
            }
            if (s[k] == q && k + 2 < s.size() && s[k + 1] == q && s[k + 2] == q) {
                size_t run = 3;
                while (run < 5 && k + run < s.size() && s[k + run] == q)
                    ++run;
                return k + run;
            }
        }
        return std::nullopt;
    };

    std::vector<std::string> current_table;
    bool in_target = false;
    bool in_target_subtable = false;
    bool target_has_subtable = false;
    std::map<std::string, std::string> target_kv;

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string clean = trim_ws(strip_toml_comment(lines[i]));
        if (clean.empty())
            continue;

        // Table header: [section] or [[array]]
        if (clean.front() == '[') {
            const bool is_array_table = clean.size() >= 4 && clean[1] == '[' && clean.back() == ']' &&
                                        clean[clean.size() - 2] == ']';
            const bool is_table = !is_array_table && clean.size() >= 2 && clean.back() == ']';
            if (!is_array_table && !is_table) {
                out.parse_error = true;
                out.parse_message = "malformed TOML table header on line " + std::to_string(i + 1);
                return out;
            }
            const std::string inner =
                is_array_table ? trim_ws(clean.substr(2, clean.size() - 4)) : trim_ws(clean.substr(1, clean.size() - 2));
            bool ok = false;
            current_table = split_toml_key_parts(inner, ok);
            if (!ok || current_table.empty()) {
                out.parse_error = true;
                out.parse_message = "invalid TOML table path on line " + std::to_string(i + 1);
                return out;
            }
            if (is_array_table && current_table[0] == "mcp_servers") {
                out.parse_error = true;
                out.parse_message = "array-of-tables for mcp_servers is not supported for automatic editing";
                return out;
            }
            in_target = (current_table.size() == 2 && current_table[0] == "mcp_servers" &&
                         current_table[1] == kServerName);
            in_target_subtable = (current_table.size() >= 3 && current_table[0] == "mcp_servers" &&
                                  current_table[1] == kServerName);
            if (in_target) {
                if (out.found) {
                    out.parse_error = true;
                    out.parse_message = std::string("duplicate [mcp_servers.") + kServerName + "] table";
                    return out;
                }
                out.found = true;
                out.header_line = i;
                out.last_kv_line = i;
            } else if (in_target_subtable) {
                // Any child subtable (e.g. [mcp_servers.godot-xo.env]) marks the entry custom
                // so automatic updates or removals never overwrite or orphan it.
                target_has_subtable = true;
            }
            continue;
        }

        // Key = Value (scan for '=' outside quoted keys such as "a=b" = 1).
        const size_t eq = find_toml_equals(clean);
        if (eq == std::string::npos) {
            out.parse_error = true;
            out.parse_message = "invalid TOML syntax on line " + std::to_string(i + 1);
            return out;
        }
        bool key_ok = false;
        const auto key_parts = split_toml_key_parts(trim_ws(clean.substr(0, eq)), key_ok);
        if (!key_ok || key_parts.empty()) {
            out.parse_error = true;
            out.parse_message = "invalid TOML key on line " + std::to_string(i + 1);
            return out;
        }
        std::string rhs = trim_ws(clean.substr(eq + 1));

        // Consume multi-line basic ("""...""") and literal ('''...''') strings cleanly.
        const size_t raw_eq = find_toml_equals(lines[i]);
        const std::string raw_rhs = (raw_eq != std::string::npos) ? trim_ws(lines[i].substr(raw_eq + 1)) : "";
        if (raw_rhs.size() >= 3 &&
            ((raw_rhs[0] == '"' && raw_rhs[1] == '"' && raw_rhs[2] == '"') ||
             (raw_rhs[0] == '\'' && raw_rhs[1] == '\'' && raw_rhs[2] == '\''))) {
            const char q = raw_rhs[0];
            if (!find_closing_triple(raw_rhs, 3, q)) {
                bool closed = false;
                rhs = raw_rhs;
                while (i + 1 < lines.size()) {
                    ++i;
                    rhs += "\n" + lines[i];
                    if (find_closing_triple(lines[i], 0, q)) {
                        closed = true;
                        break;
                    }
                }
                if (!closed) {
                    out.parse_error = true;
                    out.parse_message = "unterminated TOML multi-line string near line " + std::to_string(i + 1);
                    return out;
                }
            }
        } else if (!rhs.empty() && (rhs.front() == '[' || rhs.front() == '{')) {
            // Consume multi-line [...] arrays and multi-line {...} inline tables (including
            // multi-line arrays nested inside inline tables) cleanly.
            struct DelimState {
                int brackets = 0;
                int braces = 0;
                bool in_ml_d = false;
                bool in_ml_s = false;
            };
            auto scan_delims = [](const std::string &str, DelimState &st) {
                bool in_d = false, in_s = false;
                for (size_t k = 0; k < str.size(); ++k) {
                    const char c = str[k];
                    if (st.in_ml_d) {
                        if (c == '\\' && k + 1 < str.size())
                            ++k;
                        else if (c == '"' && k + 2 < str.size() && str[k + 1] == '"' && str[k + 2] == '"') {
                            size_t run = 3;
                            while (run < 5 && k + run < str.size() && str[k + run] == '"')
                                ++run;
                            k += run - 1;
                            st.in_ml_d = false;
                        }
                    } else if (st.in_ml_s) {
                        if (c == '\'' && k + 2 < str.size() && str[k + 1] == '\'' && str[k + 2] == '\'') {
                            size_t run = 3;
                            while (run < 5 && k + run < str.size() && str[k + run] == '\'')
                                ++run;
                            k += run - 1;
                            st.in_ml_s = false;
                        }
                    } else if (in_d) {
                        if (c == '\\' && k + 1 < str.size())
                            ++k;
                        else if (c == '"')
                            in_d = false;
                    } else if (in_s) {
                        if (c == '\'')
                            in_s = false;
                    } else {
                        if (c == '"' && k + 2 < str.size() && str[k + 1] == '"' && str[k + 2] == '"') {
                            st.in_ml_d = true;
                            k += 2;
                        } else if (c == '\'' && k + 2 < str.size() && str[k + 1] == '\'' && str[k + 2] == '\'') {
                            st.in_ml_s = true;
                            k += 2;
                        } else if (c == '"') {
                            in_d = true;
                        } else if (c == '\'') {
                            in_s = true;
                        } else if (c == '#') {
                            break;
                        } else if (c == '[') {
                            ++st.brackets;
                        } else if (c == ']') {
                            --st.brackets;
                        } else if (c == '{') {
                            ++st.braces;
                        } else if (c == '}') {
                            --st.braces;
                        }
                    }
                }
            };
            DelimState st;
            scan_delims(raw_rhs, st);
            while ((st.brackets > 0 || st.braces > 0 || st.in_ml_d || st.in_ml_s) && i + 1 < lines.size()) {
                ++i;
                const bool was_ml = st.in_ml_d || st.in_ml_s;
                const std::string next_part = was_ml ? lines[i] : strip_toml_comment(lines[i]);
                rhs += "\n" + next_part;
                scan_delims(lines[i], st);
            }
            if (st.brackets != 0 || st.braces != 0 || st.in_ml_d || st.in_ml_s) {
                out.parse_error = true;
                out.parse_message = "unterminated TOML array or inline table starting near line " + std::to_string(i + 1);
                return out;
            }
        }

        // Detect unsupported dotted-key or inline-table forms for mcp_servers or mcp_servers.godot-xo.
        std::vector<std::string> full_path = current_table;
        full_path.insert(full_path.end(), key_parts.begin(), key_parts.end());
        if (full_path.size() == 1 && full_path[0] == "mcp_servers") {
            out.parse_error = true;
            out.parse_message = "inline table for mcp_servers is not supported for automatic editing";
            return out;
        }
        if (full_path.size() == 2 && full_path[0] == "mcp_servers" && full_path[1] == kServerName) {
            out.parse_error = true;
            out.parse_message = std::string("inline table for mcp_servers.") + kServerName +
                                " is not supported for automatic editing";
            return out;
        }
        if (!in_target && !in_target_subtable && full_path.size() >= 3 && full_path[0] == "mcp_servers" &&
            full_path[1] == kServerName) {
            out.parse_error = true;
            out.parse_message = std::string("dotted key for mcp_servers.") + kServerName +
                                " is not supported for automatic editing";
            return out;
        }

        if (in_target) {
            out.last_kv_line = i;
            if (key_parts.size() != 1) {
                // Dotted key inside [mcp_servers.godot-xo], e.g. env.FOO = "bar" -> custom.
                target_kv[trim_ws(clean.substr(0, eq))] = rhs;
            } else {
                if (target_kv.count(key_parts[0])) {
                    out.parse_error = true;
                    out.parse_message = "duplicate TOML key '" + key_parts[0] + "'";
                    return out;
                }
                target_kv[key_parts[0]] = rhs;
            }
        }
    }

    if (!out.found)
        return out;

    out.entry.found = true;
    std::string cmd;
    bool cmd_ok = target_kv.count("command") && parse_toml_string_literal(target_kv["command"], cmd);
    if (cmd_ok)
        out.entry.command = cmd;
    std::vector<std::string> args;
    bool args_ok = target_kv.count("args") && parse_toml_string_array(target_kv["args"], args);
    bool enabled = true;
    bool enabled_valid = true;
    if (target_kv.count("enabled")) {
        const std::string ev = trim_ws(target_kv["enabled"]);
        if (ev == "true")
            enabled = true;
        else if (ev == "false")
            enabled = false;
        else
            enabled_valid = false;
    }

    bool extra_keys = false;
    for (const auto &[k, _] : target_kv) {
        if (k != "command" && k != "args" && k != "enabled")
            extra_keys = true;
    }

    const bool exact_mcp = args_ok && args.size() == 1 && args[0] == "mcp";
    const auto bundled_plat = bundled_platform_of_command(out.entry.command);
    const bool foreign_bundled = bundled_plat.has_value() && *bundled_plat != host_cli_platform();
    const bool is_xo = is_xo_command(ctx, effective_scope, out.entry.command);
    out.entry.runnable = cmd_ok && enabled && is_xo && std::find(args.begin(), args.end(), "mcp") != args.end();
    out.entry.managed = cmd_ok && enabled_valid && enabled && is_xo && !foreign_bundled && exact_mcp && !extra_keys &&
                        !target_has_subtable;
    return out;
}

std::string format_toml_section(const std::string &command) {
    return std::string("[mcp_servers.") + kServerName + "]\ncommand = " + escape_toml_basic_string(command) +
           "\nargs = [\"mcp\"]";
}

std::string edit_toml_upsert(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw,
                             const std::string &command) {
    std::string bom;
    const std::string text = strip_bom(raw, bom);
    const std::string eol = dominant_eol(text);

    const TomlProbeOutcome probed = probe_toml_text(ctx, effective_scope, raw);
    if (probed.parse_error)
        throw McpConfigError("cannot edit malformed TOML: " + probed.parse_message);

    auto lines = split_lines_raw(text);
    std::vector<RawLine> replacement;
    for (auto &line : split_lines_lf(format_toml_section(command)))
        replacement.push_back(RawLine{std::move(line), eol});

    if (probed.found) {
        std::vector<RawLine> out;
        out.insert(out.end(), lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(probed.header_line));
        out.insert(out.end(), replacement.begin(), replacement.end());
        out.insert(out.end(), lines.begin() + static_cast<std::ptrdiff_t>(probed.last_kv_line + 1), lines.end());
        return bom + join_raw_lines(out);
    }

    if (!lines.empty()) {
        if (lines.back().eol.empty())
            lines.back().eol = eol;
        if (!trim_ws(lines.back().content).empty())
            lines.push_back(RawLine{"", eol});
    }
    lines.insert(lines.end(), replacement.begin(), replacement.end());
    return bom + join_raw_lines(lines);
}

std::string edit_toml_remove(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw) {
    std::string bom;
    const std::string text = strip_bom(raw, bom);

    const TomlProbeOutcome probed = probe_toml_text(ctx, effective_scope, raw);
    if (probed.parse_error || !probed.found)
        return raw;

    auto lines = split_lines_raw(text);
    size_t start = probed.header_line;
    size_t end = probed.last_kv_line + 1;
    // Drop one adjacent blank separator line so repeated add/remove stays clean,
    // without touching comments above the next table header.
    if (start > 0 && trim_ws(lines[start - 1].content).empty())
        --start;
    else if (end < lines.size() && trim_ws(lines[end].content).empty())
        ++end;

    std::vector<RawLine> out;
    out.insert(out.end(), lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(start));
    out.insert(out.end(), lines.begin() + static_cast<std::ptrdiff_t>(end), lines.end());
    return bom + join_raw_lines(out);
}

// ---------------------------------------------------------------------------
// Read-only YAML Reader (Hermes ~/.hermes/config.yaml: mcp_servers.godot-xo)

std::string strip_yaml_comment(const std::string &raw) {
    std::string s = trim_ws(raw);
    bool in_d = false, in_s = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '"' && !in_s && (i == 0 || s[i - 1] != '\\'))
            in_d = !in_d;
        else if (s[i] == '\'' && !in_d)
            in_s = !in_s;
        else if (s[i] == '#' && !in_d && !in_s && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t'))
            return trim_ws(s.substr(0, i));
    }
    return s;
}

std::string unquote_yaml_scalar(const std::string &raw) {
    std::string s = strip_yaml_comment(raw);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        json p = json::parse(s, nullptr, false);
        if (p.is_string())
            return p.get<std::string>();
        return s.substr(1, s.size() - 2);
    }
    if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'')
        return s.substr(1, s.size() - 2);
    return s;
}

ClassifiedEntry probe_yaml_hermes(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw) {
    ClassifiedEntry out;
    std::string bom;
    const std::string text = strip_bom(raw, bom);
    const auto lines = split_lines_lf(text);

    auto indent_of = [](const std::string &line) {
        size_t n = 0;
        while (n < line.size() && line[n] == ' ')
            ++n;
        return n;
    };

    bool in_mcp_servers = false;
    size_t servers_indent = 0;
    std::optional<size_t> server_key_indent;
    bool in_target = false;
    size_t target_indent = 0;
    std::optional<size_t> direct_child_indent;
    bool in_args_list = false;
    size_t args_indent = 0;

    std::string command;
    std::vector<std::string> args;
    bool enabled = true;

    for (const auto &line : lines) {
        const std::string t = trim_ws(line);
        if (t.empty() || t.front() == '#')
            continue;
        const size_t ind = indent_of(line);

        if (in_args_list) {
            if (ind > args_indent || (ind == args_indent && t.rfind("- ", 0) == 0)) {
                if (t.rfind("- ", 0) == 0)
                    args.push_back(unquote_yaml_scalar(t.substr(2)));
                continue;
            }
            in_args_list = false;
        }

        if (in_target && ind <= target_indent) {
            in_target = false;
            direct_child_indent.reset();
        }
        if (in_mcp_servers && ind <= servers_indent) {
            in_mcp_servers = false;
            server_key_indent.reset();
        }

        if (!in_mcp_servers) {
            if (ind == 0 && (t == "mcp_servers:" || t.rfind("mcp_servers:", 0) == 0)) {
                in_mcp_servers = true;
                servers_indent = ind;
                server_key_indent.reset();
            }
            continue;
        }

        if (!in_target) {
            if (!server_key_indent)
                server_key_indent = ind;
            if (ind != *server_key_indent)
                continue;
            const size_t colon = t.find(':');
            if (colon != std::string::npos) {
                const std::string key = unquote_yaml_scalar(t.substr(0, colon));
                if (key == kServerName) {
                    in_target = true;
                    target_indent = ind;
                    direct_child_indent.reset();
                    out.found = true;
                }
            }
            continue;
        }

        // Only direct children of godot-xo (ignore deeper nested blocks such as tools: enabled: false).
        if (!direct_child_indent)
            direct_child_indent = ind;
        if (ind > *direct_child_indent)
            continue;

        const size_t colon = t.find(':');
        if (colon == std::string::npos)
            continue;
        const std::string key = unquote_yaml_scalar(t.substr(0, colon));
        const std::string val = strip_yaml_comment(t.substr(colon + 1));

        if (key == "command" && !val.empty()) {
            command = unquote_yaml_scalar(val);
        } else if (key == "enabled" && !val.empty()) {
            std::string ev = unquote_yaml_scalar(val);
            std::transform(ev.begin(), ev.end(), ev.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (ev == "false" || ev == "no" || ev == "off")
                enabled = false;
        } else if (key == "args") {
            if (val.empty()) {
                in_args_list = true;
                args_indent = ind;
            } else if (val.front() == '[' && val.back() == ']') {
                std::vector<std::string> inline_args;
                if (parse_toml_string_array(val, inline_args)) {
                    args = std::move(inline_args);
                } else {
                    // Bare unquoted YAML flow items, e.g. [mcp]
                    std::istringstream ss(val.substr(1, val.size() - 2));
                    std::string item;
                    while (std::getline(ss, item, ',')) {
                        const std::string u = unquote_yaml_scalar(item);
                        if (!u.empty())
                            args.push_back(u);
                    }
                }
            }
        }
    }

    if (out.found) {
        out.command = command;
        out.runnable = !command.empty() && enabled && is_xo_command(ctx, effective_scope, command) &&
                       std::find(args.begin(), args.end(), "mcp") != args.end();
    }
    return out;
}

// ---------------------------------------------------------------------------
// DeepSeek Harness YAML patch ($DSH_HOME/cordis.patch.yml)
//
// The file is the machine-wide user patch layer: a top-level YAML list of
// loader patches. xo owns one inserted row:
//
//   - insert:
//       - id: mcp-godot-xo
//         name: '@deepseek-ai/dsh-mcp-client'
//         config:
//           serverName: godot-xo
//           transport: stdio
//           command: 'xo'
//           args:
//             - mcp
//
// The probe reads only that row and the editor splices only its lines, so
// comments, sibling patches, and custom variants stay untouched.

inline constexpr const char *kDshRowId = "mcp-godot-xo";
inline constexpr const char *kDshClientPackage = "@deepseek-ai/dsh-mcp-client";

struct DshRowLocation {
    bool found = false;
    size_t start = 0;
    size_t end = 0;
    size_t dash_indent = 0;
    size_t key_indent = 0;
    size_t command_line = std::string::npos;
};

struct DshProbeOutcome {
    bool parse_error = false;
    bool empty_flow = false;
    std::string parse_message;
    ClassifiedEntry entry;
    DshRowLocation row;
};

std::string escape_yaml_single(const std::string &s) {
    std::string out;
    for (char c : s) {
        if (c == '\'')
            out += "''";
        else
            out += c;
    }
    return out;
}

std::string yaml_single_quote(const std::string &s) { return "'" + escape_yaml_single(s) + "'"; }

bool yaml_indent_of(const std::string &line, size_t &indent) {
    indent = 0;
    for (char c : line) {
        if (c == ' ')
            ++indent;
        else if (c == '\t')
            return false; // a tab cannot be YAML indentation
        else
            break;
    }
    return true;
}

// Splits `key: value` outside quotes. The value keeps its comments; callers
// pass it through unquote_yaml_scalar().
bool yaml_split_key(const std::string &t, std::string &key, std::string &value) {
    bool in_d = false, in_s = false;
    for (size_t i = 0; i < t.size(); ++i) {
        const char c = t[i];
        if (in_d) {
            if (c == '\\' && i + 1 < t.size())
                ++i;
            else if (c == '"')
                in_d = false;
        } else if (in_s) {
            if (c == '\'') {
                if (i + 1 < t.size() && t[i + 1] == '\'')
                    ++i;
                else
                    in_s = false;
            }
        } else if (c == '"') {
            in_d = true;
        } else if (c == '\'') {
            in_s = true;
        } else if (c == '#') {
            break;
        } else if (c == ':' && (i + 1 == t.size() || t[i + 1] == ' ' || t[i + 1] == '\t')) {
            key = unquote_yaml_scalar(t.substr(0, i));
            value = trim_ws(t.substr(i + 1));
            return !key.empty();
        }
    }
    return false;
}

// Parses `[a, 'b']` or `[]`. Bare items are accepted, matching the Hermes
// reader. Returns false for a malformed flow sequence.
bool parse_yaml_flow_args(const std::string &raw, std::vector<std::string> &args) {
    const std::string v = strip_yaml_comment(raw);
    if (v.size() < 2 || v.front() != '[' || v.back() != ']')
        return false;
    std::string body = v.substr(1, v.size() - 2);
    bool in_d = false, in_s = false;
    std::string item;
    auto flush = [&]() {
        // Preserve an explicitly quoted empty item (`''` or `""`): it makes the
        // argument list differ from the managed [mcp]. A trailing comma leaves
        // the raw item empty, so it adds nothing.
        if (!trim_ws(item).empty())
            args.push_back(unquote_yaml_scalar(item));
        item.clear();
    };
    for (size_t i = 0; i < body.size(); ++i) {
        const char c = body[i];
        if (in_d) {
            item += c;
            if (c == '\\' && i + 1 < body.size()) {
                item += body[++i];
            } else if (c == '"') {
                in_d = false;
            }
        } else if (in_s) {
            item += c;
            if (c == '\'') {
                if (i + 1 < body.size() && body[i + 1] == '\'') {
                    item += body[++i];
                } else {
                    in_s = false;
                }
            }
        } else if (c == '"') {
            in_d = true;
            item += c;
        } else if (c == '\'') {
            in_s = true;
            item += c;
        } else if (c == ',') {
            flush();
        } else {
            item += c;
        }
    }
    if (in_d || in_s)
        return false;
    flush();
    return true;
}

// The key column of a sequence item. The item may put its first key on the
// dash line (`- id: ...`) or start with a bare dash (`-`).
std::optional<size_t> dsh_row_key_indent(const std::vector<std::string> &lines, size_t start, size_t dash_indent) {
    const std::string &line = lines[start];
    size_t pos = dash_indent + 1;
    while (pos < line.size() && line[pos] == ' ')
        ++pos;
    if (pos < line.size() && line[pos] != '#')
        return pos;
    for (size_t i = start + 1; i < lines.size(); ++i) {
        const std::string t = trim_ws(lines[i]);
        if (t.empty() || t.front() == '#')
            continue;
        size_t ind = 0;
        if (!yaml_indent_of(lines[i], ind) || ind <= dash_indent)
            return std::nullopt;
        return ind;
    }
    return std::nullopt;
}

// One past the last line of a sequence item: every deeper line, including its
// indented comments. A blank line does not end the block; a shallower line does.
size_t dsh_row_end(const std::vector<std::string> &lines, size_t start, size_t dash_indent) {
    size_t last = start;
    for (size_t i = start + 1; i < lines.size(); ++i) {
        const std::string t = trim_ws(lines[i]);
        if (t.empty())
            continue;
        size_t ind = 0;
        if (!yaml_indent_of(lines[i], ind))
            break;
        if (t.front() == '#' && ind <= dash_indent)
            break;
        if (ind <= dash_indent)
            break;
        last = i;
    }
    return last + 1;
}

// The value of the row's `id` key. The key may be anywhere among the item's
// direct keys, not only first on the dash line.
std::optional<std::string> dsh_row_id(const std::vector<std::string> &lines, size_t start, size_t end,
                                      size_t key_indent) {
    for (size_t k = start; k < end; ++k) {
        const std::string t = trim_ws(lines[k]);
        if (t.empty() || t.front() == '#')
            continue;
        size_t ind = 0;
        if (!yaml_indent_of(lines[k], ind))
            continue;
        std::string content;
        if (k == start) {
            if (key_indent >= lines[k].size())
                continue;
            content = lines[k].substr(key_indent);
        } else {
            if (ind != key_indent)
                continue;
            content = lines[k].substr(ind);
        }
        std::string key, value;
        if (!yaml_split_key(content, key, value))
            continue;
        if (key == "id")
            return unquote_yaml_scalar(value);
    }
    return std::nullopt;
}

// The line that introduces the list holding this item when that list is an
// `insert:` value. A sequence-item wrapper (`- insert:`) is accepted directly;
// a mapping key must be a direct key of a sequence-item patch, not a nested
// plugin config key that happens to be named insert.
std::optional<size_t> dsh_insert_parent(const std::vector<std::string> &lines, size_t start, size_t dash_indent) {
    for (size_t k = start; k-- > 0;) {
        const std::string t = trim_ws(lines[k]);
        if (t.empty() || t.front() == '#')
            continue;
        size_t ind = 0;
        if (!yaml_indent_of(lines[k], ind))
            return std::nullopt;
        if (ind >= dash_indent)
            continue;
        const std::string parent = strip_yaml_comment(t);
        if (parent == "- insert:")
            return k;
        if (parent != "insert:")
            return std::nullopt;
        for (size_t j = k; j-- > 0;) {
            const std::string p = trim_ws(lines[j]);
            if (p.empty() || p.front() == '#')
                continue;
            size_t pind = 0;
            if (!yaml_indent_of(lines[j], pind))
                return std::nullopt;
            if (pind >= ind)
                continue;
            if (p[0] != '-' || (p.size() > 1 && p[1] != ' '))
                return std::nullopt;
            const auto key_indent = dsh_row_key_indent(lines, j, pind);
            if (!key_indent || *key_indent != ind)
                return std::nullopt;
            return k;
        }
        return std::nullopt;
    }
    return std::nullopt;
}

DshProbeOutcome probe_dsh_yaml(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw) {
    DshProbeOutcome out;
    std::string bom;
    const std::string text = strip_bom(raw, bom);
    const auto lines = split_lines_lf(text);

    bool saw_content = false;
    bool saw_empty_flow = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string t = trim_ws(lines[i]);
        if (t.empty() || t.front() == '#')
            continue;
        size_t ind = 0;
        if (!yaml_indent_of(lines[i], ind)) {
            out.parse_error = true;
            out.parse_message = "tab used for indentation near line " + std::to_string(i + 1);
            return out;
        }
        const std::string marker = strip_yaml_comment(t);
        if (!saw_content && ind == 0 && marker == "---")
            continue;
        if (!saw_content) {
            saw_content = true;
            if (marker == "[]") {
                saw_empty_flow = true;
                continue;
            }
            if (ind != 0 || t[0] != '-' || (t.size() > 1 && t[1] != ' ')) {
                out.parse_error = true;
                out.parse_message = "expected a top-level YAML list of loader patches starting at column 0 near line " +
                                    std::to_string(i + 1);
                return out;
            }
        }
        if (saw_content && ind == 0 && marker == "...") {
            out.parse_error = true;
            out.parse_message = "the document end marker ... is not supported near line " + std::to_string(i + 1);
            return out;
        }
        if (saw_empty_flow && marker != "[]") {
            out.parse_error = true;
            out.parse_message = "the empty list [] cannot share the patch file with other entries";
            return out;
        }
    }
    out.empty_flow = saw_empty_flow;
    if (!saw_content || saw_empty_flow)
        return out;

    // Find a row inserted by `insert:` whose direct `id` key is ours.
    std::optional<size_t> row_start;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string t = trim_ws(lines[i]);
        if (t.empty() || t.front() == '#' || t == "---")
            continue;
        size_t ind = 0;
        if (!yaml_indent_of(lines[i], ind))
            continue; // reported above
        if (t[0] != '-' || (t.size() > 1 && t[1] != ' '))
            continue;
        const auto key_indent = dsh_row_key_indent(lines, i, ind);
        if (!key_indent)
            continue;
        const size_t end = dsh_row_end(lines, i, ind);
        const auto id = dsh_row_id(lines, i, end, *key_indent);
        if (!id || *id != kDshRowId)
            continue;
        if (!dsh_insert_parent(lines, i, ind))
            continue;
        if (row_start) {
            out.parse_error = true;
            out.parse_message = std::string("duplicate ") + kDshRowId + " entries near line " + std::to_string(i + 1);
            return out;
        }
        row_start = i;
        out.row.found = true;
        out.row.start = i;
        out.row.end = end;
        out.row.dash_indent = ind;
        out.row.key_indent = *key_indent;
    }
    if (!row_start)
        return out;

    // Read the row's own keys and the keys of its `config` mapping.
    std::map<std::string, std::string> row_kv;
    std::map<std::string, std::string> config_kv;
    std::vector<std::string> args;
    bool config_flow = false;
    bool extra_key = false;
    bool args_malformed = false;

    std::optional<size_t> config_indent;
    std::optional<size_t> args_indent;
    std::string current_row_key;
    std::string current_config_key;
    bool in_config = false;

    auto record_row_key = [&](size_t line_no, const std::string &key, const std::string &value) -> bool {
        if (!row_kv.emplace(key, value).second) {
            out.parse_error = true;
            out.parse_message = "duplicate row key '" + key + "' near line " + std::to_string(line_no + 1);
            return false;
        }
        if (key != "id" && key != "name" && key != "config")
            extra_key = true;
        current_row_key = key;
        if (key == "config") {
            const std::string v = strip_yaml_comment(value);
            if (!v.empty() && v.front() == '{')
                config_flow = true;
        }
        return true;
    };
    auto record_config_key = [&](size_t line_no, const std::string &key, const std::string &value) -> bool {
        if (!config_kv.emplace(key, value).second) {
            out.parse_error = true;
            out.parse_message = "duplicate config key '" + key + "' near line " + std::to_string(line_no + 1);
            return false;
        }
        if (key != "serverName" && key != "transport" && key != "command" && key != "args")
            extra_key = true;
        current_config_key = key;
        if (key == "command")
            out.row.command_line = line_no;
        return true;
    };

    for (size_t k = *row_start; k < out.row.end; ++k) {
        const std::string t = trim_ws(lines[k]);
        if (t.empty() || t.front() == '#')
            continue;
        size_t ind = 0;
        if (!yaml_indent_of(lines[k], ind))
            continue;
        const size_t pos = lines[k].find_first_not_of(' ');
        const std::string content = pos == std::string::npos ? std::string() : lines[k].substr(pos);
        std::string key, value;
        if (k == *row_start) {
            const std::string after_dash = trim_ws(content.substr(1));
            if (after_dash.empty() || after_dash.front() == '#') {
                in_config = false;
                continue;
            }
            if (!yaml_split_key(after_dash, key, value)) {
                out.parse_error = true;
                out.parse_message = "malformed " + std::string(kDshRowId) + " row";
                return out;
            }
            if (!record_row_key(k, key, value))
                return out;
            in_config = false;
            continue;
        }
        if (ind == out.row.key_indent) {
            if (!yaml_split_key(content, key, value))
                continue;
            if (!record_row_key(k, key, value))
                return out;
            in_config = (key == "config");
            config_indent.reset();
            args_indent.reset();
            current_config_key.clear();
            continue;
        }
        if (ind > out.row.key_indent && in_config) {
            if (!config_indent)
                config_indent = ind;
            if (ind == *config_indent) {
                if (!yaml_split_key(content, key, value))
                    continue;
                if (!record_config_key(k, key, value))
                    return out;
                args_indent.reset();
                continue;
            }
            if (ind > *config_indent && current_config_key == "args") {
                if (!args_indent)
                    args_indent = ind;
                if (ind == *args_indent && t.size() >= 2 && t[0] == '-' && t[1] == ' ') {
                    args.push_back(unquote_yaml_scalar(t.substr(2)));
                } else {
                    extra_key = true;
                }
                continue;
            }
        }
        // Any other nesting belongs to an unknown row key or config key.
        extra_key = true;
    }

    if (config_flow) {
        // A flow mapping config is a custom variant; leave it alone.
        extra_key = true;
    }

    const bool has_command = config_kv.count("command") != 0;
    const std::string command = has_command ? unquote_yaml_scalar(config_kv["command"]) : "";
    const std::string server_name = config_kv.count("serverName") ? unquote_yaml_scalar(config_kv["serverName"]) : "";
    const std::string transport = config_kv.count("transport") ? unquote_yaml_scalar(config_kv["transport"]) : "";

    if (config_kv.count("args")) {
        const std::string raw_args = config_kv["args"];
        if (!strip_yaml_comment(raw_args).empty()) {
            args.clear();
            if (!parse_yaml_flow_args(raw_args, args))
                args_malformed = true;
        }
    }

    out.entry.found = true;
    out.entry.command = command;
    const bool is_xo = !command.empty() && is_xo_command(ctx, effective_scope, command);
    out.entry.runnable = is_xo && std::find(args.begin(), args.end(), "mcp") != args.end();

    const auto bundled_plat = bundled_platform_of_command(command);
    const bool foreign_bundled = bundled_plat.has_value() && *bundled_plat != host_cli_platform();
    const bool name_ok = row_kv.count("name") && unquote_yaml_scalar(row_kv["name"]) == kDshClientPackage;
    const bool exact_mcp = args.size() == 1 && args[0] == "mcp";

    out.entry.managed = !extra_key && !args_malformed && name_ok && server_name == kServerName &&
                        transport == "stdio" && has_command && is_xo && !foreign_bundled && exact_mcp;
    return out;
}

// One past the end of the YAML scalar that starts at `start`, or npos when the
// scalar is unterminated. Used to keep a trailing comment on a command line.
size_t yaml_scalar_end(const std::string &s, size_t start) {
    size_t i = start;
    if (i >= s.size())
        return std::string::npos;
    if (s[i] == '\'') {
        ++i;
        while (i < s.size()) {
            if (s[i] == '\'') {
                if (i + 1 < s.size() && s[i + 1] == '\'')
                    i += 2;
                else
                    return i + 1;
            } else {
                ++i;
            }
        }
        return std::string::npos;
    }
    if (s[i] == '"') {
        ++i;
        while (i < s.size()) {
            if (s[i] == '\\' && i + 1 < s.size())
                i += 2;
            else if (s[i] == '"')
                return i + 1;
            else
                ++i;
        }
        return std::string::npos;
    }
    if (s[i] == '#')
        return std::string::npos;
    // A plain scalar may contain spaces. It ends at a whitespace-preceded `#`
    // (a comment) or at the end of the line; trailing spaces stay in the suffix.
    size_t end = s.size();
    for (size_t k = i; k < s.size(); ++k) {
        if (s[k] == '#' && (k == 0 || std::isspace(static_cast<unsigned char>(s[k - 1])))) {
            end = k;
            break;
        }
    }
    while (end > i && std::isspace(static_cast<unsigned char>(s[end - 1])))
        --end;
    return end;
}

std::string format_dsh_snippet(const std::string &command) {
    return std::string("- insert:\n"
                       "    - id: ") +
           kDshRowId + "\n"
                       "      name: " +
           yaml_single_quote(kDshClientPackage) + "\n"
           "      config:\n"
           "        serverName: " + kServerName + "\n"
           "        transport: stdio\n"
           "        command: " +
           yaml_single_quote(command) + "\n"
           "        args:\n"
           "          - mcp";
}

std::string edit_dsh_upsert(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw,
                            const std::string &command) {
    std::string bom;
    const std::string text = strip_bom(raw, bom);
    const std::string eol = dominant_eol(text);

    const DshProbeOutcome probed = probe_dsh_yaml(ctx, effective_scope, raw);
    if (probed.parse_error)
        throw McpConfigError("cannot edit malformed YAML: " + probed.parse_message);

    if (probed.row.found) {
        if (probed.entry.managed && probed.row.command_line != std::string::npos) {
            auto lines = split_lines_raw(text);
            if (probed.row.command_line < lines.size()) {
                RawLine &line = lines[probed.row.command_line];
                const size_t colon = line.content.find(':');
                if (colon != std::string::npos) {
                    const std::string rhs = line.content.substr(colon + 1);
                    size_t lead = 0;
                    while (lead < rhs.size() && (rhs[lead] == ' ' || rhs[lead] == '\t'))
                        ++lead;
                    const size_t value_end = yaml_scalar_end(rhs, lead);
                    if (value_end != std::string::npos) {
                        line.content = line.content.substr(0, colon + 1) + rhs.substr(0, lead) +
                                       yaml_single_quote(command) + rhs.substr(value_end);
                    } else {
                        line.content = line.content.substr(0, colon + 1) + " " + yaml_single_quote(command);
                    }
                    return bom + join_raw_lines(lines);
                }
            }
        }
        return raw;
    }

    auto lines = split_lines_raw(text);
    // Replace an explicit empty flow sequence instead of appending after it.
    // Only the file-level `[]` case reaches here: a shared file is a parse error.
    if (probed.empty_flow) {
        for (auto &line : lines) {
            if (strip_yaml_comment(trim_ws(line.content)) == "[]") {
                line.content.clear();
                break;
            }
        }
    }
    std::vector<RawLine> block;
    for (auto &line : split_lines_lf(format_dsh_snippet(command)))
        block.push_back(RawLine{std::move(line), eol});

    if (!lines.empty() && !trim_ws(lines.back().content).empty())
        lines.push_back(RawLine{"", eol});
    lines.insert(lines.end(), block.begin(), block.end());
    if (!lines.empty() && lines.back().eol.empty())
        lines.back().eol = eol;
    return bom + join_raw_lines(lines);
}

// DSH refuses an empty home patch file (it parses as null rather than a list).
// A removal that leaves only our row deletes the file; one that leaves comments
// keeps them and appends the explicit empty list.
std::string finalize_dsh_patch(const std::string &text, const std::string &eol, bool *remove_file) {
    bool has_comment = false;
    for (const auto &line : split_lines_lf(text)) {
        const std::string t = trim_ws(line);
        if (t.empty() || strip_yaml_comment(t) == "---")
            continue;
        if (t.front() == '#') {
            has_comment = true;
            continue;
        }
        return text;
    }
    if (!has_comment) {
        // No comments or other entries remain: remove the file rather than
        // leave an empty patch file behind. The caller may fall back to [] if
        // the file cannot be deleted.
        if (remove_file)
            *remove_file = true;
        return "[]" + eol;
    }
    std::string out = text;
    if (!out.empty() && out.back() != '\n')
        out += eol;
    out += "[]" + eol;
    return out;
}

std::string edit_dsh_remove(const skills::Context &ctx, skills::Scope effective_scope, const std::string &raw,
                            bool *remove_file) {
    std::string bom;
    const std::string text = strip_bom(raw, bom);

    const DshProbeOutcome probed = probe_dsh_yaml(ctx, effective_scope, raw);
    if (probed.parse_error || !probed.row.found)
        return raw;

    auto lines = split_lines_raw(text);
    size_t start = probed.row.start;
    size_t end = probed.row.end;

    // Drop one adjacent blank separator line so repeated add/remove stays clean.
    if (start > 0 && trim_ws(lines[start - 1].content).empty())
        --start;
    else if (end < lines.size() && trim_ws(lines[end].content).empty())
        ++end;

    // If the row was the only child of an `- insert:` wrapper, remove the wrapper.
    std::vector<std::string> contents;
    contents.reserve(lines.size());
    for (const auto &line : lines)
        contents.push_back(line.content);
    const std::optional<size_t> parent = dsh_insert_parent(contents, probed.row.start, probed.row.dash_indent);
    if (parent) {
        size_t parent_indent = 0;
        yaml_indent_of(lines[*parent].content, parent_indent);
        bool has_other_child = false;
        for (size_t k = *parent + 1; k < lines.size(); ++k) {
            if (k >= probed.row.start && k < probed.row.end)
                continue; // the row is being removed
            const std::string t = trim_ws(lines[k].content);
            if (t.empty() || t.front() == '#')
                continue;
            size_t ind = 0;
            if (!yaml_indent_of(lines[k].content, ind))
                break;
            if (ind <= parent_indent)
                break;
            has_other_child = true;
            break;
        }
        if (!has_other_child) {
            const std::string parent_key = strip_yaml_comment(trim_ws(lines[*parent].content));
            if (parent_key == "- insert:") {
                start = *parent;
                end = dsh_row_end(contents, *parent, parent_indent);
            } else {
                // A mapping `insert:` key inside a patch item. DSH ignores the
                // item's other fields (disabled, config, name, ...) while insert
                // is present, so leaving them behind would activate them after
                // the insert block is gone. Remove the whole patch item.
                std::optional<size_t> item_start;
                size_t item_indent = 0;
                for (size_t k = *parent; k-- > 0;) {
                    const std::string t = trim_ws(contents[k]);
                    if (t.empty() || t.front() == '#')
                        continue;
                    size_t ind = 0;
                    if (!yaml_indent_of(contents[k], ind))
                        break;
                    if (ind >= parent_indent)
                        continue;
                    if (t[0] == '-' && (t.size() == 1 || t[1] == ' ')) {
                        item_start = k;
                        item_indent = ind;
                    }
                    break;
                }
                if (item_start) {
                    start = *item_start;
                    end = dsh_row_end(contents, *item_start, item_indent);
                } else {
                    // Not a sequence-item patch (invalid shape); remove the key.
                    start = *parent;
                    end = dsh_row_end(contents, *parent, parent_indent);
                }
            }
            if (start > 0 && trim_ws(lines[start - 1].content).empty())
                --start;
            // The block end can sit just before the blank separator that the
            // earlier row-end adjustment had already passed.
            if (end < lines.size() && trim_ws(lines[end].content).empty())
                ++end;
        }
    }

    std::vector<RawLine> out_lines;
    out_lines.insert(out_lines.end(), lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(start));
    out_lines.insert(out_lines.end(), lines.begin() + static_cast<std::ptrdiff_t>(end), lines.end());
    const std::string eol = dominant_eol(text);
    return bom + finalize_dsh_patch(join_raw_lines(out_lines), eol, remove_file);
}

ProbeResult probe_from_bytes(const skills::Context &ctx, const skills::Agent &agent, const ResolvedConfig &rc,
                             const std::optional<std::string> &contents, const std::string &read_err) {
    ProbeResult out;
    out.config_path = rc.path;
    out.display_path = rc.display_path;

    if (!rc.available) {
        out.status = (agent.mcp_mode == skills::McpMode::Unsupported) ? Status::Unsupported : Status::ScopeUnavailable;
        out.error = rc.unavailable_reason;
        return out;
    }
    if (!rc.probeable) {
        out.status = Status::ManualSetup;
        return out;
    }
    if (!read_err.empty()) {
        out.status = Status::ProbeError;
        out.error = read_err;
        return out;
    }
    if (!contents) {
        out.status = (agent.mcp_mode == skills::McpMode::Automatic) ? Status::NotRegistered : Status::ManualSetup;
        return out;
    }

    if (rc.schema == skills::McpSchema::CodexToml) {
        const TomlProbeOutcome t = probe_toml_text(ctx, rc.effective_scope, *contents);
        if (t.parse_error) {
            out.status = Status::ParseError;
            out.error = t.parse_message;
            return out;
        }
        out.command = t.entry.command;
        out.status = status_from_classified(ctx, agent, rc.effective_scope, t.entry, out.is_managed);
        return out;
    }

    if (rc.schema == skills::McpSchema::HermesYaml) {
        const ClassifiedEntry y = probe_yaml_hermes(ctx, rc.effective_scope, *contents);
        out.command = y.command;
        out.status = status_from_classified(ctx, agent, rc.effective_scope, y, out.is_managed);
        return out;
    }

    if (rc.schema == skills::McpSchema::DshPatchYaml) {
        const DshProbeOutcome d = probe_dsh_yaml(ctx, rc.effective_scope, *contents);
        if (d.parse_error) {
            out.status = Status::ParseError;
            out.error = d.parse_message;
            return out;
        }
        out.command = d.entry.command;
        out.status = status_from_classified(ctx, agent, rc.effective_scope, d.entry, out.is_managed);
        return out;
    }

    const JsonProbeOutcome j = probe_json_text(ctx, rc.effective_scope, *contents, rc.schema);
    if (j.parse_error) {
        out.status = Status::ParseError;
        out.error = j.parse_message;
        return out;
    }
    out.command = j.entry.command;
    out.status = status_from_classified(ctx, agent, rc.effective_scope, j.entry, out.is_managed);
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API

std::string target_command(const skills::Context &ctx, skills::Scope scope, bool *out_platform_specific,
                           bool *out_local_absolute) {
    if (out_platform_specific)
        *out_platform_specific = false;
    if (out_local_absolute)
        *out_local_absolute = false;

    if (ctx.xo_on_path)
        return "xo";
    if (scope == skills::Scope::Project && ctx.bundled_cli) {
        const fs::path rel = bundled_cli_relative_path();
        if (!rel.empty()) {
            if (out_platform_specific)
                *out_platform_specific = true;
            return "addons/xo/" + to_forward_slashes(path_string(rel));
        }
    }
    if (!ctx.xo_path.empty()) {
        if (out_local_absolute)
            *out_local_absolute = true;
        return path_string(ctx.xo_path);
    }
    return "xo";
}

ProbeResult probe(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope) {
    const ResolvedConfig rc = resolve_agent_config(ctx, agent, scope);
    if (!rc.available || !rc.probeable)
        return probe_from_bytes(ctx, agent, rc, std::nullopt, "");
    std::string read_err;
    const auto contents = read_file_bytes(rc.path, read_err);
    return probe_from_bytes(ctx, agent, rc, contents, read_err);
}

ProbeResult register_server(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope) {
    if (agent.mcp_mode != skills::McpMode::Automatic)
        throw McpConfigError(std::string(agent.name) + " uses manual MCP setup; cannot auto-register");

    const ResolvedConfig rc = resolve_agent_config(ctx, agent, scope);
    if (!rc.available)
        throw McpConfigError(rc.unavailable_reason);

    const fs::path write_target = resolve_and_guard_write_target(ctx, rc.path);
    ConfigWriteLock lock(normalized_fs(write_target));
    const bool is_global = (rc.effective_scope == skills::Scope::Global);
    const std::string cmd = target_command(ctx, rc.effective_scope);

    for (int attempt = 0; attempt < kConcurrentWriteRetries; ++attempt) {
        std::string stat_err;
        const FileFingerprint fp_before = stat_fingerprint(write_target, stat_err);
        if (!stat_err.empty())
            throw McpConfigError(stat_err);

        std::string read_err;
        const auto contents = read_file_bytes(write_target, read_err);
        if (!read_err.empty())
            throw McpConfigError(read_err);

        std::string stat_err2;
        const FileFingerprint fp_after = stat_fingerprint(write_target, stat_err2);
        if (!stat_err2.empty() || fp_before != fp_after) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }

        const ProbeResult current = probe_from_bytes(ctx, agent, rc, contents, "");
        if (current.status == Status::ParseError || current.status == Status::RegisteredCustomCurrent ||
            current.status == Status::RegisteredCustomForOtherXo || current.status == Status::ProbeError) {
            return current;
        }
        // Already registered with the exact target command (or a still-runnable
        // global entry when this context only has a project-bundled binary): skip
        // rewriting the file to avoid disk churn or cross-project flip-flopping.
        if (current.status == Status::RegisteredCurrent &&
            (current.command == cmd || (is_global && !ctx.xo_on_path && is_bundled_cli_path(ctx.xo_path)))) {
            return current;
        }

        const std::string raw = contents.value_or("");
        std::string updated;
        if (rc.schema == skills::McpSchema::CodexToml)
            updated = edit_toml_upsert(ctx, rc.effective_scope, raw, cmd);
        else if (rc.schema == skills::McpSchema::DshPatchYaml)
            updated = edit_dsh_upsert(ctx, rc.effective_scope, raw, cmd);
        else
            updated = edit_json_upsert(raw, rc.schema, cmd);

        if (write_file_atomic_checked(write_target, updated, is_global, fp_before, contents))
            return probe_from_bytes(ctx, agent, rc, updated, "");

        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    throw McpConfigError("config file was modified concurrently by another process: " + path_string(write_target));
}

ProbeResult unregister_server(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope) {
    if (agent.mcp_mode != skills::McpMode::Automatic)
        throw McpConfigError(std::string(agent.name) + " uses manual MCP setup; cannot auto-unregister");

    const ResolvedConfig rc = resolve_agent_config(ctx, agent, scope);
    if (!rc.available)
        throw McpConfigError(rc.unavailable_reason);

    const fs::path write_target = resolve_and_guard_write_target(ctx, rc.path);
    ConfigWriteLock lock(normalized_fs(write_target));
    const bool is_global = (rc.effective_scope == skills::Scope::Global);

    for (int attempt = 0; attempt < kConcurrentWriteRetries; ++attempt) {
        std::string stat_err;
        const FileFingerprint fp_before = stat_fingerprint(write_target, stat_err);
        if (!stat_err.empty())
            throw McpConfigError(stat_err);

        std::string read_err;
        const auto contents = read_file_bytes(write_target, read_err);
        if (!read_err.empty())
            throw McpConfigError(read_err);

        std::string stat_err2;
        const FileFingerprint fp_after = stat_fingerprint(write_target, stat_err2);
        if (!stat_err2.empty() || fp_before != fp_after) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }

        const ProbeResult current = probe_from_bytes(ctx, agent, rc, contents, "");
        if (current.status != Status::RegisteredCurrent && current.status != Status::RegisteredForOtherXo) {
            // Never modify custom entries, parse-broken files, or absent entries.
            return current;
        }
        if (!contents)
            return current;

        std::string updated;
        bool remove_dsh_file = false;
        if (rc.schema == skills::McpSchema::CodexToml)
            updated = edit_toml_remove(ctx, rc.effective_scope, *contents);
        else if (rc.schema == skills::McpSchema::DshPatchYaml)
            updated = edit_dsh_remove(ctx, rc.effective_scope, *contents, &remove_dsh_file);
        else
            updated = edit_json_remove(ctx, rc.effective_scope, *contents, rc.schema);

        if (remove_dsh_file) {
            // No other entries or comments remain: remove the file instead of
            // leaving an empty YAML document. If deletion fails, fall through
            // and write the explicit empty list.
            std::error_code remove_ec;
            fs::remove(write_target, remove_ec);
            std::error_code exists_ec;
            const bool still_exists = fs::exists(write_target, exists_ec);
            if (!still_exists && !exists_ec)
                return probe_from_bytes(ctx, agent, rc, std::nullopt, "");
        }

        if (write_file_atomic_checked(write_target, updated, is_global, fp_before, contents))
            return probe_from_bytes(ctx, agent, rc, updated, "");

        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    throw McpConfigError("config file was modified concurrently by another process: " + path_string(write_target));
}

SetupGuidance setup_guidance(const skills::Context &ctx, const skills::Agent *agent, skills::Scope scope) {
    SetupGuidance g;
    const skills::Scope eff_scope = (agent && agent->global_only_mcp) ? skills::Scope::Global : scope;
    const std::string cmd = target_command(ctx, eff_scope, &g.platform_specific_path_note, &g.local_path_note);
    const std::string quoted_cmd = skills::shell_quote(cmd);
    g.project_trust_note = (eff_scope == skills::Scope::Project);

    if (!agent) {
        g.client_id = "other";
        g.client_name = "Other (.mcp.json)";
        g.display_path = ".mcp.json";
        g.snippet_format = "json";
        g.snippet = json{{"mcpServers", json{{kServerName, json{{"command", cmd}, {"args", json::array({"mcp"})}}}}}}
                        .dump(2);
        return g;
    }

    const ResolvedConfig rc = resolve_agent_config(ctx, *agent, scope);
    g.client_id = agent->id;
    g.client_name = agent->name;
    if (skills::mcp_scope_requires_global(*agent, scope)) {
        g.display_path = rc.display_path;
        if (g.display_path.empty() && agent->global_mcp_path)
            g.display_path = std::string("~/") + agent->global_mcp_path;
        g.unavailable_reason = std::string(agent->name) +
                               " registers MCP servers in its machine-wide user patch; use Global scope";
        g.snippet_format = "yaml";
        g.project_trust_note = false;
        g.platform_specific_path_note = false;
        g.local_path_note = false;
        return g;
    }
    if (eff_scope == skills::Scope::Global && !agent->global_mcp_path) {
        g.display_path = agent->project_mcp_path
                             ? (std::string("(project scope only: ") + agent->project_mcp_path + ")")
                             : std::string("(project scope only)");
        g.unavailable_reason = std::string(agent->name) + " supports project-scoped MCP config only (" +
                               (agent->project_mcp_path ? agent->project_mcp_path : ".mcp.json") +
                               "). Switch to Project scope.";
        g.project_trust_note = false;
        g.platform_specific_path_note = false;
        g.local_path_note = false;
        return g;
    }
    if (!rc.display_path.empty()) {
        g.display_path = rc.display_path;
    } else if (eff_scope == skills::Scope::Project && agent->project_mcp_path) {
        g.display_path = agent->project_mcp_path;
    } else if (agent->global_mcp_path) {
        g.display_path = (agent->mcp_mode == skills::McpMode::ManualUnprobeable)
                             ? std::string(agent->global_mcp_path)
                             : (std::string("~/") + agent->global_mcp_path);
    } else if (agent->project_mcp_path) {
        g.display_path = agent->project_mcp_path;
    } else {
        g.display_path = ".mcp.json";
    }

    const std::string id(agent->id);
    if (id == "claude") {
        const std::string sc = (eff_scope == skills::Scope::Project) ? "project" : "user";
        g.cli_command = "claude mcp add --scope " + sc + " " + kServerName + " -- " + quoted_cmd + " mcp";
    } else if (id == "codex" && eff_scope == skills::Scope::Global) {
        g.cli_command = std::string("codex mcp add ") + kServerName + " -- " + quoted_cmd + " mcp";
    } else if (id == "gemini") {
        const std::string sc = (eff_scope == skills::Scope::Project) ? "project" : "user";
        g.cli_command = "gemini mcp add --scope " + sc + " " + kServerName + " " + quoted_cmd + " mcp";
    } else if (id == "opencode") {
        g.cli_command = std::string("opencode mcp add ") + (eff_scope == skills::Scope::Global ? "--global " : "") +
                        kServerName + " -- " + quoted_cmd + " mcp";
    } else if (id == "pi") {
        g.cli_command = std::string("pi mcp add ") + (eff_scope == skills::Scope::Project ? "-l " : "") + kServerName +
                        " -- " + quoted_cmd + " mcp";
    } else if (id == "copilot" && eff_scope == skills::Scope::Global) {
        g.cli_command = std::string("copilot mcp add ") + kServerName + " -- " + quoted_cmd + " mcp";
    }

    switch (rc.schema) {
    case skills::McpSchema::CodexToml:
        g.snippet_format = "toml";
        g.snippet = format_toml_section(cmd);
        break;
    case skills::McpSchema::OpenCodeJson:
        g.snippet_format = "json";
        g.snippet =
            json{{"mcp", json{{"servers", json{{kServerName, json{{"type", "local"},
                                                                  {"command", json::array({cmd, "mcp"})}}}}}}}}
                .dump(2);
        break;
    case skills::McpSchema::VsCodeServersJson:
        g.snippet_format = "json";
        g.snippet =
            json{{"servers", json{{kServerName, json{{"type", "stdio"}, {"command", cmd}, {"args", json::array({"mcp"})}}}}}}
                .dump(2);
        break;
    case skills::McpSchema::CopilotCliJson:
        g.snippet_format = "json";
        g.snippet = json{{"mcpServers", json{{kServerName, json{{"type", "local"},
                                                                {"command", cmd},
                                                                {"args", json::array({"mcp"})},
                                                                {"tools", json::array({"*"})}}}}}}
                        .dump(2);
        break;
    case skills::McpSchema::HermesYaml:
        g.snippet_format = "yaml";
        g.snippet = std::string("mcp_servers:\n  ") + kServerName + ":\n    command: " + json(cmd).dump() +
                    "\n    args:\n      - mcp";
        break;
    case skills::McpSchema::DshPatchYaml:
        g.snippet_format = "yaml";
        g.snippet = format_dsh_snippet(cmd);
        g.restart_note = true;
        break;
    case skills::McpSchema::StandardJson:
    default:
        g.snippet_format = "json";
        g.snippet = json{{"mcpServers", json{{kServerName, json{{"command", cmd}, {"args", json::array({"mcp"})}}}}}}
                        .dump(2);
        break;
    }
    return g;
}

std::string manual_managed_key(const skills::Context &ctx, const skills::Agent &agent, skills::Scope scope) {
    if (agent.global_only_mcp || scope == skills::Scope::Global)
        return std::string(agent.id) + ":global";
    const std::string proj = ctx.project_root ? normalize_path(path_string(*ctx.project_root)) : "";
    return std::string(agent.id) + ":project:" + proj;
}

bool shares_config_with_other_installed_mcp(const skills::Context &ctx, const skills::Agent &agent,
                                            skills::Scope scope) {
    const ResolvedConfig mine = resolve_agent_config(ctx, agent, scope);
    if (!mine.available || mine.path.empty())
        return false;
    const std::string my_norm = normalize_path(path_string(mine.path));

    for (const auto &other : skills::agents()) {
        if (std::string(other.id) == agent.id)
            continue;
        const ResolvedConfig orc = resolve_agent_config(ctx, other, scope);
        if (!orc.available || orc.path.empty())
            continue;
        if (normalize_path(path_string(orc.path)) != my_norm)
            continue;
        const skills::ProbeResult p = skills::probe(ctx, other, scope);
        if (skills::is_known_mcp_install(p)) {
            return true;
        }
    }
    return false;
}

} // namespace xo::mcp_config
