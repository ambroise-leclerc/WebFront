#!/bin/bash
# Records the Life developer example and its Watches panel under Xvfb (docs/tools/LIFE_WATCHES_CAPTURE.md).
# Usage: xvfb-run -a -s "-screen 0 1200x800x24" record.sh <WebFrontLifeDeveloper> <project> <environment-url> <integrity> <output.mkv>
set -euo pipefail
app=$1 project=$2 environment=$3 integrity=$4 output=$5
# The window is 1200 x 800 and the only one on the screen; the pointer is left out.
ffmpeg -v error -y -f x11grab -draw_mouse 0 -video_size 1200x800 -framerate 25 -i "$DISPLAY" -t 45 \
    -c:v libx264 -crf 12 -preset fast "$output" &
recorder=$!
timeout 50 "$app" --port 0 "$project" "$environment" "$integrity" > "$output.log" 2>&1 &
wait "$recorder"
wait || true
