// gs_image: an image handed over, its size, a thumbnail and the whole of it, a photo that says how
// it is to be turned, WebP files; and gs_ui's view of one, zoomed and moved.
#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>

#include "gs_image.h"
#include "gs_ui.h"
#include "stb_image_write.h"
#include "test.h"

typedef struct { uint8_t *p; size_t n; } bytes;

static void append(void *user, void *data, int size) {
    bytes *b = user;
    b->p = realloc(b->p, b->n + (size_t)size);
    memcpy(b->p + b->n, data, (size_t)size), b->n += (size_t)size;
}

static float channel(SDL_Surface *s, int x, int y, int which) {
    Uint8 c[4];
    return SDL_ReadSurfacePixel(s, x, y, &c[0], &c[1], &c[2], &c[3]) ? c[which] / 255.0f : -1;
}

static SDL_Mutex *hold;
static void held(void *user) { SDL_LockMutex(hold), SDL_UnlockMutex(hold); }

static bool sized_so(SDL_Texture *t, int w, int h) {
    float tw = 0, th = 0;
    return t && SDL_GetTextureSize(t, &tw, &th) && tw == w && th == h;
}

// Draws "p" at n sizes in one frame, and says whether each came as a texture of its own size.
static bool draw_sizes(gs_images *im, const char *url, const int (*sizes)[2], int n) {
    bool all = true;
    for (int i = 0; i < n; i++) all &= sized_so(gs_images_get(im, url, sizes[i][0], sizes[i][1]), sizes[i][0], sizes[i][1]);
    return all;
}

// How often a file is decoded: once for each size it is drawn at, and not at all for sizes passed through.
static void test_image_sizes(SDL_Renderer *r, bytes png) {
    static const int two[][2] = { { 30, 20 }, { 12, 12 } };
    int most[8][2];
    for (int i = 0; i < 8; i++) most[i][0] = 10 + i, most[i][1] = 10;
    gs_jobs *jobs = gs_jobs_new(2);
    gs_images *im = gs_images_new(r, jobs, 8 << 20);
    CHECK(gs_images_put(im, "p", png.p, png.n));
    SDL_LockMutex(hold = SDL_CreateMutex());
    gs_jobs_add(jobs, held, NULL), gs_jobs_add(jobs, held, NULL);  // (both workers kept busy)
    for (int i = 0; i < 3; i++) CHECK(gs_images_get(im, "p", 30, 20) == NULL && gs_images_end_frame(im));  // decoded on a worker first, and frames asked for until then
    SDL_UnlockMutex(hold);
    gs_jobs_wait(jobs);
    SDL_DestroyMutex(hold);
    CHECK(gs_images_end_frame(im) && gs_images_decodes(im) == 1);
    // A second size is drawn from the first until it is there, and then both cost nothing.
    CHECK(sized_so(gs_images_get(im, "p", 30, 20), 30, 20) && sized_so(gs_images_get(im, "p", 12, 12), 30, 20));
    bool there = false;
    for (int i = 0; i < 200 && !there; i++) gs_images_end_frame(im), SDL_Delay(5), there = draw_sizes(im, "p", two, 2);
    gs_images_end_frame(im);
    CHECK(there && draw_sizes(im, "p", two, 2) && gs_images_decodes(im) == 2);
    for (int i = 0; i < 100; i++) CHECK(draw_sizes(im, "p", two, 2) && !gs_images_end_frame(im));
    CHECK(gs_images_decodes(im) == 2);
    // A window resized: each frame a new size, for longer than one takes to settle. Then it stays, and
    // the cache asks for frames until its size is there.
    for (int i = 0; i < 40; i++) {
        CHECK(gs_images_get(im, "p", 31 + i, 20 + i / 2) != NULL && gs_images_end_frame(im));
        SDL_Delay(5);
    }
    CHECK(gs_images_decodes(im) == 2);
    int frames = 0;
    for (; frames < 400 && !sized_so(gs_images_get(im, "p", 80, 40), 80, 40); frames++) {
        bool again = gs_images_end_frame(im);
        if (!again) gs_jobs_wait(jobs), again = gs_images_end_frame(im);  // (a worker is on it, and says when it is done)
        CHECK(again);
        SDL_Delay(5);
    }
    gs_images_end_frame(im);  // (which may still say that it came)
    CHECK(frames > 5 && frames < 400 && gs_images_decodes(im) == 3 && sized_so(gs_images_get(im, "p", 80, 40), 80, 40) && !gs_images_end_frame(im));
    // More sizes at once than there are places: those without one are drawn from another, and nothing is
    // made again and again, in whichever order they are drawn.
    for (int i = 0; i < 80; i++) {
        for (int k = 0; k < 8; k++) CHECK(gs_images_get(im, "p", most[i & 1 ? k : 7 - k][0], 10) != NULL);
        gs_images_end_frame(im), SDL_Delay(5);
    }
    gs_jobs_wait(jobs);
    int before = gs_images_decodes(im);
    for (int i = 0; i < 80; i++) {
        for (int k = 0; k < 8; k++) gs_images_get(im, "p", most[i & 1 ? k : 7 - k][0], 10);
        gs_images_end_frame(im), SDL_Delay(5);
    }
    gs_jobs_wait(jobs);
    CHECK(before <= 9 && gs_images_decodes(im) == before);
#ifndef _WIN32
    // Two sizes wanted while it downloads (a file: URL, which WinHTTP does not take): one decode for both.
    char path[1100], url[1200], *pref = SDL_GetPrefPath("gesso", "tests");
    SDL_snprintf(path, sizeof path, "%simage-sizes.png", pref);
    SDL_free(pref);
    CHECK(SDL_SaveFile(path, png.p, png.n));
    SDL_snprintf(url, sizeof url, "file://%s", path);
    for (char *p = strchr(url, ' '); p; p = strchr(p, ' ')) memmove(p + 3, p + 1, strlen(p + 1) + 1), memcpy(p, "%20", 3);  // ("Application Support")
    before = gs_images_decodes(im);
    SDL_LockMutex(hold = SDL_CreateMutex());
    gs_jobs_add(jobs, held, NULL), gs_jobs_add(jobs, held, NULL);  // (both workers kept busy until both sizes are asked for)
    CHECK(!gs_images_get(im, url, 30, 20) && !gs_images_get(im, url, 12, 12));
    SDL_UnlockMutex(hold);
    gs_jobs_wait(jobs);
    SDL_DestroyMutex(hold);
    CHECK(draw_sizes(im, url, two, 2) && gs_images_decodes(im) == before + 1);
    SDL_RemovePath(path);
#endif
    gs_images_free(im), gs_jobs_free(jobs);

    // Without workers an image handed over is there in the call that asks, at every size.
    im = gs_images_new(r, NULL, 8 << 20);
    CHECK(gs_images_put(im, "p", png.p, png.n));
    for (int i = 0; i < 20; i++) {
        CHECK(draw_sizes(im, "p", two, 2));
        gs_images_end_frame(im);
    }
    CHECK(gs_images_decodes(im) == 2);
    gs_images_free(im);
}

