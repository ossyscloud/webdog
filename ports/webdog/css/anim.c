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
 * CSS transitions and animations (OSSys): see anim.h.
 *
 * The properties' values are libcss's text (its parse/properties/anim.c):
 * lists whose items are ended by ";", times in seconds, timing functions
 * "l", "c<x1>,<y1>,<x2>,<y2>" or "s<steps>,<position>". A @keyframes rule is
 * libcss's text too (css_select_ctx_find_keyframes: the last of the name
 * whose @media and @supports hold): each keyframe's offsets in percent, then
 * its declarations between braces; a script's (Element.animate) is written
 * so by ossys.js. A keyframe's values are
 * the element's style selected again with its declarations as the inline
 * style; which properties it sets, by their names.
 *
 * What may be animated: colour, background-color, the border colours,
 * outline-color, opacity, transform and visibility, which change only what
 * is drawn, and the lengths of width, height, their limits, top, right,
 * bottom, left, margins, padding, border widths, letter- and word-spacing,
 * which change the layout.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dom/dom.h>
#include <libcss/libcss.h>

#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include <nsutils/time.h>
#include "netsurf/misc.h"
#include "desktop/gui_internal.h"
#include "content/content_protected.h"
#include "css/utils.h"
#include "css/select.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_construct.h"
#include "html/transform.h"
#include "html/anim.h"
#if defined(NETSURF_USE_QUICKJS)
#include "javascript/duktape/ossys_scripts.h"
#endif

/* ---- what may be animated ------------------------------------------------ */

enum vkind { VK_COLOUR, VK_LENGTH, VK_NUMBER, VK_TRANSFORM, VK_VISIBILITY };

static const struct aprop {
	const char *name;
	uint32_t prop;
	uint8_t kind;
	bool layout;
} aprops[] = {
	{ "color", CSS_PROP_COLOR, VK_COLOUR, false },
	{ "background-color", CSS_PROP_BACKGROUND_COLOR, VK_COLOUR, false },
	{ "border-top-color", CSS_PROP_BORDER_TOP_COLOR, VK_COLOUR, false },
	{ "border-right-color", CSS_PROP_BORDER_RIGHT_COLOR, VK_COLOUR, false },
	{ "border-bottom-color", CSS_PROP_BORDER_BOTTOM_COLOR, VK_COLOUR, false },
	{ "border-left-color", CSS_PROP_BORDER_LEFT_COLOR, VK_COLOUR, false },
	{ "outline-color", CSS_PROP_OUTLINE_COLOR, VK_COLOUR, false },
	{ "opacity", CSS_PROP_OPACITY, VK_NUMBER, false },
	{ "transform", CSS_PROP_TRANSFORM, VK_TRANSFORM, false },
	{ "visibility", CSS_PROP_VISIBILITY, VK_VISIBILITY, false },
	{ "width", CSS_PROP_WIDTH, VK_LENGTH, true },
	{ "height", CSS_PROP_HEIGHT, VK_LENGTH, true },
	{ "min-width", CSS_PROP_MIN_WIDTH, VK_LENGTH, true },
	{ "min-height", CSS_PROP_MIN_HEIGHT, VK_LENGTH, true },
	{ "max-width", CSS_PROP_MAX_WIDTH, VK_LENGTH, true },
	{ "max-height", CSS_PROP_MAX_HEIGHT, VK_LENGTH, true },
	{ "top", CSS_PROP_TOP, VK_LENGTH, true },
	{ "right", CSS_PROP_RIGHT, VK_LENGTH, true },
	{ "bottom", CSS_PROP_BOTTOM, VK_LENGTH, true },
	{ "left", CSS_PROP_LEFT, VK_LENGTH, true },
	{ "margin-top", CSS_PROP_MARGIN_TOP, VK_LENGTH, true },
	{ "margin-right", CSS_PROP_MARGIN_RIGHT, VK_LENGTH, true },
	{ "margin-bottom", CSS_PROP_MARGIN_BOTTOM, VK_LENGTH, true },
	{ "margin-left", CSS_PROP_MARGIN_LEFT, VK_LENGTH, true },
	{ "padding-top", CSS_PROP_PADDING_TOP, VK_LENGTH, true },
	{ "padding-right", CSS_PROP_PADDING_RIGHT, VK_LENGTH, true },
	{ "padding-bottom", CSS_PROP_PADDING_BOTTOM, VK_LENGTH, true },
	{ "padding-left", CSS_PROP_PADDING_LEFT, VK_LENGTH, true },
	{ "border-top-width", CSS_PROP_BORDER_TOP_WIDTH, VK_LENGTH, true },
	{ "border-right-width", CSS_PROP_BORDER_RIGHT_WIDTH, VK_LENGTH, true },
	{ "border-bottom-width", CSS_PROP_BORDER_BOTTOM_WIDTH, VK_LENGTH, true },
	{ "border-left-width", CSS_PROP_BORDER_LEFT_WIDTH, VK_LENGTH, true },
	{ "letter-spacing", CSS_PROP_LETTER_SPACING, VK_LENGTH, true },
	{ "word-spacing", CSS_PROP_WORD_SPACING, VK_LENGTH, true },
};
#define NPROPS ((int) (sizeof aprops / sizeof aprops[0]))
typedef uint64_t pmask;
#define BIT(p) (((pmask) 1) << (p))
#define LAYOUT_MASK (((pmask) 1 << NPROPS) - ((pmask) 1 << 10))

/* Shorthands, by the properties above they set. */
static const struct {
	const char *name;
	pmask mask;
} shorthands[] = {
	{ "margin", BIT(20) | BIT(21) | BIT(22) | BIT(23) },
	{ "padding", BIT(24) | BIT(25) | BIT(26) | BIT(27) },
	{ "border-color", BIT(2) | BIT(3) | BIT(4) | BIT(5) },
	{ "border-width", BIT(28) | BIT(29) | BIT(30) | BIT(31) },
	{ "border", BIT(2) | BIT(3) | BIT(4) | BIT(5) | BIT(28) | BIT(29) |
			BIT(30) | BIT(31) },
	{ "border-top", BIT(2) | BIT(28) },
	{ "border-right", BIT(3) | BIT(29) },
	{ "border-bottom", BIT(4) | BIT(30) },
	{ "border-left", BIT(5) | BIT(31) },
	{ "background", BIT(1) },
	{ "inset", BIT(16) | BIT(17) | BIT(18) | BIT(19) },
	{ "outline", BIT(6) },
	{ "all", (((pmask) 1 << NPROPS) - 1) },
};

/* The properties a name stands for (a property or a shorthand). */
static pmask mask_of(const char *name, size_t len)
{
	for (int p = 0; p < NPROPS; p++)
		if (strlen(aprops[p].name) == len &&
				strncasecmp(aprops[p].name, name, len) == 0)
			return BIT(p);
	for (size_t k = 0; k < sizeof shorthands / sizeof shorthands[0]; k++)
		if (strlen(shorthands[k].name) == len &&
				strncasecmp(shorthands[k].name, name, len) == 0)
			return shorthands[k].mask;
	return 0;
}

/* ---- the lists libcss keeps ---------------------------------------------- */

static int list_count(lwc_string *s)
{
	int n = 0;
	if (s == NULL)
		return 0;
	for (size_t i = 0; i < lwc_string_length(s); i++)
		if (lwc_string_data(s)[i] == ';')
			n++;
	return n;
}

/* Item i of a list (repeated as needed; dflt if there is none), as text
 * ended by ";". */
static const char *list_item(lwc_string *s, int i, const char *dflt)
{
	int n = list_count(s);
	const char *d;
	if (n == 0)
		return dflt;
	i %= n;
	d = lwc_string_data(s);
	while (i-- > 0)
		d = strchr(d, ';') + 1;
	return d;
}

static bool item_is(const char *item, const char *word)
{
	size_t n = strlen(word);
	return strncmp(item, word, n) == 0 && item[n] == ';';
}

static size_t item_len(const char *item)
{
	const char *e = strchr(item, ';');
	return e != NULL ? (size_t) (e - item) : strlen(item);
}

/* ---- timing functions ---------------------------------------------------- */

struct easing {
	char k;		/* 'l', 'c' or 's' */
	double a[4];
	int steps, pos;
};

static void easing_parse(const char *s, struct easing *e)
{
	e->k = 'c';
	e->a[0] = 0.25; e->a[1] = 0.1; e->a[2] = 0.25; e->a[3] = 1;
	if (s == NULL)
		return;
	if (s[0] == 'l') {
		e->k = 'l';
	} else if (s[0] == 'c') {
		sscanf(s + 1, "%lf,%lf,%lf,%lf", &e->a[0], &e->a[1], &e->a[2],
				&e->a[3]);
	} else if (s[0] == 's') {
		e->k = 's';
		e->steps = 1;
		e->pos = 1;
		sscanf(s + 1, "%d,%d", &e->steps, &e->pos);
		if (e->steps < 1)
			e->steps = 1;
	}
}

static double bezier(double a, double b, double t)
{
	/* (one coordinate: 0, a, b, 1) */
	return 3 * a * t * (1 - t) * (1 - t) + 3 * b * t * t * (1 - t) + t * t * t;
}

static double easing_at(const struct easing *e, double p)
{
	if (e->k == 'l')
		return p;
	if (e->k == 's') {
		int jumps = e->steps + (e->pos == 3 ? 1 : e->pos == 2 ? -1 : 0);
		double cur = floor(p * e->steps);
		if (e->pos == 0 || e->pos == 3)
			cur += 1;
		if (p >= 0 && cur < 0)
			cur = 0;
		if (p <= 1 && cur > jumps)
			cur = jumps;
		return jumps > 0 ? cur / jumps : p;
	}
	if (p <= 0 || p >= 1)
		return p;
	/* x(t) = p, by Newton's method, then halving */
	{
		double t = p, lo = 0, hi = 1;
		for (int i = 0; i < 8; i++) {
			double x = bezier(e->a[0], e->a[2], t) - p;
			double d = 3 * e->a[0] * (1 - t) * (1 - t) +
				6 * (e->a[2] - e->a[0]) * t * (1 - t) +
				3 * (1 - e->a[2]) * t * t;
			if (fabs(x) < 1e-6)
				return bezier(e->a[1], e->a[3], t);
			if (fabs(d) < 1e-6)
				break;
			t -= x / d;
			if (t < 0 || t > 1)
				break;
		}
		t = p;
		for (int i = 0; i < 30; i++) {
			double x = bezier(e->a[0], e->a[2], t);
			if (fabs(x - p) < 1e-6)
				break;
			if (x < p)
				lo = t;
			else
				hi = t;
			t = (lo + hi) / 2;
		}
		return bezier(e->a[1], e->a[3], t);
	}
}

/* ---- values -------------------------------------------------------------- */

/* What lengths are of, for the values of the moment. */
struct vctx {
	const css_unit_ctx *unit;
	const css_computed_style *style;
	int w, h;	/* the box's border box */
};

static void v_ref(css_animated_value *v)
{
	if (v->text != NULL)
		lwc_string_ref(v->text);
}

static void v_unref(css_animated_value *v)
{
	if (v->text != NULL)
		lwc_string_unref(v->text);
	v->text = NULL;
}

static bool v_get(const css_computed_style *s, int p, css_animated_value *v)
{
	if (css_computed_style_get_animated(s, aprops[p].prop, v) != CSS_OK)
		return false;
	v_ref(v);
	return true;
}

