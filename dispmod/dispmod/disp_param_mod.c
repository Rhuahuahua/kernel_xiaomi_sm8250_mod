// SPDX-License-Identifier: GPL-2.0
/*
 * disp_param_mod - expose Xiaomi's dsi_panel_set_disp_param() to userspace
 *
 * Targets: Redmi K40 (alioth), kernel 4.19.325-Ikun-KirinNova
 *
 * How it works:
 *   1. Symbol addresses are resolved with kprobes (kallsyms_lookup_name is
 *      not exported to modules in this kernel).
 *   2. A kprobe on dsi_panel_set_backlight() captures the struct dsi_panel *
 *      (first argument) the first time the backlight is updated.  This avoids
 *      hardcoding any struct offsets that could change between builds.
 *   3. /dev/disp_param accepts a decimal op_code and forwards it to
 *      dsi_panel_set_disp_param(panel, op), which handles every DISPPARAM_*
 *      case internally (HBM, dimming, DC, ...).
 *
 * Usage:
 *   echo 65536  > /dev/disp_param    # DISPPARAM_HBM_ON      (sunlight mode)
 *   echo 3840   > /dev/disp_param    # DISPPARAM_DIMMING     (DC-like dimming)
 *   echo 3584   > /dev/disp_param    # DISPPARAM_DIMMING_OFF
 *   echo 262144 > /dev/disp_param    # DISPPARAM_DC_ON
 *   echo 327680 > /dev/disp_param    # DISPPARAM_DC_OFF
 *
 * Watch dmesg for "disp_param:" lines and for the driver's own
 * "hbm on" / "dimming on" messages.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/string.h>
#include <linux/kprobes.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/delay.h>

/* Xiaomi DISPPARAM_MODE values (techpack/display/msm/dsi/dsi_mi_feature.h) */
#define DISPPARAM_DIMMING_OFF	0x00000E00
#define DISPPARAM_DIMMING	0x00000F00
#define DISPPARAM_HBM_ON	0x00010000
#define DISPPARAM_HBM_OFF	0x00010001
#define DISPPARAM_HBM_FOD_ON	0x00020000
#define DISPPARAM_HBM_FOD_OFF	0x00020001
#define DISPPARAM_HBM_FOD2NORM	0x00030000
#define DISPPARAM_DC_ON		0x00040000
#define DISPPARAM_DC_OFF	0x00050000

typedef int (*dsi_panel_set_disp_param_t)(void *panel, u32 param);

static dsi_panel_set_disp_param_t p_set_disp_param;
static void *g_panel;
static struct kprobe kp_capture;

/*
 * Resolve a kernel symbol address via a throwaway kprobe.
 * kallsyms_lookup_name() is not exported to modules in this kernel,
 * but register_kprobe() resolves the name and fills in kp.addr.
 */
static unsigned long resolve_symbol(const char *name)
{
	struct kprobe kp;
	unsigned long addr;
	int ret;

	memset(&kp, 0, sizeof(kp));
	kp.symbol_name = name;

	ret = register_kprobe(&kp);
	if (ret) {
		pr_err("disp_param: cannot resolve %s (%d)\n", name, ret);
		return 0;
	}

	addr = (unsigned long)kp.addr;
	unregister_kprobe(&kp);
	return addr;
}

/* ---- kprobe: capture the struct dsi_panel pointer ---- */
static int kp_pre_handler(struct kprobe *p, struct pt_regs *regs)
{
	if (!g_panel && regs)
		g_panel = (void *)regs->regs[0];

	return 0;
}

static int capture_panel(void)
{
	int ret;

	kp_capture.symbol_name = "dsi_panel_set_backlight";
	kp_capture.pre_handler = kp_pre_handler;

	ret = register_kprobe(&kp_capture);
	if (ret) {
		pr_err("disp_param: register_kprobe failed: %d\n", ret);
		return ret;
	}
	pr_info("disp_param: kprobe armed on %s\n", kp_capture.symbol_name);

	/* give the display driver a moment to update the backlight */
	msleep(1500);

	unregister_kprobe(&kp_capture);
	pr_info("disp_param: kprobe removed, panel=0x%lx\n",
		(unsigned long)g_panel);

	return g_panel ? 0 : -ENODEV;
}

/* ---- /dev/disp_param ---- */
static ssize_t disp_param_write(struct file *f, const char __user *buf,
				size_t count, loff_t *ppos)
{
	char kbuf[32];
	unsigned int op = 0;
	int ret;

	if (count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;
	kbuf[count] = 0;

	if (kstrtouint(kbuf, 0, &op))
		return -EINVAL;

	if (!p_set_disp_param) {
		unsigned long addr;

		addr = resolve_symbol("dsi_panel_set_disp_param");
		if (!addr) {
			pr_err("disp_param: dsi_panel_set_disp_param not found\n");
			return -ENOENT;
		}
		p_set_disp_param = (dsi_panel_set_disp_param_t)addr;
		pr_info("disp_param: set_disp_param at 0x%lx\n", addr);
	}

	if (!g_panel) {
		ret = capture_panel();
		if (ret)
			return ret;
	}

	pr_info("disp_param: calling set_disp_param(panel=0x%lx, op=0x%x)\n",
		(unsigned long)g_panel, op);
	ret = p_set_disp_param(g_panel, op);
	pr_info("disp_param: set_disp_param returned %d\n", ret);

	return count;
}

static const struct file_operations disp_param_fops = {
	.owner = THIS_MODULE,
	.write = disp_param_write,
};

static struct miscdevice disp_param_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "disp_param",
	.fops = &disp_param_fops,
	.mode = 0666,
};

static int __init disp_param_init(void)
{
	unsigned long addr;
	int ret;

	addr = resolve_symbol("dsi_panel_set_disp_param");
	if (!addr) {
		pr_err("disp_param: dsi_panel_set_disp_param not found, abort\n");
		return -ENOENT;
	}
	p_set_disp_param = (dsi_panel_set_disp_param_t)addr;
	pr_info("disp_param: set_disp_param at 0x%lx\n", addr);

	ret = misc_register(&disp_param_misc);
	if (ret) {
		pr_err("disp_param: misc_register failed %d\n", ret);
		return ret;
	}

	pr_info("disp_param: /dev/disp_param registered\n");
	return 0;
}

static void __exit disp_param_exit(void)
{
	misc_deregister(&disp_param_misc);
	pr_info("disp_param: unloaded\n");
}

module_init(disp_param_init);
module_exit(disp_param_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Redmi K40 dsi_panel_set_disp_param userspace bridge");
