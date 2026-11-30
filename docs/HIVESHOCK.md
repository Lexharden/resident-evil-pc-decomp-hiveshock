# HiveShock bridge (live-stream effects)

Port-added, no original address. [HiveShock](https://github.com/Lexharden/HiveShock-Avalonia)
turns TikTok gifts and Twitch chat into game effects; this bridge lets it drive
the port. Its profile lives in the HiveShock repo as
`config/profiles/resident-evil-1/` (`profile.json`, `effects.json`, `gifts.json`).

The bridge is **off by default**: with `[HiveShock] Enabled=0` nothing listens
and the game is the original. Turn it on in **OPTIONS > HIVESHOCK** (title menu
or in game) or in `config.ini`.

## Protocol ("json-line", as HiveShock's other game profiles)

| Direction | Where | What |
|---|---|---|
| HiveShock → game | `Port` (43000), `127.0.0.1` or every interface with `AllowLan=1` | one TCP connection per command, one line: `{"action":"heal","value":40,"user":"viewer"}\n` |
| game → HiveShock | `127.0.0.1:EventPort` (43002), one long-lived connection | one line per event (below) |

Recognised command keys: `action` (required), `user`, `value`, `seconds` /
`duration`, `count`. Other keys and nested values are skipped. Viewer names are
reduced to `A-Z 0-9 _ - . !` and space, 16 characters, so the 8x8 font can draw
them.

Events: `player_death` (`character`), `room_change` (`stage` 1-indexed,
`room`), `save_deleted`, `game_restart`. HiveShock counts deaths from
`player_death` and resets its counter on `save_deleted`.

## When an effect runs

Commands are queued (32 at most) and applied one at a time, 12 frames apart,
only while the player is in control: the original's own "may open the
inventory" test (`g_message_flags` 0x100 and 0x40) plus no menu byte, fade,
door, room transition, camera lock (cutscene), FMV, death, hit in progress,
grab, debug menu or attract demo. Anything sent during those waits.

## Effects (phase 1)

| action | Effect | Original path it reuses |
|---|---|---|
| `heal` (`value` 40) / `heal_full` | health up to `maxHealth`; full also cures poison | — |
| `damage` (`value` 20) | hit reaction; death animation below zero | the spiders' spit hit, `EffectSystem.cpp` |
| `danger` | health down to a sixth of the maximum | — |
| `kill` | instant death (needs `LethalEffects`) | same hit path |
| `poison` | poison, never below 1 | Adder: `healthStatusFlags \|= 0x02`, timer +0x174 = 150 |
| `poison_lethal` | fast drain that can kill, until the next door (needs `LethalEffects`, else plain poison) | bit 0x40, cleared by room init |
| `cure` | clears both poisons | — |
| `shake` (`seconds` 5) | screen shake, 3x the original amplitude | msf2 bit 1 (boulder tunnels) |
| `message` (`value` = index) | predefined banner: 0 BEHIND YOU!, 1 ITCHY. TASTY., 2 JILL SANDWICH, 3 STOP WASTING AMMO!, 4 SAVE YOUR GAME!, 5 RUN!, 6 IT'S A TRAP!, 7 GOOD LUCK!, 8 DON'T OPEN THAT DOOR!, 9 WHAT IS IT? | — |
| `restart` | back to the title, unsaved progress lost | `g_resetGameFlag` (F9 soft reset) |
| `delete_save` | every `savedat<N>.dat` renamed to `.bak` (needs `DeleteSave`) | — |
| `test` | a bubble (OPTIONS > SEND TEST) | — |

Every effect shows a bubble over the player with the viewer's name; banners
(`message`, `delete_save`) sit at the top of the screen. The head is projected
with the effect system's pipe (`g_RoomCameraData` + `ProjectEffectSprite`).

## Code

- `src/game/hiveshock/HiveShockBridge.cpp` — listener, JSON reader, queue, event sender.
- `src/game/hiveshock/HiveShockEffects.cpp` — the gate, the effects, the events.
- `src/game/hiveshock/HiveShockBubbles.cpp` — bubbles and banners.
- `src/platform/{win32,linux}/net.cpp` — the non-blocking `plat_net_*` sockets.
- Hooks: `main_loop` (`hiveshock_poll`, `hiveshock_scale_shake`), `game_loop`
  (`hiveshock_apply_frame` after the debug menu, `hiveshock_draw_frame` after
  `DrawRoomSpr`), `GameOptions.cpp` (the page), `ConfigFile.cpp` (`[HiveShock]`).

## Testing by hand

```
python3 tools/hiveshock_send.py damage 20 fulano     # one effect, as HiveShock sends it
python3 tools/hiveshock_send.py message 2 fulano     # banner 2 (JILL SANDWICH)
python3 tools/hiveshock_send.py --listen             # print the game's events (HiveShock closed)
```

## Planned

Phase 2 player/inventory effects (ammo, weapons, items, inverted controls,
invincibility, scare sounds); phase 3 bubbles over enemies and in-room spawns;
phase 4 next-door ambushes of any enemy type; phase 6 Tyrant, revive, teleport.
