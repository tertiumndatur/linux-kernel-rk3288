// SPDX-License-Identifier: GPL-2.0-only
/*
 * ALSA SoC Texas Instruments TAS5805M audio amplifier driver
 *
 * Copyright (C) InMusic Brands Ltd.
 */

#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>

#include <sound/soc.h>
#include <sound/tlv.h>

#include "tas5805m.h"

#define TAS5805M_NUM_SUPPLIES	2
static const char *tas5805m_supply_names[TAS5805M_NUM_SUPPLIES] = {
	"dvdd",
	"pvdd",
};

static const struct reg_default tas5805m_reg_defaults[] = {
	/* Control Registers */
	{ TAS5805M_DEVICE_CTRL_1, 0x00 },
	{ TAS5805M_DEVICE_CTRL_2, 0x10 },
	{ TAS5805M_I2C_PAGE_AUTO_INC, 0x00 },
	{ TAS5805M_SIG_CH_CTRL, 0x00 },
	{ TAS5805M_CLOCK_DET_CTRL, 0x00 },
	{ TAS5805M_SDOUT_SEL, 0x00 },
	{ TAS5805M_I2S_CTRL, 0x00 },
	{ TAS5805M_SAP_CTRL1, 0x02 },
	{ TAS5805M_SAP_CTRL2, 0x00 },
	{ TAS5805M_SAP_CTRL3, 0x11 },
	{ TAS5805M_DIG_VOL_CTRL, 0x30 },
	{ TAS5805M_DIG_VOL_CTRL2, 0x33 },
	{ TAS5805M_DIG_VOL_CTRL3, 0x30 },
	{ TAS5805M_AUTO_MUTE_CTRL, 0x07 },
	{ TAS5805M_AUTO_MUTE_TIME, 0x00 },
	{ TAS5805M_ANA_CTRL, 0x00 },
	{ TAS5805M_AGAIN, 0x00 },
	{ TAS5805M_BQ_WR_CTRL1, 0x00 },
	{ TAS5805M_DAC_CTRL, 0xf8 },
	{ TAS5805M_ADR_PIN_CTRL, 0x00 },
	{ TAS5805M_ADR_PIN_CONFIG, 0x00 },
	{ TAS5805M_DSP_MISC, 0x00 },
	{ TAS5805M_PHASE_CTRL, 0x00 },
	{ TAS5805M_SS_CTRL0, 0x00 },
	{ TAS5805M_SS_CTRL1, 0x00 },
	{ TAS5805M_SS_CTRL2, 0x50 },
	{ TAS5805M_SS_CTRL3, 0x11 },
	{ TAS5805M_SS_CTRL4, 0x24 },
	{ TAS5805M_PIN_CONTROL1, 0x00 },
	{ TAS5805M_PIN_CONTROL2, 0x38 },
	{ TAS5805M_MISC_CONTROL, 0x00 },

	/* Input Mixer */
	{ TAS5805M_REG(0x8c, 0x29, 0x18), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x29, 0x1c), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x29, 0x20), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x29, 0x24), 0x00800000 },

	/* Volume Control */
	{ TAS5805M_REG(0x8c, 0x2a, 0x24), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2a, 0x28), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2a, 0x30), 0x02000000 },

	/* DRC */
	{ TAS5805M_REG(0x8c, 0x2b, 0x34), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x38), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x3c), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x40), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x44), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x48), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x4c), 0xf9dabc21 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x50), 0xfc588b89 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x54), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2b, 0x58), 0x00000000 },

	/* Level Meter */
	{ TAS5805M_REG(0x8c, 0x2c, 0x0c), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x10), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x14), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x18), 0x00000000 },

	/* Output Crossbar */
	{ TAS5805M_REG(0x8c, 0x2c, 0x1c), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x20), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x24), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x28), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x2c), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x30), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x34), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x38), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x40), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x44), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x48), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x4c), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x54), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x58), 0x00000000 },

	/* AGL */
	{ TAS5805M_REG(0x8c, 0x2c, 0x5c), 0x00057620 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x60), 0x00369d00 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x64), 0x02ffffff },
	{ TAS5805M_REG(0x8c, 0x2c, 0x68), 0x40000000 },
	{ TAS5805M_REG(0x8c, 0x2c, 0x6c), 0x40000000 },

	/* Thermal Foldback */
	{ TAS5805M_REG(0x8c, 0x2c, 0x74), 0x00800000 },

	/* PVDD */
	{ TAS5805M_REG(0x8c, 0x2d, 0x08), 0x00000064 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x0c), 0x00000000 },

	/* AGL */
	{ TAS5805M_REG(0x8c, 0x2d, 0x18), 0x40000000 },

	/* Level Meter */
	{ TAS5805M_REG(0x8c, 0x2d, 0x1c), 0x02000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x20), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x24), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x28), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x2c), 0x00800000 },

	/* DRC */
	{ TAS5805M_REG(0x8c, 0x2d, 0x30), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x34), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x38), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x3c), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x40), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x44), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x48), 0xf9dabc21 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x4c), 0xfc588b89 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x50), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x54), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x58), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x5c), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x60), 0x52d548c4 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x64), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x68), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x6c), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x70), 0xf9dabc21 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x74), 0xfc588b89 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x78), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2d, 0x7c), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2e, 0x08), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2e, 0x0c), 0x00000000 },
	{ TAS5805M_REG(0x8c, 0x2e, 0x10), 0x00000000 },

	/* FS Clipper */
	{ TAS5805M_REG(0x8c, 0x2e, 0x18), 0x00800000 },
	{ TAS5805M_REG(0x8c, 0x2e, 0x1c), 0x40000000 },
	{ TAS5805M_REG(0x8c, 0x2e, 0x20), 0x40000000 },

	/* Thermal Foldback */
	{ TAS5805M_REG(0x8c, 0x2e, 0x24), 0x20000000 },
};

enum {
	TAS5805M_EQ_LEFT_BIQUAD1,
	TAS5805M_EQ_LEFT_BIQUAD2,
	TAS5805M_EQ_LEFT_BIQUAD3,
	TAS5805M_EQ_LEFT_BIQUAD4,
	TAS5805M_EQ_LEFT_BIQUAD5,
	TAS5805M_EQ_LEFT_BIQUAD6,
	TAS5805M_EQ_LEFT_BIQUAD7,
	TAS5805M_EQ_LEFT_BIQUAD8,
	TAS5805M_EQ_LEFT_BIQUAD9,
	TAS5805M_EQ_LEFT_BIQUAD10,
	TAS5805M_EQ_LEFT_BIQUAD11,
	TAS5805M_EQ_LEFT_BIQUAD12,
	TAS5805M_EQ_LEFT_BIQUAD13,
	TAS5805M_EQ_LEFT_BIQUAD14,
	TAS5805M_EQ_LEFT_BIQUAD15,

