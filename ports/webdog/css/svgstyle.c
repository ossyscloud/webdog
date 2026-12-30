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
 * Inline SVG styled from CSS (OSSys): see svgstyle.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dom/dom.h>
#include <libcss/libcss.h>
#include <nsutils/base64.h>
#include <plutovg.h>

#include "utils/corestrings.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "netsurf/content.h"
#include "content/content_protected.h"
#include "content/hlcache.h"
#include "css/select.h"
#include "css/utils.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_construct.h"
#include "html/object.h"
#include "html/shadow.h"
#include "html/relayout.h"
#include "html/svgstyle.h"
#include "html/keep.h"

#define SVG_NS "http://www.w3.org/2000/svg"
#define SVG_NS_LEN 26
/** Depth of elements written, at most (as before) */
#define SVG_DEPTH 64
/** A picture of more than this much text is not drawn (as before) */
#define SVG_MOST (4 * 1024 * 1024)

bool html_svg_seen = false;

/* exported interface documented in html/svgstyle.h */
bool html_svg_namespace(dom_node *n)
{
	dom_string *ns = NULL;
	bool is = false;
	if (dom_node_get_namespace(n, &ns) == DOM_NO_ERR && ns != NULL) {
		is = dom_string_byte_length(ns) == SVG_NS_LEN &&
				memcmp(dom_string_data(ns), SVG_NS, SVG_NS_LEN) == 0;
		dom_string_unref(ns);
	}
	return is;
}

/* exported interface documented in html/svgstyle.h */
bool html_svg_is_svg(dom_node *n)
{
	dom_string *name = NULL;
	bool is = false;
	if (!html_svg_namespace(n))
		return false;
	if (dom_node_get_local_name(n, &name) == DOM_NO_ERR && name != NULL) {
		is = dom_string_byte_length(name) == 3 &&
				strncasecmp(dom_string_data(name), "svg", 3) == 0;
		dom_string_unref(name);
	}
	return is;
}

/* Whether a box is an inline SVG's picture: an svg element's, replaced. */
static bool svg_box(dom_node *n, struct box *b)
{
	return b != NULL && b->node == n && (b->flags & IS_REPLACED) &&
			b->style != NULL;
}

/* exported interface documented in html/svgstyle.h */
dom_node *html_svg_root_of(struct html_content *c, dom_node *n)
{
	dom_node *p = dom_node_ref(n), *outer = NULL;
	(void) c;
	while (p != NULL) {
		dom_node *up = NULL;
		dom_node_type type;
		if (dom_node_get_node_type(p, &type) != DOM_NO_ERR ||
				type != DOM_ELEMENT_NODE || !html_svg_namespace(p)) {
			dom_node_unref(p);
			break;
		}
		if (html_svg_is_svg(p)) {
			if (outer != NULL)
				dom_node_unref(outer);
			outer = dom_node_ref(p);
		}
		dom_node_get_parent_node(p, &up);
		dom_node_unref(p);
		p = up;
	}
	if (outer != NULL && !svg_box(outer, box_for_node(outer))) {
		dom_node_unref(outer);
		outer = NULL;
	}
	return outer;
}

/* The root element's style, which selection is given (rem). */
static const css_computed_style *root_style(struct html_content *c)
{
	dom_element *root = NULL;
	struct box *b;
	if (dom_document_get_document_element(c->document, &root) != DOM_NO_ERR ||
			root == NULL)
		return NULL;
	b = box_for_node((dom_node *) root);
	dom_node_unref(root);
	return b != NULL ? b->style : NULL;
}

/* An element's styles selected, under its parent's, as the box tree's
 * building selects them; again, leaving what libcss kept of its last
 * selection as it was (for scripts), else made anew. */
static css_select_results *svg_select(struct html_content *c, dom_node *n,
		const css_computed_style *parent, const css_computed_style *root,
		bool again)
{
	dom_string *st = NULL;
	css_stylesheet *inline_style = NULL;
	css_select_results *res;
	nscss_select_ctx ctx;

	if (nsoption_bool(author_level_css) && dom_element_get_attribute(n,
			corestring_dom_style, &st) != DOM_NO_ERR)
		return NULL;
	if (st != NULL) {
		inline_style = nscss_create_inline_style(
				(const uint8_t *) dom_string_data(st),
				dom_string_byte_length(st), c->encoding,
				nsurl_access(c->base_url),
				c->quirks != DOM_DOCUMENT_QUIRKS_MODE_NONE);
		dom_string_unref(st);
		if (inline_style == NULL)
			return NULL;
	}
	ctx.ctx = shadow_select_ctx(c, n);
	if (ctx.ctx == NULL)
		ctx.ctx = c->select_ctx;
	ctx.quirks = (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL);
	ctx.base_url = c->base_url;
	ctx.universal = c->universal;
	ctx.root_style = root;
	ctx.parent_style = parent;
	if (again) {
		res = nscss_get_style_again(&ctx, n, &c->media,
				&c->unit_len_ctx, inline_style);
	} else {
		nscss_forget_node_data_one(n);
		res = nscss_get_style(&ctx, n, &c->media, &c->unit_len_ctx,
				inline_style);
	}
	if (inline_style != NULL)
		css_stylesheet_destroy(inline_style);
	return res;
}

