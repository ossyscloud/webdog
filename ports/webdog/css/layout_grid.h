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
 * (OSSys) CSS Grid layout.
 */

#ifndef NETSURF_HTML_LAYOUT_GRID_H
#define NETSURF_HTML_LAYOUT_GRID_H

struct box;
struct html_content;

/**
 * Lay out a grid container (layout_flex() hands it here).
 *
 * \param box              the container, its width already found
 * \param available_width  width of its containing block
 * \param content          the document
 * \return true on success, false on memory exhaustion
 */
bool layout_grid(struct box *box, int available_width,
		struct html_content *content);

/**
 * A grid container's minimum and maximum content widths (its columns'),
 * its items' own already found.
 */
void layout_grid_minmax(struct box *box, struct html_content *content,
		int *min_width, int *max_width);

#endif
