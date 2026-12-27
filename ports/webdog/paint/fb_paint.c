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
 * The framebuffer front end's drawing layer (OSSys): see fb_paint.h.
 *
 * Every surface here keeps its pixels in the framebuffer's byte order (on
 * OSSys red, green, blue, then alpha or nothing), premultiplied; PlutoVG
 * thinks of a pixel as blue, green, red, alpha, so colours given to it have
 * red and blue exchanged when the framebuffer's order is the other one. The
 * framebuffer itself has no alpha: what is drawn on it is mixed as if it
 * were opaque.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libnsfb.h>
#include <libnsfb_plot.h>
#include <plutovg.h>

#include "utils/errors.h"
#include "netsurf/types.h"
#include "netsurf/plot_style.h"
#include "netsurf/plotters.h"
#include "netsurf/plot_paint.h"

#include "framebuffer/fb_paint.h"
#include "netsurf/paint_svg.h"

/* The most pixels a group may have (else it is drawn straight through). */
#define FBZ_MOST_PIXELS (4096 * 4096)
#define FBZ_DEPTH 32

/** Somewhere to draw: the framebuffer or a group's picture. */
struct fbz_target {
	uint8_t *px;
	int stride, w, h;
	int ox, oy;		/* the target coordinates of pixel (0, 0) */
	bool alpha;		/* it keeps alpha (a group) */
	nsfb_bbox_t clip;	/* in target coordinates */
	plutovg_surface_t *surface;
	plutovg_canvas_t *canvas;
};

struct fbz_layer {
	struct fbz_target t;
	struct plot_paint_group g;
	bool mask;		/* a mask for the layer below */
	bool through;		/* too big: drawn straight onto what is below */
	nsfb_bbox_t below_clip;	/* the clip of what is below when it began */
};

static struct fbz_layer layers[FBZ_DEPTH];
static int depth;
/* (Groups begun beyond the stack's depth, ignored.) */
static int overflow;

static struct fbz_target screen;
/* The framebuffer's order: red first (else blue first, as PlutoVG's). */
static bool red_first = true;
static int R = 0, B = 2;

bool fbz_active(void)
{
	return depth > 0;
}

/* --- targets ------------------------------------------------------------ */

static void screen_from(nsfb_t *fb)
{
	uint8_t *ptr;
	int line, w, h;
	enum nsfb_format_e fmt;

	if (nsfb_get_buffer(fb, &ptr, &line) != 0 ||
			nsfb_get_geometry(fb, &w, &h, &fmt) != 0)
		return;
	red_first = !(fmt == NSFB_FMT_XRGB8888 || fmt == NSFB_FMT_ARGB8888);
	R = red_first ? 0 : 2;
	B = red_first ? 2 : 0;
	if (screen.px != ptr || screen.stride != line || screen.w != w ||
			screen.h != h || screen.canvas == NULL) {
		if (screen.canvas != NULL)
			plutovg_canvas_destroy(screen.canvas);
		if (screen.surface != NULL)
			plutovg_surface_destroy(screen.surface);
		screen.surface = plutovg_surface_create_for_data(ptr, w, h, line);
		screen.canvas = screen.surface != NULL ?
				plutovg_canvas_create(screen.surface) : NULL;
		screen.px = ptr;
		screen.stride = line;
		screen.w = w;
		screen.h = h;
	}
	screen.ox = screen.oy = 0;
	screen.alpha = false;
	nsfb_plot_get_clip(fb, &screen.clip);
}

void fbz_use(nsfb_t *fb)
{
	screen_from(fb);
}

/* Where drawing goes now: the innermost group that has a picture, else the
 * framebuffer (screen_from must have been called for it). */
static struct fbz_target *target(void)
{
	for (int i = depth - 1; i >= 0; i--)
		if (!layers[i].through)
			return &layers[i].t;
	return &screen;
}

/* The target's clip within its pixels; false if nothing is left. */
static bool clip_of(const struct fbz_target *t, nsfb_bbox_t *c)
{
	*c = t->clip;
	if (c->x0 < t->ox) c->x0 = t->ox;
	if (c->y0 < t->oy) c->y0 = t->oy;
	if (c->x1 > t->ox + t->w) c->x1 = t->ox + t->w;
	if (c->y1 > t->oy + t->h) c->y1 = t->oy + t->h;
	return c->x0 < c->x1 && c->y0 < c->y1;
}

/* PlutoVG's canvas for t, set to draw in target coordinates within the
 * clip (restore it after); NULL if there is nothing to draw on. */
static plutovg_canvas_t *begin_canvas(struct fbz_target *t)
{
	nsfb_bbox_t c;
	if (t->canvas == NULL || !clip_of(t, &c))
		return NULL;
	plutovg_canvas_save(t->canvas);
	plutovg_canvas_reset_matrix(t->canvas);
	plutovg_canvas_translate(t->canvas, -t->ox, -t->oy);
	plutovg_canvas_clip_rect(t->canvas, c.x0, c.y0, c.x1 - c.x0, c.y1 - c.y0);
	return t->canvas;
}

static void end_canvas(struct fbz_target *t)
{
	plutovg_canvas_restore(t->canvas);
}

/* A css_color (ARGB) as PlutoVG's colour, in the framebuffer's order. */
static void set_argb(plutovg_canvas_t *cv, uint32_t c, float alpha)
{
	float r = ((c >> 16) & 0xff) / 255.0f, g = ((c >> 8) & 0xff) / 255.0f,
		b = (c & 0xff) / 255.0f, a = ((c >> 24) & 0xff) / 255.0f * alpha;
	if (red_first)
		plutovg_canvas_set_rgba(cv, b, g, r, a);
	else
		plutovg_canvas_set_rgba(cv, r, g, b, a);
}

/* NetSurf's colour ((1-A)BGR) as a css_color. */
static uint32_t ns_argb(colour c)
{
	unsigned t = (c >> 24) & 0xff;
	unsigned a = (t <= 1 || t == 0xff) ? 255 : 255 - t;
	return (a << 24) | ((c & 0xff) << 16) | (c & 0xff00) | ((c >> 16) & 0xff);
}

/* --- pixels ---------------------------------------------------------------- */

/* A colour premultiplied, as four bytes in the framebuffer's order. */
static void premultiplied(uint32_t argb, unsigned cover, uint8_t out[4])
{
	unsigned a = ((argb >> 24) & 0xff) * cover / 255;
	out[R] = (((argb >> 16) & 0xff) * a + 127) / 255;
	out[1] = (((argb >> 8) & 0xff) * a + 127) / 255;
	out[B] = ((argb & 0xff) * a + 127) / 255;
	out[3] = a;
}

static inline void over(uint8_t *d, const uint8_t s[4])
{
	unsigned k = 255 - s[3];
	if (k == 0) {
		memcpy(d, s, 4);
		return;
	}
	d[0] = s[0] + (d[0] * k + 127) / 255;
	d[1] = s[1] + (d[1] * k + 127) / 255;
	d[2] = s[2] + (d[2] * k + 127) / 255;
	d[3] = s[3] + (d[3] * k + 127) / 255;
}

