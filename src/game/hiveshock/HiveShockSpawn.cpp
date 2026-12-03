// HiveShockSpawn.cpp - viewer-sent enemies and the name bubbles over them.
// Port-added, no original address. See docs/HIVESHOCK.md.
//
// Every request joins a waiting list. It leaves it one of two ways:
//
//   in room   the room already holds that kind of enemy: the newcomer shares
//             the loaded model (as room_set does for a repeated id) and takes
//             everything else it needs - joints, anim objects, hit data, the
//             zombie's shadow quads - from a buffer of its own, so nothing of
//             the room's linear memory is touched.
//   ambush    a room with NO enemies is being loaded: the entry is written
//             before room_set's model loop, which then loads it exactly as it
//             loads a scripted enemy. Only the kinds that need no room-specific
//             setup (zombie, dog, hunter and the bosses: chimera, Black Tiger,
//             Tyrant). Its place is chosen on the first gameplay frame, before
//             it ever updates. A boss's init allocates from the room memory
//             there, as it does in its own room.
//
// Viewer-sent enemies never outlive the room: they are removed before the door
// code snapshots the room's enemies (that walk assumes the first
// g_enemy_count slots, and a snapshot of one of ours would end up in the
// save). Their records are flagged "never snapshot" (+0x161 bit 7) as well,
// and their death event is 0xFF, which no room script waits on.
#include "HiveShockInternal.h"

#include "../../Globals.h"

#include <cstdio>
#include <cstring>

extern void LoadEntityEMD(Entity* em, unsigned char entity_id);
extern void Entity_SetJoints(Entity* em, unsigned int param2);
extern void InitAnimStructure(void* animHeaderValue);
extern unsigned int SetupJointStructures(unsigned int param1);
extern unsigned short getAngleTowardsTarget(int px, int pz);
extern void* enemies_update_functions_tbl[48];
extern void SetGlobalScaledRotationMatrix(MATRIX* m);          // 0x0040a9e0
extern void GetMatrixTranslation(MATRIX* m);                   // 0x0040a9c0
extern int  ProjectEffectSprite(SVECTOR* world, int* outxy);   // 0x0040aa50

#define HS_MAX_SPAWNS       8           // alive or dead, per room visit
#define HS_MAX_WAITING      16
#define HS_SPAWN_MEM        0x6000      // joints + anim objects + zombie shadow
#define HS_SPAWN_HIT_MEM    256
#define HS_MAX_JOINTS       40
#define HS_JOINT_BYTES      (0x7c + 0x2d * 4)
#define HS_ROOM_GRACE       1           // frames before anything appears in a new room
#define HS_SPAWN_GAP        0
#define HS_STABLE_FRAMES    8           // the player's height unchanged this long
#define HS_RETRY_FRAMES     30          // after a placement that failed
#define HS_KILL_FRAMES      60          // health < 0 this long = killed for good

struct HsKind {
    const char*   name;
    unsigned char ids[3];       // enemy ids that share the kind; ids[0] is the ambush one
    int           idCount;
    int           ambushMax;    // how many an empty room may get; 0 = never
    int           headHeight;   // world units above the origin, for the bubble
    int           eliteHealth;  // elite / boss health multiplier, in halves
    int           boss;         // red name even when not elite
};

static const HsKind kKinds[HS_KIND_COUNT] = {
    { "ZOMBIE",       { 0, 1, 17 }, 3, 3, 1900, 10, 0 },
    { "DOG",          { 2 },        1, 3, 1100,  6, 0 },
    { "SPIDER",       { 3 },        1, 0, 1100,  4, 0 },
    { "CROW",         { 5 },        1, 0,  700,  4, 0 },
    { "HUNTER",       { 6 },        1, 2, 1900,  4, 0 },
    { "WASP",         { 7 },        1, 0,  600,  4, 0 },
    { "CHIMERA",      { 9 },        1, 2, 1700,  4, 1 },
    { "GIANT SPIDER", { 4 },        1, 1, 1600,  4, 1 },
    { "TYRANT",       { 12 },       1, 1, 2700,  4, 1 },
};
#define HS_AMBUSH_SLOTS 3

struct HsWaiting {
    int  kind;
    int  elite;
    int  announced;
    char user[HS_USER_LEN];
};

