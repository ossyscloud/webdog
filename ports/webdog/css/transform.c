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
 * CSS transform (OSSys): see transform.h.
 *
 * The text, as libcss keeps it (its parse/properties/webprops.c): functions
 * one after another, each ended by ";": "t<x>,<y>" (a length being
 * <value>:<css_unit>), "s<x>,<y>", "r<degrees>", "k<x degrees>,<y degrees>",
 * "m<a>,<b>,<c>,<d>,<e>,<f>".
 */

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "css/utils.h"
#include "html/box.h"
#include "html/transform.h"

/* r = a b (b applied first) */
static void multiply(const float a[6], const float b[6], float r[6])
{
	float t[6];
	t[0] = a[0] * b[0] + a[2] * b[1];
	t[1] = a[1] * b[0] + a[3] * b[1];
	t[2] = a[0] * b[2] + a[2] * b[3];
	t[3] = a[1] * b[2] + a[3] * b[3];
	t[4] = a[0] * b[4] + a[2] * b[5] + a[4];
	t[5] = a[1] * b[4] + a[3] * b[5] + a[5];
	memcpy(r, t, sizeof t);
}

/* A length (<value>:<css_unit>), in page pixels, a percentage of ref. */
static float length(const css_unit_ctx *ctx, const css_computed_style *style,
		const char **s, int ref)
{
	char *end;
	double v = strtod(*s, &end);
	long unit = 0;
	css_unit u;
	if (*end == ':')
		unit = strtol(end + 1, &end, 10);
	*s = end;
	u = (css_unit) unit;
	if (u == CSS_UNIT_PCT)
		return v * ref / 100;
	if (u == CSS_UNIT_CALC)
		return FIXTOFLT(css_unit_calc2device_px(style, ctx,
				(css_fixed) v, INTTOFIX(ref)));
	return FIXTOFLT(css_unit_len2device_px(style, ctx, FLTTOFIX(v), u));
}

static float number(const char **s)
{
	char *end;
	double v = strtod(*s, &end);
	*s = end;
	if (**s == ',')
		(*s)++;
	return v;
}

/* exported function documented in html/transform.h */
void html_box_transform_origin(const css_unit_ctx *unit_len_ctx,
		const struct box *box, float *ox, float *oy)
{
	css_fixed hl = INTTOFIX(50), vl = INTTOFIX(50);
	css_unit hu = CSS_UNIT_PCT, vu = CSS_UNIT_PCT;
	int bw = box->border[LEFT].width + box->padding[LEFT] + box->width +
			box->padding[RIGHT] + box->border[RIGHT].width;
	int bh = box->border[TOP].width + box->padding[TOP] + box->height +
			box->padding[BOTTOM] + box->border[BOTTOM].width;
	if (box->style == NULL || css_computed_transform_origin(box->style,
			&hl, &hu, &vl, &vu) != CSS_TRANSFORM_ORIGIN_SET) {
		hl = vl = INTTOFIX(50);
		hu = vu = CSS_UNIT_PCT;
	}
	*ox = -box->border[LEFT].width + (hu == CSS_UNIT_PCT ?
			FIXTOFLT(hl) * bw / 100 :
			ns_pct_of(unit_len_ctx, box->style, hl, hu, bw));
	*oy = -box->border[TOP].width + (vu == CSS_UNIT_PCT ?
			FIXTOFLT(vl) * bh / 100 :
			ns_pct_of(unit_len_ctx, box->style, vl, vu, bh));
}

/* exported function documented in html/transform.h */
bool html_box_transform(const css_unit_ctx *unit_len_ctx,
		const struct box *box, float m[6])
{
	lwc_string *text = NULL;
	const char *s;
	float ox, oy;
	int bw, bh;
	static const float id[6] = { 1, 0, 0, 1, 0, 0 };

	if (box->style == NULL ||
			css_computed_transform(box->style, &text) !=
			CSS_TRANSFORM_SET || text == NULL)
		return false;
	/* (the border box: its size, for percentages, and its centre) */
	bw = box->border[LEFT].width + box->padding[LEFT] + box->width +
			box->padding[RIGHT] + box->border[RIGHT].width;
	bh = box->border[TOP].width + box->padding[TOP] + box->height +
			box->padding[BOTTOM] + box->border[BOTTOM].width;
	html_box_transform_origin(unit_len_ctx, box, &ox, &oy);

	memcpy(m, id, sizeof id);
	m[4] = ox;
	m[5] = oy;
	s = lwc_string_data(text);
	while (*s) {
		float f[6] = { 1, 0, 0, 1, 0, 0 };
		char kind = *s++;
		switch (kind) {
		case 't':
			f[4] = length(unit_len_ctx, box->style, &s, bw);
			if (*s == ',')
				s++;
			f[5] = length(unit_len_ctx, box->style, &s, bh);
			break;
		case 's':
			f[0] = number(&s);
			f[3] = number(&s);
			break;
		case 'r': {
			float a = number(&s) * M_PI / 180;
			f[0] = cosf(a);
			f[1] = sinf(a);
			f[2] = -sinf(a);
			f[3] = cosf(a);
			break;
		}
		case 'k':
			f[2] = tanf(number(&s) * M_PI / 180);
			f[1] = tanf(number(&s) * M_PI / 180);
			break;
		case 'm':
			for (int i = 0; i < 6; i++)
				f[i] = number(&s);
			break;
		default:
			return false;
		}
		multiply(m, f, m);
		while (*s && *s != ';')
			s++;
		if (*s == ';')
			s++;
	}
	{
		const float back[6] = { 1, 0, 0, 1, -ox, -oy };
		multiply(m, back, m);
	}
	if (fabsf(m[0] - 1) < 1e-4f && fabsf(m[1]) < 1e-4f &&
			fabsf(m[2]) < 1e-4f && fabsf(m[3] - 1) < 1e-4f &&
			fabsf(m[4]) < 0.01f && fabsf(m[5]) < 0.01f)
		return false;
	return true;
}

/* exported function documented in html/transform.h */
bool html_transform_invert(const float m[6], float inv[6])
{
	float det = m[0] * m[3] - m[1] * m[2];
	if (fabsf(det) < 1e-6f)
		return false;
	inv[0] = m[3] / det;
	inv[1] = -m[1] / det;
	inv[2] = -m[2] / det;
	inv[3] = m[0] / det;
	inv[4] = -(inv[0] * m[4] + inv[2] * m[5]);
	inv[5] = -(inv[1] * m[4] + inv[3] * m[5]);
	return true;
}
