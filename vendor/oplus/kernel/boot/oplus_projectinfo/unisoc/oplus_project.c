#include <linux/uaccess.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/fs.h>
#include <linux/soc/qcom/smem.h>
#include <linux/seq_file.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/syscalls.h>
#include <linux/version.h>
#include <linux/types.h>
#include <linux/string.h>
#include <linux/utsname.h>

#include <soc/oplus/boot/SMemUnisoc.h>
#include <soc/oplus/boot/oplus_project.h>
#include <soc/oplus/boot/oplus_project_data_ocdt.h>
#include <linux/mm.h>
#include <asm/pgtable.h>
#include <linux/err.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>

#define UINT2Ptr(n)        (void *)(uintptr_t)(n)
#define Ptr2UINT32(p)    (uintptr_t)(p)
#define PROJECT_VERSION            (0x1)
#define PCB_VERSION                (0x2)
#define RF_INFO                    (0x3)
#define MODEM_TYPE                (0x4)
#define OPLUS_BOOTMODE            (0x5)
/*
#define SECURE_TYPE                (0x6)
#define SECURE_STAGE            (0x7)
*/
#define OCP_NUMBER                (0x8)
#define SERIAL_NUMBER            (0x9)
#define ENG_VERSION                (0xA)
#define CONFIDENTIAL_STATUS        (0xB)
#define CDT_INTEGRITY            (0xC)
#define OPLUS_FEATURE            (0xD)
#define OPERATOR_NAME            (0xE)
#define PROJECT_TEST            (0x1F)
#define OPLUS_MIDPLAT_DEBUG


typedef struct _smem_header {
  uint32_t  header_size;
  uint8_t  * smem_entry_offset;
  uint8_t  * smem_region_offset;
  uint32_t  num_smem_entries;
  uint32_t  used_size;
  uint32_t  total_size;
}smem_header_t;

typedef struct _smem_entries {
  uint32_t  id;
  uint32_t  used;
  uint8_t * addr;
  uint32_t  size;
} smem_entry_t;

struct ocdt_ram_zone_t {
	phys_addr_t paddr;
	size_t size;
	void *vaddr;
	char *buffer;
};

/* Single copy from smem (header ProjectInfoOCDT is __packed, matches EDK2) */
static ProjectInfoOCDT *g_ProjectInfoOCDT = NULL;
static ProjectInfoOCDT local_ProjectInfoOCDT;
struct proc_dir_entry *oplus_info = NULL;
/* save the memory mapping information for later release */
static struct ocdt_ram_zone_t g_ocdt_ram_zone = {0};


static void *persistent_ram_vmap(phys_addr_t start, size_t size)
{
	struct page **pages;
	phys_addr_t page_start;
	unsigned int page_count;
	pgprot_t prot;
	unsigned int i;
	void *vaddr;

	page_start = start - offset_in_page(start);
	page_count = DIV_ROUND_UP(size + offset_in_page(start), PAGE_SIZE);

	prot = pgprot_noncached(PAGE_KERNEL);


	pages = kmalloc_array(page_count, sizeof(struct page *), GFP_KERNEL);
	if (!pages)
		return NULL;

	for (i = 0; i < page_count; i++) {
		phys_addr_t addr = page_start + i * PAGE_SIZE;

		pages[i] = pfn_to_page(addr >> PAGE_SHIFT);
	}
	vaddr = vmap(pages, page_count, VM_MAP, prot);
	kfree(pages);

	return vaddr;
}


static int persistent_ram_buffer_map(phys_addr_t start, size_t size,
		struct ocdt_ram_zone_t *ocdtrz)
{
	ocdtrz->paddr = start;
	ocdtrz->size = size;

	ocdtrz->vaddr = persistent_ram_vmap(start, size);

	if (!ocdtrz->vaddr) {
		pr_err("%s: Failed to map 0x%llx pages at 0x%llx\n", __func__,
			(unsigned long long)size, (unsigned long long)start);
		return -ENOMEM;
	}

