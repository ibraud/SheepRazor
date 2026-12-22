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

// SheepRazor: the frame shown from its own memory. A Metal buffer wraps the
// pages the guest draws into (no copy: on Apple silicon the GPU reads the
// same pages), a texture is laid over the buffer, and one quad is drawn
// with it through SDL's command encoder. The fragment shader puts the
// guest's byte order right, which the copy into a pixel buffer did before.

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <unistd.h>

struct FrameDirect {
	id<MTLBuffer> buffer;
	id<MTLTexture> texture;
	id<MTLRenderPipelineState> pipeline;
	id<MTLSamplerState> sampler;
	id<MTLDevice> device;
	id<MTLRenderPipelineState> pipeline_ramp;	// The same draw through a gamma ramp, or nil
	id<MTLTexture> ramp;						// 256 by 1: the ramp's red, green and blue; nil while there is none
	unsigned char ramp_bytes[3 * 256];			// What 'ramp' holds
};

static const char frame_direct_shader[] =
	"#include <metal_stdlib>\n"
	"using namespace metal;\n"
	"struct V { float4 pos [[position]]; float2 uv; };\n"
	"vertex V frame_vs(uint n [[vertex_id]], constant float4 &r [[buffer(0)]]) {\n"
	"	float2 c = float2(float(n & 1), float(n >> 1));\n"
	"	V v;\n"
	"	v.pos = float4(r.x + c.x * r.z, r.y - c.y * r.w, 0.0, 1.0);\n"
	"	v.uv = c;\n"
	"	return v;\n"
	"}\n"
	"fragment float4 frame_fs_guest(V v [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {\n"
	"	float4 c = t.sample(s, v.uv);\n"			// Bytes A, R, G, B read as R, G, B, A
	"	return float4(c.g, c.b, c.a, 1.0);\n"
	"}\n"
	"fragment float4 frame_fs_host(V v [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {\n"
	"	float4 c = t.sample(s, v.uv);\n"
	"	return float4(c.rgb, 1.0);\n"
	"}\n"
	// The same through the guest's gamma ramp: each channel's byte picks its
	// entry of the 256 by 1 texture, as the copy into texture memory did.
	// The ramp comes before the scaling, as it did when the copy was what
	// got scaled: the _near functions take the one texel the sampler picks,
	// the others weigh the four nearest texels after the ramp.
	"static float4 through(float3 c, texture2d<float> r) {\n"
	"	uint3 i = uint3(c * 255.0 + 0.5);\n"
	"	return float4(r.read(uint2(i.x, 0)).r, r.read(uint2(i.y, 0)).g, r.read(uint2(i.z, 0)).b, 1.0);\n"
	"}\n"
	"static float4 texel(texture2d<float> t, int2 i, bool guest, texture2d<float> r) {\n"
	"	float4 c = t.read(uint2(clamp(i, int2(0, 0), int2(t.get_width() - 1, t.get_height() - 1))));\n"
	"	return through(guest ? float3(c.g, c.b, c.a) : c.rgb, r);\n"
	"}\n"
	"static float4 weighed(texture2d<float> t, float2 uv, bool guest, texture2d<float> r) {\n"
	"	float2 p = uv * float2(t.get_width(), t.get_height()) - 0.5;\n"
	"	int2 i = int2(floor(p));\n"
	"	float2 f = p - floor(p);\n"
	"	return mix(mix(texel(t, i, guest, r), texel(t, i + int2(1, 0), guest, r), f.x),\n"
	"		mix(texel(t, i + int2(0, 1), guest, r), texel(t, i + int2(1, 1), guest, r), f.x), f.y);\n"
	"}\n"
	"fragment float4 frame_fs_guest_ramp_near(V v [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]],\n"
	"	texture2d<float> r [[texture(1)]]) {\n"
	"	float4 c = t.sample(s, v.uv);\n"
	"	return through(float3(c.g, c.b, c.a), r);\n"
	"}\n"
	"fragment float4 frame_fs_host_ramp_near(V v [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]],\n"
	"	texture2d<float> r [[texture(1)]]) {\n"
	"	return through(t.sample(s, v.uv).rgb, r);\n"
	"}\n"
	"fragment float4 frame_fs_guest_ramp(V v [[stage_in]], texture2d<float> t [[texture(0)]], texture2d<float> r [[texture(1)]]) {\n"
	"	return weighed(t, v.uv, true, r);\n"
	"}\n"
	"fragment float4 frame_fs_host_ramp(V v [[stage_in]], texture2d<float> t [[texture(0)]], texture2d<float> r [[texture(1)]]) {\n"
	"	return weighed(t, v.uv, false, r);\n"
	"}\n";

