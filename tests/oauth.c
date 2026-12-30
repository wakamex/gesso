// gs_oauth_encode and the authorization code grant's address and links always; the device flow against
// Twitch's real endpoints with GS_TEST_NETWORK=1 and a public Client ID in GS_TEST_TWITCH_CLIENT_ID;
// the whole authorization code grant with GS_TEST_OAUTH_ISSUER naming a Dex server that signs in by
// itself (tests/tools/dex.sh runs one).
#include <SDL3/SDL.h>
#include <string.h>

#include "gs_base64.h"
#include "gs_http.h"
#include "gs_oauth.h"
#include "gs_sha256.h"
#include "test.h"

static void challenge_of(const char *verifier, char out[44]) {
    unsigned char digest[32];
    gs_sha256 h;
    gs_sha256_init(&h);
    gs_sha256_update(&h, verifier, strlen(verifier));
    gs_sha256_final(&h, digest);
    gs_base64_encode(digest, sizeof digest, GS_BASE64_URL, out, 44);
}

static void test_code_grant(void) {
    char msg[256], want[600], challenge[44], link[600];
    challenge_of("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk", challenge);  // RFC 7636, appendix B
    CHECK(!strcmp(challenge, "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"));

    gs_oauth_client c = { .authorize_url = "https://example.com/authorize", .token_url = "https://example.invalid/token", .client_id = "an app",
                          .scope = "openid offline_access", .redirect_uri = "gesso-test://callback" };
    gs_oauth_request q, other;
    CHECK(gs_oauth_authorize(&c, NULL, &q, msg, sizeof msg) == GS_OAUTH_OK && gs_oauth_authorize(&c, NULL, &other, msg, sizeof msg) == GS_OAUTH_OK);
    CHECK(strlen(q.state) == 43 && strlen(q.verifier) == 43 && strcmp(q.state, q.verifier) && strcmp(q.state, other.state) && strcmp(q.verifier, other.verifier));
    challenge_of(q.verifier, challenge);
    SDL_snprintf(want, sizeof want, "https://example.com/authorize?response_type=code&client_id=an%%20app&redirect_uri=gesso-test%%3A%%2F%%2Fcallback"
                 "&scope=openid%%20offline_access&state=%s&code_challenge=%s&code_challenge_method=S256", q.state, challenge);
    CHECK(!strcmp(q.url, want) && !strstr(q.url, q.verifier));
    // An address with a query already, and parameters of the app's own.
    c.authorize_url = "https://example.com/authorize?tenant=1";
    CHECK(gs_oauth_authorize(&c, (const char *const[]){ "prompt", "login", "hint", "a&b", NULL }, &q, msg, sizeof msg) == GS_OAUTH_OK);
    CHECK(strstr(q.url, "?tenant=1&response_type=code&") && strstr(q.url, "&code_challenge_method=S256&prompt=login&hint=a%26b"));

    // Links that are not this request's answer leave it waiting, and none of these asks the server anything.
    gs_oauth_token t = { 0 };
    const char *const strangers[] = { "", "gesso-test://callback", "gesso-test://callback?code=abc", "gesso-test://callback?code=abc&state=", "gesso-test://callback?code=abc&state=else" };
    for (size_t i = 0; i < SDL_arraysize(strangers); i++) CHECK(gs_oauth_finish(&c, &q, strangers[i], &t, msg, sizeof msg) == GS_OAUTH_PENDING && msg[0]);
    SDL_snprintf(link, sizeof link, "gesso-test://callback?code=abc#state=%s", q.state);
    CHECK(gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg) == GS_OAUTH_PENDING);
    SDL_snprintf(link, sizeof link, "gesso-test://callback?code=abc&xstate=%s", q.state);
    CHECK(gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg) == GS_OAUTH_PENDING);
    CHECK(gs_oauth_finish(&c, &(gs_oauth_request){ 0 }, "gesso-test://callback?code=abc&state=", &t, msg, sizeof msg) == GS_OAUTH_PENDING);
    // Its own answers, when they hold no code.
    SDL_snprintf(link, sizeof link, "gesso-test://callback?error=access_denied&error_description=The+user%%20said%%20no&state=%s", q.state);
    CHECK(gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg) == GS_OAUTH_DENIED && !strcmp(msg, "The user said no"));
    SDL_snprintf(link, sizeof link, "gesso-test://callback?error=server_error&state=%s", q.state);
    CHECK(gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg) == GS_OAUTH_ERROR && !strcmp(msg, "server_error"));
    SDL_snprintf(link, sizeof link, "gesso-test://callback?state=%s", q.state);
    CHECK(gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg) == GS_OAUTH_ERROR);
}

static void note_location(void *user, const char *name, const char *value) {
    if (!SDL_strcasecmp(name, "Location")) SDL_strlcpy(user, value, 2048);
}

