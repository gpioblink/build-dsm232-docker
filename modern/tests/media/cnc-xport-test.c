// SPDX-License-Identifier: GPL-2.0-only
/* Actual transport firmware/mailbox code with real Linux locks and firmware
 * loading. Register storage and MCU acknowledgements are synthetic. No
 * transport firmware, input DMA, descrambler or playback is executed here.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/iopoll.h>
#include <linux/kthread.h>
#include <linux/lockdep.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>

#include "cnc-audio-board-config.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "cnc-xport-header.h"
#include "../../drivers/celestial/xport/xport_mips1800.h"

#define TEST_REGISTER_BYTES 0x20000
#define TEST_TRACE_MAX 8192
struct register_event { u32 writing, address, value; };
struct xport_registers {
	u32 values[TEST_REGISTER_BYTES / sizeof(u32)];
	struct register_event trace[TEST_TRACE_MAX];
	unsigned int trace_count, posted, stalled_command;
	u32 reply[2];
	bool pending, bad_access;
};
static struct xport_registers *active, *ported, *sdk;
static struct platform_device *xport_pdev;
static const char *failed_name, *resized_name;
static size_t resized_bytes;
static unsigned int requests, releases;
static bool hold_request;
static DECLARE_COMPLETION(request_entered);
static DECLARE_COMPLETION(request_allowed);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma0_wait_queue);
static DECLARE_WAIT_QUEUE_HEAD(irq0_dma1_wait_queue);
#include "cnc-xport-input-state.h"
static int test_quiesce_begin(void) { return 0; }
static int test_quiesce_reset(void) { return 0; }
static void test_quiesce_end(void) {}
#define xport_dma_quiesce_begin test_quiesce_begin
#define xport_dma_quiesce_reset test_quiesce_reset
#define xport_dma_quiesce_end test_quiesce_end
static void test_filter_firmware_reset(void) {}
#define xport_filter_firmware_reset test_filter_firmware_reset

static void event(bool writing, u32 address, u32 value)
{
	if (active->trace_count >= TEST_TRACE_MAX) {
		active->bad_access = true;
		return;
	}
	active->trace[active->trace_count++] = (struct register_event){ writing, address, value };
}

static u32 test_readl(int address)
{
	u32 offset = (u32)address & 0xfffff;
	u32 value;

	if (offset >= TEST_REGISTER_BYTES || offset % sizeof(u32)) {
		active->bad_access = true;
		return 0;
	}
	if ((u32)address == MIPS_CMD_REQ && active->pending &&
	    active->posted != active->stalled_command) {
		active->values[offset / sizeof(u32)] &= ~BIT(31);
		if (!(active->values[offset / sizeof(u32)] & BIT(30))) {
			active->values[(MIPS_CMD_DATA & 0xfffff) / sizeof(u32)] = active->reply[0];
			active->values[(MIPS_CMD_DATA2 & 0xfffff) / sizeof(u32)] = active->reply[1];
		}
		active->pending = false;
	}
	value = active->values[offset / sizeof(u32)];
	event(false, address, value);
	return value;
}

static void test_writel(int address, int value)
{
	u32 offset = (u32)address & 0xfffff;

	if (offset >= TEST_REGISTER_BYTES || offset % sizeof(u32)) {
		active->bad_access = true;
		return;
	}
	event(true, address, value);
	active->values[offset / sizeof(u32)] = value;
	if ((u32)address == MIPS_CMD_REQ) {
		active->posted++;
		active->pending = true;
	}
}

static int test_request_firmware(const struct firmware **firmware,
				const char *name, struct device *device)
{
	int ret;

	requests++;
	if (failed_name && !strcmp(failed_name, name))
		return -ENOENT;
	ret = request_firmware(firmware, name, device);
	if (!ret && resized_name && !strcmp(resized_name, name))
		((struct firmware *)*firmware)->size = resized_bytes;
	if (!ret && READ_ONCE(hold_request) && !strcmp(name, "xport_fw_data.bin")) {
		complete(&request_entered);
		wait_for_completion(&request_allowed);
	}
	return ret;
}

static void test_release_firmware(const struct firmware *firmware)
{
	if (firmware)
		releases++;
	release_firmware(firmware);
}

#define xport_readl test_readl
#define xport_writel test_writel
#define request_firmware test_request_firmware
#define release_firmware test_release_firmware
#include "cnc-xport-slice.h"

#define xport_mips_write sdk_mips_write
#define xport_mips_read sdk_mips_read
#define xport_mips_read_ex sdk_mips_read_ex
#define xport_pull_mips sdk_pull_mips
#define mips_cmd_sem sdk_mips_cmd_sem
#define xport_load_firmware sdk_load_firmware
#define xport_config_buf sdk_config_buf
#include "cnc-xport-sdk.h"
#undef xport_mips_write
#undef xport_mips_read
#undef xport_mips_read_ex
#undef xport_pull_mips
#undef mips_cmd_sem
#undef xport_load_firmware
#undef xport_config_buf
#undef request_firmware
#undef release_firmware

static const struct file_operations test_xport_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = xport_test_ioctl,
};

static int create_xport_node(void)
{
	struct path parent;
	struct dentry *child;
	int ret;

	child = start_creating_path(AT_FDCWD, "/dev/cnc_xport_kunit", &parent, 0);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
		S_IFCHR | 0600, MKDEV(XPORT_MAJOR, XPORT_MINOR), NULL);
	end_creating_path(&parent, child);
	return ret;
}

static int xport_suite_init(struct kunit_suite *suite)
{
	int ret;

	wait_for_initramfs();
	ported = vzalloc(sizeof(*ported));
	sdk = vzalloc(sizeof(*sdk));
	if (!ported || !sdk) {
		ret = -ENOMEM;
		goto free_memory;
	}
	xport_pdev = platform_device_register_simple("cnc-xport-kunit", 0, NULL, 0);
	if (IS_ERR(xport_pdev)) {
		ret = PTR_ERR(xport_pdev);
		goto free_memory;
	}
	ret = register_chrdev(XPORT_MAJOR, "cnc_xport_kunit", &test_xport_fops);
	if (ret < 0)
		goto unregister_platform;
	scoped_with_init_fs()
		ret = create_xport_node();
	if (!ret)
		return 0;
	unregister_chrdev(XPORT_MAJOR, "cnc_xport_kunit");
unregister_platform:
	platform_device_unregister(xport_pdev);
free_memory:
	vfree(ported);
	vfree(sdk);
	return ret;
}

static void xport_suite_exit(struct kunit_suite *suite)
{
	unregister_chrdev(XPORT_MAJOR, "cnc_xport_kunit");
	platform_device_unregister(xport_pdev);
	vfree(ported);
	vfree(sdk);
}

static void clear_registers(struct xport_registers *registers)
{
	memset(registers, 0, sizeof(*registers));
	/* Deliberately retain a canary after the shorter text image. */
	memset((u8 *)registers->values + (MIPS_FW_WRITE_INST & 0xfffff), 0xa5, MAX_FW_TEXT_SIZE);
	registers->reply[0] = 0x12345678;
	registers->reply[1] = 0x89abcdef;
}

