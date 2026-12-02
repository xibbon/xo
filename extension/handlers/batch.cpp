// batch: validates a list of requests against the scene, runs them in order,
// and on a failure undoes back to where the batch started (port of
// Xogot/Mac/XogotRemoteControl+Batch.swift).
//
// A step is {"method": name, "params": {...}}. Each step runs through the
// dispatcher, the same as a request from a connection. A step can finish on a
// later frame; the batch then continues from the reply.
#include <algorithm>
#include <map>
#include <memory>
#include <set>

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/undo_redo.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "../undo_history.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

// ---------------------------------------------------------------------------
// Validation: what the scene will look like after the steps checked so far.

std::string norm(const std::string &raw) {
    std::string p = trim(raw);
    if (p.empty() || p[0] != '/')
        p = "/" + p;
    while (p.size() > 1 && p.back() == '/')
        p.pop_back();
    return p;
}

std::string child_path(const std::string &parent, const std::string &name) {
    return parent == "/" ? "/" + name : parent + "/" + name;
}

std::string parent_of(const std::string &path) {
    const auto slash = path.rfind('/');
    return slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
}

bool is_under(const std::string &path, const std::string &prefix) {
    return path == prefix || path.rfind(prefix == "/" ? "/" : prefix + "/", 0) == 0;
}

struct SceneModel {
    Node *root = nullptr;
    std::set<std::string> will_exist;
    std::set<std::string> will_not_exist;
    /// Nodes whose script an earlier step changes: their property lists are not known.
    std::set<std::string> script_changed;
    /// The class of the nodes that earlier steps create.
    std::map<std::string, std::string> created_types;
    /// Subtrees with unknown contents (instanced scenes, moved or renamed nodes).
    std::vector<std::string> opaque;
    std::set<std::string> will_exist_files;
    std::set<std::string> removed_files;

    /// true, false, or -1 when the model cannot tell.
    int node_exists(const std::string &path) const {
        if (will_exist.count(path))
            return 1;
        // The deepest entry wins. did_create() clears the deletions under a new
        // opaque root, so a deeper deletion came from a later step.
        long deleted_depth = -1;
        for (const auto &d : will_not_exist) {
            if (is_under(path, d))
                deleted_depth = std::max<long>(deleted_depth, static_cast<long>(d.size()));
        }
        long opaque_depth = -1;
        for (const auto &o : opaque) {
            if (is_under(path, o) && path != o)
                opaque_depth = std::max<long>(opaque_depth, static_cast<long>(o.size()));
        }
        if (opaque_depth >= 0 && opaque_depth > deleted_depth)
            return -1;
        if (deleted_depth >= 0)
            return 0;
        return resolve_node(path, root) != nullptr ? 1 : 0;
    }

    bool file_exists(const std::string &raw) const {
        const std::string path = res_path(raw);
        if (will_exist_files.count(path))
            return true;
        if (removed_files.count(path))
            return false;
        return FileAccess::file_exists(to_godot(path));
    }

    void did_create_file(const std::string &raw) {
        const std::string path = res_path(raw);
        removed_files.erase(path);
        will_exist_files.insert(path);
    }

    void invalidate_scene() {
        root = nullptr;
        will_exist.clear();
        will_not_exist.clear();
        script_changed.clear();
        created_types.clear();
        opaque.clear();
    }

    void did_create(const std::string &path, bool opaque_subtree = false) {
        will_exist.insert(path);
        if (opaque_subtree) {
            for (auto it = will_not_exist.begin(); it != will_not_exist.end();)
                it = is_under(*it, path) ? will_not_exist.erase(it) : std::next(it);
            opaque.push_back(path);
        }
    }

    void did_delete(const std::string &path) {
        for (auto it = will_exist.begin(); it != will_exist.end();)
            it = is_under(*it, path) ? will_exist.erase(it) : std::next(it);
        for (auto it = script_changed.begin(); it != script_changed.end();)
            it = is_under(*it, path) ? script_changed.erase(it) : std::next(it);
        for (auto it = created_types.begin(); it != created_types.end();)
            it = is_under(it->first, path) ? created_types.erase(it) : std::next(it);
        opaque.erase(std::remove_if(opaque.begin(), opaque.end(), [&](const std::string &o) { return is_under(o, path); }),
                     opaque.end());
        will_not_exist.insert(path);
    }

