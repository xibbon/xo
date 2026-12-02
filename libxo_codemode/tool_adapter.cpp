#include "tool_adapter.hpp"

#include <cmath>
#include <unordered_set>

#include "variant_codec.hpp"

namespace xo::codemode {

namespace {

std::string join_path(const std::string &base, const std::string &seg) {
    return base.empty() ? seg : (base + "." + seg);
}

std::string json_type_name(const json &v) {
    if (v.is_null())
        return "null";
    if (v.is_boolean())
        return "boolean";
    if (v.is_number_integer() || v.is_number_unsigned())
        return "integer";
    if (v.is_number_float())
        return "number";
    if (v.is_string())
        return "string";
    if (v.is_array())
        return "array";
    if (v.is_object())
        return "object";
    return "unknown";
}

bool schema_allows_null(const json &schema) {
    if (schema.contains("type")) {
        const auto &t = schema["type"];
        if (t.is_string() && t == "null")
            return true;
        if (t.is_array()) {
            for (const auto &el : t) {
                if (el == "null")
                    return true;
            }
        }
    }
    if (schema.contains("anyOf") && schema["anyOf"].is_array()) {
        for (const auto &opt : schema["anyOf"]) {
            if (opt.is_object() && opt.value("type", "") == "null")
                return true;
        }
    }
    return false;
}

bool schema_matches_type(const json &schema, const std::string &want) {
    if (!schema.contains("type"))
        return false;
    const auto &t = schema["type"];
    if (t.is_string())
        return t == want;
    if (t.is_array()) {
        for (const auto &el : t) {
            if (el == want)
                return true;
        }
    }
    return false;
}

const json *resolve_ref(const json &schema, const json &root_defs) {
    if (!schema.is_object() || !schema.contains("$ref") || !schema["$ref"].is_string())
        return &schema;
    const std::string ref = schema["$ref"].get<std::string>();
    const std::string prefix = "#/$defs/";
    if (ref.rfind(prefix, 0) == 0 && root_defs.is_object()) {
        const std::string name = ref.substr(prefix.size());
        if (root_defs.contains(name))
            return &root_defs[name];
    }
    return &schema;
}

json validate_and_transform(const json &val, const json &raw_schema, const json &root_defs,
                            const std::string &tool_name, const std::string &path, bool allow_null_as_variant_literal,
                            bool &node_set_prop_null_value, bool is_node_set_prop_value) {
    const json *schema_ptr = resolve_ref(raw_schema, root_defs);
    const json &schema = *schema_ptr;

    // Handle anyOf wrapper around $ref + null (optional recursive struct).
    if (schema.contains("anyOf") && !schema.value("x-xo-variant", false)) {
        if (val.is_null() && schema_allows_null(schema))
            return nullptr;
        for (const auto &opt : schema["anyOf"]) {
            if (opt.is_object() && opt.value("type", "") == "null")
                continue;
            return validate_and_transform(val, opt, root_defs, tool_name, path, allow_null_as_variant_literal,
                                          node_set_prop_null_value, is_node_set_prop_value);
        }
    }

    // Variant field encoding.
    if (schema.value("x-xo-variant", false)) {
        const std::string vtype = schema.value("x-xo-variant-type", std::string{});
        if (val.is_null()) {
            if (is_node_set_prop_value) {
                node_set_prop_null_value = true;
                return std::string{};
            }
            if (allow_null_as_variant_literal) {
                return std::string("null");
            }
            if (schema_allows_null(schema))
                return nullptr;
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " cannot be null");
        }
        std::string encoded;
        std::string err;
        if (!encode_variant_expression(val, vtype, encoded, err)) {
            throw AdapterError("validation", "invalid Variant for '" + path + "' in " + tool_name + ": " + err);
        }
        return encoded;
    }

    // Unrestricted json field (empty schema `{}`).
    if (!schema.is_object() || (!schema.contains("type") && !schema.contains("properties") && !schema.contains("items")))
        return val;

    if (val.is_null()) {
        if (schema_allows_null(schema))
            return nullptr;
        throw AdapterError("validation", "field '" + path + "' in " + tool_name + " cannot be null");
    }

    if (schema_matches_type(schema, "object")) {
        if (!val.is_object()) {
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " must be an object, got " +
                                                 json_type_name(val));
        }
        json out = json::object();
        const bool has_props = schema.contains("properties") && schema["properties"].is_object();
        const bool forbid_extra =
            schema.contains("additionalProperties") && schema["additionalProperties"].is_boolean() &&
            !schema["additionalProperties"].get<bool>();
        const bool has_additional_schema =
            schema.contains("additionalProperties") && schema["additionalProperties"].is_object();

