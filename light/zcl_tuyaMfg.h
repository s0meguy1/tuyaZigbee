/********************************************************************************************************
 * @file    zcl_tuyaMfg.h
 *
 * @brief   Tuya manufacturer cluster 0xEF00 server - light-show control.
 *
 * Wire format, datapoint ids and the report layout are in moes_fxwire.h; the
 * engine they drive is light_effects.h. This file is the glue: it parses a
 * frame, defers it when it carries a delay, applies it, and reports.
 *
 * Attributes 0x0001..0x0003 mirror effect/speed/phase and are reportable
 * through the normal ZCL reporting table; 0x0004..0x001D are the lamp's health
 * (moes_health.h). From build 36 the full state is also readable as Tuya
 * datapoints (a dataQuery, command 0x03, is answered with a dataReport, 0x02).
 *
 * @date    2026
 *******************************************************************************************************/

#pragma once

#if defined(__cplusplus)
extern "C" {
#endif

#define ZCL_CLUSTER_TUYA_EFFECT        0xEF00
#define TUYA_EFFECT_MANU_CODE          0x1002   /* frames carry the Tuya code */

/* attribute ids on our EF00 cluster */
#define ZCL_ATTRID_TUYA_FX_EFFECT      0x0001
#define ZCL_ATTRID_TUYA_FX_SPEED       0x0002
#define ZCL_ATTRID_TUYA_FX_PHASE       0x0003
/* Diagnostics, read-only: why this start happened (MOES_RESTART_*,
 * light/moes_bootmark.h), and from build 45 the rest of light/moes_health.h. */
#define ZCL_ATTRID_TUYA_DIAG_LAST_BOOT        0x0004  /* u8 */
#define ZCL_ATTRID_TUYA_DIAG_UPTIME           0x0005  /* u32, s */
#define ZCL_ATTRID_TUYA_DIAG_STARTS           0x0006  /* u16 */
#define ZCL_ATTRID_TUYA_DIAG_FAULTS           0x0007  /* u16 */
#define ZCL_ATTRID_TUYA_DIAG_LAST_FAULT       0x0008  /* u8, MOES_RESTART_* */
#define ZCL_ATTRID_TUYA_DIAG_LAST_WIPE        0x0009  /* u8, MOES_WIPE_* */
#define ZCL_ATTRID_TUYA_DIAG_JOINS            0x000A  /* u16, since the start */
#define ZCL_ATTRID_TUYA_DIAG_UNDELIVERED      0x000B  /* u16, since the start */
#define ZCL_ATTRID_TUYA_DIAG_CHANNEL_BUSY     0x000C  /* u32, since the start: frames given up because the channel was never free */
#define ZCL_ATTRID_TUYA_DIAG_TIMERS_FREE      0x000D  /* u8, of 24 */
#define ZCL_ATTRID_TUYA_DIAG_TIMERS_LEAST     0x000E  /* u8, the fewest since the start */
#define ZCL_ATTRID_TUYA_DIAG_PROGRAM_SUM      0x000F  /* u32 */
#define ZCL_ATTRID_TUYA_DIAG_PROGRAM          0x0010  /* u8, MOES_PROGRAM_* */
#define ZCL_ATTRID_TUYA_DIAG_CRYSTAL_TRIM     0x0011  /* u8: 0 none stored, 1 used, 2 used but odd */
/* What the network library counts, all u16 and since the start. */
#define ZCL_ATTRID_TUYA_DIAG_REFUSED_AS_OLD   0x0012  /* messages dropped because their sender's counter had gone back */
#define ZCL_ATTRID_TUYA_DIAG_ROUTE_SEARCHES   0x0013
#define ZCL_ATTRID_TUYA_DIAG_NOT_ACKNOWLEDGED 0x0014  /* not confirmed by the next device, after all retries */
#define ZCL_ATTRID_TUYA_DIAG_OUT_OF_BUFFERS   0x0015
/* The hub and the way there, light/moes_hub.h. From build 47. */
#define ZCL_ATTRID_TUYA_DIAG_HUB_SILENT       0x0016  /* u32, s */
#define ZCL_ATTRID_TUYA_DIAG_HUB_UNANSWERED   0x0017  /* u16 */
#define ZCL_ATTRID_TUYA_DIAG_HUB_WAY          0x0018  /* u16: 0 straight, else the neighbour that passes it on, 0xFFFE unknown */
#define ZCL_ATTRID_TUYA_DIAG_HUB_BACK_AGAIN   0x0019  /* u8 */
#define ZCL_ATTRID_TUYA_DIAG_HUB_BACK_OTHER   0x001A  /* u8 */
#define ZCL_ATTRID_TUYA_DIAG_HUB_BACK_FORGOT  0x001B  /* u8 */
#define ZCL_ATTRID_TUYA_DIAG_HUB_WAYS_LEFT    0x001C  /* u8 */
#define ZCL_ATTRID_TUYA_DIAG_HUB_RESTARTS     0x001D  /* u8, kept over a power cut */

/* Build 48. A setting: how much light a brightness stands for (MOES_CURVE_* in
 * tuyaLightCtrl.h). Write it to a whole room at once. Kept in flash. */
#define ZCL_ATTRID_TUYA_CURVE                 0x0020  /* u8, 0 stock, 1 even */

status_t zcl_tuyaMfg_register(u8 endpoint, u16 manuCode, u8 attrNum,
							  const zclAttrInfo_t attrTbl[], cluster_forAppCb_t cb);

#if defined(__cplusplus)
}
#endif
