#pragma once

#include <cstdint>
#include <vise/story_save_hold.hpp>
#include <vise_natives.hpp>

namespace vise::core {

inline bool pause_save_native_result(int32_t action, uint64_t value, uint64_t* out) noexcept
{
    if (!out || action < 0 || action > 4 || ((action == 0 || action == 1) && value == 0u))
        return false;
    *out = value;
    return true;
}

template<class Runtime>
bool dispatch_pause_save(Runtime& runtime, StorySaveHold& hold, int32_t action, uint64_t* out) noexcept
{
    if (!out || action < 0 || action > 4)
        return false;
    if (action == 3) {
        if (!runtime.counter_available())
            return false;
        *out = runtime.write_count();
        return true;
    }
    struct Native { uint32_t rva; uint64_t hash; uint32_t args; };
    static constexpr Native natives[] = {
        {0x04461180u, vise::natives::MISC::_REQUEST_SCRIPT_SAVE, 0u},
        {0x03E8EB30u, vise::natives::MISC::_PLM_QUEUE_SAVEGAME_OPERATION, 1u},
        {0x03E87D00u, vise::natives::MISC::_GET_STATUS_OF_SAVEGAME_OPERATION, 1u},
        {0u, 0u, 0u},
        {0x044600C0u, vise::natives::MISC::_IS_SAVE_IN_PROGRESS, 0u},
    };
    const auto& native = natives[action];
    if (!runtime.valid_tls() || runtime.handler_hash(native.rva) != native.hash)
        return false;
    // Match the interpreter's hold slots: script save is 2, manual operation 0 is 0.
    if (action <= 1 && hold.enabled() && hold.intercept(action == 0 ? 2u : 0u)) {
        *out = 1u;
        return true;
    }
    uint64_t result = 0;
    return runtime.invoke(native.rva, native.args, result) &&
           pause_save_native_result(action, result, out);
}

} // namespace vise::core
