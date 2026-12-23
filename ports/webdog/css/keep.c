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
 * Keeping elements' styles when the box tree is built again (OSSys): see
 * html/keep.h.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dom/dom.h>
#include <libcss/libcss.h>

#include "utils/corestrings.h"
#include "css/select.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/shadow.h"
#include "html/restyle.h"
#include "html/relayout.h"
#include "html/keep.h"

/** Notes kept before everything is forgotten instead. */
#define KEEP_MOST_NOTES 4096

/* A change noted at an element: the newest numbers of changes to its own
 * style, and to the styles of everything under it. */
struct keep_mark {
	dom_node *n;		/**< referenced; NULL: a free slot */
	unsigned own, sub;
};

struct html_keep {
	unsigned count;		/**< the last number given */
	unsigned floor;		/**< styles selected before it are not kept */
	unsigned whole_from;	/**< the number a whole building began at */
	unsigned dropped;	/**< notes no newer than this were let go of
				 * (marks_drop_to) */
	bool on;		/**< what is being built may keep styles */
	unsigned kept, selected;	/**< elements whose styles were kept,
					 * and selected, since the page began
					 * (for the tests) */
	unsigned svg_kept;	/**< inline SVGs' pictures kept (the same) */
	bool hold;		/**< html_dom_changed forgets nothing */
	/** what the styles were last selected against */
	css_select_ctx *ctx;
	/* (the units: those parts of a css_unit_ctx that are not the
	 * root's style) */
	css_fixed vw, vh, fs_default, fs_minimum, dpi;
	const void *measure, *pw;
	css_media media;
	uint8_t root_type;	/**< the root's font size (rem) */
	css_fixed root_size;
	css_unit root_unit;
	bool have_conditions;
	/** the notes: open addressing, a power of two in size */
	struct keep_mark *marks;
	unsigned size, used;
};

static unsigned debug;
#define KEEP_NOKEEP 1u
#define KEEP_CHECK 2u
#define KEEP_WHY 4u
static bool debug_read;

static void debug_init(void)
{
	const char *e;
	if (debug_read)
		return;
	debug_read = true;
	e = getenv("WEBDOG_STYLE");
	if (e == NULL)
		return;
	if (strstr(e, "nokeep") != NULL)
		debug |= KEEP_NOKEEP;
	if (strstr(e, "check") != NULL)
		debug |= KEEP_CHECK;
	if (strstr(e, "why") != NULL)
		debug |= KEEP_WHY;
}

static struct html_keep *keep_of(html_content *c)
{
	if (c->keep == NULL)
		c->keep = calloc(1, sizeof *c->keep);
	return c->keep;
}

/* ---- the notes -------------------------------------------------------------- */

static unsigned slot_of(const struct html_keep *k, const dom_node *n)
{
	uintptr_t h = (uintptr_t) n;
	h ^= h >> 7;
	return (unsigned) ((h * 2654435761u) >> 4) & (k->size - 1);
}

static struct keep_mark *mark_find(const struct html_keep *k, const dom_node *n)
{
	unsigned i;
	if (k->used == 0)
		return NULL;
	for (i = slot_of(k, n); k->marks[i].n != NULL; i = (i + 1) & (k->size - 1))
		if (k->marks[i].n == n)
			return &k->marks[i];
	return NULL;
}

static void marks_clear(struct html_keep *k)
{
	for (unsigned i = 0; i < k->size; i++)
		if (k->marks[i].n != NULL) {
			dom_node_unref(k->marks[i].n);
			k->marks[i].n = NULL;
		}
	k->used = 0;
}

/* Everything selected before now is forgotten. */
static void forget(struct html_keep *k)
{
	if ((debug & KEEP_WHY) && k->used + k->count > 0)
		fprintf(stderr, "KEEP forget\n");
	k->floor = ++k->count;
	marks_clear(k);
}

static bool marks_grow(struct html_keep *k)
{
	unsigned size = k->size == 0 ? 64 : k->size * 2;
	struct keep_mark *m = calloc(size, sizeof *m), *old = k->marks;
	unsigned oldsize = k->size;
	if (m == NULL)
		return false;
	k->marks = m;
	k->size = size;
	for (unsigned i = 0; i < oldsize; i++) {
		if (old[i].n != NULL) {
			unsigned j = slot_of(k, old[i].n);
			while (m[j].n != NULL)
				j = (j + 1) & (size - 1);
			m[j] = old[i];
		}
	}
	free(old);
	return true;
}

