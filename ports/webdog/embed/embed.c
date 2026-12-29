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
 * OSSys: pages of WebDog's own that frame a site's embedded player.
 *
 * A YouTube watch address opened at the top of a window
 * (youtube.com/watch?v=<id>, m.youtube.com/watch?v=<id>, youtu.be/<id>,
 * /shorts/<id>, /live/<id>, and /embed/<id>, which shows only an error in a
 * window of its own) is shown as about:youtube/<id>: a small page of ours that
 * frames the site's embedded player for that video and offers the video's own
 * page as a link. An embed address of www.youtube-nocookie.com is shown as
 * about:youtube-nocookie/<id>, whose frame is that host's, as was asked for.
 * A playlist with no video named, and music.youtube.com, are left alone. The
 * embedded player plays in WebDog as it is; the watch page's own player needs
 * what WebDog has not got. browser_window_navigate asks embed_page_for; the
 * about fetcher writes the page with embed_page_markup.
 *
 * The embedded player wants to know who frames it: the Referer of the frame's
 * request (with none it shows "Error 153"). What is said is the origin of the
 * page OSSys runs in, where this WebDog was served from, which the front end
 * reads from the desktop as it starts (the Wimp's option system.origin) and
 * gives to embed_set_identity: what a browser page of that site says of a
 * player it frames. No address is written here. Where there is none (no
 * screen), nothing claims one: a watch address is opened as it is, and a
 * player page opened by its own address has the link and no player.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <libwapcaplet/libwapcaplet.h>

#include "utils/errors.h"
#include "utils/nsurl.h"
#include "utils/nsoption.h"
#include "desktop/embed.h"

#define PAGE "about:youtube/"
#define PAGE_NC "about:youtube-nocookie/"
#define WATCH "https://www.youtube.com/watch?"
#define ID_LEN 11

/** The identity: "http[s]://host[:port]", or "" for none. */
static char identity[200];

/* exported interface documented in desktop/embed.h */
void embed_set_identity(const char *origin)
{
	const char *host, *p;

	identity[0] = '\0';
	if (origin == NULL)
		return;
	if (strncmp(origin, "https://", 8) == 0)
		host = origin + 8;
	else if (strncmp(origin, "http://", 7) == 0)
		host = origin + 7;
	else
		return;
	if (*host == '\0' || strlen(origin) >= sizeof identity)
		return;
	/* (an origin and no more; and nothing that markup would read) */
	for (p = host; *p != '\0'; p++) {
		if (*p <= ' ' || *p >= 0x7f || strchr("/?#@\\<>&\"'", *p) != NULL)
			return;
	}
	strcpy(identity, origin);
}

/** A video's id: eleven of the letters, digits, - and _, and no more. */
static bool video_id(const char *s, size_t len, char id[ID_LEN + 1])
{
	size_t i;

	if (len != ID_LEN)
		return false;
	for (i = 0; i < len; i++) {
		char c = s[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
				(c >= '0' && c <= '9') || c == '-' || c == '_'))
			return false;
	}
	memcpy(id, s, ID_LEN);
	id[ID_LEN] = '\0';
	/* (two words of the embed address that are as long as an id: a playlist's player and a channel's live one) */
	return strcmp(id, "videoseries") != 0 && strcmp(id, "live_stream") != 0;
}

/** What follows \a prefix in a path, as an id; false if the path does not begin with it. */
static bool id_after(const char *p, size_t plen, const char *prefix, char id[ID_LEN + 1])
{
	size_t n = strlen(prefix);

	return plen > n && memcmp(p, prefix, n) == 0 && video_id(p + n, plen - n, id);
}

/** A parameter's value in a query (a=b&c=d), or NULL. */
static const char *query_value(const char *q, size_t qlen, const char *name,
		size_t *len)
{
	const char *end = q + qlen;
	size_t n = strlen(name);

	while (q < end) {
		const char *amp = memchr(q, '&', (size_t)(end - q));
		const char *stop = amp != NULL ? amp : end;
		if ((size_t)(stop - q) > n && memcmp(q, name, n) == 0 && q[n] == '=') {
			*len = (size_t)(stop - q) - n - 1;
			return q + n + 1;
		}
		q = stop + 1;
	}
	return NULL;
}

