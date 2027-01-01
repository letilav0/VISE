#pragma once

#include "hover_preview.hpp"
#include "preset_capture_worker.hpp"
#include "preset_preview_store.hpp"
#include "scarlett_runtime.hpp"
#include "studio_overlay_bridge.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace vise_menu {

struct StudioCaptureItem {
    std::uint64_t model_hash = 0u;
    std::string model_name{};
    std::string model_display{};
    std::uint32_t preset = 0u;
    std::string preset_display{};
    bool other_kit = false;
    std::uint32_t default_preset = 0u;
};

// High-altitude clean studio photo-booth controller with freeze-frame curtain,
// 4-bay backstage pre-warm conveyor pipeline, async disk encoding, and
// dual-frame GPU streaming convergence verification.
// - Stage: high-altitude pure clear sky above player XY (z >= 950m, gentle 4.5 deg
//   elevation, zero walls/alleys/rooftop clutter, zero player teleport) +
//   SET_FOCUS_POS_AND_VEL for full LOD0 streaming.
// - Pipeline: up to 4 upcoming presets spawn, apply their modkit/preset, and settle
//   in parallel backstage behind the camera while the active car is probed on stage,
//   and finished frames encode/save asynchronously on a dedicated worker thread.
// - Accuracy: always spawns a fresh clean vehicle per preset (zero RAGE9 same-tick
//   paint-slot lock), verifies on-screen presence against the empty-stage baseline
//   AND dual-frame pixel convergence before saving, then composites onto a clean
//   speckle-free silver-white studio cyclorama with grounded shadow.
class StudioPresetCapture {
public:
    struct DebugState {
        bool active = false;
        const char* phase = "idle";
        std::uint32_t completed = 0u;
        std::uint32_t total = 0u;
        std::uint32_t saved = 0u;
        std::uint32_t skipped = 0u;
        std::uint32_t failed = 0u;
        bool cam_active = false;
        bool ped_hidden = false;
        bool hud_hidden = false;
        bool focus_locked = false;
        bool atmosphere_overridden = false;
        bool empty_stage_ready = false;
        std::uint32_t convergence_retries = 0u;
        std::uint64_t light_calls = 0u;
        std::uint32_t warm_bays_queued = 0u;
    };

    StudioPresetCapture() noexcept;
    explicit StudioPresetCapture(HoverPreview::EntityTasks tasks) noexcept : tasks_(tasks) {}

    void set_capture_worker(PresetCaptureWorker* worker) noexcept { worker_ = worker; }
    void set_overlay_bridge(StudioOverlayBridge* bridge) noexcept { bridge_ = bridge; }
    void set_toast_callback(std::function<void(std::string)> cb) { toast_cb_ = std::move(cb); }

    bool start_for_model(std::string_view model_name, bool force_reshoot = false);
    bool start_for_standouts(bool force_reshoot = false);
    bool start_for_all(bool force_reshoot = false);
    bool start_custom(std::vector<StudioCaptureItem> items, bool force_reshoot, std::string title);

    void request_cancel() noexcept;
    [[nodiscard]] bool active() const noexcept { return phase_ != Phase::Idle; }
    [[nodiscard]] bool has_pinned_task() const noexcept;
    [[nodiscard]] DebugState debug_state() const noexcept;

    void tick(const natives::Invoker& inv,
              vise::NativeHandle ped,
              double dt,
              bool user_hide_hud,
              bool user_freeze_time = false);
    void shutdown(const natives::Invoker& inv);

private:
    enum class Phase {
        Idle,
        GrabCurtain,
        WaitCurtain,
        PrepareStudio,
        NextItem,
        CaptureEmptyStage,
        WaitOnStage,
        ProbeFrameA,
        WaitStability,
        ProbeFrameB,
        SavingFrame,
        DrainingSaves,
        Teardown,
    };

    struct WarmBay {
        std::size_t item_index = 0u;
        std::uint64_t model_hash = 0u;
        std::uint32_t preset = 0u;
        bool other_kit = false;
        bool failed = false;
        vise::NativeHandle vehicle{};
        int init_ticks_left = 0;
        bool own_kit_applied = false;
        bool own_kit_reapplied = false;
        double settled_sec = 0.0;
    };

