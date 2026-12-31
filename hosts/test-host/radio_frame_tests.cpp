// Offline presentation experiment for #683. Only the registry and phone
// checks use the real Game UI API. Native binding, drawing and GPU completion
// are deliberately modeled. Nothing here publishes a station or a picture.
#include "radio_frame_fixture.h"

#include <vise/game_ui_runtime.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>

namespace {
using namespace vise::core;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "radio_frame:%d: %s\n", __LINE__, #expr); \
    std::abort(); \
} } while (false)

constexpr vise_handle_t owner{7u, 3u};

radio_frame_pair track(uint64_t view, uint64_t revision,
                       std::string_view title, std::string_view artist)
{
    radio_frame_pair pair{};
    pair.size = sizeof(pair);
    pair.version = 1u;
    pair.binding = owner;
    pair.view = view;
    pair.revision = revision;
    CHECK(title.size() <= sizeof(pair.title) && artist.size() <= sizeof(pair.artist));
    pair.title_len = static_cast<uint32_t>(title.size());
    pair.artist_len = static_cast<uint32_t>(artist.size());
    std::memcpy(pair.title, title.data(), title.size());
    if (!artist.empty())
        std::memcpy(pair.artist, artist.data(), artist.size());
    return pair;
}

struct Display {
    uint64_t artwork = 0; // Private revision. Zero means keep the fallback.
    radio_frame_pair pair{}; // Zero title length clears both lines.
};

// The host serializes invalidation, final read and retirement on one lane.
// A pending request is a dirty bit, never a queued copy of an old title.
// The host must eventually service it or explicitly retire the view.
class Row {
public:
    Row(vise_handle_t binding, uint64_t view) : binding_(binding), view_(view)
    {
        live_ = binding.id && binding.generation && view;
    }

    void changed(uint64_t revision)
    {
        if (live_ && revision > revision_) {
            revision_ = revision;
            dirty_ = true;
        }
    }

    void want_art(uint64_t revision)
    {
        if (live_ && revision > wanted_) {
            wanted_ = revision;
            dirty_ = true;
        }
    }

    // The completion belongs to this view's private upload, never to a
    // picture slot. Submitting a copy does not make it ready for sampling.
    void completed(vise_handle_t binding, uint64_t view, uint64_t revision)
    {
        if (matches(binding, view) && revision == wanted_ && revision > ready_) {
            ready_ = revision;
            dirty_ = true;
        }
    }

    void retire() { live_ = false; dirty_ = false; }
    void retry() { dirty_ = live_; }

    template<class Read>
    std::optional<Display> present(Read read)
    {
        if (!live_ || !dirty_)
            return std::nullopt;
        dirty_ = false;
        const radio_frame_query query{sizeof(radio_frame_query), 1u, binding_, view_, revision_};
        radio_frame_pair pair{};
        pair.size = sizeof(pair);
        pair.version = 1u;
        const auto status = read(&query, &pair);
        if (!live_)
            return std::nullopt;

        Display out{};
        if (ready_ == wanted_)
            out.artwork = ready_;
        // A change inside read() has already scheduled another presentation.
        // Suppress the stale pair even if the provider returned success.
        if (status == VISE_OK && revision_ && pair.size == sizeof(pair) &&
            pair.version == 1u &&
            matches(pair.binding, pair.view) && query.revision == revision_ &&
            pair.revision == revision_ && pair.title_len && pair.title_len <= sizeof(pair.title) &&
            pair.artist_len <= sizeof(pair.artist))
            out.pair = pair;
        return out;
    }

private:
    bool matches(vise_handle_t binding, uint64_t view) const
    {
        return live_ && binding.id == binding_.id && binding.generation == binding_.generation &&
               view == view_;
    }
    const vise_handle_t binding_;
    const uint64_t view_;
    uint64_t revision_ = 0;
    uint64_t wanted_ = 0;
    uint64_t ready_ = 0;
    bool live_ = true;
    bool dirty_ = false;
};

