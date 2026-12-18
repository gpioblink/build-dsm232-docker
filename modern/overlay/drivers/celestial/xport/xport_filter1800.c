/* SPDX-License-Identifier: GPL-2.0-only */
/* Celestial transport filters, retaining the SDK command and buffer ABI. */
#include <linux/bitmap.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include "xport_drv1800.h"
#include "xport_filter1800.h"
#include "xport_mips1800.h"

#define FLT_CMD_BASE (XPORT_AV_CHNL_NUM << 9)
#define SECTION_BUCKET_SIZE 0x1000
#define FLT_EN_ADDR(x) (FLT_CMD_BASE + ((x) << 8))
#define FLT_FLT0_ADDR(x) (FLT_EN_ADDR(x) + 1)
#define FLT_FLT1_ADDR(x) (FLT_EN_ADDR(x) + 2)
#define FLT_FLT2_ADDR(x) (FLT_EN_ADDR(x) + 3)
#define FLT_MASK0_ADDR(x) (FLT_EN_ADDR(x) + 4)
#define FLT_MASK1_ADDR(x) (FLT_EN_ADDR(x) + 5)
#define FLT_MASK2_ADDR(x) (FLT_EN_ADDR(x) + 6)
#define FLT_BUF_LOW_ADDR(x) (FLT_EN_ADDR(x) + 7)
#define FLT_BUF_UP_ADDR(x) (FLT_EN_ADDR(x) + 8)
#define FLT_DISABLE_ADDR(x) (FLT_EN_ADDR(x) + 0x36)
#define FLT_PID_ADDR(n,x) (FLT_CMD_BASE + 0x16 + (n) + ((x) << 8))
#define FLT_BUF_WP_ADDR(x) (XPORT_REG_ADDR_BASE + 0x440 + ((x) << 3))
#define FLT_BUF_RP_ADDR(x) (XPORT_REG_ADDR_BASE + 0x444 + ((x) << 3))

static DEFINE_SPINLOCK(filter_irq_lock);
static DECLARE_BITMAP(filter_irq_users, MAX_FILTER_NUM);
static DECLARE_BITMAP(filter_type_valid, MAX_FILTER_NUM);
static u8 filter_output_type[MAX_FILTER_NUM];
struct filter_pes_cursor {
	u32 rp, offset, remaining, end;
	bool valid;
};
static DEFINE_SPINLOCK(filter_payload_lock);
static struct filter_pes_cursor filter_pes[MAX_FILTER_NUM];

static bool filter_valid(unsigned int index)
{
	return index < MAX_FILTER_NUM && FLT_BUF_BASE_ADDR(index) >= XPORT_MEM_BASE &&
		FLT_BUF_BASE_ADDR(index + 1) > FLT_BUF_BASE_ADDR(index) &&
		FLT_BUF_BASE_ADDR(index + 1) - XPORT_MEM_BASE <= XPORT_MEM_SIZE;
}

unsigned int get_filter_buf_base_addr(unsigned int index)
{
	return filter_valid(index) ? FLT_BUF_BASE_ADDR(index) : ~0U;
}

unsigned int get_filter_buf_top_addr(unsigned int index)
{
	return filter_valid(index) ? FLT_BUF_BASE_ADDR(index + 1) : ~0U;
}

unsigned int get_filter_buf_size(unsigned int index)
{
	/* The SDK size macro disagrees with adjacent bases at split index 36. */
	return filter_valid(index) ? FLT_BUF_BASE_ADDR(index + 1) - FLT_BUF_BASE_ADDR(index) : ~0U;
}

unsigned int get_xport_filter_wp(unsigned int index)
{
	return filter_valid(index) ? xport_readl(FLT_BUF_WP_ADDR(index)) : ~0U;
}

unsigned int get_xport_filter_rp(unsigned int index)
{
	return filter_valid(index) ? xport_readl(FLT_BUF_RP_ADDR(index)) : ~0U;
}