	TAS5805M_EQ_RIGHT_BIQUAD1,
	TAS5805M_EQ_RIGHT_BIQUAD2,
	TAS5805M_EQ_RIGHT_BIQUAD3,
	TAS5805M_EQ_RIGHT_BIQUAD4,
	TAS5805M_EQ_RIGHT_BIQUAD5,
	TAS5805M_EQ_RIGHT_BIQUAD6,
	TAS5805M_EQ_RIGHT_BIQUAD7,
	TAS5805M_EQ_RIGHT_BIQUAD8,
	TAS5805M_EQ_RIGHT_BIQUAD9,
	TAS5805M_EQ_RIGHT_BIQUAD10,
	TAS5805M_EQ_RIGHT_BIQUAD11,
	TAS5805M_EQ_RIGHT_BIQUAD12,
	TAS5805M_EQ_RIGHT_BIQUAD13,
	TAS5805M_EQ_RIGHT_BIQUAD14,
	TAS5805M_EQ_RIGHT_BIQUAD15,

	TAS5805M_DRC_LOW_BQ1,
	TAS5805M_DRC_LOW_BQ2,
	TAS5805M_DRC_MID_BQ1,
	TAS5805M_DRC_MID_BQ2,
	TAS5805M_DRC_HIGH_BQ1,
	TAS5805M_DRC_HIGH_BQ2,

	TAS5805M_DRC_MID_BQ3,
	TAS5805M_DRC_MID_BQ4,

	TAS5805M_AMP_EQ_BQ1_LEFT,
	TAS5805M_AMP_EQ_BQ1_RIGHT,
};

static const unsigned int tas5805m_biquad_addresses[] = {
	[TAS5805M_EQ_LEFT_BIQUAD1] = TAS5805M_REG(0xaa, 0x24, 0x18),
	[TAS5805M_EQ_LEFT_BIQUAD2] = TAS5805M_REG(0xaa, 0x24, 0x2c),
	[TAS5805M_EQ_LEFT_BIQUAD3] = TAS5805M_REG(0xaa, 0x24, 0x40),
	[TAS5805M_EQ_LEFT_BIQUAD4] = TAS5805M_REG(0xaa, 0x24, 0x54),
	[TAS5805M_EQ_LEFT_BIQUAD5] = TAS5805M_REG(0xaa, 0x24, 0x68),
	[TAS5805M_EQ_LEFT_BIQUAD6] = TAS5805M_REG(0xaa, 0x24, 0x7c),
	[TAS5805M_EQ_LEFT_BIQUAD7] = TAS5805M_REG(0xaa, 0x25, 0x18),
	[TAS5805M_EQ_LEFT_BIQUAD8] = TAS5805M_REG(0xaa, 0x25, 0x2c),
	[TAS5805M_EQ_LEFT_BIQUAD9] = TAS5805M_REG(0xaa, 0x25, 0x40),
	[TAS5805M_EQ_LEFT_BIQUAD10] = TAS5805M_REG(0xaa, 0x25, 0x54),
	[TAS5805M_EQ_LEFT_BIQUAD11] = TAS5805M_REG(0xaa, 0x25, 0x68),
	[TAS5805M_EQ_LEFT_BIQUAD12] = TAS5805M_REG(0xaa, 0x25, 0x7c),
	[TAS5805M_EQ_LEFT_BIQUAD13] = TAS5805M_REG(0xaa, 0x26, 0x18),
	[TAS5805M_EQ_LEFT_BIQUAD14] = TAS5805M_REG(0xaa, 0x26, 0x2c),
	[TAS5805M_EQ_LEFT_BIQUAD15] = TAS5805M_REG(0xaa, 0x26, 0x40),

	[TAS5805M_EQ_RIGHT_BIQUAD1] = TAS5805M_REG(0xaa, 0x26, 0x54),
	[TAS5805M_EQ_RIGHT_BIQUAD2] = TAS5805M_REG(0xaa, 0x26, 0x68),
	[TAS5805M_EQ_RIGHT_BIQUAD3] = TAS5805M_REG(0xaa, 0x26, 0x7c),
	[TAS5805M_EQ_RIGHT_BIQUAD4] = TAS5805M_REG(0xaa, 0x27, 0x18),
	[TAS5805M_EQ_RIGHT_BIQUAD5] = TAS5805M_REG(0xaa, 0x27, 0x2c),
	[TAS5805M_EQ_RIGHT_BIQUAD6] = TAS5805M_REG(0xaa, 0x27, 0x40),
	[TAS5805M_EQ_RIGHT_BIQUAD7] = TAS5805M_REG(0xaa, 0x27, 0x54),
	[TAS5805M_EQ_RIGHT_BIQUAD8] = TAS5805M_REG(0xaa, 0x27, 0x68),
	[TAS5805M_EQ_RIGHT_BIQUAD9] = TAS5805M_REG(0xaa, 0x27, 0x7c),
	[TAS5805M_EQ_RIGHT_BIQUAD10] = TAS5805M_REG(0xaa, 0x28, 0x18),
	[TAS5805M_EQ_RIGHT_BIQUAD11] = TAS5805M_REG(0xaa, 0x28, 0x2c),
	[TAS5805M_EQ_RIGHT_BIQUAD12] = TAS5805M_REG(0xaa, 0x28, 0x40),
	[TAS5805M_EQ_RIGHT_BIQUAD13] = TAS5805M_REG(0xaa, 0x28, 0x54),
	[TAS5805M_EQ_RIGHT_BIQUAD14] = TAS5805M_REG(0xaa, 0x28, 0x68),
	[TAS5805M_EQ_RIGHT_BIQUAD15] = TAS5805M_REG(0xaa, 0x28, 0x7c),

	[TAS5805M_DRC_LOW_BQ1] = TAS5805M_REG(0xaa, 0x2a, 0x34),
	[TAS5805M_DRC_LOW_BQ2] = TAS5805M_REG(0xaa, 0x2a, 0x48),
	[TAS5805M_DRC_MID_BQ1] = TAS5805M_REG(0xaa, 0x2a, 0x5c),
	[TAS5805M_DRC_MID_BQ2] = TAS5805M_REG(0xaa, 0x2a, 0x70),
	[TAS5805M_DRC_HIGH_BQ1] = TAS5805M_REG(0xaa, 0x2b, 0x0c),
	[TAS5805M_DRC_HIGH_BQ2] = TAS5805M_REG(0xaa, 0x2b, 0x20),

	[TAS5805M_DRC_MID_BQ3] = TAS5805M_REG(0xaa, 0x2e, 0x40),
	[TAS5805M_DRC_MID_BQ4] = TAS5805M_REG(0xaa, 0x2e, 0x54),

	[TAS5805M_AMP_EQ_BQ1_LEFT] = TAS5805M_REG(0xaa, 0x2e, 0x7c),
	[TAS5805M_AMP_EQ_BQ1_RIGHT] = TAS5805M_REG(0xaa, 0x2f, 0x1c),
};