static inline uint8_t *at(const struct fbz_target *t, int x, int y)
{
	return t->px + (y - t->oy) * t->stride + (x - t->ox) * 4;
}

void fbz_clip(const nsfb_bbox_t *clip)
{
	struct fbz_target *t = target();
	if (t != &screen)
		t->clip = *clip;
}

void fbz_fill(const nsfb_bbox_t *r, colour c)
{
	struct fbz_target *t = target();
	nsfb_bbox_t k;
	uint8_t s[4];
	if (!clip_of(t, &k))
		return;
	if (r->x0 > k.x0) k.x0 = r->x0;
	if (r->y0 > k.y0) k.y0 = r->y0;
	if (r->x1 < k.x1) k.x1 = r->x1;
	if (r->y1 < k.y1) k.y1 = r->y1;
	if (k.x0 >= k.x1 || k.y0 >= k.y1)
		return;
	premultiplied(ns_argb(c), 255, s);
	for (int y = k.y0; y < k.y1; y++) {
		uint8_t *p = at(t, k.x0, y);
		if (s[3] == 255) {
			for (int x = k.x0; x < k.x1; x++, p += 4)
				memcpy(p, s, 4);
		} else {
			for (int x = k.x0; x < k.x1; x++, p += 4)
				over(p, s);
		}
	}
}

void fbz_rectangle(const nsfb_bbox_t *r, int width, colour c, int pattern)
{
	nsfb_bbox_t s[4];
	int w = width < 1 ? 1 : width;
	(void) pattern;	/* (dots and dashes drawn solid in a group) */
	s[0] = (nsfb_bbox_t) { r->x0, r->y0, r->x1, r->y0 + w };
	s[1] = (nsfb_bbox_t) { r->x0, r->y1 - w, r->x1, r->y1 };
	s[2] = (nsfb_bbox_t) { r->x0, r->y0 + w, r->x0 + w, r->y1 - w };
	s[3] = (nsfb_bbox_t) { r->x1 - w, r->y0 + w, r->x1, r->y1 - w };
	for (int k = 0; k < 4; k++)
		fbz_fill(&s[k], c);
}

void fbz_line(const nsfb_bbox_t *line, int width, colour c, int pattern)
{
	struct fbz_target *t = target();
	plutovg_canvas_t *cv = begin_canvas(t);
	float w = width < 1 ? 1 : width;
	if (cv == NULL)
		return;
	set_argb(cv, ns_argb(c), 1);
	plutovg_canvas_set_line_width(cv, w);
	if (pattern != 0) {
		float d[2] = { pattern == 1 ? w : 3 * w, pattern == 1 ? w : 3 * w };
		plutovg_canvas_set_dash_array(cv, d, 2);
	}
	/* (NetSurf's lines run along pixel centres) */
	plutovg_canvas_move_to(cv, line->x0 + 0.5f, line->y0 + 0.5f);
	plutovg_canvas_line_to(cv, line->x1 + 0.5f, line->y1 + 0.5f);
	plutovg_canvas_stroke(cv);
	end_canvas(t);
}

void fbz_polygon(const int *p, unsigned int n, colour c)
{
	struct fbz_target *t = target();
	plutovg_canvas_t *cv;
	if (n < 3 || (cv = begin_canvas(t)) == NULL)
		return;
	set_argb(cv, ns_argb(c), 1);
	plutovg_canvas_move_to(cv, p[0], p[1]);
	for (unsigned int i = 1; i < n; i++)
		plutovg_canvas_line_to(cv, p[2 * i], p[2 * i + 1]);
	plutovg_canvas_close_path(cv);
	plutovg_canvas_fill(cv);
	end_canvas(t);
}

void fbz_disc(int x, int y, int radius, const plot_style_t *style)
{
	struct fbz_target *t = target();
	plutovg_canvas_t *cv = begin_canvas(t);
	if (cv == NULL)
		return;
	if (style->fill_type != PLOT_OP_TYPE_NONE) {
		set_argb(cv, ns_argb(style->fill_colour), 1);
		plutovg_canvas_circle(cv, x, y, radius);
		plutovg_canvas_fill(cv);
	}
	if (style->stroke_type != PLOT_OP_TYPE_NONE) {
		set_argb(cv, ns_argb(style->stroke_colour), 1);
		plutovg_canvas_set_line_width(cv, 1);
		plutovg_canvas_circle(cv, x, y, radius);
		plutovg_canvas_stroke(cv);
	}
	end_canvas(t);
}

void fbz_arc(int x, int y, int radius, int angle1, int angle2, colour c)
{
	struct fbz_target *t = target();
	plutovg_canvas_t *cv = begin_canvas(t);
	if (cv == NULL)
		return;
	set_argb(cv, ns_argb(c), 1);
	plutovg_canvas_set_line_width(cv, 1);
	/* (anticlockwise from the horizontal, in degrees, y down) */
	plutovg_canvas_arc(cv, x, y, radius, -angle1 * (float) M_PI / 180,
			-angle2 * (float) M_PI / 180, true);
	plutovg_canvas_stroke(cv);
	end_canvas(t);
}

void fbz_bitmap(nsfb_t *bm, const nsfb_bbox_t *loc, bool repeat_x, bool repeat_y)
{
	struct fbz_target *t = target();
	uint8_t *src;
	int sline, bw, bh, w = loc->x1 - loc->x0, h = loc->y1 - loc->y0;
	enum nsfb_format_e fmt;
	nsfb_bbox_t k;
	bool alpha;

	if (w <= 0 || h <= 0 || !clip_of(t, &k) ||
			nsfb_get_buffer(bm, &src, &sline) != 0 ||
			nsfb_get_geometry(bm, &bw, &bh, &fmt) != 0 || bw <= 0 || bh <= 0)
		return;
	alpha = fmt == NSFB_FMT_ABGR8888;
	if (!repeat_x) {
		if (loc->x0 > k.x0) k.x0 = loc->x0;
		if (loc->x1 < k.x1) k.x1 = loc->x1;
	}
	if (!repeat_y) {
		if (loc->y0 > k.y0) k.y0 = loc->y0;
		if (loc->y1 < k.y1) k.y1 = loc->y1;
	}
	if (k.x0 >= k.x1 || k.y0 >= k.y1)
		return;
	for (int y = k.y0; y < k.y1; y++) {
		int ty = ((y - loc->y0) % h + h) % h;
		const uint8_t *row = src + (ty * bh / h) * sline;
		uint8_t *d = at(t, k.x0, y);
		for (int x = k.x0; x < k.x1; x++, d += 4) {
			int tx = ((x - loc->x0) % w + w) % w;
			const uint8_t *p = row + (tx * bw / w) * 4;
			/* (the bitmap: red, green, blue, alpha) */
			unsigned a = alpha ? p[3] : 255;
			uint8_t s[4];
			if (a == 0)
				continue;
			s[R] = (p[0] * a + 127) / 255;
			s[1] = (p[1] * a + 127) / 255;
			s[B] = (p[2] * a + 127) / 255;
			s[3] = a;
			over(d, s);
		}
	}
}

