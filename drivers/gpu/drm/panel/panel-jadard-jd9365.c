// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2017-2018, Bootlin
 * Copyright (C) 2020 InMusic Brands.
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/fb.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of_device.h>

#include <linux/gpio/consumer.h>
#include <linux/regulator/consumer.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

struct jd9365_instr {
	u8 cmd;
	u8 data;
};

struct jd9365_desc {
	const struct jd9365_instr *init;
	const size_t init_length;
	const struct drm_display_mode *mode;
};

struct jd9365 {
	struct drm_panel		panel;
	struct mipi_dsi_device		*dsi;
	const struct jd9365_desc	*desc;

	struct backlight_device 	*backlight;
	struct regulator		*power;
	struct gpio_desc		*reset;

	enum drm_panel_orientation	orientation;
};

#define JD9365_COMMAND_INSTR(_cmd, _data)	{ _cmd, _data, }

static const struct jd9365_instr umo_9399md_4t_init[] = {
	JD9365_COMMAND_INSTR(0xe1, 0x93),
	JD9365_COMMAND_INSTR(0xe2, 0x65),
	JD9365_COMMAND_INSTR(0xe3, 0xf8),

	JD9365_COMMAND_INSTR(0x80, 0x03),

	JD9365_COMMAND_INSTR(0xe0, 0x01),

	JD9365_COMMAND_INSTR(0x00, 0x00),

	JD9365_COMMAND_INSTR(0x17, 0x00),
	JD9365_COMMAND_INSTR(0x18, 0xd7),
	JD9365_COMMAND_INSTR(0x19, 0x00),
	JD9365_COMMAND_INSTR(0x1a, 0x00),
	JD9365_COMMAND_INSTR(0x1b, 0xd7),
	JD9365_COMMAND_INSTR(0x1c, 0x00),

	JD9365_COMMAND_INSTR(0x24, 0xfe),
	JD9365_COMMAND_INSTR(0x25, 0x30),

	JD9365_COMMAND_INSTR(0x35, 0x27),
	JD9365_COMMAND_INSTR(0x37, 0x59),

	JD9365_COMMAND_INSTR(0x38, 0x05),
	JD9365_COMMAND_INSTR(0x39, 0x00),
	JD9365_COMMAND_INSTR(0x3a, 0x07),
	JD9365_COMMAND_INSTR(0x3c, 0x78),
	JD9365_COMMAND_INSTR(0x3d, 0xff),
	JD9365_COMMAND_INSTR(0x3e, 0xff),
	JD9365_COMMAND_INSTR(0x3f, 0xff),

	JD9365_COMMAND_INSTR(0x40, 0x06),
	JD9365_COMMAND_INSTR(0x41, 0xa0),
	JD9365_COMMAND_INSTR(0x43, 0x14),
	JD9365_COMMAND_INSTR(0x44, 0x0f),
	JD9365_COMMAND_INSTR(0x45, 0x30),
	JD9365_COMMAND_INSTR(0x4b, 0x00),

	JD9365_COMMAND_INSTR(0x55, 0x0f),
	JD9365_COMMAND_INSTR(0x57, 0xa9),
	JD9365_COMMAND_INSTR(0x59, 0x0e),
	JD9365_COMMAND_INSTR(0x5a, 0x37),
	JD9365_COMMAND_INSTR(0x5b, 0x13),

	JD9365_COMMAND_INSTR(0x5d, 0x7f),
	JD9365_COMMAND_INSTR(0x5e, 0x6d),
	JD9365_COMMAND_INSTR(0x5f, 0x62),
	JD9365_COMMAND_INSTR(0x60, 0x57),
	JD9365_COMMAND_INSTR(0x61, 0x57),
	JD9365_COMMAND_INSTR(0x62, 0x4c),
	JD9365_COMMAND_INSTR(0x63, 0x54),
	JD9365_COMMAND_INSTR(0x64, 0x40),
	JD9365_COMMAND_INSTR(0x65, 0x5b),
	JD9365_COMMAND_INSTR(0x66, 0x58),
	JD9365_COMMAND_INSTR(0x67, 0x53),
	JD9365_COMMAND_INSTR(0x68, 0x69),
	JD9365_COMMAND_INSTR(0x69, 0x51),
	JD9365_COMMAND_INSTR(0x6a, 0x56),
	JD9365_COMMAND_INSTR(0x6b, 0x41),
	JD9365_COMMAND_INSTR(0x6c, 0x3f),
	JD9365_COMMAND_INSTR(0x6d, 0x35),
	JD9365_COMMAND_INSTR(0x6e, 0x27),
	JD9365_COMMAND_INSTR(0x6f, 0x10),

	JD9365_COMMAND_INSTR(0x70, 0x7f),
	JD9365_COMMAND_INSTR(0x71, 0x6d),
	JD9365_COMMAND_INSTR(0x72, 0x62),
	JD9365_COMMAND_INSTR(0x73, 0x57),
	JD9365_COMMAND_INSTR(0x74, 0x57),
	JD9365_COMMAND_INSTR(0x75, 0x4c),
	JD9365_COMMAND_INSTR(0x76, 0x54),
	JD9365_COMMAND_INSTR(0x77, 0x40),
	JD9365_COMMAND_INSTR(0x78, 0x5b),
	JD9365_COMMAND_INSTR(0x79, 0x58),
	JD9365_COMMAND_INSTR(0x7a, 0x53),
	JD9365_COMMAND_INSTR(0x7b, 0x69),
	JD9365_COMMAND_INSTR(0x7c, 0x51),
	JD9365_COMMAND_INSTR(0x7d, 0x56),
	JD9365_COMMAND_INSTR(0x7e, 0x41),
	JD9365_COMMAND_INSTR(0x7f, 0x3f),
	JD9365_COMMAND_INSTR(0x80, 0x35),
	JD9365_COMMAND_INSTR(0x81, 0x27),
	JD9365_COMMAND_INSTR(0x82, 0x10),

	JD9365_COMMAND_INSTR(0xb8, 0x00),
	JD9365_COMMAND_INSTR(0xb9, 0x08),
	JD9365_COMMAND_INSTR(0xba, 0x00),
	JD9365_COMMAND_INSTR(0xbb, 0x08),

	JD9365_COMMAND_INSTR(0xe0, 0x02),

	JD9365_COMMAND_INSTR(0x00, 0x5e),
	JD9365_COMMAND_INSTR(0x01, 0x5f),
	JD9365_COMMAND_INSTR(0x02, 0x57),
	JD9365_COMMAND_INSTR(0x03, 0x77),
	JD9365_COMMAND_INSTR(0x04, 0x48),
	JD9365_COMMAND_INSTR(0x05, 0x4a),
	JD9365_COMMAND_INSTR(0x06, 0x44),
	JD9365_COMMAND_INSTR(0x07, 0x46),
	JD9365_COMMAND_INSTR(0x08, 0x40),
	JD9365_COMMAND_INSTR(0x09, 0x5f),
	JD9365_COMMAND_INSTR(0x0a, 0x5f),
	JD9365_COMMAND_INSTR(0x0b, 0x5f),
	JD9365_COMMAND_INSTR(0x0c, 0x5f),
	JD9365_COMMAND_INSTR(0x0d, 0x5f),
	JD9365_COMMAND_INSTR(0x0e, 0x5f),
	JD9365_COMMAND_INSTR(0x0f, 0x42),
	JD9365_COMMAND_INSTR(0x10, 0x5f),
	JD9365_COMMAND_INSTR(0x11, 0x5f),
	JD9365_COMMAND_INSTR(0x12, 0x5f),
	JD9365_COMMAND_INSTR(0x13, 0x5f),
	JD9365_COMMAND_INSTR(0x14, 0x5f),
	JD9365_COMMAND_INSTR(0x15, 0x5f),

	JD9365_COMMAND_INSTR(0x16, 0x5e),
	JD9365_COMMAND_INSTR(0x17, 0x5f),
	JD9365_COMMAND_INSTR(0x18, 0x57),
	JD9365_COMMAND_INSTR(0x19, 0x77),
	JD9365_COMMAND_INSTR(0x1a, 0x49),
	JD9365_COMMAND_INSTR(0x1b, 0x4b),
	JD9365_COMMAND_INSTR(0x1c, 0x45),
	JD9365_COMMAND_INSTR(0x1d, 0x47),
	JD9365_COMMAND_INSTR(0x1e, 0x41),
	JD9365_COMMAND_INSTR(0x1f, 0x5f),
	JD9365_COMMAND_INSTR(0x20, 0x5f),
	JD9365_COMMAND_INSTR(0x21, 0x5f),
	JD9365_COMMAND_INSTR(0x22, 0x5f),
	JD9365_COMMAND_INSTR(0x23, 0x5f),
	JD9365_COMMAND_INSTR(0x24, 0x5f),
	JD9365_COMMAND_INSTR(0x25, 0x43),
	JD9365_COMMAND_INSTR(0x26, 0x5f),
	JD9365_COMMAND_INSTR(0x27, 0x5f),
	JD9365_COMMAND_INSTR(0x28, 0x5f),
	JD9365_COMMAND_INSTR(0x29, 0x5f),
	JD9365_COMMAND_INSTR(0x2a, 0x5f),
	JD9365_COMMAND_INSTR(0x2b, 0x5f),

	JD9365_COMMAND_INSTR(0x2c, 0x1f),
	JD9365_COMMAND_INSTR(0x2d, 0x1e),
	JD9365_COMMAND_INSTR(0x2e, 0x17),
	JD9365_COMMAND_INSTR(0x2f, 0x37),
	JD9365_COMMAND_INSTR(0x30, 0x07),
	JD9365_COMMAND_INSTR(0x31, 0x05),
	JD9365_COMMAND_INSTR(0x32, 0x0b),
	JD9365_COMMAND_INSTR(0x33, 0x09),
	JD9365_COMMAND_INSTR(0x34, 0x03),
	JD9365_COMMAND_INSTR(0x35, 0x1f),
	JD9365_COMMAND_INSTR(0x36, 0x1f),
	JD9365_COMMAND_INSTR(0x37, 0x1f),
	JD9365_COMMAND_INSTR(0x38, 0x1f),
	JD9365_COMMAND_INSTR(0x39, 0x1f),
	JD9365_COMMAND_INSTR(0x3a, 0x1f),
	JD9365_COMMAND_INSTR(0x3b, 0x01),
	JD9365_COMMAND_INSTR(0x3c, 0x1f),
	JD9365_COMMAND_INSTR(0x3d, 0x1f),
	JD9365_COMMAND_INSTR(0x3e, 0x1f),
	JD9365_COMMAND_INSTR(0x3f, 0x1f),
	JD9365_COMMAND_INSTR(0x40, 0x1f),
	JD9365_COMMAND_INSTR(0x41, 0x1f),

	JD9365_COMMAND_INSTR(0x42, 0x1f),
	JD9365_COMMAND_INSTR(0x43, 0x1e),
	JD9365_COMMAND_INSTR(0x44, 0x17),
	JD9365_COMMAND_INSTR(0x45, 0x37),
	JD9365_COMMAND_INSTR(0x46, 0x06),
	JD9365_COMMAND_INSTR(0x47, 0x04),
	JD9365_COMMAND_INSTR(0x48, 0x0a),
	JD9365_COMMAND_INSTR(0x49, 0x08),
	JD9365_COMMAND_INSTR(0x4a, 0x02),
	JD9365_COMMAND_INSTR(0x4b, 0x1f),
	JD9365_COMMAND_INSTR(0x4c, 0x1f),
	JD9365_COMMAND_INSTR(0x4d, 0x1f),
	JD9365_COMMAND_INSTR(0x4e, 0x1f),
	JD9365_COMMAND_INSTR(0x4f, 0x1f),
	JD9365_COMMAND_INSTR(0x50, 0x1f),
	JD9365_COMMAND_INSTR(0x51, 0x00),
	JD9365_COMMAND_INSTR(0x52, 0x1f),
	JD9365_COMMAND_INSTR(0x53, 0x1f),
	JD9365_COMMAND_INSTR(0x54, 0x1f),
	JD9365_COMMAND_INSTR(0x55, 0x1f),
	JD9365_COMMAND_INSTR(0x56, 0x1f),
	JD9365_COMMAND_INSTR(0x57, 0x1f),

	JD9365_COMMAND_INSTR(0x58, 0x40),
	JD9365_COMMAND_INSTR(0x59, 0x00),
	JD9365_COMMAND_INSTR(0x5a, 0x00),
	JD9365_COMMAND_INSTR(0x5b, 0x30),
	JD9365_COMMAND_INSTR(0x5c, 0x05),
	JD9365_COMMAND_INSTR(0x5d, 0x30),
	JD9365_COMMAND_INSTR(0x5e, 0x01),
	JD9365_COMMAND_INSTR(0x5f, 0x02),
	JD9365_COMMAND_INSTR(0x60, 0x30),
	JD9365_COMMAND_INSTR(0x61, 0x03),
	JD9365_COMMAND_INSTR(0x62, 0x04),
	JD9365_COMMAND_INSTR(0x63, 0x03),
	JD9365_COMMAND_INSTR(0x64, 0x62),
	JD9365_COMMAND_INSTR(0x65, 0x75),
	JD9365_COMMAND_INSTR(0x66, 0x0d),
	JD9365_COMMAND_INSTR(0x67, 0x73),
	JD9365_COMMAND_INSTR(0x68, 0x09),
	JD9365_COMMAND_INSTR(0x69, 0x62),
	JD9365_COMMAND_INSTR(0x6a, 0x62),
	JD9365_COMMAND_INSTR(0x6b, 0x08),
	JD9365_COMMAND_INSTR(0x6c, 0x00),
	JD9365_COMMAND_INSTR(0x6d, 0x08),
	JD9365_COMMAND_INSTR(0x6e, 0x08),
	JD9365_COMMAND_INSTR(0x6f, 0x88),
	JD9365_COMMAND_INSTR(0x70, 0x00),
	JD9365_COMMAND_INSTR(0x71, 0x00),
	JD9365_COMMAND_INSTR(0x72, 0x06),
	JD9365_COMMAND_INSTR(0x73, 0x7b),
	JD9365_COMMAND_INSTR(0x74, 0x00),
	JD9365_COMMAND_INSTR(0x75, 0xbc),
	JD9365_COMMAND_INSTR(0x76, 0x00),
	JD9365_COMMAND_INSTR(0x77, 0x0d),
	JD9365_COMMAND_INSTR(0x78, 0x24),
	JD9365_COMMAND_INSTR(0x79, 0x00),
	JD9365_COMMAND_INSTR(0x7a, 0x00),
	JD9365_COMMAND_INSTR(0x7b, 0x00),
	JD9365_COMMAND_INSTR(0x7c, 0x00),
	JD9365_COMMAND_INSTR(0x7d, 0x03),
	JD9365_COMMAND_INSTR(0x7e, 0x7b),

	JD9365_COMMAND_INSTR(0xe0, 0x04),
	JD9365_COMMAND_INSTR(0x02, 0x23),
	JD9365_COMMAND_INSTR(0x09, 0x11),
	JD9365_COMMAND_INSTR(0xb5, 0xf0),
	JD9365_COMMAND_INSTR(0xb7, 0xeb),

	JD9365_COMMAND_INSTR(0x9b, 0x21),
};

