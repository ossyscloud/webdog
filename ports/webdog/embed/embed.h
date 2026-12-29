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
 * The page to show in place of an address, if there is one and there is an
 * identity to give: for a video's page, the site's own watch page, which the
 * player is put in (embed_frame_for; NULL when the address is that one), or
 * about:youtube/<id> with the option video_player_page; for an embed address,
 * about:youtube/<id>, or about:youtube-nocookie/<id> for youtube-nocookie.com's.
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
struct nsurl *embed_referrer(struct nsurl *page, struct nsurl *framed);

/**
 * The player to put in a page of the site's own: a watch address's (none when
 * there is no identity). The option video_player_page says which of the two
 * pages a video opens in, not what is in them.
 *
 * \param src       receives the frame's address
 * \param places    receives selectors, separated by |, of where the page keeps
 *                  its own player
 * \param media     receives the domain the site's media comes from, which the
 *                  page's own player, that does not play here, is not to ask
 * \param below     receives a selector of what is under the player, where a
 *                  link to our player page goes first
 * \param page      receives the address of our player page for the video
 */
bool embed_frame_for(struct nsurl *url, char *src, size_t size,
		const char **places, const char **media, const char **below, char *page, size_t page_size);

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
