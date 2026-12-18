// SPDX-License-Identifier: GPL-2.0-only
/* Cavium/Celestial banked PCMCIA CI controller, current Linux frontend.
 * Based on the GPL cnc18xx_socket.c in vendor-original. The 256-byte window
 * is not a linear PC Card mapping. This driver retains the actual CI byte
 * interface without registering misleading dummy physical memory windows.
 * Generic kernel PC Card client mappings need a separate core integration.
 */
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "cnc1800l-pcmcia-core.h"

/* Exact ARM32 SDK layout, including padding; pointers are not host-sized. */
struct cnc_ci_memory {
	u16 address, length;
	u32 pointer;
	u16 transferred, padding;
};
struct cnc_ci_register { u16 address, padding; u32 pointer; };
struct cnc_ci_signal { u8 pin, value; };
static_assert(sizeof(struct cnc_ci_memory) == 12);
static_assert(sizeof(struct cnc_ci_register) == 8);
static_assert(sizeof(struct cnc_ci_signal) == 2);

struct cnc_pcmcia {
	struct kref ref;
	struct mutex lock;
	struct miscdevice misc;
	struct proc_dir_entry *proc;
	struct gpio_desc *reset;
	void __iomem *base;
	struct cnc_pcmcia_io io;
	u32 read_timing, write_timing, io_timing;
	bool alive, debug, show_cis;
};

static u8 cnc_ci_read8(void *context, u32 offset)
{
	struct cnc_pcmcia *ci = context;
	return readb(ci->base + offset);
}
static void cnc_ci_write8(void *context, u32 offset, u8 value)
{
	struct cnc_pcmcia *ci = context;
	writeb(value, ci->base + offset);
}
static void cnc_ci_write32(void *context, u32 offset, u32 value)
{
	struct cnc_pcmcia *ci = context;
	writel(value, ci->base + offset);
}
static void cnc_ci_free(struct kref *ref)
{
	kfree(container_of(ref, struct cnc_pcmcia, ref));
}

static int cnc_ci_open(struct inode *inode, struct file *file)
{
	struct cnc_pcmcia *ci = container_of(file->private_data, struct cnc_pcmcia, misc);
	int ret = 0;

	mutex_lock(&ci->lock);
	if (!ci->alive) {
		ret = -ENODEV;
	} else {
		kref_get(&ci->ref);
		file->private_data = ci;
		nonseekable_open(inode, file);
	}
	mutex_unlock(&ci->lock);
	return ret;
}
static int cnc_ci_release(struct inode *inode, struct file *file)
{
	struct cnc_pcmcia *ci = file->private_data;
	kref_put(&ci->ref, cnc_ci_free);
	return 0;
}

static void cnc_ci_reset(struct cnc_pcmcia *ci, bool asserted)
{
	u16 pins;

	if (ci->reset) {
		gpiod_set_value_cansleep(ci->reset, asserted);
	} else {
		pins = readw(ci->base + 0x114);
		writew(asserted ? pins | 1 : pins & ~1, ci->base + 0x114);
	}
}

