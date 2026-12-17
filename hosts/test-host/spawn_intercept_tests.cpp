#include <vise/offline_core.hpp>
#include <vise/ped_spawn.hpp>
#include <vise/spawn_intercept.hpp>
#include <vise/vehicle_create.hpp>

#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
thread_local std::size_t* allocation_counter = nullptr;
}

void* operator new(std::size_t size)
{
    if (allocation_counter)
        ++*allocation_counter;
    if (void* const memory = std::malloc(size ? size : 1u))
        return memory;
    throw std::bad_alloc{};
}

void operator delete(void* memory) noexcept
{
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept
{
    std::free(memory);
}

namespace {

int g_failures = 0;

void check_impl(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_impl(static_cast<bool>(expr), #expr, __LINE__)

uint64_t pack_xy(float x, float y) noexcept
{
    const uint64_t ux = static_cast<uint64_t>(std::bit_cast<uint32_t>(x));
    const uint64_t uy = static_cast<uint64_t>(std::bit_cast<uint32_t>(y));
    return ux | (uy << 32u);
}

uint64_t pack_z(float z) noexcept
{
    return static_cast<uint64_t>(std::bit_cast<uint32_t>(z));
}

// ---------------------------------------------------------------------------
// 1. Allow, block, model substitution, and ALLOW immutability
// ---------------------------------------------------------------------------
int32_t VISE_CALL filter_allow_but_mutate(void*, vise_spawn_request_v1* req)
{
    req->model_hash = 0xDEADBEEFULL;
    return VISE_SPAWN_ACTION_ALLOW;
}

int32_t VISE_CALL filter_block_model(void* user, vise_spawn_request_v1* req)
{
    const uint64_t blocked = *static_cast<const uint64_t*>(user);
    return req->model_hash == blocked ? VISE_SPAWN_ACTION_BLOCK : VISE_SPAWN_ACTION_ALLOW;
}

int32_t VISE_CALL filter_replace_zero(void*, vise_spawn_request_v1* req)
{
    req->model_hash = 0u;
    return VISE_SPAWN_ACTION_REPLACE;
}

struct ReplaceSpec {
    uint64_t match = 0u;
    uint64_t target = 0u;
    int calls = 0;
};

int32_t VISE_CALL filter_replace_spec(void* user, vise_spawn_request_v1* req)
{
    auto& spec = *static_cast<ReplaceSpec*>(user);
    ++spec.calls;
    if (spec.match == 0u || req->model_hash == spec.match) {
        req->model_hash = spec.target;
        return VISE_SPAWN_ACTION_REPLACE;
    }
    return VISE_SPAWN_ACTION_ALLOW;
}

void test_allow_block_replace()
{
    vise::core::SpawnInterceptor ic;
    vise_handle_t h_allow{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_ANY, 0, &filter_allow_but_mutate, nullptr,
                             h_allow) == VISE_OK);
    CHECK(vise_handle_valid(h_allow));

    vise::core::SpawnRequest req{};
    req.kind = vise::core::SpawnKind::ped;
    req.source = vise::core::SpawnSource::vise_native;
    req.model_hash = 0x1111222233334444ULL;
    req.x = 10.0f;
    req.y = 20.0f;
    req.z = 3.0f;
    req.heading = 1.25f;

    // ALLOW must not let a filter silently mutate model_hash.
    const auto d1 = ic.evaluate(req);
    CHECK(d1.action == vise::core::SpawnAction::allow);
    CHECK(d1.model_hash == 0x1111222233334444ULL);
    CHECK(d1.filters_run == 1u);

    // Invalid zero replacement hash must be ignored cleanly.
    vise_handle_t h_zero{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_PED, 1, &filter_replace_zero, nullptr, h_zero) ==
          VISE_OK);
    const auto d_zero = ic.evaluate(req);
    CHECK(d_zero.action == vise::core::SpawnAction::allow);
    CHECK(d_zero.model_hash == 0x1111222233334444ULL);

    // Model replacement.
    ReplaceSpec rep{0x1111222233334444ULL, 0xAAAABBBBCCCCDDDDULL, 0};
    vise_handle_t h_rep{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_PED, 2, &filter_replace_spec, &rep, h_rep) ==
          VISE_OK);
    const auto d_rep = ic.evaluate(req);
    CHECK(d_rep.action == vise::core::SpawnAction::replace);
    CHECK(d_rep.model_hash == 0xAAAABBBBCCCCDDDDULL);
    CHECK(rep.calls == 1);

    // Vehicle request must NOT run ped-only filters.
    vise::core::SpawnRequest vreq = req;
    vreq.kind = vise::core::SpawnKind::vehicle;
    const auto d_veh = ic.evaluate(vreq);
    CHECK(d_veh.action == vise::core::SpawnAction::allow);
    CHECK(d_veh.filters_run == 1u); // only h_allow (KIND_ANY)
    CHECK(rep.calls == 1);

    // Block short-circuits later filters.
    uint64_t blocked_hash = 0x1111222233334444ULL;
    vise_handle_t h_blk{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_PED, -10, &filter_block_model, &blocked_hash,
                             h_blk) == VISE_OK);
    const auto d_blk = ic.evaluate(req);
    CHECK(d_blk.action == vise::core::SpawnAction::block);
    CHECK(d_blk.filters_run == 1u);
    CHECK(rep.calls == 1); // never reached

    const auto st = ic.stats();
    CHECK(st.active_filters == 4u);
    CHECK(st.ped_seen == 4u);
    CHECK(st.ped_blocked == 1u);
    CHECK(st.ped_replaced == 1u);
    CHECK(st.vehicle_seen == 1u);
}

