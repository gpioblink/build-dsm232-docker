/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_LEGACY_COMPAT_H
#define CNC_LEGACY_COMPAT_H
#include <linux/cnc1800l-gpio.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mm.h>
#include <linux/proc_fs.h>
#include <linux/semaphore.h>
#include <linux/uaccess.h>
#include <mach/hardware.h>
#include <mach/irqs.h>

#define CNC_IOCTL_WRAPPER(function) \
static long function##_unlocked(struct file *file, unsigned int command, \
				unsigned long argument) \
{ \
	return function(file_inode(file), file, command, argument); \
}

typedef int (*cnc_proc_read_fn)(char *, char **, off_t, int, int *, void *);
typedef int (*cnc_proc_write_fn)(struct file *, const char *, unsigned long, void *);
struct proc_dir_entry *cnc_proc_create(const char *name, umode_t mode,
	struct proc_dir_entry *parent, cnc_proc_read_fn read,
	cnc_proc_write_fn write, void *data);
void cnc_proc_remove(const char *name, struct proc_dir_entry *parent);
unsigned int cnc_irq_map(unsigned int hwirq);
void gpio_configure_status_bit(unsigned int bit, const char *command, char pinmux);
int gpio_get_status_bit(unsigned int bit, char pinmux);
unsigned int cnc_gpio_irq_map(unsigned int pin);
extern unsigned int gpio_status1, gpio_status2;
extern unsigned int gpio_pinmux_status1, gpio_pinmux_status2;
#endif
