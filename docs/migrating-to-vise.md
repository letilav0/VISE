# Migrating to VISE (from ViceHook, ScriptHook-VI, or Standalone `xinput1_4.dll` Mods)

You do **not** have to rewrite working mods on day one. VISE runs existing **ViceHook** and **ScriptHook-VI** plugins out of the box, and provides a clean step-by-step path to native **VISE C++20 ABI 1.6** or live-reloading **Luau** whenever you want zero-dependency builds, game function hooks, VFS integration, or cross-mod events.

> Related guides: [compat-layer.md](compat-layer.md) · [modding-guide.md](modding-guide.md) · [luau-cookbook.md](luau-cookbook.md) · [vfs-modding-guide.md](vfs-modding-guide.md) · [linux-runner-guide.md](linux-runner-guide.md)

---

## 1. Drop-In Compatibility (Zero Rewrites)

### ScriptHook-VI `.asi` / `.so` plugins
1. Drop your compiled ScriptHook-VI plugin directly into VISE's `plugins/` folder — no companion DLL is required.
2. VISE's `PluginManager` automatically detects the `shvi_plugin_load` export (and optional `shvi_plugin_unload`), hands it a full ABI `1.14` `shvi_api` function table, and gives the plugin shadow-copy hot-reload and SEH/signal fault containment for free.
3. Want a clean-room MIT starter to recompile from source? See [`examples/compat-shvi-sample/`](../examples/compat-shvi-sample/README.md) (`sdk/compat/shvi/`).

### ViceHook `.asi` plugins
1. Ensure VISE's clean-room **`ViceHook.dll`** is in the VISE root folder (next to `vise_core.dll`), `compat/ViceHook.dll`, or `plugins/ViceHook.dll`.
2. Drop your unmodified ViceHook `.asi` into `plugins/`.
3. `vise_core.dll` preloads and binds `ViceHook.dll` to VISE Core ABI 1.6 before scanning `plugins/`, so Windows resolves your `.asi`'s `ViceHook.dll` imports directly to VISE's bridge.

