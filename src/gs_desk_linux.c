// Linux: hotkeys through an X connection of gesso's own (libX11 is opened at run time, so an app
// builds and starts without it), and the paste keystroke through the X server's test extension, or
// under Wayland through wtype or ydotool. Links through the user's own mimeapps.list.
#define _DEFAULT_SOURCE
#include <SDL3/SDL.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "gs_desk.h"

// ---- Hotkeys ----

// The few Xlib types used, as Xlib lays them out, so no X header is needed to build.
typedef struct {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long window, root, subwindow, time;
    int x, y, x_root, y_root;
    unsigned state, keycode;
    int same_screen;
} x_key_event;
typedef union { int type; x_key_event key; long pad[24]; } x_event;
typedef struct { int type; void *display; unsigned long resourceid, serial; unsigned char error_code, request_code, minor_code; } x_error_event;

#define X_KEY_PRESS 2
#define X_SHIFT 1u
#define X_LOCK 2u       // Caps Lock
#define X_CONTROL 4u
#define X_MOD1 8u       // Alt
#define X_MOD2 16u      // Num Lock
#define X_MOD4 64u      // Super
#define MAX_HOTKEYS 8

static struct {
    SDL_SharedObject *lib;
    void *display;
    unsigned long root;
    SDL_Mutex *lock;
    void (*fired)(int id);
    struct { int id; unsigned keycode, mods; } keys[MAX_HOTKEYS];
    SDL_AtomicInt refused;  // an X error arrived while grabbing
    void *(*open)(const char *);
    unsigned long (*default_root)(void *);
    unsigned char (*keysym_to_keycode)(void *, unsigned long);
    int (*grab)(void *, int, unsigned, unsigned long, int, int, int);
    int (*ungrab)(void *, int, unsigned, unsigned long);
    int (*sync)(void *, int);
    int (*pending)(void *);
    int (*next_event)(void *, x_event *);
    int (*connection)(void *);
    void *(*set_error_handler)(int (*)(void *, x_error_event *));
    int (*query_keymap)(void *, char *);
    unsigned long (*intern_atom)(void *, const char *, int);
    int (*change_property)(void *, unsigned long, unsigned long, unsigned long, int, int, const unsigned char *, int);
    SDL_SharedObject *test_lib;
    int (*fake_key)(void *, unsigned, int, unsigned long);  // XTestFakeKeyEvent
    bool test_tried;
} X;

// Xlib's own handler ends the process on any error, a window that was closed a moment ago
// included. This one is the process's for every connection: an error on the hotkey connection is a
// grab refused, and one on SDL's is passed over.
static int on_x_error(void *display, x_error_event *e) {
    if (display == X.display) SDL_SetAtomicInt(&X.refused, 1);
    return 0;
}

static int hotkey_thread(void *user) {
    struct pollfd fd = { X.connection(X.display), POLLIN, 0 };
    for (;;) {
        poll(&fd, 1, 500);
        int fired[MAX_HOTKEYS], count = 0;
        SDL_LockMutex(X.lock);
        while (X.pending(X.display)) {
            x_event e;
            X.next_event(X.display, &e);
            if (e.type != X_KEY_PRESS) continue;
            unsigned mods = e.key.state & (X_SHIFT | X_CONTROL | X_MOD1 | X_MOD4);
            for (int i = 0; i < MAX_HOTKEYS; i++)
                if (X.keys[i].id && X.keys[i].keycode == e.key.keycode && X.keys[i].mods == mods && count < MAX_HOTKEYS) fired[count++] = X.keys[i].id;
        }
        SDL_UnlockMutex(X.lock);
        for (int i = 0; i < count; i++) X.fired(fired[i]);
    }
    return 0;
}

// Xlib's functions, once. False without the library.
static bool x_load(void) {
    static bool tried, ok;
    if (tried) return ok;
    tried = true;
    X.lib = SDL_LoadObject("libX11.so.6");
    struct { void *fn; const char *name; } syms[] = {
        { &X.open, "XOpenDisplay" }, { &X.default_root, "XDefaultRootWindow" }, { &X.keysym_to_keycode, "XKeysymToKeycode" },
        { &X.grab, "XGrabKey" }, { &X.ungrab, "XUngrabKey" }, { &X.sync, "XSync" }, { &X.pending, "XPending" },
        { &X.next_event, "XNextEvent" }, { &X.connection, "XConnectionNumber" }, { &X.set_error_handler, "XSetErrorHandler" },
        { &X.query_keymap, "XQueryKeymap" }, { &X.intern_atom, "XInternAtom" }, { &X.change_property, "XChangeProperty" },
    };
    ok = X.lib != NULL;
    for (size_t i = 0; ok && i < SDL_arraysize(syms); i++) ok = (*(SDL_FunctionPointer *)syms[i].fn = SDL_LoadFunction(X.lib, syms[i].name)) != NULL;
    int (*init_threads)(void) = ok ? (int (*)(void))SDL_LoadFunction(X.lib, "XInitThreads") : NULL;
    if (init_threads) init_threads();
    return ok;
}

