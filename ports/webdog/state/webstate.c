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
 * Element state in the style system (OSSys): see webstate.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dom/dom.h>
#include <libcss/libcss.h>

#include "utils/corestrings.h"
#include "css/select.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "netsurf/content.h"
#include "netsurf/keypress.h"
#include "netsurf/mouse.h"
#include "netsurf/window.h"
#include "netsurf/browser_window.h"
#include "desktop/gui_internal.h"
#include "desktop/browser_private.h"
#include "desktop/scrollbar.h"
#include "desktop/textarea.h"
#include "content/content_protected.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/box_inspect.h"
#include "html/form_internal.h"
#include "html/interaction.h"
#include "html/restyle.h"
#include "html/shadow.h"
#include "html/webinput.h"
#include "html/webstate.h"
#include "html/html_layer.h"

/* At most this many ancestors are in a chain (hover, active, focus-within). */
#define CHAIN 64

/* ---- what the style sheets test --------------------------------------------- */

struct key {
	lwc_string *name;	/* a class or an id (not referenced: the
				 * sheets hold it), or NULL */
	uint16_t mask;
	uint8_t kind;
};

/* What a selection context's sheets' selectors test of state
 * (css_stylesheet_state_dependencies). */
struct index {
	css_select_ctx *ctx;
	uint32_t sheets;
	bool valid;
	uint32_t all;		/* every state tested */
	uint32_t any;		/* those tested by a compound naming nothing */
	uint32_t sibling;	/* before a sibling combinator */
	uint32_t has;		/* inside :has() */
	struct key *keys;	/* classes and ids, by name: open addressing */
	uint32_t size, n;
	struct key *elems;	/* element names */
	uint32_t nelems, celems;
	bool failed;
};

static void index_clear(struct index *x)
{
	free(x->keys);
	free(x->elems);
	memset(x, 0, sizeof *x);
}

static uint32_t key_slot(const struct index *x, lwc_string *name, uint8_t kind)
{
	return (uint32_t) ((((uintptr_t) name) >> 4) * 2654435761u + kind) &
			(x->size - 1);
}

static void key_put(struct index *x, lwc_string *name, uint8_t kind, uint16_t mask)
{
	uint32_t i;
	if (x->n * 2 >= x->size) {
		struct key *old = x->keys;
		uint32_t osize = x->size;
		x->size = osize == 0 ? 64 : osize * 2;
		x->keys = calloc(x->size, sizeof *x->keys);
		x->n = 0;
		if (x->keys == NULL) {
			x->failed = true;
			x->size = 0;
			free(old);
			return;
		}
		for (uint32_t k = 0; k < osize; k++)
			if (old[k].name != NULL)
				key_put(x, old[k].name, old[k].kind, old[k].mask);
		free(old);
	}
	i = key_slot(x, name, kind);
	while (x->keys[i].name != NULL) {
		if (x->keys[i].name == name && x->keys[i].kind == kind) {
			x->keys[i].mask |= mask;
			return;
		}
		i = (i + 1) & (x->size - 1);
	}
	x->keys[i].name = name;
	x->keys[i].kind = kind;
	x->keys[i].mask = mask;
	x->n++;
}

static uint16_t key_get(const struct index *x, lwc_string *name, uint8_t kind)
{
	uint32_t i;
	if (x->size == 0 || name == NULL)
		return 0;
	i = key_slot(x, name, kind);
	while (x->keys[i].name != NULL) {
		if (x->keys[i].name == name && x->keys[i].kind == kind)
			return x->keys[i].mask;
		i = (i + 1) & (x->size - 1);
	}
	return 0;
}

static void index_key(void *pw, uint32_t states, css_state_dep_kind kind,
		lwc_string *name)
{
	struct index *x = pw;
	x->all |= states;
	if (kind != CSS_STATE_DEP_ELEMENT) {
		key_put(x, name, (uint8_t) kind, (uint16_t) states);
		return;
	}
	for (uint32_t i = 0; i < x->nelems; i++)
		if (x->elems[i].name == name) {
			x->elems[i].mask |= states;
			return;
		}
	if (x->nelems == x->celems) {
		uint32_t cap = x->celems == 0 ? 8 : x->celems * 2;
		struct key *e = realloc(x->elems, cap * sizeof *e);
		if (e == NULL) {
			x->failed = true;
			return;
		}
		x->elems = e;
		x->celems = cap;
	}
	x->elems[x->nelems].name = name;
	x->elems[x->nelems].kind = (uint8_t) kind;
	x->elems[x->nelems].mask = (uint16_t) states;
	x->nelems++;
}

/* Brings an index up to date with a selection context. */
static bool index_of(struct index *x, css_select_ctx *ctx)
{
	uint32_t count = 0;
	if (ctx == NULL || css_select_ctx_count_sheets(ctx, &count) != CSS_OK)
		return false;
	if (x->valid && x->ctx == ctx && x->sheets == count)
		return true;
	index_clear(x);
	for (uint32_t i = 0; i < count; i++) {
		const css_stylesheet *sheet = NULL;
		if (css_select_ctx_get_sheet(ctx, i, &sheet) == CSS_OK &&
				sheet != NULL)
			css_stylesheet_state_dependencies(sheet, &x->any,
					&x->sibling, &x->has, index_key, x);
	}
	x->all |= x->any | x->sibling | x->has;
	if (x->failed)
		x->any = x->all;
	x->ctx = ctx;
	x->sheets = count;
	x->valid = true;
	return true;
}

/* Whether a change of these states at an element may change a style: a
 * compound that tests one of them names nothing, or names the element's
 * name, one of its classes or its id. */
