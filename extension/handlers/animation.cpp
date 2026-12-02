// animation requests (port of createAnimationPlayer, createAnimation,
// addAnimationTrack, addAnimationKey and the animation* functions in
// Xogot/Mac/XogotRemoteControl.swift).
//
// Each change to the scene is one undoable editor action, so a batch can
// roll it back. The Swift server attaches the player with the Xogot helper
// EditorXogot.stdAttachNewNode; here EditorUndoRedoManager does the same.
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include <godot_cpp/classes/animation.hpp>
#include <godot_cpp/classes/animation_library.hpp>
#include <godot_cpp/classes/animation_player.hpp>
#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "../editor_util.hpp"
#include "../resource_util.hpp"
#include "../xo_editor_plugin.hpp"
#include "handlers.hpp"

using namespace godot;

namespace xo {

namespace {

void mark_unsaved() { EditorInterface::get_singleton()->mark_scene_as_unsaved(); }

/// validatedAnimationName. A '/' is allowed: an animation in a named library
/// is "library/name".
std::string animation_name(const std::string &raw, const std::string &field) {
    for (char c : std::string(",:["))
        if (raw.find(c) != std::string::npos)
            fail(field + " may not contain '" + std::string(1, c) + "'");
    const std::string t = trim(raw);
    if (t.empty())
        fail(field + " may not be empty");
    return t;
}

struct Player {
    Node *root;
    AnimationPlayer *player;
    std::string path() const { return editor_path(root, player); }
};

Player resolve_player(const std::string &raw) {
    Node *root = edited_scene_root();
    const std::string path = trim(raw);
    Node *node = resolve_node(path, root);
    if (node == nullptr)
        fail("Could not resolve AnimationPlayer path: " + path);
    auto *player = Object::cast_to<AnimationPlayer>(node);
    if (player == nullptr)
        fail("Node at '" + path + "' is not an AnimationPlayer");
    return {root, player};
}

struct NamedAnimation {
    Player player;
    std::string name;
    Ref<Animation> animation;
};

NamedAnimation resolve_animation(const std::string &player_path, const std::string &raw_name) {
    Player p = resolve_player(player_path);
    const std::string name = animation_name(raw_name, "animation");
    const StringName sname = to_godot(name);
    Ref<Animation> animation = p.player->has_animation(sname) ? p.player->get_animation(sname) : Ref<Animation>();
    if (animation.is_null())
        fail("Animation '" + name + "' does not exist");
    return {p, name, animation};
}

// ---------------------------------------------------------------------------
// Names of the enums

std::optional<Animation::LoopMode> loop_mode(const std::optional<std::string> &raw) {
    const std::string t = to_std(to_godot(trim(raw.value_or(""))).to_lower());
    if (t.empty())
        return std::nullopt;
    if (t == "none" || t == "off")
        return Animation::LOOP_NONE;
    if (t == "linear" || t == "loop")
        return Animation::LOOP_LINEAR;
    if (t == "pingpong" || t == "ping-pong" || t == "ping_pong")
        return Animation::LOOP_PINGPONG;
    fail("Unsupported loop mode '" + t + "'; use none, linear, or pingpong");
}

std::string loop_mode_name(Animation::LoopMode mode) {
    switch (mode) {
    case Animation::LOOP_LINEAR:
        return "linear";
    case Animation::LOOP_PINGPONG:
        return "pingpong";
    default:
        return "none";
    }
}

std::optional<Animation::InterpolationType> interpolation(const std::optional<std::string> &raw) {
    const std::string t = to_std(to_godot(trim(raw.value_or(""))).to_lower());
    if (t.empty())
        return std::nullopt;
    if (t == "nearest" || t == "step")
        return Animation::INTERPOLATION_NEAREST;
    if (t == "linear")
        return Animation::INTERPOLATION_LINEAR;
    if (t == "cubic" || t == "ease" || t == "smooth")
        return Animation::INTERPOLATION_CUBIC;
    fail("Unsupported interpolation '" + t + "'; use nearest, linear, or cubic");
}

std::string interpolation_name(Animation::InterpolationType type) {
    switch (type) {
    case Animation::INTERPOLATION_NEAREST:
        return "nearest";
    case Animation::INTERPOLATION_CUBIC:
        return "cubic";
    default:
        return "linear";
    }
}

std::optional<Animation::UpdateMode> update_mode(const std::optional<std::string> &raw) {
    const std::string t = to_std(to_godot(trim(raw.value_or(""))).to_lower());
    if (t.empty())
        return std::nullopt;
    if (t == "continuous")
        return Animation::UPDATE_CONTINUOUS;
    if (t == "discrete")
        return Animation::UPDATE_DISCRETE;
    if (t == "capture")
        return Animation::UPDATE_CAPTURE;
    fail("Unsupported update mode '" + t + "'; use continuous, discrete, or capture");
}

std::string update_mode_name(Animation::UpdateMode mode) {
    switch (mode) {
    case Animation::UPDATE_DISCRETE:
        return "discrete";
    case Animation::UPDATE_CAPTURE:
        return "capture";
    default:
        return "continuous";
    }
}

std::string track_type_name(Animation::TrackType type) {
    switch (type) {
    case Animation::TYPE_VALUE:
        return "value";
    case Animation::TYPE_POSITION_3D:
        return "position_3d";
    case Animation::TYPE_ROTATION_3D:
        return "rotation_3d";
    case Animation::TYPE_SCALE_3D:
        return "scale_3d";
    case Animation::TYPE_METHOD:
        return "method";
    case Animation::TYPE_BLEND_SHAPE:
        return "blendShape";
    case Animation::TYPE_BEZIER:
        return "bezier";
    case Animation::TYPE_AUDIO:
        return "audio";
    case Animation::TYPE_ANIMATION:
        return "animation";
    default:
        return "unknown";
    }
}

std::pair<Animation::TrackType, std::string> parse_track_type(const std::string &raw) {
    const std::string t = to_std(to_godot(trim(raw)).to_lower().replace("-", "_"));
    if (t == "value")
        return {Animation::TYPE_VALUE, "value"};
    if (t == "position_3d" || t == "position3d")
        return {Animation::TYPE_POSITION_3D, "position_3d"};
    if (t == "rotation_3d" || t == "rotation3d")
        return {Animation::TYPE_ROTATION_3D, "rotation_3d"};
    if (t == "scale_3d" || t == "scale3d")
        return {Animation::TYPE_SCALE_3D, "scale_3d"};
    if (t == "method")
        return {Animation::TYPE_METHOD, "method"};
    fail("Unsupported track type '" + raw + "'");
}

// ---------------------------------------------------------------------------
// Tracks and results

Node *player_root(AnimationPlayer *player) {
    Node *root = player->get_node_or_null(player->get_root_node());
    if (root == nullptr)
        fail("The AnimationPlayer's root node (" + to_std(String(player->get_root_node())) + ") does not resolve");
    return root;
}

/// animationTrackPath: xo takes absolute scene paths (or paths relative to
/// the root node of the player); a track stores a path relative to that root.
std::pair<std::string, Node *> track_path(const Player &p, const std::string &raw, const std::string &property) {
    Node *root = player_root(p.player);
    const std::string t = trim(raw);
    if (t.empty())
        fail("nodePath may not be empty");
    Node *node = t[0] == '/' ? resolve_node(t, p.root) : root->get_node_or_null(NodePath(to_godot(t)));
    if (node == nullptr)
        fail("Could not resolve animated node: " + t);
    std::string path = to_std(String(root->get_path_to(node)));
    const std::string prop = trim(property);
    if (!prop.empty())
        path += ":" + prop;
    return {path, node};
}

proto::AnimationEntry entry_of(const Player &p, const std::string &name, const Ref<Animation> &animation) {
    proto::AnimationEntry e;
    e.player_path = p.path();
    e.animation = name;
    e.length = animation->get_length();
    e.loop = animation->get_loop_mode() != Animation::LOOP_NONE;
    e.track_count = animation->get_track_count();
    e.loop_mode = loop_mode_name(animation->get_loop_mode());
    return e;
}

std::vector<proto::AnimationTrackEntry> track_entries(const Ref<Animation> &animation, bool include_keys) {
    std::vector<proto::AnimationTrackEntry> tracks;
    for (int32_t i = 0; i < animation->get_track_count(); ++i) {
        const Animation::TrackType type = animation->track_get_type(i);
        proto::AnimationTrackEntry t;
        t.index = i;
        t.type = track_type_name(type);
        t.path = to_std(String(animation->track_get_path(i)));
        t.enabled = animation->track_is_enabled(i);
        t.interpolation = interpolation_name(animation->track_get_interpolation_type(i));
        if (type == Animation::TYPE_VALUE)
            t.update_mode = update_mode_name(animation->value_track_get_update_mode(i));
        t.key_count = animation->track_get_key_count(i);
        if (include_keys) {
            for (int32_t k = 0; k < t.key_count; ++k)
                t.keys.push_back({k, animation->track_get_key_time(i, k),
                                  res::value_literal(animation->track_get_key_value(i, k)),
                                  animation->track_get_key_transition(i, k)});
        }
        tracks.push_back(std::move(t));
    }
    return tracks;
}

proto::AnimationDetailResult detail_of(const Player &p, const std::string &name, const Ref<Animation> &animation,
                                       bool include_keys) {
    proto::AnimationDetailResult r;
    r.entry = entry_of(p, name, animation);
    r.step = animation->get_step();
    r.autoplay = to_std(p.player->get_autoplay()) == name;
    r.tracks = track_entries(animation, include_keys);
    return r;
}

/// Animation.tracksAreValid (Xogot/Extensions/Animation-Extension.swift):
/// rotation keys must be normalized quaternions, and Transform3D keys must
/// have a usable basis. Returns an empty string when the tracks are valid.
std::string tracks_problem(const Ref<Animation> &animation) {
    auto quaternion_problem = [&](int32_t track, int32_t key) -> std::string {
        const Variant v = animation->track_get_key_value(track, key);
        if (v.get_type() != Variant::QUATERNION)
            return "Rotation Track3D was expecting a Quaternion at track=" + std::to_string(track) +
                   " key=" + std::to_string(key);
        if (!Quaternion(v).is_normalized())
            return "Quaternion at track=" + std::to_string(track) + " key=" + std::to_string(key) +
                   " contains a non-normalized quaternion";
        return "";
    };
    for (int32_t track = 0; track < animation->get_track_count(); ++track) {
        const int32_t count = animation->track_get_key_count(track);
        switch (animation->track_get_type(track)) {
        case Animation::TYPE_ROTATION_3D:
            for (int32_t key = 0; key < count; ++key)
                if (auto problem = quaternion_problem(track, key); !problem.empty())
                    return problem;
            break;
        case Animation::TYPE_VALUE: {
            if (count <= 0)
                break;
            const Variant::Type first = animation->track_get_key_value(track, 0).get_type();
            if (first == Variant::QUATERNION) {
                for (int32_t key = 0; key < count; ++key)
                    if (auto problem = quaternion_problem(track, key); !problem.empty())
                        return problem;
            } else if (first == Variant::TRANSFORM3D) {
                for (int32_t key = 0; key < count; ++key) {
                    const Variant v = animation->track_get_key_value(track, key);
                    if (v.get_type() != Variant::TRANSFORM3D)
                        return "Transform3D track " + std::to_string(track) +
                               " did not contain a Transform3D element";
                    if (!Transform3D(v).basis.orthonormalized().is_rotation())
                        return "Transform3D track in animation track " + std::to_string(track) +
                               " contains corrupted basis (some axes are too close other axis or scaled by zero) "
                               "Transform3D key.";
                }
            }
            break;
        }
        default:
            break;
        }
    }
    return "";
}

/// animationStore: adds `animation` under `name` in the default library, or
/// replaces the old one with `overwrite`, as one undo action. A default
/// library that does not exist yet is added in the same action.
void store_animation(const Player &p, const std::string &name, const Ref<Animation> &animation, bool overwrite,
                     const std::string &action_name) {
    if (name.find('/') != std::string::npos)
        fail("New animations go into the default library; the name may not contain '/'");
    AnimationPlayer *player = p.player;
    const StringName sname = to_godot(name);
    Ref<AnimationLibrary> library;
    bool created_library = false;
    if (player->has_animation_library(StringName())) {
        library = player->get_animation_library(StringName());
        if (library.is_null())
            fail("Could not access default animation library");
    } else {
        library.instantiate();
        created_library = true;
    }
    Ref<Animation> existing = player->has_animation(sname) ? player->get_animation(sname) : Ref<Animation>();
    if (existing.is_valid() && !overwrite)
        fail("Animation '" + name + "' already exists; pass --overwrite to replace it");

    UndoAction action(action_name, p.root);
    if (created_library) {
        // The first step: add_animation below needs this library.
        action->add_do_method(player, "add_animation_library", StringName(), library);
        action->add_do_reference(library.ptr());
    }
    if (existing.is_valid()) {
        action->add_do_method(library.ptr(), "remove_animation", sname);
        action->add_undo_reference(existing.ptr());
    }
    action->add_do_method(library.ptr(), "add_animation", sname, animation);
    action->add_do_reference(animation.ptr());
    action->add_undo_method(library.ptr(), "remove_animation", sname);
    if (existing.is_valid())
        action->add_undo_method(library.ptr(), "add_animation", sname, existing);
    if (created_library)
        action->add_undo_method(player, "remove_animation_library", StringName());
    action.commit();
    if (!player->has_animation(sname))
        fail("AnimationLibrary rejected the animation name '" + name + "'");
    mark_unsaved();
}

// ---------------------------------------------------------------------------
// Handlers

proto::AnimationPlayerResult create_player(const proto::AnimationPlayerCreateRequest &req) {
    Node *root = edited_scene_root();
    std::string parent_path = trim(req.parent_path);
    if (parent_path.empty())
        parent_path = "/";
    const std::string name = animation_name(req.player_name, "playerName");
    if (name.find('/') != std::string::npos)
        fail("playerName may not contain '/'");
    Node *parent = resolve_node(parent_path, root);
    if (parent == nullptr)
        fail("Could not resolve parent node path: " + parent_path);
    ensure_instance_edit_will_save(parent, root);
    if (parent->get_node_or_null(NodePath(to_godot(name))) != nullptr)
        fail("Parent already has a child named '" + name + "'");

    AnimationPlayer *player = memnew(AnimationPlayer);
    player->set_name(to_godot(name));
    UndoAction action("Create Node", root);
    action->add_do_method(parent, "add_child", player, true);
    action->add_do_method(player, "set_owner", root);
    action->add_do_reference(player);
    action->add_undo_method(parent, "remove_child", player);
    action.commit();
    mark_unsaved();
    return {editor_path(root, player), to_std(String(player->get_name()))};
}

proto::AnimationEntry create_animation(const proto::AnimationCreateRequest &req) {
    const Player p = resolve_player(req.player_path);
    const std::string name = animation_name(req.animation, "animation");
    if (req.length < 0)
        fail("length must be greater than or equal to 0");
    Ref<Animation> animation;
    animation.instantiate();
    animation->set_length(req.length);
    animation->set_loop_mode(loop_mode(req.loop_mode).value_or(req.loop ? Animation::LOOP_LINEAR : Animation::LOOP_NONE));
    store_animation(p, name, animation, req.overwrite.value_or(false), "Add Animation");
    return entry_of(p, name, animation);
}

proto::AnimationTrackResult add_track(const proto::AnimationTrackAddRequest &req) {
    const NamedAnimation a = resolve_animation(req.player_path, req.animation);
    const auto [type, type_name] = parse_track_type(req.track_type);
    const std::string property = trim(req.property.value_or(""));
    if (type == Animation::TYPE_VALUE) {
        if (property.empty())
            fail("property is required for value tracks");
    } else if (!property.empty()) {
        fail("property is only supported for value tracks");
    }
    const std::string path = track_path(a.player, req.node_path, property).first;
    const int32_t index = a.animation->get_track_count();
    UndoAction action("Add Track", a.player.root);
    action->add_do_method(a.animation.ptr(), "add_track", int64_t(type), -1);
    action->add_do_method(a.animation.ptr(), "track_set_path", index, NodePath(to_godot(path)));
    action->add_undo_method(a.animation.ptr(), "remove_track", index);
    action.commit();
    mark_unsaved();
    return {a.player.path(), a.name, index, type_name, path};
}

/// Resolves the target node and property of a value track path ("Node:prop").
bool resolve_value_target(AnimationPlayer *player, const std::string &path, Node *&out_node, std::string &out_prop) {
    const auto colon = path.find(':');
    if (colon == std::string::npos)
        return false;
    Node *root = player_root(player);
    if (root == nullptr)
        return false;
    out_node = root->get_node_or_null(NodePath(to_godot(path.substr(0, colon))));
    if (out_node == nullptr)
        return false;
    out_prop = path.substr(colon + 1);
    return !out_prop.empty();
}

/// Coerces an int key value to float when the animated property has type FLOAT.
Variant coerce_key_value(AnimationPlayer *player, const std::string &path, const Variant &value,
                         std::vector<std::string> &conversions) {
    if (value.get_type() != Variant::INT)
        return value;
    Node *node = nullptr;
    std::string prop;
    if (!resolve_value_target(player, path, node, prop))
        return value;
    const Variant current = node->get_indexed(NodePath(to_godot(prop)));
    bool wants_float = current.get_type() == Variant::FLOAT;
    if (!wants_float && prop.find(':') == std::string::npos) {
        const Dictionary info = res::find_property(node, prop);
        wants_float = !info.is_empty() && int64_t(info.get("type", 0)) == Variant::FLOAT;
    }
    if (!wants_float)
        return value;
    const double f = static_cast<double>(static_cast<std::int64_t>(value));
    conversions.push_back(std::to_string(static_cast<std::int64_t>(value)) + " -> float");
    return Variant(f);
}

/// Records the target property's current value in the RESET animation when RESET
/// does not already track `path`, as one part of `action`.
void record_reset_track(UndoAction &action, const Player &p, const std::string &anim_name, const std::string &path,
                        std::vector<std::string> &reset_tracks) {
    if (anim_name == "RESET" || (anim_name.size() >= 6 && anim_name.compare(anim_name.size() - 6, 6, "/RESET") == 0))
        return;
    Node *node = nullptr;
    std::string prop;
    if (!resolve_value_target(p.player, path, node, prop))
        return;
    const Variant current = node->get_indexed(NodePath(to_godot(prop)));
    if (current.get_type() == Variant::NIL)
        return;

    const StringName reset_name("RESET");
    Ref<AnimationLibrary> library;
    bool created_library = false;
    if (p.player->has_animation_library(StringName())) {
        library = p.player->get_animation_library(StringName());
    } else {
        library.instantiate();
        created_library = true;
    }
    if (library.is_null())
        return;

    Ref<Animation> reset_anim =
        library->has_animation(reset_name) ? library->get_animation(reset_name) : Ref<Animation>();
    bool created_reset = false;
    if (reset_anim.is_null()) {
        reset_anim.instantiate();
        reset_anim->set_length(0.001);
        created_reset = true;
    } else if (reset_anim->find_track(NodePath(to_godot(path)), Animation::TYPE_VALUE) >= 0) {
        return;
    }

    const int32_t track_index = reset_anim->get_track_count();
    if (created_library) {
        action->add_do_method(p.player, "add_animation_library", StringName(), library);
        action->add_do_reference(library.ptr());
    }
    if (created_reset) {
        action->add_do_method(library.ptr(), "add_animation", reset_name, reset_anim);
        action->add_do_reference(reset_anim.ptr());
    }
    action->add_do_method(reset_anim.ptr(), "add_track", int64_t(Animation::TYPE_VALUE), -1);
    action->add_do_method(reset_anim.ptr(), "track_set_path", track_index, NodePath(to_godot(path)));
    action->add_do_method(reset_anim.ptr(), "track_insert_key", track_index, 0.0, current, 1.0);
    action->add_undo_method(reset_anim.ptr(), "remove_track", track_index);
    if (created_reset)
        action->add_undo_method(library.ptr(), "remove_animation", reset_name);
    if (created_library)
        action->add_undo_method(p.player, "remove_animation_library", StringName());
    reset_tracks.push_back(path);
}

proto::AnimationKeyResult add_key(const proto::AnimationKeyAddRequest &req) {
    const NamedAnimation a = resolve_animation(req.player_path, req.animation);
    Animation *animation = a.animation.ptr();
    if (req.track_index < 0 || req.track_index >= animation->get_track_count())
        fail("trackIndex is out of range");
    if (req.time < 0)
        fail("time must be greater than or equal to 0");
    const int32_t track = static_cast<int32_t>(req.track_index);
    const std::string tpath = to_std(String(animation->track_get_path(track)));
    std::vector<std::string> conversions;
    Variant value = parse_variant(req.value, "value");
    if (animation->track_get_type(track) == Animation::TYPE_VALUE)
        value = coerce_key_value(a.player.player, tpath, value, conversions);
    // track_insert_key replaces a key at the same time, so undo must put the
    // old key back; removing the key alone would delete a key that was there.
    const int32_t replaced = animation->track_find_key(track, req.time, Animation::FIND_MODE_EXACT);
    const Variant replaced_value = replaced >= 0 ? animation->track_get_key_value(track, replaced) : Variant();
    const double replaced_transition = replaced >= 0 ? animation->track_get_key_transition(track, replaced) : 1.0;
    const int32_t key = animation->track_insert_key(track, req.time, value, static_cast<float>(req.transition));
    if (key < 0)
        fail("The key value does not fit this track type");
    // Put the old key back so the UndoAction executes everything cleanly in one step.
    if (replaced >= 0)
        animation->track_insert_key(track, req.time, replaced_value, static_cast<float>(replaced_transition));
    else
        animation->track_remove_key_at_time(track, req.time);

    std::vector<std::string> reset_tracks;
    UndoAction action("Add Animation Key", a.player.root);
    action->add_do_method(animation, "track_insert_key", track, req.time, value, req.transition);
    if (replaced >= 0)
        action->add_undo_method(animation, "track_insert_key", track, req.time, replaced_value, replaced_transition);
    else
        action->add_undo_method(animation, "track_remove_key_at_time", track, req.time);
    if (req.reset.value_or(true) && animation->track_get_type(track) == Animation::TYPE_VALUE)
        record_reset_track(action, a.player, a.name, tpath, reset_tracks);
    action.commit();
    mark_unsaved();
    proto::AnimationKeyResult res;
    res.player_path = a.player.path();
    res.animation = a.name;
    res.track_index = track;
    res.key_index = key;
    res.time = req.time;
    if (!conversions.empty())
        res.conversions = std::move(conversions);
    if (!reset_tracks.empty())
        res.reset_tracks = std::move(reset_tracks);
    return res;
}

proto::AnimationListResult list_animations(const proto::AnimationListRequest &req) {
    const Player p = resolve_player(req.player_path);
    proto::AnimationListResult r;
    r.player_path = p.path();
    const PackedStringArray names = p.player->get_animation_list();
    for (int64_t i = 0; i < names.size(); ++i) {
        Ref<Animation> animation = p.player->get_animation(names[i]);
        if (animation.is_valid())
            r.animations.push_back(entry_of(p, to_std(names[i]), animation));
    }
    const std::string autoplay = to_std(p.player->get_autoplay());
    if (!autoplay.empty())
        r.autoplay = autoplay;
    return r;
}

proto::AnimationDetailResult get_animation(const proto::AnimationGetRequest &req) {
    const NamedAnimation a = resolve_animation(req.player_path, req.animation);
    return detail_of(a.player, a.name, a.animation, req.include_keys);
}

proto::AnimationDeleteResult delete_animation(const proto::AnimationNameRequest &req) {
    const Player p = resolve_player(req.player_path);
    const std::string name = animation_name(req.animation, "animation");
    const StringName sname = to_godot(name);
    Ref<Animation> animation = p.player->has_animation(sname) ? p.player->get_animation(sname) : Ref<Animation>();
    if (animation.is_null())
        return {p.path(), name, false};
    // The player name is "library/animation", or "animation" in the default
    // library. find_animation_library is not used: it gives the first library
    // with this Animation, which is wrong when two libraries share it.
    const size_t slash = name.find('/');
    const std::string prefix = slash == std::string::npos ? std::string() : name.substr(0, slash);
    const std::string local = slash == std::string::npos ? name : name.substr(slash + 1);
    Ref<AnimationLibrary> library = p.player->has_animation_library(to_godot(prefix))
                                        ? p.player->get_animation_library(to_godot(prefix))
                                        : Ref<AnimationLibrary>();
    if (library.is_null() || !library->has_animation(to_godot(local)) ||
        library->get_animation(to_godot(local)) != animation)
        fail("Could not find the library holding '" + name + "'");
    UndoAction action("Remove Animation", p.root);
    action->add_do_method(library.ptr(), "remove_animation", StringName(to_godot(local)));
    action->add_undo_method(library.ptr(), "add_animation", StringName(to_godot(local)), animation);
    action->add_undo_reference(animation.ptr());
    action.commit();
    mark_unsaved();
    return {p.path(), name, true};
}

proto::AnimationValidateResult validate_animations(const proto::AnimationValidateRequest &req) {
    const Player p = resolve_player(req.player_path);
    Node *root = player_root(p.player);
    std::vector<std::string> names;
    const std::string requested = trim(req.animation.value_or(""));
    if (!requested.empty()) {
        names.push_back(animation_name(requested, "animation"));
    } else {
        const PackedStringArray list = p.player->get_animation_list();
        for (int64_t i = 0; i < list.size(); ++i)
            names.push_back(to_std(list[i]));
    }
    proto::AnimationValidateResult r;
    r.player_path = p.path();
    r.checked_animations = static_cast<std::int64_t>(names.size());
    for (const auto &name : names) {
        const StringName sname = to_godot(name);
        Ref<Animation> animation = p.player->has_animation(sname) ? p.player->get_animation(sname) : Ref<Animation>();
        if (animation.is_null()) {
            r.issues.push_back({name, -1, "", "animation not found"});
            continue;
        }
        if (const std::string problem = tracks_problem(animation); !problem.empty())
            r.issues.push_back({name, -1, "", problem});
        for (int32_t i = 0; i < animation->get_track_count(); ++i) {
            const std::string full = to_std(String(animation->track_get_path(i)));
            const auto colon = full.find(':');
            const std::string node_part = full.substr(0, colon);
            Node *node = root->get_node_or_null(NodePath(to_godot(node_part)));
            if (node == nullptr) {
                r.issues.push_back({name, i, full,
                                    "node '" + node_part + "' does not resolve from " + to_std(String(root->get_name()))});
                continue;
            }
            if (animation->track_get_type(i) == Animation::TYPE_VALUE && colon != std::string::npos) {
                std::string property = full.substr(colon + 1);
                property = property.substr(0, property.find(':'));
                if (res::find_property(node, property).is_empty())
                    r.issues.push_back(
                        {name, i, full, to_std(node->get_class()) + " has no property '" + property + "'"});
            }
        }
    }
    return r;
}

proto::AnimationTrackResult add_property_track(const proto::AnimationPropertyTrackRequest &req) {
    const NamedAnimation a = resolve_animation(req.player_path, req.animation);
    const std::string property = trim(req.property);
    if (property.empty())
        fail("property may not be empty");
    if (req.keys.empty())
        fail("Provide at least one key");
    const std::string path = track_path(a.player, req.node_path, property).first;
    const auto interp = interpolation(req.interpolation);
    const auto update = update_mode(req.update_mode);
    std::vector<std::string> conversions;
    std::vector<std::tuple<double, Variant, double>> keys;
    for (const auto &spec : req.keys) {
        if (spec.time < 0)
            fail("Key times must be >= 0");
        Variant val = coerce_key_value(a.player.player, path, parse_variant(spec.value, "value"), conversions);
        keys.emplace_back(spec.time, std::move(val), spec.transition);
    }
    Animation *animation = a.animation.ptr();
    const int32_t index = animation->get_track_count();
    std::vector<std::string> reset_tracks;
    UndoAction action("Add Property Track", a.player.root);
    action->add_do_method(animation, "add_track", int64_t(Animation::TYPE_VALUE), -1);
    action->add_do_method(animation, "track_set_path", index, NodePath(to_godot(path)));
    if (interp)
        action->add_do_method(animation, "track_set_interpolation_type", index, int64_t(*interp));
    if (update)
        action->add_do_method(animation, "value_track_set_update_mode", index, int64_t(*update));
    for (const auto &[time, value, transition] : keys)
        action->add_do_method(animation, "track_insert_key", index, time, value, transition);
    action->add_undo_method(animation, "remove_track", index);
    if (req.reset.value_or(true))
        record_reset_track(action, a.player, a.name, path, reset_tracks);
    action.commit();
    mark_unsaved();
    proto::AnimationTrackResult res;
    res.player_path = a.player.path();
    res.animation = a.name;
    res.track_index = index;
    res.track_type = "value";
    res.path = path;
    if (!conversions.empty())
        res.conversions = std::move(conversions);
    if (!reset_tracks.empty())
        res.reset_tracks = std::move(reset_tracks);
    return res;
}

proto::AnimationTrackResult add_method_track(const proto::AnimationMethodTrackRequest &req) {
    const NamedAnimation a = resolve_animation(req.player_path, req.animation);
    if (req.calls.empty())
        fail("Provide at least one call");
    const std::string path = track_path(a.player, req.node_path, "").first;
    std::vector<std::pair<double, Dictionary>> keys;
    for (const auto &call : req.calls) {
        if (call.time < 0)
            fail("Call times must be >= 0");
        const std::string method = trim(call.method);
        if (method.empty())
            fail("Call method may not be empty");
        Array args;
        for (const auto &arg : call.args)
            args.append(parse_variant(arg, "args"));
        Dictionary key;
        key["method"] = StringName(to_godot(method));
        key["args"] = args;
        keys.emplace_back(call.time, key);
    }
    Animation *animation = a.animation.ptr();
    const int32_t index = animation->get_track_count();
    UndoAction action("Add Method Track", a.player.root);
    action->add_do_method(animation, "add_track", int64_t(Animation::TYPE_METHOD), -1);
    action->add_do_method(animation, "track_set_path", index, NodePath(to_godot(path)));
    for (const auto &[time, key] : keys)
        action->add_do_method(animation, "track_insert_key", index, time, key, 1.0);
    action->add_undo_method(animation, "remove_track", index);
    action.commit();
    mark_unsaved();
    return {a.player.path(), a.name, index, "method", path};
}

proto::AnimationAutoplayResult set_autoplay(const proto::AnimationAutoplayRequest &req) {
    const Player p = resolve_player(req.player_path);
    std::string name;
    const std::string requested = trim(req.animation.value_or(""));
    if (!requested.empty()) {
        name = animation_name(requested, "animation");
        if (!p.player->has_animation(to_godot(name)))
            fail("Animation '" + name + "' does not exist");
    }
    const String old = p.player->get_autoplay();
    if (to_std(old) != name) {
        UndoAction action("Set Autoplay", p.root);
        action->add_do_property(p.player, "autoplay", to_godot(name));
        action->add_undo_property(p.player, "autoplay", old);
        action.commit();
        mark_unsaved();
    }
    proto::AnimationAutoplayResult r;
    r.player_path = p.path();
    if (!name.empty())
        r.autoplay = name;
    return r;
}

proto::AnimationPreviewResult preview(const proto::AnimationPreviewRequest &req) {
    const Player p = resolve_player(req.player_path);
    AnimationPlayer *player = p.player;
    const std::string action = to_std(to_godot(req.action).to_lower());
    // get_current_animation_position logs an error when no animation is
    // current (after stop, or before the first play).
    bool has_position = player->is_playing();
    if (action == "play") {
        std::string name;
        const std::string requested = trim(req.animation.value_or(""));
        if (!requested.empty())
            name = animation_name(requested, "animation");
        else
            name = to_std(player->get_assigned_animation());
        const StringName sname = to_godot(name);
        Ref<Animation> animation = player->has_animation(sname) ? player->get_animation(sname) : Ref<Animation>();
        if (animation.is_null())
            fail("Animation '" + name + "' does not exist");
        if (const std::string problem = tracks_problem(animation); !problem.empty())
            fail(problem);
        if (to_std(player->get_assigned_animation()) == name && player->is_playing())
            player->stop();
        player->play(sname);
        has_position = true;
    } else if (action == "stop") {
        player->stop(); // This also resets a paused preview.
    } else if (action == "pause") {
        if (player->is_playing())
            player->pause();
    } else {
        fail("Unsupported preview action '" + req.action + "'; use play, stop, or pause");
    }
    proto::AnimationPreviewResult r;
    r.player_path = p.path();
    r.playing = player->is_playing();
    const std::string current = to_std(player->get_current_animation());
    if (!current.empty())
        r.current_animation = current;
    // The position is only defined while an animation is assigned.
    r.position = has_position && action != "stop" ? player->get_current_animation_position() : 0.0;
    return r;
}

proto::AnimationDetailResult tween(const proto::AnimationTweenRequest &req) {
    const Player p = resolve_player(req.player_path);
    const std::string name = animation_name(req.animation, "animation");
    if (req.steps.empty())
        fail("Provide at least one tween step");
    Ref<Animation> animation;
    animation.instantiate();
    double end = 0;
    // Steps on the same property share one track: two tracks on one property
    // fight at playback, so a sequence would not play as written.
    std::map<std::string, int32_t> tracks;
    for (const auto &step : req.steps) {
        if (!(step.duration > 0))
            fail("Tween durations must be > 0");
        if (trim(step.property).empty())
            fail("Tween property may not be empty");
        const auto [path, node] = track_path(p, step.node_path, step.property);
        Variant from;
        if (step.from) {
            from = parse_variant(*step.from, "from");
        } else {
            // get_indexed reads nested paths such as modulate:a with the correct type.
            from = node->get_indexed(NodePath(to_godot(step.property)));
            if (from.get_type() == Variant::NIL)
                fail(to_std(node->get_class()) + " has no property '" + step.property + "' to tween from");
        }
        const Variant to = parse_variant(step.to, "to");
        int32_t track;
        if (auto it = tracks.find(path); it != tracks.end()) {
            track = it->second;
        } else {
            track = animation->add_track(Animation::TYPE_VALUE);
            animation->track_set_path(track, NodePath(to_godot(path)));
            tracks[path] = track;
        }
        animation->track_set_interpolation_type(track, interpolation(step.interpolation).value_or(Animation::INTERPOLATION_LINEAR));
        const double delay = std::max(0.0, step.delay);
        animation->track_insert_key(track, delay, from);
        animation->track_insert_key(track, delay + step.duration, to);
        end = std::max(end, delay + step.duration);
    }
    animation->set_length(req.length.value_or(end));
    animation->set_loop_mode(loop_mode(req.loop_mode).value_or(Animation::LOOP_NONE));
    store_animation(p, name, animation, req.overwrite, "Create Tween Animation");
    return detail_of(p, name, animation, true);
}

proto::AnimationDetailResult preset(const proto::AnimationPresetRequest &req) {
    const Player p = resolve_player(req.player_path);
    const std::string name = animation_name(req.animation, "animation");
    const double duration = req.duration > 0 ? req.duration : 0.5;
    const auto target = track_path(p, req.target_path, "");
    const std::string node_path = target.first;
    Node *node = target.second;
    const bool is3d = Object::cast_to<Node3D>(node) != nullptr;
    std::optional<Variant> amount;
    if (req.amount)
        amount = parse_variant(*req.amount, "amount");
    Ref<Animation> animation;
    animation.instantiate();
    animation->set_length(duration);

    auto value_track = [&](const char *property, Animation::InterpolationType interp = Animation::INTERPOLATION_LINEAR) {
        const int32_t track = animation->add_track(Animation::TYPE_VALUE);
        animation->track_set_path(track, NodePath(to_godot(node_path + ":" + property)));
        animation->track_set_interpolation_type(track, interp);
        return track;
    };
    auto current = [&](const char *property) {
        const Variant v = node->get(property);
        if (v.get_type() == Variant::NIL)
            fail(to_std(node->get_class()) + " has no property '" + property + "'");
        return v;
    };
    auto amount_as = [&](Variant::Type type) { return amount && amount->get_type() == type; };

    const std::string kind = to_std(to_godot(req.preset).to_lower().replace("_", "-"));
    if (kind == "fade-in" || kind == "fade-out") {
        if (Object::cast_to<CanvasItem>(node) == nullptr)
            fail("Fade presets need a CanvasItem target (modulate)");
        const Variant v = current("modulate");
        if (v.get_type() != Variant::COLOR)
            fail("Fade presets need a CanvasItem target (modulate)");
        const Color color = v;
        const Color transparent(color.r, color.g, color.b, 0);
        const bool fade_in = to_godot(req.preset).to_lower().ends_with("in");
        const int32_t track = value_track("modulate");
        animation->track_insert_key(track, 0, fade_in ? transparent : color);
        animation->track_insert_key(track, duration, fade_in ? color : transparent);
    } else if (kind == "slide" || kind == "slide-in") {
        const int32_t track = value_track("position", Animation::INTERPOLATION_CUBIC);
        const Variant v = current("position");
        if (is3d) {
            if (v.get_type() != Variant::VECTOR3)
                fail("Could not read position");
            const Vector3 offset = amount_as(Variant::VECTOR3) ? Vector3(*amount) : Vector3(1, 0, 0);
            animation->track_insert_key(track, 0, Vector3(v) - offset);
            animation->track_insert_key(track, duration, v);
        } else {
            if (v.get_type() != Variant::VECTOR2)
                fail("Could not read position");
            const Vector2 offset = amount_as(Variant::VECTOR2) ? Vector2(*amount) : Vector2(200, 0);
            animation->track_insert_key(track, 0, Vector2(v) - offset);
            animation->track_insert_key(track, duration, v);
        }
    } else if (kind == "shake") {
        const int32_t track = value_track("position");
        const Variant v = current("position");
        if (v.get_type() != (is3d ? Variant::VECTOR3 : Variant::VECTOR2))
            fail("Could not read position");
        const Vector3 offset3 = amount_as(Variant::VECTOR3) ? Vector3(*amount) : Vector3(0.1, 0, 0);
        const Vector2 offset2 = amount_as(Variant::VECTOR2) ? Vector2(*amount) : Vector2(8, 0);
        const int steps = 8;
        for (int i = 0; i <= steps; ++i) {
            const double time = duration * i / steps;
            const double sign = (i == 0 || i == steps) ? 0 : (i % 2 == 0 ? 1 : -1);
            if (is3d)
                animation->track_insert_key(track, time, Vector3(v) + offset3 * sign);
            else
                animation->track_insert_key(track, time, Vector2(v) + offset2 * sign);
        }
    } else if (kind == "pulse") {
        const int32_t track = value_track("scale", Animation::INTERPOLATION_CUBIC);
        double factor = 1.15;
        if (amount && (amount->get_type() == Variant::FLOAT || amount->get_type() == Variant::INT))
            factor = double(*amount);
        const Variant v = current("scale");
        if (v.get_type() != (is3d ? Variant::VECTOR3 : Variant::VECTOR2))
            fail("Could not read scale");
        animation->track_insert_key(track, 0, v);
        if (is3d)
            animation->track_insert_key(track, duration / 2, Vector3(v) * factor);
        else
            animation->track_insert_key(track, duration / 2, Vector2(v) * factor);
        animation->track_insert_key(track, duration, v);
    } else {
        fail("Unknown preset '" + req.preset + "'; use fade-in, fade-out, slide, shake, or pulse");
    }
    animation->set_loop_mode(loop_mode(req.loop_mode).value_or(Animation::LOOP_NONE));
    store_animation(p, name, animation, req.overwrite, "Create Preset Animation");
    return detail_of(p, name, animation, true);
}

} // namespace

void register_animation_handlers(XoEditorPlugin &plugin) {
    Dispatcher &d = plugin.dispatcher();
    d.on<proto::method::animationPlayerCreate>(create_player);
    d.on<proto::method::animationCreate>(create_animation);
    d.on<proto::method::animationTrackAdd>(add_track);
    d.on<proto::method::animationKeyAdd>(add_key);
    d.on<proto::method::animationList>(list_animations);
    d.on<proto::method::animationGet>(get_animation);
    d.on<proto::method::animationDelete>(delete_animation);
    d.on<proto::method::animationValidate>(validate_animations);
    d.on<proto::method::animationTrackAddProperty>(add_property_track);
    d.on<proto::method::animationTrackAddMethod>(add_method_track);
    d.on<proto::method::animationAutoplay>(set_autoplay);
    d.on<proto::method::animationPreview>(preview);
    d.on<proto::method::animationTween>(tween);
    d.on<proto::method::animationPreset>(preset);
}

} // namespace xo
