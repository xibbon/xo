#include "dispatcher.hpp"

#include <algorithm>
#include <exception>
#include <set>

namespace xo {

void Reply::deliver(json response) const {
    if (state_->sink)
        state_->sink(response);
    else if (!state_->id.is_null())
        state_->server->send(state_->connection, std::move(response));
}

void Reply::ok(json result) const {
    if (state_->done)
        return;
    state_->done = true;
    deliver(make_result(state_->id, strip_nulls(result)));
}

void Reply::fail(int code, const std::string &message, json data) const {
    if (state_->done)
        return;
    state_->done = true;
    deliver(make_error(state_->id, code, message, std::move(data)));
}

void Dispatcher::add(const std::string &method, SyncHandler handler) {
    handlers_[method] = [handler = std::move(handler)](const RequestContext &ctx, const Reply &reply) {
        reply.ok(handler(ctx));
    };
}

namespace {

/// True when a request cannot change the project, so a batch rollback can
/// ignore it. The methods without a batch capability are listed here.
bool is_read_only(const std::string &method) {
    static const std::set<std::string> read_only = {
        "ping", "hello", "info", "subscribe", "unsubscribe", "editorState", "editorScreenshot", "exportValidate",
        "exportProgress", "debugStack", "debugFrameVars", "debugConsole", "debugErrors", "gameConsole", "fileGet",
        "testLast"};
    if (read_only.count(method))
        return true;
    const proto::MethodInfo *info = proto::find_method(method);
    return info != nullptr && info->batch_capability != nullptr &&
           std::string(info->batch_capability) == "read_only";
}

void run_handler(const Dispatcher::AsyncHandler &handler, const RequestContext &ctx, const Reply &reply) {
    try {
        handler(ctx, reply);
    } catch (const RpcError &e) {
        reply.fail(e.code(), e.what(), e.data());
    } catch (const std::exception &e) {
        reply.fail(err::Internal, e.what());
    }
}

} // namespace

void Dispatcher::dispatch(XoServer &server, const IncomingRequest &request) {
    if (!is_read_only(request.method))
        ++remote_changes_;
    Reply reply(&server, request.connection, request.id);
    auto it = handlers_.find(request.method);
    if (it == handlers_.end()) {
        reply.fail(err::MethodNotFound, "unknown method '" + request.method + "'");
        return;
    }
    run_handler(it->second, RequestContext{request.params, request.remote}, reply);
}

void Dispatcher::dispatch_local(const std::string &method, const json &params, Reply::Sink sink) {
    Reply reply(std::move(sink), json(0));
    auto it = handlers_.find(method);
    if (it == handlers_.end()) {
        reply.fail(err::MethodNotFound, "unknown method '" + method + "'");
        return;
    }
    run_handler(it->second, RequestContext{params, false}, reply);
}

void Dispatcher::add_topic(const std::string &topic) {
    if (std::find(topics_.begin(), topics_.end(), topic) == topics_.end())
        topics_.push_back(topic);
}

void Dispatcher::tick() {
    for (auto &entry : tickers_) {
        try {
            entry.second();
        } catch (...) {
        }
    }
    // A poller can add pollers, so run a private copy of the list.
    std::vector<Poller> current;
    current.swap(pollers_);
    std::vector<Poller> pending;
    for (auto &poller : current) {
        bool finished = true;
        try {
            finished = poller();
        } catch (...) {
            finished = true;
        }
        if (!finished)
            pending.push_back(std::move(poller));
    }
    for (auto &poller : pollers_)
        pending.push_back(std::move(poller));
    pollers_.swap(pending);
}

std::vector<std::string> Dispatcher::methods() const {
    std::vector<std::string> out;
    out.reserve(handlers_.size() + 3);
    for (const auto &entry : handlers_)
        out.push_back(entry.first);
    out.push_back("hello");
    out.push_back("subscribe");
    out.push_back("unsubscribe");
    return out;
}

} // namespace xo
