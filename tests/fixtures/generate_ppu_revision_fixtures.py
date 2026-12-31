"""Generate the original GoodBoy LY/STAT ROMs in the primary fixture archive.

No third-party ROM code is used. Each ROM reads STAT once at a specified
transition, records the complete byte at C000, and compares it against its
constant before the existing register-protocol terminal marker.
"""
from pathlib import Path

# (transition, LYC, delay in CPU T-cycles after LCDC write, early, late)
# The family split is described by the cgbDE and GScgb0ABC LY/STAT hardware
# tests at https://mattcurrie.com/bdm-demo/test-results. These small probes
# implement an independent guest instruction sequence for those boundaries;
# they are not themselves per-model physical captures.
EDGES = (
    ("line-zero-lyc", 0, 440, 0x80, 0x84),
    ("visible-lyc", 1, 896, 0x80, 0x84),
    ("vblank-lyc", 144, 66104, 0x81, 0x85),
    ("final-vblank-lyc", 153, 69760, 0x81, 0x85),
    ("frame-mode", 240, 70208, 0x80, 0x81),
)


def make_rom(lyc, delay, expected):
    rom = bytearray(32768)
    # Skip header from 0100; title, ROM-only, DMG compatibility.
    # No Nintendo boot logo or boot ROM is required by the test runner.
    rom[0x100:0x104] = bytes((0x00, 0xC3, 0x50, 0x01))
    rom[0x134:0x13D] = b"GBPPUEDGE"
    rom[0x14D] = (-sum(rom[0x134:0x14D]) - 25) & 255
    code = bytearray((
        0xF3, 0x31, 0xFE, 0xFF,        # DI; LD SP,FFFE
        0xF0, 0x44, 0xFE, 144,        # wait: LDH A,(LY); CP 144
        0x38, 0xFA,                    # JR C,wait
        0xAF, 0xE0, 0x40,              # XOR A; LDH (LCDC),A
        0x3E, lyc, 0xE0, 0x45,         # LD A,lyc; LDH (LYC),A
        0x3E, 0x91, 0xE0, 0x40,        # LD A,91; LDH (LCDC),A
    ))
    # 12-cycle setup; iterations are 28 cycles except the last (24).
    count, remainder = divmod(delay - 8, 28)
    assert 0 < count <= 65535 and remainder % 4 == 0
    code.extend((0x01, count & 255, count >> 8,
                 0x0B, 0x78, 0xB1, 0x20, 0xFB))
    code.extend(bytes(remainder // 4))   # NOPs
    code.extend((
        0xF0, 0x41,                    # LDH A,(STAT)
        0xEA, 0x00, 0xC0,              # LD (C000),A
        0xFE, expected, 0x20, 0x0F,    # CP expected; JR NZ,fail
        0x06, 3, 0x0E, 5, 0x16, 8,    # pass registers
        0x1E, 13, 0x26, 21, 0x2E, 34,
        0x40, 0x18, 0xFE,              # LD B,B; JR $
        0x06, 66, 0x0E, 66, 0x16, 66, # fail registers
        0x1E, 66, 0x26, 66, 0x2E, 66,
        0x40, 0x18, 0xFE,
    ))
    rom[0x150:0x150 + len(code)] = code
    rom[0x14E:0x150] = (sum(rom) & 65535).to_bytes(2, "big")
    return bytes(rom)


def fixtures():
    for edge, lyc, delay, early, late in EDGES:
        for family, expected in (("GScgb0ABC", early), ("cgbDE", late)):
            name = f"goodboy/ppu/{edge}-{family}.gb"
            yield name, make_rom(lyc, delay, expected), family, early, late


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    output = parser.parse_args().output
    for name, data, *_ in fixtures():
        path = output / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
