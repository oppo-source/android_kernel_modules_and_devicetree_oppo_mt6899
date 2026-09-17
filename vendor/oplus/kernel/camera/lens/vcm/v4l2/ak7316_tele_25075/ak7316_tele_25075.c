/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2023 OPLUS Inc.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regulator/consumer.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_runtime.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-subdev.h>
#include "oplus_cam_monitor_define.h"

#define DRIVER_NAME "ak7316_tele_25075"
#define AK7316_I2C_SLAVE_ADDR 0x1E

#define LOG_INF(format, args...)                                               \
	pr_info(DRIVER_NAME " [%s] " format, __func__, ##args)

#define AK7316_NAME				"ak7316_tele_25075"
#define AK7316_MAX_FOCUS_POS			1023
#define AK7316_ORIGIN_FOCUS_POS		0
#define MAX_RETRY	        5
/*
 * This sets the minimum granularity for the focus positions.
 * A value of 1 gives maximum accuracy for a desired focus position
 */
#define AK7316_FOCUS_STEPS			1
#define AK7316_SET_POSITION_ADDR		0x00

#define AK7316_CMD_DELAY			0xff
#define AK7316_CTRL_DELAY_US			7000
/*
 * This acts as the minimum granularity of lens movement.
 * Keep this value power of 2, so the control steps can be
 * uniformly adjusted for gradual lens movement, with desired
 * number of control steps.
 */
#define AK7316_MOVE_STEPS			100
#define AK7316_MOVE_DELAY_US			5000

#define AK7316_VIN_MIN			(3300000)
#define AK7316_VIN_MAX			(3300000)
#define AK7316_VDD_MIN			(1804000)
#define AK7316_VDD_MAX			(1804000)
#define AK7316_CMD_DELAY_US		(5000)
#define AK7316_VERSION_ADDR	    (0xF5)
#define AK7316_PID_ADDR	        (0x16)

static bool auto_clip_enabled;

static u16 g_origin_pos = AK7316_MAX_FOCUS_POS / 2;
static u16 g_last_pos = AK7316_MAX_FOCUS_POS / 2;

/* ak7316 device structure */
struct ak7316_device {
	struct v4l2_ctrl_handler ctrls;
	struct v4l2_subdev sd;
	struct v4l2_ctrl *focus;
	struct regulator *vin;
	struct regulator *vdd;
	struct pinctrl *vcamaf_pinctrl;
	struct pinctrl_state *vcamaf_on;
	struct pinctrl_state *vcamaf_off;
	/* active or standby mode */
	bool active;
};

#define VCM_IOC_POWER_ON         _IO('V', BASE_VIDIOC_PRIVATE + 4)
#define VCM_IOC_POWER_OFF        _IO('V', BASE_VIDIOC_PRIVATE + 5)

static inline struct ak7316_device *to_ak7316_vcm(struct v4l2_ctrl *ctrl)
{
	return container_of(ctrl->handler, struct ak7316_device, ctrls);
}

static inline struct ak7316_device *sd_to_ak7316_vcm(struct v4l2_subdev *subdev)
{
	return container_of(subdev, struct ak7316_device, sd);
}

struct regval_list {
	unsigned char reg_num;
	unsigned char value;
};

static int ak7316_set_position(struct ak7316_device *ak7316, u16 val)
{
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	if (!ak7316->active) {
		pr_info("ak7316 set position is %d, active is %d", val, ak7316->active);
		return 0;
	}
	pr_info("ak7316 set position is %d", val);

	return i2c_smbus_write_word_data(client, AK7316_SET_POSITION_ADDR,
					 swab16(val << 6));
}

static int ak7316_goto_last_pos(struct ak7316_device *ak7316)
{
	int ret, val = g_origin_pos, diff_dac, nStep_count, i;

	diff_dac = g_last_pos - val;
	if (diff_dac == 0) {
		return 0;
	}
	nStep_count = (diff_dac < 0 ? (diff_dac*(-1)) : diff_dac) /
			AK7316_MOVE_STEPS;
	for (i = 0; i < nStep_count; ++i) {
		val += (diff_dac < 0 ? (AK7316_MOVE_STEPS*(-1)) : AK7316_MOVE_STEPS);
		ret = ak7316_set_position(ak7316, val);
		if (ret) {
			LOG_INF("%s I2C failure: %d", __func__, ret);
		}
		usleep_range(AK7316_MOVE_DELAY_US, AK7316_MOVE_DELAY_US + 1000);
	}
	if(g_last_pos != val) {
		ret = ak7316_set_position(ak7316, g_last_pos);
		if (ret) {
			LOG_INF("%s I2C failure: %d", __func__, ret);
		}
	}

	return 0;
}

static int ak7316_shaking_lock_on(struct ak7316_device *ak7316)
{
	int ret = -1;

	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);

	usleep_range(AK7316_CMD_DELAY_US, AK7316_CMD_DELAY_US + 100);
	ret = i2c_smbus_write_byte_data(client, 0x02, 0x40);
	usleep_range(AK7316_CMD_DELAY_US, AK7316_CMD_DELAY_US + 100);
	if (ret) {
		LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
	}

	ret = i2c_smbus_read_byte_data(client, 0x09);
	if (ret < 0) {
		LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
	} else {
		if (ret != 0x80) {
			ret = i2c_smbus_write_byte_data(client, 0xAE, 0x3B);
			ret = i2c_smbus_write_byte_data(client, 0x09, 0x80);
			ret = i2c_smbus_write_byte_data(client, 0x03, 0x01);
			if (ret) {
				LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
				return ret;
			}
			msleep(110);
		}
		auto_clip_enabled = true;
	}

	ret = i2c_smbus_write_byte_data(client, 0x02, 0x20);
	if (ret) {
		LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
	}
	return ret;
}

