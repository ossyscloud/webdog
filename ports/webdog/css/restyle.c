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
 * Building again only the part of the box tree a DOM change touches (OSSys):
 * see restyle.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dom/dom.h>
#include <libcss/libcss.h>
#include <nsutils/time.h>

#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/talloc.h"
#include "netsurf/content.h"
#include "content/hlcache.h"
#include "content/content_protected.h"
#include "desktop/selection.h"
#include "css/select.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/box_special.h"
#include "html/box_normalise.h"
#include "html/box_manipulate.h"
#include "html/object.h"
#include "html/anim.h"
#include "html/shadow.h"
#include "html/restyle.h"
#include "html/relayout.h"
#include "html/keep.h"
#include "html/box_inspect.h"
#include "html/transform.h"
#include "html/webinput.h"
#include "html/form_internal.h"
#include "html/html_layer.h"
#include "html/webfont.h"
#include "html/svgstyle.h"
#include "html/webstate.h"
#include "css/utils.h"
#include "utils/nsoption.h"

/** Changes noted before the whole tree is built instead. */
#define RESTYLE_NOTES 32
/** Elements a part may hold (with what is under them) before the whole
 * tree is built instead: a part is built at once, the whole tree a few
 * elements at a time, between which the browser goes on answering. */
#define RESTYLE_MOST_ELEMENTS 1500
/** Elements under an element whose own style changed that may have theirs
 * composed again with what they inherit, from what libcss kept of their
 * selection (nscss_compose_again), before its part is built instead:
 * composing is a small part of selecting. */
#define RESTYLE_MOST_COMPOSED 200000

struct restyle_note {
	dom_node *node;		/**< the element (referenced) */
	bool own;		/**< its own style may change */
	bool siblings;		/**< its following siblings' styles may */
	bool state;		/**< only its state changed (html/webstate.c):
				 * its new styles may be given in place */
	bool inplace;		/**< only its own style may change (an
				 * attribute html_restyle_attr_own passes, or
				 * html_restyle_element): its new styles, and
				 * those under it where what they inherit
				 * changed, may be given in place, laid out */
	bool svg;		/**< (OSSys) an inline SVG whose elements
				 * changed (not it): its picture is made
				 * again, html/svgstyle.c */
};

/* One :has() of the sheets: what its anchor must have, and what its
 * selectors test (copied from libcss's css_has_dep, names referenced). */
struct has_occ {
	uint32_t flags;		/**< CSS_HAS_DEP_*, and HAS_OCC_STATE */
	lwc_string *anchor;	/**< or NULL: any element */
	uint8_t anchor_kind;
	unsigned n;
	uint8_t *kinds;
	lwc_string **names;
};
/** a state (:hover, :focus...) is tested in it (html/webstate.c says when
 * one changes) */
#define HAS_OCC_STATE 0x100u
/** :has()s followed one by one, at most; past them, the whole tree */
#define HAS_OCC_MOST 64
/** elements noted as anchors for one change, at most (and elements looked
 * at among earlier siblings); past them, the whole tree */
#define HAS_ANCHORS_MOST 16
#define HAS_SIBLINGS_MOST 2000

struct html_restyle {
	bool whole;		/**< only the whole tree's building shows it */
	unsigned n;
	struct restyle_note notes[RESTYLE_NOTES];
	/** the element whose attribute change was just noted (the
	 * DOMSubtreeModified that follows it is the same change) */
	dom_node *attr_target;
	/** the style sheets' sibling dependencies, for deps_ctx */
	bool deps_valid;
	css_select_ctx *deps_ctx;
	uint32_t deps_sheets;
	uint32_t deps_flags;
	lwc_string **deps_names;
	uint8_t *deps_kinds;
	unsigned deps_n, deps_cap;
	/** what the compounds before a descendant or child combinator test
	 * (css_stylesheet_descendant_dependencies): kinds CSS_SIBLING_DEP_CLASS,
	 * _ID and _ATTRIBUTE (pseudo-classes as the attributes NetSurf matches
	 * them by), and whether any attribute may matter */
	uint32_t desc_flags;
	bool desc_any;
	lwc_string **desc_names;
	uint8_t *desc_kinds;
	unsigned desc_n, desc_cap;
	/** each :has() of the sheets (css_stylesheet_has_dependencies), for
	 * finding the elements a change may restyle through it */
	struct has_occ *occ;
	unsigned n_occ, occ_cap;
	bool occ_failed;
	/** what the last part took (ms) */
	unsigned took;
	/** parts built again, restyled in place (state), and wholes asked
	 * for by a change of state */
	unsigned rebuilt, painted, wholes;
	/** elements whose styles were composed again in place, not selected
	 * (for the tests) */
	unsigned composed;
};

static bool in_document(dom_node *n);
static void checked_attr(html_content *c, dom_node *node,
		struct dom_event *evt);
static bool note_add(html_content *c, struct html_restyle *r, dom_node *node,
		bool own, bool siblings, bool state, bool inplace);

/* What a change at an element is, for :has(). */
enum has_change {
	HAS_ATTR,	/**< an attribute of it (the event says which) */
	HAS_CHILDREN,	/**< its children, or their text */
	HAS_SUBTREE,	/**< it, and what is under it, put in or taken out */
	HAS_STATE	/**< a state of it */
};
static bool has_narrow(html_content *c, struct html_restyle *r, dom_node *e,
		enum has_change how, struct dom_event *evt);
static dom_node *parent_element(dom_node *n);

/* ---- the style sheets' sibling dependencies ------------------------------ */

static void deps_clear(struct html_restyle *r)
{
	for (unsigned i = 0; i < r->deps_n; i++)
		lwc_string_unref(r->deps_names[i]);
	for (unsigned i = 0; i < r->n_occ; i++) {
		struct has_occ *o = &r->occ[i];
		if (o->anchor != NULL)
			lwc_string_unref(o->anchor);
		for (unsigned j = 0; j < o->n; j++)
			lwc_string_unref(o->names[j]);
		free(o->names);
		free(o->kinds);
	}
	r->n_occ = 0;
	r->occ_failed = false;
	for (unsigned i = 0; i < r->desc_n; i++)
		lwc_string_unref(r->desc_names[i]);
	r->desc_n = 0;
	r->desc_flags = 0;
	r->desc_any = false;
	r->deps_n = 0;
	r->deps_flags = 0;
	r->deps_valid = false;
}

static void deps_name(void *pw, css_sibling_dep_kind kind, lwc_string *name)
{
	struct html_restyle *r = pw;
	bool match;

	/* A pseudo-class, by what NetSurf matches it by (css/select.c): :link
	 * and :visited by an element's href; the states (:hover, :focus,
	 * :checked...) change as html/webstate.c says, which follows them
	 * itself; :lang by an element's lang (its own; an ancestor's change
	 * restyles what is under it), and :defined changes only as a custom
	 * element is made (the whole tree is built again then); any other,
	 * by anything. */
	if (kind == CSS_SIBLING_DEP_PSEUDO || kind == CSS_SIBLING_DEP_HAS_PSEUDO) {
		static const char *const never[] = { "hover", "active", "focus",
			"target", "checked",
			"left", "right", "first", "defined", "focus-within",
			"focus-visible", "placeholder-shown", "indeterminate",
			"modal", "popover-open", NULL };
		const char *s = lwc_string_data(name);
		size_t len = lwc_string_length(name);
		bool has = kind == CSS_SIBLING_DEP_HAS_PSEUDO;
		for (int k = 0; never[k] != NULL; k++)
			if (strlen(never[k]) == len &&
					strncasecmp(never[k], s, len) == 0)
				return;
		if (len == 4 && strncasecmp(s, "lang", 4) == 0) {
			lwc_string *la = NULL;
			if (lwc_intern_string("lang", 4, &la) == lwc_error_ok) {
				deps_name(pw, has ? CSS_SIBLING_DEP_HAS_ATTRIBUTE :
						CSS_SIBLING_DEP_ATTRIBUTE, la);
				lwc_string_unref(la);
				return;
			}
		}
		/* (:default by the checked and selected attributes) */
		if (len == 7 && strncasecmp(s, "default", 7) == 0) {
			lwc_string *ch = NULL, *se = NULL;
			if (lwc_intern_string("checked", 7, &ch) == lwc_error_ok &&
					lwc_intern_string("selected", 8, &se) ==
					lwc_error_ok) {
				deps_name(pw, has ? CSS_SIBLING_DEP_HAS_ATTRIBUTE :
						CSS_SIBLING_DEP_ATTRIBUTE, ch);
				deps_name(pw, has ? CSS_SIBLING_DEP_HAS_ATTRIBUTE :
						CSS_SIBLING_DEP_ATTRIBUTE, se);
				lwc_string_unref(ch);
				lwc_string_unref(se);
				return;
			}
			if (ch != NULL)
				lwc_string_unref(ch);
		}
		if ((len == 4 && strncasecmp(s, "link", 4) == 0) ||
				(len == 7 && strncasecmp(s, "visited", 7) == 0)) {
			lwc_string *href = NULL;
			if (lwc_intern_string("href", 4, &href) == lwc_error_ok) {
				deps_name(pw, has ? CSS_SIBLING_DEP_HAS_ATTRIBUTE :
						CSS_SIBLING_DEP_ATTRIBUTE, href);
				lwc_string_unref(href);
				return;
			}
		}
		r->deps_flags |= has ? CSS_SIBLING_DEP_HAS_ANY :
				CSS_SIBLING_DEP_ANY;
		return;
	}
	for (unsigned i = 0; i < r->deps_n; i++)
		if (r->deps_kinds[i] == kind && lwc_string_caseless_isequal(
				r->deps_names[i], name, &match) == lwc_error_ok &&
				match)
			return;
	if (r->deps_n == r->deps_cap) {
		unsigned cap = r->deps_cap == 0 ? 32 : r->deps_cap * 2;
		lwc_string **names = realloc(r->deps_names, cap * sizeof *names);
		uint8_t *kinds;
		if (names == NULL) {
			r->deps_flags |= CSS_SIBLING_DEP_ANY;
			return;
		}
		r->deps_names = names;
		kinds = realloc(r->deps_kinds, cap);
		if (kinds == NULL) {
			r->deps_flags |= CSS_SIBLING_DEP_ANY;
			return;
		}
		r->deps_kinds = kinds;
		r->deps_cap = cap;
	}
	r->deps_names[r->deps_n] = lwc_string_ref(name);
	r->deps_kinds[r->deps_n] = kind;
	r->deps_n++;
}

static void desc_add(struct html_restyle *r, css_sibling_dep_kind kind,
		lwc_string *name)
{
	if (r->desc_n == r->desc_cap) {
		unsigned cap = r->desc_cap == 0 ? 64 : r->desc_cap * 2;
		lwc_string **names = realloc(r->desc_names, cap * sizeof *names);
		uint8_t *kinds;
		if (names == NULL) {
			r->desc_any = true;
			return;
		}
		r->desc_names = names;
		kinds = realloc(r->desc_kinds, cap);
		if (kinds == NULL) {
			r->desc_any = true;
			return;
		}
		r->desc_kinds = kinds;
		r->desc_cap = cap;
	}
	r->desc_names[r->desc_n] = lwc_string_ref(name);
	r->desc_kinds[r->desc_n] = (uint8_t) kind;
	r->desc_n++;
}

/* A name a compound before a descendant or child combinator tests
 * (css_stylesheet_descendant_dependencies), kept as what an attribute's
 * change may reach. A pseudo-class by what NetSurf matches it by: the
 * states, html/webstate.c says when one changes (what is under the element
 * is styled again then); the structural ones and :empty change with the
 * element's siblings or children (html/keep.c), :is(), :where(), :not() and
 * :has() by the compounds in them (reported too, :has()'s answers followed
 * by has_narrow); some by an attribute; any other, by any. */
static void desc_name(void *pw, css_sibling_dep_kind kind, lwc_string *name)
{
	static const char *const none[] = { "hover", "active", "focus",
		"focus-visible", "focus-within", "modal", "popover-open",
		"defined", "left", "right", "first", "scope", "root", "empty",
		"first-child", "last-child", "only-child", "nth-child",
		"nth-last-child", "first-of-type", "last-of-type",
		"only-of-type", "nth-of-type", "nth-last-of-type", "is",
		"where", "not", "has", NULL };
	static const char *const by[][2] = { { "link", "href" },
		{ "visited", "href" }, { "any-link", "href" },
		{ "target", "id" }, { "checked", "checked" },
		{ "default", "checked" }, { "default", "selected" },
		{ "indeterminate", "indeterminate" },
		{ "enabled", "disabled" }, { "disabled", "disabled" },
		{ "required", "required" }, { "optional", "required" },
		{ "read-only", "readonly" }, { "read-only", "disabled" },
		{ "read-only", "contenteditable" },
		{ "read-write", "readonly" }, { "read-write", "disabled" },
		{ "read-write", "contenteditable" },
		{ "placeholder-shown", "placeholder" },
		{ "placeholder-shown", "value" }, { "open", "open" },
		{ "lang", "lang" }, { "dir", "dir" }, { NULL, NULL } };
	struct html_restyle *r = pw;
	if (kind == CSS_SIBLING_DEP_PSEUDO) {
		const char *t = lwc_string_data(name);
		size_t len = lwc_string_length(name);
		bool known = false;
		for (int k = 0; none[k] != NULL; k++)
			if (strlen(none[k]) == len &&
					strncasecmp(none[k], t, len) == 0)
				return;
		for (int k = 0; by[k][0] != NULL; k++) {
			lwc_string *attr = NULL;
			if (strlen(by[k][0]) != len ||
					strncasecmp(by[k][0], t, len) != 0)
				continue;
			known = true;
			if (lwc_intern_string(by[k][1], strlen(by[k][1]),
					&attr) != lwc_error_ok) {
				r->desc_any = true;
				return;
			}
			desc_add(r, CSS_SIBLING_DEP_ATTRIBUTE, attr);
			lwc_string_unref(attr);
		}
		if (!known)
			r->desc_any = true;
		return;
	}
	if (kind == CSS_SIBLING_DEP_CLASS || kind == CSS_SIBLING_DEP_ID ||
			kind == CSS_SIBLING_DEP_ATTRIBUTE)
		desc_add(r, kind, name);
}

