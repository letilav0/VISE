#include <vise/vehicle_fit_guard.hpp>

#include <vise/call_hook.hpp>
#include <vise/fault_guard.hpp>

#include <atomic>

namespace vise::core {
namespace {

// invoke_guarded needs SEH on Windows, which only MSVC-compatible compilers have.
#if defined(_WIN32) && !defined(_MSC_VER)
constexpr bool catches_faults = false;
#else
constexpr bool catches_faults = true;
#endif

using FitsFn = bool (*)(void* vehicle, std::uint32_t model, std::uint32_t flags);

std::atomic<void*> g_fits{nullptr};
std::atomic<std::uint32_t> g_faults{0u};

struct FitsCall {
    FitsFn fn = nullptr;
    void* vehicle = nullptr;
    std::uint32_t model = 0u;
    std::uint32_t flags = 0u;
    bool result = false;
};

void fits_thunk(void* user)
{
    auto& call = *static_cast<FitsCall*>(user);
    call.result = call.fn(call.vehicle, call.model, call.flags);
}

bool fits_or_faults(void* vehicle, std::uint32_t model, std::uint32_t flags)
{
    FitsCall call{reinterpret_cast<FitsFn>(g_fits.load(std::memory_order_acquire)), vehicle, model,
                  flags, false};
    if (invoke_guarded(fits_thunk, &call).faulted) {
        g_faults.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    return call.result;
}

} // namespace

bool install_vehicle_fit_guard(void* site, const std::array<std::uint8_t, 5>& expected_call,
                               std::string* out_error)
{
    if constexpr (!catches_faults) {
        if (out_error)
            out_error->assign("this build of VISE cannot catch faults");
        return false;
    } else {
        // Never destroyed: the title may be in the detour while the process ends.
        static CallHook& hook = *new CallHook();
        return hook.install(site, reinterpret_cast<void*>(&fits_or_faults), expected_call, g_fits,
                            out_error);
    }
}

std::uint32_t vehicle_fit_faults() noexcept
{
    return g_faults.load(std::memory_order_relaxed);
}

} // namespace vise::core
