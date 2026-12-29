#!/usr/bin/env python3
"""Generate GoodBoy's original pixel artwork, Windows ICOs and SDL icon data.

Run with Python 3; no third-party packages are needed. The generated assets
are checked in so normal CMake builds never require Python.
"""
from pathlib import Path
import struct
import zlib

OUT = Path(__file__).resolve().parent
SRC = OUT.parent.parent / "src"
TRANSPARENT = (0, 0, 0, 0)


def color(hex_rgb):
    return (*bytes.fromhex(hex_rgb), 255)


def canvas(size):
    return [[TRANSPARENT for _ in range(size)] for _ in range(size)]


def rect(image, x0, y0, x1, y1, value):
    for y in range(y0, y1):
        for x in range(x0, x1):
            image[y][x] = value


def stamp(image, x, y, rows, ink):
    for dy, row in enumerate(rows):
        for dx, symbol in enumerate(row):
            if symbol != ".":
                image[y + dy][x + dx] = ink[symbol]


# The puppy is the GoodBoy mark, independent of any console manufacturer's
# logo. The lighter muzzle and long ears read at tiny, native icon sizes.
PUPPY = (
    "..XX....XX..",
    ".XXX....XXX.",
    "XXXXXXXXXXXX",
    "XXoXooooXoXX",
    "XXooooooooXX",
    "XXooXXXXooXX",
    ".XooXXXXooX.",
    "..XooooooX..",
    "...XXXXXX...",
)
PUPPY_SMALL = (
    "X....X",
    "XXooXX",
    "XoXXoX",
    "XooooX",
    ".XooX.",
)


def application(small=False):
    ink, shell, shade, light = map(color, ("24343A", "DCE5D8", "96AAA2", "F2F5EA"))
    bezel, lcd, lcd_edge, muzzle = map(color, ("3C5450", "B7D574", "86AE57", "F0E9A8"))
    button, button_light = map(color, ("974775", "D67BA3"))
    if small:
        im = canvas(16)
        rect(im, 3, 0, 13, 16, ink)
        rect(im, 2, 1, 14, 15, ink)
        rect(im, 3, 1, 13, 15, shell)
        rect(im, 3, 13, 13, 15, shade)
        rect(im, 4, 2, 12, 10, bezel)
        rect(im, 5, 3, 11, 9, lcd)
        stamp(im, 5, 3, PUPPY_SMALL, {"X": ink, "o": muzzle})
        rect(im, 5, 10, 6, 14, ink)
        rect(im, 4, 11, 7, 13, ink)
        rect(im, 9, 12, 10, 13, button)
        rect(im, 11, 11, 12, 12, button)
        return im

    im = canvas(32)
    rect(im, 6, 1, 26, 31, ink)
    rect(im, 4, 2, 28, 30, ink)
    rect(im, 3, 4, 29, 28, ink)
    rect(im, 5, 3, 27, 29, shell)
    rect(im, 4, 5, 28, 27, shell)
    rect(im, 5, 3, 27, 4, light)
    rect(im, 4, 4, 5, 26, light)
    rect(im, 5, 28, 27, 29, shade)
    rect(im, 26, 4, 28, 27, shade)
    rect(im, 6, 5, 26, 19, bezel)
    rect(im, 7, 6, 25, 18, ink)
    rect(im, 8, 7, 24, 17, lcd)
    rect(im, 8, 7, 24, 8, lcd_edge)
    stamp(im, 10, 8, PUPPY, {"X": ink, "o": muzzle})
    # Direction pad, plus two contrasting action buttons.
    rect(im, 10, 21, 13, 28, ink)
    rect(im, 8, 23, 15, 26, ink)
    rect(im, 11, 22, 12, 27, bezel)
    rect(im, 9, 24, 14, 25, bezel)
    rect(im, 19, 24, 22, 27, button)
    rect(im, 20, 23, 22, 24, button_light)
    rect(im, 23, 21, 26, 24, button)
    rect(im, 24, 20, 26, 21, button_light)
    return im