        std::vector<std::string> known_keys;
        if (has_props) {
            known_keys.reserve(schema["properties"].size());
            for (auto it = schema["properties"].begin(); it != schema["properties"].end(); ++it)
                known_keys.push_back(it.key());
        }

        for (auto it = val.begin(); it != val.end(); ++it) {
            const std::string &k = it.key();
            const std::string child_path = join_path(path, k);
            if (has_props && schema["properties"].contains(k)) {
                const bool child_is_nsp_val = (path.empty() && k == "value" && is_node_set_prop_value);
                out[k] = validate_and_transform(it.value(), schema["properties"][k], root_defs, tool_name, child_path,
                                                false, node_set_prop_null_value, child_is_nsp_val);
            } else if (has_additional_schema) {
                // Map values (e.g. properties.*): encode null as Variant "null" when value schema is a Variant.
                const bool is_var_map = schema["additionalProperties"].value("x-xo-variant", false);
                out[k] = validate_and_transform(it.value(), schema["additionalProperties"], root_defs, tool_name,
                                                child_path, is_var_map, node_set_prop_null_value, false);
            } else if (forbid_extra) {
                auto sugg = nearest_matches(k, known_keys, 3, 2);
                std::string msg = "unknown field '" + child_path + "' in " + tool_name;
                if (!sugg.empty())
                    msg += " (did you mean '" + sugg.front() + "'?)";
                throw AdapterError("validation", msg);
            } else {
                out[k] = it.value();
            }
        }

        // Check required fields.
        if (schema.contains("required") && schema["required"].is_array()) {
            for (const auto &req_el : schema["required"]) {
                const std::string rk = req_el.get<std::string>();
                if (!val.contains(rk)) {
                    throw AdapterError("validation",
                                       "missing required field '" + join_path(path, rk) + "' in " + tool_name);
                }
            }
        }
        return out;
    }

    if (schema_matches_type(schema, "array")) {
        if (!val.is_array()) {
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " must be an array, got " +
                                                 json_type_name(val));
        }
        json out = json::array();
        const bool has_items = schema.contains("items") && schema["items"].is_object();
        for (std::size_t i = 0; i < val.size(); ++i) {
            const std::string elem_path = path + "[" + std::to_string(i) + "]";
            if (has_items) {
                const bool elem_var = schema["items"].value("x-xo-variant", false);
                out.push_back(validate_and_transform(val[i], schema["items"], root_defs, tool_name, elem_path,
                                                     elem_var, node_set_prop_null_value, false));
            } else {
                out.push_back(val[i]);
            }
        }
        return out;
    }

    if (schema_matches_type(schema, "string")) {
        if (!val.is_string()) {
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " must be a string, got " +
                                                 json_type_name(val));
        }
        if (schema.contains("enum") && schema["enum"].is_array()) {
            const std::string s = val.get<std::string>();
            bool found = false;
            std::vector<std::string> allowed;
            for (const auto &e : schema["enum"]) {
                allowed.push_back(e.get<std::string>());
                if (e == s)
                    found = true;
            }
            if (!found) {
                std::string msg = "invalid value '" + s + "' for '" + path + "' in " + tool_name + "; expected one of: ";
                for (std::size_t i = 0; i < allowed.size(); ++i) {
                    if (i > 0)
                        msg += ", ";
                    msg += allowed[i];
                }
                throw AdapterError("validation", msg);
            }
        }
        return val;
    }

    if (schema_matches_type(schema, "boolean")) {
        if (!val.is_boolean()) {
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " must be a boolean, got " +
                                                 json_type_name(val));
        }
        return val;
    }

    if (schema_matches_type(schema, "integer")) {
        if (val.is_boolean() || !val.is_number()) {
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " must be an integer, got " +
                                                 json_type_name(val));
        }
        if (val.is_number_float()) {
            const double d = val.get<double>();
            if (!std::isfinite(d) || std::trunc(d) != d) {
                throw AdapterError("validation",
                                   "field '" + path + "' in " + tool_name + " must be a finite integer");
            }
            return static_cast<std::int64_t>(d);
        }
        return val;
    }

    if (schema_matches_type(schema, "number")) {
        if (val.is_boolean() || !val.is_number()) {
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " must be a number, got " +
                                                 json_type_name(val));
        }
        if (val.is_number_float() && !std::isfinite(val.get<double>())) {
            throw AdapterError("validation", "field '" + path + "' in " + tool_name + " must be a finite number");
        }
        return val;
    }

    return val;
}

