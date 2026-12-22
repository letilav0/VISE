# GTA VI `1.0.2.1` (`game_scarlett_master.exe`) — Timecycles, AnimPostFX, Interiors / IPLs & Spawnable Props

> **License:** MIT  
> **Target Binary:** `game_scarlett_master.exe` (Xbox Series X|S `1.0.2.1`, `ImageBase = 0x140000000`, `SizeOfImage = 0x0B06D000`, `TimeDateStamp = 0x6AF783D4`)  
> **Machine-Readable Companion:** [`interiors-props-timecycles-1.0.2.1.json`](./interiors-props-timecycles-1.0.2.1.json)

## Verification Standard & Retail Master Binary Architecture

Every native signature, script cell layout, hash, RVA, and asset identifier in this document is **directly verified in `game_scarlett_master.exe`**. No GTA V or RDR2 lists were copied without binary proof.

Because `game_scarlett_master.exe` is a stripped retail master build, bulk content catalogs (timecycle XML modifiers, AnimPostFX stacks, IPL/YMAP manifests, MLO/YTYP interior definitions, and prop archetypes) live inside RPF archives and are loaded at runtime. The executable embeds:
- Pre-hashed **32-bit `JOAAT32`** constants (`0x144FC21D0`, dispatcher `0x144FC2180`) for **Timecycle Modifiers**, **AnimPostFX**, **Interior Entity Sets**, **Room Keys**, and **PropSets**.
- Pre-hashed **64-bit `MM3-64`** constants (`0x144F66DE0`, dispatcher `0x144F66800`) for **`CModelInfo` prop/ped/vehicle archetypes (`+0x60`)**, **IPLs**, and **Interior MLO archetype names (`CInteriorProxy+0x110`)**.
- Select `.rdata` strings hardcoded for engine subsystems (e.g., `Prop_Am_CS_Construction_Lift_01a_Anim`, `*_batchlod`, `uw_tc_mod`, `common:/data/InteriorGroups`).

### Hash Width Quick Reference for VISE / Luau Modders

| Subsystem | Hash Algorithm | Width | Engine Resolver |
| :--- | :--- | :---: | :--- |
| Timecycle Modifiers (`GRAPHICS::`) | `JOAAT32` (`atStringHash`) | **32-bit (`u32`)** | `tcManager::FindModifier` (`0x00494D20`) |
| AnimPostFX Stacks & Tags (`GRAPHICS::`) | `JOAAT32` (`atStringHash`) | **32-bit (`u32`)** | `AnimPostFX::Find` (`0x028DFD70`) |
| Interior Entity Sets & Room Keys (`INTERIOR::`) | `JOAAT32` (`atStringHash`) | **32-bit (`u32`)** | `CInteriorProxy` `+0xFC` / `+0x128` |
| PropSets (`PROPSET::`) | `JOAAT32` (`atStringHash`) | **32-bit (`u32`)** | Hash table @ `0x14ABCC538` / `0x14ABCC548` |
| IPLs (`STREAMING::*_IPL_HASH`) | `MM3-64` (`0x144F66DE0`) | **64-bit (`u64`)** | Swiss table @ `0x149DF7928` (`0x023D72A0`) |
| Interior MLO Names (`INTERIOR::`) | `MM3-64` (`0x144F66DE0`) | **64-bit (`u64`)** | `CInteriorProxy+0x110` (`0x055B05B0`) |
| Spawnable Props / Objects (`OBJECT::`, `STREAMING::`) | `MM3-64` (`0x144F66DE0`, ns=5) | **64-bit (`u64`)** | `CBaseModelInfo+0x60` (`0x000BF810`) |

---

## 1. Timecycles & AnimPostFX (`GRAPHICS::`)

### 1.1 Breaking ABI Changes vs GTA V

1. **All string-based Timecycle & AnimPostFX natives are removed in `1.0.2.1`**: `SET_TIMECYCLE_MODIFIER`, `PUSH_TIMECYCLE_MODIFIER`, `POP_TIMECYCLE_MODIFIER`, `SET_EXTRA_TIMECYCLE_MODIFIER`, `ANIMPOSTFX_PLAY`, `ANIMPOSTFX_STOP`, and `ANIMPOSTFX_IS_RUNNING` do not exist.
2. **`GRAPHICS::SET_TRANSITION_TIMECYCLE_MODIFIER` (`0x0B7E27F3006D85F6`) takes a `u32` JOAAT32 hash**, NOT a `const char*` string.
3. All `GRAPHICS::` stubs acquire global native mutex `0x14AAD44E0` (`0x00004B40` / `0x04D9DAB0`) and are **live and functional** (zero stubs).
4. All script-invoked AnimPostFX natives operate on **layer `0x14` (20)** inside `g_animPostFXMgr` (`0x14AB76118..0x14AB76778`, command queue lock `0x14AB76158`).

### 1.2 Verified Timecycle Natives (`g_timeCycle` @ `0x14AB468C0`)

Script state globals: `m_scriptModifierIndex` (`i32` @ `0x14AB4BB04`), `m_scriptModifierStrength` (`f32` @ `0x14AB4BB08`), `m_transitionModifierIndex` (`i32` @ `0x14AB4BB0C`), `m_transitionStartStrength` (`f32` @ `0x14AB4BB10`), `m_transitionRate` (`f32` @ `0x14AB4BB14`), `m_transitioningOut` (`bool` @ `0x14AB4BB18`).

| Native | Hash | Stub RVA | Impl RVA | Status | 1.0.2.1 Script Cell Layout & Return |
| :--- | :--- | :--- | :--- | :---: | :--- |
| `GRAPHICS::_SET_TIMECYCLE_MODIFIER_BY_HASH` | `0xDF6B189FEBC2F881` | `0x03C16530` | `0x03C23680` | **live** | (`+0x00` u32 `modifierHash`) -> `void` |
| `GRAPHICS::CLEAR_TIMECYCLE_MODIFIER` | `0x29CB6E04F1C0B50D` | `0x03C066F0` | `0x03C35F40` | **live** | (*(none)*) -> `void` |
| `GRAPHICS::SET_TIMECYCLE_MODIFIER_STRENGTH` | `0x3AB3C0C80248B363` | `0x03C16580` | `0x03C23670` | **live** | (`+0x00` f32 `strength`) -> `void` |
| `GRAPHICS::SET_TRANSITION_TIMECYCLE_MODIFIER` | `0x0B7E27F3006D85F6` | `0x03C16820` | `0x03C234A0` | **live** | (`+0x00` u32 `modifierHash`, `+0x08` f32 `transitionTimeSeconds`) -> `void` |
| `GRAPHICS::SET_TRANSITION_OUT_OF_TIMECYCLE_MODIFIER` | `0xDF26AA2B44938F80` | `0x03C167D0` | `0x059872B0` | **live** | (`+0x00` f32 `transitionTimeSeconds`) -> `void` |
| `GRAPHICS::GET_TIMECYCLE_MODIFIER_INDEX` | `0x6C1D4C2C58FAC6BD` | `0x03C0C9D0` | `0x03C2DC50` | **live** | (*(none)*) -> `i32` |
| `GRAPHICS::_SET_ATMOSPHERE_TIMECYCLE_PARAM` | `0x547E6D1C1BBD6D88` | `0x03C126B0` | `0x03C28600` | **live** | (`+0x00` u32 `modifierHash`, `+0x08` i32 `paramIndex`, `+0x10` f32 `value`) -> `void` |

### 1.3 Verified AnimPostFX & Vision Natives

