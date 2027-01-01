#include "../src/hover_preview.hpp"
#include "../src/factory_versions.hpp"
#include "../src/menu_settings.hpp"
#include "../src/preset_capture_worker.hpp"
#include "../src/preset_preview_store.hpp"
#include "../src/studio_capture.hpp"
#include "../src/trainer.hpp"
#include "../src/vehicle_catalog.hpp"
#include "../src/weapon_catalog.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using namespace vise_menu;

int failures = 0;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); ++failures; \
} } while (false)

constexpr vise::NativeHandle kPed{10u, 20u};
constexpr vise::NativeHandle kOtherPed{11u, 21u};
constexpr vise::NativeHandle kGhost{30u, 40u};
constexpr uint32_t kHair = 0xDEABu;
constexpr uint32_t kClothing = 0x1234u;
constexpr uint32_t kOriginalAppearance = 7u;
constexpr HoverPreviewSelection kVehicle{{HoverPreviewKind::Vehicle, 0x12345678u}, 1u, 3};
constexpr HoverPreviewSelection kWeapon{{HoverPreviewKind::Weapon, kCoilShocker}, 2u, 3};
constexpr HoverPreviewSelection kHairRow{{HoverPreviewKind::Wardrobe, kHair}, 3u, 1};
constexpr HoverPreviewSelection kClothingRow{{HoverPreviewKind::Wardrobe, kClothing, 0x25u}, 3u, 2};

struct Mock {
    struct EntityRecord {
        vise::NativeHandle handle{};
        HoverPreviewTarget target{};
        bool visible = false;
        int32_t alpha = 255;
        bool frozen = false;
        bool collision_enabled = true;
        bool invincible = false;
        bool gravity = true;
        int32_t doors_locked = 0;
        float heading = 0.0f;
        vise::Vec3 pos{};
        bool coords_synced = false;
        std::vector<uint32_t> applied_presets;
        std::unordered_set<uint64_t> no_collision_peers;
    };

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
    bool entity_visible = false;
    int32_t entity_alpha = 255;
    bool fail_apply_preset = false;
    bool restore_allowed = true;
    bool force_apply = true;
    int transient_failures_left = 0;
    int submissions = 0;
    int appearance_allocations = 0;
    uint32_t next_collection = 0u; // Collection 0 is valid.
    uint32_t appearance = kOriginalAppearance;
    uint64_t last_requested_model = 0u;
    uint64_t next_entity_lo = kGhost.lo;
    uint64_t next_task_id = 1u;
    bool manual_task_completion = false;
    bool pin_mock_tasks = false;
    float heading = 0.0f;
    float submitted_heading = 0.0f;
    vise::Vec3 spawn_pos{};
    HoverPreviewTarget submitted{};
    VehiclePreviewCreatePlan last_vehicle_plan{};
    vise::NativeCall last_vehicle_task_call{};
    std::vector<uint32_t> applied_presets;
    std::unordered_map<uint32_t, uint32_t> outfits;
    std::unordered_map<uint64_t, int> calls;
    std::unordered_map<uint64_t, EntityRecord> entities;
    std::unordered_map<uint64_t, HoverPreviewTarget> pending_task_targets;
    std::unordered_map<uint64_t, vise::Vec3> pending_task_pos;
    std::unordered_set<uint64_t> ready_task_ids;
    std::vector<uint32_t> preloaded_order;
    std::unordered_set<uint32_t> live_preloaded;
    std::size_t max_live_preloaded = 0u;
    bool fail_right_ground_probe = false;
    bool provide_model_dimensions = false;
    bool screen_proj_occlude_ped = false;
    bool cam_exists = false;
    bool script_cams_active = false;
    bool focus_locked = false;
    bool clock_paused = false;
    int32_t clock_h = 22;
    int32_t clock_m = 15;
    uint32_t weather_prev = 0x54A69840u; // RAIN
    uint32_t weather_next = 0x54A69840u;
    float weather_blend = 0.25f;
    bool weather_frozen = false;
    float wetness_override = -1.0f;
    bool hud_enabled = true;
    bool ped_visible = true;
    int32_t ped_alpha = 255;
    int32_t next_cam_handle = 100;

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

    std::size_t visible_count() const noexcept {
        std::size_t count = 0u;
        for (const auto& [id, rec] : entities) {
            (void)id;
            if (rec.visible && rec.alpha > 0) {
                ++count;
            }
        }
        return count;
    }

    const EntityRecord* find_visible_entity() const noexcept {
        for (const auto& [id, rec] : entities) {
            (void)id;
            if (rec.visible && rec.alpha > 0) {
                return &rec;
            }
        }
        return nullptr;
    }

    const EntityRecord* find_hidden_entity() const noexcept {
        for (const auto& [id, rec] : entities) {
            (void)id;
            if (!rec.visible) {
                return &rec;
            }
        }
        return nullptr;
    }

    void sync_compat_fields() noexcept {
        entity_exists = !entities.empty();
        entity_visible = false;
        for (const auto& [id, rec] : entities) {
            (void)id;
            if (rec.visible) {
                entity_visible = true;
                entity_alpha = rec.alpha;
                heading = rec.heading;
                return;
            }
        }
        if (!entities.empty()) {
            entity_alpha = entities.begin()->second.alpha;
            heading = entities.begin()->second.heading;
        }
    }

