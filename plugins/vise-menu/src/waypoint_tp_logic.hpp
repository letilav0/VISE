#pragma once

#include <cmath>

// Portable rules for "Always Teleport to Waypoint". The trainer polls
// MAP::IS_WAYPOINT_ACTIVE / MAP::GET_WAYPOINT_COORDS every script tick and
// asks this header whether the player has just placed a new waypoint.
// No host calls live here.
namespace vise_menu::waypoint_tp {

// A waypoint pin moved by more than this distance counts as a new waypoint.
inline constexpr float kMovedEpsilonM = 1.0f;

struct Point {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

[[nodiscard]] inline bool finite_point(Point p) noexcept {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

// Last accepted waypoint sample. `valid` is false until the row has seen
// its first sample after being switched on.
struct Tracker {
    bool valid = false;
    bool active = false; // the last accepted sample had a waypoint
    Point point{};
};

struct Decision {
    bool trigger = false; // a newly placed waypoint was detected
    Tracker tracker{};    // tracker to keep after this tick
};

// `waypoint_active`: MAP::IS_WAYPOINT_ACTIVE this tick.
// `waypoint`: MAP::GET_WAYPOINT_COORDS this tick (only read when active).
// `busy`: a teleport is already pending; the new waypoint stays pending for
// a later tick instead of retargeting the running teleport mid-sweep.
//
// The first sample after the row is switched on only records the waypoint
// already on the map, so enabling the row never teleports by itself. A pin
// placed later (inactive -> active) or moved to another spot triggers once;
// holding the same pin does not retrigger on later ticks.
[[nodiscard]] inline Decision decide(const Tracker& previous, bool enabled,
                                     bool waypoint_active, Point waypoint,
                                     bool busy) noexcept {
    Decision out{};
    out.tracker = previous;
    if (!enabled) {
        out.tracker = Tracker{};
        return out;
    }
    if (!waypoint_active) {
        out.tracker.valid = true;
        out.tracker.active = false;
        return out;
    }
    if (!finite_point(waypoint)) {
        // An active pin with unreadable coordinates: wait for a valid sample.
        return out;
    }

    bool is_new = false;
    if (previous.valid && previous.active) {
        const float dx = waypoint.x - previous.point.x;
        const float dy = waypoint.y - previous.point.y;
        const float dz = waypoint.z - previous.point.z;
        is_new = (dx * dx) + (dy * dy) + (dz * dz) >
                 (kMovedEpsilonM * kMovedEpsilonM);
    } else if (previous.valid && !previous.active) {
        is_new = true; // a pin was placed after the map had none
    }
    // else: first sample since the row was switched on; seed only.

    if (is_new && busy) {
        return out; // keep the previous tracker so the pin is picked up later
    }

    out.tracker.valid = true;
    out.tracker.active = true;
    out.tracker.point = waypoint;
    out.trigger = is_new;
    return out;
}

} // namespace vise_menu::waypoint_tp