static uint32_t index_matters(const struct index *x, dom_node *n, uint32_t states)
{
	uint32_t m = 0;
	lwc_string **classes = NULL;
	uint32_t nclasses = 0;
	dom_string *s = NULL;

	if ((x->all & states) == 0)
		return 0;
	m = x->any & states;
	if (m == states)
		return m;
	if (x->nelems > 0 && dom_node_get_node_name(n, &s) == DOM_NO_ERR &&
			s != NULL) {
		const char *d = dom_string_data(s);
		size_t len = dom_string_byte_length(s);
		for (uint32_t i = 0; i < x->nelems; i++)
			if (lwc_string_length(x->elems[i].name) == len &&
					strncasecmp(lwc_string_data(
					x->elems[i].name), d, len) == 0)
				m |= x->elems[i].mask & states;
		dom_string_unref(s);
		s = NULL;
	}
	if (x->size == 0)
		return m;
	if (dom_element_get_classes((dom_element *) n, &classes,
			&nclasses) == DOM_NO_ERR) {
		for (uint32_t i = 0; i < nclasses; i++) {
			m |= key_get(x, classes[i], CSS_STATE_DEP_CLASS) & states;
			lwc_string_unref(classes[i]);
		}
	}
	if (dom_element_get_attribute(n, corestring_dom_id, &s) == DOM_NO_ERR &&
			s != NULL) {
		lwc_string *id = NULL;
		if (dom_string_intern(s, &id) == DOM_NO_ERR && id != NULL) {
			m |= key_get(x, id, CSS_STATE_DEP_ID) & states;
			lwc_string_unref(id);
		}
		dom_string_unref(s);
	}
	return m;
}

/* ---- per document -------------------------------------------------------------- */

struct chain {
	dom_node *n[CHAIN];	/* referenced, the innermost first */
	unsigned len;
};

struct doc {
	html_content *c;
	struct chain hover, active, within;
	dom_node *focus;	/* referenced, or NULL */
	bool visible;
	dom_node *target;	/* referenced, or NULL */
	/* open popovers, modal dialogs (innermost last), indeterminate
	 * check boxes: referenced */
	dom_node *flagged[32];
	unsigned flags[32];
	unsigned nflagged;
	struct index idx[2];	/* the document's context, and a shadow tree's */
	struct doc *next;
};

static struct doc *docs;
/* How many nodes are in any document's hover, active and focus chains (the
 * selection callbacks are asked of every element: nothing is looked at
 * while none is in a state). */
static unsigned in_state;
/* While a click is made for the keyboard: the pointer has not moved. */
static bool synthetic;
/* While focus is being moved here: what NetSurf says of its text fields
 * taking and losing the caret meanwhile is our own doing. */
static bool moving;

static struct doc *doc_of(html_content *c, bool make)
{
	for (struct doc *d = docs; d != NULL; d = d->next)
		if (d->c == c)
			return d;
	if (!make)
		return NULL;
	struct doc *d = calloc(1, sizeof *d);
	if (d == NULL)
		return NULL;
	d->c = c;
	d->next = docs;
	docs = d;
	return d;
}

static bool chain_has(const struct chain *ch, dom_node *n)
{
	for (unsigned i = 0; i < ch->len; i++)
		if (ch->n[i] == n)
			return true;
	return false;
}

static bool is_element(dom_node *n)
{
	dom_node_type t;
	return n != NULL && dom_node_get_node_type(n, &t) == DOM_NO_ERR &&
			t == DOM_ELEMENT_NODE;
}

/* The parent element in the flat tree (through slots, and from a shadow
 * tree to its host), not a reference; NULL at the root. */
static dom_node *flat_parent(dom_node *n)
{
	dom_node *p = NULL;
	if (shadow_trees_exist) {
		p = shadow_flat_parent(n);
		if (p != NULL && shadow_host_of(p) != NULL) {
			/* (a shadow root: its host) */
			dom_node *h = shadow_host_of(p);
			dom_node_unref(p);
			p = dom_node_ref(h);
		}
	} else if (dom_node_get_parent_node(n, &p) != DOM_NO_ERR) {
		p = NULL;
	}
	if (p != NULL)
		dom_node_unref(p); /* (held by the tree) */
	return is_element(p) ? p : NULL;
}

/* An element and its ancestors. */
static void chain_make(struct chain *ch, dom_node *n)
{
	ch->len = 0;
	for (; n != NULL && ch->len < CHAIN; n = flat_parent(n))
		ch->n[ch->len++] = dom_node_ref(n);
}

static void chain_free(struct chain *ch)
{
	for (unsigned i = 0; i < ch->len; i++)
		dom_node_unref(ch->n[i]);
	in_state -= ch->len;
	ch->len = 0;
}

static struct index *index_for(struct doc *d, dom_node *n)
{
	css_select_ctx *ctx = NULL;
	if (shadow_trees_exist)
		ctx = shadow_select_ctx(d->c, n);
	if (ctx == NULL || ctx == d->c->select_ctx) {
		return index_of(&d->idx[0], d->c->select_ctx) ? &d->idx[0] :
				NULL;
	}
	return index_of(&d->idx[1], ctx) ? &d->idx[1] : NULL;
}

/* A state changed at an element: what it may change is built again, or
 * drawn again (html/restyle.c), if a rule could care. */
static void changed(struct doc *d, dom_node *n, uint32_t states)
{
	html_content *c = d->c;
	struct index *x;
	uint32_t m;
	/* (what selection keeps of :has()'s answers is not used again) */
	nscss_changed();
	if (n == NULL || c->had_initial_layout == false || c->layout == NULL)
		return;
	x = index_for(d, n);
	if (x == NULL)
		return;
	m = index_matters(x, n, states);
	if (m == 0)
		return;
	html_restyle_state(c, n, (x->sibling & m) != 0, (x->has & m) != 0);
}

/* Moves a chain to a new innermost element: the elements that left it and
 * those that came into it are told the state changed. */
static void chain_move(struct doc *d, struct chain *ch, dom_node *to,
		uint32_t state)
{
	struct chain now;
	unsigned i;
	if ((ch->len > 0 ? ch->n[0] : NULL) == to)
		return;
	chain_make(&now, to);
	in_state += now.len;
	for (i = 0; i < ch->len; i++)
		if (!chain_has(&now, ch->n[i]))
			changed(d, ch->n[i], state);
	for (i = 0; i < now.len; i++)
		if (!chain_has(ch, now.n[i]))
			changed(d, now.n[i], state);
	chain_free(ch);
	*ch = now;
}

/* ---- the selection callbacks ------------------------------------------------- */

bool html_state_is_hover(dom_node *n)
{
	if (in_state == 0)
		return false;
	for (struct doc *d = docs; d != NULL; d = d->next)
		if (chain_has(&d->hover, n))
			return true;
	return false;
}

