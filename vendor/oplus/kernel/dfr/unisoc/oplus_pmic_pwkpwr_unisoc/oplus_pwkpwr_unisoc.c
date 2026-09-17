#include <linux/proc_fs.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/debugfs.h>
#include <linux/version.h>
#include <linux/regmap.h>
#include <linux/module.h>

/*
 * SC2730 7s reset mask
 */
#define BIT_KEY2_7S_RST_EN              BIT(9)
#define BIT_PBINT_7S_RST_SWMODE         BIT(8)
#define BITS_PBINT_7S_RST_THRESHOLD(x)  (((x) & 0xF) << 4)
#define BIT_PBINT_7S_RST_DISABLE        BIT(1)
#define BIT_PBINT_7S_RST_MODE           BIT(0)

/*
 * ump96xx 7s reset lock
 */
#define CONFIG_7S_WR_PROTECT_DISABLE    0x03991
#define CONFIG_7S_WR_PROTECT_EN         0x03990
#define BIT_POR_WR_PROT_VALUE(x)        GENMASK(14, 0)
#define BIT_POR_WR_PROT                 BIT(15)

#define PWKPWR_DISABLE	 (0)
#define PWKPWR_ENABLE	 (1)
#define MODULE_DISABLE   (1)
#define MODULE_ENABLE    (0)
#define KEY_MODE_DISABLE (0)
#define KEY_MODE_ENABLE  (1)
#define RESET_MODE_WARM  (0)
#define LONG_PRESS_MODE  (1)

#define PWD_TAG "[POWERKEYDUMP]"
#define PWD_ERR(fmt, ...) printk(KERN_ERR PWD_TAG pr_fmt(fmt), ##__VA_ARGS__)

struct sprd_7sreset_priv {
        unsigned long chip_ver;
        u32 reg_wr_protect;
};

struct sprd_7sreset {
        struct device *dev;
        struct regmap *reg_map;
        u32 reg_7s_ctrl;
        const struct sprd_7sreset_priv *priv;
};

extern struct sprd_7sreset *sys_reset_dev;

static int sprd_por_wr_7s_control_unlock(int enable)
{
        int ret;
        u32 r_val;

	if (!sys_reset_dev)
		return -EINVAL;

        if (enable) {
                regmap_update_bits(sys_reset_dev->reg_map,
                                          sys_reset_dev->priv->reg_wr_protect,
                                          CONFIG_7S_WR_PROTECT_DISABLE,
                                          BIT_POR_WR_PROT_VALUE(~0U));
        } else {
                regmap_update_bits(sys_reset_dev->reg_map,
                                          sys_reset_dev->priv->reg_wr_protect,
                                          CONFIG_7S_WR_PROTECT_EN,
                                          BIT_POR_WR_PROT_VALUE(~0U));
        }

        ret = regmap_read(sys_reset_dev->reg_map,
                          sys_reset_dev->priv->reg_wr_protect, &r_val);
        if (ret)
                return ret;

        r_val = r_val & BIT_POR_WR_PROT;
        if (!!r_val != enable)
                return -EINVAL;

        return 0;
}

static int sprd_7sreset_disable(int disable)
{
        int ret;

	if (!sys_reset_dev)
		return -EINVAL;

        if (sys_reset_dev->priv->reg_wr_protect) {
                ret = sprd_por_wr_7s_control_unlock(true);
                if (ret)
                        return -EINVAL;
        }
        if (disable)
                ret = regmap_update_bits(sys_reset_dev->reg_map,
                                         sys_reset_dev->reg_7s_ctrl,
                                         BIT_PBINT_7S_RST_DISABLE,
                                         BIT_PBINT_7S_RST_DISABLE);
        else
                ret = regmap_update_bits(sys_reset_dev->reg_map,
                                         sys_reset_dev->reg_7s_ctrl,
                                         BIT_PBINT_7S_RST_DISABLE, 0);

        if (sys_reset_dev->priv->reg_wr_protect)
                ret = sprd_por_wr_7s_control_unlock(false);

        return ret;
}

