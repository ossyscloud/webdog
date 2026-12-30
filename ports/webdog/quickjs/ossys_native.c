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
 * Native helpers for ossys.js (the QuickJS-ng back end), as Duktape-style C functions on __ossys:
 *
 *   storageGet(area, key), storageSet(area, key, value), storageRemove(area, key), storageClear(area),
 *   storageKeys(area): localStorage ("local") and sessionStorage ("session"), by the document's
 *   origin, kept in memory for the session (until NetSurf ends);
 *   fetch(method, url, headers, body, callback) -> id, abort(id): a request through NetSurf's fetchers
 *   (libcurl for http and https); the callback gets (status, headers, body ArrayBuffer, url, error).
 *   Any method but CONNECT, TRACE and TRACK. A request to another origin that is not a simple one (a GET,
 *   HEAD or POST with only the safelisted headers) is preceded by a preflight (OPTIONS) unless one allowed
 *   it lately, and its answer is given only if the server allows it (Access-Control-Allow-Origin), with
 *   only the headers CORS exposes;
 *   setLocation(url) -> href: what history.pushState and replaceState change (same origin only);
 *   historyGo(n): the browser window's history, back or forward;
 *   decode(buffer) -> string (UTF-8), encode(string) -> ArrayBuffer, now() -> milliseconds,
 *   random(n) -> ArrayBuffer of n bytes from /dev/urandom (crypto.getRandomValues);
 *   currentScript() -> the classic script element running (document.currentScript), scriptAsync(el,
 *   value?): a script element's force-async flag (its async property);
 *   geometry(el), rects(el), offsetParent(el), viewport(), scrollWindow(x, y), scrollElement(el, x, y),
 *   computedStyle(el): where things are and how they look, from NetSurf's layout (brought up to date
 *   first if the DOM changed: html_layout_now).
 *   ceActive(flags), ceDefined(el): custom elements, once one is defined (NetSurf then calls
 *   __ossys.ceReact as elements that may be custom are put into the tree, taken out or changed);
 *   shadowAttach(host, root): a shadow root joined to its host (html/shadow.c shows it);
 *   shadowAdopted(root, text): its adopted style sheets' text.
 *   inputDetails(type), focused(): the user's input (html/webinput.c): what the input event being
 *   dispatched carries, and the element with the keyboard.
 *   realm(), frameWindow(el), relative(kind, w?), frameList(w?), frameElement(), windowFor(w), windowAlive(w),
 *   navigateWindow(w, url), postMessage(w, json, targetOrigin): the windows of frames and iframes (see
 *   "the windows of frames" below).
 *   srcdoc(markup, base), frameLoaded(): the documents of iframes with no address (about:srcdoc/<n>), and the
 *   load event of a frame's element.
 *   css(what, text): a supports condition or a media query list, decided by libcss as @supports and @media
 *   are (NetSurf calls __ossys.mediaChanged when the page's media change: ossys_native_media_changed).
 *   select(root, keys, after, max): the elements under root that could match selectors (a first sifting for
 *   querySelector and querySelectorAll, below).
 *   worker(op, ...): dedicated workers, each a runtime on a thread of its own, and structured clone
 *   (worker.c, included below).
 *
 * And module scripts: QuickJS's module loader and import(), over the same fetchers (see "module
 * scripts" below), with import maps, for html/script.c (ossys_scripts.h).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

#include <quickjs.h>
#include <nsutils/time.h>

#include "utils/errors.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "netsurf/misc.h"
#include "netsurf/browser_window.h"
#include "desktop/gui_internal.h"
#include "desktop/browser_history.h"
#include "content/fetch.h"
#include "content/llcache.h"
#include "content/hlcache.h"
#include "netsurf/content.h"
#include "html/gradient.h"
#include "html/transform.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_manipulate.h"
#include "html/box_construct.h"
#include "html/shadow.h"
#include "desktop/embed.h"
#include "html/webinput.h"
#include "html/webstate.h"	/* (OSSys element state) */
#include "html/restyle.h"
#include "html/relayout.h"
#include "html/keep.h"
#include "html/html_layer.h"	/* (OSSys painting order) */
#include "html/form_internal.h"	/* (OSSys platform: form submission) */
#include "html/webfont.h"	/* (OSSys platform: document.fonts) */
#include "html/anim.h"	/* (OSSys: Element.animate) */
#include "html/svgstyle.h"	/* (OSSys: inline SVG styled from CSS) */
#include "desktop/scrollbar.h"
#include "desktop/browser_private.h"
#include "desktop/frames.h"	/* (OSSys: a form's target naming an iframe) */
#include "netsurf/window.h"
#include "javascript/js.h"

#include "duktape.h"
#include "dukky.h"
#include "duktape/binding.h"
#include "duktape/private.h"
#include "ossys_native.h"

/* ---- per-thread state -------------------------------------------------- */

struct request;
struct module;
struct graph;
struct strlist { char **s; size_t n; };
struct mapping { char *key, *value; };
struct scope { char *prefix; struct mapping *m; size_t n; };

struct page {
	duk_context *ctx;
	struct browser_window *win;
	struct html_content *htmlc;
	struct request *requests;
	int next_id;
	/* module scripts: the modules fetched (by URL), the graphs being loaded, the context their
	 * imports are found in, and the import map */
	struct module *modules;
	struct graph *graphs;
	int next_graph;
	JSContext *scratch;
	struct strlist *scanning;
	bool check_scheduled;
	struct mapping *imports;
	size_t nimports;
	struct scope *scopes;
	size_t nscopes;
	/* the classic script running (document.currentScript) */
	struct dom_node *current_script;
	/* the time spent bringing the layout up to date for scripts, in the second since the first */
	uint64_t layout_since, layout_spent;
	unsigned layout_more, layout_none, layout_fixed;
	/* (ResizeObserver and IntersectionObserver: looked at after each layout) */
	bool watching, watch_due;
	/* (what was scrolled, whose scroll events are due: elements, and the document) */
	struct dom_node *scrolled[8];
	int nscrolled;
	bool doc_scrolled, scroll_due;
	unsigned watch_took, scroll_took;
	/* custom elements: 1 once one is defined, 2 once a customized built-in is (is=) */
	int ce_flags;
	/* when the user last clicked in the page or pressed a key in it (ms, monotonic; 0 for never) */
	uint64_t activated;
	struct page *next;
};

static struct page *pages;

static struct page *page_of(duk_context *ctx)
{
	for (struct page *p = pages; p != NULL; p = p->next)
		if (p->ctx == ctx) return p;
	return NULL;
}

/* (curl.c: the length of the body of the fetch about to start, when it is bytes; -1 when it is a string.) */
extern size_t ossys_post_len;

#include "blobs.c"

/* The document's URL. */
static nsurl *doc_url(struct page *p)
{
	if (p == NULL || p->htmlc == NULL || p->htmlc->base.llcache == NULL) return NULL;
	return llcache_handle_get_url(p->htmlc->base.llcache);
}

/* "scheme://host[:port]" of a URL (malloc'd), or NULL. */
static char *origin_of(nsurl *u)
{
	char *s = NULL;
	size_t l = 0;
	/* (An object URL's origin is the one it names: blob:<origin>/<id>.) */
	if (u != NULL && strncmp(nsurl_access(u), "blob:", 5) == 0) {
		nsurl *inner = NULL;
		char *o = NULL;
		if (nsurl_create(nsurl_access(u) + 5, &inner) == NSERROR_OK) { o = origin_of(inner); nsurl_unref(inner); }
		return o;
	}
	if (u == NULL || nsurl_get(u, NSURL_SCHEME | NSURL_HOST | NSURL_PORT, &s, &l) != NSERROR_OK) return NULL;
	/* (nsurl_get leaves a "/" after the host: not part of an origin.) */
	while (l > 0 && s[l - 1] == '/') s[--l] = 0;
	return s;
}

/* ---- storage ------------------------------------------------------------ */

struct item { char *area; char *key; char *value; };
static struct item *items;
static size_t nitems, items_cap;

/* "<area> <origin>" for this page, or NULL. */
static char *area_of(duk_context *ctx, const char *area)
{
	char *o = origin_of(doc_url(page_of(ctx)));
	if (o == NULL) return NULL;
	char *a = malloc(strlen(area) + strlen(o) + 2);
	sprintf(a, "%s %s", area, o);
	free(o);
	return a;
}

static struct item *find(const char *area, const char *key)
{
	for (size_t i = 0; i < nitems; i++)
		if (strcmp(items[i].area, area) == 0 && strcmp(items[i].key, key) == 0) return &items[i];
	return NULL;
}

static duk_ret_t n_storage_get(duk_context *ctx)
{
	char *area = area_of(ctx, duk_safe_to_string(ctx, 0));
	struct item *it = area ? find(area, duk_safe_to_string(ctx, 1)) : NULL;
	free(area);
	if (it == NULL) { duk_push_null(ctx); return 1; }
	duk_push_string(ctx, it->value);
	return 1;
}

static duk_ret_t n_storage_set(duk_context *ctx)
{
	char *area = area_of(ctx, duk_safe_to_string(ctx, 0));
	if (area == NULL) return duk_error(ctx, DUK_ERR_ERROR, "SecurityError: storage is not available here");
	const char *key = duk_safe_to_string(ctx, 1), *value = duk_safe_to_string(ctx, 2);
	struct item *it = find(area, key);
	if (it != NULL) {
		free(area);
		free(it->value);
		it->value = strdup(value);
		return 0;
	}
	if (nitems == items_cap) {
		items_cap = items_cap ? items_cap * 2 : 64;
		items = realloc(items, items_cap * sizeof *items);
	}
	items[nitems++] = (struct item){ area, strdup(key), strdup(value) };
	return 0;
}

static void drop(size_t i)
{
	free(items[i].area);
	free(items[i].key);
	free(items[i].value);
	items[i] = items[--nitems];
}

static duk_ret_t n_storage_remove(duk_context *ctx)
{
	char *area = area_of(ctx, duk_safe_to_string(ctx, 0));
	if (area == NULL) return 0;
	struct item *it = find(area, duk_safe_to_string(ctx, 1));
	if (it != NULL) drop(it - items);
	free(area);
	return 0;
}

static duk_ret_t n_storage_clear(duk_context *ctx)
{
	char *area = area_of(ctx, duk_safe_to_string(ctx, 0));
	if (area == NULL) return 0;
	for (size_t i = nitems; i-- > 0;)
		if (strcmp(items[i].area, area) == 0) drop(i);
	free(area);
	return 0;
}

static duk_ret_t n_storage_keys(duk_context *ctx)
{
	char *area = area_of(ctx, duk_safe_to_string(ctx, 0));
	duk_push_array(ctx);
	if (area == NULL) return 1;
	/* (In the order they were set: drop() moves the last one into a gap, so sort by nothing
	 * more than that; pages read keys by index rarely, and only need them stable.) */
	duk_uarridx_t n = 0;
	for (size_t i = 0; i < nitems; i++) {
		if (strcmp(items[i].area, area) != 0) continue;
		duk_push_string(ctx, items[i].key);
		duk_put_prop_index(ctx, -2, n++);
	}
	free(area);
	return 1;
}

/* ---- requests ----------------------------------------------------------- */

struct request {
	struct page *page;
	int id;
	struct fetch *f;
	JSValue callback;
	nsurl *url;
	char *method;
	char *body;
	size_t blen; /* the body's length, when it is bytes (an ArrayBuffer) and not text */
	bool binary;
	char **headers;
	char *origin; /* the document's, when the request is to another */
	/* what the request says of itself (Sec-Fetch-Dest and -Mode), and how far the page is from the URLs it has had */
	const char *dest, *mode;
	unsigned site;
	char *head; /* the headers received, a line each */
	size_t head_len;
	uint8_t *data;
	size_t len, cap;
	int redirects;
	bool done;
	/* a request to another origin that needs a preflight: the OPTIONS request is being made, and the
	 * names of the headers it asks for (lowercase, sorted, joined by commas) */
	bool preflight;
	/* a no-cors request to another origin: its response is opaque (no status, headers or body for the page) */
	bool opaque;
	char *asked_headers;
	/* a request of NetSurf's own (a module's script): what is called instead of a callback */
	void (*finished)(struct request *r, long status, const char *error);
	void *pw;
	struct request *next;
};

/* What a request holds, but its callback (a request no longer on its page's list). */
static void request_release(struct request *r)
{
	if (r->f != NULL) fetch_abort(r->f);
	if (r->headers != NULL) {
		for (char **h = r->headers; *h != NULL; h++) free(*h);
		free(r->headers);
	}
	if (r->url != NULL) nsurl_unref(r->url);
	free(r->method);
	free(r->body);
	free(r->origin);
	free(r->asked_headers);
	free(r->head);
	free(r->data);
	free(r);
}

static void request_free(struct request *r)
{
	struct page *p = r->page;
	for (struct request **q = &p->requests; *q != NULL; q = &(*q)->next)
		if (*q == r) { *q = r->next; break; }
	JS_FreeValue(duk_quickjs_context(p->ctx), r->callback);
	request_release(r);
}

/* Calls the request's callback (status, headers, body, url, error) and forgets the request. */
static void deliver(struct request *r, long status, const char *error)
{
	duk_context *ctx = r->page->ctx;
	JSContext *qc = duk_quickjs_context(ctx);
	if (r->finished != NULL) {
		/* (Taken off the page's list first: what it calls may close the page.) */
		struct page *p = r->page;
		for (struct request **q = &p->requests; *q != NULL; q = &(*q)->next)
			if (*q == r) { *q = r->next; break; }
		r->done = true;
		r->f = NULL;
		r->finished(r, status, error);
		request_release(r);
		return;
	}
	duk_quickjs_push(ctx, JS_DupValue(qc, r->callback));
	duk_push_int(ctx, (duk_int_t)status);
	duk_push_lstring(ctx, r->head ? r->head : "", r->head_len);
	duk_quickjs_push(ctx, error ? JS_NULL : JS_NewArrayBufferCopy(qc, r->data ? r->data : (uint8_t *)"", r->len));
	duk_push_string(ctx, r->url ? nsurl_access(r->url) : "");
	if (error) duk_push_string(ctx, error); else duk_push_null(ctx);
	r->done = true;
	r->f = NULL;
	(void)dukky_pcall(ctx, 5, true);
	duk_pop(ctx);
	/* (Unless the callback's page was closed meanwhile, which forgot its requests.) */
	struct page *p = page_of(ctx);
	for (struct request *q = p ? p->requests : NULL; q != NULL; q = q->next)
		if (q == r) { request_free(r); break; }
}

/* The value of a received header (malloc'd), or NULL. */
static char *header_value(struct request *r, const char *name)
{
	size_t nl = strlen(name);
	const char *s = r->head;
	if (s == NULL) return NULL;
	while (*s) {
		const char *e = strchr(s, '\n');
		size_t l = e ? (size_t)(e - s) : strlen(s);
		if (l > nl && strncasecmp(s, name, nl) == 0 && s[nl] == ':') {
			const char *v = s + nl + 1;
			while (*v == ' ' || *v == '\t') v++;
			size_t vl = l - (v - s);
			while (vl > 0 && (v[vl - 1] == '\r' || v[vl - 1] == ' ')) vl--;
			return strndup(v, vl);
		}
		s += l + (e ? 1 : 0);
	}
	return NULL;
}

static nserror request_start(struct request *r);
static const char *preflight_answer(struct request *r, long status);
static void exposed_only(struct request *r);

static void restart(void *pw)
{
	struct request *r = pw;
	if (request_start(r) != NSERROR_OK) deliver(r, 0, "the request could not be made");
}

static void request_callback(const fetch_msg *msg, void *pw)
{
	struct request *r = pw;
	switch (msg->type) {
	case FETCH_HEADER: {
		const uint8_t *b = msg->data.header_or_data.buf;
		size_t l = msg->data.header_or_data.len;
		while (l > 0 && (b[l - 1] == '\n' || b[l - 1] == '\r')) l--;
		/* (A new status line starts the headers afresh: after a 100 Continue, for one.) */
		if (l >= 5 && strncmp((const char *)b, "HTTP/", 5) == 0) { r->head_len = 0; break; }
		r->head = realloc(r->head, r->head_len + l + 2);
		memcpy(r->head + r->head_len, b, l);
		r->head_len += l;
		r->head[r->head_len++] = '\n';
		r->head[r->head_len] = 0;
		break;
	}
	case FETCH_DATA: {
		size_t l = msg->data.header_or_data.len;
		if (r->len + l > r->cap) {
			r->cap = (r->len + l) * 2;
			r->data = realloc(r->data, r->cap);
		}
		memcpy(r->data + r->len, msg->data.header_or_data.buf, l);
		r->len += l;
		break;
	}
	case FETCH_FINISHED: {
		long status = fetch_http_code(r->f);
		if (status == 0) status = 200; /* (file: and data:) */
		if (r->preflight) {
			const char *why = preflight_answer(r, status);
			if (why != NULL) { deliver(r, 0, why); break; }
			/* (Allowed: now the request itself.) */
			r->preflight = false;
			r->f = NULL;
			r->len = 0;
			r->head_len = 0;
			guit->misc->schedule(0, restart, r);
			break;
		}
		if (r->opaque) {
			/* (An opaque response: status 0 and nothing else.) */
			r->head_len = 0;
			if (r->head != NULL) r->head[0] = 0;
			r->len = 0;
			deliver(r, 0, NULL);
			break;
		}
		if (r->origin != NULL) {
			char *allow = header_value(r, "Access-Control-Allow-Origin");
			bool ok = allow != NULL && (strcmp(allow, "*") == 0 || strcmp(allow, r->origin) == 0);
			free(allow);
			if (!ok) { deliver(r, 0, "the server does not allow this page to read it (CORS)"); break; }
			exposed_only(r);
		}
		deliver(r, status, NULL);
		break;
	}
	case FETCH_REDIRECT: {
		nsurl *to = NULL;
		if (r->preflight) {
			deliver(r, 0, "the server redirected the preflight request (CORS)");
			break;
		}
		if (++r->redirects > 10 || nsurl_join(r->url, msg->data.redirect, &to) != NSERROR_OK) {
			deliver(r, 0, "too many redirections");
			break;
		}
		long code = fetch_http_code(r->f);
		/* (Once a URL of the chain is farther from the page, the request stays so.) */
		nsurl *from = doc_url(r->page);
		if (from != NULL) {
			unsigned site = llcache_site_of(to, from);
			if (site > r->site) r->site = site;
		}
		nsurl_unref(r->url);
		r->url = to;
		r->f = NULL;
		r->len = 0;
		r->head_len = 0;
		/* (As browsers: a 303 makes any request but HEAD a GET, a 301 or 302 a POST.) */
		if ((code == 303 && strcmp(r->method, "HEAD") != 0) ||
		    ((code == 301 || code == 302) && strcmp(r->method, "POST") == 0)) {
			free(r->body);
			r->body = NULL;
			r->binary = false;
			free(r->method);
			r->method = strdup("GET");
		}
		guit->misc->schedule(0, restart, r);
		break;
	}
	case FETCH_ERROR:
	case FETCH_TIMEDOUT:
	case FETCH_AUTH:
	case FETCH_CERT_ERR:
	case FETCH_SSL_ERR:
		deliver(r, 0, msg->type == FETCH_ERROR && msg->data.error ? msg->data.error : "the request failed");
		break;
	default:
		break;
	}
}

/* Whether a method sends a body. */
static bool has_body(const char *method)
{
	return strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0 && strcmp(method, "OPTIONS") != 0;
}

static bool header_named(const char *h, const char *name)
{
	size_t l = strlen(name);
	return strncasecmp(h, name, l) == 0 && h[l] == ':';
}

/* A header a page may not set (Fetch's forbidden request headers; those that name the request's own, Sec- ones and
 * Proxy- ones, among them): ignored, as a browser does. Cookie and its kin, Host, Origin, Referer and what this
 * program uses for itself were never taken. */
static bool forbidden_header(const char *h)
{
	static const char *const names[] = { "Accept-Charset", "Accept-Encoding", "Access-Control-Request-Headers",
		"Access-Control-Request-Method", "Connection", "Content-Length", "Cookie", "Cookie2", "Date", "DNT", "Expect",
		"Host", "Keep-Alive", "Origin", "Referer", "Set-Cookie", "TE", "Trailer", "Transfer-Encoding", "Upgrade", "Via" };
	if (strncasecmp(h, "Sec-", 4) == 0 || strncasecmp(h, "Proxy-", 6) == 0 || strncasecmp(h, "X-NetSurf-", 10) == 0 ||
	    strncasecmp(h, "Access-Control-", 15) == 0)
		return true;
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) if (header_named(h, names[i])) return true;
	return false;
}

/* The line a program's own request carries to say what it is for ("X-NetSurf-Fetch: dest=script; mode=cors"): a
 * destination and a mode it names, if they are ones Fetch has. */
static void request_kind(struct request *r, const char *line)
{
	static const char *const dests[] = { "empty", "script", "worker", "style", "image", "font" };
	static const char *const modes[] = { "cors", "no-cors", "same-origin" };
	for (const char *s = line + 16; *s; ) {
		while (*s == ' ' || *s == ';') s++;
		const char *e = s;
		while (*e && *e != ';') e++;
		if (strncmp(s, "dest=", 5) == 0) {
			for (size_t i = 0; i < sizeof dests / sizeof dests[0]; i++)
				if (strlen(dests[i]) == (size_t)(e - s - 5) && strncmp(s + 5, dests[i], e - s - 5) == 0) r->dest = dests[i];
		} else if (strncmp(s, "mode=", 5) == 0) {
			for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++)
				if (strlen(modes[i]) == (size_t)(e - s - 5) && strncmp(s + 5, modes[i], e - s - 5) == 0) r->mode = modes[i];
		}
		s = e;
	}
}

static nserror request_start(struct request *r)
{
	nsurl *ref = doc_url(r->page);
	/* The headers sent: for a preflight, the Origin and what is asked; else the request's own. A method other
	 * than GET and POST is named to the fetcher by X-NetSurf-Method, which it does not send. A body with no
	 * Content-Type of the page's is sent with none (libcurl would say it is a form's). */
	size_t n = 0;
	while (r->headers[n] != NULL) n++;
	const char **h = calloc(n + 9, sizeof *h);
	char method_line[64], asked_method[64], *asked = NULL, *meta[4];
	int nmeta;
	size_t k = 0;
	const char *method = r->preflight ? "OPTIONS" : r->method;
	const char *body = NULL;
	if (r->preflight) {
		for (size_t i = 0; i < n; i++) if (header_named(r->headers[i], "Origin")) h[k++] = r->headers[i];
		snprintf(asked_method, sizeof asked_method, "Access-Control-Request-Method: %s", r->method);
		h[k++] = asked_method;
		if (r->asked_headers != NULL && r->asked_headers[0] != 0) {
			asked = malloc(strlen(r->asked_headers) + 34);
			sprintf(asked, "Access-Control-Request-Headers: %s", r->asked_headers);
			h[k++] = asked;
		}
	} else {
		bool typed = false;
		for (size_t i = 0; i < n; i++) { h[k++] = r->headers[i]; if (header_named(r->headers[i], "Content-Type")) typed = true; }
		/* (POST, PUT and PATCH always send one, empty if need be; other methods only one they were given.) */
		body = r->body;
		if (body == NULL && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0)) body = "";
		if (body != NULL && !typed) h[k++] = "Content-Type:";
	}
	if (strcmp(method, "GET") != 0 && strcmp(method, "POST") != 0) {
		snprintf(method_line, sizeof method_line, "X-NetSurf-Method: %s", method);
		h[k++] = method_line;
	}
	/* (What the request is, as the Fetch Metadata headers say: a preflight is a request for nothing in particular.) */
	nmeta = llcache_fetch_metadata(r->url, ref, r->site, r->preflight ? "empty" : r->dest, r->preflight ? "cors" : r->mode, false, meta);
	for (int i = 0; i < nmeta; i++) h[k++] = meta[i];
	h[k] = NULL;
	/* (A body of bytes: curl.c is told its length, since it may hold zeros.) */
	ossys_post_len = r->binary && body == r->body ? r->blen : (size_t)-1;
	nserror e = fetch_start(r->url, ref, request_callback, r, false, body, NULL, r->origin == NULL, false, h, &r->f);
	ossys_post_len = (size_t)-1;
	free(asked);
	for (int i = 0; i < nmeta; i++) free(meta[i]);
	free(h);
	return e;
}

static bool simple_type(const char *v)
{
	return strncasecmp(v, "text/plain", 10) == 0 || strncasecmp(v, "application/x-www-form-urlencoded", 33) == 0 ||
		strncasecmp(v, "multipart/form-data", 19) == 0;
}

/* ---- CORS preflight -------------------------------------------------------- */

/* What preflights allowed, by the page's origin and the URL, for as long as the server said
 * (Access-Control-Max-Age; 5 seconds if it said nothing, 2 hours at most). */
struct allowed { char *origin, *url, *methods, *headers; uint64_t until; };
static struct allowed *allowed;
static size_t nallowed;

/* Whether a comma-separated list (as a server gives it) has a name, or "*". */
static bool listed(const char *list, const char *name, bool star)
{
	size_t nl = strlen(name);
	for (const char *s = list; s != NULL && *s;) {
		while (*s == ' ' || *s == '\t' || *s == ',') s++;
		const char *e = s;
		while (*e && *e != ',') e++;
		const char *t = e;
		while (t > s && (t[-1] == ' ' || t[-1] == '\t')) t--;
		if ((size_t)(t - s) == nl && strncasecmp(s, name, nl) == 0) return true;
		if (star && t - s == 1 && *s == '*') return true;
		s = e;
	}
	return false;
}

/* Whether a method and these header names (comma-separated) are allowed by a list's methods and headers. */
static bool allows(const char *methods, const char *headers, const char *method, const char *asked)
{
	if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0 && strcmp(method, "POST") != 0 && !listed(methods, method, true))
		return false;
	for (const char *s = asked; s != NULL && *s;) {
		const char *e = strchr(s, ',');
		size_t l = e ? (size_t)(e - s) : strlen(s);
		char name[128];
		if (l >= sizeof name) return false;
		memcpy(name, s, l);
		name[l] = 0;
		if (!listed(headers, name, true)) return false;
		s = e ? e + 1 : NULL;
	}
	return true;
}

static bool preflight_cached(struct request *r)
{
	uint64_t now;
	nsu_getmonotonic_ms(&now);
	const char *url = nsurl_access(r->url);
	for (size_t i = 0; i < nallowed; i++) {
		struct allowed *a = &allowed[i];
		if (a->until < now || strcmp(a->origin, r->origin) != 0 || strcmp(a->url, url) != 0) continue;
		if (allows(a->methods, a->headers, r->method, r->asked_headers)) return true;
	}
	return false;
}

/* Judges a preflight's answer: NULL if the request may be made (and notes that), else why not. */
static const char *preflight_answer(struct request *r, long status)
{
	if (status < 200 || status > 299) return "the server refused the preflight request (CORS)";
	char *origin = header_value(r, "Access-Control-Allow-Origin");
	bool ok = origin != NULL && (strcmp(origin, "*") == 0 || strcmp(origin, r->origin) == 0);
	free(origin);
	if (!ok) return "the server does not allow this page to send this request (CORS)";
	char *methods = header_value(r, "Access-Control-Allow-Methods");
	char *headers = header_value(r, "Access-Control-Allow-Headers");
	char *age = header_value(r, "Access-Control-Max-Age");
	const char *why = NULL;
	if (!allows(methods ? methods : "", headers ? headers : "", r->method, r->asked_headers))
		why = methods != NULL && !listed(methods, r->method, true) && strcmp(r->method, "GET") != 0 && strcmp(r->method, "HEAD") != 0 && strcmp(r->method, "POST") != 0
			? "the server does not allow this method from this page (CORS)"
			: "the server does not allow these headers from this page (CORS)";
	if (why == NULL) {
		long secs = age != NULL ? strtol(age, NULL, 10) : 5;
		if (secs > 7200) secs = 7200;
		if (secs > 0) {
			uint64_t now;
			nsu_getmonotonic_ms(&now);
			/* (The oldest of 64 goes for a new one.) */
			if (nallowed == 64) {
				free(allowed[0].origin); free(allowed[0].url); free(allowed[0].methods); free(allowed[0].headers);
				memmove(allowed, allowed + 1, --nallowed * sizeof *allowed);
			}
			allowed = realloc(allowed, (nallowed + 1) * sizeof *allowed);
			allowed[nallowed++] = (struct allowed){ strdup(r->origin), strdup(nsurl_access(r->url)), strdup(methods ? methods : ""),
				strdup(headers ? headers : ""), now + (uint64_t)secs * 1000 };
		}
	}
	free(methods);
	free(headers);
	free(age);
	return why;
}

