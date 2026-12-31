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
 * The user's input as DOM events (OSSys): see webinput.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dom/dom.h>
#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/utf8.h"
#include "netsurf/keypress.h"
#include "netsurf/misc.h"
#include "netsurf/window.h"
#include "netsurf/content.h"
#include "netsurf/mouse.h"
#include "netsurf/browser_window.h"
#include "desktop/gui_internal.h"
#include "desktop/browser_private.h"
#include "desktop/scrollbar.h"
#include "content/content_protected.h"
#include "content/hlcache.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_construct.h"
#include "html/form_internal.h"
#include "desktop/textarea.h"
#include "html/media.h"
#include "html/webinput.h"
#include "html/shadow.h"
#include "html/webstate.h"
#include "javascript/duktape/ossys_scripts.h"
#include "html/html_layer.h"
#include <libcss/libcss.h>

/* ---- dispatching ----------------------------------------------------------- */

/* The details of the events being dispatched (innermost last). */
static const struct html_input_details *stack[16];
static int depth;

const struct html_input_details *html_input_current(void)
{
	return depth > 0 ? stack[depth - 1] : NULL;
}

/* Dispatches an event of d's type at target; false if its default was prevented. */
static bool fire(struct dom_node *target, const struct html_input_details *d, bool bubbles, bool cancelable)
{
	dom_string *type = NULL;
	dom_event *evt = NULL;
	bool result = true;
	if (target == NULL || depth == (int)(sizeof stack / sizeof stack[0])) return true;
	if (dom_string_create((const uint8_t *)d->type, strlen(d->type), &type) != DOM_NO_ERR) return true;
	if (dom_event_create(&evt) != DOM_NO_ERR) { dom_string_unref(type); return true; }
	if (dom_event_init(evt, type, bubbles, cancelable) == DOM_NO_ERR) {
		stack[depth++] = d;
		if (dom_event_target_dispatch_event(target, evt, &result) != DOM_NO_ERR) result = true;
		depth--;
	}
	dom_event_unref(evt);
	dom_string_unref(type);
	return result;
}

/* ---- per document ------------------------------------------------------------ */

struct state {
	struct html_content *html;
	struct dom_node *hover; /* the element under the pointer (a reference) */
	int buttons; /* those held, as MouseEvent.buttons has them */
	bool prevented; /* a script prevented the default of the last button press */
	struct dom_node *pressed, *clicked; /* where the button went down; what holds that and where it went up: the click's */
	/* the text field with the keyboard while the box tree is built again (a reference), and its caret */
	struct dom_node *refocus;
	int refocus_caret;
	struct state *next;
};
static struct state *states;

static struct state *state_of(struct html_content *html, bool make)
{
	for (struct state *s = states; s != NULL; s = s->next)
		if (s->html == html) return s;
	if (!make) return NULL;
	struct state *s = calloc(1, sizeof *s);
	if (s == NULL) return NULL;
	s->html = html;
	s->next = states;
	states = s;
	return s;
}

/* Events whose dispatch waits until NetSurf has finished what made them (input, change, focus...): a script
 * that changes a field's value as it is told the user changed it must not find the field half way through. */
struct queued {
	struct html_content *html;
	struct dom_node *target; /* a reference */
	struct html_input_details d;
	char type[16], data[8];
	bool bubbles;
	struct queued *next;
};
static struct queued *queue, **queue_end = &queue;
static bool flush_scheduled;

static void flush(void *pw);

static void enqueue(struct html_content *html, struct dom_node *target, const char *type, int kind, bool bubbles,
		struct dom_node *related, const char *input_type, const char *data)
{
	if (target == NULL) return;
	struct queued *q = calloc(1, sizeof *q);
	if (q == NULL) return;
	q->html = html;
	q->target = dom_node_ref(target);
	snprintf(q->type, sizeof q->type, "%s", type);
	q->d.type = q->type;
	q->d.kind = kind;
	q->d.related = related != NULL ? dom_node_ref(related) : NULL;
	q->d.input_type = input_type;
	if (data != NULL) { snprintf(q->data, sizeof q->data, "%s", data); q->d.data = q->data; }
	q->bubbles = bubbles;
	*queue_end = q;
	queue_end = &q->next;
	if (!flush_scheduled) {
		/* (Dispatched at the end of the mouse action or key press that made them, or else soon.) */
		flush_scheduled = true;
		guit->misc->schedule(0, flush, NULL);
	}
}

static void flush(void *pw)
{
	(void)pw;
	flush_scheduled = false;
	while (queue != NULL) {
		struct queued *q = queue;
		queue = q->next;
		if (queue == NULL) queue_end = &queue;
		/* (a control that failed its constraints, given focus after the mouse action or key press: html_input_submit) */
		if (strcmp(q->type, "(focus)") == 0) html_state_focus(q->html, q->target, true);
		else fire(q->target, &q->d, q->bubbles, false);
		dom_node_unref(q->target);
		if (q->d.related != NULL) dom_node_unref(q->d.related);
		free(q);
	}
}

/* Drops a document's waiting events (it is going). */
static void unqueue(struct html_content *html)
{
	struct queued **p = &queue;
	while (*p != NULL) {
		struct queued *q = *p;
		if (q->html == html) {
			*p = q->next;
			dom_node_unref(q->target);
			if (q->d.related != NULL) dom_node_unref(q->d.related);
			free(q);
		} else {
			p = &q->next;
		}
	}
	queue_end = &queue;
	while (*queue_end != NULL) queue_end = &(*queue_end)->next;
}

/* The element a text field's change was last made in by the user (a reference): its change event is due. */
static struct dom_node *changed;

/* The element the last click went to (a reference), if the pointer's and heard by scripts, and its document. */
static struct dom_node *went;
static struct html_content *went_in;
static bool went_still; /* it is what is under the pointer as the click comes, too */

void html_input_destroy(struct html_content *html)
{
	for (struct state **p = &states; *p != NULL; p = &(*p)->next)
		if ((*p)->html == html) {
			struct state *s = *p;
			*p = s->next;
			if (s->hover != NULL) dom_node_unref(s->hover);
			if (s->refocus != NULL) dom_node_unref(s->refocus);
			if (s->pressed != NULL) dom_node_unref(s->pressed);
			if (s->clicked != NULL) dom_node_unref(s->clicked);
			free(s);
			break;
		}
	if (went != NULL && went_in == html) { dom_node_unref(went); went = NULL; }
	unqueue(html);
	html_state_destroy(html);
}

