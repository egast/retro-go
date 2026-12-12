/* Host test for the gpSP core as retro-go uses it.
 *
 * It mirrors what gbsp/main/main.c does on the device (memory setup, loading a
 * game from a file or from an unpacked image, reset, running frames) and checks
 * the parts of it that can run on a PC: the interpreter, the renderer, the
 * battery save tracking and the in-place gamepak image mapping used for zipped
 * ROMs. The game is the tiny homebrew made by gen_test_rom.py.
 *
 * Usage: test_host test.gba
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../components/gbsp-libretro/common.h"
#include "../components/gbsp-libretro/memmap.h"
#include "../components/gbsp-libretro/sound.h"
#include "../components/gbsp-libretro/gba_memory.h"
#include "../components/gbsp-libretro/gba_cc_lut.h"

#define FRAMEBUFFER_SIZE (GBA_SCREEN_BUFFER_SIZE)

// Provided on the device by gbsp/main/main.c
u32 idle_loop_target_pc = 0xFFFFFFFF;
u32 translation_gate_target_pc[MAX_TRANSLATION_GATES];
u32 translation_gate_targets = 0;
boot_mode selected_boot_mode = boot_game;
u32 skip_next_frame = 0;
int sprite_limit = 1;
gbsp_memory_t *gbsp_memory;

void netpacket_poll_receive(void)
{
}

void netpacket_send(uint16_t client_id, const void *buf, size_t len)
{
}

void set_fastforward_override(bool fastforward)
{
}

// Buttons currently held, as a libretro joypad bitmask (set by the test)
static int16_t held_buttons;

static int16_t input_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
    return held_buttons;
}

static int failures;

#define CHECK(cond, ...) do {                                      \
    if (!(cond)) {                                                 \
        printf("  FAIL: " __VA_ARGS__);                            \
        failures++;                                                \
    }                                                              \
} while (0)

static void run_frames(int count)
{
    for (int i = 0; i < count; i++)
    {
        update_input();
        rumble_frame_reset();
        clear_gamepak_stickybits();
        execute_arm(execute_cycles);
    }
}

static void check_game_state(void)
{
    for (u32 i = 0; i < 64; i++)
        CHECK(address32(ewram, i * 4) == i, "EWRAM[%u] = %#x, expected %#x\n", i, address32(ewram, i * 4), i);
    CHECK(address32(ewram, 0x200) == 0x300, "EWRAM[0x200] = %#x, expected 0x300\n", address32(ewram, 0x200));
    CHECK(address32(iwram, 0x7FF0) == 0x11, "IWRAM[0x7FF0] = %#x, expected 0x11\n", address32(iwram, 0x7FF0));

    // The game wrote two bytes to its SRAM, so the save must exist and be dirty
    CHECK(backup_type == BACKUP_SRAM, "backup type = %d, expected SRAM (%d)\n", backup_type, BACKUP_SRAM);
    CHECK(gamepak_backup[0] == 0x5A && gamepak_backup[1] == 0xA5,
        "SRAM = %02x %02x, expected 5a a5\n", gamepak_backup[0], gamepak_backup[1]);
    CHECK(backup_dirty == 1, "SRAM is not flagged dirty\n");

    // Mode 3 line 0 holds the values 0, 4, 8, ... as GBA colors
    CHECK(palette_ram[0] == 0x7C00, "palette[0] = %#x, expected 0x7c00\n", palette_ram[0]);
    for (int x = 0; x < 240; x += 24)
    {
        u16 expected = convert_palette(x * 4);
        CHECK(gba_screen_pixels[x] == expected,
            "pixel (%d, 0) = %#x, expected %#x\n", x, gba_screen_pixels[x], expected);
    }
    CHECK(gba_screen_pixels[240 + 10] == 0, "pixel (10, 1) = %#x, expected 0\n", gba_screen_pixels[240 + 10]);

    // The game must have reached its idle loop
    CHECK((reg[REG_PC] & 0xFF000000) == 0x08000000, "PC = %#x, expected to be in the game\n", reg[REG_PC]);
    CHECK(reg[REG_CPSR] & 0x20, "CPU is not in THUMB state\n");
}

static void check_save_state_roundtrip(void)
{
    u8 *state = malloc(GBA_STATE_MEM_SIZE);
    CHECK(state != NULL, "save state allocation\n");
    if (!state)
        return;

    gba_save_state(state);
    memset(ewram, 0, 0x40000);
    memset(gamepak_backup, 0, 128 * 1024);
    CHECK(gba_load_state(state), "gba_load_state() failed\n");
    CHECK(address32(ewram, 0x200) == 0x300, "EWRAM[0x200] not restored by save state: %#x\n", address32(ewram, 0x200));
    // The battery save is not part of a save state, it must be left alone
    CHECK(gamepak_backup[0] == 0 && gamepak_backup[1] == 0, "save state overwrote the battery save\n");
    free(state);
}

static bool load_from_file(const char *path)
{
    init_gamepak_buffer();
    printf("ROM buffers: %dMB (%s)\n", (int)gamepak_buffer_count,
        gamepak_must_swap() ? "paging from disk" : "whole ROM in memory");
    return load_gamepak(NULL, path, FEAT_DISABLE, FEAT_DISABLE, SERIAL_MODE_DISABLED) == 0;
}

// What the device does for a zipped game: the unpacked image is in memory and
// is mapped in place, there is no file and no ROM buffer to page from.
static bool load_from_image(const char *path)
{
    FILE *fp = fopen(path, "rb");
    u8 *image;
    long size;

    if (!fp)
        return false;
    fseek(fp, 0, SEEK_END);
    size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    // Like rg_storage_unzip_file(), the image is padded up to a 32KB multiple
    image = malloc(((size + 32 * 1024 - 1) / (32 * 1024)) * (32 * 1024));
    fread(image, size, 1, fp);
    fclose(fp);

    bool ok = load_gamepak_image(image, size) == 0
        && load_gamepak(NULL, NULL, FEAT_DISABLE, FEAT_DISABLE, SERIAL_MODE_DISABLED) == 0;
    if (!ok)
        free(image);
    return ok;
}

static void run_case(const char *name, bool (*load)(const char *), const char *path)
{
    printf("%s:\n", name);

    memory_term();
    memset(gbsp_memory, 0, sizeof(*gbsp_memory));
    memset(gba_screen_pixels, 0, FRAMEBUFFER_SIZE);
    memset(gamepak_backup, 0xFF, 128 * 1024);
    backup_dirty = 0;

    if (!load(path))
    {
        CHECK(false, "game failed to load\n");
        return;
    }

    reset_gba();
    run_frames(3);
    check_game_state();
    check_save_state_roundtrip();

    // Once saved, the save must not be reported as modified again unless the
    // game writes to it some more
    backup_dirty = 0;
    run_frames(2);
    CHECK(backup_dirty == 0, "SRAM flagged dirty although the game did not write to it again\n");

    // Buttons reported by the host must reach the GBA key register, which is
    // active low: A, L and R pressed, everything else released
    held_buttons = (1 << RETRO_DEVICE_ID_JOYPAD_A) | (1 << RETRO_DEVICE_ID_JOYPAD_L) | (1 << RETRO_DEVICE_ID_JOYPAD_R);
    run_frames(1);
    CHECK((io_registers[REG_P1] & 0x3FF) == (0x3FF & ~(0x001 | 0x100 | 0x200)),
        "key register = %#06x, expected A, L and R pressed\n", io_registers[REG_P1] & 0x3FF);
    held_buttons = 0;
}

int main(int argc, char *argv[])
{
    const char *rom = argc > 1 ? argv[1] : "test.gba";

    gbsp_memory = calloc(1, sizeof(*gbsp_memory));
    gba_screen_pixels = calloc(1, FRAMEBUFFER_SIZE);
    libretro_supports_bitmasks = true;
    retro_set_input_state(input_cb);
    init_sound();

    run_case("game loaded from file", load_from_file, rom);
    run_case("game loaded from memory image", load_from_image, rom);

    memory_term();

    if (failures)
    {
        printf("\n%d check(s) failed\n", failures);
        return 1;
    }
    printf("\nAll checks passed\n");
    return 0;
}
