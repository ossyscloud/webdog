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
 * Duktape's API, as NetSurf's bindings use it, on QuickJS-ng.
 *
 * A Duktape heap is a QuickJS runtime; each Duktape thread (NetSurf makes one per page) is a QuickJS
 * context of its own, with its own global object and built-ins. A thread keeps a value stack of
 * QuickJS values; a C function called from JavaScript sees a frame of it (its arguments from index 0),
 * as in Duktape.
 *
 * Duktape's errors unwind C with longjmp: a C function's error ends at the trampoline that called it,
 * which throws it into JavaScript, or at duk_pcall/duk_safe_call. (Nothing of QuickJS's own is ever
 * between the two: errors from JavaScript come back to us as values.)
 *
 * Every heap is in one QuickJS runtime (a heap is a browser window's, a frame's among them), so that
 * a page and its frames' pages, each a context of its own, can hold each other's objects as browsers'
 * same-origin windows do (ossys_native.c gives them out, and only to the same origin). A C function
 * runs on its own context's thread, whichever page called it; one whose thread has ended throws.
 * Scripts' time is counted against the heap whose call is outermost.
 *
 * Duktape's hidden names (strings starting with 0xFF) are QuickJS symbols, one per name and heap, so
 * pages never see them by name, and one page's bindings never find another's private pointers. Pointers are numbers. Finalizers: objects made by duk_push_object are of a
 * class of ours, which notes the finalizer its prototype chain has (when the prototype is set) and
 * the private pointer the bindings store; when QuickJS frees such an object the finalizer is queued
 * and run soon after, outside QuickJS's collector, on a stand-in object holding the same pointer.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <alloca.h>
#include <stdbool.h>

#include <quickjs.h>

#include "duk_quickjs.h"

/* The binding's private pointer (binding.h's PRIVATE_MAGIC). */
#define PRIVATE_NAME "\xFF\xFFNETSURF_DUKTAPE_PRIVATE"

struct slot {
	JSValue v;
	const char *cs; /* a C string of v, made on demand (JS_ToCString) */
};

struct catcher {
	jmp_buf jb;
	struct catcher *prev;
};

struct hidden {
	char *name;
	size_t len;
	JSAtom atom;
	JSValue sym;
};

struct pending {
	duk_c_function fin;
	void *priv;
	duk_context *thread; /* a thread to end, or NULL */
};

struct heap {
	JSRuntime *rt; /* the one runtime */
	duk_memory_functions mf;
	duk_context *main;
	JSClassID obj_class, thread_class;
	struct hidden *hidden;
	size_t nhidden, hidden_cap;
	JSAtom private_atom;
	struct pending *pending;
	size_t npending, pending_cap;
	int depth; /* calls into JavaScript under way */
	bool running_pending;
	const char *spare[16]; /* C strings of values popped lately (see release) */
	unsigned spare_at;
	void (*report)(duk_context *ctx, const char *msg);
	/* objects and threads of this heap's not yet finalized, and whether the heap was destroyed (it is
	 * freed when both say nothing of it is left) */
	long live;
	bool dead;
	struct duk_hthread *threads; /* those made by duk_push_thread, not yet ended */
};

/* The runtime all heaps share, its classes, and the calls into JavaScript under way in any heap, with
 * the heap whose call is the outermost (whose timeout applies). */
static JSRuntime *shared_rt;
static JSClassID shared_obj_class, shared_thread_class;
static int running;
static struct heap *running_heap;
static duk_context *running_thread;
/* Tasks: each outermost call into JavaScript is one, counted; when the first that the interrupt handler sees of
 * it began (its start, taken then: nothing is timed for a call too short to be looked at). */
static unsigned task_count, task_timed;
static uint64_t task_began;


struct duk_hthread {
	JSContext *qc;
	struct heap *heap;
	struct slot *stk;
	int top, cap, bottom;
	JSValue this_val;
	struct catcher *catch;
	JSValue error; /* what is being thrown */
	JSValue global;
	void *global_priv;
	duk_c_function global_fin;
	duk_c_function last_cfn; /* the C function last pushed, and its object (for duk_set_finalizer) */
	void *last_cfn_obj;
	bool ended;
	struct duk_hthread *next; /* the heap's other threads */
	int id; /* its number in threads_by_id */
};

/* Threads by number: a C function knows the thread it was made on by its number, and runs there whoever
 * calls it (QuickJS calls a C function with data in the caller's context). A thread that has ended is
 * NULL here. */
static duk_context **threads_by_id;
static int nthreads_by_id, threads_by_id_cap;

/* What objects of our class carry. */
struct objdata {
	duk_c_function fin;
	void *priv;
	struct heap *heap;
};

/* A call into JavaScript begins or ends, on thread t. */
static void enter_stack(JSRuntime *rt);
/* (webzdiag.c: tasks' and scripts' time, with WEBDOG_TRACE) */
static void wz_task(int begins);
static uint64_t wz_clock(void);
static void wz_timed(const char *what, const char *name, uint64_t since);
static void wz_running(char *name, size_t size);
static void js_enter(duk_context *t)
{
	struct heap *h = t->heap;
	if (running == 0) { enter_stack(h->rt); running_heap = h; running_thread = t; task_count++; wz_task(1); }
	running++;
	h->depth++;
}
static void js_leave(struct heap *h)
{
	h->depth--;
	if (--running == 0) { running_heap = NULL; running_thread = NULL; wz_task(0); }
}

static void run_pending(struct heap *heap);

/* ---- hidden names ---------------------------------------------------- */

static struct hidden *hidden_of(duk_context *ctx, const char *s, size_t len)
{
	struct heap *h = ctx->heap;
	for (size_t i = 0; i < h->nhidden; i++)
		if (h->hidden[i].len == len && memcmp(h->hidden[i].name, s, len) == 0)
			return &h->hidden[i];
	if (h->nhidden == h->hidden_cap) {
		h->hidden_cap = h->hidden_cap ? h->hidden_cap * 2 : 64;
		h->hidden = realloc(h->hidden, h->hidden_cap * sizeof *h->hidden);
	}
	struct hidden *e = &h->hidden[h->nhidden++];
	e->name = malloc(len + 1);
	memcpy(e->name, s, len);
	e->name[len] = 0;
	e->len = len;
	/* (A description without the 0xFF bytes, for anyone looking.) */
	size_t skip = 0;
	while (skip < len && (unsigned char)s[skip] == 0xFF) skip++;
	e->sym = JS_NewSymbol(h->main->qc, e->name + skip, false);
	e->atom = JS_ValueToAtom(h->main->qc, e->sym);
	return e;
}

static inline bool is_hidden(const char *s, size_t len)
{
	return len > 0 && (unsigned char)s[0] == 0xFF;
}

static const struct hidden *hidden_by_atom(duk_context *ctx, JSAtom a)
{
	struct heap *h = ctx->heap;
	for (size_t i = 0; i < h->nhidden; i++)
		if (h->hidden[i].atom == a)
			return &h->hidden[i];
	return NULL;
}

static JSAtom key_atom(duk_context *ctx, const char *s, size_t len)
{
	if (is_hidden(s, len))
		return JS_DupAtom(ctx->qc, hidden_of(ctx, s, len)->atom);
	return JS_NewAtomLen(ctx->qc, s, len);
}

/* ---- the stack ------------------------------------------------------- */

static void fatal(duk_context *ctx, const char *what)
{
	fprintf(stderr, "NetSurf (QuickJS): fatal: %s\n", what);
	abort();
}

static void release(duk_context *ctx, struct slot *s)
{
	struct heap *h = ctx->heap;
	if (s->cs != NULL) {
		/* (Kept a little longer: Duktape's strings outlive a pop while something else holds
		 * them, and a binding may read one just after popping it.) */
		const char *old = h->spare[h->spare_at];
		if (old != NULL) JS_FreeCStringRT(h->rt, old);
		h->spare[h->spare_at] = s->cs;
		h->spare_at = (h->spare_at + 1) % 16;
		s->cs = NULL;
	}
	JS_FreeValueRT(h->rt, s->v);
	s->v = JS_UNDEFINED;
}

static void push(duk_context *ctx, JSValue v)
{
	if (ctx->top == ctx->cap) {
		ctx->cap = ctx->cap ? ctx->cap * 2 : 64;
		ctx->stk = realloc(ctx->stk, ctx->cap * sizeof *ctx->stk);
		if (ctx->stk == NULL) fatal(ctx, "out of memory");
	}
	ctx->stk[ctx->top].v = v;
	ctx->stk[ctx->top].cs = NULL;
	ctx->top++;
}

static int abs_index(duk_context *ctx, duk_idx_t idx)
{
	int at = idx < 0 ? ctx->top + idx : ctx->bottom + idx;
	return (at < ctx->bottom || at >= ctx->top) ? -1 : at;
}

static struct slot *slot_at(duk_context *ctx, duk_idx_t idx)
{
	int at = abs_index(ctx, idx);
	return at < 0 ? NULL : &ctx->stk[at];
}

static JSValueConst val(duk_context *ctx, duk_idx_t idx)
{
	struct slot *s = slot_at(ctx, idx);
	return s ? s->v : JS_UNDEFINED;
}

