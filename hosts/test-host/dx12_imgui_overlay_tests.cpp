#ifndef _WIN32
#  error "dx12_imgui_overlay_tests.cpp is Windows-only"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <vise/dx12_imgui_overlay.hpp>

namespace vise::core {
void vise_picture_note_overlay_device(void* device, void* queue) noexcept;
bool picture_gpu_submit_lock_for(void* queue) noexcept;
} // namespace vise::core
#include <vise/external_hud.hpp>
#include <vise/external_hud_images.hpp>
#include <vise/overlay_asset_validation.hpp>
#include <vise/offline_core.hpp>
#include <vise.hpp>

#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
#  include <imgui.h>
#endif

#include <vise/offline_plugin.hpp>
#include "dx12_overlay_test_config.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
using vise::core::Dx12ImGuiOverlay;
using vise::core::Dx12ImGuiStats;
using vise::core::Dx12OverlayStatus;
using vise::offline::Core;
using vise::offline::PluginLoadError;

constexpr UINT kInitialWidth = 640u;
constexpr WPARAM kFakeNcDestroy = 0x5649u; // marks the test's own WM_NCDESTROY
constexpr UINT kInitialHeight = 360u;
constexpr UINT kResizedWidth = 800u;
constexpr UINT kResizedHeight = 450u;
constexpr UINT kBufferCount = 2u;
constexpr wchar_t kWindowClassName[] = L"ViseDx12ImGuiOverlayTestWindowClass";
constexpr wchar_t kWindowTitle[] = L"VISE DX12 ImGui Overlay Test";
// UTF-8 bytes for "ícone café.png", so the source file needs no non-ASCII.
constexpr const char* kUtf8Image = "\xC3\xAD" "cone caf\xC3\xA9" ".png";

int fail(const char* message)
{
    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: %s\n", message);
    return 1;
}

int fail_hr(const char* step, HRESULT hr)
{
    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: %s failed (HRESULT 0x%08lX)\n",
                 step, static_cast<unsigned long>(hr));
    return 1;
}

int fail_win32(const char* step, DWORD error)
{
    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: %s failed (Win32 error %lu)\n",
                 step, static_cast<unsigned long>(error));
    return 1;
}

struct WindowMessageCounts {
    unsigned keydown_a = 0u;
    unsigned keydown_insert = 0u;
    unsigned keydown_f2 = 0u;
};

WindowMessageCounts g_msg_counts{};

LRESULT CALLBACK test_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCDESTROY && wparam == kFakeNcDestroy)
        return 0; // the window lives on; only the overlay's unhook path runs
    if (message == WM_KEYDOWN) {
        if (wparam == 'A')
            ++g_msg_counts.keydown_a;
        else if (wparam == VK_INSERT)
            ++g_msg_counts.keydown_insert;
        else if (wparam == VK_F2)
            ++g_msg_counts.keydown_f2;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

struct HiddenWindow {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    bool class_registered = false;

    ~HiddenWindow()
    {
        if (hwnd != nullptr) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (class_registered) {
            UnregisterClassW(kWindowClassName, instance);
            class_registered = false;
        }
    }

    int create()
    {
        instance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = test_window_proc;
        wc.hInstance = instance;
        wc.lpszClassName = kWindowClassName;

        if (RegisterClassExW(&wc) == 0u)
            return fail_win32("RegisterClassExW", GetLastError());
        class_registered = true;

        const DWORD style = WS_OVERLAPPEDWINDOW;
        RECT rect{0, 0, static_cast<LONG>(kInitialWidth), static_cast<LONG>(kInitialHeight)};
        if (!AdjustWindowRect(&rect, style, FALSE))
            return fail_win32("AdjustWindowRect", GetLastError());

        hwnd = CreateWindowExW(
            0u,
            kWindowClassName,
            kWindowTitle,
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            rect.right - rect.left,
            rect.bottom - rect.top,
            nullptr,
            nullptr,
            instance,
            nullptr);
        if (hwnd == nullptr)
            return fail_win32("CreateWindowExW", GetLastError());

        return 0;
    }
};

struct WarpDx12Fixture {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> command_queue;
    ComPtr<IDXGISwapChain3> swap_chain;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> command_list;
    ComPtr<ID3D12Fence> fence;
    HANDLE fence_event = nullptr;
    UINT64 fence_value = 0u;

    ~WarpDx12Fixture()
    {
        (void)wait_for_gpu();
        if (fence_event != nullptr) {
            CloseHandle(fence_event);
            fence_event = nullptr;
        }
        fence.Reset();
        command_list.Reset();
        allocator.Reset();
        swap_chain.Reset();
        command_queue.Reset();
        device.Reset();
        adapter.Reset();
        factory.Reset();
    }

    int initialize(HWND hwnd)
    {
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr))
            return fail_hr("CreateDXGIFactory1", hr);

        hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::EnumWarpAdapter", hr);

        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
        if (FAILED(hr))
            return fail_hr("D3D12CreateDevice (WARP)", hr);

        D3D12_COMMAND_QUEUE_DESC qdesc{};
        qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qdesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qdesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        qdesc.NodeMask = 0u;
        hr = device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&command_queue));
        if (FAILED(hr))
            return fail_hr("ID3D12Device::CreateCommandQueue", hr);

        DXGI_SWAP_CHAIN_DESC1 sdesc{};
        sdesc.Width = kInitialWidth;
        sdesc.Height = kInitialHeight;
        sdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sdesc.Stereo = FALSE;
        sdesc.SampleDesc.Count = 1u;
        sdesc.SampleDesc.Quality = 0u;
        sdesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sdesc.BufferCount = kBufferCount;
        sdesc.Scaling = DXGI_SCALING_STRETCH;
        sdesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sdesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        sdesc.Flags = 0u;

        ComPtr<IDXGISwapChain1> swap_chain1;
        hr = factory->CreateSwapChainForHwnd(
            command_queue.Get(), hwnd, &sdesc, nullptr, nullptr, &swap_chain1);
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::CreateSwapChainForHwnd", hr);

        hr = factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        if (FAILED(hr))
            return fail_hr("IDXGIFactory4::MakeWindowAssociation", hr);

        hr = swap_chain1.As(&swap_chain);
        if (FAILED(hr))
            return fail_hr("IDXGISwapChain1::As(IDXGISwapChain3)", hr);

        hr = device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
        if (FAILED(hr))
            return fail_hr("CreateCommandAllocator", hr);

        hr = device->CreateCommandList(
            0u, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
            IID_PPV_ARGS(&command_list));
        if (FAILED(hr))
            return fail_hr("CreateCommandList", hr);

        hr = command_list->Close();
        if (FAILED(hr))
            return fail_hr("Initial CommandList::Close", hr);

        hr = device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
        if (FAILED(hr))
            return fail_hr("CreateFence", hr);

        fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (fence_event == nullptr)
            return fail_win32("CreateEventW", GetLastError());

        return 0;
    }

    HRESULT submit_noop_list()
    {
        HRESULT hr = wait_for_gpu();
        if (FAILED(hr))
            return hr;
        hr = allocator->Reset();
        if (FAILED(hr))
            return hr;
        hr = command_list->Reset(allocator.Get(), nullptr);
        if (FAILED(hr))
            return hr;
        hr = command_list->Close();
        if (FAILED(hr))
            return hr;

        ID3D12CommandList* lists[] = {command_list.Get()};
        command_queue->ExecuteCommandLists(1u, lists);
        return wait_for_gpu();
    }

    HRESULT wait_for_gpu()
    {
        if (!command_queue || !fence || fence_event == nullptr)
            return S_OK;
        const UINT64 target = ++fence_value;
        HRESULT hr = command_queue->Signal(fence.Get(), target);
        if (FAILED(hr))
            return hr;
        if (fence->GetCompletedValue() < target) {
            hr = fence->SetEventOnCompletion(target, fence_event);
            if (FAILED(hr))
                return hr;
            if (WaitForSingleObject(fence_event, INFINITE) != WAIT_OBJECT_0)
                return HRESULT_FROM_WIN32(GetLastError());
        }
        return S_OK;
    }
};

struct PluginTestState {
    unsigned loaded_logs = 0u;
    unsigned frame_logs = 0u;
    unsigned shutdown_logs = 0u;
    unsigned observed_callbacks = 0u;
    unsigned observed_offline_ui = 0u;
    unsigned c_render_callbacks = 0u;
    unsigned cpp_render_callbacks = 0u;
    bool image_drawn = false; // temporary local image smoke test
    bool utf8_image_drawn = false;
    bool abs_image_drawn = false;
    bool abs_image_rel_rejected = false;
    bool font_available = false;
    uint32_t font_id = 0;
    uint32_t font_id_big = 0;
    bool font_deduped = false;
    bool font_reject_dot = false;
    bool font_reject_txt = false;
    int font_push_frame1 = -1;
    int font_push_frame2 = -1;
    float font_w = 0.0f;
    float font_h = 0.0f;
    float font_w_big = 0.0f;
    float font_h_big = 0.0f;
    bool font_drew = false;
    uint32_t canvas_id = 0u;
    bool canvas_updated = false;
    bool compat_layer_drew = false;
    bool canvas_drew_frame1 = false;
    bool canvas_drew_frame2 = false;
    bool canvas_destroyed = false;
    bool canvas_bounds_rejected = false;
    float viewport_w_frame1 = 0.0f;
    float viewport_h_frame1 = 0.0f;
    float viewport_w_frame2 = 0.0f;
    float viewport_h_frame2 = 0.0f;
    bool px_api_present = false;
    float px_regular_w[2]{};
    float px_regular_h[2]{};
    float px_semibold_w[2]{};
    float px_bad_size_w = -1.0f;
    float px_bad_weight_w = -1.0f;
    bool abi110_api_present = false;
    bool abi110_canvas_ok = false;
    bool abi110_canvas_destroyed = false;
    bool abi110_clip_isolated = false;
    uint32_t abi110_canvas_id = 0u;
    bool layer_draw_enabled = false;
    unsigned layer_draws = 0u;
    uint32_t upload_canvas_id = 0u;
    unsigned upload_canvas_draws = 0u;
    bool one_frame_canvas = false;
};

void log_sink(void* ctx, vise_log_level_t, vise_str_view_t message) noexcept
{
    auto& state = *static_cast<PluginTestState*>(ctx);
    const auto text = message.data ? vise::view(message) : std::string_view{};
    if (text == "ui fixture loaded")
        ++state.loaded_logs;
    else if (text == "ui fixture frame")
        ++state.frame_logs;
    else if (text == "ui fixture shutdown")
        ++state.shutdown_logs;
}

void observe_tab(void* ctx, vise_str_view_t tab_name) noexcept
{
    auto& state = *static_cast<PluginTestState*>(ctx);
    ++state.observed_callbacks;
    if (tab_name.data && vise::view(tab_name) == "Offline UI")
        ++state.observed_offline_ui;
}

void c_render_callback(void* user)
{
    auto& state = *static_cast<PluginTestState*>(user);
    ++state.c_render_callbacks;
#if defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY
    ImGui::Text("C callback frame #%u", state.c_render_callbacks);
#endif
}

int verify_device_healthy(ID3D12Device* device, const char* phase)
{
    const HRESULT removed = device->GetDeviceRemovedReason();
    if (FAILED(removed))
        return fail_hr(phase, removed);

    ComPtr<ID3D12InfoQueue> info_queue;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&info_queue))) && info_queue) {
        const UINT64 count = info_queue->GetNumStoredMessages();
        for (UINT64 i = 0u; i < count; ++i) {
            SIZE_T len = 0u;
            if (FAILED(info_queue->GetMessage(i, nullptr, &len)) || len == 0u)
                continue;
            std::string storage(len, '\0');
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (SUCCEEDED(info_queue->GetMessage(i, msg, &len))) {
                if (msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
                    msg->Severity == D3D12_MESSAGE_SEVERITY_ERROR) {
                    std::fprintf(stderr, "VISE DX12 ImGui overlay tests: D3D12 error (%s): %s\n",
                                 phase, msg->pDescription ? msg->pDescription : "(null)");
                    return 1;
                }
            }
        }
        info_queue->ClearStoredMessages();
    }

    return 0;
}

