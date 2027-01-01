#pragma once

#include "sdl3_gamepad.hpp"

#include <array>
#include <atomic>
#include <mutex>
#include <span>
#include <thread>

#ifdef _WIN32
#include <setupapi.h>
extern "C" {
#include <hidsdi.h>
}
#endif

namespace vise_menu {

inline constexpr std::int64_t kHidDiscoveryOpenIntervalMs = 2000;
inline constexpr std::int64_t kHidDiscoveryClosedIntervalMs = 4000;

// Sony HID enumeration policy: always allow one immediate startup scan even while
// the menu is closed so DualSense/DualShock chords work on first boot before F4 is
// pressed, then fall back to periodic slow backoff (4s closed, 2s open) so SetupDi
// never runs per frame.
[[nodiscard]] inline constexpr bool hid_discovery_should_scan(bool active_discovery,
                                                              bool initial_scan_done,
                                                              std::int64_t last_scan_ms,
                                                              std::int64_t now_ms) noexcept {
    if (!initial_scan_done) {
        return true;
    }
    const std::int64_t interval = active_discovery
        ? kHidDiscoveryOpenIntervalMs
        : kHidDiscoveryClosedIntervalMs;
    return last_scan_ms == 0 || now_ms < last_scan_ms || (now_ms - last_scan_ms) >= interval;
}

[[nodiscard]] inline constexpr std::uint32_t hid_discovery_wait_ms(bool active_discovery,
                                                                   bool initial_scan_done,
                                                                   std::int64_t last_scan_ms,
                                                                   std::int64_t now_ms) noexcept {
    if (!initial_scan_done) {
        return 0u;
    }
    const std::int64_t interval = active_discovery
        ? kHidDiscoveryOpenIntervalMs
        : kHidDiscoveryClosedIntervalMs;
    if (last_scan_ms == 0 || now_ms < last_scan_ms) {
        return 0u;
    }
    const std::int64_t elapsed = now_ms - last_scan_ms;
    if (elapsed >= interval) {
        return 0u;
    }
    return static_cast<std::uint32_t>(interval - elapsed);
}

[[nodiscard]] inline constexpr GamepadKind sony_hid_kind(std::uint16_t product) noexcept {
    switch (product) {
        case 0x05C4: case 0x09CC: case 0x0BA0: return GamepadKind::DualShock;
        case 0x0CE6: case 0x0DF2: return GamepadKind::DualSense;
        default: return GamepadKind::None;
    }
}

[[nodiscard]] inline bool decode_sony_hid_report(std::uint16_t product,
                                                std::span<const std::uint8_t> report,
                                                GamepadSnapshot& out) {
    const auto kind = sony_hid_kind(product);
    if (kind == GamepadKind::None || report.empty()) {
        return false;
    }

    // Sony USB reports start at byte 1. Enhanced Bluetooth reports add a
    // transport header. Basic Bluetooth reports use the DS4 button layout.
    std::size_t offset = 1u;
    bool sense_layout = kind == GamepadKind::DualSense;
    switch (report[0]) {
        case 0x01:
            sense_layout = sense_layout && report.size() > 10u;
            break;
        case 0x11:
            if (sense_layout || (report.size() > 1u && (report[1] & 0x80u) == 0u)) {
                return false;
            }
            offset = 3u;
            break;
        case 0x31:
            if (!sense_layout) {
                return false;
            }
            offset = 2u;
            break;
        default:
            return false;
    }

    const std::size_t buttons_at = sense_layout ? 7u : 4u;
    const std::size_t triggers_at = sense_layout ? 4u : 7u;
    if (report.size() < offset + buttons_at + 3u || report.size() < offset + triggers_at + 2u) {
        return false;
    }
    const auto data = report.subspan(offset);
    if (product == 0x0BA0 && data.size() > 31u && (data[31] & 0x04u)) {
        return false;
    }

    static constexpr std::array<std::uint32_t, 9> hats{
        kPadBtnDpadUp, kPadBtnDpadUp | kPadBtnDpadRight, kPadBtnDpadRight,
        kPadBtnDpadDown | kPadBtnDpadRight, kPadBtnDpadDown, kPadBtnDpadDown | kPadBtnDpadLeft,
        kPadBtnDpadLeft, kPadBtnDpadUp | kPadBtnDpadLeft, 0u
    };
    const auto hat = data[buttons_at] & 0x0Fu;
    std::uint32_t buttons = hat < hats.size() ? hats[hat] : 0u;
    const auto add = [&](std::size_t index, std::uint8_t mask, std::uint32_t button) {
        if (data[buttons_at + index] & mask) {
            buttons |= button;
        }
    };
    add(0, 0x10, kPadBtnSquare);
    add(0, 0x20, kPadBtnCross);
    add(0, 0x40, kPadBtnCircle);
    add(0, 0x80, kPadBtnTriangle);
    add(1, 0x01, kPadBtnL1);
    add(1, 0x02, kPadBtnR1);
    add(1, 0x10, kPadBtnCreate);
    add(1, 0x20, kPadBtnOptions);
    add(1, 0x40, kPadBtnL3);
    add(1, 0x80, kPadBtnR3);
    add(2, 0x02, kPadBtnTouchpad);

    const auto stick = [](std::uint8_t raw, bool invert) {
        const int centered = static_cast<int>(raw) - 128;
        const int scaled = centered < 0 ? centered * 256 : centered * 32767 / 127;
        return normalize_sdl3_stick_axis(static_cast<std::int16_t>(scaled), invert);
    };
    out.connected = true;
    out.kind = kind;
    out.backend = GamepadBackend::Hid;
    out.device_name = product == 0x0DF2 ? "DualSense Edge" :
        kind == GamepadKind::DualSense ? "DualSense" : "DualShock 4";
    out.buttons = buttons;
    out.left_x = stick(data[0], false);
    out.left_y = stick(data[1], true);
    out.right_x = stick(data[2], false);
    out.right_y = stick(data[3], true);
    out.left_trigger = data[triggers_at] / 255.0f;
    out.right_trigger = data[triggers_at + 1u] / 255.0f;
    return true;
}

#ifdef _WIN32

class HidGamepadPoller {
public:
    HidGamepadPoller() = default;
    HidGamepadPoller(const HidGamepadPoller&) = delete;
    HidGamepadPoller& operator=(const HidGamepadPoller&) = delete;

