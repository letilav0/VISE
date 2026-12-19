#include <vise/pause_save_bridge.hpp>

#include <cstdio>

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
    return 0;
}
