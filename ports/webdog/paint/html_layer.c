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
 * The painting order (OSSys): see html_layer.h.
 */

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <dom/dom.h>

#include "utils/talloc.h"
#include "utils/errors.h"
#include "netsurf/css.h"
#include "netsurf/plotters.h"
#include "netsurf/plot_paint.h"
#include "netsurf/content.h"
#include "netsurf/browser_window.h"
#include "netsurf/window.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "css/utils.h"
#include "desktop/scrollbar.h"
#include "desktop/gui_internal.h"
#include "desktop/browser_private.h"

#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_construct.h"
#include "html/private.h"
#include "html/gradient.h"
#include "html/transform.h"
#include "html/html_paint.h"
#include "html/webstate.h"
#include "html/html_layer.h"

/* What a box is (box->layer). */
#define L_MEMBER 1	/* painted by its stacking context, in its order */
#define L_CONTEXT 2	/* makes a stacking context */
#define L_TOP 4		/* in the top layer (painted after the page) */
#define L_POSITIONED 8	/* position other than static */
#define L_CB_POSITIONED 16 /* its containing block: the nearest positioned box */
#define L_CB_VIEWPORT 32 /* its containing block: the viewport */
#define L_CLIP_X 64	/* clips what it holds, across */
#define L_CLIP_Y 128	/* and down */

/* A stacking context's members, in the order they are painted. */
struct html_layer {
	unsigned int gen;
	unsigned int n;
	struct box *member[];
};

/* The most elements of the top layer looked at. */
#define TOP_MOST 16

/* ---- what a box is ------------------------------------------------------ */

static bool takes_part(const struct box *b)
{
	switch (b->type) {
	case BOX_BLOCK:
	case BOX_INLINE_BLOCK:
	case BOX_FLEX:
	case BOX_INLINE_FLEX:
	case BOX_TABLE:
		return true;
	case BOX_INLINE:
		return b->object != NULL;
	default:
		return false;
	}
}

static bool is_float(const struct box *b)
{
	return b->type == BOX_FLOAT_LEFT || b->type == BOX_FLOAT_RIGHT;
}

/* The box a box's x and y are from (as box_coords goes). */
static struct box *coord_parent(const struct box *b)
{
	return is_float(b) ? b->float_container : b->parent;
}

/* What a style makes of a box, but the top layer (and *z its z-index in
 * its context's order). */
static uint8_t kind_of(const struct box *b, const css_computed_style *s,
		int32_t *z)
{
	uint8_t k = 0, pos;
	int32_t zi = 0;
	bool zset, flex_item, context;
	css_fixed opacity = INTTOFIX(1);
	lwc_string *t;

	*z = 0;
	if (s == NULL)
		return b->parent == NULL ? L_CONTEXT : 0;
	pos = css_computed_position(s);
	if (pos == CSS_POSITION_ABSOLUTE)
		k |= L_CB_POSITIONED;
	else if (pos == CSS_POSITION_FIXED)
		k |= L_CB_VIEWPORT;
	if (pos != CSS_POSITION_STATIC)
		k |= L_POSITIONED;
	if (b->parent != NULL && (b->object != NULL ||
			b->type == BOX_BLOCK || b->type == BOX_INLINE_BLOCK ||
			b->type == BOX_FLEX || b->type == BOX_INLINE_FLEX ||
			b->type == BOX_TABLE_CELL)) {
		if (box_overflow_x(b) != CSS_OVERFLOW_VISIBLE)
			k |= L_CLIP_X;
		if (box_overflow_y(b) != CSS_OVERFLOW_VISIBLE)
			k |= L_CLIP_Y;
	}
	if (b->parent == NULL)
		return k | L_CONTEXT;
	if (!takes_part(b))
		return k;

	zset = css_computed_z_index(s, &zi) == CSS_Z_INDEX_SET;
	flex_item = b->parent->type == BOX_FLEX ||
			b->parent->type == BOX_INLINE_FLEX;
	context = pos == CSS_POSITION_FIXED || pos == CSS_POSITION_STICKY ||
			(zset && (pos != CSS_POSITION_STATIC || flex_item));
	if (!context) {
		css_computed_opacity(s, &opacity);
		context = opacity < INTTOFIX(1);
	}
	if (!context) {
		t = NULL;
		context = css_computed_transform(s, &t) == CSS_TRANSFORM_SET &&
				t != NULL;
	}
	if (!context) {
		t = NULL;
		css_computed_filter(s, &t);
		context = t != NULL;
	}
	if (!context) {
		t = NULL;
		css_computed_clip_path(s, &t);
		context = t != NULL;
	}
	if (!context) {
		t = NULL;
		css_computed_mask_image(s, &t);
		context = t != NULL;
	}
	if (!context)
		context = css_computed_isolation(s) == CSS_ISOLATION_ISOLATE;
	if (!context) {
		unsigned w = html_layer_will_change(s);
		context = (w & HTML_WILL_CONTEXT) != 0 ||
				((w & HTML_WILL_CONTEXT_Z) != 0 &&
				 (pos != CSS_POSITION_STATIC || flex_item));
	}
	if (context)
		k |= L_CONTEXT;
	if (context || pos != CSS_POSITION_STATIC)
		k |= L_MEMBER;
	if (zset && (pos != CSS_POSITION_STATIC || flex_item))
		*z = zi;
	return k;
}