| Native | Hash | Stub RVA | Impl RVA | Status | 1.0.2.1 Script Cell Layout & Return |
| :--- | :--- | :--- | :--- | :---: | :--- |
| `GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH` | `0x4750A74C6472A2B3` | `0x03C0FC80` | `0x05DAABF0` | **live** | (`+0x00` u32 `stackHash`) -> `void` |
| `GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH_TIMED` | `0x5EB9148687FC9B77` | `0x03C0FC30` | `0x03C2AC70` | **live** | (`+0x00` u32 `stackHash`, `+0x08` i32 `durationMs`) -> `void` |
| `GRAPHICS::_STOP_ANIMPOSTFX_STACKHASH` | `0x0A91EC79125A3413` | `0x03C17370` | `0x03C227E0` | **live** | (`+0x00` u32 `stackHash`) -> `void` |
| `GRAPHICS::ANIMPOSTFX_STOP_ALL` | `0xB39B02DE99A9F5F2` | `0x03C17330` | `0x05C3B150` | **live** | (*(none)*) -> `void` |
| `GRAPHICS::_STOP_ALL_ANIMPOSTFX_BY_TAG` | `0xABE54678528B3DD5` | `0x03C172E0` | `0x03C227F0` | **live** | (`+0x00` u32 `tagHash`) -> `void` |
| `GRAPHICS::_IS_ANIMPOSTFX_STACKHASH_PLAYING` | `0x651F95D81107C58A` | `0x03C0D5F0` | `0x03C2CD90` | **live** | (`+0x00` u32 `stackHash`) -> `BOOL` |
| `GRAPHICS::_FORCE_FINISH_ANIMPOSTFX_STACKHASH` | `0x03A0BBFA38903B3D` | `0x03C088B0` | `0x03C32880` | **live** | (`+0x00` u32 `stackHash`) -> `void` |
| `GRAPHICS::_ANIMPOSTFX_GET_STACKHASH` | `0x6E0032647BD3336B` | `0x03C056B0` | `0x03C37350` | **live** | (`+0x00` u32 `effectNameHash`) -> `u32` |
| `GRAPHICS::_PRELOAD_POSTFX` | `0xD4042B270C1FC6CD` | `0x03C0FD20` | `0x05B13C40` | **live** | (`+0x00` u32 `stackHash`) -> `void` |
| `GRAPHICS::ANIMPOSTFX_IS_PRELOADING_BY_STACKHASH` | `0x64792738A6157FF8` | `0x03C0EDD0` | `0x03C2BB30` | **live** | (`+0x00` u32 `stackHash`) -> `BOOL` |
| `GRAPHICS::_RELEASE_ANIMPOSTFX_STACKHASH` | `0xDF7A164CC7262AF0` | `0x03C107E0` | `0x03C2A240` | **live** | (`+0x00` u32 `stackHash`) -> `void` |
| `GRAPHICS::_SET_ANIMPOSTFX_STRENGTH` | `0xA4D48DB9354B22D2` | `0x03C12590` | `0x03C28660` | **live** | (`+0x00` u32 `stackHash`, `+0x08` f32 `strength`) -> `void` |
| `GRAPHICS::_SET_ANIMPOSTFX_TRANSITION_PARAMS` | `0x51E810D95B44FFF6` | `0x03C125E0` | `0x03C28630` | **live** | (`+0x00` u32 `stackHash`, `+0x08` vec2_packed_8B `inParams`, `+0x10` vec2_packed_8B `outParams`, `+0x18` f32 `durationOrBlend`) -> `void` |
| `GRAPHICS::_SET_ANIMPOSTFX_USER_POTENCY` | `0xE923AD9F068D0F54` | `0x03C12660` | `0x03C28620` | **live** | (`+0x00` u32 `stackHash`, `+0x08` i32 `slotOrMode`, `+0x10` f32 `potency`) -> `void` |
| `GRAPHICS::_SET_ANIMPOSTFX_POSITION` | `0x8D49840EF45D8215` | `0x03C12500` | `0x03C28670` | **live** | (`+0x00` u32 `stackHash`, `+0x08..+0x17` Vector3_packed_16B `worldPos`, `+0x18` f32 `radius`, `+0x20` BOOL `flag0`, `+0x28` BOOL `flag1`, `+0x30` BOOL `flag2`, `+0x38` BOOL `flag3`) -> `void` |
| `GRAPHICS::_SET_ANIMPOSTFX_ATTACH_VOLUME` | `0xBA6669384FF81113` | `0x03C124B0` | `0x03C286C0` | **live** | (`+0x00` u32 `stackHash`, `+0x08` i32 `volumeHandle`, `+0x10` i32 `mode`) -> `void` |
| `GRAPHICS::_ANIMPOSTFX_SET_TARGET_ENTITY` | `0xE2CCA3D98906D13D` | `0x03C05710` | `0x03C37300` | **live** | (`+0x00` u32 `stackHash`, `+0x08..+0x17` Entity_16B `entity`) -> `void` |
| `GRAPHICS::_ANIMPOSTFX_SUSPEND_UPDATES` | `0x36A2FD5E51462329` | `0x03C05770` | `0x03C372F0` | **live** | (`+0x00` BOOL `suspend`) -> `void` |
| `GRAPHICS::SET_NIGHTVISION` | `0x2F40D851A5AE175E` | `0x03C159B0` | `0x03C248E0` | **live** | (`+0x00` BOOL `toggle`) -> `void` |
| `GRAPHICS::GET_USINGNIGHTVISION` | `0x52ABE06D336CE110` | `0x03C0CB90` | `0x03C2DBC0` | **live** | (*(none)*) -> `BOOL` |
| `GRAPHICS::_SET_THERMAL_VISION_ACTIVE` | `0xC9A1158E603136A2` | `0x03C164E0` | `0x03C236B0` | **live** | (`+0x00` BOOL `toggle`) -> `void` |

### 1.4 Binary-Verified Timecycle Modifier Hashes (`17` JOAAT32 Hashes)

Directly loaded into `edx` and passed to `tcManager::FindModifier` (`0x00494D20`) or `tcManager::FindModifierIndex` (`0x00682040`). All 17 can be applied immediately via `GRAPHICS::_SET_TIMECYCLE_MODIFIER_BY_HASH(hash)`.

