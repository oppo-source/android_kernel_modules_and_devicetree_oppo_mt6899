/***********************************************************
** Copyright (C), 2008-2017, OPPO Mobile Comm Corp., Ltd.
** File: - ufs_upgrade.c
** Description: Source file for ufs FFU.
** To do ufs Filed Firmware Upgrade.
** Version: 2.0
** Date : 2026/01/28
**
** ------------------------------- Revision History:-------------------------------
** <author> <data> <version > <desc>
** Zhoumaowei 2026/01/28 2.0 Refactor for Unisoc platform using CommonPartitionLib
****************************************************************/

/*
 * Public API (formerly in ufs_upgrade.h):
 *
 * sprd_ufs_ffu_from_partition() - Main entry for UFS FFU from partition.
 *   Checks primary and secondary firmware locations, performs upgrade if needed.
 *   Returns: EFI_SUCCESS (reboot needed), EFI_NOT_FOUND, EFI_DEVICE_ERROR,
 *            EFI_OUT_OF_RESOURCES.
 *
 * need_upgrade_ufs_firmware(partition_name, firmware_offset, fw_buffer)
 *   Returns 1 if upgrade needed, 0 otherwise. Uses CommonPartitionLib.
 *
 * ufs_firmware_update(fw_buffer)
 *   Executes SCSI WRITE BUFFER. Returns 0 on success, non-zero on failure.
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UfsLib.h>
#include <Library/CommonPartition.h>
#include <Library/CommonLib.h>
#include <Protocol/SprdUfsDxe.h>

#include "protocol_util.h"

/*===========================================================================
 *                         Macro Definitions
 *===========================================================================*/
#define VENDOR_NAME_SIZE        8
#define PROD_NAME_SIZE          16
#define FW_REVISION_SIZE        4

#define EMMC_MAGIC_N1           0x9FB73A5A
#define EMMC_MAGIC_N2           0x7B6CE6FA

#define FIRMWARE_LENGTH_MAX     (2048 * 1024)
#define BRIDGE_VER              (0x4646)  /* ascii "FF" */
#define UFS_BLK_SZ              (4096)

/* Partition name for firmware storage */
#define UFS_FW_PARTITION_NAME           "oplusreserve1"

/* Firmware offset in partition */
#define UFS_FW_OFFSET_PRIMARY           (0)
#define UFS_FW_OFFSET_SECONDARY         (1024 * 1024)
#define UFS_UPGRADE_COUNT_INFO_OFFSET   (1067 * UFS_BLK_SZ)
#define UNIFIED_RESERVE_UFS_FW_DATA_OFFSET               (4096)

/*===========================================================================
 *                         Type Definitions
 *===========================================================================*/
struct fwhead {
    UINT32      Magic1;
    UINT32      Magic2;
    CHAR8       vendor_name[8];
    CHAR8       prod_name[16];
    UINT32      Version_revision;
    UINT32      Version_reserve;
    UINT32      len;
    UINT32      crc_fw;
    UINT32      crc_head;   /* this value should be zero when calculate crc */
    UINT32      flag;       /* this value also should be zero when calculate crc */
};

struct fwUpgradeinfo {
    UINT32      fw_version;
    UINT32      flag;       /* FW upgrade count */
};

/*===========================================================================
 *                         Global Variables
 *===========================================================================*/
static UINT32 g_nfirmware_length = 0;
static UINT32 g_firmware_offset = 0;

/*===========================================================================
 *                         CRC32 Functions
 *===========================================================================*/
static UINT32 CRC32_table[256] = {0};

static VOID init_crc32_table(VOID)
{
    UINT32 iNum, jNum;
    UINT32 crc;

    if (CRC32_table[255] != 0) {
        return;
    }

    for (iNum = 0; iNum < 256; iNum++) {
        crc = iNum;
        for (jNum = 0; jNum < 8; jNum++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xFCD8B5A3;
            } else {
                crc >>= 1;
            }
        }
        CRC32_table[iNum] = crc & 0xFFFFFFFF;
    }
}

