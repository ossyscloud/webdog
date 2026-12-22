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
 * Container queries (OSSys).
 *
 * libcss evaluates an @container rule's query for an element when it
 * selects the element's style, asking (its node_container handler) for the
 * size of the element's query container: its nearest ancestor whose
 * container-type and container-name fit the query. Lengths in container
 * units are worked out when a style is composed, against the same sizes
 * (nscss_get_style). A container's size is what the last layout gave its
 * box; one asked for before it was laid out is not known, and a query of it
 * does not hold.
 *
 * So after each layout (html_cq_laid_out) every container that was asked
 * about is looked at again: where its size is not what selection was given
 * and a condition asked of it would now be answered otherwise (or its own
 * pseudo-elements asked), what is under it is selected again and laid out
 * (html_restyle_state), up to a few times running, so that a query whose
 * answer changes the container's size cannot go on for ever. Where only the
 * size changed, the elements whose styles used container units worked out
 * against it (libcss says which, css_unit_ctx's cq_used; a few dozen kept,
 * past them as before) are styled again, each with what inherits from it
 * (html_restyle_element).
 *
 * Nothing of this is done for a document whose style sheets have neither
 * @container rules nor container units: libcss never asks, and the check
 * after layout is a test of a pointer that stays NULL.
 */

#ifndef NETSURF_HTML_CQ_H
#define NETSURF_HTML_CQ_H

#include <stdbool.h>
#include <stdint.h>

#include <libcss/libcss.h>

struct html_content;
struct dom_node;

/**
 * The query container of n (see css_select_handler's node_container): its
 * size in CSS pixels, false if there is none or its size is not known. The
 * condition asked of it, cond, is kept with it: when its size changes, what
 * is under it is styled again only if a condition asked would be answered
 * otherwise (or container units were worked out against it).
 */
bool html_cq_container(struct dom_node *n, bool self, lwc_string *name,
		uint8_t type, const void *cond, css_fixed *width,
		css_fixed *height);

/** Which query containers a style's container units were worked out against,
 * and which of the units it used (CSS_CQ_USED_*). */
struct html_cq_use {
	struct dom_node *w, *h;	/**< for cqw and cqi, for cqh and cqb (not
				 * referenced; NULL: the viewport's) */
	uint8_t axes;
};

/**
 * The context for composing n's style, in space, with the sizes of its query
 * containers for container units, if the document's style sheets (or
 * inline_style, n's style attribute) use them; else unit_ctx as it is. With
 * self (n's own style, for its pseudo-elements') n may be the container.
 * What the style composed in it used is said in *use, for html_cq_used.
 */
const css_unit_ctx *html_cq_unit_ctx(struct dom_node *n,
		const css_computed_style *self, const css_select_ctx *select_ctx,
		const css_stylesheet *inline_style, const css_unit_ctx *unit_ctx,
		css_unit_ctx *space, struct html_cq_use *use);

/** n's style (or its pseudo-elements') was composed with what
 * html_cq_unit_ctx gave: if it used container units, a change of those
 * containers' sizes styles n again. */
void html_cq_used(struct dom_node *n, const struct html_cq_use *use);

/**
 * n's style is style, and it has pseudo-elements: if it is a container,
 * their queries may ask about it, and its size is looked at after layout.
 */
void html_cq_note(struct dom_node *n, const css_computed_style *style);

/** After a layout: containers whose size changed so that a condition asked of
 * them is answered otherwise have their insides styled again. */
void html_cq_laid_out(struct html_content *c);

/** The document is going. */
void html_cq_destroy(struct html_content *c);

#endif