// Follows the server's redirects as a browser would, to the link that leaves for the app.
static bool browse(const char *issuer, const char *url, char link[2048]) {
    char at[4096], next[2048];
    SDL_strlcpy(at, url, sizeof at);
    for (int i = 0; i < 8; i++) {
        char *body = NULL;
        size_t len;
        next[0] = 0;
        gs_http_fetch(&(gs_http_request){ .url = at, .header = note_location, .header_user = next, .timeout_ms = 5000 }, &body, &len);
        SDL_free(body);
        if (!strncmp(next, "gesso-test:", 11)) return SDL_strlcpy(link, next, 2048), true;
        if (!next[0]) return false;
        int host = (int)(strchr(strstr(issuer, "://") + 3, '/') - issuer);
        SDL_snprintf(at, sizeof at, "%.*s%s", next[0] == '/' ? host : 0, issuer, next);
    }
    return false;
}

static void test_code_grant_server(const char *issuer) {
    char authorize[300], token[300], msg[256], link[2048];
    SDL_snprintf(authorize, sizeof authorize, "%s/auth", issuer);
    SDL_snprintf(token, sizeof token, "%s/token", issuer);
    gs_oauth_client c = { .authorize_url = authorize, .token_url = token, .client_id = "gesso-test", .scope = "openid email offline_access", .redirect_uri = "gesso-test://callback" };
    gs_oauth_request q;
    gs_oauth_token t = { 0 }, renewed = { 0 };
    CHECK(gs_oauth_authorize(&c, NULL, &q, msg, sizeof msg) == GS_OAUTH_OK);
    bool came = browse(issuer, q.url, link);
    CHECK(came);
    if (!came) return;
    gs_oauth_result r = gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg);
    CHECK(r == GS_OAUTH_OK && t.access_token[0] && t.refresh_token[0] && t.expires_in > 0);
    if (r != GS_OAUTH_OK) fprintf(stderr, "  finish: %d %s\n", (int)r, msg);
    // The identity token is a JSON Web Token whose second part names the user and this app.
    char claims[3100] = "";
    const char *dot = strchr(t.id_token, '.');
    if (dot) claims[gs_base64_decode(dot + 1, strcspn(dot + 1, "."), claims, sizeof claims - 1)] = 0;
    CHECK(strstr(claims, "\"aud\":\"gesso-test\"") && strstr(claims, "\"email\""));
    CHECK(gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg) != GS_OAUTH_OK);  // a code works once
    CHECK(gs_oauth_refresh(&c, t.refresh_token, &renewed, msg, sizeof msg) == GS_OAUTH_OK && renewed.access_token[0] && renewed.id_token[0]);
    // A code taken by someone without the verifier is worth nothing.
    CHECK(gs_oauth_authorize(&c, NULL, &q, msg, sizeof msg) == GS_OAUTH_OK && browse(issuer, q.url, link));
    q.verifier[0] = q.verifier[0] == 'A' ? 'B' : 'A';
    CHECK(gs_oauth_finish(&c, &q, link, &t, msg, sizeof msg) == GS_OAUTH_INVALID);
}

void test_oauth(void) {
    char out[64];
    CHECK(gs_oauth_encode("user:read:follows a/b", out, sizeof out) == 29 && !strcmp(out, "user%3Aread%3Afollows%20a%2Fb"));
    CHECK(gs_oauth_encode("abcdef", out, 4) == 0);

    test_code_grant();
    const char *issuer = SDL_getenv("GS_TEST_OAUTH_ISSUER");
    if (issuer) test_code_grant_server(issuer);

    const char *id = SDL_getenv("GS_TEST_TWITCH_CLIENT_ID");
    if (!SDL_GetHintBoolean("GS_TEST_NETWORK", false) || !id || !id[0]) return;
    gs_oauth_client twitch = { .device_url = "https://id.twitch.tv/oauth2/device", .token_url = "https://id.twitch.tv/oauth2/token",
                               .client_id = id, .scope = "user:read:follows", .scope_field = "scopes" };
    gs_oauth_device d = { 0 };
    char msg[256];
    CHECK(gs_oauth_start(&twitch, &d, msg, sizeof msg) == GS_OAUTH_OK);
    CHECK(d.user_code[0] && strstr(d.verification_uri, "twitch.tv") && d.interval > 0);
    gs_oauth_token t = { 0 };
    gs_oauth_result r = gs_oauth_poll(&twitch, &d, &t, msg, sizeof msg);
    CHECK(r == GS_OAUTH_PENDING);
    if (r != GS_OAUTH_PENDING) fprintf(stderr, "  poll: %d %s\n", (int)r, msg);
    r = gs_oauth_refresh(&twitch, "not-a-refresh-token", &t, msg, sizeof msg);
    CHECK(r == GS_OAUTH_INVALID);
    if (r != GS_OAUTH_INVALID) fprintf(stderr, "  refresh: %d %s\n", (int)r, msg);
}
