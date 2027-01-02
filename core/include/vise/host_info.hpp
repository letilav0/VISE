#pragma once

// What the host reports through host->host_info (ABI 1.12): its folders, its
// version and the feature list of the installed vise-bundle.json; from ABI 1.13
// also the package root vise-vfs reads.

#include <vise.h>

#include <cstddef>
#include <cstdlib>
#include <system_error>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vise::core {

struct HostInfo {
    std::string version;
    std::string runner_root;
    std::string game_dir;
    std::string config_file;
    std::string plugins_dir;
    std::string scripts_dir;
    std::string packages_dir;
    std::string mods_dir;
    std::string profiles_dir;
    std::vector<std::string> features;
    std::string vfs_packages_dir; // ABI 1.13: the package root vise-vfs reads
};

// HostInfo with the views host_info hands out. Not copyable or movable: the views point into it.
struct PublishedHostInfo {
    explicit PublishedHostInfo(HostInfo from) : info(std::move(from))
    {
        feature_views.reserve(info.features.size());
        for (const auto& feature : info.features)
            feature_views.push_back({feature.data(), feature.size()});
    }
    PublishedHostInfo(const PublishedHostInfo&) = delete;
    PublishedHostInfo& operator=(const PublishedHostInfo&) = delete;

    const HostInfo info;
    std::vector<vise_str_view_t> feature_views;
};

// Fills *out (size at least VISE_HOST_INFO_V1_V112_SIZE, checked by the caller) with views into
// published: only the fields that fit in out->size, which is then set to what was filled.
inline void fill_host_info(const PublishedHostInfo& published, vise_host_info_v1* out) noexcept
{
    const auto view_of = [](const std::string& text) noexcept -> vise_str_view_t {
        return {text.empty() ? nullptr : text.data(), text.size()};
    };
    const auto& info = published.info;
    const bool has_vfs_packages = out->size >= VISE_HOST_INFO_V1_VFS_SIZE;
    out->size = static_cast<uint32_t>(has_vfs_packages ? VISE_HOST_INFO_V1_VFS_SIZE
                                                       : VISE_HOST_INFO_V1_V112_SIZE);
    out->reserved = 0u;
    out->version = view_of(info.version);
    out->runner_root = view_of(info.runner_root);
    out->game_dir = view_of(info.game_dir);
    out->config_file = view_of(info.config_file);
    out->plugins_dir = view_of(info.plugins_dir);
    out->scripts_dir = view_of(info.scripts_dir);
    out->packages_dir = view_of(info.packages_dir);
    out->mods_dir = view_of(info.mods_dir);
    out->profiles_dir = view_of(info.profiles_dir);
    out->features = published.feature_views.empty() ? nullptr : published.feature_views.data();
    out->feature_count = published.feature_views.size();
    if (has_vfs_packages)
        out->vfs_packages_dir = view_of(info.vfs_packages_dir);
}

struct BundleManifest {
    std::string version;
    std::vector<std::string> features;
};

inline constexpr std::size_t bundle_manifest_max_bytes = 64u * 1024u;
inline constexpr std::size_t bundle_value_max_bytes = 64u;
inline constexpr std::size_t bundle_max_features = 64u;

namespace detail {

inline std::size_t skip_json_space(std::string_view raw, std::size_t pos) noexcept
{
    while (pos < raw.size() &&
           (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == '\r' || raw[pos] == '\n'))
        ++pos;
    return pos;
}

// Reads the JSON string at pos (the opening quote) up to its real closing quote.
// Returns the position after it, or npos when there is no such string. out is the
// text between the quotes, or empty when the string has escapes (not a plain value).
inline std::size_t read_plain_json_string(std::string_view raw, std::size_t pos,
                                          std::string_view& out) noexcept
{
    if (pos >= raw.size() || raw[pos] != '"')
        return std::string_view::npos;
    bool escaped = false;
    for (std::size_t i = pos + 1u; i < raw.size(); ++i) {
        if (raw[i] == '\\') {
            escaped = true;
            ++i;
        } else if (raw[i] == '"') {
            out = escaped ? std::string_view{} : raw.substr(pos + 1u, i - pos - 1u);
            return i + 1u;
        }
    }
    return std::string_view::npos;
}

// Position of the value of the top-level key name, or npos.
inline std::size_t find_json_value(std::string_view raw, std::string_view name) noexcept
{
    int depth = 0;
    bool in_string = false;
    std::size_t string_start = 0;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (in_string) {
            if (c == '\\') {
                ++i;
            } else if (c == '"') {
                in_string = false;
                if (depth != 1)
                    continue;
                const std::string_view key = raw.substr(string_start, i - string_start);
                const std::size_t colon = skip_json_space(raw, i + 1u);
                if (key == name && colon < raw.size() && raw[colon] == ':')
                    return skip_json_space(raw, colon + 1u);
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            string_start = i + 1u;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        }
    }
    return std::string_view::npos;
}

inline bool plain_bundle_value(std::string_view value) noexcept
{
    if (value.empty() || value.size() > bundle_value_max_bytes)
        return false;
    for (const char c : value) {
        if (static_cast<unsigned char>(c) < 0x20u || c == '\\')
            return false;
    }
    return true;
}

} // namespace detail

