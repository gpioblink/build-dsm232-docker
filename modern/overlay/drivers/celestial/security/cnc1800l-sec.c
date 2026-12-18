// SPDX-License-Identifier: GPL-2.0-only
/* Current Linux frontend for the original GPL cncsec.ko userspace ABI.
 * Register algorithms live in the independently differential-tested core.
 * The boot chain must start the real security firmware; this driver does not
 * synthesize keys, firmware replies, decrypted output or success events.
 */
#include <linux/delay.h>
#include <linux/cnc1800l-security.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kref.h>
#include <linux/ktime.h>
#include <linux/mfd/syscon.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/regmap.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include <mach/mem_define.h>
#include "cnc1800l-sec-channel.h"

/* Every SDK ioctl encodes sizeof(u32), even for larger pointed payloads.
 * Do not replace these numbers with _IOW(..., sizeof(struct ...)).
 */
#define SEC_SET(nr) (0x40042a00U + (nr))
#define SEC_GET(nr) (0x80042a00U + (nr))
#define SEC_CHANNEL_BYTES 0x100000U
#define SEC_RING_BYTES (SEC_CHANNEL_BYTES / 2)
#define SEC_UNSET_MODE 0xff000000U

struct sec_device;
struct sec_endpoint {
	struct miscdevice misc;
	struct sec_device *sec;
	unsigned int minor; /* Logical SDK minor, independent of misc allocation. */
};
struct sec_channel {
	struct cnc_sec_channel state;
	void __iomem *memory;
	bool opened;
	u32 mode;
	u64 written, read;
	atomic_t events;
	wait_queue_head_t wait;
};
struct sec_device {
	struct kref ref;
	struct mutex lock; /* Complete transactions, including all mailbox words. */
	spinlock_t irq_lock; /* Shared enable/ack registers; never held asleep. */
	bool alive;
	void __iomem *crypto, *mailbox, *memory;
	struct regmap *clock;
	ktime_t deadline;
	struct cnc_sec_io io;
	struct sec_channel channel[CNC_SEC_CHANNELS];
	struct sec_endpoint endpoint[CNC_SEC_CHANNELS + 1];
};

static void __user *sec_user_ptr(u32 pointer)
{
	return (void __user *)(unsigned long)pointer;
}

static u32 sec_mmio_read(void *context, enum cnc_sec_region region, u32 offset)
{
	struct sec_device *sec = context;
	u32 value = 0;

	switch (region) {
	case CNC_SEC_CRYPTO: return readl(sec->crypto + offset);
	case CNC_SEC_MAILBOX: return readl(sec->mailbox + offset);
	case CNC_SEC_CLOCK:
		regmap_read(sec->clock, offset, &value);
		return value;
	default: return 0; /* No recovered operation uses XPORT registers. */
	}
}

static void sec_mmio_write(void *context, enum cnc_sec_region region, u32 offset, u32 value)
{
	struct sec_device *sec = context;

	switch (region) {
	case CNC_SEC_CRYPTO: writel(value, sec->crypto + offset); break;
	case CNC_SEC_MAILBOX: writel(value, sec->mailbox + offset); break;
	case CNC_SEC_CLOCK: regmap_write(sec->clock, offset, value); break;
	default: break;
	}
}

static int sec_firmware_wait(void *context, unsigned int attempt)
{
	struct sec_device *sec = context;

	if (!attempt)
		sec->deadline = ktime_add_ms(ktime_get(), 5000);
	if (signal_pending(current) || ktime_after(ktime_get(), sec->deadline))
		return -ETIMEDOUT;
	usleep_range(25, 100);
	return 0;
}

static void sec_free(struct kref *ref)
{
	kfree(container_of(ref, struct sec_device, ref));
}

/* A lookup pins the provider before dropping this lock. Removal unpublishes
 * first, then drains sec->lock before devm releases any MMIO resources.
 */
static DEFINE_MUTEX(sec_provider_lock);
static struct sec_device *sec_provider;