unsigned html_layer_will_change(const css_computed_style *s)
{
	static const struct { const char *name; unsigned what; } names[] = {
		{ "opacity", HTML_WILL_CONTEXT },
		{ "transform", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "-webkit-transform", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "translate", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "rotate", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "scale", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "perspective", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "filter", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "-webkit-filter", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "backdrop-filter", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "-webkit-backdrop-filter", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "contain", HTML_WILL_CONTEXT | HTML_WILL_HOLD },
		{ "clip-path", HTML_WILL_CONTEXT },
		{ "-webkit-clip-path", HTML_WILL_CONTEXT },
		{ "mask", HTML_WILL_CONTEXT },
		{ "mask-image", HTML_WILL_CONTEXT },
		{ "mask-border", HTML_WILL_CONTEXT },
		{ "-webkit-mask", HTML_WILL_CONTEXT },
		{ "-webkit-mask-image", HTML_WILL_CONTEXT },
		{ "isolation", HTML_WILL_CONTEXT },
		{ "mix-blend-mode", HTML_WILL_CONTEXT },
		{ "position", HTML_WILL_CONTEXT | HTML_WILL_HOLD_ABSOLUTE },
		{ "z-index", HTML_WILL_CONTEXT_Z },
	};
	lwc_string *t = NULL;
	const char *p, *end;
	unsigned what = 0;
	if (s == NULL || css_computed_will_change(s, &t) !=
			CSS_WILL_CHANGE_SET || t == NULL)
		return 0;
	p = lwc_string_data(t);
	end = p + lwc_string_length(t);
	while (p < end) {
		const char *e = memchr(p, ' ', end - p);
		size_t n;
		if (e == NULL)
			e = end;
		n = e - p;
		for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
			if (strlen(names[i].name) == n &&
					memcmp(names[i].name, p, n) == 0)
				what |= names[i].what;
		p = e + 1;
	}
	return what;
}

bool html_layer_same(const css_computed_style *a, const css_computed_style *b)
{
	/* (as for a box in flow of a block: the parent's kind is not known
	 * here, so a z-index is compared whole) */
	struct box fake;
	int32_t za, zb;
	uint8_t ka, kb;
	if (a == b)
		return true;
	if (a == NULL || b == NULL)
		return false;
	memset(&fake, 0, sizeof fake);
	fake.type = BOX_BLOCK;
	fake.parent = &fake;
	ka = kind_of(&fake, a, &za);
	kb = kind_of(&fake, b, &zb);
	if (ka != kb)
		return false;
	if (css_computed_z_index(a, &za) != css_computed_z_index(b, &zb))
		return false;
	return za == zb;
}

/* The elements of the top layer, for a document; how many. */
static unsigned int top_layer(const html_content *html, dom_node **top,
		bool *modal)
{
	return html_state_top_layer(html, top, modal, TOP_MOST);
}

/* Finds what a box is, for this generation. */
static uint8_t stamp(const html_content *html, struct box *b,
		dom_node *const *top, unsigned int ntop)
{
	int32_t z;
	uint8_t k = kind_of(b, b->style, &z);
	if (ntop > 0 && b->node != NULL && b->parent != NULL &&
			takes_part(b))
		for (unsigned int i = 0; i < ntop; i++)
			if (top[i] == b->node) {
				k = (k & ~L_MEMBER) | L_TOP | L_CONTEXT;
				break;
			}
	b->layer = k;
	b->layer_z = z;
	b->layer_style = b->style;
	b->layer_gen = html->layer_gen;
	return k;
}

/* Whether a box is painted by a stacking context, or the top layer, not
 * where it is in the tree. */
