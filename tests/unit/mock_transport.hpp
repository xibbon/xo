// Shared mock RpcTransport for unit tests exercising JsRuntime and skill examples.
#pragma once

#include "instance_session.hpp"
#include "tool_adapter.hpp"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace xo::test {

class MockTransport : public xo::codemode::RpcTransport {
public:
    struct CallRecord {
        std::string method;
        xo::json params;
        bool read_only = false;
    };

    std::function<xo::json(const std::string &, const xo::json &, bool)> handler;
    std::vector<CallRecord> calls;

    xo::json call(const std::string &method, const xo::json &params, const std::optional<std::string> & /*app_override*/,
                  bool read_only, int /*timeout_ms*/, const std::atomic<bool> *cancel) override {
        if (cancel != nullptr && cancel->load())
            throw xo::codemode::AdapterError("cancelled", "request cancelled");
        calls.push_back({method, params, read_only});
        if (handler)
            return handler(method, params, read_only);
        return xo::json::object();
    }

    xo::json list_instances() override {
        return {
            {"instances",
             xo::json::array({{{"name", "godot-1"},
                               {"project_path", "/tmp/demo"},
                               {"transport", "unix"},
                               {"pid", 1234},
                               {"default", true}}})},
            {"default_instance", "godot-1"},
        };
    }
};

} // namespace xo::test