// ---------------------------------------------------------------------------
// 2. Multi-filter priority ordering and chaining
// ---------------------------------------------------------------------------
struct ChainTrace {
    std::vector<int> order;
    uint64_t seen_model_at_step2 = 0u;
    uint64_t seen_original_at_step2 = 0u;
};

struct ChainNode {
    ChainTrace* trace = nullptr;
    int id = 0;
    uint64_t replace_to = 0u;
    bool block = false;
};

int32_t VISE_CALL filter_chain_node(void* user, vise_spawn_request_v1* req)
{
    auto& node = *static_cast<ChainNode*>(user);
    node.trace->order.push_back(node.id);
    if (node.id == 2) {
        node.trace->seen_model_at_step2 = req->model_hash;
        node.trace->seen_original_at_step2 = req->original_model_hash;
    }
    if (node.block)
        return VISE_SPAWN_ACTION_BLOCK;
    if (node.replace_to != 0u) {
        req->model_hash = node.replace_to;
        return VISE_SPAWN_ACTION_REPLACE;
    }
    return VISE_SPAWN_ACTION_ALLOW;
}

void test_priority_and_chaining()
{
    vise::core::SpawnInterceptor ic;
    ChainTrace trace{};
    ChainNode n1{&trace, 1, 0x2000ULL, false};
    ChainNode n2{&trace, 2, 0x3000ULL, false};
    ChainNode n3{&trace, 3, 0x4000ULL, false};
    ChainNode n_tie{&trace, 99, 0u, false};

    vise_handle_t h{};
    // Register out of priority order to verify sort + tie-breaking.
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_VEHICLE, 10, &filter_chain_node, &n3, h) ==
          VISE_OK);
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_VEHICLE, -5, &filter_chain_node, &n1, h) ==
          VISE_OK);
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_VEHICLE, 0, &filter_chain_node, &n2, h) ==
          VISE_OK);
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_VEHICLE, 0, &filter_chain_node, &n_tie, h) ==
          VISE_OK);

    vise::core::SpawnRequest req{};
    req.kind = vise::core::SpawnKind::vehicle;
    req.source = vise::core::SpawnSource::game_hook;
    req.model_hash = 0x1000ULL;
    const auto d = ic.evaluate(req);

    CHECK(d.action == vise::core::SpawnAction::replace);
    CHECK(d.model_hash == 0x4000ULL);
    CHECK(d.filters_run == 4u);
    CHECK(trace.order.size() == 4u);
    CHECK(trace.order[0] == 1);
    CHECK(trace.order[1] == 2);
    CHECK(trace.order[2] == 99);
    CHECK(trace.order[3] == 3);
    CHECK(trace.seen_model_at_step2 == 0x2000ULL);
    CHECK(trace.seen_original_at_step2 == 0x1000ULL);
}

