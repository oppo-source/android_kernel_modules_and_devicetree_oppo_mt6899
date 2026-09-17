/*
 *****************************************************************************
 * Copyright by ams OSRAM AG                                                 *
 * All rights are reserved.                                                  *
 *                                                                           *
 * IMPORTANT - PLEASE READ CAREFULLY BEFORE COPYING, INSTALLING OR USING     *
 * THE SOFTWARE.                                                             *
 *                                                                           *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS       *
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT         *
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS         *
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT  *
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,     *
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT          *
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,     *
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY     *
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT       *
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE     *
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.      *
 *****************************************************************************
 */

/*! \file tmf8806_driver.c - TMF8806 driver
 * \brief Device driver for measuring Distance in mm.
 */

/* -------------------------------- includes -------------------------------- */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/init.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/string.h>
#include <linux/interrupt.h>
#include <linux/firmware.h>
#include <linux/irq.h>
#include <linux/device.h>
#include <linux/sysfs.h>
#include <linux/i2c.h>
#include <linux/platform_device.h>
#include <linux/gpio/consumer.h>
#include <linux/pm_runtime.h>
#include <linux/printk.h>
#include <linux/poll.h>
#include "tmf8806_driver.h"
#include "tmf8806.h"
#include "tmf8806_hex_interpreter.h"
#include "tmf8806_shim.h"

/* -------------------------------- defines --------------------------------- */
#define APP_LOG_LEVEL               TMF8806_LOG_LEVEL_ERROR

#define TOF8806_APP_ID_REG               0x00
#define TOF8806_REQ_APP_ID_REG           0x02
#define TOF8806_CMD_DATA9_REG            0x06
#define TOF8806_APP_ID_BOOTLOADER        0x80
#define TOF8806_APP_ID_APP0              0xC0
#define TOF8806_RESULT_NUMBER_OFFSET     0x20

#define TOF8806_APP0_CMD_IDX             11
#define TOF8806_FACTORY_CAL_CMD_SIZE     14
#define TMF8806_FACTORY_CALIB_KITERS     40960 // kilo iterations for factory calibration

#define TMF8806_OSC_MIN_TRIM_VAL  -256
#define TMF8806_OSC_MAX_TRIM_VAL   255
#define TMF8806_IMAGE_START 0x20000000

#define TMF8806_COM_APP_ID                                  0x0   // register address
#define TMF8806_COM_APP_ID__application                     0xC0  // measurement application id
/* -------------------------------- variables ------------------------------- */
static struct tmf8806_platform_data tmf8806_pdata = {
	.tof_name = TOF_NAME,
	.ram_patch_fname = { "mainapp_PATCH_Maxwell.hex", },
};

#define REGISTER_DEBUG_MAX_LEN 64
static struct register_debug_data debug_data = {
	.reg_addr = 0x0,
	.reg_val  = 0x0,
	.len      = 0,
	.rw_flag  = -1,
};

static tmf8806_chip* g_tof8806_sensor_chip = NULL;
bool g_is_alread_runing = 0;			// tof have start
bool irq_thread_status  = 0;
int  g_error_result_cnt = 0;
atomic_t g_result_valid = ATOMIC_INIT(0);

static int tof8806_app0_poll_irq_thread(void *tof_chip);

/* Control commnad */
#define VIDIOC_MTK_G_TOF_INIT			_IOWR('V', BASE_VIDIOC_PRIVATE + 3, struct mtk_oplus_tof_info)
#define VIDIOC_MTK_G_TOF_INFO			_IOWR('V', BASE_VIDIOC_PRIVATE + 4, struct mtk_oplus_tof_info)
#define VIDIOC_OPLUS_S_TOF_CAPTURE		_IOW('V', BASE_VIDIOC_PRIVATE + 5, unsigned int)
#define VIDIOC_OPLUS_S_TOF_PERIOD		_IOW('V', BASE_VIDIOC_PRIVATE + 6, char *)
#define VIDIOC_OPLUS_S_TOF_ITERATIONS	_IOW('V', BASE_VIDIOC_PRIVATE + 7, char *)
#define VIDIOC_OPLUS_S_TOF_ALGSETTING	_IOW('V', BASE_VIDIOC_PRIVATE + 8, char *)
#define VIDIOC_OPLUS_S_TOF_CALIB		_IOW('V', BASE_VIDIOC_PRIVATE + 9, char [20])
#define VIDIOC_OPLUS_G_TOF_CALIB		_IOWR('V', BASE_VIDIOC_PRIVATE + 10, struct oplus_tof_get_info)
#define VIDIOC_OPLUS_S_TOF_TRIM			_IOWR('V', BASE_VIDIOC_PRIVATE + 11, char *)
#define VIDIOC_OPLUS_G_TOF_TRIM			_IOWR('V', BASE_VIDIOC_PRIVATE + 12, struct oplus_tof_get_info)
#define VIDIOC_OPLUS_G_TOF_XTALK		_IOWR('V', BASE_VIDIOC_PRIVATE + 13, struct oplus_tof_get_info)
#define VIDIOC_OPLUS_S_TOF_STOP			_IOW('V', BASE_VIDIOC_PRIVATE + 14, unsigned int)
#define VIDIOC_OPLUS_S_TOF_DEBUG		_IOW('V', BASE_VIDIOC_PRIVATE + 15, char *)
#define VIDIOC_OPLUS_S_TOF_CHIP_ENABLE	_IOW('V', BASE_VIDIOC_PRIVATE + 16, char *)
#define VIDIOC_OPLUS_S_TOF_HISTOGRAM_ENABLE	_IOW('V', BASE_VIDIOC_PRIVATE + 17, unsigned int)


static int tmf8806_oem_start(void)
{
	int error = 0;
	uint8_t intStatus = 0;
	tmf8806_chip *chip = g_tof8806_sensor_chip;
	AMS_MUTEX_LOCK(&chip->lock);
	enablePinHigh(chip);
	delayInMicroseconds(ENABLE_TIME_MS * 1000);
	tmf8806Wakeup(&chip->tof_core);
	error = tmf8806IsCpuReady(&chip->tof_core, CPU_READY_TIME_MS);
	if (error == 0) {
		LOG_ERR("CPU not ready");
		return -EIO;
	}
	if(tmf8806SwitchToRomApplication(&chip->tof_core) != BL_SUCCESS_OK){
		LOG_ERR("tmf8806SwitchToRomApplication fail");
		return -EIO;
	}
	tmf8806StopMeasurement(&chip->tof_core);
	tmf8806StartMeasurement(&chip->tof_core);
	intStatus = tmf8806GetAndClrInterrupts(&chip->tof_core, TMF8806_INTERRUPT_RESULT | TMF8806_INTERRUPT_DIAGNOSTIC);
	if (irq_thread_status == 0) {
		chip->app0_poll_irq = kthread_run(tof8806_app0_poll_irq_thread, (void *)g_tof8806_sensor_chip, "tof-irq_poll");
		if (IS_ERR(chip->app0_poll_irq)) {
			LOG_ERR("Error starting IRQ polling thread.");
			error = PTR_ERR(chip->app0_poll_irq);
			return -EIO;
		}
	} else {
		LOG_INF("starting IRQ polling thread, thread already start");
	}
	irq_thread_status = 1;
	AMS_MUTEX_UNLOCK(&chip->lock);
	return 0;
}

