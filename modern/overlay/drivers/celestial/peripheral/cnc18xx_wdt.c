// SPDX-License-Identifier: GPL-2.0-only
/* CNC1800L watchdog: BSP register sequences, current watchdog core ABI.
 * The six BSP timeout labels are nominal; physical timing is unverified.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/watchdog.h>

#define CNC18XX_WDT_BASE 0x801e1000
#define CNC18XX_WDT_SIZE 0x100
#define WDT_CR 0x00
#define WDT_TORR 0x04
#define WDT_CCVR 0x08
#define WDT_CRR 0x0c
#define WDT_STAT 0x10
#define WDT_EOI 0x14

static const unsigned int cnc_wdt_seconds[] = {1, 2, 5, 10, 20, 40};
static int margin = 40;
static bool nowayout = WATCHDOG_NOWAYOUT;
static void __iomem *wdt_base;
static struct resource *wdt_region;
static struct proc_dir_entry *wdt_proc_entry;
static DEFINE_MUTEX(wdt_control_lock);
static DEFINE_MUTEX(wdt_registration_lock);
static DEFINE_SPINLOCK(wdt_register_lock);
static bool wdt_ready, wdt_registered, wdt_restart_registered;
static bool wdt_running, wdt_core_owned;
static unsigned int wdt_torr = 0xf;
static struct watchdog_device cnc_wdt;

/* Round up within the SDK's six nominal intervals. The normalrc request
 * of 2 seconds retains TORR=0xb, CRR=0x76 and CR=0x1f.
 */
static int cnc_wdt_timeout(unsigned int seconds)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(cnc_wdt_seconds); i++)
		if (seconds && seconds <= cnc_wdt_seconds[i]) {
			wdt_torr = 0xa + i;
			cnc_wdt.timeout = cnc_wdt_seconds[i];
			return 0;
		}
	return -EINVAL;
}

static void cnc_wdt_program(bool enable)
{
	unsigned long flags;

	spin_lock_irqsave(&wdt_register_lock, flags);
	if (enable)
		writel(wdt_torr, wdt_base + WDT_TORR);
	writel(0x76, wdt_base + WDT_CRR);
	writel(enable ? 0x1f : 0, wdt_base + WDT_CR);
	wdt_running = enable;
	spin_unlock_irqrestore(&wdt_register_lock, flags);
}

static int cnc_wdt_start(struct watchdog_device *wdd)
{
	int ret = 0;

	mutex_lock(&wdt_control_lock);
	if (!wdt_ready)
		ret = -ENODEV;
	else {
		cnc_wdt_program(true);
		wdt_core_owned = true;
	}
	mutex_unlock(&wdt_control_lock);
	return ret;
}

static int cnc_wdt_stop(struct watchdog_device *wdd)
{
	int ret = 0;

	mutex_lock(&wdt_control_lock);
	if (!wdt_ready)
		ret = -ENODEV;
	else {
		cnc_wdt_program(false);
		wdt_core_owned = false;
	}
	mutex_unlock(&wdt_control_lock);
	return ret;
}

static int cnc_wdt_ping(struct watchdog_device *wdd)
{
	unsigned long flags;
	int ret = 0;

	mutex_lock(&wdt_control_lock);
	if (!wdt_ready)
		ret = -ENODEV;
	else {
		spin_lock_irqsave(&wdt_register_lock, flags);
		writel(0x76, wdt_base + WDT_CRR);
		spin_unlock_irqrestore(&wdt_register_lock, flags);
	}
	mutex_unlock(&wdt_control_lock);
	return ret;
}

static int cnc_wdt_set_timeout(struct watchdog_device *wdd, unsigned int seconds)
{
	unsigned long flags;
	int ret;

	mutex_lock(&wdt_control_lock);
	ret = wdt_ready ? cnc_wdt_timeout(seconds) : -ENODEV;
	if (!ret) {
		spin_lock_irqsave(&wdt_register_lock, flags);
		writel(wdt_torr, wdt_base + WDT_TORR);
		writel(0x76, wdt_base + WDT_CRR);
		spin_unlock_irqrestore(&wdt_register_lock, flags);
	}
	mutex_unlock(&wdt_control_lock);
	return ret;
}

static unsigned int cnc_wdt_status(struct watchdog_device *wdd)
{
	unsigned int status = 0;

	mutex_lock(&wdt_control_lock);
	if (wdt_ready)
		status = readl(wdt_base + WDT_STAT) & 1;
	mutex_unlock(&wdt_control_lock);
	return status;
}

