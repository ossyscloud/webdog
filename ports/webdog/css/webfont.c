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
 * Web fonts (OSSys): see webfont.h.
 *
 * A document's families are looked up in its @font-face rules (libcss's
 * css_select_font_faces) the first time text names them, and the face
 * nearest the text's style chosen (style, then weight, then a face for
 * Latin text over one unicode-range keeps for another script). Its first
 * source of a format FreeType reads is fetched through the low-level cache
 * (so a font several pages use is fetched once) and kept as a file in
 * /tmp, which the front end opens; a source that fails gives way to the
 * next. Files are kept by URL for the session (and taken away at exit).
 *
 * font-display: while a font is coming its text is laid out in the
 * fallback font and, in the block period (3 s for auto and block, 0.1 s
 * for fallback and optional, none for swap), not drawn. When it comes, the
 * document is laid out again with it, unless its swap period is over (3 s
 * for fallback, 0.1 s for optional), in which case the fallback stays.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include "utils/errors.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "netsurf/misc.h"
#include "netsurf/plot_style.h"
#include "desktop/gui_internal.h"
#include "content/llcache.h"
#include "content/content_protected.h"

#include "html/private.h"
#include "html/webfont.h"

#define BLOCK_LONG_MS 3000
#define BLOCK_SHORT_MS 100
#define MOST_FILES 512
#define MOST_BYTES (64 * 1024 * 1024)

/** A font file, by URL: fetched once for every document that wants it. */
struct wf_file {
	struct wf_file *next;
	nsurl *url;
	enum { WF_LOADING, WF_READY, WF_FAILED } state;
	llcache_handle *llc;
	char *path;
	/* what a style's families are made to be when it is drawn in this
	 * font: an empty list, known to the front end by where it is */
	lwc_string *mark[1];
};

/** A face of a document's @font-face rules. */
struct wf_face {
	struct wf_face *next;
	lwc_string *family;
	int weight_lo, weight_hi;
	bool italic;
	bool latin;
	css_font_display display;
	nsurl *srcs[4];
	unsigned int nsrcs, src;	/* its sources; the one tried */
	struct wf_file *file;
	bool started, given_up;
	uint64_t start;		/* when it was first wanted (ms) */
	bool block_over;	/* text in it is drawn (in the fallback) */
	bool swap_over;		/* it is not taken if it comes now */
	bool taken;		/* it came in time: text is drawn in it */
	struct wf_doc *doc;
};

/** A family name the document's rules were asked about. */
struct wf_asked {
	struct wf_asked *next;
	lwc_string *family;
};

struct wf_doc {
	struct wf_doc *next;
	struct html_content *html;
	struct wf_face *faces;
	struct wf_asked *asked;
};

static struct wf_doc *docs;
/* (a style's families while its text is not to be drawn) */
static lwc_string *hidden_mark[1];
static struct wf_file *files;
static unsigned int file_count;
static size_t file_bytes;
static unsigned int generation = 1;

/* (the last style looked up, by its families' names, and what it came to) */
static struct {
	const css_unit_ctx *ctx;
	lwc_string *names[8];
	int weight;
	plot_font_flags_t flags;
	unsigned int generation;
	lwc_string * const *result;
} last;

static uint64_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t) t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void changed(void)
{
	if (++generation == 0)
		generation = 1;
}

static void files_remove(void)
{
	for (struct wf_file *f = files; f != NULL; f = f->next)
		if (f->path != NULL)
			unlink(f->path);
}

/* (no document is left: the files go; the low-level cache still has
 * what was fetched) */
static void files_free(void)
{
	while (files != NULL) {
		struct wf_file *f = files;
		files = f->next;
		if (f->llc != NULL) {
			llcache_handle_abort(f->llc);
			llcache_handle_release(f->llc);
		}
		if (f->path != NULL) {
			unlink(f->path);
			free(f->path);
		}
		nsurl_unref(f->url);
		free(f);
	}
	file_count = 0;
	file_bytes = 0;
}

/* A font file came (or failed): the faces waiting for it go on. */
static void face_try(struct wf_face *face);

static void file_settled(struct wf_file *f)
{
	changed();
	for (struct wf_doc *d = docs; d != NULL; d = d->next) {
		bool relayout = false;
		for (struct wf_face *face = d->faces; face != NULL; face = face->next) {
			if (face->file != f)
				continue;
			if (f->state == WF_FAILED) {
				face->file = NULL;
				face->src++;
				face_try(face);
			} else if (!face->swap_over) {
				face->taken = true;
				relayout = true;
			}
		}
		if (relayout)
			html_dom_changed(d->html);
	}
}

