// spriteframes verbs (port of CommandsXo/xoCmdSpriteFrames.swift).
#include <memory>
#include <optional>

#include "commands.hpp"
#include "context.hpp"

namespace xo::cli {

namespace {

// ---------------------------------------------------------------------------
// Output (the xoOutputFields of the Swift reply types)

const std::vector<std::string> kInfoFields = {"target",      "target_kind",       "resource_path", "node_path",
                                              "read_only",   "animation_count",   "frame_count",   "current_animation",
                                              "autoplay",    "playing",           "playing_speed"};
const std::vector<std::string> kAnimationFields = {"target",      "name",     "fps",    "loop",
                                                   "frame_count", "autoplay", "current"};
const std::vector<std::string> kMutationFields = {"target", "animation", "changed_count", "animation_count",
                                                  "frame_count"};
const std::vector<std::string> kSpriteFields = {"node_path", "node_type",      "resource_path", "animation",
                                                "autoplay",  "frame",          "frame_progress", "speed_scale",
                                                "playing",   "playing_speed"};

Fields frame_fields(const json &frame) {
    Fields out = fields_of(frame, {"target", "animation", "index", "texture_path", "texture_type", "duration",
                                   "is_atlas", "atlas_path"});
    std::string region;
    if (frame.contains("region") && frame["region"].is_object()) {
        const json &r = frame["region"];
        region = field_text(r.value("x", json(0))) + "," + field_text(r.value("y", json(0))) + "," +
                 field_text(r.value("width", json(0))) + "," + field_text(r.value("height", json(0)));
    }
    out.emplace_back("region", region);
    return out;
}

void print_info(const json &r) { print_object(r, fields_of(r, kInfoFields)); }
void print_animation(const json &r) { print_object(r, fields_of(r, kAnimationFields)); }
void print_mutation(const json &r) { print_object(r, fields_of(r, kMutationFields)); }
void print_frame(const json &r) { print_object(r, frame_fields(r)); }
void print_sprite(const json &r) { print_object(r, fields_of(r, kSpriteFields)); }

/// Like Swift, the list verbs print only the list of the reply.
void print_animations(const json &r) {
    const json list = r.value("animations", json::array());
    std::vector<Fields> rows;
    for (const auto &a : list)
        rows.push_back(fields_of(a, kAnimationFields));
    print_list(list, rows);
}

void print_frames(const json &r) {
    const json list = r.value("frames", json::array());
    std::vector<Fields> rows;
    for (const auto &f : list)
        rows.push_back(frame_fields(f));
    print_list(list, rows);
}

// ---------------------------------------------------------------------------
// Arguments

/// --resource PATH or --node PATH (SpriteFramesTargetOptions).
struct TargetArgs {
    std::optional<std::string> resource;
    std::optional<std::string> node;