/* An answer from another origin shows the page only the headers CORS lets it read: the safelisted ones and
 * those in Access-Control-Expose-Headers. */
static void exposed_only(struct request *r)
{
	static const char *const safe[] = { "Cache-Control", "Content-Language", "Content-Length", "Content-Type", "Expires", "Last-Modified", "Pragma" };
	char *expose = header_value(r, "Access-Control-Expose-Headers");
	if (r->head == NULL || (expose != NULL && strcmp(expose, "*") == 0)) { free(expose); return; }
	size_t at = 0;
	for (char *s = r->head; *s;) {
		char *e = strchr(s, '\n');
		size_t l = e ? (size_t)(e - s) + 1 : strlen(s);
		char *colon = memchr(s, ':', l);
		bool keep = false;
		if (colon != NULL) {
			char name[128];
			size_t nl = colon - s;
			if (nl < sizeof name) {
				memcpy(name, s, nl);
				name[nl] = 0;
				for (size_t i = 0; i < sizeof safe / sizeof safe[0] && !keep; i++) keep = strcasecmp(name, safe[i]) == 0;
				if (!keep && expose != NULL) keep = listed(expose, name, false);
			}
		}
		if (keep) { memmove(r->head + at, s, l); at += l; }
		s += l;
	}
	r->head[at] = 0;
	r->head_len = at;
	free(expose);
}

/* Whether a request header is one a page may send to another origin without a preflight. */
static bool safelisted(const char *h)
{
	if (header_named(h, "Content-Type")) { const char *v = h + 13; while (*v == ' ') v++; return simple_type(v); }
	return header_named(h, "Accept") || header_named(h, "Accept-Language") || header_named(h, "Content-Language");
}

static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static duk_ret_t n_fetch(duk_context *ctx)
{
	/* method, url, headers (an array of "Name: value"), body (string or null), callback */
	struct page *p = page_of(ctx);
	if (p == NULL) return duk_error(ctx, DUK_ERR_ERROR, "no page");
	/* (A method: a token; the six browsers know are put in capitals, others kept as they are.) */
	const char *given = duk_safe_to_string(ctx, 0);
	char method[32];
	size_t ml = strlen(given);
	if (ml == 0 || ml >= sizeof method || strspn(given, "!#$%&'*+-.^_`|~0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != ml)
		return duk_error(ctx, DUK_ERR_TYPE_ERROR, "'%s' is not a valid HTTP method", given);
	strcpy(method, given);
	static const char *const known[] = { "DELETE", "GET", "HEAD", "OPTIONS", "POST", "PUT" };
	for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) if (strcasecmp(method, known[i]) == 0) strcpy(method, known[i]);
	if (strcasecmp(method, "CONNECT") == 0 || strcasecmp(method, "TRACE") == 0 || strcasecmp(method, "TRACK") == 0)
		return duk_error(ctx, DUK_ERR_ERROR, "SecurityError: '%s' HTTP method is unsupported", method);
	nsurl *base = p->htmlc != NULL && p->htmlc->base_url != NULL ? p->htmlc->base_url : doc_url(p);
	nsurl *url = NULL;
	if (base == NULL || nsurl_join(base, duk_safe_to_string(ctx, 1), &url) != NSERROR_OK)
		return duk_error(ctx, DUK_ERR_TYPE_ERROR, "invalid URL");
	struct request *r = calloc(1, sizeof *r);
	r->page = p;
	r->id = ++p->next_id;
	r->url = url;
	r->method = strdup(method);
	if (!duk_is_null(ctx, 3) && !duk_is_undefined(ctx, 3) && has_body(method)) {
		/* (An ArrayBuffer is bytes, kept with its length; anything else is text.) */
		JSContext *qc = duk_quickjs_context(ctx);
		JSValue bv = duk_quickjs_value(ctx, 3);
		size_t bl = 0;
		uint8_t *bp = JS_IsObject(bv) ? JS_GetArrayBuffer(qc, &bl, bv) : NULL;
		if (bp != NULL) {
			r->body = malloc(bl + 1);
			memcpy(r->body, bp, bl);
			r->body[bl] = 0;
			r->blen = bl;
			r->binary = true;
		} else {
			if (JS_IsObject(bv)) JS_FreeValue(qc, JS_GetException(qc));
			r->body = strdup(duk_safe_to_string(ctx, 3));
		}
	}
	duk_size_t nh = duk_get_length(ctx, 2);
	r->headers = calloc(nh + 1, sizeof(char *));
	bool simple = strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0 || strcmp(method, "POST") == 0;
	char *names[64];
	size_t nnames = 0;
	for (duk_size_t i = 0, k = 0; i < nh; i++) {
		duk_get_prop_index(ctx, 2, i);
		const char *h = duk_safe_to_string(ctx, -1);
		/* (Never a header that would let a page change what NetSurf says of itself or its cookies, nor one
		 * that names the method to the fetcher; the one that says what a request is for is read.) */
		if (header_named(h, "X-NetSurf-Fetch")) request_kind(r, h);
		if (!forbidden_header(h) && strchr(h, '\n') == NULL && strchr(h, '\r') == NULL) {
			r->headers[k++] = strdup(h);
			if (!safelisted(h)) {
				simple = false;
				const char *colon = strchr(h, ':');
				if (colon != NULL && nnames < sizeof names / sizeof names[0]) {
					char *name = strndup(h, colon - h);
					for (char *c = name; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 'a' - 'A';
					names[nnames++] = name;
				}
			}
		}
		duk_pop(ctx);
	}
	r->callback = JS_DupValue(duk_quickjs_context(ctx), duk_quickjs_value(ctx, 4));
	nsurl *doc = doc_url(p);
	if (r->dest == NULL) r->dest = "empty";
	if (r->mode == NULL) r->mode = "cors";
	if (doc != NULL) r->site = llcache_site_of(url, doc);
	if (doc != NULL && !nsurl_compare(doc, url, NSURL_SCHEME | NSURL_HOST | NSURL_PORT)) {
		r->origin = origin_of(doc);
		if (r->origin == NULL) r->origin = strdup("null");
		/* (A no-cors request is sent as it is, and its response is not shown to the page: nothing is asked
		 * first, and a GET or HEAD carries no Origin, as in browsers.) */
		r->opaque = strcmp(r->mode, "no-cors") == 0;
		if (!simple && !r->opaque) {
			/* (A request a page may not send to another origin unasked: the server is asked first,
			 * with an OPTIONS request, unless it said yes to it lately.) */
			qsort(names, nnames, sizeof names[0], cmp_names);
			size_t len = 1;
			for (size_t i = 0; i < nnames; i++) len += strlen(names[i]) + 1;
			r->asked_headers = calloc(1, len);
			for (size_t i = 0; i < nnames; i++) {
				if (i > 0 && strcmp(names[i], names[i - 1]) == 0) continue;
				if (r->asked_headers[0]) strcat(r->asked_headers, ",");
				strcat(r->asked_headers, names[i]);
			}
			r->preflight = !preflight_cached(r);
		}
		/* (And an Origin header, as browsers send.) */
		if (!r->opaque || !(strcmp(r->method, "GET") == 0 || strcmp(r->method, "HEAD") == 0)) {
			size_t k = 0;
			while (r->headers[k] != NULL) k++;
			r->headers = realloc(r->headers, (k + 2) * sizeof(char *));
			r->headers[k] = malloc(strlen(r->origin) + 9);
			sprintf(r->headers[k], "Origin: %s", r->origin);
			r->headers[k + 1] = NULL;
		}
	}
	for (size_t i = 0; i < nnames; i++) free(names[i]);
	r->next = p->requests;
	p->requests = r;
	if (request_start(r) != NSERROR_OK) {
		request_free(r);
		return duk_error(ctx, DUK_ERR_ERROR, "NetworkError: the request could not be made");
	}
	duk_push_int(ctx, r->id);
	return 1;
}

static duk_ret_t n_abort(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int id = duk_to_int(ctx, 0);
	for (struct request *r = p ? p->requests : NULL; r != NULL; r = r->next)
		if (r->id == id && !r->done) { guit->misc->schedule(-1, restart, r); request_free(r); break; }
	return 0;
}

/* ---- fonts (document.fonts) ------------------------------------------------- */

/* fonts(0, family, weight, italic, start): the state of the document's face for a family (webfont.h's
 * HTML_WEBFONT_*; a font is coming while the document cannot have web fonts yet); fonts(1): how many faces are
 * coming, -1 before the page's first layout (fonts are asked for as text is laid out), -2 before the document can
 * have web fonts; fonts(2, family, weightLo, weightHi, italic, display, url...): a FontFace a
 * script made, its number (display as css_font_display); fonts(3, id, start): that face's state; fonts(4, id): it
 * is let go; fonts(5, id, in): it is put in the document's set, or taken out. */
static duk_ret_t n_fonts(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int op = duk_to_int(ctx, 0);
	struct html_content *h = p != NULL ? p->htmlc : NULL;
	if (h == NULL) { duk_push_int(ctx, op == 1 ? -2 : 0); return 1; }
	/* (Before the document can have web fonts, a font is coming and nothing can be made.) */
	if (op != 1 && html_webfont_loading(h) < 0) { duk_push_int(ctx, op == 0 || op == 3 ? HTML_WEBFONT_LOADING : 0); return 1; }
	switch (op) {
	case 0:
		duk_push_int(ctx, html_webfont_query(h, duk_safe_to_string(ctx, 1), duk_to_int(ctx, 2),
				duk_to_boolean(ctx, 3), duk_to_boolean(ctx, 4)));
		return 1;
	case 1: {
		int n = html_webfont_loading(h);
		duk_push_int(ctx, n < 0 ? -2 : !h->had_initial_layout ? -1 : n);
		return 1;
	}
	case 2: {
		const char *urls[4];
		unsigned int n = 0;
		for (int i = 6; i < duk_get_top(ctx) && n < 4; i++) urls[n++] = duk_safe_to_string(ctx, i);
		duk_push_uint(ctx, html_webfont_add(h, duk_safe_to_string(ctx, 1), duk_to_int(ctx, 2), duk_to_int(ctx, 3),
				duk_to_boolean(ctx, 4), duk_to_int(ctx, 5), urls, n));
		return 1;
	}
	case 3:
		duk_push_int(ctx, html_webfont_face(h, duk_to_uint(ctx, 1), duk_to_boolean(ctx, 2)));
		return 1;
	case 4:
		html_webfont_remove(h, duk_to_uint(ctx, 1));
		return 0;
	case 5:
		html_webfont_in_set(h, duk_to_uint(ctx, 1), duk_to_boolean(ctx, 2));
		return 0;
	}
	return 0;
}

/* ---- location and history ------------------------------------------------ */

static duk_ret_t n_set_location(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	nsurl *doc = doc_url(p), *to = NULL;
	/* The Location object's URL is the one shown to scripts: change it. */
	duk_push_global_object(ctx);
	duk_get_prop_string(ctx, -1, "location");
	duk_get_prop_string(ctx, -1, PRIVATE_MAGIC);
	location_private_t *loc = duk_get_pointer(ctx, -1);
	duk_pop_3(ctx);
	nsurl *now = loc != NULL ? loc->url : doc;
	if (now == NULL || nsurl_join(now, duk_safe_to_string(ctx, 0), &to) != NSERROR_OK)
		return duk_error(ctx, DUK_ERR_TYPE_ERROR, "invalid URL");
	if (!nsurl_compare(now, to, NSURL_SCHEME | NSURL_HOST | NSURL_PORT)) {
		nsurl_unref(to);
		return duk_error(ctx, DUK_ERR_ERROR, "SecurityError: the history may only hold URLs of the page's own origin");
	}
	if (loc != NULL) {
		nsurl_unref(loc->url);
		loc->url = to;
	} else {
		nsurl_unref(to);
	}
	duk_push_string(ctx, nsurl_access(loc != NULL ? loc->url : now));
	return 1;
}

static struct page *page_of_bw(struct browser_window *bw);

/* A Back or Forward of the window's that is within the page. */
static void in_page_go(struct browser_window *bw, int by)
{
	struct page *p = page_of_bw(bw);
	if (p == NULL) return;
	duk_context *ctx = p->ctx;
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "historyMove");
	duk_push_int(ctx, by);
	dukky_pcall(ctx, 1, now);
	duk_pop_2(ctx);
}

/* historyAt(back, forward) -> whether it is the page the window shows: the address location has now goes in the
 * address bar, and the window's Back and Forward go to the page's own entries first, of which there are so many. */
static duk_ret_t n_history_at(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	bool shown = p != NULL && p->win != NULL && p->win->parent == NULL && p->htmlc != NULL &&
			p->win->current_content != NULL && content_get_type(p->win->current_content) == CONTENT_HTML &&
			(struct html_content *)hlcache_handle_get_content(p->win->current_content) == p->htmlc;
	if (shown) {
		duk_push_global_object(ctx);
		duk_get_prop_string(ctx, -1, "location");
		duk_get_prop_string(ctx, -1, PRIVATE_MAGIC);
		location_private_t *loc = duk_get_pointer(ctx, -1);
		duk_pop_3(ctx);
		if (loc != NULL && loc->url != NULL)
			browser_window_in_page(p->win, loc->url, duk_to_int(ctx, 0), duk_to_int(ctx, 1), in_page_go);
	}
	duk_push_boolean(ctx, shown);
	return 1;
}

static duk_ret_t n_history_go(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int n = duk_to_int(ctx, 0);
	if (p == NULL || p->win == NULL) return 0;
	if (n < 0 && browser_window_history_back_available(p->win)) browser_window_history_back(p->win, false);
	else if (n > 0 && browser_window_history_forward_available(p->win)) browser_window_history_forward(p->win, false);
	return 0;
}

/* download(url, name): a link with the download attribute is followed (script clicked it): the page's file is
 * saved, not shown, under the name given if the address is of an object URL. */
static duk_ret_t n_download(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	if (p == NULL || p->win == NULL) return 0;
	nsurl *base = p->htmlc != NULL && p->htmlc->base_url != NULL ? p->htmlc->base_url : doc_url(p), *url = NULL;
	if (base == NULL || nsurl_join(base, duk_safe_to_string(ctx, 0), &url) != NSERROR_OK) return 0;
	const char *name = duk_safe_to_string(ctx, 1);
	if (name[0] != 0) ossys_blob_download_name(nsurl_access(url), name);
	browser_window_navigate(p->win, url, doc_url(p), BW_NAVIGATE_DOWNLOAD, NULL, NULL, NULL);
	nsurl_unref(url);
	return 0;
}

/* ---- small things -------------------------------------------------------- */

static duk_ret_t n_decode(duk_context *ctx)
{
	JSContext *qc = duk_quickjs_context(ctx);
	size_t len = 0;
	uint8_t *b = JS_GetArrayBuffer(qc, &len, duk_quickjs_value(ctx, 0));
	if (b == NULL) { JS_FreeValue(qc, JS_GetException(qc)); duk_push_lstring(ctx, "", 0); return 1; }
	/* (UTF-8, a byte-order mark taken off.) */
	if (len >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) { b += 3; len -= 3; }
	duk_quickjs_push(ctx, JS_NewStringLen(qc, (const char *)b, len));
	return 1;
}

static duk_ret_t n_encode(duk_context *ctx)
{
	JSContext *qc = duk_quickjs_context(ctx);
	duk_size_t len = 0;
	const char *s = duk_safe_to_lstring(ctx, 0, &len);
	duk_quickjs_push(ctx, JS_NewArrayBufferCopy(qc, (const uint8_t *)s, len));
	return 1;
}

static duk_ret_t n_random(duk_context *ctx)
{
	JSContext *qc = duk_quickjs_context(ctx);
	int n = duk_to_int(ctx, 0);
	uint8_t buf[65536];
	if (n < 0) n = 0;
	if (n > (int)sizeof buf) n = sizeof buf;
	FILE *f = fopen("/dev/urandom", "rb");
	if (f == NULL || fread(buf, 1, n, f) != (size_t)n) {
		if (f != NULL) fclose(f);
		return duk_error(ctx, DUK_ERR_ERROR, "no random numbers to be had");
	}
	fclose(f);
	duk_quickjs_push(ctx, JS_NewArrayBufferCopy(qc, buf, n));
	return 1;
}

static duk_ret_t n_now(duk_context *ctx)
{
	uint64_t ms = 0;
	nsu_getmonotonic_ms(&ms);
	duk_push_number(ctx, (double)ms);
	return 1;
}

/* ---- module scripts -------------------------------------------------------- */

/* A module script's graph (the module and every module it imports, at any depth) is fetched whole
 * before it runs, through NetSurf's fetchers as fetch() is (same origin, or allowed by CORS; a
 * JavaScript type of content is required). QuickJS's loader is synchronous, and a module's imports
 * are resolved when it is compiled; so what each module imports is found by compiling it first in
 * a scratch context of the same runtime, where every import is answered by an empty module and the
 * normalizer notes the URLs asked for. The bytecode compiled there is kept, and the page's own
 * context reads it when the module is loaded for running: each module is compiled once. QuickJS
 * keeps a context's modules by name (the URL), so each is evaluated once per page.
 *
 * html/script.c asks for a graph (ossys_module_script), is told when it is complete, and runs it
 * in its place among the page's scripts (ossys_module_run). import() makes a graph of its own, and
 * its promise is settled when that is complete.
 *
 * JSON and CSS modules (import ... with { type: "json" } or "css", and import()'s with): a module
 * is known by its URL and its type, so such a module's name is its URL after "ossys-json:" or
 * "ossys-css:". Its text is fetched as a script's is (a JSON or a CSS type of content required),
 * and it is a module with one export, default: the value the JSON gives, or a CSSStyleSheet
 * holding the style sheet (as new CSSStyleSheet() and replaceSync()). */

enum { M_WAITING, M_READY, M_FAILED };

enum { K_JS, K_JSON, K_CSS };
#define JSON_PREFIX "ossys-json:"
#define CSS_PREFIX "ossys-css:"

struct module {
	char *url;
	int state;
	int kind; /* K_JS, or a JSON or CSS module (url then is its name, the URL after a prefix) */
	char *text; /* a JSON or CSS module's text */
	size_t text_len;
	uint8_t *bc; /* its bytecode */
	size_t bc_len;
	struct strlist deps; /* the URLs it imports */
	char *error;
	bool script_error; /* the error is the script's (reported), not the fetch's */
	struct module *next;
};

struct graph {
	int id;
	char *root; /* the root module's URL; NULL for an inline module */
	char *src; /* an inline module's source, name (the document's base URL) and imports */
	size_t len;
	char *name;
	struct strlist deps;
	int state;
	char *error;
	bool script_error;
	bool told;
	void (*ready)(struct html_content *c); /* script.c's */
	bool dynamic; /* import()'s: its token, and the base it was asked from */
	JSValue token;
	struct graph *next;
};

static void push_str(struct strlist *l, char *s)
{
	l->s = realloc(l->s, (l->n + 1) * sizeof(char *));
	l->s[l->n++] = s;
}

static void free_strs(struct strlist *l)
{
	for (size_t i = 0; i < l->n; i++) free(l->s[i]);
	free(l->s);
	l->s = NULL;
	l->n = 0;
}

static struct page *page_of_htmlc(struct html_content *c)
{
	for (struct page *p = pages; p != NULL; p = p->next)
		if (p->htmlc == c && c != NULL) return p;
	return NULL;
}

/* The page a QuickJS context is for; *scratch says whether it is the page's scratch context. */
static struct page *page_of_qc(JSContext *qc, bool *scratch)
{
	*scratch = false;
	for (struct page *p = pages; p != NULL; p = p->next)
		if (p->scratch == qc) { *scratch = true; return p; }
	duk_context *ctx = JS_GetContextOpaque(qc);
	return ctx != NULL ? page_of(ctx) : NULL;
}

static bool url_like(const char *s)
{
	return s[0] == '/' || strncmp(s, "./", 2) == 0 || strncmp(s, "../", 3) == 0;
}

/* Whether s starts with a scheme. */
static bool absolute(const char *s)
{
	if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z'))) return false;
	const char *c = s + 1;
	while ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '+' || *c == '-' || *c == '.') c++;
	return *c == ':';
}

/* The URL a name stands for (a module's, a script's), else the document's base URL; a reference. */
static nsurl *base_of(struct page *p, const char *base)
{
	nsurl *u = NULL;
	if (base != NULL && absolute(base) && strncmp(base, "module:", 7) != 0 && nsurl_create(base, &u) == NSERROR_OK) return u;
	nsurl *b = p->htmlc != NULL && p->htmlc->base_url != NULL ? p->htmlc->base_url : doc_url(p);
	return b != NULL ? nsurl_ref(b) : NULL;
}

/* rel joined to base (malloc'd), or NULL. */
static char *join(nsurl *base, const char *rel)
{
	nsurl *j = NULL;
	if (base == NULL || nsurl_join(base, rel, &j) != NSERROR_OK) return NULL;
	char *s = strdup(nsurl_access(j));
	nsurl_unref(j);
	return s;
}

/* An import map's answer for a specifier (malloc'd), or NULL: the entry that names it exactly,
 * else the longest that ends in "/" and starts it. */
static char *map_lookup(struct mapping *m, size_t n, const char *key)
{
	size_t best = 0, bi = 0;
	for (size_t i = 0; i < n; i++) {
		size_t kl = strlen(m[i].key);
		if (strcmp(m[i].key, key) == 0) return strdup(m[i].value);
		if (kl > best && m[i].key[kl - 1] == '/' && strncmp(m[i].key, key, kl) == 0) { best = kl; bi = i; }
	}
	if (best == 0) return NULL;
	nsurl *v = NULL;
	if (nsurl_create(m[bi].value, &v) != NSERROR_OK) return NULL;
	char *r = join(v, key + best);
	nsurl_unref(v);
	return r;
}

/* A module specifier resolved, by the import map and against the base (malloc'd), or NULL. */
static char *resolve_specifier(struct page *p, const char *base, const char *spec, const char **why)
{
	nsurl *b = base_of(p, base);
	char *as_url = NULL, *r = NULL;
	if (url_like(spec) || absolute(spec)) as_url = join(b, spec);
	const char *key = as_url != NULL ? as_url : spec;
	/* The scopes, the longest one the base is in first; then the top-level imports. */
	const char *bs = b != NULL ? nsurl_access(b) : "";
	for (bool done[64] = { false };;) {
		size_t best = 0, bi = 0;
		bool any = false;
		for (size_t i = 0; i < p->nscopes && i < 64; i++) {
			size_t l = strlen(p->scopes[i].prefix);
			if (!done[i] && (strcmp(p->scopes[i].prefix, bs) == 0 || (p->scopes[i].prefix[l - 1] == '/' && strncmp(p->scopes[i].prefix, bs, l) == 0)) &&
			    (!any || l > best)) { best = l; bi = i; any = true; }
		}
		if (!any) break;
		done[bi] = true;
		if ((r = map_lookup(p->scopes[bi].m, p->scopes[bi].n, key)) != NULL) break;
	}
	if (r == NULL) r = map_lookup(p->imports, p->nimports, key);
	if (r == NULL && as_url != NULL) { r = as_url; as_url = NULL; }
	if (r == NULL) *why = as_url == NULL && !url_like(spec) && !absolute(spec) ?
		"a bare specifier must be named by an import map" : "not a valid URL";
	free(as_url);
	if (b != NULL) nsurl_unref(b);
	return r;
}

/* The kind a module is asked for as (import attributes: { type: "json" } or "css"), or -1 for one
 * not known (a TypeError is thrown). */
static int kind_of_attributes(JSContext *qc, JSValueConst attributes)
{
	if (!JS_IsObject(attributes)) return K_JS;
	JSValue t = JS_GetPropertyStr(qc, attributes, "type");
	int kind = K_JS;
	if (!JS_IsUndefined(t)) {
		const char *s = JS_ToCString(qc, t);
		if (s != NULL && strcmp(s, "json") == 0) kind = K_JSON;
		else if (s != NULL && strcmp(s, "css") == 0) kind = K_CSS;
		else {
			JS_ThrowTypeError(qc, "Import attribute type \"%s\" is not supported", s ? s : "");
			kind = -1;
		}
		if (s) JS_FreeCString(qc, s);
	}
	JS_FreeValue(qc, t);
	return kind;
}

