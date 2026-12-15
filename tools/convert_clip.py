"""Convert a local video to a Pocket Media resource pack on the PC."""

import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from pocketport.recipes import run_recipe
from pocketport.resource_pack import build_pack

WIDTH, HEIGHT = 320, 240
FPS, SAMPLE_RATE = 15, 48000
FRAME_BYTES = WIDTH * HEIGHT * 2
PCM_FRAME_BYTES = SAMPLE_RATE // FPS * 4
BLOCK_FRAMES = 6
MAX_FRAMES = 3509
AUDIO_ID = 4096


def convert_streams(source, staging, cache):
    probe = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "a:0",
         "-show_entries", "stream=index", "-of", "csv=p=0", str(source)],
        check=True, capture_output=True, text=True,
    )
    scale = (
        "scale=w='max(2,trunc(min(320,240*dar)/2)*2)'"
        ":h='max(2,trunc(min(240,320/dar)/2)*2)',setsar=1"
    )
    common = ["-nostdin", "-v", "error", "-i", "{in:clip}"]
    steps = [{
        "id": "video", "tool": "ffmpeg", "timeout": 600,
        "inputs": {"clip": "source:" + source.name},
        "outputs": {"video": "video.rgb565"},
        "args": common + [
            "-map", "0:V:0", "-an", "-filter_threads", "1",
            "-vf", f"fps={FPS}:start_time=0,{scale},pad=320:240:(ow-iw)/2:(oh-ih)/2",
            "-frames:v", str(MAX_FRAMES + 1), "-threads:v", "1",
            "-pix_fmt", "rgb565le", "-f", "rawvideo", "{out:video}",
        ],
    }]
    if probe.stdout.strip():
        steps.append({
            "id": "audio", "tool": "ffmpeg", "timeout": 600,
            "inputs": {"clip": "source:" + source.name},
            "outputs": {"audio": "audio.pcm"},
            "args": common + [
                "-map", "0:a:0", "-vn", "-af", "aresample=async=1:first_pts=0",
                "-t", str((MAX_FRAMES + FPS - 1) // FPS), "-ac", "2",
                "-ar", str(SAMPLE_RATE), "-f", "s16le", "{out:audio}",
            ],
        })
    recipe = staging / "recipe.json"
    recipe.write_text(
        json.dumps({"environment_id": "openviii-media-v2", "steps": steps}),
        encoding="utf-8",
    )
    report = run_recipe(recipe, source.parent, cache, trusted=True)
    result = {}
    for step in report["steps"]:
        print(f'{step["id"]}: {step["status"]}', flush=True)
        result.update({name: Path(path) for name, path in step["outputs"].items()})
    return result


def pica_frame(linear):
    """Store top-down 8x8 tiles with 2x2 pixel pairs in Morton order."""
    tiled = bytearray(FRAME_BYTES)
    pairs = []
    for position in range(0, 64, 2):
        x = ((position & 4) >> 1) | ((position & 16) >> 2)
        y = ((position & 2) >> 1) | ((position & 8) >> 2) | ((position & 32) >> 3)
        pairs.append(y * WIDTH * 2 + x * 2)

    dst = 0
    for y in range(0, HEIGHT, 8):
        for x in range(0, WIDTH, 8):
            tile = (y * WIDTH + x) * 2
            for offset in pairs:
                src = tile + offset
                tiled[dst:dst + 4] = linear[src:src + 4]
                dst += 4
    return tiled


def pack_clip(streams, staging, output):
    frame_count, tail = divmod(streams["video"].stat().st_size, FRAME_BYTES)
    if tail or not 1 <= frame_count <= MAX_FRAMES:
        raise ValueError(f"Expected 1 to {MAX_FRAMES} full frames at {FPS} fps")

    resources = []

    def write(id, data):
        filename = f"{id:05}.bin"
        (staging / filename).write_bytes(data)
        resources.append({"id": id, "path": filename})

    write(1, struct.pack("<8sII", b"PMEDIA02", frame_count, FPS))
    with streams["video"].open("rb") as video:
        for frame in range(frame_count):
            write(frame + 2, pica_frame(video.read(FRAME_BYTES)))

    audio_path = streams.get("audio")
    with (audio_path or Path(os.devnull)).open("rb") as audio:
        for block, start in enumerate(range(0, frame_count, BLOCK_FRAMES)):
            size = min(BLOCK_FRAMES, frame_count - start) * PCM_FRAME_BYTES
            write(AUDIO_ID + block, audio.read(size).ljust(size, b"\0"))

    manifest = staging / "pack.json"
    manifest.write_text(json.dumps({"resources": resources}), encoding="utf-8")
    output.parent.mkdir(parents=True, exist_ok=True)
    build_pack(manifest, output)
    print(f"{output}  ({frame_count / FPS:.2f} s, {output.stat().st_size:,} bytes)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument(
        "--cache", type=Path, default=Path(tempfile.gettempdir()) / "pocket-media-cache",
    )
    args = parser.parse_args()
    try:
        source = args.source.resolve(strict=True)
        if args.output.exists():
            raise FileExistsError(args.output)
        with tempfile.TemporaryDirectory(prefix="pocket-media-") as work:
            staging = Path(work)
            streams = convert_streams(source, staging, args.cache)
            pack_clip(streams, staging, args.output.resolve())
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