struct HsSpawn {
    int  used;
    int  slot;                  // index in g_EnemiesList
    int  kind;
    int  elite;
    int  tuned;                 // the after-init adjustments have run
    int  needsPlacement;        // ambush: not positioned yet
    int  deadFrames;
    int  reported;
    char user[HS_USER_LEN];
};

static HsWaiting s_waiting[HS_MAX_WAITING];
static int       s_waitingCount = 0;
static HsSpawn   s_spawns[HS_MAX_SPAWNS];
// Fixed buffers: the renderer keys an enemy's model objects on the address of
// its anim objects, so reusing an address reuses the object slot.
static unsigned int s_spawnMem[HS_MAX_SPAWNS][HS_SPAWN_MEM / 4];
static unsigned int s_spawnHit[HS_MAX_SPAWNS][HS_SPAWN_HIT_MEM / 4];
static int s_cooldown = HS_ROOM_GRACE;
// There is no floor-height map: a newcomer takes the player's height. On stairs
// that height changes every step and the newcomer would float or sink, so an
// in-room spawn waits until the player has been on one level for a moment.
static int s_lastPlayerY = 0;
static int s_stableFrames = 0;

// ---------------------------------------------------------------------------
// Waiting list
// ---------------------------------------------------------------------------
int hs_spawn_request(int kind, int elite, const char* user, int count)
{
    int added = 0;
    while (added < count && s_waitingCount < HS_MAX_WAITING) {
        HsWaiting* w = &s_waiting[s_waitingCount++];
        w->kind = kind;
        w->elite = elite;
        w->announced = (added != 0);    // one banner per request
        snprintf(w->user, sizeof(w->user), "%s", user);
        added++;
    }
    return added;
}

static void hs_waiting_remove(int index)
{
    memmove(&s_waiting[index], &s_waiting[index + 1],
            (size_t)(s_waitingCount - index - 1) * sizeof(HsWaiting));
    s_waitingCount--;
}

static int hs_free_record(void)
{
    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        if (!s_spawns[i].used) return i;
    }
    return -1;
}

static int hs_free_slot(void)
{
    for (int i = 0; i < 30; i++) {
        if (g_EnemiesList[i].status_flags == 0) return i;
    }
    return -1;
}

static int hs_kind_has_id(int kind, unsigned char id)
{
    for (int i = 0; i < kKinds[kind].idCount; i++) {
        if (kKinds[kind].ids[i] == id) return 1;
    }
    return 0;
}

