#include <vise/offline_core.hpp>
#include <vise.hpp>
#include <vise_luau.h>

#include "../src/input_keys.hpp"
#include "../src/storage.hpp"
#include "../../../hosts/offline_plugin.hpp"
#include "luau_ecosystem_config.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using vise::offline::Core;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __func__, __LINE__, #condition); \
        return false; \
    } \
} while (false)

struct Logs {
    std::vector<std::string> infos;
    std::vector<std::string> errors;
    unsigned reload_failures = 0;
    unsigned tick_failures = 0;
    unsigned ui_failures = 0;
    unsigned event_failures = 0;
    unsigned timer_failures = 0;

    std::string_view last_info() const noexcept
    {
        return infos.empty() ? std::string_view{} : std::string_view(infos.back());
    }

    static void write(void* ctx, vise_log_level_t level, vise_str_view_t message) noexcept
    {
        auto& self = *static_cast<Logs*>(ctx);
        const auto text = vise::view(message);
        if (level == VISE_LOG_INFO) {
            self.infos.emplace_back(text);
        } else if (level == VISE_LOG_ERROR) {
            self.errors.emplace_back(text);
            if (text.starts_with("Luau reload rejected"))
                ++self.reload_failures;
            else if (text.starts_with("Luau tick failed"))
                ++self.tick_failures;
            else if (text.starts_with("Luau UI failed"))
                ++self.ui_failures;
            else if (text.starts_with("Luau event handler failed"))
                ++self.event_failures;
            else if (text.starts_with("Luau timer failed"))
                ++self.timer_failures;
        }
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fputc('\n', stdout);
    }
};

struct Host {
    Logs logs;
    OfflineModule module{luau_plugin_path};
    Core core{Logs::write, &logs};
    Core::Plugin plugin{core};
    vise_plugin_entry_fn init = module.symbol<vise_plugin_entry_fn>("vise_plugin_init");
    vise_plugin_shutdown_fn shutdown =
        module.symbol<vise_plugin_shutdown_fn>("vise_plugin_shutdown");
    vise_luau_queue_source_fn queue_source =
        module.symbol<vise_luau_queue_source_fn>("vise_luau_queue_source");
    vise_luau_watch_directory_fn watch_directory =
        module.symbol<vise_luau_watch_directory_fn>("vise_luau_watch_directory");
    vise_luau_set_ui_bridge_fn set_ui_bridge =
        module.symbol<vise_luau_set_ui_bridge_fn>("vise_luau_set_ui_bridge");
    vise_luau_dispatch_ui_fn dispatch_ui =
        module.symbol<vise_luau_dispatch_ui_fn>("vise_luau_dispatch_ui");

    bool start()
    {
        if (!module.loaded() || !init || !shutdown || !queue_source || !watch_directory)
            return false;
        return plugin.start(init, shutdown) == VISE_OK;
    }

    vise_status_t queue(std::string_view source)
    {
        return queue_source(vise::view(source));
    }

    vise_status_t watch(const std::filesystem::path& dir)
    {
        const auto utf8 = dir.u8string();
        const std::string path(utf8.begin(), utf8.end());
        return watch_directory(vise::view(path));
    }
};

class TempDir {
public:
    explicit TempDir(const char* prefix)
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto base = std::filesystem::path(luau_test_temp_base);
        std::error_code ec;
        std::filesystem::create_directories(base, ec);
        const auto candidate = base / (std::string(prefix) + "-" + std::to_string(nonce));
        if (std::filesystem::create_directory(candidate, ec) && !ec)
            path = candidate;
    }

    ~TempDir()
    {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }

    bool write(const char* name, std::string_view content) const
    {
        std::ofstream out(path / name, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        return !!out;
    }

    std::filesystem::path path;
};

bool read_file_text(const std::filesystem::path& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !out.empty();
}

bool unit_storage_and_input()
{
    // 1. Key name resolution tests.
    CHECK(vise::luau::resolve_virtual_key("F7") == 0x76);
    CHECK(vise::luau::resolve_virtual_key("f7") == 0x76);
    CHECK(vise::luau::resolve_virtual_key("F1") == 0x70);
    CHECK(vise::luau::resolve_virtual_key("F24") == 0x87);
    CHECK(vise::luau::resolve_virtual_key("W") == 0x57);
    CHECK(vise::luau::resolve_virtual_key("w") == 0x57);
    CHECK(vise::luau::resolve_virtual_key("0") == 0x30);
    CHECK(vise::luau::resolve_virtual_key("SPACE") == 0x20);
    CHECK(vise::luau::resolve_virtual_key("shift") == 0x10);
    CHECK(vise::luau::resolve_virtual_key("NUMPAD5") == 0x65);
    CHECK(vise::luau::resolve_virtual_key("ctrl") == 0x11);
    CHECK(vise::luau::resolve_virtual_key("ENTER") == 0x0D);
    CHECK(vise::luau::resolve_virtual_key("ESC") == 0x1B);
    CHECK(vise::luau::resolve_virtual_key("") == -1);
    CHECK(vise::luau::resolve_virtual_key("F0") == -1);
    CHECK(vise::luau::resolve_virtual_key("F25") == -1);
    CHECK(vise::luau::resolve_virtual_key("NOT_A_KEY") == -1);
    CHECK(vise::luau::resolve_virtual_key("THIS_NAME_IS_WAY_TOO_LONG") == -1);
    CHECK(!vise::luau::is_virtual_key_down_foreground(-1));
    CHECK(!vise::luau::is_virtual_key_down_foreground(256));

    // 2. Path traversal & reserved device name protection.
    TempDir dir("unit-storage");
    CHECK(!dir.path.empty());

    const auto good = vise::luau::resolve_storage_path(dir.path, "super_powers");
    CHECK(good.has_value());
    CHECK(good->filename() == "super_powers.json");
    CHECK(good->parent_path().filename() == ".data");

    const auto good_dot = vise::luau::resolve_storage_path(dir.path, "mod.v2-beta");
    CHECK(good_dot.has_value());

    CHECK(!vise::luau::resolve_storage_path(dir.path, "").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, ".").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "..").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "../escape").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "..\\escape").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "sub/file").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "sub\\file").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "C:drive").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, ".hidden").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "trailing.").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "a..b").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "CON").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "nul").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "COM1").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "lpt9").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, "con.extra").has_value());
    CHECK(!vise::luau::resolve_storage_path(dir.path, std::string(65, 'a')).has_value());
    CHECK(!vise::luau::resolve_storage_path(std::filesystem::path("relative/dir"), "ok").has_value());

    // 3. JSON roundtrip + edge cases.
    vise::luau::DataObject root;
    root["flag"] = vise::luau::DataValue(true);
    root["count"] = vise::luau::DataValue(42.0);
    root["pi"] = vise::luau::DataValue(3.14159);
    root["text"] = vise::luau::DataValue(std::string("line1\n\"quoted\"\\tab\t"));
    root["list"] = vise::luau::DataValue(vise::luau::DataArray{
        vise::luau::DataValue(1.0),
        vise::luau::DataValue(false),
        vise::luau::DataValue(std::string("three")),
    });
    vise::luau::DataObject nested;
    nested["x"] = vise::luau::DataValue(-12.5);
    root["nested"] = vise::luau::DataValue(std::move(nested));

    std::string serialized;
    CHECK(vise::luau::serialize_json(vise::luau::DataValue(root), serialized));
    vise::luau::DataValue parsed;
    CHECK(vise::luau::parse_json(serialized, parsed));
    CHECK(parsed.is_object());
    CHECK(std::get<vise::luau::DataObject>(parsed.value) == root);

    // Malformed & oversized JSON rejection.
    vise::luau::DataValue bad;
    CHECK(!vise::luau::parse_json("", bad));
    CHECK(!vise::luau::parse_json("{unquoted:1}", bad));
    CHECK(!vise::luau::parse_json("[1,2,]", bad));
    CHECK(!vise::luau::parse_json("{\"a\":1} trailing", bad));

    // UTF-16 surrogate pair unescaping.
    vise::luau::DataValue emoji;
    CHECK(vise::luau::parse_json("\"\\uD83D\\uDE00\"", emoji));
    CHECK(emoji.is_string() && std::get<std::string>(emoji.value) == "\xF0\x9F\x98\x80");

    // 4. ScriptStorage atomic persistence & cap enforcement.
    {
        vise::luau::ScriptStorage store(*good);
        CHECK(store.load());
        CHECK(store.set("greeting", vise::luau::DataValue(std::string("hello"))));
        CHECK(store.set("score", vise::luau::DataValue(99.5)));
        CHECK(store.keys().size() == 2u);

        // Oversized payload rejected without losing existing entries.
        vise::luau::DataObject big_obj;
        for (int i = 0; i < 6; ++i) {
            big_obj["k" + std::to_string(i)] =
                vise::luau::DataValue(std::string(14000, 'x'));
        }
        CHECK(!store.set("too_big", vise::luau::DataValue(std::move(big_obj))));
        CHECK(store.get("greeting") != nullptr);
    }

    // Reload from disk in fresh instance.
    {
        vise::luau::ScriptStorage reloaded(*good);
        CHECK(reloaded.load());
        const auto* g = reloaded.get("greeting");
        const auto* s = reloaded.get("score");
        CHECK(g && g->is_string() && std::get<std::string>(g->value) == "hello");
        CHECK(s && s->is_number() && std::get<double>(s->value) == 99.5);
        CHECK(reloaded.remove("score"));
        CHECK(!reloaded.remove("score"));
        CHECK(reloaded.keys().size() == 1u);
        CHECK(reloaded.clear());
        CHECK(reloaded.keys().empty());
    }

    // Corrupt file recovery on load.
    {
        std::ofstream corrupt(*good, std::ios::binary | std::ios::trunc);
        corrupt << "{corrupt json!!!";
        corrupt.close();
        vise::luau::ScriptStorage store(*good);
        CHECK(!store.load());
        CHECK(store.keys().empty());
    }

    return true;
}

