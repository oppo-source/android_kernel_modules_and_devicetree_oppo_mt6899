// SPDX-License-Identifier: GPL-2.0
/*
 *
 */

#include <linux/compiler.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/string.h>
#include <linux/ioctl.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#if IS_ENABLED(CONFIG_MEDIA_CONTROLLER)
#include <media/media-entity.h>
#endif

#include "common_utility.h"

static int vcm_esd_dbg_force = 0;
module_param_named(esd_dbg_force, vcm_esd_dbg_force, int, 0644);
MODULE_PARM_DESC(esd_dbg_force,
		"non-zero: next ESD recovery_check schedules HW recovery once, then clears");

static int vcm_core_ioctl_unlocked(struct position_task *pos_task, unsigned int cmd, void *arg);

#define OPLUS_ESD_DEFAULT_FAIL_THRESHOLD	3U
#define OPLUS_ESD_DEFAULT_MAX_RECOVERY		3U
#define OPLUS_ESD_DEFAULT_RECOVERY_DELAY_US	1000U
#define OPLUS_ESD_DEFAULT_RECOVERY_SLACK_US	2000U

// ESD recovery work function
void oplus_cam_vcm_esd_work(struct work_struct *work)
{
	struct oplus_cam_vcm_esd_task *t = container_of(work, struct oplus_cam_vcm_esd_task, work);
	struct oplus_cam_vcm_esd_recovery *esd = t->esd;
	struct position_task *pos_task = NULL;
	int ret;
	bool redo_suspend = false;

	if (!esd) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "work: no esd");
		return;
	}
	pos_task = esd->pos_task;
	if (!pos_task) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "work: no pos_task");
		esd->in_recovery = false;
		return;
	}

	mutex_lock(&pos_task->lock);
	esd->in_recovery = true;
	esd->recovery_skip_close_power_off = false;
	if (READ_ONCE(esd->closing)) {
		LOG_INF(VCM_LOG_TAG(pos_task),
			"closing, recovery skipped (hint: work_start)");
		goto exit_unlock;
	}

	redo_suspend = (pos_task->current_state == STANDBY);

	LOG_DBG(VCM_LOG_TAG(pos_task), "recovery work prior_fail_streak %u/%u fail_cnt %u path %s",
		esd->recovery_attempts, esd->max_recovery_attempts, esd->i2c_consecutive_fail,
		(esd->ops && esd->ops->hw_reset) ? "hw_reset" : "lens_ops");
	LOG_ERR(VCM_LOG_TAG(pos_task),
		"HW recovery start (prior consecutive fails %u/%u), I2C err cnt was %u",
		esd->recovery_attempts, esd->max_recovery_attempts, esd->i2c_consecutive_fail);

	ret = 0;
	if (esd->ops && esd->ops->hw_reset) {
		ret = esd->ops->hw_reset(pos_task);
	} else {
		ret = common_hw_reset(pos_task);
	}
	LOG_DBG(VCM_LOG_TAG(pos_task), "hw_reset ret %d", ret);
	if (ret == OPLUS_ESD_RECOVERY_CLOSING) {
		goto exit_unlock;
	}

	if (ret < 0) {  // recovery failed
		esd->recovery_attempts++;
		LOG_ERR(VCM_LOG_TAG(pos_task), "recovery failed %d (consecutive fails %u)", ret,
			esd->recovery_attempts);
		if (esd->recovery_attempts >= esd->max_recovery_attempts) {
			esd->recovery_blocked = true;
			LOG_ERR(VCM_LOG_TAG(pos_task),
				"blocked after %u consecutive failed recoveries",
				esd->recovery_attempts);
		}
	} else {    // recovery success
		esd->recovery_skip_close_power_off = false;
		esd->recovery_attempts = 0;
		esd->recovery_blocked = false;
		esd->i2c_consecutive_fail = 0;
		LOG_INF(VCM_LOG_TAG(pos_task), "recovery done");
		if (redo_suspend) {
			int sret = vcm_core_ioctl_unlocked(pos_task, VCM_IOC_POWER_SUSPEND, NULL);

			if (sret < 0) {
				LOG_ERR(VCM_LOG_TAG(pos_task),
					"post-recovery suspend failed %d (IC may not be in standby)",
					sret);
			} else {
				LOG_INF(VCM_LOG_TAG(pos_task),
					"post-recovery suspend re-applied after ESD during suspend");
			}
		}
	}

exit_unlock:
	esd->in_recovery = false;
	mutex_unlock(&pos_task->lock);
}