/* MCU transactions serialize callers. The shared IRQ registers also need
 * one lock across filters, rather than a different spinlock for each file.
 */
static void filter_irq_update(unsigned int index, bool enable)
{
	unsigned long flags;
	u32 address, mask, value;

	spin_lock_irqsave(&filter_irq_lock, flags);
	if (enable)
		__set_bit(index, filter_irq_users);
	else
		__clear_bit(index, filter_irq_users);
	address = index < 32 ? XPORT_INT_ENB_ADDR1 : XPORT_INT_ENB_ADDR0;
	mask = index < 32 ? BIT(index) : XPORT_IRQ0_FILTER_NOTIFY;
	value = xport_readl(address);
	if (index < 32 ? enable : find_next_bit(filter_irq_users, MAX_FILTER_NUM, 32) < MAX_FILTER_NUM)
		value |= mask;
	else
		value &= ~mask;
	xport_writel(address, value);
	spin_unlock_irqrestore(&filter_irq_lock, flags);
}

static void filter_irq_prepare(unsigned int index)
{
	unsigned long flags;

	/* Discard only stale status while this output is still disabled. The
	 * first frame may arrive before enable's ACK, so never clear it later.
	 */
	spin_lock_irqsave(&filter_irq_lock, flags);
	if (index < 32)
		xport_writel(XPORT_INT_CLS_ADDR1, BIT(index));
	else if (find_next_bit(filter_irq_users, MAX_FILTER_NUM, 32) == MAX_FILTER_NUM)
		xport_writel(XPORT_INT_CLS_ADDR0, XPORT_IRQ0_FILTER_NOTIFY);
	spin_unlock_irqrestore(&filter_irq_lock, flags);
}

void xport_filter_firmware_reset(void)
{
	unsigned long flags;

	/* Firmware replacement has already proved all outputs inactive. */
	spin_lock_irqsave(&filter_irq_lock, flags);
	bitmap_zero(filter_irq_users, MAX_FILTER_NUM);
	bitmap_zero(filter_type_valid, MAX_FILTER_NUM);
	xport_writel(XPORT_INT_ENB_ADDR1, 0);
	xport_writel(XPORT_INT_ENB_ADDR0, xport_readl(XPORT_INT_ENB_ADDR0) & ~XPORT_IRQ0_FILTER_NOTIFY);
	spin_unlock_irqrestore(&filter_irq_lock, flags);
	spin_lock_irqsave(&filter_payload_lock, flags);
	memset(filter_pes, 0, sizeof(filter_pes));
	spin_unlock_irqrestore(&filter_payload_lock, flags);
}

static void filter_reset_pointers(unsigned int index)
{
	unsigned long flags;

	spin_lock_irqsave(&filter_payload_lock, flags);
	memset(&filter_pes[index], 0, sizeof(filter_pes[index]));
	xport_writel(FLT_BUF_WP_ADDR(index), get_filter_buf_base_addr(index));
	xport_writel(FLT_BUF_RP_ADDR(index), get_filter_buf_base_addr(index));
	spin_unlock_irqrestore(&filter_payload_lock, flags);
}

static int filter_write_locked(unsigned int command, u32 value)
{
	int ret = xport_mips_write_locked(command, value);

	return ret ? ret : xport_mips_wait_idle_locked();
}

static int filter_write(unsigned int index, unsigned int command, u32 value)
{
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = filter_write_locked(command, value);
	xport_mips_transaction_end();
	return ret;
}

static int filter_update(unsigned int index, unsigned int command, u32 mask, u32 value)
{
	u32 previous;
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(command, &previous, NULL);
	if (!ret)
		ret = filter_write_locked(command, (previous & ~mask) | value);
	xport_mips_transaction_end();
	return ret;
}