void frame_direct_release_osx(void *direct)
{
	FrameDirect *d = (FrameDirect *)direct;
	if (!d)
		return;
	[d->sampler release];
	[d->ramp release];
	[d->pipeline_ramp release];
	[d->pipeline release];
	[d->texture release];
	[d->buffer release];
	delete d;
}

void *frame_direct_create_osx(void *metal_layer, void *pixels, size_t length, int width, int height, int pitch,
	bool guest_order, bool nearest, char *why, size_t why_size)
{
	CAMetalLayer *layer = (CAMetalLayer *)metal_layer;
	id<MTLDevice> device = layer ? layer.device : nil;
	const size_t page = (size_t)getpagesize();
	const MTLPixelFormat format = guest_order ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatBGRA8Unorm;
	if (!device) {
		snprintf(why, why_size, "no Metal device");
		return NULL;
	}
	if (!device.hasUnifiedMemory) {
		snprintf(why, why_size, "the GPU has its own memory");
		return NULL;
	}
	if (((uintptr_t)pixels & (page - 1)) != 0) {
		snprintf(why, why_size, "the frame is not page aligned");
		return NULL;
	}
	const NSUInteger align = [device minimumLinearTextureAlignmentForPixelFormat:format];
	if (pitch % align != 0 || pitch < width * 4 || (size_t)pitch * height > length) {
		snprintf(why, why_size, "%d bytes a row do not suit a texture (alignment %d)", pitch, (int)align);
		return NULL;
	}
	FrameDirect *d = new FrameDirect();
	d->buffer = nil; d->texture = nil; d->pipeline = nil; d->sampler = nil;
	d->device = device; d->pipeline_ramp = nil; d->ramp = nil;
	NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
	NSError *error = nil;
	const char *failed = NULL;
	do {
		d->buffer = [device newBufferWithBytesNoCopy:pixels length:(length + page - 1) & ~(page - 1)
			options:MTLResourceStorageModeShared deallocator:nil];
		if (!d->buffer) { failed = "no buffer over the frame"; break; }
		MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
			width:width height:height mipmapped:NO];
		td.usage = MTLTextureUsageShaderRead;
		td.storageMode = MTLStorageModeShared;
		d->texture = [d->buffer newTextureWithDescriptor:td offset:0 bytesPerRow:pitch];
		if (!d->texture) { failed = "no texture over the buffer"; break; }
		id<MTLLibrary> lib = [device newLibraryWithSource:[NSString stringWithUTF8String:frame_direct_shader]
			options:nil error:&error];
		if (!lib) { failed = "the shader did not compile"; break; }
		id<MTLFunction> vs = [lib newFunctionWithName:@"frame_vs"];
		id<MTLFunction> fs = [lib newFunctionWithName:guest_order ? @"frame_fs_guest" : @"frame_fs_host"];
		MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
		pd.vertexFunction = vs;
		pd.fragmentFunction = fs;
		pd.colorAttachments[0].pixelFormat = layer.pixelFormat;
		d->pipeline = [device newRenderPipelineStateWithDescriptor:pd error:&error];
		// Without this second pipeline a frame under a gamma ramp is copied, as before
		id<MTLFunction> fs_ramp = [lib newFunctionWithName:nearest ?
			(guest_order ? @"frame_fs_guest_ramp_near" : @"frame_fs_host_ramp_near") :
			(guest_order ? @"frame_fs_guest_ramp" : @"frame_fs_host_ramp")];
		pd.fragmentFunction = fs_ramp;
		d->pipeline_ramp = d->pipeline && fs_ramp ? [device newRenderPipelineStateWithDescriptor:pd error:NULL] : nil;
		[fs_ramp release];
		[pd release];
		[vs release];
		[fs release];
		[lib release];
		if (!d->pipeline) { failed = "no pipeline"; break; }
		MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
		sd.minFilter = sd.magFilter = nearest ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
		sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
		d->sampler = [device newSamplerStateWithDescriptor:sd];
		[sd release];
		if (!d->sampler) { failed = "no sampler"; break; }
	} while (0);
	if (failed)
		snprintf(why, why_size, "%s%s%s", failed, error ? ": " : "", error ? [[error localizedDescription] UTF8String] : "");
	[pool release];
	if (failed) {
		frame_direct_release_osx(d);
		return NULL;
	}
	return d;
}

