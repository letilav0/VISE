#include "hover_preview.hpp"

#include "factory_versions.hpp"
#include "preset_capture_worker.hpp"
#include "preset_preview_store.hpp"
#include "preview.hpp"
#include "trainer.hpp"
#include "vehicle_catalog.hpp"
#include "wardrobe_catalog_data.hpp"
#include "wardrobe_logic.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <optional>
#include <vector>

namespace vise_menu {
namespace {

constexpr uint32_t kNoCollection = 0xFFFFu;
constexpr float kTurnRate = 25.0f * std::numbers::pi_v<float> / 180.0f;
constexpr double kModelTimeout = 4.0;
constexpr double kSubmitRetryTimeout = 3.0;

struct PreviewPose {
    vise::Vec3 position;
    float heading;
};

bool finite(vise::Vec3 vec) noexcept {
    return std::isfinite(vec.x) && std::isfinite(vec.y) && std::isfinite(vec.z);
}

bool exists(const natives::Invoker& inv, vise::NativeHandle entity) noexcept {
    return Trainer::entity_guid_callable(entity) &&
           inv.call<bool>(natives::hash::DOES_ENTITY_EXIST, entity);
}

bool same_handle(vise::NativeHandle a, vise::NativeHandle b) noexcept {
    return a.lo == b.lo && a.hi == b.hi;
}

bool same_ped(vise::NativeHandle a, vise::NativeHandle b) noexcept {
    return same_handle(a, b);
}

bool inactive(const natives::Invoker& inv, uint64_t native) noexcept {
    vise::NativeCall call{};
    return inv.call_raw(native, call) && !call.return_bool();
}

double debounce(HoverPreviewKind kind) noexcept {
    switch (kind) {
    case HoverPreviewKind::Vehicle: return 0.220;
    case HoverPreviewKind::Weapon: return 0.180;
    case HoverPreviewKind::Wardrobe: return 0.150;
    default: return 0.0;
    }
}

std::optional<PreviewPose> preview_pose(const natives::Invoker& inv, vise::NativeHandle ped,
                                        HoverPreviewTarget target) {
    const auto cam = inv.call<vise::Vec3>(natives::hash::GET_GAMEPLAY_CAM_COORD);
    const auto rot = inv.call<vise::Vec3>(natives::hash::GET_GAMEPLAY_CAM_ROT, int32_t{2});
    const auto player = inv.call<vise::Vec3>(natives::hash::GET_ENTITY_COORDS, ped, true);
    if (!finite(cam) || !finite(rot) || !finite(player)) {
        return std::nullopt;
    }
    const float x = -std::sin(rot.z);
    const float y = std::cos(rot.z);
    if (target.kind == HoverPreviewKind::Weapon) {
        const float reach = 1.8f * std::cos(rot.x);
        vise::Vec3 pos{cam.x + x * reach, cam.y + y * reach, cam.z + 1.8f * std::sin(rot.x)};
        if (std::hypot(pos.x - player.x, pos.y - player.y, pos.z - (player.z + 0.9f)) < 0.75f) {
            pos.x += y * 0.8f;
            pos.y -= x * 0.8f;
        }
        return PreviewPose{pos, rot.z};
    }

    natives::AlignedVec3 min_bounds{}, max_bounds{};
    inv.call<void>(natives::hash::GET_MODEL_DIMENSIONS, target.hash, &min_bounds, &max_bounds);
    const float radius = std::hypot(std::max(std::abs(min_bounds.x), std::abs(max_bounds.x)),
                                    std::max(std::abs(min_bounds.y), std::abs(max_bounds.y)));
    if (!std::isfinite(radius) || radius > 30.0f || !std::isfinite(min_bounds.z)) {
        return std::nullopt;
    }
    const float distance = std::max(6.5f, radius + 2.0f);
    // Shift the 3D hover vehicle into the open right half of the viewport so the
    // player character standing at center-screen does not occlude the vehicle or
    // spoil silent 2D thumbnail captures. Fall back to centered probe if uneven.
    const float right_offset = std::clamp(radius * 0.45f, 1.35f, 2.80f);
    auto try_ground = [&](float side_shift) -> std::optional<PreviewPose> {
        const vise::Vec3 probe{
            player.x + x * distance + y * side_shift,
            player.y + y * distance - x * side_shift,
            player.z + 2.5f,
        };
        float ground = 0.0f;
        natives::AlignedVec3 normal{};
        if (!inv.call<bool>(natives::hash::GET_GROUND_Z_AND_NORMAL, probe, &ground, &normal) ||
            !std::isfinite(ground) || ground < player.z - 5.0f || ground > probe.z) {
            return std::nullopt;
        }
        return PreviewPose{{probe.x, probe.y, ground + std::max(0.0f, -min_bounds.z) + 0.12f}, rot.z};
    };
    if (auto right_pose = try_ground(right_offset)) {
        return right_pose;
    }
    return try_ground(0.0f);
}

bool project_world_to_screen(const natives::Invoker& inv,
                             vise::Vec3 world_pos,
                             float& out_sx,
                             float& out_sy) noexcept {
    if (!finite(world_pos)) {
        return false;
    }
    alignas(8) uint64_t sx_cell = 0u;
    alignas(8) uint64_t sy_cell = 0u;
    if (!inv.call<bool>(natives::hash::GET_SCREEN_COORD_FROM_WORLD_COORD,
                        world_pos, &sx_cell, &sy_cell)) {
        return false;
    }
    const float sx = std::bit_cast<float>(static_cast<uint32_t>(sx_cell & 0xFFFFFFFFu));
    const float sy = std::bit_cast<float>(static_cast<uint32_t>(sy_cell & 0xFFFFFFFFu));
    if (!std::isfinite(sx) || !std::isfinite(sy)) {
        return false;
    }
    out_sx = sx;
    out_sy = sy;
    return true;
}

bool compute_vehicle_screen_crop(const natives::Invoker& inv,
                                 vise::NativeHandle ped,
                                 uint64_t model_hash,
                                 vise::Vec3 entity_pos,
                                 float heading_rad,
                                 art::CropRectNormalized& out_crop) noexcept {
    if (model_hash == 0u || !finite(entity_pos) || !std::isfinite(heading_rad)) {
        return false;
    }
    natives::AlignedVec3 min_b{}, max_b{};
    inv.call<void>(natives::hash::GET_MODEL_DIMENSIONS, model_hash, &min_b, &max_b);
    if (!std::isfinite(min_b.x) || !std::isfinite(max_b.x) ||
        !std::isfinite(min_b.y) || !std::isfinite(max_b.y) ||
        !std::isfinite(min_b.z) || !std::isfinite(max_b.z) ||
        max_b.x <= min_b.x || max_b.y <= min_b.y || max_b.z <= min_b.z) {
        return false;
    }

    const float cos_h = std::cos(heading_rad);
    const float sin_h = std::sin(heading_rad);
    const float xs[2] = {min_b.x, max_b.x};
    const float ys[2] = {min_b.y, max_b.y};
    const float zs[2] = {min_b.z, max_b.z};

    float u_min = 1e9f;
    float v_min = 1e9f;
    float u_max = -1e9f;
    float v_max = -1e9f;
    int projected = 0;
    for (float lx : xs) {
        for (float ly : ys) {
            for (float lz : zs) {
                const vise::Vec3 corner{
                    entity_pos.x + lx * cos_h - ly * sin_h,
                    entity_pos.y + lx * sin_h + ly * cos_h,
                    entity_pos.z + lz,
                };
                float sx = 0.0f;
                float sy = 0.0f;
                if (project_world_to_screen(inv, corner, sx, sy)) {
                    u_min = std::min(u_min, sx);
                    v_min = std::min(v_min, sy);
                    u_max = std::max(u_max, sx);
                    v_max = std::max(v_max, sy);
                    ++projected;
                }
            }
        }
    }
    if (projected < 6) {
        return false;
    }
    u_min = std::clamp(u_min, 0.0f, 1.0f);
    v_min = std::clamp(v_min, 0.0f, 1.0f);
    u_max = std::clamp(u_max, 0.0f, 1.0f);
    v_max = std::clamp(v_max, 0.0f, 1.0f);
    const float bw = u_max - u_min;
    const float bh = v_max - v_min;
    const float cx = 0.5f * (u_min + u_max);
    const float cy = 0.5f * (v_min + v_max);
    if (bw < 0.08f || bh < 0.05f || bw > 0.90f || bh > 0.90f) {
        return false;
    }
    // Avoid capturing while the vehicle is behind the left-side menu column.
    if (cx < 0.28f) {
        return false;
    }

    // Reject if the player character stands directly in front of the vehicle center.
    const auto cam = inv.call<vise::Vec3>(natives::hash::GET_GAMEPLAY_CAM_COORD);
    const auto player = inv.call<vise::Vec3>(natives::hash::GET_ENTITY_COORDS, ped, true);
    if (finite(cam) && finite(player)) {
        const float cam_to_ped = std::hypot(player.x - cam.x, player.y - cam.y, player.z - cam.z);
        const float cam_to_car = std::hypot(entity_pos.x - cam.x, entity_pos.y - cam.y, entity_pos.z - cam.z);
        if (cam_to_ped < cam_to_car) {
            const float inner_u0 = cx - bw * 0.32f;
            const float inner_u1 = cx + bw * 0.32f;
            const float inner_v0 = cy - bh * 0.35f;
            const float inner_v1 = cy + bh * 0.35f;
            for (float z_off : {0.45f, 1.10f}) {
                float px = 0.0f;
                float py = 0.0f;
                if (project_world_to_screen(inv, {player.x, player.y, player.z + z_off}, px, py)) {
                    if (px >= inner_u0 && px <= inner_u1 && py >= inner_v0 && py <= inner_v1) {
                        return false;
                    }
                }
            }
        }
    }

    // Add 16% framing margin around the tight vehicle bounding box.
    const float pad_u = bw * 0.16f;
    const float pad_v = bh * 0.16f;
    out_crop.u0 = std::clamp(u_min - pad_u, 0.0f, 1.0f);
    out_crop.v0 = std::clamp(v_min - pad_v, 0.0f, 1.0f);
    out_crop.u1 = std::clamp(u_max + pad_u, 0.0f, 1.0f);
    out_crop.v1 = std::clamp(v_max + pad_v, 0.0f, 1.0f);
    return (out_crop.u1 > out_crop.u0 + 0.04f) && (out_crop.v1 > out_crop.v0 + 0.03f);
}

bool submit_preview_entity(const natives::Invoker& inv, HoverPreviewTarget target,
                           vise::Vec3 pos, float heading, scarlett::AsyncEntityTask& task,
                           bool& transient_retry) noexcept {
    transient_retry = false;
    if (target.kind == HoverPreviewKind::Vehicle) {
        const auto plan = plan_vehicle_preview_create(target);
        std::string reason;
        if (scarlett::submit_vehicle_create_task(
                inv, plan.create_key, pos, heading, task, &reason, plan.preset_hash_mode)) {
            return true;
        }
        transient_retry = scarlett::is_transient_task_token_reason(reason);
        return false;
    }
    if (scarlett::submit_weapon_object_task(inv, static_cast<uint32_t>(target.hash), pos, heading, task)) {
        return true;
    }
    transient_retry = scarlett::async_task_spawner_ready();
    return false;
}

} // namespace

VehiclePreviewCreatePlan plan_vehicle_preview_create(HoverPreviewTarget target) noexcept {
    if (target.kind != HoverPreviewKind::Vehicle) {
        return {};
    }
    const uint32_t preset = target.vehicle_preset();
    if (preset == 0u) {
        return {target.hash, false, false};
    }
    if (factory::is_other_kit_preset(preset)) {
        return {static_cast<uint64_t>(preset), true, false};
    }
    return {target.hash, false, true};
}

bool gameplay_ped_ready(const natives::Invoker& inv, vise::NativeHandle ped) noexcept {
    return exists(inv, ped) &&
           inactive(inv, vise::natives::ANIMSCENE::_IS_CUTSCENE_PLAYING) &&
           inactive(inv, natives::hash::IS_PLAYER_SWITCH_IN_PROGRESS);
}

uint32_t capture_ped_appearance(const natives::Invoker& inv, vise::NativeHandle ped) noexcept {
    vise::NativeCall request{};
    if (!inv.call_raw(natives::hash::REQUEST_OUTFIT_COLLECTION, request) || request.ctx.return_count == 0u) {
        return kNoCollection;
    }
    const uint32_t collection = request.return_u32();
    if (!natives::is_valid_outfit_collection(collection)) {
        return kNoCollection;
    }
    if (inv.call<bool>(natives::hash::COPY_APPEARANCE_OF_PED_TO_COLL, ped, collection) ||
        inv.call<bool>(natives::hash::COPY_PED_OUTFIT_TO_COLLECTION, ped, collection)) {
        return collection;
    }
    inv.call<void>(natives::hash::RELEASE_OUTFIT_COLLECTION, collection);
    return kNoCollection;
}

bool apply_ped_appearance(const natives::Invoker& inv, vise::NativeHandle ped, uint32_t collection) noexcept {
    return inv.call<bool>(natives::hash::FORCE_APPLY_OUTFIT_AND_OV_FROM_COLL,
                          collection, uint64_t{0}, ped, uint64_t{0}, uint64_t{0}, uint32_t{0}) ||
           inv.call<bool>(natives::hash::FORCE_APPLY_OUTFIT_FROM_COLL,
                          collection, uint64_t{0}, ped, uint32_t{0});
}

HoverPreview::HoverPreview() noexcept
    : HoverPreview({&submit_preview_entity, &scarlett::poll_async_entity_task}) {}

void HoverPreview::release_model(const natives::Invoker& inv) {
    if (requested_model_ != 0u) {
        inv.call<void>(natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED, requested_model_);
        requested_model_ = 0u;
    }
}

void HoverPreview::set_prewarm_vehicle_page(const natives::Invoker& inv, std::string_view page_id) {
    uint64_t page_model = 0u;
    constexpr std::string_view kVersionsPrefix = "veh_versions_";
    if (page_id.starts_with(kVersionsPrefix) && page_id.size() > kVersionsPrefix.size()) {
        const std::string_view model_name = page_id.substr(kVersionsPrefix.size());
        if (factory::find_model(model_name) != nullptr) {
            page_model = natives::model_hash64(model_name);
        }
    }
    if (page_model == prewarm_page_model_hash_) {
        return;
    }
    prewarm_page_model_hash_ = page_model;
    const bool keeping_selected =
        selection_.target.kind == HoverPreviewKind::Vehicle &&
        selection_.target.hash != 0u &&
        selection_.target.hash == prewarm_model_hash_;
    if (prewarm_model_hash_ != 0u && prewarm_model_hash_ != page_model && !keeping_selected) {
        release_prewarmed_presets(inv);
    }
}

void HoverPreview::prewarm_preset_now(const natives::Invoker& inv, uint32_t preset) {
    if (preset == 0u) {
        return;
    }
    prewarm_queue_.erase(
        std::remove(prewarm_queue_.begin(), prewarm_queue_.end(), preset),
        prewarm_queue_.end());
    if (auto it = std::find(prewarmed_presets_.begin(), prewarmed_presets_.end(), preset);
        it != prewarmed_presets_.end()) {
        std::rotate(it, it + 1, prewarmed_presets_.end());
        return;
    }
    if (prewarmed_presets_.size() >= kMaxPrewarmedPresets) {
        // Keep cross-kit presets resident over plain own-kit entries when evicting.
        auto evict_it = std::find_if(prewarmed_presets_.begin(), prewarmed_presets_.end(),
                                     [](uint32_t hash) { return !factory::is_other_kit_preset(hash); });
        if (evict_it == prewarmed_presets_.end()) {
            evict_it = prewarmed_presets_.begin();
        }
        const uint32_t evicted = *evict_it;
        prewarmed_presets_.erase(evict_it);
        inv.call<void>(kNativeReleaseItemAsset, evicted);
    }
    inv.call<void>(kNativePreloadModItemAsset, preset);
    prewarmed_presets_.push_back(preset);
}

void HoverPreview::ensure_vehicle_prewarm(const natives::Invoker& inv,
                                          uint64_t model_hash,
                                          uint32_t active_preset) {
    if (model_hash == 0u) {
        return;
    }
    if (prewarm_model_hash_ != model_hash) {
        release_prewarmed_presets(inv);
        prewarm_model_hash_ = model_hash;
        const auto* cat = find_catalog_vehicle_by_hash(model_hash);
        const auto* fm = (cat != nullptr) ? factory::find_model(cat->model) : nullptr;
        if (fm != nullptr && fm->count > 0u) {
            auto enqueue_unique = [&](uint32_t preset) {
                if (preset == 0u || prewarm_queue_.size() >= kMaxPrewarmedPresets) {
                    return;
                }
                if (std::find(prewarm_queue_.begin(), prewarm_queue_.end(), preset) ==
                    prewarm_queue_.end()) {
                    prewarm_queue_.push_back(preset);
                }
            };
            // Priority 1: every cross-kit (kFlagOtherKit) preset on this model (at most 9 in 1.0.2.1).
            for (std::size_t i = fm->first; i < fm->first + fm->count; ++i) {
                if (factory::versions[i].is_other_kit()) {
                    enqueue_unique(factory::versions[i].preset);
                }
            }
            // Priority 2: standout presets on this model.
            for (std::size_t i = fm->first; i < fm->first + fm->count; ++i) {
                if (factory::versions[i].is_standout() && !factory::versions[i].is_other_kit()) {
                    enqueue_unique(factory::versions[i].preset);
                }
            }
            // Priority 3: nearby presets outward from the currently selected preset (or top of list).
            std::size_t anchor = 0u;
            if (active_preset != 0u) {
                for (std::size_t rel = 0u; rel < fm->count; ++rel) {
                    if (factory::versions[fm->first + rel].preset == active_preset) {
                        anchor = rel;
                        break;
                    }
                }
            }
            for (std::size_t delta = 0u;
                 delta < fm->count && prewarm_queue_.size() < kMaxPrewarmedPresets;
                 ++delta) {
                if (anchor + delta < fm->count) {
                    enqueue_unique(factory::versions[fm->first + anchor + delta].preset);
                }
                if (delta > 0u && delta <= anchor) {
                    enqueue_unique(factory::versions[fm->first + anchor - delta].preset);
                }
            }
        }
    }
    if (active_preset != 0u) {
        prewarm_preset_now(inv, active_preset);
    }
}

void HoverPreview::pump_preset_prewarm(const natives::Invoker& inv) {
    std::size_t budget = kPrewarmPresetsPerTick;
    while (budget > 0u && !prewarm_queue_.empty() &&
           prewarmed_presets_.size() < kMaxPrewarmedPresets) {
        const uint32_t next = prewarm_queue_.front();
        prewarm_queue_.erase(prewarm_queue_.begin());
        if (next == 0u ||
            std::find(prewarmed_presets_.begin(), prewarmed_presets_.end(), next) !=
                prewarmed_presets_.end()) {
            continue;
        }
        inv.call<void>(kNativePreloadModItemAsset, next);
        prewarmed_presets_.push_back(next);
        --budget;
    }
}

void HoverPreview::release_prewarmed_presets(const natives::Invoker& inv) {
    for (const uint32_t preset : prewarmed_presets_) {
        if (preset != 0u) {
            inv.call<void>(kNativeReleaseItemAsset, preset);
        }
    }
    prewarmed_presets_.clear();
    prewarm_queue_.clear();
    prewarm_model_hash_ = 0u;
}

void HoverPreview::delete_entity(const natives::Invoker& inv, HoverPreviewKind kind,
                                 vise::NativeHandle entity) {
    if (!exists(inv, entity)) {
        return;
    }
    inv.call<void>(natives::hash::SET_ENTITY_AS_MISSION_ENTITY, entity, true, true);
    if (kind == HoverPreviewKind::Vehicle) {
        natives::delete_vehicle_safe(inv, entity);
    } else {
        natives::delete_entity_safe(inv, entity);
    }
}

void HoverPreview::discard_staging_entity(const natives::Invoker& inv) {
    if (staging_entity_.valid()) {
        delete_entity(inv, HoverPreviewKind::Vehicle, staging_entity_);
        staging_entity_ = {};
    }
    preset_settle_ticks_ = 0;
}

void HoverPreview::reset_active_entity_state() noexcept {
    entity_ = {};
    entity_kind_ = HoverPreviewKind::None;
    entity_model_ = 0u;
    entity_applied_preset_ = 0u;
    entity_is_other_kit_ = false;
    entity_visible_ = false;
    entity_pos_ = {};
    entity_has_pos_ = false;
    pending_inplace_preset_ = 0u;
    inplace_debounce_ = 0.0;
    inplace_reapply_timer_ = 0.0;
}

void HoverPreview::clear_entity(const natives::Invoker& inv, bool keep_model) {
    cancel_auto_capture(inv);
    discard_staging_entity(inv);
    if (entity_.valid()) {
        const HoverPreviewKind kind =
            entity_kind_ != HoverPreviewKind::None ? entity_kind_ : selection_.target.kind;
        delete_entity(inv, kind, entity_);
    }
    reset_active_entity_state();
    if (!keep_model) {
        release_model(inv);
    }
    preset_settle_ticks_ = 0;
    // Keep ownership of any submitted task until the result can be deleted.
    phase_ = Phase::Debounce;
    debounce_started_ = false;
    elapsed_ = 0.0;
}

bool HoverPreview::retire_current_task(const natives::Invoker& inv) {
    if (!task_.active) {
        task_target_ = {};
        task_preset_hash_mode_ = false;
        task_for_staging_ = false;
        return true;
    }
    poll_abandoned_tasks(inv);
    if (abandoned_tasks_.size() < kMaxAbandonedPreviewTasks) {
        abandoned_tasks_.push_back(AbandonedTask{task_, task_target_.kind});
        task_ = {};
        task_target_ = {};
        task_preset_hash_mode_ = false;
        task_for_staging_ = false;
        return true;
    }
    // Drain full: keep task_ in place so its pinned holder is never overwritten.
    return false;
}

void HoverPreview::poll_abandoned_tasks(const natives::Invoker& inv) {
    for (auto it = abandoned_tasks_.begin(); it != abandoned_tasks_.end();) {
        if (!it->task.active) {
            it = abandoned_tasks_.erase(it);
            continue;
        }
        vise::NativeHandle abandoned{};
        bool refused = false;
        const int rc = tasks_.poll(it->task, abandoned, refused);
        if (rc == 0) {
            ++it;
            continue;
        }
        if (rc > 0 && abandoned.valid()) {
            delete_entity(inv, it->kind, abandoned);
        }
        it = abandoned_tasks_.erase(it);
    }
}

void HoverPreview::configure_preview_entity(const natives::Invoker& inv, HoverPreviewKind kind,
                                            vise::NativeHandle entity) const {
    inv.call<void>(natives::hash::SET_ENTITY_AS_MISSION_ENTITY, entity, true, true);
    inv.call<void>(natives::hash::FREEZE_ENTITY_POSITION, entity, true);
    inv.call<void>(natives::hash::SET_ENTITY_COLLISION, entity, false, false, false);
    inv.call<void>(natives::hash::SET_ENTITY_INVINCIBLE, entity, true);
    if (kind == HoverPreviewKind::Vehicle) {
        inv.call<void>(natives::hash::SET_VEHICLE_GRAVITY, entity, false);
        inv.call<void>(natives::hash::SET_VEHICLE_DOORS_LOCKED, entity, int32_t{2});
    }
}

void HoverPreview::cancel_auto_capture(const natives::Invoker& inv) {
    if ((auto_capture_solid_ticks_ > 0 || auto_capture_in_flight_) &&
        entity_.valid() && entity_visible_ && exists(inv, entity_)) {
        inv.call<void>(natives::hash::SET_ENTITY_ALPHA, entity_, int32_t{200}, false);
    }
    visible_settle_sec_ = 0.0;
    auto_capture_solid_ticks_ = 0;
    auto_capture_in_flight_ = false;
    auto_capture_preset_ = 0u;
    auto_capture_job_seq_ = 0u;
}

void HoverPreview::poll_auto_capture(const natives::Invoker& inv,
                                     vise::NativeHandle ped,
                                     double dt) {
    if (auto_capture_cooldown_ > 0.0) {
        auto_capture_cooldown_ = std::max(0.0, auto_capture_cooldown_ - dt);
    }
    if (capture_worker_ != nullptr && auto_capture_in_flight_) {
        PresetCaptureResult res{};
        if (capture_worker_->take_preset_result(res)) {
            const bool ours = (res.seq == auto_capture_job_seq_);
            auto_capture_in_flight_ = false;
            auto_capture_solid_ticks_ = 0;
            auto_capture_preset_ = 0u;
            auto_capture_job_seq_ = 0u;
            if (entity_.valid() && entity_visible_ && exists(inv, entity_)) {
                inv.call<void>(natives::hash::SET_ENTITY_ALPHA, entity_, int32_t{200}, false);
            }
            if (ours && res.ok) {
                ++auto_capture_count_;
            } else {
                auto_capture_cooldown_ = kAutoCaptureRetryCooldown;
            }
        }
        return;
    }

    if (!auto_capture_enabled_ || capture_worker_ == nullptr ||
        phase_ != Phase::Visible || !entity_.valid() || !entity_visible_ ||
        entity_kind_ != HoverPreviewKind::Vehicle || !entity_has_pos_ ||
        entity_applied_preset_ == 0u ||
        pending_inplace_preset_ != 0u || inplace_reapply_timer_ > 0.0) {
        if (auto_capture_solid_ticks_ > 0) {
            cancel_auto_capture(inv);
        }
        return;
    }

    const uint32_t preset = entity_applied_preset_;
    if (art::global_preset_preview_store().tier(preset) != art::PresetCaptureTier::None ||
        art::has_official_preset_picture(preset)) {
        if (auto_capture_solid_ticks_ > 0) {
            cancel_auto_capture(inv);
        }
        return;
    }

    if (auto_capture_solid_ticks_ > 0) {
        if (auto_capture_preset_ != preset) {
            cancel_auto_capture(inv);
            return;
        }
        if (auto_capture_solid_ticks_ < kAutoCaptureSolidTicks) {
            ++auto_capture_solid_ticks_;
            return;
        }
        art::CropRectNormalized crop{};
        if (!compute_vehicle_screen_crop(inv, ped, entity_model_, entity_pos_, heading_, crop)) {
            cancel_auto_capture(inv);
            auto_capture_cooldown_ = kAutoCaptureRetryCooldown;
            return;
        }
        const uint64_t seq = capture_worker_->request_preset_capture(
            preset, art::PresetCaptureTier::AutoSnap, crop);
        if (seq != 0u) {
            auto_capture_in_flight_ = true;
            auto_capture_job_seq_ = seq;
        } else {
            cancel_auto_capture(inv);
            auto_capture_cooldown_ = 0.25;
        }
        return;
    }

    visible_settle_sec_ += dt;
    if (visible_settle_sec_ < kAutoCaptureSettleDelay || auto_capture_cooldown_ > 0.0 ||
        capture_worker_->is_busy()) {
        return;
    }

    art::CropRectNormalized probe_crop{};
    if (!compute_vehicle_screen_crop(inv, ped, entity_model_, entity_pos_, heading_, probe_crop)) {
        auto_capture_cooldown_ = 0.50;
        return;
    }

    // Pulse opaque for 2 ticks (~33 ms) with turntable paused so the silent
    // background capture has zero semi-transparent dithering or motion blur.
    inv.call<void>(natives::hash::SET_ENTITY_ALPHA, entity_, int32_t{255}, false);
    auto_capture_solid_ticks_ = 1;
    auto_capture_preset_ = preset;
}

void HoverPreview::promote_to_active_vehicle(const natives::Invoker& inv,
                                             vise::NativeHandle new_entity,
                                             uint64_t model_hash,
                                             uint32_t applied_preset,
                                             bool is_other_kit,
                                             vise::Vec3 spawn_pos) {
    const vise::NativeHandle old_entity = entity_;
    const HoverPreviewKind old_kind =
        entity_kind_ != HoverPreviewKind::None ? entity_kind_ : HoverPreviewKind::Vehicle;
    const bool swapping_live = old_entity.valid() && !same_handle(old_entity, new_entity);
    const vise::Vec3 target_pos = finite(spawn_pos) ? spawn_pos : entity_pos_;
    if (swapping_live && finite(target_pos)) {
        inv.call<void>(natives::hash::SET_ENTITY_COORDS_NO_OFFSET,
                       new_entity, target_pos, false, false, false, 0.0f);
    }
    inv.call<void>(natives::hash::SET_ENTITY_HEADING, new_entity, heading_);
    inv.call<void>(natives::hash::SET_ENTITY_ALPHA, new_entity, int32_t{200}, false);
    inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, new_entity, true);
    if (swapping_live) {
        if (exists(inv, old_entity)) {
            inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, old_entity, false);
            inv.call<void>(natives::hash::SET_ENTITY_ALPHA, old_entity, int32_t{0}, false);
            delete_entity(inv, old_kind, old_entity);
        }
        ++double_buffer_swap_count_;
    }
    if (same_handle(staging_entity_, new_entity)) {
        staging_entity_ = {};
    }
    entity_ = new_entity;
    entity_kind_ = HoverPreviewKind::Vehicle;
    entity_model_ = model_hash;
    entity_applied_preset_ = applied_preset;
    entity_is_other_kit_ = is_other_kit;
    entity_visible_ = true;
    entity_pos_ = target_pos;
    entity_has_pos_ = finite(target_pos);
    pending_inplace_preset_ = 0u;
    inplace_debounce_ = 0.0;
    inplace_reapply_timer_ =
        (applied_preset != 0u && !is_other_kit) ? kInPlacePresetReapplyDelay : 0.0;
    visible_settle_sec_ = 0.0;
    auto_capture_solid_ticks_ = 0;
    auto_capture_in_flight_ = false;
    auto_capture_preset_ = 0u;
    auto_capture_job_seq_ = 0u;
    ++preview_count_;
    phase_ = Phase::Visible;
}

