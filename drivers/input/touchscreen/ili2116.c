// SPDX-License-Identifier: GPL-2.0-only
/*
 * ILI2110/ILI2116 I2C touchscreen driver.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <asm/unaligned.h>

#define ILI2116_NAME			"ili2116"
#define ILI2116_MAX_TOUCHES		10
#define ILI2116_TOUCH_DATA_SIZE		5
#define ILI2116_PANEL_INFO_SIZE		10
#define ILI2116_DEBUG_DATA_SIZE		32

#define ILI2116_REG_TOUCH_COUNT		0x10
#define ILI2116_REG_TOUCH_DATA		0x11
#define ILI2116_REG_PANEL_INFO		0x20
#define ILI2116_REG_FW_VERSION		0x40
#define ILI2116_REG_PROTOCOL_VERSION	0x42
#define ILI2116_REG_MCU_VERSION		0x61
#define ILI2116_REG_MODE		0xc0

#define ILI2116_TOUCH_DOWN		BIT(7)
#define ILI2116_TOUCH_ID_MASK		GENMASK(6, 0)
#define ILI2116_AP_MODE			0x5a
#define ILI2116_DEBUG_PACKET_BIN	0xdb
#define ILI2116_DEBUG_PACKET_TEXT	0xdc

struct ili2116 {
	struct i2c_client *client;
	struct input_dev *input;
	struct gpio_desc *reset_gpio;
	struct touchscreen_properties prop;
	unsigned int max_x;
	unsigned int max_y;
};

static int ili2116_read_reg(struct i2c_client *client, u8 reg, void *buf,
			    size_t len)
{
	struct i2c_msg msg[] = {
		{
			.addr = client->addr,
			.flags = 0,
			.len = 1,
			.buf = &reg,
		},
		{
			.addr = client->addr,
			.flags = I2C_M_RD,
			.len = len,
			.buf = buf,
		},
	};
	int error;
	int ret;

	ret = i2c_transfer(client->adapter, msg, ARRAY_SIZE(msg));
	if (ret == ARRAY_SIZE(msg))
		return 0;

	error = ret < 0 ? ret : -EIO;
	dev_err(&client->dev, "i2c transfer failed: %d\n", error);

	return error;
}

static int ili2116_read_panel_info(struct ili2116 *ts)
{
	struct i2c_client *client = ts->client;
	u8 buf[ILI2116_DEBUG_DATA_SIZE];
	int error;

	error = ili2116_read_reg(client, ILI2116_REG_PROTOCOL_VERSION, buf, 2);
	if (error) {
		dev_err(&client->dev,
			"Failed to get protocol version: %d\n", error);
		return error;
	}

	dev_dbg(&client->dev, "protocol version %02x.%02x\n", buf[0], buf[1]);

	error = ili2116_read_reg(client, ILI2116_REG_FW_VERSION, buf, 4);
	if (error) {
		dev_err(&client->dev,
			"Failed to get firmware version, err: %d\n", error);
		return error;
	}

	dev_info(&client->dev, "ILI2116 firmware version %d.%d.%d.%d\n",
		 buf[0], buf[1], buf[2], buf[3]);

	error = ili2116_read_reg(client, ILI2116_REG_MODE, buf, 1);
	if (error) {
		dev_err(&client->dev, "Failed to get mode, err: %d\n", error);
		return error;
	}

	if (buf[0] != ILI2116_AP_MODE)
		dev_warn(&client->dev,
			 "Touchscreen mode looks wrong: got 0x%02x\n", buf[0]);

	error = ili2116_read_reg(client, ILI2116_REG_MCU_VERSION, buf, 5);
	if (error) {
		dev_err(&client->dev,
			"Failed to get MCU version, err: %d\n", error);
		return error;
	}

	dev_info(&client->dev,
		 "ILI2116 MCU kernel version %d.%d.%d.%d.%d\n",
		 buf[0], buf[1], buf[2], buf[3], buf[4]);

	error = ili2116_read_reg(client, ILI2116_REG_PANEL_INFO, buf,
				 ILI2116_PANEL_INFO_SIZE);
	if (error) {
		dev_err(&client->dev,
			"Failed to get panel information, err: %d\n", error);
		return error;
	}

	ts->max_x = get_unaligned_le16(buf);
	ts->max_y = get_unaligned_le16(buf + 2);
	if (!ts->max_x || !ts->max_y) {
		dev_err(&client->dev, "invalid panel size %ux%u\n",
			ts->max_x, ts->max_y);
		return -EINVAL;
	}

	dev_info(&client->dev, "ILI2116 panel: %ux%u\n",
		 ts->max_x, ts->max_y);
	dev_dbg(&client->dev, "ILI2116 panel bytes: %*ph\n",
		ILI2116_PANEL_INFO_SIZE, buf);

	return 0;
}

static void ili2116_reset(struct ili2116 *ts)
{
	if (!ts->reset_gpio)
		return;

	gpiod_set_value_cansleep(ts->reset_gpio, 0);
	usleep_range(50, 200);
	gpiod_set_value_cansleep(ts->reset_gpio, 1);
	msleep(100);
}

static int ili2116_report_touch(struct ili2116 *ts, const u8 *data)
{
	struct input_dev *input = ts->input;
	struct device *dev = &ts->client->dev;
	unsigned int id = data[0] & ILI2116_TOUCH_ID_MASK;
	unsigned int x;
	unsigned int y;
	bool touch;

	if (!id || id > ILI2116_MAX_TOUCHES) {
		dev_warn(dev, "invalid touch id: %u\n", id);
		return -EINVAL;
	}

	touch = data[0] & ILI2116_TOUCH_DOWN;
	x = get_unaligned_be16(data + 1);
	y = get_unaligned_be16(data + 3);

	input_mt_slot(input, id - 1);
	if (input_mt_report_slot_state(input, MT_TOOL_FINGER, touch))
		touchscreen_report_pos(input, &ts->prop, x, y, true);

	dev_dbg(dev, "ILI2116 touch: id=%u touch=%u x=%u y=%u\n",
		id, touch, x, y);

	return 0;
}

static irqreturn_t ili2116_irq(int irq, void *irq_data)
{
	struct ili2116 *ts = irq_data;
	struct i2c_client *client = ts->client;
	u8 buf[ILI2116_DEBUG_DATA_SIZE];
	unsigned int touches;
	int error;
	int i;

	error = ili2116_read_reg(client, ILI2116_REG_TOUCH_COUNT, buf, 1);
	if (error) {
		dev_err(&client->dev,
			"Unable to get touch number, err = %d\n", error);
		return IRQ_HANDLED;
	}

	touches = buf[0];
	if (touches == ILI2116_DEBUG_PACKET_BIN ||
	    touches == ILI2116_DEBUG_PACKET_TEXT) {
		error = ili2116_read_reg(client, ILI2116_REG_TOUCH_DATA, buf,
					 ILI2116_DEBUG_DATA_SIZE);
		if (error) {
			dev_err(&client->dev,
				"Unable to read touch debug, err=%d\n", error);
			return IRQ_HANDLED;
		}

		dev_dbg(&client->dev, "ILITEK_DEBUG (%s): %*ph\n",
			touches == ILI2116_DEBUG_PACKET_BIN ? "bin" : "text",
			ILI2116_DEBUG_DATA_SIZE, buf);
		return IRQ_HANDLED;
	}

	if (touches > ILI2116_MAX_TOUCHES) {
		dev_warn(&client->dev, "Invalid touch number: %u\n", touches);
		goto sync;
	}

	for (i = 0; i < touches; i++) {
		error = ili2116_read_reg(client, ILI2116_REG_TOUCH_DATA, buf,
					 ILI2116_TOUCH_DATA_SIZE);
		if (error) {
			dev_err(&client->dev,
				"Unable to get touch info, err = %d\n", error);
			break;
		}

		ili2116_report_touch(ts, buf);
	}

sync:
	input_mt_report_pointer_emulation(ts->input, false);
	input_sync(ts->input);

	return IRQ_HANDLED;
}

static int ili2116_input_init(struct ili2116 *ts)
{
	struct device *dev = &ts->client->dev;
	struct input_dev *input;
	int error;

	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;

	ts->input = input;
	input->name = "ILI2116 Touchscreen";
	input->id.bustype = BUS_I2C;

	input_set_capability(input, EV_KEY, BTN_TOUCH);
	input_set_abs_params(input, ABS_MT_POSITION_X, 0, ts->max_x, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, ts->max_y, 0, 0);

	touchscreen_parse_properties(input, true, &ts->prop);

	error = input_mt_init_slots(input, ILI2116_MAX_TOUCHES, INPUT_MT_DIRECT);
	if (error) {
		dev_err(dev, "Unable to set up slots, err: %d\n", error);
		return error;
	}

	return input_register_device(input);
}

static int ili2116_i2c_probe(struct i2c_client *client,
			     const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct ili2116 *ts;
	int error;

	dev_dbg(dev, "Probing for ILI2116 I2C touchscreen driver\n");

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C)) {
		dev_err(dev, "i2c check functionality failed\n");
		return -ENXIO;
	}

	if (client->irq <= 0) {
		dev_err(dev, "No IRQ!\n");
		return -EINVAL;
	}

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->client = client;
	i2c_set_clientdata(client, ts);

	ts->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ts->reset_gpio))
		return PTR_ERR(ts->reset_gpio);

	ili2116_reset(ts);

	error = ili2116_read_panel_info(ts);
	if (error)
		return error;

	error = ili2116_input_init(ts);
	if (error) {
		dev_err(dev, "Cannot register input device, err: %d\n", error);
		return error;
	}

	error = devm_request_threaded_irq(dev, client->irq, NULL, ili2116_irq,
					  IRQF_ONESHOT, client->name, ts);
	if (error) {
		dev_err(dev, "Unable to request touchscreen IRQ, err: %d\n",
			error);
		return error;
	}

	device_init_wakeup(dev, true);

	return 0;
}

static const struct i2c_device_id ili2116_i2c_id[] = {
	{ "ili2110", 0 },
	{ "ili2116", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ili2116_i2c_id);

static const struct of_device_id ili2116_dt_ids[] = {
	{ .compatible = "ilitek,ili2110" },
	{ .compatible = "ilitek,ili2116" },
	{ }
};
MODULE_DEVICE_TABLE(of, ili2116_dt_ids);

static struct i2c_driver ili2116_ts_driver = {
	.driver = {
		.name = ILI2116_NAME,
		/* Match vendor ordering during the touchscreen reset delay. */
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
		.of_match_table = ili2116_dt_ids,
	},
	.probe = ili2116_i2c_probe,
	.id_table = ili2116_i2c_id,
};
module_i2c_driver(ili2116_ts_driver);

MODULE_DESCRIPTION("ILI2110/ILI2116 I2C Touchscreen Driver");
MODULE_LICENSE("GPL");
