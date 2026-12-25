// SPDX-License-Identifier: GPL-2.0+
/*
 * Jadard Touch IC driver
 *
 * Copyright (c) 2018-2025 Jadard Technology Corporation.
 *
 *  This software is licensed under the terms of the GNU General Public
 *  License version 2,  as published by the Free Software Foundation,  and
 *  may be copied,  distributed,  and modified under those terms.
 *
 *  This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */
#include "jadard_platform.h"
#include "jadard_module.h"

extern struct jadard_ts_data *pjadard_ts_data;
extern struct jadard_ic_data *pjadard_ic_data;
extern struct jadard_report_data *pjadard_report_data;
extern struct jadard_module_fp g_module_fp;

static bool gesture_wakeup = true;
module_param(gesture_wakeup, bool, 0644);
MODULE_PARM_DESC(gesture_wakeup, "Keep JD9365TX alive with gesture wakeup during display sleep");

static bool sleep_poll_wakeup = true;
module_param(sleep_poll_wakeup, bool, 0644);
MODULE_PARM_DESC(sleep_poll_wakeup, "Poll JD9365TX LPWUG RAM during sleep to wake on touch");

static unsigned int sleep_poll_ms = 100;
module_param(sleep_poll_ms, uint, 0644);
MODULE_PARM_DESC(sleep_poll_ms, "LPWUG sleep polling interval in ms (default 100)");

/* Low-power touch wakeup state block address */
#define JD9365TX_LPWUG_STATE_ADDR	0x20006874

/* Allwinner A733 (sun60iw2) DSI1 register offsets for panel sleep control. */
#define SUNXI_DSI_GCTL			0x000
#define SUNXI_DSI_GCTL_EN		BIT(0)
#define SUNXI_DSI_BASIC_CTL0		0x010
#define SUNXI_DSI_BASIC_CTL0_INST_ST	BIT(0)
#define SUNXI_DSI_BASIC_SIZE0		0x018
#define SUNXI_DSI_BASIC_SIZE1		0x01c
#define SUNXI_DSI_INST_JUMP_SEL		0x048
#define SUNXI_DSI_START_LPTX		0x000f0004
#define SUNXI_DSI_CMD_CTL		0x200
#define SUNXI_DSI_DEBUG_VIDEO0		0x2e0
#define SUNXI_DSI_CMD_TX		0x300
#define SUNXI_DSI_DCS_DISPOFF_PKT	0x06002805	/* DT=0x05, 0x28, ECC=0x06 */
#define SUNXI_DSI_DCS_SLPIN_PKT		0x2c001005	/* DT=0x05, 0x10, ECC=0x2c */

static void jadard_sunxi_dsi_send_lptx(struct jadard_ts_data *ts, u32 pkt)
{
	u32 ctl0, cmd_ctl;
	int i;

	writel(pkt, ts->dsi_base + SUNXI_DSI_CMD_TX);
	cmd_ctl = readl(ts->dsi_base + SUNXI_DSI_CMD_CTL);
	cmd_ctl = (cmd_ctl & ~0xffU) | 3;
	writel(cmd_ctl, ts->dsi_base + SUNXI_DSI_CMD_CTL);

	writel(SUNXI_DSI_START_LPTX, ts->dsi_base + SUNXI_DSI_INST_JUMP_SEL);
	ctl0 = readl(ts->dsi_base + SUNXI_DSI_BASIC_CTL0);
	writel(ctl0 & ~SUNXI_DSI_BASIC_CTL0_INST_ST,
	       ts->dsi_base + SUNXI_DSI_BASIC_CTL0);
	writel(ctl0 | SUNXI_DSI_BASIC_CTL0_INST_ST,
	       ts->dsi_base + SUNXI_DSI_BASIC_CTL0);

	for (i = 0; i < 500; i++) {
		if (!(readl(ts->dsi_base + SUNXI_DSI_BASIC_CTL0) &
		      SUNXI_DSI_BASIC_CTL0_INST_ST))
			break;
		udelay(10);
	}
	if (i == 500)
		JD_W("DSI LPTX timeout for pkt 0x%08x\n", pkt);
}

/*
 * Stop HS video cleanly in VFP, send Display Off (0x28) and Sleep In (0x10)
 * in LP-11, and disable the DSI controller.
 */
static void jadard_sunxi_panel_sleep(struct jadard_ts_data *ts,
				     unsigned int slpin_wait_ms)
{
	u32 gctl, ctl0, size0, size1;
	u32 vsa, vbp, vact, vt, vfp_start, line;
	int i;

	if (!ts->dsi_base)
		return;

	gctl = readl(ts->dsi_base + SUNXI_DSI_GCTL);
	if (!(gctl & SUNXI_DSI_GCTL_EN))
		return;

	size0 = readl(ts->dsi_base + SUNXI_DSI_BASIC_SIZE0);
	size1 = readl(ts->dsi_base + SUNXI_DSI_BASIC_SIZE1);
	vsa = size0 & 0xfff;
	vbp = (size0 >> 16) & 0xfff;
	vact = size1 & 0xfff;
	vt = (size1 >> 16) & 0x1fff;
	vfp_start = vsa + vbp + vact;

	if (vt > vfp_start + 20) {
		for (i = 0; i < 250; i++) {
			line = readl(ts->dsi_base + SUNXI_DSI_DEBUG_VIDEO0) & 0x1fff;
			if (line >= vfp_start + 5 && line < vt - 15)
				break;
			usleep_range(80, 120);
		}
	}

	/* Stop HS video cleanly and leave lanes in LP-11 for LPTX commands */
	ctl0 = readl(ts->dsi_base + SUNXI_DSI_BASIC_CTL0);
	writel(ctl0 & ~SUNXI_DSI_BASIC_CTL0_INST_ST,
	       ts->dsi_base + SUNXI_DSI_BASIC_CTL0);
	writel(gctl & ~SUNXI_DSI_GCTL_EN, ts->dsi_base + SUNXI_DSI_GCTL);
	udelay(50);
	writel(gctl | SUNXI_DSI_GCTL_EN, ts->dsi_base + SUNXI_DSI_GCTL);

	jadard_sunxi_dsi_send_lptx(ts, SUNXI_DSI_DCS_DISPOFF_PKT);
	msleep(50);
	jadard_sunxi_dsi_send_lptx(ts, SUNXI_DSI_DCS_SLPIN_PKT);
	msleep(slpin_wait_ms);

	gctl = readl(ts->dsi_base + SUNXI_DSI_GCTL);
	if (gctl & SUNXI_DSI_GCTL_EN) {
		ctl0 = readl(ts->dsi_base + SUNXI_DSI_BASIC_CTL0);
		writel(ctl0 & ~SUNXI_DSI_BASIC_CTL0_INST_ST,
		       ts->dsi_base + SUNXI_DSI_BASIC_CTL0);
		writel(gctl & ~SUNXI_DSI_GCTL_EN,
		       ts->dsi_base + SUNXI_DSI_GCTL);
	}
}

