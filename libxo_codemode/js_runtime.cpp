#include "js_runtime.hpp"

#include <quickjs.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <utility>

#include "paths.hpp"

namespace xo::codemode {

namespace {

using Clock = std::chrono::steady_clock;

struct ExecState {
    RpcTransport *transport = nullptr;
    const Catalog *catalog = nullptr;
    const ToolAdapter *adapter = nullptr;
    JsExecOptions opts;
    ImageRegistry images;
    JsExecResult result;
    std::size_t text_bytes_used = 0;
    bool text_called = false;
    Clock::time_point deadline;
    bool timed_out = false;
    bool cancelled = false;
    void *root_promise_ptr = nullptr;
    struct UnhandledRejection {
        JSValue promise;
        std::string message;
    };
    std::vector<UnhandledRejection> unhandled_rejections;

    int remaining_ms() const {
        const auto now = Clock::now();
        if (now >= deadline)
            return 0;
        return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
    }

    void append_text(const std::string &chunk) {
        if (result.truncated_text)
            return;
        if (text_bytes_used + chunk.size() > opts.max_text_bytes) {
            const std::size_t avail =
                text_bytes_used < opts.max_text_bytes ? (opts.max_text_bytes - text_bytes_used) : 0;
            if (avail > 0) {
                // Trim at UTF-8 character boundary.
                std::size_t cut = avail;
                while (cut > 0 && (static_cast<unsigned char>(chunk[cut]) & 0xC0) == 0x80)
                    --cut;
                if (cut > 0)
                    result.text_blocks.push_back(chunk.substr(0, cut));
            }
            result.text_blocks.push_back("[output truncated at " + std::to_string(opts.max_text_bytes) + " bytes]");
            text_bytes_used = opts.max_text_bytes;
            result.truncated_text = true;
            return;
        }
        result.text_blocks.push_back(chunk);
        text_bytes_used += chunk.size();
    }
};

int qjs_interrupt_handler(JSContext *, void *opaque) {
    auto *st = static_cast<ExecState *>(opaque);
    if (st->opts.cancel != nullptr && st->opts.cancel->load()) {
        st->cancelled = true;
        return 1;
    }
    if (Clock::now() >= st->deadline) {
        st->timed_out = true;
        return 1;
    }
    return 0;
}

std::string safe_dump(const json &j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

/// Replaces invalid UTF-8 sequences and CESU-8 lone surrogates (ED A0..BF 80..BF)
/// with U+FFFD so downstream JSON serialization never throws.
std::string sanitize_utf8(const char *ptr, std::size_t len) {
    static const char kRepl[] = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(len);
    std::size_t i = 0;
    while (i < len) {
        const unsigned char b0 = static_cast<unsigned char>(ptr[i]);
        if (b0 < 0x80) {
            out.push_back(static_cast<char>(b0));
            ++i;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < len) {
            const unsigned char b1 = static_cast<unsigned char>(ptr[i + 1]);
            if (b0 >= 0xC2 && (b1 & 0xC0) == 0x80) {
                out.append(ptr + i, 2);
                i += 2;
            } else {
                out.append(kRepl, 3);
                ++i;
            }
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < len) {
            const unsigned char b1 = static_cast<unsigned char>(ptr[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(ptr[i + 2]);
            const bool valid_cont = ((b1 & 0xC0) == 0x80) && ((b2 & 0xC0) == 0x80);
            const bool overlong = (b0 == 0xE0 && b1 < 0xA0);
            const bool surrogate = (b0 == 0xED && b1 >= 0xA0);
            if (valid_cont && !overlong && !surrogate) {
                out.append(ptr + i, 3);
                i += 3;
            } else {
                out.append(kRepl, 3);
                // Consume the full 3-byte CESU-8 surrogate if present.
                i += (valid_cont && surrogate) ? 3 : 1;
            }
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < len) {
            const unsigned char b1 = static_cast<unsigned char>(ptr[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(ptr[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(ptr[i + 3]);
            const bool valid_cont = ((b1 & 0xC0) == 0x80) && ((b2 & 0xC0) == 0x80) && ((b3 & 0xC0) == 0x80);
            const bool overlong = (b0 == 0xF0 && b1 < 0x90);
            const bool too_high = (b0 > 0xF4 || (b0 == 0xF4 && b1 > 0x8F));
            if (valid_cont && !overlong && !too_high) {
                out.append(ptr + i, 4);
                i += 4;
            } else {
                out.append(kRepl, 3);
                ++i;
            }
        } else {
            out.append(kRepl, 3);
            ++i;
        }
    }
    return out;
}

std::string js_string_to_std(JSContext *ctx, JSValueConst val) {
    std::size_t len = 0;
    const char *ptr = JS_ToCStringLen(ctx, &len, val);
    if (ptr == nullptr)
        return {};
    std::string out = sanitize_utf8(ptr, len);
    JS_FreeCString(ctx, ptr);
    return out;
}

std::string format_js_reason(JSContext *ctx, JSValueConst reason) {
    if (JS_IsObject(reason)) {
        JSValue msg_val = JS_GetPropertyStr(ctx, reason, "message");
        std::string out;
        if (JS_IsString(msg_val))
            out = js_string_to_std(ctx, msg_val);
        else
            out = js_string_to_std(ctx, reason);
        JS_FreeValue(ctx, msg_val);
        return out;
    }
    return js_string_to_std(ctx, reason);
}

void promise_rejection_tracker(JSContext *ctx, JSValueConst promise, JSValueConst reason, bool is_handled,
                               void *opaque) {
    auto *st = static_cast<ExecState *>(opaque);
    void *ptr = JS_VALUE_GET_PTR(promise);
    if (is_handled) {
        for (auto it = st->unhandled_rejections.begin(); it != st->unhandled_rejections.end();) {
            if (JS_VALUE_GET_PTR(it->promise) == ptr) {
                JS_FreeValue(ctx, it->promise);
                it = st->unhandled_rejections.erase(it);
            } else {
                ++it;
            }
        }
        return;
    }
    try {
        std::string msg = format_js_reason(ctx, reason);
        if (msg.empty())
            msg = "unhandled promise rejection";
        // Retain a reference so QuickJS cannot free and reuse this promise's
        // address for a later promise before we inspect unhandled_rejections.
        st->unhandled_rejections.push_back({JS_DupValue(ctx, promise), std::move(msg)});
    } catch (...) {
    }
}

std::string format_js_exception(JSContext *ctx) {
    JSValue exc = JS_GetException(ctx);
    std::string msg = js_string_to_std(ctx, exc);
    if (JS_IsObject(exc)) {
        JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
        if (!JS_IsUndefined(stack) && !JS_IsNull(stack)) {
            const std::string st = js_string_to_std(ctx, stack);
            if (!st.empty() && st.find(msg) == std::string::npos) {
                // Keep concise message first; stack only if helpful and not prefixed error.
                if (msg.find(": ") == std::string::npos)
                    msg += "\n" + st;
            }
        }
        JS_FreeValue(ctx, stack);
    }
    JS_FreeValue(ctx, exc);
    return msg;
}

bool js_to_json(JSContext *ctx, JSValueConst val, json &out, std::string &error, int depth = 0) {
    if (depth > 64) {
        error = "value nesting exceeds maximum depth (64)";
        return false;
    }
    if (JS_IsUndefined(val) || JS_IsNull(val)) {
        out = nullptr;
        return true;
    }
    if (JS_IsBool(val)) {
        out = (JS_ToBool(ctx, val) != 0);
        return true;
    }
    if (JS_IsNumber(val)) {
        if (JS_VALUE_GET_TAG(val) == JS_TAG_INT) {
            int32_t i = 0;
            JS_ToInt32(ctx, &i, val);
            out = static_cast<std::int64_t>(i);
            return true;
        }
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, val) != 0) {
            error = "cannot convert number";
            return false;
        }
        if (!std::isfinite(d)) {
            error = "non-finite number (NaN or Infinity) is not allowed";
            return false;
        }
        if (d != 0.0 && std::trunc(d) == d && d >= -9007199254740992.0 && d <= 9007199254740992.0) {
            out = static_cast<std::int64_t>(d);
        } else {
            out = d;
        }
        return true;
    }
    if (JS_IsString(val)) {
        out = js_string_to_std(ctx, val);
        return true;
    }
    if (JS_IsArray(val)) {
        JSValue len_val = JS_GetPropertyStr(ctx, val, "length");
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, len_val);
        JS_FreeValue(ctx, len_val);
        out = json::array();
        for (uint32_t i = 0; i < len; ++i) {
            JSValue elem = JS_GetPropertyUint32(ctx, val, i);
            json j_elem;
            const bool ok = js_to_json(ctx, elem, j_elem, error, depth + 1);
            JS_FreeValue(ctx, elem);
            if (!ok)
                return false;
            out.push_back(std::move(j_elem));
        }
        return true;
    }
    if (JS_IsFunction(ctx, val)) {
        error = "functions cannot be passed as JSON data";
        return false;
    }
    if (JS_IsObject(val)) {
        JSPropertyEnum *tab = nullptr;
        uint32_t count = 0;
        if (JS_GetOwnPropertyNames(ctx, &tab, &count, val, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
            error = "failed to enumerate object properties";
            return false;
        }
        out = json::object();
        bool ok = true;
        for (uint32_t i = 0; i < count; ++i) {
            JSValue prop = JS_GetProperty(ctx, val, tab[i].atom);
            if (!JS_IsUndefined(prop)) {
                const char *key = JS_AtomToCString(ctx, tab[i].atom);
                json j_prop;
                if (key == nullptr) {
                    error = "failed to read property name";
                    ok = false;
                } else {
                    ok = js_to_json(ctx, prop, j_prop, error, depth + 1);
                    if (ok)
                        out[sanitize_utf8(key, std::strlen(key))] = std::move(j_prop);
                    JS_FreeCString(ctx, key);
                }
            }
            JS_FreeValue(ctx, prop);
            if (!ok)
                break;
        }
        JS_FreePropertyEnum(ctx, tab, count);
        return ok;
    }
    error = "unsupported JavaScript value type";
    return false;
}

JSValue json_to_js(JSContext *ctx, const json &j) {
    if (j.is_null())
        return JS_NULL;
    if (j.is_boolean())
        return JS_NewBool(ctx, j.get<bool>() ? 1 : 0);
    if (j.is_number_integer())
        return JS_NewInt64(ctx, j.get<std::int64_t>());
    if (j.is_number_unsigned()) {
        const auto u = j.get<std::uint64_t>();
        if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return JS_NewInt64(ctx, static_cast<std::int64_t>(u));
        return JS_NewFloat64(ctx, static_cast<double>(u));
    }
    if (j.is_number_float())
        return JS_NewFloat64(ctx, j.get<double>());
    if (j.is_string()) {
        const auto &s = j.get_ref<const std::string &>();
        return JS_NewStringLen(ctx, s.data(), s.size());
    }
    if (j.is_array()) {
        JSValue arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        for (std::size_t i = 0; i < j.size(); ++i) {
            JSValue el = json_to_js(ctx, j[i]);
            if (JS_IsException(el)) {
                JS_FreeValue(ctx, arr);
                return el;
            }
            JS_DefinePropertyValueUint32(ctx, arr, static_cast<uint32_t>(i), el, JS_PROP_C_W_E);
        }
        return arr;
    }
    if (j.is_object()) {
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj))
            return obj;
        for (auto it = j.begin(); it != j.end(); ++it) {
            JSValue v = json_to_js(ctx, it.value());
            if (JS_IsException(v)) {
                JS_FreeValue(ctx, obj);
                return v;
            }
            JS_DefinePropertyValueStr(ctx, obj, it.key().c_str(), v, JS_PROP_C_W_E);
        }
        return obj;
    }
    return JS_UNDEFINED;
}

JSValue make_resolved_promise(JSContext *ctx, JSValue value) {
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, value);
        return promise;
    }
    JSValue ret = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, &value);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, value);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

JSValue make_rejected_promise(JSContext *ctx, const std::string &message) {
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise))
        return promise;
    JSValue err_obj = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, err_obj, "message", JS_NewStringLen(ctx, message.data(), message.size()));
    JSValue ret = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, &err_obj);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, err_obj);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