static bool v_equal(int p, const css_animated_value *a,
		const css_animated_value *b)
{
	if (a->type != b->type)
		return false;
	switch (aprops[p].kind) {
	case VK_COLOUR:
		return a->color == b->color;
	case VK_LENGTH:
		return a->length == b->length && a->unit == b->unit;
	case VK_NUMBER:
		return a->length == b->length;
	case VK_TRANSFORM:
		return a->text == b->text;
	default:
		return true;
	}
}

/* A length in page pixels, if it can be known without layout. */
static bool v_px(const struct vctx *x, css_fixed len, css_unit unit, double *px)
{
	if (unit == CSS_UNIT_PCT || unit == CSS_UNIT_CALC || x == NULL ||
			x->style == NULL)
		return false;
	*px = FIXTOFLT(css_unit_len2device_px(x->style, x->unit, len, unit));
	return true;
}

/* CSS px to the device's. */
static double v_dpp(const struct vctx *x)
{
	double d = FIXTOFLT(css_unit_len2device_px(x->style, x->unit,
			INTTOFIX(1), CSS_UNIT_PX));
	return d > 0 ? d : 1;
}

/* A length as a percentage plus CSS px (a calc() of a percentage and a
 * length, or either alone); false if it cannot be (a calc with min() or
 * max(), or nothing to work it out by). */
static bool v_lin(const struct vctx *x, const css_animated_value *v,
		double *pct, double *px)
{
	if (v->unit == CSS_UNIT_PCT) {
		*pct = FIXTOFLT(v->length);
		*px = 0;
		return true;
	}
	if (x == NULL || x->style == NULL)
		return false;
	if (v->unit == CSS_UNIT_CALC) {
		css_fixed fp, fd;
		if (!css_unit_calc_linear(x->style, x->unit, v->length, &fp, &fd))
			return false;
		*pct = FIXTOFLT(fp);
		*px = FIXTOFLT(fd) / v_dpp(x);
		return true;
	}
	*pct = 0;
	*px = FIXTOFLT(css_unit_len2css_px(x->style, x->unit, v->length,
			v->unit));
	return true;
}

/* A percentage plus CSS px as a length: either alone, or their calc(). */
static void v_unlin(double pct, double px, css_animated_value *out)
{
	css_fixed calc;
	if (fabs(pct) < 1e-3) {
		out->length = FLTTOFIX(px);
		out->unit = CSS_UNIT_PX;
	} else if (fabs(px) < 1e-3) {
		out->length = FLTTOFIX(pct);
		out->unit = CSS_UNIT_PCT;
	} else if (css_unit_calc_from_linear(FLTTOFIX(pct), FLTTOFIX(px),
			&calc)) {
		out->length = calc;
		out->unit = CSS_UNIT_CALC;
	} else {
		out->length = FLTTOFIX(px);
		out->unit = CSS_UNIT_PX;
	}
}

/* transform's text (see transform.c): functions in a list */
struct tf {
	char k;
	double v[6];
	int u[2];
};
#define TF_MAX 16

static int tf_parse(lwc_string *text, struct tf *out)
{
	const char *s;
	int n = 0;
	if (text == NULL)
		return 0;
	s = lwc_string_data(text);
	while (*s && n < TF_MAX) {
		struct tf *f = &out[n];
		char *end;
		memset(f, 0, sizeof *f);
		f->k = *s++;
		if (f->k == 't') {
			for (int i = 0; i < 2; i++) {
				f->v[i] = strtod(s, &end);
				s = end;
				if (*s == ':')
					f->u[i] = strtol(s + 1, &end, 10), s = end;
				if (*s == ',')
					s++;
			}
		} else {
			int count = f->k == 'r' ? 1 : f->k == 'm' ? 6 : 2;
			for (int i = 0; i < count; i++) {
				f->v[i] = strtod(s, &end);
				s = end;
				if (*s == ',')
					s++;
			}
		}
		while (*s && *s != ';')
			s++;
		if (*s == ';')
			s++;
		n++;
	}
	return n;
}

static void tf_identity(const struct tf *like, struct tf *f)
{
	memset(f, 0, sizeof *f);
	f->k = like->k;
	f->u[0] = like->u[0];
	f->u[1] = like->u[1];
	if (f->k == 's')
		f->v[0] = f->v[1] = 1;
	if (f->k == 'm')
		f->v[0] = f->v[3] = 1;
}

/* A function as a matrix (lengths in px against the box). */
static void tf_matrix(const struct vctx *x, const struct tf *f, double m[6])
{
	double r;
	m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0;
	switch (f->k) {
	case 't':
		for (int i = 0; i < 2; i++) {
			double px = 0;
			if (f->u[i] == CSS_UNIT_PCT)
				px = f->v[i] * (i == 0 ? x->w : x->h) / 100;
			else if (!v_px(x, FLTTOFIX(f->v[i]), (css_unit) f->u[i], &px))
				px = 0;
			m[4 + i] = px;
		}
		break;
	case 's':
		m[0] = f->v[0];
		m[3] = f->v[1];
		break;
	case 'r':
		r = f->v[0] * M_PI / 180;
		m[0] = cos(r); m[1] = sin(r); m[2] = -sin(r); m[3] = cos(r);
		break;
	case 'k':
		m[2] = tan(f->v[0] * M_PI / 180);
		m[1] = tan(f->v[1] * M_PI / 180);
		break;
	case 'm':
		memcpy(m, f->v, sizeof f->v);
		break;
	}
}

static void m_mul(const double a[6], const double b[6], double r[6])
{
	double t[6];
	t[0] = a[0] * b[0] + a[2] * b[1];
	t[1] = a[1] * b[0] + a[3] * b[1];
	t[2] = a[0] * b[2] + a[2] * b[3];
	t[3] = a[1] * b[2] + a[3] * b[3];
	t[4] = a[0] * b[4] + a[2] * b[5] + a[4];
	t[5] = a[1] * b[4] + a[3] * b[5] + a[5];
	memcpy(r, t, sizeof t);
}

/* A list of functions as transform's text, interned; NULL if it cannot be. */
static lwc_string *tf_write(const struct tf *f, int n)
{
	char text[1536];
	size_t len = 0;
	lwc_string *out = NULL;
	text[0] = 0;
#define OUT(...) (len += snprintf(text + len, len < sizeof text ? sizeof text - len : 0, __VA_ARGS__))
	for (int i = 0; i < n && len < sizeof text - 120; i++) {
		const struct tf *g = &f[i];
		if (g->k == 't')
			OUT("t%g:%d,%g:%d;", g->v[0], g->u[0], g->v[1], g->u[1]);
		else if (g->k == 'r')
			OUT("r%g;", g->v[0]);
		else if (g->k == 'm')
			OUT("m%g,%g,%g,%g,%g,%g;", g->v[0], g->v[1], g->v[2], g->v[3], g->v[4], g->v[5]);
		else
			OUT("%c%g,%g;", g->k, g->v[0], g->v[1]);
	}
#undef OUT
	if (len == 0 || len >= sizeof text - 120)
		return NULL;
	if (lwc_intern_string(text, len, &out) != lwc_error_ok)
		return NULL;
	return out;
}

/* A 2D matrix taken apart, as CSS Transforms does to mix unlike lists: a
 * translation, a rotation (radians), a skew (its tangent) and scales,
 * M = T R K S with K = [1 k; 0 1]; a mirror is a negative y scale. */
struct dec2 {
	double tx, ty, th, k, sx, sy;
};

static void m_decompose(const double m[6], struct dec2 *d)
{
	double a = m[0], b = m[1], c = m[2], e = m[3], ux, uy, sk, vx, vy;
	d->tx = m[4];
	d->ty = m[5];
	d->sx = hypot(a, b);
	if (d->sx < 1e-12) {
		d->sx = 0;
		d->th = 0;
		d->k = 0;
		d->sy = e;
		return;
	}
	d->th = atan2(b, a);
	ux = a / d->sx;
	uy = b / d->sx;
	sk = ux * c + uy * e;
	vx = c - sk * ux;
	vy = e - sk * uy;
	d->sy = hypot(vx, vy) * (a * e - b * c < 0 ? -1 : 1);
	d->k = fabs(d->sy) > 1e-12 ? sk / d->sy : 0;
}

static void m_recompose(const struct dec2 *d, double m[6])
{
	double cs = cos(d->th), sn = sin(d->th);
	m[0] = cs * d->sx;
	m[1] = sn * d->sx;
	m[2] = cs * d->k * d->sy - sn * d->sy;
	m[3] = sn * d->k * d->sy + cs * d->sy;
	m[4] = d->tx;
	m[5] = d->ty;
}

/* A list's matrix (lengths in px against the box). */
static void tf_list_matrix(const struct vctx *x, const struct tf *f, int n,
		double m[6])
{
	double g[6];
	m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0;
	for (int i = 0; i < n; i++) {
		tf_matrix(x, &f[i], g);
		m_mul(m, g, m);
	}
}

/* Whether two lists can be mixed function by function: the same functions,
 * or one's the start of the other's (the shorter then padded with identity
 * functions). */
static bool tf_alike(struct tf *a, int *na, struct tf *b, int *nb)
{
	int n = *na < *nb ? *na : *nb;
	for (int i = 0; i < n; i++)
		if (a[i].k != b[i].k)
			return false;
	for (int i = *na; i < *nb; i++)
		tf_identity(&b[i], &a[i]);
	for (int i = *nb; i < *na; i++)
		tf_identity(&a[i], &b[i]);
	*na = *nb = *na > *nb ? *na : *nb;
	return true;
}

/* A translation's axis k of a and b as one unit: theirs, or px. */
static void tf_axis(const struct vctx *x, const struct tf *fa,
		const struct tf *fb, int k, double *va, double *vb, int *unit)
{
	if (fa->u[k] == fb->u[k]) {
		*va = fa->v[k];
		*vb = fb->v[k];
		*unit = fa->u[k];
	} else {
		double ma[6], mb[6];
		tf_matrix(x, fa, ma);
		tf_matrix(x, fb, mb);
		*va = ma[4 + k];
		*vb = mb[4 + k];
		*unit = CSS_UNIT_PX;
	}
}

/* b accumulated n times onto a (a may be none): function by function for
 * alike lists, else by their matrices taken apart. */
static lwc_string *tf_acc(const struct vctx *x, lwc_string *ta,
		lwc_string *tb, double n)
{
	struct tf a[TF_MAX], b[TF_MAX];
	int na = tf_parse(ta, a), nb = tf_parse(tb, b);
	if (nb == 0)
		return ta != NULL ? lwc_string_ref(ta) : NULL;
	if (na == 0) {
		for (int i = 0; i < nb; i++)
			tf_identity(&b[i], &a[i]);
		na = nb;
	}
	if (tf_alike(a, &na, b, &nb)) {
		for (int i = 0; i < na; i++) {
			struct tf *fa = &a[i], *fb = &b[i];
			if (fa->k == 't') {
				for (int k = 0; k < 2; k++) {
					double va, vb;
					int u;
					tf_axis(x, fa, fb, k, &va, &vb, &u);
					fa->v[k] = va + n * vb;
					fa->u[k] = u;
				}
			} else if (fa->k == 's') {
				fa->v[0] += n * (fb->v[0] - 1);
				fa->v[1] += n * (fb->v[1] - 1);
			} else if (fa->k == 'm') {
				struct dec2 da, db;
				m_decompose(fa->v, &da);
				m_decompose(fb->v, &db);
				da.tx += n * db.tx; da.ty += n * db.ty;
				da.th += n * db.th; da.k += n * db.k;
				da.sx += n * (db.sx - 1); da.sy += n * (db.sy - 1);
				m_recompose(&da, fa->v);
			} else {
				fa->v[0] += n * fb->v[0];
				fa->v[1] += n * fb->v[1];
			}
		}
		return tf_write(a, na);
	} else {
		struct tf m;
		struct dec2 da, db;
		double ma[6], mb[6];
		tf_list_matrix(x, a, na, ma);
		tf_list_matrix(x, b, nb, mb);
		m_decompose(ma, &da);
		m_decompose(mb, &db);
		da.tx += n * db.tx; da.ty += n * db.ty;
		da.th += n * db.th; da.k += n * db.k;
		da.sx += n * (db.sx - 1); da.sy += n * (db.sy - 1);
		memset(&m, 0, sizeof m);
		m.k = 'm';
		m_recompose(&da, m.v);
		return tf_write(&m, 1);
	}
}

