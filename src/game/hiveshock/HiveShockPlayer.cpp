// HiveShockPlayer.cpp - the effects on the player's inventory, weapon,
// controls and senses. Port-added, no original address. See docs/HIVESHOCK.md.
//
// Inventory edits end the way the F1 inventory editor's do
// (LoadHeldItemsImages); weapon changes end the way the menu's equip does
// (LoadEquippedWeaponAnimation). Nothing here ever removes a key item.
#include "HiveShockInternal.h"

#include "../../Globals.h"
#include "../../marni/MarniSound.h"
#include "../../system/AssetPath.h"

#include <cstdio>
#include <cstring>

extern void LoadEquippedWeaponAnimation(unsigned char weapon_id, unsigned char param_2,
                                        unsigned int anim_buffer, unsigned int param_4);

#define HS_FPS              30
#define HS_MAX_SECONDS      90
#define HS_STACK_MAX        99

// Raw pad word bits (docs/GAMEPAD_INPUT.md).
#define HS_PAD_UP           0x1000
#define HS_PAD_DOWN         0x4000
#define HS_PAD_LEFT         0x8000
#define HS_PAD_RIGHT        0x2000
#define HS_PAD_ACTION       0x0080
#define HS_PAD_CANCEL       0x0040
#define HS_PAD_AIM          0x0008

enum { T_INVERT, T_WALK, T_STUN, T_INVINCIBLE, T_AMMO, T_BLACKOUT, T_FAKE_DEATH, T_COUNT };

static int s_timer[T_COUNT];
static int s_inputLive = 0;         // > 0 while gameplay frames keep arriving
static int s_guardHealth = 0;
static int s_ammoSlot = -1;
static unsigned char s_ammoItem = 0;
static unsigned char s_ammoQty = 0;

// "scare_sound" values (docs/HIVESHOCK.md): files of the game's sound folder.
static const char* const kScareSounds[] = {
    "z_unaruA",    // 0
    "z_unaruB",    // 1
    "z_osou",      // 2
    "z_kamu",      // 3
    "HU_att",      // 4
    "glass",       // 5
    "kickdoor",    // 6
    "walldown",    // 7
    "brk_stn",     // 8
    "cer_cryA",    // 9
    "cer_unar",    // 10
    "TY_foot",     // 11
    "FL_att",      // 12
    "key_door",    // 13
    "destroy",     // 14
};
#define HS_SOUND_COUNT  ((int)(sizeof(kScareSounds) / sizeof(kScareSounds[0])))
// One value past the files: the corridor moment, a window breaking and then a
// dog. Two banks, so the glass is still ringing when the dog arrives.
#define HS_SOUND_WINDOW     HS_SOUND_COUNT
#define HS_SOUND_GLASS      5
#define HS_SOUND_DOG        9
#define HS_WINDOW_DELAY     20      // frames
#define HS_SOUND_BANKS      2
static int s_soundBank[HS_SOUND_BANKS];
static int s_soundFrames[HS_SOUND_BANKS];
static int s_dogDelay = 0;

// ---------------------------------------------------------------------------
// Inventory
// ---------------------------------------------------------------------------
static ItemSlot* hs_slots(void)
{
    return (ItemSlot*)g_ItemSlotsPointer;
}

// Jill carries 8, everyone else 6 (CountHeldItems' rule).
static int hs_capacity(void)
{
    return ((g_playerEntity.id & 3) == CHAR_JILL) ? 8 : 6;
}

static int hs_equipped_index(void)
{
    const int i = (int)g_EquippedItemId - 1;
    return (hs_slots() != NULL && i >= 0 && i < hs_capacity()) ? i : -1;
}

static int hs_is_weapon(unsigned char id)
{
    return id >= ITEM_KNIFE && id <= ITEM_ROCKET_LAUNCHER;
}

