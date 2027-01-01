#include "preset_preview_store.hpp"

#include "preview_cache.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

namespace vise_menu::art {
namespace {

constexpr std::size_t kMaxHotFrames = 32u;

std::string hex8_upper(std::uint32_t v) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%08X", static_cast<unsigned>(v));
    return std::string(buf);
}

bool parse_hex8_prefix(std::string_view s, std::uint32_t& out) noexcept {
    if (s.size() != 8u) {
        return false;
    }
    std::uint32_t acc = 0u;
    for (char c : s) {
        acc <<= 4u;
        if (c >= '0' && c <= '9') {
            acc |= static_cast<std::uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            acc |= static_cast<std::uint32_t>(10 + (c - 'a'));
        } else if (c >= 'A' && c <= 'F') {
            acc |= static_cast<std::uint32_t>(10 + (c - 'A'));
        } else {
            return false;
        }
    }
    out = acc;
    return out != 0u;
}

std::filesystem::path default_store_directory() {
#ifdef _WIN32
    HMODULE mod = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&default_store_directory),
            &mod) &&
        mod != nullptr) {
        wchar_t buf[4096]{};
        const DWORD n = GetModuleFileNameW(mod, buf, static_cast<DWORD>(std::size(buf)));
        if (n > 0u && n < std::size(buf)) {
            std::filesystem::path mod_path(buf);
            return mod_path.parent_path() / L"vise-menu-previews";
        }
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec) / "plugins" / "vise-menu-previews";
}

// Pure C++20 24-bit uncompressed BMP encode/decode fallback (zero external deps).
bool write_bmp24(const std::filesystem::path& path,
                 int width,
                 int height,
                 const std::uint32_t* rgba) {
    if (!rgba || width <= 0 || height <= 0) {
        return false;
    }
    const std::uint32_t row_bytes = static_cast<std::uint32_t>(width) * 3u;
    const std::uint32_t row_stride = (row_bytes + 3u) & ~3u;
    const std::uint32_t pixel_bytes = row_stride * static_cast<std::uint32_t>(height);
    const std::uint32_t file_size = 54u + pixel_bytes;

    std::uint8_t header[54]{};
    header[0] = 'B';
    header[1] = 'M';
    auto put32 = [&](std::size_t off, std::uint32_t v) {
        header[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
        header[off + 1] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
        header[off + 2] = static_cast<std::uint8_t>((v >> 16u) & 0xFFu);
        header[off + 3] = static_cast<std::uint8_t>((v >> 24u) & 0xFFu);
    };
    auto put16 = [&](std::size_t off, std::uint16_t v) {
        header[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
        header[off + 1] = static_cast<std::uint8_t>((v >> 8u) & 0xFFu);
    };
    put32(2, file_size);
    put32(10, 54u);
    put32(14, 40u);
    put32(18, static_cast<std::uint32_t>(width));
    put32(22, static_cast<std::uint32_t>(height));
    put16(26, 1u);
    put16(28, 24u);
    put32(34, pixel_bytes);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    std::vector<std::uint8_t> row(row_stride, 0u);
    for (int y = height - 1; y >= 0; --y) {
        const std::uint32_t* src = rgba + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x) {
            const std::uint32_t px = src[x];
            row[static_cast<std::size_t>(x) * 3u + 0u] = static_cast<std::uint8_t>((px >> 16u) & 0xFFu); // B
            row[static_cast<std::size_t>(x) * 3u + 1u] = static_cast<std::uint8_t>((px >> 8u) & 0xFFu);  // G
            row[static_cast<std::size_t>(x) * 3u + 2u] = static_cast<std::uint8_t>(px & 0xFFu);          // R
        }
        out.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row_stride));
    }
    out.flush();
    return out.good();
}

bool read_bmp24(const std::filesystem::path& path,
                int expected_w,
                int expected_h,
                std::vector<std::uint32_t>& out_rgba) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::uint8_t header[54]{};
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (in.gcount() != static_cast<std::streamsize>(sizeof(header))) {
        return false;
    }
    if (header[0] != 'B' || header[1] != 'M') {
        return false;
    }
    auto get32 = [&](std::size_t off) -> std::uint32_t {
        return static_cast<std::uint32_t>(header[off]) |
               (static_cast<std::uint32_t>(header[off + 1]) << 8u) |
               (static_cast<std::uint32_t>(header[off + 2]) << 16u) |
               (static_cast<std::uint32_t>(header[off + 3]) << 24u);
    };
    auto get16 = [&](std::size_t off) -> std::uint16_t {
        return static_cast<std::uint16_t>(header[off]) |
               static_cast<std::uint16_t>(static_cast<std::uint16_t>(header[off + 1]) << 8u);
    };
    const std::uint32_t data_off = get32(10);
    const std::int32_t w = static_cast<std::int32_t>(get32(18));
    const std::int32_t h_raw = static_cast<std::int32_t>(get32(22));
    const bool top_down = (h_raw < 0);
    const std::int32_t h = top_down ? -h_raw : h_raw;
    const std::uint16_t bpp = get16(28);
    const std::uint32_t comp = get32(30);
    if (w != expected_w || h != expected_h || bpp != 24u || comp != 0u || data_off < 54u) {
        return false;
    }
    in.seekg(static_cast<std::streamoff>(data_off), std::ios::beg);
    if (!in) {
        return false;
    }
    const std::uint32_t row_stride = ((static_cast<std::uint32_t>(w) * 3u) + 3u) & ~3u;
    std::vector<std::uint8_t> row(row_stride);
    out_rgba.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int i = 0; i < h; ++i) {
        in.read(reinterpret_cast<char*>(row.data()), static_cast<std::streamsize>(row_stride));
        if (in.gcount() != static_cast<std::streamsize>(row_stride)) {
            out_rgba.clear();
            return false;
        }
        const int y = top_down ? i : (h - 1 - i);
        std::uint32_t* dst = out_rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const std::uint32_t b = row[static_cast<std::size_t>(x) * 3u + 0u];
            const std::uint32_t g = row[static_cast<std::size_t>(x) * 3u + 1u];
            const std::uint32_t r = row[static_cast<std::size_t>(x) * 3u + 2u];
            dst[x] = 0xFF000000u | (b << 16u) | (g << 8u) | r;
        }
    }
    return true;
}

