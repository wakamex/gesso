// Needs the network, so it runs only with GS_TEST_NETWORK=1; GS_HTTP_CURL_PROGRAM=1 tests the curl
// program's path instead of the platform's library.
#include <string.h>

#include "gs_http.h"
#include "gs_json.h"
#include "gs_sha256.h"
#include "test.h"

static bool count(void *user, const uint8_t *data, size_t len) {
    (void)data;
    *(size_t *)user += len;
    return *(size_t *)user < 20000;  // ends the transfer early
}

typedef struct { size_t calls, last, stop_after; long long total; } progress_log;

static bool note_progress(void *user, size_t received, long long total) {
    progress_log *p = user;
    p->calls++, p->last = received, p->total = total;
    return !p->stop_after || received < p->stop_after;
}

typedef struct { int count; bool location; char etag[64], type[64]; } headers_log;

static void note_header(void *user, const char *name, const char *value) {
    headers_log *h = user;
    h->count++;
    if (!SDL_strcasecmp(name, "ETag")) SDL_strlcpy(h->etag, value, sizeof h->etag);
    if (!SDL_strcasecmp(name, "Content-Type")) SDL_strlcpy(h->type, value, sizeof h->type);
    if (!SDL_strcasecmp(name, "Location")) h->location = true;
}

extern const char *test_streams;

void test_http(void) {
    char *body = NULL;
    size_t len = 0;

    // A spawned process's real exit code (SDL reports 0 for the background processes started on Windows).
#ifdef _WIN32
    const char *const exit3[] = { "cmd.exe", "/c", "exit 3", NULL };
#else
    const char *const exit3[] = { "/bin/sh", "-c", "exit 3", NULL };
#endif
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)exit3);
    SDL_Process *child = gs_http_spawn(props);
    SDL_DestroyProperties(props);
    CHECK(child);
    if (child) {
        int code = -1;
        CHECK(SDL_WaitProcess(child, true, &code));
        CHECK(gs_http_exit_code(child, code) == 3);
        SDL_DestroyProcess(child);
    }
    // A path with letters of several alphabets, which Windows' own C library takes for others.
    char named[1200], hex[65] = "";
    char *pref = SDL_GetPrefPath("gesso", "tests");
    SDL_snprintf(named, sizeof named, "%sgesso-\xc8\x99\xd0\x96\xe6\xbc\xa2.bin", pref);
    SDL_free(pref);
    CHECK(SDL_SaveFile(named, "abc", 3) && gs_sha256_file(named, hex) && !strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    SDL_RemovePath(named);
    CHECK(!gs_sha256_file(named, hex));
#ifndef _WIN32
    // The progress hook, on a local file (WinHTTP has no file URLs): it hears the bytes arrive, and
    // giving up makes the request return 0.
    if (test_streams && !SDL_GetHintBoolean("GS_HTTP_CURL_PROGRAM", false)) {  // (the curl program gives a file no status)
        char url[1200];
        SDL_snprintf(url, sizeof url, "file://%s/beep.ts", test_streams);
        progress_log p = { 0 };
        CHECK(gs_http_fetch(&(gs_http_request){ .url = url, .progress = note_progress, .progress_user = &p }, &body, &len) == 200);
        CHECK(p.calls > 0 && p.last == len);
        SDL_free(body), body = NULL;
        p = (progress_log){ .stop_after = 1 };
        CHECK(gs_http_fetch(&(gs_http_request){ .url = url, .progress = note_progress, .progress_user = &p }, &body, &len) == 0);
        CHECK(body == NULL);
    }
#endif
    if (!SDL_GetHintBoolean("GS_TEST_NETWORK", false)) return;
    size_t got = 0;
    SDL_AtomicInt stop = { 0 };

    // A download to that path is there under that name.
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/base64/YWJj", .to = named }, NULL, NULL) == 200);
    char *saved = SDL_LoadFile(named, &len);
    CHECK(saved && len == 3 && !strcmp(saved, "abc"));
    SDL_free(saved);
    SDL_RemovePath(named);

    // A POST with headers, read back from the echo.
    const char *headers[] = { "Authorization: Bearer secret-token", "Content-Type: application/x-www-form-urlencoded", NULL };
    gs_http_request post = { .url = "https://httpbin.org/post", .headers = headers, .body = "a=1&b=two", .agent = "gesso-test" };
    CHECK(gs_http_fetch(&post, &body, &len) == 200);
    gs_json *doc = body ? gs_json_parse(body, len) : NULL;
    gs_jv root = gs_json_root(doc);
    CHECK(!strcmp(gs_json_str(gs_json_path(root, "form.b"), ""), "two"));
    CHECK(!strcmp(gs_json_str(gs_json_path(root, "headers.Authorization"), ""), "Bearer secret-token"));
    CHECK(!strcmp(gs_json_str(gs_json_path(root, "headers.User-Agent"), ""), "gesso-test"));
    gs_json_free(doc), SDL_free(body), body = NULL;

    // The response's headers, of the final response alone when a redirect is followed, for a fetch and a stream.
    headers_log hl = { 0 };
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/redirect-to?url=%2Fresponse-headers%3FETag%3Dabc123", .follow = true, .header = note_header, .header_user = &hl }, NULL, NULL) == 200);
    CHECK(hl.count > 2 && !strcmp(hl.etag, "abc123") && !hl.location && !strncmp(hl.type, "application/json", 16));
    hl = (headers_log){ 0 };
    got = 0;
    CHECK(gs_http_stream(&(gs_http_request){ .url = "https://httpbin.org/response-headers?ETag=xyz", .header = note_header, .header_user = &hl }, 0, count, &got, &stop) == 200);
    CHECK(!strcmp(hl.etag, "xyz") && got > 0);

    // Statuses, redirects followed or not, and a timeout.
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/status/404" }, NULL, NULL) == 404);
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/redirect/2", .follow = true }, NULL, NULL) == 200);
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/redirect/1" }, NULL, NULL) == 302);
    uint64_t start = SDL_GetTicks();
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/delay/10", .timeout_ms = 2000 }, NULL, NULL) == 0);
    CHECK(SDL_GetTicks() - start < 6000);

    // A cookie set by the server comes back on the next request.
    char jar[512];
    SDL_snprintf(jar, sizeof jar, "%sgesso-test-cookies.txt", SDL_GetBasePath());
    SDL_RemovePath(jar);
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/cookies/set?k=v1", .cookies = jar, .save_cookies = true }, NULL, NULL) == 302);
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/cookies", .cookies = jar }, &body, &len) == 200);
    CHECK(body && strstr(body, "\"k\": \"v1\""));
    SDL_free(body), body = NULL;
    SDL_RemovePath(jar);

    // A stream ended early by its taker.
    got = 0;
    CHECK(gs_http_stream(&(gs_http_request){ .url = "https://httpbin.org/bytes/100000" }, 0, count, &got, &stop) == 200);
    CHECK(got >= 20000 && got < 100000);

    // The progress hook over the network: the whole length is known, and giving up returns 0.
    progress_log p = { 0 };
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/bytes/100000", .progress = note_progress, .progress_user = &p }, &body, &len) == 200);
    CHECK(p.last == 100000 && (p.total == 100000 || p.total == -1) && len == 100000);  // (the curl program does not pass the length on)
    SDL_free(body), body = NULL;
    p = (progress_log){ .stop_after = 20000 };
    CHECK(gs_http_fetch(&(gs_http_request){ .url = "https://httpbin.org/bytes/100000", .progress = note_progress, .progress_user = &p }, &body, &len) == 0);
}