void fbz_glyph(const nsfb_bbox_t *loc, const uint8_t *pixels, int pitch,
		bool mono, colour c)
{
	struct fbz_target *t = target();
	uint32_t argb = ns_argb(c);
	nsfb_bbox_t k;
	if (!clip_of(t, &k))
		return;
	if (loc->x0 > k.x0) k.x0 = loc->x0;
	if (loc->y0 > k.y0) k.y0 = loc->y0;
	if (loc->x1 < k.x1) k.x1 = loc->x1;
	if (loc->y1 < k.y1) k.y1 = loc->y1;
	for (int y = k.y0; y < k.y1; y++) {
		const uint8_t *row = pixels + (y - loc->y0) * pitch;
		uint8_t *d = at(t, k.x0, y);
		for (int x = k.x0; x < k.x1; x++, d += 4) {
			int gx = x - loc->x0;
			unsigned v = mono ? ((row[gx >> 3] >> (7 - (gx & 7))) & 1) * 255 :
					row[gx];
			uint8_t s[4];
			if (v == 0)
				continue;
			premultiplied(argb, v, s);
			over(d, s);
		}
	}
}

/* A colour glyph (an emoji): premultiplied blue, green, red and alpha, as FreeType renders a
 * colour bitmap, drawn as it is. */
void fbz_glyph_bgra(const nsfb_bbox_t *loc, const uint8_t *pixels, int pitch)
{
	struct fbz_target *t = target();
	nsfb_bbox_t k;
	if (!clip_of(t, &k))
		return;
	if (loc->x0 > k.x0) k.x0 = loc->x0;
	if (loc->y0 > k.y0) k.y0 = loc->y0;
	if (loc->x1 < k.x1) k.x1 = loc->x1;
	if (loc->y1 < k.y1) k.y1 = loc->y1;
	for (int y = k.y0; y < k.y1; y++) {
		const uint8_t *row = pixels + (y - loc->y0) * pitch + (k.x0 - loc->x0) * 4;
		uint8_t *d = at(t, k.x0, y);
		for (int x = k.x0; x < k.x1; x++, d += 4, row += 4) {
			uint8_t s[4];
			if (row[3] == 0)
				continue;
			s[R] = row[2];
			s[1] = row[1];
			s[B] = row[0];
			s[3] = row[3];
			over(d, s);
		}
	}
}

/* --- paths ---------------------------------------------------------------- */

static void add_path(plutovg_canvas_t *cv, const float *p, unsigned int n)
{
	unsigned int i = 0;
	while (i < n) {
		switch ((int) p[i]) {
		case PLOTTER_PATH_MOVE:
			if (i + 2 >= n) return;
			plutovg_canvas_move_to(cv, p[i + 1], p[i + 2]);
			i += 3;
			break;
		case PLOTTER_PATH_LINE:
			if (i + 2 >= n) return;
			plutovg_canvas_line_to(cv, p[i + 1], p[i + 2]);
			i += 3;
			break;
		case PLOTTER_PATH_BEZIER:
			if (i + 6 >= n) return;
			plutovg_canvas_cubic_to(cv, p[i + 1], p[i + 2], p[i + 3],
					p[i + 4], p[i + 5], p[i + 6]);
			i += 7;
			break;
		case PLOTTER_PATH_CLOSE:
			plutovg_canvas_close_path(cv);
			i++;
			break;
		default:
			return;
		}
	}
}

void fbz_path(nsfb_t *fb, const plot_style_t *st, const float *p,
		unsigned int n, const float m[6])
{
	struct fbz_target *t;
	plutovg_canvas_t *cv;
	plutovg_matrix_t mx;

	screen_from(fb);
	t = target();
	if ((cv = begin_canvas(t)) == NULL)
		return;
	plutovg_matrix_init(&mx, m[0], m[1], m[2], m[3], m[4], m[5]);
	plutovg_canvas_transform(cv, &mx);
	if (st->fill_type != PLOT_OP_TYPE_NONE &&
			st->fill_colour != NS_TRANSPARENT &&
			st->fill_transparency < 255) {
		add_path(cv, p, n);
		set_argb(cv, ns_argb(st->fill_colour),
				(255 - st->fill_transparency) / 255.0f);
		plutovg_canvas_set_fill_rule(cv, st->path_evenodd ?
				PLUTOVG_FILL_RULE_EVEN_ODD : PLUTOVG_FILL_RULE_NON_ZERO);
		plutovg_canvas_fill(cv);
	}
	if (st->stroke_type != PLOT_OP_TYPE_NONE &&
			st->stroke_colour != NS_TRANSPARENT &&
			st->stroke_transparency < 255 && st->stroke_width > 0) {
		add_path(cv, p, n);
		set_argb(cv, ns_argb(st->stroke_colour),
				(255 - st->stroke_transparency) / 255.0f);
		plutovg_canvas_set_line_width(cv,
				plot_style_fixed_to_float(st->stroke_width));
		plutovg_canvas_set_line_cap(cv, st->path_cap == 1 ?
				PLUTOVG_LINE_CAP_ROUND : st->path_cap == 2 ?
				PLUTOVG_LINE_CAP_SQUARE : PLUTOVG_LINE_CAP_BUTT);
		plutovg_canvas_set_line_join(cv, PLUTOVG_LINE_JOIN_ROUND);
		plutovg_canvas_stroke(cv);
	}
	plutovg_canvas_new_path(cv);
	end_canvas(t);
}

/* A rounded rectangle's outline, as a path on the canvas (clockwise). */
static void add_rrect(plutovg_canvas_t *cv, const struct plot_rrect *r)
{
	const float k = 0.55228475f;
	float x0 = r->x0, y0 = r->y0, x1 = r->x1, y1 = r->y1;
	const float *rx = r->rx, *ry = r->ry;
	if (x1 <= x0 || y1 <= y0)
		return;
	plutovg_canvas_move_to(cv, x0 + rx[0], y0);
	plutovg_canvas_line_to(cv, x1 - rx[1], y0);
	if (rx[1] > 0 && ry[1] > 0)
		plutovg_canvas_cubic_to(cv, x1 - rx[1] + rx[1] * k, y0,
				x1, y0 + ry[1] - ry[1] * k, x1, y0 + ry[1]);
	plutovg_canvas_line_to(cv, x1, y1 - ry[2]);
	if (rx[2] > 0 && ry[2] > 0)
		plutovg_canvas_cubic_to(cv, x1, y1 - ry[2] + ry[2] * k,
				x1 - rx[2] + rx[2] * k, y1, x1 - rx[2], y1);
	plutovg_canvas_line_to(cv, x0 + rx[3], y1);
	if (rx[3] > 0 && ry[3] > 0)
		plutovg_canvas_cubic_to(cv, x0 + rx[3] - rx[3] * k, y1,
				x0, y1 - ry[3] + ry[3] * k, x0, y1 - ry[3]);
	plutovg_canvas_line_to(cv, x0, y0 + ry[0]);
	if (rx[0] > 0 && ry[0] > 0)
		plutovg_canvas_cubic_to(cv, x0, y0 + ry[0] - ry[0] * k,
				x0 + rx[0] - rx[0] * k, y0, x0 + rx[0], y0);
	plutovg_canvas_close_path(cv);
}

