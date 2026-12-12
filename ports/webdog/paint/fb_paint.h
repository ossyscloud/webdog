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
 * The framebuffer front end's drawing layer (OSSys): the paint plotter's
 * operations (netsurf/plot_paint.h), on PlutoVG, and while a group is being
 * drawn every other plotter, into the group's picture.
 *
 * Outside groups the other plotters draw as they always have (libnsfb's
 * own, fast for rectangles, pictures and text); only the shapes they cannot
 * draw come here. Inside a group the picture has an alpha channel, which
 * libnsfb's plotters do not keep, so they are all drawn here.
 */

#ifndef NETSURF_FB_PAINT_H
#define NETSURF_FB_PAINT_H

#include <stdbool.h>
#include <stdint.h>
#include <libnsfb.h>

#include "netsurf/types.h"
#include "netsurf/plot_style.h"

struct plot_paint_op;

/** Whether a group is being drawn (the plotters then draw here). */
bool fbz_active(void);

/** The framebuffer fb (and its clip) to draw on when no group is. */
void fbz_use(nsfb_t *fb);

/** The paint plotter: one operation, onto the framebuffer fb or the group. */
nserror fbz_paint(nsfb_t *fb, const struct plot_paint_op *op);

/* The plotters, inside a group (colours as NetSurf gives them). */
void fbz_clip(const nsfb_bbox_t *clip);
void fbz_fill(const nsfb_bbox_t *r, colour c);
void fbz_rectangle(const nsfb_bbox_t *r, int width, colour c, int pattern);
void fbz_line(const nsfb_bbox_t *line, int width, colour c, int pattern);
void fbz_polygon(const int *p, unsigned int n, colour c);
void fbz_disc(int x, int y, int radius, const plot_style_t *style);
void fbz_arc(int x, int y, int radius, int angle1, int angle2, colour c);
void fbz_bitmap(nsfb_t *bm, const nsfb_bbox_t *loc, bool repeat_x, bool repeat_y);
void fbz_glyph(const nsfb_bbox_t *loc, const uint8_t *pixels, int pitch,
		bool mono, colour c);
void fbz_glyph_bgra(const nsfb_bbox_t *loc, const uint8_t *pixels, int pitch);

/** A path (an SVG's, or any), onto the framebuffer or the group. */
void fbz_path(nsfb_t *fb, const plot_style_t *style, const float *p,
		unsigned int n, const float transform[6]);

#endif
