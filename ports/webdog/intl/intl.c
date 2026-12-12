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
 * ECMAScript's Intl for pages' scripts (QuickJS-ng), on ICU's C API.
 *
 * Nothing of it is made until a page first uses it: ossys_intl_install puts on each page's global object an
 * accessor named Intl, and in place of Date's, Number's, BigInt's, String's and Array's locale methods small
 * functions that first ask for it. The first use in the program reads ICU's data (the file icudt79l.dat in
 * the application's Resources: the program carries ICU's code, its data is read only now) and sets ICU's
 * default time zone from TZ; each page's first use runs intl.js (bytecode, made at build time), which is the
 * whole of Intl's interface (its options, their defaults and checks, resolvedOptions) over the natives here,
 * and puts Intl and those methods on the page in place of the stand-ins.
 *
 * The natives (the object intl.js is called with) work on ICU's objects through one class of handle, and give
 * what ICU formatted as a string or, for formatToParts and its relatives, as [string, fields], fields being
 * category, field, start and end, four numbers a field (UTF-16 indexes, as the string's own).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>

#include "quickjs.h"

#include <unicode/utypes.h>
#include <unicode/uloc.h>
#include <unicode/ustring.h>
#include <unicode/udata.h>
#include <unicode/ucal.h>
#include <unicode/udat.h>
#include <unicode/udatpg.h>
#include <unicode/udateintervalformat.h>
#include <unicode/unumberformatter.h>
#include <unicode/unumberrangeformatter.h>
#include <unicode/unumsys.h>
#include <unicode/upluralrules.h>
#include <unicode/ureldatefmt.h>
#include <unicode/ulistformatter.h>
#include <unicode/ucol.h>
#include <unicode/ubrk.h>
#include <unicode/ucurr.h>
#include <unicode/uldnames.h>
#include <unicode/uenum.h>
#include <unicode/ufieldpositer.h>
#include <unicode/uformattedvalue.h>

#include "intl.js.inc"

/* intl_zone.cc: ICU's default time zone from a POSIX rule (C++: RuleBasedTimeZone has no C API). */
int ossys_intl_zone(const char *rule, const char *id);
/* The zones of OSSys's own table (packages/desktop/src/zones.ts), made by the recipe: a rule, then its name. */
#include "intl-zones.h"

#define DATA_NAME "icudt79l.dat"
#define DATA_HOME "/apps/Internet/!WebDog/Resources/"

/* ---- the data, read once ---------------------------------------------------- */

static int data_state; /* 0 not tried, 1 ready, -1 failed */
static char default_zone[64] = "UTC";
static char default_locale[ULOC_FULLNAME_CAPACITY] = "en-US";

static void *read_file(const char *path, long *size)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) return NULL;
	void *b = NULL;
	if (fseek(f, 0, SEEK_END) == 0) {
		long n = ftell(f);
		rewind(f);
		/* (ICU wants its data 16-byte aligned.) */
		if (n > 0 && (b = aligned_alloc(16, (n + 15) & ~15L)) != NULL && fread(b, 1, n, f) != (size_t)n) { free(b); b = NULL; }
		*size = n;
	}
	fclose(f);
	return b;
}

/* The language of LC_ALL, else LANG ("de_DE.UTF-8" is de-DE), as a BCP 47 tag; en-US for C or POSIX. */
static void pick_locale(void)
{
	const char *v = getenv("LC_ALL");
	if (v == NULL || *v == '\0') v = getenv("LANG");
	if (v == NULL || *v == '\0') return;
	char id[ULOC_FULLNAME_CAPACITY];
	size_t n = strcspn(v, ".@");
	if (n == 0 || n >= sizeof id) return;
	memcpy(id, v, n);
	id[n] = '\0';
	if (strcmp(id, "C") == 0 || strcmp(id, "POSIX") == 0) return;
	UErrorCode e = U_ZERO_ERROR;
	char tag[ULOC_FULLNAME_CAPACITY];
	uloc_toLanguageTag(id, tag, sizeof tag, true, &e);
	if (U_SUCCESS(e) && strcmp(tag, "und") != 0) snprintf(default_locale, sizeof default_locale, "%s", tag);
}

/* The zone's name: the first in the table with TZ's rule, else for a fixed offset of whole hours Etc/GMT-n
 * (as IANA names them, the sign turned), else the first zone of the same standard offset, else UTC. */
static void pick_zone(const char *tz)
{
	for (size_t i = 0; i < sizeof intl_zones / sizeof intl_zones[0]; i++)
		if (strcmp(intl_zones[i].rule, tz) == 0) { snprintf(default_zone, sizeof default_zone, "%s", intl_zones[i].name); return; }
	/* The standard offset, west positive as POSIX has it. */
	const char *p = tz;
	if (*p == '<') { p = strchr(p, '>'); if (p == NULL) return; p++; } else while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) p++;
	int sign = 1;
	if (*p == '+' || *p == '-') { if (*p == '-') sign = -1; p++; }
	if (*p < '0' || *p > '9') return;
	int h = (int)strtol(p, (char **)&p, 10), m = 0;
	if (*p == ':') m = (int)strtol(p + 1, (char **)&p, 10);
	int west = sign * (h * 60 + m);
	bool dst = *p != '\0' && *p != ':' && !(*p >= '0' && *p <= '9');
	if (!dst && m == 0 && h <= 14) {
		if (west == 0) snprintf(default_zone, sizeof default_zone, "UTC");
		else snprintf(default_zone, sizeof default_zone, "Etc/GMT%+d", west / 60);
		return;
	}
	for (size_t i = 0; i < sizeof intl_zones / sizeof intl_zones[0]; i++) {
		const char *q = intl_zones[i].rule;
		if (*q == '<') { q = strchr(q, '>'); if (q == NULL) continue; q++; } else while ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z')) q++;
		int s2 = 1;
		if (*q == '+' || *q == '-') { if (*q == '-') s2 = -1; q++; }
		int h2 = (int)strtol(q, (char **)&q, 10), m2 = 0;
		if (*q == ':') m2 = (int)strtol(q + 1, (char **)&q, 10);
		if (s2 * (h2 * 60 + m2) == west) { snprintf(default_zone, sizeof default_zone, "%s", intl_zones[i].name); return; }
	}
}

static bool load_data(void);
/* (A page and a worker, each on its thread, may both be first: the data is read once, under a lock.) */
static bool ensure_data(void)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&lock);
	bool ok = load_data();
	pthread_mutex_unlock(&lock);
	return ok;
}

static bool load_data(void)
{
	if (data_state != 0) return data_state > 0;
	data_state = -1;
	long n = 0;
	void *b = NULL;
	const char *app = getenv("APP");
	if (app != NULL && *app != '\0') {
		char path[1024];
		snprintf(path, sizeof path, "%s/Resources/" DATA_NAME, app);
		b = read_file(path, &n);
	}
	if (b == NULL) b = read_file(DATA_HOME DATA_NAME, &n);
	if (b == NULL) { fprintf(stderr, "Intl: no ICU data (" DATA_NAME ")\n"); return false; }
	UErrorCode e = U_ZERO_ERROR;
	udata_setCommonData(b, &e);
	if (U_FAILURE(e)) { fprintf(stderr, "Intl: ICU's data refused: %s\n", u_errorName(e)); free(b); return false; }
	pick_locale();
	const char *tz = getenv("TZ");
	if (tz == NULL || *tz == '\0') tz = "UTC0";
	if (*tz == ':') tz++;
	pick_zone(tz);
	ossys_intl_zone(tz, default_zone);
	data_state = 1;
	return true;
}

