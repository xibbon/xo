#include "registry.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>

#include "paths.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
// Protocol fields are named near and far.
#undef near
#undef far
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace xo {

void to_json(json &j, const InstanceDescriptor &d) {
    j = json{{"name", d.name},
             {"pid", d.pid},
             {"launch_kind", d.launch_kind},
             {"launch_target", d.launch_target},
             {"project_path", d.project_path},
             {"godot_version", d.godot_version},
             {"extension_version", d.extension_version},
             {"protocol_version", d.protocol_version},
             {"application_path", d.application_path},
             {"endpoint", d.endpoint},
             {"token", d.token},
             {"started_at", d.started_at},
             {"headless", d.headless}};
}

void from_json(const json &j, InstanceDescriptor &d) {
    d.name = j.value("name", "");
    d.pid = j.value("pid", std::int64_t{0});
    d.launch_kind = j.value("launch_kind", "editor");
    d.launch_target = j.value("launch_target", "");
    d.project_path = j.value("project_path", "");
    d.godot_version = j.value("godot_version", "");
    d.extension_version = j.value("extension_version", "");
    d.protocol_version = j.value("protocol_version", 1);
    d.application_path = j.value("application_path", "");
    d.endpoint = j.value("endpoint", "");
    d.token = j.value("token", "");
    d.started_at = j.value("started_at", std::int64_t{0});
    d.headless = j.value("headless", false);
}

json instance_info_json(const InstanceDescriptor &d) {
    json j = {{"name", d.name},
              {"processIdentifier", d.pid},
              {"launchKind", d.launch_kind},
              {"godot_version", d.godot_version},
              {"extension_version", d.extension_version},
              {"protocol_version", d.protocol_version},
              {"headless", d.headless}};
    if (!d.launch_target.empty())
        j["launchTarget"] = d.launch_target;
    if (!d.project_path.empty())
        j["projectPath"] = d.project_path;
    if (!d.application_path.empty())
        j["application_path"] = d.application_path;
    return j;
}

namespace registry {

namespace {

std::string read_file(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Creates the file only if it does not exist. Writes content into it.
bool create_exclusive(const fs::path &file, const std::string &content) {
#ifdef _WIN32
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
    return true;
#else
    int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    ssize_t n = ::write(fd, content.data(), content.size());
    (void)n;
    ::close(fd);
    return true;
#endif
}

void remove_quietly(const fs::path &file) {
    std::error_code ec;
    fs::remove(file, ec);
}

#ifdef _WIN32

std::string win32_error(const std::string &what, const fs::path &dir, DWORD code) {
    return what + " " + path_string(dir) + ": " + std::system_category().message(static_cast<int>(code));
}

/// Reads the TOKEN_USER data of this process. The SID points into `buffer`.
PSID current_user_sid(std::vector<BYTE> &buffer) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return nullptr;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    buffer.resize(size);
    const BOOL ok = size != 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size);
    CloseHandle(token);
    if (!ok)
        return nullptr;
    return reinterpret_cast<TOKEN_USER *>(buffer.data())->User.Sid;
}

/// Makes a DACL with one entry: full control for `user`, inherited by the
/// files and folders in the directory. The ACL is in `buffer`.
PACL make_owner_only_acl(PSID user, std::vector<BYTE> &buffer) {
    const DWORD size = static_cast<DWORD>(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD)) + GetLengthSid(user);
    buffer.assign(size, 0);
    PACL acl = reinterpret_cast<PACL>(buffer.data());
    if (!InitializeAcl(acl, size, ACL_REVISION))
        return nullptr;
    if (!AddAccessAllowedAceEx(acl, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE, FILE_ALL_ACCESS, user))
        return nullptr;
    return acl;
}

/// True if the DACL is protected (no inheritance from the parent) and its
/// only entry is the one that make_owner_only_acl() makes.
bool is_owner_only_dacl(PSECURITY_DESCRIPTOR descriptor, PACL dacl, PSID user) {
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(descriptor, &control, &revision) || !(control & SE_DACL_PROTECTED))
        return false;
    // No DACL at all gives access to everyone.
    if (!dacl || dacl->AceCount != 1)
        return false;
    void *ace = nullptr;
    if (!GetAce(dacl, 0, &ace))
        return false;
    const ACE_HEADER *header = static_cast<const ACE_HEADER *>(ace);
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE || header->AceFlags != (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE))
        return false;
    ACCESS_ALLOWED_ACE *allowed = static_cast<ACCESS_ALLOWED_ACE *>(ace);
    return allowed->Mask == FILE_ALL_ACCESS && EqualSid(&allowed->SidStart, user);
}

