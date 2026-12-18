// SPDX-License-Identifier: GPL-2.0-only
/* Actual security frontend/core, xport key ioctls and SDK key source.
 * Linux misc/VFS, usercopy, mutexes, krefs and worker scheduling are real.
 * Firmware/MMIO replies and IRQ-resource removal are explicit fixtures.
 */
#include <kunit/test.h>
#include <linux/cnc1800l-security.h>
#include <linux/completion.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kref.h>
#include <linux/kthread.h>
#include <linux/miscdevice.h>
#include <linux/mman.h>
#include <linux/mm.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include "cnc-audio-board-config.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "cnc-xport-header.h"
#include "../../drivers/celestial/security/cnc1800l-sec-core.h"

struct mailbox_event { u32 writing, offset, value; };
struct mailbox_fixture {
	u32 words[8];
	struct mailbox_event events[256];
	unsigned int count, commands, busy_reads, reply_reads, waits;
	u32 firmware_error;
	bool pending, stall_busy, stall_reply, collision, overflow;
};
struct key_worker {
	struct task_struct *task;
	struct completion entered, done;
	int operation, result;
};
struct key_context {
	struct sec_device *sec;
	struct platform_device *parent;
	struct file *control, *transport;
	struct miscdevice xport_misc;
	struct mm_struct *mm;
	void __user *user;
	void *crypto;
	unsigned int registered, freed, irq_frees;
	bool xport_registered, removed, hold_reply, late_access;
	struct mailbox_fixture port, sdk;
	struct completion held, release;
	struct key_worker workers[2];
};
static struct key_context *model;
static unsigned int node_sequence;

static void event(struct mailbox_fixture *mailbox, bool writing, u32 offset, u32 value)
{
	if (mailbox->count == ARRAY_SIZE(mailbox->events)) {
		mailbox->overflow = true;
		return;
	}
	mailbox->events[mailbox->count++] = (struct mailbox_event){ writing, offset, value };
}

static u32 mailbox_read(struct mailbox_fixture *mailbox, u32 offset)
{
	u32 value;

	if (mailbox->pending && !READ_ONCE(model->hold_reply) && !mailbox->stall_reply &&
	    (!mailbox->reply_reads || (offset == 28 && !--mailbox->reply_reads))) {
		mailbox->pending = false;
		mailbox->words[0] &= ~BIT(31);
		mailbox->words[7] = BIT(31) | mailbox->firmware_error;
		if (mailbox->words[0] == 0x12)
			mailbox->words[2] = 0x31415926;
	}
	value = mailbox->words[offset / 4];
	if (!offset && (mailbox->stall_busy || mailbox->busy_reads)) {
		value |= BIT(31);
		if (mailbox->busy_reads)
			mailbox->busy_reads--;
	}
	event(mailbox, false, offset, value);
	return value;
}

static void mailbox_write(struct mailbox_fixture *mailbox, u32 offset, u32 value)
{
	if (mailbox->pending)
		mailbox->collision = true;
	event(mailbox, true, offset, value);
	mailbox->words[offset / 4] = value;
	if (!offset && (value & BIT(31))) {
		mailbox->pending = true;
		mailbox->commands++;
	}
}

static u32 security_read(void *context, enum cnc_sec_region region, u32 offset)
{
	if (region != CNC_SEC_MAILBOX)
		return 0;
	if (READ_ONCE(model->removed))
		model->late_access = true;
	return mailbox_read(context, offset);
}

static void security_write(void *context, enum cnc_sec_region region, u32 offset, u32 value)
{
	if (region != CNC_SEC_MAILBOX)
		return;
	if (READ_ONCE(model->removed))
		model->late_access = true;
	mailbox_write(context, offset, value);
}

static int security_wait(void *context, unsigned int attempt)
{
	struct mailbox_fixture *mailbox = context;

	mailbox->waits++;
	if (READ_ONCE(model->hold_reply) && mailbox->pending) {
		complete(&model->held);
		wait_for_completion(&model->release);
	}
	return attempt >= 4 ? -ETIMEDOUT : 0;
}