    proto::SpriteFramesTarget request() const {
        const int provided = int(resource && !resource->empty()) + int(node && !node->empty());
        if (provided != 1)
            throw XoError("Provide exactly one of --resource PATH or --node PATH", exit_code::Usage);
        proto::SpriteFramesTarget t;
        t.resource_path = resource;
        t.node_path = node;
        return t;
    }
};

void add_target(CLI::App *cmd, TargetArgs &t) {
    cmd->add_option("--resource", t.resource, "SpriteFrames resource path, such as res://sprites/player_frames.tres.");
    cmd->add_option("--node", t.node,
                    "AnimatedSprite2D or AnimatedSprite3D node path whose sprite_frames should be used.");
}

/// "X,Y" with two integers (XOTileVector2i.parse).
proto::TileVector2i parse_vector2i(const std::string &raw, const std::string &option) {
    const auto comma = raw.find(',');
    auto number = [&](std::string part, std::int64_t &out) {
        const auto b = part.find_first_not_of(" \t");
        const auto e = part.find_last_not_of(" \t");
        part = b == std::string::npos ? "" : part.substr(b, e - b + 1);
        if (part.empty())
            return false;
        std::size_t used = 0;
        try {
            out = std::stoll(part, &used);
        } catch (const std::exception &) {
            return false;
        }
        return used == part.size();
    };
    proto::TileVector2i v;
    if (comma == std::string::npos || raw.find(',', comma + 1) != std::string::npos ||
        !number(raw.substr(0, comma), v.x) || !number(raw.substr(comma + 1), v.y))
        throw XoError(option + " must use X,Y integer form", exit_code::Usage);
    return v;
}

const char *kSprite = "AnimatedSprite2D or AnimatedSprite3D node path.";

// ---------------------------------------------------------------------------
// Verbs

void add_info(CLI::App *sf) {
    auto t = std::make_shared<TargetArgs>();
    auto *cmd = sf->add_subcommand("info", "Show target path, animation counts, frame counts, and node playback state.");
    add_target(cmd, *t);
    cmd->callback([t] {
        proto::SpriteFramesInfoRequest req;
        req.target = t->request();
        print_info(call<proto::method::spriteFramesInfo>(req));
    });
}

void add_animation(CLI::App *sf) {
    auto *anim = sf->add_subcommand("animation", "Manage SpriteFrames animations.");
    anim->footer("Animation commands edit the named animations inside a SpriteFrames resource. Renaming or removing an "
                 "animation also updates AnimatedSprite nodes in the current scene that use the same resource.");
    anim->require_subcommand(1);

    {
        auto t = std::make_shared<TargetArgs>();
        auto *cmd = anim->add_subcommand(
            "list", "List animation names with FPS, loop mode, frame count, autoplay, and current-state markers.");
        add_target(cmd, *t);
        cmd->callback([t] {
            proto::SpriteFramesInfoRequest req;
            req.target = t->request();
            print_animations(call<proto::method::spriteFramesAnimationList>(req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesAnimationCreateRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = anim->add_subcommand(
            "create", "Create an empty animation, optionally overriding Godot's default FPS and loop mode.");
        add_target(cmd, a->t);
        cmd->add_option("name", a->req.animation, "New animation name.")->required();
        cmd->add_option("--fps", a->req.fps, "Animation speed in frames per second. Defaults to Godot's 5 FPS.");
        cmd->add_option("--loop", a->req.loop, "Whether the animation loops. Defaults to true.");
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_animation(call<proto::method::spriteFramesAnimationCreate>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesAnimationDuplicateRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = anim->add_subcommand(
            "duplicate", "Create a new animation by copying another animation's FPS, loop mode, frames, and durations.");
        add_target(cmd, a->t);
        cmd->add_option("from_name", a->req.from_animation, "Existing animation name to duplicate.")->required();
        cmd->add_option("to_name", a->req.to_animation, "New animation name for the duplicate.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_animation(call<proto::method::spriteFramesAnimationDuplicate>(a->req));
        });
    }
    // remove, clear and get take one animation name.
    struct NameArgs {
        TargetArgs t;
        proto::SpriteFramesAnimationNameRequest req;
    };
    {
        auto a = std::make_shared<NameArgs>();
        auto *cmd = anim->add_subcommand(
            "remove", "Remove an animation and change the AnimatedSprite nodes that use it when necessary.");
        add_target(cmd, a->t);
        cmd->add_option("name", a->req.animation, "Animation name to remove.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesAnimationRemove>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesAnimationRenameRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = anim->add_subcommand(
            "rename", "Rename an animation and update the current and autoplay names of AnimatedSprite nodes.");
        add_target(cmd, a->t);
        cmd->add_option("name", a->req.animation, "Existing animation name.")->required();
        cmd->add_option("new_name", a->req.new_name, "New animation name.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_animation(call<proto::method::spriteFramesAnimationRename>(a->req));
        });
    }
    {
        auto a = std::make_shared<NameArgs>();
        auto *cmd = anim->add_subcommand(
            "clear", "Remove all frames from one animation, but keep the animation entry.");
        add_target(cmd, a->t);
        cmd->add_option("name", a->req.animation, "Animation name to clear.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesAnimationClear>(a->req));
        });
    }
    {
        auto t = std::make_shared<TargetArgs>();
        auto *cmd = anim->add_subcommand(
            "clear-all", "Remove all SpriteFrames animations and make an empty default animation again.");
        add_target(cmd, *t);
        cmd->callback([t] {
            proto::SpriteFramesInfoRequest req;
            req.target = t->request();
            print_mutation(call<proto::method::spriteFramesAnimationClearAll>(req));
        });
    }
    {
        auto a = std::make_shared<NameArgs>();
        auto *cmd = anim->add_subcommand(
            "get", "Show FPS, loop mode, frame count, autoplay, and current-state details for one animation.");
        add_target(cmd, a->t);
        cmd->add_option("name", a->req.animation, "Animation name.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_animation(call<proto::method::spriteFramesAnimationGet>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesAnimationSetRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = anim->add_subcommand("set", "Update the FPS, the loop mode, or both, of an animation.");
        add_target(cmd, a->t);
        cmd->add_option("name", a->req.animation, "Animation name.")->required();
        cmd->add_option("--fps", a->req.fps, "Animation speed in frames per second. Must not be negative.");
        cmd->add_option("--loop", a->req.loop, "Set whether playback loops at the end of the animation.");
        cmd->callback([a] {
            if (!a->req.fps && !a->req.loop)
                throw XoError("Provide --fps, --loop, or both", exit_code::Usage);
            a->req.target = a->t.request();
            print_animation(call<proto::method::spriteFramesAnimationSet>(a->req));
        });
    }
}

void add_frame(CLI::App *sf) {
    auto *frame = sf->add_subcommand("frame", "Manage frame textures and durations for a SpriteFrames animation.");
    frame->footer("Frame indexes start at zero. Durations are relative multipliers: a frame with duration 2 shows two "
                  "times as long as a frame with duration 1 at the animation FPS.");
    frame->require_subcommand(1);

    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesAnimationNameRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = frame->add_subcommand(
            "list", "List frame indexes with texture paths, AtlasTexture regions, and relative durations.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_frames(call<proto::method::spriteFramesFrameList>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameAddRequest req;
        };
        auto a = std::make_shared<Args>();
        a->req.duration = 1.0;
        auto *cmd = frame->add_subcommand("add", "Add one or more Texture2D resources as frames in a SpriteFrames animation.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("texture_paths", a->req.texture_paths,
                        "Texture2D resource path to add as a frame. Repeat to add more frames.");
        cmd->add_option("--at", a->req.at, "Insert index. Defaults to the end of the animation.");
        cmd->add_option("--duration", a->req.duration, "Relative frame duration multiplier. Defaults to 1.");
        cmd->callback([a] {
            if (a->req.texture_paths.empty())
                throw XoError("Provide at least one texture path", exit_code::Usage);
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesFrameAdd>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameAddEmptyRequest req;
        };
        auto a = std::make_shared<Args>();
        a->req.duration = 1.0;
        auto *cmd = frame->add_subcommand("add-empty",
                                          "Insert a placeholder frame with no texture into a SpriteFrames animation.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("--at", a->req.at, "Insert index. Defaults to the end of the animation.");
        cmd->add_option("--duration", a->req.duration, "Relative frame duration multiplier. Defaults to 1.");
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesFrameAddEmpty>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameAddSheetRequest req;
            std::string frame_size, offset = "0,0", separation = "0,0";
        };
        auto a = std::make_shared<Args>();
        a->req.duration = 1.0;
        a->req.order = "lr-tb";
        auto *cmd = frame->add_subcommand("add-sheet", "Slice a sprite sheet texture into AtlasTexture frames.");
        cmd->footer("The sheet is sliced in a grid. Use --frame-size for the cell size, --offset for the first cell, "
                    "--separation for the space between cells, and --order for the order of the frames.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("texture_path", a->req.texture_path, "Texture2D resource path for the sprite sheet.")->required();
        cmd->add_option("--frame-size", a->frame_size, "Frame size as W,H.")->required();
        cmd->add_option("--offset", a->offset, "Top-left offset as X,Y. Defaults to 0,0.");
        cmd->add_option("--separation", a->separation, "Separation between frames as X,Y. Defaults to 0,0.");
        cmd->add_option("--columns", a->req.columns, "Number of columns to slice. Defaults to all that fit.");
        cmd->add_option("--rows", a->req.rows, "Number of rows to slice. Defaults to all that fit.");
        cmd->add_option("--limit", a->req.limit, "Maximum number of frames to add after ordering.");
        cmd->add_option("--duration", a->req.duration,
                        "Relative frame duration multiplier for each generated frame. Defaults to 1.");
        cmd->add_option("--at", a->req.at, "Insert index. Defaults to the end of the animation.");
        cmd->add_option("--order", a->req.order,
                        "Traversal order: lr-tb, lr-bt, rl-tb, rl-bt, tb-lr, tb-rl, bt-lr, bt-rl.")
            ->check(CLI::IsMember({"lr-tb", "lr-bt", "rl-tb", "rl-bt", "tb-lr", "tb-rl", "bt-lr", "bt-rl"}));
        cmd->callback([a] {
            a->req.frame_size = parse_vector2i(a->frame_size, "--frame-size");
            a->req.offset = parse_vector2i(a->offset, "--offset");
            a->req.separation = parse_vector2i(a->separation, "--separation");
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesFrameAddSheet>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameIndexRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = frame->add_subcommand("get", "Show the texture, AtlasTexture region, and relative duration of one frame.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("index", a->req.index, "Zero-based frame index.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_frame(call<proto::method::spriteFramesFrameGet>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameSetRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = frame->add_subcommand("set", "Replace the texture, the duration, or both, of one frame.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("index", a->req.index, "Zero-based frame index.")->required();
        cmd->add_option("--texture", a->req.texture_path, "Texture2D resource path to use for the frame.");
        cmd->add_option("--duration", a->req.duration, "Relative frame duration multiplier.");
        cmd->callback([a] {
            if (!a->req.texture_path && !a->req.duration)
                throw XoError("Provide --texture, --duration, or both", exit_code::Usage);
            a->req.target = a->t.request();
            print_frame(call<proto::method::spriteFramesFrameSet>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameDurationRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = frame->add_subcommand("duration", "Set the same relative duration multiplier on one or more frames.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("indexes", a->req.indexes, "Zero-based frame indexes.");
        cmd->add_option("--duration", a->req.duration, "Relative frame duration multiplier.")->required();
        cmd->callback([a] {
            if (a->req.indexes.empty())
                throw XoError("Provide at least one frame index", exit_code::Usage);
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesFrameDuration>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameMoveRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = frame->add_subcommand("move", "Move one frame to a new zero-based index in the same animation.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("from_index", a->req.from_index, "Current zero-based frame index.")->required();
        cmd->add_option("to_index", a->req.to_index, "Destination insert index.")->required();
        cmd->callback([a] {
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesFrameMove>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameIndexesRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = frame->add_subcommand("remove", "Remove one or more zero-based frame indexes from an animation.");
        add_target(cmd, a->t);
        cmd->add_option("animation", a->req.animation, "Animation name.")->required();
        cmd->add_option("indexes", a->req.indexes, "Zero-based frame indexes to remove.");
        cmd->callback([a] {
            if (a->req.indexes.empty())
                throw XoError("Provide at least one frame index", exit_code::Usage);
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesFrameRemove>(a->req));
        });
    }
    {
        struct Args {
            TargetArgs t;
            proto::SpriteFramesFrameCopyRequest req;
        };
        auto a = std::make_shared<Args>();
        auto *cmd = frame->add_subcommand(
            "copy", "Copy frames, with their texture references and durations, from one animation to another.");
        add_target(cmd, a->t);
        cmd->add_option("from_animation", a->req.from_animation, "Source animation name.")->required();
        cmd->add_option("indexes", a->req.indexes, "Source frame indexes to copy.");
        cmd->add_option("--to-animation", a->req.to_animation, "Destination animation name.")->required();
        cmd->add_option("--at", a->req.at, "Destination insert index. Defaults to the end.");
        cmd->callback([a] {
            if (a->req.indexes.empty())
                throw XoError("Provide at least one frame index", exit_code::Usage);
            a->req.target = a->t.request();
            print_mutation(call<proto::method::spriteFramesFrameCopy>(a->req));
        });
    }
}

void add_assign(CLI::App *sf) {
    auto req = std::make_shared<proto::AnimatedSpriteAssignFramesRequest>();
    auto *cmd = sf->add_subcommand("assign", "Assign, create, or clear the SpriteFrames resource on an AnimatedSprite node.");
    cmd->footer("Use --resource to attach a SpriteFrames resource that exists, --new to make one (--save-as also "
                "saves it to a file), or --clear to remove the current resource.");
    cmd->add_option("node_path", req->node_path, kSprite)->required();
    cmd->add_option("--resource", req->resource_path, "Existing SpriteFrames resource path to assign.");
    cmd->add_flag("--new", req->new_, "Create a new SpriteFrames resource and assign it.");
    cmd->add_option("--save-as", req->save_as, "With --new, save the new resource to this path before assignment.");
    cmd->add_flag("--clear", req->clear, "Clear the sprite_frames resource of the node.");
    cmd->callback([req] {
        if (int(req->resource_path.has_value()) + int(req->new_) + int(req->clear) != 1)
            throw XoError("Provide exactly one of --resource PATH, --new, or --clear", exit_code::Usage);
        if (req->save_as && !req->new_)
            throw XoError("--save-as can only be used with --new", exit_code::Usage);
        print_sprite(call<proto::method::animatedSpriteAssignFrames>(*req));
    });
}

void add_sprite(CLI::App *sf) {
    auto *sprite = sf->add_subcommand("sprite", "Inspect and control AnimatedSprite2D or AnimatedSprite3D nodes.");
    sprite->footer("Sprite commands need a node path, because playback, frame, autoplay, and speed scale are node "
                   "state, not SpriteFrames resource state.");
    sprite->require_subcommand(1);

    auto node_verb = [sprite](const char *name, const char *help, auto method) {
        auto req = std::make_shared<proto::AnimatedSpriteNodeRequest>();
        auto *cmd = sprite->add_subcommand(name, help);
        cmd->add_option("node_path", req->node_path, kSprite)->required();
        cmd->callback([req] { print_sprite(call<decltype(method)>(*req)); });
    };
    node_verb("get", "Show the assigned resource, current animation, frame, and playback state of an AnimatedSprite node.",
              proto::method::animatedSpriteGet{});

    {
        auto req = std::make_shared<proto::AnimatedSpriteSetRequest>();
        auto *cmd = sprite->add_subcommand(
            "set", "Set the animation, autoplay, frame, frame progress, or speed scale of an AnimatedSprite node.");
        cmd->add_option("node_path", req->node_path, kSprite)->required();
        cmd->add_option("--animation", req->animation,
                        "Set the current animation name. The assigned SpriteFrames resource must contain it.");
        cmd->add_option("--autoplay", req->autoplay, "Set the animation to play automatically when the scene loads.");
        cmd->add_flag("--clear-autoplay", req->clear_autoplay, "Clear the autoplay animation.");
        cmd->add_option("--frame", req->frame, "Set the displayed frame index in the current animation.");
        cmd->add_option("--frame-progress", req->frame_progress, "Progress through the current frame, from 0 to 1.");
        cmd->add_option("--speed-scale", req->speed_scale, "Set the playback speed scale of the node.");
        cmd->callback([req] {
            if (!req->animation && !req->autoplay && !req->clear_autoplay && !req->frame && !req->frame_progress &&
                !req->speed_scale)
                throw XoError("Provide at least one value to set", exit_code::Usage);
            if (req->autoplay && req->clear_autoplay)
                throw XoError("Use either --autoplay NAME or --clear-autoplay", exit_code::Usage);
            print_sprite(call<proto::method::animatedSpriteSet>(*req));
        });
    }
    {
        auto req = std::make_shared<proto::AnimatedSpritePlayRequest>();
        req->custom_speed = 1.0;
        auto *cmd = sprite->add_subcommand(
            "play", "Start or continue AnimatedSprite playback. You can change the animation first.");
        cmd->add_option("node_path", req->node_path, kSprite)->required();
        cmd->add_option("animation", req->animation, "Optional animation name. Omit to continue the assigned animation.");
        cmd->add_option("--custom-speed", req->custom_speed, "Playback speed multiplier. Defaults to 1.");
        cmd->add_flag("--from-end", req->from_end, "Start from the end of the animation.");
        cmd->callback([req] { print_sprite(call<proto::method::animatedSpritePlay>(*req)); });
    }
    node_verb("play-backwards", "Play the assigned AnimatedSprite animation backwards.",
              proto::method::animatedSpritePlayBackwards{});
    node_verb("pause", "Pause AnimatedSprite playback, but keep the frame progress.", proto::method::animatedSpritePause{});
    node_verb("stop", "Stop AnimatedSprite playback and reset the playback position.", proto::method::animatedSpriteStop{});
}

} // namespace

void add_spriteframes_commands(CLI::App &app) {
    auto *sf = app.add_subcommand("spriteframes", "Inspect and manage SpriteFrames resources and AnimatedSprite nodes.");
    sf->footer("SpriteFrames commands edit animation libraries, frame textures, sprite sheet import, and the playback "
               "state of AnimatedSprite2D/AnimatedSprite3D nodes. Use --resource for a saved SpriteFrames resource, or "
               "--node for the SpriteFrames that is assigned to an AnimatedSprite node.");
    sf->require_subcommand(1);
    add_info(sf);
    add_animation(sf);
    add_frame(sf);
    add_assign(sf);
    add_sprite(sf);
}

} // namespace xo::cli
