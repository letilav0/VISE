#include "../src/hover_preview.hpp"
#include "../src/menu_settings.hpp"
#include "../src/trainer.hpp"
#include "../src/weapon_catalog.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <unordered_map>

namespace {

using namespace vise_menu;

int failures = 0;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); ++failures; \
} } while (false)

constexpr vise::NativeHandle kPed{10u, 20u};
constexpr vise::NativeHandle kGhost{30u, 40u};
constexpr uint32_t kHair = 0xDEABu;
constexpr uint32_t kClothing = 0x1234u;
constexpr uint32_t kOriginalAppearance = 7u;
constexpr HoverPreviewSelection kVehicle{{HoverPreviewKind::Vehicle, 0x12345678u}, 1u, 3};
constexpr HoverPreviewSelection kWeapon{{HoverPreviewKind::Weapon, kCoilShocker}, 2u, 3};
constexpr HoverPreviewSelection kHairRow{{HoverPreviewKind::Wardrobe, kHair}, 3u, 1};
constexpr HoverPreviewSelection kClothingRow{{HoverPreviewKind::Wardrobe, kClothing, 0x25u}, 3u, 2};

struct Mock {
    vise_host_api_v1 host{};
    bool ped_exists = true;
    bool cutscene = false;
    bool cutscene_query_available = true;
    bool switching = false;
    bool model_loaded = false;
    bool ground_found = true;
    bool result_ready = false;
    bool result_refused = false;
    bool entity_exists = false;
    bool restore_allowed = true;
    int submissions = 0;
    int appearance_allocations = 0;
    uint32_t next_collection = 0u; // Collection 0 is valid.
    uint32_t appearance = kOriginalAppearance;
    float heading = 0.0f;
    vise::Vec3 spawn_pos{};
    HoverPreviewTarget submitted{};
    std::unordered_map<uint32_t, uint32_t> outfits;
    std::unordered_map<uint64_t, int> calls;

    static inline Mock* current = nullptr;

    Mock() {
        host.size = sizeof(host);
        host.abi_major = VISE_ABI_MAJOR;
        host.abi_minor = VISE_ABI_MINOR;
        host.ctx = this;
        host.query_capability = [](void*, vise_str_view_t name, int32_t* present) -> vise_status_t {
            *present = std::string_view(name.data, name.len) == "natives";
            return VISE_OK;
        };
        host.invoke_native = &invoke;
        current = this;
    }

