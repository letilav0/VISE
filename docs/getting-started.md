# Getting Started with VISE

This guide walks you from a clean runner directory to running **VISE** (*VI Script Extender*) live on **GTA VI `1.0.2.1`** (`game_scarlett_master.exe`), navigating **`vise-menu.asi`** with keyboard, Xbox gamepad, or PlayStation DualSense (`SDL3`), hot-reloading **`.luau` scripts**, and scaffolding your first **Luau**, **C++20**, or **C11** mod.

> [!NOTE]
> VISE is MIT-licensed and strictly for **offline, single-player use**. It never statically patches `game_scarlett_master.exe` and includes no game binaries, assets, dumps, or compatibility runners.

---

## 1. Choose Your Platform & Install VISE

### Recommended: Zero-Dependency CLI (`vise-manage`)

`vise-manage` ([`scripts/vise-manage.py`](../scripts/vise-manage.py) with thin PowerShell/Bash wrappers) installs or updates VISE safely while preserving your existing `vise.ini`, defaulting `enable_overlay = true` and `max_scripts = 32` on fresh installs, backing up any pre-existing `xinput1_4.dll`, and never touching save files. Requires Python `3.8+` (standard library only).

#### Windows x64 (`VODKA` / `LarpCity` / `CNF-Larp` / `Larp` / `LARPSLOP` / `ReVIctory` / `Vesper` / `VIctory`)

```powershell
# 1. Preview what will be written (no disk modifications)
.\scripts\vise-manage.ps1 install --target "F:\gta6\ReVIctory" --bundle .\VISE-Runner-Bundle-windows-x64.zip --dry-run

# 2. Install VISE runtime, 1.0.2.1 native catalog, vise-menu.asi, vise-luau.asi, and scripts
.\scripts\vise-manage.ps1 install --target "F:\gta6\ReVIctory" --bundle .\VISE-Runner-Bundle-windows-x64.zip

# 3. Verify binaries, vise.ini, profiles, plugin exports, and scripts
.\scripts\vise-manage.ps1 doctor --target "F:\gta6\ReVIctory"
```

#### Linux x64 (`xmem` / Linux Vesper via `LD_PRELOAD`)

```bash
# 1. Preview and install libvise_core.so, libvise-luau.so, profiles/, and vise.ini
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-linux-x64.tar.gz --dry-run
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-linux-x64.tar.gz

# 2. Run health diagnostics
./scripts/vise-manage.sh doctor --target /opt/xmem

# 3. Launch with LD_PRELOAD
LD_PRELOAD=/opt/xmem/libvise_core.so /opt/xmem/xmem --game /path/to/game_scarlett_master.exe
```

For all CLI subcommands (`install`, `doctor`, `plugins`, `scripts`, `new-mod`, `lookup`, `validate`, `--json`), see the [Installer & Mod Manager CLI Guide](installer-cli.md):

```powershell
# Instant offline search across 6,829 natives, 329 base vehicles, 117 weapons, explosions, radio, and mods
.\scripts\vise-manage.ps1 lookup SET_PLAYER_WANTED_LEVEL

# Strict static ABI check on your .luau scripts before launching
.\scripts\vise-manage.ps1 validate --strict --check
```

### Alternative: Manual Drop-In Layout

If you prefer manual extraction or reversible staging from a local build:

- **Windows Runner Directory Layout:**
  ```text
  <runner_dir>/
  ├── xinput1_4.dll          # 7-ordinal proxy bootstrapping vise_core.dll
  ├── vise_core.dll          # Pure VISE runtime + SEH fault isolation
  ├── vise.ini               # Optional config (enable_overlay = true, max_scripts = 32 by default)
  ├── profiles/
  │   ├── 1.0.2.1.json       # Build fingerprint + script-thread hook (0x03DE2550)
  │   └── natives.1.0.2.1.json  # 6,829 binary-audited 1.0.2.1 natives
  ├── plugins/
  │   ├── vise-menu.asi      # First-party trainer (D3D11/DX12 overlay, KERNEL32.dll-only)
  │   ├── vise-luau.asi      # Sandboxed Luau 0.748 runtime (KERNEL32.dll-only)
  │   ├── vise-vfs.asi       # Early Layer 1 + Layer 2 runtime VFS & mods/stream/ loader
  │   ├── vise-mnk.asi       # Universal PC Mouse & Keyboard virtual gamepad plugin
  │   └── vise-console.asi   # Optional ~ In-Game Native Console
  └── scripts/
      └── *.luau             # Up to 32 active hot-reloadable scripts by default (256 KiB cap)
  ```