static void tracked_kfree(const void *pointer)
{
	if (pointer == model->sec)
		model->freed++;
	kfree(pointer);
}
static int fixture_irq(struct platform_device *pdev, unsigned int index) { return 26; }
static void fixture_free_irq(struct device *device, unsigned int irq, void *data) { model->irq_frees++; }
#define kfree tracked_kfree
#define platform_get_irq fixture_irq
#define devm_free_irq fixture_free_irq
#include "cnc-security-frontend.h"
#undef devm_free_irq
#undef platform_get_irq
#undef kfree
#define sec_read core_sec_read
#define sec_write core_sec_write
#include "../../drivers/celestial/security/cnc1800l-sec-core.c"
#undef sec_read
#undef sec_write
#include "../../drivers/celestial/security/cnc1800l-sec-channel.c"
#include "cnc-xport-key.h"

#define __ioctl_params__ sdk_ioctl_params_tag
#define xport_ioctl_params sdk_xport_ioctl_params
#define desckey_write sdk_desckey_write
#define MAILBOX0 0
#define MAILBOX1 4
#define MAILBOX2 8
#define MAILBOX3 12
#define MAILBOX7 28
#define scread32(offset) mailbox_read(&model->sdk, offset)
#define scwrite32(offset, value) mailbox_write(&model->sdk, offset, value)
#include "cnc-xport-sdk-key.h"
#undef desckey_write
#undef xport_ioctl_params
#undef __ioctl_params__

static const struct file_operations key_fops = { .owner = THIS_MODULE, .unlocked_ioctl = xport_key_ioctl };

static int make_node(const char *name, dev_t number)
{
	struct path parent;
	struct dentry *child;
	int ret;

	child = start_creating_path(AT_FDCWD, name, &parent, 0);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
		S_IFCHR | 0600, number, NULL);
	end_creating_path(&parent, child);
	return ret;
}

static void close_control(void)
{
	if (!IS_ERR_OR_NULL(model->control)) {
		filp_close(model->control, NULL);
		flush_delayed_fput();
		model->control = NULL;
	}
}

static void remove_provider(void)
{
	sec_remove(model->parent);
	model->registered = 0;
	WRITE_ONCE(model->removed, true);
}

static void cleanup_key_context(void *argument)
{
	struct key_context *context = argument;

	if (!context->removed && context->registered == 4)
		remove_provider();
	else if (!context->removed && context->sec) {
		sec_provider_unpublish(context->sec);
		while (context->registered)
			misc_deregister(&context->sec->endpoint[--context->registered].misc);
		kref_put(&context->sec->ref, sec_free);
	}
	close_control();
	if (context->xport_registered)
		misc_deregister(&context->xport_misc);
	if (!IS_ERR_OR_NULL(context->transport)) {
		filp_close(context->transport, NULL);
		flush_delayed_fput();
	}
	if (!IS_ERR_OR_NULL(context->parent))
		platform_device_unregister(context->parent);
	if (context->mm)
		mmput(context->mm);
}

static int key_case_init(struct kunit *test)
{
	static const char *const names[] = { "cnc_sec_io_kunit", "cnc_crypto0_kunit", "cnc_crypto1_kunit", "cnc_crypto2_kunit" };
	char path[80];
	unsigned long address;
	unsigned int id, sequence = node_sequence++;
	int ret;

	wait_for_initramfs();
	model = kunit_kzalloc(test, sizeof(*model), GFP_KERNEL);
	if (!model)
		return -ENOMEM;
	test->priv = model;
	model->crypto = kunit_kzalloc(test, 0x1000, GFP_KERNEL);
	if (!model->crypto)
		return -ENOMEM;
	model->sec = kzalloc(sizeof(*model->sec), GFP_KERNEL);
	if (!model->sec)
		return -ENOMEM;
	kref_init(&model->sec->ref);
	mutex_init(&model->sec->lock);
	spin_lock_init(&model->sec->irq_lock);
	model->sec->alive = true;
	model->sec->crypto = (void __iomem *)model->crypto;
	model->sec->io = (struct cnc_sec_io){ security_read, security_write, security_wait, &model->port };
	init_completion(&model->held);
	init_completion(&model->release);
	for (id = 0; id < CNC_SEC_CHANNELS; id++)
		init_waitqueue_head(&model->sec->channel[id].wait);
	model->parent = platform_device_register_simple("cnc-security-kunit", PLATFORM_DEVID_AUTO, NULL, 0);
	if (IS_ERR(model->parent)) {
		ret = PTR_ERR(model->parent);
		goto fail;
	}
	platform_set_drvdata(model->parent, model->sec);
	for (id = 0; id < 4; id++) {
		struct sec_endpoint *endpoint = &model->sec->endpoint[id];

		endpoint->sec = model->sec;
		endpoint->minor = id;
		endpoint->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = names[id],
			.fops = &sec_fops, .parent = &model->parent->dev };
		ret = misc_register(&endpoint->misc);
		if (ret)
			goto fail;
		model->registered++;
	}
	ret = sec_provider_publish(model->sec);
	if (ret)
		goto fail;
	model->xport_misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR,
		.name = "cnc_xport_key_kunit", .fops = &key_fops };
	ret = misc_register(&model->xport_misc);
	if (ret)
		goto fail;
	model->xport_registered = true;
	snprintf(path, sizeof(path), "/dev/cnc_sec_io_kunit_%u", sequence);
	scoped_with_init_fs() {
		ret = make_node(path, MKDEV(MISC_MAJOR, model->sec->endpoint[0].misc.minor));
		if (!ret)
			model->control = filp_open(path, O_RDWR, 0);
	}
	if (ret || IS_ERR(model->control)) {
		ret = ret ?: PTR_ERR(model->control);
		goto fail;
	}
	snprintf(path, sizeof(path), "/dev/cnc_xport_key_kunit_%u", sequence);
	scoped_with_init_fs() {
		ret = make_node(path, MKDEV(MISC_MAJOR, model->xport_misc.minor));
		if (!ret)
			model->transport = filp_open(path, O_RDWR, 0);
	}
	if (ret || IS_ERR(model->transport)) {
		ret = ret ?: PTR_ERR(model->transport);
		goto fail;
	}
	address = kunit_vm_mmap(test, NULL, 0, PAGE_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!address || IS_ERR_VALUE(address)) {
		ret = -ENOMEM;
		goto fail;
	}
	model->user = (void __user *)address;
	model->mm = current->mm;
	mmget(model->mm);
	(void)sec_driver; /* The real probe is compile evidence, not a fixture probe. */
	return kunit_add_action_or_reset(test, cleanup_key_context, model);
