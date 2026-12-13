/*
 *	utils_macosx.mm - Mac OS X utility functions.
 *
 *  Copyright (C) 2011 Alexei Svitkine
 *  Changed for SheepRazor by Isaac Braud, 2026 (see COPYRIGHT).
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include <Cocoa/Cocoa.h>
#include <objc/runtime.h>
#include "sysdeps.h"
#include <SDL.h>
#include "utils_macosx.h"

#if SDL_VERSION_ATLEAST(2, 0, 0) && !SDL_VERSION_ATLEAST(3, 0, 0)
#include <SDL_syswm.h>
#endif

#include <sys/sysctl.h>

#if SDL_VERSION_ATLEAST(2, 0, 0)
#include <Metal/Metal.h>

bool MetalIsAvailable() {
	const int EL_CAPITAN = 15; // Darwin major version of El Capitan
	char s[16];
	size_t size = sizeof(s);
	int v;
	if (sysctlbyname("kern.osrelease", s, &size, NULL, 0) || sscanf(s, "%d", &v) != 1 || v < EL_CAPITAN) return false;
	id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
	bool r = dev != nil;
	[dev release];
	return r;
}

void disable_SDL2_macosx_menu_bar_keyboard_shortcuts() {
	for (NSMenuItem * menu_item in [NSApp mainMenu].itemArray) {
		if (menu_item.hasSubmenu) {
			for (NSMenuItem * sub_item in menu_item.submenu.itemArray) {
				sub_item.keyEquivalent = @"";
				sub_item.keyEquivalentModifierMask = 0;
			}
		}
		if ([menu_item.title isEqualToString:@"View"]) {
			[[NSApp mainMenu] removeItem:menu_item];
			break;
		}
	}
}

static NSWindow *get_nswindow(SDL_Window *window) {
#if SDL_VERSION_ATLEAST(3, 0, 0)
	SDL_PropertiesID props = SDL_GetWindowProperties(window);
	return (NSWindow *)SDL_GetPointerProperty(props, "SDL.window.cocoa.window", NULL);
#else
	SDL_SysWMinfo wmInfo;
	SDL_VERSION(&wmInfo.version);
	return SDL_GetWindowWMInfo(window, &wmInfo) ? wmInfo.info.cocoa.window : nil;
#endif
}

bool is_fullscreen_osx(SDL_Window * window)
{
	if (!window) {
		return false;
	}
	
	const NSWindowStyleMask styleMask = [get_nswindow(window) styleMask];
	return (styleMask & NSWindowStyleMaskFullScreen) != 0;
}

#endif // SDL_VERSION_ATLEAST(2, 0, 0)

#if SDL_VERSION_ATLEAST(3, 0, 0) && (defined(VIDEO_CHROMAKEY) || defined(ENABLE_SEAMLESS))

// from https://github.com/zydeco/macemu/tree/rootless/

void make_window_transparent(SDL_Window *window)
{
	if (!window) {
		return;
	}
	NSWindow *cocoaWindow = get_nswindow(window);
	static bool observing;
    if (!observing) {
		cocoaWindow.level = NSMainMenuWindowLevel + 1;
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserverForName:NSWindowDidBecomeKeyNotification object:cocoaWindow queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification * _Nonnull note) {
            NSWindow *window = (NSWindow *)note.object;
            window.level = NSMainMenuWindowLevel + 1;
        }];
        [nc addObserverForName:NSWindowDidResignKeyNotification object:cocoaWindow queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification * _Nonnull note) {
            NSWindow *window = (NSWindow *)note.object;
            // hack for window to be sent behind new key window
            [window setIsVisible:NO];
            [window setLevel:NSNormalWindowLevel];
            [window setIsVisible:YES];
        }];
        observing = true;
    }
}

#ifdef ENABLE_SEAMLESS
// Where each of the given windows is in the host's front-to-back order of
// this application's windows: rank[i] is the position of wins[i], or -1 if
// it is not on screen.
void seamless_window_ranks(SDL_Window **wins, int n, int *rank)
{
	NSArray<NSNumber *> *order = [NSWindow windowNumbersWithOptions:0];
	for (int i = 0; i < n; i++) {
		NSWindow *w = get_nswindow(wins[i]);
		NSUInteger pos = w ? [order indexOfObject:@(w.windowNumber)] : NSNotFound;
		rank[i] = pos == NSNotFound ? -1 : (int)pos;
	}
}

// Bits describing a window: 1 visible, 2 ignores mouse events, 4 key
// window, 8 in a full-screen Space
int seamless_window_state(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	if (!w)
		return 0;
	return (w.isVisible ? 1 : 0) | (w.ignoresMouseEvents ? 2 : 0) | (w.isKeyWindow ? 4 : 0)
		| ((w.styleMask & NSWindowStyleMaskFullScreen) ? 8 : 0);
}

// Is the window on the Space the user is looking at?
bool seamless_window_on_active_space(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	return w && w.isOnActiveSpace;
}

// Is the emulator the active host application?
bool seamless_app_active(void)
{
	return [NSApp isActive];
}

// Give the window the keyboard, without activating the application or
// changing the window's place (if the application is not active, the window
// has it once the application is)
void seamless_window_make_key(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	if (w && w.canBecomeKeyWindow && !w.isKeyWindow)
		[w makeKeyWindow];
}

// Height of the host menu bar on the main display
int seamless_host_menubar_height(void)
{
	NSScreen *s = [[NSScreen screens] firstObject];
	if (!s)
		return 0;
	return (int)(NSMaxY(s.frame) - NSMaxY(s.visibleFrame) + 0.5);
}

// Height of the band at the top of the main display that a camera housing
// takes, 0 without one. A full-screen window there (desktop mode's Space)
// starts below it; SDL takes the inset rounded up, as here.
int seamless_host_top_inset(void)
{
	NSScreen *s = [[NSScreen screens] firstObject];
	if (!s)
		return 0;
	if (@available(macOS 12.0, *))
		return (int)ceil(s.safeAreaInsets.top);
	return 0;
}

// Height of the host menu bar on the display that has the point x,y
// (coordinates as SDL has them: from the top left of the primary display)
int seamless_host_menubar_height_at(int x, int y)
{
	NSScreen *primary = [[NSScreen screens] firstObject];
	if (!primary)
		return 0;
	const NSPoint p = NSMakePoint(x, NSMaxY(primary.frame) - y);
	for (NSScreen *s in [NSScreen screens])
		if (NSPointInRect(p, s.frame))
			return (int)(NSMaxY(s.frame) - NSMaxY(s.visibleFrame) + 0.5);
	return 0;
}

// A host window standing in for one guest window: the guest draws its own
// shadow, so the host adds none.
// Our windows are placed by the guest only. Left movable, the host took a
// drag that began in one (an icon dragged in the Finder) for a drag of the
// window itself, and offered its window tiling zones at the screen edges.
// A click in a window of the active application brings that window to the
// front. For a window standing for a guest window that is the guest's to
// decide: the Finder leaves a window behind when an icon is dragged out of
// it, and raises it on a click only when the button is let go. The host
// raising it at once showed it in front with what it last showed where it
// had been covered. So while the emulator is the active application, a click
// does not reorder these windows; the guest gets the click and they follow
// the guest. (A click that activates the emulator is left alone.)
static char seamless_guest_window_key;
static bool seamless_order_delayed = false;

static BOOL seamless_should_delay_ordering(id self, SEL _cmd, NSEvent *event)
{
	NSWindow *w = [(NSView *)self window];
	seamless_order_delayed = w && NSApp.isActive && objc_getAssociatedObject(w, &seamless_guest_window_key) != nil;
	if (seamless_order_delayed)
		[NSApp preventWindowOrdering];
	return seamless_order_delayed;
}

static void seamless_no_order_on_click(NSWindow *w)
{
	if (objc_getAssociatedObject(w, &seamless_guest_window_key))
		return;
	objc_setAssociatedObject(w, &seamless_guest_window_key, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
	static bool installed = false;
	if (installed || !w.contentView)
		return;
	installed = true;
	Class cls = [w.contentView class];
	SEL sel = @selector(shouldDelayWindowOrderingForEvent:);
	Method m = class_getInstanceMethod([NSView class], sel);
	if (m && !class_addMethod(cls, sel, (IMP)seamless_should_delay_ordering, method_getTypeEncoding(m)))
		NSLog(@"seamless: the view class has its own shouldDelayWindowOrderingForEvent:, clicks will reorder windows");
	// The ordering put off at the press is made up for at the release,
	// unless it has been called off by then
	[NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp) handler:^NSEvent *(NSEvent *e) {
		if (seamless_order_delayed) {
			[NSApp preventWindowOrdering];
			if (e.type == NSEventTypeLeftMouseUp)
				seamless_order_delayed = false;
		}
		return e;
	}];
}

static void seamless_not_movable(NSWindow *w)
{
	if (w.movable)
		w.movable = NO;
	if (w.movableByWindowBackground)
		w.movableByWindowBackground = NO;
	// Window managers that work through the accessibility interface
	// (Rectangle, for one) watch the window under the pointer during a drag
	// and offer to snap it when its frame changes, which ours do whenever
	// the guest moves or resizes them. The host cannot manage these
	// windows anyway, so they are kept out of that interface.
	if (w.accessibilityElement) {
		w.accessibilityElement = NO;
		w.accessibilityRole = NSAccessibilityUnknownRole;
		w.accessibilitySubrole = NSAccessibilityUnknownSubrole;
	}
}

void seamless_setup_window(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	if (!w)
		return;
	if (w.hasShadow)
		w.hasShadow = NO;
	seamless_not_movable(w);
	seamless_no_order_on_click(w);
}

// The overlay carrying the guest menu bar and open menus: above the host
// menu bar while the emulator is the active application, hidden otherwise.
void seamless_setup_overlay(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	if (w.level != NSMainMenuWindowLevel + 1)
		w.level = NSMainMenuWindowLevel + 1;
	if (!w.hidesOnDeactivate)
		w.hidesOnDeactivate = YES;
	if (w.hasShadow)
		w.hasShadow = NO;
	seamless_not_movable(w);
}
#endif

#ifdef ENABLE_SEAMLESS
// Make the overlay an ordinary window that may have a full-screen Space of
// its own (what seamless_setup_overlay() sets is put back by calling that
// again once the window has left the Space)
static NSWindowCollectionBehavior overlay_behavior;
static bool overlay_behavior_saved = false;

void seamless_overlay_prepare_space(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	if (!w)
		return;
	if (!overlay_behavior_saved) {
		overlay_behavior = w.collectionBehavior;
		overlay_behavior_saved = true;
	}
	w.hidesOnDeactivate = NO;
	w.level = NSNormalWindowLevel;
	w.collectionBehavior = (w.collectionBehavior & ~(NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorFullScreenNone))
		| NSWindowCollectionBehaviorFullScreenPrimary;
}

// Back from the Space: the collection behaviour as it was before, so that
// nothing but desktop mode takes the overlay into a Space of its own
void seamless_overlay_restore(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	if (!w || !overlay_behavior_saved)
		return;
	w.collectionBehavior = overlay_behavior;
	overlay_behavior_saved = false;
}

// For the log: what the window server has of the overlay
void seamless_overlay_describe(SDL_Window *window, char *buf, size_t size)
{
	NSWindow *w = get_nswindow(window);
	if (!w) {
		snprintf(buf, size, "no window");
		return;
	}
	const NSRect f = w.frame;
	const NSRect s = w.screen ? w.screen.frame : NSZeroRect;
	snprintf(buf, size, "level %ld, %s, %s, %s, frame %.0f,%.0f %.0fx%.0f (screen %.0fx%.0f), collection %#lx, hides on deactivate %d, alpha %.2f",
		(long)w.level, w.isVisible ? "visible" : "not visible", w.isOnActiveSpace ? "on the active Space" : "NOT on the active Space",
		(w.styleMask & NSWindowStyleMaskFullScreen) ? "full-screen" : "not full-screen",
		f.origin.x, NSMaxY(s) - NSMaxY(f), f.size.width, f.size.height, s.size.width, s.size.height,
		(unsigned long)w.collectionBehavior, (int)w.hidesOnDeactivate, w.alphaValue);
}

// Enter or leave the full-screen Space the way the window's own button does
void seamless_overlay_toggle_space(SDL_Window *window)
{
	NSWindow *w = get_nswindow(window);
	if (w)
		[w toggleFullScreen:nil];
}
#endif

void set_mouse_ignore(SDL_Window *window, int flag) {
	if (!window) {
		return;
	}
	// Called every tick for every window; only bother the main queue when
	// there is something to change
	if (get_nswindow(window).ignoresMouseEvents == (BOOL)flag)
		return;
	dispatch_async(dispatch_get_main_queue(), ^{
		NSWindow *w = get_nswindow(window);
		if (w.ignoresMouseEvents != (BOOL)flag)
			w.ignoresMouseEvents = flag;
	});
}

#endif // SDL_VERSION_ATLEAST(3, 0, 0) && (defined(VIDEO_CHROMAKEY) || defined(ENABLE_SEAMLESS))

#if SDL_VERSION_ATLEAST(3, 0, 0)
#include <CoreVideo/CoreVideo.h>

// SheepRazor: pixel buffers for frame textures that are written in place.
// Their memory is an IOSurface, which Metal reads directly and which stays
// mapped from one frame to the next.

void *frame_buffer_create_osx(int width, int height)
{
	CFDictionaryRef surface = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	const void *keys[] = { kCVPixelBufferIOSurfacePropertiesKey, kCVPixelBufferMetalCompatibilityKey };
	const void *values[] = { surface, kCFBooleanTrue };
	CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 2,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CVPixelBufferRef buffer = NULL;
	const CVReturn r = CVPixelBufferCreate(kCFAllocatorDefault, width, height, kCVPixelFormatType_32BGRA, attrs, &buffer);
	CFRelease(attrs);
	CFRelease(surface);
	return r == kCVReturnSuccess ? buffer : NULL;
}

void *frame_buffer_lock_osx(void *buffer, int *pitch)
{
	CVPixelBufferRef b = (CVPixelBufferRef)buffer;
	if (CVPixelBufferLockBaseAddress(b, 0) != kCVReturnSuccess)
		return NULL;
	*pitch = (int)CVPixelBufferGetBytesPerRow(b);
	return CVPixelBufferGetBaseAddress(b);
}

void frame_buffer_unlock_osx(void *buffer)
{
	CVPixelBufferUnlockBaseAddress((CVPixelBufferRef)buffer, 0);
}

void frame_buffer_release_osx(void *buffer)
{
	CVPixelBufferRelease((CVPixelBufferRef)buffer);
}
#endif // SDL_VERSION_ATLEAST(3, 0, 0)

void set_menu_bar_visible_osx(bool visible)
{
	[NSMenu setMenuBarVisible:(visible ? YES : NO)];
}

void set_current_directory()
{
	NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
	chdir([[[[NSBundle mainBundle] bundlePath] stringByDeletingLastPathComponent] UTF8String]);
	[pool release];
}
