# Clips for WebDog's media tests

Tiny clips made for the tests (`ports/webdog/test/pages/media.html`, served by `ports/webdog/test/run.ts` at `/media/`, and
`tests/webdog.spec.ts`), by the image's own `/usr/bin/ffmpeg` (the `ossys-lgpl` component's FFmpeg 9.1) from its generated sources:
nothing in them was fetched or recorded. They are made so, in the dev container, from the checkout:

```sh
M=$PWD/components/webdog/tests/media
f() { node packages/cli/src/main.ts run --mount "$M:/m" /usr/bin/ffmpeg -hide_banner -loglevel error -y "$@"; }
# 64 by 48, 3 s at 10 frames a second, its hue turning 120 degrees a second (red, green, blue), and a 440 Hz tone
f -f lavfi -i "color=c=red:s=64x48:r=10:d=3,hue=h=t*120" -f lavfi -i "sine=f=440:r=22050:d=3" \
  -c:v mpeg4 -q:v 5 -c:a aac -b:a 24k -ac 1 -movflags +faststart /m/clip.mp4
# 2 s, no sound, its index (moov) at the end of the file
f -f lavfi -i "color=c=blue:s=64x48:r=10:d=2,hue=h=t*120" -c:v mpeg4 -q:v 5 /m/late.mp4
f -f lavfi -i "color=c=green:s=64x48:r=10:d=2" -c:v mpeg4 -q:v 5 /m/clip.mkv
# pictures for 1.2 s, sound for the first 0.4 s of them
f -f lavfi -i "color=c=red:s=64x48:r=10:d=1.2,hue=h=t*120" -f lavfi -i "sine=f=440:r=22050:d=0.4" \
  -c:v mpeg4 -q:v 5 -c:a aac -b:a 16k -ac 1 -movflags +faststart /m/tail.mp4
# 1 s of a 440 Hz tone: WAV, Ogg Vorbis, WebM Opus
f -f lavfi -i "sine=f=440:r=22050:d=1" -c:a pcm_s16le /m/tone.wav
f -f lavfi -i "sine=f=440:r=22050:d=1" -c:a libvorbis -q:a 0 /m/tone.ogg
f -f lavfi -i "sine=f=440:r=48000:d=1" -c:a opus -strict -2 -b:a 24k /m/tone.webm
```

The two AV1 clips (`av1.webm`, `av1.mp4`: 64 by 48, 2 s at 10 frames a second, the hue turning as above, no sound) need an
AV1 encoder, which neither the image nor WebDog has: they were made with libaom 3.15.3's `aomenc` built for the build
machine in `.cache` for the purpose (`cmake -DAOM_TARGET_CPU=generic -DCONFIG_AV1_DECODER=0`, then `ninja aomenc`; it is
not kept), and put in their containers by the image's ffmpeg without decoding:

```sh
f -f lavfi -i "color=c=red:s=64x48:r=10:d=2,hue=h=t*120" -pix_fmt yuv420p -f yuv4mpegpipe /m/src.y4m
aomenc --ivf --cpu-used=8 --end-usage=q --cq-level=40 --kf-max-dist=10 -o "$M/av1.ivf" "$M/src.y4m"
f -i /m/av1.ivf -c copy /m/av1.webm
f -i /m/av1.ivf -c copy -movflags +faststart /m/av1.mp4
```

The three clips for Media Source Extensions (`ports/webdog/test/pages/mse.html` and `msequota.html`, and
`tests/webdog.spec.ts`) are MP4s of fragments, each fragment a second: `mse-v.mp4` (3386 bytes: H.264 High with B-frames,
64 by 48, 4 s at 10 frames a second, a key frame each second, the hue turning 90 degrees a second), `mse-v2.mp4` (2897
bytes: the same in H.264 Baseline at 32 by 24, for a change of size in the middle of a stream) and `mse-a.mp4` (8503
bytes: AAC, 4 s of a 440 Hz tone). The image has no H.264 encoder, so the two video clips were encoded by the build
machine's libx264 through `ports/webdog/test/bench/x264enc.c` (as the measuring clips are), from pictures the image's
ffmpeg generated, and put in their containers by it without decoding:

```sh
gcc -O1 -w components/webdog/ports/webdog/test/bench/x264enc.c -o "$M/x264enc" -l:libx264.so.164
f -f lavfi -i "color=c=red:s=64x48:r=10:d=4,hue=h=t*90" -pix_fmt yuv420p -f yuv4mpegpipe /m/v.y4m
f -f lavfi -i "color=c=red:s=32x24:r=10:d=4,hue=h=t*90" -pix_fmt yuv420p -f yuv4mpegpipe /m/v2.y4m
"$M/x264enc" "$M/v.y4m" "$M/v.ivf" high fps 10 keyint 10 min-keyint 10 scenecut 0 bframes 2 qp 30
"$M/x264enc" "$M/v2.y4m" "$M/v2.ivf" baseline fps 10 keyint 10 min-keyint 10 scenecut 0 qp 30
f -i /m/v.ivf -c copy -movflags frag_keyframe+empty_moov+default_base_moof /m/mse-v.mp4
f -i /m/v2.ivf -c copy -movflags frag_keyframe+empty_moov+default_base_moof /m/mse-v2.mp4
f -f lavfi -i "sine=f=440:r=22050:d=4" -c:a aac -b:a 16k -ac 1 \
  -movflags empty_moov+default_base_moof+frag_keyframe -frag_duration 1000000 /m/mse-a.mp4
```

They are WebDog's tests' own, under the component's licence (GPL-2.0-only), as its other test files are.

The larger clips that playing is measured with (`ports/webdog/test/run.ts --media`, `tests/media-bench.spec.ts`) are
not here: `ports/webdog/test/bench/clips.sh` makes them into `.cache/media-bench`, from the image's ffmpeg's generated
pictures and the build machine's libx264.