The bridge exposes the ViceHook 0.10.1 C ABI (77 exports, `getHookVersion` = `0x000A01`), including `ViceHookOnLoad` support for VISE-managed plugins. Run game natives from a registered script fiber. For 1.0.2.1 mission replay and the limits of story graph command support, see the [ViceHook export and command tables](compat-layer.md#1-vicehook-vicehookdll--vicehooklib).
4. Reference source template: [`examples/compat-vicehook-sample/`](../examples/compat-vicehook-sample/README.md) (`sdk/compat/vicehook/`).

### Incremental C++ Migration Helper
If you are ready to drop the `ViceHook.dll` import but want familiar helpers (`EntityRef`, `Vec3Cell`, `engine_hash()`, `wait_ms()`, `invoke_hash<R>()`), include `<vise_compat.hpp>` alongside `<vise.hpp>` (see [`sdk/compat/vise_compat.hpp`](../sdk/compat/vise_compat.hpp)).

---

## 2. Side-by-Side API Cheat Sheet

| Capability | ViceHook (`<vicehook/main.h>`) | ScriptHook-VI (`<shvi/shvi.hpp>`) | VISE C++20 ABI 1.7 (`<vise.hpp>`, `<vise_game.hpp>`) | VISE Luau (`scripts/*.luau`) |
| :--- | :--- | :--- | :--- | :--- |
| **Entry / Unload** | `DllMain(ATTACH / DETACH)` | `shvi_plugin_load(api)` / `shvi_plugin_unload()` | `vise_plugin_init(host, info)` / `vise_plugin_shutdown(host)` | Top-level chunk (auto-cleaned on reload) |
| **Cooperative Fibers** | `scriptRegister(mod, fn)` + `WAIT(ms)` | `api->script_register(mod, fn, u)` + `shvi::wait(ms)` | `host.register_script(fn, u)` + `host.script_wait(ms)` | `vise.timer.after(ms, fn)` / `vise.timer.every(ms, fn)` |
| **Per-Frame Tick** | `for (;;) { ...; WAIT(0); }` | `api->tick_register(mod, fn, u)` | `host.register_tick(fn, u)` | `vise.on_tick(function(dt) ... end)` |
| **Keyboard & Pad** | `keyboardHandlerRegister(fn)`, `getPadState(&pad)` | `api->keyboard_register(fn, u)`, `shvi::input_block(flags)` | `host.register_key(fn, u)` (`vise_key_fn` + modifier flags) | `vise.input.is_down("F6")`, `just_pressed("F6")`, `pad_is_down(...)` |
| **2D HUD / Overlay** | `drawRect(...)`, `drawText(...)`, `showNotification(...)` | `UI_DRAW_RECT`, `UI_DRAW_TEXT`, `shvi::notify(...)` | `host.register_hud(fn, u)` (`vise_draw_api_v1`), `host.register_ui(...)` | `vise.ui.on_hud(...)` (`draw_rect`, `draw_text`), `vise.ui.on_menu(...)` |
| **Game Subtitles / Hints** | `showNotification(utf8)` | `shvi::hud_subtitle_show(...)`, `shvi::hud_help_show(...)` | `VISE::_SHOW_OBJECTIVE`, `VISE::_SHOW_HINT` | `vise.native.call("VISE::_SHOW_HINT", ...)` |
| **64-Bit Natives** | `nativeInit`/`nativePush64`/`nativeCall` or `vh::invoke<R>(hash, ...)` | `shvi::invoke<R>(hash, ...)` or `EngineHash("NAME")` | `host.invoke_native(hash, &ctx)`, `<vise_game.hpp>`, or `vise::compat::invoke_hash<R>` | `pcall(vise.native.call, "NS::NAME", "h,b->v3", ...)` |
| **Cash & Spawning** | `addStoryCash()`, `spawnPed(...)`, `spawnVehicle(...)` | `shvi::ped_create(...)` | `VISE::_ADD_CASH`, `VISE::_CREATE_PED`, `VISE::_CREATE_VEHICLE` | `vise.native.call("VISE::_ADD_CASH", "u,i->i", ...)` |
| **Cross-Mod Events** | *(none — globals/exports)* | *(none — globals/exports)* | `host.subscribe_event(name, fn, u)` / `host.emit_event(name, json)` | `vise.events.on(name, fn)` / `vise.events.emit(name, payload)` |
| **Hot-Reload** | Restart or shadow-copy under VISE | Shadow-copy `.asi` reload under VISE | Shadow-copy `.asi` reload (`plugins/`) | Live 250 ms file watcher with automatic last-good rollback |

> For complete native C++20 starters, see [`examples/cpp-fiber-hud-mod/`](../examples/cpp-fiber-hud-mod/README.md) (fibers + 2D HUD + keyboard + bidirectional Luau events) and [`examples/cpp-hook-mod/`](../examples/cpp-hook-mod/README.md) (ABI 1.6 `register_hook` game function hooking).

---

## 3. Moving Standalone `xinput1_4.dll` Mods to a VISE Plugin

Many early GTA VI mods ship as a custom `xinput1_4.dll` dropped next to the runner executable. That pattern breaks down immediately as soon as a player installs a second mod:

- **One proxy slot, instant collisions**: Only one `xinput1_4.dll` can sit in the runner directory. Manual proxy chaining is fragile, breaks clean uninstalls, and causes loader-lock crashes on shutdown.
- **Duplicate D3D12 hook fights**: Every standalone proxy hooks `IDXGISwapChain::Present` independently, triggering device-removed errors or blank overlays when combined.
- **Per-runner breakage**: Hardcoded module names (`GetModuleHandleW(L"game_scarlett_master.exe")`) fail on runners that use prepared `.dll` caches (`MEM_IMAGE`) or manual `VirtualAlloc` mappings (`MEM_PRIVATE`).

### What You Gain as a VISE Plugin (`plugins/*.asi` or `scripts/*.luau`)

- **Zero mod collisions**: VISE owns the single `xinput1_4.dll` forwarder and loads unlimited `.asi` plugins (in deterministic lexicographical order) plus live-reloading `.luau` scripts.
- **Shared overlay & HUD**: Draw 2D overlays via `register_hud` (`vise_draw_api_v1`) or ImGui tabs via `register_ui` with zero swap-chain hooking boilerplate.
- **Built-in VFS & hot-reload**: Override title assets cleanly through `vise-vfs` (see [vfs-modding-guide.md](vfs-modding-guide.md)), reload `.asi` plugins via shadow copy, or iterate in seconds with Luau hot-reload.
- **Fault containment**: Plugin init, tick, HUD, and shutdown calls run inside VISE's fault guard (`invoke_guarded`) so a faulting mod is quarantined instead of taking down the runner or peer mods.
- **Cross-runner & Linux support out of the box**: VISE matches the title image via `VirtualQuery` + `profiles/1.0.2.1.json` (`SizeOfImage` + COFF `TimeDateStamp`), so one plugin binary runs unmodified across **LarpCity**, **Vodka**, **MiniXs**, **Jaxe**, **Dilih**, and **Linux Proton / Wine** (see [runner-integration.md](runner-integration.md) and [linux-runner-guide.md](linux-runner-guide.md)).

### 3-Step Conversion Checklist

1. **Delete proxy boilerplate**: Remove your `xinput1_4.dll` export forwarders, `DllMain` bootstrap thread, and custom `VirtualQuery` / `Present` hooks.
2. **Export `vise_plugin_init` & `vise_plugin_shutdown`**: Include `<vise.hpp>` (and `<vise_game.hpp>`), fill `vise_plugin_info_v1`, and register your work with `host.register_script` / `host.register_tick`, `host.register_hud`, and `host.register_key`.
3. **Compile as `.asi` (or port gameplay logic to `.luau`)**: Drop the resulting `.asi` into `plugins/` (or `.luau` into `scripts/`) and test offline before launching the game.