    void did_move(const std::string &path, const std::string &new_path) {
        did_delete(path);
        did_create(new_path, true);
    }
};

/// The result of validating one step: "ok", "unchecked", or an error message.
struct Validation {
    enum Kind { Ok, Unknown, Failed } kind;
    std::string message;
    std::string text() const { return kind == Ok ? "ok" : kind == Unknown ? "unchecked" : message; }
};

Validation ok() { return {Validation::Ok, ""}; }
Validation unknown() { return {Validation::Unknown, ""}; }
Validation failed(const std::string &m) { return {Validation::Failed, m}; }

bool has_property(const TypedArray<Dictionary> &list, const std::string &name) {
    const String wanted = to_godot(name);
    for (int64_t i = 0; i < list.size(); ++i) {
        const Dictionary d = list[i];
        if (String(d.get("name", "")) == wanted)
            return true;
    }
    return false;
}

Validation validate_step(const std::string &method, const json &params, SceneModel &model) {
    if (method == "batch")
        return failed("batch steps cannot nest batch");
    static const std::set<std::string> scene_switches = {"sceneOpen",    "sceneActivate", "sceneCreate",
                                                         "sceneExtract", "sceneSaveAs",   "sceneClose",
                                                         "sceneReload"};
    if (scene_switches.count(method)) {
        model.invalidate_scene();
        return unknown();
    }
    // File steps do not need the scene.
    if (method == "scriptCreate") {
        const auto r = proto::decode<proto::ScriptCreateRequest>(params);
        if (trim(r.path).empty())
            return failed("invalid path: " + r.path);
        if (model.file_exists(r.path))
            return failed("a file already exists at " + r.path);
        model.did_create_file(r.path);
        return ok();
    }
    if (method == "scriptPatch") {
        const auto r = proto::decode<proto::ScriptPatchRequest>(params);
        return model.file_exists(r.path) ? ok() : failed("script not found: " + r.path);
    }
    if (method == "shaderCreate") {
        const auto r = proto::decode<proto::ShaderCreateRequest>(params);
        if (trim(r.path).empty())
            return failed("invalid path: " + r.path);
        if (!r.overwrite && model.file_exists(r.path))
            return failed("a file already exists at " + r.path);
        model.did_create_file(r.path);
        return ok();
    }
    if (method == "shaderPatch") {
        const auto r = proto::decode<proto::ShaderPatchRequest>(params);
        return model.file_exists(r.path) ? ok() : failed("shader not found: " + r.path);
    }
    if (method == "visualShaderCreate") {
        const auto r = proto::decode<proto::VisualShaderCreateRequest>(params);
        if (trim(r.path).empty())
            return failed("invalid path: " + r.path);
        if (!r.overwrite && model.file_exists(r.path))
            return failed("a file already exists at " + r.path);
        model.did_create_file(r.path);
        return ok();
    }
    if (model.root == nullptr)
        return unknown();

    auto require = [&](const std::string &raw, const std::string &what = "node") -> std::string {
        const std::string path = norm(raw);
        return model.node_exists(path) == 0 ? what + " not found: " + path : "";
    };
    auto require_only = [&](const std::string &raw) {
        const std::string missing = require(raw);
        return missing.empty() ? ok() : failed(missing);
    };

    if (method == "nodeCreate") {
        const auto r = proto::decode<proto::NodeCreateRequest>(params);
        std::pair<std::string, std::string> split;
        try {
            split = split_creation_path(r.path);
        } catch (const RpcError &) {
            return failed("invalid node path: " + r.path);
        }
        const std::string parent = norm(split.first);
        if (auto m = require(parent, "parent"); !m.empty())
            return failed(m);
        const std::string path = child_path(parent, split.second);
        if (model.node_exists(path) == 1)
            return failed("a node already exists at " + path);
        const std::string type = trim(r.type.value_or(""));
        const std::string scene = trim(r.scene_type.value_or(""));
        if (!type.empty()) {
            auto *db = ClassDBSingleton::get_singleton();
            if (!db->class_exists(to_godot(type)))
                return failed("unknown Godot type '" + type + "'");
            if (type == "AnimationMixer" || !db->can_instantiate(to_godot(type)))
                return failed("type '" + type + "' cannot be instantiated");
            model.did_create(path);
            model.created_types[path] = type;
        } else if (!scene.empty()) {
            if (!model.file_exists(scene))
                return failed("scene not found: " + scene);
            model.did_create(path, true);
        } else {
            return failed("provide exactly one of type or scene type");
        }
        return ok();
    }
    if (method == "nodeDelete") {
        const std::string path = norm(proto::decode<proto::NodeDeleteRequest>(params).path);
        if (path == "/")
            return failed("cannot delete the scene root");
        if (auto m = require(path); !m.empty())
            return failed(m);
        model.did_delete(path);
        return ok();
    }
    if (method == "nodeRename") {
        const auto r = proto::decode<proto::NodeRenameRequest>(params);
        const std::string path = norm(r.path);
        const std::string new_name = trim(r.new_name);
        if (new_name.empty())
            return failed("new node name may not be empty");
        if (auto m = require(path); !m.empty())
            return failed(m);
        if (path != "/")
            model.did_move(path, child_path(parent_of(path), new_name));
        return ok();
    }
    if (method == "nodeMove") {
        const auto r = proto::decode<proto::NodeMoveRequest>(params);
        const std::string path = norm(r.path);
        if (path == "/")
            return failed("cannot move the scene root");
        if (auto m = require(path); !m.empty())
            return failed(m);
        const std::string new_parent = trim(r.new_path.value_or(""));
        if (!new_parent.empty()) {
            const std::string parent = norm(new_parent);
            if (auto m = require(parent, "target parent"); !m.empty())
                return failed(m);
            if (is_under(parent, path))
                return failed("cannot move a node into itself or one of its descendants");
            model.did_move(path, child_path(parent, path.substr(path.rfind('/') + 1)));
        } else if (!r.index) {
            return failed("provide either a new path or an index");
        }
        return ok();
    }
    if (method == "nodeDuplicate") {
        const auto r = proto::decode<proto::NodeDuplicateRequest>(params);
        if (auto m = require(r.source_path, "source node"); !m.empty())
            return failed(m);
        std::pair<std::string, std::string> split;
        try {
            split = split_creation_path(r.target_path);
        } catch (const RpcError &) {
            return failed("invalid target path: " + r.target_path);
        }
        const std::string parent = norm(split.first);
        if (auto m = require(parent, "target parent"); !m.empty())
            return failed(m);
        model.did_create(child_path(parent, split.second), true);
        return ok();
    }
    if (method == "uiBuild") {
        const auto r = proto::decode<proto::UIBuildRequest>(params);
        const std::string parent = norm(r.parent_path);
        if (auto m = require(parent, "parent"); !m.empty())
            return failed(m);
        if (!r.dry_run) {
            std::function<void(const proto::UINodeSpec &, const std::string &)> register_ui =
                [&](const proto::UINodeSpec &spec, const std::string &p) {
                    const std::string raw_name = trim(spec.name.value_or(""));
                    const std::string name = raw_name.empty() ? trim(spec.type) : raw_name;
                    if (name.empty())
                        return;
                    const std::string path = child_path(p, name);
                    model.did_create(path);
                    if (!spec.type.empty())
                        model.created_types[path] = spec.type;
                    std::set<std::string> seen_children;
                    bool has_duplicate_child = false;
                    for (const auto &child : spec.children) {
                        const std::string cname = trim(child.name.value_or(""));
                        const std::string eff = cname.empty() ? trim(child.type) : cname;
                        if (!eff.empty() && !seen_children.insert(eff).second) {
                            has_duplicate_child = true;
                            break;
                        }
                    }
                    if (has_duplicate_child) {
                        // Godot auto-renames colliding unnamed siblings, so the
                        // subtree under `path` cannot be predicted statically.
                        model.did_create(path, true);
                        return;
                    }
                    for (const auto &child : spec.children)
                        register_ui(child, path);
                };
            register_ui(r.spec, parent);
        }
        return ok();
    }
    if (method == "nodeSetProperty") {
        const auto r = proto::decode<proto::NodeSetPropertyRequest>(params);
        const std::string path = norm(r.path);
        if (auto m = require(path); !m.empty())
            return failed(m);
        const std::string base = r.property_name.substr(0, r.property_name.find(':'));
        if (model.script_changed.count(path))
            return ok();
        const bool is_theme_override = base.rfind("theme_override_", 0) == 0;
        if (auto it = model.created_types.find(path); it != model.created_types.end()) {
            auto *db = ClassDBSingleton::get_singleton();
            if (is_theme_override && db->is_parent_class(to_godot(it->second), String("Control")))
                return ok();
            if (!has_property(db->class_get_property_list(to_godot(it->second)), base))
                return failed(it->second + " at " + path + " has no property '" + r.property_name + "'");
        } else if (!model.will_exist.count(path) && model.node_exists(path) == 1) {
            if (Node *node = resolve_node(path, model.root); node && !has_property(node->get_property_list(), base)) {
                if (!(is_theme_override && node->is_class("Control")))
                    return failed("node " + path + " has no property '" + r.property_name + "'");
            }
        }
        return ok();
    }
    if (method == "nodeArrayAppend" || method == "nodeArrayRemove" || method == "nodeGroupsSet" ||
        method == "nodeTransform2D" || method == "nodeTransform3D" || method == "nodeFitShape")
        return require_only(params.value("path", ""));
    if (method == "scriptAttach") {
        const auto r = proto::decode<proto::ScriptAttachRequest>(params);
        if (auto m = require(r.node_path); !m.empty())
            return failed(m);
        if (!model.file_exists(r.script_path))
            return failed("script not found: " + r.script_path);
        model.script_changed.insert(norm(r.node_path));
        return ok();
    }
    if (method == "scriptDetach") {
        const auto r = proto::decode<proto::ScriptDetachRequest>(params);
        if (auto m = require(r.node_path); !m.empty())
            return failed(m);
        model.script_changed.insert(norm(r.node_path));
        return ok();
    }
    return unknown();
}

