/*
 * InMusic JP07 ASoC codec driver.
 *
 * Copyright (c) 2016, InMusic Brands Ltd.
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


struct jp07_codec_params {
	u32 enable_delay_ms;
	u32 reset_delay_ms;

	/* playback channels_min is always 2 */
	unsigned int playback_channels_max;

	/* Supported clock rates */
	unsigned int rates;

	/* We either have 0 or 2 capture channels */
	bool capture_enabled;

	/* Unmute in PREPARE bias, not as a digital mute */
	bool prepare_unmute;

	/* Unmute in STANDBY bias, not as a digital mute */
	bool standby_unmute;

	/*
	 * Keep device enabled even in BIAS_OFF; this also swaps AN_POWER_EN
	 * and RESET operations.
	 */
	bool always_enabled;
};

struct jp07_codec_data {
	struct snd_soc_dai_driver dai;
	const struct jp07_codec_params *params;

	struct clk *clk;

	struct gpio_desc *mute_gpio;
	struct gpio_desc *enable_gpio;
	struct gpio_desc *reset_gpio;

	unsigned int current_rate;
	unsigned int current_channels;
};

static const struct jp07_codec_params acva_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 2,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
};

static const struct jp07_codec_params acvk_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 6,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
};

static const struct jp07_codec_params acvm_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 4,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
	.standby_unmute = true,
};

static const struct jp07_codec_params acvr_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 2,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
	.standby_unmute = true,
};

static const struct jp07_codec_params ada2_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 4,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
};

static const struct jp07_codec_params az05_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 8,
	.rates = SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 |
		 SNDRV_PCM_RATE_96000,
	.capture_enabled = true,
};

static const struct jp07_codec_params hg02_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 4,
	.rates = SNDRV_PCM_RATE_48000,
	.capture_enabled = true,
};

static const struct jp07_codec_params hg03_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 6,
	.rates = SNDRV_PCM_RATE_96000,
	.capture_enabled = true,
};

static const struct jp07_codec_params hg04_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 4,
	.rates = SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 |
		 SNDRV_PCM_RATE_96000,
	.capture_enabled = true,
};

static const struct jp07_codec_params hg08_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 6,
	.rates = SNDRV_PCM_RATE_96000,
	.capture_enabled = true,
};

static const struct jp07_codec_params hv01_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 8,
	.rates = SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 |
		 SNDRV_PCM_RATE_96000,
	.capture_enabled = true,
};

static const struct jp07_codec_params jc16_params = {
	.enable_delay_ms = 10,
	.reset_delay_ms = 200,
	.playback_channels_max = 4,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
	.prepare_unmute = true,
	.always_enabled = true,
};

static const struct jp07_codec_params jp07_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 4,
	.rates = SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 |
		 SNDRV_PCM_RATE_96000,
};

static const struct jp07_codec_params jp11_params = {
	.enable_delay_ms = 10,
	.reset_delay_ms = 200,
	.playback_channels_max = 4,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
	.prepare_unmute = true,
	.always_enabled = true,
};

static const struct jp07_codec_params jp12_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 2,
	.rates = SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 |
		 SNDRV_PCM_RATE_96000,
};

static const struct jp07_codec_params ldmd_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 8,
	.rates = SNDRV_PCM_RATE_44100,
	.capture_enabled = true,
};

static const struct jp07_codec_params mg01_params = {
	.enable_delay_ms = 500,
	.reset_delay_ms = 50,
	.playback_channels_max = 8,
	.rates = SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 |
		 SNDRV_PCM_RATE_96000,
	.capture_enabled = true,
};

static const struct of_device_id jp07_codec_of_match[] = {
	{ .compatible = "inmusic,acva-audio-codec", .data = &acva_params, },
	{ .compatible = "inmusic,acvk-audio-codec", .data = &acvk_params, },
	{ .compatible = "inmusic,acvm-audio-codec", .data = &acvm_params, },
	{ .compatible = "inmusic,acvr-audio-codec", .data = &acvr_params, },
	{ .compatible = "inmusic,ada2-audio-codec", .data = &ada2_params, },
	{ .compatible = "inmusic,az05-audio-codec", .data = &az05_params, },
	{ .compatible = "inmusic,hg02-audio-codec", .data = &hg02_params, },
	{ .compatible = "inmusic,hg03-audio-codec", .data = &hg03_params, },
	{ .compatible = "inmusic,hg04-audio-codec", .data = &hg04_params, },
	{ .compatible = "inmusic,hg08-audio-codec", .data = &hg08_params, },
	{ .compatible = "inmusic,hv01-audio-codec", .data = &hv01_params, },
	{ .compatible = "inmusic,jc16-audio-codec", .data = &jc16_params, },
	{ .compatible = "inmusic,jp07-audio-codec", .data = &jp07_params, },
	{ .compatible = "inmusic,jp11-audio-codec", .data = &jp11_params, },
	{ .compatible = "inmusic,jp12-audio-codec", .data = &jp12_params, },
	{ .compatible = "inmusic,ldmd-audio-codec", .data = &ldmd_params, },
	{ .compatible = "inmusic,mg01-audio-codec", .data = &mg01_params, },
	{},
};
MODULE_DEVICE_TABLE(of, jp07_codec_of_match);

