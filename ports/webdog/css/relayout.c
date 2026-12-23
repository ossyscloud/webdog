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
 * Laying a page out again after a change (OSSys): see relayout.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <dom/dom.h>

#include "utils/errors.h"
#include "utils/corestrings.h"
#include "netsurf/layout.h"
#include "netsurf/content.h"
#include "content/content_protected.h"
#include "content/hlcache.h"
#include "html/html.h"
#include "html/private.h"
#include "html/box.h"
#include "html/layout.h"
#include "html/anim.h"
#include "html/relayout.h"

unsigned html_relayout_debug;

static bool debug_read;
static double spent[RELAYOUT_N];
static unsigned times[RELAYOUT_N];
static const char *why;

/* (the check, below) */
struct saved;
static struct saved *saved;
static size_t nsaved;
static bool saved_failed, checking;
static const html_content *saved_for;
static void save(struct box *b);
static void save_objects(html_content *c);

/* ---- what can be kept ----------------------------------------------------- */

/* A layout keeps what it can of the last one: an inline container (a run of
 * lines) under which nothing changed since, laid out at the same width, with
 * no float in its block formatting context, keeps its lines and its size.
 * What changed is told by comparing what each box's layout depends on with
 * what the last layout noted of it (struct box_relayout): its style, object
 * and the object's size, text, the widths worked out from its contents, its
 * flags and the boxes in it. A box made since has never been noted. Nothing
 * is kept when the page is laid out at another size, or while animations
 * change styles in place. */

/* Whether a box's height, or its offset down when it is relatively
 * positioned, is a percentage: of the height of a block outside. */
static bool pct_height(const css_computed_style *s)
{
	css_fixed v;
	css_unit u = CSS_UNIT_PX;
	if (css_computed_height(s, &v, &u) == CSS_HEIGHT_SET &&
			u == CSS_UNIT_PCT)
		return true;
	u = CSS_UNIT_PX;
	if (css_computed_min_height(s, &v, &u) == CSS_MIN_HEIGHT_SET &&
			u == CSS_UNIT_PCT)
		return true;
	u = CSS_UNIT_PX;
	if (css_computed_max_height(s, &v, &u) == CSS_MAX_HEIGHT_SET &&
			u == CSS_UNIT_PCT)
		return true;
	if (css_computed_position(s) == CSS_POSITION_RELATIVE) {
		u = CSS_UNIT_PX;
		if (css_computed_top(s, &v, &u) == CSS_TOP_SET &&
				u == CSS_UNIT_PCT)
			return true;
		u = CSS_UNIT_PX;
		if (css_computed_bottom(s, &v, &u) == CSS_BOTTOM_SET &&
				u == CSS_UNIT_PCT)
			return true;
	}
	return false;
}

/* Whether a box is laid out by more than the line it is in, or depends on
 * more than what is noted of it: floats and positioned boxes (laid out
 * against boxes outside the container), form controls (their values), and
 * frames and objects that are documents, heights of a block outside, and
 * text not measured. */
static bool hazardous(const struct box *b)
{
	if (b->gadget != NULL || b->iframe != NULL || (b->flags & IFRAME) ||
			b->type == BOX_FLOAT_LEFT || b->type == BOX_FLOAT_RIGHT)
		return true;
	if (b->object != NULL && content_get_type(b->object) == CONTENT_HTML)
		return true;
	/* (text whose width was only estimated, as the part of a word split
	 * off is: laid out again, it is measured, and may come out otherwise) */
	if (b->text != NULL && !(b->flags & MEASURED))
		return true;
	if (b->style != NULL) {
		uint8_t pos = css_computed_position(b->style);
		if (pos == CSS_POSITION_ABSOLUTE || pos == CSS_POSITION_FIXED ||
				pos == CSS_POSITION_STICKY)
			return true;
		if (css_computed_float(b->style) != CSS_FLOAT_NONE)
			return true;
		if (pct_height(b->style))
			return true;
	}
	return false;
}