static int module_check_attributes(JSContext *qc, void *opaque, JSValueConst attributes)
{
	(void)opaque;
	JSPropertyEnum *tab = NULL;
	uint32_t len = 0;
	if (!JS_IsObject(attributes)) return 0;
	if (JS_GetOwnPropertyNames(qc, &tab, &len, attributes, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return -1;
	for (uint32_t i = 0; i < len; i++) {
		const char *k = JS_AtomToCString(qc, tab[i].atom);
		bool ok = k != NULL && strcmp(k, "type") == 0;
		if (!ok) JS_ThrowTypeError(qc, "Import attribute \"%s\" is not supported", k ? k : "");
		if (k) JS_FreeCString(qc, k);
		if (!ok) { JS_FreePropertyEnum(qc, tab, len); return -1; }
	}
	JS_FreePropertyEnum(qc, tab, len);
	return kind_of_attributes(qc, attributes) < 0 ? -1 : 0;
}

static char *module_normalize2(JSContext *qc, const char *base, const char *spec, JSValueConst attributes, void *opaque)
{
	(void)opaque;
	bool scratch;
	struct page *p = page_of_qc(qc, &scratch);
	if (p == NULL) { JS_ThrowTypeError(qc, "modules cannot be loaded here"); return NULL; }
	/* (a name made here already: import() of a JSON or CSS module, loaded by its name) */
	if (strncmp(spec, JSON_PREFIX, strlen(JSON_PREFIX)) == 0 || strncmp(spec, CSS_PREFIX, strlen(CSS_PREFIX)) == 0)
		return js_strdup(qc, spec);
	int kind = kind_of_attributes(qc, attributes);
	if (kind < 0) return NULL;
	const char *why = "";
	char *url = resolve_specifier(p, base, spec, &why);
	if (url == NULL) { JS_ThrowTypeError(qc, "Failed to resolve module specifier \"%s\": %s", spec, why); return NULL; }
	if (kind != K_JS) {
		const char *pre = kind == K_JSON ? JSON_PREFIX : CSS_PREFIX;
		char *n = malloc(strlen(pre) + strlen(url) + 1);
		sprintf(n, "%s%s", pre, url);
		free(url);
		url = n;
	}
	if (scratch && p->scanning != NULL) push_str(p->scanning, strdup(url));
	char *r = js_strdup(qc, url);
	free(url);
	return r;
}

static char *module_normalize(JSContext *qc, const char *base, const char *spec, void *opaque)
{
	(void)opaque;
	bool scratch;
	struct page *p = page_of_qc(qc, &scratch);
	if (p == NULL) { JS_ThrowTypeError(qc, "modules cannot be loaded here"); return NULL; }
	const char *why = "";
	char *url = resolve_specifier(p, base, spec, &why);
	if (url == NULL) { JS_ThrowTypeError(qc, "Failed to resolve module specifier \"%s\": %s", spec, why); return NULL; }
	if (scratch && p->scanning != NULL) push_str(p->scanning, strdup(url));
	char *r = js_strdup(qc, url);
	free(url);
	return r;
}

static int stub_init(JSContext *qc, JSModuleDef *m) { (void)qc; (void)m; return 0; }

static struct module *module_find(struct page *p, const char *url)
{
	for (struct module *m = p->modules; m != NULL; m = m->next)
		if (strcmp(m->url, url) == 0) return m;
	return NULL;
}

/* A JSON or CSS module's one export, made when it is evaluated. */
static int synthetic_init(JSContext *qc, JSModuleDef *def)
{
	bool scratch;
	struct page *p = page_of_qc(qc, &scratch);
	JSAtom a = JS_GetModuleName(qc, def);
	const char *name = JS_AtomToCString(qc, a);
	JS_FreeAtom(qc, a);
	struct module *m = p != NULL && name != NULL ? module_find(p, name) : NULL;
	if (name) JS_FreeCString(qc, name);
	if (m == NULL || m->text == NULL) { JS_ThrowTypeError(qc, "the module was not loaded"); return -1; }
	JSValue v;
	if (m->kind == K_JSON) {
		v = JS_ParseJSON(qc, m->text, m->text_len, m->url);
		if (JS_IsException(v)) return -1;
	} else {
		JSValue g = JS_GetGlobalObject(qc);
		JSValue ctor = JS_GetPropertyStr(qc, g, "CSSStyleSheet");
		JS_FreeValue(qc, g);
		v = JS_CallConstructor(qc, ctor, 0, NULL);
		JS_FreeValue(qc, ctor);
		if (JS_IsException(v)) return -1;
		JSValue replace = JS_GetPropertyStr(qc, v, "replaceSync");
		JSValue text = JS_NewStringLen(qc, m->text, m->text_len);
		JSValue r = JS_Call(qc, replace, v, 1, &text);
		JS_FreeValue(qc, text);
		JS_FreeValue(qc, replace);
		if (JS_IsException(r)) { JS_FreeValue(qc, v); return -1; }
		JS_FreeValue(qc, r);
	}
	return JS_SetModuleExport(qc, def, "default", v);
}

static JSModuleDef *module_loader2(JSContext *qc, const char *name, void *opaque, JSValueConst attributes)
{
	(void)opaque;
	(void)attributes;
	bool scratch;
	struct page *p = page_of_qc(qc, &scratch);
	/* (Finding what a module imports: anything will do.) */
	if (p != NULL && scratch) return JS_NewCModule(qc, name, stub_init);
	struct module *m = p != NULL ? module_find(p, name) : NULL;
	if (m == NULL || m->state != M_READY) {
		JS_ThrowTypeError(qc, "the module %s was not loaded", name);
		return NULL;
	}
	if (m->kind != K_JS) {
		JSModuleDef *def = JS_NewCModule(qc, name, synthetic_init);
		if (def == NULL || JS_AddModuleExport(qc, def, "default") < 0) return NULL;
		return def;
	}
	JSValue v = JS_ReadObject(qc, m->bc, m->bc_len, JS_READ_OBJ_BYTECODE);
	if (JS_IsException(v)) return NULL;
	JSModuleDef *def = JS_VALUE_GET_PTR(v);
	JSValue meta = JS_GetImportMeta(qc, def);
	if (JS_IsObject(meta)) JS_SetPropertyStr(qc, meta, "url", JS_NewString(qc, name));
	JS_FreeValue(qc, meta);
	/* (The context's list of modules holds it.) */
	JS_FreeValue(qc, v);
	return def;
}

static JSContext *scratch_of(struct page *p)
{
	if (p->scratch == NULL) {
		JSContext *qc = JS_NewContextRaw(JS_GetRuntime(duk_quickjs_context(p->ctx)));
		if (qc == NULL) return NULL;
		if (JS_AddIntrinsicBaseObjects(qc) || JS_AddIntrinsicEval(qc) || JS_AddIntrinsicBigInt(qc)) {
			JS_FreeContext(qc);
			return NULL;
		}
		JS_AddIntrinsicRegExpCompiler(qc);
		p->scratch = qc;
	}
	return p->scratch;
}

/* An error's text, with where it was (malloc'd). */
static char *error_text(JSContext *qc, JSValueConst e)
{
	const char *msg = JS_ToCString(qc, e);
	const char *stack = NULL;
	JSValue st = JS_UNDEFINED;
	if (JS_IsError(e)) {
		st = JS_GetPropertyStr(qc, e, "stack");
		if (JS_IsString(st)) stack = JS_ToCString(qc, st);
	}
	size_t l = (msg ? strlen(msg) : 20) + (stack ? strlen(stack) : 0) + 2;
	char *s = malloc(l);
	snprintf(s, l, "%s%s%s", msg ? msg : "an error", stack && *stack ? "\n" : "", stack ? stack : "");
	if (msg) JS_FreeCString(qc, msg);
	if (stack) JS_FreeCString(qc, stack);
	JS_FreeValue(qc, st);
	return s;
}

/* Compiles a module's source in the scratch context: the URLs it imports, and its bytecode (unless
 * bc is NULL). False, with the error, if it cannot be compiled. */
static bool scan(struct page *p, const char *name, const char *src, size_t len, struct strlist *deps,
		 uint8_t **bc, size_t *bc_len, char **error)
{
	JSContext *qc = scratch_of(p);
	if (qc == NULL) { *error = strdup("out of memory"); return false; }
	char *copy = malloc(len + 1);
	memcpy(copy, src, len);
	copy[len] = 0;
	duk_quickjs_prepare(p->ctx);
	p->scanning = deps;
	JSValue v = JS_Eval(qc, copy, len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
	p->scanning = NULL;
	free(copy);
	if (JS_IsException(v)) {
		JSValue e = JS_GetException(qc);
		*error = error_text(qc, e);
		JS_FreeValue(qc, e);
		return false;
	}
	if (bc != NULL) {
		size_t l = 0;
		uint8_t *b = JS_WriteObject(qc, &l, v, JS_WRITE_OBJ_BYTECODE);
		if (b == NULL) {
			JS_FreeValue(qc, JS_GetException(qc));
			JS_FreeValue(qc, v);
			*error = strdup("the module could not be compiled");
			return false;
		}
		*bc = malloc(l);
		memcpy(*bc, b, l);
		*bc_len = l;
		js_free(qc, b);
	}
	JS_FreeValue(qc, v);
	return true;
}

static void schedule_check(struct page *p);

static void module_fail(struct module *m, const char *why, bool script_error)
{
	m->state = M_FAILED;
	free(m->error);
	m->error = strdup(why);
	m->script_error = script_error;
}

static bool javascript_type(const char *t)
{
	char lower[64];
	size_t i = 0;
	while (*t == ' ') t++;
	for (; t[i] && t[i] != ';' && t[i] != ' ' && i < sizeof lower - 1; i++) lower[i] = (t[i] >= 'A' && t[i] <= 'Z') ? t[i] + 32 : t[i];
	lower[i] = 0;
	return strstr(lower, "javascript") != NULL || strstr(lower, "ecmascript") != NULL || strstr(lower, "jscript") != NULL ||
		strcmp(lower, "text/livescript") == 0;
}

/* A MIME type's essence, lower case, in buf. */
static void essence(const char *t, char *buf, size_t n)
{
	size_t i = 0;
	while (t != NULL && *t == ' ') t++;
	for (; t != NULL && t[i] && t[i] != ';' && t[i] != ' ' && i < n - 1; i++) buf[i] = (t[i] >= 'A' && t[i] <= 'Z') ? t[i] + 32 : t[i];
	buf[i] = 0;
}

static bool json_type(const char *t)
{
	char e[80];
	essence(t, e, sizeof e);
	size_t l = strlen(e);
	return strcmp(e, "application/json") == 0 || strcmp(e, "text/json") == 0 || (l > 5 && strcmp(e + l - 5, "+json") == 0);
}

static bool css_type(const char *t)
{
	char e[80];
	essence(t, e, sizeof e);
	return strcmp(e, "text/css") == 0;
}

static struct module *module_want(struct page *p, const char *url);

static void module_fetched(struct request *r, long status, const char *error)
{
	struct module *m = r->pw;
	struct page *p = r->page;
	char buf[256];
	if (error != NULL) {
		module_fail(m, error, false);
	} else if (status < 200 || status > 299) {
		snprintf(buf, sizeof buf, "the server answered %ld", status);
		module_fail(m, buf, false);
	} else if (m->kind != K_JS) {
		/* (A JSON module needs a JSON type, a CSS module text/css; JSON is checked now.) */
		char *type = header_value(r, "Content-Type");
		if (!(m->kind == K_JSON ? json_type(type) : css_type(type))) {
			snprintf(buf, sizeof buf, "it is not %s (its type is %.100s)", m->kind == K_JSON ? "JSON" : "CSS", type ? type : "none");
			module_fail(m, buf, false);
		} else {
			m->text = malloc(r->len + 1);
			if (r->len) memcpy(m->text, r->data, r->len);
			m->text[r->len] = 0;
			m->text_len = r->len;
			m->state = M_READY;
			JSContext *sc = m->kind == K_JSON ? scratch_of(p) : NULL;
			if (sc != NULL) {
				JSValue v = JS_ParseJSON(sc, m->text, m->text_len, m->url);
				if (JS_IsException(v)) {
					JSValue e = JS_GetException(sc);
					char *err = error_text(sc, e);
					JS_FreeValue(sc, e);
					module_fail(m, err, true);
					free(err);
				}
				JS_FreeValue(sc, v);
			}
		}
		free(type);
	} else {
		char *type = header_value(r, "Content-Type");
		if (type != NULL && !javascript_type(type)) {
			snprintf(buf, sizeof buf, "it is not JavaScript (its type is %.100s)", type);
			module_fail(m, buf, false);
		} else {
			char *err = NULL;
			if (scan(p, m->url, r->data ? (const char *)r->data : "", r->len, &m->deps, &m->bc, &m->bc_len, &err)) {
				m->state = M_READY;
				for (size_t i = 0; i < m->deps.n; i++) module_want(p, m->deps.s[i]);
			} else {
				module_fail(m, err, true);
			}
			free(err);
		}
		free(type);
	}
	schedule_check(p);
}

/* The module of a URL, fetched if it is new. */
static struct module *module_want(struct page *p, const char *url)
{
	struct module *m = module_find(p, url);
	if (m != NULL) return m;
	m = calloc(1, sizeof *m);
	m->url = strdup(url);
	m->state = M_WAITING;
	m->next = p->modules;
	p->modules = m;
	/* (a JSON or CSS module: its URL after the prefix) */
	if (strncmp(url, JSON_PREFIX, strlen(JSON_PREFIX)) == 0) { m->kind = K_JSON; url += strlen(JSON_PREFIX); }
	else if (strncmp(url, CSS_PREFIX, strlen(CSS_PREFIX)) == 0) { m->kind = K_CSS; url += strlen(CSS_PREFIX); }
	nsurl *u = NULL;
	if (nsurl_create(url, &u) != NSERROR_OK) { module_fail(m, "not a valid URL", false); return m; }
	struct request *r = calloc(1, sizeof *r);
	r->page = p;
	r->id = ++p->next_id;
	r->url = u;
	r->method = strdup("GET");
	r->callback = JS_UNDEFINED;
	r->finished = module_fetched;
	r->pw = m;
	r->headers = calloc(2, sizeof(char *));
	nsurl *doc = doc_url(p);
	r->dest = "script";
	r->mode = "cors";
	if (doc != NULL) r->site = llcache_site_of(u, doc);
	if (doc != NULL && !nsurl_compare(doc, u, NSURL_SCHEME | NSURL_HOST | NSURL_PORT)) {
		/* (A module from another origin is read only if its server allows it: CORS.) */
		r->origin = origin_of(doc);
		if (r->origin == NULL) r->origin = strdup("null");
		r->headers[0] = malloc(strlen(r->origin) + 9);
		sprintf(r->headers[0], "Origin: %s", r->origin);
	}
	r->next = p->requests;
	p->requests = r;
	if (request_start(r) != NSERROR_OK) {
		request_free(r);
		module_fail(m, "it could not be requested", false);
	}
	return m;
}

/* Whether every module a graph reaches is there (M_READY), one failed (M_FAILED, with its module),
 * or some are still coming. */
static int graph_state(struct page *p, struct graph *g, struct module **failed)
{
	struct module **stack = NULL, **seen = NULL;
	size_t ns = 0, nseen = 0;
	int state = M_READY;
	const struct strlist *first = &g->deps;
	struct strlist root = { NULL, 0 };
	char *rs[1];
	if (g->root != NULL) { rs[0] = g->root; root.s = rs; root.n = 1; first = &root; }
	for (size_t i = 0; i < first->n; i++) {
		stack = realloc(stack, (ns + 1) * sizeof *stack);
		stack[ns++] = module_find(p, first->s[i]);
	}
	while (ns > 0 && state != M_FAILED) {
		struct module *m = stack[--ns];
		if (m == NULL) { state = M_WAITING; continue; }
		bool again = false;
		for (size_t i = 0; i < nseen; i++) if (seen[i] == m) { again = true; break; }
		if (again) continue;
		seen = realloc(seen, (nseen + 1) * sizeof *seen);
		seen[nseen++] = m;
		if (m->state == M_FAILED) { state = M_FAILED; *failed = m; break; }
		if (m->state == M_WAITING) { state = M_WAITING; continue; }
		for (size_t i = 0; i < m->deps.n; i++) {
			stack = realloc(stack, (ns + 1) * sizeof *stack);
			stack[ns++] = module_find(p, m->deps.s[i]);
		}
	}
	free(stack);
	free(seen);
	return state;
}

static void graph_free(struct page *p, struct graph *g)
{
	for (struct graph **q = &p->graphs; *q != NULL; q = &(*q)->next)
		if (*q == g) { *q = g->next; break; }
	if (g->dynamic && p->ctx != NULL) JS_FreeValue(duk_quickjs_context(p->ctx), g->token);
	free(g->root);
	free(g->src);
	free(g->name);
	free(g->error);
	free_strs(&g->deps);
	free(g);
}

static bool page_alive(struct page *p)
{
	for (struct page *q = pages; q != NULL; q = q->next)
		if (q == p) return p->htmlc != NULL;
	return false;
}

/* (Runs on the page's thread: the import's promise is settled.) */
static duk_ret_t n_finish_import(duk_context *ctx)
{
	struct graph *g = duk_get_pointer(ctx, 0);
	JSContext *qc = duk_quickjs_context(ctx);
	JSValue token = g->token;
	g->token = JS_UNDEFINED;
	if (g->state == M_READY) {
		/* (a JSON or CSS module is known by its type too, as its static imports name it) */
		JSValue attrs = JS_UNDEFINED;
		const char *type = strncmp(g->root, JSON_PREFIX, strlen(JSON_PREFIX)) == 0 ? "json" :
			strncmp(g->root, CSS_PREFIX, strlen(CSS_PREFIX)) == 0 ? "css" : NULL;
		if (type != NULL) {
			attrs = JS_NewObject(qc);
			JS_SetPropertyStr(qc, attrs, "type", JS_NewString(qc, type));
		}
		JSValue promise = JS_LoadModule(qc, "", g->root, attrs);
		JS_FreeValue(qc, attrs);
		JSValue e = JS_IsException(promise) ? JS_GetException(qc) : JS_UNDEFINED;
		JS_FinishDynamicImport(qc, token, promise, e);
	} else {
		if (g->script_error) JS_ThrowSyntaxError(qc, "%s", g->error ? g->error : "");
		else JS_ThrowTypeError(qc, "Failed to fetch dynamically imported module: %s (%s)", g->root, g->error ? g->error : "");
		JS_FinishDynamicImport(qc, token, JS_EXCEPTION, JS_GetException(qc));
	}
	return 0;
}

/* Looks at the graphs being loaded: those now complete (or failed) are acted on, once each. */
static void check_graphs(void *pw)
{
	struct page *p = pw;
	p->check_scheduled = false;
	for (struct graph *g = p->graphs; g != NULL; g = g->next) {
		if (g->state != M_WAITING) continue;
		struct module *failed = NULL;
		g->state = graph_state(p, g, &failed);
		if (g->state == M_FAILED && failed != NULL) {
			size_t l = strlen(failed->url) + (failed->error ? strlen(failed->error) : 0) + 64;
			g->error = malloc(l);
			if (failed->script_error) snprintf(g->error, l, "%s", failed->error ? failed->error : "");
			else snprintf(g->error, l, "Failed to load module script %s: %s", failed->url, failed->error ? failed->error : "");
			g->script_error = failed->script_error;
		}
	}
	for (;;) {
		struct graph *g = p->graphs;
		while (g != NULL && (g->state == M_WAITING || g->told)) g = g->next;
		if (g == NULL) break;
		g->told = true;
		if (g->dynamic) {
			duk_push_c_function(p->ctx, n_finish_import, 1);
			duk_push_pointer(p->ctx, g);
			(void)dukky_pcall(p->ctx, 1, true);
			duk_pop(p->ctx);
			if (!page_alive(p)) return;
			graph_free(p, g);
		} else if (g->ready != NULL && p->htmlc != NULL) {
			g->ready(p->htmlc);
			if (!page_alive(p)) return;
		}
	}
	/* (The scratch context is let go when nothing is being loaded.) */
	bool busy = false;
	for (struct graph *g = p->graphs; g != NULL; g = g->next) if (g->state == M_WAITING) busy = true;
	if (!busy && p->scratch != NULL) {
		JS_FreeContext(p->scratch);
		p->scratch = NULL;
	}
}

static void schedule_check(struct page *p)
{
	if (p->check_scheduled) return;
	p->check_scheduled = true;
	guit->misc->schedule(0, check_graphs, p);
}

static struct graph *graph_new(struct page *p)
{
	struct graph *g = calloc(1, sizeof *g);
	g->id = ++p->next_graph;
	g->token = JS_UNDEFINED;
	g->state = M_WAITING;
	/* (At the end: graphs are acted on in the order they were made.) */
	struct graph **q = &p->graphs;
	while (*q != NULL) q = &(*q)->next;
	*q = g;
	return g;
}

int ossys_module_script(struct html_content *c, const char *url, const char *src, size_t len,
			void (*ready)(struct html_content *c))
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL) return 0;
	struct graph *g = graph_new(p);
	g->ready = ready;
	if (url != NULL) {
		g->root = strdup(url);
		module_want(p, url);
	} else {
		nsurl *b = base_of(p, NULL);
		g->name = strdup(b != NULL ? nsurl_access(b) : "about:blank");
		if (b != NULL) nsurl_unref(b);
		g->src = malloc(len + 1);
		memcpy(g->src, src, len);
		g->src[len] = 0;
		g->len = len;
		char *err = NULL;
		if (scan(p, g->name, src, len, &g->deps, NULL, NULL, &err)) {
			for (size_t i = 0; i < g->deps.n; i++) module_want(p, g->deps.s[i]);
		} else {
			g->state = M_FAILED;
			g->error = err;
			g->script_error = true;
		}
	}
	schedule_check(p);
	return g->id;
}

static struct graph *graph_find(struct page *p, int id)
{
	for (struct graph *g = p != NULL ? p->graphs : NULL; g != NULL; g = g->next)
		if (g->id == id) return g;
	return NULL;
}

int ossys_module_state(struct html_content *c, int id)
{
	struct graph *g = graph_find(page_of_htmlc(c), id);
	if (g == NULL) return OSSYS_MODULE_FAILED;
	if (!g->told) return OSSYS_MODULE_WAITING;
	return g->state == M_READY ? OSSYS_MODULE_READY : OSSYS_MODULE_FAILED;
}

static void console_error(struct page *p, const char *msg)
{
	if (p->win != NULL) browser_window_console_log(p->win, BW_CS_SCRIPT_ERROR, msg, strlen(msg), BW_CS_FLAG_LEVEL_ERROR);
}

int ossys_module_run(struct html_content *c, int id, struct jsthread *thread)
{
	struct page *p = page_of_htmlc(c);
	struct graph *g = graph_find(p, id);
	if (g == NULL) return OSSYS_MODULE_FAILED;
	if (g->state != M_READY) {
		/* (A script's error is reported as uncaught; a fetch's said, and the element told.) */
		size_t l = (g->error ? strlen(g->error) : 0) + 16;
		char *msg = malloc(l);
		snprintf(msg, l, "%s%s", g->script_error ? "Uncaught " : "", g->error ? g->error : "");
		console_error(p, msg);
		free(msg);
		return g->script_error ? OSSYS_MODULE_READY : OSSYS_MODULE_FAILED;
	}
	if (g->root == NULL) {
		size_t l = strlen(g->name) + 8;
		char *name = malloc(l);
		snprintf(name, l, "module:%s", g->name);
		js_exec(thread, (const uint8_t *)g->src, g->len, name);
		free(name);
	} else {
		/* (An external module is run by a module that imports it, which reads what was compiled.) */
		size_t rl = strlen(g->root);
		char *src = malloc(rl * 2 + 16), *o = src;
		o += sprintf(o, "import \"");
		for (const char *s = g->root; *s; s++) {
			if (*s == '"' || *s == '\\') *o++ = '\\';
			if (*s == '\n' || *s == '\r') continue;
			*o++ = *s;
		}
		o += sprintf(o, "\";");
		char *name = malloc(rl + 32);
		sprintf(name, "module:%s#ossys-run", g->root);
		js_exec(thread, (const uint8_t *)src, o - src, name);
		free(name);
		free(src);
	}
	return OSSYS_MODULE_READY;
}

void ossys_module_forget(struct html_content *c, int id)
{
	struct page *p = page_of_htmlc(c);
	struct graph *g = graph_find(p, id);
	if (g != NULL) graph_free(p, g);
}

static void dynamic_import(JSContext *qc, const char *basename, const char *spec, JSValue token, JSValueConst attributes, void *opaque)
{
	(void)opaque;
	bool scratch;
	struct page *p = page_of_qc(qc, &scratch);
	const char *why = "";
	char *url = NULL;
	int kind = K_JS;
	if (p == NULL || scratch || p->htmlc == NULL) {
		JS_ThrowTypeError(qc, "import() is not available here");
	} else if (module_check_attributes(qc, NULL, attributes) < 0 || (kind = kind_of_attributes(qc, attributes)) < 0) {
		/* (thrown) */
	} else if ((url = resolve_specifier(p, basename, spec, &why)) == NULL) {
		JS_ThrowTypeError(qc, "Failed to resolve module specifier \"%s\": %s", spec, why);
	} else {
		if (kind != K_JS) {
			const char *pre = kind == K_JSON ? JSON_PREFIX : CSS_PREFIX;
			char *n = malloc(strlen(pre) + strlen(url) + 1);
			sprintf(n, "%s%s", pre, url);
			free(url);
			url = n;
		}
		struct graph *g = graph_new(p);
		g->dynamic = true;
		g->token = token;
		g->root = url;
		module_want(p, url);
		schedule_check(p);
		return;
	}
	JS_FinishDynamicImport(qc, token, JS_EXCEPTION, JS_GetException(qc));
}

/* ---- import maps ---------------------------------------------------------------- */

static void map_read(struct page *p, JSContext *qc, JSValueConst obj, nsurl *base, struct mapping **m, size_t *n)
{
	JSPropertyEnum *tab = NULL;
	uint32_t len = 0;
	if (!JS_IsObject(obj) || JS_GetOwnPropertyNames(qc, &tab, &len, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return;
	for (uint32_t i = 0; i < len; i++) {
		const char *k = JS_AtomToCString(qc, tab[i].atom);
		JSValue v = JS_GetProperty(qc, obj, tab[i].atom);
		const char *vs = JS_IsString(v) ? JS_ToCString(qc, v) : NULL;
		char *value = vs != NULL && (url_like(vs) || absolute(vs)) ? join(base, vs) : NULL;
		char *key = k != NULL && *k ? ((url_like(k) || absolute(k)) ? join(base, k) : strdup(k)) : NULL;
		if (key != NULL && value != NULL) {
			*m = realloc(*m, (*n + 1) * sizeof **m);
			(*m)[(*n)++] = (struct mapping){ key, value };
		} else {
			free(key);
			free(value);
		}
		if (vs) JS_FreeCString(qc, vs);
		if (k) JS_FreeCString(qc, k);
		JS_FreeValue(qc, v);
	}
	JS_FreePropertyEnum(qc, tab, len);
	(void)p;
}

void ossys_module_importmap(struct html_content *c, const char *json, size_t len)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL) return;
	JSContext *qc = duk_quickjs_context(p->ctx);
	char *copy = malloc(len + 1);
	memcpy(copy, json, len);
	copy[len] = 0;
	duk_quickjs_prepare(p->ctx);
	JSValue v = JS_ParseJSON(qc, copy, len, "importmap");
	free(copy);
	if (!JS_IsObject(v)) {
		JS_FreeValue(qc, JS_GetException(qc));
		JS_FreeValue(qc, v);
		console_error(p, "The import map is not valid JSON: it is ignored");
		return;
	}
	nsurl *base = base_of(p, NULL);
	JSValue imports = JS_GetPropertyStr(qc, v, "imports");
	map_read(p, qc, imports, base, &p->imports, &p->nimports);
	JS_FreeValue(qc, imports);
	JSValue scopes = JS_GetPropertyStr(qc, v, "scopes");
	JSPropertyEnum *tab = NULL;
	uint32_t n = 0;
	if (JS_IsObject(scopes) && JS_GetOwnPropertyNames(qc, &tab, &n, scopes, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
		for (uint32_t i = 0; i < n; i++) {
			const char *k = JS_AtomToCString(qc, tab[i].atom);
			char *prefix = k != NULL ? join(base, k) : NULL;
			if (prefix != NULL) {
				struct scope s = { prefix, NULL, 0 };
				JSValue sv = JS_GetProperty(qc, scopes, tab[i].atom);
				map_read(p, qc, sv, base, &s.m, &s.n);
				JS_FreeValue(qc, sv);
				p->scopes = realloc(p->scopes, (p->nscopes + 1) * sizeof *p->scopes);
				p->scopes[p->nscopes++] = s;
			}
			if (k) JS_FreeCString(qc, k);
		}
		JS_FreePropertyEnum(qc, tab, n);
	}
	JS_FreeValue(qc, scopes);
	JS_FreeValue(qc, v);
	if (base != NULL) nsurl_unref(base);
}

/* ---- the script running, and scripts in order ------------------------------------- */

struct dom_node *ossys_native_current_script(struct html_content *c, struct dom_node *node)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL) return NULL;
	struct dom_node *was = p->current_script;
	p->current_script = node;
	return was;
}

static duk_ret_t n_current_script(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	if (p == NULL || p->current_script == NULL || !dukky_push_node(ctx, p->current_script)) duk_push_null(ctx);
	return 1;
}

/* The node an argument stands for, or NULL. */
static struct dom_node *node_arg(duk_context *ctx, duk_idx_t idx)
{
	if (!duk_is_object(ctx, idx)) return NULL;
	duk_get_prop_string(ctx, idx, PRIVATE_MAGIC);
	node_private_t *np = duk_get_pointer(ctx, -1);
	duk_pop(ctx);
	return np != NULL && np->parent.is_node ? np->node : NULL;
}

/* select(root, keys, after, max) -> [element]: the elements under root, in document order, after the element `after`
 * (null: from the start), at most max of them (a negative max: all), that could match one of keys: each an array [tag, id, classes,
 * attributes] taken from the last compound of a selector (tag lower case or null, id or null, the class names and the
 * attribute names it requires), keys null being every element. Only a first sifting for querySelector(All) in
 * ossys.js, which matches what it is given in full: so a class is looked for in the class attribute's text, which
 * finds every element that has it, and a tag name is compared without regard to ASCII case. Null for a root that is
 * not one of libdom's nodes. */
struct sel_key { char *tag; dom_string *id; char **cls; int ncls; dom_string **attrs; int nattrs; };

static bool sel_contains(const char *text, size_t len, const char *word)
{
	size_t wl = strlen(word);
	for (size_t i = 0; i + wl <= len; i++)
		if (text[i] == word[0] && memcmp(text + i, word, wl) == 0) return true;
	return false;
}

static bool sel_fits(struct dom_node *n, struct sel_key *k, dom_string *id_name, dom_string *class_name)
{
	if (k->tag != NULL) {
		dom_string *name = NULL;
		bool same = false;
		if (dom_node_get_node_name(n, &name) == DOM_NO_ERR && name != NULL) {
			size_t len = dom_string_byte_length(name);
			same = len == strlen(k->tag) && strncasecmp(dom_string_data(name), k->tag, len) == 0;
			dom_string_unref(name);
		}
		if (!same) return false;
	}
	if (k->id != NULL) {
		dom_string *v = NULL;
		bool same = false;
		if (dom_element_get_attribute((dom_element *)n, id_name, &v) == DOM_NO_ERR && v != NULL) {
			same = dom_string_isequal(v, k->id);
			dom_string_unref(v);
		}
		if (!same) return false;
	}
	if (k->ncls > 0) {
		dom_string *v = NULL;
		bool all = false;
		if (dom_element_get_attribute((dom_element *)n, class_name, &v) == DOM_NO_ERR && v != NULL) {
			const char *text = dom_string_data(v);
			size_t len = dom_string_byte_length(v);
			all = true;
			for (int i = 0; i < k->ncls && all; i++) all = sel_contains(text, len, k->cls[i]);
			dom_string_unref(v);
		}
		if (!all) return false;
	}
	for (int i = 0; i < k->nattrs; i++) {
		bool has = false;
		if (dom_element_has_attribute((dom_element *)n, k->attrs[i], &has) != DOM_NO_ERR || !has) return false;
	}
	return true;
}

/* The element after n under root in document order (into: n's own children come first), or NULL; one reference to it
 * is the caller's. */