static ssize_t chip_enable(int capture)
{
	int rc = 0;
	tmf8806_chip *chip = g_tof8806_sensor_chip;

	LOG_INF("start, capture %d", capture);
	if (capture == DISABLE) {
  		if(g_is_alread_runing == 0) {
  			return 0;
  		}
  		g_is_alread_runing = 0;
  		if (irq_thread_status) {
  			(void)kthread_stop(chip->app0_poll_irq);
  		}
  		irq_thread_status = 0;

		if(chip->histogram_enable > 0) {
			tmf8806ConfigureHistograms(&chip->tof_core, 0);
		}
  		if (chip->tof_core.device.appVersion[0] == TOF8806_APP_ID_APP0) {
  			if (tmf8806StopMeasurement(&chip->tof_core) != APP_SUCCESS_OK) {
  				LOG_ERR("Stop Measurement fail");
  			}
  		}
		enablePinLow(chip);
  	} else {
  		if(g_is_alread_runing) {
  			return 0;
  		}
  		g_is_alread_runing = 1;
  		rc = tmf8806_oem_start();
  		if(rc != 0) {
  			LOG_ERR("start tof failed");
  		}
  	}
	return rc;
}


static void check_need_recover(void)
{
	tmf8806_chip *chip = g_tof8806_sensor_chip;

	// case1: appid is not as expected
	i2cRxReg(chip, 0, TMF8806_COM_APP_ID, 1, chip->tof_core.dataBuffer);
	if(TMF8806_COM_APP_ID__application != chip->tof_core.dataBuffer[0]) {
		LOG_ERR("appid is not as expected, need recover. appid = 0x%x", chip->tof_core.dataBuffer[0]);
		goto do_recover;
	}
	// case2: failed to get a valid result for several consecutive frames
	if(g_error_result_cnt > 5) {
		LOG_ERR("error result cnt is %d, need recover", g_error_result_cnt);
		g_error_result_cnt = 0;
		goto do_recover;
	}
	return;

do_recover:
	g_is_alread_runing = 0;
	atomic_set(&g_result_valid, 0);
	enablePinLow(chip);
	delayInMicroseconds(1000);
	chip_enable(ENABLE);
	return;
}


/**************************************************************************/
/* Sysfs callbacks                                                        */
/**************************************************************************/
static ssize_t __maybe_unused debug_log_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return scnprintf(buf, PAGE_SIZE, "debug log level:%d\n", tof_log_level);
}

static ssize_t __maybe_unused debug_log_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	sscanf(buf, "%d", &tof_log_level);
	LOG_INF("set tof_log_level:%d", tof_log_level);

	return count;
}

static ssize_t __maybe_unused measuring_result_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	tmf8806DistanceResultFrame result;

	result = chip->distance_result;
	return scnprintf(buf, PAGE_SIZE, "resultNum %d, reliability %d, distPeak %d, temperature %d\n", \
		result.resultNum, result.reliability, result.distPeak, result.temperature);
}

static ssize_t __maybe_unused register_debug_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	uint8_t data[REGISTER_DEBUG_MAX_LEN+1] = {0};
	ssize_t ret = 0;
	int error = 0;

	AMS_MUTEX_LOCK(&chip->lock);
	if(0 == debug_data.rw_flag) {
		error = i2cRxReg(chip, 0, debug_data.reg_addr, debug_data.len, data);
		if(!error) {
			ret = scnprintf(buf, PAGE_SIZE, "read reg:");
			for(int i = 0; i < debug_data.len; i++) {
				ret += scnprintf(buf + ret, PAGE_SIZE - ret, " addr-data: 0x%x - 0x%x\n", debug_data.reg_addr+i, data[i]);
			}
		}
	}
	else if(1 == debug_data.rw_flag) {
		error = i2cTxReg(chip, 0, debug_data.reg_addr, 1, &debug_data.reg_val);
		if(!error) {
			// read-back check
			error = i2cRxReg(chip, 0, debug_data.reg_addr, 1, data);
			if(!error && data[0] == debug_data.reg_val)
				ret = scnprintf(buf, PAGE_SIZE, "write reg: addr 0x%x, data 0x%x\n", debug_data.reg_addr, debug_data.reg_val);
		}
	}
	else {
		ret = scnprintf(buf, PAGE_SIZE, "invalid rw_flag: %d\n", debug_data.rw_flag);
	}
	AMS_MUTEX_UNLOCK(&chip->lock);
	if (error) {
		return -EIO;
	}
	return ret;
}

static ssize_t __maybe_unused register_debug_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	char rw_str[2] = {0};
	uint8_t temp = 0;
	sscanf(buf, "%1s %hhx %hhi", rw_str, &debug_data.reg_addr, &temp);
	if(!strncmp(rw_str, "r", 1)) {
		debug_data.rw_flag = 0;
		debug_data.len = temp;
		if(debug_data.len > REGISTER_DEBUG_MAX_LEN)
			debug_data.len = REGISTER_DEBUG_MAX_LEN;
	}
	else if(!strncmp(rw_str, "w", 1)) {
		debug_data.rw_flag = 1;
		debug_data.reg_val = temp;
	}
	else
		debug_data.rw_flag = -1;
	return count;
}

static ssize_t __maybe_unused request_ram_patch_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int error = -1;
	const struct firmware *cfg = NULL;
	const u8 *line;
	const u8 *line_end;
	u32 patch_size = 0;

	dev_info(dev, "%s\n", __func__);
	AMS_MUTEX_LOCK(&chip->lock);

	/* Check if bootloader mode */
	i2cRxReg(chip, 0, TOF8806_APP_ID_REG, 1, chip->tof_core.dataBuffer);
	if (chip->tof_core.dataBuffer[0] != TOF8806_APP_ID_BOOTLOADER) {
		dev_info(dev, "%s Download only in Bootloader mode\n", __func__);
		AMS_MUTEX_UNLOCK(&chip->lock);
		return -1;
	}

	/* Read in Hex Data */
	dev_info(dev, "Trying firmware: \'%s\'...\n", chip->pdata->ram_patch_fname[0]);
	error = request_firmware_direct(&cfg,chip->pdata->ram_patch_fname[0],   dev);
	if (error || !cfg) {
		dev_warn(dev," FW not available: %d\n", error);
		AMS_MUTEX_UNLOCK(&chip->lock);
		return -1;
	}

	intelHexInterpreterInitialise( );
	line = cfg->data;
	line_end = line;
	while ((line_end - cfg->data) < cfg->size) {
		line_end = strchrnul(line, '\n');
		patch_size += ((line_end - line) > INTEL_HEX_MIN_RECORD_SIZE) ?
						((line_end - line - INTEL_HEX_MIN_RECORD_SIZE) / 2) : 0;
		error = intelHexHandleRecord(chip, line_end - line, line);
		if (error) {
			dev_err(&chip->client->dev, "%s: Ram patch failed: %d\n", __func__, error);
			goto err_fmwdwnl;
		}
		line = ++line_end;
	}

	/*  Download Data */
	error = tmf8806DownloadFirmware(&chip->tof_core, TMF8806_IMAGE_START, patchImage, imageSize);
	if ( error != BL_SUCCESS_OK) {
		dev_err(dev, "Download Error %d\n", error);
		goto err_fmwdwnl;
	}

	/* Read Device Info */
	error = tmf8806ReadDeviceInfo(&chip->tof_core);
	if ( error != APP_SUCCESS_OK) {
		dev_err(dev, "Read Device Info Error %d\n", error);
		goto err_fmwdwnl;
	}
	tmf8806ClrAndEnableInterrupts(&chip->tof_core, TMF8806_INTERRUPT_RESULT| TMF8806_INTERRUPT_DIAGNOSTIC);
	dev_info(dev, "Download done\n");

