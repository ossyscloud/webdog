/* Object URLs for NetSurf's fetchers: a page's Blobs by their blob: URLs.
 *
 * Copyright 2026 The OSSys authors. Part of NetSurf; GNU General Public License, version 2.
 *
 * Included by ossys_native.c (after the page list, before the request code). URL.createObjectURL keeps the
 * bytes here (a copy: the Blob's own are the page's) under the last part of the URL, a random UUID; the
 * "blob" fetcher, registered when the first is made, serves them with the Blob's type as an image, a style
 * sheet, a script, a frame or a link asks. A URL lasts until revoked or its page is closed; a fetch that has
 * begun holds the bytes until it is done.
 */

#include <stdarg.h>
#include <libwapcaplet/libwapcaplet.h>
#include "utils/ring.h"
#include "content/fetchers.h"

struct blobent {
	char *id, *type;
	char *name; /* the file name of an <a download> that is to save it, or NULL */
	uint8_t *data;
	size_t len;
	int refs;
	struct page *page;
	struct blobent *next;
};

static struct blobent *blobents;
static bool blob_registered;

static void blobent_unref(struct blobent *b)
{
	if (--b->refs > 0) return;
	free(b->id);
	free(b->type);
	free(b->name);
	free(b->data);
	free(b);
}

/* The part of a blob: URL that names it: what follows its last slash. */
static const char *blob_id(const char *url)
{
	const char *s = strrchr(url, '/');
	return s != NULL ? s + 1 : url;
}

static struct blobent *blob_find(const char *url)
{
	const char *id = blob_id(url);
	for (struct blobent *b = blobents; b != NULL; b = b->next)
		if (strcmp(b->id, id) == 0) return b;
	return NULL;
}

static void blob_forget(struct blobent *b)
{
	for (struct blobent **q = &blobents; *q != NULL; q = &(*q)->next)
		if (*q == b) { *q = b->next; break; }
	blobent_unref(b);
}

/* The name an <a download> gives the file a blob: URL is saved as (interaction.c); the fetcher says it. */
void ossys_blob_download_name(const char *url, const char *name)
{
	struct blobent *b = blob_find(url);
	if (b == NULL) return;
	free(b->name);
	b->name = strdup(name);
}

/* A page's object URLs go with it. */
static void blobs_close(struct page *p)
{
	for (struct blobent *b = blobents, *n; b != NULL; b = n) {
		n = b->next;
		if (b->page == p) blob_forget(b);
	}
}

/* ---- the fetcher ---------------------------------------------------------------------------- */

struct fetch_blob_context {
	struct fetch *parent_fetch;
	nsurl *url;
	struct blobent *blob;
	bool aborted, locked;
	struct fetch_blob_context *r_next, *r_prev;
};

static struct fetch_blob_context *blob_ring;

static bool fetch_blob_initialise(lwc_string *scheme) { (void)scheme; return true; }
static void fetch_blob_finalise(lwc_string *scheme) { (void)scheme; }
static bool fetch_blob_can_fetch(const nsurl *url) { (void)url; return true; }

static void fetch_blob_callback(const fetch_msg *msg, struct fetch_blob_context *c)
{
	c->locked = true;
	fetch_send_callback(msg, c->parent_fetch);
	c->locked = false;
}

static void fetch_blob_header(struct fetch_blob_context *c, const char *fmt, ...)
{
	char header[256];
	fetch_msg msg;
	va_list ap;
	va_start(ap, fmt);
	int len = vsnprintf(header, sizeof header, fmt, ap);
	va_end(ap);
	if (len >= (int)sizeof header || len < 0) return;
	msg.type = FETCH_HEADER;
	msg.data.header_or_data.len = len;
	msg.data.header_or_data.buf = (const uint8_t *)header;
	fetch_blob_callback(&msg, c);
}

static void *fetch_blob_setup(struct fetch *parent_fetch, nsurl *url, bool only_2xx, bool downgrade_tls,
	const char *post_urlenc, const struct fetch_multipart_data *post_multipart, const char **headers)
{
	struct fetch_blob_context *c = calloc(1, sizeof *c);
	if (c == NULL) return NULL;
	c->parent_fetch = parent_fetch;
	c->url = nsurl_ref(url);
	c->blob = blob_find(nsurl_access(url));
	if (c->blob != NULL) c->blob->refs++;
	RING_INSERT(blob_ring, c);
	return c;
}

static bool fetch_blob_start(void *ctx) { (void)ctx; return true; }

static void fetch_blob_free(void *ctx)
{
	struct fetch_blob_context *c = ctx;
	nsurl_unref(c->url);
	if (c->blob != NULL) blobent_unref(c->blob);
	free(c);
}