    static vise_status_t VISE_CALL invoke(void* user, uint64_t hash, vise_native_ctx_v1* ctx) {
        auto& m = *static_cast<Mock*>(user);
        ++m.calls[hash];
        ctx->return_count = 1u;
        ctx->returns[0] = 0u;
        const uint64_t first64 = ctx->args[0];
        const auto first = static_cast<uint32_t>(first64);
        switch (hash) {
        case natives::hash::GET_PLAYER_PED:
        case natives::hash::PLAYER_PED_ID:
            ctx->return_count = 2u;
            ctx->returns[0] = kPed.lo;
            ctx->returns[1] = kPed.hi;
            break;
        case natives::hash::DOES_ENTITY_EXIST:
            ctx->returns[0] = first64 == kPed.lo ? m.ped_exists : (m.entities.count(first64) > 0u);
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
        case natives::hash::IS_WEAPON_VALID:
        case natives::hash::IS_MOD_INSTALLED_ON_VEHICLE: ctx->returns[0] = 1u; break;
        case natives::hash::REQUEST_MODEL: m.last_requested_model = ctx->args[0]; break;
        case natives::hash::HAS_MODEL_LOADED: ctx->returns[0] = m.model_loaded; break;
        case kNativePreloadModItemAsset: {
            CHECK(ctx->arg_count == 1u && first != 0u);
            CHECK(m.live_preloaded.insert(first).second);
            m.preloaded_order.push_back(first);
            m.max_live_preloaded = std::max(m.max_live_preloaded, m.live_preloaded.size());
            break;
        }
        case kNativeReleaseItemAsset: {
            CHECK(ctx->arg_count == 1u && first != 0u);
            CHECK(m.live_preloaded.erase(first) == 1u);
            break;
        }
        case natives::hash::PERSCHAR_GET_INDEX_FROM_PED:
            ctx->return_count = 2u;
            ctx->returns[0] = 50u;
            ctx->returns[1] = 60u;
            break;
        case natives::hash::PERSCHAR_GET_INFO_HASH: ctx->returns[0] = scarlett::kPersCharJason; break;
        case natives::hash::GET_MODEL_DIMENSIONS:
            if (m.provide_model_dimensions) {
                auto* min_out = reinterpret_cast<natives::AlignedVec3*>(ctx->args[1]);
                auto* max_out = reinterpret_cast<natives::AlignedVec3*>(ctx->args[2]);
                if (min_out) { min_out->x = -1.05f; min_out->y = -2.30f; min_out->z = -0.55f; }
                if (max_out) { max_out->x =  1.05f; max_out->y =  2.30f; max_out->z =  0.95f; }
            }
            break;
        case natives::hash::GET_GROUND_Z_AND_NORMAL: {
            const float px = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[0] & 0xFFFFFFFFu));
            *reinterpret_cast<float*>(ctx->args[2]) = -0.5f;
            const bool allow = m.ground_found && !(m.fail_right_ground_probe && px > 0.5f);
            ctx->returns[0] = allow;
            break;
        }
        case natives::hash::GET_SCREEN_COORD_FROM_WORLD_COORD: {
            const float wx = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[0] & 0xFFFFFFFFu));
            const float wy = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[0] >> 32u));
            const float wz = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[1] & 0xFFFFFFFFu));
            // Simple pinhole projection looking down +Y from (0,-4,1.2):
            // right-offset car around x~1.35..2.0 projects to sx~0.60..0.75; ped at (0,0) projects to sx~0.50
            // unless screen_proj_occlude_ped places ped over the car center.
            float sx = 0.50f + wx * 0.08f;
            float sy = 0.55f - (wz - 0.5f) * 0.09f;
            if (m.screen_proj_occlude_ped && std::fabs(wx) < 0.01f && std::fabs(wy) < 0.01f) {
                sx = 0.62f;
                sy = 0.55f;
            }
            *reinterpret_cast<uint64_t*>(ctx->args[2]) = static_cast<uint64_t>(std::bit_cast<uint32_t>(sx));
            *reinterpret_cast<uint64_t*>(ctx->args[3]) = static_cast<uint64_t>(std::bit_cast<uint32_t>(sy));
            ctx->returns[0] = 1u;
            break;
        }
        case natives::hash::CREATE_CAMERA_WITH_PARAMS:
        case natives::hash::CREATE_CAMERA:
            m.cam_exists = true;
            ctx->returns[0] = static_cast<uint64_t>(m.next_cam_handle++);
            break;
        case natives::hash::DOES_CAM_EXIST:
            ctx->returns[0] = m.cam_exists ? 1u : 0u;
            break;
        case natives::hash::DESTROY_CAM:
            m.cam_exists = false;
            break;
        case natives::hash::RENDER_SCRIPT_CAMS:
            m.script_cams_active = (ctx->args[0] != 0u);
            break;
        case natives::hash::SET_HUD_ENABLED:
            m.hud_enabled = (ctx->args[0] != 0u);
            break;
        case natives::hash::SET_FOCUS_POS_AND_VEL:
            m.focus_locked = true;
            break;
        case natives::hash::CLEAR_FOCUS:
            m.focus_locked = false;
            break;
        case natives::hash::GET_CLOCK_HOURS:
            ctx->returns[0] = static_cast<uint64_t>(m.clock_h);
            break;
        case natives::hash::GET_CLOCK_MINUTES:
            ctx->returns[0] = static_cast<uint64_t>(m.clock_m);
            break;
        case natives::hash::SET_CLOCK_TIME:
            m.clock_h = static_cast<int32_t>(ctx->args[0]);
            m.clock_m = static_cast<int32_t>(ctx->args[1]);
            break;
        case natives::hash::PAUSE_CLOCK:
            m.clock_paused = (ctx->args[0] != 0u);
            break;
        case natives::hash::GET_CURR_WEATHER_STATE:
            if (auto* p = reinterpret_cast<uint32_t*>(ctx->args[0])) *p = m.weather_prev;
            if (auto* n = reinterpret_cast<uint32_t*>(ctx->args[1])) *n = m.weather_next;
            if (auto* b = reinterpret_cast<float*>(ctx->args[2])) *b = m.weather_blend;
            break;
        case natives::hash::SET_CURR_WEATHER_STATE:
            m.weather_prev = static_cast<uint32_t>(ctx->args[0]);
            m.weather_next = static_cast<uint32_t>(ctx->args[1]);
            m.weather_blend = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[2]));
            m.weather_frozen = (ctx->args[3] != 0u);
            break;
        case natives::hash::GET_WEATHER_TYPE_FROZEN:
            ctx->returns[0] = m.weather_frozen ? 1u : 0u;
            break;
        case natives::hash::SET_WEATHER_TYPE_FROZEN:
            m.weather_frozen = (ctx->args[0] != 0u);
            break;
        case natives::hash::SET_WETNESS_OVERRIDE:
            m.wetness_override = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[0]));
            break;
        case natives::hash::CLEAR_WETNESS_OVERRIDE:
            m.wetness_override = -1.0f;
            break;
        case natives::hash::RESET_ENTITY_ALPHA:
            if (first64 == kPed.lo) {
                m.ped_alpha = 255;
            }
            break;
        case natives::hash::DRAW_LIGHT_WITH_RANGE:
        case natives::hash::SET_CAM_COORD:
        case natives::hash::SET_CAM_ROT:
        case natives::hash::SET_CAM_FOV:
        case natives::hash::SET_CAM_NEAR_CLIP:
        case natives::hash::SET_CAM_MOTION_BLUR_STRENGTH:
        case natives::hash::SET_CAM_ACTIVE:
            break;
        case natives::hash::FREEZE_ENTITY_POSITION:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.frozen = ctx->args[2] != 0u;
            }
            break;
        case natives::hash::SET_ENTITY_COLLISION:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.collision_enabled = ctx->args[2] != 0u;
            }
            break;
        case natives::hash::SET_ENTITY_NO_COLLISION_ENTITY:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.no_collision_peers.insert(ctx->args[2]);
            }
            break;
        case natives::hash::SET_ENTITY_INVINCIBLE:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.invincible = ctx->args[2] != 0u;
            }
            break;
        case natives::hash::SET_VEHICLE_GRAVITY:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.gravity = ctx->args[2] != 0u;
            }
            break;
        case natives::hash::SET_VEHICLE_DOORS_LOCKED:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.doors_locked = static_cast<int32_t>(ctx->args[2]);
            }
            break;
        case natives::hash::SET_ENTITY_COORDS_NO_OFFSET:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.pos.x = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[2] & 0xFFFFFFFFu));
                it->second.pos.y = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[2] >> 32u));
                it->second.pos.z = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[3] & 0xFFFFFFFFu));
                it->second.coords_synced = true;
            }
            break;
        case natives::hash::SET_ENTITY_HEADING:
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.heading = std::bit_cast<float>(static_cast<uint32_t>(ctx->args[2]));
                m.heading = it->second.heading;
            }
            break;
        case natives::hash::SET_ENTITY_ALPHA: {
            const auto alpha = static_cast<int32_t>(ctx->args[2]);
            CHECK(ctx->arg_count == 4u && (alpha == 0 || alpha == 200 || alpha == 255));
            if (first64 == kPed.lo) {
                m.ped_alpha = alpha;
            } else if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.alpha = alpha;
                m.entity_alpha = alpha;
            }
            break;
        }
        case natives::hash::SET_ENTITY_VISIBLE:
            if (first64 == kPed.lo) {
                m.ped_visible = ctx->args[2] != 0u;
            } else if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.visible = ctx->args[2] != 0u;
                m.sync_compat_fields();
            }
            break;
        case natives::hash::APPLY_VEHICLE_PRESET_BY_HASH:
            if (m.fail_apply_preset) {
                return VISE_ERR_UNAVAILABLE;
            }
            CHECK(ctx->arg_count == 3u && m.entities.count(first64) == 1u);
            m.applied_presets.push_back(static_cast<uint32_t>(ctx->args[2]));
            if (auto it = m.entities.find(first64); it != m.entities.end()) {
                it->second.applied_presets.push_back(static_cast<uint32_t>(ctx->args[2]));
            }
            break;
        case natives::hash::DELETE_ENTITY:
        case natives::hash::DELETE_VEHICLE: {
            CHECK(ctx->arg_count == 1u && (ctx->args[0] & 15u) == 0u);
            auto* handle = reinterpret_cast<natives::AlignedHandle*>(ctx->args[0]);
            CHECK(m.entities.erase(handle->lo) == 1u);
            m.sync_compat_fields();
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
            if (m.force_apply && (m.restore_allowed || m.outfits.at(first) != kOriginalAppearance)) {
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
                       float heading, scarlett::AsyncEntityTask& task, bool& transient_retry) noexcept {
        ++current->submissions;
        if (current->transient_failures_left > 0) {
            --current->transient_failures_left;
            transient_retry = true;
            return false;
        }
        transient_retry = false;
        current->submitted = target;
        current->spawn_pos = pos;
        current->submitted_heading = heading;
        if (target.kind == HoverPreviewKind::Vehicle) {
            const auto plan = plan_vehicle_preview_create(target);
            current->last_vehicle_plan = plan;
            current->last_vehicle_task_call = scarlett::make_vehicle_create_task_call(
                plan.create_key, pos, heading, 42u, plan.preset_hash_mode);
        }
        const uint64_t task_id = current->next_task_id++;
        task = {};
        task.active = true;
        task.holder[0] = task_id;
        task.strong_handle = current->pin_mock_tasks ? static_cast<uint32_t>(task_id) : 0u;
        current->pending_task_targets[task_id] = target;
        current->pending_task_pos[task_id] = pos;
        return true;
    }

    static int poll(scarlett::AsyncEntityTask& task, vise::NativeHandle& out, bool& refused) noexcept {
        const uint64_t task_id = task.holder[0];
        const bool ready_now = current->manual_task_completion
            ? (current->ready_task_ids.erase(task_id) > 0u)
            : current->result_ready;
        if (!ready_now) {
            return 0;
        }
        task.active = false;
        task.strong_handle = 0u;
        const auto target_it = current->pending_task_targets.find(task_id);
        const HoverPreviewTarget target =
            target_it != current->pending_task_targets.end() ? target_it->second : current->submitted;
        const auto pos_it = current->pending_task_pos.find(task_id);
        const vise::Vec3 pos =
            pos_it != current->pending_task_pos.end() ? pos_it->second : current->spawn_pos;
        current->pending_task_targets.erase(task_id);
        current->pending_task_pos.erase(task_id);
        refused = current->result_refused;
        if (refused) {
            return -1;
        }
        const vise::NativeHandle handle{current->next_entity_lo++, kGhost.hi};
        EntityRecord rec{};
        rec.handle = handle;
        rec.target = target;
        rec.pos = pos;
        rec.heading = current->submitted_heading;
        current->entities.emplace(handle.lo, std::move(rec));
        current->sync_compat_fields();
        out = handle;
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

    // Transient script-token misses before the first manual vehicle spawn retry cleanly across ticks.
    mock.ground_found = true;
    mock.result_refused = false;
    mock.result_ready = true;
    mock.transient_failures_left = 2;
    auto retry_car = kVehicle;
    retry_car.row = 9;
    retry_car.target.hash = 0xCAFEBABEu;
    preview.select(inv, retry_car);
    tick(0.0);
    tick(0.221);
    tick(0.016); // attempt 1: transient token miss -> enters Phase::Submitting
    tick(0.016); // attempt 2: transient token miss -> stays in Phase::Submitting
    CHECK(mock.submissions == 7 && !mock.entity_exists);
    tick(0.016); // attempt 3: succeeds -> Creating
    tick(0.016); // poll completes -> Visible
    CHECK(mock.submissions == 8 && mock.entity_exists && mock.submitted == retry_car.target);
    preview.select(inv, {});
    preview.select(inv, kWeapon);
    tick(0.0);
    tick(0.181);
    tick(0.010);
    CHECK(mock.entity_exists);
    preview.select(inv, {});
    CHECK(!mock.entity_exists);
    for (int i = 0; i < 60; ++i) {
        preview.select(inv, {});
        tick(0.250);
    }
    CHECK(mock.submissions == 9);

    preview.shutdown(inv);

    // Persistent transient failures must keep retry elapsed_ across retries and hit the 3.0s deadline.
    {
        Mock m2;
        m2.model_loaded = true;
        m2.ground_found = true;
        m2.transient_failures_left = 1000;
        natives::Invoker inv2;
        inv2.bind(&m2.host);
        HoverPreview p2({&Mock::submit, &Mock::poll});
        auto timeout_car = kVehicle;
        timeout_car.row = 10;
        timeout_car.target.hash = 0xDEADBEEFu;
        p2.select(inv2, timeout_car);
        p2.tick(inv2, kPed, 0.0, false);
        p2.tick(inv2, kPed, 0.221, false);
        for (int i = 0; i < 40; ++i) {
            p2.tick(inv2, kPed, 0.100, false); // 4.0s total > 3.0s kSubmitRetryTimeout
        }
        const int subs_at_stop = m2.submissions;
        CHECK(subs_at_stop >= 2 && subs_at_stop <= 33);
        p2.tick(inv2, kPed, 0.500, false);
        CHECK(m2.submissions == subs_at_stop && !m2.entity_exists);
        p2.shutdown(inv2);
    }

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
    CHECK(mock.appearance == kHair && mock.outfits.size() == 2u);
    preview.select(inv, kClothingRow);
    CHECK(mock.appearance == kOriginalAppearance && mock.outfits.size() == 2u);
    tick(0.0);
    tick(0.151);
    CHECK(mock.appearance == kClothing && mock.appearance_allocations == 3);
    preview.activate(inv, HoverPreviewKind::Wardrobe, kPed, kClothingRow.target);
    preview.select(inv, {});
    CHECK(mock.appearance == kClothing);
    CHECK(mock.outfits.count(0u) == 0u);

    preview.select(inv, kHairRow);
    tick(0.0);
    tick(0.151);
    const auto removes_before_exit = mock.calls[natives::hash::REMOVE_OUTFIT_KIT_FROM_PED];
    const auto applies_before_exit = mock.calls[natives::hash::FORCE_APPLY_OUTFIT_AND_OV_FROM_COLL];
    preview.select(inv, {});
    CHECK(mock.appearance == kClothing);
    CHECK(mock.calls[natives::hash::REMOVE_OUTFIT_KIT_FROM_PED] == removes_before_exit + 1);
    CHECK(mock.calls[natives::hash::FORCE_APPLY_OUTFIT_AND_OV_FROM_COLL] == applies_before_exit + 1);
    CHECK(preview.debug_state().restore_reapply_pending);
    CHECK(preview.debug_state().strip_count >= 1u);
    CHECK(!mock.outfits.empty());
    tick(0.40);
    CHECK(!preview.debug_state().restore_reapply_pending);
    CHECK(preview.debug_state().reapply_count >= 1u);
    CHECK(mock.calls[natives::hash::REMOVE_OUTFIT_KIT_FROM_PED] == removes_before_exit + 2);
    CHECK(mock.calls[natives::hash::FORCE_APPLY_OUTFIT_AND_OV_FROM_COLL] == applies_before_exit + 2);
    CHECK(!mock.outfits.empty());
    tick(0.60);
    CHECK(!mock.outfits.empty());
    tick(1.0);
    CHECK(mock.outfits.empty());

    preview.select(inv, kHairRow);
    tick(0.0);
    tick(0.151);
    mock.cutscene = true;
    tick(0.250);
    CHECK(mock.appearance == kClothing);
    CHECK(!mock.outfits.empty());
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
    const auto held_during_failed_restore = mock.outfits.size();
    preview.select(inv, kClothingRow);
    tick(0.250);
    CHECK(mock.appearance == kHair && mock.outfits.size() == held_during_failed_restore);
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
    CHECK(mock.appearance == kOriginalAppearance);
    CHECK(!mock.outfits.empty());
    ui.nav_select();
    hover_hair();
    ui.set_open(false);
    publish();
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kOriginalAppearance);
    CHECK(!mock.outfits.empty());
    ui.set_open(true);
    ui.nav_home();
    hover_hair();
    auto settings = trainer.menu_settings();
    settings.live_hover_previews = false;
    trainer.set_menu_settings(settings);
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kOriginalAppearance);
    CHECK(!mock.outfits.empty());
    settings.live_hover_previews = true;
    trainer.set_menu_settings(settings);
    hover_hair();
    ui.nav_select();
    publish();
    const auto releases_before_commit = mock.calls[natives::hash::RELEASE_OUTFIT_COLLECTION];
    trainer.on_script_tick(0.01);
    ui.set_open(false);
    publish();
    trainer.on_script_tick(0.01);
    CHECK(mock.appearance == kHair);
    CHECK(mock.calls[natives::hash::RELEASE_OUTFIT_COLLECTION] > releases_before_commit);
    CHECK(!mock.outfits.empty());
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
            const bool actionable = static_cast<bool>(row.on_activate) ||
                                    (row.kind == RowKind::Submenu && !row.target_menu.empty());
            return row.hover_preview.kind == kind && row.hover_preview.hash != 0u && actionable;
        }));
    }
    const auto emerus_versions = trainer.build_page("veh_versions_emerus");
    CHECK(emerus_versions.show_preview_status);
    CHECK(emerus_versions.rows.size() >= 3u);
    if (emerus_versions.rows.size() >= 3u) {
        CHECK(emerus_versions.rows[0].hover_preview.kind == HoverPreviewKind::Vehicle);
        CHECK(emerus_versions.rows[0].hover_preview.hash != 0u);
        CHECK(emerus_versions.rows[0].hover_preview.variant == 0u);
        CHECK(static_cast<bool>(emerus_versions.rows[0].on_activate));
        CHECK(emerus_versions.rows[1].id == "veh_versions_emerus/studio_capture");
        for (std::size_t i = 2u; i < emerus_versions.rows.size(); ++i) {
            CHECK(emerus_versions.rows[i].hover_preview.kind == HoverPreviewKind::Vehicle);
            CHECK(emerus_versions.rows[i].hover_preview.hash ==
                  emerus_versions.rows[0].hover_preview.hash);
            CHECK(emerus_versions.rows[i].hover_preview.variant != 0u);
            CHECK(static_cast<bool>(emerus_versions.rows[i].on_activate));
        }
    }

    const auto clear_sample = [&] {
        mock.calls.clear();
        for (int i = 0; i < 40; ++i) {
            trainer.on_script_tick(0.050);
        }
    };
    const auto assert_hashes = [&](bool expected, std::initializer_list<uint64_t> hashes) {
        for (const auto hash : hashes) {
            CHECK((mock.calls[hash] > 0) == expected);
        }
    };
    const auto path_hashes = {natives::hash::PATH_GET_STREET_NAME_AT_COORD,
                              natives::hash::PATH_IS_POINT_ON_ROAD,
                              natives::hash::PATH_GET_NTH_CLOSEST_NODE_ID_HDG};
    const auto gameplay_hashes = {natives::hash::GET_NUM_LAW_PURSUERS,
                                  natives::hash::GET_ATTRIBUTE_RANK};
    const auto assert_slow_samples = [&](bool expected) {
        assert_hashes(expected, path_hashes);
        assert_hashes(expected, gameplay_hashes);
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
    // Closed menu with no HUD panels skips road, law-pursuer, and core-stat native polling.
    assert_hashes(false, path_hashes);
    assert_hashes(false, gameplay_hashes);
    ui.set_open(true);
    publish();
    mock.calls.clear();
    trainer.on_script_tick(0.050);
    assert_hashes(true, path_hashes);
    assert_hashes(true, gameplay_hashes);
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

void test_deferred_outfit_collection_release() {
    const auto release_calls = [](const Mock& mock) {
        const auto it = mock.calls.find(natives::hash::RELEASE_OUTFIT_COLLECTION);
        return it == mock.calls.end() ? 0 : it->second;
    };
    const auto apply_calls = [](const Mock& mock) {
        const auto it = mock.calls.find(natives::hash::FORCE_APPLY_OUTFIT_AND_OV_FROM_COLL);
        return it == mock.calls.end() ? 0 : it->second;
    };

    {
        Mock mock;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick = [&](double dt, bool blocked = false, vise::NativeHandle ped = kPed) {
            preview.tick(inv, ped, dt, blocked);
        };
        preview.select(inv, kClothingRow);
        tick(0.0);
        tick(0.151);
        CHECK(mock.appearance != kOriginalAppearance);
        CHECK(apply_calls(mock) >= 1);
        const int releases = release_calls(mock);
        const auto held = mock.outfits.size();
        preview.select(inv, {});
        CHECK(mock.appearance == kOriginalAppearance);
        CHECK(release_calls(mock) == releases);
        CHECK(mock.outfits.size() == held);
        tick(1.0, true);
        CHECK(release_calls(mock) == releases && mock.outfits.size() == held);
        tick(0.0, true);
        tick(-1.0, true);
        tick(std::numeric_limits<double>::quiet_NaN(), true);
        CHECK(release_calls(mock) == releases && !mock.outfits.empty());
        tick(1.0, true, kOtherPed);
        CHECK(release_calls(mock) > releases && mock.outfits.empty());
    }

    {
        Mock mock;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        preview.select(inv, kClothingRow);
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.151, false);
        CHECK(!mock.outfits.empty());
        preview.select(inv, {});
        CHECK(!mock.outfits.empty());
        preview.shutdown(inv);
        CHECK(mock.outfits.empty());
        CHECK(mock.appearance == kOriginalAppearance);
    }

    {
        Mock mock;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        preview.select(inv, kClothingRow);
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.151, false);
        CHECK(mock.outfits.count(0u) == 1u);
        const int releases = release_calls(mock);
        preview.activate(inv, HoverPreviewKind::Wardrobe, kPed, kClothingRow.target);
        CHECK(mock.appearance != kOriginalAppearance);
        CHECK(mock.outfits.count(0u) == 0u);
        CHECK(release_calls(mock) == releases + 1);
        CHECK(mock.outfits.count(1u) == 1u);
    }

    {
        Mock mock;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        preview.select(inv, kClothingRow);
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.151, false);
        CHECK(mock.outfits.size() == 2u);
        CHECK(release_calls(mock) == 0);
        preview.tick(inv, kPed, 1.0, false);
        CHECK(mock.outfits.size() == 2u);
        preview.tick(inv, kPed, 1.0, false);
        CHECK(mock.outfits.size() == 1u && mock.outfits.count(0u) == 1u);
    }

    {
        Mock mock;
        mock.force_apply = false;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        preview.select(inv, kClothingRow);
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.151, false);
        CHECK(mock.appearance == kOriginalAppearance);
        CHECK(mock.outfits.size() == 1u);
        CHECK(release_calls(mock) == 1);
        CHECK(mock.outfits.count(1u) == 0u);
    }

    {
        Mock mock;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };
        for (int i = 0; i < 20; ++i) {
            auto row = kClothingRow;
            row.row = i;
            preview.select(inv, row);
            tick(0.0);
            tick(0.160);
            preview.select(inv, {});
        }
        CHECK(mock.appearance_allocations > 8);
        CHECK(mock.outfits.size() <= 8u);
        CHECK(!mock.outfits.empty());
        preview.shutdown(inv);
        CHECK(mock.outfits.empty());
    }
}

