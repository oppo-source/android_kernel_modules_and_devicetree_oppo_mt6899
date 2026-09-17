/**************************************************************
* Copyright (c) 2021- 2026 OPLUS Mobile Comm Corp., Ltd.
*
* File        : oplus_share_memory_transfor.c
* Description : share memory transfor between AP and SCP
* Version     : 1.0
* Date        : 2026-01-29
* Author      : wangtao
* ---------------- Revision History: --------------------------
* <version>     <date>       < author >                  <desc>
* Revision 1.0  2026-01-29  wangtao             1st
****************************************************************/

#include "oplus_share_memory_transfor.h"

/**
 * calculate_checksum - Calculate checksum for data integrity verification
 * @data: Pointer to data buffer
 * @size: Size of data in bytes
 *
 * This function calculates a checksum :
 * - Uses a non-zero seed (CHECKSUM_SEED) to distinguish all-zero data from uninitialized memory
 * - Incorporates position information to detect data reordering
 * - Uses cyclic left shift (rotate) for better avalanche effect
 * - Mixes in size information to detect truncation
 *
 * Return: Calculated checksum value, or 0 if data is NULL or size is 0
 */
static uint32_t calculate_checksum(const uint8_t *data, uint32_t size)
{
	uint32_t checksum = CHECKSUM_SEED;
	uint32_t i;

	if (!data || size == 0)
		return 0;

	for (i = 0; i < size; i++) {
		checksum += (data[i] + 1) * (i + 1);

		checksum = (checksum << 5) | (checksum >> 27);

		checksum ^= data[i];
	}

	checksum ^= (size << 16) | (size >> 16);
	checksum += size;

	return checksum;
}

/**
 * get_share_mem_info - Get shared memory virtual address and size
 * @ctx: Driver context for logging
 * @virt_addr: Output pointer to receive virtual address
 * @mem_size: Output pointer to receive memory size
 *
 * This function retrieves the shared memory region reserved for LUT data
 * communication between AP and SCP/SAP.
 *
 * Return: SCP_SHARE_MEM_OK on success, negative error code on failure
 */
static int get_share_mem_info(struct subdrv_ctx *ctx, void **virt_addr, phys_addr_t *mem_size)
{
	void *va = NULL;
	phys_addr_t sz = 0;

	if (!is_scp_ready(SCP_A_ID)) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] SCP is not ready\n");
		return SCP_SHARE_MEM_ERR_SCP;
	}
	va = (void *)scp_get_reserve_mem_virt(SCP_RESERVE_MEM_ID_LUT_DATA);
	sz = scp_get_reserve_mem_size(SCP_RESERVE_MEM_ID_LUT_DATA);

	if (!va) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] Failed to get shared memory\n");
		return SCP_SHARE_MEM_ERR_MEM;
	}

	if (virt_addr)
		*virt_addr = va;
	if (mem_size)
		*mem_size = sz;

	return SCP_SHARE_MEM_OK;
}

/**
 * is_block_structure_valid - Check if a block at given offset has valid structure
 * @base_addr: Base address of shared memory
 * @offset: Offset of the block within shared memory
 * @seg_end_offset: End offset of the enclosing segment
 *
 * Validates head_magic, size bound, block-within-segment, and tail_magic.
 * Does NOT validate checksum or type_id.
 *
 * Return: 1 if structurally valid, 0 otherwise.
 */
static int is_block_structure_valid(void *base_addr, uint32_t offset,
				    uint32_t seg_end_offset)
{
	uint8_t *segment_base = (uint8_t *)base_addr + offset;
	struct share_mem_header *header = (struct share_mem_header *)segment_base;
	uint32_t *tail_magic_ptr = NULL;

	if (header->head_magic != SHARE_MEM_HEAD_MAGIC)
		return 0;

	if (header->size > SHARE_MEM_MAX_DATA_SIZE)
		return 0;

	if ((uint64_t)offset + SHARE_MEM_HEADER_SIZE + header->size +
		    SHARE_MEM_TAIL_SIZE > seg_end_offset)
		return 0;

	tail_magic_ptr = (uint32_t *)(segment_base + SHARE_MEM_HEADER_SIZE + header->size);
	if (*tail_magic_ptr != SHARE_MEM_TAIL_MAGIC)
		return 0;

	return 1;
}

