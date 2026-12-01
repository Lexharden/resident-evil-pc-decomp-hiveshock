// HiveShockBridge.cpp - the network half of the HiveShock bridge: the command
// listener, the JSON-line reader, the command queue and the event sender.
// Port-added, no original address. See HiveShock.h for the protocol.
//
// Nothing here touches game state: commands only go into a queue, which
// HiveShockEffects.cpp drains on the game task when the player can take them.
#include "HiveShockInternal.h"

#include "../../DebugPrint.h"
#include "../../platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

HiveShockSettings g_hiveShock = {
    0,      // enabled
    0,      // allowLan
    43000,  // port
    43002,  // eventPort
    1,      // bubbles
    1,      // enemySpawns
    1,      // lethal
    1,      // deleteSave
};

// ---------------------------------------------------------------------------
// Tuning
// ---------------------------------------------------------------------------
#define HS_MAX_CLIENTS      8       // HiveShock opens one connection per command
#define HS_LINE_MAX         1024    // a longer line drops the connection
#define HS_CLIENT_IDLE_MS   10000   // a silent connection is closed after this
#define HS_QUEUE_LEN        32      // queued commands; the newest is refused beyond it
#define HS_EVENT_LEN        16      // queued events; the oldest is dropped beyond it
#define HS_EVENT_LINE       256
#define HS_RETRY_MS         3000    // listener / event link retry interval
#define HS_ACTIVE_MS        30000   // "ACTIVE" status window after a command

static const char kEventHost[] = "127.0.0.1";   // HiveShock only listens on loopback

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
struct HsClient {
    int   sock;
    int   len;
    DWORD lastMs;
    char  buf[HS_LINE_MAX];
};

static int      s_listener = PLAT_SOCKET_NONE;
static int      s_listenPort = 0;       // what the open listener was opened with
static int      s_listenLan = 0;
static int      s_listenFailed = 0;
static DWORD    s_listenRetryMs = 0;
static HsClient s_clients[HS_MAX_CLIENTS];
static int      s_clientsInit = 0;
static DWORD    s_lastCommandMs = 0;
static int      s_haveCommand = 0;

static HsCommand s_queue[HS_QUEUE_LEN];
static int       s_queueHead = 0;
static int       s_queueCount = 0;

static char  s_events[HS_EVENT_LEN][HS_EVENT_LINE];
static int   s_eventHead = 0;
static int   s_eventCount = 0;
static int   s_eventSent = 0;               // bytes of the head line already sent
static int   s_eventSock = PLAT_SOCKET_NONE;
static int   s_eventConnected = 0;
static DWORD s_eventRetryMs = 0;
static int   s_eventPortOpen = 0;

// ---------------------------------------------------------------------------
// Command queue
// ---------------------------------------------------------------------------
void hs_queue_push(const HsCommand* cmd)
{
    if (s_queueCount >= HS_QUEUE_LEN) {
        dbg_printf("[HIVESHOCK] queue full, dropped '%s'\n", cmd->action);
        return;
    }
    s_queue[(s_queueHead + s_queueCount) % HS_QUEUE_LEN] = *cmd;
    s_queueCount++;
}

int hs_queue_peek(HsCommand* out)
{
    if (s_queueCount == 0) return 0;
    *out = s_queue[s_queueHead];
    return 1;
}

void hs_queue_drop(void)
{
    if (s_queueCount == 0) return;
    s_queueHead = (s_queueHead + 1) % HS_QUEUE_LEN;
    s_queueCount--;
}

int hiveshock_pending_count(void)
{
    return s_queueCount;
}

// ---------------------------------------------------------------------------
// JSON - just enough for one flat object per line. Nested values are skipped;
// strings are reduced to ASCII (anything else becomes '?', which the name
// sanitiser then drops).
// ---------------------------------------------------------------------------
struct JsCursor {
    const char* p;
};

static void js_ws(JsCursor* c)
{
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') c->p++;
}

static int js_string(JsCursor* c, char* out, int outSize)
{
    js_ws(c);
    if (*c->p != '"') return 0;
    c->p++;
    int n = 0;
    while (*c->p != '\0' && *c->p != '"') {
        char ch = *c->p++;
        if (ch == '\\') {
            const char e = *c->p;
            if (e == '\0') return 0;
            c->p++;
            switch (e) {
            case 'n': ch = ' '; break;
            case 't': ch = ' '; break;
            case 'r': ch = ' '; break;
            case 'b': case 'f': ch = ' '; break;
            case 'u': {
                unsigned int code = 0;
                for (int i = 0; i < 4; i++) {
                    const char h = *c->p;
                    unsigned int v;
                    if (h >= '0' && h <= '9') v = (unsigned int)(h - '0');
                    else if (h >= 'a' && h <= 'f') v = (unsigned int)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v = (unsigned int)(h - 'A' + 10);
                    else return 0;
                    code = code * 16 + v;
                    c->p++;
                }
                ch = (code >= 0x20 && code < 0x7F) ? (char)code : '?';
                break;
            }
            default: ch = e; break;    // \" \\ \/
            }
        } else if ((unsigned char)ch >= 0x80) {
            ch = '?';                   // a UTF-8 byte
        }
        if (n < outSize - 1) out[n++] = ch;
    }
    if (*c->p != '"') return 0;
    c->p++;
    out[n] = '\0';
    return 1;
}