static bool desc_has(struct html_restyle *r, css_sibling_dep_kind kind,
		const char *s, size_t len)
{
	if (len == 0)
		return false;
	for (unsigned i = 0; i < r->desc_n; i++)
		if (r->desc_kinds[i] == kind &&
				lwc_string_length(r->desc_names[i]) == len &&
				strncasecmp(lwc_string_data(r->desc_names[i]),
						s, len) == 0)
			return true;
	return false;
}

/* One :has() of a sheet (css_stylesheet_has_dependencies), copied. Its
 * pseudo-classes by what NetSurf matches them by, as deps_name has them:
 * the states, which html/webstate.c tells of; :link and :visited by href;
 * those that never match, or change only as the whole tree is built
 * again, by nothing; any other, by any change. */
static void occ_add(void *pw, const css_has_dep *dep)
{
	static const char *const states[] = { "hover", "active", "focus",
		"target", "checked", "focus-within", "focus-visible",
		"placeholder-shown", "indeterminate", "modal", "popover-open",
		"enabled", "disabled", "required", "optional", "read-only",
		"read-write", "open", NULL };
	static const char *const never[] = { "left", "right", "first",
		"defined", NULL };
	struct html_restyle *r = pw;
	struct has_occ *o;
	if (r->occ_failed)
		return;
	if (r->n_occ == HAS_OCC_MOST) {
		r->occ_failed = true;
		return;
	}
	if (r->n_occ == r->occ_cap) {
		unsigned cap = r->occ_cap == 0 ? 8 : r->occ_cap * 2;
		struct has_occ *g = realloc(r->occ, cap * sizeof *g);
		if (g == NULL) {
			r->occ_failed = true;
			return;
		}
		r->occ = g;
		r->occ_cap = cap;
	}
	o = &r->occ[r->n_occ];
	memset(o, 0, sizeof *o);
	o->flags = dep->flags;
	o->anchor = dep->anchor != NULL ? lwc_string_ref(dep->anchor) : NULL;
	o->anchor_kind = (uint8_t) dep->anchor_kind;
	if (dep->n > 0) {
		o->kinds = malloc(dep->n);
		o->names = malloc(dep->n * sizeof *o->names);
		if (o->kinds == NULL || o->names == NULL) {
			free(o->kinds);
			free(o->names);
			if (o->anchor != NULL)
				lwc_string_unref(o->anchor);
			r->occ_failed = true;
			return;
		}
	}
	for (uint32_t i = 0; i < dep->n; i++) {
		lwc_string *name = dep->names[i];
		uint8_t kind = dep->kinds[i];
		if (kind == CSS_SIBLING_DEP_HAS_PSEUDO) {
			const char *t = lwc_string_data(name);
			size_t len = lwc_string_length(name);
			int k;
			bool known = false;
			for (k = 0; states[k] != NULL; k++)
				if (strlen(states[k]) == len &&
						strncasecmp(states[k], t, len) == 0) {
					o->flags |= HAS_OCC_STATE;
					known = true;
				}
			for (k = 0; never[k] != NULL; k++)
				if (strlen(never[k]) == len &&
						strncasecmp(never[k], t, len) == 0)
					known = true;
			if (known)
				continue;
			if ((len == 4 && strncasecmp(t, "link", 4) == 0) ||
					(len == 7 && strncasecmp(t, "visited",
							7) == 0) ||
					(len == 4 && strncasecmp(t, "lang",
							4) == 0)) {
				bool la = t[1] == 'a' || t[1] == 'A';
				if (lwc_intern_string(la ? "lang" : "href", 4,
						&name) !=
						lwc_error_ok) {
					o->flags |= CSS_HAS_DEP_ANY;
					continue;
				}
				o->kinds[o->n] = CSS_SIBLING_DEP_HAS_ATTRIBUTE;
				o->names[o->n++] = name;
				continue;
			}
			o->flags |= CSS_HAS_DEP_ANY;
			continue;
		}
		o->kinds[o->n] = kind;
		o->names[o->n++] = lwc_string_ref(name);
	}
	r->n_occ++;
}

/* The dependencies of the document's sheets (worked out again when its
 * selection context or the number of its sheets changes). False if there
 * is no context. */
static bool deps_of(html_content *c, struct html_restyle *r)
{
	uint32_t count = 0;
	if (c->select_ctx == NULL)
		return false;
	if (css_select_ctx_count_sheets(c->select_ctx, &count) != CSS_OK)
		return false;
	if (r->deps_valid && r->deps_ctx == c->select_ctx &&
			r->deps_sheets == count)
		return true;
	deps_clear(r);
	for (uint32_t i = 0; i < count; i++) {
		const css_stylesheet *sheet = NULL;
		if (css_select_ctx_get_sheet(c->select_ctx, i, &sheet) ==
				CSS_OK && sheet != NULL) {
			css_stylesheet_sibling_dependencies(sheet,
					&r->deps_flags, deps_name, r);
			css_stylesheet_descendant_dependencies(sheet,
					&r->desc_flags, desc_name, r);
		}
	}
	if (r->desc_flags & CSS_DESC_DEP_ANY)
		r->desc_any = true;
	if (r->deps_flags & CSS_SIBLING_DEP_HAS) {
		for (uint32_t i = 0; i < count; i++) {
			const css_stylesheet *sheet = NULL;
			if (css_select_ctx_get_sheet(c->select_ctx, i, &sheet) ==
					CSS_OK && sheet != NULL)
				css_stylesheet_has_dependencies(sheet, occ_add,
						r);
		}
	}
	r->deps_ctx = c->select_ctx;
	r->deps_sheets = count;
	r->deps_valid = true;
	return true;
}

static bool deps_has(struct html_restyle *r, css_sibling_dep_kind kind,
		const char *s, size_t len)
{
	if (len == 0)
		return false;
	for (unsigned i = 0; i < r->deps_n; i++)
		if (r->deps_kinds[i] == kind &&
				lwc_string_length(r->deps_names[i]) == len &&
				strncasecmp(lwc_string_data(r->deps_names[i]),
						s, len) == 0)
			return true;
	return false;
}

/* Whether a word is among the space-separated words of a list. */
static bool word_in(const char *w, size_t wl, const char *list, size_t ll)
{
	size_t i = 0;
	while (i < ll) {
		size_t j;
		while (i < ll && (list[i] == ' ' || list[i] == '\t' ||
				list[i] == '\n' || list[i] == '\r' ||
				list[i] == '\f'))
			i++;
		j = i;
		while (j < ll && list[j] != ' ' && list[j] != '\t' &&
				list[j] != '\n' && list[j] != '\r' &&
				list[j] != '\f')
			j++;
		if (j - i == wl && memcmp(list + i, w, wl) == 0)
			return true;
		i = j;
	}
	return false;
}

/* Whether a class in a but not in b is one of a kind of the sheets'
 * dependencies. */
static bool classes_matter(struct html_restyle *r, css_sibling_dep_kind kind,
		const char *a, size_t al, const char *b, size_t bl)
{
	size_t i = 0;
	while (i < al) {
		size_t j;
		while (i < al && (a[i] == ' ' || a[i] == '\t' || a[i] == '\n' ||
				a[i] == '\r' || a[i] == '\f'))
			i++;
		j = i;
		while (j < al && a[j] != ' ' && a[j] != '\t' && a[j] != '\n' &&
				a[j] != '\r' && a[j] != '\f')
			j++;
		if (j > i && !word_in(a + i, j - i, b, bl) &&
				deps_has(r, kind, a + i, j - i))
			return true;
		i = j;
	}
	return false;
}

/* Whether an attribute change (a DOMAttrModified event) changes a class,
 * an id or an attribute the sheets' dependencies name: those before a
 * sibling combinator (has false: the element's following siblings' styles
 * may change), or in :has()'s selectors (has true: what :has() matches may
 * change). */
static bool attr_matters(struct html_restyle *r, struct dom_event *evt,
		bool has)
{
	dom_string *name = NULL, *prev = NULL, *now = NULL;
	const char *p = "", *v = "";
	size_t pl = 0, vl = 0;
	bool matters;
	css_sibling_dep_kind kclass = has ? CSS_SIBLING_DEP_HAS_CLASS :
			CSS_SIBLING_DEP_CLASS;
	css_sibling_dep_kind kid = has ? CSS_SIBLING_DEP_HAS_ID :
			CSS_SIBLING_DEP_ID;
	css_sibling_dep_kind kattr = has ? CSS_SIBLING_DEP_HAS_ATTRIBUTE :
			CSS_SIBLING_DEP_ATTRIBUTE;

	if (r->deps_flags & (has ? CSS_SIBLING_DEP_HAS_ANY :
			CSS_SIBLING_DEP_ANY))
		return true;
	if (r->deps_n == 0)
		return false;
	if (dom_mutation_event_get_attr_name((dom_mutation_event *) evt,
			&name) != DOM_NO_ERR || name == NULL)
		return true;
	dom_mutation_event_get_prev_value((dom_mutation_event *) evt, &prev);
	dom_mutation_event_get_new_value((dom_mutation_event *) evt, &now);
	if (prev != NULL) {
		p = dom_string_data(prev);
		pl = dom_string_byte_length(prev);
	}
	if (now != NULL) {
		v = dom_string_data(now);
		vl = dom_string_byte_length(now);
	}
	matters = deps_has(r, kattr, dom_string_data(name),
			dom_string_byte_length(name));
	if (!matters && dom_string_caseless_isequal(name, corestring_dom_class))
		matters = classes_matter(r, kclass, p, pl, v, vl) ||
				classes_matter(r, kclass, v, vl, p, pl);
	else if (!matters && dom_string_caseless_isequal(name,
			corestring_dom_id))
		matters = deps_has(r, kid, p, pl) || deps_has(r, kid, v, vl);
	dom_string_unref(name);
	if (prev != NULL)
		dom_string_unref(prev);
	if (now != NULL)
		dom_string_unref(now);
	return matters;
}

/* Whether a class in a but not in b is one compounds before a descendant or
 * child combinator test. */
static bool desc_classes(struct html_restyle *r, const char *a, size_t al,
		const char *b, size_t bl)
{
	size_t i = 0;
	while (i < al) {
		size_t j;
		while (i < al && (a[i] == ' ' || a[i] == '\t' || a[i] == '\n' ||
				a[i] == '\r' || a[i] == '\f'))
			i++;
		j = i;
		while (j < al && a[j] != ' ' && a[j] != '\t' && a[j] != '\n' &&
				a[j] != '\r' && a[j] != '\f')
			j++;
		if (j > i && !word_in(a + i, j - i, b, bl) &&
				desc_has(r, CSS_SIBLING_DEP_CLASS, a + i, j - i))
			return true;
		i = j;
	}
	return false;
}

/* Whether an attribute change (a DOMAttrModified event) can change the
 * selection of no element under its element: one of the attributes only
 * selectors (and the element's own presentational hints, and box) read, a
 * class, id (with box false: the box keeps the id), style, data- or aria-
 * attribute, and none that a compound before a descendant or child
 * combinator tests. */
static bool attr_own(struct html_restyle *r, struct dom_event *evt, bool box)
{
	dom_string *name = NULL, *prev = NULL, *now = NULL;
	const char *n, *p = "", *v = "";
	size_t nl, pl = 0, vl = 0;
	bool own;

	if (shadow_trees_exist || r->desc_any)
		return false;
	if (dom_mutation_event_get_attr_name((dom_mutation_event *) evt,
			&name) != DOM_NO_ERR || name == NULL)
		return false;
	n = dom_string_data(name);
	nl = dom_string_byte_length(name);
	if (!dom_string_caseless_isequal(name, corestring_dom_class) &&
			!dom_string_caseless_isequal(name, corestring_dom_style) &&
			(box || !dom_string_caseless_isequal(name,
					corestring_dom_id)) &&
			!(nl > 5 && strncasecmp(n, "data-", 5) == 0) &&
			!(nl > 5 && strncasecmp(n, "aria-", 5) == 0)) {
		dom_string_unref(name);
		return false;
	}
	dom_mutation_event_get_prev_value((dom_mutation_event *) evt, &prev);
	dom_mutation_event_get_new_value((dom_mutation_event *) evt, &now);
	if (prev != NULL) {
		p = dom_string_data(prev);
		pl = dom_string_byte_length(prev);
	}
	if (now != NULL) {
		v = dom_string_data(now);
		vl = dom_string_byte_length(now);
	}
	own = !desc_has(r, CSS_SIBLING_DEP_ATTRIBUTE, n, nl);
	if (own && dom_string_caseless_isequal(name, corestring_dom_class))
		own = !desc_classes(r, p, pl, v, vl) &&
				!desc_classes(r, v, vl, p, pl);
	else if (own && dom_string_caseless_isequal(name, corestring_dom_id))
		own = !desc_has(r, CSS_SIBLING_DEP_ID, p, pl) &&
				!desc_has(r, CSS_SIBLING_DEP_ID, v, vl);
	dom_string_unref(name);
	if (prev != NULL)
		dom_string_unref(prev);
	if (now != NULL)
		dom_string_unref(now);
	return own;
}

/* ---- noting changes ------------------------------------------------------- */

static struct html_restyle *restyle_of(html_content *c)
{
	if (c->restyle == NULL)
		c->restyle = calloc(1, sizeof *c->restyle);
	return c->restyle;
}

/* exported interface documented in html/restyle.h */
bool html_restyle_deps(html_content *c, uint32_t *flags)
{
	struct html_restyle *r = restyle_of(c);
	if (r == NULL || !deps_of(c, r))
		return false;
	*flags = r->deps_flags;
	return true;
}

/* exported interface documented in html/restyle.h */
bool html_restyle_attr_siblings(html_content *c, struct dom_event *evt)
{
	struct html_restyle *r = restyle_of(c);
	if (r == NULL || !deps_of(c, r))
		return true;
	return attr_matters(r, evt, false);
}

