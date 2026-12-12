#include <rg_system.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../components/gbsp-libretro/common.h"
#include "../components/gbsp-libretro/memmap.h"
#include "../components/gbsp-libretro/sound.h"
#include "../components/gbsp-libretro/gba_memory.h"
#include "../components/gbsp-libretro/gba_cc_lut.h"

#define AUDIO_SAMPLE_RATE (GBA_SOUND_FREQUENCY)
#define AUDIO_BUFFER_LENGTH (AUDIO_SAMPLE_RATE / 60 + 1)

// Used instead of the built-in open source BIOS when present (16KB exactly)
#define GBA_BIOS_FILE RG_BASE_PATH_BIOS "/gba_bios.bin"

u32 idle_loop_target_pc = 0xFFFFFFFF;
u32 translation_gate_target_pc[MAX_TRANSLATION_GATES];
u32 translation_gate_targets = 0;
boot_mode selected_boot_mode = boot_game;

u32 skip_next_frame = 0;
int sprite_limit = 1;

gbsp_memory_t *gbsp_memory;
static u8 *gamepak_image;

static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static rg_app_t *app;
static rg_audio_sample_t *mixBuffer;

static const char *SETTING_SOUND_EMULATION = "sound";
static const char *SETTING_SRAM_AUTOSAVE = "SaveSRAM";

static int autoSaveSRAM = 0;
static int autoSaveSRAM_Timer = 0;
static const char *sramFile;

void netpacket_poll_receive()
{
}

void netpacket_send(uint16_t client_id, const void *buf, size_t len)
{
}

// Battery-backed saves (SRAM, flash or EEPROM) are all kept in gamepak_backup.
// Only the bytes the save type actually uses are written to disk, so the .sram
// files stay compatible with the files made by desktop emulators.

static size_t backup_save_size(void)
{
    switch (backup_type)
    {
        case BACKUP_EEPROM: return 8 * 1024;
        case BACKUP_FLASH: return (flash_bank_cnt == FLASH_SIZE_128KB) ? 128 * 1024 : 64 * 1024;
        case BACKUP_SRAM: return 64 * 1024;
        default: return 0; // The game never touched its save
    }
}

static bool backup_save(void)
{
    size_t size = backup_save_size();

    if (!size || !rg_storage_write_file(sramFile, gamepak_backup, size, 0))
        return false;

    backup_dirty = 0;
    RG_LOGI("SRAM saved (%d bytes)", (int)size);
    return true;
}

static void backup_load(void)
{
    // The save type isn't known until the game touches its save, so the whole
    // buffer is filled from the file and whatever the game doesn't use is ignored.
    size_t size = sizeof(gamepak_backup);
    void *buffer = gamepak_backup;

    memset(gamepak_backup, 0xFF, size);
    rg_storage_read_file(sramFile, &buffer, &size, RG_FILE_USER_BUFFER);
    backup_dirty = 0;
}

static void save_if_dirty(void)
{
    if (backup_dirty)
        backup_save();
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    return rg_surface_save_image_file(currentUpdate, filename, width, height);
}

// Save states are 416KB, they only fit in external memory
static void *state_buffer_alloc(void)
{
    void *buffer = rg_alloc(GBA_STATE_MEM_SIZE, MEM_SLOW | MEM_NOPANIC);
    return buffer ? buffer : rg_alloc(GBA_STATE_MEM_SIZE, MEM_ANY | MEM_NOPANIC);
}

static bool save_state_handler(const char *filename)
{
    void *buffer = state_buffer_alloc();
    if (!buffer)
        return false;
    gba_save_state(buffer);
    bool success = rg_storage_write_file(filename, buffer, GBA_STATE_MEM_SIZE, 0);
    free(buffer);
    return success;
}

static bool load_state_handler(const char *filename)
{
    size_t size = GBA_STATE_MEM_SIZE;
    void *buffer = state_buffer_alloc();
    if (!buffer)
        return false;
    bool success = rg_storage_read_file(filename, &buffer, &size, RG_FILE_USER_BUFFER)
                    && gba_load_state(buffer);
    free(buffer);
    return success;
}

static bool reset_handler(bool hard)
{
    reset_gba();
    return true;
}

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW)
    {
        rg_display_submit(currentUpdate, 0);
    }
    else if (event == RG_EVENT_SHUTDOWN)
    {
        save_if_dirty();
    }
}

