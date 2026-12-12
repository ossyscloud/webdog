/*
 * WebDog's text (OSSys): see wd_text.h.
 *
 * A string is cut into pieces: each run of characters between spaces at one
 * bidirectional level, and each space. A piece is shaped once, by HarfBuzz
 * with its own font functions over the face's tables as FreeType reads them
 * (so web fonts in WOFF and WOFF2 too), and kept in a cache keyed by the face,
 * the size, the direction and the text, so that layout's many measurements of
 * the same words shape nothing again. A glyph's advance is FreeType's hinted
 * advance (what NetSurf drew with before) plus what shaping changed of the
 * font's own advance (kerning, marks set on their bases), so text without
 * kerning is as wide as it was, to the pixel.
 *
 * Within a piece, each character is drawn from the face chosen, or else from
 * the first installed face that has it (the web font's own fallback face
 * first, then the front end's faces, then every font file found), found once
 * for a face and a character.
 *
 * The bidirectional algorithm (Unicode's UAX #9) is ours, for one paragraph
 * level: the weak and neutral types resolved, the implicit levels, trailing
 * white space at the paragraph's level, and the pieces reversed by level. Not
 * here: explicit embeddings, overrides and isolates by control characters (they
 * are ignored), bracket pairs (N0), and the characters' bidirectional classes
 * come from their general category and script, not Unicode's own table.
 *
 * This file is part of WebDog, OSSys's web browser based on NetSurf.
 * Licence: GPL-2.0-only, as NetSurf's.
 */

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H
#include <hb.h>

#include "wd_text.h"

static FTC_Manager mgr;
static FTC_CMapCache cmaps;
static FTC_ImageCache images;
static FTC_FaceID (*face_for_file)(const char *path);
static char *font_dirs;
static hb_unicode_funcs_t *ufuncs;
static hb_buffer_t *hbuf;

/* ---- faces ------------------------------------------------------------- */

struct range {
	uint32_t first, last;
};

struct face {
	struct face *next;
	FTC_FaceID id;
	char *path;          /* (candidates for fallback) */
	bool bold;
	bool shaped;         /* tried to make hb */
	hb_font_t *hb;       /* NULL: not an OpenType face; glyphs by cmap */
	int scale;           /* hb's scale now */
	bool covered;        /* cov made */
	struct range *cov;
	int ncov;
};

#define FACE_BUCKETS 64
static struct face *faces[FACE_BUCKETS];

static struct face *face_of(FTC_FaceID id)
{
	unsigned h = ((uintptr_t) id >> 4) & (FACE_BUCKETS - 1);
	struct face *fc;
	for (fc = faces[h]; fc != NULL; fc = fc->next)
		if (fc->id == id)
			return fc;
	fc = calloc(1, sizeof *fc);
	if (fc == NULL)
		return NULL;
	fc->id = id;
	fc->next = faces[h];
	faces[h] = fc;
	return fc;
}

/* HarfBuzz reads a face's tables through FreeType, which has unpacked WOFF and
 * WOFF2 already. */
static hb_blob_t *face_table(hb_face_t *hbface, hb_tag_t tag, void *pw)
{
	FT_Face ft;
	FT_ULong len = 0;
	FT_Byte *buf;
	(void) hbface;
	if (FTC_Manager_LookupFace(mgr, (FTC_FaceID) pw, &ft) != 0 ||
			!FT_IS_SFNT(ft) ||
			FT_Load_Sfnt_Table(ft, tag, 0, NULL, &len) != 0 || len == 0)
		return NULL;
	buf = malloc(len);
	if (buf == NULL)
		return NULL;
	if (FT_Load_Sfnt_Table(ft, tag, 0, buf, &len) != 0) {
		free(buf);
		return NULL;
	}
	return hb_blob_create((const char *) buf, len, HB_MEMORY_MODE_WRITABLE,
			buf, free);
}

static hb_font_t *face_hb(struct face *fc, int scale)
{
	if (!fc->shaped) {
		FT_Face ft;
		fc->shaped = true;
		if (FTC_Manager_LookupFace(mgr, fc->id, &ft) == 0 &&
				FT_IS_SFNT(ft)) {
			hb_face_t *hf = hb_face_create_for_tables(face_table,
					fc->id, NULL);
			hb_face_set_upem(hf, ft->units_per_EM);
			fc->hb = hb_font_create(hf);
			hb_face_destroy(hf);
		}
	}
	if (fc->hb != NULL && fc->scale != scale) {
		hb_font_set_scale(fc->hb, scale, scale);
		fc->scale = scale;
	}
	return fc->hb;
}

/* The characters a face has, as ranges (made once). */
static bool covers(struct face *fc, uint32_t c)
{
	int lo = 0, hi;
	if (!fc->covered) {
		FT_Face ft;
		fc->covered = true;
		if (FTC_Manager_LookupFace(mgr, fc->id, &ft) == 0 &&
				ft->charmap != NULL &&
				ft->charmap->encoding == FT_ENCODING_UNICODE) {
			int cap = 0;
			FT_UInt g;
			FT_ULong ch = FT_Get_First_Char(ft, &g);
			while (g != 0) {
				if (fc->ncov > 0 && fc->cov[fc->ncov - 1].last + 1 == ch) {
					fc->cov[fc->ncov - 1].last = ch;
				} else {
					if (fc->ncov == cap) {
						struct range *r = realloc(fc->cov,
								(cap = cap ? cap * 2 : 64) * sizeof *r);
						if (r == NULL)
							break;
						fc->cov = r;
					}
					fc->cov[fc->ncov].first = fc->cov[fc->ncov].last = ch;
					fc->ncov++;
				}
				ch = FT_Get_Next_Char(ft, ch, &g);
			}
		}
	}
	hi = fc->ncov - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (c < fc->cov[mid].first)
			hi = mid - 1;
		else if (c > fc->cov[mid].last)
			lo = mid + 1;
		else
			return true;
	}
	return false;
}

/* The faces a character may come from when the face chosen lacks it. */
static struct face **cands;
static int ncands, capcands;
static bool scanned;

