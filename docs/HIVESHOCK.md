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
`room`), `viewer_enemy_killed` (`user`, `enemy`), `save_deleted`, `game_restart`. HiveShock counts deaths from
`player_death` and resets its counter on `save_deleted`.

## When an effect runs

Commands are queued (32 at most) and applied one at a time, 12 frames apart,
only while the player is in control: the original's own "may open the
inventory" test (`g_message_flags` 0x100 and 0x40) plus no menu byte, fade,
door, room transition, camera lock (cutscene), FMV, death, hit in progress,
grab, debug menu or attract demo. Anything sent during those waits.

## Health, status and meta effects

| action | Effect | Original path it reuses |
|---|---|---|
| `heal` (`value` 40) / `heal_full` | health up to `maxHealth`; full also cures poison | — |
| `damage` (`value` 20) | hit reaction; death animation below zero | the spiders' spit hit, `EffectSystem.cpp` |
| `danger` | health down to a sixth of the maximum | — |
| `kill` | instant death (needs `LethalEffects`), ends invincibility; the plain collapse, no hit first | `player_state_01_control`'s death branch, `player_state_03` |
| `poison` | poison, never below 1 | Adder: `healthStatusFlags \|= 0x02`, timer +0x174 = 150 |
| `poison_lethal` | fast drain that can kill, until the next door (needs `LethalEffects`, else plain poison) | bit 0x40, cleared by room init |
| `cure` | clears both poisons | — |
| `shake` (`seconds` 5) | screen shake, 3x the original amplitude | msf2 bit 1 (boulder tunnels) |
| `message` (`value` = index) | predefined banner: 0 BEHIND YOU!, 1 ITCHY. TASTY., 2 JILL SANDWICH, 3 STOP WASTING AMMO!, 4 SAVE YOUR GAME!, 5 RUN!, 6 IT'S A TRAP!, 7 GOOD LUCK!, 8 DON'T OPEN THAT DOOR!, 9 WHAT IS IT? | — |
| `restart` | back to the title, unsaved progress lost | `g_resetGameFlag` (F9 soft reset) |
| `delete_save` | every `savedat<N>.dat` renamed to `.bak` (needs `DeleteSave`) | — |
| `test` | a banner (OPTIONS > SEND TEST) | — |

Effects on the player show no text: the game's own reaction is the feedback.
`message`, `delete_save` and `test` show a banner at the top of the screen with
the viewer's name. Bubbles over viewer-sent enemies come with phase 3.

## Viewer-sent enemies

Actions `spawn_zombie`, `spawn_dog`, `spawn_spider`, `spawn_crow`,
`spawn_hunter`, `spawn_wasp`, the elites `spawn_zombie_tank` (5x health),
`spawn_dog_elite` (3x), `spawn_hunter_elite` (2x), the bosses `spawn_chimera`,
`spawn_giant_spider` (Black Tiger), `spawn_tyrant` (the lab Tyrant, id 12,
released from its pod state after init) (`value` / `count` 1..5, needs
`EnemySpawns`) and `clear_enemies`. Elites and bosses have a red name. Each request joins a waiting list (16) and each enemy carries
the donor's name in a bubble while it is alive and in the camera's zone.

- **In room**: the room already holds that kind. The newcomer shares the loaded
  model; joints, anim objects, hit data and the zombie's shadow quads live in
  the bridge's own per-spawn buffer (`g_loadDataDestPointer` is redirected
  around the type's init). 8 per room visit. It is placed 2000-4000 units from
  the player with a clear walkable line to it.
- **Ambush**: while no suitable room is available the request waits (a banner
  says so). Zombies, dogs, hunters and the bosses can also be loaded into a room
  with **no** enemies (`hiveshock_room_ambush`, before room_set's model loop; 3
  zombies / dogs, 2 hunters / chimeras, 1 giant spider / Tyrant; not in Saturn
  mode). Such a room has not loaded that enemy's sound bank, so the
  ambushers there may be silent. Spiders, crows and wasps need a room that
  already has their kind.
