#include <vise/cash.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace vise::core;

namespace {

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            return false;                                                             \
        }                                                                             \
    } while (0)

constexpr uint32_t wallet = 0x96F2DE61u;
constexpr uint32_t bank = 0x545AA73Au;
constexpr uint32_t stash = 0xA1768710u;
constexpr uint32_t currency_cash = 0x7C407083u;

struct Item {
    uint8_t pad[0x18]{};
    int64_t quantity = 0;
};

struct Fake {
    int inventory = 0;
    bool has_inventory = true;
    Item wallet_item{};
    Item bank_item{};
    int wallet_def = 0;
    int bank_def = 0;
    std::vector<uint64_t> notified;
    std::vector<std::string> lines;
    // Script memory: a money object (class pointer, wallet, bank) among other cells.
    alignas(8) std::array<int32_t, 64> memory{};
    alignas(8) std::array<uint8_t, 0x20> money_class{};
    uintptr_t memory_base = 0u;
};

Fake g;

void* fake_inventory()
{
    return g.has_inventory ? &g.inventory : nullptr;
}

const void* fake_definition(uint32_t pathset)
{
    if (pathset == wallet)
        return &g.wallet_def;
    if (pathset == bank)
        return &g.bank_def;
    return nullptr;
}

// The context's first field is where the first matching item goes.
void fake_for_each(void* inventory, const void* definition, void* context)
{
    if (inventory != &g.inventory)
        return;
    Item** out = nullptr;
    std::memcpy(&out, context, sizeof(out));
    uint32_t name = 0u;
    std::memcpy(&name, static_cast<const uint8_t*>(context) + 0x0Cu, sizeof(name));
    if (name != currency_cash)
        return;
    if (definition == &g.wallet_def)
        *out = &g.wallet_item;
    else if (definition == &g.bank_def)
        *out = &g.bank_item;
}

int64_t fake_quantity_sum(void* inventory, uint32_t item, uint32_t pathset)
{
    if (inventory != &g.inventory || item != currency_cash)
        return 0;
    return pathset == wallet ? g.wallet_item.quantity : pathset == bank ? g.bank_item.quantity : 0;
}

bool fake_notify(uint64_t field) noexcept
{
    g.notified.push_back(field);
    return true;
}

void fake_log(bool, const char* line)
{
    g.lines.emplace_back(line);
}

// The money object at cells 10 (class pointer), 12 (wallet) and 13 (bank).
void put_money_object(int32_t shown_wallet, int32_t shown_bank)
{
    const uint32_t type = 0x8DEBFB98u;
    std::memcpy(g.money_class.data() + 0x18u, &type, sizeof(type));
    const uint8_t* klass = g.money_class.data();
    std::memcpy(&g.memory[10], &klass, sizeof(klass));
    g.memory[12] = shown_wallet;
    g.memory[13] = shown_bank;
}

void reset(CashNative& native, int64_t wallet_quantity, int64_t bank_quantity)
{
    g.has_inventory = true;
    g.wallet_item.quantity = wallet_quantity;
    g.bank_item.quantity = bank_quantity;
    g.notified.clear();
    g.lines.clear();
    g.memory.fill(0);
    // Another object with the same totals but no money class comes first.
    g.memory[4] = static_cast<int32_t>(wallet_quantity);
    g.memory[5] = static_cast<int32_t>(bank_quantity);
    put_money_object(static_cast<int32_t>(wallet_quantity), static_cast<int32_t>(bank_quantity));
    g.memory_base = reinterpret_cast<uintptr_t>(g.memory.data());
    native.game.local_inventory = &fake_inventory;
    native.game.item_definition = &fake_definition;
    native.game.for_each = &fake_for_each;
    native.game.find_first = nullptr;
    native.game.quantity_sum = &fake_quantity_sum;
    native.game.script_memory = &g.memory_base;
    native.game.script_memory_size = sizeof(g.memory);
    native.notify_field = &fake_notify;
    native.log = &fake_log;
    native.money_field.store(0u);
}

int64_t add_cash(CashNative& native, uint32_t pathset, int64_t delta, vise_status_t* status = nullptr)
{
    NativeCallContext ctx;
    ctx.push_u64(pathset);
    ctx.push_i64(delta);
    const vise_status_t result = cash_native(&native, ctx);
    if (status)
        *status = result;
    return result == VISE_OK ? ctx.return_i64() : -2;
}

uint64_t cell_address(std::size_t index)
{
    return reinterpret_cast<uintptr_t>(&g.memory[index]);
}

bool test_wallet_booking_refreshes_display()
{
    CashNative native;
    reset(native, 100, 500);
    CHECK(add_cash(native, wallet, 50) == 150);
    CHECK(g.wallet_item.quantity == 150);
    CHECK(g.memory[12] == 150 && g.memory[13] == 500);
    CHECK(g.memory[4] == 100); // the look-alike without the money class is left alone
    CHECK(g.notified.size() == 1u && g.notified[0] == cell_address(12));
    CHECK(native.money_field.load() == cell_address(13));
    return true;
}