void test_vehicle_preset_previews() {
    const auto* emerus_model = factory::find_model("emerus");
    const auto* emerus_entry = find_catalog_vehicle_by_model("emerus");
    CHECK(emerus_model != nullptr && emerus_model->count >= 2u && emerus_entry != nullptr);
    if (emerus_model == nullptr || emerus_model->count < 2u || emerus_entry == nullptr) {
        return;
    }
    const uint64_t emerus_hash = emerus_entry->expected_mm3_lo64;
    uint32_t own_preset_a = 0u;
    uint32_t own_preset_b = 0u;
    for (std::size_t i = emerus_model->first; i < emerus_model->first + emerus_model->count; ++i) {
        const uint32_t p = factory::versions[i].preset;
        if (!factory::is_other_kit_preset(p)) {
            if (own_preset_a == 0u) {
                own_preset_a = p;
            } else if (own_preset_b == 0u) {
                own_preset_b = p;
                break;
            }
        }
    }
    CHECK(own_preset_a != 0u && own_preset_b != 0u);

    uint64_t other_kit_model_hash = 0u;
    uint32_t other_kit_preset = 0u;
    for (const auto& m : factory::models) {
        const auto* cat = find_catalog_vehicle_by_model(m.model);
        if (cat == nullptr) {
            continue;
        }
        for (std::size_t i = m.first; i < m.first + m.count; ++i) {
            if (factory::versions[i].is_other_kit()) {
                other_kit_model_hash = cat->expected_mm3_lo64;
                other_kit_preset = factory::versions[i].preset;
                break;
            }
        }
        if (other_kit_preset != 0u) {
            break;
        }
    }
    CHECK(other_kit_preset != 0u && other_kit_model_hash != 0u);
    CHECK(factory::is_other_kit_preset(other_kit_preset));

    // (a) Own-kit preset hover: 4-tick SettlingPreset (hidden) -> APPLY_VEHICLE_PRESET_BY_HASH -> Visible.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };

        const HoverPreviewSelection own_sel{
            {HoverPreviewKind::Vehicle, emerus_hash, own_preset_a}, 10u, 1};
        CHECK(own_sel.target.vehicle_preset() == own_preset_a);
        preview.select(inv, own_sel);
        tick(0.0);
        tick(0.221); // Debounce -> LoadingModel
        tick(0.016); // LoadingModel -> Creating
        CHECK(mock.submissions == 1);
        CHECK(!mock.last_vehicle_plan.preset_hash_mode);
        CHECK(mock.last_vehicle_plan.post_spawn_apply_preset);
        CHECK(mock.last_vehicle_task_call.ctx.args[0] == emerus_hash);
        CHECK(mock.last_vehicle_task_call.ctx.args[8] == 0u);

        tick(0.100); // Creation completes -> enters SettlingPreset (hidden, alpha=0)
        CHECK(std::string_view(preview.debug_state().phase) == "settling_preset");
        CHECK(mock.entity_exists && !mock.entity_visible && mock.entity_alpha == 0);
        CHECK(mock.applied_presets.empty());

        // Ticks 1..3 of the 4-tick modkit settle window keep the entity hidden.
        for (int i = 0; i < 3; ++i) {
            tick(0.100);
            CHECK(std::string_view(preview.debug_state().phase) == "settling_preset");
            CHECK(!mock.entity_visible && mock.entity_alpha == 0 && mock.applied_presets.empty());
        }

        // Tick 4 applies the own-kit preset, updates turntable heading, sets alpha=200 & visible=true.
        tick(0.100);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.entity_visible && mock.entity_alpha == 200);
        CHECK(mock.applied_presets.size() == 1u && mock.applied_presets[0] == own_preset_a);
        // 5 ticks of 0.100s at 25 deg/s = 12.5 deg of continuous rotation during settle.
        CHECK(std::fabs(mock.heading - 12.5f * std::numbers::pi_v<float> / 180.0f) < 0.001f);

        // Verify failed preset switch (double-buffered fresh vehicle) deletes BOTH preview & staging
        // vehicles cleanly and releases model & preloads.
        mock.fail_apply_preset = true;
        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, own_preset_b}, 10u, 2});
        tick(0.0);
        tick(0.055); // debounce elapses -> submits fresh base vehicle on warm model
        for (int i = 0; i < 5; ++i) {
            tick(0.016); // create + 4 settle ticks -> APPLY_VEHICLE_PRESET_BY_HASH fails
        }
        CHECK(std::string_view(preview.debug_state().phase) == "finished");
        CHECK(!mock.entity_exists && mock.entities.empty());
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 1);
        CHECK(mock.live_preloaded.empty());
        // Additional ticks in Finished must not re-preload presets.
        tick(0.016);
        CHECK(mock.live_preloaded.empty());
    }

    // (a2) Fresh own-kit preset failure during SettlingPreset cleans up entity and releases model.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        mock.fail_apply_preset = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };

        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, own_preset_b}, 10u, 2});
        tick(0.0);
        tick(0.221); // debounce -> requests model
        tick(0.016); // submits task
        tick(0.016); // creation completes -> enters SettlingPreset
        CHECK(std::string_view(preview.debug_state().phase) == "settling_preset");
        CHECK(mock.entity_exists && !mock.entity_visible);
        for (int i = 0; i < 4; ++i) {
            tick(0.016);
        }
        CHECK(std::string_view(preview.debug_state().phase) == "finished");
        CHECK(!mock.entity_exists);
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 1);
    }

    // (a3) After a model-load timeout enters Finished, moving to a changed selection
    // (different page/row) with the same target restarts debouncing instead of staying stuck.
    {
        Mock mock;
        mock.model_loaded = false;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };

        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, 0u}, 10u, 0});
        tick(0.0);
        tick(0.221); // LoadingModel
        tick(8.1);   // timeout -> Finished
        CHECK(std::string_view(preview.debug_state().phase) == "finished");

        mock.model_loaded = true;
        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, 0u}, 11u, 0});
        CHECK(std::string_view(preview.debug_state().phase) == "debounce");
    }

    // (b) Other-kit preset hover: streams base 64-bit model, submits preset_hash_mode=true
    // (cell 0 = preset hash, cell 8 = 0x0001000000000000ull), direct Creating -> Visible with 0 settle ticks.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };

        preview.select(
            inv, {{HoverPreviewKind::Vehicle, other_kit_model_hash, other_kit_preset}, 11u, 1});
        tick(0.0);
        tick(0.221); // requests base 64-bit model hash
        CHECK(mock.calls[natives::hash::REQUEST_MODEL] == 1);
        CHECK(mock.last_requested_model == other_kit_model_hash);
        tick(0.016); // submits native preset-create task
        CHECK(mock.submissions == 1);
        CHECK(mock.last_vehicle_plan.preset_hash_mode);
        CHECK(!mock.last_vehicle_plan.post_spawn_apply_preset);
        CHECK(mock.last_vehicle_task_call.ctx.args[0] == static_cast<uint64_t>(other_kit_preset));
        CHECK(mock.last_vehicle_task_call.ctx.args[8] == 0x0001000000000000ull);

        tick(0.100); // direct Creating -> Visible on the very next tick, zero post-spawn preset native
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.entity_exists && mock.entity_visible);
        CHECK(mock.applied_presets.empty());
        CHECK(mock.calls[natives::hash::APPLY_VEHICLE_PRESET_BY_HASH] == 0);
        CHECK(mock.calls[natives::hash::SET_ENTITY_ALPHA] == 1);
        preview.shutdown(inv);
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 1);
    }

    // (c) Same-model preset switch & (d) Submenu-to-stock seamless no-despawn navigation.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick = [&](double dt) { preview.tick(inv, kPed, dt, false); };

        // Hover Emerus submenu row in veh_cat_super ({Vehicle, emerus_hash, 0u}, page 1, row 4).
        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, 0u}, 1u, 4});
        tick(0.0);
        tick(0.221);
        tick(0.016);
        tick(0.200); // Visible + rotates 5 deg
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.submissions == 1 && mock.calls[natives::hash::REQUEST_MODEL] == 1);
        const float heading_on_category_row = mock.heading;
        CHECK(heading_on_category_row > 0.05f);

        // (d) Enter veh_versions_emerus -> Row 0 Stock ({Vehicle, emerus_hash, 0u}, page 2, row 0).
        // Identical HoverPreviewTarget must NOT despawn or re-submit!
        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, 0u}, 2u, 0});
        CHECK(mock.entity_exists && mock.calls[natives::hash::DELETE_VEHICLE] == 0);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        tick(0.200); // keeps rotating seamlessly (+5 deg)
        CHECK(mock.submissions == 1 && mock.calls[natives::hash::DELETE_VEHICLE] == 0);
        const float preserved_heading = mock.heading;
        CHECK(preserved_heading > heading_on_category_row);

        // (c) Scroll down to Preset A on the same model:
        // - Reuses the live preview vehicle IN-PLACE (0 DELETE_VEHICLE, 0 new submissions, 0 flicker);
        // - Keeps base model pinned and turntable rotating smoothly;
        // - Applies Preset A after kInPlacePresetDebounce (0.050s).
        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, own_preset_a}, 2u, 1});
        CHECK(mock.entity_exists && mock.calls[natives::hash::DELETE_VEHICLE] == 0);
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 0);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        tick(0.030);
        CHECK(mock.applied_presets.empty()); // still within 0.050s in-place debounce
        tick(0.025); // 0.055s >= kInPlacePresetDebounce -> applied in-place
        CHECK(mock.submissions == 1 && mock.calls[natives::hash::DELETE_VEHICLE] == 0);
        CHECK(mock.applied_presets.size() == 1u && mock.applied_presets[0] == own_preset_a);
        CHECK(mock.heading > preserved_heading);

        // Scroll to Preset B on the same model -> double-buffered fresh clean vehicle swap
        // (NEVER calls default_preset + Preset B on the same vehicle, preventing RAGE9 livery/kit loss!):
        // Preset A stays visible & rotating during debounce, creation, and 4-tick settle, then swaps atomically.
        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, own_preset_b}, 2u, 2});
        CHECK(mock.visible_count() == 1u && mock.calls[natives::hash::DELETE_VEHICLE] == 0);
        CHECK(preview.debug_state().staging_active);
        tick(0.0);
        tick(0.055); // submits fresh clean base vehicle on warm pinned model
        CHECK(mock.submissions == 2 && mock.calls[natives::hash::REQUEST_MODEL] == 1);
        CHECK(mock.visible_count() == 1u && mock.calls[natives::hash::DELETE_VEHICLE] == 0);
        for (int i = 0; i < 5; ++i) {
            tick(0.016); // create + 4 settle ticks -> applies Preset B cleanly & swaps atomically
        }
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.visible_count() == 1u && mock.entities.size() == 1u);
        CHECK(mock.calls[natives::hash::DELETE_VEHICLE] == 1);
        CHECK(!mock.applied_presets.empty() && mock.applied_presets.back() == own_preset_b);
        CHECK(preview.debug_state().double_buffer_swap_count == 1u);

        // Switching back to Stock (variant == 0u) from a modified preset double-buffers cleanly:
        // old vehicle stays visible & rotating during debounce and creation, then swaps atomically
        // with 0 blank frames, warm-pinned model, and continuous turntable heading.
        const float heading_before_stock = mock.heading;
        preview.select(inv, {{HoverPreviewKind::Vehicle, emerus_hash, 0u}, 2u, 0});
        CHECK(mock.visible_count() == 1u && mock.calls[natives::hash::DELETE_VEHICLE] == 1);
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 0);
        CHECK(preview.debug_state().staging_active);
        tick(0.0);
        CHECK(mock.visible_count() == 1u && mock.calls[natives::hash::DELETE_VEHICLE] == 1);
        tick(0.055); // 50ms same-model debounce elapses and immediately submits on the warm loaded model
        CHECK(mock.submissions == 3 && mock.calls[natives::hash::REQUEST_MODEL] == 1);
        CHECK(mock.visible_count() == 1u && mock.calls[natives::hash::DELETE_VEHICLE] == 1);
        CHECK(mock.submitted_heading > heading_before_stock);
        tick(0.016); // Stock completes -> atomic swap deletes old vehicle on the same tick
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.visible_count() == 1u && mock.entities.size() == 1u);
        CHECK(mock.calls[natives::hash::DELETE_VEHICLE] == 2);
        CHECK(preview.debug_state().double_buffer_swap_count == 2u);

        // Leaving Vehicle finally releases the pinned model and all prewarmed presets cleanly.
        preview.select(inv, {});
        CHECK(mock.calls[natives::hash::DELETE_VEHICLE] == 3);
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 1);
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
    }
}

