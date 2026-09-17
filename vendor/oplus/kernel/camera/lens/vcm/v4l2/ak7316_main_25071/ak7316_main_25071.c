/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2023 OPLUS Inc.
 */
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/regulator/consumer.h>
#include <linux/pinctrl/consumer.h>
#include <media/v4l2-device.h>
#include <media/v4l2-subdev.h>

#include "oplus_cam_monitor_define.h"
#include "lens/vcm/v4l2/common/common_utility.h"

#define DRIVER_NAME "ak7316_main_25071"
#define AK7316_I2C_SLAVE_ADDR 0x18

#define AK7316_NAME				"ak7316_main_25071"
#define AK7316_MAX_FOCUS_POS			4095
#define AK7316_ORIGIN_FOCUS_POS			0

#define AK7316_FOCUS_STEPS			1
#define AK7316_SET_POSITION_ADDR		0x00

#define AK7316_CTRL_DELAY_US			7000
#define AK7316_MOVE_STEPS			400
#define AK7316_MOVE_DELAY_US			5000

#define AK7316_VIN_MIN				(3300000)
#define AK7316_VIN_MAX				(3300000)
#define AK7316_I2C_FAIL_RECOVER_THRESHOLD	(3)
#define AK7316_RECOVERY_POWER_CYCLE_DELAY_US	(1000)
#define AK7316_RECOVERY_USLEEP_SLACK_US		(2000)
#define AK7316_MAX_RECOVERY_ATTEMPTS		(3)

#define AK7316_MODE_REG				(0x02)
#define AK7316_MODE_CHECK_INTERVAL		(30)

struct ak7316_device {
	struct position_task pos_task;
	struct lens_operations lens_ops;
	struct oplus_cam_vcm_esd_recovery esd;
	struct regulator *vin;
	struct pinctrl *vcamaf_pinctrl;
	struct pinctrl_state *vcamaf_on;
	struct pinctrl_state *vcamaf_off;
	bool active;
	u16 origin_pos;
	u16 init_pos;
};

static inline struct ak7316_device *sd_to_ak7316(struct v4l2_subdev *sd)
{
	struct position_task *t = container_of(sd, struct position_task, sd);

	return t->private_data;
}

static inline struct i2c_client *ak7316_to_i2c(struct ak7316_device *ak)
{
	return v4l2_get_subdevdata(&ak->pos_task.sd);
}

static int ak7316_hw_set_position(struct position_task *pos_task, u16 val)
{
	struct ak7316_device *ak7316 = pos_task->private_data;
	struct position_task *t = pos_task;
	int wret;

	if (!ak7316->active) {
		LOG_ERR(DRIVER_NAME, "error set position %u, active %d\n", val, ak7316->active);
		return 0;
	}
	LOG_INF(DRIVER_NAME, "set position %u\n", val);

	wret = oplus_vcm_esd_smbus_ww(t, AK7316_SET_POSITION_ADDR,
				swab16(val << 4));


	if (!wret) {
		t->current_pos = val;
		oplus_vcm_esd_check_reg(t);
	}

	return wret;
}

static int ak7316_release(struct ak7316_device *ak7316)
{
	LOG_INF(DRIVER_NAME, "active %d\n", ak7316->active);

	if (!ak7316->active) {
		return 0;
	}

	(void)oplus_vcm_esd_smbus_wb(&ak7316->pos_task, AK7316_MODE_REG, 0x20);
	ak7316->active = false;

	return 0;
}