static void add_cand(FTC_FaceID id, const char *path, bool bold)
{
	struct face *fc;
	int i;
	if (id == NULL)
		return;
	for (i = 0; i < ncands; i++)
		if (cands[i]->id == id ||
				(path && cands[i]->path && strcmp(cands[i]->path, path) == 0))
			return;
	if (ncands == capcands) {
		struct face **c = realloc(cands, (capcands = capcands ? capcands * 2 : 32) * sizeof *c);
		if (c == NULL)
			return;
		cands = c;
	}
	fc = face_of(id);
	if (fc == NULL)
		return;
	if (path != NULL && fc->path == NULL)
		fc->path = strdup(path);
	fc->bold = bold;
	cands[ncands++] = fc;
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(char * const *) a, *(char * const *) b);
}

static bool is_font_file(const char *name)
{
	size_t l = strlen(name);
	return l > 4 && (strcasecmp(name + l - 4, ".ttf") == 0 ||
			strcasecmp(name + l - 4, ".otf") == 0 ||
			strcasecmp(name + l - 4, ".ttc") == 0);
}

static void scan_dir(const char *dir, int depth, char ***list, int *n, int *cap)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	if (d == NULL)
		return;
	while ((e = readdir(d)) != NULL) {
		char path[1024];
		struct stat st;
		if (e->d_name[0] == '.')
			continue;
		if ((size_t) snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= sizeof path)
			continue;
		if (stat(path, &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth > 0)
				scan_dir(path, depth - 1, list, n, cap);
		} else if (is_font_file(e->d_name)) {
			if (*n == *cap) {
				char **l = realloc(*list, (*cap = *cap ? *cap * 2 : 32) * sizeof *l);
				if (l == NULL)
					break;
				*list = l;
			}
			(*list)[(*n)++] = strdup(path);
		}
	}
	closedir(d);
}

/* Every font file in the directories, in order of name: once, when a
 * character is first in none of the front end's faces. */
static void scan_fonts(void)
{
	char **list = NULL, *dirs, *dir, *save = NULL;
	int n = 0, cap = 0, i;
	scanned = true;
	if (font_dirs == NULL || face_for_file == NULL)
		return;
	dirs = strdup(font_dirs);
	for (dir = strtok_r(dirs, ":", &save); dir != NULL; dir = strtok_r(NULL, ":", &save))
		if (strchr(dir, '$') == NULL)
			scan_dir(dir, 1, &list, &n, &cap);
	free(dirs);
	qsort(list, n, sizeof *list, cmp_str);
	for (i = 0; i < n; i++) {
		if (list[i] != NULL && (i == 0 || strcmp(list[i], list[i - 1]) != 0)) {
			bool known = false;
			for (int k = 0; k < ncands; k++)
				if (cands[k]->path && strcmp(cands[k]->path, list[i]) == 0)
					known = true;
			if (!known) {
				FTC_FaceID id = face_for_file(list[i]);
				add_cand(id, list[i], strstr(list[i], "Bold") != NULL);
			}
		}
	}
	for (i = 0; i < n; i++)
		free(list[i]);
	free(list);
}

static bool has_glyph(FTC_FaceID id, uint32_t c)
{
	return FTC_CMapCache_Lookup(cmaps, id, -1, c) != 0;
}

/* The face a character comes from when the face chosen lacks it, found once
 * for a face and a character. */
struct fallback {
	FTC_FaceID face;
	uint32_t c;
	FTC_FaceID from;
};
static struct fallback *fallbacks;
static unsigned nfallbacks, capfallbacks; /* (capfallbacks: a power of two) */

static unsigned fallback_hash(FTC_FaceID face, uint32_t c)
{
	return (unsigned) (((uintptr_t) face >> 3) * 2654435761u) ^ (c * 40503u);
}

static FTC_FaceID fallback_find(const struct wdt_font *f, uint32_t c)
{
	unsigned i;
	FTC_FaceID from = NULL;
	int pass, k;
	if (capfallbacks > 0) {
		for (i = fallback_hash(f->face, c) & (capfallbacks - 1); fallbacks[i].face != NULL;
				i = (i + 1) & (capfallbacks - 1))
			if (fallbacks[i].face == f->face && fallbacks[i].c == c)
				return fallbacks[i].from;
	}
	if (f->plain != NULL && has_glyph(f->plain, c))
		from = f->plain;
	for (pass = 0; from == NULL && pass < 3; pass++) {
		if (pass == 2) {
			if (scanned)
				break;
			scan_fonts();
		}
		for (k = 0; from == NULL && k < ncands; k++) {
			/* (a face of the same boldness first) */
			if (pass < 2 && cands[k]->bold != (pass == 0 ? (f->flags & WDT_BOLD) != 0 :
					!(f->flags & WDT_BOLD)))
				continue;
			if (pass == 2 && k < ncands && cands[k]->covered)
				continue;
			if (cands[k]->id != f->face && covers(cands[k], c) && has_glyph(cands[k]->id, c))
				from = cands[k]->id;
		}
	}
	if (from == NULL)
		from = f->face;
	if ((nfallbacks + 1) * 2 > capfallbacks) {
		unsigned cap = capfallbacks ? capfallbacks * 2 : 1024, j;
		struct fallback *t = calloc(cap, sizeof *t);
		if (t == NULL)
			return from;
		for (j = 0; j < capfallbacks; j++) {
			if (fallbacks[j].face == NULL)
				continue;
			for (i = fallback_hash(fallbacks[j].face, fallbacks[j].c) & (cap - 1);
					t[i].face != NULL; i = (i + 1) & (cap - 1))
				;
			t[i] = fallbacks[j];
		}
		free(fallbacks);
		fallbacks = t;
		capfallbacks = cap;
	}
	for (i = fallback_hash(f->face, c) & (capfallbacks - 1); fallbacks[i].face != NULL;
			i = (i + 1) & (capfallbacks - 1))
		;
	fallbacks[i].face = f->face;
	fallbacks[i].c = c;
	fallbacks[i].from = from;
	nfallbacks++;
	return from;
}

