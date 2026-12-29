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
 * The video and audio elements (OSSys; see media.h, ADR 0120).
 *
 * Each element a script or the box tree asks about has a record (the node's
 * user data, freed with the node). Its source (the src attribute, else the
 * first source child of a type it can play) is fetched with NetSurf's
 * fetchers into memory, in order, as it comes, and from a server that takes
 * range requests also from where a seek wants it (runs of bytes held, ADR
 * 0121); a thread of the record's own
 * reads it through an AVIOContext (waiting for bytes not yet come), demuxes
 * and decodes with FFmpeg's libraries (a large picture's decoder with
 * threads of its own: video_threads), converts pictures to the painter's
 * pixels, at the size they are drawn at, in four slots and writes sound to
 * /dev/dsp (non-blocking, so the one thread does both). The clock is the sound's (what was written less
 * what the device still holds), else the wall's: with no sound, and after the
 * last of it. The main thread looks
 * every 15 ms while anything is going on (never for a page without media,
 * nor for media paused and loaded): it shows the latest picture due, and
 * tells the script side by events.
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <time.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include "vdec_lavc.h"	/* (the base's toolchains/ports/common: the browser's own decoder, where asked for) */
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include <plutovg.h>
#include <dom/dom.h>

#include "utils/errors.h"
#include "utils/log.h"
#include "utils/corestrings.h"
#include "utils/nsurl.h"
#include "utils/nsoption.h"
#include "netsurf/misc.h"
#include "netsurf/content.h"
#include "netsurf/plotters.h"
#include "netsurf/plot_paint.h"
#include "netsurf/layout.h"
#include "content/fetch.h"
#include "content/llcache.h"
#include "content/hlcache.h"
#include "content/content_protected.h"
#include "desktop/gui_internal.h"

#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_construct.h"
#include "html/private.h"
#include "html/relayout.h"
#include "html/media.h"
#include "javascript/duktape/ossys_scripts.h"

/* The most bytes of a source kept (in memory): larger ones fail. */
#define MEDIA_MAX_BYTES (512u * 1024 * 1024)
/* Before the fetch going on has a rate (its first quarter second), bytes
 * wanted further ahead of it than this are asked for by a range at once. */
#define MEDIA_NEAR_BYTES (256 * 1024)
/* With a rate, bytes it would take longer than this to reach are asked for. */
#define MEDIA_NEAR_SECONDS 2.0
/* Reading ahead (read_ahead): with this many seconds of a file held past the place it is read at (and not less than
 * MEDIA_AHEAD_LEAST bytes), or MEDIA_AHEAD_BYTES of it, the fetch is stopped; with half of that left it is begun again
 * from there. */
#define MEDIA_AHEAD_SECONDS 60.0
#define MEDIA_AHEAD_LEAST (2 * 1024 * 1024)
#define MEDIA_AHEAD_BYTES (16 * 1024 * 1024)
/* A range that broke off is asked for again so often, half a second apart and more, before the whole is. */
#define MEDIA_RANGE_TRIES 4
/* The largest picture converted (larger ones are scaled down to it). */
#define MEDIA_MAX_W 1920
#define MEDIA_MAX_H 1080
#define NSLOT 4
#define TICK_MS 15
/* A controls bar's height, in CSS pixels. */
#define BAR 30

enum { NET_EMPTY, NET_IDLE, NET_LOADING, NET_NO_SOURCE };
enum { HAVE_NOTHING, HAVE_METADATA, HAVE_CURRENT_DATA, HAVE_FUTURE_DATA, HAVE_ENOUGH_DATA };
enum { ERR_ABORTED = 1, ERR_NETWORK, ERR_DECODE, ERR_SRC_NOT_SUPPORTED };
enum { SLOT_FREE, SLOT_QUEUED, SLOT_SHOWN };

/* What a stage of playing costs, counted only when asked for (WEBDOG_MEDIA_STATS, below): how often, the
 * milliseconds in all and the longest. */
struct stage {
	unsigned n;
	double sum, max;
};

struct slot {
	uint8_t *buf;
	plutovg_surface_t *surf;
	int w, h;
	double pts;
	int state;
};

struct pktq {
	AVPacket **p;
	int n, cap;
};

/* Bytes of the source held, from byte `at`: runs are kept in order and apart
 * (two that meet become one). */
struct run {
	int64_t at;
	uint8_t *data;
	size_t len, cap;
};

struct msrc;
struct msbuf;
struct mtrack;

/* Where the element's thread is in a track of a MediaSource (mse.c): the decode time of the frame it last took (or,
 * after a seek, of the one to start at), where that frame ended, its group and its configuration, and the decode
 * time up to which frames are decoded only for what follows them. */
struct mread {
	bool have;
	double last_dts, last_end, start_dts, discard_dts;
	uint32_t gop;
	int cfg;
};

/* What the element's thread shares with the main thread (under lock), and
 * its own. */
struct dec {
	pthread_t thread;
	bool started;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	/* the source's bytes, as they come (the main thread writes) */
	struct run *runs;
	int nruns, capruns;
	size_t held;		/* the bytes the runs hold */
	int64_t total;		/* the source's length (the server's, or where its whole ended), or -1 */
	bool failed, quit;
	bool ranges;		/* the server takes range requests (ADR 0121) */
	int64_t fpos;		/* where the fetch going on puts its next byte, or -1: none */
	int64_t want;		/* a byte the thread waits for that is not held, or -1 */
	int64_t at;		/* the byte after the last the thread was given */
	/* asked of the thread */
	bool playing, muted;
	double volume;
	int seek_serial;
	double seek_to;
	/* told by the thread */
	bool meta, ready, drained;
	int vw, vh, error, done_serial;
	double duration, end_time;
	bool has_audio, has_video;
	/* where the bytes are in time (made at the open from the demuxer's index, in byte order, times never going
	 * back), and the file's bit rate, for `buffered` */
	int64_t *map_pos;
	double *map_time;
	int nmap;
	int64_t bit_rate;
	struct slot slots[NSLOT];
	double clock_pts, clock_t;
	bool clock_running;
	/* its stages' costs (WEBDOG_MEDIA_STATS): packets read, pictures decoded, pictures converted */
	struct stage st_demux, st_decode, st_convert;
	/* video packets taken from the queue (those not decoded are skipped), late pictures not converted, the most
	 * that was skipped (SKIP_*), and times the sound device was found empty with sound still to play */
	unsigned st_packets, st_late_drop, st_gaps;
	int st_skip;
	int st_threads, st_w, st_h;	/* the video decoder's threads, and the size last converted to */
	/* the size the picture is drawn at, in the screen's pixels (the main thread's, at each redraw; 0 until the
	 * first): pictures are converted to it, so that the painter has only to copy them */
	int box_w, box_h;

	/* the thread's own */
	int64_t pos;
	AVFormatContext *fmt;
	AVIOContext *avio;
	AVCodecContext *vc, *ac;
	/* the browser's decoder in place of vc (ADR 0158), where WebDog was started with OSSYS_WEBCODECS=1 and the
	 * browser will decode the stream; vc then stands by, and takes over if that one fails (vdec_lavc.c) */
	OssysVdec *vx;
	int vs, as;
	struct SwsContext *sws;
	uint8_t *pick;		/* a picture's planes sampled at the size drawn (put_picture), pick_w by pick_h */
	int *pick_x;
	int pick_w, pick_h;
	int sws_w, sws_h, sws_fmt, sws_dw, sws_dh;
	struct SwrContext *swr;
	int rate, ch, bps;	/* the sound written: rate, channels, bytes a second */
	int dsp;
	bool dsp_tried, was_playing, wrote;
	uint8_t *pcm;		/* decoded sound, S16; pcm_cur the next byte to write */
	size_t pcm_len, pcm_cap, pcm_cur;
	double pcm_pts0;
	bool pcm_started;
	struct pktq vq, aq;
	bool eof, v_null, a_null, v_done, a_done;
	int cur_serial;
	double skip_until, v_end, a_end;
	double st_pending;	/* milliseconds the video decoder has taken since its last picture */
	/* keeping up with the clock (keep_up): what is skipped now (SKIP_*) and what is wanted, when that last changed
	 * and how late the decoder was then, since when it has been in time (0: it is not), how long it must be so
	 * before more is decoded again, a picture's time, and when a picture was last converted */
	int skip, skip_want;
	double skip_t, skip_lag, ok_since, hold, v_frame, put_t;
	AVFrame *frame;
	AVPacket *pkt;
	/* Media Source Extensions (mse.c): the source whose frames are read in place of a demuxer's packets, the video
	 * and the sound track read and their buffers, where the reading is, a seek that waits for its data, what the
	 * resampler was made for and the size of the last picture decoded */
	struct msrc *ms;
	struct mtrack *mt[2];
	struct msbuf *mb[2];
	struct mread rd[2];
	bool mse_wait;
	double mse_to;
	int swr_rate, swr_fmt, swr_ch, dec_w, dec_h;
};

struct media {
	struct dom_node *node;	/* not a reference: the record goes with the node */
	struct html_content *html;
	bool video;
	char *src;		/* the source being played (absolute), or NULL */
	struct dom_node *source; /* the source element it came from, or NULL */
	int source_index;	/* which of the candidates it is */
	nsurl *url;
	struct fetch *fetch;
	int redirects;
	/* the fetch going on (ADR 0121) */
	int64_t fetch_at;	/* the byte it began at (above 0: asked for by a range) */
	bool fetch_ranged;	/* it asked for a range */
	bool fetch_settled;	/* its answer's headers were looked at (at its first byte) */
	bool fetch_dropped;	/* what it brings is not wanted: it is stopped, by next_fetch */
	bool answered;		/* a 2xx answer came for the source: its length and the server's ways are known */
	bool ranges_refused;	/* a range request failed: none is asked for again */
	int range_tries;	/* ranges broken off, or not answered, one after another (after one was answered) */
	bool range_answered;
	double fetch_t0;	/* when its first byte came, and how many came since */
	size_t fetch_got;
	int64_t next_at;	/* where next_fetch starts the next fetch, or -1: none */
	/* what its headers said */
	int h_status;
	int64_t h_length, h_range_at, h_range_total;
	bool h_accept, h_encoded;
	struct dec *d;
	int network, ready, error;
	bool paused, ended, seeking, played, autoplayed, pending_playing, had_data;
	bool muted, muted_set;
	bool user_played;	/* the user played or paused it by its controls */
	double volume;
	int seek_serial;
	double current;		/* currentTime when not playing, and the last told */
	double last_timeupdate, last_progress;
	size_t last_held;	/* the bytes held when the last progress event was queued */
	double duration;
	int vw, vh;
	int shown;		/* the slot shown, or -1 */
	bool ticking;
	/* events to tell, in order (names) */
	const char *events[24];
	struct dom_node *event_at[24];
	int event_ms[24];	/* (for a MediaSource's own events, named "@...": its number) */
	int nevents;
	/* a MediaSource as the source (mse.c): when playing stopped for want of data, and whether stalled was told */
	struct msrc *ms;
	double stalled_at;
	bool stalled_told, mse_poll;
	/* the ranges of time played (played), the last one still growing while it plays */
	double played_r[16][2];
	int nplayed;
	bool played_open;
	/* the main thread's stages (WEBDOG_MEDIA_STATS): pictures painted, the picture due chosen; pictures shown,
	 * passed over unshown, and how long after its time each was shown (seconds) */
	struct stage st_paint, st_pick;
	unsigned st_shown, st_dropped, st_said;
	bool st_final;		/* the line at its end or stop was written, and nothing decoded since */
	double st_late, st_late_max, st_t, st_t0, st_load;
	/* the poster */
	struct hlcache_handle *poster;
	char *poster_src;
	struct media *next;
};

static struct media *all;
static dom_string *key;

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* --- what playing costs -------------------------------------------------------- */

/* WEBDOG_MEDIA_STATS=N in the environment: every N seconds while a video plays, and when it ends or is stopped, a
 * line "media-stats: ..." on the standard error says what each stage has cost since the source was loaded (see
 * stats_say). Read once, by the main thread, before any element's thread is made; unset or 0, nothing is timed: a
 * stage then costs one test of this number. */
static int stats_every = -1;
/* WEBDOG_MEDIA_THREADS=N: the video decoder's threads (video_threads), read with it; 0, by the picture's size. */
static int media_threads;
/* WEBDOG_MEDIA_SLOW=N, for the tests: each picture decoded costs N milliseconds more (a sleep of the element's
 * thread), as on a machine too slow for the clip; -N, the same with nothing skipped to keep up (keep_up), which
 * shows what skipping is for. Read with them; 0, one test of this number a picture. */
static int media_slow;
static bool media_keep = true;

static void stats_init(void)
{
	if (stats_every < 0) {
		const char *e = getenv("WEBDOG_MEDIA_STATS"), *t = getenv("WEBDOG_MEDIA_THREADS");
		const char *w = getenv("WEBDOG_MEDIA_SLOW");
		media_slow = w != NULL ? atoi(w) : 0;
		if (media_slow < 0) {
			media_slow = -media_slow;
			media_keep = false;
		}
		if (media_slow > 10000)
			media_slow = 0;
		stats_every = e != NULL ? atoi(e) : 0;
		if (stats_every < 0)
			stats_every = 0;
		media_threads = t != NULL ? atoi(t) : 0;
		if (media_threads < 0 || media_threads > 8)
			media_threads = 0;
	}
}

#define STAT_T0() (stats_every > 0 ? now() : 0.0)

static void stage_add(struct stage *s, double ms)
{
	s->n++;
	s->sum += ms;
	if (ms > s->max)
		s->max = ms;
}

#include "mse.c"

/* --- the bytes ------------------------------------------------------------- */

/* The run holding byte pos, or -1 (under the lock). */
static int run_at(struct dec *d, int64_t pos)
{
	int i;
	for (i = 0; i < d->nruns && d->runs[i].at <= pos; i++)
		if (pos < d->runs[i].at + (int64_t) d->runs[i].len)
			return i;
	return -1;
}

/* Bytes that came, for the source from byte at (under the lock): what is held already is passed over, a run is
 * grown or begun, and runs that come to meet are made one. False if they cannot be kept. */
static bool store(struct dec *d, int64_t at, const uint8_t *buf, size_t n)
{
	while (n > 0) {
		int i = 0;
		struct run *r;
		size_t take = n;
		int64_t limit;
		while (i < d->nruns && d->runs[i].at + (int64_t) d->runs[i].len < at)
			i++;
		if (i < d->nruns && d->runs[i].at <= at) {
			int64_t end = d->runs[i].at + (int64_t) d->runs[i].len;
			if (end > at) {
				size_t skip = (size_t) (end - at) < n ? (size_t) (end - at) : n;
				at += skip;
				buf += skip;
				n -= skip;
				continue;
			}
		} else {
			if (d->nruns == d->capruns) {
				int cap = d->capruns ? d->capruns * 2 : 4;
				struct run *nr = realloc(d->runs, cap * sizeof *nr);
				if (nr == NULL)
					return false;
				d->runs = nr;
				d->capruns = cap;
			}
			memmove(d->runs + i + 1, d->runs + i, (d->nruns - i) * sizeof *d->runs);
			d->nruns++;
			d->runs[i].at = at;
			d->runs[i].data = NULL;
			d->runs[i].len = d->runs[i].cap = 0;
		}
		r = &d->runs[i];
		/* (up to the next run) */
		if (i + 1 < d->nruns && d->runs[i + 1].at - at < (int64_t) take)
			take = (size_t) (d->runs[i + 1].at - at);
		if (d->held + take > MEDIA_MAX_BYTES)
			return false;
		if (r->len + take > r->cap) {
			size_t cap = r->cap ? r->cap : 65536;
			uint8_t *nd;
			while (cap < r->len + take)
				cap *= 2;
			/* (no more room than the bytes up to the next run, or the end, when that is known) */
			limit = i + 1 < d->nruns ? d->runs[i + 1].at : d->total;
			if (limit > 0 && limit - r->at >= (int64_t) (r->len + take) && limit - r->at < (int64_t) cap)
				cap = (size_t) (limit - r->at);
			nd = realloc(r->data, cap);
			if (nd == NULL)
				return false;
			r->data = nd;
			r->cap = cap;
		}
		memcpy(r->data + r->len, buf, take);
		r->len += take;
		d->held += take;
		at += take;
		buf += take;
		n -= take;
		if (i + 1 < d->nruns && r->at + (int64_t) r->len == d->runs[i + 1].at) {
			struct run *q = &d->runs[i + 1];
			if (r->len + q->len > r->cap) {
				uint8_t *nd = realloc(r->data, r->len + q->len);
				if (nd == NULL)
					return false;
				r->data = nd;
				r->cap = r->len + q->len;
			}
			memcpy(r->data + r->len, q->data, q->len);
			r->len += q->len;
			free(q->data);
			memmove(q, q + 1, (d->nruns - i - 2) * sizeof *q);
			d->nruns--;
		}
	}
	return true;
}

