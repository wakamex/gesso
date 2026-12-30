#include "gs_ui.h"

#include "gs_draw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ANDROID__
#include "gs_android.h"
#endif
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#define STATES 128     // widgets with state between frames (ids hashed into a small table)
#define FLOATING 64    // rows drawn in the floating layer per frame
#define KEYS 256       // key presses kept per frame (an on-screen keyboard's correction is a key for each character it takes out)
#define STOPS 256      // controls in the Tab order per frame
#define DIM 0.45f      // the opacity of controls drawn disabled and dimmed
#define TOOLTIP_MS 500
#define TOOLTIP_W 280    // the widest a tooltip gets before its text wraps, in points
#define BLINK_MS 530
#define OUTSIDE -1e6f  // where the pointer is once it has left the window

// ---- Rectangles ----

gs_rect gs_cut_left(gs_rect *r, float w) { w = fminf(w, r->w); gs_rect c = { r->x, r->y, w, r->h }; r->x += w, r->w -= w; return c; }
gs_rect gs_cut_right(gs_rect *r, float w) { w = fminf(w, r->w); r->w -= w; return (gs_rect){ r->x + r->w, r->y, w, r->h }; }
gs_rect gs_cut_top(gs_rect *r, float h) { h = fminf(h, r->h); gs_rect c = { r->x, r->y, r->w, h }; r->y += h, r->h -= h; return c; }
gs_rect gs_cut_bottom(gs_rect *r, float h) { h = fminf(h, r->h); r->h -= h; return (gs_rect){ r->x, r->y + r->h, r->w, h }; }
gs_rect gs_inset(gs_rect r, float d) { return (gs_rect){ r.x + d, r.y + d, fmaxf(0, r.w - 2 * d), fmaxf(0, r.h - 2 * d) }; }
bool gs_rect_contains(gs_rect r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

// ---- State ----

typedef struct {
    uint32_t id;
    uint64_t frame;   // last drawn
    float scroll;     // a list's offset, in points
    int cursor;       // a field's cursor, a byte offset
    bool open;        // a dropdown or menu
    uint64_t opened;  // the frame it opened in
    bool all;         // a field's whole text is selected
    int anchor;       // a text area's selection runs from here to the cursor...
    bool anchored;    // ...when it has one
    bool away;        // a flow is scrolled off its end
    int prepended;    // rows added in front of a flow, to be told apart from rows added after
    int show;         // the row a flow is to bring into view when next drawn, counted from 1; 0 for none
    float want_x;     // the column a text area's cursor keeps moving up and down along
    bool want;
    float from, to, value;  // an eased value: where it set out from, where it is going, where it is
    uint64_t since;         // when it set out
    bool eased;
    float zoom, cx, cy;     // an image view: screen pixels to an image pixel, and the image's point at the view's centre
    bool fitted;            // ...which stays fitted to its area until the user zooms
    bool margin, strayed;   // its press was beside the picture; and the pointer then moved, or the press zoomed
    gs_rect view;           // a page's area
    float extent, grab;     // the height of its content; where on its scroll thumb the pointer holds it
    float shown_scroll;     // where it was scrolled at the last frame...
    uint64_t moved_at;      // ...and when it last moved, for a thumb that fades on a touch screen
} widget;

typedef enum { FL_FILL, FL_TEXT, FL_FRAME, FL_ROUND, FL_OUTLINE } fl_kind;
typedef struct { fl_kind kind; gs_rect r; SDL_FColor c; char text[160]; float px; int align; float radius, width; gs_fontset *fonts; } fl_item;

#define WRAPS 256      // texts kept wrapped
#define HISTORIES 4    // fields and text areas whose edits can be undone
#define UNDOS 100      // the steps each keeps
#define PLACE_REST_MS 500  // how long a moved window rests before its place is saved
#define PAUSE_MS 1000  // typing after a pause this long is a step of its own

typedef struct { char *text; int size4, width4, max; gs_fontset *fonts; gs_wrap *wrap; uint32_t runs; } wrap_entry;  // runs: the spans' fonts, for a text in several (0 for one)

// A field's or text area's text, cursor and selection at one moment.
typedef struct { char *text; int cursor, anchor; bool anchored, all; } snapshot;
enum { EDIT_TYPE = 1, EDIT_DELETE, EDIT_ONE };  // typing, deleting a character at a time, and edits that are each a step
// What a control can undo and redo. `last` is the text it left in the buffer, so a text the app put
// there is told from its own and starts a fresh history. `kind`, `at` and `end` are the edit being
// grouped: its kind, when it last added to the step, and where it left the cursor.
typedef struct {
    uint32_t id;
    uint64_t frame;
    char *last;
    snapshot undo[UNDOS], redo[UNDOS];
    int nundo, nredo, kind, end;
    uint64_t at;
} history;

typedef struct { uint32_t id, page; gs_rect r; } stop;  // a control the Tab key reaches, and the page it is in
typedef struct { gs_rect r; bool on; } clip_state;

typedef struct {
    float x, y, wheel;
    float pan;   // points a finger dragged the content under it down (up when negative)
    float pan_x; // and right (left when negative), which only a picture's view takes
    float pinch; // how far two fingers pinched: the log of the scale, more than 0 spreading apart
    bool down, pressed, released;
    int clicks;  // of the last press: 2 for a double click, 3 for a triple
    SDL_Keycode keys[KEYS];
    SDL_Keymod mods[KEYS];
    SDL_Scancode scans[KEYS];
    bool own[KEYS];     // the key is an on-screen keyboard's edit put into keys, not one pressed
    int text_at[KEYS];  // how much of text had come before each key: an on-screen keyboard's
                        // corrections come as backspaces between pieces of text, in an order that counts
    int nkeys;
    char *text;  // what was typed, grown as it needs: an on-screen keyboard's paste comes as one piece
    size_t text_cap;
} input;

static input input_new(void) { return (input){ .text = calloc(1, 256), .text_cap = 256 }; }

static void typed_add(input *p, const char *more) {
    size_t have = strlen(p->text), n = strlen(more);
    if (have + n + 1 > p->text_cap) {
        char *bigger = realloc(p->text, have + n + 256);
        if (!bigger) return;
        p->text = bigger, p->text_cap = have + n + 256;
    }
    memcpy(p->text + have, more, n + 1);
}

struct gs_ui {
    SDL_Window *win;
    SDL_Renderer *r;
    gs_glyphs *glyphs;
    gs_fontset *fonts, *own_fonts;  // the fonts text is drawn with now, and the ones it was made with
    gs_ui_style style;
    float scale, opacity;
    float zoom;              // points to window coordinates: the app's own scale on top of the display's
    gs_rect area;            // the window's safe area, in points: what gs_ui_begin returns
    gs_rect window;          // the whole window, in points
    uint64_t frame, now;
    input pending, in;
    // A finger on a touch screen, which SDL hands over as the left button. It scrolls what is under
    // where it went down, and a fling carries on after it lifts; held still for a long press, it
    // presses there, so a drag then selects; lifted before it moved, it is a tap, a click.
    struct {
        enum { TOUCH_NONE, TOUCH_WAIT, TOUCH_PAN, TOUCH_HOLD } mode;
        float x, y, last_x, last_y, velocity, fling;  // velocity and fling in points a second
        uint64_t at, moved_at, fling_at;
        bool stopping;  // it went down on a fling, which it stops rather than tapping
        gs_rect flung;  // what the fling scrolls
    } touch;
    bool touching;  // the pointer last moved by touch rather than by a mouse
    // The floating toolbar over a selection made by a long press (Android): where this frame drew
    // what is selected and the caret, whether in a field, and where the toolbar was put.
    gs_rect selected_at, caret_at, toolbar_at;
    bool selected_any, selected_editable, caret_any, long_pressed, toolbar_shown;
    // The two ends of what is selected, as drawn this frame and the last: the field, text area or text
    // each is in (and the text's selection group), its offset there, and its stretch of the line,
    // where its handle hangs. While a handle is dragged (1 the start's, 2 the end's) the other end
    // anchors the selection and the pointer is read `lift` points higher, on the line the finger is under.
    // (each end's page, and the clip it was drawn in: a handle shows only while its end does)
    struct { uint32_t id, group, page; int offset; gs_rect r, clip; bool editable; } ends_now[2], ends[2];
    gs_rect handle_at[2];
    bool handles_shown, handle_begins, magnifying, long_pressed_before;
    int handle;
    float lift;
    bool taken[KEYS];
    float press_x, press_y;  // where the left button went down
    uint64_t press_at, press_before;  // when it went down, and the time before that, for a double click
    float before_x, before_y;
    char composition[128];   // the input method's text being composed
    uint32_t focus, drag;    // the widget with the keyboard; the slider being dragged
    uint32_t selecting;      // the text being selected in, through the frame the button comes up in
    int select_unit, select_lo, select_hi;  // what its drag selects by (1 characters, 2 words, 3 paragraphs) and the unit it began on
    uint32_t group, select_group;  // the group texts drawn now belong to (gs_ui_select_group); the one the selection began in
    bool select_began;             // a selection began in a text of select_group this frame
    float anchor_top;              // where the text it began in is on screen, as last drawn; far off when it is not drawn
    bool anchor_seen;              // ...which it was this frame
    uint32_t list_id, select_list; // the list or flow being drawn; the one the selection's texts are in
    uint32_t select_page;          // the page the selection's texts are in, which scrolls as it is dragged to an edge
    uint64_t select_scrolled;      // when a flow last scrolled for the selection
    bool marked;             // the keyboard moved the focus last, so the control that has it is marked
    stop stops[STOPS], last_stops[STOPS];  // the Tab order: this frame's as it is drawn, and the last frame's, which Tab walks
    int nstops, nlast;
    bool disabled, dim;      // controls drawn now take no input; and are faded
    clip_state clip, list_clip;  // the clip in force, which the pointer cannot reach through; and the one a list put aside
    gs_rect list_area;
    bool list_marked;
    uint32_t list_keys;      // the field whose arrow keys the next list takes (gs_ui_list_keys_from)
    uint32_t page;           // the page being drawn
    clip_state page_clip;
    bool modal_last, modal_now, in_modal;  // a modal was drawn last frame, has been drawn in this one, is being drawn
    uint32_t modal_focus;    // what had the keyboard before it
    uint32_t number;         // the number field being edited, and its text
    char number_text[32];
    uint32_t capture;        // the hotkey field waiting for a key combination
    char captured[64];       // the combination pressed for it
    bool capture_drawn;
    int cursor_want, cursor_now;  // the pointer's shape: 0 the default, 1 a hand, 2 a text beam, 3 the four arrows of something moved
    SDL_Cursor *cursors[4];
    uint64_t caret_since;
    bool away;               // the window does not have the keyboard: no caret shows or blinks
    widget states[STATES];
    // The floating layer: what it covered last frame takes the pointer from the widgets under it.
    gs_rect float_last, float_now;
    bool float_last_on, float_now_on, in_float;
    fl_item fl[FLOATING];
    int nfl;
    uint32_t menu;           // the menu being built
    gs_rect menu_rect;
    float menu_y, menu_above;  // menu_above: where its bottom goes when it opens upward
    int menu_background;     // its background in the floating layer, sized when the menu ends
    int menu_at, menu_count; // the row the keyboard highlights (from 1), and the rows so far
    bool menu_choose;
    uint32_t tip;            // the tooltip's anchor
    uint64_t tip_since;
    gs_rect tip_rect;
    char tip_text[400];
    bool tip_wanted;
    int wait_ms;
    bool focus_moved;        // the keyboard went to another control since the last frame ended
    uint32_t text_focus;     // the field or text area that took text input this frame
    uint32_t keyboard_at;    // the control whose text and cursor the on-screen keyboard was last told of
    uint32_t keyboard_text;  // that text after the last frame, hashed, and what was selected of it:
    int keyboard_cursor, keyboard_anchor;  // where they differ, something else than typing changed them
    bool cursor_moved;       // a key moved a cursor other than by typing (an arrow, Home, a paste)
    bool had_input;          // this frame was handed a press, a release, the wheel, a key or text
    history histories[HISTORIES];
    char *place;              // the file the window's place is kept in, or NULL
    gs_window_state placed;
    uint64_t placed_at;       // when the window last moved or changed size without being saved; 0 when saved
    wrap_entry wraps[WRAPS];  // wrapped text kept, so text drawn every frame is broken into lines once
    char *piece;              // a line's text, copied out to be shaped
    size_t piece_cap;
};

static uint32_t hash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h ? h : 1;
}

static widget *state(gs_ui *ui, uint32_t id) {
    widget *free_slot = NULL;
    for (uint32_t i = 0; i < STATES; i++) {
        widget *w = &ui->states[(id + i) % STATES];
        if (w->id == id) return w->frame = ui->frame, w;
        if (!free_slot && (!w->id || w->frame + 120 < ui->frame)) free_slot = w;  // empty, or unused for two seconds
    }
    if (!free_slot) free_slot = &ui->states[id % STATES];
    *free_slot = (widget){ .id = id, .frame = ui->frame };
    return free_slot;
}

// The window comes back where it was: the file named by its GS_UI_PLACE property, or for the first
// interface made, window.txt in the app's data folder (not for windows nobody sees, under SDL's
// offscreen and dummy drivers). A name with a slash is a path.
static void place_window(gs_ui *ui) {
    static bool first = true;
    const char *name = ui->win ? SDL_GetStringProperty(SDL_GetWindowProperties(ui->win), GS_UI_PLACE, NULL) : NULL;
    const char *driver = SDL_GetCurrentVideoDriver();
    bool seen = driver && SDL_strcmp(driver, "offscreen") && SDL_strcmp(driver, "dummy");
    if (!name && first && seen) name = "window.txt";
    first = false;
    if (!name || !name[0]) return;
    if (SDL_strchr(name, '/') || SDL_strchr(name, '\\')) ui->place = SDL_strdup(name);
    else {
        // The data folder: SDL's for the app's creator and name (its program's name unless set with SDL_SetAppMetadata).
        char app[256];
        SDL_strlcpy(app, SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING), sizeof app);
        char *dot = SDL_strrchr(app, '.');
        if (dot && !SDL_strcasecmp(dot, ".exe")) *dot = 0;
        char *dir = SDL_GetPrefPath(SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_CREATOR_STRING), app);
        if (dir) SDL_asprintf(&ui->place, "%s%s", dir, name), SDL_free(dir);
    }
    if (ui->place && gs_window_state_load(ui->place, &ui->placed)) gs_window_state_apply(&ui->placed, ui->win);
}

#ifdef __EMSCRIPTEN__
// The browser's own keys go to the browser: SDL's web port cancels every key it reports, function
// keys and Ctrl combinations always, so F5 did not reload a page and Ctrl and + did not zoom it. A
// listener in the capture phase, which runs before SDL's, stops these from reaching SDL: zoom (Ctrl
// or Cmd with the wheel, +, -, 0), reload (F5, Ctrl+R), full screen (F11) and the developer tools
// (F12). Every other key, Ctrl+A and Ctrl+C included, stays the page's.
EM_JS(void, pass_browser_keys, (void), {
    if (Module.gsBrowserKeys) return;
    Module.gsBrowserKeys = true;
    function pass(e) {
        const mod = e.ctrlKey || e.metaKey;
        const zoom = mod && (e.type === "wheel" || ["=", "+", "-", "_", "0"].includes(e.key));
        const reload = e.key === "F5" || (mod && (e.key === "r" || e.key === "R"));
        if (zoom || reload || e.key === "F11" || e.key === "F12") e.stopPropagation();
    }
    window.addEventListener("wheel", pass, { capture: true, passive: true });
    window.addEventListener("keydown", pass, { capture: true });
});

// The browser's clipboard, which SDL's web port does not reach: its own clipboard stays inside the page.
EM_JS(void, browser_clipboard, (const char *text), {
    if (navigator.clipboard) navigator.clipboard.writeText(UTF8ToString(text)).catch(function () {});
});
#endif

void gs_clipboard_set(const char *text) {
    SDL_SetClipboardText(text);  // (and on the web, for a paste inside the page, which reads SDL's)
#ifdef __EMSCRIPTEN__
    browser_clipboard(text ? text : "");
#endif
}

gs_ui *gs_ui_new(SDL_Window *win, SDL_Renderer *r, gs_fontset *fonts) {
    gs_ui *ui = calloc(1, sizeof *ui);
    if (!ui) return NULL;
    ui->win = win, ui->r = r, ui->fonts = ui->own_fonts = fonts;
    ui->in = input_new(), ui->pending = input_new();
    if (!ui->in.text || !ui->pending.text) { free(ui->in.text), free(ui->pending.text), free(ui); return NULL; }
    ui->glyphs = gs_glyphs_new(r, 2048);
    ui->style = (gs_ui_style){
        .background = { 0.067f, 0.075f, 0.071f, 1 }, .panel = { 0.098f, 0.110f, 0.106f, 1 }, .raised = { 0.153f, 0.169f, 0.165f, 1 },
        .text = { 0.92f, 0.93f, 0.92f, 1 }, .muted = { 0.59f, 0.61f, 0.60f, 1 }, .accent = { 0.208f, 0.761f, 0.647f, 1 },
        .accent_text = { 0.04f, 0.07f, 0.06f, 1 }, .border = { 0.22f, 0.24f, 0.235f, 1 }, .warning = { 0.95f, 0.60f, 0.29f, 1 },
        .text_px = 14, .small_px = 12, .row = 30,
    };
    ui->style.focus = ui->style.accent, ui->style.button_radius = -1;
    ui->opacity = 1, ui->zoom = 1;
    ui->pending.x = ui->pending.y = OUTSIDE;  // until the pointer is seen in the window
#ifdef __EMSCRIPTEN__
    pass_browser_keys();
#endif
    place_window(ui);
    return ui;
}

void gs_ui_free(gs_ui *ui) {
    if (!ui) return;
    if (ui->placed_at) gs_window_state_save(ui->place, &ui->placed);
    SDL_free(ui->place);
    free(ui->in.text), free(ui->pending.text);
    gs_glyphs_free(ui->glyphs);
    for (int i = 1; i < 4; i++) SDL_DestroyCursor(ui->cursors[i]);
    for (int i = 0; i < WRAPS; i++) SDL_free(ui->wraps[i].text), gs_wrap_free(ui->wraps[i].wrap);
    for (int i = 0; i < HISTORIES; i++) {
        history *h = &ui->histories[i];
        for (int j = 0; j < h->nundo; j++) free(h->undo[j].text);
        for (int j = 0; j < h->nredo; j++) free(h->redo[j].text);
        free(h->last);
    }
    free(ui->piece);
    free(ui);
}

gs_ui_style *gs_ui_style_of(gs_ui *ui) { return &ui->style; }
gs_glyphs *gs_ui_glyphs(gs_ui *ui) { return ui->glyphs; }
float gs_ui_scale(const gs_ui *ui) { return ui->scale; }
void gs_ui_set_zoom(gs_ui *ui, float zoom) { ui->zoom = zoom > 0.01f ? zoom : 1; }
float gs_ui_zoom(const gs_ui *ui) { return ui->zoom; }

// Window coordinates per point: the display's content scale (SDL_GetWindowDisplayScale over the
// window's pixel density, such as 1.5 on Windows at 150% and the screen's density on Android) times
// the app's zoom. Read as each event arrives, so a window moved to another display follows at once.
static float window_units(const gs_ui *ui) {
    float display = SDL_GetWindowDisplayScale(ui->win), density = SDL_GetWindowPixelDensity(ui->win);
    return (display > 0 && density > 0 ? display / density : 1) * ui->zoom;
}

// Where the input method's candidates go, told in window coordinates.
static void text_input_area(gs_ui *ui, gs_rect r, float cursor) {
    float z = window_units(ui);
    SDL_Rect area = { (int)(r.x * z), (int)(r.y * z), (int)(r.w * z), (int)(r.h * z) };
    SDL_SetTextInputArea(ui->win, &area, (int)(cursor * z));
}
int gs_ui_wait_ms(const gs_ui *ui) { return ui->wait_ms; }

static void wake_within(gs_ui *ui, int ms) {
    if (ui->wait_ms < 0 || ms < ui->wait_ms) ui->wait_ms = ms;
}

void gs_ui_wake(gs_ui *ui, int ms) { wake_within(ui, SDL_max(0, ms)); }

// The window an event is for; 0 for one that names none.
static SDL_WindowID event_window(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_MOUSE_MOTION: return e->motion.windowID;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: return e->button.windowID;
    case SDL_EVENT_MOUSE_WHEEL: return e->wheel.windowID;
    case SDL_EVENT_PINCH_BEGIN: case SDL_EVENT_PINCH_UPDATE: case SDL_EVENT_PINCH_END: return e->pinch.windowID;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: return e->key.windowID;
    case SDL_EVENT_TEXT_INPUT: return e->text.windowID;
    case SDL_EVENT_TEXT_EDITING: return e->edit.windowID;
    default: return e->type >= SDL_EVENT_WINDOW_FIRST && e->type <= SDL_EVENT_WINDOW_LAST ? e->window.windowID : 0;
    }
}

static gs_rect outset(gs_rect r, float d);

