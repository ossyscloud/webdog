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
 * OSSys: the list under the address bar: the addresses visited that match what is typed, and the bar's menu.
 */

#ifndef WD_ADDRESSES_H
#define WD_ADDRESSES_H

#include <stdbool.h>

struct gui_window;
struct nsfb_bbox_s;

/** At the start: asks about the addresses there are if the option keep_addresses says that none are to be. */
void addresses_ask(struct gui_window *gw);
/** A window was made: its address bar gets its list. */
void addresses_attach(struct gui_window *gw);
/** Its window goes, or has another size. */
void addresses_detach(struct gui_window *gw);
void addresses_close(struct gui_window *gw);
/** Whether the list is shown, over the top of the page. */
bool addresses_shown(const struct gui_window *gw);
/** The page was drawn again in `box`, not yet shown: draws the part of the list over it. */
void addresses_over_page(struct gui_window *gw, const struct nsfb_bbox_s *box);
/** The window has another address: true if it is not to be shown yet, as one is being typed (shown when that ends). */
bool addresses_hold(struct gui_window *gw, const char *url);

/** gui.c: the page is drawn again in the window's rows y0 to y1, counted from the page's top. */
void gui_page_uncovered(struct gui_window *gw, int y0, int y1);

#endif