/* ---- the document written out ------------------------------------------ */

/* An element's painting properties as SVG writes them (what is inherited:
 * the first eight). */
struct svals {
	char colour[12], fill[300], stroke[300], fop[16], sop[16], sw[24],
		rule[10], vis[10];
};

struct svgw {
	struct html_content *c;
	const css_computed_style *root;
	char *p;
	size_t len, cap;
	bool failed;
	uint64_t h;	/* (subtree_digest's digest, made as it is written) */
};

static void put(struct svgw *w, const char *s, size_t n)
{
	if (w->failed)
		return;
	if (w->len + n + 1 > w->cap) {
		size_t cap = w->cap ? w->cap * 2 : 2048;
		char *q;
		while (cap < w->len + n + 1)
			cap *= 2;
		if (cap > SVG_MOST || (q = realloc(w->p, cap)) == NULL) {
			w->failed = true;
			return;
		}
		w->p = q;
		w->cap = cap;
	}
	memcpy(w->p + w->len, s, n);
	w->len += n;
	w->p[w->len] = 0;
}

static void puts_(struct svgw *w, const char *s)
{
	put(w, s, strlen(s));
}

static void put_escaped(struct svgw *w, const char *s, size_t n)
{
	size_t from = 0;
	for (size_t i = 0; i < n; i++) {
		const char *e = s[i] == '&' ? "&amp;" : s[i] == '<' ? "&lt;" :
				s[i] == '>' ? "&gt;" : s[i] == '"' ? "&quot;" : NULL;
		if (e != NULL) {
			put(w, s + from, i - from);
			puts_(w, e);
			from = i + 1;
		}
	}
	put(w, s + from, n - from);
}

/* A name as SVG spells it (an HTML document's DOM gives element names in
 * capitals, and may give attributes' in small letters): small letters, or
 * the mixed case SVG uses for some. */
static void put_name(struct svgw *w, const char *d, size_t l)
{
	static const char *const mixed[] = { "linearGradient", "radialGradient", "clipPath",
		"foreignObject", "textPath", "viewBox", "preserveAspectRatio", "gradientUnits",
		"gradientTransform", "spreadMethod", "patternUnits", "patternTransform",
		"patternContentUnits", "clipPathUnits", "maskUnits", "maskContentUnits", "markerWidth",
		"markerHeight", "markerUnits", "refX", "refY", "startOffset", "textLength",
		"lengthAdjust", "pathLength", "stdDeviation", "baseFrequency", "numOctaves",
		"filterUnits", "primitiveUnits", "feGaussianBlur", "feOffset", "feBlend",
		"feColorMatrix", "feFlood", "feComposite", "feMerge", "feMergeNode", NULL };
	static size_t lens[sizeof mixed / sizeof mixed[0]];
	char low[64];
	if (l >= sizeof low) {
		put(w, d, l);
		return;
	}
	if (lens[0] == 0)
		for (size_t k = 0; mixed[k] != NULL; k++)
			lens[k] = strlen(mixed[k]);
	for (size_t i = 0; i < l; i++)
		low[i] = (d[i] >= 'A' && d[i] <= 'Z') ? d[i] + 32 : d[i];
	low[l] = 0;
	/* (the mixed names are 4 letters or more) */
	if (l >= 4)
		for (size_t k = 0; mixed[k] != NULL; k++)
			if (lens[k] == l && strcasecmp(mixed[k], low) == 0) {
				put(w, mixed[k], l);
				return;
			}
	put(w, low, l);
}

/* The presentation attributes whose values the styles written stand for
 * (css/hints.c makes them hints): left out of what is written. */
static bool handled(const char *d, size_t l)
{
	static const char *const names[] = { "fill", "stroke", "stroke-width",
		"fill-rule", "fill-opacity", "stroke-opacity", "color", "opacity",
		"visibility", "display", NULL };
	char c0 = d[0] | 0x20;
	if (l < 4 || (c0 != 'f' && c0 != 's' && c0 != 'c' && c0 != 'o' &&
			c0 != 'v' && c0 != 'd'))
		return false;
	for (const char *const *m = names; *m != NULL; m++)
		if ((**m == c0) && strlen(*m) == l && strncasecmp(*m, d, l) == 0)
			return true;
	return false;
}

