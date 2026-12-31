#include "radio_frame_fixture.h"

_Static_assert(sizeof(radio_frame_query) == 32, "query layout");
_Static_assert(sizeof(radio_frame_pair) == 808, "pair layout");

vise_status_t VISE_CALL radio_frame_read(
    void *user, const radio_frame_query *query, radio_frame_pair *out)
{
    const radio_frame_pair *current = (const radio_frame_pair *)user;
    if (!current || !query || !out)
        return VISE_ERR_INVALID_ARG;
    if (query->size != sizeof(*query) || query->version != 1u ||
        current->size != sizeof(*current) || current->version != 1u ||
        out->size != sizeof(*out) || out->version != 1u)
        return VISE_ERR_ABI_MISMATCH;
    if (!query->binding.id || !query->binding.generation || !query->view || !query->revision)
        return VISE_ERR_INVALID_ARG;
    if (current->binding.id != query->binding.id ||
        current->binding.generation != query->binding.generation ||
        current->view != query->view || current->revision != query->revision)
        return VISE_ERR_UNAVAILABLE;
    if (!current->title_len || current->title_len > sizeof(current->title) ||
        current->artist_len > sizeof(current->artist))
        return VISE_ERR_INVALID_ARG;
    *out = *current;
    return VISE_OK;
}
