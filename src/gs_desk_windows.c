// Windows: RegisterHotKey on a thread with a message queue of its own, SendInput for the paste
// keystroke, a named pipe for the one running instance, and the user's own registry for links.
#include <SDL3/SDL.h>
#include <windows.h>
#include <shlwapi.h>
#include "gs_desk.h"

// ---- Hotkeys ----

#define WM_GS_REGISTER (WM_APP + 1)
#define WM_GS_UNREGISTER (WM_APP + 2)

typedef struct { int id; UINT mods, vk; BOOL ok; DWORD error; HANDLE done; } hotkey_request;

static struct {
    DWORD thread_id;
    HANDLE ready;
    void (*fired)(int id);
} W;

// Hotkeys belong to the thread that registered them, and their messages arrive in its queue.
static int hotkey_thread(void *user) {
    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);  // makes the queue exist
    W.thread_id = GetCurrentThreadId();
    SetEvent(W.ready);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_HOTKEY) {
            W.fired((int)msg.wParam);
        } else if (msg.message == WM_GS_REGISTER || msg.message == WM_GS_UNREGISTER) {
            hotkey_request *r = (hotkey_request *)msg.lParam;
            UnregisterHotKey(NULL, r->id);
            r->ok = msg.message == WM_GS_UNREGISTER || RegisterHotKey(NULL, r->id, r->mods | MOD_NOREPEAT, r->vk);
            r->error = GetLastError();
            SetEvent(r->done);
        }
    }
    return 0;
}

bool gs_hotkeys_init(void (*fired)(int id), char *error, size_t error_size) {
    if (W.thread_id) return true;
    // A process outside the user's desktop (a service, a remote shell) has no keyboard to take keys from.
    USEROBJECTFLAGS flags = { 0 };
    HWINSTA station = GetProcessWindowStation();
    if (!station || !GetUserObjectInformationW(station, UOI_FLAGS, &flags, sizeof flags, NULL) || !(flags.dwFlags & WSF_VISIBLE)) {
        SDL_strlcpy(error, "this process is not on a desktop", error_size);
        return false;
    }
    W.fired = fired;
    W.ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    SDL_DetachThread(SDL_CreateThread(hotkey_thread, "hotkeys", NULL));
    WaitForSingleObject(W.ready, INFINITE);
    return true;
}

static UINT vk_of(const char *key) {
    static const struct { const char *name; UINT vk; } named[] = {
        { "space", VK_SPACE }, { "tab", VK_TAB }, { "enter", VK_RETURN }, { "return", VK_RETURN }, { "escape", VK_ESCAPE }, { "esc", VK_ESCAPE },
        { "backspace", VK_BACK }, { "delete", VK_DELETE }, { "insert", VK_INSERT }, { "home", VK_HOME }, { "end", VK_END },
        { "pageup", VK_PRIOR }, { "pagedown", VK_NEXT }, { "up", VK_UP }, { "down", VK_DOWN }, { "left", VK_LEFT }, { "right", VK_RIGHT },
        { "plus", VK_OEM_PLUS }, { "capslock", VK_CAPITAL }, { "numlock", VK_NUMLOCK }, { "scrolllock", VK_SCROLL }, { "printscreen", VK_SNAPSHOT },
        { "numdec", VK_DECIMAL }, { "numadd", VK_ADD }, { "numsub", VK_SUBTRACT }, { "nummult", VK_MULTIPLY }, { "numdiv", VK_DIVIDE },
    };
    size_t n = SDL_strlen(key);
    if (n == 1 && key[0] >= 'a' && key[0] <= 'z') return (UINT)(key[0] - 'a' + 'A');
    if (n == 1 && key[0] >= '0' && key[0] <= '9') return (UINT)key[0];
    if (n == 1) {  // a punctuation mark: whichever key types it on this layout
        SHORT scan = VkKeyScanW((WCHAR)key[0]);
        return scan == -1 ? 0 : (UINT)(scan & 0xff);
    }
    if (key[0] == 'f' && SDL_isdigit((unsigned char)key[1])) return VK_F1 + (UINT)SDL_atoi(key + 1) - 1;
    if (!SDL_strncmp(key, "num", 3) && SDL_isdigit((unsigned char)key[3]) && n == 4) return VK_NUMPAD0 + (UINT)(key[3] - '0');
    for (size_t i = 0; i < SDL_arraysize(named); i++)
        if (!SDL_strcmp(key, named[i].name)) return named[i].vk;
    return 0;
}

static bool ask(UINT message, hotkey_request *r) {
    r->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    bool sent = PostThreadMessageW(W.thread_id, message, 0, (LPARAM)r);
    if (sent) WaitForSingleObject(r->done, INFINITE);
    CloseHandle(r->done);
    return sent && r->ok;
}

