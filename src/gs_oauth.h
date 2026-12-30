// Signing in with OAuth 2.0 in the user's own browser, in one of two ways: the device authorization
// grant (RFC 8628), where the app shows a short code, the user enters it on the provider's page and
// the app polls until the provider hands over tokens; or the authorization code grant with PKCE
// (RFC 7636, S256), where the provider's page sends the browser on to a link the app receives. No
// embedded browser and no client secret for public clients. The provider's endpoints and quirks are
// parameters, so the same code signs in to Twitch, Google, GitHub or Microsoft. Requests go through
// gs_http, so call these from a worker thread (gs_oauth_authorize alone makes none).
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *device_url;      // where a code is requested
    const char *token_url;       // where codes and refresh tokens are exchanged for tokens
    const char *client_id;
    const char *client_secret;   // NULL for a public client (Google's device flow needs one)
    const char *scope;           // space-separated
    const char *scope_field;     // the device request's scope field: NULL for RFC 8628's "scope" (Twitch takes "scopes")
    const char *authorize_url;   // the page the authorization code grant opens
    const char *redirect_uri;    // where that page sends the browser afterwards, as registered with the provider
} gs_oauth_client;

typedef struct {
    char device_code[1024], user_code[64], verification_uri[512];
    double interval;   // seconds to wait between polls; raised when the provider asks to slow down
    double expires_in; // seconds the code lasts from when it was issued
} gs_oauth_device;

typedef struct {
    char access_token[4096], refresh_token[4096], scope[1024];
    double expires_in;  // seconds; 0 when the provider did not say
    char id_token[4096];  // who signed in, a JSON Web Token (OpenID Connect, scope "openid"); "" when the provider sent none
} gs_oauth_token;

typedef enum {
    GS_OAUTH_OK,
    GS_OAUTH_PENDING,    // the user has not finished on the provider's page yet: poll again, or wait for another link
    GS_OAUTH_SLOW_DOWN,  // the same, polling too often: the interval has been raised
    GS_OAUTH_DENIED,     // the user declined
    GS_OAUTH_EXPIRED,    // the code ran out: start again
    GS_OAUTH_INVALID,    // the code or refresh token is not (or no longer) valid: sign in again
    GS_OAUTH_NETWORK,    // no answer from the provider: try again later
    GS_OAUTH_ERROR,      // anything else; the message says what
} gs_oauth_result;

// Each writes the provider's own explanation, or a description of the failure, to `message`.
gs_oauth_result gs_oauth_start(const gs_oauth_client *c, gs_oauth_device *d, char *message, size_t size);
gs_oauth_result gs_oauth_poll(const gs_oauth_client *c, gs_oauth_device *d, gs_oauth_token *t, char *message, size_t size);
// Both grants' tokens are renewed the same way.
gs_oauth_result gs_oauth_refresh(const gs_oauth_client *c, const char *refresh_token, gs_oauth_token *t, char *message, size_t size);

// The authorization code grant. gs_oauth_authorize makes the address to open with SDL_OpenURL and what
// the app keeps, in memory, until the answer comes. `extra` is NULL or name and value pairs ended by
// a NULL name, added to the address as they are ("prompt", "login", NULL).
typedef struct {
    char url[4096];
    char state[44];     // comes back in the answer, which proves the answer is to this request
    char verifier[44];  // sent with the code, which proves the code is used by who asked for it
} gs_oauth_request;
gs_oauth_result gs_oauth_authorize(const gs_oauth_client *c, const char *const *extra, gs_oauth_request *q, char *message, size_t size);
// Takes the link the browser was sent to, `redirect_uri` with the answer in its query, and exchanges
// the code in it for tokens. Only the query counts, since systems rewrite the rest of a link. GS_OAUTH_PENDING for a link that does not carry this request's state: any
// page can open a link to the app, and one left open from an earlier try does, so go on waiting.
// After GS_OAUTH_NETWORK the same link may be tried again. gs_desk.h's gs_scheme_claim has such a link
// reach the app.
gs_oauth_result gs_oauth_finish(const gs_oauth_client *c, const gs_oauth_request *q, const char *link, gs_oauth_token *t, char *message, size_t size);

// Percent-encodes `value` for a URL query or a form body ("a b" becomes "a%20b"). Returns the
// length written, or 0 when it does not fit.
size_t gs_oauth_encode(const char *value, char *out, size_t size);