| JOAAT32 Hash | Refs | Caller Function(s) | Binary-Verified Engine Role |
| :--- | :---: | :--- | :--- |
| `0x1791BD90` | 1 | `0x496970` | Applied by 0x00496970 when global byte 0x147B97AAC == 1 (strength from f32 @ 0x147B97A84) |
| `0x18DB9076` | 3 | `0x496970` | Applied by 0x00496970 when bit 0 of 0x147B97AA8 is set, and unconditionally as final base layer of 0x00496970 (strength 1.0f) |
| `0x4B925E2C` | 1 | `0x494eb0` | Secondary blend modifier in 0x00494EB0 when 0x051B40E0() == false and [this+0x1F4] > 0.0f |
| `0x4D8B4F4A` | 1 | `0x496970` | Applied by 0x00496970 when bit 7 (0x80, sign bit of low byte) of 0x147B97AA8 is set (strength 1.0f) |
| `0x7D4EA216` | 1 | `0x496970` | Applied by engine TC stack applicator 0x00496970 when global byte 0x147B97AAD == 1 (strength from f32 @ 0x147B97A94) |
| `0x808AA4C7` | 2 | `0x2067bf0`, `0x494cd0` | Applied in main TC update 0x00494CD0 (called by 0x052A9590) at strength 1.0f; parameter [mod+0x08]+0x04 queried by 0x02067BF0 (called by 0x02E787E0) |
| `0x89FC4A95` | 1 | `0x496970` | Applied by 0x00496970 when bit 3 (0x08) set, 0x1489681F3 == 0, and bit 4 (0x10) clear (paired with 0xFF48E16D) |
| `0x8D18D398` | 1 | `0x494eb0` | Dynamic blend-in/out modifier in 0x00494EB0 (called by 0x00494DB0) using timer [this+0x1D4] / [this+0x1BC] |
| `0x8F0A3CB0` | 1 | `0x496970` | Applied by 0x00496970 when bit 4 (0x10) of 0x147B97AA8 is set (strength 1.0f) |
| `0x929AF883` | 1 | `0x496970` | Applied by 0x00496970 when bit 6 (0x40) set, 0x14AB5CDB2 == 0, and feature check 0x009D3E70(0x7AD775A7) == true (strength @ 0x147B97AA0) |
| `0x98B29522` | 1 | `0x259c110` | Curve/spline-indexed modifier looked up by 0x0259C110 (reads [mod+0x54] into 0x70-byte entry table @ 0x14AB46968; interpolated in 0x04345340) |
| `0x9B84EB48` | 2 | `0x496970` | Applied by 0x00496970 when bit 5 (0x20) of 0x147B97AA8 is set (strength 1.0f) |
| `0xC4219162` | 1 | `0x496970` | Applied by 0x00496970 when bit 2 (0x04) of 0x147B97AA8 is set (strength 1.0f) |
| `0xCBD8C42D` | 1 | `0x496970` | Applied by 0x00496970 when global flag 0x14AB5CDB2 != 0 (strength 1.0f) |
| `0xF2B6FE6C` | 1 | `0x496970` | Applied by 0x00496970 when bit 6 (0x40) set, 0x14AB5CDB2 == 0, and feature check 0x009D3E70(0x7AD775A7) == false (strength @ 0x147B97AA0) |
| `0xFE348D29` | 1 | `0x58b3320` | Spatial timecycle modifier volume registered via tcManager::FindModifierIndex in 0x058B3320 (called by 0x01A7A2E0; up to 32 active volumes @ g_timeCycle+0x14F0) |
| `0xFF48E16D` | 1 | `0x496970` | Applied by 0x00496970 when bit 3 (0x08) set, 0x1489681F3 == 0, and bit 4 (0x10) set (paired with 0x89FC4A95) |

### 1.5 Binary-Verified AnimPostFX Stack Hashes (`39` Stack Hashes + `9` GetStackHash Inputs + `3` Tags)

All 39 stack hashes are directly passed to `AnimPostFX::Start` / `Stop` / `ForceFinish` / `IsPlaying` / `Preload` / `SetStrength` in `game_scarlett_master.exe` and can be triggered via `GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH(hash)`.

#### Preimage-Verified & Vision-Identified Stack Hashes

| JOAAT32 Hash | Verified Name / Role | Refs | Binary Proof |
| :--- | :--- | :---: | :--- |
| `0xBA6F5E18` | *NightVision* | 3 | Night vision PostFX (started/stopped by GRAPHICS::SET_NIGHTVISION @ 0x03C248E0, polled by GRAPHICS::GET_USINGNIGHTVISION @ 0x03C2DBC0) |
| `0x15B714F1` | `CamPushInNeutral` | 2 | joaat32('CamPushInNeutral') == 0x15B714F1; started/stopped in 0x03231580 alongside .rdata 'PLAYER_SWITCH_CUSTOM_SOUNDSET' |
| `0x233BEDAA` | `UI_PauseTransition` | 2 | joaat32('UI_PauseTransition') == 0x233BEDAA; started after 3.0s QPC timer when stopping 0xA2CB4BE0 in same UI/Pause class (0x0031F880 & 0x02350FF0) |
| `0x26B87DAC` | *ThermalVision* | 2 | Thermal vision PostFX (started/force-finished by GRAPHICS::_SET_THERMAL_VISION_ACTIVE @ 0x03C236B0) |
| `0x4C70DCAA` | `PlayerImpactFall` | 2 | joaat32('PlayerImpactFall') == 0x4C70DCAA; started twice in fall-impact damage handler 0x01BD9410 |
| `0xB2895E1B` | `SwitchHUDIn` | 1 | joaat32('SwitchHUDIn') == 0xB2895E1B; stopped in character-switch HUD handler 0x0265B550 |
| `0xF4089660` | `HUD_PauseMenu` | 1 | joaat32('HUD_PauseMenu') == 0xF4089660; stored at [this+0xC8] and started in UI/Pause handler 0x02356A70 (called by 0x02356950 <- 0x02356470) |

#### All Remaining Binary-Verified AnimPostFX Stack Hashes (`32` Uncracked Engine Hashes)

