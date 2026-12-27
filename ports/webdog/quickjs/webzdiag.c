/* Diagnostics for what pages need that WebDog lacks (included by duk_quickjs.c). With WEBDOG_MISSING=1 in the
 * environment, each property a page reads from the window or from a DOM object and does not find is written to
 * the log (standard error, WEBDOG_LOG) once for each page and name, as "missing: window.IntersectionObserver" or
 * "missing: Element.prototype.animate". With it unset the hook is not installed and a read that finds nothing
 * costs one test of a null pointer more than it did. */

#include <string.h>
#include <time.h>

#define WZ_BUCKETS 512

struct wz_seen { struct wz_seen *next; JSContext *ctx; char name[]; };
static struct wz_seen *wz_table[WZ_BUCKETS];
static int wz_busy;

static unsigned wz_hash(const void *c, const char *s)
{
	unsigned h = (unsigned)(uintptr_t)c * 2654435761u;
	while (*s != '\0') h = h * 31 + (unsigned char)*s++;
	return h % WZ_BUCKETS;
}

/* A property name that is a string and not one every probe of every library asks for. */
static void wz_missing(JSContext *ctx, JSValueConst obj, JSAtom atom)
{
	if (wz_busy || JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT) return;
	wz_busy = 1;
	/* (What the engine's own scripts, ossys.js and intl.js, look for is not what the page asked.) */
	JSAtom from = JS_GetScriptOrModuleName(ctx, 0);
	if (from != 0) {
		const char *file = JS_AtomToCString(ctx, from);
		int own = file != NULL && (strcmp(file, "ossys.js") == 0 || strcmp(file, "intl.js") == 0);
		if (file != NULL) JS_FreeCString(ctx, file);
		JS_FreeAtom(ctx, from);
		if (own) { wz_busy = 0; return; }
	}
	JSValue key = JS_AtomToValue(ctx, atom);
	const char *prop = JS_IsString(key) ? JS_ToCString(ctx, key) : NULL;
	if (prop != NULL && prop[0] != '\0' && !(prop[0] >= '0' && prop[0] <= '9') && strcmp(prop, "then") != 0 &&
	    strcmp(prop, "toJSON") != 0 && strcmp(prop, "$$typeof") != 0 && strcmp(prop, "__esModule") != 0 &&
	    strcmp(prop, "constructor") != 0 && strcmp(prop, "null") != 0 && strcmp(prop, "__proto__") != 0) {
		char recv[96] = "";
		JSValue g = JS_GetGlobalObject(ctx);
		if (JS_VALUE_GET_PTR(g) == JS_VALUE_GET_PTR(obj)) {
			strcpy(recv, "window");
		} else if (JS_GetClassID(obj) == shared_obj_class) {
			JSValue c = JS_GetPropertyStr(ctx, obj, "constructor");
			if (JS_IsObject(c)) {
				JSValue n = JS_GetPropertyStr(ctx, c, "name");
				const char *name = JS_IsString(n) ? JS_ToCString(ctx, n) : NULL;
				if (name != NULL && name[0] != '\0') snprintf(recv, sizeof recv, "%.60s.prototype", name);
				if (name != NULL) JS_FreeCString(ctx, name);
				JS_FreeValue(ctx, n);
			}
			JS_FreeValue(ctx, c);
		}
		JS_FreeValue(ctx, g);
		if (recv[0] != '\0') {
			char line[200];
			snprintf(line, sizeof line, "%s.%.90s", recv, prop);
			unsigned h = wz_hash(ctx, line);
			struct wz_seen *s;
			for (s = wz_table[h]; s != NULL; s = s->next)
				if (s->ctx == ctx && strcmp(s->name, line) == 0) break;
			if (s == NULL) {
				s = malloc(sizeof *s + strlen(line) + 1);
				if (s != NULL) {
					s->ctx = ctx;
					strcpy(s->name, line);
					s->next = wz_table[h];
					wz_table[h] = s;
					fprintf(stderr, "missing: %s\n", line);
				}
			}
		}
	}
	if (prop != NULL) JS_FreeCString(ctx, prop);
	JS_FreeValue(ctx, key);
	wz_busy = 0;
}