/* b's functions after a's (composite: add). */
static lwc_string *tf_concat(lwc_string *ta, lwc_string *tb)
{
	struct tf f[TF_MAX * 2];
	int na = tf_parse(ta, f), nb = tf_parse(tb, f + na);
	if (na + nb > TF_MAX)
		return tf_acc(NULL, ta, tb, 1) /* (too long: never, in practice) */;
	return tf_write(f, na + nb);
}

static lwc_string *tf_interp(const struct vctx *x, lwc_string *ta,
		lwc_string *tb, double t)
{
	struct tf a[TF_MAX], b[TF_MAX];
	int na = tf_parse(ta, a), nb = tf_parse(tb, b), n;
	char text[1536];
	size_t len = 0;
	bool same = true;
	lwc_string *out = NULL;

	if (na == 0 && nb == 0)
		return NULL;
	if (na == 0)
		for (int i = 0; i < nb; i++)
			tf_identity(&b[i], &a[i]);
	if (nb == 0)
		for (int i = 0; i < na; i++)
			tf_identity(&a[i], &b[i]);
	if (na != 0 && nb != 0 && !tf_alike(a, &na, b, &nb))
		same = false;
	n = na > nb ? na : nb;
	text[0] = 0;
#define OUT(...) (len += snprintf(text + len, len < sizeof text ? sizeof text - len : 0, __VA_ARGS__))
	if (same) {
		for (int i = 0; i < n && len < sizeof text - 120; i++) {
			const struct tf *fa = &a[i], *fb = &b[i];
			double v[6];
			for (int k = 0; k < 6; k++)
				v[k] = fa->v[k] + (fb->v[k] - fa->v[k]) * t;
			if (fa->k == 't') {
				char p[2][48];
				for (int k = 0; k < 2; k++) {
					double pa, pb;
					if (fa->u[k] == fb->u[k])
						snprintf(p[k], 48, "%g:%d", v[k], fa->u[k]);
					else {
						struct tf one;
						double ma[6], mb[6];
						one = *fa;
						tf_matrix(x, &one, ma);
						one = *fb;
						tf_matrix(x, &one, mb);
						pa = ma[4 + k];
						pb = mb[4 + k];
						snprintf(p[k], 48, "%g:%d", pa + (pb - pa) * t,
								(int) CSS_UNIT_PX);
					}
				}
				OUT("t%s,%s;", p[0], p[1]);
			} else if (fa->k == 'r') {
				OUT("r%g;", v[0]);
			} else if (fa->k == 'm') {
				OUT("m%g,%g,%g,%g,%g,%g;", v[0], v[1], v[2], v[3], v[4], v[5]);
			} else {
				OUT("%c%g,%g;", fa->k, v[0], v[1]);
			}
		}
	} else {
		/* (not alike: the matrices they come to, taken apart and their
		 * parts mixed, a rotation the shorter way round) */
		double ma[6], mb[6], m[6];
		struct dec2 da, db, d;
		tf_list_matrix(x, a, na, ma);
		tf_list_matrix(x, b, nb, mb);
		m_decompose(ma, &da);
		m_decompose(mb, &db);
		if (db.th - da.th > M_PI)
			da.th += 2 * M_PI;
		else if (da.th - db.th > M_PI)
			db.th += 2 * M_PI;
		d.tx = da.tx + (db.tx - da.tx) * t;
		d.ty = da.ty + (db.ty - da.ty) * t;
		d.th = da.th + (db.th - da.th) * t;
		d.k = da.k + (db.k - da.k) * t;
		d.sx = da.sx + (db.sx - da.sx) * t;
		d.sy = da.sy + (db.sy - da.sy) * t;
		m_recompose(&d, m);
		OUT("m%g,%g,%g,%g,%g,%g;", m[0], m[1], m[2], m[3], m[4], m[5]);
	}
#undef OUT
	if (len >= sizeof text)
		return NULL;
	if (lwc_intern_string(text, len, &out) != lwc_error_ok)
		return NULL;
	return out;
}

/* The value between a and b at t (0 a, 1 b), into out (its text
 * referenced). */
static void v_interp(const struct vctx *x, int p, const css_animated_value *a,
		const css_animated_value *b, double t, css_animated_value *out)
{
	const css_animated_value *near = t < 0.5 ? a : b;
	*out = *near;
	out->text = NULL;
	switch (aprops[p].kind) {
	case VK_COLOUR:
		if (a->type == b->type) {
			double aa = (a->color >> 24) / 255.0, ab = (b->color >> 24) / 255.0;
			double al = aa + (ab - aa) * t, ch[3];
			uint32_t c;
			if (al < 0) al = 0;
			if (al > 1) al = 1;
			for (int k = 0; k < 3; k++) {
				int sh = 16 - 8 * k;
				double ca = ((a->color >> sh) & 0xff) * aa;
				double cb = ((b->color >> sh) & 0xff) * ab;
				double v = ca + (cb - ca) * t;
				ch[k] = al > 0 ? v / al : 0;
				if (ch[k] < 0) ch[k] = 0;
				if (ch[k] > 255) ch[k] = 255;
			}
			c = ((uint32_t) lround(al * 255) << 24) |
				((uint32_t) lround(ch[0]) << 16) |
				((uint32_t) lround(ch[1]) << 8) | (uint32_t) lround(ch[2]);
			out->type = a->type;
			out->color = c;
		}
		return;
	case VK_NUMBER:
		out->length = a->length + (css_fixed) lround((b->length - a->length) * t);
		if (out->length < 0)
			out->length = 0;
		if (out->length > INTTOFIX(1))
			out->length = INTTOFIX(1);
		return;
	case VK_LENGTH:
		if (a->type != b->type)
			return;
		if (a->unit == b->unit && a->unit != CSS_UNIT_CALC) {
			out->length = a->length + (css_fixed) lround((b->length - a->length) * t);
			out->unit = a->unit;
		} else {
			double pa, pb, qa, qb;
			if (v_px(x, a->length, a->unit, &pa) &&
					v_px(x, b->length, b->unit, &pb)) {
				out->length = FLTTOFIX(pa + (pb - pa) * t);
				out->unit = CSS_UNIT_PX;
			} else if (t > 0 && t < 1 && v_lin(x, a, &pa, &qa) &&
					v_lin(x, b, &pb, &qb)) {
				/* (a percentage and a length: their calc()) */
				v_unlin(pa + (pb - pa) * t, qa + (qb - qa) * t, out);
			}
		}
		return;
	case VK_VISIBILITY:
		/* (visible all the way, if either end is) */
		if ((a->type == CSS_VISIBILITY_VISIBLE) !=
				(b->type == CSS_VISIBILITY_VISIBLE) && t > 0 && t < 1)
			out->type = CSS_VISIBILITY_VISIBLE;
		return;
	case VK_TRANSFORM:
		if (t <= 0 || t >= 1 || a->text == b->text) {
			out->text = near->text;
			v_ref(out);
			return;
		}
		out->type = CSS_TRANSFORM_SET;
		out->text = tf_interp(x, a->text, b->text, t);
		return;
	}
}

/* The underlying value a with b added to it (op 1, composite: add) or
 * accumulated onto it (op 2) n times, into out (its text referenced). Where
 * they cannot be combined (unlike keywords, visibility), b. */
static void v_combine(const struct vctx *x, int p, const css_animated_value *a,
		const css_animated_value *b, int op, double n, css_animated_value *out)
{
	*out = *b;
	out->text = NULL;
	switch (aprops[p].kind) {
	case VK_COLOUR:
		if (a->type == b->type) {
			uint32_t c = 0;
			for (int k = 0; k < 4; k++) {
				int sh = 24 - 8 * k;
				double v = ((a->color >> sh) & 0xff) +
					n * ((b->color >> sh) & 0xff);
				if (v < 0) v = 0;
				if (v > 255) v = 255;
				c |= (uint32_t) lround(v) << sh;
			}
			out->color = c;
		}
		return;
	case VK_NUMBER: {
		double v = FIXTOFLT(a->length) + n * FIXTOFLT(b->length);
		if (v < 0) v = 0;
		if (v > 1) v = 1;
		out->length = FLTTOFIX(v);
		return;
	}
	case VK_LENGTH: {
		double pa, qa, pb, qb;
		if (a->type != b->type)
			return;
		if (a->unit == b->unit && a->unit != CSS_UNIT_CALC)
			out->length = a->length + (css_fixed) lround(n * b->length);
		else if (v_lin(x, a, &pa, &qa) && v_lin(x, b, &pb, &qb))
			v_unlin(pa + n * pb, qa + n * qb, out);
		return;
	}
	case VK_VISIBILITY:
		return;
	case VK_TRANSFORM:
		if (b->text == NULL || (op == 1 && a->text == NULL)) {
			/* (none added: the other) */
			*out = b->text == NULL ? *a : *b;
			v_ref(out);
			return;
		}
		out->type = CSS_TRANSFORM_SET;
		out->text = op == 1 && n == 1 ? tf_concat(a->text, b->text) :
				tf_acc(x, a->text, b->text, n);
		if (out->text == NULL) {
			*out = *b;
			v_ref(out);
		}
		return;
	}
}

/* Whether a transition between the two values makes sense. */
static bool v_interpolable(const struct vctx *x, int p,
		const css_animated_value *a, const css_animated_value *b)
{
	double pa, pb;
	switch (aprops[p].kind) {
	case VK_COLOUR:
		return a->type == b->type;
	case VK_LENGTH:
		return a->type == b->type && (a->unit == b->unit ||
			(v_px(x, a->length, a->unit, &pa) &&
			 v_px(x, b->length, b->unit, &pb)) ||
			(v_lin(x, a, &pa, &pb) && v_lin(x, b, &pa, &pb)));
	case VK_VISIBILITY:
		return (a->type == CSS_VISIBILITY_VISIBLE) !=
			(b->type == CSS_VISIBILITY_VISIBLE);
	default:
		return true;
	}
}

/* ---- what runs ----------------------------------------------------------- */

struct kpoint {
	double off;
	css_animated_value v;
	bool has_e;
	struct easing e;
	int8_t comp;	/* 0 replace, 1 add, 2 accumulate; -1 the effect's */
};

struct track {
	int p;
	int n;
	struct kpoint *pt;
};

