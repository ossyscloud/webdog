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
 * for a face and a character. A directory's file "coverage" lists the
 * characters of its big fonts (CJK, colour emoji), which are then opened only
 * when one of those characters is wanted. Emoji, whole sequences of them, come
 * from the colour emoji font, whose bitmaps (one size) are scaled to the text's.
 * A line may break between ideographs, kana, hangul and emoji (wdt_split, and
 * the pieces: one a character there).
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
	bool indexed;        /* from a coverage index: opened only when wanted */
	bool dead;           /* an indexed face FreeType could not open */
	bool emoji;          /* the colour emoji face: chosen for emoji, not as an ordinary fallback */
	bool color;          /* colour bitmaps in fixed strikes (CBDT, sbix): drawn by scaling a strike */
	int strike;          /* its strike's size in pixels */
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
			hb_face_t *hf;
			if (FT_HAS_COLOR(ft) && FT_HAS_FIXED_SIZES(ft) &&
					ft->num_fixed_sizes > 0) {
				fc->color = true;
				fc->strike = (int) ((ft->available_sizes[0].y_ppem + 32) >> 6);
			}
			hf = hb_face_create_for_tables(face_table, fc->id, NULL);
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
		if ((cands[i]->id != NULL && cands[i]->id == id) ||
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

/* A directory's coverage index, a file named "coverage": a line a font file,
 * its name, "text" or "emoji", and the characters its character map has, as
 * hexadecimal ranges (first-last or one character, separated by commas).
 * Fonts in it are candidates that are opened only when a character they have
 * is wanted, so that a font of many megabytes (CJK, colour emoji), which the
 * image's files bring to the browser when first read, is read for a page that
 * wants it and for no other. */
struct idx {
	char *path;
	bool emoji;
	struct range *r;
	int n;
};
static struct idx *idxs;
static int nidx, capidx;
static char **idx_dirs;
static int nidx_dirs;

static void idx_add(char *dir, char *name, bool emoji, char *list)
{
	struct idx e;
	int cap = 0;
	char *p = list;
	size_t l = strlen(dir) + strlen(name) + 2;
	e.path = malloc(l);
	e.r = NULL;
	e.n = 0;
	e.emoji = emoji;
	if (e.path == NULL)
		return;
	snprintf(e.path, l, "%s/%s", dir, name);
	while (*p != '\0') {
		char *end;
		unsigned long a = strtoul(p, &end, 16), b = a;
		if (end == p)
			break;
		if (*end == '-')
			b = strtoul(end + 1, &end, 16);
		if (e.n == cap) {
			struct range *r = realloc(e.r, (cap = cap ? cap * 2 : 256) * sizeof *r);
			if (r == NULL)
				break;
			e.r = r;
		}
		e.r[e.n].first = (uint32_t) a;
		e.r[e.n].last = (uint32_t) b;
		e.n++;
		p = end;
		if (*p == ',')
			p++;
	}
	if (nidx == capidx) {
		struct idx *t = realloc(idxs, (capidx = capidx ? capidx * 2 : 4) * sizeof *t);
		if (t == NULL)
			return;
		idxs = t;
	}
	idxs[nidx++] = e;
}

static void idx_load(const char *dir)
{
	char path[1024], *line = NULL;
	size_t cap = 0;
	FILE *f;
	int i;
	for (i = 0; i < nidx_dirs; i++)
		if (strcmp(idx_dirs[i], dir) == 0)
			return;
	{
		char **t = realloc(idx_dirs, (nidx_dirs + 1) * sizeof *t);
		if (t == NULL)
			return;
		idx_dirs = t;
		idx_dirs[nidx_dirs++] = strdup(dir);
	}
	if ((size_t) snprintf(path, sizeof path, "%s/coverage", dir) >= sizeof path)
		return;
	f = fopen(path, "r");
	if (f == NULL)
		return;
	while (getline(&line, &cap, f) > 0) {
		char *name = line, *kind, *list;
		if (line[0] == '#')
			continue;
		kind = strchr(name, ' ');
		if (kind == NULL)
			continue;
		*kind++ = '\0';
		list = strchr(kind, ' ');
		if (list == NULL)
			continue;
		*list++ = '\0';
		list[strcspn(list, "\r\n")] = '\0';
		idx_add((char *) dir, name, strcmp(kind, "emoji") == 0, list);
	}
	free(line);
	fclose(f);
}

static const struct idx *idx_find(const char *path)
{
	for (int i = 0; i < nidx; i++)
		if (strcmp(idxs[i].path, path) == 0)
			return &idxs[i];
	return NULL;
}

/* A candidate from an index: no face yet, its coverage known. */
static void add_indexed(const char *path, const struct idx *e)
{
	struct face *fc;
	if (ncands == capcands) {
		struct face **c = realloc(cands, (capcands = capcands ? capcands * 2 : 32) * sizeof *c);
		if (c == NULL)
			return;
		cands = c;
	}
	fc = calloc(1, sizeof *fc);
	if (fc == NULL)
		return;
	fc->path = strdup(path);
	fc->cov = malloc((e->n ? e->n : 1) * sizeof *fc->cov);
	if (fc->path == NULL || fc->cov == NULL) {
		free(fc->path);
		free(fc->cov);
		free(fc);
		return;
	}
	memcpy(fc->cov, e->r, e->n * sizeof *fc->cov);
	fc->ncov = e->n;
	fc->covered = true;
	fc->indexed = true;
	fc->emoji = e->emoji;
	cands[ncands++] = fc;
}

/* The face of an indexed candidate, made when first wanted. */
static bool cand_open(struct face *fc)
{
	FTC_FaceID id;
	unsigned h;
	if (fc->id != NULL)
		return true;
	if (fc->dead || face_for_file == NULL)
		return false;
	id = face_for_file(fc->path);
	if (id == NULL) {
		fc->dead = true;
		return false;
	}
	fc->id = id;
	h = ((uintptr_t) id >> 4) & (FACE_BUCKETS - 1);
	fc->next = faces[h];
	faces[h] = fc;
	return true;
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
				const struct idx *e;
				char dirname[1024], *slash;
				strncpy(dirname, list[i], sizeof dirname - 1);
				dirname[sizeof dirname - 1] = '\0';
				slash = strrchr(dirname, '/');
				if (slash != NULL) {
					*slash = '\0';
					idx_load(dirname);
				}
				e = idx_find(list[i]);
				if (e != NULL) {
					add_indexed(list[i], e);
				} else {
					FTC_FaceID id = face_for_file(list[i]);
					add_cand(id, list[i], strstr(list[i], "Bold") != NULL);
				}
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

/* ---- emoji ------------------------------------------------------------------ */

/* The characters with Unicode's Emoji_Presentation property (emoji-data.txt):
 * drawn as emoji unless a variation selector says text. */
static const struct range emoji_pres[] = {
	{0x231a, 0x231b}, {0x23e9, 0x23ec}, {0x23f0, 0x23f0}, {0x23f3, 0x23f3},
	{0x25fd, 0x25fe}, {0x2614, 0x2615}, {0x2648, 0x2653}, {0x267f, 0x267f},
	{0x2693, 0x2693}, {0x26a1, 0x26a1}, {0x26aa, 0x26ab}, {0x26bd, 0x26be},
	{0x26c4, 0x26c5}, {0x26ce, 0x26ce}, {0x26d4, 0x26d4}, {0x26ea, 0x26ea},
	{0x26f2, 0x26f3}, {0x26f5, 0x26f5}, {0x26fa, 0x26fa}, {0x26fd, 0x26fd},
	{0x2705, 0x2705}, {0x270a, 0x270b}, {0x2728, 0x2728}, {0x274c, 0x274c},
	{0x274e, 0x274e}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797},
	{0x27b0, 0x27b0}, {0x27bf, 0x27bf}, {0x2b1b, 0x2b1c}, {0x2b50, 0x2b50},
	{0x2b55, 0x2b55}, {0x3297, 0x3297}, {0x3299, 0x3299}, {0x1f004, 0x1f004},
	{0x1f0cf, 0x1f0cf}, {0x1f18e, 0x1f18e}, {0x1f191, 0x1f19a}, {0x1f1e6, 0x1f1ff},
	{0x1f201, 0x1f201}, {0x1f21a, 0x1f21a}, {0x1f22f, 0x1f22f}, {0x1f232, 0x1f236},
	{0x1f238, 0x1f23a}, {0x1f250, 0x1f251}, {0x1f300, 0x1f320}, {0x1f32d, 0x1f335},
	{0x1f337, 0x1f37c}, {0x1f37e, 0x1f393}, {0x1f3a0, 0x1f3ca}, {0x1f3cf, 0x1f3d3},
	{0x1f3e0, 0x1f3f0}, {0x1f3f4, 0x1f3f4}, {0x1f3f8, 0x1f43e}, {0x1f440, 0x1f440},
	{0x1f442, 0x1f4fc}, {0x1f4ff, 0x1f53d}, {0x1f54b, 0x1f54e}, {0x1f550, 0x1f567},
	{0x1f57a, 0x1f57a}, {0x1f595, 0x1f596}, {0x1f5a4, 0x1f5a4}, {0x1f5fb, 0x1f64f},
	{0x1f680, 0x1f6c5}, {0x1f6cc, 0x1f6cc}, {0x1f6d0, 0x1f6d2}, {0x1f6d5, 0x1f6d8},
	{0x1f6dc, 0x1f6df}, {0x1f6eb, 0x1f6ec}, {0x1f6f4, 0x1f6fc}, {0x1f7e0, 0x1f7eb},
	{0x1f7f0, 0x1f7f0}, {0x1f90c, 0x1f93a}, {0x1f93c, 0x1f945}, {0x1f947, 0x1f9ff},
	{0x1fa70, 0x1fa7c}, {0x1fa80, 0x1fa8a}, {0x1fa8e, 0x1fac6}, {0x1fac8, 0x1fac8},
	{0x1facd, 0x1fadc}, {0x1fadf, 0x1faea}, {0x1faef, 0x1faf8},
};

static bool emoji_default(uint32_t c)
{
	int lo = 0, hi = (int) (sizeof emoji_pres / sizeof *emoji_pres) - 1;
	if (c < 0x231a)
		return false;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (c < emoji_pres[mid].first)
			hi = mid - 1;
		else if (c > emoji_pres[mid].last)
			lo = mid + 1;
		else
			return true;
	}
	return false;
}

