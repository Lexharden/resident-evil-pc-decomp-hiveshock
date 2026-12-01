// HiveShockEffects.cpp - the game half of the HiveShock bridge: when a queued
// command may run, what each effect does, and the events reported back.
// Port-added, no original address. See HiveShock.h and docs/HIVESHOCK.md.
//
// Every effect reuses a path the original already has, so the game reacts to
// it the way it reacts to the real thing:
//   damage    the hit the spiders' venom spit applies (EffectSystem.cpp,
//             FUN effect-vs-player): health down, hit animation, death
//             animation when it goes below zero
//   poison    the Adder / spider poison: healthStatusFlags bit 0x02 and the
//             150-frame timer at +0x174 (player_state_01_control drains it,
//             never below 1)
//   lethal    healthStatusFlags bit 0x40, the fast drain that is allowed to
//             kill and that room init clears (RoomInit.cpp `&= 0xbf`): it
//             lasts until the next door
//   shake     msf2 bit 1, the boulder tunnels' screen shake
//   restart   g_resetGameFlag, the F9 soft reset back to the title
#include "HiveShockInternal.h"

#include "../../Globals.h"
#include "../../system/AssetPath.h"

#include <cstdio>
#include <cstring>

#define HS_FRAMES_PER_SECOND  30
#define HS_BUBBLE_FRAMES      (3 * HS_FRAMES_PER_SECOND)
#define HS_APPLY_GAP_FRAMES   12      // breathing room between two effects
#define HS_SHAKE_AMPLITUDE    3       // x the original's +-1 pixel
#define HS_SAVE_SLOTS         16      // TitleScreen.cpp check_save_files_exist

static int s_applyCooldown = 0;
static int s_deathReported = 0;
static int s_lastStage = -1;
static int s_lastRoom = -1;

static int s_shakeFrames = 0;       // viewer shake still running
static int s_shakeOwned = 0;        // msf2 bit 1 was raised by us, not by the room

// The predefined banner texts ("message", value = index). Viewers pick one;
// no free text reaches the screen.
static const char* const kMessages[] = {
    "BEHIND YOU!",
    "ITCHY. TASTY.",
    "YOU WERE ALMOST A JILL SANDWICH!",
    "STOP WASTING AMMO!",
    "SAVE YOUR GAME!",
    "RUN!",
    "IT'S A TRAP!",
    "GOOD LUCK!",
    "DON'T OPEN THAT DOOR!",
    "WHAT IS IT?",
};
#define HS_MESSAGE_COUNT ((int)(sizeof(kMessages) / sizeof(kMessages[0])))

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static int hs_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static int hs_value(const HsCommand* cmd, int fallback, int lo, int hi)
{
    return hs_clamp(cmd->hasValue ? cmd->value : fallback, lo, hi);
}

static int hs_seconds(const HsCommand* cmd, int fallback, int lo, int hi)
{
    int s = cmd->seconds;
    if (s <= 0 && cmd->hasValue) s = cmd->value;
    if (s <= 0) s = fallback;
    return hs_clamp(s, lo, hi);
}

static const char* hs_character_name(void)
{
    return (g_playerEntity.id & 1) ? "JILL" : "CHRIS";
}

static void hs_banner(const HsCommand* cmd, const char* text, unsigned char colour, int frames)
{
    hs_bubble_add(cmd->user, text, colour, frames);
}

// The player can take an effect: in control, no menu, message, door, fade,
// cutscene or hit in progress. The message-flag pair is the original's own
// "may open the inventory" test (game_loop, 0x00480de8).
static int hs_player_ready(void)
{
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return 0;
    if (g_debugMenuOpen != 0) return 0;
    if ((g_main_state_flags & (MSF_MENU_BYTE | MSF_FADE_ACTIVE | MSF_PLAYER_DEAD |
                               MSF_ROOM_TRANSITION | MSF_DOOR_TRANSITION |
                               MSF_CAMERA_LOCK | MSF_FMV_REQUEST)) != 0) return 0;
    if (g_openMenuFlag != 0 || g_loadSaveStateFlag != 0) return 0;
    if ((g_message_flags & 0x100) == 0 || (g_message_flags & 0x40) == 0) return 0;
    if (g_playerEntity.health < 0) return 0;
    if (g_playerEntity.isBeingAttackedFlag != 0) return 0;
    if ((g_playerEntity.zoneFlags & 0x80) != 0) return 0;      // grabbed
    return 1;
}