bool html_state_is_active(dom_node *n)
{
	if (in_state == 0)
		return false;
	for (struct doc *d = docs; d != NULL; d = d->next)
		if (chain_has(&d->active, n))
			return true;
	return false;
}

bool html_state_is_focus(dom_node *n)
{
	if (in_state == 0)
		return false;
	for (struct doc *d = docs; d != NULL; d = d->next)
		if (d->focus == n)
			return true;
	return false;
}

static bool is_within(dom_node *n)
{
	if (in_state == 0)
		return false;
	for (struct doc *d = docs; d != NULL; d = d->next)
		if (chain_has(&d->within, n))
			return true;
	return false;
}

static bool is_focus_visible(dom_node *n)
{
	if (in_state == 0)
		return false;
	for (struct doc *d = docs; d != NULL; d = d->next)
		if (d->focus == n)
			return d->visible;
	return false;
}

bool html_state_is_target(dom_node *n)
{
	for (struct doc *d = docs; d != NULL; d = d->next)
		if (d->target == n)
			return true;
	return false;
}

unsigned html_state_top_layer(const html_content *c, dom_node **out,
		bool *modal, unsigned most)
{
	unsigned n = 0;
	for (struct doc *d = docs; d != NULL; d = d->next) {
		if (d->c != c)
			continue;
		for (unsigned i = 0; i < d->nflagged && n < most; i++)
			if (d->flags[i] & (HTML_STATE_MODAL | HTML_STATE_POPOVER)) {
				modal[n] = (d->flags[i] & HTML_STATE_MODAL) != 0;
				out[n++] = d->flagged[i];
			}
		break;
	}
	return n;
}

bool html_state_flag(dom_node *n, unsigned which)
{
	for (struct doc *d = docs; d != NULL; d = d->next)
		for (unsigned i = 0; i < d->nflagged; i++)
			if (d->flagged[i] == n && (d->flags[i] & which))
				return true;
	return false;
}

static dom_html_element_type tag_of(dom_node *n)
{
	dom_html_element_type tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
	if (dom_html_element_get_tag_type(n, &tag) != DOM_NO_ERR)
		return DOM_HTML_ELEMENT_TYPE__UNKNOWN;
	return tag;
}

static bool has_attr(dom_node *n, const char *name)
{
	dom_string *s = NULL;
	bool has = false;
	if (dom_string_create_interned((const uint8_t *) name, strlen(name),
			&s) != DOM_NO_ERR)
		return false;
	if (dom_element_has_attribute(n, s, &has) != DOM_NO_ERR)
		has = false;
	dom_string_unref(s);
	return has;
}

/* An attribute's value, in buf (empty if absent); false if absent. */
static bool attr(dom_node *n, const char *name, char *buf, size_t len)
{
	dom_string *s = NULL, *v = NULL;
	buf[0] = 0;
	if (dom_string_create_interned((const uint8_t *) name, strlen(name),
			&s) != DOM_NO_ERR)
		return false;
	if (dom_element_get_attribute(n, s, &v) != DOM_NO_ERR)
		v = NULL;
	dom_string_unref(s);
	if (v == NULL)
		return false;
	snprintf(buf, len, "%.*s", (int) dom_string_byte_length(v),
			dom_string_data(v));
	dom_string_unref(v);
	return true;
}

/* An input's type, in lower case ("text" if none). */
static void input_type(dom_node *n, char *buf, size_t len)
{
	if (!attr(n, "type", buf, len) || buf[0] == 0)
		snprintf(buf, len, "text");
	for (char *p = buf; *p; p++)
		if (*p >= 'A' && *p <= 'Z')
			*p += 'a' - 'A';
}

/* Whether an element is one the user types text into. */
static bool is_text_field(dom_node *n)
{
	static const char *const others[] = { "checkbox", "radio", "submit",
		"reset", "button", "image", "file", "hidden", "color", "range",
		NULL };
	char t[24];
	dom_html_element_type tag = tag_of(n);
	if (tag == DOM_HTML_ELEMENT_TYPE_TEXTAREA)
		return true;
	if (tag != DOM_HTML_ELEMENT_TYPE_INPUT)
		return false;
	input_type(n, t, sizeof t);
	for (int i = 0; others[i] != NULL; i++)
		if (strcmp(t, others[i]) == 0)
			return false;
	return true;
}

static bool is_form_element(dom_html_element_type tag)
{
	switch (tag) {
	case DOM_HTML_ELEMENT_TYPE_BUTTON:
	case DOM_HTML_ELEMENT_TYPE_INPUT:
	case DOM_HTML_ELEMENT_TYPE_SELECT:
	case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
	case DOM_HTML_ELEMENT_TYPE_OPTGROUP:
	case DOM_HTML_ELEMENT_TYPE_OPTION:
	case DOM_HTML_ELEMENT_TYPE_FIELDSET:
		return true;
	default:
		return false;
	}
}

bool html_state_is_checked(dom_node *n)
{
	bool on = false;
	char t[24];
	switch (tag_of(n)) {
	case DOM_HTML_ELEMENT_TYPE_INPUT:
		input_type(n, t, sizeof t);
		if (strcmp(t, "checkbox") != 0 && strcmp(t, "radio") != 0)
			return false;
		if (dom_html_input_element_get_checked(
				(dom_html_input_element *) n, &on) != DOM_NO_ERR)
			return false;
		return on;
	case DOM_HTML_ELEMENT_TYPE_OPTION:
		if (dom_html_option_element_get_selected(
				(dom_html_option_element *) n, &on) != DOM_NO_ERR)
			return false;
		return on;
	default:
		return false;
	}
}

bool html_state_is_disabled(dom_node *n)
{
	return is_form_element(tag_of(n)) && has_attr(n, "disabled");
}

bool html_state_is_enabled(dom_node *n)
{
	return is_form_element(tag_of(n)) && !has_attr(n, "disabled");
}