bool gs_hotkey_register(int id, const gs_accelerator *a, char *error, size_t error_size) {
    hotkey_request r = { .id = id, .vk = vk_of(a->key) };
    r.mods = (a->mods & GS_MOD_CTRL ? MOD_CONTROL : 0) | (a->mods & GS_MOD_SHIFT ? MOD_SHIFT : 0) | (a->mods & GS_MOD_ALT ? MOD_ALT : 0) | (a->mods & GS_MOD_SUPER ? MOD_WIN : 0);
    if (!r.vk) { SDL_strlcpy(error, "this keyboard has no such key", error_size); return false; }
    if (ask(WM_GS_REGISTER, &r)) return true;
    SDL_strlcpy(error, "already in use by another app", error_size);
    return false;
}

void gs_hotkey_unregister(int id) {
    hotkey_request r = { .id = id };
    if (W.thread_id) ask(WM_GS_UNREGISTER, &r);
}

// ---- Paste ----

bool gs_paste_permitted(void) { return true; }
void gs_paste_ask_permission(void) {}

gs_paste_result gs_paste_keystroke(char *detail, size_t detail_size) {
    INPUT in[4] = { 0 };
    for (int i = 0; i < 4; i++) in[i].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CONTROL;
    in[1].ki.wVk = 'V';
    in[2].ki.wVk = 'V';
    in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].ki.wVk = VK_CONTROL;
    in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    if (SendInput(4, in, sizeof(INPUT)) == 4) return GS_PASTE_SENT;
    // Refused when the focused window belongs to a program running with higher privileges.
    SDL_snprintf(detail, detail_size, "SendInput failed with error %lu", (unsigned long)GetLastError());
    return GS_PASTE_FAILED;
}

// ---- One instance ----

static void (*on_args)(int argc, char **argv);
static char pipe_name[160];

static void name_pipe(const char *data_dir) {
    // One instance per data folder; the name carries a hash of it.
    unsigned hash = 2166136261u;
    for (const char *p = data_dir; *p; p++) hash = (hash ^ (unsigned char)*p) * 16777619u;
    SDL_snprintf(pipe_name, sizeof pipe_name, "\\\\.\\pipe\\gesso-instance-%08x", hash);
}

static HANDLE open_pipe(bool first) {
    return CreateNamedPipeA(pipe_name, PIPE_ACCESS_INBOUND | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0), PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES, 0, 4096, 0, NULL);
}

static int listener(void *user) {
    HANDLE pipe = (HANDLE)user;
    for (;;) {
        // (connected already, or connected and gone again with what it wrote left to read)
        if (ConnectNamedPipe(pipe, NULL) || GetLastError() == ERROR_PIPE_CONNECTED || GetLastError() == ERROR_NO_DATA) {
            char buf[4096];
            DWORD len = 0, got;
            while (len < sizeof buf - 1 && ReadFile(pipe, buf + len, (DWORD)(sizeof buf - 1 - len), &got, NULL) && got) len += got;
            buf[len] = 0;
            char *argv[32];
            int argc = 0;
            for (char *p = buf; p < buf + len && argc < 32; p += SDL_strlen(p) + 1) argv[argc++] = p;
            if (argc) on_args(argc, argv);
        }
        DisconnectNamedPipe(pipe);
    }
}