    static vise_status_t VISE_CALL invoke(void* user, uint64_t hash, vise_native_ctx_v1* ctx) {
        auto& m = *static_cast<Mock*>(user);
        ++m.calls[hash];
        ctx->return_count = 1u;
        ctx->returns[0] = 0u;
        const auto first = static_cast<uint32_t>(ctx->args[0]);
        switch (hash) {
        case natives::hash::GET_PLAYER_PED:
        case natives::hash::PLAYER_PED_ID:
            ctx->return_count = 2u;
            ctx->returns[0] = kPed.lo;
            ctx->returns[1] = kPed.hi;
            break;
        case natives::hash::DOES_ENTITY_EXIST:
            ctx->returns[0] = first == kPed.lo ? m.ped_exists : (first == kGhost.lo && m.entity_exists);
            break;
        case vise::natives::ANIMSCENE::_IS_CUTSCENE_PLAYING:
            if (!m.cutscene_query_available) {
                return VISE_ERR_UNAVAILABLE;
            }
            ctx->returns[0] = m.cutscene;
            break;
        case natives::hash::IS_PLAYER_SWITCH_IN_PROGRESS: ctx->returns[0] = m.switching; break;
        case natives::hash::IS_MODEL_VALID:
        case natives::hash::IS_MODEL_A_VEHICLE:
        case natives::hash::IS_WEAPON_VALID: ctx->returns[0] = 1u; break;
        case natives::hash::HAS_MODEL_LOADED: ctx->returns[0] = m.model_loaded; break;
        case natives::hash::PERSCHAR_GET_INDEX_FROM_PED:
            ctx->return_count = 2u;
            ctx->returns[0] = 50u;
            ctx->returns[1] = 60u;
            break;
        case natives::hash::PERSCHAR_GET_INFO_HASH: ctx->returns[0] = scarlett::kPersCharJason; break;
        case natives::hash::GET_GROUND_Z_AND_NORMAL:
            *reinterpret_cast<float*>(ctx->args[2]) = -0.5f;
            ctx->returns[0] = m.ground_found;
            break;
        case natives::hash::SET_ENTITY_HEADING:
            if (first == kGhost.lo) {
                m.heading = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[2]));
            }
            break;
        case natives::hash::SET_ENTITY_ALPHA:
            CHECK(ctx->arg_count == 4u && ctx->args[2] == 200u);
            break;
        case natives::hash::DELETE_ENTITY:
        case natives::hash::DELETE_VEHICLE: {
            CHECK(ctx->arg_count == 1u && (ctx->args[0] & 15u) == 0u);
            auto* handle = reinterpret_cast<natives::AlignedHandle*>(ctx->args[0]);
            CHECK(handle->lo == kGhost.lo && handle->hi == kGhost.hi);
            m.entity_exists = false;
            break;
        }
        case natives::hash::REQUEST_OUTFIT_COLLECTION:
            m.outfits.emplace(m.next_collection, 0u);
            ctx->returns[0] = m.next_collection++;
            ++m.appearance_allocations;
            break;
        case natives::hash::COPY_APPEARANCE_OF_PED_TO_COLL:
        case natives::hash::COPY_PED_OUTFIT_TO_COLLECTION:
            m.outfits.at(static_cast<uint32_t>(ctx->args[2])) = m.appearance;
            ctx->returns[0] = 1u;
            break;
        case natives::hash::INSERT_OUTFIT_COLLECTION_ITEM:
            m.outfits.at(first) = static_cast<uint32_t>(ctx->args[1]);
            ctx->returns[0] = 1u;
            break;
        case natives::hash::FORCE_APPLY_OUTFIT_AND_OV_FROM_COLL:
        case natives::hash::FORCE_APPLY_OUTFIT_FROM_COLL:
            if (m.restore_allowed || m.outfits.at(first) != kOriginalAppearance) {
                m.appearance = m.outfits.at(first);
                ctx->returns[0] = 1u;
            }
            break;
        case natives::hash::RELEASE_OUTFIT_COLLECTION: m.outfits.erase(first); break;
        default: break;
        }
        return VISE_OK;
    }

    static bool submit(const natives::Invoker&, HoverPreviewTarget target, vise::Vec3 pos,
                       float, scarlett::AsyncEntityTask& task) noexcept {
        ++current->submissions;
        current->submitted = target;
        current->spawn_pos = pos;
        task.active = true;
        return true;
    }

    static int poll(scarlett::AsyncEntityTask& task, vise::NativeHandle& out, bool& refused) noexcept {
        if (!current->result_ready) {
            return 0;
        }
        task.active = false;
        refused = current->result_refused;
        if (refused) {
            return -1;
        }
        current->entity_exists = true;
        out = kGhost;
        return 1;
    }
};

