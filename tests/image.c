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
    CHECK(gs_images_get(im, "flat", 10, 10) != NULL);
    // A WebP, still and animated (its first frame): its size from its header, and a texture.
    size_t webp_len = 0, anim_len = 0;
    void *webp = SDL_LoadFile("tests/gifs/still.webp", &webp_len), *anim = SDL_LoadFile("tests/gifs/anim.webp", &anim_len);
    CHECK(webp && anim && gs_images_put(im, "still.webp", webp, webp_len) && gs_images_put(im, "anim.webp", anim, anim_len));
    CHECK(gs_images_size(im, "still.webp", &w, &h) && w == 5 && h == 3);
    CHECK(gs_images_size(im, "anim.webp", &w, &h) && w == 8 && h == 8);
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
    free(png.p), free(jpg.p), free(turned.p);
    SDL_DestroyRenderer(r), SDL_DestroyWindow(win);
    SDL_Quit();
}