/* Notes a change at an element: to its own style (sub false), or to those of
 * everything under it too. */
static void mark(html_content *c, dom_node *n, bool sub)
{
	struct html_keep *k;
	struct keep_mark *m;
	unsigned seq;
	/* (before the first layout there are no styles to keep) */
	if (!c->had_initial_layout || n == NULL)
		return;
	k = keep_of(c);
	if (k == NULL)
		return;
	seq = ++k->count;
	m = mark_find(k, n);
	if (m == NULL) {
		unsigned i;
		if (k->used >= KEEP_MOST_NOTES) {
			forget(k);
			return;
		}
		if ((k->used + 1) * 2 > k->size && !marks_grow(k)) {
			forget(k);
			return;
		}
		for (i = slot_of(k, n); k->marks[i].n != NULL;
				i = (i + 1) & (k->size - 1))
			;
		m = &k->marks[i];
		m->n = dom_node_ref(n);
		m->own = m->sub = 0;
		k->used++;
	}
	m->own = seq;
	if (sub)
		m->sub = seq;
}

/* Lets go of the notes no older than seq. */
static void marks_drop_to(struct html_keep *k, unsigned seq)
{
	struct keep_mark *old = k->marks;
	unsigned oldsize = k->size, kept = 0;
	if (seq > k->dropped)
		k->dropped = seq;
	if (k->used == 0)
		return;
	for (unsigned i = 0; i < oldsize; i++)
		if (old[i].n != NULL && (old[i].own > seq || old[i].sub > seq))
			kept++;
	if (kept == k->used)
		return;
	k->marks = NULL;
	k->size = 0;
	k->used = 0;
	if (kept > 0 && !marks_grow(k)) {
		/* (no memory: nothing is kept) */
		k->marks = old;
		k->size = oldsize;
		k->used = kept;
		forget(k);
		return;
	}
	while (kept > 0 && kept * 2 > k->size && marks_grow(k))
		;
	for (unsigned i = 0; i < oldsize; i++) {
		if (old[i].n == NULL)
			continue;
		if (old[i].own > seq || old[i].sub > seq) {
			unsigned j = slot_of(k, old[i].n);
			while (k->marks[j].n != NULL)
				j = (j + 1) & (k->size - 1);
			k->marks[j] = old[i];
			k->used++;
		} else {
			dom_node_unref(old[i].n);
		}
	}
	free(old);
}

/* The parent element (a new reference), or NULL. */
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

/* ---- noting changes ----------------------------------------------------- */

/* exported interface documented in html/keep.h */
void html_keep_attr(html_content *c, dom_node *e, struct dom_event *evt)
{
	dom_html_element_type tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
	dom_node_type type;
	if (!c->had_initial_layout)
		return;
	if (dom_node_get_node_type(e, &type) != DOM_NO_ERR ||
			type != DOM_ELEMENT_NODE) {
		html_keep_forget(c);
		return;
	}
	/* (a base element's address: every URL an inline style resolves) */
	if (dom_html_element_get_tag_type(e, &tag) == DOM_NO_ERR &&
			tag == DOM_HTML_ELEMENT_TYPE_BASE) {
		html_keep_forget(c);
		return;
	}
	/* (a class, id, style, data- or aria- attribute no compound before a
	 * descendant or child combinator tests: its own style, and what is
	 * under it through what they inherit) */
	mark(c, e, !html_restyle_attr_own(c, evt));
	if (html_restyle_attr_siblings(c, evt)) {
		dom_node *p = parent_element(e);
		if (p != NULL) {
			mark(c, p, true);
			dom_node_unref(p);
		} else {
			html_keep_forget(c);
		}
	}
}

