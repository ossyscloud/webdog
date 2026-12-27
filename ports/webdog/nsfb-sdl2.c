/*
 * libnsfb's "sdl" surface on SDL 2, for OSSys (it replaces libnsfb's src/surface/sdl.c, which is
 * written for SDL 1.2). Written for OSSys after the structure of the original, which is
 * Copyright 2009 Vincent Sanders <vince@simtec.co.uk>, part of libnsfb, under the MIT licence;
 * this file is under the same licence.
 *
 * The framebuffer is the window's own surface (SDL_GetWindowSurface: on OSSys a pixel surface
 * shown in a desktop window, toolchains/ports/sdl2). Differences from the SDL 1.2 surface:
 *   - Drawing is collected, not presented at once: libnsfb's update calls widen one damaged
 *     rectangle, and it is presented when the program next looks for an event. (A present on
 *     OSSys waits for the one before it to be shown, and NetSurf updates many times a frame.)
 *   - The pointer is the desktop's own, with SDL's system cursors for NetSurf's shapes
 *     (nsfb_sdl2_pointer, called by the front end), not a picture drawn into the framebuffer.
 *   - Key codes: SDL 2's are SDL 1.2's for the printable keys; the others are mapped here.
 *   - The wheel is buttons 4 and 5, as SDL 1.2 had it; a resize of the window is NSFB_EVENT_RESIZE.
 *   - A wait with a timeout is SDL_WaitEventTimeout, not a timer thread.
 *   - Another thread may have a function called on the main thread (nsfb_sdl2_call: WebDog's workers).
 *   - The window taking the keyboard is counted in nsfb_sdl2_focus_gained (and returned as a
 *     timeout, so that the front end looks at once): the front end then asks the desktop's settings
 *     again.
 *   - On a dense screen the window is a high-density one (SDL_WINDOW_ALLOW_HIGHDPI, unless SDL's
 *     SDL_VIDEO_HIGHDPI_DISABLED is 1): its size and the pointer come in points (the desktop's pixels), and the
 *     framebuffer is its pixels, density times as many each way (nsfb_sdl2_density, which the front
 *     end reads to draw pages and its furniture that much larger). Positions and sizes are made
 *     pixels here. At a density of 1 they pass as they are.
 */

#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <SDL.h>

#include "libnsfb.h"
#include "libnsfb_event.h"
#include "libnsfb_plot.h"
#include "libnsfb_plot_util.h"

#include "nsfb.h"
#include "surface.h"
#include "plot.h"
#include "cursor.h"

static SDL_Window *window;
static bool damaged;
static nsfb_bbox_t damage;
static SDL_Cursor *cursors[6];
/* (Middle-button and wheel events that SDL 2 gives as their own kind are queued as two.) */
static nsfb_event_t pending;
static bool have_pending;
/* How many times the window has taken the keyboard (read by the front end). */
unsigned int nsfb_sdl2_focus_gained;
/* The window's pixels to each of its points (1 but on a dense screen). */
static float density = 1;

/* Whether the window has been asked to close or the program to quit: asked by the front end while a script, or a pass
 * of its scheduler, has run long, which then gives way. Nothing is taken from the queue: the desktop's events are only
 * moved into SDL's, where they are read in their order later, and nothing of the front end's runs meanwhile. */
int nsfb_sdl2_closing; /* (once it has said so) */
int nsfb_sdl2_close_pending(void)
{
	SDL_Event e[32];
	int n, i;

	if (nsfb_sdl2_closing)
		return 1;
	if (window == NULL)
		return 0;
	SDL_PumpEvents();
	if (SDL_PeepEvents(NULL, 0, SDL_PEEKEVENT, SDL_QUIT, SDL_QUIT) > 0)
		return nsfb_sdl2_closing = 1;
	n = SDL_PeepEvents(e, 32, SDL_PEEKEVENT, SDL_WINDOWEVENT, SDL_WINDOWEVENT);
	for (i = 0; i < n; i++)
		if (e[i].window.event == SDL_WINDOWEVENT_CLOSE)
			return nsfb_sdl2_closing = 1;
	return 0;
}

/* (WebDog's workers) A function to call on the main thread: any thread may ask, through SDL's event queue,
 * which wakes the main thread's wait; it is called when that thread next looks for events, and the wait
 * returns at once (as a timeout), so the front end runs what the function scheduled. 0 if asked. */
