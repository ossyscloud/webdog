/* A decoded picture made into the painter's pixels (ports/webdog/media/picture.h): a hardware decoder's NV12 comes to the
   pixels I420 comes to, at every size, with odd sides and rows longer than the picture; the colours are those the picture
   says; and formats with no quick path are converted at their own size. Run by picture.test.ts. */
#include <stdio.h>
#include <string.h>
#include "../ports/webdog/media/picture.h"

static int bad;
#define CHECK(ok, ...) do { if (!(ok)) { bad++; printf("FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* A picture of w by h in `fmt`, `pad` bytes longer in each row than it needs, what lies there being noise. */
static AVFrame *picture(int fmt, int w, int h, int pad, int noisy) {
  AVFrame *f = av_frame_alloc();
  int cw = (w + 1) / 2, ch = (h + 1) / 2, wide = fmt == AV_PIX_FMT_P010LE || fmt == AV_PIX_FMT_YUV420P10LE ? 2 : 1;
  int pairs = fmt == AV_PIX_FMT_NV12 || fmt == AV_PIX_FMT_P010LE;
  f->format = fmt; f->width = w; f->height = h;
  for (int p = 0; p < (pairs ? 2 : 3); p++) {
    int pw = p ? cw : w, ph = p ? ch : h, each = p && pairs ? 2 : 1;
    f->linesize[p] = pw * each * wide + pad;
    f->data[p] = malloc((size_t)f->linesize[p] * ph);
    for (int i = 0; i < f->linesize[p] * ph; i++) f->data[p][i] = (uint8_t)(i * 97 + 31);
    for (int y = 0; y < ph; y++) for (int x = 0; x < pw; x++) for (int k = 0; k < each; k++) {
      int plane = p + k;
      int v = noisy ? 16 + (x * 7 + y * 13 + x * y * 3 + plane * 71) % 220 : plane == 0 ? 60 + (x + y) / 4 : plane == 1 ? 110 : 150;
      uint8_t *at = f->data[p] + y * f->linesize[p] + (x * each + k) * wide;
      if (wide == 1) *at = (uint8_t)v;
      else { int t = v << (fmt == AV_PIX_FMT_P010LE ? 8 : 2); at[0] = t & 255; at[1] = (uint8_t)(t >> 8); }
    }
  }
  return f;
}
static void drop(AVFrame *f) { for (int p = 0; p < 3; p++) { free(f->data[p]); f->data[p] = NULL; } av_frame_free(&f); }

static int apart(const uint8_t *a, const uint8_t *b, int n) {
  int most = 0;
  for (int i = 0; i < n; i++) if (abs(a[i] - b[i]) > most) most = abs(a[i] - b[i]);
  return most;
}

