// VISE::_REQUEST_MODEL_OUTFIT driven with fake game functions: the model's
// list searched for the outfit, what the game sees (model, outfit, the id it
// made, owner, no context, two empty 32-byte callbacks), the request passed
// back as an "h" value or 16 zero bytes, argument and thread checks, the
// native turning itself off after a fault, and the hook read from code pattern
// results.

#include <vise/model_outfits.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <vector>

namespace {

using namespace vise::core;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

constexpr uint64_t officer_model = 0x9A48388B0AD1E29Full;
constexpr uint32_t uniform = 0xDC7E739Bu;
// What the fake game puts in an id after the outfit hash (bytes 4..11).
constexpr unsigned char id_tail[8] = {0x11, 0x22, 0x33, 0x44, 0x04, 0x00, 0x03, 0xFF};

// A model's list of outfits laid out as the game keeps it.
struct FakeList {
    uint32_t unused = 0u;
    uint32_t count = 0u;
    const unsigned char* entries = nullptr;
};

struct Fake {
    std::vector<unsigned char> entries;
    FakeList list{};
    bool model_known = true;
    int list_calls = 0;
    int id_calls = 0;
    int request_calls = 0;
    uint64_t list_model = 0u;
    uint64_t id_model = 0u;
    uint32_t id_outfit = 0u;
    unsigned char requested_id[12]{};
    uint8_t owner = 0u;
    bool context_empty = false;
    bool callbacks_empty = false;
    bool callbacks_distinct = false;
    bool take = true;      // the game takes the request
    bool bad_id = false;   // the game could not make an id
    bool thread_ok = true;
    bool fault = false;
    int faults = 0;
};

Fake g_fake;

void set_outfits(std::initializer_list<uint32_t> outfits)
{
    g_fake.entries.assign(outfits.size() * model_outfit_entry_size, 0xCCu);
    std::size_t i = 0u;
    for (const uint32_t outfit : outfits) {
        std::memcpy(g_fake.entries.data() + i * model_outfit_entry_size, &outfit, sizeof(outfit));
        ++i;
    }
    g_fake.list.count = static_cast<uint32_t>(outfits.size());
    g_fake.list.entries = g_fake.entries.empty() ? nullptr : g_fake.entries.data();
}

bool all_zero(const void* bytes, std::size_t size)
{
    if (!bytes)
        return false;
    const auto* b = static_cast<const unsigned char*>(bytes);
    for (std::size_t i = 0; i < size; ++i) {
        if (b[i] != 0u)
            return false;
    }
    return true;
}

const void* fake_outfits(uint64_t model)
{
    ++g_fake.list_calls;
    g_fake.list_model = model;
    if (g_fake.fault) {
#if defined(_WIN32) && defined(_MSC_VER)
        // Only the fault tests set this, under the same guard.
        volatile int* null_ptr = nullptr;
        *null_ptr = 1;
#endif
    }
    return g_fake.model_known ? &g_fake.list : nullptr;
}

void* fake_outfit_id(void* out, uint64_t model, uint32_t outfit)
{
    ++g_fake.id_calls;
    g_fake.id_model = model;
    g_fake.id_outfit = outfit;
    auto* const bytes = static_cast<unsigned char*>(out);
    if (g_fake.bad_id) {
        // The game's invalid id: outfit hash 0.
        const unsigned char invalid[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0x25, 0x00, 0x03, 0xFF};
        std::memcpy(bytes, invalid, sizeof(invalid));
    } else {
        std::memcpy(bytes, &outfit, sizeof(outfit));
        std::memcpy(bytes + 4, id_tail, sizeof(id_tail));
    }
    return out;
}

void fake_request(void* out, const void* id, uint8_t owner, const void* context,
                  const void* on_loaded, const void* on_failed)
{
    ++g_fake.request_calls;
    std::memcpy(g_fake.requested_id, id, sizeof(g_fake.requested_id));
    g_fake.owner = owner;
    g_fake.context_empty = all_zero(context, 16u);
    g_fake.callbacks_empty = all_zero(on_loaded, 32u) && all_zero(on_failed, 32u);
    g_fake.callbacks_distinct = on_loaded != on_failed;
    // Taken: the id itself. Refused (or an invalid id): the empty request.
    const unsigned char empty[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0x25, 0x00, 0x03, 0xFF};
    const bool valid = std::memcmp(id, "\0\0\0\0", 4) != 0;
    std::memcpy(out, (g_fake.take && valid) ? id : static_cast<const void*>(empty), 12u);
}

bool fake_thread_ready() noexcept
{
    return g_fake.thread_ok;
}

void fake_on_fault(const void*, const FaultReport&) noexcept
{
    ++g_fake.faults;
}

void reset_fake()
{
    g_fake = Fake{};
    set_outfits({0x11111111u, uniform, 0x33333333u});
}

void make_native(ModelOutfitsNative& native)
{
    native.game.outfits = fake_outfits;
    native.game.outfit_id = fake_outfit_id;
    native.game.request = fake_request;
    native.thread_ready = fake_thread_ready;
    native.on_fault = fake_on_fault;
}

void push_call(NativeCallContext& ctx, uint64_t model, uint32_t outfit)
{
    ctx.push_u64(model);
    ctx.push_u64(outfit);
}

bool returned_zero(const NativeCallContext& ctx)
{
    return ctx.return_count == 2u && ctx.return_u64(0) == 0u && ctx.return_u64(1) == 0u;
}

bool test_requests_the_outfit()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    NativeCallContext ctx;
    push_call(ctx, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, ctx) == VISE_OK);
    CHECK(g_fake.list_calls == 1 && g_fake.list_model == officer_model);
    CHECK(g_fake.id_calls == 1 && g_fake.id_model == officer_model && g_fake.id_outfit == uniform);
    CHECK(g_fake.request_calls == 1);
    uint32_t requested = 0u;
    std::memcpy(&requested, g_fake.requested_id, sizeof(requested));
    CHECK(requested == uniform);
    CHECK(std::memcmp(g_fake.requested_id + 4, id_tail, sizeof(id_tail)) == 0);
    CHECK(g_fake.owner == model_outfit_request_owner);
    CHECK(g_fake.context_empty);
    CHECK(g_fake.callbacks_empty);
    CHECK(g_fake.callbacks_distinct);

    // The request as "h": bytes 0..7 in the first cell, 8..11 in the second.
    CHECK(ctx.return_count == 2u);
    unsigned char expected[16]{};
    std::memcpy(expected, &uniform, sizeof(uniform));
    std::memcpy(expected + 4, id_tail, sizeof(id_tail));
    uint64_t lo = 0u;
    uint64_t hi = 0u;
    std::memcpy(&lo, expected, sizeof(lo));
    std::memcpy(&hi, expected + 8, sizeof(hi));
    CHECK(ctx.return_u64(0) == lo);
    CHECK(ctx.return_u64(1) == hi);
    CHECK((ctx.return_u64(1) >> 32) == 0u);
    return true;
}