void test_entity_previews() {
    Mock mock;
    natives::Invoker inv;
    inv.bind(&mock.host);
    HoverPreview preview({&Mock::submit, &Mock::poll});
    const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };

    // Scrolling can cancel a selection before streaming even starts.
    preview.select(inv, kVehicle);
    tick(0.250);
    tick(0.219);
    CHECK(mock.calls[natives::hash::REQUEST_MODEL] == 0);
    auto other_car = kVehicle;
    ++other_car.row;
    ++other_car.target.hash;
    preview.select(inv, other_car);
    tick(0.008);
    tick(0.221);
    CHECK(mock.calls[natives::hash::REQUEST_MODEL] == 1 && mock.submissions == 0);
    preview.select(inv, kVehicle);
    CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 1);
    tick(0.0);
    tick(0.220);
    mock.model_loaded = true;
    tick(0.010);
    CHECK(mock.submissions == 1 && mock.submitted == kVehicle.target);
    CHECK(std::fabs(mock.spawn_pos.y - 6.5f) < 0.001f);
    CHECK(std::fabs(mock.spawn_pos.z + 0.38f) < 0.001f);
    mock.result_ready = true;
    tick(0.100);
    tick(0.100);
    CHECK(mock.entity_exists && mock.calls[natives::hash::SET_ENTITY_ALPHA] == 1);
    CHECK(mock.calls[natives::hash::FREEZE_ENTITY_POSITION] == 1);
    CHECK(mock.calls[natives::hash::SET_ENTITY_COLLISION] == 1);
    CHECK(mock.calls[natives::hash::SET_ENTITY_INVINCIBLE] == 1);
    CHECK(std::fabs(mock.heading - 5.0f * std::numbers::pi_v<float> / 180.0f) < 0.001f);
    preview.activate(inv, HoverPreviewKind::Vehicle);
    CHECK(!mock.entity_exists && mock.calls[natives::hash::DELETE_VEHICLE] == 1);
    tick(0.250);
    CHECK(mock.submissions == 1);

    preview.select(inv, kWeapon);
    tick(0.0);
    tick(0.179);
    CHECK(mock.submissions == 1);
    tick(0.002);
    CHECK(mock.submissions == 2 && mock.submitted == kWeapon.target);
    CHECK(std::fabs(mock.spawn_pos.y - 1.8f) < 0.001f);
    tick(0.010);
    CHECK(mock.entity_exists && mock.calls[natives::hash::SET_ENTITY_ALPHA] == 1);
    preview.activate(inv, HoverPreviewKind::Weapon);
    CHECK(!mock.entity_exists && mock.calls[natives::hash::DELETE_ENTITY] == 1);
    tick(0.250);
    CHECK(mock.submissions == 2);

    preview.select(inv, kVehicle);
    tick(0.0);
    tick(0.221);
    mock.result_ready = false;
    tick(0.010);
    CHECK(mock.submissions == 3);
    preview.select(inv, kWeapon);
    tick(0.250);
    CHECK(mock.submissions == 3);
    mock.result_ready = true;
    tick(0.010);
    CHECK(!mock.entity_exists && mock.calls[natives::hash::DELETE_VEHICLE] == 2);
    CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 3);

    tick(0.181);
    CHECK(mock.submissions == 4);
    tick(0.010);
    preview.shutdown(inv);
    CHECK(!mock.entity_exists && mock.calls[natives::hash::DELETE_ENTITY] == 2);

    preview.select(inv, kWeapon);
    tick(0.0);
    tick(0.181);
    mock.result_refused = true;
    tick(0.010);
    tick(0.250);
    CHECK(!mock.entity_exists && mock.submissions == 5);

    preview.select(inv, kVehicle);
    mock.ground_found = false;
    tick(0.0);
    tick(0.221);
    tick(0.010);
    CHECK(mock.submissions == 5 && mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 4);

    const auto abi = scarlett::make_weapon_object_task_call(kCoilShocker, {1, 2, 3}, 0.5f, 42u);
    CHECK(abi.ctx.arg_count == 20u && abi.ctx.args[2] == kCoilShocker);
    CHECK(abi.ctx.args[0] == 0u && abi.ctx.args[1] == 0u);
    CHECK(abi.ctx.args[9] == std::bit_cast<uint32_t>(3.0f));
    CHECK(abi.ctx.args[11] == std::bit_cast<uint32_t>(0.5f));
    CHECK(abi.ctx.args[12] == 2u && abi.ctx.args[15] == 1u && abi.ctx.args[19] == 42u);
}