static inline bool apart(const html_content *html, struct box *b)
{
	if (b->layer_gen != html->layer_gen ||
			(b->layer & (L_MEMBER | L_TOP)) == 0)
		return false;
	if (b->layer_style != b->style) {
		/* (given a style in place, by a transition or an animation:
		 * if that moves it, the order is found again after this
		 * painting, which keeps to the one it began with) */
		int32_t z;
		uint8_t k = kind_of(b, b->style, &z);
		if ((k & (L_MEMBER | L_CONTEXT)) !=
				(b->layer & (L_MEMBER | L_CONTEXT)) ||
				z != b->layer_z)
			((html_content *) html)->layer_stale = true;
	}
	return true;
}

/* The order of two members: by z-index, then as they came (index). */
struct entry {
	struct box *box;
	unsigned int index;
};

static int entry_order(const void *a, const void *b)
{
	const struct entry *p = a, *q = b;
	if (p->box->layer_z != q->box->layer_z)
		return p->box->layer_z < q->box->layer_z ? -1 : 1;
	return p->index < q->index ? -1 : p->index > q->index;
}

/* A stacking context's members, found if they are not known for this
 * generation (NULL if there are none, or no memory). */
static struct html_layer *layers_of(const html_content *html, struct box *s)
{
	dom_node *top[TOP_MOST];
	bool modal[TOP_MOST];
	unsigned int ntop, n = 0, cap = 0;
	struct entry *e = NULL;
	struct html_layer *l;
	struct box *c;

	if (s->layers != NULL) {
		if (s->layers->gen == html->layer_gen)
			return s->layers->n > 0 ? s->layers : NULL;
		talloc_free(s->layers);
		s->layers = NULL;
	}
	ntop = top_layer(html, top, modal);

	/* (each box under it, but not under a context of its own nor in the
	 * top layer) */
	c = s->children;
	while (c != NULL) {
		uint8_t k = stamp(html, c, top, ntop);
		if ((k & L_MEMBER) != 0) {
			if (n == cap) {
				struct entry *more;
				cap = cap == 0 ? 16 : cap * 2;
				more = realloc(e, cap * sizeof *e);
				if (more == NULL) {
					free(e);
					return NULL;
				}
				e = more;
			}
			e[n].box = c;
			e[n].index = n;
			n++;
		}
		if ((k & (L_CONTEXT | L_TOP)) == 0 && c->children != NULL) {
			c = c->children;
			continue;
		}
		while (c != NULL && c->next == NULL) {
			c = c->parent;
			if (c == s)
				c = NULL;
		}
		if (c != NULL)
			c = c->next;
	}

	l = talloc_size(s, sizeof *l + n * sizeof l->member[0]);
	if (l == NULL) {
		free(e);
		return NULL;
	}
	if (n > 1)
		qsort(e, n, sizeof *e, entry_order);
	l->gen = html->layer_gen;
	l->n = n;
	for (unsigned int i = 0; i < n; i++)
		l->member[i] = e[i].box;
	free(e);
	s->layers = l;
	return n > 0 ? l : NULL;
}

/* Whether a box makes a stacking context (found now if it is not known). */
static bool is_context(const html_content *html, struct box *b)
{
	if (b->layer_gen != html->layer_gen) {
		dom_node *top[TOP_MOST];
		bool modal[TOP_MOST];
		unsigned int ntop = top_layer(html, top, modal);
		stamp(html, b, top, ntop);
	}
	return (b->layer & L_CONTEXT) != 0;
}

/* ---- where a member is, and what clips it ------------------------------- */

/* The most rounded boxes a member is clipped by. */
#define ROUND_MOST 4

/* A member of a context: where the box it is placed in places what it holds
 * (*bx, *by, page coordinates as the context's are, cx and cy its own), and
 * the clip from the boxes on its containing block's chain that clip their
 * overflow (device pixels at scale, within clip), with the rounded padding
 * boxes of those whose corners are rounded (*nround of them, nearest
 * first). False if it is not under the context. */
static bool member_place(const html_content *html, struct box *s,
		struct box *m, int cx, int cy, float scale,
		const struct rect *clip, int *bx, int *by, struct rect *within,
		struct plot_rrect *round, unsigned int *nround)
{
	struct box *chain[64];
	int ox[64], oy[64];
	unsigned int k = 0;
	struct box *a;
	uint8_t mode;
	int x = cx, y = cy;

