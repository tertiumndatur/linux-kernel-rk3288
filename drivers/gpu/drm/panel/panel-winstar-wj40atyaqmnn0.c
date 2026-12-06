/*
 * Copyright (C) 2018 InMusic Brands.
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

struct winstar_panel {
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

static inline struct winstar_panel *to_winstar_panel(struct drm_panel *panel)
{
	return container_of(panel, struct winstar_panel, base);
}

static int winstar_panel_disable(struct drm_panel *panel)
{
	struct winstar_panel *winstar = to_winstar_panel(panel);
	int err;

	if (!winstar->enabled)
		return 0;

	if (winstar->backlight) {
		winstar->backlight->props.power = FB_BLANK_POWERDOWN;
		backlight_update_status(winstar->backlight);
	}

	winstar->link->mode_flags &= ~MIPI_DSI_MODE_LPM;

	err = mipi_dsi_dcs_set_display_off(winstar->link);
	if (err < 0)
		dev_err(panel->dev, "failed to set display off: %d\n", err);

	winstar->enabled = false;

	return 0;
}

static int winstar_panel_unprepare(struct drm_panel *panel)
{
	struct winstar_panel *winstar = to_winstar_panel(panel);
	int err;

	if (!winstar->prepared)
		return 0;

	winstar->link->mode_flags |= MIPI_DSI_MODE_LPM;

	err = mipi_dsi_dcs_enter_sleep_mode(winstar->link);
	if (err < 0)
		dev_err(panel->dev, "failed to enter sleep mode: %d\n", err);

	msleep(120);
	gpiod_set_value_cansleep(winstar->reset_gpio, 1);
	msleep(1);

	regulator_disable(winstar->supply);

	winstar->prepared = false;

	return 0;
}

static int winstar_panel_prepare(struct drm_panel *panel)
{
	struct winstar_panel *winstar = to_winstar_panel(panel);
	int err;

	if (winstar->prepared)
		return 0;

	gpiod_set_value_cansleep(winstar->reset_gpio, 1);

	err = regulator_enable(winstar->supply);
	if (err < 0)
		return err;

	msleep(1);
	gpiod_set_value_cansleep(winstar->reset_gpio, 0);
	msleep(5);

	winstar->link->mode_flags |= MIPI_DSI_MODE_LPM;

#define do_init(...)	do { \
	static const u8 cmd[] = { __VA_ARGS__ }; \
	err = mipi_dsi_dcs_write_buffer(winstar->link, cmd, ARRAY_SIZE(cmd)); \
	if (err < 0) { \
		dev_err(panel->dev, "failed to send 0x%02x: %d\n", cmd[0], err); \
		goto poweroff; \
	} \
} while (0)

	do_init(0xff, 0x77, 0x01, 0x00, 0x00, 0x10);
	do_init(0xc0, 0x63, 0x00);
	do_init(0xc1, 0x11, 0x02);
	do_init(0xc2, 0x31, 0x00);
	do_init(0xcc, 0x10);
	do_init(0xb0, 0x00, 0x05, 0x0f, 0x0d, 0x13, 0x07, 0x01, 0x08, 0x09, 0x1e, 0x05, 0x12, 0x10, 0xa7, 0x2f, 0x18);
	do_init(0xb1, 0x00, 0x0f, 0x17, 0x0c, 0x0d, 0x05, 0x01, 0x08, 0x08, 0x1e, 0x05, 0x13, 0x11, 0xa7, 0x2f, 0x18);

	do_init(0xff, 0x77, 0x01, 0x00, 0x00, 0x11);
	do_init(0xb0, 0x4d);
	do_init(0xb1, 0x4f);
	do_init(0xb2, 0x07);
	do_init(0xb3, 0x80);
	do_init(0xb5, 0x47);
	do_init(0xb7, 0x85);
	do_init(0xb8, 0x21);
	do_init(0xb9, 0x10);
	do_init(0xc1, 0x78);
	do_init(0xc2, 0x78);
	do_init(0xd0, 0x88);

	msleep(100);

	do_init(0xe0, 0x00, 0x00, 0x02);
	do_init(0xe1, 0x08, 0x00, 0x0a, 0x00, 0x07, 0x00, 0x09, 0x00, 0x00, 0x33, 0x33);
	do_init(0xe2, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
	do_init(0xe3, 0x00, 0x00, 0x33, 0x33);
	do_init(0xe4, 0x44, 0x44);
	do_init(0xe5, 0x0e, 0x2d, 0xa0, 0xa0, 0x10, 0x2d, 0xa0, 0xa0, 0x0a, 0x2d, 0xa0, 0xa0, 0x0c, 0x2d, 0xa0, 0xa0);
	do_init(0xe6, 0x00, 0x00, 0x33, 0x33);
	do_init(0xe7, 0x44, 0x44);
	do_init(0xe8, 0x0d, 0x2d, 0xa0, 0xa0, 0x0f, 0x2d, 0xa0, 0xa0, 0x09, 0x2d, 0xa0, 0xa0, 0x0b, 0x2d, 0xa0, 0xa0);
	do_init(0xeb, 0x02, 0x01, 0xe4, 0xe4, 0x44, 0x00, 0x40);
	do_init(0xec, 0x02, 0x01);
	do_init(0xed, 0xab, 0x89, 0x76, 0x54, 0x01, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x10, 0x45, 0x67, 0x98, 0xba);
	do_init(0xff, 0x77, 0x01, 0x00, 0x00, 0x00);

#undef do_init

	/*
	 * We need to delay 120ms from releasing RESX before sending sleep
	 * out, but we already have 5 + 100 ms delays above, so we only need
	 * another 15ms here (in fact, we get at least some of this from the
	 * time spent sending commands, but better safe than sorry).
	 */
	msleep(15);

	err = mipi_dsi_dcs_exit_sleep_mode(winstar->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to exit sleep mode: %d\n", err);
		goto poweroff;
	}

	err = mipi_dsi_dcs_set_display_on(winstar->link);
	if (err < 0) {
		dev_err(panel->dev, "failed to set display on: %d\n", err);
		goto poweroff;
	}

	msleep(1);

	winstar->prepared = true;

	return 0;