void test_wardrobe_previews() {
    Mock mock;
    natives::Invoker inv;
    inv.bind(&mock.host);
    HoverPreview preview({&Mock::submit, &Mock::poll});
    const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };

    preview.select(inv, kHairRow);
    tick(0.0);
    tick(0.149);
    CHECK(mock.appearance == kOriginalAppearance && mock.outfits.empty());
    tick(0.002);
    CHECK(mock.appearance == kHair && mock.outfits.size() == 1u);
    preview.select(inv, kClothingRow);
    CHECK(mock.appearance == kOriginalAppearance && mock.outfits.size() == 1u);
    tick(0.0);
    tick(0.151);
    CHECK(mock.appearance == kClothing && mock.appearance_allocations == 3);
    preview.activate(inv, HoverPreviewKind::Wardrobe, kPed, kClothingRow.target);
    preview.select(inv, {});
    CHECK(mock.appearance == kClothing && mock.outfits.empty());

    preview.select(inv, kHairRow);
    tick(0.0);
    tick(0.151);
    preview.select(inv, {});
    CHECK(mock.appearance == kClothing && mock.outfits.empty());

    preview.select(inv, kHairRow);
    tick(0.0);
    tick(0.151);
    mock.cutscene = true;
    tick(0.250);
    CHECK(mock.appearance == kClothing && mock.outfits.empty());
    preview.select(inv, kVehicle);
    tick(0.250);
    tick(0.250);
    CHECK(mock.calls[natives::hash::REQUEST_MODEL] == 0);
    mock.cutscene = false;
    mock.switching = true;
    tick(0.250);
    CHECK(mock.calls[natives::hash::REQUEST_MODEL] == 0);
    mock.switching = false;
    mock.ped_exists = false;
    preview.select(inv, kWeapon);
    tick(0.250);
    tick(0.250);
    CHECK(mock.submissions == 0);

    mock.ped_exists = true;
    mock.appearance = kOriginalAppearance;
    preview.select(inv, kHairRow);
    tick(0.0);
    tick(0.151);
    mock.restore_allowed = false;
    preview.select(inv, kClothingRow);
    tick(0.250);
    CHECK(mock.appearance == kHair && mock.outfits.size() == 1u);
    mock.restore_allowed = true;
    tick(0.0);
    CHECK(mock.appearance == kOriginalAppearance);
    tick(0.151);
    preview.shutdown(inv);
    CHECK(mock.appearance == kOriginalAppearance && mock.outfits.empty());
}

