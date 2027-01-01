#include "studio_capture.hpp"

#include "factory_versions.hpp"
#include "menu_i18n.hpp"
#include "trainer.hpp"
#include "vehicle_catalog.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace vise_menu {
namespace {

constexpr std::uint32_t kDefaultScriptedCameraHash = 0x019286A9u;
constexpr std::uint32_t kDefaultAnimatedCameraHash = 0x397ED48Cu;
constexpr std::uint32_t kSunWeatherHash = 0x47AE791Au; // joaat32("SUN"), verified 1.0.2.1
constexpr std::size_t kStudioPrewarmWindow = 12u;
constexpr std::size_t kMaxWarmBays = 4u;
constexpr std::size_t kMaxLoadedModels = 3u;
constexpr double kCurtainGrabTimeoutSec = 1.5;
constexpr double kCurtainWaitTimeoutSec = 0.25;
constexpr double kModelLoadTimeoutSec = 4.5;
constexpr double kBackstageSubmitRetryTimeoutSec = 3.0;
constexpr double kBackstageSpawnTimeoutSec = 8.0;
constexpr double kProbeTimeoutSec = 2.5;
constexpr int kMaxEmptyStageAttempts = 3;
constexpr double kSaveTimeoutSec = 3.0;
constexpr double kDrainSavesTimeoutSec = 10.0;

// Backstage parallel pre-warm settle timings (run concurrently across up to 4 bays
// behind the camera so Cars #1..N arrive on stage already settled).
constexpr int kFreshOwnKitInitTicks = 3;
constexpr double kOwnKitReapplyTimeSec = 0.22;
constexpr double kOwnKitBaySettleSec = 0.55;
constexpr double kOtherKitBaySettleSec = 0.50;

// On-stage render + dual-frame pixel convergence gate (ensures DLSS/TAA clears
// previous car ghosting and any on-screen livery MIPs finish streaming).
constexpr int kStageAppearMinTicks = 2;
constexpr double kStageAppearMinSec = 0.07;
constexpr int kStabilityIntervalTicks = 2;
constexpr double kStabilityIntervalSec = 0.08;
constexpr double kMaxConvergenceWaitSec = 3.00;
constexpr float kPresenceMinMad = 3.5f;
constexpr float kConvergedMaxMad = 2.5f;
constexpr float kConvergedMaxChangedFrac = 0.015f;

// Center 2:1 studio crop around the framed vehicle.
constexpr art::CropRectNormalized kStudioCrop{0.10f, 0.14f, 0.90f, 0.86f};

bool finite_v3(vise::Vec3 v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool entity_exists(const natives::Invoker& inv, vise::NativeHandle h) noexcept {
    return Trainer::entity_guid_callable(h) &&
           inv.call<bool>(natives::hash::DOES_ENTITY_EXIST, h);
}

bool submit_studio_vehicle(const natives::Invoker& inv, HoverPreviewTarget target,
                           vise::Vec3 pos, float heading, scarlett::AsyncEntityTask& task,
                           bool& transient_retry) noexcept {
    transient_retry = false;
    const auto plan = plan_vehicle_preview_create(target);
    std::string reason;
    if (scarlett::submit_vehicle_create_task(
            inv, plan.create_key, pos, heading, task, &reason, plan.preset_hash_mode)) {
        return true;
    }
    transient_retry = scarlett::is_transient_task_token_reason(reason);
    return false;
}

void push_model_items(const factory::Model& fm,
                      bool standouts_only,
                      std::vector<StudioCaptureItem>& out) {
    const std::uint64_t mhash = natives::model_hash64(fm.model);
    for (std::size_t i = fm.first; i < fm.first + fm.count; ++i) {
        const auto& v = factory::versions[i];
        if (standouts_only && !v.is_standout()) {
            continue;
        }
        StudioCaptureItem item{};
        item.model_hash = mhash;
        item.model_name = fm.model;
        item.model_display = fm.display;
        item.preset = v.preset;
        item.preset_display = v.display ? v.display : fm.display;
        item.other_kit = v.is_other_kit();
        item.default_preset = fm.default_preset;
        out.push_back(std::move(item));
    }
}

} // namespace

StudioPresetCapture::StudioPresetCapture() noexcept
    : StudioPresetCapture({&submit_studio_vehicle, &scarlett::poll_async_entity_task}) {}

bool StudioPresetCapture::start_for_model(std::string_view model_name, bool force_reshoot) {
    const auto* fm = factory::find_model(model_name);
    if (fm == nullptr || fm->count == 0u) {
        return false;
    }
    std::vector<StudioCaptureItem> items;
    items.reserve(fm->count);
    push_model_items(*fm, false, items);
    return start_custom(std::move(items), force_reshoot, fm->display);
}

bool StudioPresetCapture::start_for_standouts(bool force_reshoot) {
    std::vector<StudioCaptureItem> items;
    items.reserve(256u);
    for (const auto& fm : factory::models) {
        push_model_items(fm, true, items);
    }
    return start_custom(std::move(items), force_reshoot, "Standout Variants");
}

bool StudioPresetCapture::start_for_all(bool force_reshoot) {
    std::vector<StudioCaptureItem> items;
    items.reserve(std::size(factory::versions));
    for (const auto& fm : factory::models) {
        push_model_items(fm, false, items);
    }
    return start_custom(std::move(items), force_reshoot, "All Vehicle Presets");
}

bool StudioPresetCapture::start_custom(std::vector<StudioCaptureItem> items,
                                       bool force_reshoot,
                                       std::string title) {
    if (phase_ != Phase::Idle || items.empty() || worker_ == nullptr) {
        return false;
    }
    queue_ = std::move(items);
    index_ = 0u;
    force_reshoot_ = force_reshoot;
    cancel_local_ = false;
    session_title_ = std::move(title);
    saved_ = 0u;
    skipped_ = 0u;
    failed_ = 0u;
    session_elapsed_ = 0.0;
    steady_start_elapsed_ = -1.0;
    steady_start_shots_ = 0u;
    phase_elapsed_ = 0.0;
    convergence_elapsed_ = 0.0;
    settle_ticks_ = 0;
    stage_ticks_ = 0;
    convergence_retries_ = 0u;
    curtain_job_seq_ = 0u;
    probe_job_seq_ = 0u;
    owned_save_seqs_.clear();
    pending_save_preset_ = 0u;
    pending_save_car_rgba_.clear();
    curtain_rgba_.reset();
    last_thumb_rgba_.reset();
    empty_stage_captured_ = false;
    empty_stage_attempts_ = 0;
    empty_stage_rgba_.reset();
    probe_a_rgba_.clear();
    warm_bays_.clear();
    loaded_models_.clear();
    spawn_cursor_ = 0u;
    spawning_item_index_ = 0u;
    spawning_model_wait_ = 0.0;
    spawning_submit_wait_ = 0.0;
    spawning_task_elapsed_ = 0.0;
    bay_slot_counter_ = 0u;
    last_stage_radius_ = 3.0f;
    if (bridge_ != nullptr) {
        bridge_->clear_cancel();
    }
    std::uint32_t cached_skip = 0u;
    if (!force_reshoot_) {
        auto& store = art::global_preset_preview_store();
        for (const auto& item : queue_) {
            if (store.tier(item.preset) == art::PresetCaptureTier::Studio) {
                ++cached_skip;
            }
        }
    }
    planned_to_shoot_ = static_cast<std::uint32_t>(queue_.size()) - cached_skip;
    if (toast_cb_ && planned_to_shoot_ > 0u) {
        toast_cb_("Studio capture started: " + std::to_string(planned_to_shoot_) +
                  " to shoot (" + std::to_string(cached_skip) + " skipped). Press Esc/B to cancel.");
    }
    phase_ = Phase::GrabCurtain;
    return true;
}

void StudioPresetCapture::request_cancel() noexcept {
    cancel_local_ = true;
    if (bridge_ != nullptr) {
        bridge_->request_cancel();
    }
}

bool StudioPresetCapture::has_pinned_task() const noexcept {
    if (scarlett::async_entity_task_pinned(task_)) {
        return true;
    }
    for (const auto& t : abandoned_tasks_) {
        if (scarlett::async_entity_task_pinned(t)) {
            return true;
        }
    }
    return false;
}

StudioPresetCapture::DebugState StudioPresetCapture::debug_state() const noexcept {
    const char* name = "idle";
    switch (phase_) {
    case Phase::Idle: name = "idle"; break;
    case Phase::GrabCurtain: name = "grab_curtain"; break;
    case Phase::WaitCurtain: name = "wait_curtain"; break;
    case Phase::PrepareStudio: name = "prepare_studio"; break;
    case Phase::NextItem: name = "next_item"; break;
    case Phase::CaptureEmptyStage: name = "capture_empty_stage"; break;
    case Phase::WaitOnStage: name = "wait_on_stage"; break;
    case Phase::ProbeFrameA: name = "probe_frame_a"; break;
    case Phase::WaitStability: name = "wait_stability"; break;
    case Phase::ProbeFrameB: name = "probe_frame_b"; break;
    case Phase::SavingFrame: name = "saving_frame"; break;
    case Phase::DrainingSaves: name = "draining_saves"; break;
    case Phase::Teardown: name = "teardown"; break;
    }
    return DebugState{
        phase_ != Phase::Idle,
        name,
        static_cast<std::uint32_t>(std::min(static_cast<std::size_t>(saved_ + skipped_ + failed_), queue_.size())),
        static_cast<std::uint32_t>(queue_.size()),
        saved_,
        skipped_,
        failed_,
        cam_active_,
        ped_hidden_,
        hud_hidden_,
        focus_locked_,
        atmosphere_overridden_,
        empty_stage_rgba_ != nullptr,
        convergence_retries_,
        light_calls_,
        static_cast<std::uint32_t>(warm_bays_.size()),
    };
}

void StudioPresetCapture::drain_async_saves() {
    if (worker_ == nullptr) {
        return;
    }
    std::vector<PresetCaptureResult> done;
    worker_->drain_save_results(done);
    if (done.empty()) {
        return;
    }
    bool any_owned = false;
    for (auto& res : done) {
        if (owned_save_seqs_.erase(res.seq) == 0u) {
            continue;
        }
        any_owned = true;
        if (res.ok) {
            ++saved_;
            if (!res.thumb_rgba.empty()) {
                last_thumb_rgba_ = std::make_shared<std::vector<std::uint32_t>>(std::move(res.thumb_rgba));
                ++thumb_revision_;
            }
        } else {
            ++failed_;
        }
    }
    if (!any_owned) {
        return;
    }
    const std::uint32_t done_shots = saved_ + failed_;
    if (steady_start_elapsed_ < 0.0 && done_shots >= 1u) {
        steady_start_elapsed_ = session_elapsed_;
        steady_start_shots_ = done_shots;
    }
    publish_overlay();
}

void StudioPresetCapture::abandon_current_task(const natives::Invoker& inv) {
    if (!task_.active && !scarlett::async_entity_task_pinned(task_)) {
        task_ = {};
        task_abandoned_ = false;
        return;
    }
    vise::NativeHandle spawned{};
    bool refused = false;
    if (tasks_.poll(task_, spawned, refused) > 0 && entity_exists(inv, spawned)) {
        inv.call<void>(natives::hash::DELETE_ENTITY_DEFERRED, spawned);
        if (entity_exists(inv, spawned)) {
            natives::delete_vehicle_safe(inv, spawned);
        }
    }
    if (task_.active || scarlett::async_entity_task_pinned(task_)) {
        constexpr std::size_t kMaxAbandonedStudioTasks = 32u;
        if (abandoned_tasks_.size() < kMaxAbandonedStudioTasks) {
            abandoned_tasks_.push_back(task_);
            task_ = {};
            task_abandoned_ = false;
        } else if (scarlett::retire_async_entity_task(task_)) {
            task_abandoned_ = false;
        } else {
            // Keep task_ pinned in place, marked abandoned so a later item or session
            // can never overwrite its holder or attach its resolved entity.
            task_abandoned_ = true;
        }
    } else {
        task_ = {};
        task_abandoned_ = false;
    }
}

void StudioPresetCapture::poll_abandoned_tasks(const natives::Invoker& inv) {
    auto drain_one = [&](scarlett::AsyncEntityTask& t) -> bool {
        if (!t.active && !scarlett::async_entity_task_pinned(t)) {
            t = {};
            return true;
        }
        vise::NativeHandle spawned{};
        bool refused = false;
        const int rc = tasks_.poll(t, spawned, refused);
        if (rc != 0) {
            if (rc > 0 && entity_exists(inv, spawned)) {
                inv.call<void>(natives::hash::DELETE_ENTITY_DEFERRED, spawned);
                if (entity_exists(inv, spawned)) {
                    natives::delete_vehicle_safe(inv, spawned);
                }
            }
            if (!t.active && !scarlett::async_entity_task_pinned(t)) {
                t = {};
                return true;
            }
        }
        return false;
    };

    if (task_abandoned_) {
        if (drain_one(task_)) {
            task_abandoned_ = false;
        }
    }
    for (auto it = abandoned_tasks_.begin(); it != abandoned_tasks_.end();) {
        if (drain_one(*it)) {
            it = abandoned_tasks_.erase(it);
        } else {
            ++it;
        }
    }
}

void StudioPresetCapture::publish_overlay() {
    if (bridge_ == nullptr) {
        return;
    }
    if (phase_ == Phase::Idle || phase_ == Phase::GrabCurtain) {
        return;
    }
    StudioOverlaySnapshot snap{};
    snap.curtain_visible = true;
    snap.cancelling = cancel_local_ || bridge_->cancel_requested();
    snap.curtain_revision = curtain_revision_;
    snap.curtain_width = curtain_w_;
    snap.curtain_height = curtain_h_;
    snap.curtain_rgba = curtain_rgba_;
    snap.thumb_revision = thumb_revision_;
    snap.last_thumb_rgba = last_thumb_rgba_;
    snap.heading_text = session_title_;
    if (index_ < queue_.size()) {
        snap.current_label = queue_[index_].preset_display;
    } else if (!queue_.empty()) {
        snap.current_label = queue_.back().preset_display;
    }
    switch (phase_) {
    case Phase::WaitCurtain:
    case Phase::PrepareStudio:
    case Phase::CaptureEmptyStage:
        snap.status_detail = "Preparing studio backdrop...";
        break;
    case Phase::NextItem:
        snap.status_detail = "Loading vehicle model...";
        break;
    case Phase::WaitOnStage:
    case Phase::ProbeFrameA:
    case Phase::WaitStability:
    case Phase::ProbeFrameB:
        snap.status_detail = "Waiting for model & livery to finish loading...";
        break;
    case Phase::SavingFrame:
        snap.status_detail = "Compositing & saving studio photo...";
        break;
    case Phase::DrainingSaves:
        snap.status_detail = "Flushing remaining studio photos...";
        break;
    default:
        break;
    }
    snap.total = static_cast<std::uint32_t>(queue_.size());
    snap.completed = std::min(saved_ + skipped_ + failed_, snap.total);
    snap.saved = saved_;
    snap.skipped = skipped_;
    snap.failed = failed_;
    snap.elapsed_sec = session_elapsed_;
    const std::uint32_t done_shots = saved_ + failed_;
    const std::uint32_t rem_shots =
        (planned_to_shoot_ > done_shots) ? (planned_to_shoot_ - done_shots) : 0u;
    if (rem_shots > 0u) {
        double sec_per_shot = 0.35;
        if (steady_start_elapsed_ >= 0.0 && done_shots >= steady_start_shots_ + 2u) {
            const double steady_dt = session_elapsed_ - steady_start_elapsed_;
            const std::uint32_t steady_n = done_shots - steady_start_shots_;
            if (steady_dt > 0.15) {
                sec_per_shot = std::clamp(steady_dt / static_cast<double>(steady_n), 0.12, 4.0);
            }
        } else if (done_shots >= 1u && session_elapsed_ > 0.2) {
            sec_per_shot = std::clamp(session_elapsed_ / static_cast<double>(done_shots), 0.15, 4.0);
        }
        snap.eta_sec = static_cast<double>(rem_shots) * sec_per_shot;
    } else {
        snap.eta_sec = 0.0;
    }
    bridge_->publish(std::move(snap));
}

void StudioPresetCapture::delete_vehicle_handle(const natives::Invoker& inv, vise::NativeHandle& veh) {
    if (veh.valid()) {
        if (entity_exists(inv, veh)) {
            inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, veh, false);
            inv.call<void>(natives::hash::SET_ENTITY_ALPHA, veh, std::int32_t{0}, false);
            inv.call<void>(natives::hash::DELETE_ENTITY_DEFERRED, veh);
            if (entity_exists(inv, veh)) {
                natives::delete_vehicle_safe(inv, veh);
            }
        }
        veh = {};
    }
}