/* A transition of one property. */
struct anim_tr {
	struct anim_tr *next;
	int p;
	css_animated_value from, to;
	double start;		/* ms: when it begins (after the delay) */
	double duration;	/* ms */
	struct easing e;
	bool started;		/* transitionstart told */
};

/* An animation. */
struct anim_an {
	struct anim_an *next;
	lwc_string *name;
	int index;
	double start;		/* ms: when it was started (less pauses) */
	double duration, delay;	/* ms */
	double iterations;	/* INFINITY for infinite */
	int direction;		/* 0 normal, 1 reverse, 2 alternate, 3 alternate-reverse */
	int fill;		/* 0 none, 1 forwards, 2 backwards, 3 both */
	bool paused;
	double paused_elapsed;
	struct easing e;
	struct track *tracks;
	int ntracks;
	bool started, ended, used;
	double iteration;	/* the last told */
	/* (a script's, Element.animate: its number, and its keyframes as
	 * CSS's, owned; none of the element's style's) */
	int script;
	lwc_string *text;
	/* (a script's: its playback rate, and how far through it was at
	 * start, from which it moves at that rate; its iterationStart) */
	double rate, base, istart;
	/* (a script's: its composite, 0 replace, 1 add, 2 accumulate; and
	 * whether its iterationComposite is accumulate) */
	int comp;
	bool iter_acc;
};

/* An element with something running (or held by a fill). */
struct anim_node {
	struct anim_node *next;
	dom_node *node;
	struct anim_tr *tr;
	struct anim_an *an;
	css_computed_style *copy;	/* the boxes' style of their own */
	const css_computed_style *copy_base;
	pmask mask;			/* the properties set in it */
	uint32_t hash;			/* of the values set */
	int x0, y0, x1, y1;		/* where it was drawn */
	bool drawn, seen;
	bool part;			/* in the part built again */
};

struct anim_event {
	struct anim_event *next;
	dom_node *node;
	char type[24];
	char name[80];
	double elapsed;
};

struct html_anim {
	struct anim_node *nodes;
	struct anim_event *events, **events_end;
	css_computed_style **dead;	/* copies to free at the next anim_tick */
	size_t ndead, cap_dead;
	bool scheduled;
	/* the tree was built anew and not yet laid out (layout_gen then) */
	bool fresh;
	unsigned int fresh_gen;
	double reformat_ms;		/* what the last layout took */
	double last_layout;		/* when an animation last laid out */
};

static void anim_tick(void *p);

static double now_ms(void)
{
	uint64_t t;
	nsu_getmonotonic_ms(&t);
	return (double) t;
}

static void dead_add(struct html_anim *a, css_computed_style *s)
{
	if (s == NULL)
		return;
	if (a->ndead == a->cap_dead) {
		size_t cap = a->cap_dead ? a->cap_dead * 2 : 16;
		css_computed_style **d = realloc(a->dead, cap * sizeof *d);
		if (d == NULL) {
			/* (better a leak than a style freed while in use) */
			return;
		}
		a->dead = d;
		a->cap_dead = cap;
	}
	a->dead[a->ndead++] = s;
}

static void dead_free(struct html_anim *a)
{
	for (size_t i = 0; i < a->ndead; i++)
		css_computed_style_destroy(a->dead[i]);
	a->ndead = 0;
}

static void event_add(html_content *c, dom_node *node, const char *type,
		const char *name, size_t namelen, double elapsed)
{
	struct html_anim *a = c->anim;
	struct anim_event *e;
	if (c->jsthread == NULL || !c->enable_scripting)
		return;
	e = calloc(1, sizeof *e);
	if (e == NULL)
		return;
	e->node = (dom_node *) dom_node_ref(node);
	snprintf(e->type, sizeof e->type, "%s", type);
	snprintf(e->name, sizeof e->name, "%.*s", (int) namelen, name);
	e->elapsed = elapsed / 1000;
	*a->events_end = e;
	a->events_end = &e->next;
}

static void events_flush(html_content *c)
{
	struct html_anim *a = c->anim;
	struct anim_event *e = a->events;
	a->events = NULL;
	a->events_end = &a->events;
	while (e != NULL) {
		struct anim_event *next = e->next;
#if defined(NETSURF_USE_QUICKJS)
		if (c->jsthread != NULL)
			ossys_native_anim_event(c, e->node, e->type, e->name,
					e->elapsed);
#endif
		dom_node_unref(e->node);
		free(e);
		e = next;
	}
}

static void track_free(struct track *t)
{
	for (int i = 0; i < t->n; i++)
		v_unref(&t->pt[i].v);
	free(t->pt);
}

static void an_free(struct anim_an *an)
{
	for (int i = 0; i < an->ntracks; i++)
		track_free(&an->tracks[i]);
	free(an->tracks);
	if (an->name != NULL)
		lwc_string_unref(an->name);
	if (an->text != NULL)
		lwc_string_unref(an->text);
	free(an);
}

static void tr_free(struct anim_tr *tr)
{
	v_unref(&tr->from);
	v_unref(&tr->to);
	free(tr);
}

/* ---- boxes --------------------------------------------------------------- */

/* The element's own style, unanimated. */
static const css_computed_style *base_of(struct box *b)
{
	if (b == NULL)
		return NULL;
	if (b->styles != NULL)
		return b->styles->styles[CSS_PSEUDO_ELEMENT_NONE];
	return NULL;
}

static void boxes_set_one(struct box *b, dom_node *node,
		const css_computed_style *was1, const css_computed_style *was2,
		css_computed_style *now)
{
	if ((b->node == NULL || b->node == node) && b->style != NULL &&
			(b->style == was1 || b->style == was2))
		b->style = now;
}

static void boxes_set_tree(struct box *b, dom_node *node,
		const css_computed_style *was1, const css_computed_style *was2,
		css_computed_style *now)
{
	for (struct box *ch = b->children; ch != NULL; ch = ch->next) {
		if (ch->node != NULL && ch->node != node)
			continue;
		boxes_set_one(ch, node, was1, was2, now);
		boxes_set_tree(ch, node, was1, was2, now);
	}
}

/* Gives the element's boxes (its own, and those of its text and the like,
 * which have its style) the style now, in place of was1 or was2. */
static void boxes_set(struct box *b, dom_node *node,
		const css_computed_style *was1, const css_computed_style *was2,
		css_computed_style *now)
{
	boxes_set_one(b, node, was1, was2, now);
	if (b->type == BOX_INLINE && b->inline_end != NULL) {
		for (struct box *s = b->next; s != NULL; s = s->next) {
			if (s->node == NULL || s->node == node)
				boxes_set_one(s, node, was1, was2, now);
			if (s == b->inline_end)
				break;
		}
	} else {
		boxes_set_tree(b, node, was1, was2, now);
	}
}

/* Where the element is drawn, in page coordinates (its transform taken in,
 * and what it holds). */
static void area_of(html_content *c, struct box *b, int *x0, int *y0,
		int *x1, int *y1)
{
	int bx, by;
	float m[6];
	float lx0, ly0, lx1, ly1;

	while (b->parent != NULL && (b->type == BOX_INLINE ||
			b->type == BOX_TEXT || b->type == BOX_INLINE_END))
		b = b->parent;
	box_coords(b, &bx, &by);
	lx0 = -b->border[LEFT].width;
	ly0 = -b->border[TOP].width;
	lx1 = b->padding[LEFT] + b->width + b->padding[RIGHT] +
		b->border[RIGHT].width;
	ly1 = b->padding[TOP] + b->height + b->padding[BOTTOM] +
		b->border[BOTTOM].width;
	if (b->descendant_x0 < lx0) lx0 = b->descendant_x0;
	if (b->descendant_y0 < ly0) ly0 = b->descendant_y0;
	if (b->descendant_x1 + 1 > lx1) lx1 = b->descendant_x1 + 1;
	if (b->descendant_y1 + 1 > ly1) ly1 = b->descendant_y1 + 1;
	if (b->style != NULL && html_box_transform(&c->unit_len_ctx, b, m)) {
		float xs[4], ys[4];
		for (int k = 0; k < 4; k++)
			html_transform_point(m, (k & 1) ? lx1 : lx0,
					(k >> 1) ? ly1 : ly0, &xs[k], &ys[k]);
		lx0 = fminf(fminf(xs[0], xs[1]), fminf(xs[2], xs[3]));
		lx1 = fmaxf(fmaxf(xs[0], xs[1]), fmaxf(xs[2], xs[3]));
		ly0 = fminf(fminf(ys[0], ys[1]), fminf(ys[2], ys[3]));
		ly1 = fmaxf(fmaxf(ys[0], ys[1]), fmaxf(ys[2], ys[3]));
	}
	/* (a little more: outlines, rounding) */
	*x0 = bx + (int) floorf(lx0) - 4;
	*y0 = by + (int) floorf(ly0) - 4;
	*x1 = bx + (int) ceilf(lx1) + 4;
	*y1 = by + (int) ceilf(ly1) + 4;
}

/* ---- keyframes ------------------------------------------------------------ */

static lwc_string *keyframes_of(html_content *c, lwc_string *name)
{
	/* (the last that applies: of the sheets for the media, inside @media
	 * and @supports rules that hold) */
	lwc_string *text = NULL;
	if (c->select_ctx == NULL || css_select_ctx_find_keyframes(c->select_ctx,
			name, &c->media, &c->unit_len_ctx, &text) != CSS_OK)
		return NULL;
	return text;
}

/* The element's style with these declarations as its inline style. */
static css_select_results *keyframe_style(html_content *c, dom_node *node,
		const char *decls, size_t len)
{
	nscss_select_ctx ctx;
	css_stylesheet *sheet;
	css_select_results *r;
	dom_node *parent = NULL;
	struct box *pb = NULL;

	sheet = nscss_create_inline_style((const uint8_t *) decls, len,
			c->encoding, nsurl_access(c->base_url),
			c->quirks != DOM_DOCUMENT_QUIRKS_MODE_NONE);
	if (sheet == NULL)
		return NULL;
	if (dom_node_get_parent_node(node, &parent) == DOM_NO_ERR &&
			parent != NULL) {
		pb = box_for_node(parent);
		dom_node_unref(parent);
	}
	ctx.ctx = c->select_ctx;
	ctx.quirks = (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL);
	ctx.base_url = c->base_url;
	ctx.universal = c->universal;
	ctx.root_style = c->layout != NULL ? c->layout->style : NULL;
	ctx.parent_style = pb != NULL && pb->style != NULL ? pb->style :
		ctx.root_style;
	r = nscss_get_style_again(&ctx, node, &c->media, &c->unit_len_ctx, sheet);
	css_stylesheet_destroy(sheet);
	return r;
}

static void track_put(struct anim_an *an, int p, double off,
		const css_animated_value *v, const struct easing *e, int comp)
{
	struct track *t = NULL;
	struct kpoint *pt;
	for (int i = 0; i < an->ntracks; i++)
		if (an->tracks[i].p == p)
			t = &an->tracks[i];
	if (t == NULL) {
		struct track *ts = realloc(an->tracks,
				(an->ntracks + 1) * sizeof *ts);
		if (ts == NULL)
			return;
		an->tracks = ts;
		t = &ts[an->ntracks++];
		t->p = p;
		t->n = 0;
		t->pt = NULL;
	}
	/* (in order of offset; a later keyframe at the same offset wins) */
	for (int i = 0; i < t->n; i++) {
		if (t->pt[i].off == off) {
			v_unref(&t->pt[i].v);
			t->pt[i].v = *v;
			v_ref(&t->pt[i].v);
			t->pt[i].has_e = e != NULL;
			if (e != NULL)
				t->pt[i].e = *e;
			t->pt[i].comp = comp;
			return;
		}
	}
	pt = realloc(t->pt, (t->n + 1) * sizeof *pt);
	if (pt == NULL)
		return;
	t->pt = pt;
	{
		int at = t->n;
		while (at > 0 && pt[at - 1].off > off) {
			pt[at] = pt[at - 1];
			at--;
		}
		pt[at].off = off;
		pt[at].v = *v;
		v_ref(&pt[at].v);
		pt[at].has_e = e != NULL;
		if (e != NULL)
			pt[at].e = *e;
		pt[at].comp = comp;
		t->n++;
	}
}

