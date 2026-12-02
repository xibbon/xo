// spriteframes and AnimatedSprite requests (port of the spriteFrames* and
// animatedSprite* cases in Xogot/Mac/XogotRemoteControl.swift).
//
// A target is a saved SpriteFrames resource (--resource) or the SpriteFrames
// of an AnimatedSprite2D/3D node in the edited scene (--node). Each change is
// one undoable editor action. The UndoRedo of Godot marks the SpriteFrames as
// edited, so the editor saves a changed .tres file on the next scene save or
// Save All. This is the same as the Swift server and the SpriteFrames panel.
#include <algorithm>
#include <functional>
#include <set>

#include <godot_cpp/classes/animated_sprite2d.hpp>
#include <godot_cpp/classes/animated_sprite3d.hpp>
#include <godot_cpp/classes/atlas_texture.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/sprite_frames.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

#include "../editor_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

// ---------------------------------------------------------------------------
// Targets

struct Target {
    std::string target;
    std::string kind; // "resource" or "node"
    std::optional<std::string> resource_path;
    std::optional<std::string> node_path;
    Ref<SpriteFrames> frames;
    Node *sprite = nullptr;
};

bool is_animated_sprite(Node *node) {
    return Object::cast_to<AnimatedSprite2D>(node) != nullptr || Object::cast_to<AnimatedSprite3D>(node) != nullptr;
}

/// resolveAnimatedSpriteNode: the node and its trimmed request path.
std::pair<std::string, Node *> resolve_sprite(const std::string &raw) {
    Node *root = edited_scene_root();
    const std::string path = trim(raw);
    Node *node = resolve_node(path, root);
    if (node == nullptr)
        fail("Could not resolve node path: " + path);
    if (!is_animated_sprite(node))
        fail("Node is not an AnimatedSprite2D or AnimatedSprite3D: " + path);
    return {path, node};
}

/// The SpriteFrames of an AnimatedSprite node, or null.
Ref<SpriteFrames> sprite_frames_of(Node *node) { return node->get("sprite_frames"); }

Ref<SpriteFrames> require_sprite_frames(Node *node) {
    Ref<SpriteFrames> frames = sprite_frames_of(node);
    if (frames.is_null())
        fail("AnimatedSprite node does not have a SpriteFrames resource assigned");
    return frames;
}

std::optional<std::string> path_of(const Ref<Resource> &resource) {
    if (resource.is_null() || resource->get_path().is_empty())
        return std::nullopt;
    return to_std(resource->get_path());
}

/// Loads a resource of one class, or returns null. The exists() check keeps
/// errors about missing files out of the Output log.
Ref<Resource> load_resource(const std::string &path, const char *type) {
    ResourceLoader *loader = ResourceLoader::get_singleton();
    const String p = to_godot(path);
    if (!loader->exists(p, type))
        return Ref<Resource>();
    return loader->load(p, type, ResourceLoader::CACHE_MODE_REUSE);
}

Target resolve_target(const proto::SpriteFramesTarget &request) {
    const std::string resource = trim(request.resource_path.value_or(""));
    const std::string node = trim(request.node_path.value_or(""));
    if (resource.empty() == node.empty())
        fail("Provide exactly one SpriteFrames target: --resource PATH or --node PATH");
    Target t;
    if (!resource.empty()) {
        const std::string path = res_path(resource);
        t.frames = load_resource(path, "SpriteFrames");
        if (t.frames.is_null())
            fail("Could not load SpriteFrames resource: " + path);
        t.target = path;
        t.kind = "resource";
        t.resource_path = path;
        return t;
    }
    auto [path, sprite] = resolve_sprite(node);
    t.frames = require_sprite_frames(sprite);
    t.target = path;
    t.kind = "node";
    t.resource_path = path_of(t.frames);
    t.node_path = path;
    t.sprite = sprite;
    return t;
}

/// EditorNode::is_resource_read_only with foreign resources not writable:
/// an imported resource, or a built-in resource of an imported scene that is
/// not the edited scene.
bool is_read_only(const Ref<Resource> &resource) {
    const String path = resource->get_path();
    if (path.is_empty())
        return false;
    const int sep = path.find("::");
    if (sep < 0)
        return FileAccess::file_exists(path + String(".import"));
    const String base = path.substr(0, sep);
    if (!FileAccess::file_exists(base + String(".import")))
        return false;
    Node *root = EditorInterface::get_singleton()->get_edited_scene_root();
    return !(root != nullptr && root->get_scene_file_path() == base);
}

// ---------------------------------------------------------------------------
// Replies

std::string sprite_string(Node *node, const char *method) { return to_std(String(node->call(method))); }

std::vector<std::string> animation_names(const Ref<SpriteFrames> &frames) {
    std::vector<std::string> out;
    const PackedStringArray names = frames->get_animation_names();
    for (int64_t i = 0; i < names.size(); ++i)
        out.push_back(to_std(names[i]));
    return out;
}

int64_t total_frames(const Ref<SpriteFrames> &frames) {
    int64_t total = 0;
    for (const auto &name : animation_names(frames))
        total += frames->get_frame_count(to_godot(name));
    return total;
}