// ---------------------------------------------------------------------------
// 3. Declarative C++ rules (blocklist, exact replace, pool randomizer)
// ---------------------------------------------------------------------------
void test_declarative_rules()
{
    vise::core::SpawnInterceptor ic;
    ic.set_rng_seed(0x123456789ABCDEF0ULL);

    const uint64_t pool[3] = {0xAA01ULL, 0xAA02ULL, 0xAA03ULL};
    vise_spawn_rule_v1 rule{};
    rule.size = static_cast<uint32_t>(sizeof(rule));
    rule.kind_mask = VISE_SPAWN_KIND_VEHICLE;
    rule.priority = 5;
    rule.action = VISE_SPAWN_ACTION_REPLACE;
    rule.replace_models = pool;
    rule.replace_count = 3u;
    rule.chance = 1.0f;

    vise_handle_t h_pool{};
    CHECK(ic.register_rule(10u, rule, h_pool) == VISE_OK);

    bool seen[3] = {false, false, false};
    for (int i = 0; i < 40; ++i) {
        vise::core::SpawnRequest req{};
        req.kind = vise::core::SpawnKind::vehicle;
        req.model_hash = 0x9999ULL;
        const auto d = ic.evaluate(req);
        CHECK(d.action == vise::core::SpawnAction::replace);
        for (int k = 0; k < 3; ++k) {
            if (d.model_hash == pool[k])
                seen[k] = true;
        }
    }
    CHECK(seen[0] && seen[1] && seen[2]);

    // Zero-chance rule must never trigger.
    const uint64_t match_one[1] = {0x5555ULL};
    vise_spawn_rule_v1 never_block{};
    never_block.size = static_cast<uint32_t>(sizeof(never_block));
    never_block.kind_mask = VISE_SPAWN_KIND_PED;
    never_block.action = VISE_SPAWN_ACTION_BLOCK;
    never_block.match_models = match_one;
    never_block.match_count = 1u;
    never_block.chance = 0.0f;
    vise_handle_t h_never{};
    CHECK(ic.register_rule(10u, never_block, h_never) == VISE_OK);

    vise::core::SpawnRequest preq{};
    preq.kind = vise::core::SpawnKind::ped;
    preq.model_hash = 0x5555ULL;
    CHECK(ic.evaluate(preq).action == vise::core::SpawnAction::allow);
}

// ---------------------------------------------------------------------------
// 4. Recursion guard and ScopedBypass
// ---------------------------------------------------------------------------
struct RecurseCtx {
    vise::core::SpawnInterceptor* ic = nullptr;
    int outer_calls = 0;
    bool inner_bypassed = false;
};

int32_t VISE_CALL filter_recurse(void* user, vise_spawn_request_v1* req)
{
    auto& ctx = *static_cast<RecurseCtx*>(user);
    ++ctx.outer_calls;
    vise::core::SpawnRequest nested{};
    nested.kind = vise::core::SpawnKind::ped;
    nested.model_hash = req->model_hash;
    const auto inner = ctx.ic->evaluate(nested);
    ctx.inner_bypassed = inner.bypassed;
    return VISE_SPAWN_ACTION_ALLOW;
}

void test_recursion_guard()
{
    vise::core::SpawnInterceptor ic;
    RecurseCtx rctx{&ic, 0, false};
    vise_handle_t h{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_PED, 0, &filter_recurse, &rctx, h) == VISE_OK);

    vise::core::SpawnRequest req{};
    req.kind = vise::core::SpawnKind::ped;
    req.model_hash = 0x7777ULL;
    const auto d = ic.evaluate(req);
    CHECK(!d.bypassed);
    CHECK(rctx.outer_calls == 1);
    CHECK(rctx.inner_bypassed);
    CHECK(ic.stats().recursion_skips == 1u);

    {
        vise::core::SpawnInterceptor::ScopedBypass bypass;
        const auto d2 = ic.evaluate(req);
        CHECK(d2.bypassed);
        CHECK(rctx.outer_calls == 1);
    }
    CHECK(ic.stats().recursion_skips == 2u);
}

// ---------------------------------------------------------------------------
// 5. Fault quarantine (C++ exception + hardware fault) and timeout quarantine
// ---------------------------------------------------------------------------
int32_t VISE_CALL filter_throw_cpp(void*, vise_spawn_request_v1*)
{
    throw std::runtime_error("boom");
}

