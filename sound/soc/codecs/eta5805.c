// SPDX-License-Identifier: GPL-2.0
//
// Driver for the ETA5805 Audio Amplifier

#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>

#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/tlv.h>

#define ETA5805_PAGE(x)		((x) >> 8)
#define ETA5805_REG(x)		((x) & 0xff)

#define ETA5805_PAGE_REGISTER		0x00
#define ETA5805_AMP_CTRL1       	0x01
#define ETA5805_AMP_CTRL2       	0x02
#define ETA5805_AMP_CTRL3       	0x03
#define ETA5805_STATE_CTRL      	0x04
#define ETA5805_PROCESSING_CTRL1        0x05
#define ETA5805_PROCESSING_CTRL2        0x06
#define ETA5805_I2S_DATA_FORMAT1        0x07
#define ETA5805_I2S_DATA_FORMAT2        0x08
#define ETA5805_I2S_DATA_FORMAT3        0x09
#define ETA5805_GPIO1_CTRL      	0x0a
#define ETA5805_GPIO2_CTRL      	0x0b
#define ETA5805_GPIO1_FAULT_SEL 	0x0c
#define ETA5805_GPIO2_FAULT_SEL 	0x0d
#define ETA5805_SS_CTRL 		0x0e
#define ETA5805_VOLUME_CTRL_L   	0x0f
#define ETA5805_VOLUME_CTRL_R   	0x10
#define ETA5805_MISC_CTRL       	0x11
#define ETA5805_I2S_CLK_FORMAT_RPT1     0x12
#define ETA5805_I2S_CLK_FORMAT_RPT2     0x13
#define ETA5805_DIEID_RPT       	0x15
#define ETA5805_STATE_RPT       	0x16
#define ETA5805_FAULT_RPT1      	0x17
#define ETA5805_FAULT_RPT2      	0x18
#define ETA5805_FAULT_RPT3      	0x19
#define ETA5805_XOR_CHECKSUM    	0x7e
#define ETA5805_CRC_CHECKSUM    	0x7f

#define ETA5805_DSP_VOLUME_L		0x047c
#define ETA5805_DSP_VOLUME_R		0x0480


static const struct reg_default eta5805_reg_defaults[] = {
	{ ETA5805_AMP_CTRL1, 0x00 },
	{ ETA5805_AMP_CTRL2, 0x00 },
	{ ETA5805_AMP_CTRL3, 0x00 },
	{ ETA5805_STATE_CTRL, 0x00 },
	{ ETA5805_PROCESSING_CTRL1, 0x12 },
	{ ETA5805_PROCESSING_CTRL2, 0xf0 },
	{ ETA5805_I2S_DATA_FORMAT1, 0x02 },
	{ ETA5805_I2S_DATA_FORMAT2, 0x00 },
	{ ETA5805_I2S_DATA_FORMAT3, 0x00 },
	{ ETA5805_GPIO1_CTRL, 0x29 },
	{ ETA5805_GPIO2_CTRL, 0x2b },
	{ ETA5805_GPIO1_FAULT_SEL, 0xff },
	{ ETA5805_GPIO2_FAULT_SEL, 0xff },
	{ ETA5805_SS_CTRL, 0x00 },
	{ ETA5805_VOLUME_CTRL_L, 0xd0 },
	{ ETA5805_VOLUME_CTRL_R, 0xd0 },
	{ ETA5805_MISC_CTRL, 0x03 },

	{ ETA5805_DSP_VOLUME_L + 0, 0x00 },
	{ ETA5805_DSP_VOLUME_L + 1, 0x80 },
	{ ETA5805_DSP_VOLUME_L + 2, 0x00 },
	{ ETA5805_DSP_VOLUME_L + 3, 0x00 },

	{ ETA5805_DSP_VOLUME_R + 0, 0x00 },
	{ ETA5805_DSP_VOLUME_R + 1, 0x80 },
	{ ETA5805_DSP_VOLUME_R + 2, 0x00 },
	{ ETA5805_DSP_VOLUME_R + 3, 0x00 },
};

struct eta5805 {
	struct i2c_client *client;
	struct regmap *regmap;