proto::AnimatedSpriteStateResult sprite_state(const std::string &path, Node *node) {
    proto::AnimatedSpriteStateResult r;
    r.node_path = path;
    r.node_type = to_std(node->get_class());
    r.resource_path = path_of(sprite_frames_of(node));
    r.animation = sprite_string(node, "get_animation");
    r.autoplay = sprite_string(node, "get_autoplay");
    r.frame = int64_t(node->call("get_frame"));
    r.frame_progress = double(node->call("get_frame_progress"));
    r.speed_scale = double(node->get("speed_scale"));
    r.playing = bool(node->call("is_playing"));
    r.playing_speed = double(node->call("get_playing_speed"));
    return r;
}

proto::SpriteFramesAnimationEntry animation_entry(const Target &t, const std::string &animation) {
    const StringName name = to_godot(animation);
    proto::SpriteFramesAnimationEntry e;
    e.target = t.target;
    e.name = animation;
    e.fps = t.frames->get_animation_speed(name);
    e.loop = t.frames->get_animation_loop(name);
    e.frame_count = t.frames->get_frame_count(name);
    e.autoplay = t.sprite != nullptr && sprite_string(t.sprite, "get_autoplay") == animation;
    e.current = t.sprite != nullptr && sprite_string(t.sprite, "get_animation") == animation;
    return e;
}

proto::SpriteFramesFrameEntry frame_entry(const Target &t, const std::string &animation, int64_t index) {
    const StringName name = to_godot(animation);
    const Ref<Texture2D> texture = t.frames->get_frame_texture(name, static_cast<int32_t>(index));
    const Ref<AtlasTexture> atlas = texture;
    proto::SpriteFramesFrameEntry e;
    e.target = t.target;
    e.animation = animation;
    e.index = index;
    e.texture_path = path_of(texture);
    e.texture_type = texture.is_valid() ? to_std(texture->get_class()) : "";
    e.duration = t.frames->get_frame_duration(name, static_cast<int32_t>(index));
    e.is_atlas = atlas.is_valid();
    if (atlas.is_valid()) {
        e.atlas_path = path_of(atlas->get_atlas());
        const Rect2 region = atlas->get_region();
        e.region = proto::TileRect2i{int64_t(region.position.x), int64_t(region.position.y), int64_t(region.size.x),
                                     int64_t(region.size.y)};
    }
    return e;
}

proto::SpriteFramesMutationResult mutation_result(const Target &t, const std::optional<std::string> &animation,
                                                  int64_t changed) {
    proto::SpriteFramesMutationResult r;
    r.target = t.target;
    r.animation = animation;
    r.changed_count = changed;
    r.animation_count = static_cast<int64_t>(animation_names(t.frames).size());
    if (animation && t.frames->has_animation(to_godot(*animation)))
        r.frame_count = t.frames->get_frame_count(to_godot(*animation));
    else
        r.frame_count = total_frames(t.frames);
    return r;
}

// ---------------------------------------------------------------------------
// Validation (the Swift messages)

std::string animation_name(const std::string &raw) {
    const std::string name = trim(raw);
    if (name.empty())
        fail("Animation name may not be empty");
    if (name.find('/') != std::string::npos)
        fail("Animation name may not contain '/'");
    if (name.find(',') != std::string::npos)
        fail("Animation name may not contain ','");
    return name;
}

std::string existing_animation(const std::string &raw, const Ref<SpriteFrames> &frames) {
    const std::string name = animation_name(raw);
    if (!frames->has_animation(to_godot(name)))
        fail("SpriteFrames animation does not exist: " + name);
    return name;
}

std::string new_animation(const std::string &raw, const Ref<SpriteFrames> &frames) {
    const std::string name = animation_name(raw);
    if (frames->has_animation(to_godot(name)))
        fail("SpriteFrames animation already exists: " + name);
    return name;
}

double valid_fps(double fps) {
    if (!(fps >= 0))
        fail("Animation FPS must be 0 or greater");
    return fps;
}

double valid_duration(double duration) {
    if (!(duration >= 0.01))
        fail("Frame duration must be at least 0.01");
    return duration;
}

int64_t frame_count(const Ref<SpriteFrames> &frames, const std::string &animation) {
    return frames->get_frame_count(to_godot(animation));
}

int64_t valid_index(int64_t index, const std::string &animation, const Ref<SpriteFrames> &frames) {
    const int64_t count = frame_count(frames, animation);
    if (index < 0 || index >= count)
        fail("Frame index " + std::to_string(index) + " is outside 0..<" + std::to_string(count));
    return index;
}

int64_t valid_insert_index(const std::optional<int64_t> &requested, const std::string &animation,
                           const Ref<SpriteFrames> &frames) {
    const int64_t count = frame_count(frames, animation);
    const int64_t index = requested.value_or(count);
    if (index < 0 || index > count)
        fail("Insert index " + std::to_string(index) + " is outside 0..." + std::to_string(count));
    return index;
}

/// The indexes without duplicates, in ascending order.
std::vector<int64_t> valid_indexes(const std::vector<int64_t> &indexes, const std::string &animation,
                                   const Ref<SpriteFrames> &frames) {
    if (indexes.empty())
        fail("Provide at least one frame index");
    const std::set<int64_t> unique(indexes.begin(), indexes.end());
    for (int64_t index : unique)
        valid_index(index, animation, frames);
    return {unique.begin(), unique.end()};
}