// An enemy of the kind whose model this room has loaded (a corpse will do).
static const Entity* hs_find_donor(int kind)
{
    for (int i = 0; i < 30; i++) {
        const Entity* e = &g_EnemiesList[i];
        if ((e->status_flags & 1) == 0 || !hs_kind_has_id(kind, e->id)) continue;
        if (e->modelLoadBuffer == 0 || e->animHeader == 0 || e->jointsStructs == NULL) continue;
        return e;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Placement
// ---------------------------------------------------------------------------
// Rooms with no NPCs carry a one-zone placeholder grid that does not cover the
// room (ROOM2030: one zone of 6300 x 6300 at the corner). The grid only means
// something when it holds the player; otherwise the collision query alone
// decides, as it does for the player's own walking.
static int s_zonesMeaningful = 1;
static int s_whyZone, s_whyLineZone, s_whyBlocked, s_whyEnemy, s_whyBounds;

static int hs_in_walk_zone(int px, int pz)
{
    if (!s_zonesMeaningful) return 1;
    if (g_RdtPointer == NULL || g_RdtPointer->walk_zones == NULL) return 1;
    const unsigned char* table = (const unsigned char*)g_RdtPointer->walk_zones;
    const unsigned char count = table[0];
    const unsigned char* rec = table + 2;
    for (int i = 0; i < count; i++, rec += 0xC) {
        if (px >= *(const short*)(rec + 0) && px < *(const short*)(rec + 4) &&
            pz >= *(const short*)(rec + 2) && pz < *(const short*)(rec + 6)) {
            return 1;
        }
    }
    return 0;
}

// The boundary query (0x0047da50) takes the point as `position` (a VECTOR of
// ints) and a small SVECTOR delta as `offset`, whose bytes it reads as shorts:
// x at +0 and z at +4. Passing the point as a VECTOR `offset` reads its y
// field as z, so every query lands on z = 0 and a whole room reads as wall.
static int hs_collides(int px, int pz)
{
    VECTOR position = { px, 0, pz, 0 };
    SVECTOR none = { 0, 0, 0, 0 };
    return room_collision_check_0047da50(&position, (VECTOR*)&none) == 1;
}

// radius 0 = the point alone, else it and the four points `radius` away.
static int hs_point_blocked(int px, int pz, int radius)
{
    if (hs_collides(px, pz)) return 1;
    if (radius <= 0) return 0;
    return hs_collides(px + radius, pz) || hs_collides(px - radius, pz) ||
           hs_collides(px, pz + radius) || hs_collides(px, pz - radius);
}

// One placement attempt: rings of distances, a walkable straight line sampled
// `steps` times, `radius` of clearance around each sample.
struct HsSpotTier {
    int dist[6];
    int distCount;
    int stepLen;        // the line to the spot is sampled every stepLen units
    int radius;
};

// Strict first: far enough to be seen coming. A narrow corridor or a small
// room has no such spot, so the later tiers close in instead of giving up.
static const HsSpotTier kSpotTiers[] = {
    { { 6500, 5800, 5100, 4400, 3800, 3200 }, 6, 500, 400 },
    { { 3200, 2800, 2400, 2000, 0, 0 },       4, 400, 200 },
    { { 2000, 1700, 1400,    0, 0, 0 },       3, 350,   0 },     // small rooms; never closer
};

static int hs_try_spot(const HsSpotTier* tier, int ignoreSlot, int* outX, int* outZ)
{
    // sin/cos of 16 directions, scaled by 256.
    static const int kDir[16][2] = {
        {256,0}, {237,98}, {181,181}, {98,237}, {0,256}, {-98,237}, {-181,181}, {-237,98},
        {-256,0}, {-237,-98}, {-181,-181}, {-98,-237}, {0,-256}, {98,-237}, {181,-181}, {237,-98},
    };

    const int px = g_playerEntity.scaMatrixData.localMatrix.t[0];
    const int pz = g_playerEntity.scaMatrixData.localMatrix.t[2];
    const int first = rand() & 15;

    for (int d = 0; d < tier->distCount; d++) {
        for (int k = 0; k < 16; k++) {
            const int* dir = kDir[(first + k * 5) & 15];
            const int x = px + dir[0] * tier->dist[d] / 256;
            const int z = pz + dir[1] * tier->dist[d] / 256;
            if (x < 0 || z < 0 || x > 32700 || z > 32700) { s_whyBounds++; continue; }
            if (!hs_in_walk_zone(x, z)) { s_whyZone++; continue; }

            int clear = 1;
            int steps = tier->dist[d] / tier->stepLen;
            if (steps < 4) steps = 4;
            for (int step = 1; step <= steps && clear; step++) {
                const int lx = px + (x - px) * step / steps;
                const int lz = pz + (z - pz) * step / steps;
                if (!hs_in_walk_zone(lx, lz)) { clear = 0; s_whyLineZone++; }
                else if (hs_point_blocked(lx, lz, tier->radius)) { clear = 0; s_whyBlocked++; }
            }
            for (int i = 0; i < 30 && clear; i++) {
                const Entity* e = &g_EnemiesList[i];
                if (i == ignoreSlot || (e->status_flags & 1) == 0 || e->health < 0) continue;
                const int dx = e->scaMatrixData.localMatrix.t[0] - x;
                const int dz = e->scaMatrixData.localMatrix.t[2] - z;
                if (dx > -700 && dx < 700 && dz > -700 && dz < 700) { clear = 0; s_whyEnemy++; }
            }
            if (clear) {
                *outX = x;
                *outZ = z;
                return 1;
            }
        }
    }
    return 0;
}

static int hs_find_spot(int ignoreSlot, int* outX, int* outZ)
{
    s_zonesMeaningful = 1;
    s_zonesMeaningful = hs_in_walk_zone(g_playerEntity.scaMatrixData.localMatrix.t[0],
                                        g_playerEntity.scaMatrixData.localMatrix.t[2]);
    s_whyZone = s_whyLineZone = s_whyBlocked = s_whyEnemy = s_whyBounds = 0;
    for (unsigned int t = 0; t < sizeof(kSpotTiers) / sizeof(kSpotTiers[0]); t++) {
        if (hs_try_spot(&kSpotTiers[t], ignoreSlot, outX, outZ)) {
            dbg_printf("[HIVESHOCK] spot found in tier %u: (%d, %d) player (%d, %d) stage %d room %d\n",
                       t, *outX, *outZ, g_playerEntity.scaMatrixData.localMatrix.t[0],
                       g_playerEntity.scaMatrixData.localMatrix.t[2], (int)g_stageId, (int)g_roomId);
            return 1;
        }
    }
    {
        // Raw collision answers around the player, to tell a wall from a bad query.
        const int px = g_playerEntity.scaMatrixData.localMatrix.t[0];
        const int pz = g_playerEntity.scaMatrixData.localMatrix.t[2];
        static const int kAxis[5][2] = { {0,0}, {700,0}, {-700,0}, {0,700}, {0,-700} };
        char buf[160];
        int n = 0;
        for (int i = 0; i < 5; i++) {
            const int r = hs_collides(px + kAxis[i][0], pz + kAxis[i][1]);
            const int z = hs_in_walk_zone(px + kAxis[i][0], pz + kAxis[i][1]);
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, " (%+d,%+d)=col %d zone %d",
                          kAxis[i][0], kAxis[i][1], r, z);
        }
        dbg_printf("[HIVESHOCK] probes:%s\n", buf);
    }
    dbg_printf("[HIVESHOCK] no spot: player (%d, %d) stage %d room %d zones %s; rejected: "
               "bounds %d, end-zone %d, line-zone %d, blocked %d, enemy %d\n",
               g_playerEntity.scaMatrixData.localMatrix.t[0],
               g_playerEntity.scaMatrixData.localMatrix.t[2], (int)g_stageId, (int)g_roomId,
               s_zonesMeaningful ? "used" : "ignored (placeholder)",
               s_whyBounds, s_whyZone, s_whyLineZone, s_whyBlocked, s_whyEnemy);
    return 0;
}

// ENTITY must be the entity being placed.
static void hs_place_entity(Entity* e, int x, int z)
{
    const int y = g_playerEntity.scaMatrixData.localMatrix.t[1];
    e->scaMatrixData.localMatrix.t[0] = x;
    e->scaMatrixData.localMatrix.t[1] = y;
    e->scaMatrixData.localMatrix.t[2] = z;
    e->position.x = (short)x;
    e->position.y = (short)y;
    e->position.z = (short)z;
    e->angle = (short)getAngleTowardsTarget(g_playerEntity.scaMatrixData.localMatrix.t[0],
                                            g_playerEntity.scaMatrixData.localMatrix.t[2]);
}

// The script-side half of an enemy, as cmd_enemy_set fills it.
static void hs_write_enemy(Entity* e, unsigned char id, int record)
{
    memset(e, 0, sizeof(Entity));
    memset(s_spawnMem[record], 0, sizeof(s_spawnMem[record]));
    memset(s_spawnHit[record], 0, sizeof(s_spawnHit[record]));
    e->status_flags = 1;
    e->id = id;
    e->behavior_flags = 0;
    e->timing_control = 1;
    e->pad_160[1] = 0x80;               // never snapshotted at a door
    e->death_event_id = 0xFF;
    e->Sca_info = g_scaDataTable[0];
    e->pSca_hit_data = (unsigned int)s_spawnHit[record];
}

static void hs_record_start(int record, int slot, int kind, int elite, const char* user,
                            int needsPlacement)
{
    HsSpawn* s = &s_spawns[record];
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->slot = slot;
    s->kind = kind;
    s->elite = elite;
    s->needsPlacement = needsPlacement;
    snprintf(s->user, sizeof(s->user), "%s", user);
}

// Once the type's own init has run (state left 0).
static void hs_tune(HsSpawn* s)
{
    if (s->tuned) return;
    Entity* e = &g_EnemiesList[s->slot];
    if (e->state == 0) return;
    s->tuned = 1;

    // The lab Tyrant's init parks it in the stasis pod (state 8) waiting for
    // the room script. Release it: state 1 behaviour 0, as its think code
    // does, with the ground shadow and look-at the release sequence turns on
    // (+0x179 bits 0 and 1).
    if (s->kind == HS_KIND_TYRANT && e->id == 12 && e->state == 8) {
        *(unsigned int*)&e->state = 0x00000101;
        ((unsigned char*)e)[0x179] |= 3;
    }
    if (s->elite && e->health > 0) {
        int health = (int)e->health * kKinds[s->kind].eliteHealth / 2;
        e->health = (short)(health > 3000 ? 3000 : health);
    }
}

static void hs_remove_slot(int slot)
{
    if (g_EnemiesList[slot].status_flags != 0) {
        g_EnemiesList[slot].status_flags = 0;
        if (g_enemy_count != 0) g_enemy_count--;
    }
}

// ---------------------------------------------------------------------------
// In-room spawn
// ---------------------------------------------------------------------------
static int hs_spawn_in_room(const HsWaiting* w, const Entity* donor)
{
    const int record = hs_free_record();
    const int slot = hs_free_slot();
    if (record < 0 || slot < 0) {
        dbg_printf("[HIVESHOCK] in-room spawn refused: no free %s\n", record < 0 ? "record" : "slot");
        return 0;
    }
    // zombie_update skips its state machine without this bit, and init (which
    // takes memory from g_loadDataDestPointer) must run inside the redirect.
    if ((g_message_flags & 0x0004) == 0) {
        dbg_printf("[HIVESHOCK] in-room spawn refused: message flag 0x0004 clear\n");
        return 0;
    }

    int x, z;
    if (!hs_find_spot(slot, &x, &z)) return 0;

    // Everything of the donor that is read after our memset.
    const unsigned char id = donor->id;
    const unsigned char soundGroup = (unsigned char)(donor->pad_160[1] & 0x70);
    const unsigned int animHeader = donor->animHeader;
    const unsigned int animBase = donor->animBase;
    const unsigned int modelHeader = donor->modelLoadBuffer - 0xc;
    const unsigned char joints = *(const unsigned char*)(animHeader + 4);
    if (joints == 0 || joints > HS_MAX_JOINTS ||
        joints * HS_JOINT_BYTES + 0x400 > HS_SPAWN_MEM) {
        dbg_printf("[HIVESHOCK] in-room spawn refused: donor has %u joints\n", joints);
        return 0;
    }

    Entity* savedEntity = ENTITY;
    void* savedDest = g_loadDataDestPointer;

    Entity* e = &g_EnemiesList[slot];
    ENTITY = e;
    hs_write_enemy(e, id, record);
    e->pad_160[1] |= soundGroup;
    e->animHeader = animHeader;
    e->animBase = animBase;
    e->modelLoadBuffer = modelHeader;
    hs_place_entity(e, x, z);
    g_enemy_count++;

    g_loadDataDestPointer = s_spawnMem[record];
    Entity_SetJoints(e, 0x7c);
    InitAnimStructure((void*)e->modelLoadBuffer);
    g_loadDataDestPointer = (void*)SetupJointStructures((unsigned int)g_loadDataDestPointer);
    if ((g_main_state_flags & MSF_MIRROR_ENABLE) != 0) {
        SetupEntityJointAnimation();
    }
    void (*update)(void) = (void (*)(void))enemies_update_functions_tbl[id];
    if (update != NULL) update();       // state 0: the type's own init

    const int overflow = (char*)g_loadDataDestPointer > (char*)s_spawnMem[record] + HS_SPAWN_MEM;
    g_loadDataDestPointer = savedDest;
    ENTITY = savedEntity;

    if (e->state == 0 || overflow) {
        dbg_printf("[HIVESHOCK] spawn of id %u failed (state %u, overflow %d)\n",
                   id, e->state, overflow);
        hs_remove_slot(slot);
        return 0;
    }
    hs_record_start(record, slot, w->kind, w->elite, w->user, 0);
    hs_tune(&s_spawns[record]);
    return 1;
}

// ---------------------------------------------------------------------------
// Room hooks
// ---------------------------------------------------------------------------
void hiveshock_room_leave(void)
{
    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        HsSpawn* s = &s_spawns[i];
        if (!s->used) continue;
        // An ambush that never got to appear goes back to the list.
        if (s->needsPlacement) hs_spawn_request(s->kind, s->elite, s->user, 1);
        hs_remove_slot(s->slot);
        s->used = 0;
    }
}