#ifdef _WIN32
// Inline GUID constants keep windowscodecs.lib / ole32.lib completely out of
// vise-menu.asi's static import table.
constexpr GUID kClsidWicImagingFactory = {
    0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
constexpr GUID kIidWicImagingFactory = {
    0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
constexpr GUID kGuidContainerFormatJpeg = {
    0x19e4a5aa, 0x5662, 0x4fc5, {0xa0, 0xc0, 0x17, 0x58, 0x02, 0x8e, 0x10, 0x57}};
constexpr GUID kGuidWicPixelFormat32bppRGBA = {
    0xf5c7ad2d, 0x6a8d, 0x43dd, {0xa7, 0xa8, 0xa2, 0x99, 0x35, 0x26, 0x1a, 0xe9}};
constexpr GUID kGuidWicPixelFormat24bppBGR = {
    0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0c}};

struct DynamicOle32 {
    using CoInitExFn = HRESULT(WINAPI*)(LPVOID, DWORD);
    using CoUninitFn = void(WINAPI*)();
    using CoCreateInstFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);

    HMODULE mod = nullptr;
    CoInitExFn co_init_ex = nullptr;
    CoUninitFn co_uninit = nullptr;
    CoCreateInstFn co_create = nullptr;

    bool ready() const noexcept {
        return co_init_ex != nullptr && co_uninit != nullptr && co_create != nullptr;
    }

    static const DynamicOle32& get() noexcept {
        static const DynamicOle32 inst = []() {
            DynamicOle32 d{};
            d.mod = LoadLibraryW(L"ole32.dll");
            if (d.mod != nullptr) {
                d.co_init_ex = reinterpret_cast<CoInitExFn>(GetProcAddress(d.mod, "CoInitializeEx"));
                d.co_uninit = reinterpret_cast<CoUninitFn>(GetProcAddress(d.mod, "CoUninitialize"));
                d.co_create = reinterpret_cast<CoCreateInstFn>(GetProcAddress(d.mod, "CoCreateInstance"));
            }
            return d;
        }();
        return inst;
    }
};
#endif

thread_local ScopedWicSession* tls_wic_session = nullptr;
} // namespace

struct WicSessionAccess {
    static ScopedWicSession* current() noexcept {
        return tls_wic_session;
    }

#ifdef _WIN32
    static IWICImagingFactory* get_or_create_factory(ScopedWicSession& session) noexcept {
        if (session.factory_ != nullptr) {
            return static_cast<IWICImagingFactory*>(session.factory_);
        }
        const auto& ole = DynamicOle32::get();
        if (!ole.ready()) {
            return nullptr;
        }
        IWICImagingFactory* raw = nullptr;
        if (SUCCEEDED(ole.co_create(
                kClsidWicImagingFactory, nullptr, CLSCTX_INPROC_SERVER, kIidWicImagingFactory,
                reinterpret_cast<void**>(&raw))) &&
            raw != nullptr) {
            session.factory_ = raw;
        }
        return static_cast<IWICImagingFactory*>(session.factory_);
    }
#endif
};

ScopedWicSession::ScopedWicSession() noexcept
    : prev_(tls_wic_session) {
    tls_wic_session = this;
#ifdef _WIN32
    const auto& ole = DynamicOle32::get();
    if (!ole.ready()) {
        return;
    }
    const HRESULT hr = ole.co_init_ex(nullptr, COINIT_MULTITHREADED);
    com_initialized_ = (hr == S_OK || hr == S_FALSE);
    if (com_initialized_ || hr == RPC_E_CHANGED_MODE) {
        IWICImagingFactory* raw = nullptr;
        if (SUCCEEDED(ole.co_create(
                kClsidWicImagingFactory, nullptr, CLSCTX_INPROC_SERVER, kIidWicImagingFactory,
                reinterpret_cast<void**>(&raw))) &&
            raw != nullptr) {
            factory_ = raw;
        }
    }
#endif
}

ScopedWicSession::~ScopedWicSession() noexcept {
#ifdef _WIN32
    if (factory_ != nullptr) {
        static_cast<IWICImagingFactory*>(factory_)->Release();
        factory_ = nullptr;
    }
#endif
    if (tls_wic_session == this) {
        tls_wic_session = prev_;
    }
    prev_ = nullptr;
#ifdef _WIN32
    if (com_initialized_) {
        const auto& ole = DynamicOle32::get();
        if (ole.co_uninit != nullptr) {
            ole.co_uninit();
        }
        com_initialized_ = false;
    }
#endif
}

namespace {

#ifdef _WIN32
bool write_jpeg_wic(const std::filesystem::path& path,
                    int width,
                    int height,
                    const std::uint32_t* rgba) {
    if (!rgba || width <= 0 || height <= 0) {
        return false;
    }
    // Declared before all WIC ComPtrs so any one-shot fallback session tears
    // down only after stream/encoder/frame COM objects have been released.
    std::optional<ScopedWicSession> local_session;
    ScopedWicSession* session = WicSessionAccess::current();
    if (session == nullptr) {
        local_session.emplace();
        session = WicSessionAccess::current();
    }
    IWICImagingFactory* factory =
        session != nullptr ? WicSessionAccess::get_or_create_factory(*session) : nullptr;
    if (!factory) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICStream> stream;
    HRESULT hr = factory->CreateStream(&stream);
    if (FAILED(hr) || !stream) {
        return false;
    }
    hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(kGuidContainerFormatJpeg, nullptr, &encoder);
    if (FAILED(hr) || !encoder) {
        return false;
    }
    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    Microsoft::WRL::ComPtr<IPropertyBag2> props;
    hr = encoder->CreateNewFrame(&frame, &props);
    if (FAILED(hr) || !frame) {
        return false;
    }
    if (props) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT val{};
        val.vt = VT_R4;
        val.fltVal = 0.90f;
        (void)props->Write(1u, &opt, &val);
    }
    hr = frame->Initialize(props.Get());
    if (FAILED(hr)) {
        return false;
    }
    hr = frame->SetSize(static_cast<UINT>(width), static_cast<UINT>(height));
    if (FAILED(hr)) {
        return false;
    }
    WICPixelFormatGUID fmt = kGuidWicPixelFormat24bppBGR;
    hr = frame->SetPixelFormat(&fmt);
    if (FAILED(hr)) {
        return false;
    }

    const UINT stride = static_cast<UINT>(width) * 3u;
    std::vector<std::uint8_t> bgr(static_cast<std::size_t>(stride) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
        const std::uint32_t* src = rgba + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        std::uint8_t* dst = bgr.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride);
        for (int x = 0; x < width; ++x) {
            const std::uint32_t px = src[x];
            dst[x * 3 + 0] = static_cast<std::uint8_t>((px >> 16u) & 0xFFu); // B
            dst[x * 3 + 1] = static_cast<std::uint8_t>((px >> 8u) & 0xFFu);  // G
            dst[x * 3 + 2] = static_cast<std::uint8_t>(px & 0xFFu);          // R
        }
    }

    hr = frame->WritePixels(
        static_cast<UINT>(height), stride, static_cast<UINT>(bgr.size()), bgr.data());
    if (FAILED(hr)) {
        return false;
    }
    hr = frame->Commit();
    if (FAILED(hr)) {
        return false;
    }
    hr = encoder->Commit();
    return SUCCEEDED(hr);
}