bool HoverPreview::try_submit_vehicle(const natives::Invoker& inv,
                                      vise::NativeHandle ped,
                                      HoverPreviewTarget target) {
    const bool for_staging =
        entity_.valid() && entity_visible_ &&
        entity_kind_ == HoverPreviewKind::Vehicle &&
        entity_model_ == target.hash;
    std::optional<PreviewPose> pose;
    if (for_staging && entity_has_pos_ && finite(entity_pos_)) {
        const auto player = inv.call<vise::Vec3>(natives::hash::GET_ENTITY_COORDS, ped, true);
        if (!finite(player)) {
            pose = PreviewPose{entity_pos_, heading_};
        } else {
            const float dist = std::hypot(entity_pos_.x - player.x, entity_pos_.y - player.y,
                                          entity_pos_.z - player.z);
            if (dist >= 4.0f && dist <= 25.0f) {
                pose = PreviewPose{entity_pos_, heading_};
            }
        }
    }
    if (!pose) {
        pose = preview_pose(inv, ped, target);
    }
    const float spawn_heading =
        (pose && turntable_model_ == target.hash)
            ? heading_
            : (pose ? pose->heading : 0.0f);
    bool transient_retry = false;
    if (pose && tasks_.submit(inv, target, pose->position, spawn_heading, task_, transient_retry)) {
        task_target_ = target;
        task_preset_hash_mode_ = plan_vehicle_preview_create(target).preset_hash_mode;
        task_for_staging_ = for_staging;
        task_spawn_pos_ = pose->position;
        heading_ = spawn_heading;
        turntable_model_ = target.hash;
        phase_ = Phase::Creating;
        return true;
    }
    if (pose && transient_retry) {
        if (phase_ != Phase::Submitting) {
            elapsed_ = 0.0;
        }
        phase_ = Phase::Submitting;
        return true;
    }
    clear_entity(inv, false);
    release_prewarmed_presets(inv);
    phase_ = Phase::Finished;
    return false;
}

