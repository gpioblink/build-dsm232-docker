// SPDX-License-Identifier: GPL-2.0-only
/* Explicit adapters for retained Cavium diagnostic procfs and IRQ interfaces.
 * These dispatch the real hardware handlers; no emulated success paths.
 */
#include "cnc-compat.h"
#include <linux/irqdomain.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>

struct cnc_proc {
	struct list_head link;
	struct proc_dir_entry *entry, *parent;
	char *name;
	cnc_proc_read_fn read;
	cnc_proc_write_fn write;
	void *data;
};
static LIST_HEAD(cnc_proc_entries);
static DEFINE_MUTEX(cnc_proc_lock);

/* Original pinmux/GPIO diagnostic bookkeeping. Pinmux callers update this
 * independently of the hardware register write, as in the vendor driver.
 */
static DEFINE_RAW_SPINLOCK(cnc_gpio_status_lock);
unsigned int gpio_status1, gpio_status2;
unsigned int gpio_pinmux_status1, gpio_pinmux_status2;

void gpio_configure_status_bit(unsigned int bit, const char *command, char pinmux)
{
	unsigned long flags;
	u32 mask, *status, *mux_status;

	if (bit >= 64)
		return;
	mask = BIT(bit % 32);
	status = bit < 32 ? &gpio_status1 : &gpio_status2;
	mux_status = bit < 32 ? &gpio_pinmux_status1 : &gpio_pinmux_status2;
	raw_spin_lock_irqsave(&cnc_gpio_status_lock, flags);
	if (!strncmp(command, "SET", 3)) {
		*status |= mask;
		if (pinmux)
			*mux_status |= mask;
	} else if (!strncmp(command, "CLR", 3)) {
		*status &= ~mask;
		if (pinmux)
			*mux_status &= ~mask;
	}
	raw_spin_unlock_irqrestore(&cnc_gpio_status_lock, flags);
}

int gpio_get_status_bit(unsigned int bit, char pinmux)
{
	u32 status, mux;
	unsigned long flags;

	if (bit >= 64)
		return -EINVAL;
	raw_spin_lock_irqsave(&cnc_gpio_status_lock, flags);
	status = bit < 32 ? gpio_status1 : gpio_status2;
	mux = bit < 32 ? gpio_pinmux_status1 : gpio_pinmux_status2;
	raw_spin_unlock_irqrestore(&cnc_gpio_status_lock, flags);
	return !!((pinmux ? status & mux : status) & BIT(bit % 32));
}

static ssize_t cnc_proc_read(struct file *file, char __user *user,
			     size_t count, loff_t *offset)
{
	struct cnc_proc *proc = pde_data(file_inode(file));
	char *page, *start = NULL;
	int eof = 0, length;
	ssize_t ret;

	if (!proc->read)
		return -EACCES;
	page = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!page)
		return -ENOMEM;
	/* Legacy callbacks receive their offset and return an optional pointer
	 * into the generated page. Bound the result before copying to userspace.
	 */
	length = proc->read(page, &start, *offset, min_t(size_t, count, PAGE_SIZE),
			    &eof, proc->data);
	if (length < 0) {
		ret = length;
		goto out;
	}
	if (start) {
		if (start < page || start > page + PAGE_SIZE ||
		    length > page + PAGE_SIZE - start) {
			ret = -EOVERFLOW;
			goto out;
		}
		length = min_t(size_t, length, count);
		ret = copy_to_user(user, start, length) ? -EFAULT : length;
		if (ret > 0)
			*offset += ret;
	} else {
		if (length > PAGE_SIZE) {
			ret = -EOVERFLOW;
			goto out;
		}
		ret = simple_read_from_buffer(user, count, offset, page, length);
	}
out:
	kfree(page);
	return ret;
}

static ssize_t cnc_proc_write(struct file *file, const char __user *user,
			      size_t count, loff_t *offset)
{
	struct cnc_proc *proc = pde_data(file_inode(file));
	char *buffer;
	ssize_t ret;

	if (!proc->write)
		return -EACCES;
	if (count > PAGE_SIZE - 1)
		return -E2BIG;
	buffer = memdup_user_nul(user, count);
	if (IS_ERR(buffer))
		return PTR_ERR(buffer);
	ret = proc->write(file, buffer, count, proc->data);
	kfree(buffer);
	return ret;
}

static const struct proc_ops cnc_proc_ops = {
	.proc_read = cnc_proc_read,
	.proc_write = cnc_proc_write,
	.proc_lseek = default_llseek,
};

struct proc_dir_entry *cnc_proc_create(const char *name, umode_t mode,
	struct proc_dir_entry *parent, cnc_proc_read_fn read,
	cnc_proc_write_fn write, void *data)
{
	struct cnc_proc *proc = kzalloc(sizeof(*proc), GFP_KERNEL);

	if (!proc)
		return NULL;
	proc->name = kstrdup(name, GFP_KERNEL);
	if (!proc->name)
		goto free_proc;
	proc->parent = parent;
	proc->read = read;
	proc->write = write;
	proc->data = data;
	proc->entry = proc_create_data(name, mode ? mode : write ? 0600 : 0444,
				       parent, &cnc_proc_ops, proc);
	if (!proc->entry)
		goto free_name;
	mutex_lock(&cnc_proc_lock);
	list_add_tail(&proc->link, &cnc_proc_entries);
	mutex_unlock(&cnc_proc_lock);
	return proc->entry;
free_name:
	kfree(proc->name);
free_proc:
	kfree(proc);
	return NULL;
}

void cnc_proc_remove(const char *name, struct proc_dir_entry *parent)
{
	struct cnc_proc *proc;

	mutex_lock(&cnc_proc_lock);
	list_for_each_entry(proc, &cnc_proc_entries, link) {
		if (proc->parent == parent && !strcmp(proc->name, name)) {
			list_del(&proc->link);
			mutex_unlock(&cnc_proc_lock);
			proc_remove(proc->entry);
			kfree(proc->name);
			kfree(proc);
			return;
		}
	}
	mutex_unlock(&cnc_proc_lock);
}