	*nround = 0;
	for (a = m; a != NULL && a != s && k < 64; a = coord_parent(a))
		chain[k++] = a;
	if (a != s) {
		/* (a float whose float container is outside the context: from
		 * the page's coordinates, unclipped) */
		int sx, sy, px, py;
		if (a != NULL || coord_parent(m) == NULL)
			return false;
		box_coords(s, &sx, &sy);
		sx -= scrollbar_get_offset(s->scroll_x);
		sy -= scrollbar_get_offset(s->scroll_y);
		a = coord_parent(m);
		box_coords(a, &px, &py);
		*bx = cx + px - scrollbar_get_offset(a->scroll_x) - sx;
		*by = cy + py - scrollbar_get_offset(a->scroll_y) - sy;
		*within = *clip;
		return true;
	}
	/* (from the context down: each one's padding box's top left, and
	 * where what it holds is placed) */
	for (unsigned int j = k; j-- > 1; ) {
		a = chain[j];
		ox[j] = x + a->x;
		oy[j] = y + a->y;
		x = ox[j] - scrollbar_get_offset(a->scroll_x);
		y = oy[j] - scrollbar_get_offset(a->scroll_y);
	}
	*bx = x;
	*by = y;
	*within = *clip;
	/* (from the member up: the boxes on its containing block's chain) */
	mode = m->layer & (L_CB_POSITIONED | L_CB_VIEWPORT);
	for (unsigned int j = 1; j < k; j++) {
		a = chain[j];
		if (mode == L_CB_VIEWPORT ||
				(mode == L_CB_POSITIONED &&
				!(a->layer & L_POSITIONED)))
			continue;
		if (a->layer & L_CLIP_X) {
			int x0 = ox[j] * scale;
			int x1 = (ox[j] + a->padding[LEFT] + a->width +
					a->padding[RIGHT]) * scale;
			if (within->x0 < x0) within->x0 = x0;
			if (within->x1 > x1) within->x1 = x1;
		}
		if (a->layer & L_CLIP_Y) {
			int y0 = oy[j] * scale;
			int y1 = (oy[j] + a->padding[TOP] + a->height +
					a->padding[BOTTOM]) * scale;
			if (within->y0 < y0) within->y0 = y0;
			if (within->y1 > y1) within->y1 = y1;
		}
		/* (and within its rounded corners, as what it holds in flow) */
		if ((a->layer & (L_CLIP_X | L_CLIP_Y)) == (L_CLIP_X | L_CLIP_Y) &&
				*nround < ROUND_MOST && html_paint_radii(html, a,
				ox[j] * scale, oy[j] * scale, scale,
				&round[*nround])) {
			html_paint_rrect_inset(&round[*nround],
					a->border[TOP].width * scale,
					a->border[RIGHT].width * scale,
					a->border[BOTTOM].width * scale,
					a->border[LEFT].width * scale);
			(*nround)++;
		}
		mode = a->layer & (L_CB_POSITIONED | L_CB_VIEWPORT);
	}
	return true;
}

static bool paint_member(const html_content *html, struct box *s,
		struct box *m, int cx, int cy, const struct rect *clip,
		float scale, colour bg, const struct redraw_context *ctx)
{
	struct rect within;
	struct plot_rrect round[ROUND_MOST];
	unsigned int nround, i;
	int bx, by;
	bool ok = true;
	if (!member_place(html, s, m, cx, cy, scale, clip, &bx, &by, &within,
			round, &nround) ||
			within.x0 >= within.x1 || within.y0 >= within.y1)
		return true;
	for (i = 0; ok && i < nround; i++)
		ok = ctx->plot->clip(ctx, &within) == NSERROR_OK &&
				html_paint_clip_begin(ctx, &round[i], &within);
	ok = ok && html_redraw_box(html, m, bx, by, &within, scale, bg, ctx);
	while (i-- > 0)
		ok = html_paint_end(ctx) && ok;
	return ok && ctx->plot->clip(ctx, clip) == NSERROR_OK;
}

/* ---- painting ------------------------------------------------------------ */

bool html_layer_children(const html_content *html, struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		float scale, colour bg, const struct redraw_context *ctx)
{
	struct html_layer *l = NULL;
	unsigned int i = 0;
	int cx = x_parent + box->x - scrollbar_get_offset(box->scroll_x);
	int cy = y_parent + box->y - scrollbar_get_offset(box->scroll_y);
	struct box *c;

	if (box->children == NULL)
		return true;
	if (is_context(html, box))
		l = layers_of(html, box);

	/* below zero */
	for (; l != NULL && i < l->n && l->member[i]->layer_z < 0; i++)
		if (!paint_member(html, box, l->member[i], cx, cy, clip,
				scale, bg, ctx))
			return false;
	/* in flow, then floats */
	for (c = box->children; c != NULL; c = c->next) {
		if (is_float(c) || apart(html, c))
			continue;
		if (!html_redraw_box(html, c, cx, cy, clip, scale, bg, ctx))
			return false;
	}
	for (c = box->float_children; c != NULL; c = c->next_float)
		if (!html_redraw_box(html, c, cx, cy, clip, scale, bg, ctx))
			return false;
	/* zero (and positioned with z-index auto), then above */
	for (; l != NULL && i < l->n; i++)
		if (!paint_member(html, box, l->member[i], cx, cy, clip,
				scale, bg, ctx))
			return false;
	return true;
}

