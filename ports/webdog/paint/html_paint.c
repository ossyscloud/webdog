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
 * A box's painting through the drawing layer (OSSys): see html_paint.h.
 *
 * libcss keeps these properties as text in a form of its own (its
 * parse/properties/webpaint.c): a length "<value>:<css_unit>" (a calc()
 * of mixed units as its expression's number), a colour "#aarrggbb" or "c"
 * (currentColor), items of a list ended by ";".
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils/errors.h"
#include "netsurf/plotters.h"
#include "netsurf/plot_paint.h"
#include "netsurf/content.h"
#include "content/content.h"
#include "css/utils.h"
#include "utils/nsurl.h"
#include "netsurf/content_type.h"
#include "html/html.h"
#include "html/object.h"

#include "html/box.h"
#include "html/private.h"
#include "html/layout.h"
#include "html/gradient.h"
#include "html/transform.h"
#include "html/html_paint.h"

/* The box html_paint_box is drawing as a group (not made one again). */
static const struct box *painting;

/* The most pixels each way a transformed group may have (else only its
 * translation is drawn). */
#define MOST_SIDE 4096

/* ---- reading libcss's text ----------------------------------------------- */

/* A length at *s ("<value>:<unit>"), in device pixels, a percentage of
 * reference; *s moved past it. */
static bool read_length(const struct html_content *html,
		const css_computed_style *style, const char **s, float reference,
		float scale, float *px)
{
	char *end;
	double v = strtod(*s, &end);
	long u;
	css_unit unit;
	if (end == *s || *end != ':')
		return false;
	u = strtol(end + 1, &end, 10);
	*s = end;
	unit = (css_unit) u;
	if (unit == CSS_UNIT_PCT) {
		*px = (float) (v * reference / 100);
	} else if (unit == CSS_UNIT_CALC) {
		*px = FIXTOFLT(css_unit_calc2device_px(style, &html->unit_len_ctx,
				(css_fixed) (long) v, FLTTOFIX(reference / scale))) * scale;
	} else {
		*px = FIXTOFLT(css_unit_len2device_px(style, &html->unit_len_ctx,
				FLTTOFIX(v), unit)) * scale;
	}
	return true;
}

static const char *skip_spaces(const char *s)
{
	while (*s == ' ')
		s++;
	return s;
}

/* A colour at *s: "#aarrggbb", or "c" for currentColor. */
static bool read_colour(const css_computed_style *style, const char **s,
		uint32_t *argb)
{
	const char *p = skip_spaces(*s);
	if (*p == 'c') {
		css_color c = 0;
		css_computed_color(style, &c);
		*argb = c;
		*s = p + 1;
		return true;
	}
	if (*p == '#') {
		char *end;
		*argb = (uint32_t) strtoul(p + 1, &end, 16);
		*s = end;
		return true;
	}
	return false;
}

/* ---- groups -------------------------------------------------------------- */

static bool paint(const struct redraw_context *ctx, struct plot_paint_op *op)
{
	return ctx->plot->paint(ctx, op) == NSERROR_OK;
}

bool html_paint_end(const struct redraw_context *ctx)
{
	struct plot_paint_op op;
	memset(&op, 0, sizeof op);
	op.kind = PLOT_PAINT_GROUP_END;
	return paint(ctx, &op);
}

bool html_paint_clip_begin(const struct redraw_context *ctx,
		const struct plot_rrect *shape, const struct rect *bounds)
{
	struct plot_paint_op op;
	memset(&op, 0, sizeof op);
	op.kind = PLOT_PAINT_GROUP_BEGIN;
	op.u.group.x0 = bounds->x0;
	op.u.group.y0 = bounds->y0;
	op.u.group.x1 = bounds->x1;
	op.u.group.y1 = bounds->y1;
	op.u.group.opacity = 1;
	op.u.group.clipped = true;
	op.u.group.clip = *shape;
	return paint(ctx, &op);
}

/* The box and what it holds, in its own coordinates (from the top left of
 * its padding box, page pixels). */
static void extents(const struct box *box, int *x0, int *y0, int *x1, int *y1)
{
	*x0 = -box->border[LEFT].width;
	*y0 = -box->border[TOP].width;
	*x1 = box->padding[LEFT] + box->width + box->padding[RIGHT] +
			box->border[RIGHT].width;
	*y1 = box->padding[TOP] + box->height + box->padding[BOTTOM] +
			box->border[BOTTOM].width;
	if (box->descendant_x0 < *x0) *x0 = box->descendant_x0;
	if (box->descendant_y0 < *y0) *y0 = box->descendant_y0;
	if (box->descendant_x1 + 1 > *x1) *x1 = box->descendant_x1 + 1;
	if (box->descendant_y1 + 1 > *y1) *y1 = box->descendant_y1 + 1;
}

/* What a group of the box needs beside opacity and its transform. */
struct effects {
	unsigned int nfilters;
	struct plot_filter filters[PLOT_PAINT_FILTERS];
	float grow;		/* how far filters reach beyond the box */
	bool mask, clipped;
	struct plot_rrect clip;	/* (page coordinates, unscaled, from the
				 * padding box's top left) */
};

static bool box_effects(const struct html_content *html, const struct box *box,
		float scale, struct effects *e);
static bool draw_masks(const struct html_content *html, struct box *box,
		int x, int y, float scale, const struct rect *clip,
		const struct redraw_context *ctx);

bool html_paint_box(const struct html_content *html, struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		float scale, colour current_background_color,
		const struct redraw_context *ctx, bool *done)
{
	const struct box *was = painting;
	css_fixed opacity = INTTOFIX(1);
	float m[6], alpha;
	bool moved, plain, ok = true;
	int lx0, ly0, lx1, ly1;
	struct effects fx;
	struct plot_paint_op op;
	struct rect bounds;

	*done = false;
	if (box == painting || box->style == NULL)
		return true;
	css_computed_opacity(box->style, &opacity);
	if (opacity <= 0) {
		/* (not drawn at all) */
		*done = true;
		return true;
	}
	if (!(box->type == BOX_BLOCK || box->type == BOX_INLINE_BLOCK ||
			box->type == BOX_FLEX || box->type == BOX_INLINE_FLEX ||
			box->type == BOX_TABLE || box->type == BOX_TABLE_CELL ||
			box->object != NULL))
		/* (an inline element's boxes and text: drawn as they are) */
		return true;

	moved = html_box_transform(&html->unit_len_ctx, box, m);
	if (!moved) {
		m[0] = m[3] = 1;
		m[1] = m[2] = m[4] = m[5] = 0;
	}
	alpha = opacity < INTTOFIX(1) ? FIXTOFLT(opacity) : 1;
	memset(&fx, 0, sizeof fx);
	if (ctx->plot->paint != NULL)
		box_effects(html, box, scale, &fx);
	if (!moved && alpha >= 1 && fx.nfilters == 0 && !fx.mask && !fx.clipped)
		return true;

	*done = true;
	painting = box;
	plain = fabsf(m[1]) < 1e-4f && fabsf(m[2]) < 1e-4f &&
			fabsf(m[0] - 1) < 1e-4f && fabsf(m[3] - 1) < 1e-4f;
	if (alpha >= 1 && fx.nfilters == 0 && !fx.mask && !fx.clipped) {
		/* A translation: drawn further along; an even scale: drawn at
		 * another scale; as NetSurf draws, sharp. */
		if (plain) {
			ok = html_redraw_box(html, box, x_parent + (int) lroundf(m[4]),
					y_parent + (int) lroundf(m[5]), clip, scale,
					current_background_color, ctx);
			painting = was;
			return ok;
		}
		if (fabsf(m[1]) < 1e-4f && fabsf(m[2]) < 1e-4f &&
				fabsf(m[0] - m[3]) < 1e-4f && m[0] > 0.01f) {
			/* ((xp' + box->x + p) s = x_parent + box->x + s p + t) */
			float s = m[0];
			ok = html_redraw_box(html, box,
					lroundf((x_parent + box->x + m[4]) / s - box->x),
					lroundf((y_parent + box->y + m[5]) / s - box->y),
					clip, scale * s, current_background_color, ctx);
			painting = was;
			return ok;
		}
	}

	extents(box, &lx0, &ly0, &lx1, &ly1);
	{
		int g = (int) ceilf(fx.grow / scale);
		lx0 -= g; ly0 -= g; lx1 += g; ly1 += g;
	}
	if (ctx->plot->paint == NULL) {
		/* (no groups: only its translation) */
		ok = html_redraw_box(html, box, x_parent + (int) lroundf(m[4]),
				y_parent + (int) lroundf(m[5]), clip, scale,
				current_background_color, ctx);
		painting = was;
		return ok;
	}

	memset(&op, 0, sizeof op);
	op.kind = PLOT_PAINT_GROUP_BEGIN;
	op.u.group.opacity = alpha;
	op.u.group.nfilters = fx.nfilters;
	memcpy(op.u.group.filters, fx.filters, sizeof fx.filters);
	op.u.group.mask = fx.mask;
	if (plain) {
		/* Not transformed (but perhaps moved): the group need hold
		 * only what is to be drawn, and what filters reach from. */
		int dx = (int) lroundf(m[4]), dy = (int) lroundf(m[5]);
		int ox = x_parent + dx + box->x, oy = y_parent + dy + box->y;
		int g = (int) ceilf(fx.grow);
		x_parent += dx;
		y_parent += dy;
		bounds.x0 = (int) floorf((ox + lx0) * scale);
		bounds.y0 = (int) floorf((oy + ly0) * scale);
		bounds.x1 = (int) ceilf((ox + lx1) * scale);
		bounds.y1 = (int) ceilf((oy + ly1) * scale);
		if (bounds.x0 < clip->x0 - g) bounds.x0 = clip->x0 - g;
		if (bounds.y0 < clip->y0 - g) bounds.y0 = clip->y0 - g;
		if (bounds.x1 > clip->x1 + g) bounds.x1 = clip->x1 + g;
		if (bounds.y1 > clip->y1 + g) bounds.y1 = clip->y1 + g;
		if (bounds.x0 >= bounds.x1 || bounds.y0 >= bounds.y1) {
			/* (nothing of it in the clip: not drawn; no plotter
			 * takes an empty clip, and that refusal would end the
			 * painting of the page) */
			painting = was;
			return true;
		}
		op.u.group.transformed = false;
	} else {
		/* Drawn where it would be untransformed, then through the
		 * matrix in device pixels: D' = s X0 + A (D - s X0) + s t,
		 * X0 the padding box's top left. */
		float X0 = x_parent + box->x, Y0 = y_parent + box->y;
		bounds.x0 = (int) floorf((X0 + lx0) * scale);
		bounds.y0 = (int) floorf((Y0 + ly0) * scale);
		bounds.x1 = (int) ceilf((X0 + lx1) * scale);
		bounds.y1 = (int) ceilf((Y0 + ly1) * scale);
		if (bounds.x1 - bounds.x0 > MOST_SIDE ||
				bounds.y1 - bounds.y0 > MOST_SIDE) {
			ok = html_redraw_box(html, box,
					x_parent + (int) lroundf(m[4]),
					y_parent + (int) lroundf(m[5]), clip, scale,
					current_background_color, ctx);
			painting = was;
			return ok;
		}
		op.u.group.transformed = true;
		op.u.group.m[0] = m[0];
		op.u.group.m[1] = m[1];
		op.u.group.m[2] = m[2];
		op.u.group.m[3] = m[3];
		op.u.group.m[4] = scale * (X0 + m[4]) -
				(m[0] * scale * X0 + m[2] * scale * Y0);
		op.u.group.m[5] = scale * (Y0 + m[5]) -
				(m[1] * scale * X0 + m[3] * scale * Y0);
		{
			/* (nothing of it in the clip: not drawn) */
			const float *t = op.u.group.m;
			float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
			for (int k = 0; k < 4; k++) {
				float u = (k & 1) ? bounds.x1 : bounds.x0;
				float v = (k & 2) ? bounds.y1 : bounds.y0;
				float tx = t[0] * u + t[2] * v + t[4];
				float ty = t[1] * u + t[3] * v + t[5];
				x0 = fminf(x0, tx); x1 = fmaxf(x1, tx);
				y0 = fminf(y0, ty); y1 = fmaxf(y1, ty);
			}
			if (x1 + fx.grow < clip->x0 || x0 - fx.grow > clip->x1 ||
					y1 + fx.grow < clip->y0 ||
					y0 - fx.grow > clip->y1) {
				painting = was;
				return true;
			}
		}
	}
	if (bounds.x0 >= bounds.x1 || bounds.y0 >= bounds.y1) {
		painting = was;
		return true;
	}
	if (fx.clipped) {
		float bx = (x_parent + box->x) * scale, by = (y_parent + box->y) * scale;
		op.u.group.clipped = true;
		op.u.group.clip = fx.clip;
		op.u.group.clip.x0 = bx + fx.clip.x0 * scale;
		op.u.group.clip.y0 = by + fx.clip.y0 * scale;
		op.u.group.clip.x1 = bx + fx.clip.x1 * scale;
		op.u.group.clip.y1 = by + fx.clip.y1 * scale;
		for (int i = 0; i < 4; i++) {
			op.u.group.clip.rx[i] *= scale;
			op.u.group.clip.ry[i] *= scale;
		}
	}
	op.u.group.x0 = bounds.x0;
	op.u.group.y0 = bounds.y0;
	op.u.group.x1 = bounds.x1;
	op.u.group.y1 = bounds.y1;
	ok = ctx->plot->clip(ctx, clip) == NSERROR_OK && paint(ctx, &op) &&
		ctx->plot->clip(ctx, &bounds) == NSERROR_OK &&
		html_redraw_box(html, box, x_parent, y_parent, &bounds, scale,
				current_background_color, ctx);
	if (ok && fx.mask) {
		memset(&op, 0, sizeof op);
		op.kind = PLOT_PAINT_MASK_BEGIN;
		ok = paint(ctx, &op) &&
			draw_masks(html, box, x_parent + box->x, y_parent + box->y,
					scale, &bounds, ctx);
		if (!html_paint_end(ctx))
			ok = false;
	}
	if (!html_paint_end(ctx))
		ok = false;
	if (ctx->plot->clip(ctx, clip) != NSERROR_OK)
		ok = false;
	painting = was;
	return ok;
}

/* ---- the properties (libcss-webzpaint.patch) ------------------------------ */

/* The text of one of the properties, or NULL (none). */
typedef uint8_t (*text_get)(const css_computed_style *, lwc_string **);

static const char *text_of(const css_computed_style *style, text_get get)
{
	lwc_string *t = NULL;
	if (style == NULL)
		return NULL;
	get(style, &t);
	return t != NULL ? lwc_string_data(t) : NULL;
}

/* The next of a list's items ("...;"): *s at its start, true while there is
 * one; *next where the one after starts. */
static bool next_item(const char **s, const char **next)
{
	const char *e;
	*s = skip_spaces(*s);
	if (**s == 0)
		return false;
	e = strchr(*s, ';');
	*next = e != NULL ? e + 1 : *s + strlen(*s);
	return true;
}

/* A shadow's lengths and colour ("<x> <y> <blur>[ <spread>] <colour>"),
 * in CSS pixels at scale. */
static bool read_shadow(const struct html_content *html,
		const css_computed_style *style, const char **s, bool spread,
		float scale, float v[4], uint32_t *argb)
{
	v[3] = 0;
	for (int i = 0; i < (spread ? 4 : 3); i++) {
		*s = skip_spaces(*s);
		if (!read_length(html, style, s, 0, scale, &v[i]))
			return false;
	}
	return read_colour(style, s, argb);
}

/* The four corners' radii of a border box of w by h (device pixels). */
static bool radii(const struct html_content *html, const struct box *box,
		float w, float h, float scale, float rx[4], float ry[4])
{
	static const text_get get[4] = { css_computed_border_top_left_radius,
		css_computed_border_top_right_radius,
		css_computed_border_bottom_right_radius,
		css_computed_border_bottom_left_radius };
	float f = 1;
	bool any = false;
	for (int i = 0; i < 4; i++) {
		const char *s = text_of(box->style, get[i]);
		rx[i] = ry[i] = 0;
		if (s == NULL)
			continue;
		if (!read_length(html, box->style, &s, w, scale, &rx[i]))
			continue;
		s = skip_spaces(s);
		if (!read_length(html, box->style, &s, h, scale, &ry[i]))
			ry[i] = rx[i];
		if (rx[i] <= 0 || ry[i] <= 0)
			rx[i] = ry[i] = 0;
		else
			any = true;
	}
	if (!any)
		return false;
	/* (too large: all made smaller in proportion) */
	if (rx[0] + rx[1] > w) f = fminf(f, w / (rx[0] + rx[1]));
	if (rx[3] + rx[2] > w) f = fminf(f, w / (rx[3] + rx[2]));
	if (ry[0] + ry[3] > h) f = fminf(f, h / (ry[0] + ry[3]));
	if (ry[1] + ry[2] > h) f = fminf(f, h / (ry[1] + ry[2]));
	if (f < 1)
		for (int i = 0; i < 4; i++) {
			rx[i] *= f;
			ry[i] *= f;
		}
	return true;
}

bool html_paint_radii(const struct html_content *html, const struct box *box,
		int x, int y, float scale, struct plot_rrect *bb)
{
	if (box->style == NULL)
		return false;
	bb->x0 = x - box->border[LEFT].width * scale;
	bb->y0 = y - box->border[TOP].width * scale;
	bb->x1 = x + (box->padding[LEFT] + box->width + box->padding[RIGHT] +
			box->border[RIGHT].width) * scale;
	bb->y1 = y + (box->padding[TOP] + box->height + box->padding[BOTTOM] +
			box->border[BOTTOM].width) * scale;
	return radii(html, box, bb->x1 - bb->x0, bb->y1 - bb->y0, scale,
			bb->rx, bb->ry);
}

bool html_paint_shadows(const struct html_content *html, const struct box *box,
		const struct plot_rrect *border_box, const struct rect *clip,
		float scale, bool inset, const struct redraw_context *ctx)
{
	const char *list = text_of(box->style, css_computed_box_shadow);
	const char *item[16];
	const char *s, *next;
	int n = 0;
	bool clipped = false;

	if (list == NULL || ctx->plot->paint == NULL)
		return true;
	for (s = list; n < 16 && next_item(&s, &next); s = next)
		item[n++] = s;
	/* (the first drawn last, on top) */
	while (n-- > 0) {
		struct plot_paint_op op;
		float v[4];
		uint32_t argb;
		bool is_inset;
		s = item[n];
		is_inset = s[0] == 'i' && s[1] == ' ';
		if (is_inset != inset)
			continue;
		if (is_inset)
			s += 2;
		if (!read_shadow(html, box->style, &s, true, scale, v, &argb) ||
				(argb >> 24) == 0)
			continue;
		if (!clipped) {
			if (ctx->plot->clip(ctx, clip) != NSERROR_OK)
				return false;
			clipped = true;
		}
		memset(&op, 0, sizeof op);
		op.kind = PLOT_PAINT_SHADOW;
		op.u.shadow.box = *border_box;
		if (inset)
			html_paint_rrect_inset(&op.u.shadow.box,
					box->border[TOP].width * scale,
					box->border[RIGHT].width * scale,
					box->border[BOTTOM].width * scale,
					box->border[LEFT].width * scale);
		op.u.shadow.dx = v[0];
		op.u.shadow.dy = v[1];
		op.u.shadow.blur = v[2] / 2;
		op.u.shadow.spread = v[3];
		op.u.shadow.colour = argb;
		op.u.shadow.inset = inset;
		if (!paint(ctx, &op))
			return false;
	}
	return true;
}

bool html_paint_border(const struct html_content *html, const struct box *box,
		const struct plot_rrect *border_box, float scale,
		const struct redraw_context *ctx)
{
	struct plot_paint_op op;
	css_color c[4] = { 0, 0, 0, 0 };
	uint8_t (*const style_of[4])(const css_computed_style *) = {
		css_computed_border_top_style, css_computed_border_right_style,
		css_computed_border_bottom_style,
		css_computed_border_left_style };
	(void) html;
	memset(&op, 0, sizeof op);
	op.kind = PLOT_PAINT_BORDER;
	op.u.border.outer = *border_box;
	op.u.border.inner = *border_box;
	html_paint_rrect_inset(&op.u.border.inner,
			box->border[TOP].width * scale,
			box->border[RIGHT].width * scale,
			box->border[BOTTOM].width * scale,
			box->border[LEFT].width * scale);
	css_computed_border_top_color(box->style, &c[0]);
	css_computed_border_right_color(box->style, &c[1]);
	css_computed_border_bottom_color(box->style, &c[2]);
	css_computed_border_left_color(box->style, &c[3]);
	for (int i = 0; i < 4; i++) {
		uint8_t st = style_of[i](box->style);
		if (st == CSS_BORDER_STYLE_NONE ||
				st == CSS_BORDER_STYLE_HIDDEN)
			c[i] = 0;
		op.u.border.colour[i] = c[i];
	}
	return paint(ctx, &op);
}

/* ---- groups' effects --------------------------------------------------- */

static bool box_effects(const struct html_content *html, const struct box *box,
		float scale, struct effects *e)
{
	const char *s = text_of(box->style, css_computed_filter), *next;
	float bw = box->border[LEFT].width + box->padding[LEFT] + box->width +
		box->padding[RIGHT] + box->border[RIGHT].width;
	float bh = box->border[TOP].width + box->padding[TOP] + box->height +
		box->padding[BOTTOM] + box->border[BOTTOM].width;

	for (; s != NULL && e->nfilters < PLOT_PAINT_FILTERS &&
			next_item(&s, &next); s = next) {
		struct plot_filter *f = &e->filters[e->nfilters];
		const char *a = strchr(s, ' ');
		size_t n = a != NULL ? (size_t) (a - s) : 0;
		memset(f, 0, sizeof *f);
		if (a == NULL)
			continue;
		a++;
#define IS(name) (n == strlen(name) && strncmp(s, name, n) == 0)
		if (IS("blur")) {
			f->kind = PLOT_FILTER_BLUR;
			if (!read_length(html, box->style, &a, 0, scale, &f->a))
				continue;
			e->grow += 3 * f->a;
		} else if (IS("drop-shadow")) {
			float v[4];
			f->kind = PLOT_FILTER_DROP_SHADOW;
			if (!read_shadow(html, box->style, &a, false, scale, v,
					&f->colour))
				continue;
			f->dx = v[0];
			f->dy = v[1];
			f->a = v[2] / 2;
			e->grow += fmaxf(fabsf(v[0]), fabsf(v[1])) + 3 * f->a;
		} else {
			static const struct {
				const char *name;
				enum plot_filter_kind kind;
			} k[] = { { "brightness", PLOT_FILTER_BRIGHTNESS },
				{ "contrast", PLOT_FILTER_CONTRAST },
				{ "grayscale", PLOT_FILTER_GRAYSCALE },
				{ "invert", PLOT_FILTER_INVERT },
				{ "opacity", PLOT_FILTER_OPACITY },
				{ "saturate", PLOT_FILTER_SATURATE },
				{ "sepia", PLOT_FILTER_SEPIA },
				{ "hue-rotate", PLOT_FILTER_HUE_ROTATE } };
			size_t i;
			for (i = 0; i < sizeof k / sizeof k[0]; i++)
				if (IS(k[i].name))
					break;
			if (i == sizeof k / sizeof k[0])
				continue;
			f->kind = k[i].kind;
			f->a = strtof(a, NULL);
			/* (amounts of 1 or more where 1 is all of it) */
			if ((f->kind == PLOT_FILTER_GRAYSCALE ||
					f->kind == PLOT_FILTER_INVERT ||
					f->kind == PLOT_FILTER_OPACITY ||
					f->kind == PLOT_FILTER_SEPIA) && f->a > 1)
				f->a = 1;
			/* (and the filters that change nothing) */
			if (((f->kind == PLOT_FILTER_BRIGHTNESS ||
					f->kind == PLOT_FILTER_CONTRAST ||
					f->kind == PLOT_FILTER_SATURATE ||
					f->kind == PLOT_FILTER_OPACITY) &&
					f->a == 1) ||
					(f->kind != PLOT_FILTER_BRIGHTNESS &&
					f->kind != PLOT_FILTER_CONTRAST &&
					f->kind != PLOT_FILTER_SATURATE &&
					f->kind != PLOT_FILTER_OPACITY &&
					f->a == 0))
				continue;
		}
#undef IS
		e->nfilters++;
	}

	/* clip-path: a rounded rectangle, or a mask (a polygon) */
	s = text_of(box->style, css_computed_clip_path);
	if (s != NULL) {
		float x0 = -box->border[LEFT].width;
		float y0 = -box->border[TOP].width;
		struct plot_rrect *r = &e->clip;
		memset(r, 0, sizeof *r);
		if (strncmp(s, "inset ", 6) == 0) {
			float v[4];
			s += 6;
			for (int i = 0; i < 4; i++) {
				s = skip_spaces(s);
				if (!read_length(html, box->style, &s,
						i % 2 ? bw : bh, 1, &v[i]))
					v[i] = 0;
			}
			r->x0 = x0 + v[3];
			r->y0 = y0 + v[0];
			r->x1 = x0 + bw - v[1];
			r->y1 = y0 + bh - v[2];
			s = skip_spaces(s);
			if (s[0] == 'r' && s[1] == ' ') {
				float w = fmaxf(r->x1 - r->x0, 0);
				float h = fmaxf(r->y1 - r->y0, 0);
				s += 2;
				for (int i = 0; i < 8; i++) {
					float *d = i < 4 ? &r->rx[i] :
						&r->ry[i - 4];
					s = skip_spaces(s);
					if (!read_length(html, box->style, &s,
							i < 4 ? w : h, 1, d))
						*d = 0;
				}
			}
			e->clipped = true;
		} else if (strncmp(s, "circle ", 7) == 0 ||
				strncmp(s, "ellipse ", 8) == 0) {
			bool circle = s[0] == 'c';
			float rad[2], cx, cy;
			const char *rs[2];
			s += circle ? 7 : 8;
			for (int i = 0; i < (circle ? 1 : 2); i++) {
				s = skip_spaces(s);
				rs[i] = s;
				while (*s != ' ' && *s != 0)
					s++;
			}
			s = skip_spaces(s);
			if (!read_length(html, box->style, &s, bw, 1, &cx))
				cx = bw / 2;
			s = skip_spaces(s);
			if (!read_length(html, box->style, &s, bh, 1, &cy))
				cy = bh / 2;
			for (int i = 0; i < (circle ? 1 : 2); i++) {
				const char *q = rs[i];
				float near_x = fminf(cx, bw - cx);
				float near_y = fminf(cy, bh - cy);
				float far_x = fmaxf(cx, bw - cx);
				float far_y = fmaxf(cy, bh - cy);
				float ref = circle ? sqrtf((bw * bw + bh * bh) / 2) :
					i == 0 ? bw : bh;
				if (strncmp(q, "cs", 2) == 0)
					rad[i] = circle ? fminf(near_x, near_y) :
						i == 0 ? near_x : near_y;
				else if (strncmp(q, "fs", 2) == 0)
					rad[i] = circle ? fmaxf(far_x, far_y) :
						i == 0 ? far_x : far_y;
				else if (!read_length(html, box->style, &q, ref,
						1, &rad[i]))
					rad[i] = 0;
			}
			if (circle)
				rad[1] = rad[0];
			r->x0 = x0 + cx - rad[0];
			r->x1 = x0 + cx + rad[0];
			r->y0 = y0 + cy - rad[1];
			r->y1 = y0 + cy + rad[1];
			for (int i = 0; i < 4; i++) {
				r->rx[i] = rad[0];
				r->ry[i] = rad[1];
			}
			e->clipped = true;
		} else if (strncmp(s, "polygon", 7) == 0) {
			e->mask = true;
		}
	}
	if (box->mask != NULL ||
			html_paint_mask_gradient(box) != NULL)
		e->mask = true;
	return e->nfilters > 0 || e->mask || e->clipped;
}

/* What the box's mask covers (x, y its padding box's top left, page
 * pixels), into the mask's layer: its mask-image, or its clip-path's
 * polygon. */
static bool draw_masks(const struct html_content *html, struct box *box,
		int x, int y, float scale, const struct rect *clip,
		const struct redraw_context *ctx)
{
	const char *s;
	float bx = (x - box->border[LEFT].width) * scale;
	float by = (y - box->border[TOP].width) * scale;
	float bw = (box->border[LEFT].width + box->padding[LEFT] + box->width +
		box->padding[RIGHT] + box->border[RIGHT].width) * scale;
	float bh = (box->border[TOP].width + box->padding[TOP] + box->height +
		box->padding[BOTTOM] + box->border[BOTTOM].width) * scale;
	lwc_string *gradient = html_paint_mask_gradient(box);

	if (box->mask != NULL || gradient != NULL) {
		/* mask-size, mask-position and mask-repeat over the border
		 * box */
		struct rect area = { (int) floorf(bx), (int) floorf(by),
			(int) ceilf(bx + bw), (int) ceilf(by + bh) };
		float iw = bw, ih = bh, px = 0, py = 0;
		const char *rep = text_of(box->style, css_computed_mask_repeat);
		bool rx = true, ry = true;
		if (rep != NULL) {
			rx = strcmp(rep, "repeat") == 0 ||
				strcmp(rep, "repeat-x") == 0;
			ry = strcmp(rep, "repeat") == 0 ||
				strcmp(rep, "repeat-y") == 0;
		}
		if (box->mask != NULL) {
			float cw = content_get_width(box->mask);
			float ch = content_get_height(box->mask);
			s = text_of(box->style, css_computed_mask_size);
			iw = cw * scale;
			ih = ch * scale;
			if (s != NULL && (strcmp(s, "cover") == 0 ||
					strcmp(s, "contain") == 0) &&
					cw > 0 && ch > 0) {
				float f = s[1] == 'o' && s[2] == 'v' ?
					fmaxf(bw / cw, bh / ch) :
					fminf(bw / cw, bh / ch);
				iw = cw * f;
				ih = ch * f;
			} else if (s != NULL && strcmp(s, "auto") != 0) {
				float w = -1, h = -1;
				if (*s != 'a')
					read_length(html, box->style, &s, bw,
							scale, &w);
				else
					s++;
				s = skip_spaces(s);
				if (*s != 'a')
					read_length(html, box->style, &s, bh,
							scale, &h);
				if (w >= 0 && h < 0)
					h = cw > 0 ? w * ch / cw : ih;
				else if (h >= 0 && w < 0)
					w = ch > 0 ? h * cw / ch : iw;
				if (w >= 0)
					iw = w;
				if (h >= 0)
					ih = h;
			}
		}
		s = text_of(box->style, css_computed_mask_position);
		if (s != NULL) {
			read_length(html, box->style, &s, bw - iw, scale, &px);
			s = skip_spaces(s);
			read_length(html, box->style, &s, bh - ih, scale, &py);
		}
		if (gradient != NULL) {
			struct rect g = { (int) floorf(bx + px), (int) floorf(by + py),
				(int) ceilf(bx + px + iw), (int) ceilf(by + py + ih) };
			if (!html_gradient_redraw(ctx, gradient, box->style,
					&html->unit_len_ctx, &g, clip, scale))
				return false;
		} else if (iw >= 1 && ih >= 1) {
			struct content_redraw_data data;
			memset(&data, 0, sizeof data);
			data.x = (int) lroundf(bx + px);
			data.y = (int) lroundf(by + py);
			data.width = (int) lroundf(iw);
			data.height = (int) lroundf(ih);
			data.background_colour = 0xffffff;
			data.scale = scale;
			data.repeat_x = rx;
			data.repeat_y = ry;
			(void) area;
			content_redraw(box->mask, &data, clip, ctx);
		}
		return true;
	}

	s = text_of(box->style, css_computed_clip_path);
	if (s != NULL && strncmp(s, "polygon", 7) == 0) {
		int p[2 * 64], n = 0;
		plot_style_t fill = { .fill_type = PLOT_OP_TYPE_SOLID,
			.fill_colour = 0x000000 };
		s += 7;
		if (strncmp(s, " e", 2) == 0)
			s += 2;
		while (n < 64) {
			float vx, vy;
			s = skip_spaces(s);
			if (*s == ',')
				s++;
			if (!read_length(html, box->style, &s, bw, scale, &vx))
				break;
			s = skip_spaces(s);
			if (!read_length(html, box->style, &s, bh, scale, &vy))
				break;
			p[2 * n] = (int) lroundf(bx + vx);
			p[2 * n + 1] = (int) lroundf(by + vy);
			n++;
		}
		if (n >= 3)
			return ctx->plot->polygon(ctx, &fill, p, n) == NSERROR_OK;
	}
	return true;
}

/* ---- the rest ------------------------------------------------------------ */

lwc_string *html_paint_mask_gradient(const struct box *box)
{
	lwc_string *t = NULL;
	if (box->style == NULL)
		return NULL;
	css_computed_mask_image(box->style, &t);
	return t != NULL && html_gradient_is(t) ? t : NULL;
}

bool html_paint_fetch_mask(struct html_content *html, struct box *box)
{
	lwc_string *t = NULL;
	nsurl *url;
	bool ok;
	if (box->style == NULL)
		return true;
	css_computed_mask_image(box->style, &t);
	if (t == NULL || html_gradient_is(t))
		return true;
	if (nsurl_create(lwc_string_data(t), &url) != NSERROR_OK)
		return true;
	struct hlcache_handle *background = box->background;
	ok = html_fetch_object(html, url, box, CONTENT_IMAGE, true);
	/* (the one just added is the list's first; a picture the page had
	 * already came with it, as a background: object.c) */
	if (ok && html->object_list != NULL && html->object_list->box == box) {
		html->object_list->mask = true;
		if (html->object_list->finished &&
				box->background == html->object_list->content) {
			box->background = background;
			box->mask = html->object_list->content;
		}
	}
	nsurl_unref(url);
	return ok;
}

bool html_paint_object_position(const struct html_content *html,
		const struct box *box, int width, int height, int w, int h,
		float scale, int *dx, int *dy)
{
	const char *s = text_of(box->style, css_computed_object_position);
	float x, y;
	if (s == NULL)
		return false;
	if (!read_length(html, box->style, &s, width - w, scale, &x))
		return false;
	s = skip_spaces(s);
	if (!read_length(html, box->style, &s, height - h, scale, &y))
		return false;
	*dx = (int) lroundf(x);
	*dy = (int) lroundf(y);
	return true;
}

bool html_paint_text_shadow(const struct html_content *html,
		const struct box *box, const plot_font_style_t *fstyle,
		int x, int y, const struct rect *clip, float scale,
		const struct redraw_context *ctx)
{
	const char *list = text_of(box->style, css_computed_text_shadow);
	const char *item[8], *s, *next;
	int n = 0;
	bool drawn = false;
	if (list == NULL || ctx->plot->paint == NULL || box->text == NULL)
		return true;
	for (s = list; n < 8 && next_item(&s, &next); s = next)
		item[n++] = s;
	while (n-- > 0) {
		plot_font_style_t f = *fstyle;
		float v[4];
		uint32_t argb;
		struct plot_paint_op op;
		struct rect b;
		int g;
		s = item[n];
		if (!read_shadow(html, box->style, &s, false, scale, v, &argb) ||
				(argb >> 24) == 0)
			continue;
		/* (colour: NetSurf's, (255 - alpha), blue, green, red) */
		f.foreground = ((255 - (argb >> 24)) << 24) |
			((argb & 0xff) << 16) | (argb & 0xff00) |
			((argb >> 16) & 0xff);
		f.background = f.foreground;
		f.size *= scale;
		g = (int) ceilf(v[2] * 1.5f) + 1;
		b.x0 = x + (int) floorf(v[0]) - g;
		b.y0 = y + (int) floorf(v[1]) - g;
		b.x1 = x + (int) ceilf(box->width * scale + v[0]) + g;
		b.y1 = y + (int) ceilf(box->height * scale + v[1]) + g;
		if (b.x0 < clip->x0) b.x0 = clip->x0;
		if (b.y0 < clip->y0) b.y0 = clip->y0;
		if (b.x1 > clip->x1) b.x1 = clip->x1;
		if (b.y1 > clip->y1) b.y1 = clip->y1;
		if (b.x0 >= b.x1 || b.y0 >= b.y1)
			continue;
		if (v[2] >= 1) {
			memset(&op, 0, sizeof op);
			op.kind = PLOT_PAINT_GROUP_BEGIN;
			op.u.group.x0 = b.x0;
			op.u.group.y0 = b.y0;
			op.u.group.x1 = b.x1;
			op.u.group.y1 = b.y1;
			op.u.group.opacity = 1;
			op.u.group.nfilters = 1;
			op.u.group.filters[0].kind = PLOT_FILTER_BLUR;
			op.u.group.filters[0].a = v[2] / 2;
			if (!paint(ctx, &op))
				return false;
		}
		if (ctx->plot->text(ctx, &f, x + (int) lroundf(v[0]),
				y + (int) lroundf(v[1]) +
				(int) (layout_text_baseline(box->style,
						box->height, NULL) * scale),
				box->text, box->length) != NSERROR_OK)
			return false;
		if (v[2] >= 1 && !html_paint_end(ctx))
			return false;
		drawn = true;
	}
	return !drawn || ctx->plot->clip(ctx, clip) == NSERROR_OK;
}

void html_paint_rrect_inset(struct plot_rrect *r, float top, float right,
		float bottom, float left)
{
	float in[4][2] = { { left, top }, { right, top }, { right, bottom },
			{ left, bottom } };
	r->x0 += left;
	r->y0 += top;
	r->x1 -= right;
	r->y1 -= bottom;
	for (int i = 0; i < 4; i++) {
		r->rx[i] = r->rx[i] > in[i][0] ? r->rx[i] - in[i][0] : 0;
		r->ry[i] = r->ry[i] > in[i][1] ? r->ry[i] - in[i][1] : 0;
	}
	if (r->x1 < r->x0) r->x1 = r->x0;
	if (r->y1 < r->y0) r->y1 = r->y0;
}