// Opens the X connection, once. False where there is no X server to ask: a Wayland desktop without
// XWayland, or no desktop at all.
static bool x_connect(void) {
    static bool tried;
    if (tried) return X.display != NULL;
    tried = true;
    X.display = x_load() ? X.open(NULL) : NULL;
    if (!X.display) return false;
    X.root = X.default_root(X.display);
    X.lock = SDL_CreateMutex();
    X.set_error_handler(on_x_error);
    return true;
}

bool gs_hotkeys_init(void (*fired)(int id), char *error, size_t error_size) {
    if (X.fired) return true;
    if (!x_connect()) { SDL_strlcpy(error, "your desktop blocks global shortcuts", error_size); return false; }
    X.fired = fired;
    SDL_DetachThread(SDL_CreateThread(hotkey_thread, "hotkeys", NULL));
    return true;
}

static unsigned long keysym_of(const char *key) {
    static const struct { const char *name; unsigned long sym; } named[] = {
        { "space", 0x20 }, { "tab", 0xff09 }, { "enter", 0xff0d }, { "return", 0xff0d }, { "escape", 0xff1b }, { "esc", 0xff1b },
        { "backspace", 0xff08 }, { "delete", 0xffff }, { "insert", 0xff63 }, { "home", 0xff50 }, { "end", 0xff57 },
        { "pageup", 0xff55 }, { "pagedown", 0xff56 }, { "up", 0xff52 }, { "down", 0xff54 }, { "left", 0xff51 }, { "right", 0xff53 },
        { "plus", 0x2b }, { "capslock", 0xffe5 }, { "numlock", 0xff7f }, { "scrolllock", 0xff14 }, { "printscreen", 0xff61 },
        { "numdec", 0xffae }, { "numadd", 0xffab }, { "numsub", 0xffad }, { "nummult", 0xffaa }, { "numdiv", 0xffaf },
    };
    size_t n = SDL_strlen(key);
    if (n == 1) return (unsigned char)key[0];  // letters (already lowercase), digits and punctuation are their own keysyms
    if (key[0] == 'f' && SDL_isdigit((unsigned char)key[1])) return 0xffbe + (unsigned long)SDL_atoi(key + 1) - 1;
    if (!SDL_strncmp(key, "num", 3) && SDL_isdigit((unsigned char)key[3]) && n == 4) return 0xffb0 + (unsigned long)(key[3] - '0');
    for (size_t i = 0; i < SDL_arraysize(named); i++)
        if (!SDL_strcmp(key, named[i].name)) return named[i].sym;
    return 0;
}

// The four ways Caps Lock and Num Lock can be set, each of which is a different grab to X.
static const unsigned LOCKS[] = { 0, X_LOCK, X_MOD2, X_LOCK | X_MOD2 };

static void ungrab(int id) {
    for (int i = 0; i < MAX_HOTKEYS; i++) {
        if (X.keys[i].id != id) continue;
        for (size_t k = 0; k < SDL_arraysize(LOCKS); k++) X.ungrab(X.display, (int)X.keys[i].keycode, X.keys[i].mods | LOCKS[k], X.root);
        X.keys[i].id = 0;
    }
    X.sync(X.display, 0);
}

void gs_hotkey_unregister(int id) {
    if (!X.fired) return;
    SDL_LockMutex(X.lock);
    ungrab(id);
    SDL_UnlockMutex(X.lock);
}