void hiveshock_room_loading(void)
{
    // room_set has just zeroed g_enemy_count: whatever we tracked is gone
    // (a load, a new game - the door path already cleared its own).
    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        if (s_spawns[i].used) g_EnemiesList[s_spawns[i].slot].status_flags = 0;
        s_spawns[i].used = 0;
    }
    s_cooldown = HS_ROOM_GRACE;
}

void hiveshock_room_ambush(void)
{
    if (!g_hiveShock.enabled || !g_hiveShock.enemySpawns) return;
    if (g_enemy_count != 0 || s_waitingCount == 0) return;
    if ((g_main_state_flags2 & MSF2_ATTRACT_DEMO) != 0) return;
    if (g_bSaturnMode) return;          // its model swaps are tied to rooms

    dbg_printf("[HIVESHOCK] ambush check: %d waiting, stage %d room %d\n", s_waitingCount,
               (int)g_stageId, (int)g_roomId);
    int kind = -1;
    int injected = 0;
    for (int i = 0; i < s_waitingCount && injected < HS_AMBUSH_SLOTS;) {
        const HsWaiting* w = &s_waiting[i];
        // One kind per room: the loader shares a model between neighbours only.
        if (kKinds[w->kind].ambushMax == 0 || (kind >= 0 && w->kind != kind)) { i++; continue; }
        if (injected >= kKinds[w->kind].ambushMax) break;
        const int record = hs_free_record();
        const int slot = injected;
        if (record < 0 || g_EnemiesList[slot].status_flags != 0) break;
        kind = w->kind;
        hs_write_enemy(&g_EnemiesList[slot], kKinds[kind].ids[0], record);
        hs_record_start(record, slot, kind, w->elite, w->user, 1);
        g_enemy_count++;
        injected++;
        hs_waiting_remove(i);
    }
}