// Adds `qty` of `id`, onto an existing stack when `stack`. 0 = no room.
static int hs_give(unsigned char id, int qty, int stack)
{
    ItemSlot* slots = hs_slots();
    if (slots == NULL) return 0;
    const int cap = hs_capacity();
    if (stack) {
        for (int i = 0; i < cap; i++) {
            if (slots[i].Id == id && (int)slots[i].qty + qty <= HS_STACK_MAX) {
                slots[i].qty = (unsigned char)(slots[i].qty + qty);
                LoadHeldItemsImages();
                return 1;
            }
        }
    }
    for (int i = 0; i < cap; i++) {
        if (slots[i].Id == ITEM_NONE) {
            slots[i].Id = id;
            slots[i].qty = (unsigned char)qty;
            LoadHeldItemsImages();
            return 1;
        }
    }
    return 0;
}

static void hs_give_ammo(void)
{
    const int eq = hs_equipped_index();
    const unsigned char weapon = eq >= 0 ? hs_slots()[eq].Id : (unsigned char)ITEM_NONE;
    switch (weapon) {
    case ITEM_SHOTGUN:           hs_give(ITEM_SHELLS, 7, 1); break;
    case ITEM_COLT_PYTHON_DUM:   hs_give(ITEM_DUM_DUM_ROUNDS, 6, 1); break;
    case ITEM_COLT_PYTHON_MAG:   hs_give(ITEM_MAGNUM_ROUNDS, 6, 1); break;
    case ITEM_BAZOOKA_EXPLOSIVE: hs_give(ITEM_EXPLOSIVE_ROUNDS, 6, 1); break;
    case ITEM_BAZOOKA_ACID:      hs_give(ITEM_ACID_ROUNDS, 6, 1); break;
    case ITEM_BAZOOKA_FLAME:     hs_give(ITEM_FLAME_ROUNDS, 6, 1); break;
    case ITEM_FLAMETHROWER: {
        const int q = (int)hs_slots()[eq].qty + 80;
        hs_slots()[eq].qty = (unsigned char)(q > 240 ? 240 : q);
        break;
    }
    default:                     hs_give(ITEM_CLIP, 15, 1); break;
    }
}

// The inventory has no holes: close one up, keeping the equipped slot right.
static void hs_remove_at(int index)
{
    ItemSlot* slots = hs_slots();
    const int cap = hs_capacity();
    const int eq = hs_equipped_index();
    for (int i = index; i < cap - 1; i++) slots[i] = slots[i + 1];
    slots[cap - 1].Id = ITEM_NONE;
    slots[cap - 1].qty = 0;
    if (eq == index) g_EquippedItemId = 0;
    else if (eq > index) g_EquippedItemId--;
    LoadHeldItemsImages();
}

// Supplies only: ammo, ink and healing. Never weapons, never key items.
static void hs_steal(void)
{
    ItemSlot* slots = hs_slots();
    if (slots == NULL) return;
    int pick[8];
    int n = 0;
    for (int i = 0; i < hs_capacity(); i++) {
        const unsigned char id = slots[i].Id;
        if ((id >= ITEM_CLIP && id <= ITEM_FLAME_ROUNDS) || id == ITEM_INK_RIBBONS ||
            id == ITEM_FIRST_AID_SPRAY || (id >= ITEM_RED_HERB && id <= ITEM_BLUE_HERB)) {
            pick[n++] = i;
        }
    }
    if (n != 0) hs_remove_at(pick[rand() % n]);
}

static void hs_shuffle(void)
{
    ItemSlot* slots = hs_slots();
    if (slots == NULL) return;
    int held = 0;
    while (held < hs_capacity() && slots[held].Id != ITEM_NONE) held++;
    int eq = hs_equipped_index();
    for (int i = held - 1; i > 0; i--) {
        const int j = rand() % (i + 1);
        const ItemSlot t = slots[i];
        slots[i] = slots[j];
        slots[j] = t;
        if (eq == i) eq = j;
        else if (eq == j) eq = i;
    }
    if (eq >= 0) g_EquippedItemId = (unsigned char)(eq + 1);
    LoadHeldItemsImages();
}

