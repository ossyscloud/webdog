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
 * Keeping elements' styles when the box tree is built again (OSSys).
 *
 * When a script changes the page, the box tree is built again, whole or in
 * parts (html/restyle.c), and every element in what is built had its style
 * selected again. Now an element whose selection cannot have changed is
 * given the styles its old box had (the same computed styles, referenced).
 *
 * What a selection depends on, and what says it may have changed:
 *  - the element's own attributes (class, id, style, any other a selector or
 *    a presentational hint may read) and state (:hover, :focus...): its
 *    style and every style under it (descendant and child selectors, hints
 *    read from a table above) are selected again; and its following
 *    siblings' and theirs when a selector with "+" or "~" tests what
 *    changed (as html/restyle.c judges), by selecting its parent's again.
 *    A class, id, style, data- or aria- attribute that no compound before a
 *    descendant or child combinator tests (html_restyle_attr_own) changes
 *    its own style alone: what is under it is selected again only below an
 *    element whose style came out otherwise, and keeps its styles below
 *    one whose style came out the same (KEEP_KIDS_OWN);
 *  - its children, put in, taken out or their text changed: the element's
 *    own (:empty) and, where the style sheets have a structural
 *    pseudo-class or a sibling combinator anywhere, everything under it;
 *  - an element put into the tree (or moved): it and everything under it;
 *  - its parent's computed style: kept only where the parent's style came
 *    out the same object as before (inheritance, custom properties);
 *  - everything at once: the style sheets or the selection context, the
 *    media, the viewport and the units, the root's style, :has() where what
 *    it tests changed, a custom element defined, the document's base, and
 *    any change the document is told of without saying where.
 * Nothing is kept on a page with shadow trees, or in a tree built before the
 * page's first layout.
 *
 * Each change is noted against the element with a number from a counter;
 * each box notes the number its styles were selected at. An element keeps
 * its old box's styles only if no note on it, or (for what is under it) on
 * an ancestor, is newer, and its parent kept or made again the same style.
 *
 * WEBDOG_STYLE in the environment (read once): "nokeep" selects everything
 * again, as before, to compare; "check" selects again each element whose
 * styles were kept, compares, and logs each element that differs.
 */

#ifndef NETSURF_HTML_KEEP_H
#define NETSURF_HTML_KEEP_H

#include <stdbool.h>
#include <stdint.h>
#include <libcss/libcss.h>

struct html_content;
struct box;
struct dom_node;
struct dom_event;

/** An attribute of an element changed (DOMAttrModified). */
void html_keep_attr(struct html_content *c, struct dom_node *e,
		struct dom_event *evt);

/** An element's children, or their text, changed. */
void html_keep_children(struct html_content *c, struct dom_node *e);

/** A node was put into a tree (or moved). */
void html_keep_inserted(struct html_content *c, struct dom_node *n);

/** An element's state changed (html/webstate.c); siblings: its following
 * siblings' styles may change too. */
void html_keep_state(struct html_content *c, struct dom_node *e,
		bool siblings);

/** What an element's :has() answers may have changed (html/restyle.c): its
 * own style; with sub, the styles of what is under it too; with siblings,
 * its following siblings' and what is under them. */
void html_keep_has(struct html_content *c, struct dom_node *e, bool sub,
		bool siblings);

/** Nothing selected before now is to be kept. */
void html_keep_forget_at(struct html_content *c, const char *where,
		int line);
#define html_keep_forget(c) html_keep_forget_at((c), __FILE__, __LINE__)

/** While held, html_dom_changed forgets nothing (the caller knows nothing
 * styles depend on changed, or noted where it did). */
void html_keep_hold(struct html_content *c, bool hold);
bool html_keep_held(struct html_content *c);

/**
 * A box tree, or a part of one, is about to be built from the DOM again:
 * whether styles may be kept in it. If not, the caller lets go of what
 * libcss kept of the elements' selections, as before; if so, that is let go
 * element by element as each is selected again.
 */
bool html_keep_begin(struct html_content *c, bool whole);

/** The building begun is over (whole: and succeeded). */
void html_keep_end(struct html_content *c, bool whole, bool ok);

/** What is under an element may do (box->keep_kids): select theirs again
 * (or as the notes say), keep theirs, or select theirs again, what is under
 * them keeping theirs where theirs came out the same (the element's own
 * style changed, and they depend on it only through what they inherit). */
#define KEEP_KIDS_NONE	0
#define KEEP_KIDS_ALL	1
#define KEEP_KIDS_OWN	2

/** What an element's selection was, for its new box. */
struct keep_note {
	unsigned seq;		/**< the number it was selected at */
	uint8_t kids;		/**< what is under it may do: KEEP_KIDS_* */
	bool kept;		/**< its old box's styles were kept */
	bool own;		/**< not kept only because its own style may
				 * have changed (what is under it keeps theirs
				 * if its style comes out the same) */
	bool below;		/**< own, only because its parent's style
				 * changed (KEEP_KIDS_OWN) */
};

/**
 * An element's styles from its old box, old, if they can be kept (NULL if
 * not: they are to be selected); parent is the new box of the element its
 * style is composed with (NULL for the root), top whether the element is the
 * first built (its parent's box is not new). Fills in *note.
 */
css_select_results *html_keep_style(struct html_content *c,
		struct dom_node *n, const struct box *old,
		const struct box *parent, bool top, struct keep_note *note);

/** An element's styles were selected anew (old: its old box, or NULL). */
void html_keep_selected(struct html_content *c, struct dom_node *n,
		const struct box *old, const css_select_results *styles,
		bool root, struct keep_note *note);

/** Whether styles are being kept in what is being built (then each element
 * selected anew is first let go of by libcss). */
bool html_keep_on(struct html_content *c);

/** With WEBDOG_STYLE=check: compares styles kept with ones selected anew,
 * logging a difference. */
bool html_keep_checking(void);
void html_keep_compare(struct html_content *c, struct dom_node *n,
		const css_select_results *kept, const css_select_results *fresh);

/** An element's styles were selected again in place (html/restyle.c), counted
 * as selected. */
void html_keep_selected_in_place(struct html_content *c);

/** How many elements' styles were kept, and selected, since the page began
 * (for the tests). */
void html_keep_counts(struct html_content *c, unsigned *kept,
		unsigned *selected);

/** The number last given to a change (or a selection). */
unsigned html_keep_now(struct html_content *c);

/** Whether nothing noted at n or anything under it is newer than seq, and
 * nothing selected at seq has been forgotten since (for what is made from
 * styles outside the box tree: an inline SVG's picture, html/svgstyle.c). */
bool html_keep_unchanged(struct html_content *c, struct dom_node *n,
		unsigned seq);

/** An inline SVG's picture was kept; how many were since the page began
 * (for the tests). */
void html_keep_svg_kept(struct html_content *c);
unsigned html_keep_svg_count(struct html_content *c);

/** With WEBDOG_STYLE=check: an inline SVG's picture kept differs from the
 * one written anew (logged). */
void html_keep_compare_svg(struct html_content *c, struct dom_node *svg);

/** The document is going. */
void html_keep_destroy(struct html_content *c);

#endif
