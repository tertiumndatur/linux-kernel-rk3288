// SPDX-License-Identifier: GPL-2.0+

#include <linux/hwmon.h>
#include <linux/hwmon-sysfs.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/property.h>
#include <linux/serdev.h>
#include <linux/slab.h>
#include <linux/thermal.h>


enum receive_state {
	S_INIT,
	S_RPM1_H,
	S_RPM1_L,
	S_RPM2_H,
	S_RPM2_L,
};

struct az01_fan_data {
	struct serdev_device *serdev;

	enum receive_state state;
	uint16_t new_rpm[2];

	uint16_t last_rpm[2];
	unsigned long cooling_dev_state;
};

static size_t az01_fan_serdev_receive_buf(struct serdev_device *serdev,
					  const u8 *data, size_t count)
{
	struct az01_fan_data *fan = serdev_device_get_drvdata(serdev);
	size_t ret = count;

	while (count--) {
		const u8 c = *data++;

		switch (fan->state) {
		case S_INIT:
			if (c == 0x01)
				fan->state = S_RPM1_H;
			break;

		case S_RPM1_H:
			fan->new_rpm[0] = (c << 8);
			fan->state++;
			break;

		case S_RPM1_L:
			fan->new_rpm[0] |= c;
			fan->state++;
			break;

		case S_RPM2_H:
			fan->new_rpm[1] = (c << 8);
			fan->state++;
			break;

		case S_RPM2_L:
			fan->new_rpm[1] |= c;
			fan->state = S_INIT;

			WRITE_ONCE(fan->last_rpm[0], fan->new_rpm[0]);
			WRITE_ONCE(fan->last_rpm[1], fan->new_rpm[1]);
			break;
		}
	}

	return ret;
}

static void az01_fan_serdev_write_wakeup(struct serdev_device *serdev)
{
}

static const struct serdev_device_ops az01_fan_serdev_ops = {
	.receive_buf	= az01_fan_serdev_receive_buf,
	.write_wakeup	= az01_fan_serdev_write_wakeup,
};

static int az01_fan_get_max_state(struct thermal_cooling_device *cdev,
				  unsigned long *state)
{
	*state = 255;

	return 0;
}

static int az01_fan_get_cur_state(struct thermal_cooling_device *cdev,
				  unsigned long *state)
{
	struct az01_fan_data *fan = cdev->devdata;

	*state = fan->cooling_dev_state;

	return 0;
}

static int az01_fan_set_cur_state(struct thermal_cooling_device *cdev,
				  unsigned long state)
{
	struct az01_fan_data *fan = cdev->devdata;
	u8 buf[2] = { 0x00, 0x00 };
	int len;

	state = clamp_val(state, 0, 255);
	buf[1] = state & 0xff;

	len = serdev_device_write_buf(fan->serdev, buf, sizeof(buf));
	if (len < sizeof(buf))
		return (len < 0) ? len : -EIO;

	fan->cooling_dev_state = state;

	return 0;
}

static const struct thermal_cooling_device_ops az01_fan_cooling_ops = {
	.get_max_state = az01_fan_get_max_state,
	.get_cur_state = az01_fan_get_cur_state,
	.set_cur_state = az01_fan_set_cur_state,
};

static int az01_fan_read(struct device *dev, enum hwmon_sensor_types type,
			 u32 attr, int channel, long *val)
{
	struct az01_fan_data *fan = dev_get_drvdata(dev);

	if (channel >= ARRAY_SIZE(fan->last_rpm))
		return -EINVAL;

	*val = READ_ONCE(fan->last_rpm[channel]);
	return 0;
}

static umode_t az01_fan_is_visible(const void *data,
				   enum hwmon_sensor_types type, u32 attr,
				   int channel)
{
	return 0444;
}

static const struct hwmon_channel_info *az01_fan_info[] = {
	HWMON_CHANNEL_INFO(fan, HWMON_F_INPUT, HWMON_F_INPUT),
	NULL
};

static const struct hwmon_ops az01_fan_ops = {
	.read = az01_fan_read,
	.is_visible = az01_fan_is_visible,
};

static const struct hwmon_chip_info az01_fan_chip_info = {
	.ops = &az01_fan_ops,
	.info = az01_fan_info,
};

static int az01_fan_probe(struct serdev_device *serdev)
{
	struct device *dev = &serdev->dev;
	struct az01_fan_data *fan;
	struct device *hwmon_dev;
	int ret;

	fan = devm_kzalloc(dev, sizeof(*fan), GFP_KERNEL);
	if (!fan)
		return -ENOMEM;

	fan->serdev = serdev;
	serdev_device_set_drvdata(serdev, fan);

	ret = devm_serdev_device_open(dev, serdev);
	if (ret)
		return ret;

	serdev_device_set_baudrate(serdev, 115200);
	serdev_device_set_flow_control(serdev, false);

	ret = serdev_device_set_parity(serdev, SERDEV_PARITY_NONE);
	if (ret)
		return ret;

	serdev_device_set_client_ops(serdev, &az01_fan_serdev_ops);

	hwmon_dev = devm_hwmon_device_register_with_info(dev, "az01_fan",
							 fan,
							 &az01_fan_chip_info,
							 NULL);
	ret = PTR_ERR_OR_ZERO(hwmon_dev);
	if (ret)
		return ret;

	if (IS_ENABLED(CONFIG_THERMAL)) {
		struct thermal_cooling_device *cooling_dev;

		cooling_dev = devm_thermal_of_cooling_device_register(dev,
						dev->of_node, "az01-fan",
						fan, &az01_fan_cooling_ops);
		if (IS_ERR(cooling_dev)) {
			dev_warn(dev, "failed to register cooling device: %ld\n",
				 PTR_ERR(cooling_dev));
		}
	}

	return 0;
}

static const struct of_device_id az01_fan_dt_ids[] = {
	{ .compatible = "inmusic,az01-fan", },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, az01_fan_dt_ids);

static struct serdev_device_driver az01_fan_drv = {
	.probe			= az01_fan_probe,
	.driver = {
		.name		= "az01-fan",
		.of_match_table	= az01_fan_dt_ids,
	},
};
module_serdev_device_driver(az01_fan_drv);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("AZ01 Fan driver");
MODULE_LICENSE("GPL");