int main(void) {
  static const int own[][2] = { { 64, 48 }, { 321, 181 } }, box[][2] = { { 0, 0 }, { 50, 38 }, { 151, 83 }, { 607, 399 } };
  static const int colours[][2] = { { AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED }, { AVCOL_SPC_BT709, AVCOL_RANGE_MPEG },
    { AVCOL_SPC_BT709, AVCOL_RANGE_JPEG }, { AVCOL_SPC_BT2020_NCL, AVCOL_RANGE_MPEG } };
  static uint8_t a[607 * 399 * 4], b[607 * 399 * 4];
  struct picture pa = { 0 }, pb = { 0 }; /* (kept from one to the next, as media.c keeps it) */
  int tried = 0, most = 0;
  for (int o = 0; o < 2; o++) for (int s = 0; s < 4; s++) for (int c = 0; c < 4; c++) for (int pad = 0; pad < 80; pad += 37) {
    int w = own[o][0], h = own[o][1], dw = box[s][0] ? box[s][0] : w, dh = box[s][1] ? box[s][1] : h;
    AVFrame *i420 = picture(AV_PIX_FMT_YUV420P, w, h, 0, 1), *nv12 = picture(AV_PIX_FMT_NV12, w, h, pad, 1);
    i420->colorspace = nv12->colorspace = colours[c][0];
    i420->color_range = nv12->color_range = colours[c][1];
    memset(a, 1, sizeof a); memset(b, 2, sizeof b);
    CHECK(picture_convert(&pa, i420, a, dw, dh) && picture_convert(&pb, nv12, b, dw, dh), "no conversion");
    int d = apart(a, b, dw * dh * 4);
    CHECK(d <= 1, "%dx%d to %dx%d, colours %d, %d more in a row: %d apart", w, h, dw, dh, c, pad, d);
    if (d > most) most = d;
    tried++;
    drop(i420); drop(nv12);
  }
  /* Red as BT.709 writes it, in both ranges, is red; read as BT.601 it is not. */
  for (int full = 0; full < 2; full++) for (int said = 0; said < 2; said++) {
    AVFrame *f = picture(AV_PIX_FMT_NV12, 16, 16, 5, 0);
    memset(f->data[0], full ? 54 : 63, (size_t)f->linesize[0] * 16);
    for (int i = 0; i < f->linesize[1] * 8; i++) f->data[1][i] = (i % f->linesize[1]) % 2 ? (full ? 255 : 240) : (full ? 99 : 102);
    f->colorspace = said ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    f->color_range = full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    CHECK(picture_convert(&pb, f, b, 16, 16), "no conversion");
    int red = b[2] >= 250 && b[1] <= 5 && b[0] <= 5;
    CHECK(red == said, "red, full range %d, BT.709 said %d: %d %d %d", full, said, b[2], b[1], b[0]);
    drop(f);
  }
  /* The darkest grey of the limited range is black there, and a grey in the full one. */
  for (int full = 0; full < 2; full++) {
    AVFrame *f = picture(AV_PIX_FMT_NV12, 16, 16, 0, 0);
    memset(f->data[0], 16, 256); memset(f->data[1], 128, 128);
    f->color_range = full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    CHECK(picture_convert(&pb, f, b, 16, 16) && abs(b[0] - (full ? 16 : 0)) <= 1, "grey, full range %d: %d", full, b[0]);
    drop(f);
  }
  /* Ten bits, and RGB: not made at another size, and right at their own. */
  static const int others[] = { AV_PIX_FMT_P010LE, AV_PIX_FMT_YUV420P10LE };
  AVFrame *plain = picture(AV_PIX_FMT_YUV420P, 321, 181, 0, 0);
  plain->colorspace = AVCOL_SPC_BT709;
  CHECK(picture_convert(&pa, plain, a, 321, 181), "no conversion");
  for (int i = 0; i < 2; i++) {
    AVFrame *f = picture(others[i], 321, 181, 26, 0);
    f->colorspace = AVCOL_SPC_BT709;
    CHECK(!picture_scales(others[i]), "%d is said to scale", others[i]);
    CHECK(picture_convert(&pb, f, b, 321, 181) && apart(a, b, 321 * 181 * 4) <= 3, "format %d: %d apart", others[i], apart(a, b, 321 * 181 * 4));
    drop(f);
  }
  AVFrame *rgb = av_frame_alloc();
  uint8_t px[8 * 4 * 4];
  for (int i = 0; i < 8 * 4 * 4; i++) px[i] = (uint8_t)(i * 5);
  rgb->format = AV_PIX_FMT_RGB0; rgb->width = 8; rgb->height = 4; rgb->data[0] = px; rgb->linesize[0] = 32;
  CHECK(!picture_scales(rgb->format) && picture_convert(&pb, rgb, b, 8, 4), "RGB");
  for (int i = 0; i < 32; i++) CHECK(b[i * 4] == px[i * 4 + 2] && b[i * 4 + 1] == px[i * 4 + 1] && b[i * 4 + 2] == px[i * 4], "RGB pixel %d", i);
  rgb->data[0] = NULL; av_frame_free(&rgb);
  drop(plain);
  picture_free(&pa); picture_free(&pb);
  printf("%d pictures, at most %d apart, %d wrong\n", tried, most, bad);
  return bad != 0;
}