json run_client_helper(ExecState &st, const PreparedCall &prep, int /*rem_ms*/) {
    const std::string &name = prep.tool->name;
    if (name == "xo_list_instances") {
        return st.transport->list_instances();
    }
    throw AdapterError("remote_error", "unimplemented client helper: " + name);
}

// Native trampoline for tools.xo_* functions.
JSValue js_call_tool(JSContext *ctx, JSValueConst /*this_val*/, int argc, JSValueConst *argv, int /*magic*/,
                     JSValue *func_data) {
    try {
        auto *st = static_cast<ExecState *>(JS_GetContextOpaque(ctx));
        const std::string tool_name = js_string_to_std(ctx, func_data[0]);

        if (st->opts.cancel != nullptr && st->opts.cancel->load()) {
            st->cancelled = true;
            return make_rejected_promise(ctx, "cancelled: request cancelled");
        }
        const int rem_ms = st->remaining_ms();
        if (rem_ms <= 0) {
            st->timed_out = true;
            return make_rejected_promise(ctx, "timeout: script execution exceeded timeout");
        }

        json raw_args = json::object();
        if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
            std::string conv_err;
            if (!js_to_json(ctx, argv[0], raw_args, conv_err)) {
                return make_rejected_promise(ctx, "validation: invalid arguments for " + tool_name + ": " + conv_err);
            }
        }

        const PreparedCall prep = st->adapter->prepare(tool_name, raw_args, st->opts.policy);
        json reply;
        if (prep.tool->is_wire_method()) {
            reply = st->transport->call(prep.method, prep.wire_params, st->opts.app, prep.is_read_only, rem_ms,
                                        st->opts.cancel);
        } else {
            reply = run_client_helper(*st, prep, rem_ms);
        }
        st->images.extract_from_result(*prep.tool, reply);
        JSValue js_reply = json_to_js(ctx, reply);
        if (JS_IsException(js_reply))
            return JS_EXCEPTION;
        return make_resolved_promise(ctx, js_reply);
    } catch (const AdapterError &e) {
        auto *st = static_cast<ExecState *>(JS_GetContextOpaque(ctx));
        if (st != nullptr && e.prefix() == "cancelled")
            st->cancelled = true;
        return make_rejected_promise(ctx, e.prefixed());
    } catch (const RpcError &e) {
        return make_rejected_promise(ctx, ToolAdapter::map_rpc_error(e).prefixed());
    } catch (const std::exception &e) {
        return make_rejected_promise(ctx, std::string("remote_error: ") + e.what());
    } catch (...) {
        return make_rejected_promise(ctx, "remote_error: unknown native exception");
    }
}