void HoverPreview::strip_previewed_wardrobe(const natives::Invoker& inv,
                                            vise::NativeHandle ped,
                                            const std::vector<uint32_t>& categories,
                                            const std::vector<uint32_t>& items) {
    bool did_strip = false;
    // FORCE_APPLY_OUTFIT_* calls LookFillItem (0x02772770, flags=0), which preserves
    // non-overwritten MetaPed slots. Strip any previewed MetaPed categories (e.g. hoodies,
    // hats, jackets, masks) BEFORE restoring the captured pre-preview appearance so preview
    // layers never stay stuck on top of the original outfit.
    if (!categories.empty() && scarlett::game_image_base() != 0u) {
        if (scarlett::remove_ped_metaped_categories(inv, ped, categories.data(), categories.size())) {
            did_strip = true;
        }
    }
    for (const uint32_t item : items) {
        if (item != 0u) {
            inv.call<void>(natives::hash::REMOVE_OUTFIT_KIT_FROM_PED, ped, item);
            did_strip = true;
        }
    }
    if (did_strip) {
        ++strip_count_;
    }
}

bool HoverPreview::restore_appearance(const natives::Invoker& inv) {
    bool restored_now = false;
    std::vector<uint32_t> saved_restore_items;
    std::vector<uint32_t> saved_strip_categories;
    std::vector<uint32_t> saved_strip_items;
    if (appearance_changed_) {
        if (exists(inv, owner_)) {
            const bool live_restore =
                scarlett::game_image_base() != 0u && saved_outfit_items_captured_;
            if (live_restore) {
                // Collect every originally worn catalog item whose body slot conflicted with
                // any category touched by preview (e.g. original T-Shirt / Shirt / Tank Top
                // before hovering Hoodies).
                std::vector<uint16_t> restored_cat_indices;
                for (const uint32_t worn_hash : saved_outfit_items_) {
                    const auto* worn_ci = wardrobe_catalog::find_wardrobe_item(worn_hash);
                    if (worn_ci == nullptr) {
                        continue;
                    }
                    bool conflicted = false;
                    for (const uint16_t pcat : previewed_category_indices_) {
                        if (wardrobe_logic::wardrobe_categories_conflict(worn_ci->category_idx, pcat) ||
                            wardrobe_logic::wardrobe_categories_conflict(pcat, worn_ci->category_idx)) {
                            conflicted = true;
                            break;
                        }
                    }
                    if (conflicted) {
                        if (std::find(saved_restore_items.begin(), saved_restore_items.end(), worn_hash) ==
                            saved_restore_items.end()) {
                            saved_restore_items.push_back(worn_hash);
                        }
                        if (std::find(restored_cat_indices.begin(), restored_cat_indices.end(),
                                      worn_ci->category_idx) == restored_cat_indices.end()) {
                            restored_cat_indices.push_back(worn_ci->category_idx);
                        }
                    }
                }
                // Strip ONLY the previewed category's own MetaPed slot if the ped was NOT
                // originally wearing an item in that exact category (e.g. strip `hoodies`
                // without stripping `tshirts` or `tanktops`).
                for (const uint16_t pcat : previewed_category_indices_) {
                    if (std::find(restored_cat_indices.begin(), restored_cat_indices.end(), pcat) ==
                        restored_cat_indices.end()) {
                        wardrobe_logic::append_own_metaped_categories_for_wardrobe_category(
                            pcat, saved_strip_categories);
                    }
                }
                // Dress original items first so there is zero naked flash frame, then clear
                // any leftover preview-only MetaPed category and re-apply from cache.
                if (!saved_restore_items.empty()) {
                    (void)scarlett::dress_ped_live_items(
                        inv, owner_, saved_restore_items.data(), saved_restore_items.size());
                }
                if (!saved_strip_categories.empty()) {
                    if (scarlett::remove_ped_metaped_categories(
                            inv, owner_, saved_strip_categories.data(), saved_strip_categories.size())) {
                        ++strip_count_;
                    }
                    if (!saved_restore_items.empty()) {
                        (void)scarlett::dress_ped_live_items(
                            inv, owner_, saved_restore_items.data(), saved_restore_items.size());
                    }
                }
                // If the previewed item wasn't in our catalog (or had no MetaPed category map),
                // fall back to removing the kit hash and re-applying the captured collection.
                if (saved_restore_items.empty() && saved_strip_categories.empty()) {
                    saved_strip_items = previewed_items_;
                    strip_previewed_wardrobe(inv, owner_, {}, saved_strip_items);
                    (void)apply_ped_appearance(inv, owner_, appearance_);
                }
                restored_now = true;
                ++restore_count_;
            } else {
                // Offline / non-live path (or variant preview without live MetaPed dressing).
                strip_previewed_wardrobe(inv, owner_, {}, previewed_items_);
                if (!apply_ped_appearance(inv, owner_, appearance_)) {
                    return false;
                }
                saved_strip_items = previewed_items_;
                restored_now = true;
                ++restore_count_;
            }
        }
        previewed_category_indices_.clear();
        previewed_categories_.clear();
        previewed_items_.clear();
        appearance_changed_ = false;
    }
    if (release_appearance_after_restore_) {
        if (restored_now && natives::is_valid_outfit_collection(appearance_)) {
            if (!saved_restore_items.empty() || !saved_strip_categories.empty() ||
                !saved_strip_items.empty()) {
                pending_restore_reapply_.active = true;
                pending_restore_reapply_.owner = owner_;
                pending_restore_reapply_.collection = appearance_;
                pending_restore_reapply_.restore_items = std::move(saved_restore_items);
                pending_restore_reapply_.strip_categories = std::move(saved_strip_categories);
                pending_restore_reapply_.strip_items = std::move(saved_strip_items);
                pending_restore_reapply_.remaining_seconds = kWardrobeRestoreReapplyDelay;
            }
            defer_collection_release(inv, appearance_);
            appearance_ = kNoCollection;
            appearance_changed_ = false;
            release_appearance_after_restore_ = false;
            saved_outfit_items_.clear();
            saved_outfit_items_captured_ = false;
        } else {
            release_appearance(inv);
        }
    }
    return true;
}