static int xport_test_init(struct kunit *test)
{
	clear_registers(ported);
	clear_registers(sdk);
	active = ported;
	xport_fw_loaded = xport_fw_ready = false;
	memset(xport_input_type, 0, sizeof(xport_input_type));
	memset(xport_input_faulted, 0, sizeof(xport_input_faulted));
	memset(xport_input_generation, 0, sizeof(xport_input_generation));
	requests = releases = 0;
	failed_name = resized_name = NULL;
	hold_request = false;
	reinit_completion(&request_entered);
	reinit_completion(&request_allowed);
	return 0;
}

static void close_control(void *file)
{
	filp_close(file, NULL);
	flush_delayed_fput();
}

static struct file *open_control(struct kunit *test)
{
	struct file *file;

	scoped_with_init_fs()
		file = filp_open("/dev/cnc_xport_kunit", O_RDWR, 0);
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(file), "xport open: %ld", PTR_ERR(file));
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_control, file), 0);
	return file;
}

static void xport_upload_matches_actual_sdk_loader(struct kunit *test)
{
	bool changed = false;
	int ret = xport_mips_transaction_begin();

	KUNIT_ASSERT_EQ(test, ret, 0);
	ret = __xport_load_firmware(&changed);
	xport_mips_transaction_end();
	KUNIT_ASSERT_EQ(test, ret, 0);
	KUNIT_EXPECT_TRUE(test, changed);
	KUNIT_EXPECT_EQ(test, requests, 2U);
	KUNIT_EXPECT_EQ(test, releases, 2U);
	active = sdk;
	KUNIT_ASSERT_EQ(test, sdk_load_firmware(), 0);
	KUNIT_ASSERT_EQ(test, ported->trace_count, sdk->trace_count);
	KUNIT_EXPECT_MEMEQ(test, ported->trace, sdk->trace, sdk->trace_count * sizeof(*sdk->trace));
	KUNIT_EXPECT_MEMEQ(test, ported->values, sdk->values, sizeof(sdk->values));
	KUNIT_EXPECT_FALSE(test, ported->bad_access || sdk->bad_access);
}