int32_t VISE_CALL filter_crash_hw(void*, vise_spawn_request_v1*)
{
    // Non-null, aligned unmapped address: triggers SIGSEGV / ACCESS_VIOLATION
    // without tripping UBSan's null-dereference runtime check.
    volatile uintptr_t addr = 0x1000u;
    volatile const int* bad = reinterpret_cast<volatile const int*>(addr);
    return *bad;
}

int32_t VISE_CALL filter_slow(void*, vise_spawn_request_v1*)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    return VISE_SPAWN_ACTION_ALLOW;
}

void test_fault_and_timeout_quarantine()
{
    vise::core::SpawnInterceptor ic;
    std::vector<std::string> reasons;
    ic.set_fault_callback(
        [](void* user, uint64_t, vise_handle_t, const char* reason,
           const vise::core::FaultReport&) noexcept {
            static_cast<std::vector<std::string>*>(user)->emplace_back(reason ? reason : "");
        },
        &reasons);

    ReplaceSpec healthy{0x1234ULL, 0x5678ULL, 0};
    vise_handle_t h_throw{};
    vise_handle_t h_hw{};
    vise_handle_t h_good{};
    CHECK(ic.register_filter(2u, VISE_SPAWN_KIND_PED, -2, &filter_throw_cpp, nullptr, h_throw) ==
          VISE_OK);
    CHECK(ic.register_filter(2u, VISE_SPAWN_KIND_PED, -1, &filter_crash_hw, nullptr, h_hw) ==
          VISE_OK);
    CHECK(ic.register_filter(3u, VISE_SPAWN_KIND_PED, 0, &filter_replace_spec, &healthy, h_good) ==
          VISE_OK);

    vise::core::SpawnRequest req{};
    req.kind = vise::core::SpawnKind::ped;
    req.model_hash = 0x1234ULL;

    const auto d1 = ic.evaluate(req);
    CHECK(d1.action == vise::core::SpawnAction::replace);
    CHECK(d1.model_hash == 0x5678ULL);
    CHECK(healthy.calls == 1);
    CHECK(reasons.size() == 2u);
    CHECK(reasons[0] == "cpp_exception");
    CHECK(reasons[1] == "hardware_fault");

    const auto st1 = ic.stats();
    CHECK(st1.active_filters == 1u);
    CHECK(st1.quarantined_filters == 2u);
    CHECK(st1.filter_faults == 2u);

    // Quarantined filters must not run again on the next spawn.
    const auto d2 = ic.evaluate(req);
    CHECK(d2.action == vise::core::SpawnAction::replace);
    CHECK(d2.filters_run == 1u);
    CHECK(ic.stats().filter_faults == 2u);

    // Timeout quarantine: hard timeout 5000us (5ms), filter sleeps 15ms.
    ic.set_timeout_policy(1000u, 5000u, 2u);
    vise_handle_t h_slow{};
    CHECK(ic.register_filter(4u, VISE_SPAWN_KIND_PED, 1, &filter_slow, nullptr, h_slow) ==
          VISE_OK);
    (void)ic.evaluate(req);
    const auto st2 = ic.stats();
    CHECK(st2.filter_timeouts >= 1u);
    CHECK(st2.quarantined_filters == 3u);
    CHECK(st2.active_filters == 1u);
}

// ---------------------------------------------------------------------------
// 6. Owner cleanup on unload & stale handle rejection
// ---------------------------------------------------------------------------
void test_owner_cleanup()
{
    vise::core::SpawnInterceptor ic;
    ReplaceSpec a{0u, 0xAAA1ULL, 0};
    ReplaceSpec b{0u, 0xBBB2ULL, 0};
    vise_handle_t h_a1{};
    vise_handle_t h_a2{};
    vise_handle_t h_b{};
    CHECK(ic.register_filter(100u, VISE_SPAWN_KIND_PED, 0, &filter_replace_spec, &a, h_a1) ==
          VISE_OK);
    CHECK(ic.register_filter(100u, VISE_SPAWN_KIND_VEHICLE, 0, &filter_replace_spec, &a, h_a2) ==
          VISE_OK);
    CHECK(ic.register_filter(200u, VISE_SPAWN_KIND_PED, 1, &filter_replace_spec, &b, h_b) ==
          VISE_OK);
    CHECK(ic.stats().active_filters == 3u);

    CHECK(ic.clear_owner(100u) == 2u);
    CHECK(ic.stats().active_filters == 1u);
    CHECK(ic.unregister(h_a1) == VISE_ERR_NOT_FOUND);

    vise::core::SpawnRequest req{};
    req.kind = vise::core::SpawnKind::ped;
    req.model_hash = 0x1111ULL;
    const auto d = ic.evaluate(req);
    CHECK(d.action == vise::core::SpawnAction::replace);
    CHECK(d.model_hash == 0xBBB2ULL);

    CHECK(ic.unregister(h_b) == VISE_OK);
    CHECK(ic.unregister(h_b) == VISE_ERR_NOT_FOUND);
    CHECK(ic.stats().active_filters == 0u);
}

