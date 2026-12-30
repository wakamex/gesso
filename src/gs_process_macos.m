// macOS: the list from libproc, and an app asked to quit as the Dock asks it.
#import <AppKit/AppKit.h>
#include <SDL3/SDL.h>
#include <libproc.h>
#include <sys/proc.h>
#include <signal.h>
#include "gs_process.h"

// The start in microseconds since 1970, 0 for a process that is gone, has finished, or is another user's.
static uint64_t started(uint64_t pid) {
    struct proc_bsdinfo info;
    if (proc_pidinfo((int)pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) != sizeof info || info.pbi_status == SZOMB) return 0;
    return info.pbi_start_tvsec * 1000000 + info.pbi_start_tvusec;
}

int gs_process_list(const char *name, gs_process *out, int max) {
    int room = proc_listallpids(NULL, 0) + 64, count = 0;  // (some may start in between)
    pid_t *pids = SDL_malloc((size_t)room * sizeof *pids);
    int n = pids ? proc_listallpids(pids, room * (int)sizeof *pids) : 0;
    for (int i = 0; i < n; i++) {
        char path[PROC_PIDPATHINFO_MAXSIZE] = "";
        if (pids[i] <= 0 || proc_pidpath(pids[i], path, sizeof path) <= 0) continue;
        const char *slash = SDL_strrchr(path, '/');
        if (name && SDL_strcmp(slash ? slash + 1 : path, name)) continue;
        if (count++ >= max) continue;
        gs_process *p = &out[count - 1];
        *p = (gs_process){ .pid = (uint64_t)pids[i], .mark = started((uint64_t)pids[i]) };
        p->started = (SDL_Time)p->mark * 1000;
        SDL_strlcpy(p->path, path, sizeof p->path);
    }
    SDL_free(pids);
    return count;
}

bool gs_process_running(const gs_process *p) { return p->mark && started(p->pid) == p->mark; }

bool gs_process_close(const gs_process *p) {
    if (!gs_process_running(p)) return false;
    @autoreleasepool {
        NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:(pid_t)p->pid];
        if (app && [app terminate]) return true;
    }
    return !kill((pid_t)p->pid, SIGTERM);
}

bool gs_process_end(const gs_process *p) { return gs_process_running(p) && !kill((pid_t)p->pid, SIGKILL); }