err_fmwdwnl:
	AMS_MUTEX_UNLOCK(&chip->lock);
	return error ? -EIO : count;
}

/****** App0 cmd show/store functions  ******/
static ssize_t __maybe_unused app0_command_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int error, i;
	int len = 0;
	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	error = i2cRxReg(chip, 0, TOF8806_CMD_DATA9_REG, TOF8806_APP0_CMD_IDX, chip->tof_core.dataBuffer);
	AMS_MUTEX_UNLOCK(&chip->lock);
	if (error) {
		return -EIO;
	}
	for (i = 0; i < TOF8806_APP0_CMD_IDX; i++) {
		len += scnprintf(buf + len, PAGE_SIZE - len, "%#02x:%#02x\n", i, chip->tof_core.dataBuffer[i]);
	}

	return len;
}

static ssize_t __maybe_unused tmf8806_app0_meas_cmd_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	ssize_t ret = 0;
	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		 dev_info(dev, "%s cmd: %s buf %s \n", __func__, attr->attr.name, buf);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	if (!strncmp(attr->attr.name,"capture", strlen(attr->attr.name))) {
		ret += scnprintf(buf, PAGE_SIZE, "%#hhx\n", chip->tof_core.measureConfig.data.command);
	}
	else if (!strncmp(attr->attr.name,"iterations", strlen(attr->attr.name))) {
		ret += scnprintf(buf, PAGE_SIZE, "%hu\n", chip->tof_core.measureConfig.data.kIters);
	}
	else if (!strncmp(attr->attr.name,"period", strlen(attr->attr.name))) {
		 ret += scnprintf(buf, PAGE_SIZE, "%hhu\n", chip->tof_core.measureConfig.data.repetitionPeriodMs);
	}
	else if (!strncmp(attr->attr.name,"snr", strlen(attr->attr.name))) {
		 ret += scnprintf(buf, PAGE_SIZE, "%#hhx\n", *((char *)&chip->tof_core.measureConfig.data.snr));
	}
	else if (!strncmp(attr->attr.name,"capture_delay", strlen(attr->attr.name))) {
		 ret += scnprintf(buf, PAGE_SIZE, "%hhu\n", chip->tof_core.measureConfig.data.daxDelay100us);
	}
	else if (!strncmp(attr->attr.name,"gpio_setting", strlen(attr->attr.name))) {
		 ret += scnprintf(buf, PAGE_SIZE, "%#hhx\n", *((char *)&chip->tof_core.measureConfig.data.gpio));
	}
	else if (!strncmp(attr->attr.name,"alg_setting", strlen(attr->attr.name))) {
		 ret += scnprintf(buf, PAGE_SIZE, "%#hhx\n", *((char *)&chip->tof_core.measureConfig.data.algo));
	}
	else if (!strncmp(attr->attr.name,"data_setting", strlen(attr->attr.name))) {
		 ret += scnprintf(buf, PAGE_SIZE, "%#hhx\n", *((char *)&chip->tof_core.measureConfig.data.data));
	}
	else if (!strncmp(attr->attr.name,"spreadSpecVcsel", strlen(attr->attr.name))) {
		ret += scnprintf(buf, PAGE_SIZE, "%#hhx\n", *((char *)&chip->tof_core.measureConfig.data.spreadSpecVcselChp));
	}
	else if (!strncmp(attr->attr.name,"spreadSpecSpad", strlen(attr->attr.name))) {
		 ret += scnprintf(buf, PAGE_SIZE, "%#hhx\n", *((char *)&chip->tof_core.measureConfig.data.spreadSpecSpadChp));
	}
	else {
		ret += scnprintf(buf, PAGE_SIZE, "wrong cmd \n");
	}
	AMS_MUTEX_UNLOCK(&chip->lock);
	return ret;
}

static ssize_t __maybe_unused capture_show(struct device * dev, struct device_attribute * attr, char * buf)
 {
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused iterations_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused period_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused snr_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused capture_delay_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused gpio_setting_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused alg_setting_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused data_setting_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused spreadSpecVcsel_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused spreadSpecSpad_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	return tmf8806_app0_meas_cmd_show(dev, attr, buf);
}

static ssize_t __maybe_unused app0_command_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int len = 0;
	int error = 0;
	char bytes[TOF8806_APP0_CMD_IDX];
	dev_info(dev, "%s\n", __func__);
	AMS_MUTEX_LOCK(&chip->lock);

	len = sscanf(buf, "%hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx",
		  &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4], &bytes[5],
		  &bytes[6], &bytes[7], &bytes[8], &bytes[9], &bytes[10]);

	if ((len < 1) || (len > TOF8806_APP0_CMD_IDX))
		return -EINVAL;

	error = i2cTxReg(chip, 0, TMF8806_COM_CMD_REG + 1 - len, len, &bytes[0]);

	AMS_MUTEX_UNLOCK(&chip->lock);
	return  count;
}