/// The batch capability of one step. Some methods depend on their params.
const char *capability_of(const std::string &method, const json &params) {
    const proto::MethodInfo *info = proto::find_method(method);
    if (info == nullptr || info->batch_capability == nullptr)
        return nullptr;
    if (method == "nodeCreate" && !params.value("scene_type", std::string()).empty())
        return "none";
    if (method == "nodeMove" && params.value("new_path", std::string()).empty())
        return "none";
    if (method == "visualShaderEdit" && params.value("dry_run", false))
        return "read_only";
    if (method == "curveSet" || method == "environmentCreate" || method == "gradientTextureCreate" ||
        method == "noiseTextureCreate") {
        return (params.contains("slot") && !params["slot"].is_null()) ? "undo" : "none";
    }
    return info->batch_capability;
}

std::string request_summary(const std::string &method, const json &params) {
    std::string out;
    if (params.is_object()) {
        for (auto it = params.begin(); it != params.end(); ++it) {
            std::string value;
            if (it->is_string())
                value = it->get<std::string>();
            else if (it->is_array()) {
                for (const auto &v : *it)
                    value += (value.empty() ? "" : ",") + (v.is_string() ? v.get<std::string>() : v.dump());
            } else
                value = it->dump();
            out += (out.empty() ? "" : ", ") + it.key() + "=" + value;
        }
    }
    return method + "(" + out + ")";
}

