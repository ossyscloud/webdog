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
 * The canvas's text (OSSys): the only place canvas2d.c meets the front
 * end's text code, which here is the framebuffer front end's FreeType glyphs
 * and its layout table.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "utils/errors.h"
#include "utils/utf8.h"
#include "netsurf/browser.h"
#include "netsurf/plot_style.h"
#include "netsurf/layout.h"
#include "desktop/gui_internal.h"
#include "framebuffer/font_freetype.h"

#include "netsurf/canvas2d.h"

/* The font as the front end names it (its size in points at the screen's
 * dots to the inch). */
static void style_of(const struct canvas_font *f, plot_font_style_t *s)
{
	int dpi = browser_get_dpi();
	memset(s, 0, sizeof *s);
	switch (f->family) {
	case CANVAS_FAMILY_SERIF: s->family = PLOT_FONT_FAMILY_SERIF; break;
	case CANVAS_FAMILY_MONOSPACE: s->family = PLOT_FONT_FAMILY_MONOSPACE; break;
	case CANVAS_FAMILY_CURSIVE: s->family = PLOT_FONT_FAMILY_CURSIVE; break;
	case CANVAS_FAMILY_FANTASY: s->family = PLOT_FONT_FAMILY_FANTASY; break;
	default: s->family = PLOT_FONT_FAMILY_SANS_SERIF; break;
	}
	s->size = (plot_style_fixed) (f->px * 72.0f / (dpi > 0 ? dpi : 96) *
			PLOT_STYLE_SCALE + 0.5f);
	if (s->size < 1)
		s->size = 1;
	s->weight = f->weight;
	s->flags = f->italic ? FONTF_ITALIC : FONTF_NONE;
	s->foreground = 0;
	s->background = 0xffffff;
}

float canvas_text_width(const struct canvas_font *font, const char *text,
		size_t length)
{
	plot_font_style_t s;
	int w = 0;
	style_of(font, &s);
	if (length == 0 || guit->layout->width(&s, text, length, &w) != NSERROR_OK)
		return 0;
	return (float) w;
}

void canvas_text_metrics(const struct canvas_font *font, float *ascent,
		float *descent)
{
	/* (DejaVu's, which every face here is, to a fraction) */
	*ascent = font->px * 0.93f;
	*descent = font->px * 0.24f;
}

/* A glyph of the text, its coverage into the mask (a colour glyph, an emoji, by its alpha). */
struct mask_ctx {
	uint8_t *mask;
	int width, height;
};

static void mask_glyph(void *pw, FT_BitmapGlyph g, int x, int y)
{
	struct mask_ctx *m = pw;
	int gx = x + g->left, gy = y - g->top;
	bool mono = g->bitmap.pixel_mode == FT_PIXEL_MODE_MONO;
	bool bgra = g->bitmap.pixel_mode == FT_PIXEL_MODE_BGRA;
	for (int row = 0; row < (int) g->bitmap.rows; row++) {
		const uint8_t *src = g->bitmap.buffer + row * g->bitmap.pitch;
		int my = gy + row;
		if (my < 0 || my >= m->height)
			continue;
		for (int col = 0; col < (int) g->bitmap.width; col++) {
			int mx = gx + col;
			uint8_t v = bgra ? src[col * 4 + 3] : mono ?
					((src[col >> 3] >> (7 - (col & 7))) & 1) * 255 : src[col];
			if (mx < 0 || mx >= m->width)
				continue;
			if (v > m->mask[my * m->width + mx])
				m->mask[my * m->width + mx] = v;
		}
	}
}

void canvas_text_draw(const struct canvas_font *font, const char *text,
		size_t length, uint8_t *mask, int width, int height, float x,
		float baseline)
{
	plot_font_style_t s;
	struct mask_ctx m = { mask, width, height };
	style_of(font, &s);
	/* (shaped and from whichever face has each character, as the page's text is) */
	fb_font_glyphs(&s, (int) (x + 0.5f), (int) (baseline + 0.5f), text, length,
			mask_glyph, &m);
}