int xport_filter_reset(unsigned int index)
{
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = filter_write_locked(FLT_DISABLE_ADDR(index), 0);
	if (!ret) {
		filter_irq_update(index, false);
		__clear_bit(index, filter_type_valid);
		ret = filter_write_locked(FLT_BUF_LOW_ADDR(index), get_filter_buf_base_addr(index));
	}
	if (!ret)
		ret = filter_write_locked(FLT_BUF_UP_ADDR(index), get_filter_buf_top_addr(index));
	if (!ret)
		filter_reset_pointers(index);
	xport_mips_transaction_end();
	return ret;
}

int xport_filter_set_type(unsigned int index, XPORT_FILTER_TYPE type)
{
	static const u8 types[] = { 3, 1, 4, 2 }; /* SDK SEC/TS/PES/ES output words. */
	u32 enabled;
	int ret;

	if (!filter_valid(index) || (unsigned int)type >= ARRAY_SIZE(types))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(FLT_EN_ADDR(index), &enabled, NULL);
	if (!ret && (enabled & BIT(31)))
		ret = -EBUSY;
	if (!ret) {
		ret = filter_write_locked(FLT_EN_ADDR(index), types[type]);
		if (!ret) {
			filter_reset_pointers(index);
			filter_output_type[index] = types[type];
			__set_bit(index, filter_type_valid);
		} else {
			__clear_bit(index, filter_type_valid);
		}
	}
	xport_mips_transaction_end();
	return ret;
}

int xport_filter_set_input(unsigned int index, XPORT_INPUT_CHANNEL channel)
{
	return -EOPNOTSUPP; /* No implemented SDK command for this entry point. */
}

int xport_filter_set_pidx(unsigned int index, unsigned int pid, unsigned int slot)
{
	if (!filter_valid(index) || slot > 11 || (index <= 60 && slot))
		return -EINVAL;
	return filter_write(index, FLT_PID_ADDR(slot, index), pid);
}

int xport_filter_set_filter(unsigned int index, unsigned char *filter, unsigned char *mask)
{
	int ret;

	if (!filter_valid(index) || !filter || !mask)
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	for (unsigned int word = 0; word < 6; word++) {
		const u8 *bytes = word < 3 ? filter + word * 4 : mask + (word - 3) * 4;

		ret = filter_write_locked(FLT_FLT0_ADDR(index) + word, get_unaligned_le32(bytes));
		if (ret)
			break;
	}
	xport_mips_transaction_end();
	return ret;
}

int xport_filter_enable(unsigned int index, spinlock_t *file_lock)
{
	u32 enabled;
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(FLT_EN_ADDR(index), &enabled, NULL);
	if (!ret && !test_bit(index, filter_type_valid))
		ret = -EINVAL;
	if (!ret && (enabled & 7) != filter_output_type[index])
		ret = -EIO;
	if (!ret && !(enabled & BIT(31))) {
		/* Initialize pointers before the MCU can publish its first data. */
		filter_reset_pointers(index);
		filter_irq_prepare(index);
		ret = filter_write_locked(FLT_EN_ADDR(index), enabled | BIT(31));
	}
	if (!ret)
		filter_irq_update(index, true);
	xport_mips_transaction_end();
	return ret;
}

int xport_filter_disable(unsigned int index, spinlock_t *file_lock)
{
	u32 enabled;
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(FLT_EN_ADDR(index), &enabled, NULL);
	if (!ret)
		ret = filter_write_locked(FLT_EN_ADDR(index), enabled & ~BIT(31));
	if (!ret) {
		filter_irq_update(index, false);
		filter_reset_pointers(index);
	}
	xport_mips_transaction_end();
	return ret;
}

int xport_filter_is_enable(unsigned int index)
{
	u32 enabled;
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(FLT_EN_ADDR(index), &enabled, NULL);
	xport_mips_transaction_end();
	return ret ? ret : !!(enabled & BIT(31));
}

int xport_filter_config_crc(unsigned int index, unsigned int enable, unsigned int save, unsigned int slot)
{
	if (enable > 1 || save > 1 || slot > 63)
		return -EINVAL;
	return filter_write(index, MIPS_CHL_CRC_EN(index + 16), (enable << 7) | (save << 6) | slot);
}