static void jadard_report_wakeup_key(struct jadard_ts_data *ts)
{
	if (!ts->wakeup_dev)
		return;

	if (time_before(jiffies, ts->wakeup_ready_jiffies))
		return;

	if (ts->last_wakeup_jiffies &&
	    time_before(jiffies, ts->last_wakeup_jiffies + msecs_to_jiffies(1000)))
		return;

	ts->last_wakeup_jiffies = jiffies;
	JD_I("Touch wakeup triggered -> emitting KEY_WAKEUP\n");
	input_report_key(ts->wakeup_dev, KEY_WAKEUP, 1);
	input_sync(ts->wakeup_dev);
	input_report_key(ts->wakeup_dev, KEY_WAKEUP, 0);
	input_sync(ts->wakeup_dev);
}

#ifdef CONFIG_JD_HID
extern struct jadard_i2c_hid *ihid;
#endif

int jadard_dev_set(struct jadard_ts_data *ts)
{
	ts->input_dev = input_allocate_device();

	if (ts->input_dev == NULL) {
		JD_E("%s: Failed to allocate input device\n", __func__);
		return -ENOMEM;
	}
	ts->input_dev->name = "jadard-touchscreen";
	ts->input_dev->id.bustype = BUS_I2C;
	ts->input_dev->dev.parent = ts->dev;

	ts->wakeup_dev = input_allocate_device();
	if (ts->wakeup_dev != NULL) {
		ts->wakeup_dev->name = "jadard-wakeup";
		ts->wakeup_dev->id.bustype = BUS_I2C;
		ts->wakeup_dev->dev.parent = ts->dev;
	} else {
		JD_W("%s: Failed to allocate wakeup input device\n", __func__);
	}

	if (pjadard_ic_data->JD_STYLUS_EN) {
		ts->stylus_dev = input_allocate_device();

		if (ts->stylus_dev == NULL) {
			JD_E("%s: Failed to allocate input stylus_dev\n", __func__);
			if (ts->wakeup_dev) {
				input_free_device(ts->wakeup_dev);
				ts->wakeup_dev = NULL;
			}
			input_free_device(ts->input_dev);
			return -ENOMEM;
		}
		ts->stylus_dev->name = "jadard-stylus";
	}

	return 0;
}

int jadard_input_register_device(struct input_dev *input_dev)
{
	return input_register_device(input_dev);
}

#ifdef JD_SPRD_EIC_MODE
static int jadard_pinctrl_init(struct jadard_platform_data *pdata)
{
	int ret = 0;

	pdata->pinctrl = devm_pinctrl_get(pjadard_ts_data->dev);
	if (IS_ERR_OR_NULL(pdata->pinctrl)) {
		JD_E("Failed to get pinctrl, please check dts\n");
		ret = PTR_ERR(pdata->pinctrl);
		return ret;
	}

	pdata->pin_eic = pinctrl_lookup_state(pdata->pinctrl, "eic_16");
	if (IS_ERR_OR_NULL(pdata->pin_eic)) {
		JD_E("Pin state [eic_16] not found\n");
		ret = PTR_ERR(pdata->pin_eic);
		return ret;
	} else {
		ret = pinctrl_select_state(pdata->pinctrl, pdata->pin_eic);
		if (ret) {
			JD_E("Set extint0 pin state error\n");
			return ret;
		}
	}

	pdata->pin_gpio = pinctrl_lookup_state(pdata->pinctrl, "gpio_144");
	if (IS_ERR_OR_NULL(pdata->pin_gpio)) {
		JD_E("Pin state [gpio_144] not found\n");
		ret = PTR_ERR(pdata->pin_gpio);
		return ret;
	}

	JD_I("%s: success\n", __func__);

	return 0;
}
#endif

int jadard_parse_dt(struct jadard_ts_data *ts,
					struct jadard_platform_data *pdata)
{
	int coords_size = 0;
	uint32_t coords[4] = {0};
	uint32_t ret, data;
	struct property *prop = NULL;
	struct device_node *dt = pjadard_ts_data->client->dev.of_node;

	ret = of_property_read_u32(dt, "jadard,panel-max-points", &data);
	pjadard_ic_data->JD_MAX_PT = (!ret ? data : 10);
	ret = of_property_read_u32(dt, "jadard,int-is-edge", &data);
	pjadard_ic_data->JD_INT_EDGE = (!ret ? (data > 0 ? true : false) : true);
	ret = of_property_read_u32(dt, "jadard,stylus", &data);
	pjadard_ic_data->JD_STYLUS_EN = (!ret ? (data > 0 ? true : false) : false);

	JD_I("DT:MAX_PT = %d, INT_IS_EDGE = %d, STYLUS_EN = %d\n", pjadard_ic_data->JD_MAX_PT,
		pjadard_ic_data->JD_INT_EDGE, pjadard_ic_data->JD_STYLUS_EN);

	prop = of_find_property(dt, "jadard,panel-sense-nums", NULL);
	if (prop) {
		coords_size = prop->length / sizeof(uint32_t);

		if (coords_size != 2) {
			JD_E("%s:Invalid panel sense number size %d\n", __func__, coords_size);
			return -EINVAL;
		}
	}

	if (of_property_read_u32_array(dt, "jadard,panel-sense-nums", coords, coords_size) == 0) {
		pjadard_ic_data->JD_X_NUM = coords[0];
		pjadard_ic_data->JD_Y_NUM = coords[1];
		JD_I("DT:panel-sense-num = %d, %d\n",
			pjadard_ic_data->JD_X_NUM, pjadard_ic_data->JD_Y_NUM);
	}

	prop = of_find_property(dt, "jadard,panel-coords", NULL);
	if (prop) {
		coords_size = prop->length / sizeof(uint32_t);

		if (coords_size != 4) {
			JD_E("%s:Invalid panel coords size %d\n", __func__, coords_size);
			return -EINVAL;
		}
	}