/* The emoji font's face for a character it has, or NULL (no emoji font, or it
 * lacks the character). The fonts are looked for when this is first asked, so
 * a page with no emoji looks for nothing. */
static FTC_FaceID emoji_face_for(uint32_t c)
{
	if (!scanned)
		scan_fonts();
	for (int k = 0; k < ncands; k++)
		if (cands[k]->emoji && covers(cands[k], c) && cand_open(cands[k]) &&
				has_glyph(cands[k]->id, c))
			return cands[k]->id;
	return NULL;
}

/* Whether the character at the start of an emoji: one with emoji presentation,
 * or any followed by U+FE0F, or a digit, # or * followed by a keycap. (t, at):
 * the string and the offset after the character. */
static bool emoji_start(const char *t, size_t len, size_t at, uint32_t c)
{
	const unsigned char *p = (const unsigned char *) t + at;
	if (c < 0xa9) {
		if (!((c >= '0' && c <= '9') || c == '#' || c == '*'))
			return false;
	} else if (emoji_default(c)) {
		return true;
	}
	return (at + 3 <= len && p[0] == 0xef && p[1] == 0xb8 && p[2] == 0x8f) ||
		(c < 0xa9 && at + 6 <= len && p[0] == 0xef && p[1] == 0xb8 && p[2] == 0x8f &&
			p[3] == 0xe2 && p[4] == 0x83 && p[5] == 0xa3) ||
		(c < 0xa9 && at + 3 <= len && p[0] == 0xe2 && p[1] == 0x83 && p[2] == 0xa3);
}