bool gs_hotkey_register(int id, const gs_accelerator *a, char *error, size_t error_size) {
    if (!X.fired) { SDL_strlcpy(error, "your desktop blocks global shortcuts", error_size); return false; }
    SDL_LockMutex(X.lock);
    ungrab(id);
    unsigned keycode = X.keysym_to_keycode(X.display, keysym_of(a->key));
    unsigned mods = (a->mods & GS_MOD_CTRL ? X_CONTROL : 0) | (a->mods & GS_MOD_SHIFT ? X_SHIFT : 0) | (a->mods & GS_MOD_ALT ? X_MOD1 : 0) | (a->mods & GS_MOD_SUPER ? X_MOD4 : 0);
    int slot = -1;
    for (int i = 0; i < MAX_HOTKEYS && slot < 0; i++)
        if (!X.keys[i].id) slot = i;
    bool ok = keycode && slot >= 0;
    if (ok) {
        // A grab another client already holds comes back as an error, some time later: the
        // errors are collected by a sync.
        X.sync(X.display, 0);
        SDL_SetAtomicInt(&X.refused, 0);
        for (size_t k = 0; k < SDL_arraysize(LOCKS); k++) X.grab(X.display, (int)keycode, mods | LOCKS[k], X.root, 0, 1, 1);
        X.sync(X.display, 0);
        ok = !SDL_GetAtomicInt(&X.refused);
        X.keys[slot].id = id;
        X.keys[slot].keycode = keycode;
        X.keys[slot].mods = mods;
        if (!ok) ungrab(id);
    }
    SDL_UnlockMutex(X.lock);
    if (!ok) SDL_strlcpy(error, keycode ? "already in use, or your desktop blocks global shortcuts" : "this keyboard has no such key", error_size);
    return ok;
}

// ---- Paste ----

static bool command_exists(const char *cmd) {
    const char *path = SDL_getenv("PATH");
    char candidate[1024];
    for (const char *dir = path; dir && *dir;) {
        const char *end = SDL_strchr(dir, ':');
        size_t n = end ? (size_t)(end - dir) : SDL_strlen(dir);
        SDL_snprintf(candidate, sizeof candidate, "%.*s/%s", (int)n, dir, cmd);
        if (!access(candidate, X_OK)) return true;
        dir = end ? end + 1 : NULL;
    }
    return false;
}

bool gs_paste_permitted(void) { return true; }
void gs_paste_ask_permission(void) {}

// Ctrl+V through the X server's test extension, as if typed. Modifier keys held at the moment (the
// user's hotkey, not yet let go) are released first, or the app would get Ctrl+Shift+V; they are not
// pressed again afterwards, since the user may have let go meanwhile and the key would then stick.
static bool x_paste(void) {
    if (!x_connect()) return false;
    if (!X.test_tried) {
        X.test_tried = true;
        X.test_lib = SDL_LoadObject("libXtst.so.6");
        int (*query)(void *, int *, int *, int *, int *) = X.test_lib ? (int (*)(void *, int *, int *, int *, int *))SDL_LoadFunction(X.test_lib, "XTestQueryExtension") : NULL;
        int a, b, c, d;
        if (query && query(X.display, &a, &b, &c, &d)) X.fake_key = (int (*)(void *, unsigned, int, unsigned long))SDL_LoadFunction(X.test_lib, "XTestFakeKeyEvent");
    }
    if (!X.fake_key) return false;
    static const unsigned long modifiers[] = { 0xffe1, 0xffe2, 0xffe3, 0xffe4, 0xffe9, 0xffea, 0xffeb, 0xffec, 0xffe7, 0xffe8, 0xfe03 };  // Shift, Control, Alt, Super and Meta, left and right, and AltGr
    SDL_LockMutex(X.lock);
    unsigned ctrl = X.keysym_to_keycode(X.display, 0xffe3), v = X.keysym_to_keycode(X.display, 'v');
    char held[32] = { 0 };
    X.query_keymap(X.display, held);
    for (size_t i = 0; i < SDL_arraysize(modifiers); i++) {
        unsigned code = X.keysym_to_keycode(X.display, modifiers[i]);
        if (code && (held[code / 8] & (1 << (code % 8)))) X.fake_key(X.display, code, 0, 0);
    }
    bool ok = ctrl && v;
    if (ok) X.fake_key(X.display, ctrl, 1, 0), X.fake_key(X.display, v, 1, 0), X.fake_key(X.display, v, 0, 0), X.fake_key(X.display, ctrl, 0, 0);
    X.sync(X.display, 0);
    SDL_UnlockMutex(X.lock);
    return ok;
}