int xport_filter_notify_crc(unsigned int index, unsigned int enable)
{
	if (enable > 1)
		return -EINVAL;
	return filter_write(index, MIPS_CHL_CRC_NOTIFY_EN(index + 16), enable << 31);
}

int xport_filter_switch(unsigned int index, u32 value)
{
	return filter_write(index, MIPS_CHL_SWITCH(index + 16), value);
}

int xport_filter_save_crc(unsigned int index, unsigned int save)
{
	if (save > 1)
		return -EINVAL;
	return filter_update(index, MIPS_CHL_CRC_EN(index + 16), BIT(6), save << 6);
}

int xport_filter_set_crc(unsigned int index, unsigned int slot)
{
	return slot > 63 ? -EINVAL : filter_update(index, MIPS_CHL_CRC_EN(index + 16), 63, slot);
}

int xport_filter_crc_enable(unsigned int index)
{
	return filter_update(index, MIPS_CHL_CRC_EN(index + 16), BIT(7), BIT(7));
}

int xport_filter_crc_disable(unsigned int index)
{
	return filter_update(index, MIPS_CHL_CRC_EN(index + 16), BIT(7), 0);
}

int xport_filter_crc_is_enable(unsigned int index)
{
	u32 value;
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(MIPS_CHL_CRC_EN(index + 16), &value, NULL);
	xport_mips_transaction_end();
	return ret ? ret : !!(value & BIT(7));
}

int xport_filter_clear_buffer(unsigned int index)
{
	u32 enabled;
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ret = xport_mips_transaction_begin();
	if (ret)
		return ret;
	ret = xport_mips_read_locked(FLT_EN_ADDR(index), &enabled, NULL);
	if (!ret && (enabled & BIT(31)))
		ret = filter_write_locked(FLT_EN_ADDR(index), enabled & ~BIT(31));
	if (!ret) {
		filter_reset_pointers(index);
		memset_io(xport_mem_base + (get_filter_buf_base_addr(index) - XPORT_MEM_BASE),
			0, get_filter_buf_size(index));
		if (enabled & BIT(31))
			ret = filter_write_locked(FLT_EN_ADDR(index), enabled);
	}
	xport_mips_transaction_end();
	return ret;
}

/* The high pointer bit is the SDK's wrap phase; lower bits are bus addresses.
 * A producer owns data until WP publication, and the consumer frees it only
 * after a complete usercopy. Poll/query never publish a new read pointer.
 */
#define FILTER_PHASE BIT(31)
#define FILTER_ADDRESS (FILTER_PHASE - 1)
struct filter_ring {
	u32 base, top, size, rp, wp, raw_rp, available;
};
struct filter_pes_plan {
	struct filter_ring ring;
	struct filter_pes_cursor cursor;
	u32 discard;
	bool have_discard;
};

static int filter_pointer(const struct filter_ring *ring, u32 raw, u32 *pointer)
{
	u32 address = raw & FILTER_ADDRESS;

	/* Accept the exclusive end sentinel, but never dereference it. */
	if (address == ring->top) {
		address = ring->base;
		raw ^= FILTER_PHASE;
	}
	if (address < ring->base || address >= ring->top)
		return -EIO;
	*pointer = (raw & FILTER_PHASE) | address;
	return 0;
}

static int filter_distance(const struct filter_ring *ring, u32 from, u32 to, u32 *bytes)
{
	u32 a = (from & FILTER_ADDRESS) - ring->base;
	u32 b = (to & FILTER_ADDRESS) - ring->base;

	if (a >= ring->size || b >= ring->size)
		return -EIO;
	if ((from ^ to) & FILTER_PHASE) {
		if (b > a)
			return -EIO;
		*bytes = ring->size - a + b;
	} else {
		if (b < a)
			return -EIO;
		*bytes = b - a;
	}
	return 0;
}