/* #rrggbb, or #rrggbbaa (cap at least 10) */
static void colour_text(char *out, size_t cap, css_color c)
{
	static const char hex[] = "0123456789abcdef";
	unsigned a = (c >> 24) & 0xff;
	int n = a == 0xff ? 6 : 8;
	uint32_t v = a == 0xff ? (c & 0xffffff) : ((c & 0xffffff) << 8) | a;
	(void) cap;
	out[0] = '#';
	for (int i = n; i > 0; i--, v >>= 4)
		out[i] = hex[v & 0xf];
	out[n + 1] = 0;
}

/* A paint as LunaSVG reads it; a paint server only by a fragment of the
 * document's own (another document's is the fallback's). */
static void paint_text(char *out, size_t cap, uint8_t type, css_color col,
		lwc_string *url, css_color current)
{
	char fb[16];
	switch (type) {
	case CSS_PAINT_NONE:
		snprintf(out, cap, "none");
		return;
	case CSS_PAINT_COLOR:
		colour_text(out, cap, col);
		return;
	case CSS_PAINT_CURRENT_COLOR:
		colour_text(out, cap, current);
		return;
	default:
		break;
	}
	if (type == CSS_PAINT_URL_COLOR)
		colour_text(fb, sizeof fb, col);
	else if (type == CSS_PAINT_URL_CURRENT_COLOR)
		colour_text(fb, sizeof fb, current);
	else
		snprintf(fb, sizeof fb, "none");
	if (url != NULL && lwc_string_length(url) > 1 &&
			lwc_string_length(url) < cap - 32 &&
			lwc_string_data(url)[0] == '#' &&
			strspn(lwc_string_data(url) + 1,
			"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:") ==
			lwc_string_length(url) - 1) {
		if (type == CSS_PAINT_URL)
			snprintf(out, cap, "url(%s)", lwc_string_data(url));
		else
			snprintf(out, cap, "url(%s) %s", lwc_string_data(url), fb);
		return;
	}
	snprintf(out, cap, "%s", fb);
}

static void number_text(char *out, size_t cap, css_fixed v)
{
	double d = FIXTOFLT(v);
	if (v >= INTTOFIX(1) || v <= 0) {
		snprintf(out, cap, "%s", v <= 0 ? "0" : "1");
		return;
	}
	if (d < 0)
		d = 0;
	if (d > 1)
		d = 1;
	snprintf(out, cap, "%g", d);
}

static void vals_of(struct html_content *c, const css_computed_style *s,
		struct svals *v)
{
	css_color colour = 0, pc = 0;
	lwc_string *url = NULL;
	css_fixed len = 0;
	css_unit unit = CSS_UNIT_PX;
	uint8_t type;

	css_computed_color(s, &colour);
	colour_text(v->colour, sizeof v->colour, colour);
	type = css_computed_fill(s, &pc, &url);
	paint_text(v->fill, sizeof v->fill, type, pc, url, colour);
	url = NULL;
	pc = 0;
	type = css_computed_stroke(s, &pc, &url);
	paint_text(v->stroke, sizeof v->stroke, type, pc, url, colour);
	len = INTTOFIX(1);
	css_computed_fill_opacity(s, &len);
	number_text(v->fop, sizeof v->fop, len);
	len = INTTOFIX(1);
	css_computed_stroke_opacity(s, &len);
	number_text(v->sop, sizeof v->sop, len);
	len = INTTOFIX(1);
	css_computed_stroke_width(s, &len, &unit);
	if (unit == CSS_UNIT_PX && len == INTTOFIX(1))
		snprintf(v->sw, sizeof v->sw, "1");
	else if (unit == CSS_UNIT_PCT)
		snprintf(v->sw, sizeof v->sw, "%g%%", FIXTOFLT(len));
	else
		snprintf(v->sw, sizeof v->sw, "%g", FIXTOFLT(
				css_unit_len2css_px(s, &c->unit_len_ctx, len, unit)));
	snprintf(v->rule, sizeof v->rule, "%s", css_computed_fill_rule(s) ==
			CSS_FILL_RULE_EVENODD ? "evenodd" : "nonzero");
	snprintf(v->vis, sizeof v->vis, "%s", css_computed_visibility(s) ==
			CSS_VISIBILITY_VISIBLE ? "visible" : "hidden");
}

/* One property of what is written: its value, or inherit where it is the
 * parent's. */
static void put_prop(struct svgw *w, const char *name, const char *v,
		const char *pv, bool *first)
{
	if (!*first)
		puts_(w, ";");
	*first = false;
	puts_(w, name);
	puts_(w, ":");
	if (pv != NULL && strcmp(v, pv) == 0)
		puts_(w, "inherit");
	else
		put_escaped(w, v, strlen(v));
}