#define NSFB_SDL2_CALL 0x57444f47
int nsfb_sdl2_call(void (*fn)(void))
{
	SDL_Event e;
	SDL_zero(e);
	e.type = SDL_USEREVENT;
	e.user.code = NSFB_SDL2_CALL;
	e.user.data1 = (void *)fn;
	return SDL_PushEvent(&e) == 1 ? 0 : -1;
}

float nsfb_sdl2_density(void)
{
	return density;
}

/* A position in points as pixels. */
static int pixel_of(int v)
{
	return density == 1 ? v : (int)(v * density + 0.5f);
}
static nsfb_plotfn_copy_t *sw_copy;

/* The front end's pointer shapes, by number: 0 the arrow, 1 the hand, 2 the caret, 3 a menu,
 * 4 progress, 5 move. */
void nsfb_sdl2_pointer(int shape)
{
	static const SDL_SystemCursor kinds[6] = {
		SDL_SYSTEM_CURSOR_ARROW, SDL_SYSTEM_CURSOR_HAND, SDL_SYSTEM_CURSOR_IBEAM,
		SDL_SYSTEM_CURSOR_ARROW, SDL_SYSTEM_CURSOR_WAITARROW, SDL_SYSTEM_CURSOR_SIZEALL,
	};
	if (shape < 0 || shape > 5 || window == NULL)
		return;
	if (cursors[shape] == NULL)
		cursors[shape] = SDL_CreateSystemCursor(kinds[shape]);
	if (cursors[shape] != NULL)
		SDL_SetCursor(cursors[shape]);
}

static enum nsfb_key_code_e map_key(SDL_Keycode k)
{
	if (k >= 0 && k < 128)
		return (enum nsfb_key_code_e)k;
	switch (k) {
	case SDLK_KP_0: return NSFB_KEY_KP0;
	case SDLK_KP_1: return NSFB_KEY_KP1;
	case SDLK_KP_2: return NSFB_KEY_KP2;
	case SDLK_KP_3: return NSFB_KEY_KP3;
	case SDLK_KP_4: return NSFB_KEY_KP4;
	case SDLK_KP_5: return NSFB_KEY_KP5;
	case SDLK_KP_6: return NSFB_KEY_KP6;
	case SDLK_KP_7: return NSFB_KEY_KP7;
	case SDLK_KP_8: return NSFB_KEY_KP8;
	case SDLK_KP_9: return NSFB_KEY_KP9;
	case SDLK_KP_PERIOD: return NSFB_KEY_KP_PERIOD;
	case SDLK_KP_DIVIDE: return NSFB_KEY_KP_DIVIDE;
	case SDLK_KP_MULTIPLY: return NSFB_KEY_KP_MULTIPLY;
	case SDLK_KP_MINUS: return NSFB_KEY_KP_MINUS;
	case SDLK_KP_PLUS: return NSFB_KEY_KP_PLUS;
	case SDLK_KP_ENTER: return NSFB_KEY_RETURN;
	case SDLK_KP_EQUALS: return NSFB_KEY_KP_EQUALS;
	case SDLK_UP: return NSFB_KEY_UP;
	case SDLK_DOWN: return NSFB_KEY_DOWN;
	case SDLK_RIGHT: return NSFB_KEY_RIGHT;
	case SDLK_LEFT: return NSFB_KEY_LEFT;
	case SDLK_INSERT: return NSFB_KEY_INSERT;
	case SDLK_HOME: return NSFB_KEY_HOME;
	case SDLK_END: return NSFB_KEY_END;
	case SDLK_PAGEUP: return NSFB_KEY_PAGEUP;
	case SDLK_PAGEDOWN: return NSFB_KEY_PAGEDOWN;
	case SDLK_F1: return NSFB_KEY_F1;
	case SDLK_F2: return NSFB_KEY_F2;
	case SDLK_F3: return NSFB_KEY_F3;
	case SDLK_F4: return NSFB_KEY_F4;
	case SDLK_F5: return NSFB_KEY_F5;
	case SDLK_F6: return NSFB_KEY_F6;
	case SDLK_F7: return NSFB_KEY_F7;
	case SDLK_F8: return NSFB_KEY_F8;
	case SDLK_F9: return NSFB_KEY_F9;
	case SDLK_F10: return NSFB_KEY_F10;
	case SDLK_F11: return NSFB_KEY_F11;
	case SDLK_F12: return NSFB_KEY_F12;
	case SDLK_F13: return NSFB_KEY_F13;
	case SDLK_F14: return NSFB_KEY_F14;
	case SDLK_F15: return NSFB_KEY_F15;
	case SDLK_NUMLOCKCLEAR: return NSFB_KEY_NUMLOCK;
	case SDLK_CAPSLOCK: return NSFB_KEY_CAPSLOCK;
	case SDLK_SCROLLLOCK: return NSFB_KEY_SCROLLOCK;
	case SDLK_RSHIFT: return NSFB_KEY_RSHIFT;
	case SDLK_LSHIFT: return NSFB_KEY_LSHIFT;
	case SDLK_RCTRL: return NSFB_KEY_RCTRL;
	case SDLK_LCTRL: return NSFB_KEY_LCTRL;
	case SDLK_RALT: return NSFB_KEY_RALT;
	case SDLK_LALT: return NSFB_KEY_LALT;
	case SDLK_RGUI: return NSFB_KEY_RSUPER;
	case SDLK_LGUI: return NSFB_KEY_LSUPER;
	case SDLK_MODE: return NSFB_KEY_MODE;
	case SDLK_HELP: return NSFB_KEY_HELP;
	case SDLK_PRINTSCREEN: return NSFB_KEY_PRINT;
	case SDLK_SYSREQ: return NSFB_KEY_SYSREQ;
	case SDLK_PAUSE: return NSFB_KEY_PAUSE;
	case SDLK_MENU: return NSFB_KEY_MENU;
	case SDLK_POWER: return NSFB_KEY_POWER;
	case SDLK_UNDO: return NSFB_KEY_UNDO;
	default: return NSFB_KEY_UNKNOWN;
	}
}