static void rrect_moved(struct plot_rrect *r, float dx, float dy, float grow)
{
	r->x0 += dx - grow;
	r->y0 += dy - grow;
	r->x1 += dx + grow;
	r->y1 += dy + grow;
	for (int i = 0; i < 4; i++) {
		if (r->rx[i] > 0 || grow > 0) {
			r->rx[i] = r->rx[i] > 0 ? r->rx[i] + grow : r->rx[i];
			r->ry[i] = r->ry[i] > 0 ? r->ry[i] + grow : r->ry[i];
		}
		if (r->rx[i] < 0) r->rx[i] = 0;
		if (r->ry[i] < 0) r->ry[i] = 0;
	}
	if (r->x1 < r->x0) r->x1 = r->x0;
	if (r->y1 < r->y0) r->y1 = r->y0;
}

/* --- blur ----------------------------------------------------------------- */

/* One box blur of radius r along a line of n values, from src (sstep
 * apart) to dst (one apart). */
static void box_line(const uint8_t *src, int sstep, uint8_t *dst, int n, int r)
{
	int sum = 0, w = 2 * r + 1;
	for (int i = 0; i < r && i < n; i++)
		sum += src[i * sstep];
	for (int i = 0; i < n; i++) {
		int add = i + r, drop = i - r - 1;
		if (add < n)
			sum += src[add * sstep];
		if (drop >= 0)
			sum -= src[drop * sstep];
		dst[i] = (uint8_t) ((sum + w / 2) / w);
	}
}

/* A Gaussian blur of deviation sigma (three box blurs), of the channels
 * [c0, c1) of a w by h picture of four bytes a pixel. */
static void blur(uint8_t *px, int stride, int w, int h, float sigma, int c0, int c1)
{
	int boxes[3];
	uint8_t *tmp;
	int n = w > h ? w : h;
	if (sigma < 0.5f || w <= 0 || h <= 0)
		return;
	{
		/* (sizes of three boxes for a Gaussian of this deviation) */
		float ideal = sqrtf(12 * sigma * sigma / 3 + 1);
		int wl = (int) floorf(ideal);
		if (wl % 2 == 0) wl--;
		int wu = wl + 2;
		float mi = (12 * sigma * sigma - 3 * wl * wl - 12 * wl - 9) / (-4.0f * wl - 4);
		int m = (int) roundf(mi);
		for (int i = 0; i < 3; i++)
			boxes[i] = ((i < m ? wl : wu) - 1) / 2;
	}
	tmp = malloc(n);
	if (tmp == NULL)
		return;
	for (int c = c0; c < c1; c++) {
		for (int pass = 0; pass < 3; pass++) {
			int r = boxes[pass];
			if (r <= 0)
				continue;
			for (int y = 0; y < h; y++) {
				uint8_t *row = px + y * stride + c;
				box_line(row, 4, tmp, w, r);
				for (int x = 0; x < w; x++)
					row[x * 4] = tmp[x];
			}
			for (int x = 0; x < w; x++) {
				uint8_t *col = px + x * 4 + c;
				box_line(col, stride, tmp, h, r);
				for (int y = 0; y < h; y++)
					col[y * stride] = tmp[y];
			}
		}
	}
	free(tmp);
}

/* --- groups ----------------------------------------------------------------- */

static bool layer_alloc(struct fbz_layer *l, int x0, int y0, int x1, int y1)
{
	int w = x1 - x0, h = y1 - y0;
	memset(&l->t, 0, sizeof l->t);
	if (w <= 0 || h <= 0 || (long) w * h > FBZ_MOST_PIXELS)
		return false;
	l->t.surface = plutovg_surface_create(w, h);
	if (l->t.surface == NULL)
		return false;
	l->t.canvas = plutovg_canvas_create(l->t.surface);
	if (l->t.canvas == NULL) {
		plutovg_surface_destroy(l->t.surface);
		l->t.surface = NULL;
		return false;
	}
	l->t.px = plutovg_surface_get_data(l->t.surface);
	l->t.stride = plutovg_surface_get_stride(l->t.surface);
	memset(l->t.px, 0, (size_t) l->t.stride * h);
	l->t.w = w;
	l->t.h = h;
	l->t.ox = x0;
	l->t.oy = y0;
	l->t.alpha = true;
	l->t.clip = (nsfb_bbox_t) { x0, y0, x1, y1 };
	return true;
}

static void layer_free(struct fbz_layer *l)
{
	if (l->t.canvas != NULL)
		plutovg_canvas_destroy(l->t.canvas);
	if (l->t.surface != NULL)
		plutovg_surface_destroy(l->t.surface);
	memset(&l->t, 0, sizeof l->t);
}

/* Everything of t outside a shape taken away. */
static void clip_to(struct fbz_target *t, const struct plot_rrect *r)
{
	plutovg_canvas_t *cv = t->canvas;
	plutovg_canvas_save(cv);
	plutovg_canvas_reset_matrix(cv);
	plutovg_canvas_translate(cv, -t->ox, -t->oy);
	plutovg_canvas_set_operator(cv, PLUTOVG_OPERATOR_DST_OUT);
	plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_EVEN_ODD);
	plutovg_canvas_set_rgba(cv, 0, 0, 0, 1);
	plutovg_canvas_rect(cv, t->ox - 1, t->oy - 1, t->w + 2, t->h + 2);
	add_rrect(cv, r);
	plutovg_canvas_fill(cv);
	plutovg_canvas_restore(cv);
}

static inline uint8_t clamp8(float v, float most)
{
	return v <= 0 ? 0 : v >= most ? (uint8_t) most : (uint8_t) (v + 0.5f);
}

/* A colour matrix (straight colour, as premultiplied: the same, as it has
 * no constant part) of each pixel. */
static void colour_matrix(struct fbz_target *t, const float m[9])
{
	for (int y = 0; y < t->h; y++) {
		uint8_t *p = t->px + y * t->stride;
		for (int x = 0; x < t->w; x++, p += 4) {
			float r = p[R], g = p[1], b = p[B], a = p[3];
			if (a == 0)
				continue;
			p[R] = clamp8(m[0] * r + m[1] * g + m[2] * b, a);
			p[1] = clamp8(m[3] * r + m[4] * g + m[5] * b, a);
			p[B] = clamp8(m[6] * r + m[7] * g + m[8] * b, a);
		}
	}
}

