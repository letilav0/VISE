# GTA VI Xbox Series `1.0.2.1` - Ambient Ped Speech: Request Layout, Forcing Any Line, Variations and Subtitles (In-Game Findings)

Scope: build `1.0.2.1` (`game_scarlett_master.exe`, Xbox Series package), offline single player, results from 2026-12-07 and 2026-12-08. Everything in the tables was either called in the running game, read back from memory, or heard and seen on screen; each row says which, with the date. Addresses are title-image RVAs (image base `0x140000000`, add the module base at run time). Static background for the natives is in [natives-verified-1.0.2.1.md](../natives-verified-1.0.2.1.md); this page records what the natives do when used. A line of speech is identified by three values: a voice, a context and a variation. Do not paste the voice or context tables into issues; the record layouts and a few example values below are enough to rebuild them (method at the end).

Verification tags: **[called]** native called and the result read; **[heard]** the line was audible or its subtitle shown; **[mem]** read from game memory at run time; **[hook]** observed by hooking the game function; **[code]** read from disassembly only (kept apart, not relied on).

---

## 1. Natives

| Native | Hash | RVA | Finding |
| :--- | :--- | :--- | :--- |
| `PLAY_PED_AMBIENT_SPEECH_NATIVE` | `0xD72BDB9D71FB0122` | `0x04BF3050` | `(ped, request*) -> bool`. A request with only the context set returns 1 and says nothing. The scripts' template (section 2) speaks. Refuses contexts that are not "default level" ones (result `0x16`); conversation line ids are refused. **[called, hook] 2026-12-07/08** |
| `_GET_PLAYING_SPEECH_CONTEXT` | `0x56C92433B5671DD7` | `0x04BF4970` | `(ped) -> hash`: context playing now, 0 when silent. Changes per line on the player and on AI peds, including mission dialogue. **[called] 2026-12-07** |
| `_GET_LAST_PLAYED_SPEECH_FOR_PED` | `0x897996699400483D` | `0x04BF44A0` | `(ped) -> hash`: last context said. The game stores a mixed form of the id; the native returns the whole context hash, so it equals what the play native takes. **[called] 2026-12-07** |
| `GET_AMBIENT_VOICE_NAME_HASH` | `0xAB0564C417F0A05F` | `0x04BF3B80` | Returns a **pointer to a runtime voice object** (objects 0x18 apart across peds), not a hash. The player reads 0 until a voice is set. **[called] 2026-12-07/08** |
| `STOP_PED_SPEAKING` | `0xAADF1C2C629B28BF` | `0x04BF8B40` | `(ped, true)` mutes the ped. **[called] 2026-12-07** |
| `GET_PLAYER_INTERACTION_TARGET_ENTITY` | `0x3CD0DB1EC11E0857` | `0x04501370` | `(player 0, out entity[2 cells], false, false) -> bool`; returns the NPC the player faces or engages. Scripts never call it. **[called]** |
| `GET_IS_PED_RESPONDING_TO_POSITIVE_INTERACTION` | `0x14C1554868ED714E` | `0x04BCB3E0` | `(npc, playerPed) -> bool`: 1 after a Greet. **[called]** |
| `GET_IS_PED_RESPONDING_TO_NEGATIVE_INTERACTION` | `0x1991F7DB3CDE4539` | `0x04BCB330` | Same arguments: 1 for about 3 s after a Provoke. **[called]** |

Hooked during normal play but never called by the scripts that ran (0 calls seen): `CREATE_NEW_SCRIPTED_CONVERSATION`, `ADD_PED_TO_CONVERSATION`, `GET_CURRENT_SCRIPTED_CONVERSATION_LINE`, `IS_SCRIPTED_SPEECH_PLAYING`, `PLAY_AMBIENT_SPEECH_FROM_POSITION`. `IS_SCRIPTED_CONVERSATION_PLAYING` is polled about 60 times a second and is not tied to the interaction prompt. **[hook] 2026-12-07**

## 2. Request struct of the native path

Layout as the game's own calls fill it (traced and replayed **[hook, called] 2026-12-07/08**):