/* Caller holds the payload lock so cursor state and CPU-owned RP agree. */
static int filter_ring_locked(unsigned int index, struct filter_ring *ring)
{
	u32 raw_rp, raw_wp;
	int ret;

	if (!filter_valid(index))
		return -EINVAL;
	ring->base = get_filter_buf_base_addr(index);
	ring->top = get_filter_buf_top_addr(index);
	ring->size = ring->top - ring->base;
	raw_rp = xport_readl(FLT_BUF_RP_ADDR(index));
	raw_wp = xport_readl(FLT_BUF_WP_ADDR(index));
	if (raw_rp != xport_readl(FLT_BUF_RP_ADDR(index)))
		return -EAGAIN;
	ring->raw_rp = raw_rp;
	ret = filter_pointer(ring, raw_rp, &ring->rp);
	if (!ret)
		ret = filter_pointer(ring, raw_wp, &ring->wp);
	if (!ret)
		ret = filter_distance(ring, ring->rp, ring->wp, &ring->available);
	return ret;
}

static int filter_snapshot(unsigned int index, struct filter_ring *ring, struct filter_pes_cursor *cursor)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&filter_payload_lock, flags);
	ret = filter_ring_locked(index, ring);
	if (!ret && cursor)
		*cursor = filter_pes[index];
	spin_unlock_irqrestore(&filter_payload_lock, flags);
	if (!ret)
		rmb();
	return ret;
}

static u32 filter_advance(const struct filter_ring *ring, u32 pointer, u32 bytes)
{
	u32 offset = (pointer & FILTER_ADDRESS) - ring->base;
	u32 phase = pointer & FILTER_PHASE;

	if (bytes >= ring->size - offset) {
		bytes -= ring->size - offset;
		offset = 0;
		phase ^= FILTER_PHASE;
	}
	return phase | (ring->base + offset + bytes);
}

static void __iomem *filter_payload_address(u32 pointer)
{
	return xport_mem_base + ((pointer & FILTER_ADDRESS) - XPORT_MEM_BASE);
}

static int filter_commit(unsigned int index, const struct filter_ring *ring,
			u32 next, const struct filter_pes_cursor *cursor)
{
	unsigned long flags;
	int ret = 0;

	spin_lock_irqsave(&filter_payload_lock, flags);
	if (xport_readl(FLT_BUF_RP_ADDR(index)) != ring->raw_rp) {
		ret = -EAGAIN;
	} else {
		if (cursor)
			filter_pes[index] = *cursor;
		else
			memset(&filter_pes[index], 0, sizeof(filter_pes[index]));
		/* Finish payload reads and usercopy before the MCU can reuse it. */
		mb();
		xport_writel(FLT_BUF_RP_ADDR(index), next);
	}
	spin_unlock_irqrestore(&filter_payload_lock, flags);
	return ret;
}

static int filter_bucket_ring(const struct filter_ring *ring)
{
	return ((ring->rp & FILTER_ADDRESS) - ring->base) % SECTION_BUCKET_SIZE ||
		ring->size % SECTION_BUCKET_SIZE ? -EIO : 0;
}

static int filter_section_size(const struct filter_ring *ring)
{
	void __iomem *payload;
	u32 bytes;

	if (filter_bucket_ring(ring))
		return -EIO;
	if (ring->available < SECTION_BUCKET_SIZE)
		return 0;
	payload = filter_payload_address(ring->rp);
	bytes = ((readb(payload + 1) & 0xf) << 8) | readb(payload + 2);
	bytes += 3;
	return bytes <= SECTION_BUCKET_SIZE ? bytes : -EBADMSG;
}

int xport_filter_check_section_number(unsigned int index)
{
	struct filter_ring ring;
	int ret = filter_snapshot(index, &ring, NULL);

	if (ret)
		return ret;
	return filter_bucket_ring(&ring) ? -EIO : rounddown(ring.available, SECTION_BUCKET_SIZE);
}

int xport_filter_check_section_size(unsigned int index)
{
	struct filter_ring ring;
	int ret = filter_snapshot(index, &ring, NULL);

	return ret ? ret : filter_section_size(&ring);
}

