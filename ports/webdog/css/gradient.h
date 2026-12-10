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
 * CSS gradients as backgrounds (OSSys).
 *
 * libcss keeps a gradient where a background image's URL would be, as text
 * of its own form (libcss's src/parse/properties/gradient.c), its colours
 * resolved. It is never fetched; it is drawn here, into the area the
 * background is positioned in, clipped to what is being redrawn.
 */

#ifndef NETSURF_HTML_GRADIENT_H
#define NETSURF_HTML_GRADIENT_H

#include <stdbool.h>
#include <libwapcaplet/libwapcaplet.h>
#include <libcss/libcss.h>

struct redraw_context;
struct rect;

/** Whether a background image's string is a gradient. */
bool html_gradient_is(lwc_string *image);

/**
 * Draws a gradient.
 *
 * \param ctx       The redraw context.
 * \param image     The gradient (background-image's string).
 * \param style     The style it is the background of (currentColor, ems).
 * \param unit_ctx  Length conversion context.
 * \param area      The area it fills, in device pixels.
 * \param clip      What to draw of it.
 * \param scale     The redraw's scale.
 * \return false if the plotters failed.
 */
bool html_gradient_redraw(const struct redraw_context *ctx, lwc_string *image,
		const css_computed_style *style, const css_unit_ctx *unit_ctx,
		const struct rect *area, const struct rect *clip, float scale);

#endif
