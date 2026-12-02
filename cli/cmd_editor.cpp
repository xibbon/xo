// editor verbs (port of CommandsXo/xoCmdEditor.swift).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <thread>

#include "base64.hpp"
#include "commands.hpp"
#include "context.hpp"
#include "paths.hpp"

namespace xo::cli {

namespace {

std::string trimmed(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string markdown_escaped(const std::string &s) {
    std::string out;
    for (char c : s)
        out += c == '|' ? std::string("\\|") : std::string(1, c);
    return out;
}

// ---------------------------------------------------------------------------
// Output log

/// Swift encodes dates as seconds since 2001-01-01. The table shows ISO 8601.
std::string iso8601(double reference_seconds) {
    const double unix_seconds = reference_seconds + 978307200.0;
    const auto whole = static_cast<std::time_t>(std::floor(unix_seconds));
    const int millis = static_cast<int>((unix_seconds - std::floor(unix_seconds)) * 1000.0);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &whole);
#else
    gmtime_r(&whole, &tm);
#endif
    char buf[40];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, millis);
    return buf;
}

std::string location_text(const json &loc) {
    if (!loc.is_object())
        return "";
    return loc.value("file", "") + ":" + std::to_string(loc.value("line", 0));
}

} // namespace

Fields console_entry_fields(const json &e) {
    std::string frames;
    for (const auto &f : e.value("frames", json::array()))
        frames += (frames.empty() ? "" : " <- ") + f.value("function", "") + " (" + location_text(f) + ")";
    return {
        {"date", e.contains("date") ? iso8601(e["date"].get<double>()) : ""},
        {"kind", field_text(e.value("kind", json(nullptr)))},
        {"message", field_text(e.value("message", json(nullptr)))},
        {"location", location_text(e.value("location", json(nullptr)))},
        {"is_warning", field_text(e.value("is_warning", json(nullptr)))},
        {"index", field_text(e.value("index", json(nullptr)))},
        {"source", field_text(e.value("source", json(nullptr)))},
        {"frames", frames},
    };
}