static uint64_t fnv(uint64_t h, const void *p, size_t n);
static uint64_t fnv_string(uint64_t h, dom_string *s);
static uint64_t subtree_digest(dom_node *n, uint64_t h, int depth);

/* Whether a name is one XML allows (of the ASCII letters, digits and marks it
 * allows: names beyond ASCII are left out too). */
static bool xml_name(const char *d, size_t l)
{
	size_t i;
	if (l == 0 || (d[0] >= '0' && d[0] <= '9') || d[0] == '-' ||
			d[0] == '.')
		return false;
	for (i = 0; i < l; i++)
		if (strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
				"0123456789-_:.", d[i]) == NULL || d[i] == 0)
			return false;
	return true;
}

static void write_node(struct svgw *w, dom_node *n,
		const css_computed_style *ps, const struct svals *pv, int depth)
{
	dom_node_type type;
	dom_node *ch, *next;
	dom_string *name = NULL, *style_attr = NULL;
	dom_namednodemap *attrs = NULL;
	css_select_results *res = NULL;
	const css_computed_style *s;
	struct svals v;
	uint32_t na = 0;
	bool has_xmlns = false;

	uint64_t h0 = w->h;

	/* (what is read is put into the digest as subtree_digest does, in its
	 * order: the two give the same) */
	if (depth > SVG_DEPTH || w->failed ||
			dom_node_get_node_type(n, &type) != DOM_NO_ERR)
		return;
	w->h = fnv(w->h, &type, sizeof type);
	if (type == DOM_TEXT_NODE || type == DOM_CDATA_SECTION_NODE) {
		dom_string *t = NULL;
		if (dom_node_get_node_value(n, &t) == DOM_NO_ERR) {
			w->h = fnv_string(w->h, t);
			if (t != NULL) {
				put_escaped(w, dom_string_data(t),
						dom_string_byte_length(t));
				dom_string_unref(t);
			}
		}
		return;
	}
	if (type != DOM_ELEMENT_NODE)
		return;
	if (dom_node_get_local_name(n, &name) != DOM_NO_ERR || name == NULL)
		return;
	/* (an element whose name is not XML's, which the HTML parser keeps,
	 * is left out with what is in it: it would make the document fail) */
	if (!xml_name(dom_string_data(name), dom_string_byte_length(name))) {
		dom_string_unref(name);
		w->h = subtree_digest(n, h0, depth);
		return;
	}
	w->h = fnv_string(w->h, name);
	/* (the svg element's own style is its box's) */
	if (depth == 0) {
		s = ps;
	} else {
		res = svg_select(w->c, n, ps, w->root, false);
		s = res != NULL ? res->styles[CSS_PSEUDO_ELEMENT_NONE] : NULL;
	}
	if (s != NULL)
		vals_of(w->c, s, &v);

	puts_(w, "<");
	put_name(w, dom_string_data(name), dom_string_byte_length(name));
	if (dom_node_get_attributes(n, &attrs) == DOM_NO_ERR && attrs != NULL)
		dom_namednodemap_get_length(attrs, &na);
	w->h = fnv(w->h, &na, sizeof na);
	for (uint32_t i = 0; i < na; i++) {
		dom_node *a = NULL;
		dom_string *an = NULL, *av = NULL;
		bool an_ok, av_ok;
		if (dom_namednodemap_item(attrs, i, &a) != DOM_NO_ERR || a == NULL)
			continue;
		an_ok = dom_node_get_node_name(a, &an) == DOM_NO_ERR;
		if (an_ok)
			w->h = fnv_string(w->h, an);
		av_ok = dom_node_get_node_value(a, &av) == DOM_NO_ERR;
		if (av_ok)
			w->h = fnv_string(w->h, av);
		if (an_ok && an != NULL && av_ok) {
			const char *d = dom_string_data(an);
			size_t l = dom_string_byte_length(an);
			/* (no names but XML's: an attribute the HTML parser
			 * kept as "@click" would make the document fail) */
			bool ok = xml_name(d, l);
			if (l == 5 && strncasecmp(d, "xmlns", 5) == 0)
				has_xmlns = true;
			if (ok && s != NULL && l == 5 &&
					strncasecmp(d, "style", 5) == 0) {
				if (av != NULL && style_attr == NULL)
					style_attr = dom_string_ref(av);
				ok = false;
			} else if (ok && s != NULL && handled(d, l)) {
				ok = false;
			}
			if (ok) {
				puts_(w, " ");
				if (memchr(d, ':', l) != NULL)
					put(w, d, l);
				else
					put_name(w, d, l);
				puts_(w, "=\"");
				if (av != NULL)
					put_escaped(w, dom_string_data(av),
							dom_string_byte_length(av));
				puts_(w, "\"");
			}
		}
		if (an != NULL) dom_string_unref(an);
		if (av != NULL) dom_string_unref(av);
		dom_node_unref(a);
	}
	if (attrs != NULL)
		dom_namednodemap_unref(attrs);
	if (depth == 0 && !has_xmlns)
		puts_(w, " xmlns=\"" SVG_NS "\"");
	/* (the styles, after what the style attribute said, whose declarations
	 * they outrank in LunaSVG as they did in the cascade) */
	if (s != NULL) {
		const struct svals *up = depth == 0 ? NULL : pv;
		bool first = true;
		puts_(w, " style=\"");
		if (style_attr != NULL && dom_string_byte_length(style_attr) > 0) {
			put_escaped(w, dom_string_data(style_attr),
					dom_string_byte_length(style_attr));
			puts_(w, ";");
		}
		put_prop(w, "color", v.colour, up ? up->colour : NULL, &first);
		put_prop(w, "fill", v.fill, up ? up->fill : NULL, &first);
		put_prop(w, "stroke", v.stroke, up ? up->stroke : NULL, &first);
		put_prop(w, "fill-opacity", v.fop, up ? up->fop : NULL, &first);
		put_prop(w, "stroke-opacity", v.sop, up ? up->sop : NULL, &first);
		put_prop(w, "stroke-width", v.sw, up ? up->sw : NULL, &first);
		put_prop(w, "fill-rule", v.rule, up ? up->rule : NULL, &first);
		put_prop(w, "visibility", v.vis, up ? up->vis : NULL, &first);
		/* (the svg element's own opacity and display are its box's) */
		if (depth > 0) {
			css_fixed o = INTTOFIX(1);
			css_computed_opacity(s, &o);
			if (o < INTTOFIX(1)) {
				char t[16];
				number_text(t, sizeof t, o);
				put_prop(w, "opacity", t, NULL, &first);
			}
			if (css_computed_display(s, false) == CSS_DISPLAY_NONE)
				put_prop(w, "display", "none", NULL, &first);
		}
		puts_(w, "\"");
	}
	if (style_attr != NULL)
		dom_string_unref(style_attr);
	puts_(w, ">");
	if (dom_node_get_first_child(n, &ch) == DOM_NO_ERR) {
		while (ch != NULL) {
			write_node(w, ch, s != NULL ? s : ps,
					s != NULL ? &v : pv, depth + 1);
			if (dom_node_get_next_sibling(ch, &next) != DOM_NO_ERR)
				next = NULL;
			dom_node_unref(ch);
			ch = next;
		}
	}
	w->h = fnv(w->h, "/", 1);
	puts_(w, "</");
	put_name(w, dom_string_data(name), dom_string_byte_length(name));
	puts_(w, ">");
	dom_string_unref(name);
	if (res != NULL)
		css_select_results_destroy(res);
}