static void add_damage(const nsfb_bbox_t *box)
{
	if (!damaged) {
		damage = *box;
		damaged = true;
	} else {
		nsfb_plot_add_rect(&damage, box, &damage);
	}
}

/* Presents what was drawn since the last present. */
static void present(nsfb_t *nsfb)
{
	nsfb_bbox_t all = { 0, 0, nsfb->width, nsfb->height };
	SDL_Rect r;

	if (!damaged || window == NULL)
		return;
	damaged = false;
	if (!nsfb_plot_clip(&all, &damage))
		return;
	r.x = damage.x0;
	r.y = damage.y0;
	r.w = damage.x1 - damage.x0;
	r.h = damage.y1 - damage.y0;
	if (r.w > 0 && r.h > 0) {
		/* (WEBDOG_MEDIA_STATS=N, as media.c's stages: what presents cost, said about every N seconds while there
		 * are any, on the standard error: how many, their mean and longest milliseconds (the copy to the window's
		 * surface, and the wait for the frame before to be taken), and the pixels of each on average. Unset or 0,
		 * one test of a number.) */
		static int every = -1;
		static unsigned n;
		static double sum, max, px;
		static Uint32 said;
		Uint64 t0;
		if (every < 0) {
			const char *e = getenv("WEBDOG_MEDIA_STATS");
			every = e != NULL && atoi(e) > 0 ? atoi(e) : 0;
		}
		if (every == 0) {
			SDL_UpdateWindowSurfaceRects(window, &r, 1);
			return;
		}
		t0 = SDL_GetPerformanceCounter();
		SDL_UpdateWindowSurfaceRects(window, &r, 1);
		{
			double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1e3 / (double)SDL_GetPerformanceFrequency();
			Uint32 now = SDL_GetTicks();
			n++;
			sum += ms;
			px += (double)r.w * r.h;
			if (ms > max)
				max = ms;
			if (said == 0)
				said = now;
			if (now - said >= (Uint32)every * 1000) {
				fprintf(stderr, "present-stats: presents=%u ms=%.2f/%.1f pixels=%.0f\n", n, sum / n, max, px / n);
				n = 0;
				sum = max = px = 0;
				said = now;
			}
		}
	}
}

/* A copy within the framebuffer (a scroll) is the software plotters' own, and damages where it lands. */
static bool copy_and_damage(nsfb_t *nsfb, nsfb_bbox_t *srcbox, nsfb_bbox_t *dstbox)
{
	bool done = sw_copy(nsfb, srcbox, dstbox);
	add_damage(dstbox);
	return done;
}

static void plotters(nsfb_t *nsfb)
{
	select_plotters(nsfb);
	if (nsfb->plotter_fns->copy != copy_and_damage) {
		sw_copy = nsfb->plotter_fns->copy;
		nsfb->plotter_fns->copy = copy_and_damage;
	}
}