/* Whether a text field's value is empty. */
static bool value_empty(dom_node *n)
{
	dom_string *v = NULL;
	bool empty = true;
	dom_exception e;
	if (tag_of(n) == DOM_HTML_ELEMENT_TYPE_TEXTAREA)
		e = dom_html_text_area_element_get_value(
				(dom_html_text_area_element *) n, &v);
	else
		e = dom_html_input_element_get_value(
				(dom_html_input_element *) n, &v);
	if (e == DOM_NO_ERR && v != NULL) {
		empty = dom_string_byte_length(v) == 0;
		dom_string_unref(v);
	}
	return empty;
}

css_error html_state_node_has(void *pw, void *node, lwc_string *name,
		bool *match)
{
	dom_node *n = node;
	const char *s = lwc_string_data(name);
	size_t len = lwc_string_length(name);
	(void) pw;
	*match = false;
#define IS(w) (len == sizeof(w) - 1 && memcmp(s, w, len) == 0)
	if (IS("focus-within")) {
		*match = is_within(n);
	} else if (IS("focus-visible")) {
		*match = is_focus_visible(n);
	} else if (IS("popover-open")) {
		*match = html_state_flag(n, HTML_STATE_POPOVER);
	} else if (IS("modal")) {
		*match = html_state_flag(n, HTML_STATE_MODAL);
	} else if (IS("open")) {
		dom_html_element_type tag = tag_of(n);
		*match = (tag == DOM_HTML_ELEMENT_TYPE_DETAILS ||
				tag == DOM_HTML_ELEMENT_TYPE_DIALOG) &&
				has_attr(n, "open");
	} else if (IS("placeholder-shown")) {
		*match = is_text_field(n) && has_attr(n, "placeholder") &&
				value_empty(n);
	} else if (IS("indeterminate")) {
		*match = html_state_flag(n, HTML_STATE_INDETERMINATE);
	} else if (IS("required") || IS("optional")) {
		dom_html_element_type tag = tag_of(n);
		if (tag == DOM_HTML_ELEMENT_TYPE_INPUT ||
				tag == DOM_HTML_ELEMENT_TYPE_SELECT ||
				tag == DOM_HTML_ELEMENT_TYPE_TEXTAREA) {
			bool req = has_attr(n, "required");
			*match = IS("required") ? req : !req;
		}
	} else if (IS("read-only") || IS("read-write")) {
		bool rw = is_text_field(n) && !has_attr(n, "readonly") &&
				!has_attr(n, "disabled");
		if (!rw) {
			char v[16];
			rw = attr(n, "contenteditable", v, sizeof v) &&
					strcasecmp(v, "false") != 0;
		}
		*match = IS("read-write") ? rw : !rw;
	}
#undef IS
	return CSS_OK;
}

/* ---- the user agent's rules ------------------------------------------------------ */

static const char ua_rules[] =
	"[hidden]:not([hidden=until-found]) { display: none }\n"
	"details { display: block }\n"
	"details > summary:first-of-type { display: list-item; cursor: pointer;"
	" margin-left: 1em; list-style-image: url(\"data:image/svg+xml,"
	"%3Csvg xmlns='http://www.w3.org/2000/svg' width='8' height='8'%3E"
	"%3Cpath d='M1 0L7 4L1 8Z' fill='%23333'/%3E%3C/svg%3E\") }\n"
	"details[open] > summary:first-of-type { list-style-image: url(\""
	"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg'"
	" width='8' height='8'%3E%3Cpath d='M0 1L8 1L4 7Z' fill='%23333'/%3E"
	"%3C/svg%3E\") }\n"
	"details:not([open]) > :not(summary:first-of-type) { display: none }\n"
	"dialog { display: none; position: absolute; left: 50%;"
	" transform: translateX(-50%); margin: 0; border: solid; padding: 1em;"
	" background-color: white; color: black }\n"
	"dialog[open] { display: block }\n"
	"dialog:modal { position: fixed; top: 50%;"
	" transform: translate(-50%, -50%); max-width: calc(100% - 6px - 2em);"
	" max-height: calc(100% - 6px - 2em); overflow: auto }\n"
	"dialog:modal::backdrop { background-color: rgba(0, 0, 0, 0.1) }\n"
	"[popover] { position: fixed; left: 50%; top: 50%;"
	" transform: translate(-50%, -50%); margin: 0; border: solid;"
	" padding: 0.25em; background-color: white; color: black;"
	" overflow: auto }\n"
	"[popover]:not(:popover-open):not(dialog[open]) { display: none }\n";

static css_error ua_resolve(void *pw, const char *base, lwc_string *rel,
		lwc_string **abs)
{
	(void) pw;
	(void) base;
	*abs = lwc_string_ref(rel);
	return CSS_OK;
}

css_stylesheet *html_state_sheet(void)
{
	static css_stylesheet *sheet;
	static bool tried;
	css_stylesheet_params params;
	css_error error;
	if (tried)
		return sheet;
	tried = true;
	memset(&params, 0, sizeof params);
	params.params_version = CSS_STYLESHEET_PARAMS_VERSION_1;
	params.level = CSS_LEVEL_DEFAULT;
	params.charset = "UTF-8";
	params.url = "resource:state.css";
	params.resolve = ua_resolve;
	if (css_stylesheet_create(&params, &sheet) != CSS_OK) {
		sheet = NULL;
		return NULL;
	}
	error = css_stylesheet_append_data(sheet, (const uint8_t *) ua_rules,
			sizeof ua_rules - 1);
	if ((error != CSS_OK && error != CSS_NEEDDATA) ||
			css_stylesheet_data_done(sheet) != CSS_OK) {
		NSLOG(netsurf, WARNING, "the state rules were not read");
		css_stylesheet_destroy(sheet);
		sheet = NULL;
	}
	return sheet;
}

/* ---- focus ------------------------------------------------------------------------ */

/* The element's tabindex, if it has one. */
static bool tabindex_of(dom_node *n, int *v)
{
	char buf[16];
	char *end;
	long l;
	if (!attr(n, "tabindex", buf, sizeof buf) || buf[0] == 0)
		return false;
	l = strtol(buf, &end, 10);
	if (end == buf)
		return false;
	*v = (int) l;
	return true;
}

