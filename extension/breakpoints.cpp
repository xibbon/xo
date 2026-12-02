#include "breakpoints.hpp"

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_settings.hpp>

#include "godot_util.hpp"

using namespace godot;

namespace xo::breakpoints {

namespace {

constexpr const char *kSection = "xo";
constexpr const char *kKey = "breakpoints";

Ref<EditorSettings> settings() { return EditorInterface::get_singleton()->get_editor_settings(); }

} // namespace

std::vector<Entry> load() {
    std::vector<Entry> out;
    Ref<EditorSettings> s = settings();
    if (s.is_null())
        return out;
    const Array list = s->get_project_metadata(kSection, kKey, Array());
    for (int64_t i = 0; i < list.size(); ++i) {
        const Array item = list[i];
        if (item.size() == 3)
            out.push_back({to_std(String(item[0])), static_cast<std::int64_t>(item[1]), static_cast<bool>(item[2])});
    }
    return out;
}

void save(const std::vector<Entry> &entries) {
    Array list;
    for (const auto &e : entries) {
        Array item;
        item.push_back(to_godot(e.path));
        item.push_back(e.line);
        item.push_back(e.enabled);
        list.push_back(item);
    }
    settings()->set_project_metadata(kSection, kKey, list);
}

PackedStringArray enabled_list() {
    PackedStringArray out;
    for (const auto &e : load()) {
        if (e.enabled)
            out.push_back(to_godot(e.path + ":" + std::to_string(e.line)));
    }
    return out;
}

} // namespace xo::breakpoints