static void object_size(const struct box *b, int *w, int *h)
{
	*w = *h = 0;
	if (b->object != NULL) {
		*w = content_get_width(b->object);
		*h = content_get_height(b->object);
	}
}

/* Whether a box is as it was noted. */
static bool as_noted(const html_content *c, const struct box *b)
{
	int w, h;
	if (b->rl.epoch != c->relayout_epoch || b->rl.style != b->style ||
			b->rl.object != b->object || b->rl.text != b->text ||
			b->rl.length != b->length ||
			b->rl.min_width != b->min_width ||
			b->rl.max_width != b->max_width ||
			b->rl.flags != (unsigned short) b->flags ||
			b->rl.type != (unsigned char) b->type)
		return false;
	object_size(b, &w, &h);
	return b->rl.objw == w && b->rl.objh == h;
}

/* Finds what is clean (nothing under it changed) and what is hazardous in a
 * tree: returns 1 if it is not clean, 2 if it holds a hazard. */
static unsigned validate(const html_content *c, struct box *b)
{
	unsigned r = 0, n = 0;
	if (!as_noted(c, b))
		r |= 1;
	if (hazardous(b))
		r |= 2;
	for (struct box *ch = b->children; ch != NULL; ch = ch->next) {
		r |= validate(c, ch);
		n++;
	}
	if (b->list_marker != NULL && b->list_marker->parent == b) {
		r |= validate(c, b->list_marker);
		n++;
	}
	if (n != b->rl.children)
		r |= 1;
	b->rl.state = ((r & 1) ? 0 : RELAYOUT_CLEAN) |
			((r & 2) ? RELAYOUT_HAZARD : 0);
	return r;
}

/* Notes what each box of a tree depends on. */
static void note(const html_content *c, struct box *b)
{
	unsigned n = 0;
	for (struct box *ch = b->children; ch != NULL; ch = ch->next) {
		note(c, ch);
		n++;
	}
	if (b->list_marker != NULL && b->list_marker->parent == b) {
		note(c, b->list_marker);
		n++;
	}
	b->rl.style = b->style;
	b->rl.object = b->object;
	object_size(b, &b->rl.objw, &b->rl.objh);
	b->rl.text = b->text;
	b->rl.length = b->length;
	b->rl.min_width = b->min_width;
	b->rl.max_width = b->max_width;
	b->rl.flags = (unsigned short) b->flags;
	b->rl.type = (unsigned char) b->type;
	b->rl.children = n;
	b->rl.epoch = c->relayout_epoch;
}

/* exported interface documented in html/relayout.h */
void html_relayout_forget(html_content *c)
{
	c->relayout_forget = true;
}

/* exported interface documented in html/relayout.h */
void html_relayout_begin(html_content *c, int width, int height)
{
	html_relayout_debug_init();
	c->relayout_kept = 0;
	c->relayout_live = false;
	if (c->layout == NULL)
		return;
	if (c->relayout_epoch == 0 || c->relayout_forget ||
			width != c->relayout_w || height != c->relayout_h ||
			memcmp(&c->unit_len_ctx, &c->relayout_unit,
			sizeof c->unit_len_ctx) != 0 ||
			html_anim_in_place(c)) {
		/* (nothing noted before holds) */
		if (++c->relayout_epoch == 0)
			c->relayout_epoch = 1;
		c->relayout_forget = false;
		c->relayout_w = width;
		c->relayout_h = height;
		memcpy(&c->relayout_unit, &c->unit_len_ctx, sizeof c->unit_len_ctx);
		return;
	}
	validate(c, c->layout);
	c->relayout_live = true;
	if ((html_relayout_debug & RELAYOUT_CHECK) && !checking &&
			saved_for == NULL) {
		/* (one page at a time: a document in an object may be laid
		 * out within) */
		saved_for = c;
		nsaved = 0;
		saved_failed = false;
		save(c->layout);
		save_objects(c);
	}
}