/** Where to start, in seconds: 90, 90s, 1m30s, 1h2m3s; 0 for anything else. */
static unsigned long start_seconds(const char *s, size_t len)
{
	unsigned long total = 0, n = 0;
	size_t i;
	bool digits = false;

	for (i = 0; i < len; i++) {
		char c = s[i];
		if (c >= '0' && c <= '9') {
			if (n > 1000000)
				return 0;
			n = n * 10 + (unsigned long)(c - '0');
			digits = true;
		} else if (digits && (c == 'h' || c == 'm' || c == 's')) {
			total += n * (c == 'h' ? 3600 : c == 'm' ? 60 : 1);
			n = 0;
			digits = false;
		} else {
			return 0;
		}
	}
	total += n;
	return total > 1000000 ? 0 : total;
}

/**
 * The video and the start an address names: a watch address's, or (\a page) a
 * player page's; \a nocookie says whether it is youtube-nocookie.com's player.
 */
static bool video_of(nsurl *url, bool page, char id[ID_LEN + 1],
		unsigned long *start, bool *nocookie)
{
	lwc_string *host = NULL, *path = NULL, *query = NULL;
	const char *h, *p, *q = NULL, *v;
	size_t hlen, plen, qlen = 0, vlen;
	bool tube, nc, found = false;

	*start = 0;
	*nocookie = false;
	if (page) {
		p = nsurl_access(url);
		if (strncmp(p, PAGE, strlen(PAGE)) == 0) {
			p += strlen(PAGE);
		} else if (strncmp(p, PAGE_NC, strlen(PAGE_NC)) == 0) {
			p += strlen(PAGE_NC);
			*nocookie = true;
		} else {
			return false;
		}
		plen = strcspn(p, "?#");
		if (!video_id(p, plen, id))
			return false;
		if (p[plen] == '?') {
			q = p + plen + 1;
			v = query_value(q, strcspn(q, "#"), "start", &vlen);
			if (v != NULL)
				*start = start_seconds(v, vlen);
		}
		return true;
	}

	p = nsurl_access(url);
	if (strncmp(p, "https://", 8) != 0 && strncmp(p, "http://", 7) != 0)
		return false;
	host = nsurl_get_component(url, NSURL_HOST);
	path = nsurl_get_component(url, NSURL_PATH);
	if (host == NULL || path == NULL)
		goto out;
	query = nsurl_get_component(url, NSURL_QUERY);
	h = lwc_string_data(host);
	hlen = lwc_string_length(host);
	p = lwc_string_data(path);
	plen = lwc_string_length(path);
	if (query != NULL) {
		q = lwc_string_data(query);
		qlen = lwc_string_length(query);
		if (qlen > 0 && q[0] == '?') {
			q++;
			qlen--;
		}
	}
#define IS(s) (hlen == strlen(s) && strncasecmp(h, s, hlen) == 0)
	tube = IS("www.youtube.com") || IS("youtube.com") || IS("m.youtube.com");
	nc = IS("www.youtube-nocookie.com") || IS("youtube-nocookie.com");
	if (IS("youtu.be") && plen > 1) {
		found = video_id(p + 1, plen - 1, id);
	} else if (tube && plen == strlen("/watch") && memcmp(p, "/watch", plen) == 0 && q != NULL) {
		v = query_value(q, qlen, "v", &vlen);
		found = v != NULL && video_id(v, vlen, id);
	} else if (tube && (id_after(p, plen, "/shorts/", id) || id_after(p, plen, "/live/", id))) {
		found = true;
	} else if ((tube || nc) && id_after(p, plen, "/embed/", id)) {
		found = true;
		*nocookie = nc;
	}
#undef IS
	if (found && q != NULL) {
		v = query_value(q, qlen, "t", &vlen);
		if (v == NULL)
			v = query_value(q, qlen, "start", &vlen);
		if (v != NULL)
			*start = start_seconds(v, vlen);
	}
out:
	if (host != NULL)
		lwc_string_unref(host);
	if (path != NULL)
		lwc_string_unref(path);
	if (query != NULL)
		lwc_string_unref(query);
	return found;
}