/* exported interface documented in html/keep.h */
void html_keep_children(html_content *c, dom_node *e)
{
	uint32_t flags = 0;
	dom_node_type type;
	if (!c->had_initial_layout)
		return;
	if (dom_node_get_node_type(e, &type) != DOM_NO_ERR) {
		html_keep_forget(c);
		return;
	}
	if (type == DOM_DOCUMENT_FRAGMENT_NODE)
		return;
	if (type != DOM_ELEMENT_NODE) {
		/* (the document's own children: the root) */
		html_keep_forget(c);
		return;
	}
	if (!html_restyle_deps(c, &flags))
		flags = ~0u;
	if (flags & (CSS_SIBLING_DEP_STRUCTURAL | CSS_SIBLING_DEP_COMBINATOR |
			CSS_SIBLING_DEP_EMPTY))
		/* (what siblings each child has: its style and so
		 * everything under it) */
		mark(c, e, true);
	else if (flags & CSS_SIBLING_DEP_EMPTY_USED)
		mark(c, e, false);
}

/* exported interface documented in html/keep.h */
void html_keep_inserted(html_content *c, dom_node *n)
{
	dom_node_type type;
	/* (an element that had no box has none to keep: one moved has) */
	if (dom_node_get_node_type(n, &type) == DOM_NO_ERR &&
			type == DOM_ELEMENT_NODE && box_for_node(n) != NULL)
		mark(c, n, true);
}

/* exported interface documented in html/keep.h */
void html_keep_state(html_content *c, dom_node *e, bool siblings)
{
	mark(c, e, true);
	if (siblings) {
		dom_node *p = parent_element(e);
		if (p != NULL) {
			mark(c, p, true);
			dom_node_unref(p);
		} else {
			html_keep_forget(c);
		}
	}
}

/* exported interface documented in html/keep.h */
void html_keep_has(html_content *c, dom_node *e, bool sub, bool siblings)
{
	if (siblings) {
		html_keep_state(c, e, true);
		return;
	}
	mark(c, e, sub);
}

/* exported interface documented in html/keep.h */
void html_keep_forget_at(html_content *c, const char *where, int line)
{
	struct html_keep *k = keep_of(c);
	if (k == NULL)
		return;
	if ((debug & KEEP_WHY) && k->used + k->count > 0)
		fprintf(stderr, "KEEP forget at %s:%d\n", where, line);
	forget(k);
}

/* exported interface documented in html/keep.h */
void html_keep_hold(html_content *c, bool hold)
{
	struct html_keep *k = keep_of(c);
	if (k != NULL)
		k->hold = hold;
}

/* exported interface documented in html/keep.h */
bool html_keep_held(html_content *c)
{
	return c->keep != NULL && c->keep->hold;
}

/* ---- building ------------------------------------------------------------- */

static bool unit_same(const struct html_keep *k, const css_unit_ctx *b)
{
	return k->vw == b->viewport_width && k->vh == b->viewport_height &&
			k->fs_default == b->font_size_default &&
			k->fs_minimum == b->font_size_minimum &&
			k->dpi == b->device_dpi &&
			k->measure == (const void *) b->measure && k->pw == b->pw;
}

static bool media_same(const css_media *a, const css_media *b)
{
	return a->type == b->type && a->width == b->width &&
			a->height == b->height &&
			a->aspect_ratio == b->aspect_ratio &&
			a->orientation == b->orientation &&
			a->resolution.value == b->resolution.value &&
			a->resolution.unit == b->resolution.unit &&
			a->scan == b->scan && a->grid == b->grid &&
			a->update == b->update &&
			a->overflow_block == b->overflow_block &&
			a->overflow_inline == b->overflow_inline &&
			a->color == b->color && a->color_index == b->color_index &&
			a->monochrome == b->monochrome &&
			a->inverted_colors == b->inverted_colors &&
			a->prefers_color_scheme == b->prefers_color_scheme &&
			a->pointer == b->pointer &&
			a->any_pointer == b->any_pointer &&
			a->hover == b->hover && a->any_hover == b->any_hover &&
			a->light_level == b->light_level &&
			a->scripting == b->scripting &&
			a->prefers_reduced_motion == b->prefers_reduced_motion;
}

