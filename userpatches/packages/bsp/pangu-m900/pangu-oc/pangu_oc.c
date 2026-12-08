// SPDX-License-Identifier: GPL-2.0
/*
 * HiSilicon Pangu M900 (wudangstick) APLL-DFS frequency override driver.
 *
 * Drives the CRG glitchless APLL-DFS engine (0x00a00140 target fbdiv,
 * 0x00a00150 bit 3 rising-edge trigger, 0x00a007d0 live fbdiv/busy)
 * via HRF mailbox register writes, with a hardware VRM PWM voltage
 * interlock (>= 1115 mV on both CPU clusters) before overclocking.
 *
 * Boot-time escape hatch via kernel cmdline:
 *   pangu_oc.enable=0   (stay at stock 2208 MHz)
 *   pangu_oc.fb=92      (explicit multiplier, freq = fb * 24 MHz)
 */

#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>

#define CRG_BASE_PHYS      0x00a00000U
#define CRG_APLL_DFS_FB    0x140U
#define CRG_APLL_DFS_CTRL  0x150U
#define CRG_APLL_LIVE_FB   0x7d0U
#define CRG_APLL_BUSY_BIT  BIT(13)

#define PWM_BASE_PHYS      0x00a15000U
#define PWM_CPU0_OFF       0xe50U
#define PWM_CPU4_OFF       0xe60U
#define PWM_PERIOD_EXPECT  221U

#define PANGU_FB_STOCK     92U   /* 2208 MHz */
#define PANGU_FB_MIN       75U   /* 1800 MHz */
#define PANGU_FB_MAX       104U  /* 2496 MHz */
#define PANGU_REF_MHZ      24U

extern int drv_mbx_write_hrf_reg(unsigned int addr, unsigned int val);

static bool enable = true;
module_param(enable, bool, 0444);
MODULE_PARM_DESC(enable, "Enable APLL-DFS frequency override on load (default=1)");

static unsigned int fb = 100U; /* 2400 MHz */
static DEFINE_MUTEX(pangu_oc_lock);
static void __iomem *g_crg;
static void __iomem *g_pwm;

static unsigned int pwm_duty_to_mv(u32 reg)
{
	u32 duty = (reg >> 16) & 0xffff;
	if (duty <= 1)
		return 1120;
	if (duty >= 221)
		return 600;
	return 1120U - ((duty - 1U) * 520U) / 220U;
}

static int pangu_oc_check_voltage(unsigned int *mv0_out, unsigned int *mv4_out)
{
	int tries;

	for (tries = 0; tries < 20; tries++) {
		u32 p0 = readl(g_pwm + PWM_CPU0_OFF);
		u32 p4 = readl(g_pwm + PWM_CPU4_OFF);
		u32 per0 = p0 & 0xffff;
		u32 per4 = p4 & 0xffff;
		u32 d0 = (p0 >> 16) & 0xffff;
		u32 d4 = (p4 >> 16) & 0xffff;

		*mv0_out = pwm_duty_to_mv(p0);
		*mv4_out = pwm_duty_to_mv(p4);

		if (per0 == PWM_PERIOD_EXPECT && per4 == PWM_PERIOD_EXPECT &&
		    d0 <= 2 && d4 <= 2)
			return 0;

		usleep_range(10000, 12000);
	}
	return -EPERM;
}

static int pangu_oc_apply_fb(unsigned int target_fb)
{
	u32 live, cur_fb, ctrl;
	unsigned int mv0 = 0, mv4 = 0;
	int rc1, rc2, rc3, tries;

	if (target_fb < PANGU_FB_MIN || target_fb > PANGU_FB_MAX) {
		pr_err("pangu_oc: fb=%u out of allowed range [%u..%u]\n",
		       target_fb, PANGU_FB_MIN, PANGU_FB_MAX);
		return -EINVAL;
	}

	if (target_fb > PANGU_FB_STOCK) {
		if (pangu_oc_check_voltage(&mv0, &mv4) != 0) {
			pr_err("pangu_oc: refusing %u MHz (fb=%u): Vcpu=%u/%u mV < 1115 mV\n",
			       target_fb * PANGU_REF_MHZ, target_fb, mv0, mv4);
			return -EPERM;
		}
	} else {
		mv0 = pwm_duty_to_mv(readl(g_pwm + PWM_CPU0_OFF));
		mv4 = pwm_duty_to_mv(readl(g_pwm + PWM_CPU4_OFF));
	}

	live = readl(g_crg + CRG_APLL_LIVE_FB);
	cur_fb = live & 0xfffU;
	if (cur_fb == target_fb && !(live & CRG_APLL_BUSY_BIT)) {
		pr_info("pangu_oc: APLL already at %u MHz (fb=%u, Vcpu=%u/%u mV)\n",
			cur_fb * PANGU_REF_MHZ, cur_fb, mv0, mv4);
		return 0;
	}

	ctrl = readl(g_crg + CRG_APLL_DFS_CTRL);
	rc1 = drv_mbx_write_hrf_reg(CRG_BASE_PHYS + CRG_APLL_DFS_FB, target_fb);
	rc2 = drv_mbx_write_hrf_reg(CRG_BASE_PHYS + CRG_APLL_DFS_CTRL, ctrl & ~BIT(3));
	rc3 = drv_mbx_write_hrf_reg(CRG_BASE_PHYS + CRG_APLL_DFS_CTRL, ctrl | BIT(3));
	if (rc1 || rc2 || rc3) {
		pr_err("pangu_oc: HRF mailbox write failed rc=(%d,%d,%d)\n", rc1, rc2, rc3);
		return -EIO;
	}

	for (tries = 0; tries < 50; tries++) {
		udelay(20);
		live = readl(g_crg + CRG_APLL_LIVE_FB);
		if (!(live & CRG_APLL_BUSY_BIT) && (live & 0xfffU) == target_fb) {
			pr_info("pangu_oc: APLL locked to %u MHz (fb=%u, Vcpu=%u/%u mV)\n",
				target_fb * PANGU_REF_MHZ, target_fb, mv0, mv4);
			return 0;
		}
	}

	pr_err("pangu_oc: timeout waiting for fb=%u (live=0x%08x)\n", target_fb, live);
	return -ETIMEDOUT;
}