static nserror file_callback(llcache_handle *handle,
		const llcache_event *event, void *pw)
{
	struct wf_file *f = pw;
	const uint8_t *data;
	size_t size = 0;
	char path[64];
	FILE *out;
	static unsigned int counter;

	switch (event->type) {
	case LLCACHE_EVENT_DONE:
		data = llcache_handle_get_source_data(handle, &size);
		f->state = WF_FAILED;
		/* (TrueType, OpenType, a collection of them, WOFF or WOFF2, by
		 * its first four bytes: what a server sent in its place is
		 * not one) */
		if (data != NULL && size >= 12 && file_bytes + size <= MOST_BYTES &&
				(memcmp(data, "\0\1\0\0", 4) == 0 ||
				memcmp(data, "OTTO", 4) == 0 ||
				memcmp(data, "true", 4) == 0 ||
				memcmp(data, "ttcf", 4) == 0 ||
				memcmp(data, "wOFF", 4) == 0 ||
				memcmp(data, "wOF2", 4) == 0)) {
			mkdir("/tmp/webdog-fonts", 0700);
			snprintf(path, sizeof path, "/tmp/webdog-fonts/%d-%u",
					(int) getpid(), ++counter);
			out = fopen(path, "wb");
			if (out != NULL) {
				bool ok = fwrite(data, 1, size, out) == size;
				if (fclose(out) == 0 && ok) {
					f->path = strdup(path);
					f->state = f->path != NULL ? WF_READY : WF_FAILED;
					file_bytes += size;
				}
				if (f->state != WF_READY)
					unlink(path);
			}
		}
		NSLOG(netsurf, INFO, "web font %s: %s (%zu bytes)",
				nsurl_access(f->url),
				f->state == WF_READY ? "ready" : "failed", size);
		break;
	case LLCACHE_EVENT_ERROR:
		f->state = WF_FAILED;
		NSLOG(netsurf, INFO, "web font %s: %s", nsurl_access(f->url),
				event->data.error.msg ? event->data.error.msg : "failed");
		break;
	default:
		return NSERROR_OK;
	}
	f->llc = NULL;
	llcache_handle_release(handle);
	file_settled(f);
	return NSERROR_OK;
}

static struct wf_file *file_for(nsurl *url, nsurl *referer)
{
	struct wf_file *f;
	for (f = files; f != NULL; f = f->next)
		if (nsurl_compare(f->url, url, NSURL_COMPLETE))
			return f;
	if (file_count >= MOST_FILES)
		return NULL;
	f = calloc(1, sizeof *f);
	if (f == NULL)
		return NULL;
	static bool removing;
	if (!removing)
		removing = atexit(files_remove) == 0;
	f->url = nsurl_ref(url);
	f->state = WF_LOADING;
	f->next = files;
	files = f;
	file_count++;
	/* (a font is read in CORS mode) */
	if (llcache_handle_retrieve(url, LLCACHE_RETRIEVE_NO_ERROR_PAGES |
			LLCACHE_RETRIEVE_CORS | LLCACHE_DEST(LLCACHE_DEST_FONT),
			referer, NULL, file_callback, f, &f->llc) != NSERROR_OK) {
		f->llc = NULL;
		f->state = WF_FAILED;
	}
	return f;
}

static void block_ends(void *pw)
{
	struct wf_face *face = pw;
	struct html_content *html = face->doc->html;
	face->block_over = true;
	changed();
	/* (the text was laid out in the fallback font all along: it needs
	 * only to be drawn) */
	content__request_redraw(&html->base, 0, 0,
			content__get_width(&html->base),
			content__get_height(&html->base));
}

static void swap_ends(void *pw)
{
	struct wf_face *face = pw;
	face->swap_over = true;
	changed();
}

/* The face's next source, if it has one. */
static void face_try(struct wf_face *face)
{
	struct html_content *html = face->doc->html;
	nsurl *ref = html->base.llcache != NULL ?
			llcache_handle_get_url(html->base.llcache) : NULL;
	while (face->src < face->nsrcs) {
		face->file = file_for(face->srcs[face->src], ref);
		if (face->file != NULL && face->file->state != WF_FAILED)
			return;
		face->file = NULL;
		face->src++;
	}
	face->given_up = true;
	changed();
}

