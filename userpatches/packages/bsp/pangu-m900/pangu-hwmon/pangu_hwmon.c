// SPDX-License-Identifier: GPL-2.0
/*
 * HiSilicon Pangu M900 (wudangstick / HC32F460 EC) hwmon driver
 *
 * Exposes SoC on-die CPU/GPU temperatures (via vmlinux tsensor) and
 * HC32F460 EC fan RPM readings (via soc_echub) through standard Linux
 * hwmon so lm-sensors and standard monitoring tools work out of the box.
 */

#include <linux/err.h>
#include <linux/hwmon.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/types.h>

#define PANGU_EC_FAN_DEV	0x30
#define PANGU_EC_CMD_CPU_FAN	0x1000
#define PANGU_EC_CMD_GPU_FAN	0x1001

extern int ext_drv_thermal_get_temperature(const char *name, int *temp_c);
extern int ext_drv_echub_cmd_read(u8 dev_addr, u16 cmd, u8 *buf, u16 len);

static const char *const pangu_temp_sensors[] = {
	"cpu",
	"gpu",
};

static const char *const pangu_temp_labels[] = {
	"CPU Temp",
	"GPU Temp",
};

static const u16 pangu_fan_cmds[] = {
	PANGU_EC_CMD_CPU_FAN,
	PANGU_EC_CMD_GPU_FAN,
};

static const char *const pangu_fan_labels[] = {
	"CPU Fan",
	"GPU Fan",
};

static umode_t pangu_hwmon_is_visible(const void *data,
				      enum hwmon_sensor_types type,
				      u32 attr, int channel)
{
	switch (type) {
	case hwmon_temp:
		if (channel < ARRAY_SIZE(pangu_temp_sensors) &&
		    (attr == hwmon_temp_input || attr == hwmon_temp_label))
			return 0444;
		break;
	case hwmon_fan:
		if (channel < ARRAY_SIZE(pangu_fan_cmds) &&
		    (attr == hwmon_fan_input || attr == hwmon_fan_label))
			return 0444;
		break;
	default:
		break;
	}
	return 0;
}

static int pangu_hwmon_read(struct device *dev, enum hwmon_sensor_types type,
			    u32 attr, int channel, long *val)
{
	int ret;

	switch (type) {
	case hwmon_temp: {
		int temp_c = 0;

		if (attr != hwmon_temp_input ||
		    channel >= ARRAY_SIZE(pangu_temp_sensors))
			return -EOPNOTSUPP;

		ret = ext_drv_thermal_get_temperature(pangu_temp_sensors[channel],
						      &temp_c);
		if (ret)
			return -EIO;

		*val = (long)temp_c * 1000L;
		return 0;
	}
	case hwmon_fan: {
		__le16 raw_rpm = 0;

		if (attr != hwmon_fan_input ||
		    channel >= ARRAY_SIZE(pangu_fan_cmds))
			return -EOPNOTSUPP;

		ret = ext_drv_echub_cmd_read(PANGU_EC_FAN_DEV,
					     pangu_fan_cmds[channel],
					     (u8 *)&raw_rpm, sizeof(raw_rpm));
		if (ret)
			return -EIO;

		*val = (long)le16_to_cpu(raw_rpm);
		return 0;
	}
	default:
		return -EOPNOTSUPP;
	}
}

static int pangu_hwmon_read_string(struct device *dev,
				   enum hwmon_sensor_types type,
				   u32 attr, int channel, const char **str)
{
	switch (type) {
	case hwmon_temp:
		if (attr == hwmon_temp_label &&
		    channel < ARRAY_SIZE(pangu_temp_labels)) {
			*str = pangu_temp_labels[channel];
			return 0;
		}
		break;
	case hwmon_fan:
		if (attr == hwmon_fan_label &&
		    channel < ARRAY_SIZE(pangu_fan_labels)) {
			*str = pangu_fan_labels[channel];
			return 0;
		}
		break;
	default:
		break;
	}
	return -EOPNOTSUPP;
}

static const struct hwmon_channel_info *pangu_hwmon_info[] = {
	HWMON_CHANNEL_INFO(temp,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL),
	HWMON_CHANNEL_INFO(fan,
			   HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL),
	NULL
};

static const struct hwmon_ops pangu_hwmon_ops = {
	.is_visible = pangu_hwmon_is_visible,
	.read = pangu_hwmon_read,
	.read_string = pangu_hwmon_read_string,
};

static const struct hwmon_chip_info pangu_hwmon_chip_info = {
	.ops = &pangu_hwmon_ops,
	.info = pangu_hwmon_info,
};

static int pangu_hwmon_probe(struct platform_device *pdev)
{
	struct device *hwmon_dev;

	hwmon_dev = devm_hwmon_device_register_with_info(&pdev->dev,
							 "pangu_ec", NULL,
							 &pangu_hwmon_chip_info,
							 NULL);
	if (IS_ERR(hwmon_dev))
		return PTR_ERR(hwmon_dev);

	dev_info(&pdev->dev, "registered Pangu M900 EC/tsensor hwmon\n");
	return 0;
}

static struct platform_driver pangu_hwmon_driver = {
	.driver = {
		.name = "pangu-ec-hwmon",
	},
	.probe = pangu_hwmon_probe,
};

static struct platform_device *pangu_hwmon_pdev;

static int __init pangu_hwmon_init(void)
{
	int ret;

	ret = platform_driver_register(&pangu_hwmon_driver);
	if (ret)
		return ret;

	pangu_hwmon_pdev = platform_device_register_simple("pangu-ec-hwmon",
							   PLATFORM_DEVID_NONE,
							   NULL, 0);
	if (IS_ERR(pangu_hwmon_pdev)) {
		ret = PTR_ERR(pangu_hwmon_pdev);
		platform_driver_unregister(&pangu_hwmon_driver);
		return ret;
	}

	return 0;
}

static void __exit pangu_hwmon_exit(void)
{
	platform_device_unregister(pangu_hwmon_pdev);
	platform_driver_unregister(&pangu_hwmon_driver);
}

module_init(pangu_hwmon_init);
module_exit(pangu_hwmon_exit);

MODULE_SOFTDEP("pre: soc_echub");
MODULE_AUTHOR("Pangu M900 Armbian");
MODULE_DESCRIPTION("HiSilicon Pangu M900 EC fan & SoC thermal hwmon driver");
MODULE_LICENSE("GPL");