void HoverPreview::poll_restore_reapply(const natives::Invoker& inv, double dt) {
    if (!pending_restore_reapply_.active) {
        return;
    }
    const double step = (std::isfinite(dt) && dt > 0.0) ? dt : 0.0;
    pending_restore_reapply_.remaining_seconds -= step;
    if (pending_restore_reapply_.remaining_seconds > 0.0) {
        return;
    }
    PendingRestoreReapply pending = std::move(pending_restore_reapply_);
    pending_restore_reapply_ = {};
    // Catch any async dress_ped_live_items stream completion that landed after exiting preview.
    if (appearance_changed_ || activated_ || selection_.target.kind == HoverPreviewKind::Wardrobe ||
        !exists(inv, pending.owner)) {
        return;
    }
    if (scarlett::game_image_base() != 0u &&
        (!pending.restore_items.empty() || !pending.strip_categories.empty())) {
        if (!pending.strip_categories.empty()) {
            if (scarlett::remove_ped_metaped_categories(
                    inv, pending.owner, pending.strip_categories.data(),
                    pending.strip_categories.size())) {
                ++strip_count_;
            }
        }
        if (!pending.restore_items.empty()) {
            (void)scarlett::dress_ped_live_items(
                inv, pending.owner, pending.restore_items.data(), pending.restore_items.size());
        }
    } else {
        strip_previewed_wardrobe(inv, pending.owner, {}, pending.strip_items);
        if (natives::is_valid_outfit_collection(pending.collection)) {
            (void)apply_ped_appearance(inv, pending.owner, pending.collection);
        }
    }
    ++reapply_count_;
}