/* Whether a summary is its details' first summary (the one that opens it). */
static dom_node *details_of_summary(dom_node *n)
{
	dom_node *p = NULL, *ch = NULL;
	dom_node *found = NULL;
	if (tag_of(n) != DOM_HTML_ELEMENT_TYPE_SUMMARY)
		return NULL;
	if (dom_node_get_parent_node(n, &p) != DOM_NO_ERR || p == NULL)
		return NULL;
	dom_node_unref(p);
	if (!is_element(p) || tag_of(p) != DOM_HTML_ELEMENT_TYPE_DETAILS)
		return NULL;
	if (dom_node_get_first_child(p, &ch) != DOM_NO_ERR)
		return NULL;
	while (ch != NULL) {
		dom_node *next = NULL;
		if (is_element(ch) && tag_of(ch) ==
				DOM_HTML_ELEMENT_TYPE_SUMMARY) {
			found = ch;
			dom_node_unref(ch);
			break;
		}
		dom_node_get_next_sibling(ch, &next);
		dom_node_unref(ch);
		ch = next;
	}
	return found == n ? p : NULL;
}

/* Whether an element can have focus; *tab whether Tab goes to it. */
static bool focusable(dom_node *n, bool *tab)
{
	int ti;
	bool has_ti = tabindex_of(n, &ti);
	dom_html_element_type tag = tag_of(n);
	bool can = false;
	char t[24];
	switch (tag) {
	case DOM_HTML_ELEMENT_TYPE_A:
	case DOM_HTML_ELEMENT_TYPE_AREA:
		can = has_attr(n, "href");
		break;
	case DOM_HTML_ELEMENT_TYPE_INPUT:
		input_type(n, t, sizeof t);
		can = strcmp(t, "hidden") != 0 && !has_attr(n, "disabled");
		break;
	case DOM_HTML_ELEMENT_TYPE_BUTTON:
	case DOM_HTML_ELEMENT_TYPE_SELECT:
	case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
		can = !has_attr(n, "disabled");
		break;
	case DOM_HTML_ELEMENT_TYPE_SUMMARY:
		can = details_of_summary(n) != NULL;
		break;
	case DOM_HTML_ELEMENT_TYPE_IFRAME:
		can = true;
		break;
	default:
		break;
	}
	if (has_ti)
		can = true;
	*tab = can && (!has_ti || ti >= 0);
	return can;
}

/* The element with focus, if it is in the document no longer: none has. */
static void focus_check(struct doc *d)
{
	if (d->focus != NULL && !shadow_in_document(d->focus)) {
		dom_node_unref(d->focus);
		d->focus = NULL;
		in_state--;
		chain_free(&d->within);
	}
}

/* The text field's box with its own text widget, or NULL. */
static struct box *field_box(dom_node *n)
{
	struct box *b = box_for_node(n);
	if (b == NULL || b->gadget == NULL || b->gadget->data.text.ta == NULL)
		return NULL;
	switch (b->gadget->type) {
	case GADGET_TEXTBOX:
	case GADGET_PASSWORD:
	case GADGET_TEXTAREA:
		return b;
	default:
		return NULL;
	}
}

static void set_focus(struct doc *d, dom_node *n, bool visible, bool events)
{
	html_content *c = d->c;
	dom_node *was = d->focus;
	bool was_visible = d->visible;
	if (was == n && visible == was_visible)
		return;
	if (was != n) {
		d->focus = n != NULL ? dom_node_ref(n) : NULL;
		if (n != NULL)
			in_state++;
		chain_move(d, &d->within, n, CSS_STATE_FOCUS_WITHIN);
	}
	d->visible = n != NULL && visible;
	if (was != n) {
		if (was != NULL)
			changed(d, was, CSS_STATE_FOCUS |
					(was_visible ? CSS_STATE_FOCUS_VISIBLE : 0));
		if (n != NULL)
			changed(d, n, CSS_STATE_FOCUS |
					(d->visible ? CSS_STATE_FOCUS_VISIBLE : 0));
	} else {
		changed(d, n, CSS_STATE_FOCUS_VISIBLE);
	}
	/* (the caret: a text field given focus here takes it, one that loses
	 * it lets it go) */
	if (was != n) {
		struct box *fb = n != NULL ? field_box(n) : NULL;
		moving = true;
		if (fb != NULL) {
			if (!(c->focus_type == HTML_FOCUS_TEXTAREA &&
					c->focus_owner.textarea == fb))
				textarea_set_caret(fb->gadget->data.text.ta, 0);
		} else if (c->focus_type == HTML_FOCUS_TEXTAREA) {
			union html_focus_owner self;
			self.self = true;
			html_set_focus(c, HTML_FOCUS_SELF, self, true, 0, 0, 0,
					NULL);
		}
		moving = false;
		if (events)
			html_input_focus_moved(c, was, n);
	}
	if (was != NULL && was != n) {
		dom_node_unref(was);
		in_state--;
	}
}

static bool inert(struct doc *d, dom_node *n);

void html_state_focus(html_content *c, dom_node *n, bool visible)
{
	struct doc *d = doc_of(c, n != NULL);
	bool tab;
	if (d == NULL)
		return;
	if (n != NULL && (!focusable(n, &tab) || inert(d, n)))
		return;
	set_focus(d, n, visible, true);
}

void html_state_field_focus(html_content *c, dom_node *to)
{
	struct doc *d;
	if (moving)
		return;
	d = doc_of(c, to != NULL);
	if (d == NULL)
		return;
	if (to != NULL) {
		set_focus(d, to, true, true);
		return;
	}
	/* (the caret went: focus goes too, unless it was given elsewhere
	 * already, by the click that took the caret away) */
	if (d->focus != NULL && is_text_field(d->focus))
		set_focus(d, NULL, false, true);
}

dom_node *html_state_focused(html_content *c)
{
	struct doc *d = doc_of(c, false);
	if (d == NULL)
		return NULL;
	focus_check(d);
	return d->focus;
}

/* ---- the pointer ------------------------------------------------------------------- */

static bool contains(dom_node *outer, dom_node *n)
{
	for (; n != NULL; n = flat_parent(n))
		if (n == outer)
			return true;
	return false;
}

/* The innermost modal dialog open, or NULL. */
static dom_node *modal_of(struct doc *d)
{
	for (unsigned i = d != NULL ? d->nflagged : 0; i > 0; i--)
		if (d->flags[i - 1] & HTML_STATE_MODAL)
			return d->flagged[i - 1];
	return NULL;
}

