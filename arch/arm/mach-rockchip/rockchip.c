// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Device Tree support for Rockchip SoCs
 *
 * Copyright (c) 2013 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 */

#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/libfdt.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_clk.h>
#include <linux/of_fdt.h>
#include <linux/clocksource.h>
#include <linux/regmap.h>
#include <asm/mach/arch.h>
#include <asm/mach/map.h>
#include "core.h"
#include "pm.h"

#define RK3288_GRF_GPIO6C_IOMUX	0x64
#define RK3288_TIMER6_7_PHYS 0xff810000
#define RK3288_CRU_PHYS 0xff760000
#define RK3288_GPIO6_PHYS 0xff7d0000

static void __init rockchip_timer_init(void)
{
	if (of_machine_is_compatible("rockchip,rk3288")) {
		void __iomem *reg_base;
		struct regmap *grf;

		/*
		 * Most/all uboot versions for rk3288 don't enable timer7
		 * which is needed for the architected timer to work.
		 * So make sure it is running during early boot.
		 */
		reg_base = ioremap(RK3288_TIMER6_7_PHYS, SZ_16K);
		if (reg_base) {
			writel(0, reg_base + 0x30);
			writel(0xffffffff, reg_base + 0x20);
			writel(0xffffffff, reg_base + 0x24);
			writel(1, reg_base + 0x30);
			dsb();
			iounmap(reg_base);
		} else {
			pr_err("rockchip: could not map timer7 registers\n");
		}

		/*
		 * HACK: drive SDMMC outputs low in order to ensure
		 * there is no leakage to the SD card supply on AZ01.
		 */
		grf = syscon_regmap_lookup_by_compatible("rockchip,rk3288-grf");
		if (!IS_ERR(grf)) {
			reg_base = ioremap(RK3288_GPIO6_PHYS, SZ_1K);
			if (reg_base) {
				u32 data;

				data = readl_relaxed(reg_base);
				data &= ~0x00ff0000;
				writel_relaxed(data, reg_base);

				data = readl_relaxed(reg_base + 4);
				data |= 0x00ff0000;
				writel_relaxed(data, reg_base + 4);
				dsb();
				iounmap(reg_base);
			} else {
				pr_err("rockchip: failed to map GPIO6 for SDMMC workaround\n");
			}

			regmap_write(grf, RK3288_GRF_GPIO6C_IOMUX, 0x0fff0000);
		} else
			pr_err("rockchip: could not get grf syscon\n");

		/*
		 * Reset MMC AHB arbitor which sometimes gets stuck after
		 * booting from U-Boot resulting in a failure of all MMC
		 * access.  We cannot do this from a driver because it
		 * affects four devices which do not share any common parent.
		 */
		reg_base = ioremap(RK3288_CRU_PHYS, SZ_16K);
		if (reg_base) {
			pr_info("rockchip: reset MMC AHB arbitor\n");
			writel(BIT(1 + 16) | BIT(1), reg_base + 0x01c4);
			udelay(10);
			writel(BIT(1 + 16), reg_base + 0x01c4);
			dsb();
			iounmap(reg_base);
		} else {
			pr_err("rockchip: could not map CRU registers\n");
		}
	}

	of_clk_init(NULL);
	timer_probe();
}

static bool of_fdt_device_is_available(const void *blob, unsigned long node)
{
	const char *status = fdt_getprop(blob, node, "status", NULL);

	if (!status)
		return true;

	if (!strcmp(status, "ok") || !strcmp(status, "okay"))
		return true;

	return false;
}

