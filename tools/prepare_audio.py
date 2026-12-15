"""Stage menu sounds and infirmary music from the local Remastered archives."""

import argparse
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from prepare_game import NATIVE_DIR, extract_assets, read_exact


def write_track(path, rate, pcm, loop=False):
    frames, tail = divmod(len(pcm), 4)
    if tail or not frames or len(pcm) > 4 * 1024 * 1024:
        raise ValueError(f"Invalid stereo PCM size for {path.name}")
    header = struct.pack("<8sIII", b"OVAUDIO1", rate, frames, frames if loop else 0)
    data = header + pcm
    if path.exists() and path.read_bytes() == data:
        return
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as stage:
        stage.write(data)
    os.replace(stage.name, path)


def music_track(path, output):
    rate = None
    pcm = None
    loop = None
    with path.open("rb") as stream:
        magic, length, kind = struct.unpack("<4sI4s", read_exact(stream, 12))
        if magic != b"RIFF" or kind != b"WAVE" or length + 8 != path.stat().st_size:
            raise ValueError("Invalid infirmary WAVE header")
        while stream.tell() < length + 8:
            tag, size = struct.unpack("<4sI", read_exact(stream, 8))
            if size > length + 8 - stream.tell():
                raise ValueError("Truncated infirmary WAVE chunk")
            payload = read_exact(stream, size)
            if size & 1:
                read_exact(stream, 1)
            if tag == b"fmt ":
                codec, channels, rate, _, align, bits = struct.unpack_from("<HHIIHH", payload)
                if (codec, channels, align, bits) != (1, 2, 4, 16):
                    raise ValueError("Unsupported infirmary music encoding")
            elif tag == b"data":
                pcm = payload
            elif tag == b"smpl" and size >= 60:
                loop = struct.unpack_from("<III", payload, 40)  # type, start, inclusive end
    if pcm is None or rate is None or loop != (0, 0, len(pcm) // 4 - 1):
        raise ValueError("Infirmary music has an unsupported loop")
    write_track(output, rate, pcm, loop=True)


def menu_effects(fmt_path, dat_path, output):
    # Follows Core/AV/Sound/Entry.cs: the public OpenVIII ID indexes nonempty entries.
    wanted = {0: "menu-move.pcm", 28: "menu-confirm.pcm"}
    with fmt_path.open("rb") as fmt, dat_path.open("rb") as dat:
        count, = struct.unpack("<I", read_exact(fmt, 4))
        read_exact(fmt, 36)
        index = 0
        for _ in range(count):
            size, = struct.unpack("<I", read_exact(fmt, 4))
            if not size:
                read_exact(fmt, 34)
                continue
            offset, = struct.unpack("<I", read_exact(fmt, 4))
            read_exact(fmt, 12)
            wave_format = read_exact(fmt, 50)
            name = wanted.get(index)
            index += 1
            if name is None:
                continue
            if size > 4 * 1024 * 1024 or offset + size > dat_path.stat().st_size:
                raise ValueError(f"Invalid audio.dat range for effect {index - 1}")
            dat.seek(offset)
            riff = struct.pack("<4sI4s4sI", b"RIFF", size + 70, b"WAVE", b"fmt ", 50)
            riff += wave_format + struct.pack("<4sI", b"data", size) + read_exact(dat, size)
            pcm = subprocess.run([
                "ffmpeg", "-nostdin", "-v", "error", "-f", "wav", "-i", "pipe:0", "-ac", "2",
                "-ar", "44100", "-f", "s16le", "pipe:1",
            ], input=riff, capture_output=True, check=True).stdout
            write_track(output / name, 44100, pcm)
            if index > max(wanted):
                return
    raise ValueError("Required menu effect is absent from audio.fmt")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path)
    parser.add_argument("--output", type=Path, default=NATIVE_DIR / "local-data/3ds/openviii")
    args = parser.parse_args()
    game = args.game_dir.resolve(strict=True)
    out = args.output.resolve()
    if out == game or game in out.parents:
        parser.error("The private SD staging must be outside the original installation")
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".prepare-audio-", dir=out) as temp:
        work = Path(temp)
        extract_assets(game / "other.zzz", {
            b"data/sound/audio.fmt": "audio.fmt", b"data/sound/audio.dat": "audio.dat",
            b"data/music/stream/038-soyo.wav": "038-soyo.wav",
        }, work)
        music_track(work / "038-soyo.wav", out / "infirmary.pcm")
        menu_effects(work / "audio.fmt", work / "audio.dat", out)


if __name__ == "__main__":
    main()