| Offset | Size | Field |
| :--- | :--- | :--- |
| `+0x08` | 8 | context-name object pointer; `0` = use the hash at `+0x10` |
| `+0x10` | 4 | context (the whole hash) |
| `+0x14` | 4 | non-zero and different from the line playing: forces play |
| `+0x18` | 4 | variation, `> 0` fixes it; scripts pass `-1` |
| `+0x1C` | 4 | params hash; scripts pass `0xA7D938A5` (not a voice). The shop-exit call carries `0x3CA9FB81` here, which is an audio object of the voice type: do not assume one meaning |
| `+0x24` / `+0x28` | 4 / 4 | `4` / `2` as scripts pass them |
| `+0x2C` | 16 | entity spoken to (all zero = none) |
| `+0x40` | 8 | `0x0001010100000002` as scripts pass it |

The struct as 8-byte cells from `+0x00`, as scripts fill it with no entity spoken to: `[0, ptr or 0, context, 0xA7D938A5_FFFFFFFF, 0x4_00000000, 2, 0, 0, 0x0001010100000002]` (cell 1 is `+0x08`, cell 2 is `+0x10`, cell 8 is `+0x40`). The 16-byte entity spoken to starts at byte `+0x2C`, so it fills the high half of cell 5, cell 6 and the low half of cell 7. A request byte at `+0x12 == 1` lets a "high" context through. Failure results seen inside the decision function (`0x02A9AB50`): `0x4B-0x4F` ok, `0x3E` no line, `0x3B` random chance dropped it, `0x16` context level too high, `0x46` duplicate, `2` no context. **[hook] 2026-12-07/08**

Shop example: a script calls the native once when the player leaves a shop's browse screen; not every exit plays a line (second try: call made, nothing heard). **[hook, heard] 2026-12-08**

## 3. Forcing a context the native refuses (what worked)

The native refuses non-default contexts. The engine's own submit path does not. It still needs a ped with an ambient voice whose bank holds the context: the player stays silent until given a voice, and a context missing from the voice's bank plays nothing (below and section 5). Steps that played the line, **[heard] 2026-12-08, 5 of 5 on a shopkeeper and 5 of 5 on a spawned street ped; the game also drew its subtitle**:

1. Allocate a zeroed, 16-byte-aligned block of `0x1E0` bytes (the request).
2. `0x007D1E30(req)` - request init (the same function the interaction code uses).
3. `0x02A9E610(req, params)` - `params` `0xF85DD899` = force, `0x3CA9FB81` = standard.
4. Write the context hash as a `u32` at `req+0x130`.
5. `0x01799750(pedObject, req)` - plays; returns a non-zero handle-like value. `pedObject` is the ped's engine object, not the script handle.
6. Cleanup: `0x003C9020(req+0x120)`; if the `u16` at `req+0xE2` is non-zero and the `u64` at `req+0xD8` is above `0x10000`, free that pointer with `0x04D9C130`.

Failure modes: **copying a filled request from another call fails** (stale pointers inside it; replays heard nothing) - always init, then set params, then write the context. Calling the interaction fill function `0x02CBEB70` with a stale interaction record **crashed the game** **[called] 2026-12-08**. On the **player** the game accepts the request (handle returned) and nothing is heard while the player's ambient voice is 0 (2 of 2 runs); give the player a voice first (section 5).

Example contexts that played on a street ped (whole hashes, **[heard] 2026-12-08**): `0x9C023ECA` greet, `0x9123729A` greet_friendly, `0x7544FF0B` taunt, `0x697B520F` thanks, `0x9AE2B3FC` bye, `0xA2BF3AD2` insult, `0x8A9AE125` cheer. `curse` and `shocked` were not played on that voice.

## 4. Variations and line names

