#include <linux/module.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/delay.h>
#include <linux/version.h>
#include <linux/workqueue.h>

#define MAX_TOUCHES		10

#define ILI2131_UPGRADE_I2C_ADDR	0x62

/* Touchscreen commands */
#define GET_PANEL_INFO		0x20
#define GET_FIRMWARE_INFO	0x40

#define ILI2131_TOUCH_PACKET_ID	0x48

struct firmware_version {
	u8 internal[4];
	u8 customer[4];
} __packed;

struct panel_info {
	u8 x_low;
	u8 x_high;
	u8 y_low;
	u8 y_high;
} __packed;

struct touchinfo {
	u8 status;
	u8 x_low;
	u8 x_high;
	u8 y_low;
	u8 y_high;
} __packed;

struct touch_report {
	u8 report_id;
	struct touchinfo touches[MAX_TOUCHES];
} __packed;

struct ili2131 {
	struct i2c_client *client;
	struct input_dev *input;
	struct work_struct work;

	struct gpio_desc *reset_gpio;

	struct firmware_version firmware;
	int xmax, ymax;
};

static int ili2131_read_reg(struct i2c_client *client, u8 reg, void *buf,
			    size_t len)
{
	struct i2c_msg msg[2] = {
		{
			.addr	= client->addr,
			.flags	= 0,
			.len	= 1,
			.buf	= &reg,
		},
		{
			.addr	= client->addr,
			.flags	= I2C_M_RD,
			.len	= len,
			.buf	= buf,
		}
	};
	int ret;

	ret = i2c_transfer(client->adapter, msg, 2);
	if (ret != 2) {
		dev_err(&client->dev, "i2c transfer failed: %d\n", ret);
		return -EIO;
	}

	return 0;
}

static void ili2131_reset(struct ili2131 *priv)
{
	gpiod_set_value_cansleep(priv->reset_gpio, 1);
	msleep(10);
	gpiod_set_value_cansleep(priv->reset_gpio, 0);
	msleep(400);
}

static void ili2131_report_events(struct ili2131 *priv,
				  const struct touch_report *report)
{
	struct input_dev *input = priv->input;
	int i;
	bool touch;
	unsigned int x, y, touches = 0;

	for (i = 0; i < MAX_TOUCHES; i++) {
		const struct touchinfo *t = &report->touches[i];
		unsigned int slot = t->status & 0x3f;

		x = t->x_low | (t->x_high << 8);
		y = t->y_low | (t->y_high << 8);

		dev_dbg(&priv->input->dev, "touch %d status 0x%02x x=%u y=%u\n", i, t->status, x, y);

		touch = t->status & BIT(6);
		if (touch) {
			input_mt_slot(input, slot);

			input_mt_report_slot_state(input, MT_TOOL_FINGER, touch);
			touches |= BIT(slot);

			input_report_abs(input, ABS_MT_POSITION_X, x);
			input_report_abs(input, ABS_MT_POSITION_Y, y);
		}
	}

	for (i = 0; i < MAX_TOUCHES; i++) {
		if (touches & BIT(i))
			continue;

		input_mt_slot(input, i);
		input_mt_report_slot_state(input, MT_TOOL_FINGER, false);
	}

	input_mt_report_pointer_emulation(input, false);
	input_sync(input);
}

static void ili2131_work(struct work_struct *work)
{
	struct ili2131 *priv = container_of(work, struct ili2131, work);
	struct i2c_client *client = priv->client;
	struct touch_report report;
	int err;

	err = i2c_master_recv(client, (char *) &report, sizeof(report));
	if (err < 0) {
		dev_err(&client->dev, "error read touch data: %d\n", err);
		return;
	}

	if (report.report_id != ILI2131_TOUCH_PACKET_ID) {
		dev_warn(&client->dev,
			 "bad packet ID (expected 0x%02x): 0x%02x\n",
			 ILI2131_TOUCH_PACKET_ID, report.report_id);
		return;
	}

	ili2131_report_events(priv, &report);
}

static irqreturn_t ili2131_irq(int irq, void *irq_data)
{
	struct ili2131 *priv = irq_data;

	schedule_work(&priv->work);
	return IRQ_HANDLED;
}

static int ili2131_reset_and_read_panel_data(struct ili2131 *priv)
{
	struct i2c_client *client = priv->client;
	struct device *dev = &client->dev;
	struct panel_info panel;
	int error;

	ili2131_reset(priv);

	/* Get firmware version */
	error = ili2131_read_reg(client, GET_FIRMWARE_INFO,
				 &priv->firmware, sizeof(priv->firmware));
	if (error) {
		dev_err(dev, "Failed to get firmware version, err: %d\n",
			error);
		return error;
	}

	dev_info(dev, "ILI2131 firmware version %u.%u.%u.%u; customer %u.%u.%u.%u\n",
		 priv->firmware.internal[0], priv->firmware.internal[1],
		 priv->firmware.internal[2], priv->firmware.internal[3],
		 priv->firmware.customer[0], priv->firmware.customer[1],
		 priv->firmware.customer[2], priv->firmware.customer[3]);

	error = ili2131_read_reg(client, GET_PANEL_INFO, &panel, sizeof(panel));
	if (error) {
		dev_err(dev, "Failed to get panel information, err: %d\n",
			error);
		return error;
	}

	priv->xmax = panel.x_low | (panel.x_high << 8);
	priv->ymax = panel.y_low | (panel.y_high << 8);

	dev_info(dev, "ILI2131 xmax=%d ymax=%d\n", priv->xmax, priv->ymax);

	return 0;
}