/* ---- pictures kept ------------------------------------------------------ */

/* What an svg element's picture was last made from (on the element, as user
 * data): a digest of its subtree (names, attributes, text), the styles of
 * its box (shared), and the number html/keep.c had given when it was made, or
 * last found the same; and the picture's address. */
struct svg_kept {
	uint64_t digest;
	unsigned seq;
	css_select_results *styles;
	nsurl *url;
};

static void kept_free(struct svg_kept *k)
{
	if (k == NULL)
		return;
	if (k->styles != NULL)
		css_select_results_destroy(k->styles);
	if (k->url != NULL)
		nsurl_unref(k->url);
	free(k);
}

static void kept_handler(dom_node_operation op, dom_string *key, void *data,
		struct dom_node *src, struct dom_node *dst)
{
	(void) key;
	(void) src;
	(void) dst;
	/* (a clone has none of its own) */
	if (op == DOM_NODE_DELETED)
		kept_free(data);
}

static dom_string *kept_key(void)
{
	static dom_string *key;
	if (key == NULL && dom_string_create_interned(
			(const uint8_t *) "__ns_key_svg_kept", 17, &key) !=
			DOM_NO_ERR)
		key = NULL;
	return key;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
	const uint8_t *b = p;
	for (size_t i = 0; i < n; i++)
		h = (h ^ b[i]) * 1099511628211ull;
	return h;
}

static uint64_t fnv_string(uint64_t h, dom_string *s)
{
	size_t n = s != NULL ? dom_string_byte_length(s) : 0;
	h = fnv(h, &n, sizeof n);
	return s != NULL ? fnv(h, dom_string_data(s), n) : h;
}

/* The digest of what is under an svg element and it: what write_node reads
 * of them (every element's name and attributes, every text). */