void oplus_cam_vcm_esd_recovery_schedule(struct oplus_cam_vcm_esd_recovery *esd)
{
	struct position_task *pos_task = NULL;

	if (!esd) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "schedule: esd null");
		return;
	}
	if (!esd->task) {
		LOG_ERR(VCM_LOG_TAG(esd->pos_task),
			"schedule: no task");
		return;
	}
	if (READ_ONCE(esd->closing)) {
		LOG_INF(VCM_LOG_TAG(esd->pos_task), "schedule skip closing");
		return;
	}
	if (esd->recovery_blocked || work_busy(&esd->task->work)) {
		LOG_INF(VCM_LOG_TAG(esd->pos_task),
			"schedule skip blocked %d work_busy %d",
			esd->recovery_blocked, work_busy(&esd->task->work) != 0);
		return;
	}

	if (esd->recovery_attempts >= esd->max_recovery_attempts) {
		esd->recovery_blocked = true;
		LOG_ERR(VCM_LOG_TAG(esd->pos_task),
			"schedule: consecutive failed recoveries %u, stop HW reset",
			esd->recovery_attempts);
		return;
	}
	LOG_ERR(VCM_LOG_TAG(esd->pos_task),
		"queue recovery work (prior consecutive fails %u/%u)",
		esd->recovery_attempts, esd->max_recovery_attempts);

	queue_work(system_wq, &esd->task->work);
}

int oplus_cam_vcm_esd_init(struct position_task *pos_task)
{
	struct device *dev;
	struct oplus_cam_vcm_esd_recovery *esd;
	struct oplus_cam_vcm_esd_task *task;

	if (!pos_task) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "init: pos_task null");
		return -EINVAL;
	}
	dev = pos_task->dev;
	if (!dev) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "init: dev null");
		return -EINVAL;
	}
	if (!pos_task->esd_ops || !pos_task->esd_ops->hw_reset) {
		if (!pos_task->ops) {
			LOG_DBG(VCM_LOG_TAG(pos_task), "init: need esd_ops->hw_reset or lens_ops");
			return -EINVAL;
		}
	}

	esd = pos_task->esd;
	if (!esd) {
		esd = devm_kzalloc(dev, sizeof(*esd), GFP_KERNEL);
		if (!esd) {
			LOG_DBG(VCM_LOG_TAG(pos_task), "init: devm esd ENOMEM");
			return -ENOMEM;
		}
		pos_task->esd = esd;
		LOG_DBG(VCM_LOG_TAG(pos_task), "init: esd devm allocated");
	} else {
		memset(esd, 0, sizeof(*esd));
		LOG_DBG(VCM_LOG_TAG(pos_task), "init: esd embedded, cleared");
	}

	esd->pos_task = pos_task;
	esd->ops = pos_task->esd_ops;
	esd->i2c_fail_threshold = OPLUS_ESD_DEFAULT_FAIL_THRESHOLD;
	esd->max_recovery_attempts = OPLUS_ESD_DEFAULT_MAX_RECOVERY;
	esd->recovery_power_cycle_delay_us = OPLUS_ESD_DEFAULT_RECOVERY_DELAY_US;
	esd->recovery_usleep_slack_us = OPLUS_ESD_DEFAULT_RECOVERY_SLACK_US;
	esd->esd_reg_mask = 0xFF;

	task = devm_kzalloc(dev, sizeof(*task), GFP_KERNEL);
	if (!task) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "init: devm task ENOMEM");
		return -ENOMEM;
	}

	task->esd = esd;
	esd->task = task;
	INIT_WORK(&task->work, oplus_cam_vcm_esd_work);

	LOG_DBG(VCM_LOG_TAG(pos_task),
		"init ok thr %u max_rec %u delay_us %u slack_us %u",
		esd->i2c_fail_threshold, esd->max_recovery_attempts,
		esd->recovery_power_cycle_delay_us, esd->recovery_usleep_slack_us);

	return 0;
}

void oplus_cam_vcm_esd_reset_counters(struct oplus_cam_vcm_esd_recovery *esd)
{
	struct position_task *pos_task = NULL;

	if (!esd) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "reset_counters: esd null");
		return;
	}
	esd->i2c_consecutive_fail = 0;
	esd->recovery_attempts = 0;
	esd->recovery_blocked = false;
	esd->in_recovery = false;
	esd->recovery_skip_close_power_off = false;
	esd->esd_reg_check_counter = 0;
	LOG_INF(VCM_LOG_TAG(esd->pos_task), "counters reset");
}

bool oplus_cam_vcm_esd_work_busy(struct oplus_cam_vcm_esd_recovery *esd)
{
	bool busy = false;

	if (!esd || !esd->task) {
		return busy;
	}
	busy = work_busy(&esd->task->work) != 0;
	if (busy) {
		LOG_INF(VCM_LOG_TAG(esd->pos_task),
			"recovery work pending/running");
	}

	return busy;
}

