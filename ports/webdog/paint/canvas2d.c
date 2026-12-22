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
 * The canvas element's 2D context (OSSys): a surface of PlutoVG's per canvas
 * element, kept in the element's user data, and the one native function,
 * __ossys.canvas(op, id, ...), that the script side (ossys.js, "canvas") calls
 * to draw into it. The script side keeps the context's values (and its
 * save and restore for them); what drawing needs is kept here, in a PlutoVG
 * canvas and two paints, and saved and restored with it.
 *
 * What is drawn is shown by the painter (canvas2d_redraw, PLOT_PAINT_CANVAS):
 * a call that changes pixels asks, once however many there are before the
 * script yields, for the element's box to be drawn again.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <quickjs.h>
#include <plutovg.h>

#include <dom/dom.h>

#include "utils/errors.h"
#include "utils/log.h"
#include "utils/corestrings.h"
#include "netsurf/misc.h"
#include "netsurf/bitmap.h"
#include "netsurf/content.h"
#include "netsurf/plotters.h"
#include "netsurf/plot_paint.h"
#include "desktop/gui_internal.h"

#include "duktape.h"
#include "html/box.h"
#include "html/private.h"
#include "netsurf/canvas2d.h"
#include "netsurf/types.h"
#include "netsurf/image_load.h"
#include "netsurf/paint_svg.h"

/* (ossys_native.c) the element a script's object stands for, or NULL */
struct dom_node *ossys_native_node_arg(duk_context *ctx, duk_idx_t idx);

/* The most pixels a canvas has: larger ones have no context. */
#define CANVAS_MAX_PIXELS (16 * 1024 * 1024)
#define CANVAS_MAX_SIDE 32767

struct paints {
	plutovg_paint_t *fill, *stroke;
};

struct canvas2d {
	unsigned id;
	struct dom_node *node;
	int w, h;
	plutovg_surface_t *surface;
	plutovg_canvas_t *cv;
	plutovg_path_t *path;
	plutovg_paint_t *fill, *stroke;
	struct paints *stack;
	int depth, cap;
	bool scheduled;
	/* the shadow (ossys.js sends it when it changes): its colour, 0 to 1,
	 * its blur and offsets, in the canvas's pixels */
	float sh_r, sh_g, sh_b, sh_a, sh_blur, sh_x, sh_y;
};

static struct canvas2d **table;
static unsigned table_size, next_id = 1;

/* The operations of __ossys.canvas (ossys.js has the same numbers). */
enum {
	OP_ATTACH, OP_RESIZE, OP_SAVE, OP_RESTORE, OP_COLOR, OP_STYLE_COLOR,
	OP_STYLE_GRADIENT, OP_STYLE_PATTERN, OP_ALPHA, OP_COMPOSITE, OP_LINE,
	OP_DASH, OP_TRANSFORM, OP_MATRIX, OP_PATH, OP_FILL, OP_STROKE, OP_CLIP,
	OP_POINT, OP_RECT, OP_DRAWIMAGE, OP_GETIMAGE, OP_PUTIMAGE, OP_TEXT,
	OP_MEASURE, OP_DATAURL, OP_PNG, OP_SHADOW
};

/* The path commands, and how many numbers each takes. */
enum {
	PC_MOVE, PC_LINE, PC_BEZIER, PC_QUAD, PC_ARC, PC_ELLIPSE, PC_RECT,
	PC_ROUNDRECT, PC_ARCTO, PC_CLOSE, PC_NEW, PC_COUNT
};
static const int path_args[PC_COUNT] = { 2, 2, 6, 4, 6, 8, 4, 12, 5, 0, 0 };

/* --- the table of canvases ----------------------------------------------- */

static struct canvas2d *find(unsigned id)
{
	struct canvas2d *c;
	if (id == 0 || table == NULL)
		return NULL;
	c = table[id % table_size];
	return c != NULL && c->id == id ? c : NULL;
}

/* Makes room in the table: one twice the size, each canvas placed by its id
 * again, the size doubled until none are in the same place. */
static bool grow(void)
{
	unsigned want = table_size ? table_size * 2 : 64;
	for (;;) {
		struct canvas2d **t = calloc(want, sizeof *t);
		bool clash = false;
		if (t == NULL)
			return false;
		for (unsigned i = 0; i < table_size && !clash; i++) {
			struct canvas2d *o = table[i];
			if (o == NULL)
				continue;
			if (t[o->id % want] != NULL)
				clash = true;
			else
				t[o->id % want] = o;
		}
		if (!clash) {
			free(table);
			table = t;
			table_size = want;
			return true;
		}
		free(t);
		want *= 2;
	}
}

static bool enter(struct canvas2d *c)
{
	while (table_size == 0 || table[c->id % table_size] != NULL)
		if (!grow())
			return false;
	table[c->id % table_size] = c;
	return true;
}

/* --- creating and ending ---------------------------------------------------- */

static void flush(void *p);

static void clear_paints(struct canvas2d *c)
{
	for (int i = 0; i < c->depth; i++) {
		plutovg_paint_destroy(c->stack[i].fill);
		plutovg_paint_destroy(c->stack[i].stroke);
	}
	c->depth = 0;
	plutovg_paint_destroy(c->fill);
	plutovg_paint_destroy(c->stroke);
	c->fill = c->stroke = NULL;
}

static bool make_surface(struct canvas2d *c, int w, int h)
{
	plutovg_surface_t *s;
	plutovg_canvas_t *cv;
	if (w < 1 || h < 1 || w > CANVAS_MAX_SIDE || h > CANVAS_MAX_SIDE ||
			(long) w * h > CANVAS_MAX_PIXELS)
		return false;
	s = plutovg_surface_create(w, h);
	if (s == NULL)
		return false;
	cv = plutovg_canvas_create(s);
	if (cv == NULL) {
		plutovg_surface_destroy(s);
		return false;
	}
	clear_paints(c);
	if (c->cv != NULL)
		plutovg_canvas_destroy(c->cv);
	if (c->surface != NULL)
		plutovg_surface_destroy(c->surface);
	c->surface = s;
	c->cv = cv;
	c->w = w;
	c->h = h;
	c->fill = plutovg_paint_create_rgba(0, 0, 0, 1);
	c->stroke = plutovg_paint_create_rgba(0, 0, 0, 1);
	plutovg_canvas_set_line_width(cv, 1);
	plutovg_canvas_set_miter_limit(cv, 10);
	if (c->path != NULL)
		plutovg_path_reset(c->path);
	return true;
}

static void destroy(struct canvas2d *c)
{
	guit->misc->schedule(-1, flush, c);
	clear_paints(c);
	free(c->stack);
	if (c->path != NULL)
		plutovg_path_destroy(c->path);
	if (c->cv != NULL)
		plutovg_canvas_destroy(c->cv);
	if (c->surface != NULL)
		plutovg_surface_destroy(c->surface);
	if (table != NULL && table[c->id % table_size] == c)
		table[c->id % table_size] = NULL;
	free(c);
}

static void user_data(dom_node_operation operation, dom_string *key, void *data,
		struct dom_node *src, struct dom_node *dst);

static struct canvas2d *create(struct dom_node *node, int w, int h)
{
	struct canvas2d *c = calloc(1, sizeof *c);
	void *old = NULL;
	if (c == NULL)
		return NULL;
	c->id = next_id++;
	c->node = node;
	c->path = plutovg_path_create();
	if (c->path == NULL || !make_surface(c, w, h) || !enter(c)) {
		destroy(c);
		return NULL;
	}
	if (dom_node_set_user_data(node, corestring_dom___ns_key_canvas_node_data,
			c, user_data, &old) != DOM_NO_ERR) {
		destroy(c);
		return NULL;
	}
	return c;
}

/* What the element's own data (a canvas2d) is told of its node. */
static void user_data(dom_node_operation operation, dom_string *key, void *data,
		struct dom_node *src, struct dom_node *dst)
{
	struct canvas2d *c = data;
	if (!dom_string_isequal(key, corestring_dom___ns_key_canvas_node_data) ||
			c == NULL)
		return;
	switch (operation) {
	case DOM_NODE_CLONED:
		/* (cloneNode copies the bitmap) */
		if (dst != NULL) {
			struct canvas2d *n = create(dst, c->w, c->h);
			if (n != NULL)
				memcpy(plutovg_surface_get_data(n->surface),
						plutovg_surface_get_data(c->surface),
						(size_t) plutovg_surface_get_stride(c->surface) * c->h);
		}
		break;
	case DOM_NODE_DELETED:
		destroy(c);
		break;
	default:
		break;
	}
}