/* c' = c k + a o (premultiplied: o of the alpha), each colour channel. */
static void colour_linear(struct fbz_target *t, float k, float o)
{
	for (int y = 0; y < t->h; y++) {
		uint8_t *p = t->px + y * t->stride;
		for (int x = 0; x < t->w; x++, p += 4) {
			float a = p[3];
			if (a == 0)
				continue;
			for (int c = 0; c < 3; c++)
				p[c] = clamp8(p[c] * k + a * o, a);
		}
	}
}

static void drop_shadow(struct fbz_target *t, const struct plot_filter *f)
{
	size_t size = (size_t) t->stride * t->h;
	uint8_t *sh = calloc(1, size);
	uint8_t col[4];
	int dx = (int) lroundf(f->dx), dy = (int) lroundf(f->dy);
	if (sh == NULL)
		return;
	premultiplied(f->colour, 255, col);
	for (int y = 0; y < t->h; y++) {
		int sy = y - dy;
		if (sy < 0 || sy >= t->h)
			continue;
		for (int x = 0; x < t->w; x++) {
			int sx = x - dx;
			if (sx < 0 || sx >= t->w)
				continue;
			sh[y * t->stride + x * 4 + 3] = t->px[sy * t->stride + sx * 4 + 3];
		}
	}
	blur(sh, t->stride, t->w, t->h, f->a, 3, 4);
	for (int y = 0; y < t->h; y++) {
		uint8_t *s = sh + y * t->stride, *d = t->px + y * t->stride;
		for (int x = 0; x < t->w; x++, s += 4, d += 4) {
			unsigned a = s[3];
			uint8_t under[4], top[4];
			if (a == 0)
				continue;
			under[0] = col[0] * a / 255;
			under[1] = col[1] * a / 255;
			under[2] = col[2] * a / 255;
			under[3] = col[3] * a / 255;
			memcpy(top, d, 4);
			memcpy(d, under, 4);
			over(d, top);
		}
	}
	free(sh);
}

static void apply_filters(struct fbz_target *t, const struct plot_paint_group *g)
{
	for (unsigned int i = 0; i < g->nfilters && i < PLOT_PAINT_FILTERS; i++) {
		const struct plot_filter *f = &g->filters[i];
		float a = f->a;
		switch (f->kind) {
		case PLOT_FILTER_BLUR:
			blur(t->px, t->stride, t->w, t->h, a, 0, 4);
			break;
		case PLOT_FILTER_BRIGHTNESS:
			colour_linear(t, a, 0);
			break;
		case PLOT_FILTER_CONTRAST:
			colour_linear(t, a, 0.5f - 0.5f * a);
			break;
		case PLOT_FILTER_INVERT:
			colour_linear(t, 1 - 2 * a, a);
			break;
		case PLOT_FILTER_OPACITY:
			for (int y = 0; y < t->h; y++) {
				uint8_t *p = t->px + y * t->stride;
				for (int x = 0; x < t->w * 4; x++)
					p[x] = (uint8_t) (p[x] * a + 0.5f);
			}
			break;
		case PLOT_FILTER_GRAYSCALE: {
			float k = 1 - (a > 1 ? 1 : a);
			float m[9] = {
				0.2126f + 0.7874f * k, 0.7152f - 0.7152f * k, 0.0722f - 0.0722f * k,
				0.2126f - 0.2126f * k, 0.7152f + 0.2848f * k, 0.0722f - 0.0722f * k,
				0.2126f - 0.2126f * k, 0.7152f - 0.7152f * k, 0.0722f + 0.9278f * k };
			colour_matrix(t, m);
			break;
		}
		case PLOT_FILTER_SEPIA: {
			float k = 1 - (a > 1 ? 1 : a);
			float m[9] = {
				0.393f + 0.607f * k, 0.769f - 0.769f * k, 0.189f - 0.189f * k,
				0.349f - 0.349f * k, 0.686f + 0.314f * k, 0.168f - 0.168f * k,
				0.272f - 0.272f * k, 0.534f - 0.534f * k, 0.131f + 0.869f * k };
			colour_matrix(t, m);
			break;
		}
		case PLOT_FILTER_SATURATE: {
			float m[9] = {
				0.213f + 0.787f * a, 0.715f - 0.715f * a, 0.072f - 0.072f * a,
				0.213f - 0.213f * a, 0.715f + 0.285f * a, 0.072f - 0.072f * a,
				0.213f - 0.213f * a, 0.715f - 0.715f * a, 0.072f + 0.928f * a };
			colour_matrix(t, m);
			break;
		}
		case PLOT_FILTER_HUE_ROTATE: {
			float c = cosf(a * (float) M_PI / 180), s = sinf(a * (float) M_PI / 180);
			float m[9] = {
				0.213f + c * 0.787f - s * 0.213f, 0.715f - c * 0.715f - s * 0.715f, 0.072f - c * 0.072f + s * 0.928f,
				0.213f - c * 0.213f + s * 0.143f, 0.715f + c * 0.285f + s * 0.140f, 0.072f - c * 0.072f - s * 0.283f,
				0.213f - c * 0.213f - s * 0.787f, 0.715f - c * 0.715f + s * 0.715f, 0.072f + c * 0.928f + s * 0.072f };
			colour_matrix(t, m);
			break;
		}
		case PLOT_FILTER_DROP_SHADOW:
			drop_shadow(t, f);
			break;
		}
	}
}

/* A premultiplied picture's pixel at (u, v), bilinear; outside, nothing. */
static inline void sample(const struct fbz_target *s, float u, float v, float out[4])
{
	int x0 = (int) floorf(u), y0 = (int) floorf(v);
	float fx = u - x0, fy = v - y0;
	out[0] = out[1] = out[2] = out[3] = 0;
	for (int k = 0; k < 4; k++) {
		int x = x0 + (k & 1), y = y0 + (k >> 1);
		float wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
		const uint8_t *p;
		if (x < 0 || y < 0 || x >= s->w || y >= s->h || wgt == 0)
			continue;
		p = s->px + y * s->stride + x * 4;
		out[0] += wgt * p[0];
		out[1] += wgt * p[1];
		out[2] += wgt * p[2];
		out[3] += wgt * p[3];
	}
}

