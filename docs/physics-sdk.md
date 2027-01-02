# Physics Observation & Safe Prop Control SDK (GTA VI 1.0.2.1)

This guide documents VISE's supported single-player physics observation and exclusive prop control APIs for **GTA VI 1.0.2.1** (C++20 SDK `sdk/include/vise_game.hpp` + Luau `vise.physics`), addressing [issue #734](https://github.com/letilav0/VISE/issues/734).

## Supported Host & SDK Versions

| Layer | Minimum Version | Header / Surface | Notes |
| :--- | :--- | :--- | :--- |
| Public C ABI | `VISE_ABI_MAJOR == 1`, `VISE_ABI_MINOR >= 1` (`1.13` current) | [`sdk/include/vise.h`](../sdk/include/vise.h) | Native invocation (`invoke_native`) and script tick callbacks (`register_tick`) |
| C++20 Game SDK | VISE 1.4.0+ | [`sdk/include/vise_game.hpp`](../sdk/include/vise_game.hpp) | `vise::game::Physics`, `vise::game::PhysicsSnapshot`, `vise::game::PropControlLease` |
| Luau Runtime | VISE 1.4.0+ (`vise-luau.asi`) | `vise.physics` | Script-tick snapshot, forces/velocities, and cross-script exclusive leases with hot-reload/unload cleanup |

### Public ABI Boundary & Safety Guarantees

- **Zero raw game pointers across the ABI:** VISE plugins interact exclusively through 16-byte `vise::NativeHandle` handles and by-value `PhysicsSnapshot` structs on the game's script tick thread. Internal RAGE physics solver/body pointers are intentionally never returned across `vise.h`.
- **Unambiguous observation states:** Every tick snapshot classifies the target into one of four explicit `PhysicsSnapshotStatus` values instead of silently returning zeroed vectors:
  - `ok` — Entity exists, has a live physics body (`ENTITY::DOES_ENTITY_HAVE_PHYSICS == true`), and transform + linear/angular velocities + speed all read cleanly as finite floats.
  - `absent` — Handle is invalid (`{0, 0}`) or `ENTITY::DOES_ENTITY_EXIST` returned `false` (entity was deleted or despawned).
  - `no_physics_body` — Entity exists, transform is valid, but `ENTITY::DOES_ENTITY_HAVE_PHYSICS` returned `false`.
  - `unreadable` — Host/natives are unavailable (e.g., off script tick), a required native call failed, or a transform/velocity came back non-finite (`NaN`/`Inf`).
- **Binary-verified 1.0.2.1 native ABI details handled automatically:**
  - `ENTITY::GET_ENTITY_VELOCITY` (`0x27306B56B7FA2D4E`) takes `(Entity, i32 bone_index = -1)` for root entity velocity.
  - `ENTITY::APPLY_FORCE_TO_ENTITY_CENTER_OF_MASS` (`0xACCB24C8CE258313`) skips legacy slot `+0x28`; `Physics::apply_force_center_of_mass()` automatically inserts the required `uint64_t{0}` padding cell so `is_direction_rel`, `is_force_rel`, and `high_force` land at the exact expected offsets.
  - `OBJECT::CREATE_OBJECT` (`0x62D7F2A8EC299D67`) skips legacy slot `+0x28`; `Object::create_object()` inserts the padding cell automatically.
  - `OBJECT::DELETE_OBJECT` / `ENTITY::DELETE_ENTITY` require a 16-byte aligned 16-byte handle buffer (the game zeros all 16 bytes with `vmovups`); `Object::delete_object()` and `Entity::delete_entity_safe()` enforce `alignas(16)`.

---

## C++20 SDK Reference (`vise::game::Physics` & `PropControlLease`)

### 1. Read-Only Per-Tick Observation

```cpp
#include <vise_game.hpp>

void on_tick(vise::Host host, vise::NativeHandle prop, uint64_t tick_seq) {
    vise::game::Physics physics(host);
    const vise::game::PhysicsSnapshot snap = physics.observe(prop, tick_seq);

    switch (snap.status) {
    case vise::game::PhysicsSnapshotStatus::ok:
        // Safe to read snap.position, snap.rotation_rad, snap.linear_velocity,
        // snap.angular_velocity, snap.speed, snap.mass, snap.center_of_mass_offset,
        // snap.is_static, snap.is_in_air, snap.collision_disabled, snap.collided_anything.
        break;
    case vise::game::PhysicsSnapshotStatus::absent:
        // Entity is gone / deleted.
        break;
    case vise::game::PhysicsSnapshotStatus::no_physics_body:
        // Entity exists, no active physics body yet.
        break;
    case vise::game::PhysicsSnapshotStatus::unreadable:
        // Host/natives unavailable or non-finite reading; skip this tick.
        break;
    }
}
```

