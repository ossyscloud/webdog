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
 * Container queries (OSSys): see cq.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <dom/dom.h>
#include <libcss/libcss.h>

#include "utils/corestrings.h"
#include "netsurf/content.h"
#include "content/content_protected.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/restyle.h"
#include "html/cq.h"

/* (layouts running in which a container's size changed and its insides
 * were styled again, at most) */
#define CQ_RUNS 3

/* (conditions kept for a container, at most: past them, any change of its
 * size matters) */
#define CQ_CONDS 8

/* (elements whose styles used container units worked out against a
 * container, kept, at most: past them, any change of its size restyles what
 * is under it) */
#define CQ_DEPS 64

struct cq_entry {
	dom_node *node;		/* a container (a reference) */
	css_fixed width, height;	/* its content box, CSS pixels */
	bool known;		/* its size is known */
	bool asked;		/* selection was given it (or its absence) */
	uint8_t type;		/* 2 if its height was asked for */
	/* what it was asked since its insides were last styled: the
	 * conditions (libcss's), and whether any change of its size matters
	 * (container units worked out against it, more conditions than are
	 * kept, its own pseudo-elements) */
	const void *conds[CQ_CONDS];
	uint8_t nconds;
	bool any;
	/* the elements whose styles used container units worked out against
	 * it (referenced), since what is under it was last styled */
	dom_node **deps;
	uint8_t ndeps;
};

struct html_cq {
	struct cq_entry *e;
	unsigned n, size;
	unsigned runs;
};

static html_content *content_of(dom_node *n)
{
	dom_document *doc = NULL;
	html_content *c = NULL;

	if (dom_node_get_owner_document(n, &doc) != DOM_NO_ERR || doc == NULL)
		return NULL;
	if (dom_node_get_user_data(doc,
			corestring_dom___ns_key_html_content_data,
			(void *) &c) != DOM_NO_ERR)
		c = NULL;
	dom_node_unref(doc);
	return c;
}

static dom_node *parent_element(dom_node *n)
{
	dom_node *p = NULL;
	dom_node_type t;

	if (dom_node_get_parent_node(n, &p) != DOM_NO_ERR || p == NULL)
		return NULL;
	if (dom_node_get_node_type(p, &t) != DOM_NO_ERR ||
			t != DOM_ELEMENT_NODE) {
		dom_node_unref(p);
		return NULL;
	}
	return p;
}

/* Whether a word is among the space-separated words of a list. */
static bool name_in(lwc_string *name, lwc_string *list)
{
	const char *l = lwc_string_data(list), *end = l + lwc_string_length(list);
	size_t n = lwc_string_length(name);

	while (l < end) {
		const char *w = l;
		while (l < end && *l != ' ')
			l++;
		if ((size_t) (l - w) == n &&
				memcmp(w, lwc_string_data(name), n) == 0)
			return true;
		l++;
	}
	return false;
}

/* Whether an element of this style is a query container for a query. */
static bool fits(const css_computed_style *style, lwc_string *name,
		uint8_t type)
{
	uint8_t t;
	lwc_string *names = NULL;

	if (style == NULL)
		return false;
	t = css_computed_container_type(style);
	if (t != CSS_CONTAINER_TYPE_SIZE &&
			(t != CSS_CONTAINER_TYPE_INLINE_SIZE || type > 1))
		return false;
	if (name == NULL)
		return true;
	css_computed_container_name(style, &names);
	return names != NULL && name_in(name, names);
}

/* An element's style, from its box (in the tree shown, or the one being
 * built); NULL if it has none, or none that can be a container (an inline
 * that is not atomic). */
static const css_computed_style *style_of(dom_node *e)
{
	struct box *b = box_for_node(e);

	if (b == NULL || b->type == BOX_INLINE || b->type == BOX_INLINE_END ||
			b->type == BOX_TEXT || b->type == BOX_BR)
		return NULL;
	return b->style;
}

static struct cq_entry *entry_for(html_content *c, dom_node *node)
{
	struct html_cq *q = c->cq;