static UINT32 get_crc32(UINT8 *buf, UINT32 len)
{
    UINT32 iNum, tNum;
    UINT32 crc32_data = 0xFFFFFFFF;

    init_crc32_table();

    for (iNum = 0; iNum < len; iNum++) {
        tNum = (crc32_data ^ buf[iNum]) & 0xFF;
        crc32_data = ((crc32_data >> 8) & 0xFFFFFFFF) ^ CRC32_table[tNum];
    }

    return (UINT32)((~crc32_data) & 0xFFFFFFFF);
}

/*===========================================================================
 *                         Helper Functions
 *===========================================================================*/
static UINT32 swap_uint32(UINT32 value)
{
    return ((value & 0x000000FF) << 24) |
           ((value & 0x0000FF00) << 8) |
           ((value & 0x00FF0000) >> 8) |
           ((value & 0xFF000000) >> 24);
}

/**
 * Get UFS device information (model, version, vendor)
 */
static INT32 check_firmware_info(UINT32 *pfw_ver, CHAR8 *pprod_name,
    CHAR8 *pvendor_name)
{
    /* Buffers for sprd_ufs_inquery(vendor, model, rev): sizes must match UfsLib (VENDORID/MODELID/REV_LVL_LENGTH+1) */
    CHAR8   vendor[VENDORID_LENGTH + 1] = {0};
    CHAR8   model[MODELID_LENGTH + 1] = {0};
    CHAR8   rev[REV_LVL_LENGTH + 1] = {0};
    CHAR8   fw_version[FW_REVISION_SIZE + 1] = {0};
    UINT32  ver;

    if (!pfw_ver || !pprod_name || !pvendor_name) {
        return -1;
    }
    {
        SPRD_UFS_DEVICE_INFO_PROTOCOL *UfsDeviceInfo = NULL;
        EFI_STATUS                   Status;

        Status = gBS->LocateProtocol(&gSprdUfsDeviceInfoProtocolGuid, NULL, (VOID **)&UfsDeviceInfo);
        if (!EFI_ERROR(Status) && (UfsDeviceInfo != NULL) && (UfsDeviceInfo->GetDeviceInfo != NULL)) {
            Status = UfsDeviceInfo->GetDeviceInfo(vendor, model, rev);
            if (!EFI_ERROR(Status)) {
                dprintf(ALWAYS, "[UFS_FFU] %a: got device info via protocol vendor=%a model=%a rev=%a\n",
                        __func__, vendor, model, rev);
            }
        }
        if (EFI_ERROR(Status) || (UfsDeviceInfo == NULL) || (UfsDeviceInfo->GetDeviceInfo == NULL)) {
            sprd_ufs_inquery(vendor, model, rev);
            dprintf(ALWAYS, "[UFS_FFU] %a: after inquery (fallback) vendor=%a model=%a rev=%a\n",
                    __func__, vendor, model, rev);
        }
    }
    if (vendor[0] == 0) {
        dprintf(ALWAYS, "[UFS_FFU] %a: no device info (UFS not initialized or protocol unavailable)\n", __func__);
        return -1;
    }

    /* Copy vendor and product name (model from INQUIRY is product name only, 16 bytes) */
    AsciiStrnCpyS(pvendor_name, VENDOR_NAME_SIZE + 1, vendor, VENDOR_NAME_SIZE);
    AsciiStrnCpyS(pprod_name, PROD_NAME_SIZE + 1, model, PROD_NAME_SIZE);
    AsciiStrnCpyS(fw_version, FW_REVISION_SIZE + 1, rev, FW_REVISION_SIZE);

    /* Avoid unaligned UINT32 read on AArch64 (can cause SError); copy 4 bytes into aligned var */
    CopyMem(&ver, fw_version, sizeof(UINT32));
    *pfw_ver = swap_uint32(ver);

    return 0;
}


/*===========================================================================
 *                         Main Functions
 *===========================================================================*/