bool read_image_wic(const std::filesystem::path& path,
                    int expected_w,
                    int expected_h,
                    std::vector<std::uint32_t>& out_rgba) {
    // Declared before all WIC ComPtrs so any one-shot fallback session tears
    // down only after decoder/frame/scaler/converter COM objects are released.
    std::optional<ScopedWicSession> local_session;
    ScopedWicSession* session = WicSessionAccess::current();
    if (session == nullptr) {
        local_session.emplace();
        session = WicSessionAccess::current();
    }
    IWICImagingFactory* factory =
        session != nullptr ? WicSessionAccess::get_or_create_factory(*session) : nullptr;
    if (!factory) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = factory->CreateDecoderFromFilename(
        path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr) || !decoder) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0u, &frame);
    if (FAILED(hr) || !frame) {
        return false;
    }

    UINT w = 0u;
    UINT h = 0u;
    hr = frame->GetSize(&w, &h);
    if (FAILED(hr) || w == 0u || h == 0u) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapSource> source = frame;
    if (w != static_cast<UINT>(expected_w) || h != static_cast<UINT>(expected_h)) {
        Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
        hr = factory->CreateBitmapScaler(&scaler);
        if (FAILED(hr) || !scaler) {
            return false;
        }
        hr = scaler->Initialize(
            frame.Get(), static_cast<UINT>(expected_w), static_cast<UINT>(expected_h),
            WICBitmapInterpolationModeFant);
        if (FAILED(hr)) {
            return false;
        }
        source = scaler;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        return false;
    }
    hr = converter->Initialize(
        source.Get(), kGuidWicPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        return false;
    }

    out_rgba.resize(static_cast<std::size_t>(expected_w) * static_cast<std::size_t>(expected_h));
    const UINT stride = static_cast<UINT>(expected_w) * 4u;
    hr = converter->CopyPixels(
        nullptr, stride, static_cast<UINT>(out_rgba.size() * 4u),
        reinterpret_cast<BYTE*>(out_rgba.data()));
    if (FAILED(hr)) {
        out_rgba.clear();
        return false;
    }
    return true;
}
#endif

bool atomic_replace_file(const std::filesystem::path& tmp_path,
                         const std::filesystem::path& dst_path) noexcept {
#ifdef _WIN32
    // MOVEFILE_REPLACE_EXISTING is atomic on NTFS without forcing a synchronous
    // journal flush per thumbnail (which previously cost 30-80 ms per JPEG).
    // Retry briefly on transient sharing violations if a concurrent reader has
    // dst_path open via WIC/ifstream.
    for (int attempt = 0; attempt < 25; ++attempt) {
        if (MoveFileExW(tmp_path.c_str(), dst_path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
            return true;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) {
            return false;
        }
        if (attempt < 4) {
            SwitchToThread();
        } else {
            Sleep(1);
        }
    }
    return false;
#else
    std::error_code ec;
    std::filesystem::rename(tmp_path, dst_path, ec);
    return !ec;
#endif
}

void remove_file_best_effort(const std::filesystem::path& path) noexcept {
#ifdef _WIN32
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (DeleteFileW(path.c_str()) != 0) {
            return;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) {
            return;
        }
        if (attempt < 4) {
            SwitchToThread();
        } else {
            Sleep(1);
        }
    }
#else
    std::error_code ec;
    std::filesystem::remove(path, ec);
#endif
}

} // namespace

FrameDiffMetrics compute_frame_diff_512x256(
    const std::uint32_t* a_rgba,
    const std::uint32_t* b_rgba) noexcept {
    FrameDiffMetrics m{};
    if (!a_rgba || !b_rgba) {
        return m;
    }
    constexpr std::size_t kPixels =
        static_cast<std::size_t>(PresetPreviewStore::kWidth) *
        static_cast<std::size_t>(PresetPreviewStore::kHeight);
    std::uint64_t abs_sum = 0u;
    std::size_t changed = 0u;
    for (std::size_t i = 0u; i < kPixels; ++i) {
        const std::uint32_t pa = a_rgba[i];
        const std::uint32_t pb = b_rgba[i];
        const int dr = std::abs(static_cast<int>(pa & 0xFFu) - static_cast<int>(pb & 0xFFu));
        const int dg = std::abs(static_cast<int>((pa >> 8u) & 0xFFu) - static_cast<int>((pb >> 8u) & 0xFFu));
        const int db = std::abs(static_cast<int>((pa >> 16u) & 0xFFu) - static_cast<int>((pb >> 16u) & 0xFFu));
        abs_sum += static_cast<std::uint64_t>(dr + dg + db);
        if (std::max({dr, dg, db}) > 16) {
            ++changed;
        }
    }
    m.mean_abs_diff = static_cast<float>(abs_sum) / static_cast<float>(kPixels * 3u);
    m.changed_fraction = static_cast<float>(changed) / static_cast<float>(kPixels);
    return m;
}

