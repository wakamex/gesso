// Takes a scheme's links, opens one as a browser would, and waits for it to arrive:
//   zig build bench-scheme -- [SCHEME] [SECONDS]
// For checking on each system that a link reaches the running program and that the links go back
// afterwards. On macOS it must run from an app bundle that declares the scheme (tools/bundle-macos.sh -l).
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gs_desk.h"

static SDL_AtomicInt arrived;
static char link[1024];

static void on_link(int argc, char **argv) {
    SDL_strlcpy(link, argv[0], sizeof link);
    SDL_SetAtomicInt(&arrived, 1);
}

int main(int argc, char **argv) {
    char *dir = SDL_GetPrefPath("gesso", "bench-scheme"), error[200], url[200];
    if (argc > 1 && strchr(argv[1], ':')) return gs_instance_forward(dir, argc - 1, argv + 1) ? 0 : 1;  // started by the link
    const char *scheme = argc > 1 ? argv[1] : "gesso-bench";
    if (!SDL_Init(SDL_INIT_VIDEO)) SDL_Init(SDL_INIT_EVENTS);
    if (!gs_instance_acquire(dir, on_link)) return printf("running already\n"), 1;
    gs_scheme_release(scheme);  // (what a crash left)
    if (!gs_scheme_claim(scheme, error, sizeof error)) return printf("not claimed: %s\n", error), 1;
    SDL_snprintf(url, sizeof url, "%s://callback?code=a%%20b&state=c-d_e", scheme);
    printf("claimed; opening %s: %s\n", url, SDL_OpenURL(url) ? "ok" : SDL_GetError());
    fflush(stdout);
    for (Uint64 end = SDL_GetTicks() + 1000 * (Uint64)(argc > 2 ? atoi(argv[2]) : 15); SDL_GetTicks() < end && !SDL_GetAtomicInt(&arrived);) {
        for (SDL_Event e; SDL_PollEvent(&e);)
            if (e.type == SDL_EVENT_DROP_FILE) on_link(1, (char *[]){ (char *)e.drop.data });
        SDL_Delay(20);
    }
    const char *query = strchr(url, '?');  // (Windows adds a slash before it)
    bool came = SDL_GetAtomicInt(&arrived), whole = came && strchr(link, '?') && !strcmp(strchr(link, '?'), query);
    printf(came ? "arrived: %s%s\n" : "nothing arrived\n", link, whole ? "" : " (changed on the way)");
    printf("given back: %s\n", gs_scheme_release(scheme) ? "yes" : "no");
    SDL_free(dir);
    SDL_Quit();
    return whole ? 0 : 1;
}
