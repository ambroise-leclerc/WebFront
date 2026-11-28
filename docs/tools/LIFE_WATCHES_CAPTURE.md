# Capturing Life and its Watches panel

How `docs/images/life-watches.gif` is made: the Game of Life running in its native window with the Watches panel of the
inspectors floating beside the field, where the grid C++ last computed and the generation counter change with each
generation. The README shows it in step 5 of the Life walkthrough. The capture runs unattended on Linux, in Xvfb with
WebKitGTK, from a throwaway project that uses developer environment 1.3.0 (the first with the inspectors).

## Storyboard (13.5 seconds)

| Time | Game | Watches panel |
| --- | --- | --- |
| 0–1.5 s | Plan view, **Galaxy** pattern, generation 1 | `grid` as a block of `#` and `.`, the same three seeds; `generations` = 1 |
| 1.5–9 s | **Play** at 8 generations/s | The block follows (refreshed every 250 ms), changed rows highlighted; `generations` counts |
| 9–10.5 s | **Pause** | The block stops on the same picture as the field |
| 10.5–13.5 s | **Step ↗** twice, then hold | The block advances twice |

The plan view draws the field flat, so each cell lines up with a character of the block. The first **Step** happens
before the clip: until C++ has computed a generation, `grid` is empty.

## The capture project

[`life-watches-capture/`](life-watches-capture) holds what the project adds to the Life starter; none of it belongs to the
example:

- `capture-main.tsx`, the entry: the starter's `main.tsx`, then `capture.css` and `capture.ts`.
- `capture.css` moves the scene right by 420 px and hides the introduction, so that the panel (404 px wide, the width
  the block of 32 columns needs) covers no cell; the window keeps the example's 1200 × 800.
- `capture.ts`, the timeline: it opens **C++ state ▸ Watches** from the tab's menu of the page that hosts the interface
  (same origin), unfolds `grid` and `generations`, then clicks Step, Play, Pause, Step, Step. A failure is written over
  the page.
- `inspector-window.json`, the place of the floating window, copied to `.webfront/developer/` of the project.

## Steps

```bash
# A build with the driver and the Life developer example on WebKitGTK. Relative source paths keep the build
# directory out of the file names that the panel shows.
cmake -S . -B build-capture -DCMAKE_BUILD_TYPE=Release -DWEBFRONT_ENABLE_TESTING=ON \
  -DWEBFRONT_EMBED_WEBKITGTK=ON -DWEBFRONT_WEBTEST_FRONTEND=WebKitGTK -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$PWD/="
cmake --build build-capture --target webfront-wf WebFrontLifeDeveloper

version=1.3.0
url=https://dist.webfront.fr/developer/$version/environment.tgz
integrity=$(curl -s https://dist.webfront.fr/developer/$version/provision.json | jq -r .integrity)
work=$(mktemp -d) && project=$work/life-capture && mkdir -p "$project/ui" "$project/.webfront/developer"
curl -sfL -o "$work/environment.tgz" "$url"
curl -sfL https://dist.webfront.fr/developer/$version/life-starter.tgz | tar xz -C "$work"
cp "$work"/package/{main.tsx,style.css} docs/tools/life-watches-capture/capture.{ts,css} \
   docs/tools/life-watches-capture/capture-main.tsx "$project/ui/"
cp docs/tools/life-watches-capture/inspector-window.json "$project/.webfront/developer/"

wf() { xvfb-run -a build-capture/test/web/webfront-wf --project "$project" \
  --environment "$work/environment.tgz" --integrity "$integrity" -- "$@"; }
wf init
wf install react@19.3.1 react-dom@19.3.1
wf preview ui/capture-main.tsx      # the launch opens on this interface, terminal collapsed

xvfb-run -a -s "-screen 0 1200x800x24" docs/tools/life-watches-capture/record.sh \
  "$PWD/build-capture/examples/WebFrontLifeDeveloper" "$project" "$url" "$integrity" "$work/recording.mkv"
```

The starter is copied rather than created with `wf create life`: with a local environment archive, the driver resolves
the starter's relative URL against a place that does not hold it.

## Assemble

Find when **Play** is pressed, for instance from the brightness of the button over time:

```bash
ffmpeg -v error -i "$work/recording.mkv" -vf "fps=4,crop=60:20:460:668" "$work/play-%03d.png"
```

The button darkens while the game plays (frames 29 to 58 in the reference run, 7.25 s to 14.5 s). Start the clip
1.5 s before Play:

```bash
docs/tools/render-life-watches.py "$work/recording.mkv" --start 5.75 --duration 13.5 --width 1000
```

The reference GIF is 1000 px wide, 12 frames per second, about 2 MiB. Check that the block's characters stay readable
and that the panel shows no absolute path before committing it.
