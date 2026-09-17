/* SPDX-License-Identifier: GPL-2.0 */
/*
 *
 */

#ifndef VCM_COMMON_UTILITY_H
#define VCM_COMMON_UTILITY_H

#include <linux/device.h>
#include <linux/ioctl.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/types.h>
#include <linux/workqueue.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-subdev.h>

#ifndef BASE_VIDIOC_PRIVATE
#define BASE_VIDIOC_PRIVATE 192
#endif

#define LOG_INF(tag, fmt, args...) \
	pr_info("%s[%s] " fmt, tag, __func__, ##args)

#define VCM_LOG_TAG(pt) \
	((pt) && (pt)->drv_log_tag ? (pt)->drv_log_tag : "common_utility")

#define LOG_DBG(tag, fmt, args...) \
	pr_debug("%s[%s] " fmt, tag, __func__, ##args)

#define LOG_ERR(tag, fmt, args...) \
	pr_err("%s[%s] " fmt, tag, __func__, ##args)

#define VCM_IOC_POWER_RESUME  _IO('V', BASE_VIDIOC_PRIVATE + 4)
#define VCM_IOC_POWER_SUSPEND _IO('V', BASE_VIDIOC_PRIVATE + 5)

struct mode_info {
	int32_t mode;
	int32_t flag;
};

#define VCM_IOC_SET_MODE _IOWR('V', BASE_VIDIOC_PRIVATE + 7, struct mode_info)

enum VCM_STATE {
	POWER_ON,
	INIT,
	ACTIVE,
	STANDBY,
	UNINIT,
	POWER_OFF,
};

enum ACTUATOR_MODE {
	ACTUATOR_MODE_INVALID = -1,
	ACTUATOR_MODE_DIRECT = 0,
	ACTUATOR_MODE_LSC = 1,
	ACTUATOR_MODE_SAC2 = 2,
	ACTUATOR_MODE_SAC3 = 3,
	ACTUATOR_MODE_SAC4 = 4,
	ACTUATOR_MODE_SAC5 = 5,
	ACTUATOR_MODE_MAX,
};

enum {
	I2C_DT_ADDR_16_DATA_8 = 0,
	I2C_DT_ADDR_16_DATA_16,
	I2C_DT_ADDR_8_DATA_8,
	I2C_DT_MAXCNT,
};

struct regval_list {
	u16 reg_num;
	u16 value;
	u16 delay; /* ms */
};

struct position_task;

struct lens_operations {
	int (*power_on)(struct position_task *pos_task);
	int (*power_off)(struct position_task *pos_task);
	int (*init)(struct position_task *pos_task);
	int (*uninit)(struct position_task *pos_task);
	int (*set_position)(struct position_task *pos_task, u16 position, bool need_lock);
	int (*set_position_by_step)(struct position_task *pos_task, u16 position, bool need_lock);
	int (*hw_set_position)(struct position_task *pos_task, u16 position);
	int (*vcm_resume)(struct position_task *pos_task);
	int (*vcm_suspend)(struct position_task *pos_task);
	int (*vcm_set_mode)(struct position_task *pos_task, void *arg);
	int (*enter_standby_mode)(struct position_task *pos_task, bool need_lock);
	int (*exit_standby_mode)(struct position_task *pos_task, bool need_lock);
	bool (*is_busy)(struct position_task *pos_task);
};

struct oplus_cam_vcm_esd_recovery;

struct oplus_cam_vcm_esd_task {
	struct work_struct work;
	struct oplus_cam_vcm_esd_recovery *esd;
};

struct oplus_cam_vcm_esd_ops {
	int (*hw_reset)(struct position_task *pos_task);
};

struct oplus_cam_vcm_esd_recovery {
	struct oplus_cam_vcm_esd_task *task;
	struct position_task *pos_task;
	const struct oplus_cam_vcm_esd_ops *ops;
	unsigned int i2c_consecutive_fail;
	unsigned int i2c_fail_threshold;
	unsigned int recovery_attempts;
	unsigned int max_recovery_attempts;
	bool in_recovery;
	bool recovery_blocked;
	bool closing;
	bool recovery_skip_close_power_off;
	unsigned int recovery_power_cycle_delay_us;
	unsigned int recovery_usleep_slack_us;

	u8 esd_reg_addr;
	u8 esd_reg_expect;
	u8 esd_reg_mask;
	unsigned int esd_reg_check_every_n;
	unsigned int esd_reg_check_counter;
};

void oplus_cam_vcm_esd_work(struct work_struct *work);

int oplus_cam_vcm_esd_init(struct position_task *pos_task);

static inline void oplus_cam_vcm_update_esd_reg_expect(struct oplus_cam_vcm_esd_recovery *esd,
						    u8 reg, u8 val, int ret)
{
	if (ret >= 0 && esd->esd_reg_addr && reg == esd->esd_reg_addr) {
		esd->esd_reg_expect = val;
	}
}

void oplus_cam_vcm_esd_reset_counters(struct oplus_cam_vcm_esd_recovery *esd);

int oplus_vcm_esd_recovery_check(struct oplus_cam_vcm_esd_recovery *esd, int ret);

int oplus_vcm_esd_check(struct oplus_cam_vcm_esd_recovery *esd, int ret);

void oplus_cam_vcm_esd_recovery_schedule(struct oplus_cam_vcm_esd_recovery *esd);

bool oplus_cam_vcm_esd_work_busy(struct oplus_cam_vcm_esd_recovery *esd);

static inline bool oplus_cam_vcm_esd_in_recovery(struct oplus_cam_vcm_esd_recovery *esd)
{
	return esd->in_recovery;
}

static inline bool oplus_cam_vcm_esd_blocked(struct oplus_cam_vcm_esd_recovery *esd)
{
	return esd->recovery_blocked;
}

static inline void oplus_cam_vcm_esd_flush(struct oplus_cam_vcm_esd_recovery *esd)
{
	if (esd->task) {
		flush_work(&esd->task->work);
	}
}

static inline void oplus_cam_vcm_esd_cancel_sync(struct oplus_cam_vcm_esd_recovery *esd)
{
	if (esd->task) {
		cancel_work_sync(&esd->task->work);
	}
}

struct position_task {
	struct device *dev;
	struct mutex lock;
	void *private_data;
	struct lens_operations *ops;

	int current_state;
	int current_pos;
	u16 hal_target;

	int move_step;
	int move_step_delay;

	int origin_focus_pos;
	int release_focus_pos;
	u16 focus_steps;
	u16 max_focus_pos;

	u16 i2c_transfer_data_type;
	struct regval_list *init_list;
	struct regval_list *uninit_list;
	u16 init_list_elements_num;
	u16 uninit_list_elements_num;

	struct oplus_cam_vcm_esd_recovery *esd;
	const struct oplus_cam_vcm_esd_ops *esd_ops;
	const char *drv_log_tag;

	struct v4l2_ctrl_handler ctrls;
	struct v4l2_subdev sd;
	struct v4l2_ctrl *focus;
	const struct v4l2_ctrl_ops *user_ctrl_ops;
	const struct v4l2_subdev_internal_ops *user_int_ops;
	struct v4l2_subdev_internal_ops common_int_ops;
	struct v4l2_subdev_core_ops common_ops_core;
	struct v4l2_subdev_ops common_ops;
	struct v4l2_ctrl_ops common_vcm_ctrl_ops;
};

int common_enter_standby_mode(struct position_task *pos_task, bool need_lock);
int common_exit_standby_mode(struct position_task *pos_task, bool need_lock);
int common_set_position(struct position_task *pos_task, u16 position, bool need_lock);
int common_set_position_by_step(struct position_task *pos_task, u16 position, bool need_lock);
int common_vcm_resume(struct position_task *pos_task);
int common_vcm_suspend(struct position_task *pos_task);
int common_vcm_set_mode(struct position_task *pos_task, void *arg);
int common_vcm_i2c_write(struct position_task *pos_task, unsigned char reg, unsigned char value);
int common_vcm_i2c_write_array(struct position_task *pos_task, struct regval_list *vals,
			     u32 elements_num);
int common_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh);
int common_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh);
int common_init(struct position_task *pos_task);
int common_uninit(struct position_task *pos_task);
int common_power_on(struct position_task *pos_task);
int common_power_off(struct position_task *pos_task);

#define OPLUS_ESD_RECOVERY_CLOSING	1
int common_hw_reset(struct position_task *pos_task);
int common_set_ctrl(struct v4l2_ctrl *ctrl);
long common_ops_core_ioctl(struct v4l2_subdev *sd, unsigned int cmd, void *arg);

int common_ops_init(struct position_task *pos_task);
int common_mtk_register_subdev(struct position_task *pos_task, struct i2c_client *p_i2c_client);
int common_mtk_unregister_subdev(struct position_task *pos_task);

static inline bool is_valid_pos(struct position_task *pos_task, int pos)
{
	return pos >= 0 && pos <= pos_task->max_focus_pos;
}

struct position_task *get_position_task(void);
int put_position_task(struct position_task *pos_task);
int position_task_init(struct position_task *pos_task, struct i2c_client *p_i2c_client);
int oplus_vcm_esd_smbus_wb(struct position_task *pt, u8 reg, u8 val);
int oplus_vcm_esd_smbus_rb(struct position_task *pt, u8 reg);
int oplus_vcm_esd_smbus_ww(struct position_task *pt, u8 reg, u16 val);
int oplus_vcm_esd_smbus_rw(struct position_task *pt, u8 reg);
void oplus_vcm_esd_check_reg(struct position_task *pt);

#endif /* VCM_COMMON_UTILITY_H */
