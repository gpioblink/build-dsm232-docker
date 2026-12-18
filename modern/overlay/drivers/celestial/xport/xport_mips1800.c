/* SPDX-License-Identifier: GPL-2.0-only */
/* CNC1800L transport MCU mailbox, retaining the SDK request-word protocol. */
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/iopoll.h>
#include <linux/lockdep.h>
#include <linux/mutex.h>
#include "xport_mips1800.h"
#include "xport_drv1800.h"

static DEFINE_MUTEX(xport_mips_lock);

int xport_mips_transaction_begin(void)
{
	return mutex_lock_interruptible(&xport_mips_lock) ? -ERESTARTSYS : 0;
}

void xport_mips_transaction_end(void)
{
	mutex_unlock(&xport_mips_lock);
}

int xport_mips_wait_idle_locked(void)
{
	u32 value;
	int ret;

	lockdep_assert_held(&xport_mips_lock);
	ret = read_poll_timeout(xport_readl, value, !(value & BIT(31)),
				50, 50000, false, MIPS_CMD_REQ);
	/* The SDK waits 50 us after its successful status read as well. */
	if (!ret)
		udelay(50);
	return ret;
}

int xport_mips_write_locked(unsigned int command, unsigned int value)
{
	int ret = xport_mips_wait_idle_locked();

	if (ret)
		return ret;
	xport_writel(MIPS_CMD_DATA, value);
	xport_writel(MIPS_CMD_REQ, command | BIT(31) | BIT(30));
	return 0;
}

int xport_mips_write(unsigned int command, unsigned int value)
{
	int ret = xport_mips_transaction_begin();

	if (ret)
		return ret;
	ret = xport_mips_write_locked(command, value);
	xport_mips_transaction_end();
	return ret;
}

int xport_mips_read_locked(unsigned int command, unsigned int *first,
				   unsigned int *second)
{
	int ret;

	lockdep_assert_held(&xport_mips_lock);
	if (!first)
		return -EINVAL;
	ret = xport_mips_wait_idle_locked();
	if (ret)
		return ret;
	xport_writel(MIPS_CMD_REQ, command | BIT(31));
	udelay(50);
	ret = xport_mips_wait_idle_locked();
	if (ret)
		return ret;
	*first = xport_readl(MIPS_CMD_DATA);
	if (second)
		*second = xport_readl(MIPS_CMD_DATA2);
	return 0;
}

int xport_mips_read(unsigned int command, unsigned int *value)
{
	int ret;

	if (!value)
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(command, value, NULL);
	xport_mips_transaction_end();
	return ret;
}

int xport_mips_read_ex(unsigned int command, unsigned int *first, unsigned int *second)
{
	int ret;

	if (!first || !second)
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(command, first, second);
	xport_mips_transaction_end();
	return ret;
}

EXPORT_SYMBOL(xport_mips_write);
EXPORT_SYMBOL(xport_mips_read);
EXPORT_SYMBOL(xport_mips_read_ex);