struct tas5805m_biquad {
	u8 data[TAS5805M_BIQUAD_SIZE];
};

struct tas5805m_data {
	struct i2c_client *client;
	struct regmap *regmap;
	struct regulator_bulk_data supplies[TAS5805M_NUM_SUPPLIES];

	u8 current_book;
	u8 current_page;

	struct gpio_desc *pdn_gpio;
	int fault_irq;

	struct mutex supply_mutex;
	bool supply_on;
	struct tas5805m_biquad biquads[ARRAY_SIZE(tas5805m_biquad_addresses)];
};

static int tas5805m_register_size(unsigned int reg)
{
	/*
	 * All control registers in book 0 are 8-bit, those in the DSP RAM
	 * (all other books) are 32-bit *except* for the page and book
	 * control registers.
	 */
	if (TAS5805M_REG_BOOK(reg)) {
		switch (TAS5805M_REG_REG(reg)) {
		case TAS5805M_PAGE_CTRL:
		case TAS5805M_BOOK_CTRL:
			return 1;

		default:
			WARN_ON(TAS5805M_REG_REG(reg) & 3);
			return 4;
		}
	}

	return 1;
}

static int tas5805m_reg_write_direct(struct i2c_client *client,
				     unsigned int reg, unsigned int value,
				     unsigned int size)
{
	unsigned int i;
	u8 buf[5];
	int ret;

	BUG_ON(reg & ~0xff);
	buf[0] = reg;

	for (i = size; i >= 1; i--) {
		buf[i] = value;
		value >>= 8;
	}

	print_hex_dump_bytes("TAS5805M: ", DUMP_PREFIX_OFFSET, buf, size + 1);

	ret = i2c_master_send(client, buf, size + 1);
	if (ret < 0)
		return ret;
	else if (ret != (size + 1))
		return -EIO;

	return 0;
}

/*
 * Note that TAS5805M_RESET_CTRL and TAS5805M_FAULT_CLEAR technically aren't
 * readable, but if we don't mark them as readable then volatile doesn't
 * apply and the writes are cached and reapplied when we don't want them to
 * be.
 */

static bool tas5805m_writeable_reg(struct device *dev, unsigned int reg)
{
	/* Only control registers in book 0 can be read-only. */
	if (TAS5805M_REG_BOOK(reg))
		return true;

	switch (TAS5805M_REG_REG(reg)) {
	case TAS5805M_FS_MON:
	case TAS5805M_BCK_MON:
	case TAS5805M_CLKDET_STATUS:
	case TAS5805M_DIE_ID:
	case TAS5805M_POWER_STATE:
	case TAS5805M_AUTOMUTE_STATE:
	case TAS5805M_CHAN_FAULT:
	case TAS5805M_GLOBAL_FAULT1:
	case TAS5805M_GLOBAL_FAULT2:
	case TAS5805M_OT_WARNING:
		return false;

	default:
		return true;
	}
}

static bool tas5805m_volatile_reg(struct device *dev, unsigned int reg)
{
	/* Only control registers in book 0 can be volatile. */
	if (TAS5805M_REG_BOOK(reg))
		return false;

	switch (TAS5805M_REG_REG(reg)) {
	case TAS5805M_RESET_CTRL:
	case TAS5805M_FS_MON:
	case TAS5805M_BCK_MON:
	case TAS5805M_CLKDET_STATUS:
	case TAS5805M_DIE_ID:
	case TAS5805M_POWER_STATE:
	case TAS5805M_AUTOMUTE_STATE:
	case TAS5805M_CHAN_FAULT:
	case TAS5805M_GLOBAL_FAULT1:
	case TAS5805M_GLOBAL_FAULT2:
	case TAS5805M_OT_WARNING:
	case TAS5805M_FAULT_CLEAR:
		return true;

	default:
		return false;
	}
}

static int tas5805m_select_page(struct tas5805m_data *data, unsigned int reg)
{
	struct i2c_client *client = data->client;
	int ret;

	if (data->current_book != TAS5805M_REG_BOOK(reg)) {
		ret = tas5805m_reg_write_direct(client, TAS5805M_PAGE_CTRL,
						0, 1);
		if (ret < 0)
			return ret;

		data->current_page = 0;

		ret = tas5805m_reg_write_direct(client, TAS5805M_BOOK_CTRL,
						TAS5805M_REG_BOOK(reg), 1);
		if (ret < 0)
			return ret;

		data->current_book = TAS5805M_REG_BOOK(reg);
	}

	if (data->current_page != TAS5805M_REG_PAGE(reg)) {
		ret = tas5805m_reg_write_direct(client, TAS5805M_PAGE_CTRL,
						TAS5805M_REG_PAGE(reg), 1);
		if (ret < 0)
			return ret;

		data->current_page = TAS5805M_REG_PAGE(reg);
	}

	return 0;
}

