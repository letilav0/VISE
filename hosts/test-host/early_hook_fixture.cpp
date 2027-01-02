#ifndef _WIN32
#error "early_hook_fixture.cpp is Windows-only"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace {

struct vise_early_hook_desc_v1 {
    uint32_t size;
    uint32_t flags;
    uint64_t target_rva;
    void* detour;
    void** original;
    const uint8_t* expected;
    uint32_t expected_len;
    uint32_t reserved;
};

using EarlyRegFn = int(VISE_CALL*)(const vise_early_hook_desc_v1*, uint32_t*);
using EarlyUnregFn = int(VISE_CALL*)(uint32_t);
using HostInfoFn = vise_status_t(VISE_CALL*)(vise_host_info_v1*);
using TargetFn = int64_t(int64_t);

constexpr uint64_t kEarlyFnARva = 0x1000u;
constexpr uint64_t kEarlyFnBRva = 0x1040u;
constexpr uint64_t kEarlyThunkRva = 0x1080u;

TargetFn* g_orig_a = nullptr;
TargetFn* g_orig_b = nullptr;
std::atomic<int> g_calls_a{0};
std::atomic<int> g_calls_b{0};

std::atomic<bool> g_early_ran{false};
std::atomic<bool> g_init_ran{false};
std::atomic<bool> g_init_before_early{false};
std::atomic<uint32_t> g_id_a{0u};
std::atomic<uint32_t> g_id_b{0u};
std::atomic<int> g_reg_a_status{-999};
std::atomic<int> g_reg_b_status{-999};
std::atomic<int> g_dup_status{-999};
std::atomic<int> g_mismatch_status{-999};
std::atomic<int> g_thunk_status{-999};
// ABI 1.12: what start_early reads through vise_core_get_host_info_v1, and whether init's host_info agrees.
std::atomic<int> g_early_info_status{-999};
std::atomic<int> g_init_info_status{-999};
std::atomic<int> g_init_info_same{0};
vise_host_info_v1 g_early_info{};
char g_early_root[1024]{};
char g_early_plugins[1024]{};
char g_early_version[64]{};
char g_early_vfs_packages[1024]{}; // ABI 1.13

void copy_view(vise_str_view_t view, char* out, std::size_t cap) noexcept
{
    const std::size_t n = view.data && view.len < cap ? view.len : 0u;
    if (n > 0u)
        std::memcpy(out, view.data, n);
    out[n] = '\0';
}

bool same_view(vise_str_view_t a, vise_str_view_t b) noexcept
{
    return a.len == b.len && (a.len == 0u || std::memcmp(a.data, b.data, a.len) == 0);
}

int64_t early_detour_a(int64_t x)
{
    g_calls_a.fetch_add(1, std::memory_order_relaxed);
    return g_orig_a(x) + 500;
}

int64_t early_detour_b(int64_t x)
{
    g_calls_b.fetch_add(1, std::memory_order_relaxed);
    return g_orig_b(x) + 700;
}

void* fn_to_void(TargetFn* fn) noexcept
{
    void* out = nullptr;
    std::memcpy(&out, &fn, sizeof(out));
    return out;
}

} // namespace

struct EarlyFixtureState {
    int early_ran;
    int init_ran;
    int init_before_early;
    uint32_t id_a;
    uint32_t id_b;
    int reg_a_status;
    int reg_b_status;
    int dup_status;
    int mismatch_status;
    int thunk_status;
    int calls_a;
    int calls_b;
    int early_info_status;
    int init_info_status;
    int init_info_same;
    char early_root[1024];
    char early_plugins[1024];
    char early_version[64];
    char early_vfs_packages[1024];
};