// ---------------------------------------------------------------------------
// Execution

struct BatchRun : std::enable_shared_from_this<BatchRun> {
    XoEditorPlugin *plugin;
    proto::BatchRequest request;
    Reply reply;
    std::vector<std::string> methods;
    std::vector<json> params;
    std::vector<proto::BatchStepResult> results;
    std::vector<proto::BatchStepResult> executed;
    std::optional<std::int64_t> failed_index;
    HistoryPosition before;
    HistoryPosition position;
    bool scene_history_changed = false;
    /// A step (such as editor undo) moved the history below `before`.
    bool went_below_start = false;
    std::uint64_t remote_before = 0;
    std::set<std::string> scenes_before;
    std::size_t next = 0;
    bool waiting = false;

    BatchRun(XoEditorPlugin *p, proto::BatchRequest r, Reply rep) : plugin(p), request(std::move(r)), reply(rep) {}

    void start() {
        before = history_position();
        position = before;
        remote_before = plugin->dispatcher().remote_change_count();
        const PackedStringArray open = EditorInterface::get_singleton()->get_open_scenes();
        for (int64_t i = 0; i < open.size(); ++i)
            scenes_before.insert(to_std(open[i]));
        advance();
    }

    /// Runs steps until one waits for a later frame or all are done.
    void advance() {
        while (next < request.steps.size()) {
            const std::size_t index = next;
            if (failed_index && request.stop_on_failure && static_cast<std::int64_t>(index) > *failed_index) {
                proto::BatchStepResult skipped = results[index];
                skipped.status = "skipped";
                executed.push_back(skipped);
                ++next;
                continue;
            }
            waiting = true;
            bool finished_now = false;
            auto self = shared_from_this();
            plugin->dispatcher().dispatch_local(methods[index], params[index], [self, index, &finished_now](const json &response) {
                self->step_done(index, response);
                if (self->waiting) {
                    // The sink ran before dispatch_local returned.
                    finished_now = true;
                    self->waiting = false;
                } else {
                    self->advance();
                }
            });
            if (!finished_now) {
                waiting = false; // the sink calls advance() on a later frame
                return;
            }
        }
        finish();
    }

