# Pause menu rows (GTA VI Xbox Series 1.0.2.1)

## In-game verification

| Date | Finding | How checked |
| :--- | :--- | :--- |
| 2026-12-18 | Native Quit and Save and Quit rows appear in the pause list and support controller navigation. | Seen on screen in offline single-player; controller A selected the rows. |
| 2026-12-18 | Quit closes the game; Save and Quit verifies a save before closing. | Seen on screen and save persistence verified by the tester. |
| 2026-12-18 | Stock Quit and Game icon textures render on the native rows. | Seen on screen with the default icon configuration. |
| 2026-12-18 | The icon widget uses texture set `0xF12C8D5E71C5119B`; normal/focus hashes are read at `+0x190` on vtable RVA `0x619DBA0`. | Read from memory during native icon investigation; rendered results confirmed on screen. |

The other stock icon choices and non-Windows builds were not separately verified in-game.
