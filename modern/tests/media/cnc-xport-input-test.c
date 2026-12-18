// SPDX-License-Identifier: GPL-2.0-only
/* Production write/poll/readiness with real kernel wait queues, signals,
 * semaphores and usercopy. The DMA payload writers and MMIO are fixtures;
 * this does not execute the production DMA descriptors or physical DMA.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/mman.h>
#include <linux/mm.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>

#include "cnc-audio-board-config.h"
#define xport_mem_base input_payload_memory
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../arch/arm/mach-celestial/include/mach/mux.h"
#include "cnc-xport-header.h"
#include "../../drivers/celestial/xport/xport_dma1800.h"

#define PAYLOAD_BYTES (188 * 5)
struct input_context {
	XPORT_DEV device;
	wait_queue_head_t queues[2];
	struct file *file;
	void __user *user;
	u8 payload[PAYLOAD_BYTES], received[PAYLOAD_BYTES];
	u32 registers[0x1000 / sizeof(u32)];
	int results[4];
	unsigned int scripted, calls, copied, mode, pause_after;
	bool skip_usercopy, bad_access;
	struct task_struct *task;
	struct completion waiting, done;
	ssize_t result;
	int mips_begin_error, mips_send_error, mips_ack_error;
	bool mips_locked, mips_bad;
	unsigned int mips_command, mips_value, mips_sends, mips_acks, mips_ends;
	int pinmux_error;
	unsigned int pinmux_calls;
};
static struct input_context *context;
void __iomem *input_payload_memory;
#include "cnc-xport-input-state.h"
static DECLARE_WAIT_QUEUE_HEAD(crc_wait_queue);
static unsigned int crc_err_idx = 0xffff, last_crc_error_idx = -1;

static void set_register(unsigned int address, u32 value)
{
	u32 offset = address & 0xfffff;

	if (offset >= sizeof(context->registers) || offset % sizeof(u32)) {
		context->bad_access = true;
		return;
	}
	WRITE_ONCE(context->registers[offset / sizeof(u32)], value);
}

static u32 get_register(int address)
{
	u32 offset = (u32)address & 0xfffff;
	u32 value;

	if (offset >= sizeof(context->registers) || offset % sizeof(u32)) {
		context->bad_access = true;
		return 0;
	}
	value = READ_ONCE(context->registers[offset / sizeof(u32)]);
	if ((u32)address == XPORT_CFG_ADDR0 && !value &&
	    context->device.irq_wait_queue_ptr && waitqueue_active(context->device.irq_wait_queue_ptr))
		complete(&context->waiting);
	return value;
}

static int payload_writer(const char __user *buffer, size_t length, unsigned int channel,
			  ssize_t packet_size, unsigned int mode)
{
	int result;

	context->mode = mode;
	result = context->calls < context->scripted ? context->results[context->calls] : length;
	context->calls++;
	if (result <= 0) {
		if (!result || result == -EAGAIN)
			set_register(XPORT_CFG_ADDR0, 0);
		return result;
	}
	if (result > length || result > sizeof(context->received) - context->copied)
		return -EIO;
	if (!context->skip_usercopy &&
	    copy_from_user(context->received + context->copied, buffer, result))
		return -EFAULT;
	context->copied += result;
	if (context->pause_after && context->copied >= context->pause_after)
		set_register(XPORT_CFG_ADDR0, 0);
	return result;
}

int xport_dma_write(const char __user *buffer, size_t length, unsigned int channel, ssize_t packet_size)
{
	return payload_writer(buffer, length, channel, packet_size, 2);
}

int xport_dma_direct_write(const char __user *buffer, size_t length, unsigned int channel, ssize_t packet_size)
{
	return payload_writer(buffer, length, channel, packet_size, 3);
}

static unsigned int fixture_filter_data(unsigned int filter) { return 0; }
#define xport_readl get_register
#define xport_writel set_register
#define xport_filter_check_section_number fixture_filter_data
#define xport_filter_check_pes_size fixture_filter_data
#define xport_filter_pes_poll fixture_filter_data
#define xport_filter_check_section_size fixture_filter_data
#define xport_filter_check_data_size fixture_filter_data
#define irq0_dma0_wait_queue (context->queues[0])
#define irq0_dma1_wait_queue (context->queues[1])
#define TS_SIZE 188
static int input_pinmux(XPORT_MODE mode) { context->pinmux_calls++; return context->pinmux_error; }
#define pinmux_set_xportmode input_pinmux
static int input_mips_begin(void)
{
	if (context->mips_locked)
		context->mips_bad = true;
	if (context->mips_begin_error)
		return context->mips_begin_error;
	context->mips_locked = true;
	return 0;
}
static void input_mips_end(void)
{
	if (!context->mips_locked)
		context->mips_bad = true;
	context->mips_locked = false;
	context->mips_ends++;
}
static int input_mips_write(unsigned int command, unsigned int value)
{
	if (!context->mips_locked)
		context->mips_bad = true;
	context->mips_command = command;
	context->mips_value = value;
	context->mips_sends++;
	return context->mips_send_error;
}
static int input_mips_idle(void)
{
	if (!context->mips_locked)
		context->mips_bad = true;
	context->mips_acks++;
	return context->mips_ack_error;
}
static int xport_firmware_initialize(void) { return -EOPNOTSUPP; }
#define xport_mips_transaction_begin input_mips_begin
#define xport_mips_transaction_end input_mips_end
#define xport_mips_write_locked input_mips_write
#define xport_mips_wait_idle_locked input_mips_idle
#include "cnc-xport-input.h"

#define DMA_ENB 1
static int sdk_half_empty_check(unsigned int dma_id, unsigned int chl_id);
#define xport_dma_half_empty_check sdk_half_empty_check
#include "cnc-xport-sdk-ready.h"
#undef xport_dma_half_empty_check

static int fixture_open(struct inode *inode, struct file *file)
{
	file->private_data = &context->device;
	return 0;
}
static const struct file_operations input_fops = {
	.owner = THIS_MODULE,
	.open = fixture_open,
	.write = xport_write,
	.poll = xport_poll,
	.unlocked_ioctl = input_mode_ioctl,
};

static int create_input_node(void)
{
	struct path parent;
	struct dentry *child;
	int ret;

	child = start_creating_path(AT_FDCWD, "/dev/cnc_xport_input_kunit", &parent, 0);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
		S_IFCHR | 0600, MKDEV(XPORT_MAJOR, XPORT_MINOR_CHL(0)), NULL);
	end_creating_path(&parent, child);
	return ret;
}

static int input_suite_init(struct kunit_suite *suite)
{
	int ret;

	wait_for_initramfs();
	ret = register_chrdev(XPORT_MAJOR, "cnc_xport_input_kunit", &input_fops);
	if (ret < 0)
		return ret;
	scoped_with_init_fs()
		ret = create_input_node();
	if (ret)
		unregister_chrdev(XPORT_MAJOR, "cnc_xport_input_kunit");
	return ret;
}

static void input_suite_exit(struct kunit_suite *suite)
{
	unregister_chrdev(XPORT_MAJOR, "cnc_xport_input_kunit");
}

static void close_input(void *file)
{
	filp_close(file, NULL);
	flush_delayed_fput();
}

static void enable_channel(unsigned int channel, unsigned int mode)
{
	set_register(XPORT_CFG_ADDR0, BIT(channel * 8));
	set_register(IN_CHL_CFG_ADDR(channel), (mode << 29) | IN_CHL_CFG_DEF(channel));
	set_register(IN_CHL_RP_ADDR(channel), 0);
	set_register(IN_CHL_WP_ADDR(channel), 0);
	set_register(XPORT_CHL_DMA_WP_ADDR(channel), 0);
}

static int input_init(struct kunit *test)
{
	unsigned long address;
	unsigned int i;
	int ret;

	context = kunit_kzalloc(test, sizeof(*context), GFP_KERNEL);
	if (!context)
		return -ENOMEM;
	test->priv = context;
	memset(xport_input_generation, 0, sizeof(xport_input_generation));
	memset(xport_input_faulted, 0, sizeof(xport_input_faulted));
	memset(xport_input_type, 0, sizeof(xport_input_type));
	xport_input_packet_size[0] = xport_input_packet_size[1] = 188;
	xport_fw_loaded = xport_fw_ready = true;
	for (i = 0; i < ARRAY_SIZE(context->queues); i++)
		init_waitqueue_head(&context->queues[i]);
	init_completion(&context->waiting);
	init_completion(&context->done);
	context->device.dev_minor = XPORT_MINOR_CHL(0);
	context->device.packet_size = 188;
	context->device.stream_type = XPORT_INPUT_TS_TYPE;
	context->device.irq_wait_queue_ptr = &context->queues[0];
	memset(xport_dma, 0, sizeof(xport_dma));
	sema_init(&xport_dma[0].dma_sem, 1);
	for (i = 0; i < ARRAY_SIZE(dir_dma); i++) {
		sema_init(&dir_dma[i].dir_sem, 1);
		xport_dma[0].dma_list[i].max_block_num = DMA0_MAX_BLOCK_NUM;
	}
	enable_channel(0, 2);
	scoped_with_init_fs()
		context->file = filp_open("/dev/cnc_xport_input_kunit", O_RDWR | O_NONBLOCK, 0);
	if (IS_ERR(context->file))
		return PTR_ERR(context->file);
	ret = kunit_add_action_or_reset(test, close_input, context->file);
	if (ret)
		return ret;
	address = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (IS_ERR_VALUE(address) || !address)
		return -ENOMEM;
	context->user = (void __user *)address;
	for (i = 0; i < sizeof(context->payload); i++)
		context->payload[i] = i * 17 + 3;
	return copy_to_user(context->user, context->payload, sizeof(context->payload)) ? -EFAULT : 0;
}

static ssize_t write_bytes(const void __user *buffer, size_t count)
{
	loff_t offset = 0;

	return context->file->f_op->write(context->file, buffer, count, &offset);
}

static void sdk_ready_states_match_and_disabled_path_no_longer_leaks_lock(struct kunit *test)
{
	static const u32 pointers[][2] = {
		{ 0, 0 }, { 100, 0 }, { 128, 0 }, { 129, 0 },
		{ 255, 0 }, { 0x80000000, 255 }, { 0x80000000, 128 },
		{ 0x80000000, 127 }, { 0x80000000, 0 },
	};
	unsigned int channel, mode, i;

	for (channel = 0; channel < 2; channel++) {
		for (mode = 2; mode <= 3; mode++) {
			enable_channel(channel, mode);
			for (i = 0; i < ARRAY_SIZE(pointers); i++) {
				int original, ported_result;

				set_register(mode == 3 ? XPORT_CHL_DMA_WP_ADDR(channel) : IN_CHL_WP_ADDR(channel), pointers[i][0]);
				set_register(IN_CHL_RP_ADDR(channel), pointers[i][1]);
				original = sdk_half_empty_check(0, channel);
				ported_result = xport_dma_half_empty_check(0, channel);
				KUNIT_EXPECT_EQ(test, ported_result, original ? -EAGAIN : 0);
			}
		}
	}
	enable_channel(0, 2);
	set_register(XPORT_CFG_ADDR0, 0);
	KUNIT_EXPECT_EQ(test, sdk_half_empty_check(0, 0), -EFAULT);
	KUNIT_EXPECT_EQ(test, down_trylock(&xport_dma[0].dma_sem), 1);
	/* Restore the permit leaked by the actual old SDK function. */
	up(&xport_dma[0].dma_sem);
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(0, 0), -EAGAIN);
	KUNIT_ASSERT_EQ(test, down_trylock(&xport_dma[0].dma_sem), 0);
	/* Advisory checks remain non-sleeping while a writer owns this lock. */
	enable_channel(0, 2);
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(0, 0), 0);
	up(&xport_dma[0].dma_sem);
}

