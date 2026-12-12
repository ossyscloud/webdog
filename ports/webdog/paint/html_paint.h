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
 * A box's painting through the drawing layer (OSSys): opacity, transform,
 * filter, mask-image and clip-path as groups; border-radius, box-shadow and
 * object-position. See netsurf/plot_paint.h for the plotter's side.
 */

#ifndef NETSURF_HTML_PAINT_H
#define NETSURF_HTML_PAINT_H

#include <stdbool.h>

#include <libwapcaplet/libwapcaplet.h>

#include "netsurf/types.h"
#include "netsurf/plot_style.h"

struct box;
struct rect;
struct redraw_context;
struct html_content;
struct plot_rrect;

/** (redraw.c) */
bool html_redraw_box(const struct html_content *html, struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		const float scale, colour current_background_color,
		const struct redraw_context *ctx);

/**
 * Draws a box as a group, if it needs one (opacity, a transform that is
 * not a translation or an even scale, a filter, a mask, a clipping path),
 * or not at all (opacity 0): then *done is set. Otherwise the box is the
 * caller's to draw.
 */
bool html_paint_box(const struct html_content *html, struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		float scale, colour current_background_color,
		const struct redraw_context *ctx, bool *done);

/**
 * A box's rounded border box (x, y its padding box's top left in device
 * pixels); false if no corner is rounded.
 */
bool html_paint_radii(const struct html_content *html, const struct box *box,
		int x, int y, float scale, struct plot_rrect *border_box);

/** A rounded rectangle shrunk by the widths given (top, right, bottom, left). */
void html_paint_rrect_inset(struct plot_rrect *r, float top, float right,
		float bottom, float left);

/**
 * The box's shadows, outer (before its background) or inset (after it), if
 * it has any; border_box its border box (rounded or not).
 */
bool html_paint_shadows(const struct html_content *html, const struct box *box,
		const struct plot_rrect *border_box, const struct rect *clip,
		float scale, bool inset, const struct redraw_context *ctx);

/** A rounded box's border (border_box as html_paint_radii gives it). */
bool html_paint_border(const struct html_content *html, const struct box *box,
		const struct plot_rrect *border_box, float scale,
		const struct redraw_context *ctx);

/** The box's text-shadow, under its text (x, y as text_redraw has them). */
bool html_paint_text_shadow(const struct html_content *html,
		const struct box *box, const plot_font_style_t *fstyle,
		int x, int y, const struct rect *clip, float scale,
		const struct redraw_context *ctx);

/** Fetches the box's mask-image's picture, if it has one (a URL). */
bool html_paint_fetch_mask(struct html_content *html, struct box *box);

/** The box's mask-image if it is a gradient, or NULL. */
lwc_string *html_paint_mask_gradient(const struct box *box);

/**
 * Begins a group clipped to a rounded rectangle, over bounds (device
 * pixels, within the clip); end it with html_paint_end.
 */
bool html_paint_clip_begin(const struct redraw_context *ctx,
		const struct plot_rrect *shape, const struct rect *bounds);
bool html_paint_end(const struct redraw_context *ctx);

/**
 * Where object-position puts a picture of w by h in a content box of
 * width by height (the offset from its top left); false if it is the
 * centre (the default).
 */
bool html_paint_object_position(const struct html_content *html,
		const struct box *box, int width, int height, int w, int h,
		float scale, int *dx, int *dy);

#endif