/* ---- the pointer ------------------------------------------------------------- */

static unsigned front_mods; /* the modifiers held, as the front end last said */

/* The window's scroll offset (where the document is in it). */
static void scroll_of(struct html_content *html, int *sx, int *sy)
{
	struct browser_window *bw = html->bw;
	*sx = *sy = 0;
	if (bw == NULL) return;
	if (bw->window != NULL) {
		guit->window->get_scroll(bw->window, sx, sy);
	} else {
		*sx = bw->scroll_x != NULL ? scrollbar_get_offset(bw->scroll_x) : 0;
		*sy = bw->scroll_y != NULL ? scrollbar_get_offset(bw->scroll_y) : 0;
	}
	float scale = bw->scale > 0 ? bw->scale : 1;
	*sx /= scale;
	*sy /= scale;
}

static bool is_element(struct dom_node *n)
{
	dom_node_type t;
	return n != NULL && dom_node_get_node_type(n, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE;
}

static struct dom_node *parent_of(struct dom_node *n)
{
	struct dom_node *up = NULL;
	if (dom_node_get_parent_node(n, &up) != DOM_NO_ERR) return NULL;
	if (up != NULL) dom_node_unref(up); /* (held by the tree) */
	return up;
}

/* The element n is, or is in (not a reference); NULL if none. */
static struct dom_node *element_of(struct dom_node *n)
{
	while (n != NULL && !is_element(n)) n = parent_of(n);
	return n;
}

/* The element under the pointer (not a reference), or NULL; *frame is set when it is a frame's, whose own
 * document hears the pointer. */
static struct dom_node *element_at(struct html_content *html, int x, int y, bool *frame)
{
	*frame = false;
	if (html->layout == NULL) return NULL;
	struct box *in = NULL;
	struct dom_node *n = element_of(html_layer_node_at(html, x, y, &in));
	if (in != NULL) *frame = true;
	if (n == NULL) n = element_of(html->layout->node);
	return n;
}

static void mouse_details(struct html_content *html, struct html_input_details *d, const char *type, int x, int y)
{
	int sx, sy;
	memset(d, 0, sizeof *d);
	d->type = type;
	d->kind = 1;
	scroll_of(html, &sx, &sy);
	d->page_x = x;
	d->page_y = y;
	d->client_x = x - sx;
	d->client_y = y - sy;
	d->mods = front_mods;
}

/* Fires the pointer event and its mouse event ("pointer"/"mouse" + what). */
static bool fire_both(struct dom_node *target, struct html_input_details *d, const char *what, bool bubbles, bool cancelable)
{
	char type[24];
	snprintf(type, sizeof type, "pointer%s", what);
	d->type = type;
	bool ok = fire(target, d, bubbles, cancelable);
	snprintf(type, sizeof type, "mouse%s", what);
	d->type = type;
	/* (A pointerdown whose default was prevented has no mouse events after it: a browser's rule we keep
	 * only for the down itself.) */
	if (ok || strcmp(what, "down") != 0) ok = fire(target, d, bubbles, cancelable) && ok;
	d->type = NULL;
	return ok;
}

static bool contains(struct dom_node *outer, struct dom_node *n)
{
	for (; n != NULL; n = parent_of(n)) if (n == outer) return true;
	return false;
}

/* The pointer went from one element to another: out, leave, over, enter. */
static void hover(struct html_content *html, struct state *s, struct dom_node *to, int x, int y)
{
	struct dom_node *from = s->hover;
	struct html_input_details d;
	if (from == to) return;
	if (from != NULL) {
		/* (One no longer in the document hears nothing.) */
		bool in = contains(html->document ? (struct dom_node *)html->document : NULL, from);
		if (in) {
			mouse_details(html, &d, NULL, x, y);
			d.related = to;
			fire_both(from, &d, "out", true, true);
			for (struct dom_node *n = from; n != NULL && is_element(n) && !contains(n, to); n = parent_of(n)) {
				mouse_details(html, &d, NULL, x, y);
				d.related = to;
				fire_both(n, &d, "leave", false, false);
			}
		}
	}
	s->hover = to != NULL ? dom_node_ref(to) : NULL;
	if (to != NULL) {
		mouse_details(html, &d, NULL, x, y);
		d.related = from;
		fire_both(to, &d, "over", true, true);
		/* (enter: from the outermost element the pointer came into, down to this one) */
		struct dom_node *chain[256];
		int n = 0;
		for (struct dom_node *e = to; e != NULL && is_element(e) && n < 256 && (from == NULL || !contains(e, from)); e = parent_of(e)) chain[n++] = e;
		while (n-- > 0) {
			mouse_details(html, &d, NULL, x, y);
			d.related = from;
			fire_both(chain[n], &d, "enter", false, false);
		}
	}
	if (from != NULL) dom_node_unref(from);
}

/* As contains and parent_of, on from a shadow tree through its host. */
static struct dom_node *holder_of(struct dom_node *n)
{
	struct dom_node *up = parent_of(n);
	return up != NULL ? up : shadow_host_of(n);
}
static bool holds(struct dom_node *outer, struct dom_node *n)
{
	for (; n != NULL; n = holder_of(n)) if (n == outer) return true;
	return false;
}

bool html_input_mouse(struct html_content *html, browser_mouse_state mouse, int x, int y)
{
	/* (A click the keyboard made, html/webstate.c: the pointer did nothing.) */
	if (html->layout == NULL || html->document == NULL || html_state_synthetic()) return true;
	/* (The element under the pointer is the one :hover matches and the one scripts hear of: the same.) */
	bool js = html->jsthread != NULL;
	struct state *s = js ? state_of(html, true) : NULL;
	if (js && s == NULL) return true;
	bool frame, ours = true;
	struct html_input_details d;
	if (mouse & BROWSER_MOUSE_LEAVE) {
		html_state_pointer(html, NULL, false, true);
		if (js) hover(html, s, NULL, x, y);
		return true;
	}
	struct dom_node *at = element_at(html, x, y, &frame);
	if (frame) {
		/* (The frame's own document hears it; here, only that the pointer left what it was over.) */
		html_state_pointer(html, at, false, true);
		if (js) hover(html, s, at, x, y);
		return true;
	}
	if (at == NULL) return true;
	dom_node_ref(at); /* (held while scripts run) */
	html_state_pointer(html, at, (mouse & BROWSER_MOUSE_PRESS_1) != 0,
			!(mouse & (BROWSER_MOUSE_PRESS_1 | BROWSER_MOUSE_HOLDING_1 | BROWSER_MOUSE_DRAG_1)));
	if (!js) { dom_node_unref(at); return true; }
	hover(html, s, at, x, y);
	int clicks = (mouse & (BROWSER_MOUSE_DOUBLE_CLICK | BROWSER_MOUSE_TRIPLE_CLICK)) ? 2 : 1;
	if (mouse & (BROWSER_MOUSE_PRESS_1 | BROWSER_MOUSE_PRESS_2)) {
		int second = (mouse & BROWSER_MOUSE_PRESS_2) != 0;
		s->buttons |= second ? 2 : 1;
		mouse_details(html, &d, NULL, x, y);
		d.button = second ? 2 : 0;
		d.buttons = s->buttons;
		d.detail = clicks;
		if (s->pressed != NULL) dom_node_unref(s->pressed);
		s->pressed = dom_node_ref(at);
		s->prevented = !fire_both(at, &d, "down", true, true);
	} else if (mouse & (BROWSER_MOUSE_CLICK_1 | BROWSER_MOUSE_CLICK_2)) {
		int second = (mouse & BROWSER_MOUSE_CLICK_2) != 0;
		s->buttons &= ~(second ? 2 : 1);
		mouse_details(html, &d, NULL, x, y);
		d.button = second ? 2 : 0;
		d.buttons = s->buttons;
		d.detail = clicks;
		/* (The click is the innermost element's that holds both ends of it, found now: what these events' listeners
		 * change of the page, and boxes not built again yet, do not send it elsewhere.) */
		struct dom_node *both = s->pressed;
		while (both != NULL && (!is_element(both) || !holds(both, at))) both = holder_of(both);
		if (s->clicked != NULL) dom_node_unref(s->clicked);
		s->clicked = both != NULL ? dom_node_ref(both) : NULL;
		if (s->pressed != NULL) dom_node_unref(s->pressed);
		s->pressed = NULL;
		fire_both(at, &d, "up", true, true);
	} else if (mouse & (BROWSER_MOUSE_DRAG_1 | BROWSER_MOUSE_DRAG_2)) {
		/* (A drag begins: nothing new for scripts. If one prevented the default of the press it began
		 * with, the drag is the script's own, and nothing of ours, a selection or the page moved, begins.) */
		ours = !s->prevented;
	} else {
		int held = ((mouse & BROWSER_MOUSE_HOLDING_1) ? 1 : 0) | ((mouse & BROWSER_MOUSE_HOLDING_2) ? 2 : 0);
		/* (A drag ended: its button went up.) */
		for (int b = 1; b <= 2; b++) {
			if ((s->buttons & b) && !(held & b)) {
				s->buttons &= ~b;
				mouse_details(html, &d, NULL, x, y);
				d.button = b == 2 ? 2 : 0;
				d.buttons = s->buttons;
				d.detail = 1;
				fire_both(at, &d, "up", true, true);
			}
		}
		mouse_details(html, &d, NULL, x, y);
		d.buttons = s->buttons | held;
		fire_both(at, &d, "move", true, true);
	}
	dom_node_unref(at);
	return ours;
}

void html_input_track(struct browser_window *bw, browser_mouse_state mouse, int x, int y)
{
	if (bw == NULL || bw->current_content == NULL || content_get_type(bw->current_content) != CONTENT_HTML) return;
	html_input_mouse((struct html_content *)hlcache_handle_get_content(bw->current_content), mouse, x, y);
}

/* The control a click ticked (before its click event), and its document; for a radio button, the one its group had
 * checked before (a reference, or NULL). */
static struct form_control *toggled;
static struct dom_node *toggled_prev;

static dom_string *attribute(struct dom_node *n, const char *name)
{
	dom_string *k = NULL, *v = NULL;
	if (dom_string_create((const uint8_t *)name, strlen(name), &k) != DOM_NO_ERR) return NULL;
	if (dom_element_get_attribute(n, k, &v) != DOM_NO_ERR) v = NULL;
	dom_string_unref(k);
	return v;
}

bool html_input_click_link(struct html_content *html, struct nsurl **url, char **target, struct dom_node **node)
{
	*url = NULL;
	*target = NULL;
	*node = NULL;
	bool still = went_still;
	if (went == NULL || went_in != html) return false;
	for (struct dom_node *n = went; n != NULL; n = holder_of(n)) {
		dom_string *name = NULL, *v;
		bool a = false;
		if (!is_element(n)) continue;
		if (dom_node_get_node_name(n, &name) == DOM_NO_ERR && name != NULL) {
			a = strcasecmp(dom_string_data(name), "a") == 0;
			dom_string_unref(name);
		}
		if (a) still = false;
		if (!a || (v = attribute(n, "href")) == NULL) continue;
		if (!box_extract_link(html, v, html->base_url, url)) *url = NULL;
		dom_string_unref(v);
		if ((v = attribute(n, "target")) != NULL) {
			if (dom_string_byte_length(v) > 0) *target = strndup(dom_string_data(v), dom_string_byte_length(v));
			dom_string_unref(v);
		}
		*node = dom_node_ref(n);
		break;
	}
	/* (A link with display: contents has no box, and what it holds is by its boxes its parent's; but they know their
	 * link, the one the front end found under the pointer, where what was clicked is what is there now.) */
	return *node != NULL || !still;
}

bool html_input_click(struct html_content *html, browser_mouse_state mouse, int x, int y, struct dom_node *node)
{
	if (went != NULL) dom_node_unref(went);
	went = NULL;
	if (html->layout == NULL) return true;
	bool frame;
	struct dom_node *at = element_at(html, x, y, &frame);
	if (frame) return true;
	if (at == NULL) at = element_of(node);
	if (at == NULL) return true;
	struct html_input_details d;
	bool ok = true;
	struct state *s = html->jsthread != NULL ? state_of(html, false) : NULL;
	dom_node_ref(at);
	if (s != NULL && s->clicked != NULL) {
		if (!html_state_synthetic() && holds((struct dom_node *)html->document, s->clicked)) {
			bool still = at == s->clicked;
			dom_node_unref(at);
			at = s->clicked;
			went = dom_node_ref(at);
			went_in = html;
			went_still = still;
		}
		else dom_node_unref(s->clicked);
		s->clicked = NULL;
	}
	if (html->jsthread == NULL) {
		/* (What a click does to details, popovers: html/webstate.c; to media's controls: html/media.c) */
		if ((mouse & BROWSER_MOUSE_CLICK_1) && !media_clicked(html, at, x, y)) html_state_clicked(html, at);
		dom_node_unref(at);
		return true;
	}
	/* (the user's activation: a frame may then navigate the top window, ossys_native.c) */
	if (mouse & (BROWSER_MOUSE_CLICK_1 | BROWSER_MOUSE_CLICK_2)) ossys_native_user_activation(html);
	if (mouse & BROWSER_MOUSE_CLICK_1) {
		mouse_details(html, &d, "click", x, y);
		d.buttons = s != NULL ? s->buttons : 0;
		d.detail = (mouse & (BROWSER_MOUSE_DOUBLE_CLICK | BROWSER_MOUSE_TRIPLE_CLICK)) ? 2 : 1;
		ok = fire(at, &d, true, true);
		if (mouse & BROWSER_MOUSE_DOUBLE_CLICK) {
			mouse_details(html, &d, "dblclick", x, y);
			d.detail = 2;
			fire(at, &d, true, true);
		}
	} else if (mouse & BROWSER_MOUSE_CLICK_2) {
		mouse_details(html, &d, "auxclick", x, y);
		d.button = 2;
		d.detail = 1;
		fire(at, &d, true, true);
		mouse_details(html, &d, "contextmenu", x, y);
		d.button = 2;
		d.detail = 1;
		fire(at, &d, true, true);
	}
	/* (media's controls take the click whatever its listeners did, as a browser's own controls do) */
	if ((mouse & BROWSER_MOUSE_CLICK_1) && media_clicked(html, at, x, y)) ok = false;
	else if (ok && (mouse & BROWSER_MOUSE_CLICK_1)) html_state_clicked(html, at);
	dom_node_unref(at);
	return ok;
}

/* A check box or radio button was ticked or unticked: its gadget, a radio button's group's (unchecked by libdom),
 * and :checked (html/webstate.c). */
static void checked_changed(struct form_control *control)
{
	if (control->html == NULL || control->node == NULL) return;
	html_state_checked(control->html, control->node, true);
}

struct radio_find { struct dom_node *checked; };
static void radio_found(dom_html_input_element *m, void *pw)
{
	struct radio_find *f = pw;
	bool on = false;
	if (f->checked == NULL && dom_html_input_element_get_checked(m, &on) == DOM_NO_ERR && on) f->checked = dom_node_ref(m);
}

void html_input_radio_before(struct form_control *control)
{
	struct radio_find f = { NULL };
	if (toggled_prev != NULL) { dom_node_unref(toggled_prev); toggled_prev = NULL; }
	if (control == NULL || control->node == NULL) return;
	dom_html_input_element_radio_group((dom_html_input_element *)control->node, radio_found, &f);
	toggled_prev = f.checked;
}

/* Whether the check box toggled was indeterminate (a click clears it; one prevented puts it back). */
static bool toggled_indeterminate;

void html_input_toggled(struct form_control *control)
{
	toggled = control;
	toggled_indeterminate = control->type == GADGET_CHECKBOX && control->node != NULL &&
		html_state_flag(control->node, HTML_STATE_INDETERMINATE);
	if (toggled_indeterminate) html_state_set_indeterminate(control->html, control->node, false);
	checked_changed(control);
}

void html_input_click_done(struct html_content *html, bool prevented)
{
	struct form_control *c = toggled;
	struct dom_node *prev = toggled_prev;
	toggled = NULL;
	toggled_prev = NULL;
	if (c == NULL || c->html != html) { if (prev != NULL) dom_node_unref(prev); return; }
	if (prevented) {
		/* (A check box is put back as it was; a radio button too, and the one its group had checked before.) */
		if (c->type == GADGET_CHECKBOX) {
			c->selected = !c->selected;
			dom_html_input_element_set_checked((dom_html_input_element *)c->node, c->selected);
			if (c->box != NULL) html__redraw_a_box(html, c->box);
			if (toggled_indeterminate) html_state_set_indeterminate(html, c->node, true);
			checked_changed(c);
		} else if (c->type == GADGET_RADIO) {
			if (prev != NULL && prev != c->node) dom_html_input_element_set_checked((dom_html_input_element *)prev, true);
			else dom_html_input_element_set_checked((dom_html_input_element *)c->node, false);
			checked_changed(c);
		}
		if (prev != NULL) dom_node_unref(prev);
		return;
	}
	if (prev != NULL) dom_node_unref(prev);
	if (html->jsthread == NULL) return;
	enqueue(html, c->node, "input", 3, true, NULL, NULL, NULL);
	enqueue(html, c->node, "change", 3, true, NULL, NULL, NULL);
}

void html_input_reset(struct html_content *html, struct form *form)
{
	struct dom_node *f = form != NULL ? form->node : NULL;
	if (html == NULL || f == NULL) return;
	dom_node_ref(f);
	struct html_input_details d = { .type = "reset", .kind = 3 };
	if (fire(f, &d, true, true)) html_state_form_reset(html, f);
	dom_node_unref(f);
}

/* ---- the keyboard -------------------------------------------------------------- */

/* What the front end said of the key going down, until NetSurf's key press for it (or the front end's
 * end of it) comes. */
static struct { bool pending, repeat; char code[24]; } front;
/* The keys held, by code, with the key each was (for keyup). */
static struct { char code[24], key[16]; } held[16];
static int nheld;

static int held_index(const char *code)
{
	for (int i = 0; i < nheld; i++) if (strcmp(held[i].code, code) == 0) return i;
	return -1;
}

static void hold(const char *code, const char *key)
{
	if (code == NULL || code[0] == 0) return;
	int i = held_index(code);
	if (i < 0) {
		if (nheld == 16) return;
		i = nheld++;
		snprintf(held[i].code, sizeof held[i].code, "%s", code);
	}
	snprintf(held[i].key, sizeof held[i].key, "%s", key);
}

/* The element with the keyboard: a text field, else the body (else the root). Not a reference. */
struct dom_node *html_input_focused(struct html_content *html)
{
	if (html->focus_type == HTML_FOCUS_TEXTAREA && html->focus_owner.textarea != NULL) {
		struct box *b = html->focus_owner.textarea;
		if (b->gadget != NULL && b->gadget->node != NULL) return b->gadget->node;
		if (b->node != NULL) return b->node;
	}
	return NULL;
}

static struct dom_node *key_target(struct html_content *html)
{
	struct dom_node *n = html_input_focused(html);
	if (n != NULL) return n;
	if (html->document != NULL) {
		struct dom_html_element *body = NULL;
		if (dom_html_document_get_body(html->document, &body) == DOM_NO_ERR && body != NULL) {
			dom_node_unref(body); /* (held by the tree) */
			return (struct dom_node *)body;
		}
	}
	return html->layout != NULL ? html->layout->node : NULL;
}

/* A key as browsers name it: NetSurf's own keys and characters. */
struct keyname { const char *key, *code; unsigned mods; uint32_t key_code; };

static const struct { uint32_t ns; struct keyname k; } special[] = {
	{ NS_KEY_SELECT_ALL, { "a", "KeyA", HTML_INPUT_CTRL, 65 } },
	{ NS_KEY_COPY_SELECTION, { "c", "KeyC", HTML_INPUT_CTRL, 67 } },
	{ NS_KEY_DELETE_LEFT, { "Backspace", "Backspace", 0, 8 } },
	{ NS_KEY_TAB, { "Tab", "Tab", 0, 9 } },
	{ NS_KEY_NL, { "Enter", "Enter", 0, 13 } },
	{ NS_KEY_SHIFT_TAB, { "Tab", "Tab", HTML_INPUT_SHIFT, 9 } },
	{ NS_KEY_CR, { "Enter", "Enter", 0, 13 } },
	{ NS_KEY_DELETE_LINE, { "u", "KeyU", HTML_INPUT_CTRL, 85 } },
	{ NS_KEY_PASTE, { "v", "KeyV", HTML_INPUT_CTRL, 86 } },
	{ NS_KEY_CUT_SELECTION, { "x", "KeyX", HTML_INPUT_CTRL, 88 } },
	{ NS_KEY_CLEAR_SELECTION, { "Escape", "Escape", 0, 27 } },
	{ NS_KEY_ESCAPE, { "Escape", "Escape", 0, 27 } },
	{ NS_KEY_LEFT, { "ArrowLeft", "ArrowLeft", 0, 37 } },
	{ NS_KEY_RIGHT, { "ArrowRight", "ArrowRight", 0, 39 } },
	{ NS_KEY_UP, { "ArrowUp", "ArrowUp", 0, 38 } },
	{ NS_KEY_DOWN, { "ArrowDown", "ArrowDown", 0, 40 } },
	{ NS_KEY_DELETE_RIGHT, { "Delete", "Delete", 0, 46 } },
	{ NS_KEY_LINE_START, { "Home", "Home", 0, 36 } },
	{ NS_KEY_LINE_END, { "End", "End", 0, 35 } },
	{ NS_KEY_TEXT_START, { "Home", "Home", HTML_INPUT_CTRL, 36 } },
	{ NS_KEY_TEXT_END, { "End", "End", HTML_INPUT_CTRL, 35 } },
	{ NS_KEY_WORD_LEFT, { "ArrowLeft", "ArrowLeft", HTML_INPUT_CTRL, 37 } },
	{ NS_KEY_DELETE_WORD_LEFT, { "Backspace", "Backspace", HTML_INPUT_CTRL, 8 } },
	{ NS_KEY_WORD_RIGHT, { "ArrowRight", "ArrowRight", HTML_INPUT_CTRL, 39 } },
	{ NS_KEY_DELETE_WORD_RIGHT, { "Delete", "Delete", HTML_INPUT_CTRL, 46 } },
	{ NS_KEY_PAGE_UP, { "PageUp", "PageUp", 0, 33 } },
	{ NS_KEY_PAGE_DOWN, { "PageDown", "PageDown", 0, 34 } },
	{ NS_KEY_DELETE_LINE_END, { "k", "KeyK", HTML_INPUT_CTRL, 75 } },
	{ NS_KEY_DELETE_LINE_START, { "u", "KeyU", HTML_INPUT_CTRL, 85 } },
	{ NS_KEY_UNDO, { "z", "KeyZ", HTML_INPUT_CTRL, 90 } },
	{ NS_KEY_REDO, { "z", "KeyZ", HTML_INPUT_CTRL | HTML_INPUT_SHIFT, 90 } },
};

static bool is_special(uint32_t key)
{
	return key <= 0x1F || (key >= 0x7F && key <= 0x9F) || (key >= NS_KEY_LINE_START && key <= NS_KEY_REDO);
}

/* The code of a character's key on a US keyboard (when the front end did not say), and its keyCode. */
static void code_of_char(uint32_t c, char *code, size_t len, uint32_t *key_code)
{
	static const char punct[] = "-=[];'`\\,./ ";
	static const char shifted[] = "_+{}:\"~|<>? ";
	static const char *const names[] = { "Minus", "Equal", "BracketLeft", "BracketRight", "Semicolon", "Quote", "Backquote",
		"Backslash", "Comma", "Period", "Slash", "Space" };
	static const uint32_t codes[] = { 189, 187, 219, 221, 186, 222, 192, 220, 188, 190, 191, 32 };
	static const char digits_shifted[] = ")!@#$%^&*(";
	code[0] = 0;
	*key_code = 0;
	if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
	if (c >= 'A' && c <= 'Z') { snprintf(code, len, "Key%c", (char)c); *key_code = c; return; }
	if (c >= '0' && c <= '9') { snprintf(code, len, "Digit%c", (char)c); *key_code = c; return; }
	for (int i = 0; digits_shifted[i]; i++) if ((uint32_t)digits_shifted[i] == c) { snprintf(code, len, "Digit%d", i); *key_code = '0' + i; return; }
	for (int i = 0; punct[i]; i++) if ((uint32_t)punct[i] == c || (uint32_t)shifted[i] == c) { snprintf(code, len, "%s", names[i]); *key_code = codes[i]; return; }
}

/* The key a code names when it gives no character (a modifier, a function key...), or NULL. */
static const char *key_of_code(const char *code, uint32_t *key_code)
{
	static const struct { const char *prefix, *key; uint32_t key_code; } named[] = {
		{ "Shift", "Shift", 16 }, { "Control", "Control", 17 }, { "Alt", "Alt", 18 }, { "Meta", "Meta", 91 },
		{ "CapsLock", "CapsLock", 20 }, { "NumLock", "NumLock", 144 }, { "ScrollLock", "ScrollLock", 145 },
		{ "Insert", "Insert", 45 }, { "Pause", "Pause", 19 }, { "ContextMenu", "ContextMenu", 93 },
		{ "PrintScreen", "PrintScreen", 44 }, { "Escape", "Escape", 27 },
	};
	*key_code = 0;
	for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
		if (strncmp(code, named[i].prefix, strlen(named[i].prefix)) == 0) { *key_code = named[i].key_code; return named[i].key; }
	if (code[0] == 'F' && code[1] >= '1' && code[1] <= '9') { *key_code = 111 + atoi(code + 1); return code; }
	return NULL;
}

static int location_of(const char *code)
{
	size_t l = strlen(code);
	if (l > 4 && strcmp(code + l - 4, "Left") == 0 && strncmp(code, "Arrow", 5) != 0) return 1;
	if (l > 5 && strcmp(code + l - 5, "Right") == 0 && strncmp(code, "Arrow", 5) != 0 && strncmp(code, "Bracket", 7) != 0) return 2;
	if (strncmp(code, "Numpad", 6) == 0) return 3;
	return 0;
}

static void key_details(struct html_input_details *d, const char *type, const char *key, const char *code, unsigned mods,
		bool repeat, uint32_t key_code, uint32_t char_code)
{
	memset(d, 0, sizeof *d);
	d->type = type;
	d->kind = 2;
	d->key = key;
	d->code = code;
	d->mods = mods;
	d->repeat = repeat;
	d->location = location_of(code);
	d->key_code = key_code;
	d->char_code = char_code;
}

bool html_input_key_down(struct html_content *html, uint32_t key)
{
	if (html->jsthread == NULL || html->layout == NULL) { front.pending = false; return true; }
	struct dom_node *target = key_target(html);
	char text[8], code[24];
	struct keyname k = { NULL, NULL, 0, 0 };
	unsigned mods = front_mods;
	bool repeat = front.pending && front.repeat;
	for (size_t i = 0; i < sizeof special / sizeof special[0]; i++) if (special[i].ns == key) { k = special[i].k; break; }
	if (k.key == NULL && is_special(key)) { k.key = "Unidentified"; k.code = ""; }
	if (k.key == NULL) {
		size_t n = utf8_from_ucs4(key, text);
		text[n] = 0;
		k.key = text;
		code_of_char(key, code, sizeof code, &k.key_code);
		k.code = code;
	}
	/* (What the front end said of the key wins where it said it: the code, and the modifiers held.) */
	if (front.pending && front.code[0]) k.code = front.code;
	mods |= k.mods;
	front.pending = false;
	if (target == NULL) return true;
	ossys_native_user_activation(html);
	dom_node_ref(target);
	hold(k.code, k.key);
	struct html_input_details d;
	key_details(&d, "keydown", k.key, k.code, mods, repeat, k.key_code, 0);
	bool ok = fire(target, &d, true, true);
	/* (keypress: for a character typed, and Return) */
	bool character = !is_special(key) && !(mods & (HTML_INPUT_CTRL | HTML_INPUT_ALT | HTML_INPUT_META));
	if (ok && (character || key == NS_KEY_NL || key == NS_KEY_CR)) {
		uint32_t cc = character ? key : 13;
		key_details(&d, "keypress", k.key, k.code, mods, repeat, cc, cc);
		ok = fire(target, &d, true, true);
	}
	dom_node_unref(target);
	return ok;
}

/* The key whose default action is being done (input events say what it did), or 0. */
static uint32_t typing;

void html_input_typing(bool doing, uint32_t key)
{
	typing = doing ? key : 0;
	if (!doing) flush(NULL);
}

void html_input_text_changed(struct html_content *html, struct form_control *control)
{
	/* (:placeholder-shown, :valid and :invalid, if a rule tests them) */
	if (control->node != NULL) html_state_changed(html, control->node, CSS_STATE_PLACEHOLDER | CSS_STATE_VALID);
	/* (the user's typing: maxlength and minlength are checked against it) */
	if (typing != 0 && !control->syncing && control->node != NULL) html_state_value_edited(html, control->node, true);
	if (typing == 0 || control->syncing || control->node == NULL || html->jsthread == NULL) return;
	const char *type = "insertText";
	char data[8] = "";
	switch (typing) {
	case NS_KEY_DELETE_LEFT: type = "deleteContentBackward"; break;
	case NS_KEY_DELETE_RIGHT: type = "deleteContentForward"; break;
	case NS_KEY_DELETE_WORD_LEFT: type = "deleteWordBackward"; break;
	case NS_KEY_DELETE_WORD_RIGHT: type = "deleteWordForward"; break;
	case NS_KEY_DELETE_LINE: case NS_KEY_DELETE_LINE_START: type = "deleteSoftLineBackward"; break;
	case NS_KEY_DELETE_LINE_END: type = "deleteSoftLineForward"; break;
	case NS_KEY_PASTE: type = "insertFromPaste"; break;
	case NS_KEY_CUT_SELECTION: type = "deleteByCut"; break;
	case NS_KEY_UNDO: type = "historyUndo"; break;
	case NS_KEY_REDO: type = "historyRedo"; break;
	case NS_KEY_NL: case NS_KEY_CR: type = "insertLineBreak"; break;
	default:
		if (!is_special(typing)) { size_t n = utf8_from_ucs4(typing, data); data[n] = 0; }
		break;
	}
	enqueue(html, control->node, "input", 3, true, NULL, type, data[0] ? data : NULL);
	if (changed != control->node) {
		if (changed != NULL) dom_node_unref(changed);
		changed = dom_node_ref(control->node);
	}
}

void html_input_form_changed(struct html_content *html, struct form_control *control, bool input)
{
	/* (a choice in a select: its options' :checked, and :valid and :invalid, if a rule tests them) */
	if (input && control != NULL && control->node != NULL && control->type == GADGET_SELECT)
		html_state_options_changed(html, control->node);
	if (control == NULL || control->node == NULL || html->jsthread == NULL) return;
	if (!input) {
		/* (Return in a text field: its change, if the user changed it.) */
		if (changed != control->node) return;
		dom_node_unref(changed);
		changed = NULL;
		/* (Dispatched now: Return may submit the form next.) */
		struct html_input_details d = { .type = "change", .kind = 3 };
		dom_node_ref(control->node);
		fire(control->node, &d, true, false);
		dom_node_unref(control->node);
		return;
	}
	enqueue(html, control->node, "input", 3, true, NULL, NULL, NULL);
	enqueue(html, control->node, "change", 3, true, NULL, NULL, NULL);
}

/* While a field is given the keyboard back after the box tree was built again: no focus events. */
static bool refocusing;

void html_input_rebuild_start(struct html_content *html)
{
	struct dom_node *n = html_input_focused(html);
	if (n == NULL || html->focus_owner.textarea->gadget == NULL || html->focus_owner.textarea->gadget->data.text.ta == NULL) return;
	struct state *s = state_of(html, true);
	if (s == NULL) return;
	if (s->refocus != NULL) dom_node_unref(s->refocus);
	s->refocus = dom_node_ref(n);
	s->refocus_caret = textarea_get_caret_index(html->focus_owner.textarea->gadget->data.text.ta);
}

/* The box of a form control for an element in a box tree (built anew: controls with no form are made
 * anew with their boxes), or NULL. */
static struct box *gadget_box(struct box *b, struct dom_node *n)
{
	while (b != NULL) {
		if (b->gadget != NULL && b->gadget->node == n) return b;
		if (b->children != NULL) { b = b->children; continue; }
		while (b != NULL && b->next == NULL) b = b->parent;
		if (b != NULL) b = b->next;
	}
	return NULL;
}

void html_input_rebuild_done(struct html_content *html, bool success)
{
	struct state *s = state_of(html, false);
	if (s == NULL || s->refocus == NULL) return;
	struct dom_node *n = s->refocus;
	s->refocus = NULL;
	struct box *b = success && s->refocus_caret >= 0 ? gadget_box(html->layout, n) : NULL;
	struct form_control *c = b != NULL ? b->gadget : NULL;
	if (c != NULL && (c->type == GADGET_TEXTBOX || c->type == GADGET_PASSWORD || c->type == GADGET_TEXTAREA) &&
	    c->data.text.ta != NULL) {
		refocusing = true;
		textarea_set_caret(c->data.text.ta, s->refocus_caret);
		refocusing = false;
	}
	dom_node_unref(n);
}

void html_input_focus(struct html_content *html, struct form_control *from, struct form_control *to)
{
	if (from == to || refocusing) return;
	struct dom_node *fn = from != NULL ? from->node : NULL, *tn = to != NULL ? to->node : NULL;
	if (fn != NULL && html->jsthread != NULL && changed == fn) {
		dom_node_unref(changed);
		changed = NULL;
		enqueue(html, fn, "change", 3, true, NULL, NULL, NULL);
	}
	/* (The element with focus, which :focus matches, follows; it tells scripts, html_input_focus_moved.) */
	html_state_field_focus(html, tn);
}

void html_input_focus_moved(struct html_content *html, struct dom_node *from, struct dom_node *to)
{
	if (html->jsthread == NULL || refocusing) return;
	if (from != NULL) {
		enqueue(html, from, "blur", 4, false, to, NULL, NULL);
		enqueue(html, from, "focusout", 4, true, to, NULL, NULL);
	}
	if (to != NULL) {
		enqueue(html, to, "focus", 4, false, from, NULL, NULL);
		enqueue(html, to, "focusin", 4, true, from, NULL, NULL);
	}
}

/* The wheel at x, y in a window's document (CSS pixels, with its scroll): a wheel event at the element there, or,
 * over a frame, in the frame's own document, at the point under it; false if a listener prevented it. */
static bool wheel_at(struct browser_window *bw, int x, int y, int dx, int dy, int depth)
{
	struct html_content *html = NULL;
	if (bw == NULL || bw->current_content == NULL || content_get_type(bw->current_content) != CONTENT_HTML) return true;
	html = (struct html_content *)hlcache_handle_get_content(bw->current_content);
	if (html == NULL || html->layout == NULL || html->document == NULL) return true;
	struct box *frame = NULL;
	struct dom_node *hit = html_layer_node_at(html, x, y, &frame);
	if (frame != NULL) {
		/* (as html.c passes a scroll into a frame: from the frame's box, in its document with its own scroll) */
		struct html_content *in = NULL;
		struct browser_window *f = frame->iframe;
		int fx, fy, sx, sy;
		if (depth >= 8 || f->current_content == NULL || content_get_type(f->current_content) != CONTENT_HTML) return true;
		in = (struct html_content *)hlcache_handle_get_content(f->current_content);
		if (in == NULL) return true;
		box_coords(frame, &fx, &fy);
		scroll_of(in, &sx, &sy);
		return wheel_at(f, x - fx + sx, y - fy + sy, dx, dy, depth + 1);
	}
	if (html->jsthread == NULL) return true;
	struct dom_node *target = element_of(hit);
	if (target == NULL) target = element_of(html->layout->node);
	if (target == NULL) return true;
	struct html_input_details d;
	mouse_details(html, &d, "wheel", x, y);
	d.delta_x = dx;
	d.delta_y = dy;
	d.buttons = 0;
	struct state *s = state_of(html, false);
	if (s != NULL) d.buttons = s->buttons;
	dom_node_ref(target);
	bool ok = fire(target, &d, true, true);
	dom_node_unref(target);
	return ok;
}

bool html_input_wheel(struct browser_window *root, int x, int y, int dx, int dy)
{
	if (root == NULL) return true;
	float scale = root->scale > 0 ? root->scale : 1;
	return wheel_at(root, x / scale, y / scale, dx, dy, 0);
}

static bool has_attribute(struct dom_node *n, const char *name)
{
	dom_string *s = NULL;
	bool has = false;
	if (n == NULL || dom_string_create((const uint8_t *)name, strlen(name), &s) != DOM_NO_ERR) return false;
	if (dom_element_has_attribute(n, s, &has) != DOM_NO_ERR) has = false;
	dom_string_unref(s);
	return has;
}

/* The next element after n in the tree under root (a reference released for n), or NULL. */
static struct dom_node *next_under(struct dom_node *n, struct dom_node *root)
{
	struct dom_node *next = NULL;
	if (dom_node_get_first_child(n, &next) == DOM_NO_ERR && next != NULL) { dom_node_unref(n); return next; }
	while (n != NULL && n != root) {
		if (dom_node_get_next_sibling(n, &next) == DOM_NO_ERR && next != NULL) { dom_node_unref(n); return next; }
		struct dom_node *up = NULL;
		dom_node_get_parent_node(n, &up);
		dom_node_unref(n);
		n = up;
	}
	if (n != NULL) dom_node_unref(n);
	return NULL;
}

bool html_input_submit(struct html_content *html, struct form *form, struct form_control *submitter)
{
	struct dom_node *f = form != NULL ? form->node : NULL;
	if (html == NULL || f == NULL) return true;
	dom_node_ref(f);
	if (!has_attribute(f, "novalidate") && !(submitter != NULL && has_attribute(submitter->node, "formnovalidate"))) {
		struct dom_node *first = NULL;
		bool bad = false;
		for (struct dom_node *e = next_under(dom_node_ref(f), f); e != NULL; e = next_under(e, f)) {
			dom_node_type t;
			unsigned v;
			if (dom_node_get_node_type(e, &t) != DOM_NO_ERR || t != DOM_ELEMENT_NODE) continue;
			v = html_state_validity(e);
			if (v == 0 || v == HTML_VALID_BARRED) continue;
			/* (an input, select, textarea or button: a form or fieldset under it is not one) */
			dom_html_element_type tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
			dom_html_element_get_tag_type(e, &tag);
			if (tag != DOM_HTML_ELEMENT_TYPE_INPUT && tag != DOM_HTML_ELEMENT_TYPE_SELECT &&
			    tag != DOM_HTML_ELEMENT_TYPE_TEXTAREA && tag != DOM_HTML_ELEMENT_TYPE_BUTTON) continue;
			bad = true;
			struct html_input_details d = { .type = "invalid", .kind = 3 };
			if (fire(e, &d, false, true) && first == NULL) first = dom_node_ref(e);
		}
		if (bad) {
			/* (a browser shows the first's message by it: the keyboard goes to it, once NetSurf is done with
			 * the click or key) */
			if (first != NULL) {
				enqueue(html, first, "(focus)", 4, false, NULL, NULL, NULL);
				dom_node_unref(first);
			}
			dom_node_unref(f);
			return false;
		}
	}
	struct html_input_details d = { .type = "submit", .kind = 3, .related = submitter != NULL ? submitter->node : NULL };
	bool ok = fire(f, &d, true, true);
	dom_node_unref(f);
	return ok;
}

bool html_input_shift(void)
{
	return (front_mods & HTML_INPUT_SHIFT) != 0;
}

void html_input_front_key(struct browser_window *root, bool down, const char *code, unsigned mods)
{
	front_mods = mods;
	struct browser_window *bw = root != NULL && root->focus != NULL ? root->focus : root;
	struct html_content *html = NULL;
	if (bw != NULL && bw->current_content != NULL && content_get_type(bw->current_content) == CONTENT_HTML)
		html = (struct html_content *)hlcache_handle_get_content(bw->current_content);
	if (down && code == NULL) {
		/* (The front end is done with a key that went down. If NetSurf had no key press for it, a key
		 * that gives no character, a modifier or a function key, it is told of here.) */
		if (front.pending) {
			front.pending = false;
			uint32_t kc;
			const char *key = key_of_code(front.code, &kc);
			if (key != NULL && html != NULL && html->jsthread != NULL && html->layout != NULL) {
				struct dom_node *target = key_target(html);
				if (target != NULL) {
					struct html_input_details d;
					hold(front.code, key);
					key_details(&d, "keydown", key, front.code, mods, front.repeat, kc, 0);
					dom_node_ref(target);
					fire(target, &d, true, true);
					dom_node_unref(target);
				}
			}
		}
		flush(NULL);
		return;
	}
	if (code == NULL) return;
	if (down) {
		front.pending = true;
		front.repeat = held_index(code) >= 0;
		snprintf(front.code, sizeof front.code, "%s", code);
		return;
	}
	/* (A key went up: keyup, as the key it was.) */
	int i = held_index(code);
	char key[16];
	uint32_t kc = 0;
	if (i >= 0) {
		snprintf(key, sizeof key, "%s", held[i].key);
		held[i] = held[--nheld];
	} else {
		const char *k = key_of_code(code, &kc);
		if (k == NULL) return;
		snprintf(key, sizeof key, "%s", k);
	}
	if (kc == 0) {
		uint32_t c = 0;
		char tmp[24];
		if (key[0] && key[1] == 0) code_of_char((unsigned char)key[0], tmp, sizeof tmp, &c);
		else key_of_code(code, &c);
		kc = c;
		for (size_t s = 0; s < sizeof special / sizeof special[0] && kc == 0; s++)
			if (strcmp(special[s].k.key, key) == 0) kc = special[s].k.key_code;
	}
	if (html == NULL || html->jsthread == NULL || html->layout == NULL) return;
	struct dom_node *target = key_target(html);
	if (target == NULL) return;
	struct html_input_details d;
	key_details(&d, "keyup", key, code, mods, false, kc, 0);
	dom_node_ref(target);
	fire(target, &d, true, true);
	dom_node_unref(target);
}