/* Puts v at idx (which must exist), freeing what was there. */
static void set_slot(duk_context *ctx, duk_idx_t idx, JSValue v)
{
	struct slot *s = slot_at(ctx, idx);
	if (s == NULL) { JS_FreeValue(ctx->qc, v); return; }
	release(ctx, s);
	s->v = v;
}

static JSValue pop_value(duk_context *ctx)
{
	if (ctx->top <= ctx->bottom) return JS_UNDEFINED;
	struct slot *s = &ctx->stk[--ctx->top];
	JSValue v = s->v;
	if (s->cs != NULL) { JS_FreeCString(ctx->qc, s->cs); s->cs = NULL; }
	return v;
}

duk_idx_t duk_get_top(duk_context *ctx) { return ctx->top - ctx->bottom; }

void duk_set_top(duk_context *ctx, duk_idx_t idx)
{
	int want = ctx->bottom + idx;
	while (ctx->top > want) release(ctx, &ctx->stk[--ctx->top]);
	while (ctx->top < want) push(ctx, JS_UNDEFINED);
}

duk_idx_t duk_normalize_index(duk_context *ctx, duk_idx_t idx)
{
	int at = abs_index(ctx, idx);
	return at < 0 ? DUK_INVALID_INDEX : at - ctx->bottom;
}

void duk_pop_n(duk_context *ctx, duk_idx_t n)
{
	while (n-- > 0 && ctx->top > ctx->bottom) release(ctx, &ctx->stk[--ctx->top]);
}
void duk_pop(duk_context *ctx) { duk_pop_n(ctx, 1); }
void duk_pop_2(duk_context *ctx) { duk_pop_n(ctx, 2); }
void duk_pop_3(duk_context *ctx) { duk_pop_n(ctx, 3); }

void duk_dup(duk_context *ctx, duk_idx_t from) { push(ctx, JS_DupValue(ctx->qc, val(ctx, from))); }
void duk_dup_top(duk_context *ctx) { duk_dup(ctx, -1); }

void duk_insert(duk_context *ctx, duk_idx_t to)
{
	int at = abs_index(ctx, to);
	if (at < 0 || ctx->top <= ctx->bottom) return;
	struct slot top = ctx->stk[ctx->top - 1];
	memmove(&ctx->stk[at + 1], &ctx->stk[at], (ctx->top - 1 - at) * sizeof(struct slot));
	ctx->stk[at] = top;
}

void duk_replace(duk_context *ctx, duk_idx_t to)
{
	int at = abs_index(ctx, to);
	if (at < 0) { duk_pop(ctx); return; }
	struct slot top = ctx->stk[--ctx->top];
	if (at == ctx->top) { ctx->stk[ctx->top++] = top; return; }
	release(ctx, &ctx->stk[at]);
	ctx->stk[at] = top;
}

void duk_remove(duk_context *ctx, duk_idx_t idx)
{
	int at = abs_index(ctx, idx);
	if (at < 0) return;
	release(ctx, &ctx->stk[at]);
	memmove(&ctx->stk[at], &ctx->stk[at + 1], (ctx->top - 1 - at) * sizeof(struct slot));
	ctx->top--;
}

/* ---- errors ---------------------------------------------------------- */

/* Throws the value (owned) to the innermost catcher. */
DUK_QJS_NORETURN static void throw_value(duk_context *ctx, JSValue err)
{
	if (ctx->catch == NULL) {
		const char *s = JS_ToCString(ctx->qc, err);
		fprintf(stderr, "NetSurf (QuickJS): uncaught error outside a protected call: %s\n", s ? s : "?");
		fatal(ctx, "error with nowhere to go");
	}
	JS_FreeValue(ctx->qc, ctx->error);
	ctx->error = err;
	longjmp(ctx->catch->jb, 1);
}

/* Takes QuickJS's pending exception and throws it on. */
DUK_QJS_NORETURN static void rethrow(duk_context *ctx)
{
	throw_value(ctx, JS_GetException(ctx->qc));
}

static JSValue make_error(duk_context *ctx, duk_errcode_t code, const char *msg)
{
	switch (code) {
	case DUK_ERR_TYPE_ERROR: JS_ThrowTypeError(ctx->qc, "%s", msg); break;
	case DUK_ERR_RANGE_ERROR: JS_ThrowRangeError(ctx->qc, "%s", msg); break;
	case DUK_ERR_REFERENCE_ERROR: JS_ThrowReferenceError(ctx->qc, "%s", msg); break;
	case DUK_ERR_SYNTAX_ERROR: JS_ThrowSyntaxError(ctx->qc, "%s", msg); break;
	default: {
		JSValue e = JS_NewError(ctx->qc);
		JS_DefinePropertyValueStr(ctx->qc, e, "message", JS_NewString(ctx->qc, msg),
					  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
		return e;
	}
	}
	return JS_GetException(ctx->qc);
}

static DUK_QJS_NORETURN void verror(duk_context *ctx, duk_errcode_t code, const char *fmt, va_list ap)
{
	char msg[512];
	vsnprintf(msg, sizeof msg, fmt ? fmt : "error", ap);
	throw_value(ctx, make_error(ctx, code, msg));
}

duk_ret_t duk_error(duk_context *ctx, duk_errcode_t code, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	verror(ctx, code, fmt, ap);
}

duk_ret_t duk_generic_error(duk_context *ctx, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	verror(ctx, DUK_ERR_ERROR, fmt, ap);
}

duk_ret_t duk_type_error(duk_context *ctx, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	verror(ctx, DUK_ERR_TYPE_ERROR, fmt, ap);
}

void duk_throw(duk_context *ctx)
{
	throw_value(ctx, pop_value(ctx));
}

duk_idx_t duk_push_error_object(duk_context *ctx, duk_errcode_t code, const char *fmt, ...)
{
	char msg[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt ? fmt : "error", ap);
	va_end(ap);
	push(ctx, make_error(ctx, code, msg));
	return duk_get_top(ctx) - 1;
}

/* ---- pushing --------------------------------------------------------- */

void duk_push_undefined(duk_context *ctx) { push(ctx, JS_UNDEFINED); }
void duk_push_null(duk_context *ctx) { push(ctx, JS_NULL); }
void duk_push_boolean(duk_context *ctx, duk_bool_t v) { push(ctx, JS_NewBool(ctx->qc, v != 0)); }
void duk_push_int(duk_context *ctx, duk_int_t v) { push(ctx, JS_NewInt32(ctx->qc, v)); }
void duk_push_uint(duk_context *ctx, duk_uint_t v) { push(ctx, JS_NewUint32(ctx->qc, v)); }
void duk_push_number(duk_context *ctx, duk_double_t v) { push(ctx, JS_NewFloat64(ctx->qc, v)); }

const char *duk_push_lstring(duk_context *ctx, const char *s, duk_size_t len)
{
	if (s == NULL) len = 0;
	if (is_hidden(s, len)) {
		struct hidden *e = hidden_of(ctx, s, len);
		push(ctx, JS_DupValue(ctx->qc, e->sym));
		return e->name;
	}
	push(ctx, JS_NewStringLen(ctx->qc, s ? s : "", len));
	return duk_get_string(ctx, -1);
}

const char *duk_push_string(duk_context *ctx, const char *s)
{
	if (s == NULL) { duk_push_null(ctx); return NULL; }
	return duk_push_lstring(ctx, s, strlen(s));
}

const char *duk_push_sprintf(duk_context *ctx, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n >= (int)sizeof buf) {
		char *big = malloc(n + 1);
		va_start(ap, fmt);
		vsnprintf(big, n + 1, fmt, ap);
		va_end(ap);
		duk_push_lstring(ctx, big, n);
		free(big);
	} else {
		duk_push_lstring(ctx, buf, n < 0 ? 0 : n);
	}
	return duk_get_string(ctx, -1);
}

void duk_push_pointer(duk_context *ctx, void *p)
{
	push(ctx, JS_NewFloat64(ctx->qc, (double)(uintptr_t)p));
}

duk_idx_t duk_push_object(duk_context *ctx)
{
	JSValue o = JS_NewObjectClass(ctx->qc, ctx->heap->obj_class);
	struct objdata *d = calloc(1, sizeof *d);
	d->heap = ctx->heap;
	ctx->heap->live++;
	JS_SetOpaque(o, d);
	push(ctx, o);
	return duk_get_top(ctx) - 1;
}

duk_idx_t duk_push_array(duk_context *ctx)
{
	push(ctx, JS_NewArray(ctx->qc));
	return duk_get_top(ctx) - 1;
}

void duk_push_this(duk_context *ctx) { push(ctx, JS_DupValue(ctx->qc, ctx->this_val)); }

void duk_push_global_object(duk_context *ctx) { push(ctx, JS_DupValue(ctx->qc, ctx->global)); }

void duk_push_context_dump(duk_context *ctx)
{
	duk_push_sprintf(ctx, "ctx: top=%d", duk_get_top(ctx));
}

