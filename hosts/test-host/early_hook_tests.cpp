#include <vise/entry_hook.hpp>

#include "hook_test_page.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

#if VISE_TEST_WIN64 && defined(VISE_HAS_EARLY_HOOK_CORE_DLL) && VISE_HAS_EARLY_HOOK_CORE_DLL
#  include <vise/core_runtime.h>
#  include "early_hook_config.hpp"
#endif

namespace {

using vise::core::EntryHook;
using vise::core::EntryPlan;
using vise::core::plan_entry_hook;

bool test_portable_planner_and_expected()
{
    // Realistic 1.0.2.1 prologue (64 bytes, starts with 41 57 41 56 ...).
    std::array<uint8_t, 64> stock{};
    stock.fill(0x90u);
    const uint8_t prologue[] = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53,
        0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x41, 0x01,
        0x48, 0x83, 0xC4, 0x28, 0x5B, 0x5F, 0x5E, 0x41, 0x5C, 0x41, 0x5E, 0x41, 0x5F, 0xC3
    };
    std::memcpy(stock.data(), prologue, sizeof(prologue));
    stock[40] = 0xA5u;
    stock[63] = 0x66u;

    EntryPlan plan{};
    const char* err = plan_entry_hook(stock, 0x140001000ull, 0x140002000ull, plan);
    CHECK(err == nullptr);
    CHECK(plan.moved_len >= EntryPlan::patch_len);
    CHECK(plan.checked_len >= EntryPlan::patch_len);
    CHECK(plan.resumes);

    // A canonical E9 chains. A short jump, an E9 into its own bytes, and a
    // non-canonical FF 25 stay refused.
    std::array<uint8_t, 64> e9_chain = stock;
    e9_chain[0] = 0xE9u;
    e9_chain[1] = 0x10u;
    e9_chain[2] = 0x00u;
    e9_chain[3] = 0x00u;
    e9_chain[4] = 0x00u;
    CHECK(plan_entry_hook(e9_chain, 0x140001000ull, 0x140002000ull, plan) == nullptr);
    CHECK(plan.moved_len == 5u && plan.checked_len == 5u && !plan.resumes && plan.code_len == 14u);
    uint64_t chained_to = 0u;
    std::memcpy(&chained_to, plan.code.data() + 6u, sizeof(chained_to));
    CHECK(plan.code[0] == 0xFFu && plan.code[1] == 0x25u && chained_to == 0x140001015ull);

    std::array<uint8_t, 8> e9_into_self{};
    e9_into_self.fill(0xCCu);
    e9_into_self[0] = 0xE9u;
    e9_into_self[1] = 0xFCu;
    e9_into_self[2] = e9_into_self[3] = e9_into_self[4] = 0xFFu;
    CHECK(plan_entry_hook(e9_into_self, 0x140001000ull, 0x140002000ull, plan) != nullptr);

    std::array<uint8_t, 16> eb_thunk{};
    eb_thunk.fill(0x90u);
    eb_thunk[0] = 0xEBu;
    eb_thunk[1] = 0x08u;
    CHECK(plan_entry_hook(eb_thunk, 0x140001000ull, 0x140002000ull, plan) != nullptr);

    std::array<uint8_t, 16> ff25_thunk{};
    ff25_thunk.fill(0x90u);
    ff25_thunk[0] = 0xFFu;
    ff25_thunk[1] = 0x25u;
    CHECK(plan_entry_hook(ff25_thunk, 0x140001000ull, 0x140002000ull, plan) != nullptr);

    std::array<uint8_t, 16> ff25_abs{};
    ff25_abs.fill(0x90u);
    ff25_abs[0] = 0xFFu;
    ff25_abs[1] = 0x25u;
    ff25_abs[2] = ff25_abs[3] = ff25_abs[4] = ff25_abs[5] = 0u;
    const uint64_t abs_target = 0x140003000ull;
    std::memcpy(ff25_abs.data() + 6u, &abs_target, sizeof(abs_target));
    CHECK(plan_entry_hook(ff25_abs, 0x140001000ull, 0x140002000ull, plan) == nullptr);
    CHECK(plan.checked_len == 14u && plan.code_len == 14u && !plan.resumes);
    std::memcpy(&chained_to, plan.code.data() + 6u, sizeof(chained_to));
    CHECK(chained_to == abs_target);