    ~HidGamepadPoller() {
        shutdown();
    }

    // Present only copies the worker's last report. SetupDi / CreateFile stay on the worker.
    [[nodiscard]] bool poll(std::int64_t now_ms, GamepadSnapshot& out) {
        (void)now_ms;
        ensure_worker();
        GamepadSnapshot snap{};
        {
            std::lock_guard<std::mutex> lock(publish_mu_);
            snap = published_;
        }
        if (!snap.connected) {
            return false;
        }
        out = std::move(snap);
        return true;
    }

    // Menu-open accelerates Sony HID hot-plug polling; menu-closed still runs an initial
    // boot scan and slow periodic backoff so DualSense chords work before pressing F4.
    void set_discovery(bool enabled) noexcept {
        const bool prev = discovery_.exchange(enabled, std::memory_order_acq_rel);
        if (enabled && !prev && event_ != nullptr) {
            (void)SetEvent(event_);
        }
    }

    void release_device() noexcept {
        release_.store(true, std::memory_order_release);
        if (event_ != nullptr) {
            (void)SetEvent(event_);
        }
    }

    void shutdown() noexcept {
        const bool was_started = started_.exchange(false, std::memory_order_acq_rel);
        stop_.store(true, std::memory_order_release);
        if (event_ != nullptr) {
            (void)SetEvent(event_);
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        if (was_started || device_ != INVALID_HANDLE_VALUE) {
            close_device();
        }
        if (event_ != nullptr) {
            CloseHandle(event_);
            event_ = nullptr;
        }
        if (setupapi_ != nullptr) {
            FreeLibrary(setupapi_);
            setupapi_ = nullptr;
        }
        if (hid_ != nullptr) {
            FreeLibrary(hid_);
            hid_ = nullptr;
        }
        resolved_ = false;
        initial_scan_done_ = false;
        last_scan_ms_ = 0;
        {
            std::lock_guard<std::mutex> lock(publish_mu_);
            published_ = {};
        }
    }

private:
    template<class Fn>
    static bool load(HMODULE module, const char* name, Fn& out) noexcept {
        out = reinterpret_cast<Fn>(GetProcAddress(module, name));
        return out != nullptr;
    }

    [[nodiscard]] bool resolve() noexcept {
        if (hid_ || setupapi_) return resolved_;
        hid_ = LoadLibraryW(L"hid.dll");
        setupapi_ = LoadLibraryW(L"setupapi.dll");
        if (!hid_ || !setupapi_) return false;
        if (!event_) event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        read_.hEvent = event_;
        resolved_ = event_ &&
            load(hid_, "HidD_GetHidGuid", get_guid_) &&
            load(hid_, "HidD_GetAttributes", get_attributes_) &&
            load(hid_, "HidD_GetPreparsedData", get_preparsed_) &&
            load(hid_, "HidD_FreePreparsedData", free_preparsed_) &&
            load(hid_, "HidP_GetCaps", get_caps_) &&
            load(setupapi_, "SetupDiGetClassDevsW", get_devices_) &&
            load(setupapi_, "SetupDiEnumDeviceInterfaces", enum_interfaces_) &&
            load(setupapi_, "SetupDiGetDeviceInterfaceDetailW", get_detail_) &&
            load(setupapi_, "SetupDiDestroyDeviceInfoList", free_devices_);
        return resolved_;
    }

    void ensure_worker() noexcept {
        if (started_.load(std::memory_order_acquire) || stop_.load(std::memory_order_acquire)) {
            return;
        }
        bool expected = false;
        if (!started_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return;
        }
        if (event_ == nullptr) {
            event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        }
        if (event_ == nullptr) {
            started_.store(false, std::memory_order_release);
            return;
        }
        try {
            worker_ = std::thread([this] { worker_main(); });
        } catch (...) {
            started_.store(false, std::memory_order_release);
        }
    }

    void worker_main() noexcept {
        while (!stop_.load(std::memory_order_acquire)) {
            if (release_.exchange(false, std::memory_order_acq_rel)) {
                close_device();
            }
            if (device_ == INVALID_HANDLE_VALUE) {
                const bool active = discovery_.load(std::memory_order_acquire);
                const std::int64_t now_ms = static_cast<std::int64_t>(GetTickCount64());
                if (!hid_discovery_should_scan(active, initial_scan_done_, last_scan_ms_, now_ms)) {
                    const DWORD wait_ms = static_cast<DWORD>(
                        hid_discovery_wait_ms(active, initial_scan_done_, last_scan_ms_, now_ms));
                    if (wait_ms > 0u) {
                        if (event_ != nullptr) {
                            (void)WaitForSingleObject(event_, wait_ms);
                            (void)ResetEvent(event_);
                        } else {
                            Sleep(wait_ms);
                        }
                    }
                    continue;
                }
                if (resolve()) {
                    scan();
                }
                initial_scan_done_ = true;
                last_scan_ms_ = static_cast<std::int64_t>(GetTickCount64());
                if (device_ == INVALID_HANDLE_VALUE) {
                    publish({});
                    const bool active_after = discovery_.load(std::memory_order_acquire);
                    const DWORD wait_ms = static_cast<DWORD>(
                        active_after ? kHidDiscoveryOpenIntervalMs : kHidDiscoveryClosedIntervalMs);
                    if (event_ != nullptr) {
                        (void)WaitForSingleObject(event_, wait_ms);
                        (void)ResetEvent(event_);
                    } else {
                        Sleep(wait_ms);
                    }
                    continue;
                }
                last_report_ms_ = last_scan_ms_;
            }

            for (int i = 0; device_ != INVALID_HANDLE_VALUE && i < 8; ++i) {
                if (stop_.load(std::memory_order_acquire) ||
                    release_.load(std::memory_order_acquire)) {
                    break;
                }
                DWORD bytes = 0;
                if (pending_) {
                    const DWORD wait = WaitForSingleObject(event_, 8u);
                    if (wait == WAIT_TIMEOUT) {
                        break;
                    }
                    if (!GetOverlappedResult(device_, &read_, &bytes, FALSE)) {
                        if (GetLastError() != ERROR_IO_INCOMPLETE) {
                            pending_ = false;
                            close_device();
                        }
                        break;
                    }
                    pending_ = false;
                } else {
                    ResetEvent(event_);
                    if (!ReadFile(device_, report_.data(), report_size_, &bytes, &read_)) {
                        pending_ = GetLastError() == ERROR_IO_PENDING;
                        if (!pending_) {
                            close_device();
                        }
                        break;
                    }
                }
                if (bytes == 0 || bytes > report_.size()) {
                    close_device();
                    break;
                }
                GamepadSnapshot decoded{};
                if (decode_sony_hid_report(product_, {report_.data(), bytes}, decoded)) {
                    last_report_ms_ = GetTickCount64();
                    publish(decoded);
                }
            }
            const auto now_ms = static_cast<std::int64_t>(GetTickCount64());
            if (device_ != INVALID_HANDLE_VALUE && now_ms - last_report_ms_ > 1000) {
                close_device();
                publish({});
            }
            if (device_ == INVALID_HANDLE_VALUE) {
                continue;
            }
            if (!pending_) {
                (void)WaitForSingleObject(event_, 4u);
            }
        }
        close_device();
        publish({});
    }

    void publish(const GamepadSnapshot& snap) noexcept {
        try {
            std::lock_guard<std::mutex> lock(publish_mu_);
            published_ = snap;
        } catch (...) {
        }
    }

    void close_device() noexcept {
        if (device_ != INVALID_HANDLE_VALUE) {
            if (pending_) {
                (void)CancelIoEx(device_, &read_);
                DWORD transferred = 0;
                (void)GetOverlappedResult(device_, &read_, &transferred, TRUE);
            }
            CloseHandle(device_);
        }
        device_ = INVALID_HANDLE_VALUE;
        pending_ = false;
    }

    void scan() noexcept {
        GUID guid{};
        get_guid_(&guid);
        const auto devices = get_devices_(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devices == INVALID_HANDLE_VALUE) return;

        DWORD index = next_interface_;
        while (device_ == INVALID_HANDLE_VALUE) {
            SP_DEVICE_INTERFACE_DATA iface{};
            iface.cbSize = sizeof(iface);
            if (!enum_interfaces_(devices, nullptr, &guid, index, &iface)) {
                if (next_interface_ == 0) break;
                next_interface_ = 0;
                index = 0;
                continue;
            }
            ++index;

            // Device interface paths are variable length.
            alignas(SP_DEVICE_INTERFACE_DETAIL_DATA_W) std::array<std::byte, 4096> detail_buffer{};
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buffer.data());
            detail->cbSize = sizeof(*detail);
            if (!get_detail_(devices, &iface, detail, static_cast<DWORD>(detail_buffer.size()),
                             nullptr, nullptr)) continue;

            const auto handle = CreateFileW(detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                           nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (handle == INVALID_HANDLE_VALUE) continue;

            HIDD_ATTRIBUTES attr{};
            attr.Size = sizeof(attr);
            PHIDP_PREPARSED_DATA preparsed = nullptr;
            if (get_attributes_(handle, &attr) && attr.VendorID == 0x054Cu &&
                sony_hid_kind(attr.ProductID) != GamepadKind::None && get_preparsed_(handle, &preparsed)) {
                HIDP_CAPS caps{};
                const auto status = get_caps_(preparsed, &caps);
                (void)free_preparsed_(preparsed);
                if (status == HIDP_STATUS_SUCCESS && caps.UsagePage == 1u &&
                    (caps.Usage == 4u || caps.Usage == 5u) &&
                    caps.InputReportByteLength >= 10u && caps.InputReportByteLength <= report_.size()) {
                    device_ = handle;
                    product_ = attr.ProductID;
                    report_size_ = caps.InputReportByteLength;
                    next_interface_ = index;
                    continue;
                }
            }
            CloseHandle(handle);
        }
        (void)free_devices_(devices);
    }

    HMODULE hid_ = nullptr;
    HMODULE setupapi_ = nullptr;
    bool resolved_ = false;
    HANDLE event_ = nullptr;
    HANDLE device_ = INVALID_HANDLE_VALUE;
    OVERLAPPED read_{};
    bool pending_ = false;
    DWORD report_size_ = 0;
    DWORD next_interface_ = 0;
    std::uint16_t product_ = 0;
    std::array<std::uint8_t, 128> report_{};
    std::int64_t last_report_ms_ = 0;
    std::int64_t last_scan_ms_ = 0;
    bool initial_scan_done_ = false;
    std::mutex publish_mu_{};
    GamepadSnapshot published_{};
    std::thread worker_{};
    std::atomic<bool> started_{false};
    std::atomic<bool> stop_{false};
    std::atomic<bool> discovery_{true};
    std::atomic<bool> release_{false};

    decltype(&HidD_GetHidGuid) get_guid_ = nullptr;
    decltype(&HidD_GetAttributes) get_attributes_ = nullptr;
    decltype(&HidD_GetPreparsedData) get_preparsed_ = nullptr;
    decltype(&HidD_FreePreparsedData) free_preparsed_ = nullptr;
    decltype(&HidP_GetCaps) get_caps_ = nullptr;
    decltype(&SetupDiGetClassDevsW) get_devices_ = nullptr;
    decltype(&SetupDiEnumDeviceInterfaces) enum_interfaces_ = nullptr;
    decltype(&SetupDiGetDeviceInterfaceDetailW) get_detail_ = nullptr;
    decltype(&SetupDiDestroyDeviceInfoList) free_devices_ = nullptr;
};

#endif

class NativeGamepadPoller {
public:
    void set_hid_discovery(bool enabled) noexcept {
#ifdef _WIN32
        hid_.set_discovery(enabled);
#else
        (void)enabled;
#endif
    }

    [[nodiscard]] bool poll(std::int64_t now_ms, GamepadSnapshot& out) {
        const bool sdl_connected = sdl_.poll(now_ms, out);
#ifdef _WIN32
        if (sdl_connected && is_playstation_gamepad(out.kind)) {
            hid_.release_device();
        } else if (hid_.poll(now_ms, out)) {
            return true;
        }
#endif
        return sdl_connected;
    }

    void rumble(std::uint16_t low, std::uint16_t high, std::uint32_t duration) noexcept {
        sdl_.rumble(low, high, duration);
    }

    void shutdown() noexcept {
        sdl_.shutdown();
#ifdef _WIN32
        hid_.shutdown();
#endif
    }

private:
    Sdl3GamepadPoller sdl_{};
#ifdef _WIN32
    HidGamepadPoller hid_{};
#endif
};

} // namespace vise_menu