/**
 * check_data_valid - Check if shared memory contains valid and matching data
 * @base_addr: Base address of shared memory
 * @offset: Offset to the segment to check
 * @seg_end_offset: End offset of the segment (for boundary checking)
 * @expected_type_id: Expected type_id (can be 0xFFFFFFFF to skip type_id check)
 * @expected_data: Expected data content to compare (can be NULL to skip content check)
 * @expected_size: Expected data size
 *
 * This function validates the data in shared memory by checking:
 * 1. Head magic number (SHARE_MEM_HEAD_MAGIC)
 * 2. Type ID matches expected type_id (if expected_type_id != 0xFFFFFFFF)
 * 3. Data size is reasonable and within segment bounds
 * 4. Tail magic pointer is within segment bounds
 * 5. Tail magic number (SHARE_MEM_TAIL_MAGIC)
 * 6. Checksum matches calculated value
 * 7. Data content matches expected data (if expected_data != NULL)
 *
 * Return: 1 if data is valid and matches, 0 otherwise
 */
static int check_data_valid(void *base_addr, uint32_t offset,
			    uint32_t seg_end_offset, uint32_t expected_type_id,
			    const uint8_t *expected_data, uint32_t expected_size)
{
	uint8_t *segment_base = (uint8_t *)base_addr + offset;
	struct share_mem_header *header = (struct share_mem_header *)segment_base;
	uint8_t *data_buf = NULL;
	uint32_t *tail_magic_ptr = NULL;
	uint32_t calc_checksum;
	uint32_t tail_offset;

	if (!is_block_structure_valid(base_addr, offset, seg_end_offset))
		return 0;

	if (expected_type_id != 0xFFFFFFFF && header->type_id != expected_type_id)
		return 0;

	if (header->size != expected_size)
		return 0;

	if (header->size > SHARE_MEM_MAX_DATA_SIZE)
		return 0;

	tail_offset = offset + SHARE_MEM_HEADER_SIZE + header->size;
	if (tail_offset + SHARE_MEM_TAIL_SIZE > seg_end_offset)
		return 0;

	tail_magic_ptr = (uint32_t *)(segment_base + SHARE_MEM_HEADER_SIZE + header->size);

	if (*tail_magic_ptr != SHARE_MEM_TAIL_MAGIC)
		return 0;

	data_buf = segment_base + SHARE_MEM_HEADER_SIZE;
	calc_checksum = calculate_checksum(data_buf, header->size);
	if (calc_checksum != header->checksum)
		return 0;

	if (expected_data && memcmp(data_buf, expected_data, expected_size) != 0)
		return 0;

	return 1;
}

/**
 * reset_segment - Clear an entire segment back to the uninitialized state
 */
static void reset_segment(void *virt_addr, scp_share_mem_seg seg_id)
{
	memset((uint8_t *)virt_addr + SHARE_MEM_SEG_OFFSET(seg_id), 0,
	       SHARE_MEM_SEGMENT_SIZE);
	wmb();
}

/**
 * write_data_to_segment - Write data to a specific segment in shared memory
 * @base_addr: Base address of shared memory
 * @offset: Offset to the target segment
 * @type_id: Combined type and seg_id (high 16 bits = type, low 16 bits = seg_id)
 * @data: Data to write
 * @size: Size of data in bytes
 *
 * This function writes data to shared memory with the following format:
 * +------------+----------+--------+----------+--------+------------+
 * | head_magic | type_id  |  size  | checksum |  data  | tail_magic |
 * |   4bytes   | 4bytes   | 4bytes |  4bytes  | N bytes|   4bytes   |
 * +------------+----------+--------+----------+--------+------------+
 *
 * A write memory barrier (wmb) is issued after writing to ensure
 * data visibility to SCP/SAP.
 *
 * Return: SCP_SHARE_MEM_OK on success
 */