/* ---- strings ------------------------------------------------------------------ */

/* A JS value as UTF-16 (malloc'd; *len its length). */
static UChar *to_u16(JSContext *ctx, JSValueConst v, int32_t *len)
{
	size_t n;
	const char *s = JS_ToCStringLen(ctx, &n, v);
	if (s == NULL) return NULL;
	UChar *u = malloc((n + 1) * sizeof(UChar));
	UErrorCode e = U_ZERO_ERROR;
	int32_t got = 0;
	u_strFromUTF8WithSub(u, (int32_t)n + 1, &got, s, (int32_t)n, 0xfffd, NULL, &e);
	JS_FreeCString(ctx, s);
	if (U_FAILURE(e)) { free(u); return NULL; }
	*len = got;
	return u;
}

static JSValue from_u16(JSContext *ctx, const UChar *u, int32_t len)
{
	char small[512];
	char *s = small;
	int32_t need = 0;
	UErrorCode e = U_ZERO_ERROR;
	u_strToUTF8WithSub(s, sizeof small, &need, u, len, 0xfffd, NULL, &e);
	if (e == U_BUFFER_OVERFLOW_ERROR || e == U_STRING_NOT_TERMINATED_WARNING) {
		s = malloc(need + 1);
		e = U_ZERO_ERROR;
		u_strToUTF8WithSub(s, need + 1, &need, u, len, 0xfffd, NULL, &e);
	}
	JSValue r = U_FAILURE(e) ? JS_NewString(ctx, "") : JS_NewStringLen(ctx, s, need);
	if (s != small) free(s);
	return r;
}

static JSValue fail(JSContext *ctx, const char *what, UErrorCode e)
{
	return JS_ThrowRangeError(ctx, "%s (%s)", what, u_errorName(e));
}

/* A BCP 47 tag (a JS value) as ICU's locale ID. */
static bool locale_of(JSContext *ctx, JSValueConst v, char *id, size_t cap)
{
	const char *t = JS_ToCString(ctx, v);
	if (t == NULL) return false;
	UErrorCode e = U_ZERO_ERROR;
	uloc_forLanguageTag(t, id, (int32_t)cap, NULL, &e);
	JS_FreeCString(ctx, t);
	if (U_FAILURE(e)) { snprintf(id, cap, "en_US"); }
	return true;
}

static int32_t int_arg(JSContext *ctx, JSValueConst v)
{
	int32_t i = 0;
	JS_ToInt32(ctx, &i, v);
	return i;
}

/* ---- handles -------------------------------------------------------------------- */

enum kind { K_NF, K_NRF, K_DF, K_DIF, K_COL, K_PR, K_RTF, K_LF };
struct handle { enum kind kind; void *a; void *b; };
static JSClassID handle_class;

static void handle_finalizer(JSRuntime *rt, JSValue v)
{
	struct handle *h = JS_GetOpaque(v, handle_class);
	if (h == NULL) return;
	switch (h->kind) {
	case K_NF: unumf_close(h->a); break;
	case K_NRF: unumrf_close(h->a); break;
	case K_DF: udat_close(h->a); break;
	case K_DIF: udtitvfmt_close(h->a); break;
	case K_COL: ucol_close(h->a); break;
	case K_PR: uplrules_close(h->a); if (h->b) unumf_close(h->b); break;
	case K_RTF: ureldatefmt_close(h->a); break;
	case K_LF: ulistfmt_close(h->a); break;
	}
	free(h);
}

static JSValue new_handle(JSContext *ctx, enum kind k, void *a, void *b)
{
	JSValue o = JS_NewObjectClass(ctx, handle_class);
	struct handle *h = malloc(sizeof *h);
	h->kind = k;
	h->a = a;
	h->b = b;
	JS_SetOpaque(o, h);
	return o;
}

static struct handle *handle_of(JSContext *ctx, JSValueConst v, enum kind k)
{
	struct handle *h = JS_GetOpaque(v, handle_class);
	if (h == NULL || h->kind != k) { JS_ThrowTypeError(ctx, "Intl: not a handle of that kind"); return NULL; }
	return h;
}

/* ---- results ------------------------------------------------------------------- */

/* Categories as intl.js knows them: 1 date, 2 number, 3 list, 4 relative time, 9 a span of a range. */
static int category(UFieldCategory c)
{
	switch (c) {
	case UFIELD_CATEGORY_DATE: return 1;
	case UFIELD_CATEGORY_NUMBER: return 2;
	case UFIELD_CATEGORY_LIST: return 3;
	case UFIELD_CATEGORY_RELATIVE_DATETIME: return 4;
	case UFIELD_CATEGORY_LIST_SPAN: case UFIELD_CATEGORY_DATE_INTERVAL_SPAN: case UFIELD_CATEGORY_NUMBER_RANGE_SPAN: return 9;
	default: return 0;
	}
}

/* A formatted value: its string, or [string, fields] when parts are wanted. */
static JSValue value_result(JSContext *ctx, const UFormattedValue *fv, bool parts)
{
	UErrorCode e = U_ZERO_ERROR;
	int32_t len = 0;
	const UChar *s = ufmtval_getString(fv, &len, &e);
	if (U_FAILURE(e)) return fail(ctx, "Intl: formatting failed", e);
	JSValue str = from_u16(ctx, s, len);
	if (!parts) return str;
	JSValue fields = JS_NewArray(ctx);
	UConstrainedFieldPosition *p = ucfpos_open(&e);
	uint32_t i = 0;
	while (U_SUCCESS(e) && ufmtval_nextPosition(fv, p, &e)) {
		int32_t b = 0, l = 0;
		ucfpos_getIndexes(p, &b, &l, &e);
		int c = category(ucfpos_getCategory(p, &e));
		if (c == 0) continue;
		JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, c));
		JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, ucfpos_getField(p, &e)));
		JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, b));
		JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, l));
	}
	ucfpos_close(p);
	JSValue r = JS_NewArray(ctx);
	JS_SetPropertyUint32(ctx, r, 0, str);
	JS_SetPropertyUint32(ctx, r, 1, fields);
	return r;
}

/* ---- locales -------------------------------------------------------------------- */