	if (of_property_read_u32_array(dt, "jadard,panel-coords", coords, coords_size) == 0) {
		pdata->abs_x_min = coords[0];
		pdata->abs_x_max = coords[1];
		pdata->abs_y_min = coords[2];
		pdata->abs_y_max = coords[3];
		pjadard_ic_data->JD_X_RES = pdata->abs_x_max;
		pjadard_ic_data->JD_Y_RES = pdata->abs_y_max;

		JD_I("DT:panel-coords = %d, %d, %d, %d\n", pdata->abs_x_min,
			pdata->abs_x_max, pdata->abs_y_min, pdata->abs_y_max);
	}

#ifdef JD_SPRD_EIC_MODE
	if (jadard_pinctrl_init(pdata))
		JD_I("DT: pinctrl init failed\n");
#endif

	pdata->gpio_irq = of_get_named_gpio(dt, "jadard,irq-gpio", 0);
	if (!gpio_is_valid(pdata->gpio_irq))
		JD_I("DT:gpio_irq value is not valid\n");

	pdata->gpio_reset = of_get_named_gpio(dt, "jadard,rst-gpio", 0);
	if (!gpio_is_valid(pdata->gpio_reset))
		JD_I("DT:gpio_rst value is not valid\n");

	JD_I("DT:gpio_irq = %d, gpio_rst = %d\n", pdata->gpio_irq, pdata->gpio_reset);

	return 0;
}

#ifdef CONFIG_JD_HID
int jadard_bus_read_single(uint8_t *data, uint16_t data_len, uint8_t toRetry)
{
	int retry;
	struct i2c_client *client = pjadard_ts_data->client;
	struct i2c_msg msg[] = {
		{
			.addr = client->addr,
			.flags = client->flags & I2C_M_TEN,
			.flags = client->flags | I2C_M_RD,
			.len = data_len,
			.buf = data,
		}
	};

	mutex_lock(&pjadard_ts_data->rw_lock);

	for (retry = 0; retry < toRetry; retry++) {
		if (i2c_transfer(client->adapter, msg, 1) == 1)
			break;

		msleep(20);
	}

	if (retry == toRetry) {
		JD_E("%s: i2c_read_block retry over %d\n",
		  __func__, toRetry);
		mutex_unlock(&pjadard_ts_data->rw_lock);
		return -EIO;
	}

	mutex_unlock(&pjadard_ts_data->rw_lock);
	return 0;
}
#endif

int jadard_bus_read(uint8_t *cmd, uint8_t cmd_len, uint8_t *data, uint32_t data_len, uint8_t toRetry)
{
	int retry;
	struct i2c_client *client = pjadard_ts_data->client;
	struct i2c_msg msg[] = {
		{
			.addr = client->addr,
			.flags = 0,
			.len = cmd_len,
			.buf = cmd,
		},
		{
			.addr = client->addr,
			.flags = I2C_M_RD,
			.len = data_len,
			.buf = data,
		}
	};

	mutex_lock(&pjadard_ts_data->rw_lock);

	for (retry = 0; retry < toRetry; retry++) {
		if (i2c_transfer(client->adapter, msg, 2) == 2)
			break;

		msleep(20);
	}

	if (retry == toRetry) {
		JD_E("%s: i2c_read_block retry over %d\n",
		  __func__, toRetry);
		mutex_unlock(&pjadard_ts_data->rw_lock);
		return -EIO;
	}

	mutex_unlock(&pjadard_ts_data->rw_lock);
	return 0;
}

int jadard_bus_write(uint8_t *cmd, uint8_t cmd_len, uint8_t *data, uint32_t data_len, uint8_t toRetry)
{
	int retry;
	uint8_t *buf = NULL;
	struct i2c_client *client = pjadard_ts_data->client;
	struct i2c_msg msg;

	mutex_lock(&pjadard_ts_data->rw_lock);

	buf = kzalloc((cmd_len + data_len) * sizeof(uint8_t), GFP_KERNEL);
	if (buf == NULL) {
		JD_E("%s: Memory alloc fail\n", __func__);
		mutex_unlock(&pjadard_ts_data->rw_lock);
		return -ENOMEM;
	}

	memset(&msg, 0, sizeof(struct i2c_msg));
	/* Set I2C packet info. */
	msg.addr = client->addr;
	msg.flags = 0;
	msg.len = cmd_len + data_len;
	msg.buf = buf;

	memcpy(buf, cmd, cmd_len);
	memcpy(buf + cmd_len, data, data_len);

	for (retry = 0; retry < toRetry; retry++) {
		if (i2c_transfer(client->adapter, &msg, 1) == 1)
			break;

		msleep(20);
	}

	if (retry == toRetry) {
		JD_E("%s: i2c_write_block retry over %d\n",
		  __func__, toRetry);
		kfree(buf);
		mutex_unlock(&pjadard_ts_data->rw_lock);
		return -EIO;
	}

	kfree(buf);
	mutex_unlock(&pjadard_ts_data->rw_lock);
	return 0;
}

void jadard_int_enable(bool enable)
{
	int irqnum = pjadard_ts_data->client->irq;
	unsigned long irqflags = 0;

	spin_lock_irqsave(&pjadard_ts_data->irq_active, irqflags);

	if (enable && (pjadard_ts_data->irq_enabled == 0)) {
		enable_irq(irqnum);
		pjadard_ts_data->irq_enabled = 1;
	} else if ((!enable) && (pjadard_ts_data->irq_enabled == 1)) {
		disable_irq_nosync(irqnum);
		pjadard_ts_data->irq_enabled = 0;
	}

	JD_I("irq_enable = %d\n", pjadard_ts_data->irq_enabled);
	spin_unlock_irqrestore(&pjadard_ts_data->irq_active, irqflags);
}

void jadard_gpio_set_value(int pin_num, uint8_t value)
{
	gpio_set_value(pin_num, value);
}

#if defined(CONFIG_JD_DB)
static int jadard_regulator_configure(struct jadard_platform_data *pdata)
{
	int retval;
	struct i2c_client *client = pjadard_ts_data->client;

	pdata->vcc_dig = regulator_get(&client->dev, "vdd");

	if (IS_ERR(pdata->vcc_dig)) {
		JD_E("%s: Failed to get regulator vdd\n",
		  __func__);
		retval = PTR_ERR(pdata->vcc_dig);
		return retval;
	}

	pdata->vcc_ana = regulator_get(&client->dev, "avdd");

	if (IS_ERR(pdata->vcc_ana)) {
		JD_E("%s: Failed to get regulator avdd\n",
		  __func__);
		retval = PTR_ERR(pdata->vcc_ana);
		regulator_put(pdata->vcc_ana);
		return retval;
	}

	return 0;
};

