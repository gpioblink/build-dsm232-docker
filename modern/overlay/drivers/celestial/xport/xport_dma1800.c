/* SPDX-License-Identifier: GPL-2.0-only */
/* CNC1800L transport DMA, retaining the SDK bus layout and request protocol. */
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include "xport_drv1800.h"
#include "xport_dma1800.h"

static_assert(sizeof(DMA_LIST_NODE) == 16);
static_assert(offsetof(DMA_LIST_NODE, buf_addr) == 0);
static_assert(offsetof(DMA_LIST_NODE, data_size) == 4);
static_assert(offsetof(DMA_LIST_NODE, next_addr) == 8);
static_assert(offsetof(DMA_LIST_NODE, next_valid) == 12);

static XPORT_DMA xport_dma[2];
static XPORT_DIR dir_dma[XPORT_MAX_CHL_NUM];
/* Kernel-built and userspace-built lists occupy the same reserved memory.
 * Engine zero's semaphore protects ownership as well as all publications.
 */
static bool xport_external_lists;
static u32 xport_staged_head;
static unsigned int xport_open_channels, xport_retired_channels;

static u32 xport_list_address(unsigned int list)
{
	return list ? DMA0_LIST1_HEAD_ADDR : DMA0_LIST0_HEAD_ADDR;
}

static u32 xport_list_buffer(unsigned int list)
{
	return list ? DMA0_BUF1_BASE_ADDR : DMA0_BUF0_BASE_ADDR;
}

void xport_dma_init(void)
{
	unsigned int index, slot;

	for (index = 0; index < 2; index++) {
		DMA_LIST *list = &xport_dma[0].dma_list[index];
		u32 base = xport_list_address(index);

		list->head_node = xport_mem_base + (base - XPORT_MEM_BASE);
		list->max_block_size = DMA0_MAX_BLOCK_SIZE;
		list->max_block_num = DMA0_MAX_BLOCK_NUM;
		list->cur_index = list->next_index = list->locked_flag = list->block_size_sum = 0;
		for (slot = 0; slot < DMA0_MAX_BLOCK_NUM; slot++) {
			DMA_LIST_NODE __iomem *node = &list->head_node[slot];

			iowrite32be(xport_list_buffer(index) + slot * DMA0_MAX_BLOCK_SIZE, &node->buf_addr);
			iowrite32be(0, &node->data_size);
			iowrite32be(base + (slot + 1) * sizeof(*node), &node->next_addr);
			iowrite32be(0, &node->next_valid);
		}
	}
	sema_init(&xport_dma[0].dma_sem, 1);
	for (index = 0; index < XPORT_MAX_CHL_NUM; index++)
		sema_init(&dir_dma[index].dir_sem, 1);
	xport_dma[0].cur_index = 0;
	xport_dma[0].next_jiffies = 0;
	xport_external_lists = false;
	xport_staged_head = 0;
	xport_open_channels = xport_retired_channels = 0;
}

static bool xport_list_valid(unsigned int index)
{
	DMA_LIST *list;

	if (index >= ARRAY_SIZE(xport_dma[0].dma_list))
		return false;
	list = &xport_dma[0].dma_list[index];
	return list->head_node == xport_mem_base + (xport_list_address(index) - XPORT_MEM_BASE) &&
		list->max_block_size == DMA0_MAX_BLOCK_SIZE && list->max_block_num == DMA0_MAX_BLOCK_NUM &&
		list->next_index <= DMA0_MAX_BLOCK_NUM &&
		list->cur_index == (list->next_index ? list->next_index - 1 : 0);
}

/* Caller holds engine zero's semaphore. Only a fully constructed list is
 * published. Descriptor and payload stores precede the hardware doorbell.
 */
