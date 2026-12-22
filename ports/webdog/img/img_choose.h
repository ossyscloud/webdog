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
 * Which picture an img element shows (OSSys; img_choose.c): its src, or a
 * candidate of its srcset, or of the srcset of the first source before it
 * in a picture that suits, as browsers choose.
 */

#ifndef NETSURF_IMG_CHOOSE_H
#define NETSURF_IMG_CHOOSE_H

#include <stdbool.h>

struct dom_node;
struct html_content;
struct nsurl;
struct lwc_string_s;

/**
 * The address of the picture an img element shows now, joined to the page's
 * base; NULL if it has none. *density is that of the candidate chosen (a
 * picture of width 800 chosen for a slot 400 wide, or given as "2x", has
 * density 2: its intrinsic size is its own divided by it), 1 for a src.
 * *responsive says whether srcset or a picture took part.
 */
struct nsurl *ossys_img_url(struct html_content *c, struct dom_node *img,
		float *density, bool *responsive);

/**
 * As ossys_img_url, and the size the width and height attributes give (of
 * the source chosen if it has both, else the img's): *hw and *hh, both 0
 * when there is no pair of them (a percentage is none). A browser maps them
 * to aspect-ratio: auto hw / hh.
 */
struct nsurl *ossys_img_url_ratio(struct html_content *c, struct dom_node *img,
		float *density, bool *responsive, int *hw, int *hh);

/**
 * Whether a background-image's text is an image-set()'s (libcss's
 * background_image.c: "image-set(<density> <type> <url>\n...)").
 */
bool ossys_image_set_is(struct lwc_string_s *set);

/**
 * The candidate of an image-set() a browser would show now: of those of a
 * type WebDog decodes (or of no type), the one of the smallest density
 * enough for the window's scale, failing that the largest; NULL if there
 * is none. *density is its density.
 */
struct nsurl *ossys_image_set_url(struct html_content *c,
		struct lwc_string_s *set, float *density);

/**
 * A source element's attribute changed: if it is in a picture, the part of
 * the box tree with the picture's img is to be built again, and true.
 */
bool ossys_img_source_changed(struct html_content *c, struct dom_node *node);

#endif
