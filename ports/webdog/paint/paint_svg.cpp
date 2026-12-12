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

/*
 * SVG documents (OSSys): LunaSVG's, for C. See paint_svg.h.
 */

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include <lunasvg.h>

#include "paint_svg.h"

using lunasvg::Bitmap;
using lunasvg::Document;
using lunasvg::Matrix;

/* (Text in SVG is drawn in DejaVu Sans, once it is wanted.) */
static void fonts_once()
{
	static bool done = false;
	static const char *const families[] = { "sans-serif", "serif",
		"monospace", "Arial", "Helvetica", "DejaVu Sans" };
	const char *file = "/usr/share/fonts/dejavu/DejaVuSans.ttf";
	if (done)
		return;
	done = true;
	for (const char *f : families)
		if (!lunasvg_add_font_face_from_file(f, false, false, file))
			break;
}

extern "C" void *paint_svg_load(const char *data, size_t length)
{
	std::unique_ptr<Document> d = Document::loadFromData(data, length);
	if (!d)
		return nullptr;
	if (std::string_view(data, length).find("<text") != std::string_view::npos)
		fonts_once();
	return d.release();
}

extern "C" void paint_svg_free(void *document)
{
	delete static_cast<Document *>(document);
}

extern "C" void paint_svg_size(void *document, float *width, float *height)
{
	Document *d = static_cast<Document *>(document);
	*width = d->width();
	*height = d->height();
}

extern "C" bool paint_svg_stretch(void *document)
{
	Document *d = static_cast<Document *>(document);
	const std::string &p = d->documentElement().getAttribute("preserveAspectRatio");
	return p.compare(0, 4, "none") == 0;
}

extern "C" bool paint_svg_bounds(void *document, const float m[6], float *x0,
		float *y0, float *x1, float *y1)
{
	Document *d = static_cast<Document *>(document);
	float w = d->width(), h = d->height();
	float xs[4], ys[4];
	if (!(w > 0 && h > 0))
		return false;
	for (int k = 0; k < 4; k++) {
		float u = (k & 1) ? w : 0, v = (k >> 1) ? h : 0;
		xs[k] = m[0] * u + m[2] * v + m[4];
		ys[k] = m[1] * u + m[3] * v + m[5];
	}
	*x0 = std::fmin(std::fmin(xs[0], xs[1]), std::fmin(xs[2], xs[3]));
	*x1 = std::fmax(std::fmax(xs[0], xs[1]), std::fmax(xs[2], xs[3]));
	*y0 = std::fmin(std::fmin(ys[0], ys[1]), std::fmin(ys[2], ys[3]));
	*y1 = std::fmax(std::fmax(ys[0], ys[1]), std::fmax(ys[2], ys[3]));
	return true;
}

extern "C" void paint_svg_render(void *document, uint8_t *pixels, int width,
		int height, int stride, const float m[6])
{
	Document *d = static_cast<Document *>(document);
	Bitmap b(pixels, width, height, stride);
	d->render(b, Matrix(m[0], m[1], m[2], m[3], m[4], m[5]));
}