bool test_bank_takes_and_clamps()
{
    CashNative native;
    reset(native, 100, 500);
    CHECK(add_cash(native, bank, -1000) == 0);
    CHECK(g.bank_item.quantity == 0);
    CHECK(g.memory[12] == 100 && g.memory[13] == 0);
    CHECK(g.notified.size() == 1u && g.notified[0] == cell_address(13));
    CHECK(add_cash(native, bank, cash_max_balance) == cash_max_balance);
    CHECK(add_cash(native, bank, 5) == cash_max_balance);
    CHECK(g.memory[13] == cash_max_balance);
    CHECK(add_cash(native, bank, std::numeric_limits<int64_t>::min()) == 0);
    CHECK(g.bank_item.quantity == 0);
    return true;
}

bool test_zero_delta_only_reads()
{
    CashNative native;
    reset(native, 100, 500);
    CHECK(add_cash(native, bank, 0) == 500);
    CHECK(g.bank_item.quantity == 500);
    CHECK(g.notified.empty());
    return true;
}

bool test_missing_bucket_or_inventory()
{
    CashNative native;
    reset(native, 100, 500);
    CHECK(add_cash(native, stash, 10) == -1);
    g.has_inventory = false;
    CHECK(add_cash(native, wallet, 10) == -1);
    CHECK(g.wallet_item.quantity == 100);
    CHECK(g.notified.empty());
    return true;
}

// The game drops the wallet's CURRENCY_CASH item at $0 (issue #257): a read
// or a take must report $0 so the menu's transfer can plan into the wallet,
// while an add without the credit transaction still reports failure.
void empty_wallet_for_each(void* inventory, const void* definition, void* context)
{
    if (definition == &g.wallet_def)
        return;
    fake_for_each(inventory, definition, context);
}

bool test_empty_wallet_reads_zero()
{
    CashNative native;
    reset(native, 0, 92000);
    native.game.for_each = &empty_wallet_for_each;
    CHECK(add_cash(native, wallet, 0) == 0);
    CHECK(add_cash(native, wallet, -10) == 0);
    CHECK(g.notified.empty());
    CHECK(add_cash(native, wallet, 10000) == -1);
    CHECK(g.lines.size() == 1u && g.lines[0].find("no cash item") != std::string::npos);
    CHECK(add_cash(native, bank, 0) == 92000);
    g.has_inventory = false;
    CHECK(add_cash(native, wallet, 0) == -1);
    return true;
}

bool test_display_not_holding_totals_is_left_alone()
{
    CashNative native;
    reset(native, 100, 500);
    put_money_object(90, 500); // the display shows something else
    g.memory[4] = 0;
    CHECK(add_cash(native, wallet, 50) == 150);
    CHECK(g.memory[12] == 90);
    CHECK(g.notified.empty());
    CHECK(g.lines.size() == 1u && g.lines[0].find("not refreshed") != std::string::npos);
    return true;
}

bool test_reused_display_field_is_left_alone()
{
    CashNative native;
    reset(native, 100, 500);
    CHECK(add_cash(native, wallet, 50) == 150);
    CHECK(native.money_field.load() == cell_address(13));
    g.memory[10] = 0;
    g.memory[11] = 0;

    CHECK(add_cash(native, wallet, 50) == 200);
    CHECK(g.memory[12] == 150 && g.memory[13] == 500);
    CHECK(g.notified.size() == 1u);
    CHECK(native.money_field.load() == 0u);
    return true;
}

bool test_args_and_unresolved()
{
    CashNative native;
    vise_status_t status = VISE_OK;
    CHECK(add_cash(native, wallet, 1, &status) == -2 && status == VISE_ERR_UNAVAILABLE);
    reset(native, 100, 500);
    NativeCallContext ctx;
    ctx.push_u64(wallet);
    CHECK(cash_native(&native, ctx) == VISE_ERR_INVALID_ARG);
    alignas(16) std::array<uint8_t, 64> image{};
    CashGame game{};
    CHECK(resolve_cash(0u, game) != nullptr);
    CHECK(resolve_cash(reinterpret_cast<uintptr_t>(image.data()) - 0x2EDE700u, game) != nullptr);
    CHECK(game.local_inventory == nullptr);
    return true;
}

struct MultiStackFixture {
    Item bank_tier1{};
    Item bank_tier2{};
    struct Element {
        uint8_t pad[0x08]{};
        const void* list = nullptr;
        uint16_t count = 0u;
    };
    Element elem1{};
    Element elem2{};
    int hud_calls = 0;
    int64_t hud_cash = 0;
    int pay_calls = 0;
    int64_t pay_amount = 0;
    uint32_t no_tx = 0xFFFFFFFFu;
    uint8_t fake_inv[0x200]{};
};

MultiStackFixture g_ms;