/* The element's canvas, if a script has made its context. */
static struct canvas2d *of_node(struct dom_node *node)
{
	struct canvas2d *c = NULL;
	if (node == NULL || dom_node_get_user_data(node,
			corestring_dom___ns_key_canvas_node_data, &c) != DOM_NO_ERR)
		return NULL;
	return c;
}

/* The element's width or height attribute, or the default. */
static int dimension(struct dom_node *node, dom_string *name, int def)
{
	dom_string *s = NULL;
	long v = def;
	if (dom_element_get_attribute(node, name, &s) == DOM_NO_ERR && s != NULL) {
		const char *p = dom_string_data(s);
		const char *end = p + dom_string_byte_length(s);
		char *ended;
		long n = strtol(p, &ended, 10);
		if (ended != p && (ended == end || strncasecmp(ended, "px", 2) == 0) && n >= 0)
			v = n;
		dom_string_unref(s);
	}
	return v > CANVAS_MAX_SIDE ? CANVAS_MAX_SIDE : (int) v;
}

/* --- showing ---------------------------------------------------------------- */

/* Draws the element's box again, once the script has yielded. */
static void flush(void *p)
{
	struct canvas2d *c = p;
	struct box *box = NULL;
	struct html_content *html = NULL;
	dom_document *doc = NULL;
	c->scheduled = false;
	if (dom_node_get_user_data(c->node, corestring_dom___ns_key_box_node_data,
			&box) != DOM_NO_ERR || box == NULL ||
			dom_node_get_owner_document(c->node, &doc) != DOM_NO_ERR ||
			doc == NULL)
		return;
	if (dom_node_get_user_data(doc, corestring_dom___ns_key_html_content_data,
			&html) == DOM_NO_ERR && html != NULL)
		html__redraw_a_box(html, box);
	dom_node_unref(doc);
}

static void changed(struct canvas2d *c)
{
	if (!c->scheduled) {
		c->scheduled = true;
		guit->misc->schedule(0, flush, c);
	}
}

bool canvas2d_redraw(const struct redraw_context *ctx, struct dom_node *node,
		int x, int y, int width, int height)
{
	struct canvas2d *c = of_node(node);
	struct plot_paint_op op;
	if (c == NULL || width <= 0 || height <= 0 || c->surface == NULL)
		return true;
	memset(&op, 0, sizeof op);
	op.kind = PLOT_PAINT_CANVAS;
	op.u.canvas.surface = c->surface;
	op.u.canvas.m[0] = (float) width / c->w;
	op.u.canvas.m[3] = (float) height / c->h;
	op.u.canvas.m[4] = (float) x;
	op.u.canvas.m[5] = (float) y;
	return ctx->plot->paint(ctx, &op) == NSERROR_OK;
}

/* --- arguments --------------------------------------------------------------- */

static double num(duk_context *ctx, int i)
{
	return duk_get_number(ctx, i);
}

/* The numbers of an array (or a typed array) argument; returns how many. */
static int numbers(duk_context *ctx, int i, double *out, int max)
{
	JSContext *qc = duk_quickjs_context(ctx);
	JSValueConst a = duk_quickjs_value(ctx, i);
	uint32_t n = 0;
	JSValue len;
	if (!JS_IsObject(a))
		return 0;
	len = JS_GetPropertyStr(qc, a, "length");
	JS_ToUint32(qc, &n, len);
	JS_FreeValue(qc, len);
	if ((int) n > max)
		n = max;
	for (uint32_t k = 0; k < n; k++) {
		JSValue v = JS_GetPropertyUint32(qc, a, k);
		double d = 0;
		JS_ToFloat64(qc, &d, v);
		JS_FreeValue(qc, v);
		out[k] = d;
	}
	return (int) n;
}

static bool finite_args(const double *a, int n)
{
	for (int i = 0; i < n; i++)
		if (!isfinite(a[i]))
			return false;
	return true;
}

/* --- paths ------------------------------------------------------------------ */

static bool path_empty(const plutovg_path_t *p)
{
	return plutovg_path_get_elements(p, NULL) == 0;
}

/* An arc of the ellipse (cx, cy, rx, ry) turned by rot, from a0 to a1: a
 * line from where the path is to its start. */
static void add_arc(plutovg_path_t *path, double cx, double cy, double rx,
		double ry, double rot, double a0, double a1, bool ccw)
{
	plutovg_path_t *unit = plutovg_path_create();
	plutovg_matrix_t m, r;
	plutovg_path_iterator_t it;
	plutovg_point_t pts[3];
	bool first = true;
	if (unit == NULL)
		return;
	plutovg_path_add_arc(unit, 0, 0, 1, (float) a0, (float) a1, ccw);
	plutovg_matrix_init_scale(&m, (float) rx, (float) ry);
	plutovg_matrix_init_rotate(&r, (float) rot);
	plutovg_matrix_multiply(&m, &m, &r);
	plutovg_matrix_translate(&m, 0, 0);
	m.e += (float) cx;
	m.f += (float) cy;
	plutovg_path_iterator_init(&it, unit);
	while (plutovg_path_iterator_has_next(&it)) {
		switch (plutovg_path_iterator_next(&it, pts)) {
		case PLUTOVG_PATH_COMMAND_MOVE_TO:
		case PLUTOVG_PATH_COMMAND_LINE_TO:
			plutovg_matrix_map_points(&m, pts, pts, 1);
			if (first && path_empty(path))
				plutovg_path_move_to(path, pts[0].x, pts[0].y);
			else
				plutovg_path_line_to(path, pts[0].x, pts[0].y);
			first = false;
			break;
		case PLUTOVG_PATH_COMMAND_CUBIC_TO:
			plutovg_matrix_map_points(&m, pts, pts, 3);
			plutovg_path_cubic_to(path, pts[0].x, pts[0].y, pts[1].x,
					pts[1].y, pts[2].x, pts[2].y);
			break;
		default:
			break;
		}
	}
	plutovg_path_destroy(unit);
}

/* arcTo: the corner at (x1, y1) towards (x2, y2), rounded by radius r. */
static void arc_to(plutovg_path_t *path, double x1, double y1, double x2,
		double y2, double r)
{
	float fx, fy;
	double x0, y0, ax, ay, bx, by, la, lb, cross, dot, ang, t, d;
	if (path_empty(path)) {
		plutovg_path_move_to(path, (float) x1, (float) y1);
		return;
	}
	plutovg_path_get_current_point(path, &fx, &fy);
	x0 = fx;
	y0 = fy;
	ax = x0 - x1; ay = y0 - y1;
	bx = x2 - x1; by = y2 - y1;
	la = hypot(ax, ay);
	lb = hypot(bx, by);
	cross = ax * by - ay * bx;
	if (la == 0 || lb == 0 || r == 0 || fabs(cross) < 1e-9 * la * lb) {
		plutovg_path_line_to(path, (float) x1, (float) y1);
		return;
	}
	dot = (ax * bx + ay * by) / (la * lb);
	ang = acos(dot < -1 ? -1 : dot > 1 ? 1 : dot);
	t = r / tan(ang / 2);
	d = t / la;
	{
		/* the tangent points, and the centre along the bisector */
		double sx = x1 + ax * d, sy = y1 + ay * d;
		double ex = x1 + bx / lb * t, ey = y1 + by / lb * t;
		double mx = (ax / la + bx / lb), my = (ay / la + by / lb);
		double ml = hypot(mx, my), h = r / sin(ang / 2);
		double cx = x1 + mx / ml * h, cy = y1 + my / ml * h;
		double a0 = atan2(sy - cy, sx - cx), a1 = atan2(ey - cy, ex - cx);
		add_arc(path, cx, cy, r, r, 0, a0, a1, cross > 0);
	}
}