static const struct drm_display_mode umo_9399md_4t_default_mode = {
	.clock = 73000,
	.hdisplay = 800,
	.hsync_start = 800 + 77,
	.hsync_end = 800 + 77 + 24,
	.htotal = 800 + 125,
	.vdisplay = 1280,
	.vsync_start = 1280 + 12,
	.vsync_end = 1280 + 16,
	.vtotal = 1280 + 34,

	.width_mm = 94,
	.height_mm = 151,
};

static const struct jd9365_instr umoh_9522md_1t_init[] = {
	JD9365_COMMAND_INSTR(0xe1, 0x93),
	JD9365_COMMAND_INSTR(0xe2, 0x65),
	JD9365_COMMAND_INSTR(0xe3, 0xf8),

	JD9365_COMMAND_INSTR(0x80, 0x03),

	JD9365_COMMAND_INSTR(0x70, 0x10),
	JD9365_COMMAND_INSTR(0x71, 0x13),
	JD9365_COMMAND_INSTR(0x72, 0x06),
	JD9365_COMMAND_INSTR(0x75, 0x03),

	JD9365_COMMAND_INSTR(0xe0, 0x01),

	JD9365_COMMAND_INSTR(0x00, 0x00),

	JD9365_COMMAND_INSTR(0x17, 0x00),
	JD9365_COMMAND_INSTR(0x18, 0xef),
	JD9365_COMMAND_INSTR(0x19, 0x01),
	JD9365_COMMAND_INSTR(0x1a, 0x00),
	JD9365_COMMAND_INSTR(0x1b, 0xef),
	JD9365_COMMAND_INSTR(0x1c, 0x01),

	JD9365_COMMAND_INSTR(0x1f, 0x6b),
	JD9365_COMMAND_INSTR(0x20, 0x24),
	JD9365_COMMAND_INSTR(0x21, 0x24),
	JD9365_COMMAND_INSTR(0x22, 0x4e),
	JD9365_COMMAND_INSTR(0x24, 0xfe),

	JD9365_COMMAND_INSTR(0x37, 0x09),

	JD9365_COMMAND_INSTR(0x38, 0x04),
	JD9365_COMMAND_INSTR(0x39, 0x08),
	JD9365_COMMAND_INSTR(0x3a, 0x12),
	JD9365_COMMAND_INSTR(0x3c, 0x78),
	JD9365_COMMAND_INSTR(0x3d, 0xff),
	JD9365_COMMAND_INSTR(0x3e, 0xff),
	JD9365_COMMAND_INSTR(0x3f, 0x7f),


	JD9365_COMMAND_INSTR(0x40, 0x06),
	JD9365_COMMAND_INSTR(0x41, 0xa0),
	JD9365_COMMAND_INSTR(0x43, 0x14),
	JD9365_COMMAND_INSTR(0x44, 0x11),
	JD9365_COMMAND_INSTR(0x45, 0x24),

	JD9365_COMMAND_INSTR(0x55, 0x03),
	JD9365_COMMAND_INSTR(0x56, 0x01),
	JD9365_COMMAND_INSTR(0x57, 0x69),
	JD9365_COMMAND_INSTR(0x58, 0x0a),
	JD9365_COMMAND_INSTR(0x59, 0x0a),
	JD9365_COMMAND_INSTR(0x5a, 0x29),
	JD9365_COMMAND_INSTR(0x5b, 0x10),


	JD9365_COMMAND_INSTR(0x5d, 0x70),
	JD9365_COMMAND_INSTR(0x5e, 0x57),
	JD9365_COMMAND_INSTR(0x5f, 0x47),
	JD9365_COMMAND_INSTR(0x60, 0x3a),
	JD9365_COMMAND_INSTR(0x61, 0x35),
	JD9365_COMMAND_INSTR(0x62, 0x25),
	JD9365_COMMAND_INSTR(0x63, 0x29),
	JD9365_COMMAND_INSTR(0x64, 0x12),
	JD9365_COMMAND_INSTR(0x65, 0x29),
	JD9365_COMMAND_INSTR(0x66, 0x26),
	JD9365_COMMAND_INSTR(0x67, 0x23),
	JD9365_COMMAND_INSTR(0x68, 0x3f),
	JD9365_COMMAND_INSTR(0x69, 0x2b),
	JD9365_COMMAND_INSTR(0x6a, 0x32),
	JD9365_COMMAND_INSTR(0x6b, 0x24),
	JD9365_COMMAND_INSTR(0x6c, 0x22),
	JD9365_COMMAND_INSTR(0x6d, 0x16),
	JD9365_COMMAND_INSTR(0x6e, 0x09),
	JD9365_COMMAND_INSTR(0x6f, 0x02),
	JD9365_COMMAND_INSTR(0x70, 0x70),
	JD9365_COMMAND_INSTR(0x71, 0x57),
	JD9365_COMMAND_INSTR(0x72, 0x47),
	JD9365_COMMAND_INSTR(0x73, 0x3a),
	JD9365_COMMAND_INSTR(0x74, 0x35),
	JD9365_COMMAND_INSTR(0x75, 0x25),
	JD9365_COMMAND_INSTR(0x76, 0x29),
	JD9365_COMMAND_INSTR(0x77, 0x12),
	JD9365_COMMAND_INSTR(0x78, 0x29),
	JD9365_COMMAND_INSTR(0x79, 0x26),
	JD9365_COMMAND_INSTR(0x7a, 0x23),
	JD9365_COMMAND_INSTR(0x7b, 0x3f),
	JD9365_COMMAND_INSTR(0x7c, 0x2b),
	JD9365_COMMAND_INSTR(0x7d, 0x32),
	JD9365_COMMAND_INSTR(0x7e, 0x24),
	JD9365_COMMAND_INSTR(0x7f, 0x22),
	JD9365_COMMAND_INSTR(0x80, 0x16),
	JD9365_COMMAND_INSTR(0x81, 0x09),
	JD9365_COMMAND_INSTR(0x82, 0x02),


	JD9365_COMMAND_INSTR(0xe0, 0x02),

	JD9365_COMMAND_INSTR(0x00, 0x1e),
	JD9365_COMMAND_INSTR(0x01, 0x1f),
	JD9365_COMMAND_INSTR(0x02, 0x57),
	JD9365_COMMAND_INSTR(0x03, 0x58),
	JD9365_COMMAND_INSTR(0x04, 0x48),
	JD9365_COMMAND_INSTR(0x05, 0x4a),
	JD9365_COMMAND_INSTR(0x06, 0x44),
	JD9365_COMMAND_INSTR(0x07, 0x46),
	JD9365_COMMAND_INSTR(0x08, 0x40),
	JD9365_COMMAND_INSTR(0x09, 0x1f),
	JD9365_COMMAND_INSTR(0x0a, 0x1f),
	JD9365_COMMAND_INSTR(0x0b, 0x1f),
	JD9365_COMMAND_INSTR(0x0c, 0x1f),
	JD9365_COMMAND_INSTR(0x0d, 0x1f),
	JD9365_COMMAND_INSTR(0x0e, 0x1f),
	JD9365_COMMAND_INSTR(0x0f, 0x42),
	JD9365_COMMAND_INSTR(0x10, 0x1f),
	JD9365_COMMAND_INSTR(0x11, 0x1f),
	JD9365_COMMAND_INSTR(0x12, 0x1f),
	JD9365_COMMAND_INSTR(0x13, 0x1f),
	JD9365_COMMAND_INSTR(0x14, 0x1f),
	JD9365_COMMAND_INSTR(0x15, 0x1f),

	JD9365_COMMAND_INSTR(0x16, 0x1e),
	JD9365_COMMAND_INSTR(0x17, 0x1f),
	JD9365_COMMAND_INSTR(0x18, 0x57),
	JD9365_COMMAND_INSTR(0x19, 0x58),
	JD9365_COMMAND_INSTR(0x1a, 0x49),
	JD9365_COMMAND_INSTR(0x1b, 0x4b),
	JD9365_COMMAND_INSTR(0x1c, 0x45),
	JD9365_COMMAND_INSTR(0x1d, 0x47),
	JD9365_COMMAND_INSTR(0x1e, 0x41),
	JD9365_COMMAND_INSTR(0x55, 0x55),
	JD9365_COMMAND_INSTR(0x20, 0x1f),
	JD9365_COMMAND_INSTR(0x21, 0x55),
	JD9365_COMMAND_INSTR(0x22, 0x55),
	JD9365_COMMAND_INSTR(0x23, 0x55),
	JD9365_COMMAND_INSTR(0x24, 0x55),
	JD9365_COMMAND_INSTR(0x25, 0x43),
	JD9365_COMMAND_INSTR(0x26, 0x55),
	JD9365_COMMAND_INSTR(0x27, 0x55),
	JD9365_COMMAND_INSTR(0x28, 0x55),
	JD9365_COMMAND_INSTR(0x29, 0x55),
	JD9365_COMMAND_INSTR(0x2a, 0x55),
	JD9365_COMMAND_INSTR(0x2b, 0x55),

	JD9365_COMMAND_INSTR(0x2c, 0x55),
	JD9365_COMMAND_INSTR(0x2d, 0x1e),
	JD9365_COMMAND_INSTR(0x2e, 0x17),
	JD9365_COMMAND_INSTR(0x2f, 0x18),
	JD9365_COMMAND_INSTR(0x30, 0x07),
	JD9365_COMMAND_INSTR(0x31, 0x05),
	JD9365_COMMAND_INSTR(0x32, 0x0b),
	JD9365_COMMAND_INSTR(0x33, 0x09),
	JD9365_COMMAND_INSTR(0x34, 0x03),
	JD9365_COMMAND_INSTR(0x35, 0x55),
	JD9365_COMMAND_INSTR(0x36, 0x55),
	JD9365_COMMAND_INSTR(0x37, 0x55),
	JD9365_COMMAND_INSTR(0x38, 0x55),
	JD9365_COMMAND_INSTR(0x39, 0x55),
	JD9365_COMMAND_INSTR(0x3a, 0x55),
	JD9365_COMMAND_INSTR(0x3b, 0x01),
	JD9365_COMMAND_INSTR(0x3c, 0x55),
	JD9365_COMMAND_INSTR(0x3d, 0x55),
	JD9365_COMMAND_INSTR(0x3e, 0x55),
	JD9365_COMMAND_INSTR(0x3f, 0x55),
	JD9365_COMMAND_INSTR(0x40, 0x1f),
	JD9365_COMMAND_INSTR(0x41, 0x55),

	JD9365_COMMAND_INSTR(0x42, 0x55),
	JD9365_COMMAND_INSTR(0x43, 0x1e),
	JD9365_COMMAND_INSTR(0x44, 0x17),
	JD9365_COMMAND_INSTR(0x45, 0x18),
	JD9365_COMMAND_INSTR(0x46, 0x06),
	JD9365_COMMAND_INSTR(0x47, 0x04),
	JD9365_COMMAND_INSTR(0x48, 0x0a),
	JD9365_COMMAND_INSTR(0x49, 0x08),
	JD9365_COMMAND_INSTR(0x4a, 0x02),
	JD9365_COMMAND_INSTR(0x4b, 0x55),
	JD9365_COMMAND_INSTR(0x4c, 0x55),
	JD9365_COMMAND_INSTR(0x4d, 0x55),
	JD9365_COMMAND_INSTR(0x4e, 0x55),
	JD9365_COMMAND_INSTR(0x4f, 0x55),
	JD9365_COMMAND_INSTR(0x50, 0x1f),
	JD9365_COMMAND_INSTR(0x51, 0x00),
	JD9365_COMMAND_INSTR(0x52, 0x55),
	JD9365_COMMAND_INSTR(0x53, 0x55),
	JD9365_COMMAND_INSTR(0x54, 0x55),
	JD9365_COMMAND_INSTR(0x55, 0x55),
	JD9365_COMMAND_INSTR(0x56, 0x55),
	JD9365_COMMAND_INSTR(0x57, 0x55),

	JD9365_COMMAND_INSTR(0x58, 0x40),
	JD9365_COMMAND_INSTR(0x59, 0x00),
	JD9365_COMMAND_INSTR(0x5a, 0x00),
	JD9365_COMMAND_INSTR(0x5b, 0x30),
	JD9365_COMMAND_INSTR(0x5c, 0x07),
	JD9365_COMMAND_INSTR(0x5d, 0x30),
	JD9365_COMMAND_INSTR(0x5e, 0x01),
	JD9365_COMMAND_INSTR(0x5f, 0x02),
	JD9365_COMMAND_INSTR(0x60, 0x30),
	JD9365_COMMAND_INSTR(0x61, 0x03),
	JD9365_COMMAND_INSTR(0x62, 0x04),
	JD9365_COMMAND_INSTR(0x63, 0x6a),
	JD9365_COMMAND_INSTR(0x64, 0x6a),
	JD9365_COMMAND_INSTR(0x65, 0x35),
	JD9365_COMMAND_INSTR(0x66, 0x0d),
	JD9365_COMMAND_INSTR(0x67, 0x73),
	JD9365_COMMAND_INSTR(0x68, 0x0b),
	JD9365_COMMAND_INSTR(0x69, 0x6a),
	JD9365_COMMAND_INSTR(0x6a, 0x6a),
	JD9365_COMMAND_INSTR(0x6b, 0x08),
	JD9365_COMMAND_INSTR(0x6c, 0x00),
	JD9365_COMMAND_INSTR(0x6d, 0x04),
	JD9365_COMMAND_INSTR(0x6e, 0x00),
	JD9365_COMMAND_INSTR(0x6f, 0x88),
	JD9365_COMMAND_INSTR(0x70, 0x00),
	JD9365_COMMAND_INSTR(0x71, 0x00),
	JD9365_COMMAND_INSTR(0x72, 0x06),
	JD9365_COMMAND_INSTR(0x73, 0x7b),
	JD9365_COMMAND_INSTR(0x74, 0x00),
	JD9365_COMMAND_INSTR(0x75, 0xbc),
	JD9365_COMMAND_INSTR(0x76, 0x00),
	JD9365_COMMAND_INSTR(0x77, 0x0d),
	JD9365_COMMAND_INSTR(0x78, 0x1b),
	JD9365_COMMAND_INSTR(0x79, 0x00),
	JD9365_COMMAND_INSTR(0x7a, 0x00),
	JD9365_COMMAND_INSTR(0x7b, 0x00),
	JD9365_COMMAND_INSTR(0x7c, 0x00),
	JD9365_COMMAND_INSTR(0x7d, 0x03),
	JD9365_COMMAND_INSTR(0x7e, 0x7b),

	JD9365_COMMAND_INSTR(0xe0, 0x04),
	JD9365_COMMAND_INSTR(0x02, 0x23),
	JD9365_COMMAND_INSTR(0x09, 0x10),
	JD9365_COMMAND_INSTR(0x0e, 0x38),
	JD9365_COMMAND_INSTR(0x36, 0x49),
	JD9365_COMMAND_INSTR(0x2b, 0x08),
	JD9365_COMMAND_INSTR(0x2e, 0x03),

	JD9365_COMMAND_INSTR(0xe0, 0x00),

	JD9365_COMMAND_INSTR(0xe6, 0x02),
	JD9365_COMMAND_INSTR(0xe7, 0x06),
};

