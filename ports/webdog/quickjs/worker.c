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
 * Dedicated workers (included by ossys_native.c, whose pages and natives it uses).
 *
 * A worker is a QuickJS runtime of its own on a thread of its own (pages' runtime is the main thread's, and
 * QuickJS's runtimes share nothing), so a worker that computes for long never holds the page up, and
 * Atomics.wait in it blocks only it. Nothing is shared but bytes: messages go as QuickJS's own serialisation
 * (JS_WriteObject: plain data, arrays, typed arrays, ArrayBuffers, Map, Set, Date, RegExp, references; ossys.js
 * and worker.js put Errors and Blobs into stand-ins first), and SharedArrayBuffers by their memory, counted
 * (the allocator below, which both runtimes use). A message goes into a queue under a lock: to the worker,
 * which waits on a condition for it or for its next timer; to the page, whose main loop is woken through SDL's
 * event queue (nsfb_sdl2_call, in nsfb-sdl2.c), and the queue is emptied from NetSurf's scheduler.
 *
 * The worker has no fetchers of its own (NetSurf's live on the main thread): its requests, its script, its
 * imported scripts and modules are asked of the page, which makes them with its own fetch and answers;
 * importScripts, a synchronous XMLHttpRequest and a module's imports wait for the answer.
 *
 * Nothing of this is made until a page first says new Worker(): no thread, no runtime, worker.js unread.
 * terminate(), and the page going, set the worker's stop flag, which its interrupt handler reads (so a
 * worker in a loop ends within a few thousand of QuickJS's steps) and its waits look at. Pages' script
 * timeout is not a worker's: a worker may compute for as long as it likes.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
#include <time.h>

#include "worker.js.inc"

/* The thread's stack, and the part of it scripts may use. */
#define WK_STACK (1024 * 1024)
#define WK_JS_STACK (WK_STACK - 128 * 1024)

/* (nsfb-sdl2.c: fn is called on the main thread when it next looks for events, which it does at once.) */
extern int nsfb_sdl2_call(void (*fn)(void));

/* ---- SharedArrayBuffers: counted, so that either runtime may hold the memory ---- */

struct wk_sab { atomic_int refs; int pad[3]; };

static void *wk_sab_alloc(void *o, size_t n)
{
	(void)o;
	struct wk_sab *s = calloc(1, sizeof *s + n);
	if (s == NULL) return NULL;
	atomic_init(&s->refs, 1);
	return s + 1;
}
static void wk_sab_free(void *o, void *p)
{
	(void)o;
	struct wk_sab *s = (struct wk_sab *)p - 1;
	if (atomic_fetch_sub(&s->refs, 1) == 1) free(s);
}
static void wk_sab_dup(void *o, void *p)
{
	(void)o;
	atomic_fetch_add(&((struct wk_sab *)p - 1)->refs, 1);
}
static const JSSharedArrayBufferFunctions wk_sab_fns = { wk_sab_alloc, wk_sab_free, wk_sab_dup, NULL };

/* ---- messages ------------------------------------------------------------------- */

/* A value written out: its first byte says whether it is an envelope ([graph, stand-ins]). */
struct wk_msg { uint8_t *data; size_t len; uint8_t **sab; size_t nsab; };

static void wk_msg_free(struct wk_msg *m)
{
	free(m->data);
	for (size_t i = 0; i < m->nsab; i++) wk_sab_free(NULL, m->sab[i]);
	free(m->sab);
	memset(m, 0, sizeof *m);
}

/* Writes v, then detaches the ArrayBuffers in transfer (an array of them). False with an exception pending. */
static bool wk_write(JSContext *qc, JSValueConst v, JSValueConst transfer, int env, struct wk_msg *m)
{
	int64_t nt = 0;
	if (JS_IsArray(transfer) && JS_GetLength(qc, transfer, &nt) < 0) return false;
	for (int64_t i = 0; i < nt; i++) {
		JSValue t = JS_GetPropertyInt64(qc, transfer, i);
		size_t n;
		bool ok = JS_IsArrayBuffer(t) && (JS_GetArrayBuffer(qc, &n, t) != NULL || !JS_HasException(qc));
		JS_FreeValue(qc, t);
		if (!ok) { if (!JS_HasException(qc)) JS_ThrowTypeError(qc, "an ArrayBuffer to transfer is detached or is not one"); return false; }
	}
	JSSABTab sab = { NULL, 0 };
	size_t len = 0;
	uint8_t *d = JS_WriteObject2(qc, &len, v, JS_WRITE_OBJ_SAB | JS_WRITE_OBJ_REFERENCE, &sab);
	if (d == NULL) return false;
	m->data = malloc(len + 1);
	m->data[0] = (uint8_t)env;
	memcpy(m->data + 1, d, len);
	m->len = len + 1;
	js_free(qc, d);
	m->nsab = sab.len;
	m->sab = NULL;
	if (sab.len > 0) {
		m->sab = malloc(sab.len * sizeof *m->sab);
		memcpy(m->sab, sab.tab, sab.len * sizeof *m->sab);
		for (size_t i = 0; i < sab.len; i++) wk_sab_dup(NULL, m->sab[i]);
	}
	js_free(qc, sab.tab);
	for (int64_t i = 0; i < nt; i++) {
		JSValue t = JS_GetPropertyInt64(qc, transfer, i);
		JS_DetachArrayBuffer(qc, t);
		JS_FreeValue(qc, t);
	}
	return true;
}

static JSValue wk_read(JSContext *qc, const struct wk_msg *m)
{
	if (m->len < 1) return JS_UNDEFINED;
	return JS_ReadObject(qc, m->data + 1, m->len - 1, JS_READ_OBJ_SAB | JS_READ_OBJ_REFERENCE);
}

/* ---- workers and their queues ------------------------------------------------------- */

enum {
	/* to the page */
	WK_MESSAGE = 1, WK_ERROR, WK_LOADERROR, WK_CONSOLE, WK_FETCH, WK_CLOSED,
	/* to the worker */
	WK_POST, WK_REPLY,
};

struct wk_item {
	struct wk_item *next;
	int kind, id, status, line, col;
	struct wk_msg m;	/* a message; a reply's body (data alone, unless it failed) */
	char *s1, *s2, *s3, *s4;
	char **headers;
	bool has_body;
	/* a request's body that is bytes (an ArrayBuffer), not text */
	uint8_t *bb;
	size_t bl;
};

struct wk {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	atomic_int refs;
	atomic_int stop;
	struct wk_item *in, **in_end, *out, **out_end;
	/* the main thread's */
	int id;
	struct page *page;
	struct wk *next;
	/* given to the thread */
	char *url, *src, *name, *ua, *nav;
	size_t srclen;
	bool module;
	/* the thread's own */
	JSRuntime *rt;
	JSContext *qc;
	JSValue hooks;
	bool closing;
	int sync_seq;
	struct wk_rejected { JSValue promise, reason; } *rejected;
	size_t nrejected, rejected_cap;
};

static struct wk *wk_all;
static int wk_seq;
static atomic_int wk_woken;

static void wk_item_free(struct wk_item *it)
{
	wk_msg_free(&it->m);
	free(it->s1);
	free(it->s2);
	free(it->s3);
	free(it->s4);
	free(it->bb);
	if (it->headers != NULL) {
		for (char **h = it->headers; *h != NULL; h++) free(*h);
		free(it->headers);
	}
	free(it);
}

static void wk_unref(struct wk *w)
{
	if (atomic_fetch_sub(&w->refs, 1) != 1) return;
	for (struct wk_item *it = w->in, *n; it != NULL; it = n) { n = it->next; wk_item_free(it); }
	for (struct wk_item *it = w->out, *n; it != NULL; it = n) { n = it->next; wk_item_free(it); }
	pthread_mutex_destroy(&w->lock);
	pthread_cond_destroy(&w->cond);
	free(w->url);
	free(w->src);
	free(w->name);
	free(w->ua);
	free(w->nav);
	free(w);
}

static void wk_drain(void *pw);

/* (On the main thread, from its event wait: the queues are emptied from the scheduler.) */
static void wk_on_main(void)
{
	guit->misc->schedule(0, wk_drain, NULL);
}

static void wk_send(struct wk *w, struct wk_item *it, bool to_worker)
{
	pthread_mutex_lock(&w->lock);
	if (to_worker) {
		*w->in_end = it;
		w->in_end = &it->next;
		pthread_cond_broadcast(&w->cond);
	} else {
		*w->out_end = it;
		w->out_end = &it->next;
	}
	pthread_mutex_unlock(&w->lock);
	if (!to_worker && atomic_exchange(&wk_woken, 1) == 0 && nsfb_sdl2_call(wk_on_main) != 0)
		atomic_store(&wk_woken, 0);
}

/* ---- the worker's thread ------------------------------------------------------------ */

static char *wk_cstr(JSContext *qc, JSValueConst v)
{
	size_t len;
	const char *s = JS_ToCStringLen(qc, &len, v);
	if (s == NULL) { JS_FreeValue(qc, JS_GetException(qc)); return strdup(""); }
	char *r = malloc(len + 1);
	memcpy(r, s, len);
	r[len] = 0;
	JS_FreeCString(qc, s);
	return r;
}

static char **wk_strings(JSContext *qc, JSValueConst a)
{
	int64_t n = 0;
	if (!JS_IsArray(a) || JS_GetLength(qc, a, &n) < 0) n = 0;
	char **r = calloc(n + 1, sizeof *r);
	for (int64_t i = 0; i < n; i++) {
		JSValue v = JS_GetPropertyInt64(qc, a, i);
		r[i] = wk_cstr(qc, v);
		JS_FreeValue(qc, v);
	}
	return r;
}

static struct wk *wk_of(JSContext *qc) { return JS_GetContextOpaque(qc); }

/* Calls hooks[name](args...); an exception is the worker's uncaught error. */
static void wk_uncaught(struct wk *w);
static void wk_hook(struct wk *w, const char *name, int argc, JSValueConst *argv)
{
	JSValue f = JS_GetPropertyStr(w->qc, w->hooks, name);
	JSValue r = JS_Call(w->qc, f, w->hooks, argc, argv);
	JS_FreeValue(w->qc, f);
	if (JS_IsException(r)) wk_uncaught(w);
	JS_FreeValue(w->qc, r);
}

static void wk_uncaught(struct wk *w)
{
	JSValue e = JS_GetException(w->qc);
	if (!atomic_load(&w->stop) && !JS_IsUncatchableError(e)) {
		JSValue f = JS_GetPropertyStr(w->qc, w->hooks, "report");
		JSValue r = JS_Call(w->qc, f, w->hooks, 1, (JSValueConst *)&e);
		if (JS_IsException(r)) JS_FreeValue(w->qc, JS_GetException(w->qc));
		JS_FreeValue(w->qc, r);
		JS_FreeValue(w->qc, f);
	}
	JS_FreeValue(w->qc, e);
}

/* The answer to a request this thread waits for (sync: a negative number), or NULL if the worker is stopped. */
static struct wk_item *wk_wait_reply(struct wk *w, int id)
{
	struct wk_item *got = NULL;
	pthread_mutex_lock(&w->lock);
	while (got == NULL && !atomic_load(&w->stop)) {
		for (struct wk_item **q = &w->in; *q != NULL; q = &(*q)->next)
			if ((*q)->kind == WK_REPLY && (*q)->id == id) {
				got = *q;
				*q = got->next;
				if (*q == NULL) w->in_end = q;
				break;
			}
		if (got == NULL) pthread_cond_wait(&w->cond, &w->lock);
	}
	pthread_mutex_unlock(&w->lock);
	return got;
}

/* The headers of a request of the worker's own, that say what it is for (Fetch metadata): "dest=worker; mode=cors". */
static char **wk_kind(const char *kind)
{
	char **h = calloc(2, sizeof *h);
	if (h == NULL) return NULL;
	char line[64];
	snprintf(line, sizeof line, "X-NetSurf-Fetch: %s", kind);
	h[0] = strdup(line);
	return h;
}

/* Asks the page for a URL and waits: the reply, or NULL (stopped). */
static struct wk_item *wk_fetch_sync(struct wk *w, const char *method, const char *url, char **headers, const char *body, uint8_t *bb, size_t bl)
{
	struct wk_item *it = calloc(1, sizeof *it);
	it->kind = WK_FETCH;
	it->id = --w->sync_seq;
	it->s1 = strdup(method);
	it->s2 = strdup(url);
	it->headers = headers != NULL ? headers : calloc(1, sizeof(char *));
	if (body != NULL) { it->s3 = strdup(body); it->has_body = true; }
	if (bb != NULL) { it->bb = bb; it->bl = bl; it->has_body = true; }
	int id = it->id;
	wk_send(w, it, false);
	return wk_wait_reply(w, id);
}

static JSValue w_post(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	struct wk_item *it = calloc(1, sizeof *it);
	it->kind = WK_MESSAGE;
	if (!wk_write(qc, argv[0], argv[1], JS_ToBool(qc, argv[2]), &it->m)) { free(it); return JS_EXCEPTION; }
	wk_send(wk_of(qc), it, false);
	return JS_UNDEFINED;
}

static JSValue w_clone(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	struct wk_msg m = { 0 };
	if (!wk_write(qc, argv[0], argv[1], JS_ToBool(qc, argv[2]), &m)) return JS_EXCEPTION;
	JSValue r = wk_read(qc, &m);
	wk_msg_free(&m);
	return r;
}

static JSValue w_console(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	struct wk_item *it = calloc(1, sizeof *it);
	it->kind = WK_CONSOLE;
	it->s1 = wk_cstr(qc, argv[0]);
	it->s2 = wk_cstr(qc, argv[1]);
	wk_send(wk_of(qc), it, false);
	return JS_UNDEFINED;
}

/* error(message, filename, lineno, colno, stack): an error the worker did not handle, for the page. */
static JSValue w_error(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	struct wk_item *it = calloc(1, sizeof *it);
	it->kind = WK_ERROR;
	it->s1 = wk_cstr(qc, argv[0]);
	it->s2 = wk_cstr(qc, argv[1]);
	JS_ToInt32(qc, &it->line, argv[2]);
	JS_ToInt32(qc, &it->col, argv[3]);
	it->s3 = wk_cstr(qc, argv[4]);
	wk_send(wk_of(qc), it, false);
	return JS_UNDEFINED;
}

/* A request's body in an item: the bytes of an ArrayBuffer, or a string's. */
static void wk_body(JSContext *qc, JSValueConst v, struct wk_item *it)
{
	size_t len;
	uint8_t *p = JS_IsObject(v) ? JS_GetArrayBuffer(qc, &len, v) : NULL;
	if (p != NULL) {
		it->bb = malloc(len + 1);
		memcpy(it->bb, p, len);
		it->bl = len;
	} else {
		if (JS_IsObject(v)) JS_FreeValue(qc, JS_GetException(qc));
		it->s3 = wk_cstr(qc, v);
	}
}

/* fetch(id, method, url, headers, body): a request for the page to make; its answer comes as reply(id, ...). */
static JSValue w_fetch(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	struct wk_item *it = calloc(1, sizeof *it);
	it->kind = WK_FETCH;
	JS_ToInt32(qc, &it->id, argv[0]);
	it->s1 = wk_cstr(qc, argv[1]);
	it->s2 = wk_cstr(qc, argv[2]);
	it->headers = wk_strings(qc, argv[3]);
	if (!JS_IsNull(argv[4]) && !JS_IsUndefined(argv[4])) { wk_body(qc, argv[4], it); it->has_body = true; }
	wk_send(wk_of(qc), it, false);
	return JS_UNDEFINED;
}

/* A reply as the callback's arguments: [status, headers, body, url, error]. */
static JSValue wk_reply_value(JSContext *qc, struct wk_item *r)
{
	JSValue a = JS_NewArray(qc);
	JS_SetPropertyUint32(qc, a, 0, JS_NewInt32(qc, r->status));
	JS_SetPropertyUint32(qc, a, 1, JS_NewString(qc, r->s1 ? r->s1 : ""));
	JS_SetPropertyUint32(qc, a, 2, r->s3 ? JS_NULL : JS_NewArrayBufferCopy(qc, r->m.data ? r->m.data : (uint8_t *)"", r->m.len));
	JS_SetPropertyUint32(qc, a, 3, JS_NewString(qc, r->s2 ? r->s2 : ""));
	JS_SetPropertyUint32(qc, a, 4, r->s3 ? JS_NewString(qc, r->s3) : JS_NULL);
	return a;
}

/* fetchSync(method, url, headers, body) -> [status, headers, body, url, error]: the worker waits. */
static JSValue w_fetch_sync(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	struct wk *w = wk_of(qc);
	char *method = wk_cstr(qc, argv[0]), *url = wk_cstr(qc, argv[1]);
	struct wk_item body = { 0 };
	if (!JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) wk_body(qc, argv[3], &body);
	struct wk_item *r = wk_fetch_sync(w, method, url, wk_strings(qc, argv[2]), body.s3, body.bb, body.bl);
	free(method);
	free(url);
	free(body.s3);
	if (r == NULL) return JS_ThrowInternalError(qc, "the worker was stopped");
	JSValue a = wk_reply_value(qc, r);
	wk_item_free(r);
	return a;
}

static JSValue w_close(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	wk_of(qc)->closing = true;
	return JS_UNDEFINED;
}

static JSValue w_now(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return JS_NewFloat64(qc, t.tv_sec * 1000.0 + t.tv_nsec / 1e6);
}

static JSValue w_random(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	int n = 0;
	JS_ToInt32(qc, &n, argv[0]);
	if (n < 0) n = 0;
	if (n > 65536) n = 65536;
	uint8_t *b = malloc(n ? n : 1);
	FILE *f = fopen("/dev/urandom", "rb");
	bool ok = f != NULL && fread(b, 1, n, f) == (size_t)n;
	if (f != NULL) fclose(f);
	JSValue r = ok ? JS_NewArrayBufferCopy(qc, b, n) : JS_ThrowInternalError(qc, "no random numbers to be had");
	free(b);
	return r;
}

static JSValue w_encode(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	size_t len;
	const char *s = JS_ToCStringLen(qc, &len, argv[0]);
	if (s == NULL) return JS_EXCEPTION;
	JSValue r = JS_NewArrayBufferCopy(qc, (const uint8_t *)s, len);
	JS_FreeCString(qc, s);
	return r;
}

static JSValue w_decode(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	size_t len = 0;
	uint8_t *b = JS_GetArrayBuffer(qc, &len, argv[0]);
	if (b == NULL) { JS_FreeValue(qc, JS_GetException(qc)); return JS_NewString(qc, ""); }
	if (len >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) { b += 3; len -= 3; }
	return JS_NewStringLen(qc, (const char *)b, len);
}

/* (WEBDOG_TRACE, as webzdiag.c's for pages: every value a worker throws, caught or not, 2000 at most for each
 * worker, and with WEBDOG_TRACE=2 its script's source.) */
static __thread int wk_thrown, wk_tracing;
/* (Through the worker's console, to the page's log: a worker's thread writes nothing of its own.) */
static void wk_trace_send(JSContext *qc, const char *text)
{
	struct wk_item *it = calloc(1, sizeof *it);
	it->kind = WK_CONSOLE;
	it->s1 = strdup("log");
	it->s2 = strdup(text);
	wk_send(wk_of(qc), it, false);
}
static void wk_trace_throw(JSContext *qc, JSValueConst obj)
{
	if (wk_tracing || wk_thrown >= 2000) return;
	wk_tracing = 1;
	wk_thrown++;
	const char *v = NULL;
	JSValue m = JS_UNDEFINED;
	if (JS_IsError(obj)) { m = JS_GetPropertyStr(qc, obj, "message"); v = JS_IsString(m) ? JS_ToCString(qc, m) : NULL; }
	else if (!JS_IsObject(obj)) v = JS_ToCString(qc, obj);
	JSValue e = JS_NewError(qc);
	JSValue st = JS_IsException(e) ? JS_UNDEFINED : JS_GetPropertyStr(qc, e, "stack");
	const char *sts = JS_IsString(st) ? JS_ToCString(qc, st) : NULL;
	const char *nl = sts != NULL ? strchr(sts, '\n') : NULL;
	char line[600];
	snprintf(line, sizeof line, "trace: worker throw %s: %.200s | %.*s", JS_IsError(obj) ? "an error" : JS_IsObject(obj) ? "an object" : "a value",
		v != NULL ? v : "", sts == NULL ? 0 : nl != NULL ? (int)(nl - sts) : 200, sts != NULL ? sts : "");
	wk_trace_send(qc, line);
	if (v != NULL) JS_FreeCString(qc, v);
	if (sts != NULL) JS_FreeCString(qc, sts);
	JS_FreeValue(qc, st);
	JS_FreeValue(qc, e);
	JS_FreeValue(qc, m);
	wk_tracing = 0;
}
static int wk_trace_level(void)
{
	const char *t = getenv("WEBDOG_TRACE");
	return t != NULL && t[0] > '0' && t[0] <= '9' ? t[0] - '0' : 0;
}

/* evalScript(source, url): a classic script run in the worker's global scope (importScripts). */
static JSValue w_eval(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv)
{
	size_t len;
	const char *src = JS_ToCStringLen(qc, &len, argv[0]);
	if (src == NULL) return JS_EXCEPTION;
	const char *url = JS_ToCString(qc, argv[1]);
	JSValue r = JS_Eval(qc, src, len, url ? url : "script", JS_EVAL_TYPE_GLOBAL);
	JS_FreeCString(qc, src);
	if (url) JS_FreeCString(qc, url);
	if (JS_IsException(r)) return r;
	JS_FreeValue(qc, r);
	return JS_UNDEFINED;
}

/* ---- modules: fetched from the page, the worker waiting --------------------------------- */

static bool wk_has_scheme(const char *s)
{
	if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return false;
	for (s++; *s && *s != ':'; s++)
		if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.')) return false;
	return *s == ':';
}

/* spec resolved against base (absolute, hierarchical), with its dot segments removed; NULL if it cannot be. */
static char *wk_join(const char *base, const char *spec)
{
	if (wk_has_scheme(spec)) return strdup(spec);
	const char *auth = strstr(base, "://");
	if (auth == NULL) return NULL;
	const char *path = strchr(auth + 3, '/');
	size_t origin_len = path ? (size_t)(path - base) : strlen(base);
	char *joined;
	if (spec[0] == '/' && spec[1] == '/') {
		joined = malloc((auth - base) + 1 + strlen(spec) + 1);
		sprintf(joined, "%.*s:%s", (int)(auth - base), base, spec);
		return joined;
	}
	/* (The base's path, without its query and fragment, up to its last '/'.) */
	size_t base_len = strcspn(base, "?#");
	if (spec[0] == '/') {
		joined = malloc(origin_len + strlen(spec) + 1);
		sprintf(joined, "%.*s%s", (int)origin_len, base, spec);
	} else if (spec[0] == '?' || spec[0] == '#') {
		joined = malloc(base_len + strlen(spec) + 1);
		sprintf(joined, "%.*s%s", (int)base_len, base, spec);
	} else {
		size_t dir = base_len;
		while (dir > origin_len && base[dir - 1] != '/') dir--;
		if (dir <= origin_len) { joined = malloc(origin_len + strlen(spec) + 2); sprintf(joined, "%.*s/%s", (int)origin_len, base, spec); }
		else { joined = malloc(dir + strlen(spec) + 1); sprintf(joined, "%.*s%s", (int)dir, base, spec); }
	}
	/* Dot segments, in the path alone. */
	char *p = joined + origin_len, *end = p + strcspn(p, "?#");
	char *out = malloc(strlen(joined) + 2), *o = out;
	memcpy(o, joined, origin_len);
	o += origin_len;
	char *path_start = o;
	while (p < end) {
		char *seg = p + 1, *next = seg;
		while (next < end && *next != '/') next++;
		size_t sl = next - seg;
		if (sl == 1 && seg[0] == '.') {
			if (next == end) *o++ = '/';
		} else if (sl == 2 && seg[0] == '.' && seg[1] == '.') {
			while (o > path_start && *--o != '/');
			if (next == end) *o++ = '/';
		} else {
			*o++ = '/';
			memcpy(o, seg, sl);
			o += sl;
		}
		p = next;
	}
	if (o == path_start) *o++ = '/';
	strcpy(o, end);
	free(joined);
	return out;
}

static char *wk_module_normalize(JSContext *qc, const char *base, const char *spec, void *opaque)
{
	(void)opaque;
	bool relative = spec[0] == '/' || strncmp(spec, "./", 2) == 0 || strncmp(spec, "../", 3) == 0;
	char *r = relative || wk_has_scheme(spec) ? wk_join(base, spec) : NULL;
	if (r == NULL) {
		JS_ThrowTypeError(qc, "Failed to resolve module specifier \"%s\" (relative to %s)", spec, base);
		return NULL;
	}
	char *q = js_strdup(qc, r);
	free(r);
	return q;
}

/* Compiles a module's source, its import.meta.url set: the compiled module (JS_EXCEPTION if it would not). */
static JSValue wk_compile(JSContext *qc, const char *name, const char *src, size_t len)
{
	JSValue f = JS_Eval(qc, src, len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
	if (JS_IsException(f)) return f;
	JSValue meta = JS_GetImportMeta(qc, JS_VALUE_GET_PTR(f));
	if (JS_IsObject(meta)) JS_DefinePropertyValueStr(qc, meta, "url", JS_NewString(qc, name), JS_PROP_C_W_E);
	JS_FreeValue(qc, meta);
	return f;
}

static JSModuleDef *wk_compile_module(JSContext *qc, const char *name, const char *src, size_t len)
{
	JSValue f = wk_compile(qc, name, src, len);
	if (JS_IsException(f)) return NULL;
	JSModuleDef *m = JS_VALUE_GET_PTR(f);
	JS_FreeValue(qc, f);
	return m;
}

static JSModuleDef *wk_module_load(JSContext *qc, const char *name, void *opaque, JSValueConst attributes)
{
	(void)attributes;
	struct wk *w = opaque;
	struct wk_item *r = wk_fetch_sync(w, "GET", name, wk_kind("dest=script; mode=cors"), NULL, NULL, 0);
	if (r == NULL) { JS_ThrowInternalError(qc, "the worker was stopped"); return NULL; }
	JSModuleDef *m = NULL;
	if (r->s3 != NULL || r->status < 200 || r->status > 299)
		JS_ThrowTypeError(qc, "Failed to load the module %s (%s)", name, r->s3 ? r->s3 : "its server said no");
	else
		m = wk_compile_module(qc, name, (const char *)(r->m.data ? r->m.data : (uint8_t *)""), r->m.len);
	wk_item_free(r);
	return m;
}

/* ---- the worker's life --------------------------------------------------------------------- */

static int wk_interrupt(JSContext *qc, void *opaque)
{
	(void)qc;
	return atomic_load(&((struct wk *)opaque)->stop);
}

static void wk_rejection(JSContext *qc, JSValueConst promise, JSValueConst reason, bool handled, void *opaque)
{
	struct wk *w = opaque;
	if (handled) {
		for (size_t i = 0; i < w->nrejected; i++)
			if (JS_VALUE_GET_PTR(w->rejected[i].promise) == JS_VALUE_GET_PTR(promise)) {
				JS_FreeValue(qc, w->rejected[i].promise);
				JS_FreeValue(qc, w->rejected[i].reason);
				w->rejected[i] = w->rejected[--w->nrejected];
				break;
			}
		return;
	}
	if (w->nrejected == w->rejected_cap) {
		w->rejected_cap = w->rejected_cap ? w->rejected_cap * 2 : 8;
		w->rejected = realloc(w->rejected, w->rejected_cap * sizeof *w->rejected);
	}
	w->rejected[w->nrejected++] = (struct wk_rejected){ JS_DupValue(qc, promise), JS_DupValue(qc, reason) };
}

/* Runs the jobs QuickJS has (promises' reactions), then says which rejections nobody handled. */
static void wk_jobs(struct wk *w)
{
	JSContext *jc;
	while (!atomic_load(&w->stop) && JS_IsJobPending(w->rt))
		if (JS_ExecutePendingJob(w->rt, &jc) < 0) wk_uncaught(w);
	while (w->nrejected > 0 && !atomic_load(&w->stop)) {
		struct wk_rejected r = w->rejected[--w->nrejected];
		JSValueConst a[2] = { r.promise, r.reason };
		wk_hook(w, "unhandled", 2, a);
		JS_FreeValue(w->qc, r.promise);
		JS_FreeValue(w->qc, r.reason);
		while (!atomic_load(&w->stop) && JS_IsJobPending(w->rt))
			if (JS_ExecutePendingJob(w->rt, &jc) < 0) wk_uncaught(w);
	}
}

/* The next item for the worker, waiting up to ms (forever if negative); NULL if none came or it was stopped. */
static struct wk_item *wk_next(struct wk *w, double ms)
{
	struct timespec until;
	if (ms >= 0) {
		clock_gettime(CLOCK_REALTIME, &until);
		long long ns = until.tv_nsec + (long long)(ms * 1e6);
		until.tv_sec += ns / 1000000000LL;
		until.tv_nsec = ns % 1000000000LL;
	}
	pthread_mutex_lock(&w->lock);
	while (w->in == NULL && !atomic_load(&w->stop) && ms != 0) {
		if (ms < 0) pthread_cond_wait(&w->cond, &w->lock);
		else if (pthread_cond_timedwait(&w->cond, &w->lock, &until) == ETIMEDOUT) break;
	}
	struct wk_item *it = atomic_load(&w->stop) ? NULL : w->in;
	if (it != NULL) {
		w->in = it->next;
		if (w->in == NULL) w->in_end = &w->in;
	}
	pthread_mutex_unlock(&w->lock);
	return it;
}

static void wk_handle(struct wk *w, struct wk_item *it)
{
	JSContext *qc = w->qc;
	if (it->kind == WK_POST) {
		JSValue v = wk_read(qc, &it->m);
		if (JS_IsException(v)) {
			JS_FreeValue(qc, JS_GetException(qc));
			wk_hook(w, "messageerror", 0, NULL);
		} else {
			JSValueConst a[2] = { v, JS_NewBool(qc, it->m.data[0] != 0) };
			wk_hook(w, "receive", 2, a);
		}
		JS_FreeValue(qc, v);
	} else if (it->kind == WK_REPLY) {
		JSValue r = wk_reply_value(qc, it);
		JSValue a[6] = { JS_NewInt32(qc, it->id) };
		for (int i = 0; i < 5; i++) a[i + 1] = JS_GetPropertyUint32(qc, r, i);
		wk_hook(w, "reply", 6, (JSValueConst *)a);
		for (int i = 0; i < 6; i++) JS_FreeValue(qc, a[i]);
		JS_FreeValue(qc, r);
	}
}

static void wk_post_simple(struct wk *w, int kind)
{
	struct wk_item *it = calloc(1, sizeof *it);
	it->kind = kind;
	wk_send(w, it, false);
}

/* Runs the worker's script: false if it could not be had. */
static bool wk_start_script(struct wk *w)
{
	JSContext *qc = w->qc;
	char *src = w->src;
	size_t len = w->srclen;
	struct wk_item *r = NULL;
	if (src == NULL) {
		r = wk_fetch_sync(w, "GET", w->url, wk_kind(w->module ? "dest=worker; mode=cors" : "dest=worker; mode=same-origin"), NULL, NULL, 0);
		if (r == NULL) return false;
		if (r->s3 != NULL || r->status < 200 || r->status > 299) { wk_item_free(r); return false; }
		src = (char *)(r->m.data ? r->m.data : (uint8_t *)"");
		len = r->m.len;
		/* (Redirected: the worker's location is where it ended.) */
		if (r->s2 != NULL && r->s2[0] && strcmp(r->s2, w->url) != 0) {
			free(w->url);
			w->url = strdup(r->s2);
			JSValue u = JS_NewString(qc, w->url);
			wk_hook(w, "located", 1, (JSValueConst *)&u);
			JS_FreeValue(qc, u);
		}
	}
	if (wk_trace_level() > 1) {
		char *t = malloc(len + strlen(w->url) + 64);
		if (t != NULL) {
			sprintf(t, "trace-source worker %s\n%.*s\ntrace-source-end", w->url, (int)len, src);
			wk_trace_send(qc, t);
			free(t);
		}
	}
	/* (JS_Eval wants a NUL after the source.) */
	char *copy = malloc(len + 1);
	memcpy(copy, src, len);
	copy[len] = 0;
	if (r != NULL) wk_item_free(r);
	if (w->module) {
		JSValue m = wk_compile(qc, w->url, copy, len);
		if (JS_IsException(m)) wk_uncaught(w);
		else {
			JSValue p = JS_EvalFunction(qc, m);
			if (JS_IsException(p)) wk_uncaught(w);
			else wk_hook(w, "settle", 1, (JSValueConst *)&p);
			JS_FreeValue(qc, p);
		}
	} else {
		JSValue v = JS_Eval(qc, copy, len, w->url, JS_EVAL_TYPE_GLOBAL);
		if (JS_IsException(v)) wk_uncaught(w);
		JS_FreeValue(qc, v);
	}
	free(copy);
	return true;
}

void ossys_intl_install(JSContext *ctx);

static void *wk_main(void *arg)
{
	struct wk *w = arg;
	JSRuntime *rt = JS_NewRuntime();
	JSContext *qc = rt != NULL ? JS_NewContext(rt) : NULL;
	if (qc == NULL) {
		wk_post_simple(w, WK_LOADERROR);
		goto end;
	}
	w->rt = rt;
	w->qc = qc;
	JS_SetMaxStackSize(rt, WK_JS_STACK);
	JS_UpdateStackTop(rt);
	JS_SetInterruptHandler(rt, wk_interrupt, w);
	JS_SetSharedArrayBufferFunctions(rt, &wk_sab_fns);
	JS_SetCanBlock(rt, true);
	JS_SetHostPromiseRejectionTracker(rt, wk_rejection, w);
	JS_SetModuleLoaderFunc2(rt, wk_module_normalize, wk_module_load, NULL, w);
	JS_SetContextOpaque(qc, w);
	if (wk_trace_level() > 0) JS_SetThrowCallback(rt, wk_trace_throw);
	ossys_intl_install(qc);
	static const JSCFunctionListEntry natives[] = {
		JS_CFUNC_DEF("post", 3, w_post), JS_CFUNC_DEF("clone", 3, w_clone), JS_CFUNC_DEF("console", 2, w_console),
		JS_CFUNC_DEF("error", 5, w_error), JS_CFUNC_DEF("fetch", 5, w_fetch), JS_CFUNC_DEF("fetchSync", 4, w_fetch_sync),
		JS_CFUNC_DEF("close", 0, w_close), JS_CFUNC_DEF("now", 0, w_now), JS_CFUNC_DEF("random", 1, w_random),
		JS_CFUNC_DEF("encode", 1, w_encode), JS_CFUNC_DEF("decode", 1, w_decode), JS_CFUNC_DEF("evalScript", 2, w_eval),
	};
	JSValue n = JS_NewObject(qc);
	JS_SetPropertyFunctionList(qc, n, natives, sizeof natives / sizeof natives[0]);
	JSValue info = JS_NewObject(qc);
	JS_SetPropertyStr(qc, info, "name", JS_NewString(qc, w->name));
	JS_SetPropertyStr(qc, info, "href", JS_NewString(qc, w->url));
	JS_SetPropertyStr(qc, info, "ua", JS_NewString(qc, w->ua));
	JSValue nav = JS_ParseJSON(qc, w->nav, strlen(w->nav), "navigator");
	if (JS_IsException(nav)) { JS_FreeValue(qc, JS_GetException(qc)); nav = JS_NewObject(qc); }
	JSValue origin = JS_GetPropertyStr(qc, nav, "origin"), page = JS_GetPropertyStr(qc, nav, "page");
	JS_SetPropertyStr(qc, info, "origin", origin);
	JS_SetPropertyStr(qc, info, "page", page);
	JS_SetPropertyStr(qc, info, "nav", nav);
	w->hooks = JS_UNDEFINED;
	JSValue code = JS_ReadObject(qc, worker_js, worker_js_size, JS_READ_OBJ_BYTECODE);
	JSValue f = JS_IsException(code) ? code : JS_EvalFunction(qc, code);
	if (!JS_IsException(f)) {
		JSValueConst a[2] = { n, info };
		w->hooks = JS_Call(qc, f, JS_UNDEFINED, 2, a);
	}
	JS_FreeValue(qc, f);
	JS_FreeValue(qc, n);
	JS_FreeValue(qc, info);
	if (JS_IsException(f) || JS_IsException(w->hooks)) {
		JSValue e = JS_GetException(qc);
		const char *s = JS_ToCString(qc, e);
		fprintf(stderr, "WebDog: worker.js failed: %s\n", s ? s : "?");
		if (s) JS_FreeCString(qc, s);
		JS_FreeValue(qc, e);
		w->hooks = JS_UNDEFINED;
		wk_post_simple(w, WK_LOADERROR);
		goto end;
	}
	if (!wk_start_script(w)) {
		if (!atomic_load(&w->stop)) wk_post_simple(w, WK_LOADERROR);
		goto end;
	}
	/* The event loop: jobs, the first timer due and its jobs, then a message or a reply (waiting for one
	 * until the next timer), until the worker closes itself or is stopped. */
	for (;;) {
		wk_jobs(w);
		if (w->closing || atomic_load(&w->stop)) break;
		JSValue tick = JS_GetPropertyStr(qc, w->hooks, "tick");
		JSValue t = JS_Call(qc, tick, w->hooks, 0, NULL);
		JS_FreeValue(qc, tick);
		double ms = -1;
		if (JS_IsException(t)) wk_uncaught(w);
		else JS_ToFloat64(qc, &ms, t);
		JS_FreeValue(qc, t);
		wk_jobs(w);
		if (w->closing || atomic_load(&w->stop)) break;
		if (ms == 0) {
			/* (A timer is due still: a message waiting goes first, without waiting.) */
			struct wk_item *it = wk_next(w, 0);
			if (it != NULL) { wk_handle(w, it); wk_item_free(it); }
			continue;
		}
		struct wk_item *it = wk_next(w, ms);
		if (it != NULL) { wk_handle(w, it); wk_item_free(it); }
	}
end:
	if (qc != NULL) {
		for (size_t i = 0; i < w->nrejected; i++) {
			JS_FreeValue(qc, w->rejected[i].promise);
			JS_FreeValue(qc, w->rejected[i].reason);
		}
		free(w->rejected);
		JS_FreeValue(qc, w->hooks);
		JS_FreeContext(qc);
	}
	if (rt != NULL) JS_FreeRuntime(rt);
	w->rt = NULL;
	w->qc = NULL;
	wk_post_simple(w, WK_CLOSED);
	wk_unref(w);
	return NULL;
}

/* ---- the page's side ------------------------------------------------------------------------ */

static struct wk *wk_by_id(int id)
{
	for (struct wk *w = wk_all; w != NULL; w = w->next)
		if (w->id == id) return w;
	return NULL;
}

/* Stops a worker and forgets it (its thread ends by itself, and frees it). */
static void wk_stop(struct wk *w)
{
	for (struct wk **q = &wk_all; *q != NULL; q = &(*q)->next)
		if (*q == w) { *q = w->next; break; }
	pthread_mutex_lock(&w->lock);
	atomic_store(&w->stop, 1);
	pthread_cond_broadcast(&w->cond);
	pthread_mutex_unlock(&w->lock);
	w->page = NULL;
	wk_unref(w);
}

/* (ossys_native_close: a page's workers end with it.) */
static void workers_close(struct page *p)
{
	for (struct wk *w = wk_all, *next; w != NULL; w = next) {
		next = w->next;
		if (w->page == p) wk_stop(w);
	}
}

/* Calls __ossys.workerEvent(id, kind, ...) on the worker's page; the arguments are on the stack already. */
static void wk_event(struct page *p, int nargs)
{
	(void)dukky_pcall(p->ctx, nargs, true);
	duk_pop_2(p->ctx);
}

static bool wk_event_begin(struct page *p, struct wk *w, const char *kind)
{
	duk_context *ctx = p->ctx;
	duk_quickjs_prepare(ctx);
	duk_get_global_string(ctx, "__ossys");
	if (!duk_get_prop_string(ctx, -1, "workerEvent")) { duk_pop_2(ctx); return false; }
	duk_push_int(ctx, w->id);
	duk_push_string(ctx, kind);
	return true;
}

static void wk_deliver(struct wk *w, struct wk_item *it)
{
	struct page *p = w->page;
	if (p == NULL || p->ctx == NULL || p->htmlc == NULL) return;
	duk_context *ctx = p->ctx;
	JSContext *qc = duk_quickjs_context(ctx);
	switch (it->kind) {
	case WK_MESSAGE: {
		JSValue v = wk_read(qc, &it->m);
		bool bad = JS_IsException(v);
		if (bad) JS_FreeValue(qc, JS_GetException(qc));
		if (!wk_event_begin(p, w, bad ? "messageerror" : "message")) { JS_FreeValue(qc, v); return; }
		duk_quickjs_push(ctx, bad ? JS_UNDEFINED : v);
		duk_push_boolean(ctx, it->m.data[0] != 0);
		wk_event(p, 4);
		break;
	}
	case WK_ERROR:
		if (!wk_event_begin(p, w, "error")) return;
		duk_push_string(ctx, it->s1);
		duk_push_string(ctx, it->s2);
		duk_push_int(ctx, it->line);
		duk_push_int(ctx, it->col);
		duk_push_string(ctx, it->s3);
		wk_event(p, 7);
		break;
	case WK_CONSOLE:
		if (!wk_event_begin(p, w, "console")) return;
		duk_push_string(ctx, it->s1);
		duk_push_string(ctx, it->s2);
		wk_event(p, 4);
		break;
	case WK_FETCH: {
		if (!wk_event_begin(p, w, "fetch")) return;
		duk_push_int(ctx, it->id);
		duk_push_string(ctx, it->s1);
		duk_push_string(ctx, it->s2);
		duk_push_array(ctx);
		for (int i = 0; it->headers != NULL && it->headers[i] != NULL; i++) {
			duk_push_string(ctx, it->headers[i]);
			duk_put_prop_index(ctx, -2, i);
		}
		if (it->bb != NULL) duk_quickjs_push(ctx, JS_NewArrayBufferCopy(duk_quickjs_context(ctx), it->bb, it->bl));
		else if (it->has_body) duk_push_string(ctx, it->s3);
		else duk_push_null(ctx);
		wk_event(p, 7);
		break;
	}
	case WK_LOADERROR:
	case WK_CLOSED:
		if (!wk_event_begin(p, w, it->kind == WK_CLOSED ? "closed" : "loaderror")) return;
		wk_event(p, 2);
		break;
	}
}

static void wk_drain(void *pw)
{
	(void)pw;
	atomic_store(&wk_woken, 0);
	/* (What the page's handlers do may stop workers: each is held while its items are given.) */
	size_t n = 0, cap = 0;
	struct wk **list = NULL;
	for (struct wk *w = wk_all; w != NULL; w = w->next) {
		if (n == cap) { cap = cap ? cap * 2 : 8; list = realloc(list, cap * sizeof *list); }
		atomic_fetch_add(&w->refs, 1);
		list[n++] = w;
	}
	for (size_t i = 0; i < n; i++) {
		struct wk *w = list[i];
		pthread_mutex_lock(&w->lock);
		struct wk_item *it = w->out;
		w->out = NULL;
		w->out_end = &w->out;
		pthread_mutex_unlock(&w->lock);
		while (it != NULL) {
			struct wk_item *next = it->next;
			bool closed = it->kind == WK_CLOSED;
			wk_deliver(w, it);
			wk_item_free(it);
			it = next;
			/* (A worker that ended by itself: forgotten once the page has heard.) */
			if (closed && w->page != NULL) wk_stop(w);
		}
		wk_unref(w);
	}
	free(list);
}

static char *wk_dup_arg(duk_context *ctx, duk_idx_t i)
{
	if (duk_is_null(ctx, i) || duk_is_undefined(ctx, i)) return NULL;
	duk_size_t len = 0;
	const char *s = duk_safe_to_lstring(ctx, i, &len);
	char *r = malloc(len + 1);
	memcpy(r, s, len);
	r[len] = 0;
	return r;
}

/* Throws QuickJS's pending exception into the page's script, as the bindings' errors are thrown. */
static duk_ret_t wk_throw(duk_context *ctx)
{
	JSContext *qc = duk_quickjs_context(ctx);
	duk_quickjs_push(ctx, JS_GetException(qc));
	duk_throw(ctx);
	return 0;
}

/* worker(op, ...): the page's natives for workers (ossys.js's Worker).
 *   start(url, source or null, name, module, userAgent, navigator JSON) -> id
 *   post(id, value, transfer, envelope)     a message for the worker (written now; transfers detached)
 *   reply(id, request, status, headers, body ArrayBuffer or null, url, error or null)
 *   terminate(id)
 *   clone(value, transfer, envelope) -> the value written and read again (structuredClone) */
static duk_ret_t n_worker(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	JSContext *qc = duk_quickjs_context(ctx);
	const char *op = duk_safe_to_string(ctx, 0);
	if (strcmp(op, "clone") == 0) {
		struct wk_msg m = { 0 };
		if (!wk_write(qc, duk_quickjs_value(ctx, 1), duk_quickjs_value(ctx, 2), duk_to_boolean(ctx, 3), &m)) return wk_throw(ctx);
		JSValue v = wk_read(qc, &m);
		wk_msg_free(&m);
		if (JS_IsException(v)) return wk_throw(ctx);
		duk_quickjs_push(ctx, v);
		return 1;
	}
	if (strcmp(op, "start") == 0) {
		if (p == NULL || p->htmlc == NULL) return duk_error(ctx, DUK_ERR_ERROR, "InvalidStateError: the page has gone");
		struct wk *w = calloc(1, sizeof *w);
		pthread_mutex_init(&w->lock, NULL);
		pthread_cond_init(&w->cond, NULL);
		atomic_init(&w->refs, 2);
		atomic_init(&w->stop, 0);
		w->in_end = &w->in;
		w->out_end = &w->out;
		w->url = wk_dup_arg(ctx, 1);
		w->src = wk_dup_arg(ctx, 2);
		w->srclen = w->src ? strlen(w->src) : 0;
		w->name = wk_dup_arg(ctx, 3);
		w->module = duk_to_boolean(ctx, 4);
		w->ua = wk_dup_arg(ctx, 5);
		w->nav = wk_dup_arg(ctx, 6);
		if (w->url == NULL) w->url = strdup("about:blank");
		if (w->name == NULL) w->name = strdup("");
		if (w->ua == NULL) w->ua = strdup("");
		if (w->nav == NULL) w->nav = strdup("{}");
		w->id = ++wk_seq;
		w->page = p;
		pthread_attr_t a;
		pthread_attr_init(&a);
		pthread_attr_setstacksize(&a, WK_STACK);
		pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
		pthread_t t;
		int e = pthread_create(&t, &a, wk_main, w);
		pthread_attr_destroy(&a);
		if (e != 0) {
			atomic_store(&w->refs, 1);
			wk_unref(w);
			return duk_error(ctx, DUK_ERR_ERROR, "a worker's thread could not be started (%s)", strerror(e));
		}
		w->next = wk_all;
		wk_all = w;
		duk_push_int(ctx, w->id);
		return 1;
	}
	struct wk *w = wk_by_id(duk_to_int(ctx, 1));
	if (strcmp(op, "post") == 0) {
		struct wk_item *it = calloc(1, sizeof *it);
		it->kind = WK_POST;
		if (!wk_write(qc, duk_quickjs_value(ctx, 2), duk_quickjs_value(ctx, 3), duk_to_boolean(ctx, 4), &it->m)) {
			free(it);
			return wk_throw(ctx);
		}
		/* (A worker that has ended takes nothing, but its transfers are detached as if it had.) */
		if (w == NULL) wk_item_free(it); else wk_send(w, it, true);
		return 0;
	}
	if (strcmp(op, "reply") == 0) {
		if (w == NULL) return 0;
		struct wk_item *it = calloc(1, sizeof *it);
		it->kind = WK_REPLY;
		it->id = duk_to_int(ctx, 2);
		it->status = duk_to_int(ctx, 3);
		it->s1 = wk_dup_arg(ctx, 4);
		size_t len = 0;
		uint8_t *b = duk_is_null(ctx, 5) || duk_is_undefined(ctx, 5) ? NULL : JS_GetArrayBuffer(qc, &len, duk_quickjs_value(ctx, 5));
		if (b == NULL && JS_HasException(qc)) JS_FreeValue(qc, JS_GetException(qc));
		if (b != NULL) {
			it->m.data = malloc(len ? len : 1);
			memcpy(it->m.data, b, len);
			it->m.len = len;
		}
		it->s2 = wk_dup_arg(ctx, 6);
		it->s3 = wk_dup_arg(ctx, 7);
		if (b == NULL && it->s3 == NULL) it->s3 = strdup("no answer");
		wk_send(w, it, true);
		return 0;
	}
	if (strcmp(op, "terminate") == 0) {
		if (w != NULL) wk_stop(w);
		return 0;
	}
	return duk_error(ctx, DUK_ERR_TYPE_ERROR, "worker: no such operation '%s'", op);
}