static int ili2131_register_input_device(struct ili2131 *priv)
{
	struct input_dev *input;
	int err;

	input = input_allocate_device();
	if (!input)
		return -ENOMEM;

	/* Setup input device */
	input->name = "ILI2131 Touchscreen";
	input->id.bustype = BUS_I2C;
	input->dev.parent = &priv->client->dev;

	__set_bit(EV_SYN, input->evbit);
	__set_bit(EV_KEY, input->evbit);
	__set_bit(EV_ABS, input->evbit);
	__set_bit(BTN_TOUCH, input->keybit);

	/* Single touch */
	input_set_abs_params(input, ABS_X, 0, priv->xmax, 0, 0);
	input_set_abs_params(input, ABS_Y, 0, priv->ymax, 0, 0);

	/* Multi touch */
	input_mt_init_slots(input, MAX_TOUCHES, 0);
	input_set_abs_params(input, ABS_MT_POSITION_X, 0, priv->xmax, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, priv->ymax, 0, 0);

	priv->input = input;
	input_set_drvdata(input, priv);

	err = input_register_device(input);
	if (err)
		input_free_device(input);

	return err;
}

static ssize_t customer_fw_version_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct ili2131 *priv = i2c_get_clientdata(client);

	return sysfs_emit(buf, "%u.%u.%u.%u\n",
			  priv->firmware.customer[0],
			  priv->firmware.customer[1],
			  priv->firmware.customer[2],
			  priv->firmware.customer[3]);
}

static ssize_t fw_version_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct ili2131 *priv = i2c_get_clientdata(client);

	return sysfs_emit(buf, "%u.%u.%u.%u\n",
			  priv->firmware.internal[0],
			  priv->firmware.internal[1],
			  priv->firmware.internal[2],
			  priv->firmware.internal[3]);
}

static DEVICE_ATTR_RO(customer_fw_version);
static DEVICE_ATTR_RO(fw_version);

static struct attribute *ili2131_attrs[] = {
	&dev_attr_customer_fw_version.attr,
	&dev_attr_fw_version.attr,
	NULL
};

static const struct attribute_group ili2131_attr_group = {
	.attrs = ili2131_attrs,
};

static int ili2131_i2c_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct device_node *np = dev->of_node;
	struct ili2131 *priv;
	int error;

	dev_dbg(dev, "Probing for ILI2131 I2C Touschreen driver");

	if (!np) {
		dev_err(dev, "No of_node!\n");
		return -EINVAL;
	}

	if (client->irq <= 0) {
		dev_err(dev, "No IRQ!\n");
		return -EINVAL;
	}

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->reset_gpio))
		return PTR_ERR(priv->reset_gpio);

	priv->client = client;
	INIT_WORK(&priv->work, ili2131_work);

	error = ili2131_reset_and_read_panel_data(priv);
	if (error)
		return error;

	i2c_set_clientdata(client, priv);

	error = ili2131_register_input_device(priv);
	if (error) {
		dev_err(dev, "Cannot register input device, err: %d\n", error);
		return error;
	}

	error = request_irq(client->irq, ili2131_irq, IRQF_TRIGGER_FALLING,
			    client->name, priv);
	if (error) {
		dev_err(dev, "Unable to request touchscreen IRQ, err: %d\n",
			error);
		goto err_unregister_input;
	}

	error = sysfs_create_group(&client->dev.kobj, &ili2131_attr_group);
	if (error) {
		dev_err(&client->dev, "create sysfs failed: %d\n", error);
		goto err_free_irq;
	}

	device_init_wakeup(&client->dev, 1);

	return 0;

err_free_irq:
	free_irq(client->irq, priv);
err_unregister_input:
	input_unregister_device(priv->input);
	return error;
}

static void ili2131_i2c_remove(struct i2c_client *client)
{
	struct ili2131 *priv = i2c_get_clientdata(client);

	sysfs_remove_group(&client->dev.kobj, &ili2131_attr_group);
	free_irq(priv->client->irq, priv);
	cancel_work_sync(&priv->work);
	input_unregister_device(priv->input);
}

static int __maybe_unused ili2131_i2c_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	if (device_may_wakeup(&client->dev))
		enable_irq_wake(client->irq);

	return 0;
}

static int __maybe_unused ili2131_i2c_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	if (device_may_wakeup(&client->dev))
		disable_irq_wake(client->irq);

	return 0;
}

static SIMPLE_DEV_PM_OPS(ili2131_i2c_pm,
			 ili2131_i2c_suspend, ili2131_i2c_resume);

static const struct i2c_device_id ili2131_id[] = {
	{ "ili2131", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ili2131_id);

static const struct of_device_id ili2131_of_id[] = {
	{ .compatible = "ilitek,ili2131", },
	{ }
};
MODULE_DEVICE_TABLE(of, ili2131_of_id);

static struct i2c_driver ili2131_ts_driver = {
	.driver = {
		.name = "ili2131",
		.pm = &ili2131_i2c_pm,
		.of_match_table = of_match_ptr(ili2131_of_id),
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe = ili2131_i2c_probe,
	.remove = ili2131_i2c_remove,
	.id_table = ili2131_id,
};

module_i2c_driver(ili2131_ts_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("ILI2131 I2C Touchscreen Driver");
MODULE_LICENSE("GPL");