static void fetch_blob_abort(void *ctx)
{
	((struct fetch_blob_context *)ctx)->aborted = true;
}

static void fetch_blob_poll(lwc_string *scheme)
{
	struct fetch_blob_context *c, *save = NULL;
	(void)scheme;
	while (blob_ring != NULL) {
		c = blob_ring;
		RING_REMOVE(blob_ring, c);
		if (c->locked) { RING_INSERT(save, c); continue; }
		if (!c->aborted) {
			fetch_msg msg;
			if (c->blob == NULL) {
				msg.type = FETCH_ERROR;
				msg.data.error = "no such object URL";
				fetch_blob_callback(&msg, c);
			} else {
				fetch_set_http_code(c->parent_fetch, 200);
				fetch_blob_header(c, "Content-Type: %s", c->blob->type);
				if (!c->aborted) fetch_blob_header(c, "Content-Length: %zu", c->blob->len);
				if (!c->aborted) fetch_blob_header(c, "Cache-Control: max-age=31536000");
				if (!c->aborted && c->blob->name != NULL) {
					char *q = c->blob->name;
					/* (A name's quotes and control characters are left out of the header.) */
					char safe[200];
					size_t k = 0;
					for (; *q != 0 && k < sizeof safe - 1; q++) if ((unsigned char)*q >= 32 && *q != '"' && *q != '\\' && *q != 127) safe[k++] = *q;
					safe[k] = 0;
					fetch_blob_header(c, "Content-Disposition: attachment; filename=\"%s\"", safe);
				}
				if (!c->aborted) {
					msg.type = FETCH_DATA;
					msg.data.header_or_data.buf = c->blob->data;
					msg.data.header_or_data.len = c->blob->len;
					fetch_blob_callback(&msg, c);
				}
				if (!c->aborted) {
					msg.type = FETCH_FINISHED;
					fetch_blob_callback(&msg, c);
				}
			}
		}
		fetch_remove_from_queues(c->parent_fetch);
		fetch_free(c->parent_fetch);
	}
	blob_ring = save;
}

static void blob_register(void)
{
	lwc_string *scheme = NULL;
	if (blob_registered) return;
	blob_registered = true;
	if (lwc_intern_string("blob", 4, &scheme) != lwc_error_ok) return;
	const struct fetcher_operation_table ops = {
		.initialise = fetch_blob_initialise,
		.acceptable = fetch_blob_can_fetch,
		.setup = fetch_blob_setup,
		.start = fetch_blob_start,
		.abort = fetch_blob_abort,
		.free = fetch_blob_free,
		.poll = fetch_blob_poll,
		.finalise = fetch_blob_finalise,
	};
	if (fetcher_add(scheme, &ops) != NSERROR_OK) lwc_string_unref(scheme);
}

/* blobs(url, bytes, type): keeps a Blob's bytes (an ArrayBuffer or a view of one) for a blob: URL;
 * blobs(url, null): forgets them. */
static duk_ret_t n_blobs(duk_context *ctx)
{
	struct page *p = page_of(ctx);
	JSContext *qc = duk_quickjs_context(ctx);
	const char *url = duk_safe_to_string(ctx, 0);
	struct blobent *old = blob_find(url);
	if (duk_is_null(ctx, 1)) {
		if (old != NULL) blob_forget(old);
		return 0;
	}
	if (old != NULL) blob_forget(old);
	JSValue v = duk_quickjs_value(ctx, 1);
	size_t off = 0, len = 0, bpe = 0;
	uint8_t *base = NULL;
	JSValue ab = JS_GetTypedArrayBuffer(qc, v, &off, &len, &bpe);
	if (!JS_IsException(ab)) {
		size_t total;
		base = JS_GetArrayBuffer(qc, &total, ab);
		JS_FreeValue(qc, ab);
	} else {
		JS_FreeValue(qc, JS_GetException(qc));
		base = JS_GetArrayBuffer(qc, &len, v);
		off = 0;
	}
	if (base == NULL && len != 0) { JS_FreeValue(qc, JS_GetException(qc)); return duk_error(ctx, DUK_ERR_TYPE_ERROR, "blobs: bytes are required"); }
	struct blobent *b = calloc(1, sizeof *b);
	b->id = strdup(blob_id(url));
	b->type = strdup(duk_safe_to_string(ctx, 2));
	b->data = malloc(len + 1);
	if (len > 0) memcpy(b->data, base + off, len);
	b->len = len;
	b->refs = 1;
	b->page = p;
	b->next = blobents;
	blobents = b;
	blob_register();
	return 0;
}