VISE_PLUGIN_START_EARLY(const vise_target_image_info_v1* image)
{
    g_init_before_early.store(g_init_ran.load(std::memory_order_acquire), std::memory_order_release);
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    if (!core || !image || image->base_address == 0u) {
        g_early_ran.store(true, std::memory_order_release);
        return;
    }
    if (const auto info_fn = reinterpret_cast<HostInfoFn>(
            reinterpret_cast<void*>(GetProcAddress(core, "vise_core_get_host_info_v1")))) {
        vise_host_info_v1 info{};
        info.size = sizeof(info);
        const vise_status_t status = info_fn(&info);
        if (status == VISE_OK) {
            g_early_info = info;
            copy_view(info.runner_root, g_early_root, sizeof(g_early_root));
            copy_view(info.plugins_dir, g_early_plugins, sizeof(g_early_plugins));
            copy_view(info.version, g_early_version, sizeof(g_early_version));
            if (info.size >= VISE_HOST_INFO_V1_VFS_SIZE)
                copy_view(info.vfs_packages_dir, g_early_vfs_packages, sizeof(g_early_vfs_packages));
        }
        g_early_info_status.store(status, std::memory_order_release);
    }
    const auto reg_fn = reinterpret_cast<EarlyRegFn>(
        reinterpret_cast<void*>(GetProcAddress(core, "vise_core_early_register_hook_v1")));
    if (!reg_fn) {
        g_early_ran.store(true, std::memory_order_release);
        return;
    }

    const auto* base = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(image->base_address));

    // 1. Register hook A with 16 expected bytes.
    vise_early_hook_desc_v1 desc_a{};
    desc_a.size = sizeof(desc_a);
    desc_a.target_rva = kEarlyFnARva;
    desc_a.detour = fn_to_void(&early_detour_a);
    desc_a.original = reinterpret_cast<void**>(&g_orig_a);
    desc_a.expected = base + kEarlyFnARva;
    desc_a.expected_len = 16u;
    uint32_t id_a = 0u;
    g_reg_a_status.store(reg_fn(&desc_a, &id_a), std::memory_order_release);
    g_id_a.store(id_a, std::memory_order_release);

    // 2. Duplicate RVA must fail with VISE_ERR_ALREADY_REGISTERED.
    vise_early_hook_desc_v1 dup{};
    dup.size = sizeof(dup);
    dup.target_rva = kEarlyFnARva;
    dup.detour = fn_to_void(&early_detour_b);
    uint32_t dup_id = 99u;
    g_dup_status.store(reg_fn(&dup, &dup_id), std::memory_order_release);

    // 3. Mismatched expected bytes on fn B must fail with VISE_ERR_NOT_FOUND.
    uint8_t wrong_b[16]{};
    std::memcpy(wrong_b, base + kEarlyFnBRva, sizeof(wrong_b));
    wrong_b[2] ^= 0x01u;
    vise_early_hook_desc_v1 mis{};
    mis.size = sizeof(mis);
    mis.target_rva = kEarlyFnBRva;
    mis.detour = fn_to_void(&early_detour_b);
    mis.expected = wrong_b;
    mis.expected_len = sizeof(wrong_b);
    uint32_t mis_id = 99u;
    g_mismatch_status.store(reg_fn(&mis, &mis_id), std::memory_order_release);

    // 4. E9 thunk must fail with VISE_ERR_NOT_SUPPORTED.
    vise_early_hook_desc_v1 thunk{};
    thunk.size = sizeof(thunk);
    thunk.target_rva = kEarlyThunkRva;
    thunk.detour = fn_to_void(&early_detour_b);
    uint32_t thunk_id = 99u;
    g_thunk_status.store(reg_fn(&thunk, &thunk_id), std::memory_order_release);

    // 5. Register hook B cleanly (left installed for shutdown cleanup verification).
    vise_early_hook_desc_v1 desc_b{};
    desc_b.size = sizeof(desc_b);
    desc_b.target_rva = kEarlyFnBRva;
    desc_b.detour = fn_to_void(&early_detour_b);
    desc_b.original = reinterpret_cast<void**>(&g_orig_b);
    uint32_t id_b = 0u;
    g_reg_b_status.store(reg_fn(&desc_b, &id_b), std::memory_order_release);
    g_id_b.store(id_b, std::memory_order_release);

    g_early_ran.store(true, std::memory_order_release);
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    vise_host_info_v1 host_info{};
    const vise_status_t info_status = vise::Host(host).host_info(&host_info);
    g_init_info_status.store(info_status, std::memory_order_release);
    if (info_status == VISE_OK) {
        const auto& early = g_early_info;
        g_init_info_same.store(
            same_view(host_info.version, early.version) && same_view(host_info.runner_root, early.runner_root) &&
                    same_view(host_info.game_dir, early.game_dir) &&
                    same_view(host_info.plugins_dir, early.plugins_dir) &&
                    same_view(host_info.packages_dir, early.packages_dir) &&
                    same_view(host_info.vfs_packages_dir, early.vfs_packages_dir) &&
                    host_info.feature_count == early.feature_count
                ? 1
                : 0,
            std::memory_order_release);
    }
    g_init_ran.store(true, std::memory_order_release);
    return vise::fill_info(info, "early-hook-fixture", "1.0.0", "VISE");
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* /*host*/)
{
}

