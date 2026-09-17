/**************************************************************
* Copyright (c) 2021- 2026 OPLUS Mobile Comm Corp., Ltd.
*
* File        : oplus_share_memory_transfor.h
* Description : share memory transfor between AP and SCP
* Version     : 1.0
* Date        : 2026-01-29
* Author      : wangtao
* ---------------- Revision History: --------------------------
* <version>     <date>       < author >                  <desc>
* Revision 1.0  2026-01-29  wangtao             1st
****************************************************************/

#ifndef _SHARE_MEMORY_TRANSFOR_H_
#define _SHARE_MEMORY_TRANSFOR_H_

#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/errno.h>
#include <asm/barrier.h>
#include <linux/types.h>
#include "adaptor-subdrv-ctrl.h"
#include "adaptor-i2c.h"
#include "scp.h"
/* Magic Numbers */
#define SHARE_MEM_HEAD_MAGIC        0x5A5A5A5A
#define SHARE_MEM_TAIL_MAGIC        0xA5A5A5A5
/* Distinguish between all-zero data and uninitialized memory.*/
#define CHECKSUM_SEED       0x12345678
#ifndef SCP_RESERVE_MEM_ID_LUT_DATA
#define SCP_RESERVE_MEM_ID_LUT_DATA 29
#endif

/* HEAD SIZE = head_magic(4) + size(4) + checksum(4) = 12 bytes */
#define SHARE_MEM_HEADER_SIZE       16
#define SHARE_MEM_TAIL_SIZE         4
#define SHARE_MEM_OVERHEAD          (SHARE_MEM_HEADER_SIZE + SHARE_MEM_TAIL_SIZE)

/* Share memory total size 4KB */
#define SHARE_MEM_TOTAL_SIZE        4096

/* Divide the share memory into scp_share_mem_seg(2) segments */
#define SHARE_MEM_SEGMENT_SIZE      2048
#define SHARE_MEM_SEGMENT_COUNT     2

#define SHARE_MEM_SEG_OFFSET(seg_id) \
	((uint32_t)(seg_id) * SHARE_MEM_SEGMENT_SIZE)

/* Every segment stores max bytes */
#define SHARE_MEM_MAX_DATA_SIZE     (SHARE_MEM_SEGMENT_SIZE - SHARE_MEM_OVERHEAD)

struct share_mem_header {
	uint32_t head_magic;
	uint32_t type_id;
	uint32_t size;
	uint32_t checksum;
};

typedef enum {
	SHARE_MEM_TYPE_LUT_DATA = 0,
	SHARE_MEM_TYPE_MAX
} share_mem_type_e;

typedef enum {
	SCP_SHARE_MEM_SEG1 = 0,
	SCP_SHARE_MEM_SEG2,
	SCP_SHARE_MEM_SEGMAX
} scp_share_mem_seg;

#define SHARE_MEM_ENCODE_TYPE_ID(type, seg_id) \
	(((uint32_t)(type) << 16) | ((uint32_t)(seg_id) & 0xFFFF))

#define SHARE_MEM_DECODE_TYPE(type_id) \
	((share_mem_type_e)((type_id) >> 16))

#define SHARE_MEM_DECODE_SEG_ID(type_id) \
	((scp_share_mem_seg)((type_id) & 0xFFFF))

#define SCP_SHARE_MEM_OK            0
#define SCP_SHARE_MEM_ERR_PARAM     (-1)   /* param error */
#define SCP_SHARE_MEM_ERR_SIZE      (-2)   /* size error */
#define SCP_SHARE_MEM_ERR_SCP       (-3)   /* SCP not ready */
#define SCP_SHARE_MEM_ERR_MEM       (-4)   /* share memory error*/
#define SCP_SHARE_MEM_ERR_SPACE     (-5)   /* space error */
#define SCP_SHARE_MEM_ERR_SEG_ID    (-6)   /* seg id error */
#define SCP_SHARE_MEM_ERR_TYPE      (-7)   /* type error */
#define SCP_SHARE_MEM_ERR_NOT_FOUND (-8)   /* data not found */
#define SCP_SHARE_MEM_SKIP          (1)    /* skip send data */

/**
 * scp_share_mem_write_by_type - Write data to shared memory by type and Segment ID
 * @ctx:      Driver context for logging
 * @type:     Data type (share_mem_type_e)
 * @seg_id:   Segment ID (scp_share_mem_seg), determines the fixed memory region
 * @data:     Pointer to data buffer
 * @size:     Data size in bytes
 *
 * Return:
 *   SCP_SHARE_MEM_OK (0)   - Write successful
 *   SCP_SHARE_MEM_SKIP (1) - Data already exists, skipped
 *   Negative value         - Error code
 *
 * Features:
 *   1. Each seg_id has a fixed 1KB memory region (SEG1=0-1KB, SEG2=1-2KB, etc.)
 *   2. Different users writing to different segments have NO race condition (lock-free)
 *   3. Within each segment, multiple data blocks of different types can be stored continuously
 *   4. Automatically find/update existing block or append new block within the segment
 *   5. Automatically add header (magic, type_id, size, checksum) and tail (tail_magic)
 *   6. Automatically calculate checksum
 *   7. Include memory barrier to ensure data visibility
 *
 * Memory Layout:
 *   SEG1 (0x0000-0x03FF): User A's data (e.g., OIS0)
 *   SEG2 (0x0400-0x07FF): User B's data (e.g., OIS1)
 *   SEG3 (0x0800-0x0BFF): User C's data (e.g., OIS2)
 *   SEG4 (0x0C00-0x0FFF): User D's data (e.g., OIS3)
 *
 * Usage example:
 *   uint8_t *lut_data = &otp_data[0x3700];
 *   int ret = scp_share_mem_write_by_type(ctx, SHARE_MEM_TYPE_LUT_DATA,
 *                                          SCP_SHARE_MEM_SEG1, lut_data, 128);
 */
int scp_share_mem_write_by_type(struct subdrv_ctx *ctx, share_mem_type_e type, scp_share_mem_seg seg_id,
				 				const void *data, uint32_t size);
#endif
