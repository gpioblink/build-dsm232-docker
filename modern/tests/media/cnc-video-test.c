// SPDX-License-Identifier: GPL-2.0-only
/* Production video file/firmware paths on real Linux char/VFS/firmware code.
 * MMIO/clock callbacks are synthetic; no decoder or HDMI output is emulated.
 */
#include <kunit/test.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/firmware.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/initrd.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>

#include "cnc-audio-board-config.h"
#include "../../arch/arm/mach-celestial/include/mach/mem_define.h"
#include "../../arch/arm/mach-celestial/include/mach/cnc1800l_power_clk.h"
#include "../../drivers/celestial/video/video_reg_def_cnc1800l.h"
#include "../../drivers/celestial/video/cnc1800l_video.h"

static struct platform_device *video_pdev;
static const struct firmware *video_text_fw, *video_data_fw, *video_coda_fw;
static volatile u32 *vidmcu_base, *csm_video_base, *vidint_base;
static _HOST_FW_IF_t *host2videofw_if;
static unsigned int requests, releases, register_writes, clock_calls;
static const char *failed_name, *resized_name;
static size_t resized_bytes;
static bool hold_first_request;
static DECLARE_COMPLETION(request_entered);
static DECLARE_COMPLETION(request_allowed);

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
	if (!ret && READ_ONCE(hold_first_request) && !strcmp(name, "video_fw_text.bin")) {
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

static void test_video_write(u32 value, unsigned int offset)
{
	register_writes++;
	writel(value, csm_video_base + offset);
}
static void test_video_clock(CLOCK_ENA enable) { clock_calls++; }

#define request_firmware test_request_firmware
#define release_firmware test_release_firmware
#define video_write(value,offset) test_video_write(value,offset)
#define video_read(offset) readl(csm_video_base + (offset))
#define clock_video_clockena test_video_clock
#define clock_vib_clockena test_video_clock
#include "cnc-video-slice.h"
#undef request_firmware
#undef release_firmware

/* Compile the verbatim SDK uploader separately against alternate memory.
 * Its headers are checked equal after CRLF normalization by the runner.
 */
static volatile u32 *sdk_mcu, *sdk_registers;
static _HOST_FW_IF_t *sdk_host;
#define __video_firmware_to_mips sdk_video_upload
#define vidmcu_base sdk_mcu
#define csm_video_base sdk_registers
#include "cnc-video-sdk-upload.h"
#undef __video_firmware_to_mips
#undef vidmcu_base
#undef csm_video_base

static const struct file_operations video_fops = {
	.owner = THIS_MODULE,
	.open = csm_video_open,
	.release = csm_video_release,
	.unlocked_ioctl = video_reload_ioctl,
};

struct video_handle { struct file *file; };
static void close_video(void *argument)
{
	struct video_handle *handle = argument;
	struct file *file = handle->file;

	if (!file)
		return;
	handle->file = NULL;
	filp_close(file, NULL);
	flush_delayed_fput();
}

static struct file *open_video_raw(void)
{
	struct file *file;

	scoped_with_init_fs()
		file = filp_open("/dev/cnc_video_kunit", O_RDWR, 0);
	return file;
}

static struct video_handle *manage_video(struct kunit *test, struct file *file)
{
	struct video_handle *handle;

	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(file), "video open: %ld", PTR_ERR(file));
	handle = kunit_kzalloc(test, sizeof(*handle), GFP_KERNEL);
	if (!handle) {
		filp_close(file, NULL);
		flush_delayed_fput();
		KUNIT_FAIL(test, "No handle memory");
		return NULL;
	}
	handle->file = file;
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, close_video, handle), 0);
	return handle;
}

static int create_video_node(void)
{
	struct path parent;
	struct dentry *child;
	int ret;

	child = start_creating_path(AT_FDCWD, "/dev/cnc_video_kunit", &parent, 0);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = vfs_mknod(mnt_idmap(parent.mnt), d_inode(parent.dentry), child,
		S_IFCHR | 0600, MKDEV(VIDEO_MAJOR, 0), NULL);
	end_creating_path(&parent, child);
	return ret;
}