poweroff:
	regulator_disable(winstar->supply);
	return err;
}

static int winstar_panel_enable(struct drm_panel *panel)
{
	struct winstar_panel *winstar = to_winstar_panel(panel);

	if (winstar->enabled)
		return 0;

	if (winstar->backlight) {
		winstar->backlight->props.power = FB_BLANK_UNBLANK;
		backlight_update_status(winstar->backlight);
	}

	winstar->enabled = true;

	return 0;
}

static const struct drm_display_mode default_mode = {
	.clock = 30000,
	.hdisplay = 480,
	/* NOTE: htotal must be a multiple of 3, as must hsync_start. */
	.hsync_start = 480 + 63,
	.hsync_end = 480 + 63 + 45,
	.htotal = 480 + 63 + 45 + 45,
	.vdisplay = 800,
	.vsync_start = 800 + 20,
	.vsync_end = 800 + 20 + 2,
	.vtotal = 800 + 20 + 2 + 17,
};

static int winstar_panel_get_modes(struct drm_panel *panel,
				   struct drm_connector *connector)
{
	struct winstar_panel *winstar = to_winstar_panel(panel);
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

	connector->display_info.width_mm = 52;
	connector->display_info.height_mm = 86;

	drm_connector_set_panel_orientation(connector, winstar->orientation);

	return 1;
}

static int winstar_panel_get_orientation(struct drm_panel *panel)
{
	struct winstar_panel *winstar = to_winstar_panel(panel);

	return winstar->orientation;
}

static const struct drm_panel_funcs winstar_panel_funcs = {
	.disable = winstar_panel_disable,
	.unprepare = winstar_panel_unprepare,
	.prepare = winstar_panel_prepare,
	.enable = winstar_panel_enable,
	.get_modes = winstar_panel_get_modes,
	.get_orientation = winstar_panel_get_orientation,
};