static int write_data_to_segment(void *base_addr, uint32_t offset,
				 uint32_t type_id, const void *data, uint32_t size)
{
	uint8_t *segment_base = (uint8_t *)base_addr + offset;
	struct share_mem_header *header = (struct share_mem_header *)segment_base;
	uint32_t *tail_magic_ptr = NULL;
	uint32_t checksum;

	checksum = calculate_checksum((const uint8_t *)data, size);

	header->head_magic = SHARE_MEM_HEAD_MAGIC;
	header->type_id = type_id;
	header->size = size;
	header->checksum = checksum;

	memcpy(segment_base + SHARE_MEM_HEADER_SIZE, data, size);

	wmb();

	tail_magic_ptr = (uint32_t *)(segment_base + SHARE_MEM_HEADER_SIZE + size);
	*tail_magic_ptr = SHARE_MEM_TAIL_MAGIC;

	return SCP_SHARE_MEM_OK;
}

/**
 * scp_share_mem_get_next_offset - Calculate the offset of the next data block within a segment
 * @base_addr: Base address of shared memory
 * @current_offset: Absolute offset of the current data block
 * @seg_id: Segment ID to limit search within (each segment is 1KB)
 * @next_offset: Output parameter, returns the absolute offset of the next data block
 *
 * This function calculates the offset of the next data block based on the
 * current block's size. It respects segment boundaries (1KB each).
 *
 * Return:
 *   SCP_SHARE_MEM_OK (0)   - Success
 *   SCP_SHARE_MEM_ERR_NOT_FOUND - No more blocks (reached segment boundary)
 *   Negative value         - Error code
 */
int scp_share_mem_get_next_offset(void *base_addr, uint32_t current_offset,
				  scp_share_mem_seg seg_id, uint32_t *next_offset)
{
	uint8_t *segment_base = NULL;
	struct share_mem_header *header = NULL;
	uint32_t seg_end_offset;

	if (!base_addr || !next_offset || seg_id >= SCP_SHARE_MEM_SEGMAX)
		return SCP_SHARE_MEM_ERR_PARAM;

	seg_end_offset = SHARE_MEM_SEG_OFFSET(seg_id) + SHARE_MEM_SEGMENT_SIZE;

	if (!is_block_structure_valid(base_addr, current_offset, seg_end_offset))
		return SCP_SHARE_MEM_ERR_NOT_FOUND;

	segment_base = (uint8_t *)base_addr + current_offset;
	header = (struct share_mem_header *)segment_base;

	*next_offset = current_offset + SHARE_MEM_HEADER_SIZE +
		       header->size + SHARE_MEM_TAIL_SIZE;

	if (*next_offset >= seg_end_offset)
		return SCP_SHARE_MEM_ERR_NOT_FOUND;

	return SCP_SHARE_MEM_OK;
}

/**
 * scp_share_mem_find_by_type - Find data block by type within a fixed segment
 * @ctx: Driver context for logging (can be NULL)
 * @type: Data type to search for
 * @seg_id: Segment ID (determines which 1KB region to search)
 * @offset: Output parameter, returns the absolute offset of the found data block
 *
 * This function searches within the specified segment's 1KB region to find
 * a data block with the specified type. Each segment is fixed at 1KB.
 *
 * Return:
 *   SCP_SHARE_MEM_OK (0)        - Found
 *   SCP_SHARE_MEM_ERR_NOT_FOUND - Not found
 *   Negative value              - Error code
 */