static struct dom_node *sel_next(struct dom_node *n, struct dom_node *root, bool into)
{
	struct dom_node *c = NULL, *next = NULL;
	dom_node_type t;
	dom_node_ref(n);
	for (;;) {
		if (into && dom_node_get_first_child(n, &c) == DOM_NO_ERR && c != NULL) {
			dom_node_unref(n);
			n = c;
		} else {
			/* (no children: the next sibling, or an ancestor's, below root) */
			for (;;) {
				if (n == root) { dom_node_unref(n); return NULL; }
				next = NULL;
				dom_node_get_next_sibling(n, &next);
				if (next != NULL) { dom_node_unref(n); n = next; break; }
				dom_node_get_parent_node(n, &next);
				dom_node_unref(n);
				if (next == NULL) return NULL;
				n = next;
			}
		}
		if (dom_node_get_node_type(n, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE) return n;
		/* (not an element: what is under it, if anything, is not searched) */
		into = false;
	}
}

static duk_ret_t n_select(duk_context *ctx)
{
	struct dom_node *root = node_arg(ctx, 0), *after = node_arg(ctx, 2);
	duk_int_t max = duk_is_number(ctx, 3) && duk_get_int(ctx, 3) >= 0 ? duk_get_int(ctx, 3) : INT32_MAX;
	struct sel_key keys[16];
	int nkeys = 0;
	bool all = !duk_is_object(ctx, 1);
	static dom_string *id_name, *class_name;
	/* (a root that is not libdom's: null, and the caller walks it itself) */
	if (root == NULL) { duk_push_null(ctx); return 1; }
	duk_push_array(ctx);
	if (id_name == NULL) dom_string_create_interned((const uint8_t *)"id", 2, &id_name);
	if (class_name == NULL) dom_string_create_interned((const uint8_t *)"class", 5, &class_name);
	if (!all) {
		duk_size_t nk = duk_get_length(ctx, 1);
		if (nk > 16) all = true;
		for (duk_size_t i = 0; i < nk && !all; i++) {
			struct sel_key *k = &keys[nkeys++];
			memset(k, 0, sizeof *k);
			duk_get_prop_index(ctx, 1, i);
			duk_get_prop_index(ctx, -1, 0);
			if (duk_is_string(ctx, -1)) k->tag = strdup(duk_get_string(ctx, -1));
			duk_pop(ctx);
			duk_get_prop_index(ctx, -1, 1);
			if (duk_is_string(ctx, -1)) { duk_size_t l; const char *s = duk_get_lstring(ctx, -1, &l); dom_string_create((const uint8_t *)s, l, &k->id); }
			duk_pop(ctx);
			duk_get_prop_index(ctx, -1, 2);
			k->ncls = duk_is_object(ctx, -1) ? (int)duk_get_length(ctx, -1) : 0;
			k->cls = k->ncls ? calloc(k->ncls, sizeof *k->cls) : NULL;
			for (int j = 0; j < k->ncls; j++) { duk_get_prop_index(ctx, -1, j); k->cls[j] = strdup(duk_safe_to_string(ctx, -1)); duk_pop(ctx); }
			duk_pop(ctx);
			duk_get_prop_index(ctx, -1, 3);
			k->nattrs = duk_is_object(ctx, -1) ? (int)duk_get_length(ctx, -1) : 0;
			k->attrs = k->nattrs ? calloc(k->nattrs, sizeof *k->attrs) : NULL;
			for (int j = 0; j < k->nattrs; j++) { duk_size_t l; duk_get_prop_index(ctx, -1, j); const char *s = duk_safe_to_lstring(ctx, -1, &l); dom_string_create((const uint8_t *)s, l, &k->attrs[j]); duk_pop(ctx); }
			duk_pop_2(ctx);
		}
	}
	duk_uarridx_t got = 0;
	struct dom_node *n = after != NULL ? sel_next(after, root, true) : sel_next(root, root, true);
	while (n != NULL && (duk_int_t)got < max) {
		bool fits = all;
		for (int i = 0; i < nkeys && !fits; i++) fits = sel_fits(n, &keys[i], id_name, class_name);
		if (fits && dukky_push_node(ctx, n)) duk_put_prop_index(ctx, -2, got++);
		struct dom_node *next = sel_next(n, root, true);
		dom_node_unref(n);
		n = next;
	}
	if (n != NULL) dom_node_unref(n);
	for (int i = 0; i < nkeys; i++) {
		free(keys[i].tag);
		if (keys[i].id != NULL) dom_string_unref(keys[i].id);
		for (int j = 0; j < keys[i].ncls; j++) free(keys[i].cls[j]);
		free(keys[i].cls);
		for (int j = 0; j < keys[i].nattrs; j++) if (keys[i].attrs[j] != NULL) dom_string_unref(keys[i].attrs[j]);
		free(keys[i].attrs);
	}
	return 1;
}

/* adopt(op, document, node, deep): "import" gives a copy of the node (and with deep what is under it) made in the
 * document; "adopt" moves the node itself, and all under it, into the document (libdom's own). Either throws as DOM
 * does if the node cannot be. */
static duk_ret_t n_adopt(duk_context *ctx)
{
	const char *op = duk_safe_to_string(ctx, 0);
	struct dom_node *doc = node_arg(ctx, 1), *n = node_arg(ctx, 2), *r = NULL;
	dom_node_type t = DOM_ELEMENT_NODE;
	dom_exception err;
	if (doc == NULL || n == NULL || dom_node_get_node_type(doc, &t) != DOM_NO_ERR || t != DOM_DOCUMENT_NODE)
		return duk_error(ctx, DUK_ERR_TYPE_ERROR, "not a document and a node");
	if (dom_node_get_node_type(n, &t) == DOM_NO_ERR && t == DOM_DOCUMENT_NODE)
		return duk_error(ctx, DUK_ERR_ERROR, "NotSupportedError: a document cannot be adopted or imported");
	if (strcmp(op, "import") == 0)
		err = dom_document_import_node((dom_document *)doc, n, duk_to_boolean(ctx, 3), &r);
	else
		err = dom_document_adopt_node((dom_document *)doc, n, &r);
	if (err != DOM_NO_ERR || r == NULL)
		return duk_error(ctx, DUK_ERR_ERROR, "NotSupportedError: the node cannot be %s", op[0] == 'i' ? "imported" : "adopted");
	bool ok = dukky_push_node(ctx, r);
	dom_node_unref(r);
	if (!ok) duk_push_null(ctx);
	return 1;
}

/* scriptAsync(element, value?): a script element's "force async" flag (libdom's non-blocking flag),
 * which its async property reads and setting it clears: a script made by a script runs as soon as it
 * can unless async was set false, when it runs in order with others like it. */
static duk_ret_t n_script_async(duk_context *ctx)
{
	struct dom_node *n = node_arg(ctx, 0);
	dom_html_script_element_flags flags = 0;
	if (n == NULL || dom_html_script_element_get_flags((dom_html_script_element *)n, &flags) != DOM_NO_ERR) {
		duk_push_boolean(ctx, false);
		return 1;
	}
	if (!duk_is_undefined(ctx, 1)) {
		if (duk_to_boolean(ctx, 1)) flags |= DOM_HTML_SCRIPT_ELEMENT_FLAG_NON_BLOCKING;
		else flags &= ~DOM_HTML_SCRIPT_ELEMENT_FLAG_NON_BLOCKING;
		dom_html_script_element_set_flags((dom_html_script_element *)n, flags);
	}
	/* (The parser's scripts are never forced to be async.) */
	duk_push_boolean(ctx, (flags & DOM_HTML_SCRIPT_ELEMENT_FLAG_NON_BLOCKING) != 0 &&
			 (flags & DOM_HTML_SCRIPT_ELEMENT_FLAG_PARSER_INSERTED) == 0);
	return 1;
}

/* ---- custom elements and shadow trees ------------------------------------------- */

/* ceActive(flags): something is defined (1), a customized built-in among it (2); until then NetSurf
 * tells ossys.js nothing of elements. */
static duk_ret_t n_ce_active(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	if (p != NULL) p->ce_flags |= duk_to_int(ctx, 0);
	return 0;
}

/* ceDefined(element): an element was made custom (CSS :defined matches it now). */
static duk_ret_t n_ce_defined(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct dom_node *n = node_arg(ctx, 0);
	if (n == NULL) return 0;
	shadow_mark_defined(n);
	if (!shadow_undefined_seen) return 0;
	html_relayout_why("custom element");
	if (p != NULL && p->htmlc != NULL) html_dom_changed(p->htmlc);
	return 0;
}

/* shadowAdopted(root, text): a shadow root's adopted style sheets, as text (html/shadow.c). */
static duk_ret_t n_shadow_adopted(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct dom_node *root = node_arg(ctx, 0);
	duk_size_t len = 0;
	const char *text = duk_safe_to_lstring(ctx, 1, &len);
	if (root == NULL || text == NULL) return 0;
	shadow_set_adopted(root, text, len);
	html_relayout_why("adopted sheets");
	if (p != NULL && p->htmlc != NULL) html_dom_changed(p->htmlc);
	return 0;
}

/* shadowAttach(host, root): joins a shadow root to its host (html/shadow.c). */
static duk_ret_t n_shadow_attach(duk_context *ctx)
{
	struct dom_node *host = node_arg(ctx, 0), *root = node_arg(ctx, 1);
	if (host != NULL && root != NULL) shadow_attach(host, root);
	return 0;
}

/* Whether an element may be custom: a name with a hyphen, or an is attribute (once one is defined). */
static bool ce_candidate(struct page *p, struct dom_node *n)
{
	static dom_string *is = NULL;
	dom_node_type t;
	dom_string *name = NULL;
	if (dom_node_get_node_type(n, &t) != DOM_NO_ERR || t != DOM_ELEMENT_NODE) return false;
	if (shadow_host_of(n) != NULL) return false; /* (a shadow root) */
	if (dom_node_get_node_name(n, &name) != DOM_NO_ERR || name == NULL) return false;
	bool yes = memchr(dom_string_data(name), '-', dom_string_byte_length(name)) != NULL;
	dom_string_unref(name);
	if (!yes && (p->ce_flags & 2)) {
		bool has = false;
		if (is == NULL) dom_string_create_interned((const uint8_t *)"is", 2, &is);
		if (is != NULL && dom_element_has_attribute((struct dom_element *)n, is, &has) == DOM_NO_ERR) yes = has;
	}
	return yes;
}

struct nodelist { struct dom_node **n; size_t len, cap; };

static void nodes_add(struct nodelist *l, struct dom_node *n)
{
	if (l->len == l->cap) {
		size_t cap = l->cap ? l->cap * 2 : 16;
		struct dom_node **m = realloc(l->n, cap * sizeof *m);
		if (m == NULL) return;
		l->n = m;
		l->cap = cap;
	}
	l->n[l->len++] = dom_node_ref(n);
}

/* The elements that may be custom in n's subtree, n first, in shadow-including tree order. */
static void candidates(struct page *p, struct dom_node *n, struct nodelist *l, int depth)
{
	if (depth > 512) return;
	if (ce_candidate(p, n)) nodes_add(l, n);
	struct dom_node *r = shadow_root_of(n);
	if (r != NULL) {
		struct dom_node *c = NULL;
		dom_node_get_first_child(r, &c);
		while (c != NULL) {
			candidates(p, c, l, depth + 1);
			struct dom_node *next = NULL;
			dom_node_get_next_sibling(c, &next);
			dom_node_unref(c);
			c = next;
		}
	}
	struct dom_node *c = NULL;
	dom_node_get_first_child(n, &c);
	while (c != NULL) {
		dom_node_type t;
		if (dom_node_get_node_type(c, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE) candidates(p, c, l, depth + 1);
		struct dom_node *next = NULL;
		dom_node_get_next_sibling(c, &next);
		dom_node_unref(c);
		c = next;
	}
}

static void push_dom_string(duk_context *ctx, dom_string *s)
{
	if (s == NULL) duk_push_null(ctx);
	else duk_push_lstring(ctx, dom_string_data(s), dom_string_byte_length(s));
}

void ossys_native_elements_changed(struct html_content *c, struct dom_node *node, int kind, struct dom_event *evt)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL || p->ce_flags == 0 || p->ctx == NULL || node == NULL) return;
	struct nodelist l = { 0 };
	if (kind == 2) {
		if (ce_candidate(p, node)) nodes_add(&l, node);
	} else {
		dom_node_type t;
		if (dom_node_get_node_type(node, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE) candidates(p, node, &l, 0);
	}
	if (l.len == 0) { free(l.n); return; }
	duk_context *ctx = p->ctx;
	/* (No script running: the parser's, done at once; else when the script's DOM call returns.) */
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "ceReact");
	duk_push_int(ctx, kind);
	duk_push_array(ctx);
	for (size_t i = 0; i < l.len; i++) {
		if (!dukky_push_node(ctx, l.n[i])) duk_push_null(ctx);
		duk_put_prop_index(ctx, -2, (duk_uarridx_t)i);
		dom_node_unref(l.n[i]);
	}
	free(l.n);
	duk_push_boolean(ctx, now);
	duk_push_boolean(ctx, kind != 2 && shadow_in_document(node));
	if (kind == 2 && evt != NULL) {
		dom_string *name = NULL, *was = NULL, *value = NULL;
		dom_mutation_event_get_attr_name(evt, &name);
		dom_mutation_event_get_prev_value(evt, &was);
		dom_mutation_event_get_new_value(evt, &value);
		push_dom_string(ctx, name);
		push_dom_string(ctx, was);
		push_dom_string(ctx, value);
		if (name != NULL) dom_string_unref(name);
		if (was != NULL) dom_string_unref(was);
		if (value != NULL) dom_string_unref(value);
	} else {
		duk_push_null(ctx);
		duk_push_null(ctx);
		duk_push_null(ctx);
	}
	dukky_pcall(ctx, 7, now);
	duk_pop_2(ctx);
}

void ossys_native_anim_event(struct html_content *c, struct dom_node *node, const char *type,
			     const char *name, double elapsed)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL || p->ctx == NULL || node == NULL) return;
	duk_context *ctx = p->ctx;
	/* (From NetSurf's scheduler: no script is running.) */
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "animEvent");
	duk_push_string(ctx, type);
	if (!dukky_push_node(ctx, node)) duk_push_null(ctx);
	duk_push_string(ctx, name);
	duk_push_number(ctx, elapsed);
	dukky_pcall(ctx, 4, now);
	duk_pop_2(ctx);
}

static void modules_close(struct page *p)
{
	if (p->check_scheduled) guit->misc->schedule(-1, check_graphs, p);
	p->check_scheduled = false;
	while (p->graphs != NULL) graph_free(p, p->graphs);
	while (p->modules != NULL) {
		struct module *m = p->modules;
		p->modules = m->next;
		free(m->url);
		free(m->text);
		free(m->bc);
		free(m->error);
		free_strs(&m->deps);
		free(m);
	}
	if (p->scratch != NULL) JS_FreeContext(p->scratch);
	p->scratch = NULL;
	for (size_t i = 0; i < p->nimports; i++) { free(p->imports[i].key); free(p->imports[i].value); }
	free(p->imports);
	p->imports = NULL;
	p->nimports = 0;
	for (size_t i = 0; i < p->nscopes; i++) {
		for (size_t j = 0; j < p->scopes[i].n; j++) { free(p->scopes[i].m[j].key); free(p->scopes[i].m[j].value); }
		free(p->scopes[i].m);
		free(p->scopes[i].prefix);
	}
	free(p->scopes);
	p->scopes = NULL;
	p->nscopes = 0;
	p->current_script = NULL;
}

/* ---- geometry ------------------------------------------------------------------ */

/* Where things are, from NetSurf's layout of the page: brought up to date first if the DOM has
 * changed since (html_layout_now, as browsers lay out when a script asks), and only then. Positions
 * are in the document's CSS pixels; ossys.js makes them relative to the viewport. Before the page's
 * first layout nothing has a place: everything is 0. */

/* Whether the page is laid out, brought up to date first. (A script that changes the page and asks
 * where things are, again and again, has the whole page laid out each time: after half a second
 * of that in a second, a quarter while the page loads, it is told where things were until the second
 * is over; what went over is carried into the next second, so that layouts that each take longer than
 * the second still take no more than half of the time. Once the window is to close, nothing more is laid
 * out.) */
extern bool dukky_should_stop(void);
static uint64_t cpu_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) {
		uint64_t t = 0;
		nsu_getmonotonic_ms(&t);
		return t;
	}
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* (Whether what the page asked for has all come. Until then its style sheets come one by one, and each has all of it
 * built again: were that done as often as scripts ask, a large page would spend its loading on it.) */
static bool loaded(const struct page *p)
{
	return p->htmlc->had_initial_layout && p->htmlc->base.status == CONTENT_STATUS_DONE;
}

static const char *laid_out_by;
static bool laid_out_within(struct page *p, uint64_t most)
{
	uint64_t t0 = 0, c0, c1;
	if (p == NULL || p->htmlc == NULL) return false;
	/* (Current: nothing to do, nothing to time.) */
	if (!html_layout_pending(p->htmlc))
		return html_layout_usable(p->htmlc) && p->htmlc->box_conversion_context == NULL;
	/* (The window is in wall-clock time, what is spent in the thread's own processor time: a machine
	 * that is busy makes a layout slow to finish, not costly.) */
	nsu_getmonotonic_ms(&t0);
	if (t0 - p->layout_since > 1000) {
		uint64_t seconds = (t0 - p->layout_since) / 1000, allowed = (loaded(p) ? 500 : 250) * seconds;
		p->layout_since = t0;
		p->layout_more = p->layout_none = p->layout_fixed = 0;
		p->layout_spent = p->layout_spent > allowed ? p->layout_spent - allowed : 0;
	}
	bool ok;
	if (p->layout_spent > most && loaded(p) && p->htmlc->box_conversion_context != NULL &&
			!dukky_should_stop()) {
		/* (The boxes are being built again, some at a time, and elements have those not laid out yet: what is
		 * left of it would be done all the same, so it is done now and not counted. A script told that a
		 * thing has no size meanwhile, for a second on a large page, would place it wrongly for good.) */
		ok = html_layout_now(p->htmlc);
	} else if (p->layout_spent > most || dukky_should_stop()) {
		ok = html_layout_usable(p->htmlc);
	} else {
		double w0 = 0;
		html_relayout_debug_init();
		if (html_relayout_debug & RELAYOUT_TIMES) {
			html_relayout_forced_begin(p->htmlc);
			w0 = html_relayout_clock();
		}
		c0 = cpu_ms();
		ok = html_layout_now(p->htmlc);
		c1 = cpu_ms();
		p->layout_spent += c1 - c0;
		if (html_relayout_debug & RELAYOUT_TIMES)
			html_relayout_forced_end(p->htmlc, html_relayout_clock() - w0, laid_out_by);
	}
	/* (While a box tree is being built, the elements' boxes are of no layout yet.) */
	return ok && p->htmlc->box_conversion_context == NULL;
}

/* (Once the page has loaded, half the time: a script that places a window by where it is told it
 * is, places it wrongly for good if it is told where it was.) */
static bool laid_out_(struct page *p)
{
	return laid_out_within(p, p != NULL && p->htmlc != NULL && loaded(p) ? 500 : 250);
}

#define laid_out(p) (laid_out_by = __func__, laid_out_(p))

/* Whether an element's own style attribute makes it position: fixed. */
static bool made_fixed(struct dom_node *n)
{
	dom_node_type type;
	dom_string *style = NULL;
	static dom_string *name;
	bool fixed = false;
	if (name == NULL && dom_string_create_interned((const uint8_t *)"style", 5, &name) != DOM_NO_ERR) name = NULL;
	if (name != NULL && dom_node_get_node_type(n, &type) == DOM_NO_ERR && type == DOM_ELEMENT_NODE &&
	    dom_element_get_attribute(n, name, &style) == DOM_NO_ERR && style != NULL) {
		fixed = strstr(dom_string_data(style), "position: fixed") != NULL;
		dom_string_unref(style);
	}
	return fixed;
}

/* Whether an element is, or is in, a position: fixed box: a dialog, a menu, what scripts measure to place (its own style
 * attribute, or while it has no box one above it, may have made it one since it was laid out). */
static bool in_fixed(struct dom_node *n, const struct box *b)
{
	if (made_fixed(n)) return true;
	if (b == NULL) {
		struct dom_node *up, *at = dom_node_ref(n);
		bool fixed = false;
		while (!fixed && (up = shadow_style_parent(at)) != NULL) {
			dom_node_unref(at);
			at = up;
			fixed = made_fixed(at);
		}
		dom_node_unref(at);
		return fixed;
	}
	for (; b != NULL; b = b->parent)
		if (b->style != NULL && css_computed_position(b->style) == CSS_POSITION_FIXED) return true;
	return false;
}

static struct box *box_of_(struct page *p, struct dom_node *n)
{
	if (n == NULL || p == NULL || p->htmlc == NULL) return NULL;
	bool known = laid_out_(p);
	struct box *b = known ? box_for_node(n) : NULL;
	/* (Told where the element was, as the time is spent, or that it has no box yet: a script that
	 * measures a window to place it would place it wrongly for good. So a few such questions a second
	 * are answered rightly all the same, and more of those of an element that has no box yet, as one just
	 * shown has not: what it would be told is nothing at all; and of those of what is in a fixed box, which alone are
	 * answered so while a page that is still loading has its boxes built again.) */
	unsigned *of = !known ? &p->layout_fixed : b == NULL ? &p->layout_none : p->layout_more < 8 ? &p->layout_more : &p->layout_fixed;
	if (html_layout_pending(p->htmlc) && *of < 24 && (of != &p->layout_fixed || in_fixed(n, b))) {
		(*of)++;
		if (laid_out_within(p, UINT64_MAX)) b = box_for_node(n);
	}
	/* (OSSys: a position: fixed box, and what is in it, where the scroll has it now) */
	if (b != NULL) html_redraw_place_fixed(p->htmlc, b);
	return b;
}
#define box_of(p, n) (laid_out_by = __func__, box_of_(p, n))

/* The border box (document coordinates). */
static void border_box(struct box *b, int *x, int *y, int *w, int *h)
{
	box_coords(b, x, y);
	*x -= b->border[LEFT].width;
	*y -= b->border[TOP].width;
	*w = b->border[LEFT].width + b->padding[LEFT] + b->width + b->padding[RIGHT] + b->border[RIGHT].width;
	*h = b->border[TOP].width + b->padding[TOP] + b->height + b->padding[BOTTOM] + b->border[BOTTOM].width;
}

/* (OSSys) A rectangle in document coordinates as the transforms of the box and its ancestors draw it:
 * the rectangle around its four corners, mapped from the innermost transform out. */
static void transformed(const css_unit_ctx *u, struct box *b, int *x, int *y, int *w, int *h)
{
	float cx[4] = { *x, *x + *w, *x, *x + *w }, cy[4] = { *y, *y, *y + *h, *y + *h };
	bool any = false;
	for (struct box *a = b; a != NULL; a = a->parent) {
		float m[6];
		int ax, ay;
		lwc_string *t = NULL;
		if (a->style == NULL || css_computed_transform(a->style, &t) != CSS_TRANSFORM_SET || t == NULL)
			continue;
		if (!html_box_transform(u, a, m)) continue;
		box_coords(a, &ax, &ay);
		for (int k = 0; k < 4; k++) {
			float ox, oy;
			html_transform_point(m, cx[k] - ax, cy[k] - ay, &ox, &oy);
			cx[k] = ox + ax;
			cy[k] = oy + ay;
		}
		any = true;
	}
	if (!any) return;
	float x0 = fminf(fminf(cx[0], cx[1]), fminf(cx[2], cx[3])), x1 = fmaxf(fmaxf(cx[0], cx[1]), fmaxf(cx[2], cx[3]));
	float y0 = fminf(fminf(cy[0], cy[1]), fminf(cy[2], cy[3])), y1 = fmaxf(fmaxf(cy[0], cy[1]), fmaxf(cy[2], cy[3]));
	*x = lroundf(x0);
	*y = lroundf(y0);
	*w = lroundf(x1) - *x;
	*h = lroundf(y1) - *y;
}

static void push_numbers(duk_context *ctx, const int *v, int n)
{
	duk_push_array(ctx);
	for (int i = 0; i < n; i++) {
		duk_push_int(ctx, v[i]);
		duk_put_prop_index(ctx, -2, i);
	}
}

/* geometry(element) -> [x, y, width, height (the border box), clientLeft, clientTop, clientWidth,
 * clientHeight, scrollWidth, scrollHeight, scrollLeft, scrollTop], or null if it has no box. */
static duk_ret_t n_geometry(duk_context *ctx)
{
	struct box *b = box_of(page_of(ctx), node_arg(ctx, 0));
	if (b == NULL) { duk_push_null(ctx); return 1; }
	int v[12];
	border_box(b, &v[0], &v[1], &v[2], &v[3]);
	int pw = b->padding[LEFT] + b->width + b->padding[RIGHT], ph = b->padding[TOP] + b->height + b->padding[BOTTOM];
	v[4] = b->border[LEFT].width;
	v[5] = b->border[TOP].width;
	/* (scrollbars hidden by scrollbar-width: none take no room) */
	bool bars = !box_scrollbar_hidden(b);
	v[6] = pw - (b->scroll_y != NULL && bars ? SCROLLBAR_WIDTH : 0);
	v[7] = ph - (b->scroll_x != NULL && bars ? SCROLLBAR_WIDTH : 0);
	if (v[6] < 0) v[6] = 0;
	if (v[7] < 0) v[7] = 0;
	/* (An inline box has no client area.) */
	if (b->type == BOX_INLINE || b->type == BOX_TEXT) v[6] = v[7] = 0;
	v[8] = b->descendant_x1 > pw ? b->descendant_x1 : pw;
	v[9] = b->descendant_y1 > ph ? b->descendant_y1 : ph;
	v[10] = b->scroll_x != NULL ? scrollbar_get_offset(b->scroll_x) : 0;
	v[11] = b->scroll_y != NULL ? scrollbar_get_offset(b->scroll_y) : 0;
	push_numbers(ctx, v, 12);
	return 1;
}

/* rects(element) -> [x, y, width, height, ...]: its border box, or for an inline element a box for
 * each line it is on (document coordinates); [] if it has no box. */
static duk_ret_t n_rects(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct box *b = box_of(p, node_arg(ctx, 0));
	int *v = NULL, n = 0;
	if (b != NULL && b->type == BOX_INLINE && b->inline_end != NULL) {
		int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		bool open = false;
		for (struct box *f = b->next; f != NULL && f != b->inline_end; f = f->next) {
			if (f->type != BOX_TEXT && f->type != BOX_INLINE_BLOCK && f->type != BOX_BR && f->type != BOX_INLINE &&
			    f->type != BOX_INLINE_FLEX)
				continue;
			if (f->type == BOX_INLINE && f->object == NULL) continue;
			int fx, fy, fw, fh;
			border_box(f, &fx, &fy, &fw, &fh);
			if (fw <= 0 && f->type != BOX_BR) continue;
			/* (On the same line: it starts after the last, at heights that meet.) */
			if (open && fx >= x1 - 1 && fy < y1 && fy + fh > y0) {
				if (fy < y0) y0 = fy;
				if (fy + fh > y1) y1 = fy + fh;
				x1 = fx + fw;
				continue;
			}
			if (open) {
				v = realloc(v, (n + 4) * sizeof *v);
				v[n++] = x0; v[n++] = y0; v[n++] = x1 - x0; v[n++] = y1 - y0;
			}
			x0 = fx; y0 = fy; x1 = fx + fw; y1 = fy + fh;
			open = true;
		}
		if (open) {
			v = realloc(v, (n + 4) * sizeof *v);
			v[n++] = x0; v[n++] = y0; v[n++] = x1 - x0; v[n++] = y1 - y0;
		}
	}
	if (b != NULL && n == 0) {
		v = realloc(v, 4 * sizeof *v);
		border_box(b, &v[0], &v[1], &v[2], &v[3]);
		n = 4;
	}
	/* (OSSys) as transforms draw them */
	for (int i = 0; b != NULL && i + 3 < n; i += 4)
		transformed(&p->htmlc->unit_len_ctx, b, &v[i], &v[i + 1], &v[i + 2], &v[i + 3]);
	push_numbers(ctx, v, n);
	free(v);
	return 1;
}

static void window_view(struct page *p, int *sx, int *sy, int *w, int *h);

/* ---- what observers watch ---- */

/* Whether a box cuts off, or scrolls, what is in it. */
static bool box_cuts(const struct box *b)
{
	return b->style != NULL && b->parent != NULL && (b->type == BOX_BLOCK || b->type == BOX_INLINE_BLOCK ||
			b->type == BOX_FLEX || b->type == BOX_INLINE_FLEX || b->type == BOX_TABLE_CELL) &&
			(box_overflow_x(b) != CSS_OVERFLOW_VISIBLE || box_overflow_y(b) != CSS_OVERFLOW_VISIBLE);
}