static int sec_provider_publish(struct sec_device *sec)
{
	int ret = 0;

	mutex_lock(&sec_provider_lock);
	if (sec_provider)
		ret = -EBUSY;
	else
		sec_provider = sec;
	mutex_unlock(&sec_provider_lock);
	return ret;
}

static void sec_provider_unpublish(struct sec_device *sec)
{
	mutex_lock(&sec_provider_lock);
	if (sec_provider == sec)
		sec_provider = NULL;
	mutex_unlock(&sec_provider_lock);
}

int cnc1800l_sec_set_descrambler_key(unsigned int slot, const u8 key[8])
{
	struct sec_device *sec;
	u32 words[2];
	int ret;

	if (!key || slot >= 16)
		return -EINVAL;
	if (mutex_lock_interruptible(&sec_provider_lock))
		return -ERESTARTSYS;
	sec = sec_provider;
	if (sec)
		kref_get(&sec->ref);
	mutex_unlock(&sec_provider_lock);
	if (!sec)
		return -ENODEV;
	if (mutex_lock_interruptible(&sec->lock)) {
		ret = -ERESTARTSYS;
		goto put;
	}
	if (!sec->alive) {
		ret = -ENODEV;
	} else {
		words[0] = get_unaligned_le32(key);
		words[1] = get_unaligned_le32(key + 4);
		ret = cnc_sec_key_write(&sec->io, 0x80000004, 0x200 | slot, words, sizeof(words));
		memzero_explicit(words, sizeof(words));
		if (ret)
			ret = -EIO;
	}
	mutex_unlock(&sec->lock);
put:
	kref_put(&sec->ref, sec_free);
	return ret;
}
EXPORT_SYMBOL_GPL(cnc1800l_sec_set_descrambler_key);

static void sec_disable_channel(struct sec_device *sec, unsigned int id)
{
	unsigned long flags;
	u32 mask = id ? 7U << (id * 4) : 7U;

	spin_lock_irqsave(&sec->irq_lock, flags);
	writel(readl(sec->crypto + 4) & ~mask, sec->crypto + 4);
	cnc_sec_channel_stop(&sec->io, id);
	spin_unlock_irqrestore(&sec->irq_lock, flags);
}

static void sec_reset_state(struct sec_channel *channel)
{
	channel->state.input.read = channel->state.input.base;
	channel->state.input.write = channel->state.input.base;
	channel->state.output.read = channel->state.output.base;
	channel->state.output.write = channel->state.output.base;
	channel->written = channel->read = 0;
	channel->mode = SEC_UNSET_MODE;
	atomic_set(&channel->events, 0);
}

static int sec_open(struct inode *inode, struct file *file)
{
	struct sec_endpoint *endpoint = container_of(file->private_data, struct sec_endpoint, misc);
	struct sec_device *sec = endpoint->sec;
	struct sec_channel *channel;
	int ret = 0;

	if (mutex_lock_interruptible(&sec->lock))
		return -ERESTARTSYS;
	if (!sec->alive) {
		ret = -ENODEV;
		goto out;
	}
	if (endpoint->minor) {
		channel = &sec->channel[endpoint->minor - 1];
		if (channel->opened) {
			ret = -EBUSY;
			goto out;
		}
		sec_reset_state(channel);
		ret = cnc_sec_channel_init(&sec->io, endpoint->minor - 1, &channel->state);
		if (ret)
			goto out;
		channel->opened = true;
	}
	kref_get(&sec->ref);
	file->private_data = endpoint;
	nonseekable_open(inode, file);
out:
	mutex_unlock(&sec->lock);
	return ret;
}

