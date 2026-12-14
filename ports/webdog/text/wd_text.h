/*
 * WebDog's text (OSSys): runs shaped by HarfBuzz, put in order by the Unicode
 * bidirectional algorithm, and characters a face lacks drawn from another
 * installed face. Measuring and drawing both come from the same shaped runs,
 * so what layout measures is what is drawn.
 *
 * It knows FreeType's cache and nothing of NetSurf: the framebuffer front end
 * (font_freetype.c) says which face and size a style means (struct wdt_font),
 * and draws the glyphs it is given (wdt_draw's callback).
 *
 * This file is part of WebDog, OSSys's web browser based on NetSurf.
 * Licence: GPL-2.0-only, as NetSurf's.
 */

#ifndef WD_TEXT_H
#define WD_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_CACHE_H
#include FT_GLYPH_H

/* wdt_font.flags */
#define WDT_RTL 1      /* the text's base direction is right to left */
#define WDT_OVERRIDE 2 /* unicode-bidi: bidi-override: every character in the base direction */
#define WDT_BOLD 4     /* (for choosing among faces for a character the face lacks) */

/* A face at a size: what a text style comes to. */
struct wdt_font {
	FTC_FaceID face;  /* the face the style chose */
	FTC_FaceID plain; /* when that is a web font, the face it would have been without; else NULL */
	FT_UInt size;     /* the scaler's size, points in 26.6 */
	FT_UInt dpi;
	FT_Int32 load;    /* FreeType's load flags for the glyphs */
	unsigned flags;
	FT_UInt layout_size; /* drawn scaled (a zoom, a dense screen): the size the text was
	                      * laid out at, whose advances place the glyphs; else 0 */
};

/* The installed faces, for characters a face lacks: the front end's own faces
 * first (with their files, so that they are not counted twice), then every
 * font file under the directories named (colon-separated), found when first
 * wanted. face_for_file makes a face id for a file, or NULL. */
struct wdt_face_info {
	FTC_FaceID id;
	const char *path;
	bool bold;
};
void wdt_init(FTC_Manager manager, FTC_CMapCache cmaps, FTC_ImageCache images,
		const struct wdt_face_info *faces, int nfaces, const char *dirs,
		FTC_FaceID (*face_for_file)(const char *path));

/* The width of a string in pixels. */
int wdt_width(const struct wdt_font *f, const char *s, size_t n);

/* The offset of the character boundary nearest x pixels from the start of the
 * string as drawn, and its x. */
void wdt_position(const struct wdt_font *f, const char *s, size_t n, int x,
		size_t *offset, int *actual_x);

/* Where to break a string to fit a width: at the last space before the text
 * passes x (its offset, and the width of what is before it), or the whole
 * string's length if there is none (NetSurf's layout_table split). */
void wdt_split(const struct wdt_font *f, const char *s, size_t n, int x,
		size_t *offset, int *actual_x);

/* Where the word that starts at offset at ends, for the narrowest a line of the
 * string can be: at the next space, or between two characters a line may
 * break between (ideographs); at itself if it is a space. */
size_t wdt_word_end(const char *s, size_t n, size_t at);

/* Draws a string with its baseline's left end at (x, y): each glyph's bitmap
 * is given to fn with the point its bitmap's left and top are measured from
 * (bitmap glyphs as FreeType's cache renders them; a colour glyph, an emoji, is
 * a bitmap in FT_PIXEL_MODE_BGRA, premultiplied, to be drawn with its own colours).
 * With layout_size, the glyphs of the size drawn are placed where the text laid
 * out at that size has them, scaled, so that it is as wide as layout found it
 * (hinted advances do not scale: at twice the size a word may be wider than
 * twice its width). */
typedef void (*wdt_glyph_fn)(void *pw, FT_BitmapGlyph glyph, int x, int y);
void wdt_draw(const struct wdt_font *f, const char *s, size_t n, int x, int y,
		wdt_glyph_fn fn, void *pw);

#include "wd_line.h"

#endif
