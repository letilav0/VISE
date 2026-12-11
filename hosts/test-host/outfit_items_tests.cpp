// VISE::_GET_OUTFIT_COLLECTION_ITEM driven with fake game functions: an item
// read from the record as "variant << 32 | item hash", the game's lock taken
// and left around every read (also when the read faults), nothing for a dead
// handle, a negative index or an index past the end, argument and thread
// checks, the native turning itself off after a fault, and the hook read from
// code pattern results.

#include <vise/outfit_items.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <utility>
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

constexpr uint32_t live_collection = 0x00030007u; // generation 3, slot 7

// A collection record laid out as the game keeps it.
struct alignas(16) FakeRecord {
    unsigned char bytes[0x80]{};
};

struct Fake {
    FakeRecord record{};
    std::vector<uint32_t> items; // pairs: item hash, variant
    int lock_object = 0;
    int enters = 0;
    int leaves = 0;
    int depth = 0;          // lock held while > 0
    bool read_locked = true; // every record lookup ran with the lock held
    int lookups = 0;
    uint32_t looked_up = 0u;
    bool thread_ok = true;
    bool fault = false;
    int faults = 0;
};

Fake g_fake;

void set_items(std::initializer_list<std::pair<uint32_t, uint32_t>> items)
{
    g_fake.items.clear();
    for (const auto& [hash, variant] : items) {
        g_fake.items.push_back(hash);
        g_fake.items.push_back(variant);
    }
    const auto count = static_cast<uint32_t>(items.size());
    const uint32_t* const data = g_fake.items.empty() ? nullptr : g_fake.items.data();
    std::memcpy(g_fake.record.bytes + outfit_record_count_offset, &count, sizeof(count));
    std::memcpy(g_fake.record.bytes + outfit_record_items_offset, &data, sizeof(data));
}

void set_count(uint32_t count)
{
    std::memcpy(g_fake.record.bytes + outfit_record_count_offset, &count, sizeof(count));
}

void fake_enter(void* lock)
{
    if (lock == &g_fake.lock_object) {
        ++g_fake.enters;
        ++g_fake.depth;
    }
}

void fake_leave(void* lock)
{
    if (lock == &g_fake.lock_object) {
        ++g_fake.leaves;
        --g_fake.depth;
    }
}

const void* fake_record(uint32_t collection)
{
    ++g_fake.lookups;
    g_fake.looked_up = collection;
    if (g_fake.depth <= 0)
        g_fake.read_locked = false;
    if (g_fake.fault) {
#if defined(_WIN32) && defined(_MSC_VER)
        // Only the fault tests set this, under the same guard.
        volatile int* null_ptr = nullptr;
        *null_ptr = 1;
#endif
    }
    return collection == live_collection ? &g_fake.record : nullptr;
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
    set_items({{0xDFE76000u, 0x44E21C90u}, {0xE5783F10u, 0x1E2F0834u}, {0x7D49E472u, 0u}});
}

void make_native(OutfitItemsNative& native)
{
    native.game.lock = &g_fake.lock_object;
    native.game.enter = fake_enter;
    native.game.leave = fake_leave;
    native.game.record = fake_record;
    native.thread_ready = fake_thread_ready;
    native.on_fault = fake_on_fault;
}

bool read_item(OutfitItemsNative& native, uint32_t collection, int32_t index, uint64_t& item)
{
    NativeCallContext ctx;
    ctx.push_u64(collection);
    ctx.push_u64(static_cast<uint32_t>(index));
    if (outfit_collection_item_native(&native, ctx) != VISE_OK || ctx.return_count != 1u)
        return false;
    item = ctx.return_u64(0);
    return true;
}

bool test_reads_every_item()
{
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    uint64_t item = 1u;
    CHECK(read_item(native, live_collection, 0, item));
    CHECK(item == 0x44E21C90DFE76000ull);
    CHECK(read_item(native, live_collection, 1, item));
    CHECK(item == 0x1E2F0834E5783F10ull);
    CHECK(read_item(native, live_collection, 2, item));
    CHECK(item == 0x000000007D49E472ull); // variant 0
    CHECK(read_item(native, live_collection, 3, item));
    CHECK(item == 0u); // past the end
    CHECK(g_fake.looked_up == live_collection);
    CHECK(g_fake.lookups == 4);
    return true;
}