static int __xport_dma_set_locked(unsigned int channel)
{
	unsigned int index = xport_dma[0].cur_index, slot;
	DMA_LIST *list, *done;

	if (!xport_list_valid(index))
		return -EIO;
	list = &xport_dma[0].dma_list[index];
	if (xport_readl(DMA_INPUT0_HEAD_ADDR) || !list->next_index)
		return -EAGAIN;
	for (slot = 0; slot < list->next_index; slot++) {
		DMA_LIST_NODE __iomem *node = &list->head_node[slot];
		u32 bytes = ioread32be(&node->data_size);

		if (ioread32be(&node->buf_addr) != xport_list_buffer(index) + slot * DMA0_MAX_BLOCK_SIZE ||
		    ioread32be(&node->next_addr) != xport_list_address(index) + (slot + 1) * sizeof(*node) ||
		    !bytes || bytes > DMA0_MAX_BLOCK_SIZE ||
		    ioread32be(&node->next_valid) != (slot < list->cur_index))
			return -EIO;
	}
	iowrite32be(0, &list->head_node[list->cur_index].next_valid);
	wmb();
	xport_writel(XPORT_INT_CLS_ADDR0, channel ? XPORT_IRQ0_DMA1_EMPTY_MSK : XPORT_IRQ0_DMA0_EMPTY_MSK);
	xport_writel(DMA_INPUT0_HEAD_ADDR, xport_list_address(index) | BIT(31));
	done = &xport_dma[0].dma_list[1 - index];
	done->cur_index = done->next_index = done->block_size_sum = 0;
	WRITE_ONCE(xport_dma[0].cur_index, 1 - index);
	return 0;
}

int xport_dma_set(unsigned int channel)
{
	int ret;

	if (channel >= XPORT_MAX_CHL_NUM)
		return -EINVAL;
	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	if (xport_external_lists) {
		up(&xport_dma[0].dma_sem);
		return -EBUSY;
	}
	ret = __xport_dma_set_locked(channel);
	up(&xport_dma[0].dma_sem);
	return ret;
}

int xport_dma_direct_write(const char __user *buffer, size_t len,
			   unsigned int channel, ssize_t packet_size)
{
	u32 config, base, units, unit_size, wp, rp, capacity;
	size_t written = 0, payload;
	int free_units, ret = 0;

	if (channel >= XPORT_MAX_CHL_NUM || packet_size <= 0 || len % packet_size)
		return -EINVAL;
	if (!len)
		return 0;
	if (down_interruptible(&dir_dma[channel].dir_sem))
		return -ERESTARTSYS;
	config = xport_readl(IN_CHL_CFG_ADDR(channel));
	units = (config >> 8) & 0xfff;
	unit_size = (config & 0xff) << 3;
	base = xport_readl(IN_CHL_BASE_ADDR(channel)) << 3;
	if (((config >> 29) & 3) != 3 || !units ||
	    (base != IN_CHL0_BASE_ADDR_DEF && base != IN_CHL1_BASE_ADDR_DEF)) {
		ret = -EIO;
		goto out;
	}
	capacity = base == IN_CHL0_BASE_ADDR_DEF ?
		IN_CHL1_BASE_ADDR_DEF - IN_CHL0_BASE_ADDR_DEF : DMA0_BUF0_BASE_ADDR - IN_CHL1_BASE_ADDR_DEF;
	if (unit_size <= 8 || units * unit_size > capacity ||
	    base < XPORT_MEM_BASE || base - XPORT_MEM_BASE + units * unit_size > XPORT_MEM_SIZE ||
	    packet_size > unit_size - 8) {
		ret = -EIO;
		goto out;
	}
	payload = rounddown(unit_size - 8, packet_size);
	wp = xport_readl(XPORT_CHL_DMA_WP_ADDR(channel));
	rp = xport_readl(IN_CHL_RP_ADDR(channel));
	if ((wp & 0xfff) >= units || (rp & 0xfff) >= units) {
		ret = -EIO;
		goto out;
	}
	free_units = (int)(rp & 0xfff) - (int)(wp & 0xfff);
	if (!((wp ^ rp) & BIT(31)))
		free_units += units;
	if (free_units < 0 || free_units > units) {
		ret = -EIO;
		goto out;
	}
	while (written < len && free_units) {
		size_t count = min(len - written, payload);
		void __iomem *unit = xport_mem_base + (base - XPORT_MEM_BASE) + (wp & 0xfff) * unit_size;
		void *copy = memdup_user(buffer + written, count);

		if (IS_ERR(copy)) {
			ret = PTR_ERR(copy);
			break;
		}
		memcpy_toio(unit + 8, copy, count);
		kfree(copy);
		writel(0, unit);
		iowrite32be(count, unit + 4);
		written += count;
		wp++;
		if ((wp & 0xfff) >= units)
			wp = (~wp) & BIT(31);
		free_units--;
	}
	if (written) {
		wmb();
		xport_writel(XPORT_CHL_DMA_WP_ADDR(channel), wp);
		ret = written;
	}
out:
	up(&dir_dma[channel].dir_sem);
	return ret;
}