// ---------------------------------------------------------------------------
// 7. Structured core event bus emission ("vise:ped_spawn" / "vise:vehicle_spawn")
// ---------------------------------------------------------------------------
struct EventRecord {
    std::string name;
    std::string payload;
};

std::vector<EventRecord> g_bus_events;

vise_status_t VISE_CALL event_test_plugin_init(const vise_host_api_v1* host,
                                               vise_plugin_info_v1* info)
{
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = {"spawn-event-listener", 20};
    info->version = {"1.0.0", 5};
    info->author = {"test", 4};

    vise_handle_t h1{};
    vise_handle_t h2{};
    auto on_ev = [](void*, vise_str_view_t name, vise_str_view_t payload) noexcept {
        g_bus_events.push_back(
            {std::string(name.data, name.len), std::string(payload.data, payload.len)});
    };
    const auto s1 =
        host->subscribe_event(host->ctx, {"vise:ped_spawn", 14}, on_ev, nullptr, &h1);
    const auto s2 =
        host->subscribe_event(host->ctx, {"vise:vehicle_spawn", 18}, on_ev, nullptr, &h2);
    return (s1 == VISE_OK && s2 == VISE_OK) ? VISE_OK : VISE_ERR_INTERNAL;
}

void test_event_bus_emission()
{
    g_bus_events.clear();
    vise::offline::Core core;
    vise::offline::Core::Plugin plugin(core);
    CHECK(plugin.start(&event_test_plugin_init) == VISE_OK);

    vise::core::SpawnInterceptor ic;
    ic.set_event_sink(
        [](void* user, std::string_view name, std::string_view payload) noexcept {
            (void)static_cast<vise::offline::Core*>(user)->emit_event(name, payload,
                                                                      VISE_EVENT_EMIT_DEFERRED);
        },
        [](void* user) noexcept -> bool {
            return static_cast<vise::offline::Core*>(user)->event_subscription_count() > 0u;
        },
        &core);

    ReplaceSpec rep{0xABCDEF0123456789ULL, 0x0102030405060708ULL, 0};
    vise_handle_t h{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_PED, 0, &filter_replace_spec, &rep, h) ==
          VISE_OK);

    vise::core::SpawnRequest ped_req{};
    ped_req.kind = vise::core::SpawnKind::ped;
    ped_req.source = vise::core::SpawnSource::vise_native;
    ped_req.model_hash = 0xABCDEF0123456789ULL;
    ped_req.x = 12.5f;
    ped_req.y = -4.0f;
    ped_req.z = 2.0f;
    ped_req.heading = 0.5f;
    (void)ic.evaluate(ped_req);

    vise::core::SpawnRequest veh_req{};
    veh_req.kind = vise::core::SpawnKind::vehicle;
    veh_req.source = vise::core::SpawnSource::game_hook;
    veh_req.model_hash = 0xCAFEBABE11223344ULL;
    (void)ic.evaluate(veh_req);

    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(g_bus_events.size() == 2u);
    if (g_bus_events.size() == 2u) {
        CHECK(g_bus_events[0].name == "vise:ped_spawn");
        CHECK(g_bus_events[0].payload.find("\"action\":\"replace\"") != std::string::npos);
        CHECK(g_bus_events[0].payload.find("\"model\":\"0x0102030405060708\"") !=
              std::string::npos);
        CHECK(g_bus_events[0].payload.find("\"original_model\":\"0xABCDEF0123456789\"") !=
              std::string::npos);
        CHECK(g_bus_events[1].name == "vise:vehicle_spawn");
        CHECK(g_bus_events[1].payload.find("\"source\":\"game_hook\"") != std::string::npos);
        CHECK(g_bus_events[1].payload.find("\"action\":\"allow\"") != std::string::npos);
    }

    plugin.stop();
}

