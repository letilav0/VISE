#include <vise/inline_hook.hpp>

#include <cstring>
#include <limits>
#include <string_view>

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#  define VISE_INLINE_HOOK_WIN64 1
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  define VISE_INLINE_HOOK_WIN64 0
#endif

namespace vise::core {
namespace {

void set_error(std::string* out_error, std::string_view message)
{
    if (out_error != nullptr)
        out_error->assign(message);
}

#if VISE_INLINE_HOOK_WIN64

void write_abs_jmp64(uint8_t* dst, std::uintptr_t address) noexcept
{
    // FF 25 00 00 00 00 <u64> : jmp qword ptr [rip + 0]
    dst[0] = 0xFFu;
    dst[1] = 0x25u;
    dst[2] = 0x00u;
    dst[3] = 0x00u;
    dst[4] = 0x00u;
    dst[5] = 0x00u;
    const uint64_t addr64 = static_cast<uint64_t>(address);
    std::memcpy(dst + 6u, &addr64, sizeof(addr64));
}

bool read_abs_jmp64(const uint8_t* src, std::uintptr_t& address) noexcept
{
    static constexpr uint8_t opcode[6] = {0xFFu, 0x25u, 0x00u, 0x00u, 0x00u, 0x00u};
    if (std::memcmp(src, opcode, sizeof(opcode)) != 0)
        return false;
    uint64_t addr64 = 0;
    std::memcpy(&addr64, src + 6u, sizeof(addr64));
    address = static_cast<std::uintptr_t>(addr64);
    return address != 0u;
}

#endif // VISE_INLINE_HOOK_WIN64

} // namespace

InlineHook::~InlineHook() noexcept
{
    (void)uninstall();
}

InlineHook::InlineHook(InlineHook&& other) noexcept
    : target_(other.target_),
      trampoline_(other.trampoline_),
      original_bytes_(other.original_bytes_),
      patch_len_(other.patch_len_),
      detour_(other.detour_),
      installed_(other.installed_),
      followed_(other.followed_)
{
    other.target_ = nullptr;
    other.trampoline_ = nullptr;
    other.original_bytes_.fill(0);
    other.patch_len_ = 0;
    other.detour_ = 0;
    other.installed_ = false;
    other.followed_ = false;
}

InlineHook& InlineHook::operator=(InlineHook&& other) noexcept
{
    if (this != &other) {
        (void)uninstall();
        target_ = other.target_;
        trampoline_ = other.trampoline_;
        original_bytes_ = other.original_bytes_;
        patch_len_ = other.patch_len_;
        detour_ = other.detour_;
        installed_ = other.installed_;
        followed_ = other.followed_;

        other.target_ = nullptr;
        other.trampoline_ = nullptr;
        other.original_bytes_.fill(0);
        other.patch_len_ = 0;
        other.detour_ = 0;
        other.installed_ = false;
        other.followed_ = false;
    }
    return *this;
}

bool InlineHook::install(void* target,
                         void* detour,
                         std::span<const uint8_t> expected_prologue,
                         std::size_t patch_len,
                         std::string* out_error,
                         std::atomic<void*>* out_trampoline,
                         bool follow_jump)
{
    if (out_error != nullptr)
        out_error->clear();

    if (installed_) {
        set_error(out_error, "inline hook is already installed");
        return false;
    }

    if (target == nullptr) {
        set_error(out_error, "inline hook target must not be null");
        return false;
    }

    if (detour == nullptr) {
        set_error(out_error, "inline hook detour must not be null");
        return false;
    }

    if (patch_len < min_patch_len || patch_len > max_patch_len) {
        set_error(out_error, "inline hook patch_len must be between 14 and 64 bytes");
        return false;
    }

    if (expected_prologue.empty() || expected_prologue.size() != patch_len) {
        set_error(out_error, "inline hook expected_prologue size must equal patch_len");
        return false;
    }

    const auto target_addr = reinterpret_cast<std::uintptr_t>(target);
    const auto detour_addr = reinterpret_cast<std::uintptr_t>(detour);
    if (target_addr > std::numeric_limits<std::uintptr_t>::max() - patch_len) {
        set_error(out_error, "inline hook target patch range overflows address space");
        return false;
    }

    if (detour_addr >= target_addr && detour_addr < target_addr + patch_len) {
        set_error(out_error, "inline hook detour must not overlap target patch range");
        return false;
    }

#if VISE_INLINE_HOOK_WIN64
    const auto* target_bytes = static_cast<const uint8_t*>(target);
    if (std::memcmp(target_bytes, expected_prologue.data(), patch_len) != 0) {
        std::uintptr_t previous = 0u;
        if (follow_jump && read_abs_jmp64(target_bytes, previous) && previous != detour_addr)
            return follow(target, detour, previous, out_error, out_trampoline);
        set_error(out_error, "inline hook target prologue does not match expected bytes");
        return false;
    }

    const std::size_t trampoline_size = patch_len + min_patch_len;
    // Allocate W^X-safe RW memory first, populate trampoline, then transition to RX.
    void* tramp = VirtualAlloc(nullptr,
                               trampoline_size,
                               MEM_COMMIT | MEM_RESERVE,
                               PAGE_READWRITE);
    if (tramp == nullptr) {
        set_error(out_error, "VirtualAlloc failed for inline hook trampoline");
        return false;
    }

    auto* tramp_bytes = static_cast<uint8_t*>(tramp);
    std::memcpy(tramp_bytes, target_bytes, patch_len);
    const std::uintptr_t resume_addr = reinterpret_cast<std::uintptr_t>(target_bytes) + patch_len;
    write_abs_jmp64(tramp_bytes + patch_len, resume_addr);

    DWORD tramp_old_prot = 0;
    if (!VirtualProtect(tramp, trampoline_size, PAGE_EXECUTE_READ, &tramp_old_prot)) {
        (void)VirtualFree(tramp, 0, MEM_RELEASE);
        set_error(out_error, "VirtualProtect failed for inline hook trampoline");
        return false;
    }
    (void)FlushInstructionCache(GetCurrentProcess(), tramp, trampoline_size);

    if (out_trampoline != nullptr)
        out_trampoline->store(tramp, std::memory_order_release);

    DWORD target_old_prot = 0;
    if (!VirtualProtect(target, patch_len, PAGE_EXECUTE_READWRITE, &target_old_prot) &&
        !VirtualProtect(target, patch_len, PAGE_READWRITE, &target_old_prot)) {
        if (out_trampoline != nullptr)
            out_trampoline->store(nullptr, std::memory_order_release);
        (void)VirtualFree(tramp, 0, MEM_RELEASE);
        set_error(out_error, "VirtualProtect failed for inline hook target");
        return false;
    }

    original_bytes_.fill(0);
    std::memcpy(original_bytes_.data(), target_bytes, patch_len);

    std::array<uint8_t, max_patch_len> patch_bytes{};
    write_abs_jmp64(patch_bytes.data(), reinterpret_cast<std::uintptr_t>(detour));
    for (std::size_t i = min_patch_len; i < patch_len; ++i)
        patch_bytes[i] = 0x90u;

    std::memcpy(target, patch_bytes.data(), patch_len);

    DWORD restore_prot = 0;
    (void)VirtualProtect(target, patch_len, target_old_prot, &restore_prot);
    (void)FlushInstructionCache(GetCurrentProcess(), target, patch_len);

    target_ = target;
    trampoline_ = tramp;
    patch_len_ = patch_len;
    detour_ = detour_addr;
    installed_ = true;
    followed_ = false;
    return true;
#else
    (void)out_trampoline;
    (void)follow_jump;
    set_error(out_error, "inline hook is only supported on Windows x64");
    return false;
#endif
}

bool InlineHook::follow(void* target,
                        void* detour,
                        std::uintptr_t previous,
                        std::string* out_error,
                        std::atomic<void*>* out_trampoline)
{
#if VISE_INLINE_HOOK_WIN64
    void* tramp = VirtualAlloc(nullptr, min_patch_len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (tramp == nullptr) {
        set_error(out_error, "VirtualAlloc failed for inline hook trampoline");
        return false;
    }
    write_abs_jmp64(static_cast<uint8_t*>(tramp), previous);
    DWORD tramp_old_prot = 0;
    if (!VirtualProtect(tramp, min_patch_len, PAGE_EXECUTE_READ, &tramp_old_prot)) {
        (void)VirtualFree(tramp, 0, MEM_RELEASE);
        set_error(out_error, "VirtualProtect failed for inline hook trampoline");
        return false;
    }
    (void)FlushInstructionCache(GetCurrentProcess(), tramp, min_patch_len);
    if (out_trampoline != nullptr)
        out_trampoline->store(tramp, std::memory_order_release);

    DWORD target_old_prot = 0;
    if (!VirtualProtect(target, min_patch_len, PAGE_EXECUTE_READWRITE, &target_old_prot) &&
        !VirtualProtect(target, min_patch_len, PAGE_READWRITE, &target_old_prot)) {
        if (out_trampoline != nullptr)
            out_trampoline->store(nullptr, std::memory_order_release);
        (void)VirtualFree(tramp, 0, MEM_RELEASE);
        set_error(out_error, "VirtualProtect failed for inline hook target");
        return false;
    }
    original_bytes_.fill(0);
    std::memcpy(original_bytes_.data(), target, min_patch_len);
    write_abs_jmp64(static_cast<uint8_t*>(target), reinterpret_cast<std::uintptr_t>(detour));
    DWORD restore_prot = 0;
    (void)VirtualProtect(target, min_patch_len, target_old_prot, &restore_prot);
    (void)FlushInstructionCache(GetCurrentProcess(), target, min_patch_len);

    target_ = target;
    trampoline_ = tramp;
    patch_len_ = min_patch_len;
    detour_ = reinterpret_cast<std::uintptr_t>(detour);
    installed_ = true;
    followed_ = true;
    return true;
#else
    (void)target;
    (void)detour;
    (void)previous;
    (void)out_trampoline;
    set_error(out_error, "inline hook is only supported on Windows x64");
    return false;
#endif
}

bool InlineHook::uninstall_keep_trampoline() noexcept
{
    void* const kept = trampoline_;
    trampoline_ = nullptr; // not freed by uninstall()
    if (uninstall())
        return true;
    trampoline_ = kept;
    return false;
}

bool InlineHook::uninstall() noexcept
{
    if (!installed_ || target_ == nullptr || patch_len_ == 0u)
        return false;

#if VISE_INLINE_HOOK_WIN64
    // A followed hook gives the jump back only while it is still ours: a module
    // that followed us in turn keeps its jump, and so keeps working.
    std::uintptr_t live = 0u;
    if (followed_ &&
        (!read_abs_jmp64(static_cast<const uint8_t*>(target_), live) || live != detour_))
        return false;
    DWORD old_prot = 0;
    if (!VirtualProtect(target_, patch_len_, PAGE_EXECUTE_READWRITE, &old_prot) &&
        !VirtualProtect(target_, patch_len_, PAGE_READWRITE, &old_prot)) {
        return false;
    }

    std::memcpy(target_, original_bytes_.data(), patch_len_);

    DWORD restore_prot = 0;
    (void)VirtualProtect(target_, patch_len_, old_prot, &restore_prot);
    (void)FlushInstructionCache(GetCurrentProcess(), target_, patch_len_);

    // The trampoline stays allocated: a thread may be running in it, or be about
    // to. shortcut: one page per install is never reclaimed, fine while hooks are
    // installed once per core start.
    target_ = nullptr;
    trampoline_ = nullptr;
    original_bytes_.fill(0);
    patch_len_ = 0;
    detour_ = 0;
    installed_ = false;
    followed_ = false;
    return true;
#else
    return false;
#endif
}

void* InlineHook::trampoline() const noexcept
{
    return trampoline_;
}

bool InlineHook::installed() const noexcept
{
    return installed_;
}

bool InlineHook::followed() const noexcept
{
    return followed_;
}

} // namespace vise::core