| JOAAT32 Hash | Refs | Engine APIs | Caller Function(s) | Observed Subsystem Context |
| :--- | :---: | :--- | :--- | :--- |
| `0xFB22ACFE` | 7 | ForceFinish, Start | `0x2108dc0`, `0x36f6b80`, `0x36f6bb0`, `0x36f6c20`, `0x36f6fc0`, `0x46428c0` | Layer 0x15 gameplay state PostFX (7 refs across 0x02108DC0, 0x036F6B80..0x036F6FC0, 0x046428C0) |
| `0xB2DF0F32` | 6 | ForceFinish, IsPlaying, Start | `0x1ac4f50`, `0x381a360`, `0x381a5b0` | Layer 0x17 entity/camera PostFX (6 refs across 0x01AC4F50, 0x0381A360, 0x0381A5B0) |
| `0xB3BB5C45` | 6 | IsPlaying, Start | `0x114da20`, `0x205f020`, `0x2356b70`, `0x2e360e0`, `0x30850b0`, `0xdbcc20` | Layer 0x11 timed flash/transition PostFX (6 refs; 400ms @ 0x0205F020, 500ms @ 0x02E360E0, also 0x02356B70) |
| `0x1E38902F` | 5 | ForceFinish, IsPlaying, Start | `0x28050a0`, `0x2870700`, `0xc4a4b0` | Layer 0x08 spatial/proximity PostFX (5 refs across 0x02870700, 0x028050A0, 0x00C4A4B0) |
| `0x8657835F` | 4 | IsPlaying, Start, Stop | `0x2d9f400`, `0x2da0c70` | Layer 0x18 toggled state PostFX (4 refs across 0x02D9F400 & 0x02DA0C70; paired with 0x032A8860 flag 0x40) |
| `0xA2CB4BE0` | 4 | IsPlaying, Stop | `0x2350ff0`, `0x31f880` | Pause/frontend initial PostFX (polled & stopped after 3.0s before starting 0x233BEDAA in 0x0031F880 & 0x02350FF0) |
| `0xDABAB33F` | 4 | ForceFinish, IsPlaying, SetStrength, Start | `0x1971180` | Layer 0x00 dynamically weighted PostFX (4 refs in 0x01971180; Start + SetStrength + ForceFinish) |
| `0xBCF4ACE1` | 3 | IsPlaying, Stop | `0x2827510`, `0xc4a4b0` | Engine AnimPostFX stack (AnimPostFX::IsPlaying, AnimPostFX::Stop) |
| `0xDC94F36B` | 3 | IsPlaying, Start, Stop | `0x293ff80`, `0x293ffc0`, `0x293fff0` | Engine AnimPostFX stack (AnimPostFX::IsPlaying, AnimPostFX::Start, AnimPostFX::Stop) |
| `0xFE7D9FAA` | 3 | ForceFinish, SetStrength, Start | `0x4670bd0`, `0x4671770` | Engine AnimPostFX stack (AnimPostFX::ForceFinish, AnimPostFX::SetStrength, AnimPostFX::Start) |
| `0x6C37BF6F` | 2 | SetStrength, Start | `0x2533620`, `0x2533650` | Engine AnimPostFX stack (AnimPostFX::SetStrength, AnimPostFX::Start) |
| `0xE10C9173` | 2 | ForceFinish, Start | `0x2259160` | Engine AnimPostFX stack (AnimPostFX::ForceFinish, AnimPostFX::Start) |
| `0xE8AD862F` | 2 | Preload, SetStrength | `0x7a6400`, `0x7a7be0` | Preloaded core PostFX bundle #1/6 (preloaded in 0x007A6D41, strength set in 0x007A7BE0) |
| `0xEC33A769` | 2 | IsPlaying, Stop | `0x576c6d0`, `0xc4a4b0` | Engine AnimPostFX stack (AnimPostFX::IsPlaying, AnimPostFX::Stop) |
| `0xF55C228A` | 2 | IsPlaying, Start | `0x40f2560` | Engine AnimPostFX stack (AnimPostFX::IsPlaying, AnimPostFX::Start) |
| `0x078DD526` | 1 | Start | `0x26d9fc0` | Engine AnimPostFX stack (AnimPostFX::Start) |
| `0x1B61A002` | 1 | Start | `0x1c06840` | Engine AnimPostFX stack (AnimPostFX::Start) |
| `0x2481D2A9` | 1 | Start | `0x293fff0` | Engine AnimPostFX stack (AnimPostFX::Start) |
| `0x31B83403` | 1 | IsPlaying | `0x28126d0` | Engine AnimPostFX stack (AnimPostFX::IsPlaying) |
| `0x3278E26E` | 1 | Preload | `0x7a6400` | Preloaded core PostFX bundle #2/6 (checked & preloaded in 0x007A6D2F..0x007A6D54) |
| `0x3B3A0E3B` | 1 | Preload | `0x7a6400` | Preloaded core PostFX bundle #3/6 (preloaded in 0x007A6D59) |
| `0x3FEC5215` | 1 | Stop | `0x4241710` | Engine AnimPostFX stack (AnimPostFX::Stop) |
| `0x6AA9E86F` | 1 | Start | `0x4bbd4e0` | Engine AnimPostFX stack (AnimPostFX::Start) |
| `0x7C3F462F` | 1 | IsPlaying | `0x36d5530` | Engine AnimPostFX stack (AnimPostFX::IsPlaying) |
| `0x90BE5513` | 1 | Preload | `0x7a6400` | Preloaded core PostFX bundle #6/6 (preloaded in 0x007A6D7D) |
| `0x9A0DCBDD` | 1 | Preload | `0x7a6400` | Preloaded core PostFX bundle #5/6 (preloaded in 0x007A6D71) |
| `0x9BF22E99` | 1 | IsPlaying | `0x36d5530` | Engine AnimPostFX stack (AnimPostFX::IsPlaying) |
| `0xA98F6AE0` | 1 | Preload | `0x7a6400` | Preloaded core PostFX bundle #4/6 (preloaded in 0x007A6D65) |
| `0xAAD60956` | 1 | Preload | `0x7a6400` | Engine AnimPostFX stack (AnimPostFX::Preload) |
| `0xBB5DAA65` | 1 | Preload | `0x7a6400` | Engine AnimPostFX stack (AnimPostFX::Preload) |
| `0xD3CE8281` | 1 | Start | `0x295d870` | Engine AnimPostFX stack (AnimPostFX::Start) |
| `0xD9CE3485` | 1 | Stop | `0x4241710` | Engine AnimPostFX stack (AnimPostFX::Stop) |

- **Binary-Verified `AnimPostFX::GetStackHash` Input Hashes (`9`):** `0x116489F8`, `0x574C6317`, `0x722EF6C8`, `0xB0E713E3`, `0xD448A2F9`, `0xD6366F5D`, `0xDD229549`, `0xF0DA48B7`, `0xF7D5D673`
- **Binary-Verified `AnimPostFX::StopAllByTag` Tag Hashes (`3`):** `0x7AC5C36B`, `0x88B172F9`, `0x9797E7B6`
- **Binary-Verified `.rdata` Timecycle / PostFX Strings:** `uw_tc_mod` (`0x06783E93`, JOAAT32 `0x15493AEB`), `postfx` (`0x06778B0D`), `postfx_aces` (`0x0677C660`), `postfx_lut` (`0x06779B24`), `postfx_tonemap_curve` (`0x06781832`), `postfx_exposure_compensation_ev` (`0x067795D5`), `postfx_footage` (`0x06783557`), `Weather_LUT_T%c_H%c` (`0x067859E2`).

---

## 2. IPLs & Interiors / MLOs (`STREAMING::` / `INTERIOR::`)

### 2.1 Critical Findings & Upstream Naming Contradictions

1. **IPLs use 64-bit `MM3-64` hashes**, stored in a Swiss-table map at `0x149DF7928` / `0x149DF7930` (entry stride `0x20`, key at `+0x10`, state byte at `+0x28`, active when `state != 3`). Classic string `REQUEST_IPL` / `REMOVE_IPL` / `IS_IPL_ACTIVE` do not exist.
2. **`STREAMING::_EVICT_IPL_HASH` (`0x34C4F8991623E404` @ `0x04468CD0`) is MISNAMED upstream**: it calls `0x0446BBF0 -> 0x023D7590(u64, dl=0)`, which is **identical to `STREAMING::REQUEST_IPL_HASH`**. It requests the IPL instead of evicting it!
3. **`STREAMING::_UNLOAD_IPL_HASH` (`0x7719EC1FF42C12B8` @ `0x04468B60`)** calls `0x0446BF60 -> 0x023D75C0(u64, dl=3)`, identical to `STREAMING::REMOVE_IPL_HASH`.
4. **`INTERIOR::REFRESH_INTERIOR` does NOT exist in `1.0.2.1`** (only 27 `INTERIOR::` natives exist; entity set updates take effect directly).
5. **`INTERIOR::_CLEAR_FORCED_INTERIOR` (`0x8CD770D90B402AE8` @ `0x0445C8B0`) is a COMPLETE NO-OP STUB** (locks and immediately unlocks `0x14AAD44E0` with zero side effects).
6. **`INTERIOR::SET_INTERIOR_ACTIVE` (`0x7A3440DE25F038B4` @ `0x03E93680`) contradicts its GTA V name**: it takes `(i32 interiorId, u32 entitySetHash)` and erases `entitySetHash` from the disabled entity-set Swiss table at `CInteriorProxy+0x128/+0x130`.
7. **`INTERIOR::GET_INTERIOR_LOCATION_AND_NAMEHASH` writes a 64-bit `u64` MLO archetype hash (`[proxy+0x110]`)** into `*outNameHash`! Passing a 32-bit `u32*` will corrupt adjacent stack memory.
8. **`INTERIOR::GET_INTERIOR_AT_COORDS`, `GET_INTERIOR_AT_COORDS_WITH_TYPE`, `GET_INTERIOR_FROM_COLLISION`, and `IS_COLLISION_MARKED_OUTSIDE`** all take a **packed 16-byte `Vector3` (2 script cells)**, NOT 3 separate float cells.
9. **`INTERIOR::FORCE_ROOM_FOR_ENTITY`** takes **2 arguments only** (`16B Entity`, `i32 interiorId`) — no `roomHash` parameter.
10. **`INTERIOR::ACTIVATE_INTERIOR_ENTITY_SET` (4 args)** and **`DEACTIVATE_INTERIOR_ENTITY_SET` (3 args)** take **32-bit `JOAAT32` entity-set hashes**, NOT strings.