JSValue js_search_tools(JSContext *ctx, JSValueConst /*this_val*/, int argc, JSValueConst *argv) {
    try {
        auto *st = static_cast<ExecState *>(JS_GetContextOpaque(ctx));
        std::string query;
        if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
            if (!JS_IsString(argv[0]))
                return make_rejected_promise(ctx, "validation: searchTools query must be a string");
            query = js_string_to_std(ctx, argv[0]);
        }
        std::optional<std::string> ns_filter;
        std::optional<std::string> eff_filter;
        int limit = 15;
        if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
            json opts;
            std::string err;
            if (!js_to_json(ctx, argv[1], opts, err) || !opts.is_object())
                return make_rejected_promise(ctx, "validation: searchTools options must be an object");
            if (opts.contains("namespace") && opts["namespace"].is_string())
                ns_filter = opts["namespace"].get<std::string>();
            if (opts.contains("effect") && opts["effect"].is_string())
                eff_filter = opts["effect"].get<std::string>();
            if (opts.contains("limit") && opts["limit"].is_number_integer())
                limit = opts["limit"].get<int>();
        }
        json res = st->catalog->search(query, ns_filter, eff_filter, limit, st->opts.policy);
        JSValue js_res = json_to_js(ctx, res);
        if (JS_IsException(js_res))
            return JS_EXCEPTION;
        return make_resolved_promise(ctx, js_res);
    } catch (const std::exception &e) {
        return make_rejected_promise(ctx, std::string("remote_error: ") + e.what());
    } catch (...) {
        return make_rejected_promise(ctx, "remote_error: unknown native exception");
    }
}