void *duk_push_buffer(duk_context *ctx, duk_size_t size, duk_bool_t dynamic)
{
	(void)dynamic;
	uint8_t *zero = calloc(1, size ? size : 1);
	JSValue b = JS_NewArrayBufferCopy(ctx->qc, zero, size);
	free(zero);
	push(ctx, b);
	size_t got;
	return JS_GetArrayBuffer(ctx->qc, &got, b);
}

void duk_push_buffer_object(duk_context *ctx, duk_idx_t idx_buffer, duk_size_t off, duk_size_t len, duk_uint_t flags)
{
	(void)flags;
	JSValue args[3] = { JS_DupValue(ctx->qc, val(ctx, idx_buffer)), JS_NewInt64(ctx->qc, off), JS_NewInt64(ctx->qc, len) };
	JSValue t = JS_NewTypedArray(ctx->qc, 3, args, JS_TYPED_ARRAY_UINT8C);
	for (int i = 0; i < 3; i++) JS_FreeValue(ctx->qc, args[i]);
	if (JS_IsException(t)) rethrow(ctx);
	push(ctx, t);
}

/* ---- C functions ----------------------------------------------------- */

static JSValue trampoline(JSContext *qc, JSValueConst this_val, int argc, JSValueConst *argv, int magic, JSValueConst *data)
{
	duk_c_function fn;
	int32_t bits, tid = -1;
	/* (The function's own page's thread, which may not be the caller's: a page calling a method of its
	 * frame's, or the reverse. One of a page that has gone, called by another page that held on to it,
	 * throws.) */
	JS_ToInt32(qc, &tid, data[1]);
	duk_context *ctx = tid >= 0 && tid < nthreads_by_id ? threads_by_id[tid] : NULL;
	if (ctx == NULL || ctx->ended) return JS_ThrowTypeError(qc, "the window this belongs to has been closed");
	qc = ctx->qc;
	JS_ToInt32(qc, &bits, data[0]);
	fn = (duk_c_function)(uintptr_t)(uint32_t)bits;
	int nargs = (int16_t)magic; /* (QuickJS keeps the magic in 16 bits: DUK_VARARGS comes back as 65535) */

	int save_bottom = ctx->bottom, save_top = ctx->top;
	JSValue save_this = ctx->this_val;
	struct catcher c;
	volatile JSValue result = JS_UNDEFINED;

	ctx->bottom = ctx->top;
	int n = nargs < 0 ? argc : nargs;
	for (int i = 0; i < n; i++) push(ctx, i < argc ? JS_DupValue(qc, argv[i]) : JS_UNDEFINED);
	ctx->this_val = this_val;
	c.prev = ctx->catch;
	ctx->catch = &c;
	if (setjmp(c.jb) == 0) {
		duk_ret_t ret = fn(ctx);
		if (ret > 0) {
			result = ctx->top > ctx->bottom ? JS_DupValue(qc, ctx->stk[ctx->top - 1].v) : JS_UNDEFINED;
		} else if (ret < 0) {
			JSValue e = make_error(ctx, -ret, "error");
			result = JS_Throw(qc, e);
		}
	} else {
		JSValue e = ctx->error;
		ctx->error = JS_UNDEFINED;
		result = JS_Throw(qc, e);
	}
	ctx->catch = c.prev;
	while (ctx->top > save_top) release(ctx, &ctx->stk[--ctx->top]);
	ctx->top = save_top;
	ctx->bottom = save_bottom;
	ctx->this_val = save_this;
	return result;
}

duk_idx_t duk_push_c_function(duk_context *ctx, duk_c_function func, duk_idx_t nargs)
{
	JSValue data[2] = { JS_NewInt32(ctx->qc, (int32_t)(uintptr_t)func), JS_NewInt32(ctx->qc, ctx->id) };
	JSValue f = JS_NewCFunctionData(ctx->qc, trampoline, nargs < 0 ? 0 : nargs, nargs, 2, data);
	ctx->last_cfn = func;
	ctx->last_cfn_obj = JS_VALUE_GET_PTR(f);
	push(ctx, f);
	return duk_get_top(ctx) - 1;
}

/* ---- types ----------------------------------------------------------- */

static bool is_hidden_value(duk_context *ctx, JSValueConst v)
{
	if (!JS_IsSymbol(v)) return false;
	JSAtom a = JS_ValueToAtom(ctx->qc, v);
	bool r = hidden_by_atom(ctx, a) != NULL;
	JS_FreeAtom(ctx->qc, a);
	return r;
}

duk_int_t duk_get_type(duk_context *ctx, duk_idx_t idx)
{
	struct slot *s = slot_at(ctx, idx);
	if (s == NULL) return DUK_TYPE_NONE;
	JSValueConst v = s->v;
	if (JS_IsUndefined(v)) return DUK_TYPE_UNDEFINED;
	if (JS_IsNull(v)) return DUK_TYPE_NULL;
	if (JS_IsBool(v)) return DUK_TYPE_BOOLEAN;
	if (JS_IsNumber(v)) return DUK_TYPE_NUMBER;
	if (JS_IsString(v) || is_hidden_value(ctx, v)) return DUK_TYPE_STRING;
	if (JS_IsObject(v)) return DUK_TYPE_OBJECT;
	return DUK_TYPE_OBJECT;
}

duk_bool_t duk_check_type(duk_context *ctx, duk_idx_t idx, duk_int_t type) { return duk_get_type(ctx, idx) == type; }
duk_bool_t duk_is_undefined(duk_context *ctx, duk_idx_t idx) { return JS_IsUndefined(val(ctx, idx)); }
duk_bool_t duk_is_null(duk_context *ctx, duk_idx_t idx) { return slot_at(ctx, idx) && JS_IsNull(val(ctx, idx)); }
duk_bool_t duk_is_boolean(duk_context *ctx, duk_idx_t idx) { return JS_IsBool(val(ctx, idx)); }
duk_bool_t duk_is_number(duk_context *ctx, duk_idx_t idx) { return JS_IsNumber(val(ctx, idx)); }
duk_bool_t duk_is_string(duk_context *ctx, duk_idx_t idx) { return duk_get_type(ctx, idx) == DUK_TYPE_STRING; }
duk_bool_t duk_is_object(duk_context *ctx, duk_idx_t idx) { return JS_IsObject(val(ctx, idx)); }
duk_bool_t duk_is_function(duk_context *ctx, duk_idx_t idx) { return JS_IsFunction(ctx->qc, val(ctx, idx)); }

/* ---- reading --------------------------------------------------------- */

duk_bool_t duk_get_boolean(duk_context *ctx, duk_idx_t idx)
{
	JSValueConst v = val(ctx, idx);
	return JS_IsBool(v) ? JS_ToBool(ctx->qc, v) : 0;
}

duk_double_t duk_get_number(duk_context *ctx, duk_idx_t idx)
{
	JSValueConst v = val(ctx, idx);
	double d = 0;
	if (JS_IsNumber(v)) JS_ToFloat64(ctx->qc, &d, v);
	return d;
}

static duk_int_t clamp_int(double d)
{
	if (d != d) return 0;
	if (d >= 2147483647.0) return 2147483647;
	if (d <= -2147483648.0) return (duk_int_t)-2147483647 - 1;
	return (duk_int_t)d;
}

static duk_uint_t clamp_uint(double d)
{
	if (d != d || d <= 0) return 0;
	if (d >= 4294967295.0) return 4294967295U;
	return (duk_uint_t)d;
}

duk_int_t duk_get_int(duk_context *ctx, duk_idx_t idx) { return clamp_int(duk_get_number(ctx, idx)); }
duk_uint_t duk_get_uint(duk_context *ctx, duk_idx_t idx) { return clamp_uint(duk_get_number(ctx, idx)); }

void *duk_get_pointer(duk_context *ctx, duk_idx_t idx)
{
	JSValueConst v = val(ctx, idx);
	if (!JS_IsNumber(v)) return NULL;
	double d = 0;
	JS_ToFloat64(ctx->qc, &d, v);
	return (void *)(uintptr_t)d;
}

void *duk_get_heapptr(duk_context *ctx, duk_idx_t idx)
{
	JSValueConst v = val(ctx, idx);
	return JS_IsObject(v) ? JS_VALUE_GET_PTR(v) : NULL;
}

/* The slot's C string (made once, kept with the slot). */
static const char *slot_cstring(duk_context *ctx, struct slot *s, size_t *len)
{
	if (JS_IsSymbol(s->v)) {
		JSAtom a = JS_ValueToAtom(ctx->qc, s->v);
		const struct hidden *e = hidden_by_atom(ctx, a);
		JS_FreeAtom(ctx->qc, a);
		if (e != NULL) { if (len) *len = e->len; return e->name; }
	}
	if (s->cs == NULL) {
		size_t l = 0;
		s->cs = JS_ToCStringLen(ctx->qc, &l, s->v);
		if (s->cs == NULL) { JS_FreeValue(ctx->qc, JS_GetException(ctx->qc)); if (len) *len = 0; return NULL; }
		if (len) *len = l;
		return s->cs;
	}
	if (len) *len = strlen(s->cs); /* (no embedded NULs here in practice) */
	return s->cs;
}

const char *duk_get_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *len)
{
	struct slot *s = slot_at(ctx, idx);
	if (len) *len = 0;
	if (s == NULL || !(JS_IsString(s->v) || is_hidden_value(ctx, s->v))) return NULL;
	return slot_cstring(ctx, s, len);
}

