#include "vicehook_raster.hpp"

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <map>
#include <utility>

namespace vise::compat {

using Microsoft::WRL::ComPtr;
using Kind = CompatOverlayState::CommandKind;

namespace {

// ViceHook's drawTextFont fonts (Windows system fonts; DirectWrite falls back if one is missing).
struct FontStyle {
    const wchar_t* family;
    DWRITE_FONT_WEIGHT weight;
    DWRITE_FONT_STRETCH stretch;
};
constexpr FontStyle kFonts[] = {
    {L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_NORMAL},              // 0 default
    {L"Impact", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL},                   // 1 heavy display
    {L"Bahnschrift", DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STRETCH_CONDENSED},             // 2 bold condensed
    {L"Bahnschrift", DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_SEMI_CONDENSED},   // 3 text condensed
    {L"Bahnschrift", DWRITE_FONT_WEIGHT_LIGHT, DWRITE_FONT_STRETCH_NORMAL},               // 4 light
    {L"Georgia", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL},                  // 5 serif
};
static_assert(std::size(kFonts) == CompatOverlayState::max_font + 1);

constexpr uint32_t kMaxPictureDim = 16384u;
constexpr UINT kMaxTextureDim = 8192u;

std::wstring widen(const std::string& utf8)
{
    if (utf8.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

D2D1_COLOR_F colour(uint32_t rgba)
{
    return D2D1::ColorF(static_cast<float>((rgba >> 24u) & 0xFFu) / 255.0f,
                        static_cast<float>((rgba >> 16u) & 0xFFu) / 255.0f,
                        static_cast<float>((rgba >> 8u) & 0xFFu) / 255.0f,
                        static_cast<float>(rgba & 0xFFu) / 255.0f);
}

// Decoded texture, premultiplied BGRA, with the box around its non-black pixels.
struct Pixels {
    std::vector<uint32_t> px;
    int w = 0;
    int h = 0;
    int x0 = 0;
    int y0 = 0;
    int x1 = -1;
    int y1 = -1;
};

std::shared_ptr<Pixels> decode(IWICImagingFactory* wic, const std::string& utf8_path)
{
    if (!wic || utf8_path.empty())
        return nullptr;
    const std::wstring path = widen(utf8_path);
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT w = 0;
    UINT h = 0;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeMedianCut)) ||
        FAILED(converter->GetSize(&w, &h)) || !w || !h || w > kMaxTextureDim || h > kMaxTextureDim) {
        return nullptr;
    }
    auto p = std::make_shared<Pixels>();
    p->w = static_cast<int>(w);
    p->h = static_cast<int>(h);
    try {
        p->px.resize(static_cast<std::size_t>(w) * h);
    } catch (...) {
        return nullptr;
    }
    if (FAILED(converter->CopyPixels(nullptr, w * 4u, w * h * 4u, reinterpret_cast<BYTE*>(p->px.data()))))
        return nullptr;
    p->x0 = p->w;
    p->y0 = p->h;
    for (int y = 0; y < p->h; ++y) {
        for (int x = 0; x < p->w; ++x) {
            if (p->px[static_cast<std::size_t>(y) * static_cast<std::size_t>(p->w) + static_cast<std::size_t>(x)] &
                0x00FCFCFCu) {
                p->x0 = std::min(p->x0, x);
                p->x1 = std::max(p->x1, x);
                p->y0 = std::min(p->y0, y);
                p->y1 = std::max(p->y1, y);
            }
        }
    }
    return p;
}

// Adds a picture, stretched over (fx, fy, fw, fh) of the W x H premultiplied BGRA target
// with bilinear sampling, its colour multiplied by tint's rgb and by its low byte / 128.
// Light on light: what is under it shows through, brighter.
void add_image(uint8_t* dst_bytes, uint32_t stride, int W, int H, const Pixels& p,
               float fx, float fy, float fw, float fh, uint32_t tint)
{
    const float k = static_cast<float>(tint & 0xFFu) / 128.0f;
    const int mr = static_cast<int>(static_cast<float>((tint >> 24u) & 0xFFu) * k + 0.5f);
    const int mg = static_cast<int>(static_cast<float>((tint >> 16u) & 0xFFu) * k + 0.5f);
    const int mb = static_cast<int>(static_cast<float>((tint >> 8u) & 0xFFu) * k + 0.5f);
    if ((!mr && !mg && !mb) || p.x1 < p.x0)
        return;
    const float X0 = fx * static_cast<float>(W);
    const float Y0 = fy * static_cast<float>(H);
    const float DW = fw * static_cast<float>(W);
    const float DH = fh * static_cast<float>(H);
    // Bound the float-to-integer conversions even for extreme plugin coordinates.
    if (DW < 1.0f || DH < 1.0f || DW > 1.0e8f || DH > 1.0e8f ||
        !(X0 < static_cast<float>(W) && Y0 < static_cast<float>(H) && X0 + DW > 0 && Y0 + DH > 0))
        return;
    const float pw = static_cast<float>(p.w);
    const float ph = static_cast<float>(p.h);
    const int dx0 = std::max(0, static_cast<int>(std::floor(X0 + (static_cast<float>(p.x0) - 1.0f) * DW / pw)));
    const int dx1 = std::min(W, static_cast<int>(std::ceil(X0 + (static_cast<float>(p.x1) + 2.0f) * DW / pw)));
    const int dy0 = std::max(0, static_cast<int>(std::floor(Y0 + (static_cast<float>(p.y0) - 1.0f) * DH / ph)));
    const int dy1 = std::min(H, static_cast<int>(std::ceil(Y0 + (static_cast<float>(p.y1) + 2.0f) * DH / ph)));
    if (dx0 >= dx1 || dy0 >= dy1)
        return;
    std::vector<int> ci(static_cast<std::size_t>(dx1 - dx0));
    std::vector<int> cf(static_cast<std::size_t>(dx1 - dx0));
    for (int x = dx0; x < dx1; ++x) {
        const float u = (static_cast<float>(x) + 0.5f - X0) / DW * pw - 0.5f;
        int i = static_cast<int>(std::floor(u));
        int f = static_cast<int>((u - static_cast<float>(i)) * 256.0f);
        if (i < 0) {
            i = 0;
            f = 0;
        }
        if (i > p.w - 2) {
            i = std::max(0, p.w - 2);
            f = 256;
        }
        ci[static_cast<std::size_t>(x - dx0)] = i;
        cf[static_cast<std::size_t>(x - dx0)] = f;
    }
    const int scale[3] = {mb, mg, mr};
    auto rows = [&](int ya, int yb) {
        for (int y = ya; y < yb; ++y) {
            const float v = (static_cast<float>(y) + 0.5f - Y0) / DH * ph - 0.5f;
            int j = static_cast<int>(std::floor(v));
            int g = static_cast<int>((v - static_cast<float>(j)) * 256.0f);
            if (j < 0) {
                j = 0;
                g = 0;
            }
            if (j > p.h - 2) {
                j = std::max(0, p.h - 2);
                g = 256;
            }
            const uint32_t* r0 = &p.px[static_cast<std::size_t>(j) * static_cast<std::size_t>(p.w)];
            const uint32_t* r1 = p.h == 1 ? r0 : r0 + p.w;
            auto* d = reinterpret_cast<uint32_t*>(dst_bytes + static_cast<std::size_t>(y) * stride);
            for (int x = dx0; x < dx1; ++x) {
                const int i = ci[static_cast<std::size_t>(x - dx0)];
                const int f = cf[static_cast<std::size_t>(x - dx0)];
                const uint32_t a = r0[i];
                const int right = p.w == 1 ? i : i + 1;
                const uint32_t b = r0[right];
                const uint32_t c = r1[i];
                const uint32_t e = r1[right];
                if (!((a | b | c | e) & 0x00FFFFFFu))
                    continue;
                const uint32_t o = d[x];
                int out[3];
                int top = 0;
                for (int ch = 0; ch < 3; ++ch) {
                    const int s = ch * 8;
                    const int t0 = static_cast<int>((a >> s) & 255u) * (256 - f) + static_cast<int>((b >> s) & 255u) * f;
                    const int t1 = static_cast<int>((c >> s) & 255u) * (256 - f) + static_cast<int>((e >> s) & 255u) * f;
                    const int val = ((t0 * (256 - g) + t1 * g) >> 16) * scale[ch] / 255;
                    out[ch] = std::min(255, static_cast<int>((o >> s) & 255u) + val);
                    top = std::max(top, out[ch]);
                }
                const int al = std::max(static_cast<int>(o >> 24u), top);
                d[x] = static_cast<uint32_t>(out[0]) | static_cast<uint32_t>(out[1]) << 8u |
                       static_cast<uint32_t>(out[2]) << 16u | static_cast<uint32_t>(al) << 24u;
            }
        }
    };
    const int n = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 8);
    const int span = dy1 - dy0;
    if (n == 1 || span < 64) {
        rows(dy0, dy1);
        return;
    }
    std::vector<std::thread> pool;
    try {
        for (int t = 1; t < n; ++t)
            pool.emplace_back(rows, dy0 + span * t / n, dy0 + span * (t + 1) / n);
    } catch (...) {
        for (auto& th : pool)
            th.join();
        rows(dy0, dy0 + span / n);
        rows(dy0 + span * (static_cast<int>(pool.size()) + 1) / n, dy1);
        return;
    }
    rows(dy0, dy0 + span / n);
    for (auto& th : pool)
        th.join();
}

} // namespace