int oplus_vcm_esd_recovery_check(struct oplus_cam_vcm_esd_recovery *esd, int ret)
{
	struct position_task *pos_task = NULL;

	if (!esd) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "recovery_check: esd null ret %d", ret);
		return ret;
	}
	if (READ_ONCE(esd->closing)) {
		return ret;
	}
	if (unlikely(vcm_esd_dbg_force)) {
		vcm_esd_dbg_force = 0;
		oplus_cam_vcm_esd_recovery_schedule(esd);
	}
	if (esd->in_recovery) {
		LOG_INF(VCM_LOG_TAG(esd->pos_task),
			"recovery_check skip in_recovery ret %d", ret);
		return ret;
	}
	if (ret < 0) {
		esd->i2c_consecutive_fail++;
		LOG_ERR(VCM_LOG_TAG(esd->pos_task),
			"i2c ret %d consecutive_fail %u/%u", ret,
			esd->i2c_consecutive_fail, esd->i2c_fail_threshold);
		if (esd->i2c_consecutive_fail >= esd->i2c_fail_threshold) {
			oplus_cam_vcm_esd_recovery_schedule(esd);
		}
	} else {
		if (esd->i2c_consecutive_fail) {
			LOG_INF(VCM_LOG_TAG(esd->pos_task),
				"i2c ok, clear consecutive_fail (was %u)",
				esd->i2c_consecutive_fail);
		}
		esd->i2c_consecutive_fail = 0;
	}
	return ret;
}

int oplus_vcm_esd_check(struct oplus_cam_vcm_esd_recovery *esd, int ret)
{
	struct position_task *pos_task = NULL;
	int out;

	if (!esd) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "esd_check: esd null ret %d", ret);
		return ret;
	}
	out = oplus_vcm_esd_recovery_check(esd, ret);

	if (oplus_cam_vcm_esd_in_recovery(esd) || ret >= 0 || READ_ONCE(esd->closing)) {
		return out;
	}

	LOG_ERR(VCM_LOG_TAG(esd->pos_task), "I2C failure: %d, consecutive %u", ret,
		esd->i2c_consecutive_fail);
	return out;
}

static struct i2c_client *pos_task_get_i2c_client(struct position_task *pt)
{
	return v4l2_get_subdevdata(&pt->sd);
}


int oplus_vcm_esd_smbus_wb(struct position_task *pt, u8 reg, u8 val)
{
	struct i2c_client *client = pos_task_get_i2c_client(pt);
	int ret;

	if (!pt || !pt->esd) {
		LOG_DBG(VCM_LOG_TAG(pt),
			"smbus_wb invalid pt/esd reg 0x%02x", reg);
		return -EINVAL;
	}

	ret = i2c_smbus_write_byte_data(client, reg, val);
	ret = oplus_vcm_esd_check(pt->esd, ret);
	oplus_cam_vcm_update_esd_reg_expect(pt->esd, reg, val, ret);
	if (ret < 0) {
		LOG_DBG(VCM_LOG_TAG(pt), "smbus_wb reg 0x%02x val 0x%02x ret %d", reg, val, ret);
	}
	return ret;
}

int oplus_vcm_esd_smbus_rb(struct position_task *pt, u8 reg)
{
	struct i2c_client *client = pos_task_get_i2c_client(pt);
	int ret;

	if (!pt || !pt->esd) {
		LOG_DBG(VCM_LOG_TAG(pt),
			"smbus_rb invalid pt/esd reg 0x%02x", reg);
		return -EINVAL;
	}

	ret = i2c_smbus_read_byte_data(client, reg);
	ret = oplus_vcm_esd_check(pt->esd, ret);
	if (ret < 0) {
		LOG_DBG(VCM_LOG_TAG(pt), "smbus_rb reg 0x%02x ret %d", reg, ret);
	}

	return ret;
}

int oplus_vcm_esd_smbus_ww(struct position_task *pt, u8 reg, u16 val)
{
	struct i2c_client *client = pos_task_get_i2c_client(pt);
	int ret;
	u8 lo = (u8)(val & 0xff);
	u8 hi = (u8)(val >> 8);

	if (!pt || !pt->esd) {
		LOG_DBG(VCM_LOG_TAG(pt),
			"smbus_ww invalid pt/esd reg 0x%02x", reg);
		return -EINVAL;
	}

	ret = i2c_smbus_write_word_data(client, reg, val);
	ret = oplus_vcm_esd_check(pt->esd, ret);

	oplus_cam_vcm_update_esd_reg_expect(pt->esd, reg, lo, ret);
	oplus_cam_vcm_update_esd_reg_expect(pt->esd, reg + 1, hi, ret);

	if (ret < 0) {
		LOG_DBG(VCM_LOG_TAG(pt), "smbus_ww reg 0x%02x val 0x%04x ret %d", reg, val, ret);
	}

	return ret;
}

int oplus_vcm_esd_smbus_rw(struct position_task *pt, u8 reg)
{
	struct i2c_client *client = pos_task_get_i2c_client(pt);
	int ret;

	if (!pt || !pt->esd) {
		LOG_DBG(VCM_LOG_TAG(pt),
			"smbus_rw invalid pt/esd reg 0x%02x", reg);
		return -EINVAL;
	}

	ret = i2c_smbus_read_word_data(client, reg);
	ret = oplus_vcm_esd_check(pt->esd, ret);
	if (ret < 0) {
		LOG_DBG(VCM_LOG_TAG(pt), "smbus_rw reg 0x%02x ret %d", reg, ret);
	}

	return ret;
}

