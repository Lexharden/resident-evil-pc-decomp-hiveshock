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
// Bubbles (HiveShockBubbles.cpp)
// ---------------------------------------------------------------------------
enum {
    HS_ANCHOR_PLAYER = 0,       // over the player's head
    HS_ANCHOR_BANNER,           // top of the screen
};

// PrintText8x8 colour bytes (high nibble brightness, low nibble tint).
#define HS_COL_WHITE   0x00
#define HS_COL_GREEN   0x01
#define HS_COL_RED     0x02
#define HS_COL_GREY    0x03
#define HS_COL_YELLOW  0x04

// `user` may be NULL or "" (then only `text` is shown).
void hs_bubble_add(int anchor, const char* user, const char* text, unsigned char colour,
                   int frames);
void hs_bubbles_clear(void);
void hs_bubbles_draw(void);