void test_coquette4_and_multi_kit_zero_blank_matrix() {
    const auto* coq_entry = find_catalog_vehicle_by_model("coquette4");
    const auto* stg_entry = find_catalog_vehicle_by_model("stanierg2");
    CHECK(coq_entry != nullptr && stg_entry != nullptr);
    if (coq_entry == nullptr || stg_entry == nullptr) {
        return;
    }
    const uint64_t coq_hash = coq_entry->expected_mm3_lo64;
    const uint64_t stg_hash = stg_entry->expected_mm3_lo64;

    // Verified coquette4 presets (factory_versions.hpp L2704-2720):
    constexpr uint32_t kEnforcerCoquette = 0xA5088879u; // kFlagOtherKit (kit 0x40AAA8F5)
    constexpr uint32_t kViceVinyl        = 0xB5B18426u; // own-kit standout
    constexpr uint32_t kCoquetteD10One   = 0x4DA562B0u; // own-kit #1
    constexpr uint32_t kPoliceCoquette   = 0x5E3E0034u; // kFlagOtherKit (kit 0x40AAA8F5)
    CHECK(factory::is_other_kit_preset(kEnforcerCoquette));
    CHECK(factory::is_other_kit_preset(kPoliceCoquette));
    CHECK(!factory::is_other_kit_preset(kViceVinyl));
    CHECK(!factory::is_other_kit_preset(kCoquetteD10One));

    // Verified stanierg2 multi-alt-kit presets (two distinct alt kits + own kit):
    constexpr uint32_t kPoliceStanier1   = 0x8BDE041Cu; // alt_kit 0xE94C8542
    constexpr uint32_t kTaxiStanier1     = 0x56C55834u; // alt_kit 0xC9034744
    const auto* stg_model = factory::find_model("stanierg2");
    CHECK(stg_model != nullptr && factory::is_other_kit_preset(kPoliceStanier1) &&
          factory::is_other_kit_preset(kTaxiStanier1));
    uint32_t stg_own = 0u;
    for (std::size_t i = stg_model->first; i < stg_model->first + stg_model->count; ++i) {
        if (!factory::versions[i].is_other_kit()) {
            stg_own = factory::versions[i].preset;
            break;
        }
    }
    CHECK(stg_own != 0u);

    // Full Coquette D10 transition matrix:
    // Stock -> Enforcer (other-kit) -> Vice Vinyl (own-kit) -> D10 #1 (own-kit in-place)
    // -> Police Coquette (other-kit) -> Enforcer (other-kit A -> B) -> Stock
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = false;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});

        const auto assert_tick_invariants = [&](double dt, bool require_visible) {
            preview.tick(inv, kPed, dt, false);
            if (require_visible) {
                CHECK(mock.visible_count() == 1u);
            } else {
                CHECK(mock.visible_count() <= 1u);
            }
            CHECK(mock.entities.size() <= 2u);
            for (const auto& [id, rec] : mock.entities) {
                (void)id;
                CHECK(rec.frozen);
                CHECK(!rec.collision_enabled);
                CHECK(rec.invincible);
                CHECK(!rec.gravity);
                CHECK(rec.doors_locked == 2);
            }
            if (mock.entities.size() == 2u) {
                const auto* vis = mock.find_visible_entity();
                const auto* hid = mock.find_hidden_entity();
                CHECK(vis != nullptr && hid != nullptr);
                if (vis != nullptr && hid != nullptr) {
                    CHECK(hid->alpha == 0 && !hid->visible);
                    CHECK(vis->alpha == 200 && vis->visible);
                    CHECK(hid->no_collision_peers.count(vis->handle.lo) == 1u);
                    CHECK(vis->no_collision_peers.count(hid->handle.lo) == 1u);
                }
            }
        };

        // Enter veh_versions_coquette4 on Row 0 (Stock) and bring it to Visible.
        preview.set_prewarm_vehicle_page(inv, "veh_versions_coquette4");
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, 0u}, 20u, 0});
        assert_tick_invariants(0.0, false);
        assert_tick_invariants(0.221, false); // Debounce -> LoadingModel
        assert_tick_invariants(0.016, false); // LoadingModel -> Creating
        mock.result_ready = true;
        assert_tick_invariants(0.050, true);  // Stock becomes Visible!
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        // Both kFlagOtherKit presets of coquette4 must already be prewarmed before we even scroll to them!
        CHECK(mock.live_preloaded.count(kEnforcerCoquette) == 1u);
        CHECK(mock.live_preloaded.count(kPoliceCoquette) == 1u);
        const auto* stock_ent = mock.find_visible_entity();
        CHECK(stock_ent != nullptr);
        const uint64_t stock_id = stock_ent ? stock_ent->handle.lo : 0u;
        const vise::Vec3 turntable_pos = stock_ent ? stock_ent->pos : vise::Vec3{};
        const float h0 = mock.heading;

        // 1) Stock -> Enforcer Coquette (kFlagOtherKit): zero blank frames during debounce + async create!
        mock.result_ready = false;
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 20u, 1});
        CHECK(mock.visible_count() == 1u);
        assert_tick_invariants(0.0, true);
        assert_tick_invariants(0.055, true); // debounce expires -> submits immediately on warm model
        CHECK(mock.submissions == 2 && mock.last_vehicle_plan.preset_hash_mode);
        CHECK(mock.last_vehicle_task_call.ctx.args[0] == static_cast<uint64_t>(kEnforcerCoquette));
        // Simulate 4 frames of async creation while Stock stays visible & rotating!
        for (int i = 0; i < 4; ++i) {
            assert_tick_invariants(0.033, true);
            CHECK(mock.find_visible_entity()->handle.lo == stock_id);
        }
        const float h_before_swap1 = mock.heading;
        CHECK(h_before_swap1 > h0);
        // Enforcer completes -> atomic swap on the exact same tick!
        mock.result_ready = true;
        assert_tick_invariants(0.033, true);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.entities.size() == 1u);
        CHECK(mock.find_visible_entity()->handle.lo != stock_id);
        CHECK(mock.find_visible_entity()->coords_synced);
        CHECK(std::fabs(mock.find_visible_entity()->pos.x - turntable_pos.x) < 0.001f);
        CHECK(std::fabs(mock.find_visible_entity()->pos.y - turntable_pos.y) < 0.001f);
        CHECK(std::fabs(mock.find_visible_entity()->pos.z - turntable_pos.z) < 0.001f);
        CHECK(mock.heading > h_before_swap1);
        CHECK(preview.debug_state().double_buffer_swap_count == 1u);
        const uint64_t enforcer_id = mock.find_visible_entity()->handle.lo;

        // 2) Enforcer Coquette (other-kit) -> Vice Vinyl Coquette (own-kit):
        // Enforcer stays visible & spinning throughout Creating AND all 4 hidden SettlingPreset ticks!
        mock.result_ready = false;
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kViceVinyl}, 20u, 2});
        assert_tick_invariants(0.0, true);
        assert_tick_invariants(0.055, true); // submits base coquette4 in background
        CHECK(mock.submissions == 3 && !mock.last_vehicle_plan.preset_hash_mode);
        assert_tick_invariants(0.033, true);
        CHECK(mock.find_visible_entity()->handle.lo == enforcer_id);

        mock.result_ready = true;
        assert_tick_invariants(0.033, true); // staging enters SettlingPreset (hidden, alpha=0, no-collision)
        CHECK(std::string_view(preview.debug_state().phase) == "settling_preset");
        CHECK(mock.entities.size() == 2u);
        CHECK(mock.find_visible_entity()->handle.lo == enforcer_id);
        for (int i = 0; i < 3; ++i) {
            assert_tick_invariants(0.033, true);
            CHECK(std::string_view(preview.debug_state().phase) == "settling_preset");
            CHECK(mock.entities.size() == 2u);
            CHECK(mock.find_visible_entity()->handle.lo == enforcer_id);
        }
        // Tick 4 finishes settling -> applies Vice Vinyl and atomically swaps out Enforcer!
        assert_tick_invariants(0.033, true);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.entities.size() == 1u);
        CHECK(mock.find_visible_entity()->handle.lo != enforcer_id);
        CHECK(!mock.applied_presets.empty() && mock.applied_presets.back() == kViceVinyl);
        CHECK(preview.debug_state().double_buffer_swap_count == 2u);
        const uint64_t own_kit_id = mock.find_visible_entity()->handle.lo;

        // 3) Vice Vinyl (own-kit) -> Coquette D10 #1 (own-kit): double-buffered fresh clean vehicle
        //    swap (0 blank frames, NEVER applies default_preset + target on the same dirty vehicle,
        //    guaranteeing 100% 3D hover == 2D studio parity for liveries, wheels, and spoilers!).
        const std::size_t applied_before_step3 = mock.applied_presets.size();
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kCoquetteD10One}, 20u, 6});
        assert_tick_invariants(0.0, true);
        assert_tick_invariants(0.055, true); // submits fresh base vehicle in background
        CHECK(mock.submissions == 4 && mock.find_visible_entity()->handle.lo == own_kit_id);
        for (int i = 0; i < 5; ++i) {
            assert_tick_invariants(0.033, true); // create + 4 settle ticks -> atomic swap!
        }
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.entities.size() == 1u && mock.find_visible_entity()->handle.lo != own_kit_id);
        CHECK(mock.applied_presets.size() == applied_before_step3 + 1u);
        CHECK(mock.applied_presets.back() == kCoquetteD10One);
        CHECK(preview.debug_state().double_buffer_swap_count == 3u);

        // 4) Coquette D10 #1 (own-kit) -> Police Coquette (other-kit) -> Enforcer (other-kit A -> B) -> Stock:
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kPoliceCoquette}, 20u, 5});
        assert_tick_invariants(0.0, true);
        assert_tick_invariants(0.055, true); // submits Police Coquette
        assert_tick_invariants(0.033, true); // atomic swap
        CHECK(mock.submissions == 5 && mock.entities.size() == 1u);
        CHECK(preview.debug_state().double_buffer_swap_count == 4u);
        const uint64_t police_id = mock.find_visible_entity()->handle.lo;

        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 20u, 1});
        assert_tick_invariants(0.0, true);
        assert_tick_invariants(0.055, true); // submits Enforcer Coquette
        assert_tick_invariants(0.033, true); // atomic swap
        CHECK(mock.submissions == 6 && mock.entities.size() == 1u);
        CHECK(mock.find_visible_entity()->handle.lo != police_id);
        CHECK(preview.debug_state().double_buffer_swap_count == 5u);

        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, 0u}, 20u, 0});
        assert_tick_invariants(0.0, true);
        assert_tick_invariants(0.055, true); // submits Stock
        assert_tick_invariants(0.033, true); // atomic swap
        CHECK(mock.submissions == 7 && mock.entities.size() == 1u);
        CHECK(preview.debug_state().double_buffer_swap_count == 6u);

        // Clean exit releases base model and every prewarmed preset 1:1.
        preview.set_prewarm_vehicle_page(inv, "");
        preview.select(inv, {});
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);
        CHECK(mock.calls[natives::hash::REQUEST_MODEL] == 1);
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 1);
    }

    // Multi-alt-kit Stanier G2: alt_kit_A (Police) <-> alt_kit_B (Taxi) <-> own-kit <-> Stock.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        const auto tick_vis = [&](double dt) {
            preview.tick(inv, kPed, dt, false);
            CHECK(mock.visible_count() == 1u);
        };

        preview.set_prewarm_vehicle_page(inv, "veh_versions_stanierg2");
        preview.select(inv, {{HoverPreviewKind::Vehicle, stg_hash, kPoliceStanier1}, 21u, 1});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.221, false);
        preview.tick(inv, kPed, 0.016, false);
        tick_vis(0.016); // Police Stanier G2 visible
        CHECK(mock.live_preloaded.count(kPoliceStanier1) == 1u);

        // Switch across distinct alt kits: Police -> Taxi (0 blank frames).
        preview.select(inv, {{HoverPreviewKind::Vehicle, stg_hash, kTaxiStanier1}, 21u, 5});
        tick_vis(0.0);
        tick_vis(0.055);
        tick_vis(0.016);
        CHECK(preview.debug_state().double_buffer_swap_count == 1u);
        CHECK(mock.live_preloaded.count(kTaxiStanier1) == 1u);

        // Taxi (alt_kit B) -> own-kit -> Stock (0 blank frames throughout).
        preview.select(inv, {{HoverPreviewKind::Vehicle, stg_hash, stg_own}, 21u, 8});
        tick_vis(0.0);
        tick_vis(0.055);
        for (int i = 0; i < 5; ++i) {
            tick_vis(0.016);
        }
        CHECK(preview.debug_state().double_buffer_swap_count == 2u);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");

        preview.shutdown(inv);
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);
    }
}