/* canon(tag) -> the tag canonicalised, or null if it is not a well-formed BCP 47 language tag. */
static JSValue n_canon(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	const char *t = JS_ToCString(ctx, argv[0]);
	if (t == NULL) return JS_EXCEPTION;
	char id[ULOC_FULLNAME_CAPACITY], tag[ULOC_FULLNAME_CAPACITY];
	int32_t parsed = 0;
	UErrorCode e = U_ZERO_ERROR;
	size_t tl = strlen(t);
	/* (ICU takes "_" and the legacy forms; ECMA-402 takes neither.) */
	bool bad = tl == 0 || strchr(t, '_') != NULL || strspn(t, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != tl;
	if (!bad) uloc_forLanguageTag(t, id, sizeof id, &parsed, &e);
	JS_FreeCString(ctx, t);
	if (bad || U_FAILURE(e) || parsed != (int32_t)tl) return JS_NULL;
	char canon[ULOC_FULLNAME_CAPACITY];
	uloc_canonicalize(id, canon, sizeof canon, &e);
	if (U_FAILURE(e)) return JS_NULL;
	uloc_toLanguageTag(canon, tag, sizeof tag, true, &e);
	if (U_FAILURE(e)) return JS_NULL;
	return JS_NewString(ctx, tag);
}

/* likely(tag, maximize) -> the tag with its likely subtags added, or taken away. */
static JSValue n_likely(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY], out[ULOC_FULLNAME_CAPACITY], tag[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	if (JS_ToBool(ctx, argv[1])) uloc_addLikelySubtags(id, out, sizeof out, &e);
	else uloc_minimizeSubtags(id, out, sizeof out, &e);
	if (U_FAILURE(e)) return JS_DupValue(ctx, argv[0]);
	uloc_toLanguageTag(out, tag, sizeof tag, true, &e);
	return U_FAILURE(e) ? JS_DupValue(ctx, argv[0]) : JS_NewString(ctx, tag);
}

/* available() -> the locales ICU's data has, as tags. */
static JSValue n_available(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	JSValue a = JS_NewArray(ctx);
	int32_t n = uloc_countAvailable();
	for (int32_t i = 0; i < n; i++) {
		char tag[ULOC_FULLNAME_CAPACITY];
		UErrorCode e = U_ZERO_ERROR;
		uloc_toLanguageTag(uloc_getAvailable(i), tag, sizeof tag, false, &e);
		if (U_SUCCESS(e)) JS_SetPropertyUint32(ctx, a, i, JS_NewString(ctx, tag));
	}
	return a;
}

static JSValue n_default_locale(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	return JS_NewString(ctx, default_locale);
}

static JSValue n_default_zone(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	return JS_NewString(ctx, default_zone);
}

/* zone(name) -> the IANA name of a time zone ICU knows (case as IANA has it, links followed only where IANA
 * itself does), or null. */
static JSValue n_zone(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	int32_t len;
	UChar *u = to_u16(ctx, argv[0], &len);
	if (u == NULL) return JS_EXCEPTION;
	UChar canon[128], iana[128];
	UBool system = false;
	UErrorCode e = U_ZERO_ERROR;
	int32_t n = ucal_getCanonicalTimeZoneID(u, len, canon, 128, &system, &e);
	free(u);
	if (U_FAILURE(e) || !system) return JS_NULL;
	n = ucal_getIanaTimeZoneID(canon, n, iana, 128, &e);
	if (U_FAILURE(e)) return JS_NULL;
	return from_u16(ctx, iana, n);
}

/* The ICU zone ID a JS value names (null or undefined: ICU's default). */
static UChar *zone_arg(JSContext *ctx, JSValueConst v, int32_t *len)
{
	if (JS_IsNull(v) || JS_IsUndefined(v)) { *len = 0; return NULL; }
	return to_u16(ctx, v, len);
}

/* values(key) -> what ICU has for calendar, collation, currency, numberingSystem or timeZone (or zoneIds). */
static JSValue n_values(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	const char *k = JS_ToCString(ctx, argv[0]);
	if (k == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UEnumeration *en = NULL;
	bool zones = false;
	if (strcmp(k, "calendar") == 0) en = ucal_getKeywordValuesForLocale("calendar", "und", false, &e);
	else if (strcmp(k, "collation") == 0) en = ucol_getKeywordValues("collation", &e);
	else if (strcmp(k, "currency") == 0) en = ucurr_openISOCurrencies(UCURR_COMMON | UCURR_NON_DEPRECATED, &e);
	else if (strcmp(k, "numberingSystem") == 0) en = unumsys_openAvailableNames(&e);
	else if (strcmp(k, "timeZone") == 0) { en = ucal_openTimeZoneIDEnumeration(UCAL_ZONE_TYPE_CANONICAL_LOCATION, NULL, NULL, &e); zones = true; }
	else if (strcmp(k, "zoneIds") == 0) en = ucal_openTimeZones(&e); /* (every ID ICU knows, links too) */
	JS_FreeCString(ctx, k);
	JSValue a = JS_NewArray(ctx);
	if (en == NULL || U_FAILURE(e)) return a;
	uint32_t i = 0;
	const UChar *u;
	int32_t len;
	while ((u = uenum_unext(en, &len, &e)) != NULL && U_SUCCESS(e)) {
		if (zones) {
			UChar iana[128];
			UErrorCode e2 = U_ZERO_ERROR;
			int32_t n = ucal_getIanaTimeZoneID(u, len, iana, 128, &e2);
			JS_SetPropertyUint32(ctx, a, i++, U_SUCCESS(e2) ? from_u16(ctx, iana, n) : from_u16(ctx, u, len));
		} else {
			JS_SetPropertyUint32(ctx, a, i++, from_u16(ctx, u, len));
		}
	}
	uenum_close(en);
	return a;
}

/* currencyDigits(code) -> the digits after the point of the currency. */
static JSValue n_currency_digits(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	int32_t len;
	UChar *u = to_u16(ctx, argv[0], &len);
	if (u == NULL) return JS_EXCEPTION;
	UChar c[4] = { 0 };
	u_strncpy(c, u, 3);
	free(u);
	UErrorCode e = U_ZERO_ERROR;
	int32_t d = ucurr_getDefaultFractionDigits(c, &e);
	return JS_NewInt32(ctx, U_FAILURE(e) ? 2 : d);
}

/* calendarOf(tag) -> the calendar the locale (with its -u-ca, if any) uses, by ICU's name. */
static JSValue n_calendar_of(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UCalendar *c = ucal_open(NULL, 0, id, UCAL_DEFAULT, &e);
	if (U_FAILURE(e)) return JS_NewString(ctx, "gregorian");
	JSValue r = JS_NewString(ctx, ucal_getType(c, &e));
	ucal_close(c);
	return r;
}

/* numberingOf(tag) -> the numbering system the locale (with its -u-nu, if any) uses. */
static JSValue n_numbering_of(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UNumberingSystem *n = unumsys_open(id, &e);
	if (U_FAILURE(e)) return JS_NewString(ctx, "latn");
	JSValue r = JS_NewString(ctx, unumsys_getName(n));
	unumsys_close(n);
	return r;
}

/* weekInfo(tag) -> [first day 1-7 (Monday 1), minimal days, weekend start, weekend end]. */
static JSValue n_week_info(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UCalendar *c = ucal_open(NULL, 0, id, UCAL_GREGORIAN, &e);
	if (U_FAILURE(e)) return JS_NULL;
	int iso[8] = { 0, 7, 1, 2, 3, 4, 5, 6 }; /* ICU's Sunday 1 ... Saturday 7, as ISO's */
	int first = iso[ucal_getAttribute(c, UCAL_FIRST_DAY_OF_WEEK)], min = ucal_getAttribute(c, UCAL_MINIMAL_DAYS_IN_FIRST_WEEK);
	int ws = 0, we = 0;
	for (int d = UCAL_SUNDAY; d <= UCAL_SATURDAY; d++) {
		UCalendarWeekdayType t = ucal_getDayOfWeekType(c, d, &e);
		if (t != UCAL_WEEKDAY) { if (ws == 0 || iso[d] < ws) ws = iso[d]; if (iso[d] > we) we = iso[d]; }
	}
	ucal_close(c);
	JSValue a = JS_NewArray(ctx);
	JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, first));
	JS_SetPropertyUint32(ctx, a, 1, JS_NewInt32(ctx, min));
	JS_SetPropertyUint32(ctx, a, 2, JS_NewInt32(ctx, ws ? ws : 6));
	JS_SetPropertyUint32(ctx, a, 3, JS_NewInt32(ctx, we ? we : 7));
	return a;
}