/* ---- the top layer ------------------------------------------------------- */

/* The viewport: its top left in the page and its size (page pixels). */
static void viewport(const html_content *html, int *sx, int *sy, int *vw,
		int *vh)
{
	struct browser_window *bw = html->bw;
	float scale;
	*sx = *sy = 0;
	*vw = html->base.available_width;
	*vh = html->base.available_height;
	if (bw == NULL)
		return;
	if (bw->window != NULL) {
		guit->window->get_scroll(bw->window, sx, sy);
	} else {
		*sx = bw->scroll_x != NULL ? scrollbar_get_offset(bw->scroll_x) : 0;
		*sy = bw->scroll_y != NULL ? scrollbar_get_offset(bw->scroll_y) : 0;
	}
	browser_window_get_dimensions(bw, vw, vh);
	scale = bw->scale > 0 ? bw->scale : 1;
	*sx /= scale;
	*sy /= scale;
	*vw /= scale;
	*vh /= scale;
}

/* An element's box, if it is in the document's tree now. */
static struct box *box_in_tree(const html_content *html, dom_node *n)
{
	struct box *b = box_for_node(n), *a;
	if (b == NULL || b->style == NULL || html->layout == NULL)
		return NULL;
	for (a = b; a->parent != NULL; a = a->parent)
		;
	return a == html->layout && b != html->layout ? b : NULL;
}

/* Where a box's x and y are from, in the page (box_coords' terms). */
static void parent_origin(struct box *b, int *x, int *y)
{
	struct box *p = coord_parent(b);
	box_coords(p, x, y);
	*x -= scrollbar_get_offset(p->scroll_x);
	*y -= scrollbar_get_offset(p->scroll_y);
}

/* A box of the top layer laid out against the viewport, put where the
 * viewport is now. */
static void top_place(struct box *b, int sx, int sy)
{
	int px, py;
	if (b->layer_top_x == INT_MIN)
		return;
	parent_origin(b, &px, &py);
	b->x = sx + b->layer_top_x - px;
	b->y = sy + b->layer_top_y - py;
}

void html_layer_laid_out(html_content *html, int width, int height)
{
	dom_node *top[TOP_MOST];
	bool modal[TOP_MOST];
	unsigned int ntop;
	int sx, sy, vw, vh;

	html->layer_gen++;
	html->layer_stale = false;
	ntop = top_layer(html, top, modal);
	if (ntop == 0)
		return;
	viewport(html, &sx, &sy, &vw, &vh);
	if (html->bw == NULL) {
		vw = width;
		vh = height;
	}
	for (unsigned int i = 0; i < ntop; i++) {
		struct box *b = box_in_tree(html, top[i]);
		if (b == NULL)
			continue;
		if (layout_top_layer(html, b, vw, vh)) {
			b->layer_top_x = b->x;
			b->layer_top_y = b->y;
		} else {
			b->layer_top_x = b->layer_top_y = INT_MIN;
		}
	}
	/* (outermost first: twice, for one inside another) */
	for (int pass = 0; pass < 2; pass++)
		for (unsigned int i = 0; i < ntop; i++) {
			struct box *b = box_in_tree(html, top[i]);
			if (b != NULL)
				top_place(b, sx, sy);
		}
}

void html_layer_changed(html_content *html)
{
	html->layer_gen++;
}

/* A box's ::backdrop style, or NULL. */
static const css_computed_style *backdrop_of(const struct box *b)
{
	if (b->styles == NULL)
		return NULL;
	return b->styles->styles[CSS_PSEUDO_ELEMENT_BACKDROP];
}

