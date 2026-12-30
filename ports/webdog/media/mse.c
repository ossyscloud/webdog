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
 * Media Source Extensions (OSSys; ADR 0149): media a page's script gives in pieces. Included by media.c (after its
 * records, before its thread), whose element thread takes coded frames from here in place of a demuxer's packets.
 *
 * A MediaSource (struct msrc) has SourceBuffers (struct msbuf), each with a video and an audio track buffer (struct
 * mtrack): coded frames in decode order, each with its presentation and decode time, its duration, whether it is a
 * random access point, and its bytes. Bytes appended are parsed here, on the browser's thread, as they come: ISO BMFF
 * (an initialisation segment, ftyp and moov; media segments, moof and mdat) and WebM (the EBML header, the segment's
 * Info and Tracks; Clusters), by parsers of our own, which give frames with their times directly; FFmpeg's mov and
 * matroska demuxers, run over each whole media segment behind its initialisation segment, are the other way
 * (WEBDOG_MSE_DEMUX=ffmpeg), kept for comparison. The frames go through the coded frame processing of the
 * specification (the timestamp offset, the append window, sequence mode, what a frame overlaps removed with what was
 * predicted from it), and each track keeps no more than its budget (the video's 30 MiB, the sound's 6 MiB;
 * WEBDOG_MSE_BUDGET=<video KiB>,<audio KiB>): what is behind the playhead goes first, and when nothing more can go
 * the append is refused (QuotaExceededError).
 *
 * The element's thread (media.c) reads each track by a place in decode time, so frames may come, go and be replaced
 * under it; where the next frame is not there it waits, and the browser's thread, which sees the ranges buffered,
 * stops the clock before the data runs out (waiting) and starts it when there is more (canplay, playing). The script
 * side is in ossys.js (MediaSource, SourceBuffer, SourceBufferList, made when a page first asks for one), over
 * mse_native (__ossys.mse). Nothing here runs for a page that makes no MediaSource.
 */

#define MSE_MAX_BUFS 8
#define MSE_RANGES 64
/* The largest box or element waited for whole (a media segment's mdat among them): what a buffer may keep of both
 * kinds of track, since nothing larger could be kept; so what is pending of an append is bounded as the frames are. */
#define MSE_MAX_BOX (mse_budget[0] + mse_budget[1])
/* Playing stops when less than this is buffered ahead of the clock, and starts again with this much (or the end). */
#define MSE_LOW 0.05
#define MSE_RESUME 0.2
/* HAVE_ENOUGH_DATA: this much ahead, or all there is to the end. */
#define MSE_ENOUGH 3.0

enum { MS_CLOSED, MS_OPEN, MS_ENDED };
enum { BOX_MP4, BOX_WEBM };

/* What a decoder is opened with (an initialisation segment's, for a track). */
struct mcfg {
	enum AVCodecID codec;
	uint8_t *extra;
	int extra_len, w, h, rate, ch;
};

struct cframe {
	double pts, dts, dur;
	uint8_t *data;
	uint32_t size;
	uint32_t gop;		/* which random access point it follows (its own number, if it is one) */
	uint16_t cfg;
	bool key;
};

/* A sample of a movie fragment (moof), until its bytes come (mdat): where they are, from the moof's start. */
struct msample {
	int k;
	double pts, dts, dur;
	uint64_t off;
	uint32_t size;
	bool key;
};

struct mtrack {
	bool present;
	struct mcfg *cfg;	/* every initialisation segment's that differed; cur, the last one's */
	int ncfg, cur;
	struct cframe *f;	/* in decode order */
	int n, cap;
	size_t bytes;		/* the frames' bytes and records */
	double maxdur, typdur;
	/* coded frame processing */
	bool have_last, have_high, need_key;
	double last_dts, last_dur, high_end;
	uint32_t gop;
	/* the ranges buffered (start, end pairs), made when asked for after a change */
	double *rg;
	int nrg;
	bool rg_ok;
	/* MP4: the track's number, its time scale, the movie's defaults for it, its edit (seconds added) */
	uint32_t id, timescale, def_dur, def_size, def_flags;
	double edit;
	uint64_t next_ts;
	/* WebM: the track's number, its default frame duration and codec delay (seconds), and a frame whose
	 * duration is not known until the next one comes */
	uint64_t number;
	double def_dur_s, delay;
	struct cframe held;
	bool has_held;
};

struct msrc;

struct msbuf {
	int id;
	struct msrc *ms;
	int box;
	bool init, removed;
	struct mtrack t[2];	/* 0 the video, 1 the sound */
	/* bytes appended and not yet parsed (a box or element not yet whole); for MP4, a moof kept until its mdat */
	uint8_t *pend;
	size_t pend_len, pend_cap;
	double tso, win_start, win_end;
	bool sequence, have_gstart;
	double gstart, gend;
	double init_dur;
	/* MP4 */
	struct msample *frag;
	int nfrag, capfrag;
	bool have_moof, ftyp_kept;
	size_t moof_at, scan;
	/* WebM */
	double tc_scale;
	uint64_t cluster_tc;
	/* FFmpeg's demuxers (WEBDOG_MSE_DEMUX=ffmpeg): the initialisation segment's bytes */
	uint8_t *initseg;
	size_t init_len, init_cap;
};

struct msrc {
	int id;
	char *url;
	struct html_content *html;
	pthread_mutex_t lock;	/* the buffers' tracks, for the element's thread and the browser's */
	struct msbuf *b[MSE_MAX_BUFS];
	int nb;
	double duration;
	int state;
	bool meta;		/* the element's thread has opened its decoders: no buffer more */
	struct media *m;	/* the element it is the source of, or NULL */
	size_t appended;	/* bytes of frames ever taken (progress) */
	double last_append;
	struct msrc *next;
};

static struct msrc *sources;
static int mse_ids;
static int mse_demux = -1;	/* 0 the parsers here, 1 FFmpeg's demuxers */
static int mse_trace;	/* WEBDOG_MSE_TRACE: 1, each append said (its bytes, the frames' bytes taken, the time); 2, each frame too */
static size_t mse_budget[2] = { 30u << 20, 6u << 20 };

static double current_time(struct media *m);
static void schedule_tick(struct media *m);
static void queue_event(struct media *m, const char *name);
static void set_running(struct media *m, bool run);
static bool has_attr(struct dom_node *n, const char *name);
static bool may_play(struct media *m);
static bool play(struct media *m);
static int video_threads(int w, int h, AVRational rate);
static bool pq_push(struct pktq *q, AVPacket *p);
static bool pcm_room(struct dec *d, size_t more);

static void mse_init(void)
{
	const char *e;
	if (mse_demux >= 0)
		return;
	e = getenv("WEBDOG_MSE_DEMUX");
	mse_demux = e != NULL && strcmp(e, "ffmpeg") == 0;
	e = getenv("WEBDOG_MSE_BUDGET");
	if (e != NULL) {
		long v = 0, a = 0;
		int n = sscanf(e, "%ld,%ld", &v, &a);
		if (n >= 1 && v > 0 && v < 4 * 1024 * 1024)
			mse_budget[0] = (size_t) v * 1024;
		if (n >= 2 && a > 0 && a < 4 * 1024 * 1024)
			mse_budget[1] = (size_t) a * 1024;
	}
	e = getenv("WEBDOG_MSE_TRACE");
	mse_trace = e != NULL ? atoi(e) : 0;
}

/* --- a track's frames ------------------------------------------------------------- */

