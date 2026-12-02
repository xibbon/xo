// editor requests: selection, mode, screenshot, undo/redo and the Output log
// (port of the editor* and debugConsole* cases in Xogot/Mac/XogotRemoteControl.swift).
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <memory>
#include <set>

#include <godot_cpp/classes/accept_dialog.hpp>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/camera_attributes.hpp>
#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/confirmation_dialog.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_selection.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/marshalls.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/rich_text_label.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/undo_redo.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/visual_instance3d.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/world3d.hpp>

#include "../editor_util.hpp"
#include "../log_capture.hpp"
#include "../undo_history.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

/// The name of the action that moved the history from `before` to `after`.
std::string changed_action_name(const HistoryPosition &before, const HistoryPosition &after, bool redo) {
    const bool scene = after.scene_history_id == before.scene_history_id &&
                       after.scene_action_index != before.scene_action_index;
    const std::int64_t id = scene ? after.scene_history_id : EditorUndoRedoManager::GLOBAL_HISTORY;
    const std::int64_t index = scene ? (redo ? after.scene_action_index : before.scene_action_index)
                                     : (redo ? after.global_action_index : before.global_action_index);
    UndoRedo *history = undo_redo()->get_history_undo_redo(static_cast<int32_t>(id));
    return history != nullptr && index >= 0 ? to_std(history->get_action_name(static_cast<int32_t>(index))) : "";
}

proto::EditorHistoryResult editor_history(const std::string &direction, std::int64_t count) {
    if (count <= 0)
        fail("count must be greater than zero");
    const bool redo = direction == "redo";
    proto::EditorHistoryResult result;
    result.direction = direction;
    for (std::int64_t i = 0; i < count; ++i) {
        const HistoryPosition before = history_position();
        if (!editor_history_step(redo))
            break;
        ++result.count;
        result.action_name = changed_action_name(before, history_position(), redo);
    }
    result.undo_version = std::max<std::int64_t>(0, history_position().merged_index());
    if (result.count == 0)
        result.message = "No change";
    return result;
}

// ---------------------------------------------------------------------------
// Selection

EditorSelection *editor_selection() {
    EditorSelection *s = EditorInterface::get_singleton()->get_selection();
    if (s == nullptr)
        fail("Editor selection is unavailable");
    return s;
}

proto::EditorSelectionResult selection_result(Node *root, EditorSelection *selection) {
    proto::EditorSelectionResult result;
    TypedArray<Node> nodes = selection->get_selected_nodes();
    for (int64_t i = 0; i < nodes.size(); ++i) {
        if (Node *n = Object::cast_to<Node>(nodes[i]))
            result.paths.push_back(editor_path(root, n));
    }
    return result;
}

// ---------------------------------------------------------------------------
// Mode

/// One main screen editor (the 2D, 3D, Script, Game and AssetLib tabs, and
/// the tabs of plugins).
struct MainScreen {
    std::string kind;   // EditorModeKind
    std::string name;   // the name for set_main_screen_editor
    bool visible = false;
};

std::vector<MainScreen> main_screens() {
    std::vector<MainScreen> out;
    VBoxContainer *container = EditorInterface::get_singleton()->get_editor_main_screen();
    if (container == nullptr)
        return out;
    for (int64_t i = 0; i < container->get_child_count(); ++i) {
        Control *c = Object::cast_to<Control>(container->get_child(i));
        if (c == nullptr)
            continue;
        String cls = c->get_class();
        // The Script and Game editors are inside a WindowWrapper (they can float).
        if (cls == String("WindowWrapper") && c->get_child_count() > 0)
            cls = c->get_child(c->get_child_count() - 1)->get_class();
        MainScreen s;
        s.visible = c->is_visible();
        if (cls == String("CanvasItemEditor"))
            s = {"2d", "2D", s.visible};
        else if (cls == String("Node3DEditor"))
            s = {"3d", "3D", s.visible};
        else if (cls == String("ScriptEditor"))
            s = {"code", "Script", s.visible};
        else if (cls == String("GameView"))
            s = {"gameplay", "Game", s.visible};
        else if (cls == String("EditorAssetLibrary"))
            s = {"plugin", "AssetLib", s.visible};
        else
            s = {"plugin", to_std(String(c->get_name())), s.visible};
        out.push_back(s);
    }
    return out;
}

/// The buttons of the main screen editors in the title bar. Their text is the
/// plugin name that set_main_screen_editor accepts (it is not translated).
std::vector<Button *> main_screen_buttons() {
    std::vector<Button *> out;
    Window *root = EditorInterface::get_singleton()->get_base_control()->get_tree()->get_root();
    Node *container = root->find_child("EditorMainScreenButtons", true, false);
    if (container == nullptr)
        return out;
    for (int64_t i = 0; i < container->get_child_count(); ++i) {
        auto *b = Object::cast_to<Button>(container->get_child(i));
        if (b != nullptr && b->is_visible())
            out.push_back(b);
    }
    return out;
}

bool is_builtin_screen(const String &name) {
    return name == String("2D") || name == String("3D") || name == String("Script") || name == String("Game");
}

/// The main screen plugins other than 2D, 3D, Script and Game.
std::vector<std::string> available_plugins() {
    std::vector<std::string> out;
    for (Button *b : main_screen_buttons()) {
        if (!is_builtin_screen(b->get_text()))
            out.push_back(to_std(b->get_text()));
    }
    std::sort(out.begin(), out.end());
    return out;
}

