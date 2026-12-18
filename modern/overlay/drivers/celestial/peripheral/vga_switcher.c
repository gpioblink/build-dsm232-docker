// SPDX-License-Identifier: GPL-2.0-only
/* Cavium VGA switcher, using current GPIO, IRQ, timer and platform APIs.
 * This optional circuit must be described in DT before it claims any pins.
 */
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/timer.h>

struct cnc_vga {
	struct gpio_desc *select;
	struct miscdevice misc;
	struct timer_list timer;
	spinlock_t lock;
	unsigned int pulses;
	int irq;
	bool masked;
};

static const struct file_operations cnc_vga_fops = {
	.owner = THIS_MODULE,
};

static void cnc_vga_timer(struct timer_list *timer)
{
	struct cnc_vga *vga = timer_container_of(vga, timer, timer);
	unsigned long flags;
	bool unmask = false;

	spin_lock_irqsave(&vga->lock, flags);
	if (vga->masked) {
		vga->pulses = 0;
		vga->masked = false;
		unmask = true;
	} else if (!vga->pulses) {
		gpiod_set_value(vga->select, 1);
	}
	spin_unlock_irqrestore(&vga->lock, flags);
	if (unmask)
		enable_irq(vga->irq);
	mod_timer(&vga->timer, jiffies + 2 * HZ);
}

static irqreturn_t cnc_vga_irq(int irq, void *data)
{
	struct cnc_vga *vga = data;
	unsigned long flags;

	spin_lock_irqsave(&vga->lock, flags);
	if (++vga->pulses >= 3) {
		disable_irq_nosync(irq);
		gpiod_set_value(vga->select, 0);
		vga->pulses = 0;
		vga->masked = true;
	}
	spin_unlock_irqrestore(&vga->lock, flags);
	return IRQ_HANDLED;
}

static int cnc_vga_probe(struct platform_device *pdev)
{
	struct gpio_desc *sync;
	struct cnc_vga *vga;
	int ret;

	vga = devm_kzalloc(&pdev->dev, sizeof(*vga), GFP_KERNEL);
	if (!vga)
		return -ENOMEM;
	vga->select = devm_gpiod_get(&pdev->dev, "select", GPIOD_OUT_HIGH);
	if (IS_ERR(vga->select))
		return PTR_ERR(vga->select);
	if (gpiod_cansleep(vga->select))
		return -EINVAL;
	sync = devm_gpiod_get(&pdev->dev, "sync", GPIOD_IN);
	if (IS_ERR(sync))
		return PTR_ERR(sync);
	vga->irq = gpiod_to_irq(sync);
	if (vga->irq < 0)
		return vga->irq;
	spin_lock_init(&vga->lock);
	timer_setup(&vga->timer, cnc_vga_timer, 0);
	ret = devm_request_irq(&pdev->dev, vga->irq, cnc_vga_irq,
			       IRQF_TRIGGER_HIGH, "vga_switcher", vga);
	if (ret)
		return ret;
	vga->misc = (struct miscdevice){ .name = "vga_switcher",
		.minor = MISC_DYNAMIC_MINOR, .fops = &cnc_vga_fops };
	ret = misc_register(&vga->misc);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, vga);
	mod_timer(&vga->timer, jiffies + 2 * HZ);
	return 0;
}

static void cnc_vga_remove(struct platform_device *pdev)
{
	struct cnc_vga *vga = platform_get_drvdata(pdev);

	misc_deregister(&vga->misc);
	timer_shutdown_sync(&vga->timer);
	devm_free_irq(&pdev->dev, vga->irq, vga);
}

static const struct of_device_id cnc_vga_match[] = {
	{ .compatible = "celestial,cnc1800l-vga-switcher" },
	{ }
};
MODULE_DEVICE_TABLE(of, cnc_vga_match);
static struct platform_driver cnc_vga_driver = {
	.probe = cnc_vga_probe,
	.remove = cnc_vga_remove,
	.driver = {
		.name = "cnc1800l-vga-switcher",
		.of_match_table = cnc_vga_match,
	},
};
module_platform_driver(cnc_vga_driver);
MODULE_AUTHOR("Cavium Beijing");
MODULE_DESCRIPTION("CNC1800L optional VGA switcher");
MODULE_LICENSE("GPL");
