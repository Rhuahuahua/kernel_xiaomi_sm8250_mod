// SPDX-License-Identifier: GPL-2.0
/*
 * disp_param_mod - expose sde_connector_hbm_ctl() to userspace
 *                  for HBM (sunlight mode) and DC dimming testing.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/kallsyms.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <drm/drm_device.h>
#include <drm/drm_connector.h>

#define DISPPARAM_HBM_ON    0x10000
#define DISPPARAM_HBM_FOD_ON 0x20000
#define DISPPARAM_DC_ON     0x40000
#define DISPPARAM_DC_OFF    0x50000

typedef int (*hbm_ctl_fn)(struct drm_connector *connector, uint32_t op_code);

static hbm_ctl_fn p_hbm_ctl;
static struct drm_connector *g_conn;

static struct drm_connector *find_connector(void)
{
	struct drm_device *dev;
	struct list_head *dev_list;
	struct drm_connector *conn;

	dev_list = (struct list_head *)kallsyms_lookup_name("drm_dev_list");
	if (!dev_list) {
		pr_err("disp_param: drm_dev_list not found\n");
		return NULL;
	}
	if (list_empty(dev_list)) {
		pr_err("disp_param: drm_dev_list empty\n");
		return NULL;
	}

	list_for_each_entry(dev, dev_list, primary_list) {
		if (!dev || list_empty(&dev->connector_list))
			continue;
		list_for_each_entry(conn, &dev->connector_list, head) {
			if (conn) {
				pr_info("disp_param: connector found id=%d\n",
					conn->base.id);
				return conn;
			}
		}
	}
	pr_err("disp_param: no connector\n");
	return NULL;
}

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

	if (!p_hbm_ctl) {
		p_hbm_ctl = (hbm_ctl_fn)kallsyms_lookup_name(
						"sde_connector_hbm_ctl");
		if (!p_hbm_ctl) {
			pr_err("disp_param: symbol not found\n");
			return -ENOENT;
		}
		pr_info("disp_param: fn at %pS\n", p_hbm_ctl);
	}
	if (!g_conn)
		g_conn = find_connector();
	if (!g_conn)
		return -ENODEV;

	pr_info("disp_param: calling op=0x%x\n", op);
	ret = p_hbm_ctl(g_conn, op);
	pr_info("disp_param: ret=%d\n", ret);
	return count;
}

static const struct file_operations disp_param_fops = {
	.owner = THIS_MODULE,
	.write = disp_param_write,
	.llseek = noop_llseek,
};

static struct miscdevice disp_param_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "disp_param",
	.fops = &disp_param_fops,
	.mode = 0666,
};

static int __init disp_param_init(void)
{
	int ret = misc_register(&disp_param_misc);
	if (ret)
		pr_err("disp_param: misc_register failed %d\n", ret);
	else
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
MODULE_DESCRIPTION("Xiaomi sde_connector_hbm_ctl userspace bridge");
