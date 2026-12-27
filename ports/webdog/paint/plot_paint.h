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
 * Drawing that the other plotters cannot express (OSSys): the plotter
 * table's paint entry takes one of these operations.
 *
 * Groups: what is plotted between PLOT_PAINT_GROUP_BEGIN and its
 * PLOT_PAINT_GROUP_END is drawn into a picture of its own, with an alpha
 * channel, which is then filtered, masked, clipped to a shape and mixed with
 * what is under it at the group's opacity, through its matrix. A group whose
 * mask is set is followed, before its end, by PLOT_PAINT_MASK_BEGIN: what is
 * plotted from there to the next PLOT_PAINT_GROUP_END is the mask, whose
 * alpha the group's picture is multiplied by. Groups nest.
 *
 * Shapes: rounded rectangles (filled, or the ring between two, as a border),
 * shadows of rounded rectangles, and SVG documents.
 *
 * Coordinates are the target's (device pixels), as for every plotter; a
 * colour is a css_color (ARGB, the alpha not premultiplied).
 */

#ifndef NETSURF_PLOT_PAINT_H
#define NETSURF_PLOT_PAINT_H

#include <stdbool.h>
#include <stdint.h>

/** A rectangle with rounded corners: radii top-left, top-right,
 * bottom-right, bottom-left, each across (rx) and down (ry). */
struct plot_rrect {
	float x0, y0, x1, y1;
	float rx[4], ry[4];
};

enum plot_filter_kind {
	PLOT_FILTER_BLUR,	 /**< a: the standard deviation, pixels */
	PLOT_FILTER_BRIGHTNESS,	 /**< a: the factor */
	PLOT_FILTER_CONTRAST,
	PLOT_FILTER_GRAYSCALE,	 /**< a: 0..1 */
	PLOT_FILTER_SEPIA,
	PLOT_FILTER_INVERT,
	PLOT_FILTER_SATURATE,
	PLOT_FILTER_HUE_ROTATE,	 /**< a: degrees */
	PLOT_FILTER_OPACITY,
	PLOT_FILTER_DROP_SHADOW	 /**< a: deviation; dx, dy; colour */
};

struct plot_filter {
	enum plot_filter_kind kind;
	float a, dx, dy;
	uint32_t colour;
};

#define PLOT_PAINT_FILTERS 8

enum plot_paint_kind {
	PLOT_PAINT_GROUP_BEGIN,
	PLOT_PAINT_MASK_BEGIN,
	PLOT_PAINT_GROUP_END,
	PLOT_PAINT_RRECT,
	PLOT_PAINT_BORDER,
	PLOT_PAINT_SHADOW,
	PLOT_PAINT_SVG,
	PLOT_PAINT_CANVAS
};

struct plot_paint_group {
	/** The group's pixels (before the matrix), within the target. */
	int x0, y0, x1, y1;
	float opacity;
	/** From the group's coordinates to the target's, if transformed. */
	bool transformed;
	float m[6];
	unsigned int nfilters;
	struct plot_filter filters[PLOT_PAINT_FILTERS];
	/** A mask follows. */
	bool mask;
	/** Clipped to this shape (in the group's coordinates). */
	bool clipped;
	struct plot_rrect clip;
};

struct plot_paint_op {
	enum plot_paint_kind kind;
	union {
		struct plot_paint_group group;
		/** A filled rounded rectangle. */
		struct {
			struct plot_rrect r;
			uint32_t colour;
		} rrect;
		/** A border: the ring between outer and inner, each side in
		 * its colour (top, right, bottom, left), the corners split
		 * along the lines from the outer to the inner corners. */
		struct {
			struct plot_rrect outer, inner;
			uint32_t colour[4];
		} border;
		/** A box shadow of the rounded rectangle box (its border
		 * box): moved by dx, dy, grown by spread, blurred (the
		 * standard deviation, pixels); drawn only outside box, or for
		 * an inset one only inside it (box being then its padding
		 * box). */
		struct {
			struct plot_rrect box;
			float dx, dy, blur, spread;
			uint32_t colour;
			bool inset;
		} shadow;
		/** An SVG document (paint_svg.h) drawn through a matrix from its
		 * own coordinates. */
		struct {
			void *document;
			float m[6];
		} svg;
		/** A canvas element's picture (a PlutoVG surface), through a
		 * matrix from its own pixels. opaque: every pixel's alpha is
		 * 255 (a video's picture), so that where the matrix only
		 * moves it by whole pixels it can be copied as it is. */
		struct {
			void *surface;
			float m[6];
			bool opaque;
		} canvas;
	} u;
};

#endif