/* exported interface documented in html/relayout.h */
bool html_relayout_keep(html_content *c, struct box *ic,
		const struct box *cont)
{
	if (!c->relayout_live || !ic->rl.steady ||
			(html_relayout_debug & RELAYOUT_NOKEEP) || (ic->rl.state &
			(RELAYOUT_CLEAN | RELAYOUT_HAZARD)) != RELAYOUT_CLEAN ||
			cont->float_children != NULL ||
			ic->rl.in_width != ic->width ||
			ic->rl.pstyle != (ic->parent != NULL ?
			ic->parent->style : NULL))
		return false;
	ic->width = ic->rl.out_width;
	ic->height = ic->rl.out_height;
	ic->rl.kept = c->layout_gen;
	c->relayout_kept++;
	return true;
}

/* What laying out an inline container made, and what laying it out again
 * would start from: where everything in it is, and how its text is split
 * and measured. */
static uint32_t made_hash(const struct box *b, uint32_t h)
{
	for (; b != NULL; b = b->next) {
		const uint32_t v[9] = { b->x, b->y, b->width, b->height,
			b->flags, b->space, b->type, (uint32_t) b->length,
			(uint32_t) (uintptr_t) b->text };
		for (int i = 0; i < 9; i++)
			h = (h ^ v[i]) * 16777619u;
		h = made_hash(b->children, h) * 16777619u;
	}
	return h;
}

/* exported interface documented in html/relayout.h */
void html_relayout_made(struct box *ic, int width)
{
	const void *pstyle = ic->parent != NULL ? ic->parent->style : NULL;
	uint32_t h = made_hash(ic->children, (2166136261u ^
			(uint32_t) ic->width) * 16777619u ^ (uint32_t) ic->height);
	/* (Laying out lines is not always steady: the same boxes laid out
	 * again at the same width can come out otherwise, as words split
	 * once are measured again. What is kept is only what came out the
	 * same twice running, from the same: laid out again, it would come
	 * out the same a third time.) */
	ic->rl.steady = ic->rl.in_width == width && ic->rl.pstyle == pstyle &&
			ic->rl.made == h;
	ic->rl.in_width = width;
	ic->rl.pstyle = pstyle;
	ic->rl.made = h;
	ic->rl.out_width = ic->width;
	ic->rl.out_height = ic->height;
	ic->rl.kept = 0;
}

/* ---- the check: kept against made from scratch ---------------------------- */

/* With WEBDOG_LAYOUT=check, every box is copied before a layout that may keep
 * anything; if it kept anything, what it made is noted, every box is put back
 * as it was, and the page is laid out again from there keeping nothing. The
 * two must agree in every box's place and size. (Layout from scratch is not
 * always steady: one after another can differ, a flex container sized by
 * what its items were last given, say. So the two are made from the same
 * boxes, and only keeping differs between them.) */

struct saved {
	struct box *b;
	struct box was;
};
static size_t capsaved;

/* The objects' sizes too: an object that can be laid out (a picture in SVG)
 * is given the size of its box as a layout goes, and keeps it. */
struct saved_object {
	struct content *c;
	int width, height, available_width, available_height;
};
static struct saved_object *saved_objects;
static size_t nsaved_objects, capsaved_objects;

static void save_objects(html_content *c)
{
	nsaved_objects = 0;
	for (struct content_html_object *o = c->object_list; o != NULL;
			o = o->next) {
		struct content *oc;
		if (o->content == NULL ||
				(oc = hlcache_handle_get_content(o->content)) ==
				NULL)
			continue;
		if (nsaved_objects == capsaved_objects) {
			size_t cap = capsaved_objects == 0 ? 64 :
					capsaved_objects * 2;
			struct saved_object *n = realloc(saved_objects,
					cap * sizeof *n);
			if (n == NULL) {
				saved_failed = true;
				return;
			}
			saved_objects = n;
			capsaved_objects = cap;
		}
		saved_objects[nsaved_objects++] = (struct saved_object) { oc,
			oc->width, oc->height, oc->available_width,
			oc->available_height };
	}
}

