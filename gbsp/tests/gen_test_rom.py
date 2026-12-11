#!/usr/bin/env python3
"""Builds test.gba, a tiny homebrew used by the host test (test_host.c).

The ROM is hand-assembled (no ARM toolchain is needed): it fills work RAM from
ARM code, writes its battery save, switches to THUMB, paints the first display
line, then spins forever. Everything it writes is checked by the test.

Usage: python3 gen_test_rom.py [output.gba]
"""
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else "test.gba"
CART_BASE = 0x08000000

code = bytearray()
labels = {}
fixups = []  # (offset, kind, label)


def emit(word):
    code.extend(struct.pack("<I", word))


def emit_h(half):
    code.extend(struct.pack("<H", half))


def label(name):
    labels[name] = len(code)


def align():
    while len(code) % 4:
        code.append(0)


def arm_ldr_pc(rd, const):
    """ldr rd, [pc, #offset]: load a 32-bit constant from the literal pool."""
    fixups.append((len(code), "ldr", const))
    emit(0xE59F0000 | (rd << 12))


def arm_b(cond, target):
    fixups.append((len(code), "b", target))
    emit(0x0A000000 | (cond << 28))


def thumb_ldr_pc(rd, const):
    fixups.append((len(code), "tldr", const))
    emit_h(0x4800 | (rd << 8))


def thumb_b_cond(cond, target):
    fixups.append((len(code), "tbc", target))
    emit_h(0xD000 | (cond << 8))


def thumb_b(target):
    fixups.append((len(code), "tb", target))
    emit_h(0xE000)


# --- ARM code, entered at 0x08000000 with r0..r12 = 0 ------------------------
label("entry")
arm_ldr_pc(0, "ewram")          # r0 = 0x02000000
emit(0xE3A01000)                # mov r1, #0
label("ewram_loop")
emit(0xE4801004)                # str r1, [r0], #4       (store, then r0 += 4)
emit(0xE2811001)                # add r1, r1, #1
emit(0xE3510040)                # cmp r1, #64
arm_b(1, "ewram_loop")          # bne ewram_loop         -> EWRAM[i] = i for i < 64

arm_ldr_pc(3, "const_1234")     # r3 = 0x1234
emit(0xE3A04810)                # mov r4, #0x100000
emit(0xE1833004)                # orr r3, r3, r4         -> 0x101234
emit(0xE3E050FF)                # mvn r5, #0xFF          -> 0xFFFFFF00
emit(0xE0936005)                # adds r6, r3, r5        -> 0x00101134, carry set
emit(0xE0237006)                # eor r7, r3, r6         -> 0x00000300
emit(0xE5807100)                # str r7, [r0, #0x100]   -> EWRAM[0x200] = 0x300 (r0 = 0x02000100)

arm_ldr_pc(8, "sram")           # r8 = 0x0E000000
emit(0xE3A0905A)                # mov r9, #0x5A
emit(0xE5C89000)                # strb r9, [r8]
emit(0xE3A090A5)                # mov r9, #0xA5
emit(0xE5C89001)                # strb r9, [r8, #1]

arm_ldr_pc(10, "thumb_entry")   # r10 = THUMB code + 1
emit(0xE12FFF1A)                # bx r10                (switch to THUMB)

align()
label("ewram")
emit(0x02000000)
label("const_1234")
emit(0x00001234)
label("sram")
emit(0x0E000000)
label("thumb_entry")
emit(0)                         # patched below

label("thumb_code")
thumb_ldr_pc(0, "palette")      # r0 = 0x05000000
emit_h(0x211F)                  # mov r1, #0x1F
emit_h(0x0289)                  # lsl r1, r1, #10        -> 0x7C00 (blue: GBA colors are xBBBBBGGGGGRRRRR)
emit_h(0x8001)                  # strh r1, [r0]          -> BG palette[0]
thumb_ldr_pc(2, "vram")         # r2 = 0x06000000
emit_h(0x2300)                  # mov r3, #0
label("vram_loop")
emit_h(0x009C)                  # lsl r4, r3, #2
emit_h(0x8014)                  # strh r4, [r2]
emit_h(0x3202)                  # add r2, #2
emit_h(0x3301)                  # add r3, #1
emit_h(0x2BF0)                  # cmp r3, #240
thumb_b_cond(1, "vram_loop")    # bne vram_loop          -> line 0 pixel x = 4x

