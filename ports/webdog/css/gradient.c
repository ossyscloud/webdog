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
 * CSS gradients as backgrounds (OSSys): see gradient.h.
 *
 * The text, as libcss keeps it:
 *   [repeating-]linear-gradient(a=<degrees>|c=<l|r><t|b>;<stop>;...)
 *   [repeating-]radial-gradient(<circle|ellipse>;s=<keyword>|s=<len>[ <len>];p=<len> <len>;<stop>;...)
 * a stop being "#rrggbbaa" or "currentcolor" and none, one or two
 * positions. Colours are mixed premultiplied, as CSS asks. An opaque
 * gradient along an axis is drawn as rectangles a pixel wide; any other is
 * drawn into a bitmap the size of what is redrawn of it.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils/errors.h"
#include "netsurf/bitmap.h"
#include "netsurf/plotters.h"
#include "netsurf/types.h"
#include "desktop/bitmap.h"
#include "desktop/gui_internal.h"
#include "desktop/gui_table.h"
#include "netsurf/misc.h"

#include "html/gradient.h"

#define MOST_STOPS 64

struct stop {
	float r, g, b, a; /* premultiplied, 0..1 */
	float at;         /* along the gradient line, in pixels */
};

struct gradient {
	bool linear, repeating;
	/* linear */
	float dx, dy, length;
	/* radial */
	float rx, ry;
	/* both */
	float cx, cy; /* centre, relative to the area's top left */
	int n;
	struct stop stops[MOST_STOPS];
};

bool html_gradient_is(lwc_string *image)
{
	const char *s;
	if (image == NULL)
		return false;
	s = lwc_string_data(image);
	if (strncmp(s, "repeating-", 10) == 0)
		s += 10;
	return strncmp(s, "linear-gradient(", 16) == 0 ||
		strncmp(s, "radial-gradient(", 16) == 0;
}

static css_unit unit_of(const char *u)
{
	static const struct { const char *name; css_unit unit; } units[] = {
		{ "px", CSS_UNIT_PX }, { "%", CSS_UNIT_PCT }, { "em", CSS_UNIT_EM },
		{ "ex", CSS_UNIT_EX }, { "rem", CSS_UNIT_REM }, { "in", CSS_UNIT_IN },
		{ "cm", CSS_UNIT_CM }, { "mm", CSS_UNIT_MM }, { "pt", CSS_UNIT_PT },
		{ "pc", CSS_UNIT_PC }, { "ch", CSS_UNIT_CH }, { "lh", CSS_UNIT_LH },
		{ "vh", CSS_UNIT_VH }, { "vw", CSS_UNIT_VW }, { "vi", CSS_UNIT_VI },
		{ "vb", CSS_UNIT_VB }, { "vmin", CSS_UNIT_VMIN }, { "vmax", CSS_UNIT_VMAX },
		{ "q", CSS_UNIT_Q },
	};
	for (size_t i = 0; i < sizeof units / sizeof units[0]; i++)
		if (strcmp(u, units[i].name) == 0)
			return units[i].unit;
	return CSS_UNIT_PX;
}

/* A length "<number><unit>" at *s: pixels, a percentage being of whole; *s moved past it. */
static bool length(const char **s, float whole, const css_computed_style *style,
		const css_unit_ctx *unit_ctx, float scale, float *px)
{
	char *end, u[8];
	size_t k = 0;
	float v = strtof(*s, &end);
	if (end == *s)
		return false;
	while (k < sizeof u - 1 && (end[k] == '%' || (end[k] >= 'a' && end[k] <= 'z'))) {
		u[k] = end[k];
		k++;
	}
	u[k] = '\0';
	*s = end + k;
	if (strcmp(u, "%") == 0) {
		*px = whole * v / 100.0f;
	} else {
		*px = FIXTOFLT(css_unit_len2device_px(style, unit_ctx,
				FLTTOFIX(v), unit_of(u))) * scale;
	}
	return true;
}

