// SPDX-License-Identifier: GPL-2.0-or-later

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/regmap.h>

struct syscon_bootcount {
	struct regmap *map;
	u32 offset;
	u32 reg_mask;
	u32 magic;
	u32 magic_mask;
	int shift;
};

static ssize_t bootcount_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t n)
{
	struct syscon_bootcount *bootcount = dev_get_drvdata(dev);
	u32 val;
	int ret;

	ret = kstrtou32(buf, 0, &val);
	if (ret)
		return ret;

	val = (bootcount->magic & bootcount->magic_mask) |
	      (val & ~bootcount->magic_mask);

	ret =  regmap_update_bits(bootcount->map, bootcount->offset,
				  bootcount->reg_mask,
				  val << bootcount->shift);
	if (ret)
		return ret;

	return n;
}

static ssize_t bootcount_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct syscon_bootcount *bootcount = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	ret = regmap_read(bootcount->map, bootcount->offset, &val);
	if (ret)
		return ret;

	val >>= bootcount->shift;

	if ((val & bootcount->magic_mask) !=
	    (bootcount->magic & bootcount->magic_mask)) {
		dev_dbg(dev, "Invalid bootcount magic: value=%08x\n", val);
		return -EINVAL;
	}

	val &= ~bootcount->magic_mask;

	return sysfs_emit(buf, "%u\n", val);
}

static DEVICE_ATTR_RW(bootcount);

static struct attribute *bootcount_attrs[] = {
	&dev_attr_bootcount.attr,
	NULL
};
ATTRIBUTE_GROUPS(bootcount);

static int syscon_bootcount_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct syscon_bootcount *bootcount;
	u32 bit_size;

	bootcount = devm_kzalloc(dev, sizeof(*bootcount), GFP_KERNEL);
	if (!bootcount)
		return -ENOMEM;

	bootcount->map = syscon_node_to_regmap(dev->parent->of_node);
	if (IS_ERR(bootcount->map))
		return PTR_ERR(bootcount->map);

	if (device_property_read_u32(dev, "offset", &bootcount->offset))
		return -EINVAL;

	bootcount->reg_mask = 0xffffffff;
	device_property_read_u32(dev, "mask", &bootcount->reg_mask);

	if (device_property_read_u32(dev, "magic", &bootcount->magic))
		return -EINVAL;

	bit_size = hweight32(bootcount->reg_mask);
	if (!bit_size) {
		dev_dbg(dev, "Empty mask\n");
		return -EINVAL;
	}

	bootcount->shift = ffs(bootcount->reg_mask) - 1;

	if (bootcount->reg_mask != GENMASK(bootcount->shift + bit_size - 1, bootcount->shift)) {
		dev_dbg(dev, "Non-contiguous mask %08x != %08lx\n",
			bootcount->reg_mask,
			GENMASK(bootcount->shift + bit_size - 1, bootcount->shift));
		return -EINVAL;
	}

	bootcount->magic_mask = GENMASK(bit_size - 1, bit_size >> 1);

	platform_set_drvdata(pdev, bootcount);

	return 0;
}

static const struct of_device_id syscon_bootcount_of_match[] = {
	{ .compatible = "syscon-bootcount" },
	{}
};
MODULE_DEVICE_TABLE(of, syscon_bootcount_of_match);

static struct platform_driver syscon_bootcount_driver = {
	.probe = syscon_bootcount_probe,
	.driver = {
		.name = "syscon-bootcount",
		.of_match_table = syscon_bootcount_of_match,
		.dev_groups = bootcount_groups,
	},
};
module_platform_driver(syscon_bootcount_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("SYSCON bootcount driver");
MODULE_LICENSE("GPL v2");
