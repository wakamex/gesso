// gs_desk's links of the app's own: a claim takes them and a release puts back what was there, to the
// byte, also when the claim was cut short or another program took them in between. In the user's own
// registry on Windows, under a scheme nothing else has; in folders of the test's own on Linux.
// Whether a link opened for real arrives is bench/scheme.c's to show.
#include <SDL3/SDL.h>
#include <string.h>

#include "gs_desk.h"
#include "test.h"

#define SCHEME "gesso-test-link"

#if defined(_WIN32)
#include <windows.h>

#define CLASS "Software\\Classes\\" SCHEME

static void write_value(const char *key, const char *name, DWORD type, const void *data, DWORD size) { RegSetKeyValueA(HKEY_CURRENT_USER, key, name, type, data, size); }

static void other_program(const char *command) {
    write_value(CLASS, NULL, REG_SZ, "URL:other", 10);
    write_value(CLASS, "URL Protocol", REG_SZ, "", 1);
    write_value(CLASS "\\shell\\open\\command", NULL, REG_EXPAND_SZ, command, (DWORD)strlen(command) + 1);
}

// A key's values and subkeys, all of them, as text.
static void dump(const char *key, char *out, size_t size) {
    HKEY k;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, key, 0, KEY_READ, &k)) return;
    SDL_strlcat(out, key, size);
    for (DWORD i = 0;; i++) {
        char name[200], line[700];
        BYTE data[200] = { 0 };
        DWORD n = sizeof name, type, len = sizeof data - 1;
        if (RegEnumValueA(k, i, name, &n, NULL, &type, data, &len)) break;
        SDL_snprintf(line, sizeof line, "|%s=%lu:%lu:%s", name, type, len, type == REG_DWORD ? (data[0] == 7 ? "7" : "?") : (char *)data);
        SDL_strlcat(out, line, size);
    }
    SDL_strlcat(out, "\n", size);
    for (DWORD i = 0;; i++) {
        char name[200], sub[600];
        if (RegEnumKeyA(k, i, name, sizeof name)) break;
        SDL_snprintf(sub, sizeof sub, "%s\\%s", key, name);
        dump(sub, out, size);
    }
    RegCloseKey(k);
}

static char *state(void) {
    static char text[4096];
    text[0] = 0;
    dump(CLASS, text, sizeof text);
    dump(CLASS ".gesso-before", text, sizeof text);
    dump(CLASS ".gesso-next", text, sizeof text);
    return text;
}

static void clear(void) {
    RegDeleteTreeA(HKEY_CURRENT_USER, CLASS);
    RegDeleteTreeA(HKEY_CURRENT_USER, CLASS ".gesso-before");
    RegDeleteTreeA(HKEY_CURRENT_USER, CLASS ".gesso-next");
}

void test_scheme(void) {
    char error[200], was[4096];
    clear();
    // Nothing had the links: a claim takes them, and nothing has them again.
    CHECK(gs_scheme_release(SCHEME) && !state()[0]);
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error) && !error[0] && strstr(state(), "gesso-tests.exe\" \"%1\""));
    CHECK(gs_scheme_release(SCHEME) && !state()[0]);

    // Another program had them, with values and keys of its own.
    other_program("\"%ProgramFiles%\\other.exe\" \"%1\"");
    write_value(CLASS "\\DefaultIcon", NULL, REG_SZ, "other.exe,0", 12);
    write_value(CLASS, "EditFlags", REG_DWORD, &(DWORD){ 7 }, 4);
    SDL_strlcpy(was, state(), sizeof was);
    CHECK(strstr(was, "EditFlags=4:4:7") && strstr(was, "DefaultIcon"));
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error) && strcmp(state(), was));
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error));  // again, as after a crash: what came first is still kept
    CHECK(gs_scheme_release(SCHEME) && !strcmp(state(), was));
    CHECK(gs_scheme_release(SCHEME) && !strcmp(state(), was));  // nothing left to give back

    // Cut short with the old key aside and nothing in its place.
    HKEY classes;
    RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Classes", 0, KEY_ALL_ACCESS, &classes);
    CHECK(!RegRenameKey(classes, L"" SCHEME, L"" SCHEME ".gesso-before"));
    write_value(CLASS ".gesso-next", NULL, REG_SZ, "half", 5);
    CHECK(gs_scheme_release(SCHEME) && !strcmp(state(), was));
    CHECK(!RegRenameKey(classes, L"" SCHEME, L"" SCHEME ".gesso-before"));
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error) && gs_scheme_release(SCHEME) && !strcmp(state(), was));
    RegCloseKey(classes);

    // The other program takes them back during the claim, as one that registers itself at each start does.
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error));
    other_program("\"%ProgramFiles%\\other.exe\" \"%1\"");
    CHECK(gs_scheme_release(SCHEME) && !strcmp(state(), was));
    // A third one does: it keeps them.
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error));
    other_program("\"C:\\third.exe\" \"%1\"");
    CHECK(gs_scheme_release(SCHEME) && strstr(state(), "third.exe") && !strstr(state(), "gesso-tests") && !strstr(state(), "other.exe\"") && !strstr(state(), "gesso claim"));
    clear();
    CHECK(!gs_scheme_claim("a\\b", error, sizeof error) && error[0] && !gs_scheme_claim("", error, sizeof error) && !gs_scheme_release("1x"));
}

#elif defined(__linux__) && !defined(__ANDROID__)

static char root[1024], list[1100], entry[1200];

static void save(const char *path, const char *text) { SDL_SaveFile(path, text, strlen(text)); }