static int cnc18xx_restart(struct notifier_block *nb, unsigned long action, void *data)
{
	unsigned long flags;

	/* Atomic notifier; unregister synchronizes it before MMIO unmap. */
	spin_lock_irqsave(&wdt_register_lock, flags);
	if (!READ_ONCE(wdt_ready)) {
		spin_unlock_irqrestore(&wdt_register_lock, flags);
		return NOTIFY_DONE;
	}
	/* Exact BSP arch_reset halfword sequence. */
	writew(0, wdt_base + 0x04);
	writew(0, wdt_base + 0x06);
	writew(0, wdt_base + 0x08);
	writew(0, wdt_base + 0x0a);
	writew(1, wdt_base);
	spin_unlock_irqrestore(&wdt_register_lock, flags);
	mdelay(1000);
	return NOTIFY_DONE;
}

static struct notifier_block cnc18xx_restart_handler = {
	.notifier_call = cnc18xx_restart,
	.priority = 192,
};
static const struct watchdog_info cnc_wdt_info = {
	.options = WDIOF_CARDRESET | WDIOF_MAGICCLOSE | WDIOF_SETTIMEOUT | WDIOF_KEEPALIVEPING,
	.identity = "Orion Watchdog",
};
static const struct watchdog_ops cnc_wdt_ops = {
	.owner = THIS_MODULE,
	.start = cnc_wdt_start,
	.stop = cnc_wdt_stop,
	.ping = cnc_wdt_ping,
	.set_timeout = cnc_wdt_set_timeout,
	.status = cnc_wdt_status,
};

static int wdt_proc_write(struct file *file, const char *buffer, unsigned long count, void *data)
{
	char command[8], first[16], second[16], extra, *line;
	unsigned int offset = 0, value = 0;
	unsigned long flags;
	bool readonly;
	int args, ret = 0;

	/* cnc_proc_create supplies a copied kernel buffer. Bound it again
	 * before parsing; never use the old fixed-column/unbounded offsets.
	 */
	if (!count || count >= 64)
		return -EINVAL;
	line = kmemdup_nul(buffer, count, GFP_KERNEL);
	if (!line)
		return -ENOMEM;
	args = sscanf(line, "%7s %15s %15s %c", command, first, second, &extra);
	if (strlen(line) != count || args < 1 || args > 3 ||
	    (args > 1 && kstrtouint(first, 16, &offset)) ||
	    (args > 2 && kstrtouint(second, 16, &value))) {
		ret = -EINVAL;
		goto free;
	}
	mutex_lock(&wdt_control_lock);
	if (!wdt_ready) {
		ret = -ENODEV;
		goto unlock;
	}
	readonly = (!strcmp(command, "rl") && args == 2 && offset != WDT_EOI) ||
		(!strcmp(command, "st") && args == 1) || (!strcmp(command, "rm") && args == 1);
	/* Raw debug commands must not alter a core-managed armed watchdog. */
	if (!readonly && wdt_core_owned) {
		ret = -EBUSY;
		goto unlock;
	}
	if ((!strcmp(command, "rl") && args == 2) ||
	    (!strcmp(command, "wl") && args == 3)) {
		if (offset >= CNC18XX_WDT_SIZE || (offset & 3) || value > 0xffff) {
			ret = -EINVAL;
			goto unlock;
		}
		if (args == 2)
			pr_info("wdt[0x%02x] = 0x%08x\n", offset, readl(wdt_base + offset));
		else {
			if (offset == WDT_CR && !(value & 1) && nowayout && wdt_running) {
				ret = -EBUSY;
				goto unlock;
			}
			if (offset == WDT_TORR) {
				if (value < 0xa || value > 0xf) {
					ret = -EINVAL;
					goto unlock;
				}
				wdt_torr = value;
				cnc_wdt.timeout = cnc_wdt_seconds[value - 0xa];
			}
			spin_lock_irqsave(&wdt_register_lock, flags);
			writel(value, wdt_base + offset);
			if (offset == WDT_CR)
				wdt_running = value & 1;
			spin_unlock_irqrestore(&wdt_register_lock, flags);
		}
	} else if (!strcmp(command, "fe") && args == 2) {
		if (offset < 0xa || offset > 0xf) {
			ret = -EINVAL;
			goto unlock;
		}
		wdt_torr = offset;
		cnc_wdt.timeout = cnc_wdt_seconds[offset - 0xa];
		spin_lock_irqsave(&wdt_register_lock, flags);
		writel(wdt_torr, wdt_base + WDT_TORR);
		writel(0x76, wdt_base + WDT_CRR);
		spin_unlock_irqrestore(&wdt_register_lock, flags);
	} else if (!strcmp(command, "en") && args == 1)
		cnc_wdt_program(true);
	else if (!strcmp(command, "dis") && args == 1) {
		if (nowayout && wdt_running)
			ret = -EBUSY;
		else
			cnc_wdt_program(false);
	} else if (!strcmp(command, "st") && args == 1)
		pr_info("WDT state 0x%x\n", readl(wdt_base + WDT_STAT));
	else if (!strcmp(command, "rm") && args == 1)
		pr_info("WDT remaining counter 0x%x\n", readl(wdt_base + WDT_CCVR));
	else if (!strcmp(command, "clear") && args == 1)
		readl(wdt_base + WDT_EOI);
	else
		ret = -EINVAL;
unlock:
	mutex_unlock(&wdt_control_lock);
free:
	kfree(line);
	return ret ? ret : count;
}

