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
 * Shadow trees (OSSys): see shadow.h.
 */

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dom/dom.h>
#include <libcss/libcss.h>

#include "utils/errors.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "css/css.h"
#include "css/internal.h"
#include "css/utils.h"
#include "desktop/system_colour.h"
#include "html/html.h"
#include "html/private.h"
#include "html/shadow.h"
#include "netsurf/content.h"

bool shadow_trees_exist = false;
unsigned shadow_build = 1;
dom_node *shadow_current_host = NULL;

static dom_string *key_root, *key_host, *key_defined, *key_adopted, *attr_slot, *attr_name, *attr_type, *attr_is;

static bool keys(void)
{
	if (key_root != NULL) return true;
	if (dom_string_create_interned((const uint8_t *)"ossys-shadow-root", 17, &key_root) != DOM_NO_ERR ||
	    dom_string_create_interned((const uint8_t *)"ossys-shadow-host", 17, &key_host) != DOM_NO_ERR ||
	    dom_string_create_interned((const uint8_t *)"slot", 4, &attr_slot) != DOM_NO_ERR ||
	    dom_string_create_interned((const uint8_t *)"name", 4, &attr_name) != DOM_NO_ERR ||
	    dom_string_create_interned((const uint8_t *)"type", 4, &attr_type) != DOM_NO_ERR ||
	    dom_string_create_interned((const uint8_t *)"is", 2, &attr_is) != DOM_NO_ERR ||
	    dom_string_create_interned((const uint8_t *)"ossys-defined", 13, &key_defined) != DOM_NO_ERR ||
	    dom_string_create_interned((const uint8_t *)"ossys-adopted", 13, &key_adopted) != DOM_NO_ERR) {
		key_root = NULL;
		return false;
	}
	return true;
}

void shadow_attach(dom_node *host, dom_node *root)
{
	void *old = NULL;
	if (!keys()) return;
	/* (The host keeps its shadow root alive; the root names its host.) */
	dom_node_set_user_data(host, key_root, dom_node_ref(root), NULL, &old);
	dom_node_set_user_data(root, key_host, host, NULL, &old);
	shadow_trees_exist = true;
}

dom_node *shadow_root_of(dom_node *host)
{
	void *d = NULL;
	if (!shadow_trees_exist || host == NULL || !keys()) return NULL;
	if (dom_node_get_user_data(host, key_root, &d) != DOM_NO_ERR) return NULL;
	return d;
}

dom_node *shadow_host_of(dom_node *root)
{
	void *d = NULL;
	if (!shadow_trees_exist || root == NULL || !keys()) return NULL;
	if (dom_node_get_user_data(root, key_host, &d) != DOM_NO_ERR) return NULL;
	return d;
}

static void text_gone(dom_node_operation op, dom_string *key, void *data, dom_node *src, dom_node *dst)
{
	(void)key; (void)src; (void)dst;
	if (op == DOM_NODE_DELETED) free(data);
}

void shadow_set_adopted(dom_node *root, const char *text, size_t len)
{
	void *old = NULL;
	char *t = malloc(len + 1);
	if (t == NULL || !keys()) { free(t); return; }
	memcpy(t, text, len);
	t[len] = 0;
	dom_node_set_user_data(root, key_adopted, t, text_gone, &old);
	free(old);
}

void shadow_mark_defined(dom_node *n)
{
	void *old = NULL;
	if (keys()) dom_node_set_user_data(n, key_defined, (void *)1, NULL, &old);
}

bool shadow_undefined_seen;

bool shadow_is_defined(dom_node *n)
{
	dom_string *name = NULL;
	bool has = false;
	void *d = NULL;
	if (!keys() || dom_node_get_node_name(n, &name) != DOM_NO_ERR || name == NULL) return true;
	bool maybe = memchr(dom_string_data(name), '-', dom_string_byte_length(name)) != NULL;
	dom_string_unref(name);
	if (!maybe && (dom_element_has_attribute(n, attr_is, &has) != DOM_NO_ERR || !has)) return true;
	if (dom_node_get_user_data(n, key_defined, &d) == DOM_NO_ERR && d != NULL) return true;
	shadow_undefined_seen = true;
	return false;
}

/* ---- libdom's tree ------------------------------------------------------------------ */

static dom_node *dom_parent(dom_node *n)
{
	dom_node *p = NULL;
	if (dom_node_get_parent_node(n, &p) != DOM_NO_ERR) return NULL;
	return p;
}

