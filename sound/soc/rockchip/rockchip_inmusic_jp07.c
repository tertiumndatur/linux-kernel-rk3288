/*
 * Rockchip machine ASoC driver for InMusic JP07.
 *
 * Copyright (c) 2016, InMusic Brands Ltd.  All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include <linux/module.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/gpio/consumer.h>
#include <linux/delay.h>
#include <linux/pinctrl/consumer.h>
#include <linux/version.h>
#include <sound/core.h>
#include <sound/jack.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "rockchip_i2s.h"


struct inmusic_jp07_machine_data {
	const char *link_name;
	const char *stream_name;
	const char *card_name;
};

struct inmusic_jp07 {
	struct snd_soc_dai_link_component codec;
	struct snd_soc_dai_link_component cpu;
	struct snd_soc_dai_link_component platform;
	struct snd_soc_dai_link link;
	struct snd_soc_card card;

	struct gpio_desc *clksel0_gpio;
	struct gpio_desc *clksel1_gpio;

	int use_count;
};

static const struct snd_soc_dapm_widget jp07_dapm_widgets[] = {
	SND_SOC_DAPM_SPK("Line Out", NULL),
};

static const struct snd_soc_dapm_route jp07_dapm_routes[] = {
	{ "Line Out", NULL, "OUT", },
};

static const unsigned int jp07_clksel[] = {
	[0] = 44100,
	[1] = 48000,
	[2] = 88200,
	[3] = 96000,
};

static int jp07_hw_params(struct snd_pcm_substream *substream,
			  struct snd_pcm_hw_params *params)
{
	int ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct inmusic_jp07 *priv = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = asoc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai = asoc_rtd_to_codec(rtd, 0);
	unsigned int rate = params_rate(params);
	unsigned int clksel;
	int mclk = rate * 256;

	ret = snd_soc_dai_set_sysclk(codec_dai, 0, mclk, SND_SOC_CLOCK_IN);
	if (ret < 0 && ret != -ENOTSUPP) {
		dev_err(codec_dai->dev, "Can't set codec clock %d\n", ret);
		return ret;
	}

	ret = snd_soc_dai_set_sysclk(cpu_dai, 0, mclk, SND_SOC_CLOCK_OUT);
	if (ret < 0 && ret != -ENOTSUPP) {
		dev_err(cpu_dai->dev, "Can't set cpu clock %d\n", ret);
		return ret;
	}

	for (clksel = 0; clksel < ARRAY_SIZE(jp07_clksel); clksel++)
		if (jp07_clksel[clksel] == rate)
			break;

	if (clksel == ARRAY_SIZE(jp07_clksel))
		return -EINVAL;

	gpiod_set_value_cansleep(priv->clksel0_gpio,
				 clksel & 1);
	gpiod_set_value_cansleep(priv->clksel1_gpio,
				 (clksel >> 1) & 1);

	priv->use_count++;
	return 0;
}

static int jp07_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct inmusic_jp07 *priv = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *codec_dai = asoc_rtd_to_codec(rtd, 0);

	if (priv->use_count) {
		priv->use_count--;
		if (!priv->use_count)
			snd_soc_dai_set_sysclk(codec_dai, 0, 0, SND_SOC_CLOCK_IN);
	} else
		dev_err(codec_dai->dev, "Unbalanced hw_free!\n");

	return 0;
}

static struct snd_soc_ops jp07_ops = {
	.hw_params = jp07_hw_params,
	.hw_free = jp07_hw_free,
};

static int jp07_get_dai_fmt(struct snd_soc_pcm_runtime *rtd, unsigned int *fmt)
{
	struct device *dev = rtd->card->dev;
	struct gpio_desc *gpio;
	int gpio_val = -1;

	*fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF;

	gpio = gpiod_get_optional(dev, "inmusic,master-slave", GPIOD_IN);
	if (IS_ERR(gpio))
		return PTR_ERR(gpio);

	if (!gpio) {
		*fmt |= SND_SOC_DAIFMT_CBP_CFP;
	} else {
		struct snd_soc_dai *codec_dai = asoc_rtd_to_codec(rtd, 0);
		struct snd_soc_dapm_context *dapm;
		int ret;

		/*
		 * Ensure codec power is enabled before trying to read
		 * master/slave selector.  The power state is reset at the end
		 * of card initialization so we don't have to worry about that
		 * here.
		 */
		dapm = snd_soc_component_get_dapm(codec_dai->component);
		ret = snd_soc_dapm_force_bias_level(dapm, SND_SOC_BIAS_STANDBY);
		if (ret) {
			gpiod_put(gpio);
			return ret;
		}

		gpio_val = gpiod_get_value_cansleep(gpio);
		gpiod_put(gpio);
		if (gpio_val < 0)
			return gpio_val;
		if (gpio_val)
			*fmt |= SND_SOC_DAIFMT_CBP_CFP;
		else
			*fmt |= SND_SOC_DAIFMT_CBC_CFC;
	}

	dev_info(dev, "%s: gpio_val=%d, fmt=0x%08x\n", __func__,
		 gpio_val, *fmt);

	return 0;
}

