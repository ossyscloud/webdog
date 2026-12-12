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
 * Images as scripts expect them (OSSys; image_load.h).
 *
 * An img element a script asks about gets a record, kept as the node's user
 * data and so freed with the node: the source it stands for, whether that is
 * loading, loaded or broken, the size, the event waiting to be told, and the
 * content handle of the record's own fetch (if it made one: an element with a
 * box in the page leaves the fetching to the page). load and error are told
 * once a source has settled, from a queue run when the caller has returned,
 * so that no script runs inside the content cache's callbacks or while boxes
 * are being made.
 */

#include <stdlib.h>
#include <string.h>

#include <dom/dom.h>

#include "utils/errors.h"
#include "utils/log.h"
#include "utils/corestrings.h"
#include "utils/nsurl.h"
#include "netsurf/misc.h"
#include "netsurf/content.h"
#include "netsurf/plotters.h"
#include "content/hlcache.h"
#include "desktop/gui_internal.h"

#include "duktape.h"
#include "html/box.h"
#include "html/private.h"
#include "html/img_choose.h"
#include "netsurf/image_load.h"

/* (ossys_native.c) the element a script's object stands for, or NULL */
struct dom_node *ossys_native_node_arg(duk_context *ctx, duk_idx_t idx);

enum { OP_INFO, OP_LOAD, OP_RESET, OP_CHOOSE };
enum { ST_NONE, ST_LOADING, ST_DONE, ST_BROKEN };
enum { EV_NONE, EV_LOAD, EV_ERROR };

struct imgrec {
	struct dom_node *node;	/**< not a reference: the record goes with the node */
	char *src;		/**< the src attribute this is about */
	int state, event;
	int w, h;
	struct hlcache_handle *handle;	/**< the record's own fetch */
	bool released;		/**< the cache let the handle go inside its call */
	bool queued;
	struct imgrec *next;	/**< the queue of events to tell */
};

static struct imgrec *qhead, *qtail;
static bool qscheduled;
static dom_string *key;

static bool have_key(void)
{
	if (key == NULL && dom_string_create((const uint8_t *) "ossys_image",
			11, &key) != DOM_NO_ERR)
		key = NULL;
	return key != NULL;
}

static void dequeue(struct imgrec *r)
{
	struct imgrec *p = NULL, *q;
	if (!r->queued)
		return;
	for (q = qhead; q != NULL && q != r; p = q, q = q->next)
		;
	if (q == NULL)
		return;
	if (p != NULL)
		p->next = r->next;
	else
		qhead = r->next;
	if (qtail == r)
		qtail = p;
	r->next = NULL;
	r->queued = false;
}

static void forget_fetch(struct imgrec *r)
{
	if (r->handle != NULL)
		hlcache_handle_release(r->handle);
	r->handle = NULL;
}

/* Back to knowing nothing, for a source (NULL: none). */
static void clear(struct imgrec *r, const char *src)
{
	dequeue(r);
	forget_fetch(r);
	free(r->src);
	r->src = src != NULL ? strdup(src) : NULL;
	r->state = ST_NONE;
	r->event = EV_NONE;
	r->w = r->h = 0;
}

static void user_data(dom_node_operation operation, dom_string *k, void *data,
		struct dom_node *src, struct dom_node *dst)
{
	struct imgrec *r = data;
	if (operation != DOM_NODE_DELETED || r == NULL || key == NULL ||
			!dom_string_isequal(k, key))
		return;
	clear(r, NULL);
	free(r);
}

static struct imgrec *of_node(struct dom_node *node)
{
	struct imgrec *r = NULL;
	if (node == NULL || !have_key() ||
			dom_node_get_user_data(node, key, &r) != DOM_NO_ERR)
		return NULL;
	return r;
}

static struct imgrec *make(struct dom_node *node)
{
	struct imgrec *r = of_node(node);
	void *old = NULL;
	if (r != NULL || !have_key())
		return r;
	r = calloc(1, sizeof *r);
	if (r == NULL)
		return NULL;
	r->node = node;
	if (dom_node_set_user_data(node, key, r, user_data, &old) != DOM_NO_ERR) {
		free(r);
		return NULL;
	}
	return r;
}