static bool __init az0x_reserved_mem_fixup(void)
{
	int node, child, size_cells, addr_cells;
	const __be32 *prop;
	int t_len;

	node = fdt_path_offset(initial_boot_params, "/reserved-memory");
	if (node < 0)
		return false;

	prop = of_get_flat_dt_prop(node, "#address-cells", NULL);
	if (!prop)
		return false;
	addr_cells = be32_to_cpup(prop);

	prop = of_get_flat_dt_prop(node, "#size-cells", NULL);
	if (!prop)
		return false;
	size_cells = be32_to_cpup(prop);

	if (size_cells == dt_root_size_cells && addr_cells == dt_root_addr_cells)
		return false;

	if (size_cells != 1 || dt_root_size_cells != 2 || addr_cells != 1 || dt_root_addr_cells != 2) {
		pr_info("Unhandled reserved memory cell mismatch!\n");
		return false;
	}

	t_len = (addr_cells + size_cells) * sizeof(__be32);

	fdt_setprop_u32(initial_boot_params, node, "#address-cells", 2);
	fdt_setprop_u32(initial_boot_params, node, "#size-cells", 2);

	fdt_for_each_subnode(child, initial_boot_params, node) {
		fdt64_t new_prop[2];
		const char *uname;
		u64 base, size;
		int len;

		prop = of_get_flat_dt_prop(child, "reg", &len);
		if (!prop)
			continue;

		if (len && len % t_len != 0)
			continue;

		base = dt_mem_next_cell(addr_cells, &prop);
		size = dt_mem_next_cell(size_cells, &prop);

		new_prop[0] = cpu_to_fdt64(base);
		new_prop[1] = cpu_to_fdt64(size);

		fdt_setprop(initial_boot_params, child, "reg",
			    new_prop, sizeof(new_prop));

		uname = fdt_get_name(initial_boot_params, child, NULL);
		pr_info("az01 fixup: converted reserved-memory region %s\n", uname);
	}

	return true;
}

static bool __init az0x_touch_ic_fixup(void)
{
	bool found_active = false;
	bool modified = false;
	int i2c4_offset, node;

	i2c4_offset = fdt_path_offset(initial_boot_params, "/i2c@ff160000");
	if (i2c4_offset < 0)
		return false;

	fdt_for_each_subnode(node, initial_boot_params, i2c4_offset) {
		if (!of_fdt_device_is_available(initial_boot_params, node))
			continue;

		if (found_active) {
			const char *name = fdt_get_name(initial_boot_params, node, NULL);

			pr_info("OF: fdt: fixup: disabling duplicate touch IC %s\n",
				name ? name : "<unnamed>");
			fdt_setprop_string(initial_boot_params, node, "status", "disabled");
			modified = true;
		}

		found_active = true;
	}

	return modified;
}

static void __init rockchip_dt_fixup(void)
{
	const void *fdt = initial_boot_params;
	int root = fdt_path_offset(fdt, "/");

	if (root < 0)
		return;

	if (!fdt_node_check_compatible(fdt, root, "inmusic,az01") ||
	    !fdt_node_check_compatible(fdt, root, "inmusic,az05")) {
		bool modified = false;

		modified |= az0x_reserved_mem_fixup();
		modified |= az0x_touch_ic_fixup();

		/*
		 * Ensure the CRC used to test the initial device tree is updated.
		 * We know we've modified it and we're okay with that, so allow this
		 * modified version to be exposed via sysfs.
		 */
		if (modified)
			early_init_dt_verify(initial_boot_params, initial_boot_params_pa);
	}
}

static void __init rockchip_dt_init(void)
{
	rockchip_suspend_init();
}

static const char * const rockchip_board_dt_compat[] = {
	"rockchip,rk2928",
	"rockchip,rk3066a",
	"rockchip,rk3066b",
	"rockchip,rk3188",
	"rockchip,rk3228",
	"rockchip,rk3288",
	"rockchip,rv1108",
	NULL,
};

DT_MACHINE_START(ROCKCHIP_DT, "Rockchip (Device Tree)")
	.l2c_aux_val	= 0,
	.l2c_aux_mask	= ~0,
	.init_time	= rockchip_timer_init,
	.dt_compat	= rockchip_board_dt_compat,
	.dt_fixup	= rockchip_dt_fixup,
	.init_machine	= rockchip_dt_init,
MACHINE_END