static int tas5805m_reg_read(void *context, unsigned int reg,
			     unsigned int *value)
{
	struct tas5805m_data *data = context;
	struct i2c_client *client = data->client;
	u8 send_buf, recv_buf[4];
	struct i2c_msg msgs[2];
	unsigned int size;
	unsigned int i;
	int ret;

	ret = tas5805m_select_page(data, reg);
	if (ret < 0)
		return ret;

	size = tas5805m_register_size(reg);
	send_buf = TAS5805M_REG_REG(reg);

	msgs[0].addr = client->addr;
	msgs[0].len = sizeof(send_buf);
	msgs[0].buf = &send_buf;
	msgs[0].flags = 0;

	msgs[1].addr = client->addr;
	msgs[1].len = size;
	msgs[1].buf = recv_buf;
	msgs[1].flags = I2C_M_RD;

	ret = i2c_transfer(client->adapter, msgs, ARRAY_SIZE(msgs));
	if (ret < 0)
		return ret;

	*value = 0;
	for (i = 0; i < size; i++) {
		*value <<= 8;
		*value |= recv_buf[i];
	}

	return 0;
}

static int tas5805m_reg_write(void *context, unsigned int reg,
			      unsigned int value)
{
	struct tas5805m_data *data = context;
	struct i2c_client *client = data->client;
	unsigned int size;
	int ret;

	size = tas5805m_register_size(reg);

	ret = tas5805m_select_page(data, reg);
	if (ret < 0)
		return ret;

	return tas5805m_reg_write_direct(client, TAS5805M_REG_REG(reg),
					 value, size);
}

static int tas5805m_reg_reset(struct tas5805m_data *data)
{
	int ret;

	regcache_mark_dirty(data->regmap);
	regcache_cache_only(data->regmap, false);

	ret = tas5805m_reg_write_direct(data->client, TAS5805M_PAGE_CTRL, 0x00, 1);
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write page control on reset: %d\n", ret);
		return ret;
	}

	ret = tas5805m_reg_write_direct(data->client, TAS5805M_BOOK_CTRL, 0x00, 1);
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write page control on reset: %d\n", ret);
		return ret;
	}

	data->current_book = 0;
	data->current_page = 0;

	return 0;
}

static void tas5805m_dump_regs(struct tas5805m_data *data)
{
#if 0
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(tas5805m_reg_defaults); i++) {
		const struct reg_default *def = &tas5805m_reg_defaults[i];
		unsigned int value, cache;
		int err;

		err = tas5805m_reg_read(data, def->reg, &value);
		if (err < 0) {
			dev_err(&data->client->dev, "failed to read 0x%0x: %d\n",
				def->reg, err);
			continue;
		}

		err = regmap_read(data->regmap, def->reg, &cache);
		if (err < 0)
			cache = 0xffffffff;

		if (TAS5805M_REG_BOOK(def->reg))
			dev_info(&data->client->dev, "%06x = %08x (cache %08x)%s\n", def->reg, value, cache, value == cache ? "" : " BAD!!!");
		else
			dev_info(&data->client->dev, "%06x = %02x (cache %02x)%s\n", def->reg, value, cache, value == cache ? "" : " BAD!!!");
	}

	for (i = 0; i < ARRAY_SIZE(tas5805m_biquad_addresses); i++) {
		unsigned int reg = tas5805m_biquad_addresses[i];
		const u8 *in = data->biquads[i].data;
		unsigned int j;

		for (j = 0; j < TAS5805M_BIQUAD_COEFF_COUNT; j++) {
			unsigned int k, value, cache = 0;
			int err;

			err = tas5805m_reg_read(data, reg, &value);
			if (err < 0) {
				dev_err(&data->client->dev, "failed to read 0x%0x: %d\n",
					reg, err);
				continue;
			}

			for (k = 0; k < TAS5805M_BIQUAD_COEFF_SIZE; k++)
				cache = (cache << 8) | *in++;

			dev_info(&data->client->dev, "%06x = %08x (cache %08x)%s\n", reg, value, cache, value == cache ? "" : " BAD!!!");

			reg += 4;
			if (TAS5805M_REG_REG(reg) >= 0x80)
				reg += 0x88;
		}
	}
#endif
}

static int tas5805m_write_biquads(struct tas5805m_data *data)
{
	/*
	 * The amp seems to corrupt data if only a subset of the biquad is
	 * written, so we bypass regmap here and just write these directly
	 * and in full (it makes no sense to modify them while the amp is
	 * running anyway).
	 */
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(tas5805m_biquad_addresses); i++) {
		unsigned int reg = tas5805m_biquad_addresses[i];
		const u8 *in = data->biquads[i].data;
		unsigned int j;

		for (j = 0; j < TAS5805M_BIQUAD_SIZE; j += 4) {
			unsigned int k, value = 0;
			int err;

			for (k = 0; k < 4; k++)
				value = (value << 8) | *in++;

			err = tas5805m_reg_write(data, reg, value);
			if (err) {
				dev_err(&data->client->dev,
					"Failed to write register %06x: %d\n",
					reg, err);
				return err;
			}

			reg += 4;
			/* Advance to next page, starting at register 0x08 */
			if (TAS5805M_REG_REG(reg) >= 0x80)
				reg += 0x88;
		}
	}

	return 0;
}

static const struct reg_sequence tas5805m_reg_init[] = {
	{ TAS5805M_DEVICE_CTRL_2, 0x08 },	/* Deep sleep */
	{ TAS5805M_CTL_REG(0x46), 0x01 },	/* Undocumented register */
	{ TAS5805M_DEVICE_CTRL_2, 0x0a },	/* Hi-Z */
	{ TAS5805M_ADR_PIN_CONFIG, 0x0b },	/* ADR as FAULTZ output */
	{ TAS5805M_ADR_PIN_CTRL, 0x01 },	/* ADR direction output */
	{ TAS5805M_CTL_REG(0x7d), 0x11 },	/* Undocumented register */
	{ TAS5805M_CTL_REG(0x7e), 0xff },	/* Undocumented register */
	{ TAS5805M_REG(0x00, 0x01, 0x51), 0x05 },	/* Undocumented register */
	{ TAS5805M_DSP_MISC, 0x84 },	/* FIXME: expose via UCM */
};