void test_image(void) {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
    if (!SDL_Init(SDL_INIT_VIDEO)) return;
    SDL_PropertiesID p = SDL_CreateProperties();  // (as tests/ui.c makes its window, for macOS)
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, 200);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, 200);
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_EXTERNAL_GRAPHICS_CONTEXT_BOOLEAN, true);
    SDL_Window *win = SDL_CreateWindowWithProperties(p);
    SDL_DestroyProperties(p);
    SDL_Renderer *r = win ? SDL_CreateRenderer(win, NULL) : NULL;
    CHECK(r);
    if (!r) return SDL_Quit();
    gs_jobs *jobs = gs_jobs_new(1);
    gs_images *im = gs_images_new(r, jobs, 8 << 20);

    // A picture 40 by 20: its left half red, its right half blue.
    uint8_t px[40 * 20 * 4];
    for (int i = 0; i < 40 * 20; i++) px[4 * i] = i % 40 < 20 ? 255 : 0, px[4 * i + 1] = 0, px[4 * i + 2] = i % 40 < 20 ? 0 : 255, px[4 * i + 3] = 255;
    bytes png = { 0 }, jpg = { 0 };
    stbi_write_png_to_func(append, &png, 40, 20, 4, px, 160);
    stbi_write_jpg_to_func(append, &jpg, 40, 20, 4, px, 95);
    // The same as a JPEG that says it is to be turned a quarter clockwise (orientation 6), as a phone held upright writes it.
    static const uint8_t exif[] = { 0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0, 0, 0, 0, 0 };
    bytes turned = { malloc(jpg.n + sizeof exif), jpg.n + sizeof exif };
    memcpy(turned.p, jpg.p, 2), memcpy(turned.p + 2, exif, sizeof exif), memcpy(turned.p + 2 + sizeof exif, jpg.p + 2, jpg.n - 2);
    CHECK(gs_images_put(im, "flat", png.p, png.n) && gs_images_put(im, "turned", turned.p, turned.n));
    size_t got = 0;
    void *file = gs_images_file(im, "flat", &got);  // (the file as put, for saving it; none for a name not held)
    CHECK(file && got == png.n && !memcmp(file, png.p, got));
    SDL_free(file);
    CHECK(!gs_images_file(im, "never-put", &got));

    int w = 0, h = 0;
    CHECK(gs_images_size(im, "flat", &w, &h) && w == 40 && h == 20);
    CHECK(gs_images_size(im, "turned", &w, &h) && w == 20 && h == 40);  // the right way up
    CHECK(gs_images_get(im, "flat", 10, 10) == NULL);  // (decoded on a worker first)
    gs_jobs_wait(jobs);
    CHECK(gs_images_get(im, "flat", 10, 10) != NULL);
    // A WebP, still and animated (its first frame): its size from its header, and a texture.
    size_t webp_len = 0, anim_len = 0;
    void *webp = SDL_LoadFile("tests/gifs/still.webp", &webp_len), *anim = SDL_LoadFile("tests/gifs/anim.webp", &anim_len);
    CHECK(webp && anim && gs_images_put(im, "still.webp", webp, webp_len) && gs_images_put(im, "anim.webp", anim, anim_len));
    CHECK(gs_images_size(im, "still.webp", &w, &h) && w == 5 && h == 3);
    CHECK(gs_images_size(im, "anim.webp", &w, &h) && w == 8 && h == 8);
    gs_images_get(im, "still.webp", 5, 3), gs_images_get(im, "anim.webp", 8, 8), gs_jobs_wait(jobs);
    CHECK(gs_images_get(im, "still.webp", 5, 3) != NULL && gs_images_get(im, "anim.webp", 8, 8) != NULL);
    SDL_free(webp), SDL_free(anim);
    // Copied: a PNG as its own file, and as BMP; a photo that says how it is turned the right way up in both.
    CHECK(!gs_images_copy(im, "never-put") && gs_images_copy(im, "flat"));
    void *clip = SDL_GetClipboardData("image/png", &got);
    CHECK(clip && got == png.n && !memcmp(clip, png.p, got));
    SDL_free(clip);
    CHECK(gs_images_copy(im, "turned"));
