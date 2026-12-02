#include "catalog.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

#include "xo_tool_catalog.hpp"

namespace xo::codemode {

namespace {

std::string ascii_lower(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

std::vector<std::string> tokenize(const std::string &s) {
    std::vector<std::string> tokens;
    std::string cur;
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            cur.push_back(static_cast<char>(std::tolower(c)));
        } else if (!cur.empty()) {
            tokens.push_back(std::move(cur));
            cur.clear();
        }
    }
    if (!cur.empty())
        tokens.push_back(std::move(cur));
    return tokens;
}

bool contains_ci(const std::string &haystack_lower, const std::string &needle_lower) {
    return !needle_lower.empty() && haystack_lower.find(needle_lower) != std::string::npos;
}

bool has_token(const std::vector<std::string> &tokens, const std::string &needle) {
    return std::find(tokens.begin(), tokens.end(), needle) != tokens.end();
}

json parse_required_json(const char *raw) {
    if (raw == nullptr || raw[0] == '\0')
        return json::object();
    json v = json::parse(raw, nullptr, false);
    return v.is_discarded() ? json::object() : v;
}

std::vector<std::string> parse_string_array(const char *raw) {
    std::vector<std::string> out;
    json v = parse_required_json(raw);
    if (v.is_array()) {
        for (const auto &el : v) {
            if (el.is_string())
                out.push_back(el.get<std::string>());
        }
    }
    return out;
}

std::unordered_map<std::string, std::string> parse_string_map(const char *raw) {
    std::unordered_map<std::string, std::string> out;
    json v = parse_required_json(raw);
    if (v.is_object()) {
        for (auto it = v.begin(); it != v.end(); ++it) {
            if (it.value().is_string())
                out[it.key()] = it.value().get<std::string>();
        }
    }
    return out;
}

json tool_summary(const ToolInfo &t) {
    return {
        {"name", t.name},
        {"namespace", t.namespace_name},
        {"effect", t.effect},
        {"description", t.description},
    };
}

} // namespace