/* ---- numbers ------------------------------------------------------------------- */

/* nf(tag, skeleton) -> a number formatter. */
static JSValue n_nf(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int32_t len;
	UChar *sk = to_u16(ctx, argv[1], &len);
	if (sk == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UParseError pe;
	UNumberFormatter *f = unumf_openForSkeletonAndLocaleWithError(sk, len, id, &pe, &e);
	free(sk);
	if (U_FAILURE(e)) return fail(ctx, "Intl.NumberFormat: options not supported", e);
	return new_handle(ctx, K_NF, f, NULL);
}

/* A number (a JS number, or a decimal string for BigInts and strings) into a formatted number. */
static bool format_number(JSContext *ctx, const UNumberFormatter *f, JSValueConst x, UFormattedNumber *r, UErrorCode *e)
{
	if (JS_IsString(x)) {
		size_t n;
		const char *s = JS_ToCStringLen(ctx, &n, x);
		if (s == NULL) return false;
		unumf_formatDecimal(f, s, (int32_t)n, r, e);
		JS_FreeCString(ctx, s);
	} else {
		double d;
		if (JS_ToFloat64(ctx, &d, x)) return false;
		unumf_formatDouble(f, d, r, e);
	}
	return true;
}

/* nfFormat(handle, x, parts) */
static JSValue n_nf_format(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_NF);
	if (h == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UFormattedNumber *r = unumf_openResult(&e);
	if (!format_number(ctx, h->a, argv[1], r, &e)) { unumf_closeResult(r); return JS_EXCEPTION; }
	JSValue v = U_FAILURE(e) ? fail(ctx, "Intl.NumberFormat: cannot format", e) : value_result(ctx, unumf_resultAsValue(r, &e), JS_ToBool(ctx, argv[2]));
	unumf_closeResult(r);
	return v;
}

/* nfr(tag, skeleton) -> a number range formatter. */
static JSValue n_nfr(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int32_t len;
	UChar *sk = to_u16(ctx, argv[1], &len);
	if (sk == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UParseError pe;
	UNumberRangeFormatter *f = unumrf_openForSkeletonWithCollapseAndIdentityFallback(sk, len, UNUM_RANGE_COLLAPSE_AUTO,
		UNUM_IDENTITY_FALLBACK_APPROXIMATELY, id, &pe, &e);
	free(sk);
	if (U_FAILURE(e)) return fail(ctx, "Intl.NumberFormat: options not supported", e);
	return new_handle(ctx, K_NRF, f, NULL);
}

/* nfrFormat(handle, x, y, parts): x and y numbers, or decimal strings. */
static JSValue n_nfr_format(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_NRF);
	if (h == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UFormattedNumberRange *r = unumrf_openResult(&e);
	if (JS_IsString(argv[1]) || JS_IsString(argv[2])) {
		size_t na, nb;
		const char *a = JS_ToCStringLen(ctx, &na, argv[1]), *b = JS_ToCStringLen(ctx, &nb, argv[2]);
		if (a != NULL && b != NULL) unumrf_formatDecimalRange(h->a, a, (int32_t)na, b, (int32_t)nb, r, &e);
		JS_FreeCString(ctx, a);
		JS_FreeCString(ctx, b);
	} else {
		double a, b;
		JS_ToFloat64(ctx, &a, argv[1]);
		JS_ToFloat64(ctx, &b, argv[2]);
		unumrf_formatDoubleRange(h->a, a, b, r, &e);
	}
	JSValue v = U_FAILURE(e) ? fail(ctx, "Intl.NumberFormat: cannot format the range", e) : value_result(ctx, unumrf_resultAsValue(r, &e), JS_ToBool(ctx, argv[3]));
	unumrf_closeResult(r);
	return v;
}

/* ---- dates ---------------------------------------------------------------------- */

/* pattern(tag, skeleton) -> the locale's best pattern for the skeleton (hour lengths as asked). */
static JSValue n_pattern(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int32_t len;
	UChar *sk = to_u16(ctx, argv[1], &len);
	if (sk == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UDateTimePatternGenerator *g = udatpg_open(id, &e);
	UChar pat[256];
	int32_t n = U_SUCCESS(e) ? udatpg_getBestPatternWithOptions(g, sk, len, UDATPG_MATCH_HOUR_FIELD_LENGTH, pat, 256, &e) : 0;
	free(sk);
	udatpg_close(g);
	if (U_FAILURE(e)) return fail(ctx, "Intl.DateTimeFormat: no pattern", e);
	return from_u16(ctx, pat, n);
}

/* hourCycle(tag) -> the locale's own hour cycle, "h11", "h12", "h23" or "h24". */
static JSValue n_hour_cycle(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UDateTimePatternGenerator *g = udatpg_open(id, &e);
	UDateFormatHourCycle c = U_SUCCESS(e) ? udatpg_getDefaultHourCycle(g, &e) : UDAT_HOUR_CYCLE_23;
	udatpg_close(g);
	static const char *names[] = { "h11", "h12", "h23", "h24" };
	return JS_NewString(ctx, U_SUCCESS(e) && c >= 0 && c <= 3 ? names[c] : "h23");
}

/* stylePattern(tag, dateStyle, timeStyle) -> the pattern of those styles (0 full ... 3 short, -1 none). */
static JSValue n_style_pattern(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int ds = int_arg(ctx, argv[1]), ts = int_arg(ctx, argv[2]);
	UErrorCode e = U_ZERO_ERROR;
	UDateFormat *f = udat_open(ts < 0 ? UDAT_NONE : (UDateFormatStyle)ts, ds < 0 ? UDAT_NONE : (UDateFormatStyle)ds, id, u"UTC", 3, NULL, 0, &e);
	if (U_FAILURE(e)) return fail(ctx, "Intl.DateTimeFormat: no pattern", e);
	UChar pat[256];
	int32_t n = udat_toPattern(f, false, pat, 256, &e);
	udat_close(f);
	return from_u16(ctx, pat, n);
}

/* skeleton(pattern) -> the pattern's skeleton. */
static JSValue n_skeleton(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	int32_t len;
	UChar *p = to_u16(ctx, argv[0], &len);
	if (p == NULL) return JS_EXCEPTION;
	UChar sk[256];
	UErrorCode e = U_ZERO_ERROR;
	int32_t n = udatpg_getSkeleton(NULL, p, len, sk, 256, &e);
	free(p);
	if (U_FAILURE(e)) return fail(ctx, "Intl.DateTimeFormat: bad pattern", e);
	return from_u16(ctx, sk, n);
}

/* ECMAScript's dates are of the proleptic Gregorian calendar: no change from the Julian. */
static void proleptic(UDateFormat *f)
{
	UErrorCode e = U_ZERO_ERROR;
	const UCalendar *c = udat_getCalendar(f);
	if (strcmp(ucal_getType(c, &e), "gregorian") != 0) return;
	UCalendar *k = ucal_clone(c, &e);
	if (U_FAILURE(e)) return;
	ucal_setGregorianChange(k, -8.64e15, &e);
	udat_setCalendar(f, k);
	ucal_close(k);
}

/* df(tag, pattern, zone) -> a date formatter (zone null: the default). */
static JSValue n_df(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int32_t plen, zlen;
	UChar *pat = to_u16(ctx, argv[1], &plen);
	if (pat == NULL) return JS_EXCEPTION;
	UChar *zone = zone_arg(ctx, argv[2], &zlen);
	UErrorCode e = U_ZERO_ERROR;
	UDateFormat *f = udat_open(UDAT_PATTERN, UDAT_PATTERN, id, zone, zone ? zlen : -1, pat, plen, &e);
	free(pat);
	free(zone);
	if (U_FAILURE(e)) return fail(ctx, "Intl.DateTimeFormat: options not supported", e);
	proleptic(f);
	return new_handle(ctx, K_DF, f, NULL);
}

/* dfFormat(handle, time, parts) */
static JSValue n_df_format(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_DF);
	if (h == NULL) return JS_EXCEPTION;
	double t;
	if (JS_ToFloat64(ctx, &t, argv[1])) return JS_EXCEPTION;
	bool parts = JS_ToBool(ctx, argv[2]);
	UErrorCode e = U_ZERO_ERROR;
	UChar small[256], *buf = small;
	UFieldPositionIterator *it = parts ? ufieldpositer_open(&e) : NULL;
	int32_t n = udat_formatForFields(h->a, t, buf, 256, it, &e);
	if (e == U_BUFFER_OVERFLOW_ERROR) {
		buf = malloc((n + 1) * sizeof(UChar));
		e = U_ZERO_ERROR;
		if (it) { ufieldpositer_close(it); it = ufieldpositer_open(&e); }
		n = udat_formatForFields(h->a, t, buf, n + 1, it, &e);
	}
	JSValue r;
	if (U_FAILURE(e)) {
		r = fail(ctx, "Intl.DateTimeFormat: cannot format", e);
	} else if (!parts) {
		r = from_u16(ctx, buf, n);
	} else {
		JSValue fields = JS_NewArray(ctx);
		int32_t b, l, f;
		uint32_t i = 0;
		while ((f = ufieldpositer_next(it, &b, &l)) >= 0) {
			JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, 1));
			JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, f));
			JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, b));
			JS_SetPropertyUint32(ctx, fields, i++, JS_NewInt32(ctx, l));
		}
		r = JS_NewArray(ctx);
		JS_SetPropertyUint32(ctx, r, 0, from_u16(ctx, buf, n));
		JS_SetPropertyUint32(ctx, r, 1, fields);
	}
	if (it) ufieldpositer_close(it);
	if (buf != small) free(buf);
	return r;
}