static void round_rect(plutovg_path_t *p, double x, double y, double w,
		double h, const double *r)
{
	/* radii rx, ry for top left, top right, bottom right, bottom left */
	double k = 0.5522847498, s = 1, f;
	if (w < 0) { x += w; w = -w; }
	if (h < 0) { y += h; h = -h; }
	/* (radii too big for the sides are scaled down together) */
	f = (r[0] + r[2]) > 0 ? w / (r[0] + r[2]) : 1; if (f < s) s = f;
	f = (r[4] + r[6]) > 0 ? w / (r[4] + r[6]) : 1; if (f < s) s = f;
	f = (r[7] + r[1]) > 0 ? h / (r[7] + r[1]) : 1; if (f < s) s = f;
	f = (r[3] + r[5]) > 0 ? h / (r[3] + r[5]) : 1; if (f < s) s = f;
	double rx0, ry0, rx1, ry1, rx2, ry2, rx3, ry3;
	rx0 = r[0] * s; ry0 = r[1] * s; rx1 = r[2] * s; ry1 = r[3] * s;
	rx2 = r[4] * s; ry2 = r[5] * s; rx3 = r[6] * s; ry3 = r[7] * s;
	plutovg_path_move_to(p, (float) (x + rx0), (float) y);
	plutovg_path_line_to(p, (float) (x + w - rx1), (float) y);
	plutovg_path_cubic_to(p, (float) (x + w - rx1 + k * rx1), (float) y, (float) (x + w),
			(float) (y + ry1 - k * ry1), (float) (x + w), (float) (y + ry1));
	plutovg_path_line_to(p, (float) (x + w), (float) (y + h - ry2));
	plutovg_path_cubic_to(p, (float) (x + w), (float) (y + h - ry2 + k * ry2),
			(float) (x + w - rx2 + k * rx2), (float) (y + h), (float) (x + w - rx2), (float) (y + h));
	plutovg_path_line_to(p, (float) (x + rx3), (float) (y + h));
	plutovg_path_cubic_to(p, (float) (x + rx3 - k * rx3), (float) (y + h), (float) x,
			(float) (y + h - ry3 + k * ry3), (float) x, (float) (y + h - ry3));
	plutovg_path_line_to(p, (float) x, (float) (y + ry0));
	plutovg_path_cubic_to(p, (float) x, (float) (y + ry0 - k * ry0), (float) (x + rx0 - k * rx0),
			(float) y, (float) (x + rx0), (float) y);
	plutovg_path_close(p);
}

/* One command on a path. */
static void path_command(plutovg_path_t *p, int cmd, const double *a)
{
	switch (cmd) {
	case PC_MOVE:
		plutovg_path_move_to(p, (float) a[0], (float) a[1]);
		break;
	case PC_LINE:
		if (path_empty(p))
			plutovg_path_move_to(p, (float) a[0], (float) a[1]);
		else
			plutovg_path_line_to(p, (float) a[0], (float) a[1]);
		break;
	case PC_BEZIER:
		if (path_empty(p))
			plutovg_path_move_to(p, (float) a[0], (float) a[1]);
		plutovg_path_cubic_to(p, (float) a[0], (float) a[1], (float) a[2],
				(float) a[3], (float) a[4], (float) a[5]);
		break;
	case PC_QUAD:
		if (path_empty(p))
			plutovg_path_move_to(p, (float) a[0], (float) a[1]);
		plutovg_path_quad_to(p, (float) a[0], (float) a[1], (float) a[2], (float) a[3]);
		break;
	case PC_ARC:	/* x, y, r, start, end, anticlockwise */
		add_arc(p, a[0], a[1], a[2], a[2], 0, a[3], a[4], a[5] != 0);
		break;
	case PC_ELLIPSE:	/* x, y, rx, ry, rotation, start, end, anticlockwise */
		add_arc(p, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7] != 0);
		break;
	case PC_RECT:
		plutovg_path_move_to(p, (float) a[0], (float) a[1]);
		plutovg_path_line_to(p, (float) (a[0] + a[2]), (float) a[1]);
		plutovg_path_line_to(p, (float) (a[0] + a[2]), (float) (a[1] + a[3]));
		plutovg_path_line_to(p, (float) a[0], (float) (a[1] + a[3]));
		plutovg_path_close(p);
		plutovg_path_move_to(p, (float) a[0], (float) a[1]);
		break;
	case PC_ROUNDRECT:
		round_rect(p, a[0], a[1], a[2], a[3], a + 4);
		break;
	case PC_ARCTO:
		arc_to(p, a[0], a[1], a[2], a[3], a[4]);
		break;
	case PC_CLOSE:
		if (!path_empty(p))
			plutovg_path_close(p);
		break;
	case PC_NEW:
		plutovg_path_reset(p);
		break;
	}
}

/* A Path2D's commands, flat: a command's number and its numbers, on. */
static plutovg_path_t *path_from(duk_context *ctx, int i)
{
	plutovg_path_t *p;
	double *v;
	int n, k = 0;
	if (!duk_is_object(ctx, i))
		return NULL;
	n = (int) duk_get_length(ctx, i);
	v = malloc((size_t) (n > 0 ? n : 1) * sizeof *v);
	p = plutovg_path_create();
	if (v == NULL || p == NULL) {
		free(v);
		if (p != NULL)
			plutovg_path_destroy(p);
		return NULL;
	}
	n = numbers(ctx, i, v, n);
	while (k < n) {
		int cmd = (int) v[k++];
		if (cmd < 0 || cmd >= PC_COUNT || k + path_args[cmd] > n)
			break;
		if (finite_args(v + k, path_args[cmd]))
			path_command(p, cmd, v + k);
		k += path_args[cmd];
	}
	free(v);
	return p;
}

/* --- state ----------------------------------------------------------------- */

static void set_paint(struct canvas2d *c, bool stroke)
{
	plutovg_canvas_set_paint(c->cv, stroke ? c->stroke : c->fill);
}

static void set_style(struct canvas2d *c, int which, plutovg_paint_t *paint)
{
	plutovg_paint_t **slot = which ? &c->stroke : &c->fill;
	if (paint == NULL)
		return;
	plutovg_paint_destroy(*slot);
	*slot = paint;
}

static void state_save(struct canvas2d *c)
{
	if (c->depth == c->cap) {
		int cap = c->cap ? c->cap * 2 : 16;
		struct paints *s = realloc(c->stack, (size_t) cap * sizeof *s);
		if (s == NULL)
			return;
		c->stack = s;
		c->cap = cap;
	}
	c->stack[c->depth].fill = plutovg_paint_reference(c->fill);
	c->stack[c->depth].stroke = plutovg_paint_reference(c->stroke);
	c->depth++;
	plutovg_canvas_save(c->cv);
}

static void state_restore(struct canvas2d *c)
{
	if (c->depth == 0)
		return;
	c->depth--;
	plutovg_paint_destroy(c->fill);
	plutovg_paint_destroy(c->stroke);
	c->fill = c->stack[c->depth].fill;
	c->stroke = c->stack[c->depth].stroke;
	plutovg_canvas_restore(c->cv);
}

static const plutovg_operator_t operators[] = {
	PLUTOVG_OPERATOR_SRC_OVER, PLUTOVG_OPERATOR_SRC_IN, PLUTOVG_OPERATOR_SRC_OUT,
	PLUTOVG_OPERATOR_SRC_ATOP, PLUTOVG_OPERATOR_DST_OVER, PLUTOVG_OPERATOR_DST_IN,
	PLUTOVG_OPERATOR_DST_OUT, PLUTOVG_OPERATOR_DST_ATOP, PLUTOVG_OPERATOR_XOR,
	PLUTOVG_OPERATOR_SRC
};

/* --- pictures ------------------------------------------------------------------ */

/* An SVG content's picture: it is redrawn through a plotter that renders the
 * document it is given into the surface in the context. */
static nserror svg_to_surface(const struct redraw_context *ctx,
		const struct plot_paint_op *op)
{
	plutovg_surface_t *s = ctx->priv;
	if (op->kind == PLOT_PAINT_SVG)
		paint_svg_render(op->u.svg.document, plutovg_surface_get_data(s),
				plutovg_surface_get_width(s), plutovg_surface_get_height(s),
				plutovg_surface_get_stride(s), op->u.svg.m);
	return NSERROR_OK;
}

static plutovg_surface_t *content_svg(struct hlcache_handle *obj)
{
	static const struct plotter_table svg_plot = { .paint = svg_to_surface };
	int w = content_get_width(obj), h = content_get_height(obj);
	plutovg_surface_t *s;
	struct redraw_context rc = { .plot = &svg_plot };
	struct content_redraw_data data = { .width = 0, .scale = 1 };
	struct rect clip;
	if (w < 1 || h < 1 || w > 8192 || h > 8192 ||
			(s = plutovg_surface_create(w, h)) == NULL)
		return NULL;
	memset(plutovg_surface_get_data(s), 0, (size_t) plutovg_surface_get_stride(s) * h);
	rc.priv = s;
	data.width = w; data.height = h;
	clip.x0 = 0; clip.y0 = 0; clip.x1 = w; clip.y1 = h;
	if (!content_redraw(obj, &data, &clip, &rc)) {
		plutovg_surface_destroy(s);
		return NULL;
	}
	return s;
}

/* A picture from an element: a canvas's surface (shared), or an image's
 * bitmap (or an SVG drawn) made into a surface, from the image's own content
 * (an element a script loaded) or the page's. *own: the caller destroys it. */