    // 64-byte full-span check and E9 tail match contract.
    auto bad40 = stock;
    bad40[40] ^= 0x01u;
    CHECK(std::memcmp(stock.data(), bad40.data(), 32u) == 0);
    CHECK(std::memcmp(stock.data(), bad40.data(), 64u) != 0);
    CHECK(e9_chain[0] == 0xE9u && std::memcmp(e9_chain.data() + 5u, stock.data() + 5u, 59u) == 0);
    return true;
}

#if VISE_TEST_WIN64 && defined(VISE_HAS_EARLY_HOOK_CORE_DLL) && VISE_HAS_EARLY_HOOK_CORE_DLL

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

using EarlyRegFn = int(VISE_CALL*)(const vise_early_hook_desc_v1*, uint32_t*);
using EarlyUnregFn = int(VISE_CALL*)(uint32_t);
using BootstrapFn = int(VISE_CALL*)(const wchar_t*);
using ShutdownFn = void(VISE_CALL*)();
using FixtureStateFn = void(VISE_CALL*)(EarlyFixtureState*);
using FixtureUnregAFn = int(VISE_CALL*)();
using TargetFn = int64_t(int64_t);

constexpr std::size_t kSynthAllocSize = 0x2000u;
constexpr uint32_t kSynthPeOffset = 0x80u;
constexpr uint16_t kSynthMachine = 0x8664u;
constexpr uint32_t kSynthTimestamp = 0x5A5A2468u;
constexpr uint16_t kSynthOptHeaderSize = 240u;
constexpr uint16_t kSynthPe32PlusMagic = 0x020Bu;
constexpr uint32_t kSynthImageSize = 0x00125000u;

constexpr uint64_t kEarlyFnARva = 0x1000u;
constexpr uint64_t kEarlyFnBRva = 0x1040u;
constexpr uint64_t kEarlyThunkRva = 0x1080u;
constexpr uint64_t kEarlyFnDRva = 0x10C0u;

constexpr std::string_view kSynthProfileJson = R"json({
  "schema": "vise.profile.v1",
  "build": "0.0.0-earlyhook-test",
  "executable": "earlyhook_synthetic.exe",
  "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
  "pe_image_size": 1200128,
  "coff_timestamp": "0x5A5A2468",
  "validation": {
    "identity": "local_file_verified",
    "integration": "not_verified"
  },
  "host": {
    "adapter": "xinput1_4",
    "approved_runner_builds": []
  },
  "capabilities": []
}
)json";

constexpr std::string_view kStagedIni =
    "[vise]\n"
    "enable_plugin_watch = false\n"
    "tick_hz = 100\n"
    "poll_interval_ms = 10\n"
    "log_level = info\n"
    "enable_luau_watch = false\n"
    "enable_overlay = false\n";

void put_le16(uint8_t* buf, std::size_t off, uint16_t v) noexcept
{
    buf[off] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1u] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

void put_le32(uint8_t* buf, std::size_t off, uint32_t v) noexcept
{
    buf[off] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1u] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    buf[off + 2u] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    buf[off + 3u] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

void write_small_fn(uint8_t* dst, uint8_t add_imm) noexcept
{
    const uint8_t code[] = {
        0x48, 0x89, 0xC8,       // mov rax, rcx
        0x48, 0x83, 0xC0, add_imm, // add rax, imm8
        0x90, 0x90, 0x90, 0x90,
        0x90, 0x90, 0x90, 0x90,
        0xC3,                   // ret
    };
    std::memcpy(dst, code, sizeof(code));
}

TargetFn* g_exe_orig_d = nullptr;

int64_t exe_detour_d(int64_t x)
{
    return g_exe_orig_d(x) + 900;
}

struct ScopedSyntheticPe {
    uint8_t* base = nullptr;
    std::array<uint8_t, 4096> pristine_code{};

    ~ScopedSyntheticPe()
    {
        if (base != nullptr)
            (void)VirtualFree(base, 0, MEM_RELEASE);
    }

