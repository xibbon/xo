// Phase 0 smoke tests for the vendored QuickJS-ng C11 runtime.
#include <doctest.h>

#include <quickjs.h>

#include <cstring>
#include <string>

TEST_CASE("quickjs-ng: evaluates synchronous expression") {
    JSRuntime *rt = JS_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext *ctx = JS_NewContext(rt);
    REQUIRE(ctx != nullptr);

    const char *src = "1 + 2 * 20";
    JSValue val = JS_Eval(ctx, src, std::strlen(src), "<test>", JS_EVAL_TYPE_GLOBAL);
    REQUIRE(!JS_IsException(val));
    int32_t out = 0;
    CHECK(JS_ToInt32(ctx, &out, val) == 0);
    CHECK(out == 41);

    JS_FreeValue(ctx, val);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

TEST_CASE("quickjs-ng: runs async/await promise microtasks") {
    JSRuntime *rt = JS_NewRuntime();
    REQUIRE(rt != nullptr);
    JSContext *ctx = JS_NewContext(rt);
    REQUIRE(ctx != nullptr);

    const char *src = "(async () => { const a = await Promise.resolve(19); return a + 23; })()";
    JSValue promise = JS_Eval(ctx, src, std::strlen(src), "<async>", JS_EVAL_TYPE_GLOBAL);
    REQUIRE(!JS_IsException(promise));
    REQUIRE(JS_PromiseState(ctx, promise) == JS_PROMISE_PENDING);

    JSContext *job_ctx = nullptr;
    while (JS_ExecutePendingJob(rt, &job_ctx) > 0) {
    }

    CHECK(JS_PromiseState(ctx, promise) == JS_PROMISE_FULFILLED);
    JSValue res = JS_PromiseResult(ctx, promise);
    int32_t out = 0;
    CHECK(JS_ToInt32(ctx, &out, res) == 0);
    CHECK(out == 42);

    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, promise);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}
