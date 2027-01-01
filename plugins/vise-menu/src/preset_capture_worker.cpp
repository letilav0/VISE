#include "preset_capture_worker.hpp"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vise_menu {
namespace {

#ifdef _WIN32
using CoreCaptureGameFrameFn = int(__cdecl*)(
    std::uint32_t timeout_ms,
    std::int32_t pre_overlay,
    std::uint32_t* out_w,
    std::uint32_t* out_h,
    std::uint8_t** out_rgba,
    std::uint32_t* out_bytes);
using CoreCaptureGameFrameScaledFn = int(__cdecl*)(
    std::uint32_t timeout_ms,
    std::int32_t pre_overlay,
    float u0,
    float v0,
    float u1,
    float v1,
    std::uint32_t dst_w,
    std::uint32_t dst_h,
    std::uint32_t* out_w,
    std::uint32_t* out_h,
    std::uint8_t** out_rgba,
    std::uint32_t* out_bytes);
using CoreFreeCaptureFn = void(__cdecl*)(std::uint8_t* ptr);

bool grab_via_vise_core_scaled(art::CropRectNormalized crop,
                               std::uint32_t dst_w,
                               std::uint32_t dst_h,
                               std::vector<std::uint8_t>& out_rgba) {
    HMODULE core_mod = GetModuleHandleW(L"vise_core.dll");
    if (core_mod == nullptr) {
        return false;
    }
    const auto capture_fn = reinterpret_cast<CoreCaptureGameFrameScaledFn>(
        GetProcAddress(core_mod, "vise_core_capture_game_frame_scaled_v1"));
    const auto free_fn = reinterpret_cast<CoreFreeCaptureFn>(
        GetProcAddress(core_mod, "vise_core_free_capture_v1"));
    if (capture_fn == nullptr || free_fn == nullptr) {
        return false;
    }
    std::uint32_t w = 0u;
    std::uint32_t h = 0u;
    std::uint8_t* ptr = nullptr;
    std::uint32_t bytes = 0u;
    if (capture_fn(1200u, 1, crop.u0, crop.v0, crop.u1, crop.v1, dst_w, dst_h,
                   &w, &h, &ptr, &bytes) == 0 || ptr == nullptr) {
        return false;
    }
    const std::size_t expected = static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h) * 4u;
    bool ok = false;
    if (w == dst_w && h == dst_h && bytes >= expected) {
        out_rgba.assign(ptr, ptr + expected);
        ok = true;
    }
    free_fn(ptr);
    return ok;
}

bool grab_via_vise_core(std::uint32_t& out_w,
                        std::uint32_t& out_h,
                        std::vector<std::uint8_t>& out_rgba) {
    HMODULE core_mod = GetModuleHandleW(L"vise_core.dll");
    if (core_mod == nullptr) {
        return false;
    }
    const auto capture_fn = reinterpret_cast<CoreCaptureGameFrameFn>(
        GetProcAddress(core_mod, "vise_core_capture_game_frame_v1"));
    const auto free_fn = reinterpret_cast<CoreFreeCaptureFn>(
        GetProcAddress(core_mod, "vise_core_free_capture_v1"));
    if (capture_fn == nullptr || free_fn == nullptr) {
        return false;
    }
    std::uint32_t w = 0u;
    std::uint32_t h = 0u;
    std::uint8_t* ptr = nullptr;
    std::uint32_t bytes = 0u;
    if (capture_fn(1200u, 1, &w, &h, &ptr, &bytes) == 0 || ptr == nullptr) {
        return false;
    }
    const std::size_t expected = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
    bool ok = false;
    if (w >= 8u && h >= 8u && bytes >= expected) {
        out_w = w;
        out_h = h;
        out_rgba.assign(ptr, ptr + expected);
        ok = true;
    }
    free_fn(ptr);
    return ok;
}

struct EnumGameWindowCtx {
    DWORD pid = 0u;
    HWND best = nullptr;
    LONG best_area = 0;
};

BOOL CALLBACK enum_game_window_cb(HWND hwnd, LPARAM lparam) {
    auto* ctx = reinterpret_cast<EnumGameWindowCtx*>(lparam);
    if (!IsWindowVisible(hwnd)) {
        return TRUE;
    }
    DWORD wpid = 0u;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid != ctx->pid) {
        return TRUE;
    }
    // Skip transparent/layered overlay windows (DirectComposition / ImGui).
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) != 0) {
        return TRUE;
    }
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) {
        return TRUE;
    }
    const LONG w = rc.right - rc.left;
    const LONG h = rc.bottom - rc.top;
    if (w < 320 || h < 180) {
        return TRUE;
    }
    const LONG area = w * h;
    if (area > ctx->best_area) {
        ctx->best_area = area;
        ctx->best = hwnd;
    }
    return TRUE;
}