static void invalid_ring_state_and_uninitialized_engine_are_rejected(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(1, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(0, 2), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_dma_reset(1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_dma_enable(1), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_dma_input_check(1), -EINVAL);
	set_register(IN_CHL_CFG_ADDR(0), 2U << 29);
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(0, 0), -EIO);
	enable_channel(0, 2);
	set_register(IN_CHL_RP_ADDR(0), 256);
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(0, 0), -EIO);
	enable_channel(0, 2);
	xport_dma[0].dma_list[0].next_index = DMA0_MAX_BLOCK_NUM;
	set_register(DMA_INPUT0_HEAD_ADDR, DMA0_LIST0_HEAD_ADDR | BIT(31));
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(0, 0), -EAGAIN);
	set_register(DMA_INPUT0_HEAD_ADDR, 0);
	KUNIT_EXPECT_EQ(test, xport_dma_half_empty_check(0, 0), 0);
	KUNIT_EXPECT_FALSE(test, context->bad_access);
}

static void zero_and_invalid_requests_do_not_reach_dma(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, write_bytes(NULL, 0), 0L);
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, 187), (ssize_t)-EINVAL);
	xport_input_packet_size[0] = 0;
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, 188), (ssize_t)-EINVAL);
	xport_input_packet_size[0] = 188;
	xport_input_type[0] = XPORT_INPUT_M2TS_TYPE;
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, 188), (ssize_t)-EINVAL);
	context->device.dev_minor = XPORT_MINOR;
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, 188), (ssize_t)-EINVAL);
	KUNIT_EXPECT_EQ(test, context->calls, 0U);
}