static uint64_t subtree_digest(dom_node *n, uint64_t h, int depth)
{
	dom_node_type type;
	dom_node *ch, *next;
	dom_string *s = NULL;
	dom_namednodemap *attrs = NULL;
	uint32_t na = 0;

	if (depth > SVG_DEPTH || dom_node_get_node_type(n, &type) != DOM_NO_ERR)
		return h;
	h = fnv(h, &type, sizeof type);
	if (type == DOM_TEXT_NODE || type == DOM_CDATA_SECTION_NODE) {
		if (dom_node_get_node_value(n, &s) == DOM_NO_ERR) {
			h = fnv_string(h, s);
			if (s != NULL)
				dom_string_unref(s);
		}
		return h;
	}
	if (type != DOM_ELEMENT_NODE)
		return h;
	if (dom_node_get_local_name(n, &s) == DOM_NO_ERR) {
		h = fnv_string(h, s);
		if (s != NULL)
			dom_string_unref(s);
	}
	if (dom_node_get_attributes(n, &attrs) == DOM_NO_ERR && attrs != NULL)
		dom_namednodemap_get_length(attrs, &na);
	h = fnv(h, &na, sizeof na);
	for (uint32_t i = 0; i < na; i++) {
		dom_node *a = NULL;
		dom_string *an = NULL, *av = NULL;
		if (dom_namednodemap_item(attrs, i, &a) != DOM_NO_ERR || a == NULL)
			continue;
		if (dom_node_get_node_name(a, &an) == DOM_NO_ERR)
			h = fnv_string(h, an);
		if (dom_node_get_node_value(a, &av) == DOM_NO_ERR)
			h = fnv_string(h, av);
		if (an != NULL) dom_string_unref(an);
		if (av != NULL) dom_string_unref(av);
		dom_node_unref(a);
	}
	if (attrs != NULL)
		dom_namednodemap_unref(attrs);
	if (dom_node_get_first_child(n, &ch) == DOM_NO_ERR) {
		while (ch != NULL) {
			h = subtree_digest(ch, h, depth + 1);
			if (dom_node_get_next_sibling(ch, &next) != DOM_NO_ERR)
				next = NULL;
			dom_node_unref(ch);
			ch = next;
		}
	}
	/* (where the element's children end) */
	return fnv(h, "/", 1);
}

static nsurl *svg_url(struct html_content *c, dom_node *svg,
		const css_computed_style *style, nsurl *was, uint64_t *digest)
{
	struct svgw w = { c, root_style(c), NULL, 0, 0, false,
			14695981039346656037ull };
	uint8_t *b64 = NULL;
	size_t b64_len = 0;
	char *data;
	nsurl *url = NULL;

	if (style == NULL)
		return NULL;
	html_svg_seen = true;
	write_node(&w, svg, style, NULL, 0);
	if (digest != NULL)
		*digest = w.h;
	if (w.failed || w.len == 0 ||
			nsu_base64_encode_alloc((const uint8_t *) w.p, w.len, &b64,
			&b64_len) != NSUERROR_OK) {
		free(w.p);
		return NULL;
	}
	free(w.p);
	data = malloc(b64_len + 32);
	if (data == NULL) {
		free(b64);
		return NULL;
	}
	memcpy(data, "data:image/svg+xml;base64,", 26);
	memcpy(data + 26, b64, b64_len);
	data[26 + b64_len] = 0;
	free(b64);
	/* (what it had already: no new address made) */
	if (was != NULL && nsurl_length(was) == 26 + b64_len &&
			memcmp(nsurl_access(was), data, 26 + b64_len) == 0) {
		free(data);
		return nsurl_ref(was);
	}
	if (nsurl_create(data, &url) != NSERROR_OK)
		url = NULL;
	free(data);
	return url;
}