/* Takes the window's surface (again, after a resize) as the framebuffer. */
static int take_surface(nsfb_t *nsfb)
{
	SDL_Surface *s = SDL_GetWindowSurface(window);
	enum nsfb_format_e fmt;

	if (s == NULL) {
		fprintf(stderr, "netsurf: no window surface: %s\n", SDL_GetError());
		return -1;
	}
	if (s->format->BitsPerPixel != 32) {
		fprintf(stderr, "netsurf: the window's surface is not 32 bits a pixel\n");
		return -1;
	}
	fmt = s->format->Rshift == 0 ? NSFB_FMT_XBGR8888 : NSFB_FMT_XRGB8888;
	nsfb->width = s->w;
	nsfb->height = s->h;
	if (fmt != nsfb->format) {
		nsfb->format = fmt;
		plotters(nsfb);
	}
	nsfb->surface_priv = s;
	nsfb->ptr = s->pixels;
	nsfb->linelen = s->pitch;
	return 0;
}

static int sdl2_set_geometry(nsfb_t *nsfb, int width, int height, enum nsfb_format_e format)
{
	int w, h;

	nsfb->width = width;
	nsfb->height = height;
	nsfb->format = format;
	plotters(nsfb);

	if (window == NULL)
		return 0; /* (before initialise: the window is made with this size) */

	SDL_GetWindowSizeInPixels(window, &w, &h);
	if (w != width || h != height)
		SDL_SetWindowSize(window, density == 1 ? width : (int)(width / density + 0.5f),
			density == 1 ? height : (int)(height / density + 0.5f));
	damaged = false;
	if (take_surface(nsfb) != 0)
		return -1;
	{
		nsfb_bbox_t all = { 0, 0, nsfb->width, nsfb->height };
		add_damage(&all);
	}
	return 0;
}