/// The Windows equivalent of mode 0700 and the owner check. The directory has
/// the descriptors (with the tokens) and the sockets, so only the current
/// user gets access. The entry is inherited, thus it also applies to the
/// files in the directory.
bool ensure_private_dir_win32(fs::path dir, std::string *error) {
    auto fail = [&](const std::string &message) {
        if (error)
            *error = message;
        return false;
    };
    // "C:\dir\" has no filename; use "C:\dir".
    if (!dir.has_filename() && dir.has_parent_path())
        dir = dir.parent_path();

    std::vector<BYTE> user_buffer, acl_buffer;
    PSID user = current_user_sid(user_buffer);
    if (!user)
        return fail("cannot read the user of this process: " + std::system_category().message(static_cast<int>(GetLastError())));
    PACL acl = make_owner_only_acl(user, acl_buffer);
    if (!acl)
        return fail(win32_error("cannot make the access list for", dir, GetLastError()));

    std::error_code ec;
    if (dir.has_parent_path()) {
        fs::create_directories(dir.parent_path(), ec);
        if (ec)
            return fail("cannot create " + path_string(dir.parent_path()) + ": " + ec.message());
    }
    // Create the directory with the DACL, so that there is no time in which
    // it has the permissions of its parent.
    SECURITY_DESCRIPTOR descriptor;
    if (!InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) ||
        !SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
        return fail(win32_error("cannot make the security descriptor for", dir, GetLastError()));
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = &descriptor;
    if (!CreateDirectoryW(dir.c_str(), &attributes) && GetLastError() != ERROR_ALREADY_EXISTS)
        return fail(win32_error("cannot create", dir, GetLastError()));

    // The directory was possibly there before. Examine it, the same as POSIX.
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR current = nullptr;
    DWORD rc = GetNamedSecurityInfoW(dir.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                     &owner, nullptr, &dacl, nullptr, &current);
    if (rc != ERROR_SUCCESS)
        return fail(win32_error("cannot read the permissions of", dir, rc));
    // A process with administrator rights makes objects that belong to the
    // Administrators group. This owner is permitted too.
    BYTE admins[SECURITY_MAX_SID_SIZE];
    DWORD admins_size = sizeof(admins);
    const bool have_admins = CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admins, &admins_size) != 0;
    const bool owner_ok = owner && (EqualSid(owner, user) || (have_admins && EqualSid(owner, admins)));
    const bool dacl_ok = owner_ok && is_owner_only_dacl(current, dacl, user);
    LocalFree(current);
    if (!owner_ok)
        return fail("runtime directory " + path_string(dir) + " belongs to another user");
    if (dacl_ok)
        return true;

    // An older xo made the directory, or the user did. Replace the DACL. The
    // system also replaces the inherited entries of the files in it.
    std::wstring name = dir.wstring();
    rc = SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                               nullptr, nullptr, acl, nullptr);
    if (rc != ERROR_SUCCESS)
        return fail(win32_error("cannot set owner-only permissions on", dir, rc));
    return true;
}

#endif // _WIN32

} // namespace