static plutovg_surface_t *picture(struct dom_node *node, bool *own)
{
	struct canvas2d *c = of_node(node);
	struct hlcache_handle *obj;
	struct bitmap *bm;
	plutovg_surface_t *s;
	int w, h, stride;
	const uint8_t *src;
	*own = false;
	if (c != NULL)
		return c->surface;
	if (node == NULL || (obj = ossys_image_content(node)) == NULL ||
			content_get_type(obj) != CONTENT_IMAGE)
		return NULL;
	if ((bm = content_get_bitmap(obj)) == NULL) {
		if ((s = content_svg(obj)) != NULL)
			*own = true;
		return s;
	}
	w = guit->bitmap->get_width(bm);
	h = guit->bitmap->get_height(bm);
	stride = (int) guit->bitmap->get_rowstride(bm);
	src = guit->bitmap->get_buffer(bm);
	if (w < 1 || h < 1 || src == NULL || (s = plutovg_surface_create(w, h)) == NULL)
		return NULL;
	/* (the bitmap's red, green, blue, alpha, not premultiplied, to
	 * PlutoVG's blue, green, red, alpha, premultiplied) */
	for (int y = 0; y < h; y++) {
		const uint8_t *p = src + (size_t) y * stride;
		uint8_t *q = plutovg_surface_get_data(s) + (size_t) y * plutovg_surface_get_stride(s);
		for (int x = 0; x < w; x++, p += 4, q += 4) {
			unsigned a = p[3];
			q[0] = (p[2] * a + 127) / 255;
			q[1] = (p[1] * a + 127) / 255;
			q[2] = (p[0] * a + 127) / 255;
			q[3] = a;
		}
	}
	*own = true;
	return s;
}

/* A copy of a surface (a canvas drawn onto itself, or kept as a pattern). */
static plutovg_surface_t *copy_of(plutovg_surface_t *s)
{
	plutovg_surface_t *n = plutovg_surface_create(plutovg_surface_get_width(s),
			plutovg_surface_get_height(s));
	if (n != NULL)
		memcpy(plutovg_surface_get_data(n), plutovg_surface_get_data(s),
				(size_t) plutovg_surface_get_stride(s) * plutovg_surface_get_height(s));
	return n;
}

static void draw_image(struct canvas2d *c, duk_context *ctx)
{
	/* (id, src, n, then the numbers of the 3, 5 or 9 argument forms) */
	struct dom_node *node = ossys_native_node_arg(ctx, 3);
	int n = duk_get_int(ctx, 4);
	double v[8];
	bool own;
	plutovg_surface_t *s, *copy = NULL;
	double sx, sy, sw, sh, dx, dy, dw, dh;
	plutovg_matrix_t m;
	plutovg_paint_t *paint;
	if (duk_is_number(ctx, 3)) {
		struct canvas2d *o = find((unsigned) duk_get_int(ctx, 3));
		s = o != NULL ? o->surface : NULL;
		own = false;
	} else {
		s = picture(node, &own);
	}
	if (s == NULL)
		return;
	for (int i = 0; i < 8; i++)
		v[i] = num(ctx, 5 + i);
	if (!finite_args(v, n == 3 ? 2 : n == 5 ? 4 : 8)) {
		if (own) plutovg_surface_destroy(s);
		return;
	}
	sx = 0; sy = 0;
	sw = plutovg_surface_get_width(s);
	sh = plutovg_surface_get_height(s);
	if (n == 3) {
		dx = v[0]; dy = v[1]; dw = sw; dh = sh;
	} else if (n == 5) {
		dx = v[0]; dy = v[1]; dw = v[2]; dh = v[3];
	} else {
		sx = v[0]; sy = v[1]; sw = v[2]; sh = v[3];
		dx = v[4]; dy = v[5]; dw = v[6]; dh = v[7];
	}
	if (sw < 0) { sx += sw; sw = -sw; dx += dw; dw = -dw; }
	if (sh < 0) { sy += sh; sh = -sh; dy += dh; dh = -dh; }
	if (sw == 0 || sh == 0 || dw == 0 || dh == 0) {
		if (own) plutovg_surface_destroy(s);
		return;
	}
	if (s == c->surface) {
		copy = copy_of(s);
		if (copy == NULL)
			return;
		s = copy;
		own = false;
	}
	/* the picture's pixel (sx, sy) to (dx, dy), its sw by sh to dw by dh */
	plutovg_matrix_init(&m, (float) (dw / sw), 0, 0, (float) (dh / sh),
			(float) (dx - sx * dw / sw), (float) (dy - sy * dh / sh));
	paint = plutovg_paint_create_texture(s, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &m);
	if (paint != NULL) {
		float rx = (float) (dw < 0 ? dx + dw : dx), ry = (float) (dh < 0 ? dy + dh : dy);
		plutovg_canvas_save(c->cv);
		plutovg_canvas_set_paint(c->cv, paint);
		/* (a flipped destination's own area; the source cut to its rectangle) */
		plutovg_canvas_new_path(c->cv);
		plutovg_canvas_rect(c->cv, rx, ry, (float) fabs(dw), (float) fabs(dh));
		if (sx != 0 || sy != 0 || sw != plutovg_surface_get_width(s) ||
				sh != plutovg_surface_get_height(s))
			plutovg_canvas_clip_preserve(c->cv);
		plutovg_canvas_fill(c->cv);
		plutovg_canvas_restore(c->cv);
		plutovg_paint_destroy(paint);
		changed(c);
	}
	if (own)
		plutovg_surface_destroy(s);
	if (copy != NULL)
		plutovg_surface_destroy(copy);
}

/* --- pixels ---------------------------------------------------------------- */

static uint8_t unpremultiplied(unsigned v, unsigned a)
{
	unsigned r = a == 255 ? v : (v * 255 + a / 2) / a;
	return r > 255 ? 255 : (uint8_t) r;
}

static void get_image(struct canvas2d *c, duk_context *ctx)
{
	JSContext *qc = duk_quickjs_context(ctx);
	int x = duk_get_int(ctx, 2), y = duk_get_int(ctx, 3);
	int w = duk_get_int(ctx, 4), h = duk_get_int(ctx, 5);
	JSValue buf;
	uint8_t *out;
	size_t size;
	if (w < 1 || h < 1 || (long) w * h > CANVAS_MAX_PIXELS) {
		duk_push_null(ctx);
		return;
	}
	size = (size_t) w * h * 4;
	out = calloc(1, size);
	if (out == NULL) {
		duk_push_null(ctx);
		return;
	}
	for (int j = 0; j < h; j++) {
		int sy = y + j;
		const uint8_t *row;
		if (sy < 0 || sy >= c->h)
			continue;
		row = plutovg_surface_get_data(c->surface) + (size_t) sy * plutovg_surface_get_stride(c->surface);
		for (int i = 0; i < w; i++) {
			int sx = x + i;
			const uint8_t *p;
			uint8_t *q = out + ((size_t) j * w + i) * 4;
			unsigned a;
			if (sx < 0 || sx >= c->w)
				continue;
			p = row + (size_t) sx * 4;
			a = p[3];
			if (a == 0)
				continue;
			q[0] = unpremultiplied(p[2], a);
			q[1] = unpremultiplied(p[1], a);
			q[2] = unpremultiplied(p[0], a);
			q[3] = (uint8_t) a;
		}
	}
	buf = JS_NewArrayBufferCopy(qc, out, size);
	free(out);
	duk_quickjs_push(ctx, buf);
}

static void put_image(struct canvas2d *c, duk_context *ctx)
{
	/* (id, buffer, image width, height, dx, dy, dirty x, y, width, height) */
	JSContext *qc = duk_quickjs_context(ctx);
	size_t len = 0;
	uint8_t *src = JS_GetArrayBuffer(qc, &len, duk_quickjs_value(ctx, 2));
	int iw = duk_get_int(ctx, 3), ih = duk_get_int(ctx, 4);
	int dx = duk_get_int(ctx, 5), dy = duk_get_int(ctx, 6);
	int sx = duk_get_int(ctx, 7), sy = duk_get_int(ctx, 8);
	int sw = duk_get_int(ctx, 9), sh = duk_get_int(ctx, 10);
	if (src == NULL) {
		JS_FreeValue(qc, JS_GetException(qc));
		return;
	}
	if (iw < 1 || ih < 1 || len < (size_t) iw * ih * 4)
		return;
	if (sx < 0) { sw += sx; sx = 0; }
	if (sy < 0) { sh += sy; sy = 0; }
	if (sx + sw > iw) sw = iw - sx;
	if (sy + sh > ih) sh = ih - sy;
	for (int j = 0; j < sh; j++) {
		int ty = dy + sy + j;
		uint8_t *row;
		if (ty < 0 || ty >= c->h)
			continue;
		row = plutovg_surface_get_data(c->surface) + (size_t) ty * plutovg_surface_get_stride(c->surface);
		for (int i = 0; i < sw; i++) {
			int tx = dx + sx + i;
			const uint8_t *p = src + ((size_t) (sy + j) * iw + sx + i) * 4;
			uint8_t *q;
			unsigned a = p[3];
			if (tx < 0 || tx >= c->w)
				continue;
			q = row + (size_t) tx * 4;
			q[0] = (p[2] * a + 127) / 255;
			q[1] = (p[1] * a + 127) / 255;
			q[2] = (p[0] * a + 127) / 255;
			q[3] = a;
		}
	}
	changed(c);
}