static int tas5805m_dsp_setup(struct tas5805m_data *data)
{
	int ret;

	/*
	 * Wait for I2S clocks to settle down and the TAS5805M to sync with
	 * them.  That datasheet doesn't give a delay for this, but
	 * empirically a reasonably long delay is required.
	 */
	msleep(100);

	ret = tas5805m_reg_reset(data);
	if (ret) {
		dev_err(&data->client->dev,
			"Initial reset after clock start failed: %d\n", ret);
		return ret;
	}

	ret = regmap_write(data->regmap, TAS5805M_DEVICE_CTRL_2, 0x0a);
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write DEVICE_CTRL_2: %d\n", ret);
		return ret;
	}

	ret = regmap_write(data->regmap, TAS5805M_RESET_CTRL, 0x11);
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write DEVICE_CTRL_2: %d\n", ret);
		return ret;
	}

	ret = tas5805m_reg_reset(data);
	if (ret) {
		dev_err(&data->client->dev,
			"Reset after writing RESET_CTRL failed: %d\n", ret);
		return ret;
	}

	ret = regmap_write(data->regmap, TAS5805M_DEVICE_CTRL_2, 0x0a);
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write DEVICE_CTRL_2: %d\n", ret);
		return ret;
	}

	msleep(5);

	ret = regmap_multi_reg_write_bypassed(data->regmap, tas5805m_reg_init,
					      ARRAY_SIZE(tas5805m_reg_init));
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write init sequence: %d\n", ret);
		return ret;
	}

	ret = regcache_sync(data->regmap);
	if (ret)
		return ret;

	ret = tas5805m_write_biquads(data);
	if (ret)
		return ret;

	ret = regmap_write(data->regmap, TAS5805M_DEVICE_CTRL_2, 0x0b);
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write DEVICE_CTRL_2: %d\n", ret);
		return ret;
	}

	ret = regmap_write(data->regmap, TAS5805M_FAULT_CLEAR, 0x80);
	if (ret) {
		dev_err(&data->client->dev,
			"Failed to write FAULT_CLEAR: %d\n", ret);
		return ret;
	}

	tas5805m_dump_regs(data);
	return 0;
}

static int tas5805m_dsp_disable(struct tas5805m_data *data)
{
	regmap_write(data->regmap, TAS5805M_DEVICE_CTRL_2, 0x0a);

	return 0;
}

static int tas5805m_supply_event(struct snd_soc_dapm_widget *w,
				 struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	struct tas5805m_data *data = snd_soc_component_get_drvdata(component);
	int ret = 0;

	mutex_lock(&data->supply_mutex);
	data->supply_on = SND_SOC_DAPM_EVENT_ON(event);
	if (SND_SOC_DAPM_EVENT_ON(event))
		ret = tas5805m_dsp_setup(data);
	else
		ret = tas5805m_dsp_disable(data);
	mutex_unlock(&data->supply_mutex);

	return ret;
}

static irqreturn_t tas5805m_fault_irq_handler(int irq, void *arg)
{
	struct tas5805m_data *data = arg;
	struct device *dev = &data->client->dev;
	unsigned int fault;
	int ret;

	ret = regmap_read(data->regmap, TAS5805M_CHAN_FAULT, &fault);
	if (ret) {
		dev_crit(dev, "Failed to read CHAN_FAULT: %d\n", ret);
	} else {
		if (fault & BIT(3))
			dev_err(dev, "Left channel DC fault\n");
		if (fault & BIT(2))
			dev_err(dev, "Right channel DC fault\n");
		if (fault & BIT(1))
			dev_err(dev, "Left channel over current fault\n");
		if (fault & BIT(0))
			dev_err(dev, "Right channel over current fault\n");
	}

	ret = regmap_read(data->regmap, TAS5805M_GLOBAL_FAULT1, &fault);
	if (ret) {
		dev_crit(dev, "Failed to read GLOBAL_FAULT1: %d\n", ret);
	} else {
		if (fault & BIT(7))
			dev_err(dev, "OTP CRC check error\n");
		if (fault & BIT(6))
			dev_err(dev, "Recent BQ write failed\n");
		if (fault & BIT(2))
			dev_err(dev, "Clock fault\n");
		if (fault & BIT(1))
			dev_err(dev, "PVDD OV fault\n");
		if (fault & BIT(0))
			dev_err(dev, "PVDD UV fault\n");
	}

	ret = regmap_read(data->regmap, TAS5805M_GLOBAL_FAULT2, &fault);
	if (ret) {
		dev_crit(dev, "Failed to read GLOBAL_FAULT2: %d\n", ret);
	} else {
		if (fault & BIT(0))
			dev_err(dev, "Over temperature shut down fault\n");
	}

	ret = regmap_read(data->regmap, TAS5805M_OT_WARNING, &fault);
	if (ret) {
		dev_crit(dev, "Failed to read OT_WARNING: %d\n", ret);
	} else {
		if (fault & BIT(2))
			dev_warn(dev, "Over temperature warning, 135C\n");
	}

	return IRQ_HANDLED;
}

static int tas5805m_set_bias_level(struct snd_soc_component *component,
				   enum snd_soc_bias_level level)
{
	struct tas5805m_data *data = snd_soc_component_get_drvdata(component);
	int ret;

	switch (level) {
	case SND_SOC_BIAS_ON:
		break;

	case SND_SOC_BIAS_PREPARE:
		break;

	case SND_SOC_BIAS_STANDBY:
		if (snd_soc_component_get_bias_level(component) == SND_SOC_BIAS_OFF) {
			ret = regulator_bulk_enable(ARRAY_SIZE(data->supplies),
						    data->supplies);
			if (ret)
				return ret;

			gpiod_set_value_cansleep(data->pdn_gpio, 0);
			msleep(15);
		}

		break;

	case SND_SOC_BIAS_OFF:
		regcache_cache_only(data->regmap, true);

		gpiod_set_value_cansleep(data->pdn_gpio, 1);
		msleep(6);

		regulator_bulk_disable(ARRAY_SIZE(data->supplies),
				       data->supplies);
		break;
	}

	return 0;
}

static int tas5805m_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct tas5805m_data *data = snd_soc_dai_get_drvdata(dai);
	struct device *dev = &data->client->dev;

	dev_dbg(dev, "%s\n", __func__);
	// FIXME: set_fmt
	return 0;
}

static int tas5805m_hw_params(struct snd_pcm_substream *substream,
			      struct snd_pcm_hw_params *params,
			      struct snd_soc_dai *dai)
{
	struct tas5805m_data *data = snd_soc_dai_get_drvdata(dai);
	struct device *dev = &data->client->dev;

	dev_dbg(dev, "%s: %u channels\n", __func__, params_channels(params));
	// FIXME: hw_params
	return 0;
}