- Viewer enemies are removed at the door **before** `BuildEnemySnap` (its walk
  assumes the first `g_enemy_count` slots), are flagged never-snapshot, and use
  death event 0xFF: they never reach a save or a room script.
- Not offered: Yawn (it takes 12 extra enemy slots and follows room paths),
  Plant 42 and Neptune (built into their rooms), the rooftop Tyrant (id 16: only
  the rocket launcher ends it, through the room script), and teleport (it can
  break the game's sequence or leave the player stuck).

## Executioner scoreboard

When the player dies to a viewer, a banner names them, what they used and their
total. The killer is whatever hurt the player last (10 s window): a viewer's
enemy, noted around each enemy's update in `update_entities` (one of the game's
own enemies takes the credit away), or the sender of `kill`, a killing
`damage`, or the deadly poison. The tally is kept in
`<save folder>/hiveshock_score.txt`; OPTIONS > HIVESHOCK > RESET SCORE clears
it, and `show_score` shows the top three. `player_death` carries `killer`
(empty when the game did it) and `with`. A damage path outside an enemy's
update (a spat projectile) is not attributed.

## Player effects

| action | Effect |
|---|---|
| `give_ammo` | ammo for the weapon in hand (a clip otherwise) |
| `give_spray` / `give_herb` / `give_serum` | into the inventory; full: used on the spot |
| `give_ink` / `give_magnum` / `give_rocket` | 3 ribbons / Colt Python with 6 / launcher with 1 shot |
| `invincible` (30 s) | health put back after each hit; scripted death animations are not covered |
| `infinite_ammo` (30 s) | the equipped weapon's count is restored every frame |
| `empty_clip`, `disarm`, `knife_only` | disarm / knife wait while aiming |
| `steal_item` | one random supply (ammo, ink, healing); never a weapon or key item |
| `shuffle_items` | reorders the inventory |
| `turn_around` | 180 degrees |
| `invert_controls` (20 s), `auto_walk` (5 s), `stun` (3 s) | rewrite the raw pad word; menus are untouched |
| `blackout` (15 s) | darkens the screen |
| `scare_sound` (`value` 0..15, none = random) | 0 z_unaruA, 1 z_unaruB, 2 z_osou, 3 z_kamu, 4 HU_att, 5 glass, 6 kickdoor, 7 walldown, 8 brk_stn, 9 cer_cryA, 10 cer_unar, 11 TY_foot, 12 FL_att, 13 key_door, 14 destroy, 15 window (glass, then a dog) |
| `fake_death` | black screen, "YOU DIED", then back |

Timed effects stack up to 90 s and end on death.

## Code

- `src/game/hiveshock/HiveShockBridge.cpp` - listener, JSON reader, queue, event sender.
- `src/game/hiveshock/HiveShockEffects.cpp` - the gate, health / status / meta effects, events.
- `src/game/hiveshock/HiveShockPlayer.cpp` - inventory, weapon, controls, scares.
- `src/game/hiveshock/HiveShockScore.cpp` - the executioner scoreboard.
- `src/game/hiveshock/HiveShockSpawn.cpp` - viewer enemies, ambush, name bubbles.
- `src/game/hiveshock/HiveShockBubbles.cpp` - boxes and banners.
- `src/platform/{win32,linux}/net.cpp` - the non-blocking `plat_net_*` sockets.
- Hooks: `main_loop` (`hiveshock_poll`, `hiveshock_scale_shake`), `game_loop`
  (`hiveshock_apply_frame`, `hiveshock_guard_frame` twice,
  `hiveshock_draw_frame`), `PlayerPad_Update` (`hiveshock_filter_pad`),
  `BuildEnemySnap` (`hiveshock_room_leave`), `room_set` (`hiveshock_room_loading`,
  `hiveshock_room_ambush`), `GameOptions.cpp`, `ConfigFile.cpp`.

## Testing by hand

```
python3 tools/hiveshock_send.py damage 20 fulano     # one effect, as HiveShock sends it
python3 tools/hiveshock_send.py message 2 fulano     # banner 2 (JILL SANDWICH)
python3 tools/hiveshock_send.py --listen             # print the game's events (HiveShock closed)
```