std::string guess_mime(const json &parent) {
    if (parent.is_object()) {
        if (parent.contains("mime_type") && parent["mime_type"].is_string()) {
            const std::string m = parent["mime_type"].get<std::string>();
            if (!m.empty())
                return m;
        }
        if (parent.contains("format") && parent["format"].is_string()) {
            const std::string f = parent["format"].get<std::string>();
            if (f == "jpg" || f == "jpeg")
                return "image/jpeg";
            if (f == "webp")
                return "image/webp";
        }
    }
    return "image/png";
}

void extract_image_path(json &node, const std::vector<std::string> &parts, std::size_t idx,
                        const std::function<int(std::string, std::string, int, int)> &register_fn) {
    if (idx >= parts.size() || !node.is_object())
        return;
    std::string seg = parts[idx];
    bool is_array = false;
    if (seg.size() >= 2 && seg.compare(seg.size() - 2, 2, "[]") == 0) {
        is_array = true;
        seg.resize(seg.size() - 2);
    }
    if (!node.contains(seg))
        return;

    if (is_array) {
        if (!node[seg].is_array())
            return;
        for (auto &el : node[seg])
            extract_image_path(el, parts, idx + 1, register_fn);
        return;
    }

    if (idx + 1 < parts.size()) {
        extract_image_path(node[seg], parts, idx + 1, register_fn);
        return;
    }

    // Leaf base64 string field.
    if (!node[seg].is_string())
        return;
    std::string b64 = node[seg].get<std::string>();
    if (b64.empty())
        return;
    const std::string mime = guess_mime(node);
    const int width = node.value("width", 0);
    const int height = node.value("height", 0);
    const std::size_t approx_bytes = (b64.size() * 3) / 4;
    const int id = register_fn(std::move(b64), mime, width, height);
    node[seg] = {
        {"__xo_image_id", id},
        {"mime_type", mime},
        {"width", width},
        {"height", height},
        {"byte_length", static_cast<std::int64_t>(approx_bytes)},
    };
}

std::vector<std::string> split_dot(const std::string &s) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t dot = s.find('.', start);
        if (dot == std::string::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, dot - start));
        start = dot + 1;
    }
    return parts;
}

} // namespace

// ---------------------------------------------------------------------------
// ImageRegistry

int ImageRegistry::add_image(std::string base64_data, std::string mime_type, int width, int height) {
    ImageEntry entry;
    entry.id = static_cast<int>(entries_.size()) + 1;
    entry.mime_type = std::move(mime_type);
    entry.byte_length = (base64_data.size() * 3) / 4;
    entry.base64_data = std::move(base64_data);
    entry.width = width;
    entry.height = height;
    entries_.push_back(std::move(entry));
    return entries_.back().id;
}

void ImageRegistry::extract_from_result(const ToolInfo &tool, json &result) {
    if (tool.image_fields.empty() || !result.is_object())
        return;
    auto reg = [this](std::string b64, std::string mime, int w, int h) {
        return add_image(std::move(b64), std::move(mime), w, h);
    };
    for (const auto &field_path : tool.image_fields) {
        extract_image_path(result, split_dot(field_path), 0, reg);
    }
}

json ImageRegistry::redact_for_text(const json &value) const {
    if (value.is_object()) {
        if (value.contains("__xo_image_id") && value["__xo_image_id"].is_number_integer()) {
            const int id = value["__xo_image_id"].get<int>();
            const std::string mime = value.value("mime_type", std::string("image/png"));
            const int w = value.value("width", 0);
            const int h = value.value("height", 0);
            std::string label = "[image #" + std::to_string(id) + ": " + mime;
            if (w > 0 && h > 0)
                label += ", " + std::to_string(w) + "x" + std::to_string(h);
            label += " — call image(...) to view]";
            return label;
        }
        json out = json::object();
        for (auto it = value.begin(); it != value.end(); ++it)
            out[it.key()] = redact_for_text(it.value());
        return out;
    }
    if (value.is_array()) {
        json out = json::array();
        for (const auto &el : value)
            out.push_back(redact_for_text(el));
        return out;
    }
    return value;
}

const ImageEntry *ImageRegistry::find(int id) const {
    if (id <= 0 || static_cast<std::size_t>(id) > entries_.size())
        return nullptr;
    return &entries_[static_cast<std::size_t>(id - 1)];
}