struct sink {
	uint8_t *data;
	size_t size, cap;
	bool failed;
};

static void sink_write(void *closure, void *data, int size)
{
	struct sink *s = closure;
	if (s->failed || size <= 0)
		return;
	if (s->size + size > s->cap) {
		size_t cap = s->cap ? s->cap * 2 : 4096;
		uint8_t *d;
		while (cap < s->size + size)
			cap *= 2;
		d = realloc(s->data, cap);
		if (d == NULL) {
			s->failed = true;
			return;
		}
		s->data = d;
		s->cap = cap;
	}
	memcpy(s->data + s->size, data, size);
	s->size += size;
}

/* The canvas as a PNG, or as a JPEG (quality 1 to 100 if jpeg is). */
static bool encode(struct canvas2d *c, bool jpeg, int quality, struct sink *out)
{
	memset(out, 0, sizeof *out);
	if (jpeg) {
		/* (JPEG has no alpha: what is transparent is black, as browsers
		 * have it, which premultiplied colour already is) */
		plutovg_surface_t *flat = copy_of(c->surface);
		bool ok;
		uint8_t *p;
		if (flat == NULL)
			return false;
		p = plutovg_surface_get_data(flat);
		for (size_t k = 0; k < (size_t) c->w * c->h; k++)
			p[k * 4 + 3] = 255;
		ok = plutovg_surface_write_to_jpg_stream(flat, sink_write, out, quality);
		plutovg_surface_destroy(flat);
		return ok && !out->failed;
	}
	return plutovg_surface_write_to_png_stream(c->surface, sink_write, out) && !out->failed;
}

static void base64(const uint8_t *in, size_t n, char *out)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i = 0;
	for (; i + 2 < n; i += 3) {
		*out++ = t[in[i] >> 2];
		*out++ = t[((in[i] & 3) << 4) | (in[i + 1] >> 4)];
		*out++ = t[((in[i + 1] & 15) << 2) | (in[i + 2] >> 6)];
		*out++ = t[in[i + 2] & 63];
	}
	if (i < n) {
		*out++ = t[in[i] >> 2];
		if (i + 1 < n) {
			*out++ = t[((in[i] & 3) << 4) | (in[i + 1] >> 4)];
			*out++ = t[(in[i + 1] & 15) << 2];
		} else {
			*out++ = t[(in[i] & 3) << 4];
			*out++ = '=';
		}
		*out++ = '=';
	}
	*out = 0;
}

/* --- text ------------------------------------------------------------------ */

static void font_of(duk_context *ctx, int i, struct canvas_font *f)
{
	f->px = (float) num(ctx, i);
	f->weight = duk_get_int(ctx, i + 1);
	f->italic = duk_get_int(ctx, i + 2) != 0;
	f->family = (enum canvas_family) duk_get_int(ctx, i + 3);
	if (!(f->px > 0.5f))
		f->px = 0.5f;
	if (f->px > 1000)
		f->px = 1000;
}

/* strokeText's outline: a text's coverage made the band of points within
 * r of its glyphs' edges (the stroke of their outlines with round joins),
 * by the distances of the pixels to the nearest inside and outside ones
 * (Felzenszwalb and Huttenlocher's transform), smoothed over a pixel. */
static void edt_1d(const float *f, int n, float *d, int *v, float *z)
{
	int k = 0;
	v[0] = 0;
	z[0] = -INFINITY;
	z[1] = INFINITY;
	for (int q = 1; q < n; q++) {
		float sq = ((f[q] + (float) q * q) - (f[v[k]] + (float) v[k] * v[k])) /
				(2.0f * q - 2.0f * v[k]);
		while (sq <= z[k]) {
			k--;
			sq = ((f[q] + (float) q * q) - (f[v[k]] + (float) v[k] * v[k])) /
					(2.0f * q - 2.0f * v[k]);
		}
		k++;
		v[k] = q;
		z[k] = sq;
		z[k + 1] = INFINITY;
	}
	k = 0;
	for (int q = 0; q < n; q++) {
		while (z[k + 1] < q)
			k++;
		d[q] = ((float) q - v[k]) * ((float) q - v[k]) + f[v[k]];
	}
}

/* The squared distance of each pixel to the nearest pixel with (inside) or
 * without (!inside) the glyphs' coverage. */
static bool edt(const uint8_t *mask, int w, int h, bool inside, float *out)
{
	int n = w > h ? w : h;
	float *f = malloc(sizeof *f * n), *d = malloc(sizeof *d * n);
	float *z = malloc(sizeof *z * (n + 1));
	int *v = malloc(sizeof *v * n);
	bool ok = f != NULL && d != NULL && z != NULL && v != NULL;
	const float big = 1e10f;
	if (ok) {
		for (int i = 0; i < w * h; i++)
			out[i] = ((mask[i] >= 128) == inside) ? 0 : big;
		for (int x = 0; x < w; x++) {
			for (int y = 0; y < h; y++)
				f[y] = out[y * w + x];
			edt_1d(f, h, d, v, z);
			for (int y = 0; y < h; y++)
				out[y * w + x] = d[y];
		}
		for (int y = 0; y < h; y++) {
			edt_1d(out + y * w, w, d, v, z);
			memcpy(out + y * w, d, sizeof *d * w);
		}
	}
	free(f); free(d); free(z); free(v);
	return ok;
}

static bool outline_of(uint8_t *mask, int w, int h, float r)
{
	float *din = malloc(sizeof *din * w * h), *dout = malloc(sizeof *dout * w * h);
	bool ok = din != NULL && dout != NULL && edt(mask, w, h, true, din) &&
			edt(mask, w, h, false, dout);
	if (ok)
		for (int i = 0; i < w * h; i++) {
			float e = mask[i] >= 128 ? sqrtf(dout[i]) - 0.5f :
					sqrtf(din[i]) - 0.5f;
			float k = r + 0.5f - e;
			mask[i] = k <= 0 ? 0 : k >= 1 ? 255 : (uint8_t) (k * 255 + 0.5f);
		}
	free(din);
	free(dout);
	return ok;
}