static bool holds(const char *path, const char *text) {
    char *is = SDL_LoadFile(path, NULL);
    bool same = is ? text && !strcmp(is, text) : !text;
    if (!same) fprintf(stderr, "  %s holds:\n%s\n", path, is ? is : "(no file)");
    SDL_free(is);
    return same;
}

static bool mentions(const char *path, const char *text) {
    char *is = SDL_LoadFile(path, NULL);
    bool found = is && strstr(is, text);
    SDL_free(is);
    return found;
}

void test_scheme(void) {
    static const char *const vars[] = { "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CURRENT_DESKTOP" };
    const char *const others = "[Added Associations]\nx-scheme-handler/" SCHEME "=added.desktop;\n\n[Default Applications]\nx-scheme-handler/" SCHEME "er=longer.desktop\n"
                               "x-scheme-handler/" SCHEME " = other.desktop;second.desktop;\ntext/plain=editor.desktop\n\n[Else]\na=b";
    char error[200], *old[SDL_arraysize(vars)], *pref = SDL_GetPrefPath("gesso", "tests");
    SDL_Environment *env = SDL_GetEnvironment();
    for (size_t i = 0; i < SDL_arraysize(vars); i++) old[i] = SDL_getenv(vars[i]) ? SDL_strdup(SDL_getenv(vars[i])) : NULL;
    SDL_snprintf(root, sizeof root, "%sscheme-%x", pref, (unsigned)(SDL_GetTicksNS() & 0xffffff));
    SDL_SetEnvironmentVariable(env, "XDG_CONFIG_HOME", root, true);
    SDL_SetEnvironmentVariable(env, "XDG_DATA_HOME", root, true);
    SDL_SetEnvironmentVariable(env, "XDG_CURRENT_DESKTOP", "GNOME", true);
    SDL_snprintf(list, sizeof list, "%s/mimeapps.list", root);
    SDL_snprintf(entry, sizeof entry, "%s/applications/gesso-link-" SCHEME ".desktop", root);

    // No list yet: a claim makes one, and its line goes again.
    CHECK(gs_scheme_release(SCHEME) && holds(list, NULL));
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error) && !error[0]);
    CHECK(holds(list, "[Default Applications]\nx-scheme-handler/" SCHEME "=gesso-link-" SCHEME ".desktop\n") && mentions(entry, "gesso-tests %u\n"));
    CHECK(gs_scheme_release(SCHEME) && holds(list, "[Default Applications]\n") && holds(entry, NULL));

    // Another program had the links, among lines that look alike.
    save(list, others);
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error) && !mentions(list, "other.desktop") && mentions(list, "longer.desktop") && mentions(list, "added.desktop"));
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error));  // again, as after a crash: what came first is still kept
    CHECK(gs_scheme_release(SCHEME) && holds(list, others) && holds(entry, NULL));
    CHECK(gs_scheme_release(SCHEME) && holds(list, others));  // nothing left to give back

    // Cut short with the claim's file written and the list not changed yet.
    save(entry, "[Desktop Entry]\nExec=gone %u\nX-Gesso-Before=x-scheme-handler/" SCHEME "=stale.desktop\n");
    CHECK(gs_scheme_release(SCHEME) && holds(list, others) && holds(entry, NULL));
    // Another program takes the links during the claim: it keeps them.
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error));
    save(list, "[Default Applications]\nx-scheme-handler/" SCHEME "=third.desktop\n");
    CHECK(gs_scheme_release(SCHEME) && holds(list, "[Default Applications]\nx-scheme-handler/" SCHEME "=third.desktop\n") && holds(entry, NULL));
    // A claim of another program on gesso is not this one's to release, but can be taken over, and ends as before it.
    save(list, "[Default Applications]\nx-scheme-handler/" SCHEME "=gesso-link-" SCHEME ".desktop\n");
    save(entry, "[Desktop Entry]\nExec=/else/where %u\nX-Gesso-Before=x-scheme-handler/" SCHEME "=first.desktop\n");
    CHECK(gs_scheme_release(SCHEME) && mentions(entry, "/else/where") && mentions(list, "gesso-link"));
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error) && gs_scheme_release(SCHEME) && holds(list, "[Default Applications]\nx-scheme-handler/" SCHEME "=first.desktop\n"));
    // A desktop's own list goes before the common one.
    char gnome[1100];
    SDL_snprintf(gnome, sizeof gnome, "%s/gnome-mimeapps.list", root);
    save(gnome, others);
    CHECK(gs_scheme_claim(SCHEME, error, sizeof error) && mentions(gnome, "gesso-link") && mentions(list, "first.desktop"));
    CHECK(gs_scheme_release(SCHEME) && holds(gnome, others) && mentions(list, "first.desktop"));
    CHECK(!gs_scheme_claim("a/b", error, sizeof error) && error[0] && !gs_scheme_claim("", error, sizeof error) && !gs_scheme_release("1x"));

    SDL_RemovePath(gnome), SDL_RemovePath(list);
    SDL_snprintf(entry, sizeof entry, "%s/applications", root);
    SDL_RemovePath(entry);
    CHECK(SDL_RemovePath(root));  // (which says no more is left there)
    for (size_t i = 0; i < SDL_arraysize(vars); i++) {
        if (old[i]) SDL_SetEnvironmentVariable(env, vars[i], old[i], true);
        else SDL_UnsetEnvironmentVariable(env, vars[i]);
        SDL_free(old[i]);
    }
    SDL_free(pref);
}

#else

void test_scheme(void) {
    // Outside an app bundle (and on Android) there is nothing to claim links for.
    char error[200];
    CHECK(!gs_scheme_claim(SCHEME, error, sizeof error) && error[0] && gs_scheme_release(SCHEME));
}

#endif