Ref<Texture2D> load_texture(const std::string &raw) {
    const std::string trimmed = trim(raw);
    if (trimmed.empty())
        fail("Path may not be empty");
    const std::string path = res_path(trimmed);
    Ref<Texture2D> texture = load_resource(path, "Texture2D");
    if (texture.is_null())
        fail("Could not load Texture2D resource: " + path);
    return texture;
}

// ---------------------------------------------------------------------------
// Snapshots for undo

struct FrameSnapshot {
    int64_t index;
    Ref<Texture2D> texture;
    double duration;
};

struct AnimationSnapshot {
    std::string name;
    double fps;
    bool loop;
    std::vector<FrameSnapshot> frames;
};

FrameSnapshot frame_snapshot(const Ref<SpriteFrames> &frames, const std::string &animation, int64_t index) {
    const StringName name = to_godot(animation);
    return {index, frames->get_frame_texture(name, static_cast<int32_t>(index)),
            frames->get_frame_duration(name, static_cast<int32_t>(index))};
}

AnimationSnapshot animation_snapshot(const Ref<SpriteFrames> &frames, const std::string &animation) {
    const StringName name = to_godot(animation);
    AnimationSnapshot s{animation, frames->get_animation_speed(name), frames->get_animation_loop(name), {}};
    const int64_t count = frames->get_frame_count(name);
    for (int64_t i = 0; i < count; ++i)
        s.frames.push_back(frame_snapshot(frames, animation, i));
    return s;
}

void undo_restore_animation(UndoAction &action, const Ref<SpriteFrames> &frames, const AnimationSnapshot &s) {
    const StringName name = to_godot(s.name);
    action->add_undo_method(frames.ptr(), "add_animation", name);
    action->add_undo_method(frames.ptr(), "set_animation_speed", name, s.fps);
    action->add_undo_method(frames.ptr(), "set_animation_loop", name, s.loop);
    for (const auto &f : s.frames)
        action->add_undo_method(frames.ptr(), "add_frame", name, f.texture, f.duration, f.index);
}

// ---------------------------------------------------------------------------
// AnimatedSprite nodes that use a SpriteFrames

struct ReferenceChange {
    Node *node;
    StringName property;
    String old_value;
    String new_value;
};

/// The AnimatedSprite nodes of the edited scene (the root and the nodes it
/// owns) that use `frames`.
std::vector<Node *> nodes_referencing(const Ref<SpriteFrames> &frames) {
    std::vector<Node *> out;
    Node *root = EditorInterface::get_singleton()->get_edited_scene_root();
    if (root == nullptr)
        return out;
    std::function<void(Node *)> visit = [&](Node *node) {
        if (node != root && node->get_owner() != root)
            return;
        if (is_animated_sprite(node) && sprite_frames_of(node) == frames)
            out.push_back(node);
        for (int64_t i = 0; i < node->get_child_count(); ++i)
            visit(node->get_child(i));
    };
    visit(root);
    return out;
}

/// The animation and autoplay values to change when an animation gets a new
/// name. For a removed animation, `to` is the new animation of the nodes, and
/// `autoplay_to` is "".
std::vector<ReferenceChange> reference_changes(const Ref<SpriteFrames> &frames, const std::string &from,
                                               const std::string &to, const std::string &autoplay_to) {
    std::vector<ReferenceChange> out;
    const String old_name = to_godot(from), new_name = to_godot(to), new_autoplay = to_godot(autoplay_to);
    for (Node *node : nodes_referencing(frames)) {
        if (String(node->call("get_animation")) == old_name)
            out.push_back({node, "animation", old_name, new_name});
        if (String(node->call("get_autoplay")) == old_name)
            out.push_back({node, "autoplay", old_name, new_autoplay});
    }
    return out;
}

/// The animation that the nodes show after `removed` is removed, the same as
/// SpriteFramesEditor::_find_next_animation: the first name in alphabetical
/// order, or the second when `removed` is the first. "" when no other is left.
/// (Swift xo sets ""; a sprite with no animation logs an engine error when it
/// asks for its frame count.)
std::string next_animation(const Ref<SpriteFrames> &frames, const std::string &removed) {
    PackedStringArray names = frames->get_animation_names();
    if (names.size() < 2)
        return "";
    names.sort();
    const std::string first = to_std(names[0]);
    return first == removed ? to_std(names[1]) : first;
}

/// After clear_all, the only animation is "default" and there is no autoplay.
std::vector<ReferenceChange> clear_all_reference_changes(const Ref<SpriteFrames> &frames) {
    std::vector<ReferenceChange> out;
    for (Node *node : nodes_referencing(frames)) {
        out.push_back({node, "animation", String(node->call("get_animation")), "default"});
        out.push_back({node, "autoplay", String(node->call("get_autoplay")), ""});
    }
    return out;
}

void add_reference_do(UndoAction &action, const std::vector<ReferenceChange> &changes) {
    for (const auto &c : changes)
        action->add_do_property(c.node, c.property, c.new_value);
}

void add_reference_undo(UndoAction &action, const std::vector<ReferenceChange> &changes) {
    for (const auto &c : changes)
        action->add_undo_property(c.node, c.property, c.old_value);
}