static void xport_mailbox_protocol_matches_actual_sdk(struct kunit *test)
{
	unsigned int i, operation;

	for (i = 0; i < 16; i++) {
		for (operation = 0; operation < 3; operation++) {
			u32 a = 0, b = 0, c = 0, d = 0, command = (i << 8) | 0x12;

			clear_registers(ported);
			clear_registers(sdk);
			active = ported;
			if (!operation)
				KUNIT_ASSERT_EQ(test, xport_mips_write(command, 0x9abcdef0), 0);
			else if (operation == 1)
				KUNIT_ASSERT_EQ(test, xport_mips_read(command, &a), 0);
			else
				KUNIT_ASSERT_EQ(test, xport_mips_read_ex(command, &a, &b), 0);
			active = sdk;
			if (!operation)
				KUNIT_ASSERT_EQ(test, sdk_mips_write(command, 0x9abcdef0), 0);
			else if (operation == 1)
				KUNIT_ASSERT_EQ(test, sdk_mips_read(command, &c), 0);
			else
				KUNIT_ASSERT_EQ(test, sdk_mips_read_ex(command, &c, &d), 0);
			KUNIT_ASSERT_EQ(test, ported->trace_count, sdk->trace_count);
			KUNIT_EXPECT_MEMEQ(test, ported->trace, sdk->trace, sdk->trace_count * sizeof(*sdk->trace));
			KUNIT_EXPECT_EQ(test, a, c);
			KUNIT_EXPECT_EQ(test, b, d);
		}
	}
}

static void xport_init_retains_sdk_setup_and_waits_for_final_ack(struct kunit *test)
{
	struct file *file = open_control(test);

	KUNIT_ASSERT_EQ(test, file->f_op->unlocked_ioctl(file, XPORT_FW_INIT, 0), 0L);
	KUNIT_EXPECT_EQ(test, ported->posted, 15U);
	active = sdk;
	KUNIT_ASSERT_EQ(test, sdk_load_firmware(), 0);
	KUNIT_ASSERT_EQ(test, sdk_config_buf(), 0);
	/* Four input-idle preflight reads precede the exact SDK upload/setup.
	 * Two acknowledged input-format commands then restore the cached types.
	 */
	KUNIT_ASSERT_GE(test, ported->trace_count, sdk->trace_count + 4U);
	KUNIT_EXPECT_MEMEQ(test, ported->trace + 4, sdk->trace, sdk->trace_count * sizeof(*sdk->trace));
	KUNIT_EXPECT_EQ(test, ported->trace[ported->trace_count - 1].writing, 0U);
	KUNIT_EXPECT_EQ(test, ported->trace[ported->trace_count - 1].address, (u32)MIPS_CMD_REQ);
	KUNIT_EXPECT_FALSE(test, ported->pending);
}