static ssize_t __maybe_unused tmf8806_app0_cmd_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	ssize_t ret = count;
	int8_t error;
	char bytes[TOF8806_APP0_CMD_IDX];

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s cmd: %s buf: %s \n", __func__, attr->attr.name, buf);
	}

	AMS_MUTEX_LOCK(&chip->lock);

	if (!strncmp(attr->attr.name,"capture", strlen(attr->attr.name)))
	{
		//only for capture attr start and stop measurement
		ret = sscanf(buf, "%hhx", &chip->tof_core.measureConfig.data.command);
		if (ret == 1) {
			tmf8806ClrAndEnableInterrupts(&chip->tof_core, TMF8806_INTERRUPT_RESULT | TMF8806_INTERRUPT_DIAGNOSTIC );
			if (chip->tof_core.measureConfig.data.command > 0) {
				error = tmf8806StartMeasurement(&chip->tof_core);
			}
			else {
				error = tmf8806StopMeasurement(&chip->tof_core);
			}
			if (error != APP_SUCCESS_OK) {
				AMS_MUTEX_UNLOCK(&chip->lock);
				return -EIO;
			}
		}
	}
	else if (!strncmp(attr->attr.name,"iterations", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hu",  &chip->tof_core.measureConfig.data.kIters);
	}
	else if (!strncmp(attr->attr.name,"period", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhu", &chip->tof_core.measureConfig.data.repetitionPeriodMs);
	}
	else if (!strncmp(attr->attr.name,"snr", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhx", &bytes[0]);
		memcpy(&chip->tof_core.measureConfig.data.snr, bytes, 1);
	}
	else if (!strncmp(attr->attr.name,"capture_delay", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhu", &chip->tof_core.measureConfig.data.daxDelay100us);
	}
	else if (!strncmp(attr->attr.name,"gpio_setting", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhx", &bytes[0]);
		memcpy(&chip->tof_core.measureConfig.data.gpio, bytes, 1);
	}
	else if (!strncmp(attr->attr.name,"alg_setting", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhx", &bytes[0]);
		memcpy(&chip->tof_core.measureConfig.data.algo, bytes, 1);
	}
	else if (!strncmp(attr->attr.name,"data_setting", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhx", &bytes[0]);
		memcpy(&chip->tof_core.measureConfig.data.data, bytes, 1);
	}
	else if (!strncmp(attr->attr.name,"spreadSpecVcsel", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhx", &bytes[0]);
		memcpy(&chip->tof_core.measureConfig.data.spreadSpecVcselChp, bytes, 1);
	}
	else if (!strncmp(attr->attr.name,"spreadSpecSpad", strlen(attr->attr.name))) {
		ret = sscanf(buf, "%hhx", &bytes[0]);
		memcpy(&chip->tof_core.measureConfig.data.spreadSpecSpadChp, bytes, 1);
	}
	else {
		dev_info(dev, " cmd not found\n");
	}

	AMS_MUTEX_UNLOCK(&chip->lock);
	return (ret != 1) ? -EINVAL : count;
}


static ssize_t __maybe_unused capture_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused iterations_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused period_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused snr_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused capture_delay_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused gpio_setting_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused alg_setting_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused data_setting_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused spreadSpecVcsel_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

static ssize_t __maybe_unused spreadSpecSpad_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	return tmf8806_app0_cmd_store(dev, attr, buf,count);
}

/******** App0 functions  ********/
static ssize_t __maybe_unused app0_fac_calib_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	ssize_t ret = -1;
	char byte[TOF8806_FACTORY_CAL_CMD_SIZE];

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	memcpy(byte, &chip->tof_core.factoryCalib, TOF8806_FACTORY_CAL_CMD_SIZE);
	ret = scnprintf(buf, PAGE_SIZE, "%#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx %#hhx\n",
					byte[0], byte[1], byte[2], byte[3], byte[4], byte[5], byte[6],
					byte[7], byte[8], byte[9], byte[10], byte[11], byte[12], byte[13]);

	AMS_MUTEX_UNLOCK(&chip->lock);

	return ret;
}

static ssize_t __maybe_unused distance_thresholds_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	ssize_t ret = -EIO;
	uint8_t pers = 0;
	uint16_t lowThr,highThr = 0;

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	if (APP_SUCCESS_OK == tmf8806GetThresholds(&chip->tof_core, &pers, &lowThr, &highThr)) {
		ret = scnprintf(buf, PAGE_SIZE, "%hhu %hu %hu \n", pers, lowThr, highThr);
	}
	AMS_MUTEX_UNLOCK(&chip->lock);

	return ret;
}

static ssize_t __maybe_unused app0_fac_calib_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int ret;
	char byte[TOF8806_FACTORY_CAL_CMD_SIZE] = {0};

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	ret = sscanf(buf, "%hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx",
		  &byte[0], &byte[1], &byte[2], &byte[3], &byte[4], &byte[5], &byte[6],
		  &byte[7], &byte[8], &byte[9], &byte[10], &byte[11], &byte[12], &byte[13]);

	if (ret == TOF8806_FACTORY_CAL_CMD_SIZE) {
		tmf8806SetFactoryCalibration(&chip->tof_core, (tmf8806FactoryCalibData *) byte);
	}
	AMS_MUTEX_UNLOCK(&chip->lock);

	return (ret != TOF8806_FACTORY_CAL_CMD_SIZE) ? -EINVAL : count;
}

static ssize_t __maybe_unused app0_state_data_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int ret;
	char byte[TMF8806_COM_STATE_DATA_COMPRESSED];

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	ret = sscanf(buf, "%hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx %hhx",
		  &byte[0], &byte[1], &byte[2], &byte[3], &byte[4], &byte[5], &byte[6], &byte[7], &byte[8], &byte[9], &byte[10]);

	if (ret == TMF8806_COM_STATE_DATA_COMPRESSED) {
		tmf8806SetStateData(&chip->tof_core, (tmf8806StateData *) byte);
	}
	AMS_MUTEX_UNLOCK(&chip->lock);

	return (ret != TMF8806_COM_STATE_DATA_COMPRESSED) ? -EINVAL : count;
}

static ssize_t __maybe_unused distance_thresholds_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
 {
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int ret;
	uint8_t pers = 0;
	uint16_t lowThr, highThr = 0;

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	ret = sscanf(buf, "%hhu %hu %hu", &pers, &lowThr, &highThr);
	if (ret != 3)
		return -EINVAL;

	AMS_MUTEX_LOCK(&chip->lock);
	ret = tmf8806SetThresholds(&chip->tof_core, pers, lowThr, highThr);
	AMS_MUTEX_UNLOCK(&chip->lock);

	return (ret != APP_SUCCESS_OK) ? -EIO : count;
}

static ssize_t __maybe_unused app0_apply_fac_calib_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
 {
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int8_t ret;
	uint32_t timeout = 500;
	uint8_t irqs = 0;
	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	tmf8806ClrAndEnableInterrupts(&chip->tof_core, TMF8806_INTERRUPT_RESULT);
	ret = tmf8806FactoryCalibration(&chip->tof_core, TMF8806_FACTORY_CALIB_KITERS);

	if (ret == APP_SUCCESS_OK) {
		delayInMicroseconds(1000000); // needs more then 1 sec.
		while ( irqs == 0 && timeout-- > 0 )
		{
			delayInMicroseconds(10000);
			irqs = tmf8806GetAndClrInterrupts( &chip->tof_core, TMF8806_INTERRUPT_RESULT );
		}

		ret = tmf8806ReadFactoryCalibration(&chip->tof_core);
		if (ret != APP_SUCCESS_OK) {
			dev_info(dev, "No factory calibration page \n");
		}
		if (timeout == 0) {
			ret = -1;
		}
	}

	AMS_MUTEX_UNLOCK(&chip->lock);

	return (ret != BL_SUCCESS_OK) ? -EIO  : count;
}

static ssize_t __maybe_unused app0_clk_correction_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int ret;
	uint8_t clkenable = 0;

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	ret = sscanf(buf, "%hhx ", &clkenable);
	if (ret != 1)
		return -EINVAL;

	AMS_MUTEX_LOCK(&chip->lock);
	tmf8806ClkCorrection(&chip->tof_core, clkenable);
	AMS_MUTEX_UNLOCK(&chip->lock);

	return count;
}

static ssize_t __maybe_unused app0_histogram_readout_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int ret;
	uint8_t histograms = 0;

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	ret = sscanf(buf, "%hhx", &histograms);
	if (ret != 1)
		return -EINVAL;

	AMS_MUTEX_LOCK(&chip->lock);
	ret = tmf8806ConfigureHistograms(&chip->tof_core, histograms);
	AMS_MUTEX_UNLOCK(&chip->lock);

	return (ret != APP_SUCCESS_OK) ? -EIO : count;
}

static ssize_t __maybe_unused app0_ctrl_reg_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int error, i;
	int len = 0;

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	error = i2cRxReg(chip, 0, TOF8806_APP_ID_REG, TOF8806_RESULT_NUMBER_OFFSET, chip->tof_core.dataBuffer);
	AMS_MUTEX_UNLOCK(&chip->lock);
	if (error) {
		return -EIO;
	}
	for (i = 0; i < TOF8806_RESULT_NUMBER_OFFSET; i++) {
		len += scnprintf(buf + len, PAGE_SIZE - len, "%#02x:%#02x\n", i, chip->tof_core.dataBuffer[i]);
	}

	return len;
}

static ssize_t __maybe_unused app0_osc_trim_show(struct device * dev, struct device_attribute * attr, char * buf)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int error, trim = 0 ;
	int len = 0;

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	AMS_MUTEX_LOCK(&chip->lock);
	error = tmf8806_oscillator_trim(&chip->tof_core, &trim , 0);
	AMS_MUTEX_UNLOCK(&chip->lock);

	if (error) {
		return -EIO;
	}

	len += scnprintf(buf, PAGE_SIZE, "%d\n", trim);

	return len;
}