static int sprd_7sreset_is_disable(void)
{
        int ret;
        u32 r_val = 0;

	if (!sys_reset_dev)
		return -EINVAL;

        ret = regmap_read(sys_reset_dev->reg_map,
                          sys_reset_dev->reg_7s_ctrl, &r_val);
        if (ret)
                return ret;

        return !!(r_val & BIT_PBINT_7S_RST_DISABLE);
}

static int sprd_7sreset_set_keymode(int mode)
{
        u32 reg;
        int ret, mask;

	if (!sys_reset_dev)
		return -EINVAL;

        if (sys_reset_dev->priv->reg_wr_protect) {
                ret = sprd_por_wr_7s_control_unlock(true);
                if (ret)
                        return -EINVAL;
        }

        reg = sys_reset_dev->reg_7s_ctrl;
        mask = BIT_KEY2_7S_RST_EN;

        if (!mode)
                ret = regmap_update_bits(sys_reset_dev->reg_map, reg, mask, mask);
        else
                ret = regmap_update_bits(sys_reset_dev->reg_map, reg, mask, 0);

        if (sys_reset_dev->priv->reg_wr_protect)
                ret = sprd_por_wr_7s_control_unlock(false);

        return ret;
}

static int sprd_7sreset_set_resetmode(int mode)
{
        int ret;

	if (!sys_reset_dev)
		return -EINVAL;

        if (sys_reset_dev->priv->reg_wr_protect) {
                ret = sprd_por_wr_7s_control_unlock(true);
                if (ret)
                        return -EINVAL;
        }

        if (mode)
                ret = regmap_update_bits(sys_reset_dev->reg_map,
                                         sys_reset_dev->reg_7s_ctrl,
                                         BIT_PBINT_7S_RST_MODE,
                                         BIT_PBINT_7S_RST_MODE);
        else
                ret = regmap_update_bits(sys_reset_dev->reg_map,
                                         sys_reset_dev->reg_7s_ctrl,
                                         BIT_PBINT_7S_RST_MODE, 0);

        if (sys_reset_dev->priv->reg_wr_protect)
                ret = sprd_por_wr_7s_control_unlock(false);

        return ret;
}

static int sprd_7sreset_get_resetmode(void)
{
        int ret;
        u32 r_val = 0;

	if (!sys_reset_dev)
		return -EINVAL;

        ret = regmap_read(sys_reset_dev->reg_map,
                          sys_reset_dev->reg_7s_ctrl, &r_val);
        if (ret)
                return ret;

        return !!(r_val & BIT_PBINT_7S_RST_MODE);
}

static int sprd_7sreset_set_shortmode(int mode)
{
        int ret;

	if (!sys_reset_dev)
		return -EINVAL;

        if (sys_reset_dev->priv->reg_wr_protect) {
                ret = sprd_por_wr_7s_control_unlock(true);
                if (ret)
                        return -EINVAL;
        }
        if (mode)
                ret = regmap_update_bits(sys_reset_dev->reg_map,
                                         sys_reset_dev->reg_7s_ctrl,
                                         BIT_PBINT_7S_RST_SWMODE,
                                         BIT_PBINT_7S_RST_SWMODE);
        else
                ret = regmap_update_bits(sys_reset_dev->reg_map,
                                         sys_reset_dev->reg_7s_ctrl,
                                         BIT_PBINT_7S_RST_SWMODE, 0);

        if (sys_reset_dev->priv->reg_wr_protect)
                ret = sprd_por_wr_7s_control_unlock(false);

        return ret;
}

static int sprd_7sreset_get_threshold(void)
{
        u32 r_val = 0;
        int ret, shft = __ffs(BITS_PBINT_7S_RST_THRESHOLD(~0U));

	if (!sys_reset_dev)
		return -EINVAL;

        ret = regmap_read(sys_reset_dev->reg_map,
                          sys_reset_dev->reg_7s_ctrl, &r_val);
        if (ret)
                return ret;

        return ((r_val & BITS_PBINT_7S_RST_THRESHOLD(~0U)) >> shft);
}