static void short_writes_accumulate_and_advance_actual_user_data(struct kunit *test)
{
	context->results[0] = 188;
	context->results[1] = context->results[2] = 376;
	context->scripted = 3;
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, PAYLOAD_BYTES), (ssize_t)PAYLOAD_BYTES);
	KUNIT_EXPECT_EQ(test, context->calls, 3U);
	KUNIT_EXPECT_EQ(test, context->copied, (unsigned int)PAYLOAD_BYTES);
	KUNIT_EXPECT_MEMEQ(test, context->received, context->payload, PAYLOAD_BYTES);
	KUNIT_EXPECT_EQ(test, context->mode, 2U);
}

static void nonblocking_busy_returns_eagain_or_completed_prefix(struct kunit *test)
{
	set_register(XPORT_CFG_ADDR0, 0);
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, 188), (ssize_t)-EAGAIN);
	KUNIT_EXPECT_EQ(test, context->calls, 0U);
	enable_channel(0, 2);
	context->results[0] = 188;
	context->results[1] = 0;
	context->scripted = 2;
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, PAYLOAD_BYTES), (ssize_t)188);
	KUNIT_EXPECT_MEMEQ(test, context->received, context->payload, 188);
	KUNIT_EXPECT_EQ(test, context->calls, 2U);
}

