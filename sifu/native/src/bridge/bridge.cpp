#include "bridge.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "../core/log.h"

namespace sifucoop::bridge {
namespace {

HANDLE g_thread = nullptr;
volatile bool g_running = false;
CRITICAL_SECTION g_lock;
bool g_lock_ready = false;

Snapshot g_snapshot = {};
Command g_pending[8] = {};
int g_pending_head = 0, g_pending_tail = 0;

char g_dir[MAX_PATH] = {};
char g_state_path[MAX_PATH] = {};
char g_cmd_path[MAX_PATH] = {};

void BuildPaths() {
    char tmp[MAX_PATH] = {};
    DWORD n = GetTempPathA(MAX_PATH, tmp);
    if (n == 0 || n >= MAX_PATH - 32) lstrcpynA(tmp, ".", MAX_PATH);
    lstrcpynA(g_dir, tmp, MAX_PATH);
    lstrcatA(g_dir, "GameBuddySifu");
    CreateDirectoryA(g_dir, nullptr);
    snprintf(g_state_path, sizeof(g_state_path), "%s\\state.json", g_dir);
    snprintf(g_cmd_path, sizeof(g_cmd_path), "%s\\commands.json", g_dir);
}

void WriteJsonString(char* out, size_t cap, const char* text) {
    size_t n = 0;
    out[n++] = '"';
    for (const char* p = text; *p && n + 4 < cap; ++p) {
        if (*p == '"' || *p == '\\') out[n++] = '\\';
        out[n++] = *p;
    }
    out[n++] = '"';
    out[n] = 0;
}

void WriteState() {
    Snapshot s = {};
    EnterCriticalSection(&g_lock);
    s = g_snapshot;
    LeaveCriticalSection(&g_lock);

    char mode[64], debug[256], last[256];
    WriteJsonString(mode, sizeof(mode), s.mode);
    WriteJsonString(debug, sizeof(debug), s.debug);
    WriteJsonString(last, sizeof(last), s.last_action);

    char body[2048];
    int n = 0;
    n += snprintf(body + n, sizeof(body) - n, "{\"context\":{\"source\":\"sifu\",\"sifu_help\":"
                  "\"follow/stop/goto{x,y,z}/recall/spawn/despawn/attack or fight "
                  "(combat mode: chases the nearest enemy and replays the player's last "
                  "move -- the player must throw one attack first to teach it; mode "
                  "shows fight, last_action shows need_move until taught)/watch or "
                  "spectate (bystander mode: shadows the player ~3.5m away and never "
                  "engages)/; companion is invincible and never harms the player\"");
    if (s.debug[0]) n += snprintf(body + n, sizeof(body) - n, ",\"debug\":%s", debug);
    if (s.last_action[0]) n += snprintf(body + n, sizeof(body) - n, ",\"last_action\":%s", last);
    n += snprintf(body + n, sizeof(body) - n, "}");
    if (s.has_player) {
        n += snprintf(body + n, sizeof(body) - n,
                      ",\"you\":{\"health\":%.1f,\"pos\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f}}",
                      s.player_health, s.px, s.py, s.pz);
    }
    if (s.has_companion) {
        n += snprintf(body + n, sizeof(body) - n,
                      ",\"ped\":{\"health\":%.1f,\"pos\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},"
                      "\"mode\":%s}", s.companion_health, s.cx, s.cy, s.cz, mode);
    }
    n += snprintf(body + n, sizeof(body) - n, "}");

    char tmp_path[MAX_PATH] = {};
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", g_state_path);
    HANDLE f = CreateFileA(tmp_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, body, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(f);
    MoveFileExA(tmp_path, g_state_path, MOVEFILE_REPLACE_EXISTING);
}

// commands.json is a flat array: [{"action":"goto","x":1,"y":2,"z":3}, ...]
// We take the first object only -- commands arrive at ~1Hz, plenty of time.
void ReadCommands() {
    HANDLE f = CreateFileA(g_cmd_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char buf[4096] = {};
    DWORD got = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(f);
    DeleteFileA(g_cmd_path);
    if (got == 0) return;

    // walk objects: each "{...}" carrying an "action"
    char* p = buf;
    while (p && *p) {
        char* open = strchr(p, '{');
        if (!open) break;
        char* close = strchr(open, '}');
        if (!close) break;
        *close = 0;

        Command cmd = {};
        char* act = strstr(open, "\"action\"");
        if (act) {
            char* colon = strchr(act, ':');
            if (colon) {
                char* q1 = strchr(colon, '"');
                char* q2 = q1 ? strchr(q1 + 1, '"') : nullptr;
                if (q1 && q2 && q2 - q1 - 1 < (ptrdiff_t)sizeof(cmd.action)) {
                    memcpy(cmd.action, q1 + 1, q2 - q1 - 1);
                }
            }
        }
        const char* keys[3] = {"x", "y", "z"};
        for (int ki = 0; ki < 3; ++ki) {
            char needle[6];
            snprintf(needle, sizeof(needle), "\"%s\"", keys[ki]);
            char* k = strstr(open, needle);
            if (k) {
                char* colon = strchr(k, ':');
                double v = colon ? strtod(colon + 1, nullptr) : 0;
                if (ki == 0) cmd.x = v;
                if (ki == 1) cmd.y = v;
                if (ki == 2) cmd.z = v;
            }
        }
        if (cmd.action[0]) {
            EnterCriticalSection(&g_lock);
            int next = (g_pending_tail + 1) % 8;
            if (next != g_pending_head) {
                g_pending[g_pending_tail] = cmd;
                g_pending_tail = next;
            }
            LeaveCriticalSection(&g_lock);
        }
        p = close + 1;
    }
}

DWORD WINAPI Worker(LPVOID) {
    SC_LOG("bridge: file bridge up at %s", g_dir);
    while (g_running) {
        WriteState();
        ReadCommands();
        Sleep(250);
    }
    return 0;
}

}

void StartBridge() {
    if (g_running) return;
    if (!g_lock_ready) {
        InitializeCriticalSection(&g_lock);
        g_lock_ready = true;
    }
    BuildPaths();
    g_running = true;
    g_thread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
}

void StopBridge() {
    g_running = false;
    if (g_thread) {
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
}

void PublishSnapshot(const Snapshot& snap) {
    if (!g_lock_ready) return;
    EnterCriticalSection(&g_lock);
    g_snapshot = snap;
    LeaveCriticalSection(&g_lock);
}

bool PopCommand(Command* out) {
    if (!g_lock_ready) return false;
    EnterCriticalSection(&g_lock);
    const bool has = g_pending_head != g_pending_tail;
    if (has) {
        *out = g_pending[g_pending_head];
        g_pending_head = (g_pending_head + 1) % 8;
    }
    LeaveCriticalSection(&g_lock);
    return has;
}

}
