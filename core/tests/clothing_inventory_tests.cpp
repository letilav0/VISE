#include <vise/clothing_inventory.hpp>

#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace vise::core;

int g_failures = 0;

void check(bool condition, const char* expr, int line)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void trigger_fault()
{
#if defined(_WIN32)
    const volatile uintptr_t addr = 0x40u;
    *reinterpret_cast<volatile int*>(addr) = 1;
#else
    std::raise(SIGSEGV);
#endif
}

// Synthetic binary-verified 1.0.2.1 layouts.
struct FakeItemInfo {
    uint8_t pad[item_info_hash_offset]{};
    uint32_t item_hash = 0u;
};
static_assert(offsetof(FakeItemInfo, item_hash) == item_info_hash_offset);

struct FakeInventoryItem {
    uint8_t pad0[inv_item_guid_offset]{};
    uint8_t guid[16]{};
    FakeInventoryItem* parent = nullptr;
    FakeItemInfo* info = nullptr;
    uint32_t slot_hash = wardrobe_default_slot_hash;
    uint32_t equipped_flags = 0u;
};
static_assert(offsetof(FakeInventoryItem, guid) == inv_item_guid_offset);
static_assert(offsetof(FakeInventoryItem, parent) == inv_item_parent_offset);
static_assert(offsetof(FakeInventoryItem, info) == inv_item_info_offset);
static_assert(offsetof(FakeInventoryItem, slot_hash) == inv_item_slot_hash_offset);
static_assert(offsetof(FakeInventoryItem, equipped_flags) == inv_item_equipped_flags_offset);

struct FakeExt4Container {
    uint8_t pad0[ext4_items_ptr_offset]{};
    void* const* items = nullptr;
    uint16_t count = 0u;
    uint8_t pad1[ext4_guid_offset - ext4_count_offset - sizeof(uint16_t)]{};
    uint8_t guid[16]{};
};
static_assert(offsetof(FakeExt4Container, items) == ext4_items_ptr_offset);
static_assert(offsetof(FakeExt4Container, count) == ext4_count_offset);
static_assert(offsetof(FakeExt4Container, guid) == ext4_guid_offset);

struct FakeInventory {
    uint8_t pad0[cinventory_ext4_offset]{};
    FakeExt4Container* ext4 = nullptr;
};
static_assert(offsetof(FakeInventory, ext4) == cinventory_ext4_offset);

struct FakePed {
    uint8_t pad0[cped_ecs_id_offset]{};
    uint32_t ecs_id = 0u;
};
static_assert(offsetof(FakePed, ecs_id) == cped_ecs_id_offset);

struct TestHarness {
    FakeInventory local_inv{};
    FakeInventory lucia_inv{};
    FakeInventory other_ped_inv{};
    FakeExt4Container local_ext4{};
    FakeExt4Container lucia_ext4{};
    FakeExt4Container other_ext4{};
    FakePed other_ped{};
    void* inv_mgr_sentinel = nullptr;
    uint32_t no_tx_id = 0xFFFFFFFFu;
    uint64_t tick = 10u;

    std::vector<FakeItemInfo> infos{};
    std::vector<FakeInventoryItem> items{};
    std::vector<void*> local_ptrs{};
    std::vector<void*> lucia_ptrs{};
    std::vector<void*> other_ptrs{};

    int create_calls = 0;
    int enqueue_calls = 0;
    int inventory_by_id_calls = 0;
    uint32_t last_inv_id = 0u;
    void* last_dst_inv = nullptr;
    uint32_t last_created_hash = 0u;
    uint32_t last_created_slot = 0u;
    std::array<uint8_t, 16> last_parent_guid{};
    bool last_notify = false;
    uint32_t last_reason = 0xDEADBEEFu;
    bool fail_create = false;
    bool fail_enqueue_pool = false;
    bool fault_create = false;
    bool fault_enqueue = false;
    uint32_t next_tx_id = 1u;

    int log_warnings = 0;
    std::string last_log{};
    int fault_count = 0;
    std::string last_fault_step{};