static void backend_errors_preserve_completed_prefix_and_direct_mode(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, write_bytes(NULL, 188), (ssize_t)-EFAULT);
	context->calls = 0;
	context->results[0] = 188;
	context->results[1] = -EFAULT;
	context->scripted = 2;
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, PAYLOAD_BYTES), (ssize_t)188);
	KUNIT_EXPECT_MEMEQ(test, context->received, context->payload, 188);
	context->calls = context->copied = context->scripted = 0;
	enable_channel(0, 3);
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, PAYLOAD_BYTES), (ssize_t)PAYLOAD_BYTES);
	KUNIT_EXPECT_EQ(test, context->mode, 3U);
	KUNIT_EXPECT_MEMEQ(test, context->received, context->payload, PAYLOAD_BYTES);
}

static int write_in_thread(void *argument)
{
	struct input_context *worker = argument;

	allow_signal(SIGUSR1);
	worker->result = write_bytes(worker->user, PAYLOAD_BYTES);
	complete(&worker->done);
	return 0;
}

static void stop_input_worker(void *argument)
{
	struct input_context *worker = argument;

	enable_channel(0, 2);
	wake_up_interruptible(&worker->queues[0]);
	if (worker->task) {
		kthread_stop(worker->task);
		put_task_struct(worker->task);
	}
}

