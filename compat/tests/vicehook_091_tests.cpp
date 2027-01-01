#include <vicehook/main.h>
#include <vise/compat/vicehook_v038.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/object_spawn.hpp>
#include <vise/ped_spawn.hpp>
#include <vise/story_save_hold.hpp>
#include <vise/vehicle_create.hpp>
#include <vise_natives.hpp>
#include <vise_game.hpp>
#include "../vicehook/src/vh_vehicle_parts.hpp"
#include <vise_story.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "../vicehook/src/gravity_signatures.hpp"
#include <sstream>

namespace {

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (false)

// Sparse PE with real rel32 links. Keep the pool unready so no fixture bytes can execute.
struct GravityFixture {
    static constexpr DWORD size = 0xB06D000;
    unsigned char* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_READWRITE));
    ~GravityFixture() { if (image) VirtualFree(image, 0, MEM_RELEASE); }

    bool install()
    {
        if (!image || !VirtualAlloc(image, 4096, MEM_COMMIT, PAGE_READWRITE)) return false;
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 128;
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(image + 128);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
        nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
        nt->FileHeader.TimeDateStamp = 1794606036;
        nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt->OptionalHeader.SizeOfImage = size;
        auto* sections = IMAGE_FIRST_SECTION(nt);
        auto write = [&](DWORD offset, const char* pattern) {
            const DWORD page = offset & ~4095u;
            if (!VirtualAlloc(image + page, 4096, MEM_COMMIT, PAGE_READWRITE)) return false;
            auto& section = sections[nt->FileHeader.NumberOfSections++];
            section.VirtualAddress = page;
            section.Misc.VirtualSize = 4096;
            section.Characteristics = IMAGE_SCN_CNT_CODE;
            std::istringstream tokens(pattern);
            for (std::string token; tokens >> token;)
                image[offset++] = token == "?" ? 0 : static_cast<unsigned char>(std::stoul(token, nullptr, 16));
            return true;
        };
        using namespace vh_gravity_signatures;
        // Reset and set share a page, so list it once.
        if (!write(0x59B2620, reset) || !write(0x59B2640, set)) return false;
        --nt->FileHeader.NumberOfSections;
        if (!write(0x1CA5040, cars) || !write(0x11D9480, car)) return false;
        auto link = [&](int offset, int target) {
            int delta = target - offset - 4;
            std::memcpy(image + offset, &delta, 4);
        };
        link(0x59B2640 + 0xC1, 0x1CA5040);
        link(0x1CA5040 + 0x74, 0x11D9480);
        link(0x59B2640 + 0x5F, 0x800);
        link(0x1CA5040 + 0xF, 0x808);
        *reinterpret_cast<float*>(image + 0x800) = 9.8f;
        return gameImageSet(image, size) != FALSE;
    }
};

using vise::core::NativeCallContext;
using vise::core::StorySaveHold;
namespace script = vise::natives::SCRIPT;
namespace vehicle = vise::natives::VEHICLE;

struct Native {
    uint64_t value = 0;
    uint64_t second_value = 0;
    uint32_t return_count = 1;
    unsigned calls = 0;
    bool fault = false;
    NativeCallContext last{};

    static vise_status_t invoke(void* user, NativeCallContext& call) noexcept
    {
        auto& self = *static_cast<Native*>(user);
        ++self.calls;
        self.last = call;
        if (self.fault)
            RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        call.return_count = self.return_count;
        call.returns[0] = self.value;
        call.returns[1] = self.second_value;
        return VISE_OK;
    }
};

struct State {
    vise::core::NativeRegistry natives;
    std::atomic_uint wake_calls{0};
    StorySaveHold saves;
    int mission_flag = 0;
    uint32_t argc = 1;
    int autosave = 0;
    Native start{77};
    Native loaded{};
    Native exists{1};
    Native request{};
    Native release{};
    Native guid{};
    Native unpause{};
    Native terminate{};
    Native iterator{};
    Native next{};
    Native yes{1};
    Native model{vise::game::model_hash64("emerus")};
    Native slot{0xcafe};
    Native add{};
    Native remove{};
    Native graph_jump{1};
    Native graph_status{0x33EE17F7u, static_cast<uint64_t>(vise::story::FlowStatus::queued), 2};
    int phase = 0;
    const char* failure = nullptr;

    bool register_natives()
    {
        const std::pair<uint64_t, Native*> table[] = {
            {vise::natives::BUILTIN::START_NEW_SCRIPT_WITH_NAME_HASH, &start},
            {script::HAS_SCRIPT_WITH_NAME_HASH_LOADED, &loaded},
            {script::DOES_SCRIPT_WITH_NAME_HASH_EXIST, &exists},
            {script::_REQUEST_SCRIPT_WITH_NAME_HASH_ASYNC, &request},
            {script::SET_SCRIPT_WITH_NAME_HASH_AS_NO_LONGER_NEEDED, &release},
            {script::_SET_PROGRAM_GUID_FOR_THREAD, &guid},
            {script::_SETUP_SCRIPT_THREAD_GUID_ACTIVE, &unpause},
            {script::TERMINATE_THREAD, &terminate},
            {script::SCRIPT_THREAD_ITERATOR_RESET, &iterator},
            {script::SCRIPT_THREAD_ITERATOR_GET_NEXT_THREAD_ID, &next},
            {vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, &yes},
            {vise::natives::ENTITY::GET_ENTITY_MODEL, &model},
            {vehicle::_GET_VEHICLE_MOD_ITEM_SLOT, &slot},
            {vehicle::_ADD_MOD_ITEM_TO_VEHICLE, &add},
            {vehicle::_REMOVE_MOD_ITEM_FROM_VEHICLE, &remove},
            {vise::story::flow_run_hash, &graph_jump},
            {vise::story::flow_status_hash, &graph_status},
        };
        for (auto [hash, handler] : table) {
            if (natives.register_native(hash, &Native::invoke, handler) != VISE_OK)
                return false;
        }
        return true;
    }
};

State* active = nullptr;