static int jp07_machine_init(struct snd_soc_pcm_runtime *rtd)
{
	struct snd_soc_card *card = rtd->card;
	struct inmusic_jp07 *priv = snd_soc_card_get_drvdata(card);
	struct device *dev = card->dev;
	struct pinctrl *pctrl;
	int ret;

	/*
	 * NOTE: master/slave select used in jp07_get_dai_fmt() may be shared
	 *       with one of the clksel GPIOs, so read the master/slave
	 *       status before setting up clksel.
	 */
	ret = jp07_get_dai_fmt(rtd, &priv->link.dai_fmt);
	if (ret)
		return ret;

	if ((priv->link.dai_fmt & SND_SOC_DAIFMT_MASTER_MASK)
			== SND_SOC_DAIFMT_CBP_CFP) {
		pctrl = devm_pinctrl_get_select(dev, "codec-clk-master");

		priv->clksel0_gpio = devm_gpiod_get_optional(dev, "clksel0", GPIOD_OUT_LOW);
		if (IS_ERR(priv->clksel0_gpio))
			return PTR_ERR(priv->clksel0_gpio);

		priv->clksel1_gpio = devm_gpiod_get_optional(dev, "clksel1", GPIOD_OUT_LOW);
		if (IS_ERR(priv->clksel1_gpio))
			return PTR_ERR(priv->clksel1_gpio);
	} else {
		pctrl = devm_pinctrl_get_select(dev, "codec-clk-slave");
	}

	if (IS_ERR(pctrl) && PTR_ERR(pctrl) != -ENODEV) {
		ret = PTR_ERR(pctrl);
		dev_err(dev, "failed to select pinconfig: %d\n", ret);
		return ret;
	}

	return 0;
}

static const struct inmusic_jp07_machine_data acva_data = {
	.link_name = "acva",
	.stream_name = "ACVA PCM",
	.card_name = "ACVA",
};

static const struct inmusic_jp07_machine_data acvk_data = {
	.link_name = "acvk",
	.stream_name = "ACVK PCM",
	.card_name = "ACVK",
};

static const struct inmusic_jp07_machine_data acvm_data = {
	.link_name = "acvm",
	.stream_name = "ACVM PCM",
	.card_name = "ACVM",
};

static const struct inmusic_jp07_machine_data acvr_data = {
	.link_name = "acvr",
	.stream_name = "ACVR PCM",
	.card_name = "ACVR",
};

static const struct inmusic_jp07_machine_data ada2_data = {
	.link_name = "ada2",
	.stream_name = "ADA2 PCM",
	.card_name = "ADA2",
};

static const struct inmusic_jp07_machine_data az05_data = {
	.link_name = "az05",
	.stream_name = "AZ05 PCM",
	.card_name = "AZ05",
};

static const struct inmusic_jp07_machine_data hg02_data = {
	.link_name = "hg02",
	.stream_name = "HG02 PCM",
	.card_name = "HG02",
};

static const struct inmusic_jp07_machine_data hg03_data = {
	.link_name = "hg03",
	.stream_name = "HG03 PCM",
	.card_name = "HG03",
};

static const struct inmusic_jp07_machine_data hg04_data = {
	.link_name = "hg04",
	.stream_name = "HG04 PCM",
	.card_name = "HG04",
};

static const struct inmusic_jp07_machine_data hg08_data = {
	.link_name = "hg08",
	.stream_name = "HG08 PCM",
	.card_name = "HG08",
};

static const struct inmusic_jp07_machine_data hv01_data = {
	.link_name = "hv01",
	.stream_name = "HV01 PCM",
	.card_name = "HV01",
};

static const struct inmusic_jp07_machine_data jc16_data = {
	.link_name = "jc16",
	.stream_name = "JC16 PCM",
	.card_name = "JC16",
};

static const struct inmusic_jp07_machine_data jp07_data = {
	.link_name = "jp07",
	.stream_name = "JP07 PCM",
	.card_name = "JP07",
};

static const struct inmusic_jp07_machine_data jp11_data = {
	.link_name = "jp11",
	.stream_name = "JP11 PCM",
	.card_name = "JP11",
};

static const struct inmusic_jp07_machine_data jp12_data = {
	.link_name = "jp12",
	.stream_name = "JP12 PCM",
	.card_name = "JP12",
};

static const struct inmusic_jp07_machine_data jp20_data = {
	.link_name = "jp20",
	.stream_name = "JP20 PCM",
	.card_name = "JP20",
};

static const struct inmusic_jp07_machine_data jp21_data = {
	.link_name = "jp21",
	.stream_name = "JP21 PCM",
	.card_name = "JP21",
};

static const struct inmusic_jp07_machine_data ldmd_data = {
	.link_name = "ldmd",
	.stream_name = "LDMD PCM",
	.card_name = "LDMD",
};

static const struct inmusic_jp07_machine_data ldmf_data = {
	.link_name = "ldmf",
	.stream_name = "LDMF PCM",
	.card_name = "LDMF",
};