void StudioPresetCapture::delete_studio_vehicle(const natives::Invoker& inv) {
    delete_vehicle_handle(inv, vehicle_);
}

void StudioPresetCapture::delete_all_warm_bays(const natives::Invoker& inv) {
    for (auto& bay : warm_bays_) {
        delete_vehicle_handle(inv, bay.vehicle);
    }
    warm_bays_.clear();
}

bool StudioPresetCapture::ensure_model_requested(const natives::Invoker& inv, std::uint64_t model_hash) {
    if (model_hash == 0u) {
        return false;
    }
    if (std::find(loaded_models_.begin(), loaded_models_.end(), model_hash) != loaded_models_.end()) {
        return true;
    }
    if (!inv.call<bool>(natives::hash::IS_MODEL_VALID, model_hash) ||
        !inv.call<bool>(natives::hash::IS_MODEL_A_VEHICLE, model_hash)) {
        return false;
    }
    inv.call<void>(natives::hash::REQUEST_MODEL, model_hash);
    loaded_models_.push_back(model_hash);
    return true;
}

void StudioPresetCapture::prune_unused_models(const natives::Invoker& inv) {
    if (loaded_models_.empty()) {
        return;
    }
    auto model_in_use = [&](std::uint64_t mhash) {
        if (vehicle_.valid() && index_ < queue_.size() && queue_[index_].model_hash == mhash) {
            return true;
        }
        if (task_.active && spawning_item_index_ < queue_.size() &&
            queue_[spawning_item_index_].model_hash == mhash) {
            return true;
        }
        for (const auto& bay : warm_bays_) {
            if (!bay.failed && bay.model_hash == mhash) {
                return true;
            }
        }
        std::size_t look = 0u;
        for (std::size_t i = spawn_cursor_; i < queue_.size() && look < kMaxWarmBays; ++i) {
            const auto& item = queue_[i];
            if (!force_reshoot_ &&
                art::global_preset_preview_store().tier(item.preset) == art::PresetCaptureTier::Studio) {
                continue;
            }
            if (item.model_hash == mhash) {
                return true;
            }
            ++look;
        }
        return false;
    };

    for (auto it = loaded_models_.begin(); it != loaded_models_.end();) {
        if (!model_in_use(*it)) {
            inv.call<void>(natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED, *it);
            it = loaded_models_.erase(it);
        } else {
            ++it;
        }
    }
}