static int bytes_read(void *opaque, uint8_t *buf, int size)
{
	struct dec *d = opaque;
	struct run *r;
	int n, i;
	pthread_mutex_lock(&d->lock);
	for (;;) {
		if (d->quit) {
			d->want = -1;
			pthread_mutex_unlock(&d->lock);
			return AVERROR_EXIT;
		}
		if ((i = run_at(d, d->pos)) >= 0)
			break;
		/* (the end; or a seek was asked meanwhile: the demuxer sees an end, and the seek is made; or no fetch going
		 * on will bring the bytes, and none will be made for them) */
		if ((d->total >= 0 && d->pos >= d->total) || d->seek_serial != d->cur_serial ||
				(d->fpos < 0 && !d->ranges && !d->failed)) {
			d->want = -1;
			pthread_mutex_unlock(&d->lock);
			return AVERROR_EOF;
		}
		if (d->failed) {
			d->want = -1;
			pthread_mutex_unlock(&d->lock);
			return AVERROR_EXIT;
		}
		/* (the main thread looks at what is wanted, and may ask the server for it by a range) */
		d->want = d->pos;
		pthread_cond_wait(&d->cond, &d->lock);
	}
	d->want = -1;
	r = &d->runs[i];
	n = (int) ((int64_t) size < r->at + (int64_t) r->len - d->pos ? (int64_t) size : r->at + (int64_t) r->len - d->pos);
	memcpy(buf, r->data + (d->pos - r->at), n);
	d->pos += n;
	d->at = d->pos;
	pthread_mutex_unlock(&d->lock);
	return n;
}

static int64_t bytes_seek(void *opaque, int64_t offset, int whence)
{
	struct dec *d = opaque;
	int64_t size, to;
	pthread_mutex_lock(&d->lock);
	size = d->total;
	pthread_mutex_unlock(&d->lock);
	whence &= ~AVSEEK_FORCE;
	if (whence == AVSEEK_SIZE)
		return size;
	if (whence == SEEK_SET)
		to = offset;
	else if (whence == SEEK_CUR)
		to = d->pos + offset;
	else if (whence == SEEK_END && size >= 0)
		to = size + offset;
	else
		return -1;
	if (to < 0 || (size >= 0 && to > size))
		return -1;
	d->pos = to;
	return to;
}

static int interrupted(void *opaque)
{
	struct dec *d = opaque;
	bool q;
	pthread_mutex_lock(&d->lock);
	q = d->quit;
	pthread_mutex_unlock(&d->lock);
	return q;
}

/* --- packets ------------------------------------------------------------------ */

static bool pq_push(struct pktq *q, AVPacket *p)
{
	if (q->n == q->cap) {
		int cap = q->cap ? q->cap * 2 : 16;
		AVPacket **np = realloc(q->p, cap * sizeof *np);
		if (np == NULL)
			return false;
		q->p = np;
		q->cap = cap;
	}
	q->p[q->n++] = p;
	return true;
}

static AVPacket *pq_pop(struct pktq *q)
{
	AVPacket *p;
	if (q->n == 0)
		return NULL;
	p = q->p[0];
	memmove(q->p, q->p + 1, (q->n - 1) * sizeof *q->p);
	q->n--;
	return p;
}

static void pq_clear(struct pktq *q)
{
	while (q->n > 0) {
		AVPacket *p = pq_pop(q);
		cfg_copy_free(p->opaque);
		av_packet_free(&p);
	}
}

/* --- the thread ------------------------------------------------------------- */

static double ts_of(struct dec *d, int stream, int64_t ts)
{
	if (ts == AV_NOPTS_VALUE)
		return NAN;
	/* (a MediaSource's frames are timed in microseconds) */
	if (d->fmt == NULL)
		return ts / 1e6;
	return ts * av_q2d(d->fmt->streams[stream]->time_base);
}

/* How many threads a video's decoder is given, by the pixels it must decode in a second: one up to 1280 by 720 at
 * 30 a second, which one decodes in good time (and whose first picture then comes no later than it did); two from
 * there (1280 by 720 at 60, 1920 by 1080 at 30); four from twice that; but never more than the machine's
 * processors less one, which is left to the page. Each is a thread of the program (a worker, with its stack) and
 * holds a picture of its own while it decodes, and the first picture waits for them to start.
 * WEBDOG_MEDIA_THREADS=N in the environment gives N (1 to 8) whatever the size, for measuring. (AV1 keeps one:
 * dav1d's threads are its own, and are not tried.) */
static int video_threads(int w, int h, AVRational rate)
{
	double fps = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 30, pixels;
	long cpus = sysconf(_SC_NPROCESSORS_ONLN);
	int n;
	if (media_threads > 0)
		return media_threads;
	if (fps < 1 || fps > 120)
		fps = 30;
	pixels = (double) w * h * fps;
	n = pixels >= 100e6 ? 4 : pixels >= 48e6 ? 2 : 1;
	if (cpus > 0 && n > cpus - 1)
		n = cpus > 1 ? (int) cpus - 1 : 1;
	return n;
}

static AVCodecContext *open_codec(struct dec *d, int stream)
{
	AVStream *st = d->fmt->streams[stream];
	const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
	AVCodecContext *cc;
	if (codec == NULL)
		return NULL;
	cc = avcodec_alloc_context3(codec);
	if (cc == NULL)
		return NULL;
	if (avcodec_parameters_to_context(cc, st->codecpar) < 0) {
		avcodec_free_context(&cc);
		return NULL;
	}
	cc->pkt_timebase = st->time_base;
	cc->thread_count = 1;
	if (cc->codec_type == AVMEDIA_TYPE_VIDEO && codec->id != AV_CODEC_ID_AV1 &&
			(codec->capabilities & (AV_CODEC_CAP_FRAME_THREADS | AV_CODEC_CAP_SLICE_THREADS))) {
		cc->thread_count = video_threads(cc->width, cc->height, st->avg_frame_rate);
		cc->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
	}
	if (avcodec_open2(cc, codec, NULL) < 0) {
		avcodec_free_context(&cc);
		return NULL;
	}
	if (cc->codec_type == AVMEDIA_TYPE_VIDEO)
		d->st_threads = cc->thread_count;
	return cc;
}

/* The demuxer's index of the main stream, as points (byte, time) in byte order with the times never going back, kept
 * for `buffered` (at most MAP_POINTS of them, evenly chosen). With no index (or one of a single entry) it is
 * empty and a byte's time is taken in proportion. */
#define MAP_POINTS 1024

static void map_build(struct dec *d)
{
	int st = d->vs >= 0 ? d->vs : d->as, n, i, k = 0, step;
	AVStream *s;
	int64_t *pos;
	double *tm;
	d->bit_rate = d->fmt->bit_rate;
	if (st < 0)
		return;
	s = d->fmt->streams[st];
	n = avformat_index_get_entries_count(s);
	if (n < 2)
		return;
	step = (n + MAP_POINTS - 1) / MAP_POINTS;
	pos = malloc(sizeof *pos * (size_t) (n / step + 1));
	tm = malloc(sizeof *tm * (size_t) (n / step + 1));
	if (pos == NULL || tm == NULL) {
		free(pos);
		free(tm);
		return;
	}
	for (i = 0; i < n; i += step) {
		const AVIndexEntry *e = avformat_index_get_entry(s, i);
		double t;
		if (e == NULL || e->pos < 0 || e->timestamp == AV_NOPTS_VALUE)
			continue;
		t = ts_of(d, st, e->timestamp);
		if (isnan(t) || t < 0)
			t = 0;
		pos[k] = e->pos;
		tm[k] = t;
		k++;
	}
	/* (the index is in time order: byte order, and the times kept from going back) */
	for (i = 1; i < k; i++) {
		int64_t p = pos[i];
		double t = tm[i];
		int j = i - 1;
		while (j >= 0 && pos[j] > p) {
			pos[j + 1] = pos[j];
			tm[j + 1] = tm[j];
			j--;
		}
		pos[j + 1] = p;
		tm[j + 1] = t;
	}
	for (i = 1; i < k; i++)
		if (tm[i] < tm[i - 1])
			tm[i] = tm[i - 1];
	if (k < 2) {
		free(pos);
		free(tm);
		return;
	}
	pthread_mutex_lock(&d->lock);
	d->map_pos = pos;
	d->map_time = tm;
	d->nmap = k;
	pthread_mutex_unlock(&d->lock);
}