JSValue js_describe_tool(JSContext *ctx, JSValueConst /*this_val*/, int argc, JSValueConst *argv) {
    try {
        auto *st = static_cast<ExecState *>(JS_GetContextOpaque(ctx));
        if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0]))
            return make_rejected_promise(ctx, "validation: describeTool requires a tool name or array of names");
        bool single = false;
        std::vector<std::string> names;
        if (JS_IsString(argv[0])) {
            single = true;
            names.push_back(js_string_to_std(ctx, argv[0]));
        } else if (JS_IsArray(argv[0])) {
            json arr;
            std::string err;
            if (!js_to_json(ctx, argv[0], arr, err) || !arr.is_array())
                return make_rejected_promise(ctx, "validation: describeTool array is invalid");
            for (const auto &el : arr) {
                if (!el.is_string())
                    return make_rejected_promise(ctx, "validation: describeTool names must be strings");
                names.push_back(el.get<std::string>());
            }
        } else {
            return make_rejected_promise(ctx, "validation: describeTool requires a string or array of strings");
        }
        if (names.empty() || names.size() > 10)
            return make_rejected_promise(ctx, "validation: describeTool accepts between 1 and 10 tool names");
        json res = st->catalog->describe_tools(names, st->opts.policy);
        JSValue js_res = json_to_js(ctx, single ? res["tools"][0] : res["tools"]);
        if (JS_IsException(js_res))
            return JS_EXCEPTION;
        return make_resolved_promise(ctx, js_res);
    } catch (const std::exception &e) {
        return make_rejected_promise(ctx, std::string("remote_error: ") + e.what());
    } catch (...) {
        return make_rejected_promise(ctx, "remote_error: unknown native exception");
    }
}

