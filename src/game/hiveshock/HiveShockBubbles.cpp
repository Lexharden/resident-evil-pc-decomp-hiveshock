// HiveShockBubbles.cpp - the text bubbles that say who sent an effect.
// Port-added, no original address.
//
// A bubble is the viewer's name (yellow) over the effect (in the effect's
// colour), on a dark translucent box. Player bubbles float over the player's
// head and stack upward, newest lowest; banners sit at the top of the screen.
// The head is projected with the effect system's own pipe (the room camera in
// the fixed-point matrix, then ProjectEffectSprite), the same way the blood
// and spark billboards find the screen.
#include "HiveShockInternal.h"

#include "../../Globals.h"

#include <cstdio>
#include <cstring>

extern void SetGlobalScaledRotationMatrix(MATRIX* m);    // GteMatrix.cpp 0x0040a9e0
extern void GetMatrixTranslation(MATRIX* m);             // GteMatrix.cpp 0x0040a9c0
extern int  ProjectEffectSprite(SVECTOR* world, int* outxy);   // GteMatrix.cpp 0x0040aa50

#define HS_MAX_BUBBLES      8
#define HS_MAX_SHOWN        3       // per anchor
#define HS_TEXT_LEN         40
#define HS_HEAD_HEIGHT      2000    // world units above the player's origin (y is up-negative)
#define HS_LINE_PITCH       10
#define HS_PAD              4
#define HS_BOX_DEPTH        20      // draw_rect blend: depth 820, after the 3D pass, behind the 4xx text

struct HsBubble {
    int           active;
    int           anchor;
    int           frames;
    unsigned char colour;
    char          user[HS_USER_LEN];
    char          text[HS_TEXT_LEN];
    unsigned int  serial;           // order of arrival, for stacking
};

static HsBubble     s_bubbles[HS_MAX_BUBBLES];
static unsigned int s_serial = 0;

void hs_bubble_add(int anchor, const char* user, const char* text, unsigned char colour,
                   int frames)
{
    if (!g_hiveShock.bubbles) return;

    // A free slot, else the oldest one.
    HsBubble* slot = NULL;
    for (int i = 0; i < HS_MAX_BUBBLES; i++) {
        if (!s_bubbles[i].active) { slot = &s_bubbles[i]; break; }
    }
    if (slot == NULL) {
        slot = &s_bubbles[0];
        for (int i = 1; i < HS_MAX_BUBBLES; i++) {
            if (s_bubbles[i].serial < slot->serial) slot = &s_bubbles[i];
        }
    }

    slot->active = 1;
    slot->anchor = anchor;
    slot->frames = frames;
    slot->colour = colour;
    snprintf(slot->user, sizeof(slot->user), "%s", user != NULL ? user : "");
    snprintf(slot->text, sizeof(slot->text), "%s", text != NULL ? text : "");
    slot->serial = ++s_serial;
}

void hs_bubbles_clear(void)
{
    for (int i = 0; i < HS_MAX_BUBBLES; i++) s_bubbles[i].active = 0;
}