const char *duk_get_string(duk_context *ctx, duk_idx_t idx) { return duk_get_lstring(ctx, idx, NULL); }

duk_size_t duk_get_length(duk_context *ctx, duk_idx_t idx)
{
	JSValueConst v = val(ctx, idx);
	if (!JS_IsObject(v) && !JS_IsString(v)) return 0;
	int64_t n = 0;
	if (JS_GetLength(ctx->qc, v, &n) < 0) { JS_FreeValue(ctx->qc, JS_GetException(ctx->qc)); return 0; }
	return n < 0 ? 0 : (duk_size_t)n;
}

duk_bool_t duk_opt_boolean(duk_context *ctx, duk_idx_t idx, duk_bool_t def)
{
	JSValueConst v = val(ctx, idx);
	if (JS_IsUndefined(v)) return def;
	if (!JS_IsBool(v)) duk_type_error(ctx, "boolean required");
	return JS_ToBool(ctx->qc, v);
}

duk_bool_t duk_require_boolean(duk_context *ctx, duk_idx_t idx)
{
	if (!duk_is_boolean(ctx, idx)) duk_type_error(ctx, "boolean required, found %s", "another type");
	return duk_get_boolean(ctx, idx);
}
duk_double_t duk_require_number(duk_context *ctx, duk_idx_t idx)
{
	if (!duk_is_number(ctx, idx)) duk_type_error(ctx, "number required");
	return duk_get_number(ctx, idx);
}
duk_int_t duk_require_int(duk_context *ctx, duk_idx_t idx) { return clamp_int(duk_require_number(ctx, idx)); }
const char *duk_require_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *len)
{
	if (!duk_is_string(ctx, idx)) duk_type_error(ctx, "string required");
	return duk_get_lstring(ctx, idx, len);
}
const char *duk_require_string(duk_context *ctx, duk_idx_t idx) { return duk_require_lstring(ctx, idx, NULL); }

/* ---- coercion -------------------------------------------------------- */

duk_bool_t duk_to_boolean(duk_context *ctx, duk_idx_t idx)
{
	int b = JS_ToBool(ctx->qc, val(ctx, idx));
	if (b < 0) { JS_FreeValue(ctx->qc, JS_GetException(ctx->qc)); b = 0; }
	set_slot(ctx, idx, JS_NewBool(ctx->qc, b));
	return b;
}

static double to_number(duk_context *ctx, duk_idx_t idx)
{
	double d = 0;
	if (JS_ToFloat64(ctx->qc, &d, val(ctx, idx)) < 0) rethrow(ctx);
	return d;
}

duk_int_t duk_to_int(duk_context *ctx, duk_idx_t idx)
{
	double d = to_number(ctx, idx);
	duk_int_t r = clamp_int(d);
	set_slot(ctx, idx, JS_NewInt32(ctx->qc, r));
	return r;
}

duk_uint_t duk_to_uint(duk_context *ctx, duk_idx_t idx)
{
	double d = to_number(ctx, idx);
	duk_uint_t r = clamp_uint(d);
	set_slot(ctx, idx, JS_NewUint32(ctx->qc, r));
	return r;
}

duk_uint32_t duk_to_uint32(duk_context *ctx, duk_idx_t idx)
{
	uint32_t r = 0;
	if (JS_ToUint32(ctx->qc, &r, val(ctx, idx)) < 0) rethrow(ctx);
	set_slot(ctx, idx, JS_NewUint32(ctx->qc, r));
	return r;
}

const char *duk_to_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *len)
{
	struct slot *s = slot_at(ctx, idx);
	if (s == NULL) { if (len) *len = 0; return NULL; }
	if (!(JS_IsString(s->v) || is_hidden_value(ctx, s->v))) {
		JSValue str = JS_ToString(ctx->qc, s->v);
		if (JS_IsException(str)) rethrow(ctx);
		release(ctx, s);
		s->v = str;
	}
	return slot_cstring(ctx, s, len);
}

const char *duk_to_string(duk_context *ctx, duk_idx_t idx) { return duk_to_lstring(ctx, idx, NULL); }

const char *duk_safe_to_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *len)
{
	struct slot *s = slot_at(ctx, idx);
	if (s == NULL) { if (len) *len = 0; return ""; }
	if (!(JS_IsString(s->v) || is_hidden_value(ctx, s->v))) {
		JSValue str = JS_ToString(ctx->qc, s->v);
		if (JS_IsException(str)) {
			JS_FreeValue(ctx->qc, JS_GetException(ctx->qc));
			str = JS_NewString(ctx->qc, "Error");
		}
		release(ctx, s);
		s->v = str;
	}
	const char *r = slot_cstring(ctx, s, len);
	return r ? r : "";
}

const char *duk_safe_to_string(duk_context *ctx, duk_idx_t idx) { return duk_safe_to_lstring(ctx, idx, NULL); }

const char *duk_safe_to_stacktrace(duk_context *ctx, duk_idx_t idx)
{
	struct slot *s = slot_at(ctx, idx);
	if (s == NULL) return "";
	if (JS_IsError(s->v)) {
		JSValue stack = JS_GetPropertyStr(ctx->qc, s->v, "stack");
		JSValue str = JS_ToString(ctx->qc, s->v);
		const char *a = JS_ToCString(ctx->qc, str), *b = JS_IsString(stack) ? JS_ToCString(ctx->qc, stack) : NULL;
		char *both = malloc(strlen(a ? a : "") + strlen(b ? b : "") + 2);
		sprintf(both, "%s\n%s", a ? a : "", b ? b : "");
		JSValue r = JS_NewString(ctx->qc, both);
		free(both);
		if (a) JS_FreeCString(ctx->qc, a);
		if (b) JS_FreeCString(ctx->qc, b);
		JS_FreeValue(ctx->qc, stack);
		JS_FreeValue(ctx->qc, str);
		release(ctx, s);
		s->v = r;
	}
	return duk_safe_to_string(ctx, idx);
}

void duk_concat(duk_context *ctx, duk_idx_t count)
{
	if (count <= 0) { duk_push_lstring(ctx, "", 0); return; }
	if (count > duk_get_top(ctx)) count = duk_get_top(ctx);
	size_t total = 0, at = 0;
	for (int i = count; i > 0; i--) { size_t len; duk_safe_to_lstring(ctx, -i, &len); total += len; }
	char *buf = malloc(total + 1);
	for (int i = count; i > 0; i--) {
		size_t len;
		const char *s = duk_safe_to_lstring(ctx, -i, &len);
		memcpy(buf + at, s, len);
		at += len;
	}
	duk_pop_n(ctx, count);
	push(ctx, JS_NewStringLen(ctx->qc, buf, at));
	free(buf);
}

duk_bool_t duk_strict_equals(duk_context *ctx, duk_idx_t a, duk_idx_t b)
{
	if (slot_at(ctx, a) == NULL || slot_at(ctx, b) == NULL) return 0;
	return JS_IsStrictEqual(ctx->qc, val(ctx, a), val(ctx, b));
}

/* ---- properties ------------------------------------------------------ */

static bool private_key(duk_context *ctx, JSAtom a) { return a == ctx->heap->private_atom; }

/* Notes a private pointer in our object's data too (for its finalizer). */
static void note_private(duk_context *ctx, JSValueConst obj, JSAtom a, JSValueConst v)
{
	if (!private_key(ctx, a)) return;
	struct objdata *d = JS_GetOpaque(obj, ctx->heap->obj_class);
	if (d == NULL) {
		if (JS_VALUE_GET_PTR(obj) == JS_VALUE_GET_PTR(ctx->global) && JS_IsObject(obj)) {
			double p = 0;
			if (JS_IsNumber(v)) JS_ToFloat64(ctx->qc, &p, v);
			ctx->global_priv = (void *)(uintptr_t)p;
		}
		return;
	}
	double p = 0;
	if (JS_IsNumber(v)) JS_ToFloat64(ctx->qc, &p, v);
	d->priv = (void *)(uintptr_t)p;
}

static duk_bool_t get_atom(duk_context *ctx, duk_idx_t obj_idx, JSAtom a)
{
	JSValueConst obj = val(ctx, obj_idx);
	JSValue v;
	if (JS_IsUndefined(obj) || JS_IsNull(obj)) {
		v = JS_UNDEFINED;
	} else {
		v = JS_GetProperty(ctx->qc, obj, a);
		if (JS_IsException(v)) { JS_FreeAtom(ctx->qc, a); rethrow(ctx); }
	}
	JS_FreeAtom(ctx->qc, a);
	bool found = !JS_IsUndefined(v);
	push(ctx, v);
	return found;
}

static JSAtom atom_of_value(duk_context *ctx, JSValueConst k)
{
	JSAtom a = JS_ValueToAtom(ctx->qc, k);
	if (a == JS_ATOM_NULL) rethrow(ctx);
	return a;
}

duk_bool_t duk_get_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int at = abs_index(ctx, obj_idx);
	JSAtom a = atom_of_value(ctx, val(ctx, -1));
	duk_pop(ctx);
	return get_atom(ctx, at - ctx->bottom, a);
}

