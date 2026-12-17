#include <vise/subtitle.hpp>

#include <array>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace vise::core;

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr);   \
            return 1;                                                         \
        }                                                                     \
    } while (false)

struct FakeSubtitleData {
    uint32_t next_handle = 100u;
    std::string last_text;
    uint32_t last_duration_ms = 0u;
    int add_calls = 0;
    int remove_calls = 0;
    std::vector<uint32_t> removed_handles;
};

FakeSubtitleData* g_fake_sd = nullptr;
bool g_thread_ready = true;
std::string g_fault_step;
const void* g_fault_target = nullptr;
int g_fault_count = 0;

void* fake_get_data()
{
    return g_fake_sd;
}

uint32_t fake_add(void* sd, uint32_t duration_ms, const char* utf8_text)
{
    if (!sd || sd != g_fake_sd || !utf8_text)
        return 0u;
    auto* const fake = static_cast<FakeSubtitleData*>(sd);
    ++fake->add_calls;
    fake->last_duration_ms = duration_ms;
    fake->last_text = utf8_text;
    return ++fake->next_handle;
}

void fake_remove(void* sd, uint32_t* handle_ptr)
{
    if (!sd || sd != g_fake_sd || !handle_ptr || *handle_ptr == 0u)
        return;
    auto* const fake = static_cast<FakeSubtitleData*>(sd);
    ++fake->remove_calls;
    fake->removed_handles.push_back(*handle_ptr);
    *handle_ptr = 0u;
}

void trigger_fault()
{
#if defined(_WIN32)
    const volatile uintptr_t addr = 0x40u;
    *reinterpret_cast<volatile int*>(addr) = 1;
#else
    std::raise(SIGSEGV);
#endif
}

void* faulting_get_data()
{
    trigger_fault();
    return nullptr;
}

uint32_t faulting_add(void*, uint32_t, const char*)
{
    trigger_fault();
    return 0u;
}

void faulting_remove(void*, uint32_t*)
{
    trigger_fault();
}

bool fake_thread_ready() noexcept
{
    return g_thread_ready;
}

void record_fault(const char* step, const void* target, const FaultReport& report) noexcept
{
    if (report.faulted) {
        g_fault_step = step ? step : "";
        g_fault_target = target;
        ++g_fault_count;
    }
}

int test_prologue_verification()
{
    auto get_bytes = subtitle_get_data_prologue;
    auto add_bytes = subtitle_add_prologue;
    auto remove_bytes = subtitle_remove_prologue;

    CHECK(verify_subtitle_prologues(get_bytes.data(), add_bytes.data(), remove_bytes.data()));

    // Mismatched byte in GetSubtitleData
    {
        auto bad = get_bytes;
        bad[7] = 0x90u;
        CHECK(!verify_subtitle_prologues(bad.data(), add_bytes.data(), remove_bytes.data()));
    }
    // Mismatched RIP-relative singleton expectation
    CHECK(!verify_subtitle_prologues(get_bytes.data(), add_bytes.data(), remove_bytes.data(),
                                     subtitle_get_data_rva, subtitle_singleton_rva + 8u));

    // Mismatched byte in AddSubtitle
    {
        auto bad = add_bytes;
        bad[10] ^= 0xFFu;
        CHECK(!verify_subtitle_prologues(get_bytes.data(), bad.data(), remove_bytes.data()));
    }
    // Mismatched byte in RemoveSubtitle
    {
        auto bad = remove_bytes;
        bad[0] = 0xCCu;
        CHECK(!verify_subtitle_prologues(get_bytes.data(), add_bytes.data(), bad.data()));
    }
    // Null and unreadable pointers must fail safely without crashing
    CHECK(!verify_subtitle_prologues(nullptr, add_bytes.data(), remove_bytes.data()));
    CHECK(!verify_subtitle_prologues(get_bytes.data(), nullptr, remove_bytes.data()));
    CHECK(!verify_subtitle_prologues(get_bytes.data(), add_bytes.data(), nullptr));
    const auto* const bad_ptr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(0x1000u));
    CHECK(!verify_subtitle_prologues(bad_ptr, add_bytes.data(), remove_bytes.data()));

    // resolve_subtitle bounds and error checks
    SubtitleGame game{};
    CHECK(resolve_subtitle(0u, 0x0B06D000u, game) != nullptr);
    CHECK(resolve_subtitle(0x140000000u, 0u, game) != nullptr);
    CHECK(resolve_subtitle(0x140000000u, 0x01000000u, game) != nullptr);
    CHECK(resolve_subtitle(std::numeric_limits<uintptr_t>::max() - 0x1000u, 0x0B06D000u, game) !=
          nullptr);
    CHECK(resolve_subtitle(0x1000u, 0x0B06D000u, game) != nullptr);
    return 0;
}

