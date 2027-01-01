#include "preview_cache.hpp"
#include "preset_preview_store.hpp"
#include "preview_paths.hpp"
#include "ttpf.h"
#include <algorithm>
#include <chrono>

namespace vise_menu::art {
namespace {
bool same(Picture a, Picture b) {
    return a.key == b.key && a.style == b.style &&
           a.preset == b.preset && a.revision == b.revision;
}

bool load(Frame& f, bool ttpf_ready) {
    if (f.source.preset != 0u) {
        return global_preset_preview_store().load(f.source.preset, f.rgba);
    }
    if (!ttpf_ready) {
        return false;
    }
    ttpf::Picture pic;
    std::string why;
    if (!ttpf::decode(f.source.key, &pic, 1, &why)) return false;
    const int w = pic.width, h = pic.height;
    if (w < 1 || h < 1 || w > Frame::width || h > Frame::height ||
        pic.bgra.size() != static_cast<size_t>(w * h)) return false;
    const bool ink = f.source.style == Style::Ink;
    const bool photo = f.source.style == Style::Photo;
    if (photo && (w != Frame::width || h != Frame::height)) return false;
    // Composite transparent UI icons against a neutral background. Tattoos
    // need a light backdrop. Output is RGBA8 for both backends.
    f.rgba.resize(Frame::width * Frame::height);
    for (int y = 0; y < Frame::height; ++y) {
        const int shade = ink ? 219 - y/9 : 40 - y/14;
        const std::uint32_t bg = (0xff000000u | (unsigned(shade+10) << 16) |
                                  (unsigned(shade+2) << 8) | unsigned(shade));
        const int sy = y - (Frame::height-h)/2;
        for (int x = 0; x < Frame::width; ++x) {
            const int sx = x - (Frame::width-w)/2;
            auto& out = f.rgba[static_cast<size_t>(y*Frame::width+x)];
            if (sx < 0 || sy < 0 || sx >= w || sy >= h) { out = bg; continue; }
            const auto src = pic.bgra[static_cast<size_t>(sy*w+sx)];
            const auto a = src >> 24;
            const auto channel = [&](unsigned shift) {
                const auto from = (src >> (16u-shift)) & 255u;
                const auto to = (bg >> shift) & 255u;
                return ((from*a + to*(255u-a) + 127u)/255u) << shift;
            };
            out = 0xff000000u | channel(0) | channel(8) | channel(16);
        }
    }
    return true;
}
} // namespace

std::shared_ptr<const Frame> PreviewCache::get(Picture request) {
    if (!request.key || request.style == Style::Paint) return {};
    if (request.preset != 0u) {
        if (auto hot = global_preset_preview_store().get_hot_frame(request.preset, request.revision)) {
            return hot;
        }
    }
    std::lock_guard lock(mutex_);
    if (stopping_ || unavailable_) return {};
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (same((*it)->source, request)) {
            pending_ = {};
            entries_.splice(entries_.begin(), entries_, it);
            return entries_.front()->rgba.empty() ? nullptr : entries_.front();
        }
    }
    if (!worker_.joinable()) {
        try {
            worker_ = std::thread([this] {
                try { run(); }
                catch (...) { std::lock_guard guard(mutex_); unavailable_ = true; }
            });
        } catch (...) { unavailable_ = true; return {}; }
    }
    if (!same(pending_, request)) {
        pending_ = request;
        wake_.notify_one();
    }
    return {};
}

void PreviewCache::run() {
    ScopedWicSession wic_session;
    const auto path = storePath({});
    std::string why;
    const bool opened = !path.empty() && ttpf::open(path, &why);
    std::unique_lock lock(mutex_);
    ttpf_ready_ = opened;
    while (!stopping_) {
        wake_.wait(lock,[&]{return stopping_ || pending_.key;});
        if (stopping_) break;
        const auto job = pending_;
        const bool can_ttpf = ttpf_ready_;
        lock.unlock();
        auto frame = std::make_shared<Frame>();
        frame->source = job;
        if (!load(*frame, can_ttpf)) frame->rgba.clear();
        lock.lock();
        if (same(job,pending_)) pending_ = {};
        entries_.push_front(std::move(frame));
        if (entries_.size() > 20) entries_.pop_back();
    }
}

PreviewCache::~PreviewCache() {
    bool close_ttpf = false;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        close_ttpf = ttpf_ready_;
    }
    wake_.notify_one();
    if (worker_.joinable()) {
        worker_.join();
        if (close_ttpf) {
            ttpf::close();
        }
    }
}
} // namespace vise_menu::art