fs::path runtime_dir() {
    if (auto overridden = get_env("XO_RUNTIME_DIR"))
        return u8path(*overridden);
#ifdef _WIN32
    if (auto local = get_env("LOCALAPPDATA"))
        return u8path(*local) / "xo" / "run";
    return fs::temp_directory_path() / "xo" / "run";
#elif defined(__APPLE__)
    // Kept short: sun_path allows only 104 bytes on macOS.
    if (auto home = get_env("HOME"))
        return u8path(*home) / "Library" / "Caches" / "xo" / "run";
    return fs::path("/tmp") / ("xo-" + std::to_string(getuid()));
#else
    if (auto xdg = get_env("XDG_RUNTIME_DIR"))
        return u8path(*xdg) / "xo";
    if (auto home = get_env("HOME"))
        return u8path(*home) / ".cache" / "xo" / "run";
    return fs::path("/tmp") / ("xo-" + std::to_string(getuid()));
#endif
}

bool ensure_runtime_dir(std::string *error) {
    fs::path dir = runtime_dir();
#ifdef _WIN32
    return ensure_private_dir_win32(dir, error);
#else
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        if (error)
            *error = "cannot create " + path_string(dir) + ": " + ec.message();
        return false;
    }
    ::chmod(dir.c_str(), 0700);
    struct stat st;
    if (::stat(dir.c_str(), &st) == 0 && st.st_uid != getuid()) {
        if (error)
            *error = "runtime directory " + path_string(dir) + " belongs to another user";
        return false;
    }
    return true;
#endif
}

fs::path descriptor_path(const std::string &name) { return runtime_dir() / (name + ".json"); }
fs::path socket_path(const std::string &name) { return runtime_dir() / (name + ".sock"); }
fs::path lock_path(const std::string &name) { return runtime_dir() / (name + ".lock"); }
fs::path log_path(const std::string &name) { return runtime_dir() / (name + ".log"); }

bool entry_exists(const fs::path &path) {
#ifdef _WIN32
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0;
#endif
}

std::int64_t current_pid() {
#ifdef _WIN32
    return static_cast<std::int64_t>(GetCurrentProcessId());
#else
    return static_cast<std::int64_t>(getpid());
#endif
}

bool pid_alive(std::int64_t pid) {
    if (pid <= 0)
        return false;
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h)
        return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0)
        return true;
    return errno == EPERM;
#endif
}

bool write_descriptor(const InstanceDescriptor &d, std::string *error) {
    if (!ensure_runtime_dir(error))
        return false;
    fs::path target = descriptor_path(d.name);
    fs::path tmp = target;
    tmp += ".tmp" + std::to_string(current_pid());
    remove_quietly(tmp);
    const std::string content = json(d).dump(2);
    if (!create_exclusive(tmp, content)) {
        if (error)
            *error = "cannot write " + path_string(tmp);
        return false;
    }
    std::error_code ec;
    fs::rename(tmp, target, ec);
    if (ec) {
        remove_quietly(tmp);
        if (error)
            *error = "cannot rename descriptor: " + ec.message();
        return false;
    }
    return true;
}

std::optional<InstanceDescriptor> read_descriptor(const fs::path &file) {
    const std::string text = read_file(file);
    if (text.empty())
        return std::nullopt;
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        return std::nullopt;
    InstanceDescriptor d = j.get<InstanceDescriptor>();
    if (d.name.empty())
        return std::nullopt;
    return d;
}

// ---------------------------------------------------------------------------
// Name locks

NameLock::~NameLock() { release(); }

NameLock::NameLock(NameLock &&other) noexcept { *this = std::move(other); }

NameLock &NameLock::operator=(NameLock &&other) noexcept {
    if (this != &other) {
        release();
        name_ = std::move(other.name_);
#ifdef _WIN32
        handle_ = other.handle_;
        other.handle_ = nullptr;
#else
        fd_ = other.fd_;
        other.fd_ = -1;
#endif
    }
    return *this;
}