static int sec_release(struct inode *inode, struct file *file)
{
	struct sec_endpoint *endpoint = file->private_data;
	struct sec_device *sec = endpoint->sec;

	mutex_lock(&sec->lock);
	if (endpoint->minor) {
		struct sec_channel *channel = &sec->channel[endpoint->minor - 1];

		if (sec->alive)
			sec_disable_channel(sec, endpoint->minor - 1);
		channel->opened = false;
		sec_reset_state(channel);
		wake_up_all(&channel->wait);
	}
	mutex_unlock(&sec->lock);
	kref_put(&sec->ref, sec_free);
	return 0;
}

static int sec_control_ioctl(struct sec_device *sec, unsigned int cmd, void __user *arg)
{
	u32 parameter[3], value[4] = {};
	char version[32] = {};
	unsigned int bytes;
	unsigned long flags;
	int ret;

	switch (cmd) {
	case SEC_SET(0x0d):
		/* SEC_init in the original GPL module returns zero without MMIO. */
		return 0;
	case SEC_SET(0x0e):
		for (unsigned int id = 0; id < CNC_SEC_CHANNELS; id++) {
			sec_disable_channel(sec, id);
			sec_reset_state(&sec->channel[id]);
		}
		spin_lock_irqsave(&sec->irq_lock, flags);
		cnc_sec_term(&sec->io);
		spin_unlock_irqrestore(&sec->irq_lock, flags);
		return 0;
	case SEC_SET(0): case SEC_SET(1): case SEC_SET(4): case SEC_SET(5):
		if (copy_from_user(parameter, arg, 8))
			return -EFAULT;
		/* Preserve the shipped ioctl routing: even the two OTP-named SDK
		 * entry points call PV_read/PV_write. Never silently turn that ABI
		 * into irreversible OTP programming during a kernel upgrade.
		 */
		if (cmd & 1)
			return cnc_sec_pv_write(&sec->io, parameter[0], parameter[1]);
		ret = cnc_sec_pv_read(&sec->io, parameter[0], value);
		if (!ret && put_user(value[0], (u32 __user *)arg + 1))
			ret = -EFAULT;
		return ret;
	case SEC_SET(2): case SEC_SET(3):
		if (copy_from_user(parameter, arg, 12))
			return -EFAULT;
		if (!parameter[2] || parameter[2] > 128)
			return -1;
		bytes = DIV_ROUND_UP(parameter[2], 8);
		if (cmd == SEC_SET(3)) {
			if (copy_from_user(value, sec_user_ptr(parameter[1]), bytes))
				return -EFAULT;
			ret = cnc_sec_pv_generic_write(&sec->io, parameter[0], value, parameter[2]);
		} else {
			ret = cnc_sec_pv_generic_read(&sec->io, parameter[0], value, parameter[2]);
			if (!ret && copy_to_user(sec_user_ptr(parameter[1]), value, bytes))
				ret = -EFAULT;
		}
		memzero_explicit(value, sizeof(value));
		return ret;
	case SEC_SET(6): case SEC_SET(7):
		if (copy_from_user(parameter, arg, 8))
			return -EFAULT;
		if (!parameter[1] || parameter[1] > sizeof(version))
			return -3;
		ret = cmd == SEC_SET(6) ? cnc_sec_chip_revision(&sec->io, version, parameter[1]) :
			cnc_sec_software_version(version, parameter[1]);
		if (!ret && copy_to_user(sec_user_ptr(parameter[0]), version, parameter[1]))
			ret = -EFAULT;
		return ret;
	default:
		return -EINVAL;
	}
}

static void sec_copy_to_ring(void __iomem *memory, const struct cnc_sec_ring *ring,
			     u32 pointer, const void *buffer, u32 bytes)
{
	u32 offset = (pointer & ~CNC_SEC_TOGGLE) - ring->base;
	u32 first = min(bytes, ring->size - offset);

	memcpy_toio(memory + offset, buffer, first);
	if (bytes > first)
		memcpy_toio(memory, buffer + first, bytes - first);
}