proto::EditorModeResult mode_result() {
    proto::EditorModeResult result;
    result.available_plugins = available_plugins();
    result.mode = "passthrough";
    result.kind = "plugin";
    for (const auto &s : main_screens()) {
        if (!s.visible)
            continue;
        result.kind = s.kind;
        result.mode = s.kind;
        if (s.kind == "plugin") {
            // The pressed button has the plugin name; the node name is only a fallback.
            std::string name = s.name;
            for (Button *b : main_screen_buttons()) {
                if (b->is_pressed() && !is_builtin_screen(b->get_text()))
                    name = to_std(b->get_text());
            }
            result.mode = name;
            result.plugin_name = name;
        }
        break;
    }
    return result;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

proto::EditorModeResult set_mode(const std::string &raw) {
    const std::string requested = trim(raw);
    if (requested.empty())
        fail("Mode may not be empty");
    const std::string key = lower(requested);
    std::string name;
    if (key == "3d")
        name = "3D";
    else if (key == "2d")
        name = "2D";
    else if (key == "gameplay" || key == "game-play" || key == "game")
        name = "Game";
    else if (key == "code" || key == "script")
        name = "Script";
    else {
        const auto plugins = available_plugins();
        for (const auto &p : plugins) {
            if (p == requested)
                name = p;
        }
        for (const auto &p : plugins) {
            if (name.empty() && lower(p) == key)
                name = p;
        }
        if (name.empty()) {
            if (plugins.empty())
                fail("Unknown editor mode '" + requested + "' and no custom editor plugins are available");
            std::string list;
            for (const auto &p : plugins)
                list += (list.empty() ? "" : ", ") + p;
            fail("Unknown editor mode '" + requested + "'. Available custom editor plugins: " + list);
        }
    }
    EditorInterface::get_singleton()->set_main_screen_editor(to_godot(name));
    return mode_result();
}

// ---------------------------------------------------------------------------
// Output log

/// Seconds since 2001-01-01, the default Swift JSONEncoder date format.
double swift_date(std::int64_t ticks_msec) {
    Time *time = Time::get_singleton();
    const double now_unix = time->get_unix_time_from_system();
    const double age = static_cast<double>(static_cast<std::int64_t>(time->get_ticks_msec()) - ticks_msec) / 1000.0;
    return now_unix - age - 978307200.0;
}

/// Splits "text\n   at: file:line @ function()" into the message and its location.
proto::DebugConsoleEntry console_entry(const LogEntry &e) {
    proto::DebugConsoleEntry entry;
    entry.date = swift_date(e.time_msec);
    entry.kind = e.source == "script" || e.source == "shader" ? "error" : e.source;
    entry.is_warning = e.source == "warning";
    entry.message = e.text;
    const std::string marker = "\n   at: ";
    const auto at = e.text.rfind(marker);
    if (at != std::string::npos) {
        const std::string where = e.text.substr(at + marker.size());
        const auto fn = where.rfind(" @ ");
        const auto colon = where.rfind(':', fn);
        if (fn != std::string::npos && colon != std::string::npos) {
            proto::DebugScriptLocation loc;
            loc.file = where.substr(0, colon);
            try {
                loc.line = std::stoll(where.substr(colon + 1, fn - colon - 1));
            } catch (...) {
                loc.line = 0;
            }
            loc.function = where.substr(fn + 3);
            if (loc.function.size() > 2 && loc.function.compare(loc.function.size() - 2, 2, "()") == 0)
                loc.function.resize(loc.function.size() - 2);
            entry.location = loc;
            entry.message = e.text.substr(0, at);
        }
    }
    return entry;
}

Control *editor_log() {
    TypedArray<Node> logs = EditorInterface::get_singleton()->get_base_control()->find_children("*", "EditorLog", true, false);
    return logs.is_empty() ? nullptr : Object::cast_to<Control>(logs[0]);
}

/// Presses the Clear Output button of the Output panel. It is the only
/// button in the panel that has a shortcut.
void clear_output_panel() {
    Control *log = editor_log();
    if (log == nullptr)
        return;
    TypedArray<Node> buttons = log->find_children("*", "Button", true, false);
    for (int64_t i = 0; i < buttons.size(); ++i) {
        Button *b = Object::cast_to<Button>(buttons[i]);
        if (b != nullptr && b->get_shortcut().is_valid()) {
            b->emit_signal("pressed");
            return;
        }
    }
}

/// Godot 4.4 has no Logger: read the lines of the Output panel. The sequence
/// numbers are line numbers plus the lines removed by earlier clears.
struct PanelScrape {
    std::uint64_t base = 0;

    std::vector<LogEntry> entries() const {
        std::vector<LogEntry> out;
        Control *log = editor_log();
        if (log == nullptr)
            return out;
        TypedArray<Node> labels = log->find_children("*", "RichTextLabel", true, false);
        if (labels.is_empty())
            return out;
        RichTextLabel *label = Object::cast_to<RichTextLabel>(labels[0]);
        const PackedStringArray lines = label->get_parsed_text().split("\n", false);
        const auto now = static_cast<std::int64_t>(Time::get_singleton()->get_ticks_msec());
        for (int64_t i = 0; i < lines.size(); ++i)
            out.push_back({base + static_cast<std::uint64_t>(i) + 1, "stdout", to_std(lines[i]), now});
        return out;
    }
};

PanelScrape &panel_scrape() {
    static PanelScrape instance;
    return instance;
}

namespace {

/// A line of the Output panel as a log entry. EditorLog writes an error as
/// "ERROR: <file>:<line> - <message>"; the entry gets the capture's form,
/// "<message>\n   at: <file>:<line>" (4.4 does not give the function).
LogEntry panel_entry(LogEntry e) {
    std::string text = trim(e.text);
    for (const char *kind : {"error", "warning"}) {
        const std::string prefix = std::string(kind) == "error" ? "ERROR: " : "WARNING: ";
        if (text.rfind(prefix, 0) != 0)
            continue;
        text = text.substr(prefix.size());
        e.source = kind;
        const std::size_t dash = text.find(" - ");
        const std::size_t colon = dash == std::string::npos ? std::string::npos : text.rfind(':', dash);
        const bool location = colon != std::string::npos && colon + 1 < dash &&
                              std::all_of(text.begin() + static_cast<std::ptrdiff_t>(colon + 1),
                                          text.begin() + static_cast<std::ptrdiff_t>(dash),
                                          [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
        e.text = location ? text.substr(dash + 3) + "\n   at: " + text.substr(0, dash) : text;
        return e;
    }
    return e;
}

} // namespace

std::vector<LogEntry> editor_log_entries() {
    LogCapture &capture = LogCapture::get();
    if (capture.available())
        return capture.since(0);
    std::vector<LogEntry> entries;
    for (const LogEntry &e : panel_scrape().entries()) {
        if (!capture.is_ignored_error(e.text))
            entries.push_back(panel_entry(e));
    }
    return entries;
}


proto::DebugConsoleResult debug_console(XoEditorPlugin *plugin, const proto::DebugConsoleRequest &req) {
    // The session only labels the reply, the same as Swift: there is one Output log.
    std::optional<std::string> session_label;
    if (req.session_id)
        session_label = XoDebuggerPlugin::session_id(plugin->debugger().resolve(req.session_id).id);
    const std::string source = lower(req.source.value_or("editor"));
    if (source != "editor" && source != "automation" && source != "all")
        fail("Unknown log source '" + source + "'; use editor, automation, or all");
    if (req.previous_run.value_or(false))
        fail("the output of the previous run is not available yet");
    const std::int64_t limit = std::max<std::int64_t>(0, req.limit);
    const std::int64_t since = req.since.value_or(-1);

    std::vector<proto::DebugConsoleEntry> entries;
    std::int64_t total = 0;
    std::int64_t newest = since;
    // xo keeps no automation log: that source is always empty.
    if (source == "editor" || source == "all") {
        const auto log = editor_log_entries();
        total = static_cast<std::int64_t>(log.size());
        for (std::size_t i = 0; i < log.size(); ++i) {
            const auto seq = static_cast<std::int64_t>(log[i].seq);
            newest = std::max(newest, seq);
            if (seq <= since)
                continue;
            proto::DebugConsoleEntry entry = console_entry(log[i]);
            entry.index = seq;
            entry.source = log[i].origin;
            entries.push_back(std::move(entry));
        }
    }

    proto::DebugConsoleResult result;
    result.session_id = session_label;
    if (req.since) {
        // Paging: the oldest entries after the cursor, so a limit does not skip entries.
        const auto take = std::min<std::size_t>(static_cast<std::size_t>(limit), entries.size());
        result.entries.assign(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(take));
        result.cursor = result.entries.empty() ? since : *result.entries.back().index;
    } else {
        const auto take = std::min<std::size_t>(static_cast<std::size_t>(limit), entries.size());
        result.entries.assign(entries.end() - static_cast<std::ptrdiff_t>(take), entries.end());
        // An empty log still gives a cursor, so --follow can start.
        result.cursor = std::max<std::int64_t>(newest, static_cast<std::int64_t>(LogCapture::get().next_seq()) - 1);
        if (!LogCapture::get().available())
            result.cursor = std::max<std::int64_t>(newest, static_cast<std::int64_t>(panel_scrape().base));
    }
    result.total = total;
    return result;
}

/// Sends the new Output log entries to the connections that subscribed to
/// the "output" topic. It runs every frame. Without subscribers it only moves
/// its mark, so a new subscriber gets only entries that come after it.
void publish_output(XoServer &server) {
    static std::uint64_t published = 0; // the newest seq sent or skipped
    LogCapture &capture = LogCapture::get();
    // The topic exists only with the Logger capture (4.5+). On 4.4 the log
    // is the Output panel, with other numbers, and `--follow` polls
    // debug_console; the capture there has only the game output.
    if (!capture.available())
        return;
    const std::uint64_t newest = capture.next_seq() - 1;
    if (!server.has_subscribers(proto::topic::output::name)) {
        published = newest;
        return;
    }
    if (newest <= published)
        return;
    constexpr std::size_t kMaxEntriesPerNotification = 1000;
    std::vector<LogEntry> fresh = capture.since(published + 1);
    for (std::size_t start = 0; start < fresh.size(); start += kMaxEntriesPerNotification) {
        const std::size_t end = std::min(fresh.size(), start + kMaxEntriesPerNotification);
        proto::DebugConsoleResult note;
        for (std::size_t i = start; i < end; ++i) {
            proto::DebugConsoleEntry entry = console_entry(fresh[i]);
            entry.index = static_cast<std::int64_t>(fresh[i].seq);
            entry.source = fresh[i].origin;
            note.entries.push_back(std::move(entry));
        }
        note.cursor = static_cast<std::int64_t>(fresh[end - 1].seq);
        note.total = static_cast<std::int64_t>(capture.size());
        server.publish(proto::topic::output::name, json(note));
    }
    // Entries that eval removed leave gaps in seq; the mark still moves on.
    published = newest;
}

proto::DebugConsoleClearResult debug_console_clear(const proto::DebugConsoleClearRequest &req) {
    proto::DebugConsoleClearResult result;
    // --automation alone leaves the Output panel. xo keeps no automation log.
    if (req.automation && !req.errors_only)
        return result;
    LogCapture &capture = LogCapture::get();
    // On 4.4 the capture has only the game output (debug errors and game
    // console read it), so it is cleared there too.
    if (req.errors_only) {
        // The panel cannot remove only some lines; only the xo view changes.
        result.removed = static_cast<std::int64_t>(capture.remove_errors());
        return result;
    }
    if (!capture.available()) {
        const auto lines = panel_scrape().entries();
        result.removed = static_cast<std::int64_t>(lines.size());
        panel_scrape().base += lines.size();
    }
    result.removed += static_cast<std::int64_t>(capture.clear());
    clear_output_panel();
    return result;
}

// ---------------------------------------------------------------------------
// Screenshots

struct Shot {
    SubViewport *viewport = nullptr;
    bool temporary = false; // xo made the viewport and deletes it after the capture
    std::optional<std::string> label;
    std::optional<double> elevation, azimuth, fov;
    std::optional<bool> ortho;
};

struct ScreenshotJob {
    proto::EditorScreenshotRequest request;
    proto::EditorScreenshotResult result;
    std::vector<Shot> shots;
    int frames = 0;

    ~ScreenshotJob() {
        for (auto &s : shots) {
            if (s.temporary && s.viewport != nullptr) {
                if (Node *parent = s.viewport->get_parent())
                    parent->remove_child(s.viewport);
                s.viewport->queue_free();
            }
        }
    }
};

double deg2rad(double d) { return d * Math_PI / 180.0; }

Transform3D looking_transform(const Vector3 &origin, const Vector3 &target, const Vector3 &up) {
    return Transform3D(Basis::looking_at(target - origin, up), origin);
}

Transform3D frame_transform(const AABB &aabb, double fov, double elevation_deg, double azimuth_deg,
                            double padding = 1.8) {
    const Vector3 center = aabb.get_center();
    const double radius = std::max(static_cast<double>(aabb.size.length()) * 0.5, 0.5);
    double distance = radius / std::max(std::tan(deg2rad(fov) * 0.5), 0.001) * padding;
    distance = std::max(distance, radius * 2.0 + 1.0);
    const double el = deg2rad(elevation_deg);
    const double az = deg2rad(azimuth_deg);
    const Vector3 position = center + Vector3(static_cast<real_t>(distance * std::cos(el) * std::sin(az)),
                                              static_cast<real_t>(distance * std::sin(el)),
                                              static_cast<real_t>(distance * std::cos(el) * std::cos(az)));
    const Vector3 up = elevation_deg > 85.0 ? Vector3(0, 0, -1) : Vector3(0, 1, 0);
    return looking_transform(position, center, up);
}

AABB visual_aabb(Node3D *node) {
    AABB result;
    bool found = false;
    if (auto *visual = Object::cast_to<VisualInstance3D>(node)) {
        result = visual->get_global_transform().xform(visual->get_aabb());
        found = true;
    }
    for (int64_t i = 0; i < node->get_child_count(); ++i) {
        auto *child = Object::cast_to<Node3D>(node->get_child(i));
        if (child == nullptr)
            continue;
        const AABB bounds = visual_aabb(child);
        if (bounds.size != Vector3()) {
            result = found ? result.merge(bounds) : bounds;
            found = true;
        }
    }
    if (!found)
        result = AABB(node->get_global_position() - Vector3(0.5, 0.5, 0.5), Vector3(1, 1, 1));
    return result;
}

Camera3D *find_current_camera(Node *node) {
    Camera3D *first = nullptr;
    std::vector<Node *> stack{node};
    while (!stack.empty()) {
        Node *current = stack.back();
        stack.pop_back();
        if (auto *camera = Object::cast_to<Camera3D>(current)) {
            if (camera->is_current())
                return camera;
            if (first == nullptr)
                first = camera;
        }
        for (int64_t i = 0; i < current->get_child_count(); ++i)
            stack.push_back(current->get_child(i));
    }
    return first;
}

Vector2i render_size() {
    if (SubViewport *vp = EditorInterface::get_singleton()->get_editor_viewport_3d(0)) {
        const Rect2 rect = vp->get_visible_rect();
        if (rect.size.x >= 1 && rect.size.y >= 1)
            return Vector2i(static_cast<int32_t>(rect.size.x), static_cast<int32_t>(rect.size.y));
    }
    return Vector2i(1920, 1080);
}

/// A SubViewport that renders `world` once with a new camera. The editor
/// moves its own viewport camera every frame, so xo does not use that camera.
Shot offscreen_shot(const Ref<World3D> &world, Camera3D *&camera) {
    Shot shot;
    shot.temporary = true;
    shot.viewport = memnew(SubViewport);
    shot.viewport->set_size(render_size());
    shot.viewport->set_use_own_world_3d(false);
    shot.viewport->set_world_3d(world);
    shot.viewport->set_transparent_background(false);
    shot.viewport->set_clear_mode(SubViewport::CLEAR_MODE_ALWAYS);
    shot.viewport->set_update_mode(SubViewport::UPDATE_ONCE);
    camera = memnew(Camera3D);
    shot.viewport->add_child(camera);
    EditorInterface::get_singleton()->get_base_control()->add_child(shot.viewport);
    camera->make_current();
    return shot;
}

std::vector<double> vector_array(const Vector3 &v) { return {v.x, v.y, v.z}; }

void plan_viewport(ScreenshotJob &job) {
    const auto &req = job.request;
    SubViewport *editor_vp = EditorInterface::get_singleton()->get_editor_viewport_3d(0);
    if (editor_vp == nullptr)
        fail("No 3D viewport available");
    job.result.source = "viewport";
    const std::string target = trim(req.view_target);
    if (target.empty()) {
        job.shots.push_back(Shot{editor_vp});
        return;
    }

    Node *root = edited_scene_root();
    Camera3D *editor_camera = editor_vp->get_camera_3d();
    if (editor_camera == nullptr)
        fail("The 3D viewport has no active camera");
    std::vector<Node3D *> targets;
    std::set<std::string> seen;
    const PackedStringArray parts = to_godot(target).split(",");
    for (int64_t i = 0; i < parts.size(); ++i) {
        const std::string candidate = trim(to_std(parts[i]));
        if (candidate.empty() || !seen.insert(candidate).second)
            continue;
        auto *node = Object::cast_to<Node3D>(resolve_node(candidate, root));
        if (node == nullptr)
            job.result.view_target_not_found.push_back(candidate);
        else
            targets.push_back(node);
    }
    if (targets.empty()) {
        std::string missing;
        for (const auto &m : job.result.view_target_not_found)
            missing += (missing.empty() ? "" : ", ") + m;
        fail("No valid Node3D targets found: " + (missing.empty() ? target : missing));
    }
    AABB aabb = visual_aabb(targets[0]);
    for (std::size_t i = 1; i < targets.size(); ++i)
        aabb = aabb.merge(visual_aabb(targets[i]));

    job.result.view_target = target;
    job.result.view_target_count = static_cast<std::int64_t>(targets.size());
    job.result.aabb_center = vector_array(aabb.get_center());
    job.result.aabb_size = vector_array(aabb.size);
    job.result.aabb_longest_ground_axis = aabb.size.x >= aabb.size.z ? "x" : "z";

    const Ref<World3D> world = targets[0]->get_world_3d();
    const double near = editor_camera->get_near();
    const double far = editor_camera->get_far();
    const double editor_fov = editor_camera->get_fov();

    if (req.coverage) {
        job.result.coverage = true;
        const double gx = std::max(static_cast<double>(aabb.size.x), 0.01);
        const double gz = std::max(static_cast<double>(aabb.size.z), 0.01);
        const double ratio = std::max(gx, gz) / std::min(gx, gz);
        const double fov = std::min(std::max(40.0 + ratio * 5.0, 45.0), 65.0);
        const double azimuth = gx >= gz ? 20.0 : 110.0;

        Camera3D *camera = nullptr;
        Shot establishing = offscreen_shot(world, camera);
        camera->set_perspective(static_cast<real_t>(fov), static_cast<real_t>(near), static_cast<real_t>(far));
        camera->set_global_transform(frame_transform(aabb, fov, 25.0, azimuth));
        establishing.label = "establishing";
        establishing.elevation = 25.0;
        establishing.azimuth = azimuth;
        establishing.fov = fov;
        establishing.ortho = false;
        job.shots.push_back(establishing);

        const double length = std::max(static_cast<double>(aabb.size.length()), 1.0);
        const double ortho_size = std::max(length * 1.8, 1.0);
        const double height = std::max(length * 3.0, 10.0);
        Shot top = offscreen_shot(world, camera);
        camera->set_orthogonal(static_cast<real_t>(ortho_size), static_cast<real_t>(near),
                               static_cast<real_t>(std::max(far, height * 2.0)));
        const Vector3 center = aabb.get_center();
        camera->set_global_transform(
            looking_transform(center + Vector3(0, static_cast<real_t>(height), 0), center, Vector3(0, 0, -1)));
        top.label = "top";
        top.elevation = 90.0;
        top.azimuth = 0.0;
        top.ortho = true;
        job.shots.push_back(top);
        return;
    }

    const double elevation = req.elevation.value_or(25.0);
    const double azimuth = req.azimuth.value_or(30.0);
    const double fov = req.fov.value_or(editor_fov);
    Camera3D *camera = nullptr;
    Shot shot = offscreen_shot(world, camera);
    camera->set_perspective(static_cast<real_t>(fov), static_cast<real_t>(near), static_cast<real_t>(far));
    camera->set_global_transform(frame_transform(aabb, fov, elevation, azimuth));
    if (req.elevation || req.azimuth) {
        shot.elevation = elevation;
        shot.azimuth = azimuth;
    }
    if (req.fov)
        shot.fov = fov;
    job.shots.push_back(shot);
}

void plan_cinematic(ScreenshotJob &job) {
    Node *root = edited_scene_root();
    Camera3D *scene_camera = find_current_camera(root);
    if (scene_camera == nullptr)
        fail("No current Camera3D in scene");
    Camera3D *camera = nullptr;
    Shot shot = offscreen_shot(scene_camera->get_world_3d(), camera);
    camera->set_fov(scene_camera->get_fov());
    camera->set_near(scene_camera->get_near());
    camera->set_far(scene_camera->get_far());
    camera->set_projection(scene_camera->get_projection());
    camera->set_size(scene_camera->get_size());
    camera->set_keep_aspect_mode(scene_camera->get_keep_aspect_mode());
    camera->set_cull_mask(scene_camera->get_cull_mask());
    camera->set_environment(scene_camera->get_environment());
    camera->set_attributes(scene_camera->get_attributes());
    camera->set_global_transform(scene_camera->get_global_transform());
    job.result.source = "cinematic";
    job.result.camera_path = to_std(String(root->get_path_to(scene_camera)));
    job.shots.push_back(shot);
}

/// Scales the image to max_resolution and fills in a shot.
proto::EditorScreenshotShot finalize_image(Ref<Image> image, const proto::EditorScreenshotRequest &req,
                                           const Shot &shot) {
    proto::EditorScreenshotShot out;
    out.original_width = image->get_width();
    out.original_height = image->get_height();
    if (req.max_resolution > 0) {
        const std::int64_t longest = std::max(out.original_width, out.original_height);
        if (longest > req.max_resolution) {
            const double scale = static_cast<double>(req.max_resolution) / static_cast<double>(longest);
            image->resize(std::max<int32_t>(1, static_cast<int32_t>(static_cast<double>(out.original_width) * scale)),
                          std::max<int32_t>(1, static_cast<int32_t>(static_cast<double>(out.original_height) * scale)),
                          Image::INTERPOLATE_LANCZOS);
        }
    }
    out.width = image->get_width();
    out.height = image->get_height();
    out.format = "png";
    if (req.include_image)
        out.image_data = to_std(Marshalls::get_singleton()->raw_to_base64(image->save_png_to_buffer()));
    out.label = shot.label;
    out.elevation = shot.elevation;
    out.azimuth = shot.azimuth;
    out.fov = shot.fov;
    out.ortho = shot.ortho;
    return out;
}

proto::EditorScreenshotShot finalize_shot(const Shot &shot, const proto::EditorScreenshotRequest &req,
                                          const std::string &source) {
    Ref<ViewportTexture> texture = shot.viewport->get_texture();
    Ref<Image> image = texture.is_valid() ? texture->get_image() : Ref<Image>();
    if (image.is_null() || image->is_empty()) {
        if (source == "viewport2d")
            fail("The 2D editor viewport has no image yet");
        fail("Failed to capture image from " + source);
    }
    return finalize_image(image, req, shot);
}

/// The last game screenshot of each session, for --allow-stale.
struct GameShot {
    PackedByteArray png;
    std::uint64_t msec = 0;
};

std::map<std::string, GameShot> &game_shots() {
    static std::map<std::string, GameShot> shots;
    return shots;
}

proto::EditorScreenshotResult game_shot_result(const GameShot &cached, const proto::EditorScreenshotRequest &req) {
    Ref<Image> image;
    image.instantiate();
    if (image->load_png_from_buffer(cached.png) != OK)
        fail("The game sent an image that is not a valid PNG");
    proto::EditorScreenshotResult result;
    result.source = "game";
    result.shots.push_back(finalize_image(image, req, Shot{}));
    return result;
}

/// The frame of the running game. The game agent reads its window and sends
/// a PNG. With allow_stale, a failure gives the last shot of the session.
void take_game_screenshot(XoEditorPlugin *plugin, const proto::EditorScreenshotRequest &req, const Reply &reply) {
    auto stale = [req](const std::optional<std::string> &key, const std::string &error, int code) {
        if (req.allow_stale.value_or(false)) {
            const GameShot *best = nullptr;
            for (const auto &entry : game_shots()) {
                if ((!key || entry.first == *key) && (best == nullptr || entry.second.msec > best->msec))
                    best = &entry.second;
            }
            if (best != nullptr) {
                proto::EditorScreenshotResult result = game_shot_result(*best, req);
                result.stale = true;
                result.stale_age_ms = static_cast<std::int64_t>(Time::get_singleton()->get_ticks_msec() - best->msec);
                return result;
            }
        }
        throw RpcError(code, error);
    };
    XoDebuggerPlugin &dbg = plugin->debugger();
    if (!EditorInterface::get_singleton()->is_playing_scene()) {
        std::optional<std::string> key;
        if (req.session_id)
            key = XoDebuggerPlugin::session_id(dbg.find(*req.session_id).id);
        reply.ok(json(stale(key, "No game is running", err::NoGameSession)));
        return;
    }
    DebugSessionState &s = dbg.resolve(req.session_id);
    const std::string key = XoDebuggerPlugin::session_id(s.id);
    if (!s.active || !s.hello) {
        reply.ok(json(stale(key, "The game has not connected yet; check `xo game status`", err::NoGameSession)));
        return;
    }
    const bool paused = s.breaked;
    const std::int64_t timeout = req.timeout_ms && *req.timeout_ms > 0 ? *req.timeout_ms : 5000;
    dbg.send_automation(s, "screenshot", json::object(), timeout,
                        [req, reply, key, paused, stale](bool ok, const json &payload, const std::string &error) {
                            try {
                                if (!ok) {
                                    reply.ok(json(stale(key, error, err::Generic)));
                                    return;
                                }
                                GameShot shot;
                                shot.png = Marshalls::get_singleton()->base64_to_raw(
                                    to_godot(payload.value("png", std::string())));
                                shot.msec = Time::get_singleton()->get_ticks_msec();
                                proto::EditorScreenshotResult result = game_shot_result(shot, req);
                                if (paused)
                                    result.paused = true;
                                game_shots()[key] = shot;
                                reply.ok(json(result));
                            } catch (const RpcError &e) {
                                reply.fail(e.code(), e.what(), e.data());
                            }
                        });
}

bool image_is_uniform(const Ref<Image> &image) {
    if (image.is_null() || image->is_empty())
        return false;
    const int32_t w = image->get_width();
    const int32_t h = image->get_height();
    const Color first = image->get_pixel(0, 0);
    const int32_t step_x = std::max<int32_t>(1, w / 16);
    const int32_t step_y = std::max<int32_t>(1, h / 16);
    for (int32_t y = 0; y < h; y += step_y) {
        for (int32_t x = 0; x < w; x += step_x) {
            if (!image->get_pixel(x, y).is_equal_approx(first))
                return false;
        }
    }
    return image->get_pixel(w - 1, h - 1).is_equal_approx(first);
}

std::string resolve_auto_screenshot_source(const proto::EditorScreenshotRequest &req) {
    if (!trim(req.view_target).empty() || req.coverage)
        return "viewport";
    EditorInterface *ei = EditorInterface::get_singleton();
    if (EditorSelection *sel = ei->get_selection()) {
        const TypedArray<Node> nodes = sel->get_selected_nodes();
        if (!nodes.is_empty()) {
            Node *first = Object::cast_to<Node>(nodes[0]);
            if (Object::cast_to<CanvasItem>(first) != nullptr)
                return "viewport2d";
            if (Object::cast_to<Node3D>(first) != nullptr)
                return "viewport";
        }
    }
    if (Node *root = ei->get_edited_scene_root()) {
        if (Object::cast_to<CanvasItem>(root) != nullptr)
            return "viewport2d";
    }
    return "viewport";
}

void take_screenshot(XoEditorPlugin *plugin, const proto::EditorScreenshotRequest &req, const Reply &reply) {
    if (plugin->descriptor().headless)
        throw RpcError(err::UnsupportedHeadless, "screenshots are not available in a headless editor");
    if (req.max_resolution < 0)
        fail("max_resolution must be 0 or greater");
    const std::string source =
        (req.source.empty() || req.source == "auto") ? resolve_auto_screenshot_source(req) : req.source;
    if (source == "game") {
        take_game_screenshot(plugin, req, reply);
        return;
    }

    auto job = std::make_shared<ScreenshotJob>();
    job->request = req;
    job->result.source = source;
    if (source == "viewport2d") {
        SubViewport *vp = EditorInterface::get_singleton()->get_editor_viewport_2d();
        if (vp == nullptr)
            fail("The 2D editor viewport has no image yet");
        job->result.capture_origin = (mode_result().kind == "2d") ? "live" : "hidden_viewport";
        job->shots.push_back(Shot{vp});
    } else if (source == "cinematic") {
        plan_cinematic(*job);
    } else {
        plan_viewport(*job);
    }

    // Wait for the renderer to draw the viewports, then read them.
    plugin->dispatcher().add_poller([job, reply, source]() {
        if (++job->frames < 3)
            return false;
        try {
            bool any_uniform = false;
            for (const auto &shot : job->shots) {
                Ref<ViewportTexture> texture = shot.viewport->get_texture();
                Ref<Image> img = texture.is_valid() ? texture->get_image() : Ref<Image>();
                if (image_is_uniform(img))
                    any_uniform = true;
                job->result.shots.push_back(finalize_shot(shot, job->request, source));
            }
            if (any_uniform) {
                if (!job->result.warnings)
                    job->result.warnings = std::vector<std::string>{};
                job->result.warnings->push_back("The captured image is a single solid color");
            }
            reply.ok(json(job->result));
        } catch (const RpcError &e) {
            reply.fail(e.code(), e.what(), e.data());
        }
        return true;
    });
}

// ---------------------------------------------------------------------------
// Dialogs (visible AcceptDialog / ConfirmationDialog windows)

std::vector<AcceptDialog *> visible_dialogs() {
    std::vector<AcceptDialog *> out;
    Control *base = EditorInterface::get_singleton()->get_base_control();
    if (base == nullptr || base->get_tree() == nullptr)
        return out;
    Window *root = base->get_tree()->get_root();
    if (root == nullptr)
        return out;
    const TypedArray<Node> found = root->find_children("*", "AcceptDialog", true, false);
    for (int64_t i = 0; i < found.size(); ++i) {
        auto *dlg = Object::cast_to<AcceptDialog>(found[i]);
        if (dlg == nullptr || !dlg->is_visible())
            continue;
        if (dlg->get_class() == String("ProgressDialog"))
            continue;
        out.push_back(dlg);
    }
    return out;
}

/// Truncates `text` to at most `max_bytes` bytes without splitting a UTF-8 code point.
std::string truncate_utf8_bytes(std::string text, std::size_t max_bytes) {
    if (text.size() <= max_bytes)
        return text;
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
        --cut;
    text.resize(cut);
    return text;
}

proto::EditorDialog describe_dialog(AcceptDialog *dlg) {
    const bool is_confirm = Object::cast_to<ConfirmationDialog>(dlg) != nullptr;
    proto::EditorDialog d;
    d.id = "dialog:" + std::to_string(static_cast<std::uint64_t>(dlg->get_instance_id()));
    d.kind = is_confirm ? "confirm" : "alert";
    d.title = to_std(dlg->get_title());
    d.message = truncate_utf8_bytes(to_std(dlg->get_text()), 2000);
    d.choices.push_back("ok");
    if (is_confirm)
        d.choices.push_back("cancel");
    d.needs_decision = is_confirm;
    return d;
}

proto::EditorDialogCloseResult close_editor_dialog(const proto::EditorDialogCloseRequest &req) {
    const std::string id = trim(req.id);
    if (id.empty())
        fail("Dialog id may not be empty");
    for (AcceptDialog *dlg : visible_dialogs()) {
        const proto::EditorDialog info = describe_dialog(dlg);
        if (info.id != id)
            continue;
        const bool is_confirm = info.kind == "confirm";
        const std::string choice = req.choice ? trim(*req.choice) : (is_confirm ? "cancel" : "ok");
        if (choice != "ok" && !(is_confirm && choice == "cancel"))
            fail("Unknown dialog choice '" + choice + "' for " + id);
        if (choice == "ok") {
            if (Button *ok = dlg->get_ok_button()) {
                if (ok->is_disabled())
                    fail("The OK button on dialog " + id + " is disabled");
                ok->emit_signal("pressed");
            } else {
                dlg->emit_signal("confirmed");
                dlg->hide();
            }
        } else {
            auto *cdlg = Object::cast_to<ConfirmationDialog>(dlg);
            if (Button *cancel = cdlg != nullptr ? cdlg->get_cancel_button() : nullptr) {
                if (cancel->is_disabled())
                    fail("The Cancel button on dialog " + id + " is disabled");
                cancel->emit_signal("pressed");
            } else {
                dlg->emit_signal("canceled");
                dlg->hide();
            }
        }
        proto::EditorDialogCloseResult r;
        r.id = id;
        r.choice = choice;
        return r;
    }
    fail("Dialog not found: " + id);
}

} // namespace

std::string current_editor_mode_name() { return mode_result().mode; }

std::vector<proto::EditorDialog> open_editor_dialogs() {
    std::vector<proto::EditorDialog> out;
    for (AcceptDialog *dlg : visible_dialogs())
        out.push_back(describe_dialog(dlg));
    return out;
}

std::vector<LogEntry> output_log_entries() { return editor_log_entries(); }

std::uint64_t output_log_mark() {
    LogCapture &capture = LogCapture::get();
    if (capture.available()) {
        capture.drain();
        return capture.next_seq();
    }
    const auto entries = panel_scrape().entries();
    return entries.empty() ? panel_scrape().base + 1 : entries.back().seq + 1;
}

std::vector<LogEntry> output_log_since(std::uint64_t mark) {
    LogCapture &capture = LogCapture::get();
    if (capture.available())
        return capture.since(mark);
    std::vector<LogEntry> out;
    for (const LogEntry &e : editor_log_entries()) {
        if (e.seq >= mark)
            out.push_back(e);
    }
    return out;
}

proto::DebugConsoleEntry output_console_entry(const LogEntry &e) {
    proto::DebugConsoleEntry entry = console_entry(e);
    entry.index = static_cast<std::int64_t>(e.seq);
    entry.source = e.origin;
    return entry;
}

void register_editor_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    XoEditorPlugin *p = &plugin;

    // The output stream needs the Logger capture (Godot 4.5+). Without it,
    // `editor output --follow` polls.
    if (LogCapture::get().available()) {
        d.add_topic(proto::topic::output::name);
        d.set_ticker("publish_output", [p] { publish_output(p->server()); });
    }

    d.on<proto::method::editorSelectionGet>([](const proto::Empty &) {
        Node *root = edited_scene_root();
        return selection_result(root, editor_selection());
    });

    d.on<proto::method::editorSelectionSet>([](const proto::EditorSelectionSetRequest &req) {
        Node *root = edited_scene_root();
        EditorSelection *selection = editor_selection();
        std::vector<Node *> nodes;
        std::string missing;
        for (const auto &path : req.paths) {
            Node *node = resolve_node(path, root);
            if (node == nullptr)
                missing += (missing.empty() ? "" : ", ") + path;
            else
                nodes.push_back(node);
        }
        if (!missing.empty())
            fail("Could not resolve selection path(s): " + missing);
        selection->clear();
        for (Node *node : nodes)
            selection->add_node(node);
        return selection_result(root, selection);
    });

    d.on<proto::method::editorModeGet>([](const proto::Empty &) { return mode_result(); });
    d.on<proto::method::editorModeSet>([](const proto::EditorModeSetRequest &req) { return set_mode(req.mode); });

    d.on<proto::method::editorUndo>(
        [](const proto::EditorHistoryRequest &req) { return editor_history("undo", req.count); });
    d.on<proto::method::editorRedo>(
        [](const proto::EditorHistoryRequest &req) { return editor_history("redo", req.count); });

    d.on<proto::method::debugConsole>([p](const proto::DebugConsoleRequest &req) { return debug_console(p, req); });
    d.on<proto::method::debugConsoleClear>(
        [](const proto::DebugConsoleClearRequest &req) { return debug_console_clear(req); });

    d.on_async<proto::method::editorScreenshot>(
        [p](const proto::EditorScreenshotRequest &req, const Reply &reply) { take_screenshot(p, req, reply); });
    d.on<proto::method::editorDialogClose>(
        [](const proto::EditorDialogCloseRequest &req) { return close_editor_dialog(req); });
}

} // namespace xo
