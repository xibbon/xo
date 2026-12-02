// Windows only: the runtime directory must give access to the current user
// and to no other account (the equivalent of mode 0700).
#ifdef _WIN32

#include <doctest.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>
#undef near
#undef far

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "paths.hpp"
#include "registry.hpp"

namespace fs = std::filesystem;
using namespace xo;

namespace {

struct AceInfo {
    BYTE type = 0;
    BYTE flags = 0;
    DWORD mask = 0;
    std::string sid;
};

struct DaclInfo {
    bool ok = false;
    bool is_protected = false;
    std::vector<AceInfo> aces;
};

std::string sid_string(PSID sid) {
    LPSTR text = nullptr;
    if (!ConvertSidToStringSidA(sid, &text))
        return "";
    std::string out = text;
    LocalFree(text);
    return out;
}

std::string current_user() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return "";
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    std::string out;
    if (size != 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size))
        out = sid_string(reinterpret_cast<TOKEN_USER *>(buffer.data())->User.Sid);
    CloseHandle(token);
    return out;
}

/// Reads the DACL with the Win32 API, not with the code of the registry.
DaclInfo read_dacl(const fs::path &path) {
    DaclInfo info;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr,
                              &descriptor) != ERROR_SUCCESS)
        return info;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (dacl && GetSecurityDescriptorControl(descriptor, &control, &revision)) {
        info.ok = true;
        info.is_protected = (control & SE_DACL_PROTECTED) != 0;
        for (DWORD i = 0; i < dacl->AceCount; ++i) {
            void *ace = nullptr;
            if (!GetAce(dacl, i, &ace)) {
                info.ok = false;
                break;
            }
            const ACE_HEADER *header = static_cast<const ACE_HEADER *>(ace);
            AceInfo entry;
            entry.type = header->AceType;
            entry.flags = header->AceFlags;
            if (header->AceType == ACCESS_ALLOWED_ACE_TYPE) {
                ACCESS_ALLOWED_ACE *allowed = static_cast<ACCESS_ALLOWED_ACE *>(ace);
                entry.mask = allowed->Mask;
                entry.sid = sid_string(&allowed->SidStart);
            }
            info.aces.push_back(entry);
        }
    }
    LocalFree(descriptor);
    return info;
}

/// The directory entry: protected, and one "allow all" entry for the user
/// that the files and folders inherit.
void check_private_dir(const fs::path &dir) {
    const DaclInfo info = read_dacl(dir);
    REQUIRE(info.ok);
    CHECK(info.is_protected);
    REQUIRE(info.aces.size() == 1);
    CHECK(info.aces[0].type == ACCESS_ALLOWED_ACE_TYPE);
    CHECK(info.aces[0].flags == (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE));
    CHECK(info.aces[0].mask == FILE_ALL_ACCESS);
    CHECK(info.aces[0].sid == current_user());
}

/// A file in the directory: only the entry that it inherits.
void check_private_file(const fs::path &file) {
    const DaclInfo info = read_dacl(file);
    REQUIRE(info.ok);
    REQUIRE(info.aces.size() == 1);
    CHECK(info.aces[0].type == ACCESS_ALLOWED_ACE_TYPE);
    CHECK((info.aces[0].flags & INHERITED_ACE) != 0);
    CHECK(info.aces[0].mask == FILE_ALL_ACCESS);
    CHECK(info.aces[0].sid == current_user());
}

/// A parent folder in %TEMP%, and XO_RUNTIME_DIR set to <parent>\run.
struct RuntimeDirEnv {
    fs::path parent;
    fs::path dir;
    RuntimeDirEnv() {
        parent = fs::temp_directory_path() / ("xo-acl-" + std::to_string(registry::current_pid()) + "-" +
                                              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(parent);
        dir = parent / "run";
        _putenv_s("XO_RUNTIME_DIR", path_string(dir).c_str());
    }
    ~RuntimeDirEnv() {
        std::error_code ec;
        fs::remove_all(parent, ec);
        _putenv_s("XO_RUNTIME_DIR", "");
    }
};

} // namespace

TEST_CASE("a new runtime directory gives access to the current user only") {
    RuntimeDirEnv env;
    REQUIRE_FALSE(current_user().empty());
    // The parent has the usual entries of %TEMP%, thus the test is not empty.
    const DaclInfo parent = read_dacl(env.parent);
    REQUIRE(parent.ok);
    CHECK_FALSE(parent.is_protected);

    std::string error;
    REQUIRE_MESSAGE(registry::ensure_runtime_dir(&error), error);
    check_private_dir(env.dir);

    // A file that xo makes in the directory inherits the entry.
    const fs::path file = env.dir / "new.json";
    std::ofstream(file) << "{}";
    check_private_file(file);

    // A second call changes nothing.
    REQUIRE_MESSAGE(registry::ensure_runtime_dir(&error), error);
    check_private_dir(env.dir);
    check_private_file(file);
}

TEST_CASE("a runtime directory that exists gets the owner-only entry") {
    RuntimeDirEnv env;
    // An older xo made the directory with the permissions of its parent.
    fs::create_directories(env.dir);
    const fs::path file = env.dir / "old.json";
    std::ofstream(file) << "{}";
    const DaclInfo before = read_dacl(env.dir);
    REQUIRE(before.ok);
    CHECK_FALSE(before.is_protected);

    std::string error;
    REQUIRE_MESSAGE(registry::ensure_runtime_dir(&error), error);
    check_private_dir(env.dir);
    // The file that was there gets the inherited entry too.
    check_private_file(file);
}

TEST_CASE("a runtime directory path with a separator at the end") {
    RuntimeDirEnv env;
    _putenv_s("XO_RUNTIME_DIR", (path_string(env.dir) + "\\").c_str());
    std::string error;
    REQUIRE_MESSAGE(registry::ensure_runtime_dir(&error), error);
    check_private_dir(env.dir);
}

#endif // _WIN32