void oplus_vcm_esd_check_reg(struct position_task *pt)
{
	struct oplus_cam_vcm_esd_recovery *esd = pt ? pt->esd : NULL;
	int rd;
	unsigned int every_n;
	unsigned int i;
	struct i2c_client *client;

	if (!pt || !esd || !esd->esd_reg_addr) {
		if (!pt) {
			LOG_DBG(VCM_LOG_TAG(pt), "check_reg: pt null");
		}
		return;
	}

	client = pos_task_get_i2c_client(pt);
	if (!client) {
		LOG_DBG(VCM_LOG_TAG(pt), "check_reg: client null");
		return;
	}

	if (READ_ONCE(esd->closing)) {
		return;
	}

	if (oplus_cam_vcm_esd_in_recovery(esd) || oplus_cam_vcm_esd_blocked(esd)) {
		LOG_DBG(VCM_LOG_TAG(pt), "check_reg skip in_recovery/blocked");
		return;
	}

	every_n = esd->esd_reg_check_every_n;
	if (!every_n) {
		return;
	}

	esd->esd_reg_check_counter++;
	if ((esd->esd_reg_check_counter % every_n) != 0) {
		return;
	}

	LOG_DBG(VCM_LOG_TAG(pt), "check_reg poll reg 0x%02x expect 0x%02x mask 0x%02x (every %u cnt %u)",
		esd->esd_reg_addr, esd->esd_reg_expect,
		esd->esd_reg_mask ? esd->esd_reg_mask : 0xFF, every_n, esd->esd_reg_check_counter);

	rd = -EIO;
	for (i = 0; i < esd->max_recovery_attempts; i++) {
		rd = i2c_smbus_read_byte_data(client, esd->esd_reg_addr);
		if (rd >= 0)
			break;
	}

	if (rd >= 0) {
		u8 mask = esd->esd_reg_mask ? esd->esd_reg_mask : 0xFF;
		u8 rb = (u8)rd;
		u8 ex = esd->esd_reg_expect;

		if ((rb & mask) != (ex & mask)) {
			LOG_ERR(VCM_LOG_TAG(pt),
				"reg 0x%02x drift: expect&mask 0x%02x read&mask 0x%02x (mask 0x%02x), queue recovery",
				esd->esd_reg_addr, (u8)(ex & mask), (u8)(rb & mask), mask);
			oplus_cam_vcm_esd_recovery_schedule(esd);
		} else {
			LOG_INF(VCM_LOG_TAG(pt), "check_reg ok raw 0x%02x mask 0x%02x", rb, mask);
		}
	} else {
		LOG_ERR(VCM_LOG_TAG(pt), "reg 0x%02x read err %d, queue recovery", esd->esd_reg_addr, rd);
		oplus_cam_vcm_esd_recovery_schedule(esd);
	}
}

int common_enter_standby_mode(struct position_task *pos_task, bool need_lock)
{
	int ret = 0;

	if (need_lock) {
		mutex_lock(&pos_task->lock);
	}

	if (pos_task->ops && pos_task->ops->uninit) {
		ret = pos_task->ops->uninit(pos_task);
	} else {
		ret = common_uninit(pos_task);
	}

	if (need_lock) {
		mutex_unlock(&pos_task->lock);
	}
	return ret;
}

int common_exit_standby_mode(struct position_task *pos_task, bool need_lock)
{
	if (need_lock) {
		mutex_lock(&pos_task->lock);
	}

	common_init(pos_task);

	if (need_lock) {
		mutex_unlock(&pos_task->lock);
	}

	return 0;
}

int common_set_position(struct position_task *pos_task, u16 position, bool need_lock)
{
	int ret = 0;

	if (need_lock) {
		mutex_lock(&pos_task->lock);
	}

	if (pos_task->ops && pos_task->ops->hw_set_position) {
		if (pos_task->current_state != ACTIVE) {
			LOG_ERR(VCM_LOG_TAG(pos_task), "error current_state(%d)", pos_task->current_state);
			ret = 0;
			goto out;
		}
		if (!is_valid_pos(pos_task, (int)position)) {
			LOG_ERR(VCM_LOG_TAG(pos_task), "invalid pos %u (max %u)", position, pos_task->max_focus_pos);
			ret = -EINVAL;
			goto out;
		}
		ret = pos_task->ops->hw_set_position(pos_task, position);
	} else {
		pos_task->current_pos = (int)position;
		LOG_ERR(VCM_LOG_TAG(pos_task), "need customization");
	}

out:
	if (need_lock) {
		mutex_unlock(&pos_task->lock);
	}

	return ret;
}

