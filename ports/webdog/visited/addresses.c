/*
 * Copyright 2026 The OSSys authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 *
 * NetSurf is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * \file
 * OSSys: the list under the address bar (addresses.h; what is in it comes from visited.c).
 *
 * What is typed goes to the bar as before (fbtk/text.c), and the list is made anew after it. The rest of the first match
 * is put after what was typed, selected, so that typing on replaces it and Return takes it: only when the address begins
 * with what was typed, and when a character was typed at the end (not on deleting or pasting), and not when what was
 * typed is a host in itself, which could otherwise not be gone to. The menu button in the bar shows a list too, of what
 * can be done with the addresses kept.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <libnsfb.h>
#include <libnsfb_plot.h>
#include <libnsfb_event.h>

#include "utils/nsurl.h"
#include "utils/nsoption.h"
#include "netsurf/browser_window.h"
#include "netsurf/plotters.h"

#include "framebuffer/gui.h"
#include "framebuffer/fbtk.h"
#include "framebuffer/font.h"
#include "framebuffer/framebuffer.h"
#include "framebuffer/image_data.h"
#include "framebuffer/fbtk/widget.h"
#include "netsurf/cookie_db.h"
#include "framebuffer/visited.h"
#include "framebuffer/addresses.h"

#define MOST 8

struct row {
	char *url;		/**< where it leads, or NULL for an entry of the menu */
	char *text, *title;
	enum act { NOTHING, ASK_CLEAR, CLEAR, KEEP, ASK_KEEP_NONE, KEEP_NONE, ASK_COOKIES, COOKIES } act; /**< the menu's */
};

struct addresses {
	struct gui_window *gw;
	fbtk_widget_t *list;
	fbtk_callback input, click, strip;	/**< the bar's own */
	struct row rows[MOST];
	int n, marked;				/**< -1: none, what was typed */
	bool menu;
	char *typed;				/**< what the user typed, without what was filled in */
	bool filled;				/**< the bar has the first match's rest after it */
	char *held;				/**< the window's address, not shown yet */
	int shift, ctrl;			/**< held, as the keys said */
};

static const char *bar_text(const struct addresses *a)
{
	const char *s = a->gw->url->u.text.text;

	return s != NULL ? s : "";
}

static void forget_rows(struct addresses *a)
{
	while (a->n > 0) {
		a->n--;
		free(a->rows[a->n].url);
		free(a->rows[a->n].text);
		free(a->rows[a->n].title);
		memset(&a->rows[a->n], 0, sizeof a->rows[a->n]);
	}
}

/** Shows the list with the rows it has now (none: takes it away); only what it covered no more is drawn of the page. */
static void show(struct addresses *a)
{
	fbtk_widget_t *l = a->list, *bar = a->gw->url;
	int was = l->mapped ? l->height : 0, now = a->n > 0 ? a->n * bar->height + 2 : 0;
	int most = a->gw->browser->height;

	if (now > most)
		now = most;
	if (now > 0) {
		l->x = fbtk_get_absx(bar);
		l->y = a->gw->browser->y;
		l->width = bar->width;
		l->height = now;
		l->mapped = true;
		fbtk_request_redraw(l);
	} else {
		l->mapped = false;
	}
	if (was > now)
		gui_page_uncovered(a->gw, now, was);
}

static void close_list(struct addresses *a)
{
	forget_rows(a);
	a->marked = -1;
	a->menu = a->filled = false;
	show(a);
}

/** An address as the list shows it: without https://, which goes without saying. */
static const char *shown_form(const char *url)
{
	return strncmp(url, "https://", 8) == 0 ? url + 8 : url;
}

/** Makes the list for what was typed. */
static void look(struct addresses *a, const char **rest)
{
	const struct visited *found[MOST];
	int i, n = visited_match(a->typed, found, MOST, rest);

	forget_rows(a);
	a->menu = false;
	for (i = 0; i < n; i++) {
		struct row *r = &a->rows[i];

		r->url = strdup(found[i]->url);
		r->text = strdup(shown_form(found[i]->url));
		r->title = strdup(found[i]->title);
		a->n = i + 1;
		if (r->url == NULL || r->text == NULL || r->title == NULL) {
			forget_rows(a);
			break;
		}
	}
	if (a->marked >= a->n)
		a->marked = a->n - 1;
}