    void step_done(std::size_t index, const json &response) {
        const HistoryPosition after = history_position();
        if (after.scene_history_id != position.scene_history_id)
            scene_history_changed = true;
        if (after.global_action_index < before.global_action_index ||
            (after.scene_history_id == before.scene_history_id &&
             after.scene_action_index < before.scene_action_index))
            went_below_start = true;
        const std::int64_t scene_delta = after.scene_history_id == position.scene_history_id
                                             ? std::max<std::int64_t>(0, after.scene_action_index - position.scene_action_index)
                                             : 0;
        const std::int64_t committed =
            scene_delta + std::max<std::int64_t>(0, after.global_action_index - position.global_action_index);
        position = after;

        proto::BatchStepResult r = results[index];
        r.undo_actions_committed = committed;
        if (response.contains("error")) {
            if (!failed_index)
                failed_index = static_cast<std::int64_t>(index);
            r.status = "failed";
            r.error = response["error"].value("message", std::string("error"));
        } else {
            r.status = "ok";
            const proto::MethodInfo *info = proto::find_method(methods[index]);
            r.reply = json{{"kind", info && info->reply_kind ? info->reply_kind : methods[index]},
                           {"result", response.value("result", json())}};
        }
        executed.push_back(std::move(r));
        ++next;
    }

    void finish() {
        proto::BatchResult out;
        out.dry_run = false;
        out.failed_index = failed_index;
        out.executed_count = std::count_if(executed.begin(), executed.end(), [](const proto::BatchStepResult &s) {
            return s.status == "ok" || s.status == "failed";
        });
        out.rollback_scope = failed_index ? "disabled" : "not_needed";
        out.undo_before = to_proto(before);

        if (failed_index && request.rollback_on_failure)
            rollback(out);

        out.ok = !failed_index;
        out.rolled_back = out.rollback_scope == "full" || out.rollback_scope == "partial";
        out.steps = executed;
        out.undo_after = to_proto(history_position());
        out.left_state = build_left_state(out);
        reply.ok(json(out));
    }