emit_h(0x2511)                  # mov r5, #0x11
emit_h(0xB420)                  # push {r5}
emit_h(0xBC40)                  # pop {r6}
thumb_ldr_pc(7, "iwram")        # r7 = 0x03007FF0
emit_h(0x603E)                  # str r6, [r7]           -> IWRAM[0x7FF0] = 0x11

thumb_ldr_pc(0, "io")           # r0 = 0x04000000
emit_h(0x2140)                  # mov r1, #0x40
emit_h(0x0109)                  # lsl r1, r1, #4         -> 0x400
emit_h(0x3103)                  # add r1, #3             -> 0x403
emit_h(0x8001)                  # strh r1, [r0]          -> DISPCNT: mode 3, BG2 on
label("spin")
thumb_b("spin")

align()
for const, value in (("palette", 0x05000000), ("vram", 0x06000000), ("iwram", 0x03007FF0), ("io", 0x04000000)):
    label(const)
    emit(value)

# --- fixups ------------------------------------------------------------------
for offset, kind, target in fixups:
    dest = labels[target]
    if kind == "ldr":      # ARM: target = (PC & ~3) + 8 + imm12
        imm = dest - ((offset & ~3) + 8)
        assert 0 <= imm < 4096, (target, hex(imm))
        word = struct.unpack_from("<I", code, offset)[0]
        struct.pack_into("<I", code, offset, word | imm)
    elif kind == "tldr":   # THUMB: target = (PC & ~3) + 4 + imm8 * 4
        imm = dest - ((offset & ~3) + 4)
        assert 0 <= imm < 1024 and imm % 4 == 0, (target, hex(imm))
        half = struct.unpack_from("<H", code, offset)[0]
        struct.pack_into("<H", code, offset, (half & 0xFF00) | (imm >> 2))
    elif kind == "b":      # ARM branch: target = PC + 8 + (offset24 << 2)
        rel = dest - (offset + 8)
        assert rel % 4 == 0 and -(1 << 25) <= rel < (1 << 25)
        word = struct.unpack_from("<I", code, offset)[0]
        struct.pack_into("<I", code, offset, (word & 0xFF000000) | ((rel >> 2) & 0xFFFFFF))
    elif kind == "tbc":    # THUMB conditional branch: target = PC + 4 + (offset8 << 1)
        rel = dest - (offset + 4)
        assert rel % 2 == 0 and -256 <= (rel >> 1) < 256, (target, rel)
        half = struct.unpack_from("<H", code, offset)[0]
        struct.pack_into("<H", code, offset, (half & 0xFF00) | ((rel >> 1) & 0xFF))
    else:                  # THUMB branch: target = PC + 4 + (offset11 << 1)
        rel = dest - (offset + 4)
        assert rel % 2 == 0 and -2048 <= (rel >> 1) < 2048, (target, rel)
        half = struct.unpack_from("<H", code, offset)[0]
        struct.pack_into("<H", code, offset, (half & 0xF800) | ((rel >> 1) & 0x7FF))

thumb = labels["thumb_code"]
struct.pack_into("<I", code, labels["thumb_entry"], CART_BASE + thumb + 1)

# --- ROM header --------------------------------------------------------------
rom = bytearray(code)
assert len(rom) <= 0xA0, "code overflows the ROM header"
rom.extend(b"\x00" * (0xA0 - len(rom)))
rom.extend(b"GBATESTROM\x00\x00")   # title (12 bytes)
rom.extend(b"TEFT")                 # game code
rom.extend(b"00")                   # maker code
rom.extend(b"\x96")                 # fixed value
rom.extend(b"\x00")                 # game version
rom.extend(b"\x00")                 # header checksum (not verified by gpSP)
rom.extend(b"\x00" * 7)
assert len(rom) == 0xBC
# pad to the smallest valid gamepak size
rom.extend(b"\xFF" * (32 * 1024 - len(rom)))

with open(OUT, "wb") as f:
    f.write(rom)
print(f"wrote {OUT}: {len(rom)} bytes, THUMB code at 0x{CART_BASE + thumb:08X}")
