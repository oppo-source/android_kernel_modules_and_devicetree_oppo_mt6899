// SPDX-License-Identifier: GPL-2.0-only
/*===========================================================================
#  Copyright (c) 2021, OPPO Technologies Inc. All rights reserved.
===========================================================================

                              EDIT HISTORY

 when       who        what, where, why
 --------   ---        ----------------------------------------------------------
 06/24/21   Yang.Wang   Created file
=============================================================================*/
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/string.h>
#include <linux/export.h>
#include <linux/stddef.h>

#include <soc/oplus/dfr/oplus_pmic_info_unisoc.h>

#define pmic_info_pr(fmt, ...) \
	pr_info("[PMIC_INFO] " fmt, ##__VA_ARGS__)

/* 
 * DDR memory layout:
 * [Header: pmic_magic, log_count, chip_code, log_count_bak]
 * [PMICRegStruct array: PMICRegStruct[MAX_HISTORY_COUNT][PM_MAX_NUM_PMICS]]
 * 
 * Note: pmic_record array in PMICHistoryKernelStruct is pointer array,
 * not actual data in DDR memory
 * Header fields are accessed via PMICHistoryKernelStruct pointer
 */

struct pmic_dump_data {
	/* memremap with MEMREMAP_WB maps DDR memory, not __iomem */
	void *pmic_mem;
	struct kobject *pmic_kobj;
	resource_size_t mem_size;  /* Size of mapped memory from resource_size(&r) */
};

static struct PMICHistoryKernelStruct pmic_history, *pmic_history_ptr;
/* memremap with MEMREMAP_WB returns normal memory pointer, not __iomem */
/* pmic_dump_header points to header in DDR memory (first 4 fields of PMICHistoryKernelStruct) */
static struct PMICHistoryKernelStruct *pmic_dump_header;
/* pmic_info points to PMICRegStruct array in DDR memory: PMICRegStruct[MAX_HISTORY_COUNT][PM_MAX_NUM_PMICS] */
static struct PMICRegStruct (*pmic_info)[PM_MAX_NUM_PMICS];
/* Global pointer to current pmic_dump_data for sysfs access */
static struct pmic_dump_data *g_pmic_dump;
/* Flag to track if populate_pmic_history succeeded */
static bool pmic_history_populated;

#if 0
/*
 * Return Value:
 *  0-15: bitmap for valid hist info   16-31: valid number 
 */
static int find_valid_pmic_info(struct PMICRegStruct (*info_array)[PM_MAX_NUM_PMICS])
{
	int i = 0;
	int num = 0;
	int ret = 0;

	if (!info_array)
		return 0;

	for (i = 0; i < MAX_HISTORY_COUNT; i++) {
		/* Check first PMIC's is_valid field */
		if (info_array[i][0].is_valid == DATA_VALID_FLAG) {
			num++;
			ret = ret | BIT(i);
		}
	}
	ret = (ret & 0xffff) | (num << 16);
	return ret;
}

#define LOW16(x)   ((u16)((x) & 0xFFFF))
#define HIGH16(x)  ((u16)(((x) >> 16) & 0xFFFF))
#endif

static void pmic_show(struct PMICHistoryKernelStruct *pmic_history_ptr, char *buf,
		      int *len, size_t size, u32 pmic_history_count)
{
	u32 hist_num;
	struct PMICRecordKernelStruct *pmic_first_record;
	struct PMICRegStruct *pmic_reg_value;
	int i;
	int remaining;

	if (!pmic_history_ptr || !buf || !len) {
		pmic_info_pr("pmic_show failed, ptr %p buf %p len %p.\n", pmic_history_ptr, buf, len);
		return;
	}

	for (hist_num = 0; hist_num < pmic_history_count && hist_num < MAX_HISTORY_COUNT;
	     hist_num++) {
		/* pmic_record is now an array, not pointer array */
		pmic_first_record = &pmic_history_ptr->pmic_record[hist_num];

		pmic_reg_value = pmic_first_record->pmic_pon_poff_reason[0];
		if (!pmic_reg_value) {
			pmic_info_pr("pmic_show, hist_num %u pmic_reg_value NULL.\n", hist_num);
			continue;
		}
		if (DATA_VALID_FLAG != pmic_reg_value->is_valid) {
			pmic_info_pr("pmic_show, hist_num %u is_valid %u.\n", hist_num, pmic_reg_value->is_valid);
			continue;
		}

		remaining = size - *len;
		if (remaining <= 0) {
			pmic_info_pr("pmic_show, remaining %d.\n", remaining);
			break;
		}
		pmic_info_pr("show_pon_reason = %u|%s\n", pmic_reg_value->porsrc,
			     pmic_reg_value->reboot_reason);
		pmic_info_pr("show_poff_reason = %u|%u|%s\n", pmic_reg_value->poroff,
			     pmic_reg_value->poroff2, pmic_reg_value->pwroff_reason);

		*len += snprintf(buf + *len, remaining, "PMIC->pon_reason|%u|0x%02X|:%s\n",
				 hist_num, pmic_reg_value->porsrc,
				 pmic_reg_value->reboot_reason);

		remaining = size - *len;
		if (remaining <= 0)
			break;

		*len += snprintf(buf + *len, remaining, "PMIC->poff_reason|%u|0x%x|:%s\n",
				 hist_num, pmic_reg_value->poroff,
				 pmic_reg_value->pwroff_reason);

		remaining = size - *len;
		if (remaining <= 0)
			break;

		*len += snprintf(buf + *len, remaining, "PMIC->poff_reason2|%u|0x%x|:%s\n",
				 hist_num, pmic_reg_value->poroff2,
				 pmic_reg_value->pwroff_reason);

		remaining = size - *len;
		if (remaining <= 0)
			break;

		*len += snprintf(buf + *len, remaining, "PMIC->dcdc_status|%u|0x%x|:%s\n",
				 hist_num, pmic_reg_value->dcdc_status, "closed_source");

		remaining = size - *len;
		if (remaining <= 0)
			break;

		*len += snprintf(buf + *len, remaining, "PMIC->ldo_status|%u|0x%x|:%s\n",
				 hist_num, pmic_reg_value->ldo_status, "closed_source");

		for (i = 0; i < LDO_SOCP_LEN; i++) {
			remaining = size - *len;
			if (remaining <= 0)
				break;

			*len += snprintf(buf + *len, remaining,
					"PMIC->ldo_socp%d|%u|0x%llx|:%s\n",
					i, hist_num, pmic_reg_value->ldo_socp[i],
					"closed_source");
		}

		remaining = size - *len;
		if (remaining <= 0)
			break;

		*len += snprintf(buf + *len, remaining, "PMIC->porrstmon|%u|0x%x|:%s\n",
				 hist_num, pmic_reg_value->porrstmon, "closed_source");

		remaining = size - *len;
		if (remaining <= 0)
			break;

		*len += snprintf(buf + *len, remaining, "PMIC->smplctl|%u|0x%x|:%s\n",
				 hist_num, pmic_reg_value->smplctl, "closed_source");
	}
}

/*
 * Format PMIC information into a buffer
 */
static int format_pmic_info_history(char *buf, size_t size)
{
	int len = 0;

	if (!pmic_info)
		return snprintf(buf, size, "PMIC|0|0x00|0x0000|pmic info null\n");
	if (!pmic_history_ptr)
		return snprintf(buf, size, "PMIC|0|0x00|0x0000|pmic history ptr null\n");
	if (!pmic_history_populated)
		return snprintf(buf, size, "PMIC|0|0x00|0x0000|populate failed\n");

	/* Check if PMIC history is valid */
	if (!pmic_history_ptr->log_count) {
		return snprintf(buf, size, "PMIC|0|0x00|0x0000|logcount 0\n");
	}

	len += snprintf(buf + len, size - len, "PMIC->pmic_history_count = %u\n",
			pmic_history_ptr->log_count);
	len += snprintf(buf + len, size - len, "PMIC->chip_code = %x\n",
			pmic_history_ptr->chip_code);

	pmic_info_pr("pmic_history_count = %d\n", pmic_history_ptr->log_count);
	pmic_info_pr("chip_code = %d\n", pmic_history_ptr->chip_code);
	pmic_show(pmic_history_ptr, buf, &len, size, pmic_history_ptr->log_count);

	return len;
}

static int populate_pmic_history(void)
{
	int i;
	bool chip_code_set = false;

	if (!pmic_dump_header || !pmic_info) {
		pmic_info_pr("Invalid pmic dump pointer: header %p, info %p, expected non-NULL\n",
			     pmic_dump_header, pmic_info);
		return -EINVAL;
	}

	/* Data is already in DDR memory, copy header and set pointers */
	/* Verify magic number */
	if (pmic_dump_header->pmic_magic != PMIC_INFO_MAGIC) {
		pmic_info_pr("Invalid PMIC magic: 0x%lx, expected 0x%llx\n",
			     (unsigned long)pmic_dump_header->pmic_magic,
			     (unsigned long long)PMIC_INFO_MAGIC);
		return -EINVAL;
	}

	if (pmic_dump_header->log_count > MAX_HISTORY_COUNT || !pmic_dump_header->log_count) {
		pmic_info_pr("Invalid PMIC log count: %u, expected max %u min 1\n",
			     pmic_dump_header->log_count, MAX_HISTORY_COUNT);
		return -EINVAL;
	}

	/* Copy header data from DDR memory to local structure */
	pmic_history.pmic_magic = pmic_dump_header->pmic_magic;
	pmic_history.log_count = pmic_dump_header->log_count;
	pmic_history.chip_code = pmic_dump_header->chip_code;
	pmic_history.log_count_bak = pmic_dump_header->log_count_bak;

	/* Initialize record array pointers to point directly to DDR memory */
	/* pmic_record is pointer array, set pointers to actual PMICRegStruct data in DDR */
	for (i = 0; i < pmic_dump_header->log_count; i++) {
		int j;
		/* Set pointers for all PMICs */
		for (j = 0; j < PM_MAX_NUM_PMICS; j++) {
			pmic_history.pmic_record[i].pmic_pon_poff_reason[j] = &pmic_info[i][j];
		}
	}

	/* If chip_code is 0, try to get it from first valid PMIC */
	if (pmic_history.chip_code == 0) {
		for (i = 0; i < MAX_HISTORY_COUNT && !chip_code_set; i++) {
			if (pmic_info[i][0].is_valid == DATA_VALID_FLAG) {
				/* Use chip_id from the first valid PMIC as chip_code */
				pmic_history.chip_code = pmic_info[i][0].chip_id;
				chip_code_set = true;
			}
		}
	}

	pmic_history_ptr = &pmic_history;
	return 0;
}

/*
 * Sysfs show function for pmic_monitor
 * Path: /sys/pmic_info/pmic_monitor
 */
static ssize_t pmic_monitor_show(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 char *buf)
{
	struct pmic_dump_data *pmic_dump;
	int ret;

	/* Get pmic_dump_data from global pointer */
	pmic_dump = g_pmic_dump;
	if (!pmic_dump || !pmic_dump->mem_size) {
		return snprintf(buf, PAGE_SIZE, "PMIC|0|0x00|0x0000|no pmic dump mem found\n");
	}

	/* Directly output to buf parameter, no need for intermediate buffer */
	ret = format_pmic_info_history(buf, PAGE_SIZE);
	if (ret < 0)
		return ret;

	pmic_info_pr("pmic_monitor read\n");
	return ret;
}

/*
 * Sysfs attribute definition
 */
static struct kobj_attribute pmic_monitor_attr =
	__ATTR(pmic_monitor, 0444, pmic_monitor_show, NULL);

static struct attribute *pmic_info_attrs[] = {
	&pmic_monitor_attr.attr,
	NULL,
};

static struct attribute_group pmic_info_attr_group = {
	.attrs = pmic_info_attrs,
};

/*
 * Create sysfs interface
 * Creates /sys/pmic_info/ directory and pmic_monitor file
 */
static int sprd_pmic_dump_sysfs_create(struct pmic_dump_data *pmic_dump)
{
	int ret;

	/* Create /sys/pmic_info/ directory */
	pmic_dump->pmic_kobj = kobject_create_and_add("pmic_info", NULL);
	if (!pmic_dump->pmic_kobj) {
		pmic_info_pr("failed to create pmic_info kobject\n");
		return -ENOMEM;
	}

	/* Create pmic_monitor file under /sys/pmic_info/ */
	ret = sysfs_create_group(pmic_dump->pmic_kobj, &pmic_info_attr_group);
	if (ret) {
		pmic_info_pr("failed to create sysfs group\n");
		kobject_put(pmic_dump->pmic_kobj);
		return ret;
	}

	pmic_info_pr("sysfs interface created: /sys/pmic_info/pmic_monitor\n");
	return 0;
}

/*
 * Remove sysfs interface
 */
static void sprd_pmic_dump_sysfs_remove(struct pmic_dump_data *pmic_dump)
{
	if (pmic_dump->pmic_kobj) {
		sysfs_remove_group(pmic_dump->pmic_kobj,
				   &pmic_info_attr_group);
		kobject_put(pmic_dump->pmic_kobj);
		pmic_dump->pmic_kobj = NULL;
	}
}

static int sprd_pmic_info_probe(struct platform_device *pdev)
{
	struct pmic_dump_data *pmic_dump;
	struct device_node *np;
	struct resource r;
	resource_size_t size, size_target;
	int ret;

	pmic_dump = devm_kzalloc(&pdev->dev, sizeof(*pmic_dump), GFP_KERNEL);
	if (!pmic_dump) {
		pmic_info_pr("No memory\n");
		return -ENOMEM;
	}

	np = of_parse_phandle(pdev->dev.of_node, "sprd,pmic-dump-mem", 0);
	if (!np) {
		pmic_info_pr("No sprd,pmic-dump-mem specified\n");
		return -EINVAL;
	}

	ret = of_address_to_resource(np, 0, &r);
	of_node_put(np);
	if (ret) {
		pmic_info_pr("of_address_to_resource failed\n");
		return ret;
	}

	size = resource_size(&r);
	/* Verify memory size: header + PMICRegStruct array */
	size_target = PMIC_HISTORY_HEADER_OFFSET +
		      MAX_HISTORY_COUNT * PM_MAX_NUM_PMICS * sizeof(struct PMICRegStruct);
	if (size_target > size) {
		pmic_info_pr("rmem size %llu < required %llu\n",
			     (unsigned long long)size, (unsigned long long)size_target);
		return -ENOMEM;
	}

	pmic_dump->pmic_mem = memremap(r.start, size, MEMREMAP_WB);
	if (!pmic_dump->pmic_mem) {
		pmic_info_pr("memremap failed\n");
		return -ENOMEM;
	}

	/* Save memory size for later use */
	pmic_dump->mem_size = size;

	/* 
	 * DDR memory layout:
	 * [Header: pmic_magic, log_count, chip_code, log_count_bak]
	 * [PMICRegStruct array: PMICRegStruct[MAX_HISTORY_COUNT][PM_MAX_NUM_PMICS]]
	 * 
	 * Note: pmic_record array in PMICHistoryKernelStruct is pointer array,
	 * not actual data in DDR memory
	 * Use PMICHistoryKernelStruct pointer to access header fields
	 */
	pmic_dump_header = (struct PMICHistoryKernelStruct *)pmic_dump->pmic_mem;

	/* pmic_info points to PMICRegStruct array after header */
	pmic_info = (struct PMICRegStruct (*)[PM_MAX_NUM_PMICS])
		    ((char *)pmic_dump_header + PMIC_HISTORY_HEADER_OFFSET);

	/* Create sysfs interface */
	ret = sprd_pmic_dump_sysfs_create(pmic_dump);
	if (ret) {
		pmic_info_pr("failed to create sysfs interface\n");
		memunmap(pmic_dump->pmic_mem);
		return ret;
	}

	platform_set_drvdata(pdev, pmic_dump);

	/* Set global pointer for sysfs access */
	g_pmic_dump = pmic_dump;
	pmic_history_populated = false;

	ret = populate_pmic_history();
	if (ret) {
		pmic_info_pr("failed to populate PMIC history\n");
		/* Keep sysfs interface and g_pmic_dump so show function can display error */
		/* pmic_history_populated remains false, show will output "populate failed" */
		/* Return 0 to keep driver loaded, allowing show to report the error */
		return 0;
	}

	pmic_history_populated = true;
	pmic_info_pr("PMIC dump driver probed successfully\n");
	return 0;
}

/*
 * Get PMIC history structure pointer
 * This function is exported for other kernel modules
 */
struct PMICHistoryKernelStruct *get_pmic_history(void)
{
	return pmic_history_ptr;
}
EXPORT_SYMBOL(get_pmic_history);

static int sprd_pmic_info_remove(struct platform_device *pdev)
{
	struct pmic_dump_data *pmic_dump = platform_get_drvdata(pdev);

	if (pmic_dump) {
		sprd_pmic_dump_sysfs_remove(pmic_dump);
		if (pmic_dump->pmic_mem)
			memunmap(pmic_dump->pmic_mem);
		g_pmic_dump = NULL;
		pmic_history_populated = false;
	}

	pmic_info_pr("PMIC dump driver removed\n");
	return 0;
}

static const struct of_device_id sprd_pmic_info_match[] = {
	{.compatible = "oplus,pmic-info"},
	{},
};
MODULE_DEVICE_TABLE(of, sprd_pmic_info_match);

static struct platform_driver sprd_pmic_info_driver = {
	.probe = sprd_pmic_info_probe,
	.remove = sprd_pmic_info_remove,
	.driver = {
		.name = "oplus-pmic-info",
		.of_match_table = sprd_pmic_info_match,
	},
};

module_platform_driver(sprd_pmic_info_driver);

MODULE_DESCRIPTION("OPLUS PMIC Monitor Driver for Unisoc Platform");
MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("OPPO Technologies Inc.");