static int jadard_power_on(struct jadard_platform_data *pdata, bool on)
{
	int retval;

	if (on) {
		retval = regulator_enable(pdata->vcc_dig);

		if (retval) {
			JD_E("%s: Failed to enable regulator vdd\n",
			  __func__);
			return retval;
		}

		msleep(100);
		retval = regulator_enable(pdata->vcc_ana);

		if (retval) {
			JD_E("%s: Failed to enable regulator avdd\n",
			  __func__);
			regulator_disable(pdata->vcc_dig);
			return retval;
		}
	} else {
		regulator_disable(pdata->vcc_dig);
		regulator_disable(pdata->vcc_ana);
	}

	return 0;
}

int jadard_gpio_power_config(struct jadard_platform_data *pdata)
{
	int error;
	struct i2c_client *client = pjadard_ts_data->client;

	error = jadard_regulator_configure(pdata);
	if (error) {
		JD_E("Failed to intialize hardware\n");
		goto err_regulator_not_on;
	}

#ifdef JD_RST_PIN_FUNC
	if (gpio_is_valid(pdata->gpio_reset)) {
		error = gpio_request(pdata->gpio_reset, "jadard_reset_gpio");

		if (error) {
			JD_E("unable to request rst-gpio [%d]\n", pdata->gpio_reset);
			goto err_regulator_on;
		}

		error = gpio_direction_output(pdata->gpio_reset, 1);
		if (error) {
			JD_E("unable to set direction for rst-gpio [%d]\n", pdata->gpio_reset);
			goto err_gpio_reset_req;
		}
	} else {
		JD_E("rst-gpio [%d] is not valid\n", pdata->gpio_reset);
		goto err_regulator_on;
	}
#endif

	error = jadard_power_on(pdata, true);
	if (error) {
		JD_E("Failed to power on hardware\n");
		goto err_gpio_reset_req;
	}

	if (gpio_is_valid(pdata->gpio_irq)) {
		error = gpio_request(pdata->gpio_irq, "jadard_gpio_irq");

		if (error) {
			JD_E("unable to request irq-gpio [%d]\n", pdata->gpio_irq);
			goto err_power_on;
		}

		error = gpio_direction_input(pdata->gpio_irq);
		if (error) {
			JD_E("unable to set direction for irq-gpio [%d]\n", pdata->gpio_irq);
			goto err_gpio_irq_req;
		}

		client->irq = gpio_to_irq(pdata->gpio_irq);
		pjadard_ts_data->jd_irq = (int)client->irq;
	} else {
		JD_E("irq-gpio [%d] is not valid\n", pdata->gpio_irq);
		goto err_power_on;
	}

	msleep(20);
#ifdef JD_RST_PIN_FUNC
	if (gpio_is_valid(pdata->gpio_reset)) {
		error = gpio_direction_output(pdata->gpio_reset, 1);

		if (error) {
			JD_E("unable to set direction for rst-gpio [%d]\n", pdata->gpio_reset);
			goto err_gpio_irq_req;
		}
		gpio_free(pdata->gpio_reset);
	} else {
		JD_E("rst-gpio [%d] is not valid\n", pdata->gpio_reset);
		goto err_gpio_irq_req;
	}
#endif

	return 0;

err_gpio_irq_req:
	if (gpio_is_valid(pdata->gpio_irq))
		gpio_free(pdata->gpio_irq);

err_power_on:
	jadard_power_on(pdata, false);
err_gpio_reset_req:
#ifdef JD_RST_PIN_FUNC
	if (gpio_is_valid(pdata->gpio_reset))
		gpio_free(pdata->gpio_reset);

err_regulator_on:
#endif
err_regulator_not_on:

	return error;
}

void jadard_gpio_power_deconfig(struct jadard_platform_data *pdata)
{
	/* Only QCOM DB platform using */
}

#else
int jadard_gpio_power_config(struct jadard_platform_data *pdata)
{
	int error = 0;
	struct i2c_client *client = pjadard_ts_data->client;

#ifdef JD_RST_PIN_FUNC
	if (gpio_is_valid(pdata->gpio_reset)) {
		error = gpio_request(pdata->gpio_reset, "jadard_reset_gpio");

		if (error) {
			JD_E("unable to request rst-gpio [%d]\n", pdata->gpio_reset);
			return error;
		}

		error = gpio_direction_output(pdata->gpio_reset, 1);
		if (error) {
			JD_E("unable to set direction for rst-gpio [%d]\n", pdata->gpio_reset);
			gpio_free(pdata->gpio_reset);
			return error;
		}
	} else {
		JD_E("rst-gpio [%d] is not valid\n", pdata->gpio_reset);
		return error;
	}
#endif

	if (gpio_is_valid(pdata->gpio_irq)) {
		error = gpio_request(pdata->gpio_irq, "jadard_gpio_irq");

		if (error) {
			JD_E("unable to request irq-gpio [%d]\n", pdata->gpio_irq);
#ifdef JD_RST_PIN_FUNC
			if (gpio_is_valid(pdata->gpio_reset))
				gpio_free(pdata->gpio_reset);
#endif
			return error;
		}

		error = gpio_direction_input(pdata->gpio_irq);
		if (error) {
			JD_E("unable to set direction for irq-gpio [%d]\n", pdata->gpio_irq);
			gpio_free(pdata->gpio_irq);
#ifdef JD_RST_PIN_FUNC
			if (gpio_is_valid(pdata->gpio_reset))
				gpio_free(pdata->gpio_reset);
#endif
			return error;
		}

		client->irq = gpio_to_irq(pdata->gpio_irq);
		pjadard_ts_data->jd_irq = client->irq;
	} else {
		JD_E("irq-gpio [%d] is not valid\n", pdata->gpio_irq);
#ifdef JD_RST_PIN_FUNC
		if (gpio_is_valid(pdata->gpio_reset))
			gpio_free(pdata->gpio_reset);
#endif
		return error;
	}

	msleep(20);
#ifdef JD_RST_PIN_FUNC
	if (gpio_is_valid(pdata->gpio_reset)) {
		error = gpio_direction_output(pdata->gpio_reset, 1);

		if (error) {
			JD_E("unable to set direction for rst-gpio [%d]\n", pdata->gpio_reset);
			gpio_free(pdata->gpio_reset);
			if (gpio_is_valid(pdata->gpio_irq))
				gpio_free(pdata->gpio_irq);

			return error;
		}
		gpio_free(pdata->gpio_reset);
	} else {
		JD_E("rst-gpio [%d] is not valid\n", pdata->gpio_reset);
		if (gpio_is_valid(pdata->gpio_irq))
			gpio_free(pdata->gpio_irq);

		return error;
	}
#endif

	return error;
}

