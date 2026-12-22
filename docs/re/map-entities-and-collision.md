# Static map entities and collision in GTA VI 1.0.2.1

The warehouse at `(-6414.08, 4121.82, 20.8877)` has three relevant stock resources. Its HD entity is in map slot **2879**, its LOD parent is in map slot **2963**, and its shell collision is in **`tw10_06_11.#bn`**, bounds slot **2085**. The bounds resource contains an independent world-space collision mesh. Hiding or removing the HD entity can leave that mesh collidable.

## Build and evidence

The executable inspected was `game_scarlett_master.exe` with PE image base `0x140000000`, `SizeOfImage = 0x0B06D000`, `TimeDateStamp = 0x6AF783D4`, and SHA-256 `e95020b2fa4a721db3df59fdecf75621730ac559d8835252f6c3b658d5a08993`. Addresses below are RVAs. Resource offsets refer to decoded bytes with the RSC8 file header removed. OpenRAGE 0.9.0 read the stock RPF9 data. The checks used PE bytes, x64 instructions, decoded Meta records and decoded collision vertices. In-game physics and unload/reload were outside these offline checks.

### Warehouse resources

All paths start at `levels.rpf/levels/americas/map/environment/island_01/lo_lowlands/tw10/`.

| Resource | Archive entry | Stock identity |
|---|---|---|
| HD placement | `tw10_metadata.rpf/entries/002879_f7fe3c8f0050d615.#map`, offset `0xA9C000` | `tw10_06_hd_11_68_100`, JOAAT `0x615B233D`, hash64 `0xF7FE3C8F0050D615`, entity 39 of 64 |
| LOD placement | `tw10_metadata.rpf/entries/002963_fee60b4e57749f13.#map`, offset `0xB4A000` | map JOAAT `0x2FD58EAB`, hash64 `0xFEE60B4E57749F13`, entity 24 of 25 |
| HD archetypes | `tw10_metadata.rpf/entries/003025_ce8f65c644e00925.#typ` | `CBaseArchetypeDef` at system `0x64A0`, model `0x9EA1DFD3CB9BC52B` |
| HD drawable | `tw10_merged.rpf/tw10_06_wrhsshell_hd.#dr`, slot 1461 | JOAAT `0x60E0F33F`, hash64 `0x9EA1DFD3CB9BC52B` |
| Shell collision | `tw10_merged.rpf/tw10_06_11.#bn`, offset `0x1B04D000` | JOAAT `0x77395FE9`, hash64 `0xE2825A36A66DA1F0`, 655,360 decoded system bytes |

HD entity 39 has an identity rotation, unit scale, and `parentIndex = 24`. The LOD map is listed in the HD map's `hash_86AAB4BF` array. The HD map's own row 24 is a different object, at `(-6535.111, 3969.8696, 11.268682)`. Row 24 of slot 2963 has the warehouse transform, archetype `0xEB14833E`, model hash `0x6AFEBEA520F0F0CB` and one child. Its own parent index is 1. In `tw10_metadata.rpf/tw10_06.#typ`, its archetype names `0xC6D54A6A8BA492B7` as a drawable dictionary used by multiple archetypes. Replacing that entire dictionary can affect other buildings.

The stock `tw10_06.#map` is a separate map with an empty entity array. The HD map also has an empty `physicsDictionaries` array. The HD archetype's `physicsDictionary` field at `+0x78` contains `0x60E0F33F`, the same name hash as the archetype. The shell's independent bounds resource has identity `0xE2825A36A66DA1F0`. Use the bounds asset's identity when authoring its replacement.

### Layout and collision proof