/* The first frame whose decode time is not before dts. */
static int tr_lower(const struct mtrack *t, double dts)
{
	int lo = 0, hi = t->n;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (t->f[mid].dts < dts)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

/* A gap shorter than this is none: ranges either side of it are one, and playing goes across it (twice the track's
 * longest frame, as browsers have it; at least 50 ms, at most a second). */
static double tr_tol(const struct mtrack *t)
{
	double g = 2 * t->maxdur;
	return g < 0.05 ? 0.05 : g > 1 ? 1 : g;
}

/* Frames whose presentation time is in [lo, hi) go, and with each what was predicted from it: the later frames
 * of its group. (One group's dependents are followed at a time: groups whose frames are mingled in decode order,
 * which only appends that overlap in an odd way give, may keep a frame that can no longer be decoded rightly.) */
static void tr_remove(struct mtrack *t, double lo, double hi, bool whole)
{
	int i, k;
	uint32_t dep = 0;
	i = k = whole ? 0 : tr_lower(t, lo - 2.0);
	for (; i < t->n; i++) {
		struct cframe *f = &t->f[i];
		bool in = f->pts >= lo && f->pts < hi;
		if (!in && (dep == 0 || f->gop != dep)) {
			if (!whole && f->dts > hi + 2.0) {
				memmove(&t->f[k], f, (size_t) (t->n - i) * sizeof *f);
				k += t->n - i;
				break;
			}
			t->f[k++] = *f;
			continue;
		}
		if (in)
			dep = f->gop;
		t->bytes -= f->size + sizeof *f;
		free(f->data);
	}
	if (k != t->n) {
		t->n = k;
		t->rg_ok = false;
	}
}

static bool tr_insert(struct mtrack *t, const struct cframe *f)
{
	int i;
	if (t->n == t->cap) {
		int cap = t->cap ? t->cap * 2 : 256;
		struct cframe *nf = realloc(t->f, (size_t) cap * sizeof *nf);
		if (nf == NULL)
			return false;
		t->f = nf;
		t->cap = cap;
	}
	i = t->n == 0 || t->f[t->n - 1].dts <= f->dts ? t->n : tr_lower(t, nextafter(f->dts, INFINITY));
	memmove(&t->f[i + 1], &t->f[i], (size_t) (t->n - i) * sizeof *f);
	t->f[i] = *f;
	t->n++;
	t->bytes += f->size + sizeof *f;
	if (f->dur > t->maxdur && f->dur <= 1.0)
		t->maxdur = f->dur;
	t->rg_ok = false;
	return true;
}

static void tr_clear(struct mtrack *t)
{
	int i;
	for (i = 0; i < t->n; i++)
		free(t->f[i].data);
	free(t->f);
	t->f = NULL;
	t->n = t->cap = 0;
	t->bytes = 0;
	t->rg_ok = false;
	if (t->has_held) {
		free(t->held.data);
		t->has_held = false;
	}
	t->have_last = t->have_high = false;
}

static int cmp_range(const void *a, const void *b)
{
	const double *x = a, *y = b;
	return x[0] < y[0] ? -1 : x[0] > y[0];
}

/* The track's ranges: its frames' times, those that touch or nearly (tr_tol) made one. Frames are in decode order,
 * so their presentation times go to and fro within a group: pieces are gathered as they come, then put in order
 * and joined. */
static void tr_ranges(struct mtrack *t)
{
	double tol = tr_tol(t), *r;
	int i, n = 0, k;
	if (t->rg_ok)
		return;
	t->rg_ok = true;
	t->nrg = 0;
	if (t->n == 0)
		return;
	r = malloc((size_t) t->n * 2 * sizeof *r);
	if (r == NULL)
		return;
	for (i = 0; i < t->n; i++) {
		double a = t->f[i].pts, b = a + t->f[i].dur;
		if (n > 0 && a >= r[2 * n - 2] - tol && a <= r[2 * n - 1] + tol) {
			if (a < r[2 * n - 2])
				r[2 * n - 2] = a;
			if (b > r[2 * n - 1])
				r[2 * n - 1] = b;
		} else {
			r[2 * n] = a;
			r[2 * n + 1] = b;
			n++;
		}
	}
	qsort(r, (size_t) n, 2 * sizeof *r, cmp_range);
	for (i = 1, k = 0; i < n; i++) {
		if (r[2 * i] <= r[2 * k + 1] + tol) {
			if (r[2 * i + 1] > r[2 * k + 1])
				r[2 * k + 1] = r[2 * i + 1];
		} else {
			k++;
			r[2 * k] = r[2 * i];
			r[2 * k + 1] = r[2 * i + 1];
		}
	}
	n = k + 1;
	free(t->rg);
	t->rg = realloc(r, (size_t) n * 2 * sizeof *r);
	if (t->rg == NULL)
		t->rg = r;
	t->nrg = n;
}

/* What two lists of ranges share, in out (room for MSE_RANGES). */
static int rg_intersect(const double *a, int na, const double *b, int nb, double *out)
{
	int i = 0, j = 0, n = 0;
	while (i < na && j < nb && n < MSE_RANGES) {
		double lo = fmax(a[2 * i], b[2 * j]), hi = fmin(a[2 * i + 1], b[2 * j + 1]);
		if (lo < hi) {
			out[2 * n] = lo;
			out[2 * n + 1] = hi;
			n++;
		}
		if (a[2 * i + 1] < b[2 * j + 1])
			i++;
		else
			j++;
	}
	return n;
}

/* Where a buffer's data ends (the highest end of its tracks' ranges), or 0. */
static double sb_high(struct msbuf *b)
{
	double high = 0;
	int k;
	for (k = 0; k < 2; k++)
		if (b->t[k].present) {
			tr_ranges(&b->t[k]);
			if (b->t[k].nrg > 0 && b->t[k].rg[2 * b->t[k].nrg - 1] > high)
				high = b->t[k].rg[2 * b->t[k].nrg - 1];
		}
	return high;
}

/* A buffer's ranges: what its tracks share; with high not NAN (the source is ended), each track's last range is
 * taken to reach it. Under the lock, as all below that touch the tracks. */
static int sb_ranges(struct msbuf *b, double *out, double high)
{
	double cur[2 * MSE_RANGES], tmp[2 * MSE_RANGES];
	int n = -1, k;
	for (k = 0; k < 2; k++) {
		struct mtrack *t = &b->t[k];
		int nc;
		if (!t->present)
			continue;
		tr_ranges(t);
		nc = t->nrg > MSE_RANGES ? MSE_RANGES : t->nrg;
		memcpy(cur, t->rg, (size_t) nc * 2 * sizeof *cur);
		if (!isnan(high) && nc > 0 && cur[2 * nc - 1] < high)
			cur[2 * nc - 1] = high;
		if (n < 0) {
			memcpy(out, cur, (size_t) nc * 2 * sizeof *cur);
			n = nc;
		} else {
			n = rg_intersect(out, n, cur, nc, tmp);
			memcpy(out, tmp, (size_t) n * 2 * sizeof *tmp);
		}
	}
	return n < 0 ? 0 : n;
}

static double ms_high(struct msrc *ms)
{
	double high = 0;
	int i;
	for (i = 0; i < ms->nb; i++)
		if (!ms->b[i]->removed)
			high = fmax(high, sb_high(ms->b[i]));
	return high;
}

/* The element's ranges: what its source's buffers share. */
static int ms_ranges(struct msrc *ms, double *out)
{
	double cur[2 * MSE_RANGES], tmp[2 * MSE_RANGES];
	double high = ms->state == MS_ENDED ? ms_high(ms) : NAN;
	int n = -1, i;
	for (i = 0; i < ms->nb; i++) {
		int nc;
		if (ms->b[i]->removed || !ms->b[i]->init)
			continue;
		nc = sb_ranges(ms->b[i], cur, high);
		if (n < 0) {
			memcpy(out, cur, (size_t) nc * 2 * sizeof *cur);
			n = nc;
		} else {
			n = rg_intersect(out, n, cur, nc, tmp);
			memcpy(out, tmp, (size_t) n * 2 * sizeof *tmp);
		}
	}
	return n < 0 ? 0 : n;
}

/* The longest gap playing goes across, of the source's tracks. */
static double ms_tol(struct msrc *ms)
{
	double tol = 0.05;
	int i, k;
	for (i = 0; i < ms->nb; i++)
		for (k = 0; k < 2; k++)
			if (!ms->b[i]->removed && ms->b[i]->t[k].present)
				tol = fmax(tol, tr_tol(&ms->b[i]->t[k]));
	return tol;
}

/* --- coded frame processing ---------------------------------------------------------- */

/* A coded frame parsed from what was appended: placed in its track as the specification's coded frame processing
 * has it. False only for want of memory. */
static bool mse_frame(struct msbuf *b, int k, double pts, double dts, double dur, bool key,
		const uint8_t *data, size_t size)
{
	struct mtrack *t = &b->t[k];
	struct cframe f;
	double p, d, end;
	bool again = true;
	int j;
	if (!t->present || size > 0x7fffffff)
		return true;
	if (k == 1)
		key = true;
	if (!(dur > 0))
		dur = t->typdur > 0 ? t->typdur : k == 0 ? 1.0 / 30 : 0.02;
	t->typdur = dur;
	for (;;) {
		if (b->sequence && b->have_gstart) {
			b->tso = b->gstart - pts;
			b->gend = b->gstart;
			b->t[0].need_key = b->t[1].need_key = true;
			b->have_gstart = false;
		}
		p = pts + b->tso;
		d = dts + b->tso;
		/* (a jump in decode time: a new coded frame group) */
		if (again && t->have_last && (d < t->last_dts || d - t->last_dts > 2 * t->last_dur)) {
			if (b->sequence) {
				b->gstart = b->gend;
				b->have_gstart = true;
			} else {
				b->gend = p;
			}
			for (j = 0; j < 2; j++) {
				b->t[j].have_last = b->t[j].have_high = false;
				b->t[j].need_key = true;
			}
			again = false;
			continue;
		}
		break;
	}
	end = p + dur;
	if (p < b->win_start || end > b->win_end) {
		t->need_key = true;
		return true;
	}
	if (t->need_key) {
		if (!key)
			return true;
		t->need_key = false;
	}
	/* (what it overlaps goes, with what depended on that) */
	if (!t->have_high)
		tr_remove(t, p - 1e-6, end, false);
	else if (t->high_end <= p)
		tr_remove(t, t->high_end - 1e-6, end, false);
	f.pts = p;
	f.dts = d;
	f.dur = dur;
	f.size = (uint32_t) size;
	f.key = key;
	f.cfg = (uint16_t) t->cur;
	if (key)
		t->gop++;
	f.gop = t->gop;
	f.data = malloc(size > 0 ? size : 1);
	if (f.data == NULL)
		return false;
	memcpy(f.data, data, size);
	if (!tr_insert(t, &f)) {
		free(f.data);
		return false;
	}
	t->last_dts = d;
	t->last_dur = dur;
	t->have_last = true;
	if (!t->have_high || end > t->high_end)
		t->high_end = end;
	t->have_high = true;
	if (end > b->gend)
		b->gend = end;
	b->ms->appended += size;
	if (mse_trace > 1)
		fprintf(stderr, "mse-frame: sb=%d %c pts=%.6f dts=%.6f dur=%.6f key=%d size=%zu\n", b->id, k ? 'a' : 'v',
			p, d, dur, key, size);
	return true;
}

/* --- configurations ------------------------------------------------------------------- */

/* A track's configuration from an initialisation segment (c->extra is taken): the same as one it had, or a new
 * one; its number, or -1. */
static int cfg_add(struct mtrack *t, struct mcfg *c)
{
	struct mcfg *nc;
	int i;
	for (i = 0; i < t->ncfg; i++)
		if (t->cfg[i].codec == c->codec && t->cfg[i].extra_len == c->extra_len && t->cfg[i].w == c->w &&
				t->cfg[i].h == c->h && t->cfg[i].rate == c->rate && t->cfg[i].ch == c->ch &&
				(c->extra_len == 0 || memcmp(t->cfg[i].extra, c->extra, (size_t) c->extra_len) == 0)) {
			free(c->extra);
			c->extra = NULL;
			return i;
		}
	if (t->ncfg >= 0xffff || (nc = realloc(t->cfg, (size_t) (t->ncfg + 1) * sizeof *nc)) == NULL) {
		free(c->extra);
		c->extra = NULL;
		return -1;
	}
	t->cfg = nc;
	t->cfg[t->ncfg] = *c;
	c->extra = NULL;
	return t->ncfg++;
}

static bool extra_set(struct mcfg *c, const uint8_t *p, size_t n)
{
	free(c->extra);
	c->extra = NULL;
	c->extra_len = 0;
	if (n == 0)
		return true;
	if (n > (1u << 20) || (c->extra = malloc(n)) == NULL)
		return false;
	memcpy(c->extra, p, n);
	c->extra_len = (int) n;
	return true;
}

/* An initialisation segment was read: which tracks it has, each with its configuration (taken). The first makes
 * the buffer's tracks; a later one must have the same kinds. */
static bool init_done(struct msbuf *b, bool seen[2], struct mcfg cfg[2])
{
	int k;
	bool ok = (seen[0] || seen[1]) && (!b->init || (seen[0] == b->t[0].present && seen[1] == b->t[1].present));
	for (k = 0; k < 2; k++) {
		if (!seen[k])
			continue;
		if (ok && avcodec_find_decoder(cfg[k].codec) == NULL)
			ok = false;
		if (ok) {
			int n = cfg_add(&b->t[k], &cfg[k]);
			if (n < 0)
				ok = false;
			else
				b->t[k].cur = n;
		}
		free(cfg[k].extra);
		cfg[k].extra = NULL;
	}
	if (!ok)
		return false;
	for (k = 0; k < 2; k++) {
		b->t[k].present = seen[k];
		b->t[k].need_key = true;
	}
	b->init = true;
	return true;
}

/* --- ISO BMFF ------------------------------------------------------------------------- */

#define FOURCC(a, b, c, d) (((uint32_t) (a) << 24) | ((uint32_t) (b) << 16) | ((uint32_t) (c) << 8) | (uint32_t) (d))

static uint32_t be16(const uint8_t *p) { return ((uint32_t) p[0] << 8) | p[1]; }
static uint32_t be32(const uint8_t *p) { return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3]; }
static uint64_t be64(const uint8_t *p) { return ((uint64_t) be32(p) << 32) | be32(p + 4); }

struct mp4box {
	uint32_t type;
	const uint8_t *p;	/* its payload */
	size_t n;
};

/* The box at *o of a container's payload, *o moved past it; false at the end, or when it is not whole. */
static bool box_next(const uint8_t *b, size_t len, size_t *o, struct mp4box *x)
{
	uint64_t size;
	size_t hdr = 8;
	if (len < 8 || *o > len - 8)
		return false;
	size = be32(b + *o);
	x->type = be32(b + *o + 4);
	if (size == 1) {
		if (len - *o < 16)
			return false;
		size = be64(b + *o + 8);
		hdr = 16;
	} else if (size == 0) {
		size = len - *o;
	}
	if (size < hdr || size > len - *o)
		return false;
	x->p = b + *o + hdr;
	x->n = (size_t) size - hdr;
	*o += (size_t) size;
	return true;
}

static bool box_find(const uint8_t *b, size_t len, uint32_t type, struct mp4box *x)
{
	size_t o = 0;
	while (box_next(b, len, &o, x))
		if (x->type == type)
			return true;
	return false;
}

/* An MPEG-4 descriptor at p: its tag and body. */
static const uint8_t *mp4_desc(const uint8_t *p, const uint8_t *end, int *tag, size_t *len)
{
	int i;
	if (p >= end)
		return NULL;
	*tag = *p++;
	*len = 0;
	for (i = 0; i < 4 && p < end; i++) {
		uint8_t c = *p++;
		*len = (*len << 7) | (c & 0x7f);
		if (!(c & 0x80))
			break;
	}
	return *len > (size_t) (end - p) ? NULL : p;
}

/* An esds box: the codec its object type names, and the decoder's specific information. */
static bool mp4_esds(const uint8_t *p, size_t n, bool video, struct mcfg *c)
{
	const uint8_t *end = p + n, *q;
	size_t len;
	int tag, flags, oti;
	if (n < 4 || (q = mp4_desc(p + 4, end, &tag, &len)) == NULL || tag != 3 || len < 3)
		return false;
	end = q + len;
	flags = q[2];
	q += 3;
	if (flags & 0x80)
		q += 2;
	if ((flags & 0x40) && q < end)
		q += 1 + q[0];
	if (flags & 0x20)
		q += 2;
	if (q >= end || (q = mp4_desc(q, end, &tag, &len)) == NULL || tag != 4 || len < 13)
		return false;
	end = q + len;
	oti = q[0];
	if (video)
		c->codec = oti == 0x20 ? AV_CODEC_ID_MPEG4 : AV_CODEC_ID_NONE;
	else
		c->codec = oti == 0x40 || (oti >= 0x66 && oti <= 0x68) ? AV_CODEC_ID_AAC :
			oti == 0x69 || oti == 0x6b ? AV_CODEC_ID_MP3 : AV_CODEC_ID_NONE;
	if (c->codec == AV_CODEC_ID_NONE)
		return false;
	q += 13;
	if (q < end && (q = mp4_desc(q, end, &tag, &len)) != NULL && tag == 5)
		return extra_set(c, q, len);
	return true;
}