void HoverPreview::defer_collection_release(const natives::Invoker& inv, uint32_t handle) {
    enqueue_deferred_outfit_collection(deferred_collections_, handle, [&](uint32_t ready) {
        inv.call<void>(natives::hash::RELEASE_OUTFIT_COLLECTION, ready);
    });
}

void HoverPreview::poll_deferred_collections(const natives::Invoker& inv, double dt) {
    poll_deferred_outfit_collections(deferred_collections_, dt, [&](uint32_t ready) {
        inv.call<void>(natives::hash::RELEASE_OUTFIT_COLLECTION, ready);
    });
}

void HoverPreview::flush_deferred_collections(const natives::Invoker& inv) {
    flush_deferred_outfit_collections(deferred_collections_, [&](uint32_t ready) {
        inv.call<void>(natives::hash::RELEASE_OUTFIT_COLLECTION, ready);
    });
}

void HoverPreview::release_appearance(const natives::Invoker& inv) {
    if (natives::is_valid_outfit_collection(appearance_)) {
        inv.call<void>(natives::hash::RELEASE_OUTFIT_COLLECTION, appearance_);
    }
    appearance_ = kNoCollection;
    appearance_changed_ = false;
    release_appearance_after_restore_ = false;
    saved_outfit_items_.clear();
    saved_outfit_items_captured_ = false;
    previewed_category_indices_.clear();
    previewed_categories_.clear();
    previewed_items_.clear();
}