/* Whether an element is inert: outside the modal dialog open, or in an
 * element with the inert attribute. */
static bool inert(struct doc *d, dom_node *n)
{
	dom_node *m = modal_of(d);
	if (m != NULL && !contains(m, n))
		return true;
	for (; n != NULL; n = flat_parent(n))
		if (has_attr(n, "inert"))
			return true;
	return false;
}

static void set_flag(struct doc *d, dom_node *n, unsigned which, bool on,
		uint32_t state)
{
	unsigned i;
	for (i = 0; i < d->nflagged; i++)
		if (d->flagged[i] == n)
			break;
	if (i == d->nflagged) {
		if (!on || d->nflagged == sizeof d->flagged / sizeof d->flagged[0])
			return;
		d->flagged[d->nflagged] = dom_node_ref(n);
		d->flags[d->nflagged] = 0;
		d->nflagged++;
	}
	if (((d->flags[i] & which) != 0) == on)
		return;
	if (on)
		d->flags[i] |= which;
	else
		d->flags[i] &= ~which;
	/* (the top layer changed: html_layer.c) */
	if (which & (HTML_STATE_MODAL | HTML_STATE_POPOVER))
		html_layer_changed(d->c);
	if (d->flags[i] == 0) {
		dom_node_unref(d->flagged[i]);
		memmove(&d->flagged[i], &d->flagged[i + 1],
				(d->nflagged - i - 1) * sizeof d->flagged[0]);
		memmove(&d->flags[i], &d->flags[i + 1],
				(d->nflagged - i - 1) * sizeof d->flags[0]);
		d->nflagged--;
	}
	changed(d, n, state);
}

static void fire(dom_node *n, const char *type, bool cancelable)
{
	dom_string *t = NULL;
	if (dom_string_create((const uint8_t *) type, strlen(type), &t) ==
			DOM_NO_ERR) {
		fire_generic_dom_event(t, n, false, cancelable);
		dom_string_unref(t);
	}
}

/* Closes the open auto popovers that do not hold at, but keep. */
static void close_popovers(struct doc *d, dom_node *at, dom_node *keep)
{
	dom_node *close[32];
	unsigned n = 0;
	char v[16];
	for (unsigned i = 0; i < d->nflagged; i++) {
		dom_node *o = d->flagged[i];
		if (!(d->flags[i] & HTML_STATE_POPOVER) || o == keep ||
				(at != NULL && contains(o, at)) ||
				(attr(o, "popover", v, sizeof v) &&
				strcasecmp(v, "manual") == 0))
			continue;
		close[n++] = dom_node_ref(o);
	}
	for (unsigned i = 0; i < n; i++) {
		set_flag(d, close[i], HTML_STATE_POPOVER, false,
				CSS_STATE_POPOVER);
		fire(close[i], "toggle", false);
		dom_node_unref(close[i]);
	}
}

void html_state_set_popover(html_content *c, dom_node *n, bool on)
{
	struct doc *d = doc_of(c, on);
	char v[16];
	if (d == NULL || n == NULL || on == html_state_flag(n, HTML_STATE_POPOVER))
		return;
	/* (an auto popover opening closes the others that do not hold it) */
	if (on && (!attr(n, "popover", v, sizeof v) || strcasecmp(v, "manual") != 0))
		close_popovers(d, n, NULL);
	set_flag(d, n, HTML_STATE_POPOVER, on, CSS_STATE_POPOVER);
	fire(n, "toggle", false);
}

void html_state_set_modal(html_content *c, dom_node *n, bool on)
{
	struct doc *d = doc_of(c, on);
	if (d != NULL && n != NULL)
		set_flag(d, n, HTML_STATE_MODAL, on, CSS_STATE_MODAL);
}

void html_state_set_indeterminate(html_content *c, dom_node *n, bool on)
{
	struct doc *d = doc_of(c, on);
	if (d != NULL && n != NULL)
		set_flag(d, n, HTML_STATE_INDETERMINATE, on,
				CSS_STATE_INDETERMINATE);
}

/* The button or input that names a popover (popovertarget) at or above an
 * element, and the popover; false if none. */
static bool invoker_of(html_content *c, dom_node *at, dom_node **button,
		dom_node **target)
{
	char id[128];
	for (dom_node *n = at; n != NULL; n = flat_parent(n)) {
		dom_html_element_type tag = tag_of(n);
		if (tag != DOM_HTML_ELEMENT_TYPE_BUTTON &&
				tag != DOM_HTML_ELEMENT_TYPE_INPUT)
			continue;
		if (!attr(n, "popovertarget", id, sizeof id) || id[0] == 0 ||
				has_attr(n, "disabled"))
			return false;
		dom_string *s = NULL;
		dom_element *e = NULL;
		if (c->document == NULL || dom_string_create((const uint8_t *) id,
				strlen(id), &s) != DOM_NO_ERR)
			return false;
		if (dom_document_get_element_by_id((dom_document *) c->document,
				s, &e) != DOM_NO_ERR)
			e = NULL;
		dom_string_unref(s);
		if (e == NULL)
			return false;
		dom_node_unref(e); /* (held by the tree) */
		if (!has_attr((dom_node *) e, "popover"))
			return false;
		*button = n;
		*target = (dom_node *) e;
		return true;
	}
	return false;
}

/* The select button went down at an element: auto popovers it is not in,
 * nor their buttons, close. */
static void light_dismiss(struct doc *d, dom_node *at)
{
	dom_node *button = NULL, *target = NULL;
	bool invoker = invoker_of(d->c, at, &button, &target);
	close_popovers(d, at, invoker ? target : NULL);
}

void html_state_pointer(html_content *c, dom_node *at, bool press,
		bool release)
{
	struct doc *d;
	if (synthetic)
		return;
	d = doc_of(c, at != NULL);
	if (d == NULL)
		return;
	chain_move(d, &d->hover, at, CSS_STATE_HOVER);
	if (press && at != NULL) {
		bool tab;
		dom_node *f;
		if (d->nflagged > 0)
			light_dismiss(d, at);
		chain_move(d, &d->active, at, CSS_STATE_ACTIVE);
		/* (focus: the nearest element that can have it, a text field
		 * left to NetSurf, which gives it the caret; else none) */
		for (f = at; f != NULL && !focusable(f, &tab); f = flat_parent(f))
			;
		if (f == NULL || !is_text_field(f))
			set_focus(d, f, false, true);
	}
	if (release || at == NULL)
		chain_move(d, &d->active, NULL, CSS_STATE_ACTIVE);
}

