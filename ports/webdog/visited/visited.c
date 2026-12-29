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
 * OSSys: the addresses visited (visited.h).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* strcasestr */
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "utils/nsurl.h"
#include "utils/log.h"
#include "netsurf/misc.h"
#include "desktop/gui_internal.h"

#include "framebuffer/visited.h"

#define HEADER "WebDog addresses 1\n"
#define URL_MOST 2048
#define TITLE_MOST 200
/** How long after a change the file is written. */
#define WRITE_MS 60000

struct list {
	struct visited *of;
	int n, room;
	bool keep;
};

static struct list mine = { .keep = true };
/** The option keep_addresses. */
static bool wanted;
/** Removed since the file was written; `cleared`: all that is in the file; `chosen`: mine.keep is newer than the file's. */
static char **removed;
static int removed_n;
static bool cleared, chosen;
static bool due;

static unsigned int hash_of(const char *s)
{
	unsigned int h = 2166136261u;

	while (*s != '\0')
		h = (h ^ (unsigned char)*s++) * 16777619u;
	return h;
}

static void free_one(struct visited *v)
{
	free(v->url);
	free(v->title);
}

static void empty(struct list *l)
{
	int i;

	for (i = 0; i < l->n; i++)
		free_one(&l->of[i]);
	free(l->of);
	l->of = NULL;
	l->n = l->room = 0;
}

static struct visited *find(struct list *l, const char *url)
{
	unsigned int h = hash_of(url);
	int i;

	for (i = 0; i < l->n; i++)
		if (l->of[i].hash == h && strcmp(l->of[i].url, url) == 0)
			return &l->of[i];
	return NULL;
}

/** Adds one, with no visits. The title is as clean_title made it. */
static struct visited *put(struct list *l, const char *url, const char *title)
{
	struct visited *v;

	if (l->n == l->room) {
		int room = l->room ? l->room * 2 : 64;

		v = realloc(l->of, room * sizeof *v);
		if (v == NULL)
			return NULL;
		l->of = v;
		l->room = room;
	}
	v = &l->of[l->n];
	memset(v, 0, sizeof *v);
	v->url = strdup(url);
	v->title = strdup(title);
	if (v->url == NULL || v->title == NULL) {
		free_one(v);
		return NULL;
	}
	v->hash = hash_of(url);
	l->n++;
	return v;
}

static void take_out(struct list *l, struct visited *v)
{
	free_one(v);
	*v = l->of[--l->n];
}

/**
 * A title as plain text on one line: well-formed UTF-8 without control characters, those that change the direction of
 * what follows, or others that show nothing.
 */