/* Paints a ::backdrop over the viewport's area (device pixels). */
static bool paint_backdrop(const html_content *html,
		const css_computed_style *s, const struct rect *area,
		const struct rect *clip, float scale,
		const struct redraw_context *ctx)
{
	css_color c = 0;
	lwc_string *image = NULL;
	struct rect r = *area;
	if (r.x0 < clip->x0) r.x0 = clip->x0;
	if (r.y0 < clip->y0) r.y0 = clip->y0;
	if (r.x1 > clip->x1) r.x1 = clip->x1;
	if (r.y1 > clip->y1) r.y1 = clip->y1;
	if (r.x0 >= r.x1 || r.y0 >= r.y1)
		return true;
	if (ctx->plot->clip(ctx, &r) != NSERROR_OK)
		return false;
	css_computed_background_color(s, &c);
	if ((c >> 24) != 0) {
		plot_style_t fill = { .fill_type = PLOT_OP_TYPE_SOLID,
			.fill_colour = nscss_color_to_ns(c) & 0xffffff };
		bool group = (c >> 24) < 0xff && ctx->plot->paint != NULL;
		if (group) {
			struct plot_paint_op op;
			memset(&op, 0, sizeof op);
			op.kind = PLOT_PAINT_GROUP_BEGIN;
			op.u.group.x0 = r.x0;
			op.u.group.y0 = r.y0;
			op.u.group.x1 = r.x1;
			op.u.group.y1 = r.y1;
			op.u.group.opacity = (c >> 24) / 255.0f;
			if (ctx->plot->paint(ctx, &op) != NSERROR_OK)
				return false;
		}
		if ((group || (c >> 24) == 0xff) &&
				ctx->plot->rectangle(ctx, &fill, &r) != NSERROR_OK)
			return false;
		if (group && !html_paint_end(ctx))
			return false;
	}
	if (css_computed_background_image(s, &image) ==
			CSS_BACKGROUND_IMAGE_IMAGE && image != NULL &&
			html_gradient_is(image) &&
			!html_gradient_redraw(ctx, image, s, &html->unit_len_ctx,
					area, &r, scale))
		return false;
	return true;
}

bool html_layer_top(const html_content *html, int x, int y,
		const struct rect *clip, float scale, colour bg,
		const struct redraw_context *ctx)
{
	html_content *h = (html_content *) html;
	dom_node *top[TOP_MOST];
	bool modal[TOP_MOST];
	struct box *b[TOP_MOST];
	unsigned int ntop = top_layer(html, top, modal);
	int sx, sy, vw, vh;
	bool ok = true;

	if (ntop > 0) {
		viewport(html, &sx, &sy, &vw, &vh);
		for (unsigned int i = 0; i < ntop; i++)
			b[i] = box_in_tree(html, top[i]);
		for (int pass = 0; pass < 2; pass++)
			for (unsigned int i = 0; i < ntop; i++)
				if (b[i] != NULL)
					top_place(b[i], sx, sy);
		for (unsigned int i = 0; ok && i < ntop; i++) {
			const css_computed_style *bs;
			int px, py;
			if (b[i] == NULL)
				continue;
			bs = backdrop_of(b[i]);
			if (bs != NULL) {
				struct rect area = {
					(int) floorf((x + sx) * scale),
					(int) floorf((y + sy) * scale),
					(int) ceilf((x + sx + vw) * scale),
					(int) ceilf((y + sy + vh) * scale) };
				ok = paint_backdrop(html, bs, &area, clip, scale,
						ctx);
			}
			parent_origin(b[i], &px, &py);
			ok = ok && ctx->plot->clip(ctx, clip) == NSERROR_OK &&
				html_redraw_box(html, b[i], x + px, y + py, clip,
						scale, bg, ctx);
		}
		/* (moved with the scroll: a scroll draws the window again) */
		h->scroll_dependent = true;
		h->sticky_overflow = h->layout_gen + 1;
	}
	if (h->layer_stale) {
		h->layer_stale = false;
		h->layer_gen++;
	}
	return ok;
}

/* ---- what is under a point ------------------------------------------------ */

static dom_string *inert_name;

static bool is_inert(const struct box *b)
{
	bool has = false;
	dom_node_type t;
	if (b->node == NULL || b->type == BOX_TEXT ||
			b->type == BOX_INLINE_END)
		return false;
	if (inert_name == NULL && dom_string_create_interned(
			(const uint8_t *) "inert", 5, &inert_name) != DOM_NO_ERR)
		return false;
	if (dom_node_get_node_type(b->node, &t) != DOM_NO_ERR ||
			t != DOM_ELEMENT_NODE)
		return false;
	return dom_element_has_attribute((dom_element *) b->node, inert_name,
			&has) == DOM_NO_ERR && has;
}

/* Whether a box may itself be what is under the pointer: not one hidden, nor
 * one whose pointer-events is none (what is in it may still be, if it says
 * otherwise). A box with no style of its own is as what it is in. */
static bool takes_pointer(const struct box *b)
{
	while (b != NULL && b->style == NULL)
		b = b->parent;
	return b == NULL ||
		(css_computed_visibility(b->style) != CSS_VISIBILITY_HIDDEN &&
		css_computed_pointer_events(b->style) !=
				CSS_POINTER_EVENTS_NONE);
}

static struct box *hit_box(const html_content *html, struct box *b,
		int ox, int oy, int px, int py);