void html_state_clicked(html_content *c, dom_node *at)
{
	dom_node *button = NULL, *target = NULL;
	for (dom_node *n = at; n != NULL; n = flat_parent(n)) {
		dom_node *det = details_of_summary(n);
		dom_html_element_type tag = tag_of(n);
		if (det != NULL) {
			dom_string *open = NULL;
			bool is_open = has_attr(det, "open");
			if (dom_string_create_interned((const uint8_t *) "open", 4,
					&open) != DOM_NO_ERR)
				return;
			dom_node_ref(det);
			if (is_open) {
				dom_element_remove_attribute(det, open);
			} else {
				dom_string *empty = NULL;
				if (dom_string_create((const uint8_t *) "", 0,
						&empty) == DOM_NO_ERR) {
					dom_element_set_attribute(det, open, empty);
					dom_string_unref(empty);
				}
			}
			dom_string_unref(open);
			fire(det, "toggle", false);
			dom_node_unref(det);
			return;
		}
		/* (what is interactive inside a summary is not the summary) */
		if (tag == DOM_HTML_ELEMENT_TYPE_A || tag == DOM_HTML_ELEMENT_TYPE_BUTTON ||
				tag == DOM_HTML_ELEMENT_TYPE_INPUT ||
				tag == DOM_HTML_ELEMENT_TYPE_SELECT ||
				tag == DOM_HTML_ELEMENT_TYPE_TEXTAREA)
			break;
	}
	if (invoker_of(c, at, &button, &target)) {
		char action[16];
		bool open = html_state_flag(target, HTML_STATE_POPOVER);
		if (!attr(button, "popovertargetaction", action, sizeof action))
			action[0] = 0;
		dom_node_ref(target);
		if (strcasecmp(action, "show") == 0)
			html_state_set_popover(c, target, true);
		else if (strcasecmp(action, "hide") == 0)
			html_state_set_popover(c, target, false);
		else
			html_state_set_popover(c, target, !open);
		dom_node_unref(target);
	}
}

void html_state_target(html_content *c, dom_node *n)
{
	struct doc *d = doc_of(c, n != NULL);
	dom_node *was;
	if (d == NULL || d->target == n)
		return;
	was = d->target;
	d->target = n != NULL ? dom_node_ref(n) : NULL;
	if (was != NULL) {
		changed(d, was, CSS_STATE_TARGET);
		dom_node_unref(was);
	}
	if (n != NULL)
		changed(d, n, CSS_STATE_TARGET);
}

void html_state_changed(html_content *c, dom_node *n, uint32_t states)
{
	struct doc *d = doc_of(c, true);
	if (d != NULL)
		changed(d, n, states);
}

/* ---- the keyboard -------------------------------------------------------------------- */

/* The next (or previous) element Tab goes to after from (NULL: from the
 * start or the end), in document order, of those that are shown. Elements
 * with a positive tabindex come first, in its order. Not a reference. */
static dom_node *tab_next(html_content *c, dom_node *from, bool back)
{
	dom_element *root = NULL;
	dom_node *n, *best = NULL;
	int from_ti = 0, best_ti = 0;
	bool passed = from == NULL;
	bool tab;
	/* (while a modal dialog is open, only what is in it) */
	dom_node *scope = modal_of(doc_of(c, false));
	if (scope != NULL) {
		root = (dom_element *) dom_node_ref(scope);
		if (from != NULL && !contains(scope, from))
			from = NULL, passed = true;
	} else if (c->document == NULL || dom_document_get_document_element(
			(dom_document *) c->document, &root) != DOM_NO_ERR ||
			root == NULL)
		return NULL;
	if (from != NULL && (!tabindex_of(from, &from_ti) || from_ti < 0))
		from_ti = 0;
	/* (Each element in document order: the one after from of the same
	 * tabindex, else the first of the next tabindex; positives before 0.
	 * Going back, the reverse.) */
	n = dom_node_ref((dom_node *) root);
	dom_node_unref(root);
	while (n != NULL) {
		dom_node *next = NULL;
		if (is_element(n)) {
			int ti = 0;
			bool skip = has_attr(n, "inert");
			if (skip) {
				/* (inert: nor what is in it) */
			} else if (n == from) {
				passed = true;
			} else if (focusable(n, &tab) && tab &&
					box_for_node(n) != NULL) {
				if (!tabindex_of(n, &ti) || ti < 0)
					ti = 0;
				/* order: (tabindex as Tab visits it, document
				 * order) */
				int key = ti == 0 ? 1 << 30 : ti;
				int fkey = from_ti == 0 ? 1 << 30 : from_ti;
				bool after = from == NULL ? true :
						(key > fkey || (key == fkey && passed));
				bool before = from == NULL ? true :
						(key < fkey || (key == fkey && !passed));
				if (!back && after) {
					int bkey = best_ti == 0 ? 1 << 30 : best_ti;
					if (best == NULL || key < bkey)
						best = n, best_ti = ti;
				} else if (back && before) {
					int bkey = best_ti == 0 ? 1 << 30 : best_ti;
					if (best == NULL || key >= bkey)
						best = n, best_ti = ti;
				}
			}
			if (!skip && dom_node_get_first_child(n, &next) ==
					DOM_NO_ERR && next != NULL) {
				dom_node_unref(n);
				n = next;
				continue;
			}
		}
		while (n != NULL) {
			next = NULL;
			if (n == scope) {
				dom_node_unref(n);
				n = NULL;
				break;
			}
			if (dom_node_get_next_sibling(n, &next) == DOM_NO_ERR &&
					next != NULL) {
				dom_node_unref(n);
				n = next;
				break;
			}
			next = NULL;
			dom_node_get_parent_node(n, &next);
			dom_node_unref(n);
			n = next;
			if (n != NULL && !is_element(n)) {
				dom_node_unref(n);
				n = NULL;
			}
		}
	}
	return best;
}

