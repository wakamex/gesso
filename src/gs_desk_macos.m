// macOS: the pasteboard's items copied whole, every type of each, and written back as they were.
#import <AppKit/AppKit.h>
#include <SDL3/SDL.h>
#include "gs_desk.h"

struct gs_clip { void *items; };  // an NSArray of NSDictionary, type to data, retained

void gs_clipboard_free(gs_clip *s) {
    if (!s) return;
    if (s->items) CFRelease(s->items);
    free(s);
}

gs_clip *gs_clipboard_snapshot(void) {
    @autoreleasepool {
        NSMutableArray *items = [NSMutableArray array];
        for (NSPasteboardItem *item in NSPasteboard.generalPasteboard.pasteboardItems) {
            NSMutableDictionary *copy = [NSMutableDictionary dictionary];
            for (NSPasteboardType type in item.types) {
                NSData *data = [item dataForType:type];
                if (data.length) copy[type] = data;
            }
            if (copy.count) [items addObject:copy];
        }
        if (!items.count) return NULL;
        gs_clip *s = calloc(1, sizeof *s);
        s->items = (void *)CFBridgingRetain(items);
        return s;
    }
}

bool gs_clipboard_restore(gs_clip *s) {
    bool ok;
    @autoreleasepool {
        NSArray *items = (__bridge NSArray *)s->items;
        NSMutableArray *objects = [NSMutableArray array];
        for (NSDictionary *copy in items) {
            NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
            for (NSPasteboardType type in copy) [item setData:copy[type] forType:type];
            [objects addObject:item];
        }
        [NSPasteboard.generalPasteboard clearContents];
        ok = [NSPasteboard.generalPasteboard writeObjects:objects];
    }
    gs_clipboard_free(s);
    return ok;
}

// On every Space, over full-screen apps, at the level of the menu bar's own items, and still there
// when another app is in front.
void gs_desk_overlay_native(SDL_Window *win) {
    @autoreleasepool {
        NSWindow *w = (__bridge NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
        if (!w) return;
        w.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
        w.level = NSStatusWindowLevel;
        w.hidesOnDeactivate = NO;
    }
}

void gs_desk_activate_native(void) {
    @autoreleasepool {
        [NSApp activateIgnoringOtherApps:YES];
    }
}

// ---- Links of the app's own ----
//
// Launch Services keeps which bundle opens a scheme's links. The one from before a claim is kept in
// the app's own defaults, written before the claim is made.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"  // (what replaces these calls answers later, on another thread)

static NSString *handler_of(NSString *scheme) { return CFBridgingRelease(LSCopyDefaultHandlerForURLScheme((__bridge CFStringRef)scheme)); }

// (macOS writes bundle identifiers in lowercase here)
static bool same(NSString *a, NSString *b) { return a && b && [a caseInsensitiveCompare:b] == NSOrderedSame; }

static NSString *another_app(NSString *scheme, NSString *mine) {
    NSArray *all = CFBridgingRelease(LSCopyAllHandlersForURLScheme((__bridge CFStringRef)scheme));
    for (NSString *app in all)
        if (!same(app, mine)) return app;
    return nil;
}

bool gs_desk_scheme_claim(const char *scheme, char *error, size_t error_size) {
    @autoreleasepool {
        NSString *name = @(scheme), *mine = NSBundle.mainBundle.bundleIdentifier, *key = [@"gesso link " stringByAppendingString:name];
        if (!mine) return SDL_strlcpy(error, "only an app bundle can take links on macOS", error_size), false;
        NSString *now = handler_of(name);
        if (!same(now, mine)) {
            [NSUserDefaults.standardUserDefaults setObject:now ? now : @"" forKey:key];
            [NSUserDefaults.standardUserDefaults synchronize];
            LSSetDefaultHandlerForURLScheme((__bridge CFStringRef)name, (__bridge CFStringRef)mine);
        }
        if (same(handler_of(name), mine)) return true;
        [NSUserDefaults.standardUserDefaults removeObjectForKey:key];
        SDL_strlcpy(error, "macOS did not give the app these links: its bundle must declare the scheme", error_size);
        return false;
    }
}

bool gs_desk_scheme_release(const char *scheme) {
    @autoreleasepool {
        NSString *name = @(scheme), *mine = NSBundle.mainBundle.bundleIdentifier, *key = [@"gesso link " stringByAppendingString:name];
        if (!mine) return true;
        bool ok = true;
        if (same(handler_of(name), mine)) {
            // Without a claim on record, the links are this app's because macOS picked it: any other app that opens them goes first.
            NSString *before = [NSUserDefaults.standardUserDefaults stringForKey:key];
            if (!before.length) before = another_app(name, mine);
            if (before.length) ok = LSSetDefaultHandlerForURLScheme((__bridge CFStringRef)name, (__bridge CFStringRef)before) == noErr;
        }
        if (ok) [NSUserDefaults.standardUserDefaults removeObjectForKey:key];
        return ok;
    }
}
#pragma clang diagnostic pop