static const struct inmusic_jp07_machine_data mg01_data = {
	.link_name = "mg01",
	.stream_name = "MG01 PCM",
	.card_name = "MG01",
};

static const struct inmusic_jp07_machine_data nh09_data = {
	.link_name = "nh09",
	.stream_name = "NH09 PCM",
	.card_name = "NH09",
};

static const struct of_device_id jp07_of_match[] = {
	{ .compatible = "inmusic,acva-audio", .data = &acva_data, },
	{ .compatible = "inmusic,acvk-audio", .data = &acvk_data, },
	{ .compatible = "inmusic,acvm-audio", .data = &acvm_data, },
	{ .compatible = "inmusic,acvr-audio", .data = &acvr_data, },
	{ .compatible = "inmusic,ada2-audio", .data = &ada2_data, },
	{ .compatible = "inmusic,az05-audio", .data = &az05_data, },
	{ .compatible = "inmusic,hg02-audio", .data = &hg02_data, },
	{ .compatible = "inmusic,hg03-audio", .data = &hg03_data, },
	{ .compatible = "inmusic,hg04-audio", .data = &hg04_data, },
	{ .compatible = "inmusic,hg08-audio", .data = &hg08_data, },
	{ .compatible = "inmusic,hv01-audio", .data = &hv01_data, },
	{ .compatible = "inmusic,jc16-audio", .data = &jc16_data, },
	{ .compatible = "inmusic,jp07-audio", .data = &jp07_data, },
	{ .compatible = "inmusic,jp11-audio", .data = &jp11_data, },
	{ .compatible = "inmusic,jp12-audio", .data = &jp12_data, },
	{ .compatible = "inmusic,jp20-audio", .data = &jp20_data, },
	{ .compatible = "inmusic,jp21-audio", .data = &jp21_data, },
	{ .compatible = "inmusic,ldmd-audio", .data = &ldmd_data, },
	{ .compatible = "inmusic,ldmf-audio", .data = &ldmf_data, },
	{ .compatible = "inmusic,mg01-audio", .data = &mg01_data, },
	{ .compatible = "inmusic,nh09-audio", .data = &nh09_data, },
	{},
};
MODULE_DEVICE_TABLE(of, jp07_of_match);

static void jp07_put_nodes(void *data)
{
	struct inmusic_jp07 *priv = data;

	of_node_put(priv->cpu.of_node);
	of_node_put(priv->codec.of_node);
}

static int jp07_machine_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	const struct inmusic_jp07_machine_data *machine;
	const struct of_device_id *device_id;
	struct inmusic_jp07 *priv;
	int ret;

	device_id = of_match_device(jp07_of_match, dev);
	if (!device_id)
		return -EINVAL;

	machine = device_id->data;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	ret = devm_add_action_or_reset(dev, jp07_put_nodes, priv);
	if (ret)
		return ret;

	priv->codec.dai_name = devm_kasprintf(dev, GFP_KERNEL, "%s-codec",
					      device_id->compatible);
	if (!priv->codec.dai_name)
		return -ENOMEM;

	priv->codec.of_node = of_parse_phandle(np, "inmusic,codec", 0);
	if (!priv->codec.of_node)
		return -EINVAL;

	priv->link.name = machine->link_name;
	priv->link.stream_name = machine->stream_name;

	priv->cpu.of_node = of_parse_phandle(np, "inmusic,cpu", 0);
	if (!priv->cpu.of_node)
		return -EINVAL;

	priv->link.cpus = &priv->cpu;
	priv->link.num_cpus = 1;

	priv->link.codecs = &priv->codec;
	priv->link.num_codecs = 1;

	priv->platform.of_node = priv->cpu.of_node;

	priv->link.platforms = &priv->platform;
	priv->link.num_platforms = 1;

	priv->link.symmetric_rate = 1;
	priv->link.ops = &jp07_ops;
	priv->link.init = jp07_machine_init;

	priv->card.name = machine->card_name;
	priv->card.owner = THIS_MODULE;
	priv->card.dev = dev;
	priv->card.dai_link = &priv->link;
	priv->card.num_links = 1;
	priv->card.dapm_widgets = jp07_dapm_widgets;
	priv->card.num_dapm_widgets = ARRAY_SIZE(jp07_dapm_widgets);
	priv->card.dapm_routes = jp07_dapm_routes;
	priv->card.num_dapm_routes = ARRAY_SIZE(jp07_dapm_routes);

	snd_soc_card_set_drvdata(&priv->card, priv);

	return devm_snd_soc_register_card(dev, &priv->card);
}

static void jp07_machine_shutdown(struct platform_device *pdev)
{
	snd_soc_poweroff(&pdev->dev);
}

static struct platform_driver jp07_machine_driver = {
	.driver = {
		.name = "jp07-audio",
		.pm = &snd_soc_pm_ops,
		.of_match_table = jp07_of_match,
	},
	.probe = jp07_machine_probe,
	.shutdown = jp07_machine_shutdown,
};
module_platform_driver(jp07_machine_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("InMusic JP07 machine ASoC driver");
MODULE_LICENSE("GPL v2");