duk_bool_t duk_get_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	int at = abs_index(ctx, obj_idx);
	return get_atom(ctx, at - ctx->bottom, key_atom(ctx, key, strlen(key)));
}

duk_bool_t duk_get_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t i)
{
	int at = abs_index(ctx, obj_idx);
	return get_atom(ctx, at - ctx->bottom, JS_NewAtomUInt32(ctx->qc, i));
}

duk_bool_t duk_get_global_string(duk_context *ctx, const char *key)
{
	JSAtom a = key_atom(ctx, key, strlen(key));
	JSValue v = JS_GetProperty(ctx->qc, ctx->global, a);
	JS_FreeAtom(ctx->qc, a);
	if (JS_IsException(v)) rethrow(ctx);
	bool found = !JS_IsUndefined(v);
	push(ctx, v);
	return found;
}

/* obj[a] = top (popped). */
static duk_bool_t put_atom(duk_context *ctx, int at, JSAtom a)
{
	JSValueConst obj = ctx->stk[at].v;
	JSValue v = pop_value(ctx);
	if (!JS_IsObject(obj)) { JS_FreeValue(ctx->qc, v); JS_FreeAtom(ctx->qc, a); return 0; }
	note_private(ctx, obj, a, v);
	int r = JS_SetProperty(ctx->qc, obj, a, v);
	JS_FreeAtom(ctx->qc, a);
	if (r < 0) rethrow(ctx);
	return 1;
}

duk_bool_t duk_put_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int at = abs_index(ctx, obj_idx);
	JSAtom a = atom_of_value(ctx, val(ctx, -2));
	duk_remove(ctx, -2);
	if (at < 0) { duk_pop(ctx); JS_FreeAtom(ctx->qc, a); return 0; }
	return put_atom(ctx, at, a);
}

duk_bool_t duk_put_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	int at = abs_index(ctx, obj_idx);
	JSAtom a = key_atom(ctx, key, strlen(key));
	if (at < 0) { duk_pop(ctx); JS_FreeAtom(ctx->qc, a); return 0; }
	return put_atom(ctx, at, a);
}

duk_bool_t duk_put_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t i)
{
	int at = abs_index(ctx, obj_idx);
	JSAtom a = JS_NewAtomUInt32(ctx->qc, i);
	if (at < 0) { duk_pop(ctx); JS_FreeAtom(ctx->qc, a); return 0; }
	return put_atom(ctx, at, a);
}

duk_bool_t duk_put_global_string(duk_context *ctx, const char *key)
{
	JSAtom a = key_atom(ctx, key, strlen(key));
	JSValue v = pop_value(ctx);
	int r = JS_SetProperty(ctx->qc, ctx->global, a, v);
	JS_FreeAtom(ctx->qc, a);
	if (r < 0) rethrow(ctx);
	return 1;
}

static duk_bool_t del_atom(duk_context *ctx, duk_idx_t obj_idx, JSAtom a)
{
	JSValueConst obj = val(ctx, obj_idx);
	int r = 0;
	if (JS_IsObject(obj)) r = JS_DeleteProperty(ctx->qc, obj, a, 0);
	JS_FreeAtom(ctx->qc, a);
	if (r < 0) { JS_FreeValue(ctx->qc, JS_GetException(ctx->qc)); r = 0; }
	return r;
}

duk_bool_t duk_del_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int at = abs_index(ctx, obj_idx);
	JSAtom a = atom_of_value(ctx, val(ctx, -1));
	duk_pop(ctx);
	return del_atom(ctx, at - ctx->bottom, a);
}

duk_bool_t duk_del_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	return del_atom(ctx, obj_idx, key_atom(ctx, key, strlen(key)));
}

duk_bool_t duk_del_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t i)
{
	return del_atom(ctx, obj_idx, JS_NewAtomUInt32(ctx->qc, i));
}

duk_bool_t duk_has_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int at = abs_index(ctx, obj_idx);
	JSAtom a = atom_of_value(ctx, val(ctx, -1));
	duk_pop(ctx);
	JSValueConst obj = at < 0 ? JS_UNDEFINED : ctx->stk[at].v;
	int r = JS_IsObject(obj) ? JS_HasProperty(ctx->qc, obj, a) : 0;
	JS_FreeAtom(ctx->qc, a);
	return r > 0;
}

void duk_def_prop(duk_context *ctx, duk_idx_t obj_idx, duk_uint_t flags)
{
	int at = abs_index(ctx, obj_idx);
	int n = 1 + ((flags & DUK_DEFPROP_HAVE_VALUE) ? 1 : 0) + ((flags & DUK_DEFPROP_HAVE_GETTER) ? 1 : 0) +
		((flags & DUK_DEFPROP_HAVE_SETTER) ? 1 : 0);
	JSValue value = JS_UNDEFINED, getter = JS_UNDEFINED, setter = JS_UNDEFINED;
	int qflags = 0;
	if (flags & DUK_DEFPROP_HAVE_SETTER) setter = pop_value(ctx);
	if (flags & DUK_DEFPROP_HAVE_GETTER) getter = pop_value(ctx);
	if (flags & DUK_DEFPROP_HAVE_VALUE) value = pop_value(ctx);
	JSAtom a = atom_of_value(ctx, val(ctx, -1));
	duk_pop(ctx);
	(void)n;
	if (flags & DUK_DEFPROP_HAVE_WRITABLE) qflags |= JS_PROP_HAS_WRITABLE | ((flags & DUK_DEFPROP_WRITABLE) ? JS_PROP_WRITABLE : 0);
	if (flags & DUK_DEFPROP_HAVE_ENUMERABLE) qflags |= JS_PROP_HAS_ENUMERABLE | ((flags & DUK_DEFPROP_ENUMERABLE) ? JS_PROP_ENUMERABLE : 0);
	/* (The bindings' methods and accessors stay configurable, and methods writable, as in browsers:
	 * scripts, ossys.js among them, replace and wrap them. The bindings ask for neither.) */
	qflags |= JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE;
	if ((flags & DUK_DEFPROP_HAVE_VALUE) && JS_IsFunction(ctx->qc, value)) qflags |= JS_PROP_HAS_WRITABLE | JS_PROP_WRITABLE;
	if (flags & DUK_DEFPROP_HAVE_VALUE) qflags |= JS_PROP_HAS_VALUE;
	if (flags & DUK_DEFPROP_HAVE_GETTER) qflags |= JS_PROP_HAS_GET;
	if (flags & DUK_DEFPROP_HAVE_SETTER) qflags |= JS_PROP_HAS_SET;
	JSValueConst obj = at < 0 ? JS_UNDEFINED : ctx->stk[at].v;
	int r = 0;
	if (JS_IsObject(obj)) {
		if (flags & DUK_DEFPROP_HAVE_VALUE) note_private(ctx, obj, a, value);
		r = JS_DefineProperty(ctx->qc, obj, a, value, getter, setter, qflags);
	}
	JS_FreeValue(ctx->qc, value);
	JS_FreeValue(ctx->qc, getter);
	JS_FreeValue(ctx->qc, setter);
	JS_FreeAtom(ctx->qc, a);
	if (r < 0) rethrow(ctx);
}

void duk_get_prototype(duk_context *ctx, duk_idx_t idx)
{
	JSValueConst v = val(ctx, idx);
	if (!JS_IsObject(v)) { push(ctx, JS_UNDEFINED); return; }
	JSValue p = JS_GetPrototype(ctx->qc, v);
	if (JS_IsException(p)) rethrow(ctx);
	push(ctx, JS_IsNull(p) ? JS_UNDEFINED : p);
}

/* The finalizer an object of ours has, or its prototypes have. */
static duk_c_function finalizer_of(duk_context *ctx, JSValueConst start)
{
	JSValue p = JS_DupValue(ctx->qc, start);
	duk_c_function fin = NULL;
	for (int i = 0; i < 64 && JS_IsObject(p) && fin == NULL; i++) {
		struct objdata *d = JS_GetOpaque(p, ctx->heap->obj_class);
		if (d != NULL && d->fin != NULL) fin = d->fin;
		JSValue q = JS_GetPrototype(ctx->qc, p);
		JS_FreeValue(ctx->qc, p);
		p = JS_IsException(q) ? JS_UNDEFINED : q;
	}
	JS_FreeValue(ctx->qc, p);
	return fin;
}

void duk_set_prototype(duk_context *ctx, duk_idx_t idx)
{
	int at = abs_index(ctx, idx);
	JSValue proto = pop_value(ctx);
	JSValueConst obj = at < 0 ? JS_UNDEFINED : ctx->stk[at].v;
	if (JS_IsObject(obj)) {
		if (JS_SetPrototype(ctx->qc, obj, JS_IsUndefined(proto) ? JS_NULL : proto) < 0) {
			JS_FreeValue(ctx->qc, proto);
			rethrow(ctx);
		}
		struct objdata *d = JS_GetOpaque(obj, ctx->heap->obj_class);
		if (d != NULL && JS_IsObject(proto))
			d->fin = finalizer_of(ctx, proto);
	}
	JS_FreeValue(ctx->qc, proto);
}

