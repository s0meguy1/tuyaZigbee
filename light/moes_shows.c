/********************************************************************************************************
 * @file    moes_shows.c
 *
 * @brief   See moes_shows.h.
 *
 *          MOES-DANGER (see DANGER_ZONES.md #9): this erases and writes flash by
 *          address. Every address comes from showAt(), which knows the 17 places
 *          and nothing else.
 *
 * @date    2026
 *******************************************************************************************************/

#if (__PROJECT_TL_DIMMABLE_LIGHT__)

#include "../common/comm_cfg.h"
#include "tl_common.h"
#include "moes_fxwire.h"
#include "moes_shows.h"

typedef struct {
	u32 magic;
	u32 turn;      /* counts up with every show stored: the highest of a slot is the latest */
	u16 count;     /* entries, right behind the header */
	u8  slot;
	u8  spare;
	u32 crc;       /* of the entries */
	u32 check;     /* of the header up to here */
	u32 gone;      /* all ones; anything else: replaced, or the slot was emptied */
} show_t;

#define SHOW_MAGIC     0x574F4853u     /* "SHOW" */
#define SHOW_CHECKED   16u             /* bytes of the header that `check` covers */
#define SHOW_GONE_AT   20u
#define SHOW_HEAD      32u             /* room for the header */
#define SHOW_PRESENT   0xFFFFFFFFu
#define NOWHERE        0xFFu

typedef char show_headerAsItSays[(sizeof(show_t) == 24 && SHOW_HEAD >= sizeof(show_t)) ? 1 : -1];
typedef char show_fitsItsPlace[(SHOW_HEAD + MOES_FX_CUE_MAX * MOES_FX_CUE_WIRE_LEN <= MOES_SHOWS_PLACE) ? 1 : -1];
typedef char show_onePlaceToSpare[(MOES_SHOWS_PLACES > MOES_FX_CUE_SLOTS && MOES_SHOWS_PLACES < NOWHERE) ? 1 : -1];
typedef char show_wholeSectors[(MOES_SHOWS_START % FLASH_SECTOR_SIZE == 0 && MOES_SHOWS_PLACE % FLASH_SECTOR_SIZE == 0 &&
                                MOES_SHOWS_START + MOES_SHOWS_PLACES * MOES_SHOWS_PLACE == MOES_SHOWS_END) ? 1 : -1];
typedef char show_belowTheSettings[(MOES_SHOWS_END == NV_BASE_ADDRESS && MOES_SHOWS_START > FLASH_ADDR_OF_OTA_IMAGE) ? 1 : -1];

static u8  showPlace[MOES_FX_CUE_SLOTS];   /* where the show of each slot lies, or NOWHERE */
static u8  lastPlace;                      /* the one written last: they take turns */
static u32 lastTurn;

static u32 showAt(u8 place)
{
	return MOES_SHOWS_START + (u32)(place % MOES_SHOWS_PLACES) * MOES_SHOWS_PLACE;
}

/* Is there a show in this place? */
static bool headerRead(u8 place, show_t *h)
{
	flash_read(showAt(place), sizeof(*h), (u8 *)h);
	return h->magic == SHOW_MAGIC && h->check == moes_fxCrc32((u8 *)h, SHOW_CHECKED) && h->gone == SHOW_PRESENT &&
	       h->slot < MOES_FX_CUE_SLOTS && h->count != 0 && h->count <= MOES_FX_CUE_MAX;
}

static void goneMark(u8 place)
{
	u32 gone = 0;

	flash_write(showAt(place) + SHOW_GONE_AT, sizeof(gone), (u8 *)&gone);
}

/* Mark every show of a slot as gone, except the one in `but`. */
static bool forget(u8 slot, u8 but)
{
	bool done = TRUE;
	show_t h;

	for(u8 place = 0; place < MOES_SHOWS_PLACES; place++){
		if(place != but && headerRead(place, &h) && h.slot == slot){
			goneMark(place);
			if(headerRead(place, &h)){
				done = FALSE;
			}
		}
	}
	return done;
}