// ---------------------------------------------------------------------------
// Per frame
// ---------------------------------------------------------------------------
// Before update_entities, every gameplay frame: ambushers get their place
// before their first update.
void hs_spawn_place_ambushers(void)
{
    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        HsSpawn* s = &s_spawns[i];
        if (!s->used || !s->needsPlacement) continue;
        Entity* e = &g_EnemiesList[s->slot];
        int x, z;
        if (hs_find_spot(s->slot, &x, &z)) {
            Entity* savedEntity = ENTITY;
            ENTITY = e;
            hs_place_entity(e, x, z);
            ENTITY = savedEntity;
            s->needsPlacement = 0;
            hs_bubble_add(s->user, "WAS WAITING FOR YOU!", HS_COL_RED, 90);
        } else {
            dbg_printf("[HIVESHOCK] ambush of kind %d found no spot, back to the list\n", s->kind);
            hs_spawn_request(s->kind, s->elite, s->user, 1);
            hs_remove_slot(s->slot);
            s->used = 0;
        }
    }
}

void hs_spawn_update(int playerReady)
{
    const int playerY = g_playerEntity.scaMatrixData.localMatrix.t[1];
    if (playerY == s_lastPlayerY) {
        if (s_stableFrames < 1000) s_stableFrames++;
    } else {
        s_stableFrames = 0;
        s_lastPlayerY = playerY;
    }

    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        HsSpawn* s = &s_spawns[i];
        if (!s->used) continue;
        const Entity* e = &g_EnemiesList[s->slot];
        if (e->status_flags == 0) {         // a room script took the slot back
            s->used = 0;
            continue;
        }
        hs_tune(s);
        if (e->health >= 0) {
            s->deadFrames = 0;
        } else if (!s->reported && ++s->deadFrames >= HS_KILL_FRAMES) {
            s->reported = 1;
            char json[160];
            snprintf(json, sizeof(json),
                     "{\"event\":\"viewer_enemy_killed\",\"user\":\"%s\",\"enemy\":\"%s\"}",
                     s->user, kKinds[s->kind].name);
            hs_event_send(json);
        }
    }

    if (s_cooldown > 0) {
        s_cooldown--;
        return;
    }
    if (!playerReady || !g_hiveShock.enemySpawns || s_waitingCount == 0) return;
    if (s_stableFrames < HS_STABLE_FRAMES) return;      // on stairs: wait for a level floor

    for (int i = 0; i < s_waitingCount; i++) {
        const Entity* donor = hs_find_donor(s_waiting[i].kind);
        if (donor == NULL) continue;
        if (hs_spawn_in_room(&s_waiting[i], donor)) {
            hs_waiting_remove(i);
            s_cooldown = HS_SPAWN_GAP;
        } else {
            s_cooldown = HS_RETRY_FRAMES;   // no spot yet: look again in a moment, not every frame
        }
        return;
    }

    // Nothing here can host the oldest unannounced request: say it is waiting.
    for (int i = 0; i < s_waitingCount; i++) {
        if (s_waiting[i].announced) continue;
        s_waiting[i].announced = 1;
        dbg_printf("[HIVESHOCK] no donor for kind %d in stage %d room %d, waiting for an ambush\n",
                   s_waiting[i].kind, (int)g_stageId, (int)g_roomId);
        char text[40];
        snprintf(text, sizeof(text), "A %s IS WAITING FOR YOU...", kKinds[s_waiting[i].kind].name);
        hs_bubble_add(s_waiting[i].user, text, HS_COL_RED, 120);
        s_cooldown = HS_SPAWN_GAP;
        return;
    }
}