/* Whether a character continues the emoji before it: the joiner, the variation
 * selector, a skin tone, the tags of a flag, the keycap, and what follows a
 * joiner. */
static bool emoji_joins(uint32_t c, uint32_t prev)
{
	return c == 0x200d || c == 0xfe0f || c == 0x20e3 ||
		(c >= 0x1f3fb && c <= 0x1f3ff) || (c >= 0xe0020 && c <= 0xe007f) ||
		prev == 0x200d;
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
			/* (a face of the same boldness first; the emoji face
			 * is for emoji) */
			if (cands[k]->emoji)
				continue;
			if (pass < 2 && cands[k]->bold != (pass == 0 ? (f->flags & WDT_BOLD) != 0 :
					!(f->flags & WDT_BOLD)))
				continue;
			if (pass == 2 && k < ncands && cands[k]->covered && !cands[k]->indexed)
				continue;
			if (cands[k]->id != f->face && covers(cands[k], c) &&
					cand_open(cands[k]) && has_glyph(cands[k]->id, c))
				from = cands[k]->id;
		}
	}
	/* (a character that is only in the emoji font: that, in colour, over a box) */
	if (from == NULL && (from = emoji_face_for(c)) == NULL)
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
#define RUNS_MAX 128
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

/* ---- colour bitmaps ----------------------------------------------------------- */

