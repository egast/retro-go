# gbsp — Game Boy Advance

`gbsp` is retro-go's Game Boy Advance emulator. It is a port of
[gpSP for libretro](https://github.com/davidgfnet/gpsp) (the `gbsp-libretro`
component, taken from retro-go's `dev` branch) wrapped in a small retro-go
front-end (`main/main.c`).

The core is an interpreter: it executes one GBA instruction at a time. On an
ESP32-S3 at 240MHz this is far slower than a real GBA, so expect games to run
below full speed. Turn-based and puzzle games are the most playable. Sound can
be turned off (`Emulator options` in the in-game options menu) and, on ESP32
devices, the same menu offers overclocking; both help.

## Using it

- ROMs go in `/roms/gba` and can be `.gba` or `.zip`.
- Battery saves (SRAM, flash and EEPROM) are written to `/saves/gba/<game>.sram`
  using the size of the save type the game uses, so they can be exchanged with
  other emulators. They are written when the game menu is opened, when the
  device is shut down, and periodically if `SRAM autosave` is enabled.
- Save states and screenshots work like on the other systems.
- A real BIOS is used if `/retro-go/bios/gba_bios.bin` exists and is exactly
  16384 bytes, otherwise the built-in open source BIOS is used.
- `Input test` (in the emulator options) shows live which GBA buttons the
  emulator receives, to tell a button that isn't wired up apart from a game
  that simply expects a different button.

## Memory limits

The GBA's own RAM (384KB) and its save (128KB) live in PSRAM, and so does as
much of the ROM as fits in 1MB blocks. The emulator leaves 512KB of PSRAM free
for its save state buffer.

- A ROM that fits entirely is never read from the SD card again.
- A larger ROM is paged in 32KB at a time whenever the game touches a part that
  is not loaded. Each page read stalls the emulation, so large games can hitch.
- A zipped ROM is unpacked to memory and used in place, because pages can't be
  read from inside a zip file. Zipped games therefore have to fit in memory
  entirely; larger ones must be extracted first.

How many ROM blocks were allocated is logged at startup
(`ROM buffers: 6MB (whole ROM in memory)` or `paging from SD`).

## Host test

`tests/run_host_test.sh` builds the core for the host and runs a tiny
hand-assembled game through it (`tests/gen_test_rom.py`), checking the
interpreter, the renderer, the battery save tracking and loading a game from a
file or from a memory image. It needs a C and a C++ compiler but no device.

    tests/run_host_test.sh

## Changes made to the core for this fork

These are marked with `RETRO_GO` comments in `components/gbsp-libretro`:

- `gba_memory.c`: `backup_dirty` is set whenever the game modifies its save.
- `gba_memory.c`: `load_gamepak_image()` maps an already unpacked ROM in place.
- `gba_memory.c`: `init_gamepak_buffer()` keeps 512KB of PSRAM for the host.
- `gba_memory.c`: the ROM header is read through the memory map, so it works
  for both ways of loading a game.