bool gs_instance_forward(const char *data_dir, int argc, char **argv) {
    name_pipe(data_dir);
    HANDLE pipe = CreateFileA(pipe_name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    // Busy with another instance's arguments: its turn comes.
    for (int i = 0; i < 3 && pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeA(pipe_name, 2000); i++)
        pipe = CreateFileA(pipe_name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (int i = 0; ok && i < argc; i++) {
        DWORD wrote;
        ok = WriteFile(pipe, argv[i], (DWORD)SDL_strlen(argv[i]) + 1, &wrote, NULL);
    }
    CloseHandle(pipe);
    return ok;
}

bool gs_instance_acquire(const char *data_dir, void (*args)(int argc, char **argv)) {
    name_pipe(data_dir);
    HANDLE pipe = open_pipe(true);
    if (pipe == INVALID_HANDLE_VALUE) return GetLastError() != ERROR_ACCESS_DENIED;  // taken: an instance is running
    on_args = args;
    SDL_DetachThread(SDL_CreateThread(listener, "instance", pipe));
    return true;
}

// ---- The clipboard's contents ----

struct gs_clip { UINT *formats; void **data; SIZE_T *sizes; int count; };

void gs_clipboard_free(gs_clip *s) {
    if (!s) return;
    for (int i = 0; i < s->count; i++) SDL_free(s->data[i]);
    SDL_free(s->formats);
    SDL_free(s->data);
    SDL_free(s->sizes);
    SDL_free(s);
}

// Formats whose handle is a block of memory. The others are objects of the drawing system (a
// bitmap, a palette, a metafile) that Windows makes again from the memory formats beside them.
static bool is_memory(UINT format) {
    return format != CF_BITMAP && format != CF_METAFILEPICT && format != CF_PALETTE && format != CF_ENHMETAFILE && format != CF_OWNERDISPLAY &&
           !(format >= CF_DSPTEXT && format <= CF_DSPENHMETAFILE) && !(format >= CF_GDIOBJFIRST && format <= CF_GDIOBJLAST);
}

static bool open_clipboard(void) {
    for (int i = 0; i < 10; i++) {  // another program may hold it for a moment
        if (OpenClipboard(NULL)) return true;
        Sleep(10);
    }
    return false;
}

gs_clip *gs_clipboard_snapshot(void) {
    if (!open_clipboard()) return NULL;
    gs_clip *s = SDL_calloc(1, sizeof *s);
    int n = CountClipboardFormats();
    s->formats = SDL_calloc((size_t)n + 1, sizeof *s->formats);
    s->data = SDL_calloc((size_t)n + 1, sizeof *s->data);
    s->sizes = SDL_calloc((size_t)n + 1, sizeof *s->sizes);
    for (UINT f = EnumClipboardFormats(0); f && s->count < n; f = EnumClipboardFormats(f)) {
        if (!is_memory(f)) continue;
        HANDLE h = GetClipboardData(f);
        SIZE_T size = h ? GlobalSize(h) : 0;
        void *p = size ? GlobalLock(h) : NULL;
        if (!p) continue;
        s->data[s->count] = SDL_malloc(size);
        SDL_memcpy(s->data[s->count], p, size);
        GlobalUnlock(h);
        s->formats[s->count] = f;
        s->sizes[s->count++] = size;
    }
    CloseClipboard();
    if (!s->count) { gs_clipboard_free(s); return NULL; }
    return s;
}

bool gs_clipboard_restore(gs_clip *s) {
    bool ok = open_clipboard();
    if (ok) {
        EmptyClipboard();
        for (int i = 0; i < s->count; i++) {
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, s->sizes[i]);
            void *p = h ? GlobalLock(h) : NULL;
            if (!p) continue;
            SDL_memcpy(p, s->data[i], s->sizes[i]);
            GlobalUnlock(h);
            if (!SetClipboardData(s->formats[i], h)) GlobalFree(h);  // the clipboard owns what it accepts
        }
        CloseClipboard();
    }
    gs_clipboard_free(s);
    return ok;
}

// ---- An overlay window ----

void gs_desk_overlay_native(SDL_Window *win) {}  // (SDL's flags are all Windows offers: no call puts a window on every virtual desktop)

// ---- Links of the app's own ----
//
// HKCU\Software\Classes\SCHEME says what opens the links for this user, over what the computer's own
// Classes say. A claim renames that key to SCHEME.gesso-before, whole, and puts one of its own in
// place, made beforehand under a third name, so there is no moment at which a crash loses the old one.
// The claim's key carries its command a second time as "gesso claim": where the two differ, another
// program has written its own command into the key.

typedef struct { WCHAR key[100], before[120], next[120]; } scheme_keys;

static scheme_keys keys_of(const char *scheme) {
    scheme_keys k;
    WCHAR name[65];
    MultiByteToWideChar(CP_UTF8, 0, scheme, -1, name, SDL_arraysize(name));
    SDL_swprintf(k.key, SDL_arraysize(k.key), L"%ls", name);
    SDL_swprintf(k.before, SDL_arraysize(k.before), L"%ls.gesso-before", name);
    SDL_swprintf(k.next, SDL_arraysize(k.next), L"%ls.gesso-next", name);
    return k;
}

static HKEY open_classes(void) {
    HKEY classes = NULL;
    return RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &classes, NULL) == ERROR_SUCCESS ? classes : NULL;
}