static void xport_missing_images_do_not_start_or_configure(struct kunit *test)
{
	static const char * const names[] = { "xport_fw_data.bin", "xport_fw_text.bin" };
	struct file *file = open_control(test);
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		failed_name = names[i];
		requests = releases = 0;
		KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, XPORT_FW_INIT, 0), (long)-ENOENT);
		KUNIT_EXPECT_EQ(test, releases, i);
		KUNIT_EXPECT_EQ(test, ported->trace_count, 4U);
		KUNIT_EXPECT_EQ(test, ported->posted, 0U);
		failed_name = NULL;
		KUNIT_ASSERT_EQ(test, xport_mips_write(0x12, 1), 0);
		clear_registers(ported);
	}
}

static void xport_invalid_sizes_release_every_loaded_image(struct kunit *test)
{
	static const struct { const char *name; size_t bytes; unsigned int loaded; } invalid[] = {
		{ "xport_fw_data.bin", 0, 1 }, { "xport_fw_data.bin", MAX_FW_DATA_SIZE + 4, 1 },
		{ "xport_fw_data.bin", 3, 1 }, { "xport_fw_text.bin", 0, 2 },
		{ "xport_fw_text.bin", MAX_FW_TEXT_SIZE + 4, 2 }, { "xport_fw_text.bin", 3, 2 },
	};
	struct file *file = open_control(test);
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(invalid); i++) {
		resized_name = invalid[i].name;
		resized_bytes = invalid[i].bytes;
		requests = releases = 0;
		KUNIT_EXPECT_EQ(test, file->f_op->unlocked_ioctl(file, XPORT_FW_INIT, 0), (long)-EINVAL);
		KUNIT_EXPECT_EQ(test, releases, invalid[i].loaded);
		KUNIT_EXPECT_EQ(test, ported->trace_count, 4U * (i + 1));
	}
}

static void xport_each_config_timeout_stops_and_unlocks(struct kunit *test)
{
	unsigned int command;

	for (command = 1; command <= 13; command++) {
		clear_registers(ported);
		xport_fw_loaded = true;
		xport_fw_ready = false;
		ported->stalled_command = command;
		KUNIT_EXPECT_EQ(test, xport_config_buf(), -ETIMEDOUT);
		KUNIT_EXPECT_EQ(test, ported->posted, command);
		KUNIT_EXPECT_FALSE(test, ported->bad_access);
		clear_registers(ported);
		KUNIT_ASSERT_EQ(test, xport_mips_write(0x12, 1), 0);
	}
}

static void xport_read_timeout_preserves_outputs_and_lock(struct kunit *test)
{
	u32 first = 0x13579bdf, second = 0x2468ace0;

	ported->stalled_command = 1;
	KUNIT_EXPECT_EQ(test, xport_mips_read_ex(0x13, &first, &second), -ETIMEDOUT);
	KUNIT_EXPECT_EQ(test, first, 0x13579bdfU);
	KUNIT_EXPECT_EQ(test, second, 0x2468ace0U);
	clear_registers(ported);
	KUNIT_EXPECT_EQ(test, xport_mips_read_ex(0x13, &first, &second), 0);
	KUNIT_EXPECT_EQ(test, first, ported->reply[0]);
	KUNIT_EXPECT_EQ(test, second, ported->reply[1]);
	KUNIT_EXPECT_EQ(test, xport_mips_read(0x13, NULL), -EINVAL);
	KUNIT_EXPECT_EQ(test, xport_mips_read_ex(0x13, NULL, &second), -EINVAL);
}

