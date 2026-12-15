"""Prepare the native title labels and cursor from the installed UI atlases."""

# Derived from OpenVIII's Font.cs, TDW.cs, Icons.cs and Archive/Compression/LZSS.cs.
# Copyright (c) 2019 OpenVIII team. MIT license in ../vendor/OpenVIII-LICENSE.

import os
from pathlib import Path
import shutil
import struct
import subprocess


def decompress_lzss(src, expected):
    ring = bytearray(4096)
    write = 4096 - 18
    out = bytearray()
    cursor = 0
    while cursor < len(src):
        flags = src[cursor]
        cursor += 1
        for bit in range(8):
            if cursor == len(src):
                break
            if flags & (1 << bit):
                values = src[cursor:cursor + 1]
                cursor += 1
            else:
                if len(src) - cursor < 2:
                    raise ValueError("Truncated menu LZSS match")
                lo, hi = src[cursor:cursor + 2]
                cursor += 2
                first = lo | ((hi & 240) << 4)
                values = (ring[(first + i) & 4095] for i in range((hi & 15) + 3))
            for value in values:
                if len(out) == expected:
                    raise ValueError("Menu LZSS exceeded the indexed output length")
                out.append(value)
                ring[write] = value
                write = (write + 1) & 4095
    if len(out) != expected:
        raise ValueError("Menu LZSS output length did not match its index")
    return out


def menu_members(work):
    names = (work / "menu.fl").read_text(encoding="ascii").splitlines()
    index = list(struct.iter_unpack("<III", (work / "menu.fi").read_bytes()))
    if len(names) != len(index):
        raise ValueError("English menu index length mismatch")
    payload = (work / "menu.fs").read_bytes()
    found = {}
    for name, (size, offset, codec) in zip(names, index):
        basename = name.lower().replace("\\", "/").rsplit("/", 1)[-1]
        if basename not in {"icon.sp1", "sysfnt.tdw"}:
            continue
        if basename in found or codec != 1 or not 1 <= size <= 65536 or offset + 4 > len(payload):
            raise ValueError(f"Invalid English menu resource: {basename}")
        packed, = struct.unpack_from("<I", payload, offset)
        if offset + 4 + packed > len(payload):
            raise ValueError(f"Truncated English menu resource: {basename}")
        found[basename] = decompress_lzss(payload[offset + 4:offset + 4 + packed], size)
    if len(found) != 2:
        raise ValueError("English menu font or cursor metadata is missing")
    return found["sysfnt.tdw"], found["icon.sp1"]


def write_label(text, destination, atlas, widths):
    from PIL import Image

    # OpenVIII's European code page maps the unaccented alphabet contiguously.
    alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
    indices = [0 if letter == " " else alphabet.index(letter) + 0x45 - 0x20 for letter in text]
    image = Image.new("RGBA", (sum(widths[i] for i in indices) * 8, 96))
    x = 0
    for i in indices:
        source_x, source_y = (i % 21) * 96, (i // 21) * 96
        width = widths[i] * 8
        if width:
            image.paste(atlas.crop((source_x, source_y, source_x + width, source_y + 96)), (x, 0))
        x += width
    image.resize((image.width // 4, image.height // 4), Image.Resampling.LANCZOS).save(destination)


def prepare_title_ui(work, target):
    from PIL import Image

    tdw, sp1 = menu_members(work)
    first, end = struct.unpack_from("<II", tdw)
    if not 8 <= first < end <= len(tdw):
        raise ValueError("Invalid title font metrics")
    widths = [nibble for byte in tdw[first:end] for nibble in (byte & 15, byte >> 4)]
    if len(widths) < 0x7a - 0x20 + 1:
        raise ValueError("Truncated title font metrics")

    atlas = Image.new("RGBA", (2048, 1024))
    for column in range(2):
        with Image.open(work / f"sysfld{column:02}.png") as source:
            if source.size != (1024, 1024):
                raise ValueError("Invalid HD title font atlas size")
            atlas.paste(source.convert("RGBA"), (column * 1024, 0))

    seek, count = struct.unpack_from("<HH", sp1, 4)
    if count != 1 or seek + 8 > len(sp1):
        raise ValueError("Invalid SP1 menu cursor")
    x, y, _, _, wide, _, tall, _ = struct.unpack_from("<8B", sp1, seek)
    with Image.open(work / "icon_en_2.png") as source:
        if source.size != (2048, 2048) or not wide or not tall:
            raise ValueError("Invalid HD menu icon atlas")
        cursor = source.convert("RGBA").crop((x * 8, y * 8, (x + wide) * 8, (y + tall) * 8))
        bounds = cursor.getchannel("A").getbbox()
        if not bounds:
            raise ValueError("The original menu cursor is empty")
        cursor = cursor.crop(bounds)
        cursor.resize((round(cursor.width / 4), round(cursor.height / 4)), Image.Resampling.LANCZOS).save(
            work / "cursor.png")

    labels = (("New Game", "new-game.png"), ("Continue", "continue.png"), ("Credits", "credits-label.png"))
    for text, filename in labels:
        write_label(text, work / filename, atlas, widths)

    fallback = Path(os.environ.get("DEVKITPRO", "/opt/devkitpro")) / "tools/bin/tex3ds"
    if os.name == "nt":
        fallback = fallback.with_suffix(".exe")
        if not fallback.is_file():
            fallback = Path("C:/devkitPro/tools/bin/tex3ds.exe")
    tool = shutil.which("tex3ds") or (str(fallback) if fallback.is_file() else None)
    if not tool:
        raise FileNotFoundError("The devkitPro tex3ds tool is required for the title atlas")
    temp = work / target.name
    subprocess.run([tool, "--atlas", "--format", "rgba8", "--compress", "none", "--output", str(temp),
                    "new-game.png", "continue.png", "credits-label.png", "cursor.png"], cwd=work,
                   check=True)
    if target.exists():
        if target.read_bytes() != temp.read_bytes():
            raise ValueError(f"Existing texture differs from the local title UI: {target}")
    else:
        temp.rename(target)