/* Reads the @keyframes rule into tracks, one for each property it sets;
 * false if there is no such rule. */
static bool keyframes_read(html_content *c, dom_node *node, struct anim_an *an)
{
	lwc_string *text = an->text != NULL ? an->text : keyframes_of(c, an->name);
	const char *s, *end;
	if (text == NULL)
		return false;
	s = lwc_string_data(text);
	end = s + lwc_string_length(text);
	while (s < end) {
		const char *brace = memchr(s, '{', end - s), *close, *d;
		double offs[32];
		int noff = 0;
		pmask mask = 0;
		bool timed = false;
		int comp = -1;
		css_select_results *r;
		if (brace == NULL)
			break;
		/* (the declarations: up to the brace that closes them, past
		 * any in strings) */
		{
			char q = 0;
			for (close = brace + 1; close < end; close++) {
				if (q) {
					if (*close == '\\' && close + 1 < end)
						close++;
					else if (*close == q)
						q = 0;
				} else if (*close == '"' || *close == '\'') {
					q = *close;
				} else if (*close == '}') {
					break;
				}
			}
		}
		for (const char *o = s; o < brace && noff < 32; ) {
			char *e;
			offs[noff++] = strtod(o, &e) / 100;
			o = e;
			if (o < brace && *o == ',')
				o++;
			else
				break;
		}
		/* the names declared */
		d = brace + 1;
		while (d < close) {
			const char *colon = d, *semi;
			int depth = 0;
			char q = 0;
			while (colon < close && *colon != ':')
				colon++;
			for (semi = colon; semi < close; semi++) {
				if (q) {
					if (*semi == '\\')
						semi++;
					else if (*semi == q)
						q = 0;
				} else if (*semi == '"' || *semi == '\'') {
					q = *semi;
				} else if (*semi == '(') {
					depth++;
				} else if (*semi == ')') {
					depth--;
				} else if (*semi == ';' && depth <= 0) {
					break;
				}
			}
			if (colon < close) {
				const char *n0 = d, *n1 = colon;
				while (n0 < n1 && (*n0 == ' ' || *n0 == '\t'))
					n0++;
				while (n1 > n0 && (n1[-1] == ' ' || n1[-1] == '\t'))
					n1--;
				if (n1 - n0 == 25 && strncasecmp(n0,
						"animation-timing-function", 25) == 0) {
					timed = true;
				} else if (n1 - n0 == 21 && strncasecmp(n0,
						"animation-composition", 21) == 0) {
					/* (a keyframe's composite, read here:
					 * libcss has no such property) */
					const char *v0 = colon + 1;
					while (v0 < semi && (*v0 == ' ' || *v0 == '\t'))
						v0++;
					comp = strncasecmp(v0, "add", 3) == 0 ? 1 :
						strncasecmp(v0, "accumulate", 10) == 0 ? 2 :
						strncasecmp(v0, "replace", 7) == 0 ? 0 : -1;
				} else
					mask |= mask_of(n0, n1 - n0);
			}
			d = semi < close ? semi + 1 : close;
		}
		if (mask != 0 && noff > 0 && (r = keyframe_style(c, node,
				brace + 1, close - (brace + 1))) != NULL) {
			const css_computed_style *ks =
				r->styles[CSS_PSEUDO_ELEMENT_NONE];
			struct easing e, *ep = NULL;
			if (timed) {
				lwc_string *tf = NULL;
				css_computed_animation_timing_function(ks, &tf);
				easing_parse(list_item(tf, 0, "c0.25,0.1,0.25,1;"), &e);
				ep = &e;
			}
			for (int p = 0; p < NPROPS; p++) {
				css_animated_value v;
				if ((mask & BIT(p)) == 0 || !v_get(ks, p, &v))
					continue;
				for (int k = 0; k < noff; k++)
					if (offs[k] >= 0 && offs[k] <= 1)
						track_put(an, p, offs[k], &v, ep, comp);
				v_unref(&v);
			}
			css_select_results_destroy(r);
		}
		s = close < end ? close + 1 : end;
	}
	return true;
}

/* A keyframe's value as it is mixed: the final keyframe's accumulated onto it
 * for each iteration past the first (iterationComposite: accumulate), then
 * composited with the underlying value by its composite (or the effect's);
 * a neutral keyframe (one the effect lacks at 0 or 1) is the underlying
 * value. Into out, referenced. */
static void key_value(const struct vctx *x, const struct anim_an *an, int p,
		const struct kpoint *kp, bool neutral, const css_animated_value *under,
		const css_animated_value *final, double iter, css_animated_value *out)
{
	int comp = neutral ? 0 : kp->comp >= 0 ? kp->comp : an->comp;
	*out = kp->v;
	v_ref(out);
	if (an->iter_acc && iter > 0) {
		css_animated_value v;
		v_combine(x, p, out, final, 2, iter, &v);
		v_unref(out);
		*out = v;
	}
	if (comp != 0) {
		css_animated_value v;
		v_combine(x, p, under, out, comp, 1, &v);
		v_unref(out);
		*out = v;
	}
}

/* A track's value at progress p, in its iteration iter, over the underlying
 * value (the element's own, or the effects' below this one); false if there
 * is none. */
static bool track_value(const struct vctx *x, const struct anim_an *an,
		const struct track *t, const css_animated_value *under, double p,
		double iter, css_animated_value *out)
{
	struct kpoint pts[2 + 64];
	bool neutral[2 + 64];
	int n = 0, k0, k1;
	double local = 0;
	css_animated_value ends[2];

	if (t->n == 0 || t->n > 64)
		return false;
	if (t->pt[0].off > 0) {
		pts[n].off = 0;
		pts[n].v = *under;
		pts[n].has_e = false;
		pts[n].comp = 0;
		neutral[n] = true;
		n++;
	}
	memcpy(pts + n, t->pt, t->n * sizeof *pts);
	for (int i = 0; i < t->n; i++)
		neutral[n + i] = false;
	n += t->n;
	if (t->pt[t->n - 1].off < 1) {
		pts[n].off = 1;
		pts[n].v = *under;
		pts[n].has_e = false;
		pts[n].comp = 0;
		neutral[n] = true;
		n++;
	}
	if (p <= pts[0].off) {
		k0 = k1 = 0;
	} else if (p >= pts[n - 1].off) {
		k0 = k1 = n - 1;
	} else {
		k0 = 0;
		while (k0 < n - 2 && pts[k0 + 1].off <= p)
			k0++;
		k1 = k0 + 1;
		local = (p - pts[k0].off) / (pts[k1].off - pts[k0].off);
		local = easing_at(pts[k0].has_e ? &pts[k0].e : &an->e, local);
	}
	if (an->comp == 0 && !an->iter_acc && pts[k0].comp <= 0 &&
			pts[k1].comp <= 0) {
		/* (every effect replaces: the keyframes as they are) */
		if (k0 == k1) {
			*out = pts[k0].v;
			v_ref(out);
		} else {
			v_interp(x, t->p, &pts[k0].v, &pts[k1].v, local, out);
		}
		return true;
	}
	key_value(x, an, t->p, &pts[k0], neutral[k0], under, &pts[n - 1].v,
			iter, &ends[0]);
	if (k0 == k1) {
		*out = ends[0];
		return true;
	}
	key_value(x, an, t->p, &pts[k1], neutral[k1], under, &pts[n - 1].v,
			iter, &ends[1]);
	v_interp(x, t->p, &ends[0], &ends[1], local, out);
	v_unref(&ends[0]);
	v_unref(&ends[1]);
	return true;
}

/* ---- the elements' styles, read ------------------------------------------ */

static double seconds_item(lwc_string *list, int i)
{
	return strtod(list_item(list, i, "0;"), NULL) * 1000;
}

/* How the style transitions property p; false if it does not. */
static bool tr_setting(const css_computed_style *s, int p, double *dur,
		double *delay, struct easing *e)
{
	lwc_string *props = NULL, *durs = NULL, *delays = NULL, *fns = NULL;
	int found = -1, n;
	css_computed_transition_property(s, &props);
	css_computed_transition_duration(s, &durs);
	css_computed_transition_delay(s, &delays);
	css_computed_transition_timing_function(s, &fns);
	if (durs == NULL && delays == NULL)
		return false;
	n = props != NULL ? list_count(props) : 1;
	for (int i = 0; i < n; i++) {
		const char *item = list_item(props, i, "all;");
		if (mask_of(item, item_len(item)) & BIT(p))
			found = i;
	}
	if (found < 0)
		return false;
	*dur = seconds_item(durs, found);
	*delay = seconds_item(delays, found);
	easing_parse(list_item(fns, found, "c0.25,0.1,0.25,1;"), e);
	return *dur > 0;
}

/* Whether the style asks for any transition or animation. */
static bool asks(const css_computed_style *s)
{
	lwc_string *t = NULL;
	int n;
	if (s == NULL)
		return false;
	css_computed_animation_name(s, &t);
	n = list_count(t);
	for (int i = 0; i < n; i++)
		if (!item_is(list_item(t, i, "none;"), "none"))
			return true;
	t = NULL;
	css_computed_transition_duration(s, &t);
	n = list_count(t);
	for (int i = 0; i < n; i++)
		if (strtod(list_item(t, i, "0;"), NULL) > 0)
			return true;
	return false;
}

/* ---- a node's record --------------------------------------------------- */

static struct anim_node *node_find(struct html_anim *a, dom_node *n)
{
	for (struct anim_node *e = a->nodes; e != NULL; e = e->next)
		if (e->node == n)
			return e;
	return NULL;
}

/* exported interface documented in html/anim.h */
bool html_anim_involves(html_content *c, dom_node *n,
		const css_computed_style *style)
{
	if (asks(style))
		return true;
	return c->anim != NULL && node_find(c->anim, n) != NULL;
}

static struct anim_node *node_add(struct html_anim *a, dom_node *n)
{
	struct anim_node *e = calloc(1, sizeof *e);
	if (e == NULL)
		return NULL;
	e->node = (dom_node *) dom_node_ref(n);
	e->next = a->nodes;
	a->nodes = e;
	return e;
}

/* Puts the boxes' own style back, and lets the copy go. */
static void node_unstyle(struct html_anim *a, struct anim_node *e)
{
	if (e->copy != NULL) {
		struct box *b = box_for_node(e->node);
		if (b != NULL && base_of(b) != NULL)
			boxes_set(b, e->node, e->copy, NULL,
					(css_computed_style *) base_of(b));
		dead_add(a, e->copy);
	}
	e->copy = NULL;
	e->copy_base = NULL;
	e->mask = 0;
	e->hash = 0;
}

