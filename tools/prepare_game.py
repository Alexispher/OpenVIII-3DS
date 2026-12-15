"""Prepare the private OpenVIII SD files from an English Remastered installation."""

import argparse
from array import array
import filecmp
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile


NATIVE_DIR = Path(__file__).resolve().parents[1]
POCKETPORT_DIR = NATIVE_DIR / "build" / "pocketport-046"
POCKETPORT_REV = "d85d71835d72b78a24a42c13633cfbfb0493b003"
ARCHIVE_ASSETS = {
    "main.zzz": {
        "layout_pc/logo/square-enix-logo.png": "square-enix-logo.png",
        "layout_pc/logo/access-games-logo.png": "access-games-logo.png",
        "layout_pc/logo/title-logo.png": "title-logo.png",
        "layout_pc/logo/title-text_en.png": "title-text_en.png",
        "layout_pc/logo/title-line.png": "title-line.png",
        "textures/squarelogo/square.lzs_0.png": "squarelegacy0.png",
        "textures/squarelogo/square.lzs_4.png": "squarelegacy4.png",
        "textures/start00.tex.png": "start00.png",
        "textures/start01.tex.png": "start01.png",
        "textures/hires/sysfld00.tex/7.png": "sysfld00.png",
        "textures/hires/sysfld01.tex/7.png": "sysfld01.png",
        "textures/icon.tex/en/2.png": "icon_en_2.png",
        "data/lang-en/menu.fi": "menu.fi",
        "data/lang-en/menu.fl": "menu.fl",
        "data/lang-en/menu.fs": "menu.fs",
        "splashscreen_dotemu.avi": "opening.avi",
        "credits.avi": "credits.avi",
    },
    "other.zzz": {"data/movies/disc00_30h.avi": "intro.avi"},
}