static void face_start(struct wf_face *face)
{
	int block = 0, swap = -1;
	face->started = true;
	face->start = now_ms();
	switch (face->display) {
	case CSS_FONT_DISPLAY_SWAP:
		break;
	case CSS_FONT_DISPLAY_FALLBACK:
		block = BLOCK_SHORT_MS;
		swap = BLOCK_LONG_MS;
		break;
	case CSS_FONT_DISPLAY_OPTIONAL:
		block = BLOCK_SHORT_MS;
		swap = BLOCK_SHORT_MS;
		break;
	default:
		block = BLOCK_LONG_MS;
		break;
	}
	face->block_over = block == 0;
	face_try(face);
	if (face->file != NULL && face->file->state == WF_READY)
		face->taken = true;
	if (face->file != NULL && face->file->state == WF_LOADING) {
		if (block > 0)
			guit->misc->schedule(block, block_ends, face);
		if (swap >= 0)
			guit->misc->schedule(swap, swap_ends, face);
	} else {
		face->block_over = true;
	}
}

static void face_free(struct wf_face *face)
{
	guit->misc->schedule(-1, block_ends, face);
	guit->misc->schedule(-1, swap_ends, face);
	lwc_string_unref(face->family);
	for (unsigned int i = 0; i < face->nsrcs; i++)
		nsurl_unref(face->srcs[i]);
	free(face);
}

/* The document's faces of a family, from its rules (once per name). */
static void doc_ask(struct wf_doc *d, lwc_string *family)
{
	struct html_content *html = d->html;
	css_select_font_faces_results *res = NULL;
	struct wf_asked *a = calloc(1, sizeof *a);
	if (a == NULL)
		return;
	a->family = lwc_string_ref(family);
	a->next = d->asked;
	d->asked = a;
	if (html->select_ctx == NULL || css_select_font_faces(html->select_ctx,
			&html->media, &html->unit_len_ctx, family, &res) != CSS_OK ||
			res == NULL)
		return;
	for (uint32_t i = 0; i < res->n_font_faces; i++) {
		const css_font_face *ff = res->font_faces[i];
		struct wf_face *face = calloc(1, sizeof *face);
		uint32_t n = 0;
		if (face == NULL)
			break;
		face->doc = d;
		face->family = lwc_string_ref(family);
		css_font_face_font_weight_range(ff, &face->weight_lo, &face->weight_hi);
		face->italic = css_font_face_font_style(ff) != CSS_FONT_STYLE_NORMAL;
		face->latin = css_font_face_unicode_range_latin(ff);
		face->display = css_font_face_font_display(ff);
		css_font_face_count_srcs(ff, &n);
		for (uint32_t k = 0; k < n && face->nsrcs < 4; k++) {
			const css_font_face_src *src;
			lwc_string *loc;
			nsurl *url;
			css_font_face_format fmt;
			if (css_font_face_get_src(ff, k, &src) != CSS_OK ||
					css_font_face_src_location_type(src) !=
					CSS_FONT_FACE_LOCATION_TYPE_URI ||
					css_font_face_src_get_location(src, &loc) != CSS_OK ||
					loc == NULL)
				continue;
			/* (not Embedded OpenType or SVG fonts: FreeType reads
			 * TrueType, OpenType, WOFF and WOFF2, which libcss does
			 * not name, so an unknown format is tried) */
			fmt = css_font_face_src_format(src);
			if (fmt != CSS_FONT_FACE_FORMAT_UNSPECIFIED &&
					(fmt & (CSS_FONT_FACE_FORMAT_WOFF |
					CSS_FONT_FACE_FORMAT_OPENTYPE |
					CSS_FONT_FACE_FORMAT_UNKNOWN)) == 0)
				continue;
			if (nsurl_create(lwc_string_data(loc), &url) != NSERROR_OK)
				continue;
			face->srcs[face->nsrcs++] = url;
		}
		face->next = d->faces;
		d->faces = face;
	}
	css_select_font_faces_results_destroy(res);
}

