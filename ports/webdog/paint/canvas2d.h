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
 * The canvas element's 2D context (OSSys), on PlutoVG: a canvas keeps a
 * surface of its own (made when a script first asks for its context), which
 * the script's calls (canvas2d.c, through __ossys.canvas; the script side is
 * in ossys.js) draw into and the painter draws as the element's content
 * (PLOT_PAINT_CANVAS, paint/fb_paint.c).
 */

#ifndef NETSURF_CANVAS2D_H
#define NETSURF_CANVAS2D_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct dom_node;
struct redraw_context;

/**
 * Draws a canvas element's surface in its box (x, y, width and height in
 * device pixels); false only if drawing failed. A canvas that has no
 * context draws nothing.
 */
bool canvas2d_redraw(const struct redraw_context *ctx, struct dom_node *node,
		int x, int y, int width, int height);

/* --- text ---------------------------------------------------------------
 *
 * The canvas draws and measures text only through these three functions
 * (canvas_text.c), so that they alone follow the front end's text code. */

enum canvas_family {
	CANVAS_FAMILY_SANS, CANVAS_FAMILY_SERIF, CANVAS_FAMILY_MONOSPACE,
	CANVAS_FAMILY_CURSIVE, CANVAS_FAMILY_FANTASY
};

struct canvas_font {
	float px;		/**< size, in pixels */
	int weight;		/**< 100 to 900 */
	bool italic;
	enum canvas_family family;
};

/** The advance of text (UTF-8), in pixels. */
float canvas_text_width(const struct canvas_font *font, const char *text,
		size_t length);

/** The font's ascent and descent (positive), in pixels. */
void canvas_text_metrics(const struct canvas_font *font, float *ascent,
		float *descent);

/**
 * Draws text's coverage (0 to 255, written over what is there, the largest
 * where glyphs meet) into mask (width by height, a byte a pixel), its first
 * glyph's origin at (x, baseline).
 */
void canvas_text_draw(const struct canvas_font *font, const char *text,
		size_t length, uint8_t *mask, int width, int height, float x,
		float baseline);

#endif