static void free_video_memory(void)
{
	vfree((void *)csm_video_base);
	vfree((void *)vidmcu_base);
	vfree((void *)vidint_base);
	vfree((void *)sdk_mcu);
	vfree((void *)sdk_registers);
}

static int video_suite_init(struct kunit_suite *suite)
{
	int ret;

	wait_for_initramfs();
	csm_video_base = vzalloc(CSM_VIDEO_REG_SIZE);
	vidmcu_base = vzalloc(VIDEO_STUFF_SIZE);
	vidint_base = vzalloc(RISC_INT_ADDR_SIZE);
	sdk_mcu = vzalloc(VIDEO_STUFF_SIZE);
	sdk_registers = vzalloc(CSM_VIDEO_REG_SIZE);
	if (!csm_video_base || !vidmcu_base || !vidint_base || !sdk_mcu || !sdk_registers) {
		ret = -ENOMEM;
		goto failed_memory;
	}
	host2videofw_if = (_HOST_FW_IF_t *)(vidmcu_base + VIDEO_HOST_OFFSET +
		(BACKGROUND_SIZE + DIRWPRP_SIZE) / sizeof(u32));
	sdk_host = (_HOST_FW_IF_t *)(sdk_mcu + VIDEO_HOST_OFFSET +
		(BACKGROUND_SIZE + DIRWPRP_SIZE) / sizeof(u32));
	video_pdev = platform_device_register_simple("cnc-video-kunit", 0, NULL, 0);
	if (IS_ERR(video_pdev)) {
		ret = PTR_ERR(video_pdev);
		goto failed_memory;
	}
	ret = register_chrdev(VIDEO_MAJOR, "cnc_video_kunit", &video_fops);
	if (ret < 0)
		goto failed_platform;
	scoped_with_init_fs()
		ret = create_video_node();
	if (!ret)
		return 0;
	unregister_chrdev(VIDEO_MAJOR, "cnc_video_kunit");
failed_platform:
	platform_device_unregister(video_pdev);
failed_memory:
	free_video_memory();
	return ret;
}

static void video_suite_exit(struct kunit_suite *suite)
{
	unregister_chrdev(VIDEO_MAJOR, "cnc_video_kunit");
	platform_device_unregister(video_pdev);
	free_video_memory();
}

static int video_init_test(struct kunit *test)
{
	video_ready = true;
	if (process_num || video_text_fw || video_data_fw || video_coda_fw)
		return -EBUSY;
	memset((void *)csm_video_base, 0xa5, CSM_VIDEO_REG_SIZE);
	memset((void *)vidmcu_base, 0xa5, VIDEO_STUFF_SIZE);
	memset((void *)vidint_base, 0xa5, RISC_INT_ADDR_SIZE);
	memset((void *)sdk_mcu, 0xa5, VIDEO_STUFF_SIZE);
	memset((void *)sdk_registers, 0xa5, CSM_VIDEO_REG_SIZE);
	requests = releases = register_writes = clock_calls = 0;
	failed_name = resized_name = NULL;
	hold_first_request = false;
	reinit_completion(&request_entered);
	reinit_completion(&request_allowed);
	return 0;
}

static void video_first_open_initializes_shared_abi(struct kunit *test)
{
	struct video_handle *handle = manage_video(test, open_video_raw());

	KUNIT_EXPECT_EQ(test, process_num, 1U);
	KUNIT_EXPECT_EQ(test, requests, 3U);
	KUNIT_EXPECT_EQ(test, host2videofw_if->channel_num, 0U);
	KUNIT_EXPECT_EQ(test, host2videofw_if->coda_bit_code_addr, (u32)VIDEO_CODA_REGION);
	KUNIT_EXPECT_EQ(test, host2videofw_if->dpb_region, (u32)VIDEO_DPB_REGION);
	KUNIT_EXPECT_EQ(test, host2videofw_if->dpb_size, (u32)VIDEO_DPB_SIZE);
	close_video(handle);
	KUNIT_EXPECT_EQ(test, process_num, 0U);
	KUNIT_EXPECT_EQ(test, releases, 3U);
}