// World point -> 320x240 screen. 0 when it is behind the camera.
static int hs_project(int x, int y, int z, int* sx, int* sy)
{
    // The pipe is shared with the effect system and the Tyrant's trail, which
    // both load it before use; it is put back all the same.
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

static void hs_box(int x, int y, int w, int h)
{
    RectDrawDesc d;
    d.x = (short)(x - g_ScreenOffsetX);
    d.y = (short)(y - g_ScreenOffsetY);
    d.w = (short)w;
    d.h = (short)h;
    d.textureId = 0x70000000;       // variant 3: semi-transparent black
    d.r = 0;
    d.g = 150;                      // -> alpha 150
    d.b = 0;
    draw_rect(&d, HS_BOX_DEPTH, 1);
}

static void hs_print(int x, int y, unsigned char colour, const char* text)
{
    snprintf(PRINT_TEXT_BUFFER, sizeof(PRINT_TEXT_BUFFER), "%s", text);
    PrintText8x8((short)x, (short)y, colour, 0);
}

static int hs_bubble_width(const HsBubble* b)
{
    int chars = (int)strlen(b->text);
    const int userChars = (int)strlen(b->user);
    if (userChars > chars) chars = userChars;
    return chars * 8 + 2 * HS_PAD;
}

static int hs_bubble_height(const HsBubble* b)
{
    return (b->user[0] != '\0' ? 2 : 1) * HS_LINE_PITCH + 2 * HS_PAD - 2;
}

// Draws `b` with its top-left at (x, y), clamped to the screen.
static void hs_bubble_draw_at(const HsBubble* b, int x, int y, int tailX)
{
    const int w = hs_bubble_width(b);
    const int h = hs_bubble_height(b);
    x = x < 2 ? 2 : (x > 318 - w ? 318 - w : x);
    y = y < 2 ? 2 : (y > 238 - h ? 238 - h : y);

    hs_box(x, y, w, h);
    if (tailX >= 0) {
        const int tx = tailX < x + 4 ? x + 4 : (tailX > x + w - 8 ? x + w - 8 : tailX);
        hs_box(tx, y + h, 4, 3);
    }

    int ty = y + HS_PAD;
    if (b->user[0] != '\0') {
        hs_print(x + HS_PAD, ty, HS_COL_YELLOW, b->user);
        ty += HS_LINE_PITCH;
    }
    hs_print(x + HS_PAD, ty, b->colour, b->text);
}

// The newest `HS_MAX_SHOWN` bubbles of one anchor, newest first.
static int hs_collect(int anchor, const HsBubble** out)
{
    const HsBubble* all[HS_MAX_BUBBLES];
    int n = 0;
    for (int i = 0; i < HS_MAX_BUBBLES; i++) {
        const HsBubble* b = &s_bubbles[i];
        if (b->active && b->anchor == anchor) all[n++] = b;
    }
    // Newest first (a handful of entries: insertion sort).
    for (int i = 1; i < n; i++) {
        const HsBubble* b = all[i];
        int at = i;
        while (at > 0 && all[at - 1]->serial < b->serial) {
            all[at] = all[at - 1];
            at--;
        }
        all[at] = b;
    }
    if (n > HS_MAX_SHOWN) n = HS_MAX_SHOWN;
    for (int i = 0; i < n; i++) out[i] = all[i];
    return n;
}

void hs_bubbles_draw(void)
{
    // Age everything first, so a bubble never outlives its frames even while
    // it cannot be drawn.
    for (int i = 0; i < HS_MAX_BUBBLES; i++) {
        if (s_bubbles[i].active && --s_bubbles[i].frames <= 0) s_bubbles[i].active = 0;
    }
    if (!g_hiveShock.bubbles) {
        hs_bubbles_clear();
        return;
    }
    // Flat-colour screens (fades to black, the death screen) have no world.
    if ((g_main_state_flags & (MSF_SCREEN_STANDALONE | MSF_MENU_ACTIVE)) != 0) return;

    const HsBubble* list[HS_MAX_SHOWN];

    // Banners: top centre, stacked downward, newest on top.
    int n = hs_collect(HS_ANCHOR_BANNER, list);
    int y = 8;
    for (int i = 0; i < n; i++) {
        const int w = hs_bubble_width(list[i]);
        hs_bubble_draw_at(list[i], 160 - w / 2, y, -1);
        y += hs_bubble_height(list[i]) + 4;
    }

    // Player bubbles: over the head, stacked upward, newest lowest. Without a
    // projection (head behind the camera) they join the banners' column.
    n = hs_collect(HS_ANCHOR_PLAYER, list);
    if (n == 0) return;

    int sx = 0, sy = 0;
    const int* t = g_playerEntity.scaMatrixData.localMatrix.t;
    if (hs_project(t[0], t[1] - HS_HEAD_HEIGHT, t[2], &sx, &sy)) {
        int bottom = sy - 6;
        for (int i = 0; i < n; i++) {
            const int w = hs_bubble_width(list[i]);
            const int h = hs_bubble_height(list[i]);
            hs_bubble_draw_at(list[i], sx - w / 2, bottom - h, i == 0 ? sx : -1);
            bottom -= h + 4;
        }
    } else {
        for (int i = 0; i < n; i++) {
            const int w = hs_bubble_width(list[i]);
            hs_bubble_draw_at(list[i], 160 - w / 2, y, -1);
            y += hs_bubble_height(list[i]) + 4;
        }
    }
}