static void node_free(struct html_anim *a, struct anim_node *e)
{
	node_unstyle(a, e);
	while (e->tr != NULL) {
		struct anim_tr *t = e->tr;
		e->tr = t->next;
		tr_free(t);
	}
	while (e->an != NULL) {
		struct anim_an *t = e->an;
		e->an = t->next;
		an_free(t);
	}
	dom_node_unref(e->node);
	free(e);
}

/* ---- the values of the moment ---------------------------------------- */

/* How far through an animation is (ms, its delay included). */
static double an_elapsed(const struct anim_an *an, double now)
{
	if (an->paused)
		return an->paused_elapsed;
	if (an->script)
		return an->base + (now - an->start) * an->rate;
	return now - an->start;
}

/* Whether an animation is moving through its keyframes (past its delay, in
 * its direction of play). */
static bool an_moving(const struct anim_an *an, double now)
{
	double el;
	if (!an->script)
		return an->start + an->delay <= now;
	el = an_elapsed(an, now);
	return an->rate > 0 ? el >= an->delay : an->rate < 0 && el > an->delay;
}

/* When an animation that is not yet moving will next do something (it
 * starts, or a reversed one comes back to its start and finishes), or -1. */
static double an_wakes(const struct anim_an *an, double now)
{
	double el;
	if (!an->script)
		return an->start + an->delay;
	el = an_elapsed(an, now);
	if (an->rate > 0 && el < an->delay)
		return now + (an->delay - el) / an->rate;
	if (an->rate < 0 && el > 0)
		return now + el / -an->rate;
	return -1;
}

/* An animation's progress through its keyframes at a time; false if it
 * has no effect then. Its events are noted. */
static bool an_progress(html_content *c, struct anim_node *e,
		struct anim_an *an, double now, double *p, double *iteration,
		bool *active)
{
	double elapsed = an_elapsed(an, now);
	double local = elapsed - an->delay;
	/* (a script's played backwards: it finishes at its start) */
	bool backwards = an->script && an->rate < 0;
	double total = an->duration <= 0 ? 0 : an->duration * an->iterations;
	double overall, iter, frac;
	bool reverse;
	const char *name = lwc_string_data(an->name);
	size_t nlen = lwc_string_length(an->name);

	*active = false;
	if (local < 0) {
		if (!an->paused)
			*active = true;
		if (backwards && elapsed <= 0 && !an->ended) {
			an->ended = true;
			event_add(c, e->node, "ossys-finish", name, nlen, 0);
		}
		if (an->fill != 2 && an->fill != 3)
			return false;
		overall = an->istart;
	} else if (an->duration <= 0 || local >= total) {
		if (!an->started) {
			an->started = true;
			if (!an->script)
				event_add(c, e->node, "animationstart", name,
						nlen, 0);
		}
		if (!an->ended && !backwards) {
			an->ended = true;
			/* (a script's: its Animation finishes) */
			event_add(c, e->node, an->script ? "ossys-finish" :
					"animationend", name, nlen,
					isfinite(total) ? total : 0);
		}
		if (an->fill != 1 && an->fill != 3)
			return false;
		overall = (isfinite(an->iterations) ? an->iterations : 0) +
				an->istart;
	} else {
		if (!an->paused)
			*active = true;
		if (!an->started) {
			an->started = true;
			if (!an->script)
				event_add(c, e->node, "animationstart", name,
						nlen, 0);
		}
		overall = local / an->duration + an->istart;
		if (floor(overall) > an->iteration) {
			an->iteration = floor(overall);
			if (!an->script)
				event_add(c, e->node, "animationiteration",
						name, nlen,
						an->iteration * an->duration);
		}
	}
	iter = floor(overall);
	frac = overall - iter;
	if (frac == 0 && overall > 0 && (local >= total || an->duration <= 0)) {
		/* (the end of the last iteration) */
		iter -= 1;
		frac = 1;
	}
	reverse = an->direction == 1 ||
		(an->direction == 2 && fmod(iter, 2) == 1) ||
		(an->direction == 3 && fmod(iter, 2) == 0);
	*p = reverse ? 1 - frac : frac;
	*iteration = iter > 0 ? iter : 0;
	return true;
}

/* Works out and sets the element's values of the moment; whether anything
 * still runs. *changed: what changed (BIT of each property). */
static bool node_apply(html_content *c, struct anim_node *e, double now,
		pmask *changed, bool *redraw)
{
	struct html_anim *a = c->anim;
	struct box *b = box_for_node(e->node);
	const css_computed_style *base = base_of(b);
	css_animated_value vals[NPROPS];
	pmask mask = 0;
	bool active = false;
	uint32_t hash = 2166136261u;
	struct vctx x;

	*changed = 0;
	*redraw = false;
	if (base == NULL)
		return false;
	x.unit = &c->unit_len_ctx;
	x.style = base;
	x.w = b->border[LEFT].width + b->padding[LEFT] + b->width +
		b->padding[RIGHT] + b->border[RIGHT].width;
	x.h = b->border[TOP].width + b->padding[TOP] + b->height +
		b->padding[BOTTOM] + b->border[BOTTOM].width;

	/* animations, then transitions (which win) */
	for (struct anim_an *an = e->an; an != NULL; an = an->next) {
		double p, iter;
		bool on;
		if (an->ntracks == 0)
			continue;
		if (!an_progress(c, e, an, now, &p, &iter, &on)) {
			active |= on;
			continue;
		}
		active |= on;
		for (int i = 0; i < an->ntracks; i++) {
			int pr = an->tracks[i].p;
			css_animated_value v, own;
			bool ok;
			/* (the value underneath: the effects' before this one,
			 * or the element's own) */
			if (mask & BIT(pr)) {
				ok = track_value(&x, an, &an->tracks[i], &vals[pr], p,
						iter, &v);
			} else {
				if (!v_get(base, pr, &own))
					continue;
				ok = track_value(&x, an, &an->tracks[i], &own, p,
						iter, &v);
				v_unref(&own);
			}
			if (!ok)
				continue;
			if (mask & BIT(pr))
				v_unref(&vals[pr]);
			vals[pr] = v;
			mask |= BIT(pr);
		}
	}
	for (struct anim_tr **tp = &e->tr; *tp != NULL; ) {
		struct anim_tr *t = *tp;
		double p;
		css_animated_value v;
		if (now >= t->start && !t->started) {
			t->started = true;
			event_add(c, e->node, "transitionstart",
					aprops[t->p].name, strlen(aprops[t->p].name), 0);
		}
		if (now >= t->start + t->duration) {
			event_add(c, e->node, "transitionend", aprops[t->p].name,
					strlen(aprops[t->p].name), t->duration);
			*tp = t->next;
			tr_free(t);
			continue;
		}
		p = now <= t->start ? 0 : (now - t->start) / t->duration;
		v_interp(&x, t->p, &t->from, &t->to, easing_at(&t->e, p), &v);
		if (mask & BIT(t->p))
			v_unref(&vals[t->p]);
		vals[t->p] = v;
		mask |= BIT(t->p);
		active = true;
		tp = &t->next;
	}

	for (int p = 0; p < NPROPS; p++) {
		if ((mask & BIT(p)) == 0)
			continue;
		hash = (hash ^ (uint32_t) p) * 16777619u;
		hash = (hash ^ vals[p].type) * 16777619u;
		hash = (hash ^ vals[p].color) * 16777619u;
		hash = (hash ^ (uint32_t) vals[p].length) * 16777619u;
		hash = (hash ^ (uint32_t) vals[p].unit) * 16777619u;
		hash = (hash ^ (uint32_t) (uintptr_t) vals[p].text) * 16777619u;
	}

	if (mask == 0) {
		if (e->copy != NULL) {
			*changed = e->mask;
			*redraw = true;
			if ((e->mask & LAYOUT_MASK) == 0 && e->drawn)
				content__request_redraw(&c->base, e->x0, e->y0,
						e->x1 - e->x0, e->y1 - e->y0);
			node_unstyle(a, e);
		}
		return active;
	}

	if (e->copy != NULL && e->copy_base == base && e->mask == mask &&
			e->hash == hash) {
		/* (nothing changed) */
		for (int p = 0; p < NPROPS; p++)
			if (mask & BIT(p))
				v_unref(&vals[p]);
		return active;
	}

	if (e->copy == NULL || e->copy_base != base) {
		css_computed_style *copy = NULL;
		if (css_computed_style_animated_copy(base, &copy) != CSS_OK) {
			for (int p = 0; p < NPROPS; p++)
				if (mask & BIT(p))
					v_unref(&vals[p]);
			return active;
		}
		boxes_set(b, e->node, base, e->copy, copy);
		dead_add(a, e->copy);
		e->copy = copy;
		e->copy_base = base;
		*changed = mask | e->mask;
	} else {
		/* properties no longer set: back to the element's own */
		for (int p = 0; p < NPROPS; p++) {
			if ((e->mask & BIT(p)) && !(mask & BIT(p))) {
				css_animated_value v;
				if (v_get(base, p, &v)) {
					css_computed_style_set_animated(e->copy,
							aprops[p].prop, &v);
					v_unref(&v);
				}
			}
		}
		*changed = mask | e->mask;
	}
	for (int p = 0; p < NPROPS; p++) {
		if ((mask & BIT(p)) == 0)
			continue;
		css_computed_style_set_animated(e->copy, aprops[p].prop, &vals[p]);
		v_unref(&vals[p]);
	}
	e->mask = mask;
	e->hash = hash;
	*redraw = true;
	return active;
}

/* ---- the tick ------------------------------------------------------------ */

static void anim_schedule(html_content *c, int ms)
{
	struct html_anim *a = c->anim;
	if (a->scheduled)
		guit->misc->schedule(-1, anim_tick, c);
	a->scheduled = true;
	guit->misc->schedule(ms < 0 ? 0 : ms, anim_tick, c);
}

/* The time to the next thing an element's animations or transitions do
 * (when nothing is under way); -1 for none. */
static double next_start(struct anim_node *e, double now)
{
	double next = -1;
	for (struct anim_tr *t = e->tr; t != NULL; t = t->next)
		if (t->start > now && (next < 0 || t->start - now < next))
			next = t->start - now;
	for (struct anim_an *an = e->an; an != NULL; an = an->next) {
		double at = an_wakes(an, now);
		if (!an->paused && an->ntracks > 0 && at > now &&
				(next < 0 || at - now < next))
			next = at - now;
	}
	return next;
}