bool composite_studio_cyclorama_512x256(
    const std::uint32_t* car_rgba,
    const std::uint32_t* empty_stage_rgba,
    std::vector<std::uint32_t>& out_rgba) {
    constexpr int W = PresetPreviewStore::kWidth;
    constexpr int H = PresetPreviewStore::kHeight;
    constexpr std::size_t N = static_cast<std::size_t>(W) * static_cast<std::size_t>(H);
    if (!car_rgba) {
        return false;
    }
    out_rgba.assign(car_rgba, car_rgba + N);
    if (!empty_stage_rgba) {
        return false;
    }

    auto pixel_diff = [](std::uint32_t a, std::uint32_t b) noexcept -> int {
        const int dr = std::abs(static_cast<int>(a & 0xFFu) - static_cast<int>(b & 0xFFu));
        const int dg = std::abs(static_cast<int>((a >> 8u) & 0xFFu) - static_cast<int>((b >> 8u) & 0xFFu));
        const int db = std::abs(static_cast<int>((a >> 16u) & 0xFFu) - static_cast<int>((b >> 16u) & 0xFFu));
        return std::max({dr, dg, db});
    };

    // Border-seeded 4-neighbor BFS marks ONLY connected outer sky/backdrop pixels
    // that match the empty studio baseline (never punches holes inside chrome/glass/paint).
    std::vector<std::uint8_t> is_bg(N, 0u);
    std::vector<int> queue;
    queue.reserve(N / 2u);

    auto try_seed = [&](int idx) {
        if (is_bg[static_cast<std::size_t>(idx)] == 0u &&
            pixel_diff(car_rgba[idx], empty_stage_rgba[idx]) <= 24) {
            is_bg[static_cast<std::size_t>(idx)] = 1u;
            queue.push_back(idx);
        }
    };
    for (int x = 0; x < W; ++x) {
        try_seed(x);
        try_seed((H - 1) * W + x);
    }
    for (int y = 1; y < H - 1; ++y) {
        try_seed(y * W);
        try_seed(y * W + (W - 1));
    }

    std::size_t head = 0u;
    while (head < queue.size()) {
        const int cur = queue[head++];
        const int cx = cur % W;
        const int cy = cur / W;
        const std::uint32_t cur_px = car_rgba[cur];
        const int nbrs[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        for (const auto& d : nbrs) {
            const int nx = cx + d[0];
            const int ny = cy + d[1];
            if (nx < 0 || nx >= W || ny < 0 || ny >= H) {
                continue;
            }
            const int nidx = ny * W + nx;
            if (is_bg[static_cast<std::size_t>(nidx)] != 0u) {
                continue;
            }
            const int diff_empty = pixel_diff(car_rgba[nidx], empty_stage_rgba[nidx]);
            const int local_step = pixel_diff(car_rgba[nidx], cur_px);
            if (diff_empty <= 20 || (diff_empty <= 30 && local_step <= 10)) {
                is_bg[static_cast<std::size_t>(nidx)] = 1u;
                queue.push_back(nidx);
            }
        }
    }

    // Connected-component foreground cleanup: discard tiny horizon/cloud/rooftop
    // speckles and border-touching external FPS overlay artifacts while keeping
    // the entire vehicle body and any close legitimate detached parts.
    {
        std::vector<int> comp_id(N, -1);
        struct CompInfo {
            int area = 0;
            int min_x = W;
            int max_x = -1;
            int min_y = H;
            int max_y = -1;
        };
        std::vector<CompInfo> comps;
        std::vector<int> bfs;
        bfs.reserve(4096u);
        for (int idx = 0; idx < static_cast<int>(N); ++idx) {
            if (is_bg[static_cast<std::size_t>(idx)] != 0u ||
                comp_id[static_cast<std::size_t>(idx)] >= 0) {
                continue;
            }
            const int cid = static_cast<int>(comps.size());
            CompInfo ci{};
            bfs.clear();
            bfs.push_back(idx);
            comp_id[static_cast<std::size_t>(idx)] = cid;
            std::size_t bhead = 0u;
            while (bhead < bfs.size()) {
                const int cur = bfs[bhead++];
                const int cx = cur % W;
                const int cy = cur / W;
                ++ci.area;
                ci.min_x = std::min(ci.min_x, cx);
                ci.max_x = std::max(ci.max_x, cx);
                ci.min_y = std::min(ci.min_y, cy);
                ci.max_y = std::max(ci.max_y, cy);
                const int nbrs[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
                for (const auto& d : nbrs) {
                    const int nx = cx + d[0];
                    const int ny = cy + d[1];
                    if (nx < 0 || nx >= W || ny < 0 || ny >= H) {
                        continue;
                    }
                    const int nidx = ny * W + nx;
                    if (is_bg[static_cast<std::size_t>(nidx)] == 0u &&
                        comp_id[static_cast<std::size_t>(nidx)] < 0) {
                        comp_id[static_cast<std::size_t>(nidx)] = cid;
                        bfs.push_back(nidx);
                    }
                }
            }
            comps.push_back(ci);
        }
        int main_cid = -1;
        int main_area = 0;
        for (int i = 0; i < static_cast<int>(comps.size()); ++i) {
            if (comps[static_cast<std::size_t>(i)].area > main_area) {
                main_area = comps[static_cast<std::size_t>(i)].area;
                main_cid = i;
            }
        }
        if (main_cid >= 0 && comps.size() > 1u) {
            const CompInfo& mc = comps[static_cast<std::size_t>(main_cid)];
            std::vector<std::uint8_t> keep(comps.size(), 1u);
            for (int i = 0; i < static_cast<int>(comps.size()); ++i) {
                if (i == main_cid) {
                    continue;
                }
                const CompInfo& c = comps[static_cast<std::size_t>(i)];
                const bool touches_top_or_edge =
                    (c.min_y <= 4 || c.max_y >= H - 3 || c.min_x <= 3 || c.max_x >= W - 4);
                const bool outside_car_env =
                    (c.min_y > mc.max_y + 4 || c.max_y < mc.min_y - 4 ||
                     c.max_x < mc.min_x - 8 || c.min_x > mc.max_x + 8);
                if (c.area < 140 ||
                    (touches_top_or_edge && c.area < main_area / 3) ||
                    (outside_car_env && c.area < main_area / 8)) {
                    keep[static_cast<std::size_t>(i)] = 0u;
                }
            }
            for (std::size_t idx = 0u; idx < N; ++idx) {
                const int cid = comp_id[idx];
                if (cid >= 0 && keep[static_cast<std::size_t>(cid)] == 0u) {
                    is_bg[idx] = 1u;
                }
            }
        }
    }

    // Measure foreground bounding box & sanity-check coverage after speckle removal.
    int fg_count = 0;
    int fg_x0 = W, fg_x1 = -1, fg_y0 = H, fg_y1 = -1;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            if (is_bg[static_cast<std::size_t>(y * W + x)] == 0u) {
                ++fg_count;
                fg_x0 = std::min(fg_x0, x);
                fg_x1 = std::max(fg_x1, x);
                fg_y0 = std::min(fg_y0, y);
                fg_y1 = std::max(fg_y1, y);
            }
        }
    }
    const float fg_ratio = static_cast<float>(fg_count) / static_cast<float>(N);
    if (fg_ratio < 0.03f || fg_ratio > 0.94f || fg_x1 <= fg_x0 || fg_y1 <= fg_y0) {
        return false;
    }

    // Compute smooth 3x3 feathered foreground alpha [0..1] for anti-aliased silhouette edges.
    std::vector<float> fg_alpha(N, 0.0f);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const int idx = y * W + x;
            const bool center_fg = (is_bg[static_cast<std::size_t>(idx)] == 0u);
            int fg_nbr = 0;
            for (int dy = -1; dy <= 1; ++dy) {
                const int ny = std::clamp(y + dy, 0, H - 1);
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = std::clamp(x + dx, 0, W - 1);
                    if (is_bg[static_cast<std::size_t>(ny * W + nx)] == 0u) {
                        ++fg_nbr;
                    }
                }
            }
            if (center_fg) {
                fg_alpha[static_cast<std::size_t>(idx)] = (fg_nbr >= 7) ? 1.0f : (0.55f + 0.45f * (static_cast<float>(fg_nbr) / 9.0f));
            } else {
                fg_alpha[static_cast<std::size_t>(idx)] = (fg_nbr <= 1) ? 0.0f : (0.28f * (static_cast<float>(fg_nbr) / 9.0f));
            }
        }
    }

    // Official-style pale silver-white studio cyclorama + grounded elliptical contact shadow
    // aligned directly beneath the vehicle silhouette.
    const float horizon_y = std::clamp(static_cast<float>(fg_y0) + static_cast<float>(fg_y1 - fg_y0) * 0.68f,
                                       H * 0.48f, H * 0.78f);
    const float shadow_cx = 0.5f * static_cast<float>(fg_x0 + fg_x1);
    const float shadow_cy = std::min(static_cast<float>(H - 4), static_cast<float>(fg_y1) - 1.5f);
    const float shadow_rx = std::max(24.0f, static_cast<float>(fg_x1 - fg_x0) * 0.50f);
    const float shadow_ry = std::max(8.0f, static_cast<float>(fg_y1 - fg_y0) * 0.13f);

    for (int y = 0; y < H; ++y) {
        const float fy = static_cast<float>(y);
        float bg_r = 0.0f, bg_g = 0.0f, bg_b = 0.0f;
        if (fy < horizon_y) {
            const float t = fy / std::max(1.0f, horizon_y);
            // Soft bright studio backdrop: cool light silver -> bright cyclorama horizon
            bg_r = 198.0f + 34.0f * t;
            bg_g = 205.0f + 31.0f * t;
            bg_b = 219.0f + 26.0f * t;
        } else {
            const float t = (fy - horizon_y) / std::max(1.0f, static_cast<float>(H - 1) - horizon_y);
            // Clean reflective studio floor gradient
            bg_r = 224.0f - 34.0f * t;
            bg_g = 228.0f - 33.0f * t;
            bg_b = 237.0f - 28.0f * t;
        }
        for (int x = 0; x < W; ++x) {
            const int idx = y * W + x;
            // Subtle radial studio vignette
            const float vx = (static_cast<float>(x) - W * 0.5f) / (W * 0.5f);
            const float vy = (fy - H * 0.5f) / (H * 0.5f);
            const float vig = std::clamp(1.0f - 0.11f * (vx * vx + vy * vy), 0.84f, 1.0f);

            // Soft grounded shadow beneath the vehicle tires
            const float sdx = (static_cast<float>(x) - shadow_cx) / shadow_rx;
            const float sdy = (fy - shadow_cy) / shadow_ry;
            const float sd2 = sdx * sdx + sdy * sdy;
            float shadow_mul = 1.0f;
            if (sd2 < 1.35f) {
                const float strength = std::exp(-sd2 * 2.1f);
                shadow_mul = 1.0f - 0.42f * strength;
            }

            const float sr = std::clamp(bg_r * vig * shadow_mul, 0.0f, 255.0f);
            const float sg = std::clamp(bg_g * vig * shadow_mul, 0.0f, 255.0f);
            const float sb = std::clamp(bg_b * vig * shadow_mul, 0.0f, 255.0f);

            const float a = fg_alpha[static_cast<std::size_t>(idx)];
            const std::uint32_t fg = car_rgba[idx];
            const float fr = static_cast<float>(fg & 0xFFu);
            const float fg_c = static_cast<float>((fg >> 8u) & 0xFFu);
            const float fb = static_cast<float>((fg >> 16u) & 0xFFu);

            const auto out_r = static_cast<std::uint32_t>(std::clamp(std::lround(fr * a + sr * (1.0f - a)), 0L, 255L));
            const auto out_g = static_cast<std::uint32_t>(std::clamp(std::lround(fg_c * a + sg * (1.0f - a)), 0L, 255L));
            const auto out_b = static_cast<std::uint32_t>(std::clamp(std::lround(fb * a + sb * (1.0f - a)), 0L, 255L));
            out_rgba[static_cast<std::size_t>(idx)] = 0xFF000000u | (out_b << 16u) | (out_g << 8u) | out_r;
        }
    }
    return true;
}