void test_ui_and_hud_guard() {
    Mock mock;
    Trainer trainer;
    trainer.attach_host(&mock.host);

    MenuUi ui;
    ui.set_page_builder([&](const std::string& id) {
        if (id == "main") {
            MenuPage p{};
            p.id = id;
            MenuRow row{};
            row.kind = RowKind::Submenu;
            row.target_menu = "wardrobe_demo";
            p.rows.push_back(row);
            return p;
        }
        MenuPage p{};
        p.id = id;
        p.searchable = true;
        MenuRow hair{};
        hair.hover_preview = kHairRow.target;
        hair.on_activate = [&] { trainer.equip_catalog_wardrobe_item(kHair, "Hair", true); };
        p.rows.push_back(hair);
        p.rows.emplace_back();
        return p;
    });
    const auto publish = [&] {
        trainer.set_menu_input_state(ui.is_open(), ui.is_filter_active());
        trainer.set_hover_preview_selection(ui.hover_preview_selection());
    };
    const auto hover_hair = [&] {
        publish();
        trainer.on_script_tick(0.0);
        trainer.on_script_tick(0.151);
        CHECK(mock.appearance == kHair);
    };
    ui.set_open(true);
    ui.nav_select();
    hover_hair();
    ui.nav_down();
    publish();
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kOriginalAppearance);
    ui.nav_up();
    hover_hair();
    ui.nav_back();
    publish();
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kOriginalAppearance && mock.outfits.empty());
    ui.nav_select();
    hover_hair();
    ui.set_open(false);
    publish();
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kOriginalAppearance && mock.outfits.empty());
    ui.set_open(true);
    ui.nav_home();
    hover_hair();
    auto settings = trainer.menu_settings();
    settings.live_hover_previews = false;
    trainer.set_menu_settings(settings);
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kOriginalAppearance && mock.outfits.empty());
    settings.live_hover_previews = true;
    trainer.set_menu_settings(settings);
    hover_hair();
    ui.nav_select();
    publish();
    trainer.on_script_tick(0.01);
    ui.set_open(false);
    publish();
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kHair && mock.outfits.empty());
    CHECK(trainer.build_page("veh_spawner").show_preview_status);
    CHECK(trainer.build_page("weap_cat_pistols").show_preview_status);
    CHECK(trainer.build_page("wardrobe_cat_31").show_preview_status);
    CHECK(trainer.build_page("wardrobe_cat_0").show_preview_status);
    for (const auto& [id, kind] : {
             std::pair{"veh_cat_super", HoverPreviewKind::Vehicle},
             std::pair{"weap_cat_pistols", HoverPreviewKind::Weapon},
             std::pair{"wardrobe_cat_31", HoverPreviewKind::Wardrobe},
             std::pair{"wardrobe_cat_0", HoverPreviewKind::Wardrobe}}) {
        const auto page = trainer.build_page(id);
        CHECK(std::ranges::any_of(page.rows, [kind](const MenuRow& row) {
            return row.hover_preview.kind == kind && row.hover_preview.hash != 0u &&
                   static_cast<bool>(row.on_activate);
        }));
    }

    const auto clear_sample = [&] {
        mock.calls.clear();
        for (int i = 0; i < 40; ++i) {
            trainer.on_script_tick(0.050);
        }
    };
    const auto assert_slow_samples = [&](bool expected) {
        for (const auto hash : {natives::hash::PATH_GET_STREET_NAME_AT_COORD,
                                natives::hash::PATH_IS_POINT_ON_ROAD,
                                natives::hash::PATH_GET_NTH_CLOSEST_NODE_ID_HDG,
                                natives::hash::GET_NUM_LAW_PURSUERS, natives::hash::GET_ATTRIBUTE_RANK}) {
            CHECK((mock.calls[hash] > 0) == expected);
        }
    };
    mock.cutscene = true;
    clear_sample();
    assert_slow_samples(false);
    mock.cutscene = false;
    mock.cutscene_query_available = false;
    clear_sample();
    assert_slow_samples(false);
    mock.cutscene_query_available = true;
    mock.switching = true;
    clear_sample();
    assert_slow_samples(false);
    mock.switching = false;
    mock.ped_exists = false;
    clear_sample();
    assert_slow_samples(false);
    mock.ped_exists = true;
    mock.calls.clear();
    trainer.on_script_tick(0.050);
    assert_slow_samples(true); // The refresh stays due throughout the transition.
    trainer.shutdown_restore();
    trainer.detach_host();
}

void test_settings_round_trip() {
    MenuSettingsStore store;
    for (bool enabled : {false, true}) {
        MenuProfileData profile{};
        profile.ui.live_hover_previews = enabled;
        store.set_data(profile);
        MenuProfileData loaded{};
        CHECK(MenuSettingsStore::parse_json(store.serialize_json(), loaded));
        CHECK(loaded.ui.live_hover_previews == enabled);
    }
    MenuProfileData legacy{};
    legacy.ui.live_hover_previews = false;
    CHECK(MenuSettingsStore::parse_json(R"({"ui":{"theme":1}})", legacy));
    CHECK(legacy.ui.live_hover_previews);
}

} // namespace

int run_hover_preview_tests() {
    test_entity_previews();
    test_wardrobe_previews();
    test_ui_and_hud_guard();
    test_settings_round_trip();
    return failures;
}