fail:
	cleanup_key_context(model);
	return ret;
}

static long key_ioctl(unsigned int command, const void __user *argument)
{
	return model->transport->f_op->unlocked_ioctl(model->transport, command, (unsigned long)argument);
}

static void valid_key_protocol_matches_actual_sdk_odd_even_handlers(struct kunit *test)
{
	unsigned int index, parity, pattern;

	for (index = 0; index < 8; index++) {
		for (parity = 0; parity < 2; parity++) {
			for (pattern = 0; pattern < 4; pattern++) {
				xport_ioctl_params parameters = { .des_idx = index, .des_len = 2,
					.des_key = { 0x12345678 ^ (pattern * 0x35a713f1), 0xfedcba98 ^ (index * 0x315af39) } };
				unsigned int command = parity ? XPORT_PIDFT_IOC_DESC_EVENKEY : XPORT_PIDFT_IOC_DESC_ODDKEY;

				memset(&model->port, 0, sizeof(model->port));
				memset(&model->sdk, 0, sizeof(model->sdk));
				model->port.busy_reads = model->sdk.busy_reads = pattern;
				model->port.reply_reads = model->sdk.reply_reads = 3 - pattern;
				KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
				KUNIT_ASSERT_EQ(test, key_ioctl(command, model->user), 0L);
				KUNIT_ASSERT_EQ(test, sdk_xport_key_ioctl(command, (unsigned long)model->user), 0L);
				KUNIT_ASSERT_EQ(test, model->port.count, model->sdk.count);
				KUNIT_EXPECT_MEMEQ(test, model->port.events, model->sdk.events,
					model->port.count * sizeof(*model->port.events));
				KUNIT_EXPECT_MEMEQ(test, model->port.words, model->sdk.words, sizeof(model->port.words));
				KUNIT_EXPECT_FALSE(test, model->port.collision || model->port.overflow || model->sdk.overflow);
			}
		}
	}
}

