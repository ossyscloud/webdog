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
 * SVG documents (OSSys): LunaSVG's, for C (paint/paint_svg.cpp).
 */

#ifndef NETSURF_PAINT_SVG_H
#define NETSURF_PAINT_SVG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A document from its text; NULL if it is not SVG. */
void *paint_svg_load(const char *data, size_t length);
void paint_svg_free(void *document);
/** Its own size, in pixels. */
void paint_svg_size(void *document, float *width, float *height);
/** Whether its preserveAspectRatio is none (it may be stretched). */
bool paint_svg_stretch(void *document);
/** Where its own area goes through the matrix m. */
bool paint_svg_bounds(void *document, const float m[6], float *x0, float *y0,
		float *x1, float *y1);
/** Drawn through m onto pixels (premultiplied, blue, green, red, alpha). */
void paint_svg_render(void *document, uint8_t *pixels, int width, int height,
		int stride, const float m[6]);

#ifdef __cplusplus
}
#endif

#endif