static void restore(void)
{
	for (size_t j = 0; j < nsaved; j++)
		*saved[j].b = saved[j].was;
	for (size_t j = 0; j < nsaved_objects; j++) {
		struct saved_object *o = &saved_objects[j];
		o->c->width = o->width;
		o->c->height = o->height;
		o->c->available_width = o->available_width;
		o->c->available_height = o->available_height;
	}
	nsaved = nsaved_objects = 0;
}

static void save(struct box *b)
{
	for (; b != NULL && !saved_failed; b = b->next) {
		if (nsaved == capsaved) {
			size_t cap = capsaved == 0 ? 1024 : capsaved * 2;
			struct saved *n = realloc(saved, cap * sizeof *n);
			if (n == NULL) {
				saved_failed = true;
				return;
			}
			saved = n;
			capsaved = cap;
		}
		saved[nsaved].b = b;
		saved[nsaved++].was = *b;
		if (b->list_marker != NULL && b->list_marker->parent == b)
			save(b->list_marker);
		save(b->children);
	}
}

struct geom {
	struct box *b;
	const char *text;
	size_t length;
	int depth;
	bool kept;	/* (it, or a box it is in, was kept) */
	int v[20];
};
struct geoms {
	struct geom *g;
	size_t n, cap;
	bool failed;
};

static void geom_add(struct geoms *out, struct box *b, int depth, bool kept)
{
	struct geom *g;
	if (out->n == out->cap) {
		size_t cap = out->cap == 0 ? 1024 : out->cap * 2;
		struct geom *ng = realloc(out->g, cap * sizeof *ng);
		if (ng == NULL) {
			out->failed = true;
			return;
		}
		out->g = ng;
		out->cap = cap;
	}
	g = &out->g[out->n++];
	g->b = b;
	g->text = b->text;
	g->length = b->length;
	g->depth = depth;
	g->kept = kept;
	g->v[0] = b->x; g->v[1] = b->y; g->v[2] = b->width; g->v[3] = b->height;
	for (int i = 0; i < 4; i++) {
		g->v[4 + i] = b->padding[i];
		g->v[8 + i] = b->border[i].width;
		g->v[12 + i] = b->margin[i];
	}
	g->v[16] = b->descendant_x0; g->v[17] = b->descendant_y0;
	g->v[18] = b->descendant_x1; g->v[19] = b->descendant_y1;
}

static void geoms_of(const html_content *c, struct geoms *out, struct box *b,
		int depth, bool kept)
{
	for (; b != NULL && !out->failed; b = b->next) {
		bool k = kept || b->rl.kept == c->layout_gen;
		geom_add(out, b, depth, k);
		if (b->list_marker != NULL && b->list_marker->parent == b) {
			struct box *m = b->list_marker, *next = m->next;
			m->next = NULL;
			geoms_of(c, out, m, depth + 1, k);
			m->next = next;
		}
		geoms_of(c, out, b->children, depth + 1, k);
	}
}

static const char *const geom_names[20] = { "x", "y", "width", "height",
	"padding-top", "padding-right", "padding-bottom", "padding-left",
	"border-top", "border-right", "border-bottom", "border-left",
	"margin-top", "margin-right", "margin-bottom", "margin-left",
	"descendant-x0", "descendant-y0", "descendant-x1", "descendant-y1" };

/* Says which box differs: its element (or its nearest ancestor's) by name
 * and id (or class). */