void* ms_item_lookup(const void* list, uint16_t count, uint32_t name, uint32_t)
{
    if (name != currency_cash || count == 0u)
        return nullptr;
    return const_cast<void*>(list);
}

void ms_for_each(void*, const void* def, void* context)
{
    if (def != &g.bank_def)
        return;
    using InvokeFn = uint32_t (*)(void*, const void*, uint32_t);
    InvokeFn invoke = nullptr;
    std::memcpy(&invoke, static_cast<const uint8_t*>(context) + 0x50u, sizeof(invoke));
    if (!invoke)
        return;
    (void)invoke(context, &g_ms.elem1, 1u);
    (void)invoke(context, &g_ms.elem2, 2u);
}

void ms_pay_credit(uint64_t query, uint32_t* tx_id, uint32_t item, int64_t amount,
                   uint32_t, const uint8_t*)
{
    if (query != 0x123456u || item != currency_cash)
        return;
    ++g_ms.pay_calls;
    g_ms.pay_amount = amount;
    *tx_id = 42u;
}

int64_t ms_zero() { return 0; }
int64_t ms_cash() { return g_ms.pay_amount; }
void ms_hud(int64_t, int64_t cash, int64_t, int64_t)
{
    ++g_ms.hud_calls;
    g_ms.hud_cash = cash;
}

bool test_multistack_bank_and_empty_wallet_credit()
{
    g_ms = {};
    g_ms.bank_tier1.quantity = 15000;
    g_ms.bank_tier2.quantity = 5000;
    g_ms.elem1.list = &g_ms.bank_tier1;
    g_ms.elem1.count = 1u;
    g_ms.elem2.list = &g_ms.bank_tier2;
    g_ms.elem2.count = 1u;

    CashNative native;
    reset(native, 0, 20000);
    native.game.for_each = &ms_for_each;
    native.game.item_lookup = &ms_item_lookup;
    // Positive delta goes into highest-tier Bank stack (tier2), leaving tier1 untouched.
    CHECK(add_cash(native, bank, 10000) == 30000);
    CHECK(g_ms.bank_tier1.quantity == 15000);
    CHECK(g_ms.bank_tier2.quantity == 15000);
    // Negative delta drains from tier2 first, then tier1.
    CHECK(add_cash(native, bank, -20000) == 10000);
    CHECK(g_ms.bank_tier2.quantity == 0);
    CHECK(g_ms.bank_tier1.quantity == 10000);

    // Empty ($0) wallet with 0 stacks falls back to pay_credit and broadcasts native HUD update.
    const uint64_t fake_query = 0x123456u;
    std::memcpy(g_ms.fake_inv + 0x198u, &fake_query, sizeof(fake_query));
    native.game.local_inventory = []() -> void* { return g_ms.fake_inv; };
    native.game.pay_credit = &ms_pay_credit;
    native.game.no_transaction_id = &g_ms.no_tx;
    native.game.get_cash_total = &ms_cash;
    native.game.get_bank_total = &ms_zero;
    native.game.get_stash_total = &ms_zero;
    native.game.get_all_total = &ms_cash;
    native.game.hud_wallet_updated = &ms_hud;

    CHECK(add_cash(native, wallet, 2500) == 2500);
    CHECK(g_ms.pay_calls == 1 && g_ms.pay_amount == 2500);
    CHECK(g_ms.hud_calls == 1 && g_ms.hud_cash == 2500);
    return true;
}

bool test_overwide_pathset_rejected_and_bank_flag_untruncated()
{
    CashNative native;
    reset(native, 100, 500);

    NativeCallContext bad_ctx;
    bad_ctx.push_u64((1ull << 32u) | wallet);
    bad_ctx.push_i64(50);
    CHECK(cash_native(&native, bad_ctx) == VISE_ERR_INVALID_ARG);
    CHECK(g.wallet_item.quantity == 100);

    NativeCallContext bank_ctx;
    bank_ctx.push_u64(1ull << 32u);
    CHECK(bank_balance_native(&native, bank_ctx) == VISE_OK);
    CHECK(bank_ctx.return_i64() == 500);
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
        {"wallet_booking_refreshes_display", test_wallet_booking_refreshes_display},
        {"bank_takes_and_clamps", test_bank_takes_and_clamps},
        {"zero_delta_only_reads", test_zero_delta_only_reads},
        {"missing_bucket_or_inventory", test_missing_bucket_or_inventory},
        {"empty_wallet_reads_zero", test_empty_wallet_reads_zero},
        {"display_not_holding_totals_is_left_alone", test_display_not_holding_totals_is_left_alone},
        {"reused_display_field_is_left_alone", test_reused_display_field_is_left_alone},
        {"args_and_unresolved", test_args_and_unresolved},
        {"multistack_bank_and_empty_wallet_credit", test_multistack_bank_and_empty_wallet_credit},
        {"overwide_pathset_rejected_and_bank_flag_untruncated", test_overwide_pathset_rejected_and_bank_flag_untruncated},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", test.name);
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