| Finding | Evidence |
| :--- | :--- |
| Write a 1-based variation as a `u32` at `req+0x154` before step 5 and that variation plays. Greet var 1/2/3 gave three different lines on one voice; var 4 played nothing because that voice has three. Natural requests show `-1` there ("not picked yet"). | **[heard, hook] 2026-12-08** |
| `0x025AC930(voice, context, variation) -> 1` if the voice has that variation. Use it as a guard before forcing. | **[called] 2026-12-08** |
| `0x051A7560(out, in{voice u32 @0, context u32 @8})`: `out+0x2C` is the variation count (street voice greet 3, protagonist greet_friendly 10, thanks 2). `out+0x28` is an unidentified hash, not a line key. | **[called] 2026-12-08** |
| The context hash is the unfinished (before the final mix) one-at-a-time hash of a line name without its number. Line `<context>_NN` therefore has stream id `joaat(name) & 0x1FFFFFFF`; checked for `generic_greet_01/02/03` (`0x0F70B760`, `0x1D66534B`, `0x0A1BECB5`) against the voice's sound bank. From a context hash and a stream id the variation follows by trying `NN = 01..count`. | **[mem], computed against live playback, 2026-12-08** |
| Voice hash = the whole joaat of the voice's file name (a street voice `0466_a_f_y_civ_black_rural_mid_shouter_01` gives `0x851AB458`; the two protagonists `0x257E5BAC` and `0x2FE5AF54`). It shows as the low 32 bits of the speaker id passed to the line function `0x02A91C10`. | **[hook] 2026-12-08** |
| The **subtitle key** of the variation actually played (a different value from the stream id) is the second argument of `0x02A91C10(speaker, lineKey, ...)`. Its derivation from the name was not found (joaat of the name, seeded and voice-combined forms all failed). | **[hook] 2026-12-08** |

## 5. Voices

- Reading: `GET_AMBIENT_VOICE_NAME_HASH` gives an object pointer (section 1); the voice hash is the joaat of the voice file name and appears in the speaker id of each line. **[called, hook]**
- Giving the player a voice: with the player's ambient voice set, forced lines on the player are heard and the player's own Greet interaction speaks in that voice (line function showed speaker id `0x5482FE5AF54`, voice `0x2FE5AF54`). Contexts missing from the new voice's bank play nothing (greet, bye, insult, taunt gave nothing for one protagonist voice; greet_friendly, thanks, cheer, curse, shocked played). **[heard] 2026-12-08**
- The native used for the switch is listed under "Not confirmed" (naming and reliability disagree between our notes).

## 6. Subtitles and line text

| Finding | Evidence |
| :--- | :--- |
| A forced line on a spawned ped draws its subtitle with speaker tag and text (taunt on a street vagrant). | **[seen] 2026-12-08** |
| Each loaded voice has an in-memory text table: sorted 16-byte rows `[u32 key, u32 0, u64 pointer to string object]`; the string object holds a vtable and a `char*`. One street voice had 417 rows. Lookup is a binary search in `0x00C3F620` called from `0x0375D2A6`; the text copy is made at `0x03758710`. | **[mem, hook] 2026-12-08** |
| Text may carry timing tags `~sl:DELAY:DUR~` between sentences. | **[mem] 2026-12-08** |
| The same text tables exist as `.zldbmt` resources per voice and per language, with identical keys across languages. One protagonist voice held 15,200 rows. Layout of a resource once decoded from its archive: a block of sorted 16-byte rows `[u32 key, u32 0, u64 (text index << 24) | 1]` and a block of NUL-separated UTF-8 strings in index order; the two blocks are found from adjacent descriptors `(u32 0x101, u32 size, u64 ptr)` (rows) and `(u32 0x10, u32 size, u64 ptr)` (texts), where `ptr` is `0x50000000` plus the file offset. | **[checked against the in-memory key and text] 2026-12-08** |
| Which key a context resolves to changes between plays of the same context (the variation is picked per play), so log the key rather than assuming one. | **[hook] 2026-12-08** |

## 7. Recipes

**Make a street ped say a specific line.** (1) Resolve the ped object. (2) Optionally check `0x025AC930(voice, context, variation)`. (3) Build the request as in section 3, write the variation at `+0x154`. (4) Play and free. Expect the subtitle; expect nothing if the voice has no such context.