    bool create()
    {
        base = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, kSynthAllocSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        CHECK(base != nullptr);

        // Page 0: minimal PE32+ headers.
        base[0] = 'M';
        base[1] = 'Z';
        put_le32(base, 0x3Cu, kSynthPeOffset);
        base[kSynthPeOffset + 0u] = 'P';
        base[kSynthPeOffset + 1u] = 'E';
        base[kSynthPeOffset + 2u] = 0u;
        base[kSynthPeOffset + 3u] = 0u;
        const std::size_t coff = static_cast<std::size_t>(kSynthPeOffset) + 4u;
        put_le16(base, coff + 0u, kSynthMachine);
        put_le32(base, coff + 4u, kSynthTimestamp);
        put_le16(base, coff + 16u, kSynthOptHeaderSize);
        const std::size_t opt = coff + 20u;
        put_le16(base, opt + 0u, kSynthPe32PlusMagic);
        put_le32(base, opt + 56u, kSynthImageSize);

        // Page 1: executable target functions.
        std::memset(base + 0x1000u, 0xCC, 0x1000u);
        write_small_fn(base + kEarlyFnARva, 1u);
        write_small_fn(base + kEarlyFnBRva, 10u);
        write_small_fn(base + kEarlyFnDRva, 30u);
        const uint8_t thunk[] = {0xE9, 0x7B, 0xFF, 0xFF, 0xFF}; // jmp kEarlyFnARva
        std::memcpy(base + kEarlyThunkRva, thunk, sizeof(thunk));
        std::memcpy(pristine_code.data(), base + 0x1000u, pristine_code.size());

        DWORD old_prot = 0;
        CHECK(VirtualProtect(base, 0x1000u, PAGE_READONLY, &old_prot) != 0);
        CHECK(VirtualProtect(base + 0x1000u, 0x1000u, PAGE_EXECUTE_READ, &old_prot) != 0);
        CHECK(FlushInstructionCache(GetCurrentProcess(), base + 0x1000u, 0x1000u) != 0);
        return true;
    }

    TargetFn* fn(uint64_t rva) const noexcept
    {
        return hook_test::void_to_fn_ptr<TargetFn*>(base + rva);
    }
};

