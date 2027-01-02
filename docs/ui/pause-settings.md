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
  not part of the match. The element's own item, its parent at `+0x28` (the title's `insert_after`,
  `0x4FB59E0`, copies that link), must be a `rage__fwuiStackPanel` too. A screen loaded at boot has a
  look-alike, the `Children` of a `rage__fwuiGrid` with the same seven-child shape. A row copied into
  it doubled the phone home's app-name pill whenever a row existed before that screen loaded (e.g. one
  added at plugin load). That list is left alone and logged
  `game ui pause parser: a list shaped like the pause list, not in a stack panel, left alone element=...`
  (up to four times). The detour also matches nested parse calls. The array parser is called twice
  for the same source element (a sizing pass and a fill pass), so an element that already got its copy
  is remembered and skipped; without that the list grew by two rows per opening. When the parser sees
  a 6..9-child candidate it logs
  `game ui pause parser: element=... children=N [i class=... type=... n=...] stack=<0|1>`; a match logs
  `game ui pause parser: pause list matched ...`, and attach keeps logging
  `our rows went into <k> sources of the pause list since the last attach` (k should be 1).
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
template; sizes of at least 64 read `icon_kind`, `icon_index`, and `icon_key`.
Larger future descriptors are accepted. `flags` remains zero.

- `VISE_PAUSE_ICON_DEFAULT` (0) clones Settings, stock child 5.
- `VISE_PAUSE_ICON_NONE` (1) returns `VISE_ERR_NOT_SUPPORTED`: hiding a pause
  icon has no verified operation yet.
- `VISE_PAUSE_ICON_STOCK` (2) clones stock child `icon_index` (0..5), including
  its icon. `icon_index` 6 clones Settings and replaces its pause icon texture
  pair with the stock Quit door/exit icon (`0x0BC80642` normal / `0xBD1D2485`
  focused in texture set `0xF12C8D5E71C5119B`). The custom label replaces text
  hashes found on that template.
- `VISE_PAUSE_ICON_KEY` (3) returns `VISE_ERR_NOT_SUPPORTED` for every key:
  no pause texture field has been verified. Phone texture offsets do not apply.

Use a host with ABI minor 9 or later for icon selection. Older hosts accept
the descriptor prefix and retain their default Settings icon. An older
internal backend reports unsupported when it cannot honor another stock template.

Each build snapshots the registered row IDs, labels and stock templates through parsing and
attach, in registration order. Reusing a removed entry's slot appends the new row after the
surviving entries. Clones receive distinct source `Name` strings in owned storage so the
title does not share Settings focus/bindings between them; widget lookup uses the row ID.
All of this remains internal: the public ABI is still 1.10 with the existing icon tail.

Accept on an attached, focused custom row is consumed even when its native callback returns
zero or is unavailable; the copied stock Settings action must never run for that row.
Other unhandled custom-page commands retain their existing pass-through behavior.