void test_final_read()
{
    Row row(owner, 1u);
    auto current = track(1u, 1u, "A", "Alice");
    unsigned reads = 0;
    auto read = [&](const radio_frame_query* query, radio_frame_pair* out) {
        ++reads;
        return radio_frame_read(&current, query, out);
    };
    auto draw = [&]() {
        auto frame = row.present(read);
        CHECK(frame.has_value());
        return *frame;
    };
    row.changed(1u);
    row.want_art(1u);
    const auto first = row.present(read);
    CHECK(first && !first->artwork && first->pair.revision == 1u);

    row.want_art(2u);
    row.completed(owner, 1u, 1u); // Superseded upload.
    CHECK(draw().artwork == 0u);
    row.completed(owner, 1u, 2u);
    CHECK(draw().artwork == 2u);
    CHECK(!row.present(read));

    // There are no intervening draws. A delayed notification for a skipped
    // track must not roll the selected row back.
    const auto before = reads;
    for (uint64_t n = 2; n <= 4205; ++n)
        row.changed(n);
    row.changed(3u);
    current = track(1u, 4205u, "Last", "Band");
    const auto last = row.present(read);
    CHECK(last && last->artwork == 2u && last->pair.revision == 4205u);
    CHECK(reads == before + 1u && !row.present(read));
    CHECK(std::string_view(last->pair.title, last->pair.title_len) == "Last");
    CHECK(std::string_view(last->pair.artist, last->pair.artist_len) == "Band");

    row.changed(4206u);
    current = track(1u, 4206u, "B", "Bob");
    const auto raced = row.present([&](const radio_frame_query* query, radio_frame_pair* out) {
        const auto status = read(query, out);
        current = track(1u, 4207u, "A", "Alice");
        row.changed(4207u);
        return status;
    });
    CHECK(raced && !raced->pair.title_len && !raced->pair.artist_len);
    CHECK(draw().pair.revision == 4207u);
    row.retry(); // A failed draw can retry without another track change.
    CHECK(draw().pair.revision == 4207u);

    row.changed(4208u);
    CHECK(!draw().pair.title_len); // Metadata still belongs to 4207.
    current = track(1u, 4208u, "New", "");
    row.retry();
    const auto solo = row.present(read);
    CHECK(solo && solo->pair.title_len && !solo->pair.artist_len);
    CHECK(last->pair.title[0] == 'L'); // No borrowed provider storage.

    row.retry();
    CHECK(!row.present([&](const radio_frame_query* q, radio_frame_pair* out) {
        const auto status = read(q, out);
        row.retire(); // Phone takes focus while the provider runs.
        return status;
    }));
    row.retry();
    CHECK(!row.present(read));
    Row reopened(owner, 2u);
    reopened.changed(4208u);
    reopened.want_art(2u);
    reopened.completed(owner, 1u, 2u);
    const auto old = reopened.present(read);
    CHECK(old && !old->artwork && !old->pair.title_len);

    // A malformed provider response must never leak a partial pair.
    current = track(2u, 4209u, "New", "Artist");
    reopened.changed(4209u);
    const auto invalid = reopened.present([&](const radio_frame_query* q, radio_frame_pair* out) {
        const auto status = read(q, out);
        out->artist_len = sizeof(out->artist) + 1u;
        return status;
    });
    CHECK(invalid && !invalid->pair.title_len && !invalid->pair.artist_len);
}

void test_game_ui_boundary()
{
    auto runtime = std::make_unique<GameUiRuntime>();
    runtime->thread_ready = []() noexcept { return true; };
    runtime->radio_symbols_ok = true;
    runtime->radio_registry_ok = true;
    runtime->radio_ready = true;
    runtime->phone_ready = true;
    runtime->phone_events_ready = true;
    runtime->picture_override = true;
    const auto* api = make_game_ui_api(*runtime);

    // Leave one picture free for a phone app that arrives after the row.
    auto& pictures = runtime->pictures;
    for (std::size_t i = 0; i + 1 < pictures.size(); ++i)
        pictures[i].key = i + 1u;
    auto& station = runtime->radio_stations.front();
    station.id = 1u;
    station.icon_key = 1u;
    const uint64_t private_revision = pictures.size() + 1u;
    CHECK(api->radio_tile_set(api->ctx, station.id, private_revision) == VISE_ERR_NOT_FOUND);
    CHECK(api->radio_tile_set(api->ctx, 2u, 1u) == VISE_ERR_NOT_FOUND);

    Row row(owner, 1u);
    row.want_art(private_revision);
    row.completed(owner, 1u, private_revision);
    CHECK(!pictures.back().key);
    auto& icon = pictures.back();
    icon.key = pictures.size();
    icon.texture_hash = 11u;
    icon.width = icon.height = 128u;

    // With no bound home screen the API tracks the app for the next fill.
    uint32_t app = 0;
    CHECK(api->phone_app_add(api->ctx, "app", "App", icon.key, &app) == VISE_ERR_UNAVAILABLE);
    auto& entry = runtime->phone_apps.front();
    CHECK(app && entry.active && entry.id == app && entry.icon_key == icon.key);
    entry.pending_launches = 1u;
    auto current = track(1u, 1u, "A", "Alice");
    row.changed(1u);
    const auto frame = row.present([&](const radio_frame_query* q, radio_frame_pair* out) {
        return radio_frame_read(&current, q, out);
    });
    CHECK(frame && frame->artwork == private_revision && frame->pair.revision == 1u);
    row.retire();
    uint32_t opened = 0;
    CHECK(api->phone_app_poll(api->ctx, app, &opened) == VISE_OK && opened == app);
    CHECK(api->phone_app_poll(api->ctx, app, &opened) == VISE_OK && !opened);
    for (std::size_t i = 0; i < pictures.size(); ++i)
        CHECK(pictures[i].key == i + 1u);
    CHECK(station.icon_key == 1u && icon.texture_hash == 11u);
    game_ui_text_reset();
}
} // namespace

int main()
{
    test_final_read();
    test_game_ui_boundary();
    return 0;
}