static int cnc_ci_ioctl_locked(struct cnc_pcmcia *ci, unsigned int command, void __user *arg)
{
	struct cnc_ci_memory memory;
	struct cnc_ci_register reg;
	struct cnc_ci_signal signal;
	enum cnc_pcmcia_space space;
	u32 stride, timing;
	u8 *buffer, value;
	bool writing;
	int ret;

	if (command <= 3) {
		if (copy_from_user(&memory, arg, sizeof(memory)))
			return -EFAULT;
		space = command < 2 ? CNC_PCMCIA_COMMON : CNC_PCMCIA_ATTRIBUTE;
		writing = command & 1;
		/* Preserve the SDK CI ABI: attribute reads stride two, attribute
		 * writes stride one; common writes repeat the same address. This
		 * differs from the SDK's separate generic CIS write helper.
		 */
		stride = command == 2 ? 2 : command == 1 ? 0 : 1;
		if (memory.address >= 0x4000 || memory.length > 0x4000 ||
		    (memory.length > 1 && stride &&
		     (memory.length - 1) > (0x3fff - memory.address) / stride))
			return -EINVAL;
		buffer = kmalloc(max_t(u16, memory.length, 1), GFP_KERNEL);
		if (!buffer)
			return -ENOMEM;
		if (writing && copy_from_user(buffer, (void __user *)(unsigned long)memory.pointer, memory.length)) {
			ret = -EFAULT;
			goto free;
		}
		timing = writing ? ci->write_timing : ci->read_timing;
		ret = cnc_pcmcia_transfer(&ci->io, space, writing, memory.address,
			stride, buffer, memory.length, timing);
		if (!ret && !writing) {
			memory.transferred = memory.length;
			if (copy_to_user((void __user *)(unsigned long)memory.pointer, buffer, memory.length) ||
			    copy_to_user(arg, &memory, sizeof(memory)))
				ret = -EFAULT;
		}
free:
		kfree(buffer);
		return ret;
	}
	switch (command) {
	case 4: case 5:
		if (copy_from_user(&reg, arg, sizeof(reg)))
			return -EFAULT;
		writing = command == 5;
		if (writing && get_user(value, (u8 __user *)(unsigned long)reg.pointer))
			return -EFAULT;
		ret = cnc_pcmcia_transfer(&ci->io, CNC_PCMCIA_IO, writing, reg.address,
			0, &value, 1, ci->io_timing);
		if (!ret && !writing && put_user(value, (u8 __user *)(unsigned long)reg.pointer))
			ret = -EFAULT;
		return ret;
	case 6:
		if (copy_from_user(&signal, arg, sizeof(signal)))
			return -EFAULT;
		if (signal.pin == 1) {
			/* Match the original controller's CDCHG/PINCTL test. Its
			 * physical polarity must still be validated on a CI board.
			 */
			signal.value = !!((readw(ci->base + 0x108) & 4) &&
				(readw(ci->base + 0x114) & 6));
		} else if (signal.pin == 2) {
			signal.value = !!(readw(ci->base + 0x114) & 16);
		} else {
			return -EINVAL;
		}
		return copy_to_user(arg, &signal, sizeof(signal)) ? -EFAULT : 0;
	case 7:
		if (copy_from_user(&signal, arg, sizeof(signal)))
			return -EFAULT;
		if (signal.pin != 2)
			return -EOPNOTSUPP;
		cnc_ci_reset(ci, !!signal.value);
		return 0;
	case 100:
		ci->debug = !!(unsigned long)arg;
		return 0;
	default:
		return -ENOTTY;
	}
}

static long cnc_ci_ioctl(struct file *file, unsigned int command, unsigned long argument)
{
	struct cnc_pcmcia *ci = file->private_data;
	int ret;

	if (mutex_lock_interruptible(&ci->lock))
		return -ERESTARTSYS;
	ret = ci->alive ? cnc_ci_ioctl_locked(ci, command, (void __user *)argument) : -ENODEV;
	mutex_unlock(&ci->lock);
	return ret;
}
static const struct file_operations cnc_ci_fops = {
	.owner = THIS_MODULE, .open = cnc_ci_open, .release = cnc_ci_release,
	.unlocked_ioctl = cnc_ci_ioctl,
};

static int cnc_ci_proc_show(struct seq_file *seq, void *unused)
{
	struct cnc_pcmcia *ci = seq->private;
	u8 cis[256];
	unsigned int offset;
	int ret = 0;

	mutex_lock(&ci->lock);
	if (!ci->alive) {
		ret = -ENODEV;
		goto out;
	}
	for (offset = 0x100; offset <= 0x124; offset += 4)
		seq_printf(seq, "%03x: %04x\n", offset, readw(ci->base + offset));
	seq_printf(seq, "tmr=%x tmw=%x tio=%x\n", ci->read_timing, ci->write_timing, ci->io_timing);
	if (ci->show_cis) {
		ret = cnc_pcmcia_transfer(&ci->io, CNC_PCMCIA_ATTRIBUTE, false, 0, 2,
			cis, sizeof(cis), ci->read_timing);
		if (!ret)
			seq_hex_dump(seq, "cis: ", DUMP_PREFIX_OFFSET, 16, 1, cis, sizeof(cis), false);
	}
out:
	mutex_unlock(&ci->lock);
	return ret;
}
static int cnc_ci_proc_open(struct inode *inode, struct file *file)
{
	struct cnc_pcmcia *ci = pde_data(inode);
	int ret;

	mutex_lock(&ci->lock);
	if (ci->alive) {
		kref_get(&ci->ref);
		ret = single_open(file, cnc_ci_proc_show, ci);
		if (ret)
			kref_put(&ci->ref, cnc_ci_free);
	} else {
		ret = -ENODEV;
	}
	mutex_unlock(&ci->lock);
	return ret;
}
static int cnc_ci_proc_release(struct inode *inode, struct file *file)
{
	struct cnc_pcmcia *ci = ((struct seq_file *)file->private_data)->private;
	int ret = single_release(inode, file);
	kref_put(&ci->ref, cnc_ci_free);
	return ret;
}
static ssize_t cnc_ci_proc_write(struct file *file, const char __user *user, size_t count, loff_t *pos)
{
	struct cnc_pcmcia *ci = ((struct seq_file *)file->private_data)->private;
	char buffer[32], *command;
	u32 timing;
	int ret = 0;

	if (!count || count >= sizeof(buffer))
		return -EINVAL;
	if (copy_from_user(buffer, user, count))
		return -EFAULT;
	buffer[count] = 0;
	command = strim(buffer);
	if (mutex_lock_interruptible(&ci->lock))
		return -ERESTARTSYS;
	if (!ci->alive) {
		ret = -ENODEV;
	} else if (!strncmp(command, "tmr_", 4) || !strncmp(command, "tmw_", 4) || !strncmp(command, "tio_", 4)) {
		ret = kstrtou32(command + 4, 16, &timing);
		if (!ret) {
			if (!strncmp(command, "tmr_", 4)) ci->read_timing = timing;
			else if (!strncmp(command, "tmw_", 4)) ci->write_timing = timing;
			else ci->io_timing = timing;
		}
	} else if (!strcmp(command, "rst")) {
		cnc_ci_reset(ci, true);
		msleep(1);
		cnc_ci_reset(ci, false);
		msleep(1);
	} else if (!strcmp(command, "cis") || !strcmp(command, "reg")) {
		ci->show_cis = !strcmp(command, "cis");
	} else if (!strcmp(command, "help")) {
		/* Reading the file reports registers and the current timings. */
		ci->show_cis = false;
	} else {
		ret = -EINVAL;
	}
	mutex_unlock(&ci->lock);
	return ret ? ret : count;
}
static const struct proc_ops cnc_ci_proc_ops = {
	.proc_open = cnc_ci_proc_open, .proc_read = seq_read, .proc_lseek = seq_lseek,
	.proc_write = cnc_ci_proc_write, .proc_release = cnc_ci_proc_release,
};