static void say_box(struct box *b)
{
	struct box *e = b;
	dom_string *name = NULL, *id = NULL;
	while (e != NULL && e->node == NULL)
		e = e->parent;
	if (e != NULL) {
		dom_node_get_node_name(e->node, &name);
		dom_element_get_attribute(e->node, corestring_dom_id, &id);
		if (id == NULL)
			dom_element_get_attribute(e->node,
					corestring_dom_class, &id);
	}
	fprintf(stderr, " box type %d%s%.*s in <%s%s%s>", b->type,
			b->text != NULL ? " text \"" : "",
			b->text != NULL ? (int) (b->length > 30 ? 30 : b->length) : 0,
			b->text != NULL ? b->text : "",
			name != NULL ? dom_string_data(name) : "?",
			id != NULL ? " " : "", id != NULL ? dom_string_data(id) : "");
	if (b->text != NULL)
		fprintf(stderr, "\"");
	if (name != NULL)
		dom_string_unref(name);
	if (id != NULL)
		dom_string_unref(id);
}

static bool geom_differs(const struct geoms *a, const struct geoms *b,
		size_t j)
{
	/* (by what each box is: a layout may split a run of text into new
	 * boxes where the last split it) */
	return a->g[j].b->type != b->g[j].b->type ||
			a->g[j].length != b->g[j].length ||
			(a->g[j].text != b->g[j].text && (a->g[j].text == NULL ||
			b->g[j].text == NULL || memcmp(a->g[j].text,
			b->g[j].text, a->g[j].length) != 0)) ||
			memcmp(a->g[j].v, b->g[j].v, sizeof a->g[j].v) != 0;
}

static unsigned checks, check_failures;

static void check(html_content *c, int width, int height)
{
	struct geoms kept = { NULL, 0, 0, false }, made = { NULL, 0, 0, false };
	unsigned nkept = c->relayout_kept;
	size_t i;

	geoms_of(c, &kept, c->layout, 0, false);
	restore();
	c->relayout_forget = true;
	checking = true;
	layout_document(c, width, height);
	checking = false;
	geoms_of(c, &made, c->layout, 0, false);
	checks++;
	if (kept.failed || made.failed) {
		fprintf(stderr, "RELAYOUT check: no memory\n");
		goto out;
	}
	if (kept.n != made.n) {
		size_t j = 0;
		while (j < kept.n && j < made.n && !geom_differs(&kept, &made, j))
			j++;
		check_failures++;
		fprintf(stderr, "RELAYOUT check %u DIFFERS (%u so far): %zu "
				"boxes kept, %zu made; from", checks,
				check_failures, kept.n, made.n);
		if (j < made.n)
			say_box(made.g[j].b);
		if (j < kept.n) {
			fprintf(stderr, ", kept");
			say_box(kept.g[j].b);
			fprintf(stderr, "%s", kept.g[j].kept ?
					" (in what was kept)" : "");
		}
		fprintf(stderr, "\n");
		goto out;
	}
	/* (the first that differs of the deepest that differ: what differs
	 * in a box often differs in all those around it) */
	i = kept.n;
	for (size_t j = 0; j < kept.n; j++)
		if (geom_differs(&kept, &made, j) && (i == kept.n ||
				made.g[j].depth > made.g[i].depth))
			i = j;
	if (i == kept.n) {
		fprintf(stderr, "RELAYOUT check %u same: %zu boxes, %u kept\n",
				checks, kept.n, nkept);
	} else {
		int k = 0;
		check_failures++;
		while (k < 20 && kept.g[i].v[k] == made.g[i].v[k])
			k++;
		fprintf(stderr, "RELAYOUT check %u DIFFERS (%u so far): ",
				checks, check_failures);
		if (k == 20)
			fprintf(stderr, "another box");
		else
			fprintf(stderr, "%s %d kept, %d made", k < 20 ?
					geom_names[k] : "?", k < 20 ?
					kept.g[i].v[k] : 0, k < 20 ?
					made.g[i].v[k] : 0);
		say_box(made.g[i].b);
		fprintf(stderr, "%s", kept.g[i].kept ?
				" (in what was kept)" : "");
		if (html_relayout_debug & RELAYOUT_MORE) {
			for (size_t j = 0; j < kept.n; j++) {
				if (!geom_differs(&kept, &made, j))
					continue;
				fprintf(stderr, "\n  %*s%d:", made.g[j].depth, "",
						made.g[j].b->type);
				for (int f = 0; f < 4; f++)
					fprintf(stderr, " %d/%d", kept.g[j].v[f],
							made.g[j].v[f]);
				fprintf(stderr, "%s", kept.g[j].kept ? " K" : "");
				say_box(made.g[j].b);
			}
		}
		fprintf(stderr, "\n");
	}
out:
	free(kept.g);
	free(made.g);
}