/* A colour face (CBDT, sbix) has bitmaps at one size, which are scaled to
 * the text's: each glyph at each size once, by averaging the pixels of the
 * strike that fall in each of the new ones (premultiplied, as FreeType gives
 * them). What is returned is a bitmap glyph, its pixel mode BGRA. */
struct cglyph {
	struct cglyph *next;
	FTC_FaceID face;
	FT_UInt gid;
	unsigned px;      /* the size, 26.6 pixels */
	FT_BitmapGlyphRec g;
	uint8_t pix[];
};
#define CGLYPH_BUCKETS 128
#define CGLYPH_MAX 1024
static struct cglyph *cglyphs[CGLYPH_BUCKETS];
static unsigned ncglyphs;

static void cglyphs_flush(void)
{
	for (unsigned i = 0; i < CGLYPH_BUCKETS; i++) {
		struct cglyph *c = cglyphs[i], *nx;
		for (; c != NULL; c = nx) {
			nx = c->next;
			free(c);
		}
		cglyphs[i] = NULL;
	}
	ncglyphs = 0;
}

static FT_Glyph color_glyph(const struct wdt_font *f, struct face *fc, FT_UInt gid)
{
	unsigned px = (unsigned) (((uint64_t) f->size * f->dpi + 36) / 72);
	unsigned b = (((uintptr_t) fc->id >> 4) * 31u + gid * 2654435761u + px) % CGLYPH_BUCKETS;
	struct cglyph *c;
	FTC_ScalerRec sc;
	FT_Glyph g;
	FT_BitmapGlyph bg;
	uint64_t s16;
	int dw, dh, x, y;

	for (c = cglyphs[b]; c != NULL; c = c->next)
		if (c->face == fc->id && c->gid == gid && c->px == px)
			return (FT_Glyph) &c->g;
	sc.face_id = fc->id;
	sc.width = sc.height = (FT_UInt) fc->strike;
	sc.pixel = 1;
	sc.x_res = sc.y_res = 0;
	if (FTC_ImageCache_LookupScaler(images, &sc, FT_LOAD_RENDER | FT_LOAD_COLOR,
			gid, &g, NULL) != 0 || g->format != FT_GLYPH_FORMAT_BITMAP)
		return NULL;
	bg = (FT_BitmapGlyph) g;
	if (bg->bitmap.pixel_mode != FT_PIXEL_MODE_BGRA || bg->bitmap.width == 0 ||
			bg->bitmap.rows == 0 || fc->strike <= 0)
		return NULL;
	/* (16.16: pixels per strike pixel) */
	s16 = ((uint64_t) px * 1024) / (unsigned) fc->strike;
	dw = (int) ((bg->bitmap.width * s16 + 32768) >> 16);
	dh = (int) ((bg->bitmap.rows * s16 + 32768) >> 16);
	if (dw < 1) dw = 1;
	if (dh < 1) dh = 1;
	if (dw > 1024 || dh > 1024)
		return NULL;
	if (ncglyphs >= CGLYPH_MAX) {
		cglyphs_flush();
		b = (((uintptr_t) fc->id >> 4) * 31u + gid * 2654435761u + px) % CGLYPH_BUCKETS;
	}
	c = calloc(1, sizeof *c + (size_t) dw * dh * 4);
	if (c == NULL)
		return NULL;
	for (y = 0; y < dh; y++) {
		int y0 = (int) ((int64_t) y * bg->bitmap.rows / dh);
		int y1 = (int) (((int64_t) (y + 1) * bg->bitmap.rows + dh - 1) / dh);
		if (y1 <= y0) y1 = y0 + 1;
		if (y1 > (int) bg->bitmap.rows) y1 = bg->bitmap.rows;
		for (x = 0; x < dw; x++) {
			int x0 = (int) ((int64_t) x * bg->bitmap.width / dw);
			int x1 = (int) (((int64_t) (x + 1) * bg->bitmap.width + dw - 1) / dw);
			unsigned sum[4] = {0, 0, 0, 0}, n = 0;
			int xx, yy, k;
			if (x1 <= x0) x1 = x0 + 1;
			if (x1 > (int) bg->bitmap.width) x1 = bg->bitmap.width;
			for (yy = y0; yy < y1; yy++) {
				const uint8_t *row = bg->bitmap.buffer + (size_t) yy * bg->bitmap.pitch;
				for (xx = x0; xx < x1; xx++, n++)
					for (k = 0; k < 4; k++)
						sum[k] += row[xx * 4 + k];
			}
			for (k = 0; k < 4; k++)
				c->pix[((size_t) y * dw + x) * 4 + k] = n ? (uint8_t) ((sum[k] + n / 2) / n) : 0;
		}
	}
	c->face = fc->id;
	c->gid = gid;
	c->px = px;
	c->g.root.format = FT_GLYPH_FORMAT_BITMAP;
	c->g.left = (int) (((int64_t) bg->left * (int64_t) s16 + (bg->left < 0 ? -32768 : 32768)) >> 16);
	c->g.top = (int) (((int64_t) bg->top * (int64_t) s16 + 32768) >> 16);
	c->g.bitmap.rows = (unsigned) dh;
	c->g.bitmap.width = (unsigned) dw;
	c->g.bitmap.pitch = dw * 4;
	c->g.bitmap.buffer = c->pix;
	c->g.bitmap.num_grays = 256;
	c->g.bitmap.pixel_mode = FT_PIXEL_MODE_BGRA;
	c->next = cglyphs[b];
	cglyphs[b] = c;
	ncglyphs++;
	return (FT_Glyph) &c->g;
}