/* The group's picture onto what is below (d), within clip. */
static void composite(struct fbz_layer *l, struct fbz_target *d, const nsfb_bbox_t *clip)
{
	const struct fbz_target *s = &l->t;
	float op = l->g.opacity;
	nsfb_bbox_t k = *clip;
	if (op <= 0)
		return;
	if (op > 1)
		op = 1;
	if (k.x0 < d->ox) k.x0 = d->ox;
	if (k.y0 < d->oy) k.y0 = d->oy;
	if (k.x1 > d->ox + d->w) k.x1 = d->ox + d->w;
	if (k.y1 > d->oy + d->h) k.y1 = d->oy + d->h;

	if (!l->g.transformed) {
		unsigned o = (unsigned) (op * 255 + 0.5f);
		if (k.x0 < s->ox) k.x0 = s->ox;
		if (k.y0 < s->oy) k.y0 = s->oy;
		if (k.x1 > s->ox + s->w) k.x1 = s->ox + s->w;
		if (k.y1 > s->oy + s->h) k.y1 = s->oy + s->h;
		for (int y = k.y0; y < k.y1; y++) {
			const uint8_t *p = at(s, k.x0, y);
			uint8_t *q = at(d, k.x0, y);
			for (int x = k.x0; x < k.x1; x++, p += 4, q += 4) {
				float a;
				if (p[3] == 0)
					continue;
				if (o == 255) {
					over(q, p);
					continue;
				}
				/* (unrounded, as browsers blend: half red on
				 * white is #ff8080) */
				a = 1 - p[3] * op / 255;
				for (int i = 0; i < 4; i++) {
					float v = p[i] * op + q[i] * a + 0.5f;
					q[i] = v >= 255 ? 255 : (uint8_t) v;
				}
			}
		}
		return;
	}
	{
		/* Through the matrix m (group coordinates to target): each
		 * pixel of the target sampled back through its inverse. */
		const float *m = l->g.m;
		float det = m[0] * m[3] - m[1] * m[2], inv[6], xs[4], ys[4];
		int x0, y0, x1, y1;
		if (fabsf(det) < 1e-6f)
			return;
		inv[0] = m[3] / det; inv[1] = -m[1] / det;
		inv[2] = -m[2] / det; inv[3] = m[0] / det;
		inv[4] = -(inv[0] * m[4] + inv[2] * m[5]);
		inv[5] = -(inv[1] * m[4] + inv[3] * m[5]);
		for (int c = 0; c < 4; c++) {
			float u = (c & 1) ? s->ox + s->w : s->ox;
			float v = (c >> 1) ? s->oy + s->h : s->oy;
			xs[c] = m[0] * u + m[2] * v + m[4];
			ys[c] = m[1] * u + m[3] * v + m[5];
		}
		x0 = (int) floorf(fminf(fminf(xs[0], xs[1]), fminf(xs[2], xs[3])));
		x1 = (int) ceilf(fmaxf(fmaxf(xs[0], xs[1]), fmaxf(xs[2], xs[3])));
		y0 = (int) floorf(fminf(fminf(ys[0], ys[1]), fminf(ys[2], ys[3])));
		y1 = (int) ceilf(fmaxf(fmaxf(ys[0], ys[1]), fmaxf(ys[2], ys[3])));
		if (x0 < k.x0) x0 = k.x0;
		if (y0 < k.y0) y0 = k.y0;
		if (x1 > k.x1) x1 = k.x1;
		if (y1 > k.y1) y1 = k.y1;
		for (int y = y0; y < y1; y++) {
			uint8_t *q = at(d, x0, y);
			for (int x = x0; x < x1; x++, q += 4) {
				float u = inv[0] * (x + 0.5f) + inv[2] * (y + 0.5f) + inv[4] - s->ox - 0.5f;
				float v = inv[1] * (x + 0.5f) + inv[3] * (y + 0.5f) + inv[5] - s->oy - 0.5f;
				float c[4];
				uint8_t px[4];
				if (u < -1 || v < -1 || u > s->w || v > s->h)
					continue;
				sample(s, u, v, c);
				if (c[3] < 0.5f)
					continue;
				for (int i = 0; i < 4; i++)
					px[i] = clamp8(c[i] * op, 255);
				over(q, px);
			}
		}
	}
}

static void group_begin(const struct plot_paint_group *g)
{
	struct fbz_layer *l;
	struct fbz_target *below = target();
	if (depth == FBZ_DEPTH) {
		overflow++;
		return;
	}
	l = &layers[depth];
	memset(l, 0, sizeof *l);
	l->g = *g;
	l->below_clip = below->clip;
	if (!layer_alloc(l, g->x0, g->y0, g->x1, g->y1))
		l->through = true;
	depth++;
}

static void mask_begin(void)
{
	struct fbz_layer *l, *grp;
	if (depth == FBZ_DEPTH || depth == 0) {
		overflow++;
		return;
	}
	grp = &layers[depth - 1];
	l = &layers[depth];
	memset(l, 0, sizeof *l);
	l->mask = true;
	l->below_clip = grp->t.clip;
	if (grp->through || !layer_alloc(l, grp->t.ox, grp->t.oy,
			grp->t.ox + grp->t.w, grp->t.oy + grp->t.h))
		l->through = true;
	depth++;
}

static void group_end(void)
{
	struct fbz_layer *l;
	if (overflow > 0) {
		overflow--;
		return;
	}
	if (depth == 0)
		return;
	l = &layers[--depth];
	if (l->mask) {
		/* the group below multiplied by the mask's alpha */
		struct fbz_layer *g = depth > 0 ? &layers[depth - 1] : NULL;
		if (!l->through && g != NULL && !g->through) {
			for (int y = 0; y < g->t.h; y++) {
				uint8_t *p = g->t.px + y * g->t.stride;
				const uint8_t *m = l->t.px + y * l->t.stride;
				for (int x = 0; x < g->t.w; x++, p += 4, m += 4) {
					unsigned a = m[3];
					if (a == 255)
						continue;
					p[0] = p[0] * a / 255;
					p[1] = p[1] * a / 255;
					p[2] = p[2] * a / 255;
					p[3] = p[3] * a / 255;
				}
			}
		}
		layer_free(l);
		return;
	}
	if (!l->through) {
		struct fbz_target *below = target();
		if (l->g.clipped)
			clip_to(&l->t, &l->g.clip);
		apply_filters(&l->t, &l->g);
		composite(l, below, &l->below_clip);
	}
	layer_free(l);
}

/* --- shapes ----------------------------------------------------------------- */

static void fill_rrect(struct fbz_target *t, const struct plot_rrect *r, uint32_t c)
{
	plutovg_canvas_t *cv = begin_canvas(t);
	if (cv == NULL)
		return;
	set_argb(cv, c, 1);
	add_rrect(cv, r);
	plutovg_canvas_fill(cv);
	end_canvas(t);
}

static void wedge_point(float cx, float cy, float dx, float dy, float depth_x,
		float depth_y, float *ox, float *oy)
{
	/* along (dx, dy) from the corner, until depth_x across or depth_y
	 * down is reached */
	float k = 1e9f;
	if (fabsf(dx) > 1e-3f) k = fminf(k, depth_x / fabsf(dx));
	if (fabsf(dy) > 1e-3f) k = fminf(k, depth_y / fabsf(dy));
	if (k > 1e8f) k = 0;
	*ox = cx + dx * k;
	*oy = cy + dy * k;
}