/* exported interface documented in html/keep.h */
bool html_keep_begin(html_content *c, bool whole)
{
	struct html_keep *k;
	debug_init();
	k = keep_of(c);
	if (k == NULL)
		return false;
	uint8_t root_type = 0;
	css_fixed root_size = 0;
	css_unit root_unit = CSS_UNIT_PX;
	k->on = false;
	if (c->select_ctx == NULL || !c->had_initial_layout ||
			c->prov_building || c->layout == NULL) {
		forget(k);
		return false;
	}
	/* (the root's font size, which rem is of: the root's box is the one
	 * the units are given, as the page was last laid out) */
	if (c->unit_len_ctx.root_style != NULL &&
			c->unit_len_ctx.root_style == c->layout->style)
		root_type = css_computed_font_size(c->unit_len_ctx.root_style,
				&root_size, &root_unit);
	/* (what every style was selected against; the first tree, built
	 * before the page was laid out, against units not yet known) */
	if (!k->have_conditions || k->ctx != c->select_ctx ||
			!unit_same(k, &c->unit_len_ctx) ||
			!media_same(&k->media, &c->media) || root_type == 0 ||
			root_type != k->root_type || root_size != k->root_size ||
			root_unit != k->root_unit) {
		if (debug & KEEP_WHY)
			fprintf(stderr, "KEEP forget: conditions (%d %d %d %d %d %d)\n",
					!k->have_conditions, k->ctx != c->select_ctx,
					!unit_same(k, &c->unit_len_ctx),
					!media_same(&k->media, &c->media),
					root_type, root_size != k->root_size);
		forget(k);
		k->ctx = c->select_ctx;
		k->vw = c->unit_len_ctx.viewport_width;
		k->vh = c->unit_len_ctx.viewport_height;
		k->fs_default = c->unit_len_ctx.font_size_default;
		k->fs_minimum = c->unit_len_ctx.font_size_minimum;
		k->dpi = c->unit_len_ctx.device_dpi;
		k->measure = (const void *) c->unit_len_ctx.measure;
		k->pw = c->unit_len_ctx.pw;
		k->media = c->media;
		k->root_type = root_type;
		k->root_size = root_size;
		k->root_unit = root_unit;
		k->have_conditions = true;
	}
	/* (container queries: a container whose size changes so that a
	 * condition asked of it is answered otherwise has what is under it
	 * noted, html/cq.c, as a change of state is) */
	if ((debug & KEEP_NOKEEP) || shadow_trees_exist) {
		if (debug & KEEP_WHY)
			fprintf(stderr, "KEEP off: shadow %d\n",
					shadow_trees_exist);
		forget(k);
		return false;
	}
	if (whole)
		k->whole_from = k->count;
	k->on = true;
	if (debug & KEEP_WHY)
		fprintf(stderr, "KEEP on (%s): count %u floor %u notes %u\n",
				whole ? "whole" : "part", k->count, k->floor,
				k->used);
	return true;
}

/* exported interface documented in html/keep.h */
void html_keep_end(html_content *c, bool whole, bool ok)
{
	struct html_keep *k = c->keep;
	if (k == NULL)
		return;
	/* (after a whole tree: each element shown has a box selected since
	 * the notes then, each other none) */
	if (whole && ok && k->on)
		marks_drop_to(k, k->whole_from);
	k->on = false;
}

/* exported interface documented in html/keep.h */
bool html_keep_on(html_content *c)
{
	return c->keep != NULL && c->keep->on;
}

/* Whether a change at an ancestor of n is newer than seq. */
static bool ancestors_changed(const struct html_keep *k, dom_node *n,
		unsigned seq)
{
	dom_node *p;
	if (k->used == 0)
		return false;
	p = parent_element(n);
	while (p != NULL) {
		const struct keep_mark *m = mark_find(k, p);
		dom_node *up;
		if (m != NULL && m->sub > seq) {
			dom_node_unref(p);
			return true;
		}
		up = parent_element(p);
		dom_node_unref(p);
		p = up;
	}
	return false;
}

/* exported interface documented in html/keep.h */
css_select_results *html_keep_style(html_content *c, dom_node *n,
		const struct box *old, const struct box *parent, bool top,
		struct keep_note *note)
{
	struct html_keep *k = c->keep;
	const struct keep_mark *m;
	css_select_results *r;