/** Whether what was typed is the whole of the address's host. */
static bool whole_host(const char *typed, const char *rest)
{
	return (rest[0] == '/' || rest[0] == ':') && strchr(typed, '/') == NULL;
}

/** Something was typed (or pasted, or deleted); `fill`: a character, at the end. */
static void typed(struct addresses *a, bool fill)
{
	const char *rest = NULL;
	char *s = strdup(bar_text(a));

	if (s == NULL)
		return;
	free(a->typed);
	a->typed = s;
	a->marked = -1;
	a->filled = false;
	if (s[strspn(s, " ")] == '\0') {
		close_list(a);
		return;
	}
	look(a, &rest);
	if (fill && a->n > 0 && rest != NULL && rest[0] != '\0' && strcmp(rest, "/") != 0 && !whole_host(s, rest)) {
		char *whole = malloc(strlen(s) + strlen(rest) + 1);

		if (whole != NULL) {
			sprintf(whole, "%s%s", s, rest);
			fbtk_set_text_selected(a->gw->url, whole, (int)strlen(s));
			free(whole);
			a->filled = true;
		}
	}
	show(a);
}

/** Puts the mark on a row (-1: back to what was typed), and its address in the bar. */
static void mark(struct addresses *a, int row)
{
	a->marked = row;
	a->filled = false;
	if (!a->menu)
		fbtk_set_text_selected(a->gw->url, row >= 0 ? a->rows[row].url : a->typed != NULL ? a->typed : "", -1);
	fbtk_request_redraw(a->list);
}

static void go(struct addresses *a, const char *to)
{
	char *s = strdup(to);
	nsurl *url;

	close_list(a);
	free(a->held);
	a->held = NULL;
	if (s != NULL && nsurl_create(s, &url) == NSERROR_OK) {
		fbtk_set_text_selected(a->gw->url, s, -1);
		browser_window_navigate(a->gw->bw, url, NULL, BW_NAVIGATE_HISTORY | BW_NAVIGATE_USER, NULL, NULL, NULL);
		nsurl_unref(url);
	}
	free(s);
}

static void entry(struct addresses *a, enum act act, const char *text)
{
	a->rows[a->n].act = act;
	a->rows[a->n].text = strdup(text);
	if (a->rows[a->n].text != NULL)
		a->n++;
}

static void begin_menu(struct addresses *a)
{
	forget_rows(a);
	a->menu = true;
	a->filled = false;
	a->marked = -1;
}

static void show_menu(struct addresses *a)
{
	bool kept = visited_kept();

	begin_menu(a);
	entry(a, visited_count() > 0 ? ASK_CLEAR : NOTHING, visited_count() > 0 ? "Clear history..." : "Clear history (there is none)");
	if (!nsoption_bool(keep_addresses))
		entry(a, NOTHING, "Keep the addresses visited (WebDog's choices say no: keep_addresses:0)");
	else
		entry(a, !kept ? KEEP : visited_count() > 0 ? ASK_KEEP_NONE : KEEP_NONE,
			kept ? "\xe2\x9c\x93 Keep the addresses visited" : "Keep the addresses visited");
	entry(a, ASK_COOKIES, "Clear cookies...");
	show(a);
}

/** Asks, in the menu's place: what is to be done, and nothing. */
static void ask(struct addresses *a, enum act act, const char *before, const char *no)
{
	char line[200];
	int n = visited_count();

	begin_menu(a);
	snprintf(line, sizeof line, "%s the %d address%s kept of pages visited", before, n, n == 1 ? "" : "es");
	entry(a, act, line);
	entry(a, NOTHING, no);
	show(a);
}

