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
 * CSS transitions and animations (OSSys).
 *
 * When a box tree is built (the first, or again after the DOM changed), the
 * elements' styles are looked at: a property whose value changed where
 * transition-property and -duration say so starts a transition from the old
 * value to the new, and an animation-name that names a @keyframes rule
 * starts an animation. While any runs, NetSurf's scheduler calls a tick
 * about sixty times a second (never when nothing runs): each animated
 * element's boxes are given a computed style of their own with the values of
 * the moment, and what that changes is redrawn: the element's area before
 * and after, for colours, opacity, transform and visibility, or the page laid
 * out again for lengths. Events: transitionrun, transitionstart,
 * transitionend, transitioncancel, animationstart, animationiteration,
 * animationend and animationcancel.
 */

#ifndef NETSURF_HTML_ANIM_H
#define NETSURF_HTML_ANIM_H

struct html_content;
struct box;
struct dom_node;
struct css_computed_style;

/**
 * A box tree was built: transitions and animations start, change and stop
 * as the elements' styles now say, and the values of the moment are put
 * into the new tree (before it is laid out).
 *
 * \param c    the document
 * \param old  the tree it replaces (still there), or NULL for the first
 */
void html_anim_restyled(struct html_content *c, struct box *old);

/**
 * OSSys: one element's boxes were built again (html/restyle.c): as
 * html_anim_restyled, for the elements under it alone.
 *
 * \param c    the document
 * \param old  the element's old boxes (out of the tree, not yet freed)
 * \param now  its new boxes, in the tree
 */
void html_anim_restyled_part(struct html_content *c, struct box *old,
		struct box *now);

/**
 * OSSys: whether an element has a record here (a transition or animation,
 * running or kept), or its style asks for one: its boxes' styles may not
 * be given anew in place (html/restyle.c, for a change of state).
 */
bool html_anim_involves(struct html_content *c, struct dom_node *n,
		const struct css_computed_style *style);

/**
 * (OSSys) Whether any boxes have a style of the animations' own, which they
 * change in place as they run (html/relayout.c keeps no layout then).
 */
bool html_anim_in_place(struct html_content *c);

/** The document is going: everything stops, nothing is told. */
void html_anim_destroy(struct html_content *c);

#endif