    void reset()
    {
        local_inv = {};
        lucia_inv = {};
        other_ped_inv = {};
        local_ext4 = {};
        lucia_ext4 = {};
        other_ext4 = {};
        other_ped = {};
        other_ped.ecs_id = 42u;
        inv_mgr_sentinel = this;
        no_tx_id = 0xFFFFFFFFu;
        tick = 10u;

        infos.clear();
        infos.reserve(64);
        items.clear();
        items.reserve(64);
        local_ptrs.clear();
        lucia_ptrs.clear();
        other_ptrs.clear();

        for (uint8_t i = 0u; i < 16u; ++i)
            local_ext4.guid[i] = static_cast<uint8_t>(0xA0u + i);
        local_inv.ext4 = &local_ext4;
        lucia_inv.ext4 = &lucia_ext4;
        other_ped_inv.ext4 = &other_ext4;

        create_calls = 0;
        enqueue_calls = 0;
        inventory_by_id_calls = 0;
        last_inv_id = 0u;
        last_dst_inv = nullptr;
        last_created_hash = 0u;
        last_created_slot = 0u;
        last_parent_guid.fill(0u);
        last_notify = false;
        last_reason = 0xDEADBEEFu;
        fail_create = false;
        fail_enqueue_pool = false;
        fault_create = false;
        fault_enqueue = false;
        next_tx_id = 1u;
        log_warnings = 0;
        last_log.clear();
        fault_count = 0;
        last_fault_step.clear();
    }

    void push_item(FakeExt4Container& container, std::vector<void*>& ptrs, uint32_t hash,
                   uint32_t slot = wardrobe_default_slot_hash)
    {
        FakeItemInfo info{};
        info.item_hash = hash;
        infos.push_back(info);

        FakeInventoryItem item{};
        item.info = &infos.back();
        item.slot_hash = slot;
        items.push_back(item);

        ptrs.push_back(&items.back());
        container.items = ptrs.data();
        container.count = static_cast<uint16_t>(ptrs.size());
    }
};

TestHarness g_harness{};

void* fake_local_inventory()
{
    return &g_harness.local_inv;
}

void* fake_inventory_from_ecs(uint32_t ecs_id)
{
    return ecs_id == 42u ? &g_harness.other_ped_inv : nullptr;
}

void* fake_ped_from_handle(const uint64_t* handle)
{
    if (!handle)
        return nullptr;
    if (handle[0] == 0x1111222233334444ull && handle[1] == 0x5555666677778888ull)
        return &g_harness.other_ped;
    if (handle[0] == 77u && handle[1] == 0u)
        return &g_harness.other_ped;
    return nullptr;
}

void* fake_inventory_by_id(void* mgr, uint32_t inv_id)
{
    ++g_harness.inventory_by_id_calls;
    g_harness.last_inv_id = inv_id;
    if (mgr != g_harness.inv_mgr_sentinel)
        return nullptr;
    const uint32_t prefix = inv_id & 0xFF000000u;
    if (prefix == 0xC0000000u || prefix == 0xD0000000u || prefix == 0xB0000000u ||
        prefix == 0xA3000000u) {
        return &g_harness.lucia_inv;
    }
    return nullptr;
}

FakeInventoryItem g_created_stub{};

void* fake_create_inv_item(void* dst_inv, uint32_t item_hash, const void* parent_guid,
                           uint32_t slot_hash)
{
    ++g_harness.create_calls;
    g_harness.last_dst_inv = dst_inv;
    g_harness.last_created_hash = item_hash;
    g_harness.last_created_slot = slot_hash;
    if (parent_guid)
        std::memcpy(g_harness.last_parent_guid.data(), parent_guid, 16u);
    if (g_harness.fault_create)
        trigger_fault();
    if (!dst_inv || g_harness.fail_create)
        return nullptr;
    return &g_created_stub;
}

void fake_enqueue_add_item(void*, uint32_t* out_err, void*, bool notify, uint32_t reason)
{
    ++g_harness.enqueue_calls;
    g_harness.last_notify = notify;
    g_harness.last_reason = reason;
    if (g_harness.fault_enqueue)
        trigger_fault();
    if (out_err) {
        *out_err = g_harness.fail_enqueue_pool ? g_harness.no_tx_id : g_harness.next_tx_id++;
    }
}

uint64_t fake_current_tick() noexcept
{
    return g_harness.tick;
}

void fake_log(bool warn, const char* line)
{
    if (warn)
        ++g_harness.log_warnings;
    g_harness.last_log = line ? line : "";
}

void fake_on_fault(const char* step, const void*, const FaultReport&) noexcept
{
    ++g_harness.fault_count;
    g_harness.last_fault_step = step ? step : "";
}

void wire_state(ClothingInventoryNative& state)
{
    state.game.local_inventory = &fake_local_inventory;
    state.game.inventory_from_ecs_id = &fake_inventory_from_ecs;
    state.game.ped_from_handle = &fake_ped_from_handle;
    state.game.inventory_manager = &g_harness.inv_mgr_sentinel;
    state.game.inventory_by_id = &fake_inventory_by_id;
    state.game.create_inv_item = &fake_create_inv_item;
    state.game.enqueue_add_item = &fake_enqueue_add_item;
    state.game.no_transaction_id = &g_harness.no_tx_id;
    state.current_tick = &fake_current_tick;
    state.log = &fake_log;
    state.on_fault = &fake_on_fault;
}