// ---------------------------------------------------------------------------
// Changes

/// The context of the undo action: the node for a node target (the history
/// of its scene). An action that also changes scene nodes goes to the history
/// of the edited scene. Otherwise Godot selects the history of the resource.
Object *undo_context(const Target &t, const std::vector<ReferenceChange> &changes = {}) {
    if (t.sprite != nullptr)
        return t.sprite;
    if (!changes.empty())
        return EditorInterface::get_singleton()->get_edited_scene_root();
    return nullptr;
}

void mark_changed() {
    EditorInterface *ei = EditorInterface::get_singleton();
    if (ei->get_edited_scene_root() != nullptr)
        ei->mark_scene_as_unsaved();
}

// ---------------------------------------------------------------------------
// Sprite sheets

std::vector<proto::TileRect2i> sheet_regions(const proto::SpriteFramesFrameAddSheetRequest &req,
                                             const Ref<Texture2D> &texture) {
    const Vector2 size = texture->get_size();
    const int64_t fw = req.frame_size.x, fh = req.frame_size.y;
    if (fw <= 0 || fh <= 0)
        fail("Frame size must be greater than zero");
    if (req.offset.x < 0 || req.offset.y < 0 || req.separation.x < 0 || req.separation.y < 0)
        fail("Offset and separation must be 0 or greater");
    const int64_t available_w = int64_t(size.x) - req.offset.x;
    const int64_t available_h = int64_t(size.y) - req.offset.y;
    if (available_w < fw || available_h < fh)
        fail("Frame size does not fit inside texture");
    const int64_t max_columns = 1 + (available_w - fw) / (fw + req.separation.x);
    const int64_t max_rows = 1 + (available_h - fh) / (fh + req.separation.y);
    const int64_t columns = req.columns.value_or(max_columns);
    const int64_t rows = req.rows.value_or(max_rows);
    if (columns <= 0 || rows <= 0 || columns > max_columns || rows > max_rows)
        fail("Requested sheet grid does not fit inside texture");

    auto region = [&](int64_t column, int64_t row) {
        return proto::TileRect2i{req.offset.x + column * (fw + req.separation.x),
                                 req.offset.y + row * (fh + req.separation.y), fw, fh};
    };
    // The order is <major>-<minor>: "lr-tb" goes left to right in a row,
    // then down to the next row.
    const std::string order = req.order.empty() ? "lr-tb" : req.order;
    const std::string major = order.substr(0, 2), minor = order.size() >= 5 ? order.substr(3, 2) : "tb";
    const bool columns_first = major == "lr" || major == "rl";
    const bool x_reversed = major == "rl" || minor == "rl";
    const bool y_reversed = major == "bt" || minor == "bt";
    std::vector<proto::TileRect2i> out;
    const int64_t outer = columns_first ? rows : columns, inner = columns_first ? columns : rows;
    for (int64_t o = 0; o < outer; ++o) {
        for (int64_t i = 0; i < inner; ++i) {
            int64_t column = columns_first ? i : o, row = columns_first ? o : i;
            if (x_reversed)
                column = columns - 1 - column;
            if (y_reversed)
                row = rows - 1 - row;
            out.push_back(region(column, row));
        }
    }
    if (req.limit)
        out.resize(static_cast<std::size_t>(std::clamp<int64_t>(*req.limit, 0, static_cast<int64_t>(out.size()))));
    if (out.empty())
        fail("Sprite sheet selection produced no frames");
    return out;
}

// ---------------------------------------------------------------------------
// Handlers: SpriteFrames

proto::SpriteFramesInfoResult info(const proto::SpriteFramesInfoRequest &req) {
    const Target t = resolve_target(req.target);
    proto::SpriteFramesInfoResult r;
    r.target = t.target;
    r.target_kind = t.kind;
    r.resource_path = t.resource_path;
    r.node_path = t.node_path;
    r.read_only = is_read_only(t.frames);
    r.animation_count = static_cast<int64_t>(animation_names(t.frames).size());
    r.frame_count = total_frames(t.frames);
    if (t.sprite != nullptr) {
        const auto state = sprite_state(*t.node_path, t.sprite);
        r.current_animation = state.animation;
        r.autoplay = state.autoplay;
        r.playing = state.playing;
        r.playing_speed = state.playing_speed;
    }
    return r;
}

proto::SpriteFramesAnimationListResult animation_list(const proto::SpriteFramesInfoRequest &req) {
    const Target t = resolve_target(req.target);
    proto::SpriteFramesAnimationListResult r;
    r.target = t.target;
    for (const auto &name : animation_names(t.frames))
        r.animations.push_back(animation_entry(t, name));
    return r;
}

proto::SpriteFramesAnimationEntry animation_create(const proto::SpriteFramesAnimationCreateRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = new_animation(req.animation, t.frames);
    const double fps = valid_fps(req.fps.value_or(5.0));
    const bool loop = req.loop.value_or(true);
    const StringName name = to_godot(animation);
    UndoAction action("Add SpriteFrames animation", undo_context(t));
    action->add_do_method(t.frames.ptr(), "add_animation", name);
    action->add_do_method(t.frames.ptr(), "set_animation_speed", name, fps);
    action->add_do_method(t.frames.ptr(), "set_animation_loop", name, loop);
    action->add_undo_method(t.frames.ptr(), "remove_animation", name);
    action.commit();
    mark_changed();
    return animation_entry(t, animation);
}