static dom_node *dom_first(dom_node *n)
{
	dom_node *c = NULL;
	if (dom_node_get_first_child(n, &c) != DOM_NO_ERR) return NULL;
	return c;
}

static dom_node *dom_next(dom_node *n)
{
	dom_node *s = NULL;
	if (dom_node_get_next_sibling(n, &s) != DOM_NO_ERR) return NULL;
	return s;
}

static bool element_named(dom_node *n, const char *name, size_t len)
{
	dom_node_type t;
	dom_string *s = NULL;
	if (dom_node_get_node_type(n, &t) != DOM_NO_ERR || t != DOM_ELEMENT_NODE) return false;
	if (dom_node_get_node_name(n, &s) != DOM_NO_ERR || s == NULL) return false;
	bool yes = dom_string_byte_length(s) == len && strncasecmp(dom_string_data(s), name, len) == 0;
	dom_string_unref(s);
	return yes;
}

/* The top of n's tree (a new reference). */
static dom_node *top_of(dom_node *n)
{
	dom_node *t = dom_node_ref(n), *p;
	while ((p = dom_parent(t)) != NULL) {
		dom_node_unref(t);
		t = p;
	}
	return t;
}

bool shadow_in_tree(dom_node *n)
{
	if (!shadow_trees_exist) return false;
	dom_node *t = top_of(n);
	bool r = shadow_host_of(t) != NULL;
	dom_node_unref(t);
	return r;
}

bool shadow_in_document(dom_node *n)
{
	dom_node *t = top_of(n);
	for (int i = 0; i < 64; i++) {
		dom_node *h = shadow_host_of(t);
		if (h == NULL) break;
		dom_node_unref(t);
		t = top_of(h);
	}
	dom_node_type type;
	bool r = dom_node_get_node_type(t, &type) == DOM_NO_ERR && type == DOM_DOCUMENT_NODE;
	dom_node_unref(t);
	return r;
}

/* The node after n in tree order within top's subtree (a new reference), or NULL. */
static dom_node *preorder_next(dom_node *n, dom_node *top)
{
	dom_node *c = dom_first(n);
	if (c != NULL) return c;
	dom_node *at = dom_node_ref(n);
	while (at != top) {
		dom_node *s = dom_next(at);
		if (s != NULL) {
			dom_node_unref(at);
			return s;
		}
		dom_node *p = dom_parent(at);
		dom_node_unref(at);
		if (p == NULL) return NULL;
		at = p;
	}
	dom_node_unref(at);
	return NULL;
}

/* ---- slots ---------------------------------------------------------------------------- */

static bool same_name(dom_string *a, dom_string *b)
{
	size_t la = a != NULL ? dom_string_byte_length(a) : 0, lb = b != NULL ? dom_string_byte_length(b) : 0;
	return la == lb && (la == 0 || memcmp(dom_string_data(a), dom_string_data(b), la) == 0);
}

/* The slot (in root's tree) a slot name goes to: the first of that name. A new reference or NULL. */
static dom_node *find_slot(dom_node *root, dom_string *want)
{
	for (dom_node *n = preorder_next(root, root); n != NULL;) {
		if (element_named(n, "slot", 4)) {
			dom_string *name = NULL;
			dom_element_get_attribute(n, attr_name, &name);
			bool yes = same_name(name, want);
			if (name != NULL) dom_string_unref(name);
			if (yes) return n;
		}
		dom_node *next = preorder_next(n, root);
		dom_node_unref(n);
		n = next;
	}
	return NULL;
}

/* The slot a host's child is assigned to (a new reference), or NULL. */
static dom_node *slot_for(dom_node *c, dom_node *root)
{
	dom_node_type t;
	dom_string *want = NULL;
	if (dom_node_get_node_type(c, &t) != DOM_NO_ERR) return NULL;
	if (t == DOM_ELEMENT_NODE) dom_element_get_attribute(c, attr_slot, &want);
	else if (t != DOM_TEXT_NODE) return NULL;
	dom_node *s = find_slot(root, want);
	if (want != NULL) dom_string_unref(want);
	return s;
}

/* The host of the shadow tree a node is in, or NULL. */
static dom_node *host_above(dom_node *n)
{
	dom_node *t = top_of(n);
	dom_node *h = shadow_host_of(t);
	dom_node_unref(t);
	return h;
}

/* ---- the flat tree -------------------------------------------------------------------- */

dom_node *shadow_flat_parent(dom_node *n)
{
	dom_node *p = dom_parent(n);
	if (!shadow_trees_exist || p == NULL) return p;
	dom_node *h = shadow_host_of(p);
	if (h != NULL) {
		dom_node_unref(p);
		return dom_node_ref(h);
	}
	dom_node *r = shadow_root_of(p);
	if (r != NULL) {
		dom_node_unref(p);
		return slot_for(n, r);
	}
	return p;
}