| Structure | Verified offsets and values |
|---|---|
| Meta resource root | `+0x38` points to the block descriptors, `+0x4C` is the block count. Descriptors are 16 bytes with type at `+0`, byte length at `+4`, and data pointer at `+8`. `0x04E95360` walks them. `0x04E95B70` resolves a Meta reference using a one-based block number (bits 0–19) and a byte offset (bits 20–55). |
| HD `CMapData` | Block 1, type `0xD3593FA6`, system `0x2460`, size `0x460`. Name hash32 and hash64 are at `+0x08` and `+0x10`. `+0xD0` references the entity pointer array in block 7 at system `0x28C0`. The count and capacity at `+0xD8/+0xDA` are both 64. |
| HD `CEntityDef` | Block 4, type `0xCE501483`, stride `0x90`. Entity 39 begins at `0x1650`. Model hash64 is at `+0x20`, position at `+0x38`, archetype hash32 at `+0x44`, and signed 16-bit LOD parent index at `+0x5C`. The LOD record with the same position begins at `0xB330` in slot 2963. |
| Drawable | `+0x30/+0x40` are render AABB min/max. At the HD transform they give about `(-6438.798, 4100.556, 15.371)` to `(-6389.459, 4142.945, 26.412)`. Drawable `+0xB0` points to per-geometry render metadata, whose editing path is in `scripts/stream-prop/drawable_write.py`. |
| Static composite root | `tw10_06_11.#bn` starts with bound type byte `06` at `+0x10`. AABB max/min are at `+0x20/+0x30`. The world-space box is `(-6438.815, 4100.554, 15.685)` to `(-6389.412, 4142.983, 26.406)`. `+0x70` is the child-pointer array (`0x50099C40`), `+0x78` points to the transform at `0x50099BB0`, and the active child count at `+0x9A` is 1. The first pointer is `0x500999F0` and the transform is identity. |
| Static mesh child | The bound at system `0x999F0` has type byte `05` at `+0x10`. Its packed vertex pointer at `+0xB0` is `0x50081DA0`, with 12,992 signed XYZ triplets (count at `+0xD0`). Applying the per-axis quantization at `+0x90` and origin at `+0xA0` reproduces world extrema `(-6438.814, 4100.556, 15.741)` to `(-6389.413, 4142.982, 26.405)`. The polygon table pointer and count are at `+0x88` and `+0xD4` (19,396 16-byte records). |

The one-child composite, identity transform and decoded mesh footprint identify the shell resource independently of the placement and render bounds. The build's bound traversal confirms the layout. At `0x00A83F67`, `80 79 10 06` tests composite type 6, `0x00A83F6D` reads the count at `+0x9A`, `0x00A83F79` reads the child array at `+0x70`, and `0x00A83F88` / `0x00A83F8E` read the child box. The decoded bounds SHA-256 is `83479d0978e3d3d244112e6a9e40d6d0d5db66381fab63213205d21a8452d73f`. Other nearby bounds should stay in place unless a separate probe identifies geometry that needs editing.

## Engine paths

| Path | Binary evidence |
|---|---|
| `CMapDataStore`, labeled `MapDataStore` in the image | Constructor `0x05BECA30`; store `0x0A024230`, vtable `0x061D07F0`. At `0x05BECA43`, `41 B8 49 00 00 00` supplies file type `0x49`. At `0x003E35C4` the vtable's `+0x40` operation resolves a local slot through `0x04DA24A0` and then clears its first pointer. |
| `StaticBoundsStore`, labeled `StaticBounds` | Constructor `0x01E0D790`; store `0x0AAD3DA0`, vtable `0x061D0050`. At `0x01E0D7D2`, `48 B9 2F 00 00 00 06 00 00 00` supplies expected resource version `0x2F` and type `0x06` to adjacent dwords at store `+0x2C/+0x30`. Bounds slot lookup is `0x003B530`; `0x00A83F00` follows the first pointer in the slot and queries bounds-store spatial data at store `+0xB0`. `0x023D6A90` checks streaming state and invokes the bounds-side update via `0x0100DAC0`. |
| Model info and placed entity lookup | Model lookup `0x000BF810` reaches model-info-by-index `0x04E929D0`. At `0x027619D3` the hide path follows entity `+0x20` to model info and at `0x027619E5` compares the 64-bit model hash at model info `+0x60`. It obtains the candidate box from `0x04F412B0` and checks the hide sphere. This is a world-entity path usable without first supplying a script object handle. The concrete `CBuilding` class and pool identity are unverified. |
| Physics instance and material lookup | `0x04953240` resolves a physics handle through the level pointer at `0x0ABBF348`. It uses the low 16 bits for a 16-byte entry in the array at level `+0x28` and compares its generation at entry `+0x08` to the next 16 bits. It follows the instance through `+0x08` and the resulting object's `+0x20` to the root bound. `0x0495328B` and `0x049532A2` validate the composite type and child index, and `0x049532AB` reads the child array. This identifies the physics instance and child lookup used by material queries. Full `CPhysics` / `phLevelNew` ownership and a synchronized static-instance removal entry point remain unverified. |