static void draw_text(struct canvas2d *c, duk_context *ctx)
{
	/* (id, text, x, y, size, weight, italic, family, align, baseline,
	 * maximum width): align 0 left, 1 centre, 2 right; baseline as the
	 * script side gives it, 0 alphabetic, 1 top, 2 hanging, 3 middle,
	 * 4 ideographic, 5 bottom */
	duk_size_t len = 0;
	const char *text = duk_get_lstring(ctx, 3, &len);
	double x = num(ctx, 4), y = num(ctx, 5), maxw = num(ctx, 12);
	bool stroke = duk_get_int(ctx, 2) != 0;
	float lw = stroke ? plutovg_canvas_get_line_width(c->cv) : 0;
	int align = duk_get_int(ctx, 10), baseline = duk_get_int(ctx, 11);
	struct canvas_font f;
	plutovg_matrix_t m;
	float asc, desc, width, scale;
	double det, sx = 1;
	int pad = 2, mw, mh, bl;
	uint8_t *mask;
	plutovg_surface_t *t;
	plutovg_canvas_t *tc;
	plutovg_paint_t *paint;
	if (text == NULL || len == 0 || !isfinite(x) || !isfinite(y))
		return;
	font_of(ctx, 6, &f);
	canvas_text_metrics(&f, &asc, &desc);
	width = canvas_text_width(&f, text, len);
	if (isfinite(maxw) && maxw >= 0 && width > maxw) {
		if (maxw == 0)
			return;
		sx = maxw / width;
		width = (float) maxw;
	}
	plutovg_canvas_get_matrix(c->cv, &m);
	det = fabs((double) m.a * m.d - (double) m.b * m.c);
	scale = (float) sqrt(det);
	if (!(scale > 0.01f))
		return;
	if (f.px * scale > 600)
		scale = 600 / f.px;
	/* the origin: where the pen starts, and its baseline */
	if (align == 1) x -= width / 2;
	else if (align == 2) x -= width;
	switch (baseline) {
	case 1: y += asc; break;
	case 2: y += asc * 0.8; break;
	case 3: y += (asc - desc) / 2; break;
	case 4: case 5: y -= desc; break;
	default: break;
	}
	if (m.b == 0 && m.c == 0 && sx == 1) {
		/* (no turn: the text on whole pixels, as crisp as the page's) */
		x = (floor(x * m.a + m.e + 0.5) - m.e) / m.a;
		y = (floor(y * m.d + m.f + 0.5) - m.f) / m.d;
	}
	{
		struct canvas_font big = f;
		float spx = f.px * scale;
		big.px = spx;
		if (stroke)
			pad += (int) ceilf(lw * scale / 2) + 1;
		mw = (int) ceilf(canvas_text_width(&big, text, len)) + 2 * pad + 2;
		bl = pad + (int) ceilf(spx * 1.2f);
		mh = bl + (int) ceilf(spx * 0.5f) + pad;
		if (mw < 1 || mh < 1 || (long) mw * mh > 8 * 1024 * 1024)
			return;
		mask = calloc((size_t) mw * mh, 1);
		if (mask == NULL)
			return;
		canvas_text_draw(&big, text, len, mask, mw, mh, (float) pad, (float) bl);
		if (stroke && !outline_of(mask, mw, mh, lw * scale / 2)) {
			free(mask);
			return;
		}
		/* the picture of the text, in the pixels of its own scale:
		 * pixel (i, j) is the point (x + (i - pad) / scale,
		 * y + (j - bl) / scale), the paint's colours in it */
		t = plutovg_surface_create(mw, mh);
		tc = t != NULL ? plutovg_canvas_create(t) : NULL;
		if (tc == NULL) {
			free(mask);
			if (t != NULL)
				plutovg_surface_destroy(t);
			return;
		}
		plutovg_canvas_set_paint(tc, stroke ? c->stroke : c->fill);
		plutovg_canvas_translate(tc, pad - (float) (x * scale), bl - (float) (y * scale));
		plutovg_canvas_scale(tc, scale, scale);
		plutovg_canvas_paint(tc);
		plutovg_canvas_destroy(tc);
		{
			uint8_t *p = plutovg_surface_get_data(t);
			int stride = plutovg_surface_get_stride(t);
			for (int j = 0; j < mh; j++)
				for (int i = 0; i < mw; i++) {
					uint8_t *q = p + (size_t) j * stride + (size_t) i * 4;
					unsigned k = mask[(size_t) j * mw + i];
					if (k == 255)
						continue;
					q[0] = (q[0] * k + 127) / 255;
					q[1] = (q[1] * k + 127) / 255;
					q[2] = (q[2] * k + 127) / 255;
					q[3] = (q[3] * k + 127) / 255;
				}
		}
		free(mask);
	}
	{
		/* the picture back through the matrix: its pixels to the points */
		plutovg_matrix_t tm;
		plutovg_matrix_init(&tm, (float) (sx / scale), 0, 0, 1.0f / scale,
				(float) (x - pad * sx / scale), (float) (y - bl / scale));
		paint = plutovg_paint_create_texture(t, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &tm);
		if (paint != NULL) {
			plutovg_canvas_save(c->cv);
			plutovg_canvas_set_paint(c->cv, paint);
			plutovg_canvas_new_path(c->cv);
			plutovg_canvas_rect(c->cv, (float) (x - pad * sx / scale),
					(float) (y - bl / scale), (float) (mw * sx / scale),
					(float) (mh / scale));
			plutovg_canvas_fill(c->cv);
			plutovg_canvas_restore(c->cv);
			plutovg_paint_destroy(paint);
			changed(c);
		}
	}
	plutovg_surface_destroy(t);
}

/* --- shadows ------------------------------------------------------------------ */

/* Whether what is drawn casts a shadow: a colour that shows, and a blur or
 * an offset. */
static bool shadow_on(const struct canvas2d *c)
{
	return c->sh_a > 0 && (c->sh_blur > 0 || c->sh_x != 0 || c->sh_y != 0);
}

/* The shadow's pass: what is drawn next goes onto a clear surface of the
 * canvas's size, with the canvas's matrix and lines but no clip, opacity
 * or compositing (shadow_end puts those on the shadow); the canvas the
 * drawing was for is given back. NULL if there is no room. */
static plutovg_canvas_t *shadow_begin(struct canvas2d *c)
{
	plutovg_surface_t *t = plutovg_surface_create(c->w, c->h);
	plutovg_canvas_t *tc = t != NULL ? plutovg_canvas_create(t) : NULL, *was = c->cv;
	plutovg_matrix_t m;
	const float *dash = NULL;
	int nd;
	if (t != NULL)
		plutovg_surface_destroy(t);
	if (tc == NULL)
		return NULL;
	plutovg_canvas_get_matrix(was, &m);
	plutovg_canvas_set_matrix(tc, &m);
	plutovg_canvas_set_line_width(tc, plutovg_canvas_get_line_width(was));
	plutovg_canvas_set_line_cap(tc, plutovg_canvas_get_line_cap(was));
	plutovg_canvas_set_line_join(tc, plutovg_canvas_get_line_join(was));
	plutovg_canvas_set_miter_limit(tc, plutovg_canvas_get_miter_limit(was));
	nd = plutovg_canvas_get_dash_array(was, &dash);
	plutovg_canvas_set_dash(tc, plutovg_canvas_get_dash_offset(was), dash, nd);
	plutovg_canvas_set_fill_rule(tc, plutovg_canvas_get_fill_rule(was));
	c->cv = tc;
	return was;
}

/* One pass of a box blur of a row or column of n values, s apart, radius r. */
static void box_pass(float *p, int n, int s, int r, float *tmp)
{
	float acc = 0, inv = 1.0f / (2 * r + 1);
	for (int i = 0; i < n; i++)
		tmp[i] = p[i * s];
	for (int i = -r; i <= r; i++)
		acc += i >= 0 && i < n ? tmp[i] : 0;
	for (int i = 0; i < n; i++) {
		p[i * s] = acc * inv;
		acc += (i + r + 1 < n ? tmp[i + r + 1] : 0) - (i - r >= 0 ? tmp[i - r] : 0);
	}
}

/* The end of the shadow's pass: the coverage drawn, blurred as a Gaussian
 * of deviation blur / 2 (three box blurs), in the shadow's colour, drawn
 * onto the canvas at its offset (not moved by the matrix) under the
 * canvas's clip, opacity and compositing. */
static void shadow_end(struct canvas2d *c, plutovg_canvas_t *was)
{
	plutovg_canvas_t *tc = c->cv;
	plutovg_surface_t *t = plutovg_canvas_get_surface(tc);
	uint8_t *px = plutovg_surface_get_data(t);
	int stride = plutovg_surface_get_stride(t), w = c->w, h = c->h;
	int x0 = w, y0 = h, x1 = -1, y1 = -1, bw, bh, r[3] = { 0, 0, 0 };
	float sigma = c->sh_blur / 2, *a = NULL, *tmp = NULL;
	c->cv = was;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			if (px[(size_t) y * stride + (size_t) x * 4 + 3] != 0) {
				if (x < x0) x0 = x;
				if (x > x1) x1 = x;
				if (y < y0) y0 = y;
				if (y > y1) y1 = y;
			}
	if (x1 < 0)
		goto done;
	if (sigma > 0) {
		/* (the boxes whose three passes come nearest the Gaussian) */
		float ideal = sqrtf(12 * sigma * sigma / 3 + 1);
		int wl = (int) floorf(ideal), m;
		if (wl % 2 == 0) wl--;
		m = (int) roundf((12 * sigma * sigma - 3.0f * wl * wl - 12.0f * wl - 9) / (-4.0f * wl - 4));
		for (int i = 0; i < 3; i++)
			r[i] = ((i < m ? wl : wl + 2) - 1) / 2;
	}
	{
		int grow = r[0] + r[1] + r[2];
		x0 -= grow; y0 -= grow; x1 += grow; y1 += grow;
	}
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 >= w) x1 = w - 1;
	if (y1 >= h) y1 = h - 1;
	bw = x1 - x0 + 1;
	bh = y1 - y0 + 1;
	a = malloc(sizeof *a * bw * bh);
	tmp = malloc(sizeof *tmp * (bw > bh ? bw : bh));
	if (a == NULL || tmp == NULL)
		goto done;
	for (int y = 0; y < bh; y++)
		for (int x = 0; x < bw; x++)
			a[y * bw + x] = px[(size_t) (y + y0) * stride + (size_t) (x + x0) * 4 + 3];
	for (int i = 0; i < 3; i++)
		if (r[i] > 0) {
			for (int y = 0; y < bh; y++)
				box_pass(a + y * bw, bw, 1, r[i], tmp);
			for (int x = 0; x < bw; x++)
				box_pass(a + x, bh, bw, r[i], tmp);
		}
	memset(px, 0, (size_t) stride * h);
	for (int y = 0; y < bh; y++)
		for (int x = 0; x < bw; x++) {
			float k = a[y * bw + x] / 255 * c->sh_a;
			uint32_t al = (uint32_t) (k * 255 + 0.5f);
			uint32_t *q = (uint32_t *) (px + (size_t) (y + y0) * stride + (size_t) (x + x0) * 4);
			if (al == 0)
				continue;
			*q = (al << 24) | ((uint32_t) (c->sh_r * k * 255 + 0.5f) << 16) |
					((uint32_t) (c->sh_g * k * 255 + 0.5f) << 8) |
					(uint32_t) (c->sh_b * k * 255 + 0.5f);
		}
	{
		plutovg_matrix_t id, tm;
		plutovg_paint_t *paint;
		plutovg_matrix_init_identity(&id);
		plutovg_matrix_init_translate(&tm, c->sh_x, c->sh_y);
		paint = plutovg_paint_create_texture(t, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &tm);
		if (paint != NULL) {
			plutovg_canvas_save(c->cv);
			plutovg_canvas_set_matrix(c->cv, &id);
			plutovg_canvas_set_paint(c->cv, paint);
			plutovg_canvas_set_fill_rule(c->cv, PLUTOVG_FILL_RULE_NON_ZERO);
			plutovg_canvas_fill_rect(c->cv, x0 + c->sh_x, y0 + c->sh_y, (float) bw, (float) bh);
			plutovg_canvas_restore(c->cv);
			plutovg_paint_destroy(paint);
			changed(c);
		}
	}