static void malformed_user_arguments_and_slots_never_touch_mailbox(struct kunit *test)
{
	xport_ioctl_params parameters = { .des_idx = 0, .des_len = 2 };
	u8 key[8] = {};

	KUNIT_EXPECT_EQ(test, key_ioctl(XPORT_PIDFT_IOC_DESC_ODDKEY, NULL), (long)-EFAULT);
	parameters.des_idx = 8;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
	KUNIT_EXPECT_EQ(test, key_ioctl(XPORT_PIDFT_IOC_DESC_EVENKEY, model->user), (long)-EINVAL);
	parameters.des_idx = 0;
	parameters.des_len = 1;
	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
	KUNIT_EXPECT_EQ(test, key_ioctl(XPORT_PIDFT_IOC_DESC_ODDKEY, model->user), (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, cnc1800l_sec_set_descrambler_key(16, key), -EINVAL);
	KUNIT_EXPECT_EQ(test, cnc1800l_sec_set_descrambler_key(0, NULL), -EINVAL);
	KUNIT_EXPECT_EQ(test, model->port.count, 0U);
}

static void firmware_errors_timeouts_and_absent_provider_return_errors(struct kunit *test)
{
	xport_ioctl_params parameters = { .des_idx = 0, .des_len = 2 };
	u8 key[8] = {};
	unsigned int failure;

	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
	for (failure = 0; failure < 3; failure++) {
		memset(&model->port, 0, sizeof(model->port));
		model->port.firmware_error = failure ? 0 : 1;
		model->port.stall_busy = failure == 1;
		model->port.stall_reply = failure == 2;
		KUNIT_EXPECT_EQ(test, key_ioctl(XPORT_PIDFT_IOC_DESC_ODDKEY, model->user), (long)-EIO);
		KUNIT_EXPECT_FALSE(test, model->port.overflow);
	}
	memset(&model->port, 0, sizeof(model->port));
	KUNIT_EXPECT_EQ(test, cnc1800l_sec_set_descrambler_key(0, key), 0);
	sec_provider_unpublish(model->sec);
	KUNIT_EXPECT_EQ(test, cnc1800l_sec_set_descrambler_key(0, key), -ENODEV);
	KUNIT_EXPECT_EQ(test, sec_provider_publish(model->sec), 0);
	KUNIT_EXPECT_EQ(test, sec_provider_publish(model->sec), -EBUSY);
}

enum { KEY_REQUEST, CONTROL_REQUEST, REMOVE_PROVIDER };
static int run_key_worker(void *argument)
{
	struct key_worker *worker = argument;
	u8 key[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

	allow_signal(SIGUSR1);
	kthread_use_mm(model->mm);
	complete(&worker->entered);
	if (worker->operation == KEY_REQUEST)
		worker->result = cnc1800l_sec_set_descrambler_key(3, key);
	else if (worker->operation == CONTROL_REQUEST)
		worker->result = model->control->f_op->unlocked_ioctl(model->control, SEC_SET(0), (unsigned long)model->user);
	else {
		remove_provider();
		worker->result = 0;
	}
	kthread_unuse_mm(model->mm);
	complete(&worker->done);
	return 0;
}

static void stop_key_worker(void *argument)
{
	struct key_worker *worker = argument;

	WRITE_ONCE(model->hold_reply, false);
	complete_all(&model->release);
	kthread_stop(worker->task);
	put_task_struct(worker->task);
}

static void start_key_worker(struct kunit *test, unsigned int index, int operation)
{
	struct key_worker *worker = &model->workers[index];
	struct task_struct *task;

	worker->operation = operation;
	init_completion(&worker->entered);
	init_completion(&worker->done);
	task = kthread_create(run_key_worker, worker, "cnc-key-%u", index);
	KUNIT_ASSERT_FALSE(test, IS_ERR(task));
	worker->task = task;
	get_task_struct(task);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_key_worker, worker), 0);
	wake_up_process(task);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&worker->entered, HZ), 0UL);
}

static void key_and_sec_io_transactions_share_one_real_mutex(struct kunit *test)
{
	u32 parameters[2] = { 9, 0 };
	unsigned int count;

	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, parameters, sizeof(parameters)), 0UL);
	WRITE_ONCE(model->hold_reply, true);
	start_key_worker(test, 0, KEY_REQUEST);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->held, HZ), 0UL);
	count = model->port.count;
	start_key_worker(test, 1, CONTROL_REQUEST);
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&model->workers[1].done, msecs_to_jiffies(20)), 0UL);
	KUNIT_EXPECT_EQ(test, model->port.count, count);
	WRITE_ONCE(model->hold_reply, false);
	complete_all(&model->release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->workers[0].done, HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, model->workers[0].result, 0);
	KUNIT_EXPECT_EQ(test, model->workers[1].result, 0);
	KUNIT_EXPECT_EQ(test, model->port.commands, 2U);
	KUNIT_EXPECT_FALSE(test, model->port.collision || model->port.overflow);
	KUNIT_ASSERT_EQ(test, copy_from_user(parameters, model->user, sizeof(parameters)), 0UL);
	KUNIT_EXPECT_EQ(test, parameters[1], 0x31415926U);
}