	if (q == NULL) {
		q = c->cq = calloc(1, sizeof *q);
		if (q == NULL)
			return NULL;
	}
	for (unsigned i = 0; i < q->n; i++)
		if (q->e[i].node == node)
			return &q->e[i];
	if (q->n == q->size) {
		unsigned size = q->size != 0 ? q->size * 2 : 8;
		struct cq_entry *e = realloc(q->e, size * sizeof *e);
		if (e == NULL)
			return NULL;
		q->e = e;
		q->size = size;
	}
	memset(&q->e[q->n], 0, sizeof q->e[q->n]);
	q->e[q->n].node = dom_node_ref(node);
	return &q->e[q->n++];
}

/* The query container: from n's parent (or n, of the style self, if it is
 * given), its entry. */
static struct cq_entry *find(html_content *c, dom_node *n,
		const css_computed_style *self, lwc_string *name, uint8_t type)
{
	dom_node *e;

	if (self != NULL && fits(self, name, type))
		return entry_for(c, n);
	for (e = parent_element(n); e != NULL; ) {
		dom_node *p;
		if (fits(style_of(e), name, type)) {
			struct cq_entry *found = entry_for(c, e);
			dom_node_unref(e);
			return found;
		}
		p = parent_element(e);
		dom_node_unref(e);
		e = p;
	}
	return NULL;
}

static bool answer(struct cq_entry *q, uint8_t type, const void *cond,
		css_fixed *width, css_fixed *height)
{
	if (q == NULL)
		return false;
	q->asked = true;
	if (type > q->type)
		q->type = type;
	if (cond == NULL) {
		q->any = true;
	} else if (!q->any) {
		unsigned i;
		for (i = 0; i < q->nconds && q->conds[i] != cond; i++)
			;
		if (i == q->nconds) {
			if (q->nconds == CQ_CONDS)
				q->any = true;
			else
				q->conds[q->nconds++] = cond;
		}
	}
	if (!q->known)
		return false;
	*width = q->width;
	*height = q->height;
	return true;
}

/* exported interface documented in html/cq.h */
bool html_cq_container(dom_node *n, bool self, lwc_string *name,
		uint8_t type, const void *cond, css_fixed *width,
		css_fixed *height)
{
	html_content *c = content_of(n);

	if (c == NULL)
		return false;
	return answer(find(c, n, self ? style_of(n) : NULL, name, type), type,
			cond, width, height);
}

/* exported interface documented in html/cq.h */
const css_unit_ctx *html_cq_unit_ctx(dom_node *n,
		const css_computed_style *self, const css_select_ctx *select_ctx,
		const css_stylesheet *inline_style, const css_unit_ctx *unit_ctx,
		css_unit_ctx *space, struct html_cq_use *use)
{
	html_content *c;
	struct cq_entry *q;
	css_fixed w, h;

	use->w = use->h = NULL;
	use->axes = 0;
	if (((css_select_ctx_containers(select_ctx) |
			css_stylesheet_containers(inline_style)) &
			CSS_CONTAINER_UNITS) == 0 ||
			(c = content_of(n)) == NULL)
		return unit_ctx;
	memcpy(space, unit_ctx, sizeof *space);
	space->cq_units = true;
	space->cq_used = &use->axes;
	/* (the containers, which the style is noted against only if it
	 * uses their units: html_cq_used) */
	q = find(c, n, self, NULL, 1);
	if (q != NULL)
		use->w = q->node;
	w = q != NULL && q->known ? q->width : unit_ctx->viewport_width;
	q = find(c, n, self, NULL, 2);
	if (q != NULL)
		use->h = q->node;
	h = q != NULL && q->known ? q->height : unit_ctx->viewport_height;
	space->cq_width = w;
	space->cq_height = h;
	return space;
}

/* Notes an element whose style used a container's units. */
static void dep_add(struct cq_entry *e, dom_node *n, uint8_t type)
{
	if (e == NULL)
		return;
	e->asked = true;
	if (type > e->type)
		e->type = type;
	if (e->any)
		return;
	for (unsigned i = 0; i < e->ndeps; i++)
		if (e->deps[i] == n)
			return;
	if (e->deps == NULL)
		e->deps = malloc(CQ_DEPS * sizeof *e->deps);
	if (e->deps == NULL || e->ndeps == CQ_DEPS) {
		e->any = true;
		return;
	}
	e->deps[e->ndeps++] = dom_node_ref(n);
}