proto::SpriteFramesAnimationEntry animation_duplicate(const proto::SpriteFramesAnimationDuplicateRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string from = existing_animation(req.from_animation, t.frames);
    const std::string to = new_animation(req.to_animation, t.frames);
    UndoAction action("Duplicate SpriteFrames animation", undo_context(t));
    if (t.frames->has_method("duplicate_animation")) {
        action->add_do_method(t.frames.ptr(), "duplicate_animation", StringName(to_godot(from)), StringName(to_godot(to)));
    } else {
        // Godot 4.4 has no duplicate_animation: copy the animation step by step.
        AnimationSnapshot copy = animation_snapshot(t.frames, from);
        const StringName name = to_godot(to);
        action->add_do_method(t.frames.ptr(), "add_animation", name);
        action->add_do_method(t.frames.ptr(), "set_animation_speed", name, copy.fps);
        action->add_do_method(t.frames.ptr(), "set_animation_loop", name, copy.loop);
        for (const auto &f : copy.frames)
            action->add_do_method(t.frames.ptr(), "add_frame", name, f.texture, f.duration, f.index);
    }
    action->add_undo_method(t.frames.ptr(), "remove_animation", StringName(to_godot(to)));
    action.commit();
    mark_changed();
    return animation_entry(t, to);
}

proto::SpriteFramesAnimationEntry animation_rename(const proto::SpriteFramesAnimationRenameRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string old_name = existing_animation(req.animation, t.frames);
    const std::string new_name = new_animation(req.new_name, t.frames);
    const auto changes = reference_changes(t.frames, old_name, new_name, new_name);
    const StringName o = to_godot(old_name), n = to_godot(new_name);
    UndoAction action("Rename SpriteFrames animation", undo_context(t, changes));
    action->add_do_method(t.frames.ptr(), "rename_animation", o, n);
    add_reference_do(action, changes);
    action->add_undo_method(t.frames.ptr(), "rename_animation", n, o);
    add_reference_undo(action, changes);
    action.commit();
    mark_changed();
    return animation_entry(t, new_name);
}

proto::SpriteFramesMutationResult animation_remove(const proto::SpriteFramesAnimationNameRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const AnimationSnapshot snapshot = animation_snapshot(t.frames, animation);
    const auto changes = reference_changes(t.frames, animation, next_animation(t.frames, animation), "");
    UndoAction action("Remove SpriteFrames animation", undo_context(t, changes));
    action->add_do_method(t.frames.ptr(), "remove_animation", StringName(to_godot(animation)));
    add_reference_do(action, changes);
    // Restore the animation before the node values that name it.
    undo_restore_animation(action, t.frames, snapshot);
    add_reference_undo(action, changes);
    action.commit();
    mark_changed();
    return mutation_result(t, animation, 1);
}

proto::SpriteFramesMutationResult animation_clear(const proto::SpriteFramesAnimationNameRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const AnimationSnapshot snapshot = animation_snapshot(t.frames, animation);
    const StringName name = to_godot(animation);
    UndoAction action("Clear SpriteFrames animation", undo_context(t));
    action->add_do_method(t.frames.ptr(), "clear", name);
    for (const auto &f : snapshot.frames)
        action->add_undo_method(t.frames.ptr(), "add_frame", name, f.texture, f.duration, f.index);
    action.commit();
    mark_changed();
    return mutation_result(t, animation, static_cast<int64_t>(snapshot.frames.size()));
}

proto::SpriteFramesMutationResult animation_clear_all(const proto::SpriteFramesInfoRequest &req) {
    const Target t = resolve_target(req.target);
    std::vector<AnimationSnapshot> snapshots;
    for (const auto &name : animation_names(t.frames))
        snapshots.push_back(animation_snapshot(t.frames, name));
    const auto changes = clear_all_reference_changes(t.frames);
    UndoAction action("Clear all SpriteFrames animations", undo_context(t, changes));
    action->add_do_method(t.frames.ptr(), "clear_all");
    add_reference_do(action, changes);
    // clear_all leaves an empty "default" animation. Remove it, so that the
    // snapshots can add their animations again.
    action->add_undo_method(t.frames.ptr(), "clear_all");
    action->add_undo_method(t.frames.ptr(), "remove_animation", StringName("default"));
    for (const auto &s : snapshots)
        undo_restore_animation(action, t.frames, s);
    add_reference_undo(action, changes);
    action.commit();
    mark_changed();
    return mutation_result(t, std::nullopt, static_cast<int64_t>(snapshots.size()));
}

proto::SpriteFramesAnimationEntry animation_get(const proto::SpriteFramesAnimationNameRequest &req) {
    const Target t = resolve_target(req.target);
    return animation_entry(t, existing_animation(req.animation, t.frames));
}