static int ak7316_init_chip(struct ak7316_device *ak7316)
{
	struct i2c_client *client = ak7316_to_i2c(ak7316);
	struct position_task *t = &ak7316->pos_task;
	int ret = 0;

	LOG_INF(DRIVER_NAME, "active %d last_pos %d, init_pos %u\n", ak7316->active,
		t->focus ? t->focus->val : -1, ak7316->init_pos);

	if (client == NULL) {
		LOG_ERR(DRIVER_NAME, "client is NULL\n");
		return -EINVAL;
	}

	if (ak7316->active) {
		LOG_INF(DRIVER_NAME, "already active, skip\n");
		return 0;
	}

	client->addr = AK7316_I2C_SLAVE_ADDR >> 1;

	i2c_lock_bus(client->adapter, I2C_LOCK_SEGMENT);
	{
		union i2c_smbus_data data;

		/* 0x02 = 0x40: standby */
		data.byte = 0x40;
		ret = __i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				I2C_SMBUS_WRITE, AK7316_MODE_REG,
				I2C_SMBUS_BYTE_DATA, &data);
		usleep_range(2800, 3000);

		/* read origin position from 0x84 (word) */
		ret = __i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				I2C_SMBUS_READ, 0x84,
				I2C_SMBUS_WORD_DATA, &data);
		if (ret < 0) {
			LOG_ERR(DRIVER_NAME, "I2C failure: %d\n", ret);
			ak7316->origin_pos = AK7316_MAX_FOCUS_POS / 2;
		} else {
			ak7316->origin_pos = swab16(data.word) >> 4;
		}
		if (ak7316->origin_pos > AK7316_MAX_FOCUS_POS) {
			ak7316->origin_pos = AK7316_MAX_FOCUS_POS;
		}

		ak7316->active = true;
		t->current_state = ACTIVE;

		/* set origin position */
		data.word = swab16(ak7316->origin_pos << 4);
		ret = __i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				I2C_SMBUS_WRITE, AK7316_SET_POSITION_ADDR,
				I2C_SMBUS_WORD_DATA, &data);
		if (ret >= 0) {
			t->current_pos = ak7316->origin_pos;
		}

		/* 00:active mode , 10:Standby mode , x1:Sleep mode */
		data.byte = 0x00;
		ret = __i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				I2C_SMBUS_WRITE, AK7316_MODE_REG,
				I2C_SMBUS_BYTE_DATA, &data);
		if (ret >= 0) {
			ak7316->esd.esd_reg_expect = 0x00;
		}
		usleep_range(4000, 4100);
	}
	i2c_unlock_bus(client->adapter, I2C_LOCK_SEGMENT);

	ret = oplus_vcm_esd_check(t->esd, ret);

	if (!oplus_cam_vcm_esd_in_recovery(t->esd) &&
		    t->focus != NULL &&
		    is_valid_pos(t, t->focus->val)) {
		common_set_position_by_step(t, (u16)t->focus->val, false);
		LOG_INF(DRIVER_NAME, "-\n");
	} else {
		common_set_position_by_step(t, ak7316->init_pos, false);
		LOG_INF(DRIVER_NAME, "esd -\n");
	}

	return ret;
}

static int ak7316_hw_power_on(struct ak7316_device *ak7316)
{
	int ret, min, max;
	struct i2c_client *client = ak7316_to_i2c(ak7316);
	char module_name[NAME_STRING_MAX_LENGTH];

	if (client == NULL) {
		LOG_ERR(DRIVER_NAME, "client is NULL\n");
		return -EINVAL;
	}

	scnprintf(module_name, sizeof(module_name), "%d-%04x", client->adapter->nr, client->addr);
	LOG_INF(DRIVER_NAME, "module %s\n", module_name);

	min = AK7316_VIN_MIN;
	max = AK7316_VIN_MAX;
	ret = regulator_set_voltage(ak7316->vin, min, max);
	if (ret) {
		LOG_ERR(DRIVER_NAME, "regulator_set_voltage(vin), min(%d - %d), ret(%d)(fail)\n",
			min, max, ret);
	}
	ret = regulator_enable(ak7316->vin);
	if (ret < 0) {
		LOG_ERR(DRIVER_NAME, "regulator_enable(vin), ret(%d)(fail)\n", ret);
		return ret;
	}
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_ENABLE, AK7316_VIN_MIN, AK7316_VIN_MAX);

	if (ak7316->vcamaf_pinctrl && ak7316->vcamaf_on) {
		ret = pinctrl_select_state(ak7316->vcamaf_pinctrl, ak7316->vcamaf_on);
		LOG_DBG(DRIVER_NAME, "pinctrl vcamaf_on ret %d\n", ret);
	}

	if (ret < 0) {
		return ret;
	}

	usleep_range(AK7316_CTRL_DELAY_US, AK7316_CTRL_DELAY_US + 100);

	LOG_INF(DRIVER_NAME, "-\n");
	return 0;
}