// Reads "version" and "features" from vise-bundle.json. Values with escapes,
// control characters or more than bundle_value_max_bytes bytes are left out.
inline BundleManifest parse_bundle_manifest(std::string_view raw)
{
    BundleManifest manifest;
    if (raw.size() > bundle_manifest_max_bytes)
        return manifest;

    std::string_view value;
    std::size_t pos = detail::find_json_value(raw, "version");
    if (pos != std::string_view::npos &&
        detail::read_plain_json_string(raw, pos, value) != std::string_view::npos &&
        detail::plain_bundle_value(value)) {
        manifest.version.assign(value);
    }

    pos = detail::find_json_value(raw, "features");
    if (pos >= raw.size() || raw[pos] != '[')
        return manifest;
    pos = detail::skip_json_space(raw, pos + 1u);
    while (pos < raw.size() && raw[pos] != ']') {
        const std::size_t next = detail::read_plain_json_string(raw, pos, value);
        if (next == std::string_view::npos)
            break;
        if (detail::plain_bundle_value(value) &&
            manifest.features.size() < bundle_max_features) {
            bool seen = false;
            for (const auto& feature : manifest.features)
                seen = seen || feature == value;
            if (!seen)
                manifest.features.emplace_back(value);
        }
        pos = detail::skip_json_space(raw, next);
        if (pos < raw.size() && raw[pos] == ',')
            pos = detail::skip_json_space(raw, pos + 1u);
    }
    return manifest;
}

// A missing or unreadable file gives an empty manifest.
inline BundleManifest read_bundle_manifest(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    std::string raw;
    raw.reserve(4096u);
    char buffer[4096];
    while (in && raw.size() <= bundle_manifest_max_bytes) {
        in.read(buffer, sizeof(buffer));
        raw.append(buffer, static_cast<std::size_t>(in.gcount()));
    }
    return parse_bundle_manifest(raw);
}

// Whether folder is the title's folder, as vise-vfs and vise-textures accept it: it has data/ttdb.
inline bool has_title_data(const std::filesystem::path& folder)
{
    std::error_code ec;
    return folder.is_absolute() && std::filesystem::is_directory(folder / "data" / "ttdb", ec) && !ec;
}

#ifndef _WIN32
// The title's folder from VISE_GAME_DIR, as vise-vfs finds it outside Windows; empty when it is not one.
// On Windows the core searches as the runner does (plugins/runner_paths.hpp find_game_root).
inline std::filesystem::path title_dir_from_env()
{
    const char* env = std::getenv("VISE_GAME_DIR");
    if (env == nullptr || env[0] == '\0')
        return {};
    std::filesystem::path dir(env);
    return has_title_data(dir) ? dir : std::filesystem::path{};
}
#endif

// UTF-8 form of an absolute folder without a trailing separator. Links and ".." are
// resolved on the disk (weakly_canonical), so "link/.." names the folder the host opens.
inline std::string host_folder_utf8(const std::filesystem::path& folder)
{
    if (folder.empty())
        return {};
    std::error_code ec;
    std::filesystem::path normal = std::filesystem::weakly_canonical(folder, ec);
    if (ec || normal.empty())
        normal = folder.lexically_normal();
    if (!normal.has_filename() && normal.has_parent_path() && normal != normal.root_path())
        normal = normal.parent_path();
    const auto text = normal.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

// UTF-8 form of the file name in folder: the folder resolved as host_folder_utf8 does, the file itself
// not (a link at it keeps its own name, as the host opens it by that name).
inline std::string host_file_utf8(const std::filesystem::path& folder, std::string_view name)
{
    const std::string dir = host_folder_utf8(folder);
    if (dir.empty())
        return {};
    const auto text =
        (std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(dir.data()), dir.size())) /
         std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(name.data()), name.size())))
            .u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

} // namespace vise::core
