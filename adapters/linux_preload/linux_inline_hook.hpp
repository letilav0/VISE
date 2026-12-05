#pragma once

#include "proc_maps_parser.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace vise::linux_preload {

// Encodes an x86_64 5-byte relative jump (`E9 rel32`) from `source_addr` to `target_addr`.
// Returns false if the signed 32-bit displacement overflows.
bool encode_rel32_jmp(uint64_t source_addr,
                      uint64_t target_addr,
                      std::array<uint8_t, 5>& out) noexcept;

// Encodes an x86_64 14-byte RIP-relative absolute jump (`FF 25 00 00 00 00 <u64>`).
void encode_abs_jmp64(uint64_t target_addr,
                      std::array<uint8_t, 14>& out) noexcept;

// Finds a page-aligned unmapped gap of at least `alloc_size` bytes within
// +/- `max_distance` of `target_addr` based on parsed `/proc/self/maps` entries.
// Prefers gaps closest to `target_addr` so a 5-byte `E9 rel32` trampoline relay fits.
std::optional<uint64_t> find_near_rip_gap(
    const std::vector<ProcMapEntry>& maps,
    uint64_t target_addr,
    uint64_t alloc_size,
    uint64_t page_size = 4096u,
    uint64_t max_distance = 0x70000000ULL) noexcept;

// Clean-room Linux x86_64 inline prologue detour using POSIX `mprotect` +
// near-RIP `mmap` trampoline allocation (W^X safe) with automatic restoration
// on uninstall or destruction.
class LinuxInlineHook {
public:
    static constexpr std::size_t min_patch_len = 5u;
    static constexpr std::size_t abs_jmp_len = 14u;
    static constexpr std::size_t max_patch_len = 64u;

    LinuxInlineHook() noexcept = default;
    ~LinuxInlineHook() noexcept;

    LinuxInlineHook(const LinuxInlineHook&) = delete;
    LinuxInlineHook& operator=(const LinuxInlineHook&) = delete;
    LinuxInlineHook(LinuxInlineHook&& other) noexcept;
    LinuxInlineHook& operator=(LinuxInlineHook&& other) noexcept;

    bool install(void* target,
                 void* detour,
                 std::span<const uint8_t> expected_prologue,
                 std::size_t patch_len,
                 std::string* out_error = nullptr,
                 std::atomic<void*>* out_trampoline = nullptr);

    bool uninstall() noexcept;

    void* trampoline() const noexcept;
    bool installed() const noexcept;
    bool used_near_relay() const noexcept;

private:
    void* target_ = nullptr;
    void* trampoline_ = nullptr;
    std::size_t trampoline_map_size_ = 0u;
    std::array<uint8_t, max_patch_len> original_bytes_{};
    std::size_t patch_len_ = 0u;
    int original_prot_ = 0;
    bool used_near_relay_ = false;
    bool installed_ = false;
};

} // namespace vise::linux_preload
