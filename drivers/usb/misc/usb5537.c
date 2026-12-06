/*
 * Driver for SMSC USB5537 HS/SS hub controller driver
 *
 * Copyright (c) 2016 InMusic Brands Ltd.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include <linux/clk.h>
#include <linux/i2c.h>
#include <linux/gpio/consumer.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/module.h>


enum usb5537_mode {
	USB5537_MODE_UNKNOWN,
	USB5537_MODE_HUB,
	USB5537_MODE_STANDBY,
};

struct usb5537 {
	enum usb5537_mode	mode;
	struct i2c_client	*dev;
	struct clk		*clk;
	struct gpio_desc	*gpio_reset;

	const u8		*config_file;
	int			config_length;
};

static int usb5537_read_reg(struct usb5537 *hub, uint16_t reg, uint8_t *val)
{
	struct i2c_client *client = hub->dev;
	const char setup_cmd[] = {
		0x00,
		0x00,
		0x04, /* writing 4 bytes */
		0x01, /* read cfg register */
		0x01, /* number of bytes to read */
		(reg >> 8) & 0xff,
		reg & 0xff,
	};
	const char access_cmd[] = {
		0x99,
		0x37,
		0x00,
	};
	const char setup_read_cmd[] = {
		0x00,
		0x04,

	};
	char buf[2];
	size_t len;

	len = sizeof(setup_cmd);
	if (i2c_master_send(client, setup_cmd, len) != len)
		return -EIO;

	len = sizeof(access_cmd);
	if (i2c_master_send(client, access_cmd, len) != len)
		return -EIO;

	len = sizeof(setup_read_cmd);
	if (i2c_master_send(client, setup_read_cmd, len) != len)
		return -EIO;

	len = sizeof(buf);
	if (i2c_master_recv(client, buf, len) != len)
		return -EIO;

	/* First byte of buf is length from device. */
	*val = buf[1];
	return 0;
}

static int usb5537_write_reg(struct usb5537 *hub, uint16_t reg, uint8_t val)
{
	struct i2c_client *client = hub->dev;
	const char setup_cmd[] = {
		0x00,
		0x00,
		0x05, /* writing 4 bytes */
		0x00, /* read cfg register */
		0x01, /* number of bytes to write */
		(reg >> 8) & 0xff,
		reg & 0xff,
		val,
	};
	const char access_cmd[] = {
		0x99,
		0x37,
		0x00,
	};
	size_t len;

	len = sizeof(setup_cmd);
	if (i2c_master_send(client, setup_cmd, len) != len)
		return -EIO;

	len = sizeof(access_cmd);
	if (i2c_master_send(client, access_cmd, len) != len)
		return -EIO;

	return 0;
}

static int usb5537_force_disable(struct usb5537 *hub, uint32_t mask,
				 uint8_t state)
{
	struct i2c_client *dev = hub->dev;
	const char setup_cmd[] = {
		0x00,
		0x00,
		0x0b, /* writing 11 bytes */
		0x82, /* set port force disable */
		0x00, /* status ignored on write */
		mask, /* set this port */
		mask & BIT(0) ? state : 0x00, /* upstream port */
		mask & BIT(1) ? state : 0x00,
		mask & BIT(2) ? state : 0x00,
		mask & BIT(3) ? state : 0x00,
		mask & BIT(4) ? state : 0x00,
		mask & BIT(5) ? state : 0x00,
		mask & BIT(6) ? state : 0x00,
		mask & BIT(7) ? state : 0x00,
	};
	const char access_cmd[] = {
		0x99,
		0x3e,
		0x00,
	};
	size_t len;

	dev_info(&hub->dev->dev, "Set state=%#x on mask %#x\n", state, mask);

	len = sizeof(setup_cmd);
	if (i2c_master_send(dev, setup_cmd, len) != len)
		return -EIO;

	len = sizeof(access_cmd);
	if (i2c_master_send(dev, access_cmd, len) != len)
		return -EIO;

	return 0;
}