bool crop_and_scale_rgba_to_512x256(
    const std::uint8_t* src_rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    CropRectNormalized crop,
    std::vector<std::uint32_t>& out_rgba_512x256) {
    if (!src_rgba || src_w < 8u || src_h < 8u) {
        return false;
    }
    float u0 = std::clamp(crop.u0, 0.0f, 1.0f);
    float v0 = std::clamp(crop.v0, 0.0f, 1.0f);
    float u1 = std::clamp(crop.u1, 0.0f, 1.0f);
    float v1 = std::clamp(crop.v1, 0.0f, 1.0f);
    if (u1 <= u0 || v1 <= v0) {
        u0 = 0.0f;
        v0 = 0.0f;
        u1 = 1.0f;
        v1 = 1.0f;
    }

    const float fw = static_cast<float>(src_w);
    const float fh = static_cast<float>(src_h);
    float cx = 0.5f * (u0 + u1) * fw;
    float cy = 0.5f * (v0 + v1) * fh;
    float cw = (u1 - u0) * fw;
    float ch = (v1 - v0) * fh;

    // Enforce exact 2:1 aspect ratio around crop center.
    if (cw < ch * 2.0f) {
        cw = ch * 2.0f;
    } else {
        ch = cw * 0.5f;
    }
    if (cw > fw) {
        cw = fw;
        ch = cw * 0.5f;
    }
    if (ch > fh) {
        ch = fh;
        cw = ch * 2.0f;
    }
    if (cw < 4.0f || ch < 2.0f) {
        return false;
    }

    float x0 = std::clamp(cx - cw * 0.5f, 0.0f, std::max(0.0f, fw - cw));
    float y0 = std::clamp(cy - ch * 0.5f, 0.0f, std::max(0.0f, fh - ch));

    constexpr int kDstW = PresetPreviewStore::kWidth;
    constexpr int kDstH = PresetPreviewStore::kHeight;
    out_rgba_512x256.resize(static_cast<std::size_t>(kDstW) * static_cast<std::size_t>(kDstH));

    const float scale_x = cw / static_cast<float>(kDstW);
    const float scale_y = ch / static_cast<float>(kDstH);

    for (int dy = 0; dy < kDstH; ++dy) {
        const float sy0 = y0 + static_cast<float>(dy) * scale_y;
        const float sy1 = sy0 + scale_y;
        const int iy0 = std::clamp(static_cast<int>(std::floor(sy0)), 0, static_cast<int>(src_h) - 1);
        const int iy1 = std::clamp(static_cast<int>(std::ceil(sy1)) - 1, iy0, static_cast<int>(src_h) - 1);

        std::uint32_t* dst_row = out_rgba_512x256.data() +
                                 static_cast<std::size_t>(dy) * static_cast<std::size_t>(kDstW);
        for (int dx = 0; dx < kDstW; ++dx) {
            const float sx0 = x0 + static_cast<float>(dx) * scale_x;
            const float sx1 = sx0 + scale_x;
            const int ix0 = std::clamp(static_cast<int>(std::floor(sx0)), 0, static_cast<int>(src_w) - 1);
            const int ix1 = std::clamp(static_cast<int>(std::ceil(sx1)) - 1, ix0, static_cast<int>(src_w) - 1);

            if (scale_x >= 1.0f && scale_y >= 1.0f) {
                // Area-averaged box downsample for crisp anti-aliased edges.
                std::uint64_t r_sum = 0u;
                std::uint64_t g_sum = 0u;
                std::uint64_t b_sum = 0u;
                std::uint64_t count = 0u;
                for (int sy = iy0; sy <= iy1; ++sy) {
                    const std::uint8_t* row_ptr =
                        src_rgba + static_cast<std::size_t>(sy) * static_cast<std::size_t>(src_w) * 4u;
                    for (int sx = ix0; sx <= ix1; ++sx) {
                        const std::uint8_t* px = row_ptr + static_cast<std::size_t>(sx) * 4u;
                        r_sum += px[0];
                        g_sum += px[1];
                        b_sum += px[2];
                        ++count;
                    }
                }
                if (count == 0u) {
                    count = 1u;
                }
                const std::uint32_t r = static_cast<std::uint32_t>((r_sum + count / 2u) / count);
                const std::uint32_t g = static_cast<std::uint32_t>((g_sum + count / 2u) / count);
                const std::uint32_t b = static_cast<std::uint32_t>((b_sum + count / 2u) / count);
                dst_row[dx] = 0xFF000000u | (b << 16u) | (g << 8u) | r;
            } else {
                // Bilinear sample when crop is smaller than 512x256.
                const float fx = std::clamp(0.5f * (sx0 + sx1) - 0.5f, 0.0f, fw - 1.0f);
                const float fy = std::clamp(0.5f * (sy0 + sy1) - 0.5f, 0.0f, fh - 1.0f);
                const int bx0 = static_cast<int>(std::floor(fx));
                const int by0 = static_cast<int>(std::floor(fy));
                const int bx1 = std::min(bx0 + 1, static_cast<int>(src_w) - 1);
                const int by1 = std::min(by0 + 1, static_cast<int>(src_h) - 1);
                const float tx = fx - static_cast<float>(bx0);
                const float ty = fy - static_cast<float>(by0);
                const auto sample = [&](int sx, int sy) -> const std::uint8_t* {
                    return src_rgba + (static_cast<std::size_t>(sy) * static_cast<std::size_t>(src_w) +
                                       static_cast<std::size_t>(sx)) * 4u;
                };
                const std::uint8_t* p00 = sample(bx0, by0);
                const std::uint8_t* p10 = sample(bx1, by0);
                const std::uint8_t* p01 = sample(bx0, by1);
                const std::uint8_t* p11 = sample(bx1, by1);
                auto lerp_ch = [&](int c) -> std::uint32_t {
                    const float top = static_cast<float>(p00[c]) * (1.0f - tx) + static_cast<float>(p10[c]) * tx;
                    const float bot = static_cast<float>(p01[c]) * (1.0f - tx) + static_cast<float>(p11[c]) * tx;
                    return static_cast<std::uint32_t>(std::clamp(std::lround(top * (1.0f - ty) + bot * ty), 0L, 255L));
                };
                dst_row[dx] = 0xFF000000u | (lerp_ch(2) << 16u) | (lerp_ch(1) << 8u) | lerp_ch(0);
            }
        }
    }
    return true;
}

