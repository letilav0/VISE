#pragma once
#include <vise/core_runtime.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <wrl/client.h>
#include <imgui.h>
#include <map>
#include <cstring>
#include <vector>

namespace vise_menu
{
class ExternalHudImagesD3D11
{
    struct Entry
    {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        uint64_t revision = 0;
        size_t bytes = 0;
        uint64_t frame = 0;
    };
    std::map<uint32_t, Entry> entries_;
    size_t bytes_ = 0;
    uint64_t frame_ = 1;
    uint64_t swept_ = 0; // the frame that last dropped its unused entries
    vise_core_read_external_hud_image_v1_fn read_ = nullptr;

  public:
    void reset() noexcept
    {
        entries_.clear();
        bytes_ = 0;
    }
    // Resolve each id once per draw list; an atlas update cannot release an SRV
    // already referenced by an earlier image command in that list.
    void begin_frame() noexcept { ++frame_; }
    void set_reader(vise_core_read_external_hud_image_v1_fn read) noexcept { read_ = read; }
    size_t resource_count() const noexcept { return entries_.size(); }
    size_t resource_bytes() const noexcept { return bytes_; }
    ImTextureID resolve(ID3D11Device *device, uint32_t id) noexcept
    {
        if (!device || !id)
            return 0;
        if (!read_)
        {
            if (HMODULE core = GetModuleHandleW(L"vise_core.dll"))
            {
                const auto raw = GetProcAddress(core, "vise_core_read_external_hud_image_v1");
                static_assert(sizeof(raw) == sizeof(read_));
                std::memcpy(&read_, &raw, sizeof(read_));
            }
        }
        if (!read_)
            return 0;
        try
        {
            auto it = entries_.find(id);
            if (it != entries_.end() && it->second.frame == frame_)
                return reinterpret_cast<ImTextureID>(it->second.view.Get());
            vise_external_hud_image_v1_t req{};
            req.size = sizeof(req);
            req.image_id = id;
            if (it != entries_.end())
                req.known_revision = it->second.revision;
            if (!read_(&req))
                return 0;
            if (it != entries_.end() && req.revision == it->second.revision)
            {
                it->second.frame = frame_;
                return reinterpret_cast<ImTextureID>(it->second.view.Get());
            }
            constexpr size_t limit = 128u * 1024u * 1024u;
            size_t old = it == entries_.end() ? 0u : it->second.bytes;
            if (!req.width || !req.height || req.width > 4096u || req.height > 4096u ||
                static_cast<uint64_t>(req.width) * req.height * 4u != req.required_bytes)
                return 0;
            // Destroyed canvases leave their textures here. Past the live 64 files, atlas and
            // 16 canvases, drop all that this draw list does not use.
            if (swept_ != frame_ &&
                (req.required_bytes > limit - (bytes_ - old) ||
                 (it == entries_.end() && entries_.size() >= 64u + 1u + 16u)))
            {
                std::erase_if(entries_, [&](const auto &item) {
                    if (item.second.frame == frame_)
                        return false;
                    bytes_ -= item.second.bytes;
                    return true;
                });
                it = entries_.end();
                old = 0;
                swept_ = frame_;
            }
            if (req.required_bytes > limit - (bytes_ - old))
                return 0;
            std::vector<uint8_t> pixels(req.required_bytes);
            req.pixels = pixels.data();
            req.capacity = static_cast<uint32_t>(pixels.size());
            req.known_revision = 0;
            const auto revision = req.revision;
            if (!read_(&req) || req.revision != revision || req.required_bytes != pixels.size())
                return 0;
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = req.width;
            desc.Height = req.height;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{};
            data.pSysMem = pixels.data();
            data.SysMemPitch = req.width * 4u;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
            if (FAILED(device->CreateTexture2D(&desc, &data, &texture)) ||
                FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)))
                return 0;
            auto &entry = entries_[id];
            entry.view = std::move(view);
            entry.revision = req.revision;
            entry.frame = frame_;
            entry.bytes = pixels.size();
            bytes_ = bytes_ - old + pixels.size();
            return reinterpret_cast<ImTextureID>(entry.view.Get());
        }
        catch (...)
        {
            return 0;
        }
    }
};
} // namespace vise_menu