static int pangu_oc_fb_set(const char *val, const struct kernel_param *kp)
{
	unsigned int new_fb;
	int ret;

	ret = kstrtouint(val, 0, &new_fb);
	if (ret)
		return ret;

	mutex_lock(&pangu_oc_lock);
	if (g_crg && g_pwm) {
		ret = pangu_oc_apply_fb(new_fb);
		if (!ret)
			fb = new_fb;
	} else {
		/* Early boot parameter parse before init() */
		if (new_fb < PANGU_FB_MIN || new_fb > PANGU_FB_MAX)
			ret = -EINVAL;
		else
			fb = new_fb;
	}
	mutex_unlock(&pangu_oc_lock);
	return ret;
}

static int pangu_oc_fb_get(char *buf, const struct kernel_param *kp)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n", fb);
}

static const struct kernel_param_ops pangu_oc_fb_ops = {
	.set = pangu_oc_fb_set,
	.get = pangu_oc_fb_get,
};
module_param_cb(fb, &pangu_oc_fb_ops, &fb, 0644);
MODULE_PARM_DESC(fb, "APLL-DFS multiplier (75..104, freq = fb * 24 MHz, default=100 -> 2400 MHz)");

static int pangu_oc_freq_get(char *buf, const struct kernel_param *kp)
{
	u32 cur_fb = 0;

	mutex_lock(&pangu_oc_lock);
	if (g_crg)
		cur_fb = readl(g_crg + CRG_APLL_LIVE_FB) & 0xfffU;
	mutex_unlock(&pangu_oc_lock);
	return scnprintf(buf, PAGE_SIZE, "%u\n", cur_fb * PANGU_REF_MHZ);
}

static const struct kernel_param_ops pangu_oc_freq_ops = {
	.get = pangu_oc_freq_get,
};
module_param_cb(freq_mhz, &pangu_oc_freq_ops, NULL, 0444);
MODULE_PARM_DESC(freq_mhz, "Live hardware APLL frequency in MHz (read-only)");

static int __init pangu_oc_init(void)
{
	int ret = 0;

	g_crg = ioremap(CRG_BASE_PHYS, 0x1000);
	g_pwm = ioremap(PWM_BASE_PHYS, 0x1000);
	if (!g_crg || !g_pwm) {
		if (g_crg) iounmap(g_crg);
		if (g_pwm) iounmap(g_pwm);
		g_crg = NULL;
		g_pwm = NULL;
		return -ENOMEM;
	}

	if (!enable) {
		pr_info("pangu_oc: disabled via enable=0 (leaving APLL untouched)\n");
		return 0;
	}

	mutex_lock(&pangu_oc_lock);
	ret = pangu_oc_apply_fb(fb);
	mutex_unlock(&pangu_oc_lock);
	if (ret) {
		iounmap(g_crg);
		iounmap(g_pwm);
		g_crg = NULL;
		g_pwm = NULL;
		return ret;
	}
	return 0;
}

static void __exit pangu_oc_exit(void)
{
	mutex_lock(&pangu_oc_lock);
	if (g_crg && g_pwm) {
		u32 cur_fb = readl(g_crg + CRG_APLL_LIVE_FB) & 0xfffU;
		if (cur_fb > PANGU_FB_STOCK)
			pangu_oc_apply_fb(PANGU_FB_STOCK);
		iounmap(g_crg);
		iounmap(g_pwm);
		g_crg = NULL;
		g_pwm = NULL;
	}
	mutex_unlock(&pangu_oc_lock);
}

module_init(pangu_oc_init);
module_exit(pangu_oc_exit);

MODULE_AUTHOR("Pangu M900 BSP");
MODULE_DESCRIPTION("HiSilicon Pangu M900 APLL-DFS overclock module");
MODULE_LICENSE("GPL");