	ocdtrz->buffer = ocdtrz->vaddr + offset_in_page(start);
	return 0;
}


/* 
 * Read ProjectInfoOCDT from smem 
 * (EDK2: single block id 1, Version + nDataBCDT + nDataSCDT + nDataECDT)
 */
static void init_project_version(void)
{
	if (g_ProjectInfoOCDT) {
		return;
	}

	if (g_ocdt_ram_zone.vaddr) {
		vunmap(g_ocdt_ram_zone.vaddr);
		memset(&g_ocdt_ram_zone, 0, sizeof(g_ocdt_ram_zone));
	}

	if (persistent_ram_buffer_map((phys_addr_t)SMEM_ADDR,
								MAX_SMEM_SIZE,
								&g_ocdt_ram_zone)) {
		pr_err("Failed to map RAM zone\n");
		return;
	}

	if (!g_ocdt_ram_zone.buffer) {
		pr_err("ocdtram.buffer is NULL after mapping!\n");
		return;
	}

	if ((uintptr_t)g_ocdt_ram_zone.buffer + sizeof(smem_header_t) >
	    (uintptr_t)g_ocdt_ram_zone.vaddr + g_ocdt_ram_zone.size) {
		pr_err("SMEM header exceeds mapped region!\n");
		vunmap(g_ocdt_ram_zone.vaddr);
		memset(&g_ocdt_ram_zone, 0, sizeof(g_ocdt_ram_zone));
		return;
	}

	smem_header_t *header = (smem_header_t *)g_ocdt_ram_zone.buffer;
	if (!header) {
		pr_err("SMEM header is NULL!\n");
		vunmap(g_ocdt_ram_zone.vaddr);
		memset(&g_ocdt_ram_zone, 0, sizeof(g_ocdt_ram_zone));
		return;
	}

	phys_addr_t project_phys_addr = (phys_addr_t)header->smem_region_offset;
	if (project_phys_addr < (phys_addr_t)SMEM_ADDR ||
		project_phys_addr >= (phys_addr_t)SMEM_ADDR + MAX_SMEM_SIZE) {
		pr_err("Invalid project_phys_addr: 0x%llx\n",
				(unsigned long long)project_phys_addr);
		vunmap(g_ocdt_ram_zone.vaddr);
		memset(&g_ocdt_ram_zone, 0, sizeof(g_ocdt_ram_zone));
		return;
	}

	uintptr_t offset_from_base = project_phys_addr - (phys_addr_t)SMEM_ADDR;
	if (offset_from_base >= MAX_SMEM_SIZE) {
		pr_err("offset_from_base exceeds MAX_SMEM_SIZE: %lu\n",
				(unsigned long)offset_from_base);
		vunmap(g_ocdt_ram_zone.vaddr);
		memset(&g_ocdt_ram_zone, 0, sizeof(g_ocdt_ram_zone));
		return;
	}

	/* 
     * Single block at region base 
     * ProjectInfoOCDT from header (__packed, matches EDK2)
     */
	uint8_t *ocdt_base = g_ocdt_ram_zone.buffer + offset_from_base;
	if ((uintptr_t)ocdt_base + sizeof(ProjectInfoOCDT) >
	    (uintptr_t)g_ocdt_ram_zone.vaddr + g_ocdt_ram_zone.size) {
		pr_err("ProjectInfoOCDT exceeds mapped region!\n");
		vunmap(g_ocdt_ram_zone.vaddr);
		memset(&g_ocdt_ram_zone, 0, sizeof(g_ocdt_ram_zone));
		return;
	}

	memset(&local_ProjectInfoOCDT, 0, sizeof(local_ProjectInfoOCDT));
	memcpy(&local_ProjectInfoOCDT, ocdt_base, sizeof(ProjectInfoOCDT));
	g_ProjectInfoOCDT = &local_ProjectInfoOCDT;

	pr_err("OCDT info: Version:%d Project:%d Dtsi:%d Audio:%d\n",
		g_ProjectInfoOCDT->Version,
		g_ProjectInfoOCDT->nDataBCDT.ProjectNo,
		g_ProjectInfoOCDT->nDataBCDT.DtsiNo,
		g_ProjectInfoOCDT->nDataBCDT.AudioIdx);
	pr_err("Engineering cdt: Version:%d IsConfidential:%d\n",
		g_ProjectInfoOCDT->nDataECDT.Version,
		g_ProjectInfoOCDT->nDataECDT.Is_confidential);
}