/* dif(tag, skeleton, zone) -> a date interval formatter. */
static JSValue n_dif(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int32_t slen, zlen;
	UChar *sk = to_u16(ctx, argv[1], &slen);
	if (sk == NULL) return JS_EXCEPTION;
	UChar *zone = zone_arg(ctx, argv[2], &zlen);
	UErrorCode e = U_ZERO_ERROR;
	UDateIntervalFormat *f = udtitvfmt_open(id, sk, slen, zone, zone ? zlen : -1, &e);
	free(sk);
	free(zone);
	if (U_FAILURE(e)) return fail(ctx, "Intl.DateTimeFormat: no range format", e);
	return new_handle(ctx, K_DIF, f, NULL);
}

/* difFormat(handle, from, to, parts) */
static JSValue n_dif_format(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_DIF);
	if (h == NULL) return JS_EXCEPTION;
	double a, b;
	if (JS_ToFloat64(ctx, &a, argv[1]) || JS_ToFloat64(ctx, &b, argv[2])) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UFormattedDateInterval *r = udtitvfmt_openResult(&e);
	udtitvfmt_formatToResult(h->a, a, b, r, &e);
	JSValue v = U_FAILURE(e) ? fail(ctx, "Intl.DateTimeFormat: cannot format the range", e) : value_result(ctx, udtitvfmt_resultAsValue(r, &e), JS_ToBool(ctx, argv[3]));
	udtitvfmt_closeResult(r);
	return v;
}

/* ---- collation ------------------------------------------------------------------ */

/* col(tag, strength (0 primary ... 2 tertiary), caseLevel, shifted, numeric, caseFirst (0 off, 1 upper, 2 lower,
 * -1 the locale's)) -> a collator. */
static JSValue n_col(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UCollator *c = ucol_open(id, &e);
	if (U_FAILURE(e)) return fail(ctx, "Intl.Collator: no collator", e);
	static const UColAttributeValue strengths[] = { UCOL_PRIMARY, UCOL_SECONDARY, UCOL_TERTIARY };
	int s = int_arg(ctx, argv[1]);
	if (s >= 0 && s <= 2) ucol_setStrength(c, strengths[s]);
	if (JS_ToBool(ctx, argv[2])) ucol_setAttribute(c, UCOL_CASE_LEVEL, UCOL_ON, &e);
	if (JS_ToBool(ctx, argv[3])) ucol_setAttribute(c, UCOL_ALTERNATE_HANDLING, UCOL_SHIFTED, &e);
	ucol_setAttribute(c, UCOL_NUMERIC_COLLATION, JS_ToBool(ctx, argv[4]) ? UCOL_ON : UCOL_OFF, &e);
	int cf = int_arg(ctx, argv[5]);
	if (cf >= 0) ucol_setAttribute(c, UCOL_CASE_FIRST, cf == 1 ? UCOL_UPPER_FIRST : cf == 2 ? UCOL_LOWER_FIRST : UCOL_OFF, &e);
	ucol_setAttribute(c, UCOL_NORMALIZATION_MODE, UCOL_ON, &e);
	return new_handle(ctx, K_COL, c, NULL);
}

/* colCompare(handle, a, b) -> -1, 0 or 1. */
static JSValue n_col_compare(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_COL);
	if (h == NULL) return JS_EXCEPTION;
	size_t na, nb;
	const char *a = JS_ToCStringLen(ctx, &na, argv[1]);
	if (a == NULL) return JS_EXCEPTION;
	const char *b = JS_ToCStringLen(ctx, &nb, argv[2]);
	if (b == NULL) { JS_FreeCString(ctx, a); return JS_EXCEPTION; }
	UErrorCode e = U_ZERO_ERROR;
	UCollationResult r = ucol_strcollUTF8(h->a, a, (int32_t)na, b, (int32_t)nb, &e);
	JS_FreeCString(ctx, a);
	JS_FreeCString(ctx, b);
	return JS_NewInt32(ctx, r == UCOL_LESS ? -1 : r == UCOL_GREATER ? 1 : 0);
}