static void sec_copy_from_ring(void *buffer, void __iomem *memory,
			       const struct cnc_sec_ring *ring, u32 pointer, u32 bytes)
{
	u32 offset = (pointer & ~CNC_SEC_TOGGLE) - ring->base;
	u32 first = min(bytes, ring->size - offset);

	memcpy_fromio(buffer, memory + offset, first);
	if (bytes > first)
		memcpy_fromio(buffer + first, memory, bytes - first);
}

static int sec_flush(struct sec_device *sec, unsigned int id)
{
	struct sec_channel *channel = &sec->channel[id];
	struct cnc_sec_ring *ring = &channel->state.input;
	ktime_t deadline = ktime_add_ms(ktime_get(), 5000);
	u32 free, pointer;
	__le32 marker = cpu_to_le32(0xbeefbeef);
	int ret;

	if (!channel->state.stream)
		return 0; /* SDK ioctl explicitly excludes block channel 0. */
	if (!(ring->write & 63)) {
		for (;;) {
			ret = cnc_sec_channel_input_free(&sec->io, id, &channel->state, &free);
			if (ret)
				return ret;
			if (free >= sizeof(marker))
				break;
			if (ktime_after(ktime_get(), deadline))
				return -ETIMEDOUT;
			if (signal_pending(current))
				return -ERESTARTSYS;
			usleep_range(50, 200);
		}
		ret = cnc_sec_ring_advance(ring, ring->write, sizeof(marker), &pointer);
		if (ret)
			return ret;
		sec_copy_to_ring(channel->memory, ring, ring->write, &marker, sizeof(marker));
		wmb();
		cnc_sec_channel_input_write(&sec->io, id, &channel->state, pointer);
	}
	return cnc_sec_channel_flush(&sec->io, id);
}

