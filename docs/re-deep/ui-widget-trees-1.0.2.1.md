# GTA VI `1.0.2.1` - UI widget trees: finding and hiding one layer of the screen (in game)

> **Build:** `1.0.2.1` (`game_scarlett_master.exe`), offline single player, 2026-12-29. One PC, 1920x1080, VISE 1.2.1.
> **Scope:** the on-screen widget trees, the function that shows and hides a widget, and how it was used to hide the button prompts in the bottom right corner of the mod shop while a full-screen script UI is open.
> **Addresses:** RVAs from the image base.
> **Tags:** `read` = read from live memory; `called` = called, effect observed; `hooked` = hooked, behavior observed; `seen` = seen on screen; `inferred` = our conclusion, not proven.
> **Not the same as** the `HudVisNode` rules in [hud-visibility-tree-1.0.2.1.md](./hud-visibility-tree-1.0.2.1.md) or the active prompt list in [prompt-stack-1.0.2.1.md](./prompt-stack-1.0.2.1.md). Neither hid these prompts (section 4).

## Summary

| Finding | How checked |
| :--- | :--- |
| The screen is drawn from several separate widget trees. Each has a top widget with no parent, `3840x2160` in size. 10 were on screen on the shop's plates page. | `read`, 2026-12-29 |
| `0xB844A0` is `void(widget*, bool visible)`. It returns early if the widget already has that state, otherwise writes the byte at `+0x154` and notifies. | `static`, `hooked`, `called`, 2026-12-29 |
| Hiding the top widget hides everything in that tree. Showing it again brings it back as it was. | `called`, `seen`, 2026-12-29 |
| The bottom right prompts of the mod shop are a tree of their own, so they can be hidden without touching anything else. | `called`, `seen`, 2026-12-29 |
| Hiding a different top-level tree also hid the pictures and text that a VISE script was drawing. | `called`, `seen`, 2026-12-29 |

## 1. Widget layout

Offsets from the widget pointer. Sizes and positions are in units of a `3840x2160` screen.

| Offset | Type | Field | How checked |
| :--- | :--- | :--- | :--- |
| `+0x00` | `ptr` | vtable, identifies the kind of widget | `read` |
| `+0x70` | `widget*` | parent, `0` for the top widget | `read` |
| `+0x98` | `f32[2]` | width, height | `read`, matches the screen |
| `+0x120` | `f32[2]` | x, y on screen | `read`, matches the screen |
| `+0x154` | `u8` | visible | `read`, `called` |
| `+0x16C` | `u32` | child count | `read` |
| `+0x170` | `widget**` | children | `read` |
| `+0x198` | `u32` | text hash, on text widgets only. `0` for text without one. | `read` |

Not every kind of widget has a child list at `+0x170`. Check that each child's `+0x70` points back at the parent before following it.

| vtable RVA | Kind |
| :--- | :--- |
| `0x6310BD0` | top widget of a tree |
| `0x61A2C90`, `0x61A38E0` | text |

## 2. `SetVisible` at `0xB844A0`

First 16 bytes, for checking before a hook:

`56 48 83 EC 20 38 91 54 01 00 00 75 06 48 83 C4`

We call it while holding the scripts' UI lock (`lock 0x4B40`, `unlock 0x4D9DAB0`, object `image+0xAAD44E0`, the same as VISE uses).

## 3. Hiding the shop's prompts

What worked, without guessing any address:

1. Hook `0xB844A0`. Only record the widget pointer there, because it runs on the game's own threads.
2. On the script tick, climb from each recorded widget through `+0x70` to its top widget. That gives the live trees.
3. Pick the visible tree whose visible text widgets are **all** in the bottom right corner (`x > 50%` of the width, `y > 85%` of the height).
4. Call `SetVisible(top, false)` under the UI lock.
5. While it is hidden, hold back the game's own `SetVisible` calls for that one widget and remember the last value.
6. Afterwards, check that the widget is still a top widget, then restore what the game last wanted.

The prompt tree on the plates page, `read` 2026-12-29:

```
6310BD0  0,0        3840x2160   top
  619F590  0,0      3840x2160
    61A16D0  0,0    3840x2160
      6312440 / 6310470   320,182   3520x1978
        631AD00  3074,2022   702x104   the strip of prompts
          631AD00  3555,2022   221x104   one prompt: text 61A2C90, button sign 619D8F0
          631AD00  3074,2022   482x104   one prompt: text 61A2C90, button sign 619D8F0
```

With two prompts the tree had 14 widgets, with three it had 17. It was hidden and restored many times over four builds of one mod, with no crash traced to it (`called`, `seen`, 2026-12-29).

## 4. What did not hide them

| Attempt | Result |
| :--- | :--- |
| Drawing over the corner from a script | The prompts are drawn on top (`seen`) |
| Settings byte for "Bottom Right Prompts" set to off in memory | Still shown in the shop (`called`, `seen`). Not tried through the settings menu. |
| Hiding each prompt on the active list at `[image+0xA9B3E18]` with the function behind `_UI_PROMPT_SET_VISIBLE` | Still shown in the shop (`called`, `seen`) |
| Hiding the root `HudVisNode` | Prompts stayed (`called`, `seen`) |
| `_SET_HUD_ENABLED` | No effect to observe: it was already off in the shop (`read`) |

**Hazard: this froze the game.** Calling prompt natives with guessed handles caused repeated memory faults, and the game then stopped responding and had to be force quit (2026-12-29). Only use handles that the game gave you. That the calls caused the freeze is `inferred` from the log.

## 5. Not confirmed

- Tested in the mod shop only, on one PC. Other menus may arrange their prompts differently.
- What each of the other trees draws was not mapped.
- That script drawing sits in the HUD's tree is `inferred`: it disappeared together with one top-level tree.
- The meaning of the vtables other than text and top widget is a guess from their place on screen.

Found while making [DMVI](https://github.com/UnimpressivelyRural/dmvi) by UnimpressivelyRural, whose source has a working version in `src/game_hints.hpp` (MIT). The analysis and this write-up were done with an AI agent (Claude, by Anthropic). The tests ran in a real game.
