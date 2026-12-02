// File-based instance registry. It replaces the macOS XogotBroker: each editor
// writes <runtime>/<name>.json and listens on <runtime>/<name>.sock.
//
// Liveness: each editor holds an OS lock on <runtime>/<name>.lock for as long as
// it runs (flock on POSIX, an exclusive handle on Windows). The kernel releases
// the lock when the process ends, also on a crash. An entry whose lock is free
// is stale. The pid is only information: the OS can give it to a new process.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "protocol.hpp"

namespace xo {

struct InstanceDescriptor {
    std::string name;
    std::int64_t pid = 0;
    std::string launch_kind = "editor";
    std::string launch_target;
    std::string project_path;
    std::string godot_version;
    std::string extension_version;
    int protocol_version = kProtocolVersion;
    std::string application_path;
    /// "unix:<path>" or "tcp:<host>:<port>".
    std::string endpoint;
    std::string token;
    std::int64_t started_at = 0;
    bool headless = false;
};

void to_json(json &j, const InstanceDescriptor &d);
void from_json(const json &j, InstanceDescriptor &d);

/// Instance info as the wire and `xo list` show it. Key names match the Swift
/// XogotInstanceInfo Codable keys, and new keys use snake_case. The token is left out.
json instance_info_json(const InstanceDescriptor &d);

namespace registry {

/// The per-user runtime directory. XO_RUNTIME_DIR overrides it (used by tests).
std::filesystem::path runtime_dir();

/// Creates the runtime directory with owner-only access.
bool ensure_runtime_dir(std::string *error);

std::filesystem::path descriptor_path(const std::string &name);
std::filesystem::path socket_path(const std::string &name);
std::filesystem::path lock_path(const std::string &name);
std::filesystem::path log_path(const std::string &name);

/// True when a directory entry exists at the path, without following it. On
/// Windows an AF_UNIX socket file is a reparse point that cannot be opened, so
/// std::filesystem::exists() fails on it.
bool entry_exists(const std::filesystem::path &path);

bool pid_alive(std::int64_t pid);
std::int64_t current_pid();

/// Holds the OS lock on <name>.lock. Move-only. The destructor releases the
/// lock but keeps the files; use remove_instance() to delete them.
class NameLock {
public:
    NameLock() = default;
    ~NameLock();
    NameLock(NameLock &&other) noexcept;
    NameLock &operator=(NameLock &&other) noexcept;
    NameLock(const NameLock &) = delete;
    NameLock &operator=(const NameLock &) = delete;

    bool held() const;
    const std::string &name() const { return name_; }

    /// True while <name>.lock on disk is still the file this lock holds. It is
    /// false if something deleted or replaced the file.
    bool still_owned() const;

    void release();

private:
    friend NameLock try_lock(const std::string &name);
    std::string name_;
#ifdef _WIN32
    void *handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

/// Takes the lock on <name>.lock without waiting. Returns a lock that is not
/// held if another process (or another NameLock in this process) holds it.
NameLock try_lock(const std::string &name);

/// True if a live process holds the lock on <name>.lock.
bool lock_held(const std::string &name);

/// Writes the descriptor atomically with owner-only permissions.
bool write_descriptor(const InstanceDescriptor &d, std::string *error);
std::optional<InstanceDescriptor> read_descriptor(const std::filesystem::path &file);

/// Live instances sorted by name. When prune is true, stale entries and
/// leftover files (orphan .lock and .sock files, temporary descriptors) are deleted.
std::vector<InstanceDescriptor> list(bool prune = true);
std::optional<InstanceDescriptor> find(const std::string &name);

/// Reserves an instance name by locking <name>.lock. When preferred is empty,
/// the lowest free "godot-N" is used. Returns a lock that is not held on failure.
NameLock reserve_name(const std::string &preferred, std::string *error);

/// The lowest "godot-N" that no live process holds, without reserving it.
/// `xo launch` passes it to the editor through XO_INSTANCE_NAME.
std::string next_free_name();

/// Deletes the descriptor, socket and lock file of the name, then releases the
/// lock. It deletes nothing if the lock file on disk is no longer ours.
void remove_instance(NameLock &lock);

/// Deletes the files of a stale instance. It takes the lock first, so it does
/// nothing (and returns false) if a live process holds the name.
bool prune(const std::string &name);

/// A random hex token of 32 bytes.
std::string generate_token();

/// Constant-time comparison.
bool token_equals(const std::string &a, const std::string &b);

} // namespace registry
} // namespace xo