/* sizes(element) -> [border box's width, height, content's width, height, padding left, top], of the layout as it is;
 * null if the element has no box. */
static duk_ret_t n_sizes(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int v[6] = { 0 };
	duk_push_null(ctx);
	if (p == NULL || p->htmlc == NULL || !html_layout_usable(p->htmlc) || p->htmlc->box_conversion_context != NULL) return 1;
	struct dom_node *n = node_arg(ctx, 0);
	struct box *b = n != NULL ? box_for_node(n) : NULL;
	if (b == NULL) return 1;
	/* (an inline element that is not a picture or the like is of no size to an observer) */
	if (b->type != BOX_INLINE || b->object != NULL || (b->flags & REPLACE_DIM)) {
		int x, y;
		border_box(b, &x, &y, &v[0], &v[1]);
		v[2] = b->width; v[3] = b->height; v[4] = b->padding[LEFT]; v[5] = b->padding[TOP];
	}
	push_numbers(ctx, v, 6);
	return 1;
}

/* connected(node): whether it is in a document, or in a shadow tree whose host is. */
static duk_ret_t n_connected(duk_context *ctx)
{
	struct dom_node *n = node_arg(ctx, 0);
	bool in = false;
	if (n != NULL) dom_node_ref(n);
	while (n != NULL) {
		struct dom_node *up = NULL;
		dom_node_type t;
		if (dom_node_get_node_type(n, &t) == DOM_NO_ERR && t == DOM_DOCUMENT_NODE) { in = true; dom_node_unref(n); break; }
		if (dom_node_get_parent_node(n, &up) != DOM_NO_ERR) up = NULL;
		if (up == NULL && (up = shadow_host_of(n)) != NULL) dom_node_ref(up);
		dom_node_unref(n);
		n = up;
	}
	duk_push_boolean(ctx, in);
	return 1;
}

/* A rectangle (left, top, right, bottom) with margins (top, right, bottom, left) added, some of them shares of it. */
static void with_margins(const double r[4], const double by[4], const bool share[4], double out[4])
{
	double d[4];
	for (int i = 0; i < 4; i++) d[i] = trunc(share[i] ? by[i] * (i % 2 ? r[2] - r[0] : r[3] - r[1]) / 100 : by[i]);
	out[0] = r[0] - d[3]; out[1] = r[1] - d[0]; out[2] = r[2] + d[1]; out[3] = r[3] + d[2];
}

/* seen(element, root element or null, [top, right, bottom, left], [is a percentage, ...], it was not) -> [the element's
 * x, y, width, height, what of it is seen in the root (the viewport if null, or the root's inside) with those margins,
 * the root's, whether they meet], viewport coordinates, of the layout as it is; null if the element has no box or is
 * not in the root; false if it was not seen in the window (`it was not`), and is not. */
static duk_ret_t n_seen(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int t[4], v[13], sx, sy, w, h;
	double pc[4], m[4];
	bool share[4];
	duk_push_null(ctx);
	if (p == NULL || p->htmlc == NULL || !html_layout_usable(p->htmlc) || p->htmlc->box_conversion_context != NULL) return 1;
	struct dom_node *n = node_arg(ctx, 0), *rn = duk_is_null(ctx, 1) ? NULL : node_arg(ctx, 1);
	struct box *b = n != NULL ? box_for_node(n) : NULL, *rb = rn != NULL ? box_for_node(rn) : NULL;
	if (b == NULL || (rn != NULL && rb == NULL)) return 1;
	html_redraw_place_fixed(p->htmlc, b);
	border_box(b, &t[0], &t[1], &t[2], &t[3]);
	transformed(&p->htmlc->unit_len_ctx, b, &t[0], &t[1], &t[2], &t[3]);
	window_view(p, &sx, &sy, &w, &h);
	double x0 = t[0], y0 = t[1], x1 = t[0] + t[2], y1 = t[1] + t[3], r[4] = { sx, sy, sx + w, sy + h };
	bool meet = true, inside = rb == NULL;
	for (int i = 0; i < 4; i++) {
		duk_get_prop_index(ctx, 2, i);
		pc[i] = duk_get_number(ctx, -1);
		duk_pop(ctx);
		duk_get_prop_index(ctx, 3, i);
		share[i] = duk_to_boolean(ctx, -1);
		duk_pop(ctx);
	}
	/* (Out of the window before, and out of it still, whatever else would cut it off: said shortly, as most are.) */
	if (rb == NULL && duk_to_boolean(ctx, 4)) {
		with_margins(r, pc, share, m);
		if (x0 > m[2] || x1 < m[0] || y0 > m[3] || y1 < m[1]) { duk_push_boolean(ctx, 0); return 1; }
	}
	int skip = 0;	/* (what does not hold it: an absolute box's unpositioned ancestors, all but the root for a fixed one) */
	for (struct box *a = b; a != NULL; a = a->parent) {
		if (a != b) {
			uint8_t pos = a->style != NULL ? css_computed_position(a->style) : CSS_POSITION_STATIC;
			if (skip == 1 && pos != CSS_POSITION_STATIC && a->style != NULL) skip = 0;
			if (a == rb) inside = true;
			if (a == rb || (skip == 0 && box_cuts(a))) {
				int ax, ay;
				box_coords(a, &ax, &ay);
				double c[4] = { ax, ay, ax + a->padding[LEFT] + a->width + a->padding[RIGHT], ay + a->padding[TOP] + a->height + a->padding[BOTTOM] };
				if (a == rb) { memcpy(r, c, sizeof r); break; }
				if (box_overflow_x(a) != CSS_OVERFLOW_VISIBLE) { if (c[0] > x0) x0 = c[0]; if (c[2] < x1) x1 = c[2]; }
				if (box_overflow_y(a) != CSS_OVERFLOW_VISIBLE) { if (c[1] > y0) y0 = c[1]; if (c[3] < y1) y1 = c[3]; }
				if (x1 < x0 || y1 < y0) meet = false;
			}
		}
		if (skip == 0 && a->style != NULL) {
			uint8_t pos = css_computed_position(a->style);
			if (pos == CSS_POSITION_FIXED) skip = 2;
			else if (pos == CSS_POSITION_ABSOLUTE) skip = 1;
		}
	}
	if (!inside) return 1;
	with_margins(r, pc, share, m);
	memcpy(r, m, sizeof r);
	if (r[0] > x0) x0 = r[0];
	if (r[1] > y0) y0 = r[1];
	if (r[2] < x1) x1 = r[2];
	if (r[3] < y1) y1 = r[3];
	if (x1 < x0 || y1 < y0) meet = false;
	v[0] = t[0] - sx; v[1] = t[1] - sy; v[2] = t[2]; v[3] = t[3];
	v[4] = meet ? (int)x0 - sx : 0; v[5] = meet ? (int)y0 - sy : 0; v[6] = meet ? (int)(x1 - x0) : 0; v[7] = meet ? (int)(y1 - y0) : 0;
	v[8] = (int)r[0] - sx; v[9] = (int)r[1] - sy; v[10] = (int)(r[2] - r[0]); v[11] = (int)(r[3] - r[1]);
	v[12] = meet;
	push_numbers(ctx, v, 13);
	return 1;
}

/* The page's observers look, now that it is laid out. */
static void watch_run(void *pw)
{
	struct page *p = pw;
	uint64_t t0, t1;
	p->watch_due = false;
	if (p->ctx == NULL || p->htmlc == NULL || !p->watching) return;
	duk_context *ctx = p->ctx;
	nsu_getmonotonic_ms(&t0);
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "observers");
	dukky_pcall(ctx, 0, now);
	duk_pop_2(ctx);
	nsu_getmonotonic_ms(&t1);
	p->watch_took = (unsigned)(t1 - t0);
}

static void watch_soon(struct page *p)
{
	if (p == NULL || !p->watching || p->watch_due) return;
	p->watch_due = true;
	/* (at most a quarter of the time, however long they take) */
	guit->misc->schedule(p->watch_took * 3 > 16 ? (int)(p->watch_took > 500 ? 1500 : p->watch_took * 3) : 16, watch_run, p);
}

/* exported interface documented in ossys_native.h */
void ossys_native_laid_out(struct html_content *c)
{
	for (struct page *p = pages; p != NULL; p = p->next)
		if (p->htmlc == c && c != NULL) watch_soon(p);
}

/* The scroll events of what was scrolled: one each, however far it went since the last. */
static void scrolled_run(void *pw)
{
	struct page *p = pw;
	uint64_t t0, t1;
	p->scroll_due = false;
	if (p->ctx == NULL || p->htmlc == NULL) return;
	duk_context *ctx = p->ctx;
	nsu_getmonotonic_ms(&t0);
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "scrolled");
	duk_push_boolean(ctx, p->doc_scrolled);
	p->doc_scrolled = false;
	int n = p->nscrolled;
	p->nscrolled = 0;
	for (int i = 0; i < n; i++) {
		if (!dukky_push_node(ctx, p->scrolled[i])) duk_push_null(ctx);
		dom_node_unref(p->scrolled[i]);
	}
	dukky_pcall(ctx, n + 1, now);
	duk_pop_2(ctx);
	nsu_getmonotonic_ms(&t1);
	p->scroll_took = (unsigned)(t1 - t0);
}

/* exported interface documented in ossys_native.h */
void ossys_native_scrolled(struct html_content *c, struct dom_node *node)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL || p->ctx == NULL) return;
	if (node == NULL) p->doc_scrolled = true;
	else {
		for (int i = 0; i < p->nscrolled; i++) if (p->scrolled[i] == node) node = NULL;
		if (node != NULL && p->nscrolled < (int)(sizeof p->scrolled / sizeof p->scrolled[0])) {
			dom_node_ref(node);
			p->scrolled[p->nscrolled++] = node;
		}
	}
	if (p->scroll_due) return;
	p->scroll_due = true;
	/* (at most half of the time, however long the page's handlers take) */
	guit->misc->schedule(p->scroll_took > 16 ? (int)(p->scroll_took > 500 ? 500 : p->scroll_took) : 16, scrolled_run, p);
}

/* exported interface documented in ossys_native.h */
void ossys_native_window_scrolled(struct browser_window *bw)
{
	if (bw != NULL && bw->current_content != NULL && content_get_type(bw->current_content) == CONTENT_HTML)
		ossys_native_scrolled((struct html_content *)hlcache_handle_get_content(bw->current_content), NULL);
}

/* playerFor(address) -> [the player's address, the places of the page's own (selectors, split by |), our player page's
 * address, the domain of the site's media, what is under the player (a selector)], the address of the page shown in
 * place of this one, or ""], for the page the window shows; that last alone, a string, if no player goes in the page; null if it is
 * no page of a video (desktop/embed.c). */
static duk_ret_t n_player_for(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	char src[96], page[80];
	const char *places, *media, *below;
	nsurl *url = NULL, *other;
	duk_push_null(ctx);
	if (p == NULL || p->win == NULL || p->win->parent != NULL) return 1;
	if (nsurl_create(duk_safe_to_string(ctx, 0), &url) != NSERROR_OK) return 1;
	other = embed_page_for(url);
	if (embed_frame_for(url, src, sizeof src, &places, &media, &below, page, sizeof page)) {
		const char *all[] = { src, places, page, media, below, other != NULL ? nsurl_access(other) : "" };
		duk_push_array(ctx);
		for (int i = 0; i < 6; i++) {
			duk_push_string(ctx, all[i]);
			duk_put_prop_index(ctx, -2, i);
		}
	} else if (other != NULL) {
		duk_push_string(ctx, nsurl_access(other));
	}
	if (other != NULL) nsurl_unref(other);
	nsurl_unref(url);
	return 1;
}

/* exported interface documented in ossys_native.h */
bool ossys_native_player_page(struct html_content *c)
{
	char src[96], page[80];
	const char *places, *media, *below;
	struct page *p = page_of_htmlc(c);
	return p != NULL && p->win != NULL && p->win->parent == NULL &&
			embed_frame_for(content_get_url(&c->base), src, sizeof src, &places, &media, &below, page, sizeof page);
}

/* exported interface documented in ossys_native.h */
void ossys_native_player_show(struct html_content *c)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL || p->ctx == NULL) return;
	duk_context *ctx = p->ctx;
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "playerShow");
	dukky_pcall(ctx, 0, now);
	duk_pop_2(ctx);
}

static void scripts_go(void *pw)
{
	struct page *p = pw;
	if (p->htmlc != NULL) html_scripts_go(p->htmlc);
}

/* scriptsGo(ms): the page's own scripts, kept while the player started, run then. */
static duk_ret_t n_scripts_go(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	if (p != NULL && p->htmlc != NULL && p->htmlc->scripts_wait) guit->misc->schedule(duk_to_int(ctx, 0), scripts_go, p);
	return 0;
}

/* watch(whether): observers are to look after every layout; and, when true, soon. */
static duk_ret_t n_watch(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	if (p == NULL) return 0;
	p->watching = duk_to_boolean(ctx, 0);
	watch_soon(p);
	return 0;
}

/* (OSSys) elementAt(x, y) (document coordinates) -> the element drawn there (the deepest under the point,
 * as NetSurf finds what is under the pointer, transforms taken into account), or null. */
static duk_ret_t n_element_at(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int x = duk_to_int(ctx, 0), y = duk_to_int(ctx, 1), bx = 0, by = 0;
	struct box *b, *next, *hit = NULL;
	if (!laid_out(p) || p->htmlc->layout == NULL) { duk_push_null(ctx); return 1; }
	b = p->htmlc->layout;
	bx = b->margin[LEFT];
	by = b->margin[TOP];
	while ((next = html_layer_box_at(p->htmlc, b, x, y, &bx, &by)) != NULL) {
		b = next;
		if (b->node != NULL) hit = b;
	}
	if (hit == NULL) { duk_push_null(ctx); return 1; }
	struct dom_node *n = hit->node;
	dom_node_type t;
	dom_node_ref(n);
	while (n != NULL && dom_node_get_node_type(n, &t) == DOM_NO_ERR && t != DOM_ELEMENT_NODE) {
		struct dom_node *up = NULL;
		dom_node_get_parent_node(n, &up);
		dom_node_unref(n);
		n = up;
	}
	if (n == NULL || !dukky_push_node(ctx, n)) duk_push_null(ctx);
	if (n != NULL) dom_node_unref(n);
	return 1;
}

static bool element_named(struct dom_node *n, const char *name)
{
	dom_string *s = NULL;
	bool is = false;
	if (dom_node_get_node_name(n, &s) == DOM_NO_ERR && s != NULL) {
		is = strcasecmp(dom_string_data(s), name) == 0;
		dom_string_unref(s);
	}
	return is;
}

/* offsetParent(element) -> the element its offsets are from (the nearest positioned ancestor, a table
 * cell or table for one that is not positioned, else the body), or null. */
static duk_ret_t n_offset_parent(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct dom_node *n = node_arg(ctx, 0);
	struct box *b = box_of(p, n);
	if (b == NULL || b->style == NULL || element_named(n, "body") || element_named(n, "html") ||
	    css_computed_position(b->style) == CSS_POSITION_FIXED) {
		duk_push_null(ctx);
		return 1;
	}
	bool positioned = css_computed_position(b->style) != CSS_POSITION_STATIC;
	struct dom_node *a = NULL, *next = NULL;
	dom_node_get_parent_node(n, &a);
	while (a != NULL) {
		dom_node_type t;
		if (dom_node_get_node_type(a, &t) != DOM_NO_ERR || t != DOM_ELEMENT_NODE) break;
		struct box *ab = box_for_node(a);
		if (element_named(a, "body") ||
		    (ab != NULL && ab->style != NULL && css_computed_position(ab->style) != CSS_POSITION_STATIC) ||
		    (!positioned && (element_named(a, "td") || element_named(a, "th") || element_named(a, "table")))) {
			bool ok = dukky_push_node(ctx, a);
			dom_node_unref(a);
			if (!ok) duk_push_null(ctx);
			return 1;
		}
		dom_node_get_parent_node(a, &next);
		dom_node_unref(a);
		a = next;
	}
	if (a != NULL) dom_node_unref(a);
	duk_push_null(ctx);
	return 1;
}

/* The window's scroll offset and visible size. */
static void window_view(struct page *p, int *sx, int *sy, int *w, int *h)
{
	struct browser_window *bw = p != NULL ? p->win : NULL;
	*sx = *sy = 0;
	*w = 1024;
	*h = 768;
	if (bw == NULL) return;
	if (bw->window != NULL) {
		guit->window->get_scroll(bw->window, sx, sy);
	} else {
		*sx = bw->scroll_x != NULL ? scrollbar_get_offset(bw->scroll_x) : 0;
		*sy = bw->scroll_y != NULL ? scrollbar_get_offset(bw->scroll_y) : 0;
	}
	browser_window_get_dimensions(bw, w, h);
	float scale = bw->scale > 0 ? bw->scale : 1;
	*sx /= scale; *sy /= scale; *w /= scale; *h /= scale;
}

/* viewport(layout) -> [innerWidth, innerHeight, scrollX, scrollY, document width, document height]. With layout
 * false, only the window's size is wanted, which no layout changes: the page is not laid out first. */
static duk_ret_t n_viewport(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int v[6];
	bool layout = !duk_is_boolean(ctx, 0) || duk_to_boolean(ctx, 0);
	window_view(p, &v[2], &v[3], &v[0], &v[1]);
	v[4] = v[0];
	v[5] = v[1];
	if (layout && laid_out(p)) {
		v[4] = p->htmlc->base.width > v[0] ? p->htmlc->base.width : v[0];
		v[5] = p->htmlc->base.height > v[1] ? p->htmlc->base.height : v[1];
	}
	push_numbers(ctx, v, 6);
	return 1;
}

/* scrollWindow(x, y): the window scrolled to there (kept within the document). */
static duk_ret_t n_scroll_window(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct browser_window *bw = p != NULL ? p->win : NULL;
	int x = duk_to_int(ctx, 0), y = duk_to_int(ctx, 1);
	if (bw == NULL || !laid_out(p)) return 0;
	int sx, sy, w, h;
	window_view(p, &sx, &sy, &w, &h);
	int dw = p->htmlc->base.width, dh = p->htmlc->base.height;
	if (x > dw - w) x = dw - w;
	if (y > dh - h) y = dh - h;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	float scale = bw->scale > 0 ? bw->scale : 1;
	if (bw->window != NULL) {
		struct rect r = { (int)(x * scale), (int)(y * scale), (int)(x * scale), (int)(y * scale) };
		guit->window->set_scroll(bw->window, &r);
	} else {
		if (bw->scroll_x != NULL) scrollbar_set(bw->scroll_x, x, false);
		if (bw->scroll_y != NULL) scrollbar_set(bw->scroll_y, y, false);
	}
	return 0;
}

/* htmldda(object): the object, from now on one that says it is undefined (document.all). */
static duk_ret_t n_htmldda(duk_context *ctx)
{
	JSContext *qc = duk_quickjs_context(ctx);
	JSValueConst v = duk_quickjs_value(ctx, 0);
	JS_SetIsHTMLDDA(qc, v);
	duk_quickjs_push(ctx, JS_DupValue(qc, v));
	return 1;
}

/* scrollElement(element, left, top): a scrolling element's own scroll (where it has scroll bars). */
static duk_ret_t n_scroll_element(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct box *b = box_of(p, node_arg(ctx, 0));
	if (b == NULL) return 0;
	/* (a scroll container not yet drawn has no scrollbars yet: made now, as drawing would) */
	if (b->style != NULL && (b->scroll_x == NULL || b->scroll_y == NULL)) {
		uint8_t ox = box_overflow_x(b), oy = box_overflow_y(b);
		bool bottom = ox == CSS_OVERFLOW_SCROLL || (ox == CSS_OVERFLOW_AUTO && box_hscrollbar_present(b));
		bool right = oy == CSS_OVERFLOW_SCROLL || (oy == CSS_OVERFLOW_AUTO && box_vscrollbar_present(b));
		if (((bottom && b->scroll_x == NULL) || (right && b->scroll_y == NULL)) && b->parent != NULL)
			box_handle_scrollbars((struct content *)p->htmlc, b, bottom, right);
	}
	if (b->scroll_x != NULL && !duk_is_undefined(ctx, 1) && !duk_is_null(ctx, 1)) scrollbar_set(b->scroll_x, duk_to_int(ctx, 1), false);
	if (b->scroll_y != NULL && !duk_is_undefined(ctx, 2) && !duk_is_null(ctx, 2)) scrollbar_set(b->scroll_y, duk_to_int(ctx, 2), false);
	return 0;
}

/* ---- computed style ------------------------------------------------------------- */

static void put(duk_context *ctx, const char *name, const char *value)
{
	duk_push_string(ctx, value);
	duk_put_prop_string(ctx, -2, name);
}

static void put_px(duk_context *ctx, const char *name, double px)
{
	char buf[32];
	snprintf(buf, sizeof buf, "%.2f", px);
	char *e = buf + strlen(buf) - 1;
	while (*e == '0') *e-- = 0;
	if (*e == '.') *e = 0;
	if (strcmp(buf, "-0") == 0) strcpy(buf, "0");
	strcat(buf, "px");
	put(ctx, name, buf);
}

static void put_colour(duk_context *ctx, const char *name, css_color c)
{
	char buf[48];
	unsigned a = (c >> 24) & 0xff, r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff;
	if (a == 255) snprintf(buf, sizeof buf, "rgb(%u, %u, %u)", r, g, b);
	else if (a == 0) snprintf(buf, sizeof buf, "rgba(%u, %u, %u, 0)", r, g, b);
	else snprintf(buf, sizeof buf, "rgba(%u, %u, %u, %.3g)", r, g, b, a / 255.0);
	put(ctx, name, buf);
}

/* (OSSys) SVG's paint, of fill and stroke: none, a colour (currentcolor as the element's colour, as
 * browsers give it), url("...") with what stands for it where it is not found. */
static void put_paint(duk_context *ctx, const char *name, uint8_t type, css_color c, lwc_string *url,
		css_color current)
{
	char buf[600], fb[48];
	if (type == CSS_PAINT_NONE) { put(ctx, name, "none"); return; }
	if (type == CSS_PAINT_COLOR) { put_colour(ctx, name, c); return; }
	if (type == CSS_PAINT_CURRENT_COLOR || url == NULL) { put_colour(ctx, name, current); return; }
	fb[0] = 0;
	if (type == CSS_PAINT_URL_NONE) snprintf(fb, sizeof fb, " none");
	else if (type == CSS_PAINT_URL_COLOR || type == CSS_PAINT_URL_CURRENT_COLOR) {
		css_color f = type == CSS_PAINT_URL_COLOR ? c : current;
		unsigned a = (f >> 24) & 0xff, r = (f >> 16) & 0xff, g = (f >> 8) & 0xff, b = f & 0xff;
		if (a == 255) snprintf(fb, sizeof fb, " rgb(%u, %u, %u)", r, g, b);
		else snprintf(fb, sizeof fb, " rgba(%u, %u, %u, %.3g)", r, g, b, a / 255.0);
	}
	snprintf(buf, sizeof buf, "url(\"%.*s\")%s", (int) (lwc_string_length(url) < 500 ? lwc_string_length(url) : 500),
			lwc_string_data(url), fb);
	put(ctx, name, buf);
}

static void put_enum(duk_context *ctx, const char *name, uint8_t v, const char *const *names, size_t n)
{
	put(ctx, name, v < n && names[v] != NULL ? names[v] : "");
}
#define PUT_ENUM(name, v, ...) do { static const char *const t_[] = { __VA_ARGS__ }; put_enum(ctx, name, v, t_, sizeof t_ / sizeof t_[0]); } while (0)

/* A length as px (percentages as they are). */
/* (OSSys) The keyword of a width, height or one of their limits that is an
 * intrinsic size (they number alike), or NULL. */
static const char *size_keyword(uint8_t type)
{
	switch (type) {
	case CSS_WIDTH_MIN_CONTENT: return "min-content";
	case CSS_WIDTH_MAX_CONTENT: return "max-content";
	case CSS_WIDTH_FIT_CONTENT: return "fit-content";
	default: return NULL;
	}
}

static void put_len(duk_context *ctx, struct page *p, const css_computed_style *s, const char *name, css_fixed len, css_unit unit)
{
	if (unit == CSS_UNIT_PCT) {
		char buf[32];
		snprintf(buf, sizeof buf, "%g%%", FIXTOFLT(len));
		put(ctx, name, buf);
		return;
	}
	put_px(ctx, name, FIXTOFLT(css_unit_len2css_px(s, &p->htmlc->unit_len_ctx, len, unit)));
}

/* A gradient, kept by libcss as a background image's string in a form of its own (html/gradient.h), as
 * CSS ("linear-gradient(90deg, rgb(255, 0, 0), rgba(0, 0, 255, 0.5) 30%)"); NULL if it is not one. */
static char *gradient_css(lwc_string *image)
{
	const char *s = lwc_string_data(image), *name;
	size_t cap = lwc_string_length(image) * 3 + 64, n = 0;
	char *out;
	bool first = true;
	if (!html_gradient_is(image)) return NULL;
	out = malloc(cap);
	if (out == NULL) return NULL;
#define OUT(...) (n += snprintf(out + n, n < cap ? cap - n : 0, __VA_ARGS__))
	name = s;
	s = strchr(s, '(') + 1;
	OUT("%.*s", (int)(s - name), name);
	if (strncmp(s, "a=", 2) == 0) {
		char *end;
		double deg = strtod(s + 2, &end);
		OUT("%gdeg", deg);
		s = end;
		first = false;
	} else if (strncmp(s, "c=", 2) == 0) {
		OUT("to %s %s", s[2] == 'l' ? "left" : "right", s[3] == 't' ? "top" : "bottom");
		s += 4;
		first = false;
	} else if (strncmp(s, "circle", 6) == 0 || strncmp(s, "ellipse", 7) == 0) {
		const char *p = strchr(s, ';');
		OUT("%.*s", (int)(p - s), s);
		if (strncmp(p, ";s=", 3) == 0) {
			const char *e = strchr(p + 3, ';');
			OUT(" %.*s", (int)(e - (p + 3)), p + 3);
			p = e;
		}
		if (strncmp(p, ";p=", 3) == 0) {
			const char *e = strchr(p + 3, ';');
			if (e == NULL) e = p + strlen(p);
			OUT(" at %.*s", (int)(e - (p + 3)), p + 3);
			p = e;
		}
		s = p;
		first = false;
	}
	while (*s == ';') {
		const char *e;
		s++;
		e = s + strcspn(s, ";)");
		OUT("%s", first ? "" : ", ");
		first = false;
		if (*s == '#') {
			unsigned long c = strtoul(s + 1, NULL, 16);
			unsigned a = c & 0xff;
			if (a == 255) OUT("rgb(%lu, %lu, %lu)", c >> 24, (c >> 16) & 0xff, (c >> 8) & 0xff);
			else OUT("rgba(%lu, %lu, %lu, %g)", c >> 24, (c >> 16) & 0xff, (c >> 8) & 0xff, a / 255.0);
			s += 9;
		} else if (strncmp(s, "currentcolor", 12) == 0) {
			OUT("currentcolor");
			s += 12;
		}
		OUT("%.*s", (int)(e - s), s);
		s = e;
	}
	OUT(")");
#undef OUT
	if (n >= cap) { free(out); return NULL; }
	return out;
}

/* (OSSys) A transition's or animation's list, as libcss keeps it (items ended by ";": seconds,
 * timing functions as "l", "c..." or "s...", "inf"), as CSS writes it; kind 's' seconds, 'e' timing
 * functions, 'n' counts, 'w' words. */
