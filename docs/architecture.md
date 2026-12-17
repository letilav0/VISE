# Architecture

VISE is a script loader and mod runtime. It is not a launcher and it does not patch `game_scarlett_master.exe`. On Windows it enters the process through a proxy adapter (`xinput1_4.dll` by default). On Linux it attaches with `LD_PRELOAD` (`libvise_core.so`) or through the Kelvaroq adapter. The same core hosts native plugins, the Luau loader, a live DX12/ImGui overlay, and clean-room ViceHook / ScriptHook-VI compatibility bridges.

```
runner
  └─ adapter
       Windows: xinput1_4.dll (and the other proxy DLLs under adapters/)
       Linux:   LD_PRELOAD libvise_core.so, or the Kelvaroq adapter
            └─ core.dll / libvise_core.so
                 ├─ plugins/*.asi          native mods, C ABI 1.7 (append-only from 1.0)
                 ├─ plugins/luau.asi       first-party, same ABI
                 │    └─ scripts/*.luau
                 ├─ ViceHook.dll           v0.10.1 bridge, 77 exports, getHookVersion 0x000A01
                 └─ ScriptHook-VI bridge   shvi_plugin_load, shvi_api ABI 1.14
```

`core.dll` / `libvise_core.so` owns the things that must exist once in a process: the signature scanner, the per-build profile, the script-thread hook and fiber scheduler, the native invoker (6,829 verified `1.0.2.1` handlers), and the DX12 / ImGui overlay. Plugins ask the host for those services; they do not hook `Present` or the script VM themselves.

## Boot

`DllMain` only calls `DisableThreadLibraryCalls` and starts a bootstrap thread. Loading other modules or touching the CRT locks from `DllMain` is a good way to deadlock the process.

The bootstrap thread waits until the game image is mapped. A proxy DLL loads when the runner starts, which is earlier than when `game_scarlett_master.exe` shows up in the address space. Once the image is present, core matches it against `profiles/*.json` (hash, `SizeOfImage`, COFF timestamp), then installs hooks and loads plugins.

The shipping Windows adapter is `xinput1_4.dll` (seven XInput exports, forwarded to System32). `mods/` loose-file overrides are a separate path, owned by `plugins/vise-vfs.asi`. The offline test host in `hosts/` exercises the ABI without a runner.

## Plugins

Native mods are `.asi` files (`.so` on Linux) that export `vise_plugin_init`. The host hands in a size-tagged `vise_host_api_v1` and the plugin fills a `vise_plugin_info_v1`. If the ABI major does not match, or the host is older than the plugin's minor, init fails and the module is unloaded. A plugin that throws or returns an error should not take the rest of the process down. The current host contract is ABI 1.7; plugins built for 1.0–1.6 still load.

The Luau runtime is itself an `.asi` (`plugins/luau.asi` / `libvise-luau.so`). Script authors get `vise.log`, `vise.on_tick`, `vise.wait`, `vise.native`, `vise.gameui`, and `vise.ui`, with file-watch reload and errors contained to the script. Scripts live in `scripts/*.luau`.

ViceHook plugins import `ViceHook.dll`. VISE's clean-room bridge (ViceHook v0.10.1, 77 exports, `getHookVersion` = `0x000A01`) is preloaded and bound before `plugins/` is scanned. See [compat-layer.md](compat-layer.md).

## Profiles

Offsets and handler tables change between builds. They do not belong in C++. `profiles/1.0.2.1.json` identifies `game_scarlett_master.exe` (SHA-256, image size, COFF timestamp) and carries the script-tick hook plus the scanner signatures the live core installs. `profiles/natives.1.0.2.1.json` is the verified native catalog: 6,829 handlers, none skipped.

## Overlay

One swap-chain hook (`Present1` / `ResizeBuffers1`), one ImGui context. Plugins register a tab through `register_ui` and per-frame HUD draws through `register_hud`. When the overlay is live, `query_capability("overlay")` and `query_capability("overlay_draw")` report present. A host without the hook (the offline test host, or `enable_overlay = false`) reports them absent and `register_ui` returns `VISE_ERR_UNAVAILABLE`.
