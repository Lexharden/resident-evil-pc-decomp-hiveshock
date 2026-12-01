// HiveShockInternal.h - shared between the HiveShock bridge's translation
// units (port-added, no original address). Game code uses HiveShock.h.
#pragma once

#include "HiveShock.h"

// ---------------------------------------------------------------------------
// Commands (HiveShockBridge.cpp)
// ---------------------------------------------------------------------------
#define HS_ACTION_LEN 32
#define HS_USER_LEN   17        // 16 visible characters + NUL

struct HsCommand {
    char action[HS_ACTION_LEN];  // lower-case effect id
    char user[HS_USER_LEN];      // sanitised viewer name, upper case; "" = none
    int  value;                  // "value", when present
    int  hasValue;
    int  seconds;                // "seconds" / "duration", 0 = effect default
    int  count;                  // "count", 0 = effect default
};

// Oldest queued command, without removing it. 0 when the queue is empty.
int  hs_queue_peek(HsCommand* out);
void hs_queue_drop(void);
void hs_queue_push(const HsCommand* cmd);

// Queue one event line for HiveShock. `json` is a complete JSON object
// without the trailing newline.
void hs_event_send(const char* json);

// ---------------------------------------------------------------------------
// Viewer-sent enemies (HiveShockSpawn.cpp)
// ---------------------------------------------------------------------------
enum {
    HS_KIND_ZOMBIE = 0, HS_KIND_DOG, HS_KIND_SPIDER, HS_KIND_CROW,
    HS_KIND_HUNTER, HS_KIND_WASP, HS_KIND_CHIMERA, HS_KIND_BLACK_TIGER,
    HS_KIND_TYRANT, HS_KIND_COUNT
};
// elite: more health (the kind's multiplier) and a red name. Returns how many
// fitted in the waiting list.
int  hs_spawn_request(int kind, int elite, const char* user, int count);
void hs_spawn_place_ambushers(void);
void hs_spawn_update(int playerReady);
void hs_spawn_clear(void);
void hs_spawn_draw(void);

// ---------------------------------------------------------------------------
// Inventory, weapon, controls, scares (HiveShockPlayer.cpp)
// ---------------------------------------------------------------------------
// 1 = used up, 0 = keep it queued, -1 = not one of these effects.
int  hs_player_effect(const HsCommand* cmd);
void hs_player_update(void);
void hs_player_guard(void);
int  hs_player_invincible(void);
void hs_player_idle_tick(void);
void hs_player_reset(void);
void hs_player_draw(void);

// ---------------------------------------------------------------------------
// Executioner scoreboard (HiveShockScore.cpp)
// ---------------------------------------------------------------------------
void hs_score_frame(void);
// The last thing that hurt the player; user "" = not a viewer.
void hs_score_hit(const char* user, const char* with);
void hs_score_poisoned(const char* user);
void hs_score_show(void);
// On the player's death: announces and counts a viewer's kill. Returns the
// killer ("" = the game) and, in *with, what was used.
const char* hs_score_death(const char** with);
// The viewer behind the enemy in `slot` (HiveShockSpawn.cpp). 0 = none.
int  hs_spawn_owner(int slot, const char** user, const char** kind);

// ---------------------------------------------------------------------------
// Bubbles (HiveShockBubbles.cpp)
// ---------------------------------------------------------------------------
// PrintText8x8 colour bytes (high nibble brightness, low nibble tint).
#define HS_COL_WHITE   0x00
#define HS_COL_GREEN   0x01
#define HS_COL_RED     0x02
#define HS_COL_GREY    0x03
#define HS_COL_YELLOW  0x04

// A banner at the top of the screen. The player's own effects get no text.
// `user` may be NULL or "" (then only `text` is shown).
void hs_bubble_add(const char* user, const char* text, unsigned char colour, int frames);
void hs_bubbles_clear(void);
void hs_bubbles_draw(void);
// A viewer's name in a bubble whose tail points down at (x, bottom).
void hs_label_draw(int x, int bottom, const char* user, unsigned char colour);
// Darkens the whole screen (alpha 0..255).
void hs_screen_dim(int alpha);