static void video_independent_and_shared_files_use_one_firmware(struct kunit *test)
{
	struct video_handle *first = manage_video(test, open_video_raw());
	struct video_handle *duplicate = manage_video(test, get_file(first->file));
	struct video_handle *second = manage_video(test, open_video_raw());
	struct video_handle *again;
	unsigned int writes = register_writes;

	KUNIT_EXPECT_EQ(test, process_num, 2U);
	KUNIT_EXPECT_EQ(test, requests, 3U);
	close_video(first);
	KUNIT_EXPECT_EQ(test, process_num, 2U);
	close_video(duplicate);
	KUNIT_EXPECT_EQ(test, process_num, 1U);
	KUNIT_EXPECT_EQ(test, releases, 0U);
	KUNIT_EXPECT_EQ(test, register_writes, writes);
	close_video(second);
	KUNIT_EXPECT_EQ(test, process_num, 0U);
	KUNIT_EXPECT_EQ(test, releases, 3U);
	again = manage_video(test, open_video_raw());
	KUNIT_EXPECT_EQ(test, requests, 6U);
	close_video(again);
}

static void video_upload_matches_verbatim_sdk_helper(struct kunit *test)
{
	struct video_handle *handle = manage_video(test, open_video_raw());

	sdk_prepare_memory();
	KUNIT_ASSERT_EQ(test, sdk_video_upload(1), 0);
	KUNIT_EXPECT_MEMEQ(test, (void *)vidmcu_base, (void *)sdk_mcu, VIDEO_STUFF_SIZE);
	KUNIT_EXPECT_MEMEQ(test, (void *)(csm_video_base + MIPS_ISRAM_OFFSET),
		(void *)(sdk_registers + MIPS_ISRAM_OFFSET), MIPS_ISRAM_MEM_SIZE + sizeof(u32));
	KUNIT_EXPECT_MEMEQ(test, (void *)(csm_video_base + MIPS_DSRAM_OFFSET),
		(void *)(sdk_registers + MIPS_DSRAM_OFFSET), MIPS_DSRAM_MEM_SIZE + sizeof(u32));
	close_video(handle);
}

static void video_missing_images_leave_no_ready_users(struct kunit *test)
{
	static const char * const names[] = { "video_fw_text.bin", "video_fw_data.bin", "video_fw_coda.bin" };
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		struct file *file;
		struct video_handle *handle;

		failed_name = names[i];
		requests = releases = register_writes = 0;
		file = open_video_raw();
		KUNIT_ASSERT_TRUE(test, IS_ERR(file));
		KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)-ENOENT);
		KUNIT_EXPECT_EQ(test, process_num, 0U);
		KUNIT_EXPECT_EQ(test, releases, i);
		KUNIT_EXPECT_EQ(test, register_writes, 0U);
		KUNIT_EXPECT_PTR_EQ(test, video_text_fw, NULL);
		KUNIT_EXPECT_PTR_EQ(test, video_data_fw, NULL);
		KUNIT_EXPECT_PTR_EQ(test, video_coda_fw, NULL);
		failed_name = NULL;
		handle = manage_video(test, open_video_raw());
		close_video(handle);
	}
}