static ssize_t usb5537_show_port_status(struct device *dev, char *buf,
					unsigned int port)
{
	struct i2c_client *client = to_i2c_client(dev);
	const char request_cmd[] = {
		0x00,
		0x00,
		0x03, /* writing 3 bytes */
		0x80, /* get port status */
		0x00, /* status - zero on write */
		1U << port, /* port mask to read */
	};
	const char execute_cmd[] = {
		0x99,
		0x3e,
		0x00,
	};
	const char setup_read_cmd[] = {
		0x00,
		0x03,

	};
	unsigned char status;
	char rsp[9];
	size_t len;

	if (port > 7)
		return -EINVAL;

	len = sizeof(request_cmd);
	if (i2c_master_send(client, request_cmd, len) != len)
		return -EIO;

	len = sizeof(execute_cmd);
	if (i2c_master_send(client, execute_cmd, len) != len)
		return -EIO;

	len = sizeof(setup_read_cmd);
	if (i2c_master_send(client, setup_read_cmd, len) != len)
		return -EIO;

	len = sizeof(rsp);
	if (i2c_master_recv(client, rsp, len) != len)
		return -EIO;

	/* rsp[0] is returned data length */
	status = rsp[port + 1];

	/*
	 * Ports 5-7 are USB2 only but always have the USB3_CONNECT status
	 * set so mask that out.  For completeness mask out USB3_SUSPEND as
	 * well, even though that doesn't seem to be set in testing.
	 */
	if (port >= 5)
		status &= ~0x11u;

	return sysfs_emit(buf, "0x%02x\n", status);
}

static ssize_t upstream_port_status_show(struct device *dev,
					 struct device_attribute *attr,
					 char *buf)
{ return usb5537_show_port_status(dev, buf, 0); }

static DEVICE_ATTR_RO(upstream_port_status);

#define PORT_STATUS_ATTR(n) \
	static ssize_t port ## n ## _status_show(struct device *dev, \
						 struct device_attribute *attr, \
						 char *buf) \
	{ return usb5537_show_port_status(dev, buf, (n)); } \
	static DEVICE_ATTR_RO(port ## n ## _status)

PORT_STATUS_ATTR(1);
PORT_STATUS_ATTR(2);
PORT_STATUS_ATTR(3);
PORT_STATUS_ATTR(4);
PORT_STATUS_ATTR(5);
PORT_STATUS_ATTR(6);
PORT_STATUS_ATTR(7);

static ssize_t usb5537_store_port_disable(struct device *dev, const char *buf,
					  size_t count, unsigned int port)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct usb5537 *hub = i2c_get_clientdata(client);
	uint8_t val;
	int ret;

	if (kstrtou8(buf, 0, &val) || val > 7)
		return -EINVAL;

	ret = usb5537_force_disable(hub, BIT(port), val | 0x80);
	if (ret < 0)
		return ret;

	return count;
}

#define PORT_DISABLE_ATTR(n) \
	static ssize_t port ## n ## _disable_store(struct device *dev, \
						   struct device_attribute *attr, \
						   const char *buf, size_t count) \
	{ return usb5537_store_port_disable(dev, buf, count, (n)); } \
	static DEVICE_ATTR_WO(port ## n ## _disable)

PORT_DISABLE_ATTR(1);
PORT_DISABLE_ATTR(2);
PORT_DISABLE_ATTR(3);
PORT_DISABLE_ATTR(4);
PORT_DISABLE_ATTR(5);
PORT_DISABLE_ATTR(6);
PORT_DISABLE_ATTR(7);

static ssize_t usb5537_show_port_power(struct device *dev, char *buf,
				       unsigned int port)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct usb5537 *hub = i2c_get_clientdata(client);
	uint16_t reg = 0x3c00 + 4 * (port - 1);
	uint8_t val;
	int ret;

	ret = usb5537_read_reg(hub, reg, &val);
	if (ret < 0)
		return ret;

	dev_info(dev, "read 0x%02x from 0x%04x for PRT_PWR_SEL%u\n", val, reg, port);

	return sysfs_emit(buf, "%u\n", val & 0xf);
}

static ssize_t usb5537_store_port_power(struct device *dev,
					const char *buf, size_t count,
					unsigned int port)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct usb5537 *hub = i2c_get_clientdata(client);
	uint16_t reg = 0x3c00 + 4 * (port - 1);
	uint8_t val, newval;
	int ret;

	if (kstrtou8(buf, 0, &newval) || newval > 4)
		return -EINVAL;

	ret = usb5537_read_reg(hub, reg, &val);
	if (ret < 0)
		return ret;

	val &= ~0xf;
	val |= newval;

	ret = usb5537_write_reg(hub, reg, newval);
	if (ret < 0)
		return ret;

	return count;
}