	note->seq = k != NULL ? k->count : 0;
	note->kids = KEEP_KIDS_NONE;
	note->kept = false;
	note->own = false;
	note->below = false;
	if (k == NULL || !k->on || old == NULL || old->node != n ||
			old->styles == NULL || old->keep_seq < k->floor)
		return NULL;
	m = mark_find(k, n);
	if (m != NULL && m->sub > old->keep_seq)
		return NULL;
	if (top) {
		if (ancestors_changed(k, n, old->keep_seq))
			return NULL;
	} else if (parent != NULL && parent->keep_kids != KEEP_KIDS_ALL) {
		/* (its parent's style changed, which alone it depends on:
		 * selected again, and what is under it keeps theirs if its
		 * own comes out the same) */
		if (parent->keep_kids == KEEP_KIDS_OWN)
			note->own = note->below = true;
		return NULL;
	}
	if (m != NULL && m->own > old->keep_seq) {
		note->own = true;
		return NULL;
	}
	r = css_select_results_share(old->styles);
	if (r == NULL)
		return NULL;
	note->seq = old->keep_seq;
	note->kids = KEEP_KIDS_ALL;
	note->kept = true;
	k->kept++;
	return r;
}

/* exported interface documented in html/keep.h */
unsigned html_keep_now(html_content *c)
{
	return c->keep != NULL ? c->keep->count : 0;
}