void HoverPreview::select(const natives::Invoker& inv, HoverPreviewSelection selection) {
    if (selection.target.kind == HoverPreviewKind::None || selection.target.hash == 0u) {
        selection = {};
    }
    if (selection == selection_) {
        return;
    }
    if (!activated_ &&
        phase_ != Phase::Finished &&
        (selection.target.kind == HoverPreviewKind::Vehicle ||
         selection.target.kind == HoverPreviewKind::Weapon) &&
        selection.target == selection_.target) {
        selection_ = selection;
        return;
    }
    const bool same_vehicle_model =
        !activated_ &&
        selection_.target.kind == HoverPreviewKind::Vehicle &&
        selection.target.kind == HoverPreviewKind::Vehicle &&
        selection.target.hash != 0u &&
        selection.target.hash == selection_.target.hash;
    if (same_vehicle_model) {
        const uint32_t next_preset = selection.target.vehicle_preset();
        const bool next_other_kit = next_preset != 0u && factory::is_other_kit_preset(next_preset);
        const bool has_live_entity =
            entity_.valid() && entity_visible_ &&
            entity_kind_ == HoverPreviewKind::Vehicle &&
            entity_model_ == selection.target.hash &&
            exists(inv, entity_);
        if (entity_.valid() && entity_visible_ && !has_live_entity) {
            reset_active_entity_state();
        }

        // Fast path 0: returned to the exact preset/kit already visible on the live turntable.
        if (has_live_entity &&
            entity_applied_preset_ == next_preset &&
            entity_is_other_kit_ == next_other_kit) {
            discard_staging_entity(inv);
            (void)retire_current_task(inv);
            pending_inplace_preset_ = 0u;
            inplace_debounce_ = 0.0;
            selection_ = selection;
            phase_ = Phase::Visible;
            return;
        }

        // Fast path 1A: apply in-place ONLY onto a 100% clean Stock vehicle (entity_applied_preset_ == 0).
        // Switching from an already-applied preset A -> preset B MUST use Fast path 3 (fresh double-buffered
        // vehicle) because RAGE9 locks livery/wheel/spoiler slots when APPLY_VEHICLE_PRESET_BY_HASH is
        // called twice on the same vehicle (or reset via default_preset in the same tick).
        if (has_live_entity && !entity_is_other_kit_ &&
            entity_applied_preset_ == 0u &&
            next_preset != 0u && !next_other_kit) {
            discard_staging_entity(inv);
            (void)retire_current_task(inv);
            selection_ = selection;
            pending_inplace_preset_ = next_preset;
            inplace_debounce_ = 0.0;
            inplace_reapply_timer_ = 0.0;
            phase_ = Phase::Visible;
            return;
        }

        // Fast path 1B: update target of an already-settling clean base vehicle (own-kit or stock).
        if (phase_ == Phase::SettlingPreset && !next_other_kit &&
            (staging_entity_.valid() || (entity_.valid() && !entity_visible_ && !entity_is_other_kit_))) {
            selection_ = selection;
            if (next_preset == 0u) {
                preset_settle_ticks_ = 0;
            }
            return;
        }

        // Fast path 2: coalesce own-kit/stock selection changes while a base vehicle task is already in flight.
        if (phase_ == Phase::Creating && task_.active && !task_preset_hash_mode_ && !next_other_kit) {
            selection_ = selection;
            task_target_ = selection.target;
            return;
        }

        // Fast path 2B: already creating this exact target in flight.
        if (phase_ == Phase::Creating && task_.active && task_target_ == selection.target) {
            selection_ = selection;
            return;
        }

        // Fast path 3: double-buffered seamless swap — keep the live vehicle visible & rotating
        // while the cross-kit or stock replacement builds/settles invisibly in the background.
        if (has_live_entity) {
            pending_inplace_preset_ = 0u;
            inplace_debounce_ = 0.0;
            inplace_reapply_timer_ = 0.0;
            discard_staging_entity(inv);
            (void)retire_current_task(inv);
            same_model_variant_switch_ = true;
            phase_ = Phase::Debounce;
            debounce_started_ = false;
            elapsed_ = 0.0;
            selection_ = selection;
            activated_ = false;
            return;
        }

        // Same model, no live visible car yet: keep the base model pinned and retire any obsolete task.
        const bool keep_model =
            selection.target.hash != 0u && selection.target.hash == requested_model_;
        clear_entity(inv, keep_model);
        (void)retire_current_task(inv);
        same_model_variant_switch_ = true;
        selection_ = selection;
        activated_ = false;
        return;
    }
    const bool keep_model =
        selection.target.kind == HoverPreviewKind::Vehicle &&
        selection.target.hash != 0u &&
        selection.target.hash == requested_model_;
    clear_entity(inv, keep_model);
    if (prewarm_model_hash_ != 0u &&
        (selection.target.kind != HoverPreviewKind::Vehicle ||
         selection.target.hash != prewarm_model_hash_) &&
        prewarm_page_model_hash_ != prewarm_model_hash_) {
        release_prewarmed_presets(inv);
    }
    if (!same_vehicle_model) {
        turntable_model_ = 0u;
    }
    same_model_variant_switch_ = same_vehicle_model;
    const bool leaving_wardrobe =
        selection.target.kind != HoverPreviewKind::Wardrobe ||
        selection.page_revision != selection_.page_revision;
    release_appearance_after_restore_ = release_appearance_after_restore_ || leaving_wardrobe;
    // On live 1.0.2.1, keep the previous preview item worn while scrolling directly between
    // items on the same wardrobe page so Jason/Lucia never flash naked between hovers.
    if (release_appearance_after_restore_ || scarlett::game_image_base() == 0u) {
        (void)restore_appearance(inv);
    }
    selection_ = selection;
    activated_ = false;
}

void HoverPreview::activate(const natives::Invoker& inv, HoverPreviewKind kind,
                            vise::NativeHandle ped, HoverPreviewTarget commit) {
    if (selection_.target.kind != kind) {
        return;
    }
    activated_ = true;
    turntable_model_ = 0u;
    same_model_variant_switch_ = false;
    clear_entity(inv, false);
    if (kind == HoverPreviewKind::Vehicle) {
        release_prewarmed_presets(inv);
    }
    if (appearance_changed_ && commit == selection_.target && same_ped(owner_, ped) &&
        gameplay_ped_ready(inv, ped) && !release_appearance_after_restore_) {
        pending_restore_reapply_ = {};
        release_appearance(inv);
    } else {
        release_appearance_after_restore_ = true;
        (void)restore_appearance(inv);
    }
}

void HoverPreview::preview_appearance(const natives::Invoker& inv, vise::NativeHandle ped) {
    const auto target = selection_.target;
    const auto item = static_cast<uint32_t>(target.hash);
    const uint32_t character = scarlett::resolve_ped_perschar_hash(inv, ped);
    const auto* catalog = wardrobe_catalog::find_wardrobe_item(item);
    if (character == 0u || wardrobe_logic::is_wardrobe_body_item(item) ||
        (catalog && !wardrobe_catalog::item_matches_gender(
            *catalog, character == scarlett::kPersCharJason, false))) {
        return;
    }
    if (!natives::is_valid_outfit_collection(appearance_)) {
        appearance_ = capture_ped_appearance(inv, ped);
    }
    if (!natives::is_valid_outfit_collection(appearance_)) {
        return;
    }
    if (!saved_outfit_items_captured_ && scarlett::game_image_base() != 0u) {
        saved_outfit_items_captured_ =
            scarlett::read_live_ped_outfit_items(inv, ped, saved_outfit_items_);
    }
    pending_restore_reapply_ = {};
    appearance_changed_ = true;
    if (item != 0u && std::find(previewed_items_.begin(), previewed_items_.end(), item) == previewed_items_.end()) {
        previewed_items_.push_back(item);
    }
    if (catalog != nullptr) {
        if (std::find(previewed_category_indices_.begin(), previewed_category_indices_.end(),
                      catalog->category_idx) == previewed_category_indices_.end()) {
            previewed_category_indices_.push_back(catalog->category_idx);
        }
        wardrobe_logic::append_own_metaped_categories_for_wardrobe_category(
            catalog->category_idx, previewed_categories_);
    }
    bool applied = false;
    if (target.variant == 0u && scarlett::game_image_base() != 0u) {
        applied = scarlett::dress_ped_live_items(inv, ped, &item, 1u);
        if (applied && catalog) {
            std::vector<uint32_t> conflicting;
            wardrobe_logic::append_conflicting_other_metaped_categories(catalog->category_idx, conflicting);
            if (!conflicting.empty() && scarlett::remove_ped_metaped_categories(
                    inv, ped, conflicting.data(), conflicting.size())) {
                applied = scarlett::dress_ped_live_items(inv, ped, &item, 1u);
            }
        }
    } else {
        const auto working = capture_ped_appearance(inv, ped);
        if (natives::is_valid_outfit_collection(working)) {
            const auto pair = natives::pack_outfit_item_pair(item, target.variant);
            applied = inv.call<bool>(natives::hash::INSERT_OUTFIT_COLLECTION_ITEM, working, pair) &&
                      apply_ped_appearance(inv, ped, working);
            if (applied) {
                defer_collection_release(inv, working);
            } else {
                inv.call<void>(natives::hash::RELEASE_OUTFIT_COLLECTION, working);
            }
        }
    }
    phase_ = applied ? Phase::Visible : Phase::Finished;
    if (applied) {
        ++preview_count_;
    } else {
        release_appearance_after_restore_ = true;
        (void)restore_appearance(inv);
    }
}