struct ViceHookRaster::Impl {
    struct Texture {
        std::shared_ptr<Pixels> cpu;
        ComPtr<ID2D1Bitmap> bitmap;
        bool failed = false;
        bool additive = false; // drawn by drawImageAdd: keep the pixels
    };

    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dw;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> picture;
    ComPtr<ID2D1RenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::map<std::string, Texture> textures;
    std::map<std::pair<int32_t, float>, ComPtr<IDWriteTextFormat>> formats;
    std::vector<uint8_t> rgba;

    bool init() noexcept
    {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.ReleaseAndGetAddressOf())) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dw.ReleaseAndGetAddressOf())))) {
            return false;
        }
        // Without WIC there are no images and no picture to paint into.
        return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(wic.ReleaseAndGetAddressOf())));
    }

    bool resize(uint32_t w, uint32_t h) noexcept
    {
        if (rt && w == width && h == height)
            return true;
        rt.Reset();
        brush.Reset();
        picture.Reset();
        for (auto& [path, tex] : textures) {
            // Bitmaps belong to the old target: keep the pixels so they can be made again.
            if (tex.bitmap && !tex.cpu)
                tex.failed = false;
            tex.bitmap.Reset();
        }
        width = height = 0u;
        if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &picture)))
            return false;
        // Software, 96 dpi: one unit is one pixel, rasterised on the CPU like ViceHook's own overlay.
        const auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(d2d->CreateWicBitmapRenderTarget(picture.Get(), props, &rt)))
            return false;
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &brush))) {
            rt.Reset();
            return false;
        }
        width = w;
        height = h;
        return true;
    }

    Texture& texture_entry(const std::string& path) { return textures[path]; }

    ID2D1Bitmap* bitmap(const std::string& path)
    {
        Texture& t = texture_entry(path);
        if (t.bitmap || t.failed)
            return t.bitmap.Get();
        auto cpu = t.cpu ? t.cpu : decode(wic.Get(), path);
        if (cpu) {
            rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(cpu->w), static_cast<UINT32>(cpu->h)), cpu->px.data(),
                             static_cast<UINT32>(cpu->w) * 4u,
                             D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                                      D2D1_ALPHA_MODE_PREMULTIPLIED)),
                             &t.bitmap);
        }
        t.failed = !t.bitmap;
        if (t.additive)
            t.cpu = std::move(cpu);
        else
            t.cpu.reset(); // the bitmap holds its own copy
        return t.bitmap.Get();
    }

    const Pixels* pixels(const std::string& path)
    {
        Texture& t = texture_entry(path);
        t.additive = true;
        if (!t.cpu && !t.failed) {
            t.cpu = decode(wic.Get(), path);
            t.failed = !t.cpu;
        }
        return t.cpu.get();
    }

    void preload(const std::string& path)
    {
        Texture& t = texture_entry(path);
        if (!t.cpu && !t.bitmap && !t.failed) {
            t.cpu = decode(wic.Get(), path);
            t.failed = !t.cpu;
        }
    }

    void release(const std::string& path) { textures.erase(path); }

    IDWriteTextFormat* format(int32_t font, float px)
    {
        auto& slot = formats[{font, px}];
        if (slot)
            return slot.Get();
        const FontStyle& fs = kFonts[font >= 0 && font <= CompatOverlayState::max_font ? font : 0];
        if (FAILED(dw->CreateTextFormat(fs.family, nullptr, fs.weight, DWRITE_FONT_STYLE_NORMAL, fs.stretch, px,
                                        L"en-us", &slot))) {
            return nullptr;
        }
        slot->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (formats.size() > 512u) {
            // Plenty for any menu; animated sizes would otherwise grow the cache without end.
            ComPtr<IDWriteTextFormat> keep = slot;
            formats.clear();
            formats[{font, px}] = keep;
            return keep.Get();
        }
        return slot.Get();
    }

    bool add_light(const Command& cmd)
    {
        const Pixels* p = pixels(cmd.text);
        if (!p)
            return true;
        // What is drawn so far lands in the picture, the light goes on top, then drawing goes on.
        if (FAILED(rt->EndDraw()))
            return false;
        {
            const WICRect all{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
            ComPtr<IWICBitmapLock> lock;
            UINT stride = 0;
            UINT size = 0;
            BYTE* bits = nullptr;
            if (SUCCEEDED(picture->Lock(&all, WICBitmapLockWrite, &lock)) && SUCCEEDED(lock->GetStride(&stride)) &&
                SUCCEEDED(lock->GetDataPointer(&size, &bits)) && bits) {
                add_image(bits, stride, static_cast<int>(width), static_cast<int>(height), *p, cmd.x, cmd.y, cmd.w,
                          cmd.h, cmd.rgba);
            }
        }
        rt->BeginDraw();
        return true;
    }

    void paint(const std::vector<Command>& commands)
    {
        const float w = static_cast<float>(width);
        const float h = static_cast<float>(height);
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        int layers = 0;
        for (const Command& cmd : commands) {
            switch (cmd.kind) {
            case Kind::mask_begin: {
                // What follows, up to the mask end, is drawn through the grid's opacity, smoothly stretched.
                const UINT32 mw = cmd.mask_w;
                const UINT32 mh = cmd.mask_h;
                if (!mw || !mh || cmd.mask.size() != static_cast<std::size_t>(mw) * mh)
                    break;
                std::vector<uint32_t> px(cmd.mask.size());
                for (std::size_t i = 0; i < px.size(); ++i)
                    px[i] = static_cast<uint32_t>(cmd.mask[i]) * 0x01010101u; // premultiplied white
                ComPtr<ID2D1Bitmap> bmp;
                ComPtr<ID2D1BitmapBrush> mask;
                ComPtr<ID2D1Layer> layer;
                const auto bp = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(mw, mh), px.data(), mw * 4u, bp, &bmp)) &&
                    SUCCEEDED(rt->CreateBitmapBrush(
                        bmp.Get(),
                        D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
                        &mask)) &&
                    SUCCEEDED(rt->CreateLayer(&layer))) {
                    mask->SetTransform(D2D1::Matrix3x2F::Scale(w / static_cast<float>(mw), h / static_cast<float>(mh)));
                    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                        D2D1::IdentityMatrix(), 1.0f, mask.Get(),
                                                        D2D1_LAYER_OPTIONS_NONE),
                                  layer.Get());
                    ++layers;
                }
                break;
            }
            case Kind::mask_end:
                if (layers > 0) {
                    rt->PopLayer();
                    --layers;
                }
                break;
            case Kind::image_additive:
                if (layers == 0 && !add_light(cmd)) {
                    rt.Reset();
                    return;
                }
                break;
            case Kind::image: {
                ID2D1Bitmap* bmp = cmd.text.empty() ? nullptr : bitmap(cmd.text);
                if (!bmp)
                    break;
                const D2D1_SIZE_F sz = bmp->GetSize();
                const float x = cmd.x * w;
                const float y = cmd.y * h;
                const float bw = cmd.w * w;
                const float bh = cmd.h > 0.0f ? cmd.h * h : sz.width > 0.0f ? bw * sz.height / sz.width : 0.0f;
                rt->DrawBitmap(bmp, D2D1::RectF(x, y, x + bw, y + bh), static_cast<float>(cmd.rgba & 0xFFu) / 255.0f,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                break;
            }
            case Kind::line:
                if (cmd.points.size() == 4u) {
                    brush->SetColor(colour(cmd.rgba));
                    rt->DrawLine(D2D1::Point2F(cmd.points[0] * w, cmd.points[1] * h),
                                 D2D1::Point2F(cmd.points[2] * w, cmd.points[3] * h), brush.Get(),
                                 std::max(0.5f, cmd.w * h));
                }
                break;
            case Kind::polygon: {
                if (cmd.points.size() < 6u)
                    break;
                ComPtr<ID2D1PathGeometry> geometry;
                ComPtr<ID2D1GeometrySink> sink;
                if (FAILED(d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink)))
                    break;
                sink->BeginFigure(D2D1::Point2F(cmd.points[0] * w, cmd.points[1] * h), D2D1_FIGURE_BEGIN_FILLED);
                for (std::size_t i = 2; i + 1 < cmd.points.size(); i += 2)
                    sink->AddLine(D2D1::Point2F(cmd.points[i] * w, cmd.points[i + 1] * h));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                if (SUCCEEDED(sink->Close())) {
                    brush->SetColor(colour(cmd.rgba));
                    rt->FillGeometry(geometry.Get(), brush.Get());
                }
                break;
            }
            case Kind::rect:
                brush->SetColor(colour(cmd.rgba));
                rt->FillRectangle(D2D1::RectF(cmd.x * w, cmd.y * h, (cmd.x + cmd.w) * w, (cmd.y + cmd.h) * h),
                                  brush.Get());
                break;
            case Kind::text: {
                const float px = std::max(6.0f, cmd.size_or_opacity * h);
                IDWriteTextFormat* fmt = format(cmd.font, px);
                if (!fmt)
                    break;
                fmt->SetTextAlignment(cmd.align == VISE_TEXT_ALIGN_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER
                                      : cmd.align == VISE_TEXT_ALIGN_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                                           : DWRITE_TEXT_ALIGNMENT_LEADING);
                const float x = cmd.x * w;
                const float y = cmd.y * h;
                const D2D1_RECT_F box = cmd.align == VISE_TEXT_ALIGN_CENTER ? D2D1::RectF(x - w, y, x + w, y + px * 2.0f)
                                        : cmd.align == VISE_TEXT_ALIGN_RIGHT ? D2D1::RectF(x - w, y, x, y + px * 2.0f)
                                                                             : D2D1::RectF(x, y, x + w, y + px * 2.0f);
                const std::wstring text = widen(cmd.text);
                brush->SetColor(colour(cmd.rgba));
                rt->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt, box, brush.Get());
                break;
            }
            }
        }
        while (layers-- > 0)
            rt->PopLayer();
        if (FAILED(rt->EndDraw()))
            rt.Reset();
    }

    // The picture as straight-alpha RGBA8, tight rows.
    bool read_back()
    {
        const WICRect all{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
        ComPtr<IWICBitmapLock> lock;
        UINT stride = 0;
        UINT size = 0;
        BYTE* bits = nullptr;
        if (FAILED(picture->Lock(&all, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) ||
            FAILED(lock->GetDataPointer(&size, &bits)) || !bits) {
            return false;
        }
        try {
            rgba.resize(static_cast<std::size_t>(width) * height * 4u);
        } catch (...) {
            return false;
        }
        for (uint32_t y = 0; y < height; ++y) {
            const auto* src = reinterpret_cast<const uint32_t*>(bits + static_cast<std::size_t>(y) * stride);
            uint8_t* dst = rgba.data() + static_cast<std::size_t>(y) * width * 4u;
            for (uint32_t x = 0; x < width; ++x, dst += 4) {
                const uint32_t p = src[x];
                const uint32_t a = p >> 24u;
                if (a == 0u) {
                    std::memset(dst, 0, 4);
                    continue;
                }
                uint32_t b = p & 0xFFu;
                uint32_t g = (p >> 8u) & 0xFFu;
                uint32_t r = (p >> 16u) & 0xFFu;
                if (a != 255u) {
                    r = std::min(255u, (r * 255u + a / 2u) / a);
                    g = std::min(255u, (g * 255u + a / 2u) / a);
                    b = std::min(255u, (b * 255u + a / 2u) / a);
                }
                dst[0] = static_cast<uint8_t>(r);
                dst[1] = static_cast<uint8_t>(g);
                dst[2] = static_cast<uint8_t>(b);
                dst[3] = static_cast<uint8_t>(a);
            }
        }
        return true;
    }
};

ViceHookRaster::~ViceHookRaster()
{
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    // stop() joins; a thread still here at process exit is already gone.
    if (thread_.joinable())
        thread_.detach();
}

bool ViceHookRaster::start(SinkFn sink, void* sink_ctx)
{
    if (running())
        return true;
    if (!sink)
        return false;
    {
        std::lock_guard lock(mutex_);
        quit_ = false;
        frame_ready_ = false;
        sink_ = sink;
        sink_ctx_ = sink_ctx;
    }
    has_content_.store(false, std::memory_order_release);
    delivered_.store(false, std::memory_order_release);
    refused_.store(false, std::memory_order_release);
    ready_.store(0);
    try {
        impl_ = std::make_shared<Impl>();
        thread_ = std::thread([this] {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (!impl_->init()) {
                impl_.reset();
                if (SUCCEEDED(co))
                    CoUninitialize();
                ready_.store(-1);
                ready_.notify_one();
                return;
            }
            running_.store(true, std::memory_order_release);
            ready_.store(1);
            ready_.notify_one();
            thread_main();
            impl_.reset();
            if (SUCCEEDED(co))
                CoUninitialize();
        });
    } catch (...) {
        return false;
    }
    ready_.wait(0);
    if (ready_.load() < 0) {
        thread_.join();
        return false;
    }
    return true;
}

void ViceHookRaster::stop() noexcept
{
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id())
        thread_.join();
    running_.store(false, std::memory_order_release);
    has_content_.store(false, std::memory_order_release);
    delivered_.store(false, std::memory_order_release);
    std::lock_guard lock(mutex_);
    next_.clear();
    releases_.clear();
    frame_ready_ = false;
}

