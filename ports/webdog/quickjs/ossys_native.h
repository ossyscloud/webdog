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
 * The native helpers ossys.js stands on (QuickJS-ng back end): storage kept for the session,
 * requests for XMLHttpRequest and fetch, and the location for the history API.
 */

#ifndef OSSYS_NATIVE_H
#define OSSYS_NATIVE_H

#include <stdbool.h>
#include <stddef.h>

/* Puts the helpers on the thread's global object, as __ossys (not enumerable). */
void ossys_native_install(duk_context *ctx, void *win_priv, void *doc_priv);
/* Ends what the thread's page started (requests under way). */
void ossys_native_close(duk_context *ctx);
/* Forgets the thread (it is being destroyed). */
void ossys_native_forget(duk_context *ctx);

/* A document has been laid out: its observers of sizes and of what is in view look again, soon. */
struct html_content;
void ossys_native_laid_out(struct html_content *c);
/* An element of the document was scrolled, or with NULL the document in its window: the scroll event, soon. */
struct dom_node;
void ossys_native_scrolled(struct html_content *c, struct dom_node *node);
/* Whether the document is one a player is put in (playerFor), whose own scripts wait until it has started; and the
 * player put in it now, before it is laid out. */
bool ossys_native_player_page(struct html_content *c);
void ossys_native_player_show(struct html_content *c);
/* The document shown in a window was scrolled. */
struct browser_window;
void ossys_native_window_scrolled(struct browser_window *bw);

#include "ossys_scripts.h"

#endif