static int cnc_pcmcia_probe(struct platform_device *pdev)
{
	struct cnc_pcmcia *ci;
	struct resource *resource;
	int ret;

	resource = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!resource || resource_size(resource) < 0x126)
		return -EINVAL;
	ci = kzalloc(sizeof(*ci), GFP_KERNEL);
	if (!ci)
		return -ENOMEM;
	kref_init(&ci->ref);
	mutex_init(&ci->lock);
	ci->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(ci->base)) {
		ret = PTR_ERR(ci->base);
		goto free;
	}
	ci->reset = devm_gpiod_get_optional(&pdev->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ci->reset)) {
		ret = PTR_ERR(ci->reset);
		goto free;
	}
	ci->io = (struct cnc_pcmcia_io) { ci, cnc_ci_read8, cnc_ci_write8, cnc_ci_write32 };
	ci->read_timing = 0xe1;
	ci->write_timing = 0x4a1;
	ci->io_timing = 0x7fff;
	writew(0x1000, ci->base + 0x124);
	ci->alive = true;
	ci->misc = (struct miscdevice) {
		.minor = MISC_DYNAMIC_MINOR, .name = "cnc_socket_ci", .fops = &cnc_ci_fops,
		.parent = &pdev->dev, .mode = 0600,
	};
	ret = misc_register(&ci->misc);
	if (ret)
		goto free;
	ci->proc = proc_create_data("pcmcia_io", 0600, NULL, &cnc_ci_proc_ops, ci);
	if (!ci->proc) {
		misc_deregister(&ci->misc);
		mutex_lock(&ci->lock);
		ci->alive = false;
		mutex_unlock(&ci->lock);
		ret = -ENOMEM;
		goto free;
	}
	platform_set_drvdata(pdev, ci);
	dev_info(&pdev->dev, "banked CI byte/attribute/common/I/O interface; generic PC Card mappings unsupported\n");
	return 0;
free:
	kref_put(&ci->ref, cnc_ci_free);
	return dev_err_probe(&pdev->dev, ret, "PCMCIA CI setup failed\n");
}
static void cnc_pcmcia_remove(struct platform_device *pdev)
{
	struct cnc_pcmcia *ci = platform_get_drvdata(pdev);

	misc_deregister(&ci->misc);
	proc_remove(ci->proc);
	mutex_lock(&ci->lock);
	ci->alive = false;
	mutex_unlock(&ci->lock);
	kref_put(&ci->ref, cnc_ci_free);
}
static const struct of_device_id cnc_pcmcia_of_match[] = {
	{ .compatible = "celestial,cnc1800l-pcmcia-ci" }, {}
};
MODULE_DEVICE_TABLE(of, cnc_pcmcia_of_match);
static struct platform_driver cnc_pcmcia_driver = {
	.probe = cnc_pcmcia_probe, .remove = cnc_pcmcia_remove,
	.driver = { .name = "cnc1800l-pcmcia-ci", .of_match_table = cnc_pcmcia_of_match },
};
module_platform_driver(cnc_pcmcia_driver);
MODULE_DESCRIPTION("CNC1800L banked PCMCIA CI legacy userspace interface");
MODULE_LICENSE("GPL");
