"""Capture Apium 3D Viewer frames and encode the README showcase."""

import argparse
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from PIL import Image, ImageDraw


ROOT = Path(__file__).resolve().parent.parent
MAX_SIZE = (1440, 900)
FRAME_COUNT = 350
FRAME_MS = 100
TRANSPARENT = 255


def default_recorder():
    platform = {"win32": "windows", "darwin": "macos"}.get(sys.platform, "linux")
    suffix = ".exe" if sys.platform == "win32" else ""
    return ROOT / "out" / "build" / f"{platform}-dev" / f"apium-showcase{suffix}"


def read_frame(path):
    with Image.open(path) as frame:
        image = frame.convert("RGB")
    image.thumbnail(MAX_SIZE, Image.Resampling.LANCZOS)
    return image


def write_gif(paths, output):
    # A shared palette keeps flat UI colors stable across frames.
    samples = paths[::15]
    width, height = read_frame(paths[0]).size
    thumbnail_size = (240, round(240 * height / width))
    palette_sheet = Image.new("RGB", (thumbnail_size[0], thumbnail_size[1] * len(samples)))
    for index, path in enumerate(samples):
        thumbnail = read_frame(path).resize(thumbnail_size, Image.Resampling.LANCZOS)
        palette_sheet.paste(thumbnail, (0, index * thumbnail_size[1]))
    palette = palette_sheet.quantize(colors=TRANSPARENT)
    colors = palette.getpalette()[:3 * TRANSPARENT]
    colors.extend([0] * (3 * TRANSPARENT - len(colors)))
    palette.putpalette(colors + colors[:3])

    corners = Image.new("L", (width, height), 255)
    ImageDraw.Draw(corners).rounded_rectangle((0, 0, width - 1, height - 1), radius=9, fill=0)
    opaque_indices = list(range(TRANSPARENT)) + [0]
    frames = []
    for path in paths:
        frame = read_frame(path).quantize(palette=palette, dither=Image.Dither.NONE).point(opaque_indices)
        frame.paste(TRANSPARENT, mask=corners)
        frames.append(frame)
    frames[0].save(
        output, save_all=True, append_images=frames[1:], duration=FRAME_MS, loop=0, optimize=True,
        transparency=TRANSPARENT, background=TRANSPARENT, disposal=1,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recorder", nargs="?", type=Path, help="override the default platform recorder")
    parser.add_argument("--output", type=Path, default=ROOT / "doc" / "resource" / "showcase.gif")
    args = parser.parse_args()
    output = args.output.resolve()

    try:
        if args.recorder is None:
            print("Building the showcase recorder...", flush=True)
            subprocess.run(
                ["task", "showcase-recorder"], cwd=ROOT, check=True,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
            )
        recorder = args.recorder.resolve() if args.recorder else default_recorder()
        with TemporaryDirectory(prefix="showcase-", dir=output.parent) as work:
            work = Path(work)
            subprocess.run(
                [
                    str(recorder),
                    str(ROOT / "resources" / "example.step"),
                    str(ROOT / "resources" / "example.obj"),
                    str(work),
                ],
                check=True,
            )
            paths = [work / f"frame-{number:03}.png" for number in range(1, FRAME_COUNT + 1)]
            if len(list(work.glob("frame-*.png"))) != FRAME_COUNT or not all(path.is_file() for path in paths):
                raise RuntimeError(f"Expected {FRAME_COUNT} sequential viewer frames.")
            temporary_gif = work / "showcase.gif"
            write_gif(paths, temporary_gif)
            temporary_gif.replace(output)
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        if isinstance(error, subprocess.CalledProcessError) and error.stdout:
            print(error.stdout, file=sys.stderr, end="")
        parser.exit(1, f"Showcase rendering failed: {error}\n")
    print(f"Wrote {output}")


if __name__ == "__main__":
    main()