int hs_spawn_owner(int slot, const char** user, const char** kind)
{
    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        const HsSpawn* s = &s_spawns[i];
        if (!s->used || s->slot != slot) continue;
        *user = s->user;
        *kind = kKinds[s->kind].name;
        return 1;
    }
    return 0;
}

// "clear_enemies": the streamer's way out.
void hs_spawn_clear(void)
{
    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        if (!s_spawns[i].used) continue;
        hs_remove_slot(s_spawns[i].slot);
        s_spawns[i].used = 0;
    }
    s_waitingCount = 0;
}

int hs_spawn_waiting_count(void)
{
    return s_waitingCount;
}

// ---------------------------------------------------------------------------
// Bubbles over viewer enemies
// ---------------------------------------------------------------------------
static int hs_project(int x, int y, int z, int* sx, int* sy)
{
    int savedM[9];
    int savedT[3];
    memcpy(savedM, g_fixedPointPipeMatrix, sizeof(savedM));
    memcpy(savedT, g_fixedPointPipeTranslation, sizeof(savedT));

    GetMatrixTranslation(&g_RoomCameraData);
    SetGlobalScaledRotationMatrix(&g_RoomCameraData);

    SVECTOR v;
    v.x = (short)x;
    v.y = (short)y;
    v.z = (short)z;
    v.pad = 0;
    int xy = 0;
    const int depth = ProjectEffectSprite(&v, &xy);

    memcpy(g_fixedPointPipeMatrix, savedM, sizeof(savedM));
    memcpy(g_fixedPointPipeTranslation, savedT, sizeof(savedT));

    if (depth <= 0) return 0;
    *sx = (short)(xy & 0xFFFF);
    *sy = (short)((unsigned int)xy >> 16);
    return 1;
}

void hs_spawn_draw(void)
{
    for (int i = 0; i < HS_MAX_SPAWNS; i++) {
        const HsSpawn* s = &s_spawns[i];
        if (!s->used || s->needsPlacement || s->user[0] == '\0') continue;
        const Entity* e = &g_EnemiesList[s->slot];
        if (e->status_flags == 0 || e->health < 0 || e->has_enter_switch_zone == 0) continue;
        const int* t = e->scaMatrixData.localMatrix.t;
        int sx, sy;
        if (!hs_project(t[0], t[1] - kKinds[s->kind].headHeight, t[2], &sx, &sy)) continue;
        if (sx < -20 || sx > 340 || sy < -40 || sy > 260) continue;
        hs_label_draw(sx, sy - 4, s->user,
                      (s->elite || kKinds[s->kind].boss) ? HS_COL_RED : HS_COL_YELLOW);
    }
}
