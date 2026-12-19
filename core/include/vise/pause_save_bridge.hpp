#pragma once

#include <cstdint>

namespace vise::core {

inline bool pause_save_native_result(int32_t action, uint64_t value, uint64_t* out) noexcept
{
    if (!out || action < 0 || action > 4 || ((action == 0 || action == 1) && value == 0u))
        return false;
    *out = value;
    return true;
}

} // namespace vise::core
