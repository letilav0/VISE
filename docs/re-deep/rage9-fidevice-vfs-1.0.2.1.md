# RAGE9 `fiDevice` Virtual Filesystem (`1.0.2.1`)

Binary-verified reverse-engineering reference for GTA VI Xbox Series `1.0.2.1` (`game_scarlett_master.exe`, `SizeOfImage = 0x0B06D000`, `TimeDateStamp = 0x6AF783D4`, `ImageBase = 0x140000000`).

---

## Core VFS Entry Points & Globals

| Symbol | RVA | Notes |
| :--- | :--- | :--- |
| `rage::fiDevice::GetDevice` (thunk) | `0x00968480` | 16-byte thunk (`E9 0B 00 00 00` + 11x `CC`) jumping to `0x00968490`. Target of all 42 direct call sites in `.text`. |
| `rage::fiDevice::GetDevice` (body) | `0x00968490` | Resolves special prefixes (`tcpip:`, `globalroot`, `t:`, `g:`, `R:`) and tail-jumps to `GetDeviceImpl` (`0x028C8EC0`) for virtual mounts (`common:/`, `platform:/`, `update:/`, `dlc*:/`, etc.). |
| `rage::fiDevice::GetDeviceImpl` | `0x028C8EC0` | Locks `0x078F5ED0`, iterates `s_Mounts` (`0x078F5EC8`, count `0x078F5EC4`, stride `0x20`), matches longest prefix, and probes stacked devices from top down via `vtable[+0x168]` (`GetAttributes`). |
| `rage::fiDeviceLocal::sm_Instance` | `0x078F5EB0` | Singleton Win32 local filesystem device (`vtable = 0x062FDAE0`, `GetDebugName = "Local"`). |
| `rage::fiDeviceDirectStorage` (`g:`) | `0x078F5E80` | Game-drive DirectStorage local device (`vtable = 0x062FC550`, `GetDebugName = "DStorage"`). |
| `rage::fiDevice::s_DefaultDevice` | `0x0693A270` | Pointer initialized to `0x1478F5EB0` (`fiDeviceLocal::sm_Instance`). |
| `rage::fiDeviceLocal::FixName` | `0x011348F0` | Normalizes `/` -> `\` via `0x054F8A70` (255-byte UTF-8 buffer) and converts UTF-8 to UTF-16 via `MultiByteToWideChar(CP_UTF8)` before calling `CreateFileW` (`0x06793900`) / `GetFileAttributesW` (`0x06793950`). |

## Verified `fiDevice` Subclass VTables (81 Slots, `0x000..0x280`)

| Class | VTable RVA | `GetDebugName` (`slot 62`, `+0x1F0`) |
| :--- | :--- | :--- |
| `rage::fiDeviceDirectStorage` | `0x062FC550` | `"DStorage"` (`0x028C9450`) |
| `rage::fiDeviceRelative` | `0x062FC810` | `this + 0x10` (`0x04E3BFA0`) |
| `rage::fiDeviceTcpIp` | `0x062FCF00` | `"TcpIp"` (`0x028C6E30`) |
| `rage::fiPackfile` (RPF9) | `0x062FD480` | dynamic archive name (`0x055B2740`, slot 59 returns `9`) |
| `rage::fiDeviceLocal` | `0x062FDAE0` | `"Local"` (`0x028C86F0`) |
| `rage::fiDeviceMemory` | `0x062FDD70` | `"Memory"` (`0x028C7B70`) |
| `rage::fiDeviceCount` | `0x062FE000` | `"Count"` (`0x028C7770`) |
| `rage::fiDeviceGrowBuffer` | `0x062FE290` | `"GrowBuffer"` (`0x028C7560`) |

## `MountEntry` Layout (`0x20` Bytes, `0x078F5EC8`)

- `+0x00`: `const char* prefix`
- `+0x08`: `uint16_t readOnly`
- `+0x0A`: `uint16_t prefixLen`
- `+0x10`: `uint32_t capacity`
- `+0x14`: `int32_t deviceCount` (stacked devices probed top-down via `GetAttributes != -1`)
- `+0x18`: `fiDevice** devices`

## `rage::fiDeviceRelative` Layout (`0x062FC810`)

Verified via `fiDeviceRelative::FixName` (`0x00643C10`):
- `+0x000`: `void** vtable` (`0x062FC810`)
- `+0x008`: `fiDevice* m_Device` (wrapped underlying device)
- `+0x010`: `char m_Name[256]` (destination path prefix)
- `+0x110`: `int32_t m_NameOffset` (mount prefix length stripped from source path)

## `fiDeviceLocal` Path-Taking Virtual Slots (`0x062FDAE0`)

Cross-checked against both `fiDeviceRelative` (`0x062FC810`) and every `fiDeviceLocal` slot invoking `FixName` (`0x011348F0`):

| Slot | Offset | Method | Local RVA | Notes |
| :---: | :---: | :--- | :---: | :--- |
| 01 | `+0x008` | `OpenEx(path, readOnly, share, flags)` | `0x01B98040` | Slot 04 (`+0x020`, `Open`) delegates here via `[rax+0x08]` |
| 05 | `+0x028` | `OpenBulk(path, outPtr)` | `0x028C8220` | Slot 06 (`+0x030`, `OpenBulkDrm`) delegates here via `[rax+0x28]` |
| 07 | `+0x038` | `CreateBulk(path)` | `0x028C82E0` | Calls `CreateFileW` with `CREATE_ALWAYS` |
| 08 | `+0x040` | `CreateEx(path, share, flags)` | `0x01C09750` | Slot 09 (`+0x048`, `Create`) delegates here via `[rax+0x40]` |
| 23 | `+0x0B8` | `Delete(path)` | `0x028C8420` | |
| 24 | `+0x0C0` | `Rename(from, to)` | `0x028C8450` | Takes two path arguments |
| 26 | `+0x0D0` | `MakeDirectory(path)` | `0x05A17330` | |
| 27 | `+0x0D8` | `UnmakeDirectory(path)` | `0x028C84B0` | |
| 28 | `+0x0E0` | `GetDiskFreeSpace(path)` | `0x028C84E0` | |
| 31 | `+0x0F8` | `GetFileSize(path)` | `0x028C8530` | Called by `GetResourceInfo` (slot 53) |
| 33 | `+0x108` | `GetFileTime(path)` | `0x028C8580` | |
| 34 | `+0x110` | `SetFileTime(path, time)` | `0x05CD3C20` | |
| 35 | `+0x118` | `FindFileBeginEx(path, outData, filter)` | `0x028C85C0` | |
| 36 | `+0x120` | `FindFileBegin(path, outData)` | `0x05BB7530` | |
| 40 | `+0x140` | `FixRelativeName(dest, destSize, src)` | `0x00643BE0` | |
| 45 | `+0x168` | `GetAttributes(path)` | `0x0573D7F0` | Probed by `GetDeviceImpl` for existence checks |
| 46 | `+0x170` | `SetAttributes(path, attrs)` | `0x028C86B0` | |
| 62 | `+0x1F0` | `GetDebugName()` | `0x028C86F0` | Overridden to `"ViseVfs"` |

All remaining 63 slots (including `Read`, `ReadBulk`, `Write`, `Seek`, `Seek64`, `Close`, `CloseBulk`, `Size`, `Size64`, `FindFileNext`, `FindFileEnd`, `GetResourceInfo`, and DirectStorage/async helpers `66..80`) operate on file handles or delegate virtually through the overridden slots above.

---

## Layer 2: RAGE9 `RawStreamer` & `strPackfileManager` (`1.0.2.1`)

Layer 2 enables FiveM `stream/`-style single-file streaming asset overrides and brand-new add-on registration directly from local disk (`mods/stream/`), without modifying or copying multi-GB `.rpf` archives.

### `RawStreamer` & `fiCollection` Entry Points

| Symbol | RVA | Notes |
| :--- | :---: | :--- |
| `rage::RawStreamer::sm_Instance` | `0x07BC7FC0` | Global pointer to the `RawStreamer` singleton (`collectionId = 0`). Primary vtable `0x0631CDD0`, `fiCollection` secondary vtable `0x0631D1E0`. Validates resource headers against `RSC8` magic (`0x38435352`). |
| `rage::fiCollection` registry | `0x098D4B30` | Global pointer to the active collection table indexed by `(handle >> 16)`. |
| `rage::fiCollection::GetCollection` | `0x04EFC9F0` | `fiCollection* GetCollection(void* registry, uint32_t handle)` — resolves both `fiPackfile` (collection ID `> 0`) and `RawStreamer` (collection ID `0`) collections sharing identical virtual slot offsets. |

### `RawStreamer` / `fiCollection` Virtual Slots (`0x0631CDD0`)

| Offset | Method | `RawStreamer` RVA | Notes |
| :---: | :--- | :---: | :--- |
| `+0x2A8` | `GetEntryIndex(this, const char* filename)` | `0x013DEF20` | Registers a local UTF-8 disk path in `RawStreamer` and returns a `uint16_t` entry index (`0xFFFF` on failure); forms a collection-`0` handle (`raw_entry_idx`). |
| `+0x2B0` | `GetHash32(this, uint32_t handle)` | `0x009ED480` | Returns the JOAAT32 hash of the lowercase filename stem. |
| `+0x2B8` | `GetHash64(this, uint32_t handle)` | `0x01FBF160` | Returns the MurmurHash3_64 hash of the lowercase filename stem. |
| `+0x2C0` | `GetFileTypeId(this, uint32_t handle)` | `0x02A89930` | Returns the `uint32_t` streaming file type ID (`0..254`; `0xFF` = unknown extension). |
| `+0x2E8` | `GetEntrySize(this, uint32_t handle)` | — | Returns the byte size of the streaming entry (shared across `fiPackfile` and `RawStreamer`). |
| `+0x308` | `IsResource(this, uint32_t handle)` | `0x000F63B0` | Returns `uint8_t` non-zero when the file starts with `RSC8` magic (`0x38435352`). |
| `+0x318` | `GetResourceInfo(this, uint32_t* outInfo2x32, uint32_t handle)` | `0x02A89A40` | Writes two `uint32_t` resource descriptor fields (virtual/physical flags). |

### `strPackfileManager` & Streaming Module Helpers

| Symbol | RVA | Signature / Notes |
| :--- | :---: | :--- |
| `strPackfileManager::RegisterStreamingFile` | `0x0258E220` | `uint32_t* RegisterStreamingFile(uint32_t* outStrIndex, uint32_t handle)`. Exact 16-byte position-independent prologue (zero RIP-relative instructions): `41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 48` (followed by `49 89 CE` at `+0x10`). **Hazard:** triggers `int3` at `0x0258E3B2` if invoked on an already-loaded existing asset. |
| `strPackfileManager::RegisterIndividualFile` | `0x0258E470` | Registers an individual loose streaming file through the packfile manager pipeline. |
| `GetStreamingModuleByTypeId` | `0x055AEC90` | `void* GetStreamingModuleByTypeId(uint32_t typeId)`. Module fields: `+0x08` = `uint32_t baseIndex`, `+0x2C` = `uint32_t expectedVersion`; `vtable[+0xC8]()` -> `uint8_t usesHash64`; `vtable[+0x10](module, uint32_t* outLocalIdx, const LookupKey* key)` (`FindSlotFromHashKey`, where `LookupKey = { uint32_t kind /* 3=hash32, 4=hash64 */; uint32_t pad; uint64_t hash; }`, returning `0x3FFFFF` on miss); `vtable[+0x08](module, uint32_t localIdx, uint32_t totalSize)`. |
| `MakeStrIndex` | `0x04D9EDB0` | `uint32_t* MakeStrIndex(uint32_t baseIndex, uint32_t* outStrIndex, uint32_t localIdx)` — composes global streaming index from module base and local slot. |
| `IsLoaded` | `0x04E51F40` | `uint8_t IsLoaded(uint32_t strIndex)` — must be checked before mutating an existing asset handle to avoid `0x0258E3B2`. |
| `SetObjectHandle` | `0x05561790` | `void SetObjectHandle(uint32_t* strIndex, uint32_t handle)` — rebinds an unloaded streaming slot to a `RawStreamer` collection-`0` handle. |
| `SetResourceFlag` | `0x055AEC40` | `void SetResourceFlag(uint32_t strIndex, uint8_t isResource)` — updates the slot's `RSC8` resource flag to match the replacement file. |

### Layer 2 Runtime Routing Flow (`vise-vfs.asi`)

1. **Pre-Bind:** Scanned files under `mods/stream/` are registered with `RawStreamer::sm_Instance->GetEntryIndex` (`+0x2A8`), populating `(fileTypeId, hash32, hash64, rawEntryIdx)` in an `O(1)` thread-safe index.
2. **Mount-Time Interception (`0x0258E220`):** When an `.rpf` archive mounts (`(handle >> 16) != 0`), the detour queries `fiCollection::GetCollection` (`0x04EFC9F0`) for `(typeId, hash32, hash64)`. On match, it swaps `handle = rawEntryIdx` (collection `0`) before forwarding to the original trampoline.
3. **Main-Thread Sync (Add-Ons & Late Replacements):** For bound files not yet intercepted at mount, the title-thread tick checks `GetStreamingModuleByTypeId` -> `FindSlotFromHashKey` -> `MakeStrIndex` -> `IsLoaded`:
   - **Miss (`localIdx == 0x3FFFFF`):** Brand-new add-on asset — calls original `RegisterStreamingFile(&outStrIndex, rawEntryIdx)`.
   - **Existing & `!IsLoaded`:** Safe late replacement — calls `SetObjectHandle(&strIndex, rawEntryIdx)` and `SetResourceFlag(strIndex, isResource)`.
   - **Existing & `IsLoaded`:** Skipped safely (`SkippedLoaded`) without touching the loaded slot (prevents `0x0258E3B2` crashes).

### MapTypesStore and loose archetype resources

`RegisterStreamingFile` allocates the slot, assigns its collection handle and
sets its resource metadata. The stock archetype data-file loader performs a
separate request. The constructor at `0x05BB1EE0` identifies `MapTypesStore`
(`0x07C21AC8`, vtable `0x061D0ED0`) as file type `0x4A`. After a name lookup,
the loader at `0x05807E81` marks bit 0 of the store slot's byte at `+0x0C` and
calls `0x01A24810` with request flags `2`. That routine keys the retained
reference by the store's local slot and submits the global streaming index
through `0x04FEFC40` on first insertion. VFS uses this path on the title thread
for newly registered type resources after reconciling the companion drawables.

The Meta fixup at `0x04E95360` walks the block descriptors at root `+0x38`.
It advances by a schema's record size for typed blocks (`0x04E95400`) and by
the primitive stride for pointer blocks (`0x04E960D0`). The resolver at
`0x04E95B70` reads a 1-based block number from bits 0–19 and an offset from
bits 20–55. It adds that offset to the descriptor's data pointer at
`0x04E95B95`. Typed block lengths must be whole records. An alignment gap
inside a typed block can make the final iteration write past the block into
the adjacent pointer list.

The RSC8 decoder at `0x04EFCAA0` uses each size word's upper bits for the
64 KiB portion and bits 4–15 for an optional tail. The loose prop writer pads
large sections so each can be described without a tail. This still leaves
the Meta block lengths at their exact record sizes.