void test_ext4_traversal_and_edge_cases()
{
    g_harness.reset();
    g_harness.push_item(g_harness.local_ext4, g_harness.local_ptrs, 0x11223344u);
    g_harness.push_item(g_harness.local_ext4, g_harness.local_ptrs, 0xAABBCCDDu);
    g_harness.push_item(g_harness.local_ext4, g_harness.local_ptrs, 0xCAFEBABEu);
    g_harness.push_item(g_harness.lucia_ext4, g_harness.lucia_ptrs, 0x55667788u);
    g_harness.push_item(g_harness.other_ext4, g_harness.other_ptrs, 0x99887766u);

    ClothingInventoryNative state{};
    wire_state(state);

    // Local protagonist (ped == 0).
    CHECK(wardrobe_item_count(state, 0u) == 3u);
    CHECK(wardrobe_get_item(state, 0u, 0u) == 0x11223344u);
    CHECK(wardrobe_get_item(state, 0u, 1u) == 0xAABBCCDDu);
    CHECK(wardrobe_get_item(state, 0u, 2u) == 0xCAFEBABEu);
    CHECK(wardrobe_get_item(state, 0u, 3u) == 0u);     // out of bounds
    CHECK(wardrobe_get_item(state, 0u, 9999u) == 0u);  // out of bounds
    CHECK(wardrobe_has_item(state, 0u, 0xAABBCCDDu));
    CHECK(!wardrobe_has_item(state, 0u, 0xDEADBEEFu));
    CHECK(!wardrobe_has_item(state, 0u, 0u));

    // Character inventory ID (0xC0000002 = Lucia).
    CHECK(wardrobe_item_count(state, 0xC0000002u) == 1u);
    CHECK(wardrobe_get_item(state, 0xC0000002u, 0u) == 0x55667788u);
    CHECK(wardrobe_has_item(state, 0xC0000002u, 0x55667788u));

    // 16-byte Ped handle and 1-cell Ped handle.
    CHECK(wardrobe_item_count(state, 0x1111222233334444ull, 0x5555666677778888ull, true) == 1u);
    CHECK(wardrobe_get_item(state, 0x1111222233334444ull, 0u, 0x5555666677778888ull, true) ==
          0x99887766u);
    CHECK(wardrobe_has_item(state, 77u, 0x99887766u));

    // Unknown ped handle returns 0 / false.
    CHECK(wardrobe_item_count(state, 99999u) == 0u);
    CHECK(wardrobe_get_item(state, 99999u, 0u) == 0u);
    CHECK(!wardrobe_has_item(state, 99999u, 0x11223344u));

    // Null item entry / null p_info handled gracefully.
    g_harness.local_ptrs[1] = nullptr;
    CHECK(wardrobe_get_item(state, 0u, 1u) == 0u);
    CHECK(!wardrobe_has_item(state, 0u, 0xAABBCCDDu));
    CHECK(wardrobe_has_item(state, 0u, 0xCAFEBABEu));

    FakeInventoryItem no_info_item{};
    no_info_item.info = nullptr;
    g_harness.local_ptrs[1] = &no_info_item;
    CHECK(wardrobe_get_item(state, 0u, 1u) == 0u);

    // Null Ext4 pointer returns 0 / false.
    g_harness.local_inv.ext4 = nullptr;
    CHECK(wardrobe_item_count(state, 0u) == 0u);
    CHECK(wardrobe_get_item(state, 0u, 0u) == 0u);
    CHECK(!wardrobe_has_item(state, 0u, 0x11223344u));
}

