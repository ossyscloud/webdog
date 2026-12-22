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
 * Which picture an img element shows (OSSys; img_choose.h).
 *
 * The page's boxes (box_image), the speculative fetch of an inserted img
 * and a script's questions (currentSrc, an image's own fetch: image_load.c)
 * all ask here, so that they agree. An img with no srcset and not in a
 * picture costs two attribute reads and one tag comparison.
 *
 * The rules are the HTML standard's: the first source of the picture before
 * the img whose media matches and whose type can be decoded and that has a
 * srcset, else the img's own srcset, else its src; a candidate of the
 * srcset is chosen for the density of the window (the scale of the browser
 * window, which includes the screen's density): the smallest that is at
 * least that, else the largest. A candidate with a width descriptor has the
 * density its width makes in the slot the sizes attribute names (the
 * viewport's width if there is none); one with neither descriptor has 1.
 * Media conditions (the source's media, sizes' conditions) and lengths
 * (sizes: px, em, rem, vw, vh, vmin, vmax, the absolute units, calc, min,
 * max and clamp) are evaluated here, against the page's viewport.
 */

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dom/dom.h>

#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "utils/corestrings.h"
#include "netsurf/browser_window.h"

#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/img_choose.h"

/* --- the page's figures ------------------------------------------------------ */

struct mctx {
	double w, h;	/**< the viewport, in CSS pixels */
	double dpr;	/**< device pixels to a CSS pixel (the window's scale) */
};

static void mctx_of(struct html_content *c, struct mctx *m)
{
	float scale = 1;
	m->w = FIXTOFLT(c->unit_len_ctx.viewport_width);
	m->h = FIXTOFLT(c->unit_len_ctx.viewport_height);
	if (m->w <= 0 || m->h <= 0) {
		m->w = FIXTOFLT(c->media.width);
		m->h = FIXTOFLT(c->media.height);
	}
	if (c->bw != NULL)
		scale = browser_window_get_scale(c->bw);
	m->dpr = scale > 0 ? scale : 1;
}

/* --- reading ------------------------------------------------------------------ */

static void skip_ws(const char **p)
{
	while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r' || **p == '\f')
		(*p)++;
}

/* A word (letters, digits, - and _) lowercased into out; false if none. */
static bool word(const char **p, char *out, size_t n)
{
	size_t i = 0;
	while (isalnum((unsigned char) **p) || **p == '-' || **p == '_') {
		if (i + 1 < n)
			out[i++] = tolower((unsigned char) **p);
		(*p)++;
	}
	out[i] = 0;
	return i > 0;
}

/* Whether the next word is w (not a longer one); consumed if so. */
static bool take_word(const char **p, const char *w)
{
	size_t n = strlen(w);
	if (strncasecmp(*p, w, n) != 0 ||
			isalnum((unsigned char) (*p)[n]) || (*p)[n] == '-' ||
			(*p)[n] == '_' || (*p)[n] == '(')
		return false;
	*p += n;
	return true;
}

/* Past the bracket that closes the one at *p (**p is '('); false if none. */
static bool skip_group(const char **p)
{
	int depth = 0;
	for (; **p != 0; (*p)++) {
		if (**p == '(')
			depth++;
		else if (**p == ')' && --depth == 0) {
			(*p)++;
			return true;
		}
	}
	return false;
}

/* --- lengths and calc() --------------------------------------------------------- */

struct lctx {
	const struct mctx *m;
	bool bad;
};

static double lexpr(const char **p, struct lctx *l);

/* A number and its unit, in pixels (a number alone as it is). */
static double lnumber(const char **p, struct lctx *l)
{
	char *end;
	double v = strtod(*p, &end);
	char unit[12];
	size_t i = 0;
	if (end == *p) {
		l->bad = true;
		return 0;
	}
	*p = end;
	if (**p == '%') {
		(*p)++;
		l->bad = true;
		return 0;
	}
	while (isalpha((unsigned char) **p) && i + 1 < sizeof unit)
		unit[i++] = tolower((unsigned char) *(*p)++);
	unit[i] = 0;
	if (i == 0 || strcmp(unit, "px") == 0)
		return v;
	if (strcmp(unit, "em") == 0 || strcmp(unit, "rem") == 0)
		return v * 16;
	if (strcmp(unit, "ex") == 0 || strcmp(unit, "ch") == 0)
		return v * 8;
	if (strcmp(unit, "vw") == 0)
		return v * l->m->w / 100;
	if (strcmp(unit, "vh") == 0)
		return v * l->m->h / 100;
	if (strcmp(unit, "vmin") == 0)
		return v * (l->m->w < l->m->h ? l->m->w : l->m->h) / 100;
	if (strcmp(unit, "vmax") == 0)
		return v * (l->m->w > l->m->h ? l->m->w : l->m->h) / 100;
	if (strcmp(unit, "cm") == 0)
		return v * 96 / 2.54;
	if (strcmp(unit, "mm") == 0)
		return v * 96 / 25.4;
	if (strcmp(unit, "q") == 0)
		return v * 96 / 101.6;
	if (strcmp(unit, "in") == 0)
		return v * 96;
	if (strcmp(unit, "pt") == 0)
		return v * 96 / 72;
	if (strcmp(unit, "pc") == 0)
		return v * 16;
	l->bad = true;
	return 0;
}

static double lfactor(const char **p, struct lctx *l)
{
	skip_ws(p);
	if (**p == '(') {
		double v;
		(*p)++;
		v = lexpr(p, l);
		skip_ws(p);
		if (**p == ')')
			(*p)++;
		else
			l->bad = true;
		return v;
	}
	if (isalpha((unsigned char) **p)) {
		char name[12];
		double v[3];
		int n = 0;
		if (!word(p, name, sizeof name) || **p != '(') {
			l->bad = true;
			return 0;
		}
		(*p)++;
		do {
			if (n == 3) {
				l->bad = true;
				return 0;
			}
			v[n++] = lexpr(p, l);
			skip_ws(p);
		} while (**p == ',' && (*p)++);
		if (**p != ')') {
			l->bad = true;
			return 0;
		}
		(*p)++;
		if (strcmp(name, "calc") == 0 && n == 1)
			return v[0];
		if (strcmp(name, "min") == 0 || strcmp(name, "max") == 0) {
			double r = v[0];
			for (int i = 1; i < n; i++)
				r = strcmp(name, "min") == 0 ? (v[i] < r ? v[i] : r) :
						(v[i] > r ? v[i] : r);
			return r;
		}
		if (strcmp(name, "clamp") == 0 && n == 3)
			return v[1] < v[0] ? v[0] : v[1] > v[2] ? v[2] : v[1];
		l->bad = true;
		return 0;
	}
	return lnumber(p, l);
}

static double lterm(const char **p, struct lctx *l)
{
	double v = lfactor(p, l);
	for (;;) {
		skip_ws(p);
		if (**p == '*') {
			(*p)++;
			v *= lfactor(p, l);
		} else if (**p == '/') {
			double d;
			(*p)++;
			d = lfactor(p, l);
			if (d == 0)
				l->bad = true;
			else
				v /= d;
		} else
			return v;
	}
}

static double lexpr(const char **p, struct lctx *l)
{
	double v = lterm(p, l);
	for (;;) {
		skip_ws(p);
		if (**p == '+' || **p == '-') {
			char op = *(*p)++;
			double t = lterm(p, l);
			v = op == '+' ? v + t : v - t;
		} else
			return v;
	}
}

/* A length or calc() in pixels, over the whole of s; false if it is none. */
static bool length_px(const char *s, const struct mctx *m, double *out)
{
	struct lctx l = { m, false };
	double v = lexpr(&s, &l);
	skip_ws(&s);
	if (l.bad || *s != 0)
		return false;
	*out = v;
	return true;
}

/* --- media queries ----------------------------------------------------------------- */

static bool media_condition(const char **p, const struct mctx *m);

/* A value of a media feature: a length, a resolution (dppx; 'x', dpi and
 * dpcm are converted), a ratio or a plain number, as a number; or an
 * identifier, copied to id. */
static bool feature_value(const char *s, const struct mctx *m, double *num,
		char *id, size_t idn)
{
	char *end;
	double v;
	struct lctx l = { m, false };
	id[0] = 0;
	skip_ws(&s);
	if (isalpha((unsigned char) *s) && strncasecmp(s, "calc", 4) != 0 &&
			strncasecmp(s, "min(", 4) != 0 &&
			strncasecmp(s, "max(", 4) != 0) {
		const char *q = s;
		word(&q, id, idn);
		return true;
	}
	v = strtod(s, &end);
	if (end == s) {
		/* (calc() and the like) */
		v = lexpr(&s, &l);
		*num = v;
		return !l.bad;
	}
	if (strncasecmp(end, "dppx", 4) == 0 || strncasecmp(end, "x", 1) == 0) {
		*num = v;
	} else if (strncasecmp(end, "dpi", 3) == 0) {
		*num = v / 96;
	} else if (strncasecmp(end, "dpcm", 4) == 0) {
		*num = v * 2.54 / 96;
	} else if (*end == '/') {
		double d = strtod(end + 1, NULL);
		*num = d != 0 ? v / d : 0;
	} else {
		const char *q = s;
		v = lexpr(&q, &l);
		*num = v;
		return !l.bad;
	}
	return true;
}

static bool compare(double a, const char *op, double b)
{
	if (strcmp(op, "<") == 0)
		return a < b;
	if (strcmp(op, "<=") == 0)
		return a <= b;
	if (strcmp(op, ">") == 0)
		return a > b;
	if (strcmp(op, ">=") == 0)
		return a >= b;
	return fabs(a - b) < 0.0001;
}

/* A feature, with a value (name: value) or as a range, or alone: its
 * number for a range's name, or whether the name is. */
static bool numeric_feature(const char *name, const struct mctx *m, double *v)
{
	if (strcmp(name, "width") == 0)
		*v = m->w;
	else if (strcmp(name, "height") == 0)
		*v = m->h;
	else if (strcmp(name, "resolution") == 0 ||
			strcmp(name, "-webkit-device-pixel-ratio") == 0)
		*v = m->dpr;
	else if (strcmp(name, "aspect-ratio") == 0)
		*v = m->h > 0 ? m->w / m->h : 0;
	else
		return false;
	return true;
}

static bool media_feature(const char *text, const struct mctx *m)
{
	const char *colon = strchr(text, ':');
	char name[40], id[24];
	const char *p = text;
	double v, have;

	skip_ws(&p);
	if (colon != NULL) {
		int mode = 0;	/* 1 min-, 2 max- */
		p = text;
		if (!word(&p, name, sizeof name))
			return false;
		if (strncmp(name, "min-", 4) == 0) {
			mode = 1;
			memmove(name, name + 4, strlen(name) - 3);
		} else if (strncmp(name, "max-", 4) == 0) {
			mode = 2;
			memmove(name, name + 4, strlen(name) - 3);
		}
		if (strcmp(name, "-webkit-device-pixel-ratio") == 0 ||
				strcmp(name, "webkit-device-pixel-ratio") == 0)
			strcpy(name, "-webkit-device-pixel-ratio");
		if (!feature_value(colon + 1, m, &v, id, sizeof id))
			return false;
		if (numeric_feature(name, m, &have)) {
			if (id[0] != 0)
				return false;
			return mode == 1 ? have >= v : mode == 2 ? have <= v :
					fabs(have - v) < 0.0001;
		}
		if (strcmp(name, "orientation") == 0)
			return strcmp(id, m->w >= m->h ? "landscape" : "portrait") == 0;
		if (strcmp(name, "prefers-reduced-motion") == 0)
			return strcmp(id, nsoption_bool(prefers_reduced_motion) ?
					"reduce" : "no-preference") == 0;
		if (strcmp(name, "prefers-color-scheme") == 0)
			return strcmp(id, "light") == 0;
		if (strcmp(name, "hover") == 0 || strcmp(name, "any-hover") == 0)
			return strcmp(id, "hover") == 0;
		if (strcmp(name, "pointer") == 0 || strcmp(name, "any-pointer") == 0)
			return strcmp(id, "fine") == 0;
		if (strcmp(name, "scan") == 0)
			return strcmp(id, "progressive") == 0;
		if (strcmp(name, "update") == 0)
			return strcmp(id, "fast") == 0;
		if (strcmp(name, "color") == 0)
			return mode == 2 ? v >= 8 : v <= 8;
		if (strcmp(name, "display-mode") == 0)
			return strcmp(id, "browser") == 0;
		return false;
	}
	/* a range: [value op] name [op value] */
	{
		const char *ops = "<>=";
		const char *q = p;
		char opa[3] = "", opb[3] = "";
		double va = 0, vb = 0;
		bool pre = false;
		int n = 0;
		/* a leading value */
		if (isdigit((unsigned char) *q) || *q == '.') {
			size_t k = strcspn(q, ops);
			char tmp[48];
			if (q[k] == 0 || k >= sizeof tmp)
				return false;
			memcpy(tmp, q, k);
			tmp[k] = 0;
			if (!feature_value(tmp, m, &va, id, sizeof id) || id[0] != 0)
				return false;
			pre = true;
			q += k;
			opa[0] = *q++;
			if (*q == '=')
				opa[1] = *q++;
		}
		skip_ws(&q);
		if (!word(&q, name, sizeof name))
			return pre ? false : false;
		skip_ws(&q);
		if (*q == 0 && !pre) {
			/* a feature alone: whether it is there at all */
			if (strcmp(name, "hover") == 0 || strcmp(name, "any-hover") == 0 ||
					strcmp(name, "color") == 0 ||
					strcmp(name, "width") == 0 || strcmp(name, "height") == 0 ||
					strcmp(name, "resolution") == 0 ||
					strcmp(name, "orientation") == 0)
				return true;
			if (strcmp(name, "pointer") == 0 || strcmp(name, "any-pointer") == 0)
				return true;
			return false;
		}
		if (!numeric_feature(name, m, &have))
			return false;
		if (*q != 0) {
			if (!strchr(ops, *q))
				return false;
			opb[n = 0] = *q++;
			if (*q == '=')
				opb[1] = *q++;
			if (!feature_value(q, m, &vb, id, sizeof id) || id[0] != 0)
				return false;
			if (!compare(have, opb, vb))
				return false;
		}
		if (pre) {
			/* value op name: the operator reads the other way round */
			if (opa[0] == '<')
				return compare(va, opa, have);
			if (opa[0] == '>')
				return compare(va, opa, have);
			return compare(va, "=", have);
		}
		return true;
	}
}

/* One of a condition's terms: (condition), (feature), not term; a bracket
 * with a name before it (general enclosed) is false. */
static bool media_term(const char **p, const struct mctx *m)
{
	skip_ws(p);
	if (take_word(p, "not"))
		return !media_term(p, m);
	if (**p == '(') {
		const char *start = *p + 1, *q = *p;
		bool r;
		if (!skip_group(&q))
			return false;
		skip_ws(&start);
		if (*start == '(' || (strncasecmp(start, "not", 3) == 0 &&
				!isalnum((unsigned char) start[3]) && start[3] != '-')) {
			const char *inner = *p + 1;
			r = media_condition(&inner, m);
		} else {
			size_t n = (size_t) (q - 1 - (*p + 1));
			char *t = malloc(n + 1);
			if (t == NULL)
				return false;
			memcpy(t, *p + 1, n);
			t[n] = 0;
			r = media_feature(t, m);
			free(t);
		}
		*p = q;
		return r;
	}
	/* (an unknown function, or junk: false, and past it) */
	while (**p != 0 && **p != ' ' && **p != ',' && **p != ')') {
		if (**p == '(') {
			skip_group(p);
			return false;
		}
		(*p)++;
	}
	return false;
}

/* term { (and | or) term } */
static bool media_condition(const char **p, const struct mctx *m)
{
	bool r = media_term(p, m);
	for (;;) {
		skip_ws(p);
		if (take_word(p, "and"))
			r = media_term(p, m) && r;
		else if (take_word(p, "or"))
			r = media_term(p, m) || r;
		else
			return r;
	}
}

/* One media query: [not | only] type [and condition], or a condition. */
static bool media_query(const char *s, size_t n, const struct mctx *m)
{
	char *t = malloc(n + 1);
	const char *p;
	bool neg = false, r;
	if (t == NULL)
		return false;
	memcpy(t, s, n);
	t[n] = 0;
	p = t;
	skip_ws(&p);
	if (*p == 0) {
		free(t);
		return true;
	}
	if (take_word(&p, "not"))
		neg = true;
	else
		take_word(&p, "only");
	skip_ws(&p);
	if (*p == '(') {
		r = media_condition(&p, m);
	} else {
		char type[16];
		word(&p, type, sizeof type);
		r = strcmp(type, "all") == 0 || strcmp(type, "screen") == 0;
		skip_ws(&p);
		if (take_word(&p, "and"))
			r = media_condition(&p, m) && r;
	}
	free(t);
	return neg ? !r : r;
}

/* A media query list: whether any query matches (an empty one does). */
static bool media_matches(const char *s, const struct mctx *m)
{
	const char *start = s;
	int depth = 0;
	bool any = false;
	for (;; s++) {
		if (*s == '(')
			depth++;
		else if (*s == ')' && depth > 0)
			depth--;
		else if ((*s == ',' && depth == 0) || *s == 0) {
			if (media_query(start, (size_t) (s - start), m))
				any = true;
			start = s + 1;
			if (*s == 0)
				break;
		}
	}
	return any;
}

/* --- sizes ------------------------------------------------------------------------- */

/* The width of the slot, in pixels: the first entry of sizes whose
 * condition holds, the viewport's width if none. */
static double slot_width(const char *sizes, const struct mctx *m)
{
	const char *s = sizes, *start;
	int depth = 0;
	if (sizes == NULL)
		return m->w;
	start = s;
	for (;; s++) {
		if (*s == '(')
			depth++;
		else if (*s == ')' && depth > 0)
			depth--;
		else if ((*s == ',' && depth == 0) || *s == 0) {
			size_t n = (size_t) (s - start);
			char *t = malloc(n + 1);
			if (t != NULL) {
				const char *p = t;
				bool ok = true;
				double v;
				memcpy(t, start, n);
				t[n] = 0;
				skip_ws(&p);
				if (*p == '(' || strncasecmp(p, "not", 3) == 0) {
					ok = media_condition(&p, m);
					skip_ws(&p);
				}
				if (ok && *p != 0 && length_px(p, m, &v) && v >= 0) {
					free(t);
					return v;
				}
				free(t);
			}
			start = s + 1;
			if (*s == 0)
				break;
		}
	}
	return m->w;
}

/* --- srcset ------------------------------------------------------------------------ */

struct cand {
	const char *url;
	size_t len;
	double density;
};

#define MAXCAND 96

/* The candidates of a srcset, with their densities for a slot of the given
 * width; returns how many. s must stay while they are used. */
static int parse_srcset(const char *s, double slot, struct cand *c)
{
	int n = 0;
	while (*s != 0) {
		const char *url;
		size_t len;
		double w = 0, x = 0;
		bool bad = false;
		while (*s == ',' || isspace((unsigned char) *s))
			s++;
		if (*s == 0)
			break;
		url = s;
		while (*s != 0 && !isspace((unsigned char) *s))
			s++;
		len = (size_t) (s - url);
		if (len > 0 && url[len - 1] == ',') {
			/* (no descriptors) */
			while (len > 0 && url[len - 1] == ',')
				len--;
		} else {
			/* descriptors up to the next comma outside brackets */
			int depth = 0;
			while (*s != 0 && !(*s == ',' && depth == 0)) {
				if (isspace((unsigned char) *s)) {
					s++;
					continue;
				}
				if (*s == '(')
					depth++;
				else if (*s == ')' && depth > 0)
					depth--;
				{
					const char *d = s;
					char *end;
					double v;
					while (*s != 0 && !isspace((unsigned char) *s) &&
							!(*s == ',' && depth == 0))
						s++;
					v = strtod(d, &end);
					if (end == d || end + 1 != s || v <= 0)
						bad = true;
					else if (*end == 'w' || *end == 'W')
						w = v;
					else if (*end == 'x' || *end == 'X')
						x = v;
					else if (*end != 'h' && *end != 'H')
						bad = true;
				}
			}
		}
		if (len == 0 || bad || (w > 0 && x > 0) || n == MAXCAND)
			continue;
		c[n].url = url;
		c[n].len = len;
		c[n].density = w > 0 ? w / (slot > 0 ? slot : 1) : x > 0 ? x : 1;
		n++;
	}
	return n;
}

/* A srcset's choice at the density dpr: a copy of the url (NULL if there
 * are no candidates). */
static char *choose(const char *srcset, const char *sizes, const struct mctx *m,
		float *density)
{
	struct cand c[MAXCAND];
	int n = parse_srcset(srcset, slot_width(sizes, m), c), best = -1;
	for (int i = 0; i < n; i++) {
		/* the smallest density that is enough; failing that, the largest */
		if (best < 0) {
			best = i;
			continue;
		}
		if (c[best].density >= m->dpr) {
			if (c[i].density >= m->dpr && c[i].density < c[best].density)
				best = i;
		} else if (c[i].density > c[best].density)
			best = i;
	}
	if (best < 0)
		return NULL;
	*density = (float) c[best].density;
	return strndup(c[best].url, c[best].len);
}

/* --- image-set() -------------------------------------------------------------- */

static bool type_ok(const char *t);

bool ossys_image_set_is(lwc_string *set)
{
	return set != NULL && lwc_string_length(set) > 10 &&
			strncmp(lwc_string_data(set), "image-set(", 10) == 0;
}

struct nsurl *ossys_image_set_url(struct html_content *c, lwc_string *set,
		float *density)
{
	struct mctx m;
	const char *p = lwc_string_data(set) + 10;
	const char *end = lwc_string_data(set) + lwc_string_length(set) - 1;
	const char *best = NULL;
	size_t best_len = 0;
	double best_d = 0;
	nsurl *url = NULL;
	char *u;

	mctx_of(c, &m);
	while (p < end) {
		const char *nl = memchr(p, '\n', end - p);
		const char *sp1, *sp2;
		char type[128];
		double d;
		if (nl == NULL)
			nl = end;
		d = strtod(p, NULL);
		sp1 = memchr(p, ' ', nl - p);
		sp2 = sp1 != NULL ? memchr(sp1 + 1, ' ', nl - sp1 - 1) : NULL;
		if (sp2 != NULL && d > 0 && (size_t) (sp2 - sp1 - 1) < sizeof type) {
			memcpy(type, sp1 + 1, sp2 - sp1 - 1);
			type[sp2 - sp1 - 1] = 0;
			if (strcmp(type, "*") == 0 || type_ok(type)) {
				/* the smallest density that is enough; failing
				 * that, the largest (as for a srcset) */
				bool take = best == NULL ||
					(best_d >= m.dpr ? (d >= m.dpr && d < best_d) :
					 d > best_d);
				if (take) {
					best = sp2 + 1;
					best_len = nl - sp2 - 1;
					best_d = d;
				}
			}
		}
		p = nl + 1;
	}
	if (best == NULL)
		return NULL;
	u = strndup(best, best_len);
	if (u == NULL)
		return NULL;
	if (nsurl_create(u, &url) != NSERROR_OK)
		url = NULL;
	free(u);
	*density = (float) best_d;
	return url;
}

/* --- the element's attributes ---------------------------------------------------------- */

static dom_string *a_srcset, *a_sizes, *a_media, *a_type, *a_src, *a_width, *a_height;

static bool have_names(void)
{
	if (a_srcset != NULL)
		return true;
	return dom_string_create((const uint8_t *) "srcset", 6, &a_srcset) == DOM_NO_ERR &&
		dom_string_create((const uint8_t *) "sizes", 5, &a_sizes) == DOM_NO_ERR &&
		dom_string_create((const uint8_t *) "media", 5, &a_media) == DOM_NO_ERR &&
		dom_string_create((const uint8_t *) "type", 4, &a_type) == DOM_NO_ERR &&
		dom_string_create((const uint8_t *) "src", 3, &a_src) == DOM_NO_ERR &&
		dom_string_create((const uint8_t *) "width", 5, &a_width) == DOM_NO_ERR &&
		dom_string_create((const uint8_t *) "height", 6, &a_height) == DOM_NO_ERR;
}

/* A copy of an attribute's value, or NULL if it has none. */
static char *get(dom_node *n, dom_string *name)
{
	dom_string *v = NULL;
	char *r;
	if (dom_element_get_attribute(n, name, &v) != DOM_NO_ERR || v == NULL)
		return NULL;
	r = strndup(dom_string_data(v), dom_string_byte_length(v));
	dom_string_unref(v);
	return r;
}

/* Whether a node is the element of that name (as the parser spells it). */
static bool is_element(dom_node *n, const char *name)
{
	dom_string *t = NULL;
	bool r;
	if (dom_node_get_node_name(n, &t) != DOM_NO_ERR || t == NULL)
		return false;
	r = dom_string_byte_length(t) == strlen(name) &&
			strncasecmp(dom_string_data(t), name, strlen(name)) == 0;
	dom_string_unref(t);
	return r;
}

/* Whether WebDog can decode a picture of that MIME type. */
static bool type_ok(const char *t)
{
	static const char *const known[] = {
		"image/png", "image/apng", "image/x-png", "image/jpeg", "image/jpg",
		"image/pjpeg", "image/gif", "image/bmp", "image/x-bmp",
		"image/x-ms-bmp", "image/x-icon", "image/vnd.microsoft.icon",
		"image/ico", "image/svg+xml",
#ifdef WITH_WEBP
		"image/webp",
#endif
		NULL
	};
	size_t n = strcspn(t, "; \t");
	while (isspace((unsigned char) *t))
		t++, n = strcspn(t, "; \t");
	for (int i = 0; known[i] != NULL; i++)
		if (strlen(known[i]) == n && strncasecmp(t, known[i], n) == 0)
			return true;
	return false;
}

/* A width or height attribute as a size for the ratio the attributes map to:
 * a non-negative number, a unit after it ignored; 0 if it is not one, or
 * a percentage (which gives no ratio). */
static int size_attr(dom_node *n, dom_string *name)
{
	char *v = get(n, name), *e;
	double d;
	int r = 0;
	if (v == NULL)
		return 0;
	d = strtod(v, &e);
	if (e != v && d > 0 && d < 1e6 && *e != '%' && v[0] != '+' && v[0] != '-')
		r = (int) (d + 0.5);
	free(v);
	return r;
}

/* The raw address chosen from the picture's sources before the img, or
 * NULL if none suits; *density is set when one does. */
static char *from_picture(dom_node *img, dom_node *picture, const struct mctx *m,
		float *density, int *sw, int *sh)
{
	dom_node *child = NULL, *next;
	char *url = NULL;
	if (dom_node_get_first_child(picture, &child) != DOM_NO_ERR)
		return NULL;
	while (child != NULL && child != img && url == NULL) {
		if (is_element(child, "source")) {
			char *srcset = get(child, a_srcset);
			if (srcset != NULL) {
				char *type = get(child, a_type);
				char *media = get(child, a_media);
				bool ok = (type == NULL || type_ok(type)) &&
						(media == NULL || media_matches(media, m));
				free(type);
				free(media);
				if (ok) {
					char *sizes = get(child, a_sizes);
					url = choose(srcset, sizes, m, density);
					free(sizes);
					if (url != NULL) {
						*sw = size_attr(child, a_width);
						*sh = size_attr(child, a_height);
					}
				}
				free(srcset);
			}
		}
		next = NULL;
		dom_node_get_next_sibling(child, &next);
		dom_node_unref(child);
		child = next;
	}
	if (child != NULL)
		dom_node_unref(child);
	return url;
}

struct nsurl *ossys_img_url_ratio(struct html_content *c, struct dom_node *img,
		float *density, bool *responsive, int *hw, int *hh)
{
	char *raw = NULL, *srcset;
	int sw = 0, sh = 0;
	dom_node *parent = NULL;
	dom_string *ds = NULL;
	struct nsurl *url = NULL;
	bool picture = false;
	struct mctx m;

	*density = 1;
	*responsive = false;
	*hw = *hh = 0;
	if (!have_names())
		return NULL;
	srcset = get(img, a_srcset);
	if (dom_node_get_parent_node(img, &parent) == DOM_NO_ERR && parent != NULL) {
		picture = is_element(parent, "picture");
		if (!picture) {
			dom_node_unref(parent);
			parent = NULL;
		}
	}
	if (srcset != NULL || picture) {
		*responsive = true;
		mctx_of(c, &m);
		if (picture)
			raw = from_picture(img, parent, &m, density, &sw, &sh);
		if (raw == NULL && srcset != NULL) {
			char *sizes = get(img, a_sizes);
			raw = choose(srcset, sizes, &m, density);
			free(sizes);
		}
	}
	if (parent != NULL)
		dom_node_unref(parent);
	free(srcset);
	/* the ratio the attributes give: the chosen source's, else the img's */
	if (sw <= 0 || sh <= 0) {
		sw = size_attr(img, a_width);
		sh = size_attr(img, a_height);
	}
	if (sw > 0 && sh > 0) {
		*hw = sw;
		*hh = sh;
	}
	if (raw == NULL) {
		*density = 1;
		raw = get(img, a_src);
	}
	if (raw != NULL && dom_string_create((const uint8_t *) raw, strlen(raw),
			&ds) == DOM_NO_ERR) {
		if (!box_extract_link(c, ds, c->base_url, &url))
			url = NULL;
		dom_string_unref(ds);
	}
	free(raw);
	return url;
}

struct nsurl *ossys_img_url(struct html_content *c, struct dom_node *img,
		float *density, bool *responsive)
{
	int hw, hh;
	return ossys_img_url_ratio(c, img, density, responsive, &hw, &hh);
}

bool ossys_img_source_changed(struct html_content *c, struct dom_node *node)
{
	dom_node *parent = NULL;
	bool done = false;
	if (!is_element(node, "source"))
		return false;
	if (dom_node_get_parent_node(node, &parent) == DOM_NO_ERR && parent != NULL) {
		/* (the picture's children changed: the part of the tree with
		 * its img is built again, and chooses; the source itself shows
		 * nothing) */
		if (is_element(parent, "picture")) {
			html_dom_changed_at(c, parent, NULL);
			done = true;
		}
		dom_node_unref(parent);
	}
	return done;
}
