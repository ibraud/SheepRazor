/*
 *  sdlcap.c - SDL3 window capability check for seamless mode
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Opens the kinds of windows seamless mode needs and reports, per feature,
 *  whether SDL accepted the request and what it read back. It stays up for
 *  a few seconds so the result can also be checked by eye or screenshot.
 *
 *  Build (macOS with Homebrew, or Linux with the distribution's SDL3):
 *    cc sdlcap.c -o sdlcap $(pkg-config --cflags --libs sdl3)
 *  Run:
 *    ./sdlcap [seconds]
 */

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>

#define NWIN 3
#define W 240
#define H 180

static int failures = 0;

static void report(const char *what, bool ok)
{
	printf("%-44s %s%s%s\n", what, ok ? "ok" : "FAIL", ok ? "" : ": ", ok ? "" : SDL_GetError());
	if (!ok) failures++;
}

/* Shape: a rounded blob with a hole, to show that non-rectangular and
   non-convex shapes work. Alpha 0 = outside the window. */
static SDL_Surface *make_shape(void)
{
	SDL_Surface *s = SDL_CreateSurface(W, H, SDL_PIXELFORMAT_ARGB8888);
	if (!s) return NULL;
	Uint32 *px = (Uint32 *)s->pixels;
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			float dx = (x - W / 2) / (float)(W / 2), dy = (y - H / 2) / (float)(H / 2);
			float d = dx * dx + dy * dy;
			bool in = d < 1.0f && d > 0.08f;
			px[y * (s->pitch / 4) + x] = in ? 0xffffffff : 0x00000000;
		}
	}
	return s;
}

int main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 4;

	if (!SDL_Init(SDL_INIT_VIDEO)) {
		printf("SDL_Init failed: %s\n", SDL_GetError());
		return 2;
	}
	printf("SDL %d.%d.%d, video driver: %s\n", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION, SDL_GetCurrentVideoDriver());

	/* Windows must appear without taking focus from the user's application */
	SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
	SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");

	SDL_Window *win[NWIN];
	SDL_Renderer *ren[NWIN];
	SDL_Surface *shape = make_shape();
	report("create shape surface", shape != NULL);

	const Uint8 col[NWIN][3] = {{220, 60, 60}, {60, 180, 80}, {70, 100, 230}};
	char name[64];

	for (int i = 0; i < NWIN; i++) {
		SDL_WindowFlags flags = SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT | SDL_WINDOW_HIDDEN;
		if (i == NWIN - 1)
			flags |= SDL_WINDOW_UTILITY | SDL_WINDOW_NOT_FOCUSABLE;	/* helper window: no taskbar entry, no focus */
		snprintf(name, sizeof(name), "sdlcap %d", i);
		win[i] = SDL_CreateWindow(name, W, H, flags);
		snprintf(name, sizeof(name), "window %d: create borderless+transparent%s", i, i == NWIN - 1 ? "+utility" : "");
		report(name, win[i] != NULL);
		if (!win[i]) { ren[i] = NULL; continue; }

		ren[i] = SDL_CreateRenderer(win[i], NULL);
		snprintf(name, sizeof(name), "window %d: own renderer (%s)", i, ren[i] ? SDL_GetRendererName(ren[i]) : "none");
		report(name, ren[i] != NULL);

		/* Absolute placement, overlapping so stacking is visible */
		int want_x = 200 + i * 90, want_y = 200 + i * 60, got_x = -1, got_y = -1;
		bool ok = SDL_SetWindowPosition(win[i], want_x, want_y);
		SDL_ShowWindow(win[i]);
		SDL_SyncWindow(win[i]);
		SDL_GetWindowPosition(win[i], &got_x, &got_y);
		snprintf(name, sizeof(name), "window %d: place at %d,%d (got %d,%d)", i, want_x, want_y, got_x, got_y);
		report(name, ok && got_x == want_x && got_y == want_y);

		snprintf(name, sizeof(name), "window %d: set shape", i);
		report(name, SDL_SetWindowShape(win[i], shape));
	}

	/* Native handles, needed for the platform shims (restacking, levels) */
	SDL_PropertiesID props = win[0] ? SDL_GetWindowProperties(win[0]) : 0;
	void *native = NULL;
	if (props) {
		native = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
		if (!native) native = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
		if (!native) native = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
		if (!native && SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0))
			native = (void *)1;	/* An X11 window is a number, not a pointer */
	}
	report("native window handle available", native != NULL);

	bool min_ok = false, restore_ok = false, raise_ok = false, moved = false;
	Uint64 start = SDL_GetTicks();
	int phase = 0;
	bool run = true;
	while (run) {
		SDL_Event e;
		while (SDL_PollEvent(&e))
			if (e.type == SDL_EVENT_QUIT) run = false;

		Uint64 t = SDL_GetTicks() - start;
		for (int i = 0; i < NWIN; i++) {
			if (!ren[i]) continue;
			SDL_SetRenderDrawColor(ren[i], col[i][0], col[i][1], col[i][2], 255);
			SDL_RenderClear(ren[i]);
			SDL_RenderPresent(ren[i]);
		}

		/* Timed sequence: raise the bottom window, move one, minimise and restore one */
		if (phase == 0 && t > 800 && win[0]) { raise_ok = SDL_RaiseWindow(win[0]); phase = 1; }
		if (phase == 1 && t > 1400 && win[1]) {
			int x = 0, y = 0;
			SDL_SetWindowPosition(win[1], 520, 260);
			SDL_SyncWindow(win[1]);
			SDL_GetWindowPosition(win[1], &x, &y);
			moved = (x == 520 && y == 260);
			phase = 2;
		}
		if (phase == 2 && t > 2000 && win[0]) { min_ok = SDL_MinimizeWindow(win[0]); phase = 3; }
		if (phase == 3 && t > 2800 && win[0]) { restore_ok = SDL_RestoreWindow(win[0]); phase = 4; }
		if (t > (Uint64)seconds * 1000) run = false;
		SDL_Delay(16);
	}

	report("raise without activating", raise_ok);
	report("move after show", moved);
	report("minimise", min_ok);
	report("restore", restore_ok);
	printf("%-44s %s\n", "place directly below a sibling", "not in SDL3 API: needs a platform shim");
	printf("%-44s %s\n", "input pass-through outside the shape", "not reported by SDL: check by hand");

	for (int i = 0; i < NWIN; i++) {
		if (ren[i]) SDL_DestroyRenderer(ren[i]);
		if (win[i]) SDL_DestroyWindow(win[i]);
	}
	SDL_DestroySurface(shape);
	SDL_Quit();
	printf("%d failure(s)\n", failures);
	return failures ? 1 : 0;
}