/* The face of the document's faces of a family for a style, or NULL. */
static struct wf_face *doc_face(struct wf_doc *d, lwc_string *family,
		int weight, bool italic)
{
	struct wf_face *best = NULL;
	int best_score = 0;
	bool match;
	struct wf_asked *a;

	for (a = d->asked; a != NULL; a = a->next)
		if (lwc_string_caseless_isequal(a->family, family, &match) ==
				lwc_error_ok && match)
			break;
	if (a == NULL)
		doc_ask(d, family);
	for (struct wf_face *face = d->faces; face != NULL; face = face->next) {
		int score, dw;
		if (face->given_up || lwc_string_caseless_isequal(face->family,
				family, &match) != lwc_error_ok || !match)
			continue;
		/* (lower is nearer: style first, then weight, then script) */
		dw = weight < face->weight_lo ? face->weight_lo - weight :
				weight > face->weight_hi ? weight - face->weight_hi : 0;
		/* (CSS: for a light weight the lighter faces first, for a
		 * heavy one the heavier) */
		if ((weight <= 500 && weight < face->weight_lo) ||
				(weight > 500 && weight > face->weight_hi))
			dw += 1000;
		score = (face->italic != italic) * 100000 + dw * 10 +
				(face->latin ? 0 : 1);
		if (best == NULL || score < best_score) {
			best = face;
			best_score = score;
		}
	}
	return best;
}

/* exported function documented in html/webfont.h */
void html_webfont_document(struct html_content *html)
{
	struct wf_doc *d;
	for (d = docs; d != NULL; d = d->next)
		if (d->html == html)
			return;
	d = calloc(1, sizeof *d);
	if (d == NULL)
		return;
	d->html = html;
	d->next = docs;
	docs = d;
	changed();
}

/* exported function documented in html/webfont.h */
void html_webfont_forget(struct html_content *html)
{
	for (struct wf_doc **p = &docs; *p != NULL; p = &(*p)->next) {
		struct wf_doc *d = *p;
		if (d->html != html)
			continue;
		*p = d->next;
		while (d->faces != NULL) {
			struct wf_face *face = d->faces;
			d->faces = face->next;
			face_free(face);
		}
		while (d->asked != NULL) {
			struct wf_asked *a = d->asked;
			d->asked = a->next;
			lwc_string_unref(a->family);
			free(a);
		}
		free(d);
		if (docs == NULL)
			files_free();
		changed();
		return;
	}
}

/* exported function documented in html/webfont.h */
void html_webfont_style(const css_unit_ctx *unit_len_ctx,
		plot_font_style_t *fstyle)
{
	struct wf_doc *d;
	bool italic;

	if (docs == NULL || fstyle->families == NULL ||
			fstyle->families[0] == NULL)
		return;
	{
		/* (the same names as last time: the same answer) */
		bool same = last.ctx == unit_len_ctx &&
				last.weight == fstyle->weight &&
				last.flags == fstyle->flags &&
				last.generation == generation;
		int i;
		for (i = 0; same && i < 8; i++) {
			if (last.names[i] != fstyle->families[i])
				same = false;
			else if (fstyle->families[i] == NULL)
				break;
		}
		if (same && i < 8) {
			if (last.result != NULL)
				fstyle->families = last.result;
			return;
		}
		for (i = 0; i < 8; i++) {
			last.names[i] = fstyle->families[i];
			if (fstyle->families[i] == NULL)
				break;
		}
		if (i == 8)
			last.names[0] = NULL;	/* (too many to keep) */
	}
	last.ctx = unit_len_ctx;
	last.weight = fstyle->weight;
	last.flags = fstyle->flags;
	last.result = NULL;
	last.generation = generation;

	for (d = docs; d != NULL; d = d->next)
		if (&d->html->unit_len_ctx == unit_len_ctx)
			break;
	if (d == NULL)
		return;
	italic = (fstyle->flags & (FONTF_ITALIC | FONTF_OBLIQUE)) != 0;
	for (lwc_string * const *f = fstyle->families; *f != NULL; f++) {
		struct wf_face *face = doc_face(d, *f, fstyle->weight, italic);
		if (face == NULL)
			continue;
		if (!face->started)
			face_start(face);
		if (face->file != NULL && face->file->state == WF_READY &&
				face->taken) {
			last.result = face->file->mark;
			break;
		}
		if (face->given_up)
			continue;
		if (face->swap_over)
			continue;
		/* coming: the fallback, drawn once the block period is over */
		if (!face->block_over)
			last.result = hidden_mark;
		break;
	}
	/* (the generation may have moved on while faces were started) */
	last.generation = generation;
	if (last.result != NULL)
		fstyle->families = last.result;
}

/* exported function documented in html/webfont.h */
const char *html_webfont_file(const void *families)
{
	if (families == NULL || docs == NULL)
		return NULL;
	for (struct wf_file *f = files; f != NULL; f = f->next)
		if ((const void *) f->mark == families)
			return f->path;
	return NULL;
}

/* exported function documented in html/webfont.h */
bool html_webfont_hidden(const void *families)
{
	return families == (const void *) hidden_mark;
}