int edit_distance_ci(const std::string &a, const std::string &b) {
    const std::string la = ascii_lower(a);
    const std::string lb = ascii_lower(b);
    const std::size_t n = la.size();
    const std::size_t m = lb.size();
    if (n == 0)
        return static_cast<int>(m);
    if (m == 0)
        return static_cast<int>(n);
    std::vector<int> prev(m + 1), cur(m + 1);
    for (std::size_t j = 0; j <= m; ++j)
        prev[j] = static_cast<int>(j);
    for (std::size_t i = 1; i <= n; ++i) {
        cur[0] = static_cast<int>(i);
        for (std::size_t j = 1; j <= m; ++j) {
            const int cost = (la[i - 1] == lb[j - 1]) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    return prev[m];
}

std::vector<std::string> nearest_matches(const std::string &needle, const std::vector<std::string> &candidates,
                                         int max_distance, std::size_t max_results) {
    std::vector<std::pair<int, std::string>> scored;
    const std::string lneedle = ascii_lower(needle);
    for (const auto &cand : candidates) {
        const std::string lcand = ascii_lower(cand);
        int d = edit_distance_ci(needle, cand);
        // Also allow substring matches in either direction for compound names like node_path -> path.
        if (d <= max_distance || (lneedle.size() >= 4 && contains_ci(lcand, lneedle)) ||
            (lcand.size() >= 4 && contains_ci(lneedle, lcand))) {
            scored.emplace_back(d, cand);
        }
    }
    std::sort(scored.begin(), scored.end(), [](const auto &lhs, const auto &rhs) {
        if (lhs.first != rhs.first)
            return lhs.first < rhs.first;
        return lhs.second < rhs.second;
    });
    std::vector<std::string> out;
    for (const auto &p : scored) {
        if (out.size() >= max_results)
            break;
        out.push_back(p.second);
    }
    return out;
}

Catalog::Catalog() : version_(catalog_data::kCatalogVersion) {
    namespaces_.reserve(catalog_data::kNamespaceCount);
    for (std::size_t i = 0; i < catalog_data::kNamespaceCount; ++i) {
        const auto &src = catalog_data::kNamespaces[i];
        NamespaceInfo ns;
        ns.name = src.name;
        ns.description = src.description;
        ns.instructions = src.instructions;
        namespace_index_[ns.name] = namespaces_.size();
        namespaces_.push_back(std::move(ns));
    }

    tools_.reserve(catalog_data::kToolCount);
    for (std::size_t i = 0; i < catalog_data::kToolCount; ++i) {
        const auto &src = catalog_data::kTools[i];
        ToolInfo t;
        t.name = src.name;
        t.method = src.method ? src.method : "";
        t.namespace_name = src.namespace_name;
        t.effect = src.effect;
        t.opt_in = src.opt_in ? src.opt_in : "";
        t.batch_capability = src.batch_capability ? src.batch_capability : "";
        t.description = src.description;
        t.input_schema = parse_required_json(src.input_schema_json);
        t.output_schema = parse_required_json(src.output_schema_json);
        t.defaults = parse_required_json(src.defaults_json);
        t.variant_fields = parse_string_array(src.variant_fields_json);
        t.variant_types = parse_string_map(src.variant_types_json);
        t.image_fields = parse_string_array(src.image_fields_json);
        t.cli_aliases = parse_string_array(src.cli_aliases_json);
        t.arg_names = parse_string_array(src.arg_names_json);
        t.has_is_nil = src.has_is_nil;
        t.is_eval = src.is_eval;
        tool_index_[t.name] = tools_.size();
        tools_.push_back(std::move(t));
    }
}

const Catalog &Catalog::shared() {
    static const Catalog instance;
    return instance;
}

bool Catalog::is_visible(const ToolInfo &tool, const AccessPolicy &policy) const {
    if (!tool.opt_in.empty()) {
        if (tool.opt_in == "allow_quit" && !policy.allow_quit)
            return false;
    }
    return true;
}

const ToolInfo *Catalog::find_tool(const std::string &name, const AccessPolicy &policy) const {
    auto it = tool_index_.find(name);
    if (it == tool_index_.end())
        return nullptr;
    const ToolInfo &t = tools_[it->second];
    return is_visible(t, policy) ? &t : nullptr;
}

const NamespaceInfo *Catalog::find_namespace(const std::string &name) const {
    auto it = namespace_index_.find(name);
    if (it == namespace_index_.end())
        return nullptr;
    return &namespaces_[it->second];
}

std::vector<std::string> Catalog::visible_tool_names(const AccessPolicy &policy) const {
    std::vector<std::string> out;
    out.reserve(tools_.size());
    for (const auto &t : tools_) {
        if (is_visible(t, policy))
            out.push_back(t.name);
    }
    return out;
}

json Catalog::search(const std::string &query, const std::optional<std::string> &namespace_filter,
                     const std::optional<std::string> &effect_filter, int limit, const AccessPolicy &policy) const {
    const int clamped_limit = std::max(1, std::min(50, limit));
    const std::string q_lower = ascii_lower(query);
    const std::vector<std::string> q_tokens = tokenize(query);
    const std::string ns_lower = namespace_filter ? ascii_lower(*namespace_filter) : "";
    const std::string eff_lower = effect_filter ? ascii_lower(*effect_filter) : "";

    struct Match {
        int score = 0;
        const ToolInfo *tool = nullptr;
    };
    std::vector<Match> matches;

    for (const auto &t : tools_) {
        if (!is_visible(t, policy))
            continue;
        if (!ns_lower.empty() && ascii_lower(t.namespace_name) != ns_lower)
            continue;
        if (!eff_lower.empty() && ascii_lower(t.effect) != eff_lower)
            continue;

        if (q_tokens.empty()) {
            matches.push_back({0, &t});
            continue;
        }

        const std::string name_lower = ascii_lower(t.name);
        const std::vector<std::string> name_tokens = tokenize(t.name);
        const std::string ns_name_lower = ascii_lower(t.namespace_name);
        const std::vector<std::string> ns_tokens = tokenize(t.namespace_name);
        const std::string desc_lower = ascii_lower(t.description);
        const std::vector<std::string> desc_tokens = tokenize(t.description);

        std::string alias_joined;
        std::vector<std::string> alias_tokens;
        for (const auto &a : t.cli_aliases) {
            if (!alias_joined.empty())
                alias_joined += ' ';
            alias_joined += ascii_lower(a);
            auto toks = tokenize(a);
            alias_tokens.insert(alias_tokens.end(), toks.begin(), toks.end());
        }

        std::string args_joined;
        std::vector<std::string> arg_tokens;
        for (const auto &a : t.arg_names) {
            if (!args_joined.empty())
                args_joined += ' ';
            args_joined += ascii_lower(a);
            auto toks = tokenize(a);
            arg_tokens.insert(arg_tokens.end(), toks.begin(), toks.end());
        }

        int score = 0;
        if (name_lower == q_lower || alias_joined == q_lower)
            score += 1000;
        else if (!q_lower.empty() && name_lower.rfind(q_lower, 0) == 0)
            score += 500;

        bool all_matched = true;
        for (const auto &tok : q_tokens) {
            int tok_score = 0;
            if (has_token(name_tokens, tok) || has_token(alias_tokens, tok))
                tok_score = std::max(tok_score, 100);
            else if (contains_ci(name_lower, tok) || contains_ci(alias_joined, tok))
                tok_score = std::max(tok_score, 50);

            if (has_token(ns_tokens, tok))
                tok_score = std::max(tok_score, 60);
            else if (contains_ci(ns_name_lower, tok))
                tok_score = std::max(tok_score, 30);

            if (has_token(desc_tokens, tok))
                tok_score = std::max(tok_score, 25);
            else if (contains_ci(desc_lower, tok))
                tok_score = std::max(tok_score, 15);

            if (has_token(arg_tokens, tok))
                tok_score = std::max(tok_score, 12);
            else if (contains_ci(args_joined, tok))
                tok_score = std::max(tok_score, 8);

            if (tok_score == 0) {
                all_matched = false;
                break;
            }
            score += tok_score;
        }
        if (all_matched)
            matches.push_back({score, &t});
    }

    std::sort(matches.begin(), matches.end(), [](const Match &a, const Match &b) {
        if (a.score != b.score)
            return a.score > b.score;
        return a.tool->name < b.tool->name;
    });

    json arr = json::array();
    const std::size_t n = std::min(matches.size(), static_cast<std::size_t>(clamped_limit));
    for (std::size_t i = 0; i < n; ++i)
        arr.push_back(tool_summary(*matches[i].tool));

    return {
        {"catalog_version", version_},
        {"total_matches", static_cast<std::int64_t>(matches.size())},
        {"tools", std::move(arr)},
    };
}

json Catalog::describe_tools(const std::vector<std::string> &names, const AccessPolicy &policy) const {
    const std::vector<std::string> all_names = visible_tool_names(policy);
    json results = json::array();
    for (const auto &name : names) {
        const ToolInfo *t = find_tool(name, policy);
        if (t == nullptr) {
            json err_entry = {
                {"name", name},
                {"error", "Unknown tool '" + name + "'"},
            };
            auto sugg = nearest_matches(name, all_names, 4, 3);
            if (!sugg.empty())
                err_entry["suggestions"] = sugg;
            results.push_back(std::move(err_entry));
            continue;
        }
        json entry = {
            {"name", t->name},
            {"namespace", t->namespace_name},
            {"effect", t->effect},
            {"batch_capability", t->batch_capability.empty() ? json(nullptr) : json(t->batch_capability)},
            {"description", t->description},
            {"input_schema", t->input_schema},
            {"output_schema", t->output_schema},
            {"variant_fields", t->variant_fields},
            {"variant_types", t->variant_types},
            {"cli_aliases", t->cli_aliases},
        };
        results.push_back(std::move(entry));
    }
    return {
        {"catalog_version", version_},
        {"tools", std::move(results)},
    };
}

json Catalog::describe_namespace(const std::string &name, const AccessPolicy &policy) const {
    const NamespaceInfo *ns = find_namespace(name);
    if (ns == nullptr) {
        std::vector<std::string> ns_names;
        ns_names.reserve(namespaces_.size());
        for (const auto &n : namespaces_)
            ns_names.push_back(n.name);
        json out = {
            {"catalog_version", version_},
            {"namespace", name},
            {"error", "Unknown namespace '" + name + "'"},
        };
        auto sugg = nearest_matches(name, ns_names, 4, 3);
        if (!sugg.empty())
            out["suggestions"] = sugg;
        return out;
    }
    json tools_arr = json::array();
    for (const auto &t : tools_) {
        if (t.namespace_name == ns->name && is_visible(t, policy)) {
            tools_arr.push_back({
                {"name", t.name},
                {"effect", t.effect},
                {"description", t.description},
            });
        }
    }
    return {
        {"catalog_version", version_},
        {"namespace", ns->name},
        {"description", ns->description},
        {"instructions", ns->instructions},
        {"tools", std::move(tools_arr)},
    };
}

json Catalog::list_namespaces(const AccessPolicy &policy) const {
    std::unordered_map<std::string, std::int64_t> counts;
    for (const auto &t : tools_) {
        if (is_visible(t, policy))
            counts[t.namespace_name]++;
    }
    json arr = json::array();
    for (const auto &ns : namespaces_) {
        arr.push_back({
            {"name", ns.name},
            {"description", ns.description},
            {"tool_count", counts[ns.name]},
        });
    }
    return {
        {"catalog_version", version_},
        {"namespaces", std::move(arr)},
    };
}

json Catalog::all_tool_summaries(const AccessPolicy &policy) const {
    json arr = json::array();
    for (const auto &t : tools_) {
        if (is_visible(t, policy))
            arr.push_back(tool_summary(t));
    }
    return arr;
}

} // namespace xo::codemode