void test_add_item_fallback_dedup_and_rate_limit()
{
    g_harness.reset();
    g_harness.push_item(g_harness.local_ext4, g_harness.local_ptrs, 0x00001000u);

    ClothingInventoryNative state{};
    wire_state(state);

    // Invalid item_hash == 0 rejected without calling game or consuming rate slots.
    CHECK(!wardrobe_add_item(state, 0u, 0u, 0u));
    CHECK(g_harness.create_calls == 0);
    CHECK(g_harness.enqueue_calls == 0);

    // Duplicate item short-circuits to true without calling game or consuming rate slots.
    CHECK(wardrobe_add_item(state, 0u, 0x00001000u, 0u));
    CHECK(g_harness.create_calls == 0);
    CHECK(g_harness.enqueue_calls == 0);

    // slot_hash == 0 falls back to 0xA1212100 (SLOTID_NONE) and passes Ext4 GUID.
    CHECK(wardrobe_add_item(state, 0u, 0x00002001u, 0u));
    CHECK(g_harness.create_calls == 1);
    CHECK(g_harness.enqueue_calls == 1);
    CHECK(g_harness.last_created_hash == 0x00002001u);
    CHECK(g_harness.last_created_slot == wardrobe_default_slot_hash);
    CHECK(g_harness.last_notify == true);
    CHECK(g_harness.last_reason == wardrobe_default_add_reason);
    CHECK(std::memcmp(g_harness.last_parent_guid.data(), g_harness.local_ext4.guid, 16u) == 0);

    // Explicit slot_hash preserved.
    CHECK(wardrobe_add_item(state, 0u, 0x00002002u, 0x12345678u));
    CHECK(g_harness.last_created_slot == 0x12345678u);

    // Grants 3..6 succeed within the same tick (total 6 grants in tick 10).
    for (uint32_t i = 3u; i <= wardrobe_max_grants_per_tick; ++i) {
        CHECK(wardrobe_add_item(state, 0u, 0x00002000u + i, 0u));
    }
    CHECK(g_harness.enqueue_calls == 6);
    CHECK(g_harness.log_warnings == 0);

    // 7th grant in the same tick is rate-limited (returns false and logs warning).
    CHECK(!wardrobe_add_item(state, 0u, 0x00002007u, 0u));
    CHECK(g_harness.enqueue_calls == 6);
    CHECK(g_harness.log_warnings == 1);
    CHECK(g_harness.last_log.find("rate limit") != std::string::npos);

    // Duplicate item still returns true even while rate-limited!
    CHECK(wardrobe_add_item(state, 0u, 0x00001000u, 0u));
    CHECK(g_harness.enqueue_calls == 6);

    // Advancing the tick resets the 6-grant window.
    ++g_harness.tick;
    CHECK(wardrobe_add_item(state, 0u, 0x00002007u, 0u));
    CHECK(g_harness.enqueue_calls == 7);

    // Failed CreateInvItem returns false and refunds the rate slot.
    g_harness.fail_create = true;
    CHECK(!wardrobe_add_item(state, 0u, 0x00002008u, 0u));
    g_harness.fail_create = false;
    // Remaining 5 slots in tick 11 should still succeed.
    for (uint32_t i = 0u; i < 5u; ++i) {
        CHECK(wardrobe_add_item(state, 0u, 0x00003000u + i, 0u));
    }
    CHECK(!wardrobe_add_item(state, 0u, 0x00003099u, 0u));

    // Pool exhaustion reported via *out_err == *no_transaction_id returns false.
    ++g_harness.tick;
    g_harness.fail_enqueue_pool = true;
    CHECK(!wardrobe_add_item(state, 0u, 0x00004001u, 0u));
    g_harness.fail_enqueue_pool = false;

    // Fallback tick advancement (when current_tick is nullptr).
    state.current_tick = nullptr;
    for (uint32_t i = 0u; i < wardrobe_max_grants_per_tick; ++i) {
        CHECK(wardrobe_add_item(state, 0u, 0x00005000u + i, 0u));
    }
    CHECK(!wardrobe_add_item(state, 0u, 0x00005099u, 0u));
    wardrobe_advance_tick(state);
    CHECK(wardrobe_add_item(state, 0u, 0x00005099u, 0u));
}

void test_fault_guard_latches_disabled()
{
    g_harness.reset();
    ClothingInventoryNative state{};
    wire_state(state);
    g_harness.fault_create = true;

    CHECK(!wardrobe_add_item(state, 0u, 0xABCDEF01u, 0u));
    CHECK(state.disabled.load(std::memory_order_acquire));
    CHECK(g_harness.fault_count == 1);
    CHECK(g_harness.last_fault_step == "CreateInvItem");

    // Once latched disabled, further calls do not touch game functions.
    g_harness.fault_create = false;
    const int calls_before = g_harness.create_calls;
    CHECK(!wardrobe_add_item(state, 0u, 0xABCDEF02u, 0u));
    CHECK(wardrobe_item_count(state, 0u) == 0u);
    CHECK(g_harness.create_calls == calls_before);
}