### 2.2 Verified IPL Natives (`STREAMING::`)

| Native | Hash | Stub RVA | Impl RVA | Status | Script Cell Layout & Actual Behavior |
| :--- | :--- | :--- | :--- | :---: | :--- |
| `STREAMING::REQUEST_IPL_HASH` | `0x85651925A68983A5` | `0x04469F30` | `0x0446BBE0` | **live** | (`+0x00` u64 `iplHash64`) -> `void` — Replaces GTA V string REQUEST_IPL. Calls 0x0446BBF0 -> 0x023D7590(u64, dl=0) on Swiss table @ 0x149DF7928. |
| `STREAMING::_EVICT_IPL_HASH` | `0x34C4F8991623E404` | `0x04468CD0` | `0x0446BBF0` | **live_misnamed_alias** | (`+0x00` u64 `iplHash64`) -> `void` — CONTRADICTS UPSTREAM NAME! Calls the EXACT same function 0x0446BBF0 -> 0x023D7590(u64, dl=0) as REQUEST_IPL_HASH. Does NOT evict; it REQUESTS the IPL! |
| `STREAMING::REMOVE_IPL_HASH` | `0x4BFEB469A5C1A308` | `0x04469D40` | `0x0446BF50` | **live** | (`+0x00` u64 `iplHash64`) -> `void` — Replaces GTA V string REMOVE_IPL. Calls 0x0446BF60 -> 0x023D75C0(u64, dl=3) on Swiss table @ 0x149DF7928. |
| `STREAMING::_UNLOAD_IPL_HASH` | `0x7719EC1FF42C12B8` | `0x04468B60` | `0x0446BF60` | **live_alias** | (`+0x00` u64 `iplHash64`) -> `void` — Calls the exact same function 0x0446BF60 -> 0x023D75C0(u64, dl=3) as REMOVE_IPL_HASH. |
| `STREAMING::_RELEASE_IPL_HASH` | `0x7B6347106A32EFAD` | `0x04469C00` | `0x0446C1D0` | **live** | (`+0x00` u64 `iplHash64`) -> `void` — Calls 0x023D75B0(u64, dl=2) (state transition 2 = release/deref rather than hard remove 3). |
| `STREAMING::IS_IPL_ACTIVE_HASH` | `0xEF42C48328864646` | `0x044698F0` | `0x0243CB70` | **live** | (`+0x00` u64 `iplHash64`) -> `BOOL` — Replaces GTA V string IS_IPL_ACTIVE. Calls 0x023D7400 on Swiss table @ 0x149DF7928; returns stateByte != 3. |

### 2.3 Verified Interior Natives (`INTERIOR::`, All 27 Natives)

Engine pool: `CInteriorProxy` pool @ `0x149E576C8` (`+0x20` packed 16B world position, `+0xC1` ready byte `> 3`, `+0xFC/+0x100` active entity-set `u32` array, `+0x110` 64-bit `MM3-64` MLO archetype hash, `+0x128/+0x130` disabled entity-set `u32` Swiss table).

| Date | Live check | Result and scope |
|---|---|---|
| 2026-12-22 | Offline 1.0.2.1, primary interior bounds call at RVA `0x01744BB8` to `0x023DA050` | Read the proxy index, origin at `+0x20`, model at `+0x110` and dictionary at `+0x120`. Verified the fourth argument against the original bounds lookup, then passed a separately registered source slot for one location. Kept the placement key and spatial metadata argument. Compared fixed views and two sets of 15 vertical and 3 horizontal probes per visit. The selected display table cleared at the target and on return. All five other placements retained the table collision. No invalid probe results. |

| Native | Hash | Stub RVA | Impl RVA | Status | 1.0.2.1 Script Cell Layout & Return |
| :--- | :--- | :--- | :--- | :---: | :--- |
| `INTERIOR::GET_INTERIOR_AT_COORDS` | `0xA3B96F8F322C9361` | `0x03E85D40` | `0x01B824C0` | **live** | (`+0x00..+0x0F` Vector3_packed_16B `pos`) -> `i32` |
| `INTERIOR::GET_INTERIOR_AT_COORDS_WITH_TYPE` | `0x5CC4EC3F5529E8F5` | `0x03E85CE0` | `0x05DC3990` | **live** | (`+0x00..+0x0F` Vector3_packed_16B `pos`, `+0x10` u64 `mloNameHash64`) -> `i32` |
| `INTERIOR::_GET_INTERIOR_BY_NAME_HASH` | `0xABBC7BD3B2060572` | `0x03E85DA0` | `0x03EB1550` | **live** | (`+0x00` u64 `mloNameHash64`) -> `i32` |
| `INTERIOR::GET_INTERIOR_LOCATION_AND_NAMEHASH` | `0xC3D4FD797BAE1782` | `0x03E85EB0` | `0x03EB14B0` | **live** | (`+0x00` i32 `interiorId`, `+0x08` Vector3* `outPos16B`, `+0x10` u64* `outNameHash64`) -> `void` |
| `INTERIOR::PIN_INTERIOR_IN_MEMORY` | `0x4097FE9742C2CC15` | `0x03E8E980` | `0x03E9A260` | **live** | (`+0x00` i32 `interiorId`) -> `void` |
| `INTERIOR::UNPIN_INTERIOR` | `0x7EB09FAAF802E5F4` | `0x03E92FC0` | `0x03E942A0` | **live** | (`+0x00` i32 `interiorId`) -> `void` |
| `INTERIOR::IS_VALID_INTERIOR` | `0xA6086093FE83E4CE` | `0x03E8C660` | `0x007CD910` | **live** | (`+0x00` i32 `interiorId`) -> `BOOL` |
| `INTERIOR::IS_INTERIOR_READY` | `0x2BA240376BEA9F2D` | `0x03E8BDF0` | `0x03EA0540` | **live** | (`+0x00` i32 `interiorId`) -> `BOOL` |
| `INTERIOR::DISABLE_INTERIOR` | `0x26FA619ECE2C18F9` | `0x03E824A0` | `0x03EB9750` | **live** | (`+0x00` i32 `interiorId`, `+0x08` BOOL `disable`) -> `void` |
| `INTERIOR::ACTIVATE_INTERIOR_ENTITY_SET` | `0xEE3128C6E8B2F554` | `0x03E82440` | `0x03EB97B0` | **live** | (`+0x00` i32 `interiorId`, `+0x08` u32 `entitySetHash`, `+0x10` i32 `p2`, `+0x18` BOOL `p3`) -> `void` |
| `INTERIOR::DEACTIVATE_INTERIOR_ENTITY_SET` | `0xF85AE000CC47E5D3` | `0x03E93140` | `0x03E94020` | **live** | (`+0x00` i32 `interiorId`, `+0x08` u32 `entitySetHash`, `+0x10` BOOL `p2`) -> `void` |
| `INTERIOR::IS_INTERIOR_ENTITY_SET_ACTIVE` | `0xEDA0A7BDCD7EF35D` | `0x03E93510` | `0x03E93AB0` | **live** | (`+0x00` i32 `interiorId`, `+0x08` u32 `entitySetHash`) -> `BOOL` |
| `INTERIOR::_IS_INTERIOR_ENTITY_SET_DISABLED` | `0xAB6E5C88EE520CAC` | `0x03E93570` | `0x03E939D0` | **live** | (`+0x00` i32 `interiorId`, `+0x08` u32 `entitySetHash`) -> `BOOL` |
| `INTERIOR::_IS_INTERIOR_ENTITY_SET_VALID` | `0x8EF037D92A900E8F` | `0x03E935D0` | `0x03E93940` | **live** | (`+0x00` i32 `interiorId`, `+0x08` u32 `entitySetHash`) -> `BOOL` |
| `INTERIOR::_GET_ENTITIES_OF_INTERIOR_ENTITY_SET` | `0xE981890A1D04A3A6` | `0x03E85420` | `0x03EB2660` | **live** | (`+0x00` i32 `interiorId`, `+0x08` u32 `entitySetHash`) -> `u64` |
| `INTERIOR::SET_INTERIOR_ACTIVE` | `0x7A3440DE25F038B4` | `0x03E93680` | `0x03E936D0` | **live_misnamed** | (`+0x00` i32 `interiorId`, `+0x08` u32 `entitySetHash`) -> `void` |
| `INTERIOR::GET_INTERIOR_FROM_ENTITY` | `0xA89B909E4BE89767` | `0x03E85E00` | `0x007BA550` | **live** | (`+0x00..+0x0F` Entity_16B `entity`) -> `i32` |
| `INTERIOR::GET_INTERIOR_FROM_PRIMARY_VIEW` | `0x0EDA39AA4375D7E0` | `0x03E85E60` | `0x03EB1510` | **live** | (*(none)*) -> `i32` |
| `INTERIOR::GET_INTERIOR_FROM_COLLISION` | `0xDE705969AFAB2E5A` | `0x03E93280` | `0x0196E550` | **live** | (`+0x00..+0x0F` Vector3_packed_16B `pos`) -> `i32` |
| `INTERIOR::IS_COLLISION_MARKED_OUTSIDE` | `0xAE81DA4D0D6EC694` | `0x03E934B0` | `0x03E93B20` | **live** | (`+0x00..+0x0F` Vector3_packed_16B `pos`) -> `BOOL` |
| `INTERIOR::FORCE_ROOM_FOR_ENTITY` | `0xB36896BA43D65676` | `0x03E84810` | `0x03EB37F0` | **live** | (`+0x00..+0x0F` Entity_16B `entity`, `+0x10` i32 `interiorId`) -> `void` |
| `INTERIOR::CLEAR_ROOM_FOR_ENTITY` | `0x4035EC575E89D2A4` | `0x03E83270` | `0x03EB85E0` | **live** | (`+0x00..+0x0F` Entity_16B `entity`) -> `void` |
| `INTERIOR::RETAIN_ENTITY_IN_INTERIOR` | `0xA0E940A3A429E98C` | `0x03E8FD40` | `0x03E96F70` | **live** | (`+0x00..+0x0F` Entity_16B `entity`, `+0x10` i32 `interiorId`) -> `void` |
| `INTERIOR::GET_KEY_FOR_ENTITY_IN_ROOM` | `0x61E0B9FCD8284908` | `0x03E86270` | `0x03EB1220` | **live** | (`+0x00..+0x0F` Entity_16B `entity`) -> `i32` |
| `INTERIOR::GET_ROOM_KEY_FROM_ENTITY` | `0x14AD5039F891B91F` | `0x03E876E0` | `0x03EAFC50` | **live** | (`+0x00..+0x0F` Entity_16B `entity`) -> `u32` |
| `INTERIOR::GET_ROOM_KEY_FOR_GAME_VIEWPORT` | `0xF2EDD71C5A9AE9B1` | `0x03E932E0` | `0x03E93FA0` | **live** | (*(none)*) -> `i32` |
| `INTERIOR::_CLEAR_FORCED_INTERIOR` | `0x8CD770D90B402AE8` | `0x0445C8B0` | *(none)* | **noop_stub** | (*(none)*) -> `void` |