static int ak7316_shaking_lock_off(struct ak7316_device *ak7316)
{
	int ret = -1;

	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);

	if (auto_clip_enabled) {
		ret = i2c_smbus_write_byte_data(client, 0x02, 0x40);
		usleep_range(AK7316_CMD_DELAY_US, AK7316_CMD_DELAY_US + 100);
		ret = i2c_smbus_write_byte_data(client, 0x02, 0x40);
		usleep_range(AK7316_CMD_DELAY_US, AK7316_CMD_DELAY_US + 100);
		if (ret) {
			LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
			return ret;
		}
	}

	ret = i2c_smbus_write_byte_data(client, 0x02, 0x00);
	if (ret) {
		LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
	}

	return ret;
}

static int ak7316_shaking_lock(struct ak7316_device *ak7316, u16 val)
{
	if (val) {
		return ak7316_shaking_lock_on(ak7316);
	} else {
		return ak7316_shaking_lock_off(ak7316);
	}
}

static int ak7316_release(struct ak7316_device *ak7316)
{
	if (!ak7316->active) {
		return 0;
	}
	LOG_INF("+\n");
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	i2c_smbus_write_byte_data(client, 0x02, 0x20);
	ak7316->active = false;

	LOG_INF("-\n");
	return 0;
}

static int ak7316_init(struct ak7316_device *ak7316)
{
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	int ret = 0;
	if (ak7316->active) {
		return 0;
	}
	LOG_INF("+\n");

	client->addr = AK7316_I2C_SLAVE_ADDR >> 1;
	//ret = i2c_smbus_read_byte_data(client, 0x02);

	LOG_INF("Check HW version: %x\n", ret);

	auto_clip_enabled = false;

	i2c_lock_bus(client->adapter, I2C_LOCK_SEGMENT);
	{
		union i2c_smbus_data data;

		/* 0x02 = 0x40: standby */
		data.byte = 0x40;
		ret = __i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				       I2C_SMBUS_WRITE, 0x02,
				       I2C_SMBUS_BYTE_DATA, &data);
		usleep_range(2800, 3000); /* wait over 2.71ms */

		/* read origin position from 0x84 (word) */
		ret = __i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				       I2C_SMBUS_READ, 0x84,
				       I2C_SMBUS_WORD_DATA, &data);
		if (ret < 0) {
			LOG_INF("%s I2C failure: %d", __func__, ret);
			g_origin_pos = AK7316_MAX_FOCUS_POS / 2;
		} else {
			g_origin_pos = swab16(data.word) >> 6;
		}
		if (g_origin_pos > AK7316_MAX_FOCUS_POS) {
			g_origin_pos = AK7316_MAX_FOCUS_POS;
		}
		ak7316->active = true;
		data.word = swab16(g_origin_pos << 6);
		__i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				I2C_SMBUS_WRITE, AK7316_SET_POSITION_ADDR,
				I2C_SMBUS_WORD_DATA, &data);

		/* 00:active mode , 10:Standby mode , x1:Sleep mode */
		data.byte = 0x00;
		ret = __i2c_smbus_xfer(client->adapter, client->addr, client->flags,
				       I2C_SMBUS_WRITE, 0x02,
				       I2C_SMBUS_BYTE_DATA, &data);
		usleep_range(4000, 4100);

	}
	i2c_unlock_bus(client->adapter, I2C_LOCK_SEGMENT);
	ak7316_goto_last_pos(ak7316);
	LOG_INF("-\n");

	return 0;
}