int common_set_position_by_step(struct position_task *pos_task, u16 position, bool need_lock)
{
	int val;
	int ret = 0;
	int diff_dac;
	int n_step_count;
	int i;
	u16 move_step = pos_task->move_step;
	u16 move_step_delay = pos_task->move_step_delay;

	if (pos_task->current_state != ACTIVE) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "error current_state(%d)", pos_task->current_state);
		return 0;
	}

	if (!pos_task->ops->set_position) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "error need customization");
		return 0;
	}

	if (need_lock) {
		mutex_lock(&pos_task->lock);
	}

	if (!move_step) {
		move_step = 100;
	}

	diff_dac = (int)position - pos_task->current_pos;
	n_step_count = (diff_dac < 0 ? -diff_dac : diff_dac) / (int)move_step;
	val = pos_task->current_pos;

	for (i = 0; i < n_step_count; ++i) {
		val += (diff_dac < 0 ? -(int)move_step : (int)move_step);

		ret = pos_task->ops->set_position(pos_task, (u16)val, false);
		if (ret) {
			LOG_ERR(VCM_LOG_TAG(pos_task), "I2C failure: %d", ret);
			goto err_exit;
		}

		if (move_step_delay) {
			usleep_range(move_step_delay, move_step_delay + 1000);
		}
	}

	if (pos_task->current_pos != (int)position) {
		ret = pos_task->ops->set_position(pos_task, position, false);
		if (ret) {
			LOG_ERR(VCM_LOG_TAG(pos_task), "I2C failure: %d", ret);
			goto err_exit;
		}
	}

err_exit:
	if (need_lock) {
		mutex_unlock(&pos_task->lock);
	}

	return ret;
}

static int __common_vcm_resume(struct position_task *pos_task, bool lock_held)
{
	if (pos_task->current_state == ACTIVE) {
		LOG_INF(VCM_LOG_TAG(pos_task), "ACTIVE state, no need to resume");
		return 0;
	}

	if (pos_task->ops->exit_standby_mode) {
		pos_task->ops->exit_standby_mode(pos_task, !lock_held);
	} else {
		common_exit_standby_mode(pos_task, !lock_held);
	}

	pos_task->current_state = ACTIVE;
	return 0;
}

static int __common_vcm_suspend(struct position_task *pos_task, bool lock_held)
{
	if (pos_task->current_state != ACTIVE) {
		LOG_INF(VCM_LOG_TAG(pos_task), "not ACTIVE state, no need to suspend");
		return 0;
	}

	pos_task->current_state = STANDBY;
	if (pos_task->ops->enter_standby_mode) {
		pos_task->ops->enter_standby_mode(pos_task, !lock_held);
	} else {
		common_enter_standby_mode(pos_task, !lock_held);
	}

	return 0;
}

int common_vcm_resume(struct position_task *pos_task)
{
	return __common_vcm_resume(pos_task, false);
}

int common_vcm_suspend(struct position_task *pos_task)
{
	return __common_vcm_suspend(pos_task, false);
}

int common_vcm_set_mode(struct position_task *pos_task, void *arg)
{
	struct mode_info *config = (struct mode_info *)arg;

	config->flag = 0;
	LOG_ERR(VCM_LOG_TAG(pos_task), "need customization");

	return 0;
}

int common_vcm_i2c_write(struct position_task *pos_task, unsigned char reg, unsigned char value)
{
	struct i2c_client *client = v4l2_get_subdevdata(&pos_task->sd);
	int ret;

	switch (pos_task->i2c_transfer_data_type) {
	case I2C_DT_ADDR_8_DATA_8:
		if (pos_task->esd) {
			ret = oplus_vcm_esd_smbus_wb(pos_task, reg, value);
		} else {
			ret = i2c_smbus_write_byte_data(client, reg, value);
		}
		break;
	case I2C_DT_ADDR_16_DATA_8:
	case I2C_DT_ADDR_16_DATA_16:
	default:
		LOG_ERR(VCM_LOG_TAG(pos_task), "error i2c_transfer_data_type(%d)", pos_task->i2c_transfer_data_type);
		ret = -EINVAL;
		break;
	}

	return ret;
}

int common_vcm_i2c_write_array(struct position_task *pos_task, struct regval_list *vals,
		u32 elements_num)
{
	unsigned int i;
	int ret;

	for (i = 0; i < elements_num; i++) {
		LOG_INF(VCM_LOG_TAG(pos_task), "Init write [0x%x, 0x%x]", vals[i].reg_num, vals[i].value);
		ret = common_vcm_i2c_write(pos_task, (unsigned char)vals[i].reg_num,
				(unsigned char)vals[i].value);
		if (ret < 0) {
			return ret;
		}
		if (vals[i].delay) {
			usleep_range(vals[i].delay * 1000, vals[i].delay * 1000 + 500);
		}
	}

	return 0;
}

int common_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct position_task *pos_task = container_of(sd, struct position_task, sd);
	int ret;

	LOG_INF(VCM_LOG_TAG(pos_task), "+++");

	if (pos_task->esd) {
		WRITE_ONCE(pos_task->esd->closing, false);
		oplus_cam_vcm_esd_flush(pos_task->esd);
	}

	mutex_lock(&pos_task->lock);
	if (pos_task->esd) {
		oplus_cam_vcm_esd_reset_counters(pos_task->esd);
	}

	if (pos_task->ops->power_on) {
		ret = pos_task->ops->power_on(pos_task);
	} else {
		ret = common_power_on(pos_task);
	}
	if (ret < 0) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "power on fail, ret = %d", ret);
		goto out_unlock;
	}

	if (pos_task->ops->init) {
		ret = pos_task->ops->init(pos_task);
	} else {
		ret = common_init(pos_task);
	}
	if (ret < 0) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "init fail, ret = %d", ret);
		if (pos_task->esd) {
			oplus_cam_vcm_esd_flush(pos_task->esd);
		}
		if (pos_task->ops->power_off) {
			(void)pos_task->ops->power_off(pos_task);
		} else {
			(void)common_power_off(pos_task);
		}
		goto out_unlock;
	}