static void anim_run(html_content *c, bool laid_out)
{
	struct html_anim *a = c->anim;
	double now = now_ms(), wait = -1;
	bool any = false, layout = false;

	for (struct anim_node **ep = &a->nodes; *ep != NULL; ) {
		struct anim_node *e = *ep;
		pmask changed;
		bool redraw, on;
		struct box *b = box_for_node(e->node);
		int x0, y0, x1, y1;

		if (b == NULL || base_of(b) == NULL) {
			*ep = e->next;
			node_free(a, e);
			continue;
		}
		on = node_apply(c, e, now, &changed, &redraw);
		if (on) {
			bool moving = false;
			for (struct anim_tr *t = e->tr; t != NULL; t = t->next)
				if (t->start <= now)
					moving = true;
			for (struct anim_an *an = e->an; an != NULL; an = an->next)
				if (!an->paused && !an->ended && an->ntracks > 0 &&
						an_moving(an, now))
					moving = true;
			if (moving) {
				any = true;
			} else {
				double n = next_start(e, now);
				if (n >= 0 && (wait < 0 || n < wait))
					wait = n;
			}
		}
		if (redraw && laid_out) {
			if (changed & LAYOUT_MASK) {
				layout = true;
			} else if (e->copy != NULL || e->drawn) {
				area_of(c, b, &x0, &y0, &x1, &y1);
				if (e->drawn) {
					if (e->x0 < x0) x0 = e->x0;
					if (e->y0 < y0) y0 = e->y0;
					if (e->x1 > x1) x1 = e->x1;
					if (e->y1 > y1) y1 = e->y1;
				}
				content__request_redraw(&c->base, x0, y0,
						x1 - x0, y1 - y0);
			}
		}
		if (e->copy != NULL && laid_out) {
			area_of(c, b, &e->x0, &e->y0, &e->x1, &e->y1);
			e->drawn = true;
		} else {
			e->drawn = false;
		}
		/* (an element with nothing left to do is forgotten, unless an
		 * animation's name holds it: it must not start again) */
		if (!on && e->copy == NULL && e->tr == NULL && e->an == NULL) {
			*ep = e->next;
			node_free(a, e);
			continue;
		}
		ep = &e->next;
	}

	if (layout && laid_out &&
			(c->base.status == CONTENT_STATUS_READY ||
			 c->base.status == CONTENT_STATUS_DONE)) {
		double t0 = now_ms();
		content__reformat(&c->base, false, c->base.available_width,
				c->base.available_height);
		a->reformat_ms = now_ms() - t0;
		a->last_layout = now;
	}
	if (any) {
		/* (about sixty times a second; slower when laying the page out
		 * takes longer) */
		int ms = 16;
		if (layout && a->reformat_ms * 2 > ms)
			ms = a->reformat_ms * 2 > 200 ? 200 : (int) (a->reformat_ms * 2);
		anim_schedule(c, ms);
	} else if (wait >= 0) {
		anim_schedule(c, (int) ceil(wait));
	} else if (a->events != NULL) {
		anim_schedule(c, 0);
	}
}

static void anim_tick(void *p)
{
	html_content *c = p;
	struct html_anim *a = c->anim;
	if (a == NULL)
		return;
	a->scheduled = false;
	/* (not while a new box tree is being built or the page laid out) */
	if (c->box_conversion_context != NULL || c->reflowing ||
			c->base.locked || c->layout == NULL) {
		anim_schedule(c, 16);
		return;
	}
	dead_free(a);
	/* (a tree not laid out since it was built: its boxes have no places
	 * yet; values are set, nothing is redrawn) */
	if (a->fresh && c->layout_gen != a->fresh_gen)
		a->fresh = false;
	anim_run(c, !a->fresh);
	events_flush(c);
}

/* ---- restyled ---------------------------------------------------------------- */

/* The boxes of the tree being replaced, by their elements. */
struct oldmap {
	struct box **slot;
	size_t size;
};

static void oldmap_put(struct oldmap *m, struct box *b)
{
	size_t i = ((uintptr_t) b->node >> 4) & (m->size - 1);
	while (m->slot[i] != NULL) {
		if (m->slot[i]->node == b->node)
			return;
		i = (i + 1) & (m->size - 1);
	}
	m->slot[i] = b;
}

static struct box *oldmap_get(const struct oldmap *m, dom_node *n)
{
	size_t i;
	if (m->slot == NULL)
		return NULL;
	i = ((uintptr_t) n >> 4) & (m->size - 1);
	while (m->slot[i] != NULL) {
		if (m->slot[i]->node == n)
			return m->slot[i];
		i = (i + 1) & (m->size - 1);
	}
	return NULL;
}

static size_t tree_count(struct box *b)
{
	size_t n = 0;
	for (; b != NULL; b = b->next) {
		if (b->node != NULL && b->styles != NULL)
			n++;
		n += tree_count(b->children);
	}
	return n;
}

static void oldmap_fill(struct oldmap *m, struct box *b)
{
	for (; b != NULL; b = b->next) {
		if (b->node != NULL && b->styles != NULL)
			oldmap_put(m, b);
		oldmap_fill(m, b->children);
	}
}

/* Whether the tree asks for any transition or animation. */
static bool tree_asks(struct box *b)
{
	for (; b != NULL; b = b->next) {
		if (b->node != NULL && b->styles != NULL &&
				asks(base_of(b)))
			return true;
		if (tree_asks(b->children))
			return true;
	}
	return false;
}

static int keyword_item(lwc_string *list, int i, const char *const *words,
		int dflt)
{
	const char *item = list_item(list, i, NULL);
	if (item == NULL)
		return dflt;
	for (int k = 0; words[k] != NULL; k++)
		if (item_is(item, words[k]))
			return k;
	return dflt;
}

/* Starts, changes and stops the element's animations as its style says. */
static void restyle_animations(html_content *c, struct anim_node *e,
		const css_computed_style *s, double now)
{
	static const char *const directions[] = { "normal", "reverse",
		"alternate", "alternate-reverse", NULL };
	static const char *const fills[] = { "none", "forwards", "backwards",
		"both", NULL };
	static const char *const plays[] = { "running", "paused", NULL };
	lwc_string *names = NULL, *durs = NULL, *delays = NULL, *fns = NULL,
		*counts = NULL, *dirs = NULL, *fillm = NULL, *play = NULL;
	int n;

	css_computed_animation_name(s, &names);
	css_computed_animation_duration(s, &durs);
	css_computed_animation_delay(s, &delays);
	css_computed_animation_timing_function(s, &fns);
	css_computed_animation_iteration_count(s, &counts);
	css_computed_animation_direction(s, &dirs);
	css_computed_animation_fill_mode(s, &fillm);
	css_computed_animation_play_state(s, &play);
	n = list_count(names);

	for (struct anim_an *an = e->an; an != NULL; an = an->next)
		an->used = an->script != 0;
	for (int i = 0; i < n; i++) {
		const char *item = list_item(names, i, "none;");
		size_t len = item_len(item);
		struct anim_an *an = NULL;
		const char *count;
		bool paused;
		if (item_is(item, "none"))
			continue;
		for (struct anim_an *x = e->an; x != NULL; x = x->next) {
			if (!x->used && !x->script &&
					lwc_string_length(x->name) == len &&
					memcmp(lwc_string_data(x->name), item, len) == 0) {
				an = x;
				break;
			}
		}
		if (an == NULL) {
			an = calloc(1, sizeof *an);
			if (an == NULL)
				continue;
			if (lwc_intern_string(item, len, &an->name) != lwc_error_ok) {
				free(an);
				continue;
			}
			an->start = now;
			an->iteration = 0;
			if (!keyframes_read(c, e->node, an)) {
				/* (no @keyframes of that name: it does
				 * nothing, and tells nothing) */
				an->ntracks = 0;
			}
			{
				struct anim_an **end = &e->an;
				while (*end != NULL)
					end = &(*end)->next;
				*end = an;
			}
		}
		an->used = true;
		an->index = i;
		an->duration = seconds_item(durs, i);
		an->delay = seconds_item(delays, i);
		easing_parse(list_item(fns, i, "c0.25,0.1,0.25,1;"), &an->e);
		count = list_item(counts, i, "1;");
		an->iterations = item_is(count, "inf") ? INFINITY : strtod(count, NULL);
		an->direction = keyword_item(dirs, i, directions, 0);
		an->fill = keyword_item(fillm, i, fills, 0);
		paused = keyword_item(play, i, plays, 0) == 1;
		if (paused && !an->paused) {
			an->paused = true;
			an->paused_elapsed = now - an->start;
		} else if (!paused && an->paused) {
			an->paused = false;
			an->start = now - an->paused_elapsed;
		}
	}
	for (struct anim_an **ap = &e->an; *ap != NULL; ) {
		struct anim_an *an = *ap;
		if (!an->used) {
			if (an->started && !an->ended && an->ntracks > 0)
				event_add(c, e->node, "animationcancel",
						lwc_string_data(an->name),
						lwc_string_length(an->name), 0);
			*ap = an->next;
			an_free(an);
			continue;
		}
		ap = &an->next;
	}
}

/* Starts, changes and stops the element's transitions: what its style was
 * (old, or NULL) and is now. */
static void restyle_transitions(html_content *c, struct anim_node *e,
		struct box *b, const css_computed_style *old,
		const css_computed_style *s, double now)
{
	struct vctx x;
	x.unit = &c->unit_len_ctx;
	x.style = s;
	x.w = x.h = 0;
	if (b != NULL) {
		x.w = b->padding[LEFT] + b->width + b->padding[RIGHT];
		x.h = b->padding[TOP] + b->height + b->padding[BOTTOM];
	}
	for (int p = 0; p < NPROPS; p++) {
		struct anim_tr **tp = &e->tr, *t;
		double dur, delay;
		struct easing ease;
		css_animated_value nv, ov;
		bool set = tr_setting(s, p, &dur, &delay, &ease);

		while (*tp != NULL && (*tp)->p != p)
			tp = &(*tp)->next;
		t = *tp;
		if (!set) {
			if (t != NULL) {
				event_add(c, e->node, "transitioncancel",
						aprops[p].name, strlen(aprops[p].name), 0);
				*tp = t->next;
				tr_free(t);
			}
			continue;
		}
		if (!v_get(s, p, &nv))
			continue;
		if (t != NULL) {
			double tp01;
			if (v_equal(p, &nv, &t->to)) {
				v_unref(&nv);
				continue;
			}
			/* from where it has got to */
			tp01 = now <= t->start ? 0 : (now - t->start) / t->duration;
			if (tp01 > 1)
				tp01 = 1;
			v_interp(&x, p, &t->from, &t->to, easing_at(&t->e, tp01), &ov);
			*tp = t->next;
			tr_free(t);
		} else {
			if (old == NULL || !v_get(old, p, &ov)) {
				v_unref(&nv);
				continue;
			}
		}
		if (v_equal(p, &ov, &nv) || !v_interpolable(&x, p, &ov, &nv)) {
			v_unref(&ov);
			v_unref(&nv);
			continue;
		}
		t = calloc(1, sizeof *t);
		if (t == NULL) {
			v_unref(&ov);
			v_unref(&nv);
			continue;
		}
		t->p = p;
		t->from = ov;
		t->to = nv;
		t->start = now + delay;
		t->duration = dur;
		t->e = ease;
		t->next = e->tr;
		e->tr = t;
		event_add(c, e->node, "transitionrun", aprops[p].name,
				strlen(aprops[p].name), 0);
	}
}

static void restyle_tree(html_content *c, struct box *b,
		const struct oldmap *old, double now)
{
	for (; b != NULL; b = b->next) {
		if (b->node != NULL && b->styles != NULL &&
				box_for_node(b->node) == b) {
			const css_computed_style *s = base_of(b);
			struct anim_node *e = node_find(c->anim, b->node);
			bool want = asks(s);
			if (e == NULL && want)
				e = node_add(c->anim, b->node);
			if (e != NULL) {
				struct box *ob = oldmap_get(old, b->node);
				e->seen = true;
				/* (the copy was of the old tree's style) */
				e->copy_base = NULL;
				restyle_animations(c, e, s, now);
				restyle_transitions(c, e, b,
						ob != NULL ? base_of(ob) : NULL, s, now);
			}
		}
		restyle_tree(c, b->children, old, now);
	}
}