#define TOUCH_SLOP 8         // points a finger moves before it scrolls
#define TOUCH_LONG_MS 500    // how long it is held still for a long press
#define FLING_DECAY 3.0f     // a fling's speed falls by e each 1/FLING_DECAY s
#define FLING_VISIBLE 150    // points a second below which a fling no longer visibly moves, and a press on it taps

static void touch_event(gs_ui *ui, const SDL_Event *e) {
    input *p = &ui->pending;
    float x = (e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.x : e->button.x) / window_units(ui);
    float y = (e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.y : e->button.y) / window_units(ui);
    uint64_t now = SDL_GetTicks();
    ui->touching = true;
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && ui->handles_shown)
        for (int k = 0; k < 2; k++)
            if (gs_rect_contains(outset(ui->handle_at[k], 8), x, y)) {  // a handle, taken: it drags its end of the selection
                ui->handle = k + 1, ui->handle_begins = true, ui->long_pressed = false;
                ui->lift = y - (ui->ends[k].r.y + ui->ends[k].r.h / 2);
                ui->touch.mode = TOUCH_HOLD, ui->touch.fling = 0;
                p->down = true, p->x = x, p->y = y;
                return;
            }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_UP && ui->handle) {  // let go: the toolbar comes back over the selection
        p->down = false, p->x = x, p->y = y;
        ui->handle = 0, ui->touch.mode = TOUCH_NONE, ui->long_pressed = true;
        return;
    }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        // (the toolbar of the last selection goes, and its handles, unless the touch scrolls: then they stay)
        ui->long_pressed_before = ui->long_pressed, ui->long_pressed = false;
        // A press stops a fling that visibly moves what it went down on, and is no tap; elsewhere, or
        // on a fling's slow tail, it is a tap as any other.
        ui->touch.stopping = fabsf(ui->touch.fling) >= FLING_VISIBLE && gs_rect_contains(ui->touch.flung, x, y);
        ui->touch.mode = TOUCH_WAIT, ui->touch.x = x, ui->touch.y = y, ui->touch.last_x = x, ui->touch.last_y = y;
        ui->touch.at = ui->touch.moved_at = now, ui->touch.velocity = ui->touch.fling = 0;
        p->x = x, p->y = y;
    } else if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (ui->touch.mode == TOUCH_WAIT && hypotf(x - ui->touch.x, y - ui->touch.y) > TOUCH_SLOP) ui->touch.mode = TOUCH_PAN, ui->long_pressed = ui->long_pressed_before;
        if (ui->touch.mode == TOUCH_PAN) {  // (the pointer stays where the finger went down, on what it scrolls)
            float dy = y - ui->touch.last_y, dt = (float)(now - ui->touch.moved_at) / 1000;
            p->pan += dy, p->pan_x += x - ui->touch.last_x;
            if (dt > 0) ui->touch.velocity = 0.7f * (dy / dt) + 0.3f * ui->touch.velocity;
            ui->touch.last_x = x, ui->touch.last_y = y, ui->touch.moved_at = now;
        } else if (ui->touch.mode == TOUCH_HOLD) {
            p->x = x, p->y = y;
        }
    } else if (ui->touch.mode == TOUCH_WAIT && !ui->touch.stopping) {  // a tap: a click where it went down
        p->down = false, p->pressed = p->released = true, p->clicks = e->button.clicks, p->x = ui->touch.x, p->y = ui->touch.y;
        ui->touch.mode = TOUCH_NONE;
    } else if (ui->touch.mode == TOUCH_PAN) {  // lifted while still moving: it flings on
        if (now - ui->touch.moved_at < 100 && fabsf(ui->touch.velocity) > 100) ui->touch.fling = ui->touch.velocity, ui->touch.fling_at = now;
        ui->touch.mode = TOUCH_NONE;
    } else if (ui->touch.mode == TOUCH_HOLD) {
        p->down = false, p->released = true, p->x = x, p->y = y;
        ui->touch.mode = TOUCH_NONE, ui->long_pressed = true;  // (the toolbar comes over what it selected)
    } else {
        ui->touch.mode = TOUCH_NONE;
    }
}

bool gs_ui_event(gs_ui *ui, const SDL_Event *e) {
    input *p = &ui->pending;
    SDL_WindowID to = event_window(e);
    if (to && to != SDL_GetWindowID(ui->win)) return false;  // another window's
    if (ui->place && gs_window_state_track(&ui->placed, ui->win, e)) ui->placed_at = SDL_max(SDL_GetTicks(), 1);
    if ((e->type == SDL_EVENT_MOUSE_MOTION && e->motion.which == SDL_TOUCH_MOUSEID) ||
        ((e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP) && e->button.which == SDL_TOUCH_MOUSEID))
        return touch_event(ui, e), false;
    if (e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_WHEEL) ui->touching = false;
    switch (e->type) {
    case SDL_EVENT_MOUSE_MOTION: p->x = e->motion.x / window_units(ui), p->y = e->motion.y / window_units(ui); return false;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button == SDL_BUTTON_LEFT) p->down = p->pressed = true, p->clicks = e->button.clicks, p->x = e->button.x / window_units(ui), p->y = e->button.y / window_units(ui);
        return false;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button == SDL_BUTTON_LEFT) p->down = false, p->released = true, p->x = e->button.x / window_units(ui), p->y = e->button.y / window_units(ui);
        return false;
    case SDL_EVENT_MOUSE_WHEEL: p->wheel += e->wheel.y; return false;
    case SDL_EVENT_PINCH_UPDATE: if (e->pinch.scale > 0) p->pinch += logf(e->pinch.scale); return false;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: p->x = p->y = OUTSIDE; return false;  // nothing is under a pointer that has left
    case SDL_EVENT_WINDOW_FOCUS_LOST: ui->composition[0] = 0, ui->capture = 0, ui->away = true; return false;  // (keys pressed elsewhere are not a hotkey field's)
    case SDL_EVENT_WINDOW_FOCUS_GAINED: ui->away = false, ui->caret_since = SDL_GetTicks(); return false;  // (the caret shows at once)
    case SDL_EVENT_KEY_DOWN:  // (whether a key is taken is settled while drawing: see gs_ui_key)
        if (p->nkeys < KEYS) p->keys[p->nkeys] = e->key.key, p->scans[p->nkeys] = e->key.scancode, p->own[p->nkeys] = !e->key.raw, p->text_at[p->nkeys] = (int)strlen(p->text), p->mods[p->nkeys++] = e->key.mod;
        return false;
    case SDL_EVENT_TEXT_INPUT:
        typed_add(p, e->text.text);
        ui->composition[0] = 0;
        return true;
    case SDL_EVENT_TEXT_EDITING:
        SDL_strlcpy(ui->composition, e->edit.text ? e->edit.text : "", sizeof ui->composition);
        return true;
    default: return false;
    }
}

static void set_focus(gs_ui *ui, uint32_t h) {
    if (h == ui->focus) return;
    ui->focus = h, ui->caret_since = ui->now, ui->focus_moved = true;
    // Text input stays on while the keyboard goes from one field to another (gs_ui_end stops it when
    // none takes it): on Android a stop and a start in a row leave no on-screen keyboard.
    if (SDL_TextInputActive(ui->win)) SDL_ClearComposition(ui->win);
    ui->composition[0] = 0;
}

// Tab and Shift+Tab: the focus goes to the next or the previous of the controls the last frame drew,
// round and round, starting at the first or the last when none of them has it.
static void tab(gs_ui *ui, int step) {
    if (!ui->nlast) return;
    int at = -1;
    for (int i = 0; i < ui->nlast; i++)
        if (ui->last_stops[i].id == ui->focus) at = i;
    at = at < 0 ? (step > 0 ? 0 : ui->nlast - 1) : (at + step + ui->nlast) % ui->nlast;
    const stop *to = &ui->last_stops[at];
    set_focus(ui, to->id);
    ui->marked = true;
    if (to->page) {  // brought into view in its page, with room around it
        widget *page = state(ui, to->page);
        gs_rect v = page->view;
        if (to->r.y < v.y + 12 || to->r.y + to->r.h > v.y + v.h - 12) page->scroll += to->r.y + to->r.h / 2 - (v.y + v.h / 2), page->eased = false;
    }
}

gs_rect gs_ui_begin(gs_ui *ui) {
    int ww, wh, pw, ph;
    SDL_GetWindowSize(ui->win, &ww, &wh);
    SDL_GetCurrentRenderOutputSize(ui->r, &pw, &ph);
    const float units = window_units(ui);
    ui->scale = (ww > 0 ? (float)pw / ww : 1) * units;  // pixels per point: the window's pixel density, the display's content scale and the app's zoom
    // Within the safe area, clear of the system's bars, a notch and rounded corners (all of the
    // window on a desktop); the app's clear fills the rest.
    SDL_Rect safe;
    if (!SDL_GetWindowSafeArea(ui->win, &safe) || safe.w <= 0 || safe.h <= 0) safe = (SDL_Rect){ 0, 0, ww, wh };
#ifdef __ANDROID__
    // and above the on-screen keyboard, which SDL's safe area leaves out (window coordinates are pixels there)
    if (SDL_ScreenKeyboardShown(ui->win)) safe.h = SDL_max(0, SDL_min(safe.y + safe.h, wh - gs_android_keyboard_height()) - safe.y);
#endif
    ui->window = (gs_rect){ 0, 0, (float)ww / units, (float)wh / units };
    ui->area = (gs_rect){ (float)safe.x / units, (float)safe.y / units, (float)safe.w / units, (float)safe.h / units };
    ui->frame++;
    ui->now = SDL_GetTicks();
    if (ui->touch.mode == TOUCH_WAIT && !ui->touch.stopping && ui->now - ui->touch.at >= TOUCH_LONG_MS) {
        // A long press presses as a double click does: it selects the word under it, and a drag from
        // it selects by whole words, as on a phone.
        ui->touch.mode = TOUCH_HOLD;
        ui->pending.down = ui->pending.pressed = true, ui->pending.clicks = 2, ui->pending.x = ui->touch.x, ui->pending.y = ui->touch.y;
    }
    if (ui->touch.fling) {
        float dt = (float)(ui->now - ui->touch.fling_at) / 1000;
        ui->pending.pan += ui->touch.fling * dt;
        ui->touch.fling *= expf(-FLING_DECAY * dt), ui->touch.fling_at = ui->now;
        if (fabsf(ui->touch.fling) < 20) ui->touch.fling = 0;
    }
    bool down = ui->pending.down;
    input spent = ui->in;  // (its text's buffer is the next frame's to fill)
    ui->in = ui->pending;
    ui->pending = (input){ .x = ui->in.x, .y = ui->in.y, .down = down, .text = spent.text, .text_cap = spent.text_cap };
    ui->pending.text[0] = 0;
    if (ui->handle && ui->handle_begins) {  // the other end anchors the selection, which the pointer moves by characters
        const int other = 2 - ui->handle;
        if (ui->ends[other].editable) {
            widget *w = state(ui, ui->ends[other].id);
            w->anchor = ui->ends[other].offset, w->cursor = ui->ends[ui->handle - 1].offset, w->anchored = true;
            ui->drag = ui->ends[other].id;
        } else {
            ui->selecting = ui->ends[other].id, ui->select_group = ui->ends[other].group, ui->select_list = 0, ui->select_page = ui->ends[other].page;
            ui->select_lo = ui->select_hi = ui->ends[other].offset;
        }
        ui->select_unit = 1, ui->handle_begins = false;
    }
    if (ui->handle && ui->in.down) ui->in.y -= ui->lift;  // (on the line, not under the finger)
    ui->had_input = ui->in.pressed || ui->in.released || ui->in.wheel != 0 || ui->in.pan != 0 || ui->in.pinch != 0 || ui->in.nkeys || ui->in.text[0];
    if (ui->in.pressed) ui->before_x = ui->press_x, ui->before_y = ui->press_y, ui->press_before = ui->press_at, ui->press_x = ui->in.x, ui->press_y = ui->in.y, ui->press_at = ui->now;
    memset(ui->taken, 0, sizeof ui->taken);
    ui->float_last = ui->float_now, ui->float_last_on = ui->float_now_on;
    ui->float_now_on = false, ui->nfl = 0, ui->tip_wanted = false, ui->wait_ms = -1, ui->opacity = 1;
    if (ui->touch.fling) wake_within(ui, 0);
    ui->selected_any = ui->selected_editable = ui->caret_any = false;
    if (ui->touch.mode == TOUCH_WAIT && !ui->touch.stopping) wake_within(ui, (int)SDL_max(0, TOUCH_LONG_MS - (int64_t)(ui->now - ui->touch.at)));  // (to see the long press)
    ui->group = 0, ui->select_began = false;
    if (!down) ui->drag = 0;
    ui->disabled = ui->dim = false, ui->clip.on = false, ui->page = 0, ui->cursor_want = 0, ui->fonts = ui->own_fonts;
    bool was_modal = ui->modal_last;
    ui->modal_last = ui->modal_now, ui->modal_now = ui->in_modal = false;
    if (was_modal && !ui->modal_last) set_focus(ui, ui->modal_focus);  // the modal is gone: the keyboard goes back
    if (ui->in.pressed) ui->marked = false;
    memcpy(ui->last_stops, ui->stops, sizeof(stop) * (size_t)ui->nstops);
    ui->nlast = ui->nstops, ui->nstops = 0;
    for (int i = 0; i < ui->in.nkeys; i++)
        if (ui->in.keys[i] == SDLK_TAB && !(ui->in.mods[i] & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)))
            ui->taken[i] = true, tab(ui, ui->in.mods[i] & SDL_KMOD_SHIFT ? -1 : 1);
    // A hotkey field that waits for keys has every key left: Esc ends the wait, a combination fills it.
    ui->captured[0] = 0, ui->capture_drawn = false;
    for (int i = 0; ui->capture && i < ui->in.nkeys; i++) {
        if (ui->taken[i]) { ui->capture = 0; break; }  // (Tab has moved on)
        ui->taken[i] = true;
        if (ui->in.keys[i] == SDLK_ESCAPE) ui->capture = 0;
        else if (!ui->captured[0]) gs_ui_accelerator(ui->in.scans[i], ui->in.mods[i], ui->captured, sizeof ui->captured);
    }
    gs_glyphs_begin_frame(ui->glyphs);
    gs_glyphs_behind(ui->glyphs, &ui->style.background);  // (what most of its text stands on)
    return ui->area;
}

// ---- Drawing ----

static SDL_FRect px(const gs_ui *ui, gs_rect r) { return (SDL_FRect){ r.x * ui->scale, r.y * ui->scale, r.w * ui->scale, r.h * ui->scale }; }