int xport_dma_write(const char __user *buffer, size_t len,
		    unsigned int channel, ssize_t packet_size)
{
	unsigned int index, slot;
	DMA_LIST *list;
	DMA_LIST_NODE __iomem *node;
	u32 address;
	size_t count;
	void *copy;
	int ret;

	if (channel >= XPORT_MAX_CHL_NUM || packet_size <= 0 ||
	    packet_size > DMA0_MAX_BLOCK_SIZE || len % packet_size)
		return -EINVAL;
	if (!len)
		return 0;
	count = min_t(size_t, len, rounddown(DMA0_MAX_BLOCK_SIZE, packet_size));
	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	if (xport_external_lists) {
		ret = -EBUSY;
		goto out;
	}
	index = xport_dma[0].cur_index;
	if (!xport_list_valid(index)) {
		ret = -EIO;
		goto out;
	}
	list = &xport_dma[0].dma_list[index];
	if (list->next_index == list->max_block_num) {
		ret = __xport_dma_set_locked(channel);
		if (ret) {
			if (ret == -EAGAIN)
				ret = 0;
			goto out;
		}
		index = xport_dma[0].cur_index;
		if (!xport_list_valid(index)) {
			ret = -EIO;
			goto out;
		}
		list = &xport_dma[0].dma_list[index];
	}
	slot = list->next_index;
	node = &list->head_node[slot];
	address = ioread32be(&node->buf_addr);
	if (address != xport_list_buffer(index) + slot * DMA0_MAX_BLOCK_SIZE ||
	    ioread32be(&node->next_addr) != xport_list_address(index) + (slot + 1) * sizeof(*node) ||
	    address < XPORT_MEM_BASE || address - XPORT_MEM_BASE + count > XPORT_MEM_SIZE) {
		ret = -EIO;
		goto out;
	}
	copy = memdup_user(buffer, count);
	if (IS_ERR(copy)) {
		ret = PTR_ERR(copy);
		goto out;
	}
	memcpy_toio(xport_mem_base + (address - XPORT_MEM_BASE), copy, count);
	kfree(copy);
	iowrite32be(count, &node->data_size);
	iowrite32be(0, &node->next_valid);
	wmb();
	if (slot)
		iowrite32be(1, &list->head_node[slot - 1].next_valid);
	list->cur_index = slot;
	WRITE_ONCE(list->next_index, slot + 1);
	list->block_size_sum += count;
	ret = count;
out:
	up(&xport_dma[0].dma_sem);
	return ret;
}

/* Called only with the engine semaphore held. Do not recycle either list
 * while hardware owns a head. A head staged without its enable bit can be
 * cancelled because this driver recorded that unstarted publication.
 */
static int __xport_dma_reset_locked(void)
{
	u32 head = xport_readl(DMA_INPUT0_HEAD_ADDR);

	if (head && head != xport_staged_head)
		return -EBUSY;
	if (head)
		xport_writel(DMA_INPUT0_HEAD_ADDR, 0);
	xport_dma[0].cur_index = 0;
	xport_dma[0].next_jiffies = 0;
	for (unsigned int i = 0; i < 2; i++) {
		DMA_LIST *list = &xport_dma[0].dma_list[i];

		/* Userspace may reorder nodes and payloads. Restore the kernel
		 * layout only after the external producer has relinquished DMA.
		 */
		if (xport_external_lists) {
			for (unsigned int slot = 0; slot < DMA0_MAX_BLOCK_NUM; slot++) {
				DMA_LIST_NODE __iomem *node = &list->head_node[slot];

				iowrite32be(xport_list_buffer(i) + slot * DMA0_MAX_BLOCK_SIZE, &node->buf_addr);
				iowrite32be(0, &node->data_size);
				iowrite32be(xport_list_address(i) + (slot + 1) * sizeof(*node), &node->next_addr);
				iowrite32be(0, &node->next_valid);
			}
		}
		list->cur_index = list->next_index = list->locked_flag = list->block_size_sum = 0;
	}
	xport_external_lists = false;
	xport_staged_head = 0;
	return 0;
}