	struct gpio_desc *pdn_gpio;

	const struct reg_sequence *cfg_regs;
	size_t cfg_len;
};

static int eta5805_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct snd_soc_component *component = dai->component;
	int data_format;

	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_I2S:
		data_format = 0;
		break;
	case SND_SOC_DAIFMT_RIGHT_J:
		data_format = 2;
		break;
	case SND_SOC_DAIFMT_LEFT_J:
		data_format = 3;
		break;
	default:
		return -EINVAL;
	}

	snd_soc_component_update_bits(component, ETA5805_I2S_DATA_FORMAT1,
				      0x30, data_format << 4);

	return 0;
}

static int eta5805_hw_params(struct snd_pcm_substream *substream,
			     struct snd_pcm_hw_params *params,
			     struct snd_soc_dai *dai)
{
	struct snd_soc_component *component = dai->component;
	int mode_44k, word_length;

	switch (params_rate(params)) {
	case 44100:
	case 88200:
	case 176400:
		mode_44k = 3;
		break;
	case 48000:
	case 96000:
	case 192000:
		mode_44k = 0;
		break;
	default:
		return -EINVAL;
	}

	switch (params_width(params)) {
	case 16:
		word_length = 0;
		break;
	case 20:
		word_length = 1;
		break;
	case 24:
		word_length = 2;
		break;
	case 32:
		word_length = 3;
		break;
	default:
		return -EINVAL;
	}

	snd_soc_component_update_bits(component, ETA5805_I2S_DATA_FORMAT1,
				      0xc0, mode_44k << 6);

	return 0;
}

static const struct reg_sequence eta5805_reg_init[] = {
	{ ETA5805_PAGE_REGISTER, 0x00 },
	{ ETA5805_STATE_CTRL, 0x0e },
	{ ETA5805_PROCESSING_CTRL1, 0xca },
	{ ETA5805_PROCESSING_CTRL2, 0x00 },
	{ ETA5805_GPIO1_CTRL, 0x29 },
	{ ETA5805_GPIO2_CTRL, 0x2b },
	{ ETA5805_GPIO1_FAULT_SEL, 0x00 },
	{ ETA5805_GPIO2_FAULT_SEL, 0x00 },
	{ ETA5805_SS_CTRL, 0x00 },

	{ ETA5805_PAGE_REGISTER, 0x00 },
	{ ETA5805_STATE_CTRL, 0x00 },
	{ 0xfc, 0x86 },
	{ 0xfd, 0x25 },
	{ 0xfe, 0x15 },
	{ 0x0102, 0x20 },
	{ ETA5805_PAGE_REGISTER, 0x00 },
};

static int eta5805_dsp_setup(struct eta5805 *eta5805)
{
	int ret;

	gpiod_set_value_cansleep(eta5805->pdn_gpio, 0);
	usleep_range(5000, 10000);

	regcache_mark_dirty(eta5805->regmap);
	regcache_cache_only(eta5805->regmap, false);

	ret = regmap_multi_reg_write_bypassed(eta5805->regmap, eta5805_reg_init,
					      ARRAY_SIZE(eta5805_reg_init));
	if (ret) {
		dev_err(&eta5805->client->dev,
			"Failed to write init sequence: %d\n", ret);
		return ret;
	}

	usleep_range(10000, 20000);

	ret = regmap_multi_reg_write_bypassed(eta5805->regmap,
					      eta5805->cfg_regs,
					      eta5805->cfg_len);
	if (ret) {
		dev_err(&eta5805->client->dev,
			"Failed to write configuration sequence: %d\n", ret);
		return ret;
	}

	ret = regcache_sync(eta5805->regmap);
	if (ret)
		return ret;

	return 0;
}

static int eta5805_dsp_disable(struct eta5805 *eta5805)
{
	regcache_cache_only(eta5805->regmap, true);
	gpiod_set_value_cansleep(eta5805->pdn_gpio, 1);

	return 0;
}

static int eta5805_supply_event(struct snd_soc_dapm_widget *w,
				struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	struct eta5805 *eta5805 = snd_soc_component_get_drvdata(component);
	int ret;

	if (SND_SOC_DAPM_EVENT_ON(event))
		ret = eta5805_dsp_setup(eta5805);
	else
		ret = eta5805_dsp_disable(eta5805);

	return ret;
}

