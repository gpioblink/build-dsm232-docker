// SPDX-License-Identifier: GPL-2.0-only
/* Current procfs implementation of the SDK's GPL sec1800l_blob.ko interface.
 * The shipped ELF shows that /proc/blob exposes the 4096-byte BLOB_REGION
 * (0x0efff000 in the DSM232 configuration). No data is synthesized here.
 * Unlike the old module's raw memcpy to a user pointer, use checked usercopy
 * and honor the read length and offset. The boot chain must supply real data.
 */
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <mach/mem_define.h>

#define CNC_BLOB_LENGTH 4096
static void __iomem *cnc_blob;
static struct proc_dir_entry *cnc_blob_proc;

static ssize_t cnc_blob_read(struct file *file, char __user *user, size_t count,
			     loff_t *offset)
{
	u8 *buffer;
	ssize_t ret;

	if (*offset < 0)
		return -EINVAL;
	if (*offset >= CNC_BLOB_LENGTH || !count)
		return 0;
	count = min_t(size_t, count, CNC_BLOB_LENGTH - *offset);
	buffer = kmalloc(count, GFP_KERNEL);
	if (!buffer)
		return -ENOMEM;
	memcpy_fromio(buffer, cnc_blob + *offset, count);
	if (copy_to_user(user, buffer, count)) {
		ret = -EFAULT;
	} else {
		*offset += count;
		ret = count;
	}
	kfree_sensitive(buffer);
	return ret;
}

static loff_t cnc_blob_llseek(struct file *file, loff_t offset, int whence)
{
	return fixed_size_llseek(file, offset, whence, CNC_BLOB_LENGTH);
}

static const struct proc_ops cnc_blob_ops = {
	.proc_read = cnc_blob_read,
	.proc_lseek = cnc_blob_llseek,
};

static int __init cnc_blob_init(void)
{
	cnc_blob = ioremap(BLOB_REGION, CNC_BLOB_LENGTH);
	if (!cnc_blob)
		return -ENOMEM;
	cnc_blob_proc = proc_create("blob", 0444, NULL, &cnc_blob_ops);
	if (!cnc_blob_proc) {
		iounmap(cnc_blob);
		return -ENOMEM;
	}
	proc_set_size(cnc_blob_proc, CNC_BLOB_LENGTH);
	return 0;
}
module_init(cnc_blob_init);

static void __exit cnc_blob_exit(void)
{
	proc_remove(cnc_blob_proc);
	iounmap(cnc_blob);
}
module_exit(cnc_blob_exit);
MODULE_DESCRIPTION("CNC1800L boot-provided security blob proc interface");
MODULE_LICENSE("GPL");