**Read what a ped is saying.** Poll `_GET_PLAYING_SPEECH_CONTEXT` (context while speaking, 0 otherwise) and `_GET_LAST_PLAYED_SPEECH_FOR_PED` (last context). Neither gives the variation; the exact line key is only visible by hooking `0x02A91C10`.

**Learn the voice and context list without dumping tables.** Hash a known voice file name, search memory for the value, keep the hit inside a run of same-shaped records, and walk it, following its pointers.

## 8. Not confirmed

- **Voice switch native `0x86D46EAE7127A875`** (RVA `0x04BF8350`, signature `e,i`, named `SET_AMBIENT_VOICE_NAME` by the name table): one early note records it doing nothing, later notes record it switching a spawned ped and the player and reading back correctly. Treat as unproven until reproduced.
- Why lines on ped copies sometimes report `said=false`, and where the picked variation can be read after play (the request field stays `-1` in the caller's copy): unresolved.
- A hand-written ambient-speech creation native (`_CREATE_NEW_SCRIPTED_PED_AMBIENT_SPEECH`, RVA `0x04C0C480`) shares the request layout by disassembly only; not called.
- Lip-sync: no separate script native was found; mouth movement is driven by per-line `crClipDictionary` viseme clips loaded during speech preparation (see section 11 for binary-verified loader RVAs and Issue #278 RE notes).

---

## 9. Native Bottom-Center Subtitles (`SubtitleData`)

The game's bottom-center subtitle renderer is driven through a singleton `SubtitleData` object with a lock-free bounded MPMC command ring buffer. All RVAs and entry bytes below were independently verified against `1.0.2.1` (`game_scarlett_master.exe`, `ImageBase = 0x140000000`) **[code]**.

| Symbol | RVA | Verified Entry Bytes (`1.0.2.1`) | Signature / Notes |
| :--- | :--- | :--- | :--- |
| `GetSubtitleData` | `0x022D3360` | `48 8B 05 61 0A 8B 08 C3` | `() -> SubtitleData*`. Loads `[base + 0x0AB83DC8]` (`mov rax, [rip + 0x088B0A61]; ret`). **[code]** |
| `SubtitleData::AddSubtitle` | `0x027F76F0` | `41 56 56 57 55 53 48 83 EC 20 4D 89 C6 89 D5 48` | `(sd, duration_ms: u32, utf8_cstr: const char*) -> u32`. Clamps duration to `0x7FFFFFFF`, allocates a `0x18`-byte entry (`0x04F97130`), initializes it (`0x027F72B0`), and enqueues `op = 1`. Returns non-zero handle. `.pdata` `0x027F76F0..0x027F77FB`. **[code]** |
| `SubtitleData::RemoveSubtitle` | `0x027F7D40` | `44 8B 02 45 85 C0 0F 84 9B 00 00 00 8B 81 C8 00` | `(sd, handle_ptr: uint32_t*) -> void`. Leaf function (`0x027F7D40..0x027F7DE7`). Reads `*handle_ptr`; if non-zero, enqueues `{handle, op = 2}` and zeroes `*handle_ptr = 0`. **[code]** |
| `SubtitleData::AddSubtitleSpeaker` | `0x027F78E0` | `41 57 41 56 41 54 56 57 55 53 B8 30 18 00 00 E8` | `(sd, duration_ms: u32, utf8_cstr: const char*, speaker_hash: u32, speaker_color: u32) -> u32`. Sole two verified `E8` call sites: `0x05212442` and `0x02AAC707`. `.pdata` `0x027F78E0..0x027F7A6E`. **[code]** |

Verified `SubtitleData` layout fields from disassembly of `0x027F76F0`, `0x027F78E0`, and `0x027F7D40` **[code]**:
- `+0xB8` (`u32`): atomic monotonically incrementing handle counter (`lock xadd`, skips `0`).
- `+0xC0` / `+0xC4` / `+0xC8` (`u32`): command ring capacity (power of 2), consumer head, and producer tail (`lock cmpxchg`).
- `+0xD0` (`u32*`): per-slot sequence array.
- `+0xD8` (`struct { u64 payload; u32 op; u32 pad; }*`): 16-byte command ring (`op = 1` add entry pointer, `op = 2` remove handle).
- `+0xE0` (`u8`): speaker-name display flag checked by `AddSubtitleSpeaker` (`and al, [sd + 0xE0]`); when enabled and `speaker_hash != 0`, resolves the speaker string via `0x010FBF80(speaker_hash, 1)` and formats it via `0x027F7A70`.
- `+0xE1` (`u8`): accessibility tone-tag flag passed to `0x027F7800` (filters `~tone~`-only lines when clear).

### VISE Built-In Native API

VISE exposes the verified `1.0.2.1` path as two built-in natives in `core/src/subtitle.cpp` (registered on `1.0.2.1` only after prologue verification):

| Native | Hash | Signature | Behavior |
| :--- | :--- | :--- | :--- |
| `VISE::_SHOW_SUBTITLE` | `0x5649534553554231` (`VISESUB1`) | `(const char* text, int32_t duration_ms) -> uint32_t` | Validates non-null, non-empty, non-whitespace printable UTF-8; safely caps length at 512 bytes on a UTF-8 codepoint boundary; clamps `duration_ms` (`<= 0` -> `4000`, `> 30000` -> `30000`); invokes `GetSubtitleData` + `AddSubtitle` under SEH fault guard and tracks the returned handle. Returns handle `> 0` on success, `0` on failure. |
| `VISE::_CLEAR_SUBTITLE` | `0x5649534553554230` (`VISESUB0`) | `(uint32_t handle) -> bool` | Invokes `GetSubtitleData` + `RemoveSubtitle` under SEH fault guard. If `handle == 0`, clears the last handle tracked by VISE (if any). Returns `true` if a removal was submitted. |

---

## 10. In-Engine 3D Custom Speech Pipeline (`xapu.dll` / `audDecoderOpusHardware`)

Summary of GitHub Issue #278 research for routing arbitrary-length custom audio through a real `audSpeechAudioEntity` speech slot (preserving RAGE 3D spatialization, room occlusion, distance rolloff, volume sliders, and mixer ducking).

### Binary-Verified Static Anchor Points (`1.0.2.1`) **[code]**

- **`xapu.dll` PE IAT slots**: `XApuDequeueResult` at `0x06794148` (import hint RVA `0x067978E0`), `XApuEnqueueCommand` at `0x06794158` (import hint RVA `0x06797906`).
- **`audSpeechAudioEntity::PrepareSpeech` vtable slots**: `0x0631EE08` -> `0x02A9B810`, `0x0631F1C8` -> `0x02A9B810`, `0x0631F0A8` -> `0x02A9C100`.
- **`SpeechPrepareWaveData` vtable slots**: `0x0631EE18`, `0x0631F0B8`, `0x0631F1D8` -> `0x012D7CB0`.
- **Sound / decoder vtable slots**:
  - `audSpeechSound::Init`: `0x065F93F8` -> `0x043D24F0`
  - `audSpeechSound::AudioPrepare`: `0x065F9420` -> `0x043D2860`
  - `audSimpleSound::AudioPrepare`: `0x065F9090` -> `0x043CBA10`
  - `audWavePlayer::InitDecoder`: `0x065F4F10` -> `0x0007FC70`
  - `audDecoderOpusHardware::SubmitPacket`: `0x065F4750` (`vt+0x20` of vtable `0x065F4730`) -> `0x052DCA40`
- **`E8` call sites for PCM slot setup / mixer handoff**:
  - `0x043D2B2D` (`audSpeechSound::SetWave` -> `audPcmSlotSetup` `0x04FFFBA0`)
  - `0x043D2B51` and `0x04FFF7FA` -> `PushAudioCmd` `0x04FFFA40`

### Runtime RE Notes (Issue #278, not yet exercised live by VISE)

- `xapu.dll` (`IShapeXmaContext` / Opus hardware decoder) command opcodes: `ACTIVATE = 1`, `DEACTIVATE = 2`, `PROCESS = 3`, `RESET = 5`.
- `audSpeechAudioEntity` fields: `[sp_ent + 0x1D8]` cached `crClipDictionary*`, `[sp_ent + 0xA30]` canonical voice hash (`+0xA34` scene override), `[sp_ent + 0xA64]` `LeadIn_ms` (zeroing aligns audio sample 0 with viseme frame 0).
- Extending custom audio past a carrier wave's duration inside `audWavePlayer::InitDecoder`:
  - Update `[wp + 0xD8]` (`total_ch_samples`) and `[wp + 0xDC]`, zero `[wp + 0xE4]`, clear bit 26 (`IS_LOOPED`) at `[wp + 0x114]` while preserving bit 27 (`IS_STREAMED`).
  - Update the mixer sample-count table at `base + 0x09AEB630 + 0x23A8 + pcm_id * 0x10` (`+0x00` sample count, clear bit 18 at `+0x0C`).
- `audDecoderOpusHardware::SubmitPacket` maintains two packet slots at `dec + 0x10 + slot_i * 0x60` (`+0x08` `data_ptr`, `+0x2C` `end_sample`, `+0x30` `loop_start_sample`, `+0x34` `loop_end_sample`, `+0x38` `loop_start_offset`, `+0x3C` `i32 loop_start_block = 0` for block-0 wrap, `+0x59` `is_final_packet = 0`; `[dec + 0xE0]` = `u8` channel count).
- Closing the cross-thread `InitDecoder` race before mixer dequeue involves intercepting `audPcmSlotSetup` (`0x043D2B2D`, duration in `r9d`) and `PushAudioCmd(pcm_id, 0xB14F6259, wave_ref)` (`0x043D2B51` / `0x04FFF7FA`); `audPcmSourcePool` is reported at base `0x09AF29F8` with stride at `0x09AF2A04`.

---

## 11. Synchronized Native Viseme Lip-Sync (`RSC8` v8001 `crClipDictionary`)

Summary of GitHub Issue #278 research for driving live facial lip-sync via per-line `crClipDictionary` viseme clips loaded during speech preparation.

### Binary-Verified Static Anchor Points (`1.0.2.1`) **[code]**

- **`E8` call sites**:
  - `0x012D7F1B` (`SpeechLoadClipRsc8` -> `SpeechGetClipDict` `0x002017B0`)
  - `0x00200AF7` (`Speech_GetClip_inner` -> `SpeechGetClipDict` `0x002017B0`)
  - `0x0020183D` (`SpeechGetClipDict` -> `CreateClipDictFromRsc8` `0x02A9B9A0`)
- **Direct relocation pipeline entry points**:
  - `Rsc8BlockMap` at `0x04EFC8C0`
  - `Rsc8RelocPush` at `0x050F7620`
  - `crClipDictionary::Init` at `0x0023C460`
  - `Rsc8RelocPop` at `0x050F7570`
- **String & trap anchors**:
  - `"Viseme animation data"` in `.rdata` at `0x06785D67`
  - `int3` (`0xCC`) trap instruction at `0x02A9BB96` inside `crClipDictionary` teardown

### Runtime RE Notes (Issue #278, not yet exercised live by VISE)

- Running the relocation pipeline (`Rsc8BlockMap` -> `Rsc8RelocPush` -> `crClipDictionary::Init` -> `Rsc8RelocPop`) constructs a live `crClipDictionary` (runtime vtable `0x0631FB60`) directly in memory, bypassing the 50-slot global clip cache at `0x07BD0E48`.
- **Refcount teardown hazard**: pin `[dict + 0x10] = 0x1000` (refcount) on synthetic dictionaries, or speech teardown decrements the refcount to zero and hits the `int3` trap at `0x02A9BB96`.
- A single-block (`<= 0xFFF0` bytes) synthetic `RSC8` v8001 (`0x41`) `crClipDictionary` driving the 90 sorted facial viseme channels from PCM formant/loudness envelopes enables synchronized lip-sync on any ped for arbitrary custom audio.