void HoverPreview::poll_entity(const natives::Invoker& inv) {
    if (!task_.active) {
        return;
    }
    vise::NativeHandle spawned{};
    bool refused = false;
    const auto result = tasks_.poll(task_, spawned, refused);
    if (result == 0) {
        return;
    }
    const bool for_staging = task_for_staging_;
    const HoverPreviewTarget completed_target = task_target_;
    const vise::Vec3 completed_pos = task_spawn_pos_;
    task_for_staging_ = false;
    if (phase_ != Phase::Creating) {
        delete_entity(inv, completed_target.kind, spawned);
        return;
    }
    if (result < 0 || !exists(inv, spawned)) {
        if (for_staging) {
            clear_entity(inv, false);
            release_prewarmed_presets(inv);
        } else {
            release_model(inv);
        }
        phase_ = Phase::Finished;
        return;
    }
    if (completed_target.kind != HoverPreviewKind::Vehicle) {
        release_model(inv);
        configure_preview_entity(inv, completed_target.kind, spawned);
        entity_ = spawned;
        entity_kind_ = completed_target.kind;
        entity_model_ = completed_target.hash;
        entity_applied_preset_ = 0u;
        entity_is_other_kit_ = false;
        entity_visible_ = true;
        entity_pos_ = completed_pos;
        entity_has_pos_ = finite(completed_pos);
        inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, entity_, true);
        ++preview_count_;
        phase_ = Phase::Visible;
        return;
    }

    configure_preview_entity(inv, HoverPreviewKind::Vehicle, spawned);
    const auto plan = plan_vehicle_preview_create(completed_target);
    if (plan.post_spawn_apply_preset) {
        // Keep the newly created base vehicle completely invisible and physically isolated
        // during the 4-tick modkit settle window (while any live previous vehicle keeps rotating).
        const bool has_live_active = entity_.valid() && entity_visible_ && exists(inv, entity_);
        if (for_staging && has_live_active) {
            inv.call<void>(natives::hash::SET_ENTITY_NO_COLLISION_ENTITY, spawned, entity_, false);
            inv.call<void>(natives::hash::SET_ENTITY_NO_COLLISION_ENTITY, entity_, spawned, false);
        }
        inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, spawned, false);
        inv.call<void>(natives::hash::SET_ENTITY_ALPHA, spawned, int32_t{0}, false);
        if (for_staging && has_live_active) {
            discard_staging_entity(inv);
            staging_entity_ = spawned;
        } else {
            if (entity_.valid() && !has_live_active) {
                reset_active_entity_state();
            }
            entity_ = spawned;
            entity_kind_ = HoverPreviewKind::Vehicle;
            entity_model_ = completed_target.hash;
            entity_applied_preset_ = 0u;
            entity_is_other_kit_ = false;
            entity_visible_ = false;
            entity_pos_ = completed_pos;
            entity_has_pos_ = finite(completed_pos);
            pending_inplace_preset_ = 0u;
            inplace_debounce_ = 0.0;
            inplace_reapply_timer_ = 0.0;
        }
        preset_settle_ticks_ = kVehiclePresetSettleTicks;
        phase_ = Phase::SettlingPreset;
        return;
    }

    const uint32_t applied = plan.preset_hash_mode ? completed_target.vehicle_preset() : 0u;
    promote_to_active_vehicle(inv, spawned, completed_target.hash, applied,
                              plan.preset_hash_mode, completed_pos);
}

