/********************************************************************************************************
 * @file    moes_shows.h
 *
 * @brief   Stored light shows, build 50: sixteen of up to 900 entries each.
 *
 * WHERE THEY LIE
 *
 * An update is received into 0x70000 to 0xD8000 and copied from there. The image
 * fills just over half of that; the receiver erases the sectors the file needs and
 * no more, and the bootloader copies by the length in the image. So the end of the
 * area is free, and the shows have it:
 *
 *     0x70000            the image of an update, up to 0x46000 bytes
 *     0xB6000 - 0xD8000  17 places of 8 kB
 *     0xD8000            the settings
 *
 * A bigger image would run over the shows, not the other way round: they are
 * checked before use, so that costs the shows and nothing else. The build refuses
 * to make one (tools/verify_artifact.py). MOES-DANGER #9 in DANGER_ZONES.md.
 *
 * Up to build 48 the shows were four settings items of up to 64 entries, all in
 * one 4 kB sector with the restart counter. lightFx_showsInit() moves them over.
 *
 * HOW A SHOW IS REPLACED
 *
 * There is one place more than there are slots. A show is written into a free one,
 * read back, and only then gets its header; then the one it replaces is marked as
 * gone. So whenever the power goes, the slot holds the old show or the new one,
 * complete. Should both be there, the later one counts.
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#include "moes_fxwire.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define MOES_SHOWS_START   0xB6000u
#define MOES_SHOWS_END     0xD8000u
#define MOES_SHOWS_PLACE   0x2000u     /* a header and MOES_FX_CUE_MAX entries */
#define MOES_SHOWS_PLACES  ((MOES_SHOWS_END - MOES_SHOWS_START) / MOES_SHOWS_PLACE)

/* Find out what is there. At every start, and before anything else here: a lamp that
 * does not know where its shows lie writes over them. `wiped`: the lamp was reset, and
 * its shows go too. */
void moes_showsInit(bool wiped);

/* The checksum a show was stored with, without a look at the show; 0 for an empty slot. */
u32 moes_showsCrc(u8 slot);

/* Read the show of a slot into `entries`, which has room for MOES_FX_CUE_MAX, and
 * its checksum. Returns how many there are, 0 for an empty slot or a damaged show. */
u16 moes_showsLoad(u8 slot, u8 *entries, u32 *crc);

/* Store a show, `entries` in RAM. When it fails the slot has what it had before. */
bool moes_showsSave(u8 slot, const u8 *entries, u16 count);

/* Empty a slot. FALSE when the flash would not have it. */
bool moes_showsErase(u8 slot);

#if defined(__cplusplus)
}
#endif