/* exported interface documented in desktop/embed.h */
bool embed_is_page(nsurl *url)
{
	return url != NULL && (strncmp(nsurl_access(url), PAGE, strlen(PAGE)) == 0 ||
			strncmp(nsurl_access(url), PAGE_NC, strlen(PAGE_NC)) == 0);
}

/** Whether an address is of the site's own page for a video, which has a list beside it: not an embed address. */
static bool has_own_page(nsurl *url)
{
	lwc_string *path = nsurl_get_component(url, NSURL_PATH);
	bool embed = path != NULL && lwc_string_length(path) > strlen("/embed/") &&
		memcmp(lwc_string_data(path), "/embed/", strlen("/embed/")) == 0;

	if (path != NULL)
		lwc_string_unref(path);
	return !embed;
}

/** Whether an address is of the page we put a player in: www.youtube.com/watch?... */
static bool is_watch_page(nsurl *url)
{
	return strncmp(nsurl_access(url), WATCH, strlen(WATCH)) == 0;
}

/* exported interface documented in desktop/embed.h */
bool embed_frame_for(nsurl *url, char *src, size_t size, const char **places, const char **media, const char **below, char *page, size_t page_size)
{
	/* (where the site's page keeps its own player: the first of them that has a size) */
	static const char where[] = "ytd-watch-flexy #full-bleed-container|ytd-watch-flexy #player-container-outer|#player-api";
	char id[ID_LEN + 1];
	unsigned long start;
	bool nocookie;

	if (identity[0] == '\0' || url == NULL || !is_watch_page(url) ||
	    !video_of(url, false, id, &start, &nocookie))
		return false;
	if (start > 0) {
		snprintf(src, size, "https://www.youtube.com/embed/%s?start=%lu", id, start);
		snprintf(page, page_size, "%s%s?start=%lu", PAGE, id, start);
	} else {
		snprintf(src, size, "https://www.youtube.com/embed/%s", id);
		snprintf(page, page_size, "%s%s", PAGE, id);
	}
	*places = where;
	*media = "googlevideo.com";
	*below = "ytd-watch-flexy #below";
	return true;
}

/* exported interface documented in desktop/embed.h */
nsurl *embed_page_for(nsurl *url)
{
	char id[ID_LEN + 1], text[80];
	unsigned long start;
	bool nocookie;
	nsurl *page;

	if (identity[0] == '\0' || url == NULL || !video_of(url, false, id, &start, &nocookie))
		return NULL;
	if (!nsoption_bool(video_player_page) && has_own_page(url)) {
		/* (the site's own page, which the player is put in: embed_frame_for) */
		if (is_watch_page(url))
			return NULL;
		if (start > 0)
			snprintf(text, sizeof text, "%sv=%s&t=%lus", WATCH, id, start);
		else
			snprintf(text, sizeof text, "%sv=%s", WATCH, id);
	} else if (start > 0)
		snprintf(text, sizeof text, "%s%s?start=%lu", nocookie ? PAGE_NC : PAGE, id, start);
	else
		snprintf(text, sizeof text, "%s%s", nocookie ? PAGE_NC : PAGE, id);
	if (nsurl_create(text, &page) != NSERROR_OK)
		return NULL;
	return page;
}

