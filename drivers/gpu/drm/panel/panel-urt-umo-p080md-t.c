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
#include <linux/of_device.h>
#include <linux/regulator/consumer.h>

#include <drm/drm_device.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

struct hx8260_instr {
	u8 reg;
	u8 data;
};

struct hx8260_desc {
	const struct hx8260_instr *init;
	const size_t init_length;
};

struct umo_panel {
	struct drm_panel base;
	struct mipi_dsi_device *link;
	const struct hx8260_desc *desc;

	struct backlight_device *backlight;
	struct regulator *supply;
	struct gpio_desc *reset_gpio;

	bool prepared;
	bool enabled;

	const struct drm_display_mode *mode;
	enum drm_panel_orientation orientation;
};

static const struct hx8260_instr umo_p080md_t_init[] = {
	{ 0xb0, 0x00 },
	{ 0xb1, 0x60 },
	{ 0xb2, 0x4b },
	{ 0xb3, 0x68 },
	{ 0xb7, 0x73 },
	{ 0xba, 0xab },
	{ 0xbb, 0xe8 },
	{ 0xbe, 0x3f },
	{ 0xbd, 0xff },

	{ 0xc3, 0x70 },
	{ 0xc4, 0x19 },
	{ 0xc5, 0xb9 },
	{ 0xc6, 0x19 },
	{ 0xc7, 0x17 },
	{ 0xca, 0x00 },
	{ 0xcb, 0x3f },
	{ 0xcc, 0x30 },
	{ 0xcd, 0x27 },
	{ 0xce, 0x27 },
	{ 0xcf, 0x16 },

	{ 0xd0, 0x0e },
	{ 0xd1, 0x0e },
	{ 0xd2, 0x13 },
	{ 0xd3, 0x14 },
	{ 0xd4, 0x14 },
	{ 0xd5, 0x0a },
	{ 0xd6, 0x3f },
	{ 0xd7, 0x30 },
	{ 0xd8, 0x27 },
	{ 0xd9, 0x27 },
	{ 0xda, 0x16 },
	{ 0xdb, 0x0e },
	{ 0xdc, 0x0e },
	{ 0xdd, 0x13 },
	{ 0xde, 0x14 },
	{ 0xdf, 0x14 },

	{ 0xe0, 0x0a },
	{ 0xe5, 0x52 },

	{ 0xb0, 0x02 },
	{ 0xb1, 0x25 },
	{ 0xb2, 0x00 },
	{ 0xb3, 0x11 },
	{ 0xb4, 0x12 },
	{ 0xb5, 0x09 },
	{ 0xb6, 0x0b },
	{ 0xb7, 0x05 },
	{ 0xb8, 0x07 },
	{ 0xb9, 0x01 },
	{ 0xba, 0x00 },
	{ 0xbb, 0x00 },
	{ 0xbc, 0x00 },
	{ 0xbd, 0x00 },
	{ 0xbe, 0x00 },
	{ 0xbf, 0x00 },

	{ 0xc0, 0x03 },
	{ 0xc1, 0x00 },
	{ 0xc2, 0x00 },
	{ 0xc3, 0x00 },
	{ 0xc4, 0x00 },
	{ 0xc5, 0x00 },
	{ 0xc6, 0x00 },
	{ 0xc7, 0x25 },
	{ 0xc8, 0x00 },
	{ 0xc9, 0x11 },
	{ 0xca, 0x12 },
	{ 0xcb, 0x0a },
	{ 0xcc, 0x0c },
	{ 0xcd, 0x06 },
	{ 0xce, 0x08 },
	{ 0xcf, 0x02 },

	{ 0xd0, 0x00 },
	{ 0xd1, 0x00 },
	{ 0xd2, 0x00 },
	{ 0xd3, 0x00 },
	{ 0xd4, 0x00 },
	{ 0xd5, 0x00 },
	{ 0xd6, 0x04 },
	{ 0xd7, 0x00 },
	{ 0xd8, 0x00 },
	{ 0xd9, 0x00 },
	{ 0xda, 0x00 },
	{ 0xdb, 0x00 },
	{ 0xdc, 0x00 },

	{ 0xb0, 0x03 },
	{ 0xb6, 0x10 },
	{ 0xba, 0x21 },
	{ 0xbe, 0x21 },

	{ 0xc3, 0x03 },
	{ 0xc4, 0x0a },
	{ 0xc5, 0x03 },
	{ 0xc6, 0x06 },
	{ 0xc7, 0x01 },
	{ 0xca, 0x3c },
	{ 0xcb, 0x04 },
	{ 0xcc, 0x05 },
};