static int sec_channel_ioctl(struct sec_device *sec, unsigned int id,
			      unsigned int cmd, void __user *arg)
{
	struct sec_channel *channel = &sec->channel[id];
	struct cnc_sec_channel *state = &channel->state;
	u32 parameter[6], value, next, available, distance;
	u8 iv[16] = {}, key[16] = {}, session[32] = {};
	unsigned long flags;
	int ret;

	switch (cmd) {
	case SEC_SET(8):
		if (copy_from_user(parameter, arg, 12))
			return -EFAULT;
		if (parameter[0] & 0xff00) {
			if (!parameter[1] || parameter[2] > sizeof(iv))
				return -3;
			if (copy_from_user(iv, sec_user_ptr(parameter[1]), parameter[2]))
				return -EFAULT;
		}
		ret = cnc_sec_set_crypto_mode(&sec->io, id, parameter[0], iv, parameter[2], true);
		channel->mode = ret ? SEC_UNSET_MODE : parameter[0];
		return ret;
	case SEC_GET(0x1b):
		if (copy_from_user(parameter, arg, 12))
			return -EFAULT;
		if (parameter[2] > sizeof(iv) || channel->mode == SEC_UNSET_MODE)
			return -3;
		ret = cnc_sec_get_crypto_iv(&sec->io, id, channel->mode, iv, &parameter[2]);
		if (!ret && copy_to_user(sec_user_ptr(parameter[1]), iv, parameter[2]))
			ret = -EFAULT;
		return ret;
	case SEC_SET(0x0b): case SEC_SET(0x0c):
		if (copy_from_user(parameter, arg, 20))
			return -EFAULT;
		if (parameter[4] != sizeof(key))
			return -1;
		if (copy_from_user(key, sec_user_ptr(parameter[2]), sizeof(key)))
			return -EFAULT;
		if (cmd == SEC_SET(0x0c)) {
			if (copy_from_user(session, sec_user_ptr(parameter[1]), sizeof(session))) {
				memzero_explicit(key, sizeof(key));
				return -EFAULT;
			}
			ret = cnc_sec_set_content_key(&sec->io, id, parameter[0], session, key, parameter[4]);
		} else {
			ret = cnc_sec_set_host_key(&sec->io, id, parameter[0], key, parameter[4]);
		}
		memzero_explicit(key, sizeof(key));
		memzero_explicit(session, sizeof(session));
		return ret;
	case SEC_SET(0x0f): return cnc_sec_channel_stop(&sec->io, id);
	case SEC_SET(0x10):
		wmb();
		return cnc_sec_channel_start(&sec->io, id);
	case SEC_SET(0x11): return sec_flush(sec, id);
	case SEC_SET(0x12): case SEC_SET(0x13):
	case SEC_SET(0x14): case SEC_SET(0x15):
	case SEC_SET(0x16): case SEC_SET(0x17):
		spin_lock_irqsave(&sec->irq_lock, flags);
		ret = cnc_sec_channel_notify(&sec->io, id, state->stream,
			(cmd - SEC_SET(0x12)) / 2, !(cmd & 1));
		spin_unlock_irqrestore(&sec->irq_lock, flags);
		return ret;
	case SEC_SET(0x18):
		ret = cnc_sec_channel_done(&sec->io, id, &value);
		msleep(5);
		return ret ?: put_user(value, (u32 __user *)arg);
	case SEC_SET(0x19):
		if (state->stream) {
			ret = cnc_sec_channel_output_size(&sec->io, id, state, &value);
			if (ret)
				return ret;
		} else {
			value = state->output.size;
		}
		value = min_t(u64, value, channel->written - channel->read);
		return put_user(value, (u32 __user *)arg);
	case SEC_SET(0x1a):
		ret = cnc_sec_channel_input_free(&sec->io, id, state, &value);
		return ret ?: put_user(value, (u32 __user *)arg);
	case SEC_GET(0x1c):
		parameter[0] = state->input.base;
		parameter[1] = state->input.size;
		parameter[2] = state->output.base;
		parameter[3] = state->output.size;
		parameter[4] = state->input.base;
		parameter[5] = SEC_CHANNEL_BYTES;
		return copy_to_user(arg, parameter, 24) ? -EFAULT : 0;
	case SEC_SET(0x1c): case SEC_SET(0x1d):
		if (get_user(value, (u32 __user *)arg))
			return -EFAULT;
		if (value > (cmd == SEC_SET(0x1c) ? state->input.size : state->output.size))
			return -EINVAL;
		return cnc_sec_channel_threshold(&sec->io, id, state->stream, value);
	case SEC_GET(0x1e):
		parameter[0] = state->output.write;
		parameter[1] = state->output.read;
		return copy_to_user(arg, parameter, 8) ? -EFAULT : 0;
	case SEC_GET(0x1f):
		parameter[0] = state->input.write;
		parameter[1] = state->input.read;
		return copy_to_user(arg, parameter, 8) ? -EFAULT : 0;
	case SEC_SET(0x1e): case SEC_SET(0x20):
		if (get_user(next, (u32 __user *)arg))
			return -EFAULT;
		if (!state->stream)
			return -3;
		/* Bound a zero-copy producer/consumer update to real available
		 * bytes, including the wrap bit; never let userspace DMA outside
		 * its channel or publish data the accelerator hasn't produced.
		 */
		if (cmd == SEC_SET(0x20)) {
			struct cnc_sec_ring delta = state->input;

			ret = cnc_sec_channel_input_free(&sec->io, id, state, &available);
			delta.read = state->input.write;
			delta.write = next;
			if (ret || cnc_sec_ring_used(&delta, &distance) || distance > available)
				return -3;
			wmb();
			return cnc_sec_channel_input_write(&sec->io, id, state, next);
		} else {
			struct cnc_sec_ring delta = state->output;

			ret = cnc_sec_channel_output_size(&sec->io, id, state, &available);
			delta.read = state->output.read;
			delta.write = next;
			if (ret || cnc_sec_ring_used(&delta, &distance) || distance > available)
				return -3;
			return cnc_sec_channel_output_read(&sec->io, id, state, next);
		}
	default:
		return -EINVAL;
	}
}

