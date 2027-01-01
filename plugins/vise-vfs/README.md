# `vise-vfs.asi` — Loose-File VFS & Stream Override Loader

`vise-vfs.asi` is VISE's runtime two-layer Virtual Filesystem and streaming loader for offline single-player GTA VI (`1.0.2.1`). It lets modders override game configs, loose assets, and individual RAGE9 streaming files — or register brand-new add-on assets — by dropping loose files into `mods/` and `mods/stream/` next to the runner executable, with **zero `.rpf` copying or static archive patching**.

## Folder Layout

### Layer 1: Virtual Mount Overrides (`mods/<mount>/<subpath>`)

Place loose data/config/archive override files under `mods/<mount>/<subpath>` next to your runner executable (`larp.exe`, `vesper.exe`, `victory.exe`):

| Loose File Path | Overrides RAGE Virtual Path |
| :--- | :--- |
| `mods/common/data/handling.meta` | `common:/data/handling.meta` |
| `mods/common/data/levels/americas/dlclist.xml` | `common:/data/levels/americas/dlclist.xml` |
| `mods/platform/data/events.ymt` | `platform:/data/events.ymt` |
| `mods/update/x64/dlcpacks/...` | `update:/x64/dlcpacks/...` |
| `mods/g/common.rpf` | `g:/common.rpf` |