/* exported interface documented in html/relayout.h */
void html_relayout_end(html_content *c, int width, int height)
{
	bool checked = saved_for == c;
	/* (what was found clean holds for this layout only) */
	c->relayout_live = false;
	if (checked)
		saved_for = NULL;
	if (c->layout == NULL)
		return;
	if (checked && c->relayout_kept > 0 && !saved_failed) {
		/* (the layout made again notes the boxes) */
		check(c, width, height);
		return;
	}
	if (checked)
		nsaved = 0;
	note(c, c->layout);
}

/* ---- the debugging aids --------------------------------------------------- */

/* exported interface documented in html/relayout.h */
void html_relayout_debug_init(void)
{
	const char *e;
	if (debug_read)
		return;
	debug_read = true;
	e = getenv("WEBDOG_LAYOUT");
	if (e == NULL)
		return;
	if (strstr(e, "times") != NULL)
		html_relayout_debug |= RELAYOUT_TIMES;
	if (strstr(e, "check") != NULL)
		html_relayout_debug |= RELAYOUT_CHECK;
	if (strstr(e, "nokeep") != NULL)
		html_relayout_debug |= RELAYOUT_NOKEEP;
	if (strstr(e, "more") != NULL)
		html_relayout_debug |= RELAYOUT_MORE;
}