void StudioPresetCapture::release_all_loaded_models(const natives::Invoker& inv) {
    for (const std::uint64_t mhash : loaded_models_) {
        if (mhash != 0u) {
            inv.call<void>(natives::hash::SET_MODEL_AS_NO_LONGER_NEEDED, mhash);
        }
    }
    loaded_models_.clear();
}

void StudioPresetCapture::prewarm_upcoming(const natives::Invoker& inv) {
    const std::size_t start = std::min(index_, spawn_cursor_);
    std::size_t queued = 0u;
    for (std::size_t i = start; i < queue_.size() && queued < kStudioPrewarmWindow; ++i) {
        const auto& item = queue_[i];
        if (item.preset == 0u) {
            continue;
        }
        if (!force_reshoot_ &&
            art::global_preset_preview_store().tier(item.preset) == art::PresetCaptureTier::Studio) {
            continue;
        }
        ++queued;
        if (std::find(prewarmed_.begin(), prewarmed_.end(), item.preset) == prewarmed_.end()) {
            if (prewarmed_.size() >= kMaxPrewarmedPresets) {
                const std::uint32_t oldest = prewarmed_.front();
                prewarmed_.erase(prewarmed_.begin());
                inv.call<void>(kNativeReleaseItemAsset, oldest);
            }
            inv.call<void>(kNativePreloadModItemAsset, item.preset);
            prewarmed_.push_back(item.preset);
        }
    }
}

void StudioPresetCapture::release_prewarmed(const natives::Invoker& inv) {
    for (const std::uint32_t h : prewarmed_) {
        if (h != 0u) {
            inv.call<void>(kNativeReleaseItemAsset, h);
        }
    }
    prewarmed_.clear();
}

void StudioPresetCapture::update_studio_camera_and_lights(const natives::Invoker& inv,
                                                          std::uint64_t model_hash) {
    if (!cam_active_ || cam_handle_ < 0 || !finite_v3(stage_pos_)) {
        return;
    }
    natives::AlignedVec3 min_b{}, max_b{};
    min_b.x = -1.1f; min_b.y = -2.3f; min_b.z = -0.6f;
    max_b.x = 1.1f;  max_b.y = 2.3f;  max_b.z = 1.1f;
    if (model_hash != 0u) {
        natives::AlignedVec3 q_min{}, q_max{};
        inv.call<void>(natives::hash::GET_MODEL_DIMENSIONS, model_hash, &q_min, &q_max);
        if (std::isfinite(q_min.x) && std::isfinite(q_max.x) && q_max.x > q_min.x &&
            std::isfinite(q_min.y) && std::isfinite(q_max.y) && q_max.y > q_min.y &&
            std::isfinite(q_min.z) && std::isfinite(q_max.z) && q_max.z > q_min.z) {
            min_b = q_min;
            max_b = q_max;
        }
    }
    const float width = max_b.x - min_b.x;
    const float length = max_b.y - min_b.y;
    const float height = max_b.z - min_b.z;
    const float radius = std::max(1.5f, 0.5f * std::hypot(width, length));
    last_stage_radius_ = radius;

    const vise::Vec3 center{
        stage_pos_.x,
        stage_pos_.y,
        stage_pos_.z + min_b.z + height * 0.48f,
    };

    // Clean front-3/4 automotive studio angle (34 deg off front nose, gentle 4.5 deg
    // hero elevation at z >= 950m so the background is pure clean sky with zero rooftop clutter).
    constexpr float kFovDeg = 30.0f;
    constexpr float kAzimuthOffsetRad = 34.0f * std::numbers::pi_v<float> / 180.0f;
    constexpr float kElevRad = 4.5f * std::numbers::pi_v<float> / 180.0f;
    const float dist = std::clamp(std::max(radius * 2.60f, height * 2.95f), 4.0f, 24.0f);

    // Vehicle forward = (-sin(stage_heading_), cos(stage_heading_)).
    const float cam_ang = stage_heading_ - kAzimuthOffsetRad;
    const float horiz = dist * std::cos(kElevRad);
    const vise::Vec3 cam_pos{
        center.x - std::sin(cam_ang) * horiz,
        center.y + std::cos(cam_ang) * horiz,
        center.z + dist * std::sin(kElevRad),
    };
    const vise::Vec3 dir{
        center.x - cam_pos.x,
        center.y - cam_pos.y,
        center.z - cam_pos.z,
    };
    const float dir_h = std::hypot(dir.x, dir.y);
    const vise::Vec3 cam_rot{
        std::atan2(dir.z, std::max(0.001f, dir_h)),
        0.0f,
        std::atan2(-dir.x, dir.y),
    };
    inv.call<void>(natives::hash::SET_CAM_COORD, cam_handle_, cam_pos, false);
    inv.call<void>(natives::hash::SET_CAM_ROT, cam_handle_, cam_rot, std::int32_t{2}, false);
    inv.call<void>(natives::hash::SET_CAM_FOV, cam_handle_, kFovDeg);

    // 5-point studio softbox lighting calibrated to RAGE9 candela scale
    // (4 corners + overhead so wheel wells, metallic coats, and dark liveries read crisply).
    const float away = std::clamp(radius * 1.9f, 3.8f, 11.0f);
    const float range = std::clamp(away * 3.0f, 14.0f, 40.0f);
    for (int i = 0; i < 4; ++i) {
        const float a = stage_heading_ + (45.0f + 90.0f * static_cast<float>(i)) * std::numbers::pi_v<float> / 180.0f;
        const vise::Vec3 lp{
            center.x + std::cos(a) * away,
            center.y + std::sin(a) * away,
            center.z + std::max(2.0f, height * 1.3f),
        };
        const float power = (i == 0 || i == 1) ? 9500.0f : 6500.0f;
        inv.call<void>(natives::hash::DRAW_LIGHT_WITH_RANGE, lp, 255, 248, 238, range, power);
    }
    const vise::Vec3 top_pos{center.x, center.y, center.z + std::max(3.2f, height * 2.0f)};
    inv.call<void>(natives::hash::DRAW_LIGHT_WITH_RANGE, top_pos, 246, 250, 255, range, 7500.0f);
    light_calls_ += 5u;
}