static void fill_now(gs_ui *ui, gs_rect r, SDL_FColor c) {
    SDL_FRect f = px(ui, r);
    SDL_SetRenderDrawBlendMode(ui->r, c.a < 1 ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColorFloat(ui->r, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(ui->r, &f);
}

static void frame_now(gs_ui *ui, gs_rect r, SDL_FColor c) {
    float t = fmaxf(1, floorf(ui->scale));
    SDL_FRect f = px(ui, r);
    SDL_FRect sides[4] = { { f.x, f.y, f.w, t }, { f.x, f.y + f.h - t, f.w, t }, { f.x, f.y, t, f.h }, { f.x + f.w - t, f.y, t, f.h } };
    SDL_SetRenderDrawBlendMode(ui->r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColorFloat(ui->r, c.r, c.g, c.b, c.a);
    SDL_RenderFillRects(ui->r, sides, 4);
}

float gs_ui_text_width(gs_ui *ui, const char *text, float size) { return gs_fontset_width(ui->fonts, size * ui->scale, text) / ui->scale; }

static float text_now(gs_ui *ui, gs_rect r, const char *text, float size, SDL_FColor c, int align) {
    float s = ui->scale, avail = r.w * s;
    const gs_line *l = gs_fontset_line(ui->fonts, size * s, text);
    if (!l || !l->count) return 0;
    float width = l->width;
    bool rtl = l->rtl;
    char cut[512];
    if (width > avail) {  // the longest start that fits beside an ellipsis
        // (The fontset keeps a line only until its next call, and measuring the ellipsis is one: the
        // text's line is asked for again after it.)
        float ell = gs_fontset_width(ui->fonts, size * s, "\xE2\x80\xA6");
        l = gs_fontset_line(ui->fonts, size * s, text);
        if (!l) return 0;
        int keep = 0;
        for (int i = 0; i < l->count; i++) {
            const gs_glyph_pos *g = &l->glyphs[i];
            float edge = rtl ? width - g->x : g->x + g->advance;
            if (edge <= avail - ell && g->cluster >= keep) {
                int next = gs_utf8_grapheme_next(text, g->cluster);
                if (next > keep) keep = next;
            }
        }
        if (keep >= (int)sizeof cut - 4) keep = (int)sizeof cut - 4;
        snprintf(cut, sizeof cut, "%.*s\xE2\x80\xA6", keep, text);
        l = gs_fontset_line(ui->fonts, size * s, cut);
        width = l ? l->width : 0;
    }
    if (align < 0 && rtl) align = 1;
    float x = r.x * s + (align == 0 ? (avail - width) / 2 : align > 0 ? avail - width : 0);
    float baseline = (r.y + r.h / 2 + size * 0.36f) * s;
    gs_line_draw(ui->glyphs, l, roundf(x), roundf(baseline), c);
    return width / s;
}

static fl_item *defer(gs_ui *ui, fl_kind kind, gs_rect r, SDL_FColor c, const char *text, float size, int align) {
    static fl_item spare;
    if (ui->nfl == FLOATING) return &spare;
    fl_item *f = &ui->fl[ui->nfl++];
    *f = (fl_item){ kind, r, c, "", size, align, 0, 0, ui->fonts };
    if (text) SDL_strlcpy(f->text, text, sizeof f->text);
    return f;
}

static void round_now(gs_ui *ui, gs_rect r, float radius, SDL_FColor c) {
    if (radius <= 0) fill_now(ui, r, c);
    else gs_draw_round(ui->r, px(ui, r), radius * ui->scale, c);
}

static void outline_now(gs_ui *ui, gs_rect r, float radius, float width, SDL_FColor c) {
    if (radius <= 0 && width == 1) frame_now(ui, r, c);
    else gs_draw_outline(ui->r, px(ui, r), radius * ui->scale, width == 1 ? fmaxf(1, floorf(ui->scale)) : width * ui->scale, c);
}

// A colour as it is drawn: faded by the opacity in force.
static SDL_FColor ink(const gs_ui *ui, SDL_FColor c) { return c.a *= ui->opacity * (ui->dim ? DIM : 1), c; }

void gs_ui_font(gs_ui *ui, gs_fontset *fonts) { ui->fonts = fonts ? fonts : ui->own_fonts; }

void gs_ui_opacity(gs_ui *ui, float opacity) { ui->opacity = SDL_clamp(opacity, 0, 1); }

void gs_ui_fill(gs_ui *ui, gs_rect r, SDL_FColor c) { ui->in_float ? (void)defer(ui, FL_FILL, r, ink(ui, c), NULL, 0, 0) : fill_now(ui, r, ink(ui, c)); }
void gs_ui_frame(gs_ui *ui, gs_rect r, SDL_FColor c) { ui->in_float ? (void)defer(ui, FL_FRAME, r, ink(ui, c), NULL, 0, 0) : frame_now(ui, r, ink(ui, c)); }

void gs_ui_round(gs_ui *ui, gs_rect r, float radius, SDL_FColor c) {
    if (ui->in_float) defer(ui, FL_ROUND, r, ink(ui, c), NULL, 0, 0)->radius = radius;
    else round_now(ui, r, radius, ink(ui, c));
}

void gs_ui_outline(gs_ui *ui, gs_rect r, float radius, float width, SDL_FColor c) {
    if (ui->in_float) {
        fl_item *f = defer(ui, FL_OUTLINE, r, ink(ui, c), NULL, 0, 0);
        f->radius = radius, f->width = width;
    } else outline_now(ui, r, radius, width, ink(ui, c));
}

void gs_ui_circle(gs_ui *ui, float cx, float cy, float radius, SDL_FColor c) { gs_ui_round(ui, (gs_rect){ cx - radius, cy - radius, 2 * radius, 2 * radius }, radius, c); }

void gs_ui_progress(gs_ui *ui, gs_rect r, float fraction) {
    gs_ui_round(ui, r, r.h / 2, ui->style.raised);
    float w = r.w * SDL_clamp(fraction, 0, 1);
    if (w > 0) gs_ui_round(ui, (gs_rect){ r.x, r.y, fmaxf(w, fminf(r.h, r.w)), r.h }, r.h / 2, ui->style.accent);
}

float gs_ui_text(gs_ui *ui, gs_rect r, const char *text, float size, SDL_FColor c, int align) {
    if (ui->in_float) return defer(ui, FL_TEXT, r, ink(ui, c), text, size, align), gs_ui_text_width(ui, text, size);
    return text_now(ui, r, text, size, ink(ui, c), align);
}

// ---- Wrapped text ----

// `text` broken into lines of at most `width` points, kept for the frames that draw it again.
static const gs_wrap *wrap_lines(gs_ui *ui, const char *text, float size, float width, int max);
static const gs_wrap *wrap_of(gs_ui *ui, const char *text, float size, float width) { return wrap_lines(ui, text, size, width, 0); }

// The same held to `max` lines (0: as many as it takes).
static const gs_wrap *wrap_lines(gs_ui *ui, const char *text, float size, float width, int max) {
    float s = ui->scale > 0 ? ui->scale : 1;
    int size4 = (int)lroundf(size * s * 4), width4 = (int)lroundf(width * s * 4);
    wrap_entry *e = &ui->wraps[(hash(text) ^ (uint32_t)size4 * 40503u ^ (uint32_t)width4 * 2654435761u ^ (uint32_t)(uintptr_t)ui->fonts ^ (uint32_t)max * 97u) % WRAPS];
    if (e->wrap && e->size4 == size4 && e->width4 == width4 && e->max == max && e->fonts == ui->fonts && !e->runs && !strcmp(e->text, text)) return e->wrap;
    SDL_free(e->text), gs_wrap_free(e->wrap);
    *e = (wrap_entry){ SDL_strdup(text), size4, width4, max, ui->fonts, gs_fontset_wrap_lines(ui->fonts, size * s, text, width * s, max) };
    return e->wrap;
}

// text[from, to) as a string of its own, in a buffer that lasts until the next call.
static const char *piece(gs_ui *ui, const char *text, int from, int to) {
    size_t n = (size_t)(to - from);
    if (n + 1 > ui->piece_cap) ui->piece = realloc(ui->piece, ui->piece_cap = n + 1 + 256);
    memcpy(ui->piece, text + from, n), ui->piece[n] = 0;
    return ui->piece;
}

float gs_ui_line_height(const gs_ui *ui, float size) {
    if (ui->style.line_height > 0) return size * ui->style.line_height;
    float ascent, descent, gap;
    if (!ui->fonts || !gs_fontset_vmetrics(ui->fonts, size, &ascent, &descent, &gap)) return size * 1.4f;
    return ascent - descent + gap;
}

float gs_ui_text_height(gs_ui *ui, const char *text, float size, float width) {
    const gs_wrap *w = wrap_of(ui, text, size, width);
    return w ? w->count * gs_ui_line_height(ui, size) : 0;
}

// Draws line `i` of a wrapped text, in a line box of height `lh` whose top is `top`, aligned to the
// side its direction reads from within [x, x + width). Returns the shaped line, for its width.
static const gs_line *wrapped_line(gs_ui *ui, const char *text, const gs_wrap_line *ln, float size, float x, float width, float top, float lh, SDL_FColor c) {
    float s = ui->scale;
    const gs_line *l = gs_fontset_line_part(ui->fonts, size * s, text, ln->start, ln->end, ln->rtl ? GS_DIR_RTL : GS_DIR_LTR);
    if (l && l->count) gs_line_draw(ui->glyphs, l, roundf((x + (ln->rtl ? width - l->width / s : 0)) * s), roundf((top + lh / 2 + size * 0.36f) * s), c);
    return l;
}

float gs_ui_text_wrapped(gs_ui *ui, gs_rect r, const char *text, float size, SDL_FColor c) {
    const gs_wrap *w = wrap_of(ui, text, size, r.w);
    if (!w) return 0;
    float lh = gs_ui_line_height(ui, size);
    c = ink(ui, c);
    int first = r.y < 0 ? (int)(-r.y / lh) : 0;  // (only the lines on screen are drawn)
    for (int i = first; i < w->count && r.y + i * lh < ui->area.y + ui->area.h; i++)
        wrapped_line(ui, text, &w->lines[i], size, r.x, r.w, r.y + i * lh, lh, c);
    return w->count * lh;
}

// ---- Text the pointer selects in, in one font or several ----

// What a selectable text is drawn with: its fonts (one, the interface's, or the app's several) and
// the spans that give parts of it a font, a colour, a background or a link.
typedef struct {
    const char *text;
    float size;
    gs_fontset *const *fonts;
    int nfonts;
    const gs_ui_text_span *spans;
    int nspans;
} rich;

// A stretch of a line in one font: its bytes, its font, and where it starts across, in pixels.
typedef struct { int start, end, font; float origin, width; } part;
enum { PARTS = 64 };

static int span_font(const rich *t, int at) {
    for (int i = 0; i < t->nspans; i++)
        if (at >= t->spans[i].start && at < t->spans[i].end && t->spans[i].font) return SDL_clamp(t->spans[i].font, 0, t->nfonts - 1);
    return 0;
}

// The shaped stretch, with its text put aside for gs_line_hit.
static const gs_line *part_line(gs_ui *ui, const rich *t, const gs_wrap_line *ln, const part *p) {
    piece(ui, t->text, p->start, p->end);
    return gs_fontset_line_part(t->fonts[p->font], t->size * ui->scale, t->text, p->start, p->end, ln->rtl ? GS_DIR_RTL : GS_DIR_LTR);
}

// A line's stretches in the order they lie across, from x over `width` points: one for a text in one
// font, laid out as its direction says; one per change of font otherwise, left to right, or right to
// left in a right-to-left paragraph.
static int line_parts(gs_ui *ui, const rich *t, const gs_wrap_line *ln, float x, float width, part *out) {
    int n = 0;
    for (int a = ln->start; a < ln->end && n < PARTS;) {
        int f = t->nfonts > 1 ? span_font(t, a) : 0, b = a + 1;
        while (b < ln->end && (t->nfonts <= 1 || span_font(t, b) == f || n == PARTS - 1)) b++;
        out[n] = (part){ a, b, f, 0, 0 };
        const gs_line *l = part_line(ui, t, ln, &out[n]);
        out[n++].width = l ? l->width : 0;
        a = b;
    }
    float total = 0;
    for (int i = 0; i < n; i++) total += out[i].width;
    float at = roundf((x + (ln->rtl ? width - total / ui->scale : 0)) * ui->scale);
    if (ln->rtl && n > 1)  // (the stretches in reverse, as a right-to-left paragraph reads)
        for (int i = 0; i < n / 2; i++) { part p = out[i]; out[i] = out[n - 1 - i], out[n - 1 - i] = p; }
    for (int i = 0; i < n; i++) out[i].origin = at, at += out[i].width;
    return n;
}

// The byte offset nearest to x (points) on a line.
static int line_hit(gs_ui *ui, const rich *t, const gs_wrap_line *ln, float x, float rx, float rw) {
    part parts[PARTS];
    int n = line_parts(ui, t, ln, rx, rw, parts);
    if (!n) return ln->start;
    float px = x * ui->scale;
    int k = 0;
    while (k + 1 < n && px >= parts[k].origin + parts[k].width) k++;
    if (px < parts[0].origin) k = 0;
    const gs_line *l = part_line(ui, t, ln, &parts[k]);
    return parts[k].start + (l ? SDL_min(gs_line_hit(l, px - parts[k].origin, ui->piece), parts[k].end - parts[k].start) : 0);
}

// The span that byte `at` of the text is in: the first of them (with a link, if `links`), or -1.
static int span_of(const rich *t, int at, bool links) {
    for (int i = 0; i < t->nspans; i++)
        if (at >= t->spans[i].start && at < t->spans[i].end && (t->spans[i].link || !links)) return i;
    return -1;
}

// The byte of the text whose glyph is drawn at a point, or -1.
static int glyph_at(gs_ui *ui, const rich *t, gs_rect r, const gs_wrap *w, float lh, float x, float y) {
    int i = (int)floorf((y - r.y) / lh);
    if (i < 0 || i >= w->count) return -1;
    part parts[PARTS];
    int n = line_parts(ui, t, &w->lines[i], r.x, r.w, parts);
    for (int k = 0; k < n; k++) {
        const gs_line *l = part_line(ui, t, &w->lines[i], &parts[k]);
        for (int g = 0; l && g < l->count; g++) {
            float gx = parts[k].origin + l->glyphs[g].x;
            if (x * ui->scale >= gx && x * ui->scale < gx + l->glyphs[g].advance) return parts[k].start + l->glyphs[g].cluster;
        }
    }
    return -1;
}

static int link_at(gs_ui *ui, const rich *t, gs_rect r, const gs_wrap *w, float lh, float x, float y) {
    int at = t->nspans ? glyph_at(ui, t, r, w, lh, x, y) : -1;
    return at < 0 ? -1 : span_of(t, at, true);
}

// The word or paragraph (unit 2 or 3) that byte `at` of the text is in, as [*lo, *hi).
static void unit_of(const char *text, int at, int unit, int *lo, int *hi) {
    int len = (int)strlen(text);
    if (unit == 2) { gs_utf8_word(text, at, lo, hi); return; }
    for (*lo = SDL_min(at, len); *lo > 0 && text[*lo - 1] != '\n';) --*lo;
    for (*hi = SDL_min(at, len); *hi < len && text[*hi] != '\n';) ++*hi;
}

// A text in several fonts broken into lines, kept for the frames that draw it again.
static const gs_wrap *rich_wrap(gs_ui *ui, const rich *t, float width) {
    if (t->nfonts <= 1 && t->fonts[0] == ui->fonts) return wrap_of(ui, t->text, t->size, width);  // (one set of another's is measured in it, below)
    float s = ui->scale > 0 ? ui->scale : 1;
    uint32_t runs = 2166136261u;
    for (int i = 0; i < t->nspans; i++) runs = ((runs ^ (uint32_t)t->spans[i].start) * 16777619u ^ (uint32_t)t->spans[i].end * 40503u ^ (uint32_t)t->spans[i].font) * 16777619u;
    for (int i = 0; i < t->nfonts; i++) runs = (runs ^ (uint32_t)(uintptr_t)t->fonts[i]) * 16777619u;
    runs += !runs;
    int size4 = (int)lroundf(t->size * s * 4), width4 = (int)lroundf(width * s * 4);
    wrap_entry *e = &ui->wraps[(hash(t->text) ^ (uint32_t)size4 * 40503u ^ (uint32_t)width4 * 2654435761u ^ runs) % WRAPS];
    if (e->wrap && e->size4 == size4 && e->width4 == width4 && e->max == 0 && e->runs == runs && !strcmp(e->text, t->text)) return e->wrap;
    SDL_free(e->text), gs_wrap_free(e->wrap);
    gs_text_run local[PARTS], *tr = t->nspans <= PARTS ? local : malloc(sizeof *tr * (size_t)t->nspans);
    int nr = 0;
    for (int i = 0; tr && i < t->nspans; i++)
        if (t->spans[i].font) tr[nr++] = (gs_text_run){ t->spans[i].start, t->spans[i].end, SDL_clamp(t->spans[i].font, 0, t->nfonts - 1) };
    *e = (wrap_entry){ SDL_strdup(t->text), size4, width4, 0, t->fonts[0], tr ? gs_fontsets_wrap(t->fonts, t->nfonts, tr, nr, t->size * s, t->text, width * s) : NULL, runs };
    if (tr != local) free(tr);
    return e->wrap;
}

void gs_ui_select_group(gs_ui *ui, const char *group) { ui->group = group ? hash(group) : 0; }
bool gs_ui_select_began(gs_ui *ui, const char *group) { return ui->select_began && group && ui->select_group == hash(group); }

static gs_rect union_rect(gs_rect a, gs_rect b) {
    float x0 = fminf(a.x, b.x), y0 = fminf(a.y, b.y);
    return (gs_rect){ x0, y0, fmaxf(a.x + a.w, b.x + b.w) - x0, fmaxf(a.y + a.h, b.y + b.h) - y0 };
}

// What is selected, [lo, hi) of control or text `id`, drawn at r: where the floating toolbar goes
// over it, and, the first and the last drawn in a frame, its two ends.
static void selection_drawn(gs_ui *ui, gs_rect r, bool editable, uint32_t id, int lo, int hi) {
    gs_rect clip = ui->clip.on ? ui->clip.r : (gs_rect){ -1e9f, -1e9f, 2e9f, 2e9f };
    for (int k = ui->selected_any ? 1 : 0; k < 2; k++)
        ui->ends_now[k].id = id, ui->ends_now[k].group = ui->group, ui->ends_now[k].page = ui->page, ui->ends_now[k].offset = k ? hi : lo,
        ui->ends_now[k].r = r, ui->ends_now[k].clip = clip, ui->ends_now[k].editable = editable;
    ui->selected_at = ui->selected_any ? union_rect(ui->selected_at, r) : r;
    ui->selected_any = true, ui->selected_editable |= editable;
}

static float rich_select(gs_ui *ui, gs_rect r, const char *id, const rich *t, SDL_FColor c, int *from, int *to, int *clicked) {
    if (clicked) *clicked = -1;
    const char *text = t->text;
    float size = t->size;
    const gs_wrap *w = rich_wrap(ui, t, r.w);
    if (!w) return 0;
    uint32_t h = hash(id);
    float lh = gs_ui_line_height(ui, size), s = ui->scale;
    gs_rect box = { r.x, r.y, r.w, w->count * lh };
    bool over = gs_ui_hovered(ui, box), press = ui->in.pressed && over;
    if (press) {
        ui->selecting = h, ui->select_group = ui->group, ui->select_began = true, ui->select_unit = SDL_clamp(ui->in.clicks, 1, 3);
        ui->select_list = ui->select_page = 0, ui->select_scrolled = ui->now;
    }
    bool anchor = ui->selecting == h, member = !anchor && ui->selecting && ui->group && ui->group == ui->select_group;
    if (anchor || member) {
        // Where the pointer is in this text: before it, after it, or the unit [p0, p1] it is in.
        // (Past the top or bottom of the list it is in, the pointer is past every text there, the parts hidden at its edge too.)
        float py = ui->list_id && ui->in.y < ui->list_area.y ? -1e9f : ui->list_id && ui->in.y >= ui->list_area.y + ui->list_area.h ? 1e9f : ui->in.y;
        int len = (int)strlen(text), side = py < box.y ? -1 : py >= box.y + box.h ? 1 : 0, p0 = side > 0 ? len : 0, p1 = p0;
        if (!side) {
            const gs_wrap_line *ln = &w->lines[SDL_clamp((int)floorf((py - r.y) / lh), 0, w->count - 1)];
            p0 = p1 = line_hit(ui, t, ln, ui->in.x, r.x, r.w);
            if (ui->select_unit > 1) {  // by words or paragraphs, whole
                int under = glyph_at(ui, t, r, w, lh, ui->in.x, ui->in.y);
                unit_of(text, under >= 0 ? under : p0, ui->select_unit, &p0, &p1);
            }
        }
        if (ui->list_id) ui->select_list = ui->list_id;
        if (ui->page) ui->select_page = ui->page;
        if (anchor) {  // the text it began in: from the unit pressed on to the pointer
            if (press) ui->select_lo = p0, ui->select_hi = p1;
            ui->anchor_top = box.y, ui->anchor_seen = true;
            if (p0 < ui->select_lo) *from = ui->select_hi, *to = p0;
            else *from = ui->select_lo, *to = SDL_max(p1, ui->select_hi);
        } else if (box.y > ui->anchor_top) {  // a text after it: from its start to the pointer, if the pointer has reached it
            *from = 0, *to = side < 0 ? 0 : p1;
        } else {  // and one before it, from its end
            *from = side > 0 ? 0 : len, *to = side > 0 ? 0 : p0;
        }
    }
    if (over) {
        int link = link_at(ui, t, r, w, lh, ui->in.x, ui->in.y);
        ui->cursor_want = link >= 0 ? 1 : 2;
        // A link is clicked when the button goes down and up on it with nothing selected between.
        if (clicked && link >= 0 && ui->in.released && *from == *to && link == link_at(ui, t, r, w, lh, ui->press_x, ui->press_y)) *clicked = link;
    }
    int lo = SDL_min(*from, *to), hi = SDL_max(*from, *to);
    c = ink(ui, c);
    int first = r.y < 0 ? (int)(-r.y / lh) : 0;  // (only the lines on screen are drawn)
    for (int i = first; i < w->count && r.y + i * lh < ui->area.y + ui->area.h; i++) {
        const gs_wrap_line *ln = &w->lines[i];
        part parts[PARTS];
        int n = line_parts(ui, t, ln, r.x, r.w, parts);
        float top = r.y + i * lh, y = roundf((top + lh / 2 + size * 0.36f) * s);
        for (int k = 0; k < n; k++) {
            const gs_line *l = part_line(ui, t, ln, &parts[k]);
            if (!l || !l->count) continue;
            float origin = parts[k].origin;
            // Backgrounds, then what is selected, glyph by glyph as they lie: a range of the text is not
            // one stretch of a line that mixes directions.
            for (int pass = 0; pass < 2; pass++) {
                float x0 = 0, x1 = -1;
                SDL_FColor fill = { 0 }, was = { 0 };
                for (int g = 0; g <= l->count; g++) {
                    const gs_glyph_pos *p = g < l->count ? &l->glyphs[g] : NULL;
                    int at = p ? parts[k].start + p->cluster : -1, sp = p && !pass ? span_of(t, at, false) : -1;
                    bool in = p && (pass ? hi > lo && at >= lo && at < hi : sp >= 0 && t->spans[sp].back.a > 0);
                    if (in && !pass) fill = t->spans[sp].back;
                    if (in && x1 >= x0 && fabsf(p->x - x1) < 0.5f && (pass || !memcmp(&fill, &was, sizeof fill))) { x1 = p->x + p->advance; continue; }
                    if (x1 > x0) {
                        gs_rect fill_at = { (origin + x0) / s, top + (pass ? 0 : 1), (x1 - x0) / s, lh - (pass ? 0 : 2) };
                        gs_ui_fill(ui, fill_at, pass ? ui->style.border : ink(ui, was));
                        if (pass) selection_drawn(ui, fill_at, false, h, lo, hi);
                    }
                    x0 = in ? p->x : 0, x1 = in ? p->x + p->advance : -1, was = fill;
                }
            }
            for (int g = 0; g < l->count; g++) {
                const gs_glyph_pos *p = &l->glyphs[g];
                int sp = span_of(t, parts[k].start + p->cluster, false);
                SDL_FColor col = sp >= 0 && t->spans[sp].color.a > 0 ? ink(ui, t->spans[sp].color) : c;
                gs_glyphs_draw(ui->glyphs, p->font, p->glyph, l->px, origin + p->x, y + p->y, 0, col, 1);
            }
        }
    }
    return w->count * lh;
}

float gs_ui_text_select(gs_ui *ui, gs_rect r, const char *id, const char *text, float size, SDL_FColor c, const gs_ui_text_range *ranges, int count, int *from, int *to, int *clicked) {
    gs_ui_text_span local[16], *spans = count <= 16 ? local : malloc(sizeof *spans * (size_t)count);
    if (!spans) return 0;
    for (int i = 0; i < count; i++) spans[i] = (gs_ui_text_span){ .start = ranges[i].start, .end = ranges[i].end, .color = ranges[i].color, .link = ranges[i].link };
    rich t = { text, size, &ui->fonts, 1, spans, count };
    float height = rich_select(ui, r, id, &t, c, from, to, clicked);
    if (spans != local) free(spans);
    return height;
}

float gs_ui_text_spans(gs_ui *ui, gs_rect r, const char *id, const char *text, float size, SDL_FColor c, gs_fontset *const *fonts, int nfonts,
                       const gs_ui_text_span *spans, int count, int *from, int *to, int *clicked) {
    gs_fontset *own[1] = { ui->fonts };
    rich t = { text, size, fonts && nfonts > 0 ? fonts : own, fonts && nfonts > 0 ? nfonts : 1, spans, count };
    return rich_select(ui, r, id, &t, c, from, to, clicked);
}

int gs_ui_find_links(const char *text, gs_ui_styled *out, int max) {
    int n = 0;
    for (const char *p = text; *p && n < max; p++) {
        bool starts = p == text || SDL_isspace((unsigned char)p[-1]) || p[-1] == '(' || p[-1] == '<';
        if (!starts || (SDL_strncmp(p, "http://", 7) && SDL_strncmp(p, "https://", 8) && SDL_strncmp(p, "www.", 4))) continue;
        const char *end = p;
        while (*end && !SDL_isspace((unsigned char)*end) && *end != '<' && *end != '>') end++;
        while (end > p && SDL_strchr(".,;:!?)]}'\"", end[-1])) end--;
        if (end - p > 8) out[n++] = (gs_ui_styled){ (int)(p - text), (int)(end - text), GS_UI_LINK };
        p = end - 1;
    }
    return n;
}

static int compare_ints(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

int gs_ui_styled_spans(gs_ui *ui, const char *text, const gs_ui_styled *ranges, int count, gs_ui_text_span *out, int max, int *link_of) {
    int len = (int)SDL_strlen(text), nedge = 0, n = 0;
    int *edge = SDL_malloc(sizeof *edge * (size_t)(2 * count + 2));
    if (!edge) return 0;
    // Each stretch between two consecutive edges has one set of styles.
    edge[nedge++] = 0, edge[nedge++] = len;
    for (int i = 0; i < count; i++) edge[nedge++] = SDL_clamp(ranges[i].start, 0, len), edge[nedge++] = SDL_clamp(ranges[i].end, 0, len);
    SDL_qsort(edge, (size_t)nedge, sizeof *edge, compare_ints);
    for (int i = 0; i + 1 < nedge && n < max; i++) {
        int from = edge[i], to = edge[i + 1], style = 0, link = -1;
        if (from >= to) continue;
        for (int k = 0; k < count; k++)
            if (ranges[k].start <= from && to <= ranges[k].end) {
                style |= ranges[k].style;
                if ((ranges[k].style & GS_UI_LINK) && link < 0) link = k;
            }
        if (!style) continue;
        bool bold = style & GS_UI_BOLD, italic = style & GS_UI_ITALIC;
        gs_ui_text_span *span = &out[n];
        *span = (gs_ui_text_span){ .start = from, .end = to, .link = link >= 0 };
        span->font = style & GS_UI_CODE ? GS_UI_FONT_CODE : bold && italic ? GS_UI_FONT_BOLD_ITALIC : bold ? GS_UI_FONT_BOLD : italic ? GS_UI_FONT_ITALIC : GS_UI_FONT_PLAIN;
        if (style & GS_UI_CODE) span->back = ui->style.raised;
        if (style & GS_UI_STRUCK) span->color = ui->style.muted;
        if (link >= 0) span->color = ui->style.accent;
        if (link_of) link_of[n] = link;
        n++;
    }
    SDL_free(edge);
    return n;
}

float gs_ui_text_spans_height(gs_ui *ui, const char *text, float size, float width, gs_fontset *const *fonts, int nfonts, const gs_ui_text_span *spans, int count) {
    gs_fontset *own[1] = { ui->fonts };
    rich t = { text, size, fonts && nfonts > 0 ? fonts : own, fonts && nfonts > 0 ? nfonts : 1, spans, count };
    const gs_wrap *w = rich_wrap(ui, &t, width);
    return w ? w->count * gs_ui_line_height(ui, size) : 0;
}

float gs_ui_text_lines(gs_ui *ui, gs_rect r, const char *text, float size, SDL_FColor c, int max_lines, bool *cut) {
    const gs_wrap *w = wrap_lines(ui, text, size, r.w, SDL_max(1, max_lines));
    if (cut) *cut = w && w->cut;
    if (!w) return 0;
    float lh = gs_ui_line_height(ui, size), s = ui->scale;
    c = ink(ui, c);
    for (int i = 0; i < w->count; i++) {
        const gs_wrap_line *ln = &w->lines[i];
        if (!w->cut || i < w->count - 1) { wrapped_line(ui, text, ln, size, r.x, r.w, r.y + i * lh, lh, c); continue; }
        // The last line of a text cut short, with its ellipsis.
        size_t n = (size_t)(ln->end - ln->start);
        if (n + 4 > ui->piece_cap) ui->piece = realloc(ui->piece, ui->piece_cap = n + 4 + 256);
        memcpy(ui->piece, text + ln->start, n), memcpy(ui->piece + n, "\xE2\x80\xA6", 4);
        const gs_line *l = gs_fontset_line_dir(ui->fonts, size * s, ui->piece, ln->rtl ? GS_DIR_RTL : GS_DIR_LTR);
        if (l && l->count) gs_line_draw(ui->glyphs, l, roundf((r.x + (ln->rtl ? r.w - l->width / s : 0)) * s), roundf((r.y + i * lh + lh / 2 + size * 0.36f) * s), c);
    }
    return w->count * lh;
}

void gs_ui_texture(gs_ui *ui, gs_rect r, SDL_Texture *t, const SDL_FRect *src) {
    float tw, th;
    if (!t || !SDL_GetTextureSize(t, &tw, &th)) return;
    SDL_FRect s = src ? *src : (SDL_FRect){ 0, 0, tw, th };
    float want = r.w / r.h, have = s.w / s.h;  // crop the source to the target's aspect
    if (have > want) s.x += (s.w - s.h * want) / 2, s.w = s.h * want;
    else if (have < want) s.y += (s.h - s.w / want) / 2, s.h = s.w / want;
    SDL_FRect d = px(ui, r);
    float alpha = 1;
    SDL_GetTextureAlphaModFloat(t, &alpha);
    float fade = ui->opacity * (ui->dim ? DIM : 1);
    if (fade < 1) SDL_SetTextureAlphaModFloat(t, alpha * fade);
    SDL_RenderTexture(ui->r, t, &s, &d);
    if (fade < 1) SDL_SetTextureAlphaModFloat(t, alpha);
}

void gs_ui_clip(gs_ui *ui, const gs_rect *r) {
    ui->clip.on = r != NULL;
    if (!r) { SDL_SetRenderClipRect(ui->r, NULL); return; }
    ui->clip.r = *r;
    SDL_FRect f = px(ui, *r);
    SDL_Rect c = { (int)floorf(f.x), (int)floorf(f.y), (int)ceilf(f.w), (int)ceilf(f.h) };
    SDL_SetRenderClipRect(ui->r, &c);
}

// Clips to the part of r inside the clip in force, which it returns for clip_pop to put back: a
// control that clips its own drawing leaves the clip of the list or page it is in as it was.
static clip_state clip_push(gs_ui *ui, gs_rect r) {
    clip_state before = ui->clip;
    if (before.on) {
        float x0 = fmaxf(r.x, before.r.x), y0 = fmaxf(r.y, before.r.y), x1 = fminf(r.x + r.w, before.r.x + before.r.w), y1 = fminf(r.y + r.h, before.r.y + before.r.h);
        r = (gs_rect){ x0, y0, fmaxf(0, x1 - x0), fmaxf(0, y1 - y0) };
    }
    gs_ui_clip(ui, &r);
    return before;
}

static void clip_pop(gs_ui *ui, clip_state before) { gs_ui_clip(ui, before.on ? &before.r : NULL); }

// ---- Input ----

// The pointer is free for a widget unless the floating layer covered it last frame (widgets in that
// layer, drawn while in_float, are the ones it belongs to).
// Under a modal, what is not in it takes nothing: no pointer, no keys, no place in the Tab order.
static bool covered(const gs_ui *ui) { return ui->modal_last && !ui->in_modal; }
static bool inert(const gs_ui *ui) { return ui->disabled || covered(ui); }

static bool pointer_over(gs_ui *ui, gs_rect r, float x, float y) {
    if (inert(ui)) return false;
    if (!ui->in_float && ui->float_last_on && gs_rect_contains(ui->float_last, x, y)) return false;
    if (!ui->in_float && ui->clip.on && !gs_rect_contains(ui->clip.r, x, y)) return false;  // (cut off by a list's or a page's edge)
    return gs_rect_contains(r, x, y);
}

bool gs_ui_hovered(gs_ui *ui, gs_rect r) { return pointer_over(ui, r, ui->in.x, ui->in.y); }
bool gs_ui_clicked(gs_ui *ui, gs_rect r) { return ui->in.released && pointer_over(ui, r, ui->in.x, ui->in.y) && pointer_over(ui, r, ui->press_x, ui->press_y); }
// Scrolls by the wheel as far as the ends allow and takes the wheel only when that moved something,
// so a list or text area at its end, or too short to scroll, leaves the wheel to the page it is in.
static void wheel_scroll(gs_ui *ui, gs_rect r, float *scroll, float max_scroll, float step) {
    float to = SDL_clamp(*scroll - ui->in.wheel * step - ui->in.pan, 0, max_scroll);
    if (to != SDL_clamp(*scroll, 0, max_scroll)) {
        if (ui->in.pan) ui->touch.flung = r;  // (what a fling scrolls)
        *scroll = to, ui->in.wheel = ui->in.pan = 0;
    }
}

static gs_rect outset(gs_rect r, float d) { return (gs_rect){ r.x - d, r.y - d, r.w + 2 * d, r.h + 2 * d }; }
static bool pressed(gs_ui *ui, gs_rect r) { return ui->in.pressed && pointer_over(ui, r, ui->in.x, ui->in.y); }

bool gs_ui_key(gs_ui *ui, SDL_Keycode key, SDL_Keymod mods) {
    if (covered(ui)) return false;
    for (int i = 0; i < ui->in.nkeys; i++)
        if (!ui->taken[i] && ui->in.keys[i] == key && (mods ? (ui->in.mods[i] & mods) != 0 : !(ui->in.mods[i] & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))))
            return ui->taken[i] = true;
    return false;
}

void gs_ui_focus(gs_ui *ui, const char *id) {
    set_focus(ui, id ? hash(id) : 0);
    // (under a modal, or as it goes, this is where the keyboard goes once it has gone, not to what had it before)
    if (!ui->in_modal && (ui->modal_now || ui->modal_last)) ui->modal_focus = ui->focus;
}
bool gs_ui_focused(gs_ui *ui, const char *id) { return ui->focus == hash(id); }

bool gs_ui_where(gs_ui *ui, const char *id, gs_rect *r) {
    uint32_t h = hash(id);
    for (int i = 0; i < ui->nstops; i++)
        if (ui->stops[i].id == h) return *r = ui->stops[i].r, true;
    return false;
}

void gs_ui_disable(gs_ui *ui, bool disabled, bool dim) { ui->disabled = disabled, ui->dim = disabled && dim; }

// Enters a control into the Tab order. True when it has the keyboard.
static bool stop_at(gs_ui *ui, uint32_t h, gs_rect r) {
    if (inert(ui) || ui->in_float) return false;
    if (ui->nstops < STOPS) ui->stops[ui->nstops++] = (stop){ h, ui->page, r };
    return ui->focus == h;
}

// An id for a control that has only a label: the label's, or another when a control drawn earlier in
// the frame has the same label, so each of several "Remove" buttons is a stop of its own.
static uint32_t label_id(gs_ui *ui, const char *label) {
    uint32_t h = hash(label);
    for (int i = 0; i < ui->nstops; i++)
        if (ui->stops[i].id == h) h = h * 16777619u + 1, h += !h, i = -1;
    return h;
}

// Space or Enter for the control that has the keyboard. Only once the keyboard has moved the focus:
// after a click those keys are the app's again, and an open menu or dropdown has them first.
static bool act(gs_ui *ui, bool focused) {
    return focused && ui->marked && !ui->float_last_on && (gs_ui_key(ui, SDLK_SPACE, 0) || gs_ui_key(ui, SDLK_RETURN, 0) || gs_ui_key(ui, SDLK_KP_ENTER, 0));
}

// The focus mark: a ring around the control the keyboard has reached.
static void mark(gs_ui *ui, bool focused, gs_rect r, float radius) {
    if (focused && ui->marked) gs_ui_outline(ui, outset(r, 3), radius + 3, 2, ui->style.focus);
}

bool gs_ui_activated(gs_ui *ui, gs_rect r, const char *id) {
    bool focused = stop_at(ui, hash(id), r);
    return gs_ui_clicked(ui, r) || act(ui, focused);
}

void gs_ui_focus_mark(gs_ui *ui, gs_rect r, const char *id, float radius) { mark(ui, ui->focus == hash(id) && !inert(ui), r, radius); }

// ---- Widgets ----

// A button with an id: plain, or filled in `fill` with the accent's text colour.
static bool button(gs_ui *ui, gs_rect r, uint32_t h, const char *label, const SDL_FColor *fill) {
    bool focused = stop_at(ui, h, r), hot = gs_ui_hovered(ui, r);
    float radius = fminf(ui->style.button_radius >= 0 ? ui->style.button_radius : ui->style.radius, r.h / 2);  // (as round as a pill at most)
    gs_ui_round(ui, r, radius, fill ? (hot ? ui->style.text : *fill) : hot ? ui->style.border : ui->style.raised);
    gs_ui_text(ui, gs_inset(r, 6), label, ui->style.text_px, fill ? ui->style.accent_text : ui->style.text, 0);
    mark(ui, focused, r, radius);
    return gs_ui_clicked(ui, r) || act(ui, focused);
}

bool gs_ui_button(gs_ui *ui, gs_rect r, const char *label) { return button(ui, r, label_id(ui, label), label, NULL); }
bool gs_ui_button_primary(gs_ui *ui, gs_rect r, const char *label) { return button(ui, r, label_id(ui, label), label, &ui->style.accent); }
bool gs_ui_button_danger(gs_ui *ui, gs_rect r, const char *label) { return button(ui, r, label_id(ui, label), label, &ui->style.warning); }

static SDL_FColor mix(SDL_FColor a, SDL_FColor b, float t) {
    return (SDL_FColor){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
}

static float ease_to(gs_ui *ui, widget *w, float target, int ms) {
    if (!w->eased) w->eased = true, w->from = w->to = w->value = target;
    if (target != w->to) w->from = w->value, w->to = target, w->since = ui->now;
    float t = ms > 0 && w->from != w->to ? (float)(ui->now - w->since) / (float)ms : 1;
    w->value = t >= 1 ? w->to : w->from + (w->to - w->from) * gs_ease(t);
    if (t < 1) wake_within(ui, 16);
    return w->value;
}

float gs_ui_ease(gs_ui *ui, const char *id, float target, int ms) { return ease_to(ui, state(ui, hash(id)), target, ms); }

bool gs_ui_switch(gs_ui *ui, gs_rect r, const char *id, bool *on) {
    uint32_t h = hash(id);
    bool focused = stop_at(ui, h, r), hit = gs_ui_clicked(ui, r) || act(ui, focused);
    if (hit) *on = !*on;
    float t = ease_to(ui, state(ui, h), *on ? 1 : 0, 120), half = r.h / 2;
    gs_ui_round(ui, r, half, mix(ui->style.raised, ui->style.accent, t));
    SDL_FColor edge = gs_ui_hovered(ui, r) ? ui->style.muted : ui->style.border;
    edge.a *= 1 - t;
    gs_ui_outline(ui, r, half, 1, edge);
    gs_ui_circle(ui, r.x + half + (r.w - r.h) * t, r.y + half, half - 3, mix(ui->style.muted, ui->style.accent_text, t));
    mark(ui, focused, r, half);
    return hit;
}

bool gs_ui_radio(gs_ui *ui, gs_rect r, const char *id, const char *label, bool selected) {
    bool focused = stop_at(ui, hash(id), r), hit = gs_ui_clicked(ui, r) || act(ui, focused);
    gs_rect ring = { r.x + 1, r.y + r.h / 2 - 8, 16, 16 };
    gs_ui_outline(ui, ring, 8, 1.5f, selected ? ui->style.accent : gs_ui_hovered(ui, r) ? ui->style.text : ui->style.muted);
    if (selected) gs_ui_circle(ui, ring.x + 8, ring.y + 8, 4.5f, ui->style.accent);
    gs_ui_text(ui, (gs_rect){ r.x + 26, r.y, fmaxf(0, r.w - 26), r.h }, label, ui->style.text_px, ui->style.text, -1);
    mark(ui, focused, ring, 8);
    return hit && !selected;
}

bool gs_ui_stops(gs_ui *ui, gs_rect r, const char *id, int *value, int count) {
    if (count < 2) return false;
    uint32_t h = hash(id);
    bool focused = stop_at(ui, h, r);
    int before = *value;
    float x0 = r.x + 9, x1 = r.x + r.w - 9, y = r.y + r.h / 2;
    if (pressed(ui, r)) ui->drag = h;
    if (ui->drag == h) *value = (int)floorf((ui->in.x - x0) / (x1 - x0) * (float)(count - 1) + 0.5f);
    if (focused && ui->marked) {
        while (gs_ui_key(ui, SDLK_RIGHT, 0) || gs_ui_key(ui, SDLK_UP, 0)) ++*value;
        while (gs_ui_key(ui, SDLK_LEFT, 0) || gs_ui_key(ui, SDLK_DOWN, 0)) --*value;
        if (gs_ui_key(ui, SDLK_HOME, 0)) *value = 0;
        if (gs_ui_key(ui, SDLK_END, 0)) *value = count - 1;
    }
    *value = SDL_clamp(*value, 0, count - 1);
    float knob = x0 + (x1 - x0) * (float)*value / (float)(count - 1);
    gs_ui_round(ui, (gs_rect){ x0, y - 2, x1 - x0, 4 }, 2, ui->style.raised);
    gs_ui_round(ui, (gs_rect){ x0, y - 2, knob - x0, 4 }, 2, ui->style.accent);
    for (int i = 0; i < count; i++) gs_ui_circle(ui, x0 + (x1 - x0) * (float)i / (float)(count - 1), y, 2.5f, i <= *value ? ui->style.accent : ui->style.muted);
    gs_ui_circle(ui, knob, y, 8, gs_ui_hovered(ui, r) || ui->drag == h ? ui->style.text : ui->style.accent);
    mark(ui, focused, (gs_rect){ knob - 8, y - 8, 16, 16 }, 8);
    return *value != before;
}

bool gs_ui_link(gs_ui *ui, gs_rect r, const char *label) {
    float size = ui->style.text_px;
    float width = gs_ui_text_width(ui, label, size);
    gs_rect hit = { r.x, r.y, width > 0 ? fminf(r.w, width) : r.w, r.h };
    bool focused = stop_at(ui, label_id(ui, label), hit), hot = gs_ui_hovered(ui, hit);
    if (hot) ui->cursor_want = 1;
    SDL_FColor c = hot ? ui->style.text : ui->style.accent;
    gs_ui_text(ui, hit, label, size, c, -1);
    gs_ui_fill(ui, (gs_rect){ hit.x, r.y + r.h / 2 + size * 0.36f + 2, hit.w, 1 }, c);
    mark(ui, focused, hit, 2);
    return gs_ui_clicked(ui, hit) || act(ui, focused);
}

bool gs_ui_toggle(gs_ui *ui, gs_rect r, const char *label, bool *on) {
    bool focused = stop_at(ui, label_id(ui, label), r);
    bool hit = gs_ui_clicked(ui, r) || act(ui, focused);
    if (hit) *on = !*on;
    gs_rect box = { r.x, r.y + (r.h - 16) / 2, 16, 16 };
    float radius = fminf(ui->style.radius, 4);
    gs_ui_round(ui, box, radius, *on ? ui->style.accent : ui->style.raised);
    gs_ui_outline(ui, box, radius, 1, gs_ui_hovered(ui, r) ? ui->style.text : ui->style.border);
    if (*on) gs_ui_round(ui, gs_inset(box, 4), radius / 2, ui->style.accent_text);
    gs_rect rest = r;
    gs_cut_left(&rest, 22);
    gs_ui_text(ui, rest, label, ui->style.text_px, ui->style.text, -1);
    mark(ui, focused, box, radius);
    return hit;
}

bool gs_ui_slider(gs_ui *ui, gs_rect r, const char *id, float *value, float min, float max) {
    uint32_t h = hash(id);
    bool focused = stop_at(ui, h, r);
    if (pressed(ui, r)) ui->drag = h;
    float before = *value;
    if (ui->drag == h && max > min) *value = fminf(max, fmaxf(min, min + (ui->in.x - r.x) / r.w * (max - min)));
    if (focused && ui->marked && max > min) {  // the arrows move it a twentieth of its range, Home and End to its ends
        float step = (max - min) / 20;
        while (gs_ui_key(ui, SDLK_RIGHT, 0) || gs_ui_key(ui, SDLK_UP, 0)) *value = fminf(max, *value + step);
        while (gs_ui_key(ui, SDLK_LEFT, 0) || gs_ui_key(ui, SDLK_DOWN, 0)) *value = fmaxf(min, *value - step);
        if (gs_ui_key(ui, SDLK_HOME, 0)) *value = min;
        if (gs_ui_key(ui, SDLK_END, 0)) *value = max;
    }
    float t = max > min ? (*value - min) / (max - min) : 0;
    gs_rect track = { r.x, r.y + r.h / 2 - 2, r.w, 4 }, knob = { r.x + r.w * t - 5, r.y + r.h / 2 - 7, 10, 14 };
    float radius = ui->style.radius;
    gs_ui_round(ui, track, fminf(radius, 2), ui->style.raised);
    gs_ui_round(ui, (gs_rect){ track.x, track.y, track.w * t, track.h }, fminf(radius, 2), ui->style.accent);
    gs_ui_round(ui, knob, fminf(radius, 5), gs_ui_hovered(ui, r) || ui->drag == h ? ui->style.text : ui->style.muted);
    mark(ui, focused, knob, fminf(radius, 5));
    return *value != before;
}

// A text cursor, on for BLINK_MS and off for as long from when it last moved, with a frame asked for
// at each change; none in a window without the keyboard, which typing would not reach.
static void caret(gs_ui *ui, gs_rect r) {
    ui->caret_at = r, ui->caret_any = true;  // (where a toolbar with Paste goes in a field with nothing selected)
    if (ui->away) return;
    uint64_t t = ui->now - ui->caret_since;
    if (t % (2 * BLINK_MS) < BLINK_MS) gs_ui_fill(ui, r, ui->style.text);
    wake_within(ui, (int)(BLINK_MS - t % BLINK_MS));
}

// ---- Undo ----

static char *copy(const char *s) {
    size_t n = strlen(s) + 1;
    char *c = malloc(n);
    return c ? memcpy(c, s, n) : NULL;
}

static void forget(snapshot *steps, int *n) {
    for (int i = 0; i < *n; i++) free(steps[i].text);
    *n = 0;
}

// The history of control `w`, with `buf` as the app hands it this frame: a fresh one when the app
// changed the text since the control last did. NULL for a secret's (what is typed there is not kept).
static history *history_find(gs_ui *ui, uint32_t id) {
    history *h = NULL, *oldest = &ui->histories[0];
    for (int i = 0; i < HISTORIES && !h; i++) {
        if (ui->histories[i].id == id) h = &ui->histories[i];
        else if (ui->histories[i].frame < oldest->frame) oldest = &ui->histories[i];
    }
    if (!h) h = oldest, forget(h->undo, &h->nundo), forget(h->redo, &h->nredo), free(h->last), h->last = NULL, h->id = id;
    h->frame = ui->frame;
    return h;
}

static history *history_of(gs_ui *ui, widget *w, const char *buf, bool secret) {
    if (secret) return NULL;
    history *h = history_find(ui, w->id);
    if (!h->last || strcmp(h->last, buf)) forget(h->undo, &h->nundo), forget(h->redo, &h->nredo), free(h->last), h->last = copy(buf), h->kind = 0;
    if (w->cursor != h->end) h->kind = 0;  // (the cursor was moved: typing there is a new step)
    return h;
}

static snapshot take(const widget *w, const char *buf) { return (snapshot){ copy(buf), w->cursor, w->anchor, w->anchored, w->all }; }

static void push(snapshot *steps, int *n, snapshot s) {
    if (!s.text) return;
    if (*n == UNDOS) free(steps[0].text), memmove(steps, steps + 1, sizeof *steps * (UNDOS - 1)), --*n;  // (the oldest goes)
    steps[(*n)++] = s;
}

// Before an edit of `kind`, typing `typed` when it is typing: the text as it is becomes a step to undo
// back to, unless the edit continues the one before (typing on within a word, or deleting on, with no
// pause or cursor move between).
static void before_edit(gs_ui *ui, history *h, const widget *w, const char *buf, int kind, const char *typed) {
    if (!h) return;
    bool word = kind == EDIT_TYPE && typed && typed[0] != ' ' && typed[0] != '\n' && w->cursor > 0 && (buf[w->cursor - 1] == ' ' || buf[w->cursor - 1] == '\n');
    if (kind == EDIT_ONE || kind != h->kind || ui->now - h->at > PAUSE_MS || word || !h->nundo) push(h->undo, &h->nundo, take(w, buf)), forget(h->redo, &h->nredo);
    h->kind = kind == EDIT_ONE ? 0 : kind, h->at = ui->now;
}

// After the control's edits this frame: what it left in the buffer.
static void after_edits(history *h, const widget *w, const char *buf) {
    if (!h) return;
    h->end = w->cursor;
    if (!h->last || strcmp(h->last, buf)) free(h->last), h->last = copy(buf);
}

// Undoes (or redoes) a step: the text, cursor and selection go back to it, and what was there goes on the other stack.
static bool undo(history *h, widget *w, char *buf, size_t size, bool redo) {
    if (!h) return false;
    snapshot *from = redo ? h->redo : h->undo, *to = redo ? h->undo : h->redo;
    int *nfrom = redo ? &h->nredo : &h->nundo, *nto = redo ? &h->nundo : &h->nredo;
    if (!*nfrom) return false;
    snapshot s = from[--*nfrom];
    push(to, nto, take(w, buf));
    SDL_strlcpy(buf, s.text, size);
    int len = (int)strlen(buf);
    w->cursor = SDL_min(s.cursor, len), w->anchor = SDL_min(s.anchor, len), w->anchored = s.anchored, w->all = s.all, w->want = false;
    free(s.text);
    h->kind = 0;
    return true;
}

void gs_ui_edited(gs_ui *ui, const char *id, const char *buf, int cursor) {
    widget *w = state(ui, hash(id));
    history *h = history_find(ui, w->id);
    if (h->last && strcmp(h->last, buf)) {  // what the control left, with its cursor and selection, is the step back
        snapshot was = take(w, h->last);
        push(h->undo, &h->nundo, was), forget(h->redo, &h->nredo);
    }
    free(h->last), h->last = copy(buf);
    w->cursor = h->end = SDL_clamp(cursor, 0, (int)strlen(buf)), w->anchored = w->all = false, w->want = false, h->kind = 0;
}

// Ctrl+Z (Cmd+Z on macOS) undoes; Ctrl+Shift+Z, Cmd+Shift+Z and Ctrl+Y redo. Returns 1 for undo, 2 for redo, 0 for neither.
static int undo_key(SDL_Keycode k, SDL_Keymod mods) {
    if (!(mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) return 0;
    if (k == SDLK_Z) return mods & SDL_KMOD_SHIFT ? 2 : 1;
    return k == SDLK_Y ? 2 : 0;
}

static bool is_gap(char ch) { return ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r'; }
static int word_prev(const char *b, int p) {
    while (p > 0 && is_gap(b[p - 1])) p--;
    while (p > 0 && !is_gap(b[p - 1])) p--;
    return p;
}
static int word_next(const char *b, int len, int p) {
    while (p < len && is_gap(b[p])) p++;
    while (p < len && !is_gap(b[p])) p++;
    return p;
}

static void select_to(widget *w, int offset, bool extend) {
    if (extend && !w->anchored) w->anchor = w->cursor, w->anchored = true;
    if (!extend) w->anchored = false;
    w->cursor = offset;
}

// A selection the pointer makes in an editable text: on a press, by the unit its clicks give (1 a
// place, 2 the word under the pointer, 3 its paragraph, the whole text in a field), and on a drag,
// growing by that unit from the one first pressed, as in any editor. `at` is the place nearest the
// pointer and `under` the byte under it. Shift with a press extends the selection there.
static void pointer_select(gs_ui *ui, widget *w, const char *buf, int at, int under, bool press, bool shift, bool hide_words) {
    if (press && shift) {
        if (!w->anchored) w->anchor = w->cursor, w->anchored = true;
        w->cursor = at, ui->select_unit = 1;
        return;
    }
    if (press) ui->select_unit = SDL_clamp(ui->in.clicks, 1, 3);
    int unit = hide_words && ui->select_unit > 1 ? 3 : ui->select_unit;  // (a masked field's words are not shown, so not picked out)
    if (unit == 1) {
        if (press) w->anchor = at, w->anchored = true;
        w->cursor = at;
        return;
    }
    int lo, hi;
    unit_of(buf, under, unit, &lo, &hi);
    if (press) ui->select_lo = lo, ui->select_hi = hi;
    if (lo < ui->select_lo) w->anchor = ui->select_hi, w->cursor = lo;
    else w->anchor = ui->select_lo, w->cursor = SDL_max(hi, ui->select_hi);
    w->anchored = true;
}

#ifdef __ANDROID__
static int anchor_of(const widget *w) { return w->anchored ? w->anchor : w->cursor; }
#endif

// True when the text of the field or text area `h`, or what is selected of it, is no longer what the
// last frame left: a drag, a selection's handles or the app changed it. (Asked before the frame's typing;
// a drag's selection waits until it is let go.)
static bool keyboard_behind(const gs_ui *ui, uint32_t h, const widget *w, const char *buf) {
#ifdef __ANDROID__
    return ui->keyboard_at == h && !ui->in.down && (w->cursor != ui->keyboard_cursor || anchor_of(w) != ui->keyboard_anchor || hash(buf) != ui->keyboard_text);
#else
    (void)ui, (void)h, (void)w, (void)buf;
    return false;
#endif
}

// The on-screen keyboard composes and corrects at the cursor of the field or text area `h` in the text
// around it, told again when the keyboard comes to the control and whenever its text or cursor changes
// other than by typing (Android's keyboard otherwise keeps working where typing last left it).
static void keyboard_follows(gs_ui *ui, uint32_t h, const widget *w, const char *buf, bool secret, bool moved) {
#ifdef __ANDROID__
    int anchor = anchor_of(w);
    if (moved || ui->keyboard_at != h) gs_android_keyboard_restart(secret ? "" : buf, secret ? 0 : (size_t)SDL_min(anchor, w->cursor), secret ? 0 : (size_t)SDL_max(anchor, w->cursor));
    // (while a drag selects, what the keyboard was told of stays the place it was pressed at)
    if (moved || ui->keyboard_at != h || !ui->in.down) ui->keyboard_text = hash(buf), ui->keyboard_cursor = w->cursor, ui->keyboard_anchor = anchor;
#else
    (void)w, (void)buf, (void)secret, (void)moved;
#endif
    ui->keyboard_at = h;
}

// Typed text in the selection's place, at the cursor; a paste (`one`) is one step to undo.
static bool field_put(gs_ui *ui, history *h, widget *w, char *buf, size_t size, size_t *len, const char *typed, size_t n, bool one) {
    bool has = w->anchored && w->anchor != w->cursor;
    int lo = has ? SDL_min(w->anchor, w->cursor) : w->cursor, hi = has ? SDL_max(w->anchor, w->cursor) : w->cursor;
    if (!n || *len - (size_t)(hi - lo) + n >= size) return false;
    char piece_of[256];  // (what before_edit reads of it: its first characters)
    SDL_strlcpy(piece_of, typed, SDL_min(n + 1, sizeof piece_of));
    before_edit(ui, h, w, buf, one || has ? EDIT_ONE : EDIT_TYPE, piece_of);
    memmove(buf + lo + n, buf + hi, *len - (size_t)hi + 1);
    memcpy(buf + lo, typed, n);
    *len = *len - (size_t)(hi - lo) + n, w->cursor = lo + (int)n, w->anchored = false, ui->caret_since = ui->now;
    return true;
}

// The field's edits: typed text, and the keys that move the cursor or change the text.
static bool edit(gs_ui *ui, widget *w, char *buf, size_t size, bool secret) {
    bool changed = false;
    size_t len = strlen(buf);
    w->cursor = SDL_clamp(w->cursor, 0, (int)len), w->anchor = SDL_clamp(w->anchor, 0, (int)len);
    history *h = history_of(ui, w, buf, secret);
    char clean[512];
    const char *typed = ui->in.text;
    int done = 0;  // of typed, put in
    for (int i = 0; i < ui->in.nkeys; i++) {
        if (ui->in.text_at[i] > done) changed |= field_put(ui, h, w, buf, size, &len, typed + done, (size_t)(ui->in.text_at[i] - done), false), done = ui->in.text_at[i];
        SDL_Keycode k = ui->in.keys[i];
        SDL_Keymod mods = ui->in.mods[i];
        bool ctrl = mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI), shift = mods & SDL_KMOD_SHIFT;
        if (ui->taken[i]) continue;
        bool has = w->anchored && w->anchor != w->cursor;
        int lo = SDL_min(w->anchor, w->cursor), hi = SDL_max(w->anchor, w->cursor);
        if (undo_key(k, mods)) {
            if (h && undo(h, w, buf, size, undo_key(k, mods) == 2)) len = strlen(buf), changed = true;
        } else if (ctrl && k == SDLK_V) {
            char *paste = SDL_GetClipboardText();
            size_t n = 0;
            for (const char *p = paste ? paste : ""; *p && n + 1 < sizeof clean; p++) clean[n++] = *p == '\n' || *p == '\r' || *p == '\t' ? ' ' : *p;
            clean[n] = 0;
            SDL_free(paste);
            changed |= field_put(ui, h, w, buf, size, &len, clean, n, true);
        } else if (ctrl && k == SDLK_A) {
            w->anchor = 0, w->cursor = (int)len, w->anchored = true;
        } else if (ctrl && (k == SDLK_C || k == SDLK_X)) {
            if (has && !secret) {  // (what is shown as dots is not copied out)
                gs_clipboard_set(piece(ui, buf, lo, hi));
                if (k == SDLK_X) before_edit(ui, h, w, buf, EDIT_ONE, NULL), memmove(buf + lo, buf + hi, len - (size_t)hi + 1), len -= (size_t)(hi - lo), w->cursor = lo, w->anchored = false, changed = true;
            }
        } else if (k == SDLK_BACKSPACE || k == SDLK_DELETE) {
            // A selection goes; else a character, or with Ctrl or Alt a word (Alt+Backspace as macOS and terminals have it).
            bool word = ctrl || (mods & SDL_KMOD_ALT), back = k == SDLK_BACKSPACE;
            int from = has ? lo : back ? (word ? word_prev(buf, w->cursor) : gs_utf8_grapheme_prev(buf, w->cursor)) : w->cursor;
            int to = has ? hi : back ? w->cursor : (word ? word_next(buf, (int)len, w->cursor) : gs_utf8_grapheme_next(buf, w->cursor));
            if (to > from) {
                before_edit(ui, h, w, buf, has || word ? EDIT_ONE : EDIT_DELETE, NULL);
                memmove(buf + from, buf + to, len - (size_t)to + 1), len -= (size_t)(to - from), w->cursor = from, changed = true;
            }
            w->anchored = false;
        } else if (k == SDLK_LEFT || k == SDLK_RIGHT) {
            bool left = k == SDLK_LEFT;
            if (has && !shift) select_to(w, left ? lo : hi, false);
            else select_to(w, left ? (ctrl ? word_prev(buf, w->cursor) : gs_utf8_grapheme_prev(buf, w->cursor)) : (ctrl ? word_next(buf, (int)len, w->cursor) : gs_utf8_grapheme_next(buf, w->cursor)), shift);
        } else if (k == SDLK_HOME || k == SDLK_END) {
            select_to(w, k == SDLK_HOME ? 0 : (int)len, shift);
        } else if (k == SDLK_ESCAPE && len) {
            before_edit(ui, h, w, buf, EDIT_ONE, NULL), buf[0] = 0, len = 0, w->cursor = 0, w->anchored = false, changed = true;  // Esc clears the field; a second Esc goes to the app
        } else if (!ctrl && !(mods & SDL_KMOD_ALT) && k >= 32 && k < 127) {
            // A printable key arrives as typed text too: it is the field's, not a shortcut's.
        } else {
            continue;
        }
        ui->taken[i] = true, ui->caret_since = ui->now;
        if (!ui->in.own[i] && k != SDLK_BACKSPACE && k != SDLK_DELETE && !(k >= 32 && k < 127 && !ctrl)) ui->cursor_moved = true;
    }
    changed |= field_put(ui, h, w, buf, size, &len, typed + done, strlen(typed + done), false);
    after_edits(h, w, buf);
    return changed;
}

// buf as a masked field shows it, a bullet for each character, and where its cursor is among them.
static int bullets(const char *buf, int cursor, char *out, size_t size) {
    int at = 0, n = 0;
    for (int i = 0; buf[i] && (size_t)n + 4 < size; i = gs_utf8_grapheme_next(buf, i)) {
        if (i < cursor) at = n + 3;
        memcpy(out + n, "\xE2\x80\xA2", 3), n += 3;
    }
    out[n] = 0;
    return at;
}

static bool field(gs_ui *ui, gs_rect r, const char *id, char *buf, size_t size, const char *placeholder, int flags) {
    uint32_t h = hash(id);
    widget *w = state(ui, h);
    if (w->all) w->anchor = 0, w->cursor = (int)strlen(buf), w->anchored = true, w->all = false;  // (the whole text, as a number field asks)
    float s = ui->scale, pad = 8, text_px = ui->style.text_px;
    gs_rect inner = gs_inset(r, pad);
    inner.y = r.y, inner.h = r.h;
    char dots[768];
    bool was = stop_at(ui, h, r), masked = (flags & GS_UI_MASKED) && !((flags & GS_UI_REVEAL) && was);
    if (gs_ui_hovered(ui, r)) ui->cursor_want = 2;
    bool press = pressed(ui, r);
    if (press) {
        if (ui->focus != h) gs_ui_focus(ui, id);
        ui->drag = h;
    }
    if (ui->drag == h && (ui->in.down || press)) {  // a press places the cursor or picks a word or the whole; a drag selects
        if (masked) bullets(buf, 0, dots, sizeof dots);
        const char *text = masked ? dots : buf;
        const gs_line *l = gs_fontset_line(ui->fonts, text_px * s, text);
        float x = (ui->in.x - inner.x) * s;
        int at = l ? gs_line_hit(l, x, text) : 0;
        int under = l && at > 0 && gs_line_caret(l, at) > x ? gs_utf8_grapheme_prev(text, at) : at;  // (the character under the pointer, not the next)
        if (masked) {  // (the bullet's place, as the character's)
            int to = 0;
            for (int n = at / 3; n > 0 && buf[to]; n--) to = gs_utf8_grapheme_next(buf, to);
            at = under = to;
        }
        pointer_select(ui, w, buf, at, under, press, press && (SDL_GetModState() & SDL_KMOD_SHIFT), masked);
        ui->caret_since = ui->now;
    }
    if (ui->focus == h && ui->in.pressed && !gs_rect_contains(r, ui->in.x, ui->in.y)) gs_ui_focus(ui, NULL);  // a click elsewhere leaves it
    bool focused = ui->focus == h && !inert(ui), changed = false;
    if (focused && (flags & GS_UI_KEEP) && gs_ui_key(ui, SDLK_ESCAPE, 0)) gs_ui_focus(ui, NULL), focused = false;  // Esc lets go and keeps the text
    masked = (flags & GS_UI_MASKED) && !((flags & GS_UI_REVEAL) && focused);
    if (focused) {
        if (!SDL_TextInputActive(ui->win)) SDL_StartTextInput(ui->win);
        ui->text_focus = h;
        ui->cursor_moved = false;
        bool behind = keyboard_behind(ui, h, w, buf);
        changed = edit(ui, w, buf, size, masked);
        bool secret = flags & GS_UI_MASKED;  // (a secret is not the keyboard's to learn)
        keyboard_follows(ui, h, w, buf, secret, press || behind || ui->cursor_moved);
    }
    if (!focused) w->anchored = false;  // (a selection is the focused field's)
    int cursor = masked ? bullets(buf, w->cursor, dots, sizeof dots) : w->cursor;
    int other = w->anchored ? (masked ? bullets(buf, w->anchor, dots, sizeof dots) : w->anchor) : cursor;
    if (masked) bullets(buf, (int)strlen(buf), dots, sizeof dots);  // (the dots for all of it, to draw)
    const char *shown = masked ? dots : buf;
    gs_ui_round(ui, r, ui->style.radius, ui->style.raised);
    gs_ui_outline(ui, r, ui->style.radius, 1, focused ? ui->style.accent : gs_ui_hovered(ui, r) ? ui->style.muted : ui->style.border);
    clip_state outer = clip_push(ui, r);
    if (other != cursor) {  // what is selected
        const gs_line *l = gs_fontset_line(ui->fonts, text_px * s, shown);
        float x0 = l ? gs_line_caret(l, SDL_min(other, cursor)) / s : 0, x1 = l ? gs_line_caret(l, SDL_max(other, cursor)) / s : 0;
        gs_rect fill_at = { inner.x + x0, r.y + 5, fminf(x1 - x0, inner.w - x0), r.h - 10 };
        gs_ui_fill(ui, fill_at, ui->style.border);
        if (!masked) selection_drawn(ui, fill_at, true, h, SDL_min(w->anchor, w->cursor), SDL_max(w->anchor, w->cursor));
    }
    if (buf[0] || ui->composition[0]) gs_ui_text(ui, (gs_rect){ inner.x, r.y, 1e6f, r.h }, shown, text_px, ui->style.text, -1);
    else if (placeholder) gs_ui_text(ui, inner, placeholder, text_px, ui->style.muted, -1);
    if (focused) {
        const gs_line *l = gs_fontset_line(ui->fonts, text_px * s, shown);
        float cx = inner.x + (l ? gs_line_caret(l, cursor) / s : 0);
        if (ui->composition[0]) {  // what the input method is composing, underlined at the cursor
            float cw = gs_ui_text(ui, (gs_rect){ cx, r.y, 1e6f, r.h }, ui->composition, text_px, ui->style.accent, -1);
            gs_ui_fill(ui, (gs_rect){ cx, r.y + r.h - 7, cw, 1 }, ui->style.accent);
            cx += cw;
        }
        caret(ui, (gs_rect){ cx, r.y + 6, 1.5f, r.h - 12 });
        text_input_area(ui, (gs_rect){ r.x, r.y, r.w, r.h }, cx - r.x);
    }
    clip_pop(ui, outer);
    return changed;
}

bool gs_ui_field(gs_ui *ui, gs_rect r, const char *id, char *buf, size_t size, const char *placeholder) { return field(ui, r, id, buf, size, placeholder, 0); }
bool gs_ui_input(gs_ui *ui, gs_rect r, const char *id, char *buf, size_t size, const char *placeholder, int flags) { return field(ui, r, id, buf, size, placeholder, flags); }

static void number_text(char *out, size_t size, double value, int decimals) { snprintf(out, size, "%.*f", SDL_clamp(decimals, 0, 9), value); }

bool gs_ui_number(gs_ui *ui, gs_rect r, const char *id, double *value, double min, double max, double step, int decimals) {
    uint32_t h = hash(id);
    double before = *value;
    if (ui->focus != h || inert(ui)) {  // at rest it shows the value
        char shown[32];
        if (ui->number == h) ui->number = 0;
        number_text(shown, sizeof shown, *value, decimals);
        field(ui, r, id, shown, sizeof shown, NULL, GS_UI_KEEP);
        return false;
    }
    widget *w = state(ui, h);
    if (ui->number != h) {  // taken up: its text is the value's, all selected, so that typing replaces it
        ui->number = h;
        number_text(ui->number_text, sizeof ui->number_text, *value, decimals);
        w->all = true, w->cursor = (int)strlen(ui->number_text);
    }
    char *typed = ui->in.text, *keep = typed;  // only what a number is written with gets in
    for (; *typed; typed++) {
        char c = *typed == ',' ? '.' : *typed;
        if ((c >= '0' && c <= '9') || c == '-' || (c == '.' && decimals > 0)) *keep++ = c;
    }
    *keep = 0;
    int steps = 0;
    bool commit = false;
    while (gs_ui_key(ui, SDLK_UP, 0)) steps++;
    while (gs_ui_key(ui, SDLK_DOWN, 0)) steps--;
    for (int i = 0; i < ui->in.nkeys; i++) commit = commit || ui->in.keys[i] == SDLK_RETURN || ui->in.keys[i] == SDLK_KP_ENTER;  // (Enter stays the app's)
    field(ui, r, id, ui->number_text, sizeof ui->number_text, NULL, GS_UI_KEEP);
    char *end;
    double v = SDL_strtod(ui->number_text, &end), unit = pow(10, SDL_clamp(decimals, 0, 9));
    if (end == ui->number_text) v = *value;  // (nothing of a number yet)
    if (steps) v += steps * step;
    *value = SDL_clamp(round(v * unit) / unit, min, max);
    if (steps || commit) {  // written out again as the value it came to
        number_text(ui->number_text, sizeof ui->number_text, *value, decimals);
        w->cursor = (int)strlen(ui->number_text), w->all = false;
    }
    return *value != before;
}

// ---- Text area ----

#define AREA_PAD_X 8
#define AREA_PAD_Y 5

float gs_ui_textarea_height(gs_ui *ui, const char *buf, float width, int max_lines) {
    const gs_wrap *w = wrap_of(ui, buf, ui->style.text_px, width - 2 * AREA_PAD_X);
    int lines = w ? w->count : 1;
    return fmaxf(ui->style.row, fminf(lines, fmaxf(1, max_lines)) * gs_ui_line_height(ui, ui->style.text_px) + 2 * AREA_PAD_Y);
}

static int line_at(const gs_wrap *w, int offset) {  // the line a cursor at `offset` is on: the last to start at or before it
    int line = 0;
    for (int i = 1; i < w->count && w->lines[i].start <= offset; i++) line = i;
    return line;
}

// Line `i` as the cursor moves in it: with the spaces that hang at its end, which the wrapped line
// leaves out. A line that ends the text or a paragraph holds all of them, and one that wraps holds
// all but the last, after which the cursor is at the start of the next line.
static gs_wrap_line edit_line(const gs_wrap *w, int i, const char *buf) {
    gs_wrap_line ln = w->lines[i];
    int next = i + 1 < w->count ? w->lines[i + 1].start : (int)strlen(buf), end = next;
    while (end > ln.end && (buf[end - 1] == '\n' || buf[end - 1] == '\r')) end--;
    if (end == next && i + 1 < w->count) end--;  // (a soft break)
    ln.end = SDL_max(ln.end, end);
    return ln;
}

// A line shaped alone, and where it starts across: a right-to-left line reads from the right edge.
static const gs_line *area_line(gs_ui *ui, const char *buf, const gs_wrap_line *ln, float inner_x, float inner_w, float *origin) {
    piece(ui, buf, ln->start, ln->end);  // (the line's own text, for whoever asks where a point falls in it)
    const gs_line *l = gs_fontset_line_part(ui->fonts, ui->style.text_px * ui->scale, buf, ln->start, ln->end, ln->rtl ? GS_DIR_RTL : GS_DIR_LTR);
    *origin = inner_x + (ln->rtl && l ? inner_w - l->width / ui->scale : 0);
    return l;
}

static float caret_x(gs_ui *ui, const char *buf, const gs_wrap_line *ln, int offset, float inner_x, float inner_w) {
    float origin;
    const gs_line *l = area_line(ui, buf, ln, inner_x, inner_w, &origin);
    float x = origin + (l ? gs_line_caret(l, SDL_clamp(offset, ln->start, ln->end) - ln->start) / ui->scale : 0);
    return SDL_clamp(x, inner_x, inner_x + inner_w);  // (spaces may hang past the edge)
}

// The offset nearest to point x across line `ln`.
static int offset_at(gs_ui *ui, const char *buf, const gs_wrap_line *ln, float x, float inner_x, float inner_w) {
    float origin;
    const gs_line *l = area_line(ui, buf, ln, inner_x, inner_w, &origin);
    if (!l) return ln->start;
    return ln->start + SDL_min(gs_line_hit(l, (x - origin) * ui->scale, ui->piece), ln->end - ln->start);
}

// Replaces the selection (or nothing, at the cursor) with n bytes of text, as many as fit.
static bool put(char *buf, size_t size, widget *w, const char *text, size_t n) {
    size_t len = strlen(buf);
    int from = w->cursor, to = w->cursor;
    if (w->anchored) from = SDL_min(w->anchor, w->cursor), to = SDL_max(w->anchor, w->cursor);
    size_t room = size - 1 - (len - (size_t)(to - from));
    if (n > room) {
        n = room;
        while (n && (text[n] & 0xC0) == 0x80) n--;  // (not through the middle of a character)
    }
    if (to == from && !n) return false;
    memmove(buf + from + n, buf + to, len - (size_t)to + 1);
    memcpy(buf + from, text, n);
    w->cursor = from + (int)n, w->anchored = false, w->want = false;
    return true;
}


// The clipboard's text as it is put in a text area: line ends as \n, tabs as spaces.
static char *clipboard_lines(void) {
    char *text = SDL_GetClipboardText(), *out = text ? malloc(strlen(text) + 1) : NULL;
    size_t n = 0;
    for (const char *p = text; out && *p; p++) {
        if (*p == '\r' && p[1] == '\n') continue;
        out[n++] = *p == '\r' ? '\n' : *p == '\t' ? ' ' : *p;
    }
    if (out) out[n] = 0;
    SDL_free(text);
    return out;
}

// Typed text into a text area, in the selection's place.
static bool area_put(gs_ui *ui, history *h, widget *w, char *buf, size_t size, const char *typed, size_t n) {
    char piece_of[256];  // (what before_edit reads of it: its first characters)
    SDL_strlcpy(piece_of, typed, SDL_min(n + 1, sizeof piece_of));
    before_edit(ui, h, w, buf, w->anchored && w->anchor != w->cursor ? EDIT_ONE : EDIT_TYPE, piece_of);
    ui->caret_since = ui->now;
    return put(buf, size, w, typed, n);
}

static bool area_edit(gs_ui *ui, widget *w, char *buf, size_t size, gs_rect inner, bool *moved, bool enter_breaks) {
    bool changed = false;
    w->cursor = SDL_clamp(w->cursor, 0, (int)strlen(buf));
    history *h = history_of(ui, w, buf, false);
    int done = 0;  // of the typed text, put in
    for (int i = 0; i < ui->in.nkeys; i++) {
        if (ui->in.text_at[i] > done) changed |= area_put(ui, h, w, buf, size, ui->in.text + done, (size_t)(ui->in.text_at[i] - done)), *moved = true, done = ui->in.text_at[i];
        SDL_Keycode k = ui->in.keys[i];
        SDL_Keymod mods = ui->in.mods[i];
        bool ctrl = mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI), shift = mods & SDL_KMOD_SHIFT;
        if (ui->taken[i]) continue;
        int len = (int)strlen(buf);
        w->cursor = SDL_clamp(w->cursor, 0, len), w->anchor = SDL_clamp(w->anchor, 0, len);
        bool has = w->anchored && w->anchor != w->cursor;
        int lo = SDL_min(w->anchor, w->cursor), hi = SDL_max(w->anchor, w->cursor);
        const gs_wrap *wr = NULL;
        if (k == SDLK_UP || k == SDLK_DOWN || ((k == SDLK_HOME || k == SDLK_END) && !ctrl)) wr = wrap_of(ui, buf, ui->style.text_px, inner.w);
        bool vertical = false;
        if (undo_key(k, mods)) {
            changed |= undo(h, w, buf, size, undo_key(k, mods) == 2);
        } else if (ctrl && k == SDLK_V) {
            char *paste = clipboard_lines();
            if (paste) before_edit(ui, h, w, buf, EDIT_ONE, NULL), changed |= put(buf, size, w, paste, strlen(paste));
            free(paste);
        } else if (ctrl && k == SDLK_A) {
            w->anchor = 0, w->cursor = len, w->anchored = true;
        } else if (ctrl && (k == SDLK_C || k == SDLK_X)) {
            if (has) {
                gs_clipboard_set(piece(ui, buf, lo, hi));
                if (k == SDLK_X) before_edit(ui, h, w, buf, EDIT_ONE, NULL), changed |= put(buf, size, w, "", 0);
            }
        } else if (k == SDLK_BACKSPACE || k == SDLK_DELETE) {
            if (!has) {
                // A character, or with Ctrl or Alt a word (Alt+Backspace as macOS and terminals have it).
                int back = k == SDLK_BACKSPACE, at = w->cursor, word = ctrl || (mods & SDL_KMOD_ALT);
                int to = back ? (word ? word_prev(buf, at) : gs_utf8_grapheme_prev(buf, at)) : (word ? word_next(buf, len, at) : gs_utf8_grapheme_next(buf, at));
                if (to != at) before_edit(ui, h, w, buf, EDIT_DELETE, NULL);
                w->anchor = to, w->anchored = true;
            } else before_edit(ui, h, w, buf, EDIT_ONE, NULL);
            changed |= put(buf, size, w, "", 0);
        } else if (k == SDLK_LEFT || k == SDLK_RIGHT) {
            bool left = k == SDLK_LEFT;
            if (has && !shift) select_to(w, left ? lo : hi, false);
            else select_to(w, left ? (ctrl ? word_prev(buf, w->cursor) : gs_utf8_grapheme_prev(buf, w->cursor)) : (ctrl ? word_next(buf, len, w->cursor) : gs_utf8_grapheme_next(buf, w->cursor)), shift);
        } else if (k == SDLK_UP || k == SDLK_DOWN) {
            int line = wr ? line_at(wr, w->cursor) : 0, to = line + (k == SDLK_UP ? -1 : 1);
            gs_wrap_line from = edit_line(wr, line, buf), onto = edit_line(wr, SDL_clamp(to, 0, wr->count - 1), buf);
            if (!w->want) w->want_x = caret_x(ui, buf, &from, w->cursor, inner.x, inner.w), w->want = true;
            if (to < 0) select_to(w, 0, shift);
            else if (to >= wr->count) select_to(w, len, shift);
            else select_to(w, offset_at(ui, buf, &onto, w->want_x, inner.x, inner.w), shift);
            vertical = true;
        } else if (k == SDLK_HOME || k == SDLK_END) {
            bool home = k == SDLK_HOME;
            if (ctrl) select_to(w, home ? 0 : len, shift);
            else select_to(w, home ? wr->lines[line_at(wr, w->cursor)].start : edit_line(wr, line_at(wr, w->cursor), buf).end, shift);
        } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && (shift || enter_breaks)) {
            before_edit(ui, h, w, buf, has ? EDIT_ONE : EDIT_TYPE, "\n"), changed |= put(buf, size, w, "\n", 1);  // (a plain Enter is the app's)
        } else if (!ctrl && !(mods & SDL_KMOD_ALT) && k >= 32 && k < 127) {
            // A printable key arrives as typed text too: it is the field's, not a shortcut's.
        } else {
            continue;
        }
        if (!vertical) w->want = false;
        ui->taken[i] = true, ui->caret_since = ui->now, *moved = true;
        if (!ui->in.own[i] && k != SDLK_BACKSPACE && k != SDLK_DELETE && k != SDLK_RETURN && k != SDLK_KP_ENTER && !(k >= 32 && k < 127 && !ctrl)) ui->cursor_moved = true;
    }
    if (ui->in.text[done]) changed |= area_put(ui, h, w, buf, size, ui->in.text + done, strlen(ui->in.text + done)), *moved = true;
    after_edits(h, w, buf);
    return changed;
}

bool gs_ui_textarea(gs_ui *ui, gs_rect r, const char *id, char *buf, size_t size, const char *placeholder) {
    return gs_ui_textarea_flags(ui, r, id, buf, size, placeholder, 0);
}

bool gs_ui_textarea_flags(gs_ui *ui, gs_rect r, const char *id, char *buf, size_t size, const char *placeholder, int flags) {
    uint32_t h = hash(id);
    widget *w = state(ui, h);
    float px = ui->style.text_px, lh = gs_ui_line_height(ui, px);
    gs_rect inner = { r.x + AREA_PAD_X, r.y + AREA_PAD_Y, fmaxf(1, r.w - 2 * AREA_PAD_X), fmaxf(1, r.h - 2 * AREA_PAD_Y) };
    bool moved = false;
    w->cursor = SDL_clamp(w->cursor, 0, (int)strlen(buf)), w->anchor = SDL_clamp(w->anchor, 0, (int)strlen(buf));
    if (gs_ui_hovered(ui, r)) ui->cursor_want = 2;
    if (pressed(ui, r)) {  // a press puts the cursor under the pointer and starts a drag selection
        if (ui->focus != h) gs_ui_focus(ui, id);
        ui->drag = h;
        w->anchor = w->cursor, w->anchored = true;
        moved = true;
    }
    if (ui->focus == h && ui->in.pressed && !gs_rect_contains(r, ui->in.x, ui->in.y)) gs_ui_focus(ui, NULL);  // a click elsewhere leaves it
    if (ui->drag == h && (ui->in.down || ui->in.pressed)) {
        const gs_wrap *wr = wrap_of(ui, buf, px, inner.w);
        if (wr) {
            int line = SDL_clamp((int)floorf((ui->in.y - inner.y + w->scroll) / lh), 0, wr->count - 1);
            gs_wrap_line under = edit_line(wr, line, buf);
            int at = offset_at(ui, buf, &under, ui->in.x, inner.x, inner.w);
            int below = at > under.start && caret_x(ui, buf, &under, at, inner.x, inner.w) > ui->in.x ? gs_utf8_grapheme_prev(buf, at) : at;  // (the character under the pointer)
            pointer_select(ui, w, buf, at, below, ui->in.pressed, ui->in.pressed && (SDL_GetModState() & SDL_KMOD_SHIFT), false);
            w->want = false, ui->caret_since = ui->now;
        }
    }
    bool focused = stop_at(ui, h, r), changed = false;
    if (focused) {
        if (!SDL_TextInputActive(ui->win)) SDL_StartTextInput(ui->win);
        ui->text_focus = h;
        ui->cursor_moved = false;
        bool behind = keyboard_behind(ui, h, w, buf);
        changed = area_edit(ui, w, buf, size, inner, &moved, flags & GS_UI_ENTER_BREAKS);
        keyboard_follows(ui, h, w, buf, false, pressed(ui, r) || behind || ui->cursor_moved);
    }

    const gs_wrap *wr = wrap_of(ui, buf, px, inner.w);
    int lines = wr ? wr->count : 1;
    float max_scroll = fmaxf(0, lines * lh - inner.h);
    if (gs_ui_hovered(ui, r) && (ui->in.wheel || ui->in.pan)) wheel_scroll(ui, r, &w->scroll, max_scroll, lh * 3);
    int cline = wr ? line_at(wr, w->cursor) : 0;
    if (moved && focused) {  // keep the cursor's line in view
        if (cline * lh < w->scroll) w->scroll = cline * lh;
        if ((cline + 1) * lh > w->scroll + inner.h) w->scroll = (cline + 1) * lh - inner.h;
    }
    w->scroll = fminf(max_scroll, fmaxf(0, w->scroll));

    gs_ui_round(ui, r, ui->style.radius, ui->style.raised);
    gs_ui_outline(ui, r, ui->style.radius, 1, focused ? ui->style.accent : gs_ui_hovered(ui, r) ? ui->style.muted : ui->style.border);
    clip_state outer = clip_push(ui, r);
    if (!buf[0] && !ui->composition[0] && placeholder) gs_ui_text(ui, (gs_rect){ inner.x, inner.y, inner.w, lh }, placeholder, px, ui->style.muted, -1);
    int lo = SDL_min(w->anchor, w->cursor), hi = SDL_max(w->anchor, w->cursor);
    bool has = w->anchored && lo != hi;
    for (int i = wr ? (int)(w->scroll / lh) : 0; wr && i < wr->count && inner.y + i * lh - w->scroll < r.y + r.h; i++) {
        const gs_wrap_line *ln = &wr->lines[i];
        gs_wrap_line el = edit_line(wr, i, buf);
        float top = inner.y + i * lh - w->scroll;
        if (has && hi > ln->start && (lo <= el.end || (i + 1 < wr->count && lo < wr->lines[i + 1].start))) {  // the selected part of the line
            int from = SDL_max(lo, ln->start), to = SDL_min(hi, el.end);
            float x0 = caret_x(ui, buf, &el, from, inner.x, inner.w), x1 = caret_x(ui, buf, &el, to, inner.x, inner.w);
            if (hi > el.end) x1 += 4;  // (the line end it runs past)
            gs_rect fill_at = { fminf(x0, x1), top, fabsf(x1 - x0), lh };
            gs_ui_fill(ui, fill_at, ui->style.border);
            selection_drawn(ui, fill_at, true, h, lo, hi);
        }
        wrapped_line(ui, buf, ln, px, inner.x, inner.w, top, lh, ink(ui, ui->style.text));
    }
    if (focused && wr) {
        gs_wrap_line ln = edit_line(wr, cline, buf);
        float cx = caret_x(ui, buf, &ln, w->cursor, inner.x, inner.w), top = inner.y + cline * lh - w->scroll;
        if (ui->composition[0]) {  // what the input method is composing, underlined at the cursor
            float cw = gs_ui_text(ui, (gs_rect){ cx, top, 1e6f, lh }, ui->composition, px, ui->style.accent, -1);
            gs_ui_fill(ui, (gs_rect){ cx, top + lh - 3, cw, 1 }, ui->style.accent);
            cx += cw;
        }
        caret(ui, (gs_rect){ cx, top + 2, 1.5f, lh - 4 });
        text_input_area(ui, (gs_rect){ r.x, top, r.w, lh }, cx - r.x);
    }
    clip_pop(ui, outer);
    return changed;
}

bool gs_ui_textarea_selection(gs_ui *ui, const char *id, int *start, int *end) {
    const widget *w = state(ui, hash(id));
    bool has = w->anchored && w->anchor != w->cursor;
    if (start) *start = has ? SDL_min(w->anchor, w->cursor) : w->cursor;
    if (end) *end = has ? SDL_max(w->anchor, w->cursor) : w->cursor;
    return has;
}

void gs_ui_textarea_select(gs_ui *ui, const char *id, int start, int end) {
    widget *w = state(ui, hash(id));
    w->anchor = start, w->cursor = end, w->anchored = start != end, w->want = false;  // (held within the text when the area is next drawn)
}

void gs_ui_arrow(gs_ui *ui, gs_rect r, SDL_FColor c) {
    float s = ui->scale, w = fminf(r.w, 8), cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    c = ink(ui, c);
    SDL_Vertex v[3] = { { { (cx - w / 2) * s, (cy - w / 4) * s }, c, { 0 } }, { { (cx + w / 2) * s, (cy - w / 4) * s }, c, { 0 } },
                        { { cx * s, (cy + w / 4) * s }, c, { 0 } } };
    SDL_RenderGeometry(ui->r, NULL, v, 3, NULL, 0);
}

bool gs_ui_dropdown(gs_ui *ui, gs_rect r, const char *id, const char *const *items, int count, int *selected) {
    uint32_t h = hash(id);
    widget *w = state(ui, h);
    bool focused = stop_at(ui, h, r), hot = gs_ui_hovered(ui, r), changed = false;
    if (focused && ui->marked && count > 0) {  // the arrows change the choice, open or not; Space and Enter open and close the list
        int next = *selected;
        while (gs_ui_key(ui, SDLK_DOWN, 0)) next++;
        while (gs_ui_key(ui, SDLK_UP, 0)) next--;
        next = SDL_clamp(next, 0, count - 1);
        changed = next != *selected, *selected = next;
        if (gs_ui_key(ui, SDLK_SPACE, 0) || gs_ui_key(ui, SDLK_RETURN, 0) || gs_ui_key(ui, SDLK_KP_ENTER, 0)) w->open = !w->open;
    }
    if (ui->marked && !focused) w->open = false;  // Tab has moved on
    gs_ui_round(ui, r, ui->style.radius, hot || w->open ? ui->style.border : ui->style.raised);
    gs_rect label = gs_inset(r, 8);
    gs_ui_arrow(ui, gs_cut_right(&label, 12), ui->style.muted);
    gs_ui_text(ui, label, *selected >= 0 && *selected < count ? items[*selected] : "", ui->style.text_px, ui->style.text, -1);
    mark(ui, focused, r, ui->style.radius);
    if (gs_ui_clicked(ui, r)) w->open = !w->open;
    if (!w->open) return changed;
    float row = ui->style.row;
    gs_rect list = { r.x, r.y + r.h + 2, r.w, row * count };
    if (list.y + list.h > ui->area.y + ui->area.h) list.y = r.y - list.h - 2;  // above when there is no room below
    ui->in_float = true;
    gs_ui_round(ui, list, ui->style.radius, ui->style.panel);
    gs_ui_outline(ui, list, ui->style.radius, 1, ui->style.border);
    for (int i = 0; i < count; i++) {
        gs_rect item = { list.x, list.y + i * row, list.w, row };
        if (gs_ui_hovered(ui, item) || i == *selected) gs_ui_round(ui, gs_inset(item, 1), ui->style.radius, i == *selected ? ui->style.raised : ui->style.border);
        gs_ui_text(ui, gs_inset(item, 8), items[i], ui->style.text_px, ui->style.text, -1);
        if (gs_ui_clicked(ui, item)) changed = changed || *selected != i, *selected = i, w->open = false;
    }
    ui->in_float = false;
    ui->float_now = list, ui->float_now_on = true;
    if (w->open && ((ui->in.released && !gs_rect_contains(list, ui->in.x, ui->in.y) && !gs_rect_contains(r, ui->in.x, ui->in.y)) || gs_ui_key(ui, SDLK_ESCAPE, 0)))
        w->open = false;
    return changed;
}

void gs_ui_tooltip(gs_ui *ui, gs_rect r, const char *text) {
    if (!gs_ui_hovered(ui, r) || ui->in.down) return;
    uint32_t h = hash(text);
    if (ui->tip != h) ui->tip = h, ui->tip_since = ui->now;
    ui->tip_wanted = true, ui->tip_rect = r;
    SDL_strlcpy(ui->tip_text, text, sizeof ui->tip_text);
}

void gs_ui_menu_toggle(gs_ui *ui, const char *id) {
    widget *w = state(ui, hash(id));
    w->open = !w->open, w->opened = ui->frame, w->cursor = 0;
}

bool gs_ui_menu_begin(gs_ui *ui, const char *id, gs_rect anchor, float width) {
    widget *w = state(ui, hash(id));
    if (!w->open) return false;
    ui->menu = hash(id);
    // Up and Down move a highlight through its rows (w->cursor, from 1; the rows were counted last
    // frame into w->anchor), and Space or Enter chooses the highlighted one.
    int n = w->anchor;
    while (n && gs_ui_key(ui, SDLK_DOWN, 0)) w->cursor = w->cursor % n + 1;
    while (n && gs_ui_key(ui, SDLK_UP, 0)) w->cursor = w->cursor <= 1 ? n : w->cursor - 1;
    ui->menu_choose = w->cursor && w->opened != ui->frame && (gs_ui_key(ui, SDLK_SPACE, 0) || gs_ui_key(ui, SDLK_RETURN, 0) || gs_ui_key(ui, SDLK_KP_ENTER, 0));
    ui->menu_at = w->cursor, ui->menu_count = 0;
    ui->menu_rect = (gs_rect){ fminf(anchor.x, ui->area.x + ui->area.w - width - 4), anchor.y + anchor.h + 2, width, 0 };
    // Below what it hangs from, or above when it would not fit below and does above (its height is
    // its rows', as counted last frame; in its first frame gs_ui_menu_end moves it instead).
    ui->menu_above = anchor.y - 2;
    const float h = (float)n * ui->style.row;
    if (n && ui->menu_rect.y + h > ui->area.y + ui->area.h - 4 && ui->menu_above - h >= ui->area.y + 4) ui->menu_rect.y = ui->menu_above - h;
    ui->menu_y = ui->menu_rect.y;
    ui->in_float = true;
    // Its background goes first; its height is known once the items are in.
    ui->menu_background = ui->nfl;
    defer(ui, FL_ROUND, ui->menu_rect, ui->style.panel, NULL, 0, 0)->radius = ui->style.radius;
    return true;
}

bool gs_ui_menu_item(gs_ui *ui, const char *label, bool enabled) {
    gs_rect item = { ui->menu_rect.x, ui->menu_y, ui->menu_rect.w, ui->style.row };
    ui->menu_y += item.h;
    bool at = ++ui->menu_count == ui->menu_at;
    if (enabled && (at || gs_ui_hovered(ui, item))) gs_ui_round(ui, gs_inset(item, 1), ui->style.radius, ui->style.border);
    gs_ui_text(ui, gs_inset(item, 10), label, ui->style.text_px, enabled ? ui->style.text : ui->style.muted, -1);
    bool chosen = enabled && (gs_ui_clicked(ui, item) || (at && ui->menu_choose));
    if (chosen) state(ui, ui->menu)->open = false;
    return chosen;
}

void gs_ui_menu_end(gs_ui *ui) {
    ui->menu_rect.h = ui->menu_y - ui->menu_rect.y;
    if (ui->menu_background < ui->nfl) ui->fl[ui->menu_background].r.h = ui->menu_rect.h;
    widget *counted = state(ui, ui->menu);
    if (!counted->anchor && ui->menu_rect.y + ui->menu_rect.h > ui->area.y + ui->area.h - 4 && ui->menu_above - ui->menu_rect.h >= ui->area.y + 4) {
        // (its first frame, with its rows not yet counted: what it drew is moved above)
        const float up = ui->menu_rect.y - (ui->menu_above - ui->menu_rect.h);
        for (int i = ui->menu_background; i < ui->nfl; i++) ui->fl[i].r.y -= up;
        ui->menu_rect.y -= up;
    }
    gs_ui_outline(ui, ui->menu_rect, ui->style.radius, 1, ui->style.border);
    ui->in_float = false;
    ui->float_now = ui->menu_rect, ui->float_now_on = true;
    widget *w = state(ui, ui->menu);
    w->anchor = ui->menu_count;
    // A click elsewhere or Esc closes it; not the click that opened it, in this same frame.
    if (w->opened != ui->frame && ui->in.released && !gs_rect_contains(ui->menu_rect, ui->in.x, ui->in.y)) w->open = false;
    if (gs_ui_key(ui, SDLK_ESCAPE, 0)) w->open = false;
}

static void list_begin(gs_ui *ui, gs_rect area, bool focused, uint32_t id) {
    ui->list_id = id, ui->list_area = area, ui->list_marked = focused && ui->marked;
    ui->list_clip = clip_push(ui, area);
}

void gs_ui_list_keys_from(gs_ui *ui, const char *id) { ui->list_keys = hash(id); }

gs_ui_rows gs_ui_list(gs_ui *ui, gs_rect area, const char *id, int count, float row_h, int *selected) {
    uint32_t h = hash(id);
    widget *w = state(ui, h);
    gs_ui_rows rows = { 0 };
    float max_scroll = fmaxf(0, count * row_h - area.h);
    bool focused = stop_at(ui, h, area), searched = ui->list_keys && ui->focus == ui->list_keys;
    bool moved = ui->list_keys && *selected != w->cursor;  // (by the app since the last frame)
    ui->list_keys = 0;
    if (gs_ui_hovered(ui, area) && (ui->in.wheel || ui->in.pan)) wheel_scroll(ui, area, &w->scroll, max_scroll, row_h * 1.5f);
    if ((focused || searched) && count) {
        int page = (int)fmaxf(1, area.h / row_h - 1), sel = *selected;
        while (gs_ui_key(ui, SDLK_DOWN, 0)) sel++, moved = true;  // (every press since the last frame)
        while (gs_ui_key(ui, SDLK_UP, 0)) sel--, moved = true;
        while (gs_ui_key(ui, SDLK_PAGEDOWN, 0)) sel += page, moved = true;
        while (gs_ui_key(ui, SDLK_PAGEUP, 0)) sel -= page, moved = true;
        if (focused && gs_ui_key(ui, SDLK_HOME, 0)) sel = 0, moved = true;
        if (focused && gs_ui_key(ui, SDLK_END, 0)) sel = count - 1, moved = true;
        *selected = sel < 0 ? 0 : sel >= count ? count - 1 : sel;
        if (*selected >= 0 && (gs_ui_key(ui, SDLK_RETURN, 0) || gs_ui_key(ui, SDLK_KP_ENTER, 0))) rows.activated = true;
    }
    if (*selected >= count) *selected = count - 1;
    if (moved && *selected >= 0) {  // keep the selection in view
        float top = *selected * row_h, bottom = top + row_h;
        if (top < w->scroll) w->scroll = top;
        if (bottom > w->scroll + area.h) w->scroll = bottom - area.h;
    }
    w->scroll = fminf(max_scroll, fmaxf(0, w->scroll));
    if (gs_ui_clicked(ui, area)) {
        int i = (int)((ui->in.y - area.y + w->scroll) / row_h);
        if (i >= 0 && i < count) *selected = i, rows.activated = true;
        if (ui->focus != h) gs_ui_focus(ui, id);
    }
    w->cursor = *selected;
    rows.first = (int)(w->scroll / row_h);
    rows.end = SDL_min(count, (int)((w->scroll + area.h) / row_h) + 1);
    rows.y = area.y - w->scroll;
    list_begin(ui, area, focused, h);
    return rows;
}

void gs_ui_list_end(gs_ui *ui) {
    ui->list_id = 0;
    if (ui->list_marked) gs_ui_outline(ui, ui->list_area, ui->style.radius, 2, ui->style.focus);  // the focus mark, inside its edge
    clip_pop(ui, ui->list_clip);
}

gs_ui_rows gs_ui_flow(gs_ui *ui, gs_rect area, const char *id, int count, const float *heights) {
    widget *w = state(ui, hash(id));
    gs_ui_rows rows = { 0 };
    bool focused = stop_at(ui, hash(id), area);
    float total = 0;
    for (int i = 0; i < count; i++) total += heights[i];
    for (int i = 0; i < w->prepended && i < count; i++) w->scroll += heights[i];  // (the rows in front pushed the place down)
    w->prepended = 0;
    float max_scroll = fmaxf(0, total - area.h), page = area.h * 0.9f;
    if (!w->away) w->scroll = max_scroll;
    if (w->show) {  // a row asked for: its middle at the area's middle, as far as the ends allow
        float top = 0;
        int row = SDL_min(w->show, count) - 1;
        for (int i = 0; i < row; i++) top += heights[i];
        if (row >= 0) w->scroll = top + heights[row] / 2 - area.h / 2;
        w->show = 0;
    }
    bool over = gs_ui_hovered(ui, area);
    if (over && (ui->in.wheel || ui->in.pan)) wheel_scroll(ui, area, &w->scroll, max_scroll, ui->style.row * 1.5f);
    if (over || focused) {
        while (gs_ui_key(ui, SDLK_PAGEUP, 0)) w->scroll -= page;
        while (gs_ui_key(ui, SDLK_PAGEDOWN, 0)) w->scroll += page;
    }
    if (focused) {
        if (gs_ui_key(ui, SDLK_HOME, 0)) w->scroll = 0;
        if (gs_ui_key(ui, SDLK_END, 0)) w->scroll = max_scroll;
    }
    if (ui->selecting && ui->select_list == hash(id) && ui->in.down) {  // a selection dragged to an edge scrolls, the faster the further past it
        float edge = fminf(24, area.h / 4), d = 0, dt = (float)SDL_min(ui->now - ui->select_scrolled, 100) / 1000;
        if (ui->in.y < area.y + edge) d = ui->in.y - (area.y + edge);
        if (ui->in.y > area.y + area.h - edge) d = ui->in.y - (area.y + area.h - edge);
        if (d) w->scroll += SDL_clamp(d * 12, -3000, 3000) * dt, wake_within(ui, 16);
        ui->select_scrolled = ui->now;
    }
    w->scroll = fminf(max_scroll, fmaxf(0, w->scroll));
    w->away = w->scroll < max_scroll - 0.5f;  // scrolled off the end: new rows no longer carry it along
    float y = 0;
    while (rows.first < count && y + heights[rows.first] <= w->scroll) y += heights[rows.first++];
    rows.y = area.y + y - w->scroll + fmaxf(0, area.h - total);  // (rows fewer than fill the area sit at its bottom)
    rows.end = rows.first;
    for (float bottom = y; rows.end < count && bottom < w->scroll + area.h; bottom += heights[rows.end++]) {}
    rows.above = w->scroll, rows.below = max_scroll - w->scroll;
    list_begin(ui, area, focused, hash(id));
    return rows;
}

void gs_ui_flow_prepended(gs_ui *ui, const char *id, int n) { state(ui, hash(id))->prepended = n; }
void gs_ui_flow_show(gs_ui *ui, const char *id, int row) { state(ui, hash(id))->show = SDL_max(0, row) + 1; }



// ---- An image view ----

bool gs_ui_image_view(gs_ui *ui, gs_rect r, const char *id, SDL_Texture *t) {
    uint32_t h = hash(id);
    widget *w = state(ui, h);
    bool focused = stop_at(ui, h, r);
    float tw, th, s = ui->scale;
    if (!t || !SDL_GetTextureSize(t, &tw, &th) || tw <= 0 || th <= 0 || r.w <= 0 || r.h <= 0) return false;
    // Zoom is screen pixels to an image pixel: 1 shows the image at its own size. Fitted, it is as
    // large as the area lets it be, and no larger than its own size.
    float fit = fminf(1, fminf(r.w * s / tw, r.h * s / th)), most = fmaxf(8, fit);
    if (!w->zoom) w->zoom = fit, w->fitted = true, w->cx = tw / 2, w->cy = th / 2;
    float before = w->zoom, px = (ui->in.x - (r.x + r.w / 2)) * s, py = (ui->in.y - (r.y + r.h / 2)) * s;  // the pointer, in screen pixels from the centre
    bool over = gs_ui_hovered(ui, r);
    if (over && ui->in.wheel) w->zoom *= powf(1.2f, ui->in.wheel), ui->in.wheel = 0;
    // (pinched, about the fingers, as the touch screen's pointer is where the first went down; and the
    // fingers lifted then are not a click)
    if (over && ui->in.pinch) w->zoom *= expf(ui->in.pinch), ui->in.pinch = 0, w->strayed = true;
    bool press = pressed(ui, r);
    if (press) {
        ui->drag = h, w->strayed = false;
        // A second press soon after the first, in the same place: between fitted and the image's own size.
        if (ui->press_before && ui->press_at - ui->press_before < 400 && fabsf(ui->press_x - ui->before_x) < 4 && fabsf(ui->press_y - ui->before_y) < 4)
            w->zoom = w->zoom > fit * 1.01f ? fit : 1, ui->press_at = 0, w->strayed = true;
        w->want_x = ui->in.x, w->grab = ui->in.y;  // (where the drag last was)
    }
    if (focused) {  // + and - zoom about the centre, 0 fits, 1 is its own size, and the arrows move it
        bool keyed = false;
        while (gs_ui_key(ui, SDLK_EQUALS, 0) || gs_ui_key(ui, SDLK_PLUS, 0) || gs_ui_key(ui, SDLK_KP_PLUS, 0)) w->zoom *= 1.2f, keyed = true;
        while (gs_ui_key(ui, SDLK_MINUS, 0) || gs_ui_key(ui, SDLK_KP_MINUS, 0)) w->zoom /= 1.2f, keyed = true;
        if (gs_ui_key(ui, SDLK_0, 0)) w->zoom = fit, keyed = true;
        if (gs_ui_key(ui, SDLK_1, 0)) w->zoom = 1, keyed = true;
        float step = 60 * s / w->zoom;
        while (gs_ui_key(ui, SDLK_LEFT, 0)) w->cx -= step;
        while (gs_ui_key(ui, SDLK_RIGHT, 0)) w->cx += step;
        while (gs_ui_key(ui, SDLK_UP, 0)) w->cy -= step;
        while (gs_ui_key(ui, SDLK_DOWN, 0)) w->cy += step;
        if (keyed) px = py = 0;
    }
    if (w->fitted && w->zoom == before) w->zoom = fit;  // (the area changed size)
    w->zoom = SDL_clamp(w->zoom, fit, most);
    if (w->zoom != before) {  // the image's point under the pointer stays under it
        w->cx += px / before - px / w->zoom, w->cy += py / before - py / w->zoom;
        w->fitted = w->zoom <= fit * 1.001f;
    }
    if (ui->drag == h && (ui->in.down || ui->in.released) && (fabsf(ui->in.x - ui->press_x) >= 4 || fabsf(ui->in.y - ui->press_y) >= 4)) w->strayed = true;  // (a drag, not a click)
    if (ui->drag == h && ui->in.down) {
        w->cx -= (ui->in.x - w->want_x) * s / w->zoom, w->cy -= (ui->in.y - w->grab) * s / w->zoom;
        w->want_x = ui->in.x, w->grab = ui->in.y;
    }
    // A finger dragged on a touch screen, which moves the page's scroll elsewhere, moves the picture,
    // both ways, and is no click; it does not fling on.
    if (over && (ui->in.pan || ui->in.pan_x)) {
        w->cx -= ui->in.pan_x * s / w->zoom, w->cy -= ui->in.pan * s / w->zoom;
        ui->in.pan = ui->in.pan_x = 0, ui->touch.fling = 0, w->strayed = true;
    }
    // Held so that the image fills the area where it is larger than it, and is centred where it is smaller.
    float half_w = r.w * s / w->zoom / 2, half_h = r.h * s / w->zoom / 2;
    w->cx = half_w >= tw / 2 ? tw / 2 : SDL_clamp(w->cx, half_w, tw - half_w);
    w->cy = half_h >= th / 2 ? th / 2 : SDL_clamp(w->cy, half_h, th - half_h);
    if (over && w->zoom > fit * 1.001f) ui->cursor_want = 3;
    clip_state outer = clip_push(ui, r);
    SDL_FRect dst = { (r.x + r.w / 2) * s - w->cx * w->zoom, (r.y + r.h / 2) * s - w->cy * w->zoom, tw * w->zoom, th * w->zoom };
    float alpha = 1, fade = ui->opacity * (ui->dim ? DIM : 1);
    SDL_GetTextureAlphaModFloat(t, &alpha);
    if (fade < 1) SDL_SetTextureAlphaModFloat(t, alpha * fade);
    SDL_RenderTexture(ui->r, t, NULL, &dst);
    if (fade < 1) SDL_SetTextureAlphaModFloat(t, alpha);
    clip_pop(ui, outer);
    if (focused && ui->marked) gs_ui_outline(ui, r, ui->style.radius, 2, ui->style.focus);
    // A click beside the picture as it is drawn: pressed and let go there, not moved between.
    gs_rect picture = { dst.x / s, dst.y / s, dst.w / s, dst.h / s };
    if (press) w->margin = !gs_rect_contains(picture, ui->in.x, ui->in.y);
    return ui->in.released && w->margin && !w->strayed && gs_ui_clicked(ui, r) && !gs_rect_contains(picture, ui->in.x, ui->in.y);
}

float gs_ui_image_zoom(gs_ui *ui, const char *id) { return state(ui, hash(id))->zoom; }

// ---- A hotkey field ----

// Electron's name for a key, or NULL for one that cannot be part of a hotkey.
static const char *accelerator_key(SDL_Scancode sc, char *buf, size_t size) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return snprintf(buf, size, "%c", 'A' + (int)(sc - SDL_SCANCODE_A)), buf;
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return snprintf(buf, size, "%c", '1' + (int)(sc - SDL_SCANCODE_1)), buf;
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return snprintf(buf, size, "num%c", '1' + (int)(sc - SDL_SCANCODE_KP_1)), buf;
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return snprintf(buf, size, "F%d", 1 + (int)(sc - SDL_SCANCODE_F1)), buf;
    if (sc >= SDL_SCANCODE_F13 && sc <= SDL_SCANCODE_F24) return snprintf(buf, size, "F%d", 13 + (int)(sc - SDL_SCANCODE_F13)), buf;
    switch (sc) {
    case SDL_SCANCODE_0: return "0";
    case SDL_SCANCODE_KP_0: return "num0";
    case SDL_SCANCODE_SPACE: return "Space";
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return "Enter";
    case SDL_SCANCODE_TAB: return "Tab";
    case SDL_SCANCODE_KP_PERIOD: return "numdec";
    case SDL_SCANCODE_KP_PLUS: return "numadd";
    case SDL_SCANCODE_KP_MINUS: return "numsub";
    case SDL_SCANCODE_KP_MULTIPLY: return "nummult";
    case SDL_SCANCODE_KP_DIVIDE: return "numdiv";
    case SDL_SCANCODE_SEMICOLON: return ";";
    case SDL_SCANCODE_APOSTROPHE: return "'";
    case SDL_SCANCODE_COMMA: return ",";
    case SDL_SCANCODE_PERIOD: return ".";
    case SDL_SCANCODE_SLASH: return "/";
    case SDL_SCANCODE_BACKSLASH: return "\\";
    case SDL_SCANCODE_LEFTBRACKET: return "[";
    case SDL_SCANCODE_RIGHTBRACKET: return "]";
    case SDL_SCANCODE_GRAVE: return "`";
    case SDL_SCANCODE_MINUS: return "-";
    case SDL_SCANCODE_EQUALS: return "=";
    case SDL_SCANCODE_UP: return "Up";
    case SDL_SCANCODE_DOWN: return "Down";
    case SDL_SCANCODE_LEFT: return "Left";
    case SDL_SCANCODE_RIGHT: return "Right";
    case SDL_SCANCODE_HOME: return "Home";
    case SDL_SCANCODE_END: return "End";
    case SDL_SCANCODE_PAGEUP: return "PageUp";
    case SDL_SCANCODE_PAGEDOWN: return "PageDown";
    case SDL_SCANCODE_INSERT: return "Insert";
    case SDL_SCANCODE_DELETE: return "Delete";
    case SDL_SCANCODE_BACKSPACE: return "Backspace";
    default: return NULL;
    }
}

bool gs_ui_accelerator(SDL_Scancode key, SDL_Keymod mods, char *out, size_t size) {
    char buf[16];
    const char *name = accelerator_key(key, buf, sizeof buf);
    bool ctrl = mods & SDL_KMOD_CTRL, gui = mods & SDL_KMOD_GUI, alt = mods & SDL_KMOD_ALT, shift = mods & SDL_KMOD_SHIFT;
    if (!name || !(ctrl || gui || alt || shift)) return false;
#ifdef __APPLE__
    const char *ctrl_name = "Control+", *gui_name = "Command+";
#else
    const char *ctrl_name = "CommandOrControl+", *gui_name = "Super+";
#endif
    snprintf(out, size, "%s%s%s%s%s", ctrl ? ctrl_name : "", gui ? gui_name : "", alt ? "Alt+" : "", shift ? "Shift+" : "", name);
    return true;
}

bool gs_ui_capturing(const gs_ui *ui) { return ui->capture != 0; }

bool gs_ui_hotkey(gs_ui *ui, gs_rect r, const char *id, const char *shown, const char *placeholder, char *out, size_t size) {
    uint32_t h = hash(id);
    bool focused = stop_at(ui, h, r), got = false;
    if (ui->capture == h && (ui->focus != h || inert(ui) || (ui->in.pressed && !gs_rect_contains(r, ui->in.x, ui->in.y)))) ui->capture = 0;  // the keyboard has gone elsewhere, or a click has
    if (ui->capture == h && ui->captured[0]) SDL_strlcpy(out, ui->captured, size), got = true, ui->capture = 0;
    else if (ui->capture != h && (gs_ui_clicked(ui, r) || act(ui, focused))) set_focus(ui, h), ui->capture = h, focused = true;
    bool waiting = ui->capture == h;
    if (waiting) ui->capture_drawn = true;
    const char *text = waiting ? "Press keys\xE2\x80\xA6" : got ? out : shown && *shown ? shown : placeholder ? placeholder : "";
    bool set = waiting || got || (shown && *shown);
    gs_ui_round(ui, r, ui->style.radius, ui->style.raised);
    gs_ui_outline(ui, r, ui->style.radius, 1, waiting ? ui->style.accent : gs_ui_hovered(ui, r) ? ui->style.muted : ui->style.border);
    gs_ui_text(ui, (gs_rect){ r.x + 10, r.y, fmaxf(0, r.w - 20), r.h }, text, ui->style.text_px, waiting ? ui->style.accent : set ? ui->style.text : ui->style.muted, -1);
    if (!waiting) mark(ui, focused, r, ui->style.radius);
    return got;
}

// ---- A page ----

#define PAGE_BAR 10  // the width of the strip at a page's right edge that takes the pointer for its scroll thumb
#define THUMB_HOLD_MS 800  // on a touch screen, how long the thumb stays after the page stops moving...
#define THUMB_FADE_MS 300  // ...and how long it then takes to fade

static gs_rect page_thumb(const widget *w) {
    gs_rect v = w->view;
    float h = fmaxf(28, v.h * v.h / w->extent), max = w->extent - v.h;
    return (gs_rect){ v.x + v.w - 7, v.y + (v.h - h) * (max > 0 ? w->scroll / max : 0), 4, h };
}

gs_rect gs_ui_page_begin(gs_ui *ui, gs_rect area, const char *id) {
    uint32_t h = hash(id);
    widget *w = state(ui, h);
    w->view = area;
    float max = fmaxf(0, w->extent - area.h);
    if (max > 0) {  // the thumb, dragged
        gs_rect thumb = page_thumb(w), bar = { area.x + area.w - PAGE_BAR, area.y, PAGE_BAR, area.h };
        if (pressed(ui, bar)) ui->drag = h, w->grab = gs_rect_contains((gs_rect){ bar.x, thumb.y, bar.w, thumb.h }, ui->in.x, ui->in.y) ? ui->in.y - thumb.y : thumb.h / 2;
        if (ui->drag == h && area.h > thumb.h) w->scroll = (ui->in.y - w->grab - area.y) / (area.h - thumb.h) * max, w->eased = false;
    }
    if (w->eased) {  // gliding to where gs_ui_page_scroll_to sent it
        float to = SDL_clamp(w->to, 0, max), d = to - w->scroll;
        if (fabsf(d) < 0.5f) w->scroll = to, w->eased = false;
        else w->scroll += d * (1 - expf(-(float)(ui->now - w->since) / 70)), wake_within(ui, 16);
        w->since = ui->now;
    }
    // A selection dragged past its top or bottom edge, a handle's too, scrolls it, the faster the further past.
    if (ui->selecting && ui->select_page == h && ui->in.down && max > 0) {
        float edge = fminf(24, area.h / 4), d = 0, dt = (float)SDL_min(ui->now - ui->select_scrolled, 100) / 1000;
        if (ui->in.y < area.y + edge) d = ui->in.y - (area.y + edge);
        if (ui->in.y > area.y + area.h - edge) d = ui->in.y - (area.y + area.h - edge);
        if (d) w->scroll += SDL_clamp(d * 12, -3000, 3000) * dt, w->eased = false, wake_within(ui, 16);
        ui->select_scrolled = ui->now;
    }
    w->scroll = SDL_clamp(w->scroll, 0, max);
    ui->page = h;
    ui->page_clip = clip_push(ui, area);
    return (gs_rect){ area.x, area.y - floorf(w->scroll), area.w, 1e6f };
}

void gs_ui_page_end(gs_ui *ui, float bottom) {
    widget *w = state(ui, ui->page);
    gs_rect area = w->view;
    float extent = fmaxf(0, bottom - (area.y - floorf(w->scroll))), before = w->scroll;
    if (fabsf(extent - w->extent) > 0.5f) w->extent = extent, wake_within(ui, 0);  // (the next frame knows how far it scrolls)
    float max = fmaxf(0, w->extent - area.h);
    // What its content left of the wheel and the keys is the page's, from the next frame on.
    if (gs_ui_hovered(ui, area)) {
        if (ui->in.pan) ui->touch.flung = area;  // (what a fling scrolls)
        if (ui->in.wheel || ui->in.pan) w->scroll -= ui->in.wheel * 48 + ui->in.pan, ui->in.wheel = ui->in.pan = 0, w->eased = false;
        while (gs_ui_key(ui, SDLK_PAGEDOWN, 0)) w->scroll += area.h * 0.9f, w->eased = false;
        while (gs_ui_key(ui, SDLK_PAGEUP, 0)) w->scroll -= area.h * 0.9f, w->eased = false;
    }
    w->scroll = SDL_clamp(w->scroll, 0, max);
    if (w->scroll != before) wake_within(ui, 0);
    if (max > 0) {
        gs_rect thumb = page_thumb(w), bar = { area.x + area.w - PAGE_BAR, area.y, PAGE_BAR, area.h };
        SDL_FColor c = ui->drag == ui->page || gs_ui_hovered(ui, bar) ? ui->style.text : ui->style.muted;
        c.a *= 0.5f;
        if (w->scroll != w->shown_scroll || ui->drag == ui->page) w->moved_at = ui->now, w->shown_scroll = w->scroll;
        if (ui->touching) {  // as on a phone: shown while the page moves and a moment after, then faded
            uint64_t still = ui->now - w->moved_at;
            c.a *= still < THUMB_HOLD_MS ? 1 : still < THUMB_HOLD_MS + THUMB_FADE_MS ? 1 - (float)(still - THUMB_HOLD_MS) / THUMB_FADE_MS : 0;
            if (c.a > 0) wake_within(ui, still < THUMB_HOLD_MS ? (int)(THUMB_HOLD_MS - still) : 16);
        }
        if (c.a > 0) gs_ui_round(ui, thumb, 2, c);
    }
    clip_pop(ui, ui->page_clip);
    ui->page = 0;
}

float gs_ui_page_scroll(gs_ui *ui, const char *id) { return state(ui, hash(id))->scroll; }

void gs_ui_page_scroll_to(gs_ui *ui, const char *id, float y, bool glide) {
    widget *w = state(ui, hash(id));
    if (glide) w->to = y, w->eased = true, w->since = ui->now;
    else w->scroll = y, w->eased = false;
    wake_within(ui, 0);
}

// ---- A modal ----

gs_rect gs_ui_modal_begin(gs_ui *ui, float width, float height) {
    bool first = !ui->modal_last;
    gs_ui_clip(ui, NULL);
    ui->opacity = 1, ui->dim = false, ui->page = 0;
    ui->in_modal = ui->modal_now = true;
    ui->disabled = first;  // the click or key that opened it is not an answer to it
    if (first) ui->modal_focus = ui->focus, set_focus(ui, 0), wake_within(ui, 0);
    fill_now(ui, ui->window, (SDL_FColor){ 0, 0, 0, 0.55f });
    width = fminf(width, ui->area.w - 32), height = fminf(height, ui->area.h - 32);
    gs_rect box = { ui->area.x + (ui->area.w - width) / 2, ui->area.y + (ui->area.h - height) / 2, width, height };
    gs_ui_round(ui, box, ui->style.radius * 2, ui->style.panel);
    gs_ui_outline(ui, box, ui->style.radius * 2, 1, ui->style.border);
    return box;
}

void gs_ui_modal_end(gs_ui *ui) { ui->in_modal = ui->disabled = false; }

int gs_ui_confirm(gs_ui *ui, const char *question, const char *yes, const char *no, bool danger) {
    float size = ui->style.text_px, pad = 20, row_h = ui->style.row;
    float width = fminf(420, ui->area.w - 32), text_h = gs_ui_text_height(ui, question, size, width - 2 * pad);
    uint32_t yes_id = hash(GS_UI_CONFIRM_YES), no_id = hash(GS_UI_CONFIRM_NO);
    bool first = !ui->modal_last;
    gs_rect box = gs_ui_modal_begin(ui, width, text_h + row_h + 3 * pad);
    if (first) set_focus(ui, no_id), ui->marked = true;  // Enter on a question just asked declines it
    gs_ui_text_wrapped(ui, (gs_rect){ box.x + pad, box.y + pad, box.w - 2 * pad, text_h }, question, size, ui->style.text);
    gs_rect row = { box.x + pad, box.y + box.h - pad - row_h, box.w - 2 * pad, row_h };
    int answer = 0;
    if (button(ui, gs_cut_right(&row, gs_ui_text_width(ui, yes, size) + 28), yes_id, yes, danger ? &ui->style.warning : &ui->style.accent)) answer = 1;
    gs_cut_right(&row, 10);
    if (button(ui, gs_cut_right(&row, gs_ui_text_width(ui, no, size) + 28), no_id, no, NULL)) answer = -1;
    // The question has the keyboard whether or not the mark shows: Enter or Space answers with the
    // button that has the focus, and Esc declines.
    if (!first && !answer && (gs_ui_key(ui, SDLK_RETURN, 0) || gs_ui_key(ui, SDLK_KP_ENTER, 0) || gs_ui_key(ui, SDLK_SPACE, 0))) answer = ui->focus == yes_id ? 1 : -1;
    if (!first && gs_ui_key(ui, SDLK_ESCAPE, 0)) answer = -1;
    gs_ui_modal_end(ui);
    if (answer) ui->modal_now = false, wake_within(ui, 0);  // answered: the window is live again in the next frame
    return answer;
}

void gs_ui_end(gs_ui *ui) {
#ifdef __ANDROID__
    // After a long press, and while one is dragged: a handle under each end of the selection, as
    // Android draws them, a teardrop pointing up at it.
    ui->handles_shown = false;
    if ((ui->long_pressed || ui->handle) && ui->selected_any) {
        SDL_memcpy(ui->ends, ui->ends_now, sizeof ui->ends);
        const float radius = 11;
        for (int k = 0; k < 2; k++) {
            gs_rect r = ui->ends[k].r, c = ui->ends[k].clip;
            float x = k ? r.x + r.w : r.x, y = r.y + r.h;
            ui->handle_at[k] = (gs_rect){ k ? x : x - 2 * radius, y, 2 * radius, 2 * radius };
            // (an end scrolled out of its page's view: no handle, which would show over what is beside the page)
            if (y < c.y || y > c.y + c.h) { ui->handle_at[k] = (gs_rect){ -1e9f, -1e9f, 0, 0 }; continue; }
            fl_item *f = defer(ui, FL_ROUND, ui->handle_at[k], ui->style.accent, NULL, 0, 0);
            f->radius = radius;
            defer(ui, FL_FILL, (gs_rect){ k ? x : x - radius, y, radius, radius }, ui->style.accent, NULL, 0, 0);  // (the corner that points)
        }
        ui->handles_shown = true;
    }
    // While one is dragged, Android's magnifier shows the text under the finger.
    float units = window_units(ui);
    if (ui->handle && ui->in.down) gs_android_magnify(true, ui->in.x * units, ui->in.y * units), ui->magnifying = true;
    else if (ui->magnifying) gs_android_magnify(false, 0, 0), ui->magnifying = false;
    // After a long press: the floating toolbar over what it selected (or with Paste, over a field's
    // caret), following it as it scrolls, until the next touch or a choice from it.
    if (gs_android_toolbar_closed()) ui->long_pressed = ui->toolbar_shown = false;
    bool field_caret = ui->caret_any && ui->text_focus && ui->text_focus == ui->focus;
    if (ui->long_pressed && (ui->selected_any || field_caret)) {
        gs_rect at = ui->selected_any ? ui->selected_at : ui->caret_at;
        float u = window_units(ui);
        if (!ui->toolbar_shown || fabsf(at.x - ui->toolbar_at.x) + fabsf(at.y - ui->toolbar_at.y) + fabsf(at.w - ui->toolbar_at.w) + fabsf(at.h - ui->toolbar_at.h) > 1)
            gs_android_toolbar_show(SDL_GetWindowID(ui->win), (int)(at.x * u), (int)(at.y * u), (int)(at.w * u), (int)(at.h * u), ui->selected_any ? ui->selected_editable : true, ui->selected_any),
                ui->toolbar_at = at, ui->toolbar_shown = true;
    } else if (ui->toolbar_shown) {
        gs_android_toolbar_hide(), ui->toolbar_shown = false;
    }
#endif
    if (SDL_TextInputActive(ui->win) && (!ui->text_focus || ui->text_focus != ui->focus)) SDL_StopTextInput(ui->win), ui->keyboard_at = 0;
    ui->text_focus = 0;
    if (ui->selecting && !ui->anchor_seen) ui->anchor_top = ui->anchor_top < ui->in.y ? -1e9f : 1e9f;  // (it went off the way the pointer is not)
    ui->anchor_seen = false;
    if (ui->placed_at) {  // the window's place is saved once it has rested half a second after moving
        uint64_t rest = SDL_GetTicks() - ui->placed_at;
        if (rest >= PLACE_REST_MS) gs_window_state_save(ui->place, &ui->placed), ui->placed_at = 0;
        else wake_within(ui, (int)(PLACE_REST_MS - rest));
    }
    if (!ui->in.down) ui->selecting = 0;
    if (ui->tip_wanted) {
        uint64_t rest = ui->now - ui->tip_since;
        if (rest >= TOOLTIP_MS) {
            // One line, or wrapped at TOOLTIP_W; below what it describes, or above when there is no room.
            float size = ui->style.small_px, lh = gs_ui_line_height(ui, size), one = gs_ui_text_width(ui, ui->tip_text, size);
            const gs_wrap *wrap = one > TOOLTIP_W ? wrap_of(ui, ui->tip_text, size, TOOLTIP_W) : NULL;
            int lines = wrap ? wrap->count : 1;
            float w = (wrap ? TOOLTIP_W : one) + 16, h = lines * lh + 8;
            gs_rect r = { fmaxf(ui->area.x + 4, fminf(ui->tip_rect.x, ui->area.x + ui->area.w - w - 4)), ui->tip_rect.y + ui->tip_rect.h + 4, w, h };
            if (r.y + r.h > ui->area.y + ui->area.h - 4) r.y = ui->tip_rect.y - r.h - 4;
            fl_item *f = defer(ui, FL_ROUND, r, ui->style.raised, NULL, 0, 0);
            f->radius = ui->style.radius;
            f = defer(ui, FL_OUTLINE, r, ui->style.border, NULL, 0, 0);
            f->radius = ui->style.radius, f->width = 1;
            for (int i = 0; i < lines; i++) {
                const char *line = wrap ? piece(ui, ui->tip_text, wrap->lines[i].start, wrap->lines[i].end) : ui->tip_text;
                defer(ui, FL_TEXT, (gs_rect){ r.x + 8, r.y + 4 + i * lh, w - 16, lh }, ui->style.text, line, size, -1);
            }
        } else if (ui->wait_ms < 0 || (int)(TOOLTIP_MS - rest) < ui->wait_ms) {
            ui->wait_ms = (int)(TOOLTIP_MS - rest);
        }
    } else {
        ui->tip = 0;
    }
    gs_ui_clip(ui, NULL);
    for (int i = 0; i < ui->nfl; i++) {
        fl_item *f = &ui->fl[i];
        if (f->kind == FL_FILL) fill_now(ui, f->r, f->c);
        else if (f->kind == FL_FRAME) frame_now(ui, f->r, f->c);
        else if (f->kind == FL_ROUND) round_now(ui, f->r, f->radius, f->c);
        else if (f->kind == FL_OUTLINE) outline_now(ui, f->r, f->radius, f->width, f->c);
        else ui->fonts = f->fonts, text_now(ui, f->r, f->text, f->px, f->c, f->align);
    }
    if (gs_glyphs_waiting(ui->glyphs)) ui->wait_ms = 0;  // a glyph is missing from this frame: the next one has it
    if (ui->modal_last && !ui->modal_now) ui->wait_ms = 0;   // a modal has gone: the next frame takes input again
    if (ui->focus_moved) ui->wait_ms = 0, ui->focus_moved = false;  // a control given the keyboard takes it when it is next drawn: text input starts then, before the first key
    if (ui->had_input) ui->wait_ms = 0;  // what a click or a key changed shows from the next frame, in the controls drawn before the one that took it
    if (!ui->capture_drawn) ui->capture = 0;  // (a hotkey field no longer drawn waits for nothing)
    if (ui->cursor_want != ui->cursor_now) {  // the pointer's shape, for a link or a field under it
        static const SDL_SystemCursor shapes[4] = { SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_POINTER, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_MOVE };
        int want = ui->cursor_now = ui->cursor_want;
        if (want && !ui->cursors[want]) ui->cursors[want] = SDL_CreateSystemCursor(shapes[want]);
        SDL_SetCursor(want ? ui->cursors[want] : SDL_GetDefaultCursor());
    }
}

// ---- The window between runs ----

bool gs_window_state_load(const char *path, gs_window_state *ws) {
    char *text = SDL_LoadFile(path, NULL);
    int max = 0, full = 0;
    gs_window_state s = *ws;
    int n = text ? sscanf(text, "%d %d %d %d %d %d", &s.x, &s.y, &s.w, &s.h, &max, &full) : 0;
    SDL_free(text);
    if (n < 5 || s.w < 200 || s.h < 150) return false;
    s.maximized = max != 0, s.fullscreen = n >= 6 && full != 0;
    *ws = s;
    return true;
}

bool gs_window_state_save(const char *path, const gs_window_state *ws) {
    char text[120], tmp[1200];
    int n = snprintf(text, sizeof text, "%d %d %d %d %d %d\n", ws->x, ws->y, ws->w, ws->h, ws->maximized, ws->fullscreen);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    return SDL_SaveFile(tmp, text, (size_t)n) && SDL_RenamePath(tmp, path);
}

bool gs_window_state_track(gs_window_state *ws, SDL_Window *win, const SDL_Event *e) {
    if (e->type != SDL_EVENT_WINDOW_MOVED && e->type != SDL_EVENT_WINDOW_RESIZED && e->type != SDL_EVENT_WINDOW_MAXIMIZED &&
        e->type != SDL_EVENT_WINDOW_RESTORED && e->type != SDL_EVENT_WINDOW_ENTER_FULLSCREEN && e->type != SDL_EVENT_WINDOW_LEAVE_FULLSCREEN)
        return false;
    SDL_WindowFlags f = SDL_GetWindowFlags(win);
    if (!(f & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN))) {  // the size to come back to
        SDL_GetWindowPosition(win, &ws->x, &ws->y);
        SDL_GetWindowSize(win, &ws->w, &ws->h);
    }
    ws->maximized = f & SDL_WINDOW_MAXIMIZED, ws->fullscreen = f & SDL_WINDOW_FULLSCREEN;
    return true;
}

void gs_window_state_apply(const gs_window_state *ws, SDL_Window *win) {
    int n;
    bool shown = false;
    SDL_DisplayID *ids = ws->x != (int)SDL_WINDOWPOS_CENTERED ? SDL_GetDisplays(&n) : NULL;
    for (int i = 0; ids && i < n && !shown; i++) {
        SDL_Rect r;  // a window whose title bar would be off every display goes back to the centre
        shown = SDL_GetDisplayBounds(ids[i], &r) && ws->x + 40 >= r.x && ws->x + 40 < r.x + r.w && ws->y + 10 >= r.y && ws->y + 10 < r.y + r.h;
    }
    SDL_free(ids);
    SDL_SetWindowSize(win, ws->w, ws->h);
    if (shown) SDL_SetWindowPosition(win, ws->x, ws->y);
    if (ws->maximized) SDL_MaximizeWindow(win);
    if (ws->fullscreen) SDL_SetWindowFullscreen(win, true);
}