bool grab_via_print_window(std::uint32_t& out_w,
                           std::uint32_t& out_h,
                           std::vector<std::uint8_t>& out_rgba) {
    EnumGameWindowCtx ctx{};
    ctx.pid = GetCurrentProcessId();
    EnumWindows(&enum_game_window_cb, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.best == nullptr) {
        return false;
    }
    RECT rc{};
    if (!GetClientRect(ctx.best, &rc)) {
        return false;
    }
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w < 16 || h < 16 || w > 8192 || h > 8192) {
        return false;
    }
    HDC screen_dc = GetDC(ctx.best);
    if (screen_dc == nullptr) {
        return false;
    }
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    if (mem_dc == nullptr) {
        ReleaseDC(ctx.best, screen_dc);
        return false;
    }
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0u);
    if (dib == nullptr || bits == nullptr) {
        DeleteDC(mem_dc);
        ReleaseDC(ctx.best, screen_dc);
        return false;
    }
    HGDIOBJ old_obj = SelectObject(mem_dc, dib);
    constexpr UINT kPwRenderFullContent = 0x00000002u;
    const BOOL ok = PrintWindow(ctx.best, mem_dc, kPwRenderFullContent);
    if (ok) {
        const std::size_t pixels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
        out_w = static_cast<std::uint32_t>(w);
        out_h = static_cast<std::uint32_t>(h);
        out_rgba.resize(pixels * 4u);
        const auto* src = static_cast<const std::uint8_t*>(bits);
        for (std::size_t i = 0u; i < pixels; ++i) {
            out_rgba[i * 4u + 0u] = src[i * 4u + 2u]; // R
            out_rgba[i * 4u + 1u] = src[i * 4u + 1u]; // G
            out_rgba[i * 4u + 2u] = src[i * 4u + 0u]; // B
            out_rgba[i * 4u + 3u] = 255u;
        }
    }
    SelectObject(mem_dc, old_obj);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(ctx.best, screen_dc);
    return ok != FALSE;
}
#endif

} // namespace

PresetCaptureWorker::~PresetCaptureWorker() {
    shutdown();
}

void PresetCaptureWorker::set_frame_grabber(FrameGrabFn fn) {
    std::lock_guard<std::mutex> lk(mutex_);
    grabber_override_ = std::move(fn);
}

void PresetCaptureWorker::ensure_started_locked() {
    if (worker_.joinable() || stopping_) {
        return;
    }
    worker_ = std::thread([this]() { run(); });
}

void PresetCaptureWorker::ensure_save_worker_started_locked() {
    if (save_worker_.joinable() || save_stopping_) {
        return;
    }
    save_worker_ = std::thread([this]() { run_save_worker(); });
}

std::uint64_t PresetCaptureWorker::request_preset_capture(
    std::uint32_t preset,
    art::PresetCaptureTier tier,
    art::CropRectNormalized crop) {
    if (preset == 0u || tier == art::PresetCaptureTier::None) {
        return 0u;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    if (stopping_ || busy_.load(std::memory_order_acquire) || pending_job_.kind != JobKind::None) {
        return 0u;
    }
    ensure_started_locked();
    const std::uint64_t seq = next_seq_++;
    pending_job_ = {};
    pending_job_.kind = JobKind::Preset;
    pending_job_.seq = seq;
    pending_job_.preset = preset;
    pending_job_.tier = tier;
    pending_job_.crop = crop;
    busy_.store(true, std::memory_order_release);
    wake_.notify_one();
    return seq;
}

std::uint64_t PresetCaptureWorker::request_probe_frame(art::CropRectNormalized crop) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (stopping_ || busy_.load(std::memory_order_acquire) || pending_job_.kind != JobKind::None) {
        return 0u;
    }
    ensure_started_locked();
    const std::uint64_t seq = next_seq_++;
    pending_job_ = {};
    pending_job_.kind = JobKind::Probe;
    pending_job_.seq = seq;
    pending_job_.crop = crop;
    busy_.store(true, std::memory_order_release);
    wake_.notify_one();
    return seq;
}