static void start_waiting_writer(struct kunit *test, unsigned int prefix)
{
	struct task_struct *task;

	context->file->f_flags &= ~O_NONBLOCK;
	context->skip_usercopy = true;
	if (prefix) {
		context->results[0] = prefix;
		context->scripted = 1;
		context->pause_after = prefix;
	} else {
		set_register(XPORT_CFG_ADDR0, 0);
	}
	task = kthread_create(write_in_thread, context, "cnc-input-writer");
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(task), "Cannot create input writer: %ld", PTR_ERR(task));
	context->task = task;
	get_task_struct(context->task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_input_worker, context), 0);
	wake_up_process(context->task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->waiting, HZ), 0UL);
	KUNIT_EXPECT_FALSE(test, completion_done(&context->done));
}

static void blocked_write_resumes_on_real_waitqueue_wakeup(struct kunit *test)
{
	start_waiting_writer(test, 0);
	enable_channel(0, 2);
	wake_up_interruptible(&context->queues[0]);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)PAYLOAD_BYTES);
	KUNIT_EXPECT_EQ(test, context->calls, 1U);
}

static void signal_before_transfer_returns_restartsys(struct kunit *test)
{
	start_waiting_writer(test, 0);
	KUNIT_ASSERT_EQ(test, send_sig(SIGUSR1, context->task, 1), 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)-ERESTARTSYS);
	KUNIT_EXPECT_EQ(test, context->calls, 0U);
}

static void input_mode_ioctl_validates_and_wakes_blocked_writer(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, context->file->f_op->unlocked_ioctl(context->file,
		XPORT_CHL_IOC_DMA_RESET, 1), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, context->file->f_op->unlocked_ioctl(context->file,
		XPORT_CHL_IOC_INPUT_MODE, 3), (long)-EINVAL);
	context->device.dev_minor = XPORT_MINOR;
	KUNIT_EXPECT_EQ(test, context->file->f_op->unlocked_ioctl(context->file,
		XPORT_CHL_IOC_INPUT_MODE, 1), (long)-EINVAL);
	context->device.dev_minor = XPORT_MINOR_CHL(0);
	start_waiting_writer(test, 0);
	KUNIT_ASSERT_EQ(test, context->file->f_op->unlocked_ioctl(context->file,
		XPORT_CHL_IOC_INPUT_MODE, 1), 0L);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)PAYLOAD_BYTES);
	KUNIT_EXPECT_EQ(test, context->calls, 1U);
}

static void signal_after_transfer_preserves_completed_bytes(struct kunit *test)
{
	start_waiting_writer(test, 188);
	KUNIT_ASSERT_EQ(test, send_sig(SIGUSR1, context->task, 1), 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)188);
	KUNIT_EXPECT_EQ(test, context->calls, 1U);
}

static void poll_uses_actual_capacity_for_both_channels_and_control(struct kunit *test)
{
	unsigned int channel;

	for (channel = 0; channel < 2; channel++) {
		struct poll_wqueues table;

		context->device.dev_minor = XPORT_MINOR_CHL(channel);
		context->device.irq_wait_queue_ptr = &context->queues[channel];
		enable_channel(channel, 2);
		poll_initwait(&table);
		KUNIT_EXPECT_EQ(test, context->file->f_op->poll(context->file, &table.pt), (__poll_t)(POLLOUT | POLLWRNORM));
		set_register(XPORT_CFG_ADDR0, 0);
		KUNIT_EXPECT_EQ(test, context->file->f_op->poll(context->file, &table.pt), (__poll_t)0);
		enable_channel(channel, 2);
		xport_dma[0].dma_list[0].next_index = DMA0_MAX_BLOCK_NUM;
		set_register(DMA_INPUT0_HEAD_ADDR, DMA0_LIST0_HEAD_ADDR | BIT(31));
		KUNIT_EXPECT_EQ(test, context->file->f_op->poll(context->file, &table.pt), (__poll_t)0);
		xport_dma[0].dma_list[0].next_index = 0;
		set_register(DMA_INPUT0_HEAD_ADDR, 0);
		set_register(IN_CHL_CFG_ADDR(channel), 2U << 29);
		KUNIT_EXPECT_EQ(test, context->file->f_op->poll(context->file, &table.pt), (__poll_t)POLLERR);
		poll_freewait(&table);
	}
	context->device.dev_minor = XPORT_MINOR;
	context->device.irq_wait_queue_ptr = NULL;
	{
		struct poll_wqueues table;

		poll_initwait(&table);
		KUNIT_EXPECT_EQ(test, context->file->f_op->poll(context->file, &table.pt), (__poll_t)0);
		poll_freewait(&table);
	}
	KUNIT_EXPECT_FALSE(test, context->bad_access);
}

