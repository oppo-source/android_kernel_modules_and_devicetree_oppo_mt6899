/**
* @file    OplusStorageDxe.c
* @brief   Universal Flash Storage (UFS) Dxe Driver
*
*  Copyright (c) 2013 - 2022 OPLUS All rights reserved.
*/


/*=============================================================================
                               EDIT HISTORY


 when            who   what, where, why
 ----------      ---   -----------------------------------------------------------
 2023-5-26	 zhoumaowei Add for decoupling of ufs drivers
 2026-3-31	 zhangweihao Fix: reuse UFSDxe handle instead of ufs_open/ufs_close
 =============================================================================*/
#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/DevicePath.h>

#include "OplusStorageDxe.h"
#include <api/storage/ufs_api.h>
#include <api/storage/ufs_upgrade.h>

EFI_OPLUS_STORAGE_PROTOCOL gOplusStorage = {
	UFSFirmwareOps
};

STATIC EFI_HANDLE
find_handle_by_blockio(
	IN EFI_BLOCK_IO_PROTOCOL *BlockIo
)
{
	EFI_STATUS  Status;
	UINTN       HandleCount = 0;
	EFI_HANDLE  *HandleBuffer = NULL;
	EFI_HANDLE  FoundHandle = NULL;
	UINTN       Index;

	Status = gBS->LocateHandleBuffer(ByProtocol, &gEfiBlockIoProtocolGuid,
	                                 NULL, &HandleCount, &HandleBuffer);
	if (EFI_ERROR(Status)) {
		return NULL;
	}

	for (Index = 0; Index < HandleCount; Index++) {
		EFI_BLOCK_IO_PROTOCOL *TestBlkIo = NULL;
		Status = gBS->HandleProtocol(HandleBuffer[Index],
		                             &gEfiBlockIoProtocolGuid,
		                             (VOID**)&TestBlkIo);
		if (!EFI_ERROR(Status) && TestBlkIo == BlockIo) {
			FoundHandle = HandleBuffer[Index];
			break;
		}
	}

	gBS->FreePool(HandleBuffer);
	return FoundHandle;
}

/**
 * Obtain the existing struct ufs_handle from the UFSDxe driver by navigating
 * the UEFI handle/device-path hierarchy:
 *
 *   partition handle  --[trim device path]--> parent (physical disk) handle
 *   parent BlockIo    --[BASE_CR]-----------> UFS_DEV_BLKIO.DeviceHandle
 *
 * This avoids calling ufs_open()/ufs_close() which would re-initialise
 * the UFS PHY/link and corrupt the controller state used by UFSDxe.
 */
STATIC struct ufs_handle *
GetUfsHandleFromPartition(
	IN EFI_HANDLE PartitionHandle
)
{
	EFI_STATUS                Status;
	EFI_DEVICE_PATH_PROTOCOL  *PartDevPath  = NULL;
	EFI_DEVICE_PATH_PROTOCOL  *TmpDevPath   = NULL;
	EFI_DEVICE_PATH_PROTOCOL  *Walker       = NULL;
	EFI_DEVICE_PATH_PROTOCOL  *PrevNode     = NULL;
	EFI_HANDLE                ParentHandle  = NULL;
	EFI_BLOCK_IO_PROTOCOL     *ParentBlkIo  = NULL;
	UFS_DEV_BLKIO             *UfsDev       = NULL;
	UINTN                     PathSize      = 0;

	Status = gBS->HandleProtocol(PartitionHandle,
	                             &gEfiDevicePathProtocolGuid,
	                             (VOID **)&PartDevPath);
	if (EFI_ERROR(Status) || PartDevPath == NULL) {
		DEBUG((EFI_D_ERROR, "GetUfsHandle: no device path on partition handle\n"));
		return NULL;
	}

	/* Compute total size of the device path (including END node) */
	Walker = PartDevPath;
	while (DevicePathType(Walker) != END_DEVICE_PATH_TYPE) {
		PathSize += DevicePathNodeLength(Walker);
		Walker = NextDevicePathNode(Walker);
	}
	PathSize += DevicePathNodeLength(Walker);

	TmpDevPath = AllocatePool(PathSize);
	if (TmpDevPath == NULL) {
		return NULL;
	}
	CopyMem(TmpDevPath, PartDevPath, PathSize);

	/*
	 * Strip the last non-END node (the HD / partition node) so the
	 * remaining path identifies the parent physical-disk handle.
	 */
	Walker   = TmpDevPath;
	PrevNode = NULL;
	while (DevicePathType(Walker) != END_DEVICE_PATH_TYPE) {
		PrevNode = Walker;
		Walker = NextDevicePathNode(Walker);
	}
	if (PrevNode == NULL) {
		FreePool(TmpDevPath);
		return NULL;
	}
	PrevNode->Type    = END_DEVICE_PATH_TYPE;
	PrevNode->SubType = END_ENTIRE_DEVICE_PATH_SUBTYPE;
	SetDevicePathNodeLength(PrevNode, sizeof(EFI_DEVICE_PATH_PROTOCOL));

	Walker = TmpDevPath;
	Status = gBS->LocateDevicePath(&gEfiBlockIoProtocolGuid,
	                               &Walker, &ParentHandle);
	FreePool(TmpDevPath);
	if (EFI_ERROR(Status) || ParentHandle == NULL) {
		DEBUG((EFI_D_ERROR, "GetUfsHandle: cannot locate parent handle\n"));
		return NULL;
	}

	Status = gBS->HandleProtocol(ParentHandle,
	                             &gEfiBlockIoProtocolGuid,
	                             (VOID **)&ParentBlkIo);
	if (EFI_ERROR(Status) || ParentBlkIo == NULL) {
		DEBUG((EFI_D_ERROR, "GetUfsHandle: no BlockIo on parent handle\n"));
		return NULL;
	}

	UfsDev = UFS_DEV_FROM_BLOCKIO(ParentBlkIo);
	if (UfsDev->Signature != UFS_DEV_SIGNATURE) {
		DEBUG((EFI_D_ERROR, "GetUfsHandle: signature mismatch 0x%x\n",
		       UfsDev->Signature));
		return NULL;
	}

	DEBUG((EFI_D_ERROR, "GetUfsHandle: reusing UFSDxe handle %p\n",
	       UfsDev->DeviceHandle));
	return (struct ufs_handle *)UfsDev->DeviceHandle;
}