bool make_curtain_frame_rgba(
    const std::uint8_t* src_rgba,
    std::uint32_t src_w,
    std::uint32_t src_h,
    std::uint32_t dst_w,
    std::uint32_t dst_h,
    std::vector<std::uint32_t>& out_rgba) {
    if (!src_rgba || src_w < 4u || src_h < 4u || dst_w < 4u || dst_h < 4u) {
        return false;
    }
    const std::size_t n = static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h);
    std::vector<std::uint32_t> tmp(n);
    out_rgba.resize(n);

    // 1. Fast area downsample to dst_w x dst_h
    const float sx_step = static_cast<float>(src_w) / static_cast<float>(dst_w);
    const float sy_step = static_cast<float>(src_h) / static_cast<float>(dst_h);
    for (std::uint32_t y = 0u; y < dst_h; ++y) {
        const std::uint32_t sy = std::min(src_h - 1u, static_cast<std::uint32_t>((static_cast<float>(y) + 0.5f) * sy_step));
        const std::uint8_t* row = src_rgba + static_cast<std::size_t>(sy) * static_cast<std::size_t>(src_w) * 4u;
        std::uint32_t* dst = out_rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w);
        for (std::uint32_t x = 0u; x < dst_w; ++x) {
            const std::uint32_t sx = std::min(src_w - 1u, static_cast<std::uint32_t>((static_cast<float>(x) + 0.5f) * sx_step));
            const std::uint8_t* px = row + static_cast<std::size_t>(sx) * 4u;
            dst[x] = 0xFF000000u |
                     (static_cast<std::uint32_t>(px[2]) << 16u) |
                     (static_cast<std::uint32_t>(px[1]) << 8u) |
                     static_cast<std::uint32_t>(px[0]);
        }
    }

    // 2. Two-pass separable box blur (radius = 4) + subtle dark tint for calm frosted backdrop.
    constexpr int kRadius = 4;
    for (int pass = 0; pass < 2; ++pass) {
        // Horizontal pass: out_rgba -> tmp
        for (std::uint32_t y = 0u; y < dst_h; ++y) {
            const std::uint32_t* src_row = out_rgba.data() + static_cast<std::size_t>(y) * dst_w;
            std::uint32_t* dst_row = tmp.data() + static_cast<std::size_t>(y) * dst_w;
            for (std::uint32_t x = 0u; x < dst_w; ++x) {
                std::uint32_t r = 0u, g = 0u, b = 0u, c = 0u;
                const int x0 = std::max(0, static_cast<int>(x) - kRadius);
                const int x1 = std::min(static_cast<int>(dst_w) - 1, static_cast<int>(x) + kRadius);
                for (int ix = x0; ix <= x1; ++ix) {
                    const std::uint32_t px = src_row[ix];
                    r += px & 0xFFu;
                    g += (px >> 8u) & 0xFFu;
                    b += (px >> 16u) & 0xFFu;
                    ++c;
                }
                dst_row[x] = 0xFF000000u | ((b / c) << 16u) | ((g / c) << 8u) | (r / c);
            }
        }
        // Vertical pass: tmp -> out_rgba
        for (std::uint32_t y = 0u; y < dst_h; ++y) {
            const int y0 = std::max(0, static_cast<int>(y) - kRadius);
            const int y1 = std::min(static_cast<int>(dst_h) - 1, static_cast<int>(y) + kRadius);
            std::uint32_t* dst_row = out_rgba.data() + static_cast<std::size_t>(y) * dst_w;
            for (std::uint32_t x = 0u; x < dst_w; ++x) {
                std::uint32_t r = 0u, g = 0u, b = 0u, c = 0u;
                for (int iy = y0; iy <= y1; ++iy) {
                    const std::uint32_t px = tmp[static_cast<std::size_t>(iy) * dst_w + x];
                    r += px & 0xFFu;
                    g += (px >> 8u) & 0xFFu;
                    b += (px >> 16u) & 0xFFu;
                    ++c;
                }
                if (pass == 1) {
                    // Dim final frosted frame to ~58% brightness so the studio card pops cleanly.
                    r = (r * 148u) / (c * 255u);
                    g = (g * 148u) / (c * 255u);
                    b = (b * 156u) / (c * 255u);
                } else {
                    r /= c;
                    g /= c;
                    b /= c;
                }
                dst_row[x] = 0xFF000000u | (b << 16u) | (g << 8u) | r;
            }
        }
    }
    return true;
}

struct PresetPreviewStore::Impl {
    struct Entry {
        PresetCaptureTier tier = PresetCaptureTier::None;
        std::uint32_t revision = 0u;
    };

    struct HotFrame {
        std::uint32_t preset = 0u;
        std::uint32_t revision = 0u;
        std::shared_ptr<const Frame> frame{};
    };

    mutable std::mutex mutex{};
    bool has_override = false;
    std::filesystem::path dir_override{};
    bool scanned = false;
    std::uint64_t clear_epoch = 0u;
    std::atomic<std::uint32_t> rev_counter{1u};
    std::unordered_map<std::uint32_t, Entry> index{};
    std::list<HotFrame> hot_frames{};

    std::filesystem::path resolve_dir_locked() const {
        return has_override ? dir_override : default_store_directory();
    }

