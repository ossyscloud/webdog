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

/** A document's style sheets changed: its families are looked up in its
 * @font-face rules again when next named. */
void html_webfont_sheets_changed(struct html_content *html);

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

/* What scripts are told of a font (the document's FontFaceSet and FontFaces). */
enum {
	HTML_WEBFONT_NONE,	/* no face of the document's has the family */
	HTML_WEBFONT_UNLOADED,
	HTML_WEBFONT_LOADING,
	HTML_WEBFONT_LOADED,
	HTML_WEBFONT_FAILED
};

/** The state of the document's face nearest a family in a style; with start,
 * it is fetched if it has not been. */
int html_webfont_query(struct html_content *html, const char *family,
		int weight, bool italic, bool start);

/** How many of the document's faces are coming (-1: none can be had yet). */
int html_webfont_loading(struct html_content *html);

/** A face a script made (a FontFace), from its sources' absolute URLs, with
 * a css_font_display: its number, or 0. It is used by text once it is in the
 * document's set (html_webfont_in_set). */
unsigned int html_webfont_add(struct html_content *html, const char *family,
		int weight_lo, int weight_hi, bool italic, int display,
		const char *const *urls, unsigned int nurls);

/** The state of a face a script made; with start, it is fetched. */
int html_webfont_face(struct html_content *html, unsigned int id, bool start);

/** A face a script made is put in the document's set, or taken out. */
void html_webfont_in_set(struct html_content *html, unsigned int id, bool in);

/** A face a script made is let go. */
void html_webfont_remove(struct html_content *html, unsigned int id);

#endif
