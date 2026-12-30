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
 * A decoded picture made into the painter's pixels (OSSys). media.c includes this, and so does its test
 * (components/webdog/tests/picture.c), which is why it stands apart: it needs FFmpeg's libraries and nothing else.
 */

#ifndef NETSURF_HTML_PICTURE_H
#define NETSURF_HTML_PICTURE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>

/* What is kept from one picture to the next. All zero to begin with. */
struct picture {
	struct SwsContext *sws;
	int sw, sh, fmt, dw, dh, matrix, full;	/* what sws is for */
	uint8_t *pick;		/* the planes sampled at the size drawn, pick_w by pick_h */
	int *pick_x;
	int pick_w, pick_h;
};

/* Whether a picture of this format can be made at another size than its own (4:2:0 of 8 bits: a program's decoder's
 * three planes, or a hardware decoder's two). One of any other is converted at its own, and the painter scales it. */
static inline bool picture_scales(int format)
{
	return format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P || format == AV_PIX_FMT_NV12;
}

/* A plane of a picture at another size: each pixel the one of the source that its middle falls in, as the painter
 * samples a picture it scales (so the picture drawn is as it was when the painter scaled it). xs: room for dw
 * numbers. With dst2, the plane is of pairs, and the second of each goes there. */
static void pick_plane(uint8_t *dst, uint8_t *dst2, int dw, int dh, const uint8_t *src, int stride, int sw, int sh, int *xs)
{
	int x, y;
	for (x = 0; x < dw; x++)
		xs[x] = (int) (((int64_t) (2 * x + 1) * sw) / (2 * dw)) * (dst2 != NULL ? 2 : 1);
	for (y = 0; y < dh; y++) {
		const uint8_t *row = src + (ptrdiff_t) (((int64_t) (2 * y + 1) * sh) / (2 * dh)) * stride;
		if (dst2 != NULL) {
			for (x = 0; x < dw; x++) {
				dst[x] = row[xs[x]];
				dst2[x] = row[xs[x] + 1];
			}
			dst2 += dw;
		} else {
			for (x = 0; x < dw; x++)
				dst[x] = row[xs[x]];
		}
		dst += dw;
	}
}

/* The picture as BGRA at `to`, dw by dh with no space between rows, its colours read by the matrix and the range it
 * says (BT.601 and the limited range where it says none). False: no memory, or a format that cannot be converted. */
static bool picture_convert(struct picture *p, const AVFrame *f, uint8_t *to, int dw, int dh)
{
	const uint8_t *src[4] = { f->data[0], f->data[1], f->data[2], f->data[3] };
	int sstride[4] = { f->linesize[0], f->linesize[1], f->linesize[2], f->linesize[3] };
	uint8_t *dst[4] = { to, NULL, NULL, NULL };
	int stride[4] = { dw * 4, 0, 0, 0 };
	int sw = f->width, sh = f->height, fmt = f->format, full;
	const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(fmt);
	bool pairs = fmt == AV_PIX_FMT_NV12;

	if (desc == NULL)
		return false;
	if (pairs || (picture_scales(fmt) && (dw != sw || dh != sh))) {
		/* To another size: its planes are sampled at that size first, so that the conversion, the costly part,
		 * is of no more pixels than are drawn. (Pairs are taken apart by the same step at any size, so that both
		 * kinds of picture come to the same pixels.) */
		int cw = (dw + 1) / 2, ch = (dh + 1) / 2, scw = (sw + 1) / 2, sch = (sh + 1) / 2;
		uint8_t *u, *v;
		if (p->pick == NULL || p->pick_w != dw || p->pick_h != dh) {
			free(p->pick);
			free(p->pick_x);
			p->pick = malloc((size_t) dw * dh + 2 * (size_t) cw * ch);
			p->pick_x = malloc(sizeof *p->pick_x * (size_t) dw);
			p->pick_w = dw;
			p->pick_h = dh;
			if (p->pick == NULL || p->pick_x == NULL) {
				free(p->pick);
				free(p->pick_x);
				p->pick = NULL;
				p->pick_x = NULL;
				return false;
			}
		}
		u = p->pick + (size_t) dw * dh;
		v = u + (size_t) cw * ch;
		pick_plane(p->pick, NULL, dw, dh, src[0], sstride[0], sw, sh, p->pick_x);
		if (pairs) {
			pick_plane(u, v, cw, ch, src[1], sstride[1], scw, sch, p->pick_x);
			fmt = AV_PIX_FMT_YUV420P;
		} else {
			pick_plane(u, NULL, cw, ch, src[1], sstride[1], scw, sch, p->pick_x);
			pick_plane(v, NULL, cw, ch, src[2], sstride[2], scw, sch, p->pick_x);
		}
		src[0] = p->pick;
		src[1] = u;
		src[2] = v;
		sstride[0] = dw;
		sstride[1] = sstride[2] = cw;
		sw = dw;
		sh = dh;
	}
	full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
	if (p->sws == NULL || p->sw != sw || p->sh != sh || p->fmt != fmt || p->dw != dw || p->dh != dh ||
			p->matrix != (int) f->colorspace || p->full != full) {
		sws_freeContext(p->sws);
		p->sws = sws_getContext(sw, sh, fmt, dw, dh, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);
		if (p->sws == NULL)
			return false;
		if (!(desc->flags & AV_PIX_FMT_FLAG_RGB) && desc->nb_components >= 3) {
			int *from, *table, was, dfull, bright, contrast, sat;
			if (sws_getColorspaceDetails(p->sws, &from, &was, &table, &dfull, &bright, &contrast, &sat) >= 0)
				sws_setColorspaceDetails(p->sws, sws_getCoefficients(f->colorspace), full, table, dfull,
						bright, contrast, sat);
		}
		p->sw = sw;
		p->sh = sh;
		p->fmt = fmt;
		p->dw = dw;
		p->dh = dh;
		p->matrix = f->colorspace;
		p->full = full;
	}
	return sws_scale(p->sws, src, sstride, 0, sh, dst, stride) > 0;
}

static void picture_free(struct picture *p)
{
	sws_freeContext(p->sws);
	free(p->pick);
	free(p->pick_x);
	p->sws = NULL;
	p->pick = NULL;
	p->pick_x = NULL;
}

#endif