/* The page the element is in, if it is still a page (script can run). */
static struct html_content *page_of(struct dom_node *node)
{
	struct html_content *html = NULL;
	dom_document *doc = NULL;
	if (dom_node_get_owner_document(node, &doc) != DOM_NO_ERR || doc == NULL)
		return NULL;
	if (dom_node_get_user_data(doc, corestring_dom___ns_key_html_content_data,
			&html) != DOM_NO_ERR)
		html = NULL;
	dom_node_unref(doc);
	return html;
}

/* --- telling ---------------------------------------------------------------- */

static void flush(void *p)
{
	struct imgrec *r;
	qscheduled = false;
	while ((r = qhead) != NULL) {
		struct dom_node *node = r->node;
		int ev = r->event;
		dom_string *type = NULL;
		qhead = r->next;
		if (qhead == NULL)
			qtail = NULL;
		r->next = NULL;
		r->queued = false;
		r->event = EV_NONE;
		if (ev == EV_NONE || page_of(node) == NULL)
			continue;
		if (dom_string_create((const uint8_t *) (ev == EV_LOAD ? "load" : "error"),
				ev == EV_LOAD ? 4 : 5, &type) != DOM_NO_ERR)
			continue;
		dom_node_ref(node);
		fire_generic_dom_event(type, node, false, false);
		dom_string_unref(type);
		dom_node_unref(node);
	}
}

static void settle(struct imgrec *r, bool ok, int w, int h)
{
	r->state = ok ? ST_DONE : ST_BROKEN;
	r->event = ok ? EV_LOAD : EV_ERROR;
	r->w = ok ? w : 0;
	r->h = ok ? h : 0;
	if (!r->queued) {
		r->queued = true;
		r->next = NULL;
		if (qtail != NULL)
			qtail->next = r;
		else
			qhead = r;
		qtail = r;
	}
	if (!qscheduled) {
		qscheduled = true;
		guit->misc->schedule(0, flush, NULL);
	}
}

/* --- the page's own images --------------------------------------------------- */

void ossys_image_settled(struct html_content *c, struct box *box,
		struct hlcache_handle *object, bool ok)
{
	struct dom_node *node = box != NULL ? box->node : NULL;
	dom_html_element_type tag;
	struct imgrec *r;
	struct nsurl *nu;
	const char *src;
	float density;
	bool responsive;
	if (node == NULL || c->jsthread == NULL ||
			dom_html_element_get_tag_type((dom_html_element *) node, &tag) != DOM_NO_ERR ||
			tag != DOM_HTML_ELEMENT_TYPE_IMG)
		return;
	/* (the element's source as the page chose it: its own fetch is keyed
	 * the same way, by the address) */
	nu = ossys_img_url(c, node, &density, &responsive);
	if (nu == NULL)
		return;
	src = nsurl_access(nu);
	r = of_node(node);
	if (r != NULL && r->src != NULL && strcmp(r->src, src) == 0 &&
			r->state >= ST_DONE) {
		/* (told already: the element's own load came first) */
		nsurl_unref(nu);
		return;
	}
	if (r == NULL)
		r = make(node);
	if (r != NULL) {
		if (r->src == NULL || strcmp(r->src, src) != 0)
			clear(r, src);
		else
			forget_fetch(r);	/* (the page's has done what the element's was for) */
		settle(r, ok, ok ? content_get_width(object) : 0,
				ok ? content_get_height(object) : 0);
	}
	nsurl_unref(nu);
}

struct hlcache_handle *ossys_image_content(struct dom_node *node)
{
	struct imgrec *r = of_node(node);
	struct box *box = NULL;
	if (r != NULL && r->handle != NULL && r->state == ST_DONE)
		return r->handle;
	if (node != NULL && dom_node_get_user_data(node,
			corestring_dom___ns_key_box_node_data, &box) == DOM_NO_ERR &&
			box != NULL)
		return box->object;
	return NULL;
}

/* --- the element's own fetch ----------------------------------------------------- */

