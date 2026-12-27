/*
 * Copyright 2026 The OSSys authors
 *
 * This file is part of WebDog's tests (GPL-2.0-only, as the component).
 *
 * Makes the H.264 clips that test/run.ts --media and tests/media-bench.spec.ts measure with (clips.sh beside this
 * file): a YUV4MPEG file (4:2:0, 8 bits) encoded by the build machine's libx264.so.164, as an IVF file, each frame
 * with its presentation time, which the image's ffmpeg then puts in an MP4 without decoding. The machine has the
 * library (other packages need it) but not its header, so the few fields used are read at the places they have in
 * build 164, each checked before it is trusted. Nothing of this is in the image; of the tests' fixtures, tests/media's two
 * mse-v clips (a few KiB of generated colour) were encoded by it.
 *
 *   x264enc in.y4m out.ivf <profile> [<option> <value>]...     (options as x264_param_parse takes them)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int x264_param_default_preset(void *, const char *, const char *);
int x264_param_parse(void *, const char *, const char *);
int x264_param_apply_profile(void *, const char *);
void *x264_encoder_open_164(void *);
int x264_picture_alloc(void *, int, int, int);
void x264_picture_init(void *);
int x264_encoder_encode(void *, void **, int *, void *, void *);
int x264_encoder_delayed_frames(void *);
void x264_encoder_close(void *);
static void put(FILE *out, const uint8_t *p, int size, int64_t pts)
{
	uint32_t n = (uint32_t) size;
	fwrite(&n, 4, 1, out);
	fwrite(&pts, 8, 1, out);
	fwrite(p, 1, n, out);
}
static void die(const char *m) { fprintf(stderr, "%s\n", m); exit(1); }
int main(int argc, char **argv)
{
	FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
	char line[256];
	int w = 0, h = 0, n = 0, total = 0;
	int32_t *param = calloc(1, 8192);
	uint8_t *pic = calloc(1, 4096), *po = calloc(1, 4096);
	void *enc, *nal;
	int nnal, i;
	if (!in || !out || !fgets(line, sizeof line, in)) die("files");
	for (char *p = strtok(line, " \n"); p; p = strtok(NULL, " \n")) { if (p[0] == 'W') w = atoi(p + 1); if (p[0] == 'H') h = atoi(p + 1); }
	if (x264_param_default_preset(param, "medium", NULL) < 0) die("preset");
	fprintf(stderr, "param ints: %d %d %d %d %d %d %d | %d %d csp=%d depth=%d\n", param[0], param[1], param[2], param[3], param[4], param[5], param[6], param[7], param[8], param[9], param[10]);
	if (param[9] != 2 || param[10] != 8) die("x264_param_t is not laid out as expected");
	param[7] = w; param[8] = h;
	for (i = 4; i + 1 < argc; i += 2) if (x264_param_parse(param, argv[i], argv[i + 1]) < 0) { fprintf(stderr, "%s=%s refused\n", argv[i], argv[i + 1]); exit(1); }
	if (x264_param_apply_profile(param, argv[3]) < 0) die("profile");
	enc = x264_encoder_open_164(param);
	if (!enc) die("open");
	{
		uint8_t hd[32] = { 'D', 'K', 'I', 'F', 0, 0, 32, 0, 'H', '2', '6', '4' };
		hd[12] = w & 255; hd[13] = w >> 8; hd[14] = h & 255; hd[15] = h >> 8;
		hd[16] = 30; hd[20] = 1; /* (the time base: 1/fps, set below) */
		for (i = 4; i + 1 < argc; i += 2) if (!strcmp(argv[i], "fps")) hd[16] = atoi(argv[i + 1]);
		fwrite(hd, 1, 32, out);
	}
	if (x264_picture_alloc(pic, 2, w, h) < 0) die("picture");
	{
		int32_t *img = (int32_t *) (pic + 40);
		uint8_t **plane = (uint8_t **) (pic + 64);
		fprintf(stderr, "img csp=%d planes=%d strides %d %d %d\n", img[0], img[1], img[2], img[3], img[4]);
		if (img[0] != 2 || img[1] != 3 || img[2] != w || img[3] != w / 2) die("x264_picture_t is not laid out as expected");
		for (;;) {
			int size;
			if (!fgets(line, sizeof line, in)) break;
			if (strncmp(line, "FRAME", 5)) die("y4m frame");
			if (fread(plane[0], 1, (size_t) w * h, in) != (size_t) w * h) break;
			fread(plane[1], 1, (size_t) (w / 2) * (h / 2), in);
			fread(plane[2], 1, (size_t) (w / 2) * (h / 2), in);
			*(int64_t *) (pic + 16) = n++;
			size = x264_encoder_encode(enc, &nal, &nnal, pic, po);
			if (size < 0) die("encode");
			if (size > 0) { uint8_t *p = *(uint8_t **) ((uint8_t *) nal + 24); if (p[0] || p[1]) die("x264_nal_t is not laid out as expected"); put(out, p, size, *(int64_t *) (po + 16)); total += size; }
		}
		while (x264_encoder_delayed_frames(enc) > 0) {
			int size = x264_encoder_encode(enc, &nal, &nnal, NULL, po);
			if (size < 0) die("flush");
			if (size > 0) { put(out, *(uint8_t **) ((uint8_t *) nal + 24), size, *(int64_t *) (po + 16)); total += size; }
		}
	}
	x264_encoder_close(enc);
	fclose(out);
	fprintf(stderr, "%d frames %dx%d, %d bytes\n", n, w, h, total);
	return 0;
}