JSValue js_describe_namespace(JSContext *ctx, JSValueConst /*this_val*/, int argc, JSValueConst *argv) {
    try {
        auto *st = static_cast<ExecState *>(JS_GetContextOpaque(ctx));
        if (argc < 1 || !JS_IsString(argv[0]))
            return make_rejected_promise(ctx, "validation: describeNamespace requires a namespace string");
        const std::string ns = js_string_to_std(ctx, argv[0]);
        json res = st->catalog->describe_namespace(ns, st->opts.policy);
        JSValue js_res = json_to_js(ctx, res);
        if (JS_IsException(js_res))
            return JS_EXCEPTION;
        return make_resolved_promise(ctx, js_res);
    } catch (const std::exception &e) {
        return make_rejected_promise(ctx, std::string("remote_error: ") + e.what());
    } catch (...) {
        return make_rejected_promise(ctx, "remote_error: unknown native exception");
    }
}

JSValue js_text(JSContext *ctx, JSValueConst /*this_val*/, int argc, JSValueConst *argv) {
    try {
        auto *st = static_cast<ExecState *>(JS_GetContextOpaque(ctx));
        st->text_called = true;
        std::string line;
        for (int i = 0; i < argc; ++i) {
            if (i > 0)
                line += ' ';
            if (JS_IsString(argv[i])) {
                line += js_string_to_std(ctx, argv[i]);
            } else if (JS_IsUndefined(argv[i])) {
                line += "undefined";
            } else if (JS_IsError(argv[i])) {
                std::string formatted = js_string_to_std(ctx, argv[i]);
                JSValue stack = JS_GetPropertyStr(ctx, argv[i], "stack");
                if (JS_IsString(stack)) {
                    std::string st_str = js_string_to_std(ctx, stack);
                    while (!st_str.empty() && (st_str.back() == '\n' || st_str.back() == '\r'))
                        st_str.pop_back();
                    if (!st_str.empty()) {
                        if (st_str.rfind(formatted, 0) == 0)
                            formatted = std::move(st_str);
                        else
                            formatted += "\n" + st_str;
                    }
                }
                JS_FreeValue(ctx, stack);
                line += formatted;
            } else {
                json j;
                std::string err;
                if (js_to_json(ctx, argv[i], j, err)) {
                    json redacted = st->images.redact_for_text(j);
                    line += safe_dump(redacted);
                } else {
                    line += js_string_to_std(ctx, argv[i]);
                }
            }
        }
        st->append_text(line);
        return JS_UNDEFINED;
    } catch (const std::exception &e) {
        return JS_ThrowInternalError(ctx, "text() failed: %s", e.what());
    } catch (...) {
        return JS_ThrowInternalError(ctx, "text() failed");
    }
}