/* Opens the source: false if it cannot be played. */
static bool dec_open(struct dec *d)
{
	unsigned char *buf = av_malloc(32768);
	int vw = 0, vh = 0;
	double duration = NAN;
	bool sized;
	if (buf == NULL)
		return false;
	d->avio = avio_alloc_context(buf, 32768, 0, d, bytes_read, NULL, bytes_seek);
	if (d->avio == NULL) {
		av_free(buf);
		return false;
	}
	d->fmt = avformat_alloc_context();
	if (d->fmt == NULL)
		return false;
	d->fmt->pb = d->avio;
	d->fmt->interrupt_callback.callback = interrupted;
	d->fmt->interrupt_callback.opaque = d;
	d->fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
	sized = avio_size(d->avio) >= 0;
	if (avformat_open_input(&d->fmt, NULL, NULL, NULL) < 0) {
		d->fmt = NULL;
		return false;
	}
	if (avformat_find_stream_info(d->fmt, NULL) < 0)
		return false;
	d->vs = av_find_best_stream(d->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
	d->as = av_find_best_stream(d->fmt, AVMEDIA_TYPE_AUDIO, -1, d->vs, NULL, 0);
	if (d->vs >= 0 && (d->fmt->streams[d->vs]->disposition & AV_DISPOSITION_ATTACHED_PIC))
		d->vs = -1;
	if (d->vs >= 0 && (d->vc = open_codec(d, d->vs)) == NULL)
		d->vs = -1;
	if (d->vc != NULL)
		d->vx = ossys_vdec_lavc_open(d->vc);
	if (d->as >= 0 && (d->ac = open_codec(d, d->as)) == NULL)
		d->as = -1;
	if (d->vs < 0 && d->as < 0)
		return false;
	if (d->vs >= 0) {
		AVRational sar = av_guess_sample_aspect_ratio(d->fmt, d->fmt->streams[d->vs], NULL);
		AVRational fr = d->fmt->streams[d->vs]->avg_frame_rate;
		d->v_frame = fr.num > 0 && fr.den > 0 ? av_q2d(av_inv_q(fr)) : 0.04;
		vw = d->vc->width;
		vh = d->vc->height;
		if (sar.num > 0 && sar.den > 0 && sar.num != sar.den)
			vw = (int) (vw * av_q2d(sar) + 0.5);
	}
	if (d->ac != NULL) {
		int ch = d->ac->ch_layout.nb_channels > 1 ? 2 : 1;
		AVChannelLayout out;
		d->rate = d->ac->sample_rate < 8000 ? 8000 : d->ac->sample_rate > 48000 ? 48000 : d->ac->sample_rate;
		d->ch = ch;
		d->bps = d->rate * ch * 2;
		av_channel_layout_default(&out, ch);
		if (swr_alloc_set_opts2(&d->swr, &out, AV_SAMPLE_FMT_S16, d->rate,
				&d->ac->ch_layout, d->ac->sample_fmt, d->ac->sample_rate, 0, NULL) < 0 ||
				swr_init(d->swr) < 0) {
			avcodec_free_context(&d->ac);
			d->as = -1;
			if (d->vs < 0)
				return false;
		}
	}
	if (d->fmt->duration != AV_NOPTS_VALUE && d->fmt->duration > 0)
		duration = d->fmt->duration / (double) AV_TIME_BASE;
	/* (a length guessed from the bit rate, with the file's size unknown when it was opened (no Content-Length): no
	 * more than a guess, so the duration is unbounded, as a browser says of a stream, until the end is played) */
	if (d->fmt->duration_estimation_method == AVFMT_DURATION_FROM_BITRATE && !sized)
		duration = INFINITY;
	d->frame = av_frame_alloc();
	d->pkt = av_packet_alloc();
	if (d->frame == NULL || d->pkt == NULL)
		return false;
	map_build(d);
	pthread_mutex_lock(&d->lock);
	d->meta = true;
	d->has_video = d->vs >= 0;
	d->has_audio = d->as >= 0;
	d->vw = vw;
	d->vh = vh;
	d->duration = duration;
	pthread_mutex_unlock(&d->lock);
	return true;
}

/* The sound device, opened when the media first plays (none: the wall's clock, and no sound). */
static void dsp_open(struct dec *d)
{
	int v;
	d->dsp_tried = true;
	d->dsp = open("/dev/dsp", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (d->dsp < 0)
		return;
	v = AFMT_S16_LE;
	if (ioctl(d->dsp, SNDCTL_DSP_SETFMT, &v) < 0 || v != AFMT_S16_LE)
		goto fail;
	v = d->ch;
	if (ioctl(d->dsp, SNDCTL_DSP_CHANNELS, &v) < 0 || v != d->ch)
		goto fail;
	v = d->rate;
	if (ioctl(d->dsp, SNDCTL_DSP_SPEED, &v) < 0 || v != d->rate)
		goto fail;
	return;
fail:
	close(d->dsp);
	d->dsp = -1;
}

static int dsp_delay(struct dec *d)
{
	int delay = 0;
	if (d->dsp < 0 || ioctl(d->dsp, SNDCTL_DSP_GETODELAY, &delay) < 0)
		return 0;
	return delay;
}

/* What the device holds is let go of, and the sound it held will be written again. */
static void dsp_rewind(struct dec *d)
{
	size_t back;
	if (d->dsp < 0)
		return;
	back = (size_t) dsp_delay(d);
	back -= back % (size_t) (d->ch * 2);
	ioctl(d->dsp, SNDCTL_DSP_RESET, NULL);
	if (back > d->pcm_cur)
		back = d->pcm_cur;
	d->pcm_cur -= back;
}

static bool pcm_room(struct dec *d, size_t more)
{
	if (d->pcm_len + more <= d->pcm_cap)
		return true;
	/* (what was written over a second ago goes) */
	if (d->bps > 0 && d->pcm_cur > (size_t) d->bps) {
		size_t drop = d->pcm_cur - (size_t) d->bps;
		drop -= drop % (size_t) (d->ch * 2);
		memmove(d->pcm, d->pcm + drop, d->pcm_len - drop);
		d->pcm_len -= drop;
		d->pcm_cur -= drop;
		d->pcm_pts0 += drop / (double) d->bps;
		if (d->pcm_len + more <= d->pcm_cap)
			return true;
	}
	{
		size_t cap = (d->pcm_len + more) * 2;
		uint8_t *np = realloc(d->pcm, cap);
		if (np == NULL)
			return false;
		d->pcm = np;
		d->pcm_cap = cap;
	}
	return true;
}

static double pcm_ahead(struct dec *d)
{
	return d->bps > 0 ? (d->pcm_len - d->pcm_cur) / (double) d->bps : 0;
}

static int free_slot(struct dec *d)
{
	int i, f = -1;
	pthread_mutex_lock(&d->lock);
	for (i = 0; i < NSLOT && f < 0; i++)
		if (d->slots[i].state == SLOT_FREE)
			f = i;
	pthread_mutex_unlock(&d->lock);
	return f;
}

/* A plane of a picture at another size: each pixel the one of the source that its middle falls in, as the painter
 * samples a picture it scales (so the picture drawn is as it was when the painter scaled it). xs: room for dw
 * numbers. */
static void pick_plane(uint8_t *dst, int dw, int dh, const uint8_t *src, int stride, int sw, int sh, int *xs)
{
	int x, y;
	for (x = 0; x < dw; x++)
		xs[x] = (int) (((int64_t) (2 * x + 1) * sw) / (2 * dw));
	for (y = 0; y < dh; y++) {
		const uint8_t *row = src + (size_t) (((int64_t) (2 * y + 1) * sh) / (2 * dh)) * stride;
		for (x = 0; x < dw; x++)
			dst[x] = row[xs[x]];
		dst += dw;
	}
}

/* A picture decoded: into a free slot, as the painter's pixels, at the size it is drawn at (its own until the box
 * has been drawn once, and for a picture that is not 4:2:0 of 8 bits; never more than MEDIA_MAX_W by MEDIA_MAX_H:
 * the painter scales what is left). */
static void put_picture(struct dec *d, AVFrame *f, double pts)
{
	int i = free_slot(d), dw = f->width, dh = f->height, bw, bh;
	/* (the usual kind of picture, which pick_planes can make smaller or larger) */
	bool planar = f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P;
	struct slot *s;
	uint8_t *dst[4];
	const uint8_t *src[4] = { f->data[0], f->data[1], f->data[2], f->data[3] };
	int stride[4], sstride[4] = { f->linesize[0], f->linesize[1], f->linesize[2], f->linesize[3] };
	int sw = f->width, sh = f->height;
	double t0;
	if (i < 0 || f->width <= 0 || f->height <= 0)
		return;
	ossys_vdec_lavc_pixels(f->data[0]);	/* (one taken to be on the way to a place sought, and wanted after all) */
	if (d->vw > 0 && d->vh > 0 && d->vw != f->width)
		dw = d->vw;		/* (non-square pixels) */
	pthread_mutex_lock(&d->lock);
	bw = d->box_w;
	bh = d->box_h;
	pthread_mutex_unlock(&d->lock);
	if (bw > 0 && bh > 0 && planar) {
		dw = bw;
		dh = bh;
	}
	if (dw > MEDIA_MAX_W) { dh = (int) ((double) dh * MEDIA_MAX_W / dw); dw = MEDIA_MAX_W; }
	if (dh > MEDIA_MAX_H) { dw = (int) ((double) dw * MEDIA_MAX_H / dh); dh = MEDIA_MAX_H; }
	if (dw < 1) dw = 1;
	if (dh < 1) dh = 1;
	s = &d->slots[i];
	if (s->buf == NULL || s->w != dw || s->h != dh) {
		if (s->surf != NULL)
			plutovg_surface_destroy(s->surf);
		free(s->buf);
		s->surf = NULL;
		s->buf = malloc((size_t) dw * dh * 4);
		if (s->buf == NULL)
			return;
		s->surf = plutovg_surface_create_for_data(s->buf, dw, dh, dw * 4);
		s->w = dw;
		s->h = dh;
		if (s->surf == NULL)
			return;
	}
	t0 = STAT_T0();
	if (planar && (dw != sw || dh != sh)) {
		/* To another size: its planes are sampled at that size first, so that the conversion, the costly part,
		 * is of no more pixels than are drawn. */
		int cw = (dw + 1) / 2, ch = (dh + 1) / 2;
		if (d->pick == NULL || d->pick_w != dw || d->pick_h != dh) {
			free(d->pick);
			free(d->pick_x);
			d->pick = malloc((size_t) dw * dh + 2 * (size_t) cw * ch);
			d->pick_x = malloc(sizeof *d->pick_x * (size_t) dw);
			d->pick_w = dw;
			d->pick_h = dh;
			if (d->pick == NULL || d->pick_x == NULL) {
				free(d->pick);
				free(d->pick_x);
				d->pick = NULL;
				d->pick_x = NULL;
				return;
			}
		}
		pick_plane(d->pick, dw, dh, src[0], sstride[0], sw, sh, d->pick_x);
		pick_plane(d->pick + (size_t) dw * dh, cw, ch, src[1], sstride[1], (sw + 1) / 2, (sh + 1) / 2, d->pick_x);
		pick_plane(d->pick + (size_t) dw * dh + (size_t) cw * ch, cw, ch, src[2], sstride[2], (sw + 1) / 2, (sh + 1) / 2,
				d->pick_x);
		src[0] = d->pick;
		src[1] = d->pick + (size_t) dw * dh;
		src[2] = src[1] + (size_t) cw * ch;
		sstride[0] = dw;
		sstride[1] = sstride[2] = cw;
		sw = dw;
		sh = dh;
	}
	d->sws = sws_getCachedContext(d->sws, sw, sh, f->format,
			dw, dh, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);
	if (d->sws == NULL)
		return;
	dst[0] = s->buf; dst[1] = dst[2] = dst[3] = NULL;
	stride[0] = dw * 4; stride[1] = stride[2] = stride[3] = 0;
	sws_scale(d->sws, src, sstride, 0, sh, dst, stride);
	pthread_mutex_lock(&d->lock);
	if (stats_every > 0) {
		stage_add(&d->st_convert, (now() - t0) * 1e3);
		d->st_w = dw;
		d->st_h = dh;
	}
	if (d->cur_serial == d->seek_serial) {
		s->pts = pts;
		s->state = SLOT_QUEUED;
		if (!d->ready) d->ready = true;
	}
	pthread_mutex_unlock(&d->lock);
}

/* --- keeping up with the clock ---
 *
 * The clock is the sound's (ADR 0120) and never waits for the picture: when pictures are decoded slower than
 * they are due, pictures are left out, never sound. Two measures. A picture that comes out of the decoder more than
 * LATE_FRAMES pictures' time after it was due is not converted or shown (decode_video), but for one every
 * SHOW_EVERY seconds, so that something moves: that spares the conversion and the painting. And when the packet going into the decoder is more than BEHIND
 * seconds after its time, the decoder is told to do less, a step at a time while it does not gain: no loop filter
 * for pictures nothing is predicted from, then those pictures not decoded at all, then only key pictures (the
 * packets between are not given to it, so this holds for a decoder that skips nothing itself, as dav1d). A step is
 * taken back once the decoder has been in time (under a picture's time late) for a while, so the steps do not
 * flap: IN_TIME seconds from key pictures alone (and then at a key picture, since the others need what came before
 * them), and from the milder steps a time that doubles, up to HOLD_MOST seconds, each time pictures had to be left
 * out again, since a machine too slow for a clip stays so. A seek starts afresh. */
#define LATE_FRAMES 2
#define SHOW_EVERY 0.1
#define BEHIND 0.5
#define NO_GAIN 0.5
#define IN_TIME 1.0
#define HOLD_MOST 16.0
enum { SKIP_NONE, SKIP_FILTER, SKIP_NONREF, SKIP_NONKEY };

/* How long after media time t the clock is (negative: before it) and the time now; 0 while the clock is not
 * running (paused, seeking, not yet playing): nothing is skipped then. */
static double lateness(struct dec *d, double t, double *n)
{
	double late = 0;
	pthread_mutex_lock(&d->lock);
	*n = now();
	if (d->playing && d->clock_running && d->cur_serial == d->seek_serial)
		late = d->clock_pts + *n - d->clock_t - t;
	pthread_mutex_unlock(&d->lock);
	return late;
}

/* A video packet about to go to the decoder: false if it is to be skipped. */
static bool keep_up(struct dec *d, AVPacket *p)
{
	double t = ts_of(d, d->vs, p->dts != AV_NOPTS_VALUE ? p->dts : p->pts), n, lag;
	int want = d->skip_want;
	d->st_packets++;
	if (!media_keep)
		return true;
	if (isnan(t))
		return d->skip < SKIP_NONKEY || (p->flags & AV_PKT_FLAG_KEY);
	lag = lateness(d, t, &n);
	if (lag >= d->v_frame)
		d->ok_since = 0;
	else if (d->ok_since == 0)
		d->ok_since = n;
	if (lag > BEHIND && want < SKIP_NONKEY && (want == SKIP_NONE || (n - d->skip_t >= NO_GAIN && lag >= d->skip_lag))) {
		if (++want == SKIP_NONREF)
			d->hold = d->hold < IN_TIME ? IN_TIME : d->hold * 2 > HOLD_MOST ? HOLD_MOST : d->hold * 2;
		d->skip_t = n;
		d->skip_lag = lag;
	} else if (lag > BEHIND && n - d->skip_t >= NO_GAIN) {
		d->skip_t = n;
		d->skip_lag = lag;
	} else if (want > SKIP_NONE && d->ok_since > 0 && n - d->ok_since >= (want == SKIP_NONKEY ? IN_TIME : d->hold)) {
		want--;
		d->ok_since = n;
	}
	d->skip_want = want;
	if (want != d->skip && (d->skip < SKIP_NONKEY || (p->flags & AV_PKT_FLAG_KEY))) {
		d->skip = want;
		d->vc->skip_loop_filter = want >= SKIP_FILTER ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
		d->vc->skip_frame = want >= SKIP_NONREF ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
		if (want > d->st_skip)
			d->st_skip = want;
	}
	if (d->skip > SKIP_NONE && p->pts != AV_NOPTS_VALUE) {
		/* (the end is the packets' while pictures are left out: the last may be one of them) */
		double end = ts_of(d, d->vs, p->pts) + (p->duration > 0 ? ts_of(d, d->vs, p->duration) : d->v_frame);
		if (end > d->v_end)
			d->v_end = end;
	}
	return d->skip < SKIP_NONKEY || (p->flags & AV_PKT_FLAG_KEY);
}

/* One step of a decoder: a frame out, else a packet in. True if a frame came. */
static bool decode_one(struct dec *d, AVCodecContext *cc, struct pktq *q, bool *sent_null, bool *done)
{
	for (;;) {
		OssysVdec *vx = cc == d->vc ? d->vx : NULL;
		/* (a browser that is late with a picture does not keep the sound waiting: false, and asked again) */
		ossys_vdec_lavc_patience(vx, 40);
		int r = vx ? ossys_vdec_lavc_receive(vx, cc, d->frame) : avcodec_receive_frame(cc, d->frame);
		if (r == 0)
			return true;
		if (r == AVERROR_EOF) {
			*done = true;
			return false;
		}
		if (r != AVERROR(EAGAIN))
			return false;
		if (q->n > 0) {
			AVPacket *p = pq_pop(q);
			if (p->opaque != NULL) {
				/* (a MediaSource's frame of another codec than the one before it: another decoder) */
				cc = mse_swap(d, cc == d->vc, p->opaque);
				cfg_copy_free(p->opaque);
				p->opaque = NULL;
				if (cc == NULL) {
					av_packet_free(&p);
					*done = true;
					return false;
				}
			}
			/* (after a swap the decoder, and whether the browser's is in its place, are other ones) */
			vx = cc == d->vc ? d->vx : NULL;
			if (cc != d->vc || keep_up(d, p)) {
				if (vx) {
					/* (on the way to the place sought, as decode_video will find: left in the browser) */
					double at = ts_of(d, d->vs, p->pts);
					double dur = p->duration > 0 ? ts_of(d, d->vs, p->duration) : d->v_frame;
					ossys_vdec_lavc_passing(vx, at + dur <= d->skip_until);
					ossys_vdec_lavc_send(vx, cc, p);
				} else {
					avcodec_send_packet(cc, p);
				}
			}
			av_packet_free(&p);
		} else if (d->eof && !*sent_null) {
			if (vx) ossys_vdec_lavc_send(vx, cc, NULL);
			else avcodec_send_packet(cc, NULL);
			*sent_null = true;
		} else {
			return false;
		}
	}
}

static bool decode_video(struct dec *d)
{
	AVFrame *f = d->frame;
	double pts, dur, t0 = STAT_T0(), n;
	bool got = decode_one(d, d->vc, &d->vq, &d->v_null, &d->v_done);
	if (media_slow > 0 && got)
		usleep((useconds_t) media_slow * 1000);
	if (stats_every > 0) {
		/* (a picture's cost is all the decoder took since the one before: packets sent that gave none count
		 * towards the next; with decoder threads it is the time this thread waited, not all their work) */
		d->st_pending += (now() - t0) * 1e3;
		if (got) {
			pthread_mutex_lock(&d->lock);
			stage_add(&d->st_decode, d->st_pending);
			pthread_mutex_unlock(&d->lock);
			d->st_pending = 0;
		}
	}
	if (!got)
		return false;
	pts = ts_of(d, d->vs, f->best_effort_timestamp);
	if (isnan(pts))
		pts = d->v_end;
	dur = f->duration > 0 ? ts_of(d, d->vs, f->duration) : 0;
	if (!(dur > 0) && d->fmt == NULL) {
		dur = d->v_frame;
	} else if (!(dur > 0)) {
		AVRational fr = d->fmt->streams[d->vs]->avg_frame_rate;
		dur = fr.num > 0 && fr.den > 0 ? av_q2d(av_inv_q(fr)) : 0.04;
	}
	if (d->ms != NULL && (f->width != d->dec_w || f->height != d->dec_h)) {
		/* (a MediaSource's pictures may change size, at a new initialisation segment: the element is told) */
		AVRational sar = f->sample_aspect_ratio;
		d->dec_w = f->width;
		d->dec_h = f->height;
		pthread_mutex_lock(&d->lock);
		d->vw = sar.num > 0 && sar.den > 0 && sar.num != sar.den ? (int) (f->width * av_q2d(sar) + 0.5) : f->width;
		d->vh = f->height;
		pthread_mutex_unlock(&d->lock);
	}
	if (pts + dur > d->v_end)
		d->v_end = pts + dur;
	/* (after a seek, pictures before the place asked for are passed over) */
	if (pts + dur <= d->skip_until) {
		av_frame_unref(f);
		return true;
	}
	/* (a picture already too late is not converted or shown: keeping up, above; not while the decoder leaves
	 * pictures out itself, when those it does decode are few enough) */
	if (lateness(d, pts, &n) > LATE_FRAMES * dur && n - d->put_t < SHOW_EVERY && d->skip < SKIP_NONREF && media_keep) {
		d->st_late_drop++;
		av_frame_unref(f);
		return true;
	}
	d->put_t = n;
	put_picture(d, f, pts);
	av_frame_unref(f);
	return true;
}

static bool decode_audio(struct dec *d)
{
	AVFrame *f = d->frame;
	double pts;
	int max, got;
	if (!decode_one(d, d->ac, &d->aq, &d->a_null, &d->a_done))
		return false;
	pts = ts_of(d, d->as, f->best_effort_timestamp);
	if (d->ms != NULL && !mse_sound(d, f, pts)) {
		av_frame_unref(f);
		return true;
	}
	max = swr_get_out_samples(d->swr, f->nb_samples);
	if (max <= 0 || !pcm_room(d, (size_t) max * d->ch * 2)) {
		av_frame_unref(f);
		return true;
	}
	{
		uint8_t *out = d->pcm + d->pcm_len;
		got = swr_convert(d->swr, &out, max, (const uint8_t **) f->extended_data, f->nb_samples);
	}
	if (got > 0) {
		size_t bytes = (size_t) got * d->ch * 2;
		if (!d->pcm_started) {
			d->pcm_pts0 = isnan(pts) ? d->skip_until : pts;
			d->pcm_started = true;
		}
		/* (after a seek, the sound before the place asked for is passed over) */
		{
			double at = d->pcm_pts0 + d->pcm_len / (double) d->bps;
			if (at < d->skip_until && d->pcm_len == d->pcm_cur) {
				size_t cut = (size_t) ((d->skip_until - at) * d->rate) * d->ch * 2;
				if (cut >= bytes) {
					d->pcm_pts0 += bytes / (double) d->bps;
					bytes = 0;
				} else {
					memmove(d->pcm + d->pcm_len, d->pcm + d->pcm_len + cut, bytes - cut);
					d->pcm_pts0 += cut / (double) d->bps;
					bytes -= cut;
				}
			}
		}
		d->pcm_len += bytes;
		if (bytes > 0) {
			pthread_mutex_lock(&d->lock);
			if (!d->ready && d->vs < 0) d->ready = true;
			pthread_mutex_unlock(&d->lock);
		}
	}
	av_frame_unref(f);
	return true;
}

/* Writes what the device has room for; true if it took anything. */
static bool write_sound(struct dec *d, double volume, bool muted)
{
	audio_buf_info info;
	size_t n, frame = (size_t) d->ch * 2;
	int16_t tmp[4096];
	bool any = false;
	if (d->dsp < 0 || d->pcm_cur >= d->pcm_len)
		return false;
	if (ioctl(d->dsp, SNDCTL_DSP_GETOSPACE, &info) < 0 || info.bytes <= 0)
		return false;
	n = (size_t) info.bytes;
	if (n > d->pcm_len - d->pcm_cur)
		n = d->pcm_len - d->pcm_cur;
	n -= n % frame;
	while (n > 0) {
		size_t k = n > sizeof tmp ? sizeof tmp : n;
		const int16_t *src = (const int16_t *) (const void *) (d->pcm + d->pcm_cur);
		ssize_t w;
		size_t i;
		float g = muted ? 0 : (float) volume;
		k -= k % frame;
		for (i = 0; i < k / 2; i++)
			tmp[i] = g >= 1 ? src[i] : (int16_t) (src[i] * g);
		w = write(d->dsp, tmp, k);
		if (w <= 0)
			break;
		w -= w % (ssize_t) frame;
		d->pcm_cur += (size_t) w;
		n -= (size_t) w;
		any = true;
		if ((size_t) w < k)
			break;
	}
	return any;
}

static void do_seek(struct dec *d, double to, int serial)
{
	int64_t ts = (int64_t) (to * AV_TIME_BASE);
	int i;
	pq_clear(&d->vq);
	pq_clear(&d->aq);
	if (d->vc) avcodec_flush_buffers(d->vc);
	ossys_vdec_lavc_flush(d->vx);
	if (d->ac) avcodec_flush_buffers(d->ac);
	if (d->swr) swr_init(d->swr);
	if (d->dsp >= 0) ioctl(d->dsp, SNDCTL_DSP_RESET, NULL);
	d->pcm_len = d->pcm_cur = 0;
	d->pcm_started = false;
	d->eof = d->v_null = d->a_null = d->v_done = d->a_done = false;
	d->skip_until = to;
	d->v_end = d->a_end = to;
	if (d->vc != NULL && d->skip_want + d->skip > 0) {
		/* (decoding starts again at a key picture: everything is decoded, until it is behind again) */
		d->skip = d->skip_want = SKIP_NONE;
		d->vc->skip_frame = d->vc->skip_loop_filter = AVDISCARD_DEFAULT;
	}
	d->ok_since = d->hold = 0;
	pthread_mutex_lock(&d->lock);
	for (i = 0; i < NSLOT; i++)
		if (d->slots[i].state == SLOT_QUEUED)
			d->slots[i].state = SLOT_FREE;
	d->cur_serial = serial;
	d->drained = false;
	d->ready = false;
	pthread_mutex_unlock(&d->lock);
	if (d->ms != NULL) {
		/* (a MediaSource: the tracks are read from there once it is buffered, mse_seek) */
		d->mse_wait = true;
		d->mse_to = to;
		return;
	}
	if (d->fmt->pb) avio_flush(d->fmt->pb);
	avformat_seek_file(d->fmt, -1, INT64_MIN, ts, ts, 0);
}

/* Whether a queue wants packets from the demuxer. With no sound device the sound's are let go of as they come: the
 * pictures' queue then says, and sound alone is read by the clock, not as fast as the file arrives. */
static bool wants_packets(struct dec *d)
{
	bool wants = d->vs >= 0 && d->vq.n < 8;
	if (wants || d->as < 0)
		return wants;
	if (!d->dsp_tried || d->dsp >= 0)
		return d->aq.n < 24;
	if (d->vs < 0) {
		pthread_mutex_lock(&d->lock);
		wants = !(d->a_end > d->clock_pts + (d->clock_running ? now() - d->clock_t : 0) + 1);
		pthread_mutex_unlock(&d->lock);
	}
	return wants;
}

static void *dec_thread(void *p)
{
	struct dec *d = p;
	if (!(d->ms != NULL ? mse_open(d) : dec_open(d))) {
		pthread_mutex_lock(&d->lock);
		if (!d->quit)
			d->error = d->failed ? ERR_NETWORK : ERR_SRC_NOT_SUPPORTED;
		pthread_mutex_unlock(&d->lock);
		return NULL;
	}
	d->dsp = -1;
	for (;;) {
		bool playing, muted, did = false;
		double volume;
		int serial, reads;
		double seek_to;
		pthread_mutex_lock(&d->lock);
		if (d->quit) {
			pthread_mutex_unlock(&d->lock);
			break;
		}
		playing = d->playing;
		muted = d->muted;
		volume = d->volume;
		serial = d->seek_serial;
		seek_to = d->seek_to;
		pthread_mutex_unlock(&d->lock);

		if (serial != d->cur_serial)
			do_seek(d, seek_to, serial);
		if (playing && !d->dsp_tried && d->as >= 0)
			dsp_open(d);
		if (!playing && d->was_playing)
			dsp_rewind(d);
		d->was_playing = playing;

		/* packets, while a queue wants them: one a turn, and more while the sound is short of them (a turn that
		 * decodes a slow picture is long, and the sound must not wait for the pictures' packets between its own) */
		if (d->ms != NULL && mse_read(d))
			did = true;
		for (reads = 0; reads < 64 && d->ms == NULL && !d->eof && wants_packets(d) &&
				(reads == 0 || (d->aq.n < 24 && d->dsp >= 0 && pcm_ahead(d) < 0.5)); reads++) {
			double t0 = STAT_T0();
			int r = av_read_frame(d->fmt, d->pkt);
			if (stats_every > 0 && r >= 0 && d->pkt->stream_index == d->vs) {
				pthread_mutex_lock(&d->lock);
				stage_add(&d->st_demux, (now() - t0) * 1e3);
				pthread_mutex_unlock(&d->lock);
			}
			if (r == AVERROR_EXIT)
				goto out;
			if (r < 0) {
				pthread_mutex_lock(&d->lock);
				/* (an end because a seek was asked while bytes were awaited: no end, the seek comes next) */
				if (d->seek_serial == d->cur_serial)
					d->eof = true;
				pthread_mutex_unlock(&d->lock);
			} else {
				AVPacket *q = NULL;
				if (d->pkt->stream_index == d->as || d->pkt->stream_index == d->vs) {
					double end = ts_of(d, d->pkt->stream_index, d->pkt->pts);
					if (!isnan(end) && d->pkt->duration > 0)
						end += ts_of(d, d->pkt->stream_index, d->pkt->duration);
					if (d->pkt->stream_index == d->as && !isnan(end) && end > d->a_end)
						d->a_end = end;
					/* (with no sound device, sound is not decoded) */
					if (d->pkt->stream_index == d->vs || d->dsp >= 0 || !d->dsp_tried)
						q = av_packet_clone(d->pkt);
				}
				if (q != NULL && !pq_push(q->stream_index == d->vs ? &d->vq : &d->aq, q))
					av_packet_free(&q);
				av_packet_unref(d->pkt);
			}
			did = true;
		}
		if (d->vs >= 0 && !d->v_done && free_slot(d) >= 0 && decode_video(d))
			did = true;
		/* (sound, up to half a second ahead: all of it at once, however long the pictures take) */
		for (reads = 0; reads < 64 && d->as >= 0 && !d->a_done && (d->dsp >= 0 || !d->dsp_tried) &&
				pcm_ahead(d) < 0.5 && decode_audio(d); reads++)
			did = true;
		if (d->as >= 0 && d->dsp_tried && d->dsp < 0) {
			/* (no device: sound packets are let go of) */
			pq_clear(&d->aq);
			d->a_done = d->eof;
			if (d->vs < 0 && d->a_end > d->skip_until) {
				pthread_mutex_lock(&d->lock);
				d->ready = true;
				pthread_mutex_unlock(&d->lock);
			}
		}
		if (stats_every > 0 && playing && d->dsp >= 0 && d->wrote && d->pcm_cur < d->pcm_len && dsp_delay(d) <= 0)
			d->st_gaps++;
		if (playing && write_sound(d, volume, muted)) {
			did = true;
			d->wrote = true;
		}
		{
			bool drained = d->eof && d->vq.n == 0 && d->aq.n == 0 &&
				(d->vs < 0 || d->v_done) && (d->as < 0 || d->a_done || (d->dsp_tried && d->dsp < 0)) &&
				(d->dsp < 0 || d->pcm_cur >= d->pcm_len);
			double written = d->pcm_started && d->bps > 0 ?
				d->pcm_pts0 + d->pcm_cur / (double) d->bps : d->skip_until;
			double end = d->v_end;
			if (d->as >= 0)
				end = fmax(end, d->dsp >= 0 ? written : d->a_end);
			pthread_mutex_lock(&d->lock);
			if (playing && d->dsp >= 0 && d->wrote && d->cur_serial == d->seek_serial) {
				/* (once the last of the sound has been heard the clock runs on by the wall's: pictures that go on
				 * longer than the sound are shown, and the end comes) */
				int delay = dsp_delay(d);
				if (delay > 0 || !d->a_done || d->pcm_cur < d->pcm_len) {
					d->clock_pts = written - delay / (double) d->bps;
					d->clock_t = now();
				}
			}
			/* (a seek is done once a picture of it, or its sound, is there, or at the end) */
			if (d->done_serial != d->cur_serial && (d->ready || drained || d->eof))
				d->done_serial = d->cur_serial;
			d->drained = drained;
			d->end_time = end;
			pthread_mutex_unlock(&d->lock);
		}
		if (!did) {
			struct timespec ts;
			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += 8 * 1000000;
			if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
			pthread_mutex_lock(&d->lock);
			if (!d->quit && d->seek_serial == d->cur_serial)
				pthread_cond_timedwait(&d->cond, &d->lock, &ts);
			pthread_mutex_unlock(&d->lock);
		}
	}
out:
	return NULL;
}

static struct dec *dec_create(void)
{
	struct dec *d = calloc(1, sizeof *d);
	stats_init();
	/* FFmpeg says nothing on the standard error: its warnings (a damaged packet, a slow colour conversion) are not
	 * the user's business, and a program's output opens a console for it. (With them on, WebDog at times never quit
	 * in the page tests, every thread's output stopping in the middle of one of them: ADR 0121.) */
	av_log_set_level(AV_LOG_QUIET);
	if (d == NULL)
		return NULL;
	pthread_mutex_init(&d->lock, NULL);
	pthread_cond_init(&d->cond, NULL);
	d->total = -1;
	d->fpos = -1;
	d->want = -1;
	d->volume = 1;
	d->duration = NAN;
	d->vs = d->as = -1;
	d->dsp = -1;
	return d;
}

static bool dec_start(struct dec *d)
{
	pthread_attr_t a;
	pthread_attr_init(&a);
	pthread_attr_setstacksize(&a, 1024 * 1024);
	d->started = pthread_create(&d->thread, &a, dec_thread, d) == 0;
	pthread_attr_destroy(&a);
	return d->started;
}

static void dec_destroy(struct dec *d)
{
	int i;
	if (d == NULL)
		return;
	pthread_mutex_lock(&d->lock);
	d->quit = true;
	pthread_cond_broadcast(&d->cond);
	pthread_mutex_unlock(&d->lock);
	if (d->started)
		pthread_join(d->thread, NULL);
	if (d->dsp >= 0) {
		ioctl(d->dsp, SNDCTL_DSP_RESET, NULL);
		close(d->dsp);
	}
	free(d->map_pos);
	free(d->map_time);
	pq_clear(&d->vq);
	pq_clear(&d->aq);
	free(d->vq.p);
	free(d->aq.p);
	ossys_vdec_lavc_close(&d->vx);
	avcodec_free_context(&d->vc);
	avcodec_free_context(&d->ac);
	if (d->fmt != NULL)
		avformat_close_input(&d->fmt);
	if (d->avio != NULL) {
		av_freep(&d->avio->buffer);
		avio_context_free(&d->avio);
	}
	sws_freeContext(d->sws);
	free(d->pick);
	free(d->pick_x);
	swr_free(&d->swr);
	av_frame_free(&d->frame);
	av_packet_free(&d->pkt);
	for (i = 0; i < NSLOT; i++) {
		if (d->slots[i].surf != NULL)
			plutovg_surface_destroy(d->slots[i].surf);
		free(d->slots[i].buf);
	}
	free(d->pcm);
	for (i = 0; i < d->nruns; i++)
		free(d->runs[i].data);
	free(d->runs);
	pthread_mutex_destroy(&d->lock);
	pthread_cond_destroy(&d->cond);
	free(d);
}

/* --- the record --------------------------------------------------------------- */

static dom_string *str(const char *s)
{
	dom_string *ds = NULL;
	dom_string_create((const uint8_t *) s, strlen(s), &ds);
	return ds;
}

static bool has_attr(struct dom_node *n, const char *name)
{
	dom_string *s = str(name);
	bool has = false;
	if (s != NULL) {
		dom_element_has_attribute(n, s, &has);
		dom_string_unref(s);
	}
	return has;
}

/* An attribute's value (malloc'd), or NULL. */
static char *attr(struct dom_node *n, const char *name)
{
	dom_string *s = str(name), *v = NULL;
	char *out = NULL;
	if (s == NULL)
		return NULL;
	if (dom_element_get_attribute(n, s, &v) == DOM_NO_ERR && v != NULL) {
		out = strndup(dom_string_data(v), dom_string_byte_length(v));
		dom_string_unref(v);
	}
	dom_string_unref(s);
	return out;
}

static void tick(void *p);
static void stop(struct media *m);

/* The line WEBDOG_MEDIA_STATS asks for, of a video that has decoded pictures since the last: the picture's size and
 * the size it is converted to, the decoder's threads, the seconds since the first picture was shown, pictures
 * decoded, shown and dropped (decoded but not shown: passed over for a later one that was also due, or too late
 * when it came out of the decoder), pictures shown a second,
 * the milliseconds from the source's load to its first picture shown,
 * how long after its time a picture was shown (mean/longest, ms), and for each stage how often it ran and its
 * mean/longest milliseconds: demux (a video packet read), decode (a picture out of the decoder), convert (to the
 * painter's pixels), paint (the painter drawing it in the page) and pick (choosing the picture due); then the
 * pictures skipped (packets not decoded, to keep up with the clock: keep_up), what is skipped now and the most
 * that was (0 nothing, 1 the loop filter of pictures nothing is predicted from, 2 those pictures, 3 all but key
 * pictures), and gaps, the times the sound device was found empty with sound still to play. All since the source
 * was loaded. And browser, the pictures the browser's own decoder gave (0 where WebDog's own decodes: ADR
 * 0158), and copied, how many of those (of every element's) were copied into WebDog. */
static void stats_say(struct media *m, const char *when)
{
	struct dec *d = m->d;
	struct stage dm, dc, cv;
	int threads, w, h, skip, most;
	unsigned packets, late, gaps;
	long browser;
	double t = now(), span;
	if (stats_every <= 0 || d == NULL || !m->video)
		return;
	pthread_mutex_lock(&d->lock);
	dm = d->st_demux; dc = d->st_decode; cv = d->st_convert;
	threads = d->st_threads; w = d->st_w; h = d->st_h;
	packets = d->st_packets; late = d->st_late_drop; gaps = d->st_gaps; skip = d->skip; most = d->st_skip;
	browser = ossys_vdec_lavc_frames(d->vx);
	pthread_mutex_unlock(&d->lock);
	m->st_t = t;
	/* (a line while it plays only if pictures were decoded since the last; the line at its end or stop always,
	 * once: the last pictures may all have been skipped) */
	if (dc.n == m->st_said && (m->st_final || dc.n == 0 || strcmp(when, "playing") == 0))
		return;
	m->st_said = dc.n;
	m->st_final = strcmp(when, "playing") != 0;
	span = m->st_t0 > 0 ? t - m->st_t0 : 0;
#define MEAN(s) ((s).n > 0 ? (s).sum / (s).n : 0.0)
	fprintf(stderr, "media-stats: %s video=%dx%d as=%dx%d threads=%d played=%.2f decoded=%u shown=%u dropped=%u "
		"fps=%.1f first=%.0f late=%.1f/%.1f demux=%u/%.2f/%.1f decode=%u/%.2f/%.1f convert=%u/%.2f/%.1f "
		"paint=%u/%.2f/%.1f pick=%u/%.3f/%.2f skipped=%u skip=%d/%d gaps=%u browser=%ld copied=%ld\n",
		when, m->vw, m->vh, w, h, threads, span, dc.n, m->st_shown, m->st_dropped + late,
		span > 0 ? m->st_shown / span : 0.0, m->st_t0 > 0 ? (m->st_t0 - m->st_load) * 1e3 : 0.0,
		m->st_shown > 0 ? m->st_late * 1e3 / m->st_shown : 0.0, m->st_late_max * 1e3,
		dm.n, MEAN(dm), dm.max, dc.n, MEAN(dc), dc.max, cv.n, MEAN(cv), cv.max,
		m->st_paint.n, MEAN(m->st_paint), m->st_paint.max, m->st_pick.n, MEAN(m->st_pick), m->st_pick.max,
		packets > dc.n ? packets - dc.n : 0, skip, most, gaps, browser, ossys_vdec_lavc_copied());
#undef MEAN
}

static void schedule_tick(struct media *m)
{
	if (!m->ticking && m->html != NULL) {
		m->ticking = true;
		guit->misc->schedule(TICK_MS, tick, m);
	}
}

static void queue_event_at(struct media *m, const char *name, struct dom_node *at)
{
	if (m->nevents == (int) (sizeof m->events / sizeof m->events[0]))
		return;
	m->events[m->nevents] = name;
	m->event_at[m->nevents] = at != NULL ? dom_node_ref(at) : NULL;
	m->nevents++;
	if (m->html != NULL) {
		guit->misc->schedule(-1, tick, m);
		m->ticking = true;
		guit->misc->schedule(0, tick, m);
	}
}

static void queue_event(struct media *m, const char *name)
{
	queue_event_at(m, name, NULL);
}

/* An event of a MediaSource's own (mse.c: "@sourceopen", "@sourceclose"), told in its turn among the element's. */
static void queue_source_event(struct media *m, int ms, const char *name)
{
	if (m->nevents < (int) (sizeof m->events / sizeof m->events[0]))
		m->event_ms[m->nevents] = ms;
	queue_event_at(m, name, NULL);
}

static void destroy(struct media *m)
{
	struct media **q;
	int i;
	stop(m);
	guit->misc->schedule(-1, tick, m);
	for (i = 0; i < m->nevents; i++)
		if (m->event_at[i] != NULL)
			dom_node_unref(m->event_at[i]);
	if (m->poster != NULL)
		hlcache_handle_release(m->poster);
	free(m->poster_src);
	for (q = &all; *q != NULL; q = &(*q)->next)
		if (*q == m) {
			*q = m->next;
			break;
		}
	free(m);
}

static void user_data(dom_node_operation operation, dom_string *k, void *data,
		struct dom_node *src, struct dom_node *dst)
{
	struct media *m = data;
	(void) src;
	(void) dst;
	if (operation != DOM_NODE_DELETED || m == NULL || key == NULL ||
			!dom_string_isequal(k, key))
		return;
	destroy(m);
}

static bool have_key(void)
{
	if (key == NULL)
		key = str("ossys_media");
	return key != NULL;
}

static struct media *of_node(struct dom_node *node)
{
	struct media *m = NULL;
	if (node == NULL || !have_key() ||
			dom_node_get_user_data(node, key, (void **) &m) != DOM_NO_ERR)
		return NULL;
	return m;
}

/* The page the element is in. */
static struct html_content *page_of(struct dom_node *node)
{
	struct html_content *html = NULL;
	dom_document *doc = NULL;
	if (dom_node_get_owner_document(node, &doc) != DOM_NO_ERR || doc == NULL)
		return NULL;
	if (dom_node_get_user_data(doc, corestring_dom___ns_key_html_content_data,
			(void **) &html) != DOM_NO_ERR)
		html = NULL;
	dom_node_unref(doc);
	return html;
}

static struct media *make(struct dom_node *node, struct html_content *c)
{
	struct media *m = of_node(node);
	void *old = NULL;
	dom_string *name = NULL;
	if (m != NULL || !have_key())
		return m;
	if (c == NULL)
		c = page_of(node);
	if (c == NULL)
		return NULL;
	m = calloc(1, sizeof *m);
	if (m == NULL)
		return NULL;
	m->node = node;
	m->html = c;
	m->paused = true;
	m->volume = 1;
	m->duration = NAN;
	m->shown = -1;
	m->source_index = -1;
	m->next_at = -1;
	if (dom_node_get_node_name(node, &name) == DOM_NO_ERR && name != NULL) {
		m->video = strcasecmp(dom_string_data(name), "video") == 0;
		dom_string_unref(name);
	}
	m->muted = has_attr(node, "muted");
	if (dom_node_set_user_data(node, key, m, user_data, &old) != DOM_NO_ERR) {
		free(m);
		return NULL;
	}
	m->next = all;
	all = m;
	return m;
}

/* --- what can be played ------------------------------------------------------- */

static bool codec_known(const char *c, size_t n)
{
	static const char *const known[] = { "avc1", "avc3", "mp4v", "mp4a", "vp8", "vp9", "vp08", "vp09", "av01", "vorbis",
		"opus", "flac", "mp3", "theora", "1", "Opus", "fLaC", ".mp3", "mp4a.40", "mp4a.69", "mp4a.6B" };
	size_t i, base = 0;
	while (base < n && c[base] != '.')
		base++;
	for (i = 0; i < sizeof known / sizeof known[0]; i++) {
		size_t l = strlen(known[i]);
		if ((l == n || l == base) && strncasecmp(c, known[i], l) == 0)
			return true;
	}
	return false;
}

/* canPlayType's answer: "probably", "maybe" or "". */
static const char *can_play(const char *type)
{
	static const char *const types[] = { "video/mp4", "audio/mp4", "audio/x-m4a", "audio/m4a", "video/x-m4v",
		"video/quicktime", "video/webm", "audio/webm", "video/ogg", "audio/ogg", "application/ogg",
		"audio/mpeg", "audio/mp3", "audio/x-mp3", "audio/wav", "audio/wave", "audio/x-wav", "audio/vnd.wave",
		"audio/flac", "audio/x-flac", "audio/aac", "audio/x-aac", "video/x-matroska", "audio/x-matroska", "audio/opus" };
	const char *semi = strchr(type, ';'), *codecs;
	size_t tl = semi ? (size_t) (semi - type) : strlen(type), i;
	bool known = false, av1_box;
	while (tl > 0 && type[tl - 1] == ' ')
		tl--;
	for (i = 0; i < sizeof types / sizeof types[0] && !known; i++)
		known = strlen(types[i]) == tl && strncasecmp(type, types[i], tl) == 0;
	if (!known)
		return "";
	/* (AV1 is played from MP4 and WebM (Matroska) alone) */
	av1_box = (tl == 9 && strncasecmp(type, "video/mp4", 9) == 0) || (tl == 10 && strncasecmp(type, "video/webm", 10) == 0) ||
		(tl == 16 && strncasecmp(type, "video/x-matroska", 16) == 0);
	codecs = semi ? strcasestr(semi, "codecs=") : NULL;
	if (codecs == NULL)
		return "maybe";
	codecs += 7;
	if (*codecs == '"' || *codecs == '\'')
		codecs++;
	for (;;) {
		size_t n = 0;
		while (*codecs == ' ')
			codecs++;
		while (codecs[n] && codecs[n] != ',' && codecs[n] != '"' && codecs[n] != '\'' && codecs[n] != ';')
			n++;
		while (n > 0 && codecs[n - 1] == ' ')
			n--;
		if (n > 0 && (!codec_known(codecs, n) || (!av1_box && n >= 4 && strncasecmp(codecs, "av01", 4) == 0)))
			return "";
		codecs += n;
		while (*codecs == ' ')
			codecs++;
		if (*codecs != ',')
			break;
		codecs++;
	}
	return "probably";
}

/* The candidate sources in order: the src attribute, else the source children (of a type that can be played or of
 * none) from index `from`: the absolute address of the first, its index and its element. */
static char *choose(struct media *m, int from, int *index, struct dom_node **source)
{
	struct html_content *c = m->html;
	char *raw = attr(m->node, "src");
	nsurl *u = NULL;
	char *out = NULL;
	int i = 0;
	*source = NULL;
	*index = -1;
	if (c == NULL || c->base_url == NULL) {
		free(raw);
		return NULL;
	}
	if (raw != NULL) {
		if (from <= 0 && raw[0] != 0 && nsurl_join(c->base_url, raw, &u) == NSERROR_OK) {
			out = strdup(nsurl_access(u));
			nsurl_unref(u);
			*index = 0;
		}
		free(raw);
		return out;
	}
	{
		dom_node *child = NULL, *next = NULL;
		dom_node_get_first_child(m->node, &child);
		while (child != NULL && out == NULL) {
			dom_node_type t;
			if (dom_node_get_node_type(child, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE) {
				dom_string *name = NULL;
				bool is_source = false;
				if (dom_node_get_node_name(child, &name) == DOM_NO_ERR && name != NULL) {
					is_source = strcasecmp(dom_string_data(name), "source") == 0;
					dom_string_unref(name);
				}
				if (is_source) {
					if (i >= from) {
						char *s = attr(child, "src"), *type = attr(child, "type");
						if (s != NULL && s[0] != 0 && (type == NULL || can_play(type)[0] != 0) &&
								nsurl_join(c->base_url, s, &u) == NSERROR_OK) {
							out = strdup(nsurl_access(u));
							nsurl_unref(u);
							*index = i;
							*source = child;
						}
						free(s);
						free(type);
					}
					i++;
				}
			}
			dom_node_get_next_sibling(child, &next);
			dom_node_unref(child);
			child = next;
		}
		if (child != NULL)
			dom_node_unref(child);
	}
	return out;
}

/* --- fetching -------------------------------------------------------------------- */

/* The media's fetches are its own, made with fetch_start as an image's request would be (its Sec-Fetch headers,
 * cookies, the origin and the relay as for any fetch); a range request only adds "Range: bytes=N-" to them, and
 * only once the server said it takes them (ADR 0121). */

static nserror fetch_begin(struct media *m, int64_t at);

static void fail(struct media *m)
{
	struct dec *d = m->d;
	pthread_mutex_lock(&d->lock);
	d->failed = true;
	d->fpos = -1;
	pthread_cond_broadcast(&d->cond);
	pthread_mutex_unlock(&d->lock);
}

/* (Scheduled, never from inside a fetch's own callback:) the fetch going on is stopped, and the next one begun. */
static void next_fetch(void *p)
{
	struct media *m = p;
	int64_t at = m->next_at;
	if (m->d == NULL)
		return;
	m->next_at = -1;
	if (m->fetch != NULL) {
		fetch_abort(m->fetch);
		m->fetch = NULL;
	}
	if (at < 0) {
		pthread_mutex_lock(&m->d->lock);
		m->d->fpos = -1;
		pthread_cond_broadcast(&m->d->cond);
		pthread_mutex_unlock(&m->d->lock);
		return;
	}
	if (fetch_begin(m, at) != NSERROR_OK)
		fail(m);
}

static void fetch_next(struct media *m, int64_t at)
{
	m->fetch_dropped = true;
	m->next_at = at;
	guit->misc->schedule(0, next_fetch, m);
}

/* A header's value (after the name and spaces), or NULL if the line is not that header. */
static const char *header(const char *b, size_t l, const char *name)
{
	size_t n = strlen(name);
	if (l <= n || strncasecmp(b, name, n) != 0)
		return NULL;
	b += n;
	while (*b == ' ' || *b == '\t')
		b++;
	return b;
}

/* The fetch's first byte came: what its answer said is looked at. False if what it brings is not wanted. */
static bool settle(struct media *m)
{
	struct dec *d = m->d;
	m->fetch_settled = true;
	if (m->fetch_ranged) {
		if (m->h_status == 206 && m->h_range_at == m->fetch_at && !m->h_encoded) {
			pthread_mutex_lock(&d->lock);
			if (m->h_range_total > 0)
				d->total = m->h_range_total;
			pthread_mutex_unlock(&d->lock);
			m->range_answered = true;
			m->range_tries = 0;
			return true;
		}
		/* (the range was not heeded, and the whole comes: kept from its start, and no range is asked for again;
		 * else (416, a range not the one asked for, another answer): fetched again whole, as from a server that
		 * takes no ranges, what is held passed over) */
		pthread_mutex_lock(&d->lock);
		d->ranges = false;
		if (m->h_status == 200)
			d->fpos = 0;
		pthread_mutex_unlock(&d->lock);
		m->fetch_ranged = false;
		m->ranges_refused = true;
		if (m->h_status == 200) {
			m->fetch_at = 0;
			return true;
		}
		fetch_next(m, 0);
		return false;
	}
	if (m->h_status >= 200 && m->h_status < 300) {
		/* (a length given for bytes that came encoded is not the length of what they decode to) */
		pthread_mutex_lock(&d->lock);
		d->total = m->h_length > 0 && !m->h_encoded ? m->h_length : -1;
		d->ranges = m->h_status == 200 && m->h_accept && d->total > 0 && !m->h_encoded && !m->ranges_refused;
		pthread_mutex_unlock(&d->lock);
		m->answered = true;
	}
	return true;
}

static void fetch_cb(const fetch_msg *msg, void *pw)
{
	struct media *m = pw;
	struct dec *d = m->d;
	if (d == NULL)
		return;
	if (m->fetch_dropped) {
		/* (it is being stopped) */
		if (msg->type == FETCH_FINISHED || msg->type == FETCH_REDIRECT || msg->type == FETCH_ERROR ||
				msg->type == FETCH_TIMEDOUT || msg->type == FETCH_AUTH || msg->type == FETCH_CERT_ERR ||
				msg->type == FETCH_SSL_ERR)
			m->fetch = NULL;
		return;
	}
	switch (msg->type) {
	case FETCH_HEADER: {
		const char *b = (const char *) msg->data.header_or_data.buf, *v;
		size_t l = msg->data.header_or_data.len;
		if (l > 9 && strncmp(b, "HTTP/", 5) == 0) {
			/* (a status line: a new answer) */
			const char *sp = memchr(b, ' ', l);
			m->h_status = sp != NULL ? atoi(sp + 1) : 0;
			m->h_length = m->h_range_at = m->h_range_total = -1;
			m->h_accept = m->h_encoded = false;
		} else if ((v = header(b, l, "Content-Length:")) != NULL) {
			m->h_length = strtoll(v, NULL, 10);
		} else if ((v = header(b, l, "Content-Range:")) != NULL) {
			/* (bytes first-last/total) */
			const char *slash;
			if (strncasecmp(v, "bytes ", 6) == 0 && (m->h_range_at = strtoll(v + 6, NULL, 10)) >= 0 &&
					(slash = memchr(v, '/', l - (size_t) (v - b))) != NULL && slash[1] != '*')
				m->h_range_total = strtoll(slash + 1, NULL, 10);
		} else if ((v = header(b, l, "Accept-Ranges:")) != NULL) {
			m->h_accept = strncasecmp(v, "bytes", 5) == 0;
		} else if ((v = header(b, l, "Content-Encoding:")) != NULL) {
			m->h_encoded = strncasecmp(v, "identity", 8) != 0 && *v != '\r' && *v != '\n' && *v != 0;
		}
		break;
	}
	case FETCH_DATA: {
		size_t l = msg->data.header_or_data.len;
		bool ok, into_held = false;
		int64_t run_end = -1;
		if (!m->fetch_settled && !settle(m))
			break;
		if (m->fetch_t0 == 0)
			m->fetch_t0 = now();
		m->fetch_got += l;
		pthread_mutex_lock(&d->lock);
		ok = store(d, d->fpos, msg->data.header_or_data.buf, l);
		if (ok) {
			int i;
			d->fpos += (int64_t) l;
			/* (come to bytes held already, more than a little of them, from a server that takes ranges: the
			 * fetch goes on from their end, or stops if that is the end) */
			if (d->ranges && (i = run_at(d, d->fpos)) >= 0 &&
					d->runs[i].at + (int64_t) d->runs[i].len - d->fpos > 65536) {
				into_held = true;
				run_end = d->runs[i].at + (int64_t) d->runs[i].len;
				if (d->total >= 0 && run_end >= d->total)
					run_end = -1;
			}
		} else {
			d->failed = true;
		}
		pthread_cond_broadcast(&d->cond);
		pthread_mutex_unlock(&d->lock);
		if (!ok)
			fetch_next(m, -1);
		else if (into_held)
			fetch_next(m, run_end);
		break;
	}
	case FETCH_FINISHED: {
		long status = fetch_http_code(m->fetch);
		bool from_start;
		m->fetch = NULL;
		/* (nothing came: an answer with no body; or a range refused, and the whole asked for again) */
		if (!m->fetch_settled && !settle(m))
			break;
		from_start = !m->fetch_ranged;
		pthread_mutex_lock(&d->lock);
		if (status >= 400) {
			d->failed = true;
		} else if (from_start && d->fpos >= 0) {
			/* (the whole came: its length is where it ended) */
			d->total = d->fpos;
		}
		d->fpos = -1;
		pthread_cond_broadcast(&d->cond);
		pthread_mutex_unlock(&d->lock);
		break;
	}
	case FETCH_REDIRECT: {
		nsurl *to = NULL;
		m->fetch = NULL;
		if (++m->redirects > 10 || nsurl_join(m->url, msg->data.redirect, &to) != NSERROR_OK) {
			fail(m);
			break;
		}
		nsurl_unref(m->url);
		m->url = to;
		/* (the same bytes asked of the new address) */
		m->next_at = m->fetch_at;
		guit->misc->schedule(0, next_fetch, m);
		break;
	}
	case FETCH_ERROR:
	case FETCH_TIMEDOUT:
	case FETCH_AUTH:
	case FETCH_CERT_ERR:
	case FETCH_SSL_ERR:
		m->fetch = NULL;
		if (m->fetch_ranged && m->range_answered && m->range_tries < MEDIA_RANGE_TRIES) {
			/* (a server that has answered ranges: the rest of this one is asked for again) */
			pthread_mutex_lock(&d->lock);
			m->next_at = d->fpos;
			pthread_mutex_unlock(&d->lock);
			m->fetch_dropped = true;
			guit->misc->schedule(500 << m->range_tries++, next_fetch, m);
			break;
		}
		if (m->fetch_ranged && m->answered) {
			/* (a range that failed: the whole fetched again, as from a server that takes none) */
			pthread_mutex_lock(&d->lock);
			d->ranges = false;
			pthread_mutex_unlock(&d->lock);
			m->ranges_refused = true;
			m->fetch_dropped = true;
			m->next_at = 0;
			guit->misc->schedule(0, next_fetch, m);
			break;
		}
		fail(m);
		break;
	default:
		break;
	}
}

/* A fetch of the source from byte at (0: the whole, as any fetch; above 0: a range). */
static nserror fetch_begin(struct media *m, int64_t at)
{
	nsurl *ref = m->html != NULL ? content_get_url(&m->html->base) : NULL;
	const char *h[8];
	char *meta[4];
	char range[48];
	int nmeta, k = 0, i;
	nserror e;
	nmeta = llcache_fetch_metadata(m->url, ref, 0, m->video ? "video" : "audio", "no-cors", false, meta);
	for (i = 0; i < nmeta && k < 6; i++)
		h[k++] = meta[i];
	if (at > 0) {
		snprintf(range, sizeof range, "Range: bytes=%lld-", (long long) at);
		h[k++] = range;
	}
	h[k] = NULL;
	m->fetch_at = at;
	m->fetch_ranged = at > 0;
	m->fetch_settled = false;
	m->fetch_dropped = false;
	m->fetch_t0 = 0;
	m->fetch_got = 0;
	m->h_status = 0;
	m->h_length = m->h_range_at = m->h_range_total = -1;
	m->h_accept = m->h_encoded = false;
	pthread_mutex_lock(&m->d->lock);
	m->d->fpos = at;
	pthread_cond_broadcast(&m->d->cond);
	pthread_mutex_unlock(&m->d->lock);
	e = fetch_start(m->url, ref, fetch_cb, m, false, NULL, NULL, true, false, h, &m->fetch);
	for (i = 0; i < nmeta; i++)
		free(meta[i]);
	if (e != NSERROR_OK) {
		m->fetch = NULL;
		pthread_mutex_lock(&m->d->lock);
		m->d->fpos = -1;
		pthread_mutex_unlock(&m->d->lock);
	}
	if (at > 0 && m->network == NET_IDLE) {
		/* (fetching again) */
		m->network = NET_LOADING;
		m->last_progress = now();
	}
	return e;
}

/* (The main thread, while the media is busy:) bytes the thread waits for, from a server that takes ranges, that the
 * fetch going on will not bring soon (behind it, or further ahead than it brings in MEDIA_NEAR_SECONDS), are asked for
 * by a range: the fetch going on is stopped, as a browser's is. */
static void want_bytes(struct media *m)
{
	struct dec *d = m->d;
	int64_t want, fpos;
	bool ranges, far = false;
	pthread_mutex_lock(&d->lock);
	want = d->want;
	fpos = d->fpos;
	ranges = d->ranges && !d->failed;
	if (want >= 0 && run_at(d, want) >= 0)
		want = -1;
	pthread_mutex_unlock(&d->lock);
	if (want < 0 || !ranges || m->next_at >= 0 || (m->fetch_dropped && m->fetch != NULL))
		return;
	if (fpos < 0 || m->fetch == NULL || want < m->fetch_at || want < fpos) {
		far = true;
	} else {
		double t = now() - m->fetch_t0;
		if (m->fetch_t0 > 0 && t >= 0.25 && m->fetch_got > 0)
			far = (double) (want - fpos) > m->fetch_got / t * MEDIA_NEAR_SECONDS;
		else
			far = want - fpos > MEDIA_NEAR_BYTES;
	}
	if (far) {
		m->next_at = want;
		m->fetch_dropped = true;
		guit->misc->schedule(-1, next_fetch, m);
		next_fetch(m);
	}
}

static double byte_time(struct dec *d, int64_t pos);

/* (The main thread, while the media is busy:) a file from a server that takes ranges is read only so far ahead of the
 * place it is played at: a long film left after a minute has not been fetched to its end. */
static void read_ahead(struct media *m)
{
	struct dec *d = m->d;
	int64_t end = -1, ahead = 0;
	double t = NAN;
	bool fetching, whole = false, elsewhere = false;
	int i;
	if (m->ms != NULL || m->next_at >= 0 || (m->fetch != NULL && (!m->fetch_settled || m->fetch_dropped)))
		return;
	pthread_mutex_lock(&d->lock);
	fetching = m->fetch != NULL;
	/* (the bytes held on from the one the thread reads next; none, and want_bytes sees to it) */
	if (d->ranges && !d->failed && d->want < 0 && (i = run_at(d, d->at > 0 ? d->at - 1 : 0)) >= 0) {
		end = d->runs[i].at + (int64_t) d->runs[i].len;
		ahead = end - d->at;
		whole = end >= d->total;
		if (d->meta)
			t = byte_time(d, end) - byte_time(d, d->at);
		elsewhere = fetching && d->fpos != end;
	}
	pthread_mutex_unlock(&d->lock);
	if (elsewhere) {
		/* (it fills a part not played now: the thread may go between two, but not for ever) */
		if (m->fetch_got >= MEDIA_AHEAD_BYTES)
			fetch_next(m, -1);
	} else if (end < 0 || whole) {
		return;
	} else if (fetching) {
		if (ahead >= MEDIA_AHEAD_BYTES || (ahead >= MEDIA_AHEAD_LEAST && t >= MEDIA_AHEAD_SECONDS))
			fetch_next(m, -1);
	} else if (ahead < MEDIA_AHEAD_BYTES / 2 && (ahead < MEDIA_AHEAD_LEAST / 2 || t < MEDIA_AHEAD_SECONDS / 2)) {
		fetch_next(m, end);
	}
}

/* --- what has arrived, in time ------------------------------------------------------ */

/* The time of byte pos (under the lock): between the points of the demuxer's index, with the start (byte 0, time 0)
 * and, once the length and the duration are known, the end (the length, the duration) as points too; with no index
 * that is in proportion to the bytes. Before the length is known, the bit rate says; NAN if nothing does. */
static double byte_time(struct dec *d, int64_t pos)
{
	bool ends = d->total > 0 && isfinite(d->duration) && d->duration > 0;
	int n = d->nmap + 2, lo = 0, hi, i;
	int64_t p0, p1;
	double t0, t1;
	if (!ends) {
		/* (the index is known for what it covers; past it, or with none, the bit rate) */
		if (d->nmap > 0 && pos >= d->map_pos[0] && pos <= d->map_pos[d->nmap - 1]) {
			for (i = 1; i < d->nmap && d->map_pos[i] < pos; i++)
				;
			p0 = d->map_pos[i - 1]; t0 = d->map_time[i - 1];
			p1 = d->map_pos[i]; t1 = d->map_time[i];
			return p1 > p0 ? t0 + (t1 - t0) * (double) (pos - p0) / (double) (p1 - p0) : t1;
		}
		return d->bit_rate > 0 ? (double) pos * 8 / (double) d->bit_rate : NAN;
	}
	if (pos <= 0)
		return 0;
	if (pos >= d->total)
		return d->duration;
	/* (the points: 0, the index's, the end; the last one whose byte is not above pos) */
#define PT_POS(k) ((k) == 0 ? 0 : (k) == n - 1 ? d->total : d->map_pos[(k) - 1])
#define PT_TIME(k) ((k) == 0 ? 0.0 : (k) == n - 1 ? d->duration : d->map_time[(k) - 1])
	hi = n - 1;
	while (hi - lo > 1) {
		int mid = (lo + hi) / 2;
		if (PT_POS(mid) <= pos)
			lo = mid;
		else
			hi = mid;
	}
	p0 = PT_POS(lo); t0 = PT_TIME(lo);
	p1 = PT_POS(hi); t1 = PT_TIME(hi);
	if (t1 > d->duration) t1 = d->duration;
	if (t0 > t1) t0 = t1;
	return p1 > p0 ? t0 + (t1 - t0) * (double) (pos - p0) / (double) (p1 - p0) : t1;
#undef PT_POS
#undef PT_TIME
}

/* The ranges of time that have arrived (buffered), or that can be sought to (seekable), as pairs of seconds in out
 * (room for max pairs): in order, clipped to the duration, pieces that touch made one. Returns how many. */
static int time_ranges(struct media *m, double *out, int max, bool seekable)
{
	struct dec *d = m->d;
	int i, k = 0;
	if (d == NULL || max < 1)
		return 0;
	if (m->ms != NULL)
		return mse_time_ranges(m->ms, out, max, seekable);
	pthread_mutex_lock(&d->lock);
	if (seekable && isfinite(d->duration) && d->duration > 0 &&
			(d->ranges || (d->nruns == 1 && d->runs[0].at == 0 && d->total > 0 && (int64_t) d->runs[0].len >= d->total))) {
		out[0] = 0;
		out[1] = d->duration;
		k = 1;
	} else {
		for (i = 0; i < d->nruns; i++) {
			double a = byte_time(d, d->runs[i].at), b = byte_time(d, d->runs[i].at + (int64_t) d->runs[i].len);
			if (isnan(a) || isnan(b))
				continue;
			if (isfinite(d->duration) && b > d->duration)
				b = d->duration;
			if (a >= b)
				continue;
			if (k > 0 && a <= out[2 * k - 1] + 1e-6) {
				if (b > out[2 * k - 1])
					out[2 * k - 1] = b;
			} else if (k < max) {
				out[2 * k] = a;
				out[2 * k + 1] = b;
				k++;
			}
		}
	}
	pthread_mutex_unlock(&d->lock);
	return k;
}

/* --- loading and stopping ---------------------------------------------------- */

static void stop(struct media *m)
{
	guit->misc->schedule(-1, next_fetch, m);
	m->next_at = -1;
	if (m->fetch != NULL) {
		fetch_abort(m->fetch);
		m->fetch = NULL;
	}
	if (stats_every > 0) {
		/* (what the source cost, said once more; the next is counted from nothing) */
		stats_say(m, "stopped");
		memset(&m->st_paint, 0, sizeof m->st_paint);
		memset(&m->st_pick, 0, sizeof m->st_pick);
		m->st_shown = m->st_dropped = m->st_said = 0;
		m->st_final = false;
		m->st_late = m->st_late_max = m->st_t = m->st_t0 = 0;
	}
	dec_destroy(m->d);
	m->d = NULL;
	m->shown = -1;
	if (m->ms != NULL) {
		/* (a MediaSource is let go of: closed, as its script is told) */
		int id = m->ms->id;
		mse_detach(m->ms);
		m->ms = NULL;
		m->stalled_at = 0;
		queue_source_event(m, id, "@sourceclose");
	}
	if (m->url != NULL) {
		nsurl_unref(m->url);
		m->url = NULL;
	}
}

static void poster_load(struct media *m);

/* Starts on a source (from the candidates' `from`): false if there was none. */
static bool load_from(struct media *m, int from)
{
	struct dom_node *source = NULL;
	int index = -1;
	char *src = choose(m, from, &index, &source);
	stop(m);
	free(m->src);
	m->src = src;
	m->source = source;
	m->source_index = index;
	m->redirects = 0;
	if (src == NULL) {
		m->network = NET_NO_SOURCE;
		return false;
	}
	m->network = NET_LOADING;
	m->d = dec_create();
	m->st_load = STAT_T0();
	m->nplayed = 0;
	m->played_open = false;
	if (m->d != NULL && sources != NULL && (m->ms = mse_lookup(src, m->html)) != NULL) {
		/* (a MediaSource's address: nothing is fetched, the page's script appends the media; mse.c) */
		struct msrc *ms = m->ms;
		ms->m = m;
		ms->state = MS_OPEN;
		ms->duration = NAN;
		ms->appended = 0;
		m->d->ms = ms;
		m->d->volume = m->volume;
		m->d->muted = m->muted;
		m->last_held = 0;
		m->stalled_at = 0;
		m->stalled_told = m->mse_poll = false;
		dec_start(m->d);
		queue_event(m, "loadstart");
		queue_source_event(m, ms->id, "@sourceopen");
		schedule_tick(m);
		return true;
	}
	if (m->d == NULL || nsurl_create(src, &m->url) != NSERROR_OK) {
		m->network = NET_NO_SOURCE;
		return false;
	}
	m->d->volume = m->volume;
	m->d->muted = m->muted;
	m->answered = m->ranges_refused = m->range_answered = false;
	m->range_tries = 0;
	m->last_held = 0;
	m->next_at = -1;
	if (fetch_begin(m, 0) != NSERROR_OK)
		m->d->failed = true;
	dec_start(m->d);
	queue_event(m, "loadstart");
	schedule_tick(m);
	return true;
}

/* The media element load algorithm (load(), a new source): what was going on is abandoned, and the source chosen. */
static void load(struct media *m)
{
	if (m->network == NET_LOADING || m->network == NET_IDLE) {
		if (m->network == NET_LOADING)
			queue_event(m, "abort");
		queue_event(m, "emptied");
	}
	stop(m);
	if (m->ready != HAVE_NOTHING || !m->paused) {
		if (!m->paused) {
			m->paused = true;
			queue_event(m, "pause");
		}
	}
	m->ready = HAVE_NOTHING;
	m->ended = false;
	m->seeking = false;
	m->error = 0;
	m->current = 0;
	m->duration = NAN;
	m->vw = m->vh = 0;
	m->played = false;
	m->autoplayed = false;
	m->network = NET_EMPTY;
	poster_load(m);
	if (!load_from(m, 0))
		m->network = NET_NO_SOURCE;
}

static double clock_of(struct media *m)
{
	struct dec *d = m->d;
	double t;
	if (d == NULL)
		return m->current;
	pthread_mutex_lock(&d->lock);
	t = d->clock_pts + (d->clock_running ? now() - d->clock_t : 0);
	pthread_mutex_unlock(&d->lock);
	return t;
}

static double current_time(struct media *m)
{
	if (m->paused || m->seeking || m->d == NULL || m->ready < HAVE_FUTURE_DATA || m->ended)
		return m->current;
	return clock_of(m);
}

static void set_running(struct media *m, bool run)
{
	struct dec *d = m->d;
	if (d == NULL)
		return;
	pthread_mutex_lock(&d->lock);
	if (run != d->clock_running || run != d->playing) {
		d->clock_pts = m->current;
		d->clock_t = now();
		d->clock_running = run;
		d->playing = run;
		d->wrote = false;
	}
	pthread_cond_broadcast(&d->cond);
	pthread_mutex_unlock(&d->lock);
}

static void seek(struct media *m, double t)
{
	if (isnan(t))
		return;
	if (t < 0)
		t = 0;
	if (!isnan(m->duration) && t > m->duration)
		t = m->duration;
	m->current = t;
	m->ended = false;
	if (m->ready == HAVE_NOTHING || m->d == NULL)
		return;	/* (the default playback start position: applied once the metadata is here) */
	m->seeking = true;
	m->seek_serial++;
	pthread_mutex_lock(&m->d->lock);
	m->d->seek_serial = m->seek_serial;
	m->d->seek_to = t;
	m->d->clock_pts = t;
	m->d->clock_t = now();
	m->d->clock_running = false;
	m->d->ready = false;
	pthread_cond_broadcast(&m->d->cond);
	pthread_mutex_unlock(&m->d->lock);
	if (m->ready > HAVE_METADATA)
		m->ready = HAVE_METADATA;
	queue_event(m, "seeking");
	queue_event(m, "timeupdate");
	schedule_tick(m);
}

/* --- autoplay ------------------------------------------------------------------- */

/* Whether the media may play now with no act of the user's asking for it (the option autoplay, in WebDog's Choices):
 * "muted" (the default, as browsers have it) lets it play muted, and with sound once the user has acted on its page (a
 * click or a key in it, or in a page of its origin above it, or on its own controls); "always" lets it play with sound
 * from the start; "never" lets nothing play before the user has acted on the page, muted or not. */
static bool may_play(struct media *m)
{
	const char *choice = nsoption_charp(autoplay);
	bool acted = m->user_played || (m->html != NULL && ossys_native_user_acted(m->html));
	if (choice != NULL && strcasecmp(choice, "always") == 0)
		return true;
	if (choice != NULL && strcasecmp(choice, "never") == 0)
		return acted;
	return m->muted || acted;
}

/* play(): false if there is no source at all. */
static bool play(struct media *m)
{
	if (m->network == NET_EMPTY || (m->network == NET_IDLE && m->d == NULL))
		load(m);
	if (m->network == NET_NO_SOURCE && m->src == NULL)
		return false;
	if (m->ended || (!isnan(m->duration) && m->current >= m->duration && m->duration > 0))
		seek(m, 0);
	if (m->paused) {
		m->paused = false;
		m->played = true;
		queue_event(m, "play");
		if (m->ready >= HAVE_FUTURE_DATA && !m->seeking) {
			queue_event(m, "playing");
			set_running(m, true);
		} else {
			m->pending_playing = true;
			queue_event(m, "waiting");
		}
	}
	m->autoplayed = true;
	schedule_tick(m);
	return true;
}

static void pause_(struct media *m)
{
	if (m->network == NET_EMPTY)
		load(m);
	if (!m->paused) {
		m->current = current_time(m);
		m->paused = true;
		m->pending_playing = false;
		set_running(m, false);
		queue_event(m, "timeupdate");
		queue_event(m, "pause");
	}
	m->autoplayed = true;
}

static void redraw(struct media *m)
{
	struct box *box = box_for_node(m->node);
	if (box != NULL && m->html != NULL)
		html__redraw_a_box(m->html, box);
}

/* The media's own size changed: its box is laid out again with it. */
static void resized(struct media *m)
{
	struct box *box = box_for_node(m->node);
	struct html_content *c = m->html;
	if (box == NULL || c == NULL || !m->video || !(box->flags & HINT_DIM))
		return;
	box->img_hw = m->vw > 0 ? m->vw : 300;
	box->img_hh = m->vh > 0 ? m->vh : 150;
	for (struct box *b = box; b != NULL; b = b->parent)
		b->max_width = UNKNOWN_MAX_WIDTH;
	html_relayout_forget(c);
	if (c->layout != NULL && (c->base.status == CONTENT_STATUS_READY || c->base.status == CONTENT_STATUS_DONE))
		content__reformat(&c->base, false, c->base.available_width, c->base.available_height);
}

static void tell(struct media *m)
{
	/* (events are told with nothing held: a listener may do anything, even remove the element) */
	while (m->nevents > 0) {
		const char *name = m->events[0];
		struct dom_node *at = m->event_at[0];
		struct dom_node *target = at != NULL ? at : m->node;
		dom_string *type;
		int i, ms = m->event_ms[0];
		for (i = 1; i < m->nevents; i++) {
			m->events[i - 1] = m->events[i];
			m->event_at[i - 1] = m->event_at[i];
			m->event_ms[i - 1] = m->event_ms[i];
		}
		m->nevents--;
		if (name[0] == '@') {
			/* (a MediaSource's own: its script object is told) */
			ossys_native_source_event(m->html, ms, name + 1);
			return;
		}
		type = str(name);
		dom_node_ref(target);
		if (type != NULL) {
			fire_generic_dom_event(type, target, false, false);
			dom_string_unref(type);
		}
		dom_node_unref(target);
		if (at != NULL)
			dom_node_unref(at);
		/* (the element may have gone with its record: the caller looks again) */
		return;
	}
}

static void tick_body(struct media *m);

/* (The element is held while its record is looked at: a listener told of an event may take the element out, and its
 * last reference going frees the record, which is then not touched again.) */
static void tick(void *p)
{
	struct media *m = p;
	struct dom_node *node = m->node;
	m->ticking = false;
	if (m->html == NULL)
		return;
	dom_node_ref(node);
	tick_body(m);
	dom_node_unref(node);
}

static void tick_body(struct media *m)
{
	struct dec *d = m->d;
	struct dom_node *node = m->node;
	bool busy = false, changed = false, told_time = false;
	double t = now();
	if (d != NULL) {
		bool meta, ready, drained, has_video;
		int vw, vh, error, done;
		double duration, end;
		bool fetching, failed, waiting;
		size_t held;
		pthread_mutex_lock(&d->lock);
		held = d->held;
		meta = d->meta; ready = d->ready; drained = d->drained; has_video = d->has_video;
		vw = d->vw; vh = d->vh; error = d->error; done = d->done_serial;
		duration = d->duration; end = d->end_time;
		fetching = d->fpos >= 0; failed = d->failed; waiting = d->want >= 0 && d->ranges;
		pthread_mutex_unlock(&d->lock);
		if (!failed) {
			want_bytes(m);
			read_ahead(m);
		}
		fetching = fetching || m->fetch != NULL || m->next_at >= 0;
		if (m->ms != NULL) {
			/* (a MediaSource: "loading" while it is open, and what was appended is what has come) */
			fetching = m->ms->state == MS_OPEN;
			held = m->ms->appended;
			duration = m->ms->duration;
		}
		if (error != 0 || (failed && !meta)) {
			struct dom_node *source = m->source;
			int index = m->source_index;
			bool had = m->ready != HAVE_NOTHING;
			stop(m);
			if (source != NULL && !had) {
				/* (a source child that failed: an error at it, and the next tried) */
				queue_event_at(m, "error", source);
				if (!load_from(m, index + 1)) {
					m->network = NET_NO_SOURCE;
					m->pending_playing = false;
				}
			} else {
				/* (before the metadata, any failure is the source's, as browsers say) */
				m->error = had ? (failed || error == ERR_NETWORK ? ERR_NETWORK : ERR_DECODE) : ERR_SRC_NOT_SUPPORTED;
				m->network = had ? NET_IDLE : NET_NO_SOURCE;
				m->pending_playing = false;
				queue_event(m, "error");
			}
			tell(m);
			if (m->nevents > 0)
				schedule_tick(m);
			return;
		}
		if (meta && m->ready == HAVE_NOTHING) {
			m->ready = HAVE_METADATA;
			m->duration = duration;
			m->vw = has_video ? vw : 0;
			m->vh = has_video ? vh : 0;
			queue_event(m, "durationchange");
			if (has_video) {
				queue_event(m, "resize");
				resized(m);
			}
			queue_event(m, "loadedmetadata");
			if (m->current > 0) {
				double at = m->current;
				m->ready = HAVE_METADATA;
				seek(m, at);
			}
		}
		if (m->network == NET_LOADING && (!fetching || failed)) {
			m->network = NET_IDLE;
			queue_event(m, "progress");
			queue_event(m, "suspend");
		} else if (m->network == NET_LOADING && t - m->last_progress > 0.35 && held != m->last_held) {
			/* (as bytes arrive: not more than three a second, and none while none came) */
			m->last_progress = t;
			m->last_held = held;
			queue_event(m, "progress");
			if (has_attr(node, "controls") || !m->video)
				redraw(m);
		}
		if (m->seeking && done == m->seek_serial) {
			m->seeking = false;
			queue_event(m, "timeupdate");
			queue_event(m, "seeked");
			if (!m->paused && m->ms == NULL) {
				set_running(m, true);
			}
		}
		if (m->ms != NULL) {
			/* (a MediaSource: the ready state follows what is buffered; mse.c) */
			if (m->ready >= HAVE_METADATA && !m->seeking)
				mse_ready(m, ready);
			if (m->ready >= HAVE_METADATA && has_video && vw > 0 && vh > 0 && (vw != m->vw || vh != m->vh)) {
				m->vw = vw;
				m->vh = vh;
				queue_event(m, "resize");
				resized(m);
			}
			if (m->stalled_at == 0)
				m->stalled_told = false;
			else if (!m->stalled_told && t - fmax(m->stalled_at, m->ms->last_append) > 3) {
				m->stalled_told = true;
				queue_event(m, "stalled");
			}
		} else if (m->ready >= HAVE_METADATA && !m->seeking && ready && m->ready < HAVE_ENOUGH_DATA) {
			if (m->ready < HAVE_CURRENT_DATA && !m->had_data) {
				queue_event(m, "loadeddata");
				m->had_data = true;
			}
			m->ready = HAVE_ENOUGH_DATA;
			queue_event(m, "canplay");
			if (m->pending_playing && !m->paused) {
				m->pending_playing = false;
				queue_event(m, "playing");
				set_running(m, true);
			}
			queue_event(m, "canplaythrough");
			if (!m->autoplayed && m->paused && has_attr(node, "autoplay")) {
				m->autoplayed = true;
				/* (as the autoplay choice allows: else it waits for play() or the user) */
				if (may_play(m))
					play(m);
			}
		}
		/* the picture due */
		if (has_video && !m->seeking) {
			double clock = current_time(m), t0 = STAT_T0();
			int best = -1, i, shown = -1;
			pthread_mutex_lock(&d->lock);
			for (i = 0; i < NSLOT; i++) {
				if (d->slots[i].state == SLOT_SHOWN)
					shown = i;
				if (d->slots[i].state == SLOT_QUEUED && d->slots[i].pts <= clock + 0.005 &&
						(best < 0 || d->slots[i].pts > d->slots[best].pts))
					best = i;
			}
			if (best < 0 && shown < 0)
				for (i = 0; i < NSLOT; i++)
					if (d->slots[i].state == SLOT_QUEUED &&
							(best < 0 || d->slots[i].pts < d->slots[best].pts))
						best = i;
			if (best >= 0) {
				for (i = 0; i < NSLOT; i++)
					if (i != best && (d->slots[i].state == SLOT_SHOWN ||
							(d->slots[i].state == SLOT_QUEUED && d->slots[i].pts < d->slots[best].pts))) {
						/* (a picture decoded and never shown: dropped) */
						if (d->slots[i].state == SLOT_QUEUED)
							m->st_dropped++;
						d->slots[i].state = SLOT_FREE;
					}
				d->slots[best].state = SLOT_SHOWN;
				m->shown = best;
				changed = true;
				pthread_cond_broadcast(&d->cond);
				if (stats_every > 0) {
					double late = !m->paused && m->ready >= HAVE_FUTURE_DATA ? clock - d->slots[best].pts : 0;
					if (m->st_shown++ == 0)
						m->st_t0 = t0;
					if (late > 0) {
						m->st_late += late;
						if (late > m->st_late_max)
							m->st_late_max = late;
					}
				}
			}
			pthread_mutex_unlock(&d->lock);
			if (stats_every > 0) {
				stage_add(&m->st_pick, (now() - t0) * 1e3);
				if (t - m->st_t >= stats_every)
					stats_say(m, "playing");
			}
		}
		/* the end */
		if (!m->paused && !m->seeking && m->ready >= HAVE_FUTURE_DATA && drained && clock_of(m) >= end - 0.02) {
			if (has_attr(node, "loop")) {
				m->current = 0;
				seek(m, 0);
			} else {
				m->current = end > 0 ? end : clock_of(m);
				if (!isfinite(m->duration) || fabs(m->duration - m->current) > 0.05) {
					m->duration = m->current;
					queue_event(m, "durationchange");
				}
				m->paused = true;
				m->ended = true;
				set_running(m, false);
				queue_event(m, "timeupdate");
				queue_event(m, "pause");
				queue_event(m, "ended");
				told_time = true;
				stats_say(m, "ended");
			}
		}
		if (!m->paused && !m->seeking && m->ready >= HAVE_FUTURE_DATA && t - m->last_timeupdate >= 0.25) {
			m->last_timeupdate = t;
			queue_event(m, "timeupdate");
			told_time = true;
		}
		/* the ranges played */
		if (!m->paused && !m->seeking && m->ready >= HAVE_FUTURE_DATA && !m->ended) {
			double at = current_time(m);
			if (!m->played_open) {
				if (m->nplayed == (int) (sizeof m->played_r / sizeof m->played_r[0])) {
					memmove(m->played_r, m->played_r + 1, sizeof m->played_r - sizeof m->played_r[0]);
					m->nplayed--;
				}
				m->played_r[m->nplayed][0] = m->played_r[m->nplayed][1] = at;
				m->nplayed++;
				m->played_open = true;
			} else if (at > m->played_r[m->nplayed - 1][1]) {
				m->played_r[m->nplayed - 1][1] = at;
			}
		} else {
			m->played_open = false;
		}
		busy = !m->paused || m->seeking || m->next_at >= 0 || m->network == NET_LOADING || m->ready < HAVE_ENOUGH_DATA || waiting;
		/* (a MediaSource's element, paused, is looked at again when something is appended: mse_wake) */
		if (m->ms != NULL)
			busy = !m->paused || m->seeking || m->mse_poll || (!meta && m->ms->nb > 0);
	}
	if (changed || (told_time && (has_attr(node, "controls") || !m->video)))
		redraw(m);
	if (m->nevents > 0) {
		tell(m);
		if (m->html == NULL)
			return;
		if (m->nevents > 0) {
			m->ticking = true;
			guit->misc->schedule(0, tick, m);
			return;
		}
	}
	if (busy)
		schedule_tick(m);
}

/* --- the poster ------------------------------------------------------------------ */

static nserror poster_cb(hlcache_handle *object, const hlcache_event *event, void *pw)
{
	struct media *m = pw;
	switch (event->type) {
	case CONTENT_MSG_DONE:
		redraw(m);
		break;
	case CONTENT_MSG_ERROR:
		hlcache_handle_release(object);
		if (m->poster == object)
			m->poster = NULL;
		break;
	case CONTENT_MSG_GETTHREAD:
		*(event->data.jsthread) = NULL;
		break;
	default:
		break;
	}
	return NSERROR_OK;
}

static void poster_load(struct media *m)
{
	char *raw;
	nsurl *u = NULL;
	hlcache_child_context child;
	struct html_content *c = m->html;
	if (!m->video || c == NULL || c->base_url == NULL)
		return;
	raw = attr(m->node, "poster");
	if (raw == NULL || raw[0] == 0 || (m->poster_src != NULL && strcmp(raw, m->poster_src) == 0)) {
		free(raw);
		return;
	}
	if (m->poster != NULL) {
		hlcache_handle_release(m->poster);
		m->poster = NULL;
	}
	free(m->poster_src);
	m->poster_src = raw;
	if (nsurl_join(c->base_url, raw, &u) != NSERROR_OK)
		return;
	child.charset = c->encoding;
	child.quirks = c->base.quirks;
	if (hlcache_handle_retrieve(u, HLCACHE_RETRIEVE_SNIFF_TYPE, content_get_url(&c->base), NULL,
			poster_cb, m, &child, CONTENT_IMAGE, &m->poster) != NSERROR_OK)
		m->poster = NULL;
	nsurl_unref(u);
}

/* --- the box and drawing ---------------------------------------------------------- */

bool media_box(struct html_content *c, struct dom_node *n, struct box *box, bool video)
{
	struct media *m;
	bool controls = has_attr(n, "controls");
	if (!video && !controls)
		return true;
	box->flags |= IS_REPLACED | REPLACE_DIM | HINT_DIM;
	if (c->prov_building) {
		box->img_hw = video ? 300 : 300;
		box->img_hh = video ? 150 : 40;
		return true;
	}
	m = make(n, c);
	if (m != NULL) {
		m->html = c;
		if (m->network == NET_EMPTY && m->d == NULL) {
			char *preload = attr(n, "preload");
			bool none = preload != NULL && strcasecmp(preload, "none") == 0 && !has_attr(n, "autoplay");
			free(preload);
			poster_load(m);
			if (!none)
				load(m);
		} else {
			/* (built again: a changed source is loaded) */
			struct dom_node *source = NULL;
			int index = -1;
			char *now_src = choose(m, 0, &index, &source);
			if (now_src != NULL && (m->src == NULL || (strcmp(now_src, m->src) != 0 &&
					m->source_index <= 0)))
				load(m);
			free(now_src);
			poster_load(m);
		}
	}
	box->img_hw = video ? (m != NULL && m->vw > 0 ? m->vw : 300) : 300;
	box->img_hh = video ? (m != NULL && m->vh > 0 ? m->vh : 150) : 40;
	return true;
}

static void time_text(char *buf, size_t n, double t)
{
	int s;
	if (isnan(t) || t < 0)
		t = 0;
	s = (int) t;
	if (s >= 3600)
		snprintf(buf, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
	else
		snprintf(buf, n, "%d:%02d", s / 60, s % 60);
}

bool media_redraw(const struct redraw_context *ctx, struct dom_node *node,
		int x, int y, int width, int height, float scale)
{
	struct media *m = of_node(node);
	bool controls;
	if (m == NULL || width <= 0 || height <= 0)
		return true;
	controls = has_attr(node, "controls") || !m->video;
	if (m->video) {
		bool poster = m->poster != NULL && content_get_status(m->poster) == CONTENT_STATUS_DONE &&
			(!m->played || m->shown < 0);
		if (poster) {
			int pw = content_get_width(m->poster), ph = content_get_height(m->poster);
			if (pw > 0 && ph > 0) {
				struct content_redraw_data data;
				struct rect clip = { x, y, x + width, y + height };
				double s = fmin((double) width / pw, (double) height / ph);
				memset(&data, 0, sizeof data);
				data.width = (int) (pw * s + 0.5);
				data.height = (int) (ph * s + 0.5);
				data.x = x + (width - data.width) / 2;
				data.y = y + (height - data.height) / 2;
				data.background_colour = 0xffffff;
				data.scale = 1;
				content_redraw(m->poster, &data, &clip, ctx);
			}
		} else if (m->d != NULL && m->shown >= 0 && m->d->slots[m->shown].state == SLOT_SHOWN &&
				m->d->slots[m->shown].surf != NULL) {
			struct slot *s = &m->d->slots[m->shown];
			struct plot_paint_op op;
			double k = fmin((double) width / s->w, (double) height / s->h), t0;
			int tw = 0, th = 0;
			/* The size the picture has here (contained in the box, its shape kept), which its thread
			 * converts the next pictures to. */
			if (m->vw > 0 && m->vh > 0) {
				double f = fmin((double) width / m->vw, (double) height / m->vh);
				tw = (int) (m->vw * f + 0.5);
				th = (int) (m->vh * f + 0.5);
				if (tw < 1) tw = 1;
				if (th < 1) th = 1;
				if (tw > width) tw = width;
				if (th > height) th = height;
				if (m->d->box_w != tw || m->d->box_h != th) {
					pthread_mutex_lock(&m->d->lock);
					m->d->box_w = tw;
					m->d->box_h = th;
					pthread_mutex_unlock(&m->d->lock);
				}
			}
			memset(&op, 0, sizeof op);
			op.kind = PLOT_PAINT_CANVAS;
			op.u.canvas.surface = s->surf;
			op.u.canvas.opaque = true;
			if (s->w == tw && s->h == th) {
				/* (converted for this box: copied as it is, on whole pixels) */
				op.u.canvas.m[0] = 1;
				op.u.canvas.m[3] = 1;
				op.u.canvas.m[4] = (float) (x + (width - tw) / 2);
				op.u.canvas.m[5] = (float) (y + (height - th) / 2);
			} else {
				/* (converted before the box had this size, or larger than is converted: scaled) */
				op.u.canvas.m[0] = (float) k;
				op.u.canvas.m[3] = (float) k;
				op.u.canvas.m[4] = (float) (x + (width - s->w * k) / 2);
				op.u.canvas.m[5] = (float) (y + (height - s->h * k) / 2);
			}
			t0 = STAT_T0();
			if (ctx->plot->paint(ctx, &op) != NSERROR_OK)
				return false;
			if (stats_every > 0)
				stage_add(&m->st_paint, (now() - t0) * 1e3);
		}
	}
	if (controls) {
		int bh = (int) (BAR * scale + 0.5), by;
		int pad = (int) (8 * scale + 0.5), icon = bh - 2 * pad;
		plot_style_t bar = { .fill_type = PLOT_OP_TYPE_SOLID, .fill_colour = 0x202020,
			.fill_transparency = m->video ? 0x50 : 0 };
		plot_style_t white = { .fill_type = PLOT_OP_TYPE_SOLID, .fill_colour = 0xffffff };
		plot_style_t grey = { .fill_type = PLOT_OP_TYPE_SOLID, .fill_colour = 0x808080 };
		struct rect r;
		double t = current_time(m), dur = m->duration;
		char text[48], a[20], b[20];
		int tw = 0, track_x0, track_x1;
		plot_font_style_t font = *plot_style_font;
		if (bh > height)
			bh = height;
		by = y + height - bh;
		r.x0 = x; r.y0 = by; r.x1 = x + width; r.y1 = y + height;
		ctx->plot->rectangle(ctx, &bar, &r);
		if (icon < 4)
			return true;
		/* play or pause */
		if (m->paused) {
			int p[6] = { x + pad, by + pad, x + pad + icon, by + pad + icon / 2, x + pad, by + pad + icon };
			ctx->plot->polygon(ctx, &white, p, 3);
		} else {
			int w3 = icon / 3 > 1 ? icon / 3 : 1;
			r.x0 = x + pad; r.y0 = by + pad; r.x1 = r.x0 + w3; r.y1 = by + pad + icon;
			ctx->plot->rectangle(ctx, &white, &r);
			r.x0 = x + pad + icon - w3; r.x1 = x + pad + icon;
			ctx->plot->rectangle(ctx, &white, &r);
		}
		/* the time */
		time_text(a, sizeof a, t);
		time_text(b, sizeof b, dur);
		snprintf(text, sizeof text, "%s / %s", a, !isfinite(dur) ? "--:--" : b);
		font.size = (int) (8 * PLOT_STYLE_SCALE * scale);
		font.foreground = 0xffffff;
		font.background = 0x202020;
		font.weight = 400;
		font.flags = FONTF_NONE;
		if (guit->layout->width(&font, text, strlen(text), &tw) != NSERROR_OK)
			tw = 0;
		track_x0 = x + 2 * pad + icon;
		track_x1 = x + width - pad - (tw > 0 && tw + 2 * pad + icon + 40 * scale < width ? tw + pad : 0);
		if (tw > 0 && track_x1 < x + width - pad)
			ctx->plot->text(ctx, &font, track_x1 + pad, by + bh / 2 + (int) (4 * scale), text, strlen(text));
		/* the track */
		if (track_x1 - track_x0 > 4) {
			int th = (int) (4 * scale) > 2 ? (int) (4 * scale) : 2, ty = by + (bh - th) / 2;
			r.x0 = track_x0; r.y0 = ty; r.x1 = track_x1; r.y1 = ty + th;
			ctx->plot->rectangle(ctx, &grey, &r);
			if (isfinite(dur) && dur > 0) {
				/* (what has arrived, a lighter stretch under the played part) */
				plot_style_t light = { .fill_type = PLOT_OP_TYPE_SOLID, .fill_colour = 0xc0c0c0 };
				double br[16];
				int nb = time_ranges(m, br, 8, false), q;
				for (q = 0; q < nb; q++) {
					struct rect b = r;
					b.x0 = track_x0 + (int) ((track_x1 - track_x0) * (br[2 * q] > dur ? 1 : br[2 * q] / dur));
					b.x1 = track_x0 + (int) ((track_x1 - track_x0) * (br[2 * q + 1] > dur ? 1 : br[2 * q + 1] / dur));
					if (b.x1 > b.x0)
						ctx->plot->rectangle(ctx, &light, &b);
				}
			}
			if (isfinite(dur) && dur > 0) {
				double f = t / dur;
				if (f > 1) f = 1;
				if (f < 0) f = 0;
				r.x1 = track_x0 + (int) ((track_x1 - track_x0) * f);
				if (r.x1 > r.x0)
					ctx->plot->rectangle(ctx, &white, &r);
			}
		}
	}
	return true;
}

bool media_clicked(struct html_content *c, struct dom_node *node, int x, int y)
{
	struct media *m = of_node(node);
	struct box *box;
	int bx, by, cx, cy, w, h;
	(void) c;
	if (m == NULL || !(has_attr(node, "controls") || !m->video))
		return false;
	box = box_for_node(node);
	if (box == NULL)
		return false;
	box_coords(box, &bx, &by);
	cx = bx + box->padding[LEFT];
	cy = by + box->padding[TOP];
	w = box->width;
	h = box->height;
	if (x < cx || x >= cx + w || y < cy || y >= cy + h)
		return false;
	if (y >= cy + h - BAR) {
		int pad = 8, icon = BAR - 16;
		int x0 = cx + 2 * pad + icon, x1 = cx + w - pad;
		if (x < cx + 2 * pad + icon) {
			m->user_played = true;
			if (m->paused) play(m); else pause_(m);
		} else if (x1 > x0 && isfinite(m->duration) && m->duration > 0) {
			/* (the track ends before the time's text: near enough, for a click) */
			double f = (double) (x - x0) / (x1 - x0 - 70 > 20 ? x1 - x0 - 70 : x1 - x0);
			seek(m, (f > 1 ? 1 : f) * m->duration);
		}
		redraw(m);
		return true;
	}
	if (m->video) {
		m->user_played = true;
		if (m->paused) play(m); else pause_(m);
		redraw(m);
		return true;
	}
	return false;
}

void media_content_closed(struct html_content *c)
{
	struct media *m;
	for (m = all; m != NULL; m = m->next)
		if (m->html == c) {
			stop(m);
			guit->misc->schedule(-1, tick, m);
			m->ticking = false;
			if (m->poster != NULL) {
				hlcache_handle_release(m->poster);
				m->poster = NULL;
			}
			m->html = NULL;
		}
	mse_content_closed(c);
}

/* --- the script side's calls (ossys.js "media") -------------------------------------- */

#include "javascript/duktape/duktape.h"

struct dom_node *ossys_native_node_arg(duk_context *ctx, duk_idx_t idx);

enum { OP_INFO, OP_LOAD, OP_PLAY, OP_PAUSE, OP_SEEK, OP_VOLUME, OP_CANPLAY, OP_RANGES };

duk_ret_t media_native(duk_context *ctx);

duk_ret_t media_native(duk_context *ctx)
{
	int op = duk_get_int(ctx, 0);
	struct dom_node *node;
	struct media *m;
	if (op == OP_CANPLAY) {
		duk_push_string(ctx, can_play(duk_safe_to_string(ctx, 2)));
		return 1;
	}
	node = ossys_native_node_arg(ctx, 1);
	m = node != NULL ? make(node, NULL) : NULL;
	if (m == NULL)
		return 0;
	if (m->html == NULL) {
		/* (its page was closed) */
		if (op == OP_PLAY) { duk_push_int(ctx, 1); return 1; }
		if (op != OP_INFO) return 0;
	}
	switch (op) {
	case OP_RANGES: {
		/* (ranges(node, seekable): a flat array of start, end, start, end ... in seconds) */
		double r[128];
		int n, i;
		if (duk_is_number(ctx, 2)) {
			/* (2: played, in order, those that meet made one) */
			int j;
			n = 0;
			for (i = 0; i < m->nplayed; i++) {
				double a = m->played_r[i][0], b = m->played_r[i][1];
				for (j = n; j > 0 && r[2 * j - 2] > a; j--) {
					r[2 * j] = r[2 * j - 2];
					r[2 * j + 1] = r[2 * j - 1];
				}
				r[2 * j] = a;
				r[2 * j + 1] = b;
				n++;
			}
			for (i = 1, j = 0; i < n; i++) {
				if (r[2 * i] <= r[2 * j + 1]) {
					if (r[2 * i + 1] > r[2 * j + 1])
						r[2 * j + 1] = r[2 * i + 1];
				} else {
					j++;
					r[2 * j] = r[2 * i];
					r[2 * j + 1] = r[2 * i + 1];
				}
			}
			n = n > 0 ? j + 1 : 0;
		} else {
			n = time_ranges(m, r, 64, duk_get_boolean(ctx, 2));
		}
		duk_push_array(ctx);
		for (i = 0; i < 2 * n; i++) {
			duk_push_number(ctx, r[i]);
			duk_put_prop_index(ctx, -2, (duk_uarridx_t) i);
		}
		return 1;
	}
	case OP_INFO: {
		static const char *const names[] = { "networkState", "readyState", "paused", "ended", "seeking",
			"currentTime", "duration", "videoWidth", "videoHeight", "error", "currentSrc", "volume", "muted" };
		duk_push_object(ctx);
		duk_push_int(ctx, m->network); duk_put_prop_string(ctx, -2, names[0]);
		duk_push_int(ctx, m->ready); duk_put_prop_string(ctx, -2, names[1]);
		duk_push_boolean(ctx, m->paused); duk_put_prop_string(ctx, -2, names[2]);
		duk_push_boolean(ctx, m->ended); duk_put_prop_string(ctx, -2, names[3]);
		duk_push_boolean(ctx, m->seeking); duk_put_prop_string(ctx, -2, names[4]);
		duk_push_number(ctx, current_time(m)); duk_put_prop_string(ctx, -2, names[5]);
		duk_push_number(ctx, m->duration); duk_put_prop_string(ctx, -2, names[6]);
		duk_push_int(ctx, m->vw); duk_put_prop_string(ctx, -2, names[7]);
		duk_push_int(ctx, m->vh); duk_put_prop_string(ctx, -2, names[8]);
		duk_push_int(ctx, m->error); duk_put_prop_string(ctx, -2, names[9]);
		duk_push_string(ctx, m->src != NULL ? m->src : ""); duk_put_prop_string(ctx, -2, names[10]);
		duk_push_number(ctx, m->volume); duk_put_prop_string(ctx, -2, names[11]);
		duk_push_boolean(ctx, m->muted); duk_put_prop_string(ctx, -2, names[12]);
		return 1;
	}
	case OP_LOAD:
		load(m);
		return 0;
	case OP_PLAY:
		/* (2: not allowed, as the autoplay choice has it, until the user acts on the page) */
		duk_push_int(ctx, !may_play(m) ? 2 : play(m) ? 0 : 1);
		return 1;
	case OP_PAUSE:
		pause_(m);
		return 0;
	case OP_SEEK:
		seek(m, duk_get_number(ctx, 2));
		return 0;
	case OP_VOLUME: {
		double v = duk_get_number(ctx, 2);
		bool muted = duk_get_boolean(ctx, 3);
		if (v != m->volume || muted != m->muted) {
			m->volume = v;
			m->muted = muted;
			if (m->d != NULL) {
				pthread_mutex_lock(&m->d->lock);
				m->d->volume = v;
				m->d->muted = muted;
				pthread_mutex_unlock(&m->d->lock);
			}
			queue_event(m, "volumechange");
			/* (unmuted by a script while it may play only muted: paused, as browsers do) */
			if (!muted && !m->paused && !may_play(m))
				pause_(m);
		}
		return 0;
	}
	default:
		return 0;
	}
}