static void choose(struct addresses *a, int row)
{
	enum act act = a->rows[row].act;

	if (!a->menu) {
		char *to = a->rows[row].url;

		a->rows[row].url = NULL;
		go(a, to);
		free(to);
		return;
	}
	close_list(a);
	switch (act) {
	case NOTHING:
		break;
	case ASK_CLEAR:
		ask(a, CLEAR, "Delete", "Cancel");
		break;
	case CLEAR:
		visited_clear();
		break;
	case KEEP:
		visited_keep(true);
		break;
	case ASK_KEEP_NONE:
		ask(a, KEEP_NONE, "Keep none from now on, and delete", "Cancel");
		break;
	case KEEP_NONE:
		visited_keep(false);
		break;
	case ASK_COOKIES:
		begin_menu(a);
		entry(a, COOKIES, "Delete all cookies: sites will no longer know you, and you will be signed out");
		entry(a, NOTHING, "Cancel");
		show(a);
		break;
	case COOKIES:
		urldb_clear_cookies();
		break;
	}
}

/** A key in the address bar. */
static int bar_input(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	struct addresses *a = cbi->context;
	bool down = cbi->event != NULL && cbi->event->type == NSFB_EVENT_KEY_DOWN;
	int key = cbi->event != NULL ? cbi->event->value.keycode : 0, len, ret;
	char *before;

	if (key == NSFB_KEY_LSHIFT || key == NSFB_KEY_RSHIFT)
		a->shift = down;
	if (key == NSFB_KEY_LCTRL || key == NSFB_KEY_RCTRL)
		a->ctrl = down;
	if (!down)
		return a->input(widget, cbi);

	switch (key) {
	case NSFB_KEY_DOWN:
	case NSFB_KEY_UP:
		if (a->n == 0) {
			const char *rest;

			if (key == NSFB_KEY_UP)
				return 0;
			free(a->typed);
			a->typed = strdup(bar_text(a));
			if (a->typed == NULL)
				return 0;
			look(a, &rest);
			show(a);
		}
		if (a->n > 0) {
			/* (Round, by way of what was typed.) */
			int to = a->marked + (key == NSFB_KEY_DOWN ? 1 : -1);

			mark(a, to >= a->n ? -1 : to < -1 ? a->n - 1 : to);
		}
		return 0;

	case NSFB_KEY_RETURN:
	case NSFB_KEY_KP_ENTER:
		if (a->n > 0 && (a->marked >= 0 || (a->filled && !a->menu))) {
			choose(a, a->marked >= 0 ? a->marked : 0);
			return 0;
		}
		close_list(a);
		free(a->held);
		a->held = NULL;
		if (key == NSFB_KEY_KP_ENTER)
			cbi->event->value.keycode = NSFB_KEY_RETURN;
		return a->input(widget, cbi);

	case NSFB_KEY_ESCAPE:
		if (a->n > 0) {
			if (!a->menu && (a->filled || a->marked >= 0))
				fbtk_set_text_selected(widget, a->typed, -1);
			close_list(a);
			return 0;
		}
		break;

	case NSFB_KEY_DELETE:
		if (a->shift && a->n > 0 && !a->menu && a->marked >= 0) {
			const char *rest;
			int row = a->marked;

			visited_remove(a->rows[row].url);
			look(a, &rest);
			show(a);
			mark(a, row < a->n ? row : a->n - 1);
			return 0;
		}
		break;
	}

	before = strdup(bar_text(a));
	len = widget->u.text.len;
	ret = a->input(widget, cbi);
	if (before != NULL && strcmp(before, bar_text(a)) != 0) {
		typed(a, key != NSFB_KEY_BACKSPACE && key != NSFB_KEY_DELETE && key != NSFB_KEY_INSERT && !a->ctrl &&
			widget->u.text.idx == widget->u.text.len);
	} else if (a->filled && (len != widget->u.text.len || widget->u.text.sel_end <= widget->u.text.sel_start)) {
		/* The caret was moved out of what was filled in: it is the user's now. */
		typed(a, false);
	}
	free(before);
	return ret;
}

static int bar_click(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	struct addresses *a = cbi->context;

	if (cbi->event != NULL && cbi->event->type == NSFB_EVENT_KEY_DOWN) {
		if (cbi->event->value.keycode == NSFB_KEY_MOUSE_3) {
			show_menu(a);
			return 0;
		}
		if (cbi->event->value.keycode == NSFB_KEY_MOUSE_1)
			close_list(a);
	}
	cbi->context = a->gw->bw;
	return a->click(widget, cbi);
}

