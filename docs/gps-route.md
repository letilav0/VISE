# GPS route

`VISE::_START_GPS_ROUTE` draws a route the way a story mission does: in one of the game's GPS slots, in its own colour, to a point or an entity, without touching the player's waypoint. `VISE::_START_GPS_ROUTE_TO_BLIP` draws the same route to a blip, and is the one to use when the target should show its distance (see [below](#to-a-blip-with-the-distance)).

```lua
local COLOR_OBJECTIVE = 0x0490DEB3 -- a mission's pink
local NO_ENTITY = string.rep("\0", 16)
local SLOT = 2
local x, y, z = 120.0, -840.0, 31.0 -- the target point
local requested = false

vise.on_tick(function()
    if requested then
        return
    end
    requested = true
    local dispatched = vise.native.call("VISE::_START_GPS_ROUTE", "i32,u32,u32,v3,h->i32",
                                       SLOT, COLOR_OBJECTIVE, 0, x, y, z, NO_ENTITY)
    if dispatched == 0 then
        vise.log("The GPS route request did not complete")
    end
end)

-- later, also from a tick:
-- vise.native.call("PATH::_STOP_ROUTE_IN_GPS_SLOT", "i32->", SLOT)
```

- `slot`: the GPS slot, 0 to 255. Stop the route with `PATH::_STOP_ROUTE_IN_GPS_SLOT`. Slot 0 is the player's waypoint; a mod's own route keeps out of it.
- `colour`: a HUD colour hash (`COLOR_OBJECTIVE` `0x0490DEB3` is a mission's pink). 0 keeps the game's default.
- `flags`: the params' flag word (title scripts pass 1, 4, 9 or 11). 0 keeps the default.
- `x, y, z`: the target point, used when `entity` is 16 zero bytes or gone.
- `entity`: a 16-byte entity handle the route follows, or 16 zero bytes.
- Returns `1` when the game start call completes and `0` if VISE could not complete the initialization or start call. The game supplies no route status. A slot outside 0 to 255 or a build without `VISE::_START_GPS_ROUTE` raises a Luau error.

Both natives run on the game script thread like every native.

## To a blip, with the distance

The game draws a distance at a blip, on the compass and under its mark in the world, when the blip is the target of the route in **GPS slot 1**, or the player's own destination. With the game's **Compass** HUD setting on the minimap shows no distance, so without one of the two there is none at all. A route to a point or an entity has no blip as its target: `VISE::_START_GPS_ROUTE` brings no distance in any slot.

```lua
local STYLE_OBJECTIVE = 0x1857A152
local COLOR_OBJECTIVE = 0x0490DEB3
local KEEP_DISTANCE = 0x11FE3AE6 -- see below
local SLOT = 1 -- the distance is drawn for this slot only

-- from a tick:
local blip = vise.native.call("MAP::BLIP_ADD_FOR_COORDS", "u32,v3->i32", STYLE_OBJECTIVE, x, y, z)
vise.native.call("MAP::BLIP_ADD_MODIFIER", "i32,u32->b", blip, KEEP_DISTANCE)
vise.native.call("VISE::_START_GPS_ROUTE_TO_BLIP", "i32,u32,u32,i32->i32", SLOT, COLOR_OBJECTIVE, 0, blip)

-- later: the route first, then the blip
-- vise.native.call("PATH::_STOP_ROUTE_IN_GPS_SLOT", "i32->", SLOT)
```

- `blip`: the blip's id, not 0. The route's end follows the blip: moving it with `MAP::SET_BLIP_COORDS` needs no new route.
- `slot`, `colour`, `flags` and the return value are those of `VISE::_START_GPS_ROUTE`.
- Slot 1 is the slot of the game's missions: keep out of it while one runs. The player's own waypoint is slot 0, and both routes show side by side.
- The distance is the straight line from the player to the blip, not the route's length.
- The distance shows once the game has a route. With the blip right at the player there is none yet; it comes as the player drives off.
- Near the target the game moves the mark from the compass into the world, for the objective style between 90 and 80 m in a car. That style shows no distance from there on; the modifier `0x11FE3AE6` keeps it.

The other way is the player's own destination: `MAP::_PLAYER_ADD_ROUTE_TO_BLIP(0, blip)` or `GameUI.map.destination.set_blip(blip)` (see [game-ui-framework.md](game-ui-framework.md)). It takes the place of a waypoint the player has set and uses the destination's look instead of a colour of the mod's.

## How it works (1.0.2.1)

`PATH::_START_SCRIPTED_GPS_ROUTE` takes a reference to a script struct whose target is a typed script object: the object's header points at a type descriptor with the type's hash at `+0x10`. Luau can build neither, so VISE fills the params through `PATH::_INIT_SCRIPTED_GPS_ROUTE_PARAMS`, then writes the slot (`+0x08`), colour (`+0x1C`), flags (`+0x20`) and a target object of the "point or entity" type (`0x97EAD593B2EF6F44`, the point read at `+0x08` with an aligned move, the entity at `+0x18`). The game copies the target while it starts the route, so nothing has to outlive the call.

`VISE::_START_GPS_ROUTE_TO_BLIP` hands over a target of the "blip" type instead (`0x9AC0DF4C4726D556`, handled at RVA `0x03C22AB1`): the blip's id at `+0x08` and a flag word at `+0x0C`. The flag word is 5, as the game's mission script passes it: bit 0 takes the route's end from the blip at every update, bit 2 reports a blip that is gone. The distance text asks for GPS slot 1's target and compares its blip id with its own (RVA `0x0224C980`).

Offered on `1.0.2.1` when both PATH natives are in the native map.