int test_validation_and_clamping()
{
    CHECK(clamp_subtitle_duration_ms(std::numeric_limits<int32_t>::min()) ==
          static_cast<uint32_t>(subtitle_default_duration_ms));
    CHECK(clamp_subtitle_duration_ms(-500) == static_cast<uint32_t>(subtitle_default_duration_ms));
    CHECK(clamp_subtitle_duration_ms(0) == static_cast<uint32_t>(subtitle_default_duration_ms));
    CHECK(clamp_subtitle_duration_ms(1) == 1u);
    CHECK(clamp_subtitle_duration_ms(2500) == 2500u);
    CHECK(clamp_subtitle_duration_ms(subtitle_max_duration_ms) ==
          static_cast<uint32_t>(subtitle_max_duration_ms));
    CHECK(clamp_subtitle_duration_ms(subtitle_max_duration_ms + 1) ==
          static_cast<uint32_t>(subtitle_max_duration_ms));
    CHECK(clamp_subtitle_duration_ms(std::numeric_limits<int32_t>::max()) ==
          static_cast<uint32_t>(subtitle_max_duration_ms));

    FakeSubtitleData fake{};
    g_fake_sd = &fake;
    g_thread_ready = true;
    g_fault_count = 0;

    SubtitleNative native{};
    native.game.get_data = &fake_get_data;
    native.game.add = &fake_add;
    native.game.remove = &fake_remove;
    native.thread_ready = &fake_thread_ready;
    native.on_fault = &record_fault;

    // Invalid inputs rejected without calling AddSubtitle or disabling subtitles
    CHECK(show_subtitle(native, nullptr, 3000) == 0u);
    CHECK(show_subtitle(native, "", 3000) == 0u);
    CHECK(show_subtitle(native, "     ", 3000) == 0u);
    CHECK(show_subtitle(native, "line1\nline2", 3000) == 0u);
    CHECK(show_subtitle(native, "tab\there", 3000) == 0u);
    CHECK(show_subtitle(native, "bad\x7F" "del", 3000) == 0u);
    CHECK(show_subtitle(native, "\xFF\xFE", 3000) == 0u);
    CHECK(show_subtitle(native, "\xC0\xAF", 3000) == 0u);
    CHECK(show_subtitle(native, "\xED\xA0\x80", 3000) == 0u);
    // Faulting caller text pointer must return 0 without disabling the subsystem
    const auto* const unreadable_text =
        reinterpret_cast<const char*>(static_cast<uintptr_t>(0x1000u));
    CHECK(show_subtitle(native, unreadable_text, 3000) == 0u);
    CHECK(!native.disabled.load());
    CHECK(fake.add_calls == 0);

    // Valid UTF-8 with default duration clamping (<= 0 -> 4000 ms)
    const uint32_t h1 = show_subtitle(native, "Caf\xC3\xA9 \xE2\x80\x94 Vice City", 0);
    CHECK(h1 == 101u);
    CHECK(fake.last_duration_ms == 4000u);
    CHECK(fake.last_text == "Caf\xC3\xA9 \xE2\x80\x94 Vice City");

    // Exact 512-byte string passes untouched with upper clamp (> 30000 -> 30000 ms)
    const std::string exact_512(subtitle_max_text, 'A');
    const uint32_t h2 = show_subtitle(native, exact_512.c_str(), 99999);
    CHECK(h2 == 102u);
    CHECK(fake.last_duration_ms == 30000u);
    CHECK(fake.last_text.size() == subtitle_max_text);
    CHECK(fake.last_text == exact_512);

    // Oversized ASCII string is safely capped at 512 bytes
    const std::string over_600(600u, 'B');
    const uint32_t h3 = show_subtitle(native, over_600.c_str(), 2000);
    CHECK(h3 == 103u);
    CHECK(fake.last_duration_ms == 2000u);
    CHECK(fake.last_text.size() == subtitle_max_text);
    CHECK(fake.last_text == std::string(subtitle_max_text, 'B'));

    // Oversized string with a 3-byte UTF-8 sequence ("\xE2\x80\x94" = em-dash)
    // straddling byte 512 is trimmed cleanly to byte 510 (no broken UTF-8!)
    std::string split_utf8(510u, 'C');
    split_utf8 += "\xE2\x80\x94";
    split_utf8 += "tail";
    const uint32_t h4 = show_subtitle(native, split_utf8.c_str(), 1500);
    CHECK(h4 == 104u);
    CHECK(fake.last_text.size() == 510u);
    CHECK(fake.last_text == std::string(510u, 'C'));

    // Oversized string with an invalid continuation byte at index 511 is rejected
    std::string bad_tail(510u, 'D');
    bad_tail.push_back(static_cast<char>(0xE2u));
    bad_tail.push_back('X');
    bad_tail += "more";
    CHECK(show_subtitle(native, bad_tail.c_str(), 1500) == 0u);
    CHECK(fake.add_calls == 4);

    g_fake_sd = nullptr;
    return 0;
}