gs_paste_result gs_paste_keystroke(char *detail, size_t detail_size) {
    static const char *const wtype[] = { "wtype", "-M", "ctrl", "-k", "v", "-m", "ctrl", NULL };
    // ydotool works anywhere its daemon runs: 29 is the left Ctrl key and 47 is V.
    static const char *const ydotool[] = { "ydotool", "key", "29:1", "47:1", "47:0", "29:0", NULL };
    static const char *const xdotool[] = { "xdotool", "key", "--clearmodifiers", "ctrl+v", NULL };
    const char *session = SDL_getenv("XDG_SESSION_TYPE"), *display = SDL_getenv("WAYLAND_DISPLAY");
    bool wayland = (session && !SDL_strcmp(session, "wayland")) || (display && *display);
    // Under Wayland the X server reaches only the apps that run through it, so the tools go first there.
    const char *const *candidates[3];
    int count = 0;
    if (wayland) candidates[count++] = wtype, candidates[count++] = ydotool;
    else if (x_paste()) return GS_PASTE_SENT;
    candidates[count++] = xdotool;
    bool any = false;
    SDL_strlcpy(detail, "", detail_size);
    for (int i = 0; i < count; i++) {
        if (!command_exists(candidates[i][0])) continue;
        any = true;
        SDL_Process *p = SDL_CreateProcess(candidates[i], false);
        int code = -1;
        if (p && SDL_WaitProcess(p, true, &code) && code == 0) { SDL_DestroyProcess(p); return GS_PASTE_SENT; }
        SDL_snprintf(detail, detail_size, "%s exited with code %d", candidates[i][0], code);
        if (p) SDL_DestroyProcess(p);
    }
    if (wayland && x_paste()) return GS_PASTE_SENT;
    if (!any) SDL_strlcpy(detail, "No way to send keys (install wtype or ydotool)", detail_size);
    return any ? GS_PASTE_FAILED : GS_PASTE_NO_TOOL;
}

// ---- The clipboard's contents ----

struct gs_clip { char **types; void **data; size_t *sizes; int count; };

void gs_clipboard_free(gs_clip *s) {
    if (!s) return;
    for (int i = 0; i < s->count; i++) { SDL_free(s->types[i]); SDL_free(s->data[i]); }
    SDL_free(s->types);
    SDL_free(s->data);
    SDL_free(s->sizes);
    SDL_free(s);
}

gs_clip *gs_clipboard_snapshot(void) {
    size_t n = 0;
    char **types = SDL_GetClipboardMimeTypes(&n);
    gs_clip *s = SDL_calloc(1, sizeof *s);
    s->types = SDL_calloc(n + 1, sizeof *s->types);
    s->data = SDL_calloc(n + 1, sizeof *s->data);
    s->sizes = SDL_calloc(n + 1, sizeof *s->sizes);
    for (size_t i = 0; types && i < n; i++) {
        size_t size = 0;
        void *data = SDL_GetClipboardData(types[i], &size);
        if (!data || !size) { SDL_free(data); continue; }
        s->types[s->count] = SDL_strdup(types[i]);
        s->data[s->count] = data;
        s->sizes[s->count++] = size;
    }
    SDL_free(types);
    if (!s->count) { gs_clipboard_free(s); return NULL; }
    return s;
}

static const void *offer(void *user, const char *mime, size_t *size) {
    gs_clip *s = user;
    for (int i = 0; i < s->count; i++)
        if (!SDL_strcmp(s->types[i], mime)) { *size = s->sizes[i]; return s->data[i]; }
    *size = 0;
    return NULL;
}

static void offer_done(void *user) { gs_clipboard_free(user); }

// The data is handed over when another program asks for it, so the snapshot lives on with SDL.
bool gs_clipboard_restore(gs_clip *s) {
    if (SDL_SetClipboardData(offer, offer_done, s, (const char **)s->types, (size_t)s->count)) return true;
    gs_clipboard_free(s);
    return false;
}

// ---- An overlay window ----

// On X11 a window says which desktop it is on with _NET_WM_DESKTOP, and all of them with 0xFFFFFFFF,
// which the window manager reads as the window appears (and forgets when it is hidden).
void gs_desk_overlay_native(SDL_Window *win) {
    SDL_PropertiesID props = SDL_GetWindowProperties(win);
    void *display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    unsigned long window = (unsigned long)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    if (!display || !window || !x_load()) return;
    unsigned long all = 0xFFFFFFFFul, desktop = X.intern_atom(display, "_NET_WM_DESKTOP", 0);
    X.change_property(display, window, desktop, 6 /* CARDINAL */, 32, 0 /* replace */, (const unsigned char *)&all, 1);
}