out_unlock:
	mutex_unlock(&pos_task->lock);

	return ret < 0 ? ret : 0;
}

int common_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct position_task *pos_task = container_of(sd, struct position_task, sd);
	int ret = 0;
	bool skip_uninit_and_power_off = false;

	LOG_INF(VCM_LOG_TAG(pos_task), "+++");

	if (pos_task->esd) {
		WRITE_ONCE(pos_task->esd->closing, true);
		oplus_cam_vcm_esd_cancel_sync(pos_task->esd);
		skip_uninit_and_power_off = pos_task->esd->recovery_skip_close_power_off;
		oplus_cam_vcm_esd_reset_counters(pos_task->esd);
	}

	mutex_lock(&pos_task->lock);

	if (!skip_uninit_and_power_off) {
		if (pos_task->ops->uninit) {
			ret = pos_task->ops->uninit(pos_task);
		} else {
			ret = common_uninit(pos_task);
		}

		if (pos_task->ops->power_off) {
			ret |= pos_task->ops->power_off(pos_task);
		} else {
			ret |= common_power_off(pos_task);
		}
	} else {
		LOG_ERR(VCM_LOG_TAG(pos_task), "skip uninit and hw power_off");
		pos_task->current_state = POWER_OFF;
	}

	if (pos_task->esd) {
		WRITE_ONCE(pos_task->esd->closing, false);
	}

	mutex_unlock(&pos_task->lock);

	return ret;
}

int common_init(struct position_task *pos_task)
{
	int ret = 0;

	LOG_INF(VCM_LOG_TAG(pos_task), "+++");

	if (pos_task->init_list) {
		common_vcm_i2c_write_array(pos_task, pos_task->init_list,
				pos_task->init_list_elements_num);
	} else {
		LOG_ERR(VCM_LOG_TAG(pos_task), "need customization init_list");
	}

	pos_task->current_state = ACTIVE;
	pos_task->current_pos = -1;

	if (pos_task->ops->set_position) {
		pos_task->ops->set_position(pos_task, (u16)pos_task->origin_focus_pos, false);
	}

	if (pos_task->ops->set_position_by_step) {
		pos_task->ops->set_position_by_step(pos_task, (u16)pos_task->focus->val, false);
	} else {
		ret = common_set_position_by_step(pos_task, (u16)pos_task->focus->val, false);
	}

	pos_task->hal_target = (u16)pos_task->focus->val;

	return ret;
}

int common_uninit(struct position_task *pos_task)
{
	int ret = 0;

	LOG_INF(VCM_LOG_TAG(pos_task), "+++");
	if (pos_task->current_state != ACTIVE) {
		LOG_INF(VCM_LOG_TAG(pos_task), "not ACTIVE state, no need to uninit");
		return 0;
	}

	if (pos_task->current_state == ACTIVE && is_valid_pos(pos_task, pos_task->release_focus_pos)) {
		if (pos_task->ops->set_position_by_step) {
			pos_task->ops->set_position_by_step(pos_task, (u16)pos_task->release_focus_pos,
					false);
		} else {
			ret = common_set_position_by_step(pos_task, (u16)pos_task->release_focus_pos,
					false);
		}
	}

	if (pos_task->uninit_list) {
		common_vcm_i2c_write_array(pos_task, pos_task->uninit_list,
				pos_task->uninit_list_elements_num);
	} else {
		LOG_ERR(VCM_LOG_TAG(pos_task), "need customization uninit_list");
	}

	pos_task->current_state = UNINIT;

	return ret;
}

int common_power_on(struct position_task *pos_task)
{
	pos_task->current_state = POWER_ON;
	LOG_ERR(VCM_LOG_TAG(pos_task), "need customization");
	return 0;
}

int common_power_off(struct position_task *pos_task)
{
	pos_task->current_state = POWER_OFF;
	LOG_ERR(VCM_LOG_TAG(pos_task), "need customization");
	return 0;
}

int common_hw_reset(struct position_task *pos_task)
{
	struct oplus_cam_vcm_esd_recovery *esd = pos_task->esd;
	int ret;

	if (!esd) {
		LOG_DBG(VCM_LOG_TAG(pos_task), "common_hw_reset: no esd");
		return -EINVAL;
	}

	if (!pos_task->ops) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "no lens_ops, skip recovery");
		return 0;
	}
	if (READ_ONCE(esd->closing)) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "closing, recovery skipped (before_lens_power_off)");
		return OPLUS_ESD_RECOVERY_CLOSING;
	}