static int __init cnc18xx_wdt_init(void)
{
	int ret;

	mutex_lock(&wdt_registration_lock);
	if (wdt_registered) {
		ret = -EBUSY;
		goto out;
	}
	memset(&cnc_wdt, 0, sizeof(cnc_wdt));
	cnc_wdt.info = &cnc_wdt_info;
	cnc_wdt.ops = &cnc_wdt_ops;
	cnc_wdt.min_timeout = 1;
	cnc_wdt.max_timeout = 40;
	ret = cnc_wdt_timeout(margin);
	if (ret)
		goto out;
	watchdog_set_nowayout(&cnc_wdt, nowayout);
	wdt_region = request_mem_region(CNC18XX_WDT_BASE, CNC18XX_WDT_SIZE, "cnc1800l-wdt");
	if (!wdt_region) {
		ret = -EBUSY;
		goto out;
	}
	wdt_base = ioremap(CNC18XX_WDT_BASE, CNC18XX_WDT_SIZE);
	if (!wdt_base) {
		ret = -ENOMEM;
		goto release;
	}
	wdt_running = !!(readl(wdt_base + WDT_CR) & 1);
	wdt_core_owned = false;
	ret = register_restart_handler(&cnc18xx_restart_handler);
	if (ret)
		goto unmap;
	wdt_restart_registered = true;
	wdt_proc_entry = cnc_proc_create("wdt_io", 0200, NULL, NULL, wdt_proc_write, NULL);
	if (!wdt_proc_entry) {
		ret = -ENOMEM;
		goto restart;
	}
	ret = watchdog_register_device(&cnc_wdt);
	if (ret)
		goto proc;
	wdt_registered = true;
	mutex_lock(&wdt_control_lock);
	WRITE_ONCE(wdt_ready, true);
	mutex_unlock(&wdt_control_lock);
	pr_info("CNC18XX watchdog: nominal timeout %u seconds\n", cnc_wdt.timeout);
	goto out;
proc:
	cnc_proc_remove("wdt_io", NULL);
	wdt_proc_entry = NULL;
restart:
	unregister_restart_handler(&cnc18xx_restart_handler);
	wdt_restart_registered = false;
unmap:
	iounmap(wdt_base);
	wdt_base = NULL;
release:
	release_mem_region(CNC18XX_WDT_BASE, CNC18XX_WDT_SIZE);
	wdt_region = NULL;
out:
	mutex_unlock(&wdt_registration_lock);
	return ret;
}

static void __exit cnc18xx_wdt_exit(void)
{
	mutex_lock(&wdt_registration_lock);
	mutex_lock(&wdt_control_lock);
	WRITE_ONCE(wdt_ready, false);
	mutex_unlock(&wdt_control_lock);
	if (wdt_registered) {
		watchdog_unregister_device(&cnc_wdt);
		wdt_registered = false;
	}
	if (wdt_proc_entry) {
		cnc_proc_remove("wdt_io", NULL);
		wdt_proc_entry = NULL;
	}
	if (wdt_restart_registered) {
		unregister_restart_handler(&cnc18xx_restart_handler);
		wdt_restart_registered = false;
	}
	if (wdt_base) {
		iounmap(wdt_base);
		wdt_base = NULL;
	}
	if (wdt_region) {
		release_mem_region(CNC18XX_WDT_BASE, CNC18XX_WDT_SIZE);
		wdt_region = NULL;
	}
	mutex_unlock(&wdt_registration_lock);
}

module_init(cnc18xx_wdt_init);
module_exit(cnc18xx_wdt_exit);
module_param(margin, int, 0);
MODULE_PARM_DESC(margin, "Nominal timeout in seconds, 1..40 (rounded up to an SDK interval)");
module_param(nowayout, bool, 0);
MODULE_PARM_DESC(nowayout, "Watchdog cannot be stopped once started");
MODULE_AUTHOR("SunHe <he.sun@celestialsemi.cn>");
MODULE_DESCRIPTION("CNC1800L watchdog using watchdog core");
MODULE_LICENSE("GPL");
