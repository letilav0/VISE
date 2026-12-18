#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace vise::core {

// Clean-room x64 inline prologue detour with automatic restoration on uninstall
// or destruction. Verifies expected prologue bytes before modifying target code.
// With follow_jump, a target that starts with another module's absolute jump
// (FF 25 00000000 <address>, as this hook writes) is hooked in front of it: the
// jump goes to our detour and the trampoline goes to the other module's
// detour, which still reaches the original through its own trampoline.
// Uninstalling leaves the trampoline allocated, because other threads may still
// be using it; the code holding the detour must stay loaded for the same reason.
class InlineHook {
public:
    static constexpr std::size_t min_patch_len = 14u;
    static constexpr std::size_t max_patch_len = 64u;

    InlineHook() noexcept = default;
    ~InlineHook() noexcept;

    InlineHook(const InlineHook&) = delete;
    InlineHook& operator=(const InlineHook&) = delete;
    InlineHook(InlineHook&& other) noexcept;
    InlineHook& operator=(InlineHook&& other) noexcept;

    bool install(void* target,
                 void* detour,
                 std::span<const uint8_t> expected_prologue,
                 std::size_t patch_len,
                 std::string* out_error = nullptr,
                 std::atomic<void*>* out_trampoline = nullptr,
                 bool follow_jump = false);

    bool uninstall() noexcept;
    // Restores the target like uninstall() but never frees the trampoline: a thread
    // that already took the detour may still call through it. The trampoline stays
    // allocated until the process exits.
    bool uninstall_keep_trampoline() noexcept;

    void* trampoline() const noexcept;
    bool installed() const noexcept;
    // True when install followed another module's jump.
    bool followed() const noexcept;

private:
    bool follow(void* target,
                void* detour,
                std::uintptr_t previous,
                std::string* out_error,
                std::atomic<void*>* out_trampoline);

    void* target_ = nullptr;
    void* trampoline_ = nullptr;
    std::array<uint8_t, max_patch_len> original_bytes_{};
    std::size_t patch_len_ = 0;
    std::uintptr_t detour_ = 0;
    bool installed_ = false;
    bool followed_ = false;
};

} // namespace vise::core