vise::Vec3 StudioPresetCapture::compute_backstage_bay_pos(std::uint32_t slot,
                                                          float radius_hint) const noexcept {
    constexpr float kAzimuthOffsetRad = 34.0f * std::numbers::pi_v<float> / 180.0f;
    const float cam_ang = stage_heading_ - kAzimuthOffsetRad;
    // Direction from stage center strictly BEHIND the studio camera lens.
    const float behind_x = -std::sin(cam_ang);
    const float behind_y = std::cos(cam_ang);
    const float right_x = behind_y;
    const float right_y = -behind_x;

    const float r = std::clamp(std::max(last_stage_radius_, radius_hint), 2.5f, 12.0f);
    const float back_dist = std::max(32.0f, r * 3.0f) + 36.0f +
                            16.0f * static_cast<float>((slot / 2u) % 2u);
    const float side_sign = ((slot % 2u) == 0u) ? -1.0f : 1.0f;
    const float side_dist = side_sign * (12.0f + r);
    return vise::Vec3{
        stage_pos_.x + behind_x * back_dist + right_x * side_dist,
        stage_pos_.y + behind_y * back_dist + right_y * side_dist,
        stage_pos_.z + 10.0f + 4.0f * static_cast<float>(slot % 4u),
    };
}

bool StudioPresetCapture::is_bay_ready(const WarmBay& bay) const noexcept {
    if (bay.failed) {
        return true;
    }
    if (bay.other_kit) {
        return bay.settled_sec >= kOtherKitBaySettleSec;
    }
    return bay.own_kit_applied && bay.own_kit_reapplied && bay.settled_sec >= kOwnKitBaySettleSec;
}

void StudioPresetCapture::pump_warm_bays(const natives::Invoker& inv, double step, bool cancelled) {
    // 1. Advance every already-spawned backstage bay concurrently.
    for (auto& bay : warm_bays_) {
        if (bay.failed) {
            continue;
        }
        if (!bay.vehicle.valid() || !entity_exists(inv, bay.vehicle)) {
            bay.failed = true;
            bay.vehicle = {};
            continue;
        }
        if (!bay.other_kit) {
            if (!bay.own_kit_applied) {
                if (--bay.init_ticks_left > 0) {
                    continue;
                }
                if (!apply_fresh_own_kit_preset(inv, bay.vehicle, queue_[bay.item_index])) {
                    delete_vehicle_handle(inv, bay.vehicle);
                    bay.failed = true;
                    continue;
                }
                bay.own_kit_applied = true;
                bay.settled_sec = 0.0;
                continue;
            }
            bay.settled_sec += step;
            if (!bay.own_kit_reapplied && bay.settled_sec >= kOwnKitReapplyTimeSec) {
                vise::NativeCall reapply{};
                reapply.push_handle(bay.vehicle);
                reapply.push_u32(bay.preset);
                (void)inv.call_raw(natives::hash::APPLY_VEHICLE_PRESET_BY_HASH, reapply);
                bay.own_kit_reapplied = true;
            }
        } else {
            bay.settled_sec += step;
        }
    }

    // 2. Poll any in-flight async vehicle spawn task owned by this session.
    if (task_.active && !task_abandoned_) {
        spawning_task_elapsed_ += step;
        vise::NativeHandle spawned{};
        bool refused = false;
        const int poll_rc = tasks_.poll(task_, spawned, refused);
        if (poll_rc != 0) {
            const auto& item = queue_[spawning_item_index_];
            WarmBay bay{};
            bay.item_index = spawning_item_index_;
            bay.model_hash = item.model_hash;
            bay.preset = item.preset;
            bay.other_kit = item.other_kit;
            if (poll_rc > 0 && entity_exists(inv, spawned)) {
                bay.vehicle = spawned;
                bay.init_ticks_left = kFreshOwnKitInitTicks;
                inv.call<void>(natives::hash::FREEZE_ENTITY_POSITION, spawned, true);
                inv.call<void>(natives::hash::SET_ENTITY_COLLISION, spawned, false, false);
                inv.call<void>(natives::hash::SET_ENTITY_INVINCIBLE, spawned, true);
                inv.call<void>(natives::hash::SET_VEHICLE_GRAVITY, spawned, false);
                inv.call<void>(natives::hash::SET_VEHICLE_DOORS_LOCKED, spawned, std::int32_t{2});
                inv.call<void>(natives::hash::SET_ENTITY_COORDS_NO_OFFSET,
                               spawned, spawning_bay_pos_, false, false, false, 0.0f);
                inv.call<void>(natives::hash::SET_ENTITY_HEADING, spawned, stage_heading_);
                inv.call<void>(natives::hash::SET_ENTITY_ALPHA, spawned, std::int32_t{255}, false);
                inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, spawned, true);
            } else {
                bay.failed = true;
            }
            warm_bays_.push_back(bay);
            spawn_cursor_ = spawning_item_index_ + 1u;
            spawning_model_wait_ = 0.0;
            spawning_submit_wait_ = 0.0;
            spawning_task_elapsed_ = 0.0;
        } else if (spawning_task_elapsed_ >= kBackstageSpawnTimeoutSec) {
            abandon_current_task(inv);
            const auto& item = queue_[spawning_item_index_];
            WarmBay failed_bay{};
            failed_bay.item_index = spawning_item_index_;
            failed_bay.model_hash = item.model_hash;
            failed_bay.preset = item.preset;
            failed_bay.other_kit = item.other_kit;
            failed_bay.failed = true;
            warm_bays_.push_back(failed_bay);
            spawn_cursor_ = spawning_item_index_ + 1u;
            spawning_model_wait_ = 0.0;
            spawning_submit_wait_ = 0.0;
            spawning_task_elapsed_ = 0.0;
        }
    }

    if (cancelled) {
        return;
    }

    // 3. Pre-request upcoming models (lookahead up to kMaxLoadedModels) & presets.
    if (spawn_cursor_ < index_) {
        spawn_cursor_ = index_;
    }
    prewarm_upcoming(inv);
    {
        std::size_t look = 0u;
        for (std::size_t i = spawn_cursor_;
             i < queue_.size() && look < kMaxWarmBays && loaded_models_.size() < kMaxLoadedModels;
             ++i) {
            const auto& cand = queue_[i];
            if (!force_reshoot_ &&
                art::global_preset_preview_store().tier(cand.preset) == art::PresetCaptureTier::Studio) {
                continue;
            }
            (void)ensure_model_requested(inv, cand.model_hash);
            ++look;
        }
    }

    // 4. Submit next backstage vehicle spawn while below bay capacity.
    while (!task_.active && !task_abandoned_ && warm_bays_.size() < kMaxWarmBays && spawn_cursor_ < queue_.size()) {
        const auto& next = queue_[spawn_cursor_];
        if (!force_reshoot_ &&
            art::global_preset_preview_store().tier(next.preset) == art::PresetCaptureTier::Studio) {
            ++spawn_cursor_;
            spawning_model_wait_ = 0.0;
            spawning_submit_wait_ = 0.0;
            continue;
        }
        if (!ensure_model_requested(inv, next.model_hash)) {
            WarmBay failed_bay{};
            failed_bay.item_index = spawn_cursor_;
            failed_bay.model_hash = next.model_hash;
            failed_bay.preset = next.preset;
            failed_bay.other_kit = next.other_kit;
            failed_bay.failed = true;
            warm_bays_.push_back(failed_bay);
            ++spawn_cursor_;
            spawning_model_wait_ = 0.0;
            spawning_submit_wait_ = 0.0;
            continue;
        }
        if (!inv.call<bool>(natives::hash::HAS_MODEL_LOADED, next.model_hash)) {
            spawning_model_wait_ += step;
            if (spawning_model_wait_ >= kModelLoadTimeoutSec) {
                WarmBay failed_bay{};
                failed_bay.item_index = spawn_cursor_;
                failed_bay.model_hash = next.model_hash;
                failed_bay.preset = next.preset;
                failed_bay.other_kit = next.other_kit;
                failed_bay.failed = true;
                warm_bays_.push_back(failed_bay);
                ++spawn_cursor_;
                spawning_model_wait_ = 0.0;
                spawning_submit_wait_ = 0.0;
                continue;
            }
            break;
        }

        const std::uint32_t slot = bay_slot_counter_++;
        spawning_bay_pos_ = compute_backstage_bay_pos(slot, last_stage_radius_);
        HoverPreviewTarget target{HoverPreviewKind::Vehicle, next.model_hash, next.preset};
        bool transient_retry = false;
        if (tasks_.submit(inv, target, spawning_bay_pos_, stage_heading_, task_, transient_retry)) {
            spawning_item_index_ = spawn_cursor_;
            spawning_model_wait_ = 0.0;
            spawning_submit_wait_ = 0.0;
            spawning_task_elapsed_ = 0.0;
        } else if (transient_retry) {
            spawning_submit_wait_ += step;
            if (spawning_submit_wait_ >= kBackstageSubmitRetryTimeoutSec) {
                WarmBay failed_bay{};
                failed_bay.item_index = spawn_cursor_;
                failed_bay.model_hash = next.model_hash;
                failed_bay.preset = next.preset;
                failed_bay.other_kit = next.other_kit;
                failed_bay.failed = true;
                warm_bays_.push_back(failed_bay);
                ++spawn_cursor_;
                spawning_model_wait_ = 0.0;
                spawning_submit_wait_ = 0.0;
                continue;
            }
        } else {
            WarmBay failed_bay{};
            failed_bay.item_index = spawn_cursor_;
            failed_bay.model_hash = next.model_hash;
            failed_bay.preset = next.preset;
            failed_bay.other_kit = next.other_kit;
            failed_bay.failed = true;
            warm_bays_.push_back(failed_bay);
            ++spawn_cursor_;
            spawning_model_wait_ = 0.0;
            spawning_submit_wait_ = 0.0;
            continue;
        }
        break;
    }
}