void jadard_gpio_power_deconfig(struct jadard_platform_data *pdata)
{
	/* Only MTK plateform using */
}

#endif

irqreturn_t jadard_ts_isr_func(int irq, void *ptr)
{
#ifndef CONFIG_JD_HID
	struct jadard_ts_data *ts = (struct jadard_ts_data *)ptr;

	if (atomic_read(&ts->suspend_mode)) {
		uint8_t buf[JD_TOUCH_DATA_SIZE] = {0};
		uint8_t rlen = pjadard_report_data &&
			       pjadard_report_data->touch_data_size &&
			       pjadard_report_data->touch_data_size <= sizeof(buf) ?
			       pjadard_report_data->touch_data_size : sizeof(buf);

		if (!gesture_wakeup || time_before(jiffies, ts->wakeup_ready_jiffies))
			return IRQ_HANDLED;

#ifdef JD_SMART_WAKEUP
		if (ts->ts_SMWP_wake_lock)
			__pm_wakeup_event(ts->ts_SMWP_wake_lock, JD_TS_WAKE_LOCK_TIMEOUT);
#endif
		if (g_module_fp.fp_get_touch_data)
			g_module_fp.fp_get_touch_data(buf, rlen);
		jadard_report_wakeup_key(ts);
		return IRQ_HANDLED;
	}

	if (pjadard_ts_data->fw_ready)
		jadard_ts_work(ts);
#else
	if (ihid->ready)
		jadard_i2c_hid_work((struct jadard_i2c_hid *)ptr);
#endif
	return IRQ_HANDLED;
}

static int jadard_int_register_trigger(void)
{
	int ret = JD_NO_ERR;
	struct i2c_client *client = pjadard_ts_data->client;

#ifndef CONFIG_JD_HID
	struct jadard_ts_data *ts = pjadard_ts_data;

	if (pjadard_ic_data->JD_INT_EDGE) {
		JD_I("%s edge triiger\n", __func__);
		ret = request_threaded_irq(client->irq, NULL, jadard_ts_isr_func,
									IRQF_TRIGGER_FALLING | IRQF_ONESHOT, client->name, ts);
	} else {
		JD_I("%s level trigger\n", __func__);
		ret = request_threaded_irq(client->irq, NULL, jadard_ts_isr_func,
									IRQF_TRIGGER_LOW | IRQF_ONESHOT, client->name, ts);
	}
#else
	if (pjadard_ic_data->JD_INT_EDGE) {
		JD_I("%s edge triiger\n", __func__);
		ret = request_threaded_irq(client->irq, NULL, jadard_ts_isr_func,
									IRQF_TRIGGER_FALLING | IRQF_ONESHOT, client->name, ihid);
	} else {
		JD_I("%s level trigger\n", __func__);
		ret = request_threaded_irq(client->irq, NULL, jadard_ts_isr_func,
									IRQF_TRIGGER_LOW | IRQF_ONESHOT, client->name, ihid);
	}
#endif
	return ret;
}

void jadard_int_en_set(bool enable)
{
	struct jadard_ts_data *ts = pjadard_ts_data;

	if (enable) {
		if (jadard_int_register_trigger() == 0)
			ts->irq_enabled = 1;
	} else {
		jadard_int_enable(false);
		free_irq(ts->client->irq, ts);
	}
}

int jadard_ts_register_interrupt(void)
{
	struct jadard_ts_data *ts = pjadard_ts_data;
	struct i2c_client *client = pjadard_ts_data->client;
	int ret = 0;

	ts->irq_enabled = 0;

	if (client->irq) {
		ret = jadard_int_register_trigger();

		if (ret == 0) {
			ts->irq_enabled = 1;
			JD_I("%s: irq enabled at IRQ: %d\n", __func__, client->irq);
		} else {
			JD_E("%s: request_irq failed\n", __func__);
		}
	} else {
		JD_I("%s: client->irq is empty.\n", __func__);
	}

	return ret;
}

void jadard_ts_free_interrupt(void)
{
	struct jadard_ts_data *ts = pjadard_ts_data;

	free_irq(ts->client->irq, ts);
}

#if defined(JD_DEV_PM) || defined(JD_CONFIG_FB) || defined(JD_CONFIG_DRM) ||\
	defined(JD_CONFIG_DRM_V2) || defined(JD_CONFIG_DRM_MSM)
static int jadard_common_suspend(struct device *dev)
{
	struct jadard_ts_data *ts = dev_get_drvdata(dev);

	JD_I("%s: enter\n", __func__);
	jadard_chip_common_suspend(ts);

	return 0;
}

static int jadard_common_resume(struct device *dev)
{
#ifndef JD_RESUME_NOT_WAIT_FW
	struct jadard_ts_data *ts = dev_get_drvdata(dev);

	JD_I("%s: enter\n", __func__);
	jadard_chip_common_resume(ts);
#endif
	return 0;
}
#endif

#if defined(JD_CONFIG_DRM) || defined(JD_CONFIG_DRM_V2)
int jadard_drm_check_dt(struct jadard_ts_data *ts)
{
	struct device_node *dt = ts->dev->of_node;
	struct device_node *node = NULL;
	struct drm_panel *panel = NULL;
	int i = 0;
	int count = 0;

	count = of_count_phandle_with_args(dt, "panel", NULL);
	if (count <= 0) {
		JD_I("%s: find drm_panel count(%d) fail\n", __func__, count);
		return 0;
	}
	JD_I("%s: find drm_panel count(%d)\n", __func__, count);
	for (i = 0; i < count; i++) {
		node = of_parse_phandle(dt, "panel", i);
		JD_I("DRM:node = %p\n", node);
		panel = of_drm_find_panel(node);
		JD_I("DRM:panel = %p\n", panel);

		of_node_put(node);
		if (!IS_ERR(panel)) {
			JD_I("%s: find drm_panel successfully\n", __func__);
			ts->active_panel = panel;
			return 0;
		}
	}

	JD_E("%s: no find drm_panel\n", __func__);

	return 0;
}
#endif

#if defined(JD_CONFIG_FB)
#ifdef JD_CONFIG_DRM_V2
int jadard_drm_notifier_callback(enum panel_event_notifier_tag tag,
								struct panel_event_notification *notification,	void *data)
{
	JD_I("DRM: %s\n", __func__);

	if (!notification) {
		JD_I("Invalid notification");
		return 0;
	}