/* The stops, from s; positions are of length (the gradient line, or the ray). */
static bool parse_stops(struct gradient *g, const char *s, float line,
		const css_computed_style *style, const css_unit_ctx *unit_ctx, float scale)
{
	bool given[MOST_STOPS];
	css_color current = 0;
	css_computed_color(style, &current);

	g->n = 0;
	while (*s == ';' && g->n < MOST_STOPS - 1) {
		uint32_t c;
		float pos[2];
		int npos = 0;
		s++;
		if (strncmp(s, "currentcolor", 12) == 0) {
			c = ((current & 0xffffff) << 8) | (current >> 24); /* rrggbbaa */
			s += 12;
		} else if (*s == '#') {
			char *end;
			c = strtoul(s + 1, &end, 16);
			s = end;
		} else {
			return false;
		}
		while (*s == ' ' && npos < 2) {
			s++;
			if (!length(&s, line, style, unit_ctx, scale, &pos[npos]))
				return false;
			npos++;
		}
		for (int k = 0; k < (npos == 2 ? 2 : 1) && g->n < MOST_STOPS; k++) {
			struct stop *st = &g->stops[g->n];
			float a = (c & 0xff) / 255.0f;
			st->a = a;
			st->r = ((c >> 24) & 0xff) / 255.0f * a;
			st->g = ((c >> 16) & 0xff) / 255.0f * a;
			st->b = ((c >> 8) & 0xff) / 255.0f * a;
			given[g->n] = npos > 0;
			st->at = npos > 0 ? pos[k] : 0;
			g->n++;
		}
	}
	if (g->n < 2)
		return false;

	/* Positions as CSS fixes them: the ends at 0 and 100% if not given,
	 * none before an earlier one, those not given spread evenly. */
	if (!given[0]) {
		g->stops[0].at = 0;
		given[0] = true;
	}
	if (!given[g->n - 1]) {
		g->stops[g->n - 1].at = line;
		given[g->n - 1] = true;
	}
	for (int i = 1; i < g->n; i++)
		if (given[i] && g->stops[i].at < g->stops[i - 1].at)
			g->stops[i].at = g->stops[i - 1].at;
	for (int i = 1; i < g->n; i++) {
		if (given[i])
			continue;
		int j = i;
		while (!given[j])
			j++;
		for (int k = i; k < j; k++)
			g->stops[k].at = g->stops[i - 1].at + (g->stops[j].at -
					g->stops[i - 1].at) * (k - i + 1) / (j - i + 1);
		i = j;
	}
	for (int i = 1; i < g->n; i++)
		if (g->stops[i].at < g->stops[i - 1].at)
			g->stops[i].at = g->stops[i - 1].at;
	return true;
}

static bool parse(struct gradient *g, const char *s, float w, float h,
		const css_computed_style *style, const css_unit_ctx *unit_ctx, float scale)
{
	memset(g, 0, sizeof *g);
	if (strncmp(s, "repeating-", 10) == 0) {
		g->repeating = true;
		s += 10;
	}
	g->cx = w / 2;
	g->cy = h / 2;
	if (strncmp(s, "linear-gradient(", 16) == 0) {
		s += 16;
		g->linear = true;
		if (strncmp(s, "a=", 2) == 0) {
			char *end;
			float deg = strtof(s + 2, &end);
			float rad = deg * (float) M_PI / 180.0f;
			s = end;
			g->dx = sinf(rad);
			g->dy = -cosf(rad);
		} else if (strncmp(s, "c=", 2) == 0 && s[2] && s[3]) {
			float sx = s[2] == 'r' ? 1 : -1, sy = s[3] == 'b' ? 1 : -1;
			float n = sqrtf(w * w + h * h);
			if (n <= 0)
				return false;
			g->dx = sx * h / n;
			g->dy = sy * w / n;
			s += 4;
		} else {
			return false;
		}
		g->length = fabsf(w * g->dx) + fabsf(h * g->dy);
		return parse_stops(g, s, g->length, style, unit_ctx, scale);
	}
	if (strncmp(s, "radial-gradient(", 16) != 0)
		return false;
	s += 16;
	{
		bool circle = strncmp(s, "circle", 6) == 0;
		const char *size, *pos;
		float px = w / 2, py = h / 2;
		s = strchr(s, ';');
		if (s == NULL || strncmp(s, ";s=", 3) != 0)
			return false;
		size = s + 3;
		pos = strstr(size, ";p=");
		if (pos == NULL)
			return false;
		{
			const char *p = pos + 3;
			if (!length(&p, w, style, unit_ctx, scale, &px) || *p != ' ')
				return false;
			p++;
			if (!length(&p, h, style, unit_ctx, scale, &py))
				return false;
			s = p;
		}
		g->cx = px;
		g->cy = py;
		{
			/* Distances to the sides and the corners. */
			float sx_near = fminf(fabsf(px), fabsf(w - px)), sx_far = fmaxf(fabsf(px), fabsf(w - px));
			float sy_near = fminf(fabsf(py), fabsf(h - py)), sy_far = fmaxf(fabsf(py), fabsf(h - py));
			if (size[0] >= 'a' && size[0] <= 'z') {
				bool closest = strncmp(size, "closest", 7) == 0;
				bool corner = strstr(size, "corner") != NULL && strstr(size, "corner") < pos;
				float sx = closest ? sx_near : sx_far, sy = closest ? sy_near : sy_far;
				if (circle) {
					if (corner)
						g->rx = g->ry = sqrtf(sx * sx + sy * sy);
					else
						g->rx = g->ry = closest ? fminf(sx_near, sy_near) : fmaxf(sx_far, sy_far);
				} else if (corner) {
					/* The side ellipse's shape, through the corner. */
					float k = sx > 0 ? sy / sx : 1;
					g->rx = k > 0 ? sqrtf(sx * sx + (sy * sy) / (k * k)) : sx;
					g->ry = g->rx * k;
				} else {
					g->rx = sx;
					g->ry = sy;
				}
			} else {
				const char *p = size;
				if (!length(&p, w, style, unit_ctx, scale, &g->rx))
					return false;
				if (*p == ' ') {
					p++;
					if (!length(&p, h, style, unit_ctx, scale, &g->ry))
						return false;
				} else {
					g->ry = g->rx;
				}
			}
		}
		return parse_stops(g, s, g->rx, style, unit_ctx, scale);
	}
}

