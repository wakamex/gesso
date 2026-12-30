// The programs running on this computer, found by name, and closed or ended: for a launcher, or an app
// that has to know whether another one is running. A process is held by its number and by when it
// started, since the system gives a finished one's number to the next: asking about, closing or
// ending one does nothing to another that has its number now. On Windows, macOS and Linux (Android shows an app
// only itself).
#pragma once
#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t pid;
    SDL_Time started;   // 0 when the system would not say (below)
    uint64_t mark;      // the start as the system counts it, which tells two holders of one number apart
    char path[1024];    // the program's file; "" when the system would not say
} gs_process;

// The processes whose program file has this name ("exefile.exe", "bash"), in any letter case on
// Windows, or every process for NULL. Fills in up to `max` and returns how many there are, which may
// be more; 0 and NULL count alone. One that belongs to another user, or runs with higher
// rights, may be listed with its number alone: it can be seen but not closed or ended. A Windows
// program under Wine has Wine's loader as its file and is not found by its own name.
int gs_process_list(const char *name, gs_process *out, int max);
// Whether it still runs.
bool gs_process_running(const gs_process *p);
// Asks it to close, as its window's close button does: WM_CLOSE to its windows on Windows, the Quit
// request on macOS, SIGTERM on Linux and for a macOS program that is no app. It may ask its user
// first, take its time, or stay, so look at gs_process_running afterwards. False when it could not be
// asked: it has finished, it has no window (Windows), or the system refuses.
bool gs_process_close(const gs_process *p);
// Ends it at once, with nothing saved. False when it has finished already or the system refuses.
bool gs_process_end(const gs_process *p);