bool ImageRegistry::collect_images(const json &input, std::vector<ImageEntry> &out, std::string &error) const {
    std::vector<int> ids;
    std::unordered_set<int> seen;
    std::vector<ImageEntry> inline_blocks;
    std::function<void(const json &)> walk = [&](const json &v) {
        if (v.is_object()) {
            if (v.contains("__xo_image_id") && v["__xo_image_id"].is_number_integer()) {
                const int id = v["__xo_image_id"].get<int>();
                if (seen.insert(id).second)
                    ids.push_back(id);
                return;
            }
            // Also accept raw MCP/74xogot image blocks ({ type: "image", data, mimeType } or { data, mime_type }).
            if (v.contains("data") && v["data"].is_string() && !v["data"].get_ref<const std::string &>().empty() &&
                (v.value("type", std::string{}) == "image" || v.contains("mimeType") || v.contains("mime_type"))) {
                ImageEntry entry;
                entry.base64_data = v["data"].get<std::string>();
                entry.byte_length = (entry.base64_data.size() * 3) / 4;
                if (v.contains("mimeType") && v["mimeType"].is_string())
                    entry.mime_type = v["mimeType"].get<std::string>();
                else if (v.contains("mime_type") && v["mime_type"].is_string())
                    entry.mime_type = v["mime_type"].get<std::string>();
                else
                    entry.mime_type = "image/png";
                entry.width = v.value("width", 0);
                entry.height = v.value("height", 0);
                inline_blocks.push_back(std::move(entry));
                return;
            }
            // Support passing a shot object, screenshot result ({shots: [...]}), or tileset export ({image_base64: ...}).
            for (const char *key : {"image_data", "image_base64", "image", "shots"}) {
                if (v.contains(key))
                    walk(v[key]);
            }
            return;
        }
        if (v.is_array()) {
            for (const auto &el : v)
                walk(el);
        }
    };
    walk(input);
    if (ids.empty() && inline_blocks.empty()) {
        error = "image() requires an image block/handle (e.g. shot.image_data) or screenshot result returned by a tool.";
        return false;
    }
    for (int id : ids) {
        const ImageEntry *e = find(id);
        if (e == nullptr) {
            error = "unknown image handle #" + std::to_string(id);
            return false;
        }
        out.push_back(*e);
    }
    for (auto &b : inline_blocks)
        out.push_back(std::move(b));
    return true;
}

// ---------------------------------------------------------------------------
// ToolAdapter