// The ramp the next draws go through (red, green, blue: 256 bytes each), or
// NULL for none. False: this frame cannot be drawn through a ramp. A changed
// ramp gets a texture of its own: draws already handed to the GPU keep theirs.
bool frame_direct_set_ramp_osx(void *direct, const unsigned char *lut)
{
	FrameDirect *d = (FrameDirect *)direct;
	if (!d)
		return false;
	if (!lut) {
		[d->ramp release];
		d->ramp = nil;
		return true;
	}
	if (!d->pipeline_ramp)
		return false;
	if (d->ramp && memcmp(d->ramp_bytes, lut, sizeof(d->ramp_bytes)) == 0)
		return true;
	MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
		width:256 height:1 mipmapped:NO];
	td.usage = MTLTextureUsageShaderRead;
	id<MTLTexture> t = [d->device newTextureWithDescriptor:td];
	if (!t)
		return false;
	unsigned char px[256 * 4];
	for (int i = 0; i < 256; i++) {
		px[i * 4] = lut[i];
		px[i * 4 + 1] = lut[256 + i];
		px[i * 4 + 2] = lut[512 + i];
		px[i * 4 + 3] = 255;
	}
	[t replaceRegion:MTLRegionMake2D(0, 0, 256, 1) mipmapLevel:0 withBytes:px bytesPerRow:sizeof(px)];
	[d->ramp release];
	d->ramp = t;
	memcpy(d->ramp_bytes, lut, sizeof(d->ramp_bytes));
	return true;
}

bool frame_direct_draw_osx(void *direct, void *encoder, float x, float y, float w, float h, int out_w, int out_h)
{
	FrameDirect *d = (FrameDirect *)direct;
	id<MTLRenderCommandEncoder> enc = (id<MTLRenderCommandEncoder>)encoder;
	if (!d || !enc || out_w <= 0 || out_h <= 0)
		return false;
	// The rectangle in clip space: its top left corner, then its size
	const float r[4] = { x / out_w * 2 - 1, 1 - y / out_h * 2, w / out_w * 2, h / out_h * 2 };
	const MTLViewport vp = { 0, 0, (double)out_w, (double)out_h, 0, 1 };
	const MTLScissorRect sc = { 0, 0, (NSUInteger)out_w, (NSUInteger)out_h };
	[enc setViewport:vp];
	[enc setScissorRect:sc];
	[enc setRenderPipelineState:d->ramp ? d->pipeline_ramp : d->pipeline];
	[enc setVertexBytes:r length:sizeof(r) atIndex:0];
	[enc setFragmentTexture:d->texture atIndex:0];
	if (d->ramp)
		[enc setFragmentTexture:d->ramp atIndex:1];
	[enc setFragmentSamplerState:d->sampler atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
	return true;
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

// The guest keeps its own windows, and starts afresh at every launch. Without
// this, macOS keeps the window state of the last run and, after a crash or a
// kill, asks "reopen windows?" in a modal alert that blocks start-up. Set
// before SDL makes NSApplication; registered defaults leave the user's own
// preferences alone.
void disable_window_restoration()
{
	NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
	[[NSUserDefaults standardUserDefaults] registerDefaults:@{
		@"ApplePersistenceIgnoreState": @YES,
		@"NSQuitAlwaysKeepsWindows": @NO,
	}];
	[pool release];
}