bool test_lock_held_around_every_read()
{
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    uint64_t item = 0u;
    CHECK(read_item(native, live_collection, 0, item));
    CHECK(read_item(native, live_collection, 9, item));
    CHECK(read_item(native, 0x00040007u, 0, item)); // dead handle still takes the lock
    CHECK(g_fake.enters == 3 && g_fake.leaves == 3);
    CHECK(g_fake.depth == 0);
    CHECK(g_fake.read_locked);
    return true;
}

bool test_dead_handle_gives_nothing()
{
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    uint64_t item = 1u;
    CHECK(read_item(native, 0x00040007u, 0, item)); // stale generation
    CHECK(item == 0u);
    CHECK(read_item(native, 0xFFFFFFFFu, 0, item)); // the game's "no collection"
    CHECK(item == 0u);
    CHECK(read_item(native, 0x1234FFFFu, 0, item));
    CHECK(item == 0u);
    CHECK(g_fake.lookups == 1); // 0x...FFFF is never looked up
    return true;
}

bool test_negative_index_touches_nothing()
{
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    uint64_t item = 1u;
    CHECK(read_item(native, live_collection, -1, item));
    CHECK(item == 0u);
    CHECK(read_item(native, live_collection, std::numeric_limits<int32_t>::min(), item));
    CHECK(item == 0u);
    CHECK(g_fake.lookups == 0 && g_fake.enters == 0);
    return true;
}

bool test_empty_or_broken_record()
{
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    set_items({});
    uint64_t item = 1u;
    CHECK(read_item(native, live_collection, 0, item));
    CHECK(item == 0u);

    reset_fake();
    set_count(outfit_record_items_max + 1u); // a misread record: nothing read from it
    CHECK(read_item(native, live_collection, 0, item));
    CHECK(item == 0u);

    reset_fake();
    const uint32_t* const no_items = nullptr;
    std::memcpy(g_fake.record.bytes + outfit_record_items_offset, &no_items, sizeof(no_items));
    CHECK(read_item(native, live_collection, 0, item));
    CHECK(item == 0u);

    // An item hash of 0 is no item, whatever its variant.
    reset_fake();
    set_items({{0u, 0x12345678u}});
    CHECK(read_item(native, live_collection, 0, item));
    CHECK(item == 0u);
    CHECK(g_fake.depth == 0);
    return true;
}

bool test_bad_arguments_touch_nothing()
{
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    NativeCallContext none;
    CHECK(outfit_collection_item_native(&native, none) == VISE_ERR_INVALID_ARG);
    NativeCallContext one;
    one.push_u64(live_collection);
    CHECK(outfit_collection_item_native(&native, one) == VISE_ERR_INVALID_ARG);
    NativeCallContext three;
    three.push_u64(live_collection);
    three.push_u64(0u);
    three.push_u64(0u);
    CHECK(outfit_collection_item_native(&native, three) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.enters == 0 && g_fake.lookups == 0);
    return true;
}

bool test_wrong_thread()
{
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    g_fake.thread_ok = false;
    NativeCallContext ctx;
    ctx.push_u64(live_collection);
    ctx.push_u64(0u);
    CHECK(outfit_collection_item_native(&native, ctx) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.enters == 0 && g_fake.lookups == 0);
    CHECK(!native.disabled.load());
    return true;
}