int test_handle_tracking_and_clear()
{
    FakeSubtitleData fake{};
    g_fake_sd = nullptr;
    g_thread_ready = true;

    SubtitleNative native{};
    native.game.get_data = &fake_get_data;
    native.game.add = &fake_add;
    native.game.remove = &fake_remove;
    native.thread_ready = &fake_thread_ready;

    // Null SubtitleData singleton fails gracefully
    CHECK(show_subtitle(native, "Waiting for game", 3000) == 0u);
    CHECK(!clear_subtitle(native, 0u));
    CHECK(!clear_subtitle(native, 101u));

    g_fake_sd = &fake;

    // Clearing handle 0 when nothing has been shown yet returns false
    CHECK(!clear_subtitle(native, 0u));
    CHECK(fake.remove_calls == 0);

    // Show two subtitles: last_handle tracks the latest handle
    const uint32_t h1 = show_subtitle(native, "First line", 3000);
    const uint32_t h2 = show_subtitle(native, "Second line", 3000);
    CHECK(h1 == 101u && h2 == 102u);
    CHECK(native.last_handle == h2);

    // Unknown non-zero handles are not reported as cleared and never reach RemoveSubtitle.
    CHECK(!clear_subtitle(native, 0xDEADBEEFu));
    CHECK(fake.remove_calls == 0);
    CHECK(native.last_handle == h2);

    // Explicit clear of an older handle keeps last_handle intact
    CHECK(clear_subtitle(native, h1));
    CHECK(fake.remove_calls == 1 && fake.removed_handles.back() == h1);
    CHECK(native.last_handle == h2);
    // The same handle is now stale.
    CHECK(!clear_subtitle(native, h1));
    CHECK(fake.remove_calls == 1);

    // clear(0) falls back to last_handle and clears tracking
    CHECK(clear_subtitle(native, 0u));
    CHECK(fake.remove_calls == 2 && fake.removed_handles.back() == h2);
    CHECK(native.last_handle == 0u);

    // Second clear(0) is a no-op returning false
    CHECK(!clear_subtitle(native, 0u));
    CHECK(fake.remove_calls == 2);

    // Explicit clear matching last_handle also resets last_handle
    const uint32_t h3 = show_subtitle(native, "Third line", 3000);
    CHECK(h3 == 103u && native.last_handle == h3);
    CHECK(clear_subtitle(native, h3));
    CHECK(native.last_handle == 0u);
    CHECK(!clear_subtitle(native, h3));

    // The ring drops the oldest handle once it is full. The newest stays clearable.
    const int removes_before_ring = fake.remove_calls;
    uint32_t oldest = 0u;
    uint32_t newest = 0u;
    for (uint32_t i = 0u; i < subtitle_tracked_handle_cap + 1u; ++i) {
        const uint32_t issued = show_subtitle(native, "Ring line", 1000);
        CHECK(issued != 0u);
        if (i == 0u)
            oldest = issued;
        newest = issued;
    }
    CHECK(oldest != 0u && newest != oldest);
    CHECK(!clear_subtitle(native, oldest));
    CHECK(fake.remove_calls == removes_before_ring);
    CHECK(clear_subtitle(native, newest));
    CHECK(fake.removed_handles.back() == newest);
    CHECK(!clear_subtitle(native, 0u));

    g_fake_sd = nullptr;
    return 0;
}