/* Power handling */
static int ak7316_power_off(struct ak7316_device *ak7316)
{
	int ret, ret2;
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	char module_name[NAME_STRING_MAX_LENGTH];
	scnprintf(module_name, sizeof(module_name), "%d-%04x", client->adapter->nr, client->addr);

	LOG_INF("+\n");

	ret = ak7316_release(ak7316);
	if (ret)
		LOG_INF("ak7316 release failed!\n");

	ret = regulator_disable(ak7316->vin);
	ret2 = regulator_disable(ak7316->vdd);
	if (ret || ret2)
		return ret ? ret : ret2;

	if (ak7316->vcamaf_pinctrl && ak7316->vcamaf_off)
		ret = pinctrl_select_state(ak7316->vcamaf_pinctrl,
					ak7316->vcamaf_off);

	LOG_INF("-\n");
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_DISABLE, 0, 0);
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vdd", CAM_MONITOR_DISABLE, 0, 0);

	return ret;
}

static int ak7316_power_on(struct ak7316_device *ak7316)
{
	int ret, min, max;
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	char module_name[NAME_STRING_MAX_LENGTH];
	scnprintf(module_name, sizeof(module_name), "%d-%04x", client->adapter->nr, client->addr);
	LOG_INF("+\n");

	min = AK7316_VIN_MIN;
	max = AK7316_VIN_MAX;
	ret = regulator_set_voltage(ak7316->vin, min, max);
	if (ret) {
		LOG_INF("regulator_set_voltage(vin), min(%d - %d), ret(%d)(fail)\n",
			min, max, ret);
	}
	ret = regulator_enable(ak7316->vin);
	if (ret < 0) {
		LOG_INF("regulator_enable(vin), ret(%d)(fail)\n", ret);
		return ret;
	}
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_ENABLE, AK7316_VIN_MIN, AK7316_VIN_MAX);
	min = AK7316_VDD_MIN;
	max = AK7316_VDD_MAX;
	ret = regulator_set_voltage(ak7316->vdd, min, max);
	if (ret) {
		LOG_INF("regulator_set_voltage(vdd), min(%d - %d), ret(%d)(fail)\n",
			min, max, ret);
	}
	ret = regulator_enable(ak7316->vdd);
	if (ret < 0) {
		LOG_INF("regulator_enable(VDD),ret(%d)(fail)\n", ret);
		regulator_disable(ak7316->vin);
		return ret;
	}

	oplus_cam_monitor_regulator_notify(module_name, "vcm_vdd", CAM_MONITOR_ENABLE, AK7316_VDD_MIN, AK7316_VDD_MAX);
	if (ak7316->vcamaf_pinctrl && ak7316->vcamaf_on)
		ret = pinctrl_select_state(ak7316->vcamaf_pinctrl,
					ak7316->vcamaf_on);

	if (ret < 0)
		return ret;

	/*
	 * TODO(b/139784289): Confirm hardware requirements and adjust/remove
	 * the delay.
	 */
	usleep_range(AK7316_CTRL_DELAY_US, AK7316_CTRL_DELAY_US + 100);

	ret = ak7316_init(ak7316);
	if (ret < 0)
		goto fail;

	LOG_INF("-\n");

	return 0;