static int jp07_codec_set_bias_level(struct snd_soc_component *component,
				     enum snd_soc_bias_level level)
{
	struct jp07_codec_data *priv = snd_soc_component_get_drvdata(component);
	int ret;

	dev_info(component->dev, "%s: %u -> %u; mute=%u\n", __func__,
		 snd_soc_component_get_bias_level(component), level,
		 gpiod_get_value_cansleep(priv->mute_gpio));

	switch (level) {
	case SND_SOC_BIAS_OFF:
		gpiod_set_value_cansleep(priv->mute_gpio, 1);
		clk_disable_unprepare(priv->clk);

		if (!priv->params->always_enabled) {
			msleep(priv->params->reset_delay_ms);
			gpiod_set_value_cansleep(priv->reset_gpio, 1);
			msleep(priv->params->reset_delay_ms);
			gpiod_set_value_cansleep(priv->enable_gpio, 0);
			msleep(priv->params->enable_delay_ms);
		}
		break;

	case SND_SOC_BIAS_STANDBY:
		if (snd_soc_component_get_bias_level(component) == SND_SOC_BIAS_OFF) {
			if (!priv->params->always_enabled) {
				gpiod_set_value_cansleep(priv->enable_gpio, 1);
				msleep(priv->params->enable_delay_ms);
				gpiod_set_value_cansleep(priv->reset_gpio, 0);
				msleep(priv->params->reset_delay_ms);
			}

			ret = clk_prepare_enable(priv->clk);
			if (ret) {
				dev_err(component->dev,
					"Failed to enable clock\n");
				return ret;
			}

			if (priv->params->standby_unmute)
				gpiod_set_value_cansleep(priv->mute_gpio, 0);
		} else if (!priv->params->standby_unmute) {
			gpiod_set_value_cansleep(priv->mute_gpio, 1);
		}
		break;

	case SND_SOC_BIAS_PREPARE:
		if (snd_soc_component_get_bias_level(component) == SND_SOC_BIAS_STANDBY) {
			if (priv->params->prepare_unmute)
				gpiod_set_value_cansleep(priv->mute_gpio, 0);
		}
		break;

	case SND_SOC_BIAS_ON:
		break;
	}

	return 0;
}

