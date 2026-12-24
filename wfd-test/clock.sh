#!/bin/sh
set -eu
cd "$(dirname "$0")"
ffmpeg="${FFMPEG:-ffmpeg}"
"$ffmpeg" -hide_banner -loglevel warning -nostdin -y -f lavfi -i 'testsrc2=size=1280x720:rate=30' -f lavfi -i anullsrc=r=48000:cl=stereo -t 120 -c:a aac -b:a 128k -streamid 0:4113 -streamid 1:4352 -c:v libx264 -preset ultrafast -threads 6 -tune zerolatency -profile:v baseline -level:v 3.1 -pix_fmt yuv420p -x264-params 'keyint=30:min-keyint=30:scenecut=0:repeat-headers=1:aud=1:sliced-threads=0' -b:v 1850k -maxrate 1950k -bufsize 650k -muxrate 2600000 -muxdelay 0.1 -sdt_period 120 -mpegts_pmt_start_pid 256 -mpegts_start_pid 4113 -pcr_period 20 -pat_period 0.10 -f mpegts clock.tmp.ts
mv clock.tmp.ts clock.ts