    proto::BatchLeftState build_left_state(const proto::BatchResult &out) const {
        proto::BatchLeftState ls;
        EditorInterface *ei = EditorInterface::get_singleton();
        Node *root = ei->get_edited_scene_root();
        const std::string cur = root ? to_std(root->get_scene_file_path()) : "";
        if (!cur.empty())
            ls.current_scene = cur;
        if (auto unsaved = unsaved_scene_paths()) {
            for (int64_t i = 0; i < unsaved->size(); ++i)
                ls.unsaved_scenes.push_back(to_std((*unsaved)[i]));
            if (root != nullptr)
                ls.current_scene_unsaved = cur.empty() || unsaved->has(root->get_scene_file_path());
        } else if (root != nullptr) {
            ls.current_scene_unsaved = cur.empty();
        }
        const PackedStringArray open = ei->get_open_scenes();
        for (int64_t i = 0; i < open.size(); ++i) {
            const std::string p = to_std(open[i]);
            if (!p.empty() && !scenes_before.count(p))
                ls.scenes_opened.push_back(p);
        }
        if (failed_index) {
            auto join_indices = [](const std::vector<std::int64_t> &idxs) {
                std::string s;
                for (std::int64_t idx : idxs)
                    s += (s.empty() ? "" : ", ") + std::to_string(idx);
                return s;
            };
            std::vector<std::int64_t> undone, retained;
            for (const auto &st : out.steps) {
                if (st.status == "rolled_back")
                    undone.push_back(st.index);
                else if (st.status == "not_rolled_back")
                    retained.push_back(st.index);
            }
            if (out.rollback_scope == "full") {
                ls.resume_index = 0;
                ls.next_step = "All steps were undone. Fix step " + std::to_string(*failed_index) +
                               " and run the whole batch again.";
            } else if (out.rollback_scope == "partial") {
                const std::string undo_summary =
                    undone.empty() ? "No undo actions ran." : "Undo actions from steps " + join_indices(undone) + " ran.";
                ls.next_step = undo_summary + " Effects from steps " + join_indices(retained) + " remain. Step " +
                               std::to_string(*failed_index) +
                               " failed. Inspect the scene and files, then make a new batch with only the changes still needed.";
            } else if (out.rollback_scope == "failed") {
                const std::string ret_text =
                    retained.empty() ? "" : " Effects from steps " + join_indices(retained) + " remain.";
                ls.next_step = "Rollback was skipped or incomplete." + ret_text +
                               " Inspect the scene, files, and each step status before deciding what to retry.";
            } else {
                ls.next_step = "No rollback occurred. Steps before and possibly at " + std::to_string(*failed_index) +
                               " kept their effects. Inspect each step status and the scene before deciding what to retry.";
            }
        }
        return ls;
    }

    void mark_not_rolled_back(proto::BatchResult &out) {
        for (auto &s : executed) {
            if (s.status == "ok" && s.capability.value_or("") != "read_only") {
                s.status = "not_rolled_back";
                out.unrolled_steps.push_back(s.index);
            }
        }
    }