/* exported interface documented in html/restyle.h */
bool html_restyle_attr_own(html_content *c, struct dom_event *evt)
{
	struct html_restyle *r = restyle_of(c);
	if (r == NULL || !deps_of(c, r))
		return false;
	return attr_own(r, evt, false);
}

static void notes_clear(struct html_restyle *r)
{
	for (unsigned i = 0; i < r->n; i++)
		dom_node_unref(r->notes[i].node);
	r->n = 0;
	r->attr_target = NULL;
}

/* exported interface documented in html/restyle.h */
bool html_restyle_waiting(html_content *c)
{
	return c->restyle != NULL && (c->restyle->n > 0 || c->restyle->whole);
}

/* exported interface documented in html/restyle.h */
void html_restyle_whole(html_content *c)
{
	struct html_restyle *r = restyle_of(c);
	if (r != NULL) {
		notes_clear(r);
		r->whole = true;
	}
}

/* exported interface documented in html/restyle.h */
bool html_restyle_is_whole(html_content *c)
{
	return c->restyle == NULL || c->restyle->whole;
}

static bool note_svg(html_content *c, struct html_restyle *r, dom_node *svg);

/* exported interface documented in html/restyle.h */
bool html_restyle_note(html_content *c, dom_node *node, struct dom_event *evt)
{
	struct html_restyle *r = restyle_of(c);
	bool own, siblings, inplace = false;
	dom_node_type type;

	if (r == NULL)
		return false;
	if (r->whole)
		return false;
	/* (DOMSubtreeModified at the element whose attribute changed: the
	 * same change, noted already) */
	if (evt == NULL && node == r->attr_target) {
		r->attr_target = NULL;
		return true;
	}
	r->attr_target = evt != NULL ? node : NULL;
	if (dom_node_get_node_type(node, &type) != DOM_NO_ERR) {
		{ html_relayout_why("not a node"); html_keep_forget(c); html_restyle_whole(c); }
		return false;
	}
	/* (a tree being made before it is put in the document: what it
	 * changes is noted when it is put there) */
	if (type == DOM_DOCUMENT_FRAGMENT_NODE)
		return true;
	if (type != DOM_ELEMENT_NODE || !deps_of(c, r) ||
			(shadow_trees_exist && shadow_in_tree(node))) {
		{ html_relayout_why("not an element, no deps or shadow"); html_keep_forget(c); html_restyle_whole(c); }
		return false;
	}
	if (!in_document(node))
		return true;
	/* (:has(): what it matches may change, and with it any element's
	 * style: the whole tree is built again; html_restyle_subtree for
	 * elements put in or taken out) */
	if ((r->deps_flags & CSS_SIBLING_DEP_HAS) &&
			(evt != NULL ? attr_matters(r, evt, true) :
			(r->deps_flags & CSS_SIBLING_DEP_HAS_STRUCTURE) != 0) &&
			!has_narrow(c, r, node, evt != NULL ? HAS_ATTR :
					HAS_CHILDREN, evt)) {
		{ html_relayout_why(":has()"); html_keep_forget(c); html_restyle_whole(c); }
		return false;
	}
	/* (OSSys: an element inside an inline SVG, which has no boxes of its
	 * own, or the svg element's children: its picture is made again;
	 * nothing outside it is selected otherwise but through :has()) */
	if (html_svg_seen && html_svg_namespace(node)) {
		dom_node *svg = html_svg_root_of(c, node);
		if (svg != NULL && (svg != node || (evt == NULL &&
				!(r->deps_flags & (CSS_SIBLING_DEP_EMPTY_USED |
				CSS_SIBLING_DEP_EMPTY))))) {
			bool noted = note_svg(c, r, svg);
			dom_node_unref(svg);
			return noted;
		}
		if (svg != NULL)
			dom_node_unref(svg);
	}
	/* (OSSys: the checked attribute of a radio button, or the selected
	 * attribute of an option, which its checkedness or selectedness
	 * follows while no script or user set it: the others of its group or
	 * select may have changed with it) */
	if (evt != NULL)
		checked_attr(c, node, evt);
	if (evt != NULL) {
		own = true;
		siblings = attr_matters(r, evt, false);
		/* (what is under it only through what they inherit) */
		inplace = !siblings && attr_own(r, evt, true);
	} else {
		/* (its children changed: its own style only through :empty) */
		own = (r->deps_flags & CSS_SIBLING_DEP_EMPTY_USED) != 0;
		siblings = (r->deps_flags & CSS_SIBLING_DEP_EMPTY) != 0;
	}
	return note_add(c, r, node, own, siblings, false, inplace);
}

/* (OSSys) After a change of an input's checked or an option's selected
 * attribute: the input's radio button group, or the option's select, told
 * of what its checkedness or selectedness now is. */
static void checked_attr(html_content *c, dom_node *node,
		struct dom_event *evt)
{
	dom_string *name = NULL;
	dom_html_element_type tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
	if (dom_html_element_get_tag_type(node, &tag) != DOM_NO_ERR ||
			(tag != DOM_HTML_ELEMENT_TYPE_INPUT &&
			 tag != DOM_HTML_ELEMENT_TYPE_OPTION))
		return;
	if (dom_mutation_event_get_attr_name((dom_mutation_event *) evt,
			&name) != DOM_NO_ERR || name == NULL)
		return;
	if (tag == DOM_HTML_ELEMENT_TYPE_INPUT &&
			dom_string_byte_length(name) == 7 &&
			strncasecmp(dom_string_data(name), "checked", 7) == 0)
		html_state_checked(c, node, true);
	else if (tag == DOM_HTML_ELEMENT_TYPE_OPTION &&
			dom_string_caseless_isequal(name, corestring_dom_selected))
		html_state_options_changed(c, node);
	dom_string_unref(name);
}

/* Adds a change at an element to what is noted. */
static bool note_add(html_content *c, struct html_restyle *r, dom_node *node,
		bool own, bool siblings, bool state, bool inplace)
{
	for (unsigned i = 0; i < r->n; i++) {
		if (r->notes[i].node == node && r->notes[i].svg) {
			/* (and its elements changed: its part is built
			 * again, which makes its picture again) */
			r->notes[i].svg = false;
			r->notes[i].own = own;
			r->notes[i].siblings = siblings;
			r->notes[i].state = false;
			r->notes[i].inplace = false;
			return true;
		}
		if (r->notes[i].node == node) {
			r->notes[i].own |= own;
			r->notes[i].siblings |= siblings;
			r->notes[i].state &= state;
			r->notes[i].inplace &= inplace;
			return true;
		}
	}
	if (r->n == RESTYLE_NOTES) {
		{ html_relayout_why("more than 32 notes"); html_restyle_whole(c); }
		return false;
	}
	r->notes[r->n].node = dom_node_ref(node);
	r->notes[r->n].own = own;
	r->notes[r->n].siblings = siblings;
	r->notes[r->n].state = state;
	r->notes[r->n].inplace = inplace;
	r->notes[r->n].svg = false;
	r->n++;
	return true;
}

/* (OSSys) Adds a change inside an inline SVG to what is noted. */
static bool note_svg(html_content *c, struct html_restyle *r, dom_node *svg)
{
	for (unsigned i = 0; i < r->n; i++) {
		if (r->notes[i].node == svg) {
			/* (noted for itself: its part is built again) */
			if (!r->notes[i].svg) {
				r->notes[i].state = false;
				r->notes[i].inplace = false;
			}
			return true;
		}
	}
	if (r->n == RESTYLE_NOTES) {
		{ html_relayout_why("more than 32 notes"); html_restyle_whole(c); }
		return false;
	}
	r->notes[r->n].node = dom_node_ref(svg);
	r->notes[r->n].own = false;
	r->notes[r->n].siblings = false;
	r->notes[r->n].state = false;
	r->notes[r->n].inplace = false;
	r->notes[r->n].svg = true;
	r->n++;
	return true;
}

/* exported interface documented in html/restyle.h */
void html_restyle_state(html_content *c, dom_node *node, bool siblings,
		bool has)
{
	struct html_restyle *r = restyle_of(c);
	bool noted;

	if (r == NULL || c->had_initial_layout == false)
		return;
	/* (its style and those under it, and with siblings its following
	 * siblings', are not kept: html/keep.c) */
	html_keep_state(c, node, siblings);
	/* (:has() with the state in it: what it matches, any element's
	 * style, may change; and a shadow tree's elements) */
	if ((shadow_trees_exist && shadow_in_tree(node)) || (has &&
			(r->whole || !deps_of(c, r) ||
			!has_narrow(c, r, node, HAS_STATE, NULL)))) {
		r->wholes++;
		html_dom_changed(c);
		return;
	}
	noted = !r->whole && deps_of(c, r) &&
			note_add(c, r, node, true, siblings, true, false);
	if (!noted) {
		r->wholes++;
		html_keep_hold(c, true);
		html_dom_changed(c);
		html_keep_hold(c, false);
		return;
	}
	/* (while the whole tree is being built, what is noted is built
	 * again after it, html_rebuild_done) */
	if (c->box_conversion_context == NULL)
		html_dom_changed_at(c, NULL, NULL);
}

/* exported interface documented in html/restyle.h */
void html_restyle_element(html_content *c, dom_node *node)
{
	struct html_restyle *r = restyle_of(c);
	bool noted;

	if (r == NULL || c->had_initial_layout == false)
		return;
	/* (its own style is not kept; what is under it, where its style
	 * comes out the same: html/keep.c) */
	html_keep_has(c, node, false, false);
	if (shadow_trees_exist && shadow_in_tree(node)) {
		html_dom_changed(c);
		return;
	}
	noted = !r->whole && deps_of(c, r) &&
			note_add(c, r, node, true, false, false, true);
	if (!noted) {
		r->wholes++;
		html_keep_hold(c, true);
		html_dom_changed(c);
		html_keep_hold(c, false);
		return;
	}
	if (c->box_conversion_context == NULL)
		html_dom_changed_at(c, NULL, NULL);
}

/* ---- :has(): the elements a change may restyle ------------------------------ */

/* Whether a :has() tests a name of a kind. */
static bool occ_has(const struct has_occ *o, uint8_t kind, const char *s,
		size_t len)
{
	if (len == 0)
		return false;
	for (unsigned i = 0; i < o->n; i++)
		if (o->kinds[i] == kind &&
				lwc_string_length(o->names[i]) == len &&
				strncasecmp(lwc_string_data(o->names[i]), s,
						len) == 0)
			return true;
	return false;
}

/* Whether a class in a but not in b is one a :has() tests. */
static bool occ_classes(const struct has_occ *o, const char *a, size_t al,
		const char *b, size_t bl)
{
	size_t i = 0;
	while (i < al) {
		size_t j;
		while (i < al && (a[i] == ' ' || a[i] == '\t' || a[i] == '\n' ||
				a[i] == '\r' || a[i] == '\f'))
			i++;
		j = i;
		while (j < al && a[j] != ' ' && a[j] != '\t' && a[j] != '\n' &&
				a[j] != '\r' && a[j] != '\f')
			j++;
		if (j > i && !word_in(a + i, j - i, b, bl) &&
				occ_has(o, CSS_SIBLING_DEP_HAS_CLASS, a + i,
						j - i))
			return true;
		i = j;
	}
	return false;
}

/* Whether an element has a name, class, id or attribute a :has() tests (or
 * it tests what elements there are). */
static bool occ_element(const struct has_occ *o, dom_node *e)
{
	dom_string *s = NULL;
	lwc_string **classes = NULL;
	uint32_t nclasses = 0;
	bool matters = (o->flags & CSS_HAS_DEP_STRUCTURE) != 0;

	if (!matters && dom_node_get_node_name(e, &s) == DOM_NO_ERR &&
			s != NULL) {
		matters = occ_has(o, CSS_SIBLING_DEP_HAS_ELEMENT,
				dom_string_data(s), dom_string_byte_length(s));
		dom_string_unref(s);
	}
	if (!matters && dom_element_get_classes((dom_element *) e, &classes,
			&nclasses) == DOM_NO_ERR) {
		for (uint32_t i = 0; i < nclasses; i++) {
			if (!matters && occ_has(o, CSS_SIBLING_DEP_HAS_CLASS,
					lwc_string_data(classes[i]),
					lwc_string_length(classes[i])))
				matters = true;
			lwc_string_unref(classes[i]);
		}
	}
	s = NULL;
	if (!matters && dom_element_get_attribute(e, corestring_dom_id, &s) ==
			DOM_NO_ERR && s != NULL) {
		matters = occ_has(o, CSS_SIBLING_DEP_HAS_ID,
				dom_string_data(s), dom_string_byte_length(s));
		dom_string_unref(s);
	}
	for (unsigned i = 0; !matters && i < o->n; i++) {
		dom_string *an = NULL;
		bool has = false;
		if (o->kinds[i] != CSS_SIBLING_DEP_HAS_ATTRIBUTE)
			continue;
		if (dom_string_create_interned((const uint8_t *)
				lwc_string_data(o->names[i]),
				lwc_string_length(o->names[i]), &an) ==
				DOM_NO_ERR) {
			if (dom_element_has_attribute((dom_element *) e, an,
					&has) == DOM_NO_ERR && has)
				matters = true;
			dom_string_unref(an);
		}
	}
	return matters;
}

/* Whether an element may be a :has()'s anchor (has what its compound
 * names). */
static bool occ_anchor_fits(const struct has_occ *o, dom_node *e)
{
	bool fits = false;
	if (o->anchor == NULL)
		return true;
	if (o->anchor_kind == CSS_SIBLING_DEP_HAS_CLASS) {
		if (dom_element_has_class(e, o->anchor, &fits) != DOM_NO_ERR)
			return true;
	} else if (o->anchor_kind == CSS_SIBLING_DEP_HAS_ID) {
		dom_string *id = NULL;
		if (dom_element_get_attribute(e, corestring_dom_id, &id) !=
				DOM_NO_ERR)
			return true;
		if (id != NULL) {
			fits = dom_string_lwc_isequal(id, o->anchor);
			dom_string_unref(id);
		}
	} else {
		dom_string *name = NULL;
		if (dom_node_get_node_name(e, &name) != DOM_NO_ERR ||
				name == NULL)
			return true;
		fits = dom_string_caseless_lwc_isequal(name, o->anchor);
		dom_string_unref(name);
	}
	return fits;
}