### 2. Exclusive Control Lease & Safe Release (`PropControlLease`)

`vise::game::PropControlLease` enforces exclusive single-player control over one prop with bounded TTL leases, safe restoration of pre-control state, and deterministic cleanup even after a lost reply or plugin unload:

1. **Acquire:** `lease.acquire(inv, prop, owner_token, now_ms, ttl_ms, delete_on_release, &err)`
   - Refuses with `PropLeaseError::already_held` if another owner currently holds an unexpired lease.
   - Observes the prop first (`entity_absent` / `no_physics_body` / `unreadable` fail cleanly with no side effects).
   - Saves pre-control `is_static` and `collision_disabled` flags, claims script mission ownership (`SET_ENTITY_AS_MISSION_ENTITY`), activates physics (`PHYSICS::ACTIVATE_PHYSICS`), and marks dynamic (`ENTITY::SET_ENTITY_DYNAMIC(..., true)`).
2. **Renew:** `lease.renew(owner_token, lease_id, now_ms, ttl_ms, &err)`
   - Extends the lease deadline only if `owner_token` and `lease_id` match and the lease has not expired.
3. **Tick Watchdog:** `lease.tick(now_ms)`
   - Call once per script tick. If `now_ms >= expires_ms` (e.g., lost reply / stalled controller) or the prop disappeared, `tick()` automatically releases the lease, restores original physics state, optionally removes the prop, and returns a `PropReleaseReport`.
4. **Release & Unload Cleanup:** `lease.release(delete_prop)` / `~PropControlLease()`
   - Idempotent: clears `pending_work`, zeroes linear and angular velocity, restores collision/gravity/dynamic/frozen state, optionally deletes the prop via 16-byte aligned deletion, and verifies `ENTITY::DOES_ENTITY_EXIST == false`.
   - `PropReleaseReport` confirms `{ released, pending_work_cleared, state_restored, prop_removed, verified_absent }`.
   - Destroying the lease during `vise_plugin_shutdown` automatically runs `release(delete_on_release)`.

See the complete minimal plugin in [`examples/cpp-physics-prop-control/`](../examples/cpp-physics-prop-control/README.md).

---

## Luau Stdlib Reference (`vise.physics`)

Every function runs on the script tick thread and takes a 16-byte entity handle string. Exclusive leases acquired via `vise.physics.lease_acquire` are tracked across all loaded Luau scripts and **automatically released (with state restored and optional deletion) on TTL expiry, script hot-reload, or unload**.

```lua
-- Observe entity physics state on each tick:
-- snap.status is "ok" | "absent" | "no_physics_body" | "unreadable"
local snap = vise.physics.snapshot(entity)
if snap.status == "ok" then
    print(snap.pos.x, snap.velocity.z, snap.mass, snap.is_in_air)
end

-- Direct body / force helpers (1.0.2.1 ABI-safe):
vise.physics.activate(entity)
vise.physics.reset(entity)
vise.physics.set_dynamic(entity, true)
vise.physics.set_velocity(entity, 0, 0, 12.0)
vise.physics.set_angular_velocity(entity, 0, 0, 1.5)
vise.physics.apply_force(entity, 1, 0, 0, 25.0)
vise.physics.apply_force_com(entity, 1, 0, 0, 25.0)

-- Exclusive control lease with TTL (ms, default 2000, max 60000) and optional auto-delete:
local lease_id, err = vise.physics.lease_acquire(entity, 2000, true)
if lease_id then
    vise.physics.lease_renew(lease_id, 2000)
    local info = vise.physics.lease_status(lease_id)
    local report = vise.physics.lease_release(lease_id, true)
    -- report = { released = true, pending_work_cleared = true,
    --            state_restored = true, prop_removed = true, verified_absent = true }
end
```