int test_native_dispatch_and_fault_isolation()
{
    FakeSubtitleData fake{};
    g_fake_sd = &fake;
    g_thread_ready = true;
    g_fault_count = 0;
    g_fault_step.clear();
    g_fault_target = nullptr;

    SubtitleNative native{};
    native.game.get_data = &fake_get_data;
    native.game.add = &fake_add;
    native.game.remove = &fake_remove;
    native.thread_ready = &fake_thread_ready;
    native.on_fault = &record_fault;

    NativeRegistry registry;
    CHECK(registry.register_native(subtitle_show_native_hash, &subtitle_show_native, &native,
                                   subtitle_show_native_name) == VISE_OK);
    CHECK(registry.register_native(subtitle_clear_native_hash, &subtitle_clear_native, &native,
                                   subtitle_clear_native_name) == VISE_OK);
    CHECK(registry.find_hash_by_name(subtitle_show_native_name) == subtitle_show_native_hash);
    CHECK(registry.find_hash_by_name(subtitle_clear_native_name) == subtitle_clear_native_hash);

    // Argument validation
    NativeCallContext ctx{};
    CHECK(registry.invoke(subtitle_show_native_hash, ctx) == VISE_ERR_INVALID_ARG);
    CHECK(registry.invoke(subtitle_clear_native_hash, ctx) == VISE_ERR_INVALID_ARG);

    ctx.reset();
    ctx.push_u64(uint64_t{UINT32_MAX} + 1ull);
    CHECK(registry.invoke(subtitle_clear_native_hash, ctx) == VISE_ERR_INVALID_ARG);

    // thread_ready gate
    g_thread_ready = false;
    ctx.reset();
    ctx.push_ptr("Blocked off-thread");
    ctx.push_i32(2000);
    CHECK(registry.invoke(subtitle_show_native_hash, ctx) == VISE_ERR_UNAVAILABLE);
    ctx.reset();
    ctx.push_u64(0u);
    CHECK(registry.invoke(subtitle_clear_native_hash, ctx) == VISE_ERR_UNAVAILABLE);
    g_thread_ready = true;

    // Normal show + clear(0) through NativeRegistry
    ctx.reset();
    ctx.push_ptr("Welcome to Leonida.");
    ctx.push_i32(5000);
    CHECK(registry.invoke(subtitle_show_native_hash, ctx) == VISE_OK);
    const uint64_t handle = ctx.return_u64();
    CHECK(handle == 101u);
    CHECK(fake.last_text == "Welcome to Leonida." && fake.last_duration_ms == 5000u);

    ctx.reset();
    ctx.push_u64(0xDEADBEEFu);
    CHECK(registry.invoke(subtitle_clear_native_hash, ctx) == VISE_OK);
    CHECK(ctx.return_u64() == 0u);
    CHECK(fake.removed_handles.empty());

    ctx.reset();
    ctx.push_u64(0u);
    CHECK(registry.invoke(subtitle_clear_native_hash, ctx) == VISE_OK);
    CHECK(ctx.return_u64() == 1u);
    CHECK(fake.removed_handles.size() == 1u && fake.removed_handles[0] == 101u);

    ctx.reset();
    ctx.push_u64(handle);
    CHECK(registry.invoke(subtitle_clear_native_hash, ctx) == VISE_OK);
    CHECK(ctx.return_u64() == 0u);
    CHECK(fake.removed_handles.size() == 1u);

    // Fault in get_data
    {
        SubtitleNative f_native{};
        f_native.game.get_data = &faulting_get_data;
        f_native.game.add = &fake_add;
        f_native.game.remove = &fake_remove;
        f_native.on_fault = &record_fault;
        g_fault_count = 0;
        g_fault_step.clear();

        NativeCallContext fctx{};
        fctx.push_ptr("Fault test");
        fctx.push_i32(3000);
        CHECK(subtitle_show_native(&f_native, fctx) == VISE_ERR_INTERNAL);
        CHECK(fctx.return_u64() == 0u);
        CHECK(f_native.disabled.load());
        CHECK(g_fault_count == 1 && g_fault_step == "get_data");
        CHECK(g_fault_target == reinterpret_cast<const void*>(&faulting_get_data));
        // Once disabled, subsequent calls return VISE_ERR_UNAVAILABLE without faulting again
        CHECK(subtitle_show_native(&f_native, fctx) == VISE_ERR_UNAVAILABLE);
        CHECK(g_fault_count == 1);
    }

    // Fault in add
    {
        SubtitleNative f_native{};
        f_native.game.get_data = &fake_get_data;
        f_native.game.add = &faulting_add;
        f_native.game.remove = &fake_remove;
        f_native.on_fault = &record_fault;
        g_fault_count = 0;
        g_fault_step.clear();

        NativeCallContext fctx{};
        fctx.push_ptr("Fault in add");
        fctx.push_i32(3000);
        CHECK(subtitle_show_native(&f_native, fctx) == VISE_ERR_INTERNAL);
        CHECK(fctx.return_u64() == 0u);
        CHECK(f_native.disabled.load());
        CHECK(g_fault_count == 1 && g_fault_step == "add");
        CHECK(g_fault_target == reinterpret_cast<const void*>(&faulting_add));
    }

    // Fault in remove
    {
        SubtitleNative f_native{};
        f_native.game.get_data = &fake_get_data;
        f_native.game.add = &fake_add;
        f_native.game.remove = &faulting_remove;
        f_native.on_fault = &record_fault;
        f_native.last_handle = 55u;
        f_native.active_handles[0] = 55u;
        g_fault_count = 0;
        g_fault_step.clear();

        NativeCallContext fctx{};
        fctx.push_u64(0u);
        CHECK(subtitle_clear_native(&f_native, fctx) == VISE_ERR_INTERNAL);
        CHECK(fctx.return_u64() == 0u);
        CHECK(f_native.disabled.load());
        CHECK(g_fault_count == 1 && g_fault_step == "remove");
        CHECK(g_fault_target == reinterpret_cast<const void*>(&faulting_remove));
        CHECK(subtitle_clear_native(&f_native, fctx) == VISE_ERR_UNAVAILABLE);
    }

    g_fake_sd = nullptr;
    return 0;
}

} // namespace

int main()
{
    if (test_prologue_verification() != 0)
        return 1;
    if (test_validation_and_clamping() != 0)
        return 1;
    if (test_handle_tracking_and_clear() != 0)
        return 1;
    if (test_native_dispatch_and_fault_isolation() != 0)
        return 1;
    return 0;
}