/* Scrolls the window so that an element's box is in view, if it is not. */
static void scroll_to(html_content *c, dom_node *n)
{
	struct box *b = box_for_node(n);
	struct browser_window *bw = c->bw;
	int x, y, sx = 0, sy = 0, w = 0, h = 0;
	float scale;
	if (b == NULL || bw == NULL || bw->window == NULL)
		return;
	box_coords(b, &x, &y);
	scale = bw->scale > 0 ? bw->scale : 1;
	guit->window->get_scroll(bw->window, &sx, &sy);
	if (browser_window_get_dimensions(bw, &w, &h) != NSERROR_OK)
		return;
	sx /= scale;
	sy /= scale;
	w /= scale;
	h /= scale;
	int bh = b->padding[TOP] + b->height + b->padding[BOTTOM];
	if (y >= sy && y + bh <= sy + h)
		return;
	int ny = y + bh > sy + h ? y + bh - h + 8 : y - 8;
	if (ny < 0)
		ny = 0;
	struct rect r = { (int) (sx * scale), (int) (ny * scale),
		(int) (sx * scale), (int) (ny * scale) };
	guit->window->set_scroll(bw->window, &r);
}

/* A click on an element, as the keyboard makes it: what the pointer's
 * click would have done there. */
static void activate(html_content *c, dom_node *n)
{
	struct box *b = box_for_node(n);
	int x, y;
	if (b == NULL || c->bw == NULL)
		return;
	box_coords(b, &x, &y);
	x += (b->padding[LEFT] + b->width + b->padding[RIGHT]) / 2;
	y += (b->padding[TOP] + b->height + b->padding[BOTTOM]) / 2;
	synthetic = true;
	dom_node_ref(n);
	html_mouse_action(&c->base, c->bw, BROWSER_MOUSE_PRESS_1, x, y);
	html_mouse_action(&c->base, c->bw, BROWSER_MOUSE_CLICK_1, x, y);
	dom_node_unref(n);
	synthetic = false;
}

bool html_state_key(html_content *c, uint32_t key, bool shift)
{
	struct doc *d = doc_of(c, false);
	dom_node *f;
	if (key == NS_KEY_TAB || key == NS_KEY_SHIFT_TAB) {
		bool back = shift || key == NS_KEY_SHIFT_TAB;
		dom_node *from, *to;
		if (d == NULL)
			d = doc_of(c, true);
		if (d == NULL)
			return false;
		focus_check(d);
		from = d->focus;
		to = tab_next(c, from, back);
		/* (past the last, the first again) */
		if (to == NULL && from != NULL)
			to = tab_next(c, NULL, back);
		if (to == NULL)
			return false;
		dom_node_ref(to);
		set_focus(d, to, true, true);
		scroll_to(c, to);
		dom_node_unref(to);
		return true;
	}
	if (d == NULL)
		return false;
	if (key == NS_KEY_ESCAPE) {
		/* (the innermost modal dialog, else the open popovers) */
		for (unsigned i = d->nflagged; i > 0; i--) {
			dom_node *o = d->flagged[i - 1];
			if (d->flags[i - 1] & HTML_STATE_MODAL) {
				dom_node_ref(o);
				fire(o, "cancel", true);
				html_state_dialog_close(c, o);
				dom_node_unref(o);
				return true;
			}
		}
		for (unsigned i = d->nflagged; i > 0; i--) {
			dom_node *o = d->flagged[i - 1];
			if (d->flags[i - 1] & HTML_STATE_POPOVER) {
				dom_node_ref(o);
				html_state_set_popover(c, o, false);
				dom_node_unref(o);
				return true;
			}
		}
		return false;
	}
	focus_check(d);
	f = d->focus;
	if (f == NULL || c->focus_type == HTML_FOCUS_TEXTAREA)
		return false;
	if (key == NS_KEY_NL || key == NS_KEY_CR || (key == ' ' &&
			tag_of(f) != DOM_HTML_ELEMENT_TYPE_A)) {
		activate(c, f);
		return true;
	}
	return false;
}

void html_state_dialog_close(html_content *c, dom_node *n)
{
	dom_string *open = NULL;
	if (!has_attr(n, "open"))
		return;
	html_state_set_modal(c, n, false);
	if (dom_string_create_interned((const uint8_t *) "open", 4, &open) ==
			DOM_NO_ERR) {
		dom_element_remove_attribute(n, open);
		dom_string_unref(open);
	}
	fire(n, "close", false);
}

bool html_state_matches(dom_node *n, const char *name)
{
	lwc_string *l = NULL;
	bool match = false;
	if (n == NULL || !is_element(n))
		return false;
	if (strcmp(name, "hover") == 0)
		return html_state_is_hover(n);
	if (strcmp(name, "active") == 0)
		return html_state_is_active(n);
	if (strcmp(name, "focus") == 0)
		return html_state_is_focus(n);
	if (strcmp(name, "target") == 0)
		return html_state_is_target(n);
	if (strcmp(name, "checked") == 0)
		return html_state_is_checked(n);
	if (strcmp(name, "enabled") == 0)
		return html_state_is_enabled(n);
	if (strcmp(name, "disabled") == 0)
		return html_state_is_disabled(n);
	if (lwc_intern_string(name, strlen(name), &l) != lwc_error_ok)
		return false;
	html_state_node_has(NULL, n, l, &match);
	lwc_string_unref(l);
	return match;
}

bool html_state_synthetic(void)
{
	return synthetic;
}

void html_state_destroy(html_content *c)
{
	for (struct doc **p = &docs; *p != NULL; p = &(*p)->next) {
		struct doc *d = *p;
		if (d->c != c)
			continue;
		*p = d->next;
		chain_free(&d->hover);
		chain_free(&d->active);
		chain_free(&d->within);
		if (d->focus != NULL) {
			dom_node_unref(d->focus);
			in_state--;
		}
		if (d->target != NULL)
			dom_node_unref(d->target);
		for (unsigned i = 0; i < d->nflagged; i++)
			dom_node_unref(d->flagged[i]);
		index_clear(&d->idx[0]);
		index_clear(&d->idx[1]);
		free(d);
		return;
	}
}