static long sec_ioctl(struct file *file, unsigned int cmd, unsigned long argument)
{
	struct sec_endpoint *endpoint = file->private_data;
	struct sec_device *sec = endpoint->sec;
	void __user *arg = (void __user *)argument;
	int ret;

	if (mutex_lock_interruptible(&sec->lock))
		return -ERESTARTSYS;
	if (!sec->alive)
		ret = -ENODEV;
	else if (!endpoint->minor)
		ret = sec_control_ioctl(sec, cmd, arg);
	else
		ret = sec_channel_ioctl(sec, endpoint->minor - 1, cmd, arg);
	mutex_unlock(&sec->lock);
	return ret;
}

static ssize_t sec_transfer(struct file *file, char __user *user, size_t count, bool writing)
{
	struct sec_endpoint *endpoint = file->private_data;
	struct sec_device *sec = endpoint->sec;
	struct sec_channel *channel;
	struct cnc_sec_ring *ring;
	u32 bytes, next, pointer;
	void *buffer = NULL;
	ssize_t ret;

	if (!endpoint->minor)
		return 0;
	if (!(file->f_flags & O_NONBLOCK))
		return -EAGAIN; /* This is the SDK's supported I/O mode. */
	if (mutex_lock_interruptible(&sec->lock))
		return -ERESTARTSYS;
	if (!sec->alive) {
		ret = -ENODEV;
		goto out;
	}
	channel = &sec->channel[endpoint->minor - 1];
	ring = writing ? &channel->state.input : &channel->state.output;
	if (!channel->state.stream && count > ring->size) {
		ret = -1;
		goto out;
	}
	if (writing) {
		ret = cnc_sec_channel_input_free(&sec->io, endpoint->minor - 1, &channel->state, &bytes);
	} else if (channel->state.stream) {
		ret = cnc_sec_channel_output_size(&sec->io, endpoint->minor - 1, &channel->state, &bytes);
	} else {
		bytes = ring->size;
		ret = 0;
	}
	if (ret)
		goto out;
	bytes = min_t(size_t, bytes, count);
	/* Bound the copy before touching DMA memory; the SDK clamped only
	 * its return value after copying, exposing unwritten output bytes.
	 */
	if (!writing)
		bytes = min_t(u64, bytes, channel->written - channel->read);
	ret = 0;
	if (!bytes)
		goto out;
	pointer = channel->state.stream ? (writing ? ring->write : ring->read) : ring->base;
	ret = cnc_sec_ring_advance(ring, pointer, bytes, &next);
	if (ret)
		goto out;
	buffer = kvmalloc(bytes, GFP_KERNEL);
	if (!buffer) {
		ret = -ENOMEM;
		goto out;
	}
	if (writing) {
		if (copy_from_user(buffer, user, bytes)) {
			ret = -EFAULT;
			goto out;
		}
		sec_copy_to_ring(channel->memory, ring, pointer, buffer, bytes);
		wmb();
		if (channel->state.stream)
			ret = cnc_sec_channel_input_write(&sec->io, endpoint->minor - 1, &channel->state, next);
		else
			writel(bytes, sec->crypto + (endpoint->minor - 1) * 0x100 + 0x20);
		if (!ret)
			channel->written += bytes;
	} else {
		rmb();
		sec_copy_from_ring(buffer, channel->memory + SEC_RING_BYTES, ring, pointer, bytes);
		if (copy_to_user(user, buffer, bytes)) {
			ret = -EFAULT;
			goto out;
		}
		if (channel->state.stream)
			ret = cnc_sec_channel_output_read(&sec->io, endpoint->minor - 1, &channel->state, next);
		if (!ret)
			channel->read += bytes;
	}
	if (!ret)
		ret = bytes;
out:
	if (buffer)
		kvfree_sensitive(buffer, bytes);
	mutex_unlock(&sec->lock);
	return ret;
}

static ssize_t sec_read(struct file *file, char __user *user, size_t bytes, loff_t *offset)
{
	return sec_transfer(file, user, bytes, false);
}