// ---------------------------------------------------------------------------
// Weapon in hand
// ---------------------------------------------------------------------------
// index < 0 = empty hands.
static void hs_equip(int index)
{
    g_EquippedItemId = (unsigned char)(index + 1);
    g_playerEntity.equippedWeaponId = index < 0 ? 0 : hs_slots()[index].Id;
    LoadEquippedWeaponAnimation(g_playerEntity.equippedWeaponId, 0xE,
                                (unsigned int)g_animationBuffer,
                                (unsigned int)g_animObjectBuffer);
    if ((g_main_state_flags & MSF_MIRROR_ENABLE) != 0) FUN_0048c020(0xE);
}

// ---------------------------------------------------------------------------
// Effects
// ---------------------------------------------------------------------------
static void hs_arm_timer(int which, int seconds)
{
    s_timer[which] += seconds * HS_FPS;
    if (s_timer[which] > HS_MAX_SECONDS * HS_FPS) s_timer[which] = HS_MAX_SECONDS * HS_FPS;
}

static int hs_duration(const HsCommand* cmd, int fallback)
{
    int s = cmd->seconds > 0 ? cmd->seconds : (cmd->hasValue ? cmd->value : 0);
    if (s <= 0) s = fallback;
    return s > HS_MAX_SECONDS ? HS_MAX_SECONDS : s;
}

static void hs_play_file(int channel, int index)
{
    if (s_soundBank[channel] != 0) destroySndBank(s_soundBank[channel]);
    char path[260];
    snprintf(path, sizeof(path), GAME_DATA_ROOT "sound\\%s.wav", kScareSounds[index]);
    s_soundBank[channel] = loadSndBankFromWav(path);
    if (s_soundBank[channel] == 0) return;
    pan_set(s_soundBank[channel], 0);
    set_volume(s_soundBank[channel], g_SfxVolume);
    SetSndSlot(s_soundBank[channel], 0);
    s_soundFrames[channel] = 10 * HS_FPS;
}

static void hs_play_scare(int index)
{
    if (index == HS_SOUND_WINDOW) {
        hs_play_file(0, HS_SOUND_GLASS);
        s_dogDelay = HS_WINDOW_DELAY;
    } else {
        s_dogDelay = 0;
        hs_play_file(0, index);
    }
}

static int hs_item_effect(const char* a, unsigned char* id, int* qty, int* stack)
{
    static const struct { const char* action; unsigned char id; int qty; int stack; } kGifts[] = {
        { "give_spray",  ITEM_FIRST_AID_SPRAY, 1, 0 },
        { "give_herb",   ITEM_GREEN_HERB,      1, 0 },
        { "give_serum",  ITEM_SERUM,           1, 0 },
        { "give_ink",    ITEM_INK_RIBBONS,     3, 1 },
        { "give_magnum", ITEM_COLT_PYTHON_MAG, 6, 0 },
        { "give_rocket", ITEM_ROCKET_LAUNCHER, 1, 0 },
    };
    for (unsigned int i = 0; i < sizeof(kGifts) / sizeof(kGifts[0]); i++) {
        if (strcmp(a, kGifts[i].action) == 0) {
            *id = kGifts[i].id;
            *qty = kGifts[i].qty;
            *stack = kGifts[i].stack;
            return 1;
        }
    }
    return 0;
}

