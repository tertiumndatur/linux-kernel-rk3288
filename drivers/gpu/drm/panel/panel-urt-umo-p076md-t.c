/*
 * Copyright (C) 2016 InMusic Brands.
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

#include <drm/drm_crtc.h>
#include <drm/drm_device.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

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

	msleep(50);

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

	msleep(50);
	gpiod_set_value_cansleep(umo->reset_gpio, 1);
	msleep(12);

	regulator_disable(umo->supply);

	umo->prepared = false;

	return 0;
}

static u8 init0[] = { 0xb0, 0x00 };
static u8 init1[] = { 0xb9, 0xff, 0x83, 0x94 };
static u8 init2[] = { 0xb1, 0x64, 0x10, 0x30, 0x44, 0x34, 0x11, 0xf1, 0x81, 0x70, 0xd9, 0x34, 0x80, 0xc0, 0xd2, 0x1f };
static u8 init3[] = { 0xb2, 0x45, 0x64, 0x0f, 0x09, 0x40, 0x1c, 0x08, 0x08, 0x1c, 0x4d, 0x00, 0x00 };
static u8 init4[] = { 0xb4, 0x00, 0xff, 0x18, 0x60, 0x60, 0x60, 0x00, 0x00, 0x01, 0x30, 0x04, 0x68, 0x18, 0x60, 0x60, 0x60, 0x00, 0x00, 0x01, 0x30, 0x04, 0x68 };
static u8 init5[] = { 0xb6, 0x73, 0x73 };
static u8 init6[] = { 0xcc, 0x09 };
static u8 init7[] = { 0xd3, 0x00, 0x08, 0x00, 0x01, 0x07, 0x00, 0x08, 0x32, 0x10, 0x0a, 0x00, 0x05, 0x00, 0x20, 0x0a, 0x05, 0x09, 0x00, 0x32, 0x10, 0x08, 0x00, 0x11, 0x11, 0x0d, 0x07, 0x23, 0x0d, 0x07, 0x47, 0x0d, 0x08 };
static u8 init8[] = { 0xd5, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x03, 0x03, 0x03, 0x03, 0x02, 0x02, 0x02, 0x02, 0x20, 0x20, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x21, 0x21, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18 };
static u8 init9[] = { 0xe0, 0x01, 0x09, 0x0b, 0x26, 0x2a, 0x2e, 0x14, 0x34, 0x05, 0x09, 0x0b, 0x16, 0x0e, 0x12, 0x14, 0x12, 0x14, 0x07, 0x13, 0x15, 0x17, 0x01, 0x09, 0x0b, 0x26, 0x2a, 0x2e, 0x14, 0x34, 0x05, 0x09, 0x0b, 0x16, 0x0e, 0x11, 0x14, 0x12, 0x14, 0x07, 0x13, 0x15, 0x17 };
static u8 init10[] = { 0xd9, 0x00, 0x01, 0x02, 0x07, 0x0c };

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

	msleep(15);
	gpiod_set_value_cansleep(umo->reset_gpio, 0);
	msleep(180);

	umo->link->mode_flags |= MIPI_DSI_MODE_LPM;

#define do_init(x) \
	err = mipi_dsi_dcs_write_buffer(umo->link, x, ARRAY_SIZE(x)); \
	if (err < 0) { \
		dev_err(panel->dev, "failed to send " #x ": %d\n", err); \
		goto poweroff; \
	}

	do_init(init0);
	do_init(init1);
	do_init(init2);
	do_init(init3);
	do_init(init4);
	do_init(init5);
	do_init(init6);
	do_init(init7);
	do_init(init8);
	do_init(init9);
	do_init(init10);

#undef do_init

	err = mipi_dsi_dcs_exit_sleep_mode(umo->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to exit sleep mode: %d\n", err);
		goto poweroff;
	}

	msleep(10);

	err = mipi_dsi_dcs_set_display_on(umo->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to set display on: %d\n", err);
		goto poweroff;
	}

	msleep(1);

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
	.clock = 74250,
	.hdisplay = 800,
	.hsync_start = 800 + 76,
	.hsync_end = 800 + 94,
	.htotal = 800 + 170,
	.vdisplay = 1280,
	.vsync_start = 1280 + 4,
	.vsync_end = 1280 + 6,
	.vtotal = 1280 + 10,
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
	{ .compatible = "urt,umo-p076md-t", },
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
		return dev_err_probe(dev, PTR_ERR(umo->supply), "Failed to get power supply\n");

	err = regulator_enable(umo->supply);
	if (err < 0)
		return dev_err_probe(dev, err, "Failed to enable power supply\n");

	umo->reset_gpio = devm_gpiod_get_optional(dev, "reset",
						  GPIOD_OUT_LOW);
	if (IS_ERR(umo->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(umo->reset_gpio), "failed to request GPIO\n");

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
		.name = "panel-urt-umo-p076md-t",
		.of_match_table = umo_of_match,
	},
	.probe = umo_panel_probe,
	.remove = umo_panel_remove,
	.shutdown = umo_panel_shutdown,
};
module_mipi_dsi_driver(umo_panel_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("URT UMO-P076MD-T panel driver");
MODULE_LICENSE("GPL v2");