/**
 * Check if UFS firmware upgrade is needed
 *
 * @param partition_name    Partition name containing firmware
 * @param firmware_offset   Offset of firmware in partition
 * @param fw_buffer         Buffer to store firmware data (DMA aligned)
 *
 * @return 1 if upgrade needed, 0 otherwise
 */
UINT32 need_upgrade_ufs_firmware(IN CONST CHAR8 *partition_name,
    IN UINT64 firmware_offset, OUT UINT8 *fw_buffer)
{
    EFI_STATUS Status;
    UINT32 local_version = 0;
    CHAR8 vendor_name[VENDOR_NAME_SIZE + 1] = {0};
    CHAR8 prod_name[PROD_NAME_SIZE + 1] = {0};
    UINT8 *temp_buf = NULL;
    UINT32 local_crc = 0;
    UINT32 crc_tmp = 0;
    struct fwhead fwhead_info = {0};
    struct fwUpgradeinfo *record_info = NULL;
    UINT32 ret = 0;

    temp_buf = AllocateAlignedPages(EFI_SIZE_TO_PAGES(UFS_BLK_SZ), ARCH_DMA_MINALIGN);
    if (temp_buf == NULL) {
        errorf("%a: AllocateAlignedPages failed\n", __func__);
        return 0;
    }

    Status = common_raw_read(partition_name, sizeof(struct fwhead), firmware_offset, temp_buf);
    if (EFI_ERROR(Status)) {
        errorf("%a: Read firmware header failed: %r\n", __func__, Status);
        goto err_out;
    }

    CopyMem(&fwhead_info, temp_buf, sizeof(struct fwhead));
    /* Step 2: Verify magic numbers */
    if (fwhead_info.Magic1 != EMMC_MAGIC_N1 || fwhead_info.Magic2 != EMMC_MAGIC_N2) {
        dprintf(ALWAYS, "[UFS_FFU] %a: step 8 magic mismatch 0x%x 0x%x\n",
               __func__, fwhead_info.Magic1, fwhead_info.Magic2);
        goto err_out;
    }
    /* Step 3: Verify header CRC */
    crc_tmp = fwhead_info.crc_head;
    fwhead_info.crc_head = 0;
    fwhead_info.flag = 0;
    local_crc = get_crc32((UINT8 *)&fwhead_info, sizeof(struct fwhead));
    fwhead_info.crc_head = crc_tmp;

    if (local_crc != crc_tmp) {
        errorf("%a: Header CRC mismatch: calc=0x%x, expect=0x%x\n",
               __func__, local_crc, crc_tmp);
        goto err_out;
    }
    /* Step 4: Check firmware length */
    g_nfirmware_length = fwhead_info.len;
    if (g_nfirmware_length == 0 || g_nfirmware_length > FIRMWARE_LENGTH_MAX) {
        errorf("%a: Invalid firmware length: 0x%x\n", __func__, g_nfirmware_length);
        goto err_out;
    }

    /* Step 5: Get current device info */
    if (check_firmware_info(&local_version, prod_name, vendor_name) != 0) {
        errorf("%a: check_firmware_info failed\n", __func__);
        goto err_out;
    }

    /* Step 6: Match vendor and product name; use AsciiStrStr so trailing spaces in device string don't cause mismatch */
    {
        CHAR8 hdr_vendor[VENDOR_NAME_SIZE + 1];
        CHAR8 hdr_prod[PROD_NAME_SIZE + 1];

        CopyMem(hdr_vendor, fwhead_info.vendor_name, VENDOR_NAME_SIZE);
        hdr_vendor[VENDOR_NAME_SIZE] = 0;
        CopyMem(hdr_prod, fwhead_info.prod_name, PROD_NAME_SIZE);
        hdr_prod[PROD_NAME_SIZE] = 0;
        dprintf(ALWAYS, "[UFS_FFU] %a: vendor_name=%a hdr_vendor=%a prod_name=%a hdr_prod=%a version=0x%x, hdr_version=0x%x\n",
                __func__, vendor_name, hdr_vendor, prod_name, hdr_prod, local_version, fwhead_info.Version_revision);
        if (AsciiStrStr(vendor_name, hdr_vendor) == NULL || AsciiStrStr(prod_name, hdr_prod) == NULL) {
            dprintf(ALWAYS, "%a: Vendor/Product mismatch, skip (device vendor=%a prod=%a, fw header vendor=%a prod=%a)\n",
                    __func__, vendor_name, prod_name, hdr_vendor, hdr_prod);
            goto err_out;
        }
    }

    /* Step 7: Read upgrade count info */
    Status = common_raw_read(partition_name, sizeof(struct fwUpgradeinfo),
                             UFS_UPGRADE_COUNT_INFO_OFFSET, temp_buf);
    if (EFI_ERROR(Status)) {
        errorf("%a: Read upgrade count failed: %r\n", __func__, Status);
        goto err_out;
    }

    record_info = (struct fwUpgradeinfo *)temp_buf;

    /* Step 8: Check upgrade count (max 2 times per version) */
    if (record_info->fw_version == fwhead_info.Version_revision) {
        if (record_info->flag >= 2) {
            errorf("%a: Upgrade count exceeded (2 times)\n", __func__);
            goto err_out;
        }
    } else {
        /* New firmware version found */
        record_info->fw_version = fwhead_info.Version_revision;
        record_info->flag = 0;
    }
    record_info->flag++;

    /* Step 9: Write updated count info */
    Status = common_raw_write(partition_name, sizeof(struct fwUpgradeinfo), 0,
                              UFS_UPGRADE_COUNT_INFO_OFFSET, temp_buf);
    if (EFI_ERROR(Status)) {
        errorf("%a: Write upgrade count failed: %r\n", __func__, Status);
        goto err_out;
    }

    /* Step 10: Version comparison logic
     * 1. Bridge FW: only upgrade if current version <= Version_reserve
     * 2. Non-bridge FW from bridge: allow upgrade
     * 3. Non-bridge FW: only upgrade if current < target and current > Version_reserve
     */
    if (((BRIDGE_VER == (fwhead_info.Version_revision >> 16)) &&
         ((BRIDGE_VER != (local_version >> 16)) && (local_version <= fwhead_info.Version_reserve))) ||
        ((BRIDGE_VER != (fwhead_info.Version_revision >> 16)) &&
         ((BRIDGE_VER == (local_version >> 16)) ||
          ((local_version < fwhead_info.Version_revision) &&
           (local_version > fwhead_info.Version_reserve))))) {
        Status = common_raw_read(partition_name, g_nfirmware_length,
                                UNIFIED_RESERVE_UFS_FW_DATA_OFFSET, fw_buffer);
        if (EFI_ERROR(Status)) {
            errorf("%a: Read firmware data failed: %r\n", __func__, Status);
            goto err_out;
        }

        local_crc = get_crc32(fw_buffer, g_nfirmware_length);
        if (local_crc != fwhead_info.crc_fw) {
            errorf("%a: Firmware CRC mismatch: calc=0x%x, expect=0x%x\n",
                   __func__, local_crc, fwhead_info.crc_fw);
            /* Do not invalidate/zero the partition header here: it can wipe good
             * fwhead when CRC fails due to algorithm/length mismatch. Just skip upgrade. */
            goto err_out;
        }

        dprintf(ALWAYS, "%a: Valid firmware found, upgrade needed\n", __func__);
        g_firmware_offset = firmware_offset;
        ret = 1;
    } else {
        dprintf(ALWAYS, "%a: Version check failed, no upgrade needed\n", __func__);
    }

err_out:
    if (temp_buf) {
        FreeAlignedPages(temp_buf, EFI_SIZE_TO_PAGES(UFS_BLK_SZ));
    }
    return ret;
}