extern "C" {

VISE_PLUGIN_EXPORT void VISE_CALL early_fixture_get_state(EarlyFixtureState* out)
{
    if (!out)
        return;
    out->early_ran = g_early_ran.load(std::memory_order_acquire) ? 1 : 0;
    out->init_ran = g_init_ran.load(std::memory_order_acquire) ? 1 : 0;
    out->init_before_early = g_init_before_early.load(std::memory_order_acquire) ? 1 : 0;
    out->id_a = g_id_a.load(std::memory_order_acquire);
    out->id_b = g_id_b.load(std::memory_order_acquire);
    out->reg_a_status = g_reg_a_status.load(std::memory_order_acquire);
    out->reg_b_status = g_reg_b_status.load(std::memory_order_acquire);
    out->dup_status = g_dup_status.load(std::memory_order_acquire);
    out->mismatch_status = g_mismatch_status.load(std::memory_order_acquire);
    out->thunk_status = g_thunk_status.load(std::memory_order_acquire);
    out->calls_a = g_calls_a.load(std::memory_order_relaxed);
    out->calls_b = g_calls_b.load(std::memory_order_relaxed);
    out->early_info_status = g_early_info_status.load(std::memory_order_acquire);
    out->init_info_status = g_init_info_status.load(std::memory_order_acquire);
    out->init_info_same = g_init_info_same.load(std::memory_order_acquire);
    // The buffers are written before early_ran is set; copy them only once it is.
    out->early_root[0] = out->early_plugins[0] = out->early_version[0] = out->early_vfs_packages[0] = '\0';
    if (out->early_ran != 0) {
        std::memcpy(out->early_root, g_early_root, sizeof(out->early_root));
        std::memcpy(out->early_plugins, g_early_plugins, sizeof(out->early_plugins));
        std::memcpy(out->early_version, g_early_version, sizeof(out->early_version));
        std::memcpy(out->early_vfs_packages, g_early_vfs_packages, sizeof(out->early_vfs_packages));
    }
}

VISE_PLUGIN_EXPORT int VISE_CALL early_fixture_unregister_a(void)
{
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    if (!core)
        return VISE_ERR_UNAVAILABLE;
    const auto unreg_fn = reinterpret_cast<EarlyUnregFn>(
        reinterpret_cast<void*>(GetProcAddress(core, "vise_core_early_unregister_hook_v1")));
    if (!unreg_fn)
        return VISE_ERR_NOT_SUPPORTED;
    // Prevent tail-call optimization so _ReturnAddress() stays inside this module.
    const int status = unreg_fn(g_id_a.load(std::memory_order_acquire));
    g_reg_a_status.store(status, std::memory_order_release);
    return status;
}

} // extern "C"
