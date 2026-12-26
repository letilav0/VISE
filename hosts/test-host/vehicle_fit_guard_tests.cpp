// The guard around the title's "does this vehicle fit": a fault in it is an
// answer, anything else goes through unchanged.
#include <vise/vehicle_fit_guard.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (0)

struct Vehicle {
    const volatile std::uint32_t* parts = nullptr;
};

bool fits(void* vehicle, std::uint32_t model, std::uint32_t flags)
{
    return *static_cast<Vehicle*>(vehicle)->parts == model && flags == 7u;
}

using FitsFn = bool (*)(void*, std::uint32_t, std::uint32_t);

} // namespace

int main()
{
    // sub rsp, 28h; call stub; add rsp, 28h; ret     stub: jmp [rip]; fits
    auto* const code = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, 0x1000u, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    CHECK(code != nullptr);
    if (!code)
        return 1;
    const std::uint8_t caller[] = {0x48u, 0x83u, 0xECu, 0x28u, 0xE8u, 0x33u, 0x00u, 0x00u, 0x00u,
                                   0x48u, 0x83u, 0xC4u, 0x28u, 0xC3u};
    static_assert(4u + 5u + 0x33u < 0x40u);
    std::memcpy(code, caller, sizeof(caller));
    const std::uint8_t jump[] = {0xFFu, 0x25u, 0x00u, 0x00u, 0x00u, 0x00u};
    std::uint8_t* const stub = code + 4u + 5u + 0x33u;
    std::memcpy(stub, jump, sizeof(jump));
    const FitsFn target = &fits;
    std::memcpy(stub + sizeof(jump), &target, sizeof(target));
    FlushInstructionCache(GetCurrentProcess(), code, 0x1000u);
    const auto ask = reinterpret_cast<FitsFn>(code);

    const std::uint32_t model = 0x1234u;
    Vehicle whole{&model};
    Vehicle without_parts{};
    CHECK(ask(&whole, model, 7u));

    std::array<std::uint8_t, 5> expected{};
    std::memcpy(expected.data(), code + 4u, expected.size());
    auto other = expected;
    other[1] ^= 1u;
    std::string error;
    CHECK(!vise::core::install_vehicle_fit_guard(code + 4u, other, &error));
    CHECK(!error.empty());
    CHECK(ask(&whole, model, 7u));

#ifdef _MSC_VER
    error.clear();
    CHECK(vise::core::install_vehicle_fit_guard(code + 4u, expected, &error));
    CHECK(error.empty());
    CHECK(ask(&whole, model, 7u));
    CHECK(!ask(&whole, model + 1u, 7u));
    CHECK(!ask(&whole, model, 6u));
    CHECK(vise::core::vehicle_fit_faults() == 0u);
    CHECK(!ask(&without_parts, model, 7u));
    CHECK(!ask(&without_parts, model, 7u));
    CHECK(vise::core::vehicle_fit_faults() == 2u);
    CHECK(ask(&whole, model, 7u));
#else
    (void)without_parts;
#endif
    std::printf("[%s] vehicle_fit_guard\n", g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}
