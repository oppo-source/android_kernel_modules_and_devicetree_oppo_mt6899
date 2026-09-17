/** @file
  UFS Firmware Update DXE Driver

  Copyright (c) 2023-2026, OPLUS. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent

  Description:
    This driver performs UFS Field Firmware Upgrade (FFU) by calling
    sprd_ufs_ffu_from_partition() implemented in ufs_upgrade.c (same module).
    After successful firmware upgrade, it reboots the system with the same
    reboot reason.
**/

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/PcdLib.h>
#include <Library/CommonLib.h>
#include <Library/UfsLib.h>
#include <Api/Pmic/PmicResetApiLib.h>
#include <boot_mode.h>

/* Implemented in ufs_upgrade.c (same module) */
extern EFI_STATUS EFIAPI sprd_ufs_ffu_from_partition(VOID);

/**
  Entry point of UFS Firmware Update DXE driver.

  This function checks if UFS firmware upgrade is needed and performs
  the upgrade. After successful upgrade, it reboots the system with
  the same reboot reason to ensure proper boot flow continuation.

  @param[in]  ImageHandle   The firmware allocated handle for the EFI image.
  @param[in]  SystemTable   A pointer to the EFI System Table.

  @retval EFI_SUCCESS           The operation completed successfully.
  @retval EFI_NOT_READY         Failed to get reboot mode.
  @retval Other                 An error occurred.
**/
EFI_STATUS
EFIAPI
ufs_firmware_update_entry(IN EFI_HANDLE ImageHandle,
    IN EFI_SYSTEM_TABLE *SystemTable)
{
    EFI_STATUS   Status;

    dprintf(ALWAYS, "%a: Enter ufs_firmware_update_entry\n", __func__);
    Status = sprd_ufs_ffu_from_partition();

    if (Status == EFI_SUCCESS) {
        /* Firmware was upgraded successfully, need to reboot */
        dprintf(ALWAYS, "%a: UFS FFU completed successfully, rebooting...\n", __func__);
        system_warm_reboot(0x40);
    } else if (Status == EFI_NOT_FOUND) {
        /* No upgrade needed, continue boot normally */
        dprintf(ALWAYS, "%a: No UFS firmware upgrade needed\n", __func__);
        Status = EFI_SUCCESS;
    } else {
        /* Upgrade failed */
        errorf("%a: UFS FFU failed: %r\n", __func__, Status);
    }

    return Status;
}