/* colInfo(handle) -> [locale's own caseFirst ("upper", "lower", "false"), numeric, collation type]. */
static JSValue n_col_info(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_COL);
	if (h == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UColAttributeValue cf = ucol_getAttribute(h->a, UCOL_CASE_FIRST, &e);
	JSValue a = JS_NewArray(ctx);
	JS_SetPropertyUint32(ctx, a, 0, JS_NewString(ctx, cf == UCOL_UPPER_FIRST ? "upper" : cf == UCOL_LOWER_FIRST ? "lower" : "false"));
	JS_SetPropertyUint32(ctx, a, 1, JS_NewBool(ctx, ucol_getAttribute(h->a, UCOL_NUMERIC_COLLATION, &e) == UCOL_ON));
	return a;
}

/* ---- plural rules --------------------------------------------------------------- */

/* pr(tag, ordinal, skeleton) -> plural rules, with a number formatter of the skeleton for their operands. */
static JSValue n_pr(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int32_t len;
	UChar *sk = to_u16(ctx, argv[2], &len);
	if (sk == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UPluralRules *p = uplrules_openForType(id, JS_ToBool(ctx, argv[1]) ? UPLURAL_TYPE_ORDINAL : UPLURAL_TYPE_CARDINAL, &e);
	UParseError pe;
	UNumberFormatter *f = U_SUCCESS(e) ? unumf_openForSkeletonAndLocaleWithError(sk, len, id, &pe, &e) : NULL;
	free(sk);
	if (U_FAILURE(e)) { if (p) uplrules_close(p); return fail(ctx, "Intl.PluralRules: options not supported", e); }
	return new_handle(ctx, K_PR, p, f);
}

/* prSelect(handle, x) -> the category of x. */
static JSValue n_pr_select(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_PR);
	if (h == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UFormattedNumber *r = unumf_openResult(&e);
	UChar kw[32];
	int32_t n = 0;
	if (!format_number(ctx, h->b, argv[1], r, &e)) { unumf_closeResult(r); return JS_EXCEPTION; }
	n = uplrules_selectFormatted(h->a, r, kw, 32, &e);
	unumf_closeResult(r);
	if (U_FAILURE(e)) return fail(ctx, "Intl.PluralRules: cannot select", e);
	return from_u16(ctx, kw, n);
}

/* prRange(handle, rangeHandle, x, y) -> the category of the range. */
static JSValue n_pr_range(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_PR), *rh = h ? handle_of(ctx, argv[1], K_NRF) : NULL;
	if (h == NULL || rh == NULL) return JS_EXCEPTION;
	double a, b;
	JS_ToFloat64(ctx, &a, argv[2]);
	JS_ToFloat64(ctx, &b, argv[3]);
	UErrorCode e = U_ZERO_ERROR;
	UFormattedNumberRange *r = unumrf_openResult(&e);
	unumrf_formatDoubleRange(rh->a, a, b, r, &e);
	UChar kw[32];
	int32_t n = uplrules_selectForRange(h->a, r, kw, 32, &e);
	unumrf_closeResult(r);
	if (U_FAILURE(e)) return fail(ctx, "Intl.PluralRules: cannot select", e);
	return from_u16(ctx, kw, n);
}

/* prCategories(handle) -> the categories the rules have. */
static JSValue n_pr_categories(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_PR);
	if (h == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UEnumeration *en = uplrules_getKeywords(h->a, &e);
	JSValue a = JS_NewArray(ctx);
	if (U_FAILURE(e)) return a;
	const char *k;
	int32_t len;
	uint32_t i = 0;
	while ((k = uenum_next(en, &len, &e)) != NULL && U_SUCCESS(e)) JS_SetPropertyUint32(ctx, a, i++, JS_NewStringLen(ctx, k, len));
	uenum_close(en);
	return a;
}

/* ---- relative times, lists ---------------------------------------------------- */

/* rtf(tag, width (0 long, 1 short, 2 narrow)) -> a relative time formatter. */
static JSValue n_rtf(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	static const UDateRelativeDateTimeFormatterStyle w[] = { UDAT_STYLE_LONG, UDAT_STYLE_SHORT, UDAT_STYLE_NARROW };
	int i = int_arg(ctx, argv[1]);
	UErrorCode e = U_ZERO_ERROR;
	URelativeDateTimeFormatter *f = ureldatefmt_open(id, NULL, w[i >= 0 && i <= 2 ? i : 0], UDISPCTX_CAPITALIZATION_NONE, &e);
	if (U_FAILURE(e)) return fail(ctx, "Intl.RelativeTimeFormat: no formatter", e);
	return new_handle(ctx, K_RTF, f, NULL);
}

/* rtfFormat(handle, value, unit (0 year ... 7 second, as ICU's), always numeric, parts) */
static JSValue n_rtf_format(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_RTF);
	if (h == NULL) return JS_EXCEPTION;
	double v;
	if (JS_ToFloat64(ctx, &v, argv[1])) return JS_EXCEPTION;
	URelativeDateTimeUnit unit = (URelativeDateTimeUnit)int_arg(ctx, argv[2]);
	UErrorCode e = U_ZERO_ERROR;
	UFormattedRelativeDateTime *r = ureldatefmt_openResult(&e);
	if (JS_ToBool(ctx, argv[3])) ureldatefmt_formatNumericToResult(h->a, v, unit, r, &e);
	else ureldatefmt_formatToResult(h->a, v, unit, r, &e);
	JSValue res = U_FAILURE(e) ? fail(ctx, "Intl.RelativeTimeFormat: cannot format", e) : value_result(ctx, ureldatefmt_resultAsValue(r, &e), JS_ToBool(ctx, argv[4]));
	ureldatefmt_closeResult(r);
	return res;
}

/* lf(tag, type (0 conjunction, 1 disjunction, 2 unit), width (0 long, 1 short, 2 narrow)) -> a list formatter. */
static JSValue n_lf(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	static const UListFormatterType t[] = { ULISTFMT_TYPE_AND, ULISTFMT_TYPE_OR, ULISTFMT_TYPE_UNITS };
	static const UListFormatterWidth w[] = { ULISTFMT_WIDTH_WIDE, ULISTFMT_WIDTH_SHORT, ULISTFMT_WIDTH_NARROW };
	int ti = int_arg(ctx, argv[1]), wi = int_arg(ctx, argv[2]);
	UErrorCode e = U_ZERO_ERROR;
	UListFormatter *f = ulistfmt_openForType(id, t[ti >= 0 && ti <= 2 ? ti : 0], w[wi >= 0 && wi <= 2 ? wi : 0], &e);
	if (U_FAILURE(e)) return fail(ctx, "Intl.ListFormat: no formatter", e);
	return new_handle(ctx, K_LF, f, NULL);
}