int xport_dma_reset(unsigned int dma_id)
{
	int ret;

	if (dma_id)
		return -EINVAL;
	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	ret = __xport_dma_reset_locked();
	up(&xport_dma[0].dma_sem);
	return ret;
}

int xport_dma_channel_get(unsigned int channel)
{
	int ret = 0;

	if (channel >= XPORT_MAX_CHL_NUM)
		return -EINVAL;
	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	if (xport_open_channels & BIT(channel))
		ret = -EBUSY;
	else if ((xport_retired_channels & BIT(channel)) && xport_readl(DMA_INPUT0_HEAD_ADDR))
		ret = -EBUSY;
	else if (!xport_open_channels)
		ret = __xport_dma_reset_locked();
	if (!ret) {
		/* Keep ring recycling atomic with descriptor publication. */
		xport_writel(IN_CHL_RP_ADDR(channel), 0x40000000);
		xport_writel(IN_CHL_WP_ADDR(channel), 0);
		xport_writel(XPORT_CHL_DMA_WP_ADDR(channel), 0);
		memset_io(xport_mem_base + (IN_CHL_BASE_DEF(channel) - XPORT_MEM_BASE), 0,
			IN_CHL_UNIT_SIZE_DEF(channel) * IN_CHL_UNIT_NUM_DEF(channel));
		xport_open_channels |= BIT(channel);
		xport_retired_channels &= ~BIT(channel);
	}
	up(&xport_dma[0].dma_sem);
	return ret;
}

void xport_dma_channel_put(unsigned int channel)
{
	if (channel >= XPORT_MAX_CHL_NUM)
		return;
	down(&xport_dma[0].dma_sem);
	if (xport_readl(DMA_INPUT0_HEAD_ADDR)) {
		xport_retired_channels |= BIT(channel);
	} else {
		xport_writel(IN_CHL_RP_ADDR(channel), 0x40000000);
		xport_writel(XPORT_CHL_DMA_WP_ADDR(channel), 0);
		memset_io(xport_mem_base + (IN_CHL_BASE_DEF(channel) - XPORT_MEM_BASE), 0,
			IN_CHL_UNIT_SIZE_DEF(channel) * IN_CHL_UNIT_NUM_DEF(channel));
	}
	xport_open_channels &= ~BIT(channel);
	up(&xport_dma[0].dma_sem);
}

static int __xport_dma_control_idle_locked(unsigned int channel)
{
	u32 config, wp, rp;
	unsigned int index;
	int ret = 0;

	if (channel >= XPORT_MAX_CHL_NUM)
		return -EINVAL;
	index = xport_dma[0].cur_index;
	if (xport_readl(DMA_INPUT0_HEAD_ADDR))
		ret = -EBUSY;
	else if (index >= ARRAY_SIZE(xport_dma[0].dma_list))
		ret = -EIO;
	else if (!xport_external_lists && xport_dma[0].dma_list[index].next_index)
		ret = -EBUSY;
	else {
		config = xport_readl(IN_CHL_CFG_ADDR(channel));
		wp = xport_readl(((config >> 29) & 3) == 3 ?
			XPORT_CHL_DMA_WP_ADDR(channel) : IN_CHL_WP_ADDR(channel));
		rp = xport_readl(IN_CHL_RP_ADDR(channel));
		if ((wp ^ rp) & (BIT(31) | 0xfff))
			ret = -EBUSY;
	}
	return ret;
}