    void rollback(proto::BatchResult &out) {
        const HistoryPosition after_failure = history_position();
        // A rollback walks the undo history back to `before`. That would also
        // revert what another client did in the meantime, so do not do it.
        if (plugin->dispatcher().remote_change_count() != remote_before) {
            mark_not_rolled_back(out);
            out.rollback_scope = "failed";
            out.rollback_error =
                "another client changed the project during the batch; rollback skipped so its work is not reverted";
            return;
        }
        // The action counts are only comparable inside one scene history.
        if (scene_history_changed || after_failure.scene_history_id != before.scene_history_id) {
            mark_not_rolled_back(out);
            out.rollback_scope = "failed";
            out.rollback_error = "the edited scene changed during the batch; rollback skipped";
            return;
        }
        // A step that undid actions from before the batch makes the start
        // position unreachable. More undo steps would revert more user work.
        if (went_below_start) {
            mark_not_rolled_back(out);
            out.rollback_scope = "failed";
            out.rollback_error = "a step undid actions from before the batch; rollback skipped";
            return;
        }
        // Undo the net change from the batch start. The sum of the step counts
        // is not correct when a step moved the history back.
        const std::int64_t committed = (after_failure.scene_action_index - before.scene_action_index) +
                                       (after_failure.global_action_index - before.global_action_index);
        for (std::int64_t i = 0; i < committed; ++i) {
            if (!editor_history_step(false))
                break;
        }
        const HistoryPosition restored = history_position();
        const bool restored_ok = restored.scene_action_index == before.scene_action_index &&
                                 restored.global_action_index == before.global_action_index;
        for (auto &s : executed) {
            if (s.index > *failed_index || !(s.status == "ok" || s.status == "failed"))
                continue;
            if (s.undo_actions_committed > 0) {
                s.status = "rolled_back";
            } else if (s.capability.value_or("") == "none" && s.status == "ok") {
                // Undo-capable steps without actions did nothing. Only steps
                // that cannot be undone make the rollback partial.
                s.status = "not_rolled_back";
                out.unrolled_steps.push_back(s.index);
            }
        }
        if (!restored_ok) {
            out.rollback_scope = "failed";
            out.rollback_error = "the undo history could not be returned to the batch start";
        } else {
            out.rollback_scope = out.unrolled_steps.empty() ? "full" : "partial";
        }
        if (committed > 0)
            EditorInterface::get_singleton()->mark_scene_as_unsaved();
    }

    static proto::BatchUndoPosition to_proto(const HistoryPosition &p) {
        proto::BatchUndoPosition out;
        out.scene_history_id = p.scene_history_id;
        out.scene_action_index = p.scene_action_index;
        out.global_action_index = p.global_action_index;
        out.merged_index = p.merged_index();
        return out;
    }
};

} // namespace

void register_batch_handlers(XoEditorPlugin &plugin) {
    plugin.dispatcher().on_async<proto::method::batch>([p = &plugin](const proto::BatchRequest &request,
                                                                     const Reply &reply) {
        if (request.steps.empty())
            fail("The batch has no steps");
        if (request.rollback_on_failure && !request.stop_on_failure)
            fail("rollback_on_failure requires stop_on_failure");

        auto run = std::make_shared<BatchRun>(p, request, reply);
        SceneModel model;
        model.root = EditorInterface::get_singleton()->get_edited_scene_root();
        bool invalid = false;
        for (std::size_t i = 0; i < request.steps.size(); ++i) {
            const proto::BatchStep &step = request.steps[i];
            const json &req = step.request;
            const std::string method = req.is_object() ? req.value("method", std::string()) : std::string();
            const json params = req.is_object() ? req.value("params", json::object()) : json::object();
            run->methods.push_back(method);
            run->params.push_back(params);

            proto::BatchStepResult r;
            r.index = static_cast<std::int64_t>(i);
            r.label = step.label;
            r.args = step.args;
            r.request_summary = request_summary(method, params);
            Validation v;
            const char *capability = capability_of(method, params);
            if (method.empty()) {
                v = failed("the step has no method");
            } else if (!p->dispatcher().has_method(method)) {
                v = failed("unknown method '" + method + "'");
            } else if (capability == nullptr) {
                v = failed("this command cannot run inside a batch");
            } else if (request.strict && std::string(capability) == "none") {
                v = failed("--strict: this step could not be rolled back");
            } else {
                try {
                    v = validate_step(method, params, model);
                } catch (const RpcError &e) {
                    v = failed(e.what());
                }
            }
            if (capability)
                r.capability = capability;
            const bool bad = v.kind == Validation::Failed;
            invalid = invalid || bad;
            r.status = bad ? "invalid" : "validated";
            r.validation = v.text();
            if (bad)
                r.error = v.text();
            run->results.push_back(std::move(r));
        }

        if (invalid || request.dry_run) {
            proto::BatchResult out;
            out.ok = !invalid;
            out.dry_run = request.dry_run;
            out.steps = run->results;
            for (const auto &s : run->results) {
                if (s.status == "invalid") {
                    out.failed_index = s.index;
                    break;
                }
            }
            out.rollback_scope = "not_needed";
            reply.ok(json(out));
            return;
        }
        run->start();
    });
}

} // namespace xo