void duk_set_finalizer(duk_context *ctx, duk_idx_t idx)
{
	JSValueConst fn = val(ctx, -1);
	duk_c_function c = (JS_IsObject(fn) && JS_VALUE_GET_PTR(fn) == ctx->last_cfn_obj) ? ctx->last_cfn : NULL;
	struct objdata *d = JS_GetOpaque(val(ctx, idx), ctx->heap->obj_class);
	if (d != NULL) d->fin = c;
	duk_pop(ctx);
}

/* ---- the global object ----------------------------------------------- */

void duk_set_global_object(duk_context *ctx)
{
	JSValue w = pop_value(ctx);
	JSContext *qc = ctx->qc;
	if (!JS_IsObject(w)) { JS_FreeValue(qc, w); return; }
	/* QuickJS's global object stays; it takes on what the new one has: its prototype (Window's),
	 * its own properties, and its private pointer and finalizer. */
	JSPropertyEnum *tab = NULL;
	uint32_t len = 0;
	if (JS_GetOwnPropertyNames(qc, &tab, &len, w, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) == 0) {
		for (uint32_t i = 0; i < len; i++) {
			JSValue v = JS_GetProperty(qc, w, tab[i].atom);
			if (JS_IsException(v)) { JS_FreeValue(qc, JS_GetException(qc)); continue; }
			JS_DefinePropertyValue(qc, ctx->global, tab[i].atom, v, JS_PROP_C_W_E);
		}
		JS_FreePropertyEnum(qc, tab, len);
	}
	JSValue proto = JS_GetPrototype(qc, w);
	if (JS_IsObject(proto)) JS_SetPrototype(qc, ctx->global, proto);
	JS_FreeValue(qc, proto);
	struct objdata *d = JS_GetOpaque(w, ctx->heap->obj_class);
	if (d != NULL) {
		ctx->global_priv = d->priv;
		ctx->global_fin = d->fin;
		d->fin = NULL;
		d->priv = NULL;
	}
	JS_FreeValue(qc, w);
}

/* ---- calls ----------------------------------------------------------- */

static void report_exception(duk_context *ctx, JSValueConst e, const char *prefix);
static void report_rejections(void);

/* QuickJS measures its stack from where it is entered, and allows it so much below that; NetSurf
 * enters it from different depths of its own stack, which in WebAssembly lies low in memory (the
 * room left below is never more than the address itself). */
static void enter_stack(JSRuntime *rt)
{
	volatile char here;
	uintptr_t at = (uintptr_t)&here;
	size_t room = at > 64 * 1024 ? at - 64 * 1024 : at / 2;
	JS_SetMaxStackSize(rt, room > 384 * 1024 ? 384 * 1024 : room);
	JS_UpdateStackTop(rt);

}

void duk_quickjs_prepare(duk_context *ctx)
{
	if (running == 0) enter_stack(ctx->heap->rt);
}

static void forget_rejection(JSContext *qc, JSValueConst promise);

void duk_quickjs_run_jobs(duk_context *ctx)
{
	struct heap *h = ctx->heap;
	/* (Jobs are the runtime's, any page's: run when no script of any page is running.) */
	if (running > 0) return;
	js_enter(ctx);
	for (int n = 0; n < 100000 && JS_IsJobPending(h->rt); n++) {
		JSContext *jc = NULL;
		if (JS_ExecutePendingJob(h->rt, &jc) < 0 && jc != NULL) {
			JSValue e = JS_GetException(jc);
			duk_context *jctx = JS_GetContextOpaque(jc);
			if (jctx != NULL) report_exception(jctx, e, "Uncaught ");
			JS_FreeValue(jc, e);
		}
	}
	js_leave(h);
	report_rejections();
	run_pending(h);
}

/* Calls fn(this, args) from the stack: [fn this? args...] -> result. Returns false with QuickJS's
 * exception pending. */
static bool call_on_stack(duk_context *ctx, duk_idx_t nargs, bool method, JSValue *out)
{
	int nvals = nargs + (method ? 2 : 1);
	if (duk_get_top(ctx) < nvals) { *out = make_error(ctx, DUK_ERR_TYPE_ERROR, "not enough values on the stack"); JS_Throw(ctx->qc, *out); *out = JS_EXCEPTION; return false; }
	int base = ctx->top - nvals;
	JSValueConst fn = ctx->stk[base].v;
	JSValueConst this_val = method ? ctx->stk[base + 1].v : JS_UNDEFINED;
	JSValueConst *argv = alloca((nargs > 0 ? nargs : 1) * sizeof(JSValueConst));
	for (int i = 0; i < nargs; i++) argv[i] = ctx->stk[base + (method ? 2 : 1) + i].v;
	JSValue r;
	/* (QuickJS measures its stack from where it was entered first; NetSurf enters it from
	 * different depths of its own stack: measure from here.) */
	js_enter(ctx);
	char timed[160];
	uint64_t since = wz_clock();
	if (JS_VALUE_GET_TAG(fn) == JS_TAG_FUNCTION_BYTECODE || JS_VALUE_GET_TAG(fn) == JS_TAG_MODULE) {
		/* Compiled source (duk_pcompile): run it as a script; its completion value is the result. */
		bool module = JS_VALUE_GET_TAG(fn) == JS_TAG_MODULE;
		wz_running(timed, sizeof timed);
		r = JS_EvalFunction(ctx->qc, JS_DupValue(ctx->qc, fn));
		/* (A module's evaluation is a promise: one that failed at once is thrown, as a script's
		 * error is, not left as a rejection.) */
		if (module && !JS_IsException(r) && JS_PromiseState(ctx->qc, r) == JS_PROMISE_REJECTED) {
			JSValue reason = JS_PromiseResult(ctx->qc, r);
			forget_rejection(ctx->qc, r);
			JS_FreeValue(ctx->qc, r);
			JS_Throw(ctx->qc, reason);
			r = JS_EXCEPTION;
		}
		wz_timed("run", timed, since);
	} else {
		r = JS_Call(ctx->qc, fn, this_val, nargs, argv);
	}
	js_leave(ctx->heap);
	while (ctx->top > base) release(ctx, &ctx->stk[--ctx->top]);
	*out = r;
	return !JS_IsException(r);
}

void duk_call(duk_context *ctx, duk_idx_t nargs)
{
	JSValue r;
	if (!call_on_stack(ctx, nargs, false, &r)) rethrow(ctx);
	push(ctx, r);
}

static duk_int_t pcall(duk_context *ctx, duk_idx_t nargs, bool method)
{
	JSValue r;
	bool ok = call_on_stack(ctx, nargs, method, &r);
	push(ctx, ok ? r : JS_GetException(ctx->qc));
	duk_quickjs_run_jobs(ctx);
	return ok ? DUK_EXEC_SUCCESS : DUK_EXEC_ERROR;
}

duk_int_t duk_pcall(duk_context *ctx, duk_idx_t nargs) { return pcall(ctx, nargs, false); }
duk_int_t duk_pcall_method(duk_context *ctx, duk_idx_t nargs) { return pcall(ctx, nargs, true); }

duk_int_t duk_safe_call(duk_context *ctx, duk_safe_call_function func, void *udata, duk_idx_t nargs, duk_idx_t nrets)
{
	struct catcher c;
	int base = ctx->top - nargs;
	duk_int_t rc = DUK_EXEC_SUCCESS;
	duk_ret_t got = 0;
	if (base < ctx->bottom) base = ctx->bottom;
	c.prev = ctx->catch;
	ctx->catch = &c;
	if (setjmp(c.jb) == 0) {
		got = func(ctx, udata);
		ctx->catch = c.prev;
		if (got < 0) {
			while (ctx->top > base) release(ctx, &ctx->stk[--ctx->top]);
			push(ctx, make_error(ctx, -got, "error"));
			rc = DUK_EXEC_ERROR;
		} else {
			/* The top `got` values are the results: they go down to base. */
			int have = got > ctx->top - base ? ctx->top - base : got;
			int keep = have < nrets ? have : nrets;
			JSValue *res = alloca((keep > 0 ? keep : 1) * sizeof(JSValue));
			for (int i = 0; i < keep; i++) {
				struct slot *sl = &ctx->stk[ctx->top - have + i];
				res[i] = sl->v;
				sl->v = JS_UNDEFINED;
			}
			while (ctx->top > base) release(ctx, &ctx->stk[--ctx->top]);
			for (int i = 0; i < keep; i++) push(ctx, res[i]);
		}
	} else {
		ctx->catch = c.prev;
		while (ctx->top > base) release(ctx, &ctx->stk[--ctx->top]);
		push(ctx, ctx->error);
		ctx->error = JS_UNDEFINED;
		rc = DUK_EXEC_ERROR;
	}
	while (ctx->top < base + nrets) push(ctx, JS_UNDEFINED);
	while (ctx->top > base + nrets) release(ctx, &ctx->stk[--ctx->top]);
	return rc;
}

static void wz_script(const char *name, const char *src, size_t len); /* (webzdiag.c) */