static ssize_t __maybe_unused app0_osc_trim_store(struct device * dev, struct device_attribute * attr, const char * buf, size_t count)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int ret;
	int trim = 0;

	if (chip->tof_core.logLevel & TMF8806_LOG_LEVEL_VERBOSE) {
		dev_info(dev, "%s\n", __func__);
	}

	ret = sscanf(buf, "%d", &trim);
	if (ret != 1)
		return -EINVAL;

	if ((trim > TMF8806_OSC_MAX_TRIM_VAL) || (trim < TMF8806_OSC_MIN_TRIM_VAL)) {
		dev_err(dev, "%s: Error clk trim setting is out of range [%d,%d]\n", __func__, -256, 255);
		return -EINVAL;
	}

	AMS_MUTEX_LOCK(&chip->lock);
	ret = tmf8806_oscillator_trim(&chip->tof_core, &trim , 1);
	AMS_MUTEX_UNLOCK(&chip->lock);

	return (ret != APP_SUCCESS_OK) ? -EIO : count;
}

/******** OUTPUT DATA ********/
static ssize_t __maybe_unused app0_tof_output_read(struct file * fp, struct kobject * kobj, struct bin_attribute * attr,
									char *buf, loff_t off, size_t size)
{
	struct device *dev = kobj_to_dev(kobj);
	tmf8806_chip *chip = dev_get_drvdata(dev);
	int read;
	u32 elem_len;

	AMS_MUTEX_LOCK(&chip->lock);
	elem_len = kfifo_peek_len(&chip->tof_output_fifo);
	dev_dbg(dev, "%s size: %u\n", __func__, (unsigned int) size);
	if (kfifo_len(&chip->tof_output_fifo)) {
		dev_dbg(dev, "fifo read elem_len: %u\n", elem_len);
		read = kfifo_out(&chip->tof_output_fifo, buf, elem_len);
		dev_dbg(dev, "fifo_len: %u\n", kfifo_len(&chip->tof_output_fifo));
		AMS_MUTEX_UNLOCK(&chip->lock);
		return elem_len;
	}
	AMS_MUTEX_UNLOCK(&chip->lock);
	return 0;
}
/**************************************************************************/
/* System File System                                                     */
/**************************************************************************/
/* Common Sysfs */
static DEVICE_ATTR_RW(debug_log);
static DEVICE_ATTR_RW(register_debug);
static DEVICE_ATTR_RO(measuring_result);

static struct attribute *tmf8806_debug_attrs[] = {
	&dev_attr_debug_log.attr,
	&dev_attr_register_debug.attr,
	&dev_attr_measuring_result.attr,
	NULL,
};
static const struct attribute_group tmf8806_debug_attr_group = {
  .name = "tmf8806_debug",
  .attrs = tmf8806_debug_attrs,
};
/* App0 Sysfs */
static DEVICE_ATTR_RW(app0_command);
static DEVICE_ATTR_RW(capture);
static DEVICE_ATTR_RW(iterations);
static DEVICE_ATTR_RW(period);
static DEVICE_ATTR_RW(snr);
static DEVICE_ATTR_RW(capture_delay);
static DEVICE_ATTR_RW(gpio_setting);
static DEVICE_ATTR_RW(alg_setting);
static DEVICE_ATTR_RW(data_setting);
static DEVICE_ATTR_RW(spreadSpecVcsel);
static DEVICE_ATTR_RW(spreadSpecSpad);
static DEVICE_ATTR_RW(app0_fac_calib);
static DEVICE_ATTR_WO(app0_state_data);
static DEVICE_ATTR_RW(distance_thresholds);
static DEVICE_ATTR_WO(app0_apply_fac_calib);
static DEVICE_ATTR_WO(app0_clk_correction);
static DEVICE_ATTR_WO(app0_histogram_readout);
static DEVICE_ATTR_RO(app0_ctrl_reg);
static DEVICE_ATTR_RW(app0_osc_trim);
static BIN_ATTR_RO(app0_tof_output, 0);

static struct bin_attribute *tof_app0_bin_attrs[] = {
  &bin_attr_app0_tof_output,
  NULL,
};
static struct attribute *tmf8806_app0_attrs[] = {
	&dev_attr_app0_command.attr,
	&dev_attr_capture.attr,
	&dev_attr_iterations.attr,
	&dev_attr_period.attr,
	&dev_attr_snr.attr,
	&dev_attr_capture_delay.attr,
	&dev_attr_gpio_setting.attr,
	&dev_attr_alg_setting.attr,
	&dev_attr_data_setting.attr,
	&dev_attr_spreadSpecVcsel.attr,
	&dev_attr_spreadSpecSpad.attr,
	&dev_attr_app0_fac_calib.attr,
	&dev_attr_app0_state_data.attr,
	&dev_attr_distance_thresholds.attr,
	&dev_attr_app0_apply_fac_calib.attr,
	&dev_attr_app0_clk_correction.attr,
	&dev_attr_app0_histogram_readout.attr,
	&dev_attr_app0_ctrl_reg.attr,
	&dev_attr_app0_osc_trim.attr,
	NULL,
};
static const struct attribute_group tmf8806_app0_attr_group = {
	.name = "tmf8806_app0",
	.attrs = tmf8806_app0_attrs,
	.bin_attrs = tof_app0_bin_attrs,
};
/*All groups*/
static const struct attribute_group *tmf8806_attr_groups[] = {
	&tmf8806_app0_attr_group,
	&tmf8806_debug_attr_group,
	NULL,
};

/**
 * tof_get_gpio_config - Get GPIO config from Device-Managed API
 *
 * @tmf8806_chip: tmf8806_chip pointer
 */
static int tof_get_gpio_config(tmf8806_chip *tof_chip)
{
	int error;
	struct device *dev;
	struct gpio_desc *gpiod;

	if (!tof_chip->client) {
		return -EINVAL;
	}
	dev = &tof_chip->client->dev;

	/* Get the enable line GPIO pin number */
	gpiod = devm_gpiod_get_optional(dev, TOF_GPIO_ENABLE_NAME, GPIOD_OUT_HIGH);
	if (gpiod == NULL) {
		LOG_ERR("fail, enable-gpio is not configured\n");
		return -EIO;
	} else if(IS_ERR(gpiod)) {
		error = PTR_ERR(gpiod);
		LOG_ERR("get enable-gpio fail, error:%d \n", error);
		return error;
	} else {
		tof_chip->pdata->gpiod_enable = gpiod;
		LOG_INF("enable-gpio %d", desc_to_gpio(gpiod));
	}

	/* Get the interrupt GPIO pin number */
	gpiod = devm_gpiod_get_optional(dev, TOF_GPIO_INT_NAME, GPIOD_IN);
	if (gpiod == NULL) {
		LOG_ERR("irq-gpio is not configured\n");
	} else if(IS_ERR(gpiod)) {
		error = PTR_ERR(gpiod);
		LOG_ERR("get irq-gpio fail, error:%d \n", error);
	} else {
		tof_chip->pdata->gpiod_interrupt = gpiod;
		LOG_INF("irq-gpio %d", desc_to_gpio(gpiod));
	}

	return 0;
}

/**
 * tof_irq_handler - The IRQ handler
 *
 * @irq: interrupt number.
 * @dev_id: private data pointer.
 *
 * Returns IRQ_HANDLED
 */
static irqreturn_t tof_irq_handler(int irq, void *dev_id)
{
	tmf8806_chip *chip = (tmf8806_chip *)dev_id;
	int size = 0;
	uint8_t cmd = 0;

	AMS_MUTEX_LOCK(&chip->lock);
	check_need_recover();
	size = tmf8806_app_process_irq(&chip->tof_core);
	if(0 == size) {
		i2cRxReg(chip, 0, TMF8806_COM_CMD_PREV, 1, &cmd);
		if(TMF8806_COM_CMD_STAT__cmd_measure == cmd) {
			g_error_result_cnt++;
		} else {
			g_error_result_cnt = 0;
		}
		LOG_ERR("get error result, cnt %d, cmd 0x%x\n", g_error_result_cnt, cmd);
	} else {
		g_error_result_cnt = 0;
	}
	AMS_MUTEX_UNLOCK(&chip->lock);

	return IRQ_HANDLED;
}