/* exported interface documented in html/anim.h */
void html_anim_restyled(html_content *c, struct box *old)
{
	struct html_anim *a = c->anim;
	struct oldmap map = { NULL, 0 };
	double now;

	/* (Nothing asks for any: nothing to do, and nothing done.) */
	if (a == NULL) {
		if (c->layout == NULL || !tree_asks(c->layout))
			return;
		a = c->anim = calloc(1, sizeof *a);
		if (a == NULL)
			return;
		a->events_end = &a->events;
	}
	now = now_ms();
	if (old != NULL) {
		size_t n = tree_count(old), size = 64;
		while (size < n * 2)
			size *= 2;
		map.slot = calloc(size, sizeof *map.slot);
		map.size = size;
		if (map.slot != NULL)
			oldmap_fill(&map, old);
	}
	for (struct anim_node *e = a->nodes; e != NULL; e = e->next) {
		e->seen = false;
		/* (the copy is the old tree's: the new tree has its own
		 * styles, which the old copy is not given back to) */
		if (e->copy != NULL)
			dead_add(a, e->copy);
		e->copy = NULL;
		e->copy_base = NULL;
		e->mask = 0;
		e->hash = 0;
	}
	restyle_tree(c, c->layout, &map, now);
	free(map.slot);
	for (struct anim_node **ep = &a->nodes; *ep != NULL; ) {
		struct anim_node *e = *ep;
		if (!e->seen) {
			/* (no box now: what ran on it is cancelled) */
			for (struct anim_an *an = e->an; an != NULL; an = an->next)
				if (an->script)
					event_add(c, e->node, "ossys-cancel",
							lwc_string_data(an->name),
							lwc_string_length(an->name), 0);
				else if (an->started && !an->ended &&
						an->ntracks > 0)
					event_add(c, e->node, "animationcancel",
							lwc_string_data(an->name),
							lwc_string_length(an->name), 0);
			*ep = e->next;
			e->copy = NULL;
			node_free(a, e);
			continue;
		}
		/* (the old tree's area is not where to redraw: the page is
		 * drawn again whole after this) */
		e->drawn = false;
		ep = &e->next;
	}
	/* the values of the moment, before the tree is laid out */
	a->fresh = true;
	a->fresh_gen = c->layout_gen;
	anim_run(c, false);
	if (a->events != NULL && !a->scheduled)
		anim_schedule(c, 0);
}

/* Whether a node is under (or is) another in the DOM. */
static bool node_within(dom_node *n, dom_node *top)
{
	dom_node *p = n != NULL ? dom_node_ref(n) : NULL;
	while (p != NULL) {
		dom_node *up = NULL;
		if (p == top) {
			dom_node_unref(p);
			return true;
		}
		dom_node_get_parent_node(p, &up);
		dom_node_unref(p);
		p = up;
	}
	return false;
}

/* exported interface documented in html/anim.h */
void html_anim_restyled_part(html_content *c, struct box *old,
		struct box *now)
{
	struct html_anim *a = c->anim;
	struct oldmap map = { NULL, 0 };
	double now_t;
	bool any = false;

	if (now == NULL || now->node == NULL)
		return;
	if (a == NULL) {
		struct box *save = now->next;
		bool want;
		now->next = NULL;
		want = tree_asks(now);
		now->next = save;
		if (!want)
			return;
		a = c->anim = calloc(1, sizeof *a);
		if (a == NULL)
			return;
		a->events_end = &a->events;
	}
	now_t = now_ms();
	if (old != NULL) {
		struct box *save = old->next;
		size_t n, size = 64;
		old->next = NULL;
		n = tree_count(old);
		while (size < n * 2)
			size *= 2;
		map.slot = calloc(size, sizeof *map.slot);
		map.size = size;
		if (map.slot != NULL)
			oldmap_fill(&map, old);
		old->next = save;
	}
	/* (only the elements of the part: those under it now, and those
	 * that were and have gone) */
	for (struct anim_node *e = a->nodes; e != NULL; e = e->next) {
		e->part = oldmap_get(&map, e->node) != NULL ||
				node_within(e->node, now->node);
		if (!e->part)
			continue;
		any = true;
		e->seen = false;
		if (e->copy != NULL)
			dead_add(a, e->copy);
		e->copy = NULL;
		e->copy_base = NULL;
		e->mask = 0;
		e->hash = 0;
	}
	{
		struct box *save = now->next;
		now->next = NULL;
		restyle_tree(c, now, &map, now_t);
		now->next = save;
	}
	free(map.slot);
	for (struct anim_node **ep = &a->nodes; *ep != NULL; ) {
		struct anim_node *e = *ep;
		if (!e->part && !e->seen) {
			/* (new in the part: restyle_tree found it) */
			ep = &e->next;
			continue;
		}
		if (e->part && !e->seen) {
			for (struct anim_an *an = e->an; an != NULL; an = an->next)
				if (an->script)
					event_add(c, e->node, "ossys-cancel",
							lwc_string_data(an->name),
							lwc_string_length(an->name), 0);
				else if (an->started && !an->ended &&
						an->ntracks > 0)
					event_add(c, e->node, "animationcancel",
							lwc_string_data(an->name),
							lwc_string_length(an->name), 0);
			*ep = e->next;
			e->copy = NULL;
			node_free(a, e);
			continue;
		}
		if (e->part)
			e->drawn = false;
		e->part = false;
		ep = &e->next;
	}
	(void) any;
	a->fresh = true;
	a->fresh_gen = c->layout_gen;
	anim_run(c, false);
	if (a->events != NULL && !a->scheduled)
		anim_schedule(c, 0);
}

/* exported interface documented in html/anim.h */
/* ---- a script's animations (Element.animate) --------------------------------- */

/* (A script's change shows at once, as its next question of style would
 * find it; what it tells is told at the tick.) */
static void script_now(html_content *c)
{
	struct html_anim *a = c->anim;
	if (a == NULL || c->box_conversion_context != NULL || c->reflowing ||
			c->base.locked || c->layout == NULL)
		return;
	anim_run(c, !a->fresh);
	if (!a->scheduled)
		anim_schedule(c, 0);
}

static struct anim_an *script_find(struct anim_node *e, int id)
{
	for (struct anim_an *an = e != NULL ? e->an : NULL; an != NULL;
			an = an->next)
		if (an->script == id)
			return an;
	return NULL;
}

/* exported interface documented in html/anim.h */
void html_anim_script_cancel(html_content *c, dom_node *node, int id)
{
	struct anim_node *e = c->anim != NULL ? node_find(c->anim, node) : NULL;
	if (e == NULL)
		return;
	for (struct anim_an **ap = &e->an; *ap != NULL; ap = &(*ap)->next) {
		if ((*ap)->script == id) {
			struct anim_an *an = *ap;
			*ap = an->next;
			an_free(an);
			script_now(c);
			return;
		}
	}
}

/* exported interface documented in html/anim.h */
bool html_anim_script_play(html_content *c, dom_node *node, int id,
		const char *keyframes, const char *easing, double duration,
		double delay, double iterations, int direction, int fill,
		double current, double rate, double istart, int composite)
{
	struct html_anim *a = c->anim;
	struct box *b = box_for_node(node);
	struct anim_node *e;
	struct anim_an *an, **end = NULL;
	char name[24];
	double now = now_ms();
	if (b == NULL || base_of(b) == NULL || id <= 0 || keyframes == NULL)
		return false;
	if (a == NULL) {
		a = c->anim = calloc(1, sizeof *a);
		if (a == NULL)
			return false;
		a->events_end = &a->events;
	}
	e = node_find(a, node);
	if (e == NULL && (e = node_add(a, node)) == NULL)
		return false;
	e->seen = true;
	/* (one of that number already: replaced, where it was, so that the
	 * order effects are composited in is kept) */
	for (struct anim_an **ap = &e->an; *ap != NULL; ap = &(*ap)->next) {
		if ((*ap)->script == id) {
			struct anim_an *was = *ap;
			*ap = was->next;
			an_free(was);
			end = ap;
			break;
		}
	}
	an = calloc(1, sizeof *an);
	if (an == NULL)
		return false;
	snprintf(name, sizeof name, "%d", id);
	if (lwc_intern_string(name, strlen(name), &an->name) != lwc_error_ok ||
			lwc_intern_string(keyframes, strlen(keyframes),
			&an->text) != lwc_error_ok) {
		an_free(an);
		return false;
	}
	an->script = id;
	an->used = true;
	an->duration = duration > 0 ? duration : 0;
	an->delay = delay;
	an->iterations = iterations < 0 ? INFINITY : iterations;
	an->direction = direction;
	an->fill = fill;
	an->start = now;
	an->base = current;
	an->rate = isfinite(rate) ? rate : 1;
	an->istart = isfinite(istart) && istart > 0 ? istart : 0;
	an->comp = (composite & 3) <= 2 ? composite & 3 : 0;
	an->iter_acc = (composite & 4) != 0;
	/* (linear unless it says otherwise; read as
	 * animation-timing-function is) */
	easing_parse("l;", &an->e);
	if (easing != NULL && easing[0] != 0 && strcmp(easing, "linear") != 0) {
		char decl[256];
		css_select_results *r;
		int len = snprintf(decl, sizeof decl,
				"animation-timing-function: %s", easing);
		if (len > 0 && len < (int) sizeof decl && (r = keyframe_style(c,
				node, decl, len)) != NULL) {
			lwc_string *tf = NULL;
			css_computed_animation_timing_function(
					r->styles[CSS_PSEUDO_ELEMENT_NONE], &tf);
			easing_parse(list_item(tf, 0, "l;"), &an->e);
			css_select_results_destroy(r);
		}
	}
	keyframes_read(c, node, an);
	if (end == NULL)
		for (end = &e->an; *end != NULL; end = &(*end)->next)
			;
	an->next = *end;
	*end = an;
	script_now(c);
	return true;
}

/* exported interface documented in html/anim.h */
bool html_anim_script_pause(html_content *c, dom_node *node, int id,
		bool pause, double *current)
{
	struct anim_an *an = c->anim != NULL ?
			script_find(node_find(c->anim, node), id) : NULL;
	double now = now_ms();
	if (an == NULL)
		return false;
	if (pause && !an->paused) {
		an->paused_elapsed = an_elapsed(an, now);
		an->paused = true;
	} else if (!pause && an->paused) {
		an->paused = false;
		an->base = an->paused_elapsed;
		an->start = now;
	}
	*current = an_elapsed(an, now);
	script_now(c);
	return true;
}

bool html_anim_in_place(html_content *c)
{
	struct html_anim *a = c->anim;
	if (a == NULL)
		return false;
	for (struct anim_node *e = a->nodes; e != NULL; e = e->next)
		if (e->copy != NULL)
			return true;
	return false;
}

/* exported interface documented in html/anim.h */
void html_anim_destroy(html_content *c)
{
	struct html_anim *a = c->anim;
	if (a == NULL)
		return;
	if (a->scheduled)
		guit->misc->schedule(-1, anim_tick, c);
	while (a->nodes != NULL) {
		struct anim_node *e = a->nodes;
		a->nodes = e->next;
		/* (the boxes go with the document: their styles are not put
		 * back) */
		dead_add(a, e->copy);
		e->copy = NULL;
		node_free(a, e);
	}
	while (a->events != NULL) {
		struct anim_event *ev = a->events;
		a->events = ev->next;
		dom_node_unref(ev->node);
		free(ev);
	}
	dead_free(a);
	free(a->dead);
	free(a);
	c->anim = NULL;
}
