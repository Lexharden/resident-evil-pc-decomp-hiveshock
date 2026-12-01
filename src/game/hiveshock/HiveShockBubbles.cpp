// HiveShockBubbles.cpp - the text boxes that say who sent something.
// Port-added, no original address.
//
// Dark translucent boxes: banners at the top of the screen (name over text) and
// the name label over each viewer-sent enemy (HiveShockSpawn.cpp). The
// player's own effects deliberately show no text.
#include "HiveShockInternal.h"

#include "../../Globals.h"

#include <cstdio>
#include <cstring>

#define HS_MAX_BUBBLES      8
#define HS_MAX_SHOWN        3       // per anchor
#define HS_TEXT_LEN         40
#define HS_LINE_PITCH       10
#define HS_PAD              4
#define HS_BOX_DEPTH        20      // draw_rect blend: depth 820, after the 3D pass, behind the 4xx text

struct HsBubble {
    int           active;
    int           frames;
    unsigned char colour;
    char          user[HS_USER_LEN];
    char          text[HS_TEXT_LEN];
    unsigned int  serial;           // order of arrival, for stacking
};

static HsBubble     s_bubbles[HS_MAX_BUBBLES];
static unsigned int s_serial = 0;

void hs_bubble_add(const char* user, const char* text, unsigned char colour, int frames)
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

static void hs_box(int x, int y, int w, int h)
{
    RectDrawDesc d;
    d.x = (short)(x - g_ScreenOffsetX);
    d.y = (short)(y - g_ScreenOffsetY);
    d.w = (short)w;
    d.h = (short)h;
    d.textureId = 0x60000000;       // variant 3: semi-transparent black
    d.r = 0;
    d.g = 150;                      // -> alpha 150
    d.b = 0;
    draw_rect(&d, HS_BOX_DEPTH, 1);
}

void hs_screen_dim(int alpha)
{
    RectDrawDesc d;
    d.x = (short)(0 - g_ScreenOffsetX);
    d.y = (short)(0 - g_ScreenOffsetY);
    d.w = 320;
    d.h = 240;
    d.textureId = 0x60000000;       // variant 3: semi-transparent black
    d.r = 0;
    d.g = (unsigned char)alpha;
    d.b = 0;
    draw_rect(&d, HS_BOX_DEPTH + 1, 1);     // behind the banners' boxes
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
static void hs_bubble_draw_at(const HsBubble* b, int x, int y)
{
    const int w = hs_bubble_width(b);
    const int h = hs_bubble_height(b);
    x = x < 2 ? 2 : (x > 318 - w ? 318 - w : x);
    y = y < 2 ? 2 : (y > 238 - h ? 238 - h : y);

    hs_box(x, y, w, h);

    int ty = y + HS_PAD;
    if (b->user[0] != '\0') {
        hs_print(x + HS_PAD, ty, HS_COL_YELLOW, b->user);
        ty += HS_LINE_PITCH;
    }
    hs_print(x + HS_PAD, ty, b->colour, b->text);
}

// The newest `HS_MAX_SHOWN` boxes, newest first.
static int hs_collect(const HsBubble** out)
{
    const HsBubble* all[HS_MAX_BUBBLES];
    int n = 0;
    for (int i = 0; i < HS_MAX_BUBBLES; i++) {
        const HsBubble* b = &s_bubbles[i];
        if (b->active) all[n++] = b;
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

    // Top centre, stacked downward, newest on top.
    const int n = hs_collect(list);
    int y = 8;
    for (int i = 0; i < n; i++) {
        const int w = hs_bubble_width(list[i]);
        hs_bubble_draw_at(list[i], 160 - w / 2, y);
        y += hs_bubble_height(list[i]) + 4;
    }
}

void hs_label_draw(int x, int bottom, const char* user, unsigned char colour)
{
    const int w = (int)strlen(user) * 8 + 2 * HS_PAD;
    const int h = 8 + 2 * HS_PAD - 1;
    int left = x - w / 2;
    int top = bottom - h - 3;
    left = left < 2 ? 2 : (left > 318 - w ? 318 - w : left);
    top = top < 2 ? 2 : (top > 235 - h ? 235 - h : top);

    hs_box(left, top, w, h);
    int tail = x - 2;
    tail = tail < left + 2 ? left + 2 : (tail > left + w - 6 ? left + w - 6 : tail);
    hs_box(tail, top + h, 4, 3);
    hs_print(left + HS_PAD, top + HS_PAD, colour, user);
}
