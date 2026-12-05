/*
 * Rockchip machine ASoC driver for InMusic NH08.
 *
 * Copyright (c) 2020, InMusic Brands Ltd.  All rights reserved.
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
#include <linux/version.h>
#include <sound/core.h>
#include <sound/jack.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "rockchip_i2s.h"


struct inmusic_nh08_machine_data {
	const char *link_name;
	const char *stream_name;
	const char *card_name;

	unsigned int master_channels;
};

struct inmusic_nh08 {
	struct snd_soc_dai_link_component codecs[2];
	struct snd_soc_dai_link_component cpu;
	struct snd_soc_dai_link_component platform;
	struct snd_soc_dai_link link;
	struct snd_soc_card card;

	const struct inmusic_nh08_machine_data *machine;

	int use_count;
};

static const struct snd_soc_dapm_widget nh08_dapm_widgets[] = {
	SND_SOC_DAPM_LINE("Line Out", NULL),
	SND_SOC_DAPM_SPK("Speaker", NULL),
};

static const struct snd_soc_dapm_route nh08_dapm_routes[] = {
	{ "Line Out", NULL, "OUT", },
	{ "Speaker", NULL, "OUT", },
};

static unsigned int nh08_total_channels(const struct inmusic_nh08_machine_data *machine)
{
	return machine->master_channels + 2;
}

static int nh08_hw_params(struct snd_pcm_substream *substream,
			  struct snd_pcm_hw_params *params)
{
	int i, ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct inmusic_nh08 *priv = snd_soc_card_get_drvdata(rtd->card);
	const struct inmusic_nh08_machine_data *machine = priv->machine;
	struct snd_soc_dai *cpu_dai = asoc_rtd_to_cpu(rtd, 0);
	unsigned int channels = params_channels(params);
	unsigned int rate = params_rate(params);
	int mclk = rate * 512;

	if (channels > nh08_total_channels(machine))
		return -EINVAL;

	for (i = 0; i < rtd->dai_link->num_codecs; i++) {
		struct snd_soc_dai *codec_dai = asoc_rtd_to_codec(rtd, i);

		ret = snd_soc_dai_set_sysclk(codec_dai, 0, mclk, SND_SOC_CLOCK_IN);
		if (ret < 0 && ret != -ENOTSUPP) {
			dev_err(codec_dai->dev, "Can't set codec clock %d\n", ret);
			return ret;
		}
	}

	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK) {
		struct snd_soc_dai_driver *speaker_dai_drv;
		unsigned int master_channels = channels;
		unsigned int speaker_channels;

		speaker_dai_drv = asoc_rtd_to_codec(rtd, 1)->driver;

		if (master_channels > machine->master_channels)
			master_channels = machine->master_channels;

		if (channels <= machine->master_channels)
			speaker_channels = 0;
		else
			speaker_channels = channels - master_channels;

		/*
		 * This is extraordinarily hideous, but we want to disable the
		 * speaker when not in use - and setting tx_mask empty in that
		 * case doesn't work because that means "all channels".
		 * Instead, we set channels_min which will take this out of
		 * consideration completely.
		 */
		speaker_dai_drv->playback.channels_min = speaker_channels;

		/* Linux 5.15 uses the codec DAI tx_mask for playback slots. */
		asoc_rtd_to_codec(rtd, 0)->tx_mask = (1U << master_channels) - 1;
		asoc_rtd_to_codec(rtd, 1)->tx_mask = ((1U << speaker_channels) - 1) << 4;
	}

	ret = snd_soc_dai_set_sysclk(cpu_dai, 0, mclk, SND_SOC_CLOCK_OUT);
	if (ret < 0 && ret != -ENOTSUPP) {
		dev_err(cpu_dai->dev, "Can't set cpu clock %d\n", ret);
		return ret;
	}

	priv->use_count++;
	return 0;
}

static int nh08_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct inmusic_nh08 *priv = snd_soc_card_get_drvdata(rtd->card);

	if (priv->use_count) {
		priv->use_count--;
		if (!priv->use_count) {
			unsigned int i;

			for (i = 0; i < rtd->dai_link->num_codecs; i++)
				snd_soc_dai_set_sysclk(asoc_rtd_to_codec(rtd, i),
						       0, 0, SND_SOC_CLOCK_IN);
		}
	} else
		dev_err(priv->card.dev, "Unbalanced hw_free!\n");

	return 0;
}

static struct snd_soc_ops nh08_ops = {
	.hw_params = nh08_hw_params,
	.hw_free = nh08_hw_free,
};