static int eta5805_dsp_vol_info(struct snd_kcontrol *kcontrol,
				struct snd_ctl_elem_info *uinfo)
{
	uinfo->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	uinfo->count = 2;
	uinfo->value.integer.min = 0;
	uinfo->value.integer.max = 0x7fffffff;

	return 0;
}

static int eta5805_dsp_vol_get(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct eta5805 *eta5805 = snd_soc_component_get_drvdata(component);
	__be32 volume[2];
	int ret;

	/* Registers are defined as 1 bytes, so sizeof gives num of registers. */
	ret = regmap_bulk_read(eta5805->regmap, ETA5805_DSP_VOLUME_L,
			       &volume, sizeof(volume));
	if (ret)
		return ret;

	ucontrol->value.integer.value[0] = be32_to_cpu(volume[0]);
	ucontrol->value.integer.value[1] = be32_to_cpu(volume[1]);

	return 0;
}

static int eta5805_dsp_vol_put(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct eta5805 *eta5805 = snd_soc_component_get_drvdata(component);
	__be32 volume[2], prev[2];
	int ret;

	volume[0] = cpu_to_be32(ucontrol->value.integer.value[0]);
	volume[1] = cpu_to_be32(ucontrol->value.integer.value[1]);

	ret = regmap_bulk_read(eta5805->regmap, ETA5805_DSP_VOLUME_L,
			       &prev, sizeof(prev));
	if (ret)
		return ret;

	/* Registers are defined as 1 bytes, so sizeof gives num of registers. */
	ret = regmap_bulk_write(eta5805->regmap, ETA5805_DSP_VOLUME_L,
				&volume, sizeof(volume));
	if (ret)
		return ret;

	return !!memcmp(volume, prev, sizeof(prev));
}

static bool eta5805_writeable_reg(struct device *dev, unsigned int reg)
{
	/* All read-only registers are in page 0. */
	if (ETA5805_PAGE(reg) != 0)
		return true;

	switch (reg) {
	case ETA5805_I2S_CLK_FORMAT_RPT1:
	case ETA5805_I2S_CLK_FORMAT_RPT2:
	case ETA5805_DIEID_RPT:
	case ETA5805_STATE_RPT:
	case ETA5805_FAULT_RPT1:
	case ETA5805_FAULT_RPT2:
	case ETA5805_FAULT_RPT3:
	case ETA5805_XOR_CHECKSUM:
	case ETA5805_CRC_CHECKSUM:
		return false;
	default:
		return true;
	}
}

static bool eta5805_volatile_reg(struct device *dev, unsigned int reg)
{
	/* All volatile registers are in page 0. */
	if (ETA5805_PAGE(reg) != 0)
		return false;

	switch (reg) {
	case ETA5805_I2S_CLK_FORMAT_RPT1:
	case ETA5805_I2S_CLK_FORMAT_RPT2:
	case ETA5805_STATE_RPT:
	case ETA5805_FAULT_RPT1:
	case ETA5805_FAULT_RPT2:
	case ETA5805_FAULT_RPT3:
	case ETA5805_XOR_CHECKSUM:
	case ETA5805_CRC_CHECKSUM:
		return true;
	default:
		return false;
	}
}

/* Digital volume is from -104dB to +24dB in 0.5dB steps. */
static const DECLARE_TLV_DB_SCALE(eta5805_volume_tlv, -10400, 50, 0);

/*
 * Analog gain is from -15.5dB (register value 0x1f) to 0dB (register value 0)
 * in 0.5dB steps.
 */
static const DECLARE_TLV_DB_SCALE(eta5805_again_tlv, -1550, 50, 0);

/* DSP volume control is linear from -110dB to +48dB. */
static const DECLARE_TLV_DB_LINEAR(eta5805_dsp_volume_tlv, TLV_DB_GAIN_MUTE, 4800);