    void ensure_scanned_locked() {
        if (scanned) {
            return;
        }
        scanned = true;
        index.clear();
        const std::filesystem::path dir = resolve_dir_locked();
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) {
            return;
        }
        const std::uint32_t base_rev = rev_counter.load(std::memory_order_relaxed);
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec || !entry.is_regular_file(ec)) {
                continue;
            }
            const std::string name = entry.path().filename().string();
            std::uint32_t preset = 0u;
            PresetCaptureTier found_tier = PresetCaptureTier::None;
            if (name.size() == 12u &&
                (name.ends_with(".jpg") || name.ends_with(".JPG") ||
                 name.ends_with(".bmp") || name.ends_with(".BMP")) &&
                parse_hex8_prefix(std::string_view(name).substr(0u, 8u), preset)) {
                found_tier = PresetCaptureTier::Studio;
            } else if (name.size() == 17u &&
                       (name.ends_with(".auto.jpg") || name.ends_with(".auto.JPG") ||
                        name.ends_with(".auto.bmp") || name.ends_with(".auto.BMP")) &&
                       parse_hex8_prefix(std::string_view(name).substr(0u, 8u), preset)) {
                found_tier = PresetCaptureTier::AutoSnap;
            }
            if (found_tier == PresetCaptureTier::None) {
                continue;
            }
            auto& slot = index[preset];
            if (static_cast<std::uint8_t>(found_tier) > static_cast<std::uint8_t>(slot.tier)) {
                slot.tier = found_tier;
                slot.revision = base_rev;
            }
        }
    }

    void put_hot_frame_locked(std::uint32_t preset, std::uint32_t rev, std::shared_ptr<const Frame> frame) {
        for (auto it = hot_frames.begin(); it != hot_frames.end(); ++it) {
            if (it->preset == preset) {
                hot_frames.erase(it);
                break;
            }
        }
        hot_frames.push_front(HotFrame{preset, rev, std::move(frame)});
        while (hot_frames.size() > kMaxHotFrames) {
            hot_frames.pop_back();
        }
    }
};

PresetPreviewStore::Impl& PresetPreviewStore::impl() {
    static std::unordered_map<const PresetPreviewStore*, std::unique_ptr<Impl>> map;
    static std::mutex map_mutex;
    std::lock_guard<std::mutex> lk(map_mutex);
    auto& ptr = map[this];
    if (!ptr) {
        ptr = std::make_unique<Impl>();
    }
    return *ptr;
}

const PresetPreviewStore::Impl& PresetPreviewStore::impl() const {
    return const_cast<PresetPreviewStore*>(this)->impl();
}

void PresetPreviewStore::set_directory_override(std::filesystem::path dir) {
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.has_override = true;
    st.dir_override = std::move(dir);
    st.scanned = false;
    st.index.clear();
    st.hot_frames.clear();
    ++st.clear_epoch;
    st.rev_counter.fetch_add(1u, std::memory_order_acq_rel);
}

void PresetPreviewStore::clear_directory_override() {
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.has_override = false;
    st.dir_override.clear();
    st.scanned = false;
    st.index.clear();
    st.hot_frames.clear();
    ++st.clear_epoch;
    st.rev_counter.fetch_add(1u, std::memory_order_acq_rel);
}

std::filesystem::path PresetPreviewStore::directory() {
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    return st.resolve_dir_locked();
}

void PresetPreviewStore::rescan() {
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.scanned = false;
    st.ensure_scanned_locked();
}

PresetCaptureTier PresetPreviewStore::tier(std::uint32_t preset) {
    if (preset == 0u) {
        return PresetCaptureTier::None;
    }
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.ensure_scanned_locked();
    const auto it = st.index.find(preset);
    return it != st.index.end() ? it->second.tier : PresetCaptureTier::None;
}

std::uint32_t PresetPreviewStore::revision(std::uint32_t preset) {
    if (preset == 0u) {
        return 0u;
    }
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.ensure_scanned_locked();
    const auto it = st.index.find(preset);
    return it != st.index.end() ? it->second.revision : 0u;
}

std::uint32_t PresetPreviewStore::global_revision() const noexcept {
    return impl().rev_counter.load(std::memory_order_acquire);
}

std::size_t PresetPreviewStore::count_studio(std::span<const std::uint32_t> presets) {
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.ensure_scanned_locked();
    std::size_t count = 0u;
    for (std::uint32_t p : presets) {
        const auto it = st.index.find(p);
        if (it != st.index.end() && it->second.tier == PresetCaptureTier::Studio) {
            ++count;
        }
    }
    return count;
}

std::size_t PresetPreviewStore::count_any(std::span<const std::uint32_t> presets) {
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.ensure_scanned_locked();
    std::size_t count = 0u;
    for (std::uint32_t p : presets) {
        const auto it = st.index.find(p);
        if (it != st.index.end() && it->second.tier != PresetCaptureTier::None) {
            ++count;
        }
    }
    return count;
}

std::shared_ptr<const Frame> PresetPreviewStore::get_hot_frame(
    std::uint32_t preset, std::uint32_t expected_rev) {
    if (preset == 0u) {
        return {};
    }
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    for (auto it = st.hot_frames.begin(); it != st.hot_frames.end(); ++it) {
        if (it->preset == preset && (expected_rev == 0u || it->revision == expected_rev)) {
            st.hot_frames.splice(st.hot_frames.begin(), st.hot_frames, it);
            return it->frame;
        }
    }
    return {};
}

bool PresetPreviewStore::save(std::uint32_t preset,
                              PresetCaptureTier capture_tier,
                              const std::uint32_t* rgba_512x256) {
    if (preset == 0u || capture_tier == PresetCaptureTier::None || !rgba_512x256) {
        return false;
    }
    std::filesystem::path dir;
    std::uint64_t start_clear_epoch = 0u;
    {
        auto& st = impl();
        std::lock_guard<std::mutex> lk(st.mutex);
        st.ensure_scanned_locked();
        dir = st.resolve_dir_locked();
        start_clear_epoch = st.clear_epoch;
        // Never downgrade a Studio capture to an AutoSnap.
        const auto it = st.index.find(preset);
        if (it != st.index.end() &&
            it->second.tier == PresetCaptureTier::Studio &&
            capture_tier == PresetCaptureTier::AutoSnap) {
            return true;
        }
    }

    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        ec.clear();
        std::filesystem::create_directories(dir, ec);
        if (ec && !std::filesystem::is_directory(dir, ec)) {
            return false;
        }
    }

    const std::string stem = hex8_upper(preset);
    const bool is_studio = (capture_tier == PresetCaptureTier::Studio);
    const std::filesystem::path jpg_dst = dir / (is_studio ? (stem + ".jpg") : (stem + ".auto.jpg"));
    const std::filesystem::path bmp_dst = dir / (is_studio ? (stem + ".bmp") : (stem + ".auto.bmp"));

    static std::atomic<std::uint64_t> tmp_seq{1u};
    const std::uint64_t seq = tmp_seq.fetch_add(1u, std::memory_order_relaxed);
    const std::string seq_str = std::to_string(seq);
    const std::filesystem::path tmp_jpg = dir / (stem + "." + seq_str + ".tmp.jpg");
    const std::filesystem::path tmp_bmp = dir / (stem + "." + seq_str + ".tmp.bmp");

    bool encoded_jpg = false;
    bool encoded_bmp = false;
#ifdef _WIN32
    if (write_jpeg_wic(tmp_jpg, kWidth, kHeight, rgba_512x256)) {
        encoded_jpg = true;
    } else {
        remove_file_best_effort(tmp_jpg);
    }