static void put_anim(duk_context *ctx, const char *name, lwc_string *text, char kind, const char *dflt)
{
	char out[512];
	size_t n = 0;
	const char *d, *end;
	if (text == NULL) { put(ctx, name, dflt); return; }
	d = lwc_string_data(text);
	end = d + lwc_string_length(text);
	out[0] = 0;
	while (d < end && n < sizeof out - 64) {
		const char *semi = memchr(d, ';', end - d);
		size_t len = semi != NULL ? (size_t)(semi - d) : (size_t)(end - d);
		char item[96];
		snprintf(item, sizeof item, "%.*s", (int)len, d);
		if (n > 0) n += snprintf(out + n, sizeof out - n, ", ");
		if (kind == 's') {
			n += snprintf(out + n, sizeof out - n, "%gs", strtod(item, NULL));
		} else if (kind == 'n') {
			n += snprintf(out + n, sizeof out - n, "%s", strcmp(item, "inf") == 0 ? "infinite" : item);
		} else if (kind == 'e') {
			static const struct { const char *k, *css; } named[] = {
				{ "c0.25,0.1,0.25,1", "ease" }, { "l", "linear" }, { "c0.42,0,1,1", "ease-in" },
				{ "c0,0,0.58,1", "ease-out" }, { "c0.42,0,0.58,1", "ease-in-out" },
			};
			static const char *const pos[] = { "jump-start", "end", "jump-none", "jump-both" };
			size_t k;
			for (k = 0; k < sizeof named / sizeof named[0]; k++)
				if (strcmp(item, named[k].k) == 0) break;
			if (k < sizeof named / sizeof named[0]) {
				n += snprintf(out + n, sizeof out - n, "%s", named[k].css);
			} else if (item[0] == 'c') {
				double a[4] = { 0 };
				sscanf(item + 1, "%lf,%lf,%lf,%lf", &a[0], &a[1], &a[2], &a[3]);
				n += snprintf(out + n, sizeof out - n, "cubic-bezier(%g, %g, %g, %g)", a[0], a[1], a[2], a[3]);
			} else if (item[0] == 's') {
				int steps = 1, at = 1;
				sscanf(item + 1, "%d,%d", &steps, &at);
				if (at == 1) n += snprintf(out + n, sizeof out - n, "steps(%d)", steps);
				else n += snprintf(out + n, sizeof out - n, "steps(%d, %s)", steps, pos[at & 3]);
			}
		} else {
			n += snprintf(out + n, sizeof out - n, "%s", item);
		}
		d = semi != NULL ? semi + 1 : end;
	}
	put(ctx, name, out);
}

/* computedStyle(element) -> {property: value}: the element's style as NetSurf computed it, lengths
 * in px (the box's own where it has one), colours as rgb(); null before the page is laid out. One
 * with no box (display none, or inside one), and any while the box tree is being built again and the
 * time for layouts is spent, has its style selected for the asking, and its lengths are as the style says. */
static duk_ret_t n_computed_style(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct dom_node *n = node_arg(ctx, 0);
	static char by[64];
	snprintf(by, sizeof by, "computed_style:%s", duk_is_string(ctx, 1) ? duk_get_string(ctx, 1) : "*");
	if (n == NULL || p == NULL || p->htmlc == NULL) { duk_push_null(ctx); return 1; }
	bool fresh = (laid_out_by = by, laid_out_(p));
	struct box *b = fresh ? box_for_node(n) : NULL;
	const css_computed_style *s = b != NULL ? b->style : NULL;
	bool boxed = s != NULL;
	/* (display: contents: its own style, kept in a box in no tree) */
	struct box *cb = fresh && b == NULL ? box_contents_for_node(n) : NULL;
	if (cb != NULL) s = cb->style;
	/* (OSSys: an element inside an inline SVG, which has no box: its style selected, as its
	 * picture was given it) */
	css_select_results *svgres = fresh && !boxed && cb == NULL ? html_svg_style(p->htmlc, n) : NULL;
	/* (any other with no box: in a box of its own that is in no tree) */
	css_select_results *sel = !boxed && cb == NULL && svgres == NULL ? html_style_without_box(p->htmlc, n) : NULL;
	bool loose = sel != NULL && sel->styles[CSS_PSEUDO_ELEMENT_NONE] != NULL;
	struct box lone, over;
	if (loose) {
		memset(&lone, 0, sizeof lone);
		memset(&over, 0, sizeof over);
		s = lone.style = sel->styles[CSS_PSEUDO_ELEMENT_NONE];
		lone.type = BOX_INLINE;
		lone.parent = &over;
		b = &lone;
		boxed = true;
	}
	if (!boxed && fresh) {
		/* (The nearest ancestor with a box: what is inherited is its.) */
		struct dom_node *a = NULL, *next = NULL;
		dom_node_get_parent_node(n, &a);
		while (a != NULL && s == NULL) {
			struct box *ab = box_for_node(a);
			if (ab != NULL && ab->style != NULL) { s = ab->style; break; }
			dom_node_get_parent_node(a, &next);
			dom_node_unref(a);
			a = next;
		}
		if (a != NULL) dom_node_unref(a);
	}
	if (svgres != NULL) s = svgres->styles[CSS_PSEUDO_ELEMENT_NONE];
	if (s == NULL) {
		if (sel != NULL) css_select_results_destroy(sel);
		duk_push_null(ctx);
		return 1;
	}
	css_fixed len = 0;
	css_unit unit = CSS_UNIT_PX;
	css_color c = 0;
	int32_t z = 0;
	duk_push_object(ctx);

	if (cb != NULL) put(ctx, "display", "contents");
	else if (!boxed && svgres == NULL) put(ctx, "display", "none");
	else if (!boxed) PUT_ENUM("display", css_computed_display(s, false), "", "inline", "block", "list-item", "run-in", "inline-block",
		 "table", "inline-table", "table-row-group", "table-header-group", "table-footer-group", "table-row",
		 "table-column-group", "table-column", "table-cell", "table-caption", "none", "flex", "inline-flex", "grid", "inline-grid");
	else PUT_ENUM("display", css_computed_display(s, b->parent == NULL), "", "inline", "block", "list-item", "run-in", "inline-block",
		 "table", "inline-table", "table-row-group", "table-header-group", "table-footer-group", "table-row",
		 "table-column-group", "table-column", "table-cell", "table-caption", "none", "flex", "inline-flex", "grid", "inline-grid");
	PUT_ENUM("position", boxed ? css_computed_position(s) : CSS_POSITION_STATIC, "", "static", "relative", "absolute", "fixed", "sticky");
	PUT_ENUM("float", boxed ? css_computed_float(s) : CSS_FLOAT_NONE, "", "left", "right", "none");
	PUT_ENUM("clear", boxed ? css_computed_clear(s) : 1, "", "none", "left", "right", "both");
	PUT_ENUM("visibility", css_computed_visibility(s), "", "visible", "hidden", "collapse");
	PUT_ENUM("overflow-x", boxed ? css_computed_overflow_x(s) : CSS_OVERFLOW_VISIBLE, "", "visible", "hidden", "scroll", "auto");
	PUT_ENUM("overflow-y", boxed ? css_computed_overflow_y(s) : CSS_OVERFLOW_VISIBLE, "", "visible", "hidden", "scroll", "auto");
	PUT_ENUM("box-sizing", boxed ? css_computed_box_sizing(s) : CSS_BOX_SIZING_CONTENT_BOX, "", "content-box", "border-box");
	PUT_ENUM("white-space", css_computed_white_space(s), "", "normal", "pre", "nowrap", "pre-wrap", "pre-line");
	PUT_ENUM("text-align", css_computed_text_align(s), "", "start", "left", "right", "center", "justify", "start", "-libcss-left", "-libcss-center", "-libcss-right");
	PUT_ENUM("text-transform", css_computed_text_transform(s), "", "capitalize", "uppercase", "lowercase", "none");
	PUT_ENUM("font-style", css_computed_font_style(s), "", "normal", "italic", "oblique");
	PUT_ENUM("font-variant", css_computed_font_variant(s), "", "normal", "small-caps");
	PUT_ENUM("font-weight", css_computed_font_weight(s), "", "400", "700", "700", "100", "100", "200", "300", "400", "500", "600", "700", "800", "900");
	PUT_ENUM("direction", css_computed_direction(s), "", "ltr", "rtl");
	{ lwc_string **urls = NULL; PUT_ENUM("cursor", css_computed_cursor(s, &urls), "", "auto", "crosshair", "default", "pointer", "move", "e-resize", "ne-resize", "nw-resize",
		 "n-resize", "se-resize", "sw-resize", "s-resize", "w-resize", "text", "wait", "help", "progress"); }
	PUT_ENUM("list-style-type", css_computed_list_style_type(s), "", "disc", "circle", "square", "decimal", "decimal-leading-zero",
		 "lower-roman", "upper-roman", "lower-greek", "lower-latin", "upper-latin", "armenian", "georgian", "lower-alpha", "upper-alpha", "none");
	PUT_ENUM("flex-direction", boxed ? css_computed_flex_direction(s) : 1, "", "row", "row-reverse", "column", "column-reverse");
	PUT_ENUM("flex-wrap", boxed ? css_computed_flex_wrap(s) : 1, "", "nowrap", "wrap", "wrap-reverse");
	PUT_ENUM("justify-content", boxed ? css_computed_justify_content(s) : 1, "", "flex-start", "flex-end", "center", "space-between", "space-around", "space-evenly", "start");
	PUT_ENUM("align-items", boxed ? css_computed_align_items(s) : 1, "", "stretch", "flex-start", "flex-end", "center", "baseline");
	PUT_ENUM("align-self", boxed ? css_computed_align_self(s) : 6, "", "stretch", "flex-start", "flex-end", "center", "baseline", "auto");
	/* (OSSys) CSS Grid's keywords */
	PUT_ENUM("justify-items", boxed ? css_computed_justify_items(s) : 1, "", "stretch", "start", "end", "center", "baseline");
	PUT_ENUM("justify-self", boxed ? css_computed_justify_self(s) : 6, "", "stretch", "start", "end", "center", "baseline", "auto");
	PUT_ENUM("grid-auto-flow", boxed ? css_computed_grid_auto_flow(s) : 1, "", "row", "column", "row dense", "column dense");
	PUT_ENUM("border-collapse", css_computed_border_collapse(s), "", "separate", "collapse");
	PUT_ENUM("table-layout", boxed ? css_computed_table_layout(s) : 1, "", "auto", "fixed");
	{
		uint8_t d = css_computed_text_decoration(s);
		char buf[64] = "";
		if (d & CSS_TEXT_DECORATION_UNDERLINE) strcat(buf, "underline ");
		if (d & CSS_TEXT_DECORATION_OVERLINE) strcat(buf, "overline ");
		if (d & CSS_TEXT_DECORATION_LINE_THROUGH) strcat(buf, "line-through ");
		if (buf[0]) buf[strlen(buf) - 1] = 0; else strcpy(buf, "none");
		put(ctx, "text-decoration-line", buf);
		put(ctx, "text-decoration", buf);
	}
	{
		css_fixed o = INTTOFIX(1);
		if (boxed || svgres != NULL) css_computed_opacity(s, &o);
		char buf[16];
		snprintf(buf, sizeof buf, "%g", FIXTOFLT(o));
		put(ctx, "opacity", buf);
	}
	/* (OSSys) object-fit, aspect-ratio and transform (as the matrix it comes to, as browsers give it) */
	PUT_ENUM("object-fit", boxed ? css_computed_object_fit(s) : CSS_OBJECT_FIT_FILL, "", "fill", "contain", "cover", "none",
		 "scale-down");
	PUT_ENUM("scrollbar-width", css_computed_scrollbar_width(s), "", "auto", "thin", "none");	/* (OSSys) */
	PUT_ENUM("container-type", css_computed_container_type(s), "", "normal", "inline-size", "size");	/* (OSSys) */
	{
		lwc_string *names = NULL;
		css_computed_container_name(s, &names);
		put(ctx, "container-name", names != NULL ? lwc_string_data(names) : "none");
	}
	PUT_ENUM("isolation", css_computed_isolation(s), "", "auto", "isolate");	/* (OSSys) */
	PUT_ENUM("pointer-events", css_computed_pointer_events(s), "", "auto", "none", "all");	/* (OSSys) */
	{
		/* (kept with single spaces; a browser gives the list with commas) */
		lwc_string *names = NULL;
		char buf[600];
		size_t n = 0;
		css_computed_will_change(s, &names);
		if (names != NULL) {
			const char *d = lwc_string_data(names);
			for (size_t i = 0; i < lwc_string_length(names) && n + 3 < sizeof buf; i++) {
				if (d[i] == ' ')
					buf[n++] = ',';
				buf[n++] = d[i];
			}
		}
		buf[n] = 0;
		put(ctx, "will-change", n > 0 ? buf : "auto");
	}
	{
		css_fixed r = 0;
		char buf[32];
		if (boxed && css_computed_aspect_ratio(s, &r) == CSS_ASPECT_RATIO_RATIO) {
			snprintf(buf, sizeof buf, "%g / 1", FIXTOFLT(r));
			put(ctx, "aspect-ratio", buf);
		} else {
			put(ctx, "aspect-ratio", "auto");
		}
	}
	{
		float m[6];
		char buf[160];
		if (boxed && html_box_transform(&p->htmlc->unit_len_ctx, b, m)) {
			/* (html_box_transform's is about the box's own origin; the matrix browsers give is
			 * about transform-origin) */
			float ox, oy;
			html_box_transform_origin(&p->htmlc->unit_len_ctx, b, &ox, &oy);
			float e = m[4] - (ox - (m[0] * ox + m[2] * oy)), f = m[5] - (oy - (m[1] * ox + m[3] * oy));
			float v[6] = { m[0], m[1], m[2], m[3], e, f };
			for (int i = 0; i < 6; i++) v[i] = fabsf(v[i]) < 1e-5f ? 0 : roundf(v[i] * 1e5f) / 1e5f;
			snprintf(buf, sizeof buf, "matrix(%g, %g, %g, %g, %g, %g)", v[0], v[1], v[2], v[3], v[4], v[5]);
			put(ctx, "transform", buf);
		} else {
			put(ctx, "transform", "none");
		}
	}
	if (boxed && css_computed_z_index(s, &z) == CSS_Z_INDEX_SET) {
		char buf[16];
		snprintf(buf, sizeof buf, "%d", FIXTOINT(z));
		put(ctx, "z-index", buf);
	} else {
		put(ctx, "z-index", "auto");
	}
	if (boxed) {
		css_fixed g = 0, k = 0;
		char buf[16];
		css_computed_flex_grow(s, &g);
		css_computed_flex_shrink(s, &k);
		snprintf(buf, sizeof buf, "%g", FIXTOFLT(g)); put(ctx, "flex-grow", buf);
		snprintf(buf, sizeof buf, "%g", FIXTOFLT(k)); put(ctx, "flex-shrink", buf);
		if (css_computed_order(s, &z) == CSS_ORDER_SET) { snprintf(buf, sizeof buf, "%d", (int)z); put(ctx, "order", buf); }
	}

	/* (OSSys) transitions and animations, as CSS writes them */
	{
		lwc_string *t;
		t = NULL; css_computed_transition_property(s, &t); put_anim(ctx, "transition-property", t, 'w', "all");
		t = NULL; css_computed_transition_duration(s, &t); put_anim(ctx, "transition-duration", t, 's', "0s");
		t = NULL; css_computed_transition_timing_function(s, &t); put_anim(ctx, "transition-timing-function", t, 'e', "ease");
		t = NULL; css_computed_transition_delay(s, &t); put_anim(ctx, "transition-delay", t, 's', "0s");
		t = NULL; css_computed_animation_name(s, &t); put_anim(ctx, "animation-name", t, 'w', "none");
		t = NULL; css_computed_animation_duration(s, &t); put_anim(ctx, "animation-duration", t, 's', "0s");
		t = NULL; css_computed_animation_timing_function(s, &t); put_anim(ctx, "animation-timing-function", t, 'e', "ease");
		t = NULL; css_computed_animation_delay(s, &t); put_anim(ctx, "animation-delay", t, 's', "0s");
		t = NULL; css_computed_animation_iteration_count(s, &t); put_anim(ctx, "animation-iteration-count", t, 'n', "1");
		t = NULL; css_computed_animation_direction(s, &t); put_anim(ctx, "animation-direction", t, 'w', "normal");
		t = NULL; css_computed_animation_fill_mode(s, &t); put_anim(ctx, "animation-fill-mode", t, 'w', "none");
		t = NULL; css_computed_animation_play_state(s, &t); put_anim(ctx, "animation-play-state", t, 'w', "running");
	}

	css_computed_color(s, &c);
	put_colour(ctx, "color", c);
	/* (OSSys) SVG's painting properties, inherited, which every element has */
	{
		css_color pc = 0;
		lwc_string *url = NULL;
		css_fixed v = INTTOFIX(1);
		char buf[32];
		uint8_t t = css_computed_fill(s, &pc, &url);
		put_paint(ctx, "fill", t, pc, url, c);
		pc = 0; url = NULL;
		t = css_computed_stroke(s, &pc, &url);
		put_paint(ctx, "stroke", t, pc, url, c);
		css_computed_fill_opacity(s, &v);
		snprintf(buf, sizeof buf, "%g", FIXTOFLT(v) < 0 ? 0 : FIXTOFLT(v) > 1 ? 1 : FIXTOFLT(v));
		put(ctx, "fill-opacity", buf);
		v = INTTOFIX(1);
		css_computed_stroke_opacity(s, &v);
		snprintf(buf, sizeof buf, "%g", FIXTOFLT(v) < 0 ? 0 : FIXTOFLT(v) > 1 ? 1 : FIXTOFLT(v));
		put(ctx, "stroke-opacity", buf);
		len = INTTOFIX(1); unit = CSS_UNIT_PX;
		css_computed_stroke_width(s, &len, &unit);
		if (unit == CSS_UNIT_PCT) { snprintf(buf, sizeof buf, "%g%%", FIXTOFLT(len)); put(ctx, "stroke-width", buf); }
		else put_len(ctx, p, s, "stroke-width", len, unit);
		put(ctx, "fill-rule", css_computed_fill_rule(s) == CSS_FILL_RULE_EVENODD ? "evenodd" : "nonzero");
	}
	if (boxed) {
		css_computed_background_color(s, &c);
		put_colour(ctx, "background-color", c);
	} else {
		put(ctx, "background-color", "rgba(0, 0, 0, 0)");
	}
	{
		lwc_string *url = NULL;
		css_computed_background_image(s, &url);
		char *gv = boxed && url != NULL ? gradient_css(url) : NULL;
		if (gv != NULL) {
			put(ctx, "background-image", gv);
			free(gv);
		} else if (boxed && url != NULL && lwc_string_length(url) > 10 &&
				strncmp(lwc_string_data(url), "image-set(", 10) == 0) {
			/* (OSSys) libcss's "image-set(<density> <type> <url>\n...)", as browsers give it */
			const char *q = lwc_string_data(url) + 10, *end = lwc_string_data(url) + lwc_string_length(url) - 1;
			size_t cap = lwc_string_length(url) * 2 + 64, n = 0;
			char *v = malloc(cap);
			if (v != NULL) {
				n += snprintf(v + n, cap - n, "image-set(");
				while (q < end) {
					const char *nl = memchr(q, '\n', end - q), *s1, *s2;
					if (nl == NULL) nl = end;
					s1 = memchr(q, ' ', nl - q);
					s2 = s1 != NULL ? memchr(s1 + 1, ' ', nl - s1 - 1) : NULL;
					if (s2 != NULL) {
						n += snprintf(v + n, cap - n, "%surl(\"%.*s\") %.*sx", n > 10 ? ", " : "",
							(int) (nl - s2 - 1), s2 + 1, (int) (s1 - q), q);
						if (!(s2 - s1 == 2 && s1[1] == '*'))
							n += snprintf(v + n, cap - n, " type(\"%.*s\")", (int) (s2 - s1 - 1), s1 + 1);
					}
					q = nl + 1;
				}
				snprintf(v + n, cap - n, ")");
				put(ctx, "background-image", v);
				free(v);
			}
		} else if (boxed && url != NULL) {
			size_t l = lwc_string_length(url) + 8;
			char *v = malloc(l);
			snprintf(v, l, "url(\"%.*s\")", (int)lwc_string_length(url), lwc_string_data(url));
			put(ctx, "background-image", v);
			free(v);
		} else {
			put(ctx, "background-image", "none");
		}
	}

	/* Fonts. */
	if (css_computed_font_size(s, &len, &unit) == CSS_FONT_SIZE_DIMENSION) put_len(ctx, p, s, "font-size", len, unit);
	double font_px = FIXTOFLT(css_unit_len2css_px(s, &p->htmlc->unit_len_ctx, len, unit));
	switch (css_computed_line_height(s, &len, &unit)) {
	case CSS_LINE_HEIGHT_NUMBER: put_px(ctx, "line-height", FIXTOFLT(len) * font_px); break;
	case CSS_LINE_HEIGHT_DIMENSION: put_len(ctx, p, s, "line-height", len, unit); break;
	default: put(ctx, "line-height", "normal"); break;
	}
	{
		lwc_string **names = NULL;
		uint8_t g = css_computed_font_family(s, &names);
		size_t l = 1;
		for (lwc_string **q = names; q != NULL && *q != NULL; q++) l += lwc_string_length(*q) + 4;
		static const char *const generic[] = { "", "serif", "sans-serif", "cursive", "fantasy", "monospace" };
		char *v = malloc(l + 16), *o = v;
		*o = 0;
		for (lwc_string **q = names; q != NULL && *q != NULL; q++) {
			bool space = memchr(lwc_string_data(*q), ' ', lwc_string_length(*q)) != NULL;
			o += sprintf(o, "%s%s%.*s%s", o == v ? "" : ", ", space ? "\"" : "", (int)lwc_string_length(*q), lwc_string_data(*q), space ? "\"" : "");
		}
		if (g < 6 && g > 0) sprintf(o, "%s%s", o == v ? "" : ", ", generic[g]);
		put(ctx, "font-family", v);
		free(v);
	}

	/* The box: used values. */
	static const char *const side[4] = { "top", "right", "bottom", "left" };
	static const char *const border_style[] = { "", "none", "hidden", "dotted", "dashed", "solid", "double", "groove", "ridge", "inset", "outset" };
	char name[40];
	static uint8_t (*const width_of[2])(const css_computed_style *, css_fixed *, css_unit *) = {
		css_computed_width, css_computed_height };
	for (int i = 0; i < 4 && loose; i++) {
		typedef uint8_t (*len_fn)(const css_computed_style *, css_fixed *, css_unit *);
		typedef uint8_t (*col_fn)(const css_computed_style *, css_color *);
		typedef uint8_t (*key_fn)(const css_computed_style *);
		static const len_fn margin[4] = { css_computed_margin_top, css_computed_margin_right, css_computed_margin_bottom, css_computed_margin_left };
		static const len_fn padding[4] = { css_computed_padding_top, css_computed_padding_right, css_computed_padding_bottom, css_computed_padding_left };
		static const len_fn border[4] = { css_computed_border_top_width, css_computed_border_right_width, css_computed_border_bottom_width, css_computed_border_left_width };
		static const col_fn colour[4] = { css_computed_border_top_color, css_computed_border_right_color, css_computed_border_bottom_color, css_computed_border_left_color };
		static const key_fn line[4] = { css_computed_border_top_style, css_computed_border_right_style, css_computed_border_bottom_style, css_computed_border_left_style };
		uint8_t style = line[i](s);
		bool none = style == CSS_BORDER_STYLE_NONE || style == CSS_BORDER_STYLE_HIDDEN;
		snprintf(name, sizeof name, "margin-%s", side[i]);
		if (margin[i](s, &len, &unit) == CSS_MARGIN_SET) put_len(ctx, p, s, name, len, unit); else put(ctx, name, "auto");
		snprintf(name, sizeof name, "padding-%s", side[i]);
		if (padding[i](s, &len, &unit) == CSS_PADDING_SET) put_len(ctx, p, s, name, len, unit); else put(ctx, name, "0px");
		snprintf(name, sizeof name, "border-%s-width", side[i]);
		if (!none && border[i](s, &len, &unit) == CSS_BORDER_WIDTH_WIDTH) put_len(ctx, p, s, name, len, unit); else put(ctx, name, "0px");
		snprintf(name, sizeof name, "border-%s-style", side[i]);
		put(ctx, name, style < sizeof border_style / sizeof border_style[0] ? border_style[style] : "none");
		snprintf(name, sizeof name, "border-%s-color", side[i]);
		colour[i](s, &c);
		put_colour(ctx, name, c);
	}
	for (int i = 0; i < 4 && !loose; i++) {
		snprintf(name, sizeof name, "margin-%s", side[i]);
		put_px(ctx, name, boxed ? b->margin[i] : 0);
		snprintf(name, sizeof name, "padding-%s", side[i]);
		put_px(ctx, name, boxed ? b->padding[i] : 0);
		snprintf(name, sizeof name, "border-%s-width", side[i]);
		put_px(ctx, name, boxed ? b->border[i].width : 0);
		snprintf(name, sizeof name, "border-%s-style", side[i]);
		put(ctx, name, boxed && b->border[i].style < sizeof border_style / sizeof border_style[0] ? border_style[b->border[i].style] : "none");
		snprintf(name, sizeof name, "border-%s-color", side[i]);
		put_colour(ctx, name, boxed ? b->border[i].c : c);
	}
	if (loose) {
		for (int i = 0; i < 2; i++) {
			uint8_t t = width_of[i](s, &len, &unit);
			if (t == CSS_WIDTH_SET) put_len(ctx, p, s, i == 0 ? "width" : "height", len, unit);
			else put(ctx, i == 0 ? "width" : "height", size_keyword(t) != NULL ? size_keyword(t) : "auto");
		}
	} else if (boxed && b->type != BOX_INLINE) {
		bool bb = css_computed_box_sizing(s) == CSS_BOX_SIZING_BORDER_BOX;
		int w = b->width + (bb ? b->padding[LEFT] + b->padding[RIGHT] + b->border[LEFT].width + b->border[RIGHT].width : 0);
		int h = b->height + (bb ? b->padding[TOP] + b->padding[BOTTOM] + b->border[TOP].width + b->border[BOTTOM].width : 0);
		put_px(ctx, "width", w);
		put_px(ctx, "height", h);
	} else {
		put(ctx, "width", "auto");
		put(ctx, "height", "auto");
	}
	{
		static uint8_t (*const offs[4])(const css_computed_style *, css_fixed *, css_unit *) = {
			css_computed_top, css_computed_right, css_computed_bottom, css_computed_left };
		for (int i = 0; i < 4; i++) {
			if (boxed && offs[i](s, &len, &unit) == CSS_TOP_SET) put_len(ctx, p, s, side[i], len, unit);
			else put(ctx, side[i], "auto");
		}
	}
	if (boxed) {
		const char *kw;
		uint8_t t;
		if ((t = css_computed_min_width(s, &len, &unit)) == CSS_MIN_WIDTH_SET) put_len(ctx, p, s, "min-width", len, unit); else put(ctx, "min-width", (kw = size_keyword(t)) ? kw : css_computed_display_static(s) == CSS_DISPLAY_FLEX || css_computed_display_static(s) == CSS_DISPLAY_INLINE_FLEX ? "auto" : "0px");
		if ((t = css_computed_min_height(s, &len, &unit)) == CSS_MIN_HEIGHT_SET) put_len(ctx, p, s, "min-height", len, unit); else put(ctx, "min-height", (kw = size_keyword(t)) ? kw : css_computed_display_static(s) == CSS_DISPLAY_FLEX || css_computed_display_static(s) == CSS_DISPLAY_INLINE_FLEX ? "auto" : "0px");
		if ((t = css_computed_max_width(s, &len, &unit)) == CSS_MAX_WIDTH_SET) put_len(ctx, p, s, "max-width", len, unit); else put(ctx, "max-width", (kw = size_keyword(t)) ? kw : "none");
		if ((t = css_computed_max_height(s, &len, &unit)) == CSS_MAX_HEIGHT_SET) put_len(ctx, p, s, "max-height", len, unit); else put(ctx, "max-height", (kw = size_keyword(t)) ? kw : "none");
	}
	if (css_computed_letter_spacing(s, &len, &unit) == CSS_LETTER_SPACING_SET) put_len(ctx, p, s, "letter-spacing", len, unit); else put(ctx, "letter-spacing", "normal");
	if (css_computed_word_spacing(s, &len, &unit) == CSS_WORD_SPACING_SET) put_len(ctx, p, s, "word-spacing", len, unit); else put(ctx, "word-spacing", "0px");
	if (css_computed_text_indent(s, &len, &unit) == CSS_TEXT_INDENT_SET) put_len(ctx, p, s, "text-indent", len, unit);
	switch (css_computed_vertical_align(s, &len, &unit)) {
	case CSS_VERTICAL_ALIGN_SET: put_len(ctx, p, s, "vertical-align", len, unit); break;
	default: PUT_ENUM("vertical-align", css_computed_vertical_align(s, &len, &unit), "", "baseline", "sub", "super", "top", "text-top", "middle", "bottom", "text-bottom"); break;
	}
	/* Custom properties, as computed (their var() resolved). */
	{
		lwc_string *name, *value;
		for (uint32_t i = 0; css_computed_custom_property_at(s, i, &name, &value); i++) {
			duk_push_lstring(ctx, lwc_string_data(name), lwc_string_length(name));
			duk_push_lstring(ctx, lwc_string_data(value), lwc_string_length(value));
			duk_put_prop(ctx, -3);
		}
	}
	if (svgres != NULL) css_select_results_destroy(svgres);
	if (sel != NULL) css_select_results_destroy(sel);
	return 1;
}