static const struct snd_soc_dapm_widget jp07_codec_widgets[] = {
	SND_SOC_DAPM_AIF_IN("JP07 PLAYBACK", "Playback", 0,
			     SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_OUTPUT("OUT"),
	SND_SOC_DAPM_AIF_OUT("JP07 CAPTURE", "Capture", 0,
			     SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_INPUT("IN"),
};

static const struct snd_soc_dapm_route jp07_codec_routes[] = {
	{ "OUT", NULL, "JP07 PLAYBACK" },
	{ "JP07 CAPTURE", NULL, "IN" },
};

static const struct snd_soc_component_driver jp07_codec_component_driver = {
	.set_bias_level = jp07_codec_set_bias_level,
	.dapm_widgets = jp07_codec_widgets,
	.num_dapm_widgets = ARRAY_SIZE(jp07_codec_widgets),
	.dapm_routes = jp07_codec_routes,
	.num_dapm_routes = ARRAY_SIZE(jp07_codec_routes),
	.idle_bias_on = 1,
	.use_pmdown_time = 1,
	.endianness = 1,
	.non_legacy_dai_naming = 1,
};

static int jp07_codec_mute(struct snd_soc_dai *dai, int mute, int direction)
{
	struct jp07_codec_data *priv = snd_soc_dai_get_drvdata(dai);

	dev_dbg(dai->dev, "%s: %d\n", __func__, mute);

	if (!priv->params->prepare_unmute && !priv->params->standby_unmute)
		gpiod_set_value_cansleep(priv->mute_gpio, mute);
	return 0;
}

static int jp07_codec_hw_params(struct snd_pcm_substream *substream,
				struct snd_pcm_hw_params *params,
				struct snd_soc_dai *dai)
{
	struct jp07_codec_data *priv = snd_soc_dai_get_drvdata(dai);
	unsigned int rate = params_rate(params);

	dev_dbg(dai->dev, "%s: rate=%u, channels=%u\n", __func__,
		rate, params_channels(params));

	priv->current_rate = params_rate(params);
	priv->current_channels = params_channels(params);
	return 0;
}

static const struct snd_soc_dai_ops jp07_codec_dai_ops = {
	.mute_stream = jp07_codec_mute,
	.hw_params = jp07_codec_hw_params,
	.no_capture_mute = 1,
};

static int jp07_codec_probe(struct platform_device *pdev)
{
	struct jp07_codec_data *priv;
	struct device *dev = &pdev->dev;
	const struct of_device_id *match;
	struct snd_soc_pcm_stream *playback;
	int ret = 0;

	match = of_match_device(jp07_codec_of_match, dev);
	if (!match)
		return -EINVAL;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dai.name = match->compatible;
	priv->dai.ops = &jp07_codec_dai_ops;
	priv->dai.symmetric_rate = 1;
	priv->params = match->data;

	if (WARN_ON(!priv->params))
		return -EINVAL;

	playback = &priv->dai.playback;
	playback->stream_name = devm_kstrdup(dev, "Playback", GFP_KERNEL);
	if (!playback->stream_name)
		return -ENOMEM;
	playback->formats = SNDRV_PCM_FMTBIT_S16_LE |
			    SNDRV_PCM_FMTBIT_S24_LE |
			    SNDRV_PCM_FMTBIT_S32_LE;
	playback->rates = priv->params->rates;
	playback->channels_min = 2;
	playback->channels_max = priv->params->playback_channels_max;

	if (priv->params->capture_enabled) {
		struct snd_soc_pcm_stream *capture = &priv->dai.capture;

		capture->stream_name = devm_kstrdup(dev, "Capture", GFP_KERNEL);
		if (!capture->stream_name)
			return -ENOMEM;
		capture->formats = SNDRV_PCM_FMTBIT_S16_LE |
				   SNDRV_PCM_FMTBIT_S24_LE |
				   SNDRV_PCM_FMTBIT_S32_LE;
		capture->rates = priv->params->rates;
		capture->channels_min = 2;
		capture->channels_max = 2;
	}

	priv->clk = devm_clk_get(dev, NULL);
	if (IS_ERR(priv->clk)) {
		if (PTR_ERR(priv->clk) != -ENOENT) {
			dev_err(dev, "Failed to get codec clock\n");
			ret = PTR_ERR(priv->clk);
			goto done;
		}

		priv->clk = NULL;
	}

	priv->mute_gpio = devm_gpiod_get_optional(dev, "mute", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->mute_gpio)) {
		if (PTR_ERR(priv->mute_gpio) == -ENODEV)
			priv->mute_gpio = NULL;
		else
			return PTR_ERR(priv->mute_gpio);
	}

	/*
	 * In case the Hi-Z state does not have the following lines asserted,
	 * add a small delay after asserting digital mute.
	 */
	msleep(10);

	priv->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->reset_gpio)) {
		if (PTR_ERR(priv->reset_gpio) == -ENODEV)
			priv->reset_gpio = NULL;
		else
			return PTR_ERR(priv->reset_gpio);
	}

	priv->enable_gpio = devm_gpiod_get_optional(dev, "enable", GPIOD_OUT_LOW);
	if (IS_ERR(priv->enable_gpio)) {
		if (PTR_ERR(priv->enable_gpio) == -ENODEV)
			priv->enable_gpio = NULL;
		else
			return PTR_ERR(priv->enable_gpio);
	}

	if (priv->params->always_enabled) {
		gpiod_set_value_cansleep(priv->reset_gpio, 0);
		msleep(priv->params->reset_delay_ms);
		gpiod_set_value_cansleep(priv->enable_gpio, 1);
		msleep(priv->params->enable_delay_ms);
	}

done:
	if (ret)
		return ret;

	dev_set_drvdata(dev, priv);
	return devm_snd_soc_register_component(dev,
					       &jp07_codec_component_driver,
					       &priv->dai, 1);
}

static int jp07_codec_remove(struct platform_device *pdev)
{
	struct jp07_codec_data *priv = platform_get_drvdata(pdev);

	if (priv->params->always_enabled) {
		msleep(priv->params->enable_delay_ms);
		gpiod_set_value_cansleep(priv->enable_gpio, 0);
		msleep(priv->params->reset_delay_ms);
		gpiod_set_value_cansleep(priv->reset_gpio, 1);
	}
	return 0;
}

static void jp07_codec_shutdown(struct platform_device *pdev)
{
	struct jp07_codec_data *priv = platform_get_drvdata(pdev);

	/*
	 * Make sure that the timings are obeyed when the system powers off.
	 * Instead of trying to be clever, we just write the correct state
	 * with the necessary delays.
	 */
	gpiod_set_value_cansleep(priv->mute_gpio, 1);
	if (priv->params->always_enabled) {
		msleep(priv->params->enable_delay_ms);
		gpiod_set_value_cansleep(priv->enable_gpio, 0);
		msleep(priv->params->reset_delay_ms);
		gpiod_set_value_cansleep(priv->reset_gpio, 1);
		msleep(priv->params->reset_delay_ms);
	} else {
		/*
		 * In this case jp07_codec_set_bias_level() will safely
		 * shutdown the codec and this is called via the ASoC
		 * subsystem shutdown hook.
		 */
	}
}

static struct platform_driver jp07_codec_driver = {
	.driver = {
		.name = "jp07-codec",
		.of_match_table = jp07_codec_of_match,
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe = jp07_codec_probe,
	.remove = jp07_codec_remove,
	.shutdown = jp07_codec_shutdown,
};
module_platform_driver(jp07_codec_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("InMusic JP07 ASoC codec driver");
MODULE_LICENSE("GPL v2");