/** The keyboard goes elsewhere: a click in the page, say. */
static int bar_strip(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	struct addresses *a = cbi->context;
	int ret = a->strip(widget, cbi);

	close_list(a);
	a->shift = a->ctrl = 0;
	if (a->held != NULL) {
		fbtk_set_text(widget, a->held);
		free(a->held);
		a->held = NULL;
	}
	return ret;
}

static int row_at(const struct addresses *a, int y)
{
	int row = (y - 1) / a->gw->url->height;

	return y >= 1 && row < a->n ? row : -1;
}

static int list_click(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	struct addresses *a = cbi->context;
	int row = row_at(a, cbi->y);

	if (cbi->event->type == NSFB_EVENT_KEY_DOWN && cbi->event->value.keycode == NSFB_KEY_MOUSE_1 && row >= 0)
		choose(a, row);
	return 0;
}

static int list_move(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	struct addresses *a = cbi->context;
	int row = row_at(a, cbi->y);

	framebuffer_set_cursor(&hand_image);
	/* (In the menu the mark follows the pointer; among addresses it is the keys', so that the bar keeps what is typed.) */
	if (a->menu && row >= 0 && row != a->marked)
		mark(a, row);
	return 0;
}

/** Draws the list, but only in `clip`. */
static void draw(struct addresses *a, nsfb_bbox_t *clip)
{
	fbtk_widget_t *bar = a->gw->url;
	nsfb_t *nsfb = fbtk_get_nsfb(a->list);
	struct redraw_context ctx = { .interactive = true, .background_images = true, .plot = &fb_plotters };
	plot_font_style_t style;
	nsfb_bbox_t all, was;
	int pad = bar->height / 6 + 1, high = bar->height - 2 * pad, i;
	uint32_t marked_bg, marked_fg;

	fbtk_get_bbox(a->list, &all);
	if (!nsfb_plot_get_clip(nsfb, &was) || !nsfb_plot_set_clip(nsfb, clip))
		return;
	fbtk_selection_colours(bar, &marked_bg, &marked_fg);
	style.family = PLOT_FONT_FAMILY_SANS_SERIF;
	style.size = high * 72 * PLOT_STYLE_SCALE / FBTK_DPI;
	style.weight = 400;
	style.flags = FONTF_NONE;
	nsfb_plot_rectangle_fill(nsfb, &all, 0xFF000000);
	for (i = 0; i < a->n; i++) {
		const struct row *r = &a->rows[i];
		nsfb_bbox_t box = { all.x0 + 1, all.y0 + 1 + i * bar->height, all.x1 - 1, all.y0 + 1 + (i + 1) * bar->height };
		nsfb_bbox_t in = box;
		int y = box.y0 + pad + (high * 3 + 2) / 4 + 1, wide = 0, room = (box.x1 - box.x0) * 6 / 10;

		if (box.y1 > all.y1 - 1)
			box.y1 = all.y1 - 1;
		if (box.y1 <= box.y0)
			break;
		style.background = i == a->marked ? marked_bg : bar->bg;
		style.foreground = i == a->marked ? marked_fg : bar->fg;
		nsfb_plot_rectangle_fill(nsfb, &box, style.background);
		fb_font_width(&style, r->text, strlen(r->text), &wide);
		if (r->title == NULL || r->title[0] == '\0')
			room = box.x1 - box.x0;
		else if (wide + 2 * pad < room)
			room = wide + 2 * pad;
		/* The address, and the title after it: each cut off at the end of its room. */
		in = box;
		in.x1 = box.x0 + room;
		if (in.x0 < clip->x0) in.x0 = clip->x0;
		if (in.y0 < clip->y0) in.y0 = clip->y0;
		if (in.x1 > clip->x1) in.x1 = clip->x1;
		if (in.y1 > clip->y1) in.y1 = clip->y1;
		if (in.x0 < in.x1 && in.y0 < in.y1 && nsfb_plot_set_clip(nsfb, &in))
			ctx.plot->text(&ctx, &style, box.x0 + pad, y, r->text, strlen(r->text));
		in.x0 = box.x0 + room > clip->x0 ? box.x0 + room : clip->x0;
		in.x1 = box.x1 < clip->x1 ? box.x1 : clip->x1;
		if (r->title != NULL && in.x0 < in.x1 && in.y0 < in.y1 && nsfb_plot_set_clip(nsfb, &in)) {
			if (i != a->marked)
				style.foreground = 0xFF606060;
			ctx.plot->text(&ctx, &style, box.x0 + room + pad, y, r->title, strlen(r->title));
		}
		nsfb_plot_set_clip(nsfb, clip);
	}
	nsfb_plot_set_clip(nsfb, &was);
}