/* A sample entry (of stsd): the codec and what its decoder is opened with. False for one that cannot be played. */
static bool mp4_entry(uint32_t type, const uint8_t *p, size_t n, bool video, struct mcfg *c)
{
	struct mp4box x;
	size_t at;
	memset(c, 0, sizeof *c);
	if (video) {
		if (n < 78)
			return false;
		c->w = (int) be16(p + 24);
		c->h = (int) be16(p + 26);
		at = 78;
		switch (type) {
		case FOURCC('a', 'v', 'c', '1'): case FOURCC('a', 'v', 'c', '3'):
			c->codec = AV_CODEC_ID_H264;
			return box_find(p + at, n - at, FOURCC('a', 'v', 'c', 'C'), &x) && extra_set(c, x.p, x.n);
		case FOURCC('v', 'p', '0', '8'):
			c->codec = AV_CODEC_ID_VP8;
			return true;
		case FOURCC('v', 'p', '0', '9'):
			c->codec = AV_CODEC_ID_VP9;
			return true;
		case FOURCC('a', 'v', '0', '1'):
			c->codec = AV_CODEC_ID_AV1;
			return !box_find(p + at, n - at, FOURCC('a', 'v', '1', 'C'), &x) || extra_set(c, x.p, x.n);
		case FOURCC('m', 'p', '4', 'v'):
			return box_find(p + at, n - at, FOURCC('e', 's', 'd', 's'), &x) && mp4_esds(x.p, x.n, true, c);
		default:
			return false;	/* (encv, an encrypted track, among them) */
		}
	}
	if (n < 28)
		return false;
	c->ch = (int) be16(p + 16);
	c->rate = (int) (be32(p + 24) >> 16);
	at = be16(p + 8) == 1 ? 44 : be16(p + 8) == 2 ? 64 : 28;
	if (at > n)
		return false;
	switch (type) {
	case FOURCC('m', 'p', '4', 'a'):
		return box_find(p + at, n - at, FOURCC('e', 's', 'd', 's'), &x) && mp4_esds(x.p, x.n, false, c);
	case FOURCC('O', 'p', 'u', 's'): {
		/* (dOps to the OpusHead the decoder knows: the same fields, its numbers the other way round) */
		uint8_t head[19 + 257];
		if (!box_find(p + at, n - at, FOURCC('d', 'O', 'p', 's'), &x) || x.n < 11 || x.n - 11 > 257)
			return false;
		memcpy(head, "OpusHead", 8);
		head[8] = 1;
		head[9] = x.p[1];
		head[10] = x.p[3]; head[11] = x.p[2];
		head[12] = x.p[7]; head[13] = x.p[6]; head[14] = x.p[5]; head[15] = x.p[4];
		head[16] = x.p[9]; head[17] = x.p[8];
		head[18] = x.p[10];
		memcpy(head + 19, x.p + 11, x.n - 11);
		c->codec = AV_CODEC_ID_OPUS;
		c->ch = x.p[1];
		c->rate = 48000;
		return extra_set(c, head, 19 + x.n - 11);
	}
	case FOURCC('f', 'L', 'a', 'C'):
		c->codec = AV_CODEC_ID_FLAC;
		return box_find(p + at, n - at, FOURCC('d', 'f', 'L', 'a'), &x) && x.n >= 42 && extra_set(c, x.p + 8, 34);
	case FOURCC('.', 'm', 'p', '3'):
		c->codec = AV_CODEC_ID_MP3;
		return true;
	default:
		return false;
	}
}

/* A trak: its kind (0 video, 1 sound, -1 neither), number, time scale, edit and configuration. */
static bool mp4_trak(const uint8_t *p, size_t n, uint32_t movie_ts, int *kind, struct mtrack *t, struct mcfg *c)
{
	struct mp4box x, mdia, y, stsd;
	int64_t media_time = 0;
	double empty = 0;
	uint32_t handler;
	*kind = -1;
	if (!box_find(p, n, FOURCC('t', 'k', 'h', 'd'), &x) || x.n < 24)
		return false;
	t->id = be32(x.p + (x.p[0] == 1 ? 20 : 12));
	if (box_find(p, n, FOURCC('e', 'd', 't', 's'), &x) && box_find(x.p, x.n, FOURCC('e', 'l', 's', 't'), &y) && y.n >= 8) {
		/* (an empty edit, then the media from a time: the track is moved by both; more is not read) */
		uint32_t count = be32(y.p + 4), i;
		size_t each = y.p[0] == 1 ? 20 : 12;
		for (i = 0; i < count && i < 2 && 8 + (i + 1) * each <= y.n; i++) {
			const uint8_t *e = y.p + 8 + i * each;
			int64_t time = y.p[0] == 1 ? (int64_t) be64(e + 8) : (int32_t) be32(e + 4);
			uint64_t dur = y.p[0] == 1 ? be64(e) : be32(e);
			if (time == -1) {
				empty += (double) dur / movie_ts;
			} else {
				media_time = time;
				break;
			}
		}
	}
	if (!box_find(p, n, FOURCC('m', 'd', 'i', 'a'), &mdia))
		return false;
	if (!box_find(mdia.p, mdia.n, FOURCC('m', 'd', 'h', 'd'), &x) || x.n < 24)
		return false;
	t->timescale = be32(x.p + (x.p[0] == 1 ? 20 : 12));
	if (t->timescale == 0)
		return false;
	t->edit = empty - (double) media_time / t->timescale;
	if (!box_find(mdia.p, mdia.n, FOURCC('h', 'd', 'l', 'r'), &x) || x.n < 12)
		return false;
	handler = be32(x.p + 8);
	if (handler != FOURCC('v', 'i', 'd', 'e') && handler != FOURCC('s', 'o', 'u', 'n'))
		return true;
	if (!box_find(mdia.p, mdia.n, FOURCC('m', 'i', 'n', 'f'), &x) || !box_find(x.p, x.n, FOURCC('s', 't', 'b', 'l'), &y) ||
			!box_find(y.p, y.n, FOURCC('s', 't', 's', 'd'), &stsd) || stsd.n < 16)
		return false;
	{
		size_t o = 8;
		if (!box_next(stsd.p, stsd.n, &o, &x))
			return false;
		if (!mp4_entry(x.type, x.p, x.n, handler == FOURCC('v', 'i', 'd', 'e'), c)) {
			free(c->extra);
			c->extra = NULL;
			return false;
		}
	}
	*kind = handler == FOURCC('v', 'i', 'd', 'e') ? 0 : 1;
	return true;
}

static bool mp4_moov(struct msbuf *b, const uint8_t *p, size_t n)
{
	struct { uint32_t id, dur, size, flags; } trex[8];
	struct mp4box x, y;
	struct mcfg cfg[2];
	struct mtrack got[2];
	bool seen[2] = { false, false };
	uint32_t movie_ts = 1000;
	double dur = 0;
	size_t o = 0, q;
	int ntrex = 0, k, i;
	memset(cfg, 0, sizeof cfg);
	memset(got, 0, sizeof got);
	while (box_next(p, n, &o, &x)) {
		if (x.type == FOURCC('m', 'v', 'h', 'd') && x.n >= 20) {
			if (x.p[0] == 1 && x.n >= 32) {
				movie_ts = be32(x.p + 20);
				dur = (double) be64(x.p + 24);
			} else {
				movie_ts = be32(x.p + 12);
				dur = be32(x.p + 16) == 0xffffffffu ? 0 : be32(x.p + 16);
			}
		} else if (x.type == FOURCC('m', 'v', 'e', 'x')) {
			q = 0;
			while (box_next(x.p, x.n, &q, &y)) {
				if (y.type == FOURCC('t', 'r', 'e', 'x') && y.n >= 24 && ntrex < 8) {
					trex[ntrex].id = be32(y.p + 4);
					trex[ntrex].dur = be32(y.p + 12);
					trex[ntrex].size = be32(y.p + 16);
					trex[ntrex].flags = be32(y.p + 20);
					ntrex++;
				} else if (y.type == FOURCC('m', 'e', 'h', 'd') && y.n >= 8) {
					dur = y.p[0] == 1 && y.n >= 12 ? (double) be64(y.p + 4) : be32(y.p + 4);
				}
			}
		}
	}
	if (movie_ts == 0)
		movie_ts = 1000;
	o = 0;
	while (box_next(p, n, &o, &x)) {
		struct mtrack t;
		struct mcfg c;
		if (x.type != FOURCC('t', 'r', 'a', 'k'))
			continue;
		memset(&t, 0, sizeof t);
		memset(&c, 0, sizeof c);
		if (!mp4_trak(x.p, x.n, movie_ts, &k, &t, &c)) {
			free(cfg[0].extra);
			free(cfg[1].extra);
			return false;
		}
		if (k < 0 || seen[k]) {
			free(c.extra);
			continue;
		}
		seen[k] = true;
		cfg[k] = c;
		got[k] = t;
	}
	if (!init_done(b, seen, cfg))
		return false;
	for (k = 0; k < 2; k++) {
		struct mtrack *t = &b->t[k];
		if (!seen[k])
			continue;
		t->id = got[k].id;
		t->timescale = got[k].timescale;
		t->edit = got[k].edit;
		t->def_dur = t->def_size = t->def_flags = 0;
		for (i = 0; i < ntrex; i++)
			if (trex[i].id == t->id) {
				t->def_dur = trex[i].dur;
				t->def_size = trex[i].size;
				t->def_flags = trex[i].flags;
			}
	}
	b->init_dur = dur / movie_ts;
	return true;
}

/* A moof: its samples, each with its times and where its bytes are from the moof's start. */
static bool mp4_moof(struct msbuf *b, const uint8_t *p, size_t n)
{
	struct mp4box traf, x;
	size_t o = 0;
	uint64_t next_off = 0;
	bool first = true;
	b->nfrag = 0;
	while (box_next(p, n, &o, &traf)) {
		struct mtrack *t = NULL;
		uint32_t flags, id, ddur, dsize, dflags;
		uint64_t dts, base;
		size_t q, at;
		int k = -1;
		if (traf.type != FOURCC('t', 'r', 'a', 'f'))
			continue;
		if (!box_find(traf.p, traf.n, FOURCC('t', 'f', 'h', 'd'), &x) || x.n < 8)
			return false;
		flags = be32(x.p) & 0xffffff;
		id = be32(x.p + 4);
		if (b->t[0].present && b->t[0].id == id)
			k = 0;
		else if (b->t[1].present && b->t[1].id == id)
			k = 1;
		if (k >= 0)
			t = &b->t[k];
		ddur = t != NULL ? t->def_dur : 0;
		dsize = t != NULL ? t->def_size : 0;
		dflags = t != NULL ? t->def_flags : 0;
		at = 8;
		/* (a place in the whole file is not known here: a stream's fragments are placed from their moof) */
		if (flags & 0x1)
			return false;
		if (flags & 0x2)
			at += 4;
		if (flags & 0x8) { if (at + 4 > x.n) return false; ddur = be32(x.p + at); at += 4; }
		if (flags & 0x10) { if (at + 4 > x.n) return false; dsize = be32(x.p + at); at += 4; }
		if (flags & 0x20) { if (at + 4 > x.n) return false; dflags = be32(x.p + at); at += 4; }
		base = (flags & 0x20000) || first ? 0 : next_off;
		first = false;
		dts = t != NULL ? t->next_ts : 0;
		if (box_find(traf.p, traf.n, FOURCC('t', 'f', 'd', 't'), &x) && x.n >= 8)
			dts = x.p[0] == 1 && x.n >= 12 ? be64(x.p + 4) : be32(x.p + 4);
		q = 0;
		while (box_next(traf.p, traf.n, &q, &x)) {
			uint32_t tf, count, first_flags = 0, i;
			uint64_t off;
			size_t each;
			if (x.type != FOURCC('t', 'r', 'u', 'n'))
				continue;
			if (x.n < 8)
				return false;
			tf = be32(x.p) & 0xffffff;
			count = be32(x.p + 4);
			at = 8;
			off = next_off;
			if (tf & 0x1) {
				if (at + 4 > x.n)
					return false;
				off = base + (uint64_t) (int64_t) (int32_t) be32(x.p + at);
				at += 4;
			}
			if (tf & 0x4) {
				if (at + 4 > x.n)
					return false;
				first_flags = be32(x.p + at);
				at += 4;
			}
			each = ((tf & 0x100) ? 4 : 0) + ((tf & 0x200) ? 4 : 0) + ((tf & 0x400) ? 4 : 0) + ((tf & 0x800) ? 4 : 0);
			if (count > 1000000 || (uint64_t) count * each > x.n - at)
				return false;
			for (i = 0; i < count; i++) {
				uint32_t sd = ddur, ss = dsize, sf = i == 0 && (tf & 0x4) ? first_flags : dflags;
				int32_t cts = 0;
				if (tf & 0x100) { sd = be32(x.p + at); at += 4; }
				if (tf & 0x200) { ss = be32(x.p + at); at += 4; }
				if (tf & 0x400) { sf = be32(x.p + at); at += 4; }
				if (tf & 0x800) { cts = (int32_t) be32(x.p + at); at += 4; }
				if (t != NULL) {
					struct msample *s;
					if (b->nfrag == b->capfrag) {
						int cap = b->capfrag ? b->capfrag * 2 : 64;
						struct msample *nf = realloc(b->frag, (size_t) cap * sizeof *nf);
						if (nf == NULL)
							return false;
						b->frag = nf;
						b->capfrag = cap;
					}
					s = &b->frag[b->nfrag++];
					s->k = k;
					s->dts = (double) dts / t->timescale + t->edit;
					s->pts = (double) ((int64_t) dts + cts) / t->timescale + t->edit;
					s->dur = (double) sd / t->timescale;
					s->off = off;
					s->size = ss;
					s->key = !(sf & 0x10000);
				}
				dts += sd;
				off += ss;
			}
			next_off = off;
		}
		if (t != NULL)
			t->next_ts = dts;
	}
	return true;
}

