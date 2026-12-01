// HiveShockScore.cpp - the executioner scoreboard: which viewer killed the
// player, and how often. Port-added, no original address.
//
// "Who did it" is the last thing that hurt the player. Enemies are watched from
// update_entities: if the player's health drops, or a hit / grab starts, while
// one enemy updates, that enemy is the last attacker - a viewer's name for a
// viewer-sent one, nobody for one of the game's own, so a scripted zombie that
// finishes the job takes the credit away. The viewer effects that kill by
// themselves (kill, damage, deadly poison) name their sender directly.
//
// The tally is kept across sessions in <save folder>/hiveshock_score.txt, one
// "<kills><TAB><name>" line per viewer.
#include "HiveShockInternal.h"

#include "../../Globals.h"
#include "../../platform/platform.h"
#include "../../system/AssetPath.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#define HS_SCORE_MAX        128
#define HS_CREDIT_FRAMES    (10 * 30)   // a hit older than this killed nobody
#define HS_SCORE_FILE       "hiveshock_score.txt"

struct HsScore {
    char user[HS_USER_LEN];
    int  kills;
};

static HsScore s_scores[HS_SCORE_MAX];
static int     s_scoreCount = 0;
static int     s_loaded = 0;

// The last thing that hurt the player. user "" = not a viewer.
static char     s_hitUser[HS_USER_LEN];
static char     s_hitWith[24];
static unsigned s_hitFrame = 0;
static int      s_hitValid = 0;
static char     s_poisonUser[HS_USER_LEN];
static unsigned s_frame = 0;

static int           s_beforeHealth = 0;
static unsigned char s_beforeAttacked = 0;
static unsigned char s_beforeGrab = 0;

// ---------------------------------------------------------------------------
// File
// ---------------------------------------------------------------------------
static void hs_score_path(char* out, size_t size)
{
    snprintf(out, size, "%s%s", GetSaveRoot(), HS_SCORE_FILE);
}

static void hs_score_load(void)
{
    if (s_loaded) return;
    s_loaded = 1;
    char path[300];
    hs_score_path(path, sizeof(path));
    FILE* f = fopen(path, "r");
    if (f == NULL) return;
    char line[96];
    while (s_scoreCount < HS_SCORE_MAX && fgets(line, sizeof(line), f) != NULL) {
        char* tab = strchr(line, '\t');
        if (tab == NULL) continue;
        *tab = '\0';
        char* name = tab + 1;
        name[strcspn(name, "\r\n")] = '\0';
        const int kills = atoi(line);
        if (kills <= 0 || name[0] == '\0') continue;
        snprintf(s_scores[s_scoreCount].user, HS_USER_LEN, "%s", name);
        s_scores[s_scoreCount].kills = kills;
        s_scoreCount++;
    }
    fclose(f);
}

static void hs_score_save(void)
{
    plat_mkdir(GetSaveRoot());
    char path[300];
    hs_score_path(path, sizeof(path));
    FILE* f = fopen(path, "w");
    if (f == NULL) {
        dbg_printf("[HIVESHOCK] cannot write %s\n", path);
        return;
    }
    for (int i = 0; i < s_scoreCount; i++) {
        fprintf(f, "%d\t%s\n", s_scores[i].kills, s_scores[i].user);
    }
    fclose(f);
}

// Adds one kill and returns the viewer's total.
static int hs_score_add(const char* user)
{
    hs_score_load();
    int at = -1;
    for (int i = 0; i < s_scoreCount; i++) {
        if (strcmp(s_scores[i].user, user) == 0) { at = i; break; }
    }
    if (at < 0) {
        if (s_scoreCount < HS_SCORE_MAX) {
            at = s_scoreCount++;
        } else {                            // full: the weakest entry makes room
            at = 0;
            for (int i = 1; i < s_scoreCount; i++) {
                if (s_scores[i].kills < s_scores[at].kills) at = i;
            }
        }
        snprintf(s_scores[at].user, HS_USER_LEN, "%s", user);
        s_scores[at].kills = 0;
    }
    const int kills = ++s_scores[at].kills;
    hs_score_save();
    return kills;
}

void hiveshock_score_reset(void)
{
    s_loaded = 1;
    s_scoreCount = 0;
    hs_score_save();
}

