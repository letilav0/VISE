# Story Flow and model-change save protection

In VISE Menu, open **World & Time > Mission Replay / Stage Launcher**. Use **Active Story Nodes** to inspect currently active story flow nodes and optionally complete/pass a waiting content node, or search all 266 flow nodes / browse Chapters 1–5 by category. The 220 named nodes use the titles from [ViceHook v0.9.1](https://github.com/0x000NULL/vicehook/blob/v0.9.1/menu/storylist.h). The other 46 are shown by hash. All 266 IDs were matched against the node table in the Xbox Series 1.0.2.1 story graph, extracted from `pack/story000/story000.rpf/98b264c880a63667.rpf/a47ff4c987bc8103.zmt`. The decoded asset SHA-256 is `3444ab4f66c5535ad73f7ec1073d9f4f48bb85845b0c81564f0487907d091156`.

**Run Story Flow** asks the game's story controller to advance the current story to the selected node. Use a separate save slot to keep your current progress. The controller may launch a mission on its own or leave it available through a story prompt. **Active Story Nodes** lists every node hash currently active in `FlowContext + 0x18` (active nodes dictionary) and exposes **Skip / Pass Active Node** (with a 2-press 3-second confirmation) to deliver content result code `0` (completed) on the 1.0.2.1 story thread while the runner is ticking. The 105 script records, stage hashes, start warps and test tiers are available in **Script Stage Catalog**. Direct stage jumps require the game's managed launch descriptor. See [the 1.0.2.1 stage tables](re-deep/stage-tables-1.0.2.1.md) and [launch research](re-deep/script-engine-and-mission-starts-1.0.2.1.md).

## Keep Chapter 3 side tasks working

Story Flow jumps and **Skip / Pass Active Node** can bypass the setup a mission normally runs. Skipping **Meet the Heders** can leave the BuckMe payee list empty for **Send money to Lorena** and prevent the **Halifax** quest from activating. If you already skipped it, load a save from before the mission and play it through. [Issue #301](https://github.com/letilav0/VISE/issues/301)

If the car gets stuck while reversing out of the moving truck on PC, try either workaround during the mission.

- **Pump LT.** Hold LT until the engine reaches full revs, release it until the engine returns to idle, and repeat. The reporter got the car out after about four cycles.
- **Detach the car.** With VISE's Luau plugin enabled, save the linked issue's script as `scripts/trailer_escape.luau` before starting the runner. While seated in the stuck car, press F8 to detach it from the trailer, unfreeze it, and move it about five meters backward. Press F8 again if needed, then continue the mission.

## Scripting

Scripts can use these functions.

- `vise.story.list_missions()` reads node hashes, optional titles and content IDs, chapters, categories, and self-start indicators.
- `vise.story.run_flow(hash_or_name)` queues a jump during a tick. Use the node hash for titles or IDs that match several nodes.
- `vise.story.flow_status()` polls the latest request. A successful queue returns before the game processes the jump.
- `vise.story.is_mission_active()` queries the game mission flag and any in-progress VISE flow jump.

## Built-in Story Flow natives (1.0.2.1)

| Native | Hash | Signature | Behavior |
|---|---|---|---|
| `VISE::_FLOW_RUN` | `0x5649534553544F01` | `u32->b` | Queues a flow jump to a cataloged 1.0.2.1 story node. |
| `VISE::_IS_MISSION_ACTIVE` | `0x5649534553544F02` | `->b` | Reads the 1.0.2.1 mission flag and any in-progress VISE flow jump. |
| `VISE::_FLOW_STATUS` | `0x5649534553544F03` | `->u32,i32` | Returns the latest request node hash and `FlowStatus` enum value. |
| `VISE::_STORY_SAVE_WRITE_COUNT` | `0x5649534553544F04` | `->u64` | Returns the observed story save submission counter. |
| `VISE::_FLOW_IS_RUNNING` | `0x5649534553544F05` | `->b` | Returns whether the story flow runner is currently running/ticking (auto-refreshes cached snapshot on the story thread). |
| `VISE::_FLOW_ACTIVE_COUNT` | `0x5649534553544F06` | `->u32` | Returns the number of cached active story nodes sampled from `FlowContext + 0x18` (auto-refreshes on the story thread). |
| `VISE::_FLOW_ACTIVE_NODE` | `0x5649534553544F07` | `u32->u32` | Returns the active story node hash at `index` from the cached snapshot (`0` if out of range). |
| `VISE::_FLOW_REFRESH` | `0x5649534553544F08` | `->b` | Requests an immediate active-node and running-state snapshot refresh on the next story thread visit. |
| `VISE::_FLOW_PASS_NODE` | `0x5649534553544F09` | `u32,i32->b` | Queues delivering content result `code` (`0..4`, `0` = completed) to an active waiting content node via the 1.0.2.1 binder -> executor -> `17CA1D94:T4883` behaviour -> `0x14823C` result handler. |
| `VISE::_FLOW_POST_NODE` | `0x5649534553544F0D` | `u32,u32,u32->b,i32` | Queues one node event (`node`, output `port`, `kind`) for the runner's `PostNodeEvent` (`08D17348` + `0x6E49F6`). The second return is a `PostNodeResult`: `0` queued, `1` node not active, `2` busy, `3` save in progress, `4` runner paused, `5` runner not read yet. |

C++ plugins can use the typed wrappers (`vise::story::is_flow_running`, `active_node_count`, `active_node_at`, `active_nodes`, `refresh_flow`, `pass_node`, `post_node`, `run_flow`, `flow_status`, `is_mission_active`) in [the C++ SDK header](../sdk/include/vise_story.hpp). Flow jumps require the 1.0.2.1 story VM, a ready controller, free roam and a 30-second cooldown after mission teardown. Passing a content node requires the 1.0.2.1 story VM, a ticking runner (not mid-mission), no save in progress, an active `17CA1D94:T4883` content node waiting with a subscribed `Deferred`, and a valid result code (`0..maxCode` for that content node type).

Posting a node event has the same mission, save, controller, runner and active-node checks. It works on any active node, because it does not need a waiting content result. It only moves the flow on and stores no mission result, so use a pass to complete a mission. Port `0` names no output, so the node leaves and no other node is told ([checked in game](re-deep/script-engine-and-mission-starts-1.0.2.1.md#8-story-node-events)). ViceHook plugins send the same event with `post NODE PORT [KIND]` through [`flowRun`](compat-layer.md#story-flow-and-mission-replay-through-flowrun). A refusal that is already known comes back with the call. The story thread repeats every check before it posts, so a queued event can still end as `blocked` in `VISE::_FLOW_STATUS`, with the reason in the VISE log.

The 1.0.2.1 story controller, active-node dictionary, binder/executor, content result handler, and `PostNodeEvent` layouts are based on ViceHook `src/flow.cpp` research (MIT). Source license is included in [the ViceHook MIT notice](licenses/vicehook.txt).

**Save Protection** is on by default and persists across sessions. When Model Changer puts you in an NPC ped, the banner stays on screen until you return to your original protagonist. Choose **Restore Original Protagonist** from the Wardrobe & Model Changer hub before using the pause-menu save. With protection enabled, the menu refuses a new model swap during a detected save and updates the banner if VISE observes a story save submission during the disguise. The storage monitor observes submissions after the game captures the save data. An autosave can still capture the disguise, so restore your protagonist when you are ready to save.