/* Notes an element as the anchor of those :has()s in matters (with
 * previous, only those whose anchors are earlier siblings) that it may be
 * the anchor of. False if there are too many. */
static bool has_note_anchor(html_content *c, struct html_restyle *r,
		dom_node *a, const bool *matters, bool previous,
		enum has_change how, unsigned *noted)
{
	bool hit = false, sub = false, sib = false;
	for (unsigned i = 0; i < r->n_occ; i++) {
		const struct has_occ *o = &r->occ[i];
		if (!matters[i] || (previous &&
				!(o->flags & CSS_HAS_DEP_PREVIOUS)) ||
				!occ_anchor_fits(o, a))
			continue;
		hit = true;
		sub |= (o->flags & CSS_HAS_DEP_SUBTREE) != 0;
		sib |= (o->flags & CSS_HAS_DEP_SIBLINGS) != 0;
	}
	if (!hit)
		return true;
	if (++*noted > HAS_ANCHORS_MOST)
		return false;
	/* (its style, and with sub what is under it, are not kept; built
	 * again in its part, or with sib its parent's) */
	html_keep_has(c, a, sub, sib);
	if (!note_add(c, r, a, true, sib, how == HAS_STATE, false) || r->whole)
		return false;
	html_relayout_changed(c, a, NULL, ":has() anchor");
	return true;
}

/* Notes the elements whose style a change at e may change through :has():
 * the anchors (by what their compounds name) of the :has()s the change may
 * answer otherwise: e's ancestors (and e itself, for its children), and for
 * those whose selectors begin with "+" or "~" the earlier siblings of e and
 * of its ancestors. False if that cannot be told (too many, or a :has() of
 * no known place): the whole tree is then built again. */
static bool has_narrow(html_content *c, struct html_restyle *r, dom_node *e,
		enum has_change how, struct dom_event *evt)
{
	bool matters[HAS_OCC_MOST];
	bool any = false, previous = false;
	unsigned noted = 0, steps = 0;
	dom_node *a;

	if (r->occ_failed || r->n_occ == 0)
		return false;
	for (unsigned i = 0; i < r->n_occ; i++)
		matters[i] = false;

	/* Which :has()s the change may answer otherwise. */
	if (how == HAS_ATTR) {
		dom_string *name = NULL, *prev = NULL, *now = NULL;
		const char *p = "", *v = "";
		size_t pl = 0, vl = 0;
		if (evt == NULL || dom_mutation_event_get_attr_name(
				(dom_mutation_event *) evt, &name) !=
				DOM_NO_ERR || name == NULL)
			return false;
		dom_mutation_event_get_prev_value((dom_mutation_event *) evt,
				&prev);
		dom_mutation_event_get_new_value((dom_mutation_event *) evt,
				&now);
		if (prev != NULL) {
			p = dom_string_data(prev);
			pl = dom_string_byte_length(prev);
		}
		if (now != NULL) {
			v = dom_string_data(now);
			vl = dom_string_byte_length(now);
		}
		for (unsigned i = 0; i < r->n_occ; i++) {
			const struct has_occ *o = &r->occ[i];
			matters[i] = (o->flags & CSS_HAS_DEP_ANY) ||
				occ_has(o, CSS_SIBLING_DEP_HAS_ATTRIBUTE,
					dom_string_data(name),
					dom_string_byte_length(name));
			if (!matters[i] && dom_string_caseless_isequal(name,
					corestring_dom_class))
				matters[i] = occ_classes(o, p, pl, v, vl) ||
						occ_classes(o, v, vl, p, pl);
			else if (!matters[i] && dom_string_caseless_isequal(
					name, corestring_dom_id))
				matters[i] = occ_has(o, CSS_SIBLING_DEP_HAS_ID,
						p, pl) || occ_has(o,
						CSS_SIBLING_DEP_HAS_ID, v, vl);
		}
		dom_string_unref(name);
		if (prev != NULL)
			dom_string_unref(prev);
		if (now != NULL)
			dom_string_unref(now);
	} else if (how == HAS_CHILDREN || how == HAS_STATE) {
		uint32_t want = how == HAS_CHILDREN ? CSS_HAS_DEP_STRUCTURE :
				HAS_OCC_STATE;
		for (unsigned i = 0; i < r->n_occ; i++)
			matters[i] = (r->occ[i].flags & want) != 0;
	} else {
		/* (each element under it, and it, until every :has()
		 * matters) */
		dom_node *n = dom_node_ref(e);
		unsigned left = r->n_occ;
		dom_node_type type;
		while (n != NULL && left > 0) {
			dom_node *next = NULL;
			if (dom_node_get_node_type(n, &type) == DOM_NO_ERR &&
					type == DOM_ELEMENT_NODE) {
				for (unsigned i = 0; i < r->n_occ; i++)
					if (!matters[i] &&
						occ_element(&r->occ[i], n)) {
						matters[i] = true;
						left--;
					}
				if (dom_node_get_first_child(n, &next) ==
						DOM_NO_ERR && next != NULL) {
					dom_node_unref(n);
					n = next;
					continue;
				}
			}
			while (n != NULL) {
				if (n == e) {
					dom_node_unref(n);
					n = NULL;
					break;
				}
				next = NULL;
				if (dom_node_get_next_sibling(n, &next) ==
						DOM_NO_ERR && next != NULL) {
					dom_node_unref(n);
					n = next;
					break;
				}
				next = NULL;
				dom_node_get_parent_node(n, &next);
				dom_node_unref(n);
				n = next;
			}
		}
		if (n != NULL)
			dom_node_unref(n);
	}
	for (unsigned i = 0; i < r->n_occ; i++) {
		if (!matters[i])
			continue;
		any = true;
		if (r->occ[i].flags & CSS_HAS_DEP_PREVIOUS)
			previous = true;
	}
	if (!any)
		return true;
	/* (a :has() that looks at later siblings, and a change of what
	 * children an element has: any of them may be its anchor) */
	if (previous && how == HAS_CHILDREN)
		return false;

	/* The ancestors (and e, for its children). */
	a = how == HAS_CHILDREN ? dom_node_ref(e) : parent_element(e);
	while (a != NULL) {
		dom_node *up;
		if (!has_note_anchor(c, r, a, matters, false, how, &noted)) {
			dom_node_unref(a);
			return false;
		}
		up = parent_element(a);
		dom_node_unref(a);
		a = up;
	}
	if (!previous)
		return true;

	/* The earlier siblings of e and of its ancestors. */
	a = dom_node_ref(e);
	while (a != NULL) {
		dom_node *s = dom_node_ref(a), *up;
		while (s != NULL) {
			dom_node *prev = NULL;
			dom_node_type type;
			dom_node_get_previous_sibling(s, &prev);
			dom_node_unref(s);
			s = prev;
			if (s == NULL)
				break;
			if (++steps > HAS_SIBLINGS_MOST) {
				dom_node_unref(s);
				dom_node_unref(a);
				return false;
			}
			if (dom_node_get_node_type(s, &type) == DOM_NO_ERR &&
					type == DOM_ELEMENT_NODE &&
					!has_note_anchor(c, r, s, matters, true,
						how, &noted)) {
				dom_node_unref(s);
				dom_node_unref(a);
				return false;
			}
		}
		up = parent_element(a);
		dom_node_unref(a);
		a = up;
	}
	return true;
}

/* exported interface documented in html/restyle.h */
void html_restyle_subtree(html_content *c, dom_node *top)
{
	struct html_restyle *r = restyle_of(c);
	dom_node_type type;

	if (c->had_initial_layout == false)
		return;
	if (r == NULL || r->whole || !deps_of(c, r) ||
			!(r->deps_flags & CSS_SIBLING_DEP_HAS))
		return;
	if (dom_node_get_node_type(top, &type) != DOM_NO_ERR ||
			type != DOM_ELEMENT_NODE || !in_document(top))
		return;
	/* (the elements :has() may answer otherwise for, noted; else the
	 * whole tree) */
	if (!has_narrow(c, r, top, HAS_SUBTREE, NULL)) {
		html_relayout_why(":has() subtree");
		html_keep_forget(c);
		html_restyle_whole(c);
	}
}

/* exported interface documented in html/restyle.h */
void html_restyle_forget(html_content *c)
{
	if (c->restyle != NULL) {
		notes_clear(c->restyle);
		c->restyle->whole = false;
	}
}

/* exported interface documented in html/restyle.h */
void html_restyle_sheets_changed(html_content *c)
{
	html_relayout_why("style sheets changed");
	html_keep_forget(c);
	if (c->restyle != NULL)
		deps_clear(c->restyle);
	html_webfont_sheets_changed(c);
}

/* exported interface documented in html/restyle.h */
void html_restyle_counts(html_content *c, unsigned *rebuilt,
		unsigned *painted, unsigned *whole, unsigned *composed)
{
	struct html_restyle *r = c->restyle;
	*rebuilt = r != NULL ? r->rebuilt : 0;
	*painted = r != NULL ? r->painted : 0;
	*whole = r != NULL ? r->wholes : 0;
	*composed = r != NULL ? r->composed : 0;
}

/* exported interface documented in html/restyle.h */
unsigned html_restyle_took(html_content *c)
{
	return c->restyle != NULL ? c->restyle->took : 0;
}

/* exported interface documented in html/restyle.h */
void html_restyle_destroy(html_content *c)
{
	struct html_restyle *r = c->restyle;
	if (r == NULL)
		return;
	notes_clear(r);
	deps_clear(r);
	free(r->deps_names);
	free(r->deps_kinds);
	free(r->desc_names);
	free(r->desc_kinds);
	free(r->occ);
	free(r);
	c->restyle = NULL;
}

/* ---- the parts ------------------------------------------------------------ */

/* The parent element, a new reference, or NULL (the root's parent is the
 * document). */
static dom_node *parent_element(dom_node *n)
{
	dom_node *p = NULL;
	dom_node_type type;
	if (dom_node_get_parent_node(n, &p) != DOM_NO_ERR || p == NULL)
		return NULL;
	if (dom_node_get_node_type(p, &type) != DOM_NO_ERR ||
			type != DOM_ELEMENT_NODE) {
		dom_node_unref(p);
		return NULL;
	}
	return p;
}

/* Whether a node is in the document (not in a tree taken out of it). */
static bool in_document(dom_node *n)
{
	dom_node *p = dom_node_ref(n);
	while (p != NULL) {
		dom_node *up = NULL;
		dom_node_type type;
		if (dom_node_get_node_type(p, &type) == DOM_NO_ERR &&
				type == DOM_DOCUMENT_NODE) {
			dom_node_unref(p);
			return true;
		}
		dom_node_get_parent_node(p, &up);
		dom_node_unref(p);
		p = up;
	}
	return false;
}

/* Whether a shadow tree is near: the element is in one, or it or an
 * ancestor is a host (its boxes may be in a slot). */
static bool near_shadow(dom_node *n)
{
	dom_node *p;
	if (!shadow_trees_exist)
		return false;
	if (shadow_in_tree(n))
		return true;
	p = dom_node_ref(n);
	while (p != NULL) {
		dom_node *up;
		if (shadow_root_of(p) != NULL) {
			dom_node_unref(p);
			return true;
		}
		up = parent_element(p);
		dom_node_unref(p);
		p = up;
	}
	return false;
}

/* Whether an element is the document's root. */
static bool is_root(dom_node *n)
{
	dom_node *p = NULL;
	dom_node_type type = DOM_ELEMENT_NODE;
	if (dom_node_get_parent_node(n, &p) != DOM_NO_ERR || p == NULL)
		return true;
	dom_node_get_node_type(p, &type);
	dom_node_unref(p);
	return type != DOM_ELEMENT_NODE;
}

/* An element of display: contents has no boxes: its children's are its
 * nearest ancestor's with boxes of its own, built again for it. *n becomes
 * that ancestor and *b its box; false (and *n let go) if there is none. */
static bool shown_through_contents(dom_node **n, struct box **b)
{
	while (*b == NULL && box_contents_for_node(*n) != NULL) {
		dom_node *p = parent_element(*n);
		dom_node_unref(*n);
		*n = p;
		if (p == NULL)
			return false;
		*b = box_for_node(p);
	}
	if (*b == NULL) {
		dom_node_unref(*n);
		*n = NULL;
		return false;
	}
	return true;
}

/* Whether an element's boxes can be built again on their own: one box of
 * its own (a block, flex or grid container, an inline block), in a tree. */
static bool suitable(dom_node *n, struct box *b)
{
	if (b == NULL || b->node != n || b->parent == NULL)
		return false;
	switch (b->type) {
	case BOX_BLOCK:
	case BOX_FLEX:
	case BOX_INLINE_BLOCK:
	case BOX_INLINE_FLEX:
		break;
	default:
		return false;
	}
	return !is_root(n);
}

/* How an element's box sits in its parent's: what its new boxes must
 * look like in the container they are built in. */
enum place { PLACE_BLOCK, PLACE_INLINE, PLACE_FLOAT };

static enum place place_of(struct box *b)
{
	if (b->parent->type == BOX_INLINE_CONTAINER)
		return PLACE_INLINE;
	if (b->parent->type == BOX_FLOAT_LEFT ||
			b->parent->type == BOX_FLOAT_RIGHT)
		return PLACE_FLOAT;
	return PLACE_BLOCK;
}

/* Whether a box is under (or is) another, in the tree. */
static bool box_within(struct box *b, struct box *top)
{
	for (; b != NULL; b = b->parent)
		if (b == top)
			return true;
	return false;
}

