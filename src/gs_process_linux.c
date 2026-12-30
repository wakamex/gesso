// Linux: /proc, and signals sent through a pidfd, which stays with its process when the number is reused.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "gs_process.h"

// The start in clock ticks since the computer started, 0 for a process that is gone or has finished
// and waits for its parent to notice. `name` gets the kernel's short name for it, up to 15 bytes.
static uint64_t start_ticks(uint64_t pid, char name[16]) {
    char path[64], text[1024];
    SDL_snprintf(path, sizeof path, "/proc/%llu/stat", (unsigned long long)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0) return 0;
    text[n] = 0;
    char *from = strchr(text, '('), *to = strrchr(text, ')'), state = 0;  // (the name is free text, brackets included)
    unsigned long long ticks = 0;
    if (!from || !to || sscanf(to + 1, " %c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &state, &ticks) != 2) return 0;
    if (name) SDL_strlcpy(name, from + 1, SDL_min(16, (size_t)(to - from)));
    return state == 'Z' || state == 'X' ? 0 : ticks;
}

int gs_process_list(const char *name, gs_process *out, int max) {
    DIR *dir = opendir("/proc");
    if (!dir) return 0;
    struct timespec now, up;
    clock_gettime(CLOCK_REALTIME, &now);
    clock_gettime(CLOCK_BOOTTIME, &up);
    SDL_Time booted = SDL_SECONDS_TO_NS((SDL_Time)now.tv_sec - up.tv_sec) + now.tv_nsec - up.tv_nsec;
    long hz = sysconf(_SC_CLK_TCK);
    int count = 0;
    for (struct dirent *e; (e = readdir(dir));) {
        uint64_t pid = strtoull(e->d_name, NULL, 10);
        char brief[16], link[64], path[1024];
        uint64_t ticks = pid ? start_ticks(pid, brief) : 0;
        if (!ticks) continue;
        SDL_snprintf(link, sizeof link, "/proc/%llu/exe", (unsigned long long)pid);
        ssize_t n = readlink(link, path, sizeof path - 1);
        path[n > 0 ? n : 0] = 0;
        char *gone = n > 10 ? path + n - 10 : NULL;
        if (gone && !strcmp(gone, " (deleted)")) *gone = 0;  // (its file was replaced since, as an update does)
        const char *slash = strrchr(path, '/');
        if (name && (path[0] ? strcmp(slash ? slash + 1 : path, name) : strncmp(brief, name, 15))) continue;
        if (count++ < max) {
            gs_process *p = &out[count - 1];
            *p = (gs_process){ .pid = pid, .mark = ticks, .started = booted + (SDL_Time)(ticks / (uint64_t)hz) * SDL_NS_PER_SECOND + (SDL_Time)(ticks % (uint64_t)hz) * (SDL_NS_PER_SECOND / hz) };
            SDL_strlcpy(p->path, path, sizeof p->path);
        }
    }
    closedir(dir);
    return count;
}

bool gs_process_running(const gs_process *p) { return p->mark && start_ticks(p->pid, NULL) == p->mark; }

static bool send_signal(const gs_process *p, int sig) {
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal) && !defined(__ANDROID__)  // (Android ends an app that makes a call it does not allow)
    int fd = (int)syscall(SYS_pidfd_open, (pid_t)p->pid, 0);
    if (fd >= 0) {
        bool ok = gs_process_running(p) && !syscall(SYS_pidfd_send_signal, fd, sig, NULL, 0);
        close(fd);
        return ok;
    }
    if (errno != ENOSYS) return false;  // (a kernel before 5.3)
#endif
    return gs_process_running(p) && !kill((pid_t)p->pid, sig);
}

bool gs_process_close(const gs_process *p) { return send_signal(p, SIGTERM); }
bool gs_process_end(const gs_process *p) { return send_signal(p, SIGKILL); }