// ---- Links of the app's own ----
//
// The line "x-scheme-handler/SCHEME=APP.desktop" under [Default Applications] in the user's
// mimeapps.list says what opens the links. A claim writes a desktop file for this program, which also
// keeps the line that was there, and then puts its own line in that place.

typedef struct {
    char path[1024];     // the mimeapps.list
    char *text;          // what it holds, "" for a file not there yet
    size_t at, end;      // the scheme's line, or where it would go (at == end)
    char desktop[100];   // the claim's desktop file, its name
    char entry[1200];    // and its path
    char *claim;         // and what it holds, or NULL
} handlers;

static void close_handlers(handlers *h) { SDL_free(h->text), SDL_free(h->claim); }

// Finds a key's line in a group of a desktop-style file. When it has none, at == end is the start of
// the group's first line, or the text's end with false returned when there is no such group.
static bool find_line(const char *text, const char *group, const char *key, size_t *at, size_t *end) {
    bool inside = false, seen = false;
    size_t key_len = SDL_strlen(key), group_len = SDL_strlen(group);
    *at = *end = SDL_strlen(text);
    for (const char *line = text; *line;) {
        size_t n = strcspn(line, "\n");
        const char *next = line + n + (line[n] == '\n');
        if (*line == '[') {
            inside = !SDL_strncmp(line, group, group_len);
            if (inside && !seen) seen = true, *at = *end = (size_t)(next - text);
        } else if (inside && !SDL_strncmp(line, key, key_len) && line[key_len + strspn(line + key_len, " ")] == '=') {
            *at = (size_t)(line - text), *end = *at + n;
            return true;
        }
        line = next;
    }
    return seen;
}

// A desktop's own list ("gnome-mimeapps.list") goes before the common one, so the one that has a line
// for the scheme is the one to change. False when a file is there and cannot be read.
static bool open_handlers(const char *scheme, handlers *h) {
    SDL_zerop(h);
    const char *home = SDL_getenv("HOME"), *config = SDL_getenv("XDG_CONFIG_HOME"), *data = SDL_getenv("XDG_DATA_HOME"), *desktops = SDL_getenv("XDG_CURRENT_DESKTOP");
    char dir[900], key[100];
    if (!home && (!config || !data)) return false;
    SDL_snprintf(key, sizeof key, "x-scheme-handler/%s", scheme);
    SDL_snprintf(h->desktop, sizeof h->desktop, "gesso-link-%s.desktop", scheme);
    if (data && *data) SDL_snprintf(h->entry, sizeof h->entry, "%s/applications/%s", data, h->desktop);
    else SDL_snprintf(h->entry, sizeof h->entry, "%s/.local/share/applications/%s", home, h->desktop);
    if (config && *config) SDL_strlcpy(dir, config, sizeof dir);
    else SDL_snprintf(dir, sizeof dir, "%s/.config", home);
    h->claim = SDL_LoadFile(h->entry, NULL);
    for (const char *d = desktops ? desktops : ""; ; d += strspn(d, ":")) {
        int n = (int)strcspn(d, ":");
        char name[64];
        SDL_snprintf(name, sizeof name, "%.*s%s", n, d, n ? "-" : "");
        SDL_strlwr(name);
        SDL_snprintf(h->path, sizeof h->path, "%s/%smimeapps.list", dir, name);
        h->text = SDL_LoadFile(h->path, NULL);
        if (!h->text && !access(h->path, F_OK)) return close_handlers(h), false;
        if (!h->text) h->text = SDL_strdup("");
        find_line(h->text, "[Default Applications]", key, &h->at, &h->end);
        if (!n || h->at < h->end) return true;
        SDL_free(h->text), h->text = NULL;
        d += n;
    }
}

// Whether the line names a claim's desktop file, this program's or another's on gesso.
static bool claim_stands(const handlers *h) {
    const char *value = h->at < h->end ? SDL_strchr(h->text + h->at, '=') + 1 : "";
    return !SDL_strncmp(value + strspn(value, " "), h->desktop, SDL_strlen(h->desktop));
}

// A key's value in the claim's desktop file, "" for none. SDL_free it.
static char *claim_value(const handlers *h, const char *key) {
    size_t at = 0, end = 0;
    if (h->claim) find_line(h->claim, "[Desktop Entry]", key, &at, &end);
    size_t skip = at < end ? SDL_strlen(key) + 1 : 0;
    return SDL_strndup(at < end ? h->claim + at + skip : "", end - at - skip);
}

