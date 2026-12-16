// SPDX-License-Identifier: MIT
/*
 * See tonewire_platform_window.h. Deliberately minimal: a titled, closable window whose
 * content view is handed to a plugin, and nothing else.
 */

#import <Cocoa/Cocoa.h>

#include "tonewire_platform_window.h"

int tonewire_is_main_thread(void) {
    return [NSThread isMainThread] ? 1 : 0;
}

/*
 * Whether anything is draining the main queue.
 *
 * The app runs a main run loop, so work dispatched there happens. A bare test JVM, or a
 * command-line probe, does not — and there deferring would simply never run, which is far
 * worse than the thread being technically wrong: a caller would get a made-up answer
 * instead of a real one. So it is measured rather than assumed.
 *
 * Only a positive result is remembered. A negative one might just mean the run loop has
 * not started yet, and caching that would leave the app permanently taking the wrong
 * path.
 */
static bool main_queue_is_serviced(void) {
    static bool known_serviced = false;
    if (known_serviced) return true;

    dispatch_semaphore_t probe = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
        dispatch_semaphore_signal(probe);
    });
    const long timed_out = dispatch_semaphore_wait(
        probe, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(250 * NSEC_PER_MSEC)));

    if (timed_out == 0) known_serviced = true;
    return known_serviced;
}

void tonewire_dispatch_on_main(void (*fn)(void *), void *ctx) {
    if (!fn) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        fn(ctx);
    });
}

void tonewire_run_on_main(void (*fn)(void *), void *ctx) {
    if (!fn) return;
    if ([NSThread isMainThread]) {
        fn(ctx);
        return;
    }

    if (!main_queue_is_serviced()) {
        /* Nowhere to defer to. Running here is not what the plugin would prefer, but it
         * is the only thing that can produce an answer at all — and in a process with no
         * main run loop there is no thread with a better claim to being the main one. */
        fn(ctx);
        return;
    }

    /* Bounded rather than a plain dispatch_sync: a hang is a far worse failure than a
     * late one. On timeout the block may still run later, so it must not touch anything
     * the caller owns beyond `ctx`, which outlives it in every use here. */
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
        fn(ctx);
        dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done,
                            dispatch_time(DISPATCH_TIME_NOW, (int64_t)(5 * NSEC_PER_SEC)));
}

typedef struct {
    int width;
    int height;
    const char *title;
    void *result;
} create_args;

static void create_on_main(void *ctx) {
    create_args *args = (create_args *)ctx;

    NSRect frame = NSMakeRect(0, 0, args->width, args->height);
    NSWindow *window = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (!window) {
        args->result = NULL;
        return;
    }

    if (args->title) {
        [window setTitle:[NSString stringWithUTF8String:args->title]];
    }
    /* Closing the window must not release it: the plugin still holds the content view
     * until the host tears its editor down, and releasing early would leave it pointing
     * at freed memory. */
    [window setReleasedWhenClosed:NO];
    [window center];

    args->result = (void *)CFBridgingRetain(window);
}

void *tonewire_window_create(int width, int height, const char *title) {
    if (width <= 0 || height <= 0) return NULL;
    create_args args = {width, height, title, NULL};
    tonewire_run_on_main(create_on_main, &args);
    return args.result;
}

void *tonewire_window_view(void *window) {
    if (!window) return NULL;
    NSWindow *w = (__bridge NSWindow *)window;
    return (__bridge void *)[w contentView];
}

static void show_on_main(void *ctx) {
    NSWindow *window = (__bridge NSWindow *)ctx;
    [window makeKeyAndOrderFront:nil];
}

void tonewire_window_show(void *window) {
    if (!window) return;
    tonewire_run_on_main(show_on_main, window);
}

typedef struct {
    void *window;
    int width;
    int height;
} resize_args;

static void resize_on_main(void *ctx) {
    resize_args *args = (resize_args *)ctx;
    NSWindow *window = (__bridge NSWindow *)args->window;
    NSRect frame = [window frame];
    NSRect content = NSMakeRect(0, 0, args->width, args->height);
    NSRect wanted = [window frameRectForContentRect:content];
    wanted.origin = frame.origin;
    [window setFrame:wanted display:YES];
}

void tonewire_window_resize(void *window, int width, int height) {
    if (!window || width <= 0 || height <= 0) return;
    resize_args args = {window, width, height};
    tonewire_run_on_main(resize_on_main, &args);
}

static void destroy_on_main(void *ctx) {
    NSWindow *window = (NSWindow *)CFBridgingRelease(ctx);
    [window orderOut:nil];
    [window close];
}

void tonewire_window_destroy(void *window) {
    if (!window) return;
    tonewire_run_on_main(destroy_on_main, window);
}

/*
 * The child process's main loop.
 *
 * `Accessory` rather than `Regular`: a plugin editor should not put a second icon in the
 * Dock or steal the application menu — it belongs to the host app as far as the user is
 * concerned, whatever the process table says.
 */
void tonewire_platform_run_loop(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        [NSApp run];
    }
}

void tonewire_platform_stop_run_loop(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        [NSApp stop:nil];
        /* -stop: only takes effect once another event arrives, so post one. */
        NSEvent *nudge = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                            location:NSZeroPoint
                                       modifierFlags:0
                                           timestamp:0
                                        windowNumber:0
                                             context:nil
                                             subtype:0
                                               data1:0
                                               data2:0];
        [NSApp postEvent:nudge atStart:YES];
    });
}