static bool ff_demux(struct msbuf *b, const uint8_t *seg, size_t n);
static bool init_keep(struct msbuf *b, const uint8_t *p, size_t n, bool first);

static bool mp4_type_ok(uint32_t type)
{
	int i;
	for (i = 0; i < 4; i++) {
		uint8_t c = (uint8_t) (type >> (8 * i));
		if ((c < 0x20 || c > 0x7e) && c != 0xa9)
			return false;
	}
	return true;
}

/* What is pending of an ISO BMFF stream, box by box. False: it is not one, or cannot be played. */
static bool mp4_parse(struct msbuf *b)
{
	size_t o = b->scan, drop;
	for (;;) {
		const uint8_t *p = b->pend;
		uint64_t size;
		uint32_t type;
		size_t hdr = 8;
		if (b->pend_len - o < 8)
			break;
		size = be32(p + o);
		type = be32(p + o + 4);
		if (size == 1) {
			if (b->pend_len - o < 16)
				break;
			size = be64(p + o + 8);
			hdr = 16;
		}
		if (size < hdr || size > MSE_MAX_BOX || !mp4_type_ok(type))
			return false;
		if (!b->init && (type == FOURCC('m', 'o', 'o', 'f') || type == FOURCC('m', 'd', 'a', 't')))
			return false;
		if (b->pend_len - o < size)
			break;
		if (type == FOURCC('f', 't', 'y', 'p')) {
			if (mse_demux && !init_keep(b, p + o, (size_t) size, true))
				return false;
			b->ftyp_kept = true;
		} else if (type == FOURCC('m', 'o', 'o', 'v')) {
			b->have_moof = false;
			if (mse_demux) {
				if (!init_keep(b, p + o, (size_t) size, !b->ftyp_kept) || !ff_demux(b, NULL, 0))
					return false;
				b->ftyp_kept = false;
			} else if (!mp4_moov(b, p + o + hdr, (size_t) size - hdr)) {
				return false;
			}
		} else if (type == FOURCC('m', 'o', 'o', 'f')) {
			b->have_moof = true;
			b->moof_at = o;
			if (!mse_demux && !mp4_moof(b, p + o + hdr, (size_t) size - hdr))
				return false;
		} else if (type == FOURCC('m', 'd', 'a', 't') && b->have_moof) {
			int i;
			if (mse_demux) {
				if (!ff_demux(b, p + b->moof_at, o + (size_t) size - b->moof_at))
					return false;
			} else {
				for (i = 0; i < b->nfrag; i++) {
					struct msample *s = &b->frag[i];
					if (s->off < o + hdr - b->moof_at || s->off + s->size > o + size - b->moof_at)
						return false;
					if (!mse_frame(b, s->k, s->pts, s->dts, s->dur, s->key, p + b->moof_at + s->off, s->size))
						return false;
				}
			}
			b->nfrag = 0;
			b->have_moof = false;
		}
		o += (size_t) size;
	}
	/* (a moof is kept until its mdat is whole) */
	drop = b->have_moof ? b->moof_at : o;
	memmove(b->pend, b->pend + drop, b->pend_len - drop);
	b->pend_len -= drop;
	b->scan = o - drop;
	if (b->have_moof)
		b->moof_at = 0;
	return true;
}

/* --- WebM ----------------------------------------------------------------------------- */

#define EBML_HEADER 0x1A45DFA3u
#define MK_SEGMENT 0x18538067u
#define MK_SEEKHEAD 0x114D9B74u
#define MK_INFO 0x1549A966u
#define MK_TRACKS 0x1654AE6Bu
#define MK_CLUSTER 0x1F43B675u
#define MK_CUES 0x1C53BB6Bu
#define MK_TAGS 0x1254C367u
#define MK_CHAPTERS 0x1043A770u
#define MK_ATTACHMENTS 0x1941A469u
#define MK_VOID 0xECu
#define MK_CRC32 0xBFu
#define MK_TIMECODE 0xE7u
#define MK_SIMPLEBLOCK 0xA3u
#define MK_BLOCKGROUP 0xA0u
#define MK_BLOCK 0xA1u
#define MK_BLOCKDURATION 0x9Bu
#define MK_REFERENCEBLOCK 0xFBu
#define MK_PREVSIZE 0xABu
#define MK_POSITION 0xA7u

/* An element's identifier at p: its length, 0 if it is not all there, -1 if it is none. */
static int ebml_id(const uint8_t *p, size_t n, uint32_t *id)
{
	int len, i;
	if (n < 1)
		return 0;
	len = (p[0] & 0x80) ? 1 : (p[0] & 0x40) ? 2 : (p[0] & 0x20) ? 3 : (p[0] & 0x10) ? 4 : -1;
	if (len < 0)
		return -1;
	if (n < (size_t) len)
		return 0;
	*id = 0;
	for (i = 0; i < len; i++)
		*id = (*id << 8) | p[i];
	return len;
}

/* A variable-length number (an element's size, a block's track): UINT64_MAX for a size not known. */
static int ebml_num(const uint8_t *p, size_t n, uint64_t *v)
{
	int len = 1, i;
	uint8_t mask = 0x80;
	bool ones;
	if (n < 1)
		return 0;
	if (p[0] == 0)
		return -1;
	while (!(p[0] & mask)) {
		mask >>= 1;
		len++;
	}
	if (n < (size_t) len)
		return 0;
	*v = p[0] & (mask - 1);
	ones = *v == (uint64_t) (mask - 1);
	for (i = 1; i < len; i++) {
		*v = (*v << 8) | p[i];
		ones = ones && p[i] == 0xff;
	}
	if (ones)
		*v = UINT64_MAX;
	return len;
}

/* The element at *o of a master's whole payload. */
static bool ebml_next(const uint8_t *p, size_t n, size_t *o, uint32_t *id, const uint8_t **body, size_t *size)
{
	uint64_t s;
	int a, c;
	if (*o >= n || (a = ebml_id(p + *o, n - *o, id)) <= 0 || (c = ebml_num(p + *o + a, n - *o - a, &s)) <= 0 ||
			s > n - *o - a - c)
		return false;
	*body = p + *o + a + c;
	*size = (size_t) s;
	*o += a + c + (size_t) s;
	return true;
}