/* With WEBDOG_TRACE=1 in the environment, what a page does that a browser's developer tools would show and the page
 * itself may hide is written to the log as "trace: ..." lines: every value thrown, caught or not (an error's name and
 * message, else the value's type, with where it was thrown: a page that swallows its errors in try/catch still shows
 * them; the same one from the same place once, 4000 at most), every script compiled (its name and length; with
 * WEBDOG_TRACE=2 its source too, between "trace-source <name>" and "trace-source-end"), and, from ossys.js, which
 * reads N.trace: fetch and XMLHttpRequest requests and their status, messages posted between windows (origins
 * only), timers that wait 100 ms or more, workers made, listeners added, navigations, observers made, cookie names.
 * WEBDOG_TRACE=3 adds what the platform's attributes and methods a response's handlers and a polling timer use;
 * WEBDOG_TRACE=4 what eval and the Function constructor are given and responses' bodies. A worker's lines come through
 * its console. Unset, nothing is installed and nothing costs more. */
static int wz_trace, wz_thrown;

static void wz_line(const char *what, const char *a, const char *b)
{
	fprintf(stderr, "trace: %s %s%s%s\n", what, a, b != NULL ? " " : "", b != NULL ? b : "");
}

static void wz_throw(JSContext *ctx, JSValueConst obj)
{
	if (wz_busy || wz_thrown >= 4000) return;
	wz_busy = 1;
	char what[300] = "", where[300] = "";
	if (JS_IsError(obj)) {
		JSValue n = JS_GetPropertyStr(ctx, obj, "name"), m = JS_GetPropertyStr(ctx, obj, "message");
		const char *ns = JS_IsString(n) ? JS_ToCString(ctx, n) : NULL, *ms = JS_IsString(m) ? JS_ToCString(ctx, m) : NULL;
		snprintf(what, sizeof what, "%.60s: %.200s", ns != NULL ? ns : "Error", ms != NULL ? ms : "");
		if (ns != NULL) JS_FreeCString(ctx, ns);
		if (ms != NULL) JS_FreeCString(ctx, ms);
		JS_FreeValue(ctx, n);
		JS_FreeValue(ctx, m);
	} else if (JS_IsObject(obj)) {
		snprintf(what, sizeof what, "(an object that is not an Error)");
	} else {
		const char *v = JS_ToCString(ctx, obj);
		snprintf(what, sizeof what, "(a value) %.200s", v != NULL ? v : "?");
		if (v != NULL) JS_FreeCString(ctx, v);
	}
	/* (Where: the first two frames of a stack made here, which is where the value was thrown.) */
	JSValue e = JS_NewError(ctx);
	JSValue st = JS_IsException(e) ? JS_UNDEFINED : JS_GetPropertyStr(ctx, e, "stack");
	const char *sts = JS_IsString(st) ? JS_ToCString(ctx, st) : NULL;
	if (sts != NULL) {
		size_t o = 0;
		int lines = 0;
		for (const char *c = sts; *c != '\0' && o + 1 < sizeof where && lines < 2; c++) {
			if (*c == '\n') { lines++; if (lines < 2) where[o++] = ' '; continue; }
			if (*c == ' ' && (o == 0 || where[o - 1] == ' ')) continue;
			where[o++] = *c;
		}
		where[o] = '\0';
		JS_FreeCString(ctx, sts);
	}
	JS_FreeValue(ctx, st);
	JS_FreeValue(ctx, e);
	/* (Once for each page, value and place.) */
	char line[620];
	snprintf(line, sizeof line, "throw %s | %s", what, where);
	unsigned h = wz_hash(ctx, line);
	struct wz_seen *s;
	for (s = wz_table[h]; s != NULL; s = s->next)
		if (s->ctx == ctx && strcmp(s->name, line) == 0) break;
	if (s == NULL && (s = malloc(sizeof *s + strlen(line) + 1)) != NULL) {
		s->ctx = ctx;
		strcpy(s->name, line);
		s->next = wz_table[h];
		wz_table[h] = s;
		wz_thrown++;
		fprintf(stderr, "trace: %s\n", line);
	}
	wz_busy = 0;
}

