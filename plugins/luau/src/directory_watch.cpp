#include "directory_watch.hpp"

#include <vise_luau.h>

#include <array>
#include <cmath>
#include <fstream>
#include <utility>

namespace vise::luau {

namespace {
constexpr double poll_seconds = 0.25;
constexpr std::size_t directory_limit = 64;
constexpr std::size_t script_limit = 8;
}

DirectoryWatch::DirectoryWatch(std::filesystem::path directory)
    : directory_(std::move(directory))
{
}

std::optional<DirectoryWatch::Sources> DirectoryWatch::read_sources() const
{
    std::error_code error;
    if (!std::filesystem::is_directory(std::filesystem::symlink_status(directory_, error)) || error)
        return std::nullopt;

    std::filesystem::directory_iterator it(directory_, error), end;
    Sources sources;
    std::size_t scanned = 0;
    std::array<char, VISE_LUAU_MAX_SOURCE_BYTES + 1> contents;
    for (; !error && it != end; it.increment(error)) {
        if (++scanned > directory_limit)
            return std::nullopt;
        const auto& path = it->path();
        if (path.extension() != ".luau")
            continue;

        const auto status = it->symlink_status(error);
        if (error)
            return std::nullopt;
        if (!std::filesystem::is_regular_file(status))
            continue;
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
            return std::nullopt;
        file.read(contents.data(), static_cast<std::streamsize>(contents.size()));
        if (file.bad())
            return std::nullopt;
        if (!file.eof() || file.gcount() > static_cast<std::streamsize>(VISE_LUAU_MAX_SOURCE_BYTES))
            continue;
        if (sources.size() == script_limit)
            return std::nullopt;

        sources.emplace(path.filename().u8string(),
                        std::string(contents.data(), static_cast<std::size_t>(file.gcount())));
    }
    if (error)
        return std::nullopt;
    return sources;
}

const DirectoryWatch::Sources* DirectoryWatch::poll(double seconds)
{
    if (std::isfinite(seconds) && seconds > 0)
        until_poll_ -= seconds;
    if (until_poll_ > 0)
        return nullptr;
    until_poll_ = poll_seconds;

    auto next = read_sources();
    unavailable_ = !next;
    if (!next) {
        observed_.reset();
        pending_ = false;
        return nullptr;
    }
    if (!observed_ || *observed_ != *next) {
        observed_ = std::move(next);
        pending_ = true;
        return nullptr;
    }
    if (!std::exchange(pending_, false))
        return nullptr;

    return &*observed_;
}

} // namespace vise::luau