void test_preset_prewarm_priority_cap_and_release() {
    const auto* coq_entry = find_catalog_vehicle_by_model("coquette4");
    const auto* bur_entry = find_catalog_vehicle_by_model("burrito");
    const auto* bur_model = factory::find_model("burrito");
    CHECK(coq_entry != nullptr && bur_entry != nullptr && bur_model != nullptr && bur_model->count > 30u);
    if (coq_entry == nullptr || bur_entry == nullptr || bur_model == nullptr) {
        return;
    }

    // (1) Priority ordering & pacing on veh_versions_coquette4:
    // Both kFlagOtherKit presets (0xA5088879, 0x5E3E0034) are preloaded on tick 1 (paced <= 2/tick).
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});

        preview.set_prewarm_vehicle_page(inv, "veh_versions_coquette4");
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_entry->expected_mm3_lo64, 0u}, 30u, 0});
        preview.tick(inv, kPed, 0.0, false);
        CHECK(mock.preloaded_order.size() == kPrewarmPresetsPerTick);
        CHECK(mock.live_preloaded.count(0xA5088879u) == 1u);
        CHECK(mock.live_preloaded.count(0x5E3E0034u) == 1u);

        // Switching to a different vehicle model releases 100% of coquette4 preloads before warming the next.
        preview.set_prewarm_vehicle_page(inv, "");
        preview.select(inv, {{HoverPreviewKind::Vehicle, bur_entry->expected_mm3_lo64, 0u}, 31u, 0});
        CHECK(mock.live_preloaded.empty());
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);

        // Fast category scrolling (stays inside 220ms Debounce on a non-versions page): 0 new preloads!
        const int preloads_before_scroll = mock.calls[kNativePreloadModItemAsset];
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.050, false);
        CHECK(mock.calls[kNativePreloadModItemAsset] == preloads_before_scroll);

        // (2) Bounded cap (<= kMaxPrewarmedPresets) & LRU eviction on 85-preset Burrito:
        preview.set_prewarm_vehicle_page(inv, "veh_versions_burrito");
        for (int i = 0; i < 12; ++i) {
            preview.tick(inv, kPed, 0.033, false);
        }
        CHECK(mock.live_preloaded.size() == kMaxPrewarmedPresets);
        // Scroll through 25 distinct Burrito presets -> cap never exceeded, every evicted preset released 1:1.
        for (std::size_t idx = 0u; idx < 25u && idx < bur_model->count; ++idx) {
            const uint32_t preset = factory::versions[bur_model->first + idx].preset;
            preview.select(inv, {{HoverPreviewKind::Vehicle, bur_entry->expected_mm3_lo64, preset}, 32u,
                                 static_cast<int>(idx + 1u)});
            preview.tick(inv, kPed, 0.016, false);
            CHECK(mock.live_preloaded.size() <= kMaxPrewarmedPresets);
            CHECK(mock.live_preloaded.count(preset) == 1u);
        }
        CHECK(mock.max_live_preloaded == kMaxPrewarmedPresets);
        CHECK(mock.calls[kNativeReleaseItemAsset] > 0);

        // Blocked state releases all preloads deterministically.
        preview.tick(inv, kPed, 0.016, true);
        CHECK(mock.live_preloaded.empty() && mock.entities.empty());
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);
    }
}

