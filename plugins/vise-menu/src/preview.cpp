#include "preview.hpp"
#include "preview_data.hpp"

namespace vise_menu::art {
Picture vehicle(uint64_t model, bool variant) {
    return {lookup(cars, model), Style::Photo, variant ? "BASE MODEL" : nullptr};
}
Picture animal(uint64_t model) {
    return {lookup(animals, model), Style::Photo, "SPECIES"};
}
Picture object(uint64_t model) {
    return {lookup(props, model), Style::Icon, "ITEM ICON"};
}
Picture inventory_icon(uint32_t item) {
    return {lookup(inventory, item), Style::Icon};
}
Picture clothing(uint32_t item) {
    if (const auto photo = lookup(styles, item)) return {photo, Style::Icon};
    if (const auto ink = lookup(tattoos, item)) return {ink, Style::Ink};
    return {lookup(categoryIcons, item), Style::Icon, "CATEGORY ICON"};
}
} // namespace vise_menu::art