int exercise_flow_and_vehicle(State& state)
{
    char text[256]{};
    CHECK(flowRun("", text, sizeof(text)) == 1 &&
          std::string_view(text).find("free roam") != std::string_view::npos);
    CHECK(flowRun("active 1", nullptr, 0) == 1);
    CHECK(flowRun("active -1", text, 6) == 0 && text[5] == '\0');
    CHECK(flowRun("jump 33EE17F7", text, sizeof(text)) == 1 && state.graph_jump.calls == 1 &&
          state.graph_jump.last.args[0] == 0x33EE17F7u);
    CHECK(flowRun("ctl", text, sizeof(text)) == 1 &&
          std::string_view(text).find("queued 0x33EE17F7") != std::string_view::npos);
    CHECK(flowRun("jump 33EE17F7 timeout=20", text, sizeof(text)) == 0);
    CHECK(flowRun("pass 33EE17F7", text, sizeof(text)) == 0);
    CHECK(std::string_view(text).find("story graph runner unavailable") != std::string_view::npos);
    state.iterator.fault = true;
    CHECK(flowRun("active", text, sizeof(text)) == 0);
    state.iterator.fault = false;
    CHECK(flowRun("active", text, sizeof(text)) == 1);

    state.mission_flag = 1;
    CHECK(flowRun("launch introbankaccount", text, sizeof(text)) == 0);
    state.mission_flag = 0;
    CHECK(flowRun("launch introprison", text, sizeof(text)) == 0);
    CHECK(flowRun("launch 0xDEADBEEF", text, sizeof(text)) == 0);
    state.loaded.value = 1;
    CHECK(flowRun("launch introbankaccount", text, sizeof(text)) == 0);
    CHECK(state.start.calls == 0 && std::string_view(text).find("managed descriptor") != std::string_view::npos);
    state.argc = 0;
    state.loaded.value = 0;
    CHECK(flowRun("launch introbankaccount C931F0B2", text, sizeof(text)) == 1);
    CHECK(state.request.calls == 1 && state.request.last.args[1] == 0 && state.request.last.args[2] == 0);
    CHECK(flowRun("launch introbankaccount", text, sizeof(text)) == 0);

    uint32_t parts[]{0, 9};
    CHECK(getVehicleParts({1, 2}, parts, 1) == 2 && parts[0] == 0xaa && parts[1] == 9);
    CHECK(getVehicleParts({1, 2}, nullptr, 0) == 2);
    CHECK(getVehicleParts({1, 2}, nullptr, 1) == -1);
    {
        struct Item { uint32_t pad[8]; uint32_t hash; };
        const Item a{{}, 0xaa}, b{{}, 0xbb}, c{{}, 0xcc};
        const auto addr = [](const auto& item) { return reinterpret_cast<uintptr_t>(&item); };
        const uintptr_t installed[]{addr(a), addr(b), 0, addr(a)};
        struct Queue { uint32_t pad[3]; uint32_t size; uintptr_t items[2]; };
        const Queue add{{}, 2, {addr(c), addr(a)}}, remove{{}, 1, {addr(b)}};
        struct Component {
            unsigned char pad[0x288];
            uintptr_t add;
            uintptr_t remove;
            unsigned char gap[0x304 - 0x298];
            uint32_t count;
            const uintptr_t* table;
        } mods{{}, addr(add), addr(remove), {}, 4, installed};
        using vise::compat::vehicle_parts_snapshot;
        CHECK(vehicle_parts_snapshot(addr(mods), parts, 2) == 2);
        CHECK(parts[0] == 0xaa && parts[1] == 0xcc);
        CHECK(vehicle_parts_snapshot(addr(mods), nullptr, 0) == 4);
        mods.count = 4097;
        CHECK(vehicle_parts_snapshot(addr(mods), parts, 2) == -1);
    }
    CHECK(getVehicleParts({}, parts, 2) == -1 && getVehicleParts({1, 2}, parts, -1) == -1);
    CHECK(getHookFeature("vehicleModFits") == 1);
    CHECK(vehicleModFits({}, 0xaa) == -1);
    state.yes.value = 0;
    CHECK(vehicleModFits({1, 2}, 0xaa) == -1 && !state.model.calls);
    state.yes.value = 1;
    for (int retry = 0; retry < 500 && vehicleModFits({1, 2}, 0xaa) < 0; ++retry)
        Sleep(2);
    CHECK(state.model.last.args[0] == 1 && state.model.last.args[1] == 2);
    CHECK(vehicleModFits({1, 2}, 0xaa) == 1);
    CHECK(vehicleModFits({1, 2}, 0xbb) == 0);
    CHECK(vehicleModFits({1, 2}, 0xcc) == 1);
    CHECK(vehicleModFits({1, 2}, 0xdd) == -1 && vehicleModFits({1, 2}, 0xee) == -1);
    state.model.value = 0;
    CHECK(vehicleModFits({1, 2}, 0xcc) == -1);
    CHECK(addVehiclePart({1, 2}, 0xaa) == TRUE && removeVehiclePart({1, 2}, 0xaa) == TRUE);
    CHECK(state.add.calls == 1 && state.add.last.arg_count == 4 && state.add.last.args[2] == 0xaa);
    CHECK(state.remove.calls == 1 && state.remove.last.arg_count == 3);
    state.slot.value = 0;
    CHECK(addVehiclePart({1, 2}, 0xbaad) == FALSE && removeVehiclePart({1, 2}, 0xbaad) == FALSE);
    CHECK(state.add.calls == 1 && state.remove.calls == 1);
    blockGameKey('Z');

    CHECK(holdGameSaves(500) == 0);
    CHECK(state.saves.intercept(0) && state.saves.intercept(2));
    CHECK(holdGameSaves(500) == 5);
    dropHeldSaves(1);
    CHECK(holdGameSaves(0) == 4);
    CHECK(autosaveRunning() == 0);
    state.autosave = 1;
    CHECK(autosaveRunning() == 1);
    return 0;
}

void flow_script()
{
    auto& state = *active;
    if (exercise_flow_and_vehicle(state) != 0) {
        state.failure = "flow, parts, input or save bridge failed";
        return;
    }
    state.phase = 1;
    WAIT(0);
    char text[256]{};
    if (flowRun("status", text, sizeof(text)) != 1 ||
        std::string_view(text).find("Started mission") == std::string_view::npos)
        state.failure = "flow status did not show the completed launch";
    state.phase = 2;
}

