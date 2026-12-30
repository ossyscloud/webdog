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
 * Inline SVG styled from CSS (OSSys).
 *
 * An svg element in an HTML document is drawn as a picture of its own: its
 * subtree is written out as an SVG document, given as a data: URL, and the
 * element is a replaced box (box_special.c); what is inside it is not made
 * into boxes. Its elements take part in selection all the same: each is
 * selected, under the svg element's style, as the document's other elements
 * are (style sheets, style attributes, classes, the svg element's states and
 * its ancestors'), with SVG's presentation attributes as presentational hints
 * (css/hints.c), which any author rule outranks. What libcss computed of SVG's
 * painting properties for each element is written into the element's style
 * attribute in the document drawn: color, fill, stroke, fill-opacity,
 * stroke-opacity, stroke-width, fill-rule and visibility (as inherit where
 * they are the parent's, so that what a use element shows inherits from it),
 * opacity where it is not 1, and display where it is none. currentcolor is
 * the element's own colour.
 *
 * When what the picture comes from may have changed (a style given in place
 * to the svg element or above it, html/restyle.c; anything changed inside
 * it), the document is written out again; if it came out otherwise the box's
 * picture is replaced by the new one when that is ready, the old one shown
 * until then (html_object_replace).
 */

#ifndef NETSURF_HTML_SVGSTYLE_H
#define NETSURF_HTML_SVGSTYLE_H

#include <stdbool.h>
#include <stddef.h>
#include <libcss/libcss.h>

struct box;
struct dom_node;
struct html_content;
struct nsurl;

/** Whether any inline SVG has been drawn (until then nothing need ask of
 * one). */
extern bool html_svg_seen;

/** Whether an element is an svg element of SVG's namespace. */
bool html_svg_is_svg(struct dom_node *n);

/** Whether an element is of SVG's namespace. */
bool html_svg_namespace(struct dom_node *n);

/**
 * The inline SVG an element is in, or is: the outermost svg element above
 * it (or it) whose box is the picture of it; referenced, or NULL.
 */
struct dom_node *html_svg_root_of(struct html_content *c, struct dom_node *n);

/**
 * The data: URL of an svg element's picture, its elements styled, under its
 * own style (that of its box); was, referenced, if it is that; NULL if it
 * cannot be written. As the box tree is built again, the picture it had
 * (was) is given without being written again if nothing it is made from has
 * changed since it was made: the element keeps, as user data, a digest of
 * its subtree (names, attributes, text), its box's styles and the number
 * html/keep.c had given then; the picture is kept if the subtree's digest
 * and the box's style are the same and keep.c says what is under the element
 * keeps its styles (nothing at it, above it or inside it changed since).
 * With WEBDOG_STYLE=check it is written all the same and compared.
 */
struct nsurl *html_svg_url(struct html_content *c, struct dom_node *svg,
		struct box *box, struct nsurl *was);

/**
 * An inline SVG's picture made again from its elements and their styles
 * (its box's style may be new); replaced if it came out otherwise.
 */
void html_svg_restyle(struct html_content *c, struct box *box);

/**
 * The styles of an element inside an inline SVG, as its picture was given
 * them, for scripts (getComputedStyle); the caller destroys them. NULL if it
 * is in none.
 */
css_select_results *html_svg_style(struct html_content *c, struct dom_node *n);

/**
 * The styles of an element that has no box (display: none, or in one, or the
 * box tree is being built again), selected for a script that asks
 * (getComputedStyle); the caller destroys them. NULL if it is not in the
 * document, or nothing is styled yet.
 */
css_select_results *html_style_without_box(struct html_content *c,
		struct dom_node *n);

/**
 * SVG's paint as a presentation attribute gives it (fill, stroke): none, a
 * colour, currentColor, url() with or without a fallback; *type a
 * CSS_PAINT_*, *url referenced (a fragment as written, any other address
 * joined to base). False if it is none of these (or inherit).
 */
bool html_svg_parse_paint(const char *s, struct nsurl *base, uint8_t *type,
		css_color *colour, lwc_string **url);

/** A CSS colour as a presentation attribute gives it; false if it is not. */
bool html_svg_parse_colour(const char *s, css_color *colour);

#endif