done:
	free(a);
	free(tmp);
	plutovg_canvas_destroy(tc);
}

/* --- gradients and patterns ------------------------------------------------- */

static plutovg_paint_t *gradient(duk_context *ctx)
{
	/* (kind 0 linear, 1 radial; its numbers; the stops as offset, red,
	 * green, blue (0 to 255), alpha (0 to 1)) */
	int kind = duk_get_int(ctx, 3);
	double g[6], st[5 * 64];
	int ng = numbers(ctx, 4, g, 6), ns = numbers(ctx, 5, st, 5 * 64) / 5;
	plutovg_gradient_stop_t stops[64];
	if (!finite_args(g, ng) || (kind == 0 ? ng < 4 : ng < 6))
		return NULL;
	if (ns == 0)
		return plutovg_paint_create_rgba(0, 0, 0, 0);
	for (int i = 0; i < ns; i++) {
		stops[i].offset = (float) st[i * 5];
		stops[i].color.r = (float) (st[i * 5 + 1] / 255);
		stops[i].color.g = (float) (st[i * 5 + 2] / 255);
		stops[i].color.b = (float) (st[i * 5 + 3] / 255);
		stops[i].color.a = (float) st[i * 5 + 4];
	}
	if (kind == 0)
		return plutovg_paint_create_linear_gradient((float) g[0], (float) g[1],
				(float) g[2], (float) g[3], PLUTOVG_SPREAD_METHOD_PAD, stops, ns, NULL);
	/* (the end circle is the paint's, the start circle its focus) */
	return plutovg_paint_create_radial_gradient((float) g[3], (float) g[4], (float) g[5],
			(float) g[0], (float) g[1], (float) g[2], PLUTOVG_SPREAD_METHOD_PAD, stops, ns, NULL);
}

/* --- the call ---------------------------------------------------------------- */

/* What fill, stroke, the rectangles, drawImage and the text draw, onto
 * c->cv (the canvas, or the shadow's pass). */
static void draw_op(struct canvas2d *c, duk_context *ctx, int op)
{
	double a[16];
	switch (op) {
	case OP_FILL:
	case OP_STROKE: {
		/* (id, rule, a Path2D's commands or none) */
		plutovg_path_t *own = path_from(ctx, 3), *p = own != NULL ? own : c->path;
		set_paint(c, op == OP_STROKE);
		plutovg_canvas_set_fill_rule(c->cv, duk_get_int(ctx, 2) ?
				PLUTOVG_FILL_RULE_EVEN_ODD : PLUTOVG_FILL_RULE_NON_ZERO);
		if (op == OP_FILL) {
			plutovg_canvas_fill_path(c->cv, p);
			changed(c);
		} else {
			plutovg_canvas_stroke_path(c->cv, p);
			changed(c);
		}
		if (own != NULL)
			plutovg_path_destroy(own);
		break;
	}
	case OP_RECT: {
		/* (id, 0 fill, 1 stroke or 2 clear, x, y, width, height) */
		int mode = duk_get_int(ctx, 2);
		float x, y, w, h;
		for (int i = 0; i < 4; i++)
			a[i] = num(ctx, 3 + i);
		if (!finite_args(a, 4))
			break;
		x = (float) a[0]; y = (float) a[1]; w = (float) a[2]; h = (float) a[3];
		if (mode != 1 && (w == 0 || h == 0))
			break;
		if (w < 0) { x += w; w = -w; }
		if (h < 0) { y += h; h = -h; }
		if (mode == 2) {
			plutovg_canvas_save(c->cv);
			plutovg_canvas_set_operator(c->cv, PLUTOVG_OPERATOR_CLEAR);
			plutovg_canvas_set_opacity(c->cv, 1);
			plutovg_canvas_fill_rect(c->cv, x, y, w, h);
			plutovg_canvas_restore(c->cv);
		} else {
			set_paint(c, mode == 1);
			plutovg_canvas_set_fill_rule(c->cv, PLUTOVG_FILL_RULE_NON_ZERO);
			if (mode == 1)
				plutovg_canvas_stroke_rect(c->cv, x, y, w, h);
			else
				plutovg_canvas_fill_rect(c->cv, x, y, w, h);
		}
		changed(c);
		break;
	}
	case OP_DRAWIMAGE:
		draw_image(c, ctx);
		break;
	case OP_TEXT:
		draw_text(c, ctx);
		break;
	default:
		break;
	}
}

duk_ret_t canvas2d_native(duk_context *ctx);

