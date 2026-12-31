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
 * The painting order (OSSys): stacking contexts, the top layer and
 * ::backdrop, and what is under a point in the same order.
 *
 * A stacking context is made by the root, a positioned box with a z-index,
 * position: fixed or sticky, opacity below 1, a transform, a filter, a
 * mask, a clip-path, isolation: isolate, a will-change naming a property
 * that would make one (html_layer_will_change), a flex or grid item with a
 * z-index, and an element of the top layer. Its members are the positioned boxes and the boxes making
 * contexts of their own under it, at any depth, but not under a context
 * of their own (a positioned box with z-index auto paints what is in flow
 * in it, its own members being its context's): they are painted in
 * z-index order, ties in the tree's, those below zero after the context's
 * background and those from zero after what is in flow in it. Each is
 * clipped by the boxes clipping their overflow on its containing block's
 * chain only, so an absolutely positioned box escapes an overflow: hidden
 * box that is not positioned.
 *
 * What each box is, and each context's members, are found once for each
 * generation of the document (html_content's layer_gen: a layout, a part
 * built again, a change of the top layer) and kept in the box, the
 * members found when the context is first painted; a box that is no
 * member is painted where it is in the tree, as before, at the cost of a
 * comparison.
 *
 * The top layer (modal dialogs and open popovers, in the order they came
 * into it) is painted after the page, each laid out against the viewport
 * and moved with its scroll, unclipped, a modal dialog over its
 * ::backdrop (its author's ::backdrop rules, the user agent's
 * rgba(0, 0, 0, 0.1)). While a modal dialog is open, what is outside it
 * is under its backdrop: nothing there is found under the pointer.
 */

#ifndef NETSURF_HTML_LAYER_H
#define NETSURF_HTML_LAYER_H

#include <stdbool.h>

#include <libcss/libcss.h>

#include "netsurf/types.h"

struct box;
struct rect;
struct redraw_context;
struct html_content;

/** (redraw.c's) */
bool html_redraw_box(const struct html_content *html, struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		const float scale, colour current_background_color,
		const struct redraw_context *ctx);

/**
 * The document was laid out (layout_document, with the viewport's size):
 * the painting order is to be found again, and the top layer is laid out
 * against the viewport.
 */
void html_layer_laid_out(struct html_content *html, int width, int height);

/** The painting order changed otherwise (a part built again, the top layer). */
void html_layer_changed(struct html_content *html);

/**
 * Whether two styles of a box put it in the same place in the painting
 * order (else what has it is to be built and laid out again).
 */
bool html_layer_same(const css_computed_style *a, const css_computed_style *b);

/**
 * What a style's will-change asks for, as a browser takes it: what a
 * value other than the initial of a property it names would make of the
 * box. HTML_WILL_CONTEXT: a stacking context (opacity, transform and its
 * parts, perspective, filter, backdrop-filter, clip-path, mask, isolation,
 * mix-blend-mode, position, contain); HTML_WILL_CONTEXT_Z: one if the box
 * is positioned or a flex item (z-index); HTML_WILL_HOLD: the containing
 * block of the absolutely positioned and fixed boxes in it (transform and
 * its parts, perspective, filter, backdrop-filter, contain);
 * HTML_WILL_HOLD_ABSOLUTE: of the absolutely positioned ones (position).
 */
#define HTML_WILL_CONTEXT 1
#define HTML_WILL_CONTEXT_Z 2
#define HTML_WILL_HOLD 4
#define HTML_WILL_HOLD_ABSOLUTE 8
unsigned html_layer_will_change(const css_computed_style *s);

/**
 * Paints what a box holds (redraw.c's html_redraw_box_children): its
 * members first and last if it makes a stacking context, and what is in
 * flow in it, but not the members of a context.
 */
bool html_layer_children(const struct html_content *html, struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		float scale, colour current_background_color,
		const struct redraw_context *ctx);

/**
 * Paints the top layer over the page (html_redraw: x and y as it draws
 * the root at).
 */
bool html_layer_top(const struct html_content *html, int x, int y,
		const struct rect *clip, float scale,
		colour current_background_color,
		const struct redraw_context *ctx);

/**
 * As box_at_point, in the order things are painted: the boxes down to the
 * topmost one painted at the point, one by one, from the root (box_x and
 * box_y as box_at_point gives them). Called with the root it finds them;
 * with the box it gave last, the next.
 */
struct box *html_layer_box_at(const struct html_content *html,
		struct box *box, int x, int y, int *box_x, int *box_y);

/**
 * The node of the element drawn at a point (from the root's coordinates, as
 * html_layer_box_at), or NULL where only the page itself is. Of text, and of
 * what else a line holds with no node of its own, it is the innermost inline
 * element it is in: that element's box is not over it, but before it in its
 * line. Every question of what is under the pointer is to ask this.
 *
 * \param frame  if not NULL, set to the box of a frame there, or NULL
 * \return the node, not a new reference
 */
struct dom_node *html_layer_node_at(const struct html_content *html,
		int x, int y, struct box **frame);

/** (layout.c) Lays a box of the top layer out against the viewport. */
bool layout_top_layer(struct html_content *content, struct box *box,
		int width, int height);

#endif
