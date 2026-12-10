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
 * Web fonts (OSSys): the fonts a document's @font-face rules name, fetched
 * when text in their family is first laid out, and given to the front end
 * as files it opens with FreeType (TrueType, OpenType, WOFF and WOFF2).
 */

#ifndef NETSURF_HTML_WEBFONT_H
#define NETSURF_HTML_WEBFONT_H

#include <stdbool.h>
#include <libcss/libcss.h>

struct html_content;
struct plot_font_style;

/** A document can have web fonts from now (its styles are selected). */
void html_webfont_document(struct html_content *html);

/** A document is going: what it waits for is no longer its concern. */
void html_webfont_forget(struct html_content *html);

/**
 * Where a text style's families name one of the document's web fonts that
 * has come, makes its families a mark of that font (an empty list, which
 * html_webfont_file knows), or, while one is coming in the block period of
 * font-display, a mark that the text is not to be drawn (html_webfont_hidden).
 * The document is the one whose length context this is; nothing is done for
 * any other.
 */
void html_webfont_style(const css_unit_ctx *unit_len_ctx,
		struct plot_font_style *fstyle);

/** For the front end: the file of the web font a style's families mark,
 * or NULL. */
const char *html_webfont_file(const void *families);

/** For the front end: whether a style's text is not to be drawn yet. */
bool html_webfont_hidden(const void *families);

#endif