// ---------------------------------------------------------------------------
// 8. End-to-end integration with ped_spawn_native and vehicle_create_native
// ---------------------------------------------------------------------------
uint64_t g_fake_req_model = 0u;
uint64_t g_fake_ped_model = 0u;
int g_fake_ped_calls = 0;

void fake_request_model(vise::core::PedSpawnCall* ctx)
{
    if (ctx && ctx->args && ctx->arg_count >= 1)
        g_fake_req_model = ctx->args[0];
}

void fake_create_ped(vise::core::PedSpawnCall* ctx)
{
    ++g_fake_ped_calls;
    if (ctx && ctx->args && ctx->arg_count >= 1)
        g_fake_ped_model = ctx->args[0];
    if (ctx && ctx->result)
        ctx->result[0] = 0x42u;
}

uint64_t g_fake_veh_model = 0u;
int g_fake_veh_calls = 0;

uint32_t fake_vehicle_submit(vise::core::VehicleCreateRequest* req, const void*, int32_t* status)
{
    ++g_fake_veh_calls;
    if (req)
        g_fake_veh_model = req->model;
    if (status)
        *status = vise::core::vehicle_create_status_taken;
    return 7u;
}

bool always_ready() noexcept
{
    return true;
}

void test_native_spawn_integration()
{
    vise::core::SpawnInterceptor ic;

    // Ped native integration
    vise::core::PedSpawnNative ped_native{};
    ped_native.game.request_model = reinterpret_cast<void*>(&fake_request_model);
    ped_native.game.create_ped = reinterpret_cast<void*>(&fake_create_ped);
    ped_native.thread_ready = &always_ready;
    ped_native.interceptor = &ic;

    ReplaceSpec ped_rep{0x1111ULL, 0x2222ULL, 0};
    vise_handle_t h_ped{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_PED, 0, &filter_replace_spec, &ped_rep, h_ped) ==
          VISE_OK);

    g_fake_req_model = 0u;
    g_fake_ped_model = 0u;
    g_fake_ped_calls = 0;
    vise::core::NativeCallContext pctx{};
    pctx.push_u64(0x1111ULL);
    pctx.push_u64(pack_xy(5.0f, 6.0f));
    pctx.push_u64(pack_z(7.0f));
    pctx.push_f32(1.0f);
    CHECK(vise::core::ped_spawn_native(&ped_native, pctx) == VISE_OK);
    CHECK(pctx.return_i32() == 1);
    CHECK(g_fake_ped_calls == 1);
    CHECK(g_fake_req_model == 0x2222ULL);
    CHECK(g_fake_ped_model == 0x2222ULL);

    // Block ped spawn -> returns 0 and never invokes game handlers
    uint64_t blk_ped = 0x3333ULL;
    vise_handle_t h_ped_blk{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_PED, -1, &filter_block_model, &blk_ped,
                             h_ped_blk) == VISE_OK);
    vise::core::NativeCallContext pctx_blk{};
    pctx_blk.push_u64(0x3333ULL);
    pctx_blk.push_u64(pack_xy(1.0f, 2.0f));
    pctx_blk.push_u64(pack_z(3.0f));
    pctx_blk.push_f32(0.0f);
    CHECK(vise::core::ped_spawn_native(&ped_native, pctx_blk) == VISE_OK);
    CHECK(pctx_blk.return_i32() == 0);
    CHECK(g_fake_ped_calls == 1);

    // Vehicle native integration
    vise::core::VehicleCreateNative veh_native{};
    veh_native.game.submit = &fake_vehicle_submit;
    veh_native.thread_ready = &always_ready;
    veh_native.interceptor = &ic;

    ReplaceSpec veh_rep{0x4444ULL, 0x5555ULL, 0};
    vise_handle_t h_veh{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_VEHICLE, 0, &filter_replace_spec, &veh_rep,
                             h_veh) == VISE_OK);

    g_fake_veh_model = 0u;
    g_fake_veh_calls = 0;
    vise::core::NativeCallContext vctx{};
    vctx.push_u64(0x4444ULL);
    vctx.push_u64(pack_xy(100.0f, -50.0f));
    vctx.push_u64(pack_z(20.0f));
    vctx.push_f32(0.75f);
    CHECK(vise::core::vehicle_create_native(&veh_native, vctx) == VISE_OK);
    CHECK(vctx.return_i32() == 1);
    CHECK(g_fake_veh_calls == 1);
    CHECK(g_fake_veh_model == 0x5555ULL);

    // Block vehicle spawn -> returns -1 and never invokes submit
    uint64_t blk_veh = 0x6666ULL;
    vise_handle_t h_veh_blk{};
    CHECK(ic.register_filter(1u, VISE_SPAWN_KIND_VEHICLE, -1, &filter_block_model, &blk_veh,
                             h_veh_blk) == VISE_OK);
    vise::core::NativeCallContext vctx_blk{};
    vctx_blk.push_u64(0x6666ULL);
    vctx_blk.push_u64(pack_xy(10.0f, 10.0f));
    vctx_blk.push_u64(pack_z(5.0f));
    vctx_blk.push_f32(0.0f);
    CHECK(vise::core::vehicle_create_native(&veh_native, vctx_blk) == VISE_OK);
    CHECK(vctx_blk.return_i32() == -1);
    CHECK(g_fake_veh_calls == 1);
}