int hs_player_effect(const HsCommand* cmd)
{
    const char* a = cmd->action;
    unsigned char giftId;
    int giftQty, giftStack;

    if (hs_item_effect(a, &giftId, &giftQty, &giftStack)) {
        if (!hs_give(giftId, giftQty, giftStack)) {
            // Full pockets: healing goes straight to the player, the rest is lost.
            if (giftId == ITEM_FIRST_AID_SPRAY || giftId == ITEM_GREEN_HERB) {
                const int max = g_playerEntity.maxHealth;
                int h = (int)g_playerEntity.health +
                        (giftId == ITEM_FIRST_AID_SPRAY ? max : max / 3);
                g_playerEntity.health = (short)(h > max ? max : h);
            } else if (giftId == ITEM_SERUM) {
                g_playerEntity.healthStatusFlags &= (unsigned char)~0x42;
            } else {
                hs_bubble_add(cmd->user, "INVENTORY FULL!", HS_COL_GREY, 90);
            }
        }
        return 1;
    }
    if (strcmp(a, "give_ammo") == 0) { hs_give_ammo(); return 1; }
    if (strcmp(a, "steal_item") == 0) { hs_steal(); return 1; }
    if (strcmp(a, "shuffle_items") == 0) { hs_shuffle(); return 1; }
    if (strcmp(a, "empty_clip") == 0) {
        const int eq = hs_equipped_index();
        if (eq >= 0 && hs_is_weapon(hs_slots()[eq].Id) && hs_slots()[eq].Id != ITEM_KNIFE) {
            hs_slots()[eq].qty = 0;
            if (s_ammoSlot == eq) s_ammoQty = 0;
        }
        return 1;
    }
    if (strcmp(a, "disarm") == 0 || strcmp(a, "knife_only") == 0) {
        // Not while aiming: the aim animation belongs to the weapon in hand.
        if ((g_RawPadHeld & HS_PAD_AIM) != 0) return 0;
        int knife = -1;
        if (a[0] == 'k' && hs_slots() != NULL) {
            for (int i = 0; i < hs_capacity(); i++) {
                if (hs_slots()[i].Id == ITEM_KNIFE) { knife = i; break; }
            }
        }
        if (g_playerEntity.equippedWeaponId != 0 || knife >= 0) hs_equip(knife);
        return 1;
    }

    // --- controls ------------------------------------------------------------
    if (strcmp(a, "turn_around") == 0) {
        g_playerEntity.directionAngle = (short)((g_playerEntity.directionAngle + 0x800) & 0xFFF);
        return 1;
    }
    if (strcmp(a, "invert_controls") == 0) { hs_arm_timer(T_INVERT, hs_duration(cmd, 20)); return 1; }
    if (strcmp(a, "auto_walk") == 0)       { hs_arm_timer(T_WALK, hs_duration(cmd, 5)); return 1; }
    if (strcmp(a, "stun") == 0)            { hs_arm_timer(T_STUN, hs_duration(cmd, 3)); return 1; }

    // --- timed helps ---------------------------------------------------------
    if (strcmp(a, "invincible") == 0) {
        if (s_timer[T_INVINCIBLE] == 0) s_guardHealth = g_playerEntity.health;
        hs_arm_timer(T_INVINCIBLE, hs_duration(cmd, 30));
        return 1;
    }
    if (strcmp(a, "infinite_ammo") == 0) {
        s_ammoSlot = -1;                    // re-read on the next frame
        hs_arm_timer(T_AMMO, hs_duration(cmd, 30));
        return 1;
    }

    // --- scares --------------------------------------------------------------
    if (strcmp(a, "blackout") == 0) { hs_arm_timer(T_BLACKOUT, hs_duration(cmd, 15)); return 1; }
    if (strcmp(a, "scare_sound") == 0) {
        // No value, or one out of range: any of them.
        int i = cmd->hasValue ? cmd->value : -1;
        if (i < 0 || i > HS_SOUND_WINDOW) i = rand() % (HS_SOUND_WINDOW + 1);
        hs_play_scare(i);
        return 1;
    }
    if (strcmp(a, "fake_death") == 0) {
        s_timer[T_FAKE_DEATH] = 4 * HS_FPS;
        hs_bubble_add("", "YOU DIED", HS_COL_RED, 3 * HS_FPS);
        return 1;
    }
    return -1;                              // not a player effect
}