static bool cdt_integrity = false;
static int __init cdt_setup(char *str)
{
	if (str[0] == '1')
		cdt_integrity = true;

	return 1;
}
__setup("cdt_integrity=", cdt_setup);

unsigned int get_project(void)
{
	init_project_version();
	return g_ProjectInfoOCDT ? g_ProjectInfoOCDT->nDataBCDT.ProjectNo : 0;
}
EXPORT_SYMBOL(get_project);

unsigned int get_PCB_Version(void)
{
	init_project_version();
	return g_ProjectInfoOCDT ? g_ProjectInfoOCDT->nDataSCDT.PCB : (unsigned int)-EINVAL;
}
EXPORT_SYMBOL(get_PCB_Version);

unsigned int get_Oplus_Boot_Mode(void)
{
	init_project_version();
	return g_ProjectInfoOCDT ? g_ProjectInfoOCDT->nDataSCDT.OplusBootMode : 0;
}
EXPORT_SYMBOL(get_Oplus_Boot_Mode);

int32_t get_Modem_Version(void)
{
	init_project_version();
	return g_ProjectInfoOCDT ? (int32_t)g_ProjectInfoOCDT->nDataSCDT.RF : -EINVAL;
}
EXPORT_SYMBOL(get_Modem_Version);

int32_t get_Operator_Version(void)
{
	init_project_version();
	return g_ProjectInfoOCDT ? (int32_t)g_ProjectInfoOCDT->nDataSCDT.Operator : -EINVAL;
}
EXPORT_SYMBOL(get_Operator_Version);

unsigned int get_eng_version(void)
{
	init_project_version();
	return g_ProjectInfoOCDT ? g_ProjectInfoOCDT->nDataECDT.Version : (unsigned int)-EINVAL;
}
EXPORT_SYMBOL(get_eng_version);

bool is_confidential(void)
{
	init_project_version();
	return g_ProjectInfoOCDT ? (bool)g_ProjectInfoOCDT->nDataECDT.Is_confidential : false;
}
EXPORT_SYMBOL(is_confidential);

static void dump_oplus_feature(struct seq_file *s)
{
	int i;

	init_project_version();
	if (!g_ProjectInfoOCDT)
		return;
	for (i = 0; i < FEATURE_COUNT; i++)
		seq_printf(s, "%u\t", g_ProjectInfoOCDT->nDataBCDT.Feature[i]);
	seq_printf(s, "\n");
}

static void dump_eng_version(struct seq_file *s)
{
	seq_printf(s, "%d", get_eng_version());
	return;
}

static void dump_confidential_status(struct seq_file *s)
{
	seq_printf(s, "%d", is_confidential());
	return;
}

