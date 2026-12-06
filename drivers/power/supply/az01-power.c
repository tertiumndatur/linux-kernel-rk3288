/*
 * InMusic AZ01 power source detection driver
 * Copyright (C) 2016, InMusic Brands Ltd.
 *
 * This file is subject to the terms and conditions of the GNU General Public
 * License.  See the file COPYING in the main directory of this archive for
 * more details.
 */
#include <linux/errno.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/power_supply.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/iio/consumer.h>
#include <linux/iio/types.h>

#define DEFAULT_ONLINE_THRESHOLD_MV	17500

struct az01_power {
	struct power_supply *psy;
	struct iio_channel *channel;
	u32 online_threshold_mv;
	unsigned always_on : 1;
};

static enum power_supply_property az01_power_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
};

static struct az01_power *to_az01_power(struct power_supply *psy)
{
	return power_supply_get_drvdata(psy);
}

static int az01_power_read_mV(struct az01_power *az01, int *result)
{
	int ret, scaled;

	ret = iio_read_channel_processed(az01->channel, &scaled);
	if (ret < 0)
		return ret;

	*result = scaled * 16;
	return 0;
}

static int az01_power_get_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct az01_power *az01 = to_az01_power(psy);
	int ret, result;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		if (az01->always_on) {
			val->intval = 1;
			return 0;
		}

		ret = az01_power_read_mV(az01, &result);
		if (ret < 0)
			goto err;
		val->intval = (result >= az01->online_threshold_mv);
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = az01_power_read_mV(az01, &result);
		if (ret < 0)
			goto err;
		val->intval = result * 1000;
		break;
	default:
		return -EINVAL;
	}

err:
	return ret;
}

static const struct power_supply_desc az01_power_desc = {
	.name = "az01-ac-power",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.get_property = az01_power_get_property,
	.properties = az01_power_props,
	.num_properties = ARRAY_SIZE(az01_power_props),
};

static int az01_power_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct az01_power *az01 = devm_kzalloc(dev, sizeof(*az01), GFP_KERNEL);
	struct power_supply_config psy_cfg = {
		.fwnode = dev_fwnode(dev),
		.drv_data = az01,
	};
	int ret = 0;

	if (!az01)
		return -ENOMEM;

	az01->channel = iio_channel_get(dev, NULL);
	if (IS_ERR(az01->channel))
		return PTR_ERR(az01->channel);

	az01->psy = power_supply_register(dev, &az01_power_desc, &psy_cfg);
	if (IS_ERR(az01->psy)) {
		ret = PTR_ERR(az01->psy);
		goto err_psy;
	}

	if (device_property_read_u32(dev, "inmusic,online-threshold-mv",
				     &az01->online_threshold_mv))
		az01->online_threshold_mv = DEFAULT_ONLINE_THRESHOLD_MV;

	az01->always_on = device_property_read_bool(dev,
			"inmusic,power-always-on");

	platform_set_drvdata(pdev, az01);

	return 0;

err_psy:
	iio_channel_release(az01->channel);
	return ret;
}

static void az01_power_remove(struct platform_device *pdev)
{
	struct az01_power *az01 = platform_get_drvdata(pdev);

	power_supply_unregister(az01->psy);
	iio_channel_release(az01->channel);
}

static const struct of_device_id az01_power_of_match[] = {
	{ .compatible = "inmusic,az01-power" },
	{ /* end */ }
};

static struct platform_driver az01_power_driver = {
	.driver = {
		.name = "az01-power",
		.of_match_table = az01_power_of_match,
	},
	.probe = az01_power_probe,
	.remove = az01_power_remove,
};
module_platform_driver(az01_power_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("AZ01 power source driver");
MODULE_LICENSE("GPL v2");