static void border(struct fbz_target *t, const struct plot_rrect *o,
		const struct plot_rrect *in, const uint32_t col[4])
{
	plutovg_canvas_t *cv = begin_canvas(t);
	bool same = col[0] == col[1] && col[1] == col[2] && col[2] == col[3];
	float wl = in->x0 - o->x0, wt = in->y0 - o->y0;
	float wr = o->x1 - in->x1, wb = o->y1 - in->y1;
	float w = o->x1 - o->x0, h = o->y1 - o->y0;
	if (cv == NULL)
		return;
	plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_EVEN_ODD);
	if (same) {
		set_argb(cv, col[0], 1);
		add_rrect(cv, o);
		add_rrect(cv, in);
		plutovg_canvas_fill(cv);
		end_canvas(t);
		return;
	}
	{
		/* the four outer corners, and points along the lines from
		 * each towards its inner corner, as deep as the box's half */
		float c[4][2] = { { o->x0, o->y0 }, { o->x1, o->y0 },
				{ o->x1, o->y1 }, { o->x0, o->y1 } };
		float d[4][2] = { { wl, wt }, { -wr, wt }, { -wr, -wb }, { wl, -wb } };
		float e[4][2];
		for (int i = 0; i < 4; i++) {
			float dx = d[i][0], dy = d[i][1];
			if (fabsf(dx) < 1e-3f && fabsf(dy) < 1e-3f) {
				dx = (i == 0 || i == 3) ? 1 : -1;
				dy = (i < 2) ? 1 : -1;
			}
			wedge_point(c[i][0], c[i][1], dx, dy, w / 2, h / 2,
					&e[i][0], &e[i][1]);
		}
		for (int s = 0; s < 4; s++) {
			int a = s, b = (s + 1) % 4;
			if (((col[s] >> 24) & 0xff) == 0)
				continue;
			plutovg_canvas_save(cv);
			plutovg_canvas_move_to(cv, c[a][0], c[a][1]);
			plutovg_canvas_line_to(cv, c[b][0], c[b][1]);
			plutovg_canvas_line_to(cv, e[b][0], e[b][1]);
			plutovg_canvas_line_to(cv, e[a][0], e[a][1]);
			plutovg_canvas_close_path(cv);
			plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_NON_ZERO);
			plutovg_canvas_clip(cv);
			plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_EVEN_ODD);
			set_argb(cv, col[s], 1);
			add_rrect(cv, o);
			add_rrect(cv, in);
			plutovg_canvas_fill(cv);
			plutovg_canvas_restore(cv);
		}
	}
	end_canvas(t);
}

static void shadow(struct fbz_target *t, const struct plot_rrect *box,
		float dx, float dy, float sigma, float spread, uint32_t colour,
		bool inset)
{
	struct fbz_layer tmp;
	struct plot_rrect shape = *box;
	nsfb_bbox_t k;
	float m = sigma > 0 ? ceilf(sigma * 3) : 0;
	int x0, y0, x1, y1;
	uint8_t col[4];

	if (((colour >> 24) & 0xff) == 0 || !clip_of(t, &k))
		return;
	premultiplied(colour, 255, col);
	if (inset) {
		rrect_moved(&shape, dx, dy, -spread);
		x0 = (int) floorf(box->x0 - m);
		y0 = (int) floorf(box->y0 - m);
		x1 = (int) ceilf(box->x1 + m);
		y1 = (int) ceilf(box->y1 + m);
	} else {
		rrect_moved(&shape, dx, dy, spread);
		x0 = (int) floorf(shape.x0 - m);
		y0 = (int) floorf(shape.y0 - m);
		x1 = (int) ceilf(shape.x1 + m);
		y1 = (int) ceilf(shape.y1 + m);
	}
	/* (what is outside the clip, but not further than the blur reaches) */
	if (x0 < k.x0 - m) x0 = (int) (k.x0 - m);
	if (y0 < k.y0 - m) y0 = (int) (k.y0 - m);
	if (x1 > k.x1 + m) x1 = (int) (k.x1 + m);
	if (y1 > k.y1 + m) y1 = (int) (k.y1 + m);
	if (x0 >= x1 || y0 >= y1)
		return;
	memset(&tmp, 0, sizeof tmp);
	if (!layer_alloc(&tmp, x0, y0, x1, y1))
		return;
	tmp.g.opacity = 1;
	{
		plutovg_canvas_t *cv = tmp.t.canvas;
		plutovg_canvas_save(cv);
		plutovg_canvas_translate(cv, -x0, -y0);
		if (inset) {
			/* the colour everywhere but the shape */
			for (int y = 0; y < tmp.t.h; y++) {
				uint8_t *p = tmp.t.px + y * tmp.t.stride;
				for (int x = 0; x < tmp.t.w; x++, p += 4)
					memcpy(p, col, 4);
			}
			plutovg_canvas_set_operator(cv, PLUTOVG_OPERATOR_DST_OUT);
			plutovg_canvas_set_rgba(cv, 0, 0, 0, 1);
			add_rrect(cv, &shape);
			plutovg_canvas_fill(cv);
		} else {
			set_argb(cv, colour, 1);
			add_rrect(cv, &shape);
			plutovg_canvas_fill(cv);
		}
		plutovg_canvas_restore(cv);
		blur(tmp.t.px, tmp.t.stride, tmp.t.w, tmp.t.h, sigma, 0, 4);
		plutovg_canvas_save(cv);
		plutovg_canvas_translate(cv, -x0, -y0);
		plutovg_canvas_set_rgba(cv, 0, 0, 0, 1);
		if (inset) {
			/* only inside the box */
			plutovg_canvas_set_operator(cv, PLUTOVG_OPERATOR_DST_OUT);
			plutovg_canvas_set_fill_rule(cv, PLUTOVG_FILL_RULE_EVEN_ODD);
			plutovg_canvas_rect(cv, x0 - 1, y0 - 1, x1 - x0 + 2, y1 - y0 + 2);
			add_rrect(cv, box);
		} else {
			/* only outside the box */
			plutovg_canvas_set_operator(cv, PLUTOVG_OPERATOR_DST_OUT);
			add_rrect(cv, box);
		}
		plutovg_canvas_fill(cv);
		plutovg_canvas_restore(cv);
	}
	composite(&tmp, t, &k);
	layer_free(&tmp);
}