bool test_not_set_up()
{
    reset_fake();
    NativeCallContext ctx;
    ctx.push_u64(live_collection);
    ctx.push_u64(0u);
    OutfitItemsNative bare; // no game functions
    bare.thread_ready = fake_thread_ready;
    CHECK(outfit_collection_item_native(&bare, ctx) == VISE_ERR_INTERNAL);
    CHECK(outfit_collection_item_native(nullptr, ctx) == VISE_ERR_INTERNAL);
    OutfitItemsNative no_lock;
    make_native(no_lock);
    no_lock.game.lock = nullptr;
    CHECK(outfit_collection_item_native(&no_lock, ctx) == VISE_ERR_INTERNAL);
    OutfitItemsNative no_leave;
    make_native(no_leave);
    no_leave.game.leave = nullptr;
    CHECK(outfit_collection_item_native(&no_leave, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.enters == 0 && g_fake.lookups == 0);
    return true;
}

// A fault while the lock is held still leaves the lock, then turns the native off.
bool test_fault_leaves_the_lock_and_disables()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    OutfitItemsNative native;
    make_native(native);
    g_fake.fault = true;
    NativeCallContext ctx;
    ctx.push_u64(live_collection);
    ctx.push_u64(0u);
    CHECK(outfit_collection_item_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.faults == 1);
    CHECK(g_fake.enters == 1 && g_fake.leaves == 1 && g_fake.depth == 0);
    CHECK(native.disabled.load());

    reset_fake();
    NativeCallContext again;
    again.push_u64(live_collection);
    again.push_u64(0u);
    CHECK(outfit_collection_item_native(&native, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.enters == 0);
#endif
    return true;
}

bool test_fault_latch_outlives_the_state()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    std::atomic<bool> latch{false};
    {
        OutfitItemsNative first;
        make_native(first);
        first.fault_latch = &latch;
        g_fake.fault = true;
        NativeCallContext ctx;
        ctx.push_u64(live_collection);
        ctx.push_u64(0u);
        CHECK(outfit_collection_item_native(&first, ctx) == VISE_ERR_INTERNAL);
        CHECK(latch.load());
    }

    reset_fake();
    OutfitItemsNative restarted;
    make_native(restarted);
    restarted.fault_latch = &latch;
    NativeCallContext again;
    again.push_u64(live_collection);
    again.push_u64(0u);
    CHECK(outfit_collection_item_native(&restarted, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.enters == 0);
#endif
    return true;
}

bool test_resolve()
{
    OutfitItemsHook hook{};
    hook.lock = 0x800u;
    hook.enter = 0x100u;
    hook.leave = 0x200u;
    hook.record = 0x300u;

    OutfitItemsGame game{};
    CHECK(resolve_outfit_items(hook, 0x140000000ull, 0x1000u, game));
    CHECK(reinterpret_cast<uintptr_t>(game.lock) == uintptr_t{0x140000800ull});
    CHECK(reinterpret_cast<uintptr_t>(game.enter) == uintptr_t{0x140000100ull});
    CHECK(reinterpret_cast<uintptr_t>(game.leave) == uintptr_t{0x140000200ull});
    CHECK(reinterpret_cast<uintptr_t>(game.record) == uintptr_t{0x140000300ull});

    OutfitItemsGame untouched{};
    CHECK(!resolve_outfit_items(hook, 0x140000000ull, 0x800u, untouched)); // lock outside
    CHECK(untouched.lock == nullptr && untouched.enter == nullptr);
    hook.leave = 0u;
    CHECK(!resolve_outfit_items(hook, 0x140000000ull, 0x1000u, untouched));
    hook.leave = 0x200u;
    CHECK(!resolve_outfit_items(hook, 0ull, 0x1000u, untouched));
    CHECK(!resolve_outfit_items(hook, std::numeric_limits<uint64_t>::max() - 0x100ull, 0x1000u,
                                untouched));
    CHECK(untouched.lock == nullptr && untouched.record == nullptr);
    return true;
}

bool test_from_located()
{
    LocatorResult located{};
    located.ok = true;
    located.found.push_back({"request", 0x27993D0u});
    located.found.push_back({"lock", 0x7895AB8u});
    located.found.push_back({"enter", 0x4B40u});
    located.found.push_back({"record", 0x2772490u});
    located.found.push_back({"leave", 0x4D9DAB0u});
    OutfitItemsHook hook{};
    CHECK(outfit_items_from_located(located, hook));
    CHECK(hook.lock == 0x7895AB8u);
    CHECK(hook.enter == 0x4B40u);
    CHECK(hook.record == 0x2772490u);
    CHECK(hook.leave == 0x4D9DAB0u);

    LocatorResult partial{};
    partial.ok = true;
    partial.found.push_back({"lock", 0x7895AB8u});
    partial.found.push_back({"enter", 0x4B40u});
    partial.found.push_back({"record", 0x2772490u});
    OutfitItemsHook untouched{};
    CHECK(!outfit_items_from_located(partial, untouched));
    LocatorResult failed{};
    CHECK(!outfit_items_from_located(failed, untouched));
    CHECK(untouched.lock == 0u && untouched.leave == 0u);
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
        {"reads_every_item", test_reads_every_item},
        {"lock_held_around_every_read", test_lock_held_around_every_read},
        {"dead_handle_gives_nothing", test_dead_handle_gives_nothing},
        {"negative_index_touches_nothing", test_negative_index_touches_nothing},
        {"empty_or_broken_record", test_empty_or_broken_record},
        {"bad_arguments_touch_nothing", test_bad_arguments_touch_nothing},
        {"wrong_thread", test_wrong_thread},
        {"not_set_up", test_not_set_up},
        {"fault_leaves_the_lock_and_disables", test_fault_leaves_the_lock_and_disables},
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