static void clean_title(const char *s, char out[TITLE_MOST + 1])
{
	const unsigned char *p = (const unsigned char *)(s != NULL ? s : "");
	size_t n = 0;
	bool space = false;

	while (*p != '\0') {
		unsigned int c = *p, least = 0;
		int more = 0, i;

		if (c >= 0xc2 && c < 0xe0) { more = 1; c &= 0x1f; least = 0x80; }
		else if (c >= 0xe0 && c < 0xf0) { more = 2; c &= 0x0f; least = 0x800; }
		else if (c >= 0xf0 && c < 0xf5) { more = 3; c &= 0x07; least = 0x10000; }
		else if (c >= 0x80) { p++; continue; }
		for (i = 1; i <= more && (p[i] & 0xc0) == 0x80; i++)
			c = (c << 6) | (p[i] & 0x3f);
		if (i <= more || c < least || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) {
			p++;
			continue;
		}
		if (c <= 0x20 || (c >= 0x7f && c <= 0xa0) || c == 0x2028 || c == 0x2029) {
			space = n > 0;
		} else if (c == 0xad || c == 0x61c || c == 0x180e || (c >= 0x200b && c <= 0x200f) ||
			   (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0xfeff ||
			   (c >= 0xfff0 && c <= 0xfffb) || (c >= 0xe0000 && c <= 0xe0fff)) {
			/* left out */
		} else {
			if (n + space + more + 1 > TITLE_MOST)
				break;
			if (space)
				out[n++] = ' ';
			space = false;
			memcpy(out + n, p, more + 1);
			n += more + 1;
		}
		p += more + 1;
	}
	out[n] = '\0';
}

/** The address of a page as it is kept (to be freed), or NULL if it is not to be. */
static char *kept_form(struct nsurl *url)
{
	char *s = NULL;
	size_t len, i;

	if (nsurl_get(url, NSURL_SCHEME | NSURL_HOST | NSURL_PORT | NSURL_PATH | NSURL_QUERY, &s, &len) != NSERROR_OK)
		return NULL;
	if (len <= URL_MOST && (strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0 ||
				strncmp(s, "file://", 7) == 0)) {
		for (i = 0; i < len && (unsigned char)s[i] > 0x20 && s[i] != 0x7f; i++)
			;
		if (i == len)
			return s;
	}
	free(s);
	return NULL;
}

/** How much an address counts for: how often, and the more the more lately. */
static unsigned int worth(const struct visited *v, time_t now)
{
	long days = (long)((now - v->last) / 86400);
	unsigned int visits = v->visits < 1000 ? v->visits : 1000;

	return visits * (days < 1 ? 100 : days < 4 ? 80 : days < 14 ? 50 : days < 31 ? 30 : 10);
}

/** Drops what is too old, and then the oldest above the most that is kept. */
static int by_last(const void *a, const void *b)
{
	time_t x = ((const struct visited *)a)->last, y = ((const struct visited *)b)->last;

	return x < y ? 1 : x > y ? -1 : 0;
}

static void limit(struct list *l)
{
	time_t oldest = time(NULL) - VISITED_DAYS * (time_t)86400;

	if (l->n > 1)
		qsort(l->of, l->n, sizeof *l->of, by_last);
	while (l->n > 0 && (l->n > VISITED_MOST || l->of[l->n - 1].last < oldest))
		free_one(&l->of[--l->n]);
}

/** ~/.webdog/<name>, or false if there is no home. */
static bool path_of(const char *name, char *out, size_t size)
{
	const char *home = getenv("HOME");

	return home != NULL && home[0] == '/' && (size_t)snprintf(out, size, "%s/.webdog/%s", home, name) < size;
}

/** Reads the file, leaving out what is not as it should be: anyone may have written it. */
static void read_file(struct list *l)
{
	char path[1024], line[URL_MOST + TITLE_MOST + 100], title[TITLE_MOST + 1];
	time_t now = time(NULL);
	bool whole = true;
	FILE *f;

	l->keep = true;
	if (!path_of("Addresses", path, sizeof path) || (f = fopen(path, "r")) == NULL)
		return;
	if (fgets(line, sizeof line, f) != NULL && strcmp(line, HEADER) == 0) {
		while (l->n < 2 * VISITED_MOST && fgets(line, sizeof line, f) != NULL) {
			char *end = strchr(line, '\n'), *url, *tab, *p;
			bool begun = whole;
			long long last;
			unsigned long visits;
			struct visited *v;

			whole = end != NULL;
			if (!whole || !begun)
				continue;
			*end = '\0';
			if (strcmp(line, "keep 0") == 0) {
				l->keep = false;
				continue;
			}
			last = strtoll(line, &p, 10);
			if (*p != '\t' || last <= 0)
				continue;
			visits = strtoul(p + 1, &p, 10);
			if (*p != '\t' || visits == 0)
				continue;
			url = p + 1;
			tab = strchr(url, '\t');
			if (tab == NULL)
				continue;
			*tab = '\0';
			for (p = url; (unsigned char)*p > 0x20 && *p != 0x7f; p++)
				;
			if (*p != '\0' || strstr(url, "://") == NULL || find(l, url) != NULL)
				continue;
			clean_title(tab + 1, title);
			v = put(l, url, title);
			if (v == NULL)
				break;
			v->last = last > now ? now : (time_t)last;
			v->visits = visits < 1000000 ? visits : 1000000;
		}
	}
	fclose(f);
}

/** Writes the file anew beside the old one, and puts it in its place. */
static bool write_file(const struct list *l)
{
	char path[1024], fresh[1060];
	FILE *f;
	int fd, i;
	bool good;

	if (!path_of("Addresses", path, sizeof path))
		return false;
	snprintf(fresh, sizeof fresh, "%s.%ld", path, (long)getpid());
	unlink(fresh);
	fd = open(fresh, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	f = fdopen(fd, "w");
	if (f == NULL) {
		close(fd);
		unlink(fresh);
		return false;
	}
	fputs(HEADER, f);
	if (!l->keep)
		fputs("keep 0\n", f);
	for (i = 0; i < l->n; i++)
		fprintf(f, "%lld\t%u\t%s\t%s\n", (long long)l->of[i].last, l->of[i].visits, l->of[i].url, l->of[i].title);
	good = !ferror(f) && fflush(f) == 0 && fsync(fd) == 0;
	good = fclose(f) == 0 && good;
	if (good && rename(fresh, path) == 0)
		return true;
	unlink(fresh);
	return false;
}

/** The lock two WebDogs take turns by, on a file of its own as the other is replaced; -1 if it cannot be had. */
static int take_lock(void)
{
	char path[1024];
	int fd, i;

	visited_make_home();
	if (!path_of("Addresses.lock", path, sizeof path))
		return -1;
	fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	for (i = 0; fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0; i++) {
		if (i == 40) {
			close(fd);
			return -1;
		}
		usleep(25000);
	}
	return fd;
}

/* exported, documented in visited.h */
void visited_make_home(void)
{
	char path[1024];

	if (path_of("", path, sizeof path))
		mkdir(path, 0700);
}

static void write_due(void *p)
{
	due = false;
	visited_write();
}

static void changed(void)
{
	if (!due) {
		due = true;
		guit->misc->schedule(WRITE_MS, write_due, NULL);
	}
}

/* exported, documented in visited.h */
void visited_write(void)
{
	struct list now = { .keep = true };
	bool any = cleared || chosen || removed_n > 0;
	int lock, i;

	for (i = 0; i < mine.n && !any; i++)
		any = mine.of[i].fresh > 0 || mine.of[i].retitled;
	if (!any)
		return;
	lock = take_lock();
	if (lock < 0) {
		NSLOG(netsurf, INFO, "the addresses visited are not written: no lock");
		changed();
		return;
	}
	read_file(&now);
	if (chosen)
		now.keep = mine.keep;
	if (cleared || !now.keep)
		empty(&now);
	for (i = 0; i < removed_n; i++) {
		struct visited *v = find(&now, removed[i]);

		if (v != NULL)
			take_out(&now, v);
	}
	for (i = 0; now.keep && i < mine.n; i++) {
		struct visited *m = &mine.of[i], *v;

		if (m->fresh == 0 && !m->retitled)
			continue;
		v = find(&now, m->url);
		if (v == NULL && m->fresh > 0)
			v = put(&now, m->url, m->title);
		if (v == NULL)
			continue;
		v->visits += m->fresh;
		if (m->last > v->last)
			v->last = m->last;
		if (m->retitled && strcmp(v->title, m->title) != 0) {
			char *t = strdup(m->title);

			if (t != NULL) {
				free(v->title);
				v->title = t;
			}
		}
	}
	limit(&now);
	if (write_file(&now)) {
		empty(&mine);
		mine = now;
		while (removed_n > 0)
			free(removed[--removed_n]);
		cleared = chosen = false;
	} else {
		NSLOG(netsurf, INFO, "the addresses visited are not written: %s", strerror(errno));
		empty(&now);
	}
	close(lock);
}

/* exported, documented in visited.h */
void visited_start(bool want)
{
	wanted = want;
	read_file(&mine);
	limit(&mine);
}

/* exported, documented in visited.h */
bool visited_kept(void)
{
	return wanted && mine.keep;
}

/* exported, documented in visited.h */
int visited_count(void)
{
	return mine.n;
}

/* exported, documented in visited.h */
void visited_clear(void)
{
	empty(&mine);
	while (removed_n > 0)
		free(removed[--removed_n]);
	cleared = true;
	visited_write();
}

/* exported, documented in visited.h */
void visited_keep(bool keep)
{
	mine.keep = keep;
	chosen = true;
	if (keep)
		visited_write();
	else
		visited_clear();
}

/* exported, documented in visited.h */
void visited_add(struct nsurl *url, const char *title)
{
	char clean[TITLE_MOST + 1], *s;
	struct visited *v;

	if (!visited_kept() || (s = kept_form(url)) == NULL)
		return;
	clean_title(title, clean);
	v = find(&mine, s);
	if (v == NULL)
		v = put(&mine, s, "");
	if (v != NULL) {
		v->visits++;
		v->fresh++;
		v->last = time(NULL);
		visited_retitle(url, title);
		changed();
	}
	free(s);
}

/* exported, documented in visited.h */
void visited_retitle(struct nsurl *url, const char *title)
{
	char clean[TITLE_MOST + 1], *s, *t;
	struct visited *v;

	if (!visited_kept() || title == NULL)
		return;
	clean_title(title, clean);
	if (clean[0] == '\0' || (s = kept_form(url)) == NULL)
		return;
	v = find(&mine, s);
	/* (A page with no title of its own has its address for one.) */
	if (v != NULL && strcmp(v->title, clean) != 0 && strstr(v->url, clean) == NULL && (t = strdup(clean)) != NULL) {
		free(v->title);
		v->title = t;
		v->retitled = true;
		changed();
	}
	free(s);
}

/* exported, documented in visited.h */
void visited_remove(const char *url)
{
	struct visited *v = find(&mine, url);
	char **more, *s = strdup(url);

	if (v != NULL)
		take_out(&mine, v);
	more = realloc(removed, (removed_n + 1) * sizeof *removed);
	if (more == NULL || s == NULL) {
		free(s);
		if (more != NULL)
			removed = more;
		return;
	}
	removed = more;
	removed[removed_n++] = s;
	changed();
}

/** After "scheme://", and after "www." too. */
static const char *no_scheme(const char *s)
{
	const char *p = strstr(s, "://");

	return p != NULL ? p + 3 : s;
}

static const char *no_www(const char *s)
{
	return strncasecmp(s, "www.", 4) == 0 ? s + 4 : s;
}

/** The place in an address after what was typed, if it begins with it: NULL if not. */
static const char *begins(const char *url, const char *typed, size_t n)
{
	const char *host = no_scheme(url), *bare = no_www(host);

	/* (Typed with a scheme, whichever it is: the host after it.) */
	if (strstr(typed, "://") != NULL) {
		const char *t = no_scheme(typed);

		n -= t - typed;
		typed = t;
		if (n == 0)
			return NULL;
	}
	if (strncasecmp(host, typed, n) == 0)
		return host + n;
	if (strncasecmp(bare, typed, n) == 0)
		return bare + n;
	return NULL;
}

/** Whether each word is somewhere in the address or the title. */
static bool has_words(const struct visited *v, const char *typed)
{
	char word[256];

	for (;;) {
		size_t n;

		typed += strspn(typed, " ");
		if (*typed == '\0')
			return true;
		n = strcspn(typed, " ");
		if (n >= sizeof word)
			return false;
		memcpy(word, typed, n);
		word[n] = '\0';
		if (strcasestr(no_scheme(v->url), word) == NULL && strcasestr(v->title, word) == NULL)
			return false;
		typed += n;
	}
}

/* exported, documented in visited.h */
int visited_match(const char *typed, const struct visited **out, int most, const char **rest)
{
	unsigned long long score[16];
	size_t n;
	int i, found = 0;
	time_t now = time(NULL);

	*rest = NULL;
	if (most > 16)
		most = 16;
	typed += strspn(typed, " ");
	n = strlen(typed);
	if (!visited_kept())
		return 0;
	for (i = 0; i < mine.n; i++) {
		const struct visited *v = &mine.of[i];
		unsigned long long s;
		int at;

		if (begins(v->url, typed, n) != NULL)
			s = 1ull << 40;
		else if (has_words(v, typed))
			s = 0;
		else
			continue;
		/* (Of two that count the same, the shorter address.) */
		s += (unsigned long long)worth(v, now) * (URL_MOST + 1) + URL_MOST - strlen(v->url);
		for (at = found; at > 0 && score[at - 1] < s; at--)
			;
		if (at >= most)
			continue;
		if (found < most)
			found++;
		memmove(&score[at + 1], &score[at], (found - at - 1) * sizeof score[0]);
		memmove(&out[at + 1], &out[at], (found - at - 1) * sizeof out[0]);
		score[at] = s;
		out[at] = v;
	}
	if (found > 0 && n > 0)
		*rest = begins(out[0]->url, typed, n);
	return found;
}