/* exported interface documented in html/svgstyle.h */
nsurl *html_svg_url(struct html_content *c, dom_node *svg, struct box *box,
		nsurl *was)
{
	struct svg_kept *k = NULL;
	dom_string *key = kept_key();
	uint64_t digest = 0;
	nsurl *url;
	void *old = NULL;
	bool candidate;

	if (box == NULL || box->style == NULL)
		return NULL;
	if (key != NULL && dom_node_get_user_data(svg, key, (void **) &k) !=
			DOM_NO_ERR)
		k = NULL;
	/* Built again, with nothing it is made from changed: the same
	 * subtree, its box's styles the same and what is under it keeping
	 * theirs (html/keep.c: nothing at it or above it, nor any state or
	 * attribute inside it, changed since), and the units and style sheets
	 * the same: the picture it had, not written again. The subtree's
	 * digest (a walk of it) is made only once the rest says so, and
	 * compared with the one made when the picture was written. */
	candidate = k != NULL && was != NULL && k->url != NULL &&
			nsurl_compare(k->url, was, NSURL_COMPLETE) &&
			k->styles != NULL &&
			k->styles->styles[CSS_PSEUDO_ELEMENT_NONE] == box->style &&
			html_keep_on(c) && box->keep_kids == KEEP_KIDS_ALL &&
			html_keep_unchanged(c, svg, k->seq);
	if (candidate) {
		RELAYOUT_TIMED(RELAYOUT_SVG,
				digest = subtree_digest(svg, 14695981039346656037ull, 0));
	}
	if (candidate && k->digest == digest) {
		k->seq = html_keep_now(c);
		html_svg_seen = true;
		html_relayout_spent(RELAYOUT_SVG_KEPT, 0);
		html_keep_svg_kept(c);
		/* (WEBDOG_STYLE=check: written all the same, to compare) */
		if (html_keep_checking()) {
			nsurl *fresh;
			RELAYOUT_TIMED(RELAYOUT_SVG, fresh = svg_url(c, svg,
					box->style, was, NULL));
			if (fresh != was)
				html_keep_compare_svg(c, svg);
			if (fresh != NULL)
				nsurl_unref(fresh);
		}
		return nsurl_ref(was);
	}
	/* (its digest made as it is written, not by a walk of its own) */
	RELAYOUT_TIMED(RELAYOUT_SVG, url = svg_url(c, svg, box->style, was,
			&digest));
	/* (what it was made from, kept for when it is built again) */
	if (key != NULL && url != NULL) {
		struct svg_kept *now = calloc(1, sizeof *now);
		if (now != NULL) {
			now->digest = digest;
			now->seq = html_keep_now(c);
			now->styles = box->styles != NULL ?
					css_select_results_share(box->styles) :
					NULL;
			now->url = nsurl_ref(url);
			if (dom_node_set_user_data(svg, key, now, kept_handler,
					&old) != DOM_NO_ERR) {
				kept_free(now);
				old = NULL;
			}
			kept_free(old);
		}
	}
	return url;
}

/* exported interface documented in html/svgstyle.h */
void html_svg_restyle(struct html_content *c, struct box *box)
{
	nsurl *url;
	if (box == NULL || !svg_box(box->node, box) ||
			css_computed_display(box->style, false) == CSS_DISPLAY_NONE ||
			nsoption_bool(foreground_images) == false)
		return;
	url = html_svg_url(c, box->node, box, box->object != NULL ?
			hlcache_handle_get_url(box->object) : NULL);
	if (url == NULL)
		return;
	RELAYOUT_TIMED(RELAYOUT_SVG_REPLACE,
			html_object_replace(c, url, box, CONTENT_IMAGE));
	nsurl_unref(url);
}

/* exported interface documented in html/svgstyle.h */
css_select_results *html_svg_style(struct html_content *c, dom_node *n)
{
	dom_node *svg = html_svg_root_of(c, n), *path[SVG_DEPTH + 1];
	const css_computed_style *root = root_style(c), *ps;
	css_select_results *res = NULL, *prev = NULL;
	unsigned np = 0;

	if (svg == NULL)
		return NULL;
	if (svg == n) {
		dom_node_unref(svg);
		return NULL;
	}
	/* (the elements from n up to the svg element's children) */
	path[np++] = dom_node_ref(n);
	while (np <= SVG_DEPTH) {
		dom_node *up = NULL;
		dom_node_get_parent_node(path[np - 1], &up);
		if (up == NULL || up == svg) {
			if (up != NULL)
				dom_node_unref(up);
			break;
		}
		path[np++] = up;
	}
	ps = box_for_node(svg)->style;
	while (np > 0) {
		dom_node *e = path[--np];
		res = svg_select(c, e, ps, root, true);
		dom_node_unref(e);
		if (prev != NULL)
			css_select_results_destroy(prev);
		prev = res;
		if (res == NULL)
			break;
		ps = res->styles[CSS_PSEUDO_ELEMENT_NONE];
	}
	while (np > 0)
		dom_node_unref(path[--np]);
	dom_node_unref(svg);
	return res;
}

/* exported interface documented in html/svgstyle.h */
css_select_results *html_style_without_box(struct html_content *c, dom_node *n)
{
	const css_computed_style *root = root_style(c), *ps = NULL;
	css_select_results *res = NULL, *prev = NULL;
	dom_node *path[SVG_DEPTH + 1], *up;
	unsigned np = 0;

	if (c->select_ctx == NULL || root == NULL)
		return NULL;
	/* (the elements from n up to the nearest one that has a box) */
	path[np++] = dom_node_ref(n);
	while ((up = shadow_style_parent(path[np - 1])) != NULL) {
		struct box *b = box_for_node(up);
		if (b != NULL && b->style != NULL) {
			ps = b->style;
			dom_node_unref(up);
			break;
		}
		if (np > SVG_DEPTH) {
			dom_node_unref(up);
			break;
		}
		path[np++] = up;
	}
	while (np > 0) {
		dom_node *e = path[--np];
		if (ps != NULL)
			res = svg_select(c, e, ps, root, true);
		dom_node_unref(e);
		if (prev != NULL)
			css_select_results_destroy(prev);
		prev = res;
		ps = res != NULL ? res->styles[CSS_PSEUDO_ELEMENT_NONE] : NULL;
		res = NULL;
	}
	return prev;
}