int xport_filter_read_section_data(unsigned int index, char __user *buffer, size_t len)
{
	struct filter_ring ring;
	void *copy;
	int bytes, ret;

	if (!len)
		return 0;
	ret = filter_snapshot(index, &ring, NULL);
	if (ret)
		return ret;
	bytes = filter_section_size(&ring);
	if (bytes <= 0)
		return bytes;
	if (bytes > len)
		return -EMSGSIZE;
	copy = kvmalloc(bytes, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	memcpy_fromio(copy, filter_payload_address(ring.rp), bytes);
	ret = copy_to_user(buffer, copy, bytes) ? -EFAULT :
		filter_commit(index, &ring, filter_advance(&ring, ring.rp, SECTION_BUCKET_SIZE), NULL);
	kvfree(copy);
	return ret ? ret : bytes;
}

int xport_filter_check_data_size(unsigned int index)
{
	struct filter_ring ring;
	int ret = filter_snapshot(index, &ring, NULL);

	return ret ? ret : rounddown(ring.available, 188);
}

int xport_filter_read_data(unsigned int index, char __user *buffer, size_t len)
{
	struct filter_ring ring;
	u32 bytes, tail;
	void *copy;
	int ret;

	if (!len)
		return 0;
	ret = filter_snapshot(index, &ring, NULL);
	if (ret)
		return ret;
	bytes = min_t(size_t, len, rounddown(ring.available, 188));
	if (!bytes)
		return 0;
	copy = kvmalloc(bytes, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	tail = min(bytes, ring.top - (ring.rp & FILTER_ADDRESS));
	memcpy_fromio(copy, filter_payload_address(ring.rp), tail);
	if (tail < bytes)
		memcpy_fromio(copy + tail, filter_payload_address(ring.base), bytes - tail);
	ret = copy_to_user(buffer, copy, bytes) ? -EFAULT :
		filter_commit(index, &ring, filter_advance(&ring, ring.rp, bytes), NULL);
	kvfree(copy);
	return ret ? ret : bytes;
}

static int filter_pes_finish(unsigned int index, struct filter_pes_plan *plan, int result)
{
	/* Poll can race a consumer. Do not turn that stale snapshot into an
	 * apparent corrupt packet, and never update RP from a readiness check.
	 */
	return xport_readl(FLT_BUF_RP_ADDR(index)) == plan->ring.raw_rp ? result : -EAGAIN;
}

static int filter_pes_plan(unsigned int index, struct filter_pes_plan *plan)
{
	struct filter_pes_cursor cached;
	u32 position, committed, target = 0, total = 0, distance;
	bool started = false;
	int ret;

	memset(plan, 0, sizeof(*plan));
	ret = filter_snapshot(index, &plan->ring, &cached);
	if (ret)
		return ret;
	if (filter_bucket_ring(&plan->ring))
		return -EIO;
	committed = rounddown(plan->ring.available, SECTION_BUCKET_SIZE);
	if (cached.valid && cached.rp == plan->ring.rp) {
		if (!cached.remaining || cached.remaining > plan->ring.size || cached.offset >= SECTION_BUCKET_SIZE - 4 ||
		    ((cached.end & FILTER_ADDRESS) - plan->ring.base) % SECTION_BUCKET_SIZE ||
		    filter_distance(&plan->ring, cached.rp, cached.end, &distance) || !distance || distance > committed)
			return -EIO;
		plan->cursor = cached;
		return filter_pes_finish(index, plan, cached.remaining);
	}
	position = plan->ring.rp;
	for (u32 offset = 0; offset < committed; offset += SECTION_BUCKET_SIZE) {
		void __iomem *bucket = filter_payload_address(position);
		u32 header = readl(bucket), size = header & 0xffff;
		u32 next = filter_advance(&plan->ring, position, SECTION_BUCKET_SIZE);
		bool first = header & BIT(16);

		if (size < 4 || size > SECTION_BUCKET_SIZE ||
		    (first && (size < 10 || (readl(bucket + 4) & 0xffffff) != 0x010000))) {
			plan->have_discard = true;
			plan->discard = next;
			return filter_pes_finish(index, plan, -EBADMSG);
		}
		if (first) {
			if (started) {
				if (target) {
					plan->have_discard = true;
					plan->discard = position; /* Retain the following valid SOP. */
					return filter_pes_finish(index, plan, -EBADMSG);
				}
				plan->cursor.end = position;
				plan->cursor.remaining = total;
				plan->cursor.valid = true;
				return filter_pes_finish(index, plan, total);
			}
			started = true;
			plan->cursor.rp = position;
			if (position != plan->ring.rp) {
				plan->have_discard = true;
				plan->discard = position;
			}
			target = (readb(bucket + 8) << 8) | readb(bucket + 9);
			if (target)
				target += 6;
		} else if (!started) {
			plan->have_discard = true;
			plan->discard = next;
			position = next;
			continue;
		}
		total += size - 4;
		if (target && total >= target) {
			plan->cursor.end = next;
			plan->cursor.remaining = target;
			plan->cursor.valid = true;
			return filter_pes_finish(index, plan, target);
		}
		position = next;
	}
	if (started && committed == plan->ring.size && !plan->have_discard) {
		plan->have_discard = true;
		plan->discard = position;
		return filter_pes_finish(index, plan, -EOVERFLOW);
	}
	return filter_pes_finish(index, plan, 0);
}

int xport_filter_check_pes_size(unsigned int index)
{
	struct filter_pes_plan plan;

	return filter_pes_plan(index, &plan);
}

int xport_filter_pes_poll(unsigned int index)
{
	struct filter_pes_plan plan;
	int ret = filter_pes_plan(index, &plan);

	return ret ? ret : plan.have_discard;
}

int xport_filter_read_pes_data(unsigned int index, char __user *buffer, size_t len)
{
	struct filter_pes_plan plan;
	struct filter_pes_cursor cursor;
	void *copy;
	u32 count, copied = 0, steps = 0;
	int ret;

	if (!len)
		return 0;
	ret = filter_pes_plan(index, &plan);
	if (ret <= 0) {
		if (plan.have_discard && (ret == 0 || ret == -EBADMSG || ret == -EOVERFLOW)) {
			int committed = filter_commit(index, &plan.ring, plan.discard, NULL);

			if (committed)
				return committed;
			if (!ret)
				ret = -EAGAIN; /* Orphan fragments were discarded; wait for a complete PES. */
		}
		return ret;
	}
	cursor = plan.cursor;
	count = min_t(size_t, len, cursor.remaining);
	copy = kvmalloc(count, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;
	while (copied < count && cursor.rp != cursor.end &&
	       steps++ < plan.ring.size / SECTION_BUCKET_SIZE) {
		void __iomem *bucket = filter_payload_address(cursor.rp);
		u32 size = readl(bucket) & 0xffff, take;

		if (size < 4 || size > SECTION_BUCKET_SIZE || cursor.offset > size - 4) {
			ret = -EBADMSG;
			goto free_copy;
		}
		size -= 4;
		take = min(count - copied, size - cursor.offset);
		if (take)
			memcpy_fromio(copy + copied, bucket + 4 + cursor.offset, take);
		copied += take;
		cursor.offset += take;
		if (cursor.offset == size) {
			cursor.rp = filter_advance(&plan.ring, cursor.rp, SECTION_BUCKET_SIZE);
			cursor.offset = 0;
		}
	}
	if (copied != count) {
		ret = -EBADMSG;
		goto free_copy;
	}
	cursor.remaining -= count;
	if (!cursor.remaining) {
		cursor.rp = cursor.end;
		cursor.valid = false;
	}
	ret = copy_to_user(buffer, copy, count) ? -EFAULT :
		filter_commit(index, &plan.ring, cursor.rp, cursor.valid ? &cursor : NULL);
free_copy:
	kvfree(copy);
	return ret ? ret : count;
}