static int tas5805m_mute(struct snd_soc_dai *dai, int mute, int direction)
{
	struct snd_soc_component *component = dai->component;
	int ret;

	ret = snd_soc_component_update_bits(component, TAS5805M_DEVICE_CTRL_2,
				    TAS5805M_DEVICE_CTRL_2_MUTE,
				    mute ? TAS5805M_DEVICE_CTRL_2_MUTE : 0);
	if (ret < 0) {
		dev_err(component->dev, "error (un-)muting device: %d\n", ret);
		return ret;
	}

	return 0;
}

static void tas5805m_init_biquad_defaults(struct tas5805m_data *data)
{
	static const u8 biquad_default[TAS5805M_BIQUAD_SIZE] =
		{ 0x7f, 0xff, 0xff, 0xff, /* Rest is zero filled */ };
	static const u8 amp_biquad_default[TAS5805M_BIQUAD_SIZE] =
		{ 0x80, /* Rest is zero filled */ };

	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(tas5805m_biquad_addresses); i++) {
		const u8 *value;

		if (i < TAS5805M_AMP_EQ_BQ1_LEFT)
			value = biquad_default;
		else
			value = amp_biquad_default;

		memcpy(&data->biquads[i].data, value, TAS5805M_BIQUAD_SIZE);
	}
}

static int tas5805m_dsp_block_info(struct snd_kcontrol *kcontrol,
				   struct snd_ctl_elem_info *uinfo)
{
	struct regmap_range *range = (void *)kcontrol->private_value;

	uinfo->type = SNDRV_CTL_ELEM_TYPE_BYTES;
	uinfo->count = 0;

	while (range->range_min) {
		uinfo->count += range->range_max - range->range_min;
		range++;
	}

	return 0;
}

static int tas5805m_dsp_block_get(struct snd_kcontrol *kcontrol,
				  struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct regmap_range *range = (void *)kcontrol->private_value;
	unsigned int *out = (void *)ucontrol->value.bytes.data;

	while (range->range_min) {
		unsigned int reg;

		for (reg = range->range_min; reg < range->range_max; reg += 4) {
			*out = snd_soc_component_read(component, reg);
			cpu_to_be32s(out);
			out++;
		}

		range++;
	}

	return 0;
}

static int tas5805m_dsp_block_put(struct snd_kcontrol *kcontrol,
				  struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct regmap_range *range = (void *)kcontrol->private_value;
	const unsigned int *in = (void *)ucontrol->value.bytes.data;

	while (range->range_min) {
		unsigned int reg;
		int ret;

		for (reg = range->range_min; reg < range->range_max; reg += 4) {
			unsigned int val = be32_to_cpup(in);

			dev_dbg(component->dev, "Write 0x%06x <- 0x%08x\n", reg, val);
			ret = snd_soc_component_write(component, reg, val);
			if (ret)
				return ret;

			in++;
		}

		range++;
	}

	return 0;
}

static int tas5805m_biquad_info(struct snd_kcontrol *kcontrol,
				struct snd_ctl_elem_info *uinfo)
{
	uinfo->type = SNDRV_CTL_ELEM_TYPE_BYTES;
	uinfo->count = TAS5805M_BIQUAD_SIZE;

	return 0;
}

static int tas5805m_biquad_get(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct tas5805m_data *data = snd_soc_component_get_drvdata(component);
	unsigned int index = kcontrol->private_value;
	unsigned char *out = ucontrol->value.bytes.data;

	memcpy(out, data->biquads[index].data, TAS5805M_BIQUAD_SIZE);

	return 0;
}

static int tas5805m_biquad_put(struct snd_kcontrol *kcontrol,
				  struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct tas5805m_data *data = snd_soc_component_get_drvdata(component);
	unsigned int index = kcontrol->private_value;
	const unsigned char *in = ucontrol->value.bytes.data;
	int ret = 0;

	mutex_lock(&data->supply_mutex);
	if (data->supply_on)
		ret = -EBUSY;
	else
		memcpy(data->biquads[index].data, in, TAS5805M_BIQUAD_SIZE);
	mutex_unlock(&data->supply_mutex);

	return ret;
}

#define TAS5805M_DSP_BLOCK(xname, ...) \
{	.iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = xname, \
	.info = tas5805m_dsp_block_info, \
	.get = tas5805m_dsp_block_get, \
	.put = tas5805m_dsp_block_put, \
	.private_value = (unsigned long)&(const struct regmap_range[]) \
		{ __VA_ARGS__, {} }, \
}

#define TAS5805M_BIQUAD(xname, xindex) \
{	.iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = xname, \
	.info = tas5805m_biquad_info, \
	.get = tas5805m_biquad_get, \
	.put = tas5805m_biquad_put, \
	.private_value = xindex, \
}

static const char *tas5805m_damp_mod_text[] = {
	"BD", "1SPW", "Hybrid",
};

static SOC_ENUM_SINGLE_DECL(tas5805m_damp_mod_enum,
			    TAS5805M_DEVICE_CTRL_1, 0, tas5805m_damp_mod_text);

/*
 * Digital volume is from -103.5 to 24 dB in 0.5 dB steps.  Per the
 * datasheet, a setting of -103.5 dB (register value 0xff) is MUTE.
 */
static DECLARE_TLV_DB_SCALE(tas5085m_dig_vol_tlv, -10350, 50, 0);

static DECLARE_TLV_DB_SCALE(tas5805m_again_tlv, -1550, 50, 0);