bool events_pubsub_and_hot_reload()
{
    TempDir dir("events-watch");
    CHECK(!dir.path.empty());

    // Script a: subscribes to "ping" and logs payload; also tests off().
    CHECK(dir.write("a.luau", R"(
        local count = 0
        local temp_tok = vise.events.on("temp", function()
            vise.log("temp should not fire")
        end)
        assert(type(temp_tok) == "number" and temp_tok >= 1)
        assert(vise.events.off(temp_tok) == true)
        assert(vise.events.off(temp_tok) == false)

        vise.events.on("ping", function(p)
            count += 1
            vise.log("a_v1:" .. tostring(count) .. ":" .. p.msg .. ":" .. tostring(p.nums[2]))
        end)
    )"));

    // Script b: emits "ping" and "temp" on each tick.
    CHECK(dir.write("b.luau", R"(
        local seq = 0
        vise.on_tick(function()
            seq += 1
            local t = vise.events.emit("temp", "ignored")
            assert(t == 0)
            local n = vise.events.emit("ping", { msg = "hi" .. tostring(seq), nums = { 10, 20, 30 } })
            vise.log("b_emitted:" .. tostring(n))
        end)
    )"));

    Host host;
    CHECK(host.start());
    CHECK(host.watch(dir.path) == VISE_OK);

    // Two polls at 0.25s to confirm initial directory snapshot.
    CHECK(host.core.dispatch(0.0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
          host.logs.event_failures == 0);
    CHECK(host.logs.infos.size() == 2u);
    CHECK(host.logs.infos[0] == "a_v1:1:hi1:20");
    CHECK(host.logs.infos[1] == "b_emitted:1");

    // Hot-reload a.luau -> old listener MUST be auto-cleaned, only v2 runs!
    CHECK(dir.write("a.luau", R"(
        vise.events.on("ping", function(p)
            vise.log("a_v2:" .. p.msg)
        end)
    )"));
    CHECK(host.core.dispatch(0.25) == VISE_OK); // Observe change
    CHECK(host.core.dispatch(0.25) == VISE_OK); // Confirm & reload + tick
    CHECK(host.logs.reload_failures == 0 && host.logs.event_failures == 0);
    // Find the last two info lines from the reloaded tick:
    CHECK(host.logs.infos.size() >= 2u);
    CHECK(host.logs.infos[host.logs.infos.size() - 2] == "a_v2:hi3");
    CHECK(host.logs.infos.back() == "b_emitted:1");

    // Rejected reload of a.luau: subscribes & emits before failing -> must NOT leak listener!
    CHECK(dir.write("a.luau", R"(
        vise.events.on("ping", function()
            vise.log("LEAKED_CANDIDATE")
        end)
        vise.events.emit("ping", { msg = "bad", nums = { 1, 2 } })
        local boom
        boom()
    )"));
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 1u);
    for (const auto& line : host.logs.infos) {
        CHECK(line != "LEAKED_CANDIDATE");
    }
    CHECK(host.logs.infos[host.logs.infos.size() - 2] == "a_v2:hi5");
    CHECK(host.logs.infos.back() == "b_emitted:1");

    // Delete a.luau -> subscription MUST be cleaned up automatically on unload!
    CHECK(std::filesystem::remove(dir.path / "a.luau"));
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.last_info() == "b_emitted:0");
    host.plugin.stop();

    // Error containment + recursion depth cap (queue-source host).
    Host host2;
    CHECK(host2.start());
    CHECK(host2.queue(R"(
        local ok_ro = pcall(function() vise.events.emit = nil end)
        assert(not ok_ro)

        local peer_ran = false
        vise.events.on("boom", function()
            error("listener failed")
        end)
        vise.events.on("boom", function(v)
            peer_ran = (v == "still_here")
        end)

        local depth_hit = false
        vise.events.on("loop", function(n)
            local ok, err = pcall(vise.events.emit, "loop", n + 1)
            if not ok and string.find(tostring(err), "recursion", 1, true) ~= nil then
                depth_hit = true
            end
        end)

        vise.on_tick(function()
            local delivered = vise.events.emit("boom", "still_here")
            assert(delivered == 2)
            assert(peer_ran == true)
            vise.events.emit("loop", 0)
            assert(depth_hit == true)
            vise.log("events_guard_ok")
        end)
    )") == VISE_OK);
    CHECK(host2.core.dispatch(0.016) == VISE_OK);
    CHECK(host2.logs.reload_failures == 0 && host2.logs.tick_failures == 0);
    CHECK(host2.logs.event_failures == 1u);
    CHECK(host2.logs.last_info() == "events_guard_ok");
    return true;
}

bool storage_persistence_and_isolation()
{
    TempDir dir("storage-watch");
    CHECK(!dir.path.empty());

    CHECK(dir.write("alpha.luau", R"(
        local ok_ro = pcall(function() vise.storage.set = nil end)
        assert(not ok_ro)
        local ok_bad_k = pcall(vise.storage.get, "")
        local ok_bad_v = pcall(vise.storage.set, "fn", function() end)
        local ok_nan = pcall(vise.storage.set, "nan", 0 / 0)
        assert(not ok_bad_k and not ok_bad_v and not ok_nan)

        assert(vise.storage.set("flag", true) == true)
        assert(vise.storage.set("num", 123.5) == true)
        assert(vise.storage.set("str", "Vice City") == true)
        assert(vise.storage.set("arr", { 1, 2, 3 }) == true)
        assert(vise.storage.set("obj", { name = "Home", x = 10.5, y = -20.25 }) == true)
        assert(vise.storage.set("ephemeral", "bye") == true)
        assert(vise.storage.remove("ephemeral") == true)
        assert(vise.storage.remove("ephemeral") == false)

        -- Cap check: > 64 KiB must fail cleanly without losing saved keys.
        local big = {}
        for i = 1, 6 do
            big["k" .. tostring(i)] = string.rep("z", 14000)
        end
        assert(vise.storage.set("oversized", big) == false)

        local ks = vise.storage.keys()
        assert(#ks == 5)
        vise.log("alpha_saved")
    )"));

    CHECK(dir.write("beta.luau", R"(
        -- Must be isolated from alpha.luau!
        assert(vise.storage.get("str") == nil)
        assert(vise.storage.set("str", "Beta Only") == true)
        vise.log("beta_saved")
    )"));

    // Session 1: write to disk.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.infos.size() == 2u);
        host.plugin.stop();
    }

    // Verify JSON files exist in <scripts_dir>/.data/ and no stray .tmp files exist.
    const auto data_dir = dir.path / ".data";
    CHECK(std::filesystem::is_regular_file(data_dir / "alpha.json"));
    CHECK(std::filesystem::is_regular_file(data_dir / "beta.json"));
    for (const auto& entry : std::filesystem::directory_iterator(data_dir)) {
        const auto fname = entry.path().filename().string();
        CHECK(fname.find(".tmp.") == std::string::npos);
    }

    // Session 2: brand new plugin instance reads persisted data from disk!
    CHECK(dir.write("alpha.luau", R"(
        assert(vise.storage.get("flag") == true)
        assert(vise.storage.get("num") == 123.5)
        assert(vise.storage.get("str") == "Vice City")
        local arr = vise.storage.get("arr")
        assert(type(arr) == "table" and #arr == 3 and arr[3] == 3)
        local obj = vise.storage.get("obj")
        assert(type(obj) == "table" and obj.name == "Home" and obj.x == 10.5 and obj.y == -20.25)
        assert(vise.storage.get("ephemeral") == nil)
        assert(vise.storage.get("oversized") == nil)
        assert(vise.storage.clear() == true)
        assert(#vise.storage.keys() == 0)
        vise.log("alpha_reloaded_and_cleared")
    )"));
    CHECK(dir.write("beta.luau", R"(
        assert(vise.storage.get("str") == "Beta Only")
        vise.log("beta_reloaded")
    )"));

    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.infos.size() == 2u);
        CHECK(host.logs.infos[0] == "alpha_reloaded_and_cleared");
        CHECK(host.logs.infos[1] == "beta_reloaded");
        host.plugin.stop();
    }

    return true;
}

bool input_offline_and_invalid_keys()
{
    Host host;
    CHECK(host.start());
    CHECK(host.queue(R"(
        local ok_ro = pcall(function() vise.input.is_down = nil end)
        assert(not ok_ro)

        -- Friendly names & numeric VKs return boolean (false when offline/not foreground).
        for _, key in ipairs({ "F7", "f7", "W", "w", "SPACE", "SHIFT", "NUMPAD5", "CTRL", "ENTER", 0x76, 0x20 }) do
            assert(type(vise.input.is_down(key)) == "boolean")
            assert(type(vise.input.just_pressed(key)) == "boolean")
        end

        -- Invalid key names & out-of-range numbers safely return false.
        for _, bad in ipairs({ "", "NO_SUCH_KEY", "F0", "F99", -1, 256, 1.5, 0 / 0 }) do
            assert(vise.input.is_down(bad) == false)
            assert(vise.input.just_pressed(bad) == false)
        end

        -- Wrong types raise pcall-catchable errors.
        local ok1 = pcall(vise.input.is_down, nil)
        local ok2 = pcall(vise.input.just_pressed, {})
        assert(not ok1 and not ok2)

        vise.on_tick(function()
            assert(vise.input.is_down("INVALID") == false)
            assert(vise.input.just_pressed("INVALID") == false)
            assert(type(vise.input.just_pressed("F2")) == "boolean")
            assert(type(vise.input.just_pressed("NUMPAD5")) == "boolean")
            vise.log("input_ok")
        end)
    )") == VISE_OK);

    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.core.dispatch(0.016) == VISE_OK);
    CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
    CHECK(host.logs.last_info() == "input_ok");
    return true;
}

struct MockShowcaseState {
    static constexpr uint64_t ped_lo = 0x1020304050607080ULL;
    static constexpr uint64_t ped_hi = 0x90A0B0C0D0E0F001ULL;
    static constexpr uint64_t veh_lo = 0x2233445566778899ULL;
    static constexpr uint64_t veh_hi = 0xAABBCCDDEEFF0011ULL;
    bool set_vel_called = false;
    bool teleport_called = false;
    bool heading_called = false;
    bool focus_called = false;
    bool clear_focus_called = false;
    bool weather_state_called = false;
    bool beaufort_called = false;
    int32_t last_beaufort = -99;
    bool last_beaufort_enable = false;
    bool gravity_well_called = false;
    bool delete_well_called = false;
    float well_x = 0.0f;
    float well_y = 0.0f;
    float well_z = 0.0f;
    float last_time_scale = 1.0f;
    bool entity_gravity_restored = false;
    bool veh_fixed_called = false;
    int tyre_fixed_count = 0;
    bool siren_called = false;
    bool fullbeam_called = false;
    float vel_x = 0.0f;
    float vel_y = 0.0f;
    float vel_z = 0.0f;
    float tp_x = 0.0f;
    float tp_y = 0.0f;
    float tp_z = 0.0f;
    float tp_heading = 0.0f;
};

vise_status_t mock_ped_id(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(MockShowcaseState::ped_lo, 0u);
    ctx.set_return_u64(MockShowcaseState::ped_hi, 1u);
    return VISE_OK;
}

vise_status_t mock_veh_handle(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(MockShowcaseState::veh_lo, 0u);
    ctx.set_return_u64(MockShowcaseState::veh_hi, 1u);
    return VISE_OK;
}

vise_status_t mock_forward_north(void*, vise::core::NativeCallContext& ctx) noexcept
{
    const uint32_t bx = std::bit_cast<uint32_t>(0.0f);
    const uint32_t by = std::bit_cast<uint32_t>(1.0f);
    const uint32_t bz = std::bit_cast<uint32_t>(0.0f);
    ctx.set_return_u64(static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u), 0u);
    ctx.set_return_u64(static_cast<uint64_t>(bz), 1u);
    return VISE_OK;
}

vise_status_t mock_zero_vec3(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0u, 0u);
    ctx.set_return_u64(0u, 1u);
    return VISE_OK;
}

vise_status_t mock_set_focus(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->focus_called = true;
    return VISE_OK;
}

vise_status_t mock_clear_focus(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->clear_focus_called = true;
    return VISE_OK;
}

vise_status_t mock_set_weather_state(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->weather_state_called = true;
    return VISE_OK;
}

vise_status_t mock_beaufort(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    st.beaufort_called = true;
    st.last_beaufort = ctx.arg_i32(0u);
    st.last_beaufort_enable = ctx.arg_u64(1u) != 0u;
    return VISE_OK;
}

vise_status_t mock_create_gravity_well(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    // Signature: i32, h (2 slots), f32 x (slot 3), f32 y (slot 4), f32 z (slot 5), ...
    st.well_x = ctx.arg_f32(3u);
    st.well_y = ctx.arg_f32(4u);
    st.well_z = ctx.arg_f32(5u);
    st.gravity_well_called = true;
    ctx.set_return_i32(7, 0u);
    return VISE_OK;
}

vise_status_t mock_delete_gravity_well(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->delete_well_called = true;
    return VISE_OK;
}

vise_status_t mock_set_time_scale(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    static_cast<MockShowcaseState*>(user)->last_time_scale = ctx.arg_f32(0u);
    return VISE_OK;
}

vise_status_t mock_set_entity_gravity(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_u64(2u) != 0u)
        static_cast<MockShowcaseState*>(user)->entity_gravity_restored = true;
    return VISE_OK;
}

vise_status_t mock_set_vehicle_fixed(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->veh_fixed_called = true;
    return VISE_OK;
}

vise_status_t mock_set_tyre_fixed(void* user, vise::core::NativeCallContext&) noexcept
{
    ++static_cast<MockShowcaseState*>(user)->tyre_fixed_count;
    return VISE_OK;
}

vise_status_t mock_set_siren(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->siren_called = true;
    return VISE_OK;
}

vise_status_t mock_set_fullbeam(void* user, vise::core::NativeCallContext&) noexcept
{
    static_cast<MockShowcaseState*>(user)->fullbeam_called = true;
    return VISE_OK;
}

vise_status_t mock_return_true(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(1u, 0u);
    return VISE_OK;
}

vise_status_t mock_return_false(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0u, 0u);
    return VISE_OK;
}

vise_status_t mock_noop(void*, vise::core::NativeCallContext&) noexcept
{
    return VISE_OK;
}

vise_status_t mock_null_handle(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(0u, 0u);
    ctx.set_return_u64(0u, 1u);
    return VISE_OK;
}

vise_status_t mock_coords(void*, vise::core::NativeCallContext& ctx) noexcept
{
    const uint32_t bx = std::bit_cast<uint32_t>(100.0f);
    const uint32_t by = std::bit_cast<uint32_t>(200.0f);
    const uint32_t bz = std::bit_cast<uint32_t>(25.0f);
    ctx.set_return_u64(static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u), 0u);
    ctx.set_return_u64(static_cast<uint64_t>(bz), 1u);
    return VISE_OK;
}

vise_status_t mock_cam_rot_rad(void*, vise::core::NativeCallContext& ctx) noexcept
{
    // 0 pitch, 0 roll, 0 rad yaw (+Y north).
    ctx.set_return_u64(0u, 0u);
    ctx.set_return_u64(0u, 1u);
    return VISE_OK;
}

vise_status_t mock_heading_rad(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_f32(1.5707963f, 0u); // pi/2 radians = 90 degrees
    return VISE_OK;
}

vise_status_t mock_speed(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_f32(10.0f, 0u);
    return VISE_OK;
}

vise_status_t mock_clock_hour(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(18, 0u);
    return VISE_OK;
}

vise_status_t mock_clock_min(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(45, 0u);
    return VISE_OK;
}

vise_status_t mock_set_velocity(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    const uint64_t lo = ctx.arg_u64(2u);
    const uint64_t hi = ctx.arg_u64(3u);
    st.vel_x = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
    st.vel_y = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
    st.vel_z = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
    st.set_vel_called = true;
    return VISE_OK;
}

vise_status_t mock_set_coords_no_off(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    const uint64_t lo = ctx.arg_u64(2u);
    const uint64_t hi = ctx.arg_u64(3u);
    st.tp_x = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
    st.tp_y = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
    st.tp_z = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
    st.teleport_called = true;
    return VISE_OK;
}

vise_status_t mock_set_heading(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& st = *static_cast<MockShowcaseState*>(user);
    st.tp_heading = ctx.arg_f32(2u);
    st.heading_called = true;
    return VISE_OK;
}

struct SimpleUiBridge {
    std::string click_label;
    std::vector<std::string> texts;
    std::vector<std::string> hud_texts;

    vise_luau_ui_bridge_v1 table() noexcept
    {
        vise_luau_ui_bridge_v1 b{};
        b.size = sizeof(b);
        b.ctx = this;
        b.begin_window = [](void*, const char*, float, float, float, float, uint32_t) -> int {
            return 1;
        };
        b.end_window = [](void*) {};
        b.text = [](void* ctx, const char* s) {
            static_cast<SimpleUiBridge*>(ctx)->texts.emplace_back(s ? s : "");
        };
        b.button = [](void* ctx, const char* label) -> int {
            auto& self = *static_cast<SimpleUiBridge*>(ctx);
            return (!self.click_label.empty() && label && self.click_label == label) ? 1 : 0;
        };
        b.checkbox = [](void*, const char*, int*) -> int { return 0; };
        b.slider_float = [](void*, const char*, float*, float, float) -> int { return 0; };
        b.slider_int = [](void*, const char*, int*, int, int) -> int { return 0; };
        b.separator = [](void*) {};
        b.same_line = [](void*) {};
        b.push_color = [](void*, uint32_t, float, float, float, float) {};
        b.pop_color = [](void*, int) {};
        b.draw_rect = [](void*, float, float, float, float, float, float, float, float, float) {};
        b.draw_text = [](void* ctx, float, float, const char* s, float, float, float, float) {
            static_cast<SimpleUiBridge*>(ctx)->hud_texts.emplace_back(s ? s : "");
        };
        b.draw_line = [](void*, float, float, float, float, float, float, float, float, float) {};
        return b;
    }
};

bool showcases_smoke()
{
    std::string super_src;
    std::string hud_src;
    std::string tour_src;
    std::string stunt_src;
    std::string storm_src;
    std::string grav_src;
    const auto examples_dir = std::filesystem::path(luau_examples_dir);
    CHECK(read_file_text(examples_dir / "super_powers.luau", super_src));
    CHECK(read_file_text(examples_dir / "session_logger_hud.luau", hud_src));
    CHECK(read_file_text(examples_dir / "leonida_tour.luau", tour_src));
    CHECK(read_file_text(examples_dir / "stunt_vehicle_plus.luau", stunt_src));
    CHECK(read_file_text(examples_dir / "storm_director.luau", storm_src));
    CHECK(read_file_text(examples_dir / "gravity_sandbox.luau", grav_src));

    TempDir dir("showcases");
    CHECK(!dir.path.empty());
    CHECK(dir.write("super_powers.luau", super_src));
    CHECK(dir.write("session_logger_hud.luau", hud_src));
    CHECK(dir.write("leonida_tour.luau", tour_src));
    CHECK(dir.write("stunt_vehicle_plus.luau", stunt_src));
    CHECK(dir.write("storm_director.luau", storm_src));
    CHECK(dir.write("gravity_sandbox.luau", grav_src));

    // Part A: offline mode (no natives) — all 6 showcase scripts compile, load, and tick cleanly.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.event_failures == 0);
        host.plugin.stop();
    }

    // Part B: with mock NativeRegistry + UI bridge + cross-script events + disk persistence.
    {
        MockShowcaseState st{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x6471F11FF69D8A77ULL, mock_ped_id, &st, "PLAYER::PLAYER_PED_ID") == VISE_OK);
        CHECK(reg.register_native(0x2DFE46C8D8A0DAA1ULL, mock_ped_id, &st, "PLAYER::GET_PLAYER_PED") == VISE_OK);
        CHECK(reg.register_native(0xE5D157829F6B52FEULL, mock_null_handle, &st, "PED::GET_VEHICLE_PED_IS_USING") == VISE_OK);
        CHECK(reg.register_native(0xD1F0E9882BD42914ULL, mock_return_true, &st, "ENTITY::DOES_ENTITY_EXIST") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &st, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x91D0AAF83DCF226AULL, mock_heading_rad, &st, "ENTITY::GET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x5ACC207E04945AEFULL, mock_speed, &st, "ENTITY::GET_ENTITY_SPEED") == VISE_OK);
        CHECK(reg.register_native(0x53E25C7ADC65CCAEULL, mock_set_coords_no_off, &st, "ENTITY::SET_ENTITY_COORDS_NO_OFFSET") == VISE_OK);
        CHECK(reg.register_native(0xBA3B9AE430D463F9ULL, mock_set_heading, &st, "ENTITY::SET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x294E68AB82610485ULL, mock_noop, &st, "ENTITY::FREEZE_ENTITY_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x6188D2D66A786EC4ULL, mock_return_true, &st, "ENTITY::PLACE_ENTITY_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0xEC63BA54940423B9ULL, mock_return_true, &st, "ENTITY::HAS_COLLISION_LOADED_AROUND_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x9D5FCC36F5C8DF0EULL, mock_noop, &st, "STREAMING::REQUEST_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0xAF2E76B07C5728E9ULL, mock_noop, &st, "STREAMING::REQUEST_ADDITIONAL_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0x99BABF1DDA091077ULL, mock_set_focus, &st, "STREAMING::SET_FOCUS_POS_AND_VEL") == VISE_OK);
        CHECK(reg.register_native(0x1B6C104179335083ULL, mock_clear_focus, &st, "STREAMING::CLEAR_FOCUS") == VISE_OK);
        CHECK(reg.register_native(0x3D4E6E6637D30DF7ULL, mock_clock_hour, &st, "CLOCK::GET_CLOCK_HOURS") == VISE_OK);
        CHECK(reg.register_native(0x47DC2440B1E9DDCEULL, mock_clock_min, &st, "CLOCK::GET_CLOCK_MINUTES") == VISE_OK);
        CHECK(reg.register_native(0x4C80A64DFE011982ULL, mock_return_true, &st, "PED::IS_PED_ON_FOOT") == VISE_OK);
        CHECK(reg.register_native(0x3BD903475A3C78C9ULL, mock_noop, &st, "ENTITY::SET_ENTITY_INVINCIBLE") == VISE_OK);
        CHECK(reg.register_native(0xA95AB1D54ED7C88FULL, mock_noop, &st, "PED::SET_PED_CAN_RAGDOLL") == VISE_OK);
        CHECK(reg.register_native(0x5AF5C62EF7A407F0ULL, mock_noop, &st, "PED::SET_PED_MOVE_RATE_OVERRIDE") == VISE_OK);
        CHECK(reg.register_native(0xB68DFF497791C813ULL, mock_return_false, &st, "ENTITY::IS_ENTITY_IN_AIR") == VISE_OK);
        CHECK(reg.register_native(0xFF5F4068312543A6ULL, mock_return_false, &st, "PED::IS_PED_JUMPING") == VISE_OK);
        CHECK(reg.register_native(0x0E3B205C046D5EFDULL, mock_return_false, &st, "PED::IS_PED_FALLING") == VISE_OK);
        CHECK(reg.register_native(0x0667F0282335E6E2ULL, mock_return_false, &st, "PED::IS_PED_PERFORMING_MELEE_ACTION") == VISE_OK);
        CHECK(reg.register_native(0xF467A691A6ACDFDFULL, mock_coords, &st, "CAMERA::GET_GAMEPLAY_CAM_COORD") == VISE_OK);
        CHECK(reg.register_native(0xA7D6A859FDAD2D4AULL, mock_cam_rot_rad, &st, "CAMERA::GET_GAMEPLAY_CAM_ROT") == VISE_OK);
        CHECK(reg.register_native(0x91692E90E3664484ULL, mock_set_velocity, &st, "ENTITY::SET_ENTITY_VELOCITY") == VISE_OK);
        CHECK(reg.register_native(0xA44F6468DBED263FULL, mock_forward_north, &st, "ENTITY::GET_ENTITY_FORWARD_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x95BE623A0D24F67EULL, mock_zero_vec3, &st, "ENTITY::GET_ENTITY_SPEED_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x5EF7C058F31248D7ULL, mock_set_entity_gravity, &st, "ENTITY::SET_ENTITY_HAS_GRAVITY") == VISE_OK);
        CHECK(reg.register_native(0x588ADBCC60B33179ULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_GRAVITY") == VISE_OK);
        CHECK(reg.register_native(0xCF8DF71A16CBEA4CULL, mock_create_gravity_well, &st, "PED::CREATE_GRAVITY_WELL") == VISE_OK);
        CHECK(reg.register_native(0xB43F5E0F3C2A7E5CULL, mock_delete_gravity_well, &st, "PED::_DELETE_GRAVITY_WELL") == VISE_OK);
        CHECK(reg.register_native(0x3811EA41E678F3BFULL, mock_return_true, &st, "PED::_DOES_GRAVITY_WELL_EXIST") == VISE_OK);
        CHECK(reg.register_native(0xAF7AB7A9697D509FULL, mock_set_time_scale, &st, "MISC::SET_TIME_SCALE") == VISE_OK);
        CHECK(reg.register_native(0x5E2192A205C1C357ULL, mock_set_weather_state, &st, "MISC::SET_CURR_WEATHER_STATE") == VISE_OK);
        CHECK(reg.register_native(0x9001C33C7F5C670EULL, mock_noop, &st, "MISC::CLEAR_OVERRIDE_WEATHER") == VISE_OK);
        CHECK(reg.register_native(0xECE1B51627A201A3ULL, mock_noop, &st, "MISC::CLEAR_WEATHER_TYPE_PERSIST") == VISE_OK);
        CHECK(reg.register_native(0x247EEB5028B53208ULL, mock_noop, &st, "MISC::_SET_WEATHER_TYPE_FROZEN") == VISE_OK);
        CHECK(reg.register_native(0xD97CF029E6C203FAULL, mock_noop, &st, "MISC::SET_RAIN") == VISE_OK);
        CHECK(reg.register_native(0x23FB56602FF3D27DULL, mock_noop, &st, "MISC::SET_WIND_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xAEF05F7FC9624A4DULL, mock_noop, &st, "MISC::FORCE_LIGHTNING_FLASH") == VISE_OK);
        CHECK(reg.register_native(0x077EC09603F21411ULL, mock_beaufort, &st, "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE") == VISE_OK);
        CHECK(reg.register_native(0x72311B09CC69CACFULL, mock_noop, &st, "WATER::SET_CALMED_WAVE_HEIGHT_SCALER") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

        // 1. super_powers: Click "Dash Now (NUMPAD5)" -> next tick dashes & emits telemetry!
        ui.click_label = "Dash Now (NUMPAD5)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.set_vel_called);
        CHECK(std::fabs(st.vel_y - 36.0f) < 0.01f); // Radians yaw=0 -> +Y north!

        // 2. session_logger_hud: Click "Save Current Spot (NUMPAD0)" -> persists warp spot!
        ui.click_label = "Save Current Spot (NUMPAD0)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(std::filesystem::is_regular_file(dir.path / ".data" / "super_powers.json"));
        CHECK(std::filesystem::is_regular_file(dir.path / ".data" / "session_logger_hud.json"));

        // 3. leonida_tour: Click "Next (]) >" -> streams collision, teleports, settles, persists!
        ui.click_label = "Next (]) >";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        for (int i = 0; i < 6; ++i)
            CHECK(host.core.dispatch(0.10) == VISE_OK);
        CHECK(st.focus_called);
        CHECK(st.teleport_called);
        CHECK(st.clear_focus_called);
        CHECK(std::filesystem::is_regular_file(dir.path / ".data" / "leonida_tour.json"));

        // 4. storm_director: Click "Hurricane" -> sets weather state + Beaufort 12, then clean restore!
        ui.click_label = "Hurricane";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.weather_state_called);
        CHECK(st.beaufort_called);
        CHECK(st.last_beaufort == 12 && st.last_beaufort_enable);
        CHECK(std::filesystem::is_regular_file(dir.path / ".data" / "storm_director.json"));

        ui.click_label = "Restore Natural (-)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.last_beaufort == -1 && !st.last_beaufort_enable);

        // 5. gravity_sandbox: Spawn Gravity Well ahead of +Y cam aim, toggle Bullet-Time, then Restore All!
        ui.click_label = "Spawn Gravity Well (Y)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.gravity_well_called);
        CHECK(st.well_y > 210.0f); // cam_y=200 + 14m * +Y (radians yaw=0)!
        CHECK(std::filesystem::is_regular_file(dir.path / ".data" / "gravity_sandbox.json"));

        ui.click_label = "Bullet-Time: OFF (P)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(std::fabs(st.last_time_scale - 0.35f) < 0.01f);

        ui.click_label = "Restore All (;)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.05) == VISE_OK);
        CHECK(st.delete_well_called);
        CHECK(st.entity_gravity_restored);
        CHECK(std::fabs(st.last_time_scale - 1.0f) < 0.01f);

        // Verify session_logger_hud HUD received cross-script telemetry & heading 90 deg!
        ui.click_label.clear();
        ui.hud_texts.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        bool saw_telemetry_event = false;
        bool saw_heading_90 = false;
        for (const auto& line : ui.hud_texts) {
            if (line.find("gravity_sandbox.") != std::string::npos ||
                line.find("storm_director.") != std::string::npos ||
                line.find("leonida_tour.") != std::string::npos)
                saw_telemetry_event = true;
            if (line.find("90") != std::string::npos)
                saw_heading_90 = true;
        }
        CHECK(saw_telemetry_event);
        CHECK(saw_heading_90);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0);

        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    // Part C: stunt_vehicle_plus in-vehicle mock smoke (Rocket Boost, Car Jump, 6-Tyre Repair, Lightshow).
    {
        TempDir veh_dir("showcases-veh");
        CHECK(!veh_dir.path.empty());
        CHECK(veh_dir.write("stunt_vehicle_plus.luau", stunt_src));

        MockShowcaseState st{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x2DFE46C8D8A0DAA1ULL, mock_ped_id, &st, "PLAYER::GET_PLAYER_PED") == VISE_OK);
        CHECK(reg.register_native(0xE5D157829F6B52FEULL, mock_veh_handle, &st, "PED::GET_VEHICLE_PED_IS_USING") == VISE_OK);
        CHECK(reg.register_native(0xD1F0E9882BD42914ULL, mock_return_true, &st, "ENTITY::DOES_ENTITY_EXIST") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &st, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x5ACC207E04945AEFULL, mock_speed, &st, "ENTITY::GET_ENTITY_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xA44F6468DBED263FULL, mock_forward_north, &st, "ENTITY::GET_ENTITY_FORWARD_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x95BE623A0D24F67EULL, mock_zero_vec3, &st, "ENTITY::GET_ENTITY_SPEED_VECTOR") == VISE_OK);
        CHECK(reg.register_native(0x91692E90E3664484ULL, mock_set_velocity, &st, "ENTITY::SET_ENTITY_VELOCITY") == VISE_OK);
        CHECK(reg.register_native(0xF8608BD96BB7A1E7ULL, mock_noop, &st, "VEHICLE::_SET_NITROUS_LEVEL") == VISE_OK);
        CHECK(reg.register_native(0xD69AB11FF2A2EE6AULL, mock_return_true, &st, "VEHICLE::IS_VEHICLE_ON_ALL_WHEELS") == VISE_OK);
        CHECK(reg.register_native(0x562E51A9867EED7DULL, mock_set_vehicle_fixed, &st, "VEHICLE::SET_VEHICLE_FIXED") == VISE_OK);
        CHECK(reg.register_native(0xE96DF8FD94B93678ULL, mock_set_tyre_fixed, &st, "VEHICLE::SET_VEHICLE_TYRE_FIXED") == VISE_OK);
        CHECK(reg.register_native(0xCAEF901A142F5B16ULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_TYRES_CAN_BURST") == VISE_OK);
        CHECK(reg.register_native(0x116EA2F58A73CB9FULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_DIRT_LEVEL") == VISE_OK);
        CHECK(reg.register_native(0x5575CDEB38C8B5A0ULL, mock_noop, &st, "VEHICLE::_SET_INTERIOR_DIRT_LEVEL") == VISE_OK);
        CHECK(reg.register_native(0x64F3F1110638A77EULL, mock_noop, &st, "VEHICLE::_RESET_ALL_VEHICLE_DIRT") == VISE_OK);
        CHECK(reg.register_native(0x74B9AB107423A466ULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_ENGINE_HEALTH") == VISE_OK);
        CHECK(reg.register_native(0x3465D18749B305EBULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_ENGINE_ON") == VISE_OK);
        CHECK(reg.register_native(0xFE1F80AD8D9CCCDAULL, mock_return_true, &st, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0xBF8DB1700AE93DC1ULL, mock_set_siren, &st, "VEHICLE::SET_VEHICLE_SIREN") == VISE_OK);
        CHECK(reg.register_native(0x9408EC238C9C66B2ULL, mock_set_fullbeam, &st, "VEHICLE::SET_VEHICLE_FULLBEAM") == VISE_OK);
        CHECK(reg.register_native(0x330984446DA4D737ULL, mock_noop, &st, "VEHICLE::_SET_VEHICLE_ALL_LIGHTS_ON") == VISE_OK);
        CHECK(reg.register_native(0x1561A233A564614AULL, mock_noop, &st, "VEHICLE::SET_VEHICLE_INDICATOR_LIGHTS") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(veh_dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);

        // Rocket Burst -> forward +Y velocity
        ui.click_label = "Rocket Burst (Hold X)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.set_vel_called && st.vel_y > 10.0f);

        // Car Jump -> upward +Z velocity
        ui.click_label = "Car Jump (B)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.vel_z >= 11.0f);

        // Flip & 6-Tyre Repair
        ui.click_label = "Flip & 6-Tyre Repair (V)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.veh_fixed_called);
        CHECK(st.tyre_fixed_count == 6);

        // Siren & Fullbeam Lightshow
        ui.click_label = "Start Lightshow (H)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(st.siren_called && st.fullbeam_called);
        CHECK(std::filesystem::is_regular_file(veh_dir.path / ".data" / "stunt_vehicle_plus.json"));

        ui.click_label.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0);

        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    // Part D: native_inspector.luau + protagonist_switcher.luau offline + mock runtime tests.
    {
        std::string inspector_src;
        std::string switcher_src;
        CHECK(read_file_text(examples_dir / "native_inspector.luau", inspector_src));
        CHECK(read_file_text(examples_dir / "protagonist_switcher.luau", switcher_src));

        TempDir dev_dir("showcases-dev-toolkit");
        CHECK(!dev_dir.path.empty());
        CHECK(dev_dir.write("native_inspector.luau", inspector_src));
        CHECK(dev_dir.write("protagonist_switcher.luau", switcher_src));

        // D.1: Offline mode (no natives) — both scripts load, tick, and render cleanly.
        {
            Host host;
            CHECK(host.start());
            CHECK(host.watch(dev_dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.core.dispatch(0.016) == VISE_OK);
            CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
                  host.logs.event_failures == 0);
            host.plugin.stop();
        }

        // D.2: Mock 1.0.2.1 native runtime exercising bookmarks, snapshots, streaming warp,
        //      and safe Path A protagonist swapping (both partner ped & PersChar fallback).
        CHECK(dev_dir.write("test_observer.luau", R"(
            local want_dump = false
            local want_swap_jason = false

            vise.events.on("inspector:snapshot", function(p)
                assert(type(p) == "table")
                assert(type(p.heading_rad) == "number" and type(p.heading_deg) == "number")
                vise.log(string.format(
                    "obs_snap:%s:%s:%d:%s:%s:%d",
                    tostring(p.tag),
                    tostring(p.protagonist),
                    math.floor(p.heading_deg + 0.5),
                    tostring(p.ped_model),
                    tostring(p.vehicle_model),
                    math.floor(p.bookmark_count)
                ))
            end)

            vise.events.on("protagonist:swapped", function(p)
                assert(type(p) == "table")
                vise.log(string.format(
                    "obs_swap:%s->%s:%d:%s:%s",
                    tostring(p.from),
                    tostring(p.to),
                    math.floor(p.swap_count),
                    tostring(p.method),
                    tostring(p.resolve_source)
                ))
            end)

            vise.on_tick(function()
                if want_dump then
                    want_dump = false
                    vise.events.emit("inspector:dump", { tag = "remote" })
                end
                if want_swap_jason then
                    want_swap_jason = false
                    vise.events.emit("protagonist:swap", "jason")
                end
            end)

            vise.ui.on_menu(function()
                vise.ui.window("Observer", function()
                    if vise.ui.button("Emit Inspector Dump") then
                        want_dump = true
                    end
                    if vise.ui.button("Emit Protagonist Swap") then
                        want_swap_jason = true
                    end
                end)
            end)
        )"));

        constexpr uint32_t kJasonHash = 0x072B3FF4u;
        constexpr uint32_t kLuciaHash = 0xD058819Fu;
        constexpr uint64_t kJasonPedLo = 0x1111222233334444ULL;
        constexpr uint64_t kJasonPedHi = 0x5555666677778888ULL;
        constexpr uint64_t kLuciaPedLo = 0xAAAABBBBCCCCDDDDULL;
        constexpr uint64_t kLuciaPedHi = 0xEEEEFFFF11112222ULL;
        constexpr uint64_t kPersCharLo = 0x4242424242424242ULL;
        constexpr uint64_t kPersCharHi = 0x2424242424242424ULL;
        constexpr uint64_t kPedModel = 0x6B13B6B43F959856ULL;
        constexpr uint64_t kVehModel = 0x4892BE1F9E76DE37ULL;

        struct MockToolkitState {
            MockShowcaseState base{};
            uint32_t active_char = kJasonHash;
            uint32_t partner_char = kLuciaHash;
            bool partner_direct_available = true;
            bool perschar_ready = false;
            bool switch_ready = false;
            bool query_perschar_called = false;
            bool get_perschar_ped_called = false;
            int swap_calls = 0;
            bool swap_args_valid = true;
        };

        auto mock_active_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            const auto& tk = *static_cast<MockToolkitState*>(u);
            if (tk.active_char == kJasonHash) {
                ctx.set_return_u64(kJasonPedLo, 0u);
                ctx.set_return_u64(kJasonPedHi, 1u);
            } else {
                ctx.set_return_u64(kLuciaPedLo, 0u);
                ctx.set_return_u64(kLuciaPedHi, 1u);
            }
            return VISE_OK;
        };
        auto mock_char_hash = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->active_char, 0u);
            return VISE_OK;
        };
        auto mock_partner_hash = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->partner_char, 0u);
            return VISE_OK;
        };
        auto mock_partner_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            const auto& tk = *static_cast<MockToolkitState*>(u);
            if (!tk.partner_direct_available) {
                ctx.set_return_u64(0u, 0u);
                ctx.set_return_u64(0u, 1u);
                return VISE_OK;
            }
            if (tk.partner_char == kLuciaHash) {
                ctx.set_return_u64(kLuciaPedLo, 0u);
                ctx.set_return_u64(kLuciaPedHi, 1u);
            } else {
                ctx.set_return_u64(kJasonPedLo, 0u);
                ctx.set_return_u64(kJasonPedHi, 1u);
            }
            return VISE_OK;
        };
        auto mock_perschar_ready = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->perschar_ready ? 1u : 0u, 0u);
            return VISE_OK;
        };
        auto mock_query_perschar = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& tk = *static_cast<MockToolkitState*>(u);
            tk.query_perschar_called = true;
            if (tk.perschar_ready) {
                ctx.set_return_u64(kPersCharLo, 0u);
                ctx.set_return_u64(kPersCharHi, 1u);
            } else {
                ctx.set_return_u64(0u, 0u);
                ctx.set_return_u64(0u, 1u);
            }
            return VISE_OK;
        };
        auto mock_perschar_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& tk = *static_cast<MockToolkitState*>(u);
            tk.get_perschar_ped_called = true;
            if (ctx.arg_u64(0u) == kPersCharLo &&
                ctx.arg_u64(1u) == kPersCharHi) {
                if (tk.partner_char == kLuciaHash) {
                    ctx.set_return_u64(kLuciaPedLo, 0u);
                    ctx.set_return_u64(kLuciaPedHi, 1u);
                } else {
                    ctx.set_return_u64(kJasonPedLo, 0u);
                    ctx.set_return_u64(kJasonPedHi, 1u);
                }
            } else {
                ctx.set_return_u64(0u, 0u);
                ctx.set_return_u64(0u, 1u);
            }
            return VISE_OK;
        };
        auto mock_switch_ready = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            ctx.set_return_u64(static_cast<MockToolkitState*>(u)->switch_ready ? 1u : 0u, 0u);
            return VISE_OK;
        };
        auto mock_change_player_to_ped = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& tk = *static_cast<MockToolkitState*>(u);
            // Exact 5-arg ABI: playerIdx=0, targetPed(slots 1..2), bKeepTasks=0, p3=0, p4=0
            const int32_t player_idx = ctx.arg_i32(0u);
            const uint64_t ped_lo = ctx.arg_u64(1u);
            const uint64_t ped_hi = ctx.arg_u64(2u);
            const uint64_t b_keep = ctx.arg_u64(3u);
            const uint64_t p3 = ctx.arg_u64(4u);
            const uint64_t p4 = ctx.arg_u64(5u);
            const bool expected_lucia =
                (tk.partner_char == kLuciaHash &&
                 ped_lo == kLuciaPedLo && ped_hi == kLuciaPedHi);
            const bool expected_jason =
                (tk.partner_char == kJasonHash &&
                 ped_lo == kJasonPedLo && ped_hi == kJasonPedHi);
            if (player_idx != 0 || !(expected_lucia || expected_jason) ||
                b_keep != 0u || p3 != 0u || p4 != 0u) {
                tk.swap_args_valid = false;
            }
            ++tk.swap_calls;
            std::swap(tk.active_char, tk.partner_char);
            ctx.set_return_u64(1u, 0u);
            return VISE_OK;
        };
        auto mock_entity_model = [](void*, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            const uint64_t lo = ctx.arg_u64(0u);
            if (lo == MockShowcaseState::veh_lo)
                ctx.set_return_u64(kVehModel, 0u);
            else
                ctx.set_return_u64(kPedModel, 0u);
            return VISE_OK;
        };

        MockToolkitState tk{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x2DFE46C8D8A0DAA1ULL, mock_active_ped, &tk, "PLAYER::GET_PLAYER_PED") == VISE_OK);
        CHECK(reg.register_native(0x6BB683FC651CCE47ULL, mock_char_hash, &tk, "PLAYER::_GET_PLAYER_CHARACTER_HASH") == VISE_OK);
        CHECK(reg.register_native(0xD619914E19AA62DDULL, mock_partner_hash, &tk, "PLAYER::_GET_PARTNER_PLAYER_CHARACTER_HASH") == VISE_OK);
        CHECK(reg.register_native(0xDA47D31E9BE29968ULL, mock_partner_ped, &tk, "PLAYER::_GET_PARTNER_PED") == VISE_OK);
        CHECK(reg.register_native(0xCD0642905E055F22ULL, mock_perschar_ready, &tk, "PERSCHAR::_IS_PERSISTENT_CHARACTER_ENTITY_READY") == VISE_OK);
        CHECK(reg.register_native(0xCFF4391AEED220A9ULL, mock_query_perschar, &tk, "PERSCHAR::_QUERY_PERSCHAR_INDEX_FROM_HASH") == VISE_OK);
        CHECK(reg.register_native(0x9351E011CE38F58EULL, mock_perschar_ped, &tk, "PERSCHAR::_GET_PERSCHAR_PED_INDEX") == VISE_OK);
        CHECK(reg.register_native(0xDDDB538E4C474272ULL, mock_return_false, &tk, "PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE") == VISE_OK);
        CHECK(reg.register_native(0x317FC19343F91A7BULL, mock_switch_ready, &tk, "PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH") == VISE_OK);
        CHECK(reg.register_native(0x0AB768C90340657CULL, mock_change_player_to_ped, &tk, "PLAYER::_CHANGE_PLAYER_TO_PED") == VISE_OK);
        CHECK(reg.register_native(0xD1F0E9882BD42914ULL, mock_return_true, &tk.base, "ENTITY::DOES_ENTITY_EXIST") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &tk.base, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x91D0AAF83DCF226AULL, mock_heading_rad, &tk.base, "ENTITY::GET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x6DEF2C9A2589560CULL, mock_entity_model, &tk, "ENTITY::GET_ENTITY_MODEL") == VISE_OK);
        CHECK(reg.register_native(0x5ACC207E04945AEFULL, mock_speed, &tk.base, "ENTITY::GET_ENTITY_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xE5D157829F6B52FEULL, mock_veh_handle, &tk.base, "PED::GET_VEHICLE_PED_IS_USING") == VISE_OK);
        CHECK(reg.register_native(0x294E68AB82610485ULL, mock_noop, &tk.base, "ENTITY::FREEZE_ENTITY_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x99BABF1DDA091077ULL, mock_set_focus, &tk.base, "STREAMING::SET_FOCUS_POS_AND_VEL") == VISE_OK);
        CHECK(reg.register_native(0xAF2E76B07C5728E9ULL, mock_noop, &tk.base, "STREAMING::REQUEST_ADDITIONAL_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0x9D5FCC36F5C8DF0EULL, mock_noop, &tk.base, "STREAMING::REQUEST_COLLISION_AT_COORD") == VISE_OK);
        CHECK(reg.register_native(0xEC63BA54940423B9ULL, mock_return_true, &tk.base, "ENTITY::HAS_COLLISION_LOADED_AROUND_POSITION") == VISE_OK);
        CHECK(reg.register_native(0x53E25C7ADC65CCAEULL, mock_set_coords_no_off, &tk.base, "ENTITY::SET_ENTITY_COORDS_NO_OFFSET") == VISE_OK);
        CHECK(reg.register_native(0xBA3B9AE430D463F9ULL, mock_set_heading, &tk.base, "ENTITY::SET_ENTITY_HEADING") == VISE_OK);
        CHECK(reg.register_native(0x6188D2D66A786EC4ULL, mock_return_true, &tk.base, "ENTITY::PLACE_ENTITY_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0xFE1F80AD8D9CCCDAULL, mock_return_true, &tk.base, "VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY") == VISE_OK);
        CHECK(reg.register_native(0x1B6C104179335083ULL, mock_clear_focus, &tk.base, "STREAMING::CLEAR_FOCUS") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dev_dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

        auto has_log = [&](std::string_view needle) {
            for (const auto& line : host.logs.infos) {
                if (line.find(needle) != std::string::npos)
                    return true;
            }
            return false;
        };

        // 1. native_inspector: Bookmark current spot -> persists to native_inspector.json
        ui.click_label = "Bookmark Now (F6)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        const auto inspector_json_path = dev_dir.path / ".data" / "native_inspector.json";
        CHECK(std::filesystem::is_regular_file(inspector_json_path));
        std::string inspector_json;
        CHECK(read_file_text(inspector_json_path, inspector_json));
        CHECK(inspector_json.find("\"bookmarks\"") != std::string::npos);
        CHECK(inspector_json.find("\"Jason\"") != std::string::npos);
        CHECK(inspector_json.find("0x6B13B6B43F959856") != std::string::npos);
        CHECK(inspector_json.find("0x4892BE1F9E76DE37") != std::string::npos);

        // 2. native_inspector: Dump Snapshot -> emits "inspector:snapshot" with radians->90deg!
        ui.click_label = "Dump Snapshot (F7)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_log("obs_snap:menu:Jason:90:0x6B13B6B43F959856:0x4892BE1F9E76DE37:1"));

        // 3. native_inspector: Programmatic "inspector:dump" event from peer script!
        ui.click_label = "Emit Inspector Dump";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(has_log("obs_snap:remote:Jason:90:0x6B13B6B43F959856:0x4892BE1F9E76DE37:1"));

        // 4. native_inspector: Cycle & Warp Bookmark -> collision-streaming teleport with radian heading!
        ui.click_label = "Cycle & Warp Bookmark (F8)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        for (int i = 0; i < 6; ++i)
            CHECK(host.core.dispatch(0.10) == VISE_OK);
        CHECK(tk.base.focus_called);
        CHECK(tk.base.teleport_called);
        CHECK(tk.base.heading_called);
        CHECK(std::fabs(tk.base.tp_heading - 1.5707963f) < 0.01f);
        CHECK(tk.base.clear_focus_called);

        // 5. protagonist_switcher: Refuses swap cleanly when partner ped is not ready!
        tk.switch_ready = false;
        ui.click_label = "Swap to Partner (F9)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(tk.swap_calls == 0);
        CHECK(has_log("not ready for switch"));

        // 6. protagonist_switcher: Safe Path A swap Jason -> Lucia via _GET_PARTNER_PED!
        tk.switch_ready = true;
        tk.partner_direct_available = true;
        ui.click_label = "Swap to Partner (F9)";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(tk.swap_calls == 1);
        CHECK(tk.swap_args_valid);
        CHECK(has_log("obs_swap:Jason->Lucia:1:path_a_sync:partner_ped"));
        const auto switcher_json_path = dev_dir.path / ".data" / "protagonist_switcher.json";
        CHECK(std::filesystem::is_regular_file(switcher_json_path));
        std::string switcher_json;
        CHECK(read_file_text(switcher_json_path, switcher_json));
        CHECK(switcher_json.find("\"swap_count\"") != std::string::npos);

        // 7. protagonist_switcher: PersChar fallback (_QUERY_PERSCHAR_INDEX_FROM_HASH ->
        //    _GET_PERSCHAR_PED_INDEX) triggered via cross-script "protagonist:swap" event!
        tk.partner_direct_available = false;
        tk.perschar_ready = true;
        ui.click_label = "Emit Protagonist Swap";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(tk.query_perschar_called);
        CHECK(tk.get_perschar_ped_called);
        CHECK(tk.swap_calls == 2);
        CHECK(tk.swap_args_valid);
        CHECK(has_log("obs_swap:Lucia->Jason:2:path_a_sync:perschar_lookup"));

        ui.click_label.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0);

        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    // Part E: chaos_sandbox.luau offline + mock 1.0.2.1 runtime tests (Ghost Town 0x,
    //         Leonida Rush Hour 3x cap + density, 4-cell Clear Area, vise.timer.every waves).
    {
        std::string chaos_src;
        CHECK(read_file_text(examples_dir / "chaos_sandbox.luau", chaos_src));

        TempDir chaos_dir("showcases-chaos");
        CHECK(!chaos_dir.path.empty());
        CHECK(chaos_dir.write("chaos_sandbox.luau", chaos_src));

        // E.1: Offline mode (no natives) — loads cleanly and showcases vise.joaat + vise.mm3_64.
        {
            Host host;
            CHECK(host.start());
            CHECK(host.watch(chaos_dir.path) == VISE_OK);
            CHECK(host.core.dispatch(0.0) == VISE_OK);
            CHECK(host.core.dispatch(0.25) == VISE_OK);
            CHECK(host.core.dispatch(0.016) == VISE_OK);
            CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
                  host.logs.timer_failures == 0 && host.logs.event_failures == 0);
            bool saw_offline = false;
            for (const auto& line : host.logs.infos) {
                if (line.find("chaos_sandbox: offline mode") != std::string::npos &&
                    line.find("0xB677829F") != std::string::npos &&
                    line.find("0x4892BE1F9E76DE37") != std::string::npos) {
                    saw_offline = true;
                }
            }
            CHECK(saw_offline);
            host.plugin.stop();
        }

        // E.2: Mock 1.0.2.1 runtime with observer script for events & fast timer interval.
        CHECK(chaos_dir.write("z_chaos_observer.luau", R"(
            local want_fast_interval = false
            vise.events.on("chaos_sandbox:wave", function(p)
                assert(type(p) == "table")
                vise.log(string.format(
                    "chaos_obs_wave:%d:%s:0x%08X:%d:%s:%s:%s",
                    math.floor(p.wave_count),
                    tostring(p.name),
                    math.floor(p.weather_hash),
                    math.floor(p.beaufort),
                    tostring(p.model_name),
                    tostring(p.model_hash64),
                    tostring(p.model_valid)
                ))
            end)
            vise.events.on("chaos_sandbox:cleared", function(p)
                assert(type(p) == "table")
                vise.log(string.format("chaos_obs_clear:%d:%.0f", math.floor(p.clear_count), p.radius))
            end)
            vise.on_tick(function()
                if want_fast_interval then
                    want_fast_interval = false
                    vise.events.emit("chaos_sandbox:set_interval", 50)
                end
            end)
            vise.ui.on_menu(function()
                vise.ui.window("ChaosObserver", function()
                    if vise.ui.button("Set Fast Wave Interval") then
                        want_fast_interval = true
                    end
                end)
            end)
        )"));

        struct MockChaosState {
            float last_veh_cap = -1.0f;
            float last_veh_mult = -1.0f;
            float last_road_mult = -1.0f;
            float last_ped_mult = -1.0f;
            float last_scen_mult = -1.0f;
            float last_wander_mult = -1.0f;
            bool clear_veh_pop_called = false;
            bool clear_ped_pop_called = false;
            bool fill_veh_pop_called = false;
            bool fill_ped_pop_called = false;
            bool clear_area_called = false;
            uint32_t clear_area_args = 0u;
            float clear_area_radius = 0.0f;
            uint64_t clear_area_mask = 999u;
            uint32_t last_weather_hash = 0u;
            int32_t last_beaufort = -99;
            int lightning_count = 0;
            uint64_t last_model_probe = 0u;
        };

        auto mock_veh_cap = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_veh_cap = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_veh_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_veh_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_road_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_road_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_ped_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_ped_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_scen_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_scen_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_wander_mult = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_wander_mult = ctx.arg_f32(0u);
            return VISE_OK;
        };
        auto mock_clear_veh_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->clear_veh_pop_called = true;
            return VISE_OK;
        };
        auto mock_clear_ped_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->clear_ped_pop_called = true;
            return VISE_OK;
        };
        auto mock_fill_veh_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->fill_veh_pop_called = true;
            return VISE_OK;
        };
        auto mock_fill_ped_pop = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->fill_ped_pop_called = true;
            return VISE_OK;
        };
        auto mock_clear_area = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            auto& cs = *static_cast<MockChaosState*>(u);
            cs.clear_area_called = true;
            cs.clear_area_args = ctx.arg_count;
            cs.clear_area_radius = ctx.arg_f32(2u);
            cs.clear_area_mask = ctx.arg_u64(3u);
            return VISE_OK;
        };
        auto mock_weather_type = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_weather_hash = static_cast<uint32_t>(ctx.arg_u64(0u));
            return VISE_OK;
        };
        auto mock_chaos_beaufort = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_beaufort = ctx.arg_i32(0u);
            return VISE_OK;
        };
        auto mock_lightning = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++static_cast<MockChaosState*>(u)->lightning_count;
            return VISE_OK;
        };
        auto mock_is_model_valid = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            static_cast<MockChaosState*>(u)->last_model_probe = ctx.arg_u64(0u);
            ctx.set_return_u64(1u, 0u);
            return VISE_OK;
        };

        MockChaosState cs{};
        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x6471F11FF69D8A77ULL, mock_ped_id, &cs, "PLAYER::PLAYER_PED_ID") == VISE_OK);
        CHECK(reg.register_native(0x6C660BB25792A0F9ULL, mock_coords, &cs, "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(reg.register_native(0x5500241FDEFFE663ULL, mock_veh_cap, &cs, "VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP") == VISE_OK);
        CHECK(reg.register_native(0x03D84ECC9F9C8B14ULL, mock_veh_mult, &cs, "VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x48E24B3273B0167DULL, mock_road_mult, &cs, "VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0xDDC1721536129101ULL, mock_clear_veh_pop, &cs, "VEHICLE::_CLEAR_AMBIENT_VEHICLE_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0xCFD94ED0E00FF24BULL, mock_fill_veh_pop, &cs, "VEHICLE::INSTANTLY_FILL_VEHICLE_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0x20E10293D13ADD21ULL, mock_ped_mult, &cs, "PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x5E3FC76785AA9EBCULL, mock_scen_mult, &cs, "PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x1DF591DA54F2AAC0ULL, mock_wander_mult, &cs, "PED::_SET_WANDERING_PED_DENSITY_MULTIPLIER_THIS_FRAME") == VISE_OK);
        CHECK(reg.register_native(0x61911F28A157AEF7ULL, mock_clear_ped_pop, &cs, "PED::_CLEAR_ALL_PED_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0xF06B837EB8A6338CULL, mock_fill_ped_pop, &cs, "PED::INSTANTLY_FILL_PED_POPULATION") == VISE_OK);
        CHECK(reg.register_native(0x15882A4EC477D569ULL, mock_clear_area, &cs, "MISC::CLEAR_AREA") == VISE_OK);
        CHECK(reg.register_native(0x01F6A4A5A6E8B0E5ULL, mock_weather_type, &cs, "MISC::SET_WEATHER_TYPE") == VISE_OK);
        CHECK(reg.register_native(0x9001C33C7F5C670EULL, mock_noop, &cs, "MISC::CLEAR_OVERRIDE_WEATHER") == VISE_OK);
        CHECK(reg.register_native(0xECE1B51627A201A3ULL, mock_noop, &cs, "MISC::CLEAR_WEATHER_TYPE_PERSIST") == VISE_OK);
        CHECK(reg.register_native(0x247EEB5028B53208ULL, mock_noop, &cs, "MISC::_SET_WEATHER_TYPE_FROZEN") == VISE_OK);
        CHECK(reg.register_native(0x23FB56602FF3D27DULL, mock_noop, &cs, "MISC::SET_WIND_SPEED") == VISE_OK);
        CHECK(reg.register_native(0xAEF05F7FC9624A4DULL, mock_lightning, &cs, "MISC::FORCE_LIGHTNING_FLASH") == VISE_OK);
        CHECK(reg.register_native(0x077EC09603F21411ULL, mock_chaos_beaufort, &cs, "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE") == VISE_OK);
        CHECK(reg.register_native(0xF848F103C6D37271ULL, mock_is_model_valid, &cs, "STREAMING::IS_MODEL_VALID") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(chaos_dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

        auto has_chaos_log = [&](std::string_view needle) {
            for (const auto& line : host.logs.infos) {
                if (line.find(needle) != std::string::npos)
                    return true;
            }
            return false;
        };

        // 1. Toggle Ghost Town Mode (0x) -> zeroes cap & all 5 per-frame density setters!
        ui.click_label = "Ghost Town Mode (0x) [NUM4]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(cs.clear_veh_pop_called && cs.clear_ped_pop_called);
        CHECK(std::fabs(cs.last_veh_cap - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_veh_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_road_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_ped_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_scen_mult - 0.0f) < 0.001f);
        CHECK(std::fabs(cs.last_wander_mult - 0.0f) < 0.001f);

        // 2. Toggle Leonida Rush Hour (3x Chaos) -> raises persistent cap to 3.0f & sets 3.0f!
        ui.click_label = "Leonida Rush Hour (3x Chaos) [NUM7]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(cs.fill_veh_pop_called && cs.fill_ped_pop_called);
        CHECK(std::fabs(cs.last_veh_cap - 3.0f) < 0.001f);
        CHECK(std::fabs(cs.last_veh_mult - 3.0f) < 0.001f);
        CHECK(std::fabs(cs.last_road_mult - 3.0f) < 0.001f);
        CHECK(std::fabs(cs.last_ped_mult - 3.0f) < 0.001f);

        // 3. Clear Area (100m) -> exact 4-cell MISC::CLEAR_AREA!
        ui.click_label = "Clear Area (100m) [DEL]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(cs.clear_area_called);
        CHECK(cs.clear_area_args == 4u);
        CHECK(std::fabs(cs.clear_area_radius - 100.0f) < 0.01f);
        CHECK(cs.clear_area_mask == 0u);
        CHECK(has_chaos_log("chaos_obs_clear:1:100"));

        // 4. Timed Chaos Events via vise.timer.every -> fires hurricane & rain waves with joaat + mm3_64!
        ui.click_label = "Set Fast Wave Interval";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);

        ui.click_label = "Start Timed Chaos Events [*]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK); // Starts 50ms vise.timer.every
        CHECK(host.core.dispatch(0.060) == VISE_OK); // Wave #1: Hurricane Surge (THUNDER, B12, rhino)
        CHECK(cs.last_weather_hash == 0xB677829Fu);
        CHECK(cs.last_beaufort == 12);
        CHECK(cs.lightning_count == 1);
        CHECK(cs.last_model_probe == 0x833F7939ECB6A4E3ULL);
        CHECK(has_chaos_log("chaos_obs_wave:1:Hurricane Surge:0xB677829F:12:rhino:0x833F7939ECB6A4E3:true"));

        CHECK(host.core.dispatch(0.060) == VISE_OK); // Wave #2: Tropical Downpour (RAIN, B8, alligator)
        CHECK(cs.last_weather_hash == 0x54A69840u);
        CHECK(cs.last_beaufort == 8);
        CHECK(cs.last_model_probe == 0xE16499EB1B7A6734ULL);
        CHECK(has_chaos_log("chaos_obs_wave:2:Tropical Downpour:0x54A69840:8:a_c_alligator_01:0xE16499EB1B7A6734:true"));

        // 5. Restore Normal -> resets cap to 1.0f, Beaufort to -1, cancels timer, persists JSON!
        ui.click_label = "Restore Normal [/]";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(std::fabs(cs.last_veh_cap - 1.0f) < 0.001f);
        CHECK(cs.last_beaufort == -1);

        // Verify cancelled timer never fires a 3rd wave.
        CHECK(host.core.dispatch(0.200) == VISE_OK);
        CHECK(!has_chaos_log("chaos_obs_wave:3:"));
        CHECK(std::filesystem::is_regular_file(chaos_dir.path / ".data" / "chaos_sandbox.json"));

        ui.click_label.clear();
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.ui_failures == 0 && host.logs.event_failures == 0 &&
              host.logs.timer_failures == 0);

        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    return true;
}

bool runtime_diagnostics_and_telemetry()
{
#if defined(_WIN32)
    constexpr std::string_view expected_platform = "windows";
#elif defined(__linux__)
    constexpr std::string_view expected_platform = "linux";
#else
    constexpr std::string_view expected_platform = "unknown";
#endif

    // Part 1: Queue-source mode verifying version(), platform(), stats() tick progression,
    // active_listeners matching events.on/off, storage_keys matching storage.set/remove/clear,
    // and finite non-negative uptime_ms / last_tick_us / max_tick_us.
    {
        Host host;
        CHECK(host.start());

        std::string script = R"(
            local function is_finite_nonneg(v)
                return type(v) == "number" and v == v and v >= 0 and v < math.huge
            end

            -- Read-only protection on global vise table fields.
            local ok_v = pcall(function() vise.version = nil end)
            local ok_p = pcall(function() vise.platform = nil end)
            local ok_s = pcall(function() vise.stats = nil end)
            assert(not ok_v and not ok_p and not ok_s)

            -- vise.version()
            local ver = vise.version()
            assert(type(ver) == "table")
            assert(ver.version == "0.2.0")
            assert(ver.abi_major == 1)
            assert(ver.abi_minor == 1)
            assert(ver.engine == "luau")

            -- vise.platform()
            local plat = vise.platform()
            assert(plat == ")";
        script += expected_platform;
        script += R"(")

            local init_tok = vise.events.on("diag:init", function() end)
            assert(type(init_tok) == "number" and init_tok >= 1)

            local step = 0
            local prev_ticks = 0
            local prev_uptime = -1
            local prev_max_us = -1
            local tok_b = 0

            vise.on_tick(function()
                step += 1
                local s = vise.stats()
                assert(type(s) == "table")
                assert(is_finite_nonneg(s.uptime_ms))
                assert(is_finite_nonneg(s.last_tick_us))
                assert(is_finite_nonneg(s.max_tick_us))
                assert(s.max_tick_us >= s.last_tick_us)
                assert(s.uptime_ms >= prev_uptime)
                assert(s.max_tick_us >= prev_max_us)
                assert(s.ticks > prev_ticks)
                assert(s.scripts_loaded == 1)

                prev_ticks = s.ticks
                prev_uptime = s.uptime_ms
                prev_max_us = s.max_tick_us

                if step == 1 then
                    assert(s.ticks == 1)
                    assert(s.active_listeners == 1)
                    assert(s.storage_keys == 0)

                    -- Verify active_listeners tracks events.on / events.off live.
                    local tok_a = vise.events.on("diag:a", function() end)
                    tok_b = vise.events.on("diag:b", function() end)
                    assert(vise.stats().active_listeners == 3)
                    assert(vise.events.off(tok_a) == true)
                    assert(vise.stats().active_listeners == 2)
                    assert(vise.events.off(tok_a) == false)
                    assert(vise.stats().active_listeners == 2)

                    -- Verify storage_keys tracks set / overwrite / remove / nil-delete.
                    assert(vise.storage.set("alpha", 42) == true)
                    assert(vise.stats().storage_keys == 1)
                    assert(vise.storage.set("beta", "hello") == true)
                    assert(vise.stats().storage_keys == 2)
                    assert(vise.storage.set("alpha", 99) == true)
                    assert(vise.stats().storage_keys == 2)
                    assert(vise.storage.remove("alpha") == true)
                    assert(vise.stats().storage_keys == 1)
                    assert(vise.storage.set("beta", nil) == true)
                    assert(vise.stats().storage_keys == 0)

                    assert(vise.storage.set("gamma", true) == true)
                    assert(vise.storage.set("delta", { 1, 2, 3 }) == true)
                    assert(vise.stats().storage_keys == 2)
                    vise.log("diag_step_1_ok")
                elseif step == 2 then
                    assert(s.ticks == 2)
                    assert(s.active_listeners == 2)
                    assert(s.storage_keys == 2)
                    assert(vise.events.off(tok_b) == true)
                    assert(vise.events.off(init_tok) == true)
                    assert(vise.stats().active_listeners == 0)
                    assert(vise.storage.clear() == true)
                    assert(vise.stats().storage_keys == 0)
                    vise.log("diag_step_2_ok")
                elseif step == 3 then
                    assert(s.ticks == 3)
                    assert(s.active_listeners == 0)
                    assert(s.storage_keys == 0)
                    vise.log("diag_step_3_ok")
                end
            end)
        )";

        CHECK(host.queue(script) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.event_failures == 0);
        CHECK(host.logs.infos.size() == 3u);
        CHECK(host.logs.infos[0] == "diag_step_1_ok");
        CHECK(host.logs.infos[1] == "diag_step_2_ok");
        CHECK(host.logs.infos[2] == "diag_step_3_ok");
        host.plugin.stop();
    }

    // Part 2: Watch-directory multi-script + HUD callback + script unload tracking.
    {
        TempDir dir("diag-watch");
        CHECK(!dir.path.empty());

        CHECK(dir.write("a.luau", R"(
            assert(vise.storage.set("a1", 1) == true)
            assert(vise.storage.set("a2", 2) == true)
            vise.events.on("diag:multi", function() end)

            vise.on_tick(function()
                local s = vise.stats()
                assert(s.uptime_ms >= 0 and s.uptime_ms == s.uptime_ms and s.uptime_ms < math.huge)
                assert(s.last_tick_us >= 0 and s.last_tick_us == s.last_tick_us and s.last_tick_us < math.huge)
                assert(s.max_tick_us >= s.last_tick_us and s.max_tick_us < math.huge)
                vise.log(string.format(
                    "multi:%d:%d:%d:%d",
                    math.floor(s.ticks),
                    math.floor(s.scripts_loaded),
                    math.floor(s.active_listeners),
                    math.floor(s.storage_keys)
                ))
            end)

            vise.ui.on_hud(function()
                local s = vise.stats()
                vise.ui.draw_text(
                    0, 0,
                    string.format("hud:%d:%d:%d",
                        math.floor(s.scripts_loaded),
                        math.floor(s.active_listeners),
                        math.floor(s.storage_keys)),
                    1, 1, 1, 1
                )
            end)
        )"));

        CHECK(dir.write("b.luau", R"(
            assert(vise.storage.set("b1", "only") == true)
            vise.events.on("diag:multi", function() end)
            vise.events.on("diag:other", function() end)
        )"));

        Host host;
        CHECK(host.start());
        SimpleUiBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.watch(dir.path) == VISE_OK);

        // Two polls at 0.25s load both scripts (ticks 1 and 2).
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "multi:2:2:3:3");

        // HUD callback also observes accurate stats without errors.
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.ui_failures == 0);
        CHECK(ui.hud_texts.size() == 1u && ui.hud_texts[0] == "hud:2:3:3");

        // Remove b.luau and poll twice -> scripts_loaded=1, active_listeners=1, storage_keys=2.
        CHECK(std::filesystem::remove(dir.path / "b.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "multi:4:1:1:2");

        host.plugin.stop();
    }

    // Part 3: Native pack_native_args() rejects NaN/Inf on f32 and all 3 vec3 components.
    {
        unsigned f32_calls = 0;
        unsigned vec3_calls = 0;
        auto mock_f32 = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++(*static_cast<unsigned*>(u));
            return VISE_OK;
        };
        auto mock_vec3 = [](void* u, vise::core::NativeCallContext&) noexcept -> vise_status_t {
            ++(*static_cast<unsigned*>(u));
            return VISE_OK;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x1111111111111111ULL, mock_f32, &f32_calls, "TEST::SET_F32") ==
              VISE_OK);
        CHECK(reg.register_native(0x2222222222222222ULL, mock_vec3, &vec3_calls,
                                  "TEST::SET_VEC3") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            vise.on_tick(function()
                local nan = 0 / 0
                local inf = math.huge
                local ninf = -math.huge
                local ovf = 1e300

                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", nan))
                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", inf))
                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", ninf))
                assert(not pcall(vise.native.call, "TEST::SET_F32", "f32->", ovf))
                vise.native.call("TEST::SET_F32", "f32->", 1.5)

                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", nan, 0, 0))
                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", 0, inf, 0))
                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", 0, 0, ninf))
                assert(not pcall(vise.native.call, "TEST::SET_VEC3", "vec3->", 0, 0, ovf))
                vise.native.call("TEST::SET_VEC3", "vec3->", 1.0, -2.5, 3.25)

                vise.log("native_finite_ok")
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "native_finite_ok");
        CHECK(f32_calls == 1u && vec3_calls == 1u);
        host.plugin.stop();
    }

    // Part 4: UI window color-stack floor isolates window bg and outer style pushes from pop_color.
    {
        struct ColorTraceBridge {
            std::vector<std::string> events;
            int depth = 0;
            int min_depth_seen = 0;

            vise_luau_ui_bridge_v1 table() noexcept
            {
                vise_luau_ui_bridge_v1 b{};
                b.size = sizeof(b);
                b.ctx = this;
                b.begin_window = [](void* ctx, const char* title, float, float, float, float,
                                    uint32_t) -> int {
                    static_cast<ColorTraceBridge*>(ctx)->events.emplace_back(
                        std::string("begin:") + (title ? title : ""));
                    return 1;
                };
                b.end_window = [](void* ctx) {
                    static_cast<ColorTraceBridge*>(ctx)->events.emplace_back("end");
                };
                b.push_color = [](void* ctx, uint32_t target, float, float, float, float) {
                    auto& self = *static_cast<ColorTraceBridge*>(ctx);
                    ++self.depth;
                    self.events.emplace_back("push:" + std::to_string(target));
                };
                b.pop_color = [](void* ctx, int count) {
                    auto& self = *static_cast<ColorTraceBridge*>(ctx);
                    self.depth -= count;
                    self.min_depth_seen = std::min(self.min_depth_seen, self.depth);
                    self.events.emplace_back("pop:" + std::to_string(count));
                };
                return b;
            }
        };

        Host host;
        CHECK(host.start());
        ColorTraceBridge ui;
        const auto bridge = ui.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);
        CHECK(host.queue(R"(
            vise.ui.on_menu(function()
                vise.ui.push_color("text", 1, 0, 0, 1)
                vise.ui.window("Outer", function()
                    vise.ui.push_color("button", 0, 1, 0, 1)
                    vise.ui.window("Inner", function()
                        vise.ui.pop_color(10)
                    end, { bg = { 0.1, 0.1, 0.1, 0.9 } })
                    vise.ui.pop_color(10)
                end, { bg = { 0.2, 0.2, 0.2, 0.9 } })
                vise.ui.pop_color(1)
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.ui_failures == 0);
        CHECK(ui.depth == 0 && ui.min_depth_seen == 0);
        const std::vector<std::string> expected{
            "push:1",      // outer text
            "push:0",      // Outer bg
            "begin:Outer",
            "push:2",      // Outer button
            "push:0",      // Inner bg
            "begin:Inner",
            "end",         // Inner pop_color(10) clamped to 0
            "pop:1",       // Inner bg popped after end_window
            "pop:1",       // Outer pop_color(10) clamped to 1 (button only)
            "end",
            "pop:1",       // Outer bg popped after end_window
            "pop:1",       // outer text
        };
        CHECK(ui.events == expected);
        host.plugin.stop();
    }

    // Part 5: DirectoryWatch isolates oversized .luau files without halting valid sibling scripts.
    {
        TempDir dir("watch-fault-isolation");
        CHECK(!dir.path.empty());
        CHECK(dir.write("good.luau", R"(
            vise.on_tick(function()
                vise.log("good_v1")
            end)
        )"));
        CHECK(dir.write("huge.luau", std::string(VISE_LUAU_MAX_SOURCE_BYTES + 1, 'x')));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);

        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "good_v1");

        // Hot-reloading good.luau still works while huge.luau remains oversized.
        CHECK(dir.write("good.luau", R"(
            vise.on_tick(function()
                vise.log("good_v2")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "good_v2");

        // Fixing huge.luau to a valid size loads it alongside good.luau.
        CHECK(dir.write("huge.luau", R"(
            vise.on_tick(function()
                vise.log("huge_fixed")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last_info() == "huge_fixed");
        host.plugin.stop();
    }

    return true;
}

bool timers_and_hashes()
{
    // Part 1: Built-in GTA VI 1.0.2.1 hashers (joaat, joaat_lit, mm3_64) + lossless u64 native pass-through.
    {
        uint64_t received_model_hash = 0;
        auto mock_request_model = [](void* u, vise::core::NativeCallContext& ctx) noexcept -> vise_status_t {
            *static_cast<uint64_t*>(u) = ctx.arg_u64(0u);
            return VISE_OK;
        };

        vise::core::NativeRegistry reg;
        CHECK(reg.register_native(0x963D27A58DF860ACULL, mock_request_model,
                                  &received_model_hash, "STREAMING::REQUEST_MODEL") == VISE_OK);

        Host host;
        host.core.set_native_registry(&reg);
        CHECK(host.start());
        CHECK(host.queue(R"(
            -- Read-only protection on hashers and timer table.
            assert(not pcall(function() vise.joaat = nil end))
            assert(not pcall(function() vise.joaat_lit = nil end))
            assert(not pcall(function() vise.mm3_64 = nil end))
            assert(not pcall(function() vise.timer = nil end))
            assert(not pcall(function() vise.timer.after = nil end))
            assert(not pcall(function() vise.timer.every = nil end))
            assert(not pcall(function() vise.timer.cancel = nil end))
            assert(not pcall(function() vise.timer.clear = nil end))

            -- Exact GTA VI 1.0.2.1 JOAAT32 vectors (case-insensitive).
            assert(vise.joaat("player_jason") == 0x072B3FF4)
            assert(vise.joaat("PLAYER_JASON") == 0x072B3FF4)
            assert(vise.joaat("player_lucia") == 0xD058819F)
            assert(vise.joaat("OFF") == 0x077E9145)
            assert(vise.joaat("off") == 0x077E9145)
            assert(vise.joaat("Prop_Am_CS_Construction_Lift_01a_Anim") == 0x72976AD4)

            -- Case-sensitive literal JOAAT32 vectors (parEnumData keys).
            assert(vise.joaat_lit("OFF") == 0x7578647F)
            assert(vise.joaat_lit("off") == 0x077E9145)
            assert(vise.joaat_lit("OFF") ~= vise.joaat("OFF"))
            assert(vise.joaat_lit("Prop_Am_CS_Construction_Lift_01a_Anim") == 0x2DBB7F79)

            -- Exact GTA VI 1.0.2.1 MurmurHash3-x64-128 low 64-bit vectors (seed = 0).
            assert(vise.mm3_64("adder") == "0xB2106F480E0DA5D6")
            assert(vise.mm3_64("ADDER") == "0xB2106F480E0DA5D6")
            assert(vise.mm3_64("bati") == "0x8508310C28DED61C")
            assert(vise.mm3_64("Prop_Am_CS_Construction_Lift_01a_Anim") == "0x2C99CD370F6D3C78")
            assert(vise.mm3_64("prop_am_cs_construction_lift_01a_anim") == "0x2C99CD370F6D3C78")
            assert(vise.mm3_64("a\\b") == vise.mm3_64("a/b"))
            assert(vise.mm3_64("") == "0x0000000000000000")

            -- Argument type validation.
            assert(not pcall(vise.joaat, nil))
            assert(not pcall(vise.joaat_lit, {}))
            assert(not pcall(vise.mm3_64, true))

            -- Verify timer callbacks can invoke natives with exact 64-bit mm3_64 hex string!
            vise.timer.after(10, function()
                local h = vise.mm3_64("Prop_Am_CS_Construction_Lift_01a_Anim")
                vise.native.call("STREAMING::REQUEST_MODEL", "u64->", h)
                vise.log("hash_native_ok:" .. h)
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.015) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.timer_failures == 0);
        CHECK(received_model_hash == 0x2C99CD370F6D3C78ULL);
        CHECK(host.logs.last_info() == "hash_native_ok:0x2C99CD370F6D3C78");
        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    // Part 2: Timer semantics: after (one-shot), every (recurring + min 1ms clamp), cancel, clear,
    //         invalid args, and error containment without breaking sibling timers.
    {
        Host host;
        CHECK(host.start());
        CHECK(host.queue(R"(
            -- Argument validation.
            assert(not pcall(vise.timer.after, -1, function() end))
            assert(not pcall(vise.timer.after, 0 / 0, function() end))
            assert(not pcall(vise.timer.after, 10, "not_fn"))
            assert(not pcall(vise.timer.every, -5, function() end))
            assert(not pcall(vise.timer.every, math.huge, function() end))
            assert(not pcall(vise.timer.every, 10, nil))
            assert(vise.timer.cancel(0) == false)
            assert(vise.timer.cancel(-1) == false)
            assert(vise.timer.cancel(99999) == false)
            assert(vise.timer.cancel(1.5) == false)

            local once_hits = 0
            local once_id = vise.timer.after(50, function()
                once_hits += 1
                vise.log("once:" .. tostring(once_hits))
            end)
            assert(type(once_id) == "number" and once_id >= 1 and math.floor(once_id) == once_id)

            local every_hits = 0
            local every_id = 0
            every_id = vise.timer.every(30, function()
                every_hits += 1
                vise.log("every:" .. tostring(every_hits))
                if every_hits == 3 then
                    assert(vise.timer.cancel(every_id) == true)
                    assert(vise.timer.cancel(every_id) == false)
                end
            end)
            assert(every_id > once_id)

            -- Min 1ms clamp check: every(0, ...) must clamp to 1ms.
            local clamped_hits = 0
            local clamped_id = 0
            clamped_id = vise.timer.every(0, function()
                clamped_hits += 1
                if clamped_hits == 2 then
                    assert(vise.timer.cancel(clamped_id) == true)
                end
            end)

            -- Faulting timer callback must NOT break sibling timers!
            local sibling_ran = false
            vise.timer.after(20, function()
                error("intentional timer boom")
            end)
            vise.timer.after(20, function()
                sibling_ran = true
                vise.log("sibling_survived")
            end)

            -- Faulting recurring timer is auto-cleaned after faulting once.
            vise.timer.every(20, function()
                error("recurring boom")
            end)

            local tick_n = 0
            vise.on_tick(function()
                tick_n += 1
                if tick_n == 1 then
                    -- dt=0.0005s (0.5ms): clamped 1ms timer must NOT have fired yet!
                    assert(clamped_hits == 0)
                    assert(once_hits == 0)
                    assert(every_hits == 0)
                    assert(vise.stats().active_timers == 6)
                elseif tick_n == 2 then
                    -- total 1.0ms: clamped 1ms timer fired once!
                    assert(clamped_hits == 1)
                elseif tick_n == 3 then
                    -- total 21ms: faulting timers ran & errored, sibling survived, clamped hit 2 & cancelled.
                    assert(sibling_ran == true)
                    assert(clamped_hits == 2)
                    assert(once_hits == 0)
                    assert(every_hits == 0)
                    assert(vise.stats().active_timers == 2) -- only once_id & every_id remain
                elseif tick_n == 7 then
                    -- After total >= 120ms: once fired once, every fired 3 times and self-cancelled.
                    assert(once_hits == 1)
                    assert(every_hits == 3)
                    assert(vise.stats().active_timers == 0)

                    -- Verify clear() cancels all remaining script-owned timers and returns exact count.
                    local c1 = vise.timer.after(1000, function() vise.log("NEVER_C1") end)
                    local c2 = vise.timer.every(500, function() vise.log("NEVER_C2") end)
                    assert(c1 > 0 and c2 > c1)
                    assert(vise.stats().active_timers == 2)
                    assert(vise.timer.clear() == 2)
                    assert(vise.timer.clear() == 0)
                    assert(vise.stats().active_timers == 0)
                    vise.log("timers_core_ok")
                end
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.0005) == VISE_OK); // tick 1: 0.5ms
        CHECK(host.core.dispatch(0.0005) == VISE_OK); // tick 2: 1.0ms
        CHECK(host.core.dispatch(0.020) == VISE_OK);  // tick 3: 21ms (20ms timers fire)
        CHECK(host.core.dispatch(0.030) == VISE_OK);  // tick 4: 51ms (once@50 + every#1@30)
        CHECK(host.core.dispatch(0.030) == VISE_OK);  // tick 5: 81ms (every#2@60)
        CHECK(host.core.dispatch(0.030) == VISE_OK);  // tick 6: 111ms (every#3@90 -> self-cancel)
        CHECK(host.core.dispatch(0.050) == VISE_OK);  // tick 7: verify counts & clear()
        CHECK(host.core.dispatch(1.500) == VISE_OK);  // tick 8: cleared timers never fire

        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.timer_failures == 2u); // one-shot boom + recurring boom (auto-cleaned!)
        CHECK(host.logs.last_info() == "timers_core_ok");
        for (const auto& line : host.logs.infos) {
            CHECK(line != "NEVER_C1" && line != "NEVER_C2");
        }
        host.plugin.stop();
    }

    // Part 3: Multi-script isolation + reload / rejected-reload / unload auto-cleanup (`active_timers == 0`).
    {
        TempDir dir("timers-watch");
        CHECK(!dir.path.empty());

        CHECK(dir.write("worker.luau", R"(
            vise.timer.every(100, function()
                vise.log("worker_v1")
            end)
            vise.timer.after(5000, function()
                vise.log("worker_v1_late")
            end)
        )"));

        CHECK(dir.write("peer.luau", R"(
            vise.timer.every(100, function()
                vise.log("peer_alive")
            end)
        )"));

        CHECK(dir.write("z_observer.luau", R"(
            vise.on_tick(function()
                vise.log("active_timers:" .. tostring(math.floor(vise.stats().active_timers)))
            end)
        )"));

        Host host;
        CHECK(host.start());
        CHECK(host.watch(dir.path) == VISE_OK);

        // Two polls at 0.25s load all 3 scripts (worker has 2 timers, peer has 1 => 3 total).
        CHECK(host.core.dispatch(0.0) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0 &&
              host.logs.timer_failures == 0);
        CHECK(host.logs.last_info() == "active_timers:3");

        // Hot-reload worker.luau with only 1 timer -> old 2 timers MUST be cleaned up, total = 2!
        CHECK(dir.write("worker.luau", R"(
            -- Clear inside worker must only clear worker's own timers, never peer's!
            local tmp = vise.timer.after(1000, function() end)
            assert(tmp >= 1)
            assert(vise.timer.clear() == 1)

            vise.timer.every(100, function()
                vise.log("worker_v2")
            end)
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.timer_failures == 0);
        CHECK(host.logs.last_info() == "active_timers:2");

        // Next tick: worker_v2 and peer_alive fire; worker_v1 MUST NOT fire again!
        const std::size_t before_v2_tick = host.logs.infos.size();
        CHECK(host.core.dispatch(0.15) == VISE_OK);
        bool saw_v2 = false;
        bool saw_peer = false;
        for (std::size_t i = before_v2_tick; i < host.logs.infos.size(); ++i) {
            CHECK(host.logs.infos[i] != "worker_v1");
            if (host.logs.infos[i] == "worker_v2")
                saw_v2 = true;
            if (host.logs.infos[i] == "peer_alive")
                saw_peer = true;
        }
        CHECK(saw_v2 && saw_peer);

        // Rejected reload of worker.luau: schedules a timer then faults -> MUST NOT leak timer!
        CHECK(dir.write("worker.luau", R"(
            vise.timer.every(10, function()
                vise.log("LEAKED_TIMER")
            end)
            error("broken candidate reload")
        )"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.reload_failures == 1u);
        CHECK(host.logs.last_info() == "active_timers:2");
        for (const auto& line : host.logs.infos) {
            CHECK(line != "LEAKED_TIMER");
        }

        // Delete both worker.luau and peer.luau -> all timers auto-cleaned (`active_timers == 0`)!
        CHECK(std::filesystem::remove(dir.path / "worker.luau"));
        CHECK(std::filesystem::remove(dir.path / "peer.luau"));
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.core.dispatch(0.25) == VISE_OK);
        CHECK(host.logs.last_info() == "active_timers:0");

        const std::size_t after_unload = host.logs.infos.size();
        CHECK(host.core.dispatch(0.50) == VISE_OK);
        CHECK(host.logs.infos.size() == after_unload + 1u);
        CHECK(host.logs.last_info() == "active_timers:0");
        host.plugin.stop();
    }

    return true;
}

} // namespace

int main(int argc, char** argv)
{
    const std::string_view scenario = argc == 2 ? argv[1] : "";
    if (scenario == "unit")
        return unit_storage_and_input() ? 0 : 1;
    if (scenario == "events")
        return events_pubsub_and_hot_reload() ? 0 : 1;
    if (scenario == "storage")
        return storage_persistence_and_isolation() ? 0 : 1;
    if (scenario == "input")
        return input_offline_and_invalid_keys() ? 0 : 1;
    if (scenario == "diagnostics")
        return runtime_diagnostics_and_telemetry() ? 0 : 1;
    if (scenario == "showcases")
        return showcases_smoke() ? 0 : 1;
    if (scenario == "timers_hashes")
        return timers_and_hashes() ? 0 : 1;
    std::fputs("Expected unit, events, storage, input, diagnostics, showcases, or timers_hashes\n",
               stderr);
    return 2;
}