static void interrupted_lock_wait_releases_its_provider_reference(struct kunit *test)
{
	unsigned int before, references;

	WRITE_ONCE(model->hold_reply, true);
	start_key_worker(test, 0, KEY_REQUEST);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->held, HZ), 0UL);
	before = refcount_read(&model->sec->ref.refcount);
	start_key_worker(test, 1, KEY_REQUEST);
	KUNIT_ASSERT_EQ(test, read_poll_timeout(refcount_read, references, references == before + 1,
		1000, 1000000, false, &model->sec->ref.refcount), 0);
	KUNIT_ASSERT_EQ(test, send_sig(SIGUSR1, model->workers[1].task, 1), 0);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, model->workers[1].result, -ERESTARTSYS);
	KUNIT_EXPECT_EQ(test, refcount_read(&model->sec->ref.refcount), before);
	KUNIT_EXPECT_EQ(test, model->port.commands, 1U);
	WRITE_ONCE(model->hold_reply, false);
	complete_all(&model->release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->workers[0].done, HZ), 0UL);
}

static struct sec_device *current_provider(void) { return READ_ONCE(sec_provider); }

static void removal_drains_inflight_key_and_keeps_open_file_state_alive(struct kunit *test)
{
	struct sec_device *provider;
	xport_ioctl_params parameters = { .des_idx = 0, .des_len = 2 };
	u8 key[8] = {};

	KUNIT_ASSERT_EQ(test, copy_to_user(model->user, &parameters, sizeof(parameters)), 0UL);
	WRITE_ONCE(model->hold_reply, true);
	start_key_worker(test, 0, KEY_REQUEST);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->held, HZ), 0UL);
	start_key_worker(test, 1, REMOVE_PROVIDER);
	KUNIT_ASSERT_EQ(test, read_poll_timeout(current_provider, provider, !provider, 1000, 1000000, false), 0);
	KUNIT_EXPECT_FALSE(test, completion_done(&model->workers[1].done));
	KUNIT_EXPECT_EQ(test, cnc1800l_sec_set_descrambler_key(0, key), -ENODEV);
	WRITE_ONCE(model->hold_reply, false);
	complete_all(&model->release);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->workers[0].done, HZ), 0UL);
	KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&model->workers[1].done, HZ), 0UL);
	KUNIT_EXPECT_EQ(test, model->workers[0].result, 0);
	KUNIT_EXPECT_EQ(test, model->freed, 0U);
	KUNIT_EXPECT_EQ(test, model->irq_frees, 1U);
	KUNIT_EXPECT_EQ(test, model->control->f_op->unlocked_ioctl(model->control,
		SEC_SET(0), (unsigned long)model->user), (long)-ENODEV);
	KUNIT_EXPECT_EQ(test, key_ioctl(XPORT_PIDFT_IOC_DESC_EVENKEY, model->user), (long)-ENODEV);
	KUNIT_EXPECT_FALSE(test, model->late_access);
	close_control();
	KUNIT_EXPECT_EQ(test, model->freed, 1U);
}

static void dead_provider_is_rejected_without_mmio(struct kunit *test)
{
	u8 key[8] = {};
	unsigned int before = refcount_read(&model->sec->ref.refcount);

	mutex_lock(&model->sec->lock);
	model->sec->alive = false;
	mutex_unlock(&model->sec->lock);
	KUNIT_EXPECT_EQ(test, cnc1800l_sec_set_descrambler_key(0, key), -ENODEV);
	KUNIT_EXPECT_EQ(test, model->port.count, 0U);
	KUNIT_EXPECT_EQ(test, refcount_read(&model->sec->ref.refcount), before);
}

static struct kunit_case key_cases[] = {
	KUNIT_CASE(valid_key_protocol_matches_actual_sdk_odd_even_handlers),
	KUNIT_CASE(malformed_user_arguments_and_slots_never_touch_mailbox),
	KUNIT_CASE(firmware_errors_timeouts_and_absent_provider_return_errors),
	KUNIT_CASE(key_and_sec_io_transactions_share_one_real_mutex),
	KUNIT_CASE(interrupted_lock_wait_releases_its_provider_reference),
	KUNIT_CASE(removal_drains_inflight_key_and_keeps_open_file_state_alive),
	KUNIT_CASE(dead_provider_is_rejected_without_mmio),
	{}
};
static struct kunit_suite key_suite = {
	.name = "cnc1800l-media-xport-security",
	.init = key_case_init,
	.test_cases = key_cases,
};
kunit_test_suite(key_suite);
MODULE_LICENSE("GPL");