int test_present_reentrancy()
{
    using vise::core::Dx12PresentEntry;
    using vise::core::classify_dx12_present_entry;
    using vise::core::kMaxExecuteListsRecursionDepth;
    using vise::core::kMaxPresentRecursionDepth;
    using vise::core::kMaxResizeRecursionDepth;

    if (classify_dx12_present_entry(0u, kMaxPresentRecursionDepth) != Dx12PresentEntry::outermost)
        return fail("depth 0 should be the outermost present entry");
    for (uint32_t depth = 1u; depth < kMaxPresentRecursionDepth; ++depth) {
        if (classify_dx12_present_entry(depth, kMaxPresentRecursionDepth) !=
            Dx12PresentEntry::nested_passthrough) {
            return fail("depth 1..7 should pass through without rendering again");
        }
    }
    if (classify_dx12_present_entry(kMaxPresentRecursionDepth, kMaxPresentRecursionDepth) !=
            Dx12PresentEntry::cycle_break ||
        classify_dx12_present_entry(kMaxPresentRecursionDepth + 4u, kMaxPresentRecursionDepth) !=
            Dx12PresentEntry::cycle_break)
        return fail("depth >= 8 should break a present hook cycle");
    static_assert(kMaxExecuteListsRecursionDepth == 8u);
    static_assert(kMaxResizeRecursionDepth == 8u);
    static_assert(kMaxPresentRecursionDepth == 8u);

    struct MockChain {
        void** vptr = nullptr;
        uint32_t present_entries = 0u;
        uint32_t present1_entries = 0u;
        int mode = 0;
    };

    auto mock_qi = [](IUnknown*, REFIID, void** out) -> HRESULT {
        if (out != nullptr)
            *out = nullptr;
        return E_NOINTERFACE;
    };
    auto mock_addref = [](IUnknown*) -> ULONG { return 2u; };
    auto mock_release = [](IUnknown*) -> ULONG { return 1u; };
    auto mock_stub = [](IUnknown*) -> HRESULT { return S_OK; };
    auto mock_present1 = [](IDXGISwapChain1* swap_chain, UINT, UINT, const DXGI_PRESENT_PARAMETERS*) -> HRESULT {
        auto* self = reinterpret_cast<MockChain*>(swap_chain);
        ++self->present1_entries;
        return S_OK;
    };
    auto mock_present = [](IDXGISwapChain* swap_chain, UINT sync, UINT flags) -> HRESULT {
        auto* self = reinterpret_cast<MockChain*>(swap_chain);
        ++self->present_entries;
        void** const vt = *reinterpret_cast<void***>(swap_chain);
        if (self->mode == 0) {
            using Present1Fn = HRESULT(WINAPI*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
            return reinterpret_cast<Present1Fn>(vt[Dx12ImGuiOverlay::present1_vtable_slot])(
                reinterpret_cast<IDXGISwapChain1*>(swap_chain), sync, flags, nullptr);
        }
        using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
        return reinterpret_cast<PresentFn>(vt[Dx12ImGuiOverlay::present_vtable_slot])(
            swap_chain, sync, flags);
    };

    constexpr std::size_t kSlots = 48u;
    void* swap_slots[kSlots]{};
    void* queue_slots[16]{};
    for (std::size_t i = 0; i < kSlots; ++i)
        swap_slots[i] = reinterpret_cast<void*>(+mock_stub);
    swap_slots[0] = reinterpret_cast<void*>(+mock_qi);
    swap_slots[1] = reinterpret_cast<void*>(+mock_addref);
    swap_slots[2] = reinterpret_cast<void*>(+mock_release);
    swap_slots[Dx12ImGuiOverlay::present_vtable_slot] = reinterpret_cast<void*>(+mock_present);
    swap_slots[Dx12ImGuiOverlay::present1_vtable_slot] = reinterpret_cast<void*>(+mock_present1);
    for (void*& slot : queue_slots) {
        slot = reinterpret_cast<void*>(+mock_stub);
        (void)slot;
    }
    queue_slots[0] = reinterpret_cast<void*>(+mock_qi);
    queue_slots[1] = reinterpret_cast<void*>(+mock_addref);
    queue_slots[2] = reinterpret_cast<void*>(+mock_release);

    MockChain chain{};
    chain.vptr = swap_slots;
    MockChain queue{};
    queue.vptr = queue_slots;

    auto call_present = [](MockChain& object) -> HRESULT {
        void** const vt = *reinterpret_cast<void***>(&object);
        using PresentFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
        return reinterpret_cast<PresentFn>(vt[Dx12ImGuiOverlay::present_vtable_slot])(
            reinterpret_cast<IDXGISwapChain*>(&object), 0u, 0u);
    };

    {
        Dx12ImGuiOverlay overlay;
        const HRESULT installed = overlay.install_for(
            reinterpret_cast<IDXGISwapChain3*>(&chain),
            reinterpret_cast<ID3D12CommandQueue*>(&queue));
        if (FAILED(installed))
            return fail_hr("synthetic Present->Present1 install_for", installed);
        const HRESULT hr = call_present(chain);
        if (FAILED(hr))
            return fail_hr("synthetic Present->Present1", hr);
        if (overlay.stats().present_calls != 1u || chain.present_entries != 1u ||
            chain.present1_entries != 1u)
            return fail("Present calling Present1 rendered more than once");
        const HRESULT again = call_present(chain);
        if (FAILED(again) || overlay.stats().present_calls != 2u)
            return fail("present depth was not released after Present->Present1");
        overlay.uninstall();
    }

    chain.present_entries = 0u;
    chain.present1_entries = 0u;
    chain.mode = 1;
    swap_slots[Dx12ImGuiOverlay::present_vtable_slot] = reinterpret_cast<void*>(+mock_present);
    swap_slots[Dx12ImGuiOverlay::present1_vtable_slot] = reinterpret_cast<void*>(+mock_present1);

    {
        Dx12ImGuiOverlay overlay;
        const HRESULT installed = overlay.install_for(
            reinterpret_cast<IDXGISwapChain3*>(&chain),
            reinterpret_cast<ID3D12CommandQueue*>(&queue));
        if (FAILED(installed))
            return fail_hr("synthetic present cycle install_for", installed);
        const HRESULT hr = call_present(chain);
        if (hr != S_OK)
            return fail_hr("synthetic present cycle", hr);
        if (chain.present_entries != kMaxPresentRecursionDepth ||
            overlay.stats().present_calls != 1u)
            return fail("present hook cycle did not break at depth 8 with one render");
        const HRESULT again = call_present(chain);
        if (again != S_OK || overlay.stats().present_calls != 2u ||
            chain.present_entries != kMaxPresentRecursionDepth * 2u)
            return fail("present depth was not released after a broken hook cycle");
        overlay.uninstall();
    }

    std::printf("VISE DX12 present re-entrancy: classify, Present->Present1 once, "
                "and depth-8 cycle break passed\n");
    return 0;
}

int test_swapchain_edge_policy()
{
    using vise::core::Dx12ClientSizeKind;
    using vise::core::Dx12DeviceLossAction;
    using vise::core::classify_dx12_device_loss;
    using vise::core::classify_overlay_client_size;
    using vise::core::is_dxgi_device_lost;
    using vise::core::kOverlayMaxClientExtent;
    using vise::core::resolve_swapchain_buffer_count;
    using vise::core::should_retarget_output_window;

    if (resolve_swapchain_buffer_count(0u, 2u, 16u) != 2u ||
        resolve_swapchain_buffer_count(0u, 3u, 16u) != 3u)
        return fail("ResizeBuffers buffer count 0 must keep the current count");
    if (resolve_swapchain_buffer_count(3u, 2u, 16u) != 3u ||
        resolve_swapchain_buffer_count(2u, 3u, 16u) != 2u)
        return fail("frame-gen buffer count must follow 2 <-> 3+");
    if (resolve_swapchain_buffer_count(0u, 0u, 16u) != 0u ||
        resolve_swapchain_buffer_count(17u, 2u, 16u) != 0u ||
        resolve_swapchain_buffer_count(1u, 2u, 0u) != 0u)
        return fail("empty or over-cap buffer counts must be rejected");

    const auto minimized = classify_overlay_client_size(int64_t{0}, int64_t{1080});
    const auto negative = classify_overlay_client_size(int64_t{-4}, int64_t{16});
    const auto ok = classify_overlay_client_size(int64_t{1920}, int64_t{1080});
    const auto capped = classify_overlay_client_size(
        static_cast<int64_t>(kOverlayMaxClientExtent), int64_t{16});
    const auto huge = classify_overlay_client_size(
        static_cast<int64_t>(kOverlayMaxClientExtent) + 1, int64_t{16});
    const auto nan = classify_overlay_client_size(
        std::numeric_limits<double>::quiet_NaN(), 1080.0);
    const auto inf = classify_overlay_client_size(
        std::numeric_limits<double>::infinity(), 1080.0);
    if (minimized.kind != Dx12ClientSizeKind::minimized || minimized.width != 0u ||
        negative.kind != Dx12ClientSizeKind::minimized)
        return fail("0x0 / negative client rects must count as minimized");
    if (ok.kind != Dx12ClientSizeKind::usable || ok.width != 1920u || ok.height != 1080u ||
        capped.kind != Dx12ClientSizeKind::usable)
        return fail("in-range client rect was rejected");
    if (huge.kind != Dx12ClientSizeKind::bogus || nan.kind != Dx12ClientSizeKind::bogus ||
        inf.kind != Dx12ClientSizeKind::bogus)
        return fail("huge or non-finite client rects must be rejected");

    if (is_dxgi_device_lost(DXGI_ERROR_DEVICE_REMOVED) == false ||
        is_dxgi_device_lost(DXGI_ERROR_DEVICE_RESET) == false ||
        is_dxgi_device_lost(DXGI_ERROR_DEVICE_HUNG) == false ||
        is_dxgi_device_lost(S_OK) || is_dxgi_device_lost(E_FAIL))
        return fail("device-lost HRESULT classification mismatch");
    if (classify_dx12_device_loss(DXGI_ERROR_DEVICE_REMOVED, false, false) !=
            Dx12DeviceLossAction::teardown_once ||
        classify_dx12_device_loss(DXGI_ERROR_DEVICE_RESET, false, true) !=
            Dx12DeviceLossAction::teardown_once ||
        classify_dx12_device_loss(E_FAIL, false, false) != Dx12DeviceLossAction::none)
        return fail("first device-lost result must tear down once, other errors must not");
    if (classify_dx12_device_loss(S_OK, true, true) != Dx12DeviceLossAction::stay_down ||
        classify_dx12_device_loss(DXGI_ERROR_DEVICE_REMOVED, true, true) !=
            Dx12DeviceLossAction::stay_down)
        return fail("a removed device must stay quiet until the device identity changes");
    if (classify_dx12_device_loss(S_OK, true, false) != Dx12DeviceLossAction::allow_reinit)
        return fail("a new device after removal must be allowed to initialize");

    if (should_retarget_output_window(true, true, true) ||
        !should_retarget_output_window(true, true, false) ||
        !should_retarget_output_window(true, false, true) ||
        !should_retarget_output_window(false, false, false))
        return fail("output-window retarget policy mismatch");

    const auto near_eq = [](float a, float b, float eps = 1e-4f) {
        return std::fabs(a - b) <= eps;
    };

    // 1:1 native 16:9 needs no draw-data transform.
    const auto native_1080 = vise::core::compute_overlay_scale_transform(1920u, 1080u, 1920.0f, 1080.0f);
    if (!near_eq(native_1080.scale_x, 1.0f) || !near_eq(native_1080.scale_y, 1.0f) ||
        !near_eq(native_1080.font_scale, 1.0f) || native_1080.scale_draw_data)
        return fail("1:1 16:9 overlay transform should stay identity");

    // Matching 16:9 aspect ratio (4K backbuffer on 1080p client) scales uniformly 2x.
    const auto uniform_4k = vise::core::compute_overlay_scale_transform(3840u, 2160u, 1920.0f, 1080.0f);
    if (!near_eq(uniform_4k.scale_x, 2.0f) || !near_eq(uniform_4k.scale_y, 2.0f) ||
        !near_eq(uniform_4k.font_scale, 2.0f) || !uniform_4k.scale_draw_data)
        return fail("matching 16:9 4K->1080p transform should scale uniformly 2x");

    // Stretched ultrawide window (PR #363 repro: 3840x2160 backbuffer, 3734x1616 client).
    const auto stretched_uw = vise::core::compute_overlay_scale_transform(3840u, 2160u, 3734.0f, 1616.0f);
    const float expected_sx = 3840.0f / 3734.0f;
    const float expected_sy = 2160.0f / 1616.0f;
    if (!near_eq(stretched_uw.scale_x, expected_sx) ||
        !near_eq(stretched_uw.scale_y, expected_sy) ||
        !near_eq(stretched_uw.font_scale, expected_sx) ||
        !stretched_uw.scale_draw_data)
        return fail("stretched ultrawide transform must keep independent axis scales and min font scale");
    const float hud_y_frac = 0.986f;
    const float transformed_y_frac = (hud_y_frac * 1616.0f * stretched_uw.scale_y) / 2160.0f;
    const float clip_right = 3734.0f * stretched_uw.scale_x;
    const float clip_bottom = 1616.0f * stretched_uw.scale_y;
    if (!near_eq(transformed_y_frac, hud_y_frac) ||
        !near_eq(clip_right, 3840.0f, 1e-2f) || !near_eq(clip_bottom, 2160.0f, 1e-2f))
        return fail("stretched ultrawide HUD Y fraction or clip rect drifted off backbuffer");

    // 32:9 ultrawide where X is 1.0 and only Y differs (3840x2160 backbuffer, 3840x1080 client).
    const auto uw_32_9 = vise::core::compute_overlay_scale_transform(3840u, 2160u, 3840.0f, 1080.0f);
    if (!near_eq(uw_32_9.scale_x, 1.0f) || !near_eq(uw_32_9.scale_y, 2.0f) ||
        !near_eq(uw_32_9.font_scale, 1.0f) || !uw_32_9.scale_draw_data)
        return fail("32:9 window with unit X scale must still transform Y axis onto backbuffer");

    // Narrower/taller window (3840x2160 backbuffer, 1440x1616 client).
    const auto narrow = vise::core::compute_overlay_scale_transform(3840u, 2160u, 1440.0f, 1616.0f);
    if (!near_eq(narrow.scale_x, 3840.0f / 1440.0f) ||
        !near_eq(narrow.scale_y, 2160.0f / 1616.0f) ||
        !near_eq(narrow.font_scale, 2160.0f / 1616.0f) ||
        !narrow.scale_draw_data)
        return fail("narrow window must map X/Y independently and keep min scalar font scale");

    // Extreme ratios clamp font_scale to [0.25, 4.0] without clipping axis scales.
    const auto huge_up = vise::core::compute_overlay_scale_transform(3840u, 2160u, 640.0f, 360.0f);
    const auto tiny_down = vise::core::compute_overlay_scale_transform(320u, 180u, 3200.0f, 1800.0f);
    if (!near_eq(huge_up.scale_x, 6.0f) || !near_eq(huge_up.scale_y, 6.0f) ||
        !near_eq(huge_up.font_scale, 4.0f) || !huge_up.scale_draw_data ||
        !near_eq(tiny_down.scale_x, 0.1f) || !near_eq(tiny_down.scale_y, 0.1f) ||
        !near_eq(tiny_down.font_scale, 0.25f) || !tiny_down.scale_draw_data)
        return fail("font_scale clamp [0.25, 4.0] must not clip independent axis transforms");

    // Degenerate / non-finite dimensions fall back safely to identity.
    const auto zero_target = vise::core::compute_overlay_scale_transform(0u, 2160u, 1920.0f, 1080.0f);
    const auto nan_disp = vise::core::compute_overlay_scale_transform(
        3840u, 2160u, std::numeric_limits<float>::quiet_NaN(), 1080.0f);
    const auto inf_disp = vise::core::compute_overlay_scale_transform(
        3840u, 2160u, std::numeric_limits<float>::infinity(), 1080.0f);
    if (zero_target.scale_draw_data || nan_disp.scale_draw_data || inf_disp.scale_draw_data ||
        !near_eq(nan_disp.font_scale, 1.0f) || !near_eq(inf_disp.font_scale, 1.0f))
        return fail("degenerate or non-finite overlay transform inputs must stay identity");

    using vise::core::OverlayQueueSighting;
    using vise::core::OverlayQueueUpdate;
    using vise::core::classify_overlay_queue_sighting;
    using vise::core::classify_overlay_queue_update;
    using vise::core::overlay_command_list_is_reusable;
    using vise::core::overlay_required_fence_for_frame;
    using vise::core::overlay_canvas_upload_is_free;
    using vise::core::same_swap_chain_identity;

    const int direct = 0;
    const int compute = 2;
    if (classify_overlay_queue_sighting(compute, false) != OverlayQueueSighting::ignore ||
        classify_overlay_queue_sighting(compute, true) != OverlayQueueSighting::ignore)
        return fail("copy and compute queues must not be treated as the present queue");
    if (classify_overlay_queue_sighting(direct, false) != OverlayQueueSighting::provisional_direct)
        return fail("a direct ExecuteCommandLists queue is only provisional");
    if (classify_overlay_queue_sighting(direct, true) != OverlayQueueSighting::authoritative_present)
        return fail("ResizeBuffers1's present queue is authoritative");

    if (classify_overlay_queue_update(OverlayQueueSighting::provisional_direct, false, false) !=
        OverlayQueueUpdate::remember_provisional)
        return fail("the first direct queue is remembered until the present queue is known");
    if (classify_overlay_queue_update(OverlayQueueSighting::provisional_direct, true, false) !=
            OverlayQueueUpdate::keep ||
        classify_overlay_queue_update(OverlayQueueSighting::provisional_direct, false, true) !=
            OverlayQueueUpdate::keep)
        return fail("a later direct queue must not replace the latched present queue");
    if (classify_overlay_queue_update(OverlayQueueSighting::authoritative_present, false, false) !=
            OverlayQueueUpdate::adopt_authoritative ||
        classify_overlay_queue_update(OverlayQueueSighting::authoritative_present, true, false) !=
            OverlayQueueUpdate::adopt_authoritative)
        return fail("a new ResizeBuffers1 present queue must replace the provisional queue");
    if (classify_overlay_queue_update(OverlayQueueSighting::authoritative_present, true, true) !=
        OverlayQueueUpdate::keep)
        return fail("the same present queue is kept");

    if (!overlay_command_list_is_reusable(0u, 0u) || !overlay_command_list_is_reusable(4u, 4u) ||
        overlay_command_list_is_reusable(3u, 4u))
        return fail("the overlay command list must stay untouched while its fence is in flight");

    // Ordinary frames only gate on the selected ring slot's fence (even when a
    // newer submission on another slot is still in flight); backend-wide
    // transitions (RTV format rebind / font rebuild) must drain the latest
    // submitted fence first.
    if (overlay_required_fence_for_frame(0u, 5u, false) != 0u ||
        !overlay_command_list_is_reusable(4u, overlay_required_fence_for_frame(0u, 5u, false)) ||
        overlay_required_fence_for_frame(0u, 5u, true) != 5u ||
        overlay_command_list_is_reusable(4u, overlay_required_fence_for_frame(0u, 5u, true)) ||
        !overlay_command_list_is_reusable(5u, overlay_required_fence_for_frame(0u, 5u, true))) {
        return fail("overlay frame fence gating must keep per-slot reuse on normal frames "
                    "and require full GPU drain on backend transitions");
    }

    // (busy_until, completed, latest submitted): free when never used or when the GPU is past
    // the frame that copied from it, busy while that frame is in flight.
    if (!overlay_canvas_upload_is_free(0u, 0u, 0u) || !overlay_canvas_upload_is_free(5u, 5u, 5u) ||
        overlay_canvas_upload_is_free(5u, 4u, 5u) || overlay_canvas_upload_is_free(5u, 4u, 7u))
        return fail("a canvas upload buffer must stay busy until the GPU has passed its frame");
    // A frame that recorded a copy and was dropped before it reached the queue reserved fence
    // value 6 while 5 is the latest submitted one: that reservation holds nothing.
    if (!overlay_canvas_upload_is_free(6u, 5u, 5u) || !overlay_canvas_upload_is_free(6u, 3u, 5u))
        return fail("a canvas upload buffer reserved by a dropped frame must be free again");
    // Once another frame went out as 6, the same value counts as in flight until 6 completes.
    if (overlay_canvas_upload_is_free(6u, 5u, 6u) || !overlay_canvas_upload_is_free(6u, 6u, 6u))
        return fail("a canvas upload buffer must wait for a fence value that has been submitted since");

    int bound_marker = 0;
    int incoming_marker = 0;
    if (!same_swap_chain_identity(&bound_marker, &bound_marker, nullptr, nullptr) ||
        same_swap_chain_identity(nullptr, &incoming_marker, nullptr, nullptr) ||
        same_swap_chain_identity(&bound_marker, &incoming_marker, nullptr, nullptr) ||
        !same_swap_chain_identity(&bound_marker, &incoming_marker, &bound_marker, &bound_marker))
        return fail("swapchain identity must follow the pointer or the IUnknown identity");

    // Only clear per-slot fence watermarks on resize when wait_for_gpu() succeeded.
    using vise::core::should_clear_overlay_fences_after_wait;
    if (!should_clear_overlay_fences_after_wait(S_OK) ||
        should_clear_overlay_fences_after_wait(HRESULT_FROM_WIN32(ERROR_TIMEOUT)) ||
        should_clear_overlay_fences_after_wait(DXGI_ERROR_DEVICE_REMOVED)) {
        return fail("resize fence clearing must require a successful GPU wait");
    }

    // Concurrent dual-swapchain (Streamline DLSS-G / FSR3 FG / 4x MFG) must not
    // tear down and rebind while the bound swapchain is still active.
    using vise::core::OverlayInitQueueChoice;
    using vise::core::SwapChainRebindAction;
    using vise::core::choose_overlay_init_queue;
    using vise::core::classify_swapchain_rebind;
    using vise::core::kProvisionalCrossThreadWaitPresents;
    using vise::core::kSwapChainRebindConfirmCount;
    using vise::core::kSwapChainRebindQuietMs;
    using vise::core::swapchain_rebind_output_matches;

    if (classify_swapchain_rebind(true, 0u, 10u) != SwapChainRebindAction::ignore ||
        classify_swapchain_rebind(true, kSwapChainRebindQuietMs - 1u, kSwapChainRebindConfirmCount) !=
            SwapChainRebindAction::ignore ||
        classify_swapchain_rebind(true, kSwapChainRebindQuietMs, kSwapChainRebindConfirmCount - 1u) !=
            SwapChainRebindAction::ignore)
        return fail("concurrent secondary swapchain must be ignored while bound swapchain is active");
    if (classify_swapchain_rebind(true, kSwapChainRebindQuietMs, kSwapChainRebindConfirmCount) !=
            SwapChainRebindAction::rebind ||
        classify_swapchain_rebind(false, 0u, 1u) != SwapChainRebindAction::rebind)
        return fail("retired swapchain or destroyed bound HWND must rebind");

    // #718: Composition swapchains (OutputWindow == nullptr) must be eligible
    // rebind candidates when the bound game HWND is still alive, while a
    // different non-null HWND or a dead bound HWND for null output is rejected.
    if (!swapchain_rebind_output_matches(true, true, true) ||
        swapchain_rebind_output_matches(true, false, true) ||
        !swapchain_rebind_output_matches(false, false, true) ||
        swapchain_rebind_output_matches(false, false, false)) {
        return fail("swapchain rebind output-window match policy mismatch");
    }

    // #732/#733: ExecuteCommandLists picture submit lock must remain lock-free
    // when no dynamic picture upload is armed and for any non-matching queue.
    {
        int fake_queue_a = 0;
        int fake_queue_b = 0;
        vise::core::vise_picture_note_overlay_device(&fake_queue_a, &fake_queue_a);
        if (vise::core::picture_gpu_submit_lock_for(&fake_queue_a) ||
            vise::core::picture_gpu_submit_lock_for(&fake_queue_b) ||
            vise::core::picture_gpu_submit_lock_for(nullptr)) {
            return fail("picture_gpu_submit_lock_for must stay lock-free when no picture update is armed");
        }
        vise::core::vise_picture_note_overlay_device(nullptr, nullptr);
    }

    // Init queue selection: authoritative > same-thread > bounded cross-thread fallback.
    if (choose_overlay_init_queue(true, false, false, 0u) !=
            OverlayInitQueueChoice::use_authoritative ||
        choose_overlay_init_queue(true, true, true, 0u) !=
            OverlayInitQueueChoice::use_authoritative ||
        choose_overlay_init_queue(false, true, true, 0u) !=
            OverlayInitQueueChoice::use_same_thread ||
        choose_overlay_init_queue(false, false, false, 10u) != OverlayInitQueueChoice::wait ||
        choose_overlay_init_queue(false, false, true, kProvisionalCrossThreadWaitPresents - 1u) !=
            OverlayInitQueueChoice::wait ||
        choose_overlay_init_queue(false, false, true, kProvisionalCrossThreadWaitPresents) !=
            OverlayInitQueueChoice::use_cross_thread_fallback)
        return fail("overlay init queue policy mismatch");

    std::printf("VISE DX12 swapchain edge policy: buffer-count, device-lost, "
                "client clamp, aspect-ratio scale, present-queue, dual-swapchain rebind, "
                "and output-window retarget passed\n");
    return 0;
}

int test_game_atlas_upload_is_one_shot()
{
    using vise::core::Dx12ImGuiOverlay;
    using vise::core::kMaxLiveCanvases;
    Dx12ImGuiOverlay overlay;
    if (overlay.upload_game_atlas(nullptr, 2u, 2u))
        return fail("a null atlas must be rejected");
    if (overlay.upload_game_atlas(nullptr, 0u, 2u) || overlay.create_canvas(2048u, 32u) != 0u)
        return fail("a live canvas must still reject 2048");
    std::vector<uint8_t> pixels(4u * 4u, 0x11u);
    if (!overlay.upload_game_atlas(pixels.data(), 2u, 2u))
        return fail("a 2x2 atlas must be stored");
    pixels[0] = 0x22u;
    if (!overlay.upload_game_atlas(pixels.data(), 2u, 2u) || overlay.game_atlas_stores() != 1u)
        return fail("the same atlas size must not be copied again");
    std::vector<uint8_t> bigger(4u * 3u * 2u, 0x33u);
    if (!overlay.upload_game_atlas(bigger.data(), 3u, 2u) || overlay.game_atlas_stores() != 2u)
        return fail("a new atlas size must replace the stored picture");
    if (overlay.draw_game_atlas(0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f))
        return fail("draw_game_atlas must wait for a frame");
    if (overlay.draw_game_atlas(0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 0.0f, 1.2f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f))
        return fail("UV outside 0..1 must be rejected");
    for (std::size_t i = 0u; i < kMaxLiveCanvases; ++i) {
        if (overlay.create_canvas(8u, 8u) == 0u)
            return fail("the static atlas must not use a live canvas slot");
    }
    if (overlay.create_canvas(8u, 8u) != 0u)
        return fail("the live canvas cap must still hold");
    const auto bridge = vise::core::make_imgui_ui_draw_bridge();
    if (bridge.draw_game_atlas == nullptr ||
        bridge.size < offsetof(vise::core::ViseUiDrawBridge, draw_game_atlas) +
                          sizeof(bridge.draw_game_atlas))
        return fail("the UI bridge must publish draw_game_atlas");
    if (bridge.draw_game_atlas(nullptr, 0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                               1.0f, 1.0f, 1.0f, 1.0f) != 0)
        return fail("draw_game_atlas without an installed overlay must no-op");
    std::printf("VISE game atlas overlay upload: one-shot store, UV reject, canvas cap passed\n");
    return 0;
}

int test_game_backdrop_upload_and_api()
{
    using vise::core::Dx12ImGuiOverlay;
    using vise::core::kMaxLiveCanvases;
    Dx12ImGuiOverlay overlay;
    // Invalid dimensions or byte length must be rejected.
    std::vector<uint8_t> small_bc7(4u * 4u * 16u, 0xA5u);
    if (overlay.upload_game_backdrop_bc7(VISE_BACKDROP_SETTINGS, nullptr, small_bc7.size(), 16u, 16u))
        return fail("null BC7 backdrop buffer must be rejected");
    if (overlay.upload_game_backdrop_bc7(VISE_BACKDROP_SETTINGS, small_bc7.data(), small_bc7.size() - 1u, 16u, 16u))
        return fail("mismatched BC7 byte length must be rejected");
    if (overlay.upload_game_backdrop_bc7(VISE_BACKDROP_SETTINGS, small_bc7.data(), small_bc7.size(), 15u, 16u))
        return fail("non-block-aligned BC7 width must be rejected");
    if (!overlay.upload_game_backdrop_bc7(VISE_BACKDROP_SETTINGS, small_bc7.data(), small_bc7.size(), 16u, 16u))
        return fail("valid BC7 backdrop upload failed");
    // A plugin guessing the static backdrop's internal canvas ID must be rejected
    // by update_canvas before copying RGBA bytes into the smaller BC7 staging buffer.
    std::vector<uint8_t> bogus_rgba(16u * 16u * 4u, 0xCCu);
    if (overlay.update_canvas(1u, bogus_rgba.data(), bogus_rgba.size(), 16u * 4u))
        return fail("update_canvas must reject static BC7 backdrop canvas IDs");
    if (overlay.draw_game_backdrop(VISE_BACKDROP_SETTINGS, 0.0f, 0.0f, 320.0f, 180.0f, 1.0f, 1.0f, 1.0f, 1.0f))
        return fail("draw_game_backdrop must wait for an active ImGui frame");
    // Static backdrop must not consume a live plugin canvas slot.
    for (std::size_t i = 0u; i < kMaxLiveCanvases; ++i) {
        if (overlay.create_canvas(8u, 8u) == 0u)
            return fail("static backdrop must not consume a live canvas slot");
    }
    const auto api = vise::core::make_public_overlay_draw_api(&overlay);
    if (api.size < sizeof(vise_draw_api_v1) || api.draw_game_backdrop == nullptr)
        return fail("public draw API must expose ABI 1.11 draw_game_backdrop");
    if (api.draw_game_backdrop(api.ctx, VISE_BACKDROP_SETTINGS, 0.0f, 0.0f, 320.0f, 180.0f,
                               1.0f, 1.0f, 1.0f, 1.0f) != 0)
        return fail("draw_game_backdrop without an installed overlay must return 0");
    std::printf("VISE game backdrop overlay upload & ABI 1.11 API checks passed\n");
    return 0;
}

int test_warp_screenshot_capture_and_concurrency()
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    return 0;
#else
    HiddenWindow window;
    if (const int rc = window.create(); rc != 0)
        return rc;

    WarpDx12Fixture dx12;
    if (const int rc = dx12.initialize(window.hwnd); rc != 0)
        return rc;

    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    {
        D3D12_DESCRIPTOR_HEAP_DESC hdesc{};
        hdesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hdesc.NumDescriptors = 1u;
        hdesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        const HRESULT hr = dx12.device->CreateDescriptorHeap(&hdesc, IID_PPV_ARGS(&rtv_heap));
        if (FAILED(hr))
            return fail_hr("CreateDescriptorHeap (screenshot test RTV)", hr);
    }

    auto clear_backbuffer_quadrants = [&](uint32_t width, uint32_t height) -> HRESULT {
        HRESULT hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return hr;
        const UINT bb_idx = dx12.swap_chain->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> bb;
        hr = dx12.swap_chain->GetBuffer(bb_idx, IID_PPV_ARGS(&bb));
        if (FAILED(hr) || !bb)
            return FAILED(hr) ? hr : E_FAIL;

        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        dx12.device->CreateRenderTargetView(bb.Get(), nullptr, rtv);

        hr = dx12.allocator->Reset();
        if (FAILED(hr))
            return hr;
        hr = dx12.command_list->Reset(dx12.allocator.Get(), nullptr);
        if (FAILED(hr))
            return hr;

        D3D12_RESOURCE_BARRIER to_rtv{};
        to_rtv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_rtv.Transition.pResource = bb.Get();
        to_rtv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        to_rtv.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        to_rtv.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        dx12.command_list->ResourceBarrier(1u, &to_rtv);

        const LONG hw = static_cast<LONG>(width / 2u);
        const LONG hh = static_cast<LONG>(height / 2u);
        const LONG w = static_cast<LONG>(width);
        const LONG h = static_cast<LONG>(height);
        const float red[4]    = {1.0f, 0.0f, 0.0f, 1.0f};
        const float green[4]  = {0.0f, 1.0f, 0.0f, 1.0f};
        const float blue[4]   = {0.0f, 0.0f, 1.0f, 1.0f};
        const float yellow[4] = {1.0f, 1.0f, 0.0f, 1.0f};
        const D3D12_RECT tl{0, 0, hw, hh};
        const D3D12_RECT tr{hw, 0, w, hh};
        const D3D12_RECT bl{0, hh, hw, h};
        const D3D12_RECT br{hw, hh, w, h};
        dx12.command_list->ClearRenderTargetView(rtv, red, 1u, &tl);
        dx12.command_list->ClearRenderTargetView(rtv, green, 1u, &tr);
        dx12.command_list->ClearRenderTargetView(rtv, blue, 1u, &bl);
        dx12.command_list->ClearRenderTargetView(rtv, yellow, 1u, &br);

        D3D12_RESOURCE_BARRIER to_present{};
        to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_present.Transition.pResource = bb.Get();
        to_present.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        dx12.command_list->ResourceBarrier(1u, &to_present);

        hr = dx12.command_list->Close();
        if (FAILED(hr))
            return hr;
        ID3D12CommandList* lists[] = {dx12.command_list.Get()};
        dx12.command_queue->ExecuteCommandLists(1u, lists);
        return S_OK;
    };

    Dx12ImGuiOverlay overlay;
    HRESULT hr = overlay.install_for(dx12.swap_chain.Get(), dx12.command_queue.Get());
    if (FAILED(hr))
        return fail_hr("screenshot test install_for", hr);

    hr = dx12.submit_noop_list();
    if (FAILED(hr))
        return fail_hr("screenshot test submit_noop_list", hr);
    hr = clear_backbuffer_quadrants(kInitialWidth, kInitialHeight);
    if (FAILED(hr))
        return fail_hr("screenshot test initial clear", hr);
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("screenshot test lazy init Present", hr);
    if (!overlay.stats().imgui_initialized)
        return fail("screenshot test overlay did not lazily initialize");

    auto run_capture_with_presents = [&](auto&& fn, uint32_t cur_w, uint32_t cur_h)
        -> vise::core::Dx12ScreenshotResult {
        std::atomic<bool> done{false};
        vise::core::Dx12ScreenshotResult out{};
        std::thread worker([&]() {
            out = fn();
            done.store(true, std::memory_order_release);
        });
        for (int i = 0; i < 200 && !done.load(std::memory_order_acquire); ++i) {
            if (FAILED(clear_backbuffer_quadrants(cur_w, cur_h)))
                break;
            if (FAILED(dx12.swap_chain->Present(0u, 0u)))
                break;
            if (!done.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        worker.join();
        return out;
    };

    auto pixel_matches = [](const vise::core::Dx12ScreenshotResult& shot,
                            uint32_t x, uint32_t y,
                            uint8_t r, uint8_t g, uint8_t b) -> bool {
        if (!shot.ok || x >= shot.width || y >= shot.height)
            return false;
        const std::size_t off = (static_cast<std::size_t>(y) * shot.width + x) * 4u;
        if (off + 3u >= shot.rgba.size())
            return false;
        const auto near_u8 = [](uint8_t a, uint8_t c) noexcept {
            const uint8_t diff = a >= c ? static_cast<uint8_t>(a - c) : static_cast<uint8_t>(c - a);
            return diff <= 10u;
        };
        return near_u8(shot.rgba[off + 0u], r) &&
               near_u8(shot.rgba[off + 1u], g) &&
               near_u8(shot.rgba[off + 2u], b) &&
               shot.rgba[off + 3u] == 255u;
    };

    // 1. Cropped + scaled capture (top-left Red quadrant -> 64x36, then bottom-right Yellow).
    {
        const auto red_crop = run_capture_with_presents([&]() {
            return overlay.capture_backbuffer_scaled(
                2000u, true, 0.0f, 0.0f, 0.5f, 0.5f, 64u, 36u);
        }, kInitialWidth, kInitialHeight);
        if (!red_crop.ok || red_crop.width != 64u || red_crop.height != 36u ||
            red_crop.rgba.size() != 64u * 36u * 4u ||
            !pixel_matches(red_crop, 32u, 18u, 255u, 0u, 0u)) {
            return fail("WARP capture_backbuffer_scaled top-left red crop failed");
        }

        const auto yellow_crop = run_capture_with_presents([&]() {
            return overlay.capture_backbuffer_scaled(
                2000u, true, 0.5f, 0.5f, 1.0f, 1.0f, 64u, 36u);
        }, kInitialWidth, kInitialHeight);
        if (!yellow_crop.ok || yellow_crop.width != 64u || yellow_crop.height != 36u ||
            !pixel_matches(yellow_crop, 32u, 18u, 255u, 255u, 0u)) {
            return fail("WARP capture_backbuffer_scaled bottom-right yellow crop failed");
        }
    }

    // 2. NaN / non-finite crop coordinates must safely fall back to full [0, 1] frame.
    {
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        const auto nan_shot = run_capture_with_presents([&]() {
            return overlay.capture_backbuffer_scaled(
                2000u, true, qnan, -inf, inf, qnan, 128u, 72u);
        }, kInitialWidth, kInitialHeight);
        if (!nan_shot.ok || nan_shot.width != 128u || nan_shot.height != 72u ||
            nan_shot.rgba.size() != 128u * 72u * 4u ||
            !pixel_matches(nan_shot, 16u, 9u, 255u, 0u, 0u) ||
            !pixel_matches(nan_shot, 112u, 9u, 0u, 255u, 0u) ||
            !pixel_matches(nan_shot, 16u, 63u, 0u, 0u, 255u) ||
            !pixel_matches(nan_shot, 112u, 63u, 255u, 255u, 0u)) {
            return fail("WARP capture_backbuffer_scaled NaN/Inf crop fallback failed");
        }
    }

    // 3. Repeated persistent readback buffer reuse + growth reallocation (small crop -> 640x360 -> 800x450).
    {
        for (int i = 0; i < 3; ++i) {
            const auto small_crop = run_capture_with_presents([&]() {
                return overlay.capture_backbuffer_scaled(
                    2000u, true, 0.5f, 0.0f, 0.75f, 0.25f, 32u, 18u);
            }, kInitialWidth, kInitialHeight);
            if (!small_crop.ok || small_crop.width != 32u || small_crop.height != 18u ||
                !pixel_matches(small_crop, 16u, 9u, 0u, 255u, 0u)) {
                return fail("WARP persistent readback reuse (small crop) failed");
            }
        }

        const auto full_640 = run_capture_with_presents([&]() {
            return overlay.capture_backbuffer(2000u, true);
        }, kInitialWidth, kInitialHeight);
        if (!full_640.ok || full_640.width != kInitialWidth || full_640.height != kInitialHeight ||
            !pixel_matches(full_640, 80u, 45u, 255u, 0u, 0u) ||
            !pixel_matches(full_640, 560u, 315u, 255u, 255u, 0u)) {
            return fail("WARP persistent readback growth to 640x360 failed");
        }

        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("screenshot test wait_for_gpu before resize", hr);
        hr = dx12.swap_chain->ResizeBuffers(
            kBufferCount, kResizedWidth, kResizedHeight, DXGI_FORMAT_R8G8B8A8_UNORM, 0u);
        if (FAILED(hr))
            return fail_hr("screenshot test ResizeBuffers", hr);
        hr = clear_backbuffer_quadrants(kResizedWidth, kResizedHeight);
        if (FAILED(hr))
            return fail_hr("screenshot test clear after resize", hr);
        hr = dx12.swap_chain->Present(0u, 0u);
        if (FAILED(hr))
            return fail_hr("screenshot test Present after resize", hr);

        const auto full_800 = run_capture_with_presents([&]() {
            return overlay.capture_backbuffer(2000u, true);
        }, kResizedWidth, kResizedHeight);
        if (!full_800.ok || full_800.width != kResizedWidth || full_800.height != kResizedHeight ||
            !pixel_matches(full_800, 100u, 50u, 255u, 0u, 0u) ||
            !pixel_matches(full_800, 700u, 400u, 255u, 255u, 0u)) {
            return fail("WARP persistent readback growth to 800x450 after ResizeBuffers failed");
        }
        if (const int rc = verify_device_healthy(dx12.device.Get(), "screenshot readback reuse+grow");
            rc != 0) {
            return rc;
        }
    }

    // 4. Timeout sequence-mismatch protection: stale timed-out request #1 (64x36)
    // finishing on the GPU must NOT overwrite or satisfy newer request #2 (128x72).
    {
        ComPtr<ID3D12Fence> blocker_fence;
        hr = dx12.device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&blocker_fence));
        if (FAILED(hr))
            return fail_hr("CreateFence (screenshot seq blocker)", hr);
        struct BlockerGuard {
            ID3D12Fence* fence = nullptr;
            ~BlockerGuard() {
                if (fence != nullptr)
                    (void)fence->Signal(1u);
            }
        } blocker_guard{blocker_fence.Get()};

        hr = clear_backbuffer_quadrants(kResizedWidth, kResizedHeight);
        if (FAILED(hr))
            return fail_hr("screenshot seq test clear", hr);
        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("screenshot seq test wait_for_gpu", hr);
        hr = dx12.command_queue->Wait(blocker_fence.Get(), 1u);
        if (FAILED(hr))
            return fail_hr("screenshot seq test command_queue->Wait", hr);

        std::atomic<bool> req1_entered{false};
        std::atomic<bool> req2_entered{false};
        std::atomic<bool> req2_done{false};
        vise::core::Dx12ScreenshotResult res1{};
        vise::core::Dx12ScreenshotResult res2{};

        std::thread cap_thread([&]() {
            req1_entered.store(true, std::memory_order_release);
            res1 = overlay.capture_backbuffer_scaled(
                120u, true, 0.0f, 0.0f, 1.0f, 1.0f, 64u, 36u);
            req2_entered.store(true, std::memory_order_release);
            res2 = overlay.capture_backbuffer_scaled(
                2000u, true, 0.0f, 0.0f, 1.0f, 1.0f, 128u, 72u);
            req2_done.store(true, std::memory_order_release);
        });

        std::thread release_thread([&]() {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
            while (!req2_entered.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            // Allow request #2 to enqueue seq=2 before releasing stalled GPU work for seq=1.
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            (void)blocker_fence->Signal(1u);
        });

        const auto enter_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!req1_entered.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < enter_deadline) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));

        // Present #1 picks up seq=1, stalls on blocker_fence until seq=2 is queued,
        // then completes seq=1 and silently discards its stale 64x36 result.
        hr = dx12.swap_chain->Present(0u, 0u);
        if (FAILED(hr)) {
            (void)blocker_fence->Signal(1u);
            release_thread.join();
            cap_thread.join();
            return fail_hr("screenshot seq test Present #1", hr);
        }

        for (int i = 0; i < 200 && !req2_done.load(std::memory_order_acquire); ++i) {
            hr = clear_backbuffer_quadrants(kResizedWidth, kResizedHeight);
            if (FAILED(hr))
                break;
            hr = dx12.swap_chain->Present(0u, 0u);
            if (FAILED(hr))
                break;
            if (!req2_done.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        release_thread.join();
        cap_thread.join();
        blocker_guard.fence = nullptr;
        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("screenshot seq test post wait_for_gpu", hr);

        if (res1.ok)
            return fail("timed-out screenshot request #1 unexpectedly succeeded while GPU was stalled");
        if (!res2.ok || res2.width != 128u || res2.height != 72u ||
            res2.rgba.size() != 128u * 72u * 4u) {
            return fail("screenshot request #2 did not receive its own 128x72 frame (stale seq mismatch)");
        }
        if (const int rc = verify_device_healthy(dx12.device.Get(), "screenshot seq mismatch");
            rc != 0) {
            return rc;
        }
    }

    // 5. Concurrent ScopedActiveOverlayCapture + Dx12OverlayCaptureBarrier teardown &
    // cancel_pending_screenshots() wakeup: zero deadlock, prompt wakeup, zero UAF.
    {
        std::mutex barrier_mutex;
        std::condition_variable barrier_cv;
        Dx12ImGuiOverlay* published_overlay = nullptr;
        bool stopping = false;
        uint32_t in_flight = 0u;
        const vise::core::Dx12OverlayCaptureBarrier barrier{
            &barrier_mutex, &barrier_cv, &published_overlay, &stopping, &in_flight};
        barrier.publish(&overlay);

        constexpr uint32_t kWorkers = 4u;
        std::atomic<uint32_t> entered{0u};
        std::atomic<uint32_t> exited{0u};
        std::atomic<uint32_t> unexpected_ok{0u};
        std::vector<std::thread> workers;
        workers.reserve(kWorkers);
        for (uint32_t i = 0u; i < kWorkers; ++i) {
            workers.emplace_back([&]() {
                vise::core::ScopedActiveOverlayCapture guard(barrier);
                if (!guard)
                    return;
                entered.fetch_add(1u, std::memory_order_release);
                const auto shot = guard.get()->capture_backbuffer_scaled(
                    5000u, true, 0.0f, 0.0f, 1.0f, 1.0f, 64u, 36u);
                if (shot.ok)
                    unexpected_ok.fetch_add(1u, std::memory_order_relaxed);
                exited.fetch_add(1u, std::memory_order_release);
            });
        }

        const auto enter_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (entered.load(std::memory_order_acquire) < kWorkers &&
               std::chrono::steady_clock::now() < enter_deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        const auto teardown_start = std::chrono::steady_clock::now();
        barrier.begin_teardown_and_drain(overlay, "test teardown");
        const auto teardown_elapsed = std::chrono::steady_clock::now() - teardown_start;

        // Every in-flight capture must have returned BEFORE begin_teardown_and_drain() returned
        // (and before uninstall() / ~Dx12ImGuiOverlay() can execute).
        const uint32_t entered_now = entered.load(std::memory_order_acquire);
        const uint32_t exited_now = exited.load(std::memory_order_acquire);
        const bool barrier_clean = (published_overlay == nullptr) && stopping && (in_flight == 0u);

        // Late callers must be rejected immediately once stopping is set.
        vise::core::ScopedActiveOverlayCapture late_guard(barrier);
        const bool late_rejected = !late_guard;

        // Uninstall while threads are still unjoined proves zero UAF on overlay.
        overlay.uninstall();
        // Idempotent second drain after uninstall must not block.
        barrier.begin_teardown_and_drain(overlay, "idempotent second teardown");

        for (auto& t : workers)
            t.join();

        if (entered_now != kWorkers || exited_now != kWorkers)
            return fail("in-flight capture barrier returned while capture threads were still active");
        if (!barrier_clean || !late_rejected || unexpected_ok.load() != 0u)
            return fail("capture barrier teardown state or late-caller rejection mismatch");
        if (teardown_elapsed >= std::chrono::milliseconds(1500))
            return fail("cancel_pending_screenshots() did not promptly wake blocked capture threads");
        if (const int rc = verify_device_healthy(dx12.device.Get(), "screenshot teardown barrier");
            rc != 0) {
            return rc;
        }
    }

    std::printf("VISE DX12 WARP screenshot capture: crop/scale, NaN fallback, "
                "persistent readback reuse/growth, stale-seq rejection, and "
                "concurrent teardown barrier passed\n");
    return 0;
#endif
}

// A canvas keeps one upload buffer while the GPU keeps up. It gets another one only when a new
// picture arrives while every buffer it has is still read by a frame in flight.
int test_canvas_upload_buffers(Dx12ImGuiOverlay& overlay, WarpDx12Fixture& dx12, PluginTestState& state)
{
    constexpr uint32_t kRing = Dx12ImGuiOverlay::frame_ring_size;
    constexpr uint32_t kLayerWidth = 1707u;
    constexpr uint32_t kLayerHeight = 1067u;
    std::vector<uint32_t> layer(static_cast<std::size_t>(kLayerWidth) * kLayerHeight);
    uint32_t grey = 0u;
    // Every picture is one opaque grey, a new one each time.
    const auto update_layer = [&] {
        grey = (grey + 7u) & 0xFFu;
        std::fill(layer.begin(), layer.end(), 0xFF000000u | (grey * 0x010101u));
        return overlay.set_compat_layer(reinterpret_cast<const uint8_t*>(layer.data()),
                                        kLayerWidth, kLayerHeight, 0u);
    };
    const auto present_and_drain = [&] {
        const HRESULT hr = dx12.swap_chain->Present(0u, 0u);
        return FAILED(hr) ? hr : dx12.wait_for_gpu();
    };
    const auto fail_count = [&](const char* message) {
        const Dx12ImGuiStats s = overlay.stats();
        std::fprintf(stderr, "canvas uploads: buffers=%u frames=%llu last_hr=0x%08lX\n",
                     overlay.canvas_upload_buffer_count(),
                     static_cast<unsigned long long>(s.frames_rendered),
                     static_cast<unsigned long>(s.last_hr));
        return fail(message);
    };

    // Presents until the overlay has read one frame back, then compares one pixel of it.
    const auto expect_red = [&](uint32_t x, uint32_t y, uint32_t red, const char* what) {
        vise::core::Dx12ScreenshotResult shot{};
        std::atomic<bool> captured{false};
        std::thread reader([&] {
            shot = overlay.capture_backbuffer(5000u);
            captured.store(true);
        });
        HRESULT hr = S_OK;
        while (SUCCEEDED(hr) && !captured.load()) {
            hr = present_and_drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        reader.join();
        if (FAILED(hr))
            return fail_hr(what, hr);
        const std::size_t at = (static_cast<std::size_t>(y) * shot.width + x) * 4u;
        if (!shot.ok || x >= shot.width || y >= shot.height || shot.rgba.size() < at + 4u)
            return fail(shot.error.empty() ? "backbuffer readback failed" : shot.error.c_str());
        const int shown = shot.rgba[at];
        if (std::abs(shown - static_cast<int>(red)) > 1) {
            std::fprintf(stderr, "canvas uploads: %s: pixel is %d, expected %u\n", what, shown, red);
            return fail("an uploaded picture is not on screen");
        }
        return 0;
    };

    // The canvases of the first frames are destroyed by now, only the layer is left.
    HRESULT hr = present_and_drain();
    if (FAILED(hr))
        return fail_hr("Present (before canvas upload checks)", hr);
    if (overlay.canvas_upload_buffer_count() != 1u)
        return fail_count("the compat layer alone should hold one upload buffer");

    state.layer_draw_enabled = true;
    uint64_t frames_before = overlay.stats().frames_rendered;
    for (uint32_t i = 0u; i < 10u; ++i) {
        if (!update_layer())
            return fail("set_compat_layer failed for a drained frame");
        hr = present_and_drain();
        if (FAILED(hr))
            return fail_hr("Present (drained layer update)", hr);
        if (overlay.canvas_upload_buffer_count() != 1u)
            return fail_count("a finished upload buffer was not reused");
    }
    if (overlay.stats().frames_rendered != frames_before + 10u || FAILED(overlay.stats().last_hr) ||
        state.layer_draws != 10u)
        return fail_count("drained layer updates did not render ten frames");
    if (const int rc = verify_device_healthy(dx12.device.Get(), "drained layer updates"); rc != 0)
        return rc;

    // Hold the queue so that every submitted overlay frame stays in flight.
    {
        ComPtr<ID3D12Fence> blocker;
        hr = dx12.device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&blocker));
        if (FAILED(hr))
            return fail_hr("CreateFence (canvas upload blocker)", hr);
        struct ReleaseGuard {
            ID3D12Fence* fence;
            ~ReleaseGuard() { (void)fence->Signal(1u); }
        } release_blocker{blocker.Get()};
        hr = dx12.command_queue->Wait(blocker.Get(), 1u);
        if (FAILED(hr))
            return fail_hr("ID3D12CommandQueue::Wait (canvas upload blocker)", hr);

        frames_before = overlay.stats().frames_rendered;
        for (uint32_t i = 0u; i < kRing + 2u; ++i) {
            if (!update_layer())
                return fail("set_compat_layer failed for an overlapping frame");
            // More frames than DXGI queues: the overlay draws before DXGI refuses the Present.
            hr = dx12.swap_chain->Present(0u, DXGI_PRESENT_DO_NOT_WAIT);
            if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING)
                return fail_hr("Present (overlapping layer update)", hr);
            const uint32_t in_flight = i < kRing ? i + 1u : kRing;
            if (overlay.stats().frames_rendered != frames_before + in_flight)
                return fail_count("the frame ring did not bound the overlapping frames");
            if (overlay.canvas_upload_buffer_count() != in_flight)
                return fail_count("expected one upload buffer per overlapping layer update");
        }
    }
    hr = dx12.wait_for_gpu();
    if (FAILED(hr))
        return fail_hr("wait_for_gpu after overlapping layer updates", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "overlapping layer updates"); rc != 0)
        return rc;

    // The last two pictures came while the ring was full. The newest must reach the screen now.
    if (const int rc = expect_red(400u, 225u, grey, "newest layer picture after the overlap"); rc != 0)
        return rc;

    for (uint32_t i = 0u; i < 10u; ++i) {
        if (!update_layer())
            return fail("set_compat_layer failed after the GPU caught up");
        hr = present_and_drain();
        if (FAILED(hr))
            return fail_hr("Present (layer update after overlap)", hr);
        if (overlay.canvas_upload_buffer_count() != kRing)
            return fail_count("updates after the GPU caught up must reuse the existing buffers");
    }

    // A destroyed canvas gives its buffers back once the GPU has passed its last frame.
    const std::vector<uint8_t> pixels(32u * 32u * 4u, 0xCCu);
    const uint32_t canvas_id = overlay.create_canvas(32u, 32u);
    if (canvas_id == 0u || !overlay.update_canvas(canvas_id, pixels.data(), pixels.size()))
        return fail("could not create the canvas for the retire check");
    if (overlay.canvas_upload_buffer_count() != kRing)
        return fail_count("a canvas that was never drawn must not hold an upload buffer");
    state.upload_canvas_id = canvas_id;
    hr = present_and_drain();
    if (FAILED(hr))
        return fail_hr("Present (first draw of the retire canvas)", hr);
    if (state.upload_canvas_draws != 1u || overlay.canvas_upload_buffer_count() != kRing + 1u)
        return fail_count("the first draw of a canvas must add one upload buffer");
    state.upload_canvas_id = 0u;
    overlay.destroy_canvas(canvas_id);
    if (overlay.canvas_upload_buffer_count() != kRing + 1u)
        return fail_count("a destroyed canvas must keep its buffer until its retire fence completes");
    for (int i = 0; i < 2; ++i) { // the first frame signals the retire fence, the second one frees
        hr = present_and_drain();
        if (FAILED(hr))
            return fail_hr("Present (canvas retire)", hr);
    }
    if (overlay.canvas_upload_buffer_count() != kRing)
        return fail_count("a retired canvas did not release its upload buffer");

    // A canvas destroyed in the frame that first draws it still gets its upload.
    state.one_frame_canvas = true;
    if (const int rc = expect_red(8u, 8u, 0xFFu, "canvas that lived for one frame"); rc != 0)
        return rc;
    if (!state.one_frame_canvas || overlay.canvas_upload_buffer_count() != kRing + 1u)
        return fail_count("a canvas that lived for one frame should hold one upload buffer");
    state.one_frame_canvas = false;
    hr = present_and_drain();
    if (FAILED(hr))
        return fail_hr("Present (after the last one-frame canvas)", hr);
    if (overlay.canvas_upload_buffer_count() != kRing)
        return fail_count("a canvas that lived for one frame did not release its upload buffer");
    state.layer_draw_enabled = false;
    return verify_device_healthy(dx12.device.Get(), "canvas upload buffers");
}

