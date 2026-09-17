/**
@file    OplusStorageDxe.h
@brief   Universal Flash Storage (UFS) DXE Header File

This file contains the definitions of the constants, data structures,
and interfaces for the OplusStorage driver in UEFI.

 Copyright (c) 2013 - 2018, 2021,2022 OPLUS All rights reserved.
**/

 /*=============================================================================
                               EDIT HISTORY


 when            who   what, where, why
 ----------      ---   -----------------------------------------------------------
2023-5-26   zhoumaowei Add for decoupling of ufs drivers
 =============================================================================*/

#ifndef _OPLUSSTORAGEDXE_H_
#define _OPLUSSTORAGEDXE_H_

#include <Protocol/OplusStorage.h>
#include <Protocol/BlockIo.h>

/*
 * Minimal mirror of UFS_DEV from QcomPkg/Drivers/UFSDxe/UFS.h.
 * Only fields up to and including BlkIo are declared; this is
 * sufficient for BASE_CR to compute the correct base address and
 * to access Signature / DeviceHandle without pulling in
 * Qualcomm-specific protocol headers.
 *
 * Field order and types MUST stay in sync with the real UFS_DEV.
 */
#define UFS_DEV_SIGNATURE  SIGNATURE_32 ('u', 'f', 's', ' ')

typedef struct {
  UINT32                     Signature;
  EFI_HANDLE                 ClientHandle;
  EFI_HANDLE                 DeviceHandle;  /* struct ufs_handle * */
  EFI_BLOCK_IO_PROTOCOL      BlkIo;
} UFS_DEV_BLKIO;

#define UFS_DEV_FROM_BLOCKIO(a)  BASE_CR (a, UFS_DEV_BLKIO, BlkIo)

EFI_STATUS EFIAPI UFSFirmwareOps(
  IN EFI_OPLUS_STORAGE_PROTOCOL *This,
  IN EFI_BLOCK_IO_PROTOCOL *blockio,
  VOID *in1,
  VOID *in2
);

#endif /* _OPLUSSTORAGEDXE_H_ */