static bool key_exists(HKEY classes, const WCHAR *name) {
    HKEY key;
    if (RegOpenKeyExW(classes, name, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

static bool delete_key(HKEY classes, const WCHAR *name) {
    LSTATUS status = RegDeleteTreeW(classes, name);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
}

// A text value under a key of Classes, "" when there is none or it is longer than any command of gesso's.
#define TEXT_ROOM 1200
static void read_text(HKEY classes, const WCHAR *key, const WCHAR *below, const WCHAR *value, WCHAR out[TEXT_ROOM]) {
    WCHAR path[160];
    DWORD size = TEXT_ROOM * sizeof *out;
    SDL_swprintf(path, SDL_arraysize(path), L"%ls%ls", key, below);
    if (RegGetValueW(classes, path, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, out, &size) != ERROR_SUCCESS) out[0] = 0;
}

static bool write_text(HKEY classes, const WCHAR *key, const WCHAR *below, const WCHAR *value, const WCHAR *text) {
    WCHAR path[160];
    SDL_swprintf(path, SDL_arraysize(path), L"%ls%ls", key, below);
    return RegSetKeyValueW(classes, path, value, REG_SZ, text, (DWORD)((SDL_wcslen(text) + 1) * sizeof *text)) == ERROR_SUCCESS;
}

static bool own_command(WCHAR out[TEXT_ROOM]) {
    WCHAR exe[1024];
    DWORD n = GetModuleFileNameW(NULL, exe, SDL_arraysize(exe));
    if (!n || n == SDL_arraysize(exe)) return false;
    SDL_swprintf(out, TEXT_ROOM, L"\"%ls\" \"%%1\"", exe);
    return true;
}

// Whether a claim (this program's or another's on gesso) stands, with the command that opens the
// links now. What is left of one that does not, cut short or written over, is cleared up.
static bool claim_stands(HKEY classes, const scheme_keys *k, WCHAR command[TEXT_ROOM]) {
    WCHAR claim[TEXT_ROOM], old[TEXT_ROOM];
    delete_key(classes, k->next);
    read_text(classes, k->key, L"\\shell\\open\\command", NULL, command);
    read_text(classes, k->key, L"", L"gesso claim", claim);
    if (claim[0] && !SDL_wcscmp(claim, command)) return true;
    if (key_exists(classes, k->before)) {
        read_text(classes, k->before, L"\\shell\\open\\command", NULL, old);
        // The old key comes back when nothing is in its place, or when its own program has written its
        // command again; a third program's stays, and the old key is out of date.
        if (key_exists(classes, k->key) && SDL_wcscmp(old, command)) delete_key(classes, k->before);
        else if (delete_key(classes, k->key)) RegRenameKey(classes, k->before, k->key);
    }
    RegDeleteKeyValueW(classes, k->key, L"gesso claim");
    return false;
}

bool gs_desk_scheme_release(const char *scheme) {
    scheme_keys k = keys_of(scheme);
    WCHAR mine[TEXT_ROOM], now[TEXT_ROOM];
    HKEY classes = open_classes();
    if (!classes) return false;
    bool ok = own_command(mine);
    if (ok && claim_stands(classes, &k, now) && !SDL_wcscmp(now, mine)) {
        ok = RegRenameKey(classes, k.key, k.next) == ERROR_SUCCESS;
        if (ok && key_exists(classes, k.before)) ok = RegRenameKey(classes, k.before, k.key) == ERROR_SUCCESS;
        if (ok) delete_key(classes, k.next);
    }
    RegCloseKey(classes);
    return ok;
}

bool gs_desk_scheme_claim(const char *scheme, char *error, size_t error_size) {
    scheme_keys k = keys_of(scheme);
    WCHAR mine[TEXT_ROOM], now[TEXT_ROOM], about[80];
    HKEY classes = open_classes();
    bool ok = classes && own_command(mine);
    if (ok) {
        bool stood = claim_stands(classes, &k, now);  // (then what was there before it is kept already)
        SDL_swprintf(about, SDL_arraysize(about), L"URL:%ls", k.key);
        ok = write_text(classes, k.next, L"", NULL, about) && write_text(classes, k.next, L"", L"URL Protocol", L"") &&
             write_text(classes, k.next, L"\\shell\\open\\command", NULL, mine) && write_text(classes, k.next, L"", L"gesso claim", mine);
        if (ok) ok = stood ? delete_key(classes, k.key) : !key_exists(classes, k.key) || RegRenameKey(classes, k.key, k.before) == ERROR_SUCCESS;
        if (ok) ok = RegRenameKey(classes, k.next, k.key) == ERROR_SUCCESS;
        if (!ok) claim_stands(classes, &k, now);  // (puts the old key back)
    }
    if (classes) RegCloseKey(classes);
    if (!ok) return SDL_strlcpy(error, "Windows did not let the links be registered", error_size), false;
    // What the user chose in Windows' settings goes before any of this.
    DWORD n = TEXT_ROOM;
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_IS_PROTOCOL, ASSOCSTR_COMMAND, k.key, L"open", now, &n)) && !SDL_wcscasecmp(now, mine)) return true;
    gs_desk_scheme_release(scheme);
    SDL_strlcpy(error, "Windows opens these links with the app chosen in its settings", error_size);
    return false;
}