Lookups are case-insensitive and slash-agnostic (`/` and `\` are equivalent). Files placed directly at `mods/<file>` (such as `mods/README.txt`) are ignored. Symlinks and `..` traversal segments are rejected for safety.

### Layer 2: Single-File Streaming Overrides & Add-Ons (`mods/stream/`)

Drop individual RAGE9 streaming files (`.zft`, `.zdr`, `.ztd`, `.zcd`, `.zdd`, `.zbn`, `.zmap`, `.ztyp`, `.zmt`, etc.) directly into **`mods/stream/`** (nested subfolders are scanned recursively to organize mod packs) — **no `.rpf` copying required**:

| Loose Stream File | Behavior |
| :--- | :--- |
| `mods/stream/<existing_asset>.zdr` / `.ztd` / `.zft` | Replaces the stock streaming asset directly via `RawStreamer` (collection `0`) at mount time or safely before load. |
| `mods/stream/0x<16 hex digits>.zmt` | Replaces the stock asset with this number, as archive tools list it (`eee9f6b752ffb582.zmt`). For assets whose names contain a slash, such as the phone's layouts (`phone/app_homescreen/controls/app_tile`). The stock asset mounts first and is replaced afterwards, so this only works while the game has not loaded it yet (otherwise the log says `already loaded in memory`). Not for maps and bounds (`.zmap`, `.zbn`), and only for types that are looked up by their 64-bit number. |
| `mods/stream/<existing_map>.zmap` / `.zbn` | Replaces a stock map or static bounds resource at archive mount. Install the matching RSC8 resource before starting the runner. |
| `mods/stream/<modpack>/<new_asset>.zdr` | Registers a brand-new add-on streaming asset into its matching RAGE9 streaming module. |
| `mods/stream/<modpack>/addon/0x<16 hex digits>.<ext>` | Registers a new asset under this number when no stock asset of its type has it, for assets known only by their number (an archive tool's add line). It is registered on the title thread after the archives mounted, not at the first mount as other `addon/` files. Only for types whose streaming module looks assets up by their 64-bit number; others fail with one log line. With a stock asset of that number it is replaced, as above. See [New assets by number](#new-assets-by-number). |
| `mods/stream/<dict>.zcd` | Clip dictionary (ClipStore `0x43`, RSC8 version 65). Header nibbles are checked before RawStreamer bind. |
| `mods/stream/<graph>.mrf` | MoVE animgraph (NetworkDefStore `0x40`, raw magic `MoVE`, version 19). RSC8 wrappers are rejected. |
| `mods/stream/<filter>.zfd` | Frame filter (FrameFilterStore `0x56`, RSC8 version 6). |
| `mods/stream/<matcher>.zmmd` | Motion matcher (MotionMatcherStore `0x66`, RSC8 version 36). |

Map and static bounds replacements take effect at archive mount. Restart after changing them. For the warehouse example and the asset editing workflow, see [Static map entities and collision](../../docs/re/map-entities-and-collision.md).

Documentation and config files inside `mods/stream/` (`README.txt`, `.txt`, `.md`, `.ini`), symlinks, `..` path traversal, and paths exceeding 250 bytes are automatically ignored/rejected. If an existing asset is already loaded in memory when hot-rescanned, `vise-vfs` safely skips it (`SkippedLoaded`) rather than crashing.

### Byte ranges (`packages/<id>/ranges/`)

Some mods change a few bytes inside a large title file, such as an archive entry with no name or type, or a shared audio metadata file that two mods both change. Overriding the whole file is not practical for an archive like `levels.rpf`, and two whole-file overrides of the same file conflict. A package can instead list byte ranges that `vise-vfs` serves over the stock bytes whenever the title reads that file. Nothing on disk is changed.

```text
packages/<id>/ranges/
  ranges.json
  resident_patch.bin
  entries/0001.bin
```

```json
{
  "schema": "vise.byte_ranges.v1",
  "description": "optional",
  "ranges": [
    { "file": "x64/audio/sfx/RESIDENT.rpf", "offset": "0x1F400", "data": "resident_patch.bin",
      "expect": "52 50 46 39" },
    { "file": "x64/levels/levels.rpf", "offset": 4096, "data": "entries/0001.bin",
      "expect_sha256": "<64 hex digits of the stock bytes the range replaces>", "note": "optional" }
  ]
}
```

| Key | Meaning |
| :--- | :--- |
| `file` | Title file, relative to the game folder (the folder `vise-textures` also uses: the one with `data/ttdb`). `/` or `\`; no drive, `:`, `.` or `..` segment; at most 250 bytes. Not a `.ttpf` texture pool: its reads belong to `vise-textures`, so a manifest naming one is rejected. |
| `offset` | Where the range starts in that file: a non-negative integer, or a string with a decimal or `0x` hex number. |
| `data` | File inside `ranges/` whose bytes replace the stock bytes from `offset` on, not reached through a symbolic link or junction. 1 byte to 64 MiB. The range is `offset` to `offset + size of data`, and it must end inside the title file. |
| `expect` | Optional. The stock bytes the range replaces, as hex (spaces between bytes allowed), at most 4096 bytes and exactly as long as `data`. |
| `expect_sha256` | Optional. SHA-256 of the stock bytes the range replaces. |
| `note` | Optional text, ignored. |

Rules:

- **Checked at load.** A range is skipped, with one `vise.log` line naming the package, range and reason, when its title file is missing, the range runs past the end of the file, its data file is missing, empty or over 64 MiB, or the stock bytes differ from `expect` / `expect_sha256` (for example after a game update). The other ranges still load. A `ranges.json` that does not parse, has an unknown key, or a bad path is rejected as a whole.
- **Overlaps.** Ranges stack. Where two ranges cover the same bytes, the later one wins: later in `ranges.json`, or from a later package in `(load_order, id)` order. Each overlap is logged with the winner. Note that this is the reverse of whole-file overrides, where the earlier package wins: ranges are edits on top of each other, like `.vpatch.json` patches.
- **Budget.** At most 512 MiB of range data in total; ranges past it are skipped.
- **Live Rescan** reloads every `ranges.json` and data file. New reads use the new ranges at once, including reads of files the title opened while the hooks were in, whether or not they had ranges then.
- **Whole-file overrides win.** When `mods/` or a package `overrides/` folder replaces the same file, the title reads the loose file and no range applies to it: files opened below the `mods/` and `packages/` folders are never treated as title files.

One summary line per scan, then one line per skip or overlap (at most 64):

```text
[vise-vfs] byte ranges (initial scan): 2 loaded, 1 skipped, 1 overlap(s), 2 title file(s), 4104 bytes from 2 manifest(s)
[vise-vfs] byte ranges: aaa ranges[1] x64/audio/sfx/RESIDENT.rpf: the title file differs from what the range expects (sha256 of the stock range ...); skipped
[vise-vfs] byte ranges: x64/levels/levels.rpf bytes 4096-4104: bbb ranges[0] (fix.bin) wins over aaa ranges[1] (entries/0001.bin)
[vise-vfs] byte ranges: file reads hooked, DirectStorage hooked
[vise-vfs] byte ranges: serving x64/levels/levels.rpf to DirectStorage reads of ...\x64\levels\levels.rpf
```

How the ranges reach the title's reads:

- **DirectStorage.** The DirectStorage factory's `OpenFile` and `CreateQueue` and the queue's `Enqueue` are hooked the way `vise-textures` hooks them (import slot `RVA 0x6793FB8`, factory slots 4 and 10, queue slot 3). A request that reads bytes of a ranged file is answered from memory, as `vise-textures` answers its pool reads: `vise-vfs` reads the stock window from the file the title opened (only while it has the size the title file had at load, and only while the file at that path is the one, at the same version, it was right after the title opened it: same volume, file index, size and change time), copies the ranges over it and enqueues the request with a `MEMORY` source. These buffers stay allocated for the process lifetime because the queue may read them later. A window whose bytes a Rescan leaves unchanged, of a file that did not change, reuses its buffer. At most 256 MiB, after which reads are stock again (logged).
  - **A drive only the title sees.** Some runners show the title its folder as a drive of its own, such as `G:\`. When nothing exists at the path the title opened, and that path without its drive is exactly the file's path in the game folder, the stock window is read from the title file there instead (logged). The size and version checks then look at that file, as it was at the title's first read of it while ranges are loaded. If the runner shows the title a changed copy of it, reads that touch a range still get the bytes of the one in the game folder.
  - **Compressed reads.** The ranges always lie over the bytes on disk, so a zlib request gets the changed bytes still compressed. The compressed block with the range applied must still be a valid zlib stream that unpacks to the same size and fits the stock window. A request packed in another way is passed on unchanged and logged once per file.
- **Win32 file reads** (`fiDeviceLocal`, and `hustler_game.dll` / `tequila_native.dll` when loaded): their imports of `CreateFileW`, `ReadFile` and `CloseHandle` are led through `vise-vfs`, as `vise-textures` does for those runners. A read-only handle to a ranged file is remembered (only if the file still has the size it had at load), and a read that touches a range gets the range bytes copied over the stock bytes before the call returns, for synchronous and overlapped handles. A `CancelIoEx` naming such an overlapped read still cancels it (when the module imports `CancelIoEx`). Handles that may complete at an I/O completion port are left alone and logged once.
- A file is recognised by the path the title opens, made absolute with `.` and `..` applied: the full path in the game folder, or any path that ends in `\<file>` (the longest such `file` wins), never one below `mods/` or `packages/`. The first open of each ranged file is logged with the path the title used.
- Files the title opened (through DirectStorage or Win32) before `vise-vfs` hooked it are not served. The hooks go in when the first range loads, at plugin start.

### New assets by number

`RegisterStreamingFile` registers a loose file under the hash of its file name, which `RawStreamer` gives it (`GetHash64`, vtable `+0x2B8`, RVA `0x01FBF160`, MurmurHash3 of the lowercase stem). For an `addon/0x<16 hex digits>.<ext>` file with no stock asset of that number, `vise-vfs` leads that vtable slot through its own function, which answers the number for this file's handle and calls the original for every other one, and then registers the file. That `RegisterStreamingFile` takes the key through this slot has not been confirmed in the game, so it is checked each time: afterwards the streaming module has to find the new slot under the number, otherwise the file stays registered under its file name and the log says so. The slot is changed only when the first such file is registered, only while it still holds the `1.0.2.1` function, and is put back on shutdown.

```text
[vise-vfs] [stream:registered_addon] ...\addon\0x0123456789abcdef.zmt (registered add-on under its number: 0x0123456789abcdef rawIdx=42 typeId=80 strIdx=...)
[vise-vfs] [stream:sync_error] ...\addon\0x0123456789abcdef.zmt (the game registered the file, but not under its number (left registered under its file name) (number 0x0123456789abcdef, typeId=80, strIdx=...))
```

### Textures a loose model needs (`<file>.needs`)

A loose `.zft`, `.zdr` or `.zdd` has no external texture list of its own. When it replaces a stock asset, `vise-vfs` keeps the stock entry's list (archive TOC column `0x97C27D974803FFEC`); a new `addon/` asset has none. A stock texture that only the loose model draws with is then never loaded, and the model shows a placeholder. A sidecar next to the file lists such textures by their 64-bit key:

```text
mods/stream/my_car/my_car.zft
mods/stream/my_car/my_car.zft.needs
```

```text
# my_car.zft.needs: one texture key per line, with or without 0x
0x24F99B4113561B3F
fffaaf03d8994415   # the badge
```

- While the file's streaming slot holds the loose file (`intercepted_at_mount`, `replaced_late` or `registered_addon`) and is loaded, `vise-vfs` holds the base mips of the listed textures through the title's texture sets, the call `vise-textures` makes for the textures it adds (tier zero, at most 256 keys a set, only when the set pools have room). When the slot is unloaded it lets them go. Higher mips stream as the title decides; they are not requested. If the slot's load state cannot be read, the sets held stay as they are until it can.
- The stock list stays as it is; the sidecar adds to it.
- Rules: up to 16 hex digits per key, `#` comments and blank lines allowed, at most 4,096 keys and 256 KiB. A line that is not a key rejects the whole sidecar. Keys the title's texture directory does not know when the model first loads are left out, with one log line naming them. When it knows none of them yet, one line says so and the list is tried again while the model is loaded.
- A sidecar is used only next to a `.zft`, `.zdr` or `.zdd` that the scan uses (not one that lost a duplicate stem); otherwise it is ignored with one log line. Sidecars are never stream files themselves. Live Rescan reads them again. A list whose stream file and keys did not change keeps its sets through it, and the slot that held the loose file before the rescan stays its own while the next sync skips it as loaded; a changed or dropped list lets go of its sets.
- Only on `1.0.2.1`: the texture-set entry points are checked as `vise-textures` checks them, and no set is requested when they differ, or after a call faults (one log line, wherever the fault happened). Calls stop at a fault, releases too: sets granted before it may stay with the title until it rebuilds its texture-set manager or exits (one line with their count).

```text
[vise-vfs] [needs] 1 of 1 .needs list(s) used, 2 texture key(s)
[vise-vfs] [needs] ...\my_car\my_car.zft: holding the base mips of 2 texture(s) from its .needs while it is loaded
```

The "holding" line counts the keys in sets the title granted (`256 of 300 ...; the rest when the texture-set pools have room` while some wait for room, then one more line when all are granted). It does not confirm that the mips are resident yet.
### The texture list of a new model (`<file>.like`)

A new `addon/` model has no stock entry, so it gets no external texture list: the textures it shares with the game are not loaded with it, and it draws untextured or see-through up close. A sidecar names a stock model of the same type, the donor. When `vise-vfs` registers the new model, the model takes the donor's list, as a replacement keeps the stock entry's:

```text
mods/stream/my_car/my_car.zft
mods/stream/my_car/my_car.zft.like
```

```text
# my_car.zft.like: the donor, by its name or by 0x and 16 hex digits
blista
```

- One donor per sidecar: its asset name without extension (letters, digits, `_`, `-`, `.`; any case), or `0x` and 16 hex digits, its 64-bit key. By key it is found only in a streaming module that looks its assets up by their 64-bit key; use the name otherwise. `#` comments and blank lines allowed, at most 4 KiB. Anything else rejects the sidecar (one log line).
- Only next to a `.zft`, `.zdr` or `.zdd` the scan uses, and only for a new asset (`registered_addon`): a replacement keeps the stock entry's list, and a sidecar next to one is not used. The donor is looked up among the assets of the model's own type.
- The donor must be an archive entry. The new model gets the dependencies the title keeps for that entry, as a replacement gets its stock entry's, so a donor whose entry has no list gives it none (`vise-vfs` does not read the list itself). When the donor's archive has not registered it yet, the list is taken at a later sync (up to 300 syncs, then one `sync_error` line). A donor that a loose file replaces, or whose archive entry cannot be read, gets one `sync_error` line, and the model stays registered without a list. When the model's own stock entry mounts first (it becomes a replacement), it keeps that entry's list and the waiting donor is dropped. Without a sidecar nothing changes.
- `<file>.needs` still adds textures on top of the donor's list. Sidecars are never stream files themselves. Live Rescan reads them again; a model registered before keeps the list it took.

```text
[vise-vfs] [like] 1 of 1 .like donor(s) used
[vise-vfs] [stream:texture_list] ...\my_car\my_car.zft (took the texture list of 'blista' (strIdx=..., donor handle=0x...))
```

### Shared tables (`packages/<id>/tables/`)

An add-on vehicle needs rows in tables that every vehicle shares: the vehicle register (`lights_and_vehicleinfo`), the content list (`vehiclecontent`), and the models, walk, rig, rims and handling lists. These are binary (`RSC8`, `PSIN`, `RBF0`), so `.vpatch.json` patches skip them, and a whole copy in `stream/` lets only one package win. A package can instead ship its own rows, and `vise-vfs` merges every active package's rows into one copy of each table and serves it in place of the stock entry.

```text
packages/<id>/tables/
  tables.json
  mycar.s21reg
  parts/models.s21psin
  sheet.s21diff
```

```json
{
  "schema": "vise.table_merge.v1",
  "description": "optional",
  "vehicles": ["mycar"],
  "register": "mycar.s21reg",
  "parts": [
    { "table": "models", "data": "parts/models.s21psin" },
    { "table": "walk", "data": "parts/walk.bin", "note": "optional" }
  ],
  "diffs": [
    { "entry": "0x0123456789abcdef", "file": "packs.rpf", "archive": "0x323df7ea46ec4c21", "data": "sheet.s21diff" },
    { "entry": "handling", "data": "handling.s21diff" }
  ]
}
```

| Key | Meaning |
| :--- | :--- |
| `vehicles` | Names added to the content list: to its vehicles list, its lights list and its hash list (joaat of the lowercased name), each only where the name is not there yet. 1 to 15 printable ASCII characters, no space. |
| `register` | A register fragment (`S21REG01`: blocks, records, fixups). Its records are added after the register's own, its blocks are laid out one block per type, and every pointer is rewritten. |
| `parts` | Rows for one list each. `table` is `models`, `rims` or `handling` (a `S21PSIN1` append fragment: blocks, fixups, arrays grown at their block's end, arrays moved to it), `walk` (one 16-byte entry, name first; the list stays sorted and a name it has already is left alone), `rig` (bytes inserted before the `RBF0` end mark) or `tints` (see below). The same part from two packages is merged once. |
| `diffs` | `S21DIFF1` files: the stock entry's size and FNV-1a, then the byte changes. `entry` is `0x` and 16 hex digits, or one of the table names below; `ext` (default `zmt`) is the entry's file extension. For an entry that is not a table, `file` is the title archive holding it (relative to the game folder, `.rpf`) and `archive` the key of the nested archive inside it, when it is in one (`0x` and 16 hex digits). A table's archive is known, so it takes neither. Diffs of one entry that name different places: the first place whose stock entry reads is used and the others are skipped (archive names compare without case on Windows). |
| `clone` | Rows copied from a stock vehicle, built at each scan from the stock table (see [clones](#clones-clone)). |
| `note`, `description` | Optional text, ignored. |

Paths are relative to `tables/`: `/` or `\`, no `:`, `.` or `..` segment, at most 250 bytes, not reached through a link. Each data file is at most 64 MiB; each list holds at most 256 items.

The tables, the entries they replace and how the merged entry is served:

| Name | Archive (nested archive) | Entry | Form | Served as |
| :--- | :--- | :--- | :--- | :--- |
| `register` | `packs.rpf` (`0x323df7ea46ec4c21`) | `0x6c515f365f7bdf08` | RSC8 resource | `lights_and_vehicleinfo.zmt` |
| `vehicles` | `packs.rpf` (`0x323df7ea46ec4c21`) | `0xfbdbcf412c1e487f` | plain `PSIN` | `vehiclecontent.zmt` |
| `models` | `levels.rpf` (`0x3a60648d1eaddf1e`) | `0x92769c3150ab96c9` | plain `PSIN` | `0x<entry>.zmt` |
| `walk` | `navmeshes.rpf` (`0xf657f29853e656af`) | `0x9cb6b7b081fcd2d2` | RSC8 resource | `0x<entry>.zmt` |
| `rig` | `anim.rpf` | `0x27b40c11f3f04259` | plain `RBF0` | `0x<entry>.zmt` |
| `rims` | `levels.rpf` (`0xa82304007614c489`) | `0xa95e3468b8ac9fca` | plain `PSIN` | `0x<entry>.zmt` |
| `handling` | `data.rpf` | `0xffa84d3f6db63be3` | plain `PSIN` | `platform:/data/vehiclehandling.zmt` (Layer 1) |
| `tints` | `common.rpf` | `0x247939e0c7e03c72` | not served | |

Rules:

- **Stock entries.** `vise-vfs` reads each stock entry from the player's own archives in the game folder, the one byte ranges use (with `data/ttdb`, found as the runners find it, `VISE_GAME_DIR` first), which must also hold `game_scarlett_master.exe` (logged once as `table merge: stock entries from <folder>`). It decrypts their tables of contents and the entries with the keys and cipher tables it finds in that `game_scarlett_master.exe` by their shape: no key, table or offset of the title is in VISE. Then it inflates the entry's zlib chunks and gives a resource its loose RSC8 header (`src/rpf9.hpp`). An entry read once is kept for later Rescans. The stock entry must be of the type `ext` names; a diff whose `ext` names another type is skipped alone. Without the game folder, or when an entry cannot be read, every contribution to that entry is skipped with one log line.
- **Order.** Per entry: the stock entry, then every diff in package order (`(load_order, id)`, then the order in `tables.json`), then the table's merge with every package's rows in that order. Two diffs that change the same bytes: the later one wins.
- **Checked at load.** A diff whose stock entry has another size or FNV-1a (another game version) is skipped with one log line, as is a fragment, part or name the merge refuses. The other contributions still load. A `tables.json` that does not parse, has an unknown key or a bad path is rejected as a whole. An entry with nothing left to change is not served.
- **Serving.** The title finds the tables in three ways, and each merged entry is served the way the title finds its stock one:
  - **By name** (`register`, `vehicles`: `.zmt` entries of `vehicle_metadata.rpf`, whose entry is mm3 of the name). They are registered under their name when the archive mounts, and the `.zmt` streaming module finds no slot by the number: a file named `0x6c515f365f7bdf08.zmt` ends with `no stock asset of this type has this number`. So they are written as `mods/.vise_cache/tables/<name>.zmt` and replace the stock entry at its mount, as a package's `stream/vehiclecontent.zmt` does (`[stream:intercepted_at_mount]`). The stock entry must mount after `vise-vfs` hooks the stream registration.
  - **By path** (`handling`: data.rpf keys its entries by their path, `0xffa84d3f6db63be3` is mm3 of `data/vehiclehandling`). The title opens it as `platform:/data/vehiclehandling.zmt`, so it is written as `mods/.vise_cache/table-paths/platform/data/vehiclehandling.zmt`, a folder served as the first package `overrides/` root (Layer 1).
  - **By number** (the others, and the entries `diffs` name). Written as `mods/.vise_cache/tables/0x<16 hex>.<ext>`, served as `mods/stream/0x<16 hex>.zmt` is. Not checked in the game yet for these tables.

  The stream folder is the first package stream root, so a merged table wins over a package's whole copy in `stream/` under its name or number, and a loose copy in `mods/stream/` wins over it (logged as a collision). A loose `mods/platform/data/vehiclehandling.zmt` wins over the merged handling. A table the game has already loaded is not replaced (`already loaded in memory`).
- **Live Rescan** rebuilds every merged table and removes the ones no longer served. When one of them cannot be removed, or a table cannot be written in full, no merged table is served and the log says why. A table the game has already loaded keeps its old rows until the next start.
- **Tints** are not served. The list is an untyped entry of `common.rpf` (218 zlib chunks in `1.0.2.1`), not a streaming entry, so no entry number reaches it. Serving it means serving a rebuilt `common.rpf`, and the TOC has to change with the entry: its chunk table is in the TOC, and new contents would have to compress to the same stored length in each of the 218 chunks. The executable holds only the decrypting direction of the TOC keys, so a rebuilt TOC is written in the clear. vicerpf-core notes that the title then loads the archive only with its archive signature check off. s21carloader switches that check off in memory. `vise-vfs` does neither, so tints parts are skipped with one log line. #611's byte ranges would not change that: the bytes to splice in are the same rebuilt TOC.

One summary line per scan, the merged tables, then one line per skip (at most 64). From the loader test (`tests/table_merge_tests.cpp`, packages `aaa`, `bbb` and `ccc`):

```text
[vise-vfs] table merge (initial scan): 4 entries merged, 8 contribution(s) applied, 5 skipped, from 3 manifest(s), 1 manifest(s) rejected
[vise-vfs] table merge: register 0x6c515f365f7bdf08.zmt: 2 records -> 4
[vise-vfs] table merge: register 0x6c515f365f7bdf08.zmt: served from aaa, bbb (65552 bytes)
[vise-vfs] table merge: vehicles 0xfbdbcf412c1e487f.zmt: 1 vehicles -> 3
[vise-vfs] table merge: ccc: tables/tables.json: unknown key 'extra'
[vise-vfs] table merge: bbb diffs[2] 0x00000000000000ab (sheet.s21diff): in y.rpf, not x.rpf as given before; skipped
[vise-vfs] table merge: bbb diffs[1] 0x00000000000000ab (old.s21diff): not the expected game entry (other game version?); skipped
[vise-vfs] table merge: bbb parts[0] handling (bad.s21psin): the array is not at its block's end; skipped
```

The file formats and the merges are those of the builder of s21carloader by S21 (`S21DIFF1`, `S21REG01`, `S21PSIN1`; MIT, see [its notice](../../docs/licenses/s21carloader.txt)), ported to C++ in `src/table_merge.hpp`. Reading the title's archives is a port of the reading half of vicerpf-core 0.2.1 by Ethan Aldrich, as bundled with that builder (MIT, see [its notice](../../docs/licenses/vicerpf-core.txt)), in `src/rpf9.hpp`. A car made for s21carloader has the same files: its `register`, its `parts` (same table names) and its name go in `register`, `parts` and `vehicles`. Its grafts and `S21PTCH1` patches are not covered: a graft is a new archive entry (some are built from a stock entry with `S21DIFF1` and a `like` / `from` entry), and such a diff does not belong in `diffs`, which replaces the stock entry it names. A new entry goes in `stream/`.

#### Clones (`clone`)

A vehicle that has the rows of a stock vehicle, apart from its name and a few fields, does not have to ship a register fragment or a walk entry: `clone` builds them from the stock table at each scan.

```json
"clone": [
  { "table": "register", "from": "akane", "as": "mycar",
    "set": { "vehicleClass": "VC_SPORT", "paint": [200, 30, 30] },
    "sheets": ["vehicleinfostr", "hullinfo", "handlinginfo"] },
  { "table": "walk", "from": "akane", "as": "mycar" }
]
```

| Key | Meaning |
| :--- | :--- |
| `table` | `register` or `walk`. |
| `from`, `as` | The stock vehicle and the new one: model names, 1 to 15 lowercase letters, digits or `_`, not the same. One `as` per table and manifest. |
| `set` | Register only. Fields by the register's own field names (case as in the register), at most 64: an enum field takes an entry name, a 32-bit number field a whole number, a colour field `[red, green, blue]`, a key field a name (joaat of it lowercased) or `0x` and 8 hex digits. Each is set on the copied appearances and model where they have the field; a name neither has fails the clone, as does a field the clone writes itself (row keys, family links, the name, the handling id with `sheets`). |
| `sheets` | Register only. The donor's sheets (`vehicleinfostr`, `hullinfo`, `handlinginfo`) the new vehicle has its own of: the model then names `<as>_<sheet>` instead of `<from>/<sheet>`, and with `handlinginfo` its rows name the handling id `as`. A sheet not named stays the donor's. The sheets themselves go in `stream/` or `entries/`. |
| `note` | Optional text, ignored. |

- **Register.** The copy is the donor's group, the appearances and presets of its family and its model, with its name and its dependency keys. The copies get new keys: joaat of `<as>_<8 hex digits of the donor key>`, then with `_1`, `_2`... while the key is taken in the register or by another clone. The group, presets and model name `as`. Whatever else the rows point at stays shared with the donor. The copy is built from the stock register with the diffs applied, as a register fragment, and is merged as the packages' fragments are, in package order (a package's clones after its own `register`). The register's layout (row sizes, field types at the offsets used) is checked first: a register of another game version fails the clone alone. A donor with more than one group or model row, or a name the register or a package's own `register` has already, fails it too; the new keys avoid those of the packages' own fragments as well.
- **Walk.** The donor's entry under the name `as`, merged as a `walk` part.
- A name cloned by two packages: the earlier package keeps it, the later clone is skipped (`'mycar' is cloned by aaa already`).

### Stock entries under new keys (`packages/<id>/entries/`)

A vehicle often reuses a stock model or sheet under a key of its own (a sheet named `mycar_hullinfo`, say). Shipping that copy means shipping the game's bytes. `entries/entries.json` names the stock entry instead, and `vise-vfs` serves the player's own copy under the new key:

```json
{
  "schema": "vise.stock_entries.v1",
  "description": "optional",
  "entries": [
    { "key": "0x0123456789abcdef", "ext": "zmt", "from": "0x89abcdef01234567", "file": "packs.rpf", "archive": "0x323df7ea46ec4c21", "note": "optional" }
  ]
}
```

| Key | Meaning |
| :--- | :--- |
| `key` | The new key: `0x` and 16 hex digits, not `from`, once per manifest. |
| `ext` | The entry's file extension, 1 to 8 lowercase letters or digits. The stock entry must be of that type. |
| `from` | The stock entry's key. |
| `file` | The title archive holding it, relative to the game folder (`.rpf`). |
| `archive` | The key of the nested archive inside `file` holding it, when it is in one. |

At most 256 entries per manifest, a manifest of at most 1 MiB, and 512 MiB of entries in all. The stock entries are read as [shared tables](#shared-tables-packagesidtables) read theirs, by the companion `vise_table_merge.dll` (`vise_table_merge_run_v2`; a helper without that export serves none, with one log line), written to `mods/.vise_cache/entries/addon/0x<key>.<ext>` and served as new assets by number, after the merged tables and before the packages' `stream/` folders. A key two packages give stays the earlier package's (`(load_order, id)`); an entry that cannot be read, or is of another type than `ext`, is skipped with one log line. Live Rescan rebuilds the folder. `enable_stock_entries = false` turns it off.

One summary line per scan, then one line per skip:

```text
[vise-vfs] stock entries (<scan>): <n> added, <n> skipped, <bytes> bytes from <n> manifest(s)
```

## Configuration (`vise-vfs.ini`)

Optional INI placed in the runner directory (or `plugins/vise-vfs.ini`):

```ini
[vfs]
enabled = true
mods_dir = mods
enable_stream_overrides = true
stream_dir = mods/stream
log_redirects = false
log_first_hits = true
allow_rpf_overrides = true
max_files = 65536
enable_byte_ranges = true
enable_table_merge = true
enable_stock_entries = true
```

## In-Game Controls (`vise-menu.asi`)

When `vise-menu.asi` is loaded, `vise-vfs.asi` automatically registers a **VFS Loose-File Loader (`mods/`)** submenu under **Extensions & Custom Menus**:
- **Enable Loose-File Redirection** — toggle Layer 1 `mods/` mount redirection live without restarting
- **Enable Stream Overrides (`mods/stream/`)** — toggle Layer 2 `mods/stream/` streaming interception live
- **Rescan `mods/` & `mods/stream/`** — hot-reload added or removed files in `mods/` and `mods/stream/`
- **Verbose Redirect Logging** — log every redirected file open to `vise.log`
- **Log VFS Status & Hit Stats** — print Layer 1 stats (active mounts, overrides, lookups, hits) and Layer 2 stats (`stream_files`, `mount_intercepts`, `addons`, `late_replacements`, `skipped_loaded`) to `vise.log`

## How It Works (Zero Static Patching)

- **Layer 1 (`fiDevice` VFS):**
  - Validates the GTA VI `1.0.2.1` (`game_scarlett_master.exe`) PE64 image fingerprint, `rage::fiDevice::GetDevice` thunk prologue (`RVA 0x00968480`), and `rage::fiDeviceLocal::sm_Instance` (`RVA 0x078F5EB0`).
  - Pre-indexes `mods/` into an `O(1)` thread-safe hash map so non-overridden files incur zero disk I/O.
  - Clones `fiDeviceLocal`'s 81-slot vtable (`RVA 0x062FDAE0`), overriding the 17 path-taking methods (`OpenEx`, `OpenBulk`, `CreateBulk`, `CreateEx`, `Delete`, `Rename`, `MakeDirectory`, `UnmakeDirectory`, `GetDiskFreeSpace`, `GetFileSize`, `GetFileTime`, `SetFileTime`, `FindFileBeginEx`, `FindFileBegin`, `FixRelativeName`, `GetAttributes`, `SetAttributes`) plus `GetDebugName`, while inheriting all 63 handle/async/DirectStorage methods verbatim.
- **Layer 2 (`RawStreamer` & `strPackfileManager`):**
  - Verifies `RawStreamer::sm_Instance` (`RVA 0x07BC7FC0`, vtable `0x0631CDD0`, collection `0`) and the exact 16-byte position-independent prologue of `strPackfileManager::RegisterStreamingFile` (`RVA 0x0258E220`).
  - Binds each file in `mods/stream/` to `RawStreamer` via `GetEntryIndex` (`+0x2A8`) and indexes it by `(fileTypeId, hash32)` and `(fileTypeId, hash64)` for `O(1)` lookup.
  - Intercepts `.rpf` asset registration at mount time (`fiCollection::GetCollection`, `RVA 0x04EFC9F0`) to swap matching handles to `RawStreamer` collection `0`, and runs a safe main-thread sync pass (`GetStreamingModuleByTypeId` `0x055AEC90`, `MakeStrIndex` `0x04D9EDB0`, `IsLoaded` `0x04E51F40`, `SetObjectHandle` `0x05561790`, `SetResourceFlag` `0x055AEC40`) to register brand-new add-on assets and safely rebind unloaded slots.
  - Requests add-on `.ztyp` resources through the game's permanent MapTypesStore path on the title thread after streaming registration. Look for `[stream:requested_map_types]` in the log.
  - On the first title-thread tick after the stream hook is live, logs one read-only headroom line for the addon pools (`ztyp`, `zft`, `zdr`, `ztd`, `zcd`, `mrf`, `zmap`, `zmt`). Example: `[vise-vfs] streaming pool headroom: ztyp=1192/7500 free, zft=9112/64600 free`. A tracked pool with 64 or fewer free slots is tagged `[LOW]` and the line is a warning. These pools do not grow after startup; the next pop past the last free slot faults.
- Animation loose files (`.zcd`, `.mrf`, `.zfd`, `.zmmd`) are pre-flight checked before `RawStreamer` bind. A `.zcd` clip table is read from the RSC8 system page (virtual base `0x50000000`). A `.mrf` must be a raw MoVE v19 graph: the header, `countA`/`countB` hash arrays, and packed `(hash, type)` signal table have to consume the file exactly. Registered, mount-intercepted, and late-replaced assets are published on the VISE event bus as `vise.vfs.anim_registered` and `vise.vfs.anim_catalog_updated`. A `.mrf` that enters `RegisteredAddon` or `InterceptedAtMount` also emits `vise.vfs.animgraph_registered`. The catalog row is `kind: "network_def"` with `version`, `name_hash`, `signal_count`, `signals` (`hash` + `kind`), and `state_count` when a StateMachine node is present. Other plugins can copy a JSON snapshot through `vise_vfs_get_anim_catalog_v1`.
- Cleanly restores both hooks (`0x00968480` and `0x0258E220`) and drains in-flight calls on `VISE_PLUGIN_SHUTDOWN`.

See [`docs/re-deep/rage9-fidevice-vfs-1.0.2.1.md`](../../docs/re-deep/rage9-fidevice-vfs-1.0.2.1.md) for the complete binary reverse-engineering reference.