namespace {

void print_console_entries(const json &entries) {
    std::vector<Fields> rows;
    for (const auto &e : entries)
        rows.push_back(console_entry_fields(e));
    if (rows.empty()) {
        // print_list prints nothing for no rows; keep the header like Swift.
        rows.push_back(console_entry_fields(json::object()));
        const Fields &header = rows.front();
        if (options().format() == OutputFormat::Table) {
            for (std::size_t i = 0; i < header.size(); ++i)
                std::cout << (i ? "\t" : "") << header[i].first;
            std::cout << "\n";
        } else if (options().format() == OutputFormat::Markdown) {
            std::cout << "|";
            for (const auto &f : header)
                std::cout << " " << f.first << " |";
            std::cout << "\n|";
            for (std::size_t i = 0; i < header.size(); ++i)
                std::cout << " --- |";
            std::cout << "\n";
        }
        return;
    }
    print_list(entries, rows);
}

void add_output_command(CLI::App *editor) {
    struct OutputArgs {
        int limit = 100;
        std::optional<std::int64_t> since;
        std::string source;
        bool details = false;
        bool previous_run = false;
        bool follow = false;
    };
    auto a = std::make_shared<OutputArgs>();
    auto *output = editor->add_subcommand("output", "Show the editor Output panel log.");
    output->footer("Returns what the editor's Output panel shows: print() output, engine warnings and errors. "
                   "No debug session is needed. `xo debug console` reads the same log.");
    output->add_option("--limit", a->limit, "Maximum rows to return.")->capture_default_str();
    output->add_option("--since", a->since, "Opaque cursor from a previous reply; only newer entries are returned.");
    output->add_option("--source", a->source, "editor (default), automation (xo requests and replies), or all.");
    output->add_flag("--details", a->details, "Include stack frames for errors.");
    output->add_flag("--previous-run", a->previous_run,
                     "Read the Output panel as it was before the current game run started.");
    output->add_flag("--follow", a->follow, "Keep printing new entries until interrupted.");
    output->callback([a] {
        RpcClient client;
        connect_instance(client);

        // Subscribe before the first read, so no entry is lost between the
        // read and the subscription. Entries that come twice are dropped by
        // their index. Editors without the "output" topic (Godot 4.4, older
        // xo addons) are polled.
        std::vector<json> pending;
        bool streaming = false;
        if (a->follow) {
            const json topics = client.hello().value("topics", json::array());
            if (std::find(topics.begin(), topics.end(), proto::topic::output::name) != topics.end()) {
                client.on_notification = [&pending](const json &n) { pending.push_back(n); };
                client.call("subscribe", {{"topic", proto::topic::output::name}}, options().timeout_ms);
                streaming = true;
                verbose("xo: streaming the output log");
            } else {
                verbose("xo: the editor has no output stream; polling every 500 ms");
            }
        }

        std::optional<std::int64_t> cursor = a->since;
        auto print_result = [&](const json &result) {
            const json entries = result.value("entries", json::array());
            if (!entries.empty() || !a->follow) {
                if (options().format() == OutputFormat::Json) {
                    // The object form keeps `cursor` and `total`. While following,
                    // each batch prints one object on one line (NDJSON).
                    std::cout << (a->follow || !options().pretty ? result.dump() : result.dump(2)) << "\n";
                } else {
                    print_console_entries(entries);
                }
            }
            if (result.contains("cursor") && result["cursor"].is_number_integer())
                cursor = result["cursor"].get<std::int64_t>();
            else
                cursor.reset();
            std::cout.flush();
        };

        // With --since, a read returns the oldest entries after the cursor, at
        // most `limit` of them. Before the stream starts, read the pages that
        // remain, or the stream (which sends only new entries) skips them.
        bool first = true;
        bool more_pages = false;
        do {
            proto::DebugConsoleRequest req;
            req.limit = first ? a->limit : 100000;
            first = false;
            req.since = cursor;
            if (!a->source.empty())
                req.source = a->source;
            req.details = a->details;
            req.previous_run = a->previous_run;
            const json result = client.call(proto::method::debugConsole::name, json(req), options().timeout_ms);
            print_result(result);
            const auto page = static_cast<std::int64_t>(result.value("entries", json::array()).size());
            more_pages = streaming && req.since && cursor && page == req.limit;
            if (a->follow && !streaming) {
                if (!cursor) {
                    diag("this editor build returns no cursor; --follow is unavailable");
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        } while ((a->follow && !streaming) || more_pages);

        // --source automation has no entries; the stream sends editor entries.
        const bool wants_editor = a->source.empty() || a->source == "editor" || a->source == "all";
        while (streaming) {
            for (json &n : pending) {
                if (n.value("method", "") != proto::topic::output::name || !wants_editor)
                    continue;
                json result = n.value("params", json::object());
                json fresh = json::array();
                for (auto &e : result.value("entries", json::array())) {
                    if (!cursor || e.value("index", std::int64_t(0)) > *cursor)
                        fresh.push_back(e);
                }
                if (fresh.empty())
                    continue;
                result["entries"] = fresh;
                print_result(result);
            }
            pending.clear();
            json n;
            if (!client.read_notification(n, -1))
                continue;
            pending.push_back(std::move(n));
        }
    });
}

// ---------------------------------------------------------------------------
// Screenshots

std::string sanitized_file_component(const std::string &value) {
    std::string mapped;
    for (unsigned char c : value) {
        const char l = static_cast<char>(std::tolower(c));
        mapped += std::isalnum(c) || c == '-' || c == '_' ? l : '-';
    }
    std::string collapsed;
    for (char c : mapped) {
        if (c == '-' && !collapsed.empty() && collapsed.back() == '-')
            continue;
        collapsed += c;
    }
    while (!collapsed.empty() && collapsed.front() == '-')
        collapsed.erase(0, 1);
    while (!collapsed.empty() && collapsed.back() == '-')
        collapsed.pop_back();
    return collapsed.empty() ? "shot" : collapsed;
}

/// Writes each shot and returns the file paths: `out.png` for one shot,
/// `out-<label>.png` for a coverage sweep.
std::vector<std::string> write_screenshot_files(const json &result, const std::string &output_file) {
    const json shots = result.value("shots", json::array());
    if (shots.empty())
        throw XoError("the editor returned no screenshots");
    namespace fs = std::filesystem;
    const fs::path base = fs::absolute(u8path(output_file));
    const std::string ext = base.has_extension() ? path_string(base.extension()) : ".png";
    std::vector<fs::path> paths;
    if (shots.size() == 1) {
        fs::path p = base;
        if (!base.has_extension())
            p += ".png";
        paths.push_back(p);
    } else {
        const std::string stem = path_string(base.stem());
        for (std::size_t i = 0; i < shots.size(); ++i) {
            const std::string suffix = shots[i].contains("label") && shots[i]["label"].is_string()
                                           ? sanitized_file_component(shots[i]["label"].get<std::string>())
                                           : "shot-" + std::to_string(i + 1);
            paths.push_back(base.parent_path() / u8path(stem + "-" + suffix + ext));
        }
    }
    std::vector<std::string> out;
    for (std::size_t i = 0; i < shots.size(); ++i) {
        if (!shots[i].contains("image_data") || !shots[i]["image_data"].is_string())
            throw XoError("screenshot payload is missing image data");
        const std::string bytes = base64_decode(shots[i]["image_data"].get<std::string>());
        std::error_code ec;
        fs::create_directories(paths[i].parent_path(), ec);
        const fs::path tmp = paths[i].string() + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f)
                throw XoError("cannot write " + path_string(paths[i]));
            f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        fs::rename(tmp, paths[i], ec);
        if (ec)
            throw XoError("cannot write " + path_string(paths[i]) + ": " + ec.message());
        out.push_back(path_string(paths[i]));
    }
    return out;
}

std::optional<double> parse_nullable_double(const std::string &flag, const std::string &value) {
    if (value.empty())
        return std::nullopt;
    std::string lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    if (lower == "null")
        return std::nullopt;
    try {
        std::size_t used = 0;
        const double d = std::stod(value, &used);
        if (used == value.size())
            return d;
    } catch (...) {
    }
    throw XoError(flag + ": expected a number or null, got '" + value + "'", exit_code::Usage);
}

void add_screenshot_command(CLI::App *editor) {
    struct ShotArgs {
        std::string source = "auto";
        bool allow_stale = false;
        std::string session;
        double timeout = 0;
        int max_resolution = 640;
        bool include_image = true;
        std::string view_target;
        bool coverage = false;
        std::string elevation, azimuth, fov;
        std::string output_file;
    };
    auto a = std::make_shared<ShotArgs>();
    auto *shot = editor->add_subcommand("screenshot", "Capture an editor screenshot.");
    shot->add_option("--source", a->source, "Capture source: auto, viewport (3D), viewport2d, cinematic, or game.")
        ->check(CLI::IsMember({"auto", "viewport", "viewport2d", "cinematic", "game"}))
        ->capture_default_str();
    shot->add_flag("--allow-stale", a->allow_stale,
                   "With --source game: return the last captured frame (marked stale) when the game does not answer.");
    auto *session = shot->add_option("--session", a->session, "With --source game: debug session id, debugger id, or process id.");
    auto *timeout = shot->add_option("--timeout", a->timeout, "With --source game: seconds to wait for the game to answer.");
    shot->add_option("--max-resolution", a->max_resolution, "Longest-edge resolution. 0 keeps full resolution.")
        ->capture_default_str();
    shot->add_flag("--include-image,!--no-include-image", a->include_image, "Include image data in the response payload.");
    shot->add_option("--view-target", a->view_target, "Comma-separated Node3D paths to frame.");
    shot->add_flag("--coverage", a->coverage, "With --view-target, capture coverage reference shots.");
    shot->add_option("--elevation", a->elevation, "Camera elevation in degrees, or null.");
    shot->add_option("--azimuth", a->azimuth, "Camera azimuth in degrees, or null.");
    shot->add_option("--fov", a->fov, "Camera FOV in degrees, or null.");
    shot->add_option("output-file", a->output_file, "Output file path. For coverage output, this is the base path.")
        ->required();
    shot->callback([a, session, timeout] {
        const bool has_target = !trimmed(a->view_target).empty();
        if (a->max_resolution < 0)
            throw XoError("--max-resolution must be 0 or greater", exit_code::Usage);
        if (!a->include_image)
            throw XoError("--no-include-image is not supported when writing to an output file", exit_code::Usage);
        if (a->coverage && !has_target)
            throw XoError("--coverage requires --view-target", exit_code::Usage);
        if (has_target && a->source != "viewport" && a->source != "auto")
            throw XoError("--view-target is only supported with --source auto or viewport", exit_code::Usage);
        if (a->source != "game" && (session->count() > 0 || timeout->count() > 0))
            throw XoError("--session and --timeout are only supported with --source game", exit_code::Usage);
        if (timeout->count() > 0 && !(a->timeout > 0))
            throw XoError("--timeout must be greater than 0 seconds", exit_code::Usage);

        proto::EditorScreenshotRequest req;
        req.source = a->source;
        req.max_resolution = a->max_resolution;
        req.include_image = a->include_image;
        req.view_target = a->view_target;
        req.coverage = a->coverage;
        req.elevation = parse_nullable_double("--elevation", a->elevation);
        req.azimuth = parse_nullable_double("--azimuth", a->azimuth);
        req.fov = parse_nullable_double("--fov", a->fov);
        req.allow_stale = a->allow_stale;
        if (session->count() > 0)
            req.session_id = a->session;
        int call_timeout = options().timeout_ms;
        if (timeout->count() > 0) {
            req.timeout_ms = std::max<std::int64_t>(1, static_cast<std::int64_t>(std::min(a->timeout, 86400.0) * 1000));
            call_timeout = std::max<int>(call_timeout, static_cast<int>(*req.timeout_ms) + 5000);
        }
        json result = call<proto::method::editorScreenshot>(req, std::nullopt, call_timeout);
        const auto paths = write_screenshot_files(result, a->output_file);

        // The summary replaces image_data with the file path.
        json summary = {
            {"source", result.value("source", "")},
            {"coverage", result.value("coverage", false)},
            {"view_target", result.value("view_target", "")},
            {"view_target_count", result.value("view_target_count", 0)},
            {"view_target_not_found", result.value("view_target_not_found", json::array())},
            {"shots", json::array()},
        };
        for (const char *key : {"camera_path", "aabb_center", "aabb_size", "aabb_longest_ground_axis", "stale",
                                "stale_age_ms", "paused", "capture_origin", "warnings"}) {
            if (result.contains(key))
                summary[key] = result[key];
        }
        const json shots = result["shots"];
        for (std::size_t i = 0; i < shots.size(); ++i) {
            json s = shots[i];
            s.erase("image_data");
            s["output_path"] = paths[i];
            summary["shots"].push_back(s);
        }
        switch (options().format()) {
        case OutputFormat::Json:
            print_json(summary);
            break;
        case OutputFormat::Table:
            for (const auto &s : summary["shots"])
                std::cout << s.value("label", "shot") << "\t" << s.value("width", 0) << "x" << s.value("height", 0)
                          << "\t" << s.value("output_path", "") << "\n";
            break;
        case OutputFormat::Markdown:
            std::cout << "| shot | size | file |\n| --- | --- | --- |\n";
            for (const auto &s : summary["shots"])
                std::cout << "| " << s.value("label", "shot") << " | " << s.value("width", 0) << "x"
                          << s.value("height", 0) << " | " << markdown_escaped(s.value("output_path", "")) << " |\n";
            break;
        }
        if (result.value("paused", false))
            diag("paused: the game is stopped at a breakpoint, so this is the last frame it drew; resume it with "
                 "`xo debug resume` for a live one");
        if (result.value("stale", false))
            diag("stale: last game frame, " + std::to_string(result.value("stale_age_ms", 0)) + " ms old");
    });
}

// ---------------------------------------------------------------------------
// Selection and mode

void print_selection(const json &result) {
    const json paths = result.value("paths", json::array());
    switch (options().format()) {
    case OutputFormat::Json:
        print_json(result);
        break;
    case OutputFormat::Table:
        for (const auto &p : paths)
            std::cout << p.get<std::string>() << "\n";
        break;
    case OutputFormat::Markdown:
        std::cout << "| path |\n| --- |\n";
        for (const auto &p : paths)
            std::cout << "| " << markdown_escaped(p.get<std::string>()) << " |\n";
        break;
    }
}

void add_selection_commands(CLI::App *editor) {
    auto *selection = editor->add_subcommand("selection", "Get or set the editor selection.");
    selection->require_subcommand(1);
    selection->add_subcommand("get", "Show the current editor selection.")->callback([] {
        print_selection(call<proto::method::editorSelectionGet>({}));
    });

    struct SetArgs {
        std::string paths_json;
        std::vector<std::string> paths;
    };
    auto a = std::make_shared<SetArgs>();
    auto *set = selection->add_subcommand("set", "Replace the current editor selection.");
    auto *paths_json = set->add_option("--paths-json", a->paths_json, "Selection paths as a JSON array of strings.");
    set->add_option("paths", a->paths, "Selection paths, one argument per node.");
    set->callback([a, paths_json] {
        std::vector<std::string> json_paths;
        if (paths_json->count() > 0) {
            try {
                json_paths = json::parse(a->paths_json).get<std::vector<std::string>>();
            } catch (const std::exception &) {
                throw XoError("expected --paths-json to be a JSON array of strings", exit_code::Usage);
            }
        }
        if (paths_json->count() == 0 && a->paths.empty())
            throw XoError("provide at least one selection path or use --paths-json", exit_code::Usage);
        proto::EditorSelectionSetRequest req;
        std::set<std::string> seen;
        json_paths.insert(json_paths.end(), a->paths.begin(), a->paths.end());
        for (const auto &p : json_paths) {
            const std::string t = trimmed(p);
            if (t.empty())
                throw XoError("selection paths may not be empty", exit_code::Usage);
            if (seen.insert(t).second)
                req.paths.push_back(t);
        }
        print_selection(call<proto::method::editorSelectionSet>(req));
    });
}

void print_mode(const json &result) {
    json fields = result;
    std::string plugins;
    for (const auto &p : result.value("available_plugins", json::array()))
        plugins += (plugins.empty() ? "" : ", ") + p.get<std::string>();
    fields["available_plugins"] = plugins;
    print_object(result, fields_of(fields, {"mode", "kind", "plugin_name", "available_plugins"}));
}

void add_mode_commands(CLI::App *editor) {
    auto *mode = editor->add_subcommand("mode", "Get or set the current editor mode.");
    mode->require_subcommand(1);
    mode->add_subcommand("get", "Show the current editor mode.")->callback([] {
        print_mode(call<proto::method::editorModeGet>({}));
    });
    auto name = std::make_shared<std::string>();
    auto *set = mode->add_subcommand("set", "Switch editor mode to 3d, 2d, gameplay, code, or a custom plugin by name.");
    set->add_option("mode", *name, "Mode name: 3d, 2d, gameplay, code, or a custom plugin name.")->required();
    set->callback([name] {
        proto::EditorModeSetRequest req;
        req.mode = *name;
        print_mode(call<proto::method::editorModeSet>(req));
    });
}

void print_history(const json &result) {
    print_object(result, fields_of(result, {"direction", "count", "undo_version", "action_name", "message"}));
}

} // namespace

void add_editor_commands(CLI::App &app) {
    auto *editor = app.add_subcommand("editor", "Editor commands: state, Output panel, screenshots, selection and mode.");
    editor->require_subcommand(1);

    editor->add_subcommand("state", "Show editor state.")->callback([] {
        json result = call<proto::method::editorState>({});
        print_object(result, fields_of(result, {"godot_version", "extension_version", "project_name", "current_scene",
                                                "current_scene_unsaved", "is_playing", "game_capture_ready",
                                                "readiness", "game_automation", "new_errors_since_last_request"}));
    });

    add_output_command(editor);

    struct ClearArgs {
        bool errors = false;
        bool automation = false;
    };
    auto ca = std::make_shared<ClearArgs>();
    auto *clear = editor->add_subcommand("clear", "Clear the editor Output panel log, only its errors (--errors), or "
                                                  "the xo automation log (--automation).");
    clear->add_flag("--errors", ca->errors, "Remove only error and warning entries from the Output panel.");
    clear->add_flag("--automation", ca->automation,
                    "Clear the xo automation log instead of the Output panel (with --errors: both).");
    clear->callback([ca] {
        proto::DebugConsoleClearRequest req;
        req.errors_only = ca->errors;
        req.automation = ca->automation;
        json result = call<proto::method::debugConsoleClear>(req);
        print_object(result, fields_of(result, {"removed"}));
    });

    add_screenshot_command(editor);
    add_selection_commands(editor);
    add_mode_commands(editor);

    auto *dialog = editor->add_subcommand("dialog", "Inspect or close dialogs shown by the editor.");
    dialog->require_subcommand(1);
    dialog->add_subcommand("list", "List visible editor dialogs.")->callback([] {
        const json state = call<proto::method::editorState>({});
        const json dialogs = state.value("dialogs", json::array());
        std::vector<Fields> rows;
        for (const auto &d : dialogs)
            rows.push_back(fields_of(d, {"id", "kind", "title", "needs_decision", "message"}));
        print_list(dialogs, rows);
    });
    auto dc = std::make_shared<proto::EditorDialogCloseRequest>();
    auto *dclose = dialog->add_subcommand("close", "Answer and close a visible editor dialog.");
    dclose->add_option("id", dc->id, "Dialog id from `xo editor state` or `xo editor dialog list`.")->required();
    dclose->add_option("--choice", dc->choice, "Dialog answer (ok or cancel).");
    dclose->callback([dc] {
        json result = call<proto::method::editorDialogClose>(*dc);
        print_object(result, fields_of(result, {"id", "choice"}));
    });

    auto count = std::make_shared<int>(1);
    auto *undo = editor->add_subcommand("undo", "Undo one or more editor actions.");
    undo->add_option("--count", *count, "Number of actions to undo.")->capture_default_str();
    undo->callback([count] {
        if (*count < 1)
            throw XoError("--count must be greater than zero", exit_code::Usage);
        proto::EditorHistoryRequest req;
        req.count = *count;
        print_history(call<proto::method::editorUndo>(req));
    });
    editor->add_subcommand("redo", "Redo one editor action.")->callback([] {
        proto::EditorHistoryRequest req;
        req.count = 1;
        print_history(call<proto::method::editorRedo>(req));
    });

    struct QuitArgs {
        bool save = false;
        bool discard = false;
    };
    auto qa = std::make_shared<QuitArgs>();
    auto *quit = editor->add_subcommand(
        "quit", "Quit the editor gracefully; refuses with unsaved changes unless --save or --discard.");
    auto *save = quit->add_flag("--save", qa->save, "Save every open scene first.");
    quit->add_flag("--discard", qa->discard, "Quit even with unsaved changes.")->excludes(save);
    quit->callback([qa] {
        proto::EditorQuitRequest req;
        req.save = qa->save;
        req.discard = qa->discard;
        json result = call<proto::method::editorQuit>(req);
        print_object(result, fields_of(result, {"saved", "quitting"}));
    });
}

} // namespace xo::cli
