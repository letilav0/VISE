# Advanced native settings for C++ and Luau mods

[Game UI index](README.md) · [Settings API reference](pause-settings.md#native-settings-pages) · [One-switch C++ plugin](../../README.md#add-native-settings-to-a-c-mod)

This guide expands the one-switch plugin using the pattern tested in-game with **AGIIS Euphoria**.
It uses a small example mod with two tabs. The names, ranges and event messages below are examples
you can adapt to your own configuration.

[Bind the APIs](#1-bind-the-two-apis) · [Build the page](#2-build-controls-from-current-values) ·
[Collect edits](#3-read-once-and-release) · [Older hosts](#4-support-older-hosts-without-idle-polling) ·
[Persistence and Luau](#5-apply-and-persist-on-the-script-thread) · [Shutdown](#6-shut-down-safely) ·
[Testing](#7-verify-the-lifecycle)

**Keep the pause entry for the life of the plugin. Keep the settings page for one visit.**
A player can visit several mods under **Pause → VISE Plugins** while script ticks are stopped.
All mods share 512 native rows. ViSE currently allows up to eight tabs per page and 128 rows
per tab. A single visit still needs enough free slots to build its page.

| When | UI work | Configuration work |
|---|---|---|
| Startup | Register one entry when settings are ready | Load saved values and apply them even if the player never opens the menu |
| Ordinary gameplay or another mod's menu | No page, row polls or resume checks | Run gameplay with the current configuration |
| Select your entry | Build tabs, sections and rows, register for close, open | Use pending edits first, then current values, then defaults |
| Back to the parent menu | Read each value once and destroy the page | Keep edits by stable key |
| Reopen before a tick | Build fresh rows from the latest values | A later edit to the same key wins |
| Next script tick | No page access after successful cleanup | Apply one batch and schedule a save only if something changed |

For example, the player sets strength to 75%, backs out, reopens and changes only the
mode. The second page should show 75%. The next tick should receive both edits. If the
player instead restores the original strength, compare the final batch with the live
configuration so an unchanged value does not trigger a write.

## 1. Bind the two APIs

Use the [README plugin](../../README.md#add-native-settings-to-a-c-mod) for the plugin entry
points and [Game UI table lookup](c-abi.md). The host API owns pause entries, script ticks
and events. The Game UI table owns pages and rows. Pass each API its own `ctx`.

- Check host compatibility, `pause_menu` and `script_tick`. With the raw C API, check
  the host table size through each function you need and check the pointers. The
  [C++ wrapper](../../sdk/include/vise.hpp) checks individual host slots.
- Copy the Game UI table into zero-initialized, plugin-owned storage. If the core has
  not published it yet, retry from a script tick with a delay, for example five seconds.
  Keep gameplay independent of menu availability.
- For a hybrid mod, also check `events` and subscribe to the state event before asking
  Luau for a snapshot. Wait for a valid snapshot before registering the entry. Otherwise
  a page opened during startup might overwrite saved values with defaults.
- Call `api.register_pause_entry("My Mod", Menu::selected, nullptr, &menu, &entry)` once.
  The default placement is **VISE Plugins**. Keep `menu` at a stable address. In the
  selection callback, pass the same object to the close registration. Return 1 to
  consume the selection. Log registration errors and retry without adding duplicates.

Replace the one-switch example's mandatory close check with two checks. A host can
support native pages without supporting the appended callback. Both use Game UI v1.

```cpp
#include <vise.hpp>
#include <vise/game_ui.hpp>
#include <vise_natives.hpp>
#include <array>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <optional>

bool supports_pages(const vise_gameui_api_v1& ui)
{
    return ui.version == VISE_GAMEUI_API_VERSION && ui.available &&
        ui.size >= offsetof(vise_gameui_api_v1, settings_page_is_open)
                   + sizeof(ui.settings_page_is_open) &&
        ui.settings_page_create && ui.settings_page_destroy &&
        ui.settings_page_tab_add && ui.settings_page_section_add &&
        ui.settings_page_row_add && ui.settings_page_row_poll &&
        ui.settings_page_open && ui.settings_page_is_open;
}

bool supports_close(const vise_gameui_api_v1& ui)
{
    return ui.size >= offsetof(vise_gameui_api_v1, on_settings_page_closed)
                      + sizeof(ui.on_settings_page_closed) &&
           ui.on_settings_page_closed;
}
```

## 2. Build controls from current values

Keep a stable key for each setting. Page and row IDs expire on destruction. Store values
in one consistent representation across the menu and the event payload. In this example,
`strength` is a fraction from 0 to 1 in the configuration and a percentage from 0 to 100
in the UI. `mode` is a zero-based list index. If your config stores strings, map indices
to names explicitly. Keep the option order stable or migrate older saved values.

| Key | Tab / section | Control | Factory default |
|---|---|---|---|
| `enabled` | General / Features | Switch, 0 or 1 | 1 |
| `mode` | General / Features | List, 0 = Normal, 1 = Strong | 0 |
| `strength` | Tuning / Response | Float slider, 0–100% | 50% |
| `delay` | Tuning / Response | Integer slider, 0–500 ms in steps of 10 | 100 ms |

The C++ blocks below fit together as a helper for the README plugin. Initialize `ui`
from the checked table and `current` from validated configuration before registering.
Use `Menu::selected` as the selection callback. All keys in `current` and `pending`
use configuration units. Only `initial` uses the exact values given to the controls.

```cpp
struct Menu {
    enum Key : size_t { enabled, mode, strength, delay, count };
    using Values = std::array<double, count>;
    using Edits = std::array<std::optional<double>, count>;
    vise_gameui_api_v1 ui{};
    std::mutex mutex;
    Values current{1, 0, 0.5, 100};
    Edits pending{};
    Values initial{};
    uint32_t page = 0;
    uint32_t last_watched = 0; // Survives release() until shutdown drains callbacks.
    std::array<uint32_t, count> rows{};
    bool opening = false, watching = false, collecting = false, cleanup = false;
    double retry = 0;
    std::optional<uint32_t> clock_sample;
    unsigned missing_clock = 0;

    double value(Key key) const { return pending[key].value_or(current[key]); }

    bool build()
    {
        if (ui.settings_page_create(ui.ctx, "My Mod", &page) != VISE_OK)
            return false;
        uint32_t tab = 0, section = 0;
        auto group = [&](const char* title, const char* heading) {
            return ui.settings_page_tab_add(ui.ctx, page, title, &tab) == VISE_OK &&
                ui.settings_page_section_add(ui.ctx, tab, heading, &section) == VISE_OK;
        };
        auto add = [&](Key key, vise_gameui_settings_row_desc_v1 d) {
            d.size = sizeof(d);
            initial[key] = d.kind == VISE_SETTINGS_ROW_FLOAT
                ? double(d.float_value) : double(d.int_value);
            return ui.settings_page_row_add(ui.ctx, section, &d, &rows[key]) == VISE_OK;
        };

        if (!group("General", "Features")) return false;
        vise_gameui_settings_row_desc_v1 d{};
        d.kind = VISE_SETTINGS_ROW_BOOL;
        d.label = "Enabled";
        d.int_value = int32_t(value(enabled));
        d.int_default = 1;
        if (!add(enabled, d)) return false;

        static const char* const choices[] = {"Normal", "Strong"};
        d = {};
        d.kind = VISE_SETTINGS_ROW_LIST;
        d.label = "Mode";
        d.options = choices;
        d.option_count = 2;
        d.int_value = int32_t(value(mode));
        d.int_default = 0;
        if (!add(mode, d) || !group("Tuning", "Response")) return false;

        d = {};
        d.kind = VISE_SETTINGS_ROW_FLOAT;
        d.label = "Strength (%)";
        d.help = "Sets response strength as a percentage.";
        d.float_value = float(value(strength) * 100.0);
        d.float_default = 50;
        d.float_min = 0;
        d.float_max = 100;
        d.float_step = 1;
        if (!add(strength, d)) return false;

        d = {};
        d.kind = VISE_SETTINGS_ROW_INT;
        d.label = "Delay (ms)";
        d.int_value = int32_t(value(delay));
        d.int_default = 100;
        d.int_min = 0;
        d.int_max = 500;
        d.int_step = 10;
        return add(delay, d);
    }

    static int32_t VISE_CALL selected(void* user, vise_handle_t)
    {
        auto& m = *static_cast<Menu*>(user);
        std::unique_lock lock(m.mutex);
        if (m.opening || m.collecting || m.cleanup) return 1;
        // A registered callback does not tell us whether the screen appeared.
        const bool reuse = m.page != 0;
        if (!reuse && !m.build()) {
            m.release();
            return 1;
        }
        m.opening = true;
        if (!reuse && supports_close(m.ui)) {
            const auto id = m.page;
            lock.unlock();
            auto rc = m.ui.on_settings_page_closed(m.ui.ctx, id, closed, &m);
            lock.lock();
            m.watching = rc == VISE_OK;
            if (m.watching) m.last_watched = id;
        }
        m.clock_sample.reset();
        m.missing_clock = 0;
        const auto id = m.page;
        lock.unlock(); // Opening can synchronously route UI events.
        auto rc = m.ui.settings_page_open(m.ui.ctx, id);
        lock.lock();
        m.opening = false;
        if (rc != VISE_OK && !reuse && m.page == id) m.release();
        return 1;
    }

    static void VISE_CALL closed(void* user, uint32_t id);
    void collect();
    void release();
    bool resumed(const vise::Host& host);
    Edits tick(const vise::Host& host, double dt);
};
```

Validate snapshots **before** filling the descriptor. Reject non-finite numbers, clamp
ranges, and align integer values to the step relative to the minimum. ViSE snaps integer
rows to the nearest step. Store a float's initial value after conversion to `float` so
a round trip through the widget does not invent an edit. `int_default` and `float_default`
drive [Restore Default and Restore All](pause-settings.md#defaults-restore-default--restore-all).
They stay at the factory value even after a save.

For larger menus, iterate a table of descriptors grouped by tab and section. Add a new
tab when the tab changes, and a new section when either changes. Store each returned
row ID alongside its key. A list accepts 1–128 labels. An action row reports a press
count, so process it as a command separately from saved values.

## 3. Read once and release

ViSE clears the active page before calling `closed`. The callback runs synchronously
on the UI path, outside ViSE's settings lock. Guard your own shared data, check the page
ID and keep the work short. Do not call gameplay natives, serialize JSON or write files
here. Calling `settings_page_destroy` from the callback is supported.

```cpp
void VISE_CALL Menu::closed(void* user, uint32_t id)
{
    auto& m = *static_cast<Menu*>(user);
    std::lock_guard lock(m.mutex);
    if (m.watching && id == m.page && !m.collecting && !m.cleanup)
        m.collect();
}

void Menu::collect()
{
    collecting = true;
    for (size_t i = 0; i < count; ++i) {
        if (!rows[i]) continue;
        int32_t iv = 0, changed = 0;
        float fv = 0;
        if (ui.settings_page_row_poll(ui.ctx, rows[i], &iv, &fv, &changed) != VISE_OK) {
            retry = 1.0;
            return;
        }
        const double actual = i == strength ? double(fv) : double(iv);
        if (actual != initial[i] && std::isfinite(actual))
            pending[i] = i == strength ? actual / 100.0 : actual;
        rows[i] = 0; // A retry skips this successful read.
    }
    collecting = false;
    release();
}

void Menu::release()
{
    if (!page) return;
    if (ui.settings_page_destroy(ui.ctx, page) != VISE_OK) {
        cleanup = true;
        retry = 1.0;
        return;
    }
    page = 0;
    rows = {};
    watching = collecting = cleanup = false;
    clock_sample.reset();
    missing_clock = 0;
    retry = 0;
}
```

`settings_page_row_poll` consumes the changed flag. Compare the returned backing value
with the initial snapshot even if the flag is clear. A player can also change a row
and then undo it. Preserve a pending value from an earlier visit when a reopened row
is untouched. Destroy even an unchanged page.

- **Build or open failed.** Release a new, partially built page. Keep a reused legacy
  page on an open failure because it may still contain unread edits.
- **Request accepted but the screen never appeared.** An open request can return
  `VISE_OK` before the game builds the tabs. A page that never activates has no
  close event. On the next selection, reuse the page, its rows and the existing
  callback registration. Only `opening` guards against reentry during the call.
  An immediate false result from `settings_page_is_open` can mean the request is
  still pending, so do not destroy the page based on that result alone.
- **Read failed.** Keep the page and the cursor represented by the remaining nonzero
  IDs. Retry just those rows. Block reopening and batch delivery during collection.
- **Destroy failed.** Keep the handle and retry cleanup independently. Do not poll
  again. Successful destruction removes the registration. Retain the pending batch.
  For permanent errors such as a stale ID, log the status and reconcile ownership
  instead of retrying indefinitely. The example uses a one-second retry for transient errors.

## 4. Support older hosts without idle polling

Use the callback only after registration returns `VISE_OK`. Otherwise keep the original
page until gameplay resumes, including across repeat visits. A full visit can occur
between two script ticks, so the fallback cannot require observing an open page first.
Check for a closed page and an advancing game timer. If the timer is unavailable,
three consecutive closed samples are a heuristic that can release early. Adjust this
policy for your host. Older hosts cannot guarantee immediate release while paused.

```cpp
bool Menu::resumed(const vise::Host& host)
{
    int32_t open = 0;
    if (ui.settings_page_is_open(ui.ctx, page, &open) != VISE_OK || open) {
        clock_sample.reset();
        missing_clock = 0;
        return false;
    }
    vise_native_ctx_v1 timer{};
    timer.size = sizeof(timer);
    if (host.invoke_native(vise::natives::MISC::GET_GAME_TIMER, &timer) != VISE_OK ||
        !timer.return_count) {
        clock_sample.reset();
        return ++missing_clock >= 3;
    }
    missing_clock = 0;
    const auto now = uint32_t(timer.returns[0]);
    if (!clock_sample) clock_sample = now;
    return *clock_sample != now;
}

Menu::Edits Menu::tick(const vise::Host& host, double dt)
{
    std::lock_guard lock(mutex);
    if (opening) return {};
    if (cleanup || collecting) {
        retry -= dt;
        if (retry <= 0) {
            if (cleanup) release();
            else collect();
        }
    } else if (page && !watching && resumed(host)) {
        collect();
    }
    if (collecting) return {};
    Edits batch{};
    batch.swap(pending);
    for (size_t i = 0; i < count; ++i)
        if (batch[i]) current[i] = *batch[i];
    return batch;
}
```

Register a tick with `api.register_tick(on_tick, &menu, &tick_handle)`. In
`void VISE_CALL on_tick(void* user, double dt_seconds)`, recover the menu with
`auto& menu = *static_cast<Menu*>(user)` and use the `vise::Host` saved at initialization.
Call `auto batch = menu.tick(api, dt_seconds)`. Skip an empty batch. The normal
callback path never queries the timer or page visibility. The menu's `current` is a
cache for reopening, separate from the gameplay configuration. The swap makes the new
values visible before the lock is released. Subsequent visits can already produce
newer edits while the script thread delivers the previous batch.

## 5. Apply and persist on the script thread

**Native-only plugin.** Merge each present key into your existing live settings.
Validate again at the boundary, compare against the live values and run existing
change handlers once per batch. Schedule one save if anything changed. Keep a dirty
flag until the write succeeds and retry with a delay. A failed save needs no further
UI reads. Use your existing storage location and schema so upgrades preserve user
preferences.

**C++ plugin with Luau gameplay.** Keep one owner of saved settings. The following
example makes Luau the owner. Use your own event prefix to avoid collisions. The
[host event bus](../abi.md) uses UTF-8 JSON. This example uses numbers for all four
values, including 0 and 1 for the switch.

| Event | Sender | Payload and handling |
|---|---|---|
| `my_mod:edit` | C++ | `{}` asks for a full snapshot on startup or after reload |
| `my_mod:state` | Luau | `{"enabled":1,"mode":0,"strength":0.5,"delay":100}` initializes or refreshes the menu cache |
| `my_mod:edit` | C++ | `{"mode":1,"strength":0.75}` updates only the keys present |

1. Subscribe with `api.subscribe_event("my_mod:state", receive, &menu, &subscription)`.
   In `receive(void* user, vise_str_view_t name, vise_str_view_t payload)`, parse the
   borrowed bytes using `payload.data` and `payload.len` during the call. Use a JSON
   parser, reject invalid fields and validate all four keys before replacing `current`
   under the mutex. Keep newer `pending` values. Never retain the borrowed pointer.
2. On the script tick, call `api.emit_event("my_mod:edit", "{}")` until a snapshot arrives, with a delay between
   attempts. When the menu returns edits, serialize only present keys using your
   JSON encoder. Preserve zeros. Limit each message to `VISE_EVENT_MAX_PAYLOAD_BYTES`
   (32,768 bytes). Split larger batches by key and track delivery separately.
3. Release the mutex before calling `emit_event`. A listener can send a snapshot back
   synchronously on the same thread. If emission fails, merge unsent values back only
   where a newer edit has not arrived. Retry on a later tick with backoff.

```cpp
// Pass the JSON encoding of this batch and a checked host with the events capability.
vise_status_t send_edits(const vise_host_api_v1& host, Menu& menu,
                         const Menu::Edits& batch, std::string_view json)
{
    constexpr char name[] = "my_mod:edit";
    const auto rc = json.empty() || json.size() > VISE_EVENT_MAX_PAYLOAD_BYTES
        ? VISE_ERR_INVALID_ARG
        : host.emit_event(host.ctx, {name, sizeof(name) - 1},
                          {json.data(), json.size()}, VISE_EVENT_EMIT_NONE);
    if (rc != VISE_OK) {
        std::lock_guard lock(menu.mutex);
        for (size_t i = 0; i < Menu::count; ++i)
            if (!menu.pending[i]) menu.pending[i] = batch[i];
    }
    return rc;
}
```

Treat a serialization failure the same way. `VISE_OK` means ViSE accepted the event.
It does not confirm that a listener was loaded or a disk write succeeded. If delivery
must survive script reloads, retain the batch until a matching acknowledgement arrives.
Use a sequence number and deduplicate retries at the receiver. Make save retries the
responsibility of the component that owns storage.

### Luau receiver and storage submission

This example uses [`vise.storage`](../luau-cookbook.md) for a new mod. If your mod
already persists settings, use its loader and save routine instead. Read the resulting
`live` table from gameplay code. Apply native side effects only inside `vise.on_tick`.

**A successful `vise.storage.set` updates the in-memory store.** For disk-backed
storage, a [background writer](../../plugins/luau/src/storage.cpp) saves the data
later. The example retries only when `set` returns false. If a later disk write
fails, the writer waits for another change or a host flush before retrying.
Luau receives no completion result, and reading the key back only checks memory.
If you need to confirm a save before acknowledging it, use a persistence API that
reports write completion and retain the edits until it succeeds.

```luau
local live = { enabled = 1, mode = 0, strength = 0.5, delay = 100 }
local function valid(k, v)
    if type(v) ~= "number" then return false end
    if k == "enabled" or k == "mode" then return v == 0 or v == 1 end
    if k == "strength" then return v >= 0 and v <= 1 end
    return k == "delay" and v >= 0 and v <= 500 and v % 10 == 0
end

local saved = vise.storage.get("settings")
if type(saved) == "table" then
    for k, v in pairs(saved) do
        if valid(k, v) then live[k] = v end
    end
end

local needsSubmission, retry = false, 0
local function publish()
    vise.events.emit("my_mod:state", live)
end

vise.events.on("my_mod:edit", function(edits)
    if type(edits) ~= "table" then return end
    for k, v in pairs(edits) do
        if valid(k, v) and live[k] ~= v then
            live[k] = v
            needsSubmission = true
        end
    end
    publish() -- Also answers an empty snapshot request.
end)

vise.on_tick(function(dt)
    -- Gameplay can read live.enabled == 1, live.mode, live.strength and live.delay here.
    if not needsSubmission then return end
    retry = retry - dt
    if retry > 0 then return end
    needsSubmission = not vise.storage.set("settings", live)
    retry = needsSubmission and 1 or 0
end)
publish()
```

Publish a fresh snapshot after changes from other interfaces too. For example, if
your mod also has an overlay, both interfaces should use the same validated settings
and save path. A stale snapshot must never overwrite edits still waiting to be sent.

## 6. Shut down safely

The example tracks one page at a time. If several pages share a context, unregister
each remaining callback that uses it before freeing the context. Before unloading,
unregister every remaining callback for the plugin. Each call waits for all in-flight
page-close callbacks, but other registered pages can still trigger new calls.

1. Stop accepting selections and stop the tick that delivers edits. Unregister the
   pause entry and event subscription if still registered. Keep the menu object alive.
2. Keep the last successfully registered ID even after `release()` clears `page`
   and `watching`. A callback may have destroyed its page and unlocked the mutex
   while still returning through plugin code. Copy `last_watched` under the mutex,
   then unregister outside the mutex and outside the callback. ViSE waits for
   in-flight callbacks even when the page is already gone (`VISE_ERR_NOT_FOUND`).
3. After the callback drains, recheck the page under the mutex. It may already have
   been destroyed. Release any remaining page and check the result. Keep the context
   alive until callbacks have finished. Explicit destruction and shutdown do not
   synthesize a final close notification. Save changes during normal ticks.

After stopping the entry, tick and subscription, use this pattern for the remaining
page. A close racing with unregistration may have already destroyed it. Check the
result before freeing plugin state. Log and resolve any remaining cleanup failure.

```cpp
bool stop_menu(Menu& menu)
{
    uint32_t watched = 0;
    {
        std::lock_guard lock(menu.mutex);
        watched = menu.last_watched;
    }
    if (watched) {
        const auto rc = menu.ui.on_settings_page_closed(menu.ui.ctx, watched, nullptr, nullptr);
        if (rc != VISE_OK && rc != VISE_ERR_NOT_FOUND) return false;
    }
    std::lock_guard lock(menu.mutex);
    menu.last_watched = 0;
    menu.watching = false;
    menu.release();
    return menu.page == 0;
}
```

## 7. Verify the lifecycle

Log a page ID and allocated row count on open, whether registration succeeded, each
completed read pass and its successful row count, changed keys and values, and the
results of destruction, delivery and saving. Include API status codes on failure.
Rate-limit repeated errors and avoid idle logs. A successful destroy confirms release
of that page. It does not measure free slots across all plugins.

| Test | Expected result |
|---|---|
| Start with saved values and never open the menu | Gameplay uses those values. No page allocation or reads |
| Pause and visit another mod | No row reads or game timer calls by your menu |
| Edit several tabs, then back out without unpausing | One successful read per row, one destroy, no gameplay calls in the callback |
| Open a second mod immediately | It can allocate the slots just released |
| Reopen the first mod twice while paused | Pending edits are visible. The final value for each key wins |
| Leave everything unchanged or undo an edit | The page is released. No unnecessary save |
| Restore defaults, resume, then restart | Factory defaults survive the restart |
| Simulate a missing close slot or registration error | Reuse the page while paused. Collect once after resume |
| Accept an open request but skip activation, then select again | Two open attempts, one allocation and one registration. Closing the successful visit releases the page once |
| Fail a row read, then fail destruction | Completed reads stay cached. Cleanup retries without replaying edits |
| Reject an event or storage submission, then change the same setting | The retry submits the newer value |
| Fail a background write after Luau accepts an update | The session retains the new value. Disk persistence is unconfirmed |
| Stop the plugin after a callback destroys its page but before it returns | Shutdown waits for the callback, then accepts the missing page |
| Unload during a visit | No callback reaches freed state, no lock wait cycle, no retained page |