std::uint64_t PresetCaptureWorker::request_save_studio_frame(
    std::uint32_t preset,
    std::vector<std::uint32_t> car_rgba_512x256,
    std::shared_ptr<const std::vector<std::uint32_t>> empty_stage_512x256) {
    constexpr std::size_t kExpected =
        static_cast<std::size_t>(art::PresetPreviewStore::kWidth) *
        static_cast<std::size_t>(art::PresetPreviewStore::kHeight);
    if (preset == 0u || car_rgba_512x256.size() != kExpected) {
        return 0u;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    if (stopping_ || busy_.load(std::memory_order_acquire) || pending_job_.kind != JobKind::None) {
        return 0u;
    }
    ensure_started_locked();
    const std::uint64_t seq = next_seq_++;
    pending_job_ = {};
    pending_job_.kind = JobKind::SaveStudio;
    pending_job_.seq = seq;
    pending_job_.preset = preset;
    pending_job_.tier = art::PresetCaptureTier::Studio;
    pending_job_.car_rgba = std::move(car_rgba_512x256);
    pending_job_.empty_stage_rgba = std::move(empty_stage_512x256);
    busy_.store(true, std::memory_order_release);
    wake_.notify_one();
    return seq;
}

std::uint64_t PresetCaptureWorker::enqueue_studio_save(
    std::uint32_t preset,
    std::vector<std::uint32_t>&& car_rgba_512x256,
    std::shared_ptr<const std::vector<std::uint32_t>> empty_stage_512x256) {
    constexpr std::size_t kExpected =
        static_cast<std::size_t>(art::PresetPreviewStore::kWidth) *
        static_cast<std::size_t>(art::PresetPreviewStore::kHeight);
    constexpr std::size_t kMaxQueuedSaves = 16u;
    if (preset == 0u || car_rgba_512x256.size() != kExpected) {
        return 0u;
    }
    std::lock_guard<std::mutex> lk(save_mutex_);
    if (save_stopping_ || save_queue_.size() >= kMaxQueuedSaves) {
        return 0u;
    }
    ensure_save_worker_started_locked();
    const std::uint64_t seq = next_save_seq_++;
    SaveJob sj{};
    sj.seq = seq;
    sj.preset = preset;
    sj.car_rgba = std::move(car_rgba_512x256);
    sj.empty_stage_rgba = std::move(empty_stage_512x256);
    save_queue_.push_back(std::move(sj));
    pending_saves_.fetch_add(1u, std::memory_order_release);
    save_wake_.notify_one();
    return seq;
}

std::size_t PresetCaptureWorker::pending_save_count() const noexcept {
    return pending_saves_.load(std::memory_order_acquire);
}

void PresetCaptureWorker::drain_save_results(std::vector<PresetCaptureResult>& out) {
    std::lock_guard<std::mutex> lk(save_mutex_);
    while (!completed_saves_.empty()) {
        out.push_back(std::move(completed_saves_.front()));
        completed_saves_.pop_front();
    }
}

std::uint64_t PresetCaptureWorker::request_curtain_capture(
    std::uint32_t dst_w,
    std::uint32_t dst_h) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (stopping_ || busy_.load(std::memory_order_acquire) || pending_job_.kind != JobKind::None) {
        return 0u;
    }
    ensure_started_locked();
    const std::uint64_t seq = next_seq_++;
    pending_job_ = {};
    pending_job_.kind = JobKind::Curtain;
    pending_job_.seq = seq;
    pending_job_.curtain_w = std::clamp(dst_w, 64u, 1920u);
    pending_job_.curtain_h = std::clamp(dst_h, 36u, 1080u);
    busy_.store(true, std::memory_order_release);
    wake_.notify_one();
    return seq;
}

bool PresetCaptureWorker::is_busy() const noexcept {
    return busy_.load(std::memory_order_acquire);
}

bool PresetCaptureWorker::take_preset_result(PresetCaptureResult& out) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!completed_preset_.has_value()) {
        return false;
    }
    out = std::move(*completed_preset_);
    completed_preset_.reset();
    return true;
}

bool PresetCaptureWorker::take_probe_result(ProbeFrameResult& out) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!completed_probe_.has_value()) {
        return false;
    }
    out = std::move(*completed_probe_);
    completed_probe_.reset();
    return true;
}

bool PresetCaptureWorker::take_curtain_result(CurtainCaptureResult& out) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!completed_curtain_.has_value()) {
        return false;
    }
    out = std::move(*completed_curtain_);
    completed_curtain_.reset();
    return true;
}

