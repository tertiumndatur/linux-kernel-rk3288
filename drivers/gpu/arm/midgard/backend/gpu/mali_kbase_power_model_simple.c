/*
 *
 * (C) COPYRIGHT 2011-2016 ARM Limited. All rights reserved.
 *
 * This program is free software and is provided to you under the terms of the
 * GNU General Public License version 2 as published by the Free Software
 * Foundation, and any use by you of this program is subject to the terms
 * of such GNU licence.
 *
 * A copy of the licence is included with the program, and can also be obtained
 * from Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301, USA.
 *
 */



#include <linux/devfreq_cooling.h>
#include <linux/thermal.h>
#include <linux/of.h>
#include <mali_kbase.h>
#include <mali_kbase_defs.h>
#include <backend/gpu/mali_kbase_power_model_simple.h>

/*
 * This model is primarily designed for the Juno platform. It may not be
 * suitable for other platforms.
 */

#define FALLBACK_STATIC_TEMPERATURE 55000
#define RK3288_STATIC_COEFFICIENT 0x00064578
#define RK3288_DYNAMIC_COEFFICIENT 0x000002dd

static u32 dynamic_coefficient;
static u32 static_coefficient;
static s32 ts[4];
static struct thermal_zone_device *gpu_tz;

static void kbase_power_model_simple_use_rk3288_fallback(void)
{
	static_coefficient = RK3288_STATIC_COEFFICIENT;
	dynamic_coefficient = RK3288_DYNAMIC_COEFFICIENT;
	ts[0] = 0x00007d00;
	ts[1] = 0x0000125c;
	ts[2] = (s32)0xffffffb0;
	ts[3] = 0x00000002;
	gpu_tz = NULL;
}

static unsigned long model_static_power(unsigned long voltage)
{
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 3, 0)
	unsigned long temperature;
#else
	int temperature;
#endif
	unsigned long temp;
	unsigned long temp_squared, temp_cubed, temp_scaling_factor;
	const unsigned long voltage_cubed = (voltage * voltage * voltage) >> 10;

	if (gpu_tz) {
		int ret;

		ret = gpu_tz->ops->get_temp(gpu_tz, &temperature);
		if (ret) {
			pr_warn_ratelimited("Error reading temperature for gpu thermal zone: %d\n",
					ret);
			temperature = FALLBACK_STATIC_TEMPERATURE;
		}
	} else {
		temperature = FALLBACK_STATIC_TEMPERATURE;
	}

	/* Calculate the temperature scaling factor. To be applied to the
	 * voltage scaled power.
	 */
	temp = temperature / 1000;
	temp_squared = temp * temp;
	temp_cubed = temp_squared * temp;
	temp_scaling_factor =
			(ts[3] * temp_cubed)
			+ (ts[2] * temp_squared)
			+ (ts[1] * temp)
			+ ts[0];

	return (((static_coefficient * voltage_cubed) >> 20)
			* temp_scaling_factor)
				/ 1000000;
}

static unsigned long model_dynamic_power(unsigned long freq,
		unsigned long voltage)
{
	/* The inputs: freq (f) is in Hz, and voltage (v) in mV.
	 * The coefficient (c) is in mW/(MHz mV mV).
	 *
	 * This function calculates the dynamic power after this formula:
	 * Pdyn (mW) = c (mW/(MHz*mV*mV)) * v (mV) * v (mV) * f (MHz)
	 */
	const unsigned long v2 = (voltage * voltage) / 1000; /* m*(V*V) */
	const unsigned long f_mhz = freq / 1000000; /* MHz */

	return (dynamic_coefficient * v2 * f_mhz) / 1000000; /* mW */
}

static int model_get_real_power(struct devfreq *df, u32 *power,
		unsigned long freq, unsigned long voltage)
{
	unsigned long total_power = model_static_power(voltage) +
			model_dynamic_power(freq, voltage);

	CSTD_UNUSED(df);
	if (total_power > U32_MAX)
		*power = U32_MAX;
	else
		*power = total_power;

	return 0;
}

struct devfreq_cooling_power power_model_simple_ops = {
	.get_real_power = model_get_real_power,
};

int kbase_power_model_simple_init(struct kbase_device *kbdev)
{
	struct device_node *power_model_node;
	const char *tz_name = "gpu-thermal";

	power_model_node = of_get_child_by_name(kbdev->dev->of_node,
			"power_model");
	if (!power_model_node) {
		kbase_power_model_simple_use_rk3288_fallback();
		dev_info(kbdev->dev,
			 "Using fallback power model mali-simple-power-model\n");
		return 0;
	}
	if (!of_device_is_compatible(power_model_node,
			"arm,mali-simple-power-model")) {
		of_node_put(power_model_node);
		kbase_power_model_simple_use_rk3288_fallback();
		dev_info(kbdev->dev,
			 "Using fallback power model mali-simple-power-model\n");
		return 0;
	}

	if (of_property_read_string(power_model_node, "thermal-zone",
			&tz_name)) {
		dev_warn(kbdev->dev,
			 "thermal-zone in power_model not available, using gpu-thermal fallback\n");
	}

	gpu_tz = thermal_zone_get_zone_by_name(tz_name);
	if (IS_ERR(gpu_tz)) {
		pr_warn_ratelimited("Error getting gpu thermal zone (%ld), not yet ready?\n",
				PTR_ERR(gpu_tz));
		gpu_tz = NULL;
	}

	if (of_property_read_u32(power_model_node, "static-coefficient",
			&static_coefficient)) {
		of_node_put(power_model_node);
		kbase_power_model_simple_use_rk3288_fallback();
		dev_info(kbdev->dev,
			 "Using fallback power model mali-simple-power-model\n");
		return 0;
	}

	if (of_property_read_u32(power_model_node, "dynamic-coefficient",
			&dynamic_coefficient)) {
		of_node_put(power_model_node);
		kbase_power_model_simple_use_rk3288_fallback();
		dev_info(kbdev->dev,
			 "Using fallback power model mali-simple-power-model\n");
		return 0;
	}

	if (of_property_read_u32_array(power_model_node, "ts", (u32 *)ts, 4)) {
		of_node_put(power_model_node);
		kbase_power_model_simple_use_rk3288_fallback();
		dev_info(kbdev->dev,
			 "Using fallback power model mali-simple-power-model\n");
		return 0;
	}

	of_node_put(power_model_node);
	dev_info(kbdev->dev,
		 "Using configured power model mali-simple-power-model, and fallback mali-simple-power-model\n");

	return 0;
}