/* [source? filename] -> compiled code or an error. */
static duk_int_t compile(duk_context *ctx, duk_uint_t flags, const char *src, size_t len)
{
	size_t flen = 0;
	const char *fname = duk_safe_to_lstring(ctx, -1, &flen);
	char *name = strndup(fname ? fname : "input", flen);
	JSValue r;
	if (running == 0) enter_stack(ctx->heap->rt);
	wz_script(name, src, len);
	uint64_t since = wz_clock();
	if (flags & DUK_COMPILE_FUNCTION) {
		/* A function's source, "function (...) {...}": evaluated in parentheses, it is the function. */
		char *wrapped = malloc(len + 3);
		wrapped[0] = '(';
		memcpy(wrapped + 1, src, len);
		wrapped[len + 1] = ')';
		wrapped[len + 2] = 0;
		r = JS_Eval(ctx->qc, wrapped, len + 2, name, JS_EVAL_TYPE_GLOBAL);
		free(wrapped);
	} else {
		/* (JS_Eval wants a NUL at the end.) */
		char *copy = malloc(len + 1);
		memcpy(copy, src, len);
		copy[len] = 0;
		/* (A name "module:<URL>" is a module script's: html/script.c. Its imports are loaded as
		 * it is compiled, by the URL, which names it.) */
		bool module = strncmp(name, "module:", 7) == 0;
		r = JS_Eval(ctx->qc, copy, len, module ? name + 7 : name, (module ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL) | JS_EVAL_FLAG_COMPILE_ONLY);
		free(copy);
	}
	wz_timed("compile", name, since);
	free(name);
	duk_pop(ctx);
	if (JS_IsException(r)) {
		push(ctx, JS_GetException(ctx->qc));
		return DUK_EXEC_ERROR;
	}
	push(ctx, r);
	return DUK_EXEC_SUCCESS;
}

duk_int_t duk_pcompile_lstring_filename(duk_context *ctx, duk_uint_t flags, const char *src, duk_size_t len)
{
	return compile(ctx, flags, src, len);
}

duk_int_t duk_load_bytecode(duk_context *ctx, const unsigned char *buf, duk_size_t len)
{
	if (running == 0) enter_stack(ctx->heap->rt);
	JSValue r = JS_ReadObject(ctx->qc, buf, len, JS_READ_OBJ_BYTECODE);
	if (JS_IsException(r)) {
		push(ctx, JS_GetException(ctx->qc));
		return DUK_EXEC_ERROR;
	}
	push(ctx, r);
	return DUK_EXEC_SUCCESS;
}

duk_int_t duk_pcompile(duk_context *ctx, duk_uint_t flags)
{
	/* [source filename] */
	size_t len = 0;
	const char *s = duk_safe_to_lstring(ctx, -2, &len);
	char *copy = malloc(len + 1);
	memcpy(copy, s, len);
	copy[len] = 0;
	duk_remove(ctx, -2);
	duk_int_t r = compile(ctx, flags, copy, len);
	free(copy);
	return r;
}

/* ---- reporting ------------------------------------------------------- */

static void report_exception(duk_context *ctx, JSValueConst e, const char *prefix)
{
	const char *msg = JS_ToCString(ctx->qc, e);
	const char *stack = NULL;
	JSValue st = JS_UNDEFINED;
	if (JS_IsError(e)) {
		st = JS_GetPropertyStr(ctx->qc, e, "stack");
		if (JS_IsString(st)) stack = JS_ToCString(ctx->qc, st);
	}
	char buf[2048];
	snprintf(buf, sizeof buf, "%s%s%s%s", prefix, msg ? msg : "(an error that cannot be shown)",
		 stack && *stack ? "\n" : "", stack ? stack : "");
	if (ctx->heap->report) ctx->heap->report(ctx, buf);
	else fprintf(stderr, "%s\n", buf);
	if (msg) JS_FreeCString(ctx->qc, msg);
	if (stack) JS_FreeCString(ctx->qc, stack);
	JS_FreeValue(ctx->qc, st);
}

/* Rejections nobody handled yet: reported once the jobs are done, unless handled by then. */
struct rejected { JSContext *qc; JSValue promise, reason; };
static struct rejected *rejected;
static size_t nrejected, rejected_cap;

static void rejection(JSContext *qc, JSValueConst promise, JSValueConst reason, bool is_handled, void *opaque)
{
	(void)opaque;
	if (is_handled) {
		for (size_t i = 0; i < nrejected; i++)
			if (JS_VALUE_GET_PTR(rejected[i].promise) == JS_VALUE_GET_PTR(promise)) {
				JS_FreeValue(qc, rejected[i].promise);
				JS_FreeValue(qc, rejected[i].reason);
				rejected[i] = rejected[--nrejected];
				break;
			}
		return;
	}
	if (nrejected == rejected_cap) {
		rejected_cap = rejected_cap ? rejected_cap * 2 : 16;
		rejected = realloc(rejected, rejected_cap * sizeof *rejected);
	}
	rejected[nrejected++] = (struct rejected){ JS_DupContext(qc), JS_DupValue(qc, promise), JS_DupValue(qc, reason) };
}

static void forget_rejection(JSContext *qc, JSValueConst promise)
{
	for (size_t i = 0; i < nrejected; i++)
		if (JS_VALUE_GET_PTR(rejected[i].promise) == JS_VALUE_GET_PTR(promise)) {
			JS_FreeValue(qc, rejected[i].promise);
			JS_FreeValue(qc, rejected[i].reason);
			JS_FreeContext(rejected[i].qc);
			rejected[i] = rejected[--nrejected];
			return;
		}
}

static void report_rejections(void)
{
	while (nrejected > 0) {
		struct rejected r = rejected[--nrejected];
		duk_context *ctx = JS_GetContextOpaque(r.qc);
		if (ctx != NULL && !ctx->ended) {
			/* (The page's window hears of it first: __ossys.unhandled(promise, reason) says whether a listener
			 * of unhandledrejection called preventDefault.) */
			bool prevented = false;
			js_enter(ctx);
			JSValue g = JS_GetGlobalObject(r.qc);
			JSValue o = JS_GetPropertyStr(r.qc, g, "__ossys");
			JSValue f = JS_IsObject(o) ? JS_GetPropertyStr(r.qc, o, "unhandled") : JS_UNDEFINED;
			if (JS_IsFunction(r.qc, f)) {
				JSValue a[2] = { r.promise, r.reason };
				JSValue res = JS_Call(r.qc, f, o, 2, a);
				if (JS_IsException(res)) JS_FreeValue(r.qc, JS_GetException(r.qc));
				else prevented = JS_ToBool(r.qc, res) > 0;
				JS_FreeValue(r.qc, res);
			}
			JS_FreeValue(r.qc, f);
			JS_FreeValue(r.qc, o);
			JS_FreeValue(r.qc, g);
			js_leave(ctx->heap);
			if (!prevented) report_exception(ctx, r.reason, "Uncaught (in promise) ");
		}
		JS_FreeValue(r.qc, r.promise);
		JS_FreeValue(r.qc, r.reason);
		JS_FreeContext(r.qc);
	}
}

void duk_quickjs_set_reporter(duk_context *ctx, void (*report)(duk_context *ctx, const char *msg))
{
	ctx->heap->report = report;
}

JSContext *duk_quickjs_context(duk_context *ctx) { return ctx->qc; }
int duk_quickjs_depth(duk_context *ctx) { (void)ctx; return running; }
/* Whether a script of this context's own heap is running now (another frame's does not count). */
int duk_quickjs_running_here(duk_context *ctx) { return running > 0 && running_heap == ctx->heap; }
/* When the task under way began, now being the time where the interrupt handler first sees it. */
uint64_t duk_quickjs_task_start(uint64_t now)
{
	if (task_timed != task_count) { task_timed = task_count; task_began = now; }
	return task_began;
}
duk_context *duk_quickjs_incumbent(void) { return running_thread != NULL && !running_thread->ended ? running_thread : NULL; }
void duk_quickjs_push(duk_context *ctx, JSValue v) { push(ctx, v); }
JSValueConst duk_quickjs_value(duk_context *ctx, duk_idx_t idx) { return val(ctx, idx); }

/* ---- heaps, threads, finalizers --------------------------------------- */

static void queue(struct heap *h, duk_c_function fin, void *priv, duk_context *thread)
{
	if (h->npending == h->pending_cap) {
		h->pending_cap = h->pending_cap ? h->pending_cap * 2 : 64;
		h->pending = realloc(h->pending, h->pending_cap * sizeof *h->pending);
	}
	h->pending[h->npending++] = (struct pending){ fin, priv, thread };
}

/* One thing of a heap's less: a heap destroyed is freed with the last. */
static void heap_drop(struct heap *h)
{
	if (--h->live == 0 && h->dead) {
		free(h->pending);
		free(h);
	}
}

static void obj_finalizer(JSRuntime *rt, JSValueConst v)
{
	(void)rt;
	struct objdata *d = JS_GetOpaque(v, shared_obj_class);
	if (d == NULL) return;
	struct heap *h = d->heap;
	/* (A destroyed heap's finalizers have no thread left to run on: dropped, as they always were.) */
	if (!h->dead && d->fin != NULL && d->priv != NULL) queue(h, d->fin, d->priv, NULL);
	free(d);
	heap_drop(h);
}