dom_node *shadow_flat_first_child(dom_node *n)
{
	if (!shadow_trees_exist) return dom_first(n);
	dom_node *r = shadow_root_of(n);
	if (r != NULL) return dom_first(r);
	if (element_named(n, "slot", 4)) {
		dom_node *h = host_above(n), *hr = shadow_root_of(h);
		if (h != NULL && hr != NULL) {
			for (dom_node *c = dom_first(h); c != NULL;) {
				dom_node *s = slot_for(c, hr);
				if (s != NULL) dom_node_unref(s);
				if (s == n) return c;
				dom_node *next = dom_next(c);
				dom_node_unref(c);
				c = next;
			}
		}
	}
	return dom_first(n);
}

dom_node *shadow_flat_next_sibling(dom_node *n)
{
	if (!shadow_trees_exist) return dom_next(n);
	dom_node *p = dom_parent(n);
	dom_node *r = p != NULL ? shadow_root_of(p) : NULL;
	if (p != NULL) dom_node_unref(p);
	if (r == NULL) return dom_next(n);
	/* (A host's child: the next one assigned to the same slot.) */
	dom_node *s = slot_for(n, r);
	if (s == NULL) return NULL;
	dom_node *c = dom_next(n);
	while (c != NULL) {
		dom_node *s2 = slot_for(c, r);
		if (s2 != NULL) dom_node_unref(s2);
		if (s2 == s) break;
		dom_node *next = dom_next(c);
		dom_node_unref(c);
		c = next;
	}
	dom_node_unref(s);
	return c;
}

dom_node *shadow_style_parent(dom_node *n)
{
	dom_node *p = dom_parent(n);
	if (!shadow_trees_exist || p == NULL) return p;
	dom_node *h = shadow_host_of(p);
	if (h != NULL) {
		dom_node_unref(p);
		return dom_node_ref(h);
	}
	return p;
}

/* ---- style --------------------------------------------------------------------------- */

struct buf {
	char *s;
	size_t n, cap;
};

static void put(struct buf *b, const char *s, size_t n)
{
	if (b->n + n + 1 > b->cap) {
		size_t cap = (b->n + n + 1) * 2;
		char *t = realloc(b->s, cap);
		if (t == NULL) return;
		b->s = t;
		b->cap = cap;
	}
	memcpy(b->s + b->n, s, n);
	b->n += n;
	b->s[b->n] = 0;
}

/* The end of a string or comment starting at i (the index after it). */
static size_t skip_quoted(const char *t, size_t i, size_t len)
{
	if (t[i] == '/' && i + 1 < len && t[i + 1] == '*') {
		const char *e = NULL;
		for (size_t k = i + 2; k + 1 < len; k++) if (t[k] == '*' && t[k + 1] == '/') { e = t + k; break; }
		return e != NULL ? (size_t)(e - t) + 2 : len;
	}
	char q = t[i];
	for (size_t k = i + 1; k < len; k++) {
		if (t[k] == '\\') { k++; continue; }
		if (t[k] == q) return k + 1;
	}
	return len;
}

/* The index of the '{' or ';' ending a prelude from i (len if none). */
static size_t prelude_end(const char *t, size_t i, size_t len)
{
	int paren = 0;
	while (i < len) {
		char ch = t[i];
		if (ch == '"' || ch == '\'' || (ch == '/' && i + 1 < len && t[i + 1] == '*')) { i = skip_quoted(t, i, len); continue; }
		if (ch == '(' || ch == '[') paren++;
		else if ((ch == ')' || ch == ']') && paren > 0) paren--;
		else if (paren == 0 && (ch == '{' || ch == ';')) return i;
		i++;
	}
	return len;
}

/* The index after the block whose '{' is at i. */
static size_t block_end(const char *t, size_t i, size_t len)
{
	int depth = 0;
	while (i < len) {
		char ch = t[i];
		if (ch == '"' || ch == '\'' || (ch == '/' && i + 1 < len && t[i + 1] == '*')) { i = skip_quoted(t, i, len); continue; }
		if (ch == '{') depth++;
		else if (ch == '}' && --depth == 0) return i + 1;
		i++;
	}
	return len;
}

/* A selector list with :host, :host(X) and :host-context(X) made selectors libcss knows: the host is
 * the element with the made-up attribute ossys-host (css/select.c answers for it). */