void HoverPreview::tick(const natives::Invoker& inv, vise::NativeHandle ped, double dt, bool blocked) {
    poll_restore_reapply(inv, dt);
    poll_deferred_collections(inv, dt);
    poll_abandoned_tasks(inv);
    const auto target = selection_.target;
    // Selection changes already released the entity. Drain late results without
    // restarting debounce or running gameplay checks on idle rows.
    if (target.kind == HoverPreviewKind::None && !owner_.valid() && !entity_.valid()) {
        poll_entity(inv);
        return;
    }
    const bool ready = !activated_ && !blocked && target.kind != HoverPreviewKind::None &&
                       gameplay_ped_ready(inv, ped);
    if (!ready || !same_ped(ped, owner_)) {
        turntable_model_ = 0u;
        same_model_variant_switch_ = false;
        clear_entity(inv, false);
        release_prewarmed_presets(inv);
        release_appearance_after_restore_ = true;
        if (!restore_appearance(inv)) {
            poll_entity(inv);
            return;
        }
        owner_ = ready ? ped : vise::NativeHandle{};
    }

    const bool had_active_task = task_.active;
    poll_entity(inv);
    const bool entered_settling_this_tick =
        had_active_task && !task_.active && phase_ == Phase::SettlingPreset;
    if (!ready) {
        return;
    }

    const double step = (std::isfinite(dt) && dt > 0.0) ? dt : 0.0;
    bool rotated_this_tick = false;
    const bool pause_rotation_for_capture =
        (auto_capture_solid_ticks_ > 0 || auto_capture_in_flight_);
    if (entity_.valid() && entity_visible_) {
        if (exists(inv, entity_)) {
            if (!pause_rotation_for_capture) {
                heading_ = std::remainder(heading_ + kTurnRate * static_cast<float>(step),
                                          2.0f * std::numbers::pi_v<float>);
                inv.call<void>(natives::hash::SET_ENTITY_HEADING, entity_, heading_);
            }
            rotated_this_tick = true;
        } else {
            cancel_auto_capture(inv);
            reset_active_entity_state();
            if (phase_ == Phase::Visible) {
                release_model(inv);
                release_prewarmed_presets(inv);
                phase_ = Phase::Finished;
                return;
            }
        }
    }

    if (target.kind == HoverPreviewKind::Vehicle &&
        phase_ != Phase::Finished &&
        (prewarm_page_model_hash_ == target.hash ||
         same_model_variant_switch_ ||
         phase_ != Phase::Debounce)) {
        ensure_vehicle_prewarm(inv, target.hash, target.vehicle_preset());
        pump_preset_prewarm(inv);
    }

    if (task_.active ||
        (phase_ != Phase::Visible && phase_ != Phase::SettlingPreset &&
         (release_appearance_after_restore_ || scarlett::game_image_base() == 0u) &&
         !restore_appearance(inv))) {
        return;
    }
    if (phase_ == Phase::Debounce && !debounce_started_) {
        debounce_started_ = true;
        return;
    }
    if (phase_ == Phase::SettlingPreset) {
        const bool is_staging = staging_entity_.valid();
        const vise::NativeHandle settle_ent = is_staging ? staging_entity_ : entity_;
        if (!settle_ent.valid() || !exists(inv, settle_ent)) {
            clear_entity(inv, false);
            release_prewarmed_presets(inv);
            phase_ = Phase::Finished;
            return;
        }
        if (!rotated_this_tick) {
            heading_ = std::remainder(heading_ + kTurnRate * static_cast<float>(step),
                                      2.0f * std::numbers::pi_v<float>);
        }
        const uint32_t preset = target.vehicle_preset();
        if (preset == 0u) {
            // Selection returned to Stock before any preset was applied to the clean base car.
            promote_to_active_vehicle(inv, settle_ent, target.hash, 0u, false, task_spawn_pos_);
            return;
        }
        if (entered_settling_this_tick || --preset_settle_ticks_ > 0) {
            return;
        }
        vise::NativeCall preset_call{};
        preset_call.push_handle(settle_ent);
        preset_call.push_u32(preset);
        const bool fitted = apply_vehicle_kit(
            preset,
            [&](uint32_t part) {
                return inv.call<bool>(natives::hash::IS_MOD_INSTALLED_ON_VEHICLE, settle_ent, part);
            },
            [&]() {
                return inv.call_raw(natives::hash::APPLY_VEHICLE_PRESET_BY_HASH, preset_call);
            },
            [&](uint32_t part) {
                inv.call<void>(natives::hash::SET_VEHICLE_MOD_ADD, settle_ent, part, false);
            });
        if (!fitted) {
            clear_entity(inv, false);
            release_prewarmed_presets(inv);
            phase_ = Phase::Finished;
            return;
        }
        promote_to_active_vehicle(inv, settle_ent, target.hash, preset, false, task_spawn_pos_);
        return;
    }
    if (phase_ == Phase::Visible) {
        if (entity_.valid() && entity_visible_) {
            if (pending_inplace_preset_ != 0u) {
                inplace_debounce_ += step;
                if (inplace_debounce_ >= kInPlacePresetDebounce) {
                    const uint32_t next_preset = pending_inplace_preset_;
                    pending_inplace_preset_ = 0u;
                    inplace_debounce_ = 0.0;
                    vise::NativeCall preset_call{};
                    preset_call.push_handle(entity_);
                    preset_call.push_u32(next_preset);
                    const bool fitted = apply_vehicle_kit(
                        next_preset,
                        [&](uint32_t part) {
                            return inv.call<bool>(natives::hash::IS_MOD_INSTALLED_ON_VEHICLE, entity_, part);
                        },
                        [&]() {
                            return inv.call_raw(natives::hash::APPLY_VEHICLE_PRESET_BY_HASH, preset_call);
                        },
                        [&](uint32_t part) {
                            inv.call<void>(natives::hash::SET_VEHICLE_MOD_ADD, entity_, part, false);
                        });
                    if (fitted) {
                        cancel_auto_capture(inv);
                        entity_applied_preset_ = next_preset;
                        inplace_reapply_timer_ = kInPlacePresetReapplyDelay;
                        ++preview_count_;
                    } else {
                        cancel_auto_capture(inv);
                        clear_entity(inv, false);
                        release_prewarmed_presets(inv);
                        phase_ = Phase::Finished;
                    }
                }
            } else if (inplace_reapply_timer_ > 0.0) {
                inplace_reapply_timer_ -= step;
                if (inplace_reapply_timer_ <= 0.0) {
                    inplace_reapply_timer_ = 0.0;
                    if (entity_applied_preset_ != 0u && !entity_is_other_kit_) {
                        vise::NativeCall reapply_call{};
                        reapply_call.push_handle(entity_);
                        reapply_call.push_u32(entity_applied_preset_);
                        (void)apply_vehicle_kit(
                            entity_applied_preset_,
                            [&](uint32_t part) {
                                return inv.call<bool>(natives::hash::IS_MOD_INSTALLED_ON_VEHICLE, entity_, part);
                            },
                            [&]() {
                                return inv.call_raw(natives::hash::APPLY_VEHICLE_PRESET_BY_HASH, reapply_call);
                            },
                            [&](uint32_t part) {
                                inv.call<void>(natives::hash::SET_VEHICLE_MOD_ADD, entity_, part, false);
                            });
                    }
                }
            } else {
                poll_auto_capture(inv, ped, step);
            }
        }
        return;
    }

    const double active_debounce =
        (target.kind == HoverPreviewKind::Vehicle && same_model_variant_switch_)
            ? kSameVehicleVariantDebounce
            : debounce(target.kind);
    elapsed_ += step;
    if (phase_ == Phase::Debounce && elapsed_ >= active_debounce) {
        phase_ = Phase::Finished;
        if (target.kind == HoverPreviewKind::Wardrobe) {
            preview_appearance(inv, ped);
        } else if (target.kind == HoverPreviewKind::Weapon) {
            if (inv.call<bool>(natives::hash::IS_WEAPON_VALID, static_cast<uint32_t>(target.hash))) {
                const auto pose = preview_pose(inv, ped, target);
                bool transient_retry = false;
                if (pose && tasks_.submit(inv, target, pose->position, pose->heading, task_, transient_retry)) {
                    task_target_ = target;
                    task_for_staging_ = false;
                    task_spawn_pos_ = pose->position;
                    heading_ = pose->heading;
                    phase_ = Phase::Creating;
                } else if (pose && transient_retry) {
                    elapsed_ = 0.0;
                    phase_ = Phase::Submitting;
                }
            }
        } else if (inv.call<bool>(natives::hash::IS_MODEL_VALID, target.hash) &&
                   inv.call<bool>(natives::hash::IS_MODEL_A_VEHICLE, target.hash)) {
            const bool already_requested = (requested_model_ == target.hash);
            if (!already_requested) {
                release_model(inv);
                requested_model_ = target.hash;
                inv.call<void>(natives::hash::REQUEST_MODEL, requested_model_);
            }
            ensure_vehicle_prewarm(inv, target.hash, target.vehicle_preset());
            pump_preset_prewarm(inv);
            elapsed_ = 0.0;
            phase_ = Phase::LoadingModel;
            if (already_requested && same_model_variant_switch_ &&
                inv.call<bool>(natives::hash::HAS_MODEL_LOADED, requested_model_)) {
                (void)try_submit_vehicle(inv, ped, target);
            }
        } else {
            clear_entity(inv, false);
            release_prewarmed_presets(inv);
            phase_ = Phase::Finished;
        }
    } else if (phase_ == Phase::LoadingModel) {
        if (elapsed_ >= kModelTimeout) {
            clear_entity(inv, false);
            release_prewarmed_presets(inv);
            phase_ = Phase::Finished;
        } else if (inv.call<bool>(natives::hash::HAS_MODEL_LOADED, requested_model_)) {
            (void)try_submit_vehicle(inv, ped, target);
        }
    } else if (phase_ == Phase::Submitting) {
        if (elapsed_ >= kSubmitRetryTimeout) {
            clear_entity(inv, false);
            release_prewarmed_presets(inv);
            phase_ = Phase::Finished;
        } else {
            (void)try_submit_vehicle(inv, ped, target);
        }
    }
}

void HoverPreview::shutdown(const natives::Invoker& inv) {
    cancel_auto_capture(inv);
    prewarm_page_model_hash_ = 0u;
    select(inv, {});
    release_prewarmed_presets(inv);
    // The host currently ends script-tick native access before live plugin
    // shutdown. Drain any completed task when the host still permits cleanup.
    poll_entity(inv);
    poll_abandoned_tasks(inv);
    (void)restore_appearance(inv);
    pending_restore_reapply_ = {};
    release_appearance(inv);
    flush_deferred_collections(inv);
    (void)scarlett::retire_async_entity_task(task_);
    for (auto it = abandoned_tasks_.begin(); it != abandoned_tasks_.end();) {
        (void)scarlett::retire_async_entity_task(it->task);
        if (!scarlett::async_entity_task_pinned(it->task)) {
            it = abandoned_tasks_.erase(it);
        } else {
            ++it;
        }
    }
}

HoverPreview::DebugState HoverPreview::debug_state() const noexcept {
    const char* phase_name = "debounce";
    switch (phase_) {
    case Phase::Debounce: phase_name = "debounce"; break;
    case Phase::LoadingModel: phase_name = "loading_model"; break;
    case Phase::Submitting: phase_name = "submitting"; break;
    case Phase::Creating: phase_name = "creating"; break;
    case Phase::SettlingPreset: phase_name = "settling_preset"; break;
    case Phase::Visible: phase_name = "visible"; break;
    case Phase::Finished: phase_name = "finished"; break;
    }
    const bool staging_active =
        entity_.valid() && entity_visible_ &&
        (staging_entity_.valid() || task_for_staging_ ||
         (phase_ != Phase::Visible && phase_ != Phase::Finished));
    return DebugState{
        selection_.target.kind,
        selection_.target.hash,
        selection_.target.variant,
        phase_name,
        activated_,
        appearance_,
        appearance_changed_,
        release_appearance_after_restore_,
        pending_restore_reapply_.active,
        previewed_categories_.size(),
        previewed_items_.size(),
        deferred_collections_.size(),
        preview_count_,
        restore_count_,
        strip_count_,
        reapply_count_,
        staging_active,
        prewarmed_presets_.size(),
        abandoned_tasks_.size(),
        double_buffer_swap_count_,
        auto_capture_count_,
    };
}

bool HoverPreview::has_pinned_task() const noexcept {
    if (scarlett::async_entity_task_pinned(task_)) {
        return true;
    }
    for (const auto& entry : abandoned_tasks_) {
        if (scarlett::async_entity_task_pinned(entry.task)) {
            return true;
        }
    }
    return false;
}

} // namespace vise_menu