#ifdef SDL_PLATFORM_WINDOWS
    CHECK(!SDL_HasClipboardData("image/png"));  // a photo with nothing see-through goes as BMP alone
    for (int i = 1; i < 2; i++) {
#else
    for (int i = 0; i < 2; i++) {
#endif
        clip = SDL_GetClipboardData(i ? "image/bmp" : "image/png", &got);
        SDL_IOStream *io = clip ? SDL_IOFromConstMem(clip, got) : NULL;
        SDL_Surface *c = io ? i ? SDL_LoadBMP_IO(io, true) : SDL_LoadPNG_IO(io, true) : NULL;
        CHECK(c && c->w == 20 && c->h == 40);
        if (c) CHECK(channel(c, 10, 5, 0) > 0.8f && channel(c, 10, 5, 2) < 0.2f && channel(c, 10, 35, 2) > 0.8f && channel(c, 10, 35, 0) < 0.2f);
        SDL_DestroySurface(c), SDL_free(clip);
    }
    CHECK(gs_images_full(im, "turned", &w, &h) == NULL);  // decoded on a worker first
    gs_jobs_wait(jobs);
    CHECK(gs_images_end_frame(im));  // which says to draw again
    SDL_Texture *full = gs_images_full(im, "turned", &w, &h);
    CHECK(full && w == 20 && h == 40);
    SDL_Texture *flat = gs_images_full(im, "flat", NULL, NULL);
    gs_jobs_wait(jobs);
    flat = gs_images_full(im, "flat", &w, &h);
    CHECK(flat && w == 40 && h == 20);

    // Turned, the red half is at the top.
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    if (full) SDL_RenderTexture(r, full, NULL, &(SDL_FRect){ 0, 0, 20, 40 });
    SDL_Surface *s = SDL_RenderReadPixels(r, NULL);
    if (s && full) CHECK(channel(s, 10, 5, 0) > 0.8f && channel(s, 10, 5, 2) < 0.2f && channel(s, 10, 35, 2) > 0.8f && channel(s, 10, 35, 0) < 0.2f);
    SDL_DestroySurface(s);

    // The view: fitted and never enlarged at first, zoomed by the wheel and the keys, moved by a drag.
    gs_fontset *fs = gs_fontset_new();
    gs_ui *ui = gs_ui_new(win, r, fs);
    gs_rect area = { 0, 0, 200, 200 };
    SDL_Texture *big = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 800, 400);
    #define FRAME(id, t) (gs_ui_begin(ui), gs_ui_image_view(ui, area, id, t), gs_ui_end(ui))
    if (flat && big) {
        FRAME("small", flat);
        CHECK(gs_ui_image_zoom(ui, "small") == 1);  // smaller than the area: at its own size
        FRAME("big", big);
        CHECK_NEAR(gs_ui_image_zoom(ui, "big"), 0.25, 1e-6);  // 800 wide in 200
        SDL_Event move = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .x = 100, .y = 100 } }, wheel = { .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .y = 1 } };
        gs_ui_event(ui, &move), gs_ui_event(ui, &wheel), FRAME("big", big);
        CHECK_NEAR(gs_ui_image_zoom(ui, "big"), 0.3, 1e-6);
        SDL_Event wheel_out = { .wheel = { .type = SDL_EVENT_MOUSE_WHEEL, .y = -5 } };
        gs_ui_event(ui, &wheel_out), FRAME("big", big);
        CHECK_NEAR(gs_ui_image_zoom(ui, "big"), 0.25, 1e-6);  // no smaller than fitted
        // Pinched: spread to twice as far apart, in two steps, then back.
        SDL_Event spread = { .pinch = { .type = SDL_EVENT_PINCH_UPDATE, .scale = 1.4142135f } };
        gs_ui_event(ui, &spread), gs_ui_event(ui, &spread), FRAME("big", big);
        CHECK_NEAR(gs_ui_image_zoom(ui, "big"), 0.5, 1e-4);
        SDL_Event close = { .pinch = { .type = SDL_EVENT_PINCH_UPDATE, .scale = 0.5f } };
        gs_ui_event(ui, &close), FRAME("big", big);
        CHECK_NEAR(gs_ui_image_zoom(ui, "big"), 0.25, 1e-4);
        gs_ui_focus(ui, "big");
        SDL_Event one = { .key = { .type = SDL_EVENT_KEY_DOWN, .key = SDLK_1, .down = true } }, zero = { .key = { .type = SDL_EVENT_KEY_DOWN, .key = SDLK_0, .down = true } };
        gs_ui_event(ui, &one), FRAME("big", big);
        CHECK(gs_ui_image_zoom(ui, "big") == 1);
        gs_ui_event(ui, &zero), FRAME("big", big);
        CHECK_NEAR(gs_ui_image_zoom(ui, "big"), 0.25, 1e-6);
        // A double click goes to its own size, and another back to fitted.
        for (int click = 0; click < 4; click++) {
            SDL_Event down = { .button = { .type = SDL_EVENT_MOUSE_BUTTON_DOWN, .button = SDL_BUTTON_LEFT, .down = true, .x = 100, .y = 100 } }, up = down;
            up.button.type = SDL_EVENT_MOUSE_BUTTON_UP, up.button.down = false;
            gs_ui_event(ui, &down), gs_ui_event(ui, &up), FRAME("big", big);
            if (click == 1) CHECK(gs_ui_image_zoom(ui, "big") == 1);
            if (click == 3) CHECK_NEAR(gs_ui_image_zoom(ui, "big"), 0.25, 1e-6);
        }
        // Fitted, the picture is 200 by 100 across the middle: a click above it is a click beside it, one
        // on it is not, nor a drag that ends above it, nor the second click of a double click.
        #define CLICKED(id, t) (gs_ui_begin(ui), beside = gs_ui_image_view(ui, area, id, t), gs_ui_end(ui), beside)
        bool beside;
        SDL_Delay(450);  // (after the double clicks above)
        SDL_Event down = { .button = { .type = SDL_EVENT_MOUSE_BUTTON_DOWN, .button = SDL_BUTTON_LEFT, .down = true, .x = 100, .y = 20 } }, up = down;
        up.button.type = SDL_EVENT_MOUSE_BUTTON_UP, up.button.down = false;
        SDL_Event there = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .x = 100, .y = 20 } };
        gs_ui_event(ui, &there), gs_ui_event(ui, &down); CHECK(!CLICKED("big", big));
        gs_ui_event(ui, &up); CHECK(CLICKED("big", big));
        gs_ui_event(ui, &down), gs_ui_event(ui, &up); CHECK(!CLICKED("big", big));  // (the second click of a double click: it zooms)
        CHECK(gs_ui_image_zoom(ui, "big") == 1);
        gs_ui_event(ui, &zero), FRAME("big", big);
        SDL_Delay(450);
        down.button.y = up.button.y = 100;
        gs_ui_event(ui, &down), gs_ui_event(ui, &up); CHECK(!CLICKED("big", big));  // on the picture
        SDL_Delay(450);
        SDL_Event away = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .x = 100, .y = 20 } };
        up.button.y = 20;
        gs_ui_event(ui, &down); CHECK(!CLICKED("big", big));
        gs_ui_event(ui, &away); CHECK(!CLICKED("big", big));
        gs_ui_event(ui, &up); CHECK(!CLICKED("big", big));  // a drag from the picture that ends beside it
        SDL_Delay(450);
        down.button.y = 20, up.button.x = 150;
        SDL_Event along = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .x = 150, .y = 20 } };
        gs_ui_event(ui, &there), gs_ui_event(ui, &down); CHECK(!CLICKED("big", big));
        gs_ui_event(ui, &along); CHECK(!CLICKED("big", big));
        gs_ui_event(ui, &up); CHECK(!CLICKED("big", big));  // a drag beside it
        // A small picture at its own size: a double click beside it leaves it as it is, and only its first click counts.
        SDL_Delay(450);
        down.button.x = up.button.x = 2, down.button.y = up.button.y = 2;
        SDL_Event corner = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .x = 2, .y = 2 } };
        gs_ui_event(ui, &corner), gs_ui_event(ui, &down), gs_ui_event(ui, &up); CHECK(CLICKED("small", flat));
        gs_ui_event(ui, &down), gs_ui_event(ui, &up); CHECK(!CLICKED("small", flat));
    }
    // A finger dragged on a touch screen moves a zoomed picture: 400 by 200, red on the left and blue on
    // the right, at its own size in the area shows its middle, red then blue; dragged left 100 points,
    // its right half, blue all across.
    SDL_Texture *halves = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 400, 200);
    Uint32 *two = malloc(400 * 200 * 4);
    for (int i = 0; two && i < 400 * 200; i++) two[i] = i % 400 < 200 ? 0xff0000ffu : 0xffff0000u;  // (RGBA32: red in the low byte)
    if (halves && two && SDL_UpdateTexture(halves, NULL, two, 400 * 4)) {
        gs_ui_focus(ui, "halves");
        SDL_Event one = { .key = { .type = SDL_EVENT_KEY_DOWN, .key = SDLK_1, .down = true } };
        FRAME("halves", halves), gs_ui_event(ui, &one), FRAME("halves", halves);
        SDL_Surface *before = SDL_RenderReadPixels(r, NULL);
        CHECK(before && channel(before, 50, 100, 0) > 0.8f && channel(before, 150, 100, 2) > 0.8f);
        SDL_DestroySurface(before);
        SDL_Event down = { .button = { .type = SDL_EVENT_MOUSE_BUTTON_DOWN, .which = SDL_TOUCH_MOUSEID, .button = SDL_BUTTON_LEFT, .down = true, .x = 150, .y = 100 } };
        SDL_Event left = { .motion = { .type = SDL_EVENT_MOUSE_MOTION, .which = SDL_TOUCH_MOUSEID, .x = 50, .y = 100 } };
        gs_ui_event(ui, &down), gs_ui_event(ui, &left), FRAME("halves", halves);
        SDL_Surface *after = SDL_RenderReadPixels(r, NULL);
        CHECK(after && channel(after, 50, 100, 2) > 0.8f && channel(after, 150, 100, 2) > 0.8f);
        SDL_DestroySurface(after);
    }
    free(two), SDL_DestroyTexture(halves);
    SDL_DestroyTexture(big);
    gs_ui_free(ui), gs_fontset_free(fs);
    gs_images_free(im), gs_jobs_free(jobs);
    test_image_sizes(r, png);
    free(png.p), free(jpg.p), free(turned.p);
    SDL_DestroyRenderer(r), SDL_DestroyWindow(win);
    SDL_Quit();
}