#ifdef _WIN32

bool NameLock::held() const { return handle_ != nullptr; }

// Nobody can delete or replace a file while we hold it open with no sharing.
bool NameLock::still_owned() const { return held(); }

void NameLock::release() {
    // The handle has FILE_FLAG_DELETE_ON_CLOSE, so closing it deletes the file.
    if (handle_)
        CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
}

NameLock try_lock(const std::string &name) {
    NameLock lock;
    if (!ensure_runtime_dir(nullptr))
        return lock;
    // Share mode 0 is the lock: nobody else can open the file while we hold it.
    // The kernel closes the handle when the process ends, and DELETE_ON_CLOSE
    // then deletes the file. The handle is not inherited by child processes.
    HANDLE h = CreateFileW(lock_path(name).c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return lock;
    const std::string pid_text = std::to_string(current_pid());
    DWORD written = 0;
    WriteFile(h, pid_text.data(), static_cast<DWORD>(pid_text.size()), &written, nullptr);
    SetEndOfFile(h);
    lock.name_ = name;
    lock.handle_ = h;
    return lock;
}

bool lock_held(const std::string &name) {
    HANDLE h = CreateFileW(lock_path(name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return false;
    }
    // A sharing violation means a live owner. Access denied means the owner is
    // closing it right now (delete pending); count it as held.
    const DWORD code = GetLastError();
    return code == ERROR_SHARING_VIOLATION || code == ERROR_ACCESS_DENIED;
}

#else

bool NameLock::held() const { return fd_ >= 0; }

bool NameLock::still_owned() const {
    if (fd_ < 0)
        return false;
    struct stat mine, on_disk;
    if (::fstat(fd_, &mine) != 0 || ::stat(lock_path(name_).c_str(), &on_disk) != 0)
        return false;
    return mine.st_dev == on_disk.st_dev && mine.st_ino == on_disk.st_ino;
}

void NameLock::release() {
    // Closing the descriptor releases the flock.
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
}

NameLock try_lock(const std::string &name) {
    NameLock lock;
    if (!ensure_runtime_dir(nullptr))
        return lock;
    const fs::path path = lock_path(name);
    // A reader that checks the lock holds a shared flock for a moment, so a
    // failure can be short. Try a few times before we say the name is in use.
    constexpr int kAttempts = 5;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        // O_CLOEXEC: Godot starts game processes. If they inherit the
        // descriptor, they keep the lock after the editor dies.
        int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0)
            return lock;
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            const int e = errno;
            ::close(fd);
            if (e != EWOULDBLOCK)
                return lock;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        lock.name_ = name;
        lock.fd_ = fd;
        // The previous owner or a pruner can unlink the file after we open it
        // and before we lock it. Then we hold a lock on a deleted file; try again.
        if (!lock.still_owned()) {
            lock.release();
            lock.name_.clear();
            continue;
        }
        const std::string pid_text = std::to_string(current_pid());
        if (::ftruncate(fd, 0) == 0) {
            ssize_t n = ::pwrite(fd, pid_text.data(), pid_text.size(), 0);
            (void)n;
        }
        return lock;
    }
    return lock;
}