int xport_dma_control_idle(unsigned int channel)
{
	int ret;

	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	ret = __xport_dma_control_idle_locked(channel);
	up(&xport_dma[0].dma_sem);
	return ret;
}

int xport_dma_quiesce_begin(void)
{
	int ret;

	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	for (unsigned int channel = 0; channel < XPORT_MAX_CHL_NUM; channel++) {
		ret = __xport_dma_control_idle_locked(channel);
		if (ret) {
			up(&xport_dma[0].dma_sem);
			return ret;
		}
	}
	return 0;
}

int xport_dma_quiesce_reset(void)
{
	int ret = __xport_dma_reset_locked();

	if (ret)
		return ret;
	for (unsigned int channel = 0; channel < XPORT_MAX_CHL_NUM; channel++) {
		xport_writel(IN_CHL_RP_ADDR(channel), 0x40000000);
		xport_writel(IN_CHL_WP_ADDR(channel), 0);
		xport_writel(XPORT_CHL_DMA_WP_ADDR(channel), 0);
	}
	return 0;
}

void xport_dma_quiesce_end(void)
{
	up(&xport_dma[0].dma_sem);
}

int xport_dma_input_check(unsigned int dma_id)
{
	int rt_val = -EAGAIN;
	DMA_LIST *dma_list_ptr = NULL;

	if (dma_id)
		return -EINVAL;

	if (down_interruptible(&(xport_dma[dma_id].dma_sem)))
		return -ERESTARTSYS;
	if (xport_external_lists) {
		up(&xport_dma[dma_id].dma_sem);
		return -EBUSY;
	}

	dma_list_ptr = &(xport_dma[dma_id].dma_list[xport_dma[dma_id].cur_index]);
	if (dma_list_ptr->next_index < dma_list_ptr->max_block_num) {
		rt_val = 0;
	}

	up(&(xport_dma[dma_id].dma_sem));

	return rt_val;
}

/* Advisory readiness only: never acquire a sleeping DMA semaphore here.
 * write wait conditions and poll use this snapshot while actual writers
 * retain their semaphore and recheck capacity before modifying the ring.
 */
int xport_dma_half_empty_check(unsigned int dma_id, unsigned int chl_id)
{
	unsigned int configuration, channel, units, write_pointer, read_pointer;
	unsigned int list_index;
	int space;
	DMA_LIST *list;

	/* This CNC1800L implementation initializes only engine zero; channel
	 * one is a second transport input, not a second initialized engine.
	 */
	if (dma_id || chl_id >= XPORT_MAX_CHL_NUM)
		return -EINVAL;
	configuration = xport_readl(XPORT_CFG_ADDR0);
	channel = xport_readl(IN_CHL_CFG_ADDR(chl_id));
	if (!(configuration & BIT(chl_id * 8)) ||
	    (configuration & BIT(1 + chl_id * 8)))
		return -EAGAIN;
	units = (channel >> 8) & 0xfff;
	if (!units)
		return -EIO;
	write_pointer = xport_readl(((channel >> 29) & 3) == 3 ?
		XPORT_CHL_DMA_WP_ADDR(chl_id) : IN_CHL_WP_ADDR(chl_id));
	read_pointer = xport_readl(IN_CHL_RP_ADDR(chl_id));
	if ((write_pointer & 0xfff) >= units || (read_pointer & 0xfff) >= units)
		return -EIO;
	space = (int)(read_pointer & 0xfff) - (int)(write_pointer & 0xfff);
	if (!((write_pointer ^ read_pointer) & BIT(31)))
		space += units;
	if (space <= (int)units / 2 || space > (int)units)
		return -EAGAIN;
	if (((channel >> 29) & 3) != 3) {
		if (READ_ONCE(xport_external_lists))
			return -EBUSY;
		list_index = READ_ONCE(xport_dma[0].cur_index);
		if (list_index >= ARRAY_SIZE(xport_dma[0].dma_list))
			return -EIO;
		list = &xport_dma[0].dma_list[list_index];
		if (!READ_ONCE(list->max_block_num))
			return -EIO;
		if (READ_ONCE(list->next_index) >= READ_ONCE(list->max_block_num) &&
		    xport_readl(DMA_INPUT0_HEAD_ADDR))
			return -EAGAIN;
	}
	return 0;
}