// GBA buttons and the handheld keys that drive them. Games and the input test
// both go through this table, so the test shows exactly what a game receives.
static const struct
{
    uint32_t key;
    uint8_t pad;
    const char *name;
} BUTTON_MAP[] = {
    {RG_KEY_A,      RETRO_DEVICE_ID_JOYPAD_A,      "A"},
    {RG_KEY_B,      RETRO_DEVICE_ID_JOYPAD_B,      "B"},
    {RG_KEY_L,      RETRO_DEVICE_ID_JOYPAD_L,      "L"},
    {RG_KEY_R,      RETRO_DEVICE_ID_JOYPAD_R,      "R"},
    {RG_KEY_SELECT, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select"},
    {RG_KEY_START,  RETRO_DEVICE_ID_JOYPAD_START,  "Start"},
    {RG_KEY_UP,     RETRO_DEVICE_ID_JOYPAD_UP,     "Up"},
    {RG_KEY_DOWN,   RETRO_DEVICE_ID_JOYPAD_DOWN,   "Down"},
    {RG_KEY_LEFT,   RETRO_DEVICE_ID_JOYPAD_LEFT,   "Left"},
    {RG_KEY_RIGHT,  RETRO_DEVICE_ID_JOYPAD_RIGHT,  "Right"},
};

static uint32_t read_gba_buttons(void)
{
    uint32_t joystick = rg_input_read_gamepad();
    uint32_t buttons = 0;

    for (size_t i = 0; i < RG_COUNT(BUTTON_MAP); i++)
    {
        if (joystick & BUTTON_MAP[i].key)
            buttons |= 1 << BUTTON_MAP[i].pad;
    }

    return buttons;
}

int16_t input_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
    // The core asks for the whole joypad at once (RETRO_DEVICE_ID_JOYPAD_MASK)
    return read_gba_buttons();
}

// Shows, live, which GBA buttons are received. Every line has the same width so
// that the box keeps its size between redraws.
static void input_test(void)
{
    uint32_t previous = ~0;

    rg_input_wait_for_key(RG_KEY_ALL, false, 1000);

    while (!(rg_input_read_gamepad() & (RG_KEY_MENU | RG_KEY_OPTION)))
    {
        uint32_t buttons = read_gba_buttons();

        if (buttons != previous)
        {
            char lines[RG_COUNT(BUTTON_MAP) / 2][32];

            // Two buttons per line, in the order of BUTTON_MAP
            for (size_t i = 0; i < RG_COUNT(lines); i++)
            {
                char cell[2][12];

                for (size_t n = 0; n < 2; n++)
                {
                    size_t b = i * 2 + n;
                    strcpy(cell[n], (buttons & (1 << BUTTON_MAP[b].pad)) ? "pressed" : "      ");
                }

                sprintf(lines[i], "%-6s %-7s  %-6s %-7s", BUTTON_MAP[i * 2].name, cell[0], BUTTON_MAP[i * 2 + 1].name, cell[1]);
            }

            rg_gui_draw_message(_("Buttons the game receives:\n\n"
                "%s\n%s\n%s\n%s\n%s\n\n"
                "Press a button. Press MENU to close."),
                lines[0], lines[1], lines[2], lines[3], lines[4]);

            previous = buttons;
        }

        rg_task_delay(20);
        rg_system_tick(0);
    }

    rg_input_wait_for_key(RG_KEY_MENU | RG_KEY_OPTION, false, 1000);
}

static rg_gui_event_t input_test_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        input_test();
        return RG_DIALOG_REDRAW;
    }

    strcpy(option->value, "-");
    return RG_DIALOG_VOID;
}

void set_fastforward_override(bool fastforward)
{
}

static rg_gui_event_t sound_toggle_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        sound_master_enable = !sound_master_enable;
        rg_settings_set_number(NS_APP, SETTING_SOUND_EMULATION, sound_master_enable);
    }

    strcpy(option->value, sound_master_enable ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static rg_gui_event_t sram_autosave_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV) autoSaveSRAM--;
    if (event == RG_DIALOG_NEXT) autoSaveSRAM++;

    autoSaveSRAM = RG_MIN(RG_MAX(0, autoSaveSRAM), 999);

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
        rg_settings_set_number(NS_APP, SETTING_SRAM_AUTOSAVE, autoSaveSRAM);

    if (autoSaveSRAM == 0) strcpy(option->value, _("Off"));
    else sprintf(option->value, "%3ds", autoSaveSRAM);

    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, _("Audio enable"), "-", RG_DIALOG_FLAG_NORMAL, &sound_toggle_cb};
    *dest++ = (rg_gui_option_t){0, _("SRAM autosave"), "-", RG_DIALOG_FLAG_NORMAL, &sram_autosave_cb};
    *dest++ = (rg_gui_option_t){0, _("Input test"), "-", RG_DIALOG_FLAG_NORMAL, &input_test_cb};
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

static bool load_rom(const char *path)
{
    if (rg_extension_match(path, "zip"))
    {
        // A zipped game is unpacked to memory and mapped in place, because ROM
        // blocks can't be paged in from inside a zip file. So it has to fit in
        // the external RAM left after the console's own RAM.
        size_t size = 0;
        if (!rg_storage_unzip_file(path, NULL, (void **)&gamepak_image, &size, RG_FILE_ALIGN_32KB))
            return false;
        RG_LOGI("Unzipped game image: %u bytes at %p", (unsigned)size, gamepak_image);
        if (load_gamepak_image(gamepak_image, size) != 0)
            return false;
        // The image is already mapped, this only completes the gamepak setup
        return load_gamepak(NULL, NULL, FEAT_DISABLE, FEAT_DISABLE, SERIAL_MODE_DISABLED) == 0;
    }

    init_gamepak_buffer();
    RG_LOGI("ROM buffers: %dMB (%s)", (int)gamepak_buffer_count,
        gamepak_must_swap() ? "paging from SD" : "whole ROM in memory");

    return load_gamepak(NULL, path, FEAT_DISABLE, FEAT_DISABLE, SERIAL_MODE_DISABLED) == 0;
}