bool lock_held(const std::string &name) {
    int fd = ::open(lock_path(name).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return false;
    const bool held = ::flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(fd);
    return held;
}

#endif

// ---------------------------------------------------------------------------
// Registry

namespace {

/// Deletes the descriptor, socket and lock file of a name whose lock we hold.
void remove_files(NameLock &lock) {
    if (lock.still_owned()) {
        remove_quietly(descriptor_path(lock.name()));
        remove_quietly(socket_path(lock.name()));
#ifndef _WIN32
        // Unlink before we release: a process that waits for this file then
        // sees that it is gone and opens a new one (see try_lock).
        remove_quietly(lock_path(lock.name()));
#endif
    }
    lock.release();
}

/// "godot-1.json.tmp123" -> 123, or 0 if the name has another form.
std::int64_t temp_descriptor_pid(const std::string &filename) {
    const auto at = filename.rfind(".json.tmp");
    if (at == std::string::npos)
        return 0;
    const std::string digits = filename.substr(at + 9);
    if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    try {
        return std::stoll(digits);
    } catch (...) {
        return 0;
    }
}

} // namespace

bool prune(const std::string &name) {
    NameLock lock = try_lock(name);
    if (!lock.held())
        return false;
    remove_files(lock);
    return true;
}

std::vector<InstanceDescriptor> list(bool do_prune) {
    std::vector<InstanceDescriptor> out;
    std::error_code ec;
    fs::path dir = runtime_dir();
    if (!fs::is_directory(dir, ec))
        return out;

    std::vector<fs::path> entries;
    for (const auto &entry : fs::directory_iterator(dir, ec))
        entries.push_back(entry.path());
    auto has_descriptor = [&](const std::string &stem) {
        return std::find(entries.begin(), entries.end(), descriptor_path(stem)) != entries.end();
    };

    for (const auto &path : entries) {
        const std::string ext = path_string(path.extension());
        const std::string stem = path_string(path.stem());
        if (ext == ".json") {
            if (!lock_held(stem)) {
                if (do_prune)
                    prune(stem);
                continue;
            }
            auto d = read_descriptor(path);
            if (d && d->name == stem)
                out.push_back(std::move(*d));
        } else if (!do_prune) {
            continue;
        } else if ((ext == ".lock" || ext == ".sock") && !has_descriptor(stem)) {
            // Left behind by a crash before the descriptor was written. A live
            // editor that is still starting holds the lock, so we skip it.
            if (!lock_held(stem))
                prune(stem);
        } else if (auto pid = temp_descriptor_pid(path_string(path.filename())); pid > 0 && !pid_alive(pid)) {
            // Left behind by a crash between write and rename.
            remove_quietly(path);
        }
    }
    std::sort(out.begin(), out.end(), [](const InstanceDescriptor &a, const InstanceDescriptor &b) {
        // Natural order so godot-10 follows godot-9.
        if (a.name.size() != b.name.size() && a.name.rfind("godot-", 0) == 0 && b.name.rfind("godot-", 0) == 0)
            return a.name.size() < b.name.size();
        return a.name < b.name;
    });
    return out;
}

std::optional<InstanceDescriptor> find(const std::string &name) {
    auto d = read_descriptor(descriptor_path(name));
    if (!d)
        return std::nullopt;
    if (!lock_held(name)) {
        prune(name);
        return std::nullopt;
    }
    return d;
}

NameLock reserve_name(const std::string &preferred, std::string *error) {
    if (!ensure_runtime_dir(error))
        return {};
    if (!preferred.empty()) {
        NameLock lock = try_lock(preferred);
        if (!lock.held() && error)
            *error = "instance name '" + preferred + "' is already in use";
        return lock;
    }
    for (int n = 1; n < 10000; ++n) {
        NameLock lock = try_lock("godot-" + std::to_string(n));
        if (lock.held())
            return lock;
    }
    if (error)
        *error = "no free instance name";
    return {};
}

std::string next_free_name() {
    for (int n = 1; n < 10000; ++n) {
        const std::string name = "godot-" + std::to_string(n);
        if (!lock_held(name))
            return name;
    }
    return "godot-" + std::to_string(current_pid());
}

void remove_instance(NameLock &lock) { remove_files(lock); }

std::string generate_token() {
    std::random_device rd;
    static const char *hex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (int i = 0; i < 8; ++i) {
        std::uint32_t v = rd();
        for (int b = 0; b < 8; ++b) {
            out.push_back(hex[v & 0xf]);
            v >>= 4;
        }
    }
    return out;
}

bool token_equals(const std::string &a, const std::string &b) {
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

} // namespace registry
} // namespace xo