proto::SpriteFramesAnimationEntry animation_set(const proto::SpriteFramesAnimationSetRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    if (!req.fps && !req.loop)
        fail("Provide --fps, --loop, or both");
    const std::optional<double> fps = req.fps ? std::optional<double>(valid_fps(*req.fps)) : std::nullopt;
    const StringName name = to_godot(animation);
    UndoAction action("Update SpriteFrames animation", undo_context(t));
    if (fps) {
        action->add_do_method(t.frames.ptr(), "set_animation_speed", name, *fps);
        action->add_undo_method(t.frames.ptr(), "set_animation_speed", name, t.frames->get_animation_speed(name));
    }
    if (req.loop) {
        action->add_do_method(t.frames.ptr(), "set_animation_loop", name, *req.loop);
        action->add_undo_method(t.frames.ptr(), "set_animation_loop", name, t.frames->get_animation_loop(name));
    }
    action.commit();
    mark_changed();
    return animation_entry(t, animation);
}

// ---------------------------------------------------------------------------
// Handlers: frames

proto::SpriteFramesFrameListResult frame_list(const proto::SpriteFramesAnimationNameRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    proto::SpriteFramesFrameListResult r;
    r.target = t.target;
    r.animation = animation;
    const int64_t count = frame_count(t.frames, animation);
    for (int64_t i = 0; i < count; ++i)
        r.frames.push_back(frame_entry(t, animation, i));
    return r;
}

proto::SpriteFramesFrameEntry frame_get(const proto::SpriteFramesFrameIndexRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    return frame_entry(t, animation, valid_index(req.index, animation, t.frames));
}

/// Inserts frames at `position` in one action (add, add-empty, add-sheet, copy).
void insert_frames(const Target &t, const std::string &action_name, const std::string &animation, int64_t position,
                   const std::vector<std::pair<Ref<Texture2D>, double>> &frames) {
    const StringName name = to_godot(animation);
    UndoAction action(action_name, undo_context(t));
    for (std::size_t i = 0; i < frames.size(); ++i) {
        action->add_do_method(t.frames.ptr(), "add_frame", name, frames[i].first, frames[i].second,
                              position + static_cast<int64_t>(i));
        action->add_undo_method(t.frames.ptr(), "remove_frame", name, position);
    }
    action.commit();
    mark_changed();
}

proto::SpriteFramesMutationResult frame_add(const proto::SpriteFramesFrameAddRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const double duration = valid_duration(req.duration);
    if (req.texture_paths.empty())
        fail("Provide at least one texture path");
    std::vector<std::pair<Ref<Texture2D>, double>> frames;
    for (const auto &path : req.texture_paths)
        frames.emplace_back(load_texture(path), duration);
    const int64_t position = valid_insert_index(req.at, animation, t.frames);
    insert_frames(t, "Add SpriteFrames frame", animation, position, frames);
    return mutation_result(t, animation, static_cast<int64_t>(frames.size()));
}

proto::SpriteFramesMutationResult frame_add_empty(const proto::SpriteFramesFrameAddEmptyRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const double duration = valid_duration(req.duration);
    const int64_t position = valid_insert_index(req.at, animation, t.frames);
    // The same placeholder as the Swift server: an empty Texture2D.
    Ref<Texture2D> texture;
    texture.instantiate();
    insert_frames(t, "Add empty SpriteFrames frame", animation, position, {{texture, duration}});
    return mutation_result(t, animation, 1);
}

proto::SpriteFramesMutationResult frame_add_sheet(const proto::SpriteFramesFrameAddSheetRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const double duration = valid_duration(req.duration);
    const int64_t position = valid_insert_index(req.at, animation, t.frames);
    const Ref<Texture2D> sheet = load_texture(req.texture_path);
    std::vector<std::pair<Ref<Texture2D>, double>> frames;
    for (const auto &r : sheet_regions(req, sheet)) {
        Ref<AtlasTexture> texture;
        texture.instantiate();
        texture->set_atlas(sheet);
        texture->set_region(Rect2(real_t(r.x), real_t(r.y), real_t(r.width), real_t(r.height)));
        frames.emplace_back(texture, duration);
    }
    insert_frames(t, "Add SpriteFrames from sheet", animation, position, frames);
    return mutation_result(t, animation, static_cast<int64_t>(frames.size()));
}

proto::SpriteFramesFrameEntry frame_set(const proto::SpriteFramesFrameSetRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const int64_t index = valid_index(req.index, animation, t.frames);
    if (!req.texture_path && !req.duration)
        fail("Provide --texture, --duration, or both");
    const StringName name = to_godot(animation);
    const Ref<Texture2D> old_texture = t.frames->get_frame_texture(name, static_cast<int32_t>(index));
    const double old_duration = t.frames->get_frame_duration(name, static_cast<int32_t>(index));
    const Ref<Texture2D> texture = req.texture_path ? load_texture(*req.texture_path) : old_texture;
    const double duration = req.duration ? valid_duration(*req.duration) : old_duration;
    UndoAction action("Set SpriteFrames frame", undo_context(t));
    action->add_do_method(t.frames.ptr(), "set_frame", name, index, texture, duration);
    action->add_undo_method(t.frames.ptr(), "set_frame", name, index, old_texture, old_duration);
    action.commit();
    mark_changed();
    return frame_entry(t, animation, index);
}

