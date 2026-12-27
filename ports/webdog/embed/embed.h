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
 * OSSys: pages of WebDog's own that frame a site's embedded player (embed.c).
 */

#ifndef NETSURF_DESKTOP_EMBED_H
#define NETSURF_DESKTOP_EMBED_H

#include <stdbool.h>

struct nsurl;

/**
 * Who frames the players: the origin of the page OSSys runs in, as the front
 * end read it from the desktop ("https://host", no path). Anything else, or
 * NULL, means there is none, and no address is then shown as a player page.
 */
void embed_set_identity(const char *origin);

/**
 * The player page for an address, if it is one that has one and there is an
 * identity to give: about:youtube/<id> for a YouTube watch address
 * (about:youtube-nocookie/<id> for an embed address of youtube-nocookie.com).
 *
 * \return a new reference, or NULL
 */
struct nsurl *embed_page_for(struct nsurl *url);

/**
 * Whether a navigation from \a referrer is left alone: the player page's own
 * link to the page itself, and the embedded player's.
 */
bool embed_from_player(struct nsurl *referrer);

/**
 * The referrer of what a player page frames: the identity, for a player page;
 * NULL for any other page (and with no identity).
 *
 * \return a new reference, or NULL
 */
struct nsurl *embed_referrer(struct nsurl *page);

/**
 * Whether an address is a player page's (about:youtube/..., about:youtube-nocookie/...).
 */
bool embed_is_page(struct nsurl *url);

/**
 * A player page's markup.
 *
 * \return the markup, to be freed, or NULL if the address names no video
 */
char *embed_page_markup(struct nsurl *url);

#endif
