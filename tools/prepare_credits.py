"""Split the installed Remastered credits playback at whole-frame boundaries."""

import json
from pathlib import Path
import struct

from pocketport.recipes import run_recipe
from pocketport.resource_pack import build_pack, verify_pack, ENTRY, HEADER


WIDTH, HEIGHT, FPS, RATE = 320, 240, 15, 48000
FRAME_BYTES = WIDTH * HEIGHT * 2
PCM_FRAME_BYTES = RATE // FPS * 4
BLOCK_FRAMES = 6
SEGMENT_FRAMES = 2250
SEGMENT_COUNT = 3
AUDIO_ID = 4096


def convert_streams(source, work, cache):
    base = ["-nostdin", "-v", "error", "-i", "{in:source}"]
    scale = ("scale=w='max(2,trunc(min(320,240*dar)/2)*2)'"
             ":h='max(2,trunc(min(240,320/dar)/2)*2)',setsar=1")
    steps = [
        ("video", "credits.rgb565", ["-map", "0:V:0", "-an", "-filter_threads", "1",
         "-vf", f"fps={FPS}:start_time=0,{scale},pad=320:240:(ow-iw)/2:(oh-ih)/2",
         "-threads:v", "1", "-pix_fmt", "rgb565le", "-f", "rawvideo"]),
        ("audio", "credits.pcm", ["-map", "0:a:0", "-vn", "-af",
         f"aresample={RATE}:async=1:first_pts=0", "-ac", "2", "-f", "s16le"]),
    ]
    recipe = work / "credits-recipe.json"
    recipe.write_text(json.dumps({"environment_id": "openviii-credits-v1", "steps": [
        {"id": key, "tool": "ffmpeg", "timeout": 600,
         "inputs": {"source": "source:" + source.name}, "outputs": {key: name},
         "args": base + args + ["{out:" + key + "}"]}
        for key, name, args in steps
    ]}), encoding="utf-8")
    report = run_recipe(recipe, source.parent, cache, trusted=True)
    return {key: Path(path) for step in report["steps"] for key, path in step["outputs"].items()}


def verify_credits_part(path):
    verified = verify_pack(path)
    with path.open("rb") as file:
        file.seek(HEADER.size)
        records = [ENTRY.unpack(file.read(ENTRY.size)) for _ in range(verified["resources"])]
        rid, offset, size, _, _ = records[0]
        if (rid, size) != (1, 16):
            raise ValueError(f"Invalid credits header record: {path.name}")
        file.seek(offset)
        magic, frames, fps = struct.unpack("<8sII", file.read(16))
    if magic != b"PMEDIA02" or fps != FPS or not 1 <= frames <= SEGMENT_FRAMES:
        raise ValueError(f"Invalid credits header: {path.name}")
    expected = [(frame + 2, FRAME_BYTES) for frame in range(frames)]
    expected.extend((AUDIO_ID + block, min(BLOCK_FRAMES, frames - first) * PCM_FRAME_BYTES)
                    for block, first in enumerate(range(0, frames, BLOCK_FRAMES)))
    if [(rid, size) for rid, _, size, _, _ in records[1:]] != expected:
        raise ValueError(f"Invalid credits resource layout: {path.name}")
    return frames


def frame_converter():
    """Use vectorized copies when NumPy is present and retain the portable converter."""
    try:
        import numpy as np
    except ImportError:
        from convert_clip import pica_frame
        return pica_frame

    morton_y = [((i & 2) >> 1) | ((i & 8) >> 2) | ((i & 32) >> 3) for i in range(64)]
    morton_x = [(i & 1) | ((i & 4) >> 1) | ((i & 16) >> 2) for i in range(64)]
    offsets = np.array(morton_y) * WIDTH + morton_x
    starts = np.arange(0, HEIGHT, 8)[:, None] * WIDTH + np.arange(0, WIDTH, 8)
    indices = (starts[:, :, None] + offsets).ravel()

    def encode(frame):
        return np.frombuffer(frame, dtype="<u2")[indices].tobytes()

    return encode


def pack_part(video, audio, frames, directory, target, encode, last_frame):
    entries = []

    def add(rid, data):
        name = f"{rid:05}.bin"
        (directory / name).write_bytes(data)
        entries.append({"id": rid, "path": name})

    add(1, struct.pack("<8sII", b"PMEDIA02", frames, FPS))
    for i in range(frames):
        frame = video.read(FRAME_BYTES)
        if frame:
            if len(frame) != FRAME_BYTES:
                raise ValueError("Credits video has a truncated frame")
            last_frame = encode(frame)
        if last_frame is None:
            raise ValueError("Credits video has no frames")
        add(i + 2, last_frame)

    for block, first in enumerate(range(0, frames, BLOCK_FRAMES)):
        size = min(BLOCK_FRAMES, frames - first) * PCM_FRAME_BYTES
        add(AUDIO_ID + block, audio.read(size).ljust(size, b"\0"))
    manifest = directory / "credits-pack.json"
    manifest.write_text(json.dumps({"resources": entries}), encoding="utf-8")
    build_pack(manifest, target)
    return last_frame


def prepare_credits(source, target_dir, work, cache):
    from tempfile import TemporaryDirectory

    targets = [target_dir / f"credits-{part:02}.ppk" for part in range(1, SEGMENT_COUNT + 1)]
    streams = convert_streams(source, work, cache)
    video_frames, video_tail = divmod(streams["video"].stat().st_size, FRAME_BYTES)
    audio_samples, audio_tail = divmod(streams["audio"].stat().st_size, 4)
    audio_frames = (audio_samples + RATE // FPS - 1) // (RATE // FPS)
    if video_tail or audio_tail or not video_frames or abs(video_frames - audio_frames) > 2:
        raise ValueError("Credits video and PCM durations differ by more than two frames")
    total_frames = max(video_frames, audio_frames)
    if not SEGMENT_FRAMES * (SEGMENT_COUNT - 1) < total_frames <= SEGMENT_FRAMES * SEGMENT_COUNT:
        raise ValueError(f"The installed credits do not match the expected length: {total_frames} frames")

    encode = frame_converter()
    last_frame = None
    with streams["video"].open("rb") as video, streams["audio"].open("rb") as audio:
        for part, target in enumerate(targets):
            frames = min(SEGMENT_FRAMES, total_frames - part * SEGMENT_FRAMES)
            if target.exists():
                if verify_credits_part(target) != frames:
                    raise ValueError(f"Staged {target.name} has the wrong duration")
                checked_frame = min(video_frames, (part + 1) * SEGMENT_FRAMES) - 1
                video.seek(checked_frame * FRAME_BYTES)
                last_frame = encode(video.read(FRAME_BYTES))
                audio.seek(min(audio_samples * 4, (part + 1) * SEGMENT_FRAMES * PCM_FRAME_BYTES))
                continue
            with TemporaryDirectory(prefix="credits-part-", dir=work) as temp:
                directory = Path(temp)
                temporary = directory / target.name
                last_frame = pack_part(video, audio, frames, directory, temporary, encode, last_frame)
                if verify_credits_part(temporary) != frames:
                    raise ValueError(f"Converted {target.name} has the wrong duration")
                temporary.rename(target)
            print(f"Prepared {target.name} ({frames} frames)", flush=True)

    print(f"Credits source decoded to {video_frames} video frames at {FPS} fps and "
          f"{audio_samples} stereo samples at {RATE} Hz. Staged {total_frames} frames.", flush=True)