void PresetCaptureWorker::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        stopping_ = true;
        pending_job_ = {};
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    busy_.store(false, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lk(save_mutex_);
        save_stopping_ = true;
    }
    save_wake_.notify_all();
    if (save_worker_.joinable()) {
        save_worker_.join();
    }
    pending_saves_.store(0u, std::memory_order_release);
}

bool PresetCaptureWorker::grab_live_frame_scaled(art::CropRectNormalized crop,
                                                 std::uint32_t dst_w,
                                                 std::uint32_t dst_h,
                                                 std::vector<std::uint8_t>& out_rgba) const {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (grabber_override_) {
            return false;
        }
    }
#ifdef _WIN32
    return grab_via_vise_core_scaled(crop, dst_w, dst_h, out_rgba);
#else
    (void)crop;
    (void)dst_w;
    (void)dst_h;
    (void)out_rgba;
    return false;
#endif
}

bool PresetCaptureWorker::grab_live_frame(std::uint32_t& out_w,
                                          std::uint32_t& out_h,
                                          std::vector<std::uint8_t>& out_rgba) const {
    FrameGrabFn custom;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        custom = grabber_override_;
    }
    if (custom) {
        return custom(out_w, out_h, out_rgba);
    }
#ifdef _WIN32
    if (grab_via_vise_core(out_w, out_h, out_rgba)) {
        return true;
    }
    return grab_via_print_window(out_w, out_h, out_rgba);
#else
    (void)out_w;
    (void)out_h;
    (void)out_rgba;
    return false;
#endif
}