/**
 * Execute UFS firmware update using SCSI WRITE BUFFER command.
 * Uses UfsDxe's protocol (its ufs_info) when available; otherwise fails
 * (this driver's ufs_info is not initialized).
 *
 * @param fw_buffer     Firmware data buffer (DMA aligned)
 *
 * @return 0 on success, non-zero on failure
 */
UINT32 ufs_firmware_update(IN UINT8 *fw_buffer)
{
    SPRD_UFS_DEVICE_INFO_PROTOCOL *UfsDeviceInfo = NULL;
    EFI_STATUS                   Status;

    if (g_nfirmware_length == 0) {
        errorf("%a: No firmware to update\n", __func__);
        return 1;
    }

    if (fw_buffer == NULL) {
        errorf("%a: Invalid firmware buffer\n", __func__);
        return 1;
    }

    dprintf(ALWAYS, "[UFS_FFU] %a: step U1 enter ufs_firmware_update size=0x%x\n", __func__, g_nfirmware_length);

    Status = gBS->LocateProtocol(&gSprdUfsDeviceInfoProtocolGuid, NULL, (VOID **)&UfsDeviceInfo);
    if (EFI_ERROR(Status) || (UfsDeviceInfo == NULL) || (UfsDeviceInfo->ExecuteFirmwareUpdate == NULL)) {
        errorf("%a: UFS DeviceInfo protocol or ExecuteFirmwareUpdate not available\n", __func__);
        return 1;
    }

    dprintf(ALWAYS, "[UFS_FFU] %a: step U2 before ExecuteFirmwareUpdate (via protocol)\n", __func__);
    Status = UfsDeviceInfo->ExecuteFirmwareUpdate(fw_buffer, g_nfirmware_length);
    dprintf(ALWAYS, "[UFS_FFU] %a: step U3 after ExecuteFirmwareUpdate Status=%r\n", __func__, Status);
    if (EFI_ERROR(Status)) {
        errorf("%a: ExecuteFirmwareUpdate failed: %r\n", __func__, Status);
        return 1;
    }

    dprintf(ALWAYS, "[UFS_FFU] %a: step U4 ufs_firmware_update SUCCESS\n", __func__);
    return 0;
}

