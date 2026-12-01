// HiveShock.h - live-stream effects bridge (port-added, no original address).
//
// HiveShock (a separate desktop / phone app) turns TikTok gifts and Twitch
// chat into game effects. It talks to the game over two TCP links, the same
// "json-line" protocol its other game profiles use:
//
//   HiveShock -> game   127.0.0.1:<Port> (43000), or any interface with
//                       AllowLan=1. One connection per command, one JSON line:
//                       {"action":"heal","value":40,"user":"viewer"}\n
//   game -> HiveShock   127.0.0.1:<EventPort> (43002), one long-lived
//                       connection, one JSON line per event:
//                       {"event":"player_death","character":"CHRIS"}\n
//
// The network side is polled once per frame from main_loop and never blocks.
// Commands are queued and only applied while the player is in control
// (hiveshock_apply_frame, from game_loop); anything that arrives during a menu,
// a cutscene, a door or a fade waits its turn. Effects on the
// player show no text; predefined messages, delete_save and the test show a
// banner at the top of the screen.
//
// The whole bridge is OFF unless config.ini [HiveShock] Enabled=1 (or the
// OPTIONS > HIVESHOCK page turns it on): with it off, nothing listens and the
// game behaves exactly as the original. See docs/HIVESHOCK.md.
#pragma once

struct HiveShockSettings {
    int enabled;        // [HiveShock] Enabled      - the bridge itself (default 0)
    int allowLan;       // [HiveShock] AllowLan     - listen on every interface (default 0)
    int port;           // [HiveShock] Port         - commands in (default 43000)
    int eventPort;      // [HiveShock] EventPort    - events out to 127.0.0.1 (default 43002)
    int bubbles;        // [HiveShock] Bubbles      - text bubbles / banners (default 1)
    int enemySpawns;    // [HiveShock] EnemySpawns  - viewer-sent enemies (default 1)
    int lethal;         // [HiveShock] LethalEffects - kill / lethal poison (default 1)
    int deleteSave;     // [HiveShock] DeleteSave   - the delete_save effect (default 1)
};

extern HiveShockSettings g_hiveShock;

// Every frame, from main_loop, in every game state: (re)opens or closes the
// listener to match the settings, reads incoming commands, flushes events.
void hiveshock_poll(void);

// Every gameplay frame, from game_loop before the entities update: applies the
// next queued effect when the player can take it, and reports deaths.
void hiveshock_apply_frame(void);

// Every gameplay frame, from game_loop after the scene is queued: draws the
// bubbles and banners.
void hiveshock_draw_frame(void);

// main_loop, right after ApplyScreenShake: widens the shake while a
// viewer-sent shake runs (the original's own shake is +-1 pixel).
void hiveshock_scale_shake(void);

// game_loop, after update_entities and again before the death check: puts back
// what an invincible player lost.
void hiveshock_guard_frame(void);

// PlayerPad_Update: the raw pad word as the game should see it (inverted
// controls, forced walk, stun).
unsigned int hiveshock_filter_pad(unsigned int pad);

// DoorSystem, before the room's enemies are snapshotted: viewer-sent enemies
// leave with the room.
void hiveshock_room_leave(void);
// room_set, as it resets the enemy list ...
void hiveshock_room_loading(void);
// ... and after the init script, before the model loop: an ambush may add
// enemies to a room that has none.
void hiveshock_room_ambush(void);

// update_entities, around each enemy's own update: notes which enemy hurt the
// player, for the executioner scoreboard.
void hiveshock_enemy_before(void);
void hiveshock_enemy_after(int slot);
// OPTIONS > HIVESHOCK > RESET SCORE.
void hiveshock_score_reset(void);

// For the OPTIONS page.
enum {
    HIVESHOCK_STATUS_OFF = 0,       // Enabled=0
    HIVESHOCK_STATUS_ERROR,         // could not listen (port in use?)
    HIVESHOCK_STATUS_LISTENING,     // waiting for HiveShock
    HIVESHOCK_STATUS_ACTIVE,        // a command arrived in the last 30 seconds
};
int  hiveshock_status(void);
int  hiveshock_pending_count(void);
// Queues a harmless test effect (a bubble), as if HiveShock had sent it.
void hiveshock_queue_test(void);