void test_prologue_verification()
{
    CHECK(verify_clothing_inventory_prologues(
        clothing_create_inv_item_prologue_1_0_2_1.data(),
        clothing_create_inv_item_prologue_1_0_2_1.size(),
        clothing_enqueue_add_item_prologue_1_0_2_1.data(),
        clothing_enqueue_add_item_prologue_1_0_2_1.size(),
        clothing_mirror_add_prologue_1_0_2_1.data(),
        clothing_mirror_add_prologue_1_0_2_1.size()));

    // Mismatch in CreateInvItem rejected.
    auto bad_create = clothing_create_inv_item_prologue_1_0_2_1;
    bad_create[7] ^= 0x01u;
    CHECK(!verify_clothing_inventory_prologues(
        bad_create.data(), bad_create.size(),
        clothing_enqueue_add_item_prologue_1_0_2_1.data(),
        clothing_enqueue_add_item_prologue_1_0_2_1.size(),
        clothing_mirror_add_prologue_1_0_2_1.data(),
        clothing_mirror_add_prologue_1_0_2_1.size()));

    // Mismatch in EnqueueAddItem rejected.
    auto bad_enqueue = clothing_enqueue_add_item_prologue_1_0_2_1;
    bad_enqueue[15] ^= 0xFFu;
    CHECK(!verify_clothing_inventory_prologues(
        clothing_create_inv_item_prologue_1_0_2_1.data(),
        clothing_create_inv_item_prologue_1_0_2_1.size(),
        bad_enqueue.data(), bad_enqueue.size(),
        clothing_mirror_add_prologue_1_0_2_1.data(),
        clothing_mirror_add_prologue_1_0_2_1.size()));

    // Mismatch in MirrorAdd rejected.
    auto bad_mirror = clothing_mirror_add_prologue_1_0_2_1;
    bad_mirror[0] = 0x90u;
    CHECK(!verify_clothing_inventory_prologues(
        clothing_create_inv_item_prologue_1_0_2_1.data(),
        clothing_create_inv_item_prologue_1_0_2_1.size(),
        clothing_enqueue_add_item_prologue_1_0_2_1.data(),
        clothing_enqueue_add_item_prologue_1_0_2_1.size(),
        bad_mirror.data(), bad_mirror.size()));

    // Short buffers / null pointers rejected.
    CHECK(!verify_clothing_inventory_prologues(
        nullptr, 16u,
        clothing_enqueue_add_item_prologue_1_0_2_1.data(), 16u,
        clothing_mirror_add_prologue_1_0_2_1.data(), 16u));
    CHECK(!verify_clothing_inventory_prologues(
        clothing_create_inv_item_prologue_1_0_2_1.data(), 8u,
        clothing_enqueue_add_item_prologue_1_0_2_1.data(), 16u,
        clothing_mirror_add_prologue_1_0_2_1.data(), 16u));

    // In-memory resolver check with synthetic image buffer.
    std::array<uint8_t, 512> fake_image{};
    ClothingInventoryOffsets offsets{};
    offsets.local_inventory = 0x020u;
    offsets.inventory_from_ecs_id = 0x040u;
    offsets.ped_from_handle = 0x060u;
    offsets.inventory_by_id = 0x080u;
    offsets.create_inv_item = 0x0A0u;
    offsets.enqueue_add_item = 0x0C0u;
    offsets.mirror_add = 0x0E0u;
    offsets.inventory_manager = 0x100u;
    offsets.no_transaction_id = 0x120u;

    std::memcpy(fake_image.data() + offsets.local_inventory,
                clothing_local_inventory_prologue_1_0_2_1.data(),
                clothing_local_inventory_prologue_1_0_2_1.size());
    std::memcpy(fake_image.data() + offsets.inventory_from_ecs_id,
                clothing_inventory_from_ecs_prologue_1_0_2_1.data(),
                clothing_inventory_from_ecs_prologue_1_0_2_1.size());
    std::memcpy(fake_image.data() + offsets.ped_from_handle,
                clothing_ped_from_handle_prologue_1_0_2_1.data(),
                clothing_ped_from_handle_prologue_1_0_2_1.size());
    std::memcpy(fake_image.data() + offsets.inventory_by_id,
                clothing_inventory_by_id_prologue_1_0_2_1.data(),
                clothing_inventory_by_id_prologue_1_0_2_1.size());
    std::memcpy(fake_image.data() + offsets.create_inv_item,
                clothing_create_inv_item_prologue_1_0_2_1.data(),
                clothing_create_inv_item_prologue_1_0_2_1.size());
    std::memcpy(fake_image.data() + offsets.enqueue_add_item,
                clothing_enqueue_add_item_prologue_1_0_2_1.data(),
                clothing_enqueue_add_item_prologue_1_0_2_1.size());
    std::memcpy(fake_image.data() + offsets.mirror_add,
                clothing_mirror_add_prologue_1_0_2_1.data(),
                clothing_mirror_add_prologue_1_0_2_1.size());

    ClothingInventoryGame resolved{};
    const uintptr_t base = reinterpret_cast<uintptr_t>(fake_image.data());
    CHECK(resolve_clothing_inventory_with_offsets(base, static_cast<uint32_t>(fake_image.size()),
                                                  offsets, resolved) == nullptr);
    CHECK(reinterpret_cast<uintptr_t>(resolved.local_inventory) == base + offsets.local_inventory);
    CHECK(reinterpret_cast<uintptr_t>(resolved.create_inv_item) == base + offsets.create_inv_item);
    CHECK(reinterpret_cast<uintptr_t>(resolved.enqueue_add_item) ==
          base + offsets.enqueue_add_item);
    CHECK(reinterpret_cast<uintptr_t>(resolved.mirror_add) == base + offsets.mirror_add);
    CHECK(reinterpret_cast<uintptr_t>(resolved.inventory_from_ecs_id) ==
          base + offsets.inventory_from_ecs_id);
    CHECK(reinterpret_cast<uintptr_t>(resolved.ped_from_handle) == base + offsets.ped_from_handle);
    CHECK(reinterpret_cast<uintptr_t>(resolved.inventory_by_id) == base + offsets.inventory_by_id);

    // Flip one byte in EnqueueAddItem and confirm resolver refuses.
    fake_image[offsets.enqueue_add_item + 4u] ^= 0x04u;
    ClothingInventoryGame rejected{};
    CHECK(resolve_clothing_inventory_with_offsets(base, static_cast<uint32_t>(fake_image.size()),
                                                  offsets, rejected) != nullptr);
    CHECK(rejected.enqueue_add_item == nullptr);

    // Null base / zero size rejected.
    CHECK(resolve_clothing_inventory(0u, 0x0B06D000u, rejected) != nullptr);
    CHECK(resolve_clothing_inventory(base, 0u, rejected) != nullptr);
}