Focus transitions clear the cloned row's verified highlight bit `0x2000` at
widget `+0x148`, under the fault guard and a row-vtable check. Stock-row focus
also clears the custom focus index. Both native and Luau Accept routing require
a visible PauseMenu and a router captured while its original dispatch delivers
focus to an attached custom row. An Accept never establishes router ownership.
Custom-page commands require the same router. The router's three binding-list
counts must also match its stamp, taken when the router's dispatch that
delivered the focus returns: while it moves focus the router's second binding
list is empty (`(2,0,1)` at FocusGained in game, `(2,2,1)` before and after).
A route call nested in a dispatch of the same router leaves the stamp to the
outer dispatch.
Returning from a custom page restores the index but requires fresh focus to arm Accept.
Closing Pause clears focus, router ownership, and cached widget pointers,
including on the game-thread tick.
The visibility check reads the HUD screen manager through the pointer at
`0x0999ABD8` (the slot holds the manager's address; it is not the manager), finds
`PauseMenu` (`0x01C46AD2`) in the table at manager `+0x20` (count `u16` at `+0x28`),
and applies the `0x052295A0` predicate to the entry's component: visibility bits
`+0x34`, hidden `+0x38`, state `+0x3A` (2 while shown). `0x052295A0` itself reads
them as `+0x1C`, `+0x20`, `+0x22` of what the component's vtable slot `+0x28`
returns (`0x04DF8430`: `lea rax,[rcx+18h]`, so component `+0x18`). These layout
corrections come from the live observations recorded with PR #356.

The v0.8.0 Accept path used the focused row directly. v0.9.0 added visibility and
router-ownership gates, but read the screen-manager slot as the manager and applied the
visibility offsets before the component's `+0x18` adjustment. It also stamped binding
counts while focus dispatch temporarily emptied a list. Those failures rejected custom
rows and let their cloned Settings bindings run (#357). The corrected visibility and
settled router stamp retain the ownership checks; PR #346's identity/snapshot changes
are integrated without its ABI 1.11 extensions or visibility-bypassing focus fallback.

## Settings rows

`vise.ini` accepts `settings_tab = display` (default) or `settings_tab = gameplay` to choose
the native tab for plugin sections. Existing switch rows continue to work on either tab.

The game UI C API also provides `settings_choice_add` for two to four named choices with
optional descriptions per choice. Use `settings_row_poll` and `settings_row_set` to read
or synchronize the value. Check the API table size and function pointers before use.
If the title's selector symbols cannot be verified, use switch rows as a fallback.

`settings_row_needs` enables a row when another choice row's value matches a bit in
the supplied mask. Add `VISE_SETTINGS_NEED_HIDE` to hide it instead of greying it out.
Rules apply while the menu is open; hidden rows retain their values.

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

## Native Settings Pages

Multiple plugins and VISE itself can register dedicated full-screen settings pages rendered by the
title's own Settings screen (native tabs, section headers, switches, int/float sliders, choice
lists, action rows, bottom descriptions, sounds, Restore Default / Restore All, and the stock
Settings backdrop) without installing competing hooks or embedding game RVAs in plugins.

Start with the [one-switch plugin](../../README.md#add-native-settings-to-a-c-mod).
For multiple tabs, retries, older hosts and C++/Luau persistence, follow the
[advanced settings guide](advanced-settings.md).

### C ABI (`vise_gameui_api_v1`)

Check `vise_gameui_api_v1.size` before calling the appended `settings_page_*` functions
(`offsetof(vise_gameui_api_v1, settings_page_is_open) + sizeof(void*)` = 880 bytes for the core
surface; `offsetof(vise_gameui_api_v1, settings_page_select_tab) + sizeof(void*)` = 904 bytes for
the full extended surface on x64):

- `settings_page_create(ctx, title, &page_id)` / `settings_page_destroy(ctx, page_id)`
- `settings_page_tab_add(ctx, page_id, label, &tab_id)`
- `settings_page_section_add(ctx, tab_id, label, &section_id)`
- `settings_page_row_add(ctx, section_id, &desc, &row_id)` where `desc.kind` is one of
  `VISE_SETTINGS_ROW_BOOL` (0), `VISE_SETTINGS_ROW_INT` (1), `VISE_SETTINGS_ROW_FLOAT` (2),
  `VISE_SETTINGS_ROW_LIST` (3), or `VISE_SETTINGS_ROW_ACTION` (4).
- `settings_page_row_set_int` / `settings_page_row_set_float` / `settings_page_row_set_range`
- `settings_page_row_set_help(ctx, row_id, help)` updates a row's description in place. If the
  row has focus, the pane shows the latest text on the next UI update without moving the selection.
  Each row reuses up to two text slots. Native inline `~INPUT_FRONTEND_*~` Scaleform button icons
  are resolved through `CControl` from `input_icons.gfx`.
- `settings_page_row_poll(ctx, row_id, &int_val, &float_val, &changed)`
- `settings_page_open(ctx, page_id)` / `settings_page_is_open(ctx, page_id, &is_open)`
- `settings_page_get_focused_row(ctx, page_id, &row_id)` returns the currently focused `row_id` on
  an open settings page (or `0`), enabling live HUD previews and contextual overlays.
- `settings_page_select_tab(ctx, page_id, tab_id)` switches the active tab of an open settings page
  on the next UI tick.
- `settings_page_row_set_visible_when(ctx, row_id, controller_row_id, min_value, max_value)` shows
  a row only while the controller, a switch, int or list row on the same page, is within the range
  (a list row's value is its option index). Pass `controller_row_id = 0` to remove the rule. VISE
  applies rules inside the menu, so rows appear and disappear as the player changes the controller,
  while plugin ticks are stopped. A hidden controller hides its dependents, empty sections lose
  their header, and hidden rows keep their values. Set rules before opening the page. Check the API
  table size through this member before calling it.

### Closing a native settings page

Register `on_settings_page_closed(ctx, page_id, callback, user)` after creating the page
and before opening it. ViSE calls the registered function once per exit, including when
focus returns to the pause menu and script ticks are still stopped. At that point
`settings_page_is_open` reports false. Poll changed rows before destroying the page
to return its slots to the shared 512-row pool immediately.

```cpp
struct Settings {
    const vise_gameui_api_v1* ui;
    uint32_t enabled_row;
    bool enabled;
};

static void VISE_CALL closed(void* user, uint32_t page_id)
{
    auto& settings = *static_cast<Settings*>(user);
    const auto* ui = settings.ui;
    int32_t value = 0, changed = 0;
    if (ui->settings_page_row_poll(ui->ctx, settings.enabled_row, &value,
                                   nullptr, &changed) == VISE_OK && changed)
        settings.enabled = value != 0;
    ui->settings_page_destroy(ui->ctx, page_id);
}

static bool watch_page(Settings& settings, uint32_t page_id)
{
    const auto* ui = settings.ui;
    return ui->size >= offsetof(vise_gameui_api_v1, on_settings_page_closed)
                       + sizeof(ui->on_settings_page_closed) &&
           ui->on_settings_page_closed &&
           ui->on_settings_page_closed(ui->ctx, page_id, closed, &settings) == VISE_OK;
}
```

Keep the context alive through the callback. It runs synchronously on the game UI
path, so keep it short, synchronize shared state and defer script-only work. On older
v1 tables, keep polling from script ticks as a fallback. Check the table size even
when the API version matches.

Each page has one registration. Registering again replaces it. If you reuse the
page, the registration survives reopening. Pass a null callback to unregister.
Before freeing a shared context, [unregister outside the callback](advanced-settings.md#6-shut-down-safely)
for every page that uses it. Before unloading the plugin, unregister all its remaining
pages. Each call waits for all in-flight close callbacks but clears only the specified
page's registration. If all pages were destroyed, use the last registered ID to wait
for callbacks still returning. ViSE returns `VISE_ERR_NOT_FOUND` after that wait.
Explicit destruction and shutdown do not generate close events.

### Defaults, Restore Default, & Restore All

Each mod owns its own defaults by filling `int_default` or `float_default` in
`vise_gameui_settings_row_desc_v1` when calling `settings_page_row_add`:

| Row Kind | Current Value Field | Default Field | Meaning |
| --- | --- | --- | --- |
| `VISE_SETTINGS_ROW_BOOL` | `int_value` (`0` or `1`) | `int_default` (`0` or `1`) | Off = `0`, On = `1` |
| `VISE_SETTINGS_ROW_INT` | `int_value` (`[int_min, int_max]`) | `int_default` | Clamped to `[int_min, int_max]` |
| `VISE_SETTINGS_ROW_FLOAT` | `float_value` (`[float_min, float_max]`) | `float_default` | Clamped to `[float_min, float_max]` |
| `VISE_SETTINGS_ROW_LIST` | `int_value` (`0..option_count-1`) | `int_default` (`0..option_count-1`) | Zero-based index into `options[]` |
| `VISE_SETTINGS_ROW_ACTION` | *(ignored)* | *(ignored)* | Skipped by Restore Default / Restore All |

```cpp
// Example: bool toggle whose default is Off (0), currently On (1) from the mod's INI
vise_gameui_settings_row_desc_v1 d{};
d.size = sizeof(d);
d.kind = VISE_SETTINGS_ROW_BOOL;
d.label = "My Feature";
d.help = "Enables my feature.";
d.int_value = config.my_feature ? 1 : 0;   // live value loaded from INI
d.int_default = 0;                         // mod's default value (Off)
api->settings_page_row_add(api->ctx, section_id, &d, &row_id);
```

- **How `Restore Default` works:** When the user triggers Restore Default on a focused row whose
  current value differs from `int_default` / `float_default`, VISE resets that row's backing value
  to its declared default, marks `changed = 1` for the mod's next `settings_page_row_poll` call,
  and refreshes the widget live in place.
- **How `Restore All` works:** Holding Restore All resets every row belonging to the currently open
  `page_id` across **all tabs** of that mod's page, marks every changed row `changed = 1`, and
  refreshes the visible tab live in place.
- **Complete isolation from game settings:** Both Restore Default and Restore All are intercepted
  whenever a VISE settings page is active and never forward to the stock game handlers — they can
  never reset the game's own settings or any other mod's settings.
- **Paired toggle + slider rows:** If a mod pairs a "Custom" bool toggle with a numeric slider,
  Restore All may mark both rows `changed = 1` in the same poll pass; handle `custom_val == 0`
  before adopting the slider value so restoring defaults does not re-enable the custom toggle.

### Isolation & Lifecycle

- Stock **Settings** stays completely untouched when opened normally because `settings_fill_tabs`
  only hijacks a Settings screen open when a pending `settings_page_open()` request was armed.
- Backing values live in fixed-capacity runtime arrays (`settings_page_int_values[512]`,
  `settings_page_float_values[512]`) so widget `+0x50` pointers never dangle across reallocation.
- Custom strings use a dedicated text-hook hash range (`0x4C416000..0x4C416FFF`) isolated from the
  public `LABL` pool.
- **VISE Settings** and plugins launched from the **VISE Plugins** sidebar automatically return to
  the **VISE Plugins** sidebar (with the previously selected item focused) when backed out of while
  the Pause Menu remains open.
- **VISE Settings** inside `VISE Plugins` uses this surface automatically when verified on the
  running build, falling back cleanly to the DX12 overlay page if unavailable.
