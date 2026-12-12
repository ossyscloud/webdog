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
 * Images as scripts expect them (OSSys): an img element that is not in the
 * page (new Image(), one never inserted, one with no box because it is
 * hidden) loads through the content cache all the same, and load and error
 * reach every img element once for each time its source is loaded, whether
 * the page's own box machinery or the element's own record fetched it
 * (image_load.c; the script side is in ossys.js, __ossys.image).
 */

#ifndef NETSURF_IMAGE_LOAD_H
#define NETSURF_IMAGE_LOAD_H

#include <stdbool.h>

struct dom_node;
struct box;
struct html_content;
struct hlcache_handle;

/**
 * An object of a box in the page has arrived (ok) or failed: if the box is
 * an img element's, a load or error event is queued for it, unless it was
 * told already for this source (the element's own load got there first).
 * Nothing runs script here: the event comes once the caller has returned.
 */
void ossys_image_settled(struct html_content *c, struct box *box,
		struct hlcache_handle *object, bool ok);

/**
 * The content to draw for an img element: its own record's, if it has loaded
 * one, else the page's (the box's object); NULL if there is none.
 */
struct hlcache_handle *ossys_image_content(struct dom_node *node);

#endif