void test_native_registration_and_dispatch()
{
    g_harness.reset();
    g_harness.push_item(g_harness.local_ext4, g_harness.local_ptrs, 0xDEADC0DEu);
    g_harness.push_item(g_harness.local_ext4, g_harness.local_ptrs, 0xFEEDFACEu);

    ClothingInventoryNative state{};
    wire_state(state);

    NativeRegistry registry;
    CHECK(register_clothing_inventory_natives(registry, state) == VISE_OK);
    CHECK(registry.find_hash_by_name(wardrobe_item_count_native_name) ==
          wardrobe_item_count_native_hash);
    CHECK(registry.find_hash_by_name(wardrobe_get_item_native_name) ==
          wardrobe_get_item_native_hash);
    CHECK(registry.find_hash_by_name(wardrobe_has_item_native_name) ==
          wardrobe_has_item_native_hash);
    CHECK(registry.find_hash_by_name(wardrobe_add_item_native_name) ==
          wardrobe_add_item_native_hash);

    // VISE::_WARDROBE_ITEM_COUNT(0) -> 2
    NativeCallContext count_ctx{};
    CHECK(registry.invoke(wardrobe_item_count_native_hash, count_ctx) == VISE_ERR_INVALID_ARG);
    count_ctx.push_u64(0u);
    CHECK(registry.invoke(wardrobe_item_count_native_hash, count_ctx) == VISE_OK);
    CHECK(count_ctx.return_u64() == 2u);

    // VISE::_WARDROBE_GET_ITEM(0, 1) -> 0xFEEDFACE
    NativeCallContext get_ctx{};
    get_ctx.push_u64(0u);
    CHECK(registry.invoke(wardrobe_get_item_native_hash, get_ctx) == VISE_ERR_INVALID_ARG);
    get_ctx.push_u64(1u);
    CHECK(registry.invoke(wardrobe_get_item_native_hash, get_ctx) == VISE_OK);
    CHECK(get_ctx.return_u64() == 0xFEEDFACEu);

    // VISE::_WARDROBE_HAS_ITEM(0, 0xDEADC0DE) -> true (1), (0, 0x1) -> false (0)
    NativeCallContext has_ctx{};
    has_ctx.push_u64(0u);
    has_ctx.push_u64(0xDEADC0DEu);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, has_ctx) == VISE_OK);
    CHECK(has_ctx.return_i32() == 1);

    has_ctx.reset();
    has_ctx.push_u64(0u);
    has_ctx.push_u64(0x00000001u);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, has_ctx) == VISE_OK);
    CHECK(has_ctx.return_i32() == 0);

    // VISE::_WARDROBE_ADD_ITEM(0, 0xABCD1234, 0) -> true (1), uses 0xA1212100 fallback
    NativeCallContext add_ctx{};
    add_ctx.push_u64(0u);
    add_ctx.push_u64(0xABCD1234u);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_ERR_INVALID_ARG);
    add_ctx.push_u64(0u);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_OK);
    CHECK(add_ctx.return_i32() == 1);
    CHECK(g_harness.last_created_hash == 0xABCD1234u);
    CHECK(g_harness.last_created_slot == wardrobe_default_slot_hash);

    // 2-cell 16B Ped handle invocation through registry.
    g_harness.push_item(g_harness.other_ext4, g_harness.other_ptrs, 0x77778888u);
    NativeCallContext ped16_ctx{};
    ped16_ctx.push_u64(0x1111222233334444ull);
    ped16_ctx.push_u64(0x5555666677778888ull);
    ped16_ctx.push_u64(0x77778888u);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, ped16_ctx) == VISE_OK);
    CHECK(ped16_ctx.return_i32() == 1);
}