#endif
    if (!encoded_jpg) {
        if (write_bmp24(tmp_bmp, kWidth, kHeight, rgba_512x256)) {
            encoded_bmp = true;
        } else {
            remove_file_best_effort(tmp_bmp);
            return false;
        }
    }

    auto cleanup_tmp = [&]() noexcept {
        if (encoded_jpg) {
            remove_file_best_effort(tmp_jpg);
            encoded_jpg = false;
        }
        if (encoded_bmp) {
            remove_file_best_effort(tmp_bmp);
            encoded_bmp = false;
        }
    };

    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    st.ensure_scanned_locked();

    // If clear_all() or a directory switch ran while this frame was encoding,
    // discard the temp file so an invalidated save cannot resurrect cleared data.
    if (st.clear_epoch != start_clear_epoch) {
        cleanup_tmp();
        return false;
    }

    // Re-check under st.mutex: never let an in-flight AutoSnap overwrite or
    // resurrect .auto.* files after a concurrent Studio save has landed.
    const auto it = st.index.find(preset);
    if (it != st.index.end() &&
        it->second.tier == PresetCaptureTier::Studio &&
        capture_tier == PresetCaptureTier::AutoSnap) {
        cleanup_tmp();
        return true;
    }

    bool saved = false;
    if (encoded_jpg) {
        if (atomic_replace_file(tmp_jpg, jpg_dst)) {
            saved = true;
            encoded_jpg = false;
            remove_file_best_effort(bmp_dst);
        } else {
            remove_file_best_effort(tmp_jpg);
            encoded_jpg = false;
            if (write_bmp24(tmp_bmp, kWidth, kHeight, rgba_512x256)) {
                encoded_bmp = true;
            } else {
                remove_file_best_effort(tmp_bmp);
            }
        }
    }
    if (!saved && encoded_bmp) {
        if (atomic_replace_file(tmp_bmp, bmp_dst)) {
            saved = true;
            encoded_bmp = false;
            remove_file_best_effort(jpg_dst);
        } else {
            remove_file_best_effort(tmp_bmp);
            encoded_bmp = false;
        }
    }
    if (!saved) {
        cleanup_tmp();
        return false;
    }

    if (is_studio) {
        remove_file_best_effort(dir / (stem + ".auto.jpg"));
        remove_file_best_effort(dir / (stem + ".auto.bmp"));
    }

    const std::uint32_t next_rev = st.rev_counter.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    st.index[preset] = Impl::Entry{capture_tier, next_rev};

    auto frame = std::make_shared<Frame>();
    frame->source = Picture{
        0x5052535400000000ULL | static_cast<std::uint64_t>(preset),
        Style::Photo,
        is_studio ? nullptr : "AUTO SNAP",
        0u,
        0u,
        preset,
        next_rev,
    };
    frame->rgba.assign(rgba_512x256, rgba_512x256 + static_cast<std::size_t>(kWidth * kHeight));
    st.put_hot_frame_locked(preset, next_rev, std::move(frame));
    return true;
}

bool PresetPreviewStore::load(std::uint32_t preset,
                              std::vector<std::uint32_t>& out_rgba,
                              PresetCaptureTier* out_tier) {
    if (preset == 0u) {
        return false;
    }

    auto try_hot = [&](std::filesystem::path& out_dir, bool& out_known) -> bool {
        auto& st = impl();
        std::lock_guard<std::mutex> lk(st.mutex);
        st.ensure_scanned_locked();
        const auto idx_it = st.index.find(preset);
        out_known = (idx_it != st.index.end());
        for (const auto& hf : st.hot_frames) {
            if (hf.preset == preset && hf.frame && !hf.frame->rgba.empty()) {
                out_rgba = hf.frame->rgba;
                if (out_tier) {
                    *out_tier = out_known ? idx_it->second.tier : PresetCaptureTier::AutoSnap;
                }
                return true;
            }
        }
        out_dir = st.resolve_dir_locked();
        return false;
    };

    const std::string stem = hex8_upper(preset);
    for (int pass = 0; pass < 4; ++pass) {
        std::filesystem::path dir;
        bool known = false;
        if (try_hot(dir, known)) {
            return true;
        }

        const std::pair<std::filesystem::path, PresetCaptureTier> candidates[] = {
            {dir / (stem + ".jpg"), PresetCaptureTier::Studio},
            {dir / (stem + ".bmp"), PresetCaptureTier::Studio},
            {dir / (stem + ".auto.jpg"), PresetCaptureTier::AutoSnap},
            {dir / (stem + ".auto.bmp"), PresetCaptureTier::AutoSnap},
        };
        std::error_code ec;
        for (const auto& [cand, cand_tier] : candidates) {
            ec.clear();
            if (!std::filesystem::is_regular_file(cand, ec) || ec) {
                continue;
            }
            bool ok = false;
            const std::string ext = cand.extension().string();
            if (ext == ".bmp" || ext == ".BMP") {
                ok = read_bmp24(cand, kWidth, kHeight, out_rgba);
            } else {
#ifdef _WIN32
                ok = read_image_wic(cand, kWidth, kHeight, out_rgba);
#endif
            }
            if (ok && out_rgba.size() == static_cast<std::size_t>(kWidth * kHeight)) {
                if (out_tier) {
                    *out_tier = cand_tier;
                }
                return true;
            }
        }

        if (!known) {
            break;
        }
#ifdef _WIN32
        if (pass == 0) {
            SwitchToThread();
        } else {
            Sleep(1);
        }
#endif
    }

    out_rgba.clear();
    return false;
}

std::size_t PresetPreviewStore::clear_all() {
    auto& st = impl();
    std::lock_guard<std::mutex> lk(st.mutex);
    const std::filesystem::path dir = st.resolve_dir_locked();

    std::size_t removed = 0u;
    std::error_code ec;
    if (std::filesystem::is_directory(dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec || !entry.is_regular_file(ec)) {
                continue;
            }
            const std::string name = entry.path().filename().string();
            std::uint32_t preset = 0u;
            const bool ours =
                (name.size() == 12u &&
                 (name.ends_with(".jpg") || name.ends_with(".JPG") ||
                  name.ends_with(".bmp") || name.ends_with(".BMP")) &&
                 parse_hex8_prefix(std::string_view(name).substr(0u, 8u), preset)) ||
                (name.size() == 17u &&
                 (name.ends_with(".auto.jpg") || name.ends_with(".auto.JPG") ||
                  name.ends_with(".auto.bmp") || name.ends_with(".auto.BMP")) &&
                 parse_hex8_prefix(std::string_view(name).substr(0u, 8u), preset));
            if (ours && std::filesystem::remove(entry.path(), ec)) {
                ++removed;
            }
        }
    }

    st.index.clear();
    st.hot_frames.clear();
    st.scanned = true;
    ++st.clear_epoch;
    st.rev_counter.fetch_add(1u, std::memory_order_acq_rel);
    return removed;
}

PresetPreviewStore& global_preset_preview_store() noexcept {
    static PresetPreviewStore instance{};
    return instance;
}

} // namespace vise_menu::art