### 2.4 Binary-Verified Interior Entity Sets, Metadata Paths & Coordinates

#### Hardcoded Interior Entity-Set Hashes (`0x02AD53F0` 3-State Switch)

| JOAAT32 Hash | `.rdata` RVA | Function RVA | State Behavior |
| :--- | :--- | :--- | :--- |
| `0xC5A40B64` | `0x063295A8` | `0x02AD53F0` | Mutually exclusive 3-state interior entity-set switch in 0x02AD53F0 (active in state 0, deactivated in states 1 & 2). |
| `0x63F3F5D2` | `0x063295AC` | `0x02AD53F0` | Mutually exclusive 3-state interior entity-set switch in 0x02AD53F0 (active in state 1, deactivated in states 0 & 2). |
| `0xDEEA72E1` | `0x063295B0` | `0x02AD53F0` | Mutually exclusive 3-state interior entity-set switch in 0x02AD53F0 (active in state 2, deactivated in states 0 & 1). |

#### Binary-Verified `.rdata` Interior / MLO / IPL Metadata Strings

| String | `.rdata` RVA | JOAAT32 | MM3-64 | Role |
| :--- | :--- | :--- | :--- | :--- |
| `common:/data/InteriorGroups` | `0x0677B8D4` | `0x9C4A167F` | `0xB7B3A8A7C296B3CE` | Interior group definitions metadata path |
| `platform:/data/ui/loose/map/data/map_interiors_attr` | `0x0677D0C4` | `0xAFA72815` | `0x4B74A8B2942416F2` | Minimap / pause map interior attributes path |
| `minimap_interior` | `0x0677D6CF` | `0xEFEEB6CE` | `0x35990608FDC41897` | Minimap interior layer key |
| `veh_interior` | `0x0677D6E0` | `0xABCB0789` | `0x9BA9AEEF43D362AB` | Vehicle interior rendering key |
| `vehicleinteriordepthbounds` | `0x0677C6C4` | `0x53E02D26` | `0x58468DA059285F62` | Vehicle interior depth bounds shader/render key |
| `InteriorCover` | `0x0677D7AD` | `0x885B1468` | `0x05F1712CD9499D06` | Interior cover metadata key |
| `InteriorEscape` | `0x06782753` | `0xAF9A630E` | `0x14AC732F59B586E4` | Interior escape metadata key |
| `InteriorName` | `0x06782AC7` | `0x92B638C0` | `0xB32C6EED3B6BB9CD` | Interior name metadata field |
| `ipl` | `0x0677FD21` | `0xD43B0E78` | `0x9B8F44A8AD85CEE0` | IPL subsystem / extension identifier |
| `INTERIOR_PROPSET` | `0x067869E3` | `0x9E7C10CF` | `0x43D54896C29D0DBD` | Interior PropSet classification token |
| `INTERIOR_ACCESSORIES` | `0x06786CC2` | `0xD628C6AD` | `0x493ADC2339219CEB` | Interior accessories classification token |
| `PROPSET_EXTERIOR` | `0x06786E06` | `0x232D2B5F` | `0x3B86E716E969B40B` | Exterior PropSet classification token |
| `INTERIOR` | `0x06786E17` | `0x216993EA` | `0x32D8ED10318683DF` | Interior classification token |
| `MLO` | `0x0678719A` | `0x4022E542` | `0x9F9CCC6A3B901CB4` | MLO (Map Location Object) classification token |
| `PORTAL` | `0x067875C2` | `0xCFDD804E` | `0x09758BFB4173FCC3` | Interior portal classification token |
| `resolve_portal_reflection` | `0x0677EF7A` | `0x2E578C1B` | `0x9D227CBF1AB2573D` | Portal reflection resolve render pass |
| `portal_prepass_stencil_culling` | `0x06781154` | `0xF414DC40` | `0x6D72D55D0DE5A2DC` | Portal prepass stencil culling render pass |

