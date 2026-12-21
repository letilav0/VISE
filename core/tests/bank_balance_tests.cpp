#include <vise/cash.hpp>

#include <array>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {

using namespace vise::core;

#define CHECK(expr)                                                         \
    do {                                                                    \
        if (!(expr)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr);   \
            return 1;                                                       \
        }                                                                   \
    } while (false)

struct FakeInventory {
    bool ready = true;
    int64_t wallet = 25;
    int64_t primary = 81;
    int64_t secondary = 19;
    int wallet_reads = 0;
    std::array<int64_t, 4> hud{};
    int broadcasts = 0;
    uint64_t notified = 0;
};

FakeInventory inventory;

int64_t quantity_sum(void* inv, uint32_t item, uint32_t pathset)
{
    if (inv != &inventory || item != 0x7C407083u)
        return -1;
    switch (pathset) {
    case 0x96F2DE61u:
        ++inventory.wallet_reads;
        return inventory.wallet;
    case 0x545AA73Au:
        return inventory.primary;
    case 0x3CC9BCDCu:
        return inventory.secondary;
    default:
        return -1;
    }
}

} // namespace

int main()
{
    CashNative native;
    native.game.local_inventory = []() -> void* { return inventory.ready ? &inventory : nullptr; };
    native.game.quantity_sum = &quantity_sum;
    native.game.get_cash_total = [] { return inventory.wallet; };
    native.game.get_bank_total = [] { return inventory.primary + inventory.secondary; };
    native.game.get_stash_total = [] { return int64_t{15}; };
    native.game.get_all_total = [] { return inventory.wallet + inventory.primary + inventory.secondary + 15; };
    native.game.hud_wallet_updated = [](int64_t total, int64_t cash, int64_t stash, int64_t bank) {
        inventory.hud = {total, cash, stash, bank};
        ++inventory.broadcasts;
    };
    native.notify_field = [](uint64_t field) noexcept {
        inventory.notified = field;
        return true;
    };

    alignas(8) std::array<int32_t, 24> memory{};
    alignas(8) std::array<uint32_t, 8> klass{};
    klass[6] = 0x8DEBFB98u;
    const auto class_address = reinterpret_cast<uintptr_t>(klass.data());
    std::memcpy(&memory[2], &class_address, sizeof(class_address));
    memory[4] = 25;
    memory[5] = 81;
    const uintptr_t start = reinterpret_cast<uintptr_t>(memory.data());
    native.game.script_memory = &start;
    native.game.script_memory_size = sizeof(memory);

    NativeRegistry registry;
    CHECK(registry.register_native(bank_balance_native_hash, &bank_balance_native, &native,
                                   bank_balance_native_name) == VISE_OK);
    CHECK(registry.register_native(lx_bank_native_hash, &bank_balance_native, &native,
                                   lx_bank_native_name) == VISE_OK);
    CHECK(registry.find_hash_by_name(bank_balance_native_name) == bank_balance_native_hash);
    CHECK(registry.find_hash_by_name(lx_bank_native_name) == lx_bank_native_hash);

    NativeCallContext ctx{};
    CHECK(registry.invoke(bank_balance_native_hash, ctx) == VISE_ERR_INVALID_ARG);
    ctx.arg_count = 1u;
    CHECK(registry.invoke(bank_balance_native_hash, ctx) == VISE_OK);
    CHECK(ctx.return_i64() == 100 && inventory.wallet_reads == 0 && inventory.broadcasts == 0);
    CHECK(memory[5] == 81 && inventory.notified == 0u);

    ctx.args[0] = 1u;
    CHECK(registry.invoke(lx_bank_native_hash, ctx) == VISE_OK && ctx.return_i64() == 100);
    const std::array<int64_t, 4> expected{140, 25, 15, 100};
    CHECK(inventory.hud == expected && inventory.broadcasts == 1);
    CHECK(memory[5] == 100 && inventory.notified == reinterpret_cast<uintptr_t>(&memory[5]));
    CHECK(inventory.primary == 81 && inventory.secondary == 19);

    // Two objects with the same wallet make a direct script-field write unsafe.
    std::memcpy(&memory[8], &class_address, sizeof(class_address));
    memory[10] = 25;
    memory[11] = 81;
    inventory.secondary = 20;
    inventory.notified = 0u;
    CHECK(registry.invoke(bank_balance_native_hash, ctx) == VISE_OK && ctx.return_i64() == 101);
    CHECK(memory[5] == 100 && memory[11] == 81 && inventory.notified == 0u);
    CHECK(inventory.broadcasts == 2 && inventory.hud[3] == 101);

    inventory.ready = false;
    CHECK(registry.invoke(lx_bank_native_hash, ctx) == VISE_OK && ctx.return_i64() == -1);
    CHECK(inventory.broadcasts == 2);
    inventory.ready = true;
    ctx.args[0] = 0u;
    inventory.primary = 0;
    inventory.secondary = 0;
    CHECK(registry.invoke(lx_bank_native_hash, ctx) == VISE_OK && ctx.return_i64() == 0);
    inventory.primary = std::numeric_limits<int64_t>::max();
    inventory.secondary = 1;
    CHECK(registry.invoke(bank_balance_native_hash, ctx) == VISE_OK && ctx.return_i64() == -1);

    // -----------------------------------------------------------------------
    // VISE::_BANK_CREDIT & VISE::_BANK_ROOM (BuckMe transaction pipeline)
    // -----------------------------------------------------------------------
    struct FakeBankTx {
        alignas(16) uint8_t inv_bytes[0x200]{};
        alignas(16) uint8_t tx_bytes[0x200]{};
        using DeleteFn = void (*)(uint64_t, uint32_t);
        using AbortFn = void (*)(uint64_t);
        void* vtable[10]{}; // slot 3 deletes, slot 9 aborts (the game's transaction vtable)
        int abort_tx_calls = 0;
        uint32_t no_tx = 0xFFFFFFFFu;
        uint8_t no_item_id[16]{};
        int def_sentinel = 1;
        bool inv_present = true;
        bool inv_ready = true;
        bool find_ok = true;
        int64_t cap_remaining = 15000;
        bool use_heap_slots = false;
        int new_tx_calls = 0;
        int commit_calls = 0;
        int delete_tx_calls = 0;
        int free_calls = 0;
        int make_change_calls = 0;
        int64_t committed_total = 0;
        uint32_t next_tx_id = 42u;
    };
    static FakeBankTx bt{};
    const uint32_t fake_inv_id = 7u;
    const uint64_t fake_storage = 0x200000u;
    const uint64_t fake_query = 0x300000u;
    std::memcpy(bt.inv_bytes + 0x0Cu, &fake_inv_id, sizeof(fake_inv_id));
    std::memcpy(bt.inv_bytes + 0x10u, &fake_storage, sizeof(fake_storage));
    std::memcpy(bt.inv_bytes + 0x198u, &fake_query, sizeof(fake_query));
    bt.vtable[3] = reinterpret_cast<void*>(
        static_cast<FakeBankTx::DeleteFn>([](uint64_t, uint32_t) { ++bt.delete_tx_calls; }));
    bt.vtable[9] = reinterpret_cast<void*>(
        static_cast<FakeBankTx::AbortFn>([](uint64_t) { ++bt.abort_tx_calls; }));
    void* const* vt_ptr = bt.vtable;
    std::memcpy(bt.tx_bytes, &vt_ptr, sizeof(vt_ptr));

    CashNative tx_native;
    tx_native.game.local_inventory = []() -> void* { return bt.inv_present ? bt.inv_bytes : nullptr; };
    tx_native.game.inventory_ready = [](uint32_t id, uint64_t storage) -> uint32_t {
        return (bt.inv_ready && id == 7u && storage == 0x200000u) ? 1u : 0u;
    };
    tx_native.game.item_definition = [](uint32_t pathset) -> const void* {
        return (pathset == 0x545AA73Au) ? &bt.def_sentinel : nullptr;
    };
    tx_native.game.no_transaction_id = &bt.no_tx;
    tx_native.game.bank_no_item_id = bt.no_item_id;
    tx_native.game.bank_new_transaction = [](uint64_t query, uint32_t reason, uint8_t, uint32_t) -> uint64_t {
        if (query != 0x300000u || reason != 0xBC9403C8u)
            return 0u;
        ++bt.new_tx_calls;
        const uint32_t zero = 0u;
        std::memcpy(bt.tx_bytes + 0x16Cu, &zero, sizeof(zero));
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(bt.tx_bytes));
    };
    tx_native.game.bank_find_slots = [](uint64_t query, uint32_t item, int64_t amount,
                                        BankSlotList* out, const void* def, void*) -> uint8_t {
        if (query != 0x300000u || item != 0x7C407083u || def != &bt.def_sentinel || !out)
            return 0u;
        if (!bt.find_ok)
            return 0u;
        const int64_t fit = (bt.cap_remaining > 0) ? (amount < bt.cap_remaining ? amount : bt.cap_remaining) : 0;
        const uint32_t slot_count = (fit > 1000) ? 2u : 1u;
        uint8_t* dst = out->own;
        if (bt.use_heap_slots) {
            dst = new uint8_t[slot_count * bank_slot_entry_size]{};
            out->data = dst;
            out->capacity = slot_count;
        }
        out->count = slot_count;
        const uint64_t k0 = 0x1111u;
        const uint64_t k1 = 0x2222u;
        const uint32_t sid = 9u;
        if (slot_count == 1u) {
            std::memcpy(dst + 0x00u, &k0, sizeof(k0));
            std::memcpy(dst + 0x08u, &k1, sizeof(k1));
            std::memcpy(dst + 0x20u, &fit, sizeof(fit));
            std::memcpy(dst + 0x30u, &sid, sizeof(sid));
        } else {
            const int64_t p0 = fit / 2;
            const int64_t p1 = fit - p0;
            std::memcpy(dst + 0x00u, &k0, sizeof(k0));
            std::memcpy(dst + 0x08u, &k1, sizeof(k1));
            std::memcpy(dst + 0x20u, &p0, sizeof(p0));
            std::memcpy(dst + 0x30u, &sid, sizeof(sid));
            uint8_t* dst1 = dst + bank_slot_entry_size;
            std::memcpy(dst1 + 0x00u, &k0, sizeof(k0));
            std::memcpy(dst1 + 0x08u, &k1, sizeof(k1));
            std::memcpy(dst1 + 0x20u, &p1, sizeof(p1));
            std::memcpy(dst1 + 0x30u, &sid, sizeof(sid));
        }
        return 1u;
    };
    tx_native.game.bank_make_change = [](void* change, uint32_t, int64_t part, const uint8_t*,
                                         uint32_t, uint8_t, uint32_t, const uint8_t*, uint64_t,
                                         uint8_t) {
        ++bt.make_change_calls;
        std::memcpy(change, &part, sizeof(part));
    };
    tx_native.game.bank_add_change = [](uint64_t tx, void* change, uint8_t) {
        int64_t part = 0;
        std::memcpy(&part, change, sizeof(part));
        uint32_t n = 0u;
        std::memcpy(&n, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(tx)) + 0x16Cu,
                    sizeof(n));
        ++n;
        std::memcpy(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(tx)) + 0x16Cu, &n, sizeof(n));
        bt.committed_total += part;
    };
    tx_native.game.bank_free_change = [](void*) {};
    tx_native.game.bank_commit = [](uint64_t, uint32_t* tx_id, uint64_t*) {
        ++bt.commit_calls;
        *tx_id = bt.next_tx_id++;
        bt.cap_remaining -= bt.committed_total;
        if (bt.cap_remaining < 0)
            bt.cap_remaining = 0;
    };
    tx_native.game.bank_free = [](void* ptr) {
        ++bt.free_calls;
        delete[] static_cast<uint8_t*>(ptr);
    };

    CHECK(registry.register_native(bank_credit_native_hash, &bank_credit_native, &tx_native,
                                   bank_credit_native_name) == VISE_OK);
    CHECK(registry.register_native(bank_room_native_hash, &bank_room_native, &tx_native,
                                   bank_room_native_name) == VISE_OK);
    CHECK(registry.find_hash_by_name(bank_credit_native_name) == bank_credit_native_hash);
    CHECK(registry.find_hash_by_name(bank_room_native_name) == bank_room_native_hash);

    // Arg validation.
    NativeCallContext bad_credit{};
    CHECK(registry.invoke(bank_credit_native_hash, bad_credit) == VISE_ERR_INVALID_ARG);
    NativeCallContext bad_room{};
    bad_room.push_u64(1u);
    CHECK(registry.invoke(bank_room_native_hash, bad_room) == VISE_ERR_INVALID_ARG);

    // Dry-run room query does not allocate a transaction or mutate cap.
    NativeCallContext room_ctx{};
    CHECK(registry.invoke(bank_room_native_hash, room_ctx) == VISE_OK);
    CHECK(room_ctx.return_i64() == 15000);
    CHECK(bt.new_tx_calls == 0 && bt.commit_calls == 0 && bt.cap_remaining == 15000);

    // Full credit within story limit.
    NativeCallContext credit_ctx{};
    credit_ctx.push_i64(5000);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK);
    CHECK(credit_ctx.return_i64() == 5000);
    CHECK(bt.commit_calls == 1 && bt.cap_remaining == 10000);

    // Partial credit capped at remaining story limit + heap slot buffer freed.
    bt.committed_total = 0;
    bt.use_heap_slots = true;
    credit_ctx = {};
    credit_ctx.push_i64(25000);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK);
    CHECK(credit_ctx.return_i64() == 10000);
    CHECK(bt.commit_calls == 2 && bt.free_calls == 1 && bt.cap_remaining == 0);

    // Account full: room returns 0, credit returns 0 and deletes unused tx without committing.
    bt.committed_total = 0;
    bt.use_heap_slots = false;
    room_ctx = {};
    CHECK(registry.invoke(bank_room_native_hash, room_ctx) == VISE_OK && room_ctx.return_i64() == 0);
    credit_ctx = {};
    credit_ctx.push_i64(100);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK && credit_ctx.return_i64() == 0);
    CHECK(bt.commit_calls == 2 && bt.delete_tx_calls == 1);

    // Invalid amounts (<= 0 or > cash_max_balance) return -1 without touching inventory.
    credit_ctx = {};
    credit_ctx.push_i64(0);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK && credit_ctx.return_i64() == -1);
    credit_ctx = {};
    credit_ctx.push_i64(-50);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK && credit_ctx.return_i64() == -1);
    credit_ctx = {};
    credit_ctx.push_i64(cash_max_balance + 1);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK && credit_ctx.return_i64() == -1);

    // Not ready / missing inventory returns -1.
    bt.inv_ready = false;
    room_ctx = {};
    CHECK(registry.invoke(bank_room_native_hash, room_ctx) == VISE_OK && room_ctx.return_i64() == -1);
    credit_ctx = {};
    credit_ctx.push_i64(500);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK && credit_ctx.return_i64() == -1);
    bt.inv_ready = true;

    // Fault latch disables both natives cleanly for the session.
    tx_native.bank_tx_faulted.store(true);
    room_ctx = {};
    CHECK(registry.invoke(bank_room_native_hash, room_ctx) == VISE_OK && room_ctx.return_i64() == -1);
    credit_ctx = {};
    credit_ctx.push_i64(500);
    CHECK(registry.invoke(bank_credit_native_hash, credit_ctx) == VISE_OK && credit_ctx.return_i64() == -1);

    // Unresolved game pointers return VISE_ERR_UNAVAILABLE.
    CashNative unresolved{};
    room_ctx = {};
    CHECK(bank_room_native(&unresolved, room_ctx) == VISE_ERR_UNAVAILABLE);
    credit_ctx = {};
    credit_ctx.push_i64(500);
    CHECK(bank_credit_native(&unresolved, credit_ctx) == VISE_ERR_UNAVAILABLE);

    // -----------------------------------------------------------------------
    // VISE::_BANK_DEBIT (BuckMe withdrawal through the game's remove pipeline)
    // -----------------------------------------------------------------------
    struct FakeDebit {
        int64_t stacks[2]{30000, 5000}; // what BuckMe's two stacks hold
        int64_t pending[2]{};            // staged by add_removal, applied only by a commit
        int removals = 0;
        int64_t removed = 0;
        int commits = 0;
        bool commit_ok = true;
        bool add_ok = true;              // false: the game's add takes nothing
        bool book_later = false;         // true: a commit only queues, book() books it
        int64_t queued[2]{};
        const void* def_seen = nullptr;
        bool removal_bad = false;
    };
    static FakeDebit fd{};
    tx_native.bank_tx_faulted.store(false);
    tx_native.game.bank_find_held = [](uint64_t query, uint32_t item, int64_t amount,
                                       BankSlotList* out, const void* def, void*) -> uint8_t {
        fd.def_seen = def;
        if (query != 0x300000u || item != 0x7C407083u || !out)
            return 0u;
        out->count = 2u;
        int64_t left = amount;
        for (uint32_t k = 0u; k < 2u; ++k) {
            uint8_t* entry = out->own + k * bank_slot_entry_size;
            const int64_t part = left < fd.stacks[k] ? left : fd.stacks[k];
            left -= part;
            const uint64_t id = 0xA0u + k;
            std::memcpy(entry + 0x10u, &id, sizeof(id));
            std::memcpy(entry + 0x20u, &part, sizeof(part));
        }
        return 1u;
    };
    tx_native.game.bank_add_removal = [](uint64_t, BankRemoval* removal, uint8_t) -> uint8_t {
        ++fd.removals;
        uint64_t id = 0u;
        std::memcpy(&id, removal->instance, sizeof(id));
        if (removal->item != 0x7C407083u || removal->reason != 0x3B8F078Au ||
            (id != 0xA0u && id != 0xA1u)) {
            fd.removal_bad = true;
            return 0u;
        }
        // The second add fails when add_ok is off, so a debit over both stacks is half added.
        if (!fd.add_ok && id == 0xA1u)
            return 0u;
        fd.pending[id - 0xA0u] += removal->amount;
        return 1u;
    };
    tx_native.game.bank_new_transaction = [](uint64_t query, uint32_t reason, uint8_t,
                                             uint32_t) -> uint64_t {
        if (query != 0x300000u || reason != 0x3B8F078Au)
            return 0u;
        ++bt.new_tx_calls;
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(bt.tx_bytes));
    };
    tx_native.game.bank_commit = [](uint64_t, uint32_t* tx_id, uint64_t*) {
        ++fd.commits;
        if (fd.commit_ok) {
            for (int k = 0; k < 2; ++k) {
                if (fd.book_later)
                    fd.queued[k] += fd.pending[k];
                else
                    fd.stacks[k] -= fd.pending[k];
                fd.removed += fd.pending[k];
            }
            *tx_id = 77u;
        }
        fd.pending[0] = fd.pending[1] = 0; // a refused commit takes nothing
    };
    static int64_t fake_ms = 1000;
    tx_native.clock_ms = [] { return fake_ms; };
    // What BuckMe shows: only what is booked (the lookup does not see queued debits either).
    tx_native.game.get_bank_total = [] { return fd.stacks[0] + fd.stacks[1]; };
    CHECK(tx_native.game.has_bank_debit());
    CHECK(registry.register_native(bank_debit_native_hash, &bank_debit_native, &tx_native,
                                   bank_debit_native_name) == VISE_OK);
    CHECK(registry.find_hash_by_name(bank_debit_native_name) == bank_debit_native_hash);

    NativeCallContext bad_debit{};
    CHECK(registry.invoke(bank_debit_native_hash, bad_debit) == VISE_ERR_INVALID_ARG);

    // Taken from BuckMe's stacks only (its definition given to the search), across both.
    NativeCallContext debit_ctx{};
    debit_ctx.push_i64(32000);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK);
    CHECK(debit_ctx.return_i64() == 32000);
    CHECK(fd.def_seen == &bt.def_sentinel);
    CHECK(fd.removals == 2 && fd.removed == 32000 && fd.commits == 1 && !fd.removal_bad);
    CHECK(fd.stacks[0] == 0 && fd.stacks[1] == 3000);

    // Not enough: nothing taken, no transaction.
    const int tx_before = bt.new_tx_calls;
    debit_ctx = {};
    debit_ctx.push_i64(3001);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == 0);
    CHECK(fd.removals == 2 && fd.commits == 1 && bt.new_tx_calls == tx_before);

    // A commit the game refuses: -1, and nothing is taken.
    fd.commit_ok = false;
    debit_ctx = {};
    debit_ctx.push_i64(1000);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == -1);
    CHECK(fd.commits == 2 && fd.removed == 32000);
    CHECK(fd.stacks[0] == 0 && fd.stacks[1] == 3000);
    fd.commit_ok = true;

    // The same debit again once the game accepts it.
    debit_ctx = {};
    debit_ctx.push_i64(1000);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == 1000);
    CHECK(fd.commits == 3 && fd.removed == 33000 && !fd.removal_bad);
    CHECK(fd.stacks[0] == 0 && fd.stacks[1] == 2000);

    // An add the game refuses: no commit, the transaction aborted and deleted, -1, nothing taken.
    fd.stacks[0] = 500;
    tx_native.debit_pending = false; // the 500 put in by hand would read as the last debit not booked
    fd.add_ok = false;
    const int aborts_before = bt.abort_tx_calls, deletes_before = bt.delete_tx_calls;
    debit_ctx = {};
    debit_ctx.push_i64(1500);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == -1);
    CHECK(fd.commits == 3 && fd.removed == 33000);
    CHECK(bt.abort_tx_calls == aborts_before + 1 && bt.delete_tx_calls == deletes_before + 1);
    fd.pending[0] = fd.pending[1] = 0; // what the aborted transaction held
    CHECK(fd.stacks[0] == 500 && fd.stacks[1] == 2000);
    fd.add_ok = true;

    // Back to back, booked a moment later: the second debit must not pick the same money.
    auto book = [] {
        for (int k = 0; k < 2; ++k) {
            fd.stacks[k] -= fd.queued[k];
            fd.queued[k] = 0;
        }
    };
    fd.stacks[0] = 0;
    fd.stacks[1] = 3000;
    fd.book_later = true;
    debit_ctx = {};
    debit_ctx.push_i64(2000);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == 2000);
    const int commits_b2b = fd.commits;
    debit_ctx = {};
    debit_ctx.push_i64(2000);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == -1);
    CHECK(fd.commits == commits_b2b); // refused before any transaction
    // Held until BuckMe's total is down to 3000 - 2000.
    CHECK(tx_native.debit_pending && tx_native.debit_booked_at == 1000);
    book();
    CHECK(fd.stacks[1] == 1000);
    debit_ctx = {};
    debit_ctx.push_i64(2000);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == 0);
    CHECK(!tx_native.debit_pending);

    // Never seen booked: the hold runs out and debits are taken again.
    debit_ctx = {};
    debit_ctx.push_i64(400);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == 400);
    debit_ctx = {};
    debit_ctx.push_i64(100);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == -1);
    fake_ms += tx_native.debit_hold_ms;
    debit_ctx = {};
    debit_ctx.push_i64(100);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == 100);
    book();
    CHECK(fd.stacks[1] == 500);
    fd.book_later = false;
    tx_native.debit_pending = false;

    // Invalid amounts, not ready, the fault latch.
    for (const int64_t amount : {int64_t{0}, int64_t{-5}, cash_max_balance + 1}) {
        debit_ctx = {};
        debit_ctx.push_i64(amount);
        CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == -1);
    }
    bt.inv_ready = false;
    debit_ctx = {};
    debit_ctx.push_i64(100);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == -1);
    bt.inv_ready = true;
    tx_native.bank_tx_faulted.store(true);
    debit_ctx = {};
    debit_ctx.push_i64(100);
    CHECK(registry.invoke(bank_debit_native_hash, debit_ctx) == VISE_OK && debit_ctx.return_i64() == -1);
    debit_ctx = {};
    debit_ctx.push_i64(100);
    CHECK(bank_debit_native(&unresolved, debit_ctx) == VISE_ERR_UNAVAILABLE);
    return 0;
}
