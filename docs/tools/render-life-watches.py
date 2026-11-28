#!/usr/bin/env python3
"""Turn a screen recording of Life and its Watches panel into the README's GIF (requires ffmpeg).

The recording shows the Life developer example in its native window with the inspector's Watches panel beside the
field: the grid C++ last computed follows the game generation by generation. Record it as
`docs/tools/LIFE_WATCHES_CAPTURE.md` describes, then:

    docs/tools/render-life-watches.py recording.mkv --start 5.75 --duration 13.5

The script trims the recording, scales it to `--width`, keeps `--fps` frames per second and encodes the GIF with one
palette computed over the whole clip, so the unchanged pixels (window chrome, text) stay stable between frames. The
output is docs/images/life-watches.gif unless `--output` names another file.
"""
import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('recording', type=Path, help='the screen recording (webm, mp4, mkv...)')
    parser.add_argument('--start', type=float, default=0.0, help='seconds skipped at the start of the recording')
    parser.add_argument('--duration', type=float, default=13.5, help='seconds kept (default: 13.5)')
    parser.add_argument('--crop', help='region kept before scaling, as ffmpeg crop: W:H:X:Y (default: everything)')
    parser.add_argument('--width', type=int, default=1000, help='width of the GIF in pixels (default: 1000)')
    parser.add_argument('--fps', type=int, default=12, help='frames per second of the GIF (default: 12)')
    parser.add_argument('--colors', type=int, default=192, help='size of the shared palette (default: 192)')
    parser.add_argument('--output', type=Path, default=ROOT / 'docs/images/life-watches.gif')
    args = parser.parse_args()
    if not shutil.which('ffmpeg'):
        parser.error('ffmpeg is required')
    if not args.recording.is_file():
        parser.error(f'{args.recording}: no such file')

    # Each frame is resized from the source, never from a previous GIF frame; Lanczos keeps the 1-pixel grid lines.
    steps = ([f'crop={args.crop}'] if args.crop else []) + [f'fps={args.fps}', f'scale={args.width}:-2:flags=lanczos']
    clip = ['-ss', str(args.start), '-t', str(args.duration), '-i', str(args.recording)]
    with tempfile.TemporaryDirectory() as scratch:
        palette = Path(scratch) / 'palette.png'
        # stats_mode=full: the palette covers the whole clip, not only the frames that change most.
        subprocess.run(['ffmpeg', '-v', 'error', '-y', *clip, '-vf',
                        ','.join(steps + [f'palettegen=max_colors={args.colors}:stats_mode=full']), str(palette)],
                       check=True)
        # No dithering: the cells and the text keep flat colours, and the GIF stays small.
        subprocess.run(['ffmpeg', '-v', 'error', '-y', *clip, '-i', str(palette), '-lavfi',
                        ','.join(steps) + ' [frames]; [frames][1:v] paletteuse=dither=none:diff_mode=rectangle',
                        '-loop', '0', str(args.output)],
                       check=True)
    size = args.output.stat().st_size
    print(f'{args.output}: {args.duration:g} s at {args.fps} fps, {args.width} px wide, {size / 1024:.0f} KiB')


if __name__ == '__main__':
    main()
