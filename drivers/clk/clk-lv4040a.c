// SPDX-License-Identifier: GPL-2.0

#include <linux/clk-provider.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of_device.h>
#include <linux/slab.h>

#define LV4040A_NUM_CLKS	12

struct lv4040a {
	struct clk_hw hw;
	struct gpio_desc *gpiod;
};

#define to_lv4040a(_hw) container_of(_hw, struct lv4040a, hw)

static int lv4040a_master_enable(struct clk_hw *hw)
{
	struct lv4040a *clk = to_lv4040a(hw);

	gpiod_set_value(clk->gpiod, 0);

	return 0;
}

static void lv4040a_master_disable(struct clk_hw *hw)
{
	struct lv4040a *clk = to_lv4040a(hw);

	gpiod_set_value(clk->gpiod, 1);
}

static int lv4040a_master_is_enabled(struct clk_hw *hw)
{
	struct lv4040a *clk = to_lv4040a(hw);

	return !gpiod_get_value(clk->gpiod);
}

static const struct clk_ops lv4040a_master_ops = {
	.enable = lv4040a_master_enable,
	.disable = lv4040a_master_disable,
	.is_enabled = lv4040a_master_is_enabled,
};

static int lv4040a_clk_register_master(struct device *dev, const char *name,
				       const char *parent_name)
{
	struct gpio_desc *gpiod;
	struct lv4040a *clk;
	struct clk_init_data init = {
		.name = name,
		.ops = &lv4040a_master_ops,
		.parent_names = parent_name ? &parent_name : NULL,
		.num_parents = parent_name ? 1 : 0,
	};

	gpiod = devm_gpiod_get(dev, "clr", GPIOD_OUT_HIGH);
	if (IS_ERR(gpiod))
		return PTR_ERR(gpiod);

	clk = devm_kzalloc(dev, sizeof(*clk), GFP_KERNEL);
	if (!clk)
		return -ENOMEM;

	clk->gpiod = gpiod;
	clk->hw.init = &init;

	return devm_clk_hw_register(dev, &clk->hw);
}

static struct clk_onecell_data *lv4040a_clk_register(struct device *dev,
						     const char *name,
						     const char *parent_name)
{
	struct clk_onecell_data *data;
	struct clk **clks;
	int i, err;

	err = lv4040a_clk_register_master(dev, name, parent_name);
	if (err)
		return ERR_PTR(err);

	data = devm_kzalloc(dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return ERR_PTR(-ENOMEM);

	clks = devm_kcalloc(dev, LV4040A_NUM_CLKS, sizeof(*clks), GFP_KERNEL);
	if (!clks)
		return ERR_PTR(-ENOMEM);

	for (i = 0; i < LV4040A_NUM_CLKS; i++) {
		char *clk_name = kasprintf(GFP_KERNEL, "%s-%c",
					   name, 'A' + i);

		if (!clk_name)
			return ERR_PTR(-ENOMEM);

		clks[i] = clk_register_fixed_factor(dev, clk_name, name,
						    0, 1, 1U << (1 + i));
		kfree(clk_name);

		if (IS_ERR(clks[i]))
			return ERR_CAST(clks[i]);
	}

	data->clks = clks;
	data->clk_num = LV4040A_NUM_CLKS;

	return data;
}

static int lv4040a_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *node = dev->of_node;
	struct clk_onecell_data *data;
	const char **parent_names;
	unsigned int num_parents;

	num_parents = of_clk_get_parent_count(node);
	if (num_parents != 1) {
		dev_err(dev, "lv4040a must have one parent");
		return -EINVAL;
	}

	parent_names = devm_kcalloc(dev, num_parents, sizeof(*parent_names),
				    GFP_KERNEL);
	if (!parent_names)
		return -ENOMEM;

	of_clk_parent_fill(node, parent_names, num_parents);

	data = lv4040a_clk_register(dev, node->name,
				    parent_names ? parent_names[0] : NULL);
	if (IS_ERR(data))
		return PTR_ERR(data);

	return of_clk_add_provider(node, of_clk_src_onecell_get, data);
}

static const struct of_device_id lv4040a_match_table[] = {
	{ .compatible = "ti,lv4040a", },
	{ }
};

static struct platform_driver lv4040a_driver = {
	.probe		= lv4040a_probe,
	.driver		= {
		.name	= "lv4040a",
		.of_match_table	= lv4040a_match_table,
	},
};
module_platform_driver(lv4040a_driver);
