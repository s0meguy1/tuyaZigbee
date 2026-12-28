/********************************************************************************************************
 * @file    moes_nvitems.h
 *
 * @brief   Private NV_MODULE_APP item ids used by the MOES TS0505B firmware.
 *
 * Keep these in one place. Build 30 accidentally gave the four-byte ownership
 * marker and the one-byte reset-skip flag the same item id (0x70). The SDK's
 * length matching accepts a four-byte record for a one-byte read, so the owner
 * marker was consumed as a true reset flag and replaced. The preprocessor
 * checks below make that class of collision a build failure.
 *
 * @date    2026
 *******************************************************************************************************/
#pragma once

#define MOES_NV_ITEM_SKIP_RST          0x70
#define MOES_NV_ITEM_BOOT_PROBATION    0x71
#define MOES_NV_ITEM_BOOT_YOUNG        0x72
#define MOES_NV_ITEM_OWNER             0x73
/* Build 36: the fixture's light-show index, one byte (0..254, 0xFF none). Set
 * once at commissioning; written only when it changes. */
#define MOES_NV_ITEM_FX_INDEX          0x74
/* Build 43: stored light shows. Four consecutive items from this
 * base (0x75..0x78), each a fixed 289-byte record: count u8 + 32 wire entries.
 * Fixed length so a read can require the exact size (see the note below).
 * Build 45: a list of more than 32 entries is a record of 577 bytes, with room
 * for 64. Four of those, 2340 bytes, still fit the 3584 of a sector.
 * Build 50 keeps its shows in a place of their own (moes_shows.h). It moves what
 * it finds here over there and removes the items; the ids stay taken. */
#define MOES_NV_ITEM_FX_CUE_SLOT0      0x75
#define MOES_FX_CUE_SLOTS_48           4u
/* Build 45. How long a plain On, Off or Toggle fades, two bytes, deciseconds.
 * Written only when somebody sets it. */
#define MOES_NV_ITEM_ONOFF_FADE        0x79
/* Build 45. The ZCL colour mode, one byte, so a coloured lamp comes back from a
 * power cut coloured. The SDK-era colour record has no room for it. */
#define MOES_NV_ITEM_COLOR_MODE        0x7A
/* Build 45. Starts, faults, the last reasons and the build that ran: eight
 * bytes, written once per start (moes_health.c). */
#define MOES_NV_ITEM_HEALTH            0x7B
/* Build 48. How much light a brightness stands for (MOES_CURVE_*), one byte.
 * Written only when somebody sets it. */
#define MOES_NV_ITEM_CURVE             0x7C

#if (MOES_NV_ITEM_SKIP_RST == MOES_NV_ITEM_BOOT_PROBATION) || \
    (MOES_NV_ITEM_SKIP_RST == MOES_NV_ITEM_BOOT_YOUNG) || \
    (MOES_NV_ITEM_SKIP_RST == MOES_NV_ITEM_OWNER) || \
    (MOES_NV_ITEM_SKIP_RST == MOES_NV_ITEM_FX_INDEX) || \
    (MOES_NV_ITEM_BOOT_PROBATION == MOES_NV_ITEM_BOOT_YOUNG) || \
    (MOES_NV_ITEM_BOOT_PROBATION == MOES_NV_ITEM_OWNER) || \
    (MOES_NV_ITEM_BOOT_PROBATION == MOES_NV_ITEM_FX_INDEX) || \
    (MOES_NV_ITEM_BOOT_YOUNG == MOES_NV_ITEM_OWNER) || \
    (MOES_NV_ITEM_BOOT_YOUNG == MOES_NV_ITEM_FX_INDEX) || \
    (MOES_NV_ITEM_OWNER == MOES_NV_ITEM_FX_INDEX)
#error "MOES private NV item ids must be unique"
#endif
#if (MOES_NV_ITEM_FX_CUE_SLOT0 <= MOES_NV_ITEM_FX_INDEX) || (MOES_NV_ITEM_FX_CUE_SLOT0 + 3 > 0x7F)
#error "MOES stored-show NV items must sit above the other private items"
#endif
#if (MOES_NV_ITEM_ONOFF_FADE <= MOES_NV_ITEM_FX_CUE_SLOT0 + 3) || (MOES_NV_ITEM_ONOFF_FADE > 0x7F) || \
    (MOES_NV_ITEM_COLOR_MODE <= MOES_NV_ITEM_ONOFF_FADE) || (MOES_NV_ITEM_COLOR_MODE > 0x7F) || \
    (MOES_NV_ITEM_HEALTH <= MOES_NV_ITEM_COLOR_MODE) || (MOES_NV_ITEM_HEALTH > 0x7F) || \
    (MOES_NV_ITEM_CURVE <= MOES_NV_ITEM_HEALTH) || (MOES_NV_ITEM_CURVE > 0x7F)
#error "MOES build 45 and 48 NV items must sit above the stored shows"
#endif

/* The SDK does not require an exact length match when reading: it accepts any
 * stored length divisible by the requested length, then copies the STORED
 * length. Build 30 therefore copied a four-byte owner record into a one-byte
 * reset-skip local. Every private byte read must query and require size 1
 * before giving nv_flashReadNew() a one-byte destination. Callers include this
 * header only after the SDK types/API are visible. */
static inline nv_sts_t moes_nvReadExact(u8 itemId, u16 len, void *value)
{
	u16 storedLen = 0;
	nv_sts_t status = nv_flashSingleItemSizeGet(NV_MODULE_APP, itemId, &storedLen);

	if(status != NV_SUCC){
		return status;
	}
	if(storedLen != len){
		return NV_ITEM_LEN_NOT_MATCH;
	}
	return nv_flashReadNew(1, NV_MODULE_APP, itemId, len, (u8 *)value);
}

static inline nv_sts_t moes_nvReadByteExact(u8 itemId, u8 *value)
{
	return moes_nvReadExact(itemId, 1, value);
}