/* A member of a context, as paint_member paints it. */
static struct box *hit_member(const html_content *html, struct box *s,
		struct box *m, int cx, int cy, int px, int py)
{
	struct rect all = { INT_MIN / 2, INT_MIN / 2, INT_MAX / 2, INT_MAX / 2 };
	struct rect within;
	struct plot_rrect round[ROUND_MOST];
	unsigned int nround;
	int bx, by;
	/* (one that stays put in the window is where the scroll has it now, not
	 * where the last painting had it) */
	if ((m->flags & FIXED_VIEW) || (m->style != NULL &&
			css_computed_position(m->style) == CSS_POSITION_STICKY))
		html_redraw_place_fixed((html_content *) html, m);
	if (!member_place(html, s, m, cx, cy, 1, &all, &bx, &by, &within,
			round, &nround) ||
			px < within.x0 || px >= within.x1 ||
			py < within.y0 || py >= within.y1)
		return NULL;
	return hit_box(html, m, bx, by, px, py);
}

/* The topmost box painted at a point (page coordinates) of a box and what
 * it paints, placed from (ox, oy); NULL if none. */
static struct box *hit_box(const html_content *html, struct box *b,
		int ox, int oy, int px, int py)
{
	struct html_layer *l = NULL;
	struct box *c, *found;
	int bx = ox + b->x, by = oy + b->y, lx, ly, cx, cy;
	int pw, ph;
	bool border, inside;
	float m[6], inv[6];
	unsigned int i;

	if (html_box_transform(&html->unit_len_ctx, b, m) &&
			html_transform_invert(m, inv)) {
		float tx, ty;
		html_transform_point(inv, px - bx, py - by, &tx, &ty);
		px = bx + (int) floorf(tx);
		py = by + (int) floorf(ty);
	}
	lx = px - bx;
	ly = py - by;
	pw = b->padding[LEFT] + b->width + b->padding[RIGHT];
	ph = b->padding[TOP] + b->height + b->padding[BOTTOM];
	border = lx >= -b->border[LEFT].width &&
			lx < pw + b->border[RIGHT].width &&
			ly >= -b->border[TOP].width &&
			ly < ph + b->border[BOTTOM].width;
	if (b->list_marker != NULL && !border) {
		struct box *lm = b->list_marker;
		int mx = lm->x - b->x, my = lm->y - b->y;
		border = lx >= mx - lm->border[LEFT].width &&
			lx < mx + lm->padding[LEFT] + lm->width +
			lm->padding[RIGHT] + lm->border[RIGHT].width &&
			ly >= my - lm->border[TOP].width &&
			ly < my + lm->padding[TOP] + lm->height +
			lm->padding[BOTTOM] + lm->border[BOTTOM].width;
	}
	if (!border && b->parent != NULL && !(lx >= b->descendant_x0 &&
			lx < b->descendant_x1 + 1 && ly >= b->descendant_y0 &&
			ly < b->descendant_y1 + 1))
		return NULL;
	if (is_inert(b))
		return NULL;
	inside = (b->layer_gen == html->layer_gen ?
			!(b->layer & L_CLIP_X) || (lx >= 0 && lx < pw) :
			true) &&
		(b->layer_gen == html->layer_gen ?
			!(b->layer & L_CLIP_Y) || (ly >= 0 && ly < ph) :
			true);
	cx = bx - scrollbar_get_offset(b->scroll_x);
	cy = by - scrollbar_get_offset(b->scroll_y);

	if (b->children != NULL && !b->object && !b->iframe &&
			is_context(html, b))
		l = layers_of(html, b);
	/* (in the reverse of the painting order) */
	for (i = l != NULL ? l->n : 0; i > 0 &&
			l->member[i - 1]->layer_z >= 0; i--)
		if ((found = hit_member(html, b, l->member[i - 1], cx, cy,
				px, py)) != NULL)
			return found;
	if (inside && !b->object && !b->iframe) {
		struct box *last = NULL;
		for (c = b->float_children; c != NULL; c = c->next_float)
			last = c;
		/* (floats: their list has no way back; few) */
		while (last != NULL) {
			struct box *p = NULL;
			if ((found = hit_box(html, last, cx, cy, px, py)) != NULL)
				return found;
			for (c = b->float_children; c != last; c = c->next_float)
				p = c;
			last = p;
		}
		for (c = b->last; c != NULL; c = c->prev) {
			if (is_float(c) || apart(html, c))
				continue;
			if ((found = hit_box(html, c, cx, cy, px, py)) != NULL)
				return found;
		}
	}
	for (; i > 0; i--)
		if ((found = hit_member(html, b, l->member[i - 1], cx, cy,
				px, py)) != NULL)
			return found;
	return border && takes_pointer(b) ? b : NULL;
}