int scp_share_mem_find_by_type(void *ctx, share_mem_type_e type, scp_share_mem_seg seg_id,
				uint32_t *offset)
{
	void *virt_addr = NULL;
	phys_addr_t mem_size = 0;
	uint32_t seg_start_offset;
	uint32_t seg_end_offset;
	uint32_t current_offset;
	uint8_t *segment_base = NULL;
	struct share_mem_header *header = NULL;
	int ret;

	if (!offset || type >= SHARE_MEM_TYPE_MAX || seg_id >= SCP_SHARE_MEM_SEGMAX)
		return SCP_SHARE_MEM_ERR_PARAM;

	ret = get_share_mem_info(ctx, &virt_addr, &mem_size);
	if (ret != SCP_SHARE_MEM_OK)
		return ret;

	seg_start_offset = SHARE_MEM_SEG_OFFSET(seg_id);
	seg_end_offset = seg_start_offset + SHARE_MEM_SEGMENT_SIZE;

	if (seg_end_offset > mem_size)
		return SCP_SHARE_MEM_ERR_PARAM;

	current_offset = seg_start_offset;
	while (current_offset < seg_end_offset) {
		if (!is_block_structure_valid(virt_addr, current_offset, seg_end_offset))
			break;

		segment_base = (uint8_t *)virt_addr + current_offset;
		header = (struct share_mem_header *)segment_base;
		if (SHARE_MEM_DECODE_TYPE(header->type_id) == type) {
			*offset = current_offset;
			return SCP_SHARE_MEM_OK;
		}
		current_offset += SHARE_MEM_HEADER_SIZE + header->size + SHARE_MEM_TAIL_SIZE;
	}

	return SCP_SHARE_MEM_ERR_NOT_FOUND;
}

/**
 * find_append_offset - Find the offset after the last structurally-valid block
 * @virt_addr: Base virtual address of shared memory
 * @seg_id: Segment ID
 * @append_offset: Output, offset at which a new block can be appended
 * @corrupted: Output, set to 1 if a structurally invalid block was encountered
 *
 * Walks the segment's block chain until either (a) the chain ends with an
 * empty slot, (b) the segment is fully occupied by valid blocks, or (c) a
 * structurally invalid block is found. In case (c), @corrupted is set so
 * that the caller can reset the segment and start fresh, which prevents
 * garbage data from pushing the append offset past the segment boundary.
 *
 * Return: SCP_SHARE_MEM_OK on success.
 */
static int find_append_offset(void *virt_addr, scp_share_mem_seg seg_id,
			      uint32_t *append_offset, int *corrupted)
{
	uint32_t seg_start = SHARE_MEM_SEG_OFFSET(seg_id);
	uint32_t seg_end = seg_start + SHARE_MEM_SEGMENT_SIZE;
	uint32_t cur = seg_start;
	uint8_t *base = NULL;
	struct share_mem_header *h = NULL;

	*corrupted = 0;

	while (cur < seg_end) {
		base = (uint8_t *)virt_addr + cur;
		h = (struct share_mem_header *)base;

		if (h->head_magic != SHARE_MEM_HEAD_MAGIC) {
			*append_offset = cur;
			return SCP_SHARE_MEM_OK;
		}

		if (!is_block_structure_valid(virt_addr, cur, seg_end)) {
			*corrupted = 1;
			*append_offset = seg_start;
			return SCP_SHARE_MEM_OK;
		}

		cur += SHARE_MEM_HEADER_SIZE + h->size + SHARE_MEM_TAIL_SIZE;
	}

	*append_offset = cur;
	return SCP_SHARE_MEM_OK;
}

/**
 * scp_share_mem_write_by_type - Write data to shared memory by type and seg_id (Fixed Segment)
 * @ctx: Driver context for logging (can be NULL)
 * @type: Data type (share_mem_type_e)
 * @seg_id: Segment ID (scp_share_mem_seg) - determines fixed 1KB region
 * @data: Pointer to data buffer
 * @size: Size of data in bytes
 *
 * This function writes data to a fixed segment in shared memory.
 * Each seg_id has a fixed 1KB region:
 *   SEG1: 0x0000 - 0x03FF (0KB - 1KB)
 *   SEG2: 0x0400 - 0x07FF (1KB - 2KB)
 *   SEG3: 0x0800 - 0x0BFF (2KB - 3KB)
 *   SEG4: 0x0C00 - 0x0FFF (3KB - 4KB)
 *
 * Within each segment, multiple data blocks of different types can be stored.
 * Different users writing to different segments have NO race condition.
 *
 * Return:
 *   SCP_SHARE_MEM_OK (0)   - Write successful
 *   SCP_SHARE_MEM_SKIP (1) - Data already exists, skipped
 *   Negative value         - Error code
 */