static void deps_clear(struct cq_entry *e)
{
	for (unsigned i = 0; i < e->ndeps; i++)
		dom_node_unref(e->deps[i]);
	e->ndeps = 0;
}

/* exported interface documented in html/cq.h */
void html_cq_used(dom_node *n, const struct html_cq_use *use)
{
	html_content *c;

	if (use->axes == 0 || (c = content_of(n)) == NULL)
		return;
	if ((use->axes & CSS_CQ_USED_WIDTH) && use->w != NULL)
		dep_add(entry_for(c, use->w), n, 1);
	if ((use->axes & CSS_CQ_USED_HEIGHT) && use->h != NULL)
		dep_add(entry_for(c, use->h), n, 2);
}

/* exported interface documented in html/cq.h */
void html_cq_note(dom_node *n, const css_computed_style *style)
{
	html_content *c;
	struct cq_entry *q;

	if (!fits(style, NULL, 1) || (c = content_of(n)) == NULL)
		return;
	q = entry_for(c, n);
	if (q != NULL) {
		q->asked = true;
		q->any = true;
	}
}

/* exported interface documented in html/cq.h */
void html_cq_laid_out(html_content *c)
{
	struct html_cq *q = c->cq;
	bool changed = false;
	unsigned k = 0;

	if (q == NULL)
		return;
	for (unsigned i = 0; i < q->n; i++) {
		struct cq_entry *e = &q->e[i];
		struct box *b = box_for_node(e->node);
		dom_node *p = NULL;
		css_fixed w = 0, h = 0;
		bool known = false, differs, units;

		/* (a container no longer in a document is forgotten) */
		if (dom_node_get_parent_node(e->node, &p) != DOM_NO_ERR ||
				p == NULL) {
			deps_clear(e);
			free(e->deps);
			dom_node_unref(e->node);
			continue;
		}
		dom_node_unref(p);
		if (b != NULL && style_of(e->node) != NULL &&
				b->width != UNKNOWN_WIDTH && b->height >= 0) {
			/* (a box's pixels are CSS pixels, as scripts are
			 * told them) */
			w = INTTOFIX(b->width);
			h = INTTOFIX(b->height);
			known = true;
		}
		differs = known != e->known || (known && (w != e->width ||
				(e->type > 1 && h != e->height)));
		/* (a size that answers every condition asked as the last
		 * did changes no style but those that used its units: what is
		 * under it stays as it is, but for them and what inherits
		 * from them) */
		units = false;
		if (differs && known && e->known && !e->any) {
			bool crossed = false;
			for (unsigned j = 0; j < e->nconds && !crossed; j++)
				crossed = css_container_condition_holds(
						e->conds[j], e->width,
						e->height, &c->unit_len_ctx) !=
					css_container_condition_holds(
						e->conds[j], w, h,
						&c->unit_len_ctx);
			differs = crossed;
			units = !crossed && e->ndeps > 0;
		}
		e->width = w;
		e->height = h;
		e->known = known;
		if (units && q->runs < CQ_RUNS) {
			unsigned kept = 0;
			for (unsigned j = 0; j < e->ndeps; j++) {
				dom_node *d = e->deps[j], *dp = NULL;
				/* (one taken out since is let go) */
				if (dom_node_get_parent_node(d, &dp) !=
						DOM_NO_ERR || dp == NULL) {
					dom_node_unref(d);
					continue;
				}
				dom_node_unref(dp);
				e->deps[kept++] = d;
				html_restyle_element(c, d);
			}
			e->ndeps = kept;
			changed = true;
		} else if (differs && e->asked && q->runs < CQ_RUNS) {
			e->asked = false;
			e->nconds = 0;
			e->any = false;
			deps_clear(e);
			html_restyle_state(c, e->node, false, false);
			changed = true;
		}
		q->e[k++] = *e;
	}
	q->n = k;
	q->runs = changed ? q->runs + 1 : 0;
}

/* exported interface documented in html/cq.h */
void html_cq_destroy(html_content *c)
{
	struct html_cq *q = c->cq;

	if (q == NULL)
		return;
	for (unsigned i = 0; i < q->n; i++) {
		deps_clear(&q->e[i]);
		free(q->e[i].deps);
		dom_node_unref(q->e[i].node);
	}
	free(q->e);
	free(q);
	c->cq = NULL;
}