static ssize_t sec_write(struct file *file, const char __user *user, size_t bytes, loff_t *offset)
{
	return sec_transfer(file, (char __user *)user, bytes, true);
}

static __poll_t sec_poll(struct file *file, poll_table *table)
{
	struct sec_endpoint *endpoint = file->private_data;
	struct sec_channel *channel;
	u32 events;
	__poll_t mask = 0;

	if (!endpoint->minor)
		return 0;
	channel = &endpoint->sec->channel[endpoint->minor - 1];
	poll_wait(file, &channel->wait, table);
	if (!READ_ONCE(endpoint->sec->alive))
		return EPOLLHUP | EPOLLERR;
	events = atomic_xchg(&channel->events, 0);
	if (events & CNC_SEC_EVENT_IN) mask |= EPOLLIN | EPOLLMSG;
	if (events & CNC_SEC_EVENT_OUT) mask |= EPOLLOUT | EPOLLMSG;
	if (events & CNC_SEC_EVENT_END) mask |= EPOLLPRI | EPOLLMSG;
	return mask;
}

static const struct file_operations sec_fops = {
	.owner = THIS_MODULE,
	.open = sec_open,
	.release = sec_release,
	.read = sec_read,
	.write = sec_write,
	.unlocked_ioctl = sec_ioctl,
	.poll = sec_poll,
};

static irqreturn_t sec_irq(int irq, void *context)
{
	struct sec_device *sec = context;
	u32 status, events[CNC_SEC_CHANNELS];
	unsigned long flags;
	unsigned int id;

	spin_lock_irqsave(&sec->irq_lock, flags);
	status = cnc_sec_channel_irq(&sec->io, events);
	spin_unlock_irqrestore(&sec->irq_lock, flags);
	for (id = 0; id < CNC_SEC_CHANNELS; id++) {
		if (events[id]) {
			atomic_or(events[id], &sec->channel[id].events);
			wake_up_interruptible(&sec->channel[id].wait);
		}
	}
	return status ? IRQ_HANDLED : IRQ_NONE;
}