PreparedCall ToolAdapter::prepare(const std::string &tool_name, const json &raw_args,
                                  const AccessPolicy &policy) const {
    const ToolInfo *tool = catalog_.find_tool(tool_name, policy);
    if (tool == nullptr) {
        // Distinguish opt-in gated tools (e.g. xo_editor_quit) from typos.
        AccessPolicy permissive = policy;
        permissive.allow_quit = true;
        if (const ToolInfo *gated = catalog_.find_tool(tool_name, permissive)) {
            throw AdapterError("denied", "tool '" + gated->name +
                                             "' is excluded by default; start xo with --allow-quit to enable it");
        }
        auto sugg = nearest_matches(tool_name, catalog_.visible_tool_names(policy), 4, 3);
        std::string msg = "unknown tool '" + tool_name + "'";
        if (!sugg.empty())
            msg += " (did you mean '" + sugg.front() + "'?)";
        throw AdapterError("validation", msg);
    }

    if (policy.no_eval && tool->is_eval) {
        throw AdapterError("denied", "tool '" + tool->name + "' is disabled by --no-eval");
    }

    const bool is_batch = (tool->method == "batch");
    if (policy.read_only && !is_batch && tool->effect != "read") {
        throw AdapterError("denied",
                           "tool '" + tool->name + "' has effect '" + tool->effect + "'; use xo_execute");
    }

    json args = raw_args.is_null() ? json::object() : raw_args;
    if (!args.is_object()) {
        throw AdapterError("validation", "arguments for " + tool->name + " must be an object, got " +
                                             json_type_name(args));
    }

    // Apply manifest defaults ONLY to omitted top-level keys (never overwrite explicit null).
    if (tool->defaults.is_object()) {
        for (auto it = tool->defaults.begin(); it != tool->defaults.end(); ++it) {
            if (!args.contains(it.key()))
                args[it.key()] = it.value();
        }
    }

    const json defs = tool->input_schema.contains("$defs") ? tool->input_schema["$defs"] : json::object();
    bool node_set_prop_null = false;
    json wire = validate_and_transform(args, tool->input_schema, defs, tool->name, "", false, node_set_prop_null,
                                       tool->has_is_nil);

    if (tool->has_is_nil) {
        if (node_set_prop_null) {
            wire["value"] = "";
            wire["is_nil"] = true;
        } else if (!wire.contains("is_nil") || wire["is_nil"].is_null()) {
            wire["is_nil"] = false;
        }
    }

    // Per-method safety bounds matching 74xogot (XoToolArgumentPreparer.checkEvalDeadline).
    if (tool->method == "eval") {
        if (wire.contains("timeout_ms") && !wire["timeout_ms"].is_null()) {
            const std::int64_t t = wire["timeout_ms"].get<std::int64_t>();
            if (t < 1 || t > 60000) {
                throw AdapterError("validation", "timeout_ms for " + tool->name + " must be between 1 and 60000");
            }
        }
    } else if (tool->method == "gameEval") {
        if (wire.contains("target") && wire["target"].is_object() && wire["target"].contains("timeout_ms") &&
            !wire["target"]["timeout_ms"].is_null()) {
            const std::int64_t t = wire["target"]["timeout_ms"].get<std::int64_t>();
            if (t < 1 || t > 60000) {
                throw AdapterError("validation",
                                   "target.timeout_ms for " + tool->name + " must be between 1 and 60000");
            }
        }
    }

    bool effective_read_only = (tool->effect == "read");

    // Canonical xo_batch step translation & validation ({ tool, arguments, label? }).
    if (is_batch) {
        const bool dry_run = wire.value("dry_run", false);
        if (policy.read_only && !dry_run) {
            throw AdapterError("denied",
                               "xo_batch requires dry_run: true in xo_inspect / read-only mode; use xo_execute");
        }
        json wire_steps = json::array();
        bool all_steps_read = true;
        const json &steps = wire["steps"];
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const json &st = steps[i];
            const std::string step_tool_name = st["tool"].get<std::string>();
            if (step_tool_name == "xo_batch") {
                throw AdapterError("validation", "steps[" + std::to_string(i) + "]: nested xo_batch is not allowed");
            }
            const ToolInfo *step_tool = catalog_.find_tool(step_tool_name, policy);
            if (step_tool == nullptr) {
                AccessPolicy permissive = policy;
                permissive.allow_quit = true;
                if (catalog_.find_tool(step_tool_name, permissive) != nullptr) {
                    throw AdapterError("denied", "steps[" + std::to_string(i) + "]: tool '" + step_tool_name +
                                                     "' is excluded by default");
                }
                throw AdapterError("validation",
                                   "steps[" + std::to_string(i) + "]: unknown tool '" + step_tool_name + "'");
            }
            if (!step_tool->is_wire_method() || step_tool->batch_capability.empty()) {
                throw AdapterError("denied", "steps[" + std::to_string(i) + "]: tool '" + step_tool_name +
                                                 "' is not supported inside xo_batch");
            }
            if (step_tool->effect != "read")
                all_steps_read = false;
            if (policy.read_only && step_tool->effect != "read") {
                throw AdapterError("denied", "steps[" + std::to_string(i) + "]: tool '" + step_tool_name +
                                                 "' has effect '" + step_tool->effect + "'; use xo_execute");
            }
            const json step_args = st.contains("arguments") ? st["arguments"] : json::object();
            PreparedCall prepared_step = prepare(step_tool_name, step_args, policy);
            json wstep = {
                {"request", {{"method", prepared_step.method}, {"params", std::move(prepared_step.wire_params)}}},
            };
            if (st.contains("label") && st["label"].is_string())
                wstep["label"] = st["label"];
            wire_steps.push_back(std::move(wstep));
        }
        wire["steps"] = std::move(wire_steps);
        effective_read_only = dry_run && all_steps_read;
    }

    PreparedCall out;
    out.tool = tool;
    out.method = tool->method;
    out.wire_params = std::move(wire);
    out.is_read_only = effective_read_only;
    return out;
}

AdapterError ToolAdapter::map_rpc_error(const RpcError &e) {
    const std::string msg = e.what();
    switch (e.code()) {
    case err::InvalidParams:
    case err::InvalidRequest:
    case err::ParseError:
        return AdapterError("validation", msg);
    case err::NotReady:
        return AdapterError("not_ready", msg);
    case err::UnsupportedHeadless:
        return AdapterError("unsupported_headless", msg);
    case err::NoGameSession:
        return AdapterError("no_game_session", msg);
    case err::Timeout:
        if (msg == "cancelled")
            return AdapterError("cancelled", "request cancelled");
        return AdapterError("timeout", msg);
    default:
        return AdapterError("remote_error", msg);
    }
}

} // namespace xo::codemode