EFI_STATUS EFIAPI UFSFirmwareOps(
    IN EFI_OPLUS_STORAGE_PROTOCOL *This,
    IN EFI_BLOCK_IO_PROTOCOL *blockio,
    VOID *in1,
    VOID *in2
)
{
	int ret = 0;
	EFI_STATUS Status = EFI_NOT_STARTED;
	EFI_PHYSICAL_ADDRESS fw_buff_addr = 0;
	unsigned long long fw_offset = 0;
	struct ufs_handle *hUFS = NULL;
	uint64_t logo_partition_start_lba = 0;
	EFI_HANDLE PartitionHandle = NULL;
	EFI_PARTITION_INFO_PROTOCOL *PartInfo = NULL;

	if (NULL == This || NULL == blockio) {
		return EFI_INVALID_PARAMETER;
	}

	DEBUG ((EFI_D_ERROR, "BOOT: You are calling oplus UFSFirmwareOps function now.0x%x\n", blockio));

	PartitionHandle = find_handle_by_blockio(blockio);
	if (PartitionHandle == NULL) {
		DEBUG((EFI_D_ERROR, "Failed to find handle for BlockIo\n"));
		return EFI_NOT_FOUND;
	}

	Status = gBS->HandleProtocol(PartitionHandle, &gEfiPartitionInfoProtocolGuid,
	                             (VOID**)&PartInfo);
	if (EFI_ERROR(Status) || PartInfo == NULL) {
		DEBUG((EFI_D_ERROR, "Failed to get PartitionInfo protocol\n"));
		return EFI_NOT_FOUND;
	}

	logo_partition_start_lba = PartInfo->Info.Gpt.StartingLBA;

	hUFS = GetUfsHandleFromPartition(PartitionHandle);
	if (hUFS == NULL) {
		DEBUG((EFI_D_ERROR, "Failed to obtain UFS handle from UFSDxe\n"));
		return EFI_NOT_STARTED;
	}

	Status = gBS->AllocatePages(AllocateAnyPages, EfiBootServicesCode,
	                            EFI_SIZE_TO_PAGES(FIRMWARE_LENGTH_MAX), &fw_buff_addr);
	if (EFI_ERROR(Status)) {
		DEBUG((EFI_D_ERROR, "UEFI AllocatePages fail.\n"));
		return EFI_NOT_STARTED;
	}

	Status = EFI_NOT_STARTED;
	in2 = (VOID*)&logo_partition_start_lba;
	fw_offset = UNIFIED_RESERVE_UFS_FW_OFFSET;
	if (need_upgrade_ufs_fimware(hUFS, (in1 ? (*(unsigned long long*)in1) : INVALID_LBA),
	                             *(unsigned long long*)in2,
	                             fw_offset, fw_buff_addr) ||
	    need_upgrade_ufs_fimware(hUFS, (in1 ? (*(unsigned long long*)in1) : INVALID_LBA),
	                             *(unsigned long long*)in2,
	                             UNIFIED_RESERVE_UFS_FW_OFFSET2,
	                             fw_buff_addr)) {
		ret = ufs_firmware_update(hUFS, fw_buff_addr);
		if (ret == 0) {
			DEBUG((EFI_D_ERROR, "ufs FW upgrade success.\n"));
			Status = EFI_SUCCESS;
		}
	}
	gBS->FreePages(fw_buff_addr, EFI_SIZE_TO_PAGES(FIRMWARE_LENGTH_MAX));
	return Status;
}

EFI_STATUS
EFIAPI
OplusStorageEntry(
	IN EFI_HANDLE ImageHandle,
	IN EFI_SYSTEM_TABLE *SystemTable
)
{
	EFI_HANDLE handle = NULL;
	EFI_STATUS status;
	DEBUG((EFI_D_ERROR, "start init oplus storage entry.\n"));
	status = gBS->InstallMultipleProtocolInterfaces(&handle,
	                                                &gEfiOplusStorageProtocolGuid,
	                                                (void **)&gOplusStorage,
	                                                NULL,
	                                                NULL,
	                                                NULL);

	return status;
}