/* Scripts' time (with WEBDOG_TRACE; the clock is not read otherwise). "trace: script-time compile <name> <ms> ms" for
 * each script compiled and "trace: script-time run <name> <ms> ms" for each run, the name being the script last
 * compiled before the run began (a script is compiled and then run); "trace: task <ms> ms" for each task (an
 * outermost call into JavaScript: a script, a timer, an event's listeners, a response) of 20 ms or more. Each line
 * ends with the whole time in script so far, "(<ms> ms of script in <n> tasks)", so the script time between any two
 * lines of the log is the difference; duk_quickjs_script_ms gives the same figure to ossys.js. Times are by the
 * clock on the wall: on a busy machine they are longer than the work. */
static uint64_t wz_task_since, wz_script_us, wz_tasks;
static char wz_compiled[160];

static uint64_t wz_clock(void)
{
	struct timespec t;
	if (!wz_trace || clock_gettime(CLOCK_MONOTONIC, &t) != 0) return 0;
	return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static void wz_task(int begins)
{
	if (!wz_trace) return;
	if (begins) { wz_task_since = wz_clock(); return; }
	uint64_t us = wz_clock() - wz_task_since;
	wz_script_us += us;
	wz_tasks++;
	if (us >= 20000) fprintf(stderr, "trace: task %llu ms (%llu ms of script in %llu tasks)\n", (unsigned long long)(us / 1000),
		(unsigned long long)(wz_script_us / 1000), (unsigned long long)wz_tasks);
}

/* The script about to run: the one last compiled. */
static void wz_running(char *name, size_t size)
{
	if (wz_trace) snprintf(name, size, "%s", wz_compiled);
}

static void wz_timed(const char *what, const char *name, uint64_t since)
{
	if (!wz_trace) return;
	uint64_t now = wz_clock();
	if (what[0] == 'c') snprintf(wz_compiled, sizeof wz_compiled, "%s", name);
	fprintf(stderr, "trace: script-time %s %s %llu ms (%llu ms of script in %llu tasks)\n", what, name, (unsigned long long)((now - since) / 1000),
		(unsigned long long)((wz_script_us + (running > 0 ? now - wz_task_since : 0)) / 1000), (unsigned long long)wz_tasks);
}

/* The time in script so far, in milliseconds (0 without WEBDOG_TRACE). */
double duk_quickjs_script_ms(void)
{
	if (!wz_trace) return 0;
	return (double)(wz_script_us + (running > 0 ? wz_clock() - wz_task_since : 0)) / 1000;
}

/* A script about to be compiled (duk_quickjs.c's compile). */
static void wz_script(const char *name, const char *src, size_t len)
{
	if (!wz_trace) return;
	char n[40];
	snprintf(n, sizeof n, "%zu bytes", len);
	wz_line("script", name, n);
	if (wz_trace > 1) fprintf(stderr, "trace-source %s\n%.*s\ntrace-source-end\n", name, (int)len, src);
}

static void wz_init(JSRuntime *rt)
{
	const char *e = getenv("WEBDOG_MISSING");
	if (e != NULL && e[0] != '\0' && e[0] != '0') JS_SetMissingCallback(rt, wz_missing);
	e = getenv("WEBDOG_TRACE");
	if (e != NULL && e[0] > '0' && e[0] <= '9') {
		wz_trace = e[0] - '0';
		JS_SetThrowCallback(rt, wz_throw);
	}
}

#ifdef WEBDOG_VALIDATE
/* Debug: libdom's checks of its events (patches/libdom-zzzvalidate.patch) call this when one fails: what was
 * wrong and the stack of the script that was running, then the program stops. */
void webdog_validate_fail(const char *what, const void *p)
{
	fprintf(stderr, "validate: %s (%p)\n", what, p);
	if (running_thread != NULL && !running_thread->ended) {
		JSContext *c = running_thread->qc;
		JSValue r = JS_Eval(c, "new Error().stack", 17, "<validate>", 0);
		const char *s = JS_ToCString(c, r);
		fprintf(stderr, "validate: script stack:\n%s\n", s != NULL ? s : "(none)");
	}
	fflush(stderr);
	abort();
}
#endif