void ViceHookRaster::set_viewport(uint32_t width, uint32_t height) noexcept
{
    if (width == 0u || height == 0u || width > kMaxPictureDim || height > kMaxPictureDim)
        return;
    {
        std::lock_guard lock(mutex_);
        if (width == width_ && height == height_)
            return;
        width_ = width;
        height_ = height;
        frame_ready_ = true;
    }
    wake_.notify_one();
}

void ViceHookRaster::submit(std::vector<Command> commands) noexcept
{
    const bool content = !commands.empty();
    has_content_.store(content, std::memory_order_release);
    if (!content)
        delivered_.store(false, std::memory_order_release);
    {
        std::lock_guard lock(mutex_);
        next_ = std::move(commands);
        frame_ready_ = true;
    }
    wake_.notify_one();
}

bool ViceHookRaster::showing() const noexcept
{
    return has_content_.load(std::memory_order_acquire) && delivered_.load(std::memory_order_acquire);
}

void ViceHookRaster::preload(std::vector<std::string> utf8_paths) noexcept
{
    if (utf8_paths.empty())
        return;
    try {
        std::lock_guard lock(mutex_);
        for (auto& path : utf8_paths) {
            if (releases_.size() >= CompatOverlayState::max_textures)
                break;
            releases_.push_back("+" + std::move(path));
        }
    } catch (...) {
        return;
    }
    wake_.notify_one();
}