#define PORT_POWER_ATTR(n) \
	static ssize_t port ## n ## _power_show(struct device *dev, \
					struct device_attribute *attr, \
					char *buf) \
	{ return usb5537_show_port_power(dev, buf, (n)); } \
	static ssize_t port ## n ## _power_store(struct device *dev, \
					struct device_attribute *attr, \
					const char *buf, size_t count) \
	{ return usb5537_store_port_power(dev, buf, count, (n)); } \
	static DEVICE_ATTR_RW(port ## n ## _power)

PORT_POWER_ATTR(1);
PORT_POWER_ATTR(2);
PORT_POWER_ATTR(3);
PORT_POWER_ATTR(4);
PORT_POWER_ATTR(5);
PORT_POWER_ATTR(6);
PORT_POWER_ATTR(7);

static struct attribute *usb5537_dev_attrs[] = {
	&dev_attr_upstream_port_status.attr,
	&dev_attr_port1_status.attr,
	&dev_attr_port2_status.attr,
	&dev_attr_port3_status.attr,
	&dev_attr_port4_status.attr,
	&dev_attr_port5_status.attr,
	&dev_attr_port6_status.attr,
	&dev_attr_port7_status.attr,

	&dev_attr_port1_disable.attr,
	&dev_attr_port2_disable.attr,
	&dev_attr_port3_disable.attr,
	&dev_attr_port4_disable.attr,
	&dev_attr_port5_disable.attr,
	&dev_attr_port6_disable.attr,
	&dev_attr_port7_disable.attr,

	&dev_attr_port1_power.attr,
	&dev_attr_port2_power.attr,
	&dev_attr_port3_power.attr,
	&dev_attr_port4_power.attr,
	&dev_attr_port5_power.attr,
	&dev_attr_port6_power.attr,
	&dev_attr_port7_power.attr,
	NULL
};

static const struct attribute_group usb5537_attr_group = {
	.attrs = usb5537_dev_attrs,
};

static int usb5537_reset(struct usb5537 *hub, int state)
{
	if (hub->gpio_reset)
		gpiod_set_value_cansleep(hub->gpio_reset, state);

	usleep_range(3000, 10000);
	return 0;
}

static int usb5537_write_cfg_file(struct usb5537 *hub)
{
	struct i2c_client *client = hub->dev;
	char write_cmd[128 + 4];
	u16 address = 0x001e;
	const u8 *data = hub->config_file;
	int remaining = hub->config_length;

	if (!data)
		return 0;

	while (remaining > 0) {
		int len = remaining;
		if (len > 128)
			len = 128;

		write_cmd[0] = (address >> 8) & 0xff;
		write_cmd[1] = address & 0xff;
		write_cmd[2] = len;
		memcpy(write_cmd + 3, data, len);
		write_cmd[3 + len] = 0x00;

		address += len;
		data += len;
		remaining -= len;

		/* Adjust len for transaction */
		len += 4;
		if (i2c_master_send(client, write_cmd, len) != len) {
			dev_err(&client->dev, "Failed to write config file\n");
			break;
		}
	}

	return 0;
}

static int usb5537_connect(struct usb5537 *hub)
{
	struct i2c_client *dev = hub->dev;
	char cmd[] = { 0xaa, 0x56, 0x00 };
	int err;

	usb5537_reset(hub, 1);

	usb5537_write_cfg_file(hub);

	err = i2c_master_send(dev, cmd, sizeof(cmd));
	if (err < 0)
		return err;

	/*
	 * Allow time for i2c interface to come back after USB attach and
	 * for registers to read valid values.
	 *
	 * I can't find a timing for this in the datasheet but 300ms seems
	 * to work and 250ms doesn't (tested by inserting usb5537_read_reg()
	 * calls immediately after this).  260ms used to work, but something
	 * changed (presumably the timing became more accurate) and now it
	 * doesn't.
	 */
	msleep(300);

	hub->mode = USB5537_MODE_HUB;
	dev_info(&dev->dev, "switched to HUB mode\n");
	return 0;
}

static int usb5537_switch_mode(struct usb5537 *hub, enum usb5537_mode mode)
{
	struct device *dev = &hub->dev->dev;
	int err = 0;

	switch (mode) {
	case USB5537_MODE_HUB:
		err = usb5537_connect(hub);
		break;

	case USB5537_MODE_STANDBY:
		usb5537_reset(hub, 0);
		dev_info(dev, "switched to STANDBY mode\n");
		break;

	default:
		dev_err(dev, "unknown mode is requested\n");
		err = -EINVAL;
		break;
	}

	return err;
}

static int usb5537_probe(struct usb5537 *hub)
{
	struct device *dev = &hub->dev->dev;
	struct device_node *np = dev->of_node;
	u32 mode = USB5537_MODE_HUB;
	struct clk *clk;
	int err;

	clk = devm_clk_get(dev, "refclk");
	if (IS_ERR(clk) && PTR_ERR(clk) != -ENOENT) {
		dev_err(dev, "unable to request refclk (%ld)\n",
				PTR_ERR(clk));
		return PTR_ERR(clk);
	}

	if (!IS_ERR(clk)) {
		hub->clk = clk;

		err = clk_prepare_enable(hub->clk);
		if (err) {
			dev_err(dev,
				"unable to enable reference clock\n");
			return err;
		}
	}

	usleep_range(1000, 2000);

	hub->gpio_reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(hub->gpio_reset))
		return PTR_ERR(hub->gpio_reset);

	of_property_read_u32(np, "initial-mode", &mode);
	hub->mode = mode;

	hub->config_file = of_get_property(np, "smsc,config-file", &hub->config_length);

	usb5537_reset(hub, 0);
	err = usb5537_switch_mode(hub, hub->mode);
	if (err) {
		dev_err(dev, "failed to switch mode: %d\n", err);
		return err;
	}

	dev_info(dev, "%s: probed in %s mode\n", __func__,
			(hub->mode == USB5537_MODE_HUB) ? "hub" : "standby");

	return 0;
}