void PresetCaptureWorker::run() {
    art::ScopedWicSession wic_session;
    std::unique_lock<std::mutex> lk(mutex_);
    while (!stopping_) {
        wake_.wait(lk, [&]() { return stopping_ || pending_job_.kind != JobKind::None; });
        if (stopping_) {
            break;
        }
        const Job job = std::move(pending_job_);
        pending_job_ = {};
        lk.unlock();

        if (job.kind == JobKind::SaveStudio) {
            PresetCaptureResult res{};
            res.seq = job.seq;
            res.preset = job.preset;
            res.tier = art::PresetCaptureTier::Studio;
            const std::uint32_t* empty_ptr =
                (job.empty_stage_rgba &&
                 job.empty_stage_rgba->size() == job.car_rgba.size())
                    ? job.empty_stage_rgba->data()
                    : nullptr;
            if (!art::composite_studio_cyclorama_512x256(
                    job.car_rgba.data(), empty_ptr, res.thumb_rgba)) {
                res.thumb_rgba = job.car_rgba;
            }
            if (res.thumb_rgba.size() ==
                static_cast<std::size_t>(art::PresetPreviewStore::kWidth * art::PresetPreviewStore::kHeight)) {
                res.ok = art::global_preset_preview_store().save(
                    job.preset, art::PresetCaptureTier::Studio, res.thumb_rgba.data());
            }
            lk.lock();
            completed_preset_ = std::move(res);
            busy_.store(pending_job_.kind != JobKind::None, std::memory_order_release);
            continue;
        }

        auto pack_rgba8_to_u32 = [](const std::vector<std::uint8_t>& src,
                                    std::vector<std::uint32_t>& dst) {
            const std::size_t pixels = src.size() / 4u;
            dst.resize(pixels);
            for (std::size_t i = 0u; i < pixels; ++i) {
                dst[i] = 0xFF000000u |
                         (static_cast<std::uint32_t>(src[i * 4u + 2u]) << 16u) |
                         (static_cast<std::uint32_t>(src[i * 4u + 1u]) << 8u) |
                         static_cast<std::uint32_t>(src[i * 4u + 0u]);
            }
        };

        if (job.kind == JobKind::Probe) {
            ProbeFrameResult res{};
            res.seq = job.seq;
            std::vector<std::uint8_t> scaled_rgba;
            if (grab_live_frame_scaled(
                    job.crop,
                    static_cast<std::uint32_t>(art::PresetPreviewStore::kWidth),
                    static_cast<std::uint32_t>(art::PresetPreviewStore::kHeight),
                    scaled_rgba)) {
                pack_rgba8_to_u32(scaled_rgba, res.rgba_512x256);
                res.ok = (res.rgba_512x256.size() ==
                          static_cast<std::size_t>(art::PresetPreviewStore::kWidth * art::PresetPreviewStore::kHeight));
            } else {
                std::uint32_t src_w = 0u;
                std::uint32_t src_h = 0u;
                std::vector<std::uint8_t> src_rgba;
                if (grab_live_frame(src_w, src_h, src_rgba) &&
                    art::crop_and_scale_rgba_to_512x256(
                        src_rgba.data(), src_w, src_h, job.crop, res.rgba_512x256)) {
                    res.ok = true;
                }
            }
            lk.lock();
            completed_probe_ = std::move(res);
            busy_.store(pending_job_.kind != JobKind::None, std::memory_order_release);
            continue;
        }

        if (job.kind == JobKind::Curtain) {
            CurtainCaptureResult res{};
            res.seq = job.seq;
            res.width = job.curtain_w;
            res.height = job.curtain_h;
            std::vector<std::uint8_t> scaled_rgba;
            if (grab_live_frame_scaled({0.0f, 0.0f, 1.0f, 1.0f},
                                       job.curtain_w, job.curtain_h, scaled_rgba) &&
                art::make_curtain_frame_rgba(
                    scaled_rgba.data(), job.curtain_w, job.curtain_h,
                    job.curtain_w, job.curtain_h, res.rgba)) {
                res.ok = true;
            } else {
                std::uint32_t src_w = 0u;
                std::uint32_t src_h = 0u;
                std::vector<std::uint8_t> src_rgba;
                if (grab_live_frame(src_w, src_h, src_rgba) &&
                    art::make_curtain_frame_rgba(
                        src_rgba.data(), src_w, src_h, job.curtain_w, job.curtain_h, res.rgba)) {
                    res.ok = true;
                }
            }
            lk.lock();
            completed_curtain_ = std::move(res);
            busy_.store(pending_job_.kind != JobKind::None, std::memory_order_release);
            continue;
        }

        std::uint32_t src_w = 0u;
        std::uint32_t src_h = 0u;
        std::vector<std::uint8_t> src_rgba;
        const bool grabbed = grab_live_frame(src_w, src_h, src_rgba);

        if (job.kind == JobKind::Preset) {
            PresetCaptureResult res{};
            res.seq = job.seq;
            res.preset = job.preset;
            res.tier = job.tier;
            if (grabbed &&
                art::crop_and_scale_rgba_to_512x256(
                    src_rgba.data(), src_w, src_h, job.crop, res.thumb_rgba)) {
                res.ok = art::global_preset_preview_store().save(
                    job.preset, job.tier, res.thumb_rgba.data());
            }
            lk.lock();
            completed_preset_ = std::move(res);
            busy_.store(pending_job_.kind != JobKind::None, std::memory_order_release);
        } else {
            lk.lock();
            busy_.store(pending_job_.kind != JobKind::None, std::memory_order_release);
        }
    }
    busy_.store(false, std::memory_order_release);
}

void PresetCaptureWorker::run_save_worker() {
    art::ScopedWicSession wic_session;
    std::unique_lock<std::mutex> lk(save_mutex_);
    while (true) {
        save_wake_.wait(lk, [&]() { return save_stopping_ || !save_queue_.empty(); });
        if (save_queue_.empty()) {
            if (save_stopping_) {
                break;
            }
            continue;
        }
        SaveJob job = std::move(save_queue_.front());
        save_queue_.pop_front();
        lk.unlock();

        PresetCaptureResult res{};
        res.seq = job.seq;
        res.preset = job.preset;
        res.tier = art::PresetCaptureTier::Studio;
        const std::uint32_t* empty_ptr =
            (job.empty_stage_rgba &&
             job.empty_stage_rgba->size() == job.car_rgba.size())
                ? job.empty_stage_rgba->data()
                : nullptr;
        if (!art::composite_studio_cyclorama_512x256(
                job.car_rgba.data(), empty_ptr, res.thumb_rgba)) {
            res.thumb_rgba = std::move(job.car_rgba);
        }
        if (res.thumb_rgba.size() ==
            static_cast<std::size_t>(art::PresetPreviewStore::kWidth * art::PresetPreviewStore::kHeight)) {
            res.ok = art::global_preset_preview_store().save(
                job.preset, art::PresetCaptureTier::Studio, res.thumb_rgba.data());
        }

        lk.lock();
        completed_saves_.push_back(std::move(res));
        pending_saves_.fetch_sub(1u, std::memory_order_release);
    }
}

} // namespace vise_menu