/* ---- presentation attributes (css/hints.c) ------------------------------ */

/* exported interface documented in html/svgstyle.h */
bool html_svg_parse_colour(const char *s, css_color *colour)
{
	plutovg_color_t pc;
	int n, l = (int) strlen(s);
	if (l == 0)
		return false;
	n = plutovg_color_parse(&pc, s, l);
	if (n <= 0)
		return false;
	while (n < l && (s[n] == ' ' || s[n] == '\t' || s[n] == '\n' ||
			s[n] == '\r' || s[n] == '\f'))
		n++;
	if (n != l)
		return false;
	*colour = ((css_color) (pc.a * 255 + 0.5f) << 24) |
			((css_color) (pc.r * 255 + 0.5f) << 16) |
			((css_color) (pc.g * 255 + 0.5f) << 8) |
			(css_color) (pc.b * 255 + 0.5f);
	return true;
}

static const char *skip_ws(const char *s)
{
	while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f')
		s++;
	return s;
}

/* exported interface documented in html/svgstyle.h */
bool html_svg_parse_paint(const char *s, nsurl *base, uint8_t *type,
		css_color *colour, lwc_string **url)
{
	char buf[64];
	size_t l;
	s = skip_ws(s);
	*colour = 0;
	*url = NULL;
	l = strlen(s);
	while (l > 0 && (s[l - 1] == ' ' || s[l - 1] == '\t' ||
			s[l - 1] == '\n' || s[l - 1] == '\r'))
		l--;
	if (l == 0 || l >= 1024)
		return false;
	if (l == 4 && strncasecmp(s, "none", 4) == 0) {
		*type = CSS_PAINT_NONE;
		return true;
	}
	if (l == 12 && strncasecmp(s, "currentcolor", 12) == 0) {
		*type = CSS_PAINT_CURRENT_COLOR;
		return true;
	}
	if (l > 4 && strncasecmp(s, "url(", 4) == 0) {
		const char *a = skip_ws(s + 4), *e;
		char q = 0, text[1024];
		size_t tl;
		if (*a == '"' || *a == '\'')
			q = *a++;
		e = q ? strchr(a, q) : strchr(a, ')');
		if (e == NULL)
			return false;
		tl = (size_t) (e - a);
		while (!q && tl > 0 && (a[tl - 1] == ' ' || a[tl - 1] == '\t'))
			tl--;
		if (tl == 0 || tl >= sizeof text)
			return false;
		memcpy(text, a, tl);
		text[tl] = 0;
		if (q)
			e++;
		e = skip_ws(e);
		if (*e != ')')
			return false;
		e = skip_ws(e + 1);
		if (*e == 0 || (size_t) (e - s) >= l) {
			*type = CSS_PAINT_URL;
		} else {
			size_t fl = l - (size_t) (e - s);
			if (fl >= sizeof buf)
				return false;
			memcpy(buf, e, fl);
			buf[fl] = 0;
			if (strcasecmp(buf, "none") == 0)
				*type = CSS_PAINT_URL_NONE;
			else if (strcasecmp(buf, "currentcolor") == 0)
				*type = CSS_PAINT_URL_CURRENT_COLOR;
			else if (html_svg_parse_colour(buf, colour))
				*type = CSS_PAINT_URL_COLOR;
			else
				return false;
		}
		if (text[0] == '#') {
			if (lwc_intern_string(text, tl, url) != lwc_error_ok)
				return false;
		} else {
			nsurl *joined = NULL;
			if (base == NULL || nsurl_join(base, text, &joined) !=
					NSERROR_OK)
				return false;
			if (lwc_intern_string(nsurl_access(joined),
					nsurl_length(joined), url) != lwc_error_ok) {
				nsurl_unref(joined);
				return false;
			}
			nsurl_unref(joined);
		}
		return true;
	}
	if (l >= sizeof buf)
		return false;
	memcpy(buf, s, l);
	buf[l] = 0;
	if (strcasecmp(buf, "inherit") == 0)
		return false;
	if (!html_svg_parse_colour(buf, colour))
		return false;
	*type = CSS_PAINT_COLOR;
	return true;
}