static const struct snd_kcontrol_new tas5805m_snd_controls[] = {
	SOC_ENUM("Device Modulation", tas5805m_damp_mod_enum),
	SOC_SINGLE_TLV("Digital Volume", TAS5805M_DIG_VOL_CTRL, 0, 0xff, 1,
		       tas5085m_dig_vol_tlv),
	SOC_SINGLE_TLV("Analog Gain", TAS5805M_AGAIN, 0, 0x1f, 1,
		       tas5805m_again_tlv),

	TAS5805M_DSP_BLOCK("Input Mixer",
			{ TAS5805M_REG(0x8c, 0x29, 0x18), TAS5805M_REG(0x8c, 0x29, 0x28) }),
	TAS5805M_DSP_BLOCK("Volume Control",
			{ TAS5805M_REG(0x8c, 0x2a, 0x24), TAS5805M_REG(0x8c, 0x2a, 0x2c) },
			{ TAS5805M_REG(0x8c, 0x2a, 0x30), TAS5805M_REG(0x8c, 0x2a, 0x34) }),
	TAS5805M_DSP_BLOCK("DRC",
			{ TAS5805M_REG(0x8c, 0x2b, 0x34), TAS5805M_REG(0x8c, 0x2b, 0x5c) },
			{ TAS5805M_REG(0x8c, 0x2d, 0x30), TAS5805M_REG(0x8c, 0x2d, 0x80) },
			{ TAS5805M_REG(0x8c, 0x2e, 0x08), TAS5805M_REG(0x8c, 0x2e, 0x14) }),
	TAS5805M_DSP_BLOCK("Level Meter",
			{ TAS5805M_REG(0x8c, 0x2c, 0x0c), TAS5805M_REG(0x8c, 0x2c, 0x1c) },
			{ TAS5805M_REG(0x8c, 0x2d, 0x1c), TAS5805M_REG(0x8c, 0x2d, 0x30) }),
	TAS5805M_DSP_BLOCK("Output Crossbar",
			{ TAS5805M_REG(0x8c, 0x2c, 0x1c), TAS5805M_REG(0x8c, 0x2c, 0x3c) },
			{ TAS5805M_REG(0x8c, 0x2c, 0x40), TAS5805M_REG(0x8c, 0x2c, 0x50) },
			{ TAS5805M_REG(0x8c, 0x2c, 0x54), TAS5805M_REG(0x8c, 0x2c, 0x5c) }),
	TAS5805M_DSP_BLOCK("AGL",
			{ TAS5805M_REG(0x8c, 0x2c, 0x5c), TAS5805M_REG(0x8c, 0x2c, 0x70) },
			{ TAS5805M_REG(0x8c, 0x2d, 0x18), TAS5805M_REG(0x8c, 0x2d, 0x1c) }),
	TAS5805M_DSP_BLOCK("Thermal Foldback",
			{ TAS5805M_REG(0x8c, 0x2c, 0x74), TAS5805M_REG(0x8c, 0x2c, 0x78) },
			{ TAS5805M_REG(0x8c, 0x2e, 0x24), TAS5805M_REG(0x8c, 0x2e, 0x28) }),
	TAS5805M_DSP_BLOCK("FS Clipper",
			{ TAS5805M_REG(0x8c, 0x2e, 0x18), TAS5805M_REG(0x8c, 0x2e, 0x24) }),
	TAS5805M_DSP_BLOCK("PVDD",
			{ TAS5805M_REG(0x8c, 0x2d, 0x08), TAS5805M_REG(0x8c, 0x2d, 0x10) }),
	TAS5805M_BIQUAD("CH-L BQ 1", TAS5805M_EQ_LEFT_BIQUAD1),
	TAS5805M_BIQUAD("CH-L BQ 2", TAS5805M_EQ_LEFT_BIQUAD2),
	TAS5805M_BIQUAD("CH-L BQ 3", TAS5805M_EQ_LEFT_BIQUAD3),
	TAS5805M_BIQUAD("CH-L BQ 4", TAS5805M_EQ_LEFT_BIQUAD4),
	TAS5805M_BIQUAD("CH-L BQ 5", TAS5805M_EQ_LEFT_BIQUAD5),
	TAS5805M_BIQUAD("CH-L BQ 6", TAS5805M_EQ_LEFT_BIQUAD6),
	TAS5805M_BIQUAD("CH-L BQ 7", TAS5805M_EQ_LEFT_BIQUAD7),
	TAS5805M_BIQUAD("CH-L BQ 8", TAS5805M_EQ_LEFT_BIQUAD8),
	TAS5805M_BIQUAD("CH-L BQ 9", TAS5805M_EQ_LEFT_BIQUAD9),
	TAS5805M_BIQUAD("CH-L BQ 10", TAS5805M_EQ_LEFT_BIQUAD10),
	TAS5805M_BIQUAD("CH-L BQ 11", TAS5805M_EQ_LEFT_BIQUAD11),
	TAS5805M_BIQUAD("CH-L BQ 12", TAS5805M_EQ_LEFT_BIQUAD12),
	TAS5805M_BIQUAD("CH-L BQ 13", TAS5805M_EQ_LEFT_BIQUAD13),
	TAS5805M_BIQUAD("CH-L BQ 14", TAS5805M_EQ_LEFT_BIQUAD14),
	TAS5805M_BIQUAD("CH-L BQ 15", TAS5805M_EQ_LEFT_BIQUAD15),
	TAS5805M_BIQUAD("CH-R BQ 1", TAS5805M_EQ_RIGHT_BIQUAD1),
	TAS5805M_BIQUAD("CH-R BQ 2", TAS5805M_EQ_RIGHT_BIQUAD2),
	TAS5805M_BIQUAD("CH-R BQ 3", TAS5805M_EQ_RIGHT_BIQUAD3),
	TAS5805M_BIQUAD("CH-R BQ 4", TAS5805M_EQ_RIGHT_BIQUAD4),
	TAS5805M_BIQUAD("CH-R BQ 5", TAS5805M_EQ_RIGHT_BIQUAD5),
	TAS5805M_BIQUAD("CH-R BQ 6", TAS5805M_EQ_RIGHT_BIQUAD6),
	TAS5805M_BIQUAD("CH-R BQ 7", TAS5805M_EQ_RIGHT_BIQUAD7),
	TAS5805M_BIQUAD("CH-R BQ 8", TAS5805M_EQ_RIGHT_BIQUAD8),
	TAS5805M_BIQUAD("CH-R BQ 9", TAS5805M_EQ_RIGHT_BIQUAD9),
	TAS5805M_BIQUAD("CH-R BQ 10", TAS5805M_EQ_RIGHT_BIQUAD10),
	TAS5805M_BIQUAD("CH-R BQ 11", TAS5805M_EQ_RIGHT_BIQUAD11),
	TAS5805M_BIQUAD("CH-R BQ 12", TAS5805M_EQ_RIGHT_BIQUAD12),
	TAS5805M_BIQUAD("CH-R BQ 13", TAS5805M_EQ_RIGHT_BIQUAD13),
	TAS5805M_BIQUAD("CH-R BQ 14", TAS5805M_EQ_RIGHT_BIQUAD14),
	TAS5805M_BIQUAD("CH-R BQ 15", TAS5805M_EQ_RIGHT_BIQUAD15),
	TAS5805M_BIQUAD("DRC low BQ 1", TAS5805M_DRC_LOW_BQ1),
	TAS5805M_BIQUAD("DRC low BQ 2", TAS5805M_DRC_LOW_BQ2),
	TAS5805M_BIQUAD("DRC mid BQ 1", TAS5805M_DRC_MID_BQ1),
	TAS5805M_BIQUAD("DRC mid BQ 2", TAS5805M_DRC_MID_BQ2),
	TAS5805M_BIQUAD("DRC high BQ 1", TAS5805M_DRC_HIGH_BQ1),
	TAS5805M_BIQUAD("DRC high BQ 2", TAS5805M_DRC_HIGH_BQ2),
	TAS5805M_BIQUAD("DRC mid BQ 3", TAS5805M_DRC_MID_BQ3),
	TAS5805M_BIQUAD("DRC mid BQ 4", TAS5805M_DRC_MID_BQ4),
	TAS5805M_BIQUAD("AMP EQ BQ1 Left", TAS5805M_AMP_EQ_BQ1_LEFT),
	TAS5805M_BIQUAD("AMP EQ BQ1 Right", TAS5805M_AMP_EQ_BQ1_RIGHT),
};