// The game's plain death, field for field what player_state_01_control writes
// when it finds health below zero (0x00495180): scream, collapse, blood pool,
// death screen (player_state_03). No hit reaction first, and an attack
// direction left over from an earlier hit does not turn the body around.
static void hs_die(void)
{
    PlayerEntity* p = &g_playerEntity;
    hs_player_reset();              // invincibility must not undo it
    p->health = -1;
    p->attackDirection = 0;
    p->animationId = 3;
    p->animFrameId = 0;
    p->action_state = 0;
    p->action_behavior = 200;
    p->isBeingAttackedFlag = 1;
}

// The hit the spiders' spit applies (EffectSystem.cpp): health and the hit
// reaction; a killing hit is the plain death.
static void hs_hurt(int amount, int allowDeath)
{
    PlayerEntity* p = &g_playerEntity;
    int health = (int)p->health - amount;
    if (!allowDeath && health < 1) health = 1;
    if (health < 0) {
        hs_die();
        return;
    }
    p->health = (short)health;

    p->isBeingAttackedFlag = 1;
    p->animationId = 2;
    p->animFrameId = 0;
    p->action_behavior = 100;
    p->action_state = 0;
}

// Every savedat<N>.dat is renamed to savedat<N>.dat.bak, so the streamer can
// still undo it by hand. Returns how many there were.
static int hs_delete_saves(void)
{
    int count = 0;
    for (int i = 1; i <= HS_SAVE_SLOTS; i++) {
        char path[300];
        char bak[310];
        snprintf(path, sizeof(path), "%ssavedat%d.dat", GetSaveRoot(), i);
        FILE* f = fopen(path, "rb");
        if (f == NULL) continue;
        fclose(f);
        snprintf(bak, sizeof(bak), "%s.bak", path);
        remove(bak);
        if (rename(path, bak) == 0) count++;
    }
    return count;
}