> **Coordinates & Runtime Enumeration Note:** Static interior coordinates are not hardcoded in `game_scarlett_master.exe` — `CInteriorProxy` populates `+0x20` at runtime from RPF YMAP/YTYP files. For binary-verified Leonida world bounds & water/map coordinates, see [`scarlett-1.0.2.1-assets.json`](./scarlett-1.0.2.1-assets.json). Trainers can discover live interiors around the player via `INTERIOR::GET_INTERIOR_AT_COORDS` / `GET_INTERIOR_FROM_PRIMARY_VIEW` + `GET_INTERIOR_LOCATION_AND_NAMEHASH` (passing a `u64*` for `outNameHash`).

---

## 3. Spawnable Props / Objects & PropSets (`OBJECT::` / `PROPSET::`)

### 3.1 Exact `OBJECT::CREATE_OBJECT` & `CREATE_OBJECT_NO_OFFSET` ABI (CRITICAL)

1. **64-bit Model Hash Width (`MM3-64`):** `STREAMING::REQUEST_MODEL`, `HAS_MODEL_LOADED`, `IS_MODEL_VALID`, `IS_MODEL_IN_CDIMAGE`, `_IS_THIS_MODEL_AN_OBJECT`, `SET_MODEL_AS_NO_LONGER_NEEDED`, `OBJECT::CREATE_OBJECT`, and `OBJECT::CREATE_OBJECT_NO_OFFSET` all take **64-bit `MM3-64` hashes** (`CBaseModelInfo+0x60`). Passing a 32-bit JOAAT32 hash will fail silently.
2. **CRITICAL UNREAD PADDING SLOT AT `+0x28` (Cell 5):** Both `CREATE_OBJECT` (`0x04C12A70`, 10 cells / `0x50` bytes) and `CREATE_OBJECT_NO_OFFSET` (`0x04C129C0`, 11 cells / `0x58` bytes) **skip `[args+0x28]` completely**. Callers MUST insert a dummy `0` cell at `+0x28`, otherwise `bDynamic` / `bForceToBeObject` / `flags` / `ownerHandle` / `scriptResourceId` are shifted by 8 bytes!
3. **Return Value vs `DELETE_OBJECT` Handle Size:** `CREATE_OBJECT*` writes an 8-byte async handle (`u64`) to `[ctx+8]`, whereas `OBJECT::DELETE_OBJECT` (`0x04C12DE0` -> `0x019BAF90`) takes a **pointer to a 16-byte entity handle** and zeroes all 16 bytes via `vmovups [rcx], xmm0`. Always back `DELETE_OBJECT` with a 16-byte aligned buffer (`alignas(16) uint64_t handle[2]`).
4. **Thread Safety:** `CREATE_OBJECT*` is **NOT render-thread safe**. Core `0x04C217D0` requires an active `scrThread` (`0x144F61E80`), script TLS `gs:[0x58]->[0]+0x1478` (`0x14192D3C0`), lock `0x14AAE3868`, and a valid `GtaScriptHandler` (`0x00A54D90`) if networked (`bNet && bScriptHost`). Always spawn from a script fiber/thread hook.
5. **Coordinate Validation:** `0x04C217D0` enforces `|x| < 32768.0`, `|y| < 32768.0`, `|z| < 2700.0`; if `z <= -200.0`, it invokes `FindGroundZ` (`0x00FDBA70`).

#### `OBJECT::CREATE_OBJECT` (`0x62D7F2A8EC299D67` @ `0x04C12A70`) — 10 Cells (`0x50` Bytes)

| Cell | Offset | Type | Field | Notes |
| :---: | :--- | :--- | :--- | :--- |
| 0 | `+0x00` | `u64` | `modelHash64` | 64-bit `MM3-64` hash (`0x144F66DE0`) |
| 1..2 | `+0x08..+0x17` | `Vector3 (16B)` | `pos` | Packed `{x, y, z, pad}` loaded via `vmovups xmm0, [rax+8]` |
| 3 | `+0x18` | `BOOL` | `bRegisterAsNetworkObject` | `r8b` |
| 4 | `+0x20` | `BOOL` | `bScriptHostObject` | `r9b` |
| **5** | **`+0x28`** | **`u64` (UNUSED)** | **`padding`** | **UNREAD by stub — pass `0`!** |
| 6 | `+0x30` | `BOOL` | `bForceToBeObject` | Passed to core `[rsp+0x30]`; `bDynamic` is hardcoded `0` |
| 7 | `+0x38` | `u32` | `flagsOrP6` | Stored at `creationParams[+0x64]` (pass `0`) |
| 8 | `+0x40` | `u64` | `ownerOrCallbackHandle` | Passed to `0x14192D3C0` (pass `0`) |
| 9 | `+0x48` | `i32` | `scriptResourceId` | Passed to `0x14192D3C0` (pass `0`) |

#### `OBJECT::CREATE_OBJECT_NO_OFFSET` (`0xB5D931480F975EE7` @ `0x04C129C0`) — 11 Cells (`0x58` Bytes)

| Cell | Offset | Type | Field | Notes |
| :---: | :--- | :--- | :--- | :--- |
| 0 | `+0x00` | `u64` | `modelHash64` | 64-bit `MM3-64` hash (`0x144F66DE0`) |
| 1..2 | `+0x08..+0x17` | `Vector3 (16B)` | `pos` | Packed `{x, y, z, pad}` |
| 3 | `+0x18` | `BOOL` | `bRegisterAsNetworkObject` | `r8b` |
| 4 | `+0x20` | `BOOL` | `bScriptHostObject` | `r9b` |
| **5** | **`+0x28`** | **`u64` (UNUSED)** | **`padding`** | **UNREAD by stub — pass `0`!** |
| 6 | `+0x30` | `BOOL` | `bDynamic` | Passed to core `[rsp+0x28]` |
| 7 | `+0x38` | `BOOL` | `bForceToBeObject` | Passed to core `[rsp+0x30]` |
| 8 | `+0x40` | `u32` | `flagsOrP7` | Stored at `creationParams[+0x64]` (pass `0`) |
| 9 | `+0x48` | `u64` | `ownerOrCallbackHandle` | Pass `0` |
| 10 | `+0x50` | `i32` | `scriptResourceId` | Pass `0` |

### 3.2 Verified `OBJECT::` & `PROPSET::` Natives

