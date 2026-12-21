# GTA VI Xbox Series `1.0.2.1` - Model Swaps Before Creation: Peds, Vehicles, Looks, Lights and What Breaks Missions (In-Game Verified)

What we learned while building a Rainbomizer-style randomizer ([Raindomizer GTA VI](https://github.com/NWeyrichR/Raindomizer-GTA-VI)) as a VISE `.asi` plugin. Build `1.0.2.1` (`game_scarlett_master.exe`), offline single player, sessions 2026-12-12 to 2026-12-20, VODKA v0.4.13 with VISE `vise_core` 0.7.1. "RVA" is a title-image RVA (`image+X` = module base plus X). Hooks were VISE entry detours (`register_hook`) unless a row says otherwise. Every row says how it was checked: **called and read back**, **seen on screen** or **read from memory**. Rows marked *static* come from disassembly only.

---

## Hazards at a glance

| Action | Result | Verified |
| :--- | :--- | :--- |
| Swapping Lucia/Jason's model when the game builds them outside a cutscene | **New game never finished loading**: the prologue rebuilt them 36 times on the loading artwork. | Seen on screen and in our creation counter |
| Swapping kind `0x5` (mission/script) vehicle requests on path 2 (`+0x012BA300`) at mission start | **Crash** at `+0x01A013BF` (a lookup of a linked entity) at the start of every mission. | Crash seen |
| Swapping the boats a mission's anim scene creates (same class: `dinghy` to `kayak`, `bombora`, `squalo`, `dibnah`) | **The swapped boat never spawns.** The scene asks again and again (about 1600 requests a minute); the mission fails, and a retry **hangs on the loading artwork**. | Seen on screen, request log |
| Swapping a mission boat into a pool float (`inflatableflamingo`, `pontoon`) | Spawns, but the mission fails ("the boat does not exist"). | Seen on screen |
| Answering the original model from `GET_ENTITY_MODEL` for every vehicle of a swapped-in model, also while loading | **Loading hung** for over 2 hours; the hook answered about 112 000 times. | Seen on screen and in our counter |
| Bone matrix copy at `+0x04D9D730` with an invalid source (bone index -1 after a model swap) | **Crash** during loading. | Crash log |
| Bone transform by index at `+0x04F64AC0` with index `0xFFFFFFFF` | **Crash** (`+0x04F64ACA`). | Crash log |

---

## 1. Ped creation: one place to swap the model

| Item | RVA | Finding | Verified |
| :--- | :--- | :--- | :--- |
| `BUILD_PED` | `0x00DC3FB0` | Builds a ped from a model index in `ecx`. Only two direct callers: `+0x00DC3F9C` (in ped.W) and `+0x024A65E8` (in `+0x024A6520`). | *static* (call search) |
| ped.W | `0x00DC3F60` | `rcx` = an item; the model index is the low bits of `u32 [item+0x0C]`, and the look block starts at `item+0x54`. Writing another loaded ped model's index there before `BUILD_PED` gives that model. Ambient, scenario, mission and cutscene peds all came through here. | Seen on screen, over 5000 swaps in one session |
| second caller | `0x024A6520` | `ecx` = model index. In our sessions it was never called for ambient or mission peds (0 calls), only for some wanted-level police. | Read back (call counter) |
| ped model loaded | `0x005F30E0` | `u8 f(u32 model)`: ped.W's own check before building. Swap only into models that pass it. | Read back |

Lucia (`0x6B13B6B43F959856`) and Jason (`0xFBF1DAE41545B75D`) also come through ped.W. See the hazards table before swapping them.

## 2. Vehicle requests

| Item | RVA | Finding | Verified |
| :--- | :--- | :--- | :--- |
| request block | | `u32 [req+0x630]` = model index, `u32 [req+0x634] & 0x3F` = kind: `0x5` mission/script/event, `0x7` script, `0xA` traffic with a driver, `0xC` parked. | Read from memory, thousands of requests |
| path 2 | `0x012BA300` | `r9` = request. Mission and cutscene vehicles (kind `0x5`) and police come this way. Writing `[req+0x630]` swaps the model. | Seen on screen (cutscene cars) |
| request copy (F6) | `0x007920B0` | `r8` = request copy. With return address `+0x04A6AF64` it is traffic origin E; other callers are events and scripts. | Read back |
| vehicle model ready | `0x04E92980` / `0x04F16110` | `u8 needs_stream(u32 key, 0)` and `u8 loaded(u32 key)`. Swap only into models that need no streaming and are loaded, or the request is dropped. | Read back |

## 3. Model records and keys

From the model table record (`rec`) of any model index:

| Offset | Meaning | Verified |
| :--- | :--- | :--- |
| `+0x60` | 64-bit model key = low 64 bits of MurmurHash3_x64_128 (seed 0) of the lower-case name, as Kerosene's lists | Computed and compared, e.g. `adder` = `0xB2106F480E0DA5D6` |
| `+0x5C` | u32 streaming key | Read back |
| `+0x84` bit 3 | model is resident | Read from memory |
| `+0x99 & 7` | model type (`5` = vehicle, `6` = ped) | Read from memory |
| `+0x21C` | non-zero for humans (zero for animals) | Read from memory |
| `+0x264` | rig (body) key. Two peds share outfits only when this matches | Seen on screen |

## 4. Pools

| Pool | Global | Header layout | Verified |
| :--- | :--- | :--- | :--- |
| peds | `0x0ABB6918` | `[g]` = header: `+0x00` storage, `+0x08` item size, `+0x0C` capacity, `+0x10` used, `+0x20` free list, `+0x28` slot flags (u32 each), `+0x30` mask (a slot is live when `flags & mask == mask`) | Read from memory |
| vehicles | `0x0ABBE8C8` | same | Read from memory |
| objects | `0x0ABBE2E8` (from Menyoo) | same header | Read from memory (item size and capacity looked sane) |

Entity to 2-cell guid: `void f(entity*, u64 out[2], 2)` at `0x002A6520` (read back: matches `PLAYER_PED_ID` for the player).

## 5. Giving a ped another NPC's whole look

`SET_PLAYER_MODEL` alone only changes the rig (face, HUD portrait). This sequence copies a living NPC's complete look onto another ped of the **same rig** (section 3, `+0x264`). Based on the Modmee character editor.

1. `REQUEST_OUTFIT_COLLECTION` `0xF3C87E2F9F2FF6B1` gives a collection id (low 16 bits `0xFFFF` = none).
2. `COPY_PED_OUTFIT_TO_COLLECTION` `0xB50C7619AE6B8700` (npc guid, collection).
3. Start streaming the collection: `u8 f(u32 collection, i32 owner = 6, u64 done[4], u64 failed[4])` at `0x027993D0`. **Without this step the apply reports success and nothing changes.**
4. `GET_APPEARANCE_OF_OUTFIT_COLLECTION` `0xAFA09F8BEEEE7FB7` (collection) gives a request id (2 cells).
5. Poll `HAS_OUTFIT_REQUEST_LOADED` `0xFCB8DFE9665755DB` (request), then `APPLY_INVENTORY_ITEM_TO_PED` `0x33E80177B03DA5B6` (ped guid, request, 0).
6. Keep the collection to re-apply later (missions and cutscenes dress the player back), and release it with `0x8D7FC24751107432`.

Verified: seen on screen on the player and on the non-playable lead, loaded in 0.2 to 0.3 s. Copying a look from **another rig** crashed (`+0x054B648A`).

## 6. Natives and their internal helpers

Each handler reads args from `[ctx]` and writes the return through `[ctx+8]`.

| Native | Handler RVA | Internal call | Verified |
| :--- | :--- | :--- | :--- |
| `ENTITY::GET_ENTITY_MODEL` | `0x03C0A460` | `u64 f(const u64 guid[2])` at `0x00C51630`, the model key | Read back |
| `VEHICLE::IS_VEHICLE_MODEL` | `0x04A8A2F0` | `u8 f(const u64 guid[2], u64 model)` at `0x04AA75A0` | *static* |
| `ANIMSCENE::_IS_CUTSCENE_PLAYING` | `0x04BF56C0` | | Read back: true for 9 to 50 s per scene in the missions we played |

Cost: `VISE::_GIVE_ITEM_TO_PED` took about 27 ms per call on average (up to 117 ms) in our timing around `invoke_native`. Several calls in one frame are a visible hitch.

## 7. Scene lights

| Item | RVA | Finding | Verified |
| :--- | :--- | :--- | :--- |
| scene light insert | `0x00228860` | `int f(light*, float)`. The only insert into the frame's light list; called by `0x002264D0` (8 callers) and `0x025F6020`. Vehicle lights go through `0x00227B20` instead. | *static* call search; hook ran about 67 000 times per session |
| light list | base pointer at `0x06B52050`, count `i32` at `0x088CD814` (max `0x180`) | entry size `0x3D0`: position floats `+0x00`, colour RGB floats `+0x10`, intensity `+0x44` | Read from memory; recoloured lights seen on screen |

## 8. Crash guards that worked

| Site | Guard | Verified |
| :--- | :--- | :--- |
| `0x04D9D730` bone matrix copy (starts `C5 F8 28 01 C5 F8 28 51 20`) | if the source is below `0x10000`, in `[0x3FFFF00000, 0x4000000000)` or above user space, write an identity matrix instead | No more loading crash after it |
| `0x04F64AC0` bone transform by index (starts `56 48 83 EC 40 89 D0`) | index above `0xFFFF` or skeleton below `0x10000`: write `{0,0,0,1, 0,0,0,0}`, the same fallback the game writes at `0x0505EEC5` | No more crash at `+0x04F64ACA` |

## 9. Unconfirmed

- `VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE` `0xBAF45734DD937C4E` with the Tracker category `0x8C570222` (from Menyoo): 485 vehicles checked, no item ever had that category. The category hash or the item layout we read (`count u32 +0x304`, pointers `+0x308`, hash `[ptr]+0x20` of the mod component) is probably wrong.
- Why an anim scene refuses a same-class swapped boat (section "Hazards") is not known yet.
