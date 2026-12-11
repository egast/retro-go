/* Minimal stand-in for retro-go's rg_system.h, so the gpSP core can be built and
 * run on a PC by test_host.c. Only what the core actually uses is defined. */
#pragma once

#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