static long input_ioctl(unsigned int command, unsigned long argument)
{
	return context->file->f_op->unlocked_ioctl(context->file, command, argument);
}

static void blocked_writer_reselects_direct_backend_after_mode_change(struct kunit *test)
{
	start_waiting_writer(test, 0);
	KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_MODE, 2), 0L);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)PAYLOAD_BYTES);
	KUNIT_EXPECT_EQ(test, context->mode, 3U);
	KUNIT_EXPECT_EQ(test, context->calls, 1U);
}

static void mode_change_after_progress_returns_only_the_completed_prefix(struct kunit *test)
{
	start_waiting_writer(test, 188);
	KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_MODE, 2), 0L);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)188);
	KUNIT_EXPECT_EQ(test, context->calls, 1U);
	KUNIT_EXPECT_EQ(test, context->mode, 2U);
}

static void format_change_wakes_waiter_and_revalidates_packet_alignment(struct kunit *test)
{
	u32 type = XPORT_INPUT_M2TS_TYPE;

	enable_channel(0, 3);
	KUNIT_ASSERT_EQ(test, copy_to_user(context->user, &type, sizeof(type)), 0UL);
	start_waiting_writer(test, 0);
	KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user), 0L);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)-EINVAL);
	KUNIT_EXPECT_EQ(test, context->calls, 0U);
	KUNIT_EXPECT_EQ(test, context->device.packet_size, 192U);
}

static void malformed_format_requests_preserve_live_state_and_send_nothing(struct kunit *test)
{
	u32 type = XPORT_INPUT_OTHER_TYPE;

	KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, 1), (long)-EFAULT);
	KUNIT_ASSERT_EQ(test, copy_to_user(context->user, &type, sizeof(type)), 0UL);
	KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user), (long)-EINVAL);
	context->device.dev_minor = XPORT_MINOR;
	KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, context->device.stream_type, (u32)XPORT_INPUT_TS_TYPE);
	KUNIT_EXPECT_EQ(test, context->device.packet_size, 188U);
	KUNIT_EXPECT_EQ(test, context->mips_sends, 0U);
	KUNIT_EXPECT_EQ(test, xport_input_generation[0], 0U);
}

static void format_publication_waits_for_ack_and_preserves_state_on_each_error(struct kunit *test)
{
	u32 type = XPORT_INPUT_TS204_TYPE;

	KUNIT_ASSERT_EQ(test, copy_to_user(context->user, &type, sizeof(type)), 0UL);
	for (unsigned int phase = 0; phase < 3; phase++) {
		context->mips_begin_error = phase == 0 ? -ERESTARTSYS : 0;
		context->mips_send_error = phase == 1 ? -ETIMEDOUT : 0;
		context->mips_ack_error = phase == 2 ? -ETIMEDOUT : 0;
		KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user),
			phase ? (long)-ETIMEDOUT : (long)-ERESTARTSYS);
		KUNIT_EXPECT_EQ(test, context->device.stream_type, (u32)XPORT_INPUT_TS_TYPE);
		KUNIT_EXPECT_EQ(test, context->device.packet_size, 188U);
		KUNIT_EXPECT_EQ(test, xport_input_generation[0], phase);
		KUNIT_EXPECT_EQ(test, xport_input_faulted[0], phase != 0);
		KUNIT_EXPECT_FALSE(test, context->mips_locked);
	}
	context->mips_begin_error = context->mips_send_error = context->mips_ack_error = 0;
	KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user), 0L);
	KUNIT_EXPECT_EQ(test, context->device.packet_size, 204U);
	KUNIT_EXPECT_EQ(test, context->device.stream_type, type);
	KUNIT_EXPECT_EQ(test, context->mips_command, (u32)MIPS_INCHL_TYPE);
	KUNIT_EXPECT_EQ(test, context->mips_value, type);
	KUNIT_EXPECT_EQ(test, context->mips_sends, 3U);
	KUNIT_EXPECT_EQ(test, context->mips_acks, 2U);
	KUNIT_EXPECT_EQ(test, context->mips_ends, 3U);
	KUNIT_EXPECT_EQ(test, xport_input_generation[0], 3U);
	KUNIT_EXPECT_FALSE(test, xport_input_faulted[0]);
	KUNIT_EXPECT_FALSE(test, context->mips_locked);
	KUNIT_EXPECT_FALSE(test, context->mips_bad);
}