/**
 * Main entry point for UFS firmware upgrade
 * Check both primary and secondary firmware locations
 *
 * @return EFI_SUCCESS       if upgrade performed successfully (reboot needed)
 *         EFI_NOT_FOUND     if no upgrade needed
 *         EFI_DEVICE_ERROR  if upgrade failed
 *         EFI_OUT_OF_RESOURCES if memory allocation failed
 */
EFI_STATUS
EFIAPI
sprd_ufs_ffu_from_partition(VOID)
{
    UINT8 *fw_buffer = NULL;
    UINT32 need_upgrade = 0;
    UINT32 ret;
    EFI_STATUS Status = EFI_NOT_FOUND;

    fw_buffer = AllocateAlignedPages(EFI_SIZE_TO_PAGES(FIRMWARE_LENGTH_MAX), ARCH_DMA_MINALIGN);
    if (fw_buffer == NULL) {
        errorf("%a: AllocateAlignedPages failed\n", __func__);
        return EFI_OUT_OF_RESOURCES;
    }

    need_upgrade = need_upgrade_ufs_firmware(UFS_FW_PARTITION_NAME,
                                             UFS_FW_OFFSET_PRIMARY,
                                             fw_buffer);
    /* If primary not found, check secondary location */
    if (!need_upgrade) {
        need_upgrade = need_upgrade_ufs_firmware(UFS_FW_PARTITION_NAME,
                                                 UFS_FW_OFFSET_SECONDARY,
                                                 fw_buffer);
    }

    if (need_upgrade) {
        ret = ufs_firmware_update(fw_buffer);
        if (ret == 0) {
            Status = EFI_SUCCESS;
        } else {
            errorf("%a: Firmware update failed\n", __func__);
            Status = EFI_DEVICE_ERROR;
        }
    } else {
        Status = EFI_NOT_FOUND;
    }

    FreeAlignedPages(fw_buffer, EFI_SIZE_TO_PAGES(FIRMWARE_LENGTH_MAX));
    return Status;
}