/**
 * tof_request_irq - request IRQ for given gpio
 *
 * @tof_chip: tmf8806_chip pointer
 *
 * Returns status of function devm_request_threaded_irq
 */
static int __maybe_unused tof_request_irq(tmf8806_chip *tof_chip)
{
	int irq = tof_chip->client->irq;
	unsigned long default_trigger = irqd_get_trigger_type(irq_get_irq_data(irq));
	dev_info(&tof_chip->client->dev, "irq: %d, trigger_type: %lu", irq, default_trigger);
	return devm_request_threaded_irq(&tof_chip->client->dev, tof_chip->client->irq, NULL, tof_irq_handler,
									default_trigger | IRQF_SHARED | IRQF_ONESHOT, tof_chip->client->name, tof_chip);
}

/**
 * tof8806_app0_poll_irq_thread -
 *
 * @tof_chip: tmf8806_chip pointer
 *
 * Returns 0
 */
static int tof8806_app0_poll_irq_thread(void *tof_chip)
{
	tmf8806_chip *chip = (tmf8806_chip *)tof_chip;

	chip->poll_period = chip->tof_core.measureConfig.data.repetitionPeriodMs * 1000;
	LOG_INF("Starting ToF irq polling thread, period: %u us", chip->poll_period);
	while (!kthread_should_stop()) {
		(void) tof_irq_handler(0, tof_chip);
		delayInMicroseconds(chip->poll_period);
	}
	return 0;
}

static int set_oplus_tofinfo(struct Oplus_TofInfo *tof_info)
{
	tmf8806_chip *chip = g_tof8806_sensor_chip;

	if (atomic_read(&g_result_valid) == 0) {
		LOG_ERR("No valid result yet");
		return -EFAULT;
	}
	tof_info->is_tof_supported = 1;
	tof_info->num_of_rows = 1;
	tof_info->num_of_cols = 1; /* Unit : mm */
	tof_info->dmax_distance[0] = 2500;
	tof_info->timestamp = 0;
	tof_info->error_status[0] = 0;
	AMS_MUTEX_LOCK(&chip->lock);
	tof_info->ranging_distance[0] = chip->distance_result.distPeak;
	tof_info->confidence = chip->distance_result.reliability;
	tof_info->result_cnt = chip->distance_result.resultNum;
	if(chip->histogram_enable > 0) {
		if(chip->tof_output_frame.frame.frameId == TMF8806_DIAG_HIST_ALG_PU_TDC_SUM) {
			memcpy(tof_info->histogram, chip->tof_output_frame.frame.payload, TMF8806_DATA_BUFFER_SIZE);
		} else {
			LOG_ERR("not support histType %d", chip->tof_output_frame.frame.frameId);
		}
	}
	AMS_MUTEX_UNLOCK(&chip->lock);

	return 0;
}

static int tmf8806_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	int ret;

	LOG_INF("start");
	ret = chip_enable(ENABLE);
	return ret;
}

static int tmf8806_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	int ret;

	LOG_INF("start");
	atomic_set(&g_result_valid, 0);
	ret = chip_enable(DISABLE);
	if (ret < 0) {
		LOG_INF("close fail, ret = %d\n", ret);
	}

	return ret;
}