	switch (notification->notif_type) {
#if 1
	case DRM_PANEL_EVENT_UNBLANK:
		if (notification->notif_data.early_trigger) {
			JD_I("resume notification early commit");
		} else {
#if defined(JD_RESUME_NOT_WAIT_FW)
			JD_I("resume: TP_RESUME_THREAD undelay\n");
			queue_delayed_work(pjadard_ts_data->jadard_resume_wq,
				&pjadard_ts_data->jadard_resume_work, 0);
#else
			JD_I("resume: TP_RESUME\n");
			jadard_common_resume(pjadard_ts_data->dev);
#endif
		}
		break;
#else
	case DRM_PANEL_EVENT_UNBLANK:
		if (notification->notif_data.early_trigger) {
#if defined(JD_RESUME_NOT_WAIT_FW)
			JD_I("resume: TP_RESUME_THREAD\n");
			queue_delayed_work(pjadard_ts_data->jadard_resume_wq,
				&pjadard_ts_data->jadard_resume_work,
				msecs_to_jiffies(JD_RESUME_DELAY_TIME));
#else
			JD_I("resume notification early commit");
#endif
		} else {
#if defined(JD_RESUME_NOT_WAIT_FW)
			JD_I("resume: late event Skipped\n");
#else
			JD_I("resume: TP_RESUME\n");
			jadard_common_resume(pjadard_ts_data->dev);
#endif
		}
		break;
#endif
	case DRM_PANEL_EVENT_BLANK:
		if (notification->notif_data.early_trigger)
			jadard_common_suspend(pjadard_ts_data->dev);
		else
			JD_I("suspend notification late commit");
		break;
	default:
		JD_I("notification serviced :%d", notification->notif_type);
		break;
	}

	return 0;
}
#else

#ifdef JD_CONFIG_DRM
int jadard_fb_notifier_callback(struct notifier_block *self,
							unsigned long event, void *data)
{
	struct drm_panel_notifier *evdata = data;
	int *blank;
	struct jadard_ts_data *ts =
		container_of(self, struct jadard_ts_data, fb_notif);
	JD_I("DRM: %s\n", __func__);

	if (evdata && evdata->data &&
		((event == DRM_PANEL_EARLY_EVENT_BLANK) || (event == DRM_PANEL_EVENT_BLANK)) &&
		ts != NULL && ts->dev != NULL) {
		blank = evdata->data;
		JD_I("DRM event:%lu, blank:%d\n", event, *blank);

		switch (*blank) {
#if 1
		case DRM_PANEL_BLANK_UNBLANK:
			if (DRM_PANEL_EARLY_EVENT_BLANK == event) {
				JD_I("resume: event = %lu, Skipped\n", event);
			} else if (DRM_PANEL_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, TP_RESUME_THREAD undelay\n", event);
				queue_delayed_work(ts->jadard_resume_wq, &ts->jadard_resume_work, 0);
#else
				JD_I("resume: event = %lu, TP_RESUME\n", event);
				jadard_common_resume(ts->dev);
#endif
			}
			break;
#else
		case DRM_PANEL_BLANK_UNBLANK:
			if (DRM_PANEL_EARLY_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, TP_RESUME_THREAD\n", event);
				queue_delayed_work(ts->jadard_resume_wq, &ts->jadard_resume_work,
					msecs_to_jiffies(JD_RESUME_DELAY_TIME));
#else
				JD_I("resume: event = %lu, Skipped\n", event);
#endif
			} else if (DRM_PANEL_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, Skipped\n", event);
#else
				JD_I("resume: event = %lu, TP_RESUME\n", event);
				jadard_common_resume(ts->dev);
#endif
			}
			break;
#endif
		case DRM_PANEL_BLANK_POWERDOWN:
			if (DRM_PANEL_EARLY_EVENT_BLANK == event) {
				JD_I("suspend: event = %lu, TP_SUSPEND\n", event);
				jadard_common_suspend(ts->dev);
			} else if (DRM_PANEL_EVENT_BLANK == event) {
				JD_I("suspend: event = %lu, Skipped\n", event);
			}
			break;
		}
	}

	return 0;
}
#else
#ifdef JD_CONFIG_DRM_MSM
int jadard_fb_notifier_callback(struct notifier_block *self,
							unsigned long event, void *data)
{
	struct fb_event *evdata = data;
	int *blank;
	struct jadard_ts_data *ts =
		container_of(self, struct jadard_ts_data, fb_notif);
	JD_I("MSM_DRM: %s\n", __func__);

	if (evdata && evdata->data &&
		((event == MSM_DRM_EARLY_EVENT_BLANK) || (event == MSM_DRM_EVENT_BLANK)) &&
		ts != NULL && ts->dev != NULL) {
		blank = evdata->data;
		JD_I("MSM_DRM event:%lu, blank:%d\n", event, *blank);

		switch (*blank) {
#if 1
		case MSM_DRM_BLANK_UNBLANK:
			if (MSM_DRM_EARLY_EVENT_BLANK == event) {
				JD_I("resume: event = %lu, Skipped\n", event);
			} else if (MSM_DRM_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, TP_RESUME_THREAD undelay\n", event);
				queue_delayed_work(ts->jadard_resume_wq, &ts->jadard_resume_work, 0);
#else
				JD_I("resume: event = %lu, TP_RESUME\n", event);
				jadard_common_resume(ts->dev);
#endif
			}
			break;
#else
		case MSM_DRM_BLANK_UNBLANK:
			if (MSM_DRM_EARLY_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, TP_RESUME_THREAD\n", event);
				queue_delayed_work(ts->jadard_resume_wq, &ts->jadard_resume_work,
					msecs_to_jiffies(JD_RESUME_DELAY_TIME));
#else
				JD_I("resume: event = %lu, Skipped\n", event);
#endif
			} else if (MSM_DRM_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, Skipped\n", event);
#else
				JD_I("resume: event = %lu, TP_RESUME\n", event);
				jadard_common_resume(ts->dev);
#endif
			}
			break;
#endif
		case MSM_DRM_BLANK_POWERDOWN:
			if (MSM_DRM_EARLY_EVENT_BLANK == event) {
				JD_I("suspend: event = %lu, TP_SUSPEND\n", event);
				jadard_common_suspend(ts->dev);
			} else if (MSM_DRM_EVENT_BLANK == event) {
				JD_I("suspend: event = %lu, Skipped\n", event);
			}
			break;
		}
	}

	return 0;
}
#else
int jadard_fb_notifier_callback(struct notifier_block *self,
							unsigned long event, void *data)
{
	struct fb_event *evdata = data;
	int *blank;
	struct jadard_ts_data *ts =
		container_of(self, struct jadard_ts_data, fb_notif);
	JD_I("FB: %s\n", __func__);

	if (evdata && evdata->data &&
		((event == FB_EARLY_EVENT_BLANK) || (event == FB_EVENT_BLANK)) &&
		ts != NULL && ts->dev != NULL) {
		blank = evdata->data;
		JD_I("FB event:%lu, blank:%d\n", event, *blank);

		switch (*blank) {
#if 1
		case FB_BLANK_UNBLANK:
			if (FB_EARLY_EVENT_BLANK == event) {
				JD_I("resume: event = %lu, Skipped\n", event);
			} else if (FB_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, TP_RESUME_THREAD undelay\n", event);
				queue_delayed_work(ts->jadard_resume_wq, &ts->jadard_resume_work, 0);
#else
				JD_I("resume: event = %lu, TP_RESUME\n", event);
				jadard_common_resume(ts->dev);
#endif
			}
			break;
#else
		case FB_BLANK_UNBLANK:
			if (FB_EARLY_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, TP_RESUME_THREAD\n", event);
				queue_delayed_work(ts->jadard_resume_wq, &ts->jadard_resume_work,
					msecs_to_jiffies(JD_RESUME_DELAY_TIME));
#else
				JD_I("resume: event = %lu, Skipped\n", event);
#endif
			} else if (FB_EVENT_BLANK == event) {
#if defined(JD_RESUME_NOT_WAIT_FW)
				JD_I("resume: event = %lu, Skipped\n", event);
#else
				JD_I("resume: event = %lu, TP_RESUME\n", event);
				jadard_common_resume(ts->dev);
#endif
			}
			break;
#endif
		case FB_BLANK_POWERDOWN:
		case FB_BLANK_HSYNC_SUSPEND:
		case FB_BLANK_VSYNC_SUSPEND:
		case FB_BLANK_NORMAL:
			if (FB_EARLY_EVENT_BLANK == event) {
				JD_I("suspend: event = %lu, TP_SUSPEND\n", event);
				jadard_common_suspend(ts->dev);
			} else if (FB_EVENT_BLANK == event) {
				JD_I("suspend: event = %lu, Skipped\n", event);
			}
			break;
		}
	}

	return 0;
}
#endif /* JD_CONFIG_DRM_MSM */
#endif /* JD_CONFIG_DRM */
#endif /* JD_CONFIG_DRM_V2 */
#endif /* defined(JD_CONFIG_FB) */