static int sdl2_initialise(nsfb_t *nsfb)
{
	int w, h, pw, ph;

	if (window != NULL || nsfb->bpp != 32)
		return -1;

	SDL_SetMainReady();
	if (SDL_Init(SDL_INIT_VIDEO) < 0) {
		fprintf(stderr, "netsurf: SDL: %s\n", SDL_GetError());
		return -1;
	}
	window = SDL_CreateWindow(getenv("WEBDOG_TITLE") ? getenv("WEBDOG_TITLE") : "WebDog",
		SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, nsfb->width, nsfb->height,
		SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
	if (window == NULL) {
		fprintf(stderr, "netsurf: SDL: %s\n", SDL_GetError());
		return -1;
	}
	/* (The size asked for is in points: the framebuffer is the window's pixels.) */
	SDL_GetWindowSize(window, &w, &h);
	SDL_GetWindowSizeInPixels(window, &pw, &ph);
	if (w > 0 && pw > w)
		density = (float)pw / (float)w;
	SDL_ShowCursor(SDL_ENABLE);
	if (take_surface(nsfb) != 0)
		return -1;
	return 0;
}

static int sdl2_finalise(nsfb_t *nsfb)
{
	(void)nsfb;
	if (window != NULL)
		SDL_DestroyWindow(window);
	window = NULL;
	SDL_Quit();
	return 0;
}

static enum nsfb_key_code_e mouse_button(Uint8 b)
{
	switch (b) {
	case SDL_BUTTON_LEFT: return NSFB_KEY_MOUSE_1;
	case SDL_BUTTON_MIDDLE: return NSFB_KEY_MOUSE_2;
	case SDL_BUTTON_RIGHT: return NSFB_KEY_MOUSE_3;
	default: return NSFB_KEY_UNKNOWN;
	}
}

/* Translates one SDL event; false if it means nothing to libnsfb. */
static bool translate(nsfb_t *nsfb, const SDL_Event *e, nsfb_event_t *event)
{
	event->type = NSFB_EVENT_NONE;
	switch (e->type) {
	case SDL_KEYDOWN:
	case SDL_KEYUP:
		event->type = e->type == SDL_KEYDOWN ? NSFB_EVENT_KEY_DOWN : NSFB_EVENT_KEY_UP;
		event->value.keycode = map_key(e->key.keysym.sym);
		return event->value.keycode != NSFB_KEY_UNKNOWN;

	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
		event->type = e->type == SDL_MOUSEBUTTONDOWN ? NSFB_EVENT_KEY_DOWN : NSFB_EVENT_KEY_UP;
		event->value.keycode = mouse_button(e->button.button);
		return event->value.keycode != NSFB_KEY_UNKNOWN;

	case SDL_MOUSEWHEEL: {
		int y = e->wheel.y;
		if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
			y = -y;
		if (y == 0)
			return false;
		/* A wheel notch is a press and a release of button 4 (up) or 5 (down), as on SDL 1.2. */
		event->type = NSFB_EVENT_KEY_DOWN;
		event->value.keycode = y > 0 ? NSFB_KEY_MOUSE_4 : NSFB_KEY_MOUSE_5;
		pending.type = NSFB_EVENT_KEY_UP;
		pending.value.keycode = event->value.keycode;
		have_pending = true;
		return true;
	}

	case SDL_MOUSEMOTION:
		event->type = NSFB_EVENT_MOVE_ABSOLUTE;
		event->value.vector.x = pixel_of(e->motion.x);
		event->value.vector.y = pixel_of(e->motion.y);
		event->value.vector.z = 0;
		return true;

	case SDL_QUIT:
		event->type = NSFB_EVENT_CONTROL;
		event->value.controlcode = NSFB_CONTROL_QUIT;
		return true;

	case SDL_USEREVENT:
		/* (nsfb_sdl2_call) */
		if (e->user.code != NSFB_SDL2_CALL || e->user.data1 == NULL)
			return false;
		((void (*)(void))e->user.data1)();
		event->type = NSFB_EVENT_CONTROL;
		event->value.controlcode = NSFB_CONTROL_TIMEOUT;
		return true;

	case SDL_WINDOWEVENT:
		if (e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
			int w = e->window.data1, h = e->window.data2;
			if (density != 1)
				SDL_GetWindowSizeInPixels(window, &w, &h);
			if (w == nsfb->width && h == nsfb->height)
				return false;
			event->type = NSFB_EVENT_RESIZE;
			event->value.resize.w = w;
			event->value.resize.h = h;
			return true;
		}
		if (e->window.event == SDL_WINDOWEVENT_EXPOSED) {
			nsfb_bbox_t all = { 0, 0, nsfb->width, nsfb->height };
			add_damage(&all);
			present(nsfb);
		}
		if (e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
			nsfb_sdl2_focus_gained++;
			event->type = NSFB_EVENT_CONTROL;
			event->value.controlcode = NSFB_CONTROL_TIMEOUT;
			return true;
		}
		if (e->window.event == SDL_WINDOWEVENT_CLOSE) {
			event->type = NSFB_EVENT_CONTROL;
			event->value.controlcode = NSFB_CONTROL_QUIT;
			return true;
		}
		return false;

	default:
		return false;
	}
}

static bool sdl2_input(nsfb_t *nsfb, nsfb_event_t *event, int timeout)
{
	SDL_Event e;
	Uint32 until = timeout > 0 ? SDL_GetTicks() + (Uint32)timeout : 0;

	present(nsfb);
	if (have_pending) {
		*event = pending;
		have_pending = false;
		return true;
	}
	for (;;) {
		int got;
		if (timeout == 0) {
			got = SDL_PollEvent(&e);
		} else if (timeout < 0) {
			got = SDL_WaitEvent(&e);
		} else {
			Uint32 now = SDL_GetTicks();
			int left = SDL_TICKS_PASSED(now, until) ? 0 : (int)(until - now);
			got = left > 0 ? SDL_WaitEventTimeout(&e, left) : SDL_PollEvent(&e);
		}
		if (!got) {
			if (timeout > 0) {
				event->type = NSFB_EVENT_CONTROL;
				event->value.controlcode = NSFB_CONTROL_TIMEOUT;
				return true;
			}
			return false;
		}
		if (translate(nsfb, &e, event))
			return true;
		/* (An event of no meaning here: look again, until the time is out.) */
	}
}

static int sdl2_claim(nsfb_t *nsfb, nsfb_bbox_t *box)
{
	(void)nsfb;
	(void)box;
	return 0;
}

static int sdl2_cursor(nsfb_t *nsfb, struct nsfb_cursor_s *cursor)
{
	/* (The desktop draws the pointer: nothing is plotted into the framebuffer.) */
	(void)nsfb;
	if (cursor != NULL)
		cursor->plotted = false;
	return true;
}

static int sdl2_update(nsfb_t *nsfb, nsfb_bbox_t *box)
{
	(void)nsfb;
	add_damage(box);
	return 0;
}

const nsfb_surface_rtns_t sdl_rtns = {
	.initialise = sdl2_initialise,
	.finalise = sdl2_finalise,
	.input = sdl2_input,
	.claim = sdl2_claim,
	.update = sdl2_update,
	.cursor = sdl2_cursor,
	.geometry = sdl2_set_geometry,
};

NSFB_SURFACE_DEF(sdl, NSFB_SURFACE_SDL, &sdl_rtns)