// The three best, #1 on top (banners stack newest first).
void hs_score_show(void)
{
    hs_score_load();
    int best[3] = { -1, -1, -1 };
    for (int rank = 0; rank < 3; rank++) {
        for (int i = 0; i < s_scoreCount; i++) {
            if (i == best[0] || i == best[1]) continue;
            if (best[rank] < 0 || s_scores[i].kills > s_scores[best[rank]].kills) best[rank] = i;
        }
    }
    if (best[0] < 0) {
        hs_bubble_add("TOP EXECUTIONERS", "NOBODY YET", HS_COL_WHITE, 150);
        return;
    }
    for (int rank = 2; rank >= 0; rank--) {
        if (best[rank] < 0) continue;
        char text[40];
        snprintf(text, sizeof(text), "#%d %s - %d", rank + 1, s_scores[best[rank]].user,
                 s_scores[best[rank]].kills);
        hs_bubble_add("", text, rank == 0 ? HS_COL_YELLOW : HS_COL_WHITE, 150);
    }
}

// ---------------------------------------------------------------------------
// Attribution
// ---------------------------------------------------------------------------
void hs_score_frame(void)
{
    s_frame++;
    if ((g_playerEntity.healthStatusFlags & 0x40) == 0) s_poisonUser[0] = '\0';
}

void hs_score_hit(const char* user, const char* with)
{
    snprintf(s_hitUser, sizeof(s_hitUser), "%s", user);
    snprintf(s_hitWith, sizeof(s_hitWith), "%s", with);
    s_hitFrame = s_frame;
    s_hitValid = 1;
}

void hs_score_poisoned(const char* user)
{
    snprintf(s_poisonUser, sizeof(s_poisonUser), "%s", user);
}

void hiveshock_enemy_before(void)
{
    s_beforeHealth = g_playerEntity.health;
    s_beforeAttacked = g_playerEntity.isBeingAttackedFlag;
    s_beforeGrab = (unsigned char)(g_playerEntity.zoneFlags & 0x80);
}

void hiveshock_enemy_after(int slot)
{
    if (!g_hiveShock.enabled) return;
    const int hurt = (int)g_playerEntity.health < s_beforeHealth;
    const int struck = s_beforeAttacked == 0 && g_playerEntity.isBeingAttackedFlag != 0;
    const int grabbed = s_beforeGrab == 0 && (g_playerEntity.zoneFlags & 0x80) != 0;
    if (!hurt && !struck && !grabbed) return;

    const char* user = "";
    const char* kind = "";
    if (!hs_spawn_owner(slot, &user, &kind)) { user = ""; kind = ""; }
    hs_score_hit(user, kind);
}

// The player has just died. Announces and counts a viewer's kill; returns the
// executioner's name ("" when the game did it) and the weapon used.
const char* hs_score_death(const char** with)
{
    static char killer[HS_USER_LEN];
    static char weapon[24];
    killer[0] = '\0';
    weapon[0] = '\0';

    const int fresh = s_hitValid && s_frame - s_hitFrame <= HS_CREDIT_FRAMES;
    if (s_poisonUser[0] != '\0' && (!fresh || s_frame - s_hitFrame > 30)) {
        snprintf(killer, sizeof(killer), "%s", s_poisonUser);
        snprintf(weapon, sizeof(weapon), "POISON");
    } else if (fresh) {
        snprintf(killer, sizeof(killer), "%s", s_hitUser);
        snprintf(weapon, sizeof(weapon), "%s", s_hitWith);
    }
    s_hitValid = 0;
    s_poisonUser[0] = '\0';
    *with = weapon;
    if (killer[0] == '\0') return killer;

    const int kills = hs_score_add(killer);
    char text[40];
    // The newest banner is drawn on top: the tally goes in first.
    snprintf(text, sizeof(text), "EXECUTIONER KILLS: %d", kills);
    hs_bubble_add("", text, HS_COL_WHITE, 240);
    if (weapon[0] != '\0') {
        snprintf(text, sizeof(text), "KILLED YOU WITH: %s", weapon);
    } else {
        snprintf(text, sizeof(text), "KILLED YOU!");
    }
    hs_bubble_add(killer, text, HS_COL_RED, 240);
    return killer;
}