| Native | Hash | Stub RVA | Impl RVA | Status | 1.0.2.1 Script Cell Layout & Return |
| :--- | :--- | :--- | :--- | :---: | :--- |
| `OBJECT::CREATE_OBJECT` | `0x62D7F2A8EC299D67` | `0x04C12A70` | `0x04C21710` | **live** | (`+0x00` u64 `modelHash64`, `+0x08..+0x17` Vector3_packed_16B `pos`, `+0x18` BOOL `bRegisterAsNetworkObject`, `+0x20` BOOL `bScriptHostObject`, `+0x28` UNUSED_PADDING_CELL `unusedSlot5`, `+0x30` BOOL `bForceToBeObject`, `+0x38` u32 `flagsOrP6`, `+0x40` u64 `ownerOrCallbackHandle`, `+0x48` i32 `scriptResourceId`) -> `u64_async_object_handle` |
| `OBJECT::CREATE_OBJECT_NO_OFFSET` | `0xB5D931480F975EE7` | `0x04C129C0` | `0x04C22070` | **live** | (`+0x00` u64 `modelHash64`, `+0x08..+0x17` Vector3_packed_16B `pos`, `+0x18` BOOL `bRegisterAsNetworkObject`, `+0x20` BOOL `bScriptHostObject`, `+0x28` UNUSED_PADDING_CELL `unusedSlot5`, `+0x30` BOOL `bDynamic`, `+0x38` BOOL `bForceToBeObject`, `+0x40` u32 `flagsOrP7`, `+0x48` u64 `ownerOrCallbackHandle`, `+0x50` i32 `scriptResourceId`) -> `u64_async_object_handle` |
| `OBJECT::DELETE_OBJECT` | `0x78DD3D9C6CE6EBD9` | `0x04C12DE0` | `0x019BAF90` | **live** | (`+0x00` Entity_16B* `objectHandlePtr`) -> `void` |
| `OBJECT::PLACE_OBJECT_ON_GROUND_PROPERLY` | `0x11DF055CA757AF15` | `0x04C16080` | `0x01A26700` | **live** | (`+0x00..+0x0F` Entity_16B `object`, `+0x10` BOOL `p1`, `+0x18` BOOL `p2`) -> `BOOL` |
| `PROPSET::_REQUEST_PROP_SET_2` | `0xA70C535418D0A6E6` | `0x045059B0` | `0x04513070` | **live** | (`+0x00` u32 `propsetHash`) -> `BOOL` |
| `PROPSET::_HAS_PROP_SET_LOADED_2` | `0xB29582692F6F5410` | `0x04502790` | `0x04515DF0` | **live** | (`+0x00` u32 `propsetHash`) -> `BOOL` |
| `PROPSET::_MODIFY_OBJECTS_IN_PROP_SET` | `0x91076E7ED67819C1` | `0x04503FC0` | `0x04515000` | **live** | (`+0x00` u32 `propsetHash`) -> `void` |
| `PROPSET::_ADD_PROP_SET_FOR_VEHICLE` | `0x65D1A91527F0506E` | `0x044FC020` | `0x0451CEA0` | **live** | (`+0x00..+0x0F` Entity_16B `vehicle`, `+0x10` u32 `propsetHash`) -> `void` |
| `PROPSET::_ARE_VEHICLE_PROP_SETS_LOADED` | `0xBEC8F63383D6598D` | `0x044FC910` | `0x0451C130` | **live** | (`+0x00..+0x0F` Entity_16B `vehicle`) -> `BOOL` |
| `PROPSET::_GET_NUM_VEHICLE_PROP_SETS` | `0xA95B3C2418E398C3` | `0x04500920` | `0x045174D0` | **live** | (`+0x00..+0x0F` Entity_16B `vehicle`) -> `i32` |
| `PROPSET::_GET_VEHICLE_PROP_SET` | `0x9FD7FC1A31D53290` | `0x045023C0` | `0x04515FE0` | **live** | (`+0x00..+0x0F` Entity_16B `vehicle`, `+0x10` i32 `slotIndex_0_to_7`) -> `PropSet_16B` |
| `PROPSET::_DELETE_PROP_SET` | `0xAA26284BA753E8C5` | `0x044FE200` | `0x0451A550` | **live** | (`+0x00..+0x0F` PropSet_16B `propset`, `+0x10` BOOL `p1`) -> `void` |
| `PROPSET::_GET_ENTITIES_FROM_PROP_SET` | `0x9F01F96A8C7D8E49` | `0x044FF160` | `0x04518940` | **live** | (`+0x00..+0x0F` PropSet_16B `propset`, `+0x10` i32 `itemSetId`, `+0x18` u64 `filterMask`, `+0x20` BOOL `p3`, `+0x28` BOOL `p4`) -> `i32` |

### 3.3 Binary-Verified GTA VI `1.0.2.1` Prop & Archetype Models

| Model Name | Category | `.rdata` RVA | `JOAAT32` | `MM3-64` (Use with `CREATE_OBJECT`) | Binary Proof |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `Prop_Am_CS_Construction_Lift_01a_Anim` | `construction_elevator_prop` | `0x0677FB3B` | `0x72976AD4` | `0x2C99CD370F6D3C78` | Hashed via 0x144F66800(ecx=5, 'Prop_Am_CS_Construction_Lift_01a_Anim') into 0x147C21BB0; compared against CBaseModelInfo+0x60 in 0x018D9F58 to apply +180.0 deg heading offset. |
| `digger_batchlod` | `construction_batchlod_archetype` | `0x06783EB9` | `0x18A41D32` | `0x0F828B7EB52D3D7F` | Hashed via 0x144F66800(ecx=5) into distant BatchLOD equipment registry @ 0x147F56858 / 0x147F56888. |
| `bulldozer_batchlod` | `construction_batchlod_archetype` | `0x06783EA6` | `0x31863720` | `0xEF24DB635D63C5D7` | Hashed via 0x144F66800(ecx=5) into distant BatchLOD equipment registry @ 0x147F56888. |
| `dump_batchlod` | `construction_batchlod_archetype` | `0x06783EC9` | `0x5D75F4F4` | `0x192FE84A3ACCA51C` | Hashed via 0x144F66800(ecx=5) into distant BatchLOD equipment registry @ 0x147F56888. |
| `crane_batchlod` | `construction_batchlod_archetype` | `0x06783ED7` | `0x734CE97B` | `0xD046F493065B4D13` | Hashed via 0x144F66800(ecx=5) into distant BatchLOD equipment registry @ 0x147F56888. |

- **Hardcoded Uncracked `CModelInfo` Lookup:** `0x0C686280B006F6B0` passed to `CModelInfo::GetBaseModelInfoFromHashKey` (`0x000BF810`) at `0x02E7BF40` (fn `0x02E7BF20`, caller `0x0390D420`).
- **PropSet Metadata Key:** `propsetropedefinitions` @ `.rdata:0x0677BA16` (`JOAAT32 = 0x4579113F`, `MM3-64 = 0xC45F1FC1898E33A0`).

### 3.4 Refuted False Positives (Do NOT Add to Prop Spawner)

| String | `.rdata` RVA | Actual Engine Classification | Binary Proof |
| :--- | :--- | :--- | :--- |
| `obj_concrete_speedbump` | `0x0677E4CA` | **phMaterialMgr physics material (NOT a spawnable prop model)** | Registered via physics material manager 0x01D68B50 in 0x05B4D030; never passed to CModelInfo or CreateObject. |
| `obj_plastic_speedbump` | `0x0677E4E1` | **phMaterialMgr physics material (NOT a spawnable prop model)** | Registered via physics material manager 0x01D68B50 in 0x05B4D030; never passed to CModelInfo or CreateObject. |
| `crane` | `0x067828B9` | **Vehicle model archetype (NOT a static prop)** | Compared against CBaseModelInfo+0x60 at 0x024E2B83 (adjacent to mower @ 0x024E2B50 and kayak @ 0x024E2B90) and 0x02E28ACA. |

### 3.5 Safe VISE / Luau Spawning Pattern (`1.0.2.1`)

```lua
-- Must run inside a game script thread / fiber (never a render thread).
-- Always hash prop model names with MM3-64 (0x144F66DE0), NOT JOAAT32!
local model = mm3_64('Prop_Am_CS_Construction_Lift_01a_Anim') -- 0x2C99CD370F6D3C78
STREAMING.REQUEST_MODEL(model)
while not STREAMING.HAS_MODEL_LOADED(model) do wait(0) end

-- Note the mandatory dummy 0 in slot 5 (+0x28) for CREATE_OBJECT / CREATE_OBJECT_NO_OFFSET!
-- CREATE_OBJECT(model64, vec3_16B, bNet, bScriptHost, 0 --[[+0x28 unused]], bForceObj, 0, 0, 0)
local obj = OBJECT.CREATE_OBJECT(model, x, y, z, false, false, 0, true, 0, 0, 0)
STREAMING.SET_MODEL_AS_NO_LONGER_NEEDED(model)
```