def cartridge(cgb, small=False):
    # Both use the same cartridge silhouette, but a monochrome green label
    # and a dark indigo/three-color label distinguish the ROM types.
    outline = color("24343A")
    body = color("67638E" if cgb else "A7B7B0")
    highlight = color("B0A5CE" if cgb else "DCE5D8")
    shadow = color("45405E" if cgb else "738B82")
    label = color("EAE8D7" if cgb else "B7D574")
    mark = color("4B3A64" if cgb else "304A43")
    muzzle = color("FFFFFF" if cgb else "F0E9A8")
    pin = color("D9B66E")
    accents = list(map(color, ("48A8A0", "E6AF4B", "CD628E")))
    if small:
        im = canvas(16)
        rect(im, 2, 2, 14, 14, outline)
        rect(im, 1, 4, 15, 13, outline)
        rect(im, 2, 3, 14, 13, body)
        rect(im, 3, 3, 13, 4, highlight)
        rect(im, 3, 5, 13, 11, label)
        stamp(im, 5, 5, PUPPY_SMALL, {"X": mark, "o": muzzle})
        if cgb:
            for i, accent in enumerate(accents):
                rect(im, 4 + 3*i, 10, 6 + 3*i, 11, accent)
        rect(im, 3, 12, 13, 14, shadow)
        for x in range(4, 13, 2):
            rect(im, x, 13, x+1, 14, pin)
        return im

    im = canvas(32)
    rect(im, 5, 2, 27, 30, outline)
    rect(im, 3, 3, 29, 29, outline)
    rect(im, 2, 6, 30, 27, outline)
    rect(im, 4, 4, 28, 28, body)
    rect(im, 3, 7, 29, 26, body)
    rect(im, 4, 4, 28, 5, highlight)
    rect(im, 3, 7, 4, 25, highlight)
    rect(im, 28, 7, 29, 26, shadow)
    rect(im, 5, 6, 27, 22, outline)
    rect(im, 6, 7, 26, 21, label)
    stamp(im, 10, 9, PUPPY, {"X": mark, "o": muzzle})
    # Three broad color patches distinguish a CGB cartridge at a glance.
    if cgb:
        for i, accent in enumerate(accents):
            rect(im, 7 + 6*i, 18, 13 + 6*i, 20, accent)
    else:
        rect(im, 7, 19, 25, 20, color("86AE57"))
    rect(im, 5, 24, 27, 28, shadow)
    for x in range(7, 26, 3):
        rect(im, x, 25, x+1, 28, pin)
    return im


def resize(image, size):
    n = len(image)
    # Pixel-art resampling, with a separately drawn 16x16 design.
    return [[image[(y*n)//size][(x*n)//size] for x in range(size)]
            for y in range(size)]


def png(image):
    n = len(image)
    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))
    pixels = b"".join(b"\x00" + bytes(v for p in row for v in p) for row in image)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(pixels, 9)) + chunk(b"IEND", b""))


def dib(image):
    n = len(image)
    # Conventional 32-bit Windows icon bitmap: bottom-up BGRA followed by
    # a DWORD-aligned 1-bit AND mask. Preserve transparency on older shells.
    xor = bytes(v for row in reversed(image) for r, g, b, a in row for v in (b, g, r, a))
    mask_pitch = ((n + 31) // 32) * 4
    mask = bytearray(mask_pitch*n)
    for y, row in enumerate(reversed(image)):
        for x, pixel in enumerate(row):
            if pixel[3] == 0:
                mask[y*mask_pitch + x//8] |= 0x80 >> (x % 8)
    return struct.pack("<IiiHHIIiiII", 40, n, n*2, 1, 32, 0, len(xor)+len(mask), 0, 0, 0, 0) + xor + mask


def ico(name, large, small):
    # PNG-compressed larger frames keep the application binary compact.
    sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
    directory = bytearray(struct.pack("<HHH", 0, 1, len(sizes)))
    entries = []
    offset = 6 + 16*len(sizes)
    for size in sizes:
        image = small if size == 16 else resize(large, size)
        data = png(image) if size >= 64 else dib(image)
        directory += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset)
        entries.append(data)
        offset += len(data)
    (OUT / name).write_bytes(directory + b"".join(entries))


def sdl_header(large, small):
    # Compact palette + pixel indices, shared with the ICO artwork. Decode
    # into SDL-owned RGBA surfaces rather than load external files at runtime.
    palette = list(dict.fromkeys(pixel for im in (large, small) for row in im for pixel in row))
    alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    assert len(palette) <= len(alphabet)
    def rows(name, im):
        return f'inline constexpr char {name}[] =\n' + "\n".join(
            '\t"' + "".join(alphabet[palette.index(p)] for p in row) + '"' for row in im) + ";\n"
    text = ("// Generated by assets/icons/make_icons.py.\n#pragma once\n\n"
            "namespace host_window_icon_data\n{\ninline constexpr unsigned char palette[][4] = {\n"
            + "".join("\t{" + ", ".join(map(str, p)) + "},\n" for p in palette)
            + "};\n" + rows("pixels32", large) + rows("pixels16", small) + "}\n")
    (SRC / "host_window_icon_data.h").write_bytes(text.encode("utf-8"))


def main():
    app = application()
    small = application(True)
    gb, gb_small = cartridge(False), cartridge(False, True)
    gbc, gbc_small = cartridge(True), cartridge(True, True)
    ico("goodboy.ico", app, small)
    ico("gb-rom.ico", gb, gb_small)
    ico("gbc-rom.ico", gbc, gbc_small)
    (OUT / "goodboy.png").write_bytes(png(resize(app, 256)))
    # Native-sized hicolor assets for Linux launchers. Keep the existing
    # 256px PNG and all Windows resources byte-identical.
    linux = OUT / "linux"
    linux.mkdir(exist_ok=True)
    for size in (16, 32, 48, 64, 128):
        (linux / f"goodboy-{size}.png").write_bytes(png(small if size == 16 else resize(app, size)))
    # Share the exact Windows cartridge artwork with Linux MIME icons.
    for name, large, tiny in (("gb-rom", gb, gb_small), ("gbc-rom", gbc, gbc_small)):
        for size in (16, 32, 48, 64, 128, 256):
            (linux / f"{name}-{size}.png").write_bytes(png(tiny if size == 16 else resize(large, size)))
    sdl_header(app, small)


if __name__ == "__main__":
    main()