void test_rapid_scrubbing_cancellation_and_no_leaks() {
    const auto* coq_entry = find_catalog_vehicle_by_model("coquette4");
    CHECK(coq_entry != nullptr);
    if (coq_entry == nullptr) {
        return;
    }
    const uint64_t coq_hash = coq_entry->expected_mm3_lo64;
    constexpr uint32_t kEnforcerCoquette = 0xA5088879u;
    constexpr uint32_t kPoliceCoquette   = 0x5E3E0034u;
    constexpr uint32_t kViceVinyl        = 0xB5B18426u;

    // (1) Rapid scrubbing retires superseded tasks without blocking, reuses live Stock in-place,
    // and deletes every abandoned entity when its late async task completes (0 leaks).
    {
        Mock mock;
        mock.model_loaded = true;
        mock.manual_task_completion = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});

        preview.set_prewarm_vehicle_page(inv, "veh_versions_coquette4");
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, 0u}, 40u, 0});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.221, false);
        preview.tick(inv, kPed, 0.016, false); // submits task 1 (Stock)
        CHECK(mock.submissions == 1);
        mock.ready_task_ids.insert(1u);
        preview.tick(inv, kPed, 0.016, false); // task 1 visible
        CHECK(mock.visible_count() == 1u);
        const uint64_t stock_id = mock.find_visible_entity()->handle.lo;

        // Scroll to Enforcer -> submits task 2 (stays in flight).
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 40u, 1});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false);
        CHECK(mock.submissions == 2 && mock.visible_count() == 1u);

        // Before task 2 finishes, scroll to Police Coquette -> retires task 2, submits task 3.
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kPoliceCoquette}, 40u, 5});
        CHECK(preview.debug_state().abandoned_tasks_count == 1u);
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false);
        CHECK(mock.submissions == 3 && mock.visible_count() == 1u);

        // Before task 3 finishes, scroll to Vice Vinyl (own-kit) -> retires task 3 AND switches
        // the STILL-LIVE Stock car in-place (zero new spawn)!
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kViceVinyl}, 40u, 2});
        CHECK(preview.debug_state().abandoned_tasks_count == 2u);
        preview.tick(inv, kPed, 0.055, false);
        CHECK(mock.submissions == 3 && mock.visible_count() == 1u);
        CHECK(mock.find_visible_entity()->handle.lo == stock_id);
        CHECK(!mock.applied_presets.empty() && mock.applied_presets.back() == kViceVinyl);

        // Now complete abandoned tasks 3 and 2 out-of-order -> both deleted immediately, live car untouched!
        mock.ready_task_ids.insert(3u);
        preview.tick(inv, kPed, 0.016, false);
        CHECK(preview.debug_state().abandoned_tasks_count == 1u);
        CHECK(mock.entities.size() == 1u && mock.find_visible_entity()->handle.lo == stock_id);

        mock.ready_task_ids.insert(2u);
        preview.tick(inv, kPed, 0.016, false);
        CHECK(preview.debug_state().abandoned_tasks_count == 0u);
        CHECK(mock.entities.size() == 1u && mock.find_visible_entity()->handle.lo == stock_id);

        // (2) Return to currently visible Enforcer while Vice Vinyl is mid-SettlingPreset -> 0 extra spawns,
        // and Enforcer -> Vice Vinyl (SettlingPreset) -> Stock promotes settling clean car directly!
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 40u, 1});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false); // submits task 4 (Enforcer)
        mock.ready_task_ids.insert(4u);
        preview.tick(inv, kPed, 0.016, false); // Enforcer visible
        const uint64_t enf_id = mock.find_visible_entity()->handle.lo;

        // Start staging Vice Vinyl -> enters SettlingPreset (2 entities: visible Enforcer + hidden staging).
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kViceVinyl}, 40u, 2});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false); // submits task 5 (base coquette4)
        mock.ready_task_ids.insert(5u);
        preview.tick(inv, kPed, 0.016, false); // staging enters SettlingPreset
        CHECK(mock.entities.size() == 2u && mock.visible_count() == 1u);

        // Scroll right back to Enforcer -> discards hidden staging, stays on Enforcer immediately!
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 40u, 1});
        CHECK(mock.entities.size() == 1u && mock.find_visible_entity()->handle.lo == enf_id);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");

        // Stage Vice Vinyl again -> enter SettlingPreset -> move to Stock before settle completes:
        // promotes the already-clean settling base car straight to Stock with 0 extra spawns!
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kViceVinyl}, 40u, 2});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false); // submits task 6
        mock.ready_task_ids.insert(6u);
        preview.tick(inv, kPed, 0.016, false); // SettlingPreset (2 entities)
        CHECK(mock.entities.size() == 2u && mock.visible_count() == 1u);
        const int subs_before_stock = mock.submissions;
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, 0u}, 40u, 0});
        preview.tick(inv, kPed, 0.016, false); // promotes settling car straight to Stock!
        CHECK(mock.submissions == subs_before_stock);
        CHECK(std::string_view(preview.debug_state().phase) == "visible");
        CHECK(mock.entities.size() == 1u && mock.visible_count() == 1u);
        CHECK(mock.find_visible_entity()->handle.lo != enf_id);

        preview.shutdown(inv);
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);
    }
}

void test_double_buffer_activate_shutdown_and_blocked_cleanup() {
    const auto* coq_entry = find_catalog_vehicle_by_model("coquette4");
    CHECK(coq_entry != nullptr);
    if (coq_entry == nullptr) {
        return;
    }
    const uint64_t coq_hash = coq_entry->expected_mm3_lo64;
    constexpr uint32_t kEnforcerCoquette = 0xA5088879u;
    constexpr uint32_t kPoliceCoquette   = 0x5E3E0034u;
    constexpr uint32_t kViceVinyl        = 0xB5B18426u;

    // (1) activate() mid-staging (active + hidden staging + abandoned task) deletes everything & releases preloads.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.manual_task_completion = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});

        preview.set_prewarm_vehicle_page(inv, "veh_versions_coquette4");
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 50u, 1});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.221, false);
        preview.tick(inv, kPed, 0.016, false); // task 1
        mock.ready_task_ids.insert(1u);
        preview.tick(inv, kPed, 0.016, false); // Enforcer visible

        // Create an abandoned task (Police Coquette, task 2) and a hidden staging entity (Vice Vinyl, task 3).
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kPoliceCoquette}, 50u, 5});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false); // task 2 in flight
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kViceVinyl}, 50u, 2});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false); // task 3 in flight
        mock.ready_task_ids.insert(3u);
        preview.tick(inv, kPed, 0.016, false); // task 3 enters SettlingPreset (2 live entities + 1 abandoned task)
        CHECK(mock.entities.size() == 2u && preview.debug_state().abandoned_tasks_count == 1u);

        // User presses Enter to spawn -> activate() immediately clears BOTH entities & releases model + preloads!
        preview.activate(inv, HoverPreviewKind::Vehicle);
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
        CHECK(mock.calls[natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED] == 1);
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);

        // Late completion of abandoned task 2 during activated state is still deleted cleanly.
        mock.ready_task_ids.insert(2u);
        preview.tick(inv, kPed, 0.016, false);
        CHECK(mock.entities.empty() && preview.debug_state().abandoned_tasks_count == 0u);
    }

    // (2) shutdown() mid-staging with completed abandoned task drains & cleans up with 0 leaks,
    // and has_pinned_task() accurately reflects pinned abandoned tasks until drained.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.manual_task_completion = true;
        mock.pin_mock_tasks = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});

        preview.set_prewarm_vehicle_page(inv, "veh_versions_coquette4");
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 51u, 1});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.221, false);
        preview.tick(inv, kPed, 0.016, false); // task 1
        CHECK(preview.has_pinned_task());
        mock.ready_task_ids.insert(1u);
        preview.tick(inv, kPed, 0.016, false); // Enforcer visible
        CHECK(!preview.has_pinned_task());

        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kPoliceCoquette}, 51u, 5});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false); // task 2 in flight
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kViceVinyl}, 51u, 2});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.055, false); // task 3 in flight
        mock.ready_task_ids.insert(3u);
        preview.tick(inv, kPed, 0.016, false); // 2 live entities + 1 pinned abandoned task
        CHECK(mock.entities.size() == 2u && preview.debug_state().abandoned_tasks_count == 1u);
        CHECK(preview.has_pinned_task());

        // Task 2 resolves right before shutdown.
        mock.ready_task_ids.insert(2u);
        preview.shutdown(inv);
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
        CHECK(preview.debug_state().abandoned_tasks_count == 0u);
        CHECK(!preview.has_pinned_task());
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);
    }
}

void test_right_offset_hover_pose_and_silent_auto_capture() {
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec) / L"vise_hover_autocap_test";
    std::filesystem::remove_all(tmp_dir, ec);
    art::global_preset_preview_store().set_directory_override(tmp_dir);

    const uint64_t coq_hash = natives::model_hash64("coquette4");
    constexpr uint32_t kEnforcerCoquette = 0xA5088879u;

    // 1) Right-offset placement + automatic fallback to center when right probe has no ground.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, 0u}, 60u, 0});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.221, false); // Debounce -> LoadingModel
        preview.tick(inv, kPed, 0.016, false); // LoadingModel -> Creating
        preview.tick(inv, kPed, 0.016, false); // Creating -> Visible
        CHECK(mock.entity_exists && mock.spawn_pos.x > 1.0f);
        preview.shutdown(inv);
    }
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        mock.fail_right_ground_probe = true;
        natives::Invoker inv;
        inv.bind(&mock.host);
        HoverPreview preview({&Mock::submit, &Mock::poll});
        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, 0u}, 61u, 0});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.221, false); // Debounce -> LoadingModel
        preview.tick(inv, kPed, 0.016, false); // LoadingModel -> Creating
        preview.tick(inv, kPed, 0.016, false); // Creating -> Visible
        CHECK(mock.entity_exists && std::fabs(mock.spawn_pos.x) < 0.05f);
        preview.shutdown(inv);
    }

    // 2) Silent zero-disturbance auto-capture: skips when ped occludes vehicle center,
    //    captures once clear with 2-tick alpha=255 pulse -> saves AutoSnap -> restores alpha=200.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        mock.provide_model_dimensions = true;
        mock.screen_proj_occlude_ped = true;
        natives::Invoker inv;
        inv.bind(&mock.host);

        int grabs = 0;
        PresetCaptureWorker worker;
        worker.set_frame_grabber([&](uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
            ++grabs;
            w = 640u;
            h = 360u;
            rgba.assign(640u * 360u * 4u, 200u);
            return true;
        });

        HoverPreview preview({&Mock::submit, &Mock::poll});
        preview.set_capture_worker(&worker);
        preview.set_auto_capture_enabled(true);

        preview.select(inv, {{HoverPreviewKind::Vehicle, coq_hash, kEnforcerCoquette}, 62u, 1});
        preview.tick(inv, kPed, 0.0, false);
        preview.tick(inv, kPed, 0.221, false); // Debounce -> LoadingModel
        preview.tick(inv, kPed, 0.016, false); // LoadingModel -> Creating
        preview.tick(inv, kPed, 0.016, false); // Enforcer visible
        CHECK(mock.entity_visible && mock.entity_alpha == 200);

        // While occluded by player ped, auto-capture must NOT fire.
        preview.tick(inv, kPed, 0.40, false);
        CHECK(grabs == 0 && mock.entity_alpha == 200);

        // Clear occlusion and let cooldown expire -> 2-tick solid pulse -> background grab -> alpha restored.
        mock.screen_proj_occlude_ped = false;
        preview.tick(inv, kPed, 0.60, false); // enters solid tick 1
        CHECK(mock.entity_alpha == 255);
        preview.tick(inv, kPed, 0.016, false); // solid tick 2
        preview.tick(inv, kPed, 0.016, false); // dispatches background capture
        for (int i = 0; i < 100 && preview.debug_state().auto_capture_count == 0u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            preview.tick(inv, kPed, 0.016, false);
        }
        CHECK(grabs == 1 && preview.debug_state().auto_capture_count == 1u);
        CHECK(mock.entity_alpha == 200);
        CHECK(art::global_preset_preview_store().tier(kEnforcerCoquette) == art::PresetCaptureTier::AutoSnap);

        // Must never re-capture an already cached preset.
        for (int i = 0; i < 10; ++i) {
            preview.tick(inv, kPed, 0.20, false);
        }
        CHECK(grabs == 1);

        preview.shutdown(inv);
        worker.shutdown();
    }

    art::global_preset_preview_store().clear_directory_override();
    std::filesystem::remove_all(tmp_dir, ec);
}

