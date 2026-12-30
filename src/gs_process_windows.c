// Windows: the list from a Toolhelp snapshot, and each process's path and start through a handle.
#include <windows.h>
#include <tlhelp32.h>

#include "gs_process.h"

static uint64_t started(HANDLE h) {
    FILETIME start, end, kernel, user;
    return GetProcessTimes(h, &start, &end, &kernel, &user) ? (uint64_t)start.dwHighDateTime << 32 | start.dwLowDateTime : 0;
}

int gs_process_list(const char *name, gs_process *out, int max) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    int count = 0;
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e)) {
        char exe[MAX_PATH * 3];
        WideCharToMultiByte(CP_UTF8, 0, e.szExeFile, -1, exe, sizeof exe, NULL, NULL);
        if (!e.th32ProcessID || (name && SDL_strcasecmp(exe, name))) continue;  // (number 0 is the idle time, not a process)
        if (count++ >= max) continue;
        gs_process *p = &out[count - 1];
        *p = (gs_process){ .pid = e.th32ProcessID };
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
        if (!h) continue;
        WCHAR path[1024];
        DWORD n = SDL_arraysize(path);
        if (!QueryFullProcessImageNameW(h, 0, path, &n) || !WideCharToMultiByte(CP_UTF8, 0, path, -1, p->path, sizeof p->path, NULL, NULL)) p->path[0] = 0;
        p->mark = started(h);
        if (p->mark) p->started = SDL_TimeFromWindows((Uint32)p->mark, (Uint32)(p->mark >> 32));
        CloseHandle(h);
    }
    CloseHandle(snap);
    return count;
}

// A handle to the very process, still running, or NULL. While the handle is open its number is not given away.
static HANDLE open_same(const gs_process *p, DWORD rights) {
    HANDLE h = p->mark ? OpenProcess(rights | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)p->pid) : NULL;
    DWORD code;
    if (h && started(h) == p->mark && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE) return h;
    if (h) CloseHandle(h);
    return NULL;
}

bool gs_process_running(const gs_process *p) {
    HANDLE h = open_same(p, 0);
    if (h) CloseHandle(h);
    return h != NULL;
}

typedef struct { DWORD pid; bool hidden; int asked; } closing;

static BOOL CALLBACK close_window(HWND win, LPARAM user) {
    closing *c = (closing *)user;
    DWORD pid = 0;
    GetWindowThreadProcessId(win, &pid);
    if (pid == c->pid && !GetWindow(win, GW_OWNER) && (c->hidden || IsWindowVisible(win)) && PostMessageW(win, WM_CLOSE, 0, 0)) c->asked++;
    return TRUE;
}

bool gs_process_close(const gs_process *p) {
    HANDLE h = open_same(p, 0);
    if (!h) return false;
    // The windows the user sees; an app that sits in the tray has only hidden ones.
    closing c = { .pid = (DWORD)p->pid };
    EnumWindows(close_window, (LPARAM)&c);
    if (!c.asked) c.hidden = true, EnumWindows(close_window, (LPARAM)&c);
    CloseHandle(h);
    return c.asked > 0;
}

bool gs_process_end(const gs_process *p) {
    HANDLE h = open_same(p, PROCESS_TERMINATE);
    if (!h) return false;
    bool ok = TerminateProcess(h, 1);
    CloseHandle(h);
    return ok;
}