static int project_read_func(struct seq_file *s, void *v)
{
    void *p = s->private;

    switch (Ptr2UINT32(p)) {
    case PROJECT_VERSION:
    /*
     * modify for compatible of hexadecimal project model
     */
        if (get_project() > 0x20000) {
            seq_printf(s, "%X", get_project());
        } else {
            seq_printf(s, "%d", get_project());
        }
        break;

    case PCB_VERSION:
        seq_printf(s, "%d", get_PCB_Version());
        break;

    case OPLUS_BOOTMODE:
        seq_printf(s, "%d", get_Oplus_Boot_Mode());
        break;

    case MODEM_TYPE:
    case RF_INFO:
        seq_printf(s, "%d", get_Modem_Version());
        break;

    case ENG_VERSION:
        dump_eng_version(s);
        break;

    case CONFIDENTIAL_STATUS:
        dump_confidential_status(s);
        break;
    /*
    case OCP_NUMBER:
        dump_ocp_info(s);
        break;
    case SERIAL_NUMBER:
        dump_serial_info(s);
        break;
    case CDT_INTEGRITY:
        seq_printf(s, "%d", cdt_integrity);
        break;
    */
    case OPLUS_FEATURE:
        dump_oplus_feature(s);
        break;
    case OPERATOR_NAME:
        seq_printf(s, "%d", get_Operator_Version());
        break;

    default:
        seq_printf(s, "not support\n");
        break;
    }

    return 0;
}

static int projects_open(struct inode *inode, struct file *file)
{
	return single_open(file, project_read_func, PDE_DATA(inode));
}

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0))
static const struct proc_ops project_info_fops = {
	.proc_open  = projects_open,
	.proc_read  = seq_read,
	.proc_release = single_release,
	.proc_lseek  = seq_lseek,
};
#else
static const struct file_operations project_info_fops = {
	.owner = THIS_MODULE,
	.open  = projects_open,
	.read  = seq_read,
	.release = single_release,
};
#endif

static int __init oplus_project_init(void)
{
    struct proc_dir_entry *p_entry;

    oplus_info = proc_mkdir("oplusVersion", NULL);

    if (!oplus_info) {
        goto error_init;
    }

#ifdef CONFIG_OPLUS_FEATURE_CDT
	cdt_setup(cdt);
#else
    cdt_setup("1");
#endif

    p_entry = proc_create_data("prjName",
                                S_IRUGO,
                                oplus_info,
                                &project_info_fops,
                                UINT2Ptr(PROJECT_VERSION));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("pcbVersion",
                                S_IRUGO,
                                oplus_info,
                                &project_info_fops,
                                UINT2Ptr(PCB_VERSION));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("oplusBootmode",
                                S_IRUGO,
                                oplus_info,
                                &project_info_fops,
                                UINT2Ptr(OPLUS_BOOTMODE));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("RFType",
                                S_IRUGO,
                                oplus_info,
                                &project_info_fops,
                                UINT2Ptr(RF_INFO));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("operatorName",
                                S_IRUGO,
                                oplus_info,
                                &project_info_fops,
                                UINT2Ptr(OPERATOR_NAME));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("engVersion",
                                S_IRUGO,
                                oplus_info,
                                &project_info_fops,
                                UINT2Ptr(ENG_VERSION));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("isConfidential",
                                S_IRUGO, oplus_info,
                                &project_info_fops,
                                UINT2Ptr(CONFIDENTIAL_STATUS));
    if (!p_entry)
        goto error_init;
/*
    p_entry = proc_create_data("ocp", S_IRUGO, oplus_info, &project_info_fops, UINT2Ptr(OCP_NUMBER));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("serialID", S_IRUGO, oplus_info, &project_info_fops, UINT2Ptr(SERIAL_NUMBER));
    if (!p_entry)
        goto error_init;

    p_entry = proc_create_data("cdt", S_IRUGO, oplus_info, &project_info_fops, UINT2Ptr(CDT_INTEGRITY));
    if (!p_entry)
        goto error_init;*/

    p_entry = proc_create_data("feature", S_IRUGO, oplus_info,
                                 &project_info_fops, UINT2Ptr(OPLUS_FEATURE));
    if (!p_entry)
        goto error_init;

    return 0;

error_init:
    remove_proc_entry("oplusVersion", NULL);
    return -ENOENT;
}

arch_initcall(oplus_project_init);

MODULE_DESCRIPTION("OPLUS project version");
MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Joshua");