static void tuner_mode_clears_dma_bits_and_preserves_the_other_input(struct kunit *test)
{
	for (unsigned int channel = 0; channel < 2; channel++) {
		u32 other = 0xa8123456;

		context->device.dev_minor = XPORT_MINOR_CHL(channel);
		context->device.irq_wait_queue_ptr = &context->queues[channel];
		enable_channel(channel, 3);
		set_register(IN_CHL_CFG_ADDR(1 - channel), other);
		set_register(XPORT_CFG_ADDR0, 0x55550101);
		KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_MODE, 0), 0L);
		KUNIT_EXPECT_EQ(test, (get_register(IN_CHL_CFG_ADDR(channel)) >> 29) & 3, 0U);
		KUNIT_EXPECT_EQ(test, get_register(IN_CHL_CFG_ADDR(1 - channel)), other);
		KUNIT_EXPECT_EQ(test, get_register(XPORT_CFG_ADDR0), 0x55550101U & ~BIT(channel * 8));
	}
}

static void uncertain_format_blocks_data_and_poll_until_acknowledged_retry(struct kunit *test)
{
	u32 type = XPORT_INPUT_M2TS_TYPE;
	struct poll_wqueues table;

	enable_channel(0, 3);
	context->mips_ack_error = -ETIMEDOUT;
	KUNIT_ASSERT_EQ(test, copy_to_user(context->user, &type, sizeof(type)), 0UL);
	KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user), (long)-ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, 188), (ssize_t)-EIO);
	KUNIT_EXPECT_EQ(test, context->calls, 0U);
	poll_initwait(&table);
	KUNIT_EXPECT_EQ(test, context->file->f_op->poll(context->file, &table.pt), (__poll_t)POLLERR);
	context->mips_ack_error = 0;
	KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user), 0L);
	KUNIT_EXPECT_EQ(test, context->file->f_op->poll(context->file, &table.pt), (__poll_t)(POLLOUT | POLLWRNORM));
	poll_freewait(&table);
	KUNIT_EXPECT_EQ(test, write_bytes(context->user, 192), (ssize_t)192);
	KUNIT_EXPECT_EQ(test, context->calls, 1U);
}

static void descriptor_flag_changes_only_its_channel_bit(struct kunit *test)
{
	for (unsigned int channel = 0; channel < 2; channel++) {
		u32 initial = 0x55555555, bit = BIT(1 + channel * 8);

		context->device.dev_minor = XPORT_MINOR_CHL(channel);
		enable_channel(channel, 2);
		set_register(XPORT_CFG_ADDR0, initial);
		KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_DES_MODE, 1), 0L);
		KUNIT_EXPECT_EQ(test, get_register(XPORT_CFG_ADDR0), initial | bit);
		KUNIT_ASSERT_EQ(test, input_ioctl(XPORT_CHL_IOC_DES_MODE, 0), 0L);
		KUNIT_EXPECT_EQ(test, get_register(XPORT_CFG_ADDR0), initial & ~bit);
		KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_DES_MODE, 2), (long)-EINVAL);
		KUNIT_EXPECT_EQ(test, get_register(XPORT_CFG_ADDR0), initial & ~bit);
	}
}