static const struct hx8260_instr umo_9138md_8t_init[] = {
	{ 0xb0, 0x00 },
	{ 0xb1, 0x51 },
	{ 0xb2, 0x4b },
	{ 0xb3, 0x48 },
	{ 0xba, 0xab },
	{ 0xbb, 0x68 },
	{ 0xbe, 0x32 },
	{ 0xbf, 0x14 },

	{ 0xc4, 0x10 },
	{ 0xc6, 0x10 },
	{ 0xc8, 0x00 },

	{ 0xb0, 0x02 },
	{ 0xb1, 0x25 },
	{ 0xb2, 0x00 },
	{ 0xb3, 0x11 },
	{ 0xb4, 0x12 },
	{ 0xb5, 0x05 },
	{ 0xb6, 0x07 },
	{ 0xb7, 0x09 },
	{ 0xb8, 0x0b },
	{ 0xb9, 0x01 },
	{ 0xba, 0x00 },
	{ 0xbb, 0x00 },
	{ 0xbc, 0x00 },
	{ 0xbd, 0x00 },
	{ 0xbe, 0x00 },
	{ 0xbf, 0x00 },

	{ 0xc0, 0x0e },
	{ 0xc1, 0x00 },
	{ 0xc2, 0x00 },
	{ 0xc3, 0x00 },
	{ 0xc4, 0x00 },
	{ 0xc5, 0x00 },
	{ 0xc6, 0x00 },
	{ 0xc7, 0x25 },
	{ 0xc8, 0x00 },
	{ 0xc9, 0x11 },
	{ 0xca, 0x12 },
	{ 0xcb, 0x06 },
	{ 0xcc, 0x08 },
	{ 0xcd, 0x0a },
	{ 0xce, 0x0c },
	{ 0xcf, 0x02 },

	{ 0xd0, 0x00 },
	{ 0xd1, 0x00 },
	{ 0xd2, 0x00 },
	{ 0xd3, 0x00 },
	{ 0xd4, 0x00 },
	{ 0xd5, 0x00 },
	{ 0xd6, 0x0f },
	{ 0xd7, 0x00 },
	{ 0xd8, 0x00 },
	{ 0xd9, 0x00 },
	{ 0xda, 0x00 },
	{ 0xdb, 0x00 },
	{ 0xdc, 0x00 },
	{ 0xdd, 0x00 },

	{ 0xb0, 0x03 },
	{ 0xb2, 0x01 },
	{ 0xb6, 0x1a },
	{ 0xb7, 0x00 },
	{ 0xb8, 0x00 },
	{ 0xb9, 0x00 },
	{ 0xba, 0x00 },
	{ 0xbd, 0x00 },
	{ 0xbe, 0x00 },

	{ 0xc3, 0x03 },
	{ 0xc4, 0x04 },
	{ 0xc5, 0x03 },
	{ 0xc6, 0x02 },
	{ 0xc7, 0x40 },
	{ 0xca, 0x3c },
	{ 0xcb, 0x14 },
	{ 0xcc, 0x00 },
	{ 0xcf, 0x00 },
	{ 0xd0, 0x00 },
	{ 0xd2, 0x03 },
	{ 0xd4, 0x00 },
	{ 0xd5, 0x01 },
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

static int umo_panel_prepare(struct drm_panel *panel)
{
	struct umo_panel *umo = to_umo_panel(panel);
	size_t i;
	int err;

	if (umo->prepared)
		return 0;

	gpiod_set_value_cansleep(umo->reset_gpio, 1);

	err = regulator_enable(umo->supply);
	if (err < 0)
		return err;

	msleep(5);
	gpiod_set_value_cansleep(umo->reset_gpio, 0);
	msleep(6);

	umo->link->mode_flags |= MIPI_DSI_MODE_LPM;

	for (i = 0; i < umo->desc->init_length; i++) {
		const struct hx8260_instr *instr = &umo->desc->init[i];
		const u8 buf[2] = { instr->reg, instr->data };

		err = mipi_dsi_dcs_write_buffer(umo->link, buf, sizeof(buf));
		if (err < 0)
			return err;
	}

	err = mipi_dsi_dcs_exit_sleep_mode(umo->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to exit sleep mode: %d\n", err);
		goto poweroff;
	}

	msleep(120);

	err = mipi_dsi_dcs_set_display_on(umo->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to set display on: %d\n", err);
		goto poweroff;
	}

	msleep(120);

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

	mdelay(84);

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
	.hsync_start = 800 + 77,
	.hsync_end = 800 + 77 + 24,
	.htotal = 800 + 125,
	.vdisplay = 1280,
	.vsync_start = 1280 + 18,
	.vsync_end = 1280 + 22,
	.vtotal = 1280 + 34,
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

	connector->display_info.width_mm = 135;
	connector->display_info.height_mm = 216;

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

static const struct hx8260_desc umo_p080md_t_desc = {
	.init = umo_p080md_t_init,
	.init_length = ARRAY_SIZE(umo_p080md_t_init),
};

static const struct hx8260_desc umo_9138md_8t_desc = {
	.init = umo_9138md_8t_init,
	.init_length = ARRAY_SIZE(umo_9138md_8t_init),
};

static const struct of_device_id umo_of_match[] = {
	{ .compatible = "urt,umo-p080md-t", .data = &umo_p080md_t_desc },
	{ .compatible = "urt,umo-9138md-8t", .data = &umo_9138md_8t_desc },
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
	umo->desc = of_device_get_match_data(&dsi->dev);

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
		.name = "panel-urt-umo-p080md-t",
		.of_match_table = umo_of_match,
	},
	.probe = umo_panel_probe,
	.remove = umo_panel_remove,
	.shutdown = umo_panel_shutdown,
};
module_mipi_dsi_driver(umo_panel_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("URT UMO-P080MD-T panel driver");
MODULE_LICENSE("GPL v2");