/* ---- the windows of frames -------------------------------------------------------- */

/* A page's frames and iframes are browser windows of their own, each page a context of its own in the one
 * QuickJS runtime. A window of the same origin is given out as itself (its global object); one of another
 * origin as a number, the browser window's address, for which ossys.js makes a stand-in that can only post
 * messages, navigate it and look at its relatives. */

/* The page a browser window has now (the one it is loading, whose scripts run before it is shown, else its
 * current content's), or NULL. */
static bool bw_known(struct browser_window *bw);

static struct page *page_of_bw(struct browser_window *bw)
{
	/* (a window may have gone since it was named: nothing of it is read unless a page is still in it) */
	if (bw == NULL || !bw_known(bw)) return NULL;
	/* (A page that is loading, once its scripts run, is the window's: what is sent there, and what a frame's
	 * contentWindow is, are its, as a browser's are from the moment a navigation's document is made; the page it
	 * replaces stays shown until it is ready, but is gone for scripts.) */
	struct hlcache_handle *h[2] = { bw->loading_content, bw->current_content };
	for (int i = 0; i < 2; i++) {
		if (h[i] == NULL || content_get_type(h[i]) != CONTENT_HTML) continue;
		struct html_content *c = (struct html_content *)hlcache_handle_get_content(h[i]);
		for (struct page *p = pages; p != NULL; p = p->next)
			if (p->win == bw && p->htmlc == c && c != NULL && p->ctx != NULL) return p;
	}
	return NULL;
}

/* Whether a browser window is one of ours (still there: some page is in it). */
static bool bw_known(struct browser_window *bw)
{
	for (struct page *p = pages; p != NULL; p = p->next)
		if (p->win == bw && bw != NULL) return true;
	return false;
}

/* A page's origin ("scheme://host:port", or "null"), malloc'd: about:blank and about:srcdoc have their
 * parent's. */
static char *page_origin(struct page *p)
{
	nsurl *u = doc_url(p);
	for (int i = 0; i < 16 && u != NULL && p != NULL; i++) {
		lwc_string *scheme = nsurl_get_component(u, NSURL_SCHEME);
		bool about = scheme != NULL && strcmp(lwc_string_data(scheme), "about") == 0;
		if (scheme != NULL) lwc_string_unref(scheme);
		if (!about || p->win == NULL || p->win->parent == NULL) break;
		p = page_of_bw(p->win->parent);
		u = doc_url(p);
	}
	char *o = origin_of(u);
	return o != NULL ? o : strdup("null");
}

static bool same_origin(struct page *a, struct page *b)
{
	if (a == NULL || b == NULL) return false;
	if (a == b) return true;
	char *x = page_origin(a), *y = page_origin(b);
	bool same = x != NULL && y != NULL && strcmp(x, "null") != 0 && strcmp(x, y) == 0;
	free(x);
	free(y);
	return same;
}

/* Pushes a browser window as the page p sees it: its global object if of p's origin, else its number;
 * null if there is none. */
static void push_window(duk_context *ctx, struct page *p, struct browser_window *bw)
{
	if (bw == NULL || !bw_known(bw)) { duk_push_null(ctx); return; }
	struct page *t = page_of_bw(bw);
	if (t != NULL && t == p) {
		duk_push_global_object(ctx);
	} else if (t != NULL && same_origin(p, t)) {
		duk_quickjs_push(ctx, JS_GetGlobalObject(duk_quickjs_context(t->ctx)));
	} else {
		duk_push_number(ctx, (double)(uintptr_t)bw);
	}
}

/* The browser window a number names (a stand-in's), if it is still there. */
static struct browser_window *bw_arg(duk_context *ctx, duk_idx_t idx)
{
	if (!duk_is_number(ctx, idx)) return NULL;
	struct browser_window *bw = (struct browser_window *)(uintptr_t)duk_get_number(ctx, idx);
	return bw_known(bw) ? bw : NULL;
}

/* A window's frames and iframes, in no particular order. */
static int children_of(struct browser_window *bw, struct browser_window **out, int most)
{
	int n = 0;
	if (bw == NULL) return 0;
	for (int i = 0; i < bw->iframe_count && n < most; i++) if (bw->iframes[i] != NULL) out[n++] = bw->iframes[i];
	if (bw->children != NULL)
		for (int i = 0; i < bw->rows * bw->cols && n < most; i++) if (bw->children[i] != NULL) out[n++] = bw->children[i];
	return n;
}

/* frameWindow(element) -> the window of a frame or iframe element of this page, as this page sees it. */
static duk_ret_t n_frame_window(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct dom_node *n = node_arg(ctx, 0);
	struct browser_window *kids[256];
	int k = p != NULL ? children_of(p->win, kids, 256) : 0;
	for (int i = 0; i < k && n != NULL; i++)
		if (kids[i]->iframe_node == n) { push_window(ctx, p, kids[i]); return 1; }
	duk_push_null(ctx);
	return 1;
}

/* frameNamed(el) -> whether an iframe with no document of its own was given a window by its name, a link's or a
 * form's target (html_iframe_window_made): what it loads is heard as a frame's with an address is. */
static duk_ret_t n_frame_named(duk_context *ctx)
{
	struct dom_node *n = node_arg(ctx, 0);
	static dom_string *key = NULL;
	void *mark = NULL;
	if (key == NULL && dom_string_create_interned((const uint8_t *) "__ns_key_frame_window", 21, &key) != DOM_NO_ERR) key = NULL;
	duk_push_boolean(ctx, n != NULL && key != NULL && dom_node_get_user_data(n, key, &mark) == DOM_NO_ERR && mark != NULL);
	return 1;
}

/* realm() -> the global object of a new context of this runtime: a window's worth of the language's own built-ins
 * (Object, Function, Array, eval...) and nothing else, for ossys.js to make the window of a frame no browser
 * window is there for (frameRealm). */
static duk_ret_t n_realm(duk_context *ctx)
{
	JSContext *qc = JS_NewContext(JS_GetRuntime(duk_quickjs_context(ctx)));
	if (qc == NULL) return duk_error(ctx, DUK_ERR_ERROR, "out of memory");
	JSValue g = JS_GetGlobalObject(qc);
	/* (The built-ins hold the context, and the context its global object: the collector has them.) */
	JS_FreeContext(qc);
	duk_quickjs_push(ctx, g);
	return 1;
}

/* relative(kind, window?) -> 0 its parent, 1 its top: of this page's window, or of a window a number
 * names; null for none. */
static duk_ret_t n_relative(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	int kind = duk_to_int(ctx, 0);
	struct browser_window *bw = duk_is_undefined(ctx, 1) || duk_is_null(ctx, 1) ? (p != NULL ? p->win : NULL) : bw_arg(ctx, 1);
	if (bw == NULL || bw->parent == NULL) { duk_push_null(ctx); return 1; }
	struct browser_window *up = bw->parent;
	if (kind == 1) while (up->parent != NULL) up = up->parent;
	push_window(ctx, p, up);
	return 1;
}

/* frameList(window?) -> [[element or null, window], ...]: this page's frames (with their elements, for
 * ordering), or those of a window a number names (without). */
static duk_ret_t n_frame_list(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	bool mine = duk_is_undefined(ctx, 0) || duk_is_null(ctx, 0);
	struct browser_window *bw = mine ? (p != NULL ? p->win : NULL) : bw_arg(ctx, 0);
	struct browser_window *kids[256];
	int k = children_of(bw, kids, 256);
	duk_push_array(ctx);
	for (int i = 0; i < k; i++) {
		duk_push_array(ctx);
		if (!mine || kids[i]->iframe_node == NULL || !dukky_push_node(ctx, kids[i]->iframe_node)) duk_push_null(ctx);
		duk_put_prop_index(ctx, -2, 0);
		push_window(ctx, p, kids[i]);
		duk_put_prop_index(ctx, -2, 1);
		duk_put_prop_index(ctx, -2, i);
	}
	return 1;
}

/* frameElement() -> the frame or iframe element this page is in, if its page is of this one's origin. */
static duk_ret_t n_frame_element(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct browser_window *bw = p != NULL ? p->win : NULL;
	struct page *up = bw != NULL ? page_of_bw(bw->parent) : NULL;
	if (up == NULL || bw->iframe_node == NULL || !same_origin(p, up) || !dukky_push_node(up->ctx, bw->iframe_node)) {
		duk_push_null(ctx);
		return 1;
	}
	/* (The element's object is its own page's, made there.) */
	duk_quickjs_push(ctx, JS_DupValue(duk_quickjs_context(ctx), duk_quickjs_value(up->ctx, -1)));
	duk_pop(up->ctx);
	return 1;
}

/* windowFor(number) -> the window a number names, as this page sees it (a message's source). */
static duk_ret_t n_window_for(duk_context *ctx)
{
	push_window(ctx, page_of(ctx), bw_arg(ctx, 0));
	return 1;
}

/* windowAlive(number) -> whether the window a number names is still there. */
static duk_ret_t n_window_alive(duk_context *ctx)
{
	duk_push_boolean(ctx, bw_arg(ctx, 0) != NULL);
	return 1;
}

/* navigateWindow(number, url): a window of another origin sent elsewhere (its location set). */
/* Whether the user activated a page (a click, a key) in the last 5 seconds. */
static bool page_activated(struct page *p)
{
	uint64_t now = 0;
	if (p == NULL || p->activated == 0) return false;
	nsu_getmonotonic_ms(&now);
	return now - p->activated <= 5000;
}

void ossys_native_user_activation(struct html_content *c)
{
	struct page *p = page_of_htmlc(c);
	if (p != NULL) nsu_getmonotonic_ms(&p->activated);
}

bool ossys_native_user_acted(struct html_content *c)
{
	struct page *p = page_of_htmlc(c);
	for (struct page *q = p; q != NULL; q = q->win != NULL && q->win->parent != NULL ? page_of_bw(q->win->parent) : NULL) {
		if (q != p && !same_origin(p, q)) break;
		if (q->activated != 0) return true;
	}
	return false;
}

/* Whether a frame element's sandbox attribute (if it has one) has a token. *sandboxed says whether it has one. */
static bool sandbox_allows(struct dom_node *el, const char *token, bool *sandboxed)
{
	dom_string *v = NULL, *name = NULL;
	bool has = false;
	*sandboxed = false;
	if (el == NULL || dom_string_create((const uint8_t *)"sandbox", 7, &name) != DOM_NO_ERR) return false;
	if (dom_element_get_attribute(el, name, &v) == DOM_NO_ERR && v != NULL) {
		const char *d = dom_string_data(v), *e = d + dom_string_byte_length(v);
		size_t tl = strlen(token);
		*sandboxed = true;
		while (d < e && !has) {
			while (d < e && isspace((unsigned char)*d)) d++;
			const char *w = d;
			while (d < e && !isspace((unsigned char)*d)) d++;
			has = (size_t)(d - w) == tl && strncasecmp(w, token, tl) == 0;
		}
		dom_string_unref(v);
	}
	dom_string_unref(name);
	return has;
}

/* Whether page p (in a frame) may navigate bw, a window above it, as HTML has it: not from a frame sandboxed
 * without allow-top-navigation (or allow-top-navigation-by-user-activation, with the user's activation), nor any
 * window above but the top from a sandboxed frame; the top from a frame of another origin only with the user's
 * activation in that frame (as browsers stop frames that would take the page over). A window not above it: as
 * before. */
static bool may_navigate(struct page *p, struct browser_window *bw)
{
	struct browser_window *w, *up;
	bool above = false;
	if (p == NULL || p->win == NULL) return false;
	for (up = p->win->parent; up != NULL && !above; up = up->parent) above = up == bw;
	if (!above) return true;
	bool active = page_activated(p);
	for (w = p->win; w != NULL && w != bw; w = w->parent) {
		bool sandboxed = false;
		bool top_ok = sandbox_allows(w->iframe_node, "allow-top-navigation", &sandboxed);
		if (!sandboxed) continue;
		if (bw->parent != NULL) return false;
		if (!top_ok && !(active && sandbox_allows(w->iframe_node, "allow-top-navigation-by-user-activation", &sandboxed)))
			return false;
	}
	if (bw->parent == NULL && !same_origin(p, page_of_bw(bw)) && !active) return false;
	return true;
}

static duk_ret_t n_navigate_window(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct browser_window *bw = bw_arg(ctx, 0);
	nsurl *base = p != NULL && p->htmlc != NULL && p->htmlc->base_url != NULL ? p->htmlc->base_url : doc_url(p);
	nsurl *url = NULL;
	if (bw == NULL || base == NULL) return 0;
	if (!may_navigate(p, bw)) {
		NSLOG(netsurf, INFO, "a frame's navigation of a window above it refused");
		return 0;
	}
	if (nsurl_join(base, duk_safe_to_string(ctx, 1), &url) != NSERROR_OK) return 0;
	lwc_string *scheme = nsurl_get_component(url, NSURL_SCHEME);
	bool js = scheme != NULL && strcasecmp(lwc_string_data(scheme), "javascript") == 0;
	if (scheme != NULL) lwc_string_unref(scheme);
	if (!js) browser_window_navigate(bw, url, doc_url(p), BW_NAVIGATE_HISTORY, NULL, NULL, NULL);
	nsurl_unref(url);
	return 0;
}

/* A message on its way to a window; those waiting, in the order they were posted. */
struct message {
	struct browser_window *to;
	struct html_content *page; /* the page it is for, which it is not given to if the window has moved on */
	char *json, *origin;
	struct browser_window *from;
	struct message *next;
};
static struct message *messages, **messages_end = &messages;

static void message_deliver(struct message *m)
{
	struct page *p = page_of_bw(m->to);
	if (p != NULL && p->htmlc == m->page) {
		duk_context *ctx = p->ctx;
		duk_quickjs_prepare(ctx);
		duk_get_global_string(ctx, "__ossys");
		duk_get_prop_string(ctx, -1, "receiveMessage");
		if (m->json != NULL) duk_push_string(ctx, m->json); else duk_push_undefined(ctx);
		duk_push_string(ctx, m->origin);
		if (m->from != NULL) duk_push_number(ctx, (double)(uintptr_t)m->from); else duk_push_null(ctx);
		(void)dukky_pcall(ctx, 3, true);
		duk_pop_2(ctx);
	}
	free(m->json);
	free(m->origin);
	free(m);
}

static void messages_deliver(void *pw)
{
	(void)pw;
	/* (Those posted meanwhile wait for the next turn, as tasks do.) */
	struct message *m = messages;
	messages = NULL;
	messages_end = &messages;
	while (m != NULL) {
		struct message *next = m->next;
		message_deliver(m);
		m = next;
	}
}

/* postMessage(number or null, json, targetOrigin): a message for a window (null: this page's own), from
 * the script running (the incumbent's page). It goes only if targetOrigin is "*", or "/" and the two are
 * of one origin, or the window's own origin; it arrives as a task. */
static duk_ret_t n_post_message(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct browser_window *to = duk_is_null(ctx, 0) || duk_is_undefined(ctx, 0) ? (p != NULL ? p->win : NULL) : bw_arg(ctx, 0);
	struct page *target = page_of_bw(to);
	duk_context *inc = duk_quickjs_incumbent();
	struct page *from = inc != NULL ? page_of(inc) : NULL;
	if (from == NULL) from = p;
	if (target == NULL || from == NULL) return 0;
	const char *want = duk_is_undefined(ctx, 2) || duk_is_null(ctx, 2) ? "/" : duk_safe_to_string(ctx, 2);
	char *sender = page_origin(from), *receiver = page_origin(target);
	bool ok = strcmp(want, "*") == 0;
	if (!ok && strcmp(want, "/") == 0) ok = strcmp(sender, receiver) == 0;
	else if (!ok) {
		nsurl *u = NULL;
		if (nsurl_create(want, &u) == NSERROR_OK) {
			char *o = origin_of(u);
			ok = o != NULL && strcmp(o, receiver) == 0;
			free(o);
			nsurl_unref(u);
		} else {
			free(sender);
			free(receiver);
			return duk_error(ctx, DUK_ERR_ERROR, "SyntaxError: '%s' is not a valid target origin", want);
		}
	}
	free(receiver);
	if (!ok) { free(sender); return 0; }
	struct message *m = calloc(1, sizeof *m);
	m->to = to;
	m->page = target->htmlc;
	m->json = duk_is_string(ctx, 1) ? strdup(duk_get_string(ctx, 1)) : NULL;
	m->origin = sender;
	m->from = from->win;
	if (messages == NULL) guit->misc->schedule(0, messages_deliver, NULL);
	*messages_end = m;
	messages_end = &m->next;
	return 0;
}


/* ---- documents of no address: srcdoc, and what script writes into an empty iframe ---- */

/* The markup of such a document is kept here, with the base URL it resolves against (the page it is in), and
 * fetched by about:srcdoc/<n> (the about fetcher's handler, in about.c). The same markup of the same page has
 * the same number, so that a frame whose attribute is read again again finds its document where it was. */
struct srcdoc { char *markup, *base; };
static struct srcdoc *srcdocs;
static unsigned nsrcdocs, capsrcdocs;

unsigned ossys_srcdoc_intern(const char *markup, const char *base)
{
	if (markup == NULL) markup = "";
	if (base == NULL) base = "";
	for (unsigned i = 0; i < nsrcdocs; i++)
		if (strcmp(srcdocs[i].markup, markup) == 0 && strcmp(srcdocs[i].base, base) == 0) return i + 1;
	if (nsrcdocs == capsrcdocs) {
		struct srcdoc *g = realloc(srcdocs, (capsrcdocs ? capsrcdocs * 2 : 16) * sizeof *g);
		if (g == NULL) return 0;
		srcdocs = g;
		capsrcdocs = capsrcdocs ? capsrcdocs * 2 : 16;
	}
	srcdocs[nsrcdocs].markup = strdup(markup);
	srcdocs[nsrcdocs].base = strdup(base);
	return ++nsrcdocs;
}

const char *ossys_srcdoc_get(unsigned id, const char **base)
{
	if (id == 0 || id > nsrcdocs) return NULL;
	if (base != NULL) *base = srcdocs[id - 1].base[0] ? srcdocs[id - 1].base : NULL;
	return srcdocs[id - 1].markup;
}

/* srcdoc(markup, base) -> the number a document of script's making is fetched as, about:srcdoc/<number>. */
static duk_ret_t n_srcdoc(duk_context *ctx)
{
	duk_push_uint(ctx, ossys_srcdoc_intern(duk_safe_to_string(ctx, 0), duk_safe_to_string(ctx, 1)));
	return 1;
}

/* A frame's page has loaded: its element (in the page above) hears of it as a task, as a browser's does, once
 * that page is the one its window shows. (A page fires its own load before its box tree is made, in steps, and
 * its window takes it as its current page only when that is done: delivered before then, the element's
 * listeners found the window's old page, its address and document, and a frame navigated by a link or a
 * form seemed to load its old page twice.) */
struct framed {
	struct browser_window *to;
	struct html_content *page;
	struct dom_node *node;
	struct browser_window *from;	/* the frame's window */
	struct html_content *child;	/* the page that loaded */
	unsigned tries;
	struct framed *next;
};
static struct framed *framed, **framed_end = &framed;

/* Whether a window shows a page (1), is still making it ready (0), or has neither (-1). (A frame that shows what is
 * not an HTML page has no page of ours: it is known by being still one of its parent's frames, the parent known.) */
static int framed_state(struct browser_window *bw, struct html_content *child, struct browser_window *parent)
{
	if (!bw_known(bw)) {
		struct browser_window *kids[256];
		int n = bw_known(parent) ? children_of(parent, kids, 256) : 0, i;
		for (i = 0; i < n && kids[i] != bw; i++);
		if (i == n) return -1;
	}
	if (bw->current_content != NULL && (struct html_content *)hlcache_handle_get_content(bw->current_content) == child) return 1;
	if (bw->loading_content != NULL && (struct html_content *)hlcache_handle_get_content(bw->loading_content) == child) return 0;
	return -1;
}

static void framed_deliver(void *pw)
{
	(void)pw;
	struct framed *f = framed, *later = NULL, **later_end = &later;
	framed = NULL;
	framed_end = &framed;
	while (f != NULL) {
		struct framed *next = f->next;
		int state = framed_state(f->from, f->child, f->to);
		if (state == 0 && ++f->tries <= 500) {
			/* (not yet its window's page: again in 10 ms, for 5 s at most) */
			f->next = NULL;
			*later_end = f;
			later_end = &f->next;
			f = next;
			continue;
		}
		struct page *p = page_of_bw(f->to);
		if (state == 1 && p != NULL && p->htmlc == f->page) {
			duk_context *ctx = p->ctx;
			duk_quickjs_prepare(ctx);
			duk_get_global_string(ctx, "__ossys");
			duk_get_prop_string(ctx, -1, "frameLoad");
			if (dukky_push_node(ctx, f->node)) {
				(void)dukky_pcall(ctx, 1, true);
			}
			duk_pop_2(ctx);
		}
		dom_node_unref(f->node);
		free(f);
		f = next;
	}
	if (later != NULL) {
		/* (before anything queued while these were delivered) */
		bool idle = framed == NULL;
		*later_end = framed;
		if (framed == NULL) framed_end = later_end;
		framed = later;
		if (idle) guit->misc->schedule(10, framed_deliver, NULL);
	}
}

/* A frame's or an iframe's window shows what is not an HTML page (text/plain, a picture: desktop/browser_window.c), which
 * has no script to call frameLoaded: its element hears of its load all the same, as a task, as a page's is told. */
void ossys_native_frame_done(struct browser_window *bw)
{
	struct page *up = bw != NULL && bw->parent != NULL ? page_of_bw(bw->parent) : NULL;
	if (up == NULL || bw->iframe_node == NULL || bw->current_content == NULL) return;
	struct framed *f = calloc(1, sizeof *f);
	if (f == NULL) return;
	f->to = bw->parent;
	f->page = up->htmlc;
	f->node = dom_node_ref(bw->iframe_node);
	f->from = bw;
	/* (not an html_content: framed_state only compares it with the window's content) */
	f->child = (struct html_content *)hlcache_handle_get_content(bw->current_content);
	if (framed == NULL) guit->misc->schedule(0, framed_deliver, NULL);
	*framed_end = f;
	framed_end = &f->next;
}

/* frameLoaded(): this page, a frame's or an iframe's, has loaded: the element in the page above hears (frameLoad). */
static duk_ret_t n_frame_loaded(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct browser_window *bw = p != NULL ? p->win : NULL;
	struct page *up = bw != NULL ? page_of_bw(bw->parent) : NULL;
	if (up == NULL || bw->iframe_node == NULL) return 0;
	struct framed *f = calloc(1, sizeof *f);
	if (f == NULL) return 0;
	f->to = bw->parent;
	f->page = up->htmlc;
	f->node = dom_node_ref(bw->iframe_node);
	f->from = bw;
	f->child = p->htmlc;
	if (framed == NULL) guit->misc->schedule(0, framed_deliver, NULL);
	*framed_end = f;
	framed_end = &f->next;
	return 0;
}


/* ---- (OSSys) a script's animations: html/anim.c ----------------------------- */

/* anim("play", el, id, keyframes, easing, duration, delay, iterations, direction, fill, current, rate, istart) -> whether it
 * runs; anim("cancel", el, id); anim("pause"|"resume", el, id) -> how far through it is (ms), or -1. */
static duk_ret_t n_anim(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	const char *what = duk_safe_to_string(ctx, 0);
	struct dom_node *n = node_arg(ctx, 1);
	int id = duk_to_int(ctx, 2);
	struct html_content *c = p != NULL ? p->htmlc : NULL;
	if (c == NULL || n == NULL) { duk_push_boolean(ctx, false); return 1; }
	if (strcmp(what, "play") == 0) {
		/* (its box made, as a script's question of geometry would) */
		laid_out(p);
		duk_push_boolean(ctx, html_anim_script_play(c, n, id, duk_safe_to_string(ctx, 3), duk_safe_to_string(ctx, 4),
				duk_get_number(ctx, 5), duk_get_number(ctx, 6), duk_get_number(ctx, 7), duk_to_int(ctx, 8),
				duk_to_int(ctx, 9), duk_get_number(ctx, 10), duk_is_number(ctx, 11) ? duk_get_number(ctx, 11) : 1,
				duk_is_number(ctx, 12) ? duk_get_number(ctx, 12) : 0, duk_is_number(ctx, 13) ? duk_to_int(ctx, 13) : 0));
	} else if (strcmp(what, "cancel") == 0) {
		html_anim_script_cancel(c, n, id);
		duk_push_boolean(ctx, true);
	} else {
		double t = -1;
		if (!html_anim_script_pause(c, n, id, strcmp(what, "pause") == 0, &t)) t = -1;
		duk_push_number(ctx, t);
	}
	return 1;
}

/* ---- the user's input --------------------------------------------------------- */

/* inputDetails(type) -> what the input event of that type NetSurf is dispatching carries (html/webinput.c),
 * or null: {kind, clientX, clientY, pageX, pageY, button, buttons, detail, mods, related, key, code,
 * location, repeat, keyCode, charCode, inputType, data, deltaX, deltaY}. */
static duk_ret_t n_input_details(duk_context *ctx)
{
	const struct html_input_details *d = html_input_current();
	const char *type = duk_safe_to_string(ctx, 0);
	if (d == NULL || d->type == NULL || strcmp(d->type, type) != 0) { duk_push_null(ctx); return 1; }
	duk_push_object(ctx);
	const struct { const char *name; int v; } ints[] = {
		{ "kind", d->kind }, { "clientX", d->client_x }, { "clientY", d->client_y }, { "pageX", d->page_x },
		{ "pageY", d->page_y }, { "button", d->button }, { "buttons", d->buttons }, { "detail", d->detail },
		{ "mods", (int)d->mods }, { "location", d->location }, { "keyCode", (int)d->key_code }, { "charCode", (int)d->char_code },
		{ "deltaX", d->delta_x }, { "deltaY", d->delta_y },
	};
	for (size_t i = 0; i < sizeof ints / sizeof ints[0]; i++) { duk_push_int(ctx, ints[i].v); duk_put_prop_string(ctx, -2, ints[i].name); }
	duk_push_boolean(ctx, d->repeat);
	duk_put_prop_string(ctx, -2, "repeat");
	const struct { const char *name; const char *v; } strs[] = {
		{ "key", d->key }, { "code", d->code }, { "inputType", d->input_type }, { "data", d->data },
	};
	for (size_t i = 0; i < sizeof strs / sizeof strs[0]; i++) {
		if (strs[i].v != NULL) duk_push_string(ctx, strs[i].v); else duk_push_null(ctx);
		duk_put_prop_string(ctx, -2, strs[i].name);
	}
	if (d->related == NULL || !dukky_push_node(ctx, d->related)) duk_push_null(ctx);
	duk_put_prop_string(ctx, -2, "related");
	return 1;
}

/* focused() -> the element with the keyboard (a text field NetSurf gave it to), or null. */
static duk_ret_t n_focused(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct dom_node *n = p != NULL && p->htmlc != NULL ? html_input_focused(p->htmlc) : NULL;
	if (n == NULL || !dukky_push_node(ctx, n)) duk_push_null(ctx);
	return 1;
}

/* css("supports", text): whether a supports condition holds, as for @supports (libcss's own reading);
 * css("media", text): whether a media query list matches the page's media now, as for @media. For CSS.supports
 * and matchMedia. */
static duk_ret_t n_css(duk_context *ctx)
{
	const char *what = duk_safe_to_string(ctx, 0);
	duk_size_t len = 0;
	const char *text = duk_safe_to_lstring(ctx, 1, &len);
	bool r = false;
	if (strcmp(what, "supports") == 0) {
		if (css_stylesheet_supports((const uint8_t *)text, len, &r) != CSS_OK) r = false;
	} else if (strcmp(what, "media") == 0) {
		struct page *p = page_of(ctx);
		struct html_content *h = p != NULL ? p->htmlc : NULL;
		if (h != NULL &&
		    css_select_media_matches(h->select_ctx, (const uint8_t *)text, len, &h->unit_len_ctx, &h->media, &r) != CSS_OK)
			r = false;
	}
	duk_push_boolean(ctx, r);
	return 1;
}