static void uncertain_format_wakes_blocked_writer_with_io_error(struct kunit *test)
{
	u32 type = XPORT_INPUT_TS_TYPE;

	enable_channel(0, 3);
	context->mips_ack_error = -ETIMEDOUT;
	KUNIT_ASSERT_EQ(test, copy_to_user(context->user, &type, sizeof(type)), 0UL);
	start_waiting_writer(test, 0);
	KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_INPUT_TYPE, (unsigned long)context->user), (long)-ETIMEDOUT);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, context->result, (ssize_t)-EIO);
	KUNIT_EXPECT_EQ(test, context->calls, 0U);
}

static void rejected_tuner_pinmux_preserves_registers_and_input_generation(struct kunit *test)
{
	u32 *before = kunit_kmalloc(test, sizeof(context->registers), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, before);
	for (unsigned int channel = 0; channel < 2; channel++) {
	 context->device.dev_minor = XPORT_MINOR_CHL(channel);
	 for (unsigned int mode = 0; mode < 2; mode++) {
		enable_channel(channel, 0);
		memcpy(before, context->registers, sizeof(context->registers));
		u32 generation = xport_input_generation[channel];
		context->pinmux_calls = 0; context->pinmux_error = -EIO;
		KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_TUNER_MODE, mode), (long)-EIO);
		KUNIT_EXPECT_EQ(test, context->pinmux_calls, 1U);
		KUNIT_EXPECT_MEMEQ(test, before, context->registers, sizeof(context->registers));
		KUNIT_EXPECT_EQ(test, xport_input_generation[channel], generation);
		context->pinmux_error = 0;
		KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_TUNER_MODE, mode), 0L);
	 }
	}
	context->pinmux_calls = 0;
	KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_TUNER_MODE, 2), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, input_ioctl(XPORT_CHL_IOC_TUNER_MODE, ULONG_MAX), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, context->pinmux_calls, 0U);
}

static struct kunit_case input_cases[] = {
	KUNIT_CASE(rejected_tuner_pinmux_preserves_registers_and_input_generation),
	KUNIT_CASE(sdk_ready_states_match_and_disabled_path_no_longer_leaks_lock),
	KUNIT_CASE(invalid_ring_state_and_uninitialized_engine_are_rejected),
	KUNIT_CASE(zero_and_invalid_requests_do_not_reach_dma),
	KUNIT_CASE(short_writes_accumulate_and_advance_actual_user_data),
	KUNIT_CASE(nonblocking_busy_returns_eagain_or_completed_prefix),
	KUNIT_CASE(backend_errors_preserve_completed_prefix_and_direct_mode),
	KUNIT_CASE(blocked_write_resumes_on_real_waitqueue_wakeup),
	KUNIT_CASE(signal_before_transfer_returns_restartsys),
	KUNIT_CASE(signal_after_transfer_preserves_completed_bytes),
	KUNIT_CASE(input_mode_ioctl_validates_and_wakes_blocked_writer),
	KUNIT_CASE(poll_uses_actual_capacity_for_both_channels_and_control),
	KUNIT_CASE(blocked_writer_reselects_direct_backend_after_mode_change),
	KUNIT_CASE(mode_change_after_progress_returns_only_the_completed_prefix),
	KUNIT_CASE(format_change_wakes_waiter_and_revalidates_packet_alignment),
	KUNIT_CASE(malformed_format_requests_preserve_live_state_and_send_nothing),
	KUNIT_CASE(format_publication_waits_for_ack_and_preserves_state_on_each_error),
	KUNIT_CASE(tuner_mode_clears_dma_bits_and_preserves_the_other_input),
	KUNIT_CASE(descriptor_flag_changes_only_its_channel_bit),
	KUNIT_CASE(uncertain_format_blocks_data_and_poll_until_acknowledged_retry),
	KUNIT_CASE(uncertain_format_wakes_blocked_writer_with_io_error),
	{}
};
static struct kunit_suite input_suite = {
	.name = "cnc1800l-media-xport-input",
	.suite_init = input_suite_init,
	.suite_exit = input_suite_exit,
	.init = input_init,
	.test_cases = input_cases,
};
kunit_test_suite(input_suite);
MODULE_LICENSE("GPL");
