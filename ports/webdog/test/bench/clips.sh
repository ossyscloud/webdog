#!/bin/bash
# The clips that WebDog's video is measured with (test/run.ts --media, tests/media-bench.spec.ts), made into
# .cache/media-bench, never into the tree: run from the checkout, in the build environment. Nothing is fetched: the
# pictures are the image's own ffmpeg's generated sources (mandelbrot: motion and detail, as a flat test pattern
# decodes far faster than a film), the H.264 encoder the build machine's libx264 (x264enc.c beside this file), and
# the image's ffmpeg puts the stream in an MP4 without decoding.
#
#   r-h264-360.mp4, -480, -720, -1080   High profile, B-frames, 30 a second, about 1, 2.5, 5 and 8 Mbit/s (two passes)
#   r-h264-720p60.mp4                   the same at 60 a second, 7.5 Mbit/s
#   r-h264-360-main.mp4, -360-base.mp4  Main and Constrained Baseline at 640 by 360, 1 Mbit/s
#   mpeg4-720.mp4, mpeg4-1080.mp4       MPEG-4 Part 2 of the same pictures, by the image's own encoder
#   f-h264-360.mp4, -720, -1080         those r-h264 clips as fragments of two seconds, and f-aac.mp4, 30 s of a tone
#                                       likewise: for a MediaSource (run.ts --media f-h264-720.mp4 --mse --repeat 6 --sound f-aac.mp4)
set -eu
M="$PWD/.cache/media-bench"
here="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$M"
gcc -O1 -w "$here/x264enc.c" -o "$M/x264enc" -l:libx264.so.164
f() { node packages/cli/src/main.ts run --mount "$M:/m" /usr/bin/ffmpeg -hide_banner -loglevel error -y "$@"; }
enc() { # name source profile fps kbit
  local name=$1 src=$2 prof=$3 fps=$4 br=$5 pass
  for pass in 1 2; do
    "$M/x264enc" "$src" "$M/$name.ivf" "$prof" fps "$fps" keyint $((fps * 2)) bitrate "$br" vbv-maxrate $((br * 3 / 2)) vbv-bufsize $((br * 2)) \
      pass $pass stats "$M/$name.stats" 2>&1 | tail -1
  done
  f -i "/m/$name.ivf" -c copy -movflags +faststart "/m/$name.mp4"
  rm -f "$M/$name.ivf" "$M/$name.stats"*
}
for s in 640x360:360:30:1000 854x480:480:30:2500 1280x720:720:30:5000 1920x1080:1080:30:8000 1280x720:720p60:60:7500; do
  IFS=: read -r wh n fps br <<< "$s"
  (
    f -f lavfi -i "mandelbrot=s=$wh:r=$fps" -t 5 -pix_fmt yuv420p -f yuv4mpegpipe "/m/m$n.y4m"
    enc "r-h264-$n" "$M/m$n.y4m" high "$fps" "$br"
    if [ "$n" = 360 ]; then enc r-h264-360-main "$M/m$n.y4m" main 30 1000; enc r-h264-360-base "$M/m$n.y4m" baseline 30 1000; fi
    if [ "$n" = 720 ] || [ "$n" = 1080 ]; then f -i "/m/m$n.y4m" -c:v mpeg4 -b:v $((br * 3 / 2))k -movflags +faststart "/m/mpeg4-$n.mp4"; fi
    rm -f "$M/m$n.y4m"
  ) &
done
wait
for n in 360 720 1080; do f -i "/m/r-h264-$n.mp4" -c copy -movflags frag_keyframe+empty_moov+default_base_moof "/m/f-h264-$n.mp4" < /dev/null; done
f -f lavfi -i "sine=f=440:r=44100:d=30" -c:a aac -b:a 128k -ac 2 -movflags empty_moov+default_base_moof+frag_keyframe -frag_duration 2000000 /m/f-aac.mp4 < /dev/null
ls -l "$M"/*.mp4