static const struct snd_kcontrol_new eta5805_snd_controls[] = {
	SOC_DOUBLE_R_TLV("Master Playback Volume",
			 ETA5805_VOLUME_CTRL_L, ETA5805_VOLUME_CTRL_R,
			 0, 0xff, 0, eta5805_volume_tlv),
	SOC_DOUBLE("Master Playback Switch", ETA5805_STATE_CTRL, 3, 2, 1, 1),

	SOC_SINGLE_TLV("Analog Gain", ETA5805_AMP_CTRL2, 0, 0x1f, 1,
		       eta5805_again_tlv),

	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "DSP Volume",
		.access = SNDRV_CTL_ELEM_ACCESS_TLV_READ |
			  SNDRV_CTL_ELEM_ACCESS_READWRITE,
		.tlv.p = eta5805_dsp_volume_tlv,
		.info = eta5805_dsp_vol_info,
		.get = eta5805_dsp_vol_get,
		.put = eta5805_dsp_vol_put,
	},
};

static const struct snd_soc_dapm_widget eta5805_dapm_widgets[] = {
	/* Regulators */
	SND_SOC_DAPM_REGULATOR_SUPPLY("dvdd", 6, 0),
	SND_SOC_DAPM_REGULATOR_SUPPLY("pvdd", 6, 0),

	/* Clocks */
	SND_SOC_DAPM_CLOCK_SUPPLY("bclk"),
	SND_SOC_DAPM_CLOCK_SUPPLY("fsync"),

	/* Supply */
	SND_SOC_DAPM_SUPPLY("Supply", SND_SOC_NOPM, 0, 0, eta5805_supply_event,
			    SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),

	/* DAC */
	SND_SOC_DAPM_AIF_IN("DAC IN", "ETA5805 Playback", 0, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_DAC("DAC", NULL, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_OUTPUT("OUT"),
};

static const struct snd_soc_dapm_route eta5805_dapm_routes[] = {
	{ "Supply", NULL, "dvdd" },
	{ "Supply", NULL, "pvdd" },
	{ "Supply", NULL, "bclk" },
	{ "Supply", NULL, "fsync" },

	{ "DAC", NULL, "Supply" },
	{ "DAC", NULL, "DAC IN" },

	{ "OUT", NULL, "DAC" },
};

static const struct snd_soc_component_driver eta5805_component_driver = {
	.name = "eta5805",
	.controls = eta5805_snd_controls,
	.num_controls = ARRAY_SIZE(eta5805_snd_controls),
	.dapm_widgets = eta5805_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(eta5805_dapm_widgets),
	.dapm_routes = eta5805_dapm_routes,
	.num_dapm_routes = ARRAY_SIZE(eta5805_dapm_routes),
	.endianness = 1,
};

static const struct snd_soc_dai_ops eta5805_dai_ops = {
	.set_fmt = eta5805_set_fmt,
	.hw_params = eta5805_hw_params,
};

static struct snd_soc_dai_driver eta5805_dai = {
	.name = "eta5805",
	.playback = {
		.stream_name = "ETA5805 Playback",
		.channels_min = 2,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_44100 |
			 SNDRV_PCM_RATE_48000 |
			 SNDRV_PCM_RATE_88200 |
			 SNDRV_PCM_RATE_96000 |
			 SNDRV_PCM_RATE_176400 |
			 SNDRV_PCM_RATE_192000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE |
			   SNDRV_PCM_FMTBIT_S20_LE |
			   SNDRV_PCM_FMTBIT_S20_3LE |
			   SNDRV_PCM_FMTBIT_S24_3LE |
			   SNDRV_PCM_FMTBIT_S24_LE |
			   SNDRV_PCM_FMTBIT_S32_LE,
	},
	.ops = &eta5805_dai_ops,
};

static const struct regmap_range_cfg eta5805_page_range = {
	.name = "Pages",
	.range_min = 0,
	.range_max = 0xffff,
	.selector_reg = ETA5805_PAGE_REGISTER,
	.selector_mask = 0xff,
	.selector_shift = 0,
	.window_start = 0,
	.window_len = 256,
};

static const struct regmap_config eta5805_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,

	.writeable_reg = eta5805_writeable_reg,
	.volatile_reg = eta5805_volatile_reg,

	.ranges = &eta5805_page_range,
	.num_ranges = 1,

	.max_register = 0xffff,
	.reg_defaults = eta5805_reg_defaults,
	.num_reg_defaults = ARRAY_SIZE(eta5805_reg_defaults),
	.cache_type = REGCACHE_RBTREE,

	.use_single_read = true,
	.use_single_write = true,
};

static int eta5805_load_firmware(struct eta5805 *eta5805,
				 const char *config_name)
{
	struct device *dev = &eta5805->client->dev;
	struct reg_sequence *cfg_regs;
	const struct firmware *fw;
	char *firmware_name;
	const u8 *data;
	u8 page = 0;
	size_t i;
	int ret;

	/*
	 * The firmware file is the binary contents of the m_reg_tab table
	 * from the .c file generated by ETA's configuration utility.
	 */
	firmware_name = kasprintf(GFP_KERNEL, "eta5805-dsp-%s.bin", config_name);
	if (!firmware_name)
		return -ENOMEM;

	ret = request_firmware(&fw, firmware_name, dev);
	kfree(firmware_name);

	if (ret)
		return ret;

	if (fw->size < 2 || fw->size & 1) {
		dev_err(&eta5805->client->dev, "invalid firmware: bad size");
		ret = -EINVAL;
		goto err_firmware;
	}

	cfg_regs = devm_kcalloc(dev, fw->size >> 1, sizeof(*cfg_regs),
				GFP_KERNEL);
	if (!cfg_regs) {
		ret = -ENOMEM;
		goto err_firmware;
	}

	data = fw->data;
	eta5805->cfg_len = 0;
	eta5805->cfg_regs = cfg_regs;

	for (i = 0; i < fw->size; i += 2) {
		if (data[i] == ETA5805_PAGE_REGISTER) {
			page = data[i + 1];
			continue;
		}

		cfg_regs[eta5805->cfg_len].reg = (page << 8) | data[i];
		cfg_regs[eta5805->cfg_len].def = data[i + 1];
		eta5805->cfg_len++;
	}

	return 0;

err_firmware:
	release_firmware(fw);
	return ret;
}

static int eta5805_i2c_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct eta5805 *eta5805;
	const char *config_name;
	int ret;

	eta5805 = devm_kzalloc(dev, sizeof(*eta5805), GFP_KERNEL);
	if (!eta5805)
		return -ENOMEM;

	eta5805->client = client;

	eta5805->regmap = devm_regmap_init_i2c(client, &eta5805_regmap_config);
	if (IS_ERR(eta5805->regmap))
		return dev_err_probe(dev, PTR_ERR(eta5805->regmap),
				     "failed to allocate register map");

	regcache_cache_only(eta5805->regmap, true);

	eta5805->pdn_gpio = devm_gpiod_get(dev, "pdn", GPIOD_OUT_HIGH);
	if (IS_ERR(eta5805->pdn_gpio))
		return dev_err_probe(dev, PTR_ERR(eta5805->pdn_gpio),
				     "failed to get PDN gpio");

	if (device_property_read_string(dev, "eta,dsp-config-name", &config_name))
		config_name = "default";

	ret = eta5805_load_firmware(eta5805, config_name);
	if (ret)
		return ret;

	i2c_set_clientdata(client, eta5805);

	return devm_snd_soc_register_component(dev, &eta5805_component_driver,
					       &eta5805_dai, 1);
}

static const struct i2c_device_id eta5805_i2c_id[] = {
	{ "eta5805", },
	{}
};

#if IS_ENABLED(CONFIG_OF)
static const struct of_device_id eta5805_of_match[] = {
	{ .compatible = "eta,eta5805", },
	{}
};
MODULE_DEVICE_TABLE(of, eta5805_of_match);
#endif

static struct i2c_driver eta5805_i2c_driver = {
	.probe		= eta5805_i2c_probe,
	.id_table	= eta5805_i2c_id,
	.driver		= {
		.name		= "eta5805",
		.of_match_table	= of_match_ptr(eta5805_of_match),
	},
};

module_i2c_driver(eta5805_i2c_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("ETA5805 Audio Amplifier Driver");
MODULE_LICENSE("GPL v2");