// ---------------------------------------------------------------------------
// Per frame
// ---------------------------------------------------------------------------
// Invincibility: whatever the frame took is put back before the player's state
// machine (and the death check) can see it.
void hs_player_guard(void)
{
    if (s_timer[T_INVINCIBLE] <= 0) return;
    if ((int)g_playerEntity.health < s_guardHealth) {
        g_playerEntity.health = (short)s_guardHealth;
        // A killing hit has already asked for the death animation (id 3):
        // turn it into the ordinary hit reaction.
        if (g_playerEntity.animationId == 3) {
            g_playerEntity.animationId = 2;
            g_playerEntity.animFrameId = 0;
            g_playerEntity.action_behavior = 100;
            g_playerEntity.action_state = 0;
        }
    } else {
        s_guardHealth = g_playerEntity.health;
    }
}

int hs_player_invincible(void)
{
    return s_timer[T_INVINCIBLE] > 0;
}

static void hs_keep_ammo(void)
{
    const int eq = hs_equipped_index();
    if (eq < 0) { s_ammoSlot = -1; return; }
    ItemSlot* s = &hs_slots()[eq];
    if (!hs_is_weapon(s->Id) || s->Id == ITEM_KNIFE) { s_ammoSlot = -1; return; }
    if (eq != s_ammoSlot || s->Id != s_ammoItem || s->qty > s_ammoQty) {
        s_ammoSlot = eq;
        s_ammoItem = s->Id;
        s_ammoQty = s->qty != 0 ? s->qty : 1;
    }
    s->qty = s_ammoQty;
}

void hs_player_update(void)
{
    s_inputLive = 2;
    if (s_timer[T_AMMO] > 0) hs_keep_ammo();
    hs_player_guard();
    for (int i = 0; i < T_COUNT; i++) {
        if (s_timer[i] > 0) s_timer[i]--;
    }
}

// Every frame in every state: input only stays tampered with while gameplay
// frames keep coming, and a scare sound's bank is freed once it has played.
void hs_player_idle_tick(void)
{
    if (s_inputLive > 0) s_inputLive--;
    if (s_dogDelay > 0 && --s_dogDelay == 0) hs_play_file(1, HS_SOUND_DOG);
    for (int i = 0; i < HS_SOUND_BANKS; i++) {
        if (s_soundFrames[i] > 0 && --s_soundFrames[i] == 0) {
            destroySndBank(s_soundBank[i]);
            s_soundBank[i] = 0;
        }
    }
}

void hs_player_reset(void)
{
    memset(s_timer, 0, sizeof(s_timer));
    s_ammoSlot = -1;
}

unsigned int hiveshock_filter_pad(unsigned int pad)
{
    if (!g_hiveShock.enabled || s_inputLive == 0) return pad;
    // Menus are never touched.
    if ((g_main_state_flags & MSF_MENU_BYTE) != 0) return pad;

    if (s_timer[T_STUN] > 0 || s_timer[T_FAKE_DEATH] > 0) {
        return pad & ~(unsigned int)(HS_PAD_UP | HS_PAD_DOWN | HS_PAD_LEFT | HS_PAD_RIGHT |
                                     HS_PAD_ACTION | HS_PAD_CANCEL | HS_PAD_AIM);
    }
    if (s_timer[T_INVERT] > 0) {
        unsigned int out = pad & ~(unsigned int)(HS_PAD_UP | HS_PAD_DOWN |
                                                 HS_PAD_LEFT | HS_PAD_RIGHT);
        if (pad & HS_PAD_UP)    out |= HS_PAD_DOWN;
        if (pad & HS_PAD_DOWN)  out |= HS_PAD_UP;
        if (pad & HS_PAD_LEFT)  out |= HS_PAD_RIGHT;
        if (pad & HS_PAD_RIGHT) out |= HS_PAD_LEFT;
        pad = out;
    }
    if (s_timer[T_WALK] > 0) {
        pad = (pad & ~(unsigned int)(HS_PAD_DOWN | HS_PAD_AIM)) | HS_PAD_UP;
    }
    return pad;
}

// The darkness effects, drawn under the banners.
void hs_player_draw(void)
{
    int alpha = 0;
    if (s_timer[T_BLACKOUT] > 0) alpha = 225;
    if (s_timer[T_FAKE_DEATH] > 0) alpha = 255;
    if (alpha != 0) hs_screen_dim(alpha);
}