bool test_outfit_not_on_the_model()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    NativeCallContext ctx;
    push_call(ctx, officer_model, 0x3F4D392Bu);
    CHECK(model_outfit_request_native(&native, ctx) == VISE_OK);
    CHECK(g_fake.list_calls == 1);
    CHECK(g_fake.id_calls == 0 && g_fake.request_calls == 0);
    CHECK(returned_zero(ctx));
    CHECK(!native.disabled.load());
    return true;
}

bool test_unknown_model()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    g_fake.model_known = false;
    NativeCallContext ctx;
    push_call(ctx, 0x0123456789ABCDEFull, uniform);
    CHECK(model_outfit_request_native(&native, ctx) == VISE_OK);
    CHECK(g_fake.list_calls == 1);
    CHECK(g_fake.id_calls == 0 && g_fake.request_calls == 0);
    CHECK(returned_zero(ctx));
    return true;
}

bool test_empty_or_oversized_list()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    set_outfits({});
    NativeCallContext empty;
    push_call(empty, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, empty) == VISE_OK);
    CHECK(returned_zero(empty));

    reset_fake();
    g_fake.list.count = model_outfit_list_max + 1u; // a misread: not searched
    NativeCallContext huge;
    push_call(huge, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, huge) == VISE_OK);
    CHECK(returned_zero(huge));

    reset_fake();
    g_fake.list.entries = nullptr;
    NativeCallContext no_entries;
    push_call(no_entries, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, no_entries) == VISE_OK);
    CHECK(returned_zero(no_entries));
    CHECK(g_fake.request_calls == 0);
    return true;
}