void moes_showsInit(bool wiped)
{
	u32 turn[MOES_FX_CUE_SLOTS];
	show_t h;

	memset(showPlace, NOWHERE, sizeof(showPlace));
	lastPlace = MOES_SHOWS_PLACES - 1;
	lastTurn = 0;

	for(u8 slot = 0; wiped && slot < MOES_FX_CUE_SLOTS; slot++){
		(void)forget(slot, NOWHERE);
	}
	for(u8 place = 0; place < MOES_SHOWS_PLACES; place++){
		if(!headerRead(place, &h)){
			continue;
		}
		if(h.turn > lastTurn){
			lastTurn = h.turn;
			lastPlace = place;
		}
		if(showPlace[h.slot] != NOWHERE){
			/* The power went before the older of the two was marked. Do it now, or
			 * it could come back when the slot is emptied. */
			if(h.turn < turn[h.slot]){
				goneMark(place);
				continue;
			}
			goneMark(showPlace[h.slot]);
		}
		showPlace[h.slot] = place;
		turn[h.slot] = h.turn;
	}
}

u32 moes_showsCrc(u8 slot)
{
	show_t h;

	return (slot < MOES_FX_CUE_SLOTS && showPlace[slot] != NOWHERE && headerRead(showPlace[slot], &h)) ? h.crc : 0;
}

/* The entries of a show, in pieces that end with a page: no interrupt is served
 * while the flash chip is read or written, and the radio needs its own. */
static u32 piece(u32 done, u32 len)
{
	u32 n = FLASH_PAGE_SIZE - (SHOW_HEAD + done) % FLASH_PAGE_SIZE;

	return (len - done < n) ? len - done : n;
}

u16 moes_showsLoad(u8 slot, u8 *entries, u32 *crc)
{
	show_t h;
	u32 at, len;

	*crc = 0;
	if(slot >= MOES_FX_CUE_SLOTS || showPlace[slot] == NOWHERE || !headerRead(showPlace[slot], &h) || h.slot != slot){
		return 0;
	}
	at = showAt(showPlace[slot]) + SHOW_HEAD;
	len = (u32)h.count * MOES_FX_CUE_WIRE_LEN;
	for(u32 done = 0; done < len; done += piece(done, len)){
		flash_read(at + done, piece(done, len), entries + done);
	}
	*crc = moes_fxCrc32(entries, len);
	return (*crc == h.crc) ? h.count : 0;
}

static bool showWrite(u8 place, show_t *h, const u8 *entries)
{
	u32 at = showAt(place);
	u32 len = (u32)h->count * MOES_FX_CUE_WIRE_LEN;
	u8 back[FLASH_PAGE_SIZE / 4];

	for(u32 sector = 0; sector < SHOW_HEAD + len; sector += FLASH_SECTOR_SIZE){
		flash_erase(at + sector);
	}
	for(u32 done = 0; done < len; done += piece(done, len)){
		flash_write(at + SHOW_HEAD + done, piece(done, len), (u8 *)entries + done);
	}
	for(u32 done = 0; done < len; done += sizeof(back)){
		u32 n = (len - done < sizeof(back)) ? len - done : sizeof(back);
		flash_read(at + SHOW_HEAD + done, n, back);
		if(memcmp(back, entries + done, n) != 0){
			return FALSE;
		}
	}
	flash_write(at, sizeof(*h), (u8 *)h);
	flash_read(at, sizeof(*h), back);
	return memcmp(back, h, sizeof(*h)) == 0;
}

bool moes_showsSave(u8 slot, const u8 *entries, u16 count)
{
	show_t h;
	u8 place = lastPlace;

	if(slot >= MOES_FX_CUE_SLOTS || count == 0 || count > MOES_FX_CUE_MAX){
		return FALSE;
	}
	h.magic = SHOW_MAGIC;
	h.turn = lastTurn + 1u;
	h.count = count;
	h.slot = slot;
	h.spare = 0xFF;
	h.crc = moes_fxCrc32(entries, (u32)count * MOES_FX_CUE_WIRE_LEN);
	h.check = moes_fxCrc32((u8 *)&h, SHOW_CHECKED);
	h.gone = SHOW_PRESENT;

	for(u8 tries = 0; tries < MOES_SHOWS_PLACES; tries++){
		place = (u8)((place + 1u) % MOES_SHOWS_PLACES);
		if(memchr(showPlace, place, sizeof(showPlace))){
			continue;                      /* a show lies there */
		}
		if(showWrite(place, &h, entries)){
			lastPlace = place;
			lastTurn = h.turn;
			showPlace[slot] = place;
			(void)forget(slot, place);     /* and if one stays: this one is later */
			return TRUE;
		}
	}
	return FALSE;
}

bool moes_showsErase(u8 slot)
{
	if(slot >= MOES_FX_CUE_SLOTS){
		return FALSE;
	}
	showPlace[slot] = NOWHERE;
	return forget(slot, NOWHERE);
}

#endif  /* __PROJECT_TL_DIMMABLE_LIGHT__ */