static void svg(struct fbz_target *t, void *doc, const float m[6])
{
	struct fbz_layer tmp;
	nsfb_bbox_t k;
	if (doc == NULL || !clip_of(t, &k))
		return;
	memset(&tmp, 0, sizeof tmp);
	{
		/* only as much as the document covers */
		float bx0, by0, bx1, by1;
		if (paint_svg_bounds(doc, m, &bx0, &by0, &bx1, &by1)) {
			if (k.x0 < floorf(bx0)) k.x0 = (int) floorf(bx0);
			if (k.y0 < floorf(by0)) k.y0 = (int) floorf(by0);
			if (k.x1 > ceilf(bx1)) k.x1 = (int) ceilf(bx1);
			if (k.y1 > ceilf(by1)) k.y1 = (int) ceilf(by1);
		}
	}
	if (k.x0 >= k.x1 || k.y0 >= k.y1 ||
			!layer_alloc(&tmp, k.x0, k.y0, k.x1, k.y1))
		return;
	tmp.g.opacity = 1;
	{
		float mm[6] = { m[0], m[1], m[2], m[3], m[4] - k.x0, m[5] - k.y0 };
		paint_svg_render(doc, tmp.t.px, tmp.t.w, tmp.t.h, tmp.t.stride, mm);
	}
	if (red_first) {
		/* (PlutoVG's order to the framebuffer's) */
		for (int y = 0; y < tmp.t.h; y++) {
			uint8_t *p = tmp.t.px + y * tmp.t.stride;
			for (int x = 0; x < tmp.t.w; x++, p += 4) {
				uint8_t c = p[0];
				p[0] = p[2];
				p[2] = c;
			}
		}
	}
	composite(&tmp, t, &k);
	layer_free(&tmp);
}

/* (OSSys canvas, paint/canvas2d.c) a canvas element's picture */
static void canvas(struct fbz_target *t, plutovg_surface_t *picture, const float m[6], bool opaque)
{
	struct fbz_layer tmp;
	nsfb_bbox_t k;
	plutovg_matrix_t mm;
	plutovg_rect_t src, box;
	plutovg_paint_t *paint;
	if (picture == NULL || !clip_of(t, &k))
		return;
	if (opaque && m[0] == 1 && m[1] == 0 && m[2] == 0 && m[3] == 1 &&
			m[4] == floorf(m[4]) && m[5] == floorf(m[5])) {
		/* An opaque picture at its own size, on whole pixels (a
		 * video's, converted for its box): its rows are copied, with
		 * nothing to sample or blend. */
		int px = (int) m[4], py = (int) m[5];
		int w = plutovg_surface_get_width(picture), h = plutovg_surface_get_height(picture);
		int stride = plutovg_surface_get_stride(picture);
		const uint8_t *data = plutovg_surface_get_data(picture);
		if (k.x0 < px) k.x0 = px;
		if (k.y0 < py) k.y0 = py;
		if (k.x1 > px + w) k.x1 = px + w;
		if (k.y1 > py + h) k.y1 = py + h;
		if (data == NULL || k.x0 >= k.x1 || k.y0 >= k.y1)
			return;
		for (int y = k.y0; y < k.y1; y++) {
			const uint8_t *p = data + (size_t) (y - py) * stride + (size_t) (k.x0 - px) * 4;
			uint8_t *q = at(t, k.x0, y);
			int n = k.x1 - k.x0;
			if (!red_first) {
				memcpy(q, p, (size_t) n * 4);
				continue;
			}
			/* (PlutoVG's order to the framebuffer's) */
			for (int x = 0; x < n; x++) {
				uint32_t v;
				memcpy(&v, p + x * 4, 4);
				v = (v & 0xff00ff00u) | ((v >> 16) & 0xffu) | ((v & 0xffu) << 16);
				memcpy(q + x * 4, &v, 4);
			}
		}
		return;
	}
	/* only as much as the picture covers */
	plutovg_matrix_init(&mm, m[0], m[1], m[2], m[3], m[4], m[5]);
	src = (plutovg_rect_t) { 0, 0, (float) plutovg_surface_get_width(picture),
			(float) plutovg_surface_get_height(picture) };
	plutovg_matrix_map_rect(&mm, &src, &box);
	if (k.x0 < floorf(box.x)) k.x0 = (int) floorf(box.x);
	if (k.y0 < floorf(box.y)) k.y0 = (int) floorf(box.y);
	if (k.x1 > ceilf(box.x + box.w)) k.x1 = (int) ceilf(box.x + box.w);
	if (k.y1 > ceilf(box.y + box.h)) k.y1 = (int) ceilf(box.y + box.h);
	if (k.x0 >= k.x1 || k.y0 >= k.y1)
		return;
	memset(&tmp, 0, sizeof tmp);
	if (!layer_alloc(&tmp, k.x0, k.y0, k.x1, k.y1))
		return;
	tmp.g.opacity = 1;
	mm.e -= k.x0;
	mm.f -= k.y0;
	paint = plutovg_paint_create_texture(picture, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, NULL);
	if (paint != NULL) {
		plutovg_canvas_set_paint(tmp.t.canvas, paint);
		plutovg_canvas_new_path(tmp.t.canvas);
		plutovg_canvas_set_matrix(tmp.t.canvas, &mm);
		plutovg_canvas_rect(tmp.t.canvas, 0, 0, src.w, src.h);
		plutovg_canvas_fill(tmp.t.canvas);
		plutovg_paint_destroy(paint);
	}
	if (red_first) {
		for (int y = 0; y < tmp.t.h; y++) {
			uint8_t *p = tmp.t.px + y * tmp.t.stride;
			for (int x = 0; x < tmp.t.w; x++, p += 4) {
				uint8_t c = p[0];
				p[0] = p[2];
				p[2] = c;
			}
		}
	}
	composite(&tmp, t, &k);
	layer_free(&tmp);
}

nserror fbz_paint(nsfb_t *fb, const struct plot_paint_op *op)
{
	struct fbz_target *t;
	screen_from(fb);
	switch (op->kind) {
	case PLOT_PAINT_GROUP_BEGIN:
		group_begin(&op->u.group);
		return NSERROR_OK;
	case PLOT_PAINT_MASK_BEGIN:
		mask_begin();
		return NSERROR_OK;
	case PLOT_PAINT_GROUP_END:
		group_end();
		return NSERROR_OK;
	default:
		break;
	}
	if (overflow > 0)
		return NSERROR_OK;
	t = target();
	switch (op->kind) {
	case PLOT_PAINT_RRECT:
		fill_rrect(t, &op->u.rrect.r, op->u.rrect.colour);
		break;
	case PLOT_PAINT_BORDER:
		border(t, &op->u.border.outer, &op->u.border.inner,
				op->u.border.colour);
		break;
	case PLOT_PAINT_SHADOW:
		shadow(t, &op->u.shadow.box, op->u.shadow.dx, op->u.shadow.dy,
				op->u.shadow.blur, op->u.shadow.spread,
				op->u.shadow.colour, op->u.shadow.inset);
		break;
	case PLOT_PAINT_SVG:
		svg(t, op->u.svg.document, op->u.svg.m);
		break;
	case PLOT_PAINT_CANVAS:
		canvas(t, op->u.canvas.surface, op->u.canvas.m, op->u.canvas.opaque);
		break;
	default:
		break;
	}
	return NSERROR_OK;
}