static int js_skip_value(JsCursor* c, int depth);

static int js_number(JsCursor* c, double* out)
{
    js_ws(c);
    char* end = NULL;
    const double v = strtod(c->p, &end);
    if (end == c->p) return 0;
    c->p = end;
    *out = v;
    return 1;
}

static int js_skip_value(JsCursor* c, int depth)
{
    js_ws(c);
    if (depth > 8) return 0;
    const char ch = *c->p;
    if (ch == '"') {
        char scratch[8];
        return js_string(c, scratch, sizeof(scratch));
    }
    if (ch == '{' || ch == '[') {
        const char close = (ch == '{') ? '}' : ']';
        c->p++;
        js_ws(c);
        if (*c->p == close) { c->p++; return 1; }
        for (;;) {
            if (ch == '{') {
                char key[8];
                if (!js_string(c, key, sizeof(key))) return 0;
                js_ws(c);
                if (*c->p != ':') return 0;
                c->p++;
            }
            if (!js_skip_value(c, depth + 1)) return 0;
            js_ws(c);
            if (*c->p == ',') { c->p++; continue; }
            if (*c->p == close) { c->p++; return 1; }
            return 0;
        }
    }
    if (strncmp(c->p, "true", 4) == 0)  { c->p += 4; return 1; }
    if (strncmp(c->p, "false", 5) == 0) { c->p += 5; return 1; }
    if (strncmp(c->p, "null", 4) == 0)  { c->p += 4; return 1; }
    double unused;
    return js_number(c, &unused);
}

static int js_round(double v)
{
    if (v > 1000000.0) return 1000000;
    if (v < -1000000.0) return -1000000;
    return (int)(v < 0 ? v - 0.5 : v + 0.5);
}

// Effect ids: lower case, [a-z0-9_].
static void hs_clean_action(const char* in, char* out, int outSize)
{
    int n = 0;
    for (; *in != '\0' && n < outSize - 1; in++) {
        char ch = *in;
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_') out[n++] = ch;
    }
    out[n] = '\0';
}