static int sec_probe(struct platform_device *pdev)
{
	static const char * const names[] = { "sec_io", "crypto_chl0", "crypto_chl1", "crypto_chl2" };
	struct sec_device *sec;
	struct resource *resource;
	int irq, ret, registered = 0;
	unsigned int id;

	sec = kzalloc(sizeof(*sec), GFP_KERNEL);
	if (!sec)
		return -ENOMEM;
	kref_init(&sec->ref);
	mutex_init(&sec->lock);
	spin_lock_init(&sec->irq_lock);
	sec->crypto = devm_platform_ioremap_resource_byname(pdev, "crypto");
	sec->mailbox = devm_platform_ioremap_resource_byname(pdev, "mailbox");
	sec->memory = devm_platform_ioremap_resource_byname(pdev, "dma");
	sec->clock = syscon_regmap_lookup_by_phandle(pdev->dev.of_node, "celestial,clock-syscon");
	if (IS_ERR(sec->crypto) || IS_ERR(sec->mailbox) || IS_ERR(sec->memory) || IS_ERR(sec->clock)) {
		ret = IS_ERR(sec->crypto) ? PTR_ERR(sec->crypto) : IS_ERR(sec->mailbox) ? PTR_ERR(sec->mailbox) :
			IS_ERR(sec->memory) ? PTR_ERR(sec->memory) : PTR_ERR(sec->clock);
		goto free;
	}
	resource = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dma");
	if (!resource || resource->start != CRYPTO_MEM_REGION ||
	    resource_size(resource) != CRYPTO_MEM_SIZE || CRYPTO_MEM_SIZE != 3 * SEC_CHANNEL_BYTES) {
		ret = -EINVAL;
		goto free;
	}
	sec->io = (struct cnc_sec_io) { sec_mmio_read, sec_mmio_write, sec_firmware_wait, sec };
	for (id = 0; id < CNC_SEC_CHANNELS; id++) {
		struct sec_channel *channel = &sec->channel[id];
		u32 base = resource->start + id * SEC_CHANNEL_BYTES;

		channel->memory = sec->memory + id * SEC_CHANNEL_BYTES;
		channel->state.input = (struct cnc_sec_ring) { base, SEC_RING_BYTES, base, base };
		base += SEC_RING_BYTES;
		channel->state.output = (struct cnc_sec_ring) { base, SEC_RING_BYTES, base, base };
		channel->state.stream = !!id;
		init_waitqueue_head(&channel->wait);
		sec_reset_state(channel);
	}
	irq = platform_get_irq(pdev, 0);
	if (irq < 0) {
		ret = irq;
		goto free;
	}
	/* No IRQ handler is installed while the reset/clock transaction runs. */
	cnc_sec_reset(&sec->io);
	ret = devm_request_irq(&pdev->dev, irq, sec_irq, 0, dev_name(&pdev->dev), sec);
	if (ret)
		goto free;
	platform_set_drvdata(pdev, sec);
	sec->alive = true;
	for (id = 0; id < ARRAY_SIZE(sec->endpoint); id++) {
		struct sec_endpoint *endpoint = &sec->endpoint[id];

		endpoint->sec = sec;
		endpoint->minor = id;
		endpoint->misc = (struct miscdevice) {
			.minor = MISC_DYNAMIC_MINOR, .name = names[id],
			.fops = &sec_fops, .parent = &pdev->dev, .mode = 0600,
		};
		ret = misc_register(&endpoint->misc);
		if (ret)
			goto deregister;
		registered++;
	}
	ret = sec_provider_publish(sec);
	if (ret)
		goto deregister;
	dev_info(&pdev->dev, "SDK sec_io/crypto_chl0..2 ABI, real mailbox and 3 MiB DMA carveout\n");
	return 0;
deregister:
	while (registered)
		misc_deregister(&sec->endpoint[--registered].misc);
	mutex_lock(&sec->lock);
	sec->alive = false;
	for (id = 0; id < CNC_SEC_CHANNELS; id++) {
		sec_disable_channel(sec, id);
		wake_up_interruptible(&sec->channel[id].wait);
	}
	mutex_unlock(&sec->lock);
	devm_free_irq(&pdev->dev, irq, sec);
	cnc_sec_term(&sec->io);
free:
	kref_put(&sec->ref, sec_free);
	return dev_err_probe(&pdev->dev, ret, "security driver setup failed\n");
}

static void sec_remove(struct platform_device *pdev)
{
	struct sec_device *sec = platform_get_drvdata(pdev);
	unsigned int id;

	sec_provider_unpublish(sec);
	/* misc_open is serialized against deregistration. Keep state allocated
	 * until all already-open files have released their reference.
	 */
	for (id = 0; id < ARRAY_SIZE(sec->endpoint); id++)
		misc_deregister(&sec->endpoint[id].misc);
	mutex_lock(&sec->lock);
	sec->alive = false;
	for (id = 0; id < CNC_SEC_CHANNELS; id++) {
		sec_disable_channel(sec, id);
		wake_up_interruptible(&sec->channel[id].wait);
	}
	mutex_unlock(&sec->lock);
	devm_free_irq(&pdev->dev, platform_get_irq(pdev, 0), sec);
	cnc_sec_term(&sec->io);
	kref_put(&sec->ref, sec_free);
}

static const struct of_device_id sec_of_match[] = {
	{ .compatible = "celestial,cnc1800l-security" }, {}
};
MODULE_DEVICE_TABLE(of, sec_of_match);
static struct platform_driver sec_driver = {
	.probe = sec_probe,
	.remove = sec_remove,
	.driver = { .name = "cnc1800l-security", .of_match_table = sec_of_match },
};
module_platform_driver(sec_driver);
MODULE_DESCRIPTION("CNC1800L security mailbox and SDK crypto-channel ABI");
MODULE_LICENSE("GPL");