// power_off
	if (pos_task->ops->power_off) {
		ret = pos_task->ops->power_off(pos_task);
	} else {
		ret = common_power_off(pos_task);
	}
	if (ret) {
		return ret;
	}
	esd->recovery_skip_close_power_off = true;
	if (READ_ONCE(esd->closing)) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "closing, recovery skipped (after_lens_power_off)");
		return OPLUS_ESD_RECOVERY_CLOSING;
	}

	usleep_range(esd->recovery_power_cycle_delay_us,
			esd->recovery_power_cycle_delay_us + esd->recovery_usleep_slack_us);
	if (READ_ONCE(esd->closing)) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "closing, recovery skipped (after_power_cycle_delay)");
		return OPLUS_ESD_RECOVERY_CLOSING;
	}

// power_on
	if (pos_task->ops->power_on) {
		ret = pos_task->ops->power_on(pos_task);
	} else {
		ret = common_power_on(pos_task);
	}
	esd->recovery_skip_close_power_off = false;
	if (ret) {
		return ret;
	}
	if (READ_ONCE(esd->closing)) {
		LOG_ERR(VCM_LOG_TAG(pos_task),
			"closing, recovery skipped (hint: after_lens_power_on)");
		return OPLUS_ESD_RECOVERY_CLOSING;
	}

// init
	if (pos_task->ops->init) {
		ret = pos_task->ops->init(pos_task);
	} else {
		ret = common_init(pos_task);
	}
	if (ret) {
		return ret;
	}
	if (READ_ONCE(esd->closing)) {
		LOG_ERR(VCM_LOG_TAG(pos_task),
			"closing, recovery skipped (hint: after_lens_init)");
		return OPLUS_ESD_RECOVERY_CLOSING;
	}

// set_position
	if (pos_task->ops->set_position) {
		ret = pos_task->ops->set_position(pos_task, pos_task->focus->val, false);
	} else {
		ret = common_set_position(pos_task, pos_task->focus->val, false);
	}
	if (ret) {
		return ret;
	}
	if (READ_ONCE(esd->closing)) {
		LOG_ERR(VCM_LOG_TAG(pos_task),
			"closing, recovery skipped (hint: after_set_position)");
		return OPLUS_ESD_RECOVERY_CLOSING;
	}

	return 0;
}

int common_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct position_task *pos_task = container_of(ctrl->handler, struct position_task, ctrls);

	if (pos_task->esd && oplus_cam_vcm_esd_in_recovery(pos_task->esd)) {
		LOG_ERR(VCM_LOG_TAG(pos_task), "ESD in recovery, return -EBUSY");
		return -EBUSY;
	}

	if (ctrl->id == V4L2_CID_FOCUS_ABSOLUTE) {
		LOG_INF(VCM_LOG_TAG(pos_task), "pos %d", ctrl->val);
		pos_task->hal_target = (u16)ctrl->val;

		if (pos_task->ops->set_position) {
			return pos_task->ops->set_position(pos_task, (u16)ctrl->val, false);
		}
		return common_set_position(pos_task, (u16)ctrl->val, false);
	}

	return 0;
}

static int vcm_core_ioctl_unlocked(struct position_task *pos_task, unsigned int cmd, void *arg)
{
	int ret;

	switch (cmd) {
	case VCM_IOC_POWER_RESUME:
		if (pos_task->ops->vcm_resume && pos_task->ops->vcm_resume != common_vcm_resume) {
			ret = pos_task->ops->vcm_resume(pos_task);
		} else {
			ret = __common_vcm_resume(pos_task, true);
		}
		break;
	case VCM_IOC_POWER_SUSPEND:
		if (pos_task->ops->vcm_suspend && pos_task->ops->vcm_suspend != common_vcm_suspend) {
			ret = pos_task->ops->vcm_suspend(pos_task);
		} else {
			ret = __common_vcm_suspend(pos_task, true);
		}
		break;
	case VCM_IOC_SET_MODE:
		ret = pos_task->ops->vcm_set_mode ? pos_task->ops->vcm_set_mode(pos_task, arg) :
				common_vcm_set_mode(pos_task, arg);
		break;
	default:
		ret = -ENOIOCTLCMD;
		break;
	}

	return ret;
}



long common_ops_core_ioctl(struct v4l2_subdev *sd, unsigned int cmd, void *arg)
{
	struct position_task *pos_task = container_of(sd, struct position_task, sd);
	int ret = 0;

	if (pos_task->esd) {
		LOG_INF(VCM_LOG_TAG(pos_task), "ESD flush start");
		oplus_cam_vcm_esd_flush(pos_task->esd);
		LOG_INF(VCM_LOG_TAG(pos_task), "ESD flush end");
	}

	mutex_lock(&pos_task->lock);

	ret = vcm_core_ioctl_unlocked(pos_task, cmd, arg);

	mutex_unlock(&pos_task->lock);

	return ret;
}