static uint64_t ebml_uint(const uint8_t *p, size_t n)
{
	uint64_t v = 0;
	size_t i;
	for (i = 0; i < n && i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

static double ebml_float(const uint8_t *p, size_t n)
{
	if (n == 4) {
		uint32_t u = be32(p);
		float f;
		memcpy(&f, &u, 4);
		return f;
	}
	if (n == 8) {
		uint64_t u = be64(p);
		double f;
		memcpy(&f, &u, 8);
		return f;
	}
	return 0;
}

/* How long an Opus packet's sound is, from its first byte (RFC 6716, 3.1). */
static double opus_dur(const uint8_t *p, size_t n)
{
	static const int silk[4] = { 10000, 20000, 40000, 60000 }, celt[4] = { 2500, 5000, 10000, 20000 };
	int c, us, count;
	if (n < 1)
		return 0;
	c = p[0] >> 3;
	us = c < 12 ? silk[c & 3] : c < 16 ? ((c & 1) ? 20000 : 10000) : celt[c & 3];
	count = (p[0] & 3) == 0 ? 1 : (p[0] & 3) < 3 ? 2 : n >= 2 ? (p[1] & 0x3f) : 0;
	return us * count / 1e6;
}

/* A WebM frame: one with no duration of its own (a SimpleBlock, with no default duration) is held until the
 * track's next, whose time ends it. */
static bool webm_frame(struct msbuf *b, int k, double pts, double dur, bool key, const uint8_t *data, size_t size)
{
	struct mtrack *t = &b->t[k];
	if (t->has_held) {
		double d = pts - t->held.pts;
		bool ok = mse_frame(b, k, t->held.pts, t->held.pts, d > 0 && d < 5 ? d : 0, t->held.key, t->held.data, t->held.size);
		free(t->held.data);
		t->has_held = false;
		if (!ok)
			return false;
	}
	if (!(dur > 0))
		dur = t->ncfg > 0 && t->cfg[t->cur].codec == AV_CODEC_ID_OPUS ? opus_dur(data, size) : t->def_dur_s;
	if (dur > 0)
		return mse_frame(b, k, pts, pts, dur, key, data, size);
	t->held.pts = pts;
	t->held.key = key;
	t->held.size = (uint32_t) size;
	t->held.data = malloc(size > 0 ? size : 1);
	if (t->held.data == NULL)
		return false;
	memcpy(t->held.data, data, size);
	t->has_held = true;
	return true;
}

/* The frames held are let go, each as long as the one before it was. */
static bool webm_flush(struct msbuf *b)
{
	bool ok = true;
	int k;
	for (k = 0; k < 2; k++) {
		struct mtrack *t = &b->t[k];
		if (!t->has_held)
			continue;
		ok = mse_frame(b, k, t->held.pts, t->held.pts, 0, t->held.key, t->held.data, t->held.size) && ok;
		free(t->held.data);
		t->has_held = false;
	}
	return ok;
}

static bool webm_block(struct msbuf *b, const uint8_t *p, size_t n, bool simple, double dur, bool has_ref)
{
	uint64_t num;
	int c = ebml_num(p, n, &num), k;
	struct mtrack *t;
	int16_t rel;
	uint8_t flags;
	double pts;
	if (c <= 0 || n < (size_t) c + 3)
		return false;
	rel = (int16_t) be16(p + c);
	flags = p[c + 2];
	/* (laced blocks, several frames in one, are not read) */
	if (flags & 0x06)
		return false;
	k = b->t[0].present && b->t[0].number == num ? 0 : b->t[1].present && b->t[1].number == num ? 1 : -1;
	if (k < 0)
		return true;
	t = &b->t[k];
	pts = ((double) b->cluster_tc + rel) * b->tc_scale / 1e9 - t->delay;
	return webm_frame(b, k, pts, dur, k == 1 || (simple ? (flags & 0x80) != 0 : !has_ref), p + c + 3, n - (size_t) c - 3);
}

static bool webm_tracks(struct msbuf *b, const uint8_t *p, size_t n)
{
	struct mcfg cfg[2];
	struct mtrack got[2];
	bool seen[2] = { false, false };
	const uint8_t *e, *v;
	size_t o = 0, en, q, vn, r;
	uint32_t id;
	int k;
	memset(cfg, 0, sizeof cfg);
	memset(got, 0, sizeof got);
	while (ebml_next(p, n, &o, &id, &e, &en)) {
		struct mcfg c;
		struct mtrack t;
		char codec[32] = "";
		uint64_t type = 0;
		bool bad = false;
		if (id != 0xAE)
			continue;
		memset(&c, 0, sizeof c);
		memset(&t, 0, sizeof t);
		q = 0;
		while (ebml_next(e, en, &q, &id, &v, &vn)) {
			const uint8_t *w;
			size_t wn;
			uint32_t wid;
			switch (id) {
			case 0xD7: t.number = ebml_uint(v, vn); break;
			case 0x83: type = ebml_uint(v, vn); break;
			case 0x86: memcpy(codec, v, vn < sizeof codec - 1 ? vn : sizeof codec - 1); break;
			case 0x63A2: if (!extra_set(&c, v, vn)) bad = true; break;
			case 0x23E383: t.def_dur_s = (double) ebml_uint(v, vn) / 1e9; break;
			case 0x56AA: t.delay = (double) ebml_uint(v, vn) / 1e9; break;
			case 0x6D80: bad = true; break;	/* (encrypted or compressed) */
			case 0xE0:
				r = 0;
				while (ebml_next(v, vn, &r, &wid, &w, &wn)) {
					if (wid == 0xB0) c.w = (int) ebml_uint(w, wn);
					if (wid == 0xBA) c.h = (int) ebml_uint(w, wn);
				}
				break;
			case 0xE1:
				c.ch = 1;
				c.rate = 8000;
				r = 0;
				while (ebml_next(v, vn, &r, &wid, &w, &wn)) {
					if (wid == 0xB5) c.rate = (int) ebml_float(w, wn);
					if (wid == 0x9F) c.ch = (int) ebml_uint(w, wn);
				}
				break;
			default: break;
			}
		}
		k = type == 1 ? 0 : type == 2 ? 1 : -1;
		if (k == 0)
			c.codec = strcmp(codec, "V_VP8") == 0 ? AV_CODEC_ID_VP8 : strcmp(codec, "V_VP9") == 0 ? AV_CODEC_ID_VP9 :
				strcmp(codec, "V_AV1") == 0 ? AV_CODEC_ID_AV1 : AV_CODEC_ID_NONE;
		else if (k == 1)
			c.codec = strcmp(codec, "A_OPUS") == 0 ? AV_CODEC_ID_OPUS : strcmp(codec, "A_VORBIS") == 0 ? AV_CODEC_ID_VORBIS :
				AV_CODEC_ID_NONE;
		if (c.codec == AV_CODEC_ID_OPUS)
			c.rate = 48000;
		if (k >= 0 && (bad || c.codec == AV_CODEC_ID_NONE)) {
			free(c.extra);
			free(cfg[0].extra);
			free(cfg[1].extra);
			return false;
		}
		if (k < 0 || seen[k]) {
			free(c.extra);
			continue;
		}
		seen[k] = true;
		cfg[k] = c;
		got[k] = t;
	}
	if (!init_done(b, seen, cfg))
		return false;
	for (k = 0; k < 2; k++)
		if (seen[k]) {
			b->t[k].number = got[k].number;
			b->t[k].def_dur_s = got[k].def_dur_s;
			b->t[k].delay = got[k].delay;
		}
	return true;
}

/* What is pending of a WebM stream, element by element: the Segment and a Cluster are gone into, the rest waited
 * for whole. False: it is not one, or cannot be played. */
static bool webm_parse(struct msbuf *b)
{
	const uint8_t *p = b->pend;
	size_t len = b->pend_len, o = 0;
	for (;;) {
		const uint8_t *body, *e;
		uint32_t id, eid;
		uint64_t size;
		size_t hdr, q, en;
		int a, c;
		a = ebml_id(p + o, len - o, &id);
		if (a < 0)
			return false;
		if (a == 0)
			break;
		c = ebml_num(p + o + a, len - o - a, &size);
		if (c < 0)
			return false;
		if (c == 0)
			break;
		hdr = (size_t) (a + c);
		if (id == MK_SEGMENT) {
			if (mse_demux && !init_keep(b, p + o, hdr, false))
				return false;
			o += hdr;
			continue;
		}
		if (id == MK_CLUSTER && !mse_demux) {
			if (!b->init)
				return false;
			b->cluster_tc = 0;
			o += hdr;
			continue;
		}
		if (size == UINT64_MAX || size > MSE_MAX_BOX)
			return false;
		if (len - o - hdr < size)
			break;
		body = p + o + hdr;
		switch (id) {
		case EBML_HEADER:
			/* (a new initialisation segment begins) */
			if (!webm_flush(b))
				return false;
			b->tc_scale = 1000000;
			if (mse_demux && !init_keep(b, p + o, hdr + (size_t) size, true))
				return false;
			break;
		case MK_INFO:
			q = 0;
			b->init_dur = 0;
			while (ebml_next(body, (size_t) size, &q, &eid, &e, &en)) {
				if (eid == 0x2AD7B1 && ebml_uint(e, en) > 0)
					b->tc_scale = (double) ebml_uint(e, en);
				if (eid == 0x4489)
					b->init_dur = ebml_float(e, en);
			}
			b->init_dur = b->init_dur * b->tc_scale / 1e9;
			if (mse_demux && !init_keep(b, p + o, hdr + (size_t) size, false))
				return false;
			break;
		case MK_TRACKS:
			if (mse_demux) {
				if (!init_keep(b, p + o, hdr + (size_t) size, false) || !ff_demux(b, NULL, 0))
					return false;
			} else if (!webm_tracks(b, body, (size_t) size)) {
				return false;
			}
			break;
		case MK_CLUSTER:
			if (!b->init || !ff_demux(b, p + o, hdr + (size_t) size))
				return false;
			break;
		case MK_TIMECODE:
			if (!b->init)
				return false;
			b->cluster_tc = ebml_uint(body, (size_t) size);
			break;
		case MK_SIMPLEBLOCK:
			if (!b->init || !webm_block(b, body, (size_t) size, true, 0, false))
				return false;
			break;
		case MK_BLOCKGROUP: {
			const uint8_t *blk = NULL;
			size_t bn = 0;
			double dur = 0;
			bool ref = false;
			if (!b->init)
				return false;
			q = 0;
			while (ebml_next(body, (size_t) size, &q, &eid, &e, &en)) {
				if (eid == MK_BLOCK) { blk = e; bn = en; }
				if (eid == MK_BLOCKDURATION) dur = (double) ebml_uint(e, en) * b->tc_scale / 1e9;
				if (eid == MK_REFERENCEBLOCK) ref = true;
			}
			if (blk != NULL && !webm_block(b, blk, bn, false, dur, ref))
				return false;
			break;
		}
		case MK_SEEKHEAD: case MK_CUES: case MK_TAGS: case MK_CHAPTERS: case MK_ATTACHMENTS: case MK_VOID: case MK_CRC32:
		case MK_PREVSIZE: case MK_POSITION:
			break;
		default:
			return false;
		}
		o += hdr + (size_t) size;
	}
	memmove(b->pend, b->pend + o, len - o);
	b->pend_len = len - o;
	return true;
}

/* --- FFmpeg's demuxers, the other way (WEBDOG_MSE_DEMUX=ffmpeg) ---------------------------- */

/* Bytes of an initialisation segment kept (first: a new one begins), to be put before each media segment. */
static bool init_keep(struct msbuf *b, const uint8_t *p, size_t n, bool first)
{
	if (first)
		b->init_len = 0;
	if (b->init_len + n > b->init_cap) {
		size_t cap = (b->init_len + n) * 2;
		uint8_t *ni = realloc(b->initseg, cap);
		if (ni == NULL)
			return false;
		b->initseg = ni;
		b->init_cap = cap;
	}
	memcpy(b->initseg + b->init_len, p, n);
	b->init_len += n;
	return true;
}

struct ffmem {
	const uint8_t *p[3];
	size_t n[3], pos;
};

static int ffmem_read(void *opaque, uint8_t *buf, int size)
{
	struct ffmem *m = opaque;
	size_t got = 0, at = m->pos;
	int i;
	for (i = 0; i < 3 && got < (size_t) size; i++) {
		if (at < m->n[i]) {
			size_t take = m->n[i] - at < (size_t) size - got ? m->n[i] - at : (size_t) size - got;
			memcpy(buf + got, m->p[i] + at, take);
			got += take;
			at = 0;
		} else {
			at -= m->n[i];
		}
	}
	m->pos += got;
	return got > 0 ? (int) got : AVERROR_EOF;
}

/* The initialisation segment kept, alone (seg NULL: the tracks and their configurations) or with a media segment
 * after it (its frames), read by FFmpeg's demuxer for the container. */
static bool ff_demux(struct msbuf *b, const uint8_t *seg, size_t n)
{
	/* (Matroska's reads its header up to the first Cluster: an empty one stands for it) */
	static const uint8_t cluster[] = { 0x1F, 0x43, 0xB6, 0x75, 0x80 };
	struct ffmem mem = { { b->initseg, seg, NULL }, { b->init_len, n, 0 }, 0 };
	unsigned char *io = av_malloc(16384);
	AVIOContext *pb;
	AVFormatContext *fmt = NULL;
	AVPacket *pkt = NULL;
	struct mcfg cfg[2];
	bool seen[2] = { false, false }, ok = false;
	int map[16], k;
	unsigned i;
	if (io == NULL)
		return false;
	if (seg == NULL && b->box == BOX_WEBM) {
		mem.p[1] = cluster;
		mem.n[1] = sizeof cluster;
	}
	memset(cfg, 0, sizeof cfg);
	pb = avio_alloc_context(io, 16384, 0, &mem, ffmem_read, NULL, NULL);
	if (pb == NULL) {
		av_free(io);
		return false;
	}
	fmt = avformat_alloc_context();
	if (fmt == NULL)
		goto out;
	fmt->pb = pb;
	fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
	if (avformat_open_input(&fmt, NULL, av_find_input_format(b->box == BOX_MP4 ? "mov" : "matroska"), NULL) < 0) {
		fmt = NULL;
		goto out;
	}
	for (i = 0; i < fmt->nb_streams && i < 16; i++) {
		const AVCodecParameters *par = fmt->streams[i]->codecpar;
		k = par->codec_type == AVMEDIA_TYPE_VIDEO ? 0 : par->codec_type == AVMEDIA_TYPE_AUDIO ? 1 : -1;
		map[i] = k >= 0 && !seen[k] ? k : -1;
		if (map[i] < 0)
			continue;
		seen[k] = true;
		if (seg == NULL) {
			cfg[k].codec = par->codec_id;
			cfg[k].w = par->width;
			cfg[k].h = par->height;
			cfg[k].rate = par->sample_rate;
			cfg[k].ch = par->ch_layout.nb_channels;
			if (par->extradata_size > 0 && !extra_set(&cfg[k], par->extradata, (size_t) par->extradata_size))
				goto out;
		}
	}
	if (seg == NULL) {
		b->init_dur = fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0 ? fmt->duration / (double) AV_TIME_BASE : 0;
		ok = init_done(b, seen, cfg);
		goto out;
	}
	pkt = av_packet_alloc();
	if (pkt == NULL)
		goto out;
	ok = true;
	while (ok && av_read_frame(fmt, pkt) >= 0) {
		if (pkt->stream_index >= 0 && pkt->stream_index < 16 && (unsigned) pkt->stream_index < fmt->nb_streams &&
				(k = map[pkt->stream_index]) >= 0) {
			double tb = av_q2d(fmt->streams[pkt->stream_index]->time_base);
			int64_t pts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts, dts = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
			if (pts != AV_NOPTS_VALUE) {
				if (b->box == BOX_WEBM)
					ok = webm_frame(b, k, pts * tb, pkt->duration * tb, (pkt->flags & AV_PKT_FLAG_KEY) != 0, pkt->data, (size_t) pkt->size);
				else
					ok = mse_frame(b, k, pts * tb, dts * tb, pkt->duration * tb, (pkt->flags & AV_PKT_FLAG_KEY) != 0,
						pkt->data, (size_t) pkt->size);
			}
		}
		av_packet_unref(pkt);
	}
out:
	free(cfg[0].extra);
	free(cfg[1].extra);
	av_packet_free(&pkt);
	if (fmt != NULL)
		avformat_close_input(&fmt);
	av_freep(&pb->buffer);
	avio_context_free(&pb);
	return ok;
}

/* --- sources and buffers (the browser's thread) ------------------------------------------- */

static struct msrc *ms_find(int id, struct html_content *c)
{
	struct msrc *ms;
	for (ms = sources; ms != NULL; ms = ms->next)
		if (ms->id == id && ms->html == c)
			return ms;
	return NULL;
}

static struct msbuf *sb_find(int id, struct html_content *c)
{
	struct msrc *ms;
	int i;
	for (ms = sources; ms != NULL; ms = ms->next)
		if (ms->html == c)
			for (i = 0; i < ms->nb; i++)
				if (ms->b[i]->id == id && !ms->b[i]->removed)
					return ms->b[i];
	return NULL;
}

/* The source a media element's address names, if it is one of its page's and free. */
static struct msrc *mse_lookup(const char *url, struct html_content *c)
{
	struct msrc *ms;
	if (url == NULL || strncmp(url, "blob:", 5) != 0)
		return NULL;
	for (ms = sources; ms != NULL; ms = ms->next)
		if (ms->html == c && ms->url != NULL && strcmp(ms->url, url) == 0 && ms->m == NULL)
			return ms;
	return NULL;
}

/* The element's thread is woken (there is more for it), and the element looked at. */
static void mse_wake(struct msrc *ms)
{
	if (ms->m == NULL)
		return;
	if (ms->m->d != NULL) {
		pthread_mutex_lock(&ms->m->d->lock);
		pthread_cond_broadcast(&ms->m->d->cond);
		pthread_mutex_unlock(&ms->m->d->lock);
	}
	schedule_tick(ms->m);
}

static void sb_reset(struct msbuf *b)
{
	int k;
	b->pend_len = b->scan = 0;
	b->have_moof = false;
	b->nfrag = 0;
	for (k = 0; k < 2; k++) {
		struct mtrack *t = &b->t[k];
		if (t->has_held) {
			free(t->held.data);
			t->has_held = false;
		}
		t->have_last = t->have_high = false;
		t->need_key = true;
	}
}

static void sb_empty(struct msbuf *b)
{
	int k;
	sb_reset(b);
	for (k = 0; k < 2; k++)
		tr_clear(&b->t[k]);
}

static void sb_free(struct msbuf *b)
{
	int k, i;
	sb_empty(b);
	for (k = 0; k < 2; k++) {
		for (i = 0; i < b->t[k].ncfg; i++)
			free(b->t[k].cfg[i].extra);
		free(b->t[k].cfg);
		free(b->t[k].rg);
	}
	free(b->pend);
	free(b->frag);
	free(b->initseg);
	free(b);
}

/* The source is let go of by its element (which has stopped its thread): closed, its buffers gone. */
static void mse_detach(struct msrc *ms)
{
	int i;
	for (i = 0; i < ms->nb; i++)
		sb_free(ms->b[i]);
	ms->nb = 0;
	ms->state = MS_CLOSED;
	ms->meta = false;
	ms->duration = NAN;
	ms->m = NULL;
}

/* A page is closed: its sources go (its elements were stopped first). */
static void mse_content_closed(struct html_content *c)
{
	struct msrc **q = &sources;
	while (*q != NULL) {
		struct msrc *ms = *q;
		if (ms->html != c) {
			q = &ms->next;
			continue;
		}
		*q = ms->next;
		mse_detach(ms);
		pthread_mutex_destroy(&ms->lock);
		free(ms->url);
		free(ms);
	}
}

static void mse_duration(struct msrc *ms, double v)
{
	pthread_mutex_lock(&ms->lock);
	ms->duration = v;
	pthread_mutex_unlock(&ms->lock);
	if (ms->m != NULL && ms->m->ready >= HAVE_METADATA && !(ms->m->duration == v)) {
		ms->m->duration = v;
		queue_event(ms->m, "durationchange");
	}
}

/* What a type names: the container (BOX_*), or -1 if a source buffer cannot be made for it. */
static int mse_type(const char *type)
{
	static const char *const mp4[] = { "avc1", "avc3", "mp4a.40", "mp4a.66", "mp4a.67", "mp4a.68", "mp4a.69", "mp4a.6b",
		"vp09", "av01", "opus", "flac", "mp4v.20", "mp3" };
	static const char *const webm[] = { "vp8", "vp9", "vp09", "vp08", "av01", "opus", "vorbis" };
	const char *semi = strchr(type, ';'), *codecs;
	size_t tl = semi ? (size_t) (semi - type) : strlen(type);
	int box;
	while (*type == ' ') {
		type++;
		tl--;
	}
	while (tl > 0 && type[tl - 1] == ' ')
		tl--;
	if (tl == 9 && (strncasecmp(type, "video/mp4", 9) == 0 || strncasecmp(type, "audio/mp4", 9) == 0))
		box = BOX_MP4;
	else if (tl == 10 && (strncasecmp(type, "video/webm", 10) == 0 || strncasecmp(type, "audio/webm", 10) == 0))
		box = BOX_WEBM;
	else
		return -1;
	codecs = semi ? strcasestr(semi, "codecs=") : NULL;
	if (codecs == NULL)
		return box;
	codecs += 7;
	if (*codecs == '"' || *codecs == '\'')
		codecs++;
	for (;;) {
		const char *const *list = box == BOX_MP4 ? mp4 : webm;
		size_t count = box == BOX_MP4 ? sizeof mp4 / sizeof mp4[0] : sizeof webm / sizeof webm[0], n = 0, i;
		bool known = false;
		while (*codecs == ' ')
			codecs++;
		while (codecs[n] && codecs[n] != ',' && codecs[n] != '"' && codecs[n] != '\'' && codecs[n] != ';')
			n++;
		while (n > 0 && codecs[n - 1] == ' ')
			n--;
		for (i = 0; i < count && !known; i++) {
			size_t l = strlen(list[i]);
			known = n >= l && strncasecmp(codecs, list[i], l) == 0 && (n == l || codecs[l] == '.');
		}
		if (n == 0 || !known)
			return -1;
		codecs += n;
		while (*codecs == ' ')
			codecs++;
		if (*codecs != ',')
			break;
		codecs++;
	}
	return box;
}

/* Room is made in a buffer's tracks for `more` bytes to come: what is wholly behind the playhead's group goes
 * first, from the start; then groups ahead of the playhead's range, from the end. True if a track is still full. */
static bool mse_evict(struct msbuf *b, size_t more)
{
	struct msrc *ms = b->ms;
	double now_t = ms->m != NULL ? current_time(ms->m) : 0;
	bool full = false;
	int k;
	pthread_mutex_lock(&ms->lock);
	for (k = 0; k < 2; k++) {
		struct mtrack *t = &b->t[k];
		size_t budget = mse_budget[k];
		if (!t->present || t->bytes + more <= budget)
			continue;
		{
			/* (from the start, group by group: all before the group the playhead is in) */
			double keep = -INFINITY;
			uint32_t keep_gop = 0;
			size_t freed = 0;
			int i, j = 0;
			for (i = 0; i < t->n; i++)
				if (t->f[i].key && t->f[i].pts <= now_t && t->f[i].pts > keep) {
					keep = t->f[i].pts;
					keep_gop = t->f[i].gop;
				}
			while (j < t->n && t->bytes - freed + more > budget && t->f[j].gop != keep_gop && t->f[j].pts < keep) {
				uint32_t g = t->f[j].gop;
				for (; j < t->n && t->f[j].gop == g; j++)
					freed += t->f[j].size + sizeof t->f[j];
			}
			if (j > 0) {
				for (i = 0; i < j; i++)
					free(t->f[i].data);
				memmove(t->f, t->f + j, (size_t) (t->n - j) * sizeof *t->f);
				t->n -= j;
				t->bytes -= freed;
				t->rg_ok = false;
			}
		}
		if (t->bytes + more > budget) {
			/* (from the end: whole groups in ranges after the playhead's, not where frames are being appended) */
			double end = now_t;
			int i;
			tr_ranges(t);
			for (i = 0; i < t->nrg; i++)
				if (t->rg[2 * i] <= now_t + tr_tol(t) && now_t < t->rg[2 * i + 1])
					end = t->rg[2 * i + 1];
			while (t->n > 0 && t->bytes + more > budget) {
				int j = t->n - 1;
				double from;
				while (j > 0 && !t->f[j].key)
					j--;
				from = t->f[j].pts;
				if (from <= end || (t->have_last && fabs(t->f[t->n - 1].dts - t->last_dts) < 1e-9))
					break;
				tr_remove(t, from, INFINITY, true);
			}
		}
		if (t->bytes + more > budget)
			full = true;
	}
	pthread_mutex_unlock(&ms->lock);
	return full;
}

/* Bytes appended to a buffer: 0, or 1 if they cannot be played (the append's error). */
static int mse_append(struct msbuf *b, const uint8_t *data, size_t n)
{
	struct msrc *ms = b->ms;
	bool ok = true, was = b->init;
	double t0 = mse_trace ? now() : 0, high;
	size_t before = ms->appended;
	pthread_mutex_lock(&ms->lock);
	if (b->pend_len + n > b->pend_cap) {
		size_t cap = b->pend_len + n + (b->pend_len + n) / 2;
		uint8_t *np = cap <= (size_t) MSE_MAX_BOX * 2 ? realloc(b->pend, cap) : NULL;
		if (np == NULL)
			ok = false;
		else {
			b->pend = np;
			b->pend_cap = cap;
		}
	}
	if (ok) {
		memcpy(b->pend + b->pend_len, data, n);
		b->pend_len += n;
		ok = b->box == BOX_MP4 ? mp4_parse(b) : webm_parse(b);
		if (ok && b->box == BOX_WEBM && b->pend_len == 0)
			ok = webm_flush(b);
	}
	if (!ok)
		sb_reset(b);
	high = b->gend;
	pthread_mutex_unlock(&ms->lock);
	ms->last_append = now();
	if (mse_trace)
		fprintf(stderr, "mse-append: sb=%d bytes=%zu taken=%zu ok=%d ms=%.3f demux=%s\n", b->id, n, ms->appended - before, ok,
			(now() - t0) * 1e3, mse_demux ? "ffmpeg" : "own");
	if (ok && b->init && !was && isnan(ms->duration))
		mse_duration(ms, b->init_dur > 0 ? b->init_dur : INFINITY);
	if (ok && !isnan(ms->duration) && high > ms->duration)
		mse_duration(ms, high);
	mse_wake(ms);
	return ok ? 0 : 1;
}

/* remove(start, end): the frames from start to the random access point at or after end. */
static void mse_remove(struct msbuf *b, double start, double end)
{
	int k, i;
	pthread_mutex_lock(&b->ms->lock);
	for (k = 0; k < 2; k++) {
		struct mtrack *t = &b->t[k];
		double to = end;
		bool found = false;
		if (!t->present)
			continue;
		for (i = 0; i < t->n; i++)
			if (t->f[i].key && t->f[i].pts >= end && (!found || t->f[i].pts < to)) {
				to = t->f[i].pts;
				found = true;
			}
		tr_remove(t, start, to, true);
	}
	pthread_mutex_unlock(&b->ms->lock);
	mse_wake(b->ms);
}

/* --- the element's side (the browser's thread) ---------------------------------------------- */

/* The element's ranges, as media.c's time_ranges gives them: buffered, or what can be sought to. */
static int mse_time_ranges(struct msrc *ms, double *out, int max, bool seekable)
{
	double r[2 * MSE_RANGES];
	int n;
	pthread_mutex_lock(&ms->lock);
	n = ms_ranges(ms, r);
	pthread_mutex_unlock(&ms->lock);
	if (seekable) {
		/* (the whole duration; of a stream without one, from the start to the end of what is buffered) */
		double end = isfinite(ms->duration) ? ms->duration : n > 0 ? r[2 * n - 1] : 0;
		if (isnan(ms->duration) || !(end > 0))
			return 0;
		out[0] = 0;
		out[1] = end;
		return 1;
	}
	if (n > max)
		n = max;
	memcpy(out, r, (size_t) n * 2 * sizeof *r);
	return n;
}

/* How far the data reaches from time t: the end of the range t is in (a range that starts within a small gap
 * after t counts), or NAN if t is in none; *last, whether that is the end of all there will be. */
static double mse_avail(struct msrc *ms, double t, bool *last)
{
	double r[2 * MSE_RANGES], tol, end = NAN, high;
	int n, i;
	pthread_mutex_lock(&ms->lock);
	n = ms_ranges(ms, r);
	tol = ms_tol(ms);
	high = ms_high(ms);
	pthread_mutex_unlock(&ms->lock);
	for (i = 0; i < n; i++)
		if (r[2 * i] - tol <= t + 1e-6 && t < r[2 * i + 1]) {
			end = r[2 * i + 1];
			break;
		}
	*last = false;
	if (ms->state == MS_ENDED) {
		/* (at the end of an ended stream nothing is waited for) */
		if (n > 0 && t >= r[2 * n - 1] - tol) {
			end = fmax(t, r[2 * n - 1]);
			*last = true;
		} else if (!isnan(end) && end >= high - tol) {
			*last = true;
		}
	}
	return end;
}

/* The element's ready state follows what is buffered at its time: called from its tick, once it has its metadata and
 * is not seeking. `ready`: its thread has a picture, or sound, of where it is. Playing stops (waiting) before the
 * data runs out and starts again (canplay, playing) when there is more. */
static void mse_ready(struct media *m, bool ready)
{
	/* (the tick goes on while a picture of data that is there is awaited) */
	struct msrc *ms = m->ms;
	double t = current_time(m), end, ahead;
	bool last, running = !m->paused && m->ready >= HAVE_FUTURE_DATA;
	int level, old = m->ready;
	end = mse_avail(ms, t, &last);
	ahead = isnan(end) ? -1 : end - t;
	m->mse_poll = !ready && !isnan(end);
	if (!ready || isnan(end))
		level = HAVE_METADATA;
	else if (last || ahead >= MSE_ENOUGH)
		level = HAVE_ENOUGH_DATA;
	else if (ahead >= (running ? MSE_LOW : MSE_RESUME))
		level = old >= HAVE_FUTURE_DATA ? old : HAVE_FUTURE_DATA;
	else
		level = HAVE_CURRENT_DATA;
	if (level == old)
		return;
	if (level >= HAVE_CURRENT_DATA && !m->had_data) {
		m->had_data = true;
		queue_event(m, "loadeddata");
	}
	if (level < HAVE_FUTURE_DATA && old >= HAVE_FUTURE_DATA) {
		if (!m->paused) {
			if (!isnan(end) && t > end)
				t = end;
			m->current = t;
			set_running(m, false);
			m->pending_playing = true;
			m->stalled_at = now();
			queue_event(m, "timeupdate");
			queue_event(m, "waiting");
		}
		m->ready = level;
		return;
	}
	m->ready = level;
	if (level >= HAVE_FUTURE_DATA && old < HAVE_FUTURE_DATA) {
		queue_event(m, "canplay");
		if (!m->paused) {
			m->pending_playing = false;
			m->stalled_at = 0;
			queue_event(m, "playing");
			set_running(m, true);
		}
	}
	if (level == HAVE_ENOUGH_DATA) {
		queue_event(m, "canplaythrough");
		if (!m->autoplayed && m->paused && has_attr(m->node, "autoplay")) {
			m->autoplayed = true;
			if (may_play(m))
				play(m);
		}
	}
}

/* --- the element's thread ------------------------------------------------------------------- */

static void cfg_copy_free(struct mcfg *c)
{
	if (c != NULL) {
		free(c->extra);
		free(c);
	}
}

static struct mcfg *cfg_copy(const struct mcfg *c)
{
	struct mcfg *n = malloc(sizeof *n);
	if (n == NULL)
		return NULL;
	*n = *c;
	n->extra = NULL;
	if (c->extra_len > 0) {
		n->extra = malloc((size_t) c->extra_len);
		if (n->extra == NULL) {
			free(n);
			return NULL;
		}
		memcpy(n->extra, c->extra, (size_t) c->extra_len);
	}
	return n;
}

/* A decoder for a track's configuration. */
static AVCodecContext *mse_codec(struct dec *d, const struct mcfg *c, bool video)
{
	const AVCodec *codec = avcodec_find_decoder(c->codec);
	AVCodecParameters *par;
	AVCodecContext *cc;
	if (codec == NULL || (par = avcodec_parameters_alloc()) == NULL)
		return NULL;
	par->codec_type = video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO;
	par->codec_id = c->codec;
	if (video) {
		par->width = c->w;
		par->height = c->h;
	} else {
		par->sample_rate = c->rate;
		if (c->ch > 0)
			av_channel_layout_default(&par->ch_layout, c->ch);
	}
	if (c->extra_len > 0) {
		par->extradata = av_mallocz((size_t) c->extra_len + AV_INPUT_BUFFER_PADDING_SIZE);
		if (par->extradata != NULL) {
			memcpy(par->extradata, c->extra, (size_t) c->extra_len);
			par->extradata_size = c->extra_len;
		}
	}
	cc = avcodec_alloc_context3(codec);
	if (cc == NULL || avcodec_parameters_to_context(cc, par) < 0) {
		avcodec_parameters_free(&par);
		avcodec_free_context(&cc);
		return NULL;
	}
	avcodec_parameters_free(&par);
	cc->pkt_timebase = (AVRational) { 1, 1000000 };
	cc->thread_count = 1;
	if (video && codec->id != AV_CODEC_ID_AV1 && (codec->capabilities & (AV_CODEC_CAP_FRAME_THREADS | AV_CODEC_CAP_SLICE_THREADS))) {
		cc->thread_count = video_threads(c->w, c->h, (AVRational) { 30, 1 });
		cc->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
	}
	if (avcodec_open2(cc, codec, NULL) < 0) {
		avcodec_free_context(&cc);
		return NULL;
	}
	if (video)
		d->st_threads = cc->thread_count;
	return cc;
}

/* A frame of another codec than its track's decoder is for: another decoder (pictures or sound still inside the old
 * one are lost). NULL if there is none: the track is given up, and the element told of a decoding error. */
static AVCodecContext *mse_swap(struct dec *d, bool video, const struct mcfg *c)
{
	AVCodecContext **cc = video ? &d->vc : &d->ac;
	if (video)
		ossys_vdec_lavc_close(&d->vx);
	avcodec_free_context(cc);
	*cc = mse_codec(d, c, video);
	if (video && *cc != NULL) {
		d->colours_asked = false;
		d->vx = ossys_vdec_lavc_open(*cc);
	}
	if (*cc == NULL) {
		if (video)
			d->vs = -1;
		else
			d->as = -1;
		pthread_mutex_lock(&d->lock);
		if (d->error == 0)
			d->error = ERR_DECODE;
		pthread_mutex_unlock(&d->lock);
	}
	return *cc;
}

/* A sound frame decoded from a MediaSource, before it is resampled: the resampler is made for what the decoder gives
 * (known only now, and it may change with an initialisation segment), and a small gap before the frame (one that
 * playing goes across) is filled with silence, so that the sound's clock keeps the media's time. False: no
 * resampler. */
static bool mse_sound(struct dec *d, AVFrame *f, double pts)
{
	if (d->swr == NULL || f->sample_rate != d->swr_rate || f->format != d->swr_fmt || f->ch_layout.nb_channels != d->swr_ch) {
		AVChannelLayout in, out;
		av_channel_layout_default(&out, d->ch);
		if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC || f->ch_layout.nb_channels <= 0)
			av_channel_layout_default(&in, f->ch_layout.nb_channels > 0 ? f->ch_layout.nb_channels : 1);
		else if (av_channel_layout_copy(&in, &f->ch_layout) < 0)
			return false;
		swr_free(&d->swr);
		if (swr_alloc_set_opts2(&d->swr, &out, AV_SAMPLE_FMT_S16, d->rate, &in, f->format, f->sample_rate, 0, NULL) < 0 ||
				swr_init(d->swr) < 0) {
			swr_free(&d->swr);
			av_channel_layout_uninit(&in);
			return false;
		}
		av_channel_layout_uninit(&in);
		d->swr_rate = f->sample_rate;
		d->swr_fmt = f->format;
		d->swr_ch = f->ch_layout.nb_channels;
	}
	if (d->pcm_started && !isnan(pts) && d->bps > 0) {
		double gap = pts - (d->pcm_pts0 + d->pcm_len / (double) d->bps);
		if (gap > 0.01 && gap <= 1.0) {
			size_t z = (size_t) (gap * d->rate) * (size_t) d->ch * 2;
			if (pcm_room(d, z)) {
				memset(d->pcm + d->pcm_len, 0, z);
				d->pcm_len += z;
			}
		}
	}
	return true;
}

/* The element's thread begins: it waits until every buffer of the source has its initialisation segment, then
 * opens a decoder for the first video track and the first sound track. False: stopped, or nothing can be played. */
static bool mse_open(struct dec *d)
{
	struct msrc *ms = d->ms;
	struct mcfg *cfg[2] = { NULL, NULL };
	double duration = NAN;
	int i, k;
	for (;;) {
		bool quit, go;
		struct timespec ts;
		pthread_mutex_lock(&d->lock);
		quit = d->quit;
		pthread_mutex_unlock(&d->lock);
		if (quit)
			return false;
		pthread_mutex_lock(&ms->lock);
		go = false;
		for (i = 0; i < ms->nb; i++)
			if (!ms->b[i]->removed)
				go = true;
		for (i = 0; i < ms->nb; i++)
			if (!ms->b[i]->removed && !ms->b[i]->init)
				go = false;
		if (go) {
			for (i = 0; i < ms->nb; i++)
				for (k = 0; k < 2; k++) {
					struct mtrack *t = &ms->b[i]->t[k];
					if (ms->b[i]->removed || !t->present || d->mt[k] != NULL)
						continue;
					d->mt[k] = t;
					d->mb[k] = ms->b[i];
					cfg[k] = cfg_copy(&t->cfg[0]);
					d->rd[k].cfg = 0;
				}
			duration = ms->duration;
			ms->meta = true;
		}
		pthread_mutex_unlock(&ms->lock);
		if (go)
			break;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 20 * 1000000;
		if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
		pthread_mutex_lock(&d->lock);
		if (!d->quit)
			pthread_cond_timedwait(&d->cond, &d->lock, &ts);
		pthread_mutex_unlock(&d->lock);
	}
	if (cfg[0] != NULL && (d->vc = mse_codec(d, cfg[0], true)) != NULL) {
		d->vs = 0;
		d->vx = ossys_vdec_lavc_open(d->vc);
	}
	if (cfg[1] != NULL && (d->ac = mse_codec(d, cfg[1], false)) != NULL) {
		d->as = 1;
		d->rate = cfg[1]->rate < 8000 ? 8000 : cfg[1]->rate > 48000 ? 48000 : cfg[1]->rate;
		d->ch = cfg[1]->ch > 1 ? 2 : 1;
		d->bps = d->rate * d->ch * 2;
	}
	d->v_frame = 0.04;
	d->frame = av_frame_alloc();
	d->pkt = av_packet_alloc();
	if ((d->vs < 0 && d->as < 0) || d->frame == NULL || d->pkt == NULL) {
		cfg_copy_free(cfg[0]);
		cfg_copy_free(cfg[1]);
		return false;
	}
	d->mse_wait = true;
	pthread_mutex_lock(&d->lock);
	d->meta = true;
	d->has_video = d->vs >= 0;
	d->has_audio = d->as >= 0;
	d->vw = d->vs >= 0 ? cfg[0]->w : 0;
	d->vh = d->vs >= 0 ? cfg[0]->h : 0;
	d->duration = duration;
	pthread_mutex_unlock(&d->lock);
	cfg_copy_free(cfg[0]);
	cfg_copy_free(cfg[1]);
	return true;
}

/* The tracks' reading places are put at time `to`: the video's at the random access point at or before it, the
 * sound's a little before it. False if the time is not buffered (in every track): the thread waits and asks again. */
static bool mse_seek(struct dec *d, double to)
{
	struct msrc *ms = d->ms;
	double r[2 * MSE_RANGES], tol, at = NAN;
	bool ok = true;
	int n, i, k;
	pthread_mutex_lock(&ms->lock);
	n = ms_ranges(ms, r);
	tol = ms_tol(ms);
	for (i = 0; i < n; i++)
		if (r[2 * i] - tol <= to + 1e-6 && to < r[2 * i + 1]) {
			at = fmax(to, r[2 * i]);
			break;
		}
	if (isnan(at)) {
		if (ms->state == MS_ENDED && (n == 0 || to >= r[2 * n - 1] - tol)) {
			/* (the end of an ended stream: nothing more to read) */
			for (k = 0; k < 2; k++) {
				d->rd[k].have = false;
				d->rd[k].start_dts = INFINITY;
			}
		} else {
			ok = false;
		}
	}
	for (k = 0; k < 2 && ok && !isnan(at); k++) {
		struct mtrack *t = d->mt[k];
		int j = -1;
		if (t == NULL)
			continue;
		if (d->mb[k]->removed) {
			d->rd[k].have = false;
			d->rd[k].start_dts = INFINITY;
			continue;
		}
		if (k == 0) {
			for (i = 0; i < t->n; i++)
				if (t->f[i].key && t->f[i].pts <= at + 1e-4 && (j < 0 || t->f[i].pts >= t->f[j].pts))
					j = i;
		} else {
			for (i = 0; i < t->n && j < 0; i++)
				if (t->f[i].pts + t->f[i].dur > at + 1e-6)
					j = i;
			/* (a few frames before, for the decoder to settle: their sound is cut off again) */
			for (i = 0; i < 3 && j > 0 && t->f[j].pts - (t->f[j - 1].pts + t->f[j - 1].dur) < 1e-3; i++)
				j--;
		}
		if (j < 0) {
			ok = false;
			break;
		}
		d->rd[k].have = false;
		d->rd[k].start_dts = t->f[j].dts;
		d->rd[k].gop = 0;
		d->rd[k].discard_dts = -INFINITY;
	}
	pthread_mutex_unlock(&ms->lock);
	return ok;
}

/* The next coded frame of track k, as a packet (times in microseconds; its opaque a configuration, when the frame
 * needs another decoder than the one before it): 0; 1 if it is not there yet; 2 at the end of an ended stream. */
static int mse_next(struct dec *d, int k, AVPacket **out)
{
	struct msrc *ms = d->ms;
	struct mtrack *t = d->mt[k];
	struct mread *rd = &d->rd[k];
	struct cframe *f;
	AVPacket *pkt;
	int i, r = 0;
	*out = NULL;
	pthread_mutex_lock(&ms->lock);
	if (d->mb[k]->removed) {
		pthread_mutex_unlock(&ms->lock);
		return 2;
	}
	i = rd->have ? tr_lower(t, nextafter(rd->last_dts, INFINITY)) : tr_lower(t, rd->start_dts);
	if (i >= t->n) {
		r = ms->state == MS_ENDED ? 2 : 1;
		pthread_mutex_unlock(&ms->lock);
		return r;
	}
	f = &t->f[i];
	if (f->gop != rd->gop) {
		/* (another group: not across a gap; and from its random access point, if what was being read was
		 * replaced under the reader: the pictures before where it had got to are then passed over) */
		if (rd->have && f->dts - rd->last_end > tr_tol(t) + 1e-3) {
			pthread_mutex_unlock(&ms->lock);
			return 1;
		}
		if (!f->key) {
			int j = i;
			while (j > 0 && !t->f[j].key && t->f[j - 1].gop == f->gop)
				j--;
			if (!t->f[j].key) {
				pthread_mutex_unlock(&ms->lock);
				return 1;
			}
			if (rd->have)
				rd->discard_dts = f->dts;
			f = &t->f[j];
		}
	}
	pkt = av_packet_alloc();
	if (pkt == NULL || av_new_packet(pkt, (int) f->size) < 0) {
		av_packet_free(&pkt);
		pthread_mutex_unlock(&ms->lock);
		return 1;
	}
	memcpy(pkt->data, f->data, f->size);
	pkt->pts = llround(f->pts * 1e6);
	pkt->dts = llround(f->dts * 1e6);
	pkt->duration = llround(f->dur * 1e6);
	pkt->stream_index = k;
	if (f->key)
		pkt->flags |= AV_PKT_FLAG_KEY;
	/* (decoded for what follows it, not shown) */
	if (f->dts < rd->discard_dts)
		pkt->flags |= AV_PKT_FLAG_DISCARD;
	if (f->cfg != rd->cfg && f->cfg < t->ncfg) {
		const struct mcfg *c = &t->cfg[f->cfg], *was = rd->cfg < t->ncfg ? &t->cfg[rd->cfg] : NULL;
		if (was == NULL || was->codec != c->codec) {
			pkt->opaque = cfg_copy(c);
		} else if (c->extra_len > 0) {
			uint8_t *side = av_packet_new_side_data(pkt, AV_PKT_DATA_NEW_EXTRADATA, (size_t) c->extra_len);
			if (side != NULL)
				memcpy(side, c->extra, (size_t) c->extra_len);
		}
		rd->cfg = f->cfg;
	}
	rd->have = true;
	rd->last_dts = f->dts;
	rd->last_end = f->dts + f->dur;
	rd->gop = f->gop;
	pthread_mutex_unlock(&ms->lock);
	*out = pkt;
	return 0;
}

/* A turn of the element's thread: a seek that waited for its data is made if it can be, and each track's queue is
 * filled with the frames that follow. The end is when every track of an ended stream has none left; if more is
 * appended after that, the decoders that were emptied start afresh. True if anything was done. */
static bool mse_read(struct dec *d)
{
	bool did = false, end = true;
	int k;
	if (d->mse_wait) {
		if (!mse_seek(d, d->mse_to))
			return false;
		d->mse_wait = false;
	}
	for (k = 0; k < 2; k++) {
		struct pktq *q = k == 0 ? &d->vq : &d->aq;
		int want = k == 0 ? 8 : 24, r = 1;
		AVPacket *p;
		if ((k == 0 ? d->vs : d->as) < 0)
			continue;
		while (q->n < want && (r = mse_next(d, k, &p)) == 0) {
			double pe = (double) (p->pts + p->duration) / 1e6;
			if (k == 1 && pe > d->a_end)
				d->a_end = pe;
			if (k == 0 && p->duration > 0)
				d->v_frame = (double) p->duration / 1e6;
			if (!pq_push(q, p)) {
				cfg_copy_free(p->opaque);
				av_packet_free(&p);
			}
			did = true;
		}
		if (r != 2)
			end = false;
	}
	if (end && !d->eof) {
		d->eof = true;
	} else if (!end && d->eof && (!d->v_null || d->v_done) && (!d->a_null || d->a_done)) {
		if (d->v_null && d->vc != NULL) {
			avcodec_flush_buffers(d->vc);
			ossys_vdec_lavc_flush(d->vx);
			d->rd[0].gop = 0;
		}
		if (d->a_null && d->ac != NULL)
			avcodec_flush_buffers(d->ac);
		d->eof = d->v_null = d->a_null = d->v_done = d->a_done = false;
		did = true;
	}
	return did;
}

/* --- the script side's calls (ossys.js, "Media Source Extensions") ---------------------------- */

#include "javascript/duktape/duktape.h"

struct html_content *ossys_native_content(duk_context *ctx);
const uint8_t *ossys_native_bytes(duk_context *ctx, duk_idx_t idx, size_t *len);

enum { MO_CREATE, MO_URL, MO_ADD, MO_RMBUF, MO_PREPARE, MO_APPEND, MO_RANGES, MO_REMOVE, MO_SET, MO_GET, MO_DURATION,
	MO_END, MO_STATE, MO_RESET, MO_TYPE, MO_CHANGE };

duk_ret_t mse_native(duk_context *ctx);

duk_ret_t mse_native(duk_context *ctx)
{
	int op = duk_get_int(ctx, 0), id = duk_get_int(ctx, 1), i;
	struct html_content *c = ossys_native_content(ctx);
	struct msrc *ms = NULL;
	struct msbuf *b = NULL;
	mse_init();
	if (op == 16) {
		/* (asked only by a document of YouTube's, where no MediaSource is offered unless this is set: see ossys.js) */
		duk_push_boolean(ctx, getenv("WEBDOG_MSE_YOUTUBE") != NULL);
		return 1;
	}
	if (op == MO_TYPE) {
		duk_push_boolean(ctx, mse_type(duk_safe_to_string(ctx, 1)) >= 0);
		return 1;
	}
	if (c == NULL)
		return 0;
	switch (op) {
	case MO_CREATE:
		ms = calloc(1, sizeof *ms);
		if (ms == NULL)
			return 0;
		ms->id = ++mse_ids;
		ms->html = c;
		ms->duration = NAN;
		pthread_mutex_init(&ms->lock, NULL);
		ms->next = sources;
		sources = ms;
		duk_push_int(ctx, ms->id);
		return 1;
	case MO_URL: case MO_ADD: case MO_DURATION: case MO_END: case MO_STATE:
		ms = ms_find(id, c);
		if (ms == NULL)
			return 0;
		break;
	default:
		b = sb_find(id, c);
		if (b == NULL)
			return 0;
		ms = b->ms;
		break;
	}
	switch (op) {
	case MO_URL:
		free(ms->url);
		ms->url = duk_is_string(ctx, 2) ? strdup(duk_get_string(ctx, 2)) : NULL;
		return 0;
	case MO_ADD: {
		/* (the buffer's number; -1: the type cannot be played; -2: no more buffers; -3: the source is not open) */
		int box = mse_type(duk_safe_to_string(ctx, 2));
		bool meta;
		pthread_mutex_lock(&ms->lock);
		meta = ms->meta;
		pthread_mutex_unlock(&ms->lock);
		if (box < 0 || ms->state != MS_OPEN || meta || ms->nb == MSE_MAX_BUFS) {
			duk_push_int(ctx, box < 0 ? -1 : ms->state != MS_OPEN ? -3 : -2);
			return 1;
		}
		b = calloc(1, sizeof *b);
		if (b == NULL)
			return 0;
		b->id = ++mse_ids;
		b->ms = ms;
		b->box = box;
		b->win_end = INFINITY;
		b->tc_scale = 1000000;
		pthread_mutex_lock(&ms->lock);
		ms->b[ms->nb++] = b;
		pthread_mutex_unlock(&ms->lock);
		duk_push_int(ctx, b->id);
		return 1;
	}
	case MO_RMBUF:
		pthread_mutex_lock(&ms->lock);
		sb_empty(b);
		b->removed = true;
		pthread_mutex_unlock(&ms->lock);
		mse_wake(ms);
		return 0;
	case MO_PREPARE:
		duk_push_int(ctx, mse_evict(b, (size_t) duk_get_number(ctx, 2)) ? 1 : 0);
		return 1;
	case MO_APPEND: {
		size_t n = 0;
		const uint8_t *p = ossys_native_bytes(ctx, 2, &n);
		duk_push_int(ctx, p == NULL && n != 0 ? 1 : mse_append(b, p, n));
		return 1;
	}
	case MO_RANGES: {
		double r[2 * MSE_RANGES];
		int n;
		pthread_mutex_lock(&ms->lock);
		n = sb_ranges(b, r, ms->state == MS_ENDED ? sb_high(b) : NAN);
		pthread_mutex_unlock(&ms->lock);
		duk_push_array(ctx);
		for (i = 0; i < 2 * n; i++) {
			duk_push_number(ctx, r[i]);
			duk_put_prop_index(ctx, -2, (duk_uarridx_t) i);
		}
		return 1;
	}
	case MO_REMOVE:
		mse_remove(b, duk_get_number(ctx, 2), duk_get_number(ctx, 3));
		return 0;
	case MO_SET: {
		/* (0 the timestamp offset, 1 and 2 the append window, 3 the mode; 1 back: not in the middle of a segment) */
		int what = duk_get_int(ctx, 2);
		double v = duk_get_number(ctx, 3);
		if ((what == 0 || what == 3) && (b->pend_len > 0 || b->have_moof)) {
			duk_push_int(ctx, 1);
			return 1;
		}
		pthread_mutex_lock(&ms->lock);
		if (what == 0) {
			b->tso = v;
			if (b->sequence) {
				b->gstart = v;
				b->have_gstart = true;
			}
		} else if (what == 1) {
			b->win_start = v;
		} else if (what == 2) {
			b->win_end = v;
		} else if (what == 3) {
			b->sequence = v != 0;
			if (b->sequence) {
				b->gstart = b->gend;
				b->have_gstart = true;
			}
		}
		pthread_mutex_unlock(&ms->lock);
		duk_push_int(ctx, 0);
		return 1;
	}
	case MO_GET:
		duk_push_array(ctx);
		duk_push_number(ctx, b->tso); duk_put_prop_index(ctx, -2, 0);
		duk_push_number(ctx, b->win_start); duk_put_prop_index(ctx, -2, 1);
		duk_push_number(ctx, b->win_end); duk_put_prop_index(ctx, -2, 2);
		duk_push_boolean(ctx, b->sequence); duk_put_prop_index(ctx, -2, 3);
		duk_push_boolean(ctx, b->init); duk_put_prop_index(ctx, -2, 4);
		duk_push_number(ctx, (double) (b->t[0].bytes + b->t[1].bytes)); duk_put_prop_index(ctx, -2, 5);
		return 1;
	case MO_DURATION:
		if (duk_is_number(ctx, 2)) {
			/* (1 back: shorter than what is buffered, which remove() must take away first) */
			double v = duk_get_number(ctx, 2), high = 0;
			int k, j;
			pthread_mutex_lock(&ms->lock);
			for (i = 0; i < ms->nb; i++)
				for (k = 0; k < 2; k++)
					for (j = 0; j < ms->b[i]->t[k].n; j++)
						high = fmax(high, ms->b[i]->t[k].f[j].pts);
			high = v < high ? NAN : fmax(v, ms_high(ms));
			pthread_mutex_unlock(&ms->lock);
			if (isnan(high)) {
				duk_push_int(ctx, 1);
				return 1;
			}
			mse_duration(ms, high);
			duk_push_int(ctx, 0);
			return 1;
		}
		duk_push_number(ctx, ms->state == MS_CLOSED ? NAN : ms->duration);
		return 1;
	case MO_END: {
		/* (0: the end of the stream, the duration then where the data ends; 1 a network error, 2 a decode error) */
		int how = duk_get_int(ctx, 2);
		if (ms->state == MS_CLOSED)
			return 0;
		pthread_mutex_lock(&ms->lock);
		for (i = 0; i < ms->nb; i++)
			if (ms->b[i]->box == BOX_WEBM)
				webm_flush(ms->b[i]);
		ms->state = MS_ENDED;
		pthread_mutex_unlock(&ms->lock);
		if (how == 0) {
			double high;
			pthread_mutex_lock(&ms->lock);
			high = ms_high(ms);
			pthread_mutex_unlock(&ms->lock);
			mse_duration(ms, high);
		} else if (ms->m != NULL && ms->m->d != NULL) {
			pthread_mutex_lock(&ms->m->d->lock);
			if (ms->m->d->error == 0)
				ms->m->d->error = how == 1 ? ERR_NETWORK : ERR_DECODE;
			pthread_mutex_unlock(&ms->m->d->lock);
		}
		mse_wake(ms);
		return 0;
	}
	case MO_STATE:
		if (duk_is_number(ctx, 2) && ms->state == MS_ENDED) {
			/* (an append or a remove after the end: open again) */
			pthread_mutex_lock(&ms->lock);
			ms->state = MS_OPEN;
			pthread_mutex_unlock(&ms->lock);
			if (ms->m != NULL)
				ms->m->network = NET_LOADING;
		}
		duk_push_int(ctx, ms->state);
		return 1;
	case MO_RESET:
		/* (abort(): what was being parsed is dropped, with frames held; the append window is whole again) */
		pthread_mutex_lock(&ms->lock);
		if (b->box == BOX_WEBM)
			webm_flush(b);
		sb_reset(b);
		b->win_start = 0;
		b->win_end = INFINITY;
		pthread_mutex_unlock(&ms->lock);
		return 0;
	case MO_CHANGE: {
		int box = mse_type(duk_safe_to_string(ctx, 2));
		if (box < 0) {
			duk_push_int(ctx, -1);
			return 1;
		}
		pthread_mutex_lock(&ms->lock);
		if (b->box == BOX_WEBM)
			webm_flush(b);
		sb_reset(b);
		b->box = box;
		b->init_len = 0;
		pthread_mutex_unlock(&ms->lock);
		duk_push_int(ctx, 0);
		return 1;
	}
	default:
		return 0;
	}
}