static const struct drm_display_mode umoh_9522md_1t_default_mode = {
	.clock = 73000,
	.hdisplay = 800,
	.hsync_start = 800 + 77,
	.hsync_end = 800 + 77 + 24,
	.htotal = 800 + 125,
	.vdisplay = 1280,
	.vsync_start = 1280 + 12,
	.vsync_end = 1280 + 16,
	.vtotal = 1280 + 34,

	.width_mm = 94,
	.height_mm = 151,
};

static inline struct jd9365 *panel_to_jd9365(struct drm_panel *panel)
{
	return container_of(panel, struct jd9365, panel);
}

static int jd9365_send_cmd_data(struct jd9365 *ctx, u8 cmd, u8 data)
{
	u8 buf[2] = { cmd, data };
	int ret;

	ret = mipi_dsi_dcs_write_buffer(ctx->dsi, buf, sizeof(buf));
	if (ret < 0)
		return ret;

	return 0;
}

static int jd9365_prepare(struct drm_panel *panel)
{
	struct jd9365 *ctx = panel_to_jd9365(panel);
	unsigned int i;
	int ret;

	/* Power the panel */
	ret = regulator_enable(ctx->power);
	if (ret)
		return ret;

	/* And reset it */
	gpiod_set_value(ctx->reset, 1);
	msleep(20);

	gpiod_set_value(ctx->reset, 0);
	msleep(10);

	for (i = 0; i < ctx->desc->init_length; i++) {
		const struct jd9365_instr *instr = &ctx->desc->init[i];

		ret = jd9365_send_cmd_data(ctx, instr->cmd, instr->data);

		if (ret)
			return ret;
	}

	/* Set page 0 */
	ret = jd9365_send_cmd_data(ctx, 0xe0, 0x00);
	if (ret)
		return ret;

	ret = mipi_dsi_dcs_set_tear_on(ctx->dsi, MIPI_DSI_DCS_TEAR_MODE_VBLANK);
	if (ret)
		return ret;

	ret = mipi_dsi_dcs_exit_sleep_mode(ctx->dsi);
	if (ret)
		return ret;

	return 0;
}

