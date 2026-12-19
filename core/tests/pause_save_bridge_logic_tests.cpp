#include <vise/pause_save_bridge.hpp>

#include <cstdio>

struct FakeRuntime {
    bool tls = false, counter = false, fault = false;
    uint64_t hash = 0, value = 1;
    unsigned calls = 0;
    uint32_t argc = 0;

    bool valid_tls() const { return tls; }
    bool counter_available() const { return counter; }
    uint64_t write_count() const { return 42; }
    uint64_t handler_hash(uint32_t) const { return hash; }
    bool invoke(uint32_t, uint32_t count, uint64_t& result) {
        ++calls;
        argc = count;
        result = value;
        return !fault;
    }
};

int main()
{
    uint64_t out = 99u;
    for (int32_t action = 0; action <= 1; ++action) {
        out = 99u;
        if (vise::core::pause_save_native_result(action, 0u, &out) || out != 99u ||
            !vise::core::pause_save_native_result(action, 1u, &out) || out != 1u) {
            std::fprintf(stderr, "request action %d did not preserve refusal/acceptance semantics\n", action);
            return 1;
        }
    }
    for (int32_t action = 2; action <= 4; ++action) {
        out = 99u;
        if (!vise::core::pause_save_native_result(action, 0u, &out) || out != 0u) {
            std::fprintf(stderr, "status action %d did not preserve a zero result\n", action);
            return 2;
        }
    }
    if (vise::core::pause_save_native_result(-1, 1u, &out) ||
        vise::core::pause_save_native_result(5, 1u, &out) ||
        vise::core::pause_save_native_result(2, 1u, nullptr)) {
        std::fprintf(stderr, "invalid bridge input was accepted\n");
        return 3;
    }
    FakeRuntime runtime;
    vise::core::StorySaveHold hold;
    out = 99;
    const auto dispatch = [&](int action) {
        return vise::core::dispatch_pause_save(runtime, hold, action, &out);
    };
    runtime.hash = vise::natives::MISC::_REQUEST_SCRIPT_SAVE;
    if (dispatch(0) || dispatch(3) || out != 99 || runtime.calls != 0) {
        std::fprintf(stderr, "missing TLS or unavailable counter did not fail closed\n");
        return 4;
    }
    runtime.counter = true;
    if (!dispatch(3) || out != 42 || runtime.calls != 0) {
        std::fprintf(stderr, "write counter incorrectly required title TLS\n");
        return 5;
    }
    runtime.tls = true;
    if (dispatch(1) || out != 42 || runtime.calls != 0) {
        std::fprintf(stderr, "incorrect handler identity accepted\n");
        return 6;
    }
    runtime.fault = true;
    if (dispatch(0) || out != 42 || runtime.calls != 1) {
        std::fprintf(stderr, "failed invocation published a result\n");
        return 7;
    }
    runtime.fault = false;
    hold.enable(7);
    hold.hold(60000);
    if (!dispatch(0) || out != 1 || hold.hold(60000) != 4 || runtime.calls != 1) {
        std::fprintf(stderr, "script save bypassed the hold\n");
        return 8;
    }
    runtime.hash = vise::natives::MISC::_PLM_QUEUE_SAVEGAME_OPERATION;
    out = 99;
    if (!dispatch(1) || out != 1 || hold.hold(60000) != 5 || runtime.calls != 1) {
        std::fprintf(stderr, "manual save used the wrong hold slot\n");
        return 9;
    }
    runtime.hash = vise::natives::MISC::_GET_STATUS_OF_SAVEGAME_OPERATION;
    runtime.value = 0;
    if (!dispatch(2) || out != 0 || runtime.calls != 2 || runtime.argc != 1) {
        std::fprintf(stderr, "hold blocked a live operation status\n");
        return 10;
    }
    hold.drop(5);
    hold.hold(0);
    runtime.hash = vise::natives::MISC::_REQUEST_SCRIPT_SAVE;
    runtime.value = 1;
    if (!dispatch(0) || out != 1 || runtime.calls != 3 || runtime.argc != 0) {
        std::fprintf(stderr, "script save did not execute after release\n");
        return 11;
    }
    return 0;
}