void test_studio_curtain_photo_booth_and_cancel_cleanup() {
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec) / L"vise_studio_booth_test";
    std::filesystem::remove_all(tmp_dir, ec);
    art::global_preset_preview_store().set_directory_override(tmp_dir);

    const uint64_t coq_hash = natives::model_hash64("coquette4");
    constexpr uint32_t kEnforcerCoquette = 0xA5088879u;
    constexpr uint32_t kViceVinyl = 0xDC846B39u;

    // 1) High-altitude clean studio capture with:
    //    - Curtain grabbed & rendered BEFORE camera/ped/HUD/clock/weather/focus changes
    //    - High-altitude stage (z >= 480m), fresh vehicle per preset (zero default_preset paint lock!)
    //    - Empty-stage baseline + presence rejection (still-invisible car) + dual-frame
    //      convergence retry (still-streaming livery changes -> waits until 2 frames match!)
    //    - Clean restore of clock (22:15), weather (RAIN), wetness, focus, camera, ped, HUD.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        mock.provide_model_dimensions = true;
        natives::Invoker inv;
        inv.bind(&mock.host);

        std::atomic<int> grab_idx{0};
        PresetCaptureWorker worker;
        worker.set_frame_grabber([&](uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
            const int g = grab_idx.fetch_add(1);
            w = 640u;
            h = 360u;
            // Fill uniform sky background (R=160, G=200, B=230).
            rgba.resize(640u * 360u * 4u);
            for (std::size_t i = 0u; i < 640u * 360u; ++i) {
                rgba[i * 4u + 0u] = 160u;
                rgba[i * 4u + 1u] = 200u;
                rgba[i * 4u + 2u] = 230u;
                rgba[i * 4u + 3u] = 255u;
            }
            // Grab 0 = curtain, Grab 1 = empty stage baseline.
            // Grab 2 = simulate still-invisible car (identical to empty stage -> must retry!).
            // Grab 3 = car streaming in (red placeholder).
            // Grab 4 = car livery popped in (purple -> differs from Grab 3 -> must retry!).
            // Grab 5+ = car fully converged (purple -> matches previous frame -> saves!).
            if (g >= 3) {
                const uint8_t cr = (g == 3) ? 210u : 150u;
                const uint8_t cg = (g == 3) ? 30u  : 40u;
                const uint8_t cb = (g == 3) ? 30u  : 195u;
                for (uint32_t y = 110u; y < 250u; ++y) {
                    for (uint32_t x = 160u; x < 480u; ++x) {
                        const std::size_t off = (static_cast<std::size_t>(y) * 640u + x) * 4u;
                        rgba[off + 0u] = cr;
                        rgba[off + 1u] = cg;
                        rgba[off + 2u] = cb;
                    }
                }
            }
            return true;
        });

        StudioOverlayBridge bridge;
        std::string completion_toast;
        StudioPresetCapture studio({&Mock::submit, &Mock::poll});
        studio.set_capture_worker(&worker);
        studio.set_overlay_bridge(&bridge);
        studio.set_toast_callback([&](std::string msg) { completion_toast = std::move(msg); });

        std::vector<StudioCaptureItem> items = {
            {coq_hash, "coquette4", "Invetero Coquette D10", kViceVinyl, "Vice Vinyl Coquette", false, 0xC5D61E8Bu},
            {coq_hash, "coquette4", "Invetero Coquette D10", kEnforcerCoquette, "Enforcer Coquette", true, 0xC5D61E8Bu},
        };
        CHECK(studio.start_custom(std::move(items), true, "Invetero Coquette D10"));
        CHECK(studio.active());

        // Curtain must appear BEFORE camera/ped/HUD/atmosphere/focus are touched.
        for (int i = 0; i < 100 && !bridge.curtain_visible(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(bridge.curtain_visible() && !mock.cam_exists && mock.ped_visible &&
              mock.hud_enabled && !mock.focus_locked && mock.clock_h == 22);

        bridge.note_curtain_frame_rendered();
        bridge.note_curtain_frame_rendered();
        for (int i = 0; i < 500 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.050, false);
            if (worker.is_busy() || worker.pending_save_count() > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(!studio.active());
        CHECK(!bridge.curtain_visible());
        // High-altitude pure-sky studio stage & backstage bay verified (z >= 950m).
        CHECK(mock.spawn_pos.z >= 950.0f);
        // Fresh vehicle spawned per preset (2 submissions) & zero default_preset paint lock!
        CHECK(mock.submissions == 2);
        CHECK(std::find(mock.applied_presets.begin(), mock.applied_presets.end(), 0xC5D61E8Bu) ==
              mock.applied_presets.end());
        // Convergence gate retried both on invisible frame (Grab 2) AND changing livery (Grab 3->4)!
        CHECK(studio.debug_state().convergence_retries >= 2u);
        // World state 100% restored on exit (clock, weather, wetness, focus, camera, ped, HUD).
        CHECK(!mock.cam_exists && !mock.script_cams_active && !mock.focus_locked);
        CHECK(mock.clock_h == 22 && mock.clock_m == 15 && !mock.clock_paused);
        CHECK(mock.weather_prev == 0x54A69840u && !mock.weather_frozen && mock.wetness_override < 0.0f);
        CHECK(mock.hud_enabled && mock.ped_visible && mock.ped_alpha == 255);
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
        CHECK(mock.calls[natives::hash::DRAW_LIGHT_WITH_RANGE] >= 5);
        CHECK(studio.debug_state().saved == 2u && studio.debug_state().failed == 0u);
        CHECK(art::global_preset_preview_store().tier(kViceVinyl) == art::PresetCaptureTier::Studio);
        CHECK(art::global_preset_preview_store().tier(kEnforcerCoquette) == art::PresetCaptureTier::Studio);
        CHECK(completion_toast.find("2 saved") != std::string::npos);

        worker.shutdown();
    }

    // 2) Mid-capture cancellation cleans up all handles and restores world state immediately.
    {
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);

        PresetCaptureWorker worker;
        worker.set_frame_grabber([](uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
            w = 320u;
            h = 180u;
            rgba.assign(320u * 180u * 4u, 128u);
            return true;
        });

        StudioOverlayBridge bridge;
        StudioPresetCapture studio({&Mock::submit, &Mock::poll});
        studio.set_capture_worker(&worker);
        studio.set_overlay_bridge(&bridge);

        CHECK(studio.start_for_model("coquette4", true));
        for (int i = 0; i < 100 && !bridge.curtain_visible(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        bridge.note_curtain_frame_rendered();
        bridge.note_curtain_frame_rendered();
        studio.tick(inv, kPed, 0.016, false); // enters PrepareStudio + NextItem
        CHECK(mock.cam_exists && mock.script_cams_active && !mock.ped_visible && !mock.hud_enabled);

        bridge.request_cancel();
        for (int i = 0; i < 20 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
        }
        CHECK(!studio.active() && !bridge.curtain_visible());
        CHECK(!mock.cam_exists && !mock.script_cams_active);
        CHECK(mock.hud_enabled && mock.ped_visible && mock.ped_alpha == 255);
        CHECK(mock.entities.empty() && mock.live_preloaded.empty());
        CHECK(mock.calls[kNativePreloadModItemAsset] == mock.calls[kNativeReleaseItemAsset]);

        worker.shutdown();
    }

    // 3) Major #12 + Minor #11: An invisible vehicle hitting the 3s convergence deadline MUST fail
    //    instead of saving blank sky as Studio, and user Freeze Time must be preserved on teardown.
    {
        constexpr uint32_t kInvisiblePreset = 0x77770001u;
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        mock.provide_model_dimensions = true;
        mock.clock_paused = true;
        natives::Invoker inv;
        inv.bind(&mock.host);

        PresetCaptureWorker worker;
        worker.set_frame_grabber([](uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
            w = 640u;
            h = 360u;
            rgba.resize(640u * 360u * 4u);
            for (std::size_t i = 0u; i < 640u * 360u; ++i) {
                rgba[i * 4u + 0u] = 160u;
                rgba[i * 4u + 1u] = 200u;
                rgba[i * 4u + 2u] = 230u;
                rgba[i * 4u + 3u] = 255u;
            }
            return true;
        });

        StudioOverlayBridge bridge;
        StudioPresetCapture studio({&Mock::submit, &Mock::poll});
        studio.set_capture_worker(&worker);
        studio.set_overlay_bridge(&bridge);

        std::vector<StudioCaptureItem> items = {
            {coq_hash, "coquette4", "Invetero Coquette D10", kInvisiblePreset, "Invisible Car", false, 0xC5D61E8Bu},
        };
        CHECK(studio.start_custom(std::move(items), true, "Invetero Coquette D10"));
        for (int i = 0; i < 100 && !bridge.curtain_visible(); ++i) {
            studio.tick(inv, kPed, 0.016, false, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        bridge.note_curtain_frame_rendered();
        bridge.note_curtain_frame_rendered();
        for (int i = 0; i < 500 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.100, false, true);
            if (worker.is_busy() || worker.pending_save_count() > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(!studio.active());
        CHECK(studio.debug_state().saved == 0u && studio.debug_state().failed == 1u);
        CHECK(art::global_preset_preview_store().tier(kInvisiblePreset) == art::PresetCaptureTier::None);
        CHECK(mock.clock_paused); // User Freeze Time preserved across studio teardown!
        worker.shutdown();
    }

    // 4) Minor #7 + #9: Rejected enqueue_studio_save preserves caller pixels; stale worker save
    //    results from an earlier run never pollute a new session's saved/failed counters.
    {
        constexpr uint32_t kStalePreset = 0x77770002u;
        constexpr uint32_t kFreshPreset = 0x77770003u;
        PresetCaptureWorker worker;
        std::vector<std::uint32_t> bad_frame(512u * 256u, 0xFF112233u);
        CHECK(worker.enqueue_studio_save(0u, std::move(bad_frame), {}) == 0u);
        CHECK(bad_frame.size() == 512u * 256u && bad_frame[0] == 0xFF112233u);

        // Enqueue an unrelated save outside the new Studio session and wait for it to finish.
        std::vector<std::uint32_t> stale_frame(512u * 256u, 0xFF224466u);
        const std::uint64_t stale_seq = worker.enqueue_studio_save(kStalePreset, std::move(stale_frame), {});
        CHECK(stale_seq != 0u);
        for (int i = 0; i < 200 && worker.pending_save_count() > 0u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(worker.pending_save_count() == 0u);

        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);

        StudioOverlayBridge bridge;
        StudioPresetCapture studio({&Mock::submit, &Mock::poll});
        studio.set_capture_worker(&worker);
        studio.set_overlay_bridge(&bridge);

        std::vector<StudioCaptureItem> items = {
            {coq_hash, "coquette4", "Invetero Coquette D10", kFreshPreset, "Fresh", false, 0xC5D61E8Bu},
        };
        CHECK(studio.start_custom(std::move(items), true, "Fresh"));
        studio.request_cancel();
        for (int i = 0; i < 20 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
        }
        CHECK(!studio.active());
        CHECK(studio.debug_state().saved == 0u && studio.debug_state().failed == 0u);

        worker.shutdown();
        // Shut-down worker rejects enqueue without consuming caller's pixels.
        std::vector<std::uint32_t> retry_frame(512u * 256u, 0xFF445566u);
        CHECK(worker.enqueue_studio_save(kFreshPreset, std::move(retry_frame), {}) == 0u);
        CHECK(retry_frame.size() == 512u * 256u && retry_frame[0] == 0xFF445566u);
    }

    // 5) Minor #10: A pinned spawn task left in flight by a cancelled session is isolated in
    //    abandoned_tasks_, deleted on completion, and never assigned to the next session's item 0.
    {
        constexpr uint32_t kOldPreset = 0x77770010u;
        constexpr uint32_t kNewPreset = 0x77770011u;
        Mock mock;
        mock.model_loaded = true;
        mock.manual_task_completion = true;
        mock.pin_mock_tasks = true;
        mock.provide_model_dimensions = true;
        natives::Invoker inv;
        inv.bind(&mock.host);

        std::atomic<int> grab_n{0};
        PresetCaptureWorker worker;
        worker.set_frame_grabber([&](uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
            const int g = grab_n.fetch_add(1);
            w = 640u;
            h = 360u;
            rgba.resize(640u * 360u * 4u);
            for (std::size_t i = 0u; i < 640u * 360u; ++i) {
                rgba[i * 4u + 0u] = 160u;
                rgba[i * 4u + 1u] = 200u;
                rgba[i * 4u + 2u] = 230u;
                rgba[i * 4u + 3u] = 255u;
            }
            // Draw car on probes once we're past the empty stage grabs.
            if (g >= 4) {
                for (uint32_t y = 110u; y < 250u; ++y) {
                    for (uint32_t x = 160u; x < 480u; ++x) {
                        const std::size_t off = (static_cast<std::size_t>(y) * 640u + x) * 4u;
                        rgba[off + 0u] = 40u;
                        rgba[off + 1u] = 190u;
                        rgba[off + 2u] = 80u;
                    }
                }
            }
            return true;
        });

        StudioOverlayBridge bridge;
        StudioPresetCapture studio({&Mock::submit, &Mock::poll});
        studio.set_capture_worker(&worker);
        studio.set_overlay_bridge(&bridge);

        // Session 1: let backstage submit task #1, then cancel BEFORE task #1 completes.
        CHECK(studio.start_custom(
            {{coq_hash, "coquette4", "Invetero Coquette D10", kOldPreset, "Old", true, 0xC5D61E8Bu}},
            true, "Session1"));
        for (int i = 0; i < 100 && !bridge.curtain_visible(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        bridge.note_curtain_frame_rendered();
        bridge.note_curtain_frame_rendered();
        for (int i = 0; i < 100 && mock.submissions == 0; ++i) {
            studio.tick(inv, kPed, 0.050, false);
            if (worker.is_busy()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(mock.submissions == 1 && studio.has_pinned_task());

        studio.request_cancel();
        for (int i = 0; i < 20 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
        }
        CHECK(!studio.active());
        CHECK(studio.has_pinned_task()); // Task #1 stays pinned until engine completes it.

        // Session 2: start a new queue while task #1 is still in flight; resolve task #1 first,
        // verify it is deleted (NOT assigned to Session 2 item 0), then resolve task #2.
        CHECK(studio.start_custom(
            {{coq_hash, "coquette4", "Invetero Coquette D10", kNewPreset, "New", true, 0xC5D61E8Bu}},
            true, "Session2"));
        for (int i = 0; i < 100 && !bridge.curtain_visible(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        bridge.note_curtain_frame_rendered();
        bridge.note_curtain_frame_rendered();

        mock.ready_task_ids.insert(1u); // Old session's vehicle resolves now!
        for (int i = 0; i < 100 && mock.submissions < 2; ++i) {
            studio.tick(inv, kPed, 0.050, false);
            if (worker.is_busy()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(mock.submissions == 2); // Session 2 submitted its own fresh vehicle (task #2)!
        CHECK(art::global_preset_preview_store().tier(kNewPreset) == art::PresetCaptureTier::None);

        mock.ready_task_ids.insert(2u);
        for (int i = 0; i < 300 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.050, false);
            if (worker.is_busy() || worker.pending_save_count() > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(!studio.active() && !studio.has_pinned_task());
        CHECK(mock.entities.empty());
        CHECK(studio.debug_state().saved == 1u && studio.debug_state().failed == 0u);
        CHECK(art::global_preset_preview_store().tier(kNewPreset) == art::PresetCaptureTier::Studio);
        CHECK(art::global_preset_preview_store().tier(kOldPreset) == art::PresetCaptureTier::None);

        studio.shutdown(inv);
        worker.shutdown();
    }

    // 6) Major #5 (review 6570198539): Empty-stage baseline failure retries within bounded
    //    budget and aborts through Teardown without saving any unverified raw frame.
    {
        constexpr uint32_t kNoBaselinePreset = 0x77770020u;
        Mock mock;
        mock.model_loaded = true;
        mock.result_ready = true;
        natives::Invoker inv;
        inv.bind(&mock.host);

        std::atomic<int> grab_calls{0};
        PresetCaptureWorker worker;
        worker.set_frame_grabber([&](uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
            const int g = grab_calls.fetch_add(1);
            if (g == 0) {
                // Curtain grab succeeds; all subsequent empty-stage probes fail.
                w = 320u;
                h = 180u;
                rgba.assign(320u * 180u * 4u, 128u);
                return true;
            }
            return false;
        });

        StudioOverlayBridge bridge;
        StudioPresetCapture studio({&Mock::submit, &Mock::poll});
        studio.set_capture_worker(&worker);
        studio.set_overlay_bridge(&bridge);

        CHECK(studio.start_custom(
            {{coq_hash, "coquette4", "Invetero Coquette D10", kNoBaselinePreset, "NoBase", true, 0xC5D61E8Bu}},
            true, "NoBaseline"));
        for (int i = 0; i < 100 && !bridge.curtain_visible(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        bridge.note_curtain_frame_rendered();
        bridge.note_curtain_frame_rendered();
        for (int i = 0; i < 300 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.050, false);
            if (worker.is_busy()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(!studio.active());
        CHECK(!bridge.curtain_visible());
        CHECK(grab_calls.load() == 4); // 1 curtain + 3 bounded empty-stage attempts
        CHECK(mock.submissions == 0);  // Never spawned or captured without valid baseline!
        CHECK(studio.debug_state().saved == 0u && studio.debug_state().failed == 1u);
        CHECK(art::global_preset_preview_store().tier(kNoBaselinePreset) == art::PresetCaptureTier::None);
        CHECK(!mock.cam_exists && !mock.script_cams_active && mock.hud_enabled && mock.ped_visible);
        worker.shutdown();
    }

    // 7) Minor #3 + #4 (review 6570198539): Bounded transient backstage submission retry timeout
    //    AND accepted backstage spawn completion deadline both mark item failed and advance queue.
    {
        constexpr uint32_t kTransientFailPreset = 0x77770021u;
        constexpr uint32_t kHungSpawnPreset = 0x77770022u;
        Mock mock;
        mock.model_loaded = true;
        mock.manual_task_completion = true;
        mock.pin_mock_tasks = true;
        mock.transient_failures_left = 1000; // Forces item 0 to hit 3.0s submit retry deadline
        natives::Invoker inv;
        inv.bind(&mock.host);

        PresetCaptureWorker worker;
        worker.set_frame_grabber([](uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) {
            w = 640u;
            h = 360u;
            rgba.assign(640u * 360u * 4u, 180u);
            return true;
        });

        StudioOverlayBridge bridge;
        StudioPresetCapture studio({&Mock::submit, &Mock::poll});
        studio.set_capture_worker(&worker);
        studio.set_overlay_bridge(&bridge);

        CHECK(studio.start_custom(
            {
                {coq_hash, "coquette4", "Invetero Coquette D10", kTransientFailPreset, "TransientFail", true, 0xC5D61E8Bu},
                {coq_hash, "coquette4", "Invetero Coquette D10", kHungSpawnPreset, "HungSpawn", true, 0xC5D61E8Bu},
            },
            true, "TimeoutRecovery"));
        for (int i = 0; i < 100 && !bridge.curtain_visible(); ++i) {
            studio.tick(inv, kPed, 0.016, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        bridge.note_curtain_frame_rendered();
        bridge.note_curtain_frame_rendered();
        // Let empty stage complete, then let item 0 hit 3.0s transient submit deadline.
        for (int i = 0; i < 120 && studio.debug_state().failed == 0u; ++i) {
            studio.tick(inv, kPed, 0.100, false);
            if (worker.is_busy()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(studio.active() && studio.debug_state().failed == 1u);
        // Clear transient failures so item 1 submits an accepted task that never completes,
        // then advance past the 8.0s backstage spawn deadline.
        mock.transient_failures_left = 0;
        for (int i = 0; i < 200 && studio.active(); ++i) {
            studio.tick(inv, kPed, 0.100, false);
            if (worker.is_busy()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(!studio.active());
        CHECK(studio.debug_state().saved == 0u && studio.debug_state().failed == 2u);
        CHECK(studio.has_pinned_task()); // Hung spawn task remained pinned in abandoned_tasks_!
        // Late completion of the hung spawn task drains and deletes its vehicle cleanly.
        for (int tid = 1; tid <= mock.submissions; ++tid) {
            mock.ready_task_ids.insert(static_cast<uint32_t>(tid));
        }
        studio.tick(inv, kPed, 0.016, false);
        CHECK(!studio.has_pinned_task() && mock.entities.empty());
        studio.shutdown(inv);
        worker.shutdown();
    }

    art::global_preset_preview_store().clear_directory_override();
    std::filesystem::remove_all(tmp_dir, ec);
}

} // namespace

int run_hover_preview_tests() {
    test_entity_previews();
    test_vehicle_preset_previews();
    test_coquette4_and_multi_kit_zero_blank_matrix();
    test_preset_prewarm_priority_cap_and_release();
    test_rapid_scrubbing_cancellation_and_no_leaks();
    test_double_buffer_activate_shutdown_and_blocked_cleanup();
    test_right_offset_hover_pose_and_silent_auto_capture();
    test_studio_curtain_photo_booth_and_cancel_cleanup();
    test_wardrobe_previews();
    test_ui_and_hud_guard();
    test_settings_round_trip();
    test_deferred_outfit_collection_release();
    return failures;
}