static int ak7316_hw_power_off(struct ak7316_device *ak7316)
{
	int ret;
	struct i2c_client *client = ak7316_to_i2c(ak7316);
	char module_name[NAME_STRING_MAX_LENGTH];

	scnprintf(module_name, sizeof(module_name), "%d-%04x", client->adapter->nr, client->addr);

	LOG_INF(DRIVER_NAME, "module %s\n", module_name);

	ret = regulator_disable(ak7316->vin);
	if (ret) {
		LOG_ERR(DRIVER_NAME, "regulator_disable vin %d\n", ret);
		return ret;
	}

	ak7316->active = false;
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_DISABLE, 0, 0);
	if (ak7316->vcamaf_pinctrl && ak7316->vcamaf_off) {
		ret = pinctrl_select_state(ak7316->vcamaf_pinctrl, ak7316->vcamaf_off);
		LOG_DBG(DRIVER_NAME, "pinctrl vcamaf_off ret %d\n", ret);
	}

	LOG_INF(DRIVER_NAME, "-\n");
	return ret;
}

static int ak7316_lens_power_on(struct position_task *t)
{
	t->current_state = POWER_ON;
	return ak7316_hw_power_on(t->private_data);
}

static int ak7316_lens_power_off(struct position_task *t)
{
	t->current_state = POWER_OFF;
	return ak7316_hw_power_off(t->private_data);
}

static int ak7316_lens_init(struct position_task *t)
{
	return ak7316_init_chip(t->private_data);
}

static int ak7316_lens_uninit(struct position_task *t)
{
	return ak7316_release(t->private_data);
}

static int ak7316_vcm_resume(struct position_task *t)
{
	LOG_INF(DRIVER_NAME, "vcm_resume\n");

	return ak7316_lens_init(t);
}

static int ak7316_vcm_suspend(struct position_task *t)
{
	struct ak7316_device *ak7316 = t->private_data;
	int ret;

	LOG_INF(DRIVER_NAME, "vcm_suspend\n");

	t->current_state = STANDBY;

	ret = ak7316_release(ak7316);

	return ret;
}