static int xport_external_head_valid(u32 head)
{
	u32 address = head & ~BIT(31), base, seen = 0;
	unsigned int index, slot;

	if (address >= DMA0_LIST0_HEAD_ADDR &&
	    address < DMA0_LIST0_HEAD_ADDR + DMA0_MAX_BLOCK_NUM * sizeof(DMA_LIST_NODE))
		index = 0;
	else if (address >= DMA0_LIST1_HEAD_ADDR &&
		 address < DMA0_LIST1_HEAD_ADDR + DMA0_MAX_BLOCK_NUM * sizeof(DMA_LIST_NODE))
		index = 1;
	else
		return -EINVAL;
	base = xport_list_address(index);
	for (unsigned int count = 0; count < DMA0_MAX_BLOCK_NUM; count++) {
		DMA_LIST_NODE __iomem *node;
		u32 buffer, bytes, valid;

		if (address < base || address - base >= DMA0_MAX_BLOCK_NUM * sizeof(*node) ||
		    (address - base) % sizeof(*node))
			return -EINVAL;
		slot = (address - base) / sizeof(*node);
		if (seen & BIT(slot))
			return -EINVAL;
		seen |= BIT(slot);
		node = xport_mem_base + (address - XPORT_MEM_BASE);
		buffer = ioread32be(&node->buf_addr);
		bytes = ioread32be(&node->data_size);
		valid = ioread32be(&node->next_valid);
		if (buffer < xport_list_buffer(index) || bytes > DMA0_MAX_BLOCK_SIZE || !bytes ||
		    buffer - xport_list_buffer(index) >= DMA0_BUF0_SIZE ||
		    bytes > DMA0_BUF0_SIZE - (buffer - xport_list_buffer(index)) || valid > 1)
			return -EINVAL;
		if (!valid)
			return 0;
		address = ioread32be(&node->next_addr);
	}
	return -EINVAL;
}

int xport_dma_arm(u32 head)
{
	u32 current_head;
	int ret = 0;

	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	current_head = xport_readl(DMA_INPUT0_HEAD_ADDR);
	if (current_head && current_head != xport_staged_head) {
		ret = -EBUSY;
		goto out;
	}
	if (head) {
		if (!xport_external_lists && (xport_dma[0].dma_list[0].next_index ||
		    xport_dma[0].dma_list[1].next_index)) {
			ret = -EBUSY;
			goto out;
		}
		ret = xport_external_head_valid(head);
		if (ret)
			goto out;
		wmb();
		xport_external_lists = true;
	}
	xport_staged_head = head && !(head & BIT(31)) ? head : 0;
	xport_writel(DMA_INPUT0_HEAD_ADDR, head);
out:
	up(&xport_dma[0].dma_sem);
	return ret;
}

int xport_dma_enable(unsigned int dma_id)
{
	u32 head;
	int ret;

	if (dma_id)
		return -EINVAL;
	if (down_interruptible(&xport_dma[0].dma_sem))
		return -ERESTARTSYS;
	head = xport_readl(DMA_INPUT0_HEAD_ADDR);
	if (head && head != xport_staged_head) {
		ret = head & BIT(31) ? 1 : -EBUSY; /* Already enabled: never ring it twice. */
	} else if (head) {
		ret = xport_external_head_valid(head);
		if (!ret) {
			wmb();
			xport_writel(DMA_INPUT0_HEAD_ADDR, head | BIT(31));
			xport_staged_head = 0;
			ret = 1;
		}
	} else if (xport_external_lists) {
		ret = -EAGAIN;
	} else {
		unsigned int channel = xport_readl(XPORT_CFG_ADDR0) & BIT(0) ? 0 : 1;

		ret = __xport_dma_set_locked(channel);
		if (!ret)
			ret = 1;
	}
	up(&xport_dma[0].dma_sem);
	return ret;
}