struct xport_worker {
	struct task_struct *task;
	struct completion entered, done;
	bool firmware;
	int result;
};
struct concurrent_xport { struct xport_worker workers[2]; };

static int issue_in_thread(void *argument)
{
	struct xport_worker *worker = argument;

	complete(&worker->entered);
	worker->result = worker->firmware ? xport_firmware_initialize() : xport_mips_write(0x5abc, 0x11223344);
	complete(&worker->done);
	return 0;
}

static void stop_xport_workers(void *argument)
{
	struct concurrent_xport *context = argument;
	unsigned int i;

	WRITE_ONCE(hold_request, false);
	complete_all(&request_allowed);
	for (i = 0; i < ARRAY_SIZE(context->workers); i++) {
		struct task_struct *task = context->workers[i].task;

		if (task) {
			kthread_stop(task);
			put_task_struct(task);
		}
	}
}

static void xport_commands_cannot_interleave_firmware_setup(struct kunit *test)
{
	struct concurrent_xport *context = kunit_kzalloc(test, sizeof(*context), GFP_KERNEL);
	unsigned int i;

	KUNIT_ASSERT_NOT_NULL(test, context);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_xport_workers, context), 0);
	WRITE_ONCE(hold_request, true);
	for (i = 0; i < ARRAY_SIZE(context->workers); i++) {
		struct xport_worker *worker = &context->workers[i];

		worker->firmware = !i;
		init_completion(&worker->entered);
		init_completion(&worker->done);
		worker->task = kthread_create(issue_in_thread, worker, "cnc-xport-%u", i);
		if (IS_ERR(worker->task)) {
			worker->task = NULL;
			KUNIT_FAIL(test, "Cannot create command worker");
			return;
		}
		get_task_struct(worker->task);
		wake_up_process(worker->task);
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&worker->entered, HZ), 0UL);
		if (!i)
			KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&request_entered, HZ), 0UL);
	}
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&context->workers[1].done, msecs_to_jiffies(20)), 0UL);
	KUNIT_EXPECT_EQ(test, READ_ONCE(ported->trace_count), 4U);
	WRITE_ONCE(hold_request, false);
	complete_all(&request_allowed);
	for (i = 0; i < ARRAY_SIZE(context->workers); i++) {
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->workers[i].done, HZ), 0UL);
		KUNIT_EXPECT_EQ(test, context->workers[i].result, 0);
	}
	KUNIT_EXPECT_EQ(test, ported->posted, 16U);
	KUNIT_EXPECT_EQ(test, ported->trace[ported->trace_count - 1].value, (u32)(0x5abc | BIT(31) | BIT(30)));
	KUNIT_EXPECT_FALSE(test, ported->bad_access);
}

static struct kunit_case xport_cases[] = {
	KUNIT_CASE(xport_upload_matches_actual_sdk_loader),
	KUNIT_CASE(xport_mailbox_protocol_matches_actual_sdk),
	KUNIT_CASE(xport_init_retains_sdk_setup_and_waits_for_final_ack),
	KUNIT_CASE(xport_missing_images_do_not_start_or_configure),
	KUNIT_CASE(xport_invalid_sizes_release_every_loaded_image),
	KUNIT_CASE(xport_each_config_timeout_stops_and_unlocks),
	KUNIT_CASE(xport_read_timeout_preserves_outputs_and_lock),
	KUNIT_CASE(xport_commands_cannot_interleave_firmware_setup),
	{}
};
static struct kunit_suite xport_suite = {
	.name = "cnc1800l-media-xport",
	.suite_init = xport_suite_init,
	.suite_exit = xport_suite_exit,
	.init = xport_test_init,
	.test_cases = xport_cases,
};
kunit_test_suite(xport_suite);
MODULE_LICENSE("GPL");
