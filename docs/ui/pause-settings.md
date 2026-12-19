# Pause rows and Settings rows

[Back to the UI docs index](README.md)

## Pause rows

`pause.row_add(label)` adds up to four rows to the pause list. The list's layout source is edited
before the parser, and the attached widget tree is walked to map our copies.

- **Parser match.** The element is a `Children` with exactly six row children followed by the hidden
  `rage__fwuiStackPanel`. The source nodes do **not** carry a reliable child-count at a fixed offset,
  so the check counts children by walking `+0x48`/`+0x30` (and the parser's array form `+0x50`/`+0x58`
  when the `+0x1A` array flag is set). It requires six rows with at least one child each, then asks the
  title's own attribute lookup (`0x44FDF0`, `add rcx,8; jmp`) for the seventh child's `type` and
  requires `rage__fwuiStackPanel`. The row child counts vary (5,4,5,5,5,4,5 here), so homogeneity is
  not part of the match. The detour also matches nested parse calls. The array parser is called twice
  for the same source element (a sizing pass and a fill pass), so an element that already got its copy
  is remembered and skipped; without that the list grew by two rows per opening. When the parser sees
  a 6..9-child candidate it logs
  `game ui pause parser: element=... children=N [i class=... type=... n=...] stack=<0|1>`; a match logs
  `game ui pause parser: pause list matched ...`, and attach keeps logging
  `our rows went into <k> sources of the pause list since the last attach` (k should be 1).
- **Row identities.** Each clone receives a distinct top-level `Name` before parsing when the
  source exposes a valid name, because the native focus manager uses case-sensitive widget names
  in its paths. The copied buffer is checked before mutation; unavailable names fall back to the
  upstream cloning behavior.
- **Mod-row order.** Native plugins may request a signed order through the fork's ABI 1.11
  `pause_menu_order` extension. Smaller values appear first after the stock rows; the default is
  zero, and equal values keep their existing slot order. Changes appear on the next menu build.
- **Mod-row icons.** Upstream ABI 1.9 clones stock rows 0..5, preserving their native icons.
  The fork additionally supports the stock Quit texture (not a stock row) via
  `VISE_PAUSE_ICON_QUIT_TEXTURE`; it changes only the Settings icon leaves in a cloned row.
  The texture set is `0xF12C8D5E71C5119B`; normal/focus hashes are at `+0x190` on the
  `0x619DBA0` image widget. Quit and Game were confirmed in-game with ViseTweaks.
- **Focus.** Upstream focus tracking clears cloned highlights on focus loss and close, and
  gates Accept on visible pause state and the captured router. Explicitly ordered native rows
  may dispatch Accept from a known focused widget when router capture is unavailable; a known
  foreign router still follows the original path.
- **Attach walk.** Only a panel is allowed to expose children at `+0x16C`/`+0x170`; a text/leaf
  widget has arbitrary data there. The walk calls the title's own `pause.is_panel` (`0x593240`,
  entry bytes `56 57 48 83 EC 28 48 8D 7C 24 24 48 89 CE 48 89 F9`) and returns for every node it
  rejects. If `pause.is_panel` cannot be byte-verified, the walk falls back to the known container
  vtables (screen `0x061A1AC0`, panel `0x0631AD00`, row `0x06310470`, grid `0x063100A0`,
  `0x061A0F90`, `0x061A7660`) and skips unknown nodes. `find_text_with_hash` and `set_text_hashes`
  use the same gate, so the Settings-label search never reads a leaf's `+0x16C`/`+0x170`.
- **Faults.** A walk fault logs `game ui pause rows: widget walk faulted; keeping the surface on
  and skipping this attach` and leaves `pause_ready` set. One bad node no longer turns the whole
  pause surface off; the next open retries.

### Native entry icons and focus (ABI 1.9)

`vise_pause_entry_desc_v1` retains its 48-byte ABI 1.5 prefix and appends a
16-byte icon tail (64 bytes total). Sizes 48..63 use the default Settings
template; without the legacy icon flag, sizes of at least 64 read `icon_kind`,
`icon_index`, and `icon_key`. Larger future descriptors are accepted. ABI 1.11 adds
the optional ordering flag. A 64-byte descriptor with `VISE_PAUSE_ENTRY_ICON`
uses the legacy layout: order at offset 48 and legacy icon at offset 56. The
current layout stores those fields after the 64-byte upstream descriptor at
offsets 64 and 72. Only exact 56-byte order-only and 64-byte icon descriptors
use legacy offsets. Legacy-only backends support ordering through the icon
descriptor but do not advertise `pause_menu_order` or `pause_menu_quit_icon`.

- `VISE_PAUSE_ICON_DEFAULT` (0) clones Settings, stock child 5.
- `VISE_PAUSE_ICON_NONE` (1) returns `VISE_ERR_NOT_SUPPORTED`: hiding a pause
  icon has no verified operation yet.
- `VISE_PAUSE_ICON_STOCK` (2) clones stock child `icon_index` (0..5), including
  its icon. The custom label replaces text hashes found on that template.
- `VISE_PAUSE_ICON_KEY` (3) returns `VISE_ERR_NOT_SUPPORTED` for every key.
- Fork-only `VISE_PAUSE_ICON_QUIT_TEXTURE` (8) selects the verified stock Quit texture.

Use a host with ABI minor 9 or later for icon selection. Older hosts accept
the descriptor prefix and retain their default Settings icon. An older
internal backend reports unsupported when it cannot honor another stock template.

Focus transitions clear the cloned row's verified highlight bit `0x2000` at
widget `+0x148`, under the fault guard and a row-vtable check. Stock-row focus
also clears the custom focus index. Default-priority native and Luau Accept routing
require a visible PauseMenu and a router captured while its original dispatch delivers
focus to an attached custom row. Explicitly ordered native rows may dispatch Accept
when their focused widget is known and router capture is unavailable; a known foreign
router still follows the original path. An Accept never establishes router ownership.
Custom-page commands require the captured router. The router's three binding-list
counts must also match its focus-time stamp.
Returning from a custom page restores the index but requires fresh focus to arm Accept.
Ordered rows retain widget associations across visibility changes until the next
pause-list attachment. Rebuilding discards all previous associations, even when
the new list contains fewer rows. A closed-menu tick alone does not clear ordered
focus; focus loss on the ordered widget or stock Settings while hidden clears it.
The visibility check uses the live `0x052295A0` layout (`+0x1C`, `+0x20`, `+0x22`).

## Settings rows

`settings.section_add(name)` adds one section at the end of the Display tab, and
`settings.row_add(section, label)` adds a row to it (up to eight). The native side detours the
section count (`0x239E0A0`) and the value-change path (`0x23A7A20`); a new row is lent from the tab's
own first bool row (`row_maker` `0x23A1050`), gets its label through the text hook, and the section
grows when it is full. `settings_row_poll(id)` reports the value and a changed flag for the C ABI's
switch rows.

Use `GameUI.settings.row` to register a toggle. The callback receives a Luau boolean
on the script tick when the switch changes.

```luau
local id, err = GameUI.settings.row({
    section = section_id,
    label = "Show timer",
    kind = "toggle",
    value = true,
    on_change = function(enabled: boolean)
        show_timer = enabled
    end,
})
```

The raw binding is `vise.gameui.settings.row_add(section_id, label, "bool", true, callback)`.
It also accepts kind `0` and initial values `0` or `1`. A callback may remove its own row,
other rows or its section. Newly registered callbacks start polling on the next tick.
An error disables only the failing callback.