static int list_redraw(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	struct addresses *a = cbi->context;
	nsfb_bbox_t box;

	fbtk_get_bbox(widget, &box);
	nsfb_claim(fbtk_get_nsfb(widget), &box);
	draw(a, &box);
	nsfb_update(fbtk_get_nsfb(widget), &box);
	return 0;
}

/* exported, documented in addresses.h */
void addresses_over_page(struct gui_window *gw, const nsfb_bbox_t *box)
{
	nsfb_bbox_t in;

	if (!addresses_shown(gw))
		return;
	fbtk_get_bbox(gw->addresses->list, &in);
	if (in.x0 < box->x0) in.x0 = box->x0;
	if (in.y0 < box->y0) in.y0 = box->y0;
	if (in.x1 > box->x1) in.x1 = box->x1;
	if (in.y1 > box->y1) in.y1 = box->y1;
	if (in.x0 < in.x1 && in.y0 < in.y1)
		draw(gw->addresses, &in);
}

/* exported, documented in addresses.h */
bool addresses_shown(const struct gui_window *gw)
{
	return gw->addresses != NULL && gw->addresses->list->mapped;
}

/* exported, documented in addresses.h */
void addresses_close(struct gui_window *gw)
{
	if (addresses_shown(gw))
		close_list(gw->addresses);
}

/* exported, documented in addresses.h */
bool addresses_hold(struct gui_window *gw, const char *url)
{
	struct addresses *a = gw->addresses;

	if (!addresses_shown(gw) || a->menu)
		return false;
	free(a->held);
	a->held = strdup(url);
	return true;
}

/* exported, documented in addresses.h */
void addresses_attach(struct gui_window *gw)
{
	struct addresses *a;

	if (gw->url == NULL || (a = calloc(1, sizeof *a)) == NULL)
		return;
	a->gw = gw;
	a->marked = -1;
	a->list = fbtk_create_user(gw->window, 0, gw->browser->y, 1, 1, NULL);
	if (a->list == NULL) {
		free(a);
		return;
	}
	a->list->mapped = false;
	fbtk_set_handler(a->list, FBTK_CBT_REDRAW, list_redraw, a);
	fbtk_set_handler(a->list, FBTK_CBT_CLICK, list_click, a);
	fbtk_set_handler(a->list, FBTK_CBT_POINTERMOVE, list_move, a);
	a->input = fbtk_set_handler(gw->url, FBTK_CBT_INPUT, bar_input, a);
	a->click = fbtk_set_handler(gw->url, FBTK_CBT_CLICK, bar_click, a);
	a->strip = fbtk_set_handler(gw->url, FBTK_CBT_STRIP_FOCUS, bar_strip, a);
	gw->addresses = a;
}

/* exported, documented in addresses.h */
void addresses_detach(struct gui_window *gw)
{
	struct addresses *a = gw->addresses;

	if (a == NULL)
		return;
	gw->addresses = NULL;
	forget_rows(a);
	free(a->typed);
	free(a->held);
	free(a);
}

/* exported, documented in addresses.h */
void addresses_ask(struct gui_window *gw)
{
	if (gw != NULL && gw->addresses != NULL && !nsoption_bool(keep_addresses) && visited_count() > 0)
		ask(gw->addresses, CLEAR, "WebDog's choices say to keep none: delete", "Leave them");
}