static int jd9365_enable(struct drm_panel *panel)
{
	struct jd9365 *ctx = panel_to_jd9365(panel);

	msleep(120);

	mipi_dsi_dcs_set_display_on(ctx->dsi);
	msleep(5);
	backlight_enable(ctx->backlight);

	return 0;
}

static int jd9365_disable(struct drm_panel *panel)
{
	struct jd9365 *ctx = panel_to_jd9365(panel);

	backlight_disable(ctx->backlight);
	return mipi_dsi_dcs_set_display_off(ctx->dsi);
}

static int jd9365_unprepare(struct drm_panel *panel)
{
	struct jd9365 *ctx = panel_to_jd9365(panel);

	mipi_dsi_dcs_enter_sleep_mode(ctx->dsi);
	regulator_disable(ctx->power);
	gpiod_set_value(ctx->reset, 1);

	return 0;
}

static int jd9365_get_modes(struct drm_panel *panel,
			    struct drm_connector *connector)
{
	struct jd9365 *ctx = panel_to_jd9365(panel);
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, ctx->desc->mode);
	if (!mode) {
		dev_err(&ctx->dsi->dev, "failed to add mode %ux%ux@%u\n",
			ctx->desc->mode->hdisplay,
			ctx->desc->mode->vdisplay,
			drm_mode_vrefresh(ctx->desc->mode));
		return -ENOMEM;
	}

	drm_mode_set_name(mode);

	mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = mode->width_mm;
	connector->display_info.height_mm = mode->height_mm;

	drm_connector_set_panel_orientation(connector, ctx->orientation);

	return 1;
}