- **Reversible Staging from Source (Windows):**
  ```powershell
  powershell -ExecutionPolicy Bypass -File ./scripts/stage-victory-test.ps1 `
    -StageDir "F:\gta6\ReVIctory" -BuildDir build -Config Release -IncludeLuau -IncludeMenu
  ```
- **Linux Runner Details:** See the [Linux Compatibility Runner Guide](linux-runner-guide.md) for `libvise_core.so`, `libvise-luau.so`, environment variables, and `.so` plugin flags.

---

## 2. Using VISE Menu (`vise-menu.asi`) In-Game

Launch the game normally. On Windows, the F4 menu renders in a click-through D3D11 window with a native DirectComposition surface. Its frames go directly to the compositor, bypassing the composition swapchain factory that AMD-NR, OptiScaler and ReShade can wrap. The `using a native DirectComposition surface` message in `vise.log` confirms this path. If native composition fails, the menu tries a compact HWND swapchain and logs the reason. Wine uses the HWND path when running the D3D11 backend.

`enable_overlay` controls the core's separate DX12 overlay for plugin UI and HUD drawing. The F4 menu can use its D3D11 window with either setting.

### Controls (Keyboard, Xbox XInput & PlayStation DualSense SDL3)

| Action | Keyboard | Controller (Xbox / PlayStation DualSense) |
| :--- | :--- | :--- |
| **Open / Hide Menu** | `F4` or `Insert` (configurable) | `LB / L1 + D-Pad Right` or `RB + D-Pad Left` (configurable) |
| **Navigate Rows / Sliders** | `Arrow Keys` / `Numpad 8 2 4 6` | `D-Pad Up / Down / Left / Right` (hold-to-repeat) |
| **Activate / Enter Submenu** | `Enter` / `Numpad 5` | `A` / `Cross` |
| **Back / Close Menu** | `Backspace` / `Numpad 0` | `B` / `Circle` |
| **Favorite / Secondary Action** | `F7` (or `Left` / `Right` on vehicles) | `X` / `Square` |
| **Quick Waypoint Teleport** | `F6` | *(via Teleport Menu)* |
| **Noclip / Freecam Flight** | `W A S D` / `Space` / `Ctrl` / `Shift` / `Alt` | — |
| **Freecam Look / Roll / Level** | `I J K L` / `Q E` / `R` | — |
| **Horn Boost (in vehicle)** | `E` (when enabled) | — |

### What's Inside `vise-menu.asi`

- **Self, 6-Star Wanted, 6-Zone Armour, Ped Flags & Protagonist (`Jason <-> Lucia`)**: Safe Path A protagonist switching (`PLAYER::_CHANGE_PLAYER_TO_PED` with live switch-in-progress guard), **6-Star Wanted (`0..6`, Ped-handle ABI)** + Never Wanted, **real 6-zone body armour**, verified `1.0.2.1` **`ePedScriptConfigFlags`** (`6=Seatbelt`, `51=PreventAutoShuffle`, `209=NoCriticalHits`, `211=NeverDrown`, `540=InfiniteStamina`), **Wallet / Bank / Stash cash** (`PATHSET_PLAYER_CURRENCY*`), God Mode, Noclip, Invisible, Low/Zero Gravity, Super Jump, Fast Run, and Bodyguards/Companions.
- **Vehicle Spawner, My Garage, Physics & `1.0.2.1` Mod Shop**: **402** spawnable GTA VI vehicles across **25 classes** (**329** base models + **73** Police, Service & Military variants + Spawn by Name/`0xHash` + `favorites.json`), persistent **My Garage** vehicle presets (paints, plates, mods, lights, handling/stance), **normalized `[0..1]` engine/body/petrol health & dirt** Repair/Wash, **Infinite Nitrous & Infinite Fuel**, Handling/Drift/Stance, Horn Boost, Auto-Flip, Vehicle God Mode, and **Mod Parts (`1.0.2.1`)**.
- **Weapons, Native Cheats, Outgoing One-Hit Kill & Explosions**: **117** single-weapon acquire/equip keys across **10 classes** via Scarlett inventory transactions, **Longarm Carry Limit (`2..50`)**, persistent native **Explosive Ammo & Fire Ammo** cheats, **Infinite Ammo / No Reload**, **true outgoing One-Hit Kill**, Teleport/Explosion/Airstrike Guns, and **59** dual-hash-verified `eExplosionTag` entries with friendly names.
- **Story Flow, Saved Prop Sets, Wardrobe & Save Protection**: **Story Flow** (`266` story graph nodes including **220** named missions across Chapters 1–5 + **105** Script Stage Catalog records), **Saved Prop Sets** for persistent multi-prop layouts, **2,319** peds + **6,311** Wardrobe items with Randomizer & slot locks, and default-on **Save Protection** while disguised as an NPC ped.
- **Teleport & Leonida Landmarks**: Multi-frame Waypoint Teleport (`F6`), **27** verified Leonida landmarks & sky overlooks (within exact playable bounds `X ∈ [-10156, +4712], Y ∈ [-8574, +10742]`), and Saved Positions (`locations.json`).
- **World, Flood Leonida Water, Radio/Audio & Visual FX**: Unified `SET_WEATHER_TYPE` presets, surface wetness override, 4-arg Time/Slow-Mo, **Beaufort Ocean Waves (`-1..12`) & Global Water Height Offset (Flood Leonida)**, Population & Traffic density controls, active **Radio/Audio** controls (station hash status, skip `+5 min`, turn off, runtime unlocked station cycling), and verified **AnimPostFX** stack toggles (`NightVision`, `ThermalVision`, `CamPushInNeutral`, `PlayerImpactFall`, `SwitchHUDIn`) + Timecycle controls.
- **Live Telemetry HUD & In-Game Luau Script Manager**: Toggleable on-screen Telemetry HUD (speed, coordinates, heading/compass, `JASON`/`LUCIA` badge) and a built-in **Luau Scripts** submenu to enable/disable `.luau` scripts live (`scripts/` <-> `scripts/.disabled/`) and install bundled examples without leaving the game.
- **Safe Persistence**: Saved under `%LOCALAPPDATA%\VISE\vise-menu.json` with a 60-second `config.applying` crash-guard marker.

---

## 3. Running & Managing Luau Scripts

VISE ships **84** strict-validated `.luau` scripts (shared stdlib modules in [`scripts/lib/`](../scripts/lib/) + showcase scripts in [`scripts/examples/`](../scripts/examples/)), including `leonida_tour.luau`, `stunt_vehicle_plus.luau`, `storm_director.luau`, `gravity_sandbox.luau`, `native_inspector.luau`, `protagonist_switcher.luau`, `super_powers.luau`, `session_logger_hud.luau`, and `freecam.luau`.

1. **Enable scripts live**:
   - Use **VISE Menu -> Luau Scripts**, **or**
   - Copy `.luau` files into `<runner_dir>/scripts/` (up to **32** active scripts by default per watched directory, `256 KiB` max each), **or**
   - Toggle via CLI:
     ```powershell
     .\scripts\vise-manage.ps1 scripts list --target "F:\gta6\ReVIctory"
     .\scripts\vise-manage.ps1 scripts enable leonida_tour --target "F:\gta6\ReVIctory"
     .\scripts\vise-manage.ps1 scripts disable storm_director --target "F:\gta6\ReVIctory"
     ```
2. **Hot-reload live**: Edit and save any `.luau` file in `scripts/` — `vise-luau.asi` / `libvise-luau.so` reloads it on the next `250 ms` debounced tick. Broken syntax or init errors are rejected cleanly while the last working VM continues running.
3. **Validate statically before launching**:
   ```bash
   python scripts/validate-luau-scripts.py --strict --check
   # or: .\scripts\vise-manage.ps1 validate --strict --check
   ```
   Backed by **31** strict ABI validator unit tests, this verifies every 64-bit native hash and `NAMESPACE::NAME` string against `profiles/natives.1.0.2.1.json`, flags known ABI hazards (`docs/ragetools-pr-patches.json`), catches dead `SET_PLAYER_MODEL` calls, Wave 4/5 scale/misnaming traps, and radian-vs-degree mistakes.

---

## 4. Creating Your First Mod

### Option A: Scaffold in One Command (`create-vise-mod` or `vise-manage new-mod`)

Generate a clean **Luau**, **C++20**, or **C11** project immediately:

```powershell
# Windows PowerShell
.\scripts\create-vise-mod.ps1 -Name MyLuauMod -Language luau -OutDir .\my-luau-mod -Author "YourName"
.\scripts\create-vise-mod.ps1 -Name MyCppMod  -Language cpp  -OutDir .\my-cpp-mod  -Author "YourName"
```

```bash
# Linux / Bash
./scripts/create-vise-mod.sh --name MyLuauMod --lang luau --out ./my-luau-mod --author "YourName"
./scripts/create-vise-mod.sh --name MyCppMod  --lang cpp  --out ./my-cpp-mod  --author "YourName"
```

### Option B: Set Up the VS Code Modder Kit (`sdk/vscode/`)

For Luau IntelliSense and C++20/Luau code snippets in VS Code:
1. Install the [Luau Language Server](https://marketplace.visualstudio.com/items?itemName=JohnnyMorganz.luau-lsp) extension.
2. Copy [`sdk/vscode/settings.recommended.json`](../sdk/vscode/settings.recommended.json) into `.vscode/settings.json` (wires `sdk/luau/vise.d.luau` automatically).
3. Copy [`sdk/vscode/vise-luau.code-snippets`](../sdk/vscode/vise-luau.code-snippets) and [`sdk/vscode/vise-cpp.code-snippets`](../sdk/vscode/vise-cpp.code-snippets) into `.vscode/` for one-keystroke boilerplates.

### Option C: Learn from Complete C++20 Examples

Build and study VISE's two standalone C++20 example mods using header-only [`<vise_game.hpp>`](../sdk/include/vise_game.hpp):
- [`examples/cpp-native-mod/`](../examples/cpp-native-mod/) — Minimal C++20 ABI 1.6 `.asi` / `.so` template with `<vise_game.hpp>` and `<vise_natives.hpp>`.
- [`examples/cpp-telemetry-hud/`](../examples/cpp-telemetry-hud/) — Zero-ImGui telemetry HUD demonstrating radian-to-compass conversion, Leonida region classification, protagonist detection (`Jason`/`Lucia`), thread-safe tick-to-UI snapshotting, and standalone C++20 unit tests.
- [`examples/cpp-fiber-hud-mod/`](../examples/cpp-fiber-hud-mod/) & [`examples/cpp-hook-mod/`](../examples/cpp-hook-mod/) — Cooperative fibers, 2D HUD draw, keyboard callbacks, bidirectional Luau events, and ABI 1.6 game function hooking (`register_hook`).

### Test Offline Without Launching the Game

- **Luau scripts**: Run `vise-offline-demo.exe --watch .\my-luau-mod` (press **Enter** to advance host ticks and test hot reload).
- **Native `.asi` plugins**: Run `vise-sdk-host.exe C:\abs\path\to\my_mod.asi` (verifies init, ticks, and clean shutdown) or `vise_dx12_fixture.exe --frames 60 C:\abs\path\to\my_overlay.asi` for `register_ui` callbacks.

---

## 5. Diagnosing Issues

Run `vise-manage doctor` against your runner folder whenever something doesn't load as expected:

```powershell
.\scripts\vise-manage.ps1 doctor --target "F:\gta6\ReVIctory"
```

`doctor` inspects core binaries, `vise.ini`, `profiles/1.0.2.1.json` + `natives.1.0.2.1.json`, PE64/ELF64 `vise_plugin_init` exports, Luau script limits, and `vise.log` warnings/errors — including any plugin crash telemetry logged by VISE's cross-platform Windows SEH / Linux POSIX fault guard (module basename + RVA + access-violation address).

---

## Next Steps

- [Live-Game Verification Matrix (`v0.6.0`)](live-verification.md) — Runner compatibility across Windows (`CNF-Larp`, `Larp`, `LarpCity`, `LARPSLOP`, `ReVIctory`, `Vesper`, `VIctory`, `Vodka`) and Linux (`xmem`), plus verified live-game features.
- [Story Flow & Save Protection](story-flow.md) — 266 story graph nodes (`220` named missions), `vise.story.*` scripting API, and NPC disguise save protection.
- [Modding Guide](modding-guide.md) — Full Luau & C++20 ABI 1.7 (`<vise_game.hpp>`) API reference, all **13 deep binary RE references**, and **GTA VI `1.0.2.1` Modder Gotchas**.
- [Luau Mod Starter Pack](../scripts/examples/README.md) — Complete hotkey matrix for all bundled `.luau` mods.
- [GTA VI `1.0.2.1` ECS & Engine Architecture Reference](architecture/gta6-scarlett-ecs-reference.md) — Deep engine internals for native & RE developers.
- [Changelog](../CHANGELOG.md) — Complete release history and verification milestones.
