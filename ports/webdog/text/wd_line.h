/*
 * WebDog's text (OSSys): a line's boxes in the order the bidirectional
 * algorithm puts them (wd_text.c), for layout.
 *
 * This file is part of WebDog, OSSys's web browser based on NetSurf.
 * Licence: GPL-2.0-only, as NetSurf's.
 */

#ifndef WD_LINE_H
#define WD_LINE_H

#include <stdbool.h>
#include <stddef.h>

/* Each box of a line is text, an object (a picture, an inline block), or the
 * start or end of an inline element (partner: the index of its other end on
 * the line, or -1). Gives true, and order[] the items' indices left to right,
 * when that is not their order as they are; false when it is (as for any line
 * with nothing written right to left in a left-to-right block). */
enum wdt_kind { WDT_TEXT, WDT_OBJECT, WDT_OPEN, WDT_CLOSE };
struct wdt_item {
	enum wdt_kind kind;
	const char *text;
	size_t len;
	int partner;
};
bool wdt_line_order(const struct wdt_item *items, int n, bool rtl, int *order);

#endif