static int nh08_machine_init(struct snd_soc_pcm_runtime *rtd)
{
	struct snd_soc_card *card = rtd->card;
	struct inmusic_nh08 *priv = snd_soc_card_get_drvdata(card);
	const struct inmusic_nh08_machine_data *machine = priv->machine;
	struct snd_soc_dai_driver *cpu_dai_drv = asoc_rtd_to_cpu(rtd, 0)->driver;

	priv->link.dai_fmt = SND_SOC_DAIFMT_I2S |
			     SND_SOC_DAIFMT_NB_NF |
			     SND_SOC_DAIFMT_CBP_CFP;

	cpu_dai_drv->playback.channels_max = nh08_total_channels(machine);
	return 0;
}

static const struct inmusic_nh08_machine_data nh08_data = {
	.link_name = "nh08",
	.stream_name = "NH08 PCM",
	.card_name = "NH08",
	.master_channels = 4,
};

static const struct inmusic_nh08_machine_data nh10_data = {
	.link_name = "nh10",
	.stream_name = "NH10 PCM",
	.card_name = "NH10",
	.master_channels = 4,
};

static const struct of_device_id nh08_of_match[] = {
	{ .compatible = "inmusic,nh08-audio", .data = &nh08_data, },
	{ .compatible = "inmusic,nh10-audio", .data = &nh10_data, },
	{},
};
MODULE_DEVICE_TABLE(of, nh08_of_match);

static void nh08_put_nodes(void *data)
{
	struct inmusic_nh08 *priv = data;

	of_node_put(priv->cpu.of_node);
	of_node_put(priv->codecs[0].of_node);
	of_node_put(priv->codecs[1].of_node);
}

static int nh08_machine_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	const struct inmusic_nh08_machine_data *machine;
	const struct of_device_id *device_id;
	struct of_phandle_args args;
	struct inmusic_nh08 *priv;
	int ret;

	device_id = of_match_device(nh08_of_match, dev);
	if (!device_id)
		return -EINVAL;

	machine = device_id->data;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	ret = devm_add_action_or_reset(dev, nh08_put_nodes, priv);
	if (ret)
		return ret;

	priv->machine = machine;

	ret = of_parse_phandle_with_args(np, "inmusic,master-codec",
					 "#sound-dai-cells", 0, &args);
	if (ret)
		return ret;
	priv->codecs[0].of_node = args.np;
	ret = snd_soc_get_dai_name(&args, &priv->codecs[0].dai_name);
	if (ret)
		return ret;

	ret = of_parse_phandle_with_args(np, "inmusic,speaker-codec",
					 "#sound-dai-cells", 0, &args);
	if (ret)
		return ret;
	priv->codecs[1].of_node = args.np;
	ret = snd_soc_get_dai_name(&args, &priv->codecs[1].dai_name);
	if (ret)
		return ret;

	priv->link.name = machine->link_name;
	priv->link.stream_name = machine->stream_name;

	priv->cpu.of_node = of_parse_phandle(np, "inmusic,cpu", 0);
	if (!priv->cpu.of_node)
		return -EINVAL;

	priv->link.cpus = &priv->cpu;
	priv->link.num_cpus = 1;

	priv->link.codecs = priv->codecs;
	priv->link.num_codecs = 2;

	priv->platform.of_node = priv->cpu.of_node;

	priv->link.platforms = &priv->platform;
	priv->link.num_platforms = 1;

	priv->link.symmetric_rate = 1;
	priv->link.ops = &nh08_ops;
	priv->link.init = nh08_machine_init;

	priv->card.name = machine->card_name;
	priv->card.owner = THIS_MODULE;
	priv->card.dev = dev;
	priv->card.dai_link = &priv->link;
	priv->card.num_links = 1;
	priv->card.dapm_widgets = nh08_dapm_widgets;
	priv->card.num_dapm_widgets = ARRAY_SIZE(nh08_dapm_widgets);
	priv->card.dapm_routes = nh08_dapm_routes;
	priv->card.num_dapm_routes = ARRAY_SIZE(nh08_dapm_routes);

	snd_soc_card_set_drvdata(&priv->card, priv);

	return devm_snd_soc_register_card(dev, &priv->card);
}

static void nh08_machine_shutdown(struct platform_device *pdev)
{
	snd_soc_poweroff(&pdev->dev);
}

static struct platform_driver nh08_machine_driver = {
	.driver = {
		.name = "nh08-audio",
		.pm = &snd_soc_pm_ops,
		.of_match_table = nh08_of_match,
	},
	.probe = nh08_machine_probe,
	.shutdown = nh08_machine_shutdown,
};
module_platform_driver(nh08_machine_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("InMusic NH08 machine ASoC driver");
MODULE_LICENSE("GPL v2");