static bool is_mark(uint32_t c)
{
	hb_unicode_general_category_t gc;
	if (c < 0x300)
		return false;
	if (c == 0x200c || c == 0x200d || (c >= 0xfe00 && c <= 0xfe0f) ||
			(c >= 0xe0100 && c <= 0xe01ef))
		return true;
	gc = hb_unicode_general_category(ufuncs, c);
	return gc == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK ||
		gc == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK ||
		gc == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK;
}

static FTC_FaceID face_for(const struct wdt_font *f, uint32_t c, FTC_FaceID prev)
{
	if (c < 0x20 || c == 0x7f)
		return f->face;
	if (prev != NULL && prev != f->face && is_mark(c) && has_glyph(prev, c))
		return prev;
	if (has_glyph(f->face, c))
		return f->face;
	return fallback_find(f, c);
}

/* ---- UTF-8 ------------------------------------------------------------- */

static uint32_t next_char(const char *s, size_t n, size_t *i)
{
	const unsigned char *p = (const unsigned char *) s + *i;
	size_t left = n - *i;
	uint32_t c = p[0];
	if (c < 0x80) {
		*i += 1;
		return c;
	}
	if (c >= 0xc2 && c < 0xe0 && left >= 2 && (p[1] & 0xc0) == 0x80) {
		*i += 2;
		return ((c & 0x1f) << 6) | (p[1] & 0x3f);
	}
	if (c >= 0xe0 && c < 0xf0 && left >= 3 && (p[1] & 0xc0) == 0x80 &&
			(p[2] & 0xc0) == 0x80) {
		*i += 3;
		return ((c & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f);
	}
	if (c >= 0xf0 && c < 0xf5 && left >= 4 && (p[1] & 0xc0) == 0x80 &&
			(p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
		*i += 4;
		return ((c & 0x07) << 18) | ((p[1] & 0x3f) << 12) |
			((p[2] & 0x3f) << 6) | (p[3] & 0x3f);
	}
	*i += 1;
	return 0xfffd;
}

/* ---- the bidirectional algorithm ---------------------------------------- */

enum { BL, BR, BAL, BEN, BES, BET, BAN, BCS, BNSM, BBN, BB, BS, BWS, BON };

static const uint8_t ascii_class[128] = {
	BBN, BBN, BBN, BBN, BBN, BBN, BBN, BBN, BBN, BS, BB, BS, BWS, BB, BBN, BBN,
	BBN, BBN, BBN, BBN, BBN, BBN, BBN, BBN, BBN, BBN, BBN, BBN, BB, BB, BB, BS,
	BWS, BON, BON, BET, BET, BET, BON, BON, BON, BON, BON, BES, BCS, BES, BCS, BCS,
	BEN, BEN, BEN, BEN, BEN, BEN, BEN, BEN, BEN, BEN, BCS, BON, BON, BON, BON, BON,
	BON, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL,
	BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BON, BON, BON, BON, BON,
	BON, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL,
	BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BL, BON, BON, BON, BON, BBN,
};

static int bidi_class(uint32_t c)
{
	hb_unicode_general_category_t gc;
	if (c < 0x80)
		return ascii_class[c];
	switch (c) {
	case 0x200e: return BL;
	case 0x200f: return BR;
	case 0x061c: return BAL;
	case 0x00a0: case 0x202f: case 0x060c: case 0x2044: case 0xfe50: case 0xfe52:
	case 0xfe55: case 0xff0c: case 0xff0e: case 0xff0f: case 0xff1a:
		return BCS;
	case 0x00b0: case 0x00b1: case 0x066a: case 0x2030: case 0x2031: case 0x2032:
	case 0x2033: case 0x2034: case 0x2052: case 0x212e: case 0x2213:
		return BET;
	case 0x00b2: case 0x00b3: case 0x00b9:
		return BEN;
	case 0x2028: return BWS;
	case 0x2029: case 0x0085: return BB;
	}
	if ((c >= 0x0660 && c <= 0x0669) || c == 0x066b || c == 0x066c ||
			(c >= 0x0600 && c <= 0x0605) || c == 0x06dd || c == 0x08e2 ||
			(c >= 0x10d30 && c <= 0x10d39))
		return BAN;
	if ((c >= 0x06f0 && c <= 0x06f9) || (c >= 0x2070 && c <= 0x2079) ||
			(c >= 0x2080 && c <= 0x2089) || (c >= 0xff10 && c <= 0xff19) ||
			(c >= 0x1d7ce && c <= 0x1d7ff))
		return BEN;
	if ((c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
		return BBN;
	gc = hb_unicode_general_category(ufuncs, c);
	switch (gc) {
	case HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK:
	case HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK:
		return BNSM;
	case HB_UNICODE_GENERAL_CATEGORY_FORMAT:
	case HB_UNICODE_GENERAL_CATEGORY_CONTROL:
		return BBN;
	case HB_UNICODE_GENERAL_CATEGORY_SPACE_SEPARATOR:
	case HB_UNICODE_GENERAL_CATEGORY_LINE_SEPARATOR:
		return BWS;
	case HB_UNICODE_GENERAL_CATEGORY_PARAGRAPH_SEPARATOR:
		return BB;
	case HB_UNICODE_GENERAL_CATEGORY_CURRENCY_SYMBOL:
		return BET;
	case HB_UNICODE_GENERAL_CATEGORY_UPPERCASE_LETTER:
	case HB_UNICODE_GENERAL_CATEGORY_LOWERCASE_LETTER:
	case HB_UNICODE_GENERAL_CATEGORY_TITLECASE_LETTER:
	case HB_UNICODE_GENERAL_CATEGORY_MODIFIER_LETTER:
	case HB_UNICODE_GENERAL_CATEGORY_OTHER_LETTER:
	case HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK:
	case HB_UNICODE_GENERAL_CATEGORY_LETTER_NUMBER:
	case HB_UNICODE_GENERAL_CATEGORY_DECIMAL_NUMBER:
	case HB_UNICODE_GENERAL_CATEGORY_PRIVATE_USE: {
		hb_script_t sc;
		if (gc == HB_UNICODE_GENERAL_CATEGORY_PRIVATE_USE)
			return BL;
		sc = hb_unicode_script(ufuncs, c);
		if (hb_script_get_horizontal_direction(sc) != HB_DIRECTION_RTL)
			return BL;
		if (sc == HB_SCRIPT_ARABIC || sc == HB_SCRIPT_SYRIAC ||
				sc == HB_SCRIPT_THAANA || sc == HB_SCRIPT_HANIFI_ROHINGYA)
			return BAL;
		return BR;
	}
	case HB_UNICODE_GENERAL_CATEGORY_UNASSIGNED:
		/* (unassigned code points in the blocks of scripts written
		 * right to left are R and AL; elsewhere L) */
		if ((c >= 0x0590 && c <= 0x05ff) || (c >= 0x07c0 && c <= 0x085f) ||
				(c >= 0xfb1d && c <= 0xfb4f) ||
				(c >= 0x10800 && c <= 0x10fff) || (c >= 0x1e800 && c <= 0x1edff))
			return BR;
		if ((c >= 0x0600 && c <= 0x07bf) || (c >= 0x0860 && c <= 0x08ff) ||
				(c >= 0xfb50 && c <= 0xfdcf) || (c >= 0xfdf0 && c <= 0xfdff) ||
				(c >= 0xfe70 && c <= 0xfeff) || (c >= 0x1ee00 && c <= 0x1eeff))
			return BAL;
		return BL;
	default:
		return BON;
	}
}

/* Whether a string may have anything written right to left in it: the
 * blocks of those scripts and the marks that say so (a quick look at bytes). */
static bool may_be_rtl(const char *s, size_t n)
{
	const unsigned char *p = (const unsigned char *) s;
	size_t i;
	for (i = 0; i < n; i++) {
		unsigned char b = p[i];
		if (b < 0xd6)
			continue;
		if (b <= 0xdf)
			return true;                       /* U+0580..U+07FF */
		if (b == 0xe0 && i + 1 < n && p[i + 1] >= 0xa0 && p[i + 1] <= 0xa3)
			return true;                       /* U+0800..U+08FF */
		if (b == 0xe2 && i + 2 < n && ((p[i + 1] == 0x80 &&
				(p[i + 2] == 0x8f || (p[i + 2] >= 0xab && p[i + 2] <= 0xae))) ||
				(p[i + 1] == 0x81 && p[i + 2] >= 0xa6 && p[i + 2] <= 0xa9)))
			return true;                       /* RLM, RLE..RLO, isolates */
		if (b == 0xef && i + 1 < n && p[i + 1] >= 0xac && p[i + 1] <= 0xbb)
			return true;                       /* U+FB1D..U+FEFF (roughly) */
		if (b == 0xf0 && i + 2 < n && (p[i + 1] == 0x90 || p[i + 1] == 0x9e) &&
				p[i + 2] >= 0xa0)
			return true;                       /* U+10800.., U+1E800.. */
	}
	return false;
}

static int strong_dir(int t)
{
	return t == BL ? BL : (t == BR || t == BAL || t == BEN || t == BAN) ? BR : -1;
}

/* The level of each byte of a string (n bytes), in lev (n bytes), for a
 * paragraph left to right or right to left; false when every level is 0
 * (nothing to reverse, lev untouched). */
static bool bidi_levels(const char *s, size_t n, unsigned flags, uint8_t *lev)
{
	uint8_t small[2 * 256], *t = small, *orig, *cl;
	size_t m = 0, i, j, k;
	int para = (flags & WDT_RTL) ? 1 : 0, e = para ? BR : BL;
	bool any = false;

	if (flags & WDT_OVERRIDE) {
		if (!para)
			return false;
		memset(lev, 1, n);
		return true;
	}
	if (!para && !may_be_rtl(s, n))
		return false;
	for (i = 0; i < n; m++)
		next_char(s, n, &i);
	if (m > 256 && (t = malloc(2 * m)) == NULL)
		return false;
	orig = t + m;
	for (i = 0, k = 0; i < n; k++)
		orig[k] = t[k] = bidi_class(next_char(s, n, &i));

	/* W1 to W7 */
	for (k = 0; k < m; k++)
		if (t[k] == BNSM || t[k] == BBN)
			t[k] = k ? t[k - 1] : e;
	for (k = 0, j = e; k < m; k++) {
		if (t[k] == BL || t[k] == BR || t[k] == BAL)
			j = t[k];
		else if (t[k] == BEN && j == BAL)
			t[k] = BAN;
	}
	for (k = 0; k < m; k++)
		if (t[k] == BAL)
			t[k] = BR;
	for (k = 1; k + 1 < m; k++) {
		if (t[k] == BES && t[k - 1] == BEN && t[k + 1] == BEN)
			t[k] = BEN;
		else if (t[k] == BCS && t[k - 1] == t[k + 1] &&
				(t[k - 1] == BEN || t[k - 1] == BAN))
			t[k] = t[k - 1];
	}
	for (k = 0; k < m; ) {
		if (t[k] != BET) {
			k++;
			continue;
		}
		for (j = k; j < m && t[j] == BET; j++)
			;
		if ((k > 0 && t[k - 1] == BEN) || (j < m && t[j] == BEN))
			memset(t + k, BEN, j - k);
		k = j;
	}
	for (k = 0; k < m; k++)
		if (t[k] == BES || t[k] == BET || t[k] == BCS)
			t[k] = BON;
	for (k = 0, j = e; k < m; k++) {
		if (t[k] == BL || t[k] == BR)
			j = t[k];
		else if (t[k] == BEN && j == BL)
			t[k] = BL;
	}
	/* N1, N2 */
	for (k = 0; k < m; ) {
		int before, after;
		if (strong_dir(t[k]) >= 0) {
			k++;
			continue;
		}
		for (j = k; j < m && strong_dir(t[j]) < 0; j++)
			;
		before = k ? strong_dir(t[k - 1]) : e;
		after = j < m ? strong_dir(t[j]) : e;
		memset(t + k, before == after ? before : e, j - k);
		k = j;
	}
	/* I1, I2, and L1 */
	cl = t;
	for (k = 0; k < m; k++) {
		int l = para;
		if (para == 0)
			l = t[k] == BR ? 1 : (t[k] == BAN || t[k] == BEN) ? 2 : 0;
		else
			l = (t[k] == BL || t[k] == BAN || t[k] == BEN) ? 2 : 1;
		cl[k] = (uint8_t) l;
	}
	for (k = m; k > 0; k--) {
		if (orig[k - 1] == BWS || orig[k - 1] == BBN || orig[k - 1] == BNSM)
			cl[k - 1] = (uint8_t) para;
		else
			break;
	}
	for (k = 0; k < m; k++) {
		if (orig[k] == BS || orig[k] == BB) {
			cl[k] = (uint8_t) para;
			for (j = k; j > 0 && (orig[j - 1] == BWS || orig[j - 1] == BBN); j--)
				cl[j - 1] = (uint8_t) para;
		}
	}
	for (i = 0, k = 0; i < n; k++) {
		size_t at = i;
		next_char(s, n, &i);
		memset(lev + at, cl[k], i - at);
		if (cl[k])
			any = true;
	}
	if (t != small)
		free(t);
	return any;
}

/* L2: the order, left to right, of units at these levels. */
static void reorder(const uint8_t *level, int n, int *order)
{
	int hi = 0, lowodd = 255, l, i, j;
	for (i = 0; i < n; i++) {
		order[i] = i;
		if (level[i] > hi)
			hi = level[i];
		if ((level[i] & 1) && level[i] < lowodd)
			lowodd = level[i];
	}
	for (l = hi; l >= lowodd && l > 0; l--) {
		for (i = 0; i < n; ) {
			if (level[order[i]] < l) {
				i++;
				continue;
			}
			for (j = i; j < n && level[order[j]] >= l; j++)
				;
			for (int a = i, b = j - 1; a < b; a++, b--) {
				int x = order[a];
				order[a] = order[b];
				order[b] = x;
			}
			i = j;
		}
	}
}

/* ---- shaped pieces ------------------------------------------------------ */

struct glyph {
	FTC_FaceID face;
	FT_UInt gid;
	int32_t x;        /* 26.6, from the piece's left */
	int32_t y;        /* 26.6, up */
	uint32_t cluster; /* the byte its character starts at */
};

struct word {
	struct word *next;
	uint32_t hash;
	FTC_FaceID face, plain;
	FT_UInt size, dpi;
	FT_Int32 load;
	uint8_t rtl, bold;
	uint16_t len;
	int width;        /* pixels */
	unsigned n;
	struct glyph *g;
	char text[];
};

#define WORD_BUCKETS 8192
#define WORD_MAX 32768
#define PIECE_MAX 255
static struct word *words[WORD_BUCKETS];
static unsigned nwords;

static void words_flush(void)
{
	for (unsigned i = 0; i < WORD_BUCKETS; i++) {
		struct word *w = words[i], *nx;
		for (; w != NULL; w = nx) {
			nx = w->next;
			free(w);
		}
		words[i] = NULL;
	}
	nwords = 0;
}

static FT_Glyph glyph_image(const struct wdt_font *f, FTC_FaceID face, FT_UInt gid)
{
	FTC_ScalerRec sc;
	FT_Glyph g;
	sc.face_id = face;
	sc.width = sc.height = f->size;
	sc.pixel = 0;
	sc.x_res = sc.y_res = f->dpi;
	if (FTC_ImageCache_LookupScaler(images, &sc, f->load, gid, &g, NULL) != 0)
		return NULL;
	return g;
}

static struct glyph *tmp;
static unsigned captmp;

static bool tmp_room(unsigned n)
{
	if (n <= captmp)
		return true;
	struct glyph *g = realloc(tmp, (n + 64) * sizeof *g);
	if (g == NULL)
		return false;
	tmp = g;
	captmp = n + 64;
	return true;
}

/* One run of a piece, one face and one script: shaped, its glyphs added at
 * *pen (26.6). */
static unsigned shape_run(const struct wdt_font *f, const char *t, size_t len,
		size_t from, size_t to, FTC_FaceID face, bool rtl, unsigned n,
		int32_t *pen)
{
	struct face *fc = face_of(face);
	int scale = (int) (((uint64_t) f->size * f->dpi + 36) / 72);
	hb_font_t *font = fc ? face_hb(fc, scale) : NULL;

	if (font == NULL) {
		/* (not an OpenType face: a glyph a character, as NetSurf drew;
		 * right to left, the last first) */
		size_t i = from;
		unsigned first = n, a, b;
		while (i < to) {
			size_t at = i;
			uint32_t c = next_char(t, len, &i);
			FT_UInt gid = FTC_CMapCache_Lookup(cmaps, face, -1, c);
			FT_Glyph g = glyph_image(f, face, gid);
			if (!tmp_room(n + 1))
				break;
			tmp[n].face = face;
			tmp[n].gid = gid;
			tmp[n].x = g != NULL ? (int32_t) (g->advance.x >> 16) * 64 : 0;
			tmp[n].y = 0;
			tmp[n].cluster = (uint32_t) at;
			n++;
		}
		if (rtl && n > first) {
			for (a = first, b = n - 1; a < b; a++, b--) {
				struct glyph x = tmp[a];
				tmp[a] = tmp[b];
				tmp[b] = x;
			}
		}
		for (a = first; a < n; a++) {
			int32_t adv = tmp[a].x;
			tmp[a].x = *pen;
			*pen += adv;
		}
		return n;
	}

	hb_buffer_clear_contents(hbuf);
	hb_buffer_set_direction(hbuf, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
	hb_buffer_add_utf8(hbuf, t, (int) len, (unsigned) from, (int) (to - from));
	hb_buffer_guess_segment_properties(hbuf);
	hb_shape(font, hbuf, NULL, 0);
	{
		unsigned gn, i;
		hb_glyph_info_t *info = hb_buffer_get_glyph_infos(hbuf, &gn);
		hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(hbuf, &gn);
		if (!tmp_room(n + gn))
			return n;
		for (i = 0; i < gn; i++) {
			FT_UInt gid = info[i].codepoint;
			int32_t adv = 0;
			if (pos[i].x_advance != 0) {
				FT_Glyph g = glyph_image(f, face, gid);
				hb_position_t nominal = hb_font_get_glyph_h_advance(font, gid);
				adv = (g ? (int32_t) (g->advance.x >> 16) * 64 : nominal) +
						(pos[i].x_advance - nominal);
			}
			tmp[n].face = face;
			tmp[n].gid = gid;
			tmp[n].x = *pen + pos[i].x_offset;
			tmp[n].y = pos[i].y_offset;
			tmp[n].cluster = info[i].cluster;
			n++;
			*pen += adv;
		}
	}
	return n;
}

static hb_script_t script_of(uint32_t c)
{
	if (c < 0x80)
		return ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') ? HB_SCRIPT_LATIN : HB_SCRIPT_COMMON;
	return hb_unicode_script(ufuncs, c);
}

static bool real_script(hb_script_t s)
{
	return s != HB_SCRIPT_COMMON && s != HB_SCRIPT_INHERITED && s != HB_SCRIPT_UNKNOWN;
}

/* A piece shaped: from the cache, or shaped now and kept. */
static struct word *word_get(const struct wdt_font *f, const char *t, size_t len, bool rtl)
{
	uint32_t h = 2166136261u;
	size_t i;
	struct word *w;
	unsigned b, n = 0;
	int32_t pen = 0;
	bool bold = (f->flags & WDT_BOLD) != 0;

	for (i = 0; i < len; i++)
		h = (h ^ (unsigned char) t[i]) * 16777619u;
	h ^= (uint32_t) ((uintptr_t) f->face >> 3) * 2654435761u;
	h ^= (f->size * 31u + f->dpi) * 2246822519u + (rtl ? 0x9e3779b9u : 0) +
		(uint32_t) ((uintptr_t) f->plain >> 3) + (uint32_t) f->load * 7u + bold;
	b = h & (WORD_BUCKETS - 1);
	for (w = words[b]; w != NULL; w = w->next)
		if (w->hash == h && w->len == len && w->face == f->face &&
				w->size == f->size && w->dpi == f->dpi && w->rtl == rtl &&
				w->plain == f->plain && w->load == f->load && w->bold == bold &&
				memcmp(w->text, t, len) == 0)
			return w;

	/* the characters' faces, and runs of one face and one script */
	{
		size_t at = 0, start = 0;
		FTC_FaceID cur = NULL, prev = NULL;
		hb_script_t sc = HB_SCRIPT_COMMON;
		struct { size_t from, to; FTC_FaceID face; } runs[64];
		int nr = 0, r;
		while (at < len) {
			size_t here = at;
			uint32_t c = next_char(t, len, &at);
			FTC_FaceID fc = face_for(f, c, prev);
			hb_script_t s = c < 0x80 && !(((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) ?
					HB_SCRIPT_COMMON : script_of(c);
			if (here > start && (fc != cur || (real_script(s) && real_script(sc) && s != sc))
					&& nr < 63) {
				runs[nr].from = start;
				runs[nr].to = here;
				runs[nr].face = cur;
				nr++;
				start = here;
				sc = HB_SCRIPT_COMMON;
			}
			if (real_script(s))
				sc = s;
			cur = fc;
			prev = fc;
		}
		if (len > start) {
			runs[nr].from = start;
			runs[nr].to = len;
			runs[nr].face = cur;
			nr++;
		}
		for (r = 0; r < nr; r++) {
			int k = rtl ? nr - 1 - r : r;
			n = shape_run(f, t, len, runs[k].from, runs[k].to, runs[k].face,
					rtl, n, &pen);
		}
	}

	if (nwords >= WORD_MAX)
		words_flush();
	w = malloc(sizeof *w + len + 7 + n * sizeof(struct glyph));
	if (w == NULL)
		return NULL;
	w->hash = h;
	w->face = f->face;
	w->plain = f->plain;
	w->size = f->size;
	w->dpi = f->dpi;
	w->load = f->load;
	w->rtl = rtl;
	w->bold = bold;
	w->len = (uint16_t) len;
	w->width = (pen + 32) >> 6;
	w->n = n;
	memcpy(w->text, t, len);
	w->g = (struct glyph *) (((uintptr_t) (w->text + len) + 7) & ~(uintptr_t) 7);
	memcpy(w->g, tmp, n * sizeof(struct glyph));
	w->next = words[b];
	words[b] = w;
	nwords++;
	return w;
}

/* ---- pieces of a string ------------------------------------------------- */

/* The next piece from at: a space, or what is up to the next space or level
 * change (at most PIECE_MAX bytes, cut at a character). */
static size_t piece_end(const char *s, size_t n, size_t at, const uint8_t *lev)
{
	size_t i = at + 1;
	if (s[at] == ' ')
		return i;
	while (i < n && s[i] != ' ' && (lev == NULL || lev[i] == lev[at])) {
		if (i - at >= PIECE_MAX && ((unsigned char) s[i] & 0xc0) != 0x80)
			break;
		i++;
	}
	return i;
}

/* A string's pieces with their levels (when they are to be reordered). */
struct pieces {
	size_t *at;
	uint8_t *level;
	int n;
	size_t small_at[64];
	uint8_t small_level[64];
	uint8_t small_lev[256];
	uint8_t *lev;
};

static bool pieces_make(struct pieces *p, const char *s, size_t n, unsigned flags)
{
	size_t i;
	int cap = 64;
	p->lev = n <= sizeof p->small_lev ? p->small_lev : malloc(n);
	p->at = p->small_at;
	p->level = p->small_level;
	p->n = 0;
	if (p->lev == NULL || !bidi_levels(s, n, flags, p->lev)) {
		if (p->lev != p->small_lev)
			free(p->lev);
		p->lev = NULL;
		return false;
	}
	for (i = 0; i < n; i = piece_end(s, n, i, p->lev)) {
		if (p->n == cap) {
			size_t *a;
			uint8_t *l;
			cap *= 2;
			a = p->at == p->small_at ? malloc(cap * sizeof *a) : realloc(p->at, cap * sizeof *a);
			if (a == NULL)
				break;
			if (p->at == p->small_at)
				memcpy(a, p->small_at, sizeof p->small_at);
			p->at = a;
			l = p->level == p->small_level ? malloc(cap) : realloc(p->level, cap);
			if (l == NULL)
				break;
			if (p->level == p->small_level)
				memcpy(l, p->small_level, sizeof p->small_level);
			p->level = l;
		}
		p->at[p->n] = i;
		p->level[p->n] = p->lev[i];
		p->n++;
	}
	return true;
}

static void pieces_free(struct pieces *p)
{
	if (p->lev != NULL && p->lev != p->small_lev)
		free(p->lev);
	if (p->at != p->small_at)
		free(p->at);
	if (p->level != p->small_level)
		free(p->level);
}

/* ---- the interface -------------------------------------------------------- */

void wdt_init(FTC_Manager manager, FTC_CMapCache cmap_cache, FTC_ImageCache image_cache,
		const struct wdt_face_info *list, int nlist, const char *dirs,
		FTC_FaceID (*make)(const char *path))
{
	int i;
	mgr = manager;
	cmaps = cmap_cache;
	images = image_cache;
	face_for_file = make;
	free(font_dirs);
	font_dirs = dirs ? strdup(dirs) : NULL;
	ufuncs = hb_unicode_funcs_get_default();
	if (hbuf == NULL)
		hbuf = hb_buffer_create();
	for (i = 0; i < nlist; i++)
		add_cand(list[i].id, list[i].path, list[i].bold);
}

int wdt_width(const struct wdt_font *f, const char *s, size_t n)
{
	struct pieces p;
	int width = 0;
	size_t i, e;
	if (n == 0)
		return 0;
	if (!pieces_make(&p, s, n, f->flags)) {
		for (i = 0; i < n; i = e) {
			struct word *w;
			e = piece_end(s, n, i, NULL);
			w = word_get(f, s + i, e - i, false);
			if (w != NULL)
				width += w->width;
		}
		return width;
	}
	for (int k = 0; k < p.n; k++) {
		struct word *w;
		i = p.at[k];
		e = k + 1 < p.n ? p.at[k + 1] : n;
		w = word_get(f, s + i, e - i, p.level[k] & 1);
		if (w != NULL)
			width += w->width;
	}
	pieces_free(&p);
	return width;
}

void wdt_split(const struct wdt_font *f, const char *s, size_t n, int x,
		size_t *offset, int *actual_x)
{
	struct pieces p;
	bool bidi = pieces_make(&p, s, n, f->flags);
	size_t i = 0, e, last_space = 0;
	int width = 0, last_space_x = 0, k = 0;

	while (i < n) {
		struct word *w;
		bool rtl = false;
		if (bidi) {
			e = k + 1 < p.n ? p.at[k + 1] : n;
			rtl = p.level[k] & 1;
			k++;
		} else {
			e = piece_end(s, n, i, NULL);
		}
		if (s[i] == ' ') {
			last_space = i;
			last_space_x = width;
		}
		w = word_get(f, s + i, e - i, rtl);
		if (w != NULL)
			width += w->width;
		if (width > x && last_space != 0) {
			*actual_x = last_space_x;
			*offset = last_space;
			if (bidi)
				pieces_free(&p);
			return;
		}
		i = e;
	}
	*actual_x = width;
	*offset = n;
	if (bidi)
		pieces_free(&p);
}

/* The pieces in the order they are drawn: calls fn for each with its x. */
typedef bool (*piece_fn)(void *pw, const struct word *w, size_t at, int x);

static void each_piece(const struct wdt_font *f, const char *s, size_t n,
		piece_fn fn, void *pw)
{
	struct pieces p;
	size_t i, e;
	int x = 0;
	if (n == 0)
		return;
	if (!pieces_make(&p, s, n, f->flags)) {
		for (i = 0; i < n; i = e) {
			struct word *w;
			e = piece_end(s, n, i, NULL);
			w = word_get(f, s + i, e - i, false);
			if (w == NULL)
				continue;
			if (!fn(pw, w, i, x))
				return;
			x += w->width;
		}
		return;
	}
	{
		int small[64], *order = p.n <= 64 ? small : malloc(p.n * sizeof *order);
		if (order != NULL) {
			reorder(p.level, p.n, order);
			for (int k = 0; k < p.n; k++) {
				int q = order[k];
				struct word *w;
				i = p.at[q];
				e = q + 1 < p.n ? p.at[q + 1] : n;
				w = word_get(f, s + i, e - i, p.level[q] & 1);
				if (w == NULL)
					continue;
				if (!fn(pw, w, i, x))
					break;
				x += w->width;
			}
			if (order != small)
				free(order);
		}
	}
	pieces_free(&p);
}

struct draw_ctx {
	const struct wdt_font *f;
	int x, y;
	wdt_glyph_fn fn;
	void *pw;
};

static bool draw_piece(void *pw, const struct word *w, size_t at, int x)
{
	struct draw_ctx *d = pw;
	(void) at;
	for (unsigned i = 0; i < w->n; i++) {
		const struct glyph *g = &w->g[i];
		FT_Glyph img = glyph_image(d->f, g->face, g->gid);
		if (img == NULL || img->format != FT_GLYPH_FORMAT_BITMAP)
			continue;
		d->fn(d->pw, (FT_BitmapGlyph) img, d->x + x + ((g->x + 32) >> 6),
				d->y - ((g->y + 32) >> 6));
	}
	return true;
}

void wdt_draw(const struct wdt_font *f, const char *s, size_t n, int x, int y,
		wdt_glyph_fn fn, void *pw)
{
	struct draw_ctx d = { f, x, y, fn, pw };
	each_piece(f, s, n, draw_piece, &d);
}

struct pos_ctx {
	int x;
	bool found;
	size_t offset;
	int actual_x;
	int best;
};

static void pos_try(struct pos_ctx *c, size_t offset, int x)
{
	int d = abs(x - c->x);
	if (!c->found || d < c->best) {
		c->found = true;
		c->best = d;
		c->offset = offset;
		c->actual_x = x;
	}
}

static bool pos_piece(void *pw, const struct word *w, size_t at, int x)
{
	struct pos_ctx *c = pw;
	unsigned i;
	/* the boundaries at each glyph's start, and the piece's two ends */
	if (!w->rtl) {
		pos_try(c, at, x);
		for (i = 0; i < w->n; i++)
			if (i == 0 || w->g[i].cluster != w->g[i - 1].cluster)
				pos_try(c, at + w->g[i].cluster, x + ((w->g[i].x + 32) >> 6));
		pos_try(c, at + w->len, x + w->width);
	} else {
		pos_try(c, at + w->len, x);
		for (i = 0; i < w->n; i++) {
			/* (a glyph's right edge is where its character starts) */
			int right = i + 1 < w->n ? (w->g[i + 1].x + 32) >> 6 : w->width;
			if (i + 1 == w->n || w->g[i].cluster != w->g[i + 1].cluster)
				pos_try(c, at + w->g[i].cluster, x + right);
		}
	}
	/* (what follows is further right) */
	return x + w->width < c->x;
}

void wdt_position(const struct wdt_font *f, const char *s, size_t n, int x,
		size_t *offset, int *actual_x)
{
	struct pos_ctx c = { x, false, 0, 0, 0 };
	each_piece(f, s, n, pos_piece, &c);
	*offset = c.found ? c.offset : 0;
	*actual_x = c.found ? c.actual_x : 0;
}

/* ---- a line's boxes --------------------------------------------------------- */

enum { UNIT_L, UNIT_R, UNIT_MIXED, UNIT_NEUTRAL };

static int text_kind(const char *s, size_t n)
{
	bool l = false, r = false;
	size_t i = 0;
	while (i < n) {
		uint32_t c = next_char(s, n, &i);
		int t = bidi_class(c);
		if (t == BL)
			l = true;
		else if (t == BR || t == BAL)
			r = true;
		if (l && r)
			return UNIT_MIXED;
	}
	return l ? UNIT_L : r ? UNIT_R : UNIT_NEUTRAL;
}

bool wdt_line_order(const struct wdt_item *items, int n, bool rtl, int *order)
{
	uint8_t small_kind[64], small_level[64], *kind, *level;
	int i, j, para = rtl ? 1 : 0;
	bool any = rtl, changed = false;

	if (n < 2)
		return false;
	if (!rtl) {
		for (i = 0; i < n && !any; i++)
			if (items[i].kind == WDT_TEXT && may_be_rtl(items[i].text, items[i].len))
				any = true;
		if (!any)
			return false;
	}
	kind = n <= 64 ? small_kind : malloc(n);
	level = n <= 64 ? small_level : malloc(n);
	if (kind == NULL || level == NULL)
		goto done;

	for (i = 0; i < n; i++)
		kind[i] = items[i].kind == WDT_TEXT ? text_kind(items[i].text, items[i].len) :
			UNIT_NEUTRAL;
	/* the units' levels; a neutral one between two of one direction takes
	 * it, else the paragraph's (the ends of inline elements: after) */
	for (i = 0; i < n; i++) {
		int before = para ? UNIT_R : UNIT_L, after = before, d;
		if (items[i].kind == WDT_OPEN || items[i].kind == WDT_CLOSE)
			continue;
		switch (kind[i]) {
		case UNIT_L: level[i] = para ? 2 : 0; continue;
		case UNIT_R: level[i] = 1; continue;
		case UNIT_MIXED: level[i] = (uint8_t) para; continue;
		}
		for (j = i - 1; j >= 0; j--)
			if (items[j].kind != WDT_OPEN && items[j].kind != WDT_CLOSE &&
					kind[j] != UNIT_NEUTRAL) {
				before = kind[j] == UNIT_MIXED ? (para ? UNIT_R : UNIT_L) : kind[j];
				break;
			}
		for (j = i + 1; j < n; j++)
			if (items[j].kind != WDT_OPEN && items[j].kind != WDT_CLOSE &&
					kind[j] != UNIT_NEUTRAL) {
				after = kind[j] == UNIT_MIXED ? (para ? UNIT_R : UNIT_L) : kind[j];
				break;
			}
		d = before == after ? before : (para ? UNIT_R : UNIT_L);
		level[i] = d == UNIT_R ? 1 : (para ? 2 : 0);
	}
	for (i = 0; i < n; i++) {
		if (items[i].kind == WDT_OPEN) {
			level[i] = (uint8_t) para;
			for (j = i + 1; j < n; j++)
				if (items[j].kind != WDT_OPEN && items[j].kind != WDT_CLOSE) {
					level[i] = level[j];
					break;
				}
		}
	}
	for (i = n - 1; i >= 0; i--) {
		if (items[i].kind == WDT_CLOSE) {
			level[i] = (uint8_t) para;
			for (j = i - 1; j >= 0; j--)
				if (items[j].kind != WDT_OPEN && items[j].kind != WDT_CLOSE) {
					level[i] = level[j];
					break;
				}
		}
	}
	reorder(level, n, order);
	/* an inline element's start on the left of its end */
	for (i = 0; i < n; i++) {
		int a = -1, b = -1;
		if (items[order[i]].kind != WDT_CLOSE || items[order[i]].partner < 0)
			continue;
		for (j = i + 1; j < n; j++)
			if (order[j] == items[order[i]].partner)
				b = j;
		a = i;
		if (b > a) {
			int x = order[a];
			order[a] = order[b];
			order[b] = x;
		}
	}
	for (i = 0; i < n; i++)
		if (order[i] != i)
			changed = true;
done:
	if (kind != small_kind)
		free(kind);
	if (level != small_level)
		free(level);
	return changed;
}