static const struct of_device_id winstar_of_match[] = {
	{ .compatible = "winstar,wj40atyaqmnn0#", },
	{ }
};
MODULE_DEVICE_TABLE(of, winstar_of_match);

static int winstar_panel_add(struct winstar_panel *winstar)
{
	struct device *dev = &winstar->link->dev;
	struct device_node *np;
	int err;

	winstar->mode = &default_mode;

	winstar->supply = devm_regulator_get(dev, "power");
	if (IS_ERR(winstar->supply))
		return dev_err_probe(dev, PTR_ERR(winstar->supply), "Failed to get power supply\n");

	err = regulator_enable(winstar->supply);
	if (err < 0)
		return dev_err_probe(dev, err, "Failed to enable power supply\n");

	winstar->reset_gpio = devm_gpiod_get_optional(dev, "reset",
						      GPIOD_OUT_LOW);
	if (IS_ERR(winstar->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(winstar->reset_gpio), "failed to request GPIO\n");

	err = of_drm_get_panel_orientation(dev->of_node, &winstar->orientation);
	if (err)
		return dev_err_probe(dev, err, "%pOF: failed to get orientation\n", dev->of_node);

	np = of_parse_phandle(dev->of_node, "backlight", 0);
	if (np) {
		winstar->backlight = of_find_backlight_by_node(np);
		of_node_put(np);

		if (!winstar->backlight)
			return dev_err_probe(dev, -EPROBE_DEFER, "Failed to get backlight\n");
	}

	drm_panel_init(&winstar->base, dev, &winstar_panel_funcs,
		       DRM_MODE_CONNECTOR_DSI);
	drm_panel_add(&winstar->base);

	return 0;
}

static void winstar_panel_del(struct winstar_panel *winstar)
{
	if (winstar->base.dev)
		drm_panel_remove(&winstar->base);

	if (winstar->backlight)
		put_device(&winstar->backlight->dev);
}

static int winstar_panel_probe(struct mipi_dsi_device *dsi)
{
	struct winstar_panel *winstar;
	int err;

	dsi->lanes = 2;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST | MIPI_DSI_MODE_LPM;

	winstar = devm_kzalloc(&dsi->dev, sizeof(*winstar), GFP_KERNEL);
	if (!winstar)
		return -ENOMEM;

	mipi_dsi_set_drvdata(dsi, winstar);

	winstar->link = dsi;

	err = winstar_panel_add(winstar);
	if (err < 0)
		return err;

	err = mipi_dsi_attach(dsi);
	return err;
}

static void winstar_panel_remove(struct mipi_dsi_device *dsi)
{
	struct winstar_panel *winstar = mipi_dsi_get_drvdata(dsi);
	int err;

	err = winstar_panel_unprepare(&winstar->base);
	if (err < 0)
		dev_err(&dsi->dev, "failed to unprepare panel: %d\n", err);

	err = winstar_panel_disable(&winstar->base);
	if (err < 0)
		dev_err(&dsi->dev, "failed to disable panel: %d\n", err);

	err = mipi_dsi_detach(dsi);
	if (err < 0)
		dev_err(&dsi->dev, "failed to detach from DSI host: %d\n", err);

	winstar_panel_del(winstar);
}

static void winstar_panel_shutdown(struct mipi_dsi_device *dsi)
{
	struct winstar_panel *winstar = mipi_dsi_get_drvdata(dsi);

	winstar_panel_unprepare(&winstar->base);
	winstar_panel_disable(&winstar->base);
}

static struct mipi_dsi_driver winstar_panel_driver = {
	.driver = {
		.name = "panel-winstar-wj40atyaqmnn0#",
		.of_match_table = winstar_of_match,
	},
	.probe = winstar_panel_probe,
	.remove = winstar_panel_remove,
	.shutdown = winstar_panel_shutdown,
};
module_mipi_dsi_driver(winstar_panel_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("Winstar WJ40ATYAQMNN0# panel driver");
MODULE_LICENSE("GPL v2");