/* lfFormat(handle, strings, parts) */
static JSValue n_lf_format(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	struct handle *h = handle_of(ctx, argv[0], K_LF);
	if (h == NULL) return JS_EXCEPTION;
	int64_t n64 = 0;
	JSValue lv = JS_GetPropertyStr(ctx, argv[1], "length");
	JS_ToInt64(ctx, &n64, lv);
	JS_FreeValue(ctx, lv);
	int32_t n = (int32_t)n64;
	UChar **items = calloc(n + 1, sizeof *items);
	int32_t *lens = calloc(n + 1, sizeof *lens);
	JSValue res = JS_UNDEFINED;
	for (int32_t i = 0; i < n; i++) {
		JSValue s = JS_GetPropertyUint32(ctx, argv[1], i);
		items[i] = to_u16(ctx, s, &lens[i]);
		JS_FreeValue(ctx, s);
		if (items[i] == NULL) { res = JS_EXCEPTION; goto done; }
	}
	UErrorCode e = U_ZERO_ERROR;
	UFormattedList *r = ulistfmt_openResult(&e);
	ulistfmt_formatStringsToResult(h->a, (const UChar *const *)items, lens, n, r, &e);
	res = U_FAILURE(e) ? fail(ctx, "Intl.ListFormat: cannot format", e) : value_result(ctx, ulistfmt_resultAsValue(r, &e), JS_ToBool(ctx, argv[2]));
	ulistfmt_closeResult(r);
done:
	for (int32_t i = 0; i < n; i++) free(items[i]);
	free(items);
	free(lens);
	return res;
}

/* ---- segments, case, names --------------------------------------------------- */

/* breaks(tag, granularity (0 grapheme, 1 word, 2 sentence), string) -> [boundary, rule status, ...], the first 0. */
static JSValue n_breaks(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	static const UBreakIteratorType t[] = { UBRK_CHARACTER, UBRK_WORD, UBRK_SENTENCE };
	int g = int_arg(ctx, argv[1]);
	int32_t len;
	UChar *u = to_u16(ctx, argv[2], &len);
	if (u == NULL) return JS_EXCEPTION;
	UErrorCode e = U_ZERO_ERROR;
	UBreakIterator *b = ubrk_open(t[g >= 0 && g <= 2 ? g : 0], id, u, len, &e);
	if (U_FAILURE(e)) { free(u); return fail(ctx, "Intl.Segmenter: no break iterator", e); }
	JSValue a = JS_NewArray(ctx);
	uint32_t i = 0;
	for (int32_t p = ubrk_first(b); p != UBRK_DONE; p = ubrk_next(b)) {
		JS_SetPropertyUint32(ctx, a, i++, JS_NewInt32(ctx, p));
		JS_SetPropertyUint32(ctx, a, i++, JS_NewInt32(ctx, ubrk_getRuleStatus(b)));
	}
	ubrk_close(b);
	free(u);
	return a;
}

/* caseMap(string, tag, upper) */
static JSValue n_case_map(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[1], id, sizeof id)) return JS_EXCEPTION;
	int32_t len;
	UChar *u = to_u16(ctx, argv[0], &len);
	if (u == NULL) return JS_EXCEPTION;
	bool upper = JS_ToBool(ctx, argv[2]);
	int32_t cap = len * 3 + 16;
	UChar *out = malloc(cap * sizeof(UChar));
	UErrorCode e = U_ZERO_ERROR;
	int32_t n = upper ? u_strToUpper(out, cap, u, len, id, &e) : u_strToLower(out, cap, u, len, id, &e);
	JSValue r = U_FAILURE(e) ? JS_DupValue(ctx, argv[0]) : from_u16(ctx, out, n);
	free(u);
	free(out);
	return r;
}

/* displayName(tag, type (0 language, 1 region, 2 script, 3 currency, 4 dateTimeField), code, style (0 long,
 * 1 short, 2 narrow), dialect) -> the name, or null where the data has none. */
static JSValue n_display_name(JSContext *ctx, JSValueConst this, int argc, JSValueConst *argv)
{
	char id[ULOC_FULLNAME_CAPACITY];
	if (!locale_of(ctx, argv[0], id, sizeof id)) return JS_EXCEPTION;
	int type = int_arg(ctx, argv[1]), style = int_arg(ctx, argv[3]);
	UErrorCode e = U_ZERO_ERROR;
	UChar out[256];
	int32_t n = -1;
	if (type == 3) {
		int32_t len;
		UChar *code = to_u16(ctx, argv[2], &len);
		if (code == NULL) return JS_EXCEPTION;
		UChar c[4] = { 0 };
		u_strncpy(c, code, 3);
		free(code);
		int32_t nl = 0;
		const UChar *name = style == 0 ? ucurr_getName(c, id, UCURR_LONG_NAME, NULL, &nl, &e)
			: ucurr_getName(c, id, style == 2 ? UCURR_NARROW_SYMBOL_NAME : UCURR_SYMBOL_NAME, NULL, &nl, &e);
		if (U_FAILURE(e) || e == U_USING_DEFAULT_WARNING || name == NULL) return JS_NULL;
		return from_u16(ctx, name, nl);
	}
	if (type == 4) {
		static const UDateTimePatternField fields[] = { UDATPG_ERA_FIELD, UDATPG_YEAR_FIELD, UDATPG_QUARTER_FIELD, UDATPG_MONTH_FIELD,
			UDATPG_WEEK_OF_YEAR_FIELD, UDATPG_WEEKDAY_FIELD, UDATPG_DAY_FIELD, UDATPG_DAYPERIOD_FIELD, UDATPG_HOUR_FIELD,
			UDATPG_MINUTE_FIELD, UDATPG_SECOND_FIELD, UDATPG_ZONE_FIELD };
		int f = int_arg(ctx, argv[2]);
		if (f < 0 || f >= (int)(sizeof fields / sizeof fields[0])) return JS_NULL;
		UDateTimePatternGenerator *g = udatpg_open(id, &e);
		if (U_FAILURE(e)) return JS_NULL;
		static const UDateTimePGDisplayWidth widths[] = { UDATPG_WIDE, UDATPG_ABBREVIATED, UDATPG_NARROW };
		n = udatpg_getFieldDisplayName(g, fields[f], widths[style >= 0 && style <= 2 ? style : 0], out, 256, &e);
		udatpg_close(g);
		return U_FAILURE(e) || n <= 0 ? JS_NULL : from_u16(ctx, out, n);
	}
	UDisplayContext cx[] = { JS_ToBool(ctx, argv[4]) ? UDISPCTX_DIALECT_NAMES : UDISPCTX_STANDARD_NAMES,
		style == 0 ? UDISPCTX_LENGTH_FULL : UDISPCTX_LENGTH_SHORT, UDISPCTX_NO_SUBSTITUTE };
	ULocaleDisplayNames *d = uldn_openForContext(id, cx, 3, &e);
	if (U_FAILURE(e)) return JS_NULL;
	const char *code = JS_ToCString(ctx, argv[2]);
	if (code == NULL) { uldn_close(d); return JS_EXCEPTION; }
	if (type == 0) {
		char cid[ULOC_FULLNAME_CAPACITY];
		uloc_forLanguageTag(code, cid, sizeof cid, NULL, &e);
		if (U_SUCCESS(e)) n = uldn_localeDisplayName(d, cid, out, 256, &e);
	} else if (type == 1) {
		n = uldn_regionDisplayName(d, code, out, 256, &e);
	} else {
		n = uldn_scriptDisplayName(d, code, out, 256, &e);
	}
	JS_FreeCString(ctx, code);
	uldn_close(d);
	return U_FAILURE(e) || n <= 0 ? JS_NULL : from_u16(ctx, out, n);
}