/* The colour at t (pixels along the line or ray), premultiplied. */
static void colour_at(const struct gradient *g, float t, float out[4])
{
	const struct stop *a, *b;
	float first = g->stops[0].at, last = g->stops[g->n - 1].at;
	int i;

	if (g->repeating && last > first) {
		float span = last - first;
		t = fmodf(t - first, span);
		if (t < 0)
			t += span;
		t += first;
	}
	if (t <= first) {
		a = &g->stops[0];
		out[0] = a->r; out[1] = a->g; out[2] = a->b; out[3] = a->a;
		return;
	}
	if (t >= last) {
		a = &g->stops[g->n - 1];
		out[0] = a->r; out[1] = a->g; out[2] = a->b; out[3] = a->a;
		return;
	}
	for (i = 1; i < g->n && g->stops[i].at < t; i++)
		;
	a = &g->stops[i - 1];
	b = &g->stops[i];
	{
		float span = b->at - a->at, f = span > 0 ? (t - a->at) / span : 1;
		out[0] = a->r + (b->r - a->r) * f;
		out[1] = a->g + (b->g - a->g) * f;
		out[2] = a->b + (b->b - a->b) * f;
		out[3] = a->a + (b->a - a->a) * f;
	}
}

static float t_at(const struct gradient *g, float x, float y)
{
	if (g->linear)
		return (x - g->cx) * g->dx + (y - g->cy) * g->dy + g->length / 2;
	{
		float ex = g->rx > 0 ? (x - g->cx) / g->rx : 0;
		float ey = g->ry > 0 ? (y - g->cy) / g->ry : 0;
		return sqrtf(ex * ex + ey * ey) * g->rx;
	}
}

static bool opaque(const struct gradient *g)
{
	for (int i = 0; i < g->n; i++)
		if (g->stops[i].a < 0.999f)
			return false;
	return true;
}

/* Bitmaps drawn, kept until the redraw is over: the knockout plotters
 * plot them only when they flush. */
static void **spent;
static size_t n_spent, spent_cap;

static void free_spent(void *p)
{
	(void) p;
	for (size_t i = 0; i < n_spent; i++)
		guit->bitmap->destroy(spent[i]);
	n_spent = 0;
}

static void keep_until_drawn(void *bitmap)
{
	if (n_spent == spent_cap) {
		size_t cap = spent_cap ? spent_cap * 2 : 16;
		void **n = realloc(spent, cap * sizeof *n);
		if (n == NULL) {
			/* (Better a picture missing than one freed.) */
			return;
		}
		spent = n;
		spent_cap = cap;
	}
	if (n_spent == 0)
		guit->misc->schedule(0, free_spent, NULL);
	spent[n_spent++] = bitmap;
}