Both streaming module vtables have `0x00004870` at `+0xC8`, whose `B0 01 C3` selects 64-bit names. The base extension resolver `0x0056EE50` maps `zbn` / `#bn` to `0x06`. Its callback `0x055AA770` maps `zmap` / `#map` to `0x49` and `ztyp` / `#typ` to `0x4A`. MapTypesStore itself is at `0x07C21AC8` with vtable `0x061D0ED0` and constructor `0x05BB1EE0`. [RAGE9 VFS and MapTypesStore reference](../re-deep/rage9-fidevice-vfs-1.0.2.1.md)

### Native coverage

| Native or family | What the 1.0.2.1 path can do |
|---|---|
| `ENTITY::CREATE_MODEL_HIDE` / `CREATE_MODEL_HIDE_EXCLUDING_SCRIPT_OBJECTS` | Handlers `0x03C06BC0` / `0x03C06B50`, implementations `0x03C35920` / `0x03C35A10` and shared path `0x03C35990`. They take packed position, radius and the full 64-bit model key at script argument offset `+0x18`. Use `0x9EA1DFD3CB9BC52B` for the HD element and `0x6AFEBEA520F0F0CB` for the LOD parent. The independent stock bounds can remain after a hide. |
| `ENTITY::REMOVE_MODEL_HIDE` | Handler `0x03C11140` calls `0x03C299B0`, then `0x02762220`. This removes the hide rule and restores the affected model. |
| Entity collision setters | `SET_ENTITY_COLLISION` handler `0x03C134D0` passes a 16-byte handle to `0x03C27BA0`, which resolves it through `0x007BA630` before operating on the entity. `SET_ENTITY_COMPLETELY_DISABLE_COLLISION` and `SET_ENTITY_NO_COLLISION_ENTITY` are also entity-handle operations. The warehouse's independent world bound has no corresponding script entity handle. |
| `STREAMING::REQUEST_COLLISION_AT_COORD` / `REQUEST_ADDITIONAL_COLLISION_AT_COORD` | Handlers `0x04469E80` / `0x0445C680` reach `0x0446BD00` and `0x00C1B9E0`. They request collision around a position. `REMOVE_IPL_HASH` and `_UNLOAD_IPL_HASH` reach the IPL state-3 operation at `0x023D75C0`, which acts on a whole IPL hash. An IPL transition gives no per-building or per-bound-child control. |
| `INTERIOR::*` | `GET_INTERIOR_FROM_COLLISION` at `0x03E93280` calls `0x0196E550` with a position and returns an interior ID. Interior activation, disabling and entity-set operations target an interior or set. |
| `PHYSICS::*` / `MAPDATA::*` | `_GET_MATERIAL_ID_FROM_BOUND_HANDLE` at `0x04952B20` reads material from a physics result through `0x04953240`. It provides a way to identify a hit. The remaining catalogued physics functions act on entity physics, ropes or constraints. There are no `MAPDATA::` entries in `profiles/natives.1.0.2.1.json`. |

A runtime mutation would have to prove how to detach collision under the physics scene's synchronization, invalidate spatial and streaming references, and restore it during stream-in, stream-out and mod unload. The verified lookup functions give access to data owned by those systems. VISE uses archive-mount replacement for these two resource types.

## Publishing loose replacements