static FT_Glyph glyph_image(const struct wdt_font *f, FTC_FaceID face, FT_UInt gid)
{
	FTC_ScalerRec sc;
	FT_Glyph g;
	struct face *fc = face_of(face);
	if (fc != NULL && fc->color)
		return color_glyph(f, fc, gid);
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
				/* (a colour face's glyphs are as wide as the font says) */
				FT_Glyph g = fc->color ? NULL : glyph_image(f, face, gid);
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
	{
		hb_script_t sc = hb_unicode_script(ufuncs, c);
		/* (Han, kana and bopomofo are written together: one run) */
		return sc == HB_SCRIPT_HIRAGANA || sc == HB_SCRIPT_KATAKANA ||
				sc == HB_SCRIPT_BOPOMOFO ? HB_SCRIPT_HAN : sc;
	}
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
		FTC_FaceID cur = NULL, prev = NULL, emo = NULL;
		uint32_t prevc = 0;
		hb_script_t sc = HB_SCRIPT_COMMON;
		struct { size_t from, to; FTC_FaceID face; } runs[RUNS_MAX];
		int nr = 0, r;
		while (at < len) {
			size_t here = at;
			uint32_t c = next_char(t, len, &at);
			FTC_FaceID fc = NULL;
			hb_script_t s;
			/* (an emoji, and what joins it, from the emoji font, whole) */
			if (emo != NULL && emoji_joins(c, prevc)) {
				fc = emoji_face_for(c);
				if (fc == NULL && c == 0xfe0f)
					fc = emo;
			} else if (c >= '#' && emoji_start(t, len, at, c)) {
				fc = emoji_face_for(c);
			}
			emo = fc;
			if (fc == NULL)
				fc = face_for(f, c, prev);
			prevc = c;
			s = c < 0x80 && !(((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) ?
					HB_SCRIPT_COMMON : script_of(c);
			if (here > start && (fc != cur || (real_script(s) && real_script(sc) && s != sc))
					&& nr < RUNS_MAX - 1) {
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

/* ---- where text may break between characters --------------------------------- */

/* Between ideographs, kana, hangul and emoji a line may break (the Unicode line
 * breaking algorithm's ID class, UAX #14), though no space is there; not
 * before a character that cannot start a line (closing punctuation, the
 * prolonged sound mark, small kana), after one that cannot end it (opening
 * punctuation, currency signs), around quotation marks, or inside an emoji
 * sequence. Latin and the rest break at spaces only, as before. */
static bool lb_id(uint32_t c)
{
	return (c >= 0x2300 && c <= 0x2bff && emoji_default(c)) ||
		(c >= 0x2e80 && c <= 0x2fdf) || (c >= 0x3000 && c <= 0x4dbf) ||
		(c >= 0x4e00 && c <= 0xa4cf) || (c >= 0xac00 && c <= 0xd7af) ||
		(c >= 0xf900 && c <= 0xfaff) || (c >= 0xfe30 && c <= 0xfe4f) ||
		(c >= 0xff00 && c <= 0xff60) || (c >= 0xffe0 && c <= 0xffe6) ||
		(c >= 0x1b000 && c <= 0x1b16f) || (c >= 0x1f200 && c <= 0x1f2ff) ||
		(c >= 0x1f300 && c <= 0x1f64f) || (c >= 0x1f680 && c <= 0x1f6ff) ||
		(c >= 0x1f900 && c <= 0x1faff) || (c >= 0x20000 && c <= 0x3fffd);
}

/* (opening punctuation, and what a line cannot end with) */
static bool lb_no_end(uint32_t c)
{
	switch (c) {
	case '(': case '[': case '{': case '$': case '"': case '\'': case 0xa3: case 0xa5:
	case 0x20ac: case 0x2018: case 0x201c: case 0xab:
	case 0x3008: case 0x300a: case 0x300c: case 0x300e: case 0x3010: case 0x3014:
	case 0x3016: case 0x3018: case 0x301a: case 0x301d: case 0xff04: case 0xff08:
	case 0xff3b: case 0xff5b: case 0xff5f: case 0xff62: case 0xffe1: case 0xffe5:
		return true;
	}
	return false;
}

/* (closing punctuation, marks, small kana, and what a line cannot start with) */
static bool lb_no_start(uint32_t c)
{
	switch (c) {
	case ')': case ']': case '}': case '!': case '?': case ',': case '.': case ':':
	case ';': case '%': case '"': case '\'': case 0xbb: case 0x2019: case 0x201d:
	case 0x2026: case 0x2030: case 0x2032: case 0x2033:
	case 0x3001: case 0x3002: case 0x3005: case 0x3009: case 0x300b: case 0x300d:
	case 0x300f: case 0x3011: case 0x3015: case 0x3017: case 0x3019: case 0x301b:
	case 0x301c: case 0x301e: case 0x301f: case 0x303b: case 0x30a0: case 0x30fb:
	case 0x30fc: case 0x30fd: case 0x30fe: case 0x309b: case 0x309c: case 0x309d:
	case 0x309e: case 0xff01: case 0xff05: case 0xff09: case 0xff0c: case 0xff0e:
	case 0xff1a: case 0xff1b: case 0xff1f: case 0xff3d: case 0xff5d: case 0xff60:
	case 0xff61: case 0xff63: case 0xff64: case 0xff70: case 0xff9e: case 0xff9f:
	case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049: case 0x3063:
	case 0x3083: case 0x3085: case 0x3087: case 0x308e: case 0x3095: case 0x3096:
	case 0x30a1: case 0x30a3: case 0x30a5: case 0x30a7: case 0x30a9: case 0x30c3:
	case 0x30e3: case 0x30e5: case 0x30e7: case 0x30ee: case 0x30f5: case 0x30f6:
	case 0x31f0: case 0x31f1: case 0x31f2: case 0x31f3: case 0x31f4: case 0x31f5:
	case 0x31f6: case 0x31f7: case 0x31f8: case 0x31f9: case 0x31fa: case 0x31fb:
	case 0x31fc: case 0x31fd: case 0x31fe: case 0x31ff:
		return true;
	}
	return false;
}

/* Whether a line may break between two characters that follow each other. */
static bool cjk_break(uint32_t a, uint32_t b)
{
	if ((a < 0x2300 && b < 0x2300) || a == ' ' || b == ' ')
		return false;
	if (!lb_id(a) && !lb_id(b))
		return false;
	if (lb_no_end(a) || lb_no_start(b) || is_mark(b))
		return false;
	if (a == 0x200d || (b >= 0x1f3fb && b <= 0x1f3ff) || (b >= 0xe0020 && b <= 0xe007f) ||
			b == 0x20e3 || (a >= 0x1f1e6 && a <= 0x1f1ff) || (b >= 0x1f1e6 && b <= 0x1f1ff))
		return false;
	return true;
}

/* The character that ends before offset i (i > 0). */
static uint32_t char_before(const char *s, size_t i)
{
	size_t j = i - 1, k;
	while (j > 0 && i - j < 4 && ((unsigned char) s[j] & 0xc0) == 0x80)
		j--;
	k = j;
	return next_char(s, i, &k);
}

/* The next piece from at: a space, or what is up to the next space, level
 * change or place a line may break between characters (at most PIECE_MAX
 * bytes, cut at a character). */
static size_t piece_end(const char *s, size_t n, size_t at, const uint8_t *lev)
{
	size_t i = at + 1;
	uint32_t prev = 0;
	bool wide = false;
	if (s[at] == ' ')
		return i;
	prev = (unsigned char) s[at];
	if (prev >= 0x80) {
		size_t k = at;
		prev = next_char(s, n, &k);
		i = k;
		wide = true;
	}
	while (i < n && s[i] != ' ' && (lev == NULL || lev[i] == lev[at])) {
		if (i - at >= PIECE_MAX && ((unsigned char) s[i] & 0xc0) != 0x80)
			break;
		if (((unsigned char) s[i] & 0xc0) != 0x80) {
			if (wide || (unsigned char) s[i] >= 0x80) {
				size_t k = i;
				uint32_t c = next_char(s, n, &k);
				if (wide && cjk_break(prev, c))
					break;
				if (!wide && cjk_break(prev, c))
					break;
				prev = c;
				wide = c >= 0x80;
				i = k;
				continue;
			}
			prev = (unsigned char) s[i];
		}
		i++;
	}
	return i;
}

/* Where the word (or the character, among ideographs) that starts at at ends
 * for the most a line can shrink to: the next space or place a line may
 * break; at itself if it is a space. */
size_t wdt_word_end(const char *s, size_t n, size_t at)
{
	size_t e;
	if (at >= n)
		return n;
	if (s[at] == ' ')
		return at;
	e = piece_end(s, n, at, NULL);
	return e;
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
		} else if (i > 0 && s[i - 1] != ' ' && ((unsigned char) s[i] >= 0x80 ||
				(unsigned char) s[i - 1] >= 0x80)) {
			/* (a piece that starts where a line may break between characters) */
			size_t at = i;
			uint32_t c = next_char(s, n, &at);
			if (cjk_break(char_before(s, i), c)) {
				last_space = i;
				last_space_x = width;
			}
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
	/* (drawn scaled) the font laid out at, the text, the ratio of the
	 * sizes and where the next piece starts, in layout's pixels */
	const struct wdt_font *fl;
	const char *s;
	double ratio;
	int lx;
};

/* A piece drawn scaled: its glyphs where the piece laid out at the layout's
 * size has them, times the ratio (wdt_draw makes sure that no word is let go
 * meanwhile). */
static void draw_scaled(struct draw_ctx *d, const struct word *w, size_t at)
{
	const struct word *wl = word_get(d->fl, d->s + at, w->len, w->rtl);
	int start = d->x + (int) (d->lx * d->ratio + 0.5);
	bool same = wl != NULL && wl->n == w->n;

	d->lx += wl != NULL ? wl->width : (int) (w->width / d->ratio + 0.5);
	for (unsigned i = 0; i < w->n; i++) {
		const struct glyph *g = &w->g[i];
		FT_Glyph img = glyph_image(d->f, g->face, g->gid);
		int gx = same ? (int) (wl->g[i].x * d->ratio / 64 + 0.5) :
				(g->x + 32) >> 6;
		if (img == NULL || img->format != FT_GLYPH_FORMAT_BITMAP)
			continue;
		d->fn(d->pw, (FT_BitmapGlyph) img, start + gx,
				d->y - ((g->y + 32) >> 6));
	}
}

static bool draw_piece(void *pw, const struct word *w, size_t at, int x)
{
	struct draw_ctx *d = pw;
	if (d->fl != NULL) {
		draw_scaled(d, w, at);
		return true;
	}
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
	struct draw_ctx d = { f, x, y, fn, pw, NULL, s, 1, 0 };
	struct wdt_font fl;
	/* (each piece may shape two words; no flush of the cache may come
	 * between, so it is made first if it could, and a string too long
	 * for that is drawn at the size drawn) */
	if (f->layout_size != 0 && f->layout_size != f->size &&
			2 * n + 2 < WORD_MAX) {
		if (nwords + 2 * n + 2 >= WORD_MAX)
			words_flush();
		fl = *f;
		fl.size = f->layout_size;
		fl.layout_size = 0;
		d.fl = &fl;
		d.ratio = (double) f->size / f->layout_size;
	}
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