bool StudioPresetCapture::apply_fresh_own_kit_preset(const natives::Invoker& inv,
                                                     vise::NativeHandle veh,
                                                     const StudioCaptureItem& item) {
    // NEVER call default_preset + target_preset in the same tick (RAGE9 locks
    // the paint slot to the first call). The studio car is freshly spawned stock.
    vise::NativeCall preset_call{};
    preset_call.push_handle(veh);
    preset_call.push_u32(item.preset);
    return apply_vehicle_kit(
        item.preset,
        [&](std::uint32_t part) {
            return inv.call<bool>(natives::hash::IS_MOD_INSTALLED_ON_VEHICLE, veh, part);
        },
        [&]() {
            return inv.call_raw(natives::hash::APPLY_VEHICLE_PRESET_BY_HASH, preset_call);
        },
        [&](std::uint32_t part) {
            inv.call<void>(natives::hash::SET_VEHICLE_MOD_ADD, veh, part, false);
        });
}

void StudioPresetCapture::teardown_world(const natives::Invoker& inv) {
    abandon_current_task(inv);
    poll_abandoned_tasks(inv);
    delete_studio_vehicle(inv);
    delete_all_warm_bays(inv);
    release_all_loaded_models(inv);
    release_prewarmed(inv);
    if (cam_active_) {
        inv.call<void>(natives::hash::RENDER_SCRIPT_CAMS,
                       false, false, std::int32_t{0}, true, false, std::int32_t{0});
        cam_active_ = false;
    }
    if (cam_handle_ >= 0) {
        if (inv.call<bool>(natives::hash::DOES_CAM_EXIST, cam_handle_)) {
            inv.call<void>(natives::hash::DESTROY_CAM, cam_handle_, false);
        }
        cam_handle_ = -1;
    }
    if (focus_locked_) {
        inv.call<void>(natives::hash::CLEAR_FOCUS);
        focus_locked_ = false;
    }
    if (atmosphere_overridden_) {
        inv.call<void>(natives::hash::SET_CLOCK_TIME,
                       orig_clock_h_, orig_clock_m_, std::int32_t{0}, true);
        (void)scarlett::set_clock_paused_safe(inv, saved_user_freeze_time_);
        if (orig_weather_prev_ != 0u || orig_weather_next_ != 0u) {
            inv.call<void>(natives::hash::SET_CURR_WEATHER_STATE,
                           orig_weather_prev_, orig_weather_next_,
                           orig_weather_blend_, orig_weather_frozen_);
            inv.call<void>(natives::hash::SET_WEATHER_TYPE_FROZEN, orig_weather_frozen_);
        }
        inv.call<void>(natives::hash::CLEAR_WETNESS_OVERRIDE);
        atmosphere_overridden_ = false;
    }
    if (hud_hidden_) {
        inv.call<void>(natives::hash::SET_HUD_ENABLED, !saved_user_hide_hud_);
        hud_hidden_ = false;
    }
    if (ped_hidden_) {
        if (owner_ped_.valid() && entity_exists(inv, owner_ped_)) {
            inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, owner_ped_, true);
            inv.call<void>(natives::hash::RESET_ENTITY_ALPHA, owner_ped_);
        }
        ped_hidden_ = false;
    }
    owner_ped_ = {};
    empty_stage_captured_ = false;
    empty_stage_attempts_ = 0;
    empty_stage_rgba_.reset();
    probe_a_rgba_.clear();
    pending_save_car_rgba_.clear();
    pending_save_preset_ = 0u;
    spawning_model_wait_ = 0.0;
    spawning_submit_wait_ = 0.0;
    spawning_task_elapsed_ = 0.0;
    if (bridge_ != nullptr) {
        bridge_->clear();
    }
}