static void thread_finalizer(JSRuntime *rt, JSValueConst v)
{
	(void)rt;
	duk_context *t = JS_GetOpaque(v, shared_thread_class);
	if (t == NULL) return;
	struct heap *h = t->heap;
	if (!h->dead) queue(h, NULL, NULL, t);
	heap_drop(h);
}

/* Calls a finalizer on a stand-in holding the object's private pointer. */
static void call_finalizer(duk_context *ctx, duk_c_function fin, void *priv)
{
	struct catcher c;
	int save_bottom = ctx->bottom, save_top = ctx->top;
	JSValue save_this = ctx->this_val;
	JSValue o = JS_NewObject(ctx->qc);
	JS_SetProperty(ctx->qc, o, ctx->heap->private_atom, JS_NewFloat64(ctx->qc, (double)(uintptr_t)priv));
	ctx->bottom = ctx->top;
	push(ctx, JS_DupValue(ctx->qc, o));
	ctx->this_val = o;
	c.prev = ctx->catch;
	ctx->catch = &c;
	if (setjmp(c.jb) == 0) {
		fin(ctx);
	} else {
		JS_FreeValue(ctx->qc, ctx->error);
		ctx->error = JS_UNDEFINED;
	}
	ctx->catch = c.prev;
	while (ctx->top > save_top) release(ctx, &ctx->stk[--ctx->top]);
	ctx->bottom = save_bottom;
	ctx->this_val = save_this;
	JS_FreeValue(ctx->qc, o);
}

static void end_thread(duk_context *t);

static void run_pending(struct heap *h)
{
	if (h->running_pending || running > 0 || h->dead) return;
	h->running_pending = true;
	while (h->npending > 0) {
		struct pending p = h->pending[--h->npending];
		if (p.thread != NULL) end_thread(p.thread);
		else call_finalizer(h->main, p.fin, p.priv);
	}
	h->running_pending = false;
}

static int interrupt(JSContext *qc, void *opaque);

static duk_context *new_thread(struct heap *h)
{
	duk_context *t = calloc(1, sizeof *t);
	t->heap = h;
	t->qc = JS_NewContext(h->rt);
	if (t->qc == NULL) { free(t); return NULL; }
	JS_SetContextOpaque(t->qc, t);
	t->global = JS_GetGlobalObject(t->qc);
	t->this_val = JS_UNDEFINED;
	t->error = JS_UNDEFINED;
	if (nthreads_by_id == threads_by_id_cap) {
		threads_by_id_cap = threads_by_id_cap ? threads_by_id_cap * 2 : 64;
		threads_by_id = realloc(threads_by_id, threads_by_id_cap * sizeof *threads_by_id);
	}
	t->id = nthreads_by_id++;
	threads_by_id[t->id] = t;
	return t;
}

static void free_stack(duk_context *t)
{
	while (t->top > 0) release(t, &t->stk[--t->top]);
	free(t->stk);
	t->stk = NULL;
	t->cap = t->bottom = 0;
}

static void end_thread(duk_context *t)
{
	if (t->ended) return;
	t->ended = true;
	for (duk_context **q = &t->heap->threads; *q != NULL; q = &(*q)->next)
		if (*q == t) { *q = t->next; break; }
	/* The global object's finalizer (the Window's), on the thread itself. */
	if (t->global_fin != NULL && t->global_priv != NULL) {
		duk_c_function fin = t->global_fin;
		t->global_fin = NULL;
		call_finalizer(t, fin, t->global_priv);
	}
	free_stack(t);
	/* (Its functions may still be held by another page's scripts: they throw, as its context knows it
	 * no longer.) */
	JS_SetContextOpaque(t->qc, NULL);
	threads_by_id[t->id] = NULL;
	for (size_t i = nrejected; i-- > 0;)
		if (rejected[i].qc == t->qc) {
			JS_FreeValue(t->qc, rejected[i].promise);
			JS_FreeValue(t->qc, rejected[i].reason);
			JS_FreeContext(rejected[i].qc);
			rejected[i] = rejected[--nrejected];
		}
	JS_FreeValue(t->qc, t->error);
	JS_FreeValue(t->qc, t->global);
	t->global = JS_UNDEFINED;
	JS_FreeContext(t->qc);
	JS_RunGC(t->heap->rt);
	free(t);
}

/* (WebDog diagnostics: the missing names and script errors' help; webzdiag.c) */
#include "webzdiag.c"

duk_context *duk_create_heap(duk_alloc_function a, duk_realloc_function r, duk_free_function f, void *udata, duk_fatal_function fatal_handler)
{
	(void)fatal_handler;
	if (shared_rt == NULL) {
		shared_rt = JS_NewRuntime();
		if (shared_rt == NULL) return NULL;
		/* (Scripts get the room the program's own stack leaves; QuickJS checks it in every call.) */
		JS_SetMaxStackSize(shared_rt, 384 * 1024);
		JS_NewClassID(shared_rt, &shared_obj_class);
		JS_NewClassID(shared_rt, &shared_thread_class);
		JS_NewClass(shared_rt, shared_obj_class, &(JSClassDef){ .class_name = "Object", .finalizer = obj_finalizer });
		JS_NewClass(shared_rt, shared_thread_class, &(JSClassDef){ .class_name = "Thread", .finalizer = thread_finalizer });
		JS_SetInterruptHandler(shared_rt, interrupt, NULL);
		wz_init(shared_rt);
		JS_SetHostPromiseRejectionTracker(shared_rt, rejection, NULL);
	}
	struct heap *h = calloc(1, sizeof *h);
	h->mf = (duk_memory_functions){ a, r, f, udata };
	h->rt = shared_rt;
	h->obj_class = shared_obj_class;
	h->thread_class = shared_thread_class;
	h->main = new_thread(h);
	if (h->main == NULL) { free(h); return NULL; }
	h->private_atom = hidden_of(h->main, PRIVATE_NAME, strlen(PRIVATE_NAME))->atom;
	return h->main;
}

void duk_destroy_heap(duk_context *ctx)
{
	struct heap *h = ctx->heap;
	run_pending(h);
	free_stack(h->main);
	JS_FreeValue(h->main->qc, h->main->error);
	JS_FreeValue(h->main->qc, h->main->global);
	h->main->global = JS_UNDEFINED;
	JS_RunGC(h->rt);
	run_pending(h);
	for (size_t i = 0; i < h->nhidden; i++) {
		JS_FreeAtom(h->main->qc, h->hidden[i].atom);
		JS_FreeValue(h->main->qc, h->hidden[i].sym);
		free(h->hidden[i].name);
	}
	free(h->hidden);
	JS_SetContextOpaque(h->main->qc, NULL);
	threads_by_id[h->main->id] = NULL;
	h->main->ended = true;
	JS_FreeContext(h->main->qc);
	free(h->main);
	h->main = NULL;
	/* (Finalizers that come now have only a pointer to free; with no thread left to run them on,
	 * they are dropped. What another page still holds of this heap's lives on, its functions
	 * throwing; the heap is freed with the last of it.) */
	h->dead = true;
	h->npending = 0;
	/* (A thread another page still holds: ended in place, its functions throwing.) */
	for (duk_context *t = h->threads; t != NULL; t = t->next) {
		t->ended = true;
		JS_SetContextOpaque(t->qc, NULL);
		threads_by_id[t->id] = NULL;
	}
	h->threads = NULL;
	h->live++;
	JS_RunGC(h->rt);
	for (int i = 0; i < 16; i++) if (h->spare[i]) { JS_FreeCStringRT(h->rt, h->spare[i]); h->spare[i] = NULL; }
	heap_drop(h);
}

void duk_get_memory_functions(duk_context *ctx, duk_memory_functions *out) { *out = ctx->heap->mf; }

duk_idx_t duk_push_thread(duk_context *ctx)
{
	duk_context *t = new_thread(ctx->heap);
	if (t == NULL) duk_error(ctx, DUK_ERR_ERROR, "cannot make a thread");
	JSValue o = JS_NewObjectClass(ctx->qc, ctx->heap->thread_class);
	JS_SetOpaque(o, t);
	ctx->heap->live++;
	t->next = ctx->heap->threads;
	ctx->heap->threads = t;
	push(ctx, o);
	return duk_get_top(ctx) - 1;
}

duk_context *duk_require_context(duk_context *ctx, duk_idx_t idx)
{
	duk_context *t = JS_GetOpaque(val(ctx, idx), ctx->heap->thread_class);
	if (t == NULL) duk_type_error(ctx, "thread required");
	return t;
}

void duk_gc(duk_context *ctx, duk_uint_t flags)
{
	(void)flags;
	if (running > 0) return;
	JS_RunGC(ctx->heap->rt);
	run_pending(ctx->heap);
}

/* NetSurf's timeout (dukky.c): a script running longer than it allows is stopped. */
extern duk_bool_t dukky_check_timeout(void *udata);

static int interrupt(JSContext *qc, void *opaque)
{
	struct heap *h = running_heap;
	(void)qc;
	(void)opaque;
	return h != NULL && dukky_check_timeout(h->mf.udata) ? 1 : 0;
}