// ---------------------------------------------------------------------------
// 9. C ABI vtable (api()) round-trip & global enable toggle
// ---------------------------------------------------------------------------
void test_c_abi_vtable()
{
    vise::core::SpawnInterceptor ic;
    const auto* api = ic.api();
    CHECK(api != nullptr);
    CHECK(api->size == sizeof(vise_spawn_intercept_api_v1));
    CHECK(api->version == VISE_SPAWN_INTERCEPT_API_VERSION);
    CHECK(api->available == 1u);
    CHECK(api->is_enabled(api->ctx) == 0);

    const uint64_t from_m[1] = {0xDEAD0001ULL};
    const uint64_t to_m[1] = {0xBEEF0002ULL};
    vise_spawn_rule_v1 rule{};
    rule.size = sizeof(rule);
    rule.kind_mask = VISE_SPAWN_KIND_VEHICLE;
    rule.action = VISE_SPAWN_ACTION_REPLACE;
    rule.match_models = from_m;
    rule.match_count = 1u;
    rule.replace_models = to_m;
    rule.replace_count = 1u;
    rule.chance = 1.0f;

    vise_handle_t handle{};
    CHECK(api->register_rule(api->ctx, 77u, &rule, &handle) == VISE_OK);
    CHECK(api->is_enabled(api->ctx) == 1);

    vise_spawn_request_v1 req{};
    req.size = sizeof(req);
    req.kind = VISE_SPAWN_KIND_VEHICLE;
    req.source = VISE_SPAWN_SOURCE_GAME_HOOK;
    req.model_hash = 0xDEAD0001ULL;
    req.original_model_hash = 0xDEAD0001ULL;
    vise_spawn_decision_v1 dec{};
    dec.size = sizeof(dec);
    CHECK(api->evaluate(api->ctx, &req, &dec) == VISE_OK);
    CHECK(dec.action == VISE_SPAWN_ACTION_REPLACE);
    CHECK(dec.model_hash == 0xBEEF0002ULL);

    // Disable globally -> bypasses cleanly
    CHECK(api->set_enabled(api->ctx, 0) == VISE_OK);
    CHECK(api->is_enabled(api->ctx) == 0);
    CHECK(api->evaluate(api->ctx, &req, &dec) == VISE_OK);
    CHECK(dec.action == VISE_SPAWN_ACTION_ALLOW);
    CHECK(dec.bypassed == 1u);
    CHECK(dec.model_hash == 0xDEAD0001ULL);

    CHECK(api->clear_owner(api->ctx, 77u) == 1u);
    vise_spawn_intercept_stats_v1 st{};
    st.size = sizeof(st);
    CHECK(api->get_stats(api->ctx, &st) == VISE_OK);
    CHECK(st.active_filters == 0u);
    CHECK(st.vehicle_replaced == 1u);
}