static long tmf8806_ops_core_ioctl(struct v4l2_subdev *sd, unsigned int cmd, void *arg)
{
	int ret = 0;
	tmf8806_chip *chip = g_tof8806_sensor_chip;

	switch (cmd) {
	case VIDIOC_MTK_G_TOF_INIT:
	{
		struct mtk_oplus_tof_info *info = arg;
		struct Oplus_TofInfo tof_info;
		memset(&tof_info, 0, sizeof(struct Oplus_TofInfo));

		LOG_DBG("VIDIOC_MTK_G_TOF_INIT");
		AMS_MUTEX_LOCK(&chip->lock);
		chip_enable(ENABLE);
		AMS_MUTEX_UNLOCK(&chip->lock);
		ret = set_oplus_tofinfo(&tof_info);
		if (copy_to_user((void *)info->p_oplus_tof_info, &tof_info, sizeof(tof_info)))
			ret = -EFAULT;
	}
	break;

	case VIDIOC_MTK_G_TOF_INFO:
	{
		struct mtk_oplus_tof_info *info = arg;
		struct Oplus_TofInfo tof_info;
		memset(&tof_info, 0, sizeof(struct Oplus_TofInfo));

		LOG_DBG("VIDIOC_MTK_G_TOF_INFO");
		ret = set_oplus_tofinfo(&tof_info);
		if (copy_to_user((void *)info->p_oplus_tof_info, &tof_info, sizeof(tof_info)))
			ret = -EFAULT;
	}
	break;

	case VIDIOC_OPLUS_S_TOF_CAPTURE:
	{
		unsigned int *data = arg;
		LOG_DBG("VIDIOC_OPLUS_S_TOF_CAPTURE %d", *data);
		if (*data == 0) {
			atomic_set(&g_result_valid, 0);
		}
		//only for capture attr start and stop measurement
		AMS_MUTEX_LOCK(&chip->lock);
		tmf8806ClrAndEnableInterrupts(&chip->tof_core, TMF8806_INTERRUPT_RESULT | TMF8806_INTERRUPT_DIAGNOSTIC );
		if (*data > 0) {
			chip->xtalk_peak = 0;
			chip->xtalk_count = 0;
			ret = tmf8806StopMeasurement(&chip->tof_core);     //1226
			ret = tmf8806StartMeasurement(&chip->tof_core);
		}
		else {
			ret = tmf8806StopMeasurement(&chip->tof_core);
		}
		if (ret != APP_SUCCESS_OK) {
			AMS_MUTEX_UNLOCK(&chip->lock);
			return -EIO;
		}
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_S_TOF_PERIOD:
	{
		char *data = arg;
		unsigned int value = 0;
		LOG_DBG("VIDIOC_OPLUS_S_TOF_PERIOD");

		AMS_MUTEX_LOCK(&chip->lock);
		if (sscanf(data, "%u", &value) != 1) {
			AMS_MUTEX_UNLOCK(&chip->lock);
			LOG_INF("period_store fail");
			return -EIO;
		}
		LOG_INF("set period %dms", value);
		chip->tof_core.measureConfig.data.repetitionPeriodMs = (value > 0xff) ? 0xff : value;
		if (chip->tof_core.measureConfig.data.command > 0) {
			/* ret =  tmf8806StopMeasurement(&chip->tof_core);
			ret |= tmf8806StartMeasurement(&chip->tof_core); */
		}
		chip->poll_period = chip->tof_core.measureConfig.data.repetitionPeriodMs * 1000;
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_S_TOF_ITERATIONS:
	{
		char *data = arg;
		unsigned int value = 0;
		LOG_DBG("VIDIOC_OPLUS_S_TOF_ITERATIONS");

		AMS_MUTEX_LOCK(&chip->lock);
		if (sscanf(data, "%u", &value) != 1) {
			AMS_MUTEX_UNLOCK(&chip->lock);
			LOG_INF("iterations_store fail");
			return -EIO;
		}
		LOG_INF("set iterations %d", value);
		chip->tof_core.measureConfig.data.kIters = value / 1000;
		if (chip->tof_core.measureConfig.data.command > 0) {
			/* ret =  tmf8806StopMeasurement(&chip->tof_core);
			ret |= tmf8806StartMeasurement(&chip->tof_core); */
		}
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_S_TOF_ALGSETTING:
	{
		char *data = arg;
		uint8_t value = 0;
		LOG_DBG("VIDIOC_OPLUS_S_TOF_ALGSETTING");

		AMS_MUTEX_LOCK(&chip->lock);
		if (sscanf(data, "%hhx", &value) != 1) {
			AMS_MUTEX_UNLOCK(&chip->lock);
			LOG_INF("alg_setting_store fail");
			return -EIO;
		}
		LOG_INF("set alg_setting 0x%x", value);
		memcpy(&chip->tof_core.measureConfig.data.algo, &value, sizeof(struct _tmf8806MeasureCmdAlgoSettings));
		if (chip->tof_core.measureConfig.data.command > 0) {
			/* ret =  tmf8806StopMeasurement(&chip->tof_core);
			ret |= tmf8806StartMeasurement(&chip->tof_core); */
		}
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_S_TOF_CALIB:
	{
		char byte[TOF8806_FACTORY_CAL_CMD_SIZE] = {0};
		LOG_DBG("VIDIOC_OPLUS_S_TOF_CALIB");

		AMS_MUTEX_LOCK(&chip->lock);
		memcpy((void *)byte, arg, TOF8806_FACTORY_CAL_CMD_SIZE);
		tmf8806SetFactoryCalibration(&chip->tof_core, (tmf8806FactoryCalibData *) byte);
		chip->tof_core.measureConfig.data.data.factoryCal = 1;
		if (chip->tof_core.measureConfig.data.command > 0) {
			/* ret =  tmf8806StopMeasurement(&chip->tof_core);
			ret |= tmf8806StartMeasurement(&chip->tof_core); */
		}
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_G_TOF_CALIB:
	{
		uint32_t timeout = 500;
		uint8_t irqs = 0;
		struct oplus_tof_get_info *info = arg;
		struct Oplus_TofGetinfo tof_info;
		LOG_DBG("VIDIOC_OPLUS_G_TOF_CALIB");

		memset(&tof_info, 0, sizeof(struct Oplus_TofGetinfo));
		AMS_MUTEX_LOCK(&chip->lock);
		tmf8806StopMeasurement(&chip->tof_core);    //1224
		tmf8806ClrAndEnableInterrupts(&chip->tof_core, TMF8806_INTERRUPT_RESULT);
		ret = tmf8806FactoryCalibration(&chip->tof_core, TMF8806_FACTORY_CALIB_KITERS);

		if (ret == APP_SUCCESS_OK) {
			delayInMicroseconds(1000000); // needs more then 1 sec.
			while ( irqs == 0 && timeout-- > 0 )
			{
				delayInMicroseconds(10000);
				irqs = tmf8806GetAndClrInterrupts( &chip->tof_core, TMF8806_INTERRUPT_RESULT );
			}

			ret = tmf8806ReadFactoryCalibration(&chip->tof_core);
			if (ret != APP_SUCCESS_OK || timeout == 0) {
				LOG_ERR("No factory calibration page");
			} else {
				memcpy(tof_info.calibration_data, &chip->tof_core.factoryCalib, sizeof( tmf8806FactoryCalibData ));
			}
		}
		AMS_MUTEX_UNLOCK(&chip->lock);
		if(copy_to_user((void *)info->p_oplus_tof_get_info, &tof_info, sizeof(tof_info)))
			ret = -EFAULT;
	}
	break;

	case VIDIOC_OPLUS_S_TOF_TRIM:
	{
		char *data = arg;
		unsigned int value = 0;
		LOG_DBG("VIDIOC_OPLUS_S_TOF_TRIM");

		AMS_MUTEX_LOCK(&chip->lock);
		if (sscanf(data, "%u", &value) != 1) {
			AMS_MUTEX_UNLOCK(&chip->lock);
			LOG_INF("VIDIOC_OPLUS_S_TOF_TRIM fail");
			return -EIO;
		}
		LOG_INF("set trim %u", value);
		ret = tmf8806_oscillator_trim(&chip->tof_core, &value , 1);
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_G_TOF_TRIM:
	{
		struct oplus_tof_get_info *info = arg;
		struct Oplus_TofGetinfo tof_info;
		int value;
		LOG_DBG("VIDIOC_OPLUS_G_TOF_TRIM");

		memset(&tof_info, 0, sizeof(struct Oplus_TofGetinfo));
		AMS_MUTEX_LOCK(&chip->lock);
		ret = tmf8806_oscillator_trim(&chip->tof_core, &value , 0);
		AMS_MUTEX_UNLOCK(&chip->lock);
		if (ret < 0) {
			LOG_INF("tmf8806_oscillator_trim fail\n");
			return ret;
		} else {
			LOG_INF("get trim %u", value);
			scnprintf(tof_info.trim_data, sizeof(int), "%d\n", value);
			if (copy_to_user((void *)info->p_oplus_tof_get_info, &tof_info, sizeof(tof_info)))
				ret = -EFAULT;
		}
	}
	break;

	case VIDIOC_OPLUS_G_TOF_XTALK:
	{
		struct oplus_tof_get_info *info = arg;
		struct Oplus_TofGetinfo tof_info;

		LOG_DBG("VIDIOC_OPLUS_G_TOF_XTALK");
		memset(&tof_info, 0, sizeof(struct Oplus_TofGetinfo));
		AMS_MUTEX_LOCK(&chip->lock);
		ret = scnprintf(tof_info.xtalk_data, sizeof(uint32_t) , "%u\n", chip->distance_result.xtalk);
		AMS_MUTEX_UNLOCK(&chip->lock);
		LOG_INF("get xtalk %u", chip->distance_result.xtalk);
		if (ret < 0) {
			LOG_INF("app0_read_peak_crosstalk_show fail\n");
			return ret;
		} else {
			if (copy_to_user((void *)info->p_oplus_tof_get_info, &tof_info, sizeof(tof_info)))
				ret = -EFAULT;
		}
	}
	break;

	case VIDIOC_OPLUS_S_TOF_STOP:
	{
		unsigned int *data = arg;
		LOG_DBG("VIDIOC_OPLUS_S_TOF_STOP %d", *data);
		AMS_MUTEX_LOCK(&chip->lock);
		ret = chip_enable(*data);
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_S_TOF_DEBUG:
	{
		char *data = arg;
		int debug = 1;
		sscanf(data, "%d", &debug);
		tof_log_level = debug;
		LOG_INF("VIDIOC_OPLUS_S_TOF_DEBUG %d", debug);
	}
	break;

	case VIDIOC_OPLUS_S_TOF_CHIP_ENABLE:
	{
		unsigned int *data = arg;
		LOG_INF("VIDIOC_OPLUS_S_TOF_CHIP_ENABLE %d\n", *data);
		AMS_MUTEX_LOCK(&chip->lock);
		ret = chip_enable(*data);
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;

	case VIDIOC_OPLUS_S_TOF_HISTOGRAM_ENABLE:
	{
		char *data = arg;
		chip->histogram_enable = *data;
		LOG_INF("VIDIOC_OPLUS_S_TOF_HISTOGRAM_ENABLE %d\n", chip->histogram_enable);
		AMS_MUTEX_LOCK(&chip->lock);
		ret = tmf8806ConfigureHistograms(&chip->tof_core, *data);
		AMS_MUTEX_UNLOCK(&chip->lock);
	}
	break;
	default:
		ret = -ENOIOCTLCMD;
		break;
	}

	return ret;
}

static const struct v4l2_subdev_internal_ops tmf8806_int_ops = {
	.open = tmf8806_open,
	.close = tmf8806_close,
};

static struct v4l2_subdev_core_ops tmf8806_ops_core = {
	.ioctl = tmf8806_ops_core_ioctl,
};

static const struct v4l2_subdev_ops tmf8806_ops = {
	.core = &tmf8806_ops_core,
};

static void tmf8806_subdev_cleanup(oplusTmf8806Device *tmf8806)
{
	v4l2_async_unregister_subdev(&tmf8806->sd);
	v4l2_ctrl_handler_free(&tmf8806->ctrls);
#if IS_ENABLED(CONFIG_MEDIA_CONTROLLER)
	media_entity_cleanup(&tmf8806->sd.entity);
#endif
}

static int tmf8806_init_controls(oplusTmf8806Device *tmf8806)
{
	struct v4l2_ctrl_handler *hdl = &tmf8806->ctrls;
	/* const struct v4l2_ctrl_ops *ops = &tof8801_ois_ctrl_ops; */
	v4l2_ctrl_handler_init(hdl, 1);
	if (hdl->error)
		return hdl->error;
	tmf8806->sd.ctrl_handler = hdl;

	return 0;
}


static int tmf8806_probe(struct i2c_client *client)
{
	tmf8806_chip *chip;
	int error = 0;
	uint8_t app_id[1] = {TOF8806_APP_ID_APP0};

	/* Check I2C functionality */
	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C)) {
	  LOG_ERR("I2C check functionality failed.");
	  return -ENXIO;
	}
	/* Memory Alloc */
	chip = devm_kzalloc(&client->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip) {
		  LOG_ERR("Mem kzalloc failed.");
		  return -ENOMEM;
	}
	g_tof8806_sensor_chip = chip;
	/* Platform Setup */
	mutex_init(&chip->lock);

	v4l2_i2c_subdev_init(&chip->oplus_device.sd, client, &tmf8806_ops);
	chip->oplus_device.sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	chip->oplus_device.sd.internal_ops = &tmf8806_int_ops;
	error = tmf8806_init_controls(&chip->oplus_device);
	if (error)
		goto v4l2_err;

	chip->client = client;
	chip->pdata = &tmf8806_pdata;
	i2c_set_clientdata(client, chip);
	error = tof_get_gpio_config(chip);
	if (error) {
		LOG_ERR("Error gpio config.");
		goto v4l2_err;
	}
	//initialize kfifo for frame output
	INIT_KFIFO(chip->tof_output_fifo);
	chip->tof_output_frame.frame.frameId = 0;
	chip->tof_output_frame.frame.frameNumber = 0;
	chip->tof_output_frame.frame.payload_lsb = 0;
	chip->tof_output_frame.frame.payload_msb = 0;

	/* TMF8806 Setup */
	enablePinHigh(chip);
	tmf8806Initialise(&chip->tof_core, APP_LOG_LEVEL);
	delayInMicroseconds(ENABLE_TIME_MS * 1000);
	tmf8806Wakeup(&chip->tof_core);
	if (tmf8806IsCpuReady(&chip->tof_core, CPU_READY_TIME_MS) == 0) {
		LOG_ERR("CPU is not ready.");
		goto gpio_err;
	}
	if (i2cTxReg(chip, 0, TOF8806_REQ_APP_ID_REG, 1, app_id)) {
		LOG_ERR("Error setting REQ_APP_ID register.");
	}
	if (tmf8806IsApp0Ready(&chip->tof_core, 20) != 1) {
		LOG_ERR("App0 not ready.");
		error = -EIO; // in case of error
		goto gpio_err;
	}
	enablePinLow(chip);

#if IS_ENABLED(CONFIG_MEDIA_CONTROLLER)
	error = media_entity_pads_init(&chip->oplus_device.sd.entity, 0, NULL);
	if (error < 0)
		goto gpio_err;

	chip->oplus_device.sd.entity.function = MEDIA_ENT_F_LENS;
#endif

	error = v4l2_async_register_subdev(&chip->oplus_device.sd);
	if (error < 0)
		goto gpio_err;

	/* Sysfs Setup */
	error = sysfs_create_groups(&client->dev.kobj, tmf8806_attr_groups);
	if (error) {
		dev_err(&client->dev, "Error creating sysfs attribute group.\n");
		goto sysfs_err;
	}
	pm_runtime_enable(&client->dev);

	LOG_INF("end");
	return 0;

	/* Probe error handling */
sysfs_err:
	sysfs_remove_groups(&client->dev.kobj, tmf8806_attr_groups);
gpio_err:
	enablePinLow(chip);
	i2c_set_clientdata(client, NULL);
v4l2_err:
	tmf8806_subdev_cleanup(&chip->oplus_device);
	LOG_ERR("Probe failed.");
	return error;
}

static void tmf8806_remove(struct i2c_client *client)
{
	tmf8806_chip *chip = g_tof8806_sensor_chip;

	LOG_INF("start");
	tmf8806_subdev_cleanup(&chip->oplus_device);
	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		enablePinLow(chip);
	pm_runtime_set_suspended(&client->dev);

	if (chip->pdata->gpiod_interrupt != 0 && (PTR_ERR(chip->pdata->gpiod_interrupt) != -EBUSY)) {
		LOG_INF("clear gpio irqdata");
		devm_free_irq(&client->dev, client->irq, chip);
		devm_gpiod_put(&client->dev, chip->pdata->gpiod_interrupt);
	}
	if (chip->pdata->gpiod_enable)
	{
		LOG_INF("clear gpio enable");
		gpiod_direction_output(chip->pdata->gpiod_enable, 0);
		devm_gpiod_put(&client->dev, chip->pdata->gpiod_enable);
	}
	LOG_INF("clear sys attr");
	sysfs_remove_groups(&client->dev.kobj, tmf8806_attr_groups);
	i2c_set_clientdata(client, NULL);
	g_tof8806_sensor_chip = NULL;
	LOG_INF("end");

	return;
}

static int __maybe_unused tmf8806_ois_suspend(struct device *dev)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);

	return enablePinLow(chip);
}

static int __maybe_unused tmf8806_ois_resume(struct device *dev)
{
	tmf8806_chip *chip = dev_get_drvdata(dev);

	return enablePinHigh(chip);
}

/**************************************************************************/
/* Linux Driver Specific Code                                             */
/**************************************************************************/
static struct i2c_device_id tmf8806_idtable[] = {
	{ TOF_NAME, 0 },
	{ }
};

static const struct of_device_id tmf8806_of_match[] = {
	{ .compatible = TOF_OF_NAME },
	{ }
};

MODULE_DEVICE_TABLE(i2c, tmf8806_idtable);
MODULE_DEVICE_TABLE(of, tmf8806_of_match);

static const struct dev_pm_ops tmf8806_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(pm_runtime_force_suspend,
				pm_runtime_force_resume)
	SET_RUNTIME_PM_OPS(tmf8806_ois_suspend, tmf8806_ois_resume, NULL)
};

static struct i2c_driver tmf8806_driver = {
	.driver = {
		.name = TOF_NAME,
		.pm = &tmf8806_pm_ops,
		.of_match_table = of_match_ptr(tmf8806_of_match),
	},
	.probe = tmf8806_probe,
	.remove = tmf8806_remove,
	.id_table = tmf8806_idtable,
};

module_i2c_driver(tmf8806_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("ams-OSRAM AG TMF8806 ToF sensor driver");
MODULE_VERSION("1.4");