    void publish_overlay();
    void drain_async_saves();
    void abandon_current_task(const natives::Invoker& inv);
    void poll_abandoned_tasks(const natives::Invoker& inv);
    void teardown_world(const natives::Invoker& inv);
    void delete_vehicle_handle(const natives::Invoker& inv, vise::NativeHandle& veh);
    void delete_studio_vehicle(const natives::Invoker& inv);
    void delete_all_warm_bays(const natives::Invoker& inv);
    bool ensure_model_requested(const natives::Invoker& inv, std::uint64_t model_hash);
    void prune_unused_models(const natives::Invoker& inv);
    void release_all_loaded_models(const natives::Invoker& inv);
    void prewarm_upcoming(const natives::Invoker& inv);
    void release_prewarmed(const natives::Invoker& inv);
    void update_studio_camera_and_lights(const natives::Invoker& inv, std::uint64_t model_hash);
    [[nodiscard]] vise::Vec3 compute_backstage_bay_pos(std::uint32_t slot, float radius_hint) const noexcept;
    void pump_warm_bays(const natives::Invoker& inv, double step, bool cancelled);
    [[nodiscard]] bool is_bay_ready(const WarmBay& bay) const noexcept;
    bool apply_fresh_own_kit_preset(const natives::Invoker& inv,
                                    vise::NativeHandle veh,
                                    const StudioCaptureItem& item);

    HoverPreview::EntityTasks tasks_;
    PresetCaptureWorker* worker_ = nullptr;
    StudioOverlayBridge* bridge_ = nullptr;
    std::function<void(std::string)> toast_cb_{};

    Phase phase_ = Phase::Idle;
    std::vector<StudioCaptureItem> queue_{};
    std::size_t index_ = 0u;
    bool force_reshoot_ = false;
    bool cancel_local_ = false;
    std::string session_title_{};

    std::uint32_t saved_ = 0u;
    std::uint32_t skipped_ = 0u;
    std::uint32_t failed_ = 0u;
    std::uint32_t planned_to_shoot_ = 0u;
    double session_elapsed_ = 0.0;
    double steady_start_elapsed_ = -1.0;
    std::uint32_t steady_start_shots_ = 0u;
    double phase_elapsed_ = 0.0;
    double convergence_elapsed_ = 0.0;
    int settle_ticks_ = 0;
    int stage_ticks_ = 0;
    std::uint32_t convergence_retries_ = 0u;

    std::uint64_t curtain_job_seq_ = 0u;
    std::uint32_t curtain_revision_ = 0u;
    std::uint32_t curtain_w_ = 0u;
    std::uint32_t curtain_h_ = 0u;
    std::shared_ptr<const std::vector<std::uint32_t>> curtain_rgba_{};
    std::uint32_t thumb_revision_ = 0u;
    std::shared_ptr<const std::vector<std::uint32_t>> last_thumb_rgba_{};

    bool empty_stage_captured_ = false;
    int empty_stage_attempts_ = 0;
    std::shared_ptr<const std::vector<std::uint32_t>> empty_stage_rgba_{};
    std::vector<std::uint32_t> probe_a_rgba_{};
    std::uint64_t probe_job_seq_ = 0u;
    std::unordered_set<std::uint64_t> owned_save_seqs_{};
    std::uint32_t pending_save_preset_ = 0u;
    std::vector<std::uint32_t> pending_save_car_rgba_{};

    vise::NativeHandle owner_ped_{};
    bool ped_hidden_ = false;
    bool hud_hidden_ = false;
    bool saved_user_hide_hud_ = false;
    bool saved_user_freeze_time_ = false;
    bool focus_locked_ = false;
    bool atmosphere_overridden_ = false;
    std::int32_t orig_clock_h_ = 12;
    std::int32_t orig_clock_m_ = 0;
    std::uint32_t orig_weather_prev_ = 0u;
    std::uint32_t orig_weather_next_ = 0u;
    float orig_weather_blend_ = 0.0f;
    bool orig_weather_frozen_ = false;

    std::int32_t cam_handle_ = -1;
    bool cam_active_ = false;
    vise::Vec3 stage_pos_{};
    float stage_heading_ = 0.0f;
    float last_stage_radius_ = 3.0f;

    std::vector<std::uint64_t> loaded_models_{};
    std::vector<std::uint32_t> prewarmed_{};
    std::deque<WarmBay> warm_bays_{};
    std::size_t spawn_cursor_ = 0u;
    std::size_t spawning_item_index_ = 0u;
    vise::Vec3 spawning_bay_pos_{};
    double spawning_model_wait_ = 0.0;
    double spawning_submit_wait_ = 0.0;
    double spawning_task_elapsed_ = 0.0;
    std::uint32_t bay_slot_counter_ = 0u;
    scarlett::AsyncEntityTask task_{};
    bool task_abandoned_ = false;
    std::vector<scarlett::AsyncEntityTask> abandoned_tasks_{};
    vise::NativeHandle vehicle_{};
    std::uint64_t light_calls_ = 0u;
};

} // namespace vise_menu