void app_main(void)
{
    const rg_handlers_t handlers = {
        .loadState = &load_state_handler,
        .saveState = &save_state_handler,
        .reset = &reset_handler,
        .screenshot = &screenshot_handler,
        .event = &event_handler,
        .options = &options_handler,
    };

    app = rg_system_init(AUDIO_SAMPLE_RATE, &handlers, NULL);

    sound_master_enable = rg_settings_get_number(NS_APP, SETTING_SOUND_EMULATION, true);
    autoSaveSRAM = rg_settings_get_number(NS_APP, SETTING_SRAM_AUTOSAVE, 0);
    sramFile = rg_emu_get_path(RG_PATH_SAVE_SRAM, app->romPath);

    if (!rg_storage_mkdir(rg_dirname(sramFile)))
        RG_LOGE("Unable to create SRAM folder...");

    updates[0] = rg_surface_create(GBA_SCREEN_WIDTH, GBA_SCREEN_HEIGHT + 1, RG_PIXEL_565_LE, MEM_FAST);
    updates[0]->height = GBA_SCREEN_HEIGHT;
    currentUpdate = updates[0];

    gba_screen_pixels = currentUpdate->data;

    gbsp_memory = rg_alloc(sizeof(*gbsp_memory), MEM_SLOW);
    RG_LOGI("gbsp_memory=%p", gbsp_memory);

    /* Only used as the mixing destination; rg_audio_submit() copies it into
     * the audio ring. Keep it out of the tight internal RAM. */
    mixBuffer = rg_alloc(AUDIO_BUFFER_LENGTH * sizeof(rg_audio_sample_t), MEM_SLOW);

    libretro_supports_bitmasks = true;
    retro_set_input_state(input_cb);
    init_sound();

    memset(gamepak_backup, 0xff, sizeof(gamepak_backup));

    if (!load_rom(app->romPath))
    {
        rg_gui_alert(_("Error"), rg_extension_match(app->romPath, "zip")
            ? _("Could not load the game file.\n\nZipped games that are too large\nfor this device's memory must\nbe extracted first.")
            : _("Could not load the game file."));
        rg_system_exit();
    }

    // A real BIOS is the most compatible, but the built-in open source one is used otherwise
    rg_stat_t bios = rg_storage_stat(GBA_BIOS_FILE);
    if (bios.exists && bios.size == 16 * 1024 && load_bios(GBA_BIOS_FILE) == 0)
        RG_LOGI("Using BIOS file " GBA_BIOS_FILE);
    else
        RG_LOGI("Using built-in BIOS");

    RG_LOGI("reset_gba");
    reset_gba();
    backup_load();

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        RG_LOGI("load_state");
        rg_emu_load_state(app->saveSlot);
    }

    RG_LOGI("emulation loop");

    while (true)
    {
        const int64_t startTime = rg_system_timer();
        uint32_t joystick = rg_input_read_gamepad();

        if (joystick & (RG_KEY_MENU | RG_KEY_OPTION))
        {
            if (joystick & RG_KEY_MENU)
            {
                save_if_dirty(); // Save in case the user quits from the menu
                rg_gui_game_menu();
            }
            else
                rg_gui_options_menu();
            memset(mixBuffer, 0, AUDIO_BUFFER_LENGTH * sizeof(rg_audio_sample_t));
            continue;
        }

        bool drawFrame = skip_next_frame == 0;

        update_input();
        rumble_frame_reset();
        clear_gamepak_stickybits();
        execute_arm(execute_cycles);

        if (drawFrame)
            rg_display_submit(currentUpdate, 0);

        size_t frames_count = sound_read_samples((s16 *)mixBuffer, AUDIO_BUFFER_LENGTH);

        // Tick before submitting audio/syncing
        rg_system_tick(rg_system_timer() - startTime);

        rg_audio_submit(mixBuffer, frames_count);

        if (autoSaveSRAM > 0)
        {
            if (autoSaveSRAM_Timer <= 0)
            {
                if (backup_dirty)
                    autoSaveSRAM_Timer = autoSaveSRAM * 60;
            }
            else if (--autoSaveSRAM_Timer == 0)
            {
                backup_save();
            }
        }

        if (skip_next_frame == 0)
        {
            int elapsed = rg_system_timer() - startTime;
            if (app->frameskip > 0)
                skip_next_frame = app->frameskip;
            else if (elapsed > app->frameTime + 1500) // Allow some jitter
                skip_next_frame = 1; // (elapsed / frameTime)
        }
        else if (skip_next_frame > 0)
        {
            skip_next_frame--;
        }
    }

    RG_PANIC("GBsP Ended");
}