static nserror own_callback(hlcache_handle *object, const hlcache_event *event,
		void *pw)
{
	struct imgrec *r = pw;
	switch (event->type) {
	case CONTENT_MSG_DONE:
		if (r->state == ST_LOADING)
			settle(r, true, content_get_width(object), content_get_height(object));
		break;
	case CONTENT_MSG_ERROR:
		hlcache_handle_release(object);
		r->handle = NULL;
		r->released = true;
		if (r->state == ST_LOADING)
			settle(r, false, 0, 0);
		break;
	case CONTENT_MSG_GETTHREAD:
		*(event->data.jsthread) = NULL;
		break;
	default:
		break;
	}
	return NSERROR_OK;
}

static void start(struct imgrec *r, const char *raw, const char *absolute)
{
	struct html_content *c = page_of(r->node);
	hlcache_child_context child;
	nsurl *url = NULL;
	nserror err;
	clear(r, raw);
	if (c == NULL || nsurl_create(absolute, &url) != NSERROR_OK) {
		settle(r, false, 0, 0);
		return;
	}
	child.charset = c->encoding;
	child.quirks = c->base.quirks;
	r->state = ST_LOADING;
	r->released = false;
	err = hlcache_handle_retrieve(url, HLCACHE_RETRIEVE_SNIFF_TYPE,
			content_get_url(&c->base), NULL, own_callback, r, &child,
			CONTENT_IMAGE, &r->handle);
	nsurl_unref(url);
	if (r->released)
		r->handle = NULL;
	if (err != NSERROR_OK) {
		r->handle = NULL;
		if (r->state == ST_LOADING)
			settle(r, false, 0, 0);
	}
}

/* --- the script's calls ------------------------------------------------------------ */

duk_ret_t image_native(duk_context *ctx);

/* (INFO, element, src) the state (0 nothing known, 1 loading, 2 loaded, 3
 * broken), natural width and height of what the element's src names;
 * (LOAD, element, src, absolute src) starts the element's own fetch, over
 * the last, and returns the state; (RESET, element, src) forgets what is
 * known, the source being a new one. */
duk_ret_t image_native(duk_context *ctx)
{
	int op = duk_get_int(ctx, 0);
	struct dom_node *node = ossys_native_node_arg(ctx, 1);
	const char *src = duk_is_string(ctx, 2) ? duk_get_string(ctx, 2) : "";
	struct imgrec *r;
	int state = ST_NONE, w = 0, h = 0;
	if (node == NULL)
		return 0;
	r = of_node(node);
	switch (op) {
	case OP_INFO:
		if (r != NULL && r->src != NULL && strcmp(r->src, src) == 0) {
			state = r->state; w = r->w; h = r->h;
		} else {
			struct box *box = NULL;
			if (dom_node_get_user_data(node, corestring_dom___ns_key_box_node_data,
					&box) == DOM_NO_ERR && box != NULL && box->object != NULL) {
				state = content_get_status(box->object) == CONTENT_STATUS_DONE ?
						ST_DONE : ST_LOADING;
				w = content_get_width(box->object);
				h = content_get_height(box->object);
			}
		}
		duk_push_array(ctx);
		duk_push_int(ctx, state); duk_put_prop_index(ctx, -2, 0);
		duk_push_int(ctx, w); duk_put_prop_index(ctx, -2, 1);
		duk_push_int(ctx, h); duk_put_prop_index(ctx, -2, 2);
		return 1;
	case OP_LOAD:
		if (r == NULL)
			r = make(node);
		if (r != NULL)
			start(r, src, duk_is_string(ctx, 3) ? duk_get_string(ctx, 3) : "");
		duk_push_int(ctx, r != NULL ? r->state : ST_NONE);
		return 1;
	case OP_CHOOSE: {
		/* (the address the element shows now, and the density of the
		 * candidate chosen; nothing if it shows none) */
		struct html_content *c = page_of(node);
		struct nsurl *nu = NULL;
		float density = 1;
		bool responsive;
		if (c != NULL)
			nu = ossys_img_url(c, node, &density, &responsive);
		if (nu == NULL) {
			duk_push_null(ctx);
			return 1;
		}
		duk_push_array(ctx);
		duk_push_string(ctx, nsurl_access(nu)); duk_put_prop_index(ctx, -2, 0);
		duk_push_number(ctx, density); duk_put_prop_index(ctx, -2, 1);
		nsurl_unref(nu);
		return 1;
	}
	case OP_RESET:
		if (r == NULL)
			r = make(node);
		if (r != NULL)
			clear(r, src);
		return 0;
	}
	return 0;
}