void test_lazy_game_hook_activation()
{
    using namespace vise::core;
    SpawnInterceptor ic;
    struct InstallState {
        SpawnInterceptor& interceptor;
        uint32_t calls = 0u;
    } state{ic};
    ic.set_game_hook_installer([](void* user) noexcept {
        auto& install = *static_cast<InstallState*>(user);
        ++install.calls;
        install.interceptor.set_game_hooks_active(true, true);
    }, &state);

    uint32_t events = 0u;
    ic.set_event_sink([](void* user, std::string_view, std::string_view) noexcept {
        ++*static_cast<uint32_t*>(user);
    }, [](void*) noexcept { return true; }, &events);

    const auto* api = ic.api();
    vise_handle_t handle{};
    CHECK(!ic.enabled() && !ic.should_intercept_game_spawn());
    CHECK(ic.stats().game_ped_hook_active == 0u && ic.stats().game_vehicle_hook_active == 0u);
    CHECK(api->register_filter(api->ctx, 1u, VISE_SPAWN_KIND_PED, 0, nullptr, nullptr,
                               &handle) == VISE_ERR_INVALID_ARG);
    CHECK(state.calls == 0u && !ic.enabled());

    SpawnRequest request{};
    request.kind = SpawnKind::ped;
    request.source = SpawnSource::game_hook;
    request.model_hash = 42u;
    CHECK(ic.evaluate(request).bypassed);

    CHECK(api->register_filter(api->ctx, 1u, VISE_SPAWN_KIND_PED, 0, &filter_block_model,
                               &request.model_hash, &handle) == VISE_OK);
    CHECK(state.calls == 1u && ic.should_intercept_game_spawn());
    CHECK(ic.stats().game_ped_hook_active == 1u && ic.stats().game_vehicle_hook_active == 1u);
    CHECK(ic.evaluate(request).action == SpawnAction::block);
    CHECK(events == 1u);
    CHECK(api->unregister(api->ctx, handle) == VISE_OK);
    CHECK(!ic.should_intercept_game_spawn());

    std::size_t allocations = 0u;
    allocation_counter = &allocations;
    const auto ped = ic.evaluate(request);
    request.kind = SpawnKind::vehicle;
    const auto vehicle = ic.evaluate(request);
    allocation_counter = nullptr;
    CHECK(allocations == 0u);
    CHECK(ped.bypassed && ped.action == SpawnAction::allow && ped.model_hash == 42u);
    CHECK(vehicle.bypassed && vehicle.action == SpawnAction::allow && vehicle.model_hash == 42u);
    CHECK(events == 1u && ic.stats().ped_seen == 1u && ic.stats().vehicle_seen == 0u);

    // Registering again reuses the already-installed hooks.
    vise_spawn_rule_v1 rule{};
    rule.size = sizeof(rule);
    rule.kind_mask = VISE_SPAWN_KIND_VEHICLE;
    rule.action = VISE_SPAWN_ACTION_BLOCK;
    rule.chance = 1.0f;
    CHECK(api->register_rule(api->ctx, 2u, &rule, &handle) == VISE_OK);
    CHECK(state.calls == 1u && ic.evaluate(request).action == SpawnAction::block);
    CHECK(api->clear_owner(api->ctx, 2u) == 1u && !ic.should_intercept_game_spawn());

    SpawnInterceptor rules_only;
    InstallState rule_state{rules_only};
    rules_only.set_game_hook_installer([](void* user) noexcept {
        ++static_cast<InstallState*>(user)->calls;
    }, &rule_state);
    rules_only.set_enabled(true);
    CHECK(rule_state.calls == 0u && !rules_only.should_intercept_game_spawn());
    rules_only.set_enabled(false);
    CHECK(rules_only.register_rule(3u, rule, handle) == VISE_OK);
    CHECK(rule_state.calls == 0u && !rules_only.should_intercept_game_spawn());
    rules_only.set_enabled(true);
    CHECK(rule_state.calls == 1u && rules_only.should_intercept_game_spawn());
    rules_only.clear_all();
    CHECK(!rules_only.should_intercept_game_spawn());
}

} // namespace

int main()
{
    test_allow_block_replace();
    test_priority_and_chaining();
    test_declarative_rules();
    test_recursion_guard();
    test_fault_and_timeout_quarantine();
    test_owner_cleanup();
    test_event_bus_emission();
    test_native_spawn_integration();
    test_c_abi_vtable();
    test_lazy_game_hook_activation();

    if (g_failures != 0) {
        std::fprintf(stderr, "spawn_intercept_tests: %d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("spawn_intercept_tests: all 10 suites passed\n");
    return EXIT_SUCCESS;
}
