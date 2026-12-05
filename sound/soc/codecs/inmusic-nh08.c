/*
 * InMusic NH08 ASoC codec driver.
 *
 * Copyright (c) 2020, InMusic Brands Ltd.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>

#include <sound/soc.h>


struct nh08_codec_params {
	/* playback channels_min is always 2 */
	unsigned int playback_channels_max;
};

struct nh08_codec_data {
	struct snd_soc_dai_driver dai;

	struct gpio_desc *mute_gpio;
};

static int nh08_dac_event(struct snd_soc_dapm_widget *w,
			  struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	struct nh08_codec_data *priv = snd_soc_component_get_drvdata(component);
	int mute = !SND_SOC_DAPM_EVENT_ON(event);

	dev_dbg(component->dev, "%s: mute=%d\n", __func__, mute);

	if (!mute)
		msleep(1000);

	gpiod_set_value_cansleep(priv->mute_gpio, mute);
	if (mute)
		msleep(200);

	return 0;
}

static int nh08_post_event(struct snd_soc_dapm_widget *w,
			   struct snd_kcontrol *kcontrol, int event)
{
	if (SND_SOC_DAPM_EVENT_OFF(event))
		msleep(2000);

	return 0;
}

static const struct nh08_codec_params denon_params = {
	.playback_channels_max = 8,
};

static const struct nh08_codec_params ldmf_params = {
	.playback_channels_max = 8,
};

static const struct nh08_codec_params numark_params = {
	.playback_channels_max = 4,
};

static const struct of_device_id nh08_codec_of_match[] = {
	{ .compatible = "inmusic,jp20-audio-codec", .data = &denon_params, },
	{ .compatible = "inmusic,jp21-audio-codec", .data = &denon_params, },
	{ .compatible = "inmusic,ldmf-audio-codec", .data = &ldmf_params, },
	{ .compatible = "inmusic,nh08-audio-codec", .data = &numark_params, },
	{ .compatible = "inmusic,nh09-audio-codec", .data = &numark_params, },
	{ .compatible = "inmusic,nh10-audio-codec", .data = &numark_params, },
	{},
};
MODULE_DEVICE_TABLE(of, nh08_codec_of_match);

static const struct snd_soc_dapm_widget nh08_codec_widgets[] = {
	/* Regulators */
	SND_SOC_DAPM_REGULATOR_SUPPLY("vdd", 0, 0),
	SND_SOC_DAPM_REGULATOR_SUPPLY("cvdd", 0, 0),

	/* Clocks */
	SND_SOC_DAPM_CLOCK_SUPPLY("mclk"),
	SND_SOC_DAPM_CLOCK_SUPPLY("bclk"),
	SND_SOC_DAPM_CLOCK_SUPPLY("lrclk"),

	/* Supply */
	SND_SOC_DAPM_SUPPLY("Supply", SND_SOC_NOPM, 0, 0,
			    NULL, SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),

	/* DAC */
	SND_SOC_DAPM_AIF_IN("NH08 PLAYBACK", "Playback", 0,
			     SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_DAC_E("DAC", NULL, SND_SOC_NOPM, 0, 0, nh08_dac_event,
			   SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_OUTPUT("OUT"),

	SND_SOC_DAPM_AIF_OUT("NH08 CAPTURE", "Capture", 0,
			     SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_ADC("ADC", NULL, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_INPUT("IN"),

	/* Timing */
	SND_SOC_DAPM_POST("DAPM POST", nh08_post_event),
};

static const struct snd_soc_dapm_route nh08_codec_routes[] = {
	{ "Supply", NULL, "vdd" },
	{ "Supply", NULL, "cvdd" },

	{ "Supply", NULL, "mclk" },
	{ "Supply", NULL, "bclk" },
	{ "Supply", NULL, "lrclk" },

	{ "DAC", NULL, "Supply" },
	{ "DAC", NULL, "NH08 PLAYBACK" },

	{ "ADC", NULL, "Supply" },
	{ "NH08 CAPTURE", NULL, "ADC" },

	{ "OUT", NULL, "DAC" },
	{ "ADC", NULL, "IN" },
};

static const struct snd_soc_component_driver nh08_codec_component_driver = {
	.dapm_widgets = nh08_codec_widgets,
	.num_dapm_widgets = ARRAY_SIZE(nh08_codec_widgets),
	.dapm_routes = nh08_codec_routes,
	.num_dapm_routes = ARRAY_SIZE(nh08_codec_routes),
	.idle_bias_on = 1,
	.suspend_bias_off = 1,
	.use_pmdown_time = 1,
	.endianness = 1,
	.non_legacy_dai_naming = 1,
};

static const struct snd_soc_dai_ops nh08_codec_dai_ops = {
};

static int nh08_codec_probe(struct platform_device *pdev)
{
	const struct nh08_codec_params *params;
	struct nh08_codec_data *priv;
	struct device *dev = &pdev->dev;
	const struct of_device_id *match;
	struct snd_soc_pcm_stream *playback, *capture;

	match = of_match_device(nh08_codec_of_match, dev);
	if (!match)
		return -EINVAL;

	params = match->data;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dai.name = match->compatible;
	priv->dai.ops = &nh08_codec_dai_ops;
	priv->dai.symmetric_rate = 1;

	playback = &priv->dai.playback;
	playback->stream_name = devm_kstrdup(dev, "Playback", GFP_KERNEL);
	if (!playback->stream_name)
		return -ENOMEM;
	playback->formats = SNDRV_PCM_FMTBIT_S16_LE |
			    SNDRV_PCM_FMTBIT_S24_LE |
			    SNDRV_PCM_FMTBIT_S32_LE;
	playback->rates = SNDRV_PCM_RATE_44100;
	playback->channels_min = 2;
	playback->channels_max = params->playback_channels_max;

	capture = &priv->dai.capture;
	capture->stream_name = devm_kstrdup(dev, "Capture", GFP_KERNEL);
	if (!capture->stream_name)
		return -ENOMEM;
	capture->formats = SNDRV_PCM_FMTBIT_S16_LE |
			    SNDRV_PCM_FMTBIT_S24_LE |
			    SNDRV_PCM_FMTBIT_S32_LE;
	capture->rates = SNDRV_PCM_RATE_44100;
	capture->channels_min = 2;
	capture->channels_max = 2;

	priv->mute_gpio = devm_gpiod_get_optional(dev, "mute", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->mute_gpio))
		return PTR_ERR(priv->mute_gpio);
	msleep(200);

	dev_set_drvdata(dev, priv);
	return devm_snd_soc_register_component(dev,
					       &nh08_codec_component_driver,
					       &priv->dai, 1);
}

static struct platform_driver nh08_codec_driver = {
	.driver = {
		.name = "nh08-codec",
		.of_match_table = nh08_codec_of_match,
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe = nh08_codec_probe,
};
module_platform_driver(nh08_codec_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("InMusic NH08 ASoC codec driver");
MODULE_LICENSE("GPL v2");