1. Extract the HD map, LOD map and bounds from a local 1.0.2.1 install into a scratch directory. OpenRAGE's virtual path lookup resolves `tw10_metadata.rpf/tw10_06_hd_11_68_100.#map` by hash. Slot 2963 can be opened by its `entries/` path above. For example, with PowerShell variables for the game, scratch and archive paths:

   ```powershell
   $region = 'levels.rpf/levels/americas/map/environment/island_01/lo_lowlands/tw10'
   openrage --game $game xml "$region/tw10_metadata.rpf/tw10_06_hd_11_68_100.#map" -o "$scratch/hd.xml"
   openrage --game $game xml "$region/tw10_metadata.rpf/entries/002963_fee60b4e57749f13.#map" -o "$scratch/lod.xml"
   openrage --game $game extract "$region/tw10_merged.rpf/tw10_06_11.#bn" -o $scratch
   ```

2. In a GTA VI Meta writer, remove or replace HD entity 39. Preserve the map identity, other entities, external LOD links, typed block lengths and references. When compacting entity arrays, rebuild all affected LOD indices and child counts. Handle LOD entity 24 separately. Its stock filename stem is unresolved here, so use the LOD model hide at the same position if you only have the hash-named extract. A file named `002963_fee60b4e57749f13.zmap` would hash as that literal stem.
3. Use a Scarlett-compatible bounds writer to remove or replace the warehouse mesh in `tw10_06_11`. Rebuild the composite, collision acceleration data, child tables and transforms together. Retain the stock exterior and adjacent bounds assets. Avoid supplying a zero-byte bound or editing a child count in isolation.
4. Export engine-ready loose `RSC8` resources with their stock resource version. A decoded archive payload from `openrage extract` and an XML export both need conversion. For custom uncompressed exporters, [rsc8.py](../../scripts/stream-prop/rsc8.py) wraps already serialized system and graphics data, preserving the version nibbles supplied by the author. A writer must preserve the resource's pointer bases, pages and format-specific records.
5. Install the two files below before launching the runner. Add a LOD map replacement when you have its stock basename or use the LOD hide. Players can keep each pair together in a mod pack subdirectory, with their installed `levels.rpf` left intact.

   ```text
   mods/stream/warehouse-garage/tw10_06_hd_11_68_100.zmap
   mods/stream/warehouse-garage/tw10_06_11.zbn
   ```

6. Look for `[stream:intercepted_at_mount]` for each replacement. A `[stream:sync_error]` about the stock hash64 or RSC8 version means VFS forwarded the stock handle. Restart the runner when installing, removing or changing either file. In-game validation should cover approach at HD and LOD distances, foot and vehicle collision around the old walls and roof, the retained ground, and a leave/return trip that streams the area out and back in.

### VFS mount behavior

The existing `RawStreamer` singleton at `0x07BC7FC0` (primary vtable `0x0631CDD0`) binds the loose filenames with slot `+0x2A8`. `strPackfileManager::RegisterStreamingFile` at `0x0258E220` is the only patched endpoint in this path. Installation verifies its exact 16-byte prologue, `41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 48`. `fiCollection::GetCollection` at `0x04EFC9F0` resolves both collections so VFS can compare the candidate handles before forwarding.

For `0x49` and `0x06`, VFS requires the same type, nonzero 64-bit name hash and RSC8 version. It checks the collection vtable targets at `+0x308/+0x318` against RawStreamer `0x000F63B0/0x02A89A40` and packfile `0x05523DB0/0x04EFCA60`. At `0x0258E292` the engine derives the version from the low nibble of each descriptor word, with the system nibble as the high half. That check precedes the engine's slot registration. An invalid descriptor leaves the stock handle in use.

VFS installs these files as replacements when the corresponding stock archive entry registers. Ordinary map and bounds files skip both add-on registration and late rebinding. The only exception for new bounds is an explicitly named [private interior resource](../vfs-modding-guide.md#collision-for-one-interior-placement) registered during startup. The generic `SetObjectHandle` routine at `0x05561790` writes a streaming handle. It does not rerun the store's resource registration and world activation paths. Registration itself may hit `int3` at `0x0258E3B2` when invoked on an already loaded slot. Offline tests cover both file types, missing and incompatible resource metadata, hash64 matching, an `addon/` directory, the late-rebind guard and registration failure. VFS validates routing metadata. A mod author still needs a correctly serialized GTA VI payload.
