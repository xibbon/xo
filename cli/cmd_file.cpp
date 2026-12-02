// file verbs (port of CommandsXo/xoCmdFile.swift).
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>

#include "base64.hpp"
#include "commands.hpp"
#include "context.hpp"
#include "paths.hpp"

namespace xo::cli {

namespace {

/// An absolute, normal local path. The editor resolves paths from its own
/// working directory, so the CLI sends absolute paths.
std::string absolute_local_path(const std::string &path) {
    if (path.empty())
        return path;
    return path_string(std::filesystem::absolute(u8path(path)).lexically_normal());
}

Fields transfer_fields(const json &r) { return fields_of(r, {"godot_path", "local_path", "byte_count"}); }

void add_search(CLI::App *file) {
    struct Args {
        std::string name, type, path;
        std::vector<std::string> ext;
        int limit = 200;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = file->add_subcommand("search", "Find project files by name, resource type, path, or extension.");
    cmd->add_option("--name", a->name, "File name glob, such as 'player*' or '*.tscn' (case-insensitive).");
    cmd->add_option("--type", a->type, "Resource type; subclasses match (Texture2D finds CompressedTexture2D).");
    cmd->add_option("--path", a->path, "Case-insensitive substring of the res:// path.");
    cmd->add_option("--ext", a->ext, "Extensions to include, such as gd tscn png.");
    cmd->add_option("--limit", a->limit, "Maximum files to return.")->capture_default_str();
    cmd->callback([a] {
        proto::FileSearchRequest req;
        if (!a->name.empty())
            req.name = a->name;
        if (!a->type.empty())
            req.type = a->type;
        if (!a->path.empty())
            req.path = a->path;
        req.extensions = a->ext;
        req.limit = a->limit;
        json result = call<proto::method::fileSearch>(req);
        if (options().format() == OutputFormat::Json) {
            print_json(result);
            return;
        }
        std::vector<Fields> rows;
        for (const auto &f : result.value("files", json::array()))
            rows.push_back(fields_of(f, {"path", "type", "size"}));
        print_list(result.value("files", json::array()), rows);
        if (result.value("truncated", false))
            diag("truncated at --limit " + std::to_string(a->limit));
    });
}

void add_scan(CLI::App *file) {
    struct Args {
        bool wait = false;
        double timeout = 60;
        std::vector<std::string> paths;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = file->add_subcommand(
        "scan", "Rescan the project filesystem so new or changed files are imported and script classes registered.");
    cmd->add_flag("--wait", a->wait, "Wait for the scan to finish (up to --timeout seconds).");
    cmd->add_option("--timeout", a->timeout, "Seconds to wait with --wait.")->capture_default_str();
    cmd->add_option("--path", a->paths, "With --wait, also wait until these res:// paths are imported and loadable.")
        ->allow_extra_args(false)
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);
    cmd->callback([a] {
        proto::FileScanRequest req;
        req.wait = a->wait;
        if (!a->paths.empty())
            req.paths = a->paths;
        const double seconds = std::min(std::max(a->timeout, 0.0), 3600.0);
        req.timeout_ms = static_cast<std::int64_t>(seconds * 1000);
        const int timeout = std::max(options().timeout_ms, static_cast<int>(seconds * 1000) + 5000);
        json result = call<proto::method::fileScan>(req, std::nullopt, a->wait ? timeout : -1);
        json f = result;
        auto joined = [](const json &list) {
            std::string out;
            for (const auto &v : list)
                out += (out.empty() ? "" : ", ") + v.get<std::string>();
            return out;
        };
        f["script_classes_added"] = joined(result.value("script_classes_added", json::array()));
        f["script_classes_removed"] = joined(result.value("script_classes_removed", json::array()));
        print_object(result, fields_of(f, {"scanning", "duration_ms", "script_classes_added", "script_classes_removed"}));
    });
}

void add_reimport(CLI::App *file) {
    auto paths = std::make_shared<std::vector<std::string>>();
    auto *cmd = file->add_subcommand(
        "reimport", "Reimport assets and report which paths were imported, not importable, or missing.");
    cmd->add_option("paths", *paths, "res:// paths of the assets.")->required();
    cmd->callback([paths] {
        proto::FileReimportRequest req;
        req.paths = *paths;
        json result = call<proto::method::fileReimport>(req);
        const json entries = result.value("entries", json::array());
        std::vector<Fields> rows;
        for (const auto &e : entries)
            rows.push_back(fields_of(e, {"path", "status", "type"}));
        print_list(entries, rows);
    });
}

/// `file send` and `file get` normally let the editor copy the file on its
/// own machine: the request carries a local path. Over a TCP --connect that
/// path is on another machine, so the bytes travel in the request or reply
/// (`content`). A Unix socket is always on this machine.
bool editor_is_remote() { return resolve_instance().endpoint.rfind("tcp:", 0) == 0; }

/// An extension older than Phase 4 ignores `content` and `inline`: it copies
/// the file on its own machine, at the client's path. So an inline transfer
/// needs the "file_inline" feature in the hello reply.
void require_inline_transfer() {
    RpcClient client;
    connect_instance(client);
    const json features = client.hello().value("features", json::array());
    if (std::find(features.begin(), features.end(), "file_inline") == features.end())
        throw XoError("The xo extension in this editor cannot transfer files over --connect. Update it with "
                      "`xo addon install` on the editor machine, then restart the editor.");
}

std::string too_large(std::uint64_t size, const std::string &path) {
    return "File is too large to transfer inline (" + std::to_string(size) + " bytes, the limit is " +
           std::to_string(kMaxInlineFileSize) + "): " + path + ". Copy it with scp, or run xo on the editor machine.";
}

void add_send(CLI::App *file) {
    struct Args {
        std::string local, godot;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = file->add_subcommand("send", "Copy a local file into the active Godot project.");
    cmd->add_option("local-path", a->local, "Local source path.")->required();
    cmd->add_option("godot-target-path", a->godot, "Godot destination path, such as res://foo/bar.png.")->required();
    cmd->footer("Over a TCP --connect, the file contents go in the request (up to 32 MiB).");
    cmd->callback([a] {
        proto::FileSendRequest req;
        req.local_path = absolute_local_path(a->local);
        req.godot_path = a->godot;
        if (editor_is_remote()) {
            require_inline_transfer();
            const auto local = u8path(req.local_path);
            std::error_code ec;
            if (!std::filesystem::is_regular_file(local, ec))
                throw XoError("Local source file not found: " + req.local_path);
            const auto size = std::filesystem::file_size(local, ec);
            if (size > kMaxInlineFileSize)
                throw XoError(too_large(size, req.local_path));
            std::ifstream in(local, std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (in.bad())
                throw XoError("Could not read " + req.local_path);
            req.content = base64_encode(bytes);
        }
        json result = call<proto::method::fileSend>(req);
        print_object(result, transfer_fields(result));
    });
}

void add_get(CLI::App *file) {
    struct Args {
        std::string godot, local;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = file->add_subcommand("get", "Copy a file out of the active Godot project.");
    cmd->add_option("godot-path", a->godot, "Godot source path, such as res://foo/bar.png.")->required();
    cmd->add_option("local-target-path", a->local, "Local destination path.")->required();
    cmd->footer("Over a TCP --connect, the file contents come in the reply (up to 32 MiB).");
    cmd->callback([a] {
        proto::FileGetRequest req;
        req.godot_path = a->godot;
        req.local_path = absolute_local_path(a->local);
        req.inline_ = editor_is_remote();
        if (req.inline_)
            require_inline_transfer();
        json result = call<proto::method::fileGet>(req);
        if (req.inline_) {
            // Never replace the local file with a reply that has no content.
            const auto content = result.find("content");
            if (content == result.end() || !content->is_string())
                throw XoError("The editor did not send the file contents; " + req.local_path + " is not changed.");
            const std::string bytes = base64_decode(content->get<std::string>());
            if (result.contains("byte_count") && result["byte_count"].is_number_integer() &&
                result["byte_count"].get<std::int64_t>() != static_cast<std::int64_t>(bytes.size()))
                throw XoError("The editor sent " + std::to_string(bytes.size()) + " bytes, but the file has " +
                              std::to_string(result["byte_count"].get<std::int64_t>()) + "; " + req.local_path +
                              " is not changed.");
            const auto local = u8path(req.local_path);
            std::error_code ec;
            if (std::filesystem::is_directory(local, ec))
                throw XoError("Destination path is a directory: " + req.local_path);
            if (local.has_parent_path())
                std::filesystem::create_directories(local.parent_path(), ec);
            std::ofstream out(local, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            out.close();
            if (!out)
                throw XoError("Could not write " + req.local_path);
            result.erase("content");
            result["local_path"] = req.local_path;
        }
        print_object(result, transfer_fields(result));
    });
}

void add_save(CLI::App *file) {
    auto path = std::make_shared<std::string>();
    auto *cmd = file->add_subcommand("save", "Save an open file in the editor.");
    cmd->add_option("godot-path", *path, "Godot file path, such as res://foo/bar.gd.")->required();
    cmd->callback([path] {
        proto::FileSaveRequest req;
        req.path = *path;
        json result = call<proto::method::fileSave>(req);
        print_object(result, fields_of(result, {"path", "resolved_path"}));
    });
}

void add_read(CLI::App *file) {
    struct Args {
        std::string path;
        std::int64_t offset = 0;
        std::optional<std::int64_t> limit;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = file->add_subcommand("read", "Read a file from the active Godot project.");
    cmd->add_option("godot-path", a->path, "Godot source path, such as res://foo/bar.gd.")->required();
    cmd->add_option("--offset", a->offset, "Number of lines to skip before reading.")->capture_default_str();
    cmd->add_option("--limit", a->limit, "Maximum number of lines to read.");
    cmd->callback([a] {
        if (a->offset < 0)
            throw XoError("--offset must be 0 or greater", exit_code::Usage);
        if (a->limit && *a->limit < 0)
            throw XoError("--limit must be 0 or greater", exit_code::Usage);
        proto::FileReadRequest req;
        req.path = a->path;
        req.offset = a->offset;
        req.limit = a->limit;
        json result = call<proto::method::fileRead>(req);
        if (options().format() == OutputFormat::Json) {
            print_json(result);
            return;
        }
        const std::string content = result.value("content", "");
        std::cout << content;
        if (content.empty() || content.back() != '\n')
            std::cout << "\n";
    });
}

void add_edit(CLI::App *file) {
    struct Args {
        std::string path;
        std::vector<std::string> old_text, new_text;
    };
    auto a = std::make_shared<Args>();
    auto *cmd = file->add_subcommand("edit", "One or more targeted replacements. Each edit is matched against the "
                                             "original file, not incrementally. Do not include overlapping or nested "
                                             "edits.");
    cmd->add_option("godot-path", a->path, "Godot file path to edit, such as res://player/player.gd.")->required();
    cmd->add_option("--old-text,--oldText", a->old_text,
                    "Exact text for one targeted replacement. It must be unique in the original file and must not "
                    "overlap with any other old text in the same call.")
        ->allow_extra_args(false)
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);
    cmd->add_option("--new-text,--newText", a->new_text, "Replacement text for this targeted edit.")
        ->allow_extra_args(false)
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);
    cmd->callback([a] {
        if (a->old_text.empty())
            throw XoError("Provide at least one --old-text/--new-text pair", exit_code::Usage);
        if (a->old_text.size() != a->new_text.size())
            throw XoError("Each --old-text must have a matching --new-text", exit_code::Usage);
        for (const auto &t : a->old_text) {
            if (t.empty())
                throw XoError("--old-text values may not be empty", exit_code::Usage);
        }
        proto::FileEditRequest req;
        req.path = a->path;
        for (std::size_t i = 0; i < a->old_text.size(); ++i)
            req.edits.push_back({a->old_text[i], a->new_text[i]});
        json result = call<proto::method::fileEdit>(req);
        print_object(result, fields_of(result, {"path", "resolved_path", "edits_applied"}));
    });
}

} // namespace

void add_file_commands(CLI::App &app) {
    auto *file = app.add_subcommand("file", "Send, receive, edit files from Godot.");
    file->require_subcommand(1);
    add_send(file);
    add_get(file);
    add_save(file);
    add_read(file);
    add_edit(file);
    add_search(file);
    add_scan(file);
    add_reimport(file);
}

} // namespace xo::cli