/* ---- installing -------------------------------------------------------------------- */

static const struct { const char *name; JSCFunction *fn; int nargs; } natives[] = {
	{ "canon", n_canon, 1 }, { "likely", n_likely, 2 }, { "available", n_available, 0 },
	{ "defaultLocale", n_default_locale, 0 }, { "defaultZone", n_default_zone, 0 }, { "zone", n_zone, 1 },
	{ "values", n_values, 1 }, { "currencyDigits", n_currency_digits, 1 }, { "calendarOf", n_calendar_of, 1 },
	{ "numberingOf", n_numbering_of, 1 }, { "weekInfo", n_week_info, 1 },
	{ "nf", n_nf, 2 }, { "nfFormat", n_nf_format, 3 }, { "nfr", n_nfr, 2 }, { "nfrFormat", n_nfr_format, 4 },
	{ "pattern", n_pattern, 2 }, { "hourCycle", n_hour_cycle, 1 }, { "stylePattern", n_style_pattern, 3 },
	{ "skeleton", n_skeleton, 1 }, { "df", n_df, 3 }, { "dfFormat", n_df_format, 3 }, { "dif", n_dif, 3 },
	{ "difFormat", n_dif_format, 4 }, { "col", n_col, 6 }, { "colCompare", n_col_compare, 3 }, { "colInfo", n_col_info, 1 },
	{ "pr", n_pr, 3 }, { "prSelect", n_pr_select, 2 }, { "prRange", n_pr_range, 4 }, { "prCategories", n_pr_categories, 1 },
	{ "rtf", n_rtf, 2 }, { "rtfFormat", n_rtf_format, 5 }, { "lf", n_lf, 3 }, { "lfFormat", n_lf_format, 3 },
	{ "breaks", n_breaks, 3 }, { "caseMap", n_case_map, 3 }, { "displayName", n_display_name, 5 },
};

/* The methods Intl takes over: [prototype's global, method], the stand-in for each calling intl.js's. */
static const struct { const char *ctor; const char *method; } methods[] = {
	{ "Date", "toLocaleString" }, { "Date", "toLocaleDateString" }, { "Date", "toLocaleTimeString" },
	{ "Number", "toLocaleString" }, { "BigInt", "toLocaleString" }, { "String", "localeCompare" },
	{ "String", "toLocaleUpperCase" }, { "String", "toLocaleLowerCase" }, { "Array", "toLocaleString" },
};

/* Runs intl.js on the page (once): Intl, and the methods, put in place. Returns Intl, or an exception. */
static JSValue load(JSContext *ctx)
{
	if (!ensure_data()) return JS_ThrowInternalError(ctx, "Intl is not available (no ICU data)");
	JSValue fn = JS_ReadObject(ctx, intl_js, intl_js_size, JS_READ_OBJ_BYTECODE);
	if (JS_IsException(fn)) return fn;
	JSValue f = JS_EvalFunction(ctx, fn);
	if (JS_IsException(f)) return f;
	JSValue n = JS_NewObject(ctx);
	for (size_t i = 0; i < sizeof natives / sizeof natives[0]; i++)
		JS_SetPropertyStr(ctx, n, natives[i].name, JS_NewCFunction(ctx, natives[i].fn, natives[i].name, natives[i].nargs));
	JSValue intl = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst *)&n);
	JS_FreeValue(ctx, f);
	JS_FreeValue(ctx, n);
	return intl;
}

/* Intl's accessor: the first read loads it (and puts it on the global object as a value). */
static JSValue intl_get(JSContext *ctx, JSValueConst this_val)
{
	return load(ctx);
}

/* A page that sets Intl (a polyfill) has its own. */
static JSValue intl_set(JSContext *ctx, JSValueConst this_val, JSValueConst v)
{
	JSValue g = JS_GetGlobalObject(ctx);
	JS_DefinePropertyValueStr(ctx, g, "Intl", JS_DupValue(ctx, v), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
	JS_FreeValue(ctx, g);
	return JS_UNDEFINED;
}

/* A stand-in method: loads Intl (which replaces it), then calls the method that is there now. */
static JSValue stand_in(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
	JSValue g = JS_GetGlobalObject(ctx);
	JSValue intl = JS_GetPropertyStr(ctx, g, "Intl"); /* (loads it) */
	if (JS_IsException(intl)) { JS_FreeValue(ctx, g); return intl; }
	JS_FreeValue(ctx, intl);
	JSValue ctor = JS_GetPropertyStr(ctx, g, methods[magic].ctor);
	JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
	JSValue m = JS_GetPropertyStr(ctx, proto, methods[magic].method);
	JS_FreeValue(ctx, g);
	JS_FreeValue(ctx, ctor);
	JS_FreeValue(ctx, proto);
	static int depth;
	JSValue r;
	if (!JS_IsFunction(ctx, m) || depth > 4) r = JS_ThrowTypeError(ctx, "Intl: %s.prototype.%s is missing", methods[magic].ctor, methods[magic].method);
	else { depth++; r = JS_Call(ctx, m, this_val, argc, argv); depth--; }
	JS_FreeValue(ctx, m);
	return r;
}

void ossys_intl_install(JSContext *ctx)
{
	JSRuntime *rt = JS_GetRuntime(ctx);
	if (handle_class == 0) JS_NewClassID(rt, &handle_class);
	if (!JS_IsRegisteredClass(rt, handle_class))
		JS_NewClass(rt, handle_class, &(JSClassDef){ .class_name = "IntlHandle", .finalizer = handle_finalizer });
	JSValue g = JS_GetGlobalObject(ctx);
	JSAtom name = JS_NewAtom(ctx, "Intl");
	JS_DefinePropertyGetSet(ctx, g, name, JS_NewCFunction2(ctx, (JSCFunction *)intl_get, "get Intl", 0, JS_CFUNC_getter, 0),
		JS_NewCFunction2(ctx, (JSCFunction *)intl_set, "set Intl", 1, JS_CFUNC_setter, 0), JS_PROP_CONFIGURABLE);
	JS_FreeAtom(ctx, name);
	for (size_t i = 0; i < sizeof methods / sizeof methods[0]; i++) {
		JSValue ctor = JS_GetPropertyStr(ctx, g, methods[i].ctor);
		JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
		if (JS_IsObject(proto)) {
			/* (length 0, as the built-ins; intl.js gives each its own) */
			JSValue f = JS_NewCFunctionMagic(ctx, stand_in, methods[i].method, 0, JS_CFUNC_generic_magic, (int)i);
			JS_DefinePropertyValueStr(ctx, proto, methods[i].method, f, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
		}
		JS_FreeValue(ctx, proto);
		JS_FreeValue(ctx, ctor);
	}
	JS_FreeValue(ctx, g);
}