static int jadard_bd_read_mem(uint32_t addr, uint8_t *rdata, uint32_t rlen)
{
	uint8_t enter_cmd[5] = { 0xF2, 0xAA, 0xF0, 0x0F, 0x55 };
	uint8_t enter_data[1] = { 0x68 };
	uint8_t exit_cmd[5] = { 0xF2, 0xAA, 0x88, 0x00, 0x00 };
	uint8_t exit_data[1] = { 0x00 };
	uint8_t read_cmd[6];
	int ret;

	ret = jadard_bus_write(enter_cmd, sizeof(enter_cmd),
			       enter_data, sizeof(enter_data), 1);
	if (ret < 0)
		return ret;

	read_cmd[0] = 0xF3;
	read_cmd[1] = (addr >> 24) & 0xFF;
	read_cmd[2] = (addr >> 16) & 0xFF;
	read_cmd[3] = (addr >> 8) & 0xFF;
	read_cmd[4] = addr & 0xFF;
	read_cmd[5] = 0x03;

	ret = jadard_bus_read(read_cmd, sizeof(read_cmd), rdata, rlen, 1);

	jadard_bus_write(exit_cmd, sizeof(exit_cmd),
			 exit_data, sizeof(exit_data), 1);

	return ret;
}

static void jadard_lpwug_poll_work(struct work_struct *work)
{
	struct jadard_ts_data *ts = container_of(work, struct jadard_ts_data,
						 lpwug_poll_work.work);
	uint8_t state[12] = {0};
	unsigned int interval = sleep_poll_ms >= 20 ? sleep_poll_ms : 100;

	if (!gesture_wakeup || !sleep_poll_wakeup || !atomic_read(&ts->suspend_mode))
		return;

	if (jadard_bd_read_mem(JD9365TX_LPWUG_STATE_ADDR, state, sizeof(state)) == 0 &&
	    state[11] == 1) {
		if (!ts->lpwug_snap_valid) {
			memcpy(ts->lpwug_snap, state, sizeof(state));
			ts->lpwug_snap_valid = true;
		} else if (memcmp(state, ts->lpwug_snap, 8) != 0 || state[8] != 0) {
			memcpy(ts->lpwug_snap, state, sizeof(state));
#ifdef JD_SMART_WAKEUP
			if (ts->ts_SMWP_wake_lock)
				__pm_wakeup_event(ts->ts_SMWP_wake_lock,
						  JD_TS_WAKE_LOCK_TIMEOUT);
#endif
			jadard_report_wakeup_key(ts);
			interval = 1000;
		}
	}

	if (atomic_read(&ts->suspend_mode))
		schedule_delayed_work(&ts->lpwug_poll_work, msecs_to_jiffies(interval));
}