void StudioPresetCapture::tick(const natives::Invoker& inv,
                               vise::NativeHandle ped,
                               double dt,
                               bool user_hide_hud,
                               bool user_freeze_time) {
    poll_abandoned_tasks(inv);
    if (phase_ == Phase::Idle) {
        return;
    }
    const double step = (std::isfinite(dt) && dt > 0.0) ? dt : 0.0;
    phase_elapsed_ += step;
    if (phase_ != Phase::GrabCurtain && phase_ != Phase::WaitCurtain && phase_ != Phase::Teardown) {
        session_elapsed_ += step;
    }

    drain_async_saves();

    const bool cancelled = cancel_local_ || (bridge_ != nullptr && bridge_->cancel_requested());
    const bool job_in_flight =
        (phase_ == Phase::CaptureEmptyStage ||
         phase_ == Phase::ProbeFrameA ||
         phase_ == Phase::ProbeFrameB) && probe_job_seq_ != 0u;
    if (cancelled && phase_ != Phase::Teardown && phase_ != Phase::DrainingSaves && !job_in_flight) {
        if (!owned_save_seqs_.empty()) {
            phase_ = Phase::DrainingSaves;
            phase_elapsed_ = 0.0;
            publish_overlay();
        } else {
            phase_ = Phase::Teardown;
        }
    }

    if (cam_active_ && index_ < queue_.size()) {
        update_studio_camera_and_lights(inv, queue_[index_].model_hash);
    }

    if (phase_ == Phase::GrabCurtain) {
        if (curtain_job_seq_ == 0u) {
            if (worker_ != nullptr && !worker_->is_busy()) {
                curtain_job_seq_ = worker_->request_curtain_capture(640u, 360u);
            }
            if (curtain_job_seq_ == 0u && phase_elapsed_ < kCurtainGrabTimeoutSec) {
                return;
            }
        }
        if (curtain_job_seq_ != 0u && worker_ != nullptr) {
            CurtainCaptureResult res{};
            if (worker_->take_curtain_result(res) && res.seq == curtain_job_seq_) {
                if (res.ok && !res.rgba.empty()) {
                    curtain_w_ = res.width;
                    curtain_h_ = res.height;
                    curtain_rgba_ = std::make_shared<std::vector<std::uint32_t>>(std::move(res.rgba));
                    ++curtain_revision_;
                }
                phase_ = Phase::WaitCurtain;
                phase_elapsed_ = 0.0;
                publish_overlay();
                return;
            }
            if (phase_elapsed_ < kCurtainGrabTimeoutSec) {
                return;
            }
        }
        phase_ = Phase::WaitCurtain;
        phase_elapsed_ = 0.0;
        publish_overlay();
        return;
    }

    if (phase_ == Phase::WaitCurtain) {
        const std::uint32_t frames = bridge_ ? bridge_->curtain_rendered_frames() : 2u;
        if (frames < 2u && phase_elapsed_ < kCurtainWaitTimeoutSec) {
            return;
        }
        phase_ = Phase::PrepareStudio;
        phase_elapsed_ = 0.0;
    }

    if (phase_ == Phase::PrepareStudio) {
        if (!gameplay_ped_ready(inv, ped)) {
            phase_ = Phase::Teardown;
        } else {
            owner_ped_ = ped;
            saved_user_hide_hud_ = user_hide_hud;
            saved_user_freeze_time_ = user_freeze_time;
            const auto player = inv.call<vise::Vec3>(natives::hash::GET_ENTITY_COORDS, ped, true);
            if (!finite_v3(player)) {
                phase_ = Phase::Teardown;
            } else {
                // High-altitude pure clear sky directly above player's XY:
                // zero walls, zero dumpsters, zero rooftops, zero player teleport.
                stage_pos_ = {player.x, player.y, std::max(player.z + 750.0f, 950.0f)};
                stage_heading_ = 0.0f;

                // Lock streaming focus on the high-altitude studio so LOD0 meshes &
                // liveries stream at full priority for both stage and backstage bays.
                inv.call<void>(natives::hash::SET_FOCUS_POS_AND_VEL,
                               stage_pos_, vise::Vec3{0.0f, 0.0f, 0.0f});
                focus_locked_ = true;

                // Save and temporarily lock bright midday clear sky behind the curtain.
                orig_clock_h_ = std::clamp(inv.call<std::int32_t>(natives::hash::GET_CLOCK_HOURS), 0, 23);
                orig_clock_m_ = std::clamp(inv.call<std::int32_t>(natives::hash::GET_CLOCK_MINUTES), 0, 59);
                orig_weather_prev_ = 0u;
                orig_weather_next_ = 0u;
                orig_weather_blend_ = 0.0f;
                inv.call<void>(natives::hash::GET_CURR_WEATHER_STATE,
                               &orig_weather_prev_, &orig_weather_next_, &orig_weather_blend_);
                orig_weather_frozen_ = inv.call<bool>(natives::hash::GET_WEATHER_TYPE_FROZEN);
                inv.call<void>(natives::hash::SET_CLOCK_TIME, 11, 30, std::int32_t{0}, true);
                (void)scarlett::set_clock_paused_safe(inv, true);
                inv.call<void>(natives::hash::SET_CURR_WEATHER_STATE,
                               kSunWeatherHash, kSunWeatherHash, 0.0f, true);
                inv.call<void>(natives::hash::SET_WETNESS_OVERRIDE, 0.0f);
                atmosphere_overridden_ = true;

                inv.call<void>(natives::hash::SET_ENTITY_ALPHA, ped, std::int32_t{0}, false);
                inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, ped, false);
                ped_hidden_ = true;

                inv.call<void>(natives::hash::SET_HUD_ENABLED, false);
                hud_hidden_ = true;

                std::int32_t cam = inv.call<std::int32_t>(
                    natives::hash::CREATE_CAMERA_WITH_PARAMS,
                    kDefaultScriptedCameraHash,
                    vise::Vec3{stage_pos_.x, stage_pos_.y + 6.0f, stage_pos_.z + 1.0f},
                    vise::Vec3{0.0f, 0.0f, stage_heading_},
                    30.0f,
                    true,
                    std::int32_t{2});
                if (cam < 0 || !inv.call<bool>(natives::hash::DOES_CAM_EXIST, cam)) {
                    cam = inv.call<std::int32_t>(
                        natives::hash::CREATE_CAMERA, kDefaultAnimatedCameraHash, true);
                }
                if (cam < 0 || !inv.call<bool>(natives::hash::DOES_CAM_EXIST, cam)) {
                    phase_ = Phase::Teardown;
                } else {
                    cam_handle_ = cam;
                    inv.call<void>(natives::hash::SET_CAM_NEAR_CLIP, cam_handle_, 0.10f);
                    inv.call<void>(natives::hash::SET_CAM_MOTION_BLUR_STRENGTH, cam_handle_, 0.0f);
                    inv.call<void>(natives::hash::SET_CAM_ACTIVE, cam_handle_, true);
                    inv.call<void>(natives::hash::RENDER_SCRIPT_CAMS,
                                   true, false, std::int32_t{0}, true, false, std::int32_t{0});
                    cam_active_ = true;
                    phase_ = Phase::NextItem;
                    phase_elapsed_ = 0.0;
                }
            }
        }
    }

    // Pump the 4-bay backstage pre-warm conveyor concurrently on every active tick
    // once the one-time empty sky baseline has been captured.
    if (empty_stage_captured_ &&
        phase_ != Phase::DrainingSaves &&
        phase_ != Phase::Teardown &&
        phase_ != Phase::Idle) {
        pump_warm_bays(inv, step, cancelled);
    }

    if (phase_ == Phase::NextItem) {
        while (index_ < queue_.size()) {
            const auto& item = queue_[index_];
            if (!force_reshoot_ &&
                art::global_preset_preview_store().tier(item.preset) == art::PresetCaptureTier::Studio) {
                ++skipped_;
                ++index_;
                if (spawn_cursor_ < index_) {
                    spawn_cursor_ = index_;
                }
                continue;
            }
            break;
        }
        if (index_ >= queue_.size()) {
            if (!owned_save_seqs_.empty()) {
                phase_ = Phase::DrainingSaves;
                phase_elapsed_ = 0.0;
                publish_overlay();
                return;
            }
            phase_ = Phase::Teardown;
        } else if (!empty_stage_captured_) {
            const auto& item = queue_[index_];
            delete_studio_vehicle(inv);
            update_studio_camera_and_lights(inv, item.model_hash);
            // Begin loading first model & prewarming presets while empty sky settles.
            (void)ensure_model_requested(inv, item.model_hash);
            prewarm_upcoming(inv);
            empty_stage_rgba_.reset();
            probe_job_seq_ = 0u;
            settle_ticks_ = 3;
            phase_ = Phase::CaptureEmptyStage;
            phase_elapsed_ = 0.0;
            publish_overlay();
            return;
        } else {
            // Discard any stale warm bays whose item_index fell behind index_.
            while (!warm_bays_.empty() && warm_bays_.front().item_index < index_) {
                delete_vehicle_handle(inv, warm_bays_.front().vehicle);
                warm_bays_.pop_front();
            }
            if (warm_bays_.empty() || warm_bays_.front().item_index != index_) {
                publish_overlay();
                return;
            }
            if (!is_bay_ready(warm_bays_.front())) {
                publish_overlay();
                return;
            }

            WarmBay ready = warm_bays_.front();
            warm_bays_.pop_front();
            if (ready.failed || !ready.vehicle.valid() || !entity_exists(inv, ready.vehicle)) {
                delete_vehicle_handle(inv, ready.vehicle);
                ++failed_;
                ++index_;
                prune_unused_models(inv);
                publish_overlay();
                return;
            }

            const auto& item = queue_[index_];
            delete_studio_vehicle(inv);
            vehicle_ = ready.vehicle;
            update_studio_camera_and_lights(inv, item.model_hash);
            inv.call<void>(natives::hash::SET_ENTITY_COORDS_NO_OFFSET,
                           vehicle_, stage_pos_, false, false, false, 0.0f);
            inv.call<void>(natives::hash::SET_ENTITY_HEADING, vehicle_, stage_heading_);
            inv.call<void>(natives::hash::SET_ENTITY_ALPHA, vehicle_, std::int32_t{255}, false);
            inv.call<void>(natives::hash::SET_ENTITY_VISIBLE, vehicle_, true);

            stage_ticks_ = 0;
            convergence_elapsed_ = 0.0;
            probe_a_rgba_.clear();
            probe_job_seq_ = 0u;
            phase_ = Phase::WaitOnStage;
            phase_elapsed_ = 0.0;
            publish_overlay();
            return;
        }
    }

    if (phase_ == Phase::CaptureEmptyStage) {
        if (settle_ticks_ > 0) {
            --settle_ticks_;
            return;
        }
        auto fail_empty_stage = [&]() {
            probe_job_seq_ = 0u;
            empty_stage_rgba_.reset();
            empty_stage_captured_ = false;
            if (cancelled || ++empty_stage_attempts_ >= kMaxEmptyStageAttempts) {
                // Never authorize Studio captures or uncomposited raw saves without a valid
                // empty-stage baseline: abort cleanly through Teardown.
                if (!cancelled) {
                    ++failed_;
                }
                phase_ = Phase::Teardown;
                phase_elapsed_ = 0.0;
                publish_overlay();
                return;
            }
            // Retry empty-stage capture within bounded attempt budget.
            settle_ticks_ = 2;
            phase_elapsed_ = 0.0;
            publish_overlay();
        };

        if (probe_job_seq_ == 0u) {
            if (worker_ != nullptr && !worker_->is_busy()) {
                probe_job_seq_ = worker_->request_probe_frame(kStudioCrop);
            }
            if (probe_job_seq_ == 0u && phase_elapsed_ < kProbeTimeoutSec) {
                return;
            }
        }
        if (probe_job_seq_ != 0u && worker_ != nullptr) {
            ProbeFrameResult res{};
            if (worker_->take_probe_result(res) && res.seq == probe_job_seq_) {
                probe_job_seq_ = 0u;
                constexpr std::size_t kExpectedPixels =
                    static_cast<std::size_t>(art::PresetPreviewStore::kWidth) *
                    static_cast<std::size_t>(art::PresetPreviewStore::kHeight);
                if (!res.ok || res.rgba_512x256.size() != kExpectedPixels) {
                    fail_empty_stage();
                    return;
                }
                empty_stage_rgba_ = std::make_shared<std::vector<std::uint32_t>>(std::move(res.rgba_512x256));
                empty_stage_captured_ = true;
                phase_ = cancelled ? Phase::Teardown : Phase::NextItem;
                phase_elapsed_ = 0.0;
                if (!cancelled) {
                    // Kick off first backstage vehicle spawn immediately on the same tick.
                    pump_warm_bays(inv, step, false);
                }
                publish_overlay();
                return;
            }
            if (phase_elapsed_ < kProbeTimeoutSec) {
                return;
            }
        }
        fail_empty_stage();
        return;
    }

    if (phase_ == Phase::WaitOnStage) {
        if (!vehicle_.valid() || !entity_exists(inv, vehicle_)) {
            ++failed_;
            ++index_;
            prune_unused_models(inv);
            phase_ = Phase::NextItem;
            phase_elapsed_ = 0.0;
            publish_overlay();
            return;
        }
        ++stage_ticks_;
        if (stage_ticks_ < kStageAppearMinTicks || phase_elapsed_ < kStageAppearMinSec) {
            return;
        }
        probe_job_seq_ = 0u;
        phase_ = Phase::ProbeFrameA;
        phase_elapsed_ = 0.0;
        return;
    }

    if (phase_ == Phase::ProbeFrameA) {
        convergence_elapsed_ += step;
        if (probe_job_seq_ == 0u) {
            if (worker_ != nullptr && !worker_->is_busy()) {
                probe_job_seq_ = worker_->request_probe_frame(kStudioCrop);
            }
            if (probe_job_seq_ == 0u && phase_elapsed_ < kProbeTimeoutSec) {
                return;
            }
        }
        if (probe_job_seq_ != 0u && worker_ != nullptr) {
            ProbeFrameResult res{};
            if (worker_->take_probe_result(res) && res.seq == probe_job_seq_) {
                probe_job_seq_ = 0u;
                if (cancelled) {
                    phase_ = !owned_save_seqs_.empty()
                                 ? Phase::DrainingSaves
                                 : Phase::Teardown;
                    phase_elapsed_ = 0.0;
                    return;
                }
                if (!res.ok || res.rgba_512x256.empty()) {
                    delete_studio_vehicle(inv);
                    ++failed_;
                    ++index_;
                    prune_unused_models(inv);
                    phase_ = Phase::NextItem;
                    phase_elapsed_ = 0.0;
                    publish_overlay();
                    return;
                }
                bool present = true;
                if (empty_stage_rgba_ && empty_stage_rgba_->size() == res.rgba_512x256.size()) {
                    const auto vs_empty = art::compute_frame_diff_512x256(
                        res.rgba_512x256.data(), empty_stage_rgba_->data());
                    present = (vs_empty.mean_abs_diff >= kPresenceMinMad);
                }
                if (!present && convergence_elapsed_ < kMaxConvergenceWaitSec) {
                    ++convergence_retries_;
                    probe_a_rgba_.clear();
                    stage_ticks_ = 0;
                    phase_ = Phase::WaitStability;
                    phase_elapsed_ = 0.0;
                    return;
                }
                if (!present) {
                    probe_a_rgba_.clear();
                    delete_studio_vehicle(inv);
                    ++failed_;
                    ++index_;
                    prune_unused_models(inv);
                    phase_ = Phase::NextItem;
                    phase_elapsed_ = 0.0;
                    publish_overlay();
                    return;
                }
                probe_a_rgba_ = std::move(res.rgba_512x256);
                stage_ticks_ = 0;
                phase_ = Phase::WaitStability;
                phase_elapsed_ = 0.0;
                return;
            }
            if (phase_elapsed_ < kProbeTimeoutSec) {
                return;
            }
        }
        probe_job_seq_ = 0u;
        delete_studio_vehicle(inv);
        ++failed_;
        ++index_;
        prune_unused_models(inv);
        phase_ = cancelled ? Phase::Teardown : Phase::NextItem;
        phase_elapsed_ = 0.0;
        publish_overlay();
        return;
    }

    if (phase_ == Phase::WaitStability) {
        convergence_elapsed_ += step;
        ++stage_ticks_;
        if (stage_ticks_ < kStabilityIntervalTicks || phase_elapsed_ < kStabilityIntervalSec) {
            return;
        }
        probe_job_seq_ = 0u;
        phase_ = probe_a_rgba_.empty() ? Phase::ProbeFrameA : Phase::ProbeFrameB;
        phase_elapsed_ = 0.0;
        return;
    }

    if (phase_ == Phase::ProbeFrameB) {
        convergence_elapsed_ += step;
        if (probe_job_seq_ == 0u) {
            if (worker_ != nullptr && !worker_->is_busy()) {
                probe_job_seq_ = worker_->request_probe_frame(kStudioCrop);
            }
            if (probe_job_seq_ == 0u && phase_elapsed_ < kProbeTimeoutSec) {
                return;
            }
        }
        if (probe_job_seq_ != 0u && worker_ != nullptr) {
            ProbeFrameResult res{};
            if (worker_->take_probe_result(res) && res.seq == probe_job_seq_) {
                probe_job_seq_ = 0u;
                if (cancelled) {
                    phase_ = !owned_save_seqs_.empty()
                                 ? Phase::DrainingSaves
                                 : Phase::Teardown;
                    phase_elapsed_ = 0.0;
                    return;
                }
                if (!res.ok || res.rgba_512x256.empty()) {
                    delete_studio_vehicle(inv);
                    ++failed_;
                    ++index_;
                    prune_unused_models(inv);
                    phase_ = Phase::NextItem;
                    phase_elapsed_ = 0.0;
                    publish_overlay();
                    return;
                }
                bool present = true;
                if (empty_stage_rgba_ && empty_stage_rgba_->size() == res.rgba_512x256.size()) {
                    const auto vs_empty = art::compute_frame_diff_512x256(
                        res.rgba_512x256.data(), empty_stage_rgba_->data());
                    present = (vs_empty.mean_abs_diff >= kPresenceMinMad);
                }
                const auto vs_prev = art::compute_frame_diff_512x256(
                    probe_a_rgba_.data(), res.rgba_512x256.data());
                const bool converged =
                    present &&
                    vs_prev.mean_abs_diff <= kConvergedMaxMad &&
                    vs_prev.changed_fraction <= kConvergedMaxChangedFrac;
                if (!converged && convergence_elapsed_ < kMaxConvergenceWaitSec) {
                    // Parts/liveries/textures are still streaming on the GPU: wait another interval.
                    ++convergence_retries_;
                    probe_a_rgba_ = std::move(res.rgba_512x256);
                    stage_ticks_ = 0;
                    phase_ = Phase::WaitStability;
                    phase_elapsed_ = 0.0;
                    return;
                }
                if (!present) {
                    // Vehicle never materialized on stage before the convergence deadline:
                    // fail this preset instead of saving an empty sky frame as Studio.
                    probe_a_rgba_.clear();
                    delete_studio_vehicle(inv);
                    ++failed_;
                    ++index_;
                    prune_unused_models(inv);
                    phase_ = Phase::NextItem;
                    phase_elapsed_ = 0.0;
                    publish_overlay();
                    return;
                }

                // Converged (or visible best-effort at deadline): hand frame to dedicated async
                // save thread and advance immediately!
                const auto& item = queue_[index_];
                probe_a_rgba_.clear();
                const std::uint64_t save_seq = worker_->enqueue_studio_save(
                    item.preset, std::move(res.rgba_512x256), empty_stage_rgba_);
                if (save_seq != 0u) {
                    owned_save_seqs_.insert(save_seq);
                    delete_studio_vehicle(inv);
                    ++index_;
                    prune_unused_models(inv);
                    phase_ = Phase::NextItem;
                    phase_elapsed_ = 0.0;
                    publish_overlay();
                    return;
                }
                // Save queue temporarily at bounded capacity: res.rgba_512x256 is untouched;
                // stash and retry next tick.
                pending_save_preset_ = item.preset;
                pending_save_car_rgba_ = std::move(res.rgba_512x256);
                phase_ = Phase::SavingFrame;
                phase_elapsed_ = 0.0;
                publish_overlay();
                return;
            }
            if (phase_elapsed_ < kProbeTimeoutSec) {
                return;
            }
        }
        probe_job_seq_ = 0u;
        delete_studio_vehicle(inv);
        ++failed_;
        ++index_;
        prune_unused_models(inv);
        phase_ = cancelled ? Phase::Teardown : Phase::NextItem;
        phase_elapsed_ = 0.0;
        publish_overlay();
        return;
    }

    if (phase_ == Phase::SavingFrame) {
        if (worker_ != nullptr && pending_save_preset_ != 0u && !pending_save_car_rgba_.empty()) {
            const std::uint64_t save_seq = worker_->enqueue_studio_save(
                pending_save_preset_, std::move(pending_save_car_rgba_), empty_stage_rgba_);
            if (save_seq != 0u) {
                owned_save_seqs_.insert(save_seq);
                pending_save_preset_ = 0u;
                pending_save_car_rgba_.clear();
                delete_studio_vehicle(inv);
                ++index_;
                prune_unused_models(inv);
                phase_ = cancelled ? Phase::DrainingSaves : Phase::NextItem;
                phase_elapsed_ = 0.0;
                publish_overlay();
                return;
            }
        }
        if (phase_elapsed_ >= kSaveTimeoutSec) {
            pending_save_preset_ = 0u;
            pending_save_car_rgba_.clear();
            delete_studio_vehicle(inv);
            ++failed_;
            ++index_;
            prune_unused_models(inv);
            phase_ = cancelled ? Phase::DrainingSaves : Phase::NextItem;
            phase_elapsed_ = 0.0;
            publish_overlay();
        }
        return;
    }

    if (phase_ == Phase::DrainingSaves) {
        drain_async_saves();
        const bool all_done = owned_save_seqs_.empty();
        if (!all_done && phase_elapsed_ < kDrainSavesTimeoutSec) {
            publish_overlay();
            return;
        }
        phase_ = Phase::Teardown;
    }

    if (phase_ == Phase::Teardown) {
        drain_async_saves();
        owned_save_seqs_.clear();
        const std::uint32_t final_saved = saved_;
        const std::uint32_t final_skipped = skipped_;
        const std::uint32_t final_failed = failed_;
        const bool was_cancelled = cancelled;
        teardown_world(inv);
        queue_.clear();
        index_ = 0u;
        cancel_local_ = false;
        curtain_rgba_.reset();
        last_thumb_rgba_.reset();
        phase_ = Phase::Idle;

        if (toast_cb_) {
            std::string msg = was_cancelled ? "Studio capture cancelled: " : "Studio capture done: ";
            msg += std::to_string(final_saved) + " saved";
            if (final_skipped > 0u) {
                msg += ", " + std::to_string(final_skipped) + " skipped";
            }
            if (final_failed > 0u) {
                msg += ", " + std::to_string(final_failed) + " failed";
            }
            toast_cb_(std::move(msg));
        }
    }
}

void StudioPresetCapture::shutdown(const natives::Invoker& inv) {
    if (phase_ != Phase::Idle) {
        teardown_world(inv);
        queue_.clear();
        index_ = 0u;
        cancel_local_ = false;
        owned_save_seqs_.clear();
        curtain_rgba_.reset();
        last_thumb_rgba_.reset();
        phase_ = Phase::Idle;
    }
    poll_abandoned_tasks(inv);
    if (task_abandoned_ && scarlett::retire_async_entity_task(task_)) {
        task_abandoned_ = false;
    }
    for (auto it = abandoned_tasks_.begin(); it != abandoned_tasks_.end();) {
        if (scarlett::retire_async_entity_task(*it)) {
            it = abandoned_tasks_.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace vise_menu