static int ak7316_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct ak7316_device *ak7316;
	struct position_task *t;
	int ret;

	LOG_INF(DRIVER_NAME, "adapter %d addr 0x%02x\n", client->adapter->nr, client->addr);

	ak7316 = devm_kzalloc(dev, sizeof(*ak7316), GFP_KERNEL);
	if (!ak7316) {
		return -ENOMEM;
	}

	t = &ak7316->pos_task;
	mutex_init(&t->lock);
	t->dev = dev;
	t->private_data = ak7316;
	t->esd = &ak7316->esd;
	t->drv_log_tag = DRIVER_NAME;
	t->ops = &ak7316->lens_ops;
	t->move_step = AK7316_MOVE_STEPS;
	t->move_step_delay = AK7316_MOVE_DELAY_US;
	t->max_focus_pos = AK7316_MAX_FOCUS_POS;
	t->focus_steps = AK7316_FOCUS_STEPS;
	t->origin_focus_pos = AK7316_MAX_FOCUS_POS / 2;
	t->release_focus_pos = AK7316_ORIGIN_FOCUS_POS;
	t->current_pos = -1;
	t->i2c_transfer_data_type = I2C_DT_ADDR_8_DATA_8;

	ret = oplus_cam_vcm_esd_init(t);
	if (ret) {
		LOG_ERR(DRIVER_NAME, "oplus_cam_vcm_esd_init failed %d\n", ret);
		return ret;
	}

	ak7316->esd.i2c_fail_threshold = AK7316_I2C_FAIL_RECOVER_THRESHOLD;
	ak7316->esd.max_recovery_attempts = AK7316_MAX_RECOVERY_ATTEMPTS;
	ak7316->esd.esd_reg_addr = AK7316_MODE_REG;
	ak7316->esd.esd_reg_expect = 0;
	ak7316->esd.esd_reg_mask = 0x20;
	ak7316->esd.esd_reg_check_every_n = AK7316_MODE_CHECK_INTERVAL;
	ak7316->esd.recovery_power_cycle_delay_us = AK7316_RECOVERY_POWER_CYCLE_DELAY_US;
	ak7316->esd.recovery_usleep_slack_us = AK7316_RECOVERY_USLEEP_SLACK_US;

	ak7316->origin_pos = AK7316_MAX_FOCUS_POS / 2;
	ak7316->init_pos = AK7316_MAX_FOCUS_POS / 2;

	ak7316->vin = devm_regulator_get(dev, "vin");
	if (IS_ERR(ak7316->vin)) {
		ret = PTR_ERR(ak7316->vin);
		if (ret != -EPROBE_DEFER) {
			LOG_ERR(DRIVER_NAME, "cannot get vin regulator\n");
		}
		return ret;
	}

	ak7316->vcamaf_pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(ak7316->vcamaf_pinctrl)) {
		ret = PTR_ERR(ak7316->vcamaf_pinctrl);
		ak7316->vcamaf_pinctrl = NULL;
		LOG_ERR(DRIVER_NAME, "cannot get pinctrl\n");
	} else {
		ak7316->vcamaf_on = pinctrl_lookup_state(ak7316->vcamaf_pinctrl, "vcamaf_on");
		if (IS_ERR(ak7316->vcamaf_on)) {
			ret = PTR_ERR(ak7316->vcamaf_on);
			ak7316->vcamaf_on = NULL;
			LOG_ERR(DRIVER_NAME, "cannot get vcamaf_on pinctrl\n");
		}
		ak7316->vcamaf_off = pinctrl_lookup_state(ak7316->vcamaf_pinctrl, "vcamaf_off");
		if (IS_ERR(ak7316->vcamaf_off)) {
			ret = PTR_ERR(ak7316->vcamaf_off);
			ak7316->vcamaf_off = NULL;
			LOG_ERR(DRIVER_NAME, "cannot get vcamaf_off pinctrl\n");
		}
	}

	common_ops_init(t);

	ak7316->lens_ops.hw_set_position = ak7316_hw_set_position;

	ak7316->lens_ops.power_on = ak7316_lens_power_on;
	ak7316->lens_ops.power_off = ak7316_lens_power_off;
	ak7316->lens_ops.init = ak7316_lens_init;
	ak7316->lens_ops.uninit = ak7316_lens_uninit;
	ak7316->lens_ops.vcm_resume = ak7316_vcm_resume;
	ak7316->lens_ops.vcm_suspend = ak7316_vcm_suspend;

	ret = common_mtk_register_subdev(t, client);
	if (ret) {
		LOG_ERR(DRIVER_NAME, "common_mtk_register_subdev failed %d\n", ret);
		return ret;
	}

	LOG_INF(DRIVER_NAME, "-\n");
	return 0;
}

static void ak7316_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct ak7316_device *ak7316;

	LOG_INF(DRIVER_NAME, "+\n");

	if (!sd) {
		LOG_ERR(DRIVER_NAME, "sd is NULL, skip\n");
		return;
	}

	ak7316 = sd_to_ak7316(sd);

	oplus_cam_vcm_esd_cancel_sync(&ak7316->esd);
	common_mtk_unregister_subdev(&ak7316->pos_task);

	LOG_INF(DRIVER_NAME, "-\n");
}

static const struct i2c_device_id ak7316_id_table[] = {
	{ AK7316_NAME, 0 },
	{ },
};
MODULE_DEVICE_TABLE(i2c, ak7316_id_table);

static const struct of_device_id ak7316_of_table[] = {
	{.compatible = "oplus,ak7316_main_25071"},
	{ },
};
MODULE_DEVICE_TABLE(of, ak7316_of_table);

static struct i2c_driver ak7316_i2c_driver = {
	.driver = {
		.name = AK7316_NAME,
		.of_match_table = ak7316_of_table,
	},
	.probe = ak7316_probe,
	.remove = ak7316_remove,
	.id_table = ak7316_id_table,
};

module_i2c_driver(ak7316_i2c_driver);

MODULE_AUTHOR("XXX");
MODULE_DESCRIPTION("AK7316 VCM driver");
MODULE_LICENSE("GPL v2");