static void jadard_panel_resume_work(struct work_struct *work)
{
	struct jadard_ts_data *ts = container_of(work, struct jadard_ts_data,
						 resume_work);

	cancel_delayed_work_sync(&ts->lpwug_poll_work);
	ts->lpwug_snap_valid = false;

	/*
	 * panel_prepared runs before sunxi-drm turns on DSI HSTX video and
	 * right after LCM_RST pulses; wait for video + Flash FW boot.
	 */
	msleep(200);
	if (!ts->suspended)
		return;

	jadard_chip_common_resume(ts);
	if (g_module_fp.fp_read_fw_ver)
		g_module_fp.fp_read_fw_ver();
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
static int jadard_panel_prepared(struct drm_panel_follower *follower)
{
	struct jadard_ts_data *ts = container_of(follower, struct jadard_ts_data,
						 panel_follower);

	JD_I("%s: panel waking up\n", __func__);
	cancel_delayed_work(&ts->lpwug_poll_work);
	schedule_work(&ts->resume_work);
	return 0;
}

static int jadard_panel_unpreparing(struct drm_panel_follower *follower)
{
	struct jadard_ts_data *ts = container_of(follower, struct jadard_ts_data,
						 panel_follower);

	JD_I("%s: panel entering sleep (gesture_wakeup=%d)\n",
	     __func__, gesture_wakeup);

	cancel_work_sync(&ts->resume_work);
	cancel_delayed_work_sync(&ts->lpwug_poll_work);
	ts->lpwug_snap_valid = false;
	ts->wakeup_ready_jiffies = jiffies + msecs_to_jiffies(2000);
	jadard_report_all_leave_event(ts);

#ifdef JD_SMART_WAKEUP
	ts->SMWP_enable = gesture_wakeup;
#endif
	jadard_chip_common_suspend(ts);

	if (gesture_wakeup) {
		/* Allow TP firmware to latch gesture_en before 0x28/0x10 */
		msleep(30);
		/* Enter panel sleep in LP-11 while keeping touch wakeup active */
		jadard_sunxi_panel_sleep(ts, 150);
		ts->wakeup_ready_jiffies = jiffies + msecs_to_jiffies(200);
		jadard_int_enable(true);
		if (sleep_poll_wakeup)
			schedule_delayed_work(&ts->lpwug_poll_work, msecs_to_jiffies(250));
	} else {
		jadard_sunxi_panel_sleep(ts, 120);
	}

	return 0;
}

static const struct drm_panel_follower_funcs jadard_panel_follower_funcs = {
	.panel_prepared = jadard_panel_prepared,
	.panel_unpreparing = jadard_panel_unpreparing,
};
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
static int jadard_chip_common_probe(struct i2c_client *client)
#else
static int jadard_chip_common_probe(struct i2c_client *client, const struct i2c_device_id *id)
#endif
{
	struct jadard_ts_data *ts = NULL;
	u32 dsi_reg = 0;
	int ret;

	JD_I("%s:Enter\n", __func__);

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C)) {
		JD_E("%s: i2c check functionality error\n", __func__);
		return -ENODEV;
	}

	ts = kzalloc(sizeof(struct jadard_ts_data), GFP_KERNEL);
	if (ts == NULL) {
		JD_E("%s: allocate jadard_ts_data failed\n", __func__);
		return -ENOMEM;
	}

	ts->client = client;
	ts->dev = &client->dev;
	ts->spi = NULL;
	i2c_set_clientdata(client, ts);

	mutex_init(&ts->rw_lock);
	pjadard_ts_data = ts;
	spin_lock_init(&ts->irq_active);
	INIT_WORK(&ts->resume_work, jadard_panel_resume_work);
	INIT_DELAYED_WORK(&ts->lpwug_poll_work, jadard_lpwug_poll_work);

	if (of_property_read_u32(client->dev.of_node, "allwinner,dsi-reg", &dsi_reg) == 0 && dsi_reg) {
		ts->dsi_base = devm_ioremap(&client->dev, dsi_reg, 0x400);
		if (!ts->dsi_base)
			JD_W("%s: failed to map DSI regs at 0x%x\n", __func__, dsi_reg);
	}

	ret = jadard_chip_common_init();
	if (ret)
		return ret;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
	if (drm_is_panel_follower(&client->dev)) {
		ts->panel_follower.funcs = &jadard_panel_follower_funcs;
		ret = drm_panel_add_follower(&client->dev, &ts->panel_follower);
		if (ret) {
			JD_W("%s: drm_panel_add_follower failed (%d), continuing without panel sync\n",
			     __func__, ret);
		} else {
			ts->is_panel_follower = true;
			JD_I("%s: registered as DRM panel follower (gesture_wakeup=%d)\n",
			     __func__, gesture_wakeup);
		}
	}
#endif

	return 0;
}
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
static void jadard_chip_common_remove(struct i2c_client *client)
{
	struct jadard_ts_data *ts = i2c_get_clientdata(client);

	if (ts) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
		if (ts->is_panel_follower)
			drm_panel_remove_follower(&ts->panel_follower);
#endif
		cancel_work_sync(&ts->resume_work);
		cancel_delayed_work_sync(&ts->lpwug_poll_work);
	}
	jadard_chip_common_deinit();
}
#else
static int jadard_chip_common_remove(struct i2c_client *client)
{
	struct jadard_ts_data *ts = i2c_get_clientdata(client);

	if (ts) {
		cancel_work_sync(&ts->resume_work);
		cancel_delayed_work_sync(&ts->lpwug_poll_work);
	}
	jadard_chip_common_deinit();

	return 0;
}
#endif

static const struct i2c_device_id jadard_common_ts_id[] = {
	{ JADARD_common_NAME, 0 },
	{ "jdcommon", 0 },
	{}
};
MODULE_DEVICE_TABLE(i2c, jadard_common_ts_id);

#if defined(JD_DEV_PM)
static const struct dev_pm_ops jadard_common_pm_ops = {
#if (!defined(JD_CONFIG_FB)) && (!defined(JD_CONFIG_DRM)) &&\
	(!defined(JD_CONFIG_DRM_V2)) && (!defined(JD_CONFIG_DRM_MSM))
	.suspend = jadard_common_suspend,
	.resume	 = jadard_common_resume,
#endif
};
#endif

#ifdef CONFIG_OF
static const struct of_device_id jadard_match_table[] = {
	{ .compatible = "jadard,jdcommon" },
	{},
};
MODULE_DEVICE_TABLE(of, jadard_match_table);
#else
#define jadard_match_table NULL
#endif

static struct i2c_driver jadard_common_driver = {
	.id_table	= jadard_common_ts_id,
	.probe		= jadard_chip_common_probe,
	.remove		= jadard_chip_common_remove,
	.driver		= {
		.name = JADARD_common_NAME,
		.owner = THIS_MODULE,
		.of_match_table = jadard_match_table,
#ifdef JD_DEV_PM
		.pm	= &jadard_common_pm_ops,
#endif
	},
};

#if defined(__JADARD_KMODULE__)
int jadard_common_init(void)
{
	JD_I("I2C Jadard kmodule common touch panel driver init\n");

	i2c_add_driver(&jadard_common_driver);

	return 0;
}

void jadard_common_exit(void)
{
	i2c_del_driver(&jadard_common_driver);
}

#else
static int __init jadard_common_init(void)
{
	JD_I("I2C Jadard common touch panel driver init\n");

#ifndef CONFIG_JD_DB
	i2c_add_driver(&jadard_common_driver);
#endif

	return 0;
}

#if defined(CONFIG_JD_DB)
void jadard_workarround_init(void)
{
	JD_I("I2C jadard_workarround_init by Driver\n");

	i2c_add_driver(&jadard_common_driver);
}
#endif

static void __exit jadard_common_exit(void)
{
	i2c_del_driver(&jadard_common_driver);
}

module_init(jadard_common_init);
module_exit(jadard_common_exit);

MODULE_DESCRIPTION("Jadard_common driver");
MODULE_LICENSE("GPL");

#endif