// Viewer names: upper case and only what the 8x8 font is sure to have (the
// menus never print lower case), at most 16 characters.
static void hs_clean_user(const char* in, char* out, int outSize)
{
    int n = 0;
    for (; *in != '\0' && n < outSize - 1; in++) {
        char ch = *in;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        const int ok = (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                       ch == '_' || ch == '-' || ch == '.' || ch == '!' || ch == ' ';
        if (!ok) continue;
        if (ch == ' ' && (n == 0 || out[n - 1] == ' ')) continue;
        out[n++] = ch;
    }
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

static int hs_parse_line(const char* line, HsCommand* cmd)
{
    memset(cmd, 0, sizeof(*cmd));
    JsCursor c = { line };
    js_ws(&c);
    if (*c.p != '{') return 0;
    c.p++;
    js_ws(&c);
    if (*c.p == '}') return 0;

    char action[64] = "";
    char user[64] = "";
    for (;;) {
        char key[24];
        if (!js_string(&c, key, sizeof(key))) return 0;
        js_ws(&c);
        if (*c.p != ':') return 0;
        c.p++;
        js_ws(&c);

        double num;
        if (strcmp(key, "action") == 0) {
            if (!js_string(&c, action, sizeof(action))) return 0;
        } else if (strcmp(key, "user") == 0) {
            if (*c.p == '"') {
                if (!js_string(&c, user, sizeof(user))) return 0;
            } else if (!js_skip_value(&c, 0)) {
                return 0;
            }
        } else if ((strcmp(key, "value") == 0 || strcmp(key, "seconds") == 0 ||
                    strcmp(key, "duration") == 0 || strcmp(key, "count") == 0) &&
                   *c.p != '"' && *c.p != '{' && *c.p != '[' && js_number(&c, &num)) {
            if (key[0] == 'v') { cmd->value = js_round(num); cmd->hasValue = 1; }
            else if (key[0] == 'c') cmd->count = js_round(num);
            else cmd->seconds = js_round(num);
        } else if (!js_skip_value(&c, 0)) {
            return 0;
        }

        js_ws(&c);
        if (*c.p == ',') { c.p++; continue; }
        if (*c.p == '}') break;
        return 0;
    }

    hs_clean_action(action, cmd->action, sizeof(cmd->action));
    hs_clean_user(user, cmd->user, sizeof(cmd->user));
    return cmd->action[0] != '\0';
}

static void hs_handle_line(char* line)
{
    // Tolerate a stray CR from a CRLF sender.
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = '\0';
    if (n == 0) return;

    HsCommand cmd;
    if (!hs_parse_line(line, &cmd)) {
        dbg_printf("[HIVESHOCK] ignored line: %.80s\n", line);
        return;
    }
    dbg_printf("[HIVESHOCK] <- %s value=%d user=%s\n", cmd.action, cmd.value, cmd.user);
    s_lastCommandMs = plat_time_ms();
    s_haveCommand = 1;
    hs_queue_push(&cmd);
}

// ---------------------------------------------------------------------------
// Listener and clients
// ---------------------------------------------------------------------------
static void hs_client_close(HsClient* cl)
{
    plat_net_close(cl->sock);
    cl->sock = PLAT_SOCKET_NONE;
    cl->len = 0;
}

static void hs_close_listener(void)
{
    for (int i = 0; i < HS_MAX_CLIENTS; i++) {
        if (s_clients[i].sock != PLAT_SOCKET_NONE) hs_client_close(&s_clients[i]);
    }
    if (s_listener != PLAT_SOCKET_NONE) {
        plat_net_close(s_listener);
        s_listener = PLAT_SOCKET_NONE;
        dbg_printf("[HIVESHOCK] listener closed\n");
    }
}

static void hs_update_listener(DWORD now)
{
    const int want = g_hiveShock.enabled != 0;
    const int lan = g_hiveShock.allowLan != 0;

    if (s_listener != PLAT_SOCKET_NONE &&
        (!want || s_listenPort != g_hiveShock.port || s_listenLan != lan)) {
        hs_close_listener();
        s_listenFailed = 0;
    }
    if (!want) {
        s_listenFailed = 0;
        return;
    }
    if (s_listener != PLAT_SOCKET_NONE) return;
    if (s_listenFailed && (int)(now - s_listenRetryMs) < HS_RETRY_MS) return;

    s_listener = plat_net_listen(g_hiveShock.port, lan ? TRUE : FALSE);
    if (s_listener == PLAT_SOCKET_NONE) {
        if (!s_listenFailed) {
            dbg_printf("[HIVESHOCK] cannot listen on port %d\n", g_hiveShock.port);
        }
        s_listenFailed = 1;
        s_listenRetryMs = now;
        return;
    }
    s_listenFailed = 0;
    s_listenPort = g_hiveShock.port;
    s_listenLan = lan;
    dbg_printf("[HIVESHOCK] listening on %s:%d\n", lan ? "0.0.0.0" : "127.0.0.1",
               g_hiveShock.port);
}

static void hs_update_clients(DWORD now)
{
    if (s_listener == PLAT_SOCKET_NONE) return;

    // New connections. Beyond the slots, a connection is refused outright
    // rather than left to fill the backlog.
    for (int guard = 0; guard < HS_MAX_CLIENTS; guard++) {
        const int sock = plat_net_accept(s_listener);
        if (sock == PLAT_SOCKET_NONE) break;
        HsClient* slot = NULL;
        for (int i = 0; i < HS_MAX_CLIENTS; i++) {
            if (s_clients[i].sock == PLAT_SOCKET_NONE) { slot = &s_clients[i]; break; }
        }
        if (slot == NULL) {
            plat_net_close(sock);
            continue;
        }
        slot->sock = sock;
        slot->len = 0;
        slot->lastMs = now;
    }

    for (int i = 0; i < HS_MAX_CLIENTS; i++) {
        HsClient* cl = &s_clients[i];
        if (cl->sock == PLAT_SOCKET_NONE) continue;

        int closed = 0;
        for (int reads = 0; reads < 4; reads++) {
            const int room = HS_LINE_MAX - 1 - cl->len;
            if (room <= 0) {
                dbg_printf("[HIVESHOCK] line too long, connection dropped\n");
                closed = 1;
                cl->len = 0;
                break;
            }
            const int n = plat_net_recv(cl->sock, cl->buf + cl->len, room);
            if (n == 0) break;
            if (n < 0) { closed = 1; break; }
            cl->len += n;
            cl->lastMs = now;

            // Hand over every complete line.
            int start = 0;
            for (int k = 0; k < cl->len; k++) {
                if (cl->buf[k] == '\n') {
                    cl->buf[k] = '\0';
                    hs_handle_line(cl->buf + start);
                    start = k + 1;
                }
            }
            if (start > 0) {
                memmove(cl->buf, cl->buf + start, (size_t)(cl->len - start));
                cl->len -= start;
            }
        }

        if (closed) {
            // A last line the sender did not terminate still counts.
            if (cl->len > 0) {
                cl->buf[cl->len] = '\0';
                hs_handle_line(cl->buf);
            }
            hs_client_close(cl);
        } else if ((int)(now - cl->lastMs) > HS_CLIENT_IDLE_MS) {
            hs_client_close(cl);
        }
    }
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------
void hs_event_send(const char* json)
{
    if (!g_hiveShock.enabled) return;
    if (s_eventCount >= HS_EVENT_LEN) {
        // Keep the newest: drop the oldest line that has not started sending.
        if (s_eventSent != 0) return;
        s_eventHead = (s_eventHead + 1) % HS_EVENT_LEN;
        s_eventCount--;
    }
    char* line = s_events[(s_eventHead + s_eventCount) % HS_EVENT_LEN];
    snprintf(line, HS_EVENT_LINE, "%s\n", json);
    s_eventCount++;
    dbg_printf("[HIVESHOCK] -> %s\n", json);
}

static void hs_event_close(void)
{
    if (s_eventSock != PLAT_SOCKET_NONE) plat_net_close(s_eventSock);
    s_eventSock = PLAT_SOCKET_NONE;
    s_eventConnected = 0;
    s_eventSent = 0;        // the line is sent again whole on the next link
}

static void hs_update_events(DWORD now)
{
    if (!g_hiveShock.enabled) {
        hs_event_close();
        s_eventCount = 0;
        s_eventHead = 0;
        return;
    }
    if (s_eventSock != PLAT_SOCKET_NONE && s_eventPortOpen != g_hiveShock.eventPort) {
        hs_event_close();
    }
    if (s_eventCount == 0 && s_eventSock == PLAT_SOCKET_NONE) return;

    if (s_eventSock == PLAT_SOCKET_NONE) {
        if ((int)(now - s_eventRetryMs) < HS_RETRY_MS) return;
        s_eventRetryMs = now;
        s_eventSock = plat_net_connect_start(kEventHost, g_hiveShock.eventPort);
        s_eventPortOpen = g_hiveShock.eventPort;
        s_eventConnected = 0;
        if (s_eventSock == PLAT_SOCKET_NONE) return;
    }

    if (!s_eventConnected) {
        const int r = plat_net_connect_poll(s_eventSock);
        if (r < 0) { hs_event_close(); return; }
        if (r == 0) {
            if ((int)(now - s_eventRetryMs) > HS_RETRY_MS) hs_event_close();
            return;
        }
        s_eventConnected = 1;
    }

    // HiveShock never writes on this link; a read of -1 means it went away.
    char sink[64];
    if (plat_net_recv(s_eventSock, sink, sizeof(sink)) < 0) {
        hs_event_close();
        s_eventRetryMs = now;
        return;
    }

    while (s_eventCount > 0) {
        const char* line = s_events[s_eventHead];
        const int len = (int)strlen(line);
        const int n = plat_net_send(s_eventSock, line + s_eventSent, len - s_eventSent);
        if (n < 0) { hs_event_close(); s_eventRetryMs = now; return; }
        if (n == 0) return;
        s_eventSent += n;
        if (s_eventSent < len) return;
        s_eventSent = 0;
        s_eventHead = (s_eventHead + 1) % HS_EVENT_LEN;
        s_eventCount--;
    }
}

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------
void hiveshock_poll(void)
{
    hs_player_idle_tick();

    if (!s_clientsInit) {
        for (int i = 0; i < HS_MAX_CLIENTS; i++) {
            s_clients[i].sock = PLAT_SOCKET_NONE;
            s_clients[i].len = 0;
        }
        s_clientsInit = 1;
    }
    if (!g_hiveShock.enabled && s_listener == PLAT_SOCKET_NONE &&
        s_eventSock == PLAT_SOCKET_NONE) {
        // Turned off: nothing runs, and nothing left over will be applied.
        s_queueCount = 0;
        s_eventCount = 0;
        return;
    }

    const DWORD now = plat_time_ms();
    hs_update_listener(now);
    hs_update_clients(now);
    hs_update_events(now);
}

int hiveshock_status(void)
{
    if (!g_hiveShock.enabled) return HIVESHOCK_STATUS_OFF;
    if (s_listener == PLAT_SOCKET_NONE) {
        return s_listenFailed ? HIVESHOCK_STATUS_ERROR : HIVESHOCK_STATUS_LISTENING;
    }
    if (s_haveCommand && (int)(plat_time_ms() - s_lastCommandMs) < HS_ACTIVE_MS) {
        return HIVESHOCK_STATUS_ACTIVE;
    }
    return HIVESHOCK_STATUS_LISTENING;
}

void hiveshock_queue_test(void)
{
    HsCommand cmd;
    memset(&cmd, 0, sizeof(cmd));
    strcpy(cmd.action, "test");
    strcpy(cmd.user, "HIVESHOCK");
    hs_queue_push(&cmd);
}