static void powerkey_dump_disable(void)
{
	int ret;

	if (!sys_reset_dev) {
                PWD_ERR("kpdpwr_proc_write: sys_reset_dev is null !\n");
        }

	/* 1. set mode disable */
	ret = sprd_7sreset_disable(MODULE_DISABLE);
	if (ret)
		PWD_ERR("powerkey dump disable action fail !\n");
}

static void powerkey_dump_enable(void)
{
	int ret;

	if (!sys_reset_dev) {
		PWD_ERR("kpdpwr_proc_write: sys_reset_dev is null !\n");
	}

	/* 1. set module enable */

	ret = sprd_7sreset_disable(MODULE_ENABLE);
	if (ret)
		PWD_ERR("powerkey dump enable action fail !\n");

	/* 2. unable set two key mode,powerkey dump */
	ret = sprd_7sreset_set_keymode(KEY_MODE_DISABLE);
	if (ret)
		PWD_ERR("powerkey dump two key mode disable fail !\n");

	/* 3. set reset mode dump or reset */
	ret = sprd_7sreset_set_resetmode(RESET_MODE_WARM);
	if (ret)
		PWD_ERR("powerkey dump set warm reset fail !\n");

	/* 4. set short mode, long press dont release */
	ret = sprd_7sreset_set_shortmode(LONG_PRESS_MODE);
	if (ret)
		PWD_ERR("powerkey dump set long press action fail !\n");
}

static ssize_t kpdpwr_proc_write(struct file *filep, const char __user *ubuf,
		size_t cnt, loff_t *data)
{
	int rc = 0;
	long val = 0;
	char buf[64] = {0};

	if (!sys_reset_dev) {
		PWD_ERR("kpdpwr_proc_write: sys_reset_dev is null !\n");
		return -EFAULT;
	}

	if (cnt >= sizeof(buf)) {
		PWD_ERR("error param <cnt> !\n");
		return -EINVAL;
	}

	if (copy_from_user(&buf, ubuf, cnt)) {
		PWD_ERR("copy_from_user failed  !\n");
		return -EFAULT;
	}
	buf[cnt] = 0;
	rc = kstrtoul(buf, 0, (unsigned long *)&val);
	if (rc < 0) {
		return rc;
	}

	switch (val) {
	case PWKPWR_DISABLE:
		powerkey_dump_disable();
		break;
	case PWKPWR_ENABLE:
		powerkey_dump_enable();
		break;
	default:
		PWD_ERR("error param <val> !\n");
		break;
	}

	return cnt;
}

static int kpdpwr_proc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "Long powerkey reset:%s\n",
			sprd_7sreset_is_disable() ? "disable\n" : "enable\n");

	seq_printf(m, "reset action is:%s\n",
			sprd_7sreset_get_resetmode() ? "reset\n" : "dump\n");

	seq_printf(m, "reset time is:%ds\n", sprd_7sreset_get_threshold());

	return 0;
}

static int kpdpwr_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, kpdpwr_proc_show, inode->i_private);
}

static struct proc_ops kpdpwr_proc_pops = {
	.proc_open 			= kpdpwr_proc_open,
	.proc_read 			= seq_read,
	.proc_write 			= kpdpwr_proc_write,
	.proc_release			= single_release,
};

static int __init kpdpwr_init(void)
{
	struct proc_dir_entry *pe;

	pe = proc_create("kpdpwr", 0664, NULL, &kpdpwr_proc_pops);

	if (!pe) {
		PWD_ERR("kpdpwr:Failed to register kpdpwr interface\n");
	}

	return 0;
}

module_init(kpdpwr_init);

MODULE_LICENSE("GPL v2");