bool test_refused_request()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    g_fake.take = false;
    NativeCallContext ctx;
    push_call(ctx, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, ctx) == VISE_OK);
    CHECK(g_fake.request_calls == 1);
    CHECK(returned_zero(ctx));

    // An id the game could not make comes back as the empty request too.
    reset_fake();
    g_fake.bad_id = true;
    NativeCallContext bad;
    push_call(bad, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, bad) == VISE_OK);
    CHECK(returned_zero(bad));
    return true;
}

bool test_zero_model_or_outfit_touch_nothing()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    NativeCallContext no_model;
    push_call(no_model, 0u, uniform);
    CHECK(model_outfit_request_native(&native, no_model) == VISE_OK);
    CHECK(returned_zero(no_model));
    NativeCallContext no_outfit;
    push_call(no_outfit, officer_model, 0u);
    CHECK(model_outfit_request_native(&native, no_outfit) == VISE_OK);
    CHECK(returned_zero(no_outfit));
    CHECK(g_fake.list_calls == 0);
    return true;
}

bool test_bad_arguments_touch_nothing()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    NativeCallContext none;
    CHECK(model_outfit_request_native(&native, none) == VISE_ERR_INVALID_ARG);
    NativeCallContext one;
    one.push_u64(officer_model);
    CHECK(model_outfit_request_native(&native, one) == VISE_ERR_INVALID_ARG);
    NativeCallContext three;
    push_call(three, officer_model, uniform);
    three.push_u64(1u);
    CHECK(model_outfit_request_native(&native, three) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.list_calls == 0);
    return true;
}

bool test_wrong_thread()
{
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    g_fake.thread_ok = false;
    NativeCallContext ctx;
    push_call(ctx, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, ctx) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.list_calls == 0);
    CHECK(!native.disabled.load());
    return true;
}