fail:
	regulator_disable(ak7316->vin);
	regulator_disable(ak7316->vdd);
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_DISABLE, 0, 0);
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vdd", CAM_MONITOR_DISABLE, 0, 0);
	if (ak7316->vcamaf_pinctrl && ak7316->vcamaf_off) {
		pinctrl_select_state(ak7316->vcamaf_pinctrl,
				ak7316->vcamaf_off);
	}

	return ret;
}

static int ak7316_set_ctrl(struct v4l2_ctrl *ctrl)
{
	int ret = 0;
	struct ak7316_device *ak7316 = to_ak7316_vcm(ctrl);

	if (ctrl->id == V4L2_CID_FOCUS_ABSOLUTE) {
		LOG_INF("pos(%d)\n", ctrl->val);
		ret = ak7316_set_position(ak7316, ctrl->val);
		if (ret) {
			LOG_INF("%s I2C failure: %d",
				__func__, ret);
			return ret;
		}
		g_last_pos = ctrl->val;
	} else if (ctrl->id == V4L2_CID_FOCUS_AUTO) {
		LOG_INF("lock(%d)\n", ctrl->val);
		ret = ak7316_shaking_lock(ak7316, ctrl->val);
		if (ret) {
			LOG_INF("%s I2C failure: %d",
				__func__, ret);
			return ret;
		}
	}
	return 0;
}

static const struct v4l2_ctrl_ops ak7316_vcm_ctrl_ops = {
	.s_ctrl = ak7316_set_ctrl,
};

static int ak7316_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	int ret;
	struct ak7316_device *ak7316 = sd_to_ak7316_vcm(sd);
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);

	ret = ak7316_power_on(ak7316);
	if (ret < 0) {
		LOG_INF("power on fail, ret = %d\n", ret);
		return ret;
	}

	ret = i2c_smbus_read_byte_data(client, AK7316_VERSION_ADDR);
	LOG_INF("version 0x%x\n", (ret & 0xFF));

	return 0;
}

static int ak7316_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct ak7316_device *ak7316 = sd_to_ak7316_vcm(sd);

	ak7316_power_off(ak7316);
	return 0;
}

static int ak7316_vcm_resume(struct ak7316_device *ak7316)
{
	int ret = 0;
	ret = ak7316_init(ak7316);
	pr_info("%s exit stand by mode, active:%d\n", __func__, ak7316->active);
	return ret;
}

static int ak7316_vcm_suspend(struct ak7316_device *ak7316)
{
	int ret = 0;
	ret = ak7316_release(ak7316);
	pr_info("%s entry stand by mode, active:%d\n", __func__, ak7316->active);
	return ret;
}