void ViceHookRaster::release(std::string utf8_path) noexcept
{
    if (utf8_path.empty())
        return;
    try {
        std::lock_guard lock(mutex_);
        if (releases_.size() >= 2 * CompatOverlayState::max_textures)
            return;
        releases_.push_back("-" + std::move(utf8_path));
    } catch (...) {
        return;
    }
    wake_.notify_one();
}

void ViceHookRaster::thread_main() noexcept
{
    Impl& impl = *impl_;
    std::vector<Command> painted;
    bool painted_valid = false;
    for (;;) {
        std::vector<Command> frame;
        std::vector<std::string> requests;
        uint32_t w = 0u;
        uint32_t h = 0u;
        bool have_frame = false;
        SinkFn sink = nullptr;
        void* sink_ctx = nullptr;
        try {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return quit_ || frame_ready_ || !releases_.empty(); });
            if (quit_)
                return;
            requests.swap(releases_);
            if (frame_ready_) {
                frame_ready_ = false;
                frame = next_; // keep next_: a resize repaints it
                have_frame = true;
            }
            w = width_;
            h = height_;
            sink = sink_;
            sink_ctx = sink_ctx_;
            lock.unlock();
            for (const auto& request : requests) {
                const std::string path = request.substr(1);
                if (request[0] == '-') {
                    impl.release(path);
                    if (painted_valid)
                        painted_valid = false; // repaint: a released texture may be on screen
                } else {
                    impl.preload(path);
                }
            }
            if (!have_frame)
                continue;
            if (frame.empty()) {
                painted_valid = false; // nothing to show; the next frame is painted afresh
                continue;
            }
            if (w == 0u || h == 0u)
                continue;
            const bool resized = w != impl.width || h != impl.height || !impl.rt;
            if (!resized && painted_valid && showing() && !refused() && frame == painted)
                continue;
            if (impl.resize(w, h))
                impl.paint(frame);
            if (!impl.rt || !impl.read_back()) {
                refused_.store(true, std::memory_order_release);
                continue;
            }
            if (!has_content_.load(std::memory_order_acquire))
                continue; // closed while painting
            if (sink(sink_ctx, impl.rgba.data(), impl.width, impl.height) != 0) {
                refused_.store(false, std::memory_order_release);
                delivered_.store(true, std::memory_order_release);
                painted = std::move(frame);
                painted_valid = true;
            } else {
                refused_.store(true, std::memory_order_release);
            }
        } catch (...) {
            impl.rt.Reset();
            refused_.store(true, std::memory_order_release);
            painted_valid = false;
        }
    }
}