// ---------------------------------------------------------------------------
// Effects. Each returns 1 when the command is used up, 0 to keep it queued.
// ---------------------------------------------------------------------------
static int hs_apply(const HsCommand* cmd)
{
    const char* a = cmd->action;
    char text[48];
    PlayerEntity* p = &g_playerEntity;
    const int maxHealth = p->maxHealth != 0 ? (int)p->maxHealth : 140;

    if (strcmp(a, "test") == 0) {
        hs_banner(cmd, "HIVESHOCK IS CONNECTED", HS_COL_GREEN, HS_BUBBLE_FRAMES);
        return 1;
    }

    // --- health ------------------------------------------------------------
    if (strcmp(a, "heal") == 0) {
        const int amount = hs_value(cmd, 40, 1, 999);
        p->health = (short)hs_clamp((int)p->health + amount, 0, maxHealth);
        return 1;
    }
    if (strcmp(a, "heal_full") == 0) {
        p->health = (short)maxHealth;
        p->healthStatusFlags &= (unsigned char)~0x42;
        return 1;
    }
    if (strcmp(a, "damage") == 0) {
        const int amount = hs_value(cmd, 20, 1, 999);
        if (hs_player_invincible()) return 1;
        hs_score_hit(cmd->user, "");
        hs_hurt(amount, g_hiveShock.lethal);
        return 1;
    }
    if (strcmp(a, "danger") == 0) {
        // Down to a sixth of the maximum: deep in the ECG's red.
        const int target = maxHealth / 6;
        if (p->health > target) p->health = (short)(target > 0 ? target : 1);
        return 1;
    }
    if (strcmp(a, "kill") == 0) {
        if (!g_hiveShock.lethal) {
            return 1;
        }
        hs_score_hit(cmd->user, "");
        hs_die();
        return 1;
    }

    // --- status --------------------------------------------------------------
    if (strcmp(a, "poison") == 0) {
        p->healthStatusFlags |= 0x02;
        p->pad_174 = 0x96;                  // the Adder's 150-frame timer
        return 1;
    }
    if (strcmp(a, "poison_lethal") == 0) {
        if (!g_hiveShock.lethal) {
            p->healthStatusFlags |= 0x02;
            p->pad_174 = 0x96;
            return 1;
        }
        p->healthStatusFlags |= 0x40;
        hs_score_poisoned(cmd->user);
        p->pad_174 = 7;
        return 1;
    }
    if (strcmp(a, "cure") == 0) {
        p->healthStatusFlags &= (unsigned char)~0x42;
        return 1;
    }

    // --- screen --------------------------------------------------------------
    if (strcmp(a, "shake") == 0) {
        const int seconds = hs_seconds(cmd, 5, 1, 30);
        if (s_shakeFrames == 0 && (g_main_state_flags2 & MSF2_SCREEN_SHAKE) == 0) {
            s_shakeOwned = 1;
            g_main_state_flags2 |= MSF2_SCREEN_SHAKE;
        }
        s_shakeFrames += seconds * HS_FRAMES_PER_SECOND;
        if (s_shakeFrames > 60 * HS_FRAMES_PER_SECOND) s_shakeFrames = 60 * HS_FRAMES_PER_SECOND;
        return 1;
    }
    if (strcmp(a, "message") == 0) {
        const int index = cmd->hasValue ? cmd->value : 0;
        if (index < 0 || index >= HS_MESSAGE_COUNT) return 1;
        hs_banner(cmd, kMessages[index], HS_COL_WHITE, 4 * HS_FRAMES_PER_SECOND);
        return 1;
    }

    // --- viewer-sent enemies ---------------------------------------------------
    {
        static const struct { const char* action; int kind; int elite; } kSpawns[] = {
            { "spawn_zombie", HS_KIND_ZOMBIE, 0 }, { "spawn_zombie_tank", HS_KIND_ZOMBIE, 1 },
            { "spawn_dog", HS_KIND_DOG, 0 },       { "spawn_dog_elite", HS_KIND_DOG, 1 },
            { "spawn_hunter", HS_KIND_HUNTER, 0 }, { "spawn_hunter_elite", HS_KIND_HUNTER, 1 },
            { "spawn_spider", HS_KIND_SPIDER, 0 }, { "spawn_crow", HS_KIND_CROW, 0 },
            { "spawn_wasp", HS_KIND_WASP, 0 },     { "spawn_chimera", HS_KIND_CHIMERA, 0 },
            { "spawn_giant_spider", HS_KIND_BLACK_TIGER, 0 },
            { "spawn_tyrant", HS_KIND_TYRANT, 0 },
        };
        for (unsigned int i = 0; i < sizeof(kSpawns) / sizeof(kSpawns[0]); i++) {
            if (strcmp(a, kSpawns[i].action) != 0) continue;
            if (!g_hiveShock.enemySpawns) return 1;
            int count = cmd->count > 0 ? cmd->count : (cmd->hasValue ? cmd->value : 1);
            count = hs_clamp(count, 1, 5);
            // Kept queued while the waiting list is full.
            return hs_spawn_request(kSpawns[i].kind, kSpawns[i].elite, cmd->user,
                                    count) > 0;
        }
    }
    if (strcmp(a, "show_score") == 0) {
        hs_score_show();
        return 1;
    }
    if (strcmp(a, "clear_enemies") == 0) {
        hs_spawn_clear();
        return 1;
    }

    // --- meta ----------------------------------------------------------------
    if (strcmp(a, "restart") == 0) {
        // F9's soft reset: game_loop chains the title on its next frame.
        // Whatever was not saved is lost - that is the point.
        hs_bubbles_clear();
        hs_player_reset();
        hs_event_send("{\"event\":\"game_restart\"}");
        g_resetGameFlag = 1;
        return 1;
    }
    if (strcmp(a, "delete_save") == 0) {
        if (!g_hiveShock.deleteSave) {
            return 1;
        }
        const int count = hs_delete_saves();
        snprintf(text, sizeof(text), count > 0 ? "DELETED YOUR SAVES!" : "NO SAVES TO DELETE");
        hs_banner(cmd, text, HS_COL_RED, 4 * HS_FRAMES_PER_SECOND);
        if (count > 0) hs_event_send("{\"event\":\"save_deleted\"}");
        return 1;
    }

    const int handled = hs_player_effect(cmd);
    if (handled >= 0) return handled;

    dbg_printf("[HIVESHOCK] unknown effect '%s'\n", a);
    return 1;
}