def read_exact(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise ValueError(f"Truncated file: {stream.name}")
    return data


def extract_assets(archive, wanted, work):
    found = {}
    with archive.open("rb") as stream:
        stream.seek(0, 2)
        length = stream.tell()
        stream.seek(0)
        count, = struct.unpack("<I", read_exact(stream, 4))
        if not 0 < count <= min(131072, (length - 4) // 17):
            raise ValueError(f"Invalid ZZZ directory count: {archive}")

        first_payload = length
        for _ in range(count):
            path_size, = struct.unpack("<I", read_exact(stream, 4))
            if not 0 < path_size <= 1024:
                raise ValueError(f"Invalid ZZZ path length: {archive}")
            name = read_exact(stream, path_size).lower().replace(b"\\", b"/")
            offset, size = struct.unpack("<QI", read_exact(stream, 12))
            if b"\0" in name or offset + size > length:
                raise ValueError(f"Invalid ZZZ member range: {archive}")
            first_payload = min(first_payload, offset)
            if name in wanted:
                if name in found or not 0 < size <= 128 * 1024 * 1024:
                    raise ValueError(f"Invalid or repeated ZZZ member: {name.decode()}")
                found[name] = offset, size

        if stream.tell() > first_payload:
            raise ValueError(f"ZZZ member overlaps the directory: {archive}")
        for name, filename in wanted.items():
            if name not in found:
                raise ValueError(f"{archive.name} is missing {name.decode()}")
            offset, remaining = found[name]
            stream.seek(offset)
            with (work / filename).open("xb") as dest:
                while remaining:
                    data = read_exact(stream, min(remaining, 1024 * 1024))
                    dest.write(data)
                    remaining -= len(data)


def encode_rgb565(frame, media):
    rgb = frame.convert("RGB").tobytes()
    pixels = array("H", ((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
                         for r, g, b in zip(rgb[::3], rgb[1::3], rgb[2::3])))
    if sys.byteorder != "little":
        pixels.byteswap()
    return media.pica_frame(pixels.tobytes())


def write_image(frame, work, target, media):
    packed = encode_rgb565(frame, media)
    if target.exists():
        if target.stat().st_size != len(packed) or target.read_bytes() != packed:
            raise ValueError(f"Existing image differs from the local source: {target}")
        return
    temporary = work / target.name
    temporary.write_bytes(packed)
    temporary.rename(target)


def prepare_logo(work, source, target, media):
    from PIL import Image, ImageOps

    with Image.open(work / source) as image:
        frame = ImageOps.pad(image.convert("RGB"), (media.WIDTH, media.HEIGHT),
                             method=Image.Resampling.LANCZOS, color="black")
    write_image(frame, work, target, media)


def prepare_press(work, target, media):
    from PIL import Image

    with Image.open(work / "title-logo.png") as logo:
        frame = logo.convert("RGBA")
    if frame.size != (1440, 1080):
        raise ValueError("Invalid English Remastered title logo")
    # The PC title uses the 1440×1080 canvas. The prompt and rule occupy its bottom area.
    for name, top in (("title-line.png", 930), ("title-text_en.png", 890)):
        with Image.open(work / name) as source:
            part = source.convert("RGBA")
            frame.alpha_composite(part, ((frame.width - part.width) // 2, top))
    frame = frame.resize((media.WIDTH, media.HEIGHT), Image.Resampling.LANCZOS)
    write_image(frame, work, target, media)


def prepare_squaresoft(work, target, media):
    from PIL import Image

    joined = Image.new("RGB", (1536, 768))
    for column in range(2):
        with Image.open(work / f"squarelegacy{4 * column}.png") as source:
            if source.size != (768, 768):
                raise ValueError("Invalid Squaresoft remaster texture part")
            joined.paste(source.convert("RGB"), (768 * column, 0))
    bounds = joined.getbbox()
    if not bounds:
        raise ValueError("The local Squaresoft texture is empty")
    logo = joined.crop(bounds)
    # The HD replacement is at three times the legacy texture resolution. The logo
    # occupies about 40 percent of the original 4:3 presentation width.
    size = (round(media.WIDTH * 0.4), round(media.WIDTH * 0.4 * logo.height / logo.width))
    logo = logo.resize(size, Image.Resampling.LANCZOS)
    frame = Image.new("RGB", (media.WIDTH, media.HEIGHT))
    frame.paste(logo, ((frame.width - logo.width) // 2, (frame.height - logo.height) // 2))
    write_image(frame, work, target, media)


def prepare_title(work, target, media):
    from PIL import Image

    with Image.open(work / "start00.png") as left, Image.open(work / "start01.png") as right:
        parts = [image.convert("RGBA") for image in (left, right)]
    if [part.size for part in parts] != [(1024, 1024), (512, 1024)]:
        raise ValueError("Unexpected Remastered title texture sizes")
    title = Image.new("RGBA", (sum(part.width for part in parts), parts[0].height))
    title.paste(parts[0], (0, 0))
    title.paste(parts[1], (parts[0].width, 0))
    bounds = title.getchannel("A").getbbox()
    if not bounds:
        raise ValueError("The Remastered title textures are empty")
    title = title.crop(bounds)
    height = round(title.height * media.WIDTH / title.width)
    if not 1 <= height <= media.HEIGHT:
        raise ValueError("The title texture aspect ratio does not fit the screen")
    title = title.resize((media.WIDTH, height), Image.Resampling.LANCZOS)
    frame = Image.new("RGB", (media.WIDTH, media.HEIGHT))
    frame.paste(title, (0, 0), title.getchannel("A"))
    write_image(frame, work, target, media)


def verify_clip(path, media, packs):
    report = packs.verify_pack(path)
    with path.open("rb") as stream:
        stream.seek(packs.HEADER.size)
        records = [packs.ENTRY.unpack(read_exact(stream, packs.ENTRY.size))
                   for _ in range(report["resources"])]
        header_id, header_offset, header_size, _, _ = records[0]
        if header_id != 1 or header_size != 16:
            raise ValueError(f"Expected a PMEDIA02 clip: {path}")
        stream.seek(header_offset)
        magic, frames, fps = struct.unpack("<8sII", read_exact(stream, header_size))
    if magic != b"PMEDIA02" or fps != media.FPS or not 1 <= frames <= media.MAX_FRAMES:
        raise ValueError(f"Invalid PMEDIA02 duration or frame rate: {path}")
    expected = [(index + 2, media.FRAME_BYTES) for index in range(frames)]
    expected.extend((media.AUDIO_ID + index, min(media.BLOCK_FRAMES, frames - start)
                     * media.PCM_FRAME_BYTES)
                    for index, start in enumerate(range(0, frames, media.BLOCK_FRAMES)))
    if [(rid, size) for rid, _, size, _, _ in records[1:]] != expected:
        raise ValueError(f"Invalid PMEDIA02 frame or audio index: {path}")
    print(f"Verified {path.name} ({frames} frames at {fps} fps)", flush=True)


def prepare_clip(source, target, work, cache, media, packs):
    if target.exists():
        verify_clip(target, media, packs)
        return
    staging = work / target.stem
    staging.mkdir()
    temporary = staging / target.name
    media.pack_clip(media.convert_streams(source, staging, cache), staging, temporary)
    verify_clip(temporary, media, packs)
    temporary.rename(target)


def stage_archive(source, target, work):
    if target.exists():
        if source.samefile(target):
            raise ValueError(f"Staged archive must be a separate copy: {target}")
        if not filecmp.cmp(source, target, shallow=False):
            raise ValueError(f"Existing archive differs from the local source: {target}")
    else:
        temporary = work / target.name
        shutil.copyfile(source, temporary)
        if not filecmp.cmp(source, temporary, shallow=False):
            raise OSError(f"Archive copy verification failed: {target}")
        temporary.rename(target)
    print(f"Verified {target.name}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path)
    parser.add_argument("--output", type=Path, default=NATIVE_DIR / "local-data/3ds/openviii")
    parser.add_argument("--cache", type=Path, default=NATIVE_DIR / ".media-cache/openviii")
    args = parser.parse_args()
    try:
        if POCKETPORT_DIR.is_dir():
            sys.path.insert(0, str(POCKETPORT_DIR))
        import pocketport

        if pocketport.__version__ != "0.4.6":
            raise RuntimeError(f"Expected PocketPort 0.4.6, found {pocketport.__version__}")
        from pocketport import resource_pack
        import convert_clip
        from prepare_credits import prepare_credits
        from prepare_title_ui import prepare_title_ui

        game = args.game_dir.resolve(strict=True)
        output = args.output.resolve()
        if output == game or game in output.parents:
            raise ValueError("The private SD staging must be outside the original installation")
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".prepare-openviii-", dir=output) as scratch:
            work = Path(scratch)
            for archive, wanted in ARCHIVE_ASSETS.items():
                extract_assets(game / archive, {name.encode(): file for name, file in wanted.items()}, work)
            prepare_logo(work, "square-enix-logo.png", output / "square.rgb565", convert_clip)
            prepare_logo(work, "access-games-logo.png", output / "access.rgb565", convert_clip)
            prepare_press(work, output / "press.rgb565", convert_clip)
            prepare_squaresoft(work, output / "squaresoft.rgb565", convert_clip)
            prepare_title(work, output / "title.rgb565", convert_clip)
            prepare_title_ui(work, output / "title-ui.t3x")
            for name in ("opening", "intro"):
                prepare_clip(work / f"{name}.avi", output / f"{name}.ppk", work,
                             args.cache.resolve(), convert_clip, resource_pack)
            prepare_credits(work / "credits.avi", output, work, args.cache.resolve())
            for archive in ARCHIVE_ASSETS:
                stage_archive(game / archive, output / archive, work)
        print(f"Private SD files prepared in {output}")
    except ModuleNotFoundError as error:
        parser.exit(1, f"{error}. Install Pillow and PocketPort 0.4.6 ({POCKETPORT_REV}).\n")
    except (OSError, RuntimeError, ValueError, struct.error, subprocess.SubprocessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