proto::SpriteFramesMutationResult frame_duration(const proto::SpriteFramesFrameDurationRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const double duration = valid_duration(req.duration);
    const auto indexes = valid_indexes(req.indexes, animation, t.frames);
    const StringName name = to_godot(animation);
    UndoAction action("Set SpriteFrames frame duration", undo_context(t));
    for (int64_t index : indexes) {
        const FrameSnapshot old = frame_snapshot(t.frames, animation, index);
        action->add_do_method(t.frames.ptr(), "set_frame", name, index, old.texture, duration);
        action->add_undo_method(t.frames.ptr(), "set_frame", name, index, old.texture, old.duration);
    }
    action.commit();
    mark_changed();
    return mutation_result(t, animation, static_cast<int64_t>(indexes.size()));
}

proto::SpriteFramesMutationResult frame_move(const proto::SpriteFramesFrameMoveRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const int64_t from = valid_index(req.from_index, animation, t.frames);
    const int64_t to = valid_insert_index(req.to_index, animation, t.frames);
    if (from == to)
        return mutation_result(t, animation, 0);
    const FrameSnapshot frame = frame_snapshot(t.frames, animation, from);
    // add_frame appends when the index is past the end, so the frame ends at
    // this index. The undo removes it there.
    const int64_t final_index = std::min(to, frame_count(t.frames, animation) - 1);
    const StringName name = to_godot(animation);
    UndoAction action("Move SpriteFrames frame", undo_context(t));
    action->add_do_method(t.frames.ptr(), "remove_frame", name, from);
    action->add_do_method(t.frames.ptr(), "add_frame", name, frame.texture, frame.duration, to);
    action->add_undo_method(t.frames.ptr(), "remove_frame", name, final_index);
    action->add_undo_method(t.frames.ptr(), "add_frame", name, frame.texture, frame.duration, from);
    action.commit();
    mark_changed();
    return mutation_result(t, animation, 1);
}

proto::SpriteFramesMutationResult frame_remove(const proto::SpriteFramesFrameIndexesRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string animation = existing_animation(req.animation, t.frames);
    const auto indexes = valid_indexes(req.indexes, animation, t.frames);
    std::vector<FrameSnapshot> snapshots;
    for (int64_t index : indexes)
        snapshots.push_back(frame_snapshot(t.frames, animation, index));
    const StringName name = to_godot(animation);
    UndoAction action("Remove SpriteFrames frame", undo_context(t));
    for (auto it = indexes.rbegin(); it != indexes.rend(); ++it)
        action->add_do_method(t.frames.ptr(), "remove_frame", name, *it);
    for (const auto &s : snapshots)
        action->add_undo_method(t.frames.ptr(), "add_frame", name, s.texture, s.duration, s.index);
    action.commit();
    mark_changed();
    return mutation_result(t, animation, static_cast<int64_t>(indexes.size()));
}

proto::SpriteFramesMutationResult frame_copy(const proto::SpriteFramesFrameCopyRequest &req) {
    const Target t = resolve_target(req.target);
    const std::string from = existing_animation(req.from_animation, t.frames);
    const std::string to = existing_animation(req.to_animation, t.frames);
    const auto indexes = valid_indexes(req.indexes, from, t.frames);
    const int64_t position = valid_insert_index(req.at, to, t.frames);
    std::vector<std::pair<Ref<Texture2D>, double>> frames;
    for (int64_t index : indexes) {
        const FrameSnapshot s = frame_snapshot(t.frames, from, index);
        frames.emplace_back(s.texture, s.duration);
    }
    insert_frames(t, "Copy SpriteFrames frame", to, position, frames);
    return mutation_result(t, to, static_cast<int64_t>(frames.size()));
}

// ---------------------------------------------------------------------------
// Handlers: AnimatedSprite nodes

proto::AnimatedSpriteStateResult assign_frames(const proto::AnimatedSpriteAssignFramesRequest &req) {
    auto [path, node] = resolve_sprite(req.node_path);
    const int provided = int(req.resource_path.has_value()) + int(req.new_) + int(req.clear);
    if (provided != 1)
        fail("Provide exactly one of --resource PATH, --new, or --clear");
    if (req.save_as && !req.new_)
        fail("--save-as can only be used with --new");
    Ref<SpriteFrames> frames;
    std::optional<std::string> written;
    if (req.new_) {
        frames.instantiate();
        if (req.save_as) {
            const std::string trimmed = trim(*req.save_as);
            if (trimmed.empty())
                fail("Path may not be empty");
            const std::string save_path = res_path(trimmed);
            ensure_inside_project(save_path);
            const Error rc =
                ResourceSaver::get_singleton()->save(frames, to_godot(save_path), ResourceSaver::FLAG_CHANGE_PATH);
            if (rc != OK)
                fail("Could not save SpriteFrames resource " + save_path + ": error " + std::to_string(int(rc)));
            frames->take_over_path(to_godot(save_path));
            written = save_path;
        }
    } else if (req.resource_path) {
        const std::string trimmed = trim(*req.resource_path);
        if (trimmed.empty())
            fail("Path may not be empty");
        const std::string resource = res_path(trimmed);
        frames = load_resource(resource, "SpriteFrames");
        if (frames.is_null())
            fail("Could not load SpriteFrames resource: " + resource);
    }
    Node *root = edited_scene_root();
    ensure_instance_edit_will_save(node, root);
    UndoAction action("Assign SpriteFrames resource", node);
    action->add_do_property(node, "sprite_frames", frames);
    action->add_undo_property(node, "sprite_frames", node->get("sprite_frames"));
    action.commit();
    mark_changed();
    if (written)
        update_file(*written);
    return sprite_state(path, node);
}