// ---------------------------------------------------------------------------
// Per frame
// ---------------------------------------------------------------------------
static void hs_report_state(void)
{
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;

    // One player_death per death: the frame health first goes below zero.
    if (g_playerEntity.health < 0) {
        if (!s_deathReported) {
            s_deathReported = 1;
            const char* with = "";
            const char* killer = hs_score_death(&with);
            char json[200];
            snprintf(json, sizeof(json),
                     "{\"event\":\"player_death\",\"character\":\"%s\","
                     "\"killer\":\"%s\",\"with\":\"%s\"}",
                     hs_character_name(), killer, with);
            hs_event_send(json);
        }
    } else {
        s_deathReported = 0;
    }

    const int stage = (int)g_stageId;
    const int room = (int)g_roomId;
    if (stage != s_lastStage || room != s_lastRoom) {
        s_lastStage = stage;
        s_lastRoom = room;
        char json[96];
        // 1-indexed stage, as the room files are named (ROOM<stage><room>.RDT).
        snprintf(json, sizeof(json), "{\"event\":\"room_change\",\"stage\":%d,\"room\":%d}",
                 stage + 1, room);
        hs_event_send(json);
    }
}

static void hs_update_shake(void)
{
    if (s_shakeFrames <= 0) return;
    s_shakeFrames--;
    if (s_shakeFrames == 0 && s_shakeOwned) {
        g_main_state_flags2 &= ~MSF2_SCREEN_SHAKE;
        s_shakeOwned = 0;
    }
}

void hiveshock_apply_frame(void)
{
    if (!g_hiveShock.enabled) return;

    hs_score_frame();
    hs_report_state();
    hs_update_shake();
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;
    // A death ends every timed effect.
    if (g_playerEntity.health < 0) hs_player_reset();
    hs_player_update();
    // Ambushers must be in place before their first update, ready or not.
    hs_spawn_place_ambushers();
    const int ready = hs_player_ready();
    hs_spawn_update(ready);

    if (s_applyCooldown > 0) {
        s_applyCooldown--;
        return;
    }
    if (!ready) return;

    HsCommand cmd;
    if (!hs_queue_peek(&cmd)) return;
    if (hs_apply(&cmd)) {
        hs_queue_drop();
        s_applyCooldown = HS_APPLY_GAP_FRAMES;
    }
}

void hiveshock_draw_frame(void)
{
    if (!g_hiveShock.enabled) return;
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;
    hs_player_draw();
    hs_spawn_draw();
    hs_bubbles_draw();
}

void hiveshock_guard_frame(void)
{
    if (!g_hiveShock.enabled) return;
    hs_player_guard();
}

void hiveshock_scale_shake(void)
{
    if (s_shakeFrames <= 0) return;
    g_ScreenShakeOffsetX = (signed char)(g_ScreenShakeOffsetX * HS_SHAKE_AMPLITUDE);
    g_ScreenShakeOffsetY = (signed char)(g_ScreenShakeOffsetY * HS_SHAKE_AMPLITUDE);
    SetScreenOffset(g_ScreenShakeOffsetX + 160, g_ScreenShakeOffsetY + 120);
}
