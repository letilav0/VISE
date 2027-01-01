#include <vise/native_tracer.hpp>

#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

#if defined(_WIN64) && defined(_MSC_VER)
#  include <windows.h>
#endif

namespace {
using vise::core::NativeTracer;
using Event = NativeTracer::Event;
using Summary = NativeTracer::Summary;
namespace fs = std::filesystem;

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

Event call(uint64_t hash, uint32_t source = VISE_NATIVE_TRACE_GAME_SCRIPT)
{
    Event e{};
    e.hash = hash;
    e.source = source;
    e.arg_count = 6;
    e.args[0] = 1;
    e.args[3] = 4;
    e.result = 42;
    return e;
}

void filters_and_bridge()
{
    NativeTracer t;
    t.configure({{1, "SYSTEM::WAIT"}}, {}, [](bool on) noexcept { return on; });
    const auto api = t.bridge();
    auto* p = api.ctx;
    CHECK(api.size == sizeof(vise_native_tracer_api_v1) && api.version == 1 && p == &t);
    CHECK(!api.is_enabled(p));
    CHECK(!t.may_record_game_call(1));
    auto known = call(1);
    auto unknown = call(2, VISE_NATIVE_TRACE_VISE_MOD);
    api.record_event(p, &known);
    CHECK(t.stats().total_hits == 0 && !t.stats().game_hook_active);
    api.set_enabled(p, 1);
    CHECK(api.is_enabled(p) && t.stats().game_hook_active);
    CHECK(t.may_record_game_call(1));
    api.record_event(p, &known);
    api.set_flags(p, 1, 1, 1, 0);
    CHECK(!t.may_record_game_call(1) && t.may_record_game_call(2));
    api.record_event(p, &known);
    api.record_event(p, &unknown);
    Event rows[4]{};
    CHECK(api.snapshot_recent(p, rows, 4) == 2);
    CHECK(!rows[0].is_unnamed && std::strcmp(rows[0].name, "SYSTEM::WAIT") == 0);
    CHECK(rows[1].is_unnamed && !rows[1].name[0] && rows[1].source == 2);
    CHECK(rows[1].timestamp_us >= rows[0].timestamp_us && rows[1].arg_count == 6);
    api.clear_records(p);
    api.set_flags(p, 0, 0, 1, 0);
    CHECK(!t.stats().game_hook_active);
    CHECK(!t.may_record_game_call(2));
    api.record_event(p, &known);
    api.record_event(p, &unknown);
    api.set_flags(p, 0, 1, 0, 0);
    api.record_event(p, &unknown);
    CHECK(t.stats().total_hits == 1);
    api.set_flags(p, 0, 1, 1, 0);
    CHECK(api.add_allow(p, 1) == VISE_OK);
    CHECK(t.may_record_game_call(1) && !t.may_record_game_call(2));
    api.record_event(p, &unknown);
    api.record_event(p, &known);
    CHECK(api.add_block(p, 1) == VISE_OK);
    CHECK(!t.may_record_game_call(1));
    api.record_event(p, &known);
    api.clear_filters(p);
    CHECK(t.may_record_game_call(1) && t.may_record_game_call(2));
    api.record_event(p, &unknown);
    api.set_enabled(p, 0);
    api.record_event(p, &unknown);
    vise_native_trace_stats_v1 stats{};
    api.stats(p, &stats);
    CHECK(!stats.enabled && !stats.game_hook_active && stats.total_hits == 3);
    Summary top{};
    CHECK(api.snapshot_summary(p, &top, 1) == 1 && top.hash == 2 && top.hit_count == 2);
}

#if defined(_WIN64) && defined(_MSC_VER)
void trace_memory()
{
    using vise::core::read_native_trace_memory;
    const uint64_t value = 42u;
    uint64_t result = 0u;
    CHECK(read_native_trace_memory(&value, &result, sizeof(result)) && result == value);
    CHECK(read_native_trace_memory(&value, &result, sizeof(result)) && result == value);
    CHECK(!read_native_trace_memory(nullptr, &result, sizeof(result)));
    CHECK(!read_native_trace_memory(&value, &result, SIZE_MAX));

    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto page = info.dwPageSize;
    struct Pages {
        unsigned char* data;
        ~Pages() { if (data) VirtualFree(data, 0u, MEM_RELEASE); }
    } pages{static_cast<unsigned char*>(VirtualAlloc(nullptr, 2u * page, MEM_RESERVE | MEM_COMMIT,
                                                    PAGE_READWRITE))};
    CHECK(pages.data != nullptr);
    auto* const second = pages.data + page;
    auto* const crossing = second - sizeof(value) / 2u;
    std::memcpy(crossing, &value, sizeof(value));
    CHECK(read_native_trace_memory(crossing, &result, sizeof(result)) && result == value);

    DWORD old_protection = 0u;
    CHECK(VirtualProtect(second, page, PAGE_READONLY, &old_protection));
    CHECK(read_native_trace_memory(crossing, &result, sizeof(result)) && result == value);
    CHECK(VirtualProtect(second, page, PAGE_READWRITE | PAGE_GUARD, &old_protection));
    CHECK(!read_native_trace_memory(crossing, &result, sizeof(result)));
    CHECK(!read_native_trace_memory(second, &result, sizeof(result)));
    MEMORY_BASIC_INFORMATION region{};
    CHECK(VirtualQuery(second, &region, sizeof(region)) != 0u && (region.Protect & PAGE_GUARD) != 0u);
    CHECK(VirtualProtect(second, page, PAGE_NOACCESS, &old_protection));
    CHECK(!read_native_trace_memory(second, &result, sizeof(result)));

    using vise::core::read_native_trace_memory_fast;
    result = 0u;
    CHECK(read_native_trace_memory_fast(&value, &result, sizeof(result)) && result == value);
    CHECK(!read_native_trace_memory_fast(nullptr, &result, sizeof(result)));
    CHECK(!read_native_trace_memory_fast(&value, &result, SIZE_MAX));
    CHECK(!read_native_trace_memory_fast(second, &result, sizeof(result)));
}
#endif

void throttling_and_wrap()
{
    NativeTracer t(3);
    t.set_flags(true, true, true, 60000);
    t.set_enabled(true);
    t.record_event(call(5));
    t.record_event(call(2));
    auto last = call(5);
    last.result = 99;
    last.args[0] = 10;
    t.record_event(last);
    t.record_event(call(3));
    CHECK(t.stats().total_hits == 4 && t.stats().unique_hashes == 3);
    CHECK(t.stats().recorded_events == 3);
    Summary rows[3]{};
    CHECK(t.snapshot_summary(rows, 3) == 3);
    CHECK(rows[0].hash == 5 && rows[0].hit_count == 2 && rows[0].last_result == 99);
    CHECK(rows[0].last_args[0] == 10 && rows[0].last_args[3] == 4 && rows[0].is_unnamed);
    CHECK(rows[1].hash == 2 && rows[2].hash == 3);
    t.set_flags(false, true, true, 0);
    for (uint64_t i = 4; i <= 10; ++i)
        t.record_event(call(i));
    Event recent[4]{};
    CHECK(t.snapshot_recent(recent, 4) == 3 && t.stats().retained_events == 3);
    CHECK(recent[0].seq == 8 && recent[2].hash == 10);
    CHECK(t.snapshot_recent(recent, 2) == 2 && recent[0].seq == 9);
    t.clear_records();
    CHECK(t.snapshot_recent(recent, 4) == 0 && t.snapshot_summary(rows, 3) == 0);
    CHECK(t.stats().total_hits == 0 && t.stats().unique_hashes == 0);
    t.record_event(last);
    CHECK(t.snapshot_recent(recent, 4) == 1 && recent[0].seq == 1);
}

void concurrent()
{
    NativeTracer t(64);
    t.set_enabled(true);
    std::array<std::thread, 8> writers;
    for (auto& worker : writers) {
        worker = std::thread([&] {
            for (unsigned i = 0; i < 10000; ++i) {
                t.record_event(call(i % 4 + 1));
                if (i % 200 == 0) {
                    Event e{};
                    t.snapshot_recent(&e, 1);
                    Summary row{};
                    t.snapshot_summary(&row, 1);
                }
            }
        });
    }
    for (auto& worker : writers)
        worker.join();
    CHECK(t.stats().total_hits == 80000 && t.stats().recorded_events == 80000);
    Summary rows[4]{};
    CHECK(t.snapshot_summary(rows, 4) == 4);
    for (const auto& row : rows)
        CHECK(row.hit_count == 20000);
    Event recent[64]{};
    CHECK(t.snapshot_recent(recent, 64) == 64);
    for (unsigned i = 0; i < 64; ++i)
        CHECK(recent[i].seq == 80000 - 63 + i);
}

void dumps()
{
    const auto path = fs::temp_directory_path() / ("vise-trace-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(path));
    struct Cleanup {
        fs::path dir;
        ~Cleanup() { std::error_code ec; fs::remove_all(dir, ec); }
    } cleanup{path};
    NativeTracer t;
    t.configure({{1, "TEST::A\"B"}}, path / "trace.log", nullptr);
    t.set_enabled(true);
    t.record_event(call(1));
    const auto api = t.bridge();
    CHECK(api.dump_to_file(api.ctx, nullptr, VISE_NATIVE_TRACE_LOG) == VISE_OK);
    std::ifstream log(path / "trace.log");
    std::string line;
    CHECK(std::getline(log, line) && line.find("GAME_SCRIPT 0x0000000000000001") != line.npos);
    CHECK(line.ends_with(" -> 0x000000000000002a"));
    const auto json = (path / "trace.jsonl").u8string();
    CHECK(t.dump_to_file(reinterpret_cast<const char*>(json.c_str()), VISE_NATIVE_TRACE_JSONL)
          == VISE_OK);
    std::ifstream input(path / "trace.jsonl");
    Event e{};
    CHECK(t.snapshot_recent(&e, 1) == 1);
    CHECK(std::getline(input, line));
    CHECK(line == "{\"seq\":1,\"timestamp_us\":" + std::to_string(e.timestamp_us) +
        ",\"source\":1,\"hash\":\"0x0000000000000001\",\"is_unnamed\":0,"
        "\"name\":\"TEST::A\\\"B\",\"arg_count\":6,\"args\":[\"0x0000000000000001\","
        "\"0x0000000000000000\",\"0x0000000000000000\",\"0x0000000000000004\"],"
        "\"result\":\"0x000000000000002a\"}");
    CHECK(!std::getline(input, line));
    CHECK(t.dump_to_file(nullptr, 99) == VISE_ERR_INVALID_ARG);
}
} // namespace

int main()
{
    try {
        filters_and_bridge();
#if defined(_WIN64) && defined(_MSC_VER)
        trace_memory();
#endif
        throttling_and_wrap();
        concurrent();
        dumps();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
