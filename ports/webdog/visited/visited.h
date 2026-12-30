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
 * OSSys: the addresses visited, kept for completing what is typed in the address bar (addresses.c shows them).
 *
 * NetSurf's own URL database (content/urldb.c) counts visits too, but of frames and of addresses that only led
 * elsewhere as well, finds only by the start of a host, and writes its whole tree from what one program knows: two
 * WebDogs would each undo the other's. So the pages shown are kept here: at most VISITED_MOST, none unvisited for
 * VISITED_DAYS.
 *
 * The file is ~/.webdog/Addresses, readable by its owner alone: a line saying what it is, "keep 0" if nothing is to be
 * kept, and a line an address: when last visited, how often, the address and the title, with tabs between. It is
 * written a while after a change and at the end, not at every page: under a lock, read again, given what this WebDog
 * has added and taken from what it has removed since it last did so, and put in place whole by renaming.
 */

#ifndef WD_VISITED_H
#define WD_VISITED_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

struct nsurl;

#define VISITED_MOST 2000
#define VISITED_DAYS 90

/** An address visited. */
struct visited {
	char *url;		/**< whole, but for any user name, password and fragment */
	char *title;		/**< plain text, perhaps empty */
	time_t last;		/**< when last visited */
	unsigned int visits;	/**< how often, by every WebDog, as far as is known */
	unsigned int hash;	/**< of the address */
	unsigned int fresh;	/**< visits since the file was last written */
	bool retitled;		/**< the title is newer than the file's */
};

/** Reads the file. `wanted` is the option keep_addresses. */
void visited_start(bool wanted);
/** Whether addresses are kept: the option, and what was last chosen from the address bar's menu. */
bool visited_kept(void);
/** Keeps them from now on, or keeps none and deletes those there are; written at once. */
void visited_keep(bool keep);
/** How many there are. */
int visited_count(void);
/** Deletes every one, from the file too. */
void visited_clear(void);

/** A page was shown in a window. */
void visited_add(struct nsurl *url, const char *title);
/** A page shown has another title now. */
void visited_retitle(struct nsurl *url, const char *title);
/** Deletes one. */
void visited_remove(const char *url);

/**
 * The best matches for what is typed: those whose host begins with it (whatever the scheme, with and without "www.")
 * before those with every word of it anywhere in the address or title; among each, by how often and how lately.
 *
 * \param rest set to what follows what was typed in the first match, if its address begins with it, else NULL
 * \return how many, at most `most`; they are good until the next call of any other function here
 */
int visited_match(const char *typed, const struct visited **out, int most, const char **rest);

/** Writes what has not been written yet. */
void visited_write(void);

/**
 * The lock WebDogs take turns by to write what they share in ~/.webdog, the cookies too: on a file of its own, as the
 * others are replaced. Closed, it is let go.
 *
 * \return the open file, or -1 if it cannot be had
 */
int visited_lock(void);

/** Makes ~/.webdog, if it is not there. */
void visited_make_home(void);

#endif
