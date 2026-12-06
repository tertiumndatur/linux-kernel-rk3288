/*
 * Copyright (C) 2019 InMusic Brands.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

#define SET_PAGE		0xe0

// Page 0 registers
#define SETDSISETUP		0x80
#define PASSWORD(x)		(0xe1 + (x))

// Page 1 registers
#define VCOM_SET(x)		(0x00 + (x))
#define VCOM_R_SET(x)		(0x03 + (x))
#define GAMMA_SET(x)		(0x17 + (x))
#define GATE_POWER_SET(x)	(0x1f + (x))
#define SETPANEL		0x37
#define SETRGBCYC(x)		(0x38 + (x))
#define SET_TCON(x)		(0x40 + (x))
#define DCDC_SEL(x)		(0x55 + (x))
#define SET_GAMMA(x)		(0x5d + (x))

// Page 2 registers
#define SET_GIP_L(x)		(0x00 + (x))
#define SET_GIP_R(x)		(0x16 + (x))
#define SETGIP1(x)		(0x58 + (x))

// Page 3 registers
#define PWM_CTRL		0x98

// Page 4 registers
#define SETMIPI		0x2d

struct umo_panel {
	struct drm_panel base;
	struct mipi_dsi_device *link;

	struct backlight_device *backlight;
	struct regulator *supply;
	struct gpio_desc *reset_gpio;

	bool prepared;
	bool enabled;

	const struct drm_display_mode *mode;
	enum drm_panel_orientation orientation;
};

static inline struct umo_panel *to_umo_panel(struct drm_panel *panel)
{
	return container_of(panel, struct umo_panel, base);
}

static int umo_panel_disable(struct drm_panel *panel)
{
	struct umo_panel *umo = to_umo_panel(panel);
	int err;

	if (!umo->enabled)
		return 0;

	if (umo->backlight) {
		umo->backlight->props.power = FB_BLANK_POWERDOWN;
		backlight_update_status(umo->backlight);
	}

	umo->link->mode_flags &= ~MIPI_DSI_MODE_LPM;

	err = mipi_dsi_dcs_set_display_off(umo->link);
	if (err < 0)
		dev_err(panel->dev, "failed to set display off: %d\n", err);

	msleep(120);

	umo->enabled = false;

	return 0;
}

static int umo_panel_unprepare(struct drm_panel *panel)
{
	struct umo_panel *umo = to_umo_panel(panel);
	int err;

	if (!umo->prepared)
		return 0;

	umo->link->mode_flags |= MIPI_DSI_MODE_LPM;

	err = mipi_dsi_dcs_enter_sleep_mode(umo->link);
	if (err < 0)
		dev_err(panel->dev, "failed to enter sleep mode: %d\n", err);

	gpiod_set_value_cansleep(umo->reset_gpio, 1);

	regulator_disable(umo->supply);

	umo->prepared = false;

	return 0;
}

static int umo_panel_prepare_1(struct drm_panel *panel)
{
	struct umo_panel *umo = to_umo_panel(panel);
	int err;

	msleep(15);
	gpiod_set_value_cansleep(umo->reset_gpio, 0);
	msleep(5);

	umo->link->mode_flags |= MIPI_DSI_MODE_LPM;

#define set_register(reg, val) \
	do { \
		const u8 x[] = { (reg), (val) }; \
		err = mipi_dsi_dcs_write_buffer(umo->link, x, ARRAY_SIZE(x)); \
		if (err < 0) { \
			dev_err(panel->dev, "failed to send " #reg "=" #val ": %d\n", err); \
			return err; \
		} \
	} while (0)

	//Page0
	set_register(0xE0,0x00);		// SET_PAGE: select page 0

	//--- PASSWORD  ----//
	set_register(0xE1,0x93);		// 3 password registers permit access to all in-house registers
	set_register(0xE2,0x65);
	set_register(0xE3,0xF8);

	set_register(0x80,0x03);		// SETDSISETUP: 3 => 4 lanes

	//--- Page1  ----//
	set_register(0xE0,0x01);		// SET_PAGE: select page 1

	//Set VCOM
	set_register(0x00,0x00);		// VCOM_SET: VCOM = 0x6F => -0.81V
	set_register(0x01,0x6F);		// ... continued

	//Set Gamma Power, VGMP,VGMN,VGSP,VGSN
	set_register(0x17,0x00);		// GAMMA_SET (6 registers)
	set_register(0x18,0xAF);
	set_register(0x19,0x01);
	set_register(0x1A,0x00);
	set_register(0x1B,0xAF);
	set_register(0x1C,0x01);

	//Set Gate Power
	set_register(0x1F,0x3E);		// GATE_POWER_SET (4 registers)
	set_register(0x20,0x28);
	set_register(0x21,0x28);
	set_register(0x22,0x7E);

	//SETSTBA
	set_register(0x35,0x26);		// SETSTBA

	//SETPANEL
	set_register(0x37,0x09);		// SETPANEL: s/d scan S2400 -> S1, BGR

	//SET RGBCYC
	set_register(0x38,0x04);		// SETRGBCYC (8 registers)
	set_register(0x39,0x00);
	set_register(0x3A,0x01);
	set_register(0x3C,0x7C);
	set_register(0x3D,0xFF);
	set_register(0x3E,0xFF);
	set_register(0x3F,0x7F);
	//Set TCON
	set_register(0x40,0x06);		// SET TCON (13 registers, only 5 written here)
	set_register(0x41,0xA0);
	set_register(0x42,0x81);
	set_register(0x43,0x08);
	set_register(0x44,0x0B);
	set_register(0x45,0x28);
	//--- power voltage  ----//
	set_register(0x55,0x0F);		// DCDC_SEL
	set_register(0x57,0x69);
	set_register(0x59,0x0A);
	set_register(0x5A,0x28);
	set_register(0x5B,0x14);
	//--- Gamma  ----//
	set_register(0x5D,0x7C);		// SET_GAMMA
	set_register(0x5E,0x65);
	set_register(0x5F,0x55);
	set_register(0x60,0x47);
	set_register(0x61,0x43);
	set_register(0x62,0x32);
	set_register(0x63,0x34);
	set_register(0x64,0x1C);
	set_register(0x65,0x33);
	set_register(0x66,0x31);
	set_register(0x67,0x30);
	set_register(0x68,0x4E);
	set_register(0x69,0x3D);
	set_register(0x6A,0x44);

	set_register(0x6B,0x35);
	set_register(0x6C,0x31);
	set_register(0x6D,0x23);
	set_register(0x6E,0x11);
	set_register(0x6F,0x00);
	set_register(0x70,0x7C);
	set_register(0x71,0x65);
	set_register(0x72,0x55);
	set_register(0x73,0x47);
	set_register(0x74,0x43);
	set_register(0x75,0x32);
	set_register(0x76,0x34);
	set_register(0x77,0x1C);
	set_register(0x78,0x33);
	set_register(0x79,0x31);
	set_register(0x7A,0x30);
	set_register(0x7B,0x4E);
	set_register(0x7C,0x3C);
	set_register(0x7D,0x44);
	set_register(0x7E,0x35);
	set_register(0x7F,0x31);
	set_register(0x80,0x23);
	set_register(0x81,0x11);
	set_register(0x82,0x00);

	//Page2, for GIP
	set_register(0xE0,0x02);		// SET_PAGE: select page 2

	//GIP_L Pin mapping
	set_register(0x00,0x1E);
	set_register(0x01,0x1E);
	set_register(0x02,0x41);
	set_register(0x03,0x41);
	set_register(0x04,0x43);
	set_register(0x05,0x43);
	set_register(0x06,0x1F);
	set_register(0x07,0x1F);
	set_register(0x08,0x35);

	set_register(0x09,0x1F);
	set_register(0x0A,0x15);
	set_register(0x0B,0x15);
	set_register(0x0C,0x47);
	set_register(0x0D,0x47);
	set_register(0x0E,0x47);
	set_register(0x0F,0x45);
	set_register(0x10,0x45);
	set_register(0x11,0x4B);
	set_register(0x12,0x4B);
	set_register(0x13,0x49);
	set_register(0x14,0x49);
	set_register(0x15,0x1F);

	//GIP_R Pin mapping
	set_register(0x16,0x1E);
	set_register(0x17,0x1E);
	set_register(0x18,0x40);
	set_register(0x19,0x40);
	set_register(0x1A,0x42);
	set_register(0x1B,0x42);
	set_register(0x1C,0x1F);
	set_register(0x1D,0x1F);
	set_register(0x1E,0x35);
	set_register(0x1F,0x1F);
	set_register(0x20,0x15);
	set_register(0x21,0x15);
	set_register(0x22,0x1F);
	set_register(0x23,0x46);
	set_register(0x24,0x46);
	set_register(0x25,0x44);
	set_register(0x26,0x44);
	set_register(0x27,0x4A);
	set_register(0x28,0x4A);
	set_register(0x29,0x48);
	set_register(0x2A,0x48);
	set_register(0x2B,0x1F);

	//GIP Timing
	set_register(0x58,0x40);
	set_register(0x5B,0x30);
	set_register(0x5C,0x03);
	set_register(0x5D,0x30);
	set_register(0x5E,0x01);
	set_register(0x5F,0x02);
	set_register(0x63,0x14);
	set_register(0x64,0x6A);
	set_register(0x67,0x73);
	set_register(0x68,0x05);
	set_register(0x69,0x14);
	set_register(0x6A,0x6A);
	set_register(0x6B,0x08);

	set_register(0x6C,0x00);
	set_register(0x6D,0x00);
	set_register(0x6E,0x00);
	set_register(0x6F,0x88);
	set_register(0x77,0xDD);
	set_register(0x79,0x0E);
	set_register(0x7A,0x03);
	set_register(0x7D,0x14);
	set_register(0x7E,0x6A);

	//Page4
	set_register(0xE0,0x04);		// SET_PAGE: select page 4
	set_register(0x09,0x11);
	set_register(0x0E,0x48);
	set_register(0x2B,0x2B);
	set_register(0x2D,0x03);
	set_register(0x2E,0x44);

	//Page0
	set_register(0xE0,0x00);		// SET_PAGE: select page 0
	set_register(0xE6,0x02);		// SET_WD: Display off when watchdog alarms
	set_register(0xE7,0x0C);		// SET_WD: Watchdog timer = 12 * 512osc

#undef set_register

	err = mipi_dsi_dcs_exit_sleep_mode(umo->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to exit sleep mode: %d\n", err);
		return err;
	}

	msleep(300);

	err = mipi_dsi_dcs_set_display_on(umo->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to set display on: %d\n", err);
		return err;
	}

	return 0;
}

static int umo_panel_prepare(struct drm_panel *panel)
{
	struct umo_panel *umo = to_umo_panel(panel);
	int err;

	if (umo->prepared)
		return 0;

	gpiod_set_value_cansleep(umo->reset_gpio, 1);

	err = regulator_enable(umo->supply);
	if (err < 0)
		return err;

	err = umo_panel_prepare_1(panel);
	if (err)
		goto poweroff;

	msleep(5);

	umo->prepared = true;

	return 0;

poweroff:
	regulator_disable(umo->supply);
	return err;
}

static int umo_panel_enable(struct drm_panel *panel)
{
	struct umo_panel *umo = to_umo_panel(panel);

	if (umo->enabled)
		return 0;

	msleep(87);

	if (umo->backlight) {
		umo->backlight->props.power = FB_BLANK_UNBLANK;
		backlight_update_status(umo->backlight);
	}

	umo->enabled = true;

	return 0;
}

static const struct drm_display_mode default_mode = {
	.clock = 73000,
	.hdisplay = 800,
	.hsync_start = 800 + 78,
	.hsync_end = 800 + 78 + 24,
	.htotal = 800 + 78 + 24 + 36,
	.vdisplay = 1280,
	.vsync_start = 1280 + 2,
	.vsync_end = 1280 + 2 + 2,
	.vtotal = 1280 + 2 + 2 + 6,
};

static int umo_panel_get_modes(struct drm_panel *panel,
			       struct drm_connector *connector)
{
	struct umo_panel *umo = to_umo_panel(panel);
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &default_mode);
	if (!mode) {
		dev_err(panel->dev, "failed to add mode %ux%ux@%u\n",
			default_mode.hdisplay, default_mode.vdisplay,
			drm_mode_vrefresh(&default_mode));
		return -ENOMEM;
	}

	drm_mode_set_name(mode);

	mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = 94;
	connector->display_info.height_mm = 150;

	drm_connector_set_panel_orientation(connector, umo->orientation);

	return 1;
}

static int umo_panel_get_orientation(struct drm_panel *panel)
{
	struct umo_panel *umo = to_umo_panel(panel);

	return umo->orientation;
}

static const struct drm_panel_funcs umo_panel_funcs = {
	.disable = umo_panel_disable,
	.unprepare = umo_panel_unprepare,
	.prepare = umo_panel_prepare,
	.enable = umo_panel_enable,
	.get_modes = umo_panel_get_modes,
	.get_orientation = umo_panel_get_orientation,
};

static const struct of_device_id umo_of_match[] = {
	{ .compatible = "urt,umo-9399md-1t", },
	{ }
};
MODULE_DEVICE_TABLE(of, umo_of_match);

static int umo_panel_add(struct umo_panel *umo)
{
	struct device *dev = &umo->link->dev;
	struct device_node *np;
	int err;

	umo->mode = &default_mode;

	umo->supply = devm_regulator_get(dev, "power");
	if (IS_ERR(umo->supply))
		return dev_err_probe(dev, PTR_ERR(umo->supply), "Failed to get power-supply\n");

	err = regulator_enable(umo->supply);
	if (err < 0)
		return dev_err_probe(dev, err, "Failed to enable power-supply\n");

	umo->reset_gpio = devm_gpiod_get_optional(dev, "reset",
						  GPIOD_OUT_LOW);
	if (IS_ERR(umo->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(umo->reset_gpio), "Failed to request reset gpio\n");

	err = of_drm_get_panel_orientation(dev->of_node, &umo->orientation);
	if (err)
		return dev_err_probe(dev, err, "%pOF: failed to get orientation\n", dev->of_node);

	np = of_parse_phandle(dev->of_node, "backlight", 0);
	if (np) {
		umo->backlight = of_find_backlight_by_node(np);
		of_node_put(np);

		if (!umo->backlight)
			return dev_err_probe(dev, -EPROBE_DEFER, "Failed to get backlight\n");
	}

	drm_panel_init(&umo->base, dev, &umo_panel_funcs, DRM_MODE_CONNECTOR_DSI);
	drm_panel_add(&umo->base);

	return 0;
}

static void umo_panel_del(struct umo_panel *umo)
{
	if (umo->base.dev)
		drm_panel_remove(&umo->base);

	if (umo->backlight)
		put_device(&umo->backlight->dev);
}

static int umo_panel_probe(struct mipi_dsi_device *dsi)
{
	struct umo_panel *umo;
	int err;

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE | MIPI_DSI_MODE_LPM;

	umo = devm_kzalloc(&dsi->dev, sizeof(*umo), GFP_KERNEL);
	if (!umo)
		return -ENOMEM;

	mipi_dsi_set_drvdata(dsi, umo);

	umo->link = dsi;

	err = umo_panel_add(umo);
	if (err < 0)
		return err;

	err = mipi_dsi_attach(dsi);
	return err;
}

static void umo_panel_remove(struct mipi_dsi_device *dsi)
{
	struct umo_panel *umo = mipi_dsi_get_drvdata(dsi);
	int err;

	err = umo_panel_unprepare(&umo->base);
	if (err < 0)
		dev_err(&dsi->dev, "failed to unprepare panel: %d\n", err);

	err = umo_panel_disable(&umo->base);
	if (err < 0)
		dev_err(&dsi->dev, "failed to disable panel: %d\n", err);

	err = mipi_dsi_detach(dsi);
	if (err < 0)
		dev_err(&dsi->dev, "failed to detach from DSI host: %d\n", err);

	umo_panel_del(umo);
}

static void umo_panel_shutdown(struct mipi_dsi_device *dsi)
{
	struct umo_panel *umo = mipi_dsi_get_drvdata(dsi);

	umo_panel_unprepare(&umo->base);
	umo_panel_disable(&umo->base);
}

static struct mipi_dsi_driver umo_panel_driver = {
	.driver = {
		.name = "panel-urt-umo-9399md-1t",
		.of_match_table = umo_of_match,
	},
	.probe = umo_panel_probe,
	.remove = umo_panel_remove,
	.shutdown = umo_panel_shutdown,
};
module_mipi_dsi_driver(umo_panel_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("URT UMO-9399-1T panel driver");
MODULE_LICENSE("GPL v2");
