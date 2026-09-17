/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2023 MediaTek Inc.
 */

#ifndef _UFS_MEDIATEK_SYSFS_H
#define _UFS_MEDIATEK_SYSFS_H

void ufs_mtk_init_sysfs(struct ufs_hba *hba);
void ufs_mtk_remove_sysfs(struct ufs_hba *hba);
void init_wb_flush_sysfs(struct ufs_hba *hba);

/* fDataMigrationEn flag (UFS spec IDN 0x81, write-only / volatile) */
#define UFS_QUERY_FLAG_IDN_DATA_MIGRATION_EN	((enum flag_idn)0x81)

/* fDataMigrationMode flag (UFS spec IDN 0x82, read-only / volatile) */
#define UFS_QUERY_FLAG_IDN_DATA_MIGRATION_MODE	((enum flag_idn)0x82)

/* bAvailableDataMigrationSize attr (UFS spec IDN 0x81, read-only, 1 byte) */
#define UFS_QUERY_ATTR_IDN_AVAIL_DATA_MIGRATION_SZ	((enum attr_idn)0x81)

/* UFS query flag control (WB, data migration, etc.) */
int ufs_query_flag_get(struct ufs_hba *hba, enum flag_idn idn, bool *flag);
int ufs_query_flag_set(struct ufs_hba *hba, enum flag_idn idn, bool enable);

#endif /* _UFS_MEDIATEK_SYSFS_H */