int common_ops_init(struct position_task *pos_task)
{
	pos_task->ops->power_on = common_power_on;
	pos_task->ops->power_off = common_power_off;
	pos_task->ops->init = common_init;
	pos_task->ops->uninit = common_uninit;
	pos_task->ops->set_position = common_set_position;
	pos_task->ops->set_position_by_step = common_set_position_by_step;
	pos_task->ops->vcm_resume = common_vcm_resume;
	pos_task->ops->vcm_suspend = common_vcm_suspend;
	pos_task->ops->vcm_set_mode = common_vcm_set_mode;
	pos_task->ops->enter_standby_mode = common_enter_standby_mode;
	pos_task->ops->exit_standby_mode = common_exit_standby_mode;
	pos_task->ops->is_busy = NULL;
	pos_task->ops->hw_set_position = NULL;

	return 0;
}

int common_mtk_register_subdev(struct position_task *pos_task, struct i2c_client *p_i2c_client)
{
	const struct v4l2_ctrl_ops *cops =
		pos_task->user_ctrl_ops ? pos_task->user_ctrl_ops : &pos_task->common_vcm_ctrl_ops;
	const struct v4l2_subdev_internal_ops *iop =
		pos_task->user_int_ops ? pos_task->user_int_ops : &pos_task->common_int_ops;
	int ret;

	pos_task->common_int_ops.open = common_open;
	pos_task->common_int_ops.close = common_close;
	pos_task->common_ops_core.ioctl = common_ops_core_ioctl;
	pos_task->common_ops.core = &pos_task->common_ops_core;
	pos_task->common_vcm_ctrl_ops.s_ctrl = common_set_ctrl;

	v4l2_i2c_subdev_init(&pos_task->sd, p_i2c_client, &pos_task->common_ops);
	pos_task->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	pos_task->sd.internal_ops = iop;

	LOG_INF(VCM_LOG_TAG(pos_task), "max_focus_pos(%d) focus_steps(%d) origin_focus_pos(%d)",
			pos_task->max_focus_pos, pos_task->focus_steps, pos_task->origin_focus_pos);

	v4l2_ctrl_handler_init(&pos_task->ctrls, 1);
	pos_task->focus = v4l2_ctrl_new_std(&pos_task->ctrls, cops, V4L2_CID_FOCUS_ABSOLUTE, 0,
			pos_task->max_focus_pos, pos_task->focus_steps,
			pos_task->origin_focus_pos);
	if (pos_task->ctrls.error) {
		ret = pos_task->ctrls.error;
		goto err_exit;
	}
	pos_task->sd.ctrl_handler = &pos_task->ctrls;

#if IS_ENABLED(CONFIG_MEDIA_CONTROLLER)
	ret = media_entity_pads_init(&pos_task->sd.entity, 0, NULL);
	if (ret) {
		goto err_exit;
	}
	pos_task->sd.entity.function = MEDIA_ENT_F_LENS;
#endif

	ret = v4l2_async_register_subdev(&pos_task->sd);
	if (ret) {
		goto err_media;
	}

	return ret;

err_media:
#if IS_ENABLED(CONFIG_MEDIA_CONTROLLER)
	media_entity_cleanup(&pos_task->sd.entity);
#endif
err_exit:
	v4l2_ctrl_handler_free(&pos_task->ctrls);
	LOG_ERR(VCM_LOG_TAG(pos_task), "register_subdev error");

	return ret;
}

int common_mtk_unregister_subdev(struct position_task *pos_task)
{
	v4l2_async_unregister_subdev(&pos_task->sd);
	v4l2_ctrl_handler_free(&pos_task->ctrls);
#if defined(CONFIG_MEDIA_CONTROLLER)
	media_entity_cleanup(&pos_task->sd.entity);
#endif

	return 0;
}

struct position_task *get_position_task(void)
{
	struct position_task *pos_task;
	struct lens_operations *lens_ops;

	pos_task = kzalloc(sizeof(*pos_task), GFP_KERNEL);
	if (!pos_task) {
		goto exit;
	}

	lens_ops = kzalloc(sizeof(*lens_ops), GFP_KERNEL);
	if (!lens_ops) {
		goto exit;
	}

	pos_task->ops = lens_ops;
	return pos_task;

exit:
	kfree(pos_task);
	return NULL;
}

int put_position_task(struct position_task *pos_task)
{
	if (!pos_task) {
		return 0;
	}
	kfree(pos_task->ops);
	kfree(pos_task);
	return 0;
}

//int position_task_init(struct position_task *pos_task, struct i2c_client *p_i2c_client)
//{
//	int ret;
//
//	mutex_init(&pos_task->lock);
//
//	pos_task->move_step = 50;
//	pos_task->move_step_delay = 1000;
//
//	pos_task->origin_focus_pos = 512;
//	pos_task->release_focus_pos = 512;
//
//	pos_task->focus_steps = 1;
//	pos_task->max_focus_pos = 1023;
//
//	pos_task->i2c_transfer_data_type = I2C_DT_ADDR_8_DATA_8;
//
//	common_ops_init(pos_task);
//
//	ret = common_mtk_register_subdev(pos_task, p_i2c_client);
//	return ret;
//}
