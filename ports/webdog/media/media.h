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
 * The video and audio elements (OSSys): media fetched through NetSurf's
 * fetchers, decoded by FFmpeg's libraries (the LGPL build) on a thread of
 * the element's own, its pictures drawn in the element's box by the painter
 * and its sound written to /dev/dsp (the Audio module), the picture kept to
 * the sound's clock. The script side is in ossys.js ("media"), over
 * media_native (__ossys.media). Nothing here runs for a page without a video
 * or audio element. ADR 0120.
 */

#ifndef NETSURF_HTML_MEDIA_H
#define NETSURF_HTML_MEDIA_H

#include <stdbool.h>

struct dom_node;
struct box;
struct html_content;
struct redraw_context;

/**
 * A box is being made for a video or audio element: the element's record is
 * made (and its source loaded, unless preload="none"), and the box is made
 * a replaced box of the media's own size (300 by 150 until it is known), or
 * for an audio element with controls a bar of 300 by 40; an audio element
 * without controls has no box of its own.
 */
bool media_box(struct html_content *c, struct dom_node *n, struct box *box,
		bool video);

/** Draws the element's picture (or poster) and its controls in its content
 * box (device pixels); false only if drawing failed. */
bool media_redraw(const struct redraw_context *ctx, struct dom_node *node,
		int x, int y, int width, int height, float scale);

/** The user clicked the element at (x, y), in the document's coordinates:
 * true if its controls took the click. */
bool media_clicked(struct html_content *c, struct dom_node *node, int x, int y);

/** The document is closed or destroyed: its media stop and let go of it. */
void media_content_closed(struct html_content *c);

#endif
