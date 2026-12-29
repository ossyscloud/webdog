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
 * Shadow trees (OSSys): what is shown of an element that has one, and how it is styled.
 *
 * A shadow root is an element of its own (made by the page's scripts with attachShadow, ossys.js),
 * never in the document, joined to its host by libdom user data on both. What is shown (the "flat
 * tree") is the host's shadow tree in place of its children, and in a slot of that tree the host's
 * children assigned to it (by their slot attribute; text in the slot without a name), or the slot's
 * own children when none are. Box construction walks the flat tree; style selection sees a shadow
 * root's children as its host's (so :host, rewritten, finds the host as an ancestor).
 *
 * A node in a shadow tree is styled by the user agent's style sheets and the shadow tree's own
 * style elements, not the document's; the host by the document's and the :host rules of its shadow
 * tree's (before the document's own, which win).
 */

#ifndef NETSURF_HTML_SHADOW_H
#define NETSURF_HTML_SHADOW_H

#include <stdbool.h>
#include <dom/dom.h>
#include <libcss/libcss.h>

struct html_content;

/* Whether any shadow root was ever made (nothing below costs anything until one is). */
extern bool shadow_trees_exist;
/* Counts the box trees built (box construction moves it on; what is worked out for one is kept for it). */
extern unsigned shadow_build;
/* The host of the shadow tree whose node shadow_select_ctx was last asked about, or NULL. */
extern dom_node *shadow_current_host;

/* Joins a host and its shadow root. */
void shadow_attach(dom_node *host, dom_node *root);
/* The shadow root of a host / the host of a shadow root, or NULL (no reference is taken). */
dom_node *shadow_root_of(dom_node *host);
dom_node *shadow_host_of(dom_node *root);

/* The flat tree, as libdom's calls are: each gives a new reference, or NULL. */
dom_node *shadow_flat_parent(dom_node *n);
dom_node *shadow_flat_first_child(dom_node *n);
dom_node *shadow_flat_next_sibling(dom_node *n);

/* The parent for style selection (a shadow root's children have the host), a new reference or NULL. */
dom_node *shadow_style_parent(dom_node *n);

/* The text of a shadow root's adopted style sheets (adoptedStyleSheets), after its style elements'. */
void shadow_set_adopted(dom_node *root, const char *text, size_t len);

/* Custom elements: an element is defined (CSS :defined) unless its name or is attribute makes it one
 * that may be custom, and it has not been upgraded (marked so by ossys.js, through ossys_native.c). */
void shadow_mark_defined(dom_node *n);
bool shadow_is_defined(dom_node *n);
/* A selector has asked for :defined of an element that was not: until then an element made custom is styled as it was. */
extern bool shadow_undefined_seen;

/* Whether a node is in the document (through hosts, from shadow trees). */
bool shadow_in_document(dom_node *n);
/* Whether a node is in a shadow tree. */
bool shadow_in_tree(dom_node *n);

/* The selection context for a node, or NULL for the document's: a node in a shadow tree, or a host
 * whose shadow tree has :host rules. A shadow tree's has, after its own rules, the rules from outside
 * it that style its parts (::part(), and exportparts one level up), as css/select.c can match them:
 * "A::part(x)" is "A[ossys-part-host] [part~="x"]", [ossys-part-host] being the host of the tree
 * whose node the context was last asked for (shadow_current_host). */
css_select_ctx *shadow_select_ctx(struct html_content *c, dom_node *n);
/* Forgets what was kept for a document (it is being destroyed). */
void shadow_forget(struct html_content *c);

#endif