void test_bounds_refund_and_two_cell_ped_arity()
{
    g_harness.reset();
    g_harness.push_item(g_harness.local_ext4, g_harness.local_ptrs, 0x11223344u);
    g_harness.push_item(g_harness.lucia_ext4, g_harness.lucia_ptrs, 0x55667788u);
    g_harness.push_item(g_harness.other_ext4, g_harness.other_ptrs, 0x99887766u);

    ClothingInventoryNative state{};
    wire_state(state);

    const uint64_t over_u32 = static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1ull;
    const uint64_t max_u32 = std::numeric_limits<uint32_t>::max();

    // Zero high cell + local / inventory-id prefixes use the one-cell resolver.
    CHECK(wardrobe_item_count(state, 0u, 0u, true) == 1u);
    CHECK(wardrobe_has_item(state, 0xC0000002u, 0x55667788u, 0u, true));
    CHECK(wardrobe_has_item(state, 0xD0123456u, 0x55667788u, 0u, true));
    CHECK(wardrobe_get_item(state, 0xB0ABCDEFu, 0u, 0u, true) == 0x55667788u);
    CHECK(wardrobe_has_item(state, 0xA3000001u, 0x55667788u, 0u, true));
    CHECK(g_harness.last_inv_id == 0xA3000001u);

    // A one-cell ped whose high cell is an explicit zero still resolves.
    CHECK(wardrobe_has_item(state, 77u, 0x99887766u, 0u, true));

    // Values wider than 32 bits are not inventory ids, even if the low half looks like one.
    const int id_calls_before_wide = g_harness.inventory_by_id_calls;
    CHECK(!wardrobe_has_item(state, 0x1C0000002ull, 0x55667788u, 0u, true));
    CHECK(g_harness.inventory_by_id_calls == id_calls_before_wide);

    // A neighbouring prefix is not the inventory domain.
    const int id_calls_before_neighbour = g_harness.inventory_by_id_calls;
    CHECK(!wardrobe_has_item(state, 0xC1000002u, 0x55667788u, 0u, true));
    CHECK(!wardrobe_has_item(state, 0xA4000000u, 0x55667788u, 0u, true));
    CHECK(g_harness.inventory_by_id_calls == id_calls_before_neighbour);

    // A non-zero high cell is a ped handle. It must not fall back to the id in ped_lo.
    const int id_calls_before_hi = g_harness.inventory_by_id_calls;
    const int creates_before_hi = g_harness.create_calls;
    CHECK(!wardrobe_has_item(state, 0xC0000002u, 0x55667788u, 0x1u, true));
    CHECK(wardrobe_item_count(state, 0xC0000002u, 0xDEADBEEFull, true) == 0u);
    CHECK(!wardrobe_add_item(state, 0xD0123456u, 0x0000A11u, 0u, 0x1u, true));
    CHECK(g_harness.inventory_by_id_calls == id_calls_before_hi);
    CHECK(g_harness.create_calls == creates_before_hi);

    // The same id with a zero high cell grants into that inventory.
    CHECK(wardrobe_add_item(state, 0xD0123456u, 0x0000A11u, 0x2222u, 0u, true));
    CHECK(g_harness.last_dst_inv == &g_harness.lucia_inv);
    CHECK(g_harness.last_inv_id == 0xD0123456u);
    CHECK(g_harness.last_created_slot == 0x2222u);

    // A rejected enqueue refunds the rate slot, so the full 6-grant window remains.
    ++g_harness.tick;
    g_harness.fail_enqueue_pool = true;
    CHECK(!wardrobe_add_item(state, 0u, 0x0000B001u, 0u));
    g_harness.fail_enqueue_pool = false;
    for (uint32_t i = 0u; i < wardrobe_max_grants_per_tick; ++i)
        CHECK(wardrobe_add_item(state, 0u, 0x0000B100u + i, 0u));
    CHECK(!wardrobe_add_item(state, 0u, 0x0000B200u, 0u));

    // A faulted submit also returns the slot. Clearing the latch must not find a burned budget.
    ++g_harness.tick;
    g_harness.fault_create = true;
    CHECK(!wardrobe_add_item(state, 0u, 0x0000B301u, 0u));
    CHECK(state.disabled.load(std::memory_order_acquire));
    g_harness.fault_create = false;
    state.disabled.store(false, std::memory_order_release);
    for (uint32_t i = 0u; i < wardrobe_max_grants_per_tick; ++i)
        CHECK(wardrobe_add_item(state, 0u, 0x0000B400u + i, 0u));
    CHECK(!wardrobe_add_item(state, 0u, 0x0000B500u, 0u));

    NativeRegistry registry;
    CHECK(register_clothing_inventory_natives(registry, state) == VISE_OK);

    NativeCallContext has_ctx{};
    has_ctx.push_u64(0u);
    has_ctx.push_u64(over_u32);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, has_ctx) == VISE_ERR_INVALID_ARG);

    NativeCallContext get_over_ctx{};
    get_over_ctx.push_u64(0u);
    get_over_ctx.push_u64(over_u32);
    CHECK(registry.invoke(wardrobe_get_item_native_hash, get_over_ctx) == VISE_ERR_INVALID_ARG);

    has_ctx.reset();
    has_ctx.push_u64(0xC0000002u);
    has_ctx.push_u64(0u);
    has_ctx.push_u64(over_u32);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, has_ctx) == VISE_ERR_INVALID_ARG);

    // UINT32_MAX itself is in range and simply misses.
    has_ctx.reset();
    has_ctx.push_u64(0u);
    has_ctx.push_u64(max_u32);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, has_ctx) == VISE_OK);
    CHECK(has_ctx.return_i32() == 0);

    // Extra zero high cell still resolves the inventory id, and the hash stays in arg 2.
    has_ctx.reset();
    has_ctx.push_u64(0xB0ABCDEFu);
    has_ctx.push_u64(0u);
    has_ctx.push_u64(0x55667788u);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, has_ctx) == VISE_OK);
    CHECK(has_ctx.return_i32() == 1);

    // Non-zero high cell does not get reread as the inventory id in arg 0.
    const int id_calls_before_native_hi = g_harness.inventory_by_id_calls;
    has_ctx.reset();
    has_ctx.push_u64(0xC0000002u);
    has_ctx.push_u64(0x1u);
    has_ctx.push_u64(0x55667788u);
    CHECK(registry.invoke(wardrobe_has_item_native_hash, has_ctx) == VISE_OK);
    CHECK(has_ctx.return_i32() == 0);
    CHECK(g_harness.inventory_by_id_calls == id_calls_before_native_hi);

    NativeCallContext add_ctx{};
    add_ctx.push_u64(0u);
    add_ctx.push_u64(over_u32);
    add_ctx.push_u64(0u);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_ERR_INVALID_ARG);

    add_ctx.reset();
    add_ctx.push_u64(0u);
    add_ctx.push_u64(0x0000C001u);
    add_ctx.push_u64(over_u32);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_ERR_INVALID_ARG);

    add_ctx.reset();
    add_ctx.push_u64(0xC0000002u);
    add_ctx.push_u64(0u);
    add_ctx.push_u64(over_u32);
    add_ctx.push_u64(0u);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_ERR_INVALID_ARG);

    add_ctx.reset();
    add_ctx.push_u64(0u);
    add_ctx.push_u64(0u);
    add_ctx.push_u64(0x0000C002u);
    add_ctx.push_u64(over_u32);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_ERR_INVALID_ARG);

    // A fresh tick: the rejected calls above must not have consumed a grant.
    ++g_harness.tick;
    add_ctx.reset();
    add_ctx.push_u64(0u);
    add_ctx.push_u64(0x0000C003u);
    add_ctx.push_u64(max_u32);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_OK);
    CHECK(add_ctx.return_i32() == 1);
    CHECK(g_harness.last_created_slot == static_cast<uint32_t>(max_u32));

    add_ctx.reset();
    add_ctx.push_u64(0xA3000001u);
    add_ctx.push_u64(0u);
    add_ctx.push_u64(0x0000C004u);
    add_ctx.push_u64(0x44u);
    CHECK(registry.invoke(wardrobe_add_item_native_hash, add_ctx) == VISE_OK);
    CHECK(add_ctx.return_i32() == 1);
    CHECK(g_harness.last_dst_inv == &g_harness.lucia_inv);
    CHECK(g_harness.last_created_slot == 0x44u);
}

} // namespace

int main()
{
    test_ext4_traversal_and_edge_cases();
    test_add_item_fallback_dedup_and_rate_limit();
    test_fault_guard_latches_disabled();
    test_prologue_verification();
    test_native_registration_and_dispatch();
    test_bounds_refund_and_two_cell_ped_arity();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("clothing inventory tests passed\n");
    return 0;
}
