// gs_process: this program found by its name, and a child of it listed, asked to close and ended,
// with a holder of the same number from another time left alone.
#include <SDL3/SDL.h>
#include <string.h>

#include "gs_process.h"
#include "test.h"

static bool wait_gone(const gs_process *p) {
    for (int i = 0; i < 400 && gs_process_running(p); i++) SDL_Delay(5);
    return !gs_process_running(p);
}

static bool find(const char *name, uint64_t pid, gs_process *out) {
    static gs_process all[4096];
    int n = gs_process_list(name, all, SDL_arraysize(all));
    for (int i = 0; i < n && i < (int)SDL_arraysize(all); i++)
        if (all[i].pid == pid) return *out = all[i], true;
    return false;
}

void test_process(void) {
#ifdef _WIN32
    const char *self = "GESSO-tests.exe", *sleeper = "ping.exe", *const wait[] = { "ping", "-n", "60", "127.0.0.1", NULL };
#else
    const char *self = "gesso-tests", *sleeper = "sleep", *const wait[] = { "/bin/sleep", "60", NULL };
#endif
    gs_process me[8];
    int n = gs_process_list(self, me, SDL_arraysize(me));
    CHECK(n >= 1 && gs_process_list(self, NULL, 0) == n && gs_process_list(NULL, NULL, 0) > n && gs_process_list("no such program", NULL, 0) == 0);
    if (n >= 1) CHECK(strstr(me[0].path, "gesso-tests") && strlen(me[0].path) > strlen("gesso-tests") && gs_process_running(&me[0]));

    for (int round = 0; round < 2; round++) {
        SDL_Time now = 0;
        SDL_GetCurrentTime(&now);
        SDL_Process *child = SDL_CreateProcess(wait, true);
        CHECK(child);
        if (!child) return;
        uint64_t pid = (uint64_t)SDL_GetNumberProperty(SDL_GetProcessProperties(child), SDL_PROP_PROCESS_PID_NUMBER, 0);
        gs_process p = { 0 };
        bool found = false;
        for (int i = 0; i < 200 && !found; i++) found = find(sleeper, pid, &p), SDL_Delay(5);  // (it is this program until it has become the other)
        CHECK(found && gs_process_running(&p));
        CHECK(SDL_strcasestr(p.path, sleeper) || strstr(p.path, "coreutils"));
        CHECK(p.started > now - SDL_NS_PER_SECOND && p.started < now + 5 * (SDL_Time)SDL_NS_PER_SECOND);
        // The same number with another start, and one the system said nothing about, are other processes.
        gs_process other = p, unknown = { .pid = p.pid };
        other.mark--;
        CHECK(!gs_process_running(&other) && !gs_process_close(&other) && !gs_process_end(&other));
        CHECK(!gs_process_running(&unknown) && !gs_process_close(&unknown) && !gs_process_end(&unknown));
        CHECK(gs_process_running(&p));
#ifdef _WIN32
        if (!round) CHECK(!gs_process_close(&p) && gs_process_running(&p));  // (no window to close)
        CHECK(gs_process_end(&p));
#else
        CHECK(round ? gs_process_end(&p) : gs_process_close(&p));
#endif
        CHECK(wait_gone(&p));  // (also while its parent has not noticed yet)
        CHECK(!gs_process_end(&p) && !gs_process_close(&p));
        SDL_WaitProcess(child, true, NULL);
        SDL_DestroyProcess(child);
    }
}
