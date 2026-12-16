// SPDX-License-Identifier: MIT
/*
 * The little bit of AppKit a plugin editor needs, kept behind a C interface.
 *
 * A CLAP plugin's editor is either *floating* — the plugin makes its own window and we
 * need none of this — or *embedded*, where the host must supply an NSView to parent it
 * into. Since a JVM host's window is AWT (often with Skia inside, as in Compose), and a
 * modern JDK will not hand out an NSView for an AWT component (jawt_md.h exposes only a
 * CALayer now), the host window here is a plain NSWindow of our own rather than anything
 * carved out of the app's.
 */
#ifndef TONEWIRE_PLATFORM_WINDOW_H
#define TONEWIRE_PLATFORM_WINDOW_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Run `fn(ctx)` on the platform's main thread and wait for it.
 *
 * Every CLAP GUI call is documented [main-thread], and on macOS every AppKit call must
 * be on thread zero — which, in a JVM app, is *not* the AWT event thread. Calls arriving
 * from Kotlin therefore have to be hopped across.
 */
void tonewire_run_on_main(void (*fn)(void *), void *ctx);

/*
 * Hand `fn(ctx)` to the main thread and return at once.
 *
 * For work the caller must not wait on. A render thread asking for an editor is the case
 * that matters: building a plugin window can take far longer than an audio block, and
 * waiting for it means missing the deadline and being written off as crashed. `ctx` must
 * outlive the call, since nobody is left to keep it alive.
 */
void tonewire_dispatch_on_main(void (*fn)(void *), void *ctx);

/* 1 when called on the platform main thread. Backs the host's thread-check extension. */
int tonewire_is_main_thread(void);

/* Create a host window sized for an editor. Returns an opaque handle, or NULL. */
void *tonewire_window_create(int width, int height, const char *title);

/* The NSView a plugin should be parented into. NULL for a NULL window. */
void *tonewire_window_view(void *window);

void tonewire_window_show(void *window);

void tonewire_window_resize(void *window, int width, int height);

/* Close and release. The window must not be used afterwards. */
void tonewire_window_destroy(void *window);

/*
 * Become an application with a run loop, and stay in it.
 *
 * Only the plugin host child calls this: it has to own windows, and owning windows on
 * macOS means being an app with a run loop on thread zero. The host app's own process
 * already has one from AWT.
 */
void tonewire_platform_run_loop(void);

/* Leave the run loop started by [tonewire_platform_run_loop]. */
void tonewire_platform_stop_run_loop(void);

#ifdef __cplusplus
}
#endif

#endif /* TONEWIRE_PLATFORM_WINDOW_H */