/* exported interface documented in desktop/embed.h */
bool embed_from_player(nsurl *referrer)
{
	lwc_string *path;
	char id[ID_LEN + 1];
	unsigned long start;
	bool player, nocookie;

	if (referrer == NULL)
		return false;
	if (embed_is_page(referrer))
		return true;
	/* (the embedded player's own links: "Watch on YouTube") */
	if (!video_of(referrer, false, id, &start, &nocookie))
		return false;
	path = nsurl_get_component(referrer, NSURL_PATH);
	player = path != NULL && lwc_string_length(path) > strlen("/embed/") &&
		memcmp(lwc_string_data(path), "/embed/", strlen("/embed/")) == 0;
	if (path != NULL)
		lwc_string_unref(path);
	return player;
}

/* exported interface documented in desktop/embed.h */
nsurl *embed_referrer(nsurl *page, nsurl *framed)
{
	char text[sizeof identity + 2], id[ID_LEN + 1];
	unsigned long start;
	bool nocookie, ours = embed_is_page(page);
	nsurl *who;

	/* (the player we put in the site's own page is framed by us as well) */
	if (!ours && page != NULL && framed != NULL && is_watch_page(page))
		ours = video_of(framed, false, id, &start, &nocookie) && !has_own_page(framed);
	if (identity[0] == '\0' || !ours)
		return NULL;
	snprintf(text, sizeof text, "%s/", identity);
	if (nsurl_create(text, &who) != NSERROR_OK)
		return NULL;
	return who;
}

/* exported interface documented in desktop/embed.h */
char *embed_page_markup(nsurl *url)
{
	static const char head[] =
		"<!DOCTYPE html>\n"
		"<html><head><meta charset=\"utf-8\"><title>YouTube video %s</title>\n"
		"<style>\n"
		"html { background: #ffffff; color: #202020; font: 14px sans-serif; }\n"
		"body { margin: 0; padding: 12px; }\n"
		"iframe { display: block; border: 0; max-width: 100%%; background: #000000; }\n"
		"p { max-width: 640px; margin: 10px 0 0 0; line-height: 1.4; }\n"
		"</style></head>\n"
		"<body>\n";
	static const char player[] =
		"<iframe id=\"player\" width=\"640\" height=\"360\" src=\"https://%s/embed/%s%s\" allow=\"autoplay; encrypted-media; fullscreen\" allowfullscreen title=\"YouTube's embedded player\"></iframe>\n"
		"<p>This is YouTube's embedded player for the video, framed by a page of WebDog's own: the embedded player plays in WebDog, "
		"and the player of YouTube's own page does not yet. <a id=\"itself\" href=\"%s\">The page itself</a> has the video's title, its description and the comments.</p>\n"
		"<p>YouTube's player asks which site frames it, and is told the one this OSSys is served from: %s.</p>\n";
	static const char none[] =
		"<p>YouTube's embedded player for this video would be framed here, but it asks which site frames it, and WebDog has none to name: "
		"OSSys is not running in a page of a site. <a id=\"itself\" href=\"%s\">The page itself</a> is YouTube's own page for the video.</p>\n";
	char id[ID_LEN + 1], from[32] = "", itself[96];
	unsigned long start;
	bool nocookie;
	char *out;
	size_t size;
	int n;

	if (!video_of(url, true, id, &start, &nocookie))
		return NULL;
	if (start > 0) {
		snprintf(from, sizeof from, "?start=%lu", start);
		snprintf(itself, sizeof itself, "https://www.youtube.com/watch?v=%s&amp;t=%lus", id, start);
	} else {
		snprintf(itself, sizeof itself, "https://www.youtube.com/watch?v=%s", id);
	}
	size = sizeof head + sizeof player + sizeof none + sizeof identity + 2 * sizeof itself + 96;
	out = malloc(size);
	if (out == NULL)
		return NULL;
	n = snprintf(out, size, head, id);
	if (identity[0] != '\0')
		n += snprintf(out + n, size - (size_t)n, player,
				nocookie ? "www.youtube-nocookie.com" : "www.youtube.com", id, from, itself, identity);
	else
		n += snprintf(out + n, size - (size_t)n, none, itself);
	snprintf(out + n, size - (size_t)n, "</body></html>\n");
	return out;
}
