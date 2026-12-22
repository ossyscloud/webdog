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
 * Building again only the part of the box tree a DOM change touches (OSSys).
 *
 * When a script changes the DOM after the page was laid out, the box tree
 * used to be built again whole (html_dom_changed). Now each change is noted
 * where it happened (html_dom_changed_at): an element's attribute, or an
 * element's children or their text. When the tree is brought up to date,
 * each change is followed to the nearest element whose boxes can be built
 * again on their own (a block, flex or grid container, an inline block:
 * not the root, a table's part or an inline), the boxes of that element and
 * what is under it are built anew beside the old ones and put in their
 * place, and the page is laid out again and redrawn. A change inside
 * something that is not shown (display: none, the head) changes nothing.
 *
 * Whatever cannot be told apart from the rest of the page is still done by
 * building the whole tree again: a change to the style sheets, a style
 * sheet with :has() (an element's style may depend on what follows and is
 * under it), the root element, frames, iframes, objects and form controls
 * in the part, shadow trees, a selection or a drag in progress, a part that
 * is most of the page, and a part whose element's boxes come out of another
 * kind than they were.
 *
 * Selectors with a sibling combinator ("+", "~") make the style of an
 * element's following siblings depend on it: when the classes, id or
 * attributes such a selector tests before its combinator change, the
 * element's parent is built again (libcss's
 * css_stylesheet_sibling_dependencies says what they test).
 */

#ifndef NETSURF_HTML_RESTYLE_H
#define NETSURF_HTML_RESTYLE_H

#include <stdbool.h>
#include <stdint.h>

struct html_content;
struct dom_node;
struct dom_event;

/**
 * Notes a change at an element (see html_dom_changed_at). False if it can
 * only be shown by building the whole tree again.
 */
bool html_restyle_note(struct html_content *c, struct dom_node *node,
		struct dom_event *evt);

/**
 * An element was put in the document, or is about to be taken out: if it,
 * or an element under it, has something :has()'s selectors test, the whole
 * tree is to be built again (what :has() matches may change).
 */
void html_restyle_subtree(struct html_content *c, struct dom_node *top);

/** Something changed that only building the whole tree again shows. */
void html_restyle_whole(struct html_content *c);

/** Whether anything was noted, to be built again. */
bool html_restyle_waiting(struct html_content *c);

/** Whether what was noted can only be shown by building the whole tree. */
bool html_restyle_is_whole(struct html_content *c);

/**
 * Brings the box tree up to date with the changes noted, part by part, and
 * lays the page out again. True if that was done (or nothing needed doing);
 * false if the whole tree is to be built again (nothing was changed, and
 * what was noted is forgotten).
 */
bool html_restyle_parts(struct html_content *c);

/** Forgets what was noted (the whole tree is being built again). */
void html_restyle_forget(struct html_content *c);

/** The document's style sheets changed (a new selection context). */
void html_restyle_sheets_changed(struct html_content *c);

/** (OSSys) The flags of the document's sheets' dependencies
 * (CSS_SIBLING_DEP_*); false if they are not known. */
bool html_restyle_deps(struct html_content *c, uint32_t *flags);

/** (OSSys) Whether an attribute change (DOMAttrModified) may change the
 * styles of the element's following siblings (true if not known). */
bool html_restyle_attr_siblings(struct html_content *c, struct dom_event *evt);

/** (OSSys) Whether an attribute change (DOMAttrModified) can change the
 * selection of no element under it: a class, id, style, data- or aria-
 * attribute that no compound before a descendant or child combinator tests
 * (css_stylesheet_descendant_dependencies). What is under it is then styled
 * again only where its own style changes what they inherit (html/keep.c);
 * false if not known. */
bool html_restyle_attr_own(struct html_content *c, struct dom_event *evt);

/**
 * (OSSys) An element's own style may have changed, and nothing else (the
 * size of a query container whose units it used: html/cq.c): it is styled
 * again soon, and what is under it only where what they inherit changed;
 * its new styles are given to its boxes in place, and the page laid out
 * again, where its boxes stay as they are, else its part is built again.
 */
void html_restyle_element(struct html_content *c, struct dom_node *node);

/**
 * (OSSys) Whether the children of an element whose style was a and is now b
 * would have the same styles as before (whatever their own selection): what
 * they inherit from it (its inherited properties, custom properties among
 * them) is the same, it is the same query container, and no element of the
 * page has taken a property that is not inherited from its parent
 * (css_select_ctx_inherits_explicitly).
 */
bool html_restyle_kids_same(struct html_content *c,
		const struct css_computed_style *a,
		const struct css_computed_style *b);

/** What the last part took (ms), for pacing. */
unsigned html_restyle_took(struct html_content *c);

/**
 * OSSys: an element's state changed (html/webstate.c) and some rule tests
 * it: its style, and its descendants' (and with siblings its following
 * siblings'), are selected again soon. Where only what is drawn changed,
 * the new styles are given to the boxes in place and only they are drawn
 * again; otherwise its part of the tree is built again. With has (a
 * :has() tests the state) the whole tree is.
 */
void html_restyle_state(struct html_content *c, struct dom_node *node,
		bool siblings, bool has);

/**
 * OSSys: how many parts were built again, how many restyled in place, how
 * many wholes a change of state asked for, and how many elements had their
 * styles composed again in place (not selected), since the document was
 * made (for the tests).
 */
void html_restyle_counts(struct html_content *c, unsigned *rebuilt,
		unsigned *painted, unsigned *whole, unsigned *composed);

/** The document is going. */
void html_restyle_destroy(struct html_content *c);

#endif