static int usb5537_i2c_probe(struct i2c_client *i2c)
{
	struct usb5537 *hub;
	uint16_t reg;
	int ret;

	hub = devm_kzalloc(&i2c->dev, sizeof(struct usb5537), GFP_KERNEL);
	if (!hub)
		return -ENOMEM;

	i2c_set_clientdata(i2c, hub);
	hub->dev = i2c;

	ret = usb5537_probe(hub);
	if (ret)
		return ret;

	ret = sysfs_create_group(&i2c->dev.kobj, &usb5537_attr_group);
	if (ret)
		return ret;

	for (reg = 0x3c00; reg < 0x3c3c; reg += 4) {
		uint8_t val;

		if (usb5537_read_reg(hub, reg, &val) < 0)
			continue;

		dev_info(&i2c->dev, "reg 0x%04x = 0x%02x\n", reg, val);
	}

	return 0;
}

static void usb5537_i2c_remove(struct i2c_client *i2c)
{
	struct usb5537 *hub = i2c_get_clientdata(i2c);

	sysfs_remove_group(&i2c->dev.kobj, &usb5537_attr_group);

	usb5537_reset(hub, 0);
}

static void usb5537_i2c_shutdown(struct i2c_client *i2c)
{
	struct usb5537 *hub = i2c_get_clientdata(i2c);

	usb5537_reset(hub, 0);
	msleep(100);
}

#ifdef CONFIG_PM_SLEEP
static int usb5537_i2c_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct usb5537 *hub = i2c_get_clientdata(client);

	usb5537_switch_mode(hub, USB5537_MODE_STANDBY);

	if (hub->clk)
		clk_disable_unprepare(hub->clk);

	return 0;
}

static int usb5537_i2c_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct usb5537 *hub = i2c_get_clientdata(client);

	if (hub->clk)
		clk_prepare_enable(hub->clk);

	usb5537_switch_mode(hub, hub->mode);

	return 0;
}
#endif

static const struct dev_pm_ops usb5537_i2c_pm_ops = {
	/*
	 * Use late operations so that the hub is suspended after any USB
	 * devices attached to it.
	 */
	SET_LATE_SYSTEM_SLEEP_PM_OPS(usb5537_i2c_suspend, usb5537_i2c_resume)
};

static const struct i2c_device_id usb5537_id[] = {
	{ "usb5537b", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, usb5537_id);

#ifdef CONFIG_OF
static const struct of_device_id usb5537_of_match[] = {
	{ .compatible = "smsc,usb5537b", },
	{},
};
MODULE_DEVICE_TABLE(of, usb5537_of_match);
#endif

static struct i2c_driver usb5537_i2c_driver = {
	.driver = {
		.name = "usb5537",
		.pm = &usb5537_i2c_pm_ops,
		.of_match_table = of_match_ptr(usb5537_of_match),
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe		= usb5537_i2c_probe,
	.remove		= usb5537_i2c_remove,
	.shutdown	= usb5537_i2c_shutdown,
	.id_table	= usb5537_id,
};

module_i2c_driver(usb5537_i2c_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("USB5537 USB HUB driver");
MODULE_LICENSE("GPL");