static const struct snd_soc_dapm_widget tas5805m_dapm_widgets[] = {
	/* Clocks */
	SND_SOC_DAPM_CLOCK_SUPPLY("sclk"),
	SND_SOC_DAPM_CLOCK_SUPPLY("lrclk"),

	SND_SOC_DAPM_SUPPLY("Supply", SND_SOC_NOPM, 0, 0,
			    tas5805m_supply_event, SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),

	/* DAC */
	SND_SOC_DAPM_AIF_IN("DAC IN", "TAS5805M Playback", 0, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_DAC("DAC", NULL, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_OUTPUT("OUT"),
};

static const struct snd_soc_dapm_route tas5805m_dapm_routes[] = {
	{ "Supply", NULL, "sclk" },
	{ "Supply", NULL, "lrclk" },

	{ "DAC", NULL, "Supply" },
	{ "DAC", NULL, "DAC IN" },

	{ "OUT", NULL, "DAC" },
};

static const struct snd_soc_component_driver tas5805m_component_driver = {
	.name = "tas5805m",
	.set_bias_level = tas5805m_set_bias_level,
	.controls = tas5805m_snd_controls,
	.num_controls = ARRAY_SIZE(tas5805m_snd_controls),
	.dapm_widgets = tas5805m_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(tas5805m_dapm_widgets),
	.dapm_routes = tas5805m_dapm_routes,
	.num_dapm_routes = ARRAY_SIZE(tas5805m_dapm_routes),
	.use_pmdown_time = 1,
	.endianness = 1,
	.non_legacy_dai_naming = 1,
};

static const struct snd_soc_dai_ops tas5805m_dai_ops = {
	.set_fmt = tas5805m_set_fmt,
	.hw_params = tas5805m_hw_params,
	.mute_stream = tas5805m_mute,
	.no_capture_mute = 1,
};

static struct snd_soc_dai_driver tas5805m_dai = {
	.name = "tas5805m",
	.playback = {
		.stream_name = "TAS5805M Playback",
		.channels_min = 2,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_32000 |
			 SNDRV_PCM_RATE_44100 |
			 SNDRV_PCM_RATE_48000 |
			 SNDRV_PCM_RATE_88200 |
			 SNDRV_PCM_RATE_96000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE |
			   SNDRV_PCM_FMTBIT_S20_3LE |
			   SNDRV_PCM_FMTBIT_S24_LE |
			   SNDRV_PCM_FMTBIT_S32_LE,
	},
	.ops = &tas5805m_dai_ops,
};

static const struct regmap_config tas5805m_regmap_config = {
	.reg_bits = 24,
	.val_bits = 32,
	.writeable_reg = tas5805m_writeable_reg,
	.volatile_reg = tas5805m_volatile_reg,
	.reg_read = tas5805m_reg_read,
	.reg_write = tas5805m_reg_write,
	.max_register = 0xffffff,
	.reg_defaults = tas5805m_reg_defaults,
	.num_reg_defaults = ARRAY_SIZE(tas5805m_reg_defaults),
	.cache_type = REGCACHE_RBTREE,
};

static int tas5805m_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct tas5805m_data *data;
	int i, err;

	if (client->irq <= 0) {
		dev_err(dev, "No interrupt specified\n");
		return -EINVAL;
	}

	data = devm_kzalloc(dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->client = client;

	data->regmap = devm_regmap_init(dev, NULL, data,
					&tas5805m_regmap_config);
	if (IS_ERR(data->regmap))
		return PTR_ERR(data->regmap);

	regcache_cache_only(data->regmap, true);

	for (i = 0; i < ARRAY_SIZE(data->supplies); i++)
		data->supplies[i].supply = tas5805m_supply_names[i];

	err = devm_regulator_bulk_get(dev, ARRAY_SIZE(data->supplies),
				      data->supplies);
	if (err)
		return err;

	data->pdn_gpio = devm_gpiod_get(dev, "pdn", GPIOD_OUT_HIGH);
	if (IS_ERR(data->pdn_gpio))
		return PTR_ERR(data->pdn_gpio);

	data->fault_irq = client->irq;
	err = devm_request_threaded_irq(dev, data->fault_irq, NULL,
					tas5805m_fault_irq_handler,
					IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					"tas5805m", data);
	if (err)
		return err;

	/* Is enabled/disabled by DAPM. */
	disable_irq(data->fault_irq);

	i2c_set_clientdata(client, data);

	tas5805m_init_biquad_defaults(data);

	return devm_snd_soc_register_component(dev,
			&tas5805m_component_driver,
			&tas5805m_dai, 1);
}

static const struct i2c_device_id tas5805m_id_table[] = {
	{ "tas5805m", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tas5805m_id_table);

#if IS_ENABLED(CONFIG_OF)
static const struct of_device_id tas5805m_of_match[] = {
	{ .compatible = "ti,tas5805m", },
	{ }
};
MODULE_DEVICE_TABLE(of, tas5805m_of_match);
#endif

static struct i2c_driver tas5805m_i2c_driver = {
	.driver = {
		.name = "tas5805m",
		.of_match_table = of_match_ptr(tas5805m_of_match),
	},
	.probe_new = tas5805m_probe,
	.id_table = tas5805m_id_table,
};

module_i2c_driver(tas5805m_i2c_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("TAS5805M audio amplifier driver");
MODULE_LICENSE("GPL");