static int jd9365_get_orientation(struct drm_panel *panel)
{
	struct jd9365 *ctx = panel_to_jd9365(panel);

	return ctx->orientation;
}

static const struct drm_panel_funcs jd9365_funcs = {
	.prepare		= jd9365_prepare,
	.unprepare		= jd9365_unprepare,
	.enable			= jd9365_enable,
	.disable		= jd9365_disable,
	.get_modes		= jd9365_get_modes,
	.get_orientation	= jd9365_get_orientation,
};

static int jd9365_dsi_probe(struct mipi_dsi_device *dsi)
{
	struct device_node *np;
	struct jd9365 *ctx;
	int err;

	ctx = devm_kzalloc(&dsi->dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;
	mipi_dsi_set_drvdata(dsi, ctx);
	ctx->dsi = dsi;
	ctx->desc = of_device_get_match_data(&dsi->dev);

	drm_panel_init(&ctx->panel, &dsi->dev, &jd9365_funcs,
		       DRM_MODE_CONNECTOR_DSI);

	ctx->power = devm_regulator_get(&dsi->dev, "power");
	if (IS_ERR(ctx->power))
		return dev_err_probe(&dsi->dev, PTR_ERR(ctx->power), "Couldn't get our power regulator\n");

	err = regulator_enable(ctx->power);
	if (err < 0)
		return dev_err_probe(&dsi->dev, err, "Failed to enable power supply\n");

	ctx->reset = devm_gpiod_get(&dsi->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset))
		return dev_err_probe(&dsi->dev, PTR_ERR(ctx->reset), "Couldn't get our reset GPIO\n");

	err = of_drm_get_panel_orientation(dsi->dev.of_node, &ctx->orientation);
	if (err)
		dev_err_probe(&dsi->dev, err, "%pOF: failed to get orientation\n", dsi->dev.of_node);

	np = of_parse_phandle(dsi->dev.of_node, "backlight", 0);
	if (np) {
		ctx->backlight = of_find_backlight_by_node(np);
		of_node_put(np);

		if (!ctx->backlight)
			return dev_err_probe(&dsi->dev, -EPROBE_DEFER, "Failed to get backlight\n");
	}

	drm_panel_add(&ctx->panel);

	dsi->mode_flags = MIPI_DSI_MODE_VIDEO_SYNC_PULSE;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->lanes = 4;

	return mipi_dsi_attach(dsi);
}