static long ak7316_ops_core_ioctl(struct v4l2_subdev *sd, unsigned int cmd, void *arg)
{
	int ret = 0;
	struct ak7316_device *ak7316 = sd_to_ak7316_vcm(sd);
	if (!ak7316) {
		pr_info("%s ak7316 is NULL\n", __func__);
		return -ENODEV;
	}
	pr_info("%s +\n", __func__);
	switch (cmd) {
	case VCM_IOC_POWER_ON:
	{
		ret = ak7316_vcm_resume(ak7316);
		pr_info("%s VCM_IOC_POWER_ON, cmd:%d, ret: %d\n", __func__, cmd, ret);
	}
	break;
	case VCM_IOC_POWER_OFF:
	{
		ret = ak7316_vcm_suspend(ak7316);
		pr_info("%s VCM_IOC_POWER_OFF, cmd:%d, ret:%d\n", __func__, cmd, ret);
	}
	break;
	default:
		ret = -ENOIOCTLCMD;
		break;
	}
	pr_info("%s -\n", __func__);
	return ret;
}

static const struct v4l2_subdev_internal_ops ak7316_int_ops = {
	.open = ak7316_open,
	.close = ak7316_close,
};

static struct v4l2_subdev_core_ops ak7316_ops_core = {
	.ioctl = ak7316_ops_core_ioctl,
};

static const struct v4l2_subdev_ops ak7316_ops = {
	.core = &ak7316_ops_core,
};

static void ak7316_subdev_cleanup(struct ak7316_device *ak7316)
{
	v4l2_async_unregister_subdev(&ak7316->sd);
	v4l2_ctrl_handler_free(&ak7316->ctrls);
#if IS_ENABLED(CONFIG_MEDIA_CONTROLLER)
	media_entity_cleanup(&ak7316->sd.entity);
#endif
}

static int ak7316_init_controls(struct ak7316_device *ak7316)
{
	struct v4l2_ctrl_handler *hdl = &ak7316->ctrls;
	const struct v4l2_ctrl_ops *ops = &ak7316_vcm_ctrl_ops;

	v4l2_ctrl_handler_init(hdl, 1);

	ak7316->focus = v4l2_ctrl_new_std(hdl, ops, V4L2_CID_FOCUS_ABSOLUTE,
			  0, AK7316_MAX_FOCUS_POS, AK7316_FOCUS_STEPS, 0);

	v4l2_ctrl_new_std(hdl, ops, V4L2_CID_FOCUS_AUTO, 0, 0, 0, 0);

	if (hdl->error)
		return hdl->error;

	ak7316->sd.ctrl_handler = hdl;

	return 0;
}

static int ak7316_power_on2(struct ak7316_device *ak7316)
{
	int ret, min, max;
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	char module_name[NAME_STRING_MAX_LENGTH];
	scnprintf(module_name, sizeof(module_name), "%d-%04x", client->adapter->nr, client->addr);

	LOG_INF("+");

	min = AK7316_VIN_MIN;
	max = AK7316_VIN_MAX;
	ret = regulator_set_voltage(ak7316->vin, min, max);
	if (ret) {
		LOG_INF("regulator_set_voltage(vin), min(%d - %d), ret(%d)(fail)\n",
			min, max, ret);
	}
	ret = regulator_enable(ak7316->vin);
	if (ret < 0) {
		LOG_INF("regulator_enable(vin), ret(%d)(fail)\n", ret);
		goto fail2;
	}
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_ENABLE, AK7316_VIN_MIN, AK7316_VIN_MAX);

	min = AK7316_VDD_MIN;
	max = AK7316_VDD_MAX;
	ret = regulator_set_voltage(ak7316->vdd, min, max);
	if (ret) {
		LOG_INF("regulator_set_voltage(vdd), min(%d - %d), ret(%d)(fail)\n",
			min, max, ret);
	}
	ret = regulator_enable(ak7316->vdd);
	if (ret < 0) {
		LOG_INF("regulator_enable(VDD),ret(%d)(fail)\n", ret);
		goto fail2;
	}
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vdd", CAM_MONITOR_ENABLE, AK7316_VIN_MIN, AK7316_VIN_MAX);

	LOG_INF("-\n");

	return 0;

fail2:
	regulator_disable(ak7316->vin);
	regulator_disable(ak7316->vdd);
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_DISABLE, 0, 0);
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vdd", CAM_MONITOR_DISABLE, 0, 0);

	return ret;
}