static void video_invalid_sizes_never_program_registers(struct kunit *test)
{
	static const struct { const char *name; size_t bytes; } invalid[] = {
		{ "video_fw_text.bin", 0 }, { "video_fw_text.bin", INST_OUT_MEM_SIZE - 4 },
		{ "video_fw_text.bin", VIDEO_MCU_SIZE + 4 }, { "video_fw_text.bin", INST_OUT_MEM_SIZE + 1 },
		{ "video_fw_data.bin", 0 }, { "video_fw_data.bin", MIPS_DSRAM_MEM_SIZE + 4 },
		{ "video_fw_data.bin", 3 }, { "video_fw_coda.bin", 0 },
		{ "video_fw_coda.bin", BIT_CODE_SIZE + 1 },
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(invalid); i++) {
		struct file *file;

		resized_name = invalid[i].name;
		resized_bytes = invalid[i].bytes;
		releases = register_writes = 0;
		file = open_video_raw();
		KUNIT_ASSERT_TRUE(test, IS_ERR(file));
		KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)-EINVAL);
		KUNIT_EXPECT_EQ(test, releases, 3U);
		KUNIT_EXPECT_EQ(test, register_writes, 0U);
		KUNIT_EXPECT_EQ(test, process_num, 0U);
		KUNIT_EXPECT_EQ(test, readl(vidmcu_base), 0xa5a5a5a5U);
	}
}

static void video_reload_preserves_coda_and_host_interface(struct kunit *test)
{
	struct video_handle *handle = manage_video(test, open_video_raw());

	writel(0x12345678, vidmcu_base + VIDEO_CODA_OFFSET);
	host2videofw_if->BackGroudBaseAddr = 0x87654321;
	KUNIT_EXPECT_EQ(test, handle->file->f_op->unlocked_ioctl(handle->file, CSVID_IOC_RELOAD_FIRMWARE, 0), 0L);
	KUNIT_EXPECT_EQ(test, requests, 3U);
	KUNIT_EXPECT_EQ(test, releases, 0U);
	KUNIT_EXPECT_EQ(test, process_num, 1U);
	KUNIT_EXPECT_EQ(test, readl(vidmcu_base + VIDEO_CODA_OFFSET), 0x12345678U);
	KUNIT_EXPECT_EQ(test, host2videofw_if->BackGroudBaseAddr, 0x87654321U);
	KUNIT_EXPECT_EQ(test, video_read(HOST_DPB_STATUS), 0U);
	KUNIT_EXPECT_EQ(test, video_read(MIPS_DPB_STATUS), 0U);
	KUNIT_EXPECT_EQ(test, video_read(MIPS_RESET_OFFSET), (u32)(VIDEO_MCU_REGION >> 3));
	close_video(handle);
}

static void video_failed_reload_preserves_live_cache(struct kunit *test)
{
	struct video_handle *handle = manage_video(test, open_video_raw());
	size_t original_size = video_text_fw->size;
	unsigned int writes = register_writes;
	long ret;

	((struct firmware *)video_text_fw)->size = 3;
	ret = handle->file->f_op->unlocked_ioctl(handle->file, CSVID_IOC_RELOAD_FIRMWARE, 0);
	((struct firmware *)video_text_fw)->size = original_size;
	KUNIT_EXPECT_EQ(test, ret, (long)-EINVAL);
	KUNIT_EXPECT_EQ(test, releases, 0U);
	KUNIT_EXPECT_EQ(test, process_num, 1U);
	KUNIT_EXPECT_EQ(test, register_writes, writes);
	KUNIT_EXPECT_EQ(test, handle->file->f_op->unlocked_ioctl(handle->file, CSVID_IOC_RELOAD_FIRMWARE, 0), 0L);
	close_video(handle);
	KUNIT_EXPECT_EQ(test, cnc_video_reload_firmware(), -ENODEV);
}

struct open_worker {
	struct task_struct *task;
	struct completion entered, done;
	struct file *file;
};
struct concurrent_opens { struct open_worker workers[2]; };

static int open_in_thread(void *argument)
{
	struct open_worker *worker = argument;

	complete(&worker->entered);
	worker->file = open_video_raw();
	complete(&worker->done);
	return 0;
}