static colour to_ns(const float c[4])
{
	/* (Opaque only: XBGR.) */
	unsigned r = (unsigned) (c[0] * 255 + 0.5f), gg = (unsigned) (c[1] * 255 + 0.5f),
		b = (unsigned) (c[2] * 255 + 0.5f);
	return (b << 16) | (gg << 8) | r;
}

bool html_gradient_redraw(const struct redraw_context *ctx, lwc_string *image,
		const css_computed_style *style, const css_unit_ctx *unit_ctx,
		const struct rect *area, const struct rect *clip, float scale)
{
	struct gradient g;
	struct rect r = *clip;
	float w = area->x1 - area->x0, h = area->y1 - area->y0;

	if (w <= 0 || h <= 0 || r.x0 >= r.x1 || r.y0 >= r.y1)
		return true;
	if (!parse(&g, lwc_string_data(image), w, h, style, unit_ctx, scale))
		return true; /* (nothing drawn, as for an image that cannot be had) */

	if (g.linear && opaque(&g) &&
			(fabsf(g.dx) < 1e-6f || fabsf(g.dy) < 1e-6f)) {
		/* Along an axis: a rectangle for each run of one colour. */
		bool across = fabsf(g.dx) > 0.5f;
		int from = across ? r.x0 : r.y0, to = across ? r.x1 : r.y1, i, start = from;
		colour run = 0;
		for (i = from; i <= to; i++) {
			colour c = 0;
			if (i < to) {
				float col[4];
				float x = across ? i - area->x0 + 0.5f : 0;
				float y = across ? 0 : i - area->y0 + 0.5f;
				colour_at(&g, t_at(&g, across ? x : g.cx, across ? g.cy : y), col);
				c = to_ns(col);
			}
			if (i > from && (i == to || c != run)) {
				plot_style_t ps = {
					.fill_type = PLOT_OP_TYPE_SOLID,
					.fill_colour = run,
				};
				struct rect s = r;
				if (across) {
					s.x0 = start;
					s.x1 = i;
				} else {
					s.y0 = start;
					s.y1 = i;
				}
				if (ctx->plot->rectangle(ctx, &ps, &s) != NSERROR_OK)
					return false;
				start = i;
			}
			run = c;
		}
		return true;
	}

	{
		/* Any other: a bitmap of what is redrawn. */
		int bw = r.x1 - r.x0, bh = r.y1 - r.y0;
		bool solid = opaque(&g);
		void *bitmap = guit->bitmap->create(bw, bh, solid ? BITMAP_OPAQUE : BITMAP_NONE);
		unsigned char *pixels;
		size_t stride;
		nserror res;

		if (bitmap == NULL)
			return true;
		pixels = guit->bitmap->get_buffer(bitmap);
		stride = guit->bitmap->get_rowstride(bitmap);
		if (pixels == NULL) {
			guit->bitmap->destroy(bitmap);
			return true;
		}
		for (int y = 0; y < bh; y++) {
			unsigned char *row = pixels + y * stride;
			float py = r.y0 + y - area->y0 + 0.5f;
			for (int x = 0; x < bw; x++) {
				float c[4];
				unsigned char *p = row + 4 * x;
				colour_at(&g, t_at(&g, r.x0 + x - area->x0 + 0.5f, py), c);
				if (!bitmap_fmt.pma && c[3] > 0) {
					c[0] /= c[3];
					c[1] /= c[3];
					c[2] /= c[3];
				}
				p[bitmap_layout.r] = (unsigned char) (c[0] * 255 + 0.5f);
				p[bitmap_layout.g] = (unsigned char) (c[1] * 255 + 0.5f);
				p[bitmap_layout.b] = (unsigned char) (c[2] * 255 + 0.5f);
				p[bitmap_layout.a] = (unsigned char) (c[3] * 255 + 0.5f);
			}
		}
		guit->bitmap->modified(bitmap);
		res = ctx->plot->bitmap(ctx, bitmap, r.x0, r.y0, bw, bh, 0, BITMAPF_NONE);
		keep_until_drawn(bitmap);
		return res == NSERROR_OK;
	}
}