// Replaces a file whole, keeping who may read it, and following a link to where the file is kept.
static bool replace_file(const char *path, const char *text) {
    char real[PATH_MAX], next[PATH_MAX + 8];
    struct stat st;
    if (!realpath(path, real)) SDL_strlcpy(real, path, sizeof real);
    SDL_snprintf(next, sizeof next, "%s.gesso", real);
    bool there = !stat(real, &st);
    if (SDL_SaveFile(next, text, SDL_strlen(text)) && (!there || !chmod(next, st.st_mode & 07777)) && !rename(next, real)) return true;
    unlink(next);
    return false;
}

// Puts `line` where the scheme's line is or would go; "" takes the line out.
static bool put_line(const handlers *h, const char *line) {
    const char *after = h->text + h->end;
    char *text = NULL;
    bool there = h->at < h->end, group = there || h->at < SDL_strlen(h->text) || SDL_strstr(h->text, "[Default Applications]");
    if (there && !*line && *after == '\n') after++;
    bool open_end = h->at && h->text[h->at - 1] != '\n';  // (the text before does not end its line)
    if (SDL_asprintf(&text, "%.*s%s%s%s%s%s", (int)h->at, h->text, open_end ? "\n" : "", group ? "" : "[Default Applications]\n", line, there || !*line ? "" : "\n", after) < 0) return false;
    bool ok = replace_file(h->path, text);
    SDL_free(text);
    return ok;
}

// This program as a desktop file's Exec line starts it: quoted only when it must be, since xdg-open
// takes the quotes for part of the name.
static bool own_exec(char *out, size_t size) {
    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return false;
    exe[n] = 0;
    bool quoted = exe[strcspn(exe, " \t\"'\\><~|&;$*?#()`")] != 0;
    size_t k = 0;
    if (quoted) out[k++] = '"';
    for (const char *p = exe; *p && k + 8 < size; p++) {
        // (the quotes' escape, whose backslash the file's own escapes double)
        if (*p == '\\') k += SDL_strlcpy(out + k, "\\\\\\", size - k);
        else if (*p == '"' || *p == '`' || *p == '$') k += SDL_strlcpy(out + k, "\\\\", size - k);
        else if (*p == '%') out[k++] = '%';
        out[k++] = *p;
    }
    SDL_strlcpy(out + k, quoted ? "\" %u" : " %u", size - k);
    return true;
}

bool gs_desk_scheme_release(const char *scheme) {
    handlers h;
    char mine[4200];
    if (!own_exec(mine, sizeof mine) || !open_handlers(scheme, &h)) return false;
    bool ok = true, stands = claim_stands(&h);
    char *exec = claim_value(&h, "Exec");
    if (!stands || !*exec || !SDL_strcmp(exec, mine)) {  // (one that does not stand was cut short, or another program has the links)
        char *before = claim_value(&h, "X-Gesso-Before");
        ok = !stands || put_line(&h, before);
        if (ok) unlink(h.entry);
        SDL_free(before);
    }
    SDL_free(exec);
    close_handlers(&h);
    return ok;
}

bool gs_desk_scheme_claim(const char *scheme, char *error, size_t error_size) {
    handlers h;
    char mine[4200], line[220];
    SDL_strlcpy(error, "the desktop's list of apps could not be changed", error_size);
    if (!own_exec(mine, sizeof mine) || !open_handlers(scheme, &h)) return false;
    char *before = claim_stands(&h) ? claim_value(&h, "X-Gesso-Before") : SDL_strndup(h.text + h.at, h.end - h.at), *entry = NULL;
    const char *name = SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING);
    for (int i = 0; i < 2; i++) {  // the folders
        char dir[1200];
        SDL_strlcpy(dir, i ? h.path : h.entry, sizeof dir);
        *SDL_strrchr(dir, '/') = 0;
        SDL_CreateDirectory(dir);
    }
    SDL_snprintf(line, sizeof line, "x-scheme-handler/%s=%s", scheme, h.desktop);
    bool ok = SDL_asprintf(&entry, "[Desktop Entry]\nType=Application\nName=%s\nExec=%s\nNoDisplay=true\nMimeType=x-scheme-handler/%s;\nX-Gesso-Before=%s\n",
                           name, mine, scheme, before) >= 0 && replace_file(h.entry, entry) && put_line(&h, line);
    SDL_free(before), SDL_free(entry);
    close_handlers(&h);
    if (ok) error[0] = 0;
    return ok;
}