bool ViceHookRaster::paint_once(const std::vector<Command>& commands, uint32_t width, uint32_t height,
                                std::vector<uint8_t>& out_rgba)
{
    if (width == 0u || height == 0u || width > kMaxPictureDim || height > kMaxPictureDim)
        return false;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    {
        Impl impl;
        if (impl.init() && impl.resize(width, height)) {
            impl.paint(commands);
            if (impl.rt && impl.read_back()) {
                out_rgba = std::move(impl.rgba);
                ok = true;
            }
        }
    }
    if (SUCCEEDED(co))
        CoUninitialize();
    return ok;
}

float ViceHookRaster::measure_text_width(std::string_view utf8, float size,
                                         float viewport_w, float viewport_h) noexcept
{
    if (utf8.empty() || !std::isfinite(size) || size <= 0.0f || size > 1.0e6f ||
        !std::isfinite(viewport_w) || !std::isfinite(viewport_h) ||
        viewport_w < 1.0f || viewport_h < 1.0f) {
        return 0.0f;
    }
    try {
        const int n = MultiByteToWideChar(
            CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (n <= 0)
            return 0.0f;
        std::wstring wide(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(
            CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), n);

        ComPtr<IDWriteFactory> dw;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dw.ReleaseAndGetAddressOf())))) {
            return 0.0f;
        }
        const float px = std::max(6.0f, size * viewport_h);
        const FontStyle& fs = kFonts[0];
        ComPtr<IDWriteTextFormat> fmt;
        if (FAILED(dw->CreateTextFormat(fs.family, nullptr, fs.weight, DWRITE_FONT_STYLE_NORMAL,
                                        fs.stretch, px, L"en-us", &fmt))) {
            return 0.0f;
        }
        (void)fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dw->CreateTextLayout(wide.c_str(), static_cast<UINT32>(wide.size()), fmt.Get(),
                                        1.0e6f, px * 2.0f, &layout))) {
            return 0.0f;
        }
        DWRITE_TEXT_METRICS metrics{};
        if (FAILED(layout->GetMetrics(&metrics)))
            return 0.0f;
        const float width = metrics.widthIncludingTrailingWhitespace / viewport_w;
        return std::isfinite(width) && width > 0.0f ? width : 0.0f;
    } catch (...) {
        return 0.0f;
    }
}

} // namespace vise::compat