JSValue js_image(JSContext *ctx, JSValueConst /*this_val*/, int argc, JSValueConst *argv) {
    try {
        auto *st = static_cast<ExecState *>(JS_GetContextOpaque(ctx));
        if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0]))
            return JS_ThrowTypeError(ctx, "validation: image() requires a screenshot or image handle");
        json j;
        std::string err;
        if (!js_to_json(ctx, argv[0], j, err))
            return JS_ThrowTypeError(ctx, "validation: image() argument error: %s", err.c_str());
        std::vector<ImageEntry> found;
        if (!st->images.collect_images(j, found, err))
            return JS_ThrowTypeError(ctx, "validation: %s", err.c_str());
        for (auto &entry : found) {
            if (st->result.images.size() >= st->opts.max_images) {
                st->result.truncated_images = true;
                break;
            }
            st->result.images.push_back(std::move(entry));
        }
        return JS_UNDEFINED;
    } catch (const std::exception &e) {
        return JS_ThrowInternalError(ctx, "image() failed: %s", e.what());
    } catch (...) {
        return JS_ThrowInternalError(ctx, "image() failed");
    }
}

JSValue js_temp_path(JSContext *ctx, JSValueConst /*this_val*/, int argc, JSValueConst *argv) {
    try {
        std::error_code ec;
        std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
        if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
            if (!JS_IsString(argv[0]))
                return JS_ThrowTypeError(ctx, "validation: tempPath(filename) requires a string");
            dir /= xo::u8path(js_string_to_std(ctx, argv[0]));
        }
        std::string out = xo::path_string(dir);
        std::replace(out.begin(), out.end(), '\\', '/');
        return JS_NewStringLen(ctx, out.data(), out.size());
    } catch (const std::exception &e) {
        return JS_ThrowInternalError(ctx, "tempPath() failed: %s", e.what());
    } catch (...) {
        return JS_ThrowInternalError(ctx, "tempPath() failed");
    }
}

void freeze_global_property(JSContext *ctx, const char *prop_name) {
    const std::string expr = std::string("Object.freeze(globalThis.") + prop_name + ");";
    JSValue r = JS_Eval(ctx, expr.c_str(), expr.size(), "<init>", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(ctx, r);
}

} // namespace

JsRuntime::JsRuntime(RpcTransport &transport, const Catalog &catalog)
    : transport_(transport), catalog_(catalog), adapter_(catalog) {}