static int ak7316_power_off2(struct ak7316_device *ak7316)
{
	int ret, ret2;
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	char module_name[NAME_STRING_MAX_LENGTH];
	scnprintf(module_name, sizeof(module_name), "%d-%04x", client->adapter->nr, client->addr);
	LOG_INF("+\n");

	ret = regulator_disable(ak7316->vin);
	ret2 = regulator_disable(ak7316->vdd);
	if (ret || ret2)
		return ret ? ret : ret2;
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vin", CAM_MONITOR_DISABLE, 0, 0);
	oplus_cam_monitor_regulator_notify(module_name, "vcm_vdd", CAM_MONITOR_DISABLE, 0, 0);

	LOG_INF("-\n");

	return ret;
}

static int ak7316_set_setting(struct ak7316_device *ak7316)
{
	struct i2c_client *client = v4l2_get_subdevdata(&ak7316->sd);
	u8 addr = 0x16, value = 0x40; // W(0x16) = 0x40
	int ret = 0;
	int status_reg = 0, retry_count = 0;

	LOG_INF("+");

	// power on
	ret = ak7316_power_on2(ak7316);
	if (ret) {
		LOG_INF("%s:%d power on failure: %d", __func__, __LINE__, ret);
		return ret;
	}
	// Confirm hardware requirements and adjust/remove the delay.
	usleep_range(AK7316_CTRL_DELAY_US, AK7316_CTRL_DELAY_US + 100);
	// standby
	ret = i2c_smbus_write_byte_data(client, 0x02, 0x40); // standy
	if (ret) {
		LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
		goto out;
	}
	usleep_range(2800, 3000); // wait over 2.71ms

	ret = i2c_smbus_read_byte_data(client, addr);
	if ((ret > 0) && ((ret & 0xFF) == value)) {
		LOG_INF("no need to update pid:0x%x", ret);
		ret = 0;
		goto out;
	} else {
		LOG_INF("pid(0x16) data:0x%x", ret);
	}

	// change to setting mode
	ret = i2c_smbus_write_byte_data(client, 0xAE, 0x3B);
	// pid parm setting
	ret = i2c_smbus_write_byte_data(client, addr, value);

	// strobe instruction with retry mechanism
	do {
		// strobe instruction
		ret = i2c_smbus_write_byte_data(client, 0x03, 0x02);
		if (ret < 0) {
			LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
			goto out;
		}

		msleep(180); // store delay 180ms

		// Read status register 0x4B to check store result
		ret = i2c_smbus_read_byte_data(client, 0x4B);
		if (ret < 0) {
			LOG_INF("%s:%d I2C read failure: %d", __func__, __LINE__, ret);
			goto out;
		}

		status_reg = ret & 0xFF;
		LOG_INF("read 0x4B:0x%x (retry: %d)", status_reg, retry_count);

		// Check if store memory success (bit 2 should be 0)
		if ((status_reg & 0x04) == 0) {
			LOG_INF("store memory success");
			break;
		} else {
			LOG_INF("store memory fail, retrying... (retry %d/%d)", retry_count + 1, MAX_RETRY);
			retry_count++;
		}
	} while (retry_count < MAX_RETRY);

	// release setting mode
	ret = i2c_smbus_write_byte_data(client, 0xAE, 0x00);
	if (ret < 0) {
		LOG_INF("%s:%d I2C failure: %d", __func__, __LINE__, ret);
		goto out;
	}
	ret = i2c_smbus_read_byte_data(client, addr);
	if ((ret > 0) && ((ret & 0xFF) == value)) {
		LOG_INF("pid update success:0x%x", ret);
		ret = 0;
	}

	LOG_INF("-");

out:
	ak7316_power_off2(ak7316);
	return ret;
}

