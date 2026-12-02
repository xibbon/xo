// Maps JSON-RPC methods to handlers. Everything here runs on the main thread.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "xo_protocol.hpp"
#include "xo_server.hpp"

namespace xo {

/// A one-shot reply for one request. A handler can keep it and complete it on
/// a later frame (the equivalent of the Swift async handlers).
class Reply {
public:
    /// Receives the complete JSON-RPC response of a request that runs in the
    /// process (a batch step) instead of on a connection.
    using Sink = std::function<void(const json &response)>;

    Reply(XoServer *server, std::uint64_t connection, json id)
        : state_(std::make_shared<State>(State{server, connection, std::move(id), false, nullptr})) {}
    Reply(Sink sink, json id)
        : state_(std::make_shared<State>(State{nullptr, 0, std::move(id), false, std::move(sink)})) {}

    void ok(json result) const;
    void fail(int code, const std::string &message, json data = nullptr) const;
    bool done() const { return state_->done; }

private:
    struct State {
        XoServer *server;
        std::uint64_t connection;
        json id;
        bool done;
        Sink sink;
    };
    void deliver(json response) const;
    std::shared_ptr<State> state_;
};

struct RequestContext {
    const json &params;
    bool remote;
};

class Dispatcher {
public:
    using AsyncHandler = std::function<void(const RequestContext &, const Reply &)>;
    using SyncHandler = std::function<json(const RequestContext &)>;
    /// Called every frame until it returns true.
    using Poller = std::function<bool()>;

    void add_async(const std::string &method, AsyncHandler handler) { handlers_[method] = std::move(handler); }
    void add(const std::string &method, SyncHandler handler);

    /// Typed handler for an IDL method: `Result handler(const Params &)`.
    /// The params are decoded (and checked) before the call.
    template <class M, class F> void on(F handler) {
        add(M::name, [handler = std::move(handler)](const RequestContext &ctx) -> json {
            return json(handler(proto::decode<typename M::Params>(ctx.params)));
        });
    }

    /// Typed asynchronous handler: `void handler(const Params &, const Reply &)`.
    template <class M, class F> void on_async(F handler) {
        add_async(M::name, [handler = std::move(handler)](const RequestContext &ctx, const Reply &reply) {
            handler(proto::decode<typename M::Params>(ctx.params), reply);
        });
    }

    void dispatch(XoServer &server, const IncomingRequest &request);
    /// Runs a request in the process. The sink gets the response, maybe on a later frame.
    void dispatch_local(const std::string &method, const json &params, Reply::Sink sink);
    /// The number of requests from connections that can change the project.
    /// A batch uses it to see that another client changed the project while
    /// the batch ran. Read-only requests are not counted.
    std::uint64_t remote_change_count() const { return remote_changes_; }
    bool has_method(const std::string &method) const { return handlers_.count(method) != 0; }
    void add_poller(Poller poller) { pollers_.push_back(std::move(poller)); }
    /// A task that runs every frame, after the requests. A second call with
    /// the same name replaces the task, so registering again is safe.
    void set_ticker(const std::string &name, std::function<void()> ticker) { tickers_[name] = std::move(ticker); }

    /// A notification topic that clients can subscribe to.
    void add_topic(const std::string &topic);
    const std::vector<std::string> &topics() const { return topics_; }
    void tick();

    std::vector<std::string> methods() const;

private:
    std::map<std::string, AsyncHandler> handlers_;
    std::vector<Poller> pollers_;
    std::map<std::string, std::function<void()>> tickers_;
    std::vector<std::string> topics_;
    std::uint64_t remote_changes_ = 0;
};

} // namespace xo