/* The path found last: the boxes from the root down to the one found,
 * with box_at_point's box_x and box_y for each. */
static struct {
	const html_content *html;
	int x, y;
	unsigned int n;
	struct box *box[64];
	int bx[64], by[64];
} path;

struct box *html_layer_box_at(const html_content *html, struct box *box,
		int x, int y, int *box_x, int *box_y)
{
	unsigned int i;

	if (box == html->layout && box != NULL) {
		dom_node *top[TOP_MOST];
		bool modal[TOP_MOST];
		unsigned int ntop = top_layer(html, top, modal), k = 0;
		struct box *found = NULL, *chain[64], *a;
		int X0 = *box_x, Y0 = *box_y, cx, cy;
		/* (box_x and box_y place what the root holds: from the page's
		 * coordinates, these) */
		int dx = X0 - box->x + scrollbar_get_offset(box->scroll_x);
		int dy = Y0 - box->y + scrollbar_get_offset(box->scroll_y);

		path.html = NULL;
		/* the top layer first, the last to come in topmost; a modal
		 * dialog's backdrop hides what is under it */
		while (found == NULL && ntop-- > 0) {
			struct box *b = box_in_tree(html, top[ntop]);
			int px, py;
			if (b == NULL)
				continue;
			parent_origin(b, &px, &py);
			found = hit_box(html, b, dx + px, dy + py, x, y);
			if (found == NULL && modal[ntop])
				found = b;
		}
		if (found == NULL) {
			found = hit_box(html, box, dx, dy, x, y);
		}
		if (found == NULL || found == box)
			return NULL;
		for (a = found; a != NULL && a != box && k < 64;
				a = coord_parent(a))
			chain[k++] = a;
		if (a != box)
			return box_at_point(&html->unit_len_ctx, box, x, y,
					box_x, box_y);
		cx = X0;
		cy = Y0;
		path.n = 0;
		while (k-- > 0) {
			a = chain[k];
			cx += a->x - scrollbar_get_offset(a->scroll_x);
			cy += a->y - scrollbar_get_offset(a->scroll_y);
			path.box[path.n] = a;
			path.bx[path.n] = cx;
			path.by[path.n] = cy;
			path.n++;
		}
		path.html = html;
		path.x = x;
		path.y = y;
		*box_x = path.bx[0];
		*box_y = path.by[0];
		return path.box[0];
	}
	if (path.html == html && path.x == x && path.y == y)
		for (i = 0; i < path.n; i++)
			if (path.box[i] == box) {
				if (i + 1 == path.n)
					return NULL;
				*box_x = path.bx[i + 1];
				*box_y = path.by[i + 1];
				return path.box[i + 1];
			}
	return box_at_point(&html->unit_len_ctx, box, x, y, box_x, box_y);
}

/* The node of the innermost inline element that a box of a line is in: an
 * element's boxes on a line are its own, what it holds, and its end, one after
 * the other, and may begin in an earlier line's container (a block in it parts
 * them). NULL if it is in none. */
static dom_node *inline_node(const struct box *b)
{
	const struct box *c = b->parent, *s = b->prev;

	while (c != NULL && c->type == BOX_INLINE_CONTAINER) {
		while (s != NULL) {
			if (s->type == BOX_INLINE_END && s->inline_end != NULL)
				/* (one that ended before: past all of it) */
				s = s->inline_end;
			else if (s->type == BOX_INLINE && s->node != NULL &&
					s->inline_end != NULL)
				return s->node;
			if (s->prev == NULL)
				c = s->parent;
			s = s->prev;
		}
		do {
			c = c != NULL ? c->prev : NULL;
		} while (c != NULL && c->type != BOX_INLINE_CONTAINER);
		if (c != NULL)
			s = c->last;
	}
	return NULL;
}

/* exported interface documented in html_layer.h */
dom_node *html_layer_node_at(const html_content *html, int x, int y,
		struct box **frame)
{
	struct box *b = html->layout, *next;
	dom_node *n = NULL, *of;
	int bx, by;

	if (frame != NULL)
		*frame = NULL;
	if (b == NULL)
		return NULL;
	bx = b->margin[LEFT];
	by = b->margin[TOP];
	while ((next = html_layer_box_at(html, b, x, y, &bx, &by)) != NULL) {
		b = next;
		of = b->node;
		if (of == NULL && b->type == BOX_INLINE_END &&
				b->inline_end != NULL)
			of = b->inline_end->node;
		if (of == NULL && b->type != BOX_INLINE_CONTAINER)
			of = inline_node(b);
		if (of != NULL)
			n = of;
		if (b->iframe != NULL && frame != NULL)
			*frame = b;
	}
	return n;
}