static void rewrite_prelude(struct buf *b, const char *p, size_t n)
{
	size_t i = 0;
	while (i < n) {
		if (n - i >= 5 && strncasecmp(p + i, ":host", 5) == 0) {
			size_t k = i + 5;
			bool context = n - k >= 8 && strncasecmp(p + k, "-context", 8) == 0;
			if (context) k += 8;
			if (k < n && p[k] == '(') {
				int depth = 1;
				size_t a = k + 1, e = a;
				while (e < n && depth > 0) { if (p[e] == '(') depth++; else if (p[e] == ')') depth--; if (depth > 0) e++; }
				if (context) { put(b, p + a, e - a); put(b, " [ossys-host]", 13); }
				else { put(b, p + a, e - a); put(b, "[ossys-host]", 12); }
				i = e < n ? e + 1 : n;
			} else if (!context && (k >= n || !(p[k] == '-' || (p[k] >= 'a' && p[k] <= 'z') || (p[k] >= 'A' && p[k] <= 'Z')))) {
				put(b, "[ossys-host]", 12);
				i = k;
			} else {
				put(b, p + i, 1);
				i++;
			}
			continue;
		}
		put(b, p + i, 1);
		i++;
	}
}

/* A shadow tree's style text made ready for libcss: :host rewritten; with host_only, only the rules
 * (in @media and the like too) whose selectors mention :host. */
static void prepare(struct buf *out, const char *t, size_t len, bool host_only)
{
	size_t i = 0;
	while (i < len) {
		size_t start = i, j = prelude_end(t, i, len);
		if (j >= len) break;
		while (start < j && (t[start] == ' ' || t[start] == '\n' || t[start] == '\t' || t[start] == '\r')) start++;
		if (t[j] == ';') {
			if (!host_only) put(out, t + start, j + 1 - start);
			i = j + 1;
			continue;
		}
		size_t end = block_end(t, j, len);
		const char *pre = t + start;
		size_t pn = j - start;
		if (pn > 0 && pre[0] == '@') {
			bool group = (pn >= 6 && strncasecmp(pre, "@media", 6) == 0) || (pn >= 9 && strncasecmp(pre, "@supports", 9) == 0) ||
				     (pn >= 6 && strncasecmp(pre, "@layer", 6) == 0) || (pn >= 10 && strncasecmp(pre, "@container", 10) == 0);
			if (group) {
				put(out, pre, pn);
				put(out, "{", 1);
				prepare(out, t + j + 1, (end > j + 1 ? end - 1 : j + 1) - (j + 1), host_only);
				put(out, "}\n", 2);
			} else if (!host_only) {
				put(out, pre, end - start);
				put(out, "\n", 1);
			}
		} else {
			bool has = false;
			for (size_t k = 0; k + 5 <= pn && !has; k++) has = strncasecmp(pre + k, ":host", 5) == 0;
			if (!host_only || has) {
				rewrite_prelude(out, pre, pn);
				put(out, t + j, end - j);
				put(out, "\n", 1);
			}
		}
		i = end;
	}
}

/* The text of a shadow tree's style elements, in order (empty if none). */
static void style_text(dom_node *root, struct buf *b)
{
	for (dom_node *n = preorder_next(root, root); n != NULL;) {
		if (element_named(n, "style", 5)) {
			dom_string *type = NULL, *text = NULL;
			dom_element_get_attribute(n, attr_type, &type);
			bool css = type == NULL || dom_string_byte_length(type) == 0 ||
				   strncasecmp(dom_string_data(type), "text/css", 8) == 0;
			if (type != NULL) dom_string_unref(type);
			if (css && dom_node_get_text_content(n, &text) == DOM_NO_ERR && text != NULL) {
				put(b, dom_string_data(text), dom_string_byte_length(text));
				put(b, "\n", 1);
				dom_string_unref(text);
			}
		}
		dom_node *next = preorder_next(n, root);
		dom_node_unref(n);
		n = next;
	}
	void *adopted = NULL;
	if (dom_node_get_user_data(root, key_adopted, &adopted) == DOM_NO_ERR && adopted != NULL)
		put(b, adopted, strlen(adopted));
	if (b->s == NULL) put(b, "", 0);
}

/* ---- ::part() and exportparts --------------------------------------------------------- */