static void stop_open_workers(void *argument)
{
	struct concurrent_opens *context = argument;
	unsigned int i;

	WRITE_ONCE(hold_first_request, false);
	complete_all(&request_allowed);
	for (i = 0; i < ARRAY_SIZE(context->workers); i++) {
		struct open_worker *worker = &context->workers[i];

		if (worker->task) {
			kthread_stop(worker->task);
			put_task_struct(worker->task);
		}
		if (!IS_ERR_OR_NULL(worker->file)) {
			filp_close(worker->file, NULL);
			flush_delayed_fput();
		}
	}
}

static void video_two_first_opens_wait_for_complete_firmware(struct kunit *test)
{
	struct concurrent_opens *context = kunit_kzalloc(test, sizeof(*context), GFP_KERNEL);
	unsigned int i;

	KUNIT_ASSERT_NOT_NULL(test, context);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, stop_open_workers, context), 0);
	WRITE_ONCE(hold_first_request, true);
	for (i = 0; i < ARRAY_SIZE(context->workers); i++) {
		struct open_worker *worker = &context->workers[i];

		init_completion(&worker->entered);
		init_completion(&worker->done);
		worker->task = kthread_create(open_in_thread, worker, "cnc-video-open-%u", i);
		if (IS_ERR(worker->task)) {
			worker->task = NULL;
			KUNIT_FAIL(test, "Cannot create opener");
			return;
		}
		get_task_struct(worker->task);
		wake_up_process(worker->task);
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&worker->entered, HZ), 0UL);
		if (!i) {
			KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&request_entered, HZ), 0UL);
			KUNIT_EXPECT_EQ(test, READ_ONCE(process_num), 0U);
			KUNIT_EXPECT_PTR_EQ(test, video_text_fw, NULL);
		}
	}
	KUNIT_EXPECT_EQ(test, wait_for_completion_timeout(&context->workers[1].done, msecs_to_jiffies(20)), 0UL);
	WRITE_ONCE(hold_first_request, false);
	complete_all(&request_allowed);
	for (i = 0; i < ARRAY_SIZE(context->workers); i++) {
		KUNIT_ASSERT_NE(test, wait_for_completion_timeout(&context->workers[i].done, HZ), 0UL);
		KUNIT_ASSERT_FALSE(test, IS_ERR_OR_NULL(context->workers[i].file));
	}
	KUNIT_EXPECT_EQ(test, process_num, 2U);
	KUNIT_EXPECT_EQ(test, requests, 3U);
}

static void video_user_count_overflow_is_rejected(struct kunit *test)
{
	struct file *file;

	process_num = UINT_MAX;
	file = open_video_raw();
	process_num = 0;
	KUNIT_ASSERT_TRUE(test, IS_ERR(file));
	KUNIT_EXPECT_EQ(test, PTR_ERR(file), (long)-EMFILE);
	KUNIT_EXPECT_EQ(test, requests, 0U);
	KUNIT_EXPECT_EQ(test, register_writes, 0U);
}

static struct kunit_case video_cases[] = {
	KUNIT_CASE(video_first_open_initializes_shared_abi),
	KUNIT_CASE(video_independent_and_shared_files_use_one_firmware),
	KUNIT_CASE(video_upload_matches_verbatim_sdk_helper),
	KUNIT_CASE(video_missing_images_leave_no_ready_users),
	KUNIT_CASE(video_invalid_sizes_never_program_registers),
	KUNIT_CASE(video_reload_preserves_coda_and_host_interface),
	KUNIT_CASE(video_failed_reload_preserves_live_cache),
	KUNIT_CASE(video_two_first_opens_wait_for_complete_firmware),
	KUNIT_CASE(video_user_count_overflow_is_rejected),
	{}
};
static struct kunit_suite video_suite = {
	.name = "cnc1800l-media-video",
	.suite_init = video_suite_init,
	.suite_exit = video_suite_exit,
	.init = video_init_test,
	.test_cases = video_cases,
};
kunit_test_suite(video_suite);
MODULE_LICENSE("GPL");