/* Whether a node is under (or is) another, in the DOM. */
static bool node_within(dom_node *n, dom_node *top)
{
	dom_node *p = dom_node_ref(n);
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

/* Whether what is under an element, and its old boxes, can be built again
 * on their own: no frames, iframes, objects or form controls (each kept by
 * the document apart from the boxes), no shadow hosts; and how many
 * elements there are. */
static bool part_allowed(dom_node *top, struct box *old, unsigned *elements)
{
	dom_node *n = dom_node_ref(top);
	/* (the old boxes) */
	{
		struct box *b = old;
		while (b != NULL) {
			if (b->iframe != NULL || (b->object != NULL &&
					content_get_type(b->object) ==
					CONTENT_HTML)) {
				dom_node_unref(n);
				return false;
			}
			if (b->children != NULL) {
				b = b->children;
				continue;
			}
			while (b != NULL && b != old && b->next == NULL)
				b = b->parent;
			if (b == NULL || b == old)
				break;
			b = b->next;
		}
	}
	/* (the elements now) */
	while (n != NULL) {
		dom_node *next = NULL;
		dom_node_type type;
		if (dom_node_get_node_type(n, &type) == DOM_NO_ERR &&
				type == DOM_ELEMENT_NODE) {
			dom_html_element_type tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
			dom_html_element_get_tag_type(n, &tag);
			switch (tag) {
			case DOM_HTML_ELEMENT_TYPE_EMBED:
			case DOM_HTML_ELEMENT_TYPE_FRAMESET:
			case DOM_HTML_ELEMENT_TYPE_FRAME:
			case DOM_HTML_ELEMENT_TYPE_IFRAME:
			case DOM_HTML_ELEMENT_TYPE_OBJECT:
			case DOM_HTML_ELEMENT_TYPE_BASE:
				dom_node_unref(n);
				return false;
			default:
				break;
			}
			if (shadow_trees_exist && shadow_root_of(n) != NULL) {
				dom_node_unref(n);
				return false;
			}
			if (++*elements > RESTYLE_MOST_ELEMENTS) {
				dom_node_unref(n);
				return false;
			}
			if (dom_node_get_first_child(n, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(n);
				n = next;
				continue;
			}
		}
		while (n != NULL) {
			if (n == top) {
				dom_node_unref(n);
				n = NULL;
				break;
			}
			next = NULL;
			if (dom_node_get_next_sibling(n, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(n);
				n = next;
				break;
			}
			next = NULL;
			dom_node_get_parent_node(n, &next);
			dom_node_unref(n);
			n = next;
		}
	}
	return true;
}

/* Calls fn on each box of a subtree, children (and list markers) first. */
static void boxes_each(struct box *b, void (*fn)(struct box *b))
{
	struct box *ch = b->children, *next;
	while (ch != NULL) {
		next = ch->next;
		boxes_each(ch, fn);
		ch = next;
	}
	if (b->list_marker != NULL && b->list_marker->parent == b)
		boxes_each(b->list_marker, fn);
	fn(b);
}

/* An element's node, and its form control, let go of its box, if they
 * have it. */
static void box_detach(struct box *b)
{
	void *old = NULL;
	if (b->node != NULL && box_for_node(b->node) == b)
		dom_node_set_user_data(b->node,
				corestring_dom___ns_key_box_node_data, NULL,
				NULL, &old);
	if (b->gadget != NULL && b->gadget->box == b)
		b->gadget->box = NULL;
}

/* An element's node, and its form control (kept by the document for the
 * element, and given each box built for it), are given its box back. */
static void box_reattach(struct box *b)
{
	void *old = NULL;
	if (b->node != NULL)
		dom_node_set_user_data(b->node,
				corestring_dom___ns_key_box_node_data, b, NULL,
				&old);
	if (b->gadget != NULL)
		b->gadget->box = b;
}

static void box_free_one(struct box *b)
{
	talloc_free(b);
}

/* ---- what is drawn again ------------------------------------------------ */

/* Where something is drawn: a rectangle in the page, or none. */
struct area {
	bool any;
	int x0, y0, x1, y1;
};

static void area_add(struct area *a, int x0, int y0, int x1, int y1)
{
	if (!a->any) {
		a->x0 = x0; a->y0 = y0; a->x1 = x1; a->y1 = y1;
		a->any = true;
		return;
	}
	if (x0 < a->x0) a->x0 = x0;
	if (y0 < a->y0) a->y0 = y0;
	if (x1 > a->x1) a->x1 = x1;
	if (y1 > a->y1) a->y1 = y1;
}

/* Whether a box is drawn somewhere other than its place in the page, or
 * through a picture of its own: transformed, fixed, sticky, translucent. */
static bool drawn_apart(html_content *c, struct box *b)
{
	float m[6];
	css_fixed opacity = INTTOFIX(1);
	uint8_t pos;
	if (b->style == NULL)
		return false;
	pos = css_computed_position(b->style);
	if (pos == CSS_POSITION_FIXED || pos == CSS_POSITION_STICKY)
		return true;
	css_computed_opacity(b->style, &opacity);
	if (opacity < INTTOFIX(1))
		return true;
	return html_box_transform(&c->unit_len_ctx, b, m);
}

/* Adds where a laid out part of the tree is drawn: each box's border box
 * (and a little more above, for text taller than its line, and around).
 * False if some of it is drawn apart (drawn_apart). */
static bool area_of_part(html_content *c, struct box *top, struct area *a)
{
	struct box *b = top;
	while (b != NULL) {
		int x, y;
		int up = 0;
		if (drawn_apart(c, b))
			return false;
		box_coords(b, &x, &y);
		if (b->style != NULL) {
			css_fixed size = 0;
			css_unit unit = CSS_UNIT_PT;
			css_computed_font_size(b->style, &size, &unit);
			up = FIXTOINT(css_unit_len2device_px(b->style,
					&c->unit_len_ctx, size, unit));
		}
		area_add(a, x - b->border[LEFT].width - 4,
				y - b->border[TOP].width - up - 4,
				x + b->padding[LEFT] + b->width +
				b->padding[RIGHT] + b->border[RIGHT].width + 4,
				y + b->padding[TOP] + b->height +
				b->padding[BOTTOM] + b->border[BOTTOM].width + 4);
		if (b->list_marker != NULL && b->list_marker->parent == b &&
				!area_of_part(c, b->list_marker, a))
			return false;
		if (b->children != NULL) {
			b = b->children;
			continue;
		}
		while (b != NULL && b != top && b->next == NULL)
			b = b->parent;
		if (b == NULL || b == top)
			break;
		b = b->next;
	}
	return true;
}

/* What layout made of the boxes outside the parts, in tree order. */
struct geom {
	struct box *b;
	int x, y, w, h, dx0, dy0, dx1, dy1;
};
struct geoms {
	struct geom *g;
	size_t n, cap;
	bool failed;
};

static void geoms_of(struct box *b, struct box *const *skip, unsigned nskip,
		struct geoms *out)
{
	for (; b != NULL && !out->failed; b = b->next) {
		bool skipped = false;
		for (unsigned i = 0; i < nskip; i++)
			if (skip[i] == b)
				skipped = true;
		if (skipped)
			continue;
		if (out->n == out->cap) {
			size_t cap = out->cap == 0 ? 1024 : out->cap * 2;
			struct geom *g = realloc(out->g, cap * sizeof *g);
			if (g == NULL) {
				out->failed = true;
				return;
			}
			out->g = g;
			out->cap = cap;
		}
		out->g[out->n++] = (struct geom) { b, b->x, b->y, b->width,
			b->height, b->descendant_x0, b->descendant_y0,
			b->descendant_x1, b->descendant_y1 };
		if (b->list_marker != NULL && b->list_marker->parent == b) {
			struct box *save = b->list_marker->next;
			b->list_marker->next = NULL;
			geoms_of(b->list_marker, skip, nskip, out);
			b->list_marker->next = save;
		}
		geoms_of(b->children, skip, nskip, out);
	}
}

static bool geoms_same(const struct geoms *a, const struct geoms *b)
{
	if (a->failed || b->failed || a->n != b->n)
		return false;
	return memcmp(a->g, b->g, a->n * sizeof *a->g) == 0;
}

/* The element's new boxes, where they must be in the container they were
 * built in for the place its old box had, or NULL. */
static struct box *built(struct box *container, struct box *old,
		enum place place, dom_node *n)
{
	struct box *b = container->children, *f;
	if (b == NULL || b->next != NULL)
		return NULL;
	switch (place) {
	case PLACE_BLOCK:
		break;
	case PLACE_INLINE:
		if (b->type != BOX_INLINE_CONTAINER || b->children == NULL ||
				b->children->next != NULL)
			return NULL;
		b = b->children;
		break;
	case PLACE_FLOAT:
		if (b->type != BOX_INLINE_CONTAINER || b->children == NULL ||
				b->children->next != NULL)
			return NULL;
		f = b->children;
		if (f->type != old->parent->type || f->children == NULL ||
				f->children->next != NULL)
			return NULL;
		b = f->children;
		break;
	}
	if (b->type != old->type || b->node != n)
		return NULL;
	return b;
}

/* Builds one element's boxes again and puts them in place of its old
 * ones. False if they cannot be (nothing is changed then): its boxes are of
 * another kind now (it is hidden, or shown otherwise), or there was no
 * memory. */
static bool part_build(html_content *c, dom_node *n, struct box *old,
		struct box **made, struct area *area, bool *apart)
{
	enum place place = place_of(old);
	struct content_html_object *objects = c->object_list;
	struct box *container, *now;
	bool ok;

	container = box_create(NULL, c->layout->style, false, NULL, NULL,
			NULL, NULL, c->bctx);
	if (container == NULL)
		return false;
	container->type = BOX_BLOCK;
	/* (what libcss kept of the elements' selections: their ancestors
	 * may have changed; where styles are kept, html/keep.c, it is let go
	 * element by element as each is selected again) */
	if (!html_keep_begin(c, false))
		nscss_forget_node_data(n);
	if (html_relayout_debug & RELAYOUT_TIMES) {
		double t0 = html_relayout_clock();
		ok = dom_to_box_part(n, c, container);
		html_relayout_spent(RELAYOUT_PARTS,
				html_relayout_clock() - t0);
	} else
	ok = dom_to_box_part(n, c, container);
	html_keep_end(c, false, ok);
	now = ok ? built(container, old, place, n) : NULL;
	if (now != NULL && !box_normalise_part(container, c->layout, c))
		now = NULL;
	if (now != NULL && built(container, old, place, n) != now)
		now = NULL;
	if (now == NULL) {
		/* (as it was: the new boxes go, with what they fetch, and the
		 * old ones are the elements' again) */
		boxes_each(container, box_detach);
		html_object_free_part(c, NULL, objects);
		boxes_each(container, box_free_one);
		boxes_each(old, box_reattach);
		return false;
	}

	/* (where the old boxes were drawn, to be drawn again) */
	if (!*apart && !area_of_part(c, old, area))
		*apart = true;

	/* The new box in the old one's place. */
	now->parent->children = now->parent->last = NULL;
	now->parent = old->parent;
	now->prev = old->prev;
	now->next = old->next;
	if (old->prev != NULL)
		old->prev->next = now;
	else
		old->parent->children = now;
	if (old->next != NULL)
		old->next->prev = now;
	else
		old->parent->last = now;
	old->parent = old->prev = old->next = NULL;
	/* (the white space after it, kept on its box, came from the text
	 * after the element, which was not built again: to be measured again
	 * in the new box's font) */
	if (old->space != 0 && now->space == 0)
		now->space = UNKNOWN_WIDTH;
	/* What layout keeps of the boxes around it (their widths, worked
	 * out from what they hold, and what that said of their heights) is
	 * to be worked out again, as for a picture that came (object.c). */
	for (struct box *b = now->parent; b != NULL; b = b->parent) {
		b->max_width = UNKNOWN_MAX_WIDTH;
		b->flags &= ~(HAS_HEIGHT | MAKE_HEIGHT | NEED_MIN);
	}
	/* (the container, and the inline container and float it may have
	 * made, are empty now) */
	{
		struct box *b = container->children;
		container->children = container->last = NULL;
		while (b != NULL) {
			struct box *down = b->children;
			talloc_free(b);
			b = down;
		}
		talloc_free(container);
	}

	/* Transitions and animations, from the old styles to the new. */
	html_anim_restyled_part(c, old, now);
	/* The old boxes go, with what they fetched (and the painting order
	 * kept of them: html_layer.c). */
	html_layer_changed(c);
	html_object_free_part(c, old, NULL);
	boxes_each(old, box_detach);
	boxes_each(old, box_free_one);
	*made = now;
	return true;
}

/* A text field with the keyboard in a part keeps it, and its caret, as when
 * the whole tree is built again (html/webinput.c: the field is found again
 * by its element once the part is built and laid out); a selection in one
 * goes. False if the keyboard is with a frame or object in it. */
static bool part_focus(html_content *c, struct box *old, bool *refocus)
{
	if (c->focus_type == HTML_FOCUS_TEXTAREA &&
			box_within(c->focus_owner.textarea, old)) {
		html_input_rebuild_start(c);
		*refocus = true;
		c->focus_type = HTML_FOCUS_SELF;
		c->focus_owner.self = true;
	} else if (c->focus_type == HTML_FOCUS_CONTENT &&
			box_within(c->focus_owner.content, old)) {
		return false;
	}
	if (c->selection_type == HTML_SELECTION_TEXTAREA &&
			box_within(c->selection_owner.textarea, old)) {
		c->selection_type = HTML_SELECTION_NONE;
		c->selection_owner.none = true;
	}
	return true;
}


/* ---- a change of state, or of an element's own style, given in place ------- */

/* An element of the part, its old and new selections. */
struct sel {
	dom_node *n;			/* not referenced (the tree holds it) */
	css_select_results *old, *now;
	bool seen;			/* its box was found */
	bool layout;			/* its style changed in what is laid
					 * out (narrow) */
};

struct paint {
	html_content *c;
	struct sel *s;
	unsigned n, cap;
	/* the elements by node: 0 empty, else entry + 1 (a power of two in
	 * size, at least twice cap) */
	unsigned *index;
	unsigned index_l;
	int outline;			/* the widest outline, in px */
	bool failed;
	/* only what may have changed is selected again: the element, and
	 * under it only where an element's style changed (what its children
	 * inherit); and its boxes may be laid out again, where they stay as
	 * they are (an element's own change: html_restyle_attr_own) */
	bool narrow;
	bool layout;			/* some style changed in what is laid
					 * out */
	/* narrow, and what the element's children inherit changed but not
	 * its custom properties: those under it are composed again with
	 * their new parents' styles from what libcss kept of their selection
	 * (which rules apply to them cannot have changed), not selected */
	bool compose;
	unsigned composed;
};

static unsigned paint_slot(const struct paint *p, const dom_node *n)
{
	uintptr_t h = (uintptr_t) n;
	h ^= h >> 7;
	return (unsigned) ((h * 2654435761u) >> 4) & (p->index_l - 1);
}

static struct sel *paint_find(struct paint *p, dom_node *n)
{
	if (p->index_l == 0)
		return NULL;
	for (unsigned i = paint_slot(p, n); p->index[i] != 0;
			i = (i + 1) & (p->index_l - 1))
		if (p->s[p->index[i] - 1].n == n)
			return &p->s[p->index[i] - 1];
	return NULL;
}

/* An element's styles selected anew, as the box tree's building does (with
 * again, leaving what libcss kept of its selection as it was). */
static css_select_results *paint_select(html_content *c, dom_node *n,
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
	res = again ? nscss_get_style_again(&ctx, n, &c->media,
			&c->unit_len_ctx, inline_style) :
			nscss_get_style(&ctx, n, &c->media, &c->unit_len_ctx,
			inline_style);
	if (inline_style != NULL)
		css_stylesheet_destroy(inline_style);
	return res;
}

/* An element's styles composed again with a new parent style from what
 * libcss kept of its selection (no selection: the rules that apply to it are
 * as they were); NULL where libcss kept nothing of it, or it has a style
 * attribute (whose container units are not known without reading it). */
static css_select_results *paint_compose(html_content *c, dom_node *n,
		const css_computed_style *parent, const css_computed_style *root)
{
	nscss_select_ctx ctx;
	bool has = false;

	if (nsoption_bool(author_level_css) && (dom_element_has_attribute(n,
			corestring_dom_style, &has) != DOM_NO_ERR || has))
		return NULL;
	ctx.ctx = shadow_select_ctx(c, n);
	if (ctx.ctx == NULL)
		ctx.ctx = c->select_ctx;
	ctx.quirks = (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL);
	ctx.base_url = c->base_url;
	ctx.universal = c->universal;
	ctx.root_style = root;
	ctx.parent_style = parent;
	return nscss_compose_again(&ctx, n, &c->unit_len_ctx);
}

/* Whether two styles have the same custom properties (by name and value):
 * what an element's selection takes from its parent's style (var() is
 * resolved as it is selected), beyond what composing gives it. */
static bool customs_same(const css_computed_style *a,
		const css_computed_style *b)
{
	lwc_string *name, *va, *vb;
	uint32_t i, na;
	if (a == b)
		return true;
	for (i = 0; css_computed_custom_property_at(a, i, &name, &va); i++)
		if (!css_computed_custom_property(b, name, &vb) || vb != va)
			return false;
	na = i;
	for (i = 0; css_computed_custom_property_at(b, i, &name, &vb); i++)
		;
	return i == na;
}

/* exported interface documented in html/restyle.h */
bool html_restyle_kids_same(html_content *c, const css_computed_style *a,
		const css_computed_style *b)
{
	css_computed_style *ka, *kb;
	lwc_string *na = NULL, *nb = NULL;
	nscss_select_ctx ctx;
	bool same;

	if (a == b)
		return true;
	if (a == NULL || b == NULL || shadow_trees_exist ||
			css_select_ctx_inherits_explicitly(c->select_ctx))
		return false;
	if (css_computed_container_type(a) != css_computed_container_type(b))
		return false;
	css_computed_container_name(a, &na);
	css_computed_container_name(b, &nb);
	if (na != nb)
		return false;
	/* (a child that sets nothing, as each would have it: interned, so the
	 * same if all that is inherited is) */
	ctx.ctx = c->select_ctx;
	ctx.quirks = (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL);
	ctx.base_url = c->base_url;
	ctx.universal = c->universal;
	ctx.root_style = NULL;
	ctx.parent_style = NULL;
	ka = nscss_get_blank_style(&ctx, &c->unit_len_ctx, a);
	kb = nscss_get_blank_style(&ctx, &c->unit_len_ctx, b);
	same = ka != NULL && kb != NULL && ka == kb;
	if (ka != NULL)
		css_computed_style_destroy(ka);
	if (kb != NULL)
		css_computed_style_destroy(kb);
	return same;
}

/* With WEBDOG_STYLE=check, after styles were given in place narrowly: each
 * element under top that has a box of its own selected anew (leaving what
 * libcss kept as it was) and compared with its box's (html/keep.c logs
 * each that differs). */
static void paint_check(html_content *c, dom_node *top,
		const css_computed_style *root)
{
	dom_node *n = dom_node_ref(top);
	while (n != NULL) {
		dom_node *next = NULL;
		dom_node_type type;
		bool down = false;
		if (dom_node_get_node_type(n, &type) == DOM_NO_ERR &&
				type == DOM_ELEMENT_NODE) {
			struct box *b = box_for_node(n), *pb = NULL;
			dom_node *pe = parent_element(n);
			if (pe != NULL) {
				pb = box_for_node(pe);
				dom_node_unref(pe);
			}
			if (b != NULL && b->node == n && b->styles != NULL &&
					pb != NULL && pb->styles != NULL) {
				css_select_results *fresh = paint_select(c, n,
						pb->styles->styles[
						CSS_PSEUDO_ELEMENT_NONE], root,
						true);
				if (fresh != NULL) {
					html_keep_compare(c, n, b->styles,
							fresh);
					css_select_results_destroy(fresh);
				}
				down = true;
			}
		}
		if (down && dom_node_get_first_child(n, &next) == DOM_NO_ERR &&
				next != NULL) {
			dom_node_unref(n);
			n = next;
			continue;
		}
		while (n != NULL) {
			if (n == top) {
				dom_node_unref(n);
				n = NULL;
				break;
			}
			next = NULL;
			if (dom_node_get_next_sibling(n, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(n);
				n = next;
				break;
			}
			next = NULL;
			dom_node_get_parent_node(n, &next);
			dom_node_unref(n);
			n = next;
		}
	}
}

static int outline_px(html_content *c, const css_computed_style *s)
{
	css_fixed w = 0;
	css_unit u = CSS_UNIT_PX;
	if (s == NULL || css_computed_outline_style(s) == CSS_OUTLINE_STYLE_NONE)
		return 0;
	css_computed_outline_width(s, &w, &u);
	return FIXTOINT(css_unit_len2device_px(s, &c->unit_len_ctx, w, u));
}

static bool names_same(lwc_string **a, lwc_string **b)
{
	if (a == b)
		return true;
	if (a == NULL || b == NULL)
		return false;
	for (; *a != NULL && *b != NULL; a++, b++)
		if (*a != *b)
			return false;
	return *a == NULL && *b == NULL;
}

static bool counters_same(uint8_t ta, const css_computed_counter *a,
		uint8_t tb, const css_computed_counter *b)
{
	if (ta != tb)
		return false;
	if (a == b)
		return true;
	if (a == NULL || b == NULL)
		return false;
	for (; a->name != NULL && b->name != NULL; a++, b++)
		if (a->name != b->name || a->value != b->value)
			return false;
	return a->name == NULL && b->name == NULL;
}

/* Whether two styles of an element would build the same boxes, and leave
 * what depends on the boxes as it is: what the box tree's building reads of
 * a style (box_construct.c), what it fetches for it, the fonts text is
 * measured in, and what makes the element a query container (what is under
 * it asks its containers, html/cq.c). The rest is laid out, and drawn. */
static bool boxes_same(const css_computed_style *a,
		const css_computed_style *b)
{
	lwc_string *sa = NULL, *sb = NULL;
	lwc_string **la = NULL, **lb = NULL;
	const css_computed_counter *ca = NULL, *cb = NULL;
	uint8_t ta, tb;

	if (ns_computed_display(a, false) != ns_computed_display(b, false) ||
			ns_computed_display_static(a) !=
			ns_computed_display_static(b) ||
			css_computed_position(a) != css_computed_position(b) ||
			css_computed_float(a) != css_computed_float(b) ||
			css_computed_white_space(a) !=
			css_computed_white_space(b) ||
			css_computed_text_transform(a) !=
			css_computed_text_transform(b) ||
			css_computed_list_style_type(a) !=
			css_computed_list_style_type(b) ||
			css_computed_list_style_position(a) !=
			css_computed_list_style_position(b) ||
			css_computed_container_type(a) !=
			css_computed_container_type(b))
		return false;
	if (css_computed_list_style_image(a, &sa) !=
			css_computed_list_style_image(b, &sb) || sa != sb)
		return false;
	sa = sb = NULL;
	if (css_computed_background_image(a, &sa) !=
			css_computed_background_image(b, &sb) || sa != sb)
		return false;
	sa = sb = NULL;
	if (css_computed_mask_image(a, &sa) != css_computed_mask_image(b, &sb) ||
			sa != sb)
		return false;
	sa = sb = NULL;
	if (css_computed_container_name(a, &sa) !=
			css_computed_container_name(b, &sb) || sa != sb)
		return false;
	if (css_computed_font_family(a, &la) != css_computed_font_family(b, &lb) ||
			!names_same(la, lb))
		return false;
	ta = css_computed_counter_increment(a, &ca);
	tb = css_computed_counter_increment(b, &cb);
	if (!counters_same(ta, ca, tb, cb))
		return false;
	ca = cb = NULL;
	ta = css_computed_counter_reset(a, &ca);
	tb = css_computed_counter_reset(b, &cb);
	return counters_same(ta, ca, tb, cb);
}

/* Whether an element's boxes are made from its style in ways of their own
 * (box_special.c: pictures, objects, frames, form controls, an inline SVG):
 * 1; whether its style is also the page's (the root, the body, whose
 * background is the canvas's): 2; else 0. */
static int special(dom_node *n, struct box *b)
{
	dom_html_element_type tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
	if (dom_html_element_get_tag_type(n, &tag) != DOM_NO_ERR)
		return 2;
	if (tag == DOM_HTML_ELEMENT_TYPE_BODY ||
			tag == DOM_HTML_ELEMENT_TYPE_HTML)
		return 2;
	if (b != NULL && (b->gadget != NULL || b->object != NULL ||
			b->iframe != NULL ||
			(b->flags & (IS_REPLACED | IFRAME | REPLACE_DIM))))
		return 1;
	switch (tag) {
	case DOM_HTML_ELEMENT_TYPE_BR:
	case DOM_HTML_ELEMENT_TYPE_BUTTON:
	case DOM_HTML_ELEMENT_TYPE_CANVAS:
	case DOM_HTML_ELEMENT_TYPE_EMBED:
	case DOM_HTML_ELEMENT_TYPE_FRAMESET:
	case DOM_HTML_ELEMENT_TYPE_FRAME:
	case DOM_HTML_ELEMENT_TYPE_IFRAME:
	case DOM_HTML_ELEMENT_TYPE_IMG:
	case DOM_HTML_ELEMENT_TYPE_INPUT:
	case DOM_HTML_ELEMENT_TYPE_NOSCRIPT:
	case DOM_HTML_ELEMENT_TYPE_OBJECT:
	case DOM_HTML_ELEMENT_TYPE_SELECT:
	case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
	case DOM_HTML_ELEMENT_TYPE__UNKNOWN:
		return 1;
	default:
		return 0;
	}
}

/* Whether an element's styles may be given anew in place: what changed
 * is only drawn (or, narrow, laid out, and its boxes would be built as they
 * are: *layout then), no transition or animation is concerned, and its boxes
 * draw nothing with a copy of their own (a text field, a menu). */
static bool paint_same_kind(struct paint *p, dom_node *n, struct box *b,
		css_select_results *old, css_select_results *now, bool *layout)
{
	*layout = false;
	for (int i = 0; i < CSS_PSEUDO_ELEMENT_COUNT; i++) {
		if ((old->styles[i] == NULL) != (now->styles[i] == NULL))
			return false;
		if (old->styles[i] == NULL)
			continue;
		if (css_computed_style_compare(old->styles[i], now->styles[i]) ==
				CSS_STYLE_LAYOUT) {
			/* (an element's own: its pseudo-elements' boxes are
			 * made from their content) */
			if (!p->narrow || i != CSS_PSEUDO_ELEMENT_NONE ||
					!boxes_same(old->styles[i],
					now->styles[i]))
				return false;
			*layout = true;
		}
		/* (z-index orders what is drawn as layout found it) */
		{
			int32_t za = 0, zb = 0;
			if (css_computed_z_index(old->styles[i], &za) !=
					css_computed_z_index(now->styles[i], &zb) ||
					za != zb)
				return false;
		}
		/* (and what makes a stacking context: html_layer.c) */
		if (!html_layer_same(old->styles[i], now->styles[i]))
			return false;
	}
	if (b != NULL) {
		if (b->style != old->styles[CSS_PSEUDO_ELEMENT_NONE])
			return false;	/* (transitioned, animated) */
		if (b->gadget != NULL)
			return false;
	}
	/* (narrow: an element whose boxes are made in ways of their own and
	 * whose style changed in what is laid out, or whose style is the
	 * page's, is built again) */
	if (p->narrow) {
		int k = special(n, b);
		if (k == 2 || (k == 1 && *layout))
			return false;
	}
	if (html_anim_involves(p->c, n, old->styles[CSS_PSEUDO_ELEMENT_NONE]) ||
			html_anim_involves(p->c, n,
			now->styles[CSS_PSEUDO_ELEMENT_NONE]))
		return false;
	{
		int o = outline_px(p->c, old->styles[CSS_PSEUDO_ELEMENT_NONE]);
		int w = outline_px(p->c, now->styles[CSS_PSEUDO_ELEMENT_NONE]);
		if (o > p->outline) p->outline = o;
		if (w > p->outline) p->outline = w;
	}
	return true;
}

/* Whether two selections came out the same, pseudo-elements and all. */
static bool results_same(const css_select_results *a,
		const css_select_results *b)
{
	for (int i = 0; i < CSS_PSEUDO_ELEMENT_COUNT; i++)
		if (a->styles[i] != b->styles[i])
			return false;
	return true;
}

static bool paint_add(struct paint *p, dom_node *n, css_select_results *old,
		css_select_results *now, bool layout)
{
	unsigned i;
	if (p->n == p->cap) {
		unsigned cap = p->cap == 0 ? 32 : p->cap * 2;
		struct sel *s = realloc(p->s, cap * sizeof *s);
		unsigned *index;
		if (s == NULL)
			return false;
		p->s = s;
		index = calloc(cap * 2, sizeof *index);
		if (index == NULL)
			return false;
		free(p->index);
		p->index = index;
		p->index_l = cap * 2;
		p->cap = cap;
		for (unsigned k = 0; k < p->n; k++) {
			for (i = paint_slot(p, p->s[k].n); index[i] != 0;
					i = (i + 1) & (p->index_l - 1))
				;
			index[i] = k + 1;
		}
	}
	p->s[p->n] = (struct sel) { n, old, now, false, layout };
	for (i = paint_slot(p, n); p->index[i] != 0;
			i = (i + 1) & (p->index_l - 1))
		;
	p->index[i] = p->n + 1;
	p->n++;
	if (layout)
		p->layout = true;
	return true;
}

/* Whether there are at most most elements in top's tree, top among them. */
static bool elements_within(dom_node *top, unsigned most)
{
	dom_node *n = dom_node_ref(top);
	unsigned count = 0;
	bool ok = true;
	while (n != NULL) {
		dom_node *next = NULL;
		dom_node_type type;
		if (dom_node_get_node_type(n, &type) == DOM_NO_ERR &&
				type == DOM_ELEMENT_NODE) {
			if (++count > most) {
				ok = false;
				break;
			}
			if (dom_node_get_first_child(n, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(n);
				n = next;
				continue;
			}
		}
		while (n != NULL) {
			if (n == top) {
				dom_node_unref(n);
				n = NULL;
				break;
			}
			next = NULL;
			if (dom_node_get_next_sibling(n, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(n);
				n = next;
				break;
			}
			next = NULL;
			dom_node_get_parent_node(n, &next);
			dom_node_unref(n);
			n = next;
		}
	}
	if (n != NULL)
		dom_node_unref(n);
	return ok;
}

/* Selects the styles of an element and those under it anew (each shown
 * one's box has its old ones; narrow, only those under an element whose
 * style changed, and those that came out as they were are not kept);
 * false if any changed in a way that cannot be given in place. */
static bool paint_select_tree(struct paint *p, dom_node *top,
		const css_computed_style *parent, const css_computed_style *root)
{
	dom_node *n = dom_node_ref(top);
	unsigned count = 0;
	bool ok = true;
	while (n != NULL && ok) {
		dom_node *next = NULL;
		dom_node_type type;
		bool down = false;
		if (dom_node_get_node_type(n, &type) == DOM_NO_ERR &&
				type == DOM_ELEMENT_NODE) {
			struct box *b = box_for_node(n);
			const css_computed_style *ps = parent;
			css_select_results *now;
			bool layout = false;
			if (n != top) {
				dom_node *pe = parent_element(n);
				struct sel *s = pe != NULL ? paint_find(p, pe) : NULL;
				if (pe != NULL)
					dom_node_unref(pe);
				if (s == NULL) {
					ok = false;
					break;
				}
				ps = s->now->styles[CSS_PSEUDO_ELEMENT_NONE];
			}
			if (shadow_trees_exist && shadow_root_of(n) != NULL) {
				ok = false;
				break;
			}
			/* (under the top, where only what it inherits changed:
			 * composed again, not selected) */
			now = p->compose && n != top ?
					paint_compose(p->c, n, ps, root) : NULL;
			if (now != NULL) {
				if (++p->composed > RESTYLE_MOST_COMPOSED) {
					css_select_results_destroy(now);
					ok = false;
					break;
				}
			} else {
				if (++count > RESTYLE_MOST_ELEMENTS) {
					ok = false;
					break;
				}
				/* (narrow: what libcss kept of this one's
				 * selection alone; it and those around it are
				 * as they were) */
				if (p->narrow)
					nscss_forget_node_data_one(n);
				now = paint_select(p->c, n, ps, root, false);
				html_keep_selected_in_place(p->c);
			}
			if (now == NULL) {
				ok = false;
				break;
			}
			if (b == NULL || b->node != n || b->styles == NULL) {
				/* (not shown: it must still not be, and then
				 * nothing under it is) */
				bool none = css_computed_display(
						now->styles[CSS_PSEUDO_ELEMENT_NONE],
						false) == CSS_DISPLAY_NONE;
				css_select_results_destroy(now);
				if (!none || b != NULL) {
					ok = false;
					break;
				}
			} else if (p->narrow && results_same(b->styles, now)) {
				/* (narrow: as it was; nor anything under it, whose
				 * selection the change cannot reach but through
				 * what it inherits) */
				css_select_results_destroy(now);
			} else if (!paint_same_kind(p, n, b, b->styles, now,
					&layout) ||
					!paint_add(p, n, b->styles, now, layout)) {
				css_select_results_destroy(now);
				ok = false;
				break;
			} else {
				/* (narrow: what is under it, only if what
				 * they would take from it changed; asked only
				 * of the top: below it, a style that changed
				 * did so in what it inherited) */
				down = !p->narrow || n != top ||
					!html_restyle_kids_same(p->c,
					p->s[p->n - 1].old->styles[
					CSS_PSEUDO_ELEMENT_NONE],
					now->styles[CSS_PSEUDO_ELEMENT_NONE]);
				/* (narrow, at the top, what they take from it
				 * changed: they are composed again unless its
				 * custom properties changed too, which their
				 * selection reads) */
				if (down && p->narrow && n == top)
					p->compose = customs_same(
						p->s[p->n - 1].old->styles[
						CSS_PSEUDO_ELEMENT_NONE],
						now->styles[
						CSS_PSEUDO_ELEMENT_NONE]);
				/* (and there are more under it than would be
				 * selected, or composed, again: its part is
				 * built again, or the whole tree, at once) */
				if (down && p->narrow && n == top &&
						!elements_within(top, p->compose ?
						RESTYLE_MOST_COMPOSED :
						RESTYLE_MOST_ELEMENTS)) {
					ok = false;
					break;
				}
				/* (OSSys: an inline SVG's elements have no
				 * boxes: its picture is made again from their
				 * styles when its own is given, paint_in_place) */
				if (down && html_svg_seen &&
						(b->flags & IS_REPLACED) &&
						html_svg_is_svg(n))
					down = false;
			}
		}
		if (down && dom_node_get_first_child(n, &next) == DOM_NO_ERR &&
				next != NULL) {
			dom_node_unref(n);
			n = next;
			continue;
		}
		while (n != NULL) {
			if (n == top) {
				dom_node_unref(n);
				n = NULL;
				break;
			}
			next = NULL;
			if (dom_node_get_next_sibling(n, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(n);
				n = next;
				break;
			}
			next = NULL;
			dom_node_get_parent_node(n, &next);
			dom_node_unref(n);
			n = next;
		}
	}
	if (n != NULL)
		dom_node_unref(n);
	return ok;
}

/* What layout kept of a box, worked out from what is in it, forgotten: its
 * widths and what they said of its height (as for a box just built). */
static void box_forget_widths(struct box *b)
{
	b->max_width = UNKNOWN_MAX_WIDTH;
	b->flags &= ~(HAS_HEIGHT | MAKE_HEIGHT | NEED_MIN);
}

static void boxes_forget_widths(struct box *b)
{
	for (struct box *ch = b->children; ch != NULL; ch = ch->next)
		boxes_forget_widths(ch);
	if (b->list_marker != NULL && b->list_marker->parent == b)
		boxes_forget_widths(b->list_marker);
	box_forget_widths(b);
}

/* Gives a box its element's new styles (or checks that it can be given
 * them, with apply false). Boxes of no element of their own (text, the end
 * of an inline, a list's marker, generated content) have one of their
 * element's styles. Narrow, a box whose element was not selected again, or
 * came out as it was, keeps its own. */
static bool paint_box(struct paint *p, struct box *b, dom_node *owner,
		bool apply)
{
	struct sel *s;
	if (b->flags & STYLE_OWNED) {
		/* (anonymous: drawn by what is in it; its style is its
		 * parent's, composed, and laid out by: narrow, its element's
		 * style must not have changed in what is laid out) */
		s = owner != NULL ? paint_find(p, owner) : NULL;
		return s == NULL || !s->layout;
	}
	if (b->style == NULL && b->styles == NULL)
		return true;
	s = owner != NULL ? paint_find(p, owner) : NULL;
	if (s == NULL)
		return p->narrow;
	if (b->node == owner)
		s->seen = true;
	if (b->styles != NULL && b->styles != s->old)
		return false;
	for (int i = 0; i < CSS_PSEUDO_ELEMENT_COUNT; i++) {
		if (s->old->styles[i] != NULL && b->style == s->old->styles[i]) {
			if (apply) {
				b->style = s->now->styles[i];
				if (b->styles != NULL)
					b->styles = s->now;
				/* (text in a new font is measured again) */
				if (s->layout && b->style != s->old->styles[i]) {
					if (b->text != NULL) {
						b->width = UNKNOWN_WIDTH;
						b->flags &= ~MEASURED;
					}
					if (b->space != 0)
						b->space = UNKNOWN_WIDTH;
				}
			}
			return true;
		}
	}
	return false;
}

/* Each box of a list of siblings (from b to last, or to the end), and
 * those in them. */
static bool paint_boxes(struct paint *p, struct box *b, struct box *last,
		dom_node *owner, bool apply)
{
	dom_node *open[32];
	unsigned nopen = 0;
	for (; b != NULL; b = b->next) {
		struct box *next_last = NULL;
		dom_node *own = owner;
		/* (a pseudo-element's boxes on a line have no node: they are of
		 * the element they are in) */
		if (b->type == BOX_INLINE_END && b->inline_end != NULL &&
				b->inline_end->node != NULL) {
			own = b->inline_end->node;
			if (nopen > 0 && open[nopen - 1] == own)
				nopen--;
		} else if (b->node != NULL) {
			own = b->node;
		} else if (nopen > 0) {
			own = open[nopen - 1];
		}
		if (!paint_box(p, b, own, apply))
			return false;
		if (b->type == BOX_INLINE && b->inline_end != NULL &&
				b->node != NULL) {
			if (nopen == sizeof open / sizeof open[0])
				return false;
			open[nopen++] = b->node;
		}
		if (b->list_marker != NULL && b->list_marker->parent == b &&
				!paint_box(p, b->list_marker, own, apply))
			return false;
		if (b->children != NULL && !paint_boxes(p, b->children,
				next_last, b->node != NULL ? b->node : own, apply))
			return false;
		if (b == last)
			break;
	}
	return true;
}

/* An element's state changed (or, narrow, its own style may have): its new
 * styles, and those under it, given to their boxes in place, if only what
 * is drawn changed (narrow: or what is laid out, the boxes staying as they
 * are; *laid then, and the boxes of each element whose style changed so
 * forget what layout kept of them) (false, with nothing changed, if not);
 * where they are is drawn again. */
static bool paint_in_place(html_content *c, dom_node *top, bool narrow,
		struct area *area, bool *apart, bool *laid)
{
	struct paint p = { c, NULL, 0, 0, NULL, 0, 0, false, narrow, false,
			false, 0 };
	struct box *b = box_for_node(top), *pb;
	const css_computed_style *parent = NULL, *root = NULL;
	dom_node *pe;
	bool ok;

	*laid = false;
	if (b == NULL || b->node != top || b->styles == NULL ||
			near_shadow(top))
		return false;
	pe = parent_element(top);
	if (pe != NULL) {
		pb = box_for_node(pe);
		dom_node_unref(pe);
		if (pb == NULL || pb->styles == NULL)
			return false;
		parent = pb->styles->styles[CSS_PSEUDO_ELEMENT_NONE];
		if (c->layout == NULL || c->layout->styles == NULL)
			return false;
		root = c->layout->styles->styles[CSS_PSEUDO_ELEMENT_NONE];
	} else if (narrow) {
		return false;
	}
	/* (what libcss kept of the elements' selections; narrow, of each as
	 * it is selected again) */
	if (!narrow)
		nscss_forget_node_data(top);
	ok = paint_select_tree(&p, top, parent, root);
	/* Its boxes: a block's, those in it; an inline's, those up to its
	 * end. */
	if (ok && p.n > 0) {
		struct box *last = b->type == BOX_INLINE && b->inline_end != NULL ?
				b->inline_end : b;
		struct box *save = last->next;
		dom_node *owner = NULL;
		last->next = NULL;
		if (b->parent != NULL && b->parent->node != NULL)
			owner = b->parent->node;
		ok = paint_boxes(&p, b, last, owner, false);
		for (unsigned i = 0; ok && i < p.n; i++)
			if (!p.s[i].seen)
				ok = false;
		if (ok) {
			struct box *where = b->type == BOX_INLINE &&
					b->parent != NULL ? b->parent : b;
			struct area a = { false, 0, 0, 0, 0 };
			paint_boxes(&p, b, last, owner, true);
			/* (OSSys) inline SVGs' pictures, made again from their
			 * elements' styles under the new ones */
			for (unsigned i = 0; html_svg_seen && i < p.n; i++) {
				struct box *e = box_for_node(p.s[i].n);
				if (e != NULL && e->node == p.s[i].n &&
						(e->flags & IS_REPLACED) &&
						html_svg_is_svg(p.s[i].n))
					html_svg_restyle(c, e);
			}
			if (!*apart && !area_of_part(c, where, &a))
				*apart = true;
			for (struct box *up = where->parent; !*apart && up != NULL;
					up = up->parent)
				if (drawn_apart(c, up))
					*apart = true;
			if (a.any) {
				area_add(area, a.x0 - p.outline, a.y0 - p.outline,
						a.x1 + p.outline, a.y1 + p.outline);
			}
			/* (laid out again: what layout kept of the boxes of
			 * each element whose style changed so, and of all
			 * around them, as when its part is built again) */
			for (unsigned i = 0; p.layout && i < p.n; i++) {
				struct box *e = box_for_node(p.s[i].n);
				if (!p.s[i].layout || e == NULL)
					continue;
				if (e->type == BOX_INLINE && e->inline_end != NULL) {
					for (struct box *x = e; x != NULL; x = x->next) {
						boxes_forget_widths(x);
						if (x == e->inline_end)
							break;
					}
				} else {
					boxes_forget_widths(e);
				}
				for (struct box *up = e->parent; up != NULL;
						up = up->parent)
					box_forget_widths(up);
			}
			*laid = p.layout;
		}
		last->next = save;
	}
	for (unsigned i = 0; i < p.n; i++)
		css_select_results_destroy(ok ? p.s[i].old : p.s[i].now);
	if (ok && c->restyle != NULL)
		c->restyle->composed += p.composed;
	free(p.s);
	free(p.index);
	if (ok && narrow && html_keep_checking())
		paint_check(c, top, root);
	return ok;
}

/* exported interface documented in html/restyle.h */
bool html_restyle_parts(html_content *c)
{
	struct html_restyle *r = c->restyle;
	dom_node *roots[RESTYLE_NOTES];
	struct box *olds[RESTYLE_NOTES];
	unsigned nroots = 0, elements = 0, built = 0;
	struct box *made[RESTYLE_NOTES];
	/* (the boxes given new styles in place and laid out again) */
	struct box *laid_boxes[RESTYLE_NOTES];
	unsigned nlaid = 0;
	struct area area = { false, 0, 0, 0, 0 };
	bool apart = c->scroll_dependent;
	bool refocus = false;
	uint64_t t0, t1;
	bool done = true;

	if (r == NULL)
		return false;
	if (r->whole)
		{ html_relayout_why("r->whole"); goto whole; }
	if (r->n == 0)
		return true;
	if ((c->base.status != CONTENT_STATUS_READY &&
			c->base.status != CONTENT_STATUS_DONE) ||
			c->layout == NULL || c->bctx == NULL ||
			c->frameset != NULL || c->box_conversion_context != NULL ||
			c->drag_type != HTML_DRAG_NONE ||
			c->visible_select_menu != NULL ||
			(c->sel != NULL && selection_active(c->sel)))
		{ html_relayout_why("not ready, drag, selection"); goto whole; }
	nsu_getmonotonic_ms(&t0);

	/* (OSSys) A change inside an inline SVG: its picture made again from
	 * its elements' styles, nothing laid out (html_object_replace). */
	{
		unsigned k = 0;
		for (unsigned i = 0; i < r->n; i++) {
			struct restyle_note *e = &r->notes[i];
			struct box *sb;
			if (!e->svg) {
				r->notes[k++] = *e;
				continue;
			}
			sb = in_document(e->node) ? box_for_node(e->node) : NULL;
			if (sb != NULL && sb->node == e->node &&
					(sb->flags & IS_REPLACED))
				html_svg_restyle(c, sb);
			dom_node_unref(e->node);
			r->painted++;
		}
		r->n = k;
		if (r->n == 0) {
			nsu_getmonotonic_ms(&t1);
			r->took = (unsigned) (t1 - t0);
			return true;
		}
	}

	/* A change of state alone (not before siblings), at an element not
	 * under another's such change, and a change of an element's own style
	 * (narrow: what is under it where what they inherit changed): given in
	 * place where it can be; the second laid out again, where its boxes
	 * stay as they are. */
	{
		struct area pa = { false, 0, 0, 0, 0 };
		bool papart = c->scroll_dependent;
		unsigned painted = 0, k = 0;
		bool given[RESTYLE_NOTES];
		for (unsigned i = 0; i < r->n; i++) {
			given[i] = false;
			struct restyle_note *e = &r->notes[i];
			bool under = false, laid = false;
			if (!(e->state || e->inplace) || e->siblings ||
					!in_document(e->node))
				continue;
			for (unsigned j = 0; e->state && j < r->n && !under; j++)
				if (j != i && r->notes[j].state &&
						!r->notes[j].siblings &&
						r->notes[j].node != e->node &&
						node_within(e->node,
						r->notes[j].node))
					under = true;
			if (under)
				continue;
			if (paint_in_place(c, e->node, !e->state, &pa, &papart,
					&laid)) {
				given[i] = true;
				painted++;
				if (laid && nlaid < RESTYLE_NOTES) {
					struct box *lb = box_for_node(e->node);
					if (lb != NULL && lb->type == BOX_INLINE &&
							lb->parent != NULL)
						lb = lb->parent;
					if (lb != NULL)
						laid_boxes[nlaid++] = lb;
					else
						papart = true;
				} else if (laid) {
					papart = true;
				}
			}
		}
		if (painted > 0) {
			/* (with the notes under those given in place) */
			for (unsigned i = 0; i < r->n; i++) {
				struct restyle_note *e = &r->notes[i];
				if (given[i] || !e->state || e->siblings)
					continue;
				for (unsigned j = 0; j < r->n; j++)
					if (given[j] && node_within(e->node,
							r->notes[j].node)) {
						given[i] = true;
						break;
					}
			}
			r->painted += painted;
			if (nlaid > 0) {
				/* (laid out with the parts, below: where they
				 * were is drawn again with the rest) */
				area = pa;
				apart |= papart;
			} else if (papart) {
				content__request_redraw(&c->base, 0, 0,
						c->base.width, c->base.height);
			} else if (pa.any) {
				content__request_redraw(&c->base, pa.x0, pa.y0,
						pa.x1 - pa.x0, pa.y1 - pa.y0);
			}
		}
		for (unsigned i = 0; i < r->n; i++) {
			if (given[i])
				dom_node_unref(r->notes[i].node);
			else
				r->notes[k++] = r->notes[i];
		}
		r->n = k;
		if (r->n == 0 && nlaid == 0) {
			nsu_getmonotonic_ms(&t1);
			r->took = (unsigned) (t1 - t0);
			return true;
		}
	}

	/* Each change, to the element whose boxes are built again for it. */
	for (unsigned i = 0; i < r->n; i++) {
		dom_node *n = dom_node_ref(r->notes[i].node);
		bool own = r->notes[i].own;
		struct box *b;

		if (near_shadow(n)) {
			dom_node_unref(n);
			{ html_relayout_why("near shadow"); goto whole; }
		}
		if (!in_document(n)) {
			/* (taken out since: what that did is noted too) */
			dom_node_unref(n);
			continue;
		}
		if (r->notes[i].siblings) {
			/* (its parent's children, it among them) */
			dom_node *p = parent_element(n);
			dom_node_unref(n);
			if (p == NULL)
				{ html_relayout_why("siblings at root"); goto whole; }
			n = p;
			own = false;
		}
		b = box_for_node(n);
		if (b == NULL && box_contents_for_node(n) == NULL) {
			/* Not shown when the tree was built: if its own style
			 * cannot have changed, it is still not, nor anything
			 * under it. */
			dom_node *p;
			if (!own) {
				/* (OSSys: an iframe there has a window all
				 * the same: html/box_special.c) */
				html_iframes_hidden_change(c, n, false);
				dom_node_unref(n);
				continue;
			}
			p = parent_element(n);
			if (p != NULL && box_for_node(p) == NULL &&
					box_contents_for_node(p) == NULL)
				html_iframes_hidden_change(c, n, false);
			dom_node_unref(n);
			if (p == NULL)
				{ html_relayout_why("hidden at root"); goto whole; }
			if (box_for_node(p) == NULL &&
					box_contents_for_node(p) == NULL) {
				/* (its parent is not shown) */
				dom_node_unref(p);
				continue;
			}
			n = p;
			b = box_for_node(n);
		}
		if (b == NULL && !shown_through_contents(&n, &b))
			{ html_relayout_why("display contents"); goto whole; }
		while (!suitable(n, b)) {
			dom_node *p;
			if (is_root(n)) {
				dom_node_unref(n);
				{ html_relayout_why("root"); goto whole; }
			}
			p = parent_element(n);
			dom_node_unref(n);
			if (p == NULL)
				{ html_relayout_why("no parent"); goto whole; }
			n = p;
			b = box_for_node(n);
			if (b == NULL && !shown_through_contents(&n, &b))
				{ html_relayout_why("display contents up"); goto whole; }
		}
		/* (once each) */
		{
			bool have = false;
			for (unsigned k = 0; k < nroots; k++)
				if (roots[k] == n)
					have = true;
			if (have) {
				dom_node_unref(n);
				continue;
			}
		}
		roots[nroots] = n;
		olds[nroots] = b;
		nroots++;
	}

	for (unsigned i = 0; i < nroots; i++)
		made[i] = NULL;

	/* A part under another is built with it; a part's old boxes must be
	 * under the other's if (and only if) its element is (an element
	 * moved from one part to another is not followed). */
	for (unsigned i = 0; i < nroots; i++) {
		for (unsigned k = 0; k < nroots; k++) {
			bool dom_in, box_in;
			if (i == k || roots[i] == NULL || roots[k] == NULL)
				continue;
			dom_in = node_within(roots[i], roots[k]);
			box_in = box_within(olds[i], olds[k]);
			if (dom_in != box_in) {
				done = false;
				break;
			}
			if (dom_in) {
				dom_node_unref(roots[i]);
				roots[i] = NULL;
				break;
			}
		}
		if (!done)
			break;
	}
	for (unsigned i = 0; done && i < nroots; i++)
		if (roots[i] != NULL &&
				!part_allowed(roots[i], olds[i], &elements))
			done = false;
	for (unsigned i = 0; done && i < nroots; i++)
		if (roots[i] != NULL && !part_focus(c, olds[i], &refocus))
			done = false;

	/* Each part built again; one whose element's boxes are of another
	 * kind now (it was hidden, or is shown otherwise) is built with its
	 * parent's instead (the nearest that can be: a few times at most). */
	for (unsigned i = 0; done && i < nroots; i++) {
		unsigned tries = 0;
		if (roots[i] == NULL)
			continue;
		while (!part_build(c, roots[i], olds[i], &made[i], &area,
				&apart)) {
			dom_node *n = roots[i];
			struct box *b = NULL;
			if (++tries > 3 || is_root(n)) {
				done = false;
				break;
			}
			do {
				dom_node *p = parent_element(n);
				dom_node_unref(n);
				n = p;
				b = n != NULL ? box_for_node(n) : NULL;
			} while (n != NULL && b != NULL && !is_root(n) &&
					!suitable(n, b));
			roots[i] = n;
			if (n == NULL || b == NULL || !suitable(n, b)) {
				done = false;
				break;
			}
			olds[i] = b;
			/* (the parts under it, built or not, are built with it) */
			for (unsigned k = 0; k < nroots; k++) {
				if (k != i && roots[k] != NULL &&
						node_within(roots[k], n)) {
					dom_node_unref(roots[k]);
					roots[k] = NULL;
					made[k] = NULL;
				}
			}
			if (!part_allowed(n, b, &elements) ||
					!part_focus(c, b, &refocus)) {
				done = false;
				break;
			}
		}
		if (done)
			built++;
	}
	for (unsigned i = 0; i < nroots; i++)
		if (roots[i] != NULL)
			dom_node_unref(roots[i]);
	if (!done) {
		/* (what has been built stays, laid out and shown, while the
		 * whole tree is built again beside it) */
		if (built > 0)
			content__reformat(&c->base, false,
					c->base.available_width,
					c->base.available_height);
		{ html_relayout_why("part not allowed or failed"); goto whole; }
	}
	notes_clear(r);
	r->rebuilt += built;

	if (built > 0 || nlaid > 0) {
		/* The page laid out again; if nothing outside the parts (and
		 * the boxes laid out in place) moved, only where they were and
		 * are now is drawn again, else the whole window, as after any
		 * layout. */
		struct geoms before = { NULL, 0, 0, false };
		struct geoms after = { NULL, 0, 0, false };
		struct box *skip[RESTYLE_NOTES * 2];
		unsigned nskip = 0;
		int w = c->base.width, h = c->base.height;
		for (unsigned i = 0; i < nroots; i++)
			if (made[i] != NULL) {
				skip[nskip++] = made[i];
				for (struct box *b = made[i]->parent; b != NULL;
						b = b->parent)
					if (drawn_apart(c, b))
						apart = true;
			}
		for (unsigned i = 0; i < nlaid; i++) {
			bool have = false;
			for (unsigned j = 0; j < nskip; j++)
				if (skip[j] == laid_boxes[i] ||
						box_within(laid_boxes[i], skip[j]))
					have = true;
			if (have)
				continue;
			skip[nskip++] = laid_boxes[i];
			for (struct box *b = laid_boxes[i]->parent; b != NULL;
					b = b->parent)
				if (drawn_apart(c, b))
					apart = true;
		}
		/* (what is drawn may be ordered otherwise: html_layer.c) */
		if (nlaid > 0)
			html_layer_changed(c);
		if (!apart)
			geoms_of(c->layout, skip, nskip, &before);
		content__reformat(&c->base, true, c->base.available_width,
				c->base.available_height);
		if (!apart) {
			geoms_of(c->layout, skip, nskip, &after);
			for (unsigned i = 0; i < nskip && !apart; i++)
				if (!area_of_part(c, skip[i], &area))
					apart = true;
		}
		if (!apart && geoms_same(&before, &after) &&
				w == c->base.width && h == c->base.height) {
			if (area.any)
				content__request_redraw(&c->base, area.x0,
						area.y0, area.x1 - area.x0,
						area.y1 - area.y0);
		} else {
			union content_msg_data data;
			data.background = false;
			content_broadcast(&c->base, CONTENT_MSG_REFORMAT, &data);
		}
		free(before.g);
		free(after.g);
		if (refocus)
			html_input_rebuild_done(c, true);
		/* (a fetch let go was the last one) */
		if (c->base.status == CONTENT_STATUS_READY && c->base.active == 0)
			content_set_done(&c->base);
	}
	nsu_getmonotonic_ms(&t1);
	r->took = (unsigned) (t1 - t0);
	return true;

whole:
	notes_clear(r);
	r->whole = false;
	return false;
}