/* The rules of a style text that style parts (a selector with ::part()), made rules of a shadow tree's own: each
 * selector "A::part(x y)S" becomes "A[ossys-part-host] [part~="x"][part~="y"]S", the host being the element
 * css/select.c answers for (the host of the tree being styled, shadow_current_host), and the others of its list
 * left out; @media and the like kept round them. With exports (the inner host's exportparts, "inner:outer"
 * pairs, NUL-separated), the rules are those of the scope outside the inner host's own: "B::part(y)" becomes
 * "B[ossys-host] [ossys-part-host] [part~="x"]" for each part x the inner host exports as y. */
static void part_rules(struct buf *out, const char *t, size_t len, const char *exports, size_t elen);

/* One selector of a list, rewritten as above; false if it has no ::part() (or one that is not exported). */
static bool part_selector(struct buf *out, const char *p, size_t n, const char *exports, size_t elen)
{
	size_t at = n;
	for (size_t k = 0; k + 7 <= n; k++)
		if (strncasecmp(p + k, "::part(", 7) == 0) { at = k; break; }
	if (at == n) return false;
	size_t a = at + 7, e = a;
	while (e < n && p[e] != ')') e++;
	if (e >= n) return false;
	/* (the names asked for, each one mapped back through the exports) */
	struct buf names = { 0 };
	bool ok = true;
	for (size_t i = a; i < e && ok;) {
		while (i < e && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n')) i++;
		size_t j = i;
		while (j < e && !(p[j] == ' ' || p[j] == '\t' || p[j] == '\n')) j++;
		if (j == i) break;
		if (exports == NULL) {
			put(&names, "[part~=\"", 8); put(&names, p + i, j - i); put(&names, "\"]", 2);
		} else {
			bool found = false;
			for (size_t q = 0; q < elen; q += strlen(exports + q) + 1) {
				const char *pair = exports + q, *colon = strchr(pair, ':');
				if (colon != NULL && strlen(colon + 1) == j - i && strncmp(colon + 1, p + i, j - i) == 0) {
					put(&names, "[part~=\"", 8); put(&names, pair, colon - pair); put(&names, "\"]", 2);
					found = true;
					break;
				}
			}
			ok = found;
		}
		i = j;
	}
	if (ok && names.n > 0) {
		size_t pre = at;
		while (pre > 0 && (p[pre - 1] == ' ' || p[pre - 1] == '\t' || p[pre - 1] == '\n')) pre--;
		put(out, p, pre);
		put(out, exports != NULL ? "[ossys-host] [ossys-part-host] " : "[ossys-part-host] ", exports != NULL ? 31 : 18);
		put(out, names.s, names.n);
		put(out, p + e + 1, n - (e + 1));
	}
	free(names.s);
	return ok && names.n > 0;
}

static void part_rules(struct buf *out, const char *t, size_t len, const char *exports, size_t elen)
{
	size_t i = 0;
	while (i < len) {
		size_t start = i, j = prelude_end(t, i, len);
		if (j >= len) break;
		while (start < j && (t[start] == ' ' || t[start] == '\n' || t[start] == '\t' || t[start] == '\r')) start++;
		if (t[j] == ';') { i = j + 1; continue; }
		size_t end = block_end(t, j, len);
		const char *pre = t + start;
		size_t pn = j - start;
		if (pn > 0 && pre[0] == '@') {
			bool group = (pn >= 6 && strncasecmp(pre, "@media", 6) == 0) || (pn >= 9 && strncasecmp(pre, "@supports", 9) == 0) ||
				     (pn >= 6 && strncasecmp(pre, "@layer", 6) == 0) || (pn >= 10 && strncasecmp(pre, "@container", 10) == 0);
			if (group) {
				struct buf inner = { 0 };
				part_rules(&inner, t + j + 1, (end > j + 1 ? end - 1 : j + 1) - (j + 1), exports, elen);
				if (inner.n > 0) { put(out, pre, pn); put(out, "{", 1); put(out, inner.s, inner.n); put(out, "}\n", 2); }
				free(inner.s);
			}
		} else {
			bool has = false;
			for (size_t k = 0; k + 7 <= pn && !has; k++) has = strncasecmp(pre + k, "::part(", 7) == 0;
			if (has) {
				/* (each selector of the list: those with ::part(), rewritten, joined by commas) */
				size_t before = out->n, s0 = 0;
				int paren = 0;
				bool any = false;
				for (size_t k = 0; k <= pn; k++) {
					if (k < pn && (pre[k] == '(' || pre[k] == '[')) paren++;
					else if (k < pn && (pre[k] == ')' || pre[k] == ']') && paren > 0) paren--;
					else if (k == pn || (pre[k] == ',' && paren == 0)) {
						size_t mark = out->n;
						if (any) put(out, ",", 1);
						if (part_selector(out, pre + s0, k - s0, exports, elen)) any = true;
						else if (out->s != NULL) { out->n = mark; out->s[mark] = 0; }
						s0 = k + 1;
					}
				}
				if (any) { put(out, t + j, end - j); put(out, "\n", 1); }
				else if (out->s != NULL) { out->n = before; out->s[before] = 0; }
			}
		}
		i = end;
	}
}

/* The document's own style text: its style elements' (not those in shadow trees) and linked sheets', in order. */
static void document_text(struct html_content *c, struct buf *text)
{
	for (unsigned i = STYLESHEET_START; i < c->stylesheet_count; i++) {
		struct html_stylesheet *sh = &c->stylesheets[i];
		if (sh->unused || sh->detached) continue;
		if (sh->node != NULL && element_named(sh->node, "style", 5)) {
			dom_string *s = NULL;
			if (!shadow_in_tree(sh->node) && dom_node_get_text_content(sh->node, &s) == DOM_NO_ERR && s != NULL) {
				put(text, dom_string_data(s), dom_string_byte_length(s));
				put(text, "\n", 1);
				dom_string_unref(s);
			}
		} else if (sh->sheet != NULL) {
			size_t size = 0;
			const uint8_t *d = content_get_source_data(sh->sheet, &size);
			if (d != NULL && size > 0) { put(text, (const char *)d, size); put(text, "\n", 1); }
		}
	}
}

static bool says_part(const struct buf *b)
{
	for (size_t k = 0; k + 7 <= b->n; k++)
		if (b->s[k] == ':' && strncasecmp(b->s + k, "::part(", 7) == 0) return true;
	return false;
}

/* The document's ::part() rules rewritten (without exports): once for each build of the box tree. */
static struct {
	struct html_content *c;
	unsigned build;
	bool any;
	struct buf parts;
} doc_parts;

/* The ::part() rules of the scope a host is in (the document, or the shadow tree it is in), rewritten for its
 * tree's parts, or with exports for the parts of a tree inside it that its host exports. */
static void scope_parts(struct html_content *c, dom_node *host, struct buf *out, const char *exports, size_t elen)
{
	dom_node *t = top_of(host);
	struct buf text = { 0 };
	if (shadow_host_of(t) == NULL) {
		if (doc_parts.c != c || doc_parts.build != shadow_build) {
			free(doc_parts.parts.s);
			memset(&doc_parts.parts, 0, sizeof doc_parts.parts);
			document_text(c, &text);
			doc_parts.any = says_part(&text);
			if (doc_parts.any) part_rules(&doc_parts.parts, text.s, text.n, NULL, 0);
			free(text.s);
			text.s = NULL;
			text.n = 0;
			doc_parts.c = c;
			doc_parts.build = shadow_build;
		}
		if (exports == NULL) {
			if (doc_parts.parts.n > 0) put(out, doc_parts.parts.s, doc_parts.parts.n);
		} else if (doc_parts.any) {
			document_text(c, &text);
			part_rules(out, text.s, text.n, exports, elen);
		}
	} else {
		style_text(t, &text);
		if (says_part(&text)) part_rules(out, text.s, text.n, exports, elen);
	}
	free(text.s);
	dom_node_unref(t);
}

/* A host's exportparts as "inner:outer" pairs, each ended by a NUL (their length; 0 if it has none). */
static size_t exports_of(dom_node *host, char **pairs)
{
	dom_string *v = NULL, *name = NULL;
	*pairs = NULL;
	if (dom_string_create_interned((const uint8_t *)"exportparts", 11, &name) != DOM_NO_ERR) return 0;
	dom_element_get_attribute(host, name, &v);
	dom_string_unref(name);
	if (v == NULL) return 0;
	struct buf b = { 0 };
	const char *s = dom_string_data(v);
	size_t n = dom_string_byte_length(v);
	for (size_t i = 0; i < n;) {
		size_t j = i, colon;
		while (j < n && s[j] != ',') j++;
		/* (one "inner" or "inner: outer", trimmed) */
		colon = j;
		for (size_t k = i; k < j; k++) if (s[k] == ':') { colon = k; break; }
		size_t ia = i, ie = colon;
		while (ia < ie && (s[ia] == ' ' || s[ia] == '\t')) ia++;
		while (ie > ia && (s[ie - 1] == ' ' || s[ie - 1] == '\t')) ie--;
		size_t oa = colon < j ? colon + 1 : ia, oe = colon < j ? j : ie;
		while (oa < oe && (s[oa] == ' ' || s[oa] == '\t')) oa++;
		while (oe > oa && (s[oe - 1] == ' ' || s[oe - 1] == '\t')) oe--;
		if (ie > ia && oe > oa) {
			put(&b, s + ia, ie - ia);
			put(&b, ":", 1);
			put(&b, s + oa, oe - oa);
			if (b.s != NULL) b.n++; /* (the NUL put leaves) */
		}
		i = j + 1;
	}
	dom_string_unref(v);
	*pairs = b.s;
	return b.s != NULL ? b.n : 0;
}

/* The rules a shadow tree's parts take from outside it: those of its host's scope, and, its host being in a
 * shadow tree itself and exporting parts, those of the scope outside that one (one level). */
static void outer_parts(struct html_content *c, dom_node *root, struct buf *out)
{
	dom_node *host = shadow_host_of(root);
	if (host == NULL) return;
	scope_parts(c, host, out, NULL, 0);
	dom_node *t = top_of(host);
	dom_node *outer = shadow_host_of(t);
	dom_node_unref(t);
	if (outer != NULL) {
		char *pairs = NULL;
		size_t n = exports_of(host, &pairs);
		if (n > 0) scope_parts(c, outer, out, pairs, n);
		free(pairs);
	}
}

/* Selection contexts made, kept by the text they were made from (many shadow trees have the same). */
struct made {
	struct html_content *c;
	bool host;
	char *text;
	size_t len;
	css_stylesheet *sheet;
	css_select_ctx *ctx;
	unsigned used, build;
	struct made *next;
};
static struct made *made;
static unsigned clock_now;

/* What a shadow root keeps for one box tree (it is worked out once for each build). */
struct root_style {
	unsigned build;
	struct made *shadow, *host;
};
static dom_string *key_style;

static css_stylesheet *make_sheet(struct html_content *c, const char *text, size_t len)
{
	css_stylesheet_params params;
	css_stylesheet *sheet = NULL;
	memset(&params, 0, sizeof params);
	params.params_version = CSS_STYLESHEET_PARAMS_VERSION_1;
	params.level = CSS_LEVEL_DEFAULT;
	params.charset = "UTF-8";
	params.url = c->base_url != NULL ? nsurl_access(c->base_url) : "about:blank";
	params.allow_quirks = c->quirks != DOM_DOCUMENT_QUIRKS_MODE_NONE;
	params.inline_style = false;
	params.resolve = nscss_resolve_url;
	params.color = ns_system_colour;
	if (css_stylesheet_create(&params, &sheet) != CSS_OK) return NULL;
	css_error e = css_stylesheet_append_data(sheet, (const uint8_t *)text, len);
	if (e != CSS_OK && e != CSS_NEEDDATA) {
		css_stylesheet_destroy(sheet);
		return NULL;
	}
	e = css_stylesheet_data_done(sheet);
	if (e != CSS_OK && e != CSS_IMPORTS_PENDING) {
		css_stylesheet_destroy(sheet);
		return NULL;
	}
	return sheet;
}

/* The origin a sheet of the document's selection context has. */
static css_origin origin_of(struct html_content *c, const css_stylesheet *s)
{
	for (unsigned i = STYLESHEET_BASE; i < STYLESHEET_START && i < c->stylesheet_count; i++) {
		if (c->stylesheets[i].sheet != NULL && nscss_get_stylesheet(c->stylesheets[i].sheet) == s)
			return i < STYLESHEET_USER ? CSS_ORIGIN_UA : CSS_ORIGIN_USER;
	}
	return CSS_ORIGIN_AUTHOR;
}

static void made_free(struct made *m)
{
	if (m->ctx != NULL) css_select_ctx_destroy(m->ctx);
	if (m->sheet != NULL) css_stylesheet_destroy(m->sheet);
	free(m->text);
	free(m);
}

/* A selection context for a shadow tree (the user agent's and user's sheets and its own) or for its
 * host (the document's, with the shadow tree's :host rules before the author's). */
static struct made *made_for(struct html_content *c, const char *text, size_t len, bool host)
{
	unsigned count = 0;
	struct made *oldest = NULL, **link = NULL;
	for (struct made **q = &made; *q != NULL; q = &(*q)->next) {
		struct made *m = *q;
		if (m->c == c) {
			if (m->host == host && m->len == len && memcmp(m->text, text, len) == 0) {
				m->used = ++clock_now;
				m->build = shadow_build;
				return m;
			}
			count++;
			/* (None that this build of the box tree uses.) */
			if (m->build != shadow_build && (oldest == NULL || m->used < oldest->used)) { oldest = m; link = q; }
		}
	}
	/* (At most 32 for a document: the least used lately goes.) */
	if (count >= 32 && link != NULL) {
		*link = oldest->next;
		made_free(oldest);
	}
	struct made *m = calloc(1, sizeof *m);
	if (m == NULL) return NULL;
	m->c = c;
	m->host = host;
	m->text = malloc(len + 1);
	if (m->text == NULL) { free(m); return NULL; }
	memcpy(m->text, text, len);
	m->text[len] = 0;
	m->len = len;
	m->used = ++clock_now;
	m->build = shadow_build;
	struct buf b = { 0 };
	prepare(&b, text, len, host);
	m->sheet = make_sheet(c, b.s != NULL ? b.s : "", b.n);
	free(b.s);
	uint32_t n = 0;
	bool own = false;
	if (css_select_ctx_create(&m->ctx) != CSS_OK) { m->ctx = NULL; made_free(m); return NULL; }
	if (c->select_ctx != NULL) css_select_ctx_count_sheets(c->select_ctx, &n);
	for (uint32_t k = 0; k < n; k++) {
		const css_stylesheet *s = NULL;
		if (css_select_ctx_get_sheet(c->select_ctx, k, &s) != CSS_OK || s == NULL) continue;
		css_origin o = origin_of(c, s);
		if (o == CSS_ORIGIN_AUTHOR) {
			if (!host) continue;
			if (!own && m->sheet != NULL) css_select_ctx_append_sheet(m->ctx, m->sheet, CSS_ORIGIN_AUTHOR, "screen");
			own = true;
		}
		css_select_ctx_append_sheet(m->ctx, s, o, "screen");
	}
	if (!own && m->sheet != NULL) css_select_ctx_append_sheet(m->ctx, m->sheet, CSS_ORIGIN_AUTHOR, "screen");
	m->next = made;
	made = m;
	return m;
}

static void root_style_gone(dom_node_operation op, dom_string *key, void *data, dom_node *src, dom_node *dst)
{
	(void)key; (void)src; (void)dst;
	if (op == DOM_NODE_DELETED) free(data);
}

/* What a shadow root has for this box tree. */
static struct root_style *style_of_root(struct html_content *c, dom_node *root)
{
	void *d = NULL, *old = NULL;
	if (key_style == NULL && dom_string_create_interned((const uint8_t *)"ossys-shadow-style", 18, &key_style) != DOM_NO_ERR) return NULL;
	dom_node_get_user_data(root, key_style, &d);
	struct root_style *rs = d;
	if (rs == NULL) {
		rs = calloc(1, sizeof *rs);
		if (rs == NULL) return NULL;
		dom_node_set_user_data(root, key_style, rs, root_style_gone, &old);
	}
	if (rs->build != shadow_build) {
		struct buf b = { 0 };
		style_text(root, &b);
		bool has_host = false;
		for (size_t k = 0; k + 5 <= b.n && !has_host; k++) has_host = strncasecmp(b.s + k, ":host", 5) == 0;
		rs->host = has_host ? made_for(c, b.s, b.n, true) : NULL;
		/* (its parts styled from outside: those rules after its own) */
		outer_parts(c, root, &b);
		rs->shadow = made_for(c, b.s != NULL ? b.s : "", b.n, false);
		free(b.s);
		rs->build = shadow_build;
	}
	return rs;
}

css_select_ctx *shadow_select_ctx(struct html_content *c, dom_node *n)
{
	if (!shadow_trees_exist || c->select_ctx == NULL) return NULL;
	dom_node *r = shadow_root_of(n);
	shadow_current_host = NULL;
	if (r != NULL) {
		struct root_style *rs = style_of_root(c, r);
		if (rs != NULL && rs->host != NULL) return rs->host->ctx;
	}
	dom_node *t = top_of(n);
	if (shadow_host_of(t) == NULL) {
		dom_node_unref(t);
		return NULL;
	}
	struct root_style *rs = style_of_root(c, t);
	/* (for [ossys-part-host], a part's rule's: this tree's host) */
	shadow_current_host = shadow_host_of(t);
	dom_node_unref(t);
	return rs != NULL && rs->shadow != NULL ? rs->shadow->ctx : NULL;
}

void shadow_forget(struct html_content *c)
{
	for (struct made **q = &made; *q != NULL;) {
		struct made *m = *q;
		if (m->c == c) {
			*q = m->next;
			made_free(m);
		} else {
			q = &m->next;
		}
	}
}