/* exported interface documented in html/keep.h */
bool html_keep_unchanged(html_content *c, dom_node *n, unsigned seq)
{
	const struct html_keep *k = c->keep;
	dom_node *at, *next;
	if (k == NULL || (debug & KEEP_NOKEEP) || shadow_trees_exist ||
			seq < k->floor || seq < k->dropped)
		return false;
	if (k->used == 0)
		return true;
	/* (n and every element under it) */
	at = dom_node_ref(n);
	while (at != NULL) {
		const struct keep_mark *m = mark_find(k, at);
		dom_node_type type = DOM_TEXT_NODE;
		if (m != NULL && (m->own > seq || m->sub > seq)) {
			dom_node_unref(at);
			return false;
		}
		next = NULL;
		if (dom_node_get_node_type(at, &type) == DOM_NO_ERR &&
				type == DOM_ELEMENT_NODE &&
				dom_node_get_first_child(at, &next) == DOM_NO_ERR &&
				next != NULL) {
			dom_node_unref(at);
			at = next;
			continue;
		}
		while (at != NULL) {
			if (at == n) {
				dom_node_unref(at);
				at = NULL;
				break;
			}
			next = NULL;
			if (dom_node_get_next_sibling(at, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(at);
				at = next;
				break;
			}
			if (dom_node_get_parent_node(at, &next) != DOM_NO_ERR)
				next = NULL;
			dom_node_unref(at);
			at = next;
		}
	}
	return true;
}

/* Whether two styles make an element the same query container, or none. */
static bool container_same(const css_computed_style *a,
		const css_computed_style *b)
{
	lwc_string *na = NULL, *nb = NULL;
	if (a == NULL || b == NULL)
		return false;
	if (css_computed_container_type(a) != css_computed_container_type(b))
		return false;
	css_computed_container_name(a, &na);
	css_computed_container_name(b, &nb);
	return na == nb;
}

/* exported interface documented in html/keep.h */
void html_keep_selected(html_content *c, dom_node *n, const struct box *old,
		const css_select_results *styles, bool root,
		struct keep_note *note)
{
	struct html_keep *k = c->keep;
	bool same, own, below;

	note->kept = false;
	note->kids = KEEP_KIDS_NONE;
	if (k == NULL) {
		note->seq = 0;
		return;
	}
	k->selected++;
	same = k->on && old != NULL && old->node == n && old->styles != NULL &&
			old->keep_seq >= k->floor && styles != NULL &&
			styles->styles[CSS_PSEUDO_ELEMENT_NONE] ==
			old->styles->styles[CSS_PSEUDO_ELEMENT_NONE];
	own = note->own;
	below = note->below;
	note->own = note->below = false;
	/* (the root's style: every length in rem, and everything under it) */
	if (root && k->on && !same)
		k->floor = ++k->count;
	note->seq = k->count;
	/* (what is under it keeps its styles only if nothing changed that
	 * they depend on beyond the element's own style, and that came out
	 * the same; if it came out otherwise, they are selected again, and
	 * what is under them keeps theirs below each that comes out the
	 * same, unless what makes it a query container changed: what is
	 * under it asks its containers, html/cq.c) */
	if (same && own) {
		note->kids = KEEP_KIDS_ALL;
	} else if (own && k->on && !root && old != NULL && old->node == n &&
			old->styles != NULL && old->keep_seq >= k->floor &&
			styles != NULL && container_same(
			old->styles->styles[CSS_PSEUDO_ELEMENT_NONE],
			styles->styles[CSS_PSEUDO_ELEMENT_NONE])) {
		/* (nor if nothing they would take from it changed; asked
		 * only of the element whose own change it was: below it, a
		 * style that changed did so in what it inherited, and what is
		 * under it takes that too) */
		note->kids = !below && html_restyle_kids_same(c,
				old->styles->styles[CSS_PSEUDO_ELEMENT_NONE],
				styles->styles[CSS_PSEUDO_ELEMENT_NONE]) ?
				KEEP_KIDS_ALL : KEEP_KIDS_OWN;
	}
}

/* exported interface documented in html/keep.h */
void html_keep_selected_in_place(html_content *c)
{
	if (c->keep != NULL)
		c->keep->selected++;
}

/* exported interface documented in html/keep.h */
void html_keep_counts(html_content *c, unsigned *kept, unsigned *selected)
{
	*kept = c->keep != NULL ? c->keep->kept : 0;
	*selected = c->keep != NULL ? c->keep->selected : 0;
}

/* ---- checking --------------------------------------------------------------- */

/* exported interface documented in html/keep.h */
bool html_keep_checking(void)
{
	debug_init();
	return (debug & KEEP_CHECK) != 0;
}

static void say_node(dom_node *n)
{
	dom_string *s = NULL;
	if (dom_node_get_node_name(n, &s) == DOM_NO_ERR && s != NULL) {
		fprintf(stderr, " <%s", dom_string_data(s));
		dom_string_unref(s);
	}
	s = NULL;
	if (dom_element_get_attribute(n, corestring_dom_id, &s) == DOM_NO_ERR &&
			s != NULL) {
		fprintf(stderr, " id=\"%.40s\"", dom_string_data(s));
		dom_string_unref(s);
	}
	s = NULL;
	if (dom_element_get_attribute(n, corestring_dom_class, &s) ==
			DOM_NO_ERR && s != NULL) {
		fprintf(stderr, " class=\"%.80s\"", dom_string_data(s));
		dom_string_unref(s);
	}
	fprintf(stderr, ">");
}

/* exported interface documented in html/keep.h */
void html_keep_compare(html_content *c, dom_node *n,
		const css_select_results *kept, const css_select_results *fresh)
{
	static unsigned said;
	(void) c;
	for (int i = 0; i < CSS_PSEUDO_ELEMENT_COUNT; i++) {
		const css_computed_style *a = kept->styles[i];
		const css_computed_style *b = fresh != NULL ?
				fresh->styles[i] : NULL;
		if (fresh == NULL)
			return;
		if (css_computed_style_equal(a, b))
			continue;
		if (said++ > 200)
			return;
		fprintf(stderr, "KEEP check differs: pseudo %d %s", i,
				a == NULL || b == NULL ? "present/absent" :
				css_computed_style_compare(a, b) ==
				CSS_STYLE_LAYOUT ? "layout" :
				css_computed_style_compare(a, b) ==
				CSS_STYLE_PAINT ? "paint" : "values");
		say_node(n);
		fprintf(stderr, "\n");
		html_relayout_spent(RELAYOUT_KEEP_DIFFER, 0);
		return;
	}
}

/* exported interface documented in html/keep.h */
void html_keep_svg_kept(html_content *c)
{
	if (c->keep != NULL)
		c->keep->svg_kept++;
}

/* exported interface documented in html/keep.h */
unsigned html_keep_svg_count(html_content *c)
{
	return c->keep != NULL ? c->keep->svg_kept : 0;
}

/* exported interface documented in html/keep.h */
void html_keep_compare_svg(html_content *c, dom_node *svg)
{
	(void) c;
	fprintf(stderr, "KEEP check differs: svg picture");
	say_node(svg);
	fprintf(stderr, "\n");
	html_relayout_spent(RELAYOUT_KEEP_DIFFER, 0);
}

/* exported interface documented in html/keep.h */
void html_keep_destroy(html_content *c)
{
	struct html_keep *k = c->keep;
	if (k == NULL)
		return;
	marks_clear(k);
	free(k->marks);
	free(k);
	c->keep = NULL;
}