int check_save_hold()
{
    StorySaveHold hold;
    using namespace std::chrono_literals;
    const auto now = StorySaveHold::Clock::now();
    CHECK(hold.hold(100, now) == UINT32_MAX);
    hold.enable(7);
    CHECK(hold.hold(100, now) == 0);
    CHECK(hold.intercept(0, now) && hold.intercept(1, now) && hold.intercept(2, now));
    hold.drop(2);
    std::array<unsigned, 3> tries{};
    const auto replay = [&tries](unsigned i) { return ++tries[i] == 2 && i == 0; };
    hold.tick(replay, now + 90ms);
    CHECK((tries == std::array<unsigned, 3>{0, 0, 0}));
    hold.tick(replay, now + 100ms);
    hold.tick(replay, now + 101ms);
    hold.tick(replay, now + 10s + 100ms);
    CHECK((tries == std::array<unsigned, 3>{2, 0, 2}));
    CHECK(hold.hold(0, now + 11s) == 0);
    return 0;
}

} // namespace

int test_vicehook_091()
{
    CHECK(check_save_hold() == 0);
    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t file[MAX_PATH]{};
    CHECK(dll && GetModuleFileNameW(dll, file, MAX_PATH) > 0);
    constexpr const char* exports[] = {
        "addStoryCash", "blockGameInput", "createTexture", "drawImage",
        "drawRect", "drawText", "flowRun", "getGameBase",
        "getGameVersion", "getHookVersion", "getPadState", "giveWeapon",
        "keyboardHandlerRegister", "keyboardHandlerUnregister", "logLine", "nativeCall",
        "nativeExists", "nativeInit", "nativePush64", "scriptRegister",
        "scriptRegisterAdditionalThread", "scriptUnregister", "scriptWait", "showNotification",
        "spawnObject", "spawnPed", "spawnVehicle", "vise_compat_vicehook_get_stats",
        "vise_compat_vicehook_init", "vise_compat_vicehook_set_native_exists", "vise_compat_vicehook_shutdown", "addVehiclePart",
        "autosaveRunning", "blockGameKey", "dropHeldSaves", "gameInView",
        "gameStoryKnown", "getGameBuildName", "getHookBuild", "getHookKey",
        "getLayerName", "getLogPath", "getNativeCount", "getPatterns",
        "getPluginCount", "getPluginInfo", "getVehicleParts", "holdGameSaves",
        "pluginsReload", "removeVehiclePart", "requestPluginReload", "setHookKey",
        "setPerfLog", "vise_compat_vicehook_configure", "drawTextFont", "drawPoly",
        "drawLine", "beginMask", "endMask", "drawImageAdd",
        "preloadTextures", "releaseTexture", "keyToText", "getTextWidth",
        "unloadHandlerRegister", "nativeWatch", "phoneAppAdd", "phoneAppRemove",
        "phoneAppShown", "mapMarkerAdd", "mapMarkerAddForEntity", "mapMarkerMove",
        "mapMarkerRemove", "mapMarkerName", "getFlowState", "setFlowRunning",
        "getFlowActiveNodes",
    };
    static_assert(std::size(exports) == 77);
    for (WORD ordinal = 1; ordinal <= std::size(exports); ++ordinal) {
        const auto address = GetProcAddress(dll, exports[ordinal - 1]);
        CHECK(address != nullptr && address == GetProcAddress(dll, MAKEINTRESOURCEA(ordinal)));
    }

    State state;
    CHECK(state.register_natives());
    state.saves.enable(7);
    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&state.natives);
    std::array<uint8_t, 64> image{};
    core.set_target_image(reinterpret_cast<uintptr_t>(image.data()), image.size(), 1794606036, "1.0.2.1");

    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.ctx = &state;
    services.layer = {"Offline fixture", 15};
    services.log_path = {"fixture/vise.log", 16};
    services.patterns = {"Offline patterns", 16};
    services.native_count = [](void* ctx) { return static_cast<int>(static_cast<State*>(ctx)->natives.count()); };
    services.wake_reload_worker = [](void* ctx) { ++static_cast<State*>(ctx)->wake_calls; };
    services.mission_flag = [](void* ctx) { return static_cast<State*>(ctx)->mission_flag; };
    services.script_entry = [](void* ctx, uint32_t, uint32_t* entry, uint32_t* argc) {
        *entry = 55;
        *argc = static_cast<State*>(ctx)->argc;
        return 1;
    };
    services.vehicle_parts = [](void*, uint64_t, uint64_t, uint32_t* out, int cap) {
        if (out && cap > 0)
            out[0] = 0xaa;
        if (out && cap > 1)
            out[1] = 0xbb;
        return 2;
    };
    services.hold_saves = [](void* ctx, uint32_t ms) { return static_cast<State*>(ctx)->saves.hold(ms); };
    services.drop_saves = [](void* ctx, uint32_t bits) { static_cast<State*>(ctx)->saves.drop(bits); };
    services.autosave_running = [](void* ctx) { return static_cast<State*>(ctx)->autosave; };

    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(file, &services));
    {
        vise::offline::Core duplicate_core(nullptr, nullptr, true);
        vise::compat::ViceHookHostAttachment duplicate(duplicate_core);
        CHECK(!duplicate.attach_from_path(file));
    }
    const auto& control = attachment.control();
    char text[128]{};
    CHECK(flowRun("", text, sizeof(text)) == 0 &&
          std::string_view(text).find("script fiber") != std::string_view::npos);
    CHECK(gameStoryKnown() && getGameBuildName(text, sizeof(text)) == 19);
    CHECK(std::string_view(text) == "Xbox Series 1.0.2.1");
    CHECK(getNativeCount() == static_cast<int>(state.natives.count()));
    CHECK(getLayerName(text, 4) == 15 && std::string_view(text) == "Off");
    CHECK(getLogPath(text, sizeof(text)) == 16 && std::string_view(text) == "fixture/vise.log");
    CHECK(getPatterns(text, sizeof(text)) == 16 && std::string_view(text) == "Offline patterns");
    CHECK(getHookBuild(text, sizeof(text)) > 5 && std::string_view(text).starts_with("0.38.1"));

    control.record_plugin({"a.asi", 5}, 0);
    control.record_plugin({"b.asi", 5}, ERROR_MOD_NOT_FOUND);
    uint32_t error = 0;
    CHECK(getPluginCount() == 2 && getPluginInfo(1, text, 3, &error) == 5);
    CHECK(std::string_view(text) == "b." && error == ERROR_MOD_NOT_FOUND);
    CHECK(getPluginInfo(-1, text, sizeof(text), &error) == -1);
    CHECK(getPluginInfo(2, text, sizeof(text), &error) == -1);

    char label[32]{};
    CHECK(getHookKeyDefault(1) == VK_SCROLL && getHookKeyDefault(2) == -1);
    CHECK(getHookKeyName(-1, label, 32) == 0 && !label[0]);
    CHECK(getHookKeyName(1, label, 3) == 11 && std::string_view(label) == "Sc");
    CHECK(getHookKeyName(1, nullptr, 0) == 11);
    for (auto name : {"getHookKeyDefault", "getHookKeyName", "resetHookKeys", "passHookKeys"})
        CHECK(getHookFeature(name) == 1);
    for (auto name : {"gravitySet", "gravityReset", "gravityGet"})
        CHECK(getHookFeature(name) == 0);
    CHECK(!gravitySet(GetModuleHandleW(nullptr), 2.f) && !gravityReset(nullptr) && gravityGet() == 0.f);
    CHECK(getHookFeature("gravityUnknown") == -1);
    const int prior = getHookKey(VH_KEY_RELOAD);
    CHECK(prior == VK_SCROLL);
    const int chosen = getHookKey(VH_KEY_CONSOLE) != VK_F12 ? VK_F12 : VK_F11;
    CHECK(getHookKey(-1) == -1 && getHookKey(VH_KEY_COUNT) == -1);
    CHECK(!setHookKey(VH_KEY_COUNT, 0) && !setHookKey(VH_KEY_RELOAD, VK_LBUTTON));
    CHECK(!setHookKey(VH_KEY_RELOAD, VK_GAMEPAD_A) && !setHookKey(VH_KEY_RELOAD, -1));
    CHECK(setHookKey(VH_KEY_RELOAD, chosen) && getHookKey(VH_KEY_RELOAD) == chosen);
    CHECK(!setHookKey(VH_KEY_CONSOLE, chosen));
    CHECK(getHookKey(VH_KEY_CONSOLE) == getHookKeyDefault(0));
    CHECK(setHookKey(VH_KEY_CONSOLE, 0));
    CHECK(getHookKeyName(0, label, 32) == 4 && std::string_view(label) == "none");
    CHECK(setHookKey(VH_KEY_CONSOLE, VK_OEM_3));
    CHECK(setHookKey(VH_KEY_CONSOLE, VK_F9) && getHookKey(VH_KEY_CONSOLE) == VK_F9);
    CHECK(!setHookKey(VH_KEY_RELOAD, VK_OEM_3));
    CHECK(control.key_blocked(VK_OEM_3) == 0);
    const auto ini = std::filesystem::path(file).parent_path() / L"ViceHook.ini";
    CHECK(GetPrivateProfileIntW(L"keys", L"reload_key", 0, ini.c_str()) == static_cast<UINT>(chosen));
    passHookKeys(5000);
    CHECK(!control.key_blocked(chosen));
    Sleep(1010);
    CHECK(control.key_blocked(chosen));
    passHookKeys(500);
    passHookKeys(0);
    CHECK(control.key_blocked(static_cast<uint32_t>(chosen)) == 1);
    CHECK(core.dispatch_key(chosen, true, VISE_KEY_MOD_NONE) == VISE_OK);
    CHECK(core.dispatch_key(chosen, false, VISE_KEY_MOD_NONE) == VISE_OK);
    CHECK(state.wake_calls == 1 && control.take_reload() == 1);
    CHECK(setHookKey(VH_KEY_RELOAD, 0) && getHookKey(VH_KEY_RELOAD) == 0);
    CHECK(setHookKey(VH_KEY_RELOAD, prior));
    control.finish_reload();
    DWORD pid = 0;
    if (const HWND window = GetForegroundWindow())
        (void)GetWindowThreadProcessId(window, &pid);
    CHECK(gameInView() == (pid == GetCurrentProcessId()));
    setPerfLog(TRUE);
    setPerfLog(FALSE);

    for (unsigned round = 0; round < 4; ++round) {
        {
            std::array<std::jthread, 4> workers;
            for (auto& worker : workers) {
                worker = std::jthread([] {
                    for (int i = 0; i < 250; ++i) {
                        (void)getPluginInfo(0, nullptr, 0, nullptr);
                        (void)getHookBuild(nullptr, 0);
                        pluginsReload();
                        requestPluginReload();
                    }
                });
            }
        }
        CHECK(state.wake_calls == round + 2 && control.take_reload() == 1);
        requestPluginReload();
        CHECK(state.wake_calls == round + 2 && control.take_reload() == 0);
        control.finish_reload();
    }

    active = &state;
    scriptRegister(GetModuleHandleW(nullptr), flow_script);
    CHECK(core.dispatch(0.016) == VISE_OK && state.phase == 1 && !state.failure);
    CHECK(control.key_blocked('Z') == 1);
    state.loaded.value = 1;
    CHECK(core.dispatch(0.016) == VISE_OK && state.phase == 2 && !state.failure);
    CHECK(control.key_blocked('Z') == 0);
    CHECK(state.start.calls == 1 && state.start.last.args[1] == 0 && state.start.last.args[2] == 55);
    CHECK(state.release.calls == 1 && state.guid.calls == 1 && state.guid.last.args[0] == 77);
    CHECK(state.guid.last.args[2] == 0xC931F0B2 && state.unpause.calls == 1);
    scriptUnregister(GetModuleHandleW(nullptr));
    (void)core.dispatch(0.016);
    active = nullptr;

    control.clear_plugins();
    CHECK(getPluginCount() == 0);
    core.clear_target_image();
    CHECK(!gameStoryKnown() && getGameBuildName(text, sizeof(text)) == 0 && text[0] == '\0');
    attachment.detach();
    CHECK(holdGameSaves(0) == UINT32_MAX && autosaveRunning() == -1);

    // Kerosene compatibility checks:
    // 1. Backwards-compatible smaller vise_vh_compat_services_v1 (pre-draw_image size)
    {
        vise_vh_compat_services_v1 legacy_services = services;
        legacy_services.size = static_cast<uint32_t>(
            offsetof(vise_vh_compat_services_v1, autosave_running) +
            sizeof(legacy_services.autosave_running));
        int unexpected_draw_calls = 0;
        legacy_services.draw_image = [](void* ctx, vise_str_view_t,
                                        float, float, float, float,
                                        float, float, float, float) -> int {
            ++*static_cast<int*>(ctx);
            return 1;
        };
        legacy_services.ctx = &unexpected_draw_calls;
        CHECK(attachment.attach_from_path(file, &legacy_services));
        const auto dll_dir = std::filesystem::path(file).parent_path();
        const auto legacy_tex = dll_dir / L"vh_legacy_compat_probe.png";
        {
            std::ofstream out(legacy_tex, std::ios::binary);
            out << "PNG";
        }
        const int tid = createTexture("vh_legacy_compat_probe.png");
        CHECK(tid > 0);
        drawImage(tid, 0.1f, 0.1f, 0.2f, 0.0f, 1.0f);
        CHECK(core.dispatch(0.016) == VISE_OK);
        int outline_hits = 0;
        vise_draw_api_v1 draw_api{};
        draw_api.size = sizeof(draw_api);
        draw_api.ctx = &outline_hits;
        draw_api.viewport_width = 1920.0f;
        draw_api.viewport_height = 1080.0f;
        draw_api.draw_rect_outline = [](void* ctx, float, float, float, float,
                                        float, float, float, float, float, float) noexcept {
            ++*static_cast<int*>(ctx);
        };
        CHECK(core.dispatch_hud(&draw_api) == VISE_OK);
        CHECK(unexpected_draw_calls == 0 && outline_hits == 1);
        attachment.detach();
        std::error_code ec;
        std::filesystem::remove(legacy_tex, ec);
    }

    // 2. Relative createTexture() resolution under plugins/ and mods/, deduplication,
    //    real draw_image callback with h == 0.0f preservation, multi-fiber same-HMODULE
    //    scriptRegister, and live-game spawnObject / spawnVehicle / spawnPed handle resolution.
    {
        constexpr uint64_t kObjModel = 0x1111000000000001ull;
        constexpr uint64_t kVehModel = 0x2222000000000002ull;
        constexpr uint64_t kPedModel = 0x3333000000000003ull;
        constexpr uint64_t kWrongModel = 0x9999000000000009ull;

        struct KeroseneLiveState {
            struct DrawImageHit {
                std::string path;
                float x, y, w, h, a;
            };
            std::vector<DrawImageHit> image_hits;
            int request_model_calls = 0;
            int has_model_checks = 0;
            bool model_ready = false;
            int obj_create_calls = 0;
            int obj_find_calls = 0;
            int veh_create_calls = 0;
            int veh_find_calls = 0;
            int ped_create_calls = 0;
            int ped_find_calls = 0;
            int fiber_a_ticks = 0;
            int fiber_b_ticks = 0;
            bool spawns_ok = false;
            bool spawns_done = false;
        };

        static KeroseneLiveState* live = nullptr;
        KeroseneLiveState ls{};
        live = &ls;

        vise::core::NativeRegistry live_natives;
        CHECK(live_natives.register_native(
            vise::natives::STREAMING::REQUEST_MODEL,
            [](void* user, NativeCallContext&) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.request_model_calls;
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::natives::STREAMING::HAS_MODEL_LOADED,
            [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.has_model_checks;
                // Ready after at least one REQUEST_MODEL + one wait tick.
                if (s.request_model_calls > 0 && s.has_model_checks >= 2)
                    s.model_ready = true;
                call.set_return_u64(s.model_ready ? 1u : 0u, 0);
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::core::object_spawn_native_hash,
            [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.obj_create_calls;
                call.set_return_i32(1); // 1-cell status code, NOT an Entity handle
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::natives::OBJECT::GET_CLOSEST_OBJECT_OF_TYPE,
            [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.obj_find_calls;
                if (call.arg_count == 6u && call.arg_u64(3) == kObjModel &&
                    call.arg_u64(4) == 0u && s.obj_find_calls >= 2) {
                    call.set_return_u64(0xA1A1A1A1u, 0);
                    call.set_return_u64(0xA2A2A2A2u, 1);
                } else {
                    call.set_return_u64(0u, 0);
                    call.set_return_u64(0u, 1);
                }
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::core::vehicle_create_native_hash,
            [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.veh_create_calls;
                // First call busy (0), second call taken (1).
                call.set_return_i32(s.veh_create_calls >= 2 ? 1 : 0);
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::natives::VEHICLE::GET_CLOSEST_VEHICLE,
            [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.veh_find_calls;
                if (call.arg_count == 5u && call.arg_u64(3) == kVehModel &&
                    call.arg_u64(4) == 71u && s.veh_find_calls >= 2) {
                    call.set_return_u64(0xB1B1B1B1u, 0);
                    call.set_return_u64(0xB2B2B2B2u, 1);
                } else {
                    call.set_return_u64(0u, 0);
                    call.set_return_u64(0u, 1);
                }
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::core::ped_spawn_native_hash,
            [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.ped_create_calls;
                call.set_return_i32(1); // 1-cell status code
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::natives::PED::GET_CLOSEST_PED,
            [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                auto& s = *static_cast<KeroseneLiveState*>(user);
                ++s.ped_find_calls;
                auto* out_ped = reinterpret_cast<Entity*>(static_cast<uintptr_t>(call.arg_u64(5)));
                if (call.arg_count == 10u && out_ped &&
                    (reinterpret_cast<uintptr_t>(out_ped) % 16u) == 0u) {
                    if (s.ped_find_calls == 1) {
                        *out_ped = Entity{0xC0C0C0C0u, 0xC0C0C0C0u}; // wrong model on tick 1
                    } else {
                        *out_ped = Entity{0xC1C1C1C1u, 0xC2C2C2C2u}; // right model on tick 2
                    }
                    call.set_return_u64(1u, 0);
                } else {
                    call.set_return_u64(0u, 0);
                }
                return VISE_OK;
            }, &ls) == VISE_OK);
        CHECK(live_natives.register_native(
            vise::natives::ENTITY::GET_ENTITY_MODEL,
            [](void*, NativeCallContext& call) noexcept -> vise_status_t {
                if (call.arg_u64(0) == 0xC1C1C1C1u && call.arg_u64(1) == 0xC2C2C2C2u)
                    call.set_return_u64(kPedModel, 0);
                else
                    call.set_return_u64(kWrongModel, 0);
                return VISE_OK;
            }, &ls) == VISE_OK);

        Native control_calls{};
        Native delete_calls{};
        Native model_releases{};
        CHECK(live_natives.register_native(vise::natives::PLAYER::SET_PLAYER_CONTROL,
                                           Native::invoke, &control_calls) == VISE_OK);
        CHECK(live_natives.register_native(vise::natives::PED::DELETE_PED,
                                           Native::invoke, &delete_calls) == VISE_OK);
        CHECK(live_natives.register_native(vise::natives::STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED,
                                           Native::invoke, &model_releases) == VISE_OK);
        vise::offline::Core live_core(nullptr, nullptr, true);
        live_core.set_native_registry(&live_natives);

        vise_vh_compat_services_v1 live_services{};
        live_services.size = sizeof(live_services);
        live_services.live_game = 1;
        live_services.ctx = &ls;
        live_services.draw_image = [](void* ctx, vise_str_view_t utf8_path,
                                      float x, float y, float w, float h,
                                      float, float, float, float a) -> int {
            auto& s = *static_cast<KeroseneLiveState*>(ctx);
            s.image_hits.push_back({
                utf8_path.data ? std::string(utf8_path.data, utf8_path.len) : std::string{},
                x, y, w, h, a});
            return 1;
        };

        vise::compat::ViceHookHostAttachment live_att(live_core);
        CHECK(live_att.attach_from_path(file, &live_services));

        GravityFixture world;
        CHECK(world.install());
        CHECK(getHookFeature("gravitySet") == 1 && getHookFeature("gravityReset") == 1 &&
              getHookFeature("gravityGet") == 1 && gravityGet() == 9.8f);
        CHECK(!gravitySet(GetModuleHandleW(nullptr), 1.6f));
        CHECK(!resetHookKeys());
        blockGameInput(VH_BLOCK_PAD_NAV);
        CHECK(live_core.dispatch(0.016) == VISE_OK);
        CHECK(setHookKey(VH_KEY_RELOAD, VK_F12) && resetHookKeys());
        CHECK(getHookKey(VH_KEY_RELOAD) == VK_SCROLL && getHookKey(0) == getHookKeyDefault(0));
        CHECK(GetPrivateProfileIntW(L"keys", L"reload_key", 999, ini.c_str()) == 999);
        CHECK(GetPrivateProfileIntW(L"keys", L"console_key", 999, ini.c_str()) == 999);
        CHECK(control_calls.calls == 1 && control_calls.last.args[1] == 0);
        CHECK(live_core.dispatch(0.016) == VISE_OK);
        CHECK(live_core.dispatch(0.016) == VISE_OK);
        CHECK(control_calls.calls == 2 && control_calls.last.args[1] == 1);
        blockGameInput(VH_BLOCK_KEYBOARD);
        CHECK(live_core.dispatch(0.016) == VISE_OK && control_calls.last.args[1] == 0);
        CHECK(live_core.dispatch(0.016) == VISE_OK && control_calls.last.args[1] == 1);
        CHECK(control_calls.calls == 4);
        const auto dll_dir = std::filesystem::path(file).parent_path();
        const auto plugins_art = dll_dir / L"plugins" / L"Kerosene" / L"art";
        const auto mods_art = dll_dir / L"mods" / L"Kerosene" / L"art";
        std::error_code ec;
        std::filesystem::create_directories(plugins_art, ec);
        std::filesystem::create_directories(mods_art, ec);
        {
            std::ofstream out(plugins_art / L"logo.png", std::ios::binary);
            out << "PNG";
        }
        {
            std::ofstream out(mods_art / L"banner.png", std::ios::binary);
            out << "PNG";
        }

        const int t_logo = createTexture("Kerosene/art/logo.png");
        const int t_logo_dup = createTexture("Kerosene/art/logo.png");
        const int t_banner = createTexture("Kerosene/art/banner.png");
        CHECK(t_logo > 0 && t_logo_dup == t_logo && t_banner > 0 && t_banner != t_logo);

        drawImage(t_logo, 0.1f, 0.2f, 0.25f, 0.0f, 0.8f);
        drawImage(t_banner, 0.1f, 0.5f, 0.30f, 0.15f, 1.0f);
        CHECK(live_core.dispatch(0.016) == VISE_OK);

        vise_draw_api_v1 draw_api{};
        draw_api.size = sizeof(draw_api);
        draw_api.viewport_width = 1920.0f;
        draw_api.viewport_height = 1080.0f;
        CHECK(live_core.dispatch_hud(&draw_api) == VISE_OK);
        CHECK(ls.image_hits.size() == 2u);
        CHECK(ls.image_hits[0].path.find("logo.png") != std::string::npos &&
              std::fabs(ls.image_hits[0].w - (0.25f * 1920.0f)) < 0.5f &&
              ls.image_hits[0].h == 0.0f &&
              std::fabs(ls.image_hits[0].a - 0.8f) < 0.02f);
        CHECK(ls.image_hits[1].path.find("banner.png") != std::string::npos &&
              std::fabs(ls.image_hits[1].w - (0.30f * 1920.0f)) < 0.5f &&
              std::fabs(ls.image_hits[1].h - (0.15f * 1080.0f)) < 0.5f);

        // Dual scriptRegister(same_module, fn1) + scriptRegister(same_module, fn2) + live spawns.
        const HMODULE fake_kerosene = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x7777u));
        scriptRegister(fake_kerosene, []() {
            auto& s = *live;
            for (;;) {
                ++s.fiber_a_ticks;
                WAIT(0);
            }
        });
        scriptRegister(fake_kerosene, []() {
            auto& s = *live;
            ++s.fiber_b_ticks;
            Object obj{};
            Vehicle veh{};
            Ped ped{};
            const BOOL ok_obj = spawnObject(kObjModel, Vector3{1.f, 2.f, 3.f}, &obj);
            const BOOL ok_veh = spawnVehicle(kVehModel, Vector3{4.f, 5.f, 6.f}, 1.0f, &veh);
            const BOOL ok_ped = spawnPed(kPedModel, Vector3{7.f, 8.f, 9.f}, 0.5f, &ped);
            s.spawns_ok = (ok_obj == TRUE && obj.a == 0xA1A1A1A1u && obj.b == 0xA2A2A2A2u &&
                           ok_veh == TRUE && veh.a == 0xB1B1B1B1u && veh.b == 0xB2B2B2B2u &&
                           ok_ped == TRUE && ped.a == 0xC1C1C1C1u && ped.b == 0xC2C2C2C2u);
            const auto holder = GetModuleHandleW(nullptr);
            const auto other = GetModuleHandleW(L"kernel32.dll");
            s.spawns_ok = s.spawns_ok && !gravitySet(nullptr, 2.f) &&
                          !gravitySet(holder, 1.59f) && !gravitySet(holder, 9.81f) &&
                          gravitySet(holder, 1.6f) && !gravityReset(other) &&
                          gravitySet(other, 9.8f) && !gravityReset(holder) &&
                          gravityReset(other) && !gravityReset(other);
            Ped failed = ped;
            s.spawns_ok = s.spawns_ok && !spawnPedOutfit(kPedModel, {}, 0.f, 0, &failed) && !failed.valid();
            s.spawns_done = true;
            for (;;) {
                ++s.fiber_b_ticks;
                WAIT(0);
            }
        });
        for (int tick = 0; tick < 20 && !ls.spawns_done; ++tick)
            CHECK(live_core.dispatch(0.016) == VISE_OK);
        CHECK(ls.spawns_done && ls.spawns_ok);
        CHECK(ls.fiber_a_ticks >= 5 && ls.fiber_b_ticks >= 1);
        CHECK(ls.request_model_calls >= 1 && ls.veh_create_calls == 2 &&
              ls.obj_find_calls == 2 && ls.veh_find_calls == 2 && ls.ped_find_calls == 3);
        CHECK(delete_calls.calls == 1 && model_releases.calls == 1);

        scriptUnregister(fake_kerosene);
        CHECK(live_core.dispatch(0.016) == VISE_OK);
        vise_vh_compat_stats_v1 st{};
        CHECK(live_att.query_stats(st) && st.active_scripts == 0u && st.pending_scripts == 0u);

        live_att.detach();
        live = nullptr;
        std::filesystem::remove_all(dll_dir / L"plugins" / L"Kerosene", ec);
        std::filesystem::remove_all(dll_dir / L"mods" / L"Kerosene", ec);
    }

    // ViceHook flowRun("active 50000"), flowRun("finished 50000"), flowRun("ctl"), and
    // flowRun("guid <HEX>") compatibility for Mission & Moments Replay.
    {
        struct StoryFlowMock {
            uint64_t controller = 0x263ED4B30ull;
            uint64_t runner = 0x263ED5100ull;
            uint64_t context = 0x263ED6200ull;
            uint64_t api = 0x263ED4001ull;
            bool valid = true;
            bool running = true;
            bool busy = false;
            uint8_t b57 = 0;
            uint8_t b58 = 1;
            std::vector<uint32_t> active{0x5C26B547u, 0x92396B93u};
            std::vector<uint32_t> finished{0x8584206Eu};
            vise::story::PostNodeResult post_result = vise::story::PostNodeResult::queued;
            vise_status_t post_status = VISE_OK;
            vise::core::NativeCallContext post_call{};
            int posts = 0;

            static vise_status_t VISE_CALL ctl_info(void* u, vise::core::NativeCallContext& ctx) noexcept {
                auto& s = *static_cast<StoryFlowMock*>(u);
                if (ctx.arg_count == 1 && ctx.arg_u64(0) == 1u) {
                    ctx.set_return_u64(s.api);
                    return VISE_OK;
                }
                ctx.set_return_u64(s.controller, 0);
                ctx.set_return_u64(s.runner, 1);
                ctx.set_return_u64(s.context, 2);
                ctx.set_return_u64(vise::story::pack_flow_ctl_flags(
                    s.valid, !s.busy && s.running, s.busy, s.b57, s.b58, s.running), 3);
                return VISE_OK;
            }
            static vise_status_t VISE_CALL active_count(void* u, vise::core::NativeCallContext& ctx) noexcept {
                ctx.set_return_u64(static_cast<StoryFlowMock*>(u)->active.size());
                return VISE_OK;
            }
            static vise_status_t VISE_CALL active_node(void* u, vise::core::NativeCallContext& ctx) noexcept {
                auto& v = static_cast<StoryFlowMock*>(u)->active;
                const auto i = static_cast<size_t>(ctx.arg_u64(0));
                ctx.set_return_u64(i < v.size() ? v[i] : 0u);
                return VISE_OK;
            }
            static vise_status_t VISE_CALL finished_count(void* u, vise::core::NativeCallContext& ctx) noexcept {
                ctx.set_return_u64(static_cast<StoryFlowMock*>(u)->finished.size());
                return VISE_OK;
            }
            static vise_status_t VISE_CALL finished_node(void* u, vise::core::NativeCallContext& ctx) noexcept {
                auto& v = static_cast<StoryFlowMock*>(u)->finished;
                const auto i = static_cast<size_t>(ctx.arg_u64(0));
                ctx.set_return_u64(i < v.size() ? v[i] : 0u);
                return VISE_OK;
            }
            static vise_status_t VISE_CALL post_node(void* u, vise::core::NativeCallContext& ctx) noexcept {
                auto& s = *static_cast<StoryFlowMock*>(u);
                ++s.posts;
                s.post_call = ctx;
                if (s.post_status != VISE_OK)
                    return s.post_status;
                ctx.set_return_i32(s.post_result == vise::story::PostNodeResult::queued ? 1 : 0);
                ctx.set_return_i32(static_cast<int32_t>(s.post_result), 1);
                return VISE_OK;
            }
        } mock;

        vise::core::NativeRegistry flow_natives;
        CHECK(flow_natives.register_native(vise::story::flow_controller_info_hash, &StoryFlowMock::ctl_info, &mock) == VISE_OK);
        CHECK(flow_natives.register_native(vise::story::flow_active_count_hash, &StoryFlowMock::active_count, &mock) == VISE_OK);
        CHECK(flow_natives.register_native(vise::story::flow_active_node_hash, &StoryFlowMock::active_node, &mock) == VISE_OK);
        CHECK(flow_natives.register_native(vise::story::flow_finished_count_hash, &StoryFlowMock::finished_count, &mock) == VISE_OK);
        CHECK(flow_natives.register_native(vise::story::flow_finished_node_hash, &StoryFlowMock::finished_node, &mock) == VISE_OK);
        CHECK(flow_natives.register_native(vise::story::flow_post_node_hash, &StoryFlowMock::post_node, &mock) == VISE_OK);

        vise::offline::Core flow_core(nullptr, nullptr, true);
        flow_core.set_native_registry(&flow_natives);
        flow_core.set_target_image(reinterpret_cast<uintptr_t>(image.data()), image.size(), 1794606036, "1.0.2.1");
        vise_vh_compat_services_v1 flow_svc{};
        flow_svc.size = sizeof(flow_svc);
        vise::compat::ViceHookHostAttachment flow_att(flow_core);
        CHECK(flow_att.attach_from_path(file, &flow_svc));

        static StoryFlowMock* s_mock = nullptr;
        static int s_flow_rc = -1;
        s_mock = &mock;
        s_flow_rc = -1;
        const HMODULE fake_replay = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x8888u));
        scriptRegister(fake_replay, []() {
            auto& m = *s_mock;
            char out[512]{};
            int rc = 0;
            do {
                if (flowRun("active 50000", out, sizeof(out)) != 1) { rc = 1; break; }
                const std::string_view active_sv(out);
                if (active_sv.find("runner 0x263ED5100  state 0x263ED6200\n") != 0u ||
                    active_sv.find("5C26B547 92396B93") == std::string_view::npos) { rc = 2; break; }

                if (flowRun("finished 50000", out, sizeof(out)) != 1) { rc = 3; break; }
                const std::string_view fin_sv(out);
                if (fin_sv.find("runner 0x263ED5100  state 0x263ED6200\n") != 0u ||
                    fin_sv.find("8584206E") == std::string_view::npos) { rc = 4; break; }

                if (flowRun("ctl", out, sizeof(out)) != 1) { rc = 5; break; }
                const std::string_view ctl_sv(out);
                if (ctl_sv.find("controller 0x263ED4B30") != 0u ||
                    ctl_sv.find("  busy 0") == std::string_view::npos ||
                    ctl_sv.find("IsRunning true") == std::string_view::npos ||
                    ctl_sv.find("api 0x263ED4001") == std::string_view::npos) { rc = 6; break; }

                m.busy = true;
                if (flowRun("ctl", out, sizeof(out)) != 1) { rc = 7; break; }
                const std::string_view busy_sv(out);
                if (busy_sv.find("  busy 1") == std::string_view::npos ||
                    busy_sv.find("IsRunning false") == std::string_view::npos) { rc = 8; break; }

                m.busy = false;
                if (flowRun("guid 5C26B547", out, sizeof(out)) != 1) { rc = 9; break; }
                const std::string_view guid_sv(out);
                if (guid_sv.find("guid 0x5C26B547") != 0u ||
                    guid_sv.find("active 1") == std::string_view::npos ||
                    guid_sv.find("Prologue") == std::string_view::npos) { rc = 10; break; }

                // post: ViceHook syntax and answers, one native call per accepted line.
                const auto says = [&](const char* line, int result, std::string_view text) {
                    return flowRun(line, out, sizeof(out)) == result && std::string_view(out) == text;
                };
                if (!says("post 5C26B547 0x362E5B2F", 1,
                          "posted {node 0x5C26B547, kind 0, port 0x362E5B2F}: applies on the runner's next tick") ||
                    m.posts != 1 || m.post_call.arg_count != 3u || m.post_call.args[0] != 0x5C26B547u ||
                    m.post_call.args[1] != 0x362E5B2Fu || m.post_call.args[2] != 0u) { rc = 12; break; }
                if (!says("post 0x5C26B547 26 3", 1,
                          "posted {node 0x5C26B547, kind 3, port 0x1A}: applies on the runner's next tick") ||
                    m.posts != 2 || m.post_call.args[1] != 26u || m.post_call.args[2] != 3u) { rc = 13; break; }

                using Post = vise::story::PostNodeResult;
                const std::pair<Post, std::string_view> refusals[]{
                    {Post::node_inactive, "error: node 0x5C26B547 is not active: the runner would ignore it"},
                    {Post::runner_paused, "error: the runner is paused (a mission is probably in progress): "
                                          "refused, nothing done"},
                    {Post::busy, "error: the story flow is busy with another request; try again"},
                    {Post::saving, "error: a save is in progress; try again"},
                    {Post::not_ready, "error: the story runner has not been read yet; try again"},
                };
                for (const auto& [result, text] : refusals) {
                    m.post_result = result;
                    if (!says("post 5C26B547 0x362E5B2F", 0, text)) { rc = 14; break; }
                }
                if (rc != 0) break;
                m.post_status = VISE_ERR_UNAVAILABLE;
                if (!says("post 5C26B547 0x362E5B2F", 0,
                          "error: story graph runner unavailable in VISE")) { rc = 15; break; }
                m.post_status = VISE_OK;
                m.post_result = Post::queued;

                const int posts_before = m.posts;
                for (const char* line : {"post", "post 5C26B547", "post 0 0x362E5B2F", "post 5C26B547 362E5B2F",
                                         "post 5C26B547 0x362E5B2F x", "post 5C26B547 0x362E5B2F 0 1",
                                         "post 15C26B547 0x362E5B2F", "post 5C26B547 -1"}) {
                    if (flowRun(line, out, sizeof(out)) != 0 ||
                        std::string_view(out).find("error: usage: post NODE PORT [KIND]") != 0u) { rc = 16; break; }
                }
                if (rc != 0) break;
                if (m.posts != posts_before) { rc = 17; break; }

                m.valid = false;
                if (flowRun("active 50000", out, sizeof(out)) != 0 ||
                    flowRun("ctl", out, sizeof(out)) != 0) { rc = 11; break; }
            } while (false);
            s_flow_rc = rc;
            for (;;) WAIT(0);
        });
        for (int tick = 0; tick < 5 && s_flow_rc < 0; ++tick)
            CHECK(flow_core.dispatch(0.016) == VISE_OK);
        if (s_flow_rc != 0)
            std::fprintf(stderr, "MissionReplay flowRun check failed at step rc=%d\n", s_flow_rc);
        CHECK(s_flow_rc == 0);
        scriptUnregister(fake_replay);
        s_mock = nullptr;
        flow_att.detach();
    }

    return 0;
}