int run()
{
#if !(defined(VISE_HAS_IMGUI_OVERLAY) && VISE_HAS_IMGUI_OVERLAY)
    return fail("VISE_HAS_IMGUI_OVERLAY is not enabled");
#else
    if (const int rc = test_game_atlas_upload_is_one_shot(); rc != 0)
        return rc;
    if (const int rc = test_game_backdrop_upload_and_api(); rc != 0)
        return rc;
    if (const int rc = test_present_reentrancy(); rc != 0)
        return rc;
    if (const int rc = test_swapchain_edge_policy(); rc != 0)
        return rc;
    if (const int rc = test_warp_screenshot_capture_and_concurrency(); rc != 0)
        return rc;

    const std::filesystem::path plugin_path(ui_fixture_path);
    if (!plugin_path.is_absolute() || !std::filesystem::is_regular_file(plugin_path))
        return fail("ui-fixture path is missing or not absolute");

    g_msg_counts = {};

    HiddenWindow window;
    if (const int rc = window.create(); rc != 0)
        return rc;

    WarpDx12Fixture dx12;
    if (const int rc = dx12.initialize(window.hwnd); rc != 0)
        return rc;

    PluginTestState state{};
    OfflineModule module(plugin_path);
    Core core(log_sink, &state, true);
    if (!core.overlay_enabled())
        return fail("overlay-enabled core did not report overlay capability");

    Core::Plugin session(core);
    const auto diag = vise::offline::start_offline_plugin(module, session);
    if (diag.error != PluginLoadError::none || diag.status != VISE_OK) {
        std::fprintf(stderr, "VISE DX12 ImGui overlay tests: plugin start failed: %s\n",
                     diag.message.c_str());
        return 1;
    }

    if (state.loaded_logs != 1u || core.ui_count() != 1u)
        return fail("expected 1 ui fixture load log and 1 UI registration");

    Dx12ImGuiOverlay overlay;
    if (overlay.installed() || overlay.visible())
        return fail("new Dx12ImGuiOverlay should start uninstalled and hidden");

    Dx12OverlayStatus initial_status{};
    initial_status.vise_version = "0.1.0";
    initial_status.matched_build = "1.0.2.1";
    initial_status.tick_count = 42u;
    initial_status.active_plugins = 1u;
    initial_status.verified_natives = 37u;
    overlay.set_status(initial_status);
    overlay.set_core(&core, observe_tab, &state);
    overlay.set_render_callback(&c_render_callback, &state);
    const auto asset_root = std::filesystem::temp_directory_path() /
                            L"vise-dx12-font-assets";
    {
        std::error_code ec;
        std::filesystem::remove_all(asset_root, ec);
        std::filesystem::create_directories(asset_root / "fonts", ec);
        if (ec)
            return fail("could not create the font asset root");
        std::filesystem::copy_file(
            std::filesystem::path(VISE_IMAGE_TEST_ROOT) / "vise-menu-preview.png",
            asset_root / "vise-menu-preview.png",
            std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
            return fail("could not stage the preview image");
        const wchar_t* font_candidates[] = {
            L"C:\\Windows\\Fonts\\segoeui.ttf",
            L"C:\\Windows\\Fonts\\arial.ttf",
        };
        for (const wchar_t* candidate : font_candidates) {
            if (!std::filesystem::is_regular_file(candidate, ec) || ec)
                continue;
            std::filesystem::copy_file(candidate, asset_root / "fonts" / "custom.ttf",
                                       std::filesystem::copy_options::overwrite_existing, ec);
            if (ec)
                break;
            std::ofstream note(asset_root / "fonts" / "note.txt", std::ios::binary | std::ios::trunc);
            note << "not a font";
            state.font_available = !!note;
            break;
        }
    }
    overlay.set_asset_root(asset_root);
    // Non-ASCII file name: path bytes arrive as UTF-8 and must resolve as such.
    const std::filesystem::path utf8_asset =
        asset_root / std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(kUtf8Image)));
    {
        std::error_code ec;
        std::filesystem::copy_file(asset_root / "vise-menu-preview.png", utf8_asset,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
            return fail("could not stage the UTF-8 image fixture");
    }
    static_assert(Dx12ImGuiOverlay::srv_heap_capacity >= 1024u);
    const std::filesystem::path abs_image_path = asset_root / "vise-menu-preview.png";
    overlay.set_render_fn([&state, &overlay, abs_image_path]() {
        ++state.cpp_render_callbacks;
        ImGui::Separator();
        ImGui::Text("C++ callback frame #%u", state.cpp_render_callbacks);
        (void)ImGui::Button("Test Action");
        if (!state.image_drawn)
            state.image_drawn = overlay.draw_image_texture("vise-menu-preview.png", 0.0f, 0.0f,
                                                           32.0f, 32.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        if (state.image_drawn && !state.utf8_image_drawn)
            state.utf8_image_drawn = overlay.draw_image_texture(kUtf8Image, 0.0f, 32.0f,
                                                                32.0f, 32.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        if (state.image_drawn && !state.abs_image_drawn) {
            state.abs_image_drawn = overlay.draw_image_file(abs_image_path, 0.0f, 64.0f,
                                                            48.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            state.abs_image_rel_rejected = !overlay.draw_image_file(
                std::filesystem::path("vise-menu-preview.png"), 0.0f, 64.0f,
                48.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        if (state.font_available) {
            if (state.font_id == 0u)
                state.font_id = overlay.load_font("fonts/custom.ttf", 18.0f);
            if (state.font_id_big == 0u)
                state.font_id_big = overlay.load_font("fonts/custom.ttf", 36.0f);
            state.font_deduped = overlay.load_font("fonts/custom.ttf", 18.0f) == state.font_id &&
                                 state.font_id != 0u;
            state.font_reject_dot = overlay.load_font("../custom.ttf", 18.0f) == 0u;
            state.font_reject_txt = overlay.load_font("fonts/note.txt", 18.0f) == 0u;
            const int pushed = overlay.push_font(state.font_id);
            if (state.cpp_render_callbacks == 1u)
                state.font_push_frame1 = pushed;
            else if (state.cpp_render_callbacks == 2u)
                state.font_push_frame2 = pushed;
            if (pushed != 0)
                overlay.pop_font();
            float w = 0.0f;
            float h = 0.0f;
            float w_big = 0.0f;
            float h_big = 0.0f;
            overlay.measure_text("Ag", state.font_id, &w, &h);
            overlay.measure_text("Ag", state.font_id_big, &w_big, &h_big);
            if (state.cpp_render_callbacks == 2u) {
                state.font_w = w;
                state.font_h = h;
                state.font_w_big = w_big;
                state.font_h_big = h_big;
            }
            overlay.draw_text_ex(8.0f, 80.0f, "Font", 1.0f, 1.0f, 1.0f, 1.0f, state.font_id);
            state.font_drew = true;
        }
        // Live RGBA8 canvas + clip rect + rect outline + viewport_size smoke test
        float vw = 0.0f;
        float vh = 0.0f;
        overlay.get_viewport_size(&vw, &vh);
        if (state.cpp_render_callbacks == 1u) {
            // ViceHook's full RGBA picture exceeds the live canvas cap and
            // its unaligned row width requires a padded DX12 upload pitch.
            const std::vector<uint8_t> layer(1707u * 1067u * 4u, 0x80u);
            state.compat_layer_drew =
                !overlay.set_compat_layer(layer.data(), 1707u, 1067u, 1707u * 4u - 1u) &&
                overlay.set_compat_layer(layer.data(), 1707u, 1067u, 1707u * 4u) &&
                overlay.draw_compat_layer(0, 0, vw, vh);
            state.viewport_w_frame1 = vw;
            state.viewport_h_frame1 = vh;
            state.canvas_bounds_rejected =
                overlay.create_canvas(0u, 32u) == 0u &&
                overlay.create_canvas(2048u, 32u) == 0u;
            state.canvas_id = overlay.create_canvas(32u, 32u);
            std::vector<uint8_t> pixels(32u * 32u * 4u, 0xCCu);
            state.canvas_updated = state.canvas_id != 0u &&
                overlay.update_canvas(state.canvas_id, pixels.data(), pixels.size(), 0u);
            overlay.push_clip_rect(10.0f, 10.0f, 120.0f, 120.0f);
            overlay.draw_rect_outline(10.0f, 10.0f, 120.0f, 120.0f, 1.0f, 0.2f, 0.6f, 1.0f, 6.0f, 2.0f);
            state.canvas_drew_frame1 =
                overlay.draw_canvas(state.canvas_id, 16.0f, 16.0f, 64.0f, 64.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            overlay.pop_clip_rect();
        } else if (state.cpp_render_callbacks == 2u) {
            state.viewport_w_frame2 = vw;
            state.viewport_h_frame2 = vh;
            std::vector<uint8_t> pixels(32u * 32u * 4u, 0x55u);
            (void)overlay.update_canvas(state.canvas_id, pixels.data(), pixels.size(), 32u * 4u);
            state.canvas_drew_frame2 =
                overlay.draw_canvas(state.canvas_id, 20.0f, 20.0f, 80.0f, 80.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        } else if (state.cpp_render_callbacks == 3u && state.canvas_id != 0u) {
            overlay.destroy_canvas(state.canvas_id);
            state.canvas_destroyed =
                !overlay.draw_canvas(state.canvas_id, 20.0f, 20.0f, 80.0f, 80.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            state.canvas_id = 0u;
        }
        if (state.layer_draw_enabled && overlay.draw_compat_layer(0.0f, 0.0f, vw, vh))
            ++state.layer_draws;
        if (state.upload_canvas_id != 0u &&
            overlay.draw_canvas(state.upload_canvas_id, 0.0f, 0.0f, 16.0f, 16.0f, 1.0f, 1.0f, 1.0f, 1.0f))
            ++state.upload_canvas_draws;
        if (state.one_frame_canvas) {
            // Created, drawn and destroyed before the frame uploads anything.
            const std::vector<uint8_t> white(16u * 16u * 4u, 0xFFu);
            const uint32_t id = overlay.create_canvas(16u, 16u);
            state.one_frame_canvas =
                overlay.update_canvas(id, white.data(), white.size()) &&
                overlay.draw_canvas(id, 0.0f, 0.0f, 16.0f, 16.0f, 1.0f, 1.0f, 1.0f, 1.0f);
            overlay.destroy_canvas(id);
        }
        const vise_draw_api_v1 draw = vise::core::make_public_overlay_draw_api(&overlay);
        state.px_api_present = draw.size >= sizeof(vise_draw_api_v1) && draw.draw_text_px != nullptr &&
                               draw.measure_text_px != nullptr;
        if (state.px_api_present && state.cpp_render_callbacks <= 2u) {
            const unsigned frame = state.cpp_render_callbacks - 1u;
            draw.measure_text_px(draw.ctx, vise::view("Settings"), 20.0f, VISE_TEXT_WEIGHT_REGULAR,
                                 &state.px_regular_w[frame], &state.px_regular_h[frame]);
            draw.measure_text_px(draw.ctx, vise::view("Settings"), 20.0f, VISE_TEXT_WEIGHT_SEMIBOLD,
                                 &state.px_semibold_w[frame], nullptr);
            draw.measure_text_px(draw.ctx, vise::view("Settings"), -4.0f, VISE_TEXT_WEIGHT_REGULAR,
                                 &state.px_bad_size_w, nullptr);
            float bad_weight_w = 0.0f;
            draw.measure_text_px(draw.ctx, vise::view("Settings"), 20.0f, 99, &bad_weight_w, nullptr);
            state.px_bad_weight_w = bad_weight_w - state.px_regular_w[frame];
            draw.draw_text_px(draw.ctx, 8.0f, 120.0f, vise::view("Settings"), 20.0f,
                              VISE_TEXT_WEIGHT_SEMIBOLD, 1.0f, 1.0f, 1.0f, 1.0f, VISE_TEXT_ALIGN_LEFT);
        }
        state.abi110_api_present =
            draw.size >= sizeof(vise_draw_api_v1) && draw.draw_rect_gradient != nullptr &&
            draw.push_clip_rect != nullptr && draw.pop_clip_rect != nullptr &&
            draw.create_canvas != nullptr && draw.update_canvas != nullptr &&
            draw.draw_canvas != nullptr && draw.destroy_canvas != nullptr;
        if (state.abi110_api_present && state.cpp_render_callbacks == 1u) {
            const auto saved_clip = overlay.clip_depth();
            // Case 1: accepted -> rejected -> pop keeps accepted outer clip.
            draw.push_clip_rect(draw.ctx, 0.0f, 0.0f, 320.0f, 200.0f);
            draw.push_clip_rect(draw.ctx, 0.0f, 0.0f, 10.0f, -5.0f);
            draw.pop_clip_rect(draw.ctx);
            const auto after_rejected = overlay.clip_depth();
            // Case 2: rejected -> accepted -> pop removes the newer accepted clip, not the rejection.
            draw.push_clip_rect(draw.ctx, 0.0f, 0.0f, 10.0f, -5.0f);
            draw.push_clip_rect(draw.ctx, 0.0f, 0.0f, 100.0f, 100.0f);
            draw.pop_clip_rect(draw.ctx);
            const auto after_reverse = overlay.clip_depth();
            draw.draw_rect_gradient(draw.ctx, 8.0f, 8.0f, 120.0f, 24.0f,
                                    1.0f, 1.0f, 1.0f, 1.0f,
                                    0.7f, 0.7f, 0.8f, 0.4f,
                                    VISE_GRADIENT_HORIZONTAL);
            draw.draw_rect_gradient(draw.ctx, 8.0f, 36.0f, 120.0f, 40.0f,
                                    0.3f, 0.14f, 0.34f, 1.0f,
                                    0.14f, 0.08f, 0.20f, 1.0f,
                                    VISE_GRADIENT_VERTICAL);
            // Non-positive bounds and overflowing far corners must be safely ignored.
            draw.draw_rect_gradient(draw.ctx, 0.0f, 0.0f, 0.0f, -10.0f,
                                    1.0f, 1.0f, 1.0f, 1.0f,
                                    0.0f, 0.0f, 0.0f, 0.0f,
                                    VISE_GRADIENT_HORIZONTAL);
            draw.draw_rect_gradient(draw.ctx, 3.0e38f, 0.0f, 1.0e38f, 10.0f,
                                    1.0f, 1.0f, 1.0f, 1.0f,
                                    0.0f, 0.0f, 0.0f, 0.0f,
                                    VISE_GRADIENT_HORIZONTAL);
            // Leave outer clip + earlier rejection pushed and verify restore_clip_depth unwinds cleanly.
            overlay.restore_clip_depth(saved_clip);
            const auto after_restore = overlay.clip_depth();
            state.abi110_clip_isolated =
                (after_rejected.pushed == saved_clip.pushed + 1 &&
                 after_rejected.stack_depth == saved_clip.stack_depth + 1u &&
                 after_reverse.pushed == saved_clip.pushed + 1 &&
                 after_reverse.stack_depth == saved_clip.stack_depth + 2u &&
                 after_restore.pushed == saved_clip.pushed &&
                 after_restore.stack_depth == saved_clip.stack_depth);

            const uint32_t cid = draw.create_canvas(draw.ctx, 8u, 8u);
            std::vector<uint8_t> rgba(8u * 8u * 4u, 0xFFu);
            const int32_t upd = draw.update_canvas(draw.ctx, cid, rgba.data(), rgba.size(), 8u * 4u);
            const int32_t drew = draw.draw_canvas(draw.ctx, cid, 16.0f, 84.0f, 24.0f, 24.0f,
                                                  1.0f, 1.0f, 1.0f, 1.0f);
            state.abi110_canvas_ok = (cid != 0u && upd == 1 && drew == 1);
            // Keep canvas alive until frame 2 so frame 1 submits its uploaded SRV draw.
            state.abi110_canvas_id = cid;
        } else if (state.abi110_api_present && state.cpp_render_callbacks == 2u &&
                   state.abi110_canvas_id != 0u) {
            draw.destroy_canvas(draw.ctx, state.abi110_canvas_id);
            state.abi110_canvas_destroyed =
                (draw.draw_canvas(draw.ctx, state.abi110_canvas_id, 16.0f, 84.0f, 24.0f, 24.0f,
                                  1.0f, 1.0f, 1.0f, 1.0f) == 0);
            state.abi110_canvas_id = 0u;
        }
    });

    // Install via probe_dx12_vtables auto-discovery (does not receive swap_chain
    // or command_queue directly).
    HRESULT hr = overlay.install(/*prefer_warp=*/true);
    if (FAILED(hr))
        return fail_hr("Dx12ImGuiOverlay::install(true)", hr);
    if (!overlay.installed())
        return fail("overlay reported not installed after install()");
    {
        // While the external HUD stands in for an idle overlay, new canvases stay the overlay's,
        // so they still draw when it presents again.
        using namespace vise::core;
        ExternalHudBuffer& hud = external_hud_buffer();
        const ExternalHudMode mode = hud.mode();
        hud.set_mode(ExternalHudMode::external_active);
        const ViseUiDrawBridge bridge = make_imgui_ui_draw_bridge();
        const uint32_t id = bridge.create_canvas(bridge.ctx, 8u, 8u);
        const bool external = external_hud_has_canvas(id);
        bridge.destroy_canvas(bridge.ctx, id);
        hud.set_mode(mode);
        if (id == 0u || external)
            return fail("an installed overlay must own the canvases made while it is idle");
    }
    if (overlay.stats().imgui_initialized)
        return fail("ImGui should not initialize before Present + ExecuteCommandLists");

    hr = dx12.swap_chain->Present(0u, DXGI_PRESENT_TEST);
    if (FAILED(hr) || overlay.stats().present_calls != 0u)
        return fail("test-only Present entered the renderer");

    // Present before any ExecuteCommandLists: must NOT initialize ImGui yet.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (before ExecuteCommandLists)", hr);
    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.present_calls != 1u || s.imgui_initialized || s.frames_rendered != 0u)
            return fail("overlay initialized prematurely before command queue observation");
        if (s.presents_serviced != 0u)
            return fail("a Present that still waits for the command queue counted as serviced");
    }

    // Submit a command list on the WARP direct queue so ExecuteCommandLists hook
    // observes the ID3D12CommandQueue*.
    hr = dx12.submit_noop_list();
    if (FAILED(hr))
        return fail_hr("submit_noop_list", hr);
    if (overlay.stats().execute_lists_calls == 0u)
        return fail("ExecuteCommandLists hook did not observe command queue submission");

    // First Present after command queue observation (still hidden): lazily
    // initializes ImGui Win32 + DX12 + WndProc subclass, renders 0 overlay frames.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (lazy init while hidden)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "lazy init"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (!s.imgui_initialized || !s.wndproc_hooked || s.visible ||
            s.frames_rendered != 0u || s.width != kInitialWidth ||
            s.height != kInitialHeight || s.buffer_count != kBufferCount ||
            FAILED(s.last_hr)) {
            return fail("unexpected stats after lazy ImGui initialization");
        }
        if (s.presents_serviced != 1u)
            return fail("a Present with nothing to draw did not count as serviced");
        if (overlay.window() != window.hwnd)
            return fail("overlay captured unexpected HWND");
    }

    // While hidden, regular keys must pass straight through to the game WndProc.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, 'A', 0);
    if (g_msg_counts.keydown_a != 1u)
        return fail("WM_KEYDOWN('A') did not pass through while overlay was hidden");

    // A modal HUD page must receive wheel and Back even with ImGui windows hidden.
    int wheel_delta = 0;
    int key_calls = 0;
    overlay.set_key_fn([&](uint32_t, bool, uint32_t) { ++key_calls; }, {},
        [&](uint32_t vk, bool pressed, int delta) {
            wheel_delta += delta;
            return delta != 0 || (pressed && vk == VK_ESCAPE);
        });
    const auto wheel_result = SendMessageW(window.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, -120), 0);
    const auto back_result = SendMessageW(window.hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    overlay.set_key_fn({});
    if (wheel_result != 1 || back_result != 1 || wheel_delta != -120 || key_calls != 0)
        return fail("HUD wheel or Escape escaped the input filter");

    // Idle HUD consumer regression test (#385): when a plugin registers a HUD
    // callback (e.g. vi-emotes-pose) that draws zero vertices while closed,
    // Present must leave the backbuffer and command queue untouched (0 frames
    // submitted) and still render immediately once the HUD draws geometry.
    {
        std::atomic<uint32_t> hud_calls{0u};
        std::atomic<bool> hud_draw_rect{false};
        overlay.set_hud_fn([&]() {
            hud_calls.fetch_add(1u, std::memory_order_relaxed);
            if (hud_draw_rect.load(std::memory_order_acquire)) {
                const vise_draw_api_v1 draw = vise::core::make_public_overlay_draw_api(&overlay);
                draw.draw_rect(draw.ctx, 12.0f, 12.0f, 40.0f, 20.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f);
            }
        });
        const uint64_t serviced_before_idle = overlay.stats().presents_serviced;
        for (int i = 0; i < 3; ++i) {
            hr = dx12.swap_chain->Present(0u, 0u);
            if (FAILED(hr))
                return fail_hr("Present (idle HUD no-op frame)", hr);
        }
        if (const int rc = verify_device_healthy(dx12.device.Get(), "idle HUD no-op"); rc != 0)
            return rc;
        if (hud_calls.load() != 3u || overlay.stats().frames_rendered != 0u)
            return fail("idle HUD callback with zero vertices should not submit GPU overlay work");
        // #701: the external HUD reads this count to tell an idle hook from one that never presents.
        if (overlay.stats().presents_serviced != serviced_before_idle + 3u)
            return fail("idle HUD presents did not count as serviced");

        hud_draw_rect.store(true, std::memory_order_release);
        hr = dx12.swap_chain->Present(0u, 0u);
        if (FAILED(hr))
            return fail_hr("Present (active HUD rect frame)", hr);
        if (const int rc = verify_device_healthy(dx12.device.Get(), "active HUD rect"); rc != 0)
            return rc;
        if (overlay.stats().frames_rendered != 1u)
            return fail("active HUD rect should submit an overlay frame");
        if (overlay.stats().presents_serviced != serviced_before_idle + 4u)
            return fail("a drawn HUD frame did not count as a serviced present");

        overlay.set_hud_fn({});
        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("wait_for_gpu after HUD test", hr);
    }

    // #574: presents on a swap chain the overlay is not bound to reach the hook,
    // but they must not count as serviced.
    {
        HiddenWindow other_window;
        other_window.instance = window.instance;
        other_window.hwnd = CreateWindowExW(
            0u, kWindowClassName, L"VISE DX12 foreign swap chain", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, static_cast<int>(kInitialWidth),
            static_cast<int>(kInitialHeight), nullptr, nullptr, window.instance, nullptr);
        if (other_window.hwnd == nullptr)
            return fail_win32("CreateWindowExW (foreign swap chain)", GetLastError());

        DXGI_SWAP_CHAIN_DESC1 desc{};
        hr = dx12.swap_chain->GetDesc1(&desc);
        if (FAILED(hr))
            return fail_hr("GetDesc1 (foreign swap chain)", hr);
        ComPtr<IDXGISwapChain1> other_chain;
        hr = dx12.factory->CreateSwapChainForHwnd(
            dx12.command_queue.Get(), other_window.hwnd, &desc, nullptr, nullptr, &other_chain);
        if (FAILED(hr))
            return fail_hr("CreateSwapChainForHwnd (foreign swap chain)", hr);

        const Dx12ImGuiStats before = overlay.stats();
        hr = other_chain->Present(0u, 0u);
        if (FAILED(hr))
            return fail_hr("Present (foreign swap chain)", hr);
        const Dx12ImGuiStats after = overlay.stats();
        if (after.present_calls != before.present_calls + 1u)
            return fail("the Present hook did not see the foreign swap chain");
        if (after.presents_serviced != before.presents_serviced ||
            after.frames_rendered != before.frames_rendered)
            return fail("a Present on a foreign swap chain counted as serviced");

        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("wait_for_gpu after foreign swap chain", hr);
    }

    // #701: the watch behind the external HUD reads that count. A healthy hook
    // with nothing to draw must keep the HUD, however long it stays idle.
    {
        const Dx12ImGuiStats before = overlay.stats();
        vise::core::ExternalHudPresentWatch watch;
        vise::core::ExternalHudMode mode = vise::core::ExternalHudMode::dx12_active;
        for (uint32_t poll = 0u; poll < vise::core::kExternalHudIdlePolls + 10u; ++poll) {
            hr = dx12.swap_chain->Present(0u, 0u);
            if (FAILED(hr))
                return fail_hr("Present (idle hook under the external HUD watch)", hr);
            mode = watch.sample(mode, overlay.stats().presents_serviced);
            if (mode != vise::core::ExternalHudMode::dx12_active)
                return fail("an idle hook that services every present lost the HUD to the external overlay");
        }
        if (overlay.stats().frames_rendered != before.frames_rendered)
            return fail("the idle hook drew a frame during the external HUD watch test");
    }

    // A window without a client area cannot be drawn into. A present on it is
    // not serviced, so a hook that can never draw still hands the HUD over.
    {
        RECT placed{};
        if (!GetWindowRect(window.hwnd, &placed))
            return fail_win32("GetWindowRect (empty client)", GetLastError());
        const LONG_PTR style = GetWindowLongPtrW(window.hwnd, GWL_STYLE);
        const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
        (void)SetWindowLongPtrW(window.hwnd, GWL_STYLE, static_cast<LONG_PTR>(WS_POPUP));
        if (!SetWindowPos(window.hwnd, nullptr, placed.left, placed.top, 0, 0, flags))
            return fail_win32("SetWindowPos (empty client)", GetLastError());
        RECT client{};
        if (!GetClientRect(window.hwnd, &client) || client.right > client.left || client.bottom > client.top)
            return fail("the test window kept a client area");

        const Dx12ImGuiStats before = overlay.stats();
        hr = dx12.swap_chain->Present(0u, 0u);
        if (FAILED(hr))
            return fail_hr("Present (empty client)", hr);
        const Dx12ImGuiStats empty = overlay.stats();

        (void)SetWindowLongPtrW(window.hwnd, GWL_STYLE, style);
        if (!SetWindowPos(window.hwnd, nullptr, placed.left, placed.top, placed.right - placed.left,
                          placed.bottom - placed.top, flags))
            return fail_win32("SetWindowPos (client restored)", GetLastError());
        hr = dx12.swap_chain->Present(0u, 0u);
        if (FAILED(hr))
            return fail_hr("Present (client restored)", hr);

        if (empty.present_calls != before.present_calls + 1u)
            return fail("the Present hook did not see the present on the empty window");
        if (empty.presents_serviced != before.presents_serviced)
            return fail("a Present on a window without a client area counted as serviced");
        if (overlay.stats().presents_serviced != before.presents_serviced + 1u)
            return fail("a Present did not count as serviced once the client area was back");

        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("wait_for_gpu after empty client", hr);
    }

    // Press VK_INSERT to show overlay; verify it toggles visible and is consumed.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, VK_INSERT, 0);
    if (!overlay.visible() || g_msg_counts.keydown_insert != 0u)
        return fail("VK_INSERT did not toggle overlay visible or leaked to original WndProc");

    // Repeated VK_INSERT (auto-repeat bit 30 set) must NOT toggle visibility.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, VK_INSERT, static_cast<LPARAM>(1) << 30);
    if (!overlay.visible())
        return fail("auto-repeated VK_INSERT unexpectedly toggled visibility");

    // Frame 1 (visible, pre-resize).
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (visible frame 1)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "frame 1"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.frames_rendered != 2u || FAILED(s.last_hr) ||
            state.c_render_callbacks != 1u || state.cpp_render_callbacks != 1u ||
            state.observed_offline_ui != 1u || state.frame_logs != 1u || !state.image_drawn ||
            !state.utf8_image_drawn || !state.abs_image_drawn || !state.abs_image_rel_rejected) {
            std::fprintf(stderr,
                         "frame1: frames=%llu last_hr=0x%08lX c=%u cpp=%u offline=%u logs=%u image=%d utf8=%d\n",
                         static_cast<unsigned long long>(s.frames_rendered),
                         static_cast<unsigned long>(s.last_hr),
                         state.c_render_callbacks, state.cpp_render_callbacks,
                         state.observed_offline_ui, state.frame_logs,
                         state.image_drawn ? 1 : 0, state.utf8_image_drawn ? 1 : 0);
            return fail("unexpected counts after visible ImGui frame 1 or draw_image failed");
        }
        if (state.font_available &&
            (state.font_id == 0u || !state.font_deduped || !state.font_reject_dot ||
             !state.font_reject_txt || state.font_push_frame1 != 0)) {
            std::fprintf(stderr,
                         "font frame1: id=%u big=%u dedupe=%d dot=%d txt=%d push=%d\n",
                         state.font_id, state.font_id_big, state.font_deduped ? 1 : 0,
                         state.font_reject_dot ? 1 : 0, state.font_reject_txt ? 1 : 0,
                         state.font_push_frame1);
            return fail("custom font load, dedupe, or rejection failed on frame 1");
        }
        if (!state.compat_layer_drew)
            return fail("ViceHook full viewport layer upload or draw failed");
        if (!state.canvas_bounds_rejected || state.canvas_id == 0u || !state.canvas_updated ||
            !state.canvas_drew_frame1 ||
            state.viewport_w_frame1 != static_cast<float>(kInitialWidth) ||
            state.viewport_h_frame1 != static_cast<float>(kInitialHeight)) {
            return fail("live canvas creation/update/draw or viewport_size failed on frame 1");
        }
        // The compat layer, the live canvas and the ABI 1.10 canvas were drawn for the first time.
        const uint32_t upload_buffers = overlay.canvas_upload_buffer_count();
        if (!state.abi110_canvas_ok || upload_buffers != 3u) {
            std::fprintf(stderr, "frame1: %u upload buffers for 3 drawn canvases\n", upload_buffers);
            return fail("a first canvas draw must allocate exactly one upload buffer per canvas");
        }
    }
    {
        std::error_code ec;
        std::filesystem::remove(utf8_asset, ec);
    }

    // ResizeBuffers (640x360 -> 800x450): detour releases per-buffer RTVs first.
    hr = dx12.wait_for_gpu();
    if (FAILED(hr))
        return fail_hr("wait_for_gpu before ResizeBuffers", hr);

    hr = dx12.swap_chain->ResizeBuffers(
        kBufferCount, kResizedWidth, kResizedHeight, DXGI_FORMAT_R8G8B8A8_UNORM, 0u);
    if (FAILED(hr))
        return fail_hr("IDXGISwapChain3::ResizeBuffers (hooked)", hr);
    if (overlay.stats().resize_count != 1u)
        return fail("ResizeBuffers detour did not record resize");

    // Frame 2 (visible, post-resize): lazily recreates RTVs and renders at 800x450.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (visible frame 2 post-resize)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "frame 2 post-resize"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.frames_rendered != 3u || s.width != kResizedWidth ||
            s.height != kResizedHeight || s.buffer_count != kBufferCount ||
            FAILED(s.last_hr) ||
            state.c_render_callbacks != 2u || state.cpp_render_callbacks != 2u ||
            state.observed_offline_ui != 2u || state.frame_logs != 2u) {
            return fail("unexpected counts or dimensions after post-resize ImGui frame 2");
        }
        if (state.font_available &&
            (state.font_push_frame2 != 1 || state.font_w <= 0.0f || state.font_h <= 0.0f ||
             state.font_w_big <= state.font_w || state.font_h_big <= state.font_h ||
             !state.font_drew)) {
            std::fprintf(stderr,
                         "font frame2: push=%d w=%f h=%f wbig=%f hbig=%f drew=%d\n",
                         state.font_push_frame2, state.font_w, state.font_h,
                         state.font_w_big, state.font_h_big, state.font_drew ? 1 : 0);
            return fail("custom font was not ready on frame 2");
        }
        std::error_code font_ec;
        wchar_t win_dir[MAX_PATH]{};
        const UINT win_len = GetWindowsDirectoryW(win_dir, MAX_PATH);
        const bool semibold_on_disk =
            win_len > 0u && win_len < MAX_PATH &&
            std::filesystem::is_regular_file(std::filesystem::path(win_dir) / L"Fonts" / L"seguisb.ttf", font_ec);
        if (!state.px_api_present || state.px_regular_w[0] <= 0.0f ||
            state.px_regular_h[0] != 20.0f || state.px_regular_h[1] != 20.0f ||
            state.px_bad_size_w != 0.0f || state.px_bad_weight_w != 0.0f ||
            (semibold_on_disk ? (state.px_semibold_w[0] <= state.px_regular_w[0] ||
                                 state.px_semibold_w[1] <= state.px_regular_w[1])
                              : (state.px_semibold_w[0] != state.px_regular_w[0] ||
                                 state.px_semibold_w[1] != state.px_regular_w[1]))) {
            std::fprintf(stderr,
                         "text px: api=%d regular=%f,%f h=%f,%f semibold=%f,%f bad_size=%f bad_weight=%f disk=%d\n",
                         state.px_api_present ? 1 : 0, state.px_regular_w[0], state.px_regular_w[1],
                         state.px_regular_h[0], state.px_regular_h[1], state.px_semibold_w[0],
                         state.px_semibold_w[1], state.px_bad_size_w, state.px_bad_weight_w,
                         semibold_on_disk ? 1 : 0);
            return fail("draw_text_px / measure_text_px sizes or weights are wrong");
        }
        if (!state.abi110_api_present || !state.abi110_canvas_ok || !state.abi110_canvas_destroyed ||
            !state.abi110_clip_isolated) {
            return fail("ABI 1.10 draw_rect_gradient / clip / canvas public draw API failed");
        }
        if (!state.canvas_drew_frame2 ||
            state.viewport_w_frame2 != static_cast<float>(kInitialWidth) ||
            state.viewport_h_frame2 != static_cast<float>(kInitialHeight)) {
            return fail("live canvas or viewport_size failed on post-resize frame 2");
        }
    }

    // Press VK_F2 to hide overlay; verify Present while hidden does not render.
    (void)SendMessageW(window.hwnd, WM_KEYDOWN, VK_F2, 0);
    if (overlay.visible() || g_msg_counts.keydown_f2 != 0u)
        return fail("VK_F2 did not hide overlay or leaked to original WndProc");

    const uint64_t serviced_before_hidden = overlay.stats().presents_serviced;
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (hidden between frames 2 and 3)", hr);
    if (overlay.stats().frames_rendered != 3u || state.c_render_callbacks != 2u)
        return fail("overlay rendered while hidden after VK_F2");
    if (overlay.stats().presents_serviced != serviced_before_hidden + 1u)
        return fail("a Present while hidden did not count as serviced");

    // Disabling Insert toggle lets VK_INSERT pass straight through without toggling visibility.
    {
        auto no_insert_cfg = overlay.config();
        no_insert_cfg.enable_insert_toggle = false;
        overlay.set_config(no_insert_cfg);
        const uint32_t before_insert = g_msg_counts.keydown_insert;
        (void)SendMessageW(window.hwnd, WM_KEYDOWN, VK_INSERT, 0);
        if (overlay.visible() || g_msg_counts.keydown_insert != before_insert + 1u)
            return fail("VK_INSERT was unexpectedly swallowed or toggled visibility when disabled");
        no_insert_cfg.enable_insert_toggle = true;
        overlay.set_config(no_insert_cfg);
    }

    // A busy allocator skips overlay work. Make frame 3 deterministic.
    hr = dx12.wait_for_gpu();
    if (FAILED(hr))
        return fail_hr("wait_for_gpu before frame 3", hr);

    // Toggle visible again and render Frame 3.
    overlay.toggle_visible();
    if (!overlay.visible())
        return fail("toggle_visible() failed to show overlay");

    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (visible frame 3)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "frame 3"); rc != 0)
        return rc;

    {
        const Dx12ImGuiStats s = overlay.stats();
        if (s.frames_rendered != 4u || FAILED(s.last_hr) ||
            state.c_render_callbacks != 3u || state.cpp_render_callbacks != 3u ||
            state.observed_offline_ui != 3u || state.frame_logs != 3u ||
            !state.canvas_destroyed) {
            return fail("unexpected counts or canvas destroy state after visible ImGui frame 3");
        }
    }

    // Outside an active ImGui frame, image draws must be rejected cleanly
    // rather than recording texture uploads onto a closed command list.
    if (overlay.draw_image_texture("vise-menu-preview.png", 0.0f, 0.0f, 32.0f, 32.0f,
                                   1.0f, 1.0f, 1.0f, 1.0f))
        return fail("draw_image_texture succeeded outside an active ImGui frame");

    // Regression test for frame-gen / overlapping-Present UI flicker:
    // Stall the WARP direct queue behind an unsignaled fence so submitted
    // overlay command lists remain in flight on the GPU, then issue back-to-back
    // Presents. Per-slot command lists across the 8-slot ring must keep
    // rendering without skipping frames while earlier slots are in flight.
    {
        ComPtr<ID3D12Fence> blocker_fence;
        hr = dx12.device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&blocker_fence));
        if (FAILED(hr))
            return fail_hr("CreateFence (overlap blocker)", hr);
        struct BlockerReleaseGuard {
            ID3D12Fence* fence = nullptr;
            UINT64 release_value = 0u;
            ~BlockerReleaseGuard()
            {
                if (fence != nullptr)
                    (void)fence->Signal(release_value);
            }
        } release_blocker{blocker_fence.Get(), 2u};

        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("wait_for_gpu before overlapping-present regression test", hr);

        hr = dx12.command_queue->Wait(blocker_fence.Get(), 1u);
        if (FAILED(hr))
            return fail_hr("ID3D12CommandQueue::Wait (overlap blocker)", hr);

        const uint64_t frames_before_overlap = overlay.stats().frames_rendered;
        // Issue kBufferCount back-to-back Presents while the queue is stalled
        // behind blocker_fence=1. A single shared command list gated by one
        // global fence would skip the second Present and cause HUD flicker.
        for (UINT i = 0u; i < kBufferCount; ++i) {
            hr = dx12.swap_chain->Present(0u, 0u);
            if (FAILED(hr))
                return fail_hr("Present (overlapping in-flight frame)", hr);
        }
        const Dx12ImGuiStats overlap_stats = overlay.stats();
        if (overlap_stats.frames_rendered != frames_before_overlap + kBufferCount ||
            FAILED(overlap_stats.last_hr)) {
            return fail("overlapping Presents while a prior overlay draw is in flight "
                        "skipped frames (UI flicker regression)");
        }

        hr = blocker_fence->Signal(1u);
        if (FAILED(hr))
            return fail_hr("ID3D12Fence::Signal (overlap blocker release)", hr);
        hr = dx12.wait_for_gpu();
        if (FAILED(hr))
            return fail_hr("wait_for_gpu after overlapping-present regression test", hr);
        if (const int rc = verify_device_healthy(dx12.device.Get(), "overlapping presents"); rc != 0)
            return rc;

        // Pending custom font rebuilds must still drain all in-flight overlay
        // submissions instead of letting per-slot draws starve rebuild_custom_fonts().
        if (state.font_available) {
            hr = dx12.command_queue->Wait(blocker_fence.Get(), 2u);
            if (FAILED(hr))
                return fail_hr("ID3D12CommandQueue::Wait (font drain blocker)", hr);

            const uint64_t frames_before_font = overlay.stats().frames_rendered;
            hr = dx12.swap_chain->Present(0u, 0u);
            if (FAILED(hr))
                return fail_hr("Present (in-flight before pending font rebuild)", hr);
            if (overlay.stats().frames_rendered != frames_before_font + 1u)
                return fail("expected in-flight frame before font rebuild to render");

            const uint32_t drain_font_id = overlay.load_font("fonts/custom.ttf", 22.0f);
            if (drain_font_id == 0u)
                return fail("load_font failed during font-drain regression test");

            // While the prior submission is still blocked on the GPU, the next
            // Present must skip submitting new work so the GPU can drain.
            const uint64_t serviced_before_drain = overlay.stats().presents_serviced;
            hr = dx12.swap_chain->Present(0u, 0u);
            if (FAILED(hr))
                return fail_hr("Present (skipped while draining for font rebuild)", hr);
            if (overlay.stats().frames_rendered != frames_before_font + 1u) {
                return fail("overlay submitted a new frame while draining GPU for a pending "
                            "font rebuild");
            }
            if (overlay.stats().presents_serviced != serviced_before_drain)
                return fail("a Present that skipped a wanted draw counted as serviced");

            hr = blocker_fence->Signal(2u);
            release_blocker.fence = nullptr;
            if (FAILED(hr))
                return fail_hr("ID3D12Fence::Signal (font drain release)", hr);
            hr = dx12.wait_for_gpu();
            if (FAILED(hr))
                return fail_hr("wait_for_gpu after font drain release", hr);

            // Once drained, the next Present must rebuild the font atlas and resume rendering.
            hr = dx12.swap_chain->Present(0u, 0u);
            if (FAILED(hr))
                return fail_hr("Present (resumed after font rebuild drain)", hr);
            if (overlay.stats().frames_rendered != frames_before_font + 2u ||
                overlay.custom_font(drain_font_id) == nullptr) {
                return fail("font rebuild did not complete once in-flight overlay frames drained");
            }
            if (const int rc = verify_device_healthy(dx12.device.Get(), "font rebuild drain"); rc != 0)
                return rc;
        } else {
            hr = blocker_fence->Signal(2u);
            release_blocker.fence = nullptr;
            if (FAILED(hr))
                return fail_hr("ID3D12Fence::Signal (blocker cleanup)", hr);
        }
    }

    if (const int rc = test_canvas_upload_buffers(overlay, dx12, state); rc != 0)
        return rc;

    const uint32_t c_callbacks_before_uninstall = state.c_render_callbacks;
    const uint32_t cpp_callbacks_before_uninstall = state.cpp_render_callbacks;

    // A key callback still running on another thread when the overlay tears
    // down: uninstall must wait for it before the renderer goes. A WM_NCDESTROY
    // unhook from inside the detour must not wait for its own call.
    std::atomic<bool> key_entered{false};
    std::atomic<bool> key_finished{false};
    overlay.set_key_fn([&](uint32_t vk, bool, uint32_t) {
        if (vk != 'K')
            return;
        key_entered.store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        key_finished.store(true);
    });
    const auto hooked_proc = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window.hwnd, GWLP_WNDPROC));
    std::thread key_thread([&] {
        (void)CallWindowProcW(hooked_proc, window.hwnd, WM_KEYDOWN, 'K', 0);
    });
    const auto entry_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!key_entered.load() && std::chrono::steady_clock::now() < entry_deadline)
        std::this_thread::yield();
    const uint64_t serviced_with_window = overlay.stats().presents_serviced;
    const auto nested_start = std::chrono::steady_clock::now();
    (void)SendMessageW(window.hwnd, WM_NCDESTROY, kFakeNcDestroy, 0);
    const auto nested_wait = std::chrono::steady_clock::now() - nested_start;

    // The output window is gone and the hook is still installed. It cannot draw any more, so
    // its earlier presents stop counting and the watch hands the HUD over.
    const Dx12ImGuiStats window_gone = overlay.stats();
    vise::core::ExternalHudPresentWatch gone_watch;
    vise::core::ExternalHudMode gone_mode =
        gone_watch.sample(vise::core::ExternalHudMode::dx12_active, serviced_with_window);
    for (uint32_t poll = 0u; poll <= vise::core::kExternalHudIdlePolls; ++poll)
        gone_mode = gone_watch.sample(gone_mode, overlay.stats().presents_serviced);

    // Clean teardown + idempotent second uninstall.
    overlay.uninstall();
    const bool key_drained = key_finished.load();
    key_thread.join();
    overlay.uninstall();
    overlay.set_key_fn({});
    if (!key_entered.load())
        return fail("key callback never ran on the WndProc test thread");
    if (nested_wait >= std::chrono::milliseconds(250))
        return fail("WM_NCDESTROY unhook inside the detour waited on its own call");
    if (!key_drained)
        return fail("uninstall() returned while a WndProc call was still in flight");
    if (serviced_with_window == 0u)
        return fail("no present was serviced before the output window went away");
    if (window_gone.wndproc_hooked || window_gone.presents_serviced != 0u)
        return fail("a hook without an output window still reported serviced presents");
    if (gone_mode != vise::core::ExternalHudMode::external_active)
        return fail("the watch kept the HUD on a hook whose output window was destroyed");

    if (overlay.installed() || overlay.stats().imgui_initialized || overlay.stats().wndproc_hooked)
        return fail("overlay did not fully tear down after uninstall()");
    if (overlay.canvas_upload_buffer_count() != 0u)
        return fail("uninstall() left canvas upload buffers behind");

    const LONG_PTR restored_proc = GetWindowLongPtrW(window.hwnd, GWLP_WNDPROC);
    if (restored_proc != reinterpret_cast<LONG_PTR>(&test_window_proc))
        return fail("original HWND WndProc was not restored on uninstall()");

    // Verify post-uninstall Present runs cleanly without invoking overlay.
    hr = dx12.swap_chain->Present(0u, 0u);
    if (FAILED(hr))
        return fail_hr("Present (post-uninstall)", hr);
    if (const int rc = verify_device_healthy(dx12.device.Get(), "post-uninstall"); rc != 0)
        return rc;
    if (state.c_render_callbacks != c_callbacks_before_uninstall ||
        state.cpp_render_callbacks != cpp_callbacks_before_uninstall)
        return fail("overlay callbacks ran after uninstall()");

    session.stop();
    if (state.shutdown_logs != 1u || core.ui_count() != 0u)
        return fail("unexpected plugin shutdown state");

    {
        std::error_code ec;
        std::filesystem::remove_all(asset_root, ec);
    }
    std::printf("VISE DX12 ImGui overlay tests (WARP): vtable discovery + ExecuteCommandLists queue capture, "
                "lazy ImGui init, VK_INSERT/VK_F2 WndProc toggle, ResizeBuffers (640x360 -> 800x450), "
                "3 rendered ImGui frames, and clean teardown passed\n");
    return 0;
#endif
}

} // namespace

int main()
{
    try {
        return run();
    } catch (const std::exception& error) {
        return fail(error.what());
    }
}
