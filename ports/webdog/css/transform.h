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
 * CSS transform (OSSys): the 2D transforms a box's style gives it, as an
 * affine matrix, for drawing and for finding what is under the pointer.
 *
 * A matrix m maps (x, y) to (m[0] x + m[2] y + m[4], m[1] x + m[3] y + m[5]),
 * in the box's own coordinates: page pixels (not scaled), from the top left
 * of its padding box (where box->x and box->y put it), about its
 * transform-origin (of the border box; the centre unless given).
 */

#ifndef NETSURF_HTML_TRANSFORM_H
#define NETSURF_HTML_TRANSFORM_H

#include <stdbool.h>
#include <libcss/libcss.h>

struct box;

/** A box's transform; false if it has none (or none that changes it). */
bool html_box_transform(const css_unit_ctx *unit_len_ctx,
		const struct box *box, float m[6]);

/** A box's transform-origin, in its own coordinates. */
void html_box_transform_origin(const css_unit_ctx *unit_len_ctx,
		const struct box *box, float *ox, float *oy);

/** The inverse of a matrix; false if it has none (it flattens). */
bool html_transform_invert(const float m[6], float inv[6]);

/** A point mapped by a matrix. */
static inline void html_transform_point(const float m[6], float x, float y,
		float *ox, float *oy)
{
	*ox = m[0] * x + m[2] * y + m[4];
	*oy = m[1] * x + m[3] * y + m[5];
}

#endif