static void jd9365_dsi_remove(struct mipi_dsi_device *dsi)
{
	struct jd9365 *ctx = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);

	if (ctx->backlight)
		put_device(&ctx->backlight->dev);
}

static const struct jd9365_desc umoh_9522md_1t_desc = {
	.init = umoh_9522md_1t_init,
	.init_length = ARRAY_SIZE(umoh_9522md_1t_init),
	.mode = &umoh_9522md_1t_default_mode,
};

static const struct jd9365_desc umo_9399md_4t_desc = {
	.init = umo_9399md_4t_init,
	.init_length = ARRAY_SIZE(umo_9399md_4t_init),
	.mode = &umo_9399md_4t_default_mode,
};

static const struct of_device_id jd9365_of_match[] = {
	{ .compatible = "urt,umo-9399md-4t", .data = &umo_9399md_4t_desc, },
	{ .compatible = "urt,umoh-9522md-1t", .data = &umoh_9522md_1t_desc, },
	{ }
};
MODULE_DEVICE_TABLE(of, jd9365_of_match);

static struct mipi_dsi_driver jd9365_dsi_driver = {
	.probe		= jd9365_dsi_probe,
	.remove		= jd9365_dsi_remove,
	.driver = {
		.name		= "jd9365-dsi",
		.of_match_table	= jd9365_of_match
	},
};
module_mipi_dsi_driver(jd9365_dsi_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("Jadard JD9365 Controller Driver");
MODULE_LICENSE("GPL v2");