duk_ret_t canvas2d_native(duk_context *ctx)
{
	int op = duk_get_int(ctx, 0);
	struct canvas2d *c;
	double a[16];

	if (op == OP_ATTACH) {
		struct dom_node *node = ossys_native_node_arg(ctx, 1);
		if (node == NULL) {
			duk_push_number(ctx, -1);
			return 1;
		}
		c = of_node(node);
		if (c == NULL)
			c = create(node, dimension(node, corestring_dom_width, 300),
					dimension(node, corestring_dom_height, 150));
		duk_push_number(ctx, c != NULL ? c->id : -1);
		return 1;
	}
	if (op == OP_COLOR) {
		plutovg_color_t col;
		duk_size_t len = 0;
		const char *s = duk_get_lstring(ctx, 1, &len);
		int used;
		if (s == NULL || (used = plutovg_color_parse(&col, s, (int) len)) <= 0 ||
				(duk_size_t) used < len) {
			duk_push_null(ctx);
			return 1;
		}
		duk_push_array(ctx);
		duk_push_number(ctx, floor(col.r * 255 + 0.5)); duk_put_prop_index(ctx, -2, 0);
		duk_push_number(ctx, floor(col.g * 255 + 0.5)); duk_put_prop_index(ctx, -2, 1);
		duk_push_number(ctx, floor(col.b * 255 + 0.5)); duk_put_prop_index(ctx, -2, 2);
		duk_push_number(ctx, col.a); duk_put_prop_index(ctx, -2, 3);
		return 1;
	}
	if (op == OP_MEASURE) {
		duk_size_t len = 0;
		const char *s = duk_get_lstring(ctx, 1, &len);
		struct canvas_font f;
		float asc, desc;
		font_of(ctx, 2, &f);
		canvas_text_metrics(&f, &asc, &desc);
		duk_push_array(ctx);
		duk_push_number(ctx, s != NULL ? canvas_text_width(&f, s, len) : 0);
		duk_put_prop_index(ctx, -2, 0);
		duk_push_number(ctx, asc); duk_put_prop_index(ctx, -2, 1);
		duk_push_number(ctx, desc); duk_put_prop_index(ctx, -2, 2);
		return 1;
	}

	c = find((unsigned) duk_get_number(ctx, 1));
	if (c == NULL) {
		if (op == OP_DATAURL || op == OP_GETIMAGE || op == OP_PNG || op == OP_MATRIX ||
				op == OP_POINT || op == OP_STYLE_PATTERN) {
			duk_push_null(ctx);
			return 1;
		}
		return 0;
	}
	switch (op) {
	case OP_RESIZE: {
		int w = duk_get_int(ctx, 2), h = duk_get_int(ctx, 3);
		/* (a canvas too big, or none, is one pixel: empty) */
		if (!make_surface(c, w, h))
			make_surface(c, 1, 1);
		changed(c);
		break;
	}
	case OP_SAVE:
		state_save(c);
		break;
	case OP_RESTORE:
		state_restore(c);
		break;
	case OP_STYLE_COLOR: {
		/* (id, which, red, green, blue, alpha) */
		for (int i = 0; i < 4; i++)
			a[i] = num(ctx, 3 + i);
		set_style(c, duk_get_int(ctx, 2), plutovg_paint_create_rgba((float) (a[0] / 255),
				(float) (a[1] / 255), (float) (a[2] / 255), (float) a[3]));
		break;
	}
	case OP_STYLE_GRADIENT:
		/* (id, which, kind, numbers, stops) */
		set_style(c, duk_get_int(ctx, 2), gradient(ctx));
		break;
	case OP_STYLE_PATTERN: {
		/* (id, which, element or canvas, repeat) */
		struct dom_node *node = ossys_native_node_arg(ctx, 3);
		bool own, ok = false;
		plutovg_surface_t *s = NULL;
		if (duk_is_number(ctx, 3)) {
			struct canvas2d *o = find((unsigned) duk_get_int(ctx, 3));
			if (o != NULL) {
				s = copy_of(o->surface);
				own = true;
			}
		} else {
			s = picture(node, &own);
			if (s != NULL && !own) {
				s = copy_of(s);
				own = true;
			}
		}
		if (s != NULL) {
			plutovg_paint_t *p = plutovg_paint_create_texture(s,
					duk_get_int(ctx, 4) ? PLUTOVG_TEXTURE_TYPE_TILED :
					PLUTOVG_TEXTURE_TYPE_PLAIN, 1, NULL);
			if (p != NULL) {
				set_style(c, duk_get_int(ctx, 2), p);
				ok = true;
			}
			if (own)
				plutovg_surface_destroy(s);
		}
		duk_push_boolean(ctx, ok);
		return 1;
	}
	case OP_ALPHA:
		plutovg_canvas_set_opacity(c->cv, (float) num(ctx, 2));
		break;
	case OP_COMPOSITE: {
		int n = duk_get_int(ctx, 2);
		plutovg_canvas_set_operator(c->cv, n >= 0 && n < (int) (sizeof operators / sizeof *operators) ?
				operators[n] : PLUTOVG_OPERATOR_SRC_OVER);
		break;
	}
	case OP_LINE:
		plutovg_canvas_set_line_width(c->cv, (float) num(ctx, 2));
		plutovg_canvas_set_line_cap(c->cv, (plutovg_line_cap_t) duk_get_int(ctx, 3));
		plutovg_canvas_set_line_join(c->cv, (plutovg_line_join_t) duk_get_int(ctx, 4));
		plutovg_canvas_set_miter_limit(c->cv, (float) num(ctx, 5));
		break;
	case OP_DASH: {
		float d[64];
		double v[64];
		int n = numbers(ctx, 2, v, 64);
		for (int i = 0; i < n; i++)
			d[i] = (float) v[i];
		plutovg_canvas_set_dash(c->cv, (float) num(ctx, 3), d, n);
		break;
	}
	case OP_TRANSFORM: {
		plutovg_matrix_t m;
		for (int i = 0; i < 6; i++)
			a[i] = num(ctx, 3 + i);
		if (!finite_args(a, 6))
			break;
		plutovg_matrix_init(&m, (float) a[0], (float) a[1], (float) a[2],
				(float) a[3], (float) a[4], (float) a[5]);
		if (duk_get_int(ctx, 2) == 0)
			plutovg_canvas_transform(c->cv, &m);
		else
			plutovg_canvas_set_matrix(c->cv, &m);
		break;
	}
	case OP_MATRIX: {
		plutovg_matrix_t m;
		float v[6];
		plutovg_canvas_get_matrix(c->cv, &m);
		v[0] = m.a; v[1] = m.b; v[2] = m.c; v[3] = m.d; v[4] = m.e; v[5] = m.f;
		duk_push_array(ctx);
		for (int i = 0; i < 6; i++) {
			duk_push_number(ctx, v[i]);
			duk_put_prop_index(ctx, -2, i);
		}
		return 1;
	}
	case OP_PATH: {
		int cmd = duk_get_int(ctx, 2);
		if (cmd < 0 || cmd >= PC_COUNT)
			break;
		for (int i = 0; i < path_args[cmd]; i++)
			a[i] = num(ctx, 3 + i);
		if (finite_args(a, path_args[cmd])) {
			/* (a radius below nothing is for the script side to refuse) */
			path_command(c->path, cmd, a);
		}
		break;
	}
	case OP_SHADOW:
		/* (id, red, green, blue, alpha 0 to 1, blur, x, y) */
		c->sh_r = (float) (num(ctx, 2) / 255);
		c->sh_g = (float) (num(ctx, 3) / 255);
		c->sh_b = (float) (num(ctx, 4) / 255);
		c->sh_a = (float) num(ctx, 5);
		c->sh_blur = (float) num(ctx, 6);
		c->sh_x = (float) num(ctx, 7);
		c->sh_y = (float) num(ctx, 8);
		if (!(c->sh_a > 0 && c->sh_a <= 1)) c->sh_a = 0;
		if (!(c->sh_blur >= 0 && c->sh_blur < 1000)) c->sh_blur = 0;
		if (!isfinite(c->sh_x) || !isfinite(c->sh_y)) c->sh_a = 0;
		break;
	case OP_FILL:
	case OP_STROKE:
	case OP_RECT:
	case OP_DRAWIMAGE:
	case OP_TEXT:
		/* (with a shadow, drawn twice: first the shadow's pass) */
		if (shadow_on(c) && !(op == OP_RECT && duk_get_int(ctx, 2) == 2)) {
			plutovg_canvas_t *was = shadow_begin(c);
			if (was != NULL) {
				draw_op(c, ctx, op);
				shadow_end(c, was);
			}
		}
		draw_op(c, ctx, op);
		break;
	case OP_CLIP: {
		plutovg_path_t *own = path_from(ctx, 3), *p = own != NULL ? own : c->path;
		plutovg_canvas_set_fill_rule(c->cv, duk_get_int(ctx, 2) ?
				PLUTOVG_FILL_RULE_EVEN_ODD : PLUTOVG_FILL_RULE_NON_ZERO);
		plutovg_canvas_clip_path(c->cv, p);
		if (own != NULL)
			plutovg_path_destroy(own);
		break;
	}
	case OP_POINT: {
		/* (id, x, y, rule, a Path2D's commands or none) in the canvas's pixels */
		plutovg_path_t *own = path_from(ctx, 5), *p = own != NULL ? own : c->path;
		bool in;
		double x = num(ctx, 2), y = num(ctx, 3);
		plutovg_canvas_set_fill_rule(c->cv, duk_get_int(ctx, 4) ?
				PLUTOVG_FILL_RULE_EVEN_ODD : PLUTOVG_FILL_RULE_NON_ZERO);
		plutovg_canvas_new_path(c->cv);
		plutovg_canvas_add_path(c->cv, p);
		in = isfinite(x) && isfinite(y) && plutovg_canvas_fill_contains(c->cv, (float) x, (float) y);
		plutovg_canvas_new_path(c->cv);
		if (own != NULL)
			plutovg_path_destroy(own);
		duk_push_boolean(ctx, in);
		return 1;
	}
	case OP_GETIMAGE:
		get_image(c, ctx);
		return 1;
	case OP_PUTIMAGE:
		put_image(c, ctx);
		break;
	case OP_DATAURL:
	case OP_PNG: {
		/* (id, "image/jpeg" or not, quality 1 to 100) */
		struct sink out;
		bool jpeg = duk_get_int(ctx, 2) != 0;
		if (!encode(c, jpeg, duk_get_int(ctx, 3), &out)) {
			free(out.data);
			duk_push_null(ctx);
			return 1;
		}
		if (op == OP_PNG) {
			JSContext *qc = duk_quickjs_context(ctx);
			duk_quickjs_push(ctx, JS_NewArrayBufferCopy(qc, out.data, out.size));
		} else {
			size_t n = (out.size + 2) / 3 * 4;
			char *text = malloc(n + 1);
			if (text == NULL) {
				free(out.data);
				duk_push_null(ctx);
				return 1;
			}
			base64(out.data, out.size, text);
			duk_push_lstring(ctx, text, n);
			free(text);
		}
		free(out.data);
		return 1;
	}
	default:
		break;
	}
	return 0;
}
