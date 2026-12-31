#ifndef VISE_TEST_RADIO_FRAME_FIXTURE_H
#define VISE_TEST_RADIO_FRAME_FIXTURE_H

/* Test-only C provider for an already bound wheel row. No SDK exports.
 * A binding belongs to one station. Reopening the wheel changes the view.
 * Advance revision on a track change or a metadata edit, even for A/B/A.
 * A request carries no borrowed strings and grants no station ownership. */
#include <vise.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct radio_frame_query {
    uint32_t size;
    uint32_t version;
    vise_handle_t binding;
    uint64_t view;
    uint64_t revision;
} radio_frame_query;

typedef struct radio_frame_pair {
    uint32_t size;
    uint32_t version;
    vise_handle_t binding;
    uint64_t view;
    uint64_t revision;
    uint32_t title_len;
    uint32_t artist_len;
    char title[384];
    char artist[384];
} radio_frame_pair;

/* One synchronous copy of both UTF-8 fields. The caller owns the result.
 * Only the fixture uses a radio_frame_pair as the provider's user data. */
vise_status_t VISE_CALL radio_frame_read(
    void *user, const radio_frame_query *query, radio_frame_pair *out);

#ifdef __cplusplus
}
#endif
#endif