JsExecResult JsRuntime::execute(const std::string &code, const JsExecOptions &opts) {
    ExecState state;
    state.transport = &transport_;
    state.catalog = &catalog_;
    state.adapter = &adapter_;
    state.opts = opts;
    state.deadline = Clock::now() + std::chrono::milliseconds(std::max(1, opts.timeout_ms));

    JSRuntime *rt = JS_NewRuntime();
    if (rt == nullptr) {
        state.result.is_error = true;
        state.result.error_message = "remote_error: failed to allocate QuickJS runtime";
        return state.result;
    }
    JS_SetMemoryLimit(rt, opts.memory_limit_bytes);
    JS_SetMaxStackSize(rt, opts.stack_limit_bytes);
    JS_SetInterruptHandler(rt, qjs_interrupt_handler, &state);
    JS_SetHostPromiseRejectionTracker(rt, promise_rejection_tracker, &state);

    JSContext *ctx = JS_NewContext(rt);
    if (ctx == nullptr) {
        JS_FreeRuntime(rt);
        state.result.is_error = true;
        state.result.error_message = "remote_error: failed to allocate QuickJS context";
        return state.result;
    }
    JS_SetContextOpaque(ctx, &state);

    JSValue global = JS_GetGlobalObject(ctx);

    // 1. tools object with every visible tool (plus opt-in gated tools if allowed).
    JSValue tools_obj = JS_NewObject(ctx);
    for (const auto &t : catalog_.tools()) {
        if (!catalog_.is_visible(t, opts.policy))
            continue;
        JSValue name_val = JS_NewStringLen(ctx, t.name.data(), t.name.size());
        if (JS_IsException(name_val))
            break;
        JSValue fn = JS_NewCFunctionData(ctx, js_call_tool, 1, 0, 1, &name_val);
        JS_FreeValue(ctx, name_val);
        if (JS_IsException(fn))
            break;
        JS_DefinePropertyValueStr(ctx, tools_obj, t.name.c_str(), fn, JS_PROP_ENUMERABLE);
    }
    JS_SetPropertyStr(ctx, global, "tools", tools_obj);
    freeze_global_property(ctx, "tools");

    // 2. ALL_TOOLS frozen summary array.
    JSValue all_tools_val = json_to_js(ctx, catalog_.all_tool_summaries(opts.policy));
    if (JS_IsException(all_tools_val)) {
        JS_FreeValue(ctx, global);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
        state.result.is_error = true;
        state.result.error_message = "remote_error: JavaScript memory limit exceeded during initialization";
        return state.result;
    }
    JS_SetPropertyStr(ctx, global, "ALL_TOOLS", all_tools_val);
    freeze_global_property(ctx, "ALL_TOOLS");

    // 3. Discovery & output helpers.
    JS_SetPropertyStr(ctx, global, "searchTools", JS_NewCFunction(ctx, js_search_tools, "searchTools", 2));
    JS_SetPropertyStr(ctx, global, "describeTool", JS_NewCFunction(ctx, js_describe_tool, "describeTool", 1));
    JS_SetPropertyStr(ctx, global, "describeNamespace",
                      JS_NewCFunction(ctx, js_describe_namespace, "describeNamespace", 1));
    JS_SetPropertyStr(ctx, global, "text", JS_NewCFunction(ctx, js_text, "text", 1));
    JS_SetPropertyStr(ctx, global, "image", JS_NewCFunction(ctx, js_image, "image", 1));
    JS_SetPropertyStr(ctx, global, "tempPath", JS_NewCFunction(ctx, js_temp_path, "tempPath", 1));

    // console.log / info / warn / error alias text().
    JSValue console_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console_obj, "log", JS_NewCFunction(ctx, js_text, "log", 1));
    JS_SetPropertyStr(ctx, console_obj, "info", JS_NewCFunction(ctx, js_text, "info", 1));
    JS_SetPropertyStr(ctx, console_obj, "warn", JS_NewCFunction(ctx, js_text, "warn", 1));
    JS_SetPropertyStr(ctx, console_obj, "error", JS_NewCFunction(ctx, js_text, "error", 1));
    JS_SetPropertyStr(ctx, global, "console", console_obj);

    JS_FreeValue(ctx, global);

    // Wrap user code in an async IIFE so top-level `await` and `return` work naturally.
    const std::string wrapped = "(async () => {\n" + code + "\n})()";
    JSValue promise = JS_Eval(ctx, wrapped.c_str(), wrapped.size(), "<xo-script>", JS_EVAL_TYPE_GLOBAL);

    if (JS_IsException(promise)) {
        state.result.is_error = true;
        if (state.cancelled) {
            state.result.error_message = "cancelled: script execution cancelled";
        } else if (state.timed_out) {
            state.result.error_message =
                "timeout: script exceeded " + std::to_string(opts.timeout_ms) + " ms timeout";
        } else {
            state.result.error_message = format_js_exception(ctx);
        }
    } else {
        state.root_promise_ptr = JS_VALUE_GET_PTR(promise);
        // Drain pending Promise microtasks until settled or interrupted.
        JSContext *job_ctx = nullptr;
        int job_rc = 0;
        while ((job_rc = JS_ExecutePendingJob(rt, &job_ctx)) > 0) {
            if (state.cancelled || state.timed_out)
                break;
        }
        if (job_rc < 0) {
            // Unhandled job error.
            state.result.is_error = true;
            state.result.error_message = format_js_exception(job_ctx ? job_ctx : ctx);
        }

        const JSPromiseStateEnum pstate = JS_PromiseState(ctx, promise);
        if (state.cancelled) {
            state.result.is_error = true;
            state.result.error_message = "cancelled: script execution cancelled";
        } else if (state.timed_out) {
            state.result.is_error = true;
            state.result.error_message =
                "timeout: script exceeded " + std::to_string(opts.timeout_ms) + " ms timeout";
        } else if (pstate == JS_PROMISE_REJECTED) {
            JSValue reason = JS_PromiseResult(ctx, promise);
            state.result.is_error = true;
            state.result.error_message = format_js_reason(ctx, reason);
            JS_FreeValue(ctx, reason);
        } else if (pstate == JS_PROMISE_FULFILLED) {
            JSValue res = JS_PromiseResult(ctx, promise);
            if (!JS_IsUndefined(res)) {
                json j_ret;
                std::string conv_err;
                if (js_to_json(ctx, res, j_ret, conv_err)) {
                    json redacted = state.images.redact_for_text(j_ret);
                    state.result.return_value = redacted;
                    state.result.has_return_value = true;
                    if (!state.text_called) {
                        if (redacted.is_string())
                            state.append_text(redacted.get<std::string>());
                        else
                            state.append_text(safe_dump(redacted));
                    }
                } else if (!state.text_called) {
                    state.append_text(js_string_to_std(ctx, res));
                }
            }
            JS_FreeValue(ctx, res);
            // Catch fire-and-forget promises (e.g. `tools.xo_scene_save({}); return "ok"`)
            // whose rejection had no .catch() handler.
            for (const auto &entry : state.unhandled_rejections) {
                if (JS_VALUE_GET_PTR(entry.promise) != state.root_promise_ptr) {
                    state.result.is_error = true;
                    state.result.error_message = entry.message;
                    break;
                }
            }
        } else if (pstate == JS_PROMISE_PENDING && !state.result.is_error) {
            state.result.is_error = true;
            state.result.error_message = "remote_error: script returned an unresolved Promise";
        }
    }

    for (auto &entry : state.unhandled_rejections)
        JS_FreeValue(ctx, entry.promise);
    state.unhandled_rejections.clear();

    JS_FreeValue(ctx, promise);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);

    if (state.result.truncated_images) {
        state.append_text("[image attachments capped at " + std::to_string(opts.max_images) + " images]");
    }
    return state.result;
}

} // namespace xo::codemode
