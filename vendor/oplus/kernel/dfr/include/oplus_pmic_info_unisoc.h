/* SPDX-License-Identifier: GPL-2.0-only */
/*===========================================================================
#  Copyright (c) 2021, OPPO Technologies Inc. All rights reserved.
===========================================================================

                              EDIT HISTORY

 when       who        what, where, why
 --------   ---        ----------------------------------------------------------
 06/24/21   Yang.Wang   Created file
=============================================================================*/
#ifndef __OPLUS_PMIC_INFO_UNISOC_H__
#define __OPLUS_PMIC_INFO_UNISOC_H__

#include <linux/types.h>
#include <linux/stddef.h>

#define PMIC_INFO_MAGIC 0x43494D504F50504F
#define DATA_VALID_FLAG 0xCC
#define MAX_HISTORY_COUNT 4
#define PM_MAX_NUM_PMICS 1
#define LDO_SOCP_LEN 3

#define PMIC_INFO_SECTOR_START_UFS  (1161*4096)
#define PMIC_INFO_SECTOR_START_EMMC (9020*512)

typedef unsigned short uint16;

typedef enum {
	CHIP_CODE = 0,  /* u32 CHIP_ID_HIGH, CHIP_ID_LOW */
	FRT, /* u32 FREE_TIMER_HIGH<<16 | FREE_TIMER_LOW */
	RTC_TM,  /* u64 PmicRtcProtocol GetSec */
	PONSTS,  /* POR_SRC_FLAG */
	POFFSTS, /* POR_OFF_FLAG */
	POFFSTS2, /* AB_EVENT_OTHER_REG1 */
	PORRST_MON, /* POR_RST_MONITOR */
	SPML_CTL, /* SMPL_CTRL1 */
	DCDCSTS, /* u32 dcdc_status */
	LDOSTS, /* u32 ldo_status */
	SOCPSTS, /* u64 ldo_socp */
} pmic_regs_t;

/* PMIC Register Structure */
struct PMICRegStruct {
	u32 pmic_frt;
	u64 rtc_tm;
	u32 chip_id;
	char pwroff_reason[64];
	char reboot_reason[64];
	u32 core_vol;
	u32 sram_vol;
	u32 dcdc_status;
	u32 ldo_status;
	u64 ldo_socp[LDO_SOCP_LEN];
	u32 is_valid;
	u32 porsrc; // POR_SRC_FLAG
	u32 poroff;// POR_OFF_FLAG
	u32 poroff2; // AB_EVENT_OTHER_REG1 for 9360
	u32 porrstmon;  // POR_RST_MONITOR
	u32 smplctl;  // SMPL_CTRL1
};

struct PMICRecordKernelStruct {
	struct PMICRegStruct *pmic_pon_poff_reason[PM_MAX_NUM_PMICS];
};

struct PMICHistoryKernelStruct {
	unsigned long pmic_magic;
	unsigned int log_count;
	unsigned int chip_code;
	unsigned int log_count_bak;
	/* Embed record array directly instead of using pointer array */
	struct PMICRecordKernelStruct pmic_record[MAX_HISTORY_COUNT];
};

/* Offset to PMICRegStruct array after header in DDR memory */
#define PMIC_HISTORY_HEADER_OFFSET offsetof(struct PMICHistoryKernelStruct, pmic_record)

extern struct PMICHistoryKernelStruct *get_pmic_history(void);

#endif /* __OPLUS_PMIC_INFO_UNISOC_H__ */