static int ak7316_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct ak7316_device *ak7316;
	int ret;

	LOG_INF("+\n");

	ak7316 = devm_kzalloc(dev, sizeof(*ak7316), GFP_KERNEL);
	if (!ak7316)
		return -ENOMEM;

	ak7316->vin = devm_regulator_get(dev, "vin");
	if (IS_ERR(ak7316->vin)) {
		ret = PTR_ERR(ak7316->vin);
		if (ret != -EPROBE_DEFER)
			LOG_INF("cannot get vin regulator\n");
		return ret;
	}

	ak7316->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(ak7316->vdd)) {
		ret = PTR_ERR(ak7316->vdd);
		if (ret != -EPROBE_DEFER)
			LOG_INF("cannot get vdd regulator\n");
		return ret;
	}

	ak7316->vcamaf_pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(ak7316->vcamaf_pinctrl)) {
		ret = PTR_ERR(ak7316->vcamaf_pinctrl);
		ak7316->vcamaf_pinctrl = NULL;
		LOG_INF("cannot get pinctrl\n");
	} else {
		ak7316->vcamaf_on = pinctrl_lookup_state(
			ak7316->vcamaf_pinctrl, "vcamaf_on");

		if (IS_ERR(ak7316->vcamaf_on)) {
			ret = PTR_ERR(ak7316->vcamaf_on);
			ak7316->vcamaf_on = NULL;
			LOG_INF("cannot get vcamaf_on pinctrl\n");
		}

		ak7316->vcamaf_off = pinctrl_lookup_state(
			ak7316->vcamaf_pinctrl, "vcamaf_off");

		if (IS_ERR(ak7316->vcamaf_off)) {
			ret = PTR_ERR(ak7316->vcamaf_off);
			ak7316->vcamaf_off = NULL;
			LOG_INF("cannot get vcamaf_off pinctrl\n");
		}
	}

	v4l2_i2c_subdev_init(&ak7316->sd, client, &ak7316_ops);
	ak7316->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	ak7316->sd.internal_ops = &ak7316_int_ops;

	ret = ak7316_init_controls(ak7316);
	if (ret)
		goto err_cleanup;

#if IS_ENABLED(CONFIG_MEDIA_CONTROLLER)
	ret = media_entity_pads_init(&ak7316->sd.entity, 0, NULL);
	if (ret < 0)
		goto err_cleanup;

	ak7316->sd.entity.function = MEDIA_ENT_F_LENS;
#endif

	ret = v4l2_async_register_subdev(&ak7316->sd);
	if (ret < 0)
		goto err_cleanup;

	// update pid
	if (ak7316_set_setting(ak7316)) {
		LOG_INF("ak7316_set_setting failed");
	}

	LOG_INF("-\n");

	return 0;

err_cleanup:
	ak7316_subdev_cleanup(ak7316);
	return ret;
}

static void ak7316_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct ak7316_device *ak7316 = sd_to_ak7316_vcm(sd);

	LOG_INF("+\n");

	ak7316_subdev_cleanup(ak7316);

	LOG_INF("-\n");
}

static const struct i2c_device_id ak7316_id_table[] = {
	{ AK7316_NAME, 0 },
	{ },
};
MODULE_DEVICE_TABLE(i2c, ak7316_id_table);

static const struct of_device_id ak7316_of_table[] = {
	{.compatible = "oplus,ak7316_tele_25075"},
	{ },
};
MODULE_DEVICE_TABLE(of, ak7316_of_table);

static struct i2c_driver ak7316_i2c_driver = {
	.driver = {
		.name = AK7316_NAME,
		.of_match_table = ak7316_of_table,
	},
	.probe  = ak7316_probe,
	.remove = ak7316_remove,
	.id_table = ak7316_id_table,
};

module_i2c_driver(ak7316_i2c_driver);

MODULE_AUTHOR("XXX");
MODULE_DESCRIPTION("AK7316 VCM driver");
MODULE_LICENSE("GPL v2");