/* exported interface documented in html/relayout.h */
double html_relayout_clock(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* exported interface documented in html/relayout.h */
void html_relayout_spent(enum relayout_part part, double ms)
{
	spent[part] += ms;
	times[part]++;
}

/* exported interface documented in html/relayout.h */
void html_relayout_why(const char *w)
{
	if (why == NULL)
		why = w;
}

/* exported interface documented in html/relayout.h */
void html_relayout_changed(struct html_content *c, struct dom_node *node,
		struct dom_event *evt, const char *how)
{
	dom_string *name = NULL, *attr = NULL;
	if (!(html_relayout_debug & RELAYOUT_TIMES))
		return;
	if (node != NULL)
		dom_node_get_node_name(node, &name);
	if (evt != NULL)
		dom_mutation_event_get_attr_name((dom_mutation_event *) evt,
				&attr);
	fprintf(stderr, "RELAYOUT change %s%s %s %s\n", how,
			c->box_conversion_context != NULL ? " (building)" : "",
			name != NULL ? dom_string_data(name) : "-",
			attr != NULL ? dom_string_data(attr) : "-");
	if (name != NULL)
		dom_string_unref(name);
	if (attr != NULL)
		dom_string_unref(attr);
}

/* ---- what forced layouts cost --------------------------------------------- */

/* Where each box with an element is, in tree order: two layouts that put
 * them all in the same places and sizes made the same page. */
struct where {
	struct dom_node *node;
	int x, y, w, h;
};
static struct where *before;
static size_t nbefore, capbefore;
static bool before_failed;

static void where_add(struct where **w, size_t *n, size_t *cap, bool *failed,
		struct box *b)
{
	if (*n == *cap) {
		size_t c = *cap == 0 ? 1024 : *cap * 2;
		struct where *g = realloc(*w, c * sizeof *g);
		if (g == NULL) {
			*failed = true;
			return;
		}
		*w = g;
		*cap = c;
	}
	(*w)[(*n)++] = (struct where) { b->node, b->x, b->y, b->width,
		b->height };
}

static void where_all(struct where **w, size_t *n, size_t *cap, bool *failed,
		struct box *b)
{
	for (; b != NULL && !*failed; b = b->next) {
		if (b->node != NULL)
			where_add(w, n, cap, failed, b);
		where_all(w, n, cap, failed, b->children);
	}
}

/* exported interface documented in html/relayout.h */
void html_relayout_forced_begin(struct html_content *c)
{
	memset(spent, 0, sizeof spent);
	memset(times, 0, sizeof times);
	nbefore = 0;
	before_failed = false;
	if ((html_relayout_debug & RELAYOUT_TIMES) && c->layout != NULL)
		where_all(&before, &nbefore, &capbefore, &before_failed,
				c->layout);
}

/* exported interface documented in html/relayout.h */
void html_relayout_forced_end(struct html_content *c, double ms,
		const char *who)
{
	struct where *after = NULL;
	size_t nafter = 0, capafter = 0;
	bool failed = false, same;
	unsigned boxes = 0;

	if (!(html_relayout_debug & RELAYOUT_TIMES))
		return;
	if (c->layout != NULL)
		where_all(&after, &nafter, &capafter, &failed, c->layout);
	same = !failed && !before_failed && nafter == nbefore &&
			memcmp(after, before, nafter * sizeof *after) == 0;
	boxes = (unsigned) nafter;
	free(after);
	{
		static const char *const names[RELAYOUT_N] = { "parts",
			"whole", "select", "layout", "text", "cq", "normalise",
			"done", "anim", "free", "iframes", "reformat",
			"input", "provisional", "kept", "differ", "svg",
			"svg-replace", "svg-kept" };
		fprintf(stderr, "RELAYOUT forced %.1f ms by %s:", ms, who);
		for (int i = 0; i < RELAYOUT_N; i++)
			if (times[i] > 0)
				fprintf(stderr, " %s %.1f (%u)", names[i], spent[i],
						times[i]);
		fprintf(stderr, " boxes %u %s%s%s\n", boxes,
				same ? "same" : "moved",
				why != NULL ? " why " : "", why != NULL ? why : "");
	}
	why = NULL;
}

/* ---- text measured, timed -------------------------------------------------- */

static const struct gui_layout_table *timed_of;

static nserror timed_width(const struct plot_font_style *fstyle,
		const char *string, size_t length, int *width)
{
	double t0 = html_relayout_clock();
	nserror e = timed_of->width(fstyle, string, length, width);
	spent[RELAYOUT_TEXT] += html_relayout_clock() - t0;
	times[RELAYOUT_TEXT]++;
	return e;
}

static nserror timed_position(const struct plot_font_style *fstyle,
		const char *string, size_t length, int x, size_t *char_offset,
		int *actual_x)
{
	double t0 = html_relayout_clock();
	nserror e = timed_of->position(fstyle, string, length, x, char_offset,
			actual_x);
	spent[RELAYOUT_TEXT] += html_relayout_clock() - t0;
	return e;
}

static nserror timed_split(const struct plot_font_style *fstyle,
		const char *string, size_t length, int x, size_t *char_offset,
		int *actual_x)
{
	double t0 = html_relayout_clock();
	nserror e = timed_of->split(fstyle, string, length, x, char_offset,
			actual_x);
	spent[RELAYOUT_TEXT] += html_relayout_clock() - t0;
	return e;
}

static struct gui_layout_table timed_table = {
	timed_width, timed_position, timed_split
};

/** The font functions a layout uses: timed ones when RELAYOUT_TIMES. */
const struct gui_layout_table *html_relayout_font_func(
		const struct gui_layout_table *f)
{
	if (!(html_relayout_debug & RELAYOUT_TIMES) || f == &timed_table)
		return f;
	timed_of = f;
	return &timed_table;
}