proto::AnimatedSpriteStateResult sprite_set(const proto::AnimatedSpriteSetRequest &req) {
    auto [path, node] = resolve_sprite(req.node_path);
    if (!req.animation && !req.autoplay && !req.clear_autoplay && !req.frame && !req.frame_progress &&
        !req.speed_scale)
        fail("Provide at least one sprite property to set");
    if (req.autoplay && req.clear_autoplay)
        fail("Use either --autoplay NAME or --clear-autoplay");
    if (req.animation)
        existing_animation(*req.animation, require_sprite_frames(node));
    if (req.autoplay)
        existing_animation(*req.autoplay, require_sprite_frames(node));
    if (req.frame && *req.frame < 0)
        fail("Frame index must be 0 or greater");
    if (req.frame_progress && (*req.frame_progress < 0 || *req.frame_progress > 1))
        fail("Frame progress must be between 0 and 1");

    std::vector<std::pair<StringName, Variant>> changes;
    if (req.animation)
        changes.emplace_back("animation", StringName(to_godot(trim(*req.animation))));
    if (req.clear_autoplay)
        changes.emplace_back("autoplay", String());
    else if (req.autoplay)
        changes.emplace_back("autoplay", to_godot(trim(*req.autoplay)));
    if (req.frame)
        changes.emplace_back("frame", *req.frame);
    if (req.frame_progress)
        changes.emplace_back("frame_progress", *req.frame_progress);
    if (req.speed_scale)
        changes.emplace_back("speed_scale", *req.speed_scale);

    Node *root = edited_scene_root();
    ensure_instance_edit_will_save(node, root);
    UndoAction action("Set AnimatedSprite state", node);
    for (const auto &c : changes)
        action->add_do_property(node, c.first, c.second);
    for (const auto &c : changes)
        action->add_undo_property(node, c.first, node->get(c.first));
    action.commit();
    mark_changed();
    return sprite_state(path, node);
}

} // namespace

void register_spriteframes_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::spriteFramesInfo>(info);
    d.on<proto::method::spriteFramesAnimationList>(animation_list);
    d.on<proto::method::spriteFramesAnimationCreate>(animation_create);
    d.on<proto::method::spriteFramesAnimationDuplicate>(animation_duplicate);
    d.on<proto::method::spriteFramesAnimationRemove>(animation_remove);
    d.on<proto::method::spriteFramesAnimationRename>(animation_rename);
    d.on<proto::method::spriteFramesAnimationClear>(animation_clear);
    d.on<proto::method::spriteFramesAnimationClearAll>(animation_clear_all);
    d.on<proto::method::spriteFramesAnimationGet>(animation_get);
    d.on<proto::method::spriteFramesAnimationSet>(animation_set);
    d.on<proto::method::spriteFramesFrameList>(frame_list);
    d.on<proto::method::spriteFramesFrameGet>(frame_get);
    d.on<proto::method::spriteFramesFrameAdd>(frame_add);
    d.on<proto::method::spriteFramesFrameAddEmpty>(frame_add_empty);
    d.on<proto::method::spriteFramesFrameAddSheet>(frame_add_sheet);
    d.on<proto::method::spriteFramesFrameSet>(frame_set);
    d.on<proto::method::spriteFramesFrameDuration>(frame_duration);
    d.on<proto::method::spriteFramesFrameMove>(frame_move);
    d.on<proto::method::spriteFramesFrameRemove>(frame_remove);
    d.on<proto::method::spriteFramesFrameCopy>(frame_copy);
    d.on<proto::method::animatedSpriteAssignFrames>(assign_frames);
    d.on<proto::method::animatedSpriteSet>(sprite_set);
    d.on<proto::method::animatedSpriteGet>(
        [](const proto::AnimatedSpriteNodeRequest &req) {
            auto [path, node] = resolve_sprite(req.node_path);
            return sprite_state(path, node);
        });
    d.on<proto::method::animatedSpritePlay>([](const proto::AnimatedSpritePlayRequest &req) {
        auto [path, node] = resolve_sprite(req.node_path);
        if (req.animation)
            existing_animation(*req.animation, require_sprite_frames(node));
        const StringName animation = req.animation ? StringName(to_godot(trim(*req.animation))) : StringName();
        node->call("play", animation, req.custom_speed, req.from_end);
        return sprite_state(path, node);
    });
    d.on<proto::method::animatedSpritePlayBackwards>([](const proto::AnimatedSpriteNodeRequest &req) {
        auto [path, node] = resolve_sprite(req.node_path);
        node->call("play_backwards", StringName());
        return sprite_state(path, node);
    });
    d.on<proto::method::animatedSpritePause>([](const proto::AnimatedSpriteNodeRequest &req) {
        auto [path, node] = resolve_sprite(req.node_path);
        node->call("pause");
        return sprite_state(path, node);
    });
    d.on<proto::method::animatedSpriteStop>([](const proto::AnimatedSpriteNodeRequest &req) {
        auto [path, node] = resolve_sprite(req.node_path);
        node->call("stop");
        return sprite_state(path, node);
    });
}

} // namespace xo
