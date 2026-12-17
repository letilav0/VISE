# VISE `examples/` Reference Suite

Standalone and suite-buildable reference mods for **GTA VI `1.0.2.1` (Scarlett)** targeting VISE's public **C ABI `1.7`** C++20 SDK (`<vise.hpp>`, `<vise_game.hpp>`), the clean-room **ViceHook / ScriptHook-VI** compatibility headers (`sdk/compat/`), and the **Luau** scripting runtime.

## Included Examples

| Directory | Stack / Target | What It Demonstrates |
| :--- | :--- | :--- |
| [`cpp-fiber-hud-mod/`](cpp-fiber-hud-mod/README.md) | **C++20 (ABI 1.4)** | Modern ABI 1.4 starter: cooperative script fiber (`register_script` + `script_wait`), per-frame 2D overlay HUD (`register_hud` + `vise_draw_api_v1`), game-window keyboard callbacks (`register_key`), and bidirectional `subscribe_event` / `emit_event` interop with Luau. |
| [`cpp-hook-mod/`](cpp-hook-mod/README.md) | **C++20 (ABI 1.6)** | Game function hook: `register_hook` on the `MISC::GET_GAME_TIMER` handler by image offset with an expected-bytes check, a typed detour that counts calls and runs the original, and a clean no-op on hosts without the `"hooks"` capability. |
| [`compat-vicehook-sample/`](compat-vicehook-sample/README.md) | **C++20 (ViceHook Compat)** | Clean-room ViceHook-style `.asi` sample compiled against `sdk/compat/vicehook/` (`scriptRegister`, `WAIT`, `vh::invoke`, `keyboardHandlerRegister`, `drawRect`/`drawText`, `addStoryCash`, `showNotification`) running under VISE's `ViceHook.dll` bridge. |
| [`compat-shvi-sample/`](compat-shvi-sample/README.md) | **C++20 (ScriptHook-VI Compat)** | Cross-platform ScriptHook-VI `.asi` / `.so` starter compiled against `sdk/compat/shvi/` (`shvi_plugin_load` ABI negotiation, `tick_register`, `script_register` + `shvi::wait`, `shvi::invoke`, `UI_DRAW_RECT`/`UI_DRAW_TEXT`, clean `shvi_plugin_unload`). |
| [`v032-reference-showcase/`](v032-reference-showcase/README.md) | **C++20 + Luau** | Flagship showcase: `<vise.hpp>` + `<vise_game.hpp>`, 16-byte aligned ground probes, safe handle/float validation, deterministic shutdown restoration, CTest suite, plus a Luau script using `VISE::_SHOW_HINT`, `Prompt`, `ListMenu`, `ViseHelpers`, and clean unload restoration. |
| [`cpp-v032-messenger/`](cpp-v032-messenger/README.md) | **C++20** | Allocation-free C++20 client & plugin for built-in synthetic natives (`VISE::_ADD_TEXT_MESSAGE`, `VISE::_SET_TEXT_LABEL`, `VISE::_CLEAR_TEXT_LABEL`, `VISE::_SHOW_HINT` + `HUD::_CLEAR_MESSAGE_REQUEST`), UTF-8 boundary-safe text sanitization, refusal rollback, and an offline mock-host CTest suite. |
| [`cpp-native-mod/`](cpp-native-mod/README.md) | **C++20 (ABI 1.1)** | Minimal, zero-dependency `.asi` / `.so` native mod template with tick lifecycle, Golden Hour preset, godmode toggle, vehicle repair/wash, and offline host compatibility. |
| [`cpp-telemetry-hud/`](cpp-telemetry-hud/README.md) | **C++20** | Live Leonida telemetry HUD plugin with radian-to-compass math, Jason/Lucia protagonist detection, Leonida region classification, lock-guarded overlay callback (`register_ui`), and CTest unit tests. |

## Build & Verify All Examples

### Windows (MSVC 2022)

```powershell
cmake -S examples -B build-examples -A x64 `
  -DVISE_BUILD_EXAMPLES=ON `
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build-examples --config Release
ctest --test-dir build-examples -C Release --output-on-failure
```

### Linux (GCC / Clang)

```bash
cmake -S examples -B build-examples -G Ninja \
  -DVISE_BUILD_EXAMPLES=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build-examples
ctest --test-dir build-examples --output-on-failure
```

To build with Clang specifically:

```bash
CC=clang CXX=clang++ cmake -S examples -B build-examples-clang -G Ninja \
  -DVISE_BUILD_EXAMPLES=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build-examples-clang
ctest --test-dir build-examples-clang --output-on-failure
```

## Validate Luau Examples

```bash
python3 scripts/validate-luau-scripts.py examples/ --strict --check
python3 scripts/check-repo-integrity.py
```
