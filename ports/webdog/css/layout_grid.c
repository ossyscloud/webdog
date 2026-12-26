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
 * (OSSys) CSS Grid layout.
 *
 * A grid container is a box of the flex container's type (BOX_FLEX, or
 * BOX_INLINE_FLEX for inline-grid), whose display is grid: box construction
 * and normalisation make its children blocks as they do a flex container's,
 * and layout_flex() hands it here. Its templates and its items' lines come
 * from libcss as text in libcss's own form (libcss's
 * src/parse/properties/grid.c says what it is).
 *
 * What is done, after CSS Grid Layout Module Level 1: the explicit grid from
 * grid-template-columns, -rows and -areas (repeat() with a count, auto-fill
 * and auto-fit, minmax(), fit-content(), fr, min-content, max-content,
 * line names, areas' implicit names); the implicit grid with
 * grid-auto-columns and -rows; placement by line numbers (negative ones
 * too), names, spans and areas, and auto-placement by row or column, sparse
 * or dense; the track sizing algorithm (base sizes and growth limits from
 * the items' contributions, single spans and then wider ones, maximising,
 * flexible tracks against a definite or an indefinite size, stretching auto
 * tracks); gaps; justify-content and align-content; justify-self,
 * align-self and their -items, auto margins; the container's own intrinsic
 * widths; subgrid, one level deep (see "subgrids" below). Not done:
 * nested subgrids, a subgrid's own line names, masonry, baseline alignment
 * (as start), writing modes.
 */

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "utils/log.h"
#include "utils/utils.h"
#include "css/utils.h"

#include "html/box.h"
#include "html/html.h"
#include "html/private.h"
#include "html/box_inspect.h"
#include "html/layout_internal.h"
#include "html/layout_grid.h"

#define INF INT_MAX
#define MOST_TRACKS 10000
#define MOST_NAMES 256

enum sizing {
	SZ_FIXED,	/* a length: val */
	SZ_PCT,		/* a percentage (or calc() with one): len, unit */
	SZ_FLEX,	/* fr: flex */
	SZ_AUTO,
	SZ_MIN,		/* min-content */
	SZ_MAX,		/* max-content */
	SZ_FIT		/* fit-content(): its limit as FIXED or PCT in val/len */
};

struct sizing_fn {
	enum sizing kind;
	int val;
	css_fixed len;
	css_unit unit;
	float flex;
	bool fit_pct;
};

struct track {
	struct sizing_fn min, max;
	int base;
	int limit;	/* INF: infinite */
	int pos;
	bool repeat_fit;	/* of an auto-fit repeat: collapsed when empty */
	bool used;
};

/* A name for a line. */
struct line_name {
	const char *p;
	size_t len;
	int line;	/* 0-based line of the explicit grid */
};

struct axis {
	struct track *t;
	int n;		/* tracks, implicit ones included */
	int alloc;
	int offset;	/* implicit tracks before the explicit grid */
	int explicit_n;
	struct line_name names[MOST_NAMES];
	int n_names;
	/* grid-auto-columns or -rows */
	struct sizing_fn auto_min[16], auto_max[16];
	int n_auto;
	int gap;
	int avail;	/* definite size, or AUTO */
	bool subgrid;	/* grid-template-*: subgrid */
};

struct item {
	struct box *box;
	int span_set[2];		/* (computing placement) */
	int start[2], span[2];		/* 0-based track, in each axis */
	bool definite[2];
	int min_c[2], max_c[2];		/* contributions, outer */
	int order;
	int index;
	/* (a subgrid's item, standing in its parent's grid for track sizing
	 * only: sub is the subgrid's item's index; counts, in each axis,
	 * whether the subgrid is one in it, so that the item's size counts) */
	bool virt, counts[2];
	int sub;
	/* (a subgrid: which axes) */
	bool subgrid[2];
};

struct grid {
	html_content *content;
	const css_unit_ctx *ctx;
	struct box *box;
	struct axis ax[2];	/* 0 columns, 1 rows */
	struct item *items;
	int n_items;
	bool column_flow, dense;
	/* areas */
	const char *areas;
	int area_rows, area_cols;
	int pushed;	/* subgrids' entries this grid made */
};

/* ---- subgrids ------------------------------------------------------------------
 *
 * A grid item whose grid-template-columns or -rows is subgrid has in that axis
 * the tracks of its parent that it spans. The parent places it, then places
 * the subgrid's items in it and stands them in its own grid at those tracks,
 * so that their sizes count in its track sizing (a subgrid's margin, border
 * and padding added to those at its edges); the subgrid itself counts
 * nothing in that axis. When its columns are sized the parent gives them to
 * the subgrid, which lays itself out with them (its first and last made
 * smaller by its own edges); then its items' heights count in the parent's
 * rows, and when those are sized it is laid out again with them. One level:
 * a subgrid in a subgrid has its own tracks. Line names of a subgrid's own
 * are not kept, and the parent's gaps are used (as uniform). */

struct sub_entry {
	struct box *box;
	int n[2];		/* tracks spanned */
	bool set[2];		/* sizes known */
	int gap[2];
	int *size[2];
};
#define MOST_SUBS 64
static struct sub_entry subs[MOST_SUBS];
static int n_subs;

static struct sub_entry *sub_find(const struct box *b)
{
	for (int i = n_subs - 1; i >= 0; i--)
		if (subs[i].box == b)
			return &subs[i];
	return NULL;
}

static void subs_pop(int count)
{
	while (count-- > 0 && n_subs > 0) {
		n_subs--;
		free(subs[n_subs].size[0]);
		free(subs[n_subs].size[1]);
		memset(&subs[n_subs], 0, sizeof subs[n_subs]);
	}
}

/* A box's margin, border and padding at its start (end false) or end of an
 * axis (an auto margin as 0). */
static int edge_of(const struct box *b, int k, bool end)
{
	int side = k == 0 ? (end ? RIGHT : LEFT) : (end ? BOTTOM : TOP);
	int m = b->margin[side] == AUTO ? 0 : b->margin[side];
	return m + b->border[side].width + b->padding[side];
}

/* Whether a box is a grid whose template is subgrid in an axis. */
static bool is_subgrid(const struct box *b, int k)
{
	lwc_string *text = NULL;
	if (b->style == NULL || !lh__box_is_grid((struct box *) b))
		return false;
	if (k == 0)
		css_computed_grid_template_columns(b->style, &text);
	else
		css_computed_grid_template_rows(b->style, &text);
	return text != NULL && lwc_string_length(text) == 1 &&
		lwc_string_data(text)[0] == 's';
}

/* ---- reading libcss's text ------------------------------------------------ */

static const char *read_length(struct grid *g, const char *s,
		css_fixed *len, css_unit *unit)
{
	char *end;
	double v = strtod(s, &end);
	long u;
	if (end == s || *end != ':')
		return NULL;
	u = strtol(end + 1, &end, 10);
	*unit = (css_unit) u;
	*len = (*unit == CSS_UNIT_CALC) ? (css_fixed) (long) v : FLTTOFIX(v);
	(void) g;
	return end;
}

/* A length or percentage against `of` (AUTO: indefinite). */
static bool resolve_len(struct grid *g, css_fixed len, css_unit unit, int of,
		int *px)
{
	if (NS_PCTLIKE(unit, len)) {
		if (of == AUTO)
			return false;
		*px = ns_pct_of(g->ctx, g->box->style, len, unit, of);
	} else {
		*px = FIXTOINT(css_unit_len2device_px(g->box->style, g->ctx,
				len, unit));
	}
	if (*px < 0)
		*px = 0;
	return true;
}

/* A breadth: "<v>:<u>", "<v>f", "a", "n", "x". */
static const char *read_breadth(struct grid *g, const char *s,
		struct sizing_fn *f)
{
	memset(f, 0, sizeof *f);
	if (*s == 'a') { f->kind = SZ_AUTO; return s + 1; }
	if (*s == 'n') { f->kind = SZ_MIN; return s + 1; }
	if (*s == 'x') { f->kind = SZ_MAX; return s + 1; }
	{
		char *end;
		double v = strtod(s, &end);
		if (end == s)
			return NULL;
		if (*end == 'f') {
			f->kind = SZ_FLEX;
			f->flex = v;
			return end + 1;
		}
	}
	s = read_length(g, s, &f->len, &f->unit);
	if (s == NULL)
		return NULL;
	f->kind = SZ_PCT;
	return s;
}

/* A track size, into its min and max functions. */
static const char *read_size(struct grid *g, const char *s,
		struct sizing_fn *min, struct sizing_fn *max)
{
	if (s[0] == 'm' && s[1] == '(') {
		s = read_breadth(g, s + 2, min);
		if (s == NULL || *s != ',')
			return NULL;
		s = read_breadth(g, s + 1, max);
		if (s == NULL || *s != ')')
			return NULL;
		if (min->kind == SZ_FLEX)
			min->kind = SZ_AUTO;
		return s + 1;
	}
	if (s[0] == 'c' && s[1] == '(') {
		struct sizing_fn l;
		memset(min, 0, sizeof *min);
		memset(max, 0, sizeof *max);
		s = read_length(g, s + 2, &l.len, &l.unit);
		if (s == NULL || *s != ')')
			return NULL;
		min->kind = SZ_AUTO;
		max->kind = SZ_FIT;
		max->len = l.len;
		max->unit = l.unit;
		return s + 1;
	}
	s = read_breadth(g, s, max);
	if (s == NULL)
		return NULL;
	*min = *max;
	if (min->kind == SZ_FLEX)
		min->kind = SZ_AUTO;
	return s;
}

/* Fixed and percentage functions made pixels against the axis' size. */
static void resolve_fn(struct grid *g, struct sizing_fn *f, int avail)
{
	if (f->kind == SZ_PCT) {
		if (resolve_len(g, f->len, f->unit, avail, &f->val))
			f->kind = SZ_FIXED;
		else
			f->kind = SZ_AUTO;	/* (against an indefinite size) */
	} else if (f->kind == SZ_FIT) {
		if (!resolve_len(g, f->len, f->unit, avail, &f->val))
			f->val = INF;
	}
}

static bool add_track(struct axis *a, const struct sizing_fn *min,
		const struct sizing_fn *max, bool fit)
{
	if (a->n >= MOST_TRACKS)
		return false;
	if (a->n == a->alloc) {
		int alloc = a->alloc ? a->alloc * 2 : 16;
		struct track *t = realloc(a->t, alloc * sizeof *t);
		if (t == NULL)
			return false;
		a->t = t;
		a->alloc = alloc;
	}
	memset(&a->t[a->n], 0, sizeof a->t[a->n]);
	a->t[a->n].min = *min;
	a->t[a->n].max = *max;
	a->t[a->n].repeat_fit = fit;
	a->n++;
	return true;
}

static void add_names(struct axis *a, const char *s, const char *e)
{
	/* "[a,b" up to e (the "]") */
	s++;
	while (s < e && a->n_names < MOST_NAMES) {
		const char *c = s;
		while (c < e && *c != ',')
			c++;
		a->names[a->n_names].p = s;
		a->names[a->n_names].len = c - s;
		a->names[a->n_names].line = a->n;
		a->n_names++;
		s = c + 1;
	}
}

/* The size a repeat(auto-fill) track counts as, or -1 if it has none. */
static int fixed_size(struct grid *g, struct sizing_fn min,
		struct sizing_fn max, int avail)
{
	resolve_fn(g, &min, avail);
	resolve_fn(g, &max, avail);
	if (max.kind == SZ_FIXED)
		return max(max.val, min.kind == SZ_FIXED ? min.val : 0);
	if (min.kind == SZ_FIXED)
		return min.val;
	return -1;
}

/* The track list of an axis, from its template text (or none). */
static bool read_template(struct grid *g, struct axis *a, lwc_string *text)
{
	const char *s, *e;

	if (text == NULL)
		return true;
	s = lwc_string_data(text);
	e = s + lwc_string_length(text);
	if (e - s == 1 && *s == 's') {
		a->subgrid = true;
		return true;
	}
	while (s < e) {
		struct sizing_fn min, max;
		if (*s == ' ') {
			s++;
		} else if (*s == '[') {
			const char *c = memchr(s, ']', e - s);
			if (c == NULL)
				return false;
			add_names(a, s, c);
			s = c + 1;
		} else if (*s == 'r') {
			/* repeat: r<count>(, rf(, rt( */
			const char *body, *end;
			int count = 1, depth = 0;
			bool fill = s[1] == 'f', fit = s[1] == 't';
			if (fill || fit) {
				s += 2;
			} else {
				char *ce;
				count = strtol(s + 1, &ce, 10);
				s = ce;
			}
			if (*s != '(')
				return false;
			body = s + 1;
			for (end = body; end < e; end++) {
				if (*end == '(') depth++;
				else if (*end == ')') { if (depth-- == 0) break; }
			}
			if (end >= e)
				return false;
			if (fill || fit) {
				/* As many as fit in the definite size (with the
				 * other tracks at their fixed sizes), at least 1. */
				int per = 0, k = 0, others = 0, n_others = 0;
				const char *q;
				for (q = body; q < end;) {
					if (*q == ' ') { q++; continue; }
					if (*q == '[') { q = memchr(q, ']', end - q) + 1; continue; }
					q = read_size(g, q, &min, &max);
					if (q == NULL)
						return false;
					per += max(fixed_size(g, min, max, a->avail), 0);
					k++;
				}
				/* the rest of the template */
				for (q = lwc_string_data(text); q < e;) {
					if (q == s - 2 - 0 || (q >= s - 2 && q <= end)) {
						q = end + 1;
						continue;
					}
					if (*q == ' ') { q++; continue; }
					if (*q == '[') { q = memchr(q, ']', e - q) + 1; continue; }
					if (*q == 'r') {
						/* (another repeat, with a count) */
						int d = 0;
						const char *r = strchr(q, '(');
						int c2 = atoi(q + 1);
						const char *re;
						for (re = r + 1; re < e; re++) {
							if (*re == '(') d++;
							else if (*re == ')') { if (d-- == 0) break; }
						}
						for (const char *w = r + 1; w < re;) {
							if (*w == ' ') { w++; continue; }
							if (*w == '[') { w = memchr(w, ']', re - w) + 1; continue; }
							w = read_size(g, w, &min, &max);
							if (w == NULL)
								return false;
							others += c2 * max(fixed_size(g, min, max, a->avail), 0);
							n_others += c2;
						}
						q = re + 1;
						continue;
					}
					q = read_size(g, q, &min, &max);
					if (q == NULL)
						return false;
					others += max(fixed_size(g, min, max, a->avail), 0);
					n_others++;
				}
				count = 1;
				if (a->avail != AUTO && per + k * a->gap > 0) {
					int room = a->avail - others -
						n_others * a->gap + a->gap;
					count = room / (per + k * a->gap);
					if (count < 1)
						count = 1;
				}
				if (count > MOST_TRACKS)
					count = MOST_TRACKS;
			}
			while (count-- > 0) {
				const char *q;
				for (q = body; q < end;) {
					if (*q == ' ') {
						q++;
					} else if (*q == '[') {
						const char *c = memchr(q, ']', end - q);
						add_names(a, q, c);
						q = c + 1;
					} else {
						q = read_size(g, q, &min, &max);
						if (q == NULL)
							return false;
						if (!add_track(a, &min, &max, fit))
							return true;
					}
				}
			}
			s = end + 1;
		} else {
			s = read_size(g, s, &min, &max);
			if (s == NULL)
				return false;
			if (!add_track(a, &min, &max, false))
				return true;
		}
	}
	return true;
}

static void read_auto(struct grid *g, struct axis *a, lwc_string *text)
{
	const char *s, *e;
	a->n_auto = 0;
	if (text != NULL) {
		s = lwc_string_data(text);
		e = s + lwc_string_length(text);
		while (s < e && a->n_auto < 16) {
			if (*s == ' ') { s++; continue; }
			s = read_size(g, s, &a->auto_min[a->n_auto],
					&a->auto_max[a->n_auto]);
			if (s == NULL)
				break;
			a->n_auto++;
		}
	}
	if (a->n_auto == 0) {
		memset(&a->auto_min[0], 0, sizeof a->auto_min[0]);
		a->auto_min[0].kind = SZ_AUTO;
		a->auto_max[0] = a->auto_min[0];
		a->n_auto = 1;
	}
}

/* ---- areas and names ------------------------------------------------------- */

/* The area of a name: its rows and columns (0-based, end exclusive). */
static bool area_of(const struct grid *g, const char *name, size_t len,
		int *r0, int *r1, int *c0, int *c1)
{
	const char *p = g->areas;
	int i = 0;
	bool found = false;

	if (p == NULL)
		return false;
	while (*p) {
		const char *e = p;
		int r = i / g->area_cols, c = i % g->area_cols;
		while (*e && *e != ' ' && *e != '|')
			e++;
		if ((size_t) (e - p) == len && memcmp(p, name, len) == 0) {
			if (!found) {
				*r0 = r; *c0 = c; *r1 = r + 1; *c1 = c + 1;
				found = true;
			} else {
				if (r + 1 > *r1) *r1 = r + 1;
				if (c + 1 > *c1) *c1 = c + 1;
			}
		}
		i++;
		p = *e ? e + 1 : e;
	}
	return found;
}

/* Whether an explicit line of an axis has the name (its own, or an area's
 * implicit <area>-start or <area>-end). */
static bool line_has(const struct grid *g, int axis, int line,
		const char *name, size_t len)
{
	const struct axis *a = &g->ax[axis];
	int r0, r1, c0, c1;
	for (int i = 0; i < a->n_names; i++)
		if (a->names[i].line == line && a->names[i].len == len &&
				memcmp(a->names[i].p, name, len) == 0)
			return true;
	if (len > 6 && memcmp(name + len - 6, "-start", 6) == 0 &&
			area_of(g, name, len - 6, &r0, &r1, &c0, &c1))
		return line == (axis ? r0 : c0);
	if (len > 4 && memcmp(name + len - 4, "-end", 4) == 0 &&
			area_of(g, name, len - 4, &r0, &r1, &c0, &c1))
		return line == (axis ? r1 : c1);
	return false;
}

/* The explicit lines named so in an axis, in order: their count; the k-th
 * (from 1, or from the end if negative) in *line, or where it would be
 * among the implicit lines, every one of which has every name. */
static int named_lines(const struct grid *g, int axis, const char *name,
		size_t len, int k, int *line)
{
	const struct axis *a = &g->ax[axis];
	int n = 0, seen = 0;

	for (int i = 0; i <= a->explicit_n; i++)
		if (line_has(g, axis, i, name, len))
			n++;
	if (k > 0 && k <= n) {
		for (int i = 0; i <= a->explicit_n; i++)
			if (line_has(g, axis, i, name, len) && ++seen == k) {
				*line = i;
				break;
			}
	} else if (k < 0 && -k <= n) {
		for (int i = a->explicit_n; i >= 0; i--)
			if (line_has(g, axis, i, name, len) && ++seen == -k) {
				*line = i;
				break;
			}
	} else if (k > 0) {
		*line = a->explicit_n + (k - n);
	} else {
		*line = -(-k - n);
	}
	return n;
}

/* ---- placement ------------------------------------------------------------- */

struct line_ref {
	bool is_auto, span;
	int integer;
	const char *name;
	size_t len;
};

static void read_line(lwc_string *text, struct line_ref *l)
{
	const char *s;
	char *e;
	memset(l, 0, sizeof *l);
	if (text == NULL) {
		l->is_auto = true;
		return;
	}
	s = lwc_string_data(text);
	l->span = s[0] == '1';
	l->integer = strtol(s + 2, &e, 10);
	if (*e == ',') {
		l->name = e + 1;
		l->len = lwc_string_length(text) - (e + 1 - s);
	}
	if (l->len == 0)
		l->name = NULL;
}

/* A definite line (0-based, of the explicit grid; may be negative or past
 * it), for a line that is not a span. */
static int line_number(const struct grid *g, int axis, const struct line_ref *l,
		bool is_start)
{
	const struct axis *a = &g->ax[axis];
	int line;
	if (l->name == NULL) {
		if (l->integer > 0)
			return l->integer - 1;
		return a->explicit_n + 1 + l->integer;	/* -1: the last */
	}
	if (l->integer == 0) {
		/* a name alone: <name>-start (or -end), else <name> */
		char buf[256];
		int r0, r1, c0, c1;
		if (l->len + 6 < sizeof buf) {
			memcpy(buf, l->name, l->len);
			memcpy(buf + l->len, is_start ? "-start" : "-end", 7);
			if (named_lines(g, axis, buf, strlen(buf), 1, &line) > 0)
				return line;
		}
		(void) r0; (void) r1; (void) c0; (void) c1;
		named_lines(g, axis, l->name, l->len, 1, &line);
		return line;
	}
	named_lines(g, axis, l->name, l->len, l->integer, &line);
	return line;
}

/* Resolves an item's lines in one axis: definite start and span, or not. */
static void resolve_axis(struct grid *g, struct item *it, int axis,
		lwc_string *start_text, lwc_string *end_text)
{
	struct line_ref s, e;
	read_line(start_text, &s);
	read_line(end_text, &e);
	it->definite[axis] = false;
	it->span[axis] = 1;

	if (!s.is_auto && !s.span) {
		int a = line_number(g, axis, &s, true), b;
		if (!e.is_auto && !e.span) {
			b = line_number(g, axis, &e, false);
			if (b < a) { int t = a; a = b; b = t; }
			if (b == a) b = a + 1;
		} else if (e.span) {
			if (e.name != NULL) {
				/* to the next line with the name */
				const struct axis *ax = &g->ax[axis];
				int count = 0;
				b = -1;
				for (int ln = a + 1; ln <= ax->explicit_n; ln++) {
					for (int i = 0; i < ax->n_names; i++)
						if (ax->names[i].line == ln &&
								ax->names[i].len == e.len &&
								memcmp(ax->names[i].p, e.name, e.len) == 0) {
							if (++count == (e.integer ? e.integer : 1))
								b = ln;
							break;
						}
					if (b >= 0)
						break;
				}
				if (b < 0)
					b = max(a + 1, ax->explicit_n + (e.integer ? e.integer : 1) - count);
			} else {
				b = a + max(e.integer, 1);
			}
		} else {
			b = a + 1;
		}
		it->start[axis] = a;
		it->span[axis] = b - a;
		it->definite[axis] = true;
	} else if (!e.is_auto && !e.span) {
		int b = line_number(g, axis, &e, false);
		int span = (s.span && s.name == NULL) ? max(s.integer, 1) : 1;
		if (s.span && s.name != NULL) {
			/* back to the previous line with the name */
			const struct axis *ax = &g->ax[axis];
			int a = -1;
			for (int ln = b - 1; ln >= 0 && a < 0; ln--)
				for (int i = 0; i < ax->n_names; i++)
					if (ax->names[i].line == ln &&
							ax->names[i].len == s.len &&
							memcmp(ax->names[i].p, s.name, s.len) == 0) {
						a = ln;
						break;
					}
			span = a >= 0 ? b - a : 1;
		}
		it->start[axis] = b - span;
		it->span[axis] = span;
		it->definite[axis] = true;
	} else {
		/* auto: a span of the start's (or the end's) integer */
		if (s.span && s.name == NULL)
			it->span[axis] = max(s.integer, 1);
		else if (e.span && e.name == NULL)
			it->span[axis] = max(e.integer, 1);
	}
	if (it->span[axis] > MOST_TRACKS)
		it->span[axis] = MOST_TRACKS;
}

/* The occupancy of the grid: minor tracks across, major tracks growing. */
struct occupancy {
	unsigned char *cells;
	int minor, major;
};

static bool occ_grow(struct occupancy *o, int major)
{
	unsigned char *c;
	if (major <= o->major)
		return true;
	if (major > MOST_TRACKS)
		major = MOST_TRACKS;
	if ((size_t) major * o->minor > 4000000)
		major = 4000000 / o->minor;
	if (major <= o->major)
		return true;
	c = realloc(o->cells, (size_t) major * o->minor);
	if (c == NULL)
		return false;
	memset(c + (size_t) o->major * o->minor, 0,
			(size_t) (major - o->major) * o->minor);
	o->cells = c;
	o->major = major;
	return true;
}

static bool occ_free_at(struct occupancy *o, int maj, int min, int smaj,
		int smin)
{
	if (min < 0 || min + smin > o->minor || maj < 0)
		return false;
	if (!occ_grow(o, maj + smaj) || maj + smaj > o->major)
		return false;
	for (int a = maj; a < maj + smaj; a++)
		for (int b = min; b < min + smin; b++)
			if (o->cells[(size_t) a * o->minor + b])
				return false;
	return true;
}

static void occ_mark(struct occupancy *o, int maj, int min, int smaj, int smin)
{
	if (!occ_grow(o, maj + smaj))
		return;
	for (int a = maj; a < maj + smaj && a < o->major; a++)
		for (int b = min; b < min + smin && b < o->minor; b++)
			if (b >= 0)
				o->cells[(size_t) a * o->minor + b] = 1;
}

static int compare_order(const void *a, const void *b)
{
	const struct item *x = a, *y = b;
	if (x->order != y->order)
		return x->order < y->order ? -1 : 1;
	return x->index - y->index;
}

/* Places every item: start and span in both axes, 0-based tracks with the
 * implicit tracks before the explicit grid counted in. */
static bool place_items(struct grid *g)
{
	int maj = g->column_flow ? 0 : 1, mnr = 1 - maj;
	int lowest[2] = { 0, 0 }, extent[2];
	struct occupancy o = { NULL, 0, 0 };
	int cursor_maj = 0, cursor_min = 0;

	for (int i = 0; i < g->n_items; i++) {
		struct item *it = &g->items[i];
		const css_computed_style *st = it->box->style;
		lwc_string *a, *b;
		css_computed_grid_column_start(st, &a);
		css_computed_grid_column_end(st, &b);
		resolve_axis(g, it, 0, a, b);
		css_computed_grid_row_start(st, &a);
		css_computed_grid_row_end(st, &b);
		resolve_axis(g, it, 1, a, b);
		for (int k = 0; k < 2; k++)
			if (it->definite[k] && it->start[k] < lowest[k])
				lowest[k] = it->start[k];
	}
	/* Implicit tracks before the explicit grid. */
	for (int k = 0; k < 2; k++) {
		g->ax[k].offset = -lowest[k];
		if (g->ax[k].offset > MOST_TRACKS)
			g->ax[k].offset = MOST_TRACKS;
		extent[k] = g->ax[k].offset + g->ax[k].explicit_n;
		for (int i = 0; i < g->n_items; i++) {
			struct item *it = &g->items[i];
			if (it->definite[k]) {
				it->start[k] += g->ax[k].offset;
				if (it->start[k] < 0)
					it->start[k] = 0;
				if (it->start[k] + it->span[k] > extent[k])
					extent[k] = it->start[k] + it->span[k];
			} else if (it->span[k] > extent[k] && k == mnr) {
				extent[k] = it->span[k];
			}
		}
	}
	/* The minor axis has its size now (items placed in it, and spans). */
	o.minor = extent[mnr] > 0 ? extent[mnr] : 1;
	if (o.minor > MOST_TRACKS) o.minor = MOST_TRACKS;
	if (!occ_grow(&o, max(extent[maj], 1)))
		goto fail;

	/* 1. Items placed in both axes. */
	for (int i = 0; i < g->n_items; i++) {
		struct item *it = &g->items[i];
		if (it->definite[0] && it->definite[1])
			occ_mark(&o, it->start[maj], it->start[mnr], it->span[maj],
					it->span[mnr]);
	}
	/* 2. Items locked to a major track (a row, in row flow). */
	{
		int *cursors = calloc(max(extent[maj], 1) + MOST_TRACKS, sizeof *cursors);
		for (int i = 0; i < g->n_items; i++) {
			struct item *it = &g->items[i];
			int c;
			if (!it->definite[maj] || it->definite[mnr])
				continue;
			c = (g->dense || cursors == NULL) ? 0 :
				cursors[it->start[maj]];
			if (it->span[mnr] > o.minor)
				it->span[mnr] = o.minor;
			while (c + it->span[mnr] <= o.minor &&
					!occ_free_at(&o, it->start[maj], c,
						it->span[maj], it->span[mnr]))
				c++;
			if (c + it->span[mnr] > o.minor)
				c = 0;	/* (overlap rather than grow the minor axis) */
			it->start[mnr] = c;
			it->definite[mnr] = true;
			occ_mark(&o, it->start[maj], c, it->span[maj], it->span[mnr]);
			if (cursors != NULL)
				cursors[it->start[maj]] = c + it->span[mnr];
		}
		free(cursors);
	}
	/* 3. The rest, by the cursor. */
	for (int i = 0; i < g->n_items; i++) {
		struct item *it = &g->items[i];
		if (it->definite[maj] && it->definite[mnr])
			continue;
		if (it->span[mnr] > o.minor)
			it->span[mnr] = o.minor;
		if (g->dense) {
			cursor_maj = 0;
			cursor_min = 0;
		}
		if (it->definite[mnr]) {
			if (!g->dense && it->start[mnr] < cursor_min)
				cursor_maj++;
			cursor_min = it->start[mnr];
			while (!occ_free_at(&o, cursor_maj, cursor_min,
					it->span[maj], it->span[mnr])) {
				cursor_maj++;
				if (cursor_maj >= MOST_TRACKS) {
					/* (no room within the most tracks
					 * kept: over the first) */
					cursor_maj = 0;
					break;
				}
			}
		} else {
			for (;;) {
				if (cursor_min + it->span[mnr] > o.minor) {
					cursor_min = 0;
					cursor_maj++;
					if (cursor_maj >= MOST_TRACKS) {
						cursor_maj = 0;
						break;
					}
					continue;
				}
				if (occ_free_at(&o, cursor_maj, cursor_min,
						it->span[maj], it->span[mnr]))
					break;
				cursor_min++;
			}
		}
		it->start[maj] = cursor_maj;
		it->start[mnr] = cursor_min;
		it->definite[maj] = it->definite[mnr] = true;
		occ_mark(&o, cursor_maj, cursor_min, it->span[maj], it->span[mnr]);
		cursor_min += it->span[mnr];
	}
	free(o.cells);
	return true;
fail:
	free(o.cells);
	return false;
}

/* The tracks of each axis: explicit ones with the implicit ones before and
 * after them, as far as the items reach. */
static bool make_tracks(struct grid *g)
{
	for (int k = 0; k < 2; k++) {
		struct axis *a = &g->ax[k];
		int need = a->offset + a->explicit_n;
		struct track *old = a->t;
		int old_n = a->n;
		for (int i = 0; i < g->n_items; i++)
			if (g->items[i].start[k] + g->items[i].span[k] > need)
				need = g->items[i].start[k] + g->items[i].span[k];
		if (need > MOST_TRACKS)
			need = MOST_TRACKS;
		a->t = NULL;
		a->n = a->alloc = 0;
		for (int i = 0; i < need; i++) {
			int ex = i - a->offset;
			if (ex >= 0 && ex < old_n) {
				if (!add_track(a, &old[ex].min, &old[ex].max,
						old[ex].repeat_fit))
					break;
			} else {
				/* implicit: grid-auto-* in turn, counted from the
				 * explicit grid's edges */
				int j = ex >= old_n ? (ex - old_n) % a->n_auto :
					(a->n_auto - 1 - ((-ex - 1) % a->n_auto));
				if (!add_track(a, &a->auto_min[j], &a->auto_max[j],
						false))
					break;
			}
		}
		free(old);
		for (int i = 0; i < g->n_items; i++) {
			struct item *it = &g->items[i];
			if (it->start[k] >= a->n)
				it->start[k] = a->n > 0 ? a->n - 1 : 0;
			if (it->start[k] + it->span[k] > a->n)
				it->span[k] = max(a->n - it->start[k], 1);
		}
		for (int i = 0; i < a->n; i++)
			a->t[i].used = false;
		for (int i = 0; i < g->n_items; i++) {
			struct item *it = &g->items[i];
			for (int j = it->start[k]; j < it->start[k] + it->span[k] &&
					j < a->n; j++)
				a->t[j].used = true;
		}
	}
	return true;
}

/* ---- track sizing ----------------------------------------------------------- */

enum mode { M_LAYOUT, M_MIN, M_MAX };

static bool spans_flex(const struct axis *a, const struct item *it, int k)
{
	for (int j = it->start[k]; j < it->start[k] + it->span[k]; j++)
		if (a->t[j].max.kind == SZ_FLEX)
			return true;
	return false;
}

static int gaps_of(const struct axis *a)
{
	int n = 0;
	for (int i = 0; i < a->n; i++)
		if (!(a->t[i].repeat_fit && !a->t[i].used))
			n++;
	return n > 1 ? (n - 1) * a->gap : 0;
}

/* The track sizing algorithm, for axis k. avail: its definite size, or
 * AUTO. */
static void size_tracks(struct grid *g, int k, int avail, enum mode mode)
{
	struct axis *a = &g->ax[k];
	int total = 0, max_span = 1;

	for (int i = 0; i < a->n; i++) {
		struct track *t = &a->t[i];
		resolve_fn(g, &t->min, avail);
		resolve_fn(g, &t->max, avail);
		t->base = t->min.kind == SZ_FIXED ? t->min.val : 0;
		t->limit = t->max.kind == SZ_FIXED ? t->max.val : INF;
		if (t->limit < t->base)
			t->limit = t->base;
		if (t->repeat_fit && !t->used) {
			/* (an empty track of auto-fit: collapsed) */
			t->base = 0;
			t->limit = 0;
		}
	}

	/* Items spanning one track, then wider spans in turn. */
	for (int i = 0; i < g->n_items; i++)
		if (g->items[i].span[k] > max_span)
			max_span = g->items[i].span[k];
	for (int span = 1; span <= max_span; span++) {
		for (int i = 0; i < g->n_items; i++) {
			struct item *it = &g->items[i];
			int lo = it->min_c[k], hi = it->max_c[k];
			if (it->span[k] != span)
				continue;
			if (span == 1) {
				struct track *t = &a->t[it->start[k]];
				if (t->repeat_fit && !t->used)
					continue;
				if (t->min.kind == SZ_AUTO || t->min.kind == SZ_MIN)
					t->base = max(t->base, mode == M_MAX &&
						t->min.kind == SZ_AUTO &&
						t->max.kind != SZ_FLEX ? lo : lo);
				else if (t->min.kind == SZ_MAX)
					t->base = max(t->base, hi);
				if (t->max.kind == SZ_MIN) {
					t->limit = t->limit == INF ? lo :
						max(t->limit, lo);
				} else if (t->max.kind == SZ_MAX ||
						t->max.kind == SZ_AUTO) {
					t->limit = t->limit == INF ? hi :
						max(t->limit, hi);
				} else if (t->max.kind == SZ_FIT) {
					int v = min(hi, max(t->max.val, lo));
					t->limit = t->limit == INF ? v :
						max(t->limit, v);
				}
				if (t->limit != INF && t->limit < t->base)
					t->limit = t->base;
			} else {
				/* Spread what the item needs beyond the tracks'
				 * sizes over its intrinsic tracks. */
				int have = 0, have_l = 0, n_min = 0, n_max = 0;
				bool flex = spans_flex(a, it, k);
				for (int j = it->start[k]; j < it->start[k] + span; j++) {
					struct track *t = &a->t[j];
					have += t->base;
					have_l += t->limit == INF ? t->base : t->limit;
					if ((t->min.kind == SZ_AUTO || t->min.kind == SZ_MIN ||
							t->min.kind == SZ_MAX) &&
							(!flex || t->max.kind == SZ_FLEX))
						n_min++;
					if (!flex && (t->max.kind == SZ_AUTO ||
							t->max.kind == SZ_MIN ||
							t->max.kind == SZ_MAX ||
							t->max.kind == SZ_FIT))
						n_max++;
				}
				have += (span - 1) * a->gap;
				have_l += (span - 1) * a->gap;
				if (lo > have && n_min > 0) {
					int extra = lo - have, each = extra / n_min,
						rem = extra % n_min;
					for (int j = it->start[k]; j < it->start[k] + span; j++) {
						struct track *t = &a->t[j];
						if ((t->min.kind == SZ_AUTO || t->min.kind == SZ_MIN ||
								t->min.kind == SZ_MAX) &&
								(!flex || t->max.kind == SZ_FLEX)) {
							t->base += each + (rem-- > 0 ? 1 : 0);
							if (t->limit != INF && t->limit < t->base)
								t->limit = t->base;
						}
					}
				}
				if (hi > have_l && n_max > 0) {
					int extra = hi - have_l, each = extra / n_max,
						rem = extra % n_max;
					for (int j = it->start[k]; j < it->start[k] + span; j++) {
						struct track *t = &a->t[j];
						if (t->max.kind == SZ_AUTO || t->max.kind == SZ_MIN ||
								t->max.kind == SZ_MAX ||
								t->max.kind == SZ_FIT) {
							int cur = t->limit == INF ? t->base : t->limit;
							t->limit = cur + each + (rem-- > 0 ? 1 : 0);
						}
					}
				}
			}
		}
	}
	/* Infinite limits left (no item in an intrinsic track) are the base. */
	for (int i = 0; i < a->n; i++) {
		struct track *t = &a->t[i];
		if (t->limit == INF && t->max.kind != SZ_FLEX)
			t->limit = t->base;
		if (t->max.kind == SZ_FLEX)
			t->limit = INF;
	}

	/* Maximise: what is free goes to the tracks up to their limits. */
	if (mode == M_MAX || (mode == M_LAYOUT && avail == AUTO)) {
		for (int i = 0; i < a->n; i++)
			if (a->t[i].limit != INF)
				a->t[i].base = max(a->t[i].base, a->t[i].limit);
	} else if (mode == M_LAYOUT) {
		for (int pass = 0; pass < 8; pass++) {
			int free_space = avail - gaps_of(a), n = 0;
			for (int i = 0; i < a->n; i++) {
				free_space -= a->t[i].base;
				if (a->t[i].limit != INF &&
						a->t[i].base < a->t[i].limit)
					n++;
			}
			if (free_space <= 0 || n == 0)
				break;
			for (int i = 0; i < a->n; i++) {
				struct track *t = &a->t[i];
				int share = free_space / n;
				if (t->limit == INF || t->base >= t->limit)
					continue;
				if (share == 0)
					share = 1;
				share = min(share, t->limit - t->base);
				share = min(share, free_space);
				t->base += share;
				free_space -= share;
				n--;
				if (free_space <= 0 || n == 0)
					break;
			}
		}
	}

	/* Flexible tracks. */
	{
		float flex_sum = 0;
		for (int i = 0; i < a->n; i++)
			if (a->t[i].max.kind == SZ_FLEX &&
					!(a->t[i].repeat_fit && !a->t[i].used))
				flex_sum += a->t[i].max.flex;
		if (flex_sum > 0 && mode != M_MIN) {
			float fr = 0;
			if (mode == M_LAYOUT && avail != AUTO) {
				/* the size of an fr against the space left */
				bool *inflexible = calloc(a->n + 1,
						sizeof *inflexible);
				if (inflexible == NULL)
					return;
				for (int i = 0; i < a->n; i++)
					if (a->t[i].repeat_fit && !a->t[i].used)
						inflexible[i] = true;
				for (int pass = 0; pass < 16; pass++) {
					int left = avail - gaps_of(a);
					float sum = 0;
					bool again = false;
					for (int i = 0; i < a->n; i++) {
						if (a->t[i].max.kind == SZ_FLEX &&
								!inflexible[i])
							sum += a->t[i].max.flex;
						else
							left -= a->t[i].base;
					}
					if (sum <= 0)
						break;
					fr = (left > 0 ? left : 0) / (sum < 1 ? 1 : sum);
					for (int i = 0; i < a->n; i++)
						if (a->t[i].max.kind == SZ_FLEX &&
								!inflexible[i] &&
								a->t[i].base > fr * a->t[i].max.flex) {
							inflexible[i] = true;
							again = true;
						}
					if (!again)
						break;
				}
				free(inflexible);
			} else {
				/* indefinite: the largest of each flexible track's
				 * base over its factor, and of each item's
				 * max-content contribution over the factors it
				 * spans */
				for (int i = 0; i < a->n; i++)
					if (a->t[i].max.kind == SZ_FLEX)
						fr = max(fr, a->t[i].max.flex > 1 ?
							a->t[i].base / a->t[i].max.flex :
							(float) a->t[i].base);
				for (int i = 0; i < g->n_items; i++) {
					struct item *it = &g->items[i];
					float f = 0;
					int fixed = 0;
					if (!spans_flex(a, it, k))
						continue;
					for (int j = it->start[k]; j < it->start[k] + it->span[k]; j++) {
						if (a->t[j].max.kind == SZ_FLEX)
							f += a->t[j].max.flex;
						else
							fixed += a->t[j].base;
					}
					fixed += (it->span[k] - 1) * a->gap;
					if (f > 0)
						fr = max(fr, (it->max_c[k] - fixed) /
							(f < 1 ? 1 : f));
				}
			}
			for (int i = 0; i < a->n; i++)
				if (a->t[i].max.kind == SZ_FLEX &&
						!(a->t[i].repeat_fit && !a->t[i].used))
					a->t[i].base = max(a->t[i].base,
						(int) (fr * a->t[i].max.flex + 0.5f));
		}
	}

	/* Stretch auto tracks into what is left, for normal and stretch. */
	if (mode == M_LAYOUT && avail != AUTO) {
		bool stretch = k == 0 ?
			css_computed_justify_content(g->box->style) ==
				CSS_JUSTIFY_CONTENT_FLEX_START :
			css_computed_align_content(g->box->style) ==
				CSS_ALIGN_CONTENT_STRETCH;
		/* (FLEX_START is also normal and stretch: the initial value;
		 * start itself is CSS_JUSTIFY_CONTENT_START) */
		if (stretch) {
			int free_space = avail - gaps_of(a), n = 0;
			for (int i = 0; i < a->n; i++) {
				free_space -= a->t[i].base;
				if (a->t[i].max.kind == SZ_AUTO &&
						!(a->t[i].repeat_fit && !a->t[i].used))
					n++;
			}
			if (free_space > 0 && n > 0) {
				int each = free_space / n, rem = free_space % n;
				for (int i = 0; i < a->n; i++)
					if (a->t[i].max.kind == SZ_AUTO &&
							!(a->t[i].repeat_fit && !a->t[i].used))
						a->t[i].base += each + (rem-- > 0 ? 1 : 0);
			}
		}
	}

	for (int i = 0; i < a->n; i++)
		total += a->t[i].base;
	(void) total;
}

/* Track positions, with the gaps and justify-content or align-content. */
static int position_tracks(struct grid *g, int k, int avail)
{
	struct axis *a = &g->ax[k];
	int total = gaps_of(a), start = 0, between = 0, rem = 0, n = 0, pos;
	bool seen = false;

	for (int i = 0; i < a->n; i++) {
		total += a->t[i].base;
		if (!(a->t[i].repeat_fit && !a->t[i].used))
			n++;
	}
	if (avail != AUTO && avail > total && n > 0) {
		int free_space = avail - total;
		int v;
		if (k == 0) {
			switch (css_computed_justify_content(g->box->style)) {
			case CSS_JUSTIFY_CONTENT_FLEX_END: v = 1; break;
			case CSS_JUSTIFY_CONTENT_CENTER: v = 2; break;
			case CSS_JUSTIFY_CONTENT_SPACE_BETWEEN: v = 3; break;
			case CSS_JUSTIFY_CONTENT_SPACE_AROUND: v = 4; break;
			case CSS_JUSTIFY_CONTENT_SPACE_EVENLY: v = 5; break;
			default: v = 0; break;
			}
		} else {
			switch (css_computed_align_content(g->box->style)) {
			case CSS_ALIGN_CONTENT_FLEX_END: v = 1; break;
			case CSS_ALIGN_CONTENT_CENTER: v = 2; break;
			case CSS_ALIGN_CONTENT_SPACE_BETWEEN: v = 3; break;
			case CSS_ALIGN_CONTENT_SPACE_AROUND: v = 4; break;
			case CSS_ALIGN_CONTENT_SPACE_EVENLY: v = 5; break;
			default: v = 0; break;
			}
		}
		switch (v) {
		case 1: start = free_space; break;
		case 2: start = free_space / 2; break;
		case 3:
			if (n > 1) { between = free_space / (n - 1); rem = free_space % (n - 1); }
			break;
		case 4: between = free_space / n; start = between / 2; break;
		case 5: between = free_space / (n + 1); start = between; break;
		default: break;
		}
	}
	pos = start;
	for (int i = 0; i < a->n; i++) {
		struct track *t = &a->t[i];
		if (t->repeat_fit && !t->used) {
			t->pos = pos;
			continue;
		}
		if (seen) {
			pos += a->gap + between;
			if (rem > 0) { pos++; rem--; }
		}
		seen = true;
		t->pos = pos;
		pos += t->base;
	}
	return pos - start + (avail != AUTO && avail > total ? 0 : 0);
}

/* An item's area's size in an axis. */
static int area_size(const struct grid *g, const struct item *it, int k)
{
	const struct axis *a = &g->ax[k];
	int first = it->start[k], last = it->start[k] + it->span[k] - 1;
	if (last >= a->n)
		last = a->n - 1;
	if (first > last)
		return 0;
	return a->t[last].pos + a->t[last].base - a->t[first].pos;
}

/* ---- the container ----------------------------------------------------------- */

static int gap_of(struct grid *g, int k, int of)
{
	css_fixed len = 0;
	css_unit unit = CSS_UNIT_PX;
	int px = 0;
	uint8_t type = k == 0 ?
		css_computed_column_gap(g->box->style, &len, &unit) :
		css_computed_row_gap(g->box->style, &len, &unit);
	if (type != (k == 0 ? CSS_COLUMN_GAP_SET : CSS_ROW_GAP_SET))
		return 0;
	if (!resolve_len(g, len, unit, of, &px))
		return 0;
	return px;
}

static bool grid_start(struct grid *g, struct box *box, html_content *content,
		int width, int height);
static void grid_end(struct grid *g);

/* The items of this grid's subgrids stood in it (one level). */
static bool stand_subgrids(struct grid *g)
{
	int n = g->n_items;
	for (int i = 0; i < n; i++) {
		struct item *it = &g->items[i];
		struct sub_entry *se;
		struct grid sg;
		it->subgrid[0] = is_subgrid(it->box, 0);
		it->subgrid[1] = is_subgrid(it->box, 1);
		if (!it->subgrid[0] && !it->subgrid[1])
			continue;
		if (n_subs >= MOST_SUBS) {
			it->subgrid[0] = it->subgrid[1] = false;
			continue;
		}
		se = &subs[n_subs++];
		memset(se, 0, sizeof *se);
		g->pushed++;
		se->box = it->box;
		for (int k = 0; k < 2; k++) {
			se->n[k] = it->subgrid[k] ? it->span[k] : 0;
			se->gap[k] = g->ax[k].gap;
		}
		/* (where its items go in it: placed as it would place them) */
		if (grid_start(&sg, it->box, g->content, AUTO, AUTO)) {
			struct item *more = sg.n_items > 0 ? realloc(g->items,
					(g->n_items + sg.n_items) * sizeof *more) : g->items;
			if (more == NULL) {
				grid_end(&sg);
				return false;
			}
			g->items = more;
			it = &g->items[i];
			for (int j = 0; j < sg.n_items; j++) {
				struct item *v = &g->items[g->n_items], *c = &sg.items[j];
				if (c->virt)
					continue;
				memset(v, 0, sizeof *v);
				v->box = c->box;
				v->virt = true;
				v->sub = i;
				v->index = g->n_items;
				for (int k = 0; k < 2; k++) {
					v->definite[k] = true;
					v->counts[k] = it->subgrid[k];
					if (it->subgrid[k]) {
						v->start[k] = it->start[k] + c->start[k];
						v->span[k] = c->span[k];
						if (v->start[k] + v->span[k] > it->start[k] + it->span[k])
							v->span[k] = max(it->start[k] + it->span[k] - v->start[k], 1);
					} else {
						v->start[k] = it->start[k];
						v->span[k] = it->span[k];
					}
				}
				g->n_items++;
			}
		}
		grid_end(&sg);
	}
	return true;
}

/* A subgrid's item's size in an axis, with the subgrid's edges it is at. */
static int virt_size(const struct grid *g, const struct item *v, int k, int size)
{
	const struct item *s = &g->items[v->sub];
	if (v->start[k] == s->start[k])
		size += edge_of(s->box, k, false);
	if (v->start[k] + v->span[k] == s->start[k] + s->span[k])
		size += edge_of(s->box, k, true);
	return size;
}

/* The column contributions: each item's intrinsic widths; a subgrid's in its
 * subgridded axis none, its items' instead. */
static void column_contributions(struct grid *g)
{
	for (int i = 0; i < g->n_items; i++) {
		struct item *it = &g->items[i];
		if (it->virt) {
			it->min_c[0] = it->counts[0] ? virt_size(g, it, 0, it->box->min_width) : 0;
			it->max_c[0] = it->counts[0] ? virt_size(g, it, 0, it->box->max_width) : 0;
		} else if (it->subgrid[0]) {
			it->min_c[0] = it->max_c[0] = 0;
		} else {
			it->min_c[0] = it->box->min_width;
			it->max_c[0] = it->box->max_width;
		}
	}
}

/* A subgrid's tracks in an axis, from this grid's, given to it. */
static void give_tracks(struct grid *g, int k)
{
	for (int i = 0; i < g->n_items; i++) {
		struct item *it = &g->items[i];
		struct sub_entry *se;
		if (it->virt || !it->subgrid[k] || (se = sub_find(it->box)) == NULL)
			continue;
		free(se->size[k]);
		se->size[k] = calloc(it->span[k], sizeof *se->size[k]);
		if (se->size[k] == NULL)
			continue;
		se->n[k] = it->span[k];
		for (int j = 0; j < it->span[k]; j++)
			se->size[k][j] = g->ax[k].t[it->start[k] + j].base;
		se->gap[k] = g->ax[k].gap;
		se->set[k] = true;
	}
}

/* Reads the container's templates and gathers its items. */
static bool grid_start(struct grid *g, struct box *box, html_content *content,
		int width, int height)
{
	lwc_string *text;
	int i = 0;

	memset(g, 0, sizeof *g);
	g->content = content;
	g->ctx = &content->unit_len_ctx;
	g->box = box;
	switch (css_computed_grid_auto_flow(box->style)) {
	case CSS_GRID_AUTO_FLOW_COLUMN: g->column_flow = true; break;
	case CSS_GRID_AUTO_FLOW_ROW_DENSE: g->dense = true; break;
	case CSS_GRID_AUTO_FLOW_COLUMN_DENSE:
		g->column_flow = true; g->dense = true; break;
	default: break;
	}
	g->ax[0].avail = width;
	g->ax[1].avail = height;
	g->ax[0].gap = gap_of(g, 0, width);
	g->ax[1].gap = gap_of(g, 1, height);

	css_computed_grid_template_areas(box->style, &text);
	if (text != NULL) {
		const char *p = lwc_string_data(text);
		int cells = 1;
		g->areas = p;
		g->area_rows = 1;
		for (; *p; p++) {
			if (*p == '|') { g->area_rows++; cells++; }
			else if (*p == ' ') cells++;
		}
		g->area_cols = cells / g->area_rows;
	}
	css_computed_grid_template_columns(box->style, &text);
	if (!read_template(g, &g->ax[0], text))
		g->ax[0].n = 0;
	css_computed_grid_template_rows(box->style, &text);
	if (!read_template(g, &g->ax[1], text))
		g->ax[1].n = 0;
	/* a subgrid: its parent's tracks, or (not a grid's item) none */
	for (int k = 0; k < 2; k++) {
		struct sub_entry *se;
		struct axis *a = &g->ax[k];
		if (!a->subgrid)
			continue;
		se = sub_find(box);
		if (se == NULL || se->n[k] <= 0) {
			a->subgrid = false;
			continue;
		}
		a->gap = se->gap[k];
		for (int j = 0; j < se->n[k]; j++) {
			struct sizing_fn f;
			memset(&f, 0, sizeof f);
			f.kind = SZ_AUTO;
			if (se->set[k]) {
				/* (the first and last less the subgrid's edges) */
				int v = se->size[k][j];
				if (j == 0)
					v -= edge_of(box, k, false);
				if (j == se->n[k] - 1)
					v -= edge_of(box, k, true);
				f.kind = SZ_FIXED;
				f.val = v > 0 ? v : 0;
			}
			if (!add_track(a, &f, &f, false))
				break;
		}
	}
	/* the areas make the explicit grid at least as large as they are */
	for (int k = 0; k < 2; k++) {
		struct axis *a = &g->ax[k];
		int want = k == 0 ? g->area_cols : g->area_rows;
		struct sizing_fn au;
		memset(&au, 0, sizeof au);
		au.kind = SZ_AUTO;
		read_auto(g, a, NULL);
		while (a->n < want)
			if (!add_track(a, &au, &au, false))
				break;
		a->explicit_n = a->n;
	}
	css_computed_grid_auto_columns(box->style, &text);
	read_auto(g, &g->ax[0], text);
	css_computed_grid_auto_rows(box->style, &text);
	read_auto(g, &g->ax[1], text);

	for (struct box *b = box->children; b != NULL; b = b->next)
		if (b->style != NULL && !lh__box_is_absolute(b))
			g->n_items++;
	if (g->n_items > 0) {
		g->items = calloc(g->n_items, sizeof *g->items);
		if (g->items == NULL)
			return false;
	}
	for (struct box *b = box->children; b != NULL; b = b->next) {
		int32_t order = 0;
		if (b->style == NULL || lh__box_is_absolute(b))
			continue;
		g->items[i].box = b;
		g->items[i].index = i;
		css_computed_order(b->style, &order);
		g->items[i].order = order;
		i++;
	}
	qsort(g->items, g->n_items, sizeof *g->items, compare_order);
	if (!place_items(g))
		return false;
	/* (a subgrid's axis has no implicit tracks: its items kept within) */
	for (int k = 0; k < 2; k++) {
		struct axis *a = &g->ax[k];
		if (!a->subgrid)
			continue;
		for (int i = 0; i < g->n_items; i++) {
			struct item *it = &g->items[i];
			it->start[k] -= a->offset;
			if (it->span[k] > a->explicit_n)
				it->span[k] = a->explicit_n;
			if (it->start[k] < 0)
				it->start[k] = 0;
			if (it->start[k] + it->span[k] > a->explicit_n)
				it->start[k] = a->explicit_n - it->span[k];
		}
		a->offset = 0;
	}
	if (!stand_subgrids(g))
		return false;
	return make_tracks(g);
}

static void grid_end(struct grid *g)
{
	free(g->ax[0].t);
	free(g->ax[1].t);
	free(g->items);
	subs_pop(g->pushed);
	g->pushed = 0;
}

/* Lays out an item at its width. */
static bool layout_item(struct grid *g, struct box *b, int available_width)
{
	bool ok = true;
	switch (b->type) {
	case BOX_BLOCK:
		ok = layout_block_context(b, -1, g->content);
		break;
	case BOX_TABLE:
		b->float_container = b->parent;
		ok = layout_table(b, available_width, g->content);
		b->float_container = NULL;
		break;
	case BOX_FLEX:
		b->float_container = b->parent;
		ok = layout_flex(b, available_width, g->content);
		b->float_container = NULL;
		break;
	default:
		break;
	}
	if (b->height == AUTO)
		b->height = 0;
	return ok;
}

static int self_alignment(const struct box *container, const struct box *b,
		bool justify)
{
	uint8_t v = justify ? css_computed_justify_self(b->style) :
		css_computed_align_self(b->style);
	if (v == CSS_ALIGN_SELF_AUTO)
		v = justify ? css_computed_justify_items(container->style) :
			css_computed_align_items(container->style);
	return v;
}

/* Documented in layout_grid.h */
bool layout_grid(struct box *box, int available_width, html_content *content)
{
	struct grid g;
	int max_height, min_height, height;
	int stretched = (box->flags & STRETCHED_H) ? box->height : AUTO;
	bool ok = false;

	layout_find_dimensions(&content->unit_len_ctx, available_width, -1,
			box, box->style, NULL, &box->height, NULL, NULL,
			&max_height, &min_height, box->margin, box->padding,
			box->border);
	/* (the height its own container stretched it to) */
	if (box->height == AUTO && stretched != AUTO)
		box->height = stretched;
	height = box->height;
	if (height != AUTO && max_height >= 0 && height > max_height)
		height = max_height;
	if (height != AUTO && height < min_height)
		height = min_height;

	if (!grid_start(&g, box, content, box->width, height))
		goto done;

	/* Columns, from the items' intrinsic widths (a subgrid's edges first,
	 * which its items' count with) */
	for (int i = 0; i < g.n_items; i++) {
		struct box *b = g.items[i].box;
		if (!g.items[i].virt && (g.items[i].subgrid[0] || g.items[i].subgrid[1])) {
			b->float_container = box;
			layout_find_dimensions(g.ctx, box->width, -1, b, b->style,
					NULL, NULL, NULL, NULL, NULL, NULL,
					b->margin, b->padding, b->border);
			b->float_container = NULL;
		}
	}
	column_contributions(&g);
	size_tracks(&g, 0, box->width, M_LAYOUT);
	position_tracks(&g, 0, box->width);
	give_tracks(&g, 0);

	/* Each item at its area's width (or its own), laid out for its
	 * height. */
	for (int i = 0; i < g.n_items; i++) {
		struct item *it = &g.items[i];
		struct box *b = it->box;
		int area_w = area_size(&g, it, 0);
		int max_w, min_w, max_h, min_h;
		if (it->virt)
			continue;
		/* (measured with no height of ours until stretched) */
		b->flags &= ~STRETCHED_H;
		b->float_container = box;
		layout_find_dimensions(g.ctx, area_w, -1, b, b->style,
				&b->width, &b->height, &max_w, &min_w,
				&max_h, &min_h, b->margin, b->padding, b->border);
		b->float_container = NULL;
		/* (OSSys) a replaced item (blockified) keeps its ratio */
		if (b->object != NULL || (b->flags & HINT_DIM))
			layout_replaced_dimensions(b, &b->width, &b->height,
					min_w, max_w, min_h, max_h);
		if (b->width == AUTO) {
			int outer = area_w;
			if (self_alignment(box, b, true) != CSS_ALIGN_SELF_STRETCH ||
					b->margin[LEFT] == AUTO ||
					b->margin[RIGHT] == AUTO ||
					lh__box_is_replace(b))
				outer = min(max(b->min_width, area_w), b->max_width);
			b->width = outer - lh__delta_outer_width(b);
			if (max_w >= 0 && b->width > max_w)
				b->width = max_w;
			if (b->width < min_w)
				b->width = min_w;
			if (b->width < 0)
				b->width = 0;
		}
		if (!layout_item(&g, b, b->width))
			goto done;
		it->min_c[1] = it->max_c[1] = it->subgrid[1] ? 0 :
			b->height + lh__delta_outer_height(b);
	}
	/* (a subgrid's items, laid out with it: their heights) */
	for (int i = 0; i < g.n_items; i++) {
		struct item *it = &g.items[i];
		if (it->virt)
			it->min_c[1] = it->max_c[1] = it->counts[1] ? virt_size(&g, it, 1,
					it->box->height + lh__delta_outer_height(it->box)) : 0;
	}

	/* Rows, from the items' heights. */
	size_tracks(&g, 1, height, M_LAYOUT);
	position_tracks(&g, 1, height);
	/* (a subgrid of rows laid out again with them) */
	give_tracks(&g, 1);
	for (int i = 0; i < g.n_items; i++) {
		struct item *it = &g.items[i];
		if (!it->virt && it->subgrid[1]) {
			struct box *b = it->box;
			b->height = AUTO;
			b->float_container = box;
			if (!layout_item(&g, b, b->width))
				goto done;
			b->float_container = NULL;
		}
	}

	/* The container's height. */
	if (box->height == AUTO) {
		struct axis *a = &g.ax[1];
		int h = 0;
		for (int i = 0; i < a->n; i++)
			if (!(a->t[i].repeat_fit && !a->t[i].used))
				h = max(h, a->t[i].pos + a->t[i].base);
		box->height = h;
		if (max_height >= 0 && box->height > max_height)
			box->height = max_height;
		if (box->height < min_height)
			box->height = min_height;
		/* (with a minimum or maximum, the content may now fit
		 * differently; it is not laid out again) */
	} else {
		box->height = height;
	}

	/* Each item where it goes in its area. */
	for (int i = 0; i < g.n_items; i++) {
		struct item *it = &g.items[i];
		struct box *b = it->box;
		int area_w, area_h;
		if (it->virt)
			continue;
		area_w = area_size(&g, it, 0);
		area_h = area_size(&g, it, 1);
		int x0 = g.ax[0].t[it->start[0]].pos;
		int y0 = g.ax[1].t[it->start[1]].pos;
		int outer_w = b->width + lh__delta_outer_width(b);
		int outer_h = b->height + lh__delta_outer_height(b);
		int dx = 0, dy = 0;
		css_fixed hv;
		css_unit hu;

		/* block axis: stretch an auto height */
		if (css_computed_height(b->style, &hv, &hu) == CSS_HEIGHT_AUTO &&
				self_alignment(box, b, false) == CSS_ALIGN_SELF_STRETCH &&
				b->margin[TOP] != AUTO && b->margin[BOTTOM] != AUTO &&
				!lh__box_is_replace(b) && outer_h < area_h) {
			int max_h = -1, min_h = 0;
			int h = area_h - lh__delta_outer_height(b);
			b->float_container = box;
			layout_find_dimensions(g.ctx, area_w, -1, b, b->style,
					NULL, NULL, NULL, NULL, &max_h, &min_h,
					NULL, NULL, NULL);
			b->float_container = NULL;
			if (max_h >= 0 && h > max_h)
				h = max_h;
			if (h > b->height) {
				/* (a stretched height is definite: what the
				 * item holds is laid out again against it, a
				 * flex container's items, or children whose
				 * heights are percentages) */
				b->height = h;
				b->flags |= STRETCHED_H;
				if (b->type == BOX_FLEX ||
						lh__pct_height_child(b)) {
					if (!layout_item(&g, b, b->width))
						goto done;
					b->height = h;
				}
			}
			outer_h = b->height + lh__delta_outer_height(b);
		}

		/* inline axis */
		if (b->margin[LEFT] == AUTO && b->margin[RIGHT] == AUTO)
			dx = (area_w - outer_w) / 2;
		else if (b->margin[LEFT] == AUTO)
			dx = area_w - outer_w;
		else if (b->margin[RIGHT] == AUTO)
			dx = 0;
		else switch (self_alignment(box, b, true)) {
		case CSS_ALIGN_SELF_FLEX_END: dx = area_w - outer_w; break;
		case CSS_ALIGN_SELF_CENTER: dx = (area_w - outer_w) / 2; break;
		default: dx = 0; break;
		}
		if (b->margin[TOP] == AUTO && b->margin[BOTTOM] == AUTO)
			dy = (area_h - outer_h) / 2;
		else if (b->margin[TOP] == AUTO)
			dy = area_h - outer_h;
		else if (b->margin[BOTTOM] == AUTO)
			dy = 0;
		else switch (self_alignment(box, b, false)) {
		case CSS_ALIGN_SELF_FLEX_END: dy = area_h - outer_h; break;
		case CSS_ALIGN_SELF_CENTER: dy = (area_h - outer_h) / 2; break;
		default: dy = 0; break;
		}
		/* (an item larger than its area starts at its start) */
		if (dx < 0 && self_alignment(box, b, true) != CSS_ALIGN_SELF_CENTER)
			dx = 0;
		if (dy < 0 && self_alignment(box, b, false) != CSS_ALIGN_SELF_CENTER)
			dy = 0;
		for (int s = 0; s < 4; s++)
			if (b->margin[s] == AUTO)
				b->margin[s] = 0;
		b->x = box->padding[LEFT] + x0 + dx + b->margin[LEFT] +
			b->border[LEFT].width;
		b->y = box->padding[TOP] + y0 + dy + b->margin[TOP] +
			b->border[TOP].width;
	}

	/* What is positioned absolutely: its static place at the start. */
	for (struct box *b = box->children; b != NULL; b = b->next) {
		if (b->style == NULL || !lh__box_is_absolute(b))
			continue;
		b->x = box->padding[LEFT] + lh__non_auto_margin(b, LEFT) +
			b->border[LEFT].width;
		b->y = box->padding[TOP] + lh__non_auto_margin(b, TOP) +
			b->border[TOP].width;
	}
	ok = true;
done:
	grid_end(&g);
	if (!ok)
		NSLOG(netsurf, INFO, "grid %p: layout failed", box);
	return ok;
}

/* Documented in layout_grid.h */
void layout_grid_minmax(struct box *box, html_content *content,
		int *min_width, int *max_width)
{
	struct grid g;
	int lo = 0, hi = 0;

	if (!grid_start(&g, box, content, AUTO, AUTO)) {
		grid_end(&g);
		return;
	}
	column_contributions(&g);
	size_tracks(&g, 0, AUTO, M_MIN);
	for (int i = 0; i < g.ax[0].n; i++)
		lo += g.ax[0].t[i].base;
	lo += gaps_of(&g.ax[0]);
	size_tracks(&g, 0, AUTO, M_MAX);
	for (int i = 0; i < g.ax[0].n; i++)
		hi += g.ax[0].t[i].base;
	hi += gaps_of(&g.ax[0]);
	if (hi < lo)
		hi = lo;
	*min_width = lo;
	*max_width = hi;
	grid_end(&g);
}