bool test_not_set_up()
{
    reset_fake();
    ModelOutfitsNative native; // no game functions
    native.thread_ready = fake_thread_ready;
    NativeCallContext ctx;
    push_call(ctx, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(model_outfit_request_native(nullptr, ctx) == VISE_ERR_INTERNAL);
    ModelOutfitsNative partial;
    make_native(partial);
    partial.game.request = nullptr;
    CHECK(model_outfit_request_native(&partial, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.list_calls == 0);
    return true;
}

bool test_fault_disables()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    ModelOutfitsNative native;
    make_native(native);
    g_fake.fault = true;
    NativeCallContext ctx;
    push_call(ctx, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.faults == 1);
    CHECK(native.disabled.load());

    reset_fake();
    NativeCallContext again;
    push_call(again, officer_model, uniform);
    CHECK(model_outfit_request_native(&native, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.list_calls == 0);
#endif
    return true;
}

// A core restart inside the same game builds a new state; the latch it is
// given keeps the native off after a fault.
bool test_fault_latch_outlives_the_state()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    std::atomic<bool> latch{false};
    {
        ModelOutfitsNative first;
        make_native(first);
        first.fault_latch = &latch;
        g_fake.fault = true;
        NativeCallContext ctx;
        push_call(ctx, officer_model, uniform);
        CHECK(model_outfit_request_native(&first, ctx) == VISE_ERR_INTERNAL);
        CHECK(latch.load());
    }

    reset_fake();
    ModelOutfitsNative restarted;
    make_native(restarted);
    restarted.fault_latch = &latch;
    NativeCallContext again;
    push_call(again, officer_model, uniform);
    CHECK(model_outfit_request_native(&restarted, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.list_calls == 0);
#endif
    return true;
}

bool test_resolve()
{
    ModelOutfitsHook hook{};
    hook.outfits = 0x100u;
    hook.outfit_id = 0x200u;
    hook.request = 0x300u;

    ModelOutfitsGame game{};
    CHECK(resolve_model_outfits(hook, 0x140000000ull, 0x1000u, game));
    CHECK(reinterpret_cast<uintptr_t>(game.outfits) == uintptr_t{0x140000100ull});
    CHECK(reinterpret_cast<uintptr_t>(game.outfit_id) == uintptr_t{0x140000200ull});
    CHECK(reinterpret_cast<uintptr_t>(game.request) == uintptr_t{0x140000300ull});

    ModelOutfitsGame untouched{};
    CHECK(!resolve_model_outfits(hook, 0x140000000ull, 0x300u, untouched)); // request outside
    CHECK(untouched.outfits == nullptr && untouched.request == nullptr);
    hook.outfit_id = 0u;
    CHECK(!resolve_model_outfits(hook, 0x140000000ull, 0x1000u, untouched));
    CHECK(untouched.outfits == nullptr);
    hook.outfit_id = 0x200u;
    CHECK(!resolve_model_outfits(hook, 0ull, 0x1000u, untouched));
    CHECK(!resolve_model_outfits(hook, std::numeric_limits<uint64_t>::max() - 0x100ull, 0x1000u,
                                 untouched));
    CHECK(untouched.outfits == nullptr && untouched.outfit_id == nullptr);
    return true;
}

bool test_from_located()
{
    LocatorResult located{};
    located.ok = true;
    located.found.push_back({"from_model", 0x3E98E80u});
    located.found.push_back({"outfits", 0xFB4C70u});
    located.found.push_back({"outfit_id", 0x27946F0u});
    located.found.push_back({"outfit_task", 0x3E987A0u});
    located.found.push_back({"request", 0x7A0E80u});
    ModelOutfitsHook hook{};
    CHECK(model_outfits_from_located(located, hook));
    CHECK(hook.outfits == 0xFB4C70u);
    CHECK(hook.outfit_id == 0x27946F0u);
    CHECK(hook.request == 0x7A0E80u);

    LocatorResult partial{};
    partial.ok = true;
    partial.found.push_back({"outfits", 0xFB4C70u});
    partial.found.push_back({"request", 0x7A0E80u});
    ModelOutfitsHook untouched{};
    CHECK(!model_outfits_from_located(partial, untouched));
    LocatorResult failed{};
    CHECK(!model_outfits_from_located(failed, untouched));
    CHECK(untouched.outfits == 0u && untouched.request == 0u);
    return true;
}

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"requests_the_outfit", test_requests_the_outfit},
        {"outfit_not_on_the_model", test_outfit_not_on_the_model},
        {"unknown_model", test_unknown_model},
        {"empty_or_oversized_list", test_empty_or_oversized_list},
        {"refused_request", test_refused_request},
        {"zero_model_or_outfit_touch_nothing", test_zero_model_or_outfit_touch_nothing},
        {"bad_arguments_touch_nothing", test_bad_arguments_touch_nothing},
        {"wrong_thread", test_wrong_thread},
        {"not_set_up", test_not_set_up},
        {"fault_disables", test_fault_disables},
        {"fault_latch_outlives_the_state", test_fault_latch_outlives_the_state},
        {"resolve", test_resolve},
        {"from_located", test_from_located},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("%s: %s\n", test.name, ok ? "ok" : "FAILED");
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