int scp_share_mem_write_by_type(struct subdrv_ctx *ctx, share_mem_type_e type, scp_share_mem_seg seg_id,
				 const void *data, uint32_t size)
{
	void *virt_addr = NULL;
	phys_addr_t mem_size = 0;
	uint32_t seg_start_offset;
	uint32_t seg_end_offset;
	uint32_t offset = 0;
	uint32_t total_size;
	int ret;
	int found = 0;
	int corrupted = 0;

	if (!data || size == 0) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] Invalid param: data=%p, size=%u\n", data, size);
		return SCP_SHARE_MEM_ERR_PARAM;
	}

	if (type >= SHARE_MEM_TYPE_MAX) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] Invalid type: %d\n", type);
		return SCP_SHARE_MEM_ERR_TYPE;
	}

	if (seg_id >= SCP_SHARE_MEM_SEGMAX) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] Invalid seg_id: %d\n", seg_id);
		return SCP_SHARE_MEM_ERR_SEG_ID;
	}

	if (size > SHARE_MEM_MAX_DATA_SIZE) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] Data too large for segment: %u > %u\n",
			size, SHARE_MEM_MAX_DATA_SIZE);
		return SCP_SHARE_MEM_ERR_SIZE;
	}

	ret = get_share_mem_info(ctx, &virt_addr, &mem_size);
	if (ret != SCP_SHARE_MEM_OK)
		return ret;

	seg_start_offset = SHARE_MEM_SEG_OFFSET(seg_id);
	seg_end_offset = seg_start_offset + SHARE_MEM_SEGMENT_SIZE;

	if (seg_end_offset > mem_size) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] Segment %d exceeds memory bounds\n", seg_id);
		return SCP_SHARE_MEM_ERR_PARAM;
	}

	uint32_t type_id = SHARE_MEM_ENCODE_TYPE_ID(type, seg_id);

	ret = scp_share_mem_find_by_type(ctx, type, seg_id, &offset);
	if (ret == SCP_SHARE_MEM_OK) {
		found = 1;
		if (check_data_valid(virt_addr, offset, seg_end_offset, type_id, data, size)) {
			DRV_LOGE(ctx, "[SHARE MEMORY AP] Type %d, Seg %d: data exists, skip\n", type, seg_id);
			return SCP_SHARE_MEM_SKIP;
		}
	} else {
		ret = find_append_offset(virt_addr, seg_id, &offset, &corrupted);
		if (ret != SCP_SHARE_MEM_OK)
			return ret;

		if (corrupted) {
			DRV_LOGE(ctx, "[SHARE MEMORY AP] Seg %d corrupted, reset segment and rewrite\n",
				seg_id);
			reset_segment(virt_addr, seg_id);
			offset = seg_start_offset;
		}
	}

	total_size = SHARE_MEM_HEADER_SIZE + size + SHARE_MEM_TAIL_SIZE;
	if (offset + total_size > seg_end_offset) {
		DRV_LOGE(ctx, "[SHARE MEMORY AP] Seg %d out of space: offset=0x%x, need=%u, seg_end=0x%x found=%d\n",
			seg_id, offset, total_size, seg_end_offset, found);
		return SCP_SHARE_MEM_ERR_SPACE;
	}

	ret = write_data_to_segment(virt_addr, offset, type_id, data, size);
	if (ret == SCP_SHARE_MEM_OK) {
		DRV_LOG(ctx, "[SHARE MEMORY AP] Type %d, Seg %d: write OK, offset=0x%x, size=%u%s\n",
			type, seg_id, offset, size, found ? " (updated)" : " (new)");
	}

	return ret;
}