bool ossys_native_activate(struct html_content *c, struct dom_node *node)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL || p->ctx == NULL || node == NULL) return false;
	duk_context *ctx = p->ctx;
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "activate");
	if (!dukky_push_node(ctx, node)) { duk_pop_2(ctx); return false; }
	dukky_pcall(ctx, 1, now);
	duk_pop_2(ctx);
	return true;
}

void ossys_native_media_changed(struct html_content *c)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL || p->ctx == NULL) return;
	duk_context *ctx = p->ctx;
	/* (From the front end's loop: no script is running.) */
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "mediaChanged");
	dukky_pcall(ctx, 0, now);
	duk_pop_2(ctx);
}

/* ---- (OSSys) element state: html/webstate.c ----------------------------- */

/* state(what, element, arg): "is" (arg a pseudo-class's name), "focus" (arg: as by the keyboard), "blur",
 * "focused", "modal", "popover", "indeterminate" (arg: on), "changed" (arg: libcss's CSS_STATE_ bits),
 * "clicked" (a script's click() not prevented), "close" (a dialog), "counts" (parts built again, restyled
 * in place, wholes, composed, inline SVGs' pictures kept: for the tests), "validity" (html_state_validity's bits), "custom" (arg: a custom
 * validity message set). */
static void group_checked(dom_html_input_element *m, void *pw)
{
	bool on = false;
	if (*(struct dom_node **)pw == NULL && dom_html_input_element_get_checked(m, &on) == DOM_NO_ERR && on)
		*(struct dom_node **)pw = (struct dom_node *)m;
}

static duk_ret_t n_state(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	const char *what = duk_safe_to_string(ctx, 0);
	struct dom_node *n = node_arg(ctx, 1);
	struct html_content *c = p != NULL ? p->htmlc : NULL;
	if (strcmp(what, "is") == 0) {
		duk_push_boolean(ctx, n != NULL && html_state_matches(n, duk_safe_to_string(ctx, 2)));
		return 1;
	}
	if (c == NULL) return 0;
	if (strcmp(what, "focused") == 0) {
		n = html_state_focused(c);
		if (n == NULL || !dukky_push_node(ctx, n)) duk_push_null(ctx);
		return 1;
	}
	if (strcmp(what, "layouts") == 0) {	/* (the layouts done: for the tests) */
		duk_push_uint(ctx, c->layout_gen);
		return 1;
	}
	if (strcmp(what, "kept") == 0) {	/* (styles kept: html/keep.c) */
		unsigned k = 0, sel = 0;
		html_keep_counts(c, &k, &sel);
		duk_push_array(ctx);
		duk_push_uint(ctx, k); duk_put_prop_index(ctx, -2, 0);
		duk_push_uint(ctx, sel); duk_put_prop_index(ctx, -2, 1);
		return 1;
	}
	if (strcmp(what, "counts") == 0) {
		unsigned r = 0, pa = 0, w = 0, co = 0;
		html_restyle_counts(c, &r, &pa, &w, &co);
		duk_push_array(ctx);
		duk_push_uint(ctx, r); duk_put_prop_index(ctx, -2, 0);
		duk_push_uint(ctx, pa); duk_put_prop_index(ctx, -2, 1);
		duk_push_uint(ctx, w); duk_put_prop_index(ctx, -2, 2);
		duk_push_uint(ctx, co); duk_put_prop_index(ctx, -2, 3);
		duk_push_uint(ctx, html_keep_svg_count(c)); duk_put_prop_index(ctx, -2, 4);
		return 1;
	}
	if (strcmp(what, "visits") == 0) {	/* (radio buttons and options looked at by libdom: for the tests) */
		duk_push_array(ctx);
		duk_push_number(ctx, (double)dom_html_radio_visits); duk_put_prop_index(ctx, -2, 0);
		duk_push_number(ctx, (double)dom_html_option_visits); duk_put_prop_index(ctx, -2, 1);
		return 1;
	}
	if (n == NULL) return 0;
	if (strcmp(what, "groupchecked") == 0) {	/* (the other radio button of n's group that is checked, or null) */
		struct dom_node *on = NULL;
		dom_html_input_element_radio_group((dom_html_input_element *)n, group_checked, &on);
		if (on == NULL || on == n || !dukky_push_node(ctx, on)) duk_push_null(ctx);
		return 1;
	}
	if (strcmp(what, "nonechosen") == 0) {
		duk_push_boolean(ctx, html_state_select_none_chosen(n));
		return 1;
	}
	if (strcmp(what, "validity") == 0) {
		duk_push_uint(ctx, html_state_validity(n));
		return 1;
	}
	if (strcmp(what, "custom") == 0) {
		html_state_set_custom_error(c, n, duk_to_boolean(ctx, 2));
		return 0;
	}
	if (strcmp(what, "focus") == 0) {
		html_state_focus(c, n, duk_to_boolean(ctx, 2));
		duk_push_boolean(ctx, html_state_focused(c) == n);
		return 1;
	}
	if (strcmp(what, "blur") == 0) {
		if (html_state_focused(c) == n) html_state_focus(c, NULL, false);
	} else if (strcmp(what, "modal") == 0) {
		html_state_set_modal(c, n, duk_to_boolean(ctx, 2));
	} else if (strcmp(what, "popover") == 0) {
		html_state_set_popover(c, n, duk_to_boolean(ctx, 2));
	} else if (strcmp(what, "indeterminate") == 0) {
		html_state_set_indeterminate(c, n, duk_to_boolean(ctx, 2));
	} else if (strcmp(what, "changed") == 0) {
		uint32_t bits = (uint32_t)duk_to_uint(ctx, 2);
		/* (a value a script set is not the user's: tooLong and tooShort) */
		if (bits & 0x100) { html_state_value_edited(c, n, false); html_state_value_set(c, n); }
		/* (checkedness and selectedness are the elements' own, not their attributes: what shows them, and a
		 * radio button's group or a select's other options, which setting them may have changed, are told) */
		dom_html_element_type tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
		dom_html_element_get_tag_type((dom_html_element *)n, &tag);
		if (tag == DOM_HTML_ELEMENT_TYPE_INPUT && (bits & 0x40)) html_state_checked(c, n, true);
		else if (tag == DOM_HTML_ELEMENT_TYPE_OPTION || tag == DOM_HTML_ELEMENT_TYPE_SELECT) html_state_select_set(c, n);
		html_state_changed(c, n, bits);
	} else if (strcmp(what, "reset") == 0) {
		html_state_form_reset(c, n);
	} else if (strcmp(what, "clicked") == 0) {
		html_state_clicked(c, n);
	} else if (strcmp(what, "close") == 0) {
		html_state_dialog_close(c, n);
	}
	return 0;
}

/* ---- (OSSys) canvas: the 2D context's native calls, paint/canvas2d.c ------------- */

duk_ret_t canvas2d_native(duk_context *ctx);
duk_ret_t image_native(duk_context *ctx);	/* (OSSys images, paint/image_load.c) */
duk_ret_t media_native(duk_context *ctx);	/* (OSSys media, html/media.c) */

/* The element a script's object stands for (canvas2d.c draws images and patterns from elements). */
struct dom_node *ossys_native_node_arg(duk_context *ctx, duk_idx_t idx)
{
	return node_arg(ctx, idx);
}

/* ---- (OSSys) Media Source Extensions: html/mse.c (included by html/media.c) ---- */

duk_ret_t mse_native(duk_context *ctx);

/* The page a script's call comes from. */
struct html_content *ossys_native_content(duk_context *ctx);
struct html_content *ossys_native_content(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	return p != NULL ? p->htmlc : NULL;
}

/* The bytes of an ArrayBuffer, or of a view of one, given to a call: theirs until the call returns. */
const uint8_t *ossys_native_bytes(duk_context *ctx, duk_idx_t idx, size_t *len);
const uint8_t *ossys_native_bytes(duk_context *ctx, duk_idx_t idx, size_t *len)
{
	JSContext *qc = duk_quickjs_context(ctx);
	JSValue v = duk_quickjs_value(ctx, idx);
	size_t off = 0, bpe = 0;
	uint8_t *base;
	JSValue ab = JS_GetTypedArrayBuffer(qc, v, &off, len, &bpe);
	if (!JS_IsException(ab)) {
		size_t total;
		base = JS_GetArrayBuffer(qc, &total, ab);
		JS_FreeValue(qc, ab);
	} else {
		JS_FreeValue(qc, JS_GetException(qc));
		base = JS_GetArrayBuffer(qc, len, v);
		off = 0;
	}
	if (base == NULL) {
		JS_FreeValue(qc, JS_GetException(qc));
		*len = 0;
		return NULL;
	}
	return base + off;
}

void ossys_native_source_event(struct html_content *c, int id, const char *name)
{
	struct page *p = page_of_htmlc(c);
	if (p == NULL || p->ctx == NULL) return;
	duk_context *ctx = p->ctx;
	/* (From the front end's loop: no script is running.) */
	bool now = duk_quickjs_depth(ctx) == 0;
	if (now) duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	duk_get_prop_string(ctx, -1, "sourceEvent");
	if (!duk_is_function(ctx, -1)) { duk_pop_2(ctx); return; }
	duk_push_int(ctx, id);
	duk_push_string(ctx, name);
	dukky_pcall(ctx, 2, now);
	duk_pop_2(ctx);
}

/* ---- (OSSys) workers: dedicated workers on threads of their own (worker.c) ---- */
#include "worker.c"

/* ---- (OSSys) platform: what pages' own checks found missing ---- */

/* formSubmit(form): HTMLFormElement's submit(), which the bindings lack: the form as it is now (its action, method,
 * enctype and target attributes, its controls from the DOM) submitted as NetSurf submits one, without a submit event,
 * on the next turn (a navigation is a task). A form no longer in its document is not submitted. */
struct form_job { struct html_content *htmlc; struct browser_window *bw; struct dom_node *node; };
static struct form_job *form_jobs[8];

static char *form_attr(struct dom_node *n, const char *name)
{
	dom_string *k = NULL, *v = NULL;
	char *r = NULL;
	if (dom_string_create((const uint8_t *)name, strlen(name), &k) != DOM_NO_ERR) return NULL;
	if (dom_element_get_attribute((dom_element *)n, k, &v) == DOM_NO_ERR && v != NULL) {
		r = strndup(dom_string_data(v), dom_string_byte_length(v));
		dom_string_unref(v);
	}
	dom_string_unref(k);
	return r;
}

/* (libdom gives a control its form only as the parser makes it: one a script put into the form has none, and would not
 * be submitted. For the submission, each control under the form that has no form of its own is given this one, and
 * then none again. These are libdom's own, which its parser binding calls.) */
dom_exception _dom_html_input_element_set_form(dom_html_input_element *, dom_html_form_element *);
dom_exception _dom_html_text_area_element_set_form(dom_html_text_area_element *, dom_html_form_element *);
dom_exception _dom_html_select_element_set_form(dom_html_select_element *, dom_html_form_element *);
dom_exception _dom_html_button_element_set_form(dom_html_button_element *, dom_html_form_element *);

static int form_adopt(struct dom_node *n, dom_html_form_element *form, struct dom_node **got, int max, int count)
{
	struct dom_node *c = NULL, *next;
	if (dom_node_get_first_child(n, &c) != DOM_NO_ERR) return count;
	while (c != NULL) {
		dom_node_type t;
		dom_string *name = NULL;
		if (dom_node_get_node_type(c, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE && dom_node_get_node_name(c, &name) == DOM_NO_ERR && name != NULL) {
			const char *s = dom_string_data(name);
			int kind = strcasecmp(s, "input") == 0 ? 1 : strcasecmp(s, "textarea") == 0 ? 2 : strcasecmp(s, "select") == 0 ? 3 : strcasecmp(s, "button") == 0 ? 4 : 0;
			dom_html_form_element *own = NULL;
			if (kind == 1) dom_html_input_element_get_form((dom_html_input_element *)c, &own);
			else if (kind == 2) dom_html_text_area_element_get_form((dom_html_text_area_element *)c, &own);
			else if (kind == 3) dom_html_select_element_get_form((dom_html_select_element *)c, &own);
			else if (kind == 4) dom_html_button_element_get_form((dom_html_button_element *)c, &own);
			if (own != NULL) dom_node_unref(own);
			else if (kind != 0 && count < max) {
				if (kind == 1) _dom_html_input_element_set_form((dom_html_input_element *)c, form);
				else if (kind == 2) _dom_html_text_area_element_set_form((dom_html_text_area_element *)c, form);
				else if (kind == 3) _dom_html_select_element_set_form((dom_html_select_element *)c, form);
				else _dom_html_button_element_set_form((dom_html_button_element *)c, form);
				dom_node_ref(c);
				got[count++] = c;
			}
			dom_string_unref(name);
			if (kind == 0 && strcasecmp(s, "form") != 0) count = form_adopt(c, form, got, max, count);
		}
		dom_node_get_next_sibling(c, &next);
		dom_node_unref(c);
		c = next;
	}
	return count;
}

static void form_unadopt(struct dom_node **got, int count)
{
	for (int i = 0; i < count; i++) {
		struct dom_node *c = got[i];
		dom_string *name = NULL;
		if (dom_node_get_node_name(c, &name) == DOM_NO_ERR && name != NULL) {
			const char *s = dom_string_data(name);
			if (strcasecmp(s, "input") == 0) _dom_html_input_element_set_form((dom_html_input_element *)c, NULL);
			else if (strcasecmp(s, "textarea") == 0) _dom_html_text_area_element_set_form((dom_html_text_area_element *)c, NULL);
			else if (strcasecmp(s, "select") == 0) _dom_html_select_element_set_form((dom_html_select_element *)c, NULL);
			else _dom_html_button_element_set_form((dom_html_button_element *)c, NULL);
			dom_string_unref(name);
		}
		dom_node_unref(c);
	}
}

/* (OSSys) The frame or iframe named target under bw: page itself if it is so named, else the deepest (HTML's
 * rules as NetSurf's browser_window_find_target follows them). */
static void named_frame(struct browser_window *bw, const char *target, int depth, struct browser_window *page,
		int *at, struct browser_window **found)
{
	if (bw->name != NULL && strcasecmp(bw->name, target) == 0 && (bw == page || depth > *at)) {
		*at = depth;
		*found = bw;
	}
	if (bw->children != NULL)
		for (int i = 0; i < bw->cols * bw->rows; i++)
			if (bw->children[i] != NULL) named_frame(bw->children[i], target, depth + 1, page, at, found);
	for (int i = 0; bw->iframes != NULL && i < bw->iframe_count; i++)
		if (bw->iframes[i] != NULL) named_frame(bw->iframes[i], target, depth + 1, page, at, found);
}

static void form_job_run(void *pw)
{
	struct form_job *j = pw;
	for (int i = 0; i < 8; i++) if (form_jobs[i] == j) form_jobs[i] = NULL;
	struct page *p = NULL;
	for (struct page *q = pages; q != NULL; q = q->next) if (q->htmlc == j->htmlc && q->win == j->bw) p = q;
	bool connected = false;
	if (p != NULL) {
		struct dom_node *at = j->node, *up;
		dom_node_ref(at);
		while (at != NULL && dom_node_get_parent_node(at, &up) == DOM_NO_ERR) {
			if (up == NULL) {
				dom_node_type t;
				connected = dom_node_get_node_type(at, &t) == DOM_NO_ERR && t == DOM_DOCUMENT_NODE && at == (struct dom_node *)j->htmlc->document;
			}
			dom_node_unref(at);
			at = up;
		}
		if (at != NULL) dom_node_unref(at);
	}
	char *action = connected ? form_attr(j->node, "action") : NULL;
	char *method = connected ? form_attr(j->node, "method") : NULL, *enctype = connected ? form_attr(j->node, "enctype") : NULL;
	char *charset = connected ? form_attr(j->node, "accept-charset") : NULL, *target = connected ? form_attr(j->node, "target") : NULL;
	nsurl *url = NULL;
	if (connected) {
		nsurl *base = j->htmlc->base_url != NULL ? j->htmlc->base_url : doc_url(p);
		const char *a = action != NULL && action[0] != '\0' ? action : doc_url(p) != NULL ? nsurl_access(doc_url(p)) : NULL;
		if (base == NULL || a == NULL || nsurl_join(base, a, &url) != NSERROR_OK) url = NULL;
	}
	if (url != NULL) {
		form_method m = method_GET;
		if (method != NULL && strcasecmp(method, "post") == 0)
			m = enctype != NULL && strcasecmp(enctype, "multipart/form-data") == 0 ? method_POST_MULTIPART : method_POST_URLENC;
		struct browser_window *bw = j->bw;
		/* (A target of _parent or _top: that window; one naming a frame or iframe of this window's page, as a
		 * click on its button finds it (browser_window_find_target): that frame; any other: this one.) */
		if (target != NULL && strcasecmp(target, "_top") == 0) while (bw->parent != NULL) bw = bw->parent;
		else if (target != NULL && strcasecmp(target, "_parent") == 0 && bw->parent != NULL) bw = bw->parent;
		else if (target != NULL && target[0] != '\0' && target[0] != '_') {
			struct browser_window *top = bw, *found = NULL;
			int depth = -1;
			while (top->parent != NULL) top = top->parent;
			named_frame(top, target, 0, bw, &depth, &found);
			/* (an iframe so named with no window yet, having no document or not shown, is given one) */
			if (found == NULL) found = browser_window_frame_for_name(top, target);
			if (found != NULL) bw = found;
		}
		struct form *f = form_new(j->node, nsurl_access(url), NULL, m, charset, j->htmlc->encoding);
		if (f != NULL) {
			struct dom_node *got[256];
			int adopted = form_adopt(j->node, (dom_html_form_element *)j->node, got, 256, 0);
			nserror e = form_submit_script(doc_url(p), bw, f);
			form_unadopt(got, adopted);
			if (e != NSERROR_OK) NSLOG(netsurf, INFO, "form submit by script: %d", e);
			form_free(f);
		}
		nsurl_unref(url);
	}
	free(action); free(method); free(enctype); free(charset); free(target);
	dom_node_unref(j->node);
	free(j);
}

static duk_ret_t n_form_submit(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	struct dom_node *n = node_arg(ctx, 0);
	if (p == NULL || p->htmlc == NULL || p->win == NULL || n == NULL) return 0;
	/* (One planned at a time for each form: a second call before the first has run is ignored.) */
	for (int i = 0; i < 8; i++) if (form_jobs[i] != NULL && form_jobs[i]->node == n) return 0;
	int slot = -1;
	for (int i = 0; i < 8 && slot < 0; i++) if (form_jobs[i] == NULL) slot = i;
	if (slot < 0) return 0;
	struct form_job *j = calloc(1, sizeof *j);
	if (j == NULL) return 0;
	j->htmlc = p->htmlc;
	j->bw = p->win;
	j->node = n;
	dom_node_ref(n);
	form_jobs[slot] = j;
	guit->misc->schedule(0, form_job_run, j);
	return 0;
}

/* elementProto(NAME, proto): the prototype of the elements the bindings give the class NAME (HTMLSLOTELEMENT,
 * HTMLTEMPLATEELEMENT: dukky_push_node_klass), which have none of the bindings' own. */
static duk_ret_t n_element_proto(duk_context *ctx)
{
	const char *name = duk_get_string(ctx, 0);
	char key[96];
	if (name == NULL || !duk_is_object(ctx, 1)) return 0;
	snprintf(key, sizeof key, "%s%s", _PROTO_NAME(""), name);
	duk_get_global_string(ctx, PROTO_MAGIC);
	duk_push_string(ctx, key);
	duk_dup(ctx, 1);
	duk_put_prop(ctx, -3);
	duk_pop(ctx);
	return 0;
}

/* mutationInfo(event) -> [attrName, prevValue, attrChange] of a mutation event libdom dispatched (the bindings give
 * MutationEvent none of its attributes), for MutationObserver's records. */
static duk_ret_t n_mutation_info(duk_context *ctx)
{
	if (!duk_is_object(ctx, 0)) return 0;
	duk_get_prop_string(ctx, 0, PRIVATE_MAGIC);
	event_private_t *ep = duk_get_pointer(ctx, -1);
	duk_pop(ctx);
	if (ep == NULL || ep->evt == NULL) return 0;
	dom_mutation_event *e = (dom_mutation_event *)ep->evt;
	dom_string *name = NULL, *prev = NULL;
	dom_mutation_type change = 0;
	duk_push_array(ctx);
	if (dom_mutation_event_get_attr_name(e, &name) == DOM_NO_ERR && name != NULL) {
		duk_push_lstring(ctx, dom_string_data(name), dom_string_byte_length(name));
		dom_string_unref(name);
	} else duk_push_null(ctx);
	duk_put_prop_index(ctx, -2, 0);
	if (dom_mutation_event_get_prev_value(e, &prev) == DOM_NO_ERR && prev != NULL) {
		duk_push_lstring(ctx, dom_string_data(prev), dom_string_byte_length(prev));
		dom_string_unref(prev);
	} else duk_push_null(ctx);
	duk_put_prop_index(ctx, -2, 1);
	duk_push_int(ctx, dom_mutation_event_get_attr_change(e, &change) == DOM_NO_ERR ? (int)change : 0);
	duk_put_prop_index(ctx, -2, 2);
	return 1;
}

/* ---- installing ----------------------------------------------------------- */

/* (intl.c, OSSys's Intl on ICU: Intl, and the built-ins' locale methods, made when a page first uses them.) */
void ossys_intl_install(JSContext *ctx);

/* scriptMs(): the time in script so far, in milliseconds (WEBDOG_TRACE; webzdiag.c). */
static duk_ret_t n_script_ms(duk_context *ctx)
{
	duk_push_number(ctx, duk_quickjs_script_ms());
	return 1;
}

/* traceLine(text): a "trace:" line in the log (WEBDOG_TRACE; webzdiag.c). */
static duk_ret_t n_trace_line(duk_context *ctx)
{
	fprintf(stderr, "trace: %s\n", duk_safe_to_string(ctx, 0));
	return 0;
}

void ossys_native_install(duk_context *ctx, void *win_priv, void *doc_priv)
{
	struct page *p = calloc(1, sizeof *p);
	p->ctx = ctx;
	p->win = win_priv;
	p->htmlc = doc_priv;
	p->next = pages;
	pages = p;
	static const struct { const char *name; duk_c_function fn; int nargs; } fns[] = {
		{ "storageGet", n_storage_get, 2 }, { "storageSet", n_storage_set, 3 },
		{ "storageRemove", n_storage_remove, 2 }, { "storageClear", n_storage_clear, 1 },
		{ "storageKeys", n_storage_keys, 1 }, { "fetch", n_fetch, 5 }, { "blobs", n_blobs, 3 }, { "download", n_download, 2 }, { "abort", n_abort, 1 },
		{ "setLocation", n_set_location, 1 }, { "historyGo", n_history_go, 1 }, { "historyAt", n_history_at, 2 },
		{ "decode", n_decode, 1 }, { "encode", n_encode, 1 }, { "now", n_now, 0 },
		{ "random", n_random, 1 }, { "currentScript", n_current_script, 0 },
		{ "scriptAsync", n_script_async, 2 }, { "geometry", n_geometry, 1 }, { "rects", n_rects, 1 }, { "elementAt", n_element_at, 2 },
		{ "anim", n_anim, DUK_VARARGS }, { "offsetParent", n_offset_parent, 1 }, { "viewport", n_viewport, 1 }, { "scrollWindow", n_scroll_window, 2 },
		{ "scrollElement", n_scroll_element, 3 }, { "htmldda", n_htmldda, 1 }, { "seen", n_seen, 5 }, { "sizes", n_sizes, 1 }, { "connected", n_connected, 1 }, { "watch", n_watch, 1 }, { "playerFor", n_player_for, 1 }, { "scriptsGo", n_scripts_go, 1 }, { "computedStyle", n_computed_style, 2 },
		{ "ceActive", n_ce_active, 1 }, { "ceDefined", n_ce_defined, 1 }, { "shadowAttach", n_shadow_attach, 2 },
		{ "shadowAdopted", n_shadow_adopted, 2 }, { "inputDetails", n_input_details, 1 }, { "focused", n_focused, 0 },
		{ "realm", n_realm, 0 }, { "frameWindow", n_frame_window, 1 }, { "relative", n_relative, 2 }, { "frameList", n_frame_list, 1 },
		{ "frameElement", n_frame_element, 0 }, { "srcdoc", n_srcdoc, 2 }, { "frameLoaded", n_frame_loaded, 0 }, { "frameNamed", n_frame_named, 1 }, { "windowFor", n_window_for, 1 }, { "windowAlive", n_window_alive, 1 },
		{ "navigateWindow", n_navigate_window, 2 }, { "postMessage", n_post_message, 3 },
		{ "css", n_css, 2 }, { "adopt", n_adopt, 4 }, { "select", n_select, 4 },
		{ "state", n_state, 3 },	/* (OSSys element state) */
		{ "canvas", canvas2d_native, DUK_VARARGS },	/* (OSSys canvas) */
		{ "image", image_native, DUK_VARARGS },	/* (OSSys images) */
		{ "media", media_native, DUK_VARARGS },	/* (OSSys media) */
		{ "mse", mse_native, DUK_VARARGS },	/* (OSSys Media Source Extensions) */
		{ "worker", n_worker, DUK_VARARGS },	/* (OSSys workers) */
		{ "formSubmit", n_form_submit, 1 }, { "mutationInfo", n_mutation_info, 1 }, { "elementProto", n_element_proto, 2 },	/* (OSSys platform) */
		{ "fonts", n_fonts, DUK_VARARGS },	/* (OSSys platform: document.fonts) */
	};
	/* (Modules: QuickJS's loader, the runtime's, finds the page by its context.) */
	JSRuntime *rt = JS_GetRuntime(duk_quickjs_context(ctx));
	JS_SetModuleLoaderFunc2(rt, module_normalize, module_loader2, module_check_attributes, NULL);
	JS_SetModuleNormalizeFunc2(rt, module_normalize2);
	JS_SetDynamicImportFunc(rt, dynamic_import, NULL);
	/* (OSSys workers: SharedArrayBuffers' memory counted, so that a worker may share it; set before any is made.) */
	JS_SetSharedArrayBufferFunctions(rt, &wk_sab_fns);
	ossys_intl_install(duk_quickjs_context(ctx));
	duk_push_global_object(ctx);
	duk_push_string(ctx, "__ossys");
	duk_push_object(ctx);
	for (size_t i = 0; i < sizeof fns / sizeof fns[0]; i++) {
		duk_push_c_function(ctx, fns[i].fn, fns[i].nargs);
		duk_put_prop_string(ctx, -2, fns[i].name);
	}
	/* (WEBDOG_TRACE's level, 0 when unset: ossys.js's trace lines; see webzdiag.c.) */
	const char *trace = getenv("WEBDOG_TRACE");
	duk_push_number(ctx, trace != NULL && trace[0] > '0' && trace[0] <= '9' ? trace[0] - '0' : 0);
	duk_put_prop_string(ctx, -2, "trace");
	duk_push_c_function(ctx, n_trace_line, 1);
	duk_put_prop_string(ctx, -2, "traceLine");
	duk_push_c_function(ctx, n_script_ms, 0);
	duk_put_prop_string(ctx, -2, "scriptMs");
	duk_def_prop(ctx, -3, DUK_DEFPROP_HAVE_VALUE | DUK_DEFPROP_HAVE_ENUMERABLE | DUK_DEFPROP_HAVE_WRITABLE |
		     DUK_DEFPROP_HAVE_CONFIGURABLE | DUK_DEFPROP_CONFIGURABLE);
	duk_pop(ctx);
}

void ossys_native_close(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	if (p == NULL) return;
	while (p->requests != NULL) {
		struct request *r = p->requests;
		guit->misc->schedule(-1, restart, r);
		request_free(r);
	}
	modules_close(p);
	guit->misc->schedule(-1, watch_run, p);
	p->watching = false;
	guit->misc->schedule(-1, scrolled_run, p);
	guit->misc->schedule(-1, scripts_go, p);
	while (p->nscrolled > 0) dom_node_unref(p->scrolled[--p->nscrolled]);
	blobs_close(p);
	workers_close(p);	/* (OSSys workers) */
	p->win = NULL;
	p->htmlc = NULL;
}

/* Forgets the thread altogether (it is being destroyed). */
void ossys_native_forget(duk_context *ctx)
{
	ossys_native_close(ctx);
	for (struct page **q = &pages; *q != NULL; q = &(*q)->next)
		if ((*q)->ctx == ctx) { struct page *p = *q; *q = p->next; free(p); return; }
}