struct ScopedTempDir {
    std::filesystem::path path;
    ~ScopedTempDir()
    {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

bool write_text_file(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

bool test_core_dll_early_hooks()
{
    const std::filesystem::path core_path(core_dll_path);
    const std::filesystem::path fixture_path(early_hook_fixture_path);
    HMODULE core_mod = LoadLibraryW(core_path.c_str());
    CHECK(core_mod != nullptr);

    const auto early_reg = reinterpret_cast<EarlyRegFn>(
        reinterpret_cast<void*>(GetProcAddress(core_mod, "vise_core_early_register_hook_v1")));
    const auto early_unreg = reinterpret_cast<EarlyUnregFn>(
        reinterpret_cast<void*>(GetProcAddress(core_mod, "vise_core_early_unregister_hook_v1")));
    const auto bootstrap = reinterpret_cast<BootstrapFn>(
        reinterpret_cast<void*>(GetProcAddress(core_mod, "vise_core_bootstrap")));
    const auto shutdown = reinterpret_cast<ShutdownFn>(
        reinterpret_cast<void*>(GetProcAddress(core_mod, "vise_core_shutdown")));
    CHECK(early_reg != nullptr);
    CHECK(early_unreg != nullptr);
    CHECK(bootstrap != nullptr);
    CHECK(shutdown != nullptr);

    // 1. Before image match: descriptor validation + VISE_ERR_NOT_SUPPORTED.
    {
        uint32_t id = 42u;
        CHECK(early_reg(nullptr, &id) == VISE_ERR_INVALID_ARG && id == 0u);
        vise_early_hook_desc_v1 desc{};
        CHECK(early_reg(&desc, &id) == VISE_ERR_INVALID_ARG); // size 0
        desc.size = sizeof(desc);
        desc.target_rva = kEarlyFnDRva;
        desc.detour = hook_test::fn_ptr_to_void(&exe_detour_d);
        CHECK(early_reg(&desc, nullptr) == VISE_ERR_INVALID_ARG);
        desc.flags = 1u;
        CHECK(early_reg(&desc, &id) == VISE_ERR_INVALID_ARG);
        desc.flags = 0u;
        desc.reserved = 1u;
        CHECK(early_reg(&desc, &id) == VISE_ERR_INVALID_ARG);
        desc.reserved = 0u;
        desc.expected_len = 4u; // null expected with nonzero len
        CHECK(early_reg(&desc, &id) == VISE_ERR_INVALID_ARG);
        const uint8_t dummy[33]{};
        desc.expected = dummy;
        desc.expected_len = 33u; // > 32
        CHECK(early_reg(&desc, &id) == VISE_ERR_INVALID_ARG);
        desc.expected = nullptr;
        desc.expected_len = 0u;

        id = 77u;
        CHECK(early_reg(&desc, &id) == VISE_ERR_NOT_SUPPORTED && id == 0u);
        CHECK(early_unreg(0u) == VISE_ERR_NOT_FOUND);
        CHECK(early_unreg(1u) == VISE_ERR_NOT_FOUND);
    }

    // 2. Stage synthetic PE + profile + early-hook-fixture.asi and boot vise_core.dll.
    ScopedSyntheticPe image;
    CHECK(image.create());
    CHECK(image.fn(kEarlyFnARva)(7) == 8);
    CHECK(image.fn(kEarlyFnBRva)(7) == 17);
    CHECK(image.fn(kEarlyFnDRva)(3) == 33);

    ScopedTempDir root;
    root.path = std::filesystem::temp_directory_path() /
                ("vise_early_hook_test_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(root.path, ec);
    CHECK(std::filesystem::create_directories(root.path / "profiles", ec));
    CHECK(std::filesystem::create_directories(root.path / "plugins", ec));
    CHECK(write_text_file(root.path / "vise.ini", kStagedIni));
    CHECK(write_text_file(root.path / "profiles" / "synthetic.json", kSynthProfileJson));
    // ABI 1.13: vise-vfs's own package root, from plugins/vise-vfs.ini (none in the runner root).
    CHECK(write_text_file(root.path / "plugins" / "vise-vfs.ini", "[vfs]\npackages_dir = vfs-packages\n"));
    std::filesystem::copy_file(fixture_path, root.path / "plugins" / "early-hook-fixture.asi",
                               std::filesystem::copy_options::overwrite_existing, ec);
    CHECK(!ec);

    struct ScopedCoreShutdown {
        ShutdownFn fn = nullptr;
        bool active = false;
        ~ScopedCoreShutdown()
        {
            if (active && fn)
                fn();
        }
    } core_shutdown{shutdown, false};

    CHECK(bootstrap(root.path.c_str()) == 1);
    core_shutdown.active = true;

    // Wait for early-hook-fixture.asi to load and run vise_plugin_start_early.
    HMODULE fixture_mod = nullptr;
    FixtureStateFn get_state = nullptr;
    EarlyFixtureState st{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!fixture_mod)
            fixture_mod = GetModuleHandleW(L"early-hook-fixture.asi");
        if (fixture_mod && !get_state) {
            get_state = reinterpret_cast<FixtureStateFn>(
                reinterpret_cast<void*>(GetProcAddress(fixture_mod, "early_fixture_get_state")));
        }
        if (get_state) {
            get_state(&st);
            if (st.early_ran != 0)
                break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    CHECK(st.early_ran != 0);

    CHECK(st.init_before_early == 0);
    CHECK(st.reg_a_status == VISE_OK && st.id_a >= 1u);
    CHECK(st.reg_b_status == VISE_OK && st.id_b > st.id_a);
    CHECK(st.dup_status == VISE_ERR_ALREADY_REGISTERED);
    CHECK(st.mismatch_status == VISE_ERR_NOT_FOUND);
    // The thunk is a canonical E9, so it chains. Shutdown removes it with the rest.
    CHECK(st.thunk_status == VISE_OK);

    // ABI 1.12: start_early reads VISE's folders and release through the core export.
    CHECK(st.early_info_status == VISE_OK);
    {
        const auto folder = [](const std::filesystem::path& path) {
            std::error_code canonical_ec;
            const auto text = std::filesystem::weakly_canonical(path, canonical_ec).u8string();
            return std::string(reinterpret_cast<const char*>(text.data()), text.size());
        };
        CHECK(std::string(st.early_root) == folder(root.path));
        CHECK(std::string(st.early_plugins) == folder(root.path / "plugins"));
        CHECK(std::string(st.early_version) == VISE_RELEASE_VERSION);
        CHECK(std::string(st.early_vfs_packages) == folder(root.path / "vfs-packages"));
    }
    // The plugin's init runs, and its host_info gives the same.
    for (const auto init_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
         st.init_ran == 0 && std::chrono::steady_clock::now() < init_deadline;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        get_state(&st);
    }
    CHECK(st.init_ran != 0);
    CHECK(st.init_info_status == VISE_OK && st.init_info_same == 1);

    // Early hooks are active immediately!
    CHECK(image.fn(kEarlyFnARva)(7) == 508);
    CHECK(image.fn(kEarlyFnBRva)(7) == 717);
    get_state(&st);
    CHECK(st.calls_a == 1 && st.calls_b == 1);

    // Cross-module unregister from this exe must return VISE_ERR_NOT_FOUND and leave hook live.
    CHECK(early_unreg(st.id_a) == VISE_ERR_NOT_FOUND);
    CHECK(image.fn(kEarlyFnARva)(7) == 508);

    // Owner-module unregister succeeds and double-unregister returns VISE_ERR_NOT_FOUND.
    const auto unreg_a = reinterpret_cast<FixtureUnregAFn>(
        reinterpret_cast<void*>(GetProcAddress(fixture_mod, "early_fixture_unregister_a")));
    CHECK(unreg_a != nullptr);
    CHECK(unreg_a() == VISE_OK);
    CHECK(image.fn(kEarlyFnARva)(7) == 8);
    CHECK(unreg_a() == VISE_ERR_NOT_FOUND);

    // Direct early register/unregister from this exe on fn D + out-of-range RVA rejection.
    {
        vise_early_hook_desc_v1 bad_rva{};
        bad_rva.size = sizeof(bad_rva);
        bad_rva.target_rva = kSynthImageSize;
        bad_rva.detour = hook_test::fn_ptr_to_void(&exe_detour_d);
        uint32_t bad_id = 5u;
        CHECK(early_reg(&bad_rva, &bad_id) == VISE_ERR_INVALID_ARG && bad_id == 0u);

        vise_early_hook_desc_v1 desc_d{};
        desc_d.size = sizeof(desc_d);
        desc_d.target_rva = kEarlyFnDRva;
        desc_d.detour = hook_test::fn_ptr_to_void(&exe_detour_d);
        desc_d.original = reinterpret_cast<void**>(&g_exe_orig_d);
        uint32_t id_d = 0u;
        CHECK(early_reg(&desc_d, &id_d) == VISE_OK && id_d >= 1u);
        CHECK(image.fn(kEarlyFnDRva)(3) == 933);
        CHECK(early_unreg(id_d) == VISE_OK);
        CHECK(image.fn(kEarlyFnDRva)(3) == 33);
        CHECK(early_unreg(id_d) == VISE_ERR_NOT_FOUND);
    }

    // Shutdown cleanly removes remaining early hook B and disables further registration.
    shutdown();
    core_shutdown.active = false;
    CHECK(image.fn(kEarlyFnBRva)(7) == 17);
    CHECK(std::memcmp(image.base + 0x1000u, image.pristine_code.data(),
                      image.pristine_code.size()) == 0);

    vise_early_hook_desc_v1 post{};
    post.size = sizeof(post);
    post.target_rva = kEarlyFnDRva;
    post.detour = hook_test::fn_ptr_to_void(&exe_detour_d);
    uint32_t post_id = 9u;
    CHECK(early_reg(&post, &post_id) == VISE_ERR_NOT_SUPPORTED && post_id == 0u);
    return true;
}

#endif

} // namespace

int main()
{
    if (!test_portable_planner_and_expected())
        return 1;
    if (!EntryHook::supported()) {
        std::puts("early_hook portable ok");
        return 0;
    }
#if VISE_TEST_WIN64 && defined(VISE_HAS_EARLY_HOOK_CORE_DLL) && VISE_HAS_EARLY_HOOK_CORE_DLL
    if (!test_core_dll_early_hooks())
        return 1;
#endif
    std::puts("VISE early hook tests passed");
    return 0;
}
